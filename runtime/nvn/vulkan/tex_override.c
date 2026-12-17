// [XCDE] Hash-based HD Texture Override Loader.
#include "tex_override.h"
#include "tex_override_codec.h"
#if defined(__linux__) || defined(_WIN32)
#include "tex_override_zstd.h"
#endif
#include "vk.h"
#include "vkq.h"
#include "../tegra.h"
#include "../astc.h"
#include "../../platform.h"
#include "../../settings.h"
#include "../../memory_policy.h"
#include "../../host/utf8_path.h"
#include "../../platform/dir_utf8.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum {
    OVR_UNLOADED = 0,
    OVR_QUEUED,
    OVR_LOADING,
    OVR_DECODED,
    OVR_UPLOADING,
    OVR_RESIDENT,
    OVR_FAILED,
};

typedef struct {
    bool is_dds;
    uint8_t *data;       // raw DDS file bytes (when is_dds) or decoded RGBA8 pixels (when !is_dds)
    size_t data_len;
    TexOverrideDdsInfo dds;
    uint32_t w, h;
} DecodedOverride;

typedef struct {
    uint64_t hash;
    char *path;
    bool is_dds;
    // Render-thread GPU state (single mutable-format image shared by UNORM & sRGB views):
    TexBackend *alt;
    VkFormat vk_unorm;
    VkFormat vk_srgb;
    uint64_t vram_bytes;
    uint64_t last_frame;
    // Mutex-protected async streaming state:
    int state;
    DecodedOverride *decoded;
} OverrideEntry;

static OverrideEntry *g_entries;
static uint32_t g_nentries, g_cap;
static uint32_t *g_htab;       // open-addressed: 0 = empty, else 1-based index into g_entries
static uint32_t g_hmask;
static bool g_inited;
static bool g_dump_enabled;
static bool g_sync_mode;
static char g_dump_dir[1024];

// VRAM budget & per-frame upload pacing (render thread only).
static uint64_t g_vram_bytes;
static uint64_t g_vram_budget;
static bool g_vram_budget_inited;
static uint64_t g_upload_budget_frame = 32ull << 20;  // default 32 MiB/frame (XCDE_TEX_OVERRIDE_UPLOAD_MB)
static uint64_t g_upload_frame;
static uint64_t g_upload_bytes_frame;

// Background decode worker state.
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_worker;
static bool g_worker_started;
static bool g_worker_stop;
static uint32_t g_generation;
static uint32_t *g_queue;
static uint32_t g_qhead, g_qtail, g_qcap;
static uint64_t g_cpu_staged_bytes;
static const uint64_t CPU_STAGE_CAP = 256ull << 20;

// Already-dumped hash set (only allocated when XCDE_TEX_DUMP=1).
static uint64_t *g_dumped;
static uint32_t g_dumped_n, g_dumped_mask;

static const char *mods_base(char *buf, size_t size) {
    return xcde_utf8_getenv("XCDE_MODS_DIR", buf, size) ? buf : "mods";
}

static void htab_rebuild(uint32_t new_cap) {
    uint32_t sz = 64;
    while (sz < new_cap * 2u) sz <<= 1;
    uint32_t *nt = (uint32_t *)calloc(sz, sizeof *nt);
    if (!nt) return;
    uint32_t mask = sz - 1u;
    for (uint32_t i = 0; i < g_nentries; i++) {
        uint64_t h = g_entries[i].hash;
        uint32_t slot = (uint32_t)(h ^ (h >> 32)) & mask;
        while (nt[slot]) slot = (slot + 1u) & mask;
        nt[slot] = i + 1u;
    }
    free(g_htab);
    g_htab = nt;
    g_hmask = mask;
}

static uint32_t htab_find(uint64_t hash) {
    if (!g_htab || !g_nentries) return 0;
    uint32_t slot = (uint32_t)(hash ^ (hash >> 32)) & g_hmask;
    while (g_htab[slot]) {
        uint32_t id = g_htab[slot];
        if (g_entries[id - 1u].hash == hash) return id;
        slot = (slot + 1u) & g_hmask;
    }
    return 0;
}

