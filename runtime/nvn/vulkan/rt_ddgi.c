// Phase 3 Step 4A: Lightweight toroidal-scrolling DDGI multi-bounce irradiance & visibility cache.
#include "rt_ddgi.h"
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
#define RT_CLEAR_COLOR_IMAGE(cb, img, l, c, n, r) do { (void)(cb); (void)(img); (void)(l); (void)(c); (void)(n); (void)(r); } while (0)
#else
#include "vk.h"
#include "../../rt.h"
#include "../maxwell/shader.h"
#define RT_LOG(...) LOG(__VA_ARGS__)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_DESTROY_IMAGE(img, mem) vmaDestroyImage(g_vk.vma, (img), (mem))
#define RT_DESTROY_BUFFER(buf, mem) vmaDestroyBuffer(g_vk.vma, (buf), (mem))
#define RT_CLEAR_COLOR_IMAGE(cb, img, l, c, n, r) vkCmdClearColorImage((cb), (img), (l), (c), (n), (r))
#endif
#include "rt_upload.h"

struct RtDdgi {
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    RtDdgiDesc desc;
    RtDdgiGridState grid;
    RtDdgiUBO ubo;

    uint32_t total_probes;
    uint32_t irr_w, irr_h;
    uint32_t vis_w, vis_h;
    VkDeviceSize ray_buf_size;

    // GPU images & views
    VkImage irr_image;
    VmaAllocation irr_mem;
    VkImageView irr_view;
    VkImage vis_image;
    VmaAllocation vis_mem;
    VkImageView vis_view;
    VkImage dummy_out_image;
    VmaAllocation dummy_out_mem;
    VkImageView dummy_out_view;
    bool layouts_ready;

    // GPU buffers (ring-buffered UBO to avoid host-write races with frames in flight)
    VkBuffer ubo_buf[RT_FRAMES_IN_FLIGHT];
    VmaAllocation ubo_mem[RT_FRAMES_IN_FLIGHT];
    void *ubo_mapped[RT_FRAMES_IN_FLIGHT];
    uint32_t ring_idx;
    VkBuffer ray_buf;
    VmaAllocation ray_mem;

    // Shared sampler & ring-buffered descriptor sets
    VkSampler sampler;
    VkDescriptorPool desc_pool;
    VkDescriptorSetLayout set2_dsl;    // shared DDGI bindings for hit shading / RTGI / reflections
    VkDescriptorSet set2_sets[RT_FRAMES_IN_FLIGHT];
    VkDescriptorSetLayout ray_dsl;     // set 3 for DDGI trace (ray-hit SSBO write)
    VkDescriptorSet ray_set;
    VkDescriptorSetLayout update_dsl;  // standalone set 0 for blend/border
    VkDescriptorSet update_sets[RT_FRAMES_IN_FLIGHT];
    VkDescriptorSetLayout debug_dsl;   // standalone set 0 for debug probe overlay
    VkDescriptorSet debug_sets[RT_FRAMES_IN_FLIGHT];
    uint32_t debug_cursor;
    bool gpu_ready;
    bool gpu_failed;

    // Compute pipelines
    VkShaderModule trace_mod, blend_irr_mod, blend_vis_mod, border_mod, debug_mod;
    VkPipelineLayout trace_layout, update_layout, debug_layout;
    VkPipeline trace_pipe, blend_irr_pipe, blend_vis_pipe, border_pipe, debug_pipe;
    bool pipes_ready;
    bool pipes_failed;
    bool debug_pipe_failed;

    RtDdgiStats stats;
};

static uint32_t rt_ddgi_popcount32(uint32_t x) {
    uint32_t c = 0u;
    while (x) { x &= x - 1u; c++; }
    return c;
}

