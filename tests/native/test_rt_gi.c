// Standalone Phase 3 unit & shader compilation test for rt_ddgi.c, rt_gi.c, and rt_shaders.h.
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <shaderc/shaderc.h>

#include "vulkan/rt_common.h"
#include "vulkan/rt_lights.h"
#include "vulkan/rt_ddgi.h"
#include "vulkan/rt_gi.h"
#include "vulkan/rt_scene.h"
#include "vulkan/rt_shaders.h"

// ---- Standalone mock Vulkan / VMA / RtScene seam ----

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
    uint32_t dispatch_calls, single_group_calls;
    uint32_t update_desc_calls;
    uint32_t label_begins, label_ends;
    uint32_t fail_image_countdown;
    uint32_t fail_buffer_countdown;
    bool fail_next_image;
    bool fail_next_buffer;
} MockState;

typedef struct {
    VkBuffer buf;
    void *ptr;
} MockMapped;

static MockState g_mock;
static MockMapped g_mapped[64];
static uint32_t g_mapped_count;

static void mock_reset(void) {
    for (uint32_t i = 0u; i < g_mapped_count; i++) free(g_mapped[i].ptr);
    memset(&g_mock, 0, sizeof(g_mock));
    memset(g_mapped, 0, sizeof(g_mapped));
    g_mapped_count = 0u;
    g_mock.next_id = 100u;
}