static void register_override(uint64_t hash, const char *path, bool is_dds, bool same_dir_dds_priority) {
    uint32_t existing = htab_find(hash);
    if (existing) {
        OverrideEntry *e = &g_entries[existing - 1u];
        // Within the same directory, prefer .dds over .png; across mods, later mod always wins.
        if (same_dir_dds_priority && e->is_dds && !is_dds) return;
        char *dup = strdup(path);
        if (!dup) return;
        free(e->path);
        e->path = dup;
        e->is_dds = is_dds;
        return;
    }
    if (g_nentries == g_cap) {
        uint32_t nc = g_cap ? g_cap * 2u : 64u;
        OverrideEntry *ne = (OverrideEntry *)realloc(g_entries, (size_t)nc * sizeof *g_entries);
        if (!ne) return;
        g_entries = ne;
        g_cap = nc;
    }
    char *dup = strdup(path);
    if (!dup) return;
    OverrideEntry *e = &g_entries[g_nentries++];
    memset(e, 0, sizeof *e);
    e->hash = hash;
    e->path = dup;
    e->is_dds = is_dds;
    if (!g_htab || g_nentries * 2u >= g_hmask + 1u) {
        htab_rebuild(g_nentries);
    } else {
        uint32_t slot = (uint32_t)(hash ^ (hash >> 32)) & g_hmask;
        while (g_htab[slot]) slot = (slot + 1u) & g_hmask;
        g_htab[slot] = g_nentries;
    }
}

static int cmp_str_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void scan_dir(const char *dir_path, int depth) {
    if (depth > 4) return;
    XcdeDir *d = xcde_opendir(dir_path);
    if (!d) return;

    char **names = NULL;
    size_t n = 0, cap = 0;
    XcdeDirent *ent;
    while ((ent = xcde_readdir(d))) {
        if (ent->d_name[0] == '.') continue;
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 32;
            char **nn = (char **)realloc(names, nc * sizeof *names);
            if (!nn) break;
            names = nn;
            cap = nc;
        }
        names[n++] = strdup(ent->d_name);
    }
    xcde_closedir(d);
    if (!n) { free(names); return; }
    qsort(names, n, sizeof *names, cmp_str_ptr);

    for (size_t i = 0; i < n; i++) {
        char full[1400];
        if (snprintf(full, sizeof full, "%s/%s", dir_path, names[i]) >= (int)sizeof full) continue;
        struct stat st;
        if (xcde_utf8_stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_dir(full, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            uint64_t hash = 0;
            bool is_dds = false;
            if (tex_override_parse_filename(names[i], &hash, &is_dds))
                register_override(hash, full, is_dds, true);
        }
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
}

static void mkdir_parents(const char *path) {
    char tmp[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof tmp) return;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = '\0';
            xcde_utf8_mkdir(tmp);
            *p = c;
        }
    }
    xcde_utf8_mkdir(tmp);
}

static void tex_override_init(void) {
    if (g_inited) return;
    g_inited = true;

    const char *dump_env = getenv("XCDE_TEX_DUMP");
    if (dump_env && atoi(dump_env) != 0) {
        g_dump_enabled = true;
        if (!xcde_utf8_getenv("XCDE_TEX_DUMP_DIR", g_dump_dir, sizeof g_dump_dir))
            snprintf(g_dump_dir, sizeof g_dump_dir, "dump/textures");
        mkdir_parents(g_dump_dir);
        LOG("[tex-override] texture dumping enabled -> %s\n", g_dump_dir);
    }

    const char *disable_env = getenv("XCDE_NO_TEX_OVERRIDES");
    if (disable_env && atoi(disable_env) != 0) return;
    if (getenv("XCDE_NO_MODS")) return;

    // 1. Optional explicit override directory (useful for pack testing).
    char env_dir[1024];
    if (xcde_utf8_getenv("XCDE_TEX_OVERRIDE_DIR", env_dir, sizeof env_dir))
        scan_dir(env_dir, 0);

    // 2. Shared mods/textures/ directory.
    char mb[1024], shared_dir[1200];
    const char *mods = mods_base(mb, sizeof mb);
    snprintf(shared_dir, sizeof shared_dir, "%s/textures", mods);
    scan_dir(shared_dir, 0);

    // 3. Enabled mod packs: mods/<mod>/textures/ in sorted order (matches romfs_virtual.c).
    XcdeDir *md = xcde_opendir(mods);
    if (md) {
        char **mod_names = NULL;
        size_t nm = 0, cm = 0;
        XcdeDirent *ent;
        while ((ent = xcde_readdir(md))) {
            if (ent->d_name[0] == '.' || !strcmp(ent->d_name, "textures")) continue;
            if (!settings_mod_enabled(ent->d_name)) continue;
            if (nm == cm) {
                size_t nc = cm ? cm * 2 : 16;
                char **nn = (char **)realloc(mod_names, nc * sizeof *mod_names);
                if (!nn) break;
                mod_names = nn;
                cm = nc;
            }
            mod_names[nm++] = strdup(ent->d_name);
        }
        xcde_closedir(md);
        if (nm) {
            qsort(mod_names, nm, sizeof *mod_names, cmp_str_ptr);
            for (size_t i = 0; i < nm; i++) {
                char mod_tex[1400];
                if (snprintf(mod_tex, sizeof mod_tex, "%s/%s/textures", mods, mod_names[i]) < (int)sizeof mod_tex)
                    scan_dir(mod_tex, 0);
                free(mod_names[i]);
            }
        }
        free(mod_names);
    }

    const char *sync_env = getenv("XCDE_TEX_OVERRIDE_SYNC");
    if (sync_env && atoi(sync_env) != 0) g_sync_mode = true;
    const char *up_env = getenv("XCDE_TEX_OVERRIDE_UPLOAD_MB");
    if (up_env && atoi(up_env) > 0) g_upload_budget_frame = (uint64_t)atoi(up_env) << 20;

    if (g_nentries)
        LOG("[tex-override] indexed %u HD texture overrides (%s, upload cap %llu MiB/frame)\n",
            g_nentries, g_sync_mode ? "sync" : "async",
            (unsigned long long)(g_upload_budget_frame >> 20));
}

