// Hybrid Ray-Traced Global Illumination (RTGI) & RT Reflections: shared types, config, dispatch, helpers.
// Pure C11/GNU11 header-only interface. Safe to include from vk.h (no circular deps) and under -DRT_STANDALONE_TEST.
#pragma once

// TLAS indices address scene metadata directly. Keep both capacities in sync.
#define RT_DEFAULT_MAX_INSTANCES 14336u

#include "rt_layers.h"
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// Forward-declare TexBackend so rt_common.h never pulls in vk.h / vk_mem_alloc.h.
struct TexBackend;
typedef struct TexBackend TexBackend;

// Number of per-frame ring slots for host-written GPU buffers and descriptor pools/sets.
enum { RT_FRAMES_IN_FLIGHT = 4u };

// Declared directly so RT modules do NOT include vkq.h (which macro-routes vkCmd* onto
// the async record thread and would race with direct RT barriers/AS builds/labels).
void vkq_drain(void);

// All 11 RT debug visualization modes (0 = off).
typedef enum {
    DEBUG_RT_OFF = 0,
    DEBUG_RT_HIT_NORMALS = 1,
    DEBUG_RT_RAY_DISTANCE = 2,
    DEBUG_RT_RAW_HIT_RADIANCE = 3,
    DEBUG_RT_REFLECTIONS_RAW = 4,
    DEBUG_DDGI_PROBES = 5,
    DEBUG_RT_GI_RAW = 6,
    DEBUG_RT_REFLECTIONS_DENOISED = 7,
    DEBUG_RT_GI_DENOISED = 8,
    DEBUG_MOTION_VECTORS = 9,
    DEBUG_FINAL_COMPOSITE = 10,
    DEBUG_RT_COUNT = 11,
} RtDebugView;

typedef struct {
    bool rt_gi;
    bool rt_reflections;
    bool rt_ddgi;
    bool half_res;                // default true (half-res tracing + bilateral upsample)
    float roughness_cutoff;
    float gi_intensity;               // indirect light multiplier, 0..2
    float shadow_strength;            // RT ambient attenuation, 0..2
    float reflection_intensity;       // master multiplier, 0..2
    float rough_reflection_intensity; // additional multiplier on broad highlights, 0..2
    float firefly_clamp;          // default 12.0f luminance cap
    float ddgi_hysteresis;        // default 0.97f
    uint32_t ddgi_rays_per_probe; // default 32
    uint32_t svfg_atrous_gi;      // default 4 passes
    uint32_t svfg_atrous_refl;    // default 3 passes
    RtDebugView debug_view;
} RtConfig;

typedef struct {
    bool supported;
    bool buffer_device_address;
    bool descriptor_indexing;
    bool scalar_block_layout;
    bool debug_labels;
    uint32_t min_scratch_alignment;
    uint32_t max_bindless_textures;
    uint64_t max_primitive_count;
    uint64_t max_instance_count;
} RtDeviceCaps;

typedef struct {
    PFN_vkCreateAccelerationStructureKHR create_as;
    PFN_vkDestroyAccelerationStructureKHR destroy_as;
    PFN_vkGetAccelerationStructureBuildSizesKHR get_build_sizes;
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build_as;
    PFN_vkCmdCopyAccelerationStructureKHR cmd_copy_as;
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmd_write_as_props;
    PFN_vkGetAccelerationStructureDeviceAddressKHR get_as_address;
    PFN_vkGetBufferDeviceAddress get_buf_address;
    PFN_vkCmdBeginDebugUtilsLabelEXT cmd_begin_label;
    PFN_vkCmdEndDebugUtilsLabelEXT cmd_end_label;
} RtDispatch;

// Binary-compatible mirror of TmpCamera (temporal.h) without including vk.h.
typedef struct {
    float view[12], proj[16], viewproj[16]; // rows (clip = dot(row, position))
    bool ok;
} RtCameraData;

enum { RT_METAL, RT_SMOOTH, RT_OPACITY, RT_DETAIL, RT_BLEND, RT_EXTRA0, RT_EXTRA1, RT_EXTRA2, RT_EXTRA3, RT_EXTRA4, RT_EXTRA5, RT_PROP0, RT_PROP1, RT_PROP2, RT_MAP_COUNT };
typedef struct {
    uint32_t mode;
    float gray;
    float uv_scale[4], params[4], plane[4], scales[8], second[4];
    uint32_t property; // 1 layered, 2 scaled GR, 3 scaled BR
    float pbr[8];
} RtLayer;
enum { RT_HAS_COLOR = 1u, RT_HAS_METAL = 2u, RT_HAS_SMOOTH = 4u, RT_WATER_TINT = 8u, RT_DEPTH_MASK = 16u,
       RT_VERTEX_PAINT = 32u, RT_REFLECTED_WATER = 64u, RT_VOLUME_COLOR = 128u };