static VKAPI_ATTR void VKAPI_CALL mock_barrier2(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    (void)cb; (void)dep;
    g_mock.barrier_calls++;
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
    if (what && strcmp(what, "rt_gi_lights") == 0) {
        // Two 16x9 arrays of vec4 pairs, daylight, count, squared light ranges, plus 64-entry persistent world-space cache.
        assert(bi->size == 2u * 144u * 32u + (2u + 144u) * 4u + 64u * 64u);
    }
    if (g_mock.fail_next_buffer) {
        g_mock.fail_next_buffer = false;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (g_mock.fail_buffer_countdown > 0u) {
        if (--g_mock.fail_buffer_countdown == 0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VkBuffer handle = (VkBuffer)(uintptr_t)(g_mock.next_id++);
    void *ptr = calloc(1u, bi->size > 0u && bi->size <= 1024u * 1024u ? (size_t)bi->size : 1u);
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

VkResult vkm_image(const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *ai, int cls,
                   const char *what, VkImage *img, VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)ci; (void)ai; (void)cls; (void)what; (void)info;
    if (g_mock.fail_next_image) {
        g_mock.fail_next_image = false;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (g_mock.fail_image_countdown > 0u) {
        if (--g_mock.fail_image_countdown == 0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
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

// Lightweight RtScene stubs (test_rt_gi links only rt_ddgi.c & rt_gi.c).
static RtSceneUBO g_fake_ubo;
bool rt_scene_prepare_descriptors(RtScene *s) { (void)s; return true; }
VkDescriptorSet rt_scene_alloc_set0(RtScene *s) { (void)s; return (VkDescriptorSet)(uintptr_t)0xF001u; }
VkDescriptorSetLayout rt_scene_set0_layout(const RtScene *s) { (void)s; return (VkDescriptorSetLayout)(uintptr_t)0xF002u; }
VkDescriptorSetLayout rt_scene_set1_layout(const RtScene *s) { (void)s; return (VkDescriptorSetLayout)(uintptr_t)0xF003u; }
VkDescriptorSet rt_scene_bindless_set(const RtScene *s) { (void)s; return (VkDescriptorSet)(uintptr_t)0xF004u; }
VkBuffer rt_scene_meta_buffer(const RtScene *s) { (void)s; return (VkBuffer)(uintptr_t)0xF005u; }
VkDeviceSize rt_scene_meta_size(const RtScene *s) { (void)s; return 64u; }
VkBuffer rt_scene_ubo_buffer(const RtScene *s) { (void)s; return (VkBuffer)(uintptr_t)0xF006u; }
VkDeviceSize rt_scene_ubo_size(const RtScene *s) { (void)s; return sizeof(RtSceneUBO); }
VkSampler rt_scene_nearest_sampler(const RtScene *s) { (void)s; return (VkSampler)(uintptr_t)0xF007u; }
VkSampler rt_scene_linear_sampler(const RtScene *s) { (void)s; return (VkSampler)(uintptr_t)0xF008u; }
VkImageView rt_scene_depth_view(const RtScene *s) { (void)s; return VK_NULL_HANDLE; }
VkImageView rt_scene_lit_view(const RtScene *s) { (void)s; return VK_NULL_HANDLE; }
VkImageView rt_scene_shadow_view(const RtScene *s) { (void)s; return VK_NULL_HANDLE; }
void rt_scene_set_shadow_view(RtScene *s, VkImageView v) { (void)s; (void)v; }
const RtSceneUBO *rt_scene_ubo(const RtScene *s) { (void)s; return &g_fake_ubo; }

// Stub Vulkan entrypoints.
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
VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) {
    (void)d; (void)p; (void)f; return VK_SUCCESS;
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
    (void)cb; (void)bp; (void)l; (void)fs; (void)c; (void)s; (void)dc; (void)o;
}
static uint32_t light_history;
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout,
    VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *value) {
    (void)cb; (void)layout;
    assert(stages == VK_SHADER_STAGE_COMPUTE_BIT && offset == 0 && (size == sizeof(light_history) || size == 16u));
    if (size == sizeof(light_history)) memcpy(&light_history, value, size);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t gx, uint32_t gy, uint32_t gz) {
    (void)cb;
    if (gx == 1 && gy == 1 && gz == 1) ++g_mock.single_group_calls;
    ++g_mock.dispatch_calls;
}

// ---- Unit Tests ----

static void test_layouts_and_octahedral(void) {
    _Static_assert(sizeof(RtDdgiUBO) == 128u, "RtDdgiUBO must be 128 bytes");
    _Static_assert(sizeof(RtDdgiRayHit) == 32u, "RtDdgiRayHit must be 32 bytes");
    assert(offsetof(RtDdgiUBO, grid_origin) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, probe_spacing) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, inv_spacing) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, ray_rot_quat) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, probe_counts) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, scroll_offset) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, invalid_planes) % 16u == 0u);
    assert(offsetof(RtDdgiUBO, params) % 16u == 0u);

    // Octahedral encode/decode round-trip over Fibonacci sphere + cardinal axes.
    float max_err = 0.0f;
    for (uint32_t i = 0u; i < 256u; i++) {
        float dir[3], uv[2], dec[3];
        rt_ddgi_spherical_fibonacci(i, 256u, dir);
        float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        assert(fabsf(len - 1.0f) < 1e-5f);
        rt_oct_encode(dir, uv);
        assert(uv[0] >= -1.0001f && uv[0] <= 1.0001f);
        assert(uv[1] >= -1.0001f && uv[1] <= 1.0001f);
        rt_oct_decode(uv, dec);
        float dot = dir[0] * dec[0] + dir[1] * dec[1] + dir[2] * dec[2];
        float err = 1.0f - dot;
        if (err > max_err) max_err = err;
        assert(dot > 0.9999f);
    }
    const float cardinals[6][3] = {
        { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }
    };
    for (int i = 0; i < 6; i++) {
        float uv[2], dec[3];
        rt_oct_encode(cardinals[i], uv);
        rt_oct_decode(uv, dec);
        float dot = cardinals[i][0] * dec[0] + cardinals[i][1] * dec[1] + cardinals[i][2] * dec[2];
        assert(dot > 0.9999f);
    }
    // NaN/zero safety.
    float bad_dir[3] = { NAN, INFINITY, 0.0f }, bad_uv[2], bad_dec[3];
    rt_oct_encode(bad_dir, bad_uv);
    rt_oct_decode(bad_uv, bad_dec);
    assert(rt_is_finite_f32(bad_dec[0]) && rt_is_finite_f32(bad_dec[1]) && rt_is_finite_f32(bad_dec[2]));

    // Verify octahedral border corners match between adjacent sides.
    const int32_t inners[2] = { 8, 16 };
    for (int k = 0; k < 2; k++) {
        int32_t inner = inners[k];
        int32_t mx = inner + 1;
        int32_t dx0, dy0, sx0, sy0, dx1, dy1, sx1, sy1;
        // (0,0) top vs left
        rt_ddgi_border_src(0, 0, inner, &dx0, &dy0, &sx0, &sy0);
        rt_ddgi_border_src(2, 0, inner, &dx1, &dy1, &sx1, &sy1);
        assert(dx0 == dx1 && dy0 == dy1 && sx0 == sx1 && sy0 == sy1);
        // (mx,0) top vs right
        rt_ddgi_border_src(0, mx, inner, &dx0, &dy0, &sx0, &sy0);
        rt_ddgi_border_src(3, 0, inner, &dx1, &dy1, &sx1, &sy1);
        assert(dx0 == dx1 && dy0 == dy1 && sx0 == sx1 && sy0 == sy1);
        // (0,mx) bottom vs left
        rt_ddgi_border_src(1, 0, inner, &dx0, &dy0, &sx0, &sy0);
        rt_ddgi_border_src(2, mx, inner, &dx1, &dy1, &sx1, &sy1);
        assert(dx0 == dx1 && dy0 == dy1 && sx0 == sx1 && sy0 == sy1);
        // (mx,mx) bottom vs right
        rt_ddgi_border_src(1, mx, inner, &dx0, &dy0, &sx0, &sy0);
        rt_ddgi_border_src(3, mx, inner, &dx1, &dy1, &sx1, &sy1);
        assert(dx0 == dx1 && dy0 == dy1 && sx0 == sx1 && sy0 == sy1);
    }

    // Random unit quaternions.
    float q0[4], q1[4];
    rt_ddgi_random_quat(1u, q0);
    rt_ddgi_random_quat(2u, q1);
    float q0l = q0[0]*q0[0] + q0[1]*q0[1] + q0[2]*q0[2] + q0[3]*q0[3];
    assert(fabsf(q0l - 1.0f) < 1e-5f);
    assert(fabsf(q0[0] - q1[0]) + fabsf(q0[1] - q1[1]) + fabsf(q0[2] - q1[2]) > 1e-4f);

    printf("[PASS] ddgi layouts, octahedral round-trip (max err %.2e), borders, quat\n", max_err);
}

