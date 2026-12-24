// Phase 2 RT Reflections pass: half-res (or full-res) GGX VNDF 1 spp glossy reflections.
#include "rt_reflect.h"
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
enum { VMA_ALLOCATION_CREATE_MAPPED_BIT = 0x4, VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT = 0x400 };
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
extern VkResult vkm_image(const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, int cls,
                          const char *what, VkImage *img, VmaAllocation *mem, VmaAllocationInfo *info);
extern VkResult vkm_buffer(const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, int cls,
                           const char *what, VkBuffer *buf, VmaAllocation *mem, VmaAllocationInfo *info);
extern VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);
extern VkImageView vk_dummy_view(int textype);
extern void vkq_drain(void);
extern void rt_test_destroy_image(VkImage img, VmaAllocation mem);
extern void rt_test_destroy_buffer(VkBuffer buf, VmaAllocation mem);
#define RT_LOG(...) ((void)0)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_DESTROY_IMAGE(img, mem) rt_test_destroy_image((img), (mem))
#define RT_DESTROY_BUFFER(buf, mem) rt_test_destroy_buffer((buf), (mem))
#define RT_DEFER_IMAGE(img, mem) rt_test_destroy_image((img), (mem))
#define RT_DEFER_VIEW(v) vkDestroyImageView(g_vk.dev, (v), NULL)
#else
#include "vk.h"
#include "../../rt.h"
#include "../maxwell/shader.h"
#define RT_LOG(...) LOG(__VA_ARGS__)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_DESTROY_IMAGE(img, mem) vmaDestroyImage(g_vk.vma, (img), (mem))
#define RT_DESTROY_BUFFER(buf, mem) vmaDestroyBuffer(g_vk.vma, (buf), (mem))
#define RT_DEFER_IMAGE(img, mem) vk_defer_image((img), (mem))
#define RT_DEFER_VIEW(v) vk_defer_view((v))
#endif
#include "rt_upload.h"

// Shared with RT_GLSL_SURFACE_HISTORY. Each slot contains a VP matrix and RGBA32UI samples.
enum { HISTORY_SLOTS = 12, HISTORY_INTERVAL = 15, HISTORY_BYTES = HISTORY_SLOTS * (64 + 384 * 216 * 16) };

struct RtReflect {
    VkBuffer history;
    VmaAllocation history_mem;
    VkDescriptorSetLayout history_dsl;
    VkDescriptorPool history_pool;
    VkDescriptorSet history_set;
    uint32_t next_slot, valid_slots, last_capture, last_frame;
    float last_camera[3];
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    bool half_res;

    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;

    VkImage raw_image;
    VmaAllocation raw_mem;
    VkImageView raw_view;
    bool raw_layout_ready;

    VkShaderModule module;
    VkPipelineLayout layout;
    VkPipeline pipe;
    VkShaderModule water_module;
    VkPipeline water_pipe;
    VkDescriptorSetLayout ddgi_dsl_bound;
    // Fallback Set 2 (dummy DDGI) used only when standalone caller omits views->ddgi_dsl/set.
    VkDescriptorSetLayout fb_set2_dsl;
    VkDescriptorPool fb_set2_pool;
    VkDescriptorSet fb_set2_set;
    VkBuffer fb_ddgi_ubo;
    VmaAllocation fb_ddgi_mem;
    bool pipe_init_failed;

    RtReflectStats stats;
};

static void rt_reflect_destroy_target(RtReflect *r, bool defer) {
    if (!r) return;
    if (r->raw_view != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_VIEW(r->raw_view);
        else vkDestroyImageView(g_vk.dev, r->raw_view, NULL);
        r->raw_view = VK_NULL_HANDLE;
    }
    if (r->raw_image != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_IMAGE(r->raw_image, r->raw_mem);
        else RT_DESTROY_IMAGE(r->raw_image, r->raw_mem);
        r->raw_image = VK_NULL_HANDLE;
        r->raw_mem = NULL;
    }
    r->raw_layout_ready = false;
    r->trace_width = 0u;
    r->trace_height = 0u;
    r->stats.trace_width = 0u;
    r->stats.trace_height = 0u;
}