// ================================================================== texture dumper
static bool dumped_mark(uint64_t hash) {
    if (hash == 0) hash = 1; // avoid empty sentinel
    if (!g_dumped || g_dumped_n * 2u >= g_dumped_mask + 1u) {
        uint32_t nsz = g_dumped ? (g_dumped_mask + 1u) * 2u : 1024u;
        uint64_t *nt = (uint64_t *)calloc(nsz, sizeof *nt);
        if (!nt) return false;
        uint32_t nm = nsz - 1u;
        if (g_dumped) {
            for (uint32_t i = 0; i <= g_dumped_mask; i++) {
                if (!g_dumped[i]) continue;
                uint32_t s = (uint32_t)(g_dumped[i] ^ (g_dumped[i] >> 32)) & nm;
                while (nt[s]) s = (s + 1u) & nm;
                nt[s] = g_dumped[i];
            }
            free(g_dumped);
        }
        g_dumped = nt;
        g_dumped_mask = nm;
    }
    uint32_t s = (uint32_t)(hash ^ (hash >> 32)) & g_dumped_mask;
    while (g_dumped[s]) {
        if (g_dumped[s] == hash) return false; // already dumped
        s = (s + 1u) & g_dumped_mask;
    }
    g_dumped[s] = hash;
    g_dumped_n++;
    return true;
}

static uint32_t nvn_format_to_dxgi(uint32_t fmt) {
    switch (fmt) {
    case 0x25: return 28; // RGBA8_UNORM
    case 0x38: case 0x37: return 29; // RGBA8_SRGB
    case 0x99: case 0x98: return 87; // BGRA8_UNORM
    case 0x9B: case 0x9A: return 91; // BGRA8_SRGB
    case 0x41: case 0x42: return 71; // BC1_UNORM
    case 0x45: case 0x46: return 72; // BC1_SRGB
    case 0x43: return 74; // BC2_UNORM
    case 0x47: return 75; // BC2_SRGB
    case 0x44: return 77; // BC3_UNORM
    case 0x48: return 78; // BC3_SRGB
    case 0x49: return 80; // BC4_UNORM
    case 0x4A: return 81; // BC4_SNORM
    case 0x4B: return 83; // BC5_UNORM
    case 0x4C: return 84; // BC5_SNORM
    case 0x50: return 95; // BC6H_UF16
    case 0x4F: return 96; // BC6H_SF16
    case 0x4D: return 98; // BC7_UNORM
    case 0x4E: return 99; // BC7_SRGB
    default: return 0;
    }
}

