// Phase 3 Step 4B: Half-res (or full-res) per-pixel 1st-bounce cosine-weighted diffuse RTGI pass.
#include "rt_gi.h"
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
extern VkResult vkm_image(const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, int cls,
                          const char *what, VkImage *img, VmaAllocation *mem, VmaAllocationInfo *info);
extern VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);
extern VkImageView vk_dummy_view(int textype);
extern void vkq_drain(void);
extern void rt_test_destroy_buffer(VkBuffer buf, VmaAllocation mem);
extern void rt_test_destroy_image(VkImage img, VmaAllocation mem);
#define RT_LOG(...) ((void)0)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_DESTROY_BUFFER(buf, mem) rt_test_destroy_buffer((buf), (mem))
#define RT_DESTROY_IMAGE(img, mem) rt_test_destroy_image((img), (mem))
#define RT_DEFER_IMAGE(img, mem) rt_test_destroy_image((img), (mem))
#define RT_DEFER_VIEW(v) vkDestroyImageView(g_vk.dev, (v), NULL)
#else
#include "vk.h"
#include "../../rt.h"
#include "../maxwell/shader.h"
#define RT_LOG(...) LOG(__VA_ARGS__)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_DESTROY_BUFFER(buf, mem) vmaDestroyBuffer(g_vk.vma, (buf), (mem))
#define RT_DESTROY_IMAGE(img, mem) vmaDestroyImage(g_vk.vma, (img), (mem))
#define RT_DEFER_IMAGE(img, mem) vk_defer_image((img), (mem))
#define RT_DEFER_VIEW(v) vk_defer_view((v))
#endif

#define RT_LIGHT_GRID_X 16u
#define RT_LIGHT_GRID_Y 9u
#define RT_LIGHT_GRID_COUNT (RT_LIGHT_GRID_X * RT_LIGHT_GRID_Y)
#define RT_LIGHT_CACHE_COUNT 64u
// Scalar layout: current lights, daylight, count, squared light ranges, secondary lights,
// plus persistent world-space cache (pos/col, meta, vel).
#define RT_LIGHT_GRID_BYTES (RT_LIGHT_GRID_COUNT * 64u + (2u + RT_LIGHT_GRID_COUNT) * 4u + RT_LIGHT_CACHE_COUNT * 64u)

typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    bool ready;
} GiImg;

struct RtGi {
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

    GiImg shadow_raw;
    GiImg shadow_hist[2];
    GiImg shadow_atrous[2];
    uint32_t shadow_hist_idx;
    uint32_t last_shadow_frame;
    bool shadow_hist_valid;

    uint32_t last_light_frame;
    bool light_history;
    VkBuffer light_buf;
    VmaAllocation light_mem;
    VkDescriptorSetLayout light_dsl;
    VkDescriptorPool light_pool;
    VkDescriptorSet light_set;
    VkShaderModule light_module;
    VkPipelineLayout light_layout;
    VkPipeline light_pipe;

    VkShaderModule module;
    VkPipelineLayout layout;
    VkPipeline pipe, local_pipe, shadow_trace_pipe;

    VkDescriptorSetLayout shadow_dn_dsl;
    VkPipelineLayout shadow_dn_pl;
    VkDescriptorPool shadow_dn_pools[RT_FRAMES_IN_FLIGHT];
    uint32_t shadow_ring_idx;
    VkPipeline shadow_temporal_pipe;
    VkPipeline shadow_atrous_pipe;

    bool pipe_init_failed;

    RtGiStats stats;
};