static void rt_reflect_destroy_pipeline(RtReflect *r) {
    if (!r) return;
    if (r->water_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, r->water_pipe, NULL);
        r->water_pipe = VK_NULL_HANDLE;
    }
    if (r->water_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, r->water_module, NULL);
        r->water_module = VK_NULL_HANDLE;
    }
    if (r->pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, r->pipe, NULL);
        r->pipe = VK_NULL_HANDLE;
    }
    if (r->layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, r->layout, NULL);
        r->layout = VK_NULL_HANDLE;
    }
    if (r->module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, r->module, NULL);
        r->module = VK_NULL_HANDLE;
    }
    if (r->fb_set2_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, r->fb_set2_pool, NULL);
        r->fb_set2_pool = VK_NULL_HANDLE;
    }
    r->fb_set2_set = VK_NULL_HANDLE;
    if (r->fb_set2_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, r->fb_set2_dsl, NULL);
        r->fb_set2_dsl = VK_NULL_HANDLE;
    }
    if (r->fb_ddgi_ubo != VK_NULL_HANDLE) {
        RT_DESTROY_BUFFER(r->fb_ddgi_ubo, r->fb_ddgi_mem);
        r->fb_ddgi_ubo = VK_NULL_HANDLE;
        r->fb_ddgi_mem = NULL;
    }
    if (r->history_pool) vkDestroyDescriptorPool(g_vk.dev, r->history_pool, NULL);
    if (r->history_dsl) vkDestroyDescriptorSetLayout(g_vk.dev, r->history_dsl, NULL);
    if (r->history) RT_DESTROY_BUFFER(r->history, r->history_mem);
    r->history_pool = VK_NULL_HANDLE;
    r->history_dsl = VK_NULL_HANDLE;
    r->history = VK_NULL_HANDLE;
    r->history_set = VK_NULL_HANDLE;
    r->valid_slots = 0;
    r->ddgi_dsl_bound = VK_NULL_HANDLE;
    r->pipe_init_failed = false;
}

static bool rt_reflect_ensure_fb_set2(RtReflect *r, RtScene *scene) {
    if (r->fb_set2_set != VK_NULL_HANDLE) return true;
    VkDescriptorSetLayoutBinding b2[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo d2_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3u, .pBindings = b2,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &d2_ci, NULL, &r->fb_set2_dsl) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[2] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u },
    };
    VkDescriptorPoolCreateInfo dp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1u, .poolSizeCount = 2u, .pPoolSizes = ps,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp_ci, NULL, &r->fb_set2_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = r->fb_set2_pool, .descriptorSetCount = 1u, .pSetLayouts = &r->fb_set2_dsl,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai, &r->fb_set2_set) != VK_SUCCESS) return false;
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 128u, .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ai = {
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
    };
    VmaAllocationInfo info = { 0 };
    if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, "rt_reflect_fb_ddgi", &r->fb_ddgi_ubo, &r->fb_ddgi_mem, &info) != VK_SUCCESS ||
        r->fb_ddgi_ubo == VK_NULL_HANDLE) {
        return false;
    }
    if (!info.pMappedData) return false;
    memset(info.pMappedData, 0, 128u);
    rt_flush_upload(r->fb_ddgi_mem, 128u);
    VkImageView dummy2d = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorBufferInfo ubo_bi = { r->fb_ddgi_ubo, 0u, 128u };
    VkDescriptorImageInfo img_ii = { rt_scene_linear_sampler(scene), dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet ws[3] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->fb_set2_set, .dstBinding = 0u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->fb_set2_set, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &img_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->fb_set2_set, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &img_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 3u, ws, 0u, NULL);
    return true;
}

static bool rt_reflect_history_init(RtReflect *r) {
    if (r->history_set) return true;
    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo dl = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding
    };
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size
    };
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = HISTORY_BYTES, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
    };
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, "rt_surface_history", &r->history, &r->history_mem, NULL) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(g_vk.dev, &dl, NULL, &r->history_dsl) != VK_SUCCESS ||
        vkCreateDescriptorPool(g_vk.dev, &pool, NULL, &r->history_pool) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = r->history_pool,
        .descriptorSetCount = 1, .pSetLayouts = &r->history_dsl
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &alloc, &r->history_set) != VK_SUCCESS) return false;
    VkDescriptorBufferInfo buf = {r->history, 0, HISTORY_BYTES};
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = r->history_set,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .pBufferInfo = &buf
    };
    vkUpdateDescriptorSets(g_vk.dev, 1, &write, 0, NULL);
    return true;
}