typedef struct {
    uint64_t draw_key; // per-frame source geometry identity across raster passes
    TexBackend *maps[RT_MAP_COUNT];
    uint8_t channels[RT_MAP_COUNT];
    RtLayer layer;
    uint32_t known; // constant values only, texture availability checked at registration
} RtSurfaceInputs;

typedef struct {
    uint64_t mesh_key;          // hash(vs_hash, vb_addr, ib_addr, index_count, base_vertex)
    VkBuffer palette;
    VkDeviceSize palette_offset;
    uint32_t palette_bytes;
    VkBuffer paint_vb; // optional skinned RGBA8 stream, biased by base vertex
    VkDeviceSize paint_off;
    VkBuffer uv_vb; // optional separate UV stream, already biased by base vertex
    VkDeviceSize uv_vb_off;
    uint32_t uv_stride;
    VkBuffer vb, ib;
    VkDeviceSize vb_off, ib_off;
    uint32_t vertex_count, vertex_stride, pos_offset, normal_offset, uv_offset;
    VkFormat pos_format, normal_format, uv_format;
    uint32_t index_count;
    VkIndexType index_type;     // VK_INDEX_TYPE_NONE_KHR if non-indexed
    int32_t base_vertex;        // signed baseVertex for indexed draws
    uint32_t first_vertex;      // firstVertex for non-indexed draws
    bool is_dynamic;            // skinned / GPU-written / CPU-writer stream -> ALLOW_UPDATE refit
    bool is_opaque;
    uint8_t alpha_func;
    uint16_t alpha_ref; // NVN half-float reference
    bool rigid_environment; // explicit world transform from the instanced environment stream
    float transform[12];        // 3x4 row-major object-to-world matrix
    TexBackend *albedo_tex;     // NULL -> fallback white
    TexBackend *material_tex;   // normal source
    RtSurfaceInputs surface;
    float base_color[4];
    float roughness, metallic, emissive_scale;
} RtDrawCapture;

#define RT_POINT_COUNT 16
typedef struct {
    float pos_radius[4];
    float color_power[4];
} RtPointLight;

typedef struct {
    TexBackend *depth;          // hardware depth (D24S8 / D32F)
    TexBackend *normal;         // G-Buffer normal (A2B10G10R10_UNORM)
    TexBackend *albedo;         // G-Buffer albedo (RGBA8/SRGB/FP16, optional fallback)
    TexBackend *material_etc;   // G-Buffer roughness/metallic/gTEtc mask
    TexBackend *velocity;       // XCDE gTVelocity (A2B10G10R10_UNORM, may be NULL)
    TexBackend *shadow_mask;    // resolved directional visibility from clustered lighting
    TexBackend *lighting;       // HDR scene lighting target (read/write for composite)
    RtCameraData camera;
    bool depth_minus_one;
    uint64_t frame_index;
    float sun_dir[4];           // xyz = normalized world sun dir, w = intensity
    float shadow_dir[3];        // xyz = normalized world shadow-caster dir (from XCDE light manager)
    bool has_shadow_dir;
    float shadow_strength;      // [0..1] live weather/overcast directional shadow strength
    bool has_shadow_strength;
    float sun_color[4];         // rgb = linear sun radiance, w = ambient scale
    float air[5][4];            // CB3[23..27] view-space light, sky gradient and distance fog
    float fog[8];               // clustered lighting CB3[28..29], zero if unavailable
    float sky_ground[3];        // live XCDE CB3[24] hemisphere base ambient
    float sky_zenith[3];        // live XCDE CB3[24]+CB3[25] sky zenith ambient
    float sky_horizon[3];       // live XCDE CB3[24]+0.5*CB3[25]+0.5*CB3[26] horizon ambient
    bool has_sky_env;
    RtPointLight points[RT_POINT_COUNT];
} RtGbufferInput;

