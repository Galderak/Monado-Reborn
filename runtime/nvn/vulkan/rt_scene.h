// Bindless scene metadata, descriptor-indexed texture table, scene/sky UBO,
// and Phase 2 raw hit-radiance diagnostic pass (DEBUG_RT_RAW_HIT_RADIANCE).
#pragma once

#include "rt_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtScene RtScene;

enum {
    RT_SCENE_MAX_BINDLESS_CAP = 1024u,
    RT_SCENE_FLAG_DM1          = 1u << 0,
    RT_SCENE_FLAG_DDGI         = 1u << 1,
    RT_SCENE_FLAG_HALF_RES     = 1u << 2,
    RT_SCENE_FLAG_HAS_ENV_CUBE = 1u << 3,
    RT_SCENE_FLAG_HAS_LIT      = 1u << 4,
    RT_SCENE_FLAG_HAS_SHADOW   = 1u << 5,
    RT_SCENE_FLAG_RT_SHADOWS   = 1u << 6,
};

// GPU-side std140/scalar scene lighting & sky uniform buffer (944 bytes, all 16-byte aligned).
typedef struct {
    float view[16];              // 0..63
    float proj[16];              // 64..127
    float inv_view_proj[16];     // 128..191
    float prev_view_proj[16];    // 192..255
    float cam_pos_time[4];       // 256..271: xyz = camera world pos, w = time/unused
    float sun_dir_intensity[4];  // 272..287: xyz = normalized world sun dir, w = intensity
    float sun_color_ambient[4];  // 288..303: rgb = linear sun radiance, w = ambient scale
    float sky_zenith[4];         // 304..319: rgb = zenith color, w = reserved
    float sky_horizon[4];        // 320..335: rgb = horizon color, w = max_dist
    float sky_ground[4];         // 336..351: rgb = ground color, w = roughness_cutoff
    float rt_params[4];          // 352..367: x = firefly_clamp, y = cone_spread, z = fade_width, w = env_intensity
    uint32_t dims[4];            // 368..383: x = full_w, y = full_h, z = trace_w, w = trace_h
    uint32_t flags[4];           // 384..399: x = frame_index, y = rt_flags, z = instance_count, w = debug_view
    uint64_t counters, water_tlas; // GPU coverage and water query addresses
    RtPointLight points[RT_POINT_COUNT]; // 416..927
    float shadow_dir[4];         // 928..943: xyz = normalized world shadow-caster dir, w = intensity
} RtSceneUBO;

#if defined(__cplusplus)
static_assert(sizeof(RtSceneUBO) == 944, "RtSceneUBO must match GPU 944-byte layout");
#else
_Static_assert(sizeof(RtSceneUBO) == 944, "RtSceneUBO must match GPU 944-byte layout");
#endif

typedef struct {
    uint32_t max_instances;         // default RT_DEFAULT_MAX_INSTANCES
    uint32_t max_bindless_textures; // clamped to [1, min(1024, caps.max_bindless_textures)]
} RtSceneDesc;

typedef struct {
    float view[16];
    float proj[16];
    float inv_view_proj[16];
    float prev_view_proj[16];
    float cam_pos[3];
    float time_sec;
    float sun_dir[4];       // xyz = toward sun, w = intensity
    float shadow_dir[3];    // xyz = toward shadow-caster light (optional)
    bool has_shadow_dir;
    RtPointLight points[RT_POINT_COUNT];
    float sun_color[4];     // rgb = linear radiance, w = ambient scale
    float sky_zenith[3];
    float sky_horizon[3];
    float sky_ground[3];
    float max_dist;
    float cone_spread;
    float roughness_cutoff;
    float fade_width;
    float firefly_clamp;
    float env_intensity;
    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;
    uint32_t frame_index;
    bool depth_minus_one;
    bool ddgi_enabled;
    bool half_res;
    bool has_env_cube;
    bool has_lit;
    bool has_shadow;
    bool rt_shadows;
    RtDebugView debug_view;
    uint64_t counters, water_tlas;
} RtSceneFrameParams;

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView material_etc_view;
    VkImageView env_cube_view; // optional (VK_NULL_HANDLE -> fallback dummy cube / procedural sky)
    VkImageView lit_view;      // optional (live rasterized scene lighting for screen-space hit radiance)
    VkImageView out_view;
    VkDescriptorSetLayout ddgi_dsl; // Set 2 DDGI layout (required by shared hit-shading header)
    VkDescriptorSet ddgi_set;       // Set 2 DDGI descriptor set
} RtScenePassViews;

typedef struct {
    uint64_t vb_bda;
    uint64_t ib_bda;
    uint32_t vertex_stride;
    uint32_t pos_offset;
    uint32_t normal_offset;
    uint32_t uv_offset;
    uint32_t uv_stride, uv_base;
    uint32_t attr_formats; // packed via rt_pack_attr_fmts() -> RtInstanceMeta.reserved[0]
    VkIndexType index_type;
    bool is_opaque;
    uint8_t alpha_func;
    uint16_t alpha_ref; // NVN half-float reference
    bool has_normal;
    bool has_uv;
    TexBackend *albedo_tex;
    TexBackend *material_tex;
    VkFormat albedo_format, material_format;
    RtSurfaceInputs surface;
    float base_color[4];
    float roughness;
    float metallic;
    float emissive_scale;
} RtSceneInstanceInput;