static uint32_t popcount32(uint32_t x) {
    uint32_t c = 0u;
    while (x) { x &= x - 1u; c++; }
    return c;
}

static void test_toroidal_scroll_and_chebyshev(void) {
    // GPU one-step wrap must agree with the reference for every valid offset.
    for (int n = 1; n <= 32; ++n) {
        for (int p = 0; p < n; ++p) {
            for (int scroll = 0; scroll < n; ++scroll) {
                int sum = p + scroll, delta = p - scroll;
                assert((sum >= n ? sum - n : sum) == rt_ddgi_pos_mod(sum, n));
                assert((delta < 0 ? delta + n : delta) == rt_ddgi_pos_mod(delta, n));
            }
        }
    }
    const uint32_t probes[3] = { 16u, 8u, 16u };
    const float spacing[3] = { 4.0f, 3.0f, 4.0f };
    RtDdgiGridState g;
    rt_ddgi_grid_init(&g, probes, spacing);

    // 1. First step marks all planes invalid.
    const float c0[3] = { 0.0f, 0.0f, 0.0f };
    rt_ddgi_scroll_step(&g, c0);
    assert(g.reset_all);
    assert(popcount32(g.invalid_planes[0]) == 16u);
    assert(popcount32(g.invalid_planes[1]) == 8u);
    assert(popcount32(g.invalid_planes[2]) == 16u);

    // Record world position -> physical slot for an interior probe that survives +1 X move.
    int32_t phys_before[3];
    float wp_before[3];
    rt_ddgi_probe_phys_coord(&g, 5, 3, 7, phys_before);
    rt_ddgi_probe_world_pos(&g, phys_before[0], phys_before[1], phys_before[2], wp_before);

    // 2. Small sub-spacing jitter -> zero invalid planes.
    const float c_jit[3] = { 1.0f, 0.5f, -1.0f };
    rt_ddgi_scroll_step(&g, c_jit);
    assert(!g.reset_all);
    assert(g.invalid_planes[0] == 0u && g.invalid_planes[1] == 0u && g.invalid_planes[2] == 0u);

    // 3. Move +1 cell in X -> only 1 plane invalidated; surviving probe stays at SAME physical slot.
    const float c_x1[3] = { 4.0f, 0.0f, 0.0f };
    rt_ddgi_scroll_step(&g, c_x1);
    assert(!g.reset_all);
    assert(popcount32(g.invalid_planes[0]) == 1u);
    assert(g.invalid_planes[1] == 0u && g.invalid_planes[2] == 0u);
    // Logical 5 moved to logical 4, so its physical slot must still match phys_before.
    int32_t phys_after[3];
    float wp_after[3];
    rt_ddgi_probe_phys_coord(&g, 4, 3, 7, phys_after);
    assert(phys_after[0] == phys_before[0] && phys_after[1] == phys_before[1] && phys_after[2] == phys_before[2]);
    rt_ddgi_probe_world_pos(&g, phys_after[0], phys_after[1], phys_after[2], wp_after);
    assert(fabsf(wp_after[0] - wp_before[0]) < 1e-5f);
    assert(fabsf(wp_after[1] - wp_before[1]) < 1e-5f);
    assert(fabsf(wp_after[2] - wp_before[2]) < 1e-5f);

    // 4. Negative move (-2 cells in Z) wraps cleanly without negative physical indices.
    const float c_zn2[3] = { 4.0f, 0.0f, -8.0f };
    rt_ddgi_scroll_step(&g, c_zn2);
    assert(!g.reset_all);
    assert(g.invalid_planes[0] == 0u && g.invalid_planes[1] == 0u);
    assert(popcount32(g.invalid_planes[2]) == 2u);
    assert(g.scroll_offset[2] >= 0 && g.scroll_offset[2] < 16);

    // 5. Large jump (camera cut) triggers full reset.
    const float c_cut[3] = { 500.0f, 0.0f, 0.0f };
    rt_ddgi_scroll_step(&g, c_cut);
    assert(g.reset_all);
    assert(popcount32(g.invalid_planes[0]) == 16u);

    // Chebyshev visibility edge cases.
    assert(rt_ddgi_chebyshev_weight(2.0f, 5.0f, 26.0f) == 1.0f);          // in front of mean
    assert(rt_ddgi_chebyshev_weight(5.0f, 5.0f, 25.0f) == 1.0f);          // exact mean, zero variance
    float w_zv = rt_ddgi_chebyshev_weight(6.0f, 5.0f, 25.0f);             // zero variance behind probe -> 1e-4 guard
    assert(w_zv > 0.0f && w_zv < 1e-3f && isfinite(w_zv));
    float w_nv = rt_ddgi_chebyshev_weight(6.0f, 5.0f, 10.0f);             // negative variance clamped to 1e-4
    assert(fabsf(w_nv - w_zv) < 1e-6f);
    assert(rt_ddgi_chebyshev_weight(NAN, 5.0f, 25.0f) == 0.0f);
    assert(rt_ddgi_chebyshev_weight(6.0f, INFINITY, 25.0f) == 0.0f);
    assert(rt_ddgi_chebyshev_weight(6.0f, 5.0f, NAN) == 0.0f);

    printf("[PASS] toroidal scroll wrap/invalidation & Chebyshev edge cases\n");
}

