// Standalone Phase 2 unit & shader compilation test for rt_scene.c, rt_reflect.c, and rt_shaders.h.
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <shaderc/shaderc.h>

#include "vulkan/rt_common.h"
#include "vulkan/rt_reflect.h"
#include "vulkan/rt_scene.h"
#include "vulkan/rt_pbr.h"
#include "vulkan/rt_shaders.h"

// ---- Standalone mock Vulkan / VMA / runtime seam ----

typedef struct VmaAllocator_T *VmaAllocator;
typedef struct VmaAllocation_T *VmaAllocation;
typedef struct VmaAllocationCreateInfo {
    uint32_t flags;
    int usage;
} VmaAllocationCreateInfo;
typedef struct VmaAllocationInfo {
    void *pMappedData;
} VmaAllocationInfo;

typedef struct {
    PFN_vkCmdPipelineBarrier2 barrier2;
} RtTestVkDispatch;

typedef struct {
    VkDevice dev;
    RtTestVkDispatch dispatch;
} RtTestVkG;

typedef struct {
    uint64_t next_id;
    uint64_t next_bda;
    uint32_t live_buffers;
    uint32_t live_images;
    uint32_t live_views;
    uint32_t live_dsls;
    uint32_t live_pools;
    uint32_t live_layouts;
    uint32_t live_pipes;
    uint32_t live_modules;
    uint32_t live_samplers;
    uint32_t drain_calls;
    uint32_t barrier_calls;
    uint32_t dispatch_calls;
    uint32_t update_desc_calls;
    uint32_t last_bind_first_set;
    uint32_t last_bind_count;
    uint32_t last_gx, last_gy, last_gz;
    uint32_t label_begins, label_ends;
    bool fail_next_image;
    bool fail_next_buffer;
} MockState;

typedef struct {
    VkBuffer buf;
    void *ptr;
} MockMapped;

struct TexBackend {
    uint32_t id;
    VkImageView view;
};

static MockState g_mock;
static MockMapped g_mapped[64];
static uint32_t g_mapped_count;

static void mock_reset(void) {
    for (uint32_t i = 0u; i < g_mapped_count; i++) free(g_mapped[i].ptr);
    memset(&g_mock, 0, sizeof(g_mock));
    memset(g_mapped, 0, sizeof(g_mapped));
    g_mapped_count = 0u;
    g_mock.next_id = 100u;
    g_mock.next_bda = 0x100000ull;
}

static VKAPI_ATTR void VKAPI_CALL mock_barrier2(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    (void)cb; (void)dep;
    g_mock.barrier_calls++;
}

static VKAPI_ATTR VkDeviceAddress VKAPI_CALL mock_get_bda(VkDevice dev, const VkBufferDeviceAddressInfo *info) {
    (void)dev;
    return info && info->buffer != VK_NULL_HANDLE ? (0x200000ull + ((uint64_t)(uintptr_t)info->buffer & 0xFFFFull) * 0x100ull) : 0ull;
}

static VKAPI_ATTR void VKAPI_CALL mock_label_begin(VkCommandBuffer cb, const VkDebugUtilsLabelEXT *lbl) {
    (void)cb; (void)lbl;
    g_mock.label_begins++;
}

static VKAPI_ATTR void VKAPI_CALL mock_label_end(VkCommandBuffer cb) {
    (void)cb;
    g_mock.label_ends++;
}

RtTestVkG g_vk = {
    .dev = (VkDevice)(uintptr_t)0xDEADBEEFull,
    .dispatch = { .barrier2 = mock_barrier2 },
};

void vkq_drain(void) { g_mock.drain_calls++; }

VkResult vkm_buffer(const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, int cls,
                    const char *what, VkBuffer *buf, VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)ai; (void)cls; (void)what;
    if (g_mock.fail_next_buffer) {
        g_mock.fail_next_buffer = false;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VkBuffer handle = (VkBuffer)(uintptr_t)(g_mock.next_id++);
    void *ptr = calloc(1u, bi->size > 0u ? (size_t)bi->size : 1u);
    assert(ptr != NULL);
    assert(g_mapped_count < 64u);
    g_mapped[g_mapped_count].buf = handle;
    g_mapped[g_mapped_count].ptr = ptr;
    g_mapped_count++;
    *buf = handle;
    *mem = (VmaAllocation)(uintptr_t)(g_mock.next_id++);
    if (info) {
        memset(info, 0, sizeof(*info));
        info->pMappedData = ptr;
    }
    g_mock.live_buffers++;
    return VK_SUCCESS;
}

static unsigned upload_flushes;
void rt_flush_upload(VmaAllocation mem, VkDeviceSize bytes) {
    assert(mem && bytes);
    ++upload_flushes;
}

void rt_test_destroy_buffer(VkBuffer buf, VmaAllocation mem) {
    (void)mem;
    if (buf == VK_NULL_HANDLE) return;
    for (uint32_t i = 0u; i < g_mapped_count; i++) {
        if (g_mapped[i].buf == buf) {
            free(g_mapped[i].ptr);
            g_mapped[i] = g_mapped[--g_mapped_count];
            break;
        }
    }
    assert(g_mock.live_buffers > 0u);
    g_mock.live_buffers--;
}

void vk_defer_buffer(VkBuffer buf, VmaAllocation mem) {
    rt_test_destroy_buffer(buf, mem);
}

VkResult vkm_image(const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, int cls,
                   const char *what, VkImage *img, VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)ci; (void)ai; (void)cls; (void)what; (void)info;
    if (g_mock.fail_next_image) {
        g_mock.fail_next_image = false;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    *img = (VkImage)(uintptr_t)(g_mock.next_id++);
    *mem = (VmaAllocation)(uintptr_t)(g_mock.next_id++);
    g_mock.live_images++;
    return VK_SUCCESS;
}

void rt_test_destroy_image(VkImage img, VmaAllocation mem) {
    (void)mem;
    if (img == VK_NULL_HANDLE) return;
    assert(g_mock.live_images > 0u);
    g_mock.live_images--;
}

VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name) {
    (void)src; (void)stage; (void)name;
    g_mock.live_modules++;
    return (VkShaderModule)(uintptr_t)(g_mock.next_id++);
}

VkImageView vk_dummy_view(int textype) {
    return (VkImageView)(uintptr_t)(0xD000u + (uint32_t)textype);
}

VkSampler vk_default_sampler(bool linear) {
    return (VkSampler)(uintptr_t)(linear ? 0x5002u : 0x5001u);
}

VkImageView rt_test_tex_view(TexBackend *b) {
    return b ? b->view : VK_NULL_HANDLE;
}

// Stub Vulkan entrypoints used by rt_scene.c & rt_reflect.c.
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *o) {
    (void)d; (void)ci; (void)a; g_mock.live_dsls++; *o = (VkDescriptorSetLayout)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_dsls > 0u); g_mock.live_dsls--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *o) {
    (void)d; (void)ci; (void)a; g_mock.live_pools++; *o = (VkDescriptorPool)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_pools > 0u); g_mock.live_pools--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *sets) {
    (void)d; for (uint32_t i = 0u; i < ai->descriptorSetCount; i++) sets[i] = (VkDescriptorSet)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t wc, const VkWriteDescriptorSet *ws, uint32_t cc, const VkCopyDescriptorSet *cs) {
    (void)d; (void)ws; (void)cc; (void)cs; g_mock.update_desc_calls += wc;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *o) {
    (void)d; (void)ci; (void)a; g_mock.live_samplers++; *o = (VkSampler)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice d, VkSampler h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_samplers > 0u); g_mock.live_samplers--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *o) {
    (void)d; (void)ci; (void)a; g_mock.live_layouts++; *o = (VkPipelineLayout)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_layouts > 0u); g_mock.live_layouts--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *cis, const VkAllocationCallbacks *a, VkPipeline *ps) {
    (void)d; (void)pc; (void)cis; (void)a; for (uint32_t i = 0u; i < n; i++) { g_mock.live_pipes++; ps[i] = (VkPipeline)(uintptr_t)(g_mock.next_id++); } return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d, VkPipeline h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_pipes > 0u); g_mock.live_pipes--; }
}
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d, VkShaderModule h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_modules > 0u); g_mock.live_modules--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *o) {
    (void)d; (void)ci; (void)a; g_mock.live_views++; *o = (VkImageView)(uintptr_t)(g_mock.next_id++); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice d, VkImageView h, const VkAllocationCallbacks *a) {
    (void)d; (void)a; if (h != VK_NULL_HANDLE) { assert(g_mock.live_views > 0u); g_mock.live_views--; }
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    (void)cb; (void)bp; (void)p;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t fs, uint32_t c, const VkDescriptorSet *s, uint32_t dc, const uint32_t *o) {
    (void)cb; (void)bp; (void)l; (void)s; (void)dc; (void)o;
    g_mock.last_bind_first_set = fs;
    g_mock.last_bind_count = c;
}
static uint32_t history_pc[4];
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages,
                                               uint32_t offset, uint32_t size, const void *data) {
    (void)cb; (void)layout;
    assert(stages == VK_SHADER_STAGE_COMPUTE_BIT && offset == 0 && size == 16);
    memcpy(history_pc, data, size);
    const uint32_t *pc = data;
    assert(pc[0] < 12 && pc[1] + pc[2] <= 12);
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t gx, uint32_t gy, uint32_t gz) {
    (void)cb; g_mock.dispatch_calls++; g_mock.last_gx = gx; g_mock.last_gy = gy; g_mock.last_gz = gz;
}

// ---- Tests ----

static void test_ubo_and_math(void) {
    _Static_assert(sizeof(RtSceneUBO) == 944u, "RtSceneUBO must be 944 bytes");
    _Static_assert(offsetof(RtSceneUBO, points) == 416u, "point array must follow the std140 counter slot");
    assert(offsetof(RtSceneUBO, view) % 16u == 0u);
    assert(offsetof(RtSceneUBO, proj) % 16u == 0u);
    assert(offsetof(RtSceneUBO, inv_view_proj) % 16u == 0u);
    assert(offsetof(RtSceneUBO, prev_view_proj) % 16u == 0u);
    assert(offsetof(RtSceneUBO, cam_pos_time) % 16u == 0u);
    assert(offsetof(RtSceneUBO, sun_dir_intensity) % 16u == 0u);
    assert(offsetof(RtSceneUBO, sun_color_ambient) % 16u == 0u);
    assert(offsetof(RtSceneUBO, sky_zenith) % 16u == 0u);
    assert(offsetof(RtSceneUBO, sky_horizon) % 16u == 0u);
    assert(offsetof(RtSceneUBO, sky_ground) % 16u == 0u);
    assert(offsetof(RtSceneUBO, rt_params) % 16u == 0u);
    assert(offsetof(RtSceneUBO, dims) % 16u == 0u);
    assert(offsetof(RtSceneUBO, flags) % 16u == 0u);

    // Roughness fade curve across [cutoff - 0.15, cutoff] = [0.50, 0.65].
    float cutoff = 0.65f, fw = 0.15f;
    assert(fabsf(rt_roughness_fade_weight(0.0f, cutoff, fw) - 1.0f) < 1e-6f);
    assert(fabsf(rt_roughness_fade_weight(0.50f, cutoff, fw) - 1.0f) < 1e-6f);
    assert(fabsf(rt_roughness_fade_weight(0.575f, cutoff, fw) - 0.5f) < 1e-4f);
    assert(fabsf(rt_roughness_fade_weight(0.65f, cutoff, fw) - 0.0f) < 1e-6f);
    assert(fabsf(rt_roughness_fade_weight(0.95f, cutoff, fw) - 0.0f) < 1e-6f);
    float prev = 1.0f;
    for (int i = 0; i <= 15; i++) {
        float r = 0.50f + 0.01f * (float)i;
        float w = rt_roughness_fade_weight(r, cutoff, fw);
        assert(w <= prev + 1e-6f && w >= 0.0f && w <= 1.0f);
        prev = w;
    }

    // Firefly clamp math & NaN/Inf sanitization.
    float hdr[3] = { 24.0f, 12.0f, 0.0f };
    float l0 = rt_luminance_rgb(hdr[0], hdr[1], hdr[2]);
    assert(l0 > 12.0f);
    rt_firefly_clamp_rgb(hdr, 12.0f);
    float l1 = rt_luminance_rgb(hdr[0], hdr[1], hdr[2]);
    assert(fabsf(l1 - 12.0f) < 1e-4f);
    assert(fabsf(hdr[0] / hdr[1] - 2.0f) < 1e-4f); // preserves ratio

    float bad[3] = { NAN, INFINITY, -5.0f };
    rt_firefly_clamp_rgb(bad, 12.0f);
    assert(bad[0] == 0.0f && bad[1] == 0.0f && bad[2] == 0.0f);

    float neg[3] = { -1.0f, 2.0f, -3.0f };
    rt_firefly_clamp_rgb(neg, 12.0f);
    assert(neg[0] == 0.0f && neg[1] == 2.0f && neg[2] == 0.0f);

    printf("[PASS] ubo layout, roughness fade, firefly clamp\n");
}

