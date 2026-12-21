// Phase 4: Internal MV/G-Buffer history generator and separate SVGF denoisers
// for diffuse RTGI and glossy RT reflections.
#pragma once

#include "rt_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtDenoise RtDenoise;

enum {
    RT_DENOISE_FLAG_DM1           = 1u << 0,
    RT_DENOISE_FLAG_HAS_VELOCITY  = 1u << 1,
    RT_DENOISE_FLAG_HISTORY_RESET = 1u << 2,
    RT_DENOISE_FLAG_HALF_RES      = 1u << 3,
    RT_DENOISE_MAX_ATROUS_PASSES  = 6u,
};

// GPU-side std140 uniform buffer (336 bytes, all 16-byte aligned).
typedef struct {
    float inv_view_proj[16];     // 0..63
    float prev_view_proj[16];    // 64..127
    float cur_view_proj[16];     // 128..191
    float cur_view[16];          // 192..255 (column-major view matrix for view->world normal transform)
    uint32_t dims[4];            // 256..271: x=full_w, y=full_h, z=trace_w, w=trace_h
    uint32_t flags[4];           // 272..287: x=rt_denoise_flags, y=frame_index, z=step_size, w=pass_index
    float thresholds[4];         // 288..303: x=depth_thresh, y=normal_thresh, z=k_sigma_gi, w=k_sigma_refl
    float filter_params[4];      // 304..319: x=phi_luma_gi, y=phi_luma_refl, z=roughness_cutoff, w=firefly_clamp
    uint64_t counters, padding; // optional GPU coverage address, std140 tail
} RtDenoiseUBO;

#if defined(__cplusplus)
static_assert(sizeof(RtDenoiseUBO) == 336, "RtDenoiseUBO must match GPU 336-byte layout");
#else
_Static_assert(sizeof(RtDenoiseUBO) == 336, "RtDenoiseUBO must match GPU 336-byte layout");
#endif

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView material_etc_view;
    VkImageView velocity_view;   // optional (VK_NULL_HANDLE -> camera MV only)
    VkImageView raw_gi_view;     // optional if !do_gi
    VkImageView raw_refl_view;   // optional if !do_refl
    bool do_gi;
    bool do_refl;
    bool depth_minus_one;
    float cur_view[12];          // 3x4 row-major view matrix (for camera cut detection)
    float cur_view_proj[16];     // column-major mat4 matching GLSL
    float inv_view_proj[16];     // column-major mat4 matching GLSL
    uint32_t frame_index;
    uint64_t counters;
} RtDenoiseInput;

typedef struct {
    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;
    bool half_res;
    uint64_t frames;
    uint64_t history_resets;
    bool reset_this_frame;
    uint64_t camera_cuts;
    uint64_t resizes;
    uint64_t atrous_gi_passes;
    uint64_t atrous_refl_passes;
} RtDenoiseStats;

// ---- Shared pure-C math helpers (mirrored in GLSL and verified by test_rt_denoise.c) ----

// Mirrors temporal.c:753-766 camera cut detection: rotation L1 diff > 1.5 or world move > 8.0m.
static inline bool rt_denoise_camera_cut(const float cur_view[12], const float prev_view[12], bool has_prev) {
    if (!has_prev || !cur_view || !prev_view) return true;
    double d = 0.0;
    double pc[3] = { 0.0, 0.0, 0.0 };
    double pp[3] = { 0.0, 0.0, 0.0 };
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) {
            float cv = cur_view[r * 4 + k];
            float pv = prev_view[r * 4 + k];
            if (!rt_is_finite_f32(cv) || !rt_is_finite_f32(pv)) return true;
            d += fabs((double)cv - (double)pv);
            pc[k] -= (double)cv * (double)cur_view[r * 4 + 3];
            pp[k] -= (double)pv * (double)prev_view[r * 4 + 3];
        }
        if (!rt_is_finite_f32(cur_view[r * 4 + 3]) || !rt_is_finite_f32(prev_view[r * 4 + 3])) {
            return true;
        }
    }
    double dx = pc[0] - pp[0];
    double dy = pc[1] - pp[1];
    double dz = pc[2] - pp[2];
    double dist = sqrt(dx * dx + dy * dy + dz * dz);
    if (!isfinite(d) || !isfinite(dist)) return true;
    return d > 1.5 || dist > 8.0;
}

// Disocclusion rejection matching SVGF temporal shaders: relative depth, normal dot, material ID.
static inline bool rt_denoise_disocclusion_reject(float cur_depth, float prev_depth,
                                                  const float cur_n[3], const float prev_n[3],
                                                  uint32_t cur_id, uint32_t prev_id,
                                                  float rel_depth_thresh, float normal_dot_thresh) {
    if (!rt_is_finite_f32(cur_depth) || !rt_is_finite_f32(prev_depth)) return true;
    if (cur_depth <= 1e-6f || cur_depth >= 1.0f || prev_depth <= 1e-6f || prev_depth >= 1.0f) return true;
    if (cur_id != prev_id) return true;
    float denom = fmaxf(fmaxf(fabsf(cur_depth), fabsf(prev_depth)), 1e-4f);
    if (fabsf(cur_depth - prev_depth) / denom > rel_depth_thresh) return true;
    if (!cur_n || !prev_n) return true;
    for (int i = 0; i < 3; i++) {
        if (!rt_is_finite_f32(cur_n[i]) || !rt_is_finite_f32(prev_n[i])) return true;
    }
    float ndot = cur_n[0] * prev_n[0] + cur_n[1] * prev_n[1] + cur_n[2] * prev_n[2];
    if (!rt_is_finite_f32(ndot) || ndot < normal_dot_thresh) return true;
    return false;
}

