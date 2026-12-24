// Bindless scene metadata, descriptor-indexed texture table, scene/sky UBO,
// and Phase 2 raw hit-radiance diagnostic pass (DEBUG_RT_RAW_HIT_RADIANCE).
#include "rt_scene.h"
#include "rt_shaders.h"

#include <stdio.h>

#ifdef RT_STANDALONE_TEST
typedef struct VmaAllocator_T *VmaAllocator;
typedef struct VmaAllocation_T *VmaAllocation;
typedef enum VmaMemoryUsage {
    VMA_MEMORY_USAGE_AUTO = 0,
    VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE = 1,
    VMA_MEMORY_USAGE_AUTO_PREFER_HOST = 2,
} VmaMemoryUsage;
typedef enum VmaAllocationCreateFlagBits {
    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT = 0x00000400,
    VMA_ALLOCATION_CREATE_MAPPED_BIT = 0x00000004,
} VmaAllocationCreateFlagBits;
typedef struct VmaAllocationCreateInfo {
    uint32_t flags;
    VmaMemoryUsage usage;
} VmaAllocationCreateInfo;
typedef struct VmaAllocationInfo {
    void *pMappedData;
} VmaAllocationInfo;

enum { VKM_ESSENTIAL = 0, VKM_CACHE = 1, VKM_OPTIONAL = 2 };
enum { STAGE_COMPUTE = 5 };
enum { TEXTYPE_2D = 1, TEXTYPE_CUBE = 3 };

typedef struct {
    PFN_vkCmdPipelineBarrier2 barrier2;
} RtTestVkDispatch;

typedef struct {
    VkDevice dev;
    RtTestVkDispatch dispatch;
} RtTestVkG;

extern RtTestVkG g_vk;
extern VkResult vkm_buffer(const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, int cls,
                           const char *what, VkBuffer *buf, VmaAllocation *mem, VmaAllocationInfo *info);
extern VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);
extern void vk_defer_buffer(VkBuffer buf, VmaAllocation mem);
extern VkImageView vk_dummy_view(int textype);
extern VkSampler vk_default_sampler(bool linear);
extern VkImageView rt_test_tex_view(TexBackend *b);
extern void vkq_drain(void);
extern void rt_test_destroy_buffer(VkBuffer buf, VmaAllocation mem);
#define RT_LOG(...) ((void)0)
#define RT_DESTROY_BUFFER(buf, mem) rt_test_destroy_buffer((buf), (mem))
#define RT_TEX_VIEW(b) rt_test_tex_view((b))
#define RT_VOLUME_VIEW(b) rt_test_tex_view((b))
#define RT_TEX_TRANSITION(cb, b, l) do { (void)(cb); (void)(b); (void)(l); } while (0)
#else
#include "vk.h"
#include "../../rt.h"
#include "../maxwell/shader.h"
#define RT_LOG(...) LOG(__VA_ARGS__)
#define RT_DESTROY_BUFFER(buf, mem) vmaDestroyBuffer(g_vk.vma, (buf), (mem))
static inline VkImageView rt_scene_resolve_tex_view(TexBackend *b) {
    if (!b || b->image == VK_NULL_HANDLE || b->samples > 1u ||
        b->base_type != VK_IMAGE_VIEW_TYPE_2D || b->aspect != VK_IMAGE_ASPECT_COLOR_BIT) {
        return vk_dummy_view(TEXTYPE_2D);
    }
    VkComponentMapping id = {
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
        VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY
    };
    VkImageView v = vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0u, b->levels ? b->levels : 1u,
                                  0u, 1u, id, VK_IMAGE_ASPECT_COLOR_BIT);
    return (v != VK_NULL_HANDLE) ? v : vk_dummy_view(TEXTYPE_2D);
}
#define RT_TEX_VIEW(b) rt_scene_resolve_tex_view((b))
static VkImageView RT_VOLUME_VIEW(TexBackend *b) {
    if (b->base_type != VK_IMAGE_VIEW_TYPE_3D || !b->image) return VK_NULL_HANDLE;
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_3D, b->format, 0, b->levels ? b->levels : 1,
                         0, 1, (VkComponentMapping){0}, VK_IMAGE_ASPECT_COLOR_BIT);
}
#define RT_TEX_TRANSITION(cb, b, l) vk_tex_transition((cb), (b), (l))
#endif
#include "rt_upload.h"

enum { RT_SCENE_SET0_RING = 16u };

typedef struct {
    VkBuffer buf;
    VmaAllocation mem;
    VkDeviceSize size;
    VkDeviceAddress bda;
    void *mapped;
} RtSceneBuf;

struct RtScene {
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    uint32_t max_instances;
    uint32_t max_bindless;

    // CPU-side staging arrays.
    RtInstanceMeta *metas;
    struct RtPassLink { uint64_t key; uint32_t next; } *passes;
    uint32_t pass_heads[1024]; // one-based indices of color draws
    uint32_t meta_count;
    bool has_depth_masks;
    RtSceneUBO ubo_cpu;
    bool ubo_valid;
    VkImageView cur_depth_view;
    VkImageView cur_lit_view;
    VkImageView cur_shadow_view;

    // Bindless texture slot table (slot 0 reserved for white fallback dummy 2D view).
    TexBackend **tex_slots;
    // References into tex_slots share its image transitions and invalidation.
    struct { uint32_t slot; VkImageView view; } volumes[8];
    uint16_t tex_heads[1024], tex_next[RT_SCENE_MAX_BINDLESS_CAP];
    uint32_t first_free; // lowest invalidated slot, or zero when densely packed
    uint32_t tex_count; // always >= 1 once initialized
    uint32_t ring_tex_high[RT_FRAMES_IN_FLIGHT];
    bool ring_bindless_dirty[RT_FRAMES_IN_FLIGHT];

    // Ring-buffered GPU buffers (host-visible mapped for zero-copy per-frame uploads without in-flight races).
    RtSceneBuf meta_buf[RT_FRAMES_IN_FLIGHT];
    RtSceneBuf ubo_buf[RT_FRAMES_IN_FLIGHT];
    uint32_t frame_ring;
    bool gpu_bufs_ready;
    bool gpu_bufs_failed;

    // Shared descriptors (Set 0 = scene/GBuffer, Set 1 = ring-buffered bindless sampler2D[]).
    VkDescriptorSetLayout set0_dsl;
    VkDescriptorSetLayout set1_dsl;
    VkDescriptorPool set0_pool;
    VkDescriptorPool set1_pool;
    VkDescriptorSet set0_sets[RT_SCENE_SET0_RING];
    uint32_t set0_cursor;
    VkDescriptorSet bindless_sets[RT_FRAMES_IN_FLIGHT];
    // Fallback Set 2 (dummy DDGI bindings) used only when a standalone caller omits views->ddgi_dsl/set.
    VkDescriptorSetLayout fallback_set2_dsl;
    VkDescriptorPool fallback_set2_pool;
    VkDescriptorSet fallback_set2_set;
    RtSceneBuf fallback_ddgi_ubo;
    VkSampler nearest_sampler;
    VkSampler linear_sampler;
    bool gpu_desc_ready;
    bool gpu_desc_failed;

