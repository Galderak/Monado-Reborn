// Phase 4: Joint bilateral upsample, energy-conserving PBR composite, and debug output view.
#pragma once

#include "rt_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtComposite RtComposite;

enum {
    RT_COMP_FLAG_DM1        = 1u << 0,
    RT_COMP_FLAG_HALF_RES   = 1u << 1,
    RT_COMP_FLAG_DO_GI      = 1u << 2,
    RT_COMP_FLAG_DO_REFL    = 1u << 3,
    RT_COMP_FLAG_HAS_ALBEDO = 1u << 4,
    RT_COMP_FLAG_HAS_LIGHT  = 1u << 5,
    RT_COMP_FLAG_WRITE_DBG  = 1u << 6,
    RT_COMP_FLAG_LINEAR_ALB = 1u << 7,
    RT_COMP_FLAG_HISTORY    = 1u << 8,
    RT_COMP_FLAG_RT_SHADOWS = 1u << 9,
};

// GPU-side std140 uniform buffer (336 bytes, all 16-byte aligned).
typedef struct {
    float inv_view_proj[16]; // 0..63
    float view[16];          // 64..127 (column-major view matrix for view->world normal transform)
    float cam_pos_cutoff[4]; // 128..143: xyz=cam_pos, w=roughness_cutoff
    uint32_t dims[4];        // 144..159: x=full_w, y=full_h, z=trace_w, w=trace_h
    uint32_t flags[4];       // 160..175: x=comp_flags, y=debug_view, z=frame_index, w=shadow_strength (float bits)
    float params[4];         // 176..191: x=rough_refl_multiplier, y=firefly_clamp, z=gi_strength, w=refl_strength
    float sun_dir[4];        // xyz world direction, w intensity
    float sun_color[4];      // rgb linear, w shadow mask available
    float air[5][4];
    float fog[8];            // CB3 height fog parameters and color/opacity cap
} RtCompositeUBO;

#if defined(__cplusplus)
static_assert(sizeof(RtCompositeUBO) == 336, "RtCompositeUBO must match GPU 336-byte layout");
#else
_Static_assert(sizeof(RtCompositeUBO) == 336, "RtCompositeUBO must match GPU 336-byte layout");
#endif

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView albedo_view;       // optional
    VkImageView material_etc_view;
    VkImageView shadow_view;
    float sun_dir[4];
    float sun_color[4];
    float air[5][4];
    float fog[8];
    float shadow_strength;         // [0..1] live weather/overcast directional shadow strength
    bool has_shadow_strength;
    float env_bright;              // live [0..1] environment brightness from CB3 sun + sky hemisphere
    bool has_env_bright;
    VkImageView lighting_view;     // HDR scene lighting target (GENERAL layout, read/write)
    VkImageView raw_gi_view;       // optional (for DEBUG_RT_GI_RAW)
    VkImageView raw_refl_view;     // optional (for DEBUG_RT_REFLECTIONS_RAW)
    VkImageView den_gi_view;       // optional (denoised half/full GI)
    VkImageView den_refl_view;     // optional (denoised half/full reflections)
    VkImageView mv_view;           // optional (history validation and motion debug)
    VkImage lighting_image;        // optional, used for barrier after composite
    bool albedo_linear;
    bool rt_shadows;
    bool do_gi;
    bool do_refl;
    bool skip_blit;
    bool reset_history;
    bool depth_minus_one;
    float inv_view_proj[16];
    float view[16];                // column-major view matrix (identity if zeroed)
    float cam_pos[3];
    uint32_t frame_index;
    RtDebugView debug_view;
} RtCompositeInput;

typedef struct {
    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;
    bool half_res;
    uint64_t upsamples;
    uint64_t composites;
    uint64_t resizes;
} RtCompositeStats;

// ---- Shared pure-C PBR & bilateral math helpers (verified by test_rt_denoise.c) ----