static void dump_texture(const NvnTexture *t, const TexBackend *b, const uint8_t *mem, uint64_t hash) {
    if (!dumped_mark(hash)) return;
    LevelLayout l = tegra_level(&t->layout, 0);
    if (!l.w || !l.h || !l.wb || !l.hb) return;

    char path[1400];
    if (b->astc_bw) {
        size_t blk_sz = (size_t)l.wb * l.hb * 16;
        size_t rgba_sz = (size_t)l.w * l.h * 4;
        uint8_t *blk = (uint8_t *)malloc(blk_sz);
        uint8_t *rgba = (uint8_t *)malloc(rgba_sz);
        if (blk && rgba) {
            tegra_deswizzle(mem, blk, l.wb, l.hb, 1, 16, l.block_height_log2, l.block_depth_log2);
            astc_decode_ldr(blk, l.w, l.h, b->astc_bw, b->astc_bh, b->astc_srgb, rgba);
            size_t plen = 0;
            uint8_t *png = tex_override_encode_png(rgba, l.w, l.h, &plen);
            if (png) {
                snprintf(path, sizeof path, "%s/%016llx_%ux%u_fmt%02x.png",
                         g_dump_dir, (unsigned long long)hash, l.w, l.h, t->format);
                FILE *f = xcde_utf8_fopen(path, "wb");
                if (f) { fwrite(png, 1, plen, f); fclose(f); }
                free(png);
            }
        }
        free(blk);
        free(rgba);
        return;
    }

    uint32_t dxgi = nvn_format_to_dxgi(t->format);
    if (!dxgi || !t->layout.fmt) return;
    uint32_t bpb = t->layout.fmt->bpb;
    size_t lin_sz = (size_t)l.wb * l.hb * bpb;
    uint8_t *lin = (uint8_t *)malloc(lin_sz);
    if (!lin) return;
    tegra_deswizzle(mem, lin, l.wb, l.hb, 1, bpb, l.block_height_log2, l.block_depth_log2);

    if (dxgi == 28 || dxgi == 29) {
        size_t plen = 0;
        uint8_t *png = tex_override_encode_png(lin, l.w, l.h, &plen);
        if (png) {
            snprintf(path, sizeof path, "%s/%016llx_%ux%u_fmt%02x.png",
                     g_dump_dir, (unsigned long long)hash, l.w, l.h, t->format);
            FILE *f = xcde_utf8_fopen(path, "wb");
            if (f) { fwrite(png, 1, plen, f); fclose(f); }
            free(png);
        }
    } else {
        uint8_t hdr[148];
        tex_override_write_dds_dx10_header(hdr, l.w, l.h, 1, dxgi, (uint32_t)lin_sz);
        snprintf(path, sizeof path, "%s/%016llx_%ux%u_fmt%02x.dds",
                 g_dump_dir, (unsigned long long)hash, l.w, l.h, t->format);
        FILE *f = xcde_utf8_fopen(path, "wb");
        if (f) {
            fwrite(hdr, 1, sizeof hdr, f);
            fwrite(lin, 1, lin_sz, f);
            fclose(f);
        }
    }
    free(lin);
}