// XCDE clustered light shader 72c2c9e300 uses CB3[13].rgb, CB3[15].xyz, and CB3[24..26] hemisphere ambient.
// Transform the toward-light vector by the transpose of the camera rotation.
static inline bool rt_read_directional_light(RtGbufferInput *gb, const void *cb, size_t bytes) {
    if (!cb || bytes < 16 * 16 || !gb->camera.ok) return false;
    float rgb[3], dir[3], world[3];
    memcpy(rgb, (const uint8_t *)cb + 13 * 16, sizeof(rgb));
    memcpy(dir, (const uint8_t *)cb + 15 * 16, sizeof(dir));
    const float *v = gb->camera.view;
    float len2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        if (!isfinite(rgb[i]) || rgb[i] < 0.0f || rgb[i] > 100.0f) return false;
        world[i] = v[i] * dir[0] + v[4+i] * dir[1] + v[8+i] * dir[2];
        len2 += world[i] * world[i];
    }
    if (!isfinite(len2) || len2 < 0.9f || len2 > 1.1f) return false;
    float inv_len = 1.0f / sqrtf(len2);
    for (int i = 0; i < 3; ++i) {
        gb->sun_dir[i] = world[i] * inv_len;
        gb->sun_color[i] = rgb[i];
    }
    // Scale direct radiance for secondary shading. Raster already includes the primary light.
    gb->sun_dir[3] = 0.10f;
    // Derive live weather/overcast shadow strength from CB3[14] (overcast/back-fill light) vs CB3[13] (key sun).
    // Clear sun has fill/sun < 0.01 (strength 1.0); heavy blizzards/overcast storms have fill/sun ~0.40 (strength ~0.14).
    gb->shadow_strength = 1.0f;
    gb->has_shadow_strength = true;
    {
        float fill[3];
        memcpy(fill, (const uint8_t *)cb + 14 * 16, sizeof(fill));
        if (isfinite(fill[0]) && isfinite(fill[1]) && isfinite(fill[2]) &&
            fill[0] >= 0.0f && fill[1] >= 0.0f && fill[2] >= 0.0f) {
            float sun_y = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
            float fill_y = 0.2126f * fill[0] + 0.7152f * fill[1] + 0.0722f * fill[2];
            float r = fill_y / (sun_y > 0.05f ? sun_y : 0.05f);
            float t = (r - 0.06f) / (0.34f - 0.06f);
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float overcast = t * t * (3.0f - 2.0f * t);
            gb->shadow_strength = 1.0f - 0.86f * overcast;
        }
    }
    // Exponential height fog is already present in the opaque lighting target.
    memset(gb->fog, 0, sizeof(gb->fog));
    if (bytes >= 30 * 16) {
        float fog[8];
        memcpy(fog, (const uint8_t *)cb + 28 * 16, sizeof(fog));
        bool valid = fog[7] <= 1.0f;
        for (int i = 0; i < 8; ++i)
            valid = valid && isfinite(fog[i]) && fog[i] >= 0.0f && fog[i] <= 65504.0f;
        if (valid) memcpy(gb->fog, fog, sizeof(fog));
    }
    // Distance fog is independent of the height layer. Its start may be negative.
    memset(gb->air, 0, sizeof(gb->air));
    if (bytes >= 28 * 16) {
        float air[5][4];
        memcpy(air, (const uint8_t *)cb + 23 * 16, sizeof(air));
        bool valid = air[4][1] > 0 && air[4][2] > 0 && air[4][3] > 0 && air[4][3] <= 1 &&
                     air[2][3] > 0 && air[3][3] > 0;
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 4; ++j)
                valid = valid && isfinite(air[i][j]) && fabsf(air[i][j]) <= 65504.0f;
        if (valid) memcpy(gb->air, air, sizeof(air));
    }
    gb->has_sky_env = false;
    if (bytes >= 27 * 16) {
        float c24[3], c25[3], c26[3];
        memcpy(c24, (const uint8_t *)cb + 24 * 16, sizeof(c24));
        memcpy(c25, (const uint8_t *)cb + 25 * 16, sizeof(c25));
        memcpy(c26, (const uint8_t *)cb + 26 * 16, sizeof(c26));
        bool ok = true;
        for (int i = 0; i < 3; ++i) {
            if (!isfinite(c24[i]) || !isfinite(c25[i]) || !isfinite(c26[i]) ||
                c24[i] < 0.0f || c24[i] > 50.0f || c25[i] < -10.0f || c25[i] > 50.0f ||
                c26[i] < -10.0f || c26[i] > 50.0f) ok = false;
        }
        if (ok) {
            for (int i = 0; i < 3; ++i) {
                float g = c24[i];
                float z = c24[i] + c25[i];
                float h = c24[i] + 0.5f * c25[i] + 0.5f * c26[i];
                gb->sky_ground[i]  = g > 0.0f ? g : 0.0f;
                gb->sky_zenith[i]  = z > 0.0f ? z : 0.0f;
                gb->sky_horizon[i] = h > 0.0f ? h : 0.0f;
            }
            gb->has_sky_env = true;
        }
    }
    return true;
}

