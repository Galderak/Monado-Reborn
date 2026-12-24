// Phase 4: Joint bilateral upsample, energy-conserving PBR composite, and debug output view.
#include "rt_composite.h"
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
#define RT_BLIT_IMAGE(cb, si, sl, di, dl, n, r, f) do { (void)(cb); (void)(si); (void)(sl); (void)(di); (void)(dl); (void)(n); (void)(r); (void)(f); } while (0)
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
#define RT_BLIT_IMAGE(cb, si, sl, di, dl, n, r, f) vkCmdBlitImage((cb), (si), (sl), (di), (dl), (n), (r), (f))
#endif
#include "rt_upload.h"

typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    bool ready;
} CompImg;

struct RtComposite {
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    bool half_res;

    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;

    CompImg up_gi;
    CompImg up_refl;
    CompImg comp_out;
    CompImg debug_img;

    // Ring-buffered UBO & descriptor pools (safe across frames in flight)
    VkBuffer ubo_buf[RT_FRAMES_IN_FLIGHT];
    VmaAllocation ubo_mem[RT_FRAMES_IN_FLIGHT];
    void *ubo_mapped[RT_FRAMES_IN_FLIGHT];
    VkSampler nearest_sampler;
    VkDescriptorPool desc_pools[RT_FRAMES_IN_FLIGHT];
    uint32_t ring_idx;
    bool ubo_uploaded_this_frame;
    uint32_t history_channels;
    uint32_t history_frame;

    VkDescriptorSetLayout dsl_up;
    VkDescriptorSetLayout dsl_comp;
    VkPipelineLayout pl_up;
    VkPipelineLayout pl_comp;
    VkShaderModule mod_up;
    VkShaderModule mod_comp;
    VkPipeline pipe_up;
    VkPipeline pipe_comp;
    bool pipe_init_failed;

    RtCompositeStats stats;
};

