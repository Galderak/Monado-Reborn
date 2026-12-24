// Phase 4: Internal MV / G-Buffer history generator and separate SVGF denoisers
// for diffuse RTGI and glossy RT reflections.
#include "rt_denoise.h"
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
enum { TEXTYPE_2D = 1 };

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

typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    bool ready;
} DnImage;

struct RtDenoise {
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    bool half_res;

    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;

    uint32_t ping_idx;
    bool has_prev;
    bool history_reset_pending;
    uint32_t prev_frame;
    uint32_t prev_channels;
    float prev_view[12];
    float prev_view_proj[16];

    // Output tracking (which image holds final denoised GI / reflection after À-Trous)
    VkImage out_gi_image;
    VkImageView out_gi_view;
    VkImage out_refl_image;
    VkImageView out_refl_view;
    uint32_t last_cur_idx;

    // GPU images
    DnImage mv_full;
    DnImage mv_half;
    DnImage hist_depth[2];
    DnImage hist_normal[2];
    DnImage hist_matid[2];
    DnImage gi_hist[2];
    DnImage gi_moments[2];
    DnImage gi_atrous[2];
    DnImage gi_var_ping[2];
    DnImage refl_hist[2];
    DnImage refl_moments[2];
    DnImage refl_atrous[2];
    DnImage refl_var_ping[2];

    // Ring-buffered UBO & descriptor pools (one slot per frame-in-flight so vkResetDescriptorPool never races GPU)
    VkBuffer ubo_buf[RT_FRAMES_IN_FLIGHT];
    VmaAllocation ubo_mem[RT_FRAMES_IN_FLIGHT];
    void *ubo_mapped[RT_FRAMES_IN_FLIGHT];
    VkSampler nearest_sampler;
    VkDescriptorPool desc_pools[RT_FRAMES_IN_FLIGHT];
    uint32_t ring_idx;

    // Layouts & pipelines
    VkDescriptorSetLayout dsl_mv;
    VkDescriptorSetLayout dsl_temp;
    VkDescriptorSetLayout dsl_atrous;
    VkPipelineLayout pl_mv;
    VkPipelineLayout pl_temp;
    VkPipelineLayout pl_atrous;
    VkShaderModule mod_mv;
    VkShaderModule mod_temp_gi;
    VkShaderModule mod_temp_refl;
    VkShaderModule mod_atrous_gi;
    VkShaderModule mod_atrous_refl;
    VkPipeline pipe_mv;
    VkPipeline pipe_temp_gi;
    VkPipeline pipe_temp_refl;
    VkPipeline pipe_atrous_gi;
    VkPipeline pipe_atrous_refl;
    bool pipe_init_failed;

    RtDenoiseStats stats;
};

static void dn_destroy_img(DnImage *im, bool defer) {
    if (!im) return;
    if (im->view != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_VIEW(im->view);
        else vkDestroyImageView(g_vk.dev, im->view, NULL);
        im->view = VK_NULL_HANDLE;
    }
    if (im->img != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_IMAGE(im->img, im->mem);
        else RT_DESTROY_IMAGE(im->img, im->mem);
        im->img = VK_NULL_HANDLE;
        im->mem = NULL;
    }
    im->ready = false;
}

static bool dn_create_img(DnImage *im, VkFormat fmt, uint32_t w, uint32_t h, const char *what) {
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = { w, h, 1u },
        .mipLevels = 1u,
        .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VmaAllocationCreateInfo ai = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    if (vkm_image(&ci, &ai, VKM_OPTIONAL, what, &im->img, &im->mem, NULL) != VK_SUCCESS ||
        im->img == VK_NULL_HANDLE) {
        im->img = VK_NULL_HANDLE;
        im->mem = NULL;
        return false;
    }
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = im->img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &im->view) != VK_SUCCESS) {
        RT_DESTROY_IMAGE(im->img, im->mem);
        im->img = VK_NULL_HANDLE;
        im->mem = NULL;
        return false;
    }
    im->ready = false;
    return true;
}

static void dn_barrier_img(VkCommandBuffer cb, DnImage *im, VkAccessFlags2 src_a, VkAccessFlags2 dst_a) {
    if (!im || im->img == VK_NULL_HANDLE) return;
    VkImageMemoryBarrier2 ib = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = im->ready ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .srcAccessMask = im->ready ? src_a : 0,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = dst_a,
        .oldLayout = im->ready ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = im->img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1u,
        .pImageMemoryBarriers = &ib,
    };
    RT_BARRIER2(cb, &dep);
    im->ready = true;
}