static void rt_ddgi_fill_default_desc(RtDdgiDesc *out, const RtDdgiDesc *in, const RtConfig *cfg) {
    memset(out, 0, sizeof(*out));
    out->probes[0] = RT_DDGI_DEFAULT_PROBES_X;
    out->probes[1] = RT_DDGI_DEFAULT_PROBES_Y;
    out->probes[2] = RT_DDGI_DEFAULT_PROBES_Z;
    out->spacing[0] = 4.0f;
    out->spacing[1] = 3.0f;
    out->spacing[2] = 4.0f;
    out->rays_per_probe = cfg ? cfg->ddgi_rays_per_probe : RT_DDGI_DEFAULT_RAYS_PER_PROBE;
    out->hysteresis = cfg ? cfg->ddgi_hysteresis : 0.97f;
    out->normal_bias = 0.15f;
    out->view_bias = 0.10f;
    out->max_ray_dist = 64.0f;
    out->debug_probe_radius = 0.25f;

    if (in) {
        for (int a = 0; a < 3; a++) {
            if (in->probes[a] > 0u) out->probes[a] = in->probes[a];
            if (in->spacing[a] > 0.1f && isfinite(in->spacing[a])) out->spacing[a] = in->spacing[a];
        }
        if (in->rays_per_probe > 0u) out->rays_per_probe = in->rays_per_probe;
        if (in->hysteresis >= 0.0f && isfinite(in->hysteresis)) out->hysteresis = in->hysteresis;
        if (in->normal_bias >= 0.0f && isfinite(in->normal_bias)) out->normal_bias = in->normal_bias;
        if (in->view_bias >= 0.0f && isfinite(in->view_bias)) out->view_bias = in->view_bias;
        if (in->max_ray_dist >= 1.0f && isfinite(in->max_ray_dist)) out->max_ray_dist = in->max_ray_dist;
        if (in->debug_probe_radius >= 0.05f && isfinite(in->debug_probe_radius)) {
            out->debug_probe_radius = in->debug_probe_radius;
        }
    }
    for (int a = 0; a < 3; a++) {
        if (out->probes[a] < 1u) out->probes[a] = 1u;
        if (out->probes[a] > RT_DDGI_MAX_PROBES_AXIS) out->probes[a] = RT_DDGI_MAX_PROBES_AXIS;
    }
    if (out->rays_per_probe < 16u) out->rays_per_probe = 16u;
    if (out->rays_per_probe > 256u) out->rays_per_probe = 256u;
    out->hysteresis = rt_clamp_f32(out->hysteresis, 0.0f, 0.995f);
}

static void rt_ddgi_destroy_pipelines(RtDdgi *d) {
    if (!d) return;
    if (d->trace_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->trace_pipe, NULL); d->trace_pipe = VK_NULL_HANDLE; }
    if (d->blend_irr_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->blend_irr_pipe, NULL); d->blend_irr_pipe = VK_NULL_HANDLE; }
    if (d->blend_vis_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->blend_vis_pipe, NULL); d->blend_vis_pipe = VK_NULL_HANDLE; }
    if (d->border_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->border_pipe, NULL); d->border_pipe = VK_NULL_HANDLE; }
    if (d->debug_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->debug_pipe, NULL); d->debug_pipe = VK_NULL_HANDLE; }
    if (d->trace_layout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(g_vk.dev, d->trace_layout, NULL); d->trace_layout = VK_NULL_HANDLE; }
    if (d->update_layout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(g_vk.dev, d->update_layout, NULL); d->update_layout = VK_NULL_HANDLE; }
    if (d->debug_layout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(g_vk.dev, d->debug_layout, NULL); d->debug_layout = VK_NULL_HANDLE; }
    if (d->trace_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->trace_mod, NULL); d->trace_mod = VK_NULL_HANDLE; }
    if (d->blend_irr_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->blend_irr_mod, NULL); d->blend_irr_mod = VK_NULL_HANDLE; }
    if (d->blend_vis_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->blend_vis_mod, NULL); d->blend_vis_mod = VK_NULL_HANDLE; }
    if (d->border_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->border_mod, NULL); d->border_mod = VK_NULL_HANDLE; }
    if (d->debug_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->debug_mod, NULL); d->debug_mod = VK_NULL_HANDLE; }
    d->pipes_ready = false;
    d->pipes_failed = false;
    d->debug_pipe_failed = false;
}

static void rt_ddgi_destroy_gpu(RtDdgi *d) {
    if (!d) return;
    rt_ddgi_destroy_pipelines(d);

    if (d->desc_pool != VK_NULL_HANDLE) { vkDestroyDescriptorPool(g_vk.dev, d->desc_pool, NULL); d->desc_pool = VK_NULL_HANDLE; }
    if (d->set2_dsl != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(g_vk.dev, d->set2_dsl, NULL); d->set2_dsl = VK_NULL_HANDLE; }
    if (d->ray_dsl != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(g_vk.dev, d->ray_dsl, NULL); d->ray_dsl = VK_NULL_HANDLE; }
    if (d->update_dsl != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(g_vk.dev, d->update_dsl, NULL); d->update_dsl = VK_NULL_HANDLE; }
    if (d->debug_dsl != VK_NULL_HANDLE) { vkDestroyDescriptorSetLayout(g_vk.dev, d->debug_dsl, NULL); d->debug_dsl = VK_NULL_HANDLE; }
    memset(d->set2_sets, 0, sizeof(d->set2_sets));
    d->ray_set = VK_NULL_HANDLE;
    memset(d->update_sets, 0, sizeof(d->update_sets));
    memset(d->debug_sets, 0, sizeof(d->debug_sets));

    if (d->sampler != VK_NULL_HANDLE) { vkDestroySampler(g_vk.dev, d->sampler, NULL); d->sampler = VK_NULL_HANDLE; }

    if (d->irr_view != VK_NULL_HANDLE) { vkDestroyImageView(g_vk.dev, d->irr_view, NULL); d->irr_view = VK_NULL_HANDLE; }
    if (d->irr_image != VK_NULL_HANDLE) { RT_DESTROY_IMAGE(d->irr_image, d->irr_mem); d->irr_image = VK_NULL_HANDLE; d->irr_mem = NULL; }
    if (d->vis_view != VK_NULL_HANDLE) { vkDestroyImageView(g_vk.dev, d->vis_view, NULL); d->vis_view = VK_NULL_HANDLE; }
    if (d->vis_image != VK_NULL_HANDLE) { RT_DESTROY_IMAGE(d->vis_image, d->vis_mem); d->vis_image = VK_NULL_HANDLE; d->vis_mem = NULL; }
    if (d->dummy_out_view != VK_NULL_HANDLE) { vkDestroyImageView(g_vk.dev, d->dummy_out_view, NULL); d->dummy_out_view = VK_NULL_HANDLE; }
    if (d->dummy_out_image != VK_NULL_HANDLE) { RT_DESTROY_IMAGE(d->dummy_out_image, d->dummy_out_mem); d->dummy_out_image = VK_NULL_HANDLE; d->dummy_out_mem = NULL; }

    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (d->ubo_buf[i] != VK_NULL_HANDLE) {
            RT_DESTROY_BUFFER(d->ubo_buf[i], d->ubo_mem[i]);
            d->ubo_buf[i] = VK_NULL_HANDLE;
            d->ubo_mem[i] = NULL;
            d->ubo_mapped[i] = NULL;
        }
    }
    if (d->ray_buf != VK_NULL_HANDLE) { RT_DESTROY_BUFFER(d->ray_buf, d->ray_mem); d->ray_buf = VK_NULL_HANDLE; d->ray_mem = NULL; }

    d->layouts_ready = false;
    d->gpu_ready = false;
    d->gpu_failed = false;
}