// ================================================================== matching & upload
uint32_t vk_tex_override_match(const NvnTexture *t, const TexBackend *b, const uint8_t *mem, uint64_t mip0_size) {
    if (!g_inited) tex_override_init();
    if ((!g_nentries && !g_dump_enabled) || !mem || mip0_size == 0) return 0;
    uint64_t h = tex_override_fnv64(mem, (size_t)mip0_size);
    if (g_dump_enabled) dump_texture(t, b, mem, h);
    if (!g_nentries) return 0;
    return htab_find(h);
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len) {
    FILE *f = xcde_utf8_fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > (256l << 20) || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void free_decoded(DecodedOverride *dec) {
    if (!dec) return;
    free(dec->data);
    free(dec);
}

static DecodedOverride *decode_override_file(const char *path, bool is_dds) {
    size_t len = 0;
    uint8_t *buf = read_file_bytes(path, &len);
    if (!buf) return NULL;

#if defined(__linux__) || defined(_WIN32)
    const char *suffix = strrchr(path, '.');
    if (is_dds && suffix && tex_override_strieq(suffix, ".zst")) {
        uint8_t *dds = tex_zstd_decode(buf, len, &len);
        free(buf);
        if (!dds) {
            LOG("[tex-override] Cannot decompress %s (invalid frame or unavailable Zstandard decoder)\n", path);
            return NULL;
        }
        buf = dds;
    }
#endif
    DecodedOverride *dec = (DecodedOverride *)calloc(1, sizeof *dec);
    if (!dec) { free(buf); return NULL; }
    dec->is_dds = is_dds;

    if (is_dds) {
        if (!tex_override_parse_dds(buf, len, &dec->dds)) {
            free(buf);
            free(dec);
            return NULL;
        }
        dec->data = buf;
        dec->data_len = len;
        dec->w = dec->dds.width;
        dec->h = dec->dds.height;
        return dec;
    }

    uint32_t w = 0, h = 0;
    uint8_t *rgba = tex_override_decode_png(buf, len, &w, &h);
    free(buf);
    if (!rgba) {
        free(dec);
        return NULL;
    }
    dec->data = rgba;
    dec->data_len = (size_t)w * h * 4u;
    dec->w = w;
    dec->h = h;
    return dec;
}

static void *worker_main(void *arg) {
    (void)arg;
    plat_thread_background();
    plat_thread_name("tex-override");
    for (;;) {
        pthread_mutex_lock(&g_mu);
        while (!g_worker_stop && (g_qhead == g_qtail || g_cpu_staged_bytes >= CPU_STAGE_CAP))
            pthread_cond_wait(&g_cv, &g_mu);
        if (g_worker_stop) {
            pthread_mutex_unlock(&g_mu);
            break;
        }
        uint32_t idx = g_queue[g_qhead];
        g_qhead = (g_qhead + 1u) % g_qcap;
        uint32_t gen = g_generation;
        OverrideEntry *e = &g_entries[idx];
        if (e->state != OVR_QUEUED) {
            pthread_mutex_unlock(&g_mu);
            continue;
        }
        e->state = OVR_LOADING;
        const char *path = e->path;
        bool is_dds = e->is_dds;
        pthread_mutex_unlock(&g_mu);

        DecodedOverride *dec = decode_override_file(path, is_dds);

        pthread_mutex_lock(&g_mu);
        if (g_worker_stop || g_generation != gen) {
            pthread_mutex_unlock(&g_mu);
            free_decoded(dec);
            continue;
        }
        if (dec) {
            e->decoded = dec;
            g_cpu_staged_bytes += dec->data_len;
            e->state = OVR_DECODED;
        } else {
            e->state = OVR_FAILED;
            LOG("[tex-override] failed to decode %s\n", path);
        }
        pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

static void ensure_worker_started(void) {
    if (g_worker_started || g_sync_mode) return;
    g_qcap = g_nentries + 16u;
    if (g_qcap < 64u) g_qcap = 64u;
    g_queue = (uint32_t *)malloc((size_t)g_qcap * sizeof *g_queue);
    if (!g_queue) { g_sync_mode = true; return; }
    g_qhead = g_qtail = 0;
    g_worker_stop = false;
    if (pthread_create(&g_worker, NULL, worker_main, NULL) == 0) {
        g_worker_started = true;
    } else {
        free(g_queue);
        g_queue = NULL;
        g_sync_mode = true;
    }
}

static bool enqueue_locked(uint32_t idx) {
    if (!g_queue || !g_qcap) return false;
    uint32_t next = (g_qtail + 1u) % g_qcap;
    if (next == g_qhead) return false;
    g_queue[g_qtail] = idx;
    g_qtail = next;
    return true;
}

static uint64_t get_vram_budget(void) {
    if (!g_vram_budget_inited) {
        g_vram_budget_inited = true;
        const char *env = getenv("XCDE_TEX_OVERRIDE_VRAM_MB");
        if (env && atoi(env) > 0) {
            g_vram_budget = (uint64_t)atoi(env) << 20;
        } else if (g_vk.vma) {
            uint32_t best_h = 0;
            VkDeviceSize best_sz = 0;
            for (uint32_t i = 0; i < g_vk.memory_props.memoryHeapCount; i++) {
                if ((g_vk.memory_props.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
                    g_vk.memory_props.memoryHeaps[i].size > best_sz) {
                    best_sz = g_vk.memory_props.memoryHeaps[i].size;
                    best_h = i;
                }
            }
            VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, budgets);
            uint64_t heap_budget = budgets[best_h].budget ? (uint64_t)budgets[best_h].budget : (uint64_t)best_sz;
            bool integrated = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
            g_vram_budget = tex_override_default_vram_budget(heap_budget, integrated);
        } else {
            g_vram_budget = 1024ull << 20;
        }
        LOG("[tex-override] VRAM cache budget: %llu MiB\n", (unsigned long long)(g_vram_budget >> 20));
    }
    return xcde_mem_scaled(g_vram_budget, vk_mem_level());
}

static void release_alt_backend(TexBackend *alt) {
    if (!alt) return;
    vk_views_forget(alt);
    if (alt->image) vk_defer_image(alt->image, alt->mem);
    free(alt);
}

static void evict_lru_to(uint64_t target_bytes) {
    uint64_t cur_frame = vk_frame_counter();
    uint32_t evicted = 0;
    while (g_vram_bytes > target_bytes) {
        uint32_t best = UINT32_MAX;
        uint64_t oldest = UINT64_MAX;
        for (uint32_t i = 0; i < g_nentries; i++) {
            OverrideEntry *e = &g_entries[i];
            if (!e->alt) continue;
            if (e->last_frame + 4u >= cur_frame) continue;  // keep textures used in recent/in-flight frames
            if (e->last_frame < oldest) {
                oldest = e->last_frame;
                best = i;
            }
        }
        if (best == UINT32_MAX) break;
        OverrideEntry *e = &g_entries[best];
        release_alt_backend(e->alt);
        e->alt = NULL;
        if (g_vram_bytes >= e->vram_bytes) g_vram_bytes -= e->vram_bytes;
        else g_vram_bytes = 0;
        e->vram_bytes = 0;
        pthread_mutex_lock(&g_mu);
        if (e->state == OVR_RESIDENT) e->state = OVR_UNLOADED;
        pthread_mutex_unlock(&g_mu);
        evicted++;
    }
    if (evicted)
        LOG("[tex-override] LRU evicted %u override(s); resident VRAM now %llu MiB\n",
            evicted, (unsigned long long)(g_vram_bytes >> 20));
}

void vk_tex_override_trim(int mem_level) {
    if (!g_nentries || !g_vram_bytes) return;
    uint64_t base = g_vram_budget_inited ? g_vram_budget : get_vram_budget();
    uint64_t target = xcde_mem_scaled(base, mem_level);
    if (g_vram_bytes > target) evict_lru_to(target);
}

static TexBackend *upload_decoded_dds(const DecodedOverride *dec, VkFormat *out_unorm, VkFormat *out_srgb,
                                      uint64_t *out_vram) {
    const TexOverrideDdsInfo *info = &dec->dds;
    VkFormat vf = info->file_is_srgb ? info->vk_srgb : info->vk_unorm;
    VkImageCreateFlags flags = (info->vk_unorm != info->vk_srgb) ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;

    TexBackend *alt = (TexBackend *)calloc(1, sizeof *alt);
    if (!alt) return NULL;
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = flags,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vf,
        .extent = {info->width, info->height, 1},
        .mipLevels = info->mip_count,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &alt->image, &alt->mem, NULL) != VK_SUCCESS) {
        free(alt);
        return NULL;
    }
    alt->format = vf;
    alt->base_type = VK_IMAGE_VIEW_TYPE_2D;
    alt->width = info->width;
    alt->height = info->height;
    alt->depth = 1;
    alt->layers = 1;
    alt->levels = info->mip_count;
    alt->samples = 1;
    alt->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    alt->uploaded = true;
    alt->gpu_owned = true;
    alt->sx = 1.0f;
    alt->sy = 1.0f;

    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, alt->image, VK_IMAGE_ASPECT_COLOR_BIT);
    alt->cur_layout = VK_IMAGE_LAYOUT_GENERAL;

    size_t src_off = info->data_offset;
    uint32_t mw = info->width, mh = info->height;
    for (uint32_t lv = 0; lv < info->mip_count; lv++) {
        uint32_t wb = (mw + info->block_w - 1u) / info->block_w;
        uint32_t hb = (mh + info->block_h - 1u) / info->block_h;
        size_t msz = (size_t)wb * hb * info->bytes_per_block;
        VkSpan s = vk_transient(msz, 16);
        memcpy(s.ptr, dec->data + src_off, msz);
        VkBufferImageCopy rg = {
            .bufferOffset = s.off,
            .bufferRowLength = wb * info->block_w,
            .bufferImageHeight = hb * info->block_h,
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 1},
            .imageExtent = {mw, mh, 1},
        };
        vkCmdCopyBufferToImage(cb, s.buf, alt->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
        src_off += msz;
        mw = mw > 1 ? mw >> 1 : 1;
        mh = mh > 1 ? mh >> 1 : 1;
    }

    VkImageLayout final_layout = vk_optimal_layouts_on() ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    vk_tex_transition(cb, alt, final_layout);
    vk_full_barrier(cb);
    *out_unorm = info->vk_unorm;
    *out_srgb = info->vk_srgb;
    *out_vram = info->total_data_bytes;
    return alt;
}