static void dn_destroy_targets(RtDenoise *dn, bool defer) {
    dn_destroy_img(&dn->mv_full, defer);
    dn_destroy_img(&dn->mv_half, defer);
    for (int i = 0; i < 2; i++) {
        dn_destroy_img(&dn->hist_depth[i], defer);
        dn_destroy_img(&dn->hist_normal[i], defer);
        dn_destroy_img(&dn->hist_matid[i], defer);
        dn_destroy_img(&dn->gi_hist[i], defer);
        dn_destroy_img(&dn->gi_moments[i], defer);
        dn_destroy_img(&dn->gi_atrous[i], defer);
        dn_destroy_img(&dn->gi_var_ping[i], defer);
        dn_destroy_img(&dn->refl_hist[i], defer);
        dn_destroy_img(&dn->refl_moments[i], defer);
        dn_destroy_img(&dn->refl_atrous[i], defer);
        dn_destroy_img(&dn->refl_var_ping[i], defer);
    }
    dn->out_gi_image = VK_NULL_HANDLE;
    dn->out_gi_view = VK_NULL_HANDLE;
    dn->out_refl_image = VK_NULL_HANDLE;
    dn->out_refl_view = VK_NULL_HANDLE;
    dn->full_width = 0u;
    dn->full_height = 0u;
    dn->trace_width = 0u;
    dn->trace_height = 0u;
    dn->stats.full_width = 0u;
    dn->stats.full_height = 0u;
    dn->stats.trace_width = 0u;
    dn->stats.trace_height = 0u;
}

static void dn_destroy_pipelines(RtDenoise *dn) {
    if (dn->pipe_mv) { vkDestroyPipeline(g_vk.dev, dn->pipe_mv, NULL); dn->pipe_mv = VK_NULL_HANDLE; }
    if (dn->pipe_temp_gi) { vkDestroyPipeline(g_vk.dev, dn->pipe_temp_gi, NULL); dn->pipe_temp_gi = VK_NULL_HANDLE; }
    if (dn->pipe_temp_refl) { vkDestroyPipeline(g_vk.dev, dn->pipe_temp_refl, NULL); dn->pipe_temp_refl = VK_NULL_HANDLE; }
    if (dn->pipe_atrous_gi) { vkDestroyPipeline(g_vk.dev, dn->pipe_atrous_gi, NULL); dn->pipe_atrous_gi = VK_NULL_HANDLE; }
    if (dn->pipe_atrous_refl) { vkDestroyPipeline(g_vk.dev, dn->pipe_atrous_refl, NULL); dn->pipe_atrous_refl = VK_NULL_HANDLE; }
    if (dn->mod_mv) { vkDestroyShaderModule(g_vk.dev, dn->mod_mv, NULL); dn->mod_mv = VK_NULL_HANDLE; }
    if (dn->mod_temp_gi) { vkDestroyShaderModule(g_vk.dev, dn->mod_temp_gi, NULL); dn->mod_temp_gi = VK_NULL_HANDLE; }
    if (dn->mod_temp_refl) { vkDestroyShaderModule(g_vk.dev, dn->mod_temp_refl, NULL); dn->mod_temp_refl = VK_NULL_HANDLE; }
    if (dn->mod_atrous_gi) { vkDestroyShaderModule(g_vk.dev, dn->mod_atrous_gi, NULL); dn->mod_atrous_gi = VK_NULL_HANDLE; }
    if (dn->mod_atrous_refl) { vkDestroyShaderModule(g_vk.dev, dn->mod_atrous_refl, NULL); dn->mod_atrous_refl = VK_NULL_HANDLE; }
    if (dn->pl_mv) { vkDestroyPipelineLayout(g_vk.dev, dn->pl_mv, NULL); dn->pl_mv = VK_NULL_HANDLE; }
    if (dn->pl_temp) { vkDestroyPipelineLayout(g_vk.dev, dn->pl_temp, NULL); dn->pl_temp = VK_NULL_HANDLE; }
    if (dn->pl_atrous) { vkDestroyPipelineLayout(g_vk.dev, dn->pl_atrous, NULL); dn->pl_atrous = VK_NULL_HANDLE; }
    if (dn->dsl_mv) { vkDestroyDescriptorSetLayout(g_vk.dev, dn->dsl_mv, NULL); dn->dsl_mv = VK_NULL_HANDLE; }
    if (dn->dsl_temp) { vkDestroyDescriptorSetLayout(g_vk.dev, dn->dsl_temp, NULL); dn->dsl_temp = VK_NULL_HANDLE; }
    if (dn->dsl_atrous) { vkDestroyDescriptorSetLayout(g_vk.dev, dn->dsl_atrous, NULL); dn->dsl_atrous = VK_NULL_HANDLE; }
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (dn->desc_pools[i]) { vkDestroyDescriptorPool(g_vk.dev, dn->desc_pools[i], NULL); dn->desc_pools[i] = VK_NULL_HANDLE; }
        if (dn->ubo_buf[i]) {
            RT_DESTROY_BUFFER(dn->ubo_buf[i], dn->ubo_mem[i]);
            dn->ubo_buf[i] = VK_NULL_HANDLE;
            dn->ubo_mem[i] = NULL;
            dn->ubo_mapped[i] = NULL;
        }
    }
    if (dn->nearest_sampler) { vkDestroySampler(g_vk.dev, dn->nearest_sampler, NULL); dn->nearest_sampler = VK_NULL_HANDLE; }
    dn->pipe_init_failed = false;
}