static void cmp_destroy_img(CompImg *im, bool defer) {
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

static bool cmp_create_img(CompImg *im, VkFormat fmt, uint32_t w, uint32_t h, const char *what) {
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = { w, h, 1u },
        .mipLevels = 1u,
        .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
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

static void cmp_barrier_img_stage(VkCommandBuffer cb, CompImg *im,
                                  VkPipelineStageFlags2 src_stage,
                                  VkAccessFlags2 src_a, VkAccessFlags2 dst_a) {
    if (!im || im->img == VK_NULL_HANDLE) return;
    VkImageMemoryBarrier2 ib = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = im->ready ? src_stage : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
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

static void cmp_barrier_img(VkCommandBuffer cb, CompImg *im, VkAccessFlags2 src_a, VkAccessFlags2 dst_a) {
    cmp_barrier_img_stage(cb, im, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, src_a, dst_a);
}

static void cmp_destroy_targets(RtComposite *c, bool defer) {
    c->history_channels = 0u;
    cmp_destroy_img(&c->up_gi, defer);
    cmp_destroy_img(&c->up_refl, defer);
    cmp_destroy_img(&c->comp_out, defer);
    cmp_destroy_img(&c->debug_img, defer);
    c->full_width = 0u;
    c->full_height = 0u;
    c->trace_width = 0u;
    c->trace_height = 0u;
    c->stats.full_width = 0u;
    c->stats.full_height = 0u;
    c->stats.trace_width = 0u;
    c->stats.trace_height = 0u;
}

static void cmp_destroy_pipelines(RtComposite *c) {
    if (c->pipe_up) { vkDestroyPipeline(g_vk.dev, c->pipe_up, NULL); c->pipe_up = VK_NULL_HANDLE; }
    if (c->pipe_comp) { vkDestroyPipeline(g_vk.dev, c->pipe_comp, NULL); c->pipe_comp = VK_NULL_HANDLE; }
    if (c->mod_up) { vkDestroyShaderModule(g_vk.dev, c->mod_up, NULL); c->mod_up = VK_NULL_HANDLE; }
    if (c->mod_comp) { vkDestroyShaderModule(g_vk.dev, c->mod_comp, NULL); c->mod_comp = VK_NULL_HANDLE; }
    if (c->pl_up) { vkDestroyPipelineLayout(g_vk.dev, c->pl_up, NULL); c->pl_up = VK_NULL_HANDLE; }
    if (c->pl_comp) { vkDestroyPipelineLayout(g_vk.dev, c->pl_comp, NULL); c->pl_comp = VK_NULL_HANDLE; }
    if (c->dsl_up) { vkDestroyDescriptorSetLayout(g_vk.dev, c->dsl_up, NULL); c->dsl_up = VK_NULL_HANDLE; }
    if (c->dsl_comp) { vkDestroyDescriptorSetLayout(g_vk.dev, c->dsl_comp, NULL); c->dsl_comp = VK_NULL_HANDLE; }
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (c->desc_pools[i]) { vkDestroyDescriptorPool(g_vk.dev, c->desc_pools[i], NULL); c->desc_pools[i] = VK_NULL_HANDLE; }
        if (c->ubo_buf[i]) {
            RT_DESTROY_BUFFER(c->ubo_buf[i], c->ubo_mem[i]);
            c->ubo_buf[i] = VK_NULL_HANDLE;
            c->ubo_mem[i] = NULL;
            c->ubo_mapped[i] = NULL;
        }
    }
    if (c->nearest_sampler) { vkDestroySampler(g_vk.dev, c->nearest_sampler, NULL); c->nearest_sampler = VK_NULL_HANDLE; }
    c->pipe_init_failed = false;
}

static bool cmp_ensure_pipelines(RtComposite *c) {
    if (c->pipe_up != VK_NULL_HANDLE) return true;
    if (c->pipe_init_failed || !c->initialized) return false;

    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(RtCompositeUBO),
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ai = {
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        VmaAllocationInfo ainfo = { 0 };
        if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, "rt_composite_ubo", &c->ubo_buf[i], &c->ubo_mem[i], &ainfo) != VK_SUCCESS ||
            c->ubo_buf[i] == VK_NULL_HANDLE || !ainfo.pMappedData) {
            goto fail;
        }
        c->ubo_mapped[i] = ainfo.pMappedData;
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
    if (vkCreateSampler(g_vk.dev, &si, NULL, &c->nearest_sampler) != VK_SUCCESS) goto fail;

    VkDescriptorPoolSize pool_sizes[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 80u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32u },
    };
    VkDescriptorPoolCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 8u,
        .poolSizeCount = 3u,
        .pPoolSizes = pool_sizes,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &c->desc_pools[i]) != VK_SUCCESS) goto fail;
    }

    VkDescriptorSetLayoutBinding ub[8] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 7u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 8u,
        .pBindings = ub,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &c->dsl_up) != VK_SUCCESS) goto fail;

    // PBR composite DSL: 0=UBO, 1..10=sampled inputs (incl. lighting_in), 11=debug_out, 12=comp_out (rgba16f).
    VkDescriptorSetLayoutBinding cb[14] = {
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
    dsl_ci.pBindings = cb;
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &c->dsl_comp) != VK_SUCCESS) goto fail;

    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u,
        .pSetLayouts = &c->dsl_up,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &c->pl_up) != VK_SUCCESS) goto fail;
    pl_ci.pSetLayouts = &c->dsl_comp;
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &c->pl_comp) != VK_SUCCESS) goto fail;

    char src[65536];
    if (!rt_shader_source(RT_SHD_BILATERAL_UPSAMPLE, src, sizeof(src))) goto fail;
    c->mod_up = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_BILATERAL_UPSAMPLE));
    if (c->mod_up == VK_NULL_HANDLE) goto fail;
    VkComputePipelineCreateInfo cp = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = c->mod_up, .pName = "main" },
        .layout = c->pl_up,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp, NULL, &c->pipe_up) != VK_SUCCESS) goto fail;

    if (!rt_shader_source(RT_SHD_PBR_COMPOSITE, src, sizeof(src))) goto fail;
    c->mod_comp = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_PBR_COMPOSITE));
    if (c->mod_comp == VK_NULL_HANDLE) goto fail;
    cp.stage.module = c->mod_comp;
    cp.layout = c->pl_comp;
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp, NULL, &c->pipe_comp) != VK_SUCCESS) goto fail;
    return true;

