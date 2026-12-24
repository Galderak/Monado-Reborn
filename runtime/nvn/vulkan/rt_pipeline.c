// Phase 4: Top-level RT subsystem orchestrator & single lifecycle entry point.
#include "rt_pipeline.h"
#include "rt_coverage.h"

#include "rt_accel.h"
#include "rt_composite.h"
#include "rt_ddgi.h"
#include "rt_denoise.h"
#include "rt_gi.h"
#include "rt_reflect.h"
#include "rt_scene.h"

#include <stdio.h>
#include <stdlib.h>

// Four-way sets bound CPU lookup cost. Only instance metadata is retained here.
// The acceleration cache continues to own and evict all geometry.
enum { RT_HISTORY_SETS = 2048, RT_HISTORY_WAYS = 4, RT_HISTORY_AGE = 1800 };
typedef struct {
    uint64_t mesh, generation, last_seen;
    uint32_t stable;
    float transform[12];
    RtSceneInstanceInput material;
} RtRigidInstance;

typedef struct {
    RtRigidInstance entries[RT_HISTORY_SETS][RT_HISTORY_WAYS];
    float camera[3];
    uint64_t frame;
    bool valid;
} RtRigidHistory;

#ifdef RT_STANDALONE_TEST
typedef struct TexBackend {
    VkImage image;
    VkFormat format;
    uint32_t width, height;
    VkImageAspectFlags aspect;
    VkImageLayout cur_layout;
    VkImageView test_view;
} TexBackend;

typedef struct {
    PFN_vkCmdPipelineBarrier2 barrier2;
} RtTestVkDispatch;

typedef struct {
    VkDevice dev;
    RtTestVkDispatch dispatch;
} RtTestVkG;

extern RtTestVkG g_vk;
extern uint64_t vk_pending_seq(void);
extern uint64_t vk_completed_seq(void);
extern void vkq_drain(void);
extern void vk_end_pass(void);
extern void vk_external_state_changed(void);
extern void vk_tex_transition(VkCommandBuffer cb, TexBackend *b, VkImageLayout want);
extern VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0,
                                 uint32_t nlv, uint32_t ly0, uint32_t nly,
                                 VkComponentMapping sw, VkImageAspectFlags aspect);
#define RT_LOG(...) ((void)0)
#define RT_TIMESTAMP_PERIOD() (1.0f)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#else
#include "vk.h"
#include "../../rt.h"
#include "../../diag/diag.h"
#include <math.h>
#define RT_LOG(...) LOG(__VA_ARGS__)
#define RT_TIMESTAMP_PERIOD() (g_vk.props.limits.timestampPeriod)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#endif

typedef struct {
    bool initialized;
    bool disabled_oom;
    uint64_t retire_seq;
    RtFrameEffects effects;
    bool timing_enabled;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    RtConfig cfg;

    RtRigidHistory *history;
    RtAccel *accel;
    RtScene *scene;
    RtReflect *reflect;
    RtDdgi *ddgi;
    RtGi *gi;
    RtDenoise *denoise;
    RtComposite *composite;

    uint32_t width;
    uint32_t height;
    uint64_t capture_frame;
    bool has_capture_frame;
    float prev_view_proj[16];
    bool has_prev_vp;
    bool debug_view_ready;

    // GPU timestamp query pool (16 timestamps x 3 frames in flight)
    VkQueryPool ts_pool;
    uint32_t ts_frame_slot;
    bool ts_slot_written[RT_TIMING_FRAMES];

    RtPipelineStats stats;
} RtPipelineState;

static RtPipelineState g_rt;

static bool rt_env_timing_enabled(void) {
    if (rt_parse_bool_env(getenv("XCDE_RT_TIMING"), false)) return true;
    const char *gp = getenv("XCDE_GPUPROF");
    return gp && gp[0] && gp[0] != '0';
}

static void rt_transpose4x4(const float rm[16], float cm[16]) {
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            cm[c * 4 + r] = rm[r * 4 + c];
        }
    }
}

static void rt_view3x4_to_col4x4(const float v[12], float cm[16]) {
    float rm[16] = {
        v[0], v[1], v[2],  v[3],
        v[4], v[5], v[6],  v[7],
        v[8], v[9], v[10], v[11],
        0.0f, 0.0f, 0.0f,  1.0f,
    };
    rt_transpose4x4(rm, cm);
}

static void rt_identity4x4(float m[16]) {
    memset(m, 0, sizeof(float) * 16u);
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static bool rt_invert4x4(const float m[16], float out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            a[r][c] = (double)m[c * 4 + r]; // column-major
            a[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    }
    for (int col = 0; col < 4; col++) {
        int piv = col;
        double best = fabs(a[col][col]);
        for (int r = col + 1; r < 4; r++) {
            double v = fabs(a[r][col]);
            if (v > best) { best = v; piv = r; }
        }
        if (best < 1e-12 || !isfinite(best)) return false;
        if (piv != col) {
            for (int c = 0; c < 8; c++) {
                double tmp = a[col][c];
                a[col][c] = a[piv][c];
                a[piv][c] = tmp;
            }
        }
        double inv = 1.0 / a[col][col];
        for (int c = 0; c < 8; c++) a[col][c] *= inv;
        for (int r = 0; r < 4; r++) {
            if (r == col) continue;
            double f = a[r][col];
            for (int c = 0; c < 8; c++) a[r][c] -= f * a[col][c];
        }
    }
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            float val = (float)a[r][c + 4];
            if (!rt_is_finite_f32(val)) return false;
            out[c * 4 + r] = val;
        }
    }
    return true;
}

static void rt_extract_cam_pos(const float view[12], float out[3]) {
    for (int k = 0; k < 3; k++) {
        double p = 0.0;
        for (int r = 0; r < 3; r++) {
            p -= (double)view[r * 4 + k] * (double)view[r * 4 + 3];
        }
        out[k] = rt_sanitize_f32((float)p, 0.0f);
    }
}

static void rt_ts_write(VkCommandBuffer cb, RtTimestampSlot slot) {
    if (!g_rt.timing_enabled || g_rt.ts_pool == VK_NULL_HANDLE) return;
    uint32_t q = g_rt.ts_frame_slot * RT_TIMING_SLOTS + (uint32_t)slot;
    vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_rt.ts_pool, q);
}