// 3x3 neighborhood variance clamp with strict NaN/Inf sanitization.
static inline void rt_denoise_variance_clamp(const float samples[9][3], const float prev_rgb[3],
                                             float k_sigma, float out_rgb[3]) {
    if (!out_rgb) return;
    float mean[3] = { 0.0f, 0.0f, 0.0f };
    float m2[3] = { 0.0f, 0.0f, 0.0f };
    int count = 0;
    if (samples) {
        for (int i = 0; i < 9; i++) {
            float r = samples[i][0], g = samples[i][1], b = samples[i][2];
            if (!rt_is_finite_f32(r) || !rt_is_finite_f32(g) || !rt_is_finite_f32(b)) continue;
            r = r > 0.0f ? r : 0.0f;
            g = g > 0.0f ? g : 0.0f;
            b = b > 0.0f ? b : 0.0f;
            mean[0] += r; mean[1] += g; mean[2] += b;
            m2[0] += r * r; m2[1] += g * g; m2[2] += b * b;
            count++;
        }
    }
    if (count == 0) {
        out_rgb[0] = 0.0f; out_rgb[1] = 0.0f; out_rgb[2] = 0.0f;
        return;
    }
    float inv_n = 1.0f / (float)count;
    float k = (rt_is_finite_f32(k_sigma) && k_sigma > 0.0f) ? k_sigma : 0.0f;
    for (int c = 0; c < 3; c++) {
        float mu = mean[c] * inv_n;
        float var = fmaxf(m2[c] * inv_n - mu * mu, 0.0f);
        float sd = sqrtf(var);
        float lo = fmaxf(mu - k * sd, 0.0f);
        float hi = mu + k * sd;
        float pv = (prev_rgb && rt_is_finite_f32(prev_rgb[c])) ? prev_rgb[c] : mu;
        if (pv < 0.0f) pv = 0.0f;
        out_rgb[c] = rt_clamp_f32(pv, lo, hi);
    }
}

// Exact XCDE gTVelocity sqrt-coded RGB10A2 unpack (mirrors shaders.c:1077-1078).
static inline void rt_denoise_unpack_gtvel(float r, float g, float a, float out_mv[2]) {
    if (!out_mv) return;
    if (!rt_is_finite_f32(r) || !rt_is_finite_f32(g) || !rt_is_finite_f32(a)) {
        out_mv[0] = 0.0f;
        out_mv[1] = 0.0f;
        return;
    }
    int ab = (int)(a * 3.0f + 0.5f);
    out_mv[0] = (ab & 1) != 0 ? -r * r : r * r;
    out_mv[1] = (ab & 2) != 0 ?  g * g : -g * g;
}

// Merges camera MV with XCDE gTVelocity (mirrors shaders.c:1082-1090).
static inline void rt_denoise_merge_mv(const float cam_mv[2], const float gv_rga[3],
                                       bool has_vel, bool valid_depth, float out_mv[2]) {
    if (!out_mv) return;
    float mx = (cam_mv && rt_is_finite_f32(cam_mv[0])) ? cam_mv[0] : 0.0f;
    float my = (cam_mv && rt_is_finite_f32(cam_mv[1])) ? cam_mv[1] : 0.0f;
    mx = rt_clamp_f32(mx, -1.0f, 1.0f);
    my = rt_clamp_f32(my, -1.0f, 1.0f);
    if (has_vel && valid_depth && gv_rga &&
        rt_is_finite_f32(gv_rga[0]) && rt_is_finite_f32(gv_rga[1]) && rt_is_finite_f32(gv_rga[2])) {
        float gv[2];
        rt_denoise_unpack_gtvel(gv_rga[0], gv_rga[1], gv_rga[2], gv);
        float step_x = 6.0f * gv_rga[0] / 1023.0f + 2.0f / (1023.0f * 1023.0f);
        float step_y = 6.0f * gv_rga[1] / 1023.0f + 2.0f / (1023.0f * 1023.0f);
        float dx = fabsf(gv[0] - mx);
        float dy = fabsf(gv[1] - my);
        bool far = (dx > 0.1f) || (dy > 0.1f);
        bool dyn = !far && ((dx > step_x) || (dy > step_y));
        if (dyn) {
            mx = rt_clamp_f32(gv[0], -1.0f, 1.0f);
            my = rt_clamp_f32(gv[1], -1.0f, 1.0f);
        }
    }
    out_mv[0] = mx;
    out_mv[1] = my;
}

RtDenoise *rt_denoise_create(void);
void rt_denoise_free(RtDenoise *dn);

bool rt_denoise_init(RtDenoise *dn, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg);
bool rt_denoise_resize(RtDenoise *dn, uint32_t full_width, uint32_t full_height, bool half_res);
void rt_denoise_reset(RtDenoise *dn);
void rt_denoise_destroy(RtDenoise *dn);

bool rt_denoise_record(RtDenoise *dn, VkCommandBuffer cb, const RtDenoiseInput *in, const RtConfig *cfg);

VkImage rt_denoise_gi_image(const RtDenoise *dn);
VkImageView rt_denoise_gi_view(const RtDenoise *dn);
VkImage rt_denoise_refl_image(const RtDenoise *dn);
VkImageView rt_denoise_refl_view(const RtDenoise *dn);
VkImage rt_denoise_mv_image(const RtDenoise *dn);
VkImageView rt_denoise_mv_view(const RtDenoise *dn);
VkImageView rt_denoise_mv_full_view(const RtDenoise *dn);
VkImageView rt_denoise_cur_depth_view(const RtDenoise *dn);
VkImageView rt_denoise_cur_normal_view(const RtDenoise *dn);
VkImageView rt_denoise_cur_matid_view(const RtDenoise *dn);
const RtDenoiseStats *rt_denoise_stats(const RtDenoise *dn);

#ifdef __cplusplus
}
#endif