fail:
    cmp_destroy_pipelines(c);
    c->pipe_init_failed = true;
    return false;
}

RtComposite *rt_composite_create(void) {
    return (RtComposite *)calloc(1u, sizeof(RtComposite));
}

void rt_composite_free(RtComposite *c) {
    if (!c) return;
    rt_composite_destroy(c);
    free(c);
}

bool rt_composite_init(RtComposite *c, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg) {
    if (!c || !caps || !caps->supported) return false;
    rt_composite_destroy(c);
    c->caps = *caps;
    if (dispatch) c->dispatch = *dispatch;
    c->half_res = cfg ? cfg->half_res : true;
    c->stats.half_res = c->half_res;
    c->initialized = true;
    return true;
}

bool rt_composite_resize(RtComposite *c, uint32_t full_width, uint32_t full_height, bool half_res) {
    if (!c || !c->initialized || full_width == 0u || full_height == 0u) return false;
    uint32_t tw = half_res ? ((full_width + 1u) / 2u) : full_width;
    uint32_t th = half_res ? ((full_height + 1u) / 2u) : full_height;
    if (c->up_gi.img != VK_NULL_HANDLE &&
        c->full_width == full_width && c->full_height == full_height &&
        c->trace_width == tw && c->trace_height == th && c->half_res == half_res) {
        return true;
    }

    cmp_destroy_targets(c, true);

    if (!cmp_create_img(&c->up_gi, VK_FORMAT_R16G16B16A16_SFLOAT, full_width, full_height, "rt_comp_up_gi")) goto oom;
    if (!cmp_create_img(&c->up_refl, VK_FORMAT_R16G16B16A16_SFLOAT, full_width, full_height, "rt_comp_up_refl")) goto oom;
    if (!cmp_create_img(&c->comp_out, VK_FORMAT_R16G16B16A16_SFLOAT, full_width, full_height, "rt_comp_out")) goto oom;
    if (!cmp_create_img(&c->debug_img, VK_FORMAT_R16G16B16A16_SFLOAT, full_width, full_height, "rt_comp_debug")) goto oom;

    c->full_width = full_width;
    c->full_height = full_height;
    c->trace_width = tw;
    c->trace_height = th;
    c->half_res = half_res;
    c->stats.full_width = full_width;
    c->stats.full_height = full_height;
    c->stats.trace_width = tw;
    c->stats.trace_height = th;
    c->stats.half_res = half_res;
    c->stats.resizes++;
    return true;

oom:
    RT_LOG("rt_composite: optional image allocation failed (%ux%u)\n", full_width, full_height);
    cmp_destroy_targets(c, false);
    return false;
}

void rt_composite_destroy(RtComposite *c) {
    if (!c) return;
    cmp_destroy_pipelines(c);
    cmp_destroy_targets(c, false);
    memset(c, 0, sizeof(*c));
}

VkImageView rt_composite_ensure_debug_target(RtComposite *c, uint32_t full_width, uint32_t full_height) {
    if (!c || !c->initialized) return VK_NULL_HANDLE;
    if (!rt_composite_resize(c, full_width, full_height, c->half_res)) return VK_NULL_HANDLE;
    return c->debug_img.view;
}

void rt_composite_prepare_debug(RtComposite *c, VkCommandBuffer cb) {
    if (!c || cb == VK_NULL_HANDLE || c->debug_img.img == VK_NULL_HANDLE) return;
    cmp_barrier_img_stage(cb, &c->debug_img,
                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
                          VK_ACCESS_2_SHADER_WRITE_BIT);
}

void rt_composite_finish_debug(RtComposite *c, VkCommandBuffer cb) {
    if (!c || cb == VK_NULL_HANDLE || c->debug_img.img == VK_NULL_HANDLE || !c->debug_img.ready) return;
    VkImageMemoryBarrier2 ib = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = c->debug_img.img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1u,
        .pImageMemoryBarriers = &ib,
    };
    RT_BARRIER2(cb, &dep);
}

