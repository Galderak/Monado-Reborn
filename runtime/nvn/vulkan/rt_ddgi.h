// Phase 3 Step 4A: Lightweight toroidal-scrolling DDGI multi-bounce irradiance & visibility cache.
#pragma once

#include "rt_common.h"
#include "rt_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtDdgi RtDdgi;

enum {
    RT_DDGI_DEFAULT_PROBES_X = 16u,
    RT_DDGI_DEFAULT_PROBES_Y = 8u,
    RT_DDGI_DEFAULT_PROBES_Z = 16u,
    RT_DDGI_DEFAULT_RAYS_PER_PROBE = 32u,
    RT_DDGI_MAX_PROBES_AXIS = 32u,
    RT_DDGI_IRR_INNER_RES = 8u,
    RT_DDGI_IRR_TILE_RES = 10u,   // 8x8 interior + 1px octahedral gutter on each side
    RT_DDGI_VIS_INNER_RES = 16u,
    RT_DDGI_VIS_TILE_RES = 18u,   // 16x16 interior + 1px octahedral gutter on each side
    RT_DDGI_FLAG_ENABLED = 1u << 0,
    RT_DDGI_FLAG_RESET_ALL = 1u << 1,
};

// GPU-side std140/scalar DDGI volume uniform buffer (128 bytes, all 16-byte aligned).
typedef struct {
    float grid_origin[4];         // xyz = logical (0,0,0) world pos, w = normal_bias
    float probe_spacing[4];       // xyz = spacing (m), w = view_bias
    float inv_spacing[4];         // xyz = 1/spacing, w = max_ray_dist
    float ray_rot_quat[4];        // xyzw unit quaternion rotating spherical Fibonacci rays
    uint32_t probe_counts[4];     // xyz = grid dims (16,8,16), w = rays_per_probe
    int32_t scroll_offset[4];     // xyz = pos_mod(origin_idx, count), w = frame_index
    uint32_t invalid_planes[4];   // xyz = physical plane reset bitmasks, w = flags
    float params[4];              // x = hysteresis, y = gamma (5.0), z = inv_gamma (0.2), w = debug_radius
} RtDdgiUBO;

#if defined(__cplusplus)
static_assert(sizeof(RtDdgiUBO) == 128, "RtDdgiUBO must match GPU 128-byte layout");
#else
_Static_assert(sizeof(RtDdgiUBO) == 128, "RtDdgiUBO must match GPU 128-byte layout");
#endif

// Per-ray hit payload written by RT_SHD_DDGI_TRACE and read by BLEND_IRR / BLEND_VIS (32 bytes).
typedef struct {
    float rad_dist[4]; // rgb = linear hit radiance, a = hitDist (< 0 for backface hit)
    float dir_pad[4];  // xyz = normalized ray direction, w = 0
} RtDdgiRayHit;

#if defined(__cplusplus)
static_assert(sizeof(RtDdgiRayHit) == 32, "RtDdgiRayHit must match GPU 32-byte layout");
#else
_Static_assert(sizeof(RtDdgiRayHit) == 32, "RtDdgiRayHit must match GPU 32-byte layout");
#endif

typedef struct {
    uint32_t probes[3];       // default {16, 8, 16} (clamped to [1, 32])
    float spacing[3];         // default {4.0f, 3.0f, 4.0f}
    uint32_t rays_per_probe;  // default 64 (clamped to [16, 256])
    float hysteresis;         // default 0.97f
    float normal_bias;        // default 0.15f
    float view_bias;          // default 0.10f
    float max_ray_dist;       // default 64.0f
    float debug_probe_radius; // default 0.25f
} RtDdgiDesc;

typedef struct {
    VkDescriptorSetLayout layout; // Set 2: u_ddgi UBO, u_ddgi_irr sampler2D, u_ddgi_vis sampler2D
    VkDescriptorSet set;
    VkImage irr_image;
    VkImageView irr_view;
    VkImage vis_image;
    VkImageView vis_view;
    VkBuffer ubo_buffer;
    VkSampler sampler;
} RtDdgiBindings;

typedef struct {
    uint32_t probes[3];
    int32_t origin_idx[3];
    int32_t scroll_offset[3];
    uint32_t invalid_planes[3];
    float spacing[3];
    float grid_origin[3];
    bool initialized;
    bool reset_all;
} RtDdgiGridState;

typedef struct {
    uint32_t total_probes;
    uint32_t rays_per_probe;
    uint32_t irr_atlas_w, irr_atlas_h;
    uint32_t vis_atlas_w, vis_atlas_h;
    uint32_t invalid_plane_count;
    uint64_t updates;
    uint64_t full_resets;
    uint64_t debug_draws;
    int32_t scroll_offset[3];
} RtDdgiStats;