    // Phase 2 raw hit-radiance diagnostic compute pipeline.
    VkShaderModule raw_module;
    VkPipelineLayout raw_layout;
    VkPipeline raw_pipe;
    VkDescriptorSetLayout raw_ddgi_dsl;
    bool raw_init_failed;

    RtSceneStats stats;
};

static void rt_scene_buf_destroy(RtSceneBuf *b, bool immediate) {
    if (!b) return;
    if (b->buf != VK_NULL_HANDLE) {
        if (immediate) {
            RT_DESTROY_BUFFER(b->buf, b->mem);
        } else {
            vk_defer_buffer(b->buf, b->mem);
        }
    }
    memset(b, 0, sizeof(*b));
}

static bool rt_scene_buf_alloc_mapped(RtSceneBuf *out, VkDeviceSize size, VkBufferUsageFlags usage,
                                      const RtDispatch *dispatch, const char *what) {
    memset(out, 0, sizeof(*out));
    if (size == 0u) return false;
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ai = {
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                 VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    VmaAllocationInfo info;
    memset(&info, 0, sizeof(info));
    if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, what, &out->buf, &out->mem, &info) != VK_SUCCESS ||
        out->buf == VK_NULL_HANDLE) {
        return false;
    }
    out->size = size;
    out->mapped = info.pMappedData;
    if (!out->mapped) {
        rt_scene_buf_destroy(out, true);
        return false;
    }
    if ((usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) && dispatch && dispatch->get_buf_address) {
        VkBufferDeviceAddressInfo bdai = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
            .buffer = out->buf,
        };
        out->bda = dispatch->get_buf_address(g_vk.dev, &bdai);
    }
    return true;
}

static void rt_scene_destroy_gpu_desc(RtScene *s) {
    if (s->raw_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, s->raw_pipe, NULL);
        s->raw_pipe = VK_NULL_HANDLE;
    }
    if (s->raw_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, s->raw_layout, NULL);
        s->raw_layout = VK_NULL_HANDLE;
    }
    if (s->raw_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, s->raw_module, NULL);
        s->raw_module = VK_NULL_HANDLE;
    }
    if (s->set1_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, s->set1_pool, NULL);
        s->set1_pool = VK_NULL_HANDLE;
    }
    memset(s->bindless_sets, 0, sizeof(s->bindless_sets));
    if (s->fallback_set2_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, s->fallback_set2_pool, NULL);
        s->fallback_set2_pool = VK_NULL_HANDLE;
    }
    s->fallback_set2_set = VK_NULL_HANDLE;
    if (s->fallback_set2_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, s->fallback_set2_dsl, NULL);
        s->fallback_set2_dsl = VK_NULL_HANDLE;
    }
    rt_scene_buf_destroy(&s->fallback_ddgi_ubo, true);
    if (s->set0_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, s->set0_pool, NULL);
        s->set0_pool = VK_NULL_HANDLE;
    }
    memset(s->set0_sets, 0, sizeof(s->set0_sets));
    if (s->set1_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, s->set1_dsl, NULL);
        s->set1_dsl = VK_NULL_HANDLE;
    }
    if (s->set0_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, s->set0_dsl, NULL);
        s->set0_dsl = VK_NULL_HANDLE;
    }
    if (s->nearest_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(g_vk.dev, s->nearest_sampler, NULL);
        s->nearest_sampler = VK_NULL_HANDLE;
    }
    if (s->linear_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(g_vk.dev, s->linear_sampler, NULL);
        s->linear_sampler = VK_NULL_HANDLE;
    }
    s->raw_ddgi_dsl = VK_NULL_HANDLE;
    s->gpu_desc_ready = false;
    s->raw_init_failed = false;
}

static bool rt_scene_ensure_gpu_bufs(RtScene *s) {
    if (s->gpu_bufs_ready) return true;
    if (s->gpu_bufs_failed || !s->initialized) return false;
    VkDeviceSize meta_bytes = (VkDeviceSize)s->max_instances * sizeof(RtInstanceMeta);
    VkBufferUsageFlags meta_usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (s->caps.buffer_device_address) meta_usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (!rt_scene_buf_alloc_mapped(&s->meta_buf[i], meta_bytes, meta_usage, &s->dispatch, "rt_scene_meta") ||
            !rt_scene_buf_alloc_mapped(&s->ubo_buf[i], sizeof(RtSceneUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                       &s->dispatch, "rt_scene_ubo")) {
            for (uint32_t j = 0u; j <= i; j++) {
                rt_scene_buf_destroy(&s->meta_buf[j], true);
                rt_scene_buf_destroy(&s->ubo_buf[j], true);
            }
            s->gpu_bufs_failed = true;
            RT_LOG("rt_scene: optional GPU buffer allocation failed; disabling scene shading\n");
            return false;
        }
    }
    s->gpu_bufs_ready = true;
    return true;
}