static bool rt_ddgi_create_atlas(uint32_t w, uint32_t h, VkFormat fmt, const char *name,
                                 VkImage *out_img, VmaAllocation *out_mem, VkImageView *out_view) {
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt,
        .extent = { w, h, 1u },
        .mipLevels = 1u,
        .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VmaAllocationCreateInfo ai = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    if (vkm_image(&ci, &ai, VKM_OPTIONAL, name, out_img, out_mem, NULL) != VK_SUCCESS ||
        *out_img == VK_NULL_HANDLE) {
        *out_img = VK_NULL_HANDLE;
        *out_mem = NULL;
        return false;
    }
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = *out_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    if (vkCreateImageView(g_vk.dev, &vi, NULL, out_view) != VK_SUCCESS) {
        RT_DESTROY_IMAGE(*out_img, *out_mem);
        *out_img = VK_NULL_HANDLE;
        *out_mem = NULL;
        *out_view = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

static bool rt_ddgi_ensure_gpu(RtDdgi *d) {
    if (d->gpu_ready) return true;
    if (d->gpu_failed || !d->initialized || g_vk.dev == VK_NULL_HANDLE) return false;

    if (!rt_ddgi_create_atlas(d->irr_w, d->irr_h, VK_FORMAT_R16G16B16A16_SFLOAT,
                              "rt_ddgi_irr", &d->irr_image, &d->irr_mem, &d->irr_view) ||
        !rt_ddgi_create_atlas(d->vis_w, d->vis_h, VK_FORMAT_R16G16_SFLOAT,
                              "rt_ddgi_vis", &d->vis_image, &d->vis_mem, &d->vis_view) ||
        !rt_ddgi_create_atlas(1u, 1u, VK_FORMAT_R16G16B16A16_SFLOAT,
                              "rt_ddgi_dummy_out", &d->dummy_out_image, &d->dummy_out_mem, &d->dummy_out_view)) {
        RT_LOG("rt_ddgi: optional atlas allocation failed\n");
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }

    VkBufferCreateInfo ubo_bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(RtDdgiUBO),
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ubo_ai = {
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        VmaAllocationInfo ubo_info;
        memset(&ubo_info, 0, sizeof(ubo_info));
        if (vkm_buffer(&ubo_bi, &ubo_ai, VKM_OPTIONAL, "rt_ddgi_ubo",
                       &d->ubo_buf[i], &d->ubo_mem[i], &ubo_info) != VK_SUCCESS ||
            d->ubo_buf[i] == VK_NULL_HANDLE || !ubo_info.pMappedData) {
            RT_LOG("rt_ddgi: optional UBO allocation failed\n");
            rt_ddgi_destroy_gpu(d);
            d->gpu_failed = true;
            return false;
        }
        d->ubo_mapped[i] = ubo_info.pMappedData;
        memcpy(d->ubo_mapped[i], &d->ubo, sizeof(d->ubo));
        rt_flush_upload(d->ubo_mem[i], sizeof(d->ubo));
    }

    VkBufferCreateInfo ray_bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = d->ray_buf_size,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ray_ai = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    if (vkm_buffer(&ray_bi, &ray_ai, VKM_OPTIONAL, "rt_ddgi_rays",
                   &d->ray_buf, &d->ray_mem, NULL) != VK_SUCCESS ||
        d->ray_buf == VK_NULL_HANDLE) {
        RT_LOG("rt_ddgi: optional ray buffer allocation failed (%llu bytes)\n",
               (unsigned long long)d->ray_buf_size);
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }

    VkSamplerCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 0.0f,
    };
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &d->sampler) != VK_SUCCESS) {
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }

    // Set 2: shared DDGI volume bindings (u_ddgi, u_ddgi_irr, u_ddgi_vis).
    VkDescriptorSetLayoutBinding b2[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo d2_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3u, .pBindings = b2,
    };
    // Set 3: ray-hit SSBO for RT_SHD_DDGI_TRACE.
    VkDescriptorSetLayoutBinding b3 = {
        0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL
    };
    VkDescriptorSetLayoutCreateInfo d3_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1u, .pBindings = &b3,
    };
    // Update set 0: BLEND_IRR, BLEND_VIS, BORDER.
    VkDescriptorSetLayoutBinding bu[4] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo du_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4u, .pBindings = bu,
    };
    // Debug set 0: DDGI_DEBUG probe sphere overlay.
    VkDescriptorSetLayoutBinding bd[7] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dd_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 7u, .pBindings = bd,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &d2_ci, NULL, &d->set2_dsl) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(g_vk.dev, &d3_ci, NULL, &d->ray_dsl) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(g_vk.dev, &du_ci, NULL, &d->update_dsl) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(g_vk.dev, &dd_ci, NULL, &d->debug_dsl) != VK_SUCCESS) {
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }

    VkDescriptorPoolSize sizes[4] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4u * RT_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u + RT_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6u * RT_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3u * RT_FRAMES_IN_FLIGHT },
    };
    VkDescriptorPoolCreateInfo dp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1u + 3u * RT_FRAMES_IN_FLIGHT, .poolSizeCount = 4u, .pPoolSizes = sizes,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp_ci, NULL, &d->desc_pool) != VK_SUCCESS) {
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }
    VkDescriptorSetLayout ls[1u + 3u * RT_FRAMES_IN_FLIGHT];
    VkDescriptorSet sets[1u + 3u * RT_FRAMES_IN_FLIGHT];
    memset(sets, 0, sizeof(sets));
    ls[0] = d->ray_dsl;
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        ls[1u + i] = d->set2_dsl;
        ls[1u + RT_FRAMES_IN_FLIGHT + i] = d->update_dsl;
        ls[1u + 2u * RT_FRAMES_IN_FLIGHT + i] = d->debug_dsl;
    }
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = d->desc_pool, .descriptorSetCount = 1u + 3u * RT_FRAMES_IN_FLIGHT, .pSetLayouts = ls,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai, sets) != VK_SUCCESS) {
        rt_ddgi_destroy_gpu(d);
        d->gpu_failed = true;
        return false;
    }
    d->ray_set = sets[0];
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        d->set2_sets[i] = sets[1u + i];
        d->update_sets[i] = sets[1u + RT_FRAMES_IN_FLIGHT + i];
        d->debug_sets[i] = sets[1u + 2u * RT_FRAMES_IN_FLIGHT + i];
    }

    // Write static descriptor bindings for ray_set + each ring slot's set2 & update_set once.
    VkDescriptorBufferInfo ray_bi_d = { d->ray_buf, 0u, d->ray_buf_size };
    VkDescriptorImageInfo irr_s_ii = { d->sampler, d->irr_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo vis_s_ii = { d->sampler, d->vis_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo irr_st_ii = { VK_NULL_HANDLE, d->irr_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo vis_st_ii = { VK_NULL_HANDLE, d->vis_view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet ray_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->ray_set, .dstBinding = 0u,
        .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ray_bi_d
    };
    vkUpdateDescriptorSets(g_vk.dev, 1u, &ray_w, 0u, NULL);
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        VkDescriptorBufferInfo ubo_bi_d = { d->ubo_buf[i], 0u, sizeof(RtDdgiUBO) };
        VkWriteDescriptorSet writes[7] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->set2_sets[i], .dstBinding = 0u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi_d },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->set2_sets[i], .dstBinding = 1u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &irr_s_ii },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->set2_sets[i], .dstBinding = 2u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &vis_s_ii },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->update_sets[i], .dstBinding = 0u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi_d },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->update_sets[i], .dstBinding = 1u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &ray_bi_d },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->update_sets[i], .dstBinding = 2u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &irr_st_ii },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = d->update_sets[i], .dstBinding = 3u,
              .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &vis_st_ii },
        };
        vkUpdateDescriptorSets(g_vk.dev, 7u, writes, 0u, NULL);
    }

    d->gpu_ready = true;
    return true;
}