// ---- Pure-C math helpers matching RT_GLSL_DDGI_MATH verbatim ----

static inline int32_t rt_ddgi_pos_mod(int32_t a, int32_t m) {
    if (m <= 0) return 0;
    int32_t r = a % m;
    return (r < 0) ? (r + m) : r;
}

static inline float rt_ddgi_sign_nz(float x) {
    return x >= 0.0f ? 1.0f : -1.0f;
}

static inline void rt_oct_encode(const float dir[3], float out_uv[2]) {
    if (!dir || !out_uv) return;
    float x = rt_sanitize_f32(dir[0], 0.0f);
    float y = rt_sanitize_f32(dir[1], 1.0f);
    float z = rt_sanitize_f32(dir[2], 0.0f);
    float len2 = x * x + y * y + z * z;
    if (len2 > 1e-10f) {
        float inv = 1.0f / sqrtf(len2);
        x *= inv; y *= inv; z *= inv;
    } else {
        x = 0.0f; y = 1.0f; z = 0.0f;
    }
    float l1 = fabsf(x) + fabsf(y) + fabsf(z);
    if (l1 < 1e-6f) l1 = 1e-6f;
    float px = x / l1;
    float py = y / l1;
    if (z <= 0.0f) {
        float ox = (1.0f - fabsf(py)) * rt_ddgi_sign_nz(px);
        float oy = (1.0f - fabsf(px)) * rt_ddgi_sign_nz(py);
        px = ox;
        py = oy;
    }
    out_uv[0] = px;
    out_uv[1] = py;
}

static inline void rt_oct_decode(const float uv[2], float out_dir[3]) {
    if (!uv || !out_dir) return;
    float ox = rt_clamp_f32(uv[0], -1.0f, 1.0f);
    float oy = rt_clamp_f32(uv[1], -1.0f, 1.0f);
    float vx = ox;
    float vy = oy;
    float vz = 1.0f - fabsf(ox) - fabsf(oy);
    float t = rt_clamp_f32(-vz, 0.0f, 1.0f);
    vx += (vx >= 0.0f) ? -t : t;
    vy += (vy >= 0.0f) ? -t : t;
    float len2 = vx * vx + vy * vy + vz * vz;
    if (len2 > 1e-10f && isfinite(len2)) {
        float inv = 1.0f / sqrtf(len2);
        out_dir[0] = vx * inv;
        out_dir[1] = vy * inv;
        out_dir[2] = vz * inv;
    } else {
        out_dir[0] = 0.0f;
        out_dir[1] = 1.0f;
        out_dir[2] = 0.0f;
    }
}

static inline float rt_ddgi_chebyshev_weight(float dist, float mean, float mean_sq) {
    if (!rt_is_finite_f32(dist) || !rt_is_finite_f32(mean) || !rt_is_finite_f32(mean_sq)) {
        return 0.0f;
    }
    if (dist <= mean) return 1.0f;
    float var = mean_sq - mean * mean;
    if (!rt_is_finite_f32(var) || var < 1e-4f) var = 1e-4f;
    float d = dist - mean;
    float denom = var + d * d;
    if (!rt_is_finite_f32(denom) || denom <= 0.0f) return 0.0f;
    return rt_clamp_f32(var / denom, 0.0f, 1.0f);
}

static inline void rt_ddgi_spherical_fibonacci(uint32_t i, uint32_t n, float out_dir[3]) {
    if (!out_dir) return;
    float nf = (float)(n > 0u ? n : 1u);
    float frac = (float)i * 0.61803398875f;
    frac -= floorf(frac);
    float phi = 6.28318530718f * frac;
    float z = rt_clamp_f32(1.0f - (2.0f * (float)i + 1.0f) / nf, -1.0f, 1.0f);
    float r = sqrtf(fmaxf(1.0f - z * z, 0.0f));
    out_dir[0] = r * cosf(phi);
    out_dir[1] = r * sinf(phi);
    out_dir[2] = z;
}