static bool rt_scene_ensure_gpu_desc(RtScene *s) {
    if (s->gpu_desc_ready) return true;
    if (s->gpu_desc_failed || !s->initialized) return false;
    if (g_vk.dev == VK_NULL_HANDLE) return false;

    // Set 0: TLAS, SceneUBO, InstanceMeta SSBO, Depth, Normal, MaterialEtc, EnvCube, Output storage image, SceneLit.
    VkDescriptorSetLayoutBinding set0_bindings[10] = {
        { .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 2u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 3u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 4u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 5u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 6u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 7u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 8u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 9u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo dsl0_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 10u,
        .pBindings = set0_bindings,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl0_ci, NULL, &s->set0_dsl) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }

    // The variable-length 2D array must be the highest binding.
    VkDescriptorBindingFlags bflags[] = {
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT,
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT,
    };
    VkDescriptorSetLayoutBindingFlagsCreateInfo dsl1_flags = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = 2u,
        .pBindingFlags = bflags,
    };
    VkDescriptorSetLayoutBinding set1_binding[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s->max_bindless, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dsl1_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = &dsl1_flags,
        .bindingCount = 2u,
        .pBindings = set1_binding,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl1_ci, NULL, &s->set1_dsl) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }

    VkDescriptorPoolSize pool0_sizes[5] = {
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, RT_SCENE_SET0_RING },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, RT_SCENE_SET0_RING },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RT_SCENE_SET0_RING },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_SCENE_SET0_RING * 6u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RT_SCENE_SET0_RING },
    };
    VkDescriptorPoolCreateInfo dp0_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = RT_SCENE_SET0_RING,
        .poolSizeCount = 5u,
        .pPoolSizes = pool0_sizes,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp0_ci, NULL, &s->set0_pool) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }
    VkDescriptorSetLayout layouts0[RT_SCENE_SET0_RING];
    for (uint32_t i = 0u; i < RT_SCENE_SET0_RING; i++) layouts0[i] = s->set0_dsl;
    VkDescriptorSetAllocateInfo dsai0 = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = s->set0_pool,
        .descriptorSetCount = RT_SCENE_SET0_RING,
        .pSetLayouts = layouts0,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai0, s->set0_sets) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }

    VkDescriptorPoolSize pool1_size = {
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (s->max_bindless + 8u) * RT_FRAMES_IN_FLIGHT
    };
    VkDescriptorPoolCreateInfo dp1_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = RT_FRAMES_IN_FLIGHT,
        .poolSizeCount = 1u,
        .pPoolSizes = &pool1_size,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp1_ci, NULL, &s->set1_pool) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }
    uint32_t var_counts[RT_FRAMES_IN_FLIGHT];
    VkDescriptorSetLayout layouts1[RT_FRAMES_IN_FLIGHT];
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        var_counts[i] = s->max_bindless;
        layouts1[i] = s->set1_dsl;
    }
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO,
        .descriptorSetCount = RT_FRAMES_IN_FLIGHT,
        .pDescriptorCounts = var_counts,
    };
    VkDescriptorSetAllocateInfo dsai1 = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = &var_ai,
        .descriptorPool = s->set1_pool,
        .descriptorSetCount = RT_FRAMES_IN_FLIGHT,
        .pSetLayouts = layouts1,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai1, s->bindless_sets) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }

    VkSamplerCreateInfo near_ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 0.0f,
    };
    VkSamplerCreateInfo lin_ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .maxLod = 8.0f,
    };
    if (vkCreateSampler(g_vk.dev, &near_ci, NULL, &s->nearest_sampler) != VK_SUCCESS ||
        vkCreateSampler(g_vk.dev, &lin_ci, NULL, &s->linear_sampler) != VK_SUCCESS) {
        rt_scene_destroy_gpu_desc(s);
        s->gpu_desc_failed = true;
        return false;
    }

    // Seed all ring slots so every ring writes slot 0 + active slots on first use.
    for (uint32_t r = 0u; r < RT_FRAMES_IN_FLIGHT; r++) {
        s->ring_bindless_dirty[r] = true;
        s->ring_tex_high[r] = 1u;
    }
    s->gpu_desc_ready = true;
    return true;
}

static bool rt_scene_ensure_fallback_set2(RtScene *s) {
    if (s->fallback_set2_set != VK_NULL_HANDLE) return true;
    VkDescriptorSetLayoutBinding b2[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo d2_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3u, .pBindings = b2,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &d2_ci, NULL, &s->fallback_set2_dsl) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u },
    };
    VkDescriptorPoolCreateInfo dp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1u, .poolSizeCount = 2u, .pPoolSizes = ps,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp_ci, NULL, &s->fallback_set2_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = s->fallback_set2_pool, .descriptorSetCount = 1u, .pSetLayouts = &s->fallback_set2_dsl,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai, &s->fallback_set2_set) != VK_SUCCESS) return false;
    if (!rt_scene_buf_alloc_mapped(&s->fallback_ddgi_ubo, 128u, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                                   &s->dispatch, "rt_scene_fallback_ddgi")) {
        return false;
    }
    memset(s->fallback_ddgi_ubo.mapped, 0, 128u);
    rt_flush_upload(s->fallback_ddgi_ubo.mem, 128u);
    VkImageView dummy2d = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorBufferInfo ubo_bi = { s->fallback_ddgi_ubo.buf, 0u, 128u };
    VkDescriptorImageInfo img_ii = { s->linear_sampler, dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet ws[3] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->fallback_set2_set, .dstBinding = 0u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->fallback_set2_set, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &img_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->fallback_set2_set, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &img_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 3u, ws, 0u, NULL);
    return true;
}

static void rt_scene_flush_bindless_descriptors(RtScene *s) {
    uint32_t ring = s->frame_ring % RT_FRAMES_IN_FLIGHT;
    if (!s->gpu_desc_ready || s->bindless_sets[ring] == VK_NULL_HANDLE || !s->ring_bindless_dirty[ring]) return;
    VkImageView fallback = vk_dummy_view(TEXTYPE_2D);
    VkSampler lin = s->linear_sampler ? s->linear_sampler : vk_default_sampler(true);
    if (fallback == VK_NULL_HANDLE || lin == VK_NULL_HANDLE) return;

    uint32_t write_end = s->tex_count > s->ring_tex_high[ring] ? s->tex_count : s->ring_tex_high[ring];
    if (write_end > s->max_bindless) write_end = s->max_bindless;
    if (write_end < 1u) write_end = 1u;

    VkDescriptorImageInfo infos[64];
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = s->bindless_sets[ring],
        .dstBinding = 0u,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = infos,
    };
    for (unsigned v = 0; v < 8; ++v) {
        if (!s->volumes[v].slot) continue;
        infos[0] = (VkDescriptorImageInfo){lin, s->volumes[v].view, VK_IMAGE_LAYOUT_GENERAL};
        write.dstArrayElement = v;
        write.descriptorCount = 1;
        vkUpdateDescriptorSets(g_vk.dev, 1u, &write, 0u, NULL);
    }
    write.dstBinding = 1;
    // All 2D slots belong to one array binding, including cleared tail slots.
    for (uint32_t base = 0; base < write_end; base += 64u) {
        write.dstArrayElement = base;
        write.descriptorCount = write_end - base < 64u ? write_end - base : 64u;
        for (uint32_t j = 0; j < write.descriptorCount; ++j) {
            uint32_t i = base + j;
            VkImageView view = (i && i < s->tex_count && s->tex_slots[i]) ? RT_TEX_VIEW(s->tex_slots[i]) : fallback;
            infos[j] = (VkDescriptorImageInfo){
                .sampler = lin,
                .imageView = view ? view : fallback,
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            };
        }
        vkUpdateDescriptorSets(g_vk.dev, 1u, &write, 0u, NULL);
    }
    s->ring_tex_high[ring] = s->tex_count;
    s->ring_bindless_dirty[ring] = false;
}