static bool rt_ddgi_build_compute_pipe(RtShaderId id, VkPipelineLayout layout,
                                       VkShaderModule *out_mod, VkPipeline *out_pipe) {
    char src[RT_HIT_SHADER_CAPACITY];
    if (!rt_shader_source(id, src, sizeof(src))) return false;
    *out_mod = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(id));
    if (*out_mod == VK_NULL_HANDLE) return false;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = *out_mod,
            .pName = "main",
        },
        .layout = layout,
    };
    return vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &ci, NULL, out_pipe) == VK_SUCCESS;
}

static bool rt_ddgi_ensure_pipelines(RtDdgi *d, RtScene *scene) {
    if (d->pipes_ready) return true;
    if (d->pipes_failed || !scene || !rt_ddgi_ensure_gpu(d)) return false;
    if (!rt_scene_prepare_descriptors(scene)) return false;

    VkDescriptorSetLayout trace_dsls[4] = {
        rt_scene_set0_layout(scene),
        rt_scene_set1_layout(scene),
        d->set2_dsl,
        d->ray_dsl,
    };
    VkPipelineLayoutCreateInfo t_pl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 4u, .pSetLayouts = trace_dsls,
    };
    VkPipelineLayoutCreateInfo u_pl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u, .pSetLayouts = &d->update_dsl,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &t_pl, NULL, &d->trace_layout) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &u_pl, NULL, &d->update_layout) != VK_SUCCESS ||
        !rt_ddgi_build_compute_pipe(RT_SHD_DDGI_TRACE, d->trace_layout, &d->trace_mod, &d->trace_pipe) ||
        !rt_ddgi_build_compute_pipe(RT_SHD_DDGI_BLEND_IRR, d->update_layout, &d->blend_irr_mod, &d->blend_irr_pipe) ||
        !rt_ddgi_build_compute_pipe(RT_SHD_DDGI_BLEND_VIS, d->update_layout, &d->blend_vis_mod, &d->blend_vis_pipe) ||
        !rt_ddgi_build_compute_pipe(RT_SHD_DDGI_BORDER, d->update_layout, &d->border_mod, &d->border_pipe)) {
        rt_ddgi_destroy_pipelines(d);
        d->pipes_failed = true;
        return false;
    }
    d->pipes_ready = true;
    return true;
}