static void rt_ts_readback(uint32_t slot_idx) {
    if (!g_rt.timing_enabled || g_rt.ts_pool == VK_NULL_HANDLE || !g_rt.ts_slot_written[slot_idx]) return;
    uint64_t ts[RT_TIMING_SLOTS];
    memset(ts, 0, sizeof(ts));
    VkResult r = vkGetQueryPoolResults(g_vk.dev, g_rt.ts_pool,
                                       slot_idx * RT_TIMING_SLOTS, RT_TIMING_SLOTS,
                                       sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    if (r != VK_SUCCESS) return;
    double ns_per_tick = (double)RT_TIMESTAMP_PERIOD();
    if (ns_per_tick <= 0.0 || !isfinite(ns_per_tick)) ns_per_tick = 1.0;
    static const RtTimestampSlot pairs[7][2] = {
        { RT_TS_TLAS_BEGIN, RT_TS_TLAS_END },
        { RT_TS_DDGI_BEGIN, RT_TS_DDGI_END },
        { RT_TS_REFL_BEGIN, RT_TS_REFL_END },
        { RT_TS_GI_BEGIN, RT_TS_GI_END },
        { RT_TS_DENOISE_BEGIN, RT_TS_DENOISE_END },
        { RT_TS_UPSAMPLE_BEGIN, RT_TS_UPSAMPLE_END },
        { RT_TS_COMPOSITE_BEGIN, RT_TS_COMPOSITE_END },
    };
    for (int i = 0; i < 7; i++) {
        uint64_t a = ts[pairs[i][0]];
        uint64_t b = ts[pairs[i][1]];
        g_rt.stats.pass_ms[i] = (b >= a) ? (float)((double)(b - a) * ns_per_tick * 1e-6) : 0.0f;
    }
    if (g_rt.stats.frames_executed > 0u && (g_rt.stats.frames_executed % 60u) == 0u) {
        RT_LOG("[rt] ms: tlas=%.2f ddgi=%.2f refl=%.2f gi=%.2f denoise=%.2f up=%.2f comp=%.2f\n",
               g_rt.stats.pass_ms[0], g_rt.stats.pass_ms[1], g_rt.stats.pass_ms[2],
               g_rt.stats.pass_ms[3], g_rt.stats.pass_ms[4], g_rt.stats.pass_ms[5],
               g_rt.stats.pass_ms[6]);
    }
}

static void rt_disable_on_oom(const char *reason) {
    (void)reason;
    RT_LOG("[rt] disabling RT subsystem after allocation failure: %s\n", reason ? reason : "oom");
    // A live resize can fail while commands referencing the previous frame
    // are still recording. Retire the entire subsystem after that submission.
    if (g_rt.initialized) g_rt.retire_seq = vk_pending_seq();
    else rt_shutdown();
    g_rt.disabled_oom = true;
    g_rt.stats.disabled_oom = true;
}

static VkImageView rt_tex_view(TexBackend *b) {
    if (!b || b->image == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    VkComponentMapping sw = {
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
    };
    VkImageAspectFlags aspect = b->aspect ? b->aspect : VK_IMAGE_ASPECT_COLOR_BIT;
    // Vulkan forbids sampling a VkImageView that combines DEPTH_BIT and STENCIL_BIT.
    if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT) aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0u, 1u, 0u, 1u, sw, aspect);
}

bool rt_init_with(const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg) {
    rt_shutdown();
    g_rt.disabled_oom = false;
    g_rt.stats.disabled_oom = false;

    if (cfg) {
        g_rt.cfg = *cfg;
    } else {
        rt_config_defaults(&g_rt.cfg);
        rt_config_apply_env(&g_rt.cfg);
    }

    if (!caps || !caps->supported) {
        RT_LOG("[rt] ray query unavailable on this device\n");
        return false;
    }

    g_rt.caps = *caps;
    if (dispatch) g_rt.dispatch = *dispatch;
    g_rt.timing_enabled = rt_env_timing_enabled();

    g_rt.accel = rt_accel_create();
    g_rt.scene = rt_scene_create();
    g_rt.reflect = rt_reflect_create();
    g_rt.ddgi = rt_ddgi_create();
    g_rt.gi = rt_gi_create();
    g_rt.denoise = rt_denoise_create();
    g_rt.composite = rt_composite_create();
    if (!g_rt.accel || !g_rt.scene || !g_rt.reflect || !g_rt.ddgi ||
        !g_rt.gi || !g_rt.denoise || !g_rt.composite) {
        rt_disable_on_oom("submodule alloc");
        return false;
    }

    if (!rt_accel_init(g_rt.accel, &g_rt.caps, &g_rt.dispatch, NULL) ||
        !rt_scene_init(g_rt.scene, &g_rt.caps, &g_rt.dispatch, NULL) ||
        !rt_reflect_init(g_rt.reflect, &g_rt.caps, &g_rt.dispatch, &g_rt.cfg) ||
        !rt_ddgi_init(g_rt.ddgi, &g_rt.caps, &g_rt.dispatch, NULL, &g_rt.cfg) ||
        !rt_gi_init(g_rt.gi, &g_rt.caps, &g_rt.dispatch, &g_rt.cfg) ||
        !rt_denoise_init(g_rt.denoise, &g_rt.caps, &g_rt.dispatch, &g_rt.cfg) ||
        !rt_composite_init(g_rt.composite, &g_rt.caps, &g_rt.dispatch, &g_rt.cfg)) {
        rt_disable_on_oom("submodule init");
        return false;
    }

    if (g_rt.timing_enabled) {
        VkQueryPoolCreateInfo qp_ci = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = RT_TIMING_SLOTS * RT_TIMING_FRAMES,
        };
        if (vkCreateQueryPool(g_vk.dev, &qp_ci, NULL, &g_rt.ts_pool) != VK_SUCCESS) {
            g_rt.ts_pool = VK_NULL_HANDLE;
            g_rt.timing_enabled = false;
        }
    }

    g_rt.has_prev_vp = false;
    g_rt.debug_view_ready = false;
#ifndef RT_STANDALONE_TEST
    rt_sample_init(g_rt.dispatch.get_buf_address);
#endif
    g_rt.initialized = true;
    g_rt.stats.initialized = true;
    return true;
}

bool rt_init(void) {
#ifdef RT_STANDALONE_TEST
    return false;
#else
    RtConfig cfg;
    rt_config_defaults(&cfg);
    rt_config_apply_env(&cfg);
    return rt_init_with(&g_vk.rt_caps, &g_vk.rt_dispatch, &cfg);
#endif
}