static void gi_destroy_img(GiImg *im, bool defer) {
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

static bool gi_create_img(GiImg *im, uint32_t w, uint32_t h, const char *what) {
    VkImageCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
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
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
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

static void gi_barrier_img(VkCommandBuffer cb, GiImg *im, VkAccessFlags2 src_a, VkAccessFlags2 dst_a) {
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

static void rt_gi_destroy_target(RtGi *g, bool defer) {
    if (!g) return;
    if (g->raw_view != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_VIEW(g->raw_view);
        else vkDestroyImageView(g_vk.dev, g->raw_view, NULL);
        g->raw_view = VK_NULL_HANDLE;
    }
    if (g->raw_image != VK_NULL_HANDLE) {
        if (defer) RT_DEFER_IMAGE(g->raw_image, g->raw_mem);
        else RT_DESTROY_IMAGE(g->raw_image, g->raw_mem);
        g->raw_image = VK_NULL_HANDLE;
        g->raw_mem = NULL;
    }
    gi_destroy_img(&g->shadow_raw, defer);
    gi_destroy_img(&g->shadow_hist[0], defer);
    gi_destroy_img(&g->shadow_hist[1], defer);
    gi_destroy_img(&g->shadow_atrous[0], defer);
    gi_destroy_img(&g->shadow_atrous[1], defer);
    g->raw_layout_ready = false;
    g->light_history = false;
    g->shadow_hist_valid = false;
    g->shadow_hist_idx = 0u;
    g->full_width = 0u;
    g->full_height = 0u;
    g->trace_width = 0u;
    g->trace_height = 0u;
    g->stats.full_width = 0u;
    g->stats.full_height = 0u;
    g->stats.trace_width = 0u;
    g->stats.trace_height = 0u;
}

static void rt_gi_destroy_pipeline(RtGi *g) {
    if (!g) return;
    if (g->shadow_atrous_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->shadow_atrous_pipe, NULL);
        g->shadow_atrous_pipe = VK_NULL_HANDLE;
    }
    if (g->shadow_temporal_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->shadow_temporal_pipe, NULL);
        g->shadow_temporal_pipe = VK_NULL_HANDLE;
    }
    if (g->shadow_dn_pl != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, g->shadow_dn_pl, NULL);
        g->shadow_dn_pl = VK_NULL_HANDLE;
    }
    if (g->shadow_dn_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, g->shadow_dn_dsl, NULL);
        g->shadow_dn_dsl = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (g->shadow_dn_pools[i] != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(g_vk.dev, g->shadow_dn_pools[i], NULL);
            g->shadow_dn_pools[i] = VK_NULL_HANDLE;
        }
    }
    if (g->shadow_trace_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->shadow_trace_pipe, NULL);
        g->shadow_trace_pipe = VK_NULL_HANDLE;
    }
    if (g->local_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->local_pipe, NULL);
        g->local_pipe = VK_NULL_HANDLE;
    }
    if (g->pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->pipe, NULL);
        g->pipe = VK_NULL_HANDLE;
    }
    if (g->layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, g->layout, NULL);
        g->layout = VK_NULL_HANDLE;
    }
    if (g->module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, g->module, NULL);
        g->module = VK_NULL_HANDLE;
    }
    if (g->light_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, g->light_pipe, NULL);
        g->light_pipe = VK_NULL_HANDLE;
    }
    if (g->light_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, g->light_layout, NULL);
        g->light_layout = VK_NULL_HANDLE;
    }
    if (g->light_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, g->light_module, NULL);
        g->light_module = VK_NULL_HANDLE;
    }
    if (g->light_pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, g->light_pool, NULL);
        g->light_pool = VK_NULL_HANDLE;
        g->light_set = VK_NULL_HANDLE;
    }
    if (g->light_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, g->light_dsl, NULL);
        g->light_dsl = VK_NULL_HANDLE;
    }
    if (g->light_buf != VK_NULL_HANDLE) {
        RT_DESTROY_BUFFER(g->light_buf, g->light_mem);
        g->light_buf = VK_NULL_HANDLE;
        g->light_mem = NULL;
    }
    g->pipe_init_failed = false;
}