static bool rt_scene_ensure_raw_pipeline(RtScene *s, VkDescriptorSetLayout ddgi_dsl) {
    if (s->raw_pipe != VK_NULL_HANDLE && s->raw_ddgi_dsl == ddgi_dsl) return true;
    if (s->raw_init_failed) return false;
    if (!rt_scene_ensure_gpu_desc(s)) return false;
    if (ddgi_dsl == VK_NULL_HANDLE) {
        if (!rt_scene_ensure_fallback_set2(s)) {
            s->raw_init_failed = true;
            return false;
        }
        ddgi_dsl = s->fallback_set2_dsl;
    }
    if (s->raw_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, s->raw_pipe, NULL);
        s->raw_pipe = VK_NULL_HANDLE;
    }
    if (s->raw_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, s->raw_layout, NULL);
        s->raw_layout = VK_NULL_HANDLE;
    }
    if (s->raw_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, s->raw_module, NULL);
        s->raw_module = VK_NULL_HANDLE;
    }

    char src[RT_HIT_SHADER_CAPACITY];
    if (!rt_shader_source(RT_SHD_RAW_HIT_RADIANCE, src, sizeof(src))) {
        s->raw_init_failed = true;
        return false;
    }
    s->raw_module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_RAW_HIT_RADIANCE));
    if (s->raw_module == VK_NULL_HANDLE) {
        s->raw_init_failed = true;
        return false;
    }

    VkDescriptorSetLayout dsls[3] = { s->set0_dsl, s->set1_dsl, ddgi_dsl };
    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 3u,
        .pSetLayouts = dsls,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &s->raw_layout) != VK_SUCCESS) {
        vkDestroyShaderModule(g_vk.dev, s->raw_module, NULL);
        s->raw_module = VK_NULL_HANDLE;
        s->raw_init_failed = true;
        return false;
    }
    VkComputePipelineCreateInfo cp_ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = s->raw_module,
            .pName = "main",
        },
        .layout = s->raw_layout,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &s->raw_pipe) != VK_SUCCESS) {
        vkDestroyPipelineLayout(g_vk.dev, s->raw_layout, NULL);
        vkDestroyShaderModule(g_vk.dev, s->raw_module, NULL);
        s->raw_layout = VK_NULL_HANDLE;
        s->raw_module = VK_NULL_HANDLE;
        s->raw_init_failed = true;
        return false;
    }
    s->raw_ddgi_dsl = ddgi_dsl;
    return true;
}

RtScene *rt_scene_create(void) {
    return (RtScene *)calloc(1u, sizeof(RtScene));
}

void rt_scene_free(RtScene *s) {
    if (!s) return;
    rt_scene_destroy(s);
    free(s);
}

bool rt_scene_init(RtScene *s, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtSceneDesc *desc) {
    if (!s || !caps || !caps->supported) return false;
    rt_scene_destroy(s);

    s->caps = *caps;
    if (dispatch) s->dispatch = *dispatch;
    s->max_instances = (desc && desc->max_instances > 0u) ? desc->max_instances : RT_DEFAULT_MAX_INSTANCES;

    uint32_t cap_limit = caps->max_bindless_textures > 0u ? caps->max_bindless_textures : RT_SCENE_MAX_BINDLESS_CAP;
    if (cap_limit > RT_SCENE_MAX_BINDLESS_CAP) cap_limit = RT_SCENE_MAX_BINDLESS_CAP;
    uint32_t want_bindless = (desc && desc->max_bindless_textures > 0u) ? desc->max_bindless_textures : cap_limit;
    if (want_bindless > cap_limit) want_bindless = cap_limit;
    if (want_bindless < 1u) want_bindless = 1u;
    s->max_bindless = want_bindless;

    s->metas = (RtInstanceMeta *)calloc(s->max_instances, sizeof(RtInstanceMeta));
    s->tex_slots = (TexBackend **)calloc(s->max_bindless, sizeof(TexBackend *));
    s->passes = calloc(s->max_instances, sizeof(*s->passes));
    if (!s->passes || !s->metas || !s->tex_slots) {
        rt_scene_destroy(s);
        return false;
    }

    // Slot 0 is permanently reserved for the fallback white 2D texture.
    // GPU meta/UBO buffers are allocated lazily on first active frame (zero VRAM when RT is off).
    s->tex_slots[0] = NULL;
    s->tex_count = 1u;
    for (uint32_t r = 0u; r < RT_FRAMES_IN_FLIGHT; r++) {
        s->ring_bindless_dirty[r] = true;
        s->ring_tex_high[r] = 1u;
    }
    s->stats.bindless_capacity = s->max_bindless;
    s->stats.bindless_used = 1u;
    s->initialized = true;
    return true;
}

void rt_scene_reset(RtScene *s) {
    if (!s || !s->initialized) return;
    s->meta_count = 0u;
    s->has_depth_masks = false;
    memset(s->pass_heads, 0, sizeof s->pass_heads);
    memset(s->tex_heads, 0, sizeof s->tex_heads);
    memset(s->volumes, 0, sizeof s->volumes);
    s->first_free = 0;
    s->ubo_valid = false;
    for (uint32_t i = 1u; i < s->max_bindless; i++) {
        s->tex_slots[i] = NULL;
    }
    for (uint32_t r = 0u; r < RT_FRAMES_IN_FLIGHT; r++) {
        s->ring_bindless_dirty[r] = true;
    }
    s->tex_count = 1u;
    s->stats.instance_count = 0u;
    s->stats.bindless_used = 1u;
}

void rt_scene_destroy(RtScene *s) {
    if (!s) return;
    rt_scene_destroy_gpu_desc(s);
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        rt_scene_buf_destroy(&s->meta_buf[i], true);
        rt_scene_buf_destroy(&s->ubo_buf[i], true);
    }
    free(s->passes);
    free(s->metas);
    free(s->tex_slots);
    memset(s, 0, sizeof(*s));
}

static uint32_t rt_texture_bucket(const TexBackend *tex) {
    return ((uint32_t)((uintptr_t)tex >> 4) * 2654435761u) >> 22;
}

void rt_scene_texture_gone(RtScene *s, const TexBackend *b) {
    if (!s || !s->initialized || !b) return;
    uint16_t *link = &s->tex_heads[rt_texture_bucket(b)];
    while (*link) {
        uint32_t i = *link;
        if (s->tex_slots[i] == b) {
            *link = s->tex_next[i];
            if (!s->first_free || i < s->first_free) s->first_free = i;
            s->tex_slots[i] = NULL;
            for (unsigned v = 0; v < 8; ++v)
                if (s->volumes[v].slot == i) s->volumes[v].slot = 0;
            // A recycled descriptor must not retarget previously captured draws.
            for (uint32_t j = 0; j < s->meta_count; ++j) {
                RtInstanceMeta *m = &s->metas[j];
                bool incomplete = m->albedo_tex_idx == i;
                if (m->material_tex_idx == i) {
                    m->material_tex_idx = 0;
                    m->index_type_flags &= ~(RT_META_FLAG_BC5 | RT_META_FLAG_SIGNED);
                }
                for (unsigned k = 0; k < RT_MAP_COUNT; ++k) {
                    if ((m->maps[k] & 0x3fffffffu) != i) continue;
                    m->maps[k] = 0;
                    if (k >= RT_PROP0) m->layer.property = 0;
                    else incomplete |= m->layer.mode && k != RT_OPACITY;
                }
                if (incomplete) {
                    m->albedo_tex_idx = 0;
                    m->layer.mode = 0;
                    m->layer.property = 0;
                    m->known &= ~RT_HAS_COLOR;
                }
            }
            for (uint32_t r = 0u; r < RT_FRAMES_IN_FLIGHT; r++) s->ring_bindless_dirty[r] = true;
            s->stats.tex_invalidations++;
            return;
        }
        link = &s->tex_next[i];
    }
}