void rt_shutdown(void) {
#ifndef RT_STANDALONE_TEST
    rt_sample_destroy();
#endif
    if (g_rt.ts_pool != VK_NULL_HANDLE && g_vk.dev != VK_NULL_HANDLE) {
        vkDestroyQueryPool(g_vk.dev, g_rt.ts_pool, NULL);
        g_rt.ts_pool = VK_NULL_HANDLE;
    }
    rt_composite_free(g_rt.composite);
    rt_denoise_free(g_rt.denoise);
    rt_gi_free(g_rt.gi);
    rt_ddgi_free(g_rt.ddgi);
    rt_reflect_free(g_rt.reflect);
    rt_scene_free(g_rt.scene);
    free(g_rt.history);
    rt_accel_free(g_rt.accel);
    memset(&g_rt, 0, sizeof(g_rt));
}

RtFrameEffects rt_finish_frame(void) {
    RtFrameEffects effects = g_rt.effects;
    g_rt.effects = (RtFrameEffects){0};
    if (g_rt.retire_seq && vk_completed_seq() >= g_rt.retire_seq) {
        rt_shutdown();
        g_rt.disabled_oom = g_rt.stats.disabled_oom = true;
    }
    if (!rt_active()) return (RtFrameEffects){0};
    effects.gi &= g_rt.cfg.rt_gi;
    effects.shadows &= effects.gi;
    effects.reflections &= g_rt.cfg.rt_reflections;
    return effects;
}

void rt_reset(void) {
    g_rt.effects = (RtFrameEffects){0};
    if (!g_rt.initialized || g_rt.disabled_oom) return;
    free(g_rt.history);
    g_rt.history = NULL;
    g_rt.has_capture_frame = false;
    g_rt.stats.retained_instances = 0;
    rt_accel_reset(g_rt.accel);
    rt_scene_reset(g_rt.scene);
    rt_ddgi_reset(g_rt.ddgi);
    rt_denoise_reset(g_rt.denoise);
    g_rt.has_prev_vp = false;
    g_rt.debug_view_ready = false;
    g_rt.stats.resets++;
}

void rt_on_resize(uint32_t width, uint32_t height) {
    if (!g_rt.initialized || g_rt.disabled_oom || width == 0u || height == 0u) return;
    // Do not eagerly allocate ~25 RT render targets when RT is disabled.
    if (!rt_active()) {
        g_rt.width = 0u;
        g_rt.height = 0u;
        g_rt.stats.width = 0u;
        g_rt.stats.height = 0u;
        g_rt.debug_view_ready = false;
        return;
    }
    bool half = g_rt.cfg.half_res;
    if (!rt_reflect_resize(g_rt.reflect, width, height, half) ||
        !rt_gi_resize(g_rt.gi, width, height, half) ||
        !rt_denoise_resize(g_rt.denoise, width, height, half) ||
        !rt_composite_resize(g_rt.composite, width, height, half)) {
        rt_disable_on_oom("resize targets");
        return;
    }
    g_rt.width = width;
    g_rt.height = height;
    g_rt.stats.width = width;
    g_rt.stats.height = height;
    g_rt.stats.resizes++;
    g_rt.debug_view_ready = false;
}

bool rt_active(void) {
    if (!g_rt.initialized || g_rt.disabled_oom) return false;
    return g_rt.cfg.rt_gi || g_rt.cfg.rt_reflections || g_rt.cfg.debug_view != DEBUG_RT_OFF;
}

bool rt_capturing_scene(void) {
    return rt_active();
}

void rt_texture_gone(const TexBackend *b) {
    if (!g_rt.initialized || !b) return;
    rt_scene_texture_gone(g_rt.scene, b);
    if (!g_rt.history) return;
    for (unsigned i = 0; i < RT_HISTORY_SETS; ++i) {
        for (unsigned j = 0; j < RT_HISTORY_WAYS; ++j) {
            RtRigidInstance *r = &g_rt.history->entries[i][j];
            if (r->material.albedo_tex == b || r->material.material_tex == b) r->stable = 0;
            for (unsigned k = 0; k < RT_MAP_COUNT; ++k)
                if (r->material.surface.maps[k] == b) r->stable = 0;
        }
    }
}

static bool rt_wants_reflections(void) {
    return g_rt.cfg.rt_reflections || g_rt.cfg.debug_view == DEBUG_RT_REFLECTIONS_RAW ||
           g_rt.cfg.debug_view == DEBUG_RT_REFLECTIONS_DENOISED;
}

static bool rt_wants_gi(void) {
    return g_rt.cfg.rt_gi || g_rt.cfg.debug_view == DEBUG_RT_GI_RAW ||
           g_rt.cfg.debug_view == DEBUG_RT_GI_DENOISED;
}

static bool rt_same_placement(const float *a, const float *b) {
    // Undoing the view matrix introduces sub-millimetre roundoff.
    for (unsigned k = 0; k < 12; ++k)
        if (fabsf(a[k] - b[k]) > (k % 4 == 3 ? 0.003f : 0.00002f)) return false;
    return true;
}

static void rt_remember_rigid(const RtDrawCapture *d, uint64_t generation, const RtSceneInstanceInput *si) {
    if (!d->rigid_environment || d->is_dynamic || (d->surface.known & (RT_WATER_TINT | RT_REFLECTED_WATER)) || !generation ||
        !(rt_wants_reflections() || rt_wants_gi())) return;
    if (!g_rt.history) {
        g_rt.history = calloc(1, sizeof(*g_rt.history));
        if (!g_rt.history) return;
    }
    // The guest rotates its instance buffers. Key by the actual placement, never the transient address.
    uint64_t hash = d->mesh_key;
    for (unsigned i = 3; i < 12; i += 4) {
        float pos = d->transform[i];
        if (!isfinite(pos) || fabsf(pos) > 1e6f) return;
        hash = (hash ^ (uint32_t)(int32_t)roundf(pos * 8.0f)) * 0x9e3779b97f4a7c15ull;
    }
    RtRigidInstance *set = g_rt.history->entries[(hash >> 32) % RT_HISTORY_SETS];
    RtRigidInstance *r = set;
    uint64_t frame = g_rt.capture_frame;
    for (unsigned j = 0; j < RT_HISTORY_WAYS; ++j) {
        if (set[j].mesh == d->mesh_key && rt_same_placement(set[j].transform, d->transform)) {
            r = &set[j];
            break;
        }
        if (!set[j].stable || set[j].last_seen < r->last_seen) r = &set[j];
    }
    if (!r->stable || r->generation != generation ||
        !rt_same_placement(r->transform, d->transform) || frame - r->last_seen > RT_HISTORY_AGE) {
        r->stable = 1;
    } else if (frame != r->last_seen && r->stable < 2) {
        r->stable = frame == r->last_seen + 1 ? r->stable + 1 : 1;
    }
    r->mesh = d->mesh_key;
    r->generation = generation;
    r->last_seen = frame;
    memcpy(r->transform, d->transform, sizeof(r->transform));
    r->material = *si;
    r->material.surface.draw_key = 0; // guest addresses can be reused next frame
}