static bool rt_ddgi_ensure_debug_pipeline(RtDdgi *d) {
    if (d->debug_pipe != VK_NULL_HANDLE) return true;
    if (d->debug_pipe_failed || !rt_ddgi_ensure_gpu(d)) return false;
    VkPipelineLayoutCreateInfo d_pl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u, .pSetLayouts = &d->debug_dsl,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &d_pl, NULL, &d->debug_layout) != VK_SUCCESS ||
        !rt_ddgi_build_compute_pipe(RT_SHD_DDGI_DEBUG, d->debug_layout, &d->debug_mod, &d->debug_pipe)) {
        if (d->debug_pipe != VK_NULL_HANDLE) { vkDestroyPipeline(g_vk.dev, d->debug_pipe, NULL); d->debug_pipe = VK_NULL_HANDLE; }
        if (d->debug_layout != VK_NULL_HANDLE) { vkDestroyPipelineLayout(g_vk.dev, d->debug_layout, NULL); d->debug_layout = VK_NULL_HANDLE; }
        if (d->debug_mod != VK_NULL_HANDLE) { vkDestroyShaderModule(g_vk.dev, d->debug_mod, NULL); d->debug_mod = VK_NULL_HANDLE; }
        d->debug_pipe_failed = true;
        return false;
    }
    return true;
}

static void rt_ddgi_sync_ubo_cpu(RtDdgi *d, uint32_t frame_index, bool enabled) {
    float q[4];
    rt_ddgi_random_quat(frame_index, q);
    d->ubo.grid_origin[0] = d->grid.grid_origin[0];
    d->ubo.grid_origin[1] = d->grid.grid_origin[1];
    d->ubo.grid_origin[2] = d->grid.grid_origin[2];
    d->ubo.grid_origin[3] = d->desc.normal_bias;
    d->ubo.probe_spacing[0] = d->grid.spacing[0];
    d->ubo.probe_spacing[1] = d->grid.spacing[1];
    d->ubo.probe_spacing[2] = d->grid.spacing[2];
    d->ubo.probe_spacing[3] = d->desc.view_bias;
    d->ubo.inv_spacing[0] = 1.0f / d->grid.spacing[0];
    d->ubo.inv_spacing[1] = 1.0f / d->grid.spacing[1];
    d->ubo.inv_spacing[2] = 1.0f / d->grid.spacing[2];
    d->ubo.inv_spacing[3] = d->desc.max_ray_dist;
    memcpy(d->ubo.ray_rot_quat, q, sizeof(q));
    d->ubo.probe_counts[0] = d->grid.probes[0];
    d->ubo.probe_counts[1] = d->grid.probes[1];
    d->ubo.probe_counts[2] = d->grid.probes[2];
    d->ubo.probe_counts[3] = d->desc.rays_per_probe;
    d->ubo.scroll_offset[0] = d->grid.scroll_offset[0];
    d->ubo.scroll_offset[1] = d->grid.scroll_offset[1];
    d->ubo.scroll_offset[2] = d->grid.scroll_offset[2];
    d->ubo.scroll_offset[3] = (int32_t)frame_index;
    d->ubo.invalid_planes[0] = d->grid.invalid_planes[0];
    d->ubo.invalid_planes[1] = d->grid.invalid_planes[1];
    d->ubo.invalid_planes[2] = d->grid.invalid_planes[2];
    uint32_t flags = 0u;
    if (enabled) flags |= RT_DDGI_FLAG_ENABLED;
    if (d->grid.reset_all) flags |= RT_DDGI_FLAG_RESET_ALL;
    d->ubo.invalid_planes[3] = flags;
    d->ubo.params[0] = d->desc.hysteresis;
    d->ubo.params[1] = 5.0f;
    d->ubo.params[2] = 0.2f;
    d->ubo.params[3] = d->desc.debug_probe_radius;
    uint32_t ring = d->ring_idx % RT_FRAMES_IN_FLIGHT;
    if (d->ubo_mapped[ring]) {
        memcpy(d->ubo_mapped[ring], &d->ubo, sizeof(d->ubo));
        rt_flush_upload(d->ubo_mem[ring], sizeof(d->ubo));
    }
}