static bool rt_gi_ensure_pipeline(RtGi *g, RtScene *scene, RtDdgi *ddgi) {
    if (g->pipe != VK_NULL_HANDLE && g->light_pipe != VK_NULL_HANDLE) return true;
    if (g->pipe_init_failed || !g->initialized || !scene || !ddgi) return false;
    if (!rt_scene_prepare_descriptors(scene)) return false;

    RtDdgiBindings db = rt_ddgi_bindings(ddgi);
    if (db.layout == VK_NULL_HANDLE) return false;

    // 1. Allocate 16x9 screen-space emissive light grid SSBO + descriptor set.
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = RT_LIGHT_GRID_BYTES,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo bai = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    if (vkm_buffer(&bci, &bai, VKM_OPTIONAL, "rt_gi_lights", &g->light_buf, &g->light_mem, NULL) != VK_SUCCESS ||
        g->light_buf == VK_NULL_HANDLE) {
        rt_gi_destroy_pipeline(g);
        return false;
    }

    VkDescriptorSetLayoutBinding lb = {
        .binding = 0u,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1u,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    };
    VkDescriptorSetLayoutCreateInfo ldsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1u,
        .pBindings = &lb,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &ldsl_ci, NULL, &g->light_dsl) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkDescriptorPoolSize lps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u };
    VkDescriptorPoolCreateInfo lp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1u,
        .poolSizeCount = 1u,
        .pPoolSizes = &lps,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &lp_ci, NULL, &g->light_pool) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkDescriptorSetAllocateInfo lai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = g->light_pool,
        .descriptorSetCount = 1u,
        .pSetLayouts = &g->light_dsl,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &lai, &g->light_set) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkDescriptorBufferInfo lbi = { g->light_buf, 0u, RT_LIGHT_GRID_BYTES };
    VkWriteDescriptorSet lw = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = g->light_set,
        .dstBinding = 0u,
        .descriptorCount = 1u,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &lbi,
    };
    vkUpdateDescriptorSets(g_vk.dev, 1u, &lw, 0u, NULL);

    // 2. Light-extract pipeline (Set 0 = scene, Set 1 = light grid SSBO).
    char src[RT_HIT_SHADER_CAPACITY];
    if (!rt_shader_source(RT_SHD_LIGHT_EXTRACT, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    g->light_module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_LIGHT_EXTRACT));
    if (g->light_module == VK_NULL_HANDLE) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkDescriptorSetLayout ldsls[2] = { rt_scene_set0_layout(scene), g->light_dsl };
    VkPushConstantRange history = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo lpl_ci = {
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &history,
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 2u,
        .pSetLayouts = ldsls,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &lpl_ci, NULL, &g->light_layout) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkComputePipelineCreateInfo lcp_ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = g->light_module,
            .pName = "main",
        },
        .layout = g->light_layout,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &lcp_ci, NULL, &g->light_pipe) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }

    // 3. RTGI 1st-bounce + additive emissive pipeline (Set 0..2 + Set 3 = light grid SSBO).
    if (!rt_shader_source(RT_SHD_RT_GI, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    g->module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_RT_GI));
    if (g->module == VK_NULL_HANDLE) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }

    VkDescriptorSetLayout dsls[4] = {
        rt_scene_set0_layout(scene),
        rt_scene_set1_layout(scene),
        db.layout,
        g->light_dsl,
    };
    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 4u,
        .pSetLayouts = dsls,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &g->layout) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }

    VkComputePipelineCreateInfo cp_ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = g->module,
            .pName = "main",
        },
        .layout = g->layout,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &g->pipe) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    if (!rt_shader_source(RT_SHD_LOCAL_LIGHTS, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkShaderModule local = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_LOCAL_LIGHTS));
    cp_ci.stage.module = local;
    bool ok = local && vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &g->local_pipe) == VK_SUCCESS;
    if (local) vkDestroyShaderModule(g_vk.dev, local, NULL);
    if (!ok) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }

    // 4. Dedicated full-res hardware RT directional shadow tracer (shares Set 0..3 layout).
    if (!rt_shader_source(RT_SHD_RT_SHADOW, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkShaderModule sh_mod = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_RT_SHADOW));
    cp_ci.stage.module = sh_mod;
    ok = sh_mod && vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &g->shadow_trace_pipe) == VK_SUCCESS;
    if (sh_mod) vkDestroyShaderModule(g_vk.dev, sh_mod, NULL);
    if (!ok) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }

    // 5. Full-res shadow temporal + contact-hardening edge-aware A-Trous denoiser pipelines.
    VkDescriptorSetLayoutBinding sdnb[8] = {
        { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 3u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 4u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 5u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 6u, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 7u, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo sdsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 8u,
        .pBindings = sdnb,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &sdsl_ci, NULL, &g->shadow_dn_dsl) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkDescriptorPoolSize sdps[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 24u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 4u },
    };
    VkDescriptorPoolCreateInfo sdp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 4u,
        .poolSizeCount = 3u,
        .pPoolSizes = sdps,
    };
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        if (vkCreateDescriptorPool(g_vk.dev, &sdp_ci, NULL, &g->shadow_dn_pools[i]) != VK_SUCCESS) {
            rt_gi_destroy_pipeline(g);
            g->pipe_init_failed = true;
            return false;
        }
    }
    VkPushConstantRange spc = { VK_SHADER_STAGE_COMPUTE_BIT, 0u, 16u };
    VkPipelineLayoutCreateInfo spl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u,
        .pSetLayouts = &g->shadow_dn_dsl,
        .pushConstantRangeCount = 1u,
        .pPushConstantRanges = &spc,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &spl_ci, NULL, &g->shadow_dn_pl) != VK_SUCCESS) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    if (!rt_shader_source(RT_SHD_SHADOW_TEMPORAL, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkShaderModule stm = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_SHADOW_TEMPORAL));
    VkComputePipelineCreateInfo scp = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = stm, .pName = "main" },
        .layout = g->shadow_dn_pl,
    };
    ok = stm && vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &scp, NULL, &g->shadow_temporal_pipe) == VK_SUCCESS;
    if (stm) vkDestroyShaderModule(g_vk.dev, stm, NULL);
    if (!ok) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    if (!rt_shader_source(RT_SHD_SHADOW_ATROUS, src, sizeof(src))) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    VkShaderModule sam = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_SHADOW_ATROUS));
    scp.stage.module = sam;
    ok = sam && vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &scp, NULL, &g->shadow_atrous_pipe) == VK_SUCCESS;
    if (sam) vkDestroyShaderModule(g_vk.dev, sam, NULL);
    if (!ok) {
        rt_gi_destroy_pipeline(g);
        g->pipe_init_failed = true;
        return false;
    }
    return true;
}