void rt_scene_begin_frame(RtScene *s) {
    if (!s || !s->initialized) return;
    s->frame_ring = (s->frame_ring + 1u) % RT_FRAMES_IN_FLIGHT;
    s->meta_count = 0u;
    s->has_depth_masks = false;
    memset(s->pass_heads, 0, sizeof s->pass_heads);
    memset(s->tex_heads, 0, sizeof s->tex_heads);
    memset(s->volumes, 0, sizeof s->volumes);
    s->first_free = 0;
    for (uint32_t i = 1u; i < s->tex_count; i++) {
        s->tex_slots[i] = NULL;
    }
    s->ring_bindless_dirty[s->frame_ring] = true;
    s->tex_count = 1u;
    s->stats.instance_count = 0u;
    s->stats.bindless_used = 1u;
}

uint32_t rt_scene_register_texture(RtScene *s, TexBackend *tex) {
    if (!s || !s->initialized || !tex) return 0u;
    uint32_t bucket = rt_texture_bucket(tex);
    for (uint32_t i = s->tex_heads[bucket]; i; i = s->tex_next[i]) {
        if (s->tex_slots[i] == tex) {
            s->stats.tex_dedup_hits++;
            return i;
        }
    }
    uint32_t slot = s->first_free;
    if (slot) {
        uint32_t next = slot + 1;
        while (next < s->tex_count && s->tex_slots[next]) ++next;
        s->first_free = next < s->tex_count ? next : 0;
    } else {
        if (s->tex_count >= s->max_bindless) return 0u;
        slot = s->tex_count++;
    }
    s->tex_next[slot] = s->tex_heads[bucket];
    s->tex_heads[bucket] = (uint16_t)slot;
    s->tex_slots[slot] = tex;
    s->ring_bindless_dirty[s->frame_ring % RT_FRAMES_IN_FLIGHT] = true;
    s->stats.bindless_used = s->tex_count;
    return slot;
}

int32_t rt_scene_register_instance(RtScene *s, const RtSceneInstanceInput *inst) {
    if (!s || !s->initialized || !inst) return -1;
    if (s->meta_count >= s->max_instances) return -1;

    uint32_t itype = RT_META_INDEX_NONE;
    if (inst->index_type == VK_INDEX_TYPE_UINT16) itype = RT_META_INDEX_U16;
    else if (inst->index_type == VK_INDEX_TYPE_UINT32) itype = RT_META_INDEX_U32;
    uint32_t flags = itype;
    if (inst->has_normal) flags |= RT_META_FLAG_HAS_NORMAL;
    if (inst->has_uv) flags |= RT_META_FLAG_HAS_UV;
    if (inst->is_opaque) flags |= RT_META_FLAG_OPAQUE;

    uint32_t albedo_idx = rt_scene_register_texture(s, inst->albedo_tex);
    uint32_t mat_idx = rt_scene_register_texture(s, inst->material_tex);
    if (albedo_idx && rt_sample_is_linear(inst->albedo_format)) flags |= RT_META_FLAG_LINEAR;
    if (mat_idx && (inst->material_format == VK_FORMAT_BC5_UNORM_BLOCK ||
                    inst->material_format == VK_FORMAT_BC5_SNORM_BLOCK)) {
        flags |= RT_META_FLAG_BC5;
        if (inst->material_format == VK_FORMAT_BC5_SNORM_BLOCK) flags |= RT_META_FLAG_SIGNED;
    }
    if (!inst->is_opaque) {
        flags |= ((uint32_t)inst->alpha_func & 15u) << 8;
        flags |= (uint32_t)inst->alpha_ref << 16;
    }

    uint32_t idx = s->meta_count++;
    RtInstanceMeta *m = &s->metas[idx];
    memset(m, 0, sizeof(*m));
    m->vb_bda = inst->vb_bda;
    m->ib_bda = inst->ib_bda;
    m->vertex_stride = inst->vertex_stride;
    m->normal_offset = inst->normal_offset;
    m->uv_offset = inst->uv_offset;
    m->index_type_flags = flags;
    m->albedo_tex_idx = albedo_idx;
    m->material_tex_idx = mat_idx;
    m->known = inst->surface.known;
    if (m->known & RT_DEPTH_MASK) s->has_depth_masks = true;
    m->layer = inst->surface.layer;
    if (albedo_idx && (m->known & RT_VOLUME_COLOR)) {
        m->albedo_tex_idx = 0;
        for (unsigned v = 0; v < 8; ++v) {
            if (s->volumes[v].slot && s->volumes[v].slot != albedo_idx) continue;
            if (!s->volumes[v].slot) {
                VkImageView view = RT_VOLUME_VIEW(inst->albedo_tex);
                if (!view) break;
                s->volumes[v].view = view;
                s->volumes[v].slot = albedo_idx;
            }
            m->layer.second[1] = (float)v;
            m->albedo_tex_idx = albedo_idx;
            break;
        }
    }
    for (unsigned k = 0; k < RT_MAP_COUNT; ++k) {
        uint32_t slot = rt_scene_register_texture(s, inst->surface.maps[k]);
        if (!slot && k >= RT_PROP0 && inst->surface.maps[k]) m->layer.property = 0;
        if (slot) m->maps[k] = slot | ((uint32_t)(inst->surface.channels[k] & 3u) << 30);
    }
    bool complete = albedo_idx && m->maps[RT_DETAIL];
    for (unsigned k = 0; k < RT_PROP0; ++k)
        if (k != RT_OPACITY && inst->surface.maps[k] && !m->maps[k]) complete = false;
    if (m->layer.mode && !complete) {
        m->known &= ~RT_HAS_COLOR;
        m->layer.mode = 0;
        m->layer.property = 0;
        m->albedo_tex_idx = 0;
    }
    m->base_color_rgba8 = rt_pack_unorm8x4(inst->base_color[0], inst->base_color[1],
                                           inst->base_color[2], inst->base_color[3]);
    m->rough_metal_emissive_packed = rt_pack_rme(inst->roughness, inst->metallic, inst->emissive_scale);
    m->pos_offset = inst->pos_offset;
    m->reserved[0] = inst->attr_formats;
    m->reserved[1] = inst->uv_stride;
    m->reserved[2] = inst->uv_base;
    uint64_t key = inst->surface.draw_key;
    s->passes[idx].key = key;
    if (key && m->albedo_tex_idx && !m->layer.mode && !inst->uv_stride && !(m->known & (RT_DEPTH_MASK | RT_VOLUME_COLOR))) {
        uint32_t *head = &s->pass_heads[key & 1023u];
        s->passes[idx].next = *head;
        *head = idx + 1u;
    }
    s->stats.instance_count = s->meta_count;
    return (int32_t)idx;
}