bool rt_ddgi_ensure_ready(RtDdgi *d, VkCommandBuffer cb) {
    if (!d || !d->initialized || cb == VK_NULL_HANDLE) return false;
    if (!rt_ddgi_ensure_gpu(d)) return false;
    if (d->layouts_ready) return true;

    VkImageMemoryBarrier2 init_ibs[3] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
          .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->irr_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
          .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->vis_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->dummy_out_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 3u, .pImageMemoryBarriers = init_ibs,
    };
    RT_BARRIER2(cb, &dep);

    // Clear atlases to finite zeroes on initial transition so VRAM garbage can never leak on frame 0.
    VkClearColorValue zero_c = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } };
    VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    RT_CLEAR_COLOR_IMAGE(cb, d->irr_image, VK_IMAGE_LAYOUT_GENERAL, &zero_c, 1u, &sr);
    RT_CLEAR_COLOR_IMAGE(cb, d->vis_image, VK_IMAGE_LAYOUT_GENERAL, &zero_c, 1u, &sr);

    VkImageMemoryBarrier2 post_clr[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->irr_image, .subresourceRange = sr },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->vis_image, .subresourceRange = sr },
    };
    VkDependencyInfo dep2 = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 2u, .pImageMemoryBarriers = post_clr,
    };
    RT_BARRIER2(cb, &dep2);
    d->layouts_ready = true;
    return true;
}

RtDdgi *rt_ddgi_create(void) {
    return (RtDdgi *)calloc(1u, sizeof(RtDdgi));
}

void rt_ddgi_free(RtDdgi *d) {
    if (!d) return;
    rt_ddgi_destroy(d);
    free(d);
}

bool rt_ddgi_init(RtDdgi *d, const RtDeviceCaps *caps, const RtDispatch *dispatch,
                  const RtDdgiDesc *desc, const RtConfig *cfg) {
    if (!d || !caps || !caps->supported) return false;
    rt_ddgi_destroy(d);
    d->caps = *caps;
    if (dispatch) d->dispatch = *dispatch;
    rt_ddgi_fill_default_desc(&d->desc, desc, cfg);
    rt_ddgi_grid_init(&d->grid, d->desc.probes, d->desc.spacing);

    d->total_probes = d->desc.probes[0] * d->desc.probes[1] * d->desc.probes[2];
    d->irr_w = d->desc.probes[0] * d->desc.probes[1] * RT_DDGI_IRR_TILE_RES;
    d->irr_h = d->desc.probes[2] * RT_DDGI_IRR_TILE_RES;
    d->vis_w = d->desc.probes[0] * d->desc.probes[1] * RT_DDGI_VIS_TILE_RES;
    d->vis_h = d->desc.probes[2] * RT_DDGI_VIS_TILE_RES;
    d->ray_buf_size = (VkDeviceSize)d->total_probes * (VkDeviceSize)d->desc.rays_per_probe * sizeof(RtDdgiRayHit);

    d->stats.total_probes = d->total_probes;
    d->stats.rays_per_probe = d->desc.rays_per_probe;
    d->stats.irr_atlas_w = d->irr_w;
    d->stats.irr_atlas_h = d->irr_h;
    d->stats.vis_atlas_w = d->vis_w;
    d->stats.vis_atlas_h = d->vis_h;

    rt_ddgi_sync_ubo_cpu(d, 0u, cfg ? cfg->rt_ddgi : true);
    d->initialized = true;
    return true;
}

void rt_ddgi_reset(RtDdgi *d) {
    if (!d || !d->initialized) return;
    rt_ddgi_grid_init(&d->grid, d->desc.probes, d->desc.spacing);
    d->layouts_ready = false;
    d->stats.scroll_offset[0] = 0;
    d->stats.scroll_offset[1] = 0;
    d->stats.scroll_offset[2] = 0;
    d->stats.full_resets++;
    rt_ddgi_sync_ubo_cpu(d, 0u, false);
}