RtGi *rt_gi_create(void) {
    return (RtGi *)calloc(1u, sizeof(RtGi));
}

void rt_gi_free(RtGi *g) {
    if (!g) return;
    rt_gi_destroy(g);
    free(g);
}

bool rt_gi_init(RtGi *g, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg) {
    if (!g || !caps || !caps->supported) return false;
    rt_gi_destroy(g);
    g->caps = *caps;
    if (dispatch) g->dispatch = *dispatch;
    g->half_res = cfg ? cfg->half_res : true;
    g->stats.half_res = g->half_res;
    g->initialized = true;
    return true;
}

bool rt_gi_resize(RtGi *g, uint32_t full_width, uint32_t full_height, bool half_res) {
    if (!g || !g->initialized || full_width == 0u || full_height == 0u) return false;

    uint32_t tw = 0u, th = 0u;
    rt_gi_calc_dims(full_width, full_height, half_res, &tw, &th);
    if (tw == 0u || th == 0u) return false;

    if (g->raw_image != VK_NULL_HANDLE && g->raw_view != VK_NULL_HANDLE &&
        g->shadow_raw.img != VK_NULL_HANDLE &&
        g->full_width == full_width && g->full_height == full_height &&
        g->trace_width == tw && g->trace_height == th && g->half_res == half_res) {
        return true;
    }

    rt_gi_destroy_target(g, true);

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
    VmaAllocationCreateInfo ai = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    if (vkm_image(&ci, &ai, VKM_OPTIONAL, "rt_gi_raw", &g->raw_image, &g->raw_mem, NULL) != VK_SUCCESS ||
        g->raw_image == VK_NULL_HANDLE) {
        RT_LOG("rt_gi: optional target allocation failed (%ux%u)\n", tw, th);
        g->raw_image = VK_NULL_HANDLE;
        g->raw_mem = NULL;
        return false;
    }

    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g->raw_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R16G16B16A16_SFLOAT,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &g->raw_view) != VK_SUCCESS) {
        RT_DESTROY_IMAGE(g->raw_image, g->raw_mem);
        g->raw_image = VK_NULL_HANDLE;
        g->raw_mem = NULL;
        return false;
    }

    if (!gi_create_img(&g->shadow_raw, full_width, full_height, "rt_shadow_raw") ||
        !gi_create_img(&g->shadow_hist[0], full_width, full_height, "rt_shadow_hist0") ||
        !gi_create_img(&g->shadow_hist[1], full_width, full_height, "rt_shadow_hist1") ||
        !gi_create_img(&g->shadow_atrous[0], full_width, full_height, "rt_shadow_atrous0") ||
        !gi_create_img(&g->shadow_atrous[1], full_width, full_height, "rt_shadow_atrous1")) {
        rt_gi_destroy_target(g, false);
        return false;
    }

    g->full_width = full_width;
    g->full_height = full_height;
    g->trace_width = tw;
    g->trace_height = th;
    g->half_res = half_res;
    g->raw_layout_ready = false;
    g->light_history = false;

    g->stats.full_width = full_width;
    g->stats.full_height = full_height;
    g->stats.trace_width = tw;
    g->stats.trace_height = th;
    g->stats.half_res = half_res;
    g->stats.resizes++;
    return true;
}