typedef struct {
    uint32_t instance_count;
    uint32_t bindless_capacity;
    uint32_t bindless_used;
    uint64_t tex_dedup_hits;
    uint64_t tex_invalidations;
    uint64_t meta_uploads;
    uint64_t ubo_uploads;
} RtSceneStats;

// Shared numeric helpers exported for standalone tests & Phase 2-4 callers.
static inline float rt_luminance_rgb(float r, float g, float b) {
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static inline void rt_firefly_clamp_rgb(float rgb[3], float clamp_luma) {
    if (!rgb) return;
    if (!rt_is_finite_f32(rgb[0]) || !rt_is_finite_f32(rgb[1]) || !rt_is_finite_f32(rgb[2])) {
        rgb[0] = 0.0f;
        rgb[1] = 0.0f;
        rgb[2] = 0.0f;
        return;
    }
    rgb[0] = rgb[0] > 0.0f ? rgb[0] : 0.0f;
    rgb[1] = rgb[1] > 0.0f ? rgb[1] : 0.0f;
    rgb[2] = rgb[2] > 0.0f ? rgb[2] : 0.0f;
    if (clamp_luma > 0.0f) {
        float l = rt_luminance_rgb(rgb[0], rgb[1], rgb[2]);
        if (l > clamp_luma && l > 1e-6f) {
            float s = clamp_luma / l;
            rgb[0] *= s;
            rgb[1] *= s;
            rgb[2] *= s;
        }
    }
}

static inline float rt_roughness_fade_weight(float roughness, float cutoff, float fade_width) {
    float r = rt_clamp_f32(roughness, 0.0f, 1.0f);
    float c = rt_clamp_f32(cutoff, 0.0f, 1.0f);
    float fw = fade_width > 1e-4f ? fade_width : 1e-4f;
    float t = rt_clamp_f32((c - r) / fw, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

RtScene *rt_scene_create(void);
void rt_scene_free(RtScene *s);

bool rt_scene_init(RtScene *s, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtSceneDesc *desc);
void rt_scene_reset(RtScene *s);
void rt_scene_destroy(RtScene *s);

void rt_scene_texture_gone(RtScene *s, const TexBackend *b);
void rt_scene_begin_frame(RtScene *s);

// Returns bindless slot (0 = white fallback on NULL or table full). Deduplicates within the frame.
uint32_t rt_scene_register_texture(RtScene *s, TexBackend *tex);
// Returns instance index (>= 0) on success, or -1 if full/uninitialized.
int32_t rt_scene_register_instance(RtScene *s, const RtSceneInstanceInput *inst);
// Populates RtSceneUBO and uploads both RtInstanceMeta[] and RtSceneUBO + refreshes bindless descriptors.
bool rt_scene_upload(RtScene *s, const RtSceneFrameParams *params);
// Transitions all active bindless scene textures to GENERAL layout (must be called before vkq_drain()).
void rt_scene_transition_bindless(RtScene *s, VkCommandBuffer cb);

// Records current frame G-Buffer depth + rasterized lighting views for DDGI/hit screen-space radiance.
void rt_scene_set_frame_views(RtScene *s, VkImageView depth_view, VkImageView lit_view);
void rt_scene_set_shadow_view(RtScene *s, VkImageView shadow_view);
VkImageView rt_scene_depth_view(const RtScene *s);
VkImageView rt_scene_lit_view(const RtScene *s);
VkImageView rt_scene_shadow_view(const RtScene *s);

// Records Phase 2 DEBUG_RT_RAW_HIT_RADIANCE pass into views->out_view (dims from params.full_width/height).
bool rt_scene_record_raw_radiance(RtScene *s, VkCommandBuffer cb, VkAccelerationStructureKHR tlas,
                                  const RtScenePassViews *views);

// Ensures Set 0 / Set 1 descriptor layouts, pools, samplers, and bindless updates are ready.
bool rt_scene_prepare_descriptors(RtScene *s);
VkDescriptorSet rt_scene_alloc_set0(RtScene *s);
VkDescriptorSetLayout rt_scene_set0_layout(const RtScene *s);
VkDescriptorSetLayout rt_scene_set1_layout(const RtScene *s);
VkDescriptorSet rt_scene_bindless_set(const RtScene *s);
VkBuffer rt_scene_meta_buffer(const RtScene *s);
VkDeviceSize rt_scene_meta_size(const RtScene *s);
VkBuffer rt_scene_ubo_buffer(const RtScene *s);
VkDeviceSize rt_scene_ubo_size(const RtScene *s);
VkSampler rt_scene_nearest_sampler(const RtScene *s);
VkSampler rt_scene_linear_sampler(const RtScene *s);
const RtSceneUBO *rt_scene_ubo(const RtScene *s);
const RtInstanceMeta *rt_scene_metas(const RtScene *s, uint32_t *out_count);
const RtSceneStats *rt_scene_stats(const RtScene *s);
const TexBackend *rt_scene_bindless_slot_tex(const RtScene *s, uint32_t slot);

#ifdef __cplusplus
}
#endif