static void rt_restore_rigid(const RtGbufferInput *gb) {
    RtRigidHistory *h = g_rt.history;
    g_rt.stats.retained_instances = 0;
    if (!h) return;
    float cam[3] = {0};
    if (gb->camera.ok) rt_extract_cam_pos(gb->camera.view, cam);
    float dx = cam[0] - h->camera[0], dy = cam[1] - h->camera[1], dz = cam[2] - h->camera[2];
    bool valid = gb->camera.ok && (rt_wants_reflections() || rt_wants_gi()) && g_rt.capture_frame == gb->frame_index;
    bool continuous = valid && h->valid && gb->frame_index == h->frame + 1 &&
                      dx * dx + dy * dy + dz * dz < 32.0f * 32.0f;
    h->valid = valid;
    h->frame = gb->frame_index;
    memcpy(h->camera, cam, sizeof(cam));
    for (unsigned i = 0; i < RT_HISTORY_SETS; ++i) {
        for (unsigned j = 0; j < RT_HISTORY_WAYS; ++j) {
            RtRigidInstance *r = &h->entries[i][j];
            if (!r->stable) continue;
            uint64_t age = gb->frame_index - r->last_seen;
            float rdx = r->transform[3] - cam[0];
            float rdy = r->transform[7] - cam[1];
            float rdz = r->transform[11] - cam[2];
            if (!continuous || age > RT_HISTORY_AGE || (rdx * rdx + rdy * rdy + rdz * rdz > 720.0f * 720.0f)) {
                r->stable = valid && !age ? 1 : 0;
                continue;
            }
            if (!age || r->stable < 2) continue;
            if (rt_accel_reuse_static(g_rt.accel, r->mesh, r->generation, r->transform, r->material.is_opaque) < 0) {
                r->stable = 0;
                continue;
            }
            rt_scene_register_instance(g_rt.scene, &r->material);
            ++g_rt.stats.retained_instances;
        }
    }
}

void rt_begin_capture_frame(uint64_t frame_index) {
    if (!rt_active()) return;
    if (!g_rt.has_capture_frame || g_rt.capture_frame != frame_index) {
        g_rt.capture_frame = frame_index;
        g_rt.has_capture_frame = true;
        rt_accel_begin_frame(g_rt.accel, frame_index);
        rt_scene_begin_frame(g_rt.scene);
    }
}

void rt_capture_draw(const RtDrawCapture *draw) {
    if (!rt_active() || !draw) return;
    int32_t inst_idx = rt_accel_submit_draw(g_rt.accel, draw);
    if (inst_idx < 0) return;
    ++rt_cov.accepted;
    rt_cov.base_color += draw->albedo_tex || (draw->surface.known & (RT_HAS_COLOR | RT_VERTEX_PAINT));
    rt_cov.metal += draw->surface.layer.property || draw->surface.maps[RT_METAL] || (draw->surface.known & RT_HAS_METAL);
    rt_cov.smooth += draw->surface.layer.property || draw->surface.maps[RT_SMOOTH] || (draw->surface.known & RT_HAS_SMOOTH);
    rt_cov.normal_map += draw->material_tex != NULL;
    rt_cov.cutout += !draw->is_opaque;
    RtInstanceGeomInfo geom;
    memset(&geom, 0, sizeof(geom));
    rt_accel_instance_geom(g_rt.accel, (uint32_t)inst_idx, &geom);
    RtSceneInstanceInput si = {
        .vb_bda = geom.vb_bda,
        .ib_bda = geom.ib_bda,
        .vertex_stride = geom.vertex_stride ? geom.vertex_stride : draw->vertex_stride,
        .pos_offset = geom.pos_offset ? geom.pos_offset : draw->pos_offset,
        .normal_offset = geom.normal_offset ? geom.normal_offset : draw->normal_offset,
        .uv_offset = geom.uv_offset ? geom.uv_offset : draw->uv_offset,
        .uv_stride = draw->uv_stride,
        .uv_base = draw->uv_stride ? draw->vertex_count * draw->vertex_stride : 0,
        .attr_formats = rt_pack_attr_fmts(geom.pos_format ? geom.pos_format : draw->pos_format,
                                          geom.normal_format ? geom.normal_format : draw->normal_format,
                                          geom.uv_format ? geom.uv_format : draw->uv_format),
        .index_type = draw->index_type,
        .is_opaque = draw->is_opaque,
        .alpha_func = draw->alpha_func,
        .alpha_ref = draw->alpha_ref,
        .albedo_format = draw->albedo_tex ? draw->albedo_tex->format : VK_FORMAT_UNDEFINED,
        .material_format = draw->material_tex ? draw->material_tex->format : VK_FORMAT_UNDEFINED,
        .has_normal = draw->normal_format != VK_FORMAT_UNDEFINED,
        .has_uv = draw->uv_format != VK_FORMAT_UNDEFINED,
        .albedo_tex = draw->albedo_tex,
        .material_tex = draw->material_tex,
        .surface = draw->surface,
        .base_color = { draw->base_color[0], draw->base_color[1], draw->base_color[2], draw->base_color[3] },
        .roughness = draw->roughness,
        .metallic = draw->metallic,
        .emissive_scale = draw->emissive_scale,
    };
    // The paint-only pose has no UV. Point the auxiliary stream at the
    // RGBA8 array following the position, skin-index and matrix blocks.
    if (draw->paint_vb) {
        si.uv_base += draw->vertex_count * draw->uv_stride + draw->palette_bytes;
        si.uv_stride = 4;
    }
    rt_scene_register_instance(g_rt.scene, &si);
    rt_remember_rigid(draw, geom.generation, &si);
    g_rt.stats.draws_captured++;
}