static inline float rt_comp_roughness_fade(float roughness, float cutoff, float fade_width) {
    float r = rt_clamp_f32(roughness, 0.0f, 1.0f);
    float c = rt_clamp_f32(cutoff, 0.0f, 1.0f);
    float fw = fade_width > 1e-4f ? fade_width : 1e-4f;
    float t = rt_clamp_f32((c - r) / fw, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Roughness-attenuated Schlick Fresnel (guaranteed in [0, 1]).
static inline void rt_composite_fresnel_schlick_roughness(float cos_theta, const float f0[3],
                                                          float roughness, float out_f[3]) {
    if (!out_f) return;
    float c = rt_clamp_f32(cos_theta, 0.0f, 1.0f);
    float r = rt_clamp_f32(roughness, 0.0f, 1.0f);
    float one_minus_r = 1.0f - r;
    float p = 1.0f - c;
    float p2 = p * p;
    float p5 = p2 * p2 * p;
    for (int i = 0; i < 3; i++) {
        float fi = f0 ? rt_clamp_f32(f0[i], 0.0f, 1.0f) : 0.04f;
        float mx = one_minus_r > fi ? one_minus_r : fi;
        out_f[i] = rt_clamp_f32(fi + (mx - fi) * p5, 0.0f, 1.0f);
    }
}

// Lazarov / Karis analytic split-sum GGX DFG approximation (matches GLSL shader).
static inline void rt_composite_env_brdf_approx(float ndotv, float roughness, float out_sb[2]) {
    if (!out_sb) return;
    float nv = rt_clamp_f32(ndotv, 0.0f, 1.0f);
    float r = rt_clamp_f32(roughness, 0.0f, 1.0f);
    const float c0[4] = { -1.0f, -0.0275f, -0.572f, 0.022f };
    const float c1[4] = {  1.0f,  0.0425f,  1.04f, -0.04f };
    float rx = r * c0[0] + c1[0];
    float ry = r * c0[1] + c1[1];
    float rz = r * c0[2] + c1[2];
    float rw = r * c0[3] + c1[3];
    float a004 = fminf(rx * rx, exp2f(-9.28f * nv)) * rx + ry;
    float scale = rt_clamp_f32(-1.04f * a004 + rz, 0.0f, 1.0f);
    float bias = rt_clamp_f32(1.04f * a004 + rw, 0.0f, 1.0f);
    if (scale + bias > 1.0f) {
        float inv = 1.0f / (scale + bias);
        scale *= inv;
        bias *= inv;
    }
    out_sb[0] = scale;
    out_sb[1] = bias;
}

// Energy-conserving PBR combination of direct lighting + diffuse RTGI + glossy RT reflection.
static inline void rt_composite_pbr_combine(const float base_lighting[3], const float albedo[3],
                                            float metallic, float roughness, float ndotv,
                                            float refl_fade, const float gi_irr[3],
                                            const float refl_rad[3], bool do_gi, bool do_refl,
                                            float out_rgb[3]) {
    if (!out_rgb) return;
    const float inv_pi = 0.31830988618f;
    float m = rt_clamp_f32(metallic, 0.0f, 1.0f);
    float r = rt_clamp_f32(roughness, 0.0f, 1.0f);
    float nv = rt_clamp_f32(ndotv, 0.0f, 1.0f);
    float fade = rt_clamp_f32(refl_fade, 0.0f, 1.0f);
    float alb[3] = {
        albedo ? rt_clamp_f32(albedo[0], 0.0f, 1.0f) : 0.0f,
        albedo ? rt_clamp_f32(albedo[1], 0.0f, 1.0f) : 0.0f,
        albedo ? rt_clamp_f32(albedo[2], 0.0f, 1.0f) : 0.0f,
    };
    float f0[3] = {
        0.04f * (1.0f - m) + alb[0] * m,
        0.04f * (1.0f - m) + alb[1] * m,
        0.04f * (1.0f - m) + alb[2] * m,
    };
    float F[3];
    float sb[2];
    rt_composite_fresnel_schlick_roughness(nv, f0, r, F);
    rt_composite_env_brdf_approx(nv, r, sb);

    for (int i = 0; i < 3; i++) {
        float base = (base_lighting && rt_is_finite_f32(base_lighting[i]) && base_lighting[i] > 0.0f)
            ? base_lighting[i] : 0.0f;
        float ks = rt_clamp_f32(F[i] * sb[0] + sb[1], 0.0f, 1.0f);
        float kd = (1.0f - m) * (1.0f - ks);
        float add_gi = 0.0f;
        if (do_gi && gi_irr && rt_is_finite_f32(gi_irr[i]) && gi_irr[i] > 0.0f) {
            add_gi = gi_irr[i] * alb[i] * kd * inv_pi;
        }
        float add_refl = 0.0f;
        if (do_refl && refl_rad && rt_is_finite_f32(refl_rad[i]) && refl_rad[i] > 0.0f) {
            add_refl = refl_rad[i] * ks * fade;
        }
        float total = base + add_gi + add_refl;
        out_rgb[i] = rt_is_finite_f32(total) ? fmaxf(total, 0.0f) : base;
    }
}

static inline float rt_composite_bilateral_weight(float d_c, float d_s,
                                                  const float n_c[3], const float n_s[3],
                                                  uint32_t id_c, uint32_t id_s) {
    if (!rt_is_finite_f32(d_c) || !rt_is_finite_f32(d_s)) return 0.0f;
    float id_w = (id_c == id_s) ? 1.0f : 0.05f;
    float denom = fmaxf(fmaxf(fabsf(d_c), fabsf(d_s)), 1e-4f);
    float rel_d = fabsf(d_c - d_s) / denom;
    float dw = expf(-rel_d * 64.0f);
    float nd = 0.0f;
    if (n_c && n_s) {
        nd = n_c[0] * n_s[0] + n_c[1] * n_s[1] + n_c[2] * n_s[2];
        if (!rt_is_finite_f32(nd)) nd = 0.0f;
    }
    float nw = powf(fmaxf(nd, 0.0f), 16.0f);
    float w = id_w * dw * nw;
    return rt_is_finite_f32(w) ? w : 0.0f;
}

RtComposite *rt_composite_create(void);
void rt_composite_free(RtComposite *c);

bool rt_composite_init(RtComposite *c, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg);
bool rt_composite_resize(RtComposite *c, uint32_t full_width, uint32_t full_height, bool half_res);
void rt_composite_destroy(RtComposite *c);

// Ensures debug image exists at full_w x full_h and returns its view (for external debug passes).
VkImageView rt_composite_ensure_debug_target(RtComposite *c, uint32_t full_width, uint32_t full_height);
// Transitions debug_img out of UNDEFINED into GENERAL before an external compute debug pass writes it.
void rt_composite_prepare_debug(RtComposite *c, VkCommandBuffer cb);
// Emits compute-write -> fragment-read barrier on debug_img so post.c can safely present it.
void rt_composite_finish_debug(RtComposite *c, VkCommandBuffer cb);

bool rt_composite_record_upsample(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg);
bool rt_composite_record_pbr(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg);
void rt_composite_blit_to_lighting(RtComposite *c, VkCommandBuffer cb, VkImage lighting_image);
bool rt_composite_record(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg);

VkImage rt_composite_debug_image(const RtComposite *c);
VkImageView rt_composite_debug_view(const RtComposite *c);
VkImageView rt_composite_comp_out_view(const RtComposite *c);
VkImageView rt_composite_upsampled_gi_view(const RtComposite *c);
VkImageView rt_composite_upsampled_refl_view(const RtComposite *c);
const RtCompositeStats *rt_composite_stats(const RtComposite *c);

#ifdef __cplusplus
}
#endif