static bool dn_compile_pipe(RtShaderId id, VkPipelineLayout layout, VkShaderModule *out_mod, VkPipeline *out_pipe) {
    char src[65536];
    if (!rt_shader_source(id, src, sizeof(src))) return false;
    VkShaderModule mod = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(id));
    if (mod == VK_NULL_HANDLE) return false;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = mod,
            .pName = "main",
        },
        .layout = layout,
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &ci, NULL, &pipe) != VK_SUCCESS) {
        vkDestroyShaderModule(g_vk.dev, mod, NULL);
        return false;
    }
    *out_mod = mod;
    *out_pipe = pipe;
    return true;
}

static bool dn_ensure_pipelines(RtDenoise *dn) {
    if (dn->pipe_mv != VK_NULL_HANDLE) return true;
    if (dn->pipe_init_failed || !dn->initialized) return false;

    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(RtDenoiseUBO),
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ai = {
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        VmaAllocationInfo ainfo = { 0 };
        if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, "rt_denoise_ubo", &dn->ubo_buf[i], &dn->ubo_mem[i], &ainfo) != VK_SUCCESS ||
            dn->ubo_buf[i] == VK_NULL_HANDLE || !ainfo.pMappedData) {
            dn_destroy_pipelines(dn);
            dn->pipe_init_failed = true;
            return false;
        }
        dn->ubo_mapped[i] = ainfo.pMappedData;
    }

    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(g_vk.dev, &si, NULL, &dn->nearest_sampler) != VK_SUCCESS) {
        dn_destroy_pipelines(dn);
        dn->pipe_init_failed = true;
        return false;
    }

    VkDescriptorPoolSize pool_sizes[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 128u },
    };
    VkDescriptorPoolCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 32u,
        .poolSizeCount = 3u,
        .pPoolSizes = pool_sizes,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &dn->desc_pools[i]) != VK_SUCCESS) {
            dn_destroy_pipelines(dn);
            dn->pipe_init_failed = true;
            return false;
        }
    }

    // MV Gen DSL (10 bindings)
    VkDescriptorSetLayoutBinding mv_b[10] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 7u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 8u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 9u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 10u,
        .pBindings = mv_b,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &dn->dsl_mv) != VK_SUCCESS) goto fail;

    // Temporal DSL (14 bindings)
    VkDescriptorSetLayoutBinding tb[14] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 7u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 8u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 9u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 10u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 11u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 12u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 13u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    dsl_ci.bindingCount = 14u;
    dsl_ci.pBindings = tb;
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &dn->dsl_temp) != VK_SUCCESS) goto fail;

    // A-Trous DSL (9 bindings)
    VkDescriptorSetLayoutBinding ab[9] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 7u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 8u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    dsl_ci.bindingCount = 9u;
    dsl_ci.pBindings = ab;
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &dn->dsl_atrous) != VK_SUCCESS) goto fail;

    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u,
        .pSetLayouts = &dn->dsl_mv,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &dn->pl_mv) != VK_SUCCESS) goto fail;
    pl_ci.pSetLayouts = &dn->dsl_temp;
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &dn->pl_temp) != VK_SUCCESS) goto fail;

    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0u, 16u };
    pl_ci.pSetLayouts = &dn->dsl_atrous;
    pl_ci.pushConstantRangeCount = 1u;
    pl_ci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &dn->pl_atrous) != VK_SUCCESS) goto fail;

    if (!dn_compile_pipe(RT_SHD_MV_GEN, dn->pl_mv, &dn->mod_mv, &dn->pipe_mv)) goto fail;
    if (!dn_compile_pipe(RT_SHD_SVGF_TEMPORAL_GI, dn->pl_temp, &dn->mod_temp_gi, &dn->pipe_temp_gi)) goto fail;
    if (!dn_compile_pipe(RT_SHD_SVGF_TEMPORAL_REFL, dn->pl_temp, &dn->mod_temp_refl, &dn->pipe_temp_refl)) goto fail;
    if (!dn_compile_pipe(RT_SHD_SVGF_ATROUS_GI, dn->pl_atrous, &dn->mod_atrous_gi, &dn->pipe_atrous_gi)) goto fail;
    if (!dn_compile_pipe(RT_SHD_SVGF_ATROUS_REFL, dn->pl_atrous, &dn->mod_atrous_refl, &dn->pipe_atrous_refl)) goto fail;
    return true;