static inline float rt_env_luma3(const float c[3]) {
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

static inline float rt_smoothstep_f32(float e0, float e1, float x) {
    float t = (x - e0) / (e1 - e0);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

// Compute live time-of-day & weather brightness [0..1] from XCDE's CB3 direct sun + sky hemisphere ambient.
// Handles sunny day, overcast/rainy day (low sun, bright sky), sunset/dawn, night, and dark interiors continuously.
static inline float rt_compute_env_bright(const float sun_rgb[3], const float sky_z[3],
                                          const float sky_h[3], const float sky_g[3], bool has_sky) {
    float sun_y = rt_env_luma3(sun_rgb);
    if (!has_sky) return rt_smoothstep_f32(1.0f, 4.8f, sun_y);
    float sky_y = 0.45f * rt_env_luma3(sky_z) + 0.45f * rt_env_luma3(sky_h) + 0.10f * rt_env_luma3(sky_g);
    float env_e = sun_y * 0.25f + sky_y * 3.5f;
    return rt_smoothstep_f32(0.32f, 1.85f, env_e);
}

// Bit layout for RtInstanceMeta.index_type_flags.
enum {
    RT_META_INDEX_NONE = 0u,
    RT_META_INDEX_U16  = 1u,
    RT_META_INDEX_U32  = 2u,
    RT_META_INDEX_MASK = 3u,
    RT_META_FLAG_HAS_NORMAL = 1u << 2,
    RT_META_FLAG_HAS_UV     = 1u << 3,
    RT_META_FLAG_OPAQUE     = 1u << 4,
    RT_META_FLAG_LINEAR     = 1u << 5,
    RT_META_FLAG_BC5        = 1u << 6,
    RT_META_FLAG_SIGNED     = 1u << 7,
};

// Encoded vertex attribute formats packed into RtInstanceMeta.reserved[0]:
// bits 0..3 = pos format, bits 4..7 = normal format, bits 8..11 = uv format.
enum {
    RT_ATTR_FMT_NONE              = 0u,
    RT_ATTR_FMT_R32G32B32_F       = 1u,
    RT_ATTR_FMT_R16G16B16A16_F    = 2u,
    RT_ATTR_FMT_R32G32_F          = 3u,
    RT_ATTR_FMT_R16G16_F          = 4u,
    RT_ATTR_FMT_A2B10G10R10_SNORM = 5u,
    RT_ATTR_FMT_R8G8B8A8_SNORM    = 6u,
    RT_ATTR_FMT_R16G16B16A16_SNORM = 7u,
    RT_ATTR_FMT_R16G16_UNORM      = 8u,
    RT_ATTR_FMT_R16G16_SNORM      = 9u,
};

// Both the scene table and the G-buffer use the backend view format.
static inline bool rt_sample_is_linear(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: case VK_FORMAT_R8G8B8_SRGB: case VK_FORMAT_B8G8R8_SRGB:
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
    case VK_FORMAT_BC2_SRGB_BLOCK: case VK_FORMAT_BC3_SRGB_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK:
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_BC6H_UFLOAT_BLOCK: case VK_FORMAT_BC6H_SFLOAT_BLOCK:
        return true;
    default: return f >= VK_FORMAT_ASTC_4x4_SRGB_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK &&
                    (f - VK_FORMAT_ASTC_4x4_SRGB_BLOCK) % 2 == 0;
    }
}

static inline uint32_t rt_encode_attr_fmt(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R32G32B32_SFLOAT:
        case VK_FORMAT_R32G32B32A32_SFLOAT:    return RT_ATTR_FMT_R32G32B32_F;
        case VK_FORMAT_R16G16B16A16_SFLOAT:    return RT_ATTR_FMT_R16G16B16A16_F;
        case VK_FORMAT_R32G32_SFLOAT:          return RT_ATTR_FMT_R32G32_F;
        case VK_FORMAT_R16G16_SFLOAT:          return RT_ATTR_FMT_R16G16_F;
        case VK_FORMAT_A2B10G10R10_SNORM_PACK32:
        case VK_FORMAT_A2R10G10B10_SNORM_PACK32: return RT_ATTR_FMT_A2B10G10R10_SNORM;
        case VK_FORMAT_R8G8B8A8_SNORM:         return RT_ATTR_FMT_R8G8B8A8_SNORM;
        case VK_FORMAT_R16G16B16A16_SNORM:     return RT_ATTR_FMT_R16G16B16A16_SNORM;
        case VK_FORMAT_R16G16_UNORM:           return RT_ATTR_FMT_R16G16_UNORM;
        case VK_FORMAT_R16G16_SNORM:           return RT_ATTR_FMT_R16G16_SNORM;
        default:                               return RT_ATTR_FMT_NONE;
    }
}

static inline uint32_t rt_pack_attr_fmts(VkFormat pos, VkFormat norm, VkFormat uv) {
    return (rt_encode_attr_fmt(pos) & 0xFu) |
           ((rt_encode_attr_fmt(norm) & 0xFu) << 4u) |
           ((rt_encode_attr_fmt(uv) & 0xFu) << 8u);
}

static inline bool rt_pos_format_as_supported(VkFormat fmt) {
    return fmt == VK_FORMAT_R32G32B32_SFLOAT ||
           fmt == VK_FORMAT_R32G32B32A32_SFLOAT ||
           fmt == VK_FORMAT_R16G16B16A16_SFLOAT ||
           fmt == VK_FORMAT_R16G16B16A16_SNORM;
}