static TexBackend *upload_decoded_png(const DecodedOverride *dec, VkFormat *out_unorm, VkFormat *out_srgb,
                                      uint64_t *out_vram) {
    uint32_t w = dec->w, h = dec->h;
    VkFormat vf = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, vf, &fp);
    bool can_blit = (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) ==
                    (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT);
    uint32_t mips = can_blit ? tex_override_calc_mip_levels(w, h) : 1;

    TexBackend *alt = (TexBackend *)calloc(1, sizeof *alt);
    if (!alt) return NULL;
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vf,
        .extent = {w, h, 1},
        .mipLevels = mips,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 (mips > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0),
    };
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &alt->image, &alt->mem, NULL) != VK_SUCCESS) {
        free(alt);
        return NULL;
    }
    alt->format = vf;
    alt->base_type = VK_IMAGE_VIEW_TYPE_2D;
    alt->width = w;
    alt->height = h;
    alt->depth = 1;
    alt->layers = 1;
    alt->levels = mips;
    alt->samples = 1;
    alt->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    alt->uploaded = true;
    alt->gpu_owned = true;
    alt->sx = 1.0f;
    alt->sy = 1.0f;

    size_t sz = (size_t)w * h * 4u;
    VkSpan s = vk_transient(sz, 16);
    memcpy(s.ptr, dec->data, sz);

    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, alt->image, VK_IMAGE_ASPECT_COLOR_BIT);
    alt->cur_layout = VK_IMAGE_LAYOUT_GENERAL;
    VkBufferImageCopy rg = {
        .bufferOffset = s.off,
        .bufferRowLength = w,
        .bufferImageHeight = h,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {w, h, 1},
    };
    vkCmdCopyBufferToImage(cb, s.buf, alt->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);

    // Generate mip chain on GPU via linear blits (image stays in GENERAL until final transition).
    int32_t sw = (int32_t)w, sh = (int32_t)h;
    for (uint32_t lv = 1; lv < mips; lv++) {
        VkImageMemoryBarrier2 bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = alt->image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, lv - 1u, 1, 0, 1},
        };
        VkDependencyInfo di = {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &bar,
        };
        vkCmdPipelineBarrier2(cb, &di);

        int32_t dw = sw > 1 ? sw >> 1 : 1;
        int32_t dh = sh > 1 ? sh >> 1 : 1;
        VkImageBlit blit = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv - 1u, 0, 1},
            .srcOffsets = {{0, 0, 0}, {sw, sh, 1}},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, 1},
            .dstOffsets = {{0, 0, 0}, {dw, dh, 1}},
        };
        vkCmdBlitImage(cb, alt->image, VK_IMAGE_LAYOUT_GENERAL, alt->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        sw = dw;
        sh = dh;
    }

    VkImageLayout final_layout = vk_optimal_layouts_on() ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    vk_tex_transition(cb, alt, final_layout);
    vk_full_barrier(cb);
    *out_unorm = VK_FORMAT_R8G8B8A8_UNORM;
    *out_srgb = VK_FORMAT_R8G8B8A8_SRGB;
    *out_vram = tex_override_estimate_rgba_vram(w, h, mips);
    return alt;
}