static void rt_scene_copy_vec3_sanitized(float dst[3], const float src[3], float fb_x, float fb_y, float fb_z) {
    dst[0] = rt_sanitize_f32(src[0], fb_x);
    dst[1] = rt_sanitize_f32(src[1], fb_y);
    dst[2] = rt_sanitize_f32(src[2], fb_z);
}

static bool rt_same_properties(const RtInstanceMeta *a, const RtInstanceMeta *b) {
    return ((a->known ^ b->known) & (RT_HAS_METAL | RT_HAS_SMOOTH)) == 0 &&
           ((a->rough_metal_emissive_packed ^ b->rough_metal_emissive_packed) & 0xffffu) == 0 &&
           a->maps[RT_METAL] == b->maps[RT_METAL] && a->maps[RT_SMOOTH] == b->maps[RT_SMOOTH] &&
           a->layer.property == b->layer.property &&
           !memcmp(a->layer.pbr, b->layer.pbr, sizeof a->layer.pbr) &&
           !memcmp(a->maps+RT_PROP0, b->maps+RT_PROP0, (RT_MAP_COUNT-RT_PROP0)*sizeof(uint32_t));
}

static void rt_scene_resolve_depth_masks(RtScene *s) {
    // Resolve depth-only masks after all color passes, independent of
    // submission order. Only reuse the identical live descriptor and UV.
    uint32_t color[RT_SCENE_MAX_BINDLESS_CAP] = {0};
    bool conflict[RT_SCENE_MAX_BINDLESS_CAP] = {0};
    for (uint32_t i = 0; i < s->meta_count; ++i) {
        const RtInstanceMeta *m = &s->metas[i];
        if (m->albedo_tex_idx && !m->layer.mode && !(m->known & (RT_DEPTH_MASK | RT_VOLUME_COLOR))) {
            uint32_t slot = m->albedo_tex_idx;
            if (color[slot] && !rt_same_properties(&s->metas[color[slot]-1], m)) conflict[slot] = true;
            color[slot] = i+1;
        }
    }
    for (uint32_t i = 0; i < s->meta_count; ++i) {
        RtInstanceMeta *m = &s->metas[i];
        if (!(m->known & RT_DEPTH_MASK)) continue;
        uint32_t slot = m->maps[RT_OPACITY] & 0x3fffffffu;
        if ((m->maps[RT_OPACITY] >> 30) == 3u && color[slot]) {
            m->albedo_tex_idx = slot;
            m->index_type_flags |= s->metas[color[slot]-1].index_type_flags & RT_META_FLAG_LINEAR;
        }
        // Red-only masks and depth encoders carry no usable RGB. Resolve
        // against the same source range only when the color draw is unique.
        uint64_t key = s->passes[i].key;
        bool same = true;
        const RtInstanceMeta *src = NULL;
        for (uint32_t j = s->pass_heads[key & 1023u]; j && key && !m->reserved[1]; j = s->passes[j-1].next) {
            const RtInstanceMeta *p = &s->metas[j-1];
            if (s->passes[j-1].key != key || !p->albedo_tex_idx ||
                !(p->index_type_flags & RT_META_FLAG_HAS_UV) || p->vertex_stride != m->vertex_stride) continue;
            if (m->albedo_tex_idx && m->albedo_tex_idx != p->albedo_tex_idx) continue;
            if (src && !rt_same_properties(src, p)) same = false;
            if (src && (src->albedo_tex_idx != p->albedo_tex_idx || src->uv_offset != p->uv_offset ||
                        src->reserved[0] != p->reserved[0])) {
                src = NULL;
                break;
            }
            src = p;
        }
        if (src) {
            m->albedo_tex_idx = src->albedo_tex_idx;
            m->uv_offset = src->uv_offset;
            m->reserved[0] = (m->reserved[0] & ~0xf00u) | (src->reserved[0] & 0xf00u);
            m->index_type_flags |= RT_META_FLAG_HAS_UV | (src->index_type_flags & RT_META_FLAG_LINEAR);
        } else if (m->albedo_tex_idx == slot && color[slot] && !conflict[slot]) {
            src = &s->metas[color[slot]-1];
        }
        if (!src || !same) continue;
        m->maps[RT_METAL] = src->maps[RT_METAL];
        m->maps[RT_SMOOTH] = src->maps[RT_SMOOTH];
        memcpy(m->maps+RT_PROP0, src->maps+RT_PROP0, (RT_MAP_COUNT-RT_PROP0)*sizeof(uint32_t));
        m->layer = src->layer;
        m->known |= src->known & (RT_HAS_METAL | RT_HAS_SMOOTH);
        m->rough_metal_emissive_packed = (m->rough_metal_emissive_packed & 0xffff0000u) |
                                          (src->rough_metal_emissive_packed & 0xffffu);
    }
}