void rt_ddgi_destroy(RtDdgi *d) {
    if (!d) return;
    rt_ddgi_destroy_gpu(d);
    memset(d, 0, sizeof(*d));
}

bool rt_ddgi_update(RtDdgi *d, VkCommandBuffer cb, RtScene *scene,
                    VkAccelerationStructureKHR tlas, VkImageView env_cube_view,
                    const float cam_pos[3], uint32_t frame_index, const RtConfig *cfg) {
    if (!d || !d->initialized || !scene || cb == VK_NULL_HANDLE || tlas == VK_NULL_HANDLE || !cam_pos) {
        return false;
    }
    bool enabled = cfg ? (cfg->rt_ddgi || cfg->debug_view == DEBUG_DDGI_PROBES) : true;
    if (!enabled) {
        rt_ddgi_sync_ubo_cpu(d, frame_index, false);
        return false;
    }
    if (cfg) {
        d->desc.hysteresis = rt_clamp_f32(cfg->ddgi_hysteresis, 0.0f, 0.995f);
    }

    rt_ddgi_scroll_step(&d->grid, cam_pos);
    if (d->grid.reset_all) d->stats.full_resets++;
    d->stats.invalid_plane_count = rt_ddgi_popcount32(d->grid.invalid_planes[0]) +
                                   rt_ddgi_popcount32(d->grid.invalid_planes[1]) +
                                   rt_ddgi_popcount32(d->grid.invalid_planes[2]);
    d->stats.scroll_offset[0] = d->grid.scroll_offset[0];
    d->stats.scroll_offset[1] = d->grid.scroll_offset[1];
    d->stats.scroll_offset[2] = d->grid.scroll_offset[2];

    if (!rt_ddgi_ensure_pipelines(d, scene)) return false;
    d->ring_idx = (d->ring_idx + 1u) % RT_FRAMES_IN_FLIGHT;
    uint32_t ring = d->ring_idx;
    rt_ddgi_sync_ubo_cpu(d, frame_index, true);

    VkDescriptorSet set0 = rt_scene_alloc_set0(scene);
    VkDescriptorSet set1 = rt_scene_bindless_set(scene);
    if (set0 == VK_NULL_HANDLE || set1 == VK_NULL_HANDLE) return false;

    VkImageView dummy2d = vk_dummy_view(TEXTYPE_2D);
    VkImageView env_view = env_cube_view != VK_NULL_HANDLE ? env_cube_view : vk_dummy_view(TEXTYPE_CUBE);
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkSampler lin_s = rt_scene_linear_sampler(scene);

    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u, .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = { rt_scene_ubo_buffer(scene), 0u, rt_scene_ubo_size(scene) };
    VkDescriptorBufferInfo meta_bi = { rt_scene_meta_buffer(scene), 0u, rt_scene_meta_size(scene) };
    VkImageView depth_v = rt_scene_depth_view(scene);
    VkImageView lit_v = rt_scene_lit_view(scene);
    VkDescriptorImageInfo depth_ii = { near_s, depth_v != VK_NULL_HANDLE ? depth_v : dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo d_ii = { near_s, dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo env_ii = { lin_s, env_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_ii = { VK_NULL_HANDLE, d->dummy_out_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo lit_ii = { lin_s, lit_v != VK_NULL_HANDLE ? lit_v : dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkImageView shadow_v = rt_scene_shadow_view(scene);
    VkDescriptorImageInfo shadow_ii = { lin_s, shadow_v != VK_NULL_HANDLE ? shadow_v : dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet ws[10] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &as_w, .dstSet = set0, .dstBinding = 0u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &meta_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 3u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &depth_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 4u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &d_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 5u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &d_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 6u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &env_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 7u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 8u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &lit_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 9u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &shadow_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 10u, ws, 0u, NULL);

    const float lbl[4] = { 0.95f, 0.72f, 0.25f, 1.0f };
    RT_GP_MARK(cb, "rt: ddgi update (%u probes x %u rays)", d->total_probes, d->desc.rays_per_probe);
    vkq_drain();
    rt_cmd_label_begin(&d->dispatch, cb, "RT: DDGI Update", lbl);

    rt_ddgi_ensure_ready(d, cb);

    // 1. TRACE: rays_per_probe threads x total_probes groups.
    VkDescriptorSet trace_sets[4] = { set0, set1, d->set2_sets[ring], d->ray_set };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->trace_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->trace_layout, 0u, 4u, trace_sets, 0u, NULL);
    vkCmdDispatch(cb, (d->desc.rays_per_probe + 63u) / 64u, d->total_probes, 1u);

    // Barrier: ray_buf write -> read; atlases read -> read/write.
    VkMemoryBarrier2 mb_tr = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
    };
    VkImageMemoryBarrier2 ib_tr[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->irr_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->vis_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
    };
    VkDependencyInfo dep_tr = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1u, .pMemoryBarriers = &mb_tr,
        .imageMemoryBarrierCount = 2u, .pImageMemoryBarriers = ib_tr,
    };
    RT_BARRIER2(cb, &dep_tr);

    // 2. BLEND_IRR & BLEND_VIS.
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->update_layout, 0u, 1u, &d->update_sets[ring], 0u, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->blend_irr_pipe);
    vkCmdDispatch(cb, d->total_probes, 1u, 1u);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->blend_vis_pipe);
    vkCmdDispatch(cb, d->total_probes, 1u, 1u);

    // Barrier: blend write -> border read/write.
    VkImageMemoryBarrier2 ib_bd[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->irr_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->vis_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
    };
    VkDependencyInfo dep_bd = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 2u, .pImageMemoryBarriers = ib_bd,
    };
    RT_BARRIER2(cb, &dep_bd);

    // 3. BORDER gutter copy.
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->border_pipe);
    vkCmdDispatch(cb, d->total_probes, 1u, 1u);

    // Barrier: border write -> downstream shader reads (RTGI / Reflections / Debug).
    VkImageMemoryBarrier2 ib_out[2] = {
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->irr_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
          .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
          .image = d->vis_image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
    };
    VkDependencyInfo dep_out = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 2u, .pImageMemoryBarriers = ib_out,
    };
    RT_BARRIER2(cb, &dep_out);

    rt_cmd_label_end(&d->dispatch, cb);
    d->stats.updates++;
    return true;
}