static void test_ddgi_and_gi_gpu_lifecycle(void) {
    mock_reset();
    memset(&g_fake_ubo, 0, sizeof(g_fake_ubo));
    g_fake_ubo.dims[0] = 1921u;
    g_fake_ubo.dims[1] = 1081u;
    g_fake_ubo.dims[2] = 961u;
    g_fake_ubo.dims[3] = 541u;

    RtDeviceCaps caps = {
        .supported = true,
        .buffer_device_address = true,
        .descriptor_indexing = true,
        .scalar_block_layout = true,
        .debug_labels = true,
        .min_scratch_alignment = 256u,
        .max_bindless_textures = 1024u,
    };
    RtDispatch disp = {
        .cmd_begin_label = mock_label_begin,
        .cmd_end_label = mock_label_end,
    };
    RtConfig cfg;
    rt_config_defaults(&cfg);
    cfg.rt_ddgi = true;
    cfg.rt_gi = true;
    cfg.half_res = true;

    RtDdgi *d = rt_ddgi_create();
    assert(d != NULL && rt_ddgi_init(d, &caps, &disp, NULL, &cfg));
    const RtDdgiStats *ds = rt_ddgi_stats(d);
    assert(ds->total_probes == 2048u && ds->rays_per_probe == 32u);
    assert(ds->irr_atlas_w == 1280u && ds->irr_atlas_h == 160u);
    assert(ds->vis_atlas_w == 2304u && ds->vis_atlas_h == 288u);

    // OOM on optional atlas must fail cleanly without leaking.
    g_mock.fail_next_image = true;
    RtDdgiBindings empty_b = rt_ddgi_bindings(d);
    assert(empty_b.set == VK_NULL_HANDLE);
    assert(g_mock.live_images == 0u && g_mock.live_views == 0u);

    // Re-init cleanly, verify rt_ddgi_ensure_ready() initializes/transitions atlases even before update.
    assert(rt_ddgi_init(d, &caps, &disp, NULL, &cfg));
    assert(rt_ddgi_ensure_ready(d, (VkCommandBuffer)(uintptr_t)0xC001u));
    assert(rt_ddgi_bindings(d).set != VK_NULL_HANDLE);
    assert(g_mock.barrier_calls >= 1u);

    const float cam[3] = { 10.0f, 2.0f, -6.0f };
    assert(rt_ddgi_update(d, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u,
                          (VkAccelerationStructureKHR)(uintptr_t)0xC002u, VK_NULL_HANDLE,
                          cam, 1u, &cfg));
    assert(rt_ddgi_stats(d)->updates == 1u);
    assert(g_mock.dispatch_calls == 4u); // TRACE, BLEND_IRR, BLEND_VIS, BORDER
    assert(g_mock.barrier_calls >= 4u);  // init, trace->blend, blend->border, border->read
    assert(g_mock.label_begins == 1u && g_mock.label_ends == 1u);

    // Debug probe overlay.
    assert(rt_ddgi_record_debug(d, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u,
                                (VkImageView)(uintptr_t)0xB001u, VK_NULL_HANDLE,
                                (VkImageView)(uintptr_t)0xB002u, 1920u, 1080u));
    assert(rt_ddgi_stats(d)->debug_draws == 1u);

    // RTGI lifecycle + OOM + half-res odd dims + dispatch.
    RtGi *g = rt_gi_create();
    assert(g != NULL && rt_gi_init(g, &caps, &disp, &cfg));
    assert(rt_gi_raw_format(g) == VK_FORMAT_R16G16B16A16_SFLOAT);

    g_mock.fail_next_image = true;
    assert(!rt_gi_resize(g, 1280u, 720u, true));
    assert(rt_gi_raw_image(g) == VK_NULL_HANDLE);

    unsigned before = g_mock.dispatch_calls, singles = g_mock.single_group_calls;
    RtGiViews gv = {
        .lit_view = (VkImageView)(uintptr_t)0xB004u,
        .depth_view = (VkImageView)(uintptr_t)0xB001u,
        .normal_view = (VkImageView)(uintptr_t)0xB002u,
        .material_etc_view = (VkImageView)(uintptr_t)0xB003u,
    };
    assert(rt_gi_record(g, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u, d,
                        (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &gv, &cfg));
    assert(rt_gi_stats(g)->trace_width == 961u && rt_gi_stats(g)->trace_height == 541u);
    assert(rt_gi_stats(g)->dispatches == 1u);
    assert(g_mock.dispatch_calls == before + 4u); // extract, compact, local shadows, bounce
    assert(g_mock.single_group_calls == singles + 1u);

    assert(!light_history);
    for (unsigned frame = 1; frame <= 4; ++frame) {
        gv.reset_history = frame == 2;
        g_fake_ubo.flags[0] = frame == 4 ? 6 : frame;
        assert(rt_gi_record(g, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u, d,
                            (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &gv, &cfg));
        assert(light_history == (frame == 1 || frame == 3));
    }

    // Full-res resize toggle.
    assert(rt_gi_resize(g, 1280u, 720u, false));
    assert(rt_gi_stats(g)->trace_width == 1280u && rt_gi_stats(g)->trace_height == 720u);

    // Denoised GI debug view must still trigger GI trace even when rt_gi=false.
    cfg.rt_gi = false;
    cfg.debug_view = DEBUG_RT_GI_DENOISED;
    assert(rt_gi_record(g, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u, d,
                        (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &gv, &cfg));

    // Disabled config skips dispatch cleanly.
    cfg.rt_gi = false;
    cfg.debug_view = DEBUG_RT_OFF;
    assert(!rt_gi_record(g, (VkCommandBuffer)(uintptr_t)0xC001u, (RtScene *)(uintptr_t)0x5001u, d,
                         (VkAccelerationStructureKHR)(uintptr_t)0xC002u, &gv, &cfg));

    // Reset invalidates DDGI state cleanly.
    rt_ddgi_reset(d);
    assert(rt_ddgi_grid(d)->reset_all);

    rt_gi_free(g);
    rt_ddgi_free(d);
    assert(g_mock.live_buffers == 0u);
    assert(g_mock.live_images == 0u);
    assert(g_mock.live_views == 0u);
    assert(g_mock.live_dsls == 0u);
    assert(g_mock.live_pools == 0u);
    assert(g_mock.live_layouts == 0u);
    assert(g_mock.live_pipes == 0u);
    assert(g_mock.live_modules == 0u);
    assert(g_mock.live_samplers == 0u);
    printf("[PASS] ddgi/gi GPU lifecycle, barriers, OOM fallback, zero leaks\n");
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
        RT_SHD_RAW_HIT_RADIANCE,
        RT_SHD_RT_REFLECTIONS,
        RT_SHD_DDGI_TRACE,
        RT_SHD_DDGI_BLEND_IRR,
        RT_SHD_DDGI_BLEND_VIS,
        RT_SHD_DDGI_BORDER,
        RT_SHD_DDGI_DEBUG,
        RT_SHD_LIGHT_EXTRACT,
        RT_SHD_LOCAL_LIGHTS,
        RT_SHD_RT_GI,
        RT_SHD_RT_SHADOW,
        RT_SHD_SHADOW_TEMPORAL,
        RT_SHD_SHADOW_ATROUS,
    };
    for (size_t i = 0u; i < sizeof(ids) / sizeof(ids[0]); i++) {
        compile_shader_target(compiler, ids[i],
                              shaderc_env_version_vulkan_1_2, shaderc_spirv_version_1_5, "VK1.2/SPV1.5");
        compile_shader_target(compiler, ids[i],
                              shaderc_env_version_vulkan_1_3, shaderc_spirv_version_1_6, "VK1.3/SPV1.6");
    }
    shaderc_compiler_release(compiler);
    printf("[PASS] all 10 DDGI/RTGI/LightExtract/HitShading shaders compiled SPV 1.5 & 1.6 (0 warnings)\n");
}

static void test_point_lights(void) {
    RtGbufferInput gb = {0};
    gb.camera.ok = true;
    float *v = gb.camera.view;
    v[2] = v[5] = 1;
    v[8] = -1;
    v[3] = 2;
    uint32_t header[7] = {0, 0, 0, 0, 2, 1, 1};
    uint32_t table[] = {0, 0x10001, 2, 1};
    uint8_t ids[] = {1, 0, 1}; // repeated point, spot with the stale point's ID
    float cb[2][12] = {{1, 1, 1, 0, 1, 2, 3, 4, .25f, 0, 0, 1},
                       {1, .6f, .2f, 0, 5, 1, 2, 8, .125f, 0, 0, 1}};
#define READ_POINTS() rt_read_point_lights(&gb, header, sizeof(header), table, sizeof(table), ids, sizeof(ids), cb, sizeof(cb))
    assert(READ_POINTS() == 1);
    const float *pos = gb.points[0].pos_radius;
    assert(pos[0] == -2 && pos[1] == 1 && pos[2] == 3 && pos[3] == 8);
    assert(gb.points[0].color_power[2] == .2f);
    table[0] = UINT32_MAX;
    ids[2] = 255;
    assert(READ_POINTS() == 0 && pos[3] == 0);
    ids[2] = 1;
    cb[1][0] = NAN;
    assert(READ_POINTS() == 0);
    cb[1][0] = 1;
    table[0] = 0;
    ids[2] = 0;
    assert(READ_POINTS() == 2 && pos[3] == 4 && gb.points[1].pos_radius[3] == 8);
    header[6] = 2;
    assert(READ_POINTS() == 0);
#undef READ_POINTS
}

static void test_directional_light(void) {
    RtGbufferInput gb = {0};
    float cb[16][4] = {0};
    cb[13][0] = 0.36f;
    cb[13][1] = 0.71f;
    cb[13][2] = 1.20f;
    cb[15][0] = 0.8f;
    cb[15][1] = 0.6f;
    gb.camera.ok = true;
    gb.camera.view[2] = -1.0f;
    gb.camera.view[3] = 78.0f;
    gb.camera.view[5] = gb.camera.view[8] = 1.0f;
    assert(!rt_read_directional_light(&gb, cb, sizeof(cb) - 1));
    assert(rt_read_directional_light(&gb, cb, sizeof(cb)));
    assert(gb.sun_dir[0] == 0 && fabsf(gb.sun_dir[1] - 0.6f) < 1e-5f);
    assert(fabsf(gb.sun_dir[2] + 0.8f) < 1e-5f);
    assert(!memcmp(gb.sun_color, cb[13], 3 * sizeof(float)));
    float full[30][4] = {0};
    memcpy(full, cb, sizeof(cb));
    full[25][3] = 5.0f;
    full[26][3] = 60.0f;
    full[27][0] = -10.0f;
    full[27][1] = 0.0001f;
    full[27][2] = 1.0f;
    full[27][3] = 0.65f;
    const float no_air[5][4] = {0};
    assert(rt_read_directional_light(&gb, full, 28 * 16));
    assert(!memcmp(gb.air, &full[23], sizeof(gb.air)));
    assert(rt_read_directional_light(&gb, full, 28 * 16 - 1));
    assert(!memcmp(gb.air, no_air, sizeof(no_air)));
    full[26][3] = NAN;
    assert(rt_read_directional_light(&gb, full, sizeof(full)));
    assert(!memcmp(gb.air, no_air, sizeof(no_air)));
    full[28][0] = 1.31f;
    full[28][3] = 0.0003f;
    full[29][2] = full[29][3] = 1.0f;
    const float clear[8] = {0};
    assert(rt_read_directional_light(&gb, full, sizeof(full)));
    assert(!memcmp(gb.fog, full[28], sizeof(gb.fog)));
    assert(rt_read_directional_light(&gb, full, sizeof(full) - 1));
    assert(!memcmp(gb.fog, clear, sizeof(clear)));
    full[28][2] = NAN;
    assert(rt_read_directional_light(&gb, full, sizeof(full)));
    assert(!memcmp(gb.fog, clear, sizeof(clear)));
    cb[15][0] = NAN;
    assert(!rt_read_directional_light(&gb, cb, sizeof(cb)));
    cb[15][0] = cb[15][1] = 0;
    assert(!rt_read_directional_light(&gb, cb, sizeof(cb)));
}

int main(void) {
    test_point_lights();
    test_directional_light();
    test_layouts_and_octahedral();
    test_toroidal_scroll_and_chebyshev();
    test_ddgi_and_gi_gpu_lifecycle();
    assert(upload_flushes > 0);
    test_shader_compilation();
    printf("ALL PHASE 3 RT GI TESTS PASSED\n");
    return 0;
}