bool rt_scene_upload(RtScene *s, const RtSceneFrameParams *params) {
    if (!s || !s->initialized || !params) return false;

    RtSceneUBO *u = &s->ubo_cpu;
    memset(u, 0, sizeof(*u));
    memcpy(u->view, params->view, sizeof(u->view));
    memcpy(u->proj, params->proj, sizeof(u->proj));
    memcpy(u->inv_view_proj, params->inv_view_proj, sizeof(u->inv_view_proj));
    memcpy(u->prev_view_proj, params->prev_view_proj, sizeof(u->prev_view_proj));

    rt_scene_copy_vec3_sanitized(u->cam_pos_time, params->cam_pos, 0.0f, 0.0f, 0.0f);
    u->cam_pos_time[3] = rt_sanitize_f32(params->time_sec, 0.0f);

    // Normalize sun direction safely.
    float sx = rt_sanitize_f32(params->sun_dir[0], 0.3f);
    float sy = rt_sanitize_f32(params->sun_dir[1], 0.8f);
    float sz = rt_sanitize_f32(params->sun_dir[2], 0.4f);
    float slen = sqrtf(sx * sx + sy * sy + sz * sz);
    if (!rt_is_finite_f32(slen) || slen < 1e-5f) {
        sx = 0.0f; sy = 1.0f; sz = 0.0f;
    } else {
        sx /= slen; sy /= slen; sz /= slen;
    }
    u->sun_dir_intensity[0] = sx;
    u->sun_dir_intensity[1] = sy;
    u->sun_dir_intensity[2] = sz;
    u->sun_dir_intensity[3] = rt_clamp_f32(params->sun_dir[3], 0.0f, 100.0f);

    float shx = params->has_shadow_dir ? rt_sanitize_f32(params->shadow_dir[0], sx) : sx;
    float shy = params->has_shadow_dir ? rt_sanitize_f32(params->shadow_dir[1], sy) : sy;
    float shz = params->has_shadow_dir ? rt_sanitize_f32(params->shadow_dir[2], sz) : sz;
    float shlen = sqrtf(shx * shx + shy * shy + shz * shz);
    if (!rt_is_finite_f32(shlen) || shlen < 1e-5f) {
        shx = sx; shy = sy; shz = sz;
    } else {
        shx /= shlen; shy /= shlen; shz /= shlen;
    }
    u->shadow_dir[0] = shx;
    u->shadow_dir[1] = shy;
    u->shadow_dir[2] = shz;
    u->shadow_dir[3] = u->sun_dir_intensity[3];

    memcpy(u->points, params->points, sizeof(u->points));
    u->sun_color_ambient[0] = rt_clamp_f32(params->sun_color[0], 0.0f, 100.0f);
    u->sun_color_ambient[1] = rt_clamp_f32(params->sun_color[1], 0.0f, 100.0f);
    u->sun_color_ambient[2] = rt_clamp_f32(params->sun_color[2], 0.0f, 100.0f);
    u->sun_color_ambient[3] = rt_clamp_f32(params->sun_color[3], 0.0f, 10.0f);

    rt_scene_copy_vec3_sanitized(u->sky_zenith, params->sky_zenith, 0.12f, 0.28f, 0.65f);
    u->sky_zenith[3] = params->has_env_cube ? 1.0f : 0.0f;
    rt_scene_copy_vec3_sanitized(u->sky_horizon, params->sky_horizon, 0.55f, 0.68f, 0.88f);
    u->sky_horizon[3] = rt_clamp_f32(params->max_dist > 0.0f ? params->max_dist : 1000.0f, 1.0f, 100000.0f);
    rt_scene_copy_vec3_sanitized(u->sky_ground, params->sky_ground, 0.10f, 0.09f, 0.08f);
    u->sky_ground[3] = rt_clamp_f32(params->roughness_cutoff, 0.0f, 1.0f);

    u->rt_params[0] = rt_clamp_f32(params->firefly_clamp > 0.0f ? params->firefly_clamp : 12.0f, 0.1f, 1000.0f);
    u->rt_params[1] = rt_clamp_f32(params->cone_spread > 0.0f ? params->cone_spread : 0.015f, 1e-4f, 1.0f);
    u->rt_params[2] = rt_clamp_f32(params->fade_width > 0.0f ? params->fade_width : 0.15f, 1e-4f, 1.0f);
    u->rt_params[3] = rt_clamp_f32(params->env_intensity > 0.0f ? params->env_intensity : 1.0f, 0.0f, 100.0f);

    u->dims[0] = params->full_width;
    u->dims[1] = params->full_height;
    u->dims[2] = params->trace_width > 0u ? params->trace_width : params->full_width;
    u->dims[3] = params->trace_height > 0u ? params->trace_height : params->full_height;

    uint32_t rt_flags = 0u;
    if (params->depth_minus_one) rt_flags |= RT_SCENE_FLAG_DM1;
    if (params->ddgi_enabled)    rt_flags |= RT_SCENE_FLAG_DDGI;
    if (params->half_res)        rt_flags |= RT_SCENE_FLAG_HALF_RES;
    if (params->has_env_cube)    rt_flags |= RT_SCENE_FLAG_HAS_ENV_CUBE;
    if (params->has_shadow)      rt_flags |= RT_SCENE_FLAG_HAS_SHADOW;
    if (params->rt_shadows)      rt_flags |= RT_SCENE_FLAG_RT_SHADOWS;
    if (params->has_lit)         rt_flags |= RT_SCENE_FLAG_HAS_LIT;

    u->flags[0] = params->frame_index;
    u->flags[1] = rt_flags;
    u->flags[2] = s->meta_count;
    u->flags[3] = (uint32_t)params->debug_view;
    u->counters = params->counters;
    u->water_tlas = params->water_tlas;

    if (!rt_scene_ensure_gpu_bufs(s)) {
        return false;
    }
    uint32_t ring = s->frame_ring % RT_FRAMES_IN_FLIGHT;
    if (s->ubo_buf[ring].mapped) {
        memcpy(s->ubo_buf[ring].mapped, u, sizeof(*u));
        rt_flush_upload(s->ubo_buf[ring].mem, sizeof(*u));
        s->stats.ubo_uploads++;
    }
    if (s->meta_buf[ring].mapped && s->meta_count > 0u) {
        size_t bytes = (size_t)s->meta_count * sizeof(RtInstanceMeta);
        if (s->has_depth_masks) rt_scene_resolve_depth_masks(s);
        memcpy(s->meta_buf[ring].mapped, s->metas, bytes);
        rt_flush_upload(s->meta_buf[ring].mem, bytes);
        s->stats.meta_uploads++;
    }
    s->ubo_valid = true;

    if (s->gpu_desc_ready) {
        rt_scene_flush_bindless_descriptors(s);
    }
    return true;
}

void rt_scene_transition_bindless(RtScene *s, VkCommandBuffer cb) {
    if (!s || !s->initialized || cb == VK_NULL_HANDLE) return;
    for (uint32_t i = 1u; i < s->tex_count; i++) {
        if (s->tex_slots[i] != NULL) {
            RT_TEX_TRANSITION(cb, s->tex_slots[i], VK_IMAGE_LAYOUT_GENERAL);
        }
    }
}