static bool rt_reflect_ensure_pipeline(RtReflect *r, RtScene *scene, VkDescriptorSetLayout ddgi_dsl) {
    if (r->pipe != VK_NULL_HANDLE && r->ddgi_dsl_bound == ddgi_dsl) return true;
    if (r->pipe_init_failed || !r->initialized || !scene) return false;
    if (!rt_scene_prepare_descriptors(scene)) return false;
    if (ddgi_dsl == VK_NULL_HANDLE) {
        if (!rt_reflect_ensure_fb_set2(r, scene)) {
            r->pipe_init_failed = true;
            return false;
        }
        ddgi_dsl = r->fb_set2_dsl;
    }
    if (r->water_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, r->water_pipe, NULL);
        r->water_pipe = VK_NULL_HANDLE;
    }
    if (r->water_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, r->water_module, NULL);
        r->water_module = VK_NULL_HANDLE;
    }
    if (r->pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, r->pipe, NULL);
        r->pipe = VK_NULL_HANDLE;
    }
    if (r->layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, r->layout, NULL);
        r->layout = VK_NULL_HANDLE;
    }
    if (r->module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, r->module, NULL);
        r->module = VK_NULL_HANDLE;
    }

    char src[RT_HIT_SHADER_CAPACITY];
    if (!rt_shader_source(RT_SHD_RT_REFLECTIONS, src, sizeof(src))) {
        r->pipe_init_failed = true;
        return false;
    }
    r->module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_RT_REFLECTIONS));
    if (r->module == VK_NULL_HANDLE) {
        r->pipe_init_failed = true;
        return false;
    }

    if (!rt_reflect_history_init(r)) {
        rt_reflect_destroy_pipeline(r);
        r->pipe_init_failed = true;
        return false;
    }
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkDescriptorSetLayout dsls[4] = {
        rt_scene_set0_layout(scene),
        rt_scene_set1_layout(scene),
        ddgi_dsl, r->history_dsl,
    };
    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 4u, .pushConstantRangeCount = 1, .pPushConstantRanges = &range,
        .pSetLayouts = dsls,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &r->layout) != VK_SUCCESS) {
        rt_reflect_destroy_pipeline(r);
        r->pipe_init_failed = true;
        return false;
    }

    VkComputePipelineCreateInfo cp_ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = r->module,
            .pName = "main",
        },
        .layout = r->layout,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &r->pipe) != VK_SUCCESS) {
        rt_reflect_destroy_pipeline(r);
        r->pipe_init_failed = true;
        return false;
    }
    if (rt_shader_source(RT_SHD_WATER_REFRACT, src, sizeof(src))) {
        r->water_module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_WATER_REFRACT));
        if (r->water_module != VK_NULL_HANDLE) {
            VkComputePipelineCreateInfo wcp_ci = cp_ci;
            wcp_ci.stage.module = r->water_module;
            if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &wcp_ci, NULL, &r->water_pipe) != VK_SUCCESS) {
                r->water_pipe = VK_NULL_HANDLE;
            }
        }
    }
    r->ddgi_dsl_bound = ddgi_dsl;
    return true;
}

RtReflect *rt_reflect_create(void) {
    return (RtReflect *)calloc(1u, sizeof(RtReflect));
}

void rt_reflect_free(RtReflect *r) {
    if (!r) return;
    rt_reflect_destroy(r);
    free(r);
}

bool rt_reflect_init(RtReflect *r, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg) {
    if (!r || !caps || !caps->supported) return false;
    rt_reflect_destroy(r);
    r->caps = *caps;
    if (dispatch) r->dispatch = *dispatch;
    r->half_res = cfg ? cfg->half_res : true;
    r->stats.half_res = r->half_res;
    r->initialized = true;
    return true;
}