static void test_bindless_and_scene_upload(void) {
    mock_reset();
    RtDeviceCaps caps = {
        .supported = true,
        .buffer_device_address = true,
        .descriptor_indexing = true,
        .scalar_block_layout = true,
        .debug_labels = true,
        .min_scratch_alignment = 256u,
        .max_bindless_textures = 4u, // tiny cap to test saturation
    };
    RtDispatch disp = {
        .get_buf_address = mock_get_bda,
        .cmd_begin_label = mock_label_begin,
        .cmd_end_label = mock_label_end,
    };
    RtScene *s = rt_scene_create();
    assert(s != NULL);
    assert(rt_scene_init(s, &caps, &disp, NULL));
    assert(g_mock.live_buffers == 0u); // lazy buffers: zero GPU allocs while RT is off
    assert(rt_scene_stats(s)->bindless_capacity == 4u);

    TexBackend t1 = { .id = 1u, .view = (VkImageView)(uintptr_t)0xA001u };
    TexBackend t2 = { .id = 2u, .view = (VkImageView)(uintptr_t)0xA002u };
    TexBackend t3 = { .id = 3u, .view = (VkImageView)(uintptr_t)0xA003u };
    TexBackend t4 = { .id = 4u, .view = (VkImageView)(uintptr_t)0xA004u };

    rt_scene_begin_frame(s);
    assert(rt_scene_register_texture(s, NULL) == 0u);
    uint32_t s1 = rt_scene_register_texture(s, &t1);
    uint32_t s1_dup = rt_scene_register_texture(s, &t1);
    uint32_t s2 = rt_scene_register_texture(s, &t2);
    uint32_t s3 = rt_scene_register_texture(s, &t3);
    uint32_t s4_sat = rt_scene_register_texture(s, &t4);
    assert(s1 == 1u && s1_dup == 1u);
    assert(s2 == 2u && s3 == 3u);
    assert(s4_sat == 0u); // saturated -> fallback white slot 0
    assert(rt_scene_stats(s)->tex_dedup_hits == 1u);

    // Invalidate t2 and verify slot 2 clears and is reused by t4.
    rt_scene_texture_gone(s, &t2);
    assert(rt_scene_bindless_slot_tex(s, s2) == NULL);
    assert(rt_scene_stats(s)->tex_invalidations == 1u);
    uint32_t s4_reused = rt_scene_register_texture(s, &t4);
    assert(s4_reused == s2);

    RtSceneInstanceInput inst = {
        .vb_bda = 0x500000ull,
        .ib_bda = 0x600000ull,
        .vertex_stride = 32u,
        .pos_offset = 0u,
        .normal_offset = 12u,
        .uv_offset = 24u,
        .index_type = VK_INDEX_TYPE_UINT16,
        .is_opaque = true,
        .has_normal = true,
        .has_uv = true,
        .albedo_tex = &t1,
        .material_tex = &t3,
        .albedo_format = VK_FORMAT_BC7_SRGB_BLOCK,
        .material_format = VK_FORMAT_BC5_SNORM_BLOCK,
        .base_color = { 0.8f, 0.7f, 0.6f, 1.0f },
        .roughness = 0.25f,
        .metallic = 0.9f,
        .emissive_scale = 2.0f,
    };
    int32_t id = rt_scene_register_instance(s, &inst);
    assert(id == 0);
    uint32_t count = 0u;
    const RtInstanceMeta *metas = rt_scene_metas(s, &count);
    assert(count == 1u && metas != NULL);
    assert(metas[0].albedo_tex_idx == s1);
    assert(metas[0].material_tex_idx == s3);
    assert(!rt_sample_is_linear(VK_FORMAT_BC7_UNORM_BLOCK));
    assert(rt_sample_is_linear(VK_FORMAT_R16G16B16A16_SFLOAT));
    const uint32_t mapped = RT_META_FLAG_LINEAR | RT_META_FLAG_BC5 | RT_META_FLAG_SIGNED;
    assert((metas[0].index_type_flags & mapped) == mapped);
    assert((metas[0].index_type_flags & RT_META_INDEX_MASK) == RT_META_INDEX_U16);
    assert((metas[0].index_type_flags & (RT_META_FLAG_HAS_NORMAL | RT_META_FLAG_HAS_UV | RT_META_FLAG_OPAQUE)) ==
           (RT_META_FLAG_HAS_NORMAL | RT_META_FLAG_HAS_UV | RT_META_FLAG_OPAQUE));

    RtSceneFrameParams fp;
    memset(&fp, 0, sizeof(fp));
    fp.cam_pos[0] = NAN; fp.cam_pos[1] = 2.0f; fp.cam_pos[2] = 3.0f;
    fp.sun_dir[0] = 3.0f; fp.sun_dir[1] = 4.0f; fp.sun_dir[2] = 0.0f; fp.sun_dir[3] = 2.5f;
    fp.sun_color[0] = 1.0f; fp.sun_color[1] = 0.95f; fp.sun_color[2] = 0.9f; fp.sun_color[3] = 0.2f;
    fp.full_width = 1921u; fp.full_height = 1081u;
    rt_reflect_calc_dims(fp.full_width, fp.full_height, true, &fp.trace_width, &fp.trace_height);
    assert(fp.trace_width == 961u && fp.trace_height == 541u);
    fp.half_res = true;
    fp.depth_minus_one = true;
    fp.ddgi_enabled = true;
    fp.roughness_cutoff = 0.65f;
    fp.firefly_clamp = 12.0f;
    fp.has_lit = true;
    fp.frame_index = 7u;
    fp.debug_view = DEBUG_RT_REFLECTIONS_RAW;
    unsigned before_upload = upload_flushes;
    assert(rt_scene_upload(s, &fp));
    assert(upload_flushes == before_upload + 2); // scene uniform and instance metadata

    const RtSceneUBO *u = rt_scene_ubo(s);
    assert(u != NULL);
    assert(u->cam_pos_time[0] == 0.0f && u->cam_pos_time[1] == 2.0f);
    assert(fabsf(u->sun_dir_intensity[0] - 0.6f) < 1e-5f);
    assert(fabsf(u->sun_dir_intensity[1] - 0.8f) < 1e-5f);
    assert(u->dims[0] == 1921u && u->dims[2] == 961u);
    assert((u->flags[1] & (RT_SCENE_FLAG_DM1 | RT_SCENE_FLAG_DDGI | RT_SCENE_FLAG_HALF_RES)) ==
           (RT_SCENE_FLAG_DM1 | RT_SCENE_FLAG_DDGI | RT_SCENE_FLAG_HALF_RES));
    assert(u->flags[2] == 1u);

    // Smoke-test raw hit-radiance pass recording (full-res dispatch, 3 descriptor sets).
    rt_scene_transition_bindless(s, (VkCommandBuffer)(uintptr_t)0xC001u);
    RtScenePassViews views = {
        .depth_view = (VkImageView)(uintptr_t)0xB001u,
        .normal_view = (VkImageView)(uintptr_t)0xB002u,
        .material_etc_view = (VkImageView)(uintptr_t)0xB003u,
        .out_view = (VkImageView)(uintptr_t)0xB004u,
    };
    assert(rt_scene_record_raw_radiance(s, (VkCommandBuffer)(uintptr_t)0xC001u,
                                        (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &views));
    assert(g_mock.dispatch_calls == 1u);
    assert(g_mock.last_bind_first_set == 0u && g_mock.last_bind_count == 3u);
    assert(g_mock.last_gx == (1921u + 7u) / 8u && g_mock.last_gy == (1081u + 7u) / 8u);
    assert(g_mock.label_begins == 1u && g_mock.label_ends == 1u);

    // Smoke-test RtReflect resize, OOM fallback, and record.
    RtConfig cfg;
    rt_config_defaults(&cfg);
    cfg.rt_reflections = true;
    cfg.half_res = true;
    RtReflect *r = rt_reflect_create();
    assert(r != NULL && rt_reflect_init(r, &caps, &disp, &cfg));
    assert(rt_reflect_raw_format(r) == VK_FORMAT_R16G16B16A16_SFLOAT);

    // OOM on optional image must fail gracefully without crashing or leaking.
    g_mock.fail_next_image = true;
    assert(!rt_reflect_resize(r, 1280u, 720u, true));
    assert(rt_reflect_raw_image(r) == VK_NULL_HANDLE);

    RtReflectViews rviews = {
        .depth_view = views.depth_view,
        .normal_view = views.normal_view,
        .material_etc_view = views.material_etc_view,
    };
    assert(rt_reflect_record(r, (VkCommandBuffer)(uintptr_t)0xC001u, s,
                             (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &rviews, &cfg));
    assert(rt_reflect_stats(r)->trace_width == 961u && rt_reflect_stats(r)->trace_height == 541u);
    assert(rt_reflect_stats(r)->dispatches == 1u);
    assert(g_mock.barrier_calls >= 2u); // UNDEFINED->GENERAL + post-write barrier

    assert(history_pc[1] == 0 && history_pc[2] == 1);
    for (unsigned i = 1; i <= 180; ++i) {
        ++fp.frame_index;
        assert(rt_scene_upload(s, &fp));
        assert(rt_reflect_record(r, (VkCommandBuffer)(uintptr_t)0xC001u, s,
                                 (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &rviews, &cfg));
        assert(history_pc[2] == (i % 15 == 0));
    }
    assert(history_pc[0] == 0 && history_pc[1] == 11);
    fp.cam_pos[0] = 100.0f;
    ++fp.frame_index;
    assert(rt_scene_upload(s, &fp));
    assert(rt_reflect_record(r, (VkCommandBuffer)(uintptr_t)0xC001u, s,
                             (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &rviews, &cfg));
    assert(history_pc[1] == 0 && history_pc[2] == 1);

    // Toggle to full-res triggers resize.
    assert(rt_reflect_resize(r, 1280u, 720u, false));
    assert(rt_reflect_stats(r)->trace_width == 1280u && rt_reflect_stats(r)->trace_height == 720u);
    assert(rt_reflect_stats(r)->resizes == 2u);

    // Denoised reflection debug view must still trigger reflection trace even when rt_reflections=false.
    cfg.rt_reflections = false;
    cfg.debug_view = DEBUG_RT_REFLECTIONS_DENOISED;
    assert(rt_reflect_record(r, (VkCommandBuffer)(uintptr_t)0xC001u, s,
                             (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &rviews, &cfg));
    assert(g_mock.last_bind_first_set == 0u && g_mock.last_bind_count == 4u);

    // Disabled config skips dispatch cleanly.
    cfg.rt_reflections = false;
    cfg.debug_view = DEBUG_RT_OFF;
    assert(!rt_reflect_record(r, (VkCommandBuffer)(uintptr_t)0xC001u, s,
                              (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &rviews, &cfg));

    // A non-opaque draw carries the comparison and half reference above the original flags.
    inst.is_opaque = false;
    inst.surface.maps[RT_OPACITY] = &t3;
    inst.surface.channels[RT_OPACITY] = 2;
    inst.alpha_func = 7;
    inst.alpha_ref = 0x3800;
    inst.material_format = VK_FORMAT_BC5_UNORM_BLOCK;
    int32_t cutout = rt_scene_register_instance(s, &inst);
    assert(cutout >= 0);
    metas = rt_scene_metas(s, &count);
    assert(metas[cutout].maps[RT_OPACITY] == (s3 | (2u << 30)));
    uint32_t flags = metas[cutout].index_type_flags;
    assert((flags >> 16) == 0x3800 && ((flags >> 8) & 15u) == 7u);
    assert((flags & (RT_META_FLAG_SIGNED | RT_META_FLAG_OPAQUE)) == 0);
    assert((flags & RT_META_FLAG_BC5) != 0);

    // A depth-only mask can borrow RGB only from an independently bound color texture.
    inst.albedo_tex = NULL;
    inst.material_tex = NULL;
    inst.surface.known = RT_DEPTH_MASK;
    inst.surface.channels[RT_OPACITY] = 3;
    int32_t unmatched = rt_scene_register_instance(s, &inst);
    inst.surface.maps[RT_OPACITY] = &t1;
    int32_t matched = rt_scene_register_instance(s, &inst);
    assert(unmatched >= 0 && matched >= 0 && rt_scene_upload(s, &fp));
    assert(!metas[unmatched].albedo_tex_idx && metas[matched].albedo_tex_idx == s1);
    assert(metas[matched].index_type_flags & RT_META_FLAG_LINEAR);

    // A red mask needs a unique color draw with the same geometry key.
    inst.surface.channels[RT_OPACITY] = 0;
    inst.surface.maps[RT_OPACITY] = &t3;
    inst.surface.draw_key = 123;
    int32_t paired = rt_scene_register_instance(s, &inst);
    inst.surface.draw_key = 124;
    int32_t ambiguous = rt_scene_register_instance(s, &inst);
    inst.surface.known = 0;
    inst.albedo_tex = &t1;
    assert(rt_scene_register_instance(s, &inst) >= 0);
    inst.albedo_tex = &t4;
    assert(rt_scene_register_instance(s, &inst) >= 0);
    inst.surface.draw_key = 123;
    inst.surface.known = RT_HAS_METAL;
    inst.surface.maps[RT_SMOOTH] = &t3;
    inst.surface.channels[RT_SMOOTH] = 1;
    assert(rt_scene_register_instance(s, &inst) >= 0);
    assert(paired >= 0 && ambiguous >= 0 && rt_scene_upload(s, &fp));
    assert(metas[paired].albedo_tex_idx == s4_reused && !metas[ambiguous].albedo_tex_idx);
    assert(metas[paired].maps[RT_OPACITY] == s3);
    assert((metas[paired].known & RT_HAS_METAL) && metas[paired].maps[RT_SMOOTH] == (s3 | (1u<<30)));
    assert(!(metas[ambiguous].known & RT_HAS_METAL));
    // Same albedo with conflicting properties cannot supply a different mesh.
    inst.surface = (RtSurfaceInputs){.known = RT_DEPTH_MASK};
    inst.surface.maps[RT_OPACITY] = &t4;
    inst.surface.channels[RT_OPACITY] = 3;
    inst.albedo_tex = NULL;
    int32_t conflict = rt_scene_register_instance(s, &inst);
    assert(conflict >= 0 && rt_scene_upload(s, &fp));
    assert(metas[conflict].albedo_tex_idx == s4_reused && !metas[conflict].maps[RT_SMOOTH]);
    inst.surface = (RtSurfaceInputs){0};
    inst.albedo_tex = &t1;
    inst.surface.layer.property = 2;
    inst.surface.maps[RT_PROP0] = &t4;
    int32_t scaled = rt_scene_register_instance(s, &inst);
    assert(scaled >= 0 && metas[scaled].layer.property == 2);

    // Reusing the slot of a lost layer must not sample a different material.
    inst.surface = (RtSurfaceInputs){0};
    inst.albedo_tex = &t1;
    inst.surface.layer.mode = RT_LAYER_SUM;
    inst.surface.maps[RT_DETAIL] = &t4;
    int32_t layered = rt_scene_register_instance(s, &inst);
    assert(layered >= 0 && metas[layered].layer.mode == RT_LAYER_SUM);
    rt_scene_texture_gone(s, &t4);
    assert(rt_scene_register_texture(s, &t2) == s4_reused);
    assert(metas[scaled].albedo_tex_idx == s1 && !metas[scaled].layer.property && !metas[scaled].maps[RT_PROP0]);
    assert(!metas[layered].albedo_tex_idx && !metas[layered].layer.mode && !metas[layered].maps[RT_DETAIL]);

    // Holes must be recycled in slot order even when removed in reverse order.
    rt_scene_texture_gone(s, &t3);
    rt_scene_texture_gone(s, &t1);
    assert(rt_scene_register_texture(s, &t2) == s2);
    assert(rt_scene_register_texture(s, &t4) == s1);
    assert(rt_scene_register_texture(s, &t1) == s3);
    rt_scene_begin_frame(s);
    assert(rt_scene_register_texture(s, &t1) == 1u);
    // Distinct volume views share the texture lifetime table. A recycled
    // slot must never point a previously captured hit at a new volume.
    inst.surface = (RtSurfaceInputs){.known = RT_VOLUME_COLOR};
    inst.albedo_tex = &t1;
    inst.material_tex = NULL;
    int32_t volume = rt_scene_register_instance(s, &inst);
    assert(volume >= 0 && metas[volume].albedo_tex_idx == 1 && metas[volume].layer.second[1] == 0);
    inst.albedo_tex = &t2;
    int32_t volume2 = rt_scene_register_instance(s, &inst);
    assert(volume2 >= 0 && metas[volume2].layer.second[1] == 1);
    rt_scene_texture_gone(s, &t1);
    assert(!metas[volume].albedo_tex_idx && metas[volume2].albedo_tex_idx == 2);
    inst.albedo_tex = &t3;
    int32_t volume3 = rt_scene_register_instance(s, &inst);
    assert(volume3 >= 0 && metas[volume3].layer.second[1] == 0);
    assert(rt_scene_upload(s, &fp));
    rt_scene_reset(s);
    assert(rt_scene_register_texture(s, &t2) == 1u);
    assert(rt_scene_register_texture(s, &t1) == 2u);

    rt_reflect_free(r);
    rt_scene_free(s);
    assert(g_mock.live_buffers == 0u);
    assert(g_mock.live_images == 0u);
    assert(g_mock.live_views == 0u);
    assert(g_mock.live_dsls == 0u);
    assert(g_mock.live_pools == 0u);
    assert(g_mock.live_layouts == 0u);
    assert(g_mock.live_pipes == 0u);
    assert(g_mock.live_modules == 0u);
    assert(g_mock.live_samplers == 0u);
    printf("[PASS] bindless dedup/invalidation, scene upload, reflect resize/OOM/dispatch, zero leaks\n");
}

static void compile_shader_target(shaderc_compiler_t compiler, RtShaderId id,
                                  shaderc_env_version vk_ver, shaderc_spirv_version spv_ver,
                                  const char *label) {
    char src[RT_HIT_SHADER_CAPACITY];
    assert(rt_shader_source(id, src, sizeof(src)));
    const char *name = rt_shader_name(id);
    shaderc_compile_options_t opts = shaderc_compile_options_initialize();
    assert(opts != NULL);
    shaderc_compile_options_set_target_env(opts, shaderc_target_env_vulkan, (uint32_t)vk_ver);
    shaderc_compile_options_set_target_spirv(opts, spv_ver);
    shaderc_compile_options_set_optimization_level(opts, shaderc_optimization_level_performance);
    shaderc_compile_options_set_warnings_as_errors(opts);

    shaderc_compilation_result_t res = shaderc_compile_into_spv(
        compiler, src, strlen(src), shaderc_compute_shader, name, "main", opts);
    assert(res != NULL);
    if (shaderc_result_get_compilation_status(res) != shaderc_compilation_status_success) {
        fprintf(stderr, "SHADER FAIL %s (%s): %s\n",
                name, label, shaderc_result_get_error_message(res));
        exit(1);
    }
    assert(shaderc_result_get_num_warnings(res) == 0u);
    assert(shaderc_result_get_length(res) > 0u);
    shaderc_result_release(res);
    shaderc_compile_options_release(opts);
}

static void test_shader_compilation(void) {
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    assert(compiler != NULL);
    const RtShaderId ids[] = {
        RT_SHD_DIAG_TRAVERSAL,
        RT_SHD_RAW_HIT_RADIANCE,
        RT_SHD_RT_REFLECTIONS,
        RT_SHD_WATER_REFRACT,
    };
    for (size_t i = 0u; i < sizeof(ids) / sizeof(ids[0]); i++) {
        compile_shader_target(compiler, ids[i],
                              shaderc_env_version_vulkan_1_2, shaderc_spirv_version_1_5, "VK1.2/SPV1.5");
        compile_shader_target(compiler, ids[i],
                              shaderc_env_version_vulkan_1_3, shaderc_spirv_version_1_6, "VK1.3/SPV1.6");
    }
    shaderc_compiler_release(compiler);
    printf("[PASS] shaders (DIAG_TRAVERSAL, RAW_HIT_RADIANCE, RT_REFLECTIONS) compiled SPV 1.5 & 1.6\n");
}

static void test_material_plan(void) {
    // Slot 0 is a red-channel opacity mask, 2 is normal, 5 is color and 7 supplies smoothness.
    const char shader[] =
        "void main() {\n"
        "  { vec4 t = texture(t0, vec2(as_f(r1), as_f(r2)));\n"
        "    r4 = as_u(t[0]);\n"
        "  }\n"
        "  { bool cmp = (as_f(r4) <= as_f(cb4[2][1])); bool pp = true;\n"
        "    p0 = cmp && pp;\n"
        "  }\n"
        "  if (p0) {\n    discard;\n  }\n"
        "  { vec4 t = texture(t2, vec2(as_f(r1), as_f(r2)));\n"
        "    r8 = as_u(t[0]);\n    r9 = as_u(t[1]);\n  }\n"
        "  { vec4 t = texture(t5, vec2(as_f(r1), as_f(r2)));\n"
        "    r0 = as_u(t[0]);\n    r1 = as_u(t[1]);\n    r2 = as_u(t[2]);\n  }\n"
        "  r1 = as_u((as_f(r1) * as_f(r19)));\n"
        "  { vec4 t = texture(t7, vec2(as_f(r1), as_f(r2)));\n"
        "    r19 = as_u(t[2]);\n  }\n"
        "  r4 = cb4[0][2];\n  r5 = r19;\n"
        "  c0[0] = as_f(r0);\n  c0[1] = as_f(r1);\n  c0[2] = as_f(r2);\n"
        "  c1[0] = as_f(r4);\n  c1[1] = as_f(r5);\n  c1[3] = as_f(r7);\n"
        "  c2[0] = as_f(r8);\n  c2[1] = as_f(r9);\n}\n";
    RtMaterialPlan p = rt_material_plan(shader);
    assert(p.gbuffer && p.albedo == 6 && p.normal == 3);
    assert(p.smooth.kind == RT_SRC_SAMPLE && p.smooth.bits == 8 && p.smooth.channel == 2);
    assert(p.opacity.bits == 1 && p.opacity.channel == 0);
    char inverted[sizeof shader + 1];
    const char *predicate = strstr(shader, "if (p0)");
    snprintf(inverted, sizeof inverted, "%.*sif (!p0)%s", (int)(predicate - shader), shader, predicate + 7);
    assert(!rt_material_plan(inverted).opacity.kind);
    float cb4[10] = {[2]=0.75f,[9]=0.3f}, f;
    assert(rt_material_float(p.metal,NULL,0,cb4,sizeof cb4,&f) && f==0.75f);
    assert(rt_material_float(p.threshold,NULL,0,cb4,sizeof cb4,&f) && f==0.3f);
    assert(!rt_material_float(p.threshold,NULL,0,cb4,sizeof cb4-1,&f));
    cb4[2]=NAN;
    assert(!rt_material_float(p.metal,NULL,0,cb4,sizeof cb4,&f));
    assert(!rt_material_plan(NULL).gbuffer);
    assert(!rt_material_plan("void main() {\n  r4 = cb4[0][2];\n}\n").metal.kind);
    RtMaterialReg regs[256] = {0};
    regs[2] = rt_material_rhs("as_u(t[0]);",regs,3);
    regs[5] = rt_material_rhs("as_u(t[0]);",regs,8);
    RtMaterialReg blend = rt_material_rhs("as_u((as_f(r2) * as_f(r5)));",regs,0);
    assert(!blend.direct.kind && !rt_unique_sample(&blend).kind);
    // Scheduled instructions between predicate write and discard, p1 predicate, and cb5/< prepass discard.
    const char sched_sh[] =
        "void main() {\n"
        "  { vec4 t = texture(t0, vec2(as_f(r1), as_f(r2)));\n"
        "    r3 = as_u(t[0]);\n  }\n"
        "  { bool cmp = (as_f(r3) < as_f(cb5[0][0])); bool pp = true;\n"
        "    p1 = cmp && pp;\n  }\n"
        "  r0 = as_u(v2[2] * gl_FragCoord.w * as_f(r4));\n"
        "  if (p1) {\n    discard;\n  }\n}\n";
    RtMaterialPlan sp = rt_material_plan(sched_sh);
    assert(sp.opacity.kind == RT_SRC_SAMPLE && sp.opacity.bits == 1 && sp.opacity.channel == 0);
    assert(sp.opacity_lt && sp.threshold.kind == RT_SRC_CB && sp.threshold.buffer == 5);
    float cb5[4] = {0.42f};
    assert(rt_material_float_cb(sp.threshold, NULL, 0, NULL, 0, NULL, 0, cb5, sizeof cb5, &f) && fabsf(f - 0.42f) < 1e-6f);
    // Multi-line early-exit depth prepass discard (XCDE grass/flower prepass fs=705ab908a79a2f68).
    const char grass_pre[] =
        "void main() {\n"
        "  do {\n"
        "    { vec4 t = texture(t0, vec2(as_f(r0), as_f(r1)));\n"
        "      r0 = as_u(t[0]);\n"
        "    }\n"
        "    { bool cmp = (as_f(r0) <= as_f(cb5[0][0])); bool pp = true;\n"
        "      p0 = cmp && pp;\n"
        "    }\n"
        "  if (!p0) {\n"
        "    break;\n"
        "  }\n"
        "    discard;\n"
        "    break;\n"
        "  } while (false);\n"
        "}\n";
    RtMaterialPlan gp = rt_material_plan(grass_pre);
    assert(gp.opacity.kind == RT_SRC_SAMPLE && gp.opacity.bits == 1 && gp.opacity.channel == 0);
    assert(!gp.opacity_lt && gp.threshold.kind == RT_SRC_CB && gp.threshold.buffer == 5);
}

static void test_reflection_inputs(void) {
    float rows[132];
    for (unsigned i = 0; i < 132; ++i) rows[i] = (float)i;
    RtCbView cb = {rows, sizeof rows}, missing = {0};
    RtDrawCapture d = {.vertex_stride = 20};
    assert(!rt_vertex_paint(0, 0x4cf5d7a642644bceull, cb, cb, &d));
    assert(!rt_vertex_paint(0x463da3c66d0b578dull, 0x4cf5d7a642644bceull, cb, missing, &d));
    assert(!d.surface.known);
    assert(rt_vertex_paint(0x463da3c66d0b578dull, 0x4cf5d7a642644bceull, missing, cb, &d));
    assert(d.surface.known == RT_VERTEX_PAINT && d.surface.layer.params[0] == 8 && d.surface.layer.params[3] == 4);
    d = (RtDrawCapture){.vertex_stride = 24};
    assert(rt_vertex_paint(0xbf23600d0aa17715ull, 0xb998572b9d522e7bull, cb, missing, &d));
    assert(d.surface.layer.params[2] == 6 && d.surface.layer.params[3] == 0);
    assert(!rt_reflected_water(0x199b40ba9b3b4335ull, 0x731109702d563253ull, cb, &d));
    d = (RtDrawCapture){.vertex_stride = 32};
    assert(rt_reflected_water(0x199b40ba9b3b4335ull, 0x731109702d563253ull, cb, &d));
    assert((d.surface.known & (RT_WATER_TINT | RT_REFLECTED_WATER)) == RT_REFLECTED_WATER);
    d = (RtDrawCapture){.vertex_stride = 44};
    uint64_t vs = 0x357f5f7749c38810ull, fs = 0x98ce9a8e4681af00ull;
    assert(!rt_reflected_water(vs, fs, (RtCbView){rows, sizeof rows - 4}, &d));
    assert(!d.surface.known && rt_reflected_water(vs, fs, cb, &d));
    assert(d.surface.layer.params[0] == 72 && d.surface.layer.scales[0] == 88);
    assert(d.surface.layer.plane[2] == 102 && d.surface.layer.gray == 131);
    assert(rt_reflected_water(vs, 0x5310092efc171134ull, cb, &d));
    assert(d.surface.layer.params[0] == 68 && d.surface.layer.gray == 127);
    d = (RtDrawCapture){.vertex_stride = 32};
    assert(!rt_vertex_paint(0xc653a6fffb8c1532ull, 0x6db81251f703ab5bull, missing, cb, &d));
    d.paint_vb = (VkBuffer)(uintptr_t)1;
    assert(rt_vertex_paint(0xc653a6fffb8c1532ull, 0x6db81251f703ab5bull, missing, cb, &d));
    assert(d.surface.layer.params[3] == 5 && d.surface.known == RT_VERTEX_PAINT);
    d = (RtDrawCapture){.vertex_stride = 32};
    rows[9] = 1.0f;
    assert(rt_vertex_paint(0xe864e50bfe0a87a9ull, 0x457964060640b867ull, missing, cb, &d));
    assert(fabsf(d.surface.layer.params[0] - 16.81f) < 1e-4f);
    assert(d.surface.layer.params[3] == 0);
    assert(rt_auxiliary_pass(0xc648ca0620a78aceull, 0, 3));
    assert(!rt_auxiliary_pass(0xc648ca0620a78aceull, 0, 6));
    assert(!rt_auxiliary_pass(vs, fs, 3));
    assert(rt_auxiliary_pass(0xc5308281736d7257ull, 0x66b755258a8f8072ull, 36));
    assert(!rt_auxiliary_pass(0xc5308281736d7257ull, fs, 36));
}

static void test_material_layers(void) {
    float data[91] = {[0]=2, [1]=3, [10]=1, [11]=4, [89]=1, [90]=2};
    RtCbView cb = {data, sizeof data}, missing = {0};
    uint64_t vs = 0xdb75688f5366d5e7ull, fs = 0x93f9e4adf7d7c78bull;
    RtLayerBindings b = rt_layer_bindings(vs, fs, 32, cb, cb, cb, cb);
    assert(b.layer.mode == RT_LAYER_HEIGHT && b.base == 4 && b.detail == 5);
    assert(b.layer.uv_scale[0] == 8 && b.layer.uv_scale[1] == 12);
    assert(b.layer.plane[2] == 2 && b.layer.plane[3] == 6);
    assert(!rt_layer_bindings(vs, fs, 44, cb, cb, cb, cb).layer.mode);
    assert(!rt_layer_bindings(vs, fs, 32, missing, cb, cb, cb).layer.mode);
    assert(!rt_layer_bindings(vs, 0, 32, cb, cb, cb, cb).layer.mode);
    RtLayerBindings terrain = rt_layer_bindings(0x6128849e7354c9e9ull, 0x9fa0b63106b0c267ull, 44, cb, cb, cb, cb);
    assert(terrain.layer.mode == RT_LAYER_HEIGHT_MASK && terrain.base == 10 && terrain.detail == 11);
    assert(terrain.extra[0] == 5 && terrain.extra[1] == 6 && terrain.extra[2] == 8 && terrain.mask == 3);
    RtCbView short_cb = {data, 35 * sizeof(float)};
    assert(!rt_layer_bindings(0x6128849e7354c9e9ull, 0x9fa0b63106b0c267ull, 44, cb, cb, cb, short_cb).layer.mode);
    RtLayerBindings factory = rt_layer_bindings(0x81f21a44551a93aaull, 0x1e0da936056c7f11ull, 32, cb, cb, cb, cb);
    assert(factory.layer.mode == RT_LAYER_OVERLAYS && factory.mask == 5 && factory.extra[1] == 11);
    assert(factory.layer.scales[4] == 1 && factory.layer.scales[5] == 4);
    RtLayerBindings multi = rt_layer_bindings(0xd7627a32d6b44ec3ull, 0xd4a4b63fd76e837eull, 76, cb, cb, cb, cb);
    assert(multi.layer.mode == RT_LAYER_MULTI_UV && multi.extra[5] == 21);
    RtLayerBindings tiled = rt_layer_bindings(0x9e80671102c5356cull, 0x4eafa65203f8e369ull, 44, cb, cb, cb, cb);
    assert(tiled.layer.mode == RT_LAYER_HEIGHT_TILED && tiled.layer.plane[3] == 6);
    RtPropertyPlan plan = rt_property_plan(0xd4a4b63fd76e837eull, multi.layer.mode, cb);
    assert(plan.kind == 1 && plan.texture[0] == 11 && plan.texture[1] == 18 && plan.texture[2] == 23);
    assert(plan.value[0] == 3 && plan.value[2] == 2);
    assert(!rt_property_plan(0xd4a4b63fd76e837eull, RT_LAYER_LIGHTEN, cb).kind);
    assert(!rt_property_plan(0xd4a4b63fd76e837eull, multi.layer.mode, missing).kind);
    plan = rt_property_plan(0x5f3c58c8c0579890ull, 0, cb);
    assert(plan.kind == 2 && plan.texture[0] == 3 && plan.value[0] == 3 && plan.value[1] == 2);
    RtDrawCapture water = {0};
    data[53] = 0.42f;
    data[67] = 1.5f;
    assert(!rt_water_inputs(short_cb, &water) && !water.surface.known);
    assert(rt_water_inputs(cb, &water) && water.metallic == data[53] && water.roughness == 0);
    assert(water.surface.layer.pbr[4] == 1.5f && water.surface.known == (RT_WATER_TINT|RT_HAS_METAL|RT_HAS_SMOOTH));
    data[20] = NAN;
    assert(!rt_property_plan(0xd4a4b63fd76e837eull, multi.layer.mode, cb).kind);
    data[90] = NAN;
    assert(!rt_layer_bindings(vs, fs, 32, cb, cb, cb, cb).layer.mode);
}

int main(void) {
    test_reflection_inputs();
    test_material_layers();
    test_material_plan();
    test_ubo_and_math();
    test_bindless_and_scene_upload();
    test_shader_compilation();
    printf("ALL PHASE 2 RT REFLECT TESTS PASSED\n");
    return 0;
}