void rt_gi_destroy(RtGi *g) {
    if (!g) return;
    rt_gi_destroy_pipeline(g);
    rt_gi_destroy_target(g, false);
    memset(g, 0, sizeof(*g));
}

bool rt_gi_record_shadow(RtGi *g, VkCommandBuffer cb, RtScene *scene, RtDdgi *ddgi,
                         VkAccelerationStructureKHR tlas, const RtGiViews *views,
                         const RtConfig *cfg) {
    if (!g || !g->initialized || !scene || !ddgi || cb == VK_NULL_HANDLE ||
        tlas == VK_NULL_HANDLE || !views) {
        return false;
    }
    if (cfg && !cfg->rt_gi) return false;
    if (views->depth_view == VK_NULL_HANDLE || views->normal_view == VK_NULL_HANDLE ||
        views->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    const RtSceneUBO *ubo = rt_scene_ubo(scene);
    if (!ubo || ubo->dims[0] == 0u || ubo->dims[1] == 0u) return false;

    bool want_half = cfg ? cfg->half_res : g->half_res;
    if (!rt_gi_resize(g, ubo->dims[0], ubo->dims[1], want_half)) return false;
    if (!rt_gi_ensure_pipeline(g, scene, ddgi)) return false;

    VkDescriptorSet set0 = rt_scene_alloc_set0(scene);
    VkDescriptorSet set1 = rt_scene_bindless_set(scene);
    RtDdgiBindings db = rt_ddgi_bindings(ddgi);
    if (set0 == VK_NULL_HANDLE || set1 == VK_NULL_HANDLE || db.set == VK_NULL_HANDLE) return false;

    VkImageView dummy2d = vk_dummy_view(TEXTYPE_2D);
    VkImageView env_view = views->env_cube_view != VK_NULL_HANDLE ? views->env_cube_view : vk_dummy_view(TEXTYPE_CUBE);
    VkImageView lit_v = views->lit_view != VK_NULL_HANDLE ? views->lit_view : rt_scene_lit_view(scene);
    if (lit_v == VK_NULL_HANDLE) lit_v = dummy2d;

    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = { rt_scene_ubo_buffer(scene), 0u, rt_scene_ubo_size(scene) };
    VkDescriptorBufferInfo meta_bi = { rt_scene_meta_buffer(scene), 0u, rt_scene_meta_size(scene) };
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkSampler lin_s = rt_scene_linear_sampler(scene);
    VkDescriptorImageInfo depth_ii = { near_s, views->depth_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo norm_ii = { near_s, views->normal_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo etc_ii = { near_s, views->material_etc_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo env_ii = { lin_s, env_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_ii = { VK_NULL_HANDLE, g->shadow_raw.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo lit_ii = { lin_s, lit_v, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo sh_ii = { near_s, dummy2d, VK_IMAGE_LAYOUT_GENERAL };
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
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &sh_ii },
    };
    vkUpdateDescriptorSets(g_vk.dev, 10u, writes, 0u, NULL);

    const float lbl[4] = { 0.95f, 0.85f, 0.30f, 1.0f };
    RT_GP_MARK(cb, "rt: directional shadows (%ux%u)", g->full_width, g->full_height);
    vkq_drain();
    rt_cmd_label_begin(&g->dispatch, cb, "RT: Directional Shadows", lbl);

    uint32_t gx = (g->full_width + 7u) / 8u;
    uint32_t gy = (g->full_height + 7u) / 8u;

    // Pass 1: Trace full-res jittered area-sun/moon hardware shadow rays.
    gi_barrier_img(cb, &g->shadow_raw, VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    VkDescriptorSet sets[4] = { set0, set1, db.set, g->light_set };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_trace_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->layout, 0u, 4u, sets, 0u, NULL);
    vkCmdDispatch(cb, gx, gy, 1u);

    gi_barrier_img(cb, &g->shadow_raw, VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);

    uint32_t cur = g->shadow_hist_idx & 1u;
    uint32_t prev = cur ^ 1u;
    if (!g->shadow_hist[prev].ready) gi_barrier_img(cb, &g->shadow_hist[prev], 0, VK_ACCESS_2_SHADER_READ_BIT);
    gi_barrier_img(cb, &g->shadow_hist[cur], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);

    g->shadow_ring_idx = (g->shadow_ring_idx + 1u) % RT_FRAMES_IN_FLIGHT;
    uint32_t ring = g->shadow_ring_idx;
    vkResetDescriptorPool(g_vk.dev, g->shadow_dn_pools[ring], 0u);

    VkDescriptorSet dn_sets[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkDescriptorSetLayout dn_dsls[3] = { g->shadow_dn_dsl, g->shadow_dn_dsl, g->shadow_dn_dsl };
    VkDescriptorSetAllocateInfo dai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = g->shadow_dn_pools[ring],
        .descriptorSetCount = 3u,
        .pSetLayouts = dn_dsls,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dai, dn_sets) != VK_SUCCESS) {
        rt_cmd_label_end(&g->dispatch, cb);
        return false;
    }

    VkImageView vel_v = views->velocity_view != VK_NULL_HANDLE ? views->velocity_view : dummy2d;
    VkDescriptorImageInfo in_raw_ii = { lin_s, g->shadow_raw.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo in_prev_ii = { near_s, g->shadow_hist[prev].view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo vel_ii = { near_s, vel_v, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_cur_ii = { VK_NULL_HANDLE, g->shadow_hist[cur].view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo in_cur_ii = { near_s, g->shadow_hist[cur].view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo dummy_ii = { near_s, dummy2d, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_a0_ii = { VK_NULL_HANDLE, g->shadow_atrous[0].view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo in_a0_ii = { lin_s, g->shadow_atrous[0].view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_a1_ii = { VK_NULL_HANDLE, g->shadow_atrous[1].view, VK_IMAGE_LAYOUT_GENERAL };

    VkDescriptorImageInfo *pass_imgs[3][7] = {
        { &depth_ii, &norm_ii, &etc_ii, &in_raw_ii, &in_prev_ii, &vel_ii, &out_cur_ii },
        { &depth_ii, &norm_ii, &etc_ii, &in_cur_ii, &in_raw_ii,  &dummy_ii, &out_a0_ii },
        { &depth_ii, &norm_ii, &etc_ii, &in_a0_ii,  &dummy_ii,   &dummy_ii, &out_a1_ii },
    };
    for (uint32_t p = 0u; p < 3u; p++) {
        VkWriteDescriptorSet dw[8];
        dw[0] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dn_sets[p], .dstBinding = 0u,
            .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &ubo_bi,
        };
        for (uint32_t b = 0u; b < 7u; b++) {
            dw[b + 1u] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dn_sets[p], .dstBinding = b + 1u,
                .descriptorCount = 1u,
                .descriptorType = (b == 6u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = pass_imgs[p][b],
            };
        }
        vkUpdateDescriptorSets(g_vk.dev, 8u, dw, 0u, NULL);
    }

    // Pass 2: Full-res responsive temporal shadow filter.
    bool continuous = g->shadow_hist_valid && !views->reset_history && ubo->flags[0] == g->last_shadow_frame + 1u;
    int32_t pc_t[4] = { 0, continuous ? 0 : 1, views->velocity_view != VK_NULL_HANDLE ? 1 : 0, 0 };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_temporal_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_dn_pl, 0u, 1u, &dn_sets[0], 0u, NULL);
    vkCmdPushConstants(cb, g->shadow_dn_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(pc_t), pc_t);
    vkCmdDispatch(cb, gx, gy, 1u);

    gi_barrier_img(cb, &g->shadow_hist[cur], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);

    // Pass 3 & 4: Contact-hardening edge-aware A-Trous shadow filter (steps 1 and 2).
    gi_barrier_img(cb, &g->shadow_atrous[0], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    int32_t pc_a0[4] = { 1, 0, 0, 0 };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_atrous_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_dn_pl, 0u, 1u, &dn_sets[1], 0u, NULL);
    vkCmdPushConstants(cb, g->shadow_dn_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(pc_a0), pc_a0);
    vkCmdDispatch(cb, gx, gy, 1u);

    gi_barrier_img(cb, &g->shadow_atrous[0], VK_ACCESS_2_SHADER_WRITE_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    gi_barrier_img(cb, &g->shadow_atrous[1], VK_ACCESS_2_SHADER_READ_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    int32_t pc_a1[4] = { 2, 0, 0, 0 };
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->shadow_dn_pl, 0u, 1u, &dn_sets[2], 0u, NULL);
    vkCmdPushConstants(cb, g->shadow_dn_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(pc_a1), pc_a1);
    vkCmdDispatch(cb, gx, gy, 1u);

    gi_barrier_img(cb, &g->shadow_atrous[1], VK_ACCESS_2_SHADER_WRITE_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    rt_cmd_label_end(&g->dispatch, cb);
    g->shadow_hist_idx ^= 1u;
    g->last_shadow_frame = ubo->flags[0];
    g->shadow_hist_valid = true;
    return true;
}

bool rt_gi_record(RtGi *g, VkCommandBuffer cb, RtScene *scene, RtDdgi *ddgi,
                  VkAccelerationStructureKHR tlas, const RtGiViews *views,
                  const RtConfig *cfg) {
    if (!g || !g->initialized || !scene || !ddgi || cb == VK_NULL_HANDLE ||
        tlas == VK_NULL_HANDLE || !views) {
        return false;
    }
    if (cfg && !cfg->rt_gi &&
        cfg->debug_view != DEBUG_RT_GI_RAW &&
        cfg->debug_view != DEBUG_RT_GI_DENOISED) {
        return false;
    }
    if (views->depth_view == VK_NULL_HANDLE || views->normal_view == VK_NULL_HANDLE ||
        views->material_etc_view == VK_NULL_HANDLE) {
        return false;
    }
    const RtSceneUBO *ubo = rt_scene_ubo(scene);
    if (!ubo || ubo->dims[0] == 0u || ubo->dims[1] == 0u) return false;

    bool want_half = cfg ? cfg->half_res : g->half_res;
    if (!rt_gi_resize(g, ubo->dims[0], ubo->dims[1], want_half)) return false;
    if (!rt_gi_ensure_pipeline(g, scene, ddgi)) return false;

    VkDescriptorSet set0 = rt_scene_alloc_set0(scene);
    VkDescriptorSet set1 = rt_scene_bindless_set(scene);
    RtDdgiBindings db = rt_ddgi_bindings(ddgi);
    if (set0 == VK_NULL_HANDLE || set1 == VK_NULL_HANDLE || db.set == VK_NULL_HANDLE) return false;

    VkImageView env_view = views->env_cube_view != VK_NULL_HANDLE
        ? views->env_cube_view : vk_dummy_view(TEXTYPE_CUBE);

    VkWriteDescriptorSetAccelerationStructureKHR as_w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &tlas,
    };
    VkDescriptorBufferInfo ubo_bi = { rt_scene_ubo_buffer(scene), 0u, rt_scene_ubo_size(scene) };
    VkDescriptorBufferInfo meta_bi = { rt_scene_meta_buffer(scene), 0u, rt_scene_meta_size(scene) };
    VkSampler near_s = rt_scene_nearest_sampler(scene);
    VkSampler lin_s = rt_scene_linear_sampler(scene);
    VkDescriptorImageInfo depth_ii = { near_s, views->depth_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo norm_ii = { near_s, views->normal_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo etc_ii = { near_s, views->material_etc_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo env_ii = { lin_s, env_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo out_ii = { VK_NULL_HANDLE, g->raw_view, VK_IMAGE_LAYOUT_GENERAL };
    VkImageView lit_v = views->lit_view != VK_NULL_HANDLE ? views->lit_view : rt_scene_lit_view(scene);
    if (lit_v == VK_NULL_HANDLE) lit_v = vk_dummy_view(TEXTYPE_2D);
    VkDescriptorImageInfo lit_ii = { lin_s, lit_v, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo shadow_ii = { near_s, views->shadow_view ? views->shadow_view : views->depth_view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet writes[10] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set0, .dstBinding = 9u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &shadow_ii },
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
    };
    vkUpdateDescriptorSets(g_vk.dev, 10u, writes, 0u, NULL);

    const float lbl[4] = { 0.40f, 0.90f, 0.45f, 1.0f };
    RT_GP_MARK(cb, "rt: gi light grid (%ux%u)", g->trace_width, g->trace_height);
    vkq_drain();
    rt_cmd_label_begin(&g->dispatch, cb, "RT: GI 1st-Bounce", lbl);

    if (!g->raw_layout_ready) {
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
            .image = g->raw_image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
        };
        VkDependencyInfo dep = {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1u,
            .pImageMemoryBarriers = &ib,
        };
        RT_BARRIER2(cb, &dep);
        g->raw_layout_ready = true;
    }

    // Finish earlier grid reads and
    // writes before reusing the buffer, including across command submissions.
    VkMemoryBarrier2 reuse = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
    };
    VkDependencyInfo reuse_dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1, .pMemoryBarriers = &reuse };
    RT_BARRIER2(cb, &reuse_dep);
    uint32_t continuous = g->light_history && !views->reset_history &&
                          ubo->flags[0] == g->last_light_frame + 1u;
    vkCmdPushConstants(cb, g->light_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(continuous), &continuous);

    // Pass 1: Extract 16x9 screen-space emissive area lights into light_buf.
    VkDescriptorSet lsets[2] = { set0, g->light_set };
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->light_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->light_layout, 0u, 2u, lsets, 0u, NULL);
    vkCmdDispatch(cb, RT_LIGHT_GRID_X, RT_LIGHT_GRID_Y, 1u);

    VkMemoryBarrier2 lmb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
    };
    VkDependencyInfo ldep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1u,
        .pMemoryBarriers = &lmb,
    };
    RT_BARRIER2(cb, &ldep);

    // Match lights across tiles and compact active IDs once per frame.
    vkCmdDispatch(cb, 1u, 1u, 1u);
    RT_BARRIER2(cb, &ldep);

    // Pass 2: Per-pixel 1st-bounce cosine RTGI + hardware-shadowed additive emissive lights.
    VkDescriptorSet sets[4] = { set0, set1, db.set, g->light_set };
    // Keep repeated visibility queries separate from the register-heavy
    // material shader. Both passes use the same descriptors and raw GI image.
    RT_GP_MARK(cb, "rt: gi local lights (%ux%u)", g->trace_width, g->trace_height);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->local_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->layout, 0u, 4u, sets, 0u, NULL);
    vkCmdDispatch(cb, (g->trace_width + 7u) / 8u, (g->trace_height + 7u) / 8u, 1u);

    RT_BARRIER2(cb, &ldep);
    RT_GP_MARK(cb, "rt: gi 1st-bounce (%ux%u)", g->trace_width, g->trace_height);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->pipe);
    vkCmdDispatch(cb, (g->trace_width + 7u) / 8u, (g->trace_height + 7u) / 8u, 1u);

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
        .image = g->raw_image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
    };
    VkDependencyInfo post_dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1u,
        .pImageMemoryBarriers = &post_ib,
    };
    RT_BARRIER2(cb, &post_dep);

    rt_cmd_label_end(&g->dispatch, cb);
    g->last_light_frame = ubo->flags[0];
    g->light_history = views->lit_view != VK_NULL_HANDLE;
    g->stats.dispatches++;
    return true;
}

VkImage rt_gi_raw_image(const RtGi *g) { return g ? g->raw_image : VK_NULL_HANDLE; }
VkImageView rt_gi_raw_view(const RtGi *g) { return g ? g->raw_view : VK_NULL_HANDLE; }
VkImageView rt_gi_shadow_view(const RtGi *g) { return g ? g->shadow_atrous[1].view : VK_NULL_HANDLE; }
VkFormat rt_gi_raw_format(const RtGi *g) {
    (void)g;
    return VK_FORMAT_R16G16B16A16_SFLOAT;
}
const RtGiStats *rt_gi_stats(const RtGi *g) { return g ? &g->stats : NULL; }