static uint32_t cmp_prepare_ubo(RtComposite *c, const RtCompositeInput *in, const RtConfig *cfg, bool advance_ring) {
    bool write_dbg = (in->debug_view == DEBUG_RT_GI_RAW ||
                      in->debug_view == DEBUG_RT_REFLECTIONS_RAW ||
                      in->debug_view == DEBUG_RT_GI_DENOISED ||
                      in->debug_view == DEBUG_RT_REFLECTIONS_DENOISED ||
                      in->debug_view == DEBUG_MOTION_VECTORS);
    uint32_t flags = 0u;
    if (in->depth_minus_one) flags |= RT_COMP_FLAG_DM1;
    if (c->half_res) flags |= RT_COMP_FLAG_HALF_RES;
    if (in->do_gi && in->den_gi_view != VK_NULL_HANDLE) flags |= RT_COMP_FLAG_DO_GI;
    if (in->do_refl && in->den_refl_view != VK_NULL_HANDLE) flags |= RT_COMP_FLAG_DO_REFL;
    if (in->albedo_view != VK_NULL_HANDLE) flags |= RT_COMP_FLAG_HAS_ALBEDO;
    if (in->lighting_view != VK_NULL_HANDLE) flags |= RT_COMP_FLAG_HAS_LIGHT;
    if (in->albedo_linear) flags |= RT_COMP_FLAG_LINEAR_ALB;
    if (in->rt_shadows) flags |= RT_COMP_FLAG_RT_SHADOWS;
    if (write_dbg) flags |= RT_COMP_FLAG_WRITE_DBG;
    uint32_t channels = flags & (RT_COMP_FLAG_DO_GI | RT_COMP_FLAG_DO_REFL);
    if (!in->reset_history && channels && channels == c->history_channels && in->frame_index == c->history_frame + 1u &&
        in->mv_view != VK_NULL_HANDLE)
        flags |= RT_COMP_FLAG_HISTORY;

    if (advance_ring) {
        c->ring_idx = (c->ring_idx + 1u) % RT_FRAMES_IN_FLIGHT;
        vkResetDescriptorPool(g_vk.dev, c->desc_pools[c->ring_idx], 0u);
    }
    uint32_t ring = c->ring_idx % RT_FRAMES_IN_FLIGHT;

    RtCompositeUBO ubo;
    memset(&ubo, 0, sizeof(ubo));
    memcpy(ubo.inv_view_proj, in->inv_view_proj, sizeof(ubo.inv_view_proj));
    float vtrace = fabsf(in->view[0]) + fabsf(in->view[5]) + fabsf(in->view[10]) + fabsf(in->view[15]);
    if (isfinite(vtrace) && vtrace > 1e-4f) {
        memcpy(ubo.view, in->view, sizeof(ubo.view));
    } else {
        ubo.view[0] = ubo.view[5] = ubo.view[10] = ubo.view[15] = 1.0f;
    }
    ubo.cam_pos_cutoff[0] = in->cam_pos[0];
    ubo.cam_pos_cutoff[1] = in->cam_pos[1];
    ubo.cam_pos_cutoff[2] = in->cam_pos[2];
    ubo.cam_pos_cutoff[3] = cfg ? cfg->roughness_cutoff : 0.65f;
    ubo.dims[0] = c->full_width;
    ubo.dims[1] = c->full_height;
    ubo.dims[2] = c->trace_width;
    ubo.dims[3] = c->trace_height;
    ubo.flags[0] = flags;
    uint32_t env_pack = 0u;
    if (in->has_env_bright) {
        float eb = in->env_bright < 0.0f ? 0.0f : (in->env_bright > 1.0f ? 1.0f : in->env_bright);
        env_pack = ((uint32_t)(eb * 65534.0f + 0.5f) + 1u) << 16u;
    }
    ubo.flags[1] = ((uint32_t)in->debug_view & 0xFFFFu) | env_pack;
    ubo.flags[2] = in->frame_index;
    memcpy(ubo.sun_dir, in->sun_dir, sizeof(ubo.sun_dir));
    memcpy(ubo.sun_color, in->sun_color, sizeof(ubo.sun_color));
    memcpy(ubo.air, in->air, sizeof(ubo.air));
    memcpy(ubo.fog, in->fog, sizeof(ubo.fog));
    float shw_w = in->has_shadow_strength ? rt_clamp_f32(in->shadow_strength, 0.0f, 1.0f) : 1.0f;
    ubo.sun_color[3] = in->shadow_view != VK_NULL_HANDLE ? shw_w : 0.0f;
    ubo.params[0] = cfg ? cfg->rough_reflection_intensity : 1.0f;
    ubo.params[1] = cfg ? cfg->firefly_clamp : 12.0f;
    float shadow_strength = cfg ? cfg->shadow_strength : 1.0f;
    memcpy(&ubo.flags[3], &shadow_strength, sizeof(shadow_strength));
    ubo.params[2] = 4.50f * (cfg ? cfg->gi_intensity : 1.0f); // shadowed additive emissive lights + surface bounce GI (soft-compressed)
    ubo.params[3] = cfg ? cfg->reflection_intensity : 1.0f;
    memcpy(c->ubo_mapped[ring], &ubo, sizeof(ubo));
    rt_flush_upload(c->ubo_mem[ring], sizeof(ubo));
    return flags;
}