static void finish_upload(OverrideEntry *e, DecodedOverride *dec) {
    uint64_t est_vram = dec->is_dds
                            ? dec->dds.total_data_bytes
                            : tex_override_estimate_rgba_vram(dec->w, dec->h, tex_override_calc_mip_levels(dec->w, dec->h));
    uint64_t budget = get_vram_budget();
    if (budget && g_vram_bytes + est_vram > budget) {
        uint64_t target = budget > est_vram ? budget - est_vram : 0;
        evict_lru_to(target);
    }

    VkFormat vu = VK_FORMAT_UNDEFINED, vs = VK_FORMAT_UNDEFINED;
    uint64_t actual_vram = 0;
    TexBackend *alt = dec->is_dds ? upload_decoded_dds(dec, &vu, &vs, &actual_vram)
                                  : upload_decoded_png(dec, &vu, &vs, &actual_vram);
    uint64_t upload_bytes = dec->is_dds ? dec->dds.total_data_bytes : dec->data_len;
    free_decoded(dec);

    if (alt) {
        e->alt = alt;
        e->vk_unorm = vu;
        e->vk_srgb = vs;
        e->vram_bytes = actual_vram;
        e->last_frame = vk_frame_counter();
        g_vram_bytes += actual_vram;
        g_upload_bytes_frame += upload_bytes;
        LOG("[tex-override] loaded %016llx (%ux%u, %u mips, %llu KiB VRAM; total %llu MiB) <- %s\n",
            (unsigned long long)e->hash, alt->width, alt->height, alt->levels,
            (unsigned long long)(actual_vram >> 10), (unsigned long long)(g_vram_bytes >> 20), e->path);
    } else {
        LOG("[tex-override] failed to upload %s\n", e->path);
    }

    pthread_mutex_lock(&g_mu);
    e->state = alt ? OVR_RESIDENT : OVR_FAILED;
    pthread_mutex_unlock(&g_mu);
}