// Structurally match any XCDE vertex program using the slot-0 bone palette with this stream-0/stream-2 packing.
static inline int rt_skin_position(uint64_t vs, uint32_t mask, const uint32_t *fmt, const uint32_t *bind,
                                   const uint32_t *off, const uint32_t *stride, const uint32_t *div) {
    if (!vs) return 0;
    unsigned p = mask == 0x1fu ? 2u : mask == 0x3fu ? 3u : 0u;
    if (!p || div[0] || div[2] || stride[2] != 32 ||
        stride[0] != (p == 2 ? 12u : 16u) || bind[0] || off[0] ||
        fmt[0] != VK_FORMAT_R16G16_UINT ||
        bind[p] != 2 || off[p] || fmt[p] != VK_FORMAT_R32G32B32_SFLOAT ||
        bind[p+2] != 2 || off[p+2] != 16 || fmt[p+2] != VK_FORMAT_R32G32B32_SFLOAT) return 0;
    bool has_uv = !bind[1] && off[1] == 4 && fmt[1] == VK_FORMAT_R32G32_SFLOAT;
    bool has_vcol = p == 2 && bind[1] == 1 && !off[1] && fmt[1] == VK_FORMAT_R8G8B8A8_UNORM;
    if (!has_uv && !has_vcol) return 0;
    return (int)p;
}

// Interleaved counterpart of the split foliage stream. Attribute zero is
// the UV. The position at byte zero is exposed as attribute four.
static inline bool rt_interleaved_foliage(uint32_t mask, const uint32_t *fmt, const uint32_t *bind,
                                          const uint32_t *off, const uint32_t *stride, const uint32_t *div) {
    if (mask != 0x1ff || stride[0] != 44 || stride[1] != 56 || div[0] || div[1] != 1) return false;
    static const VkFormat formats[] = {
        VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R16G16B16A16_SNORM,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT,
        VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM,
    };
    static const uint32_t offsets[] = {12, 20, 32, 40, 0, 0, 16, 32, 48};
    for (unsigned i = 0; i < 9; ++i)
        if (bind[i] != (i >= 5) || off[i] != offsets[i] || fmt[i] != formats[i]) return false;
    return true;
}

// Match the complete split-stream layout, never an arbitrary float3 (often a normal).
static inline int rt_split_position(uint32_t mask, const uint32_t *fmt, const uint32_t *bind,
                                    const uint32_t *off, const uint32_t *stride, const uint32_t *div) {
    // XCDE packs fewer attributes before the current/previous position
    // pair on the 36- and 48-byte foliage streams. Validate the whole layout
    // before treating the first float3 in binding 1 as the current pose.
    unsigned p, vertex_stride;
    switch (mask) {
    case 0x1f:  p = 1; vertex_stride = 32; break;
    case 0xff:  p = 2; vertex_stride = 36; break;
    case 0x1ff: p = 3; vertex_stride = 48; break;
    case 0x3ff: p = 4; vertex_stride = 56; break;
    default: return 0;
    }
    unsigned t = p + 2;
    if (bind[0] != 0 || div[0] || fmt[0] != VK_FORMAT_R32G32_SFLOAT || off[0] != 12 ||
        stride[0] != vertex_stride || stride[1] != 24 || div[1] || div[2] != 1) return 0;
    if (p == 3 && (bind[1] || off[1] != 20 || fmt[1] != VK_FORMAT_R32G32B32_SFLOAT)) return 0;
    if (p == 2 || p == 3) {
        if (bind[p-1] || off[p-1] != (p == 2 ? 20u : 32u) || fmt[p-1] != VK_FORMAT_R8G8B8A8_UNORM ||
            bind[t+3] != 2 || off[t+3] != 48 || fmt[t+3] != VK_FORMAT_R8G8B8A8_UNORM) return 0;
    }
    for (unsigned j = 0; j < 2; ++j)
        if (bind[p+j] != 1 || fmt[p+j] != VK_FORMAT_R32G32B32_SFLOAT || off[p+j] != 12*j) return 0;
    if (p == 1) return bind[t] == 2 && stride[2] == 24 && off[t] == 0 &&
                       fmt[t] == VK_FORMAT_R32G32B32_SFLOAT ? 1 : 0;
    for (unsigned j = 0; j < 3; ++j)
        if (bind[t+j] != 2 || fmt[t+j] != VK_FORMAT_R32G32B32A32_SFLOAT || off[t+j] != 16*j) return 0;
    return stride[2] == 56 ? (int)p : 0;
}

// GPU-side std430/scalar per-instance metadata (matches GLSL RtInstanceMeta exactly, 264 bytes).
typedef struct {
    uint64_t vb_bda;
    uint64_t ib_bda;
    uint32_t vertex_stride;
    uint32_t normal_offset;
    uint32_t uv_offset;
    uint32_t index_type_flags;  // bits 0..1: 0=none,1=u16,2=u32; bit 2=has_normal; bit 3=has_uv; bit 4=opaque
    uint32_t albedo_tex_idx;
    uint32_t material_tex_idx;
    uint32_t base_color_rgba8;
    uint32_t rough_metal_emissive_packed; // 8-bit rough, 8-bit metal, 16-bit half emissive
    uint32_t pos_offset;
    uint32_t reserved[3];
    uint32_t maps[RT_MAP_COUNT]; // low 30 bits: descriptor index, high 2: sampled lane
    uint32_t known;
    RtLayer layer;
} RtInstanceMeta;