bool rt_composite_record_upsample(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg) {
    if (!c || !c->initialized || cb == VK_NULL_HANDLE || !in) return false;
    if (in->depth_view == VK_NULL_HANDLE || in->normal_view == VK_NULL_HANDLE ||
        in->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    if (c->up_gi.img == VK_NULL_HANDLE) return false;
    if (!cmp_ensure_pipelines(c)) return false;

    (void)cmp_prepare_ubo(c, in, cfg, true);
    c->ubo_uploaded_this_frame = true;
    uint32_t ring = c->ring_idx % RT_FRAMES_IN_FLIGHT;

    bool need_up_gi = in->do_gi || in->debug_view == DEBUG_RT_GI_DENOISED;
    bool need_up_rf = in->do_refl || in->debug_view == DEBUG_RT_REFLECTIONS_DENOISED;

    VkSampler s = c->nearest_sampler;
    VkImageView dummy = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorBufferInfo ubo_bi = { c->ubo_buf[ring], 0u, sizeof(RtCompositeUBO) };
    uint32_t gx = (c->full_width + 7u) / 8u;
    uint32_t gy = (c->full_height + 7u) / 8u;

    const float lbl_u[4] = { 0.35f, 0.80f, 0.85f, 1.0f };
    RT_GP_MARK(cb, "rt: bilateral upsample (%ux%u)", c->full_width, c->full_height);
    vkq_drain();
    rt_cmd_label_begin(&c->dispatch, cb, "RT: Bilateral Upsample", lbl_u);

    cmp_barrier_img(cb, &c->up_gi, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    cmp_barrier_img(cb, &c->up_refl, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);

    if (need_up_gi || need_up_rf) {
        VkDescriptorSet uset = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo uai = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = c->desc_pools[ring], .descriptorSetCount = 1u, .pSetLayouts = &c->dsl_up,
        };
        if (vkAllocateDescriptorSets(g_vk.dev, &uai, &uset) != VK_SUCCESS) {
            rt_cmd_label_end(&c->dispatch, cb);
            return false;
        }
        VkDescriptorImageInfo ui[7] = {
            { s, in->depth_view, VK_IMAGE_LAYOUT_GENERAL },
            { s, in->normal_view, VK_IMAGE_LAYOUT_GENERAL },
            { s, in->material_etc_view, VK_IMAGE_LAYOUT_GENERAL },
            { s, in->den_gi_view != VK_NULL_HANDLE ? in->den_gi_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
            { s, in->den_refl_view != VK_NULL_HANDLE ? in->den_refl_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, c->up_gi.view, VK_IMAGE_LAYOUT_GENERAL },
            { VK_NULL_HANDLE, c->up_refl.view, VK_IMAGE_LAYOUT_GENERAL },
        };
        VkWriteDescriptorSet uw[8];
        uw[0] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uset, .dstBinding = 0u,
            .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
        };
        for (uint32_t i = 0u; i < 7u; i++) {
            uw[i + 1u] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = uset, .dstBinding = i + 1u,
                .descriptorCount = 1u,
                .descriptorType = (i >= 5u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &ui[i],
            };
        }
        vkUpdateDescriptorSets(g_vk.dev, 8u, uw, 0u, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipe_up);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pl_up, 0u, 1u, &uset, 0u, NULL);
        vkCmdDispatch(cb, gx, gy, 1u);
        c->stats.upsamples++;
    }

    cmp_barrier_img(cb, &c->up_gi, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    cmp_barrier_img(cb, &c->up_refl, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    rt_cmd_label_end(&c->dispatch, cb);
    return true;
}

bool rt_composite_record_pbr(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg) {
    if (!c || !c->initialized || cb == VK_NULL_HANDLE || !in) return false;
    if (in->depth_view == VK_NULL_HANDLE || in->normal_view == VK_NULL_HANDLE ||
        in->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    if (c->up_gi.img == VK_NULL_HANDLE || c->comp_out.img == VK_NULL_HANDLE) return false;
    if (!cmp_ensure_pipelines(c)) return false;

    uint32_t flags = cmp_prepare_ubo(c, in, cfg, !c->ubo_uploaded_this_frame);
    c->ubo_uploaded_this_frame = false;
    uint32_t ring = c->ring_idx % RT_FRAMES_IN_FLIGHT;
    bool write_dbg = (flags & RT_COMP_FLAG_WRITE_DBG) != 0u;

    VkSampler s = c->nearest_sampler;
    VkImageView dummy = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorBufferInfo ubo_bi = { c->ubo_buf[ring], 0u, sizeof(RtCompositeUBO) };
    uint32_t gx = (c->full_width + 7u) / 8u;
    uint32_t gy = (c->full_height + 7u) / 8u;

    const float lbl_c[4] = { 0.90f, 0.35f, 0.65f, 1.0f };
    RT_GP_MARK(cb, "rt: pbr composite (%ux%u)", c->full_width, c->full_height);
    vkq_drain();
    rt_cmd_label_begin(&c->dispatch, cb, "RT: PBR Composite", lbl_c);

    // Always transition debug_img and comp_out out of UNDEFINED before binding as GENERAL storage images.
    cmp_barrier_img_stage(cb, &c->debug_img,
                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
                          VK_ACCESS_2_SHADER_WRITE_BIT);
    cmp_barrier_img_stage(cb, &c->comp_out,
                          VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                          VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT,
                          VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT);
    if (!c->up_gi.ready) cmp_barrier_img(cb, &c->up_gi, 0, VK_ACCESS_2_SHADER_READ_BIT);
    if (!c->up_refl.ready) cmp_barrier_img(cb, &c->up_refl, 0, VK_ACCESS_2_SHADER_READ_BIT);

    VkDescriptorSet cset = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = c->desc_pools[ring], .descriptorSetCount = 1u, .pSetLayouts = &c->dsl_comp,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &cai, &cset) != VK_SUCCESS) {
        rt_cmd_label_end(&c->dispatch, cb);
        return false;
    }
    VkDescriptorImageInfo ci[13] = {
        { s, in->depth_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->normal_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->albedo_view != VK_NULL_HANDLE ? in->albedo_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->material_etc_view, VK_IMAGE_LAYOUT_GENERAL },
        { s, c->up_gi.view, VK_IMAGE_LAYOUT_GENERAL },
        { s, c->up_refl.view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->raw_gi_view != VK_NULL_HANDLE ? in->raw_gi_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->raw_refl_view != VK_NULL_HANDLE ? in->raw_refl_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->mv_view != VK_NULL_HANDLE ? in->mv_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->lighting_view != VK_NULL_HANDLE ? in->lighting_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, c->debug_img.view, VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, c->comp_out.view, VK_IMAGE_LAYOUT_GENERAL },
        { s, in->shadow_view != VK_NULL_HANDLE ? in->shadow_view : dummy, VK_IMAGE_LAYOUT_GENERAL },
    };
    VkWriteDescriptorSet cw[14];
    cw[0] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cset, .dstBinding = 0u,
        .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
    };
    for (uint32_t i = 0u; i < 13u; i++) {
        cw[i + 1u] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = cset, .dstBinding = i + 1u,
            .descriptorCount = 1u,
            .descriptorType = (i == 10u || i == 11u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &ci[i],
        };
    }
    vkUpdateDescriptorSets(g_vk.dev, 14u, cw, 0u, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pipe_comp);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c->pl_comp, 0u, 1u, &cset, 0u, NULL);
    vkCmdDispatch(cb, gx, gy, 1u);

    if (write_dbg) {
        rt_composite_finish_debug(c, cb);
    }
    if (!in->skip_blit && in->lighting_image != VK_NULL_HANDLE && (flags & (RT_COMP_FLAG_DO_GI | RT_COMP_FLAG_DO_REFL))) {
        rt_composite_blit_to_lighting(c, cb, in->lighting_image);
    }
    rt_cmd_label_end(&c->dispatch, cb);

    c->history_channels = (flags & RT_COMP_FLAG_HAS_LIGHT) ? flags & (RT_COMP_FLAG_DO_GI | RT_COMP_FLAG_DO_REFL) : 0u;
    c->history_frame = in->frame_index;
    c->stats.composites++;
    return true;
}