bool rt_scene_record_raw_radiance(RtScene *s, VkCommandBuffer cb, VkAccelerationStructureKHR tlas,
                                  const RtScenePassViews *views) {
    if (!s || !s->initialized || !s->ubo_valid || cb == VK_NULL_HANDLE || tlas == VK_NULL_HANDLE || !views) {
        return false;
    }
    if (views->depth_view == VK_NULL_HANDLE || views->normal_view == VK_NULL_HANDLE ||
        views->material_etc_view == VK_NULL_HANDLE || views->out_view == VK_NULL_HANDLE) {
        return false;
    }
    // Dispatch at full resolution so debug_img is completely populated even when half_res == true.
    uint32_t w = s->ubo_cpu.dims[0] ? s->ubo_cpu.dims[0] : s->ubo_cpu.dims[2];
    uint32_t h = s->ubo_cpu.dims[1] ? s->ubo_cpu.dims[1] : s->ubo_cpu.dims[3];
    if (w == 0u || h == 0u) return false;
    if (!rt_scene_ensure_raw_pipeline(s, views->ddgi_dsl)) return false;

    rt_scene_flush_bindless_descriptors(s);

    uint32_t ring = s->frame_ring % RT_FRAMES_IN_FLIGHT;
    VkDescriptorSet set0 = s->set0_sets[s->set0_cursor % RT_SCENE_SET0_RING];
    s->set0_cursor++;
    VkDescriptorSet set2 = views->ddgi_set != VK_NULL_HANDLE ? views->ddgi_set : s->fallback_set2_set;
    if (set2 == VK_NULL_HANDLE) return false;

    VkImageView env_view = views->env_cube_view != VK_NULL_HANDLE
        ? views->env_cube_view : vk_dummy_view(TEXTYPE_CUBE);

    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = {
        .buffer = s->ubo_buf[ring].buf, .offset = 0u, .range = sizeof(RtSceneUBO)
    };
    VkDescriptorBufferInfo meta_bi = {
        .buffer = s->meta_buf[ring].buf, .offset = 0u, .range = s->meta_buf[ring].size
    };
    VkDescriptorImageInfo depth_ii = {
        .sampler = s->nearest_sampler, .imageView = views->depth_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo norm_ii = {
        .sampler = s->nearest_sampler, .imageView = views->normal_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo etc_ii = {
        .sampler = s->nearest_sampler, .imageView = views->material_etc_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo env_ii = {
        .sampler = s->linear_sampler, .imageView = env_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo out_ii = {
        .imageView = views->out_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkImageView lit_v = views->lit_view != VK_NULL_HANDLE ? views->lit_view
                      : (s->cur_lit_view != VK_NULL_HANDLE ? s->cur_lit_view : vk_dummy_view(TEXTYPE_2D));
    VkDescriptorImageInfo lit_ii = {
        .sampler = s->linear_sampler, .imageView = lit_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkImageView shadow_v = s->cur_shadow_view != VK_NULL_HANDLE ? s->cur_shadow_view : vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo shadow_ii = {
        .sampler = s->linear_sampler, .imageView = shadow_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkWriteDescriptorSet writes[10] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &as_w,
          .dstSet = set0, .dstBinding = 0u, .descriptorCount = 1u,
          .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
          .pBufferInfo = &ubo_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &meta_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 3u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &depth_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 4u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &norm_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 5u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &etc_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 6u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &env_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 7u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = &out_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 8u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &lit_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 9u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &shadow_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 10u, writes, 0u, NULL);

    VkDescriptorSet sets[3] = { set0, s->bindless_sets[ring], set2 };
    const float lbl_color[4] = { 0.95f, 0.72f, 0.25f, 1.0f };
    RT_GP_MARK(cb, "rt: raw hit radiance");
    vkq_drain();
    rt_cmd_label_begin(&s->dispatch, cb, "RT: Raw Hit Radiance", lbl_color);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s->raw_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s->raw_layout, 0u, 3u, sets, 0u, NULL);
    vkCmdDispatch(cb, (w + 7u) / 8u, (h + 7u) / 8u, 1u);
    rt_cmd_label_end(&s->dispatch, cb);
    return true;
}

void rt_scene_set_frame_views(RtScene *s, VkImageView depth_view, VkImageView lit_view) {
    if (!s) return;
    s->cur_depth_view = depth_view;
    s->cur_lit_view = lit_view;
}

void rt_scene_set_shadow_view(RtScene *s, VkImageView shadow_view) {
    if (!s) return;
    s->cur_shadow_view = shadow_view;
}

VkImageView rt_scene_depth_view(const RtScene *s) {
    return s ? s->cur_depth_view : VK_NULL_HANDLE;
}

VkImageView rt_scene_lit_view(const RtScene *s) {
    return s ? s->cur_lit_view : VK_NULL_HANDLE;
}

VkImageView rt_scene_shadow_view(const RtScene *s) {
    return s ? s->cur_shadow_view : VK_NULL_HANDLE;
}

bool rt_scene_prepare_descriptors(RtScene *s) {
    if (!s || !s->initialized) return false;
    if (!rt_scene_ensure_gpu_bufs(s)) return false;
    if (!rt_scene_ensure_gpu_desc(s)) return false;
    rt_scene_flush_bindless_descriptors(s);
    return true;
}

VkDescriptorSet rt_scene_alloc_set0(RtScene *s) {
    if (!s || !s->gpu_desc_ready) return VK_NULL_HANDLE;
    VkDescriptorSet set0 = s->set0_sets[s->set0_cursor % RT_SCENE_SET0_RING];
    s->set0_cursor++;
    return set0;
}

VkDescriptorSetLayout rt_scene_set0_layout(const RtScene *s) { return s ? s->set0_dsl : VK_NULL_HANDLE; }
VkDescriptorSetLayout rt_scene_set1_layout(const RtScene *s) { return s ? s->set1_dsl : VK_NULL_HANDLE; }
VkDescriptorSet rt_scene_bindless_set(const RtScene *s) {
    return s ? s->bindless_sets[s->frame_ring % RT_FRAMES_IN_FLIGHT] : VK_NULL_HANDLE;
}
VkBuffer rt_scene_meta_buffer(const RtScene *s) {
    return s ? s->meta_buf[s->frame_ring % RT_FRAMES_IN_FLIGHT].buf : VK_NULL_HANDLE;
}
VkDeviceSize rt_scene_meta_size(const RtScene *s) {
    return s ? s->meta_buf[s->frame_ring % RT_FRAMES_IN_FLIGHT].size : 0u;
}
VkBuffer rt_scene_ubo_buffer(const RtScene *s) {
    return s ? s->ubo_buf[s->frame_ring % RT_FRAMES_IN_FLIGHT].buf : VK_NULL_HANDLE;
}
VkDeviceSize rt_scene_ubo_size(const RtScene *s) {
    return s ? s->ubo_buf[s->frame_ring % RT_FRAMES_IN_FLIGHT].size : 0u;
}
VkSampler rt_scene_nearest_sampler(const RtScene *s) { return s ? s->nearest_sampler : VK_NULL_HANDLE; }
VkSampler rt_scene_linear_sampler(const RtScene *s) { return s ? s->linear_sampler : VK_NULL_HANDLE; }
const RtSceneUBO *rt_scene_ubo(const RtScene *s) { return (s && s->ubo_valid) ? &s->ubo_cpu : NULL; }
const RtInstanceMeta *rt_scene_metas(const RtScene *s, uint32_t *out_count) {
    if (out_count) *out_count = s ? s->meta_count : 0u;
    return s ? s->metas : NULL;
}
const RtSceneStats *rt_scene_stats(const RtScene *s) { return s ? &s->stats : NULL; }
const TexBackend *rt_scene_bindless_slot_tex(const RtScene *s, uint32_t slot) {
    if (!s || !s->tex_slots || slot >= s->tex_count) return NULL;
    return s->tex_slots[slot];
}