bool rt_reflect_resize(RtReflect *r, uint32_t full_width, uint32_t full_height, bool half_res) {
    if (!r || !r->initialized) return false;
    if (full_width == 0u || full_height == 0u) return false;

    uint32_t tw = 0u, th = 0u;
    rt_reflect_calc_dims(full_width, full_height, half_res, &tw, &th);
    if (tw == 0u || th == 0u) return false;

    if (r->raw_image != VK_NULL_HANDLE && r->raw_view != VK_NULL_HANDLE &&
        r->trace_width == tw && r->trace_height == th && r->half_res == half_res) {
        r->full_width = full_width;
        r->full_height = full_height;
        r->stats.full_width = full_width;
        r->stats.full_height = full_height;
        return true;
    }

    r->valid_slots = 0;
    rt_reflect_destroy_target(r, true);

    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .extent = { tw, th, 1u },
        .mipLevels = 1u,
        .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VmaAllocationCreateInfo ai = {
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
    };
    if (vkm_image(&ci, &ai, VKM_OPTIONAL, "rt_reflect_raw", &r->raw_image, &r->raw_mem, NULL) != VK_SUCCESS ||
        r->raw_image == VK_NULL_HANDLE) {
        RT_LOG("rt_reflect: optional target allocation failed (%ux%u)\n", tw, th);
        r->raw_image = VK_NULL_HANDLE;
        r->raw_mem = NULL;
        return false;
    }

    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = r->raw_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0u,
            .levelCount = 1u,
            .baseArrayLayer = 0u,
            .layerCount = 1u,
        },
    };
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &r->raw_view) != VK_SUCCESS) {
        RT_DESTROY_IMAGE(r->raw_image, r->raw_mem);
        r->raw_image = VK_NULL_HANDLE;
        r->raw_mem = NULL;
        return false;
    }

    r->full_width = full_width;
    r->full_height = full_height;
    r->trace_width = tw;
    r->trace_height = th;
    r->half_res = half_res;
    r->raw_layout_ready = false;

    r->stats.full_width = full_width;
    r->stats.full_height = full_height;
    r->stats.trace_width = tw;
    r->stats.trace_height = th;
    r->stats.half_res = half_res;
    r->stats.resizes++;
    return true;
}

void rt_reflect_destroy(RtReflect *r) {
    if (!r) return;
    rt_reflect_destroy_pipeline(r);
    rt_reflect_destroy_target(r, false);
    memset(r, 0, sizeof(*r));
}