void rt_execute_frame(VkCommandBuffer cb, const RtGbufferInput *gb) {
    g_rt.debug_view_ready = false;
    g_rt.effects = (RtFrameEffects){0};
    if (!rt_active() || cb == VK_NULL_HANDLE || !gb || !gb->depth || !gb->normal || !gb->material_etc) {
        return;
    }
    uint32_t fw = gb->depth->width;
    uint32_t fh = gb->depth->height;
    if (fw == 0u || fh == 0u) return;

    if (fw != g_rt.width || fh != g_rt.height) {
        rt_on_resize(fw, fh);
        if (!g_rt.initialized || g_rt.disabled_oom) return;
    }

    uint32_t tw = 0u, th = 0u;
    rt_gi_calc_dims(fw, fh, g_rt.cfg.half_res, &tw, &th);

    vk_end_pass();

    // Queue all layout transitions (G-Buffer, lighting, and active bindless textures) through vkq,
    // then drain vkq once so all subsequent direct RT commands execute synchronously in exact order.
    vk_tex_transition(cb, gb->depth, VK_IMAGE_LAYOUT_GENERAL);
    vk_tex_transition(cb, gb->normal, VK_IMAGE_LAYOUT_GENERAL);
    vk_tex_transition(cb, gb->material_etc, VK_IMAGE_LAYOUT_GENERAL);
    if (gb->albedo) vk_tex_transition(cb, gb->albedo, VK_IMAGE_LAYOUT_GENERAL);
    if (gb->velocity) vk_tex_transition(cb, gb->velocity, VK_IMAGE_LAYOUT_GENERAL);
    if (gb->lighting) vk_tex_transition(cb, gb->lighting, VK_IMAGE_LAYOUT_GENERAL);
    rt_restore_rigid(gb);
    if (gb->shadow_mask) vk_tex_transition(cb, gb->shadow_mask, VK_IMAGE_LAYOUT_GENERAL);
    rt_scene_transition_bindless(g_rt.scene, cb);
    vkq_drain();

    if (g_rt.timing_enabled && g_rt.ts_pool != VK_NULL_HANDLE) {
        uint32_t read_slot = (g_rt.ts_frame_slot + 1u) % RT_TIMING_FRAMES;
        rt_ts_readback(read_slot);
        vkCmdResetQueryPool(cb, g_rt.ts_pool, g_rt.ts_frame_slot * RT_TIMING_SLOTS, RT_TIMING_SLOTS);
        rt_ts_write(cb, RT_TS_FRAME_START);
    }

    VkImageView depth_v = rt_tex_view(gb->depth);
    VkImageView norm_v = rt_tex_view(gb->normal);
    VkImageView etc_v = rt_tex_view(gb->material_etc);
    VkImageView alb_v = gb->albedo ? rt_tex_view(gb->albedo) : VK_NULL_HANDLE;
    VkImageView vel_v = gb->velocity ? rt_tex_view(gb->velocity) : VK_NULL_HANDLE;
    VkImageView light_v = gb->lighting ? rt_tex_view(gb->lighting) : VK_NULL_HANDLE;

    // Build camera matrices (row-major game CB -> column-major GLSL mat4)
    float view_cm[16], proj_cm[16], vp_cm[16], inv_vp_cm[16];
    float cam_pos[3] = { 0.0f, 0.0f, 0.0f };
    if (gb->camera.ok) {
        rt_view3x4_to_col4x4(gb->camera.view, view_cm);
        rt_transpose4x4(gb->camera.proj, proj_cm);
        rt_transpose4x4(gb->camera.viewproj, vp_cm);
        if (!rt_invert4x4(vp_cm, inv_vp_cm)) rt_identity4x4(inv_vp_cm);
        rt_extract_cam_pos(gb->camera.view, cam_pos);
    } else {
        rt_identity4x4(view_cm);
        rt_identity4x4(proj_cm);
        rt_identity4x4(vp_cm);
        rt_identity4x4(inv_vp_cm);
    }

    // 1. TLAS Update
    const float lbl_tlas[4] = { 0.25f, 0.65f, 0.95f, 1.0f };
    RT_GP_MARK(cb, "rt: tlas update");
    vkq_drain();
    rt_cmd_label_begin(&g_rt.dispatch, cb, "RT: TLAS Update", lbl_tlas);
    rt_ts_write(cb, RT_TS_TLAS_BEGIN);
    bool has_tlas = rt_accel_build_tlas(g_rt.accel, cb);
    rt_ts_write(cb, RT_TS_TLAS_END);
    rt_cmd_label_end(&g_rt.dispatch, cb);
#ifndef RT_STANDALONE_TEST
    if (g_rt.timing_enabled && (g_rt.stats.frames_executed < 3u || (g_rt.stats.frames_executed % 120u) == 0u)) {
        const RtAccelStats *as = rt_accel_stats(g_rt.accel);
        const RtSceneStats *ss = rt_scene_stats(g_rt.scene);
        if (as) RT_LOG("[rt-cache] frame %llu: builds=%llu refits=%llu evictions=%llu\n",
                       (unsigned long long)gb->frame_index, (unsigned long long)as->rebuilds,
                       (unsigned long long)as->refits, (unsigned long long)as->evictions);
        RT_LOG("[rt-diag] frame %llu (exec %llu): %ux%u (trace %ux%u) has_tlas=%d insts=%u retained=%u blas=%u texs=%u cam_ok=%d cam=(%.1f,%.1f,%.1f) dm1=%d\n",
               (unsigned long long)gb->frame_index, (unsigned long long)g_rt.stats.frames_executed,
               fw, fh, tw, th, (int)has_tlas,
               as ? as->tlas_instances : 0u, g_rt.stats.retained_instances, as ? as->blas_count : 0u,
               ss ? ss->bindless_used : 0u, (int)gb->camera.ok, cam_pos[0], cam_pos[1], cam_pos[2], (int)gb->depth_minus_one);
    }
#endif

    VkAccelerationStructureKHR tlas = has_tlas ? rt_accel_tlas(g_rt.accel) : VK_NULL_HANDLE;

    // Upload scene metadata & UBO
    RtSceneFrameParams sp;
    memset(&sp, 0, sizeof(sp));
    memcpy(sp.view, view_cm, sizeof(sp.view));
    memcpy(sp.proj, proj_cm, sizeof(sp.proj));
    memcpy(sp.inv_view_proj, inv_vp_cm, sizeof(sp.inv_view_proj));
    if (g_rt.has_prev_vp) memcpy(sp.prev_view_proj, g_rt.prev_view_proj, sizeof(sp.prev_view_proj));
    else memcpy(sp.prev_view_proj, vp_cm, sizeof(sp.prev_view_proj));
    memcpy(sp.cam_pos, cam_pos, sizeof(cam_pos));
#ifdef RT_STANDALONE_TEST
    sp.time_sec = (float)((double)(gb->frame_index % 122880ull) * (1.0 / 30.0));
#else
    if (diag_deterministic()) {
        sp.time_sec = (float)((double)(gb->frame_index % 122880ull) * (1.0 / 30.0));
    } else {
        static uint64_t rt_t0_ns = 0;
        uint64_t now_ns = plat_now_ns();
        if (!rt_t0_ns) rt_t0_ns = now_ns;
        sp.time_sec = (float)fmod((double)(now_ns - rt_t0_ns) * 1e-9, 4096.0);
    }
#endif
    memcpy(sp.sun_dir, gb->sun_dir, sizeof(sp.sun_dir));
    memcpy(sp.shadow_dir, gb->shadow_dir, sizeof(sp.shadow_dir));
    sp.has_shadow_dir = gb->has_shadow_dir;
    memcpy(sp.points, gb->points, sizeof(sp.points));
    memcpy(sp.sun_color, gb->sun_color, sizeof(sp.sun_color));
    if (gb->has_sky_env) {
        memcpy(sp.sky_zenith, gb->sky_zenith, sizeof(sp.sky_zenith));
        memcpy(sp.sky_horizon, gb->sky_horizon, sizeof(sp.sky_horizon));
        memcpy(sp.sky_ground, gb->sky_ground, sizeof(sp.sky_ground));
    } else {
        sp.sky_zenith[0] = 0.04f; sp.sky_zenith[1] = 0.09f; sp.sky_zenith[2] = 0.20f;
        sp.sky_horizon[0] = 0.15f; sp.sky_horizon[1] = 0.19f; sp.sky_horizon[2] = 0.25f;
        sp.sky_ground[0] = 0.045f; sp.sky_ground[1] = 0.042f; sp.sky_ground[2] = 0.038f;
    }
    sp.max_dist = 256.0f;
    sp.cone_spread = 0.01f;
    sp.roughness_cutoff = g_rt.cfg.roughness_cutoff;
    sp.fade_width = 0.15f;
    sp.firefly_clamp = g_rt.cfg.firefly_clamp;
    sp.env_intensity = 1.0f;
    sp.full_width = fw;
    sp.full_height = fh;
    sp.trace_width = tw;
    sp.trace_height = th;
    sp.frame_index = (uint32_t)gb->frame_index;
    sp.depth_minus_one = gb->depth_minus_one;
    sp.ddgi_enabled = g_rt.cfg.rt_ddgi;
    sp.half_res = g_rt.cfg.half_res;
    VkImageView shadow_v = gb->shadow_mask ? rt_tex_view(gb->shadow_mask) : VK_NULL_HANDLE;
    bool do_gi_early = has_tlas && rt_wants_gi();
    sp.has_shadow = shadow_v != VK_NULL_HANDLE || do_gi_early;
    sp.rt_shadows = do_gi_early;
    sp.has_lit = (light_v != VK_NULL_HANDLE);
    sp.debug_view = g_rt.cfg.debug_view;
#ifndef RT_STANDALONE_TEST
    sp.water_tlas = rt_accel_water_address(g_rt.accel);
    sp.counters = rt_sample_begin(gb->frame_index + 1);
    if (rt_sample_enabled()) {
        rt_cov.yaw = atan2f(gb->camera.view[8], gb->camera.view[10]) * 57.29578f;
        rt_cov.light = gb->sun_color[0];
    }
#endif
    rt_scene_set_frame_views(g_rt.scene, depth_v, light_v);
    rt_scene_set_shadow_view(g_rt.scene, shadow_v);
    bool uploaded = rt_scene_upload(g_rt.scene, &sp);
    rt_cov.inputs = rt_cov.inputs && uploaded && light_v && depth_v && norm_v && etc_v;
    rt_cov.tlas = has_tlas;
    rt_cov.camera = gb->camera.ok;
    rt_cov.sun = gb->sun_dir[3] > 0.0f;
    rt_cov.shadow = sp.has_shadow;
#ifndef RT_STANDALONE_TEST
    const RtAccelStats *acc = rt_accel_stats(g_rt.accel);
    rt_cov.instances = acc->tlas_instances;
    rt_cov.blas = acc->blas_count;
    rt_cov.retained = g_rt.stats.retained_instances;
    rt_cov.textures = rt_scene_stats(g_rt.scene)->bindless_used;
#endif

    VkImageView dbg_v = rt_composite_ensure_debug_target(g_rt.composite, fw, fh);

    // Ensure DDGI Set 2 atlases are created & transitioned out of UNDEFINED even when rt_ddgi == false.
    bool ready = uploaded && has_tlas && tlas && depth_v && norm_v && etc_v &&
                 rt_ddgi_ensure_ready(g_rt.ddgi, cb);
    RtDdgiBindings ddgi_b = ready ? rt_ddgi_bindings(g_rt.ddgi) : (RtDdgiBindings){0};

    // Phase 1 / Phase 2 direct debug modes
    RtDebugView dv = g_rt.cfg.debug_view;
    if (ready && (dv == DEBUG_RT_HIT_NORMALS || dv == DEBUG_RT_RAY_DISTANCE) && dbg_v != VK_NULL_HANDLE) {
        rt_composite_prepare_debug(g_rt.composite, cb);
        RtDiagParams dp = {
            .depth_view = depth_v,
            .normal_view = norm_v,
            .out_view = dbg_v,
            .meta_buf = rt_scene_meta_buffer(g_rt.scene),
            .meta_size = rt_scene_meta_size(g_rt.scene),
            .width = fw,
            .height = fh,
            .has_view = gb->camera.ok,
            .cam_pos = { cam_pos[0], cam_pos[1], cam_pos[2] },
            .max_dist = 256.0f,
            .debug_view = dv,
            .depth_minus_one = gb->depth_minus_one,
            .cast_reflect = false,
        };
        memcpy(dp.inv_view_proj, inv_vp_cm, sizeof(dp.inv_view_proj));
        memcpy(dp.view_3x4, gb->camera.view, sizeof(dp.view_3x4));
        g_rt.debug_view_ready = rt_accel_record_diag(g_rt.accel, cb, &dp);
        if (g_rt.debug_view_ready) rt_composite_finish_debug(g_rt.composite, cb);
    } else if (ready && dv == DEBUG_RT_RAW_HIT_RADIANCE && dbg_v != VK_NULL_HANDLE) {
        rt_composite_prepare_debug(g_rt.composite, cb);
        RtScenePassViews pv = {
            .depth_view = depth_v,
            .normal_view = norm_v,
            .material_etc_view = etc_v,
            .env_cube_view = VK_NULL_HANDLE,
            .lit_view = light_v,
            .out_view = dbg_v,
            .ddgi_dsl = ddgi_b.layout,
            .ddgi_set = ddgi_b.set,
        };
        g_rt.debug_view_ready = rt_scene_record_raw_radiance(g_rt.scene, cb, tlas, &pv);
        if (g_rt.debug_view_ready) rt_composite_finish_debug(g_rt.composite, cb);
    }

    bool do_gi = ready && rt_wants_gi();
    bool do_refl = ready && rt_wants_reflections();
    bool do_ddgi = ready && ((g_rt.cfg.rt_ddgi && (do_gi || do_refl)) || dv == DEBUG_DDGI_PROBES);

    // 1.5 Dedicated Full-Res Hardware RT Directional Shadows (replaces XCDE's raster shadow maps).
    // Runs first so DDGI, reflections, water, GI bounces, and composite all see real RT shadows.
    bool has_rt_shadows = false;
    if (do_gi) {
        RtGiViews sv = {
            .reset_history = !g_rt.has_prev_vp || !gb->camera.ok,
            .depth_view = depth_v,
            .normal_view = norm_v,
            .material_etc_view = etc_v,
            .env_cube_view = VK_NULL_HANDLE,
            .lit_view = light_v,
            .velocity_view = vel_v,
        };
        has_rt_shadows = rt_gi_record_shadow(g_rt.gi, cb, g_rt.scene, g_rt.ddgi, tlas, &sv, &g_rt.cfg);
        if (has_rt_shadows) {
            VkImageView rt_sv = rt_gi_shadow_view(g_rt.gi);
            has_rt_shadows = rt_sv != VK_NULL_HANDLE;
            if (has_rt_shadows) {
                shadow_v = rt_sv;
                rt_scene_set_shadow_view(g_rt.scene, shadow_v);
            }
        }
    }

    // 2. DDGI Update
    rt_ts_write(cb, RT_TS_DDGI_BEGIN);
    if (do_ddgi) {
        rt_cov.ddgi = rt_ddgi_update(g_rt.ddgi, cb, g_rt.scene, tlas, VK_NULL_HANDLE,
                       cam_pos, (uint32_t)gb->frame_index, &g_rt.cfg);
        if (!rt_cov.ddgi) do_gi = do_refl = false;
        ddgi_b = rt_ddgi_bindings(g_rt.ddgi);
    }
    rt_ts_write(cb, RT_TS_DDGI_END);

    if (do_ddgi && rt_cov.ddgi && dv == DEBUG_DDGI_PROBES && dbg_v != VK_NULL_HANDLE) {
        rt_composite_prepare_debug(g_rt.composite, cb);
        g_rt.debug_view_ready = rt_ddgi_record_debug(g_rt.ddgi, cb, g_rt.scene,
                                                     depth_v, light_v ? light_v : norm_v,
                                                     dbg_v, fw, fh);
        if (g_rt.debug_view_ready) rt_composite_finish_debug(g_rt.composite, cb);
    }

    // 3. RT Reflections (wired to DDGI Set 2 for multi-bounce indirect lighting on reflection hits)
    rt_ts_write(cb, RT_TS_REFL_BEGIN);
    if (do_refl) {
        RtReflectViews rv = {
            .reset_history = !g_rt.has_prev_vp || !gb->camera.ok,
            .depth_view = depth_v,
            .normal_view = norm_v,
            .material_etc_view = etc_v,
            .env_cube_view = VK_NULL_HANDLE,
            .lit_view = light_v,
            .ddgi_dsl = ddgi_b.layout,
            .ddgi_set = ddgi_b.set,
        };
        do_refl = rt_reflect_record(g_rt.reflect, cb, g_rt.scene, tlas, &rv, &g_rt.cfg);
    }
    rt_ts_write(cb, RT_TS_REFL_END);

    // 4. RTGI 1st-Bounce
    rt_ts_write(cb, RT_TS_GI_BEGIN);
    if (do_gi) {
        RtGiViews gv = {
            .reset_history = !g_rt.has_prev_vp || !gb->camera.ok,
            .shadow_view = shadow_v,
            .depth_view = depth_v,
            .normal_view = norm_v,
            .material_etc_view = etc_v,
            .env_cube_view = VK_NULL_HANDLE,
            .lit_view = light_v,
        };
        do_gi = rt_gi_record(g_rt.gi, cb, g_rt.scene, g_rt.ddgi, tlas, &gv, &g_rt.cfg);
    }
    rt_ts_write(cb, RT_TS_GI_END);

    rt_cov.gi = do_gi;
    rt_cov.reflections = do_refl;

    // A failed pass can still own a view from an earlier frame.
    if ((!do_gi && (dv == DEBUG_RT_GI_RAW || dv == DEBUG_RT_GI_DENOISED)) ||
        (!do_refl && (dv == DEBUG_RT_REFLECTIONS_RAW || dv == DEBUG_RT_REFLECTIONS_DENOISED)))
        dv = DEBUG_RT_OFF;

    // 5. SVGF Denoiser
    rt_ts_write(cb, RT_TS_DENOISE_BEGIN);
    bool did_denoise = false;
    if (do_gi || do_refl || dv == DEBUG_MOTION_VECTORS) {
        RtDenoiseInput di = {
            .counters = sp.counters,
            .depth_view = depth_v,
            .normal_view = norm_v,
            .material_etc_view = etc_v,
            .velocity_view = vel_v,
            .raw_gi_view = do_gi ? rt_gi_raw_view(g_rt.gi) : VK_NULL_HANDLE,
            .raw_refl_view = do_refl ? rt_reflect_raw_view(g_rt.reflect) : VK_NULL_HANDLE,
            .do_gi = do_gi,
            .do_refl = do_refl,
            .depth_minus_one = gb->depth_minus_one,
            .frame_index = (uint32_t)gb->frame_index,
        };
        memcpy(di.cur_view, gb->camera.view, sizeof(di.cur_view));
        memcpy(di.cur_view_proj, vp_cm, sizeof(di.cur_view_proj));
        memcpy(di.inv_view_proj, inv_vp_cm, sizeof(di.inv_view_proj));
        did_denoise = rt_denoise_record(g_rt.denoise, cb, &di, &g_rt.cfg);
    }
    rt_ts_write(cb, RT_TS_DENOISE_END);

    // 6. Bilateral Upsample + 7. PBR Composite
    if (did_denoise || dv == DEBUG_RT_GI_RAW || dv == DEBUG_RT_REFLECTIONS_RAW) {
        RtCompositeInput ci = {
            .depth_view = depth_v,
            .normal_view = norm_v,
            .albedo_view = alb_v,
            .material_etc_view = etc_v,
            .lighting_view = light_v,
            .raw_gi_view = do_gi ? rt_gi_raw_view(g_rt.gi) : VK_NULL_HANDLE,
            .raw_refl_view = do_refl ? rt_reflect_raw_view(g_rt.reflect) : VK_NULL_HANDLE,
            .den_gi_view = do_gi && did_denoise ? rt_denoise_gi_view(g_rt.denoise) : VK_NULL_HANDLE,
            .den_refl_view = do_refl && did_denoise ? rt_denoise_refl_view(g_rt.denoise) : VK_NULL_HANDLE,
            .mv_view = did_denoise ? rt_denoise_mv_full_view(g_rt.denoise) : VK_NULL_HANDLE,
            .reset_history = !did_denoise || !gb->camera.ok || rt_denoise_stats(g_rt.denoise)->reset_this_frame,
            .lighting_image = gb->lighting ? gb->lighting->image : VK_NULL_HANDLE,
            .do_gi = do_gi && did_denoise && g_rt.cfg.rt_gi,
            .do_refl = do_refl && did_denoise && g_rt.cfg.rt_reflections,
            .depth_minus_one = gb->depth_minus_one,
            .cam_pos = { cam_pos[0], cam_pos[1], cam_pos[2] },
            .frame_index = (uint32_t)gb->frame_index,
            .debug_view = dv,
        };
        memcpy(ci.inv_view_proj, inv_vp_cm, sizeof(ci.inv_view_proj));
        memcpy(ci.view, view_cm, sizeof(ci.view));
        ci.shadow_view = shadow_v;
        ci.rt_shadows = ci.do_gi && has_rt_shadows;
        ci.albedo_linear = gb->albedo && rt_sample_is_linear(gb->albedo->format);
        memcpy(ci.sun_dir, gb->sun_dir, sizeof(ci.sun_dir));
        memcpy(ci.sun_color, gb->sun_color, sizeof(ci.sun_color));
        memcpy(ci.air, gb->air, sizeof(ci.air));
        memcpy(ci.fog, gb->fog, sizeof(ci.fog));
        ci.shadow_strength = gb->has_shadow_strength ? gb->shadow_strength : 1.0f;
        ci.has_shadow_strength = gb->has_shadow_strength;
        ci.env_bright = rt_compute_env_bright(gb->sun_color, sp.sky_zenith, sp.sky_horizon, sp.sky_ground, gb->has_sky_env);
        ci.has_env_bright = true;
        const RtAccelStats *acc_w = rt_accel_stats(g_rt.accel);
        bool do_water_refract = ci.do_refl && tlas != VK_NULL_HANDLE && ci.lighting_image != VK_NULL_HANDLE &&
                                acc_w && acc_w->water_instances > 0u;
        ci.skip_blit = do_water_refract;
        rt_ts_write(cb, RT_TS_UPSAMPLE_BEGIN);
        bool up_ok = rt_composite_record_upsample(g_rt.composite, cb, &ci, &g_rt.cfg);
        rt_ts_write(cb, RT_TS_UPSAMPLE_END);
        rt_ts_write(cb, RT_TS_COMPOSITE_BEGIN);
        bool ok = up_ok && rt_composite_record_pbr(g_rt.composite, cb, &ci, &g_rt.cfg);
        if (ok && do_water_refract) {
            RtReflectViews wv = {
                .reset_history = false,
                .depth_view = depth_v,
                .normal_view = norm_v,
                .material_etc_view = etc_v,
                .env_cube_view = VK_NULL_HANDLE,
                .lit_view = light_v,
                .ddgi_dsl = ddgi_b.layout,
                .ddgi_set = ddgi_b.set,
            };
            rt_reflect_record_water(g_rt.reflect, cb, g_rt.scene, tlas, &wv,
                                    rt_composite_comp_out_view(g_rt.composite), &g_rt.cfg);
            rt_composite_blit_to_lighting(g_rt.composite, cb, ci.lighting_image);
        }
        if (ok && light_v && ci.lighting_image) g_rt.effects = (RtFrameEffects){
            .gi = ci.do_gi, .reflections = ci.do_refl, .shadows = ci.rt_shadows,
        };
        rt_cov.upsample = up_ok;
        rt_cov.composite = g_rt.effects.gi || g_rt.effects.reflections;
        rt_ts_write(cb, RT_TS_COMPOSITE_END);
        if (ok && (dv == DEBUG_RT_GI_RAW || dv == DEBUG_RT_REFLECTIONS_RAW ||
                   dv == DEBUG_RT_GI_DENOISED || dv == DEBUG_RT_REFLECTIONS_DENOISED ||
                   dv == DEBUG_MOTION_VECTORS)) {
            g_rt.debug_view_ready = true;
        }
    }

    rt_cov.denoise = did_denoise;
#ifndef RT_STANDALONE_TEST
    if (sp.counters) rt_sample_end(cb);
    const RtDdgiStats *probes = rt_ddgi_stats(g_rt.ddgi);
    rt_cov.probes = probes->total_probes;
    rt_cov.invalid_planes = probes->invalid_plane_count;
    const RtDenoiseStats *dn = rt_denoise_stats(g_rt.denoise);
    rt_cov.resets = dn->history_resets;
    rt_cov.cuts = dn->camera_cuts;
    for (unsigned i = 0; i < 7; ++i) rt_cov.gpu_ms += g_rt.stats.pass_ms[i];
#endif
    rt_ts_write(cb, RT_TS_FRAME_END);
    if (g_rt.timing_enabled) {
        g_rt.ts_slot_written[g_rt.ts_frame_slot] = true;
        g_rt.ts_frame_slot = (g_rt.ts_frame_slot + 1u) % RT_TIMING_FRAMES;
    }

    memcpy(g_rt.prev_view_proj, vp_cm, sizeof(g_rt.prev_view_proj));
    g_rt.has_prev_vp = true;
    g_rt.stats.frames_executed++;

    g_rt.capture_frame = gb->frame_index + 1u;
    g_rt.has_capture_frame = true;
    rt_accel_begin_frame(g_rt.accel, gb->frame_index + 1u);
    rt_scene_begin_frame(g_rt.scene);
    vk_external_state_changed();
}

VkImageView rt_debug_present_view(void) {
    if (!g_rt.initialized || g_rt.disabled_oom || !g_rt.debug_view_ready) return VK_NULL_HANDLE;
    if (g_rt.cfg.debug_view == DEBUG_RT_OFF || g_rt.cfg.debug_view == DEBUG_FINAL_COMPOSITE) {
        return VK_NULL_HANDLE;
    }
    return rt_composite_debug_view(g_rt.composite);
}

void rt_set_config(const RtConfig *cfg) {
    if (!cfg) return;
    bool half_changed = (cfg->half_res != g_rt.cfg.half_res);
    g_rt.cfg = *cfg;
    if (half_changed && g_rt.initialized && g_rt.width > 0u && g_rt.height > 0u) {
        rt_on_resize(g_rt.width, g_rt.height);
    }
}

const RtConfig *rt_get_config(void) { return &g_rt.cfg; }
const RtPipelineStats *rt_pipeline_stats(void) { return &g_rt.stats; }