TexBackend *vk_tex_override_backend(const TexBackend *b, bool want_srgb, VkFormat *out_fmt) {
    if (!b || !b->override_id) return NULL;
    uint32_t idx = b->override_id - 1u;
    if (idx >= g_nentries) return NULL;
    OverrideEntry *e = &g_entries[idx];

    // Fast path: already resident on GPU (zero locks).
    if (e->alt) {
        e->last_frame = vk_frame_counter();
        if (out_fmt) *out_fmt = want_srgb ? e->vk_srgb : e->vk_unorm;
        return e->alt;
    }

    uint64_t cur_frame = vk_frame_counter();
    if (cur_frame != g_upload_frame) {
        g_upload_frame = cur_frame;
        g_upload_bytes_frame = 0;
    }

    if (g_sync_mode) {
        if (e->state == OVR_FAILED) return NULL;
        DecodedOverride *dec = decode_override_file(e->path, e->is_dds);
        if (!dec) {
            e->state = OVR_FAILED;
            LOG("[tex-override] failed to load %s\n", e->path);
            return NULL;
        }
        finish_upload(e, dec);
        if (e->alt && out_fmt) *out_fmt = want_srgb ? e->vk_srgb : e->vk_unorm;
        return e->alt;
    }

    ensure_worker_started();
    if (g_sync_mode) return vk_tex_override_backend(b, want_srgb, out_fmt);

    DecodedOverride *ready = NULL;
    pthread_mutex_lock(&g_mu);
    if (e->state == OVR_UNLOADED) {
        if (enqueue_locked(idx)) {
            e->state = OVR_QUEUED;
            pthread_cond_signal(&g_cv);
        }
    } else if (e->state == OVR_DECODED && e->decoded) {
        uint64_t up_sz = e->decoded->is_dds ? e->decoded->dds.total_data_bytes : e->decoded->data_len;
        if (g_upload_bytes_frame == 0 || g_upload_bytes_frame + up_sz <= g_upload_budget_frame) {
            ready = e->decoded;
            e->decoded = NULL;
            if (g_cpu_staged_bytes >= ready->data_len) g_cpu_staged_bytes -= ready->data_len;
            else g_cpu_staged_bytes = 0;
            e->state = OVR_UPLOADING;
            pthread_cond_signal(&g_cv);  // wake worker if it was waiting on CPU_STAGE_CAP
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (ready) {
        finish_upload(e, ready);
        if (e->alt && out_fmt) *out_fmt = want_srgb ? e->vk_srgb : e->vk_unorm;
        return e->alt;
    }
    return NULL;
}

void vk_tex_override_reset(void) {
    pthread_mutex_lock(&g_mu);
    g_generation++;
    g_qhead = g_qtail = 0;
    for (uint32_t i = 0; i < g_nentries; i++) {
        if (g_entries[i].decoded) {
            free_decoded(g_entries[i].decoded);
            g_entries[i].decoded = NULL;
        }
        g_entries[i].state = OVR_UNLOADED;
    }
    g_cpu_staged_bytes = 0;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);

    for (uint32_t i = 0; i < g_nentries; i++) {
        release_alt_backend(g_entries[i].alt);
        g_entries[i].alt = NULL;
        g_entries[i].vram_bytes = 0;
        g_entries[i].last_frame = 0;
    }
    g_vram_bytes = 0;
    free(g_dumped);
    g_dumped = NULL;
    g_dumped_n = 0;
    g_dumped_mask = 0;
}