#if defined(__cplusplus)
static_assert(sizeof(RtInstanceMeta) == 264, "RtInstanceMeta must match GPU 264-byte layout");
#else
_Static_assert(sizeof(RtInstanceMeta) == 264, "RtInstanceMeta must match GPU 264-byte layout");
#endif

// ---- Alignment & numeric hygiene helpers ----

static inline uint64_t rt_align_up(uint64_t value, uint64_t align) {
    if (align <= 1u) return value;
    uint64_t rem_mask = align - 1u;
    if ((align & rem_mask) == 0u) {
        if (value > UINT64_MAX - rem_mask) return value;
        return (value + rem_mask) & ~rem_mask;
    }
    uint64_t rem = value % align;
    if (rem == 0u) return value;
    uint64_t add = align - rem;
    if (value > UINT64_MAX - add) return value;
    return value + add;
}

static inline bool rt_is_finite_f32(float x) {
    return isfinite(x) != 0;
}

static inline float rt_clamp_f32(float x, float lo, float hi) {
    if (!isfinite(x)) return lo;
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static inline float rt_sanitize_f32(float x, float fallback) {
    return isfinite(x) ? x : fallback;
}

static inline uint32_t rt_pack_unorm8x4(float r, float g, float b, float a) {
    uint32_t ur = (uint32_t)(rt_clamp_f32(r, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t ug = (uint32_t)(rt_clamp_f32(g, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t ub = (uint32_t)(rt_clamp_f32(b, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t ua = (uint32_t)(rt_clamp_f32(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    return ur | (ug << 8) | (ub << 16) | (ua << 24);
}

static inline uint16_t rt_f32_to_f16(float f) {
    if (!isfinite(f)) return (uint16_t)(signbit(f) ? 0xFC00u : 0x7C00u);
    uint32_t u = 0;
    memcpy(&u, &f, sizeof(u));
    uint32_t sign = (u >> 16) & 0x8000u;
    int32_t exp = (int32_t)((u >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = u & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant |= 0x00800000u;
        uint32_t shift = (uint32_t)(14 - exp);
        return (uint16_t)(sign | ((mant + (1u << (shift - 1u))) >> shift));
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7BFFu); // clamp overflow to max finite half
    return (uint16_t)(sign | ((uint32_t)exp << 10) | ((mant + 0x00001000u) >> 13));
}

static inline uint32_t rt_pack_rme(float rough, float metal, float emissive) {
    uint32_t r = (uint32_t)(rt_clamp_f32(rough, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t m = (uint32_t)(rt_clamp_f32(metal, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t e = (uint32_t)rt_f32_to_f16(rt_clamp_f32(emissive, 0.0f, 65504.0f));
    return r | (m << 8) | (e << 16);
}

static inline void rt_identity_transform3x4(float out[12]) {
    memset(out, 0, sizeof(float) * 12u);
    out[0] = 1.0f;
    out[5] = 1.0f;
    out[10] = 1.0f;
}

// XCDE projection-only shaders supply model-view rows. For an orthonormal
// camera, object-to-world = transpose(R) * (model_view - camera translation).
static inline void rt_unview_transform(float m[12], const float view[12]) {
    for (unsigned j = 0; j < 4; ++j) {
        float x = m[j], y = m[4+j], z = m[8+j];
        if (j == 3) { x -= view[3]; y -= view[7]; z -= view[11]; }
        for (unsigned i = 0; i < 3; ++i)
            m[4*i+j] = view[i]*x + view[4+i]*y + view[8+i]*z;
    }
}

static inline bool rt_transform3x4_finite(const float t[12]) {
    for (int i = 0; i < 12; i++) {
        if (!isfinite(t[i])) return false;
    }
    return true;
}

// Convert transpose of upper-left 3x3 of row-major view[12] (view->world rotation) to unit quaternion (xyzw).
static inline void rt_view3x4_inv_rot_quat(const float view[12], float out_q[4]) {
    if (!out_q) return;
    out_q[0] = 0.0f; out_q[1] = 0.0f; out_q[2] = 0.0f; out_q[3] = 1.0f;
    if (!view || !rt_transform3x4_finite(view)) return;
    // R = transpose(V_3x3), so R[r][c] = view[c*4 + r].
    float m00 = view[0], m01 = view[4], m02 = view[8];
    float m10 = view[1], m11 = view[5], m12 = view[9];
    float m20 = view[2], m21 = view[6], m22 = view[10];
    float tr = m00 + m11 + m22;
    float qx, qy, qz, qw;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        qw = 0.25f * s;
        qx = (m21 - m12) / s;
        qy = (m02 - m20) / s;
        qz = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(fmaxf(1.0f + m00 - m11 - m22, 1e-10f)) * 2.0f;
        qw = (m21 - m12) / s;
        qx = 0.25f * s;
        qy = (m01 + m10) / s;
        qz = (m02 + m20) / s;
    } else if (m11 > m22) {
        float s = sqrtf(fmaxf(1.0f + m11 - m00 - m22, 1e-10f)) * 2.0f;
        qw = (m02 - m20) / s;
        qx = (m01 + m10) / s;
        qy = 0.25f * s;
        qz = (m12 + m21) / s;
    } else {
        float s = sqrtf(fmaxf(1.0f + m22 - m00 - m11, 1e-10f)) * 2.0f;
        qw = (m10 - m01) / s;
        qx = (m02 + m20) / s;
        qy = (m12 + m21) / s;
        qz = 0.25f * s;
    }
    float len2 = qx * qx + qy * qy + qz * qz + qw * qw;
    if (isfinite(len2) && len2 > 1e-10f) {
        float inv = 1.0f / sqrtf(len2);
        out_q[0] = qx * inv;
        out_q[1] = qy * inv;
        out_q[2] = qz * inv;
        out_q[3] = qw * inv;
    }
}

// ---- Debug view naming & config helpers ----

static inline const char *rt_debug_view_name(RtDebugView v) {
    switch (v) {
        case DEBUG_RT_OFF:                  return "off";
        case DEBUG_RT_HIT_NORMALS:          return "hit_normals";
        case DEBUG_RT_RAY_DISTANCE:         return "ray_distance";
        case DEBUG_RT_RAW_HIT_RADIANCE:     return "raw_hit_radiance";
        case DEBUG_RT_REFLECTIONS_RAW:      return "reflections_raw";
        case DEBUG_DDGI_PROBES:             return "ddgi_probes";
        case DEBUG_RT_GI_RAW:               return "rt_gi_raw";
        case DEBUG_RT_REFLECTIONS_DENOISED: return "reflections_denoised";
        case DEBUG_RT_GI_DENOISED:          return "rt_gi_denoised";
        case DEBUG_MOTION_VECTORS:          return "motion_vectors";
        case DEBUG_FINAL_COMPOSITE:         return "final_composite";
        default:                            return "off";
    }
}

static inline bool rt_parse_bool_env(const char *s, bool fallback) {
    if (!s || !s[0]) return fallback;
    if (s[0] == '0' && s[1] == '\0') return false;
    if (s[0] == '1' && s[1] == '\0') return true;
    char lower[16];
    size_t n = 0;
    while (s[n] && n + 1u < sizeof(lower)) {
        lower[n] = (char)tolower((unsigned char)s[n]);
        n++;
    }
    lower[n] = '\0';
    if (strcmp(lower, "false") == 0 || strcmp(lower, "off") == 0 || strcmp(lower, "no") == 0) return false;
    if (strcmp(lower, "true") == 0 || strcmp(lower, "on") == 0 || strcmp(lower, "yes") == 0) return true;
    return fallback;
}

static inline int rt_strcasecmp_ascii(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static inline RtDebugView rt_parse_debug_view(const char *s, RtDebugView fallback) {
    if (!s || !s[0]) return fallback;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end && end != s && *end == '\0') {
        if (v >= (long)DEBUG_RT_OFF && v < (long)DEBUG_RT_COUNT) return (RtDebugView)v;
        return fallback;
    }
    for (int i = 0; i < (int)DEBUG_RT_COUNT; i++) {
        if (rt_strcasecmp_ascii(s, rt_debug_view_name((RtDebugView)i)) == 0) return (RtDebugView)i;
    }
    if (rt_strcasecmp_ascii(s, "gi_raw") == 0) return DEBUG_RT_GI_RAW;
    if (rt_strcasecmp_ascii(s, "gi_denoised") == 0) return DEBUG_RT_GI_DENOISED;
    return fallback;
}

static inline void rt_config_defaults(RtConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->rt_gi = false;
    cfg->rt_reflections = false;
    cfg->rt_ddgi = true;
    cfg->half_res = true;
    cfg->roughness_cutoff = 0.72f;
    cfg->gi_intensity = 1.0f;
    cfg->shadow_strength = 1.0f;
    cfg->reflection_intensity = 1.0f;
    cfg->rough_reflection_intensity = 1.0f;
    cfg->firefly_clamp = 12.0f;
    cfg->ddgi_hysteresis = 0.97f;
    cfg->ddgi_rays_per_probe = 32u;
    cfg->svfg_atrous_gi = 3u;
    cfg->svfg_atrous_refl = 2u;
    cfg->debug_view = DEBUG_RT_OFF;
}

static inline void rt_config_apply_env(RtConfig *cfg) {
    if (!cfg) return;
    const char *s = NULL;
    if ((s = getenv("XCDE_RT_GI")) != NULL) {
        cfg->rt_gi = rt_parse_bool_env(s, cfg->rt_gi);
    }
    if ((s = getenv("XCDE_RT_REFLECTIONS")) != NULL) {
        cfg->rt_reflections = rt_parse_bool_env(s, cfg->rt_reflections);
    }
    if ((s = getenv("XCDE_RT_DDGI")) != NULL) {
        cfg->rt_ddgi = rt_parse_bool_env(s, cfg->rt_ddgi);
    }
    if ((s = getenv("XCDE_RT_HALF_RES")) != NULL) {
        cfg->half_res = rt_parse_bool_env(s, cfg->half_res);
    }
    const char *names[] = {"XCDE_RT_ROUGHNESS_CUTOFF", "XCDE_RT_REFLECTION_INTENSITY", "XCDE_RT_ROUGH_REFLECTION_INTENSITY",
                           "XCDE_RT_GI_INTENSITY", "XCDE_RT_SHADOW_STRENGTH"};
    float *values[] = {&cfg->roughness_cutoff, &cfg->reflection_intensity, &cfg->rough_reflection_intensity,
                       &cfg->gi_intensity, &cfg->shadow_strength};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        s = getenv(names[i]);
        if (!s || !*s) continue;
        char *end;
        float val = strtof(s, &end);
        if (end != s && !*end && isfinite(val))
            *values[i] = rt_clamp_f32(val, 0.0f, i == 0 ? 1.0f : 2.0f);
    }
    if ((s = getenv("XCDE_RT_DEBUG")) != NULL) {
        cfg->debug_view = rt_parse_debug_view(s, cfg->debug_view);
    }
}

// ---- Extension dispatch loader & GPU debug-label helpers ----

static inline void rt_dispatch_load(RtDispatch *d, VkInstance inst, VkDevice dev,
                                    bool rt_supported, bool debug_labels) {
    if (!d) return;
    memset(d, 0, sizeof(*d));
    if (rt_supported && dev != VK_NULL_HANDLE) {
        d->create_as = (PFN_vkCreateAccelerationStructureKHR)
            vkGetDeviceProcAddr(dev, "vkCreateAccelerationStructureKHR");
        d->destroy_as = (PFN_vkDestroyAccelerationStructureKHR)
            vkGetDeviceProcAddr(dev, "vkDestroyAccelerationStructureKHR");
        d->get_build_sizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)
            vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureBuildSizesKHR");
        d->cmd_build_as = (PFN_vkCmdBuildAccelerationStructuresKHR)
            vkGetDeviceProcAddr(dev, "vkCmdBuildAccelerationStructuresKHR");
        d->cmd_copy_as = (PFN_vkCmdCopyAccelerationStructureKHR)
            vkGetDeviceProcAddr(dev, "vkCmdCopyAccelerationStructureKHR");
        d->cmd_write_as_props = (PFN_vkCmdWriteAccelerationStructuresPropertiesKHR)
            vkGetDeviceProcAddr(dev, "vkCmdWriteAccelerationStructuresPropertiesKHR");
        d->get_as_address = (PFN_vkGetAccelerationStructureDeviceAddressKHR)
            vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureDeviceAddressKHR");
        d->get_buf_address = (PFN_vkGetBufferDeviceAddress)
            vkGetDeviceProcAddr(dev, "vkGetBufferDeviceAddress");
        if (!d->get_buf_address) {
            d->get_buf_address = (PFN_vkGetBufferDeviceAddress)
                vkGetDeviceProcAddr(dev, "vkGetBufferDeviceAddressKHR");
        }
    }
    if (debug_labels && inst != VK_NULL_HANDLE) {
        d->cmd_begin_label = (PFN_vkCmdBeginDebugUtilsLabelEXT)
            vkGetInstanceProcAddr(inst, "vkCmdBeginDebugUtilsLabelEXT");
        d->cmd_end_label = (PFN_vkCmdEndDebugUtilsLabelEXT)
            vkGetInstanceProcAddr(inst, "vkCmdEndDebugUtilsLabelEXT");
    }
}

static inline bool rt_dispatch_as_ready(const RtDispatch *d) {
    return d && d->create_as && d->destroy_as && d->get_build_sizes &&
           d->cmd_build_as && d->cmd_copy_as && d->cmd_write_as_props &&
           d->get_as_address && d->get_buf_address;
}

// Callers must ensure vkq_drain() has been invoked before calling label begin/end on a queued cb.
static inline void rt_cmd_label_begin(const RtDispatch *d, VkCommandBuffer cb,
                                      const char *name, const float color[4]) {
    if (!d || !d->cmd_begin_label || cb == VK_NULL_HANDLE || !name) return;
    VkDebugUtilsLabelEXT lbl = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pLabelName = name,
        .color = { color ? color[0] : 0.25f, color ? color[1] : 0.70f,
                   color ? color[2] : 0.95f, color ? color[3] : 1.0f },
    };
    d->cmd_begin_label(cb, &lbl);
}

static inline void rt_cmd_label_end(const RtDispatch *d, VkCommandBuffer cb) {
    if (!d || !d->cmd_end_label || cb == VK_NULL_HANDLE) return;
    d->cmd_end_label(cb);
}

#ifdef RT_STANDALONE_TEST
#define RT_GP_MARK(cb, ...) ((void)(cb))
#else
#define RT_GP_MARK(cb, ...) do { vk_gp_mark((cb), __VA_ARGS__); vkq_drain(); } while (0)
#endif

#ifdef __cplusplus
}
#endif