bool rt_reflect_record(RtReflect *r, VkCommandBuffer cb, RtScene *scene,
                       VkAccelerationStructureKHR tlas, const RtReflectViews *views,
                       const RtConfig *cfg) {
    if (!r || !r->initialized || !scene || cb == VK_NULL_HANDLE || tlas == VK_NULL_HANDLE || !views) {
        return false;
    }
    if (cfg && !cfg->rt_reflections &&
        cfg->debug_view != DEBUG_RT_REFLECTIONS_RAW &&
        cfg->debug_view != DEBUG_RT_REFLECTIONS_DENOISED) {
        return false;
    }
    if (views->depth_view == VK_NULL_HANDLE || views->normal_view == VK_NULL_HANDLE ||
        views->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    const RtSceneUBO *ubo = rt_scene_ubo(scene);
    if (!ubo || ubo->dims[0] == 0u || ubo->dims[1] == 0u) return false;

    bool want_half = cfg ? cfg->half_res : r->half_res;
    if (!rt_reflect_resize(r, ubo->dims[0], ubo->dims[1], want_half)) return false;
    if (!rt_reflect_ensure_pipeline(r, scene, views->ddgi_dsl)) return false;

    VkDescriptorSet set0 = rt_scene_alloc_set0(scene);
    VkDescriptorSet set1 = rt_scene_bindless_set(scene);
    VkDescriptorSet set2 = views->ddgi_set != VK_NULL_HANDLE ? views->ddgi_set : r->fb_set2_set;
    if (set0 == VK_NULL_HANDLE || set1 == VK_NULL_HANDLE || set2 == VK_NULL_HANDLE) return false;

    VkImageView env_view = views->env_cube_view != VK_NULL_HANDLE
        ? views->env_cube_view : vk_dummy_view(TEXTYPE_CUBE);

    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = {
        .buffer = rt_scene_ubo_buffer(scene), .offset = 0u, .range = rt_scene_ubo_size(scene)
    };
    VkDescriptorBufferInfo meta_bi = {
        .buffer = rt_scene_meta_buffer(scene), .offset = 0u, .range = rt_scene_meta_size(scene)
    };
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkSampler lin_s = rt_scene_linear_sampler(scene);
    VkDescriptorImageInfo depth_ii = {
        .sampler = near_s, .imageView = views->depth_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo norm_ii = {
        .sampler = near_s, .imageView = views->normal_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo etc_ii = {
        .sampler = near_s, .imageView = views->material_etc_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo env_ii = {
        .sampler = lin_s, .imageView = env_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkDescriptorImageInfo out_ii = {
        .imageView = r->raw_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkImageView lit_v = views->lit_view != VK_NULL_HANDLE ? views->lit_view : rt_scene_lit_view(scene);
    if (lit_v == VK_NULL_HANDLE) lit_v = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo lit_ii = {
        .sampler = lin_s, .imageView = lit_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
    };
    VkImageView shadow_v = rt_scene_shadow_view(scene);
    if (shadow_v == VK_NULL_HANDLE) shadow_v = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo shadow_ii = {
        .sampler = lin_s, .imageView = shadow_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL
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

    const float lbl_color[4] = { 0.30f, 0.85f, 0.95f, 1.0f };
    RT_GP_MARK(cb, "rt: reflections (%ux%u)", r->trace_width, r->trace_height);
    vkq_drain();
    rt_cmd_label_begin(&r->dispatch, cb, "RT: Reflections", lbl_color);

    if (!r->raw_layout_ready) {
        VkImageMemoryBarrier2 ib = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            .srcAccessMask = 0,
            .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = r->raw_image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
        };
        VkDependencyInfo dep = {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1u,
            .pImageMemoryBarriers = &ib,
        };
        RT_BARRIER2(cb, &dep);
        r->raw_layout_ready = true;
    }

    // Read only completed snapshots. The write slot is excluded even when the ring wraps.
    uint32_t frame = ubo->flags[0];
    float motion2 = 0;
    for (unsigned k = 0; k < 3; ++k) {
        float delta = ubo->cam_pos_time[k] - r->last_camera[k];
        motion2 += delta * delta;
        r->last_camera[k] = ubo->cam_pos_time[k];
    }
    if (views->reset_history || frame != r->last_frame + 1 || motion2 > 1024.0f)
        r->valid_slots = 0;
    r->last_frame = frame;
    bool capture = (ubo->flags[1] & RT_SCENE_FLAG_HAS_LIT) &&
                   (!r->valid_slots || frame - r->last_capture >= HISTORY_INTERVAL);
    uint32_t count = r->valid_slots;
    if (capture && count == HISTORY_SLOTS) --count;
    uint32_t pc[4] = {r->next_slot, count, capture, frame - r->last_capture};
    if (capture) {
        r->last_capture = frame;
        r->next_slot = (r->next_slot + 1u) % HISTORY_SLOTS;
        r->valid_slots = count + 1u;
    }
    VkMemoryBarrier2 memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT
    };
    VkDependencyInfo sync = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory};
    RT_BARRIER2(cb, &sync);
    vkCmdPushConstants(cb, r->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
    VkDescriptorSet sets[4] = { set0, set1, set2, r->history_set };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, r->pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, r->layout, 0u, 4u, sets, 0u, NULL);
    vkCmdDispatch(cb, (r->trace_width + 7u) / 8u, (r->trace_height + 7u) / 8u, 1u);

    VkImageMemoryBarrier2 post_ib = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = r->raw_image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkDependencyInfo post_dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1u,
        .pImageMemoryBarriers = &post_ib,
    };
    RT_BARRIER2(cb, &post_dep);

    rt_cmd_label_end(&r->dispatch, cb);
    r->stats.dispatches++;
    return true;
}

bool rt_reflect_record_water(RtReflect *r, VkCommandBuffer cb, RtScene *scene,
                             VkAccelerationStructureKHR tlas, const RtReflectViews *views,
                             VkImageView comp_out_view, const RtConfig *cfg) {
    if (!r || !r->initialized || !scene || cb == VK_NULL_HANDLE || tlas == VK_NULL_HANDLE ||
        !views || comp_out_view == VK_NULL_HANDLE) {
        return false;
    }
    if (cfg && !cfg->rt_reflections) return false;
    if (views->depth_view == VK_NULL_HANDLE || views->normal_view == VK_NULL_HANDLE ||
        views->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    const RtSceneUBO *ubo = rt_scene_ubo(scene);
    if (!ubo || ubo->dims[0] == 0u || ubo->dims[1] == 0u) return false;
    if (!rt_reflect_ensure_pipeline(r, scene, views->ddgi_dsl)) return false;
    if (r->water_pipe == VK_NULL_HANDLE) return false;

    VkDescriptorSet set0 = rt_scene_alloc_set0(scene);
    VkDescriptorSet set1 = rt_scene_bindless_set(scene);
    VkDescriptorSet set2 = views->ddgi_set != VK_NULL_HANDLE ? views->ddgi_set : r->fb_set2_set;
    if (set0 == VK_NULL_HANDLE || set1 == VK_NULL_HANDLE || set2 == VK_NULL_HANDLE) return false;

    VkImageView env_view = views->env_cube_view != VK_NULL_HANDLE
        ? views->env_cube_view : vk_dummy_view(TEXTYPE_CUBE);
    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = {
        .buffer = rt_scene_ubo_buffer(scene), .offset = 0u, .range = rt_scene_ubo_size(scene)
    };
    VkDescriptorBufferInfo meta_bi = {
        .buffer = rt_scene_meta_buffer(scene), .offset = 0u, .range = rt_scene_meta_size(scene)
    };
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkSampler lin_s = rt_scene_linear_sampler(scene);
    VkDescriptorImageInfo depth_ii = { .sampler = near_s, .imageView = views->depth_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo norm_ii = { .sampler = near_s, .imageView = views->normal_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo etc_ii = { .sampler = near_s, .imageView = views->material_etc_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo env_ii = { .sampler = lin_s, .imageView = env_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_ii = { .imageView = comp_out_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkImageView lit_v = views->lit_view != VK_NULL_HANDLE ? views->lit_view : rt_scene_lit_view(scene);
    if (lit_v == VK_NULL_HANDLE) lit_v = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo lit_ii = { .sampler = lin_s, .imageView = lit_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkImageView shadow_v = rt_scene_shadow_view(scene);
    if (shadow_v == VK_NULL_HANDLE) shadow_v = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo shadow_ii = { .sampler = lin_s, .imageView = shadow_v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet writes[10] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &as_w,
          .dstSet = set0, .dstBinding = 0u, .descriptorCount = 1u,
          .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &meta_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 3u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &depth_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 4u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &norm_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 5u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &etc_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 6u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &env_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 7u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 8u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &lit_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 9u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &shadow_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 10u, writes, 0u, NULL);

    const float lbl_color[4] = { 0.15f, 0.70f, 0.95f, 1.0f };
    RT_GP_MARK(cb, "rt: water refract (%ux%u)", ubo->dims[0], ubo->dims[1]);
    vkq_drain();
    rt_cmd_label_begin(&r->dispatch, cb, "RT: Water Refract", lbl_color);

    VkMemoryBarrier2 pre_mb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
    };
    VkDependencyInfo pre_dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1u,
        .pMemoryBarriers = &pre_mb,
    };
    RT_BARRIER2(cb, &pre_dep);

    uint32_t frame = ubo->flags[0];
    uint32_t pc[4] = { r->next_slot, r->valid_slots, 0u, frame - r->last_capture };
    vkCmdPushConstants(cb, r->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
    VkDescriptorSet sets[4] = { set0, set1, set2, r->history_set };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, r->water_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, r->layout, 0u, 4u, sets, 0u, NULL);
    vkCmdDispatch(cb, (ubo->dims[0] + 7u) / 8u, (ubo->dims[1] + 7u) / 8u, 1u);

    rt_cmd_label_end(&r->dispatch, cb);
    return true;
}

VkImage rt_reflect_raw_image(const RtReflect *r) { return r ? r->raw_image : VK_NULL_HANDLE; }
VkImageView rt_reflect_raw_view(const RtReflect *r) { return r ? r->raw_view : VK_NULL_HANDLE; }
VkFormat rt_reflect_raw_format(const RtReflect *r) {
    (void)r;
    return VK_FORMAT_R16G16B16A16_SFLOAT;
}
const RtReflectStats *rt_reflect_stats(const RtReflect *r) { return r ? &r->stats : NULL; }