static inline uint32_t rt_ddgi_pcg(uint32_t v) {
    uint32_t s = v * 747796405u + 2891336453u;
    uint32_t w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

static inline void rt_ddgi_random_quat(uint32_t frame_index, float out_q[4]) {
    if (!out_q) return;
    float u1 = (float)(rt_ddgi_pcg(frame_index * 3u + 1u) & 0xFFFFFFu) / (float)0x1000000u;
    float u2 = (float)(rt_ddgi_pcg(frame_index * 3u + 2u) & 0xFFFFFFu) / (float)0x1000000u;
    float u3 = (float)(rt_ddgi_pcg(frame_index * 3u + 3u) & 0xFFFFFFu) / (float)0x1000000u;
    const float two_pi = 6.28318530718f;
    float s1 = sqrtf(fmaxf(1.0f - u1, 0.0f));
    float s2 = sqrtf(fmaxf(u1, 0.0f));
    out_q[0] = s1 * sinf(two_pi * u2);
    out_q[1] = s1 * cosf(two_pi * u2);
    out_q[2] = s2 * sinf(two_pi * u3);
    out_q[3] = s2 * cosf(two_pi * u3);
    float len2 = out_q[0] * out_q[0] + out_q[1] * out_q[1] + out_q[2] * out_q[2] + out_q[3] * out_q[3];
    if (len2 > 1e-10f && isfinite(len2)) {
        float inv = 1.0f / sqrtf(len2);
        out_q[0] *= inv; out_q[1] *= inv; out_q[2] *= inv; out_q[3] *= inv;
    } else {
        out_q[0] = 0.0f; out_q[1] = 0.0f; out_q[2] = 0.0f; out_q[3] = 1.0f;
    }
}

static inline void rt_ddgi_grid_init(RtDdgiGridState *st, const uint32_t probes[3], const float spacing[3]) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    for (int a = 0; a < 3; a++) {
        uint32_t p = probes ? probes[a] : (a == 1 ? RT_DDGI_DEFAULT_PROBES_Y : RT_DDGI_DEFAULT_PROBES_X);
        if (p < 1u) p = 1u;
        if (p > RT_DDGI_MAX_PROBES_AXIS) p = RT_DDGI_MAX_PROBES_AXIS;
        st->probes[a] = p;
        float sp = spacing ? spacing[a] : (a == 1 ? 3.0f : 4.0f);
        st->spacing[a] = (isfinite(sp) && sp > 0.1f) ? sp : (a == 1 ? 3.0f : 4.0f);
    }
    st->reset_all = true;
}

static inline void rt_ddgi_scroll_step(RtDdgiGridState *st, const float cam_pos[3]) {
    if (!st || !cam_pos) return;
    int32_t new_origin[3];
    for (int a = 0; a < 3; a++) {
        float c = rt_sanitize_f32(cam_pos[a], 0.0f);
        int32_t base_idx = (int32_t)floorf(c / st->spacing[a] + 0.5f);
        new_origin[a] = base_idx - (int32_t)(st->probes[a] / 2u);
    }

    if (!st->initialized) {
        for (int a = 0; a < 3; a++) {
            st->origin_idx[a] = new_origin[a];
            st->scroll_offset[a] = rt_ddgi_pos_mod(new_origin[a], (int32_t)st->probes[a]);
            st->grid_origin[a] = (float)new_origin[a] * st->spacing[a];
            st->invalid_planes[a] = (st->probes[a] >= 32u) ? UINT32_MAX : ((1u << st->probes[a]) - 1u);
        }
        st->initialized = true;
        st->reset_all = true;
        return;
    }

    bool full_reset = false;
    int32_t delta[3];
    for (int a = 0; a < 3; a++) {
        delta[a] = new_origin[a] - st->origin_idx[a];
        int64_t ad = delta[a] < 0 ? -(int64_t)delta[a] : (int64_t)delta[a];
        if (ad >= (int64_t)st->probes[a]) full_reset = true;
    }

    st->reset_all = full_reset;
    for (int a = 0; a < 3; a++) {
        int32_t n = (int32_t)st->probes[a];
        uint32_t mask = 0u;
        if (full_reset) {
            mask = (st->probes[a] >= 32u) ? UINT32_MAX : ((1u << st->probes[a]) - 1u);
        } else if (delta[a] > 0) {
            for (int32_t l = n - delta[a]; l < n; l++) {
                int32_t phys = rt_ddgi_pos_mod(new_origin[a] + l, n);
                mask |= (1u << (uint32_t)phys);
            }
        } else if (delta[a] < 0) {
            for (int32_t l = 0; l < -delta[a]; l++) {
                int32_t phys = rt_ddgi_pos_mod(new_origin[a] + l, n);
                mask |= (1u << (uint32_t)phys);
            }
        }
        st->origin_idx[a] = new_origin[a];
        st->scroll_offset[a] = rt_ddgi_pos_mod(new_origin[a], n);
        st->grid_origin[a] = (float)new_origin[a] * st->spacing[a];
        st->invalid_planes[a] = mask;
    }
}