bool rt_ddgi_record_debug(RtDdgi *d, VkCommandBuffer cb, RtScene *scene,
                          VkImageView depth_view, VkImageView scene_color_view,
                          VkImageView out_view, uint32_t width, uint32_t height) {
    if (!d || !d->initialized || !scene || cb == VK_NULL_HANDLE ||
        depth_view == VK_NULL_HANDLE || out_view == VK_NULL_HANDLE ||
        width == 0u || height == 0u) {
        return false;
    }
    if (!rt_ddgi_ensure_debug_pipeline(d)) return false;
    rt_ddgi_ensure_ready(d, cb);

    uint32_t ring = d->ring_idx % RT_FRAMES_IN_FLIGHT;
    VkDescriptorSet dbg_set = d->debug_sets[d->debug_cursor % RT_FRAMES_IN_FLIGHT];
    d->debug_cursor++;

    VkImageView color_v = scene_color_view != VK_NULL_HANDLE ? scene_color_view : vk_dummy_view(TEXTYPE_2D);
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkDescriptorBufferInfo sc_bi = { rt_scene_ubo_buffer(scene), 0u, rt_scene_ubo_size(scene) };
    VkDescriptorBufferInfo dd_bi = { d->ubo_buf[ring], 0u, sizeof(RtDdgiUBO) };
    VkDescriptorImageInfo depth_ii = { near_s, depth_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo irr_ii = { d->sampler, d->irr_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo vis_ii = { d->sampler, d->vis_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo col_ii = { near_s, color_v, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_ii = { VK_NULL_HANDLE, out_view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet writes[7] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 0u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &sc_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &dd_bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &depth_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 3u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &irr_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 4u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &vis_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 5u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &col_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dbg_set, .dstBinding = 6u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 7u, writes, 0u, NULL);

    const float lbl[4] = { 0.95f, 0.85f, 0.30f, 1.0f };
    RT_GP_MARK(cb, "rt: ddgi probes debug (%ux%u)", width, height);
    vkq_drain();
    rt_cmd_label_begin(&d->dispatch, cb, "RT: DDGI Probes Debug", lbl);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->debug_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, d->debug_layout, 0u, 1u, &dbg_set, 0u, NULL);
    vkCmdDispatch(cb, (width + 7u) / 8u, (height + 7u) / 8u, 1u);
    rt_cmd_label_end(&d->dispatch, cb);
    d->stats.debug_draws++;
    return true;
}

RtDdgiBindings rt_ddgi_bindings(RtDdgi *d) {
    RtDdgiBindings b;
    memset(&b, 0, sizeof(b));
    if (!d || !d->initialized) return b;
    if (!rt_ddgi_ensure_gpu(d)) return b;
    uint32_t ring = d->ring_idx % RT_FRAMES_IN_FLIGHT;
    b.layout = d->set2_dsl;
    b.set = d->set2_sets[ring];
    b.irr_image = d->irr_image;
    b.irr_view = d->irr_view;
    b.vis_image = d->vis_image;
    b.vis_view = d->vis_view;
    b.ubo_buffer = d->ubo_buf[ring];
    b.sampler = d->sampler;
    return b;
}

const RtDdgiUBO *rt_ddgi_ubo(const RtDdgi *d) { return d ? &d->ubo : NULL; }
const RtDdgiGridState *rt_ddgi_grid(const RtDdgi *d) { return d ? &d->grid : NULL; }
const RtDdgiStats *rt_ddgi_stats(const RtDdgi *d) { return d ? &d->stats : NULL; }