void rt_composite_blit_to_lighting(RtComposite *c, VkCommandBuffer cb, VkImage lighting_image) {
    if (!c || cb == VK_NULL_HANDLE || lighting_image == VK_NULL_HANDLE || c->comp_out.img == VK_NULL_HANDLE) return;
    // Blit rgba16f comp_out back into XCDE's lighting target (supports B10G11R11/RGBA8/RGBA16F without STORAGE_BIT).
    VkImageMemoryBarrier2 pre_blit[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
          .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
          .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = c->comp_out.img,
          .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
          .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
          .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = lighting_image,
          .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
    };
    VkDependencyInfo dep_pre = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 2u,
        .pImageMemoryBarriers = pre_blit,
    };
    RT_BARRIER2(cb, &dep_pre);

    VkImageBlit region = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .srcOffsets = { { 0, 0, 0 }, { (int32_t)c->full_width, (int32_t)c->full_height, 1 } },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .dstOffsets = { { 0, 0, 0 }, { (int32_t)c->full_width, (int32_t)c->full_height, 1 } },
    };
    RT_BLIT_IMAGE(cb, c->comp_out.img, VK_IMAGE_LAYOUT_GENERAL,
                  lighting_image, VK_IMAGE_LAYOUT_GENERAL,
                  1u, &region, VK_FILTER_NEAREST);

    VkImageMemoryBarrier2 lb = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = lighting_image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1u,
        .pImageMemoryBarriers = &lb,
    };
    RT_BARRIER2(cb, &dep);
}

bool rt_composite_record(RtComposite *c, VkCommandBuffer cb, const RtCompositeInput *in, const RtConfig *cfg) {
    if (!rt_composite_record_upsample(c, cb, in, cfg)) return false;
    return rt_composite_record_pbr(c, cb, in, cfg);
}

VkImage rt_composite_debug_image(const RtComposite *c) { return c ? c->debug_img.img : VK_NULL_HANDLE; }
VkImageView rt_composite_debug_view(const RtComposite *c) { return c ? c->debug_img.view : VK_NULL_HANDLE; }
VkImageView rt_composite_comp_out_view(const RtComposite *c) { return c ? c->comp_out.view : VK_NULL_HANDLE; }
VkImageView rt_composite_upsampled_gi_view(const RtComposite *c) { return c ? c->up_gi.view : VK_NULL_HANDLE; }
VkImageView rt_composite_upsampled_refl_view(const RtComposite *c) { return c ? c->up_refl.view : VK_NULL_HANDLE; }
const RtCompositeStats *rt_composite_stats(const RtComposite *c) { return c ? &c->stats : NULL; }