static inline void rt_ddgi_probe_phys_coord(const RtDdgiGridState *st, int32_t lx, int32_t ly, int32_t lz,
                                            int32_t out_phys[3]) {
    if (!st || !out_phys) return;
    out_phys[0] = rt_ddgi_pos_mod(lx + st->scroll_offset[0], (int32_t)st->probes[0]);
    out_phys[1] = rt_ddgi_pos_mod(ly + st->scroll_offset[1], (int32_t)st->probes[1]);
    out_phys[2] = rt_ddgi_pos_mod(lz + st->scroll_offset[2], (int32_t)st->probes[2]);
}

static inline void rt_ddgi_probe_world_pos(const RtDdgiGridState *st, int32_t px, int32_t py, int32_t pz,
                                           float out_pos[3]) {
    if (!st || !out_pos) return;
    int32_t lx = rt_ddgi_pos_mod(px - st->scroll_offset[0], (int32_t)st->probes[0]);
    int32_t ly = rt_ddgi_pos_mod(py - st->scroll_offset[1], (int32_t)st->probes[1]);
    int32_t lz = rt_ddgi_pos_mod(pz - st->scroll_offset[2], (int32_t)st->probes[2]);
    out_pos[0] = st->grid_origin[0] + (float)lx * st->spacing[0];
    out_pos[1] = st->grid_origin[1] + (float)ly * st->spacing[1];
    out_pos[2] = st->grid_origin[2] + (float)lz * st->spacing[2];
}

// Mirrors RT_SHD_DDGI_BORDER edge/corner gutter copy logic (tile coords in [0, inner+1]).
static inline void rt_ddgi_border_src(int32_t side, int32_t idx, int32_t inner,
                                      int32_t *out_dx, int32_t *out_dy,
                                      int32_t *out_sx, int32_t *out_sy) {
    int32_t max_i = inner + 1;
    int32_t dx = 0, dy = 0, sx = 1, sy = 1;
    if (side == 0) {
        dx = idx; dy = 0;
        if (idx == 0) { sx = inner; sy = inner; }
        else if (idx == max_i) { sx = 1; sy = inner; }
        else { sx = max_i - idx; sy = 1; }
    } else if (side == 1) {
        dx = idx; dy = max_i;
        if (idx == 0) { sx = inner; sy = 1; }
        else if (idx == max_i) { sx = 1; sy = 1; }
        else { sx = max_i - idx; sy = inner; }
    } else if (side == 2) {
        dx = 0; dy = idx;
        if (idx == 0) { sx = inner; sy = inner; }
        else if (idx == max_i) { sx = inner; sy = 1; }
        else { sx = 1; sy = max_i - idx; }
    } else {
        dx = max_i; dy = idx;
        if (idx == 0) { sx = 1; sy = inner; }
        else if (idx == max_i) { sx = 1; sy = 1; }
        else { sx = inner; sy = max_i - idx; }
    }
    if (out_dx) *out_dx = dx;
    if (out_dy) *out_dy = dy;
    if (out_sx) *out_sx = sx;
    if (out_sy) *out_sy = sy;
}

RtDdgi *rt_ddgi_create(void);
void rt_ddgi_free(RtDdgi *d);

bool rt_ddgi_init(RtDdgi *d, const RtDeviceCaps *caps, const RtDispatch *dispatch,
                  const RtDdgiDesc *desc, const RtConfig *cfg);
void rt_ddgi_reset(RtDdgi *d);
void rt_ddgi_destroy(RtDdgi *d);

// Ensures DDGI GPU atlases exist and are transitioned out of UNDEFINED (safe even when rt_ddgi == false).
bool rt_ddgi_ensure_ready(RtDdgi *d, VkCommandBuffer cb);

// Updates toroidal probe scroll, traces rays, blends irradiance & visibility, and copies octahedral borders.
bool rt_ddgi_update(RtDdgi *d, VkCommandBuffer cb, RtScene *scene,
                    VkAccelerationStructureKHR tlas, VkImageView env_cube_view,
                    const float cam_pos[3], uint32_t frame_index, const RtConfig *cfg);

// Records DEBUG_DDGI_PROBES world-space probe sphere overlay into out_view.
bool rt_ddgi_record_debug(RtDdgi *d, VkCommandBuffer cb, RtScene *scene,
                          VkImageView depth_view, VkImageView scene_color_view,
                          VkImageView out_view, uint32_t width, uint32_t height);

// Ensures Set 2 layout/set and returns current DDGI descriptor bindings for RTGI/Reflections/HitShading.
RtDdgiBindings rt_ddgi_bindings(RtDdgi *d);
const RtDdgiUBO *rt_ddgi_ubo(const RtDdgi *d);
const RtDdgiGridState *rt_ddgi_grid(const RtDdgi *d);
const RtDdgiStats *rt_ddgi_stats(const RtDdgi *d);

#ifdef __cplusplus
}
#endif