fail:
    dn_destroy_pipelines(dn);
    dn->pipe_init_failed = true;
    return false;
}

static VkDescriptorSet dn_alloc_set(RtDenoise *dn, VkDescriptorSetLayout dsl) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = dn->desc_pools[dn->ring_idx % RT_FRAMES_IN_FLIGHT],
        .descriptorSetCount = 1u,
        .pSetLayouts = &dsl,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, &set) != VK_SUCCESS) return VK_NULL_HANDLE;
    return set;
}

static bool dn_run_channel(RtDenoise *dn, VkCommandBuffer cb, bool is_refl,
                           VkImageView raw_view, VkImageView etc_view,
                           DnImage hist[2], DnImage moments[2], DnImage atrous[2], DnImage var_ping[2],
                           uint32_t cur, uint32_t prev, uint32_t n_atrous,
                           VkImage *out_img, VkImageView *out_view) {
    VkPipeline temp_pipe = is_refl ? dn->pipe_temp_refl : dn->pipe_temp_gi;
    VkPipeline atrous_pipe = is_refl ? dn->pipe_atrous_refl : dn->pipe_atrous_gi;
    uint32_t gx = (dn->trace_width + 7u) / 8u;
    uint32_t gy = (dn->trace_height + 7u) / 8u;
    VkDescriptorBufferInfo ubo_bi = { dn->ubo_buf[dn->ring_idx % RT_FRAMES_IN_FLIGHT], 0u, sizeof(RtDenoiseUBO) };
    VkSampler s = dn->nearest_sampler;

    // Temporal pass
    dn_barrier_img(cb, &hist[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    dn_barrier_img(cb, &moments[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);

    VkDescriptorSet tset = dn_alloc_set(dn, dn->dsl_temp);
    if (tset == VK_NULL_HANDLE) return false;
    VkDescriptorImageInfo ti[13] = {
        { s, raw_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->mv_half.view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_depth[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_normal[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_matid[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_depth[prev].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_normal[prev].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, dn->hist_matid[prev].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, hist[prev].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, moments[prev].view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, hist[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, moments[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { s, etc_view, VK_IMAGE_LAYOUT_GENERAL },
    };
    VkWriteDescriptorSet tw[14];
    tw[0] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = tset, .dstBinding = 0u,
        .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
    };
    for (uint32_t i = 0u; i < 13u; i++) {
        bool is_img = (i == 10u || i == 11u);
        tw[i + 1u] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = tset, .dstBinding = i + 1u,
            .descriptorCount = 1u,
            .descriptorType = is_img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &ti[i],
        };
    }
    vkUpdateDescriptorSets(g_vk.dev, 14u, tw, 0u, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, temp_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, dn->pl_temp, 0u, 1u, &tset, 0u, NULL);
    vkCmdDispatch(cb, gx, gy, 1u);

    dn_barrier_img(cb, &hist[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    dn_barrier_img(cb, &moments[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);

    DnImage *src_r = &hist[cur];
    DnImage *src_m = &moments[cur];
    if (n_atrous > RT_DENOISE_MAX_ATROUS_PASSES) n_atrous = RT_DENOISE_MAX_ATROUS_PASSES;

    for (uint32_t p = 0u; p < n_atrous; p++) {
        // Ping-pong radiance into atrous[0..1] and variance into dedicated var_ping[0..1],
        // leaving moments[cur] untouched for next frame's temporal reprojection.
        DnImage *dst_r = &atrous[p & 1u];
        DnImage *dst_m = &var_ping[p & 1u];
        dn_barrier_img(cb, dst_r, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
        dn_barrier_img(cb, dst_m, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);

        VkDescriptorSet aset = dn_alloc_set(dn, dn->dsl_atrous);
        if (aset == VK_NULL_HANDLE) return false;
        VkDescriptorImageInfo ai_info[8] = {
            { s, src_r->view, VK_IMAGE_LAYOUT_GENERAL },
            { s, src_m->view, VK_IMAGE_LAYOUT_GENERAL },
            { s, dn->hist_depth[cur].view, VK_IMAGE_LAYOUT_GENERAL },
            { s, dn->hist_normal[cur].view, VK_IMAGE_LAYOUT_GENERAL },
            { s, dn->hist_matid[cur].view, VK_IMAGE_LAYOUT_GENERAL },
            { s, etc_view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, dst_r->view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, dst_m->view, VK_IMAGE_LAYOUT_GENERAL },
        };
        VkWriteDescriptorSet aw[9];
        aw[0] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = aset, .dstBinding = 0u,
            .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
        };
        for (uint32_t i = 0u; i < 8u; i++) {
            bool is_img = (i >= 6u);
            aw[i + 1u] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = aset, .dstBinding = i + 1u,
                .descriptorCount = 1u,
                .descriptorType = is_img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &ai_info[i],
            };
        }
        vkUpdateDescriptorSets(g_vk.dev, 9u, aw, 0u, NULL);
        // Only intermediate passes feed variance into another filter. Temporal
        // history lives in moments[cur], independent of these scratch images.
        int32_t pc[4] = { 1 << (p < 5u ? p : 4u), (int32_t)p, p + 1u < n_atrous, 0 };
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, atrous_pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, dn->pl_atrous, 0u, 1u, &aset, 0u, NULL);
        vkCmdPushConstants(cb, dn->pl_atrous, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 16u, pc);
        vkCmdDispatch(cb, gx, gy, 1u);

        dn_barrier_img(cb, dst_r, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        dn_barrier_img(cb, dst_m, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        src_r = dst_r;
        src_m = dst_m;
        if (is_refl) dn->stats.atrous_refl_passes++;
        else dn->stats.atrous_gi_passes++;
    }
    *out_img = src_r->img;
    *out_view = src_r->view;
    return true;
}

RtDenoise *rt_denoise_create(void) {
    return (RtDenoise *)calloc(1u, sizeof(RtDenoise));
}

void rt_denoise_free(RtDenoise *dn) {
    if (!dn) return;
    rt_denoise_destroy(dn);
    free(dn);
}

bool rt_denoise_init(RtDenoise *dn, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg) {
    if (!dn || !caps || !caps->supported) return false;
    rt_denoise_destroy(dn);
    dn->caps = *caps;
    if (dispatch) dn->dispatch = *dispatch;
    dn->half_res = cfg ? cfg->half_res : true;
    dn->stats.half_res = dn->half_res;
    dn->history_reset_pending = true;
    dn->initialized = true;
    return true;
}

bool rt_denoise_resize(RtDenoise *dn, uint32_t full_width, uint32_t full_height, bool half_res) {
    if (!dn || !dn->initialized || full_width == 0u || full_height == 0u) return false;
    uint32_t tw = half_res ? ((full_width + 1u) / 2u) : full_width;
    uint32_t th = half_res ? ((full_height + 1u) / 2u) : full_height;
    if (dn->mv_full.img != VK_NULL_HANDLE &&
        dn->full_width == full_width && dn->full_height == full_height &&
        dn->trace_width == tw && dn->trace_height == th && dn->half_res == half_res) {
        return true;
    }

    dn_destroy_targets(dn, true);

    if (!dn_create_img(&dn->mv_full, VK_FORMAT_R16G16_SFLOAT, full_width, full_height, "rt_dn_mv_full")) goto oom;
    if (!dn_create_img(&dn->mv_half, VK_FORMAT_R16G16_SFLOAT, tw, th, "rt_dn_mv_half")) goto oom;
    for (int i = 0; i < 2; i++) {
        if (!dn_create_img(&dn->hist_depth[i], VK_FORMAT_R32_SFLOAT, tw, th, "rt_dn_hist_depth")) goto oom;
        if (!dn_create_img(&dn->hist_normal[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_hist_normal")) goto oom;
        if (!dn_create_img(&dn->hist_matid[i], VK_FORMAT_R32_UINT, tw, th, "rt_dn_hist_matid")) goto oom;
        if (!dn_create_img(&dn->gi_hist[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_gi_hist")) goto oom;
        if (!dn_create_img(&dn->gi_moments[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_gi_moments")) goto oom;
        if (!dn_create_img(&dn->gi_atrous[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_gi_atrous")) goto oom;
        if (!dn_create_img(&dn->gi_var_ping[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_gi_var")) goto oom;
        if (!dn_create_img(&dn->refl_hist[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_refl_hist")) goto oom;
        if (!dn_create_img(&dn->refl_moments[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_refl_moments")) goto oom;
        if (!dn_create_img(&dn->refl_atrous[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_refl_atrous")) goto oom;
        if (!dn_create_img(&dn->refl_var_ping[i], VK_FORMAT_R16G16B16A16_SFLOAT, tw, th, "rt_dn_refl_var")) goto oom;
    }

    dn->full_width = full_width;
    dn->full_height = full_height;
    dn->trace_width = tw;
    dn->trace_height = th;
    dn->half_res = half_res;
    dn->ping_idx = 0u;
    dn->last_cur_idx = 0u;
    dn->has_prev = false;
    dn->history_reset_pending = true;
    dn->stats.full_width = full_width;
    dn->stats.full_height = full_height;
    dn->stats.trace_width = tw;
    dn->stats.trace_height = th;
    dn->stats.half_res = half_res;
    dn->stats.resizes++;
    dn->stats.history_resets++;
    return true;

oom:
    RT_LOG("rt_denoise: optional image allocation failed (%ux%u)\n", full_width, full_height);
    dn_destroy_targets(dn, false);
    return false;
}

void rt_denoise_reset(RtDenoise *dn) {
    if (!dn) return;
    dn->has_prev = false;
    dn->history_reset_pending = true;
    dn->ping_idx = 0u;
    dn->stats.history_resets++;
}

void rt_denoise_destroy(RtDenoise *dn) {
    if (!dn) return;
    dn_destroy_pipelines(dn);
    dn_destroy_targets(dn, false);
    memset(dn, 0, sizeof(*dn));
}

bool rt_denoise_record(RtDenoise *dn, VkCommandBuffer cb, const RtDenoiseInput *in, const RtConfig *cfg) {
    if (!dn || !dn->initialized || cb == VK_NULL_HANDLE || !in) return false;
    if (in->depth_view == VK_NULL_HANDLE || in->normal_view == VK_NULL_HANDLE ||
        in->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    if (dn->mv_full.img == VK_NULL_HANDLE) return false;
    if (!dn_ensure_pipelines(dn)) return false;

    bool cut = rt_denoise_camera_cut(in->cur_view, dn->prev_view, dn->has_prev);
    uint32_t channels = (in->do_gi ? 1u : 0u) | (in->do_refl ? 2u : 0u);
    bool reset = dn->history_reset_pending || cut || channels != dn->prev_channels ||
                 in->frame_index != dn->prev_frame + 1u;
    dn->stats.reset_this_frame = reset;
    if (cut && dn->has_prev) dn->stats.camera_cuts++;
    if (reset) dn->stats.history_resets++;

    uint32_t cur = dn->ping_idx & 1u;
    uint32_t prev = cur ^ 1u;
    dn->last_cur_idx = cur;

    uint32_t flags = 0u;
    if (in->depth_minus_one) flags |= RT_DENOISE_FLAG_DM1;
    if (in->velocity_view != VK_NULL_HANDLE) flags |= RT_DENOISE_FLAG_HAS_VELOCITY;
    if (reset) flags |= RT_DENOISE_FLAG_HISTORY_RESET;
    if (dn->half_res) flags |= RT_DENOISE_FLAG_HALF_RES;

    RtDenoiseUBO ubo;
    memset(&ubo, 0, sizeof(ubo));
    memcpy(ubo.inv_view_proj, in->inv_view_proj, sizeof(ubo.inv_view_proj));
    memcpy(ubo.cur_view_proj, in->cur_view_proj, sizeof(ubo.cur_view_proj));
    if (dn->has_prev) memcpy(ubo.prev_view_proj, dn->prev_view_proj, sizeof(ubo.prev_view_proj));
    else memcpy(ubo.prev_view_proj, in->cur_view_proj, sizeof(ubo.prev_view_proj));
    // Convert row-major 3x4 view -> column-major 4x4 for view->world normal transform (identity fallback if zero).
    float vlen = fabsf(in->cur_view[0]) + fabsf(in->cur_view[5]) + fabsf(in->cur_view[10]);
    if (rt_transform3x4_finite(in->cur_view) && vlen > 1e-4f) {
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 4; c++) ubo.cur_view[c * 4 + r] = in->cur_view[r * 4 + c];
        }
        ubo.cur_view[15] = 1.0f;
    } else {
        ubo.cur_view[0] = ubo.cur_view[5] = ubo.cur_view[10] = ubo.cur_view[15] = 1.0f;
    }
    ubo.dims[0] = dn->full_width;
    ubo.dims[1] = dn->full_height;
    ubo.dims[2] = dn->trace_width;
    ubo.dims[3] = dn->trace_height;
    ubo.flags[0] = flags;
    ubo.flags[1] = in->frame_index;
    ubo.counters = in->counters;
    ubo.thresholds[0] = dn->half_res ? 0.08f : 0.05f; // rel depth threshold (wider in half-res for 2x pixel step)
    ubo.thresholds[1] = dn->half_res ? 0.78f : 0.85f; // normal dot threshold
    ubo.thresholds[2] = 4.5f;  // GI 3x3 variance clamp sigma (preserves bright emissive/lamp bounce hits)
    ubo.thresholds[3] = dn->half_res ? 1.9f : 1.6f;  // Reflection 3x3 variance clamp sigma
    ubo.filter_params[0] = dn->half_res ? 5.5f : 4.0f; // phi_luma GI
    ubo.filter_params[1] = dn->half_res ? 4.8f : 3.2f; // phi_luma refl (stronger glossy cleanup in half-res)
    ubo.filter_params[2] = cfg ? cfg->roughness_cutoff : 0.72f;
    ubo.filter_params[3] = cfg ? cfg->firefly_clamp : 12.0f;

    dn->ring_idx = (dn->ring_idx + 1u) % RT_FRAMES_IN_FLIGHT;
    uint32_t ring = dn->ring_idx;
    memcpy(dn->ubo_mapped[ring], &ubo, sizeof(ubo));
    rt_flush_upload(dn->ubo_mem[ring], sizeof(ubo));

    vkResetDescriptorPool(g_vk.dev, dn->desc_pools[ring], 0u);

    const float lbl[4] = { 0.85f, 0.55f, 0.25f, 1.0f };
    RT_GP_MARK(cb, "rt: svgf denoise (%ux%u)", dn->trace_width, dn->trace_height);
    vkq_drain();
    rt_cmd_label_begin(&dn->dispatch, cb, "RT: SVGF Denoise", lbl);

    // Ensure history images are in GENERAL layout before sampling prev buffers on first frame.
    if (!dn->hist_depth[prev].ready) dn_barrier_img(cb, &dn->hist_depth[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->hist_normal[prev].ready) dn_barrier_img(cb, &dn->hist_normal[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->hist_matid[prev].ready) dn_barrier_img(cb, &dn->hist_matid[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->gi_hist[prev].ready) dn_barrier_img(cb, &dn->gi_hist[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->gi_moments[prev].ready) dn_barrier_img(cb, &dn->gi_moments[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->refl_hist[prev].ready) dn_barrier_img(cb, &dn->refl_hist[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!dn->refl_moments[prev].ready) dn_barrier_img(cb, &dn->refl_moments[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);

    // 1. Internal MV & G-Buffer snapshot
    dn_barrier_img(cb, &dn->mv_full, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    dn_barrier_img(cb, &dn->mv_half, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    dn_barrier_img(cb, &dn->hist_depth[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    dn_barrier_img(cb, &dn->hist_normal[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    dn_barrier_img(cb, &dn->hist_matid[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);

    VkDescriptorSet mvset = dn_alloc_set(dn, dn->dsl_mv);
    if (mvset == VK_NULL_HANDLE) {
        rt_cmd_label_end(&dn->dispatch, cb);
        return false;
    }
    VkImageView vel_v = in->velocity_view != VK_NULL_HANDLE ? in->velocity_view : vk_dummy_view(TEXTYPE_2D);
    VkSampler s = dn->nearest_sampler;
    VkDescriptorBufferInfo ubo_bi = { dn->ubo_buf[ring], 0u, sizeof(RtDenoiseUBO) };
    VkDescriptorImageInfo mvi[9] = {
        { s, in->depth_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->normal_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->material_etc_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, vel_v, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, dn->mv_full.view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, dn->mv_half.view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, dn->hist_depth[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, dn->hist_normal[cur].view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, dn->hist_matid[cur].view, VK_IMAGE_LAYOUT_GENERAL },
    };
    VkWriteDescriptorSet mvw[10];
    mvw[0] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = mvset, .dstBinding = 0u,
        .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
    };
    for (uint32_t i = 0u; i < 9u; i++) {
        bool is_img = (i >= 4u);
        mvw[i + 1u] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = mvset, .dstBinding = i + 1u,
            .descriptorCount = 1u,
            .descriptorType = is_img ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &mvi[i],
        };
    }
    vkUpdateDescriptorSets(g_vk.dev, 10u, mvw, 0u, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, dn->pipe_mv);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, dn->pl_mv, 0u, 1u, &mvset, 0u, NULL);
    vkCmdDispatch(cb, (dn->full_width + 7u) / 8u, (dn->full_height + 7u) / 8u, 1u);

    dn_barrier_img(cb, &dn->mv_full, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    dn_barrier_img(cb, &dn->mv_half, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    dn_barrier_img(cb, &dn->hist_depth[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    dn_barrier_img(cb, &dn->hist_normal[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    dn_barrier_img(cb, &dn->hist_matid[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);

    // 2. Diffuse RTGI SVGF
    if (in->do_gi && in->raw_gi_view != VK_NULL_HANDLE) {
        uint32_t ngi = cfg ? cfg->svfg_atrous_gi : 3u;
        if (dn->half_res && ngi < 4u) ngi++;
        if (!dn_run_channel(dn, cb, false, in->raw_gi_view, in->material_etc_view,
                       dn->gi_hist, dn->gi_moments, dn->gi_atrous, dn->gi_var_ping,
                       cur, prev, ngi, &dn->out_gi_image, &dn->out_gi_view)) goto failed;
    }

    // 3. Glossy RT Reflections SVGF
    if (in->do_refl && in->raw_refl_view != VK_NULL_HANDLE) {
        uint32_t nrf = cfg ? cfg->svfg_atrous_refl : 2u;
        if (dn->half_res && nrf < 4u) nrf = 4u;
        if (!dn_run_channel(dn, cb, true, in->raw_refl_view, in->material_etc_view,
                       dn->refl_hist, dn->refl_moments, dn->refl_atrous, dn->refl_var_ping,
                       cur, prev, nrf, &dn->out_refl_image, &dn->out_refl_view)) goto failed;
    }

    rt_cmd_label_end(&dn->dispatch, cb);

    memcpy(dn->prev_view, in->cur_view, sizeof(dn->prev_view));
    memcpy(dn->prev_view_proj, in->cur_view_proj, sizeof(dn->prev_view_proj));
    dn->prev_frame = in->frame_index;
    dn->prev_channels = channels;
    dn->has_prev = true;
    dn->history_reset_pending = false;
    dn->ping_idx = prev;
    dn->stats.frames++;
    return true;

failed:
    rt_cmd_label_end(&dn->dispatch, cb);
    dn->history_reset_pending = true;
    return false;
}

VkImage rt_denoise_gi_image(const RtDenoise *dn) { return dn ? dn->out_gi_image : VK_NULL_HANDLE; }
VkImageView rt_denoise_gi_view(const RtDenoise *dn) { return dn ? dn->out_gi_view : VK_NULL_HANDLE; }
VkImage rt_denoise_refl_image(const RtDenoise *dn) { return dn ? dn->out_refl_image : VK_NULL_HANDLE; }
VkImageView rt_denoise_refl_view(const RtDenoise *dn) { return dn ? dn->out_refl_view : VK_NULL_HANDLE; }
VkImage rt_denoise_mv_image(const RtDenoise *dn) { return dn ? dn->mv_half.img : VK_NULL_HANDLE; }
VkImageView rt_denoise_mv_view(const RtDenoise *dn) { return dn ? dn->mv_half.view : VK_NULL_HANDLE; }
VkImageView rt_denoise_mv_full_view(const RtDenoise *dn) { return dn ? dn->mv_full.view : VK_NULL_HANDLE; }
VkImageView rt_denoise_cur_depth_view(const RtDenoise *dn) { return dn ? dn->hist_depth[dn->last_cur_idx].view : VK_NULL_HANDLE; }
VkImageView rt_denoise_cur_normal_view(const RtDenoise *dn) { return dn ? dn->hist_normal[dn->last_cur_idx].view : VK_NULL_HANDLE; }
VkImageView rt_denoise_cur_matid_view(const RtDenoise *dn) { return dn ? dn->hist_matid[dn->last_cur_idx].view : VK_NULL_HANDLE; }
const RtDenoiseStats *rt_denoise_stats(const RtDenoise *dn) { return dn ? &dn->stats : NULL; }
