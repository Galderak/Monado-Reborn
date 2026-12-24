// Standalone Phase 4 unit & shader compilation test for rt_denoise.c, rt_composite.c,
// rt_pipeline.c, and rt_shaders.h.
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <shaderc/shaderc.h>

#include "vulkan/rt_accel.h"
#include "vulkan/rt_common.h"
#include "vulkan/rt_composite.h"
#include "vulkan/rt_ddgi.h"
#include "vulkan/rt_denoise.h"
#include "vulkan/rt_gi.h"
#include "vulkan/rt_pipeline.h"
#include "vulkan/rt_reflect.h"
#include "vulkan/rt_scene.h"
#include "vulkan/rt_shaders.h"

// ---- Standalone mock Vulkan / VMA / TexBackend / Phase 1-3 seam ----

typedef struct VmaAllocator_T *VmaAllocator;
typedef struct VmaAllocation_T *VmaAllocation;
typedef struct VmaAllocationCreateInfo {
    uint32_t flags;
    int usage;
} VmaAllocationCreateInfo;
typedef struct VmaAllocationInfo {
    void *pMappedData;
} VmaAllocationInfo;

typedef struct TexBackend {
    VkImage image;
    VkFormat format;
    uint32_t width, height;
    VkImageAspectFlags aspect;
    VkImageLayout cur_layout;
    VkImageView test_view;
} TexBackend;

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
    uint32_t live_qpools;
    uint32_t barrier_calls;
    uint32_t dispatch_calls;
    bool track_atrous;
    unsigned atrous_count;
    int32_t write_variance[8];
    uint32_t drain_calls;
    uint32_t end_pass_calls;
    uint32_t ext_state_calls;
    uint32_t label_begins, label_ends;
    bool fail_upload, fail_gi, fail_shadow, fail_reflections, fail_descriptors;
    uint32_t fail_image_countdown;
    uint32_t fail_buffer_countdown;
    VkImageAspectFlags last_view_aspect;
    bool saw_stencil_aspect;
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
void vk_end_pass(void) { g_mock.end_pass_calls++; }
void vk_external_state_changed(void) { g_mock.ext_state_calls++; }
void vk_tex_transition(VkCommandBuffer cb, TexBackend *b, VkImageLayout want) {
    (void)cb;
    if (b) b->cur_layout = want;
}
VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0,
                          uint32_t nlv, uint32_t ly0, uint32_t nly,
                          VkComponentMapping sw, VkImageAspectFlags aspect) {
    (void)type; (void)fmt; (void)lv0; (void)nlv; (void)ly0; (void)nly; (void)sw;
    g_mock.last_view_aspect = aspect;
    if (aspect & VK_IMAGE_ASPECT_STENCIL_BIT) g_mock.saw_stencil_aspect = true;
    return b ? b->test_view : VK_NULL_HANDLE;
}
VkImageView vk_dummy_view(int textype) {
    (void)textype;
    return (VkImageView)(uintptr_t)0x555555ull;
}

VkResult vkm_buffer(const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, int cls,
                    const char *what, VkBuffer *buf, VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)ai; (void)cls; (void)what;
    if (g_mock.fail_buffer_countdown > 0u && --g_mock.fail_buffer_countdown == 0u) {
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
    if (info) { memset(info, 0, sizeof(*info)); info->pMappedData = ptr; }
    g_mock.live_buffers++;
    return VK_SUCCESS;
}

static uint64_t completed_seq;
uint64_t vk_pending_seq(void) { return 12; }
uint64_t vk_completed_seq(void) { return completed_seq; }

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
    if (g_mock.fail_image_countdown > 0u && --g_mock.fail_image_countdown == 0u) {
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

// Vulkan function mocks
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci, const VkAllocationCallbacks *a, VkImageView *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkImageView)(uintptr_t)(g_mock.next_id++);
    g_mock.live_views++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (v != VK_NULL_HANDLE) { assert(g_mock.live_views > 0u); g_mock.live_views--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkSampler)(uintptr_t)(g_mock.next_id++);
    g_mock.live_samplers++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice d, VkSampler s, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (s != VK_NULL_HANDLE) { assert(g_mock.live_samplers > 0u); g_mock.live_samplers--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkDescriptorPool)(uintptr_t)(g_mock.next_id++);
    g_mock.live_pools++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (p != VK_NULL_HANDLE) { assert(g_mock.live_pools > 0u); g_mock.live_pools--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) {
    (void)d; (void)p; (void)f;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out) {
    (void)d;
    if (g_mock.fail_descriptors) return VK_ERROR_OUT_OF_POOL_MEMORY;
    for (uint32_t i = 0u; i < ai->descriptorSetCount; i++) out[i] = (VkDescriptorSet)(uintptr_t)(g_mock.next_id++);
    return VK_SUCCESS;
}
static VkImageView composite_shadow;
static RtCompositeUBO composite_uniform;
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t wc, const VkWriteDescriptorSet *w, uint32_t cc, const VkCopyDescriptorSet *c) {
    (void)d; (void)cc; (void)c;
    if (wc != 14 || w[0].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
        w[0].pBufferInfo->range != sizeof(RtCompositeUBO)) return;
    assert(w[11].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    assert(w[12].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    assert(w[13].dstBinding == 13 && w[13].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
    composite_shadow = w[13].pImageInfo->imageView;
    for (uint32_t i = 0; i < g_mapped_count; ++i)
        if (g_mapped[i].buf == w[0].pBufferInfo->buffer)
            memcpy(&composite_uniform, g_mapped[i].ptr, sizeof(composite_uniform));
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkDescriptorSetLayout)(uintptr_t)(g_mock.next_id++);
    g_mock.live_dsls++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (l != VK_NULL_HANDLE) { assert(g_mock.live_dsls > 0u); g_mock.live_dsls--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkPipelineLayout)(uintptr_t)(g_mock.next_id++);
    g_mock.live_layouts++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (l != VK_NULL_HANDLE) { assert(g_mock.live_layouts > 0u); g_mock.live_layouts--; }
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    (void)d; (void)pc; (void)ci; (void)a;
    for (uint32_t i = 0u; i < n; i++) { out[i] = (VkPipeline)(uintptr_t)(g_mock.next_id++); g_mock.live_pipes++; }
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (p != VK_NULL_HANDLE) { assert(g_mock.live_pipes > 0u); g_mock.live_pipes--; }
}
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (m != VK_NULL_HANDLE) { assert(g_mock.live_modules > 0u); g_mock.live_modules--; }
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    (void)cb; (void)bp; (void)p;
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout pl, uint32_t fs, uint32_t sc, const VkDescriptorSet *s, uint32_t dc, const uint32_t *doff) {
    (void)cb; (void)bp; (void)pl; (void)fs; (void)sc; (void)s; (void)dc; (void)doff;
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout pl, VkShaderStageFlags sf, uint32_t off, uint32_t sz, const void *v) {
    (void)cb; (void)pl; (void)sf;
    if (g_mock.track_atrous) {
        assert(off == 0 && sz == 16 && g_mock.atrous_count < 8);
        g_mock.write_variance[g_mock.atrous_count++] = ((const int32_t *)v)[2];
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    (void)cb; (void)x; (void)y; (void)z;
    g_mock.dispatch_calls++;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *out) {
    (void)d; (void)ci; (void)a;
    *out = (VkQueryPool)(uintptr_t)(g_mock.next_id++);
    g_mock.live_qpools++;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyQueryPool(VkDevice d, VkQueryPool qp, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if (qp != VK_NULL_HANDLE) { assert(g_mock.live_qpools > 0u); g_mock.live_qpools--; }
}
VKAPI_ATTR void VKAPI_CALL vkCmdResetQueryPool(VkCommandBuffer cb, VkQueryPool qp, uint32_t fq, uint32_t qc) {
    (void)cb; (void)qp; (void)fq; (void)qc;
}
VKAPI_ATTR void VKAPI_CALL vkCmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits stage, VkQueryPool qp, uint32_t q) {
    (void)cb; (void)stage; (void)qp; (void)q;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(VkDevice d, VkQueryPool qp, uint32_t fq, uint32_t qc, size_t sz, void *data, VkDeviceSize stride, VkQueryResultFlags flags) {
    (void)d; (void)qp; (void)fq; (void)flags;
    uint8_t *p = (uint8_t *)data;
    for (uint32_t i = 0u; i < qc && (i + 1u) * stride <= sz; i++) {
        uint64_t val = (uint64_t)i * 100000ull;
        memcpy(p + i * stride, &val, sizeof(val));
    }
    return VK_SUCCESS;
}

// Phase 1-3 lightweight stubs for rt_pipeline.c link verification
struct RtAccel { int dummy; };
struct RtScene { int dummy; };
struct RtReflect { int dummy; };
struct RtDdgi { int dummy; };
struct RtGi { int dummy; };

RtAccel *rt_accel_create(void) { return calloc(1u, sizeof(RtAccel)); }
void rt_accel_free(RtAccel *a) { free(a); }
bool rt_accel_init(RtAccel *a, const RtDeviceCaps *c, const RtDispatch *d, const RtAccelDesc *desc) { (void)a; (void)c; (void)d; (void)desc; return true; }
void rt_accel_reset(RtAccel *a) { (void)a; }
void rt_accel_begin_frame(RtAccel *a, uint64_t f) { (void)a; (void)f; }
int32_t rt_accel_submit_draw(RtAccel *a, const RtDrawCapture *d) { (void)a; (void)d; return 0; }
int32_t rt_accel_reuse_static(RtAccel *a, uint64_t key, uint64_t generation, const float transform[12], bool is_opaque) {
    (void)a; (void)key; (void)generation; (void)transform; (void)is_opaque;
    return 0;
}
bool rt_accel_build_tlas(RtAccel *a, VkCommandBuffer cb) { (void)a; (void)cb; return true; }
bool rt_accel_record_diag(RtAccel *a, VkCommandBuffer cb, const RtDiagParams *p) { (void)a; (void)cb; (void)p; return true; }
VkDeviceAddress rt_accel_water_address(const RtAccel *a) { (void)a; return 0; }
VkAccelerationStructureKHR rt_accel_tlas(const RtAccel *a) { (void)a; return (VkAccelerationStructureKHR)(uintptr_t)0x9001ull; }
bool rt_accel_instance_geom(const RtAccel *a, uint32_t idx, RtInstanceGeomInfo *out) { (void)a; (void)idx; if (out) *out = (RtInstanceGeomInfo){ .generation = 1 }; return true; }

RtScene *rt_scene_create(void) { return calloc(1u, sizeof(RtScene)); }
void rt_scene_free(RtScene *s) { free(s); }
bool rt_scene_init(RtScene *s, const RtDeviceCaps *c, const RtDispatch *d, const RtSceneDesc *desc) { (void)s; (void)c; (void)d; (void)desc; return true; }
void rt_scene_reset(RtScene *s) { (void)s; }
void rt_scene_texture_gone(RtScene *s, const TexBackend *b) { (void)s; (void)b; }
void rt_scene_begin_frame(RtScene *s) { (void)s; }
int32_t rt_scene_register_instance(RtScene *s, const RtSceneInstanceInput *i) { (void)s; (void)i; return 0; }
bool rt_scene_upload(RtScene *s, const RtSceneFrameParams *p) { (void)s; (void)p; return !g_mock.fail_upload; }
void rt_scene_set_frame_views(RtScene *s, VkImageView d, VkImageView l) { (void)s; (void)d; (void)l; }
void rt_scene_set_shadow_view(RtScene *s, VkImageView sh) { (void)s; (void)sh; }
VkImageView rt_scene_shadow_view(const RtScene *s) { (void)s; return VK_NULL_HANDLE; }
void rt_scene_transition_bindless(RtScene *s, VkCommandBuffer cb) { (void)s; (void)cb; }
bool rt_scene_record_raw_radiance(RtScene *s, VkCommandBuffer cb, VkAccelerationStructureKHR t, const RtScenePassViews *v) { (void)s; (void)cb; (void)t; (void)v; return true; }
VkBuffer rt_scene_meta_buffer(const RtScene *s) { (void)s; return (VkBuffer)(uintptr_t)0x9002ull; }
VkDeviceSize rt_scene_meta_size(const RtScene *s) { (void)s; return 64u; }

RtReflect *rt_reflect_create(void) { return calloc(1u, sizeof(RtReflect)); }
void rt_reflect_free(RtReflect *r) { free(r); }
bool rt_reflect_init(RtReflect *r, const RtDeviceCaps *c, const RtDispatch *d, const RtConfig *cfg) { (void)r; (void)c; (void)d; (void)cfg; return true; }
bool rt_reflect_resize(RtReflect *r, uint32_t w, uint32_t h, bool hr) { (void)r; (void)w; (void)h; (void)hr; return true; }
bool rt_reflect_record(RtReflect *r, VkCommandBuffer cb, RtScene *s, VkAccelerationStructureKHR t, const RtReflectViews *v, const RtConfig *cfg) { (void)r; (void)cb; (void)s; (void)t; (void)v; (void)cfg; return !g_mock.fail_reflections; }
bool rt_reflect_record_water(RtReflect *r, VkCommandBuffer cb, RtScene *s, VkAccelerationStructureKHR t, const RtReflectViews *v, VkImageView cov, const RtConfig *cfg) { (void)r; (void)cb; (void)s; (void)t; (void)v; (void)cov; (void)cfg; return true; }
VkImageView rt_reflect_raw_view(const RtReflect *r) { (void)r; return (VkImageView)(uintptr_t)0x9003ull; }

RtDdgi *rt_ddgi_create(void) { return calloc(1u, sizeof(RtDdgi)); }
void rt_ddgi_free(RtDdgi *d) { free(d); }
bool rt_ddgi_init(RtDdgi *d, const RtDeviceCaps *c, const RtDispatch *dp, const RtDdgiDesc *desc, const RtConfig *cfg) { (void)d; (void)c; (void)dp; (void)desc; (void)cfg; return true; }
void rt_ddgi_reset(RtDdgi *d) { (void)d; }
bool rt_ddgi_ensure_ready(RtDdgi *d, VkCommandBuffer cb) { (void)d; (void)cb; return true; }
RtDdgiBindings rt_ddgi_bindings(RtDdgi *d) {
    (void)d;
    RtDdgiBindings b = {
        .layout = (VkDescriptorSetLayout)(uintptr_t)0x9010ull,
        .set = (VkDescriptorSet)(uintptr_t)0x9011ull,
    };
    return b;
}
bool rt_ddgi_update(RtDdgi *d, VkCommandBuffer cb, RtScene *s, VkAccelerationStructureKHR t, VkImageView env, const float cam[3], uint32_t f, const RtConfig *cfg) { (void)d; (void)cb; (void)s; (void)t; (void)env; (void)cam; (void)f; (void)cfg; return true; }
bool rt_ddgi_record_debug(RtDdgi *d, VkCommandBuffer cb, RtScene *s, VkImageView dv, VkImageView sc, VkImageView ov, uint32_t w, uint32_t h) { (void)d; (void)cb; (void)s; (void)dv; (void)sc; (void)ov; (void)w; (void)h; return true; }

RtGi *rt_gi_create(void) { return calloc(1u, sizeof(RtGi)); }
void rt_gi_free(RtGi *g) { free(g); }
bool rt_gi_init(RtGi *g, const RtDeviceCaps *c, const RtDispatch *d, const RtConfig *cfg) { (void)g; (void)c; (void)d; (void)cfg; return true; }
bool rt_gi_resize(RtGi *g, uint32_t w, uint32_t h, bool hr) { (void)g; (void)w; (void)h; (void)hr; return true; }
bool rt_gi_record_shadow(RtGi *g, VkCommandBuffer cb, RtScene *s, RtDdgi *dd, VkAccelerationStructureKHR t, const RtGiViews *v, const RtConfig *cfg) { (void)g; (void)cb; (void)s; (void)dd; (void)t; (void)v; (void)cfg; return !g_mock.fail_shadow; }
bool rt_gi_record(RtGi *g, VkCommandBuffer cb, RtScene *s, RtDdgi *dd, VkAccelerationStructureKHR t, const RtGiViews *v, const RtConfig *cfg) { (void)g; (void)cb; (void)s; (void)dd; (void)t; (void)v; (void)cfg; return !g_mock.fail_gi; }
VkImageView rt_gi_raw_view(const RtGi *g) { (void)g; return (VkImageView)(uintptr_t)0x9004ull; }
VkImageView rt_gi_shadow_view(const RtGi *g) { (void)g; return (VkImageView)(uintptr_t)0x9005ull; }
const RtAccelStats *rt_accel_stats(const RtAccel *a) { (void)a; static const RtAccelStats s = {0}; return &s; }

static void assert_no_leaks(void) {
    assert(g_mock.live_buffers == 0u);
    assert(g_mock.live_images == 0u);
    assert(g_mock.live_views == 0u);
    assert(g_mock.live_dsls == 0u);
    assert(g_mock.live_pools == 0u);
    assert(g_mock.live_layouts == 0u);
    assert(g_mock.live_pipes == 0u);
    assert(g_mock.live_modules == 0u);
    assert(g_mock.live_samplers == 0u);
    assert(g_mock.live_qpools == 0u);
}

static void test_math_and_energy_conservation(void) {
    _Static_assert(sizeof(RtDenoiseUBO) == 336u, "RtDenoiseUBO must be 336 bytes");
    _Static_assert(sizeof(RtCompositeUBO) == 336u, "RtCompositeUBO must be 336 bytes");

    // 1. Camera cut detection
    float v0[12] = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };
    float v1[12] = { 1,0,0,2.0f, 0,1,0,0, 0,0,1,0 };
    float v_far[12] = { 1,0,0,9.5f, 0,1,0,0, 0,0,1,0 };
    float v_rot[12] = { -1,0,0,0, 0,1,0,0, 0,0,-1,0 };
    assert(rt_denoise_camera_cut(v0, v0, false) == true);
    assert(rt_denoise_camera_cut(v0, v1, true) == false);
    assert(rt_denoise_camera_cut(v0, v_far, true) == true);
    assert(rt_denoise_camera_cut(v0, v_rot, true) == true);
    float v_nan[12] = { NAN,0,0,0, 0,1,0,0, 0,0,1,0 };
    assert(rt_denoise_camera_cut(v_nan, v0, true) == true);

    // 2. Disocclusion rejection
    float n0[3] = { 0, 1, 0 }, n_perp[3] = { 1, 0, 0 };
    assert(rt_denoise_disocclusion_reject(0.5f, 0.51f, n0, n0, 7u, 7u, 0.05f, 0.85f) == false);
    assert(rt_denoise_disocclusion_reject(0.5f, 0.75f, n0, n0, 7u, 7u, 0.05f, 0.85f) == true);
    assert(rt_denoise_disocclusion_reject(0.5f, 0.5f, n0, n_perp, 7u, 7u, 0.05f, 0.85f) == true);
    assert(rt_denoise_disocclusion_reject(0.5f, 0.5f, n0, n0, 7u, 8u, 0.05f, 0.85f) == true);
    assert(rt_denoise_disocclusion_reject(NAN, 0.5f, n0, n0, 7u, 7u, 0.05f, 0.85f) == true);
    assert(rt_denoise_disocclusion_reject(1.0f, 1.0f, n0, n0, 7u, 7u, 0.05f, 0.85f) == true);

    // 3. 3x3 variance clamp & NaN sanitization
    float samp[9][3];
    for (int i = 0; i < 9; i++) { samp[i][0] = 1.0f; samp[i][1] = 1.0f; samp[i][2] = 1.0f; }
    samp[0][0] = 2.0f; samp[1][0] = 0.5f; samp[2][0] = NAN; samp[3][1] = INFINITY;
    float prev[3] = { 50.0f, NAN, -5.0f };
    float clamped_gi[3], clamped_rf[3];
    rt_denoise_variance_clamp(samp, prev, 2.2f, clamped_gi);
    rt_denoise_variance_clamp(samp, prev, 1.0f, clamped_rf);
    assert(isfinite(clamped_gi[0]) && isfinite(clamped_gi[1]) && isfinite(clamped_gi[2]));
    assert(clamped_gi[0] < 5.0f && clamped_rf[0] <= clamped_gi[0]);
    assert(clamped_gi[2] >= 0.0f);

    // 4. gTVelocity unpack & merge
    float mv[2];
    rt_denoise_unpack_gtvel(0.2f, 0.3f, 1.0f, mv); // ab=3: x neg, y pos
    assert(fabsf(mv[0] - (-0.04f)) < 1e-5f);
    assert(fabsf(mv[1] - ( 0.09f)) < 1e-5f);
    float cam_mv[2] = { 0.01f, 0.01f };
    float gv_far[3] = { 0.9f, 0.9f, 0.0f }; // huge garbage vector -> rejected
    rt_denoise_merge_mv(cam_mv, gv_far, true, true, mv);
    assert(fabsf(mv[0] - 0.01f) < 1e-5f);
    float gv_nan[3] = { NAN, 0.1f, 0.0f };
    rt_denoise_merge_mv(cam_mv, gv_nan, true, true, mv);
    assert(isfinite(mv[0]) && isfinite(mv[1]));

    // 5. Split-sum Fresnel / DFG & energy conservation
    float base[3] = { 0.4f, 0.3f, 0.2f };
    float alb[3] = { 0.8f, 0.8f, 0.8f };
    float zero[3] = { 0.0f, 0.0f, 0.0f };
    float gi[3] = { 3.14159265f, 3.14159265f, 3.14159265f };
    float refl[3] = { 2.0f, 2.0f, 2.0f };
    float out_matte[3], out_gi[3], out_nan[3];
    // Matte surface with zero GI and faded-out reflections must NOT gain energy.
    rt_composite_pbr_combine(base, alb, 0.0f, 1.0f, 0.9f, 0.0f, zero, refl, true, true, out_matte);
    assert(fabsf(out_matte[0] - base[0]) < 1e-5f);
    assert(fabsf(out_matte[1] - base[1]) < 1e-5f);
    assert(fabsf(out_matte[2] - base[2]) < 1e-5f);
    // Matte surface with GI=PI gains strictly less than base + albedo (energy conserving).
    rt_composite_pbr_combine(base, alb, 0.0f, 1.0f, 0.9f, 0.0f, gi, zero, true, false, out_gi);
    assert(out_gi[0] > base[0] && out_gi[0] <= base[0] + alb[0] + 1e-4f);
    // NaN inputs never corrupt output.
    float nan3[3] = { NAN, INFINITY, -1.0f };
    rt_composite_pbr_combine(base, alb, 0.5f, 0.3f, 0.5f, 1.0f, nan3, nan3, true, true, out_nan);
    assert(fabsf(out_nan[0] - base[0]) < 1e-5f);

    // DFG bounds sweep
    for (int r = 0; r <= 10; r++) {
        for (int n = 0; n <= 10; n++) {
            float sb[2];
            rt_composite_env_brdf_approx((float)n * 0.1f, (float)r * 0.1f, sb);
            assert(sb[0] >= 0.0f && sb[1] >= 0.0f && sb[0] + sb[1] <= 1.0001f);
        }
    }

    // 6. Bilateral weight
    assert(rt_composite_bilateral_weight(0.5f, 0.5f, n0, n0, 3u, 3u) > 0.99f);
    assert(rt_composite_bilateral_weight(0.5f, 0.5f, n0, n0, 3u, 4u) < 0.1f);
    assert(rt_composite_bilateral_weight(0.5f, 0.8f, n0, n0, 3u, 3u) < 0.01f);
    assert(rt_composite_bilateral_weight(0.5f, 0.5f, n0, n_perp, 3u, 3u) == 0.0f);
    assert(rt_composite_bilateral_weight(NAN, 0.5f, n0, n0, 3u, 3u) == 0.0f);
}

static void test_lifecycle_oom_and_pipeline(void) {
    mock_reset();
    RtDeviceCaps caps = { .supported = true, .debug_labels = true };
    RtDispatch disp = { .cmd_begin_label = mock_label_begin, .cmd_end_label = mock_label_end };
    RtConfig cfg;
    rt_config_defaults(&cfg);
    cfg.rt_gi = true;
    cfg.rt_reflections = true;
    cfg.half_res = true;

    // Denoise OOM rollback leaves zero leaks
    RtDenoise *dn = rt_denoise_create();
    assert(rt_denoise_init(dn, &caps, &disp, &cfg));
    g_mock.fail_image_countdown = 4u;
    assert(rt_denoise_resize(dn, 640u, 360u, true) == false);
    assert_no_leaks();
    g_mock.fail_image_countdown = 0u;
    assert(rt_denoise_resize(dn, 640u, 360u, true) == true);
    rt_denoise_reset(dn);
    assert(rt_denoise_stats(dn)->history_resets >= 2u);
    assert(rt_denoise_resize(dn, 1280u, 720u, false) == true);
    assert(rt_denoise_stats(dn)->trace_width == 1280u);

    // Every intermediate filter must publish variance. Neither final pass needs it.
    RtDenoiseInput input = {
        .depth_view = (VkImageView)(uintptr_t)1, .normal_view = (VkImageView)(uintptr_t)2,
        .material_etc_view = (VkImageView)(uintptr_t)3, .raw_gi_view = (VkImageView)(uintptr_t)4,
        .raw_refl_view = (VkImageView)(uintptr_t)5, .do_gi = true, .do_refl = true,
    };
    RtConfig filters = cfg;
    filters.half_res = false;
    filters.svfg_atrous_gi = 3;
    filters.svfg_atrous_refl = 1;
    g_mock.track_atrous = true;
    assert(rt_denoise_record(dn, (VkCommandBuffer)(uintptr_t)7, &input, &filters));
    g_mock.track_atrous = false;
    const int32_t expected[] = {1, 1, 0, 0};
    assert(g_mock.atrous_count == 4 && !memcmp(g_mock.write_variance, expected, sizeof(expected)));
    rt_denoise_free(dn);
    assert_no_leaks();

    // Composite OOM rollback leaves zero leaks
    RtComposite *cmp = rt_composite_create();
    assert(rt_composite_init(cmp, &caps, &disp, &cfg));
    g_mock.fail_image_countdown = 2u;
    assert(rt_composite_resize(cmp, 640u, 360u, true) == false);
    assert_no_leaks();
    g_mock.fail_image_countdown = 0u;
    assert(rt_composite_resize(cmp, 640u, 360u, true));
    RtCompositeInput ci = {
        .depth_view = (VkImageView)(uintptr_t)1, .normal_view = (VkImageView)(uintptr_t)2,
        .material_etc_view = (VkImageView)(uintptr_t)3, .lighting_view = (VkImageView)(uintptr_t)4,
        .den_gi_view = (VkImageView)(uintptr_t)5, .shadow_view = (VkImageView)(uintptr_t)6,
        .do_gi = true, .sun_dir = {0, 1, 0, 0.1f}, .sun_color = {7, 6, 5, 1}
    };
    ci.mv_view = (VkImageView)(uintptr_t)8;
    const uint32_t frames[] = { 1, 2, 4, 5, 6, 7 };
    for (int pass = 0; pass < 6; ++pass) {
        ci.frame_index = frames[pass];
        if (pass == 3) assert(rt_composite_resize(cmp, 800u, 450u, true));
        ci.reset_history = pass == 4;
        if (pass == 5) ci.mv_view = VK_NULL_HANDLE;
        VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)7;
        assert(rt_composite_record_upsample(cmp, cmd, &ci, &cfg));
        assert(rt_composite_record_pbr(cmp, cmd, &ci, &cfg));
        assert(((composite_uniform.flags[0] & RT_COMP_FLAG_HISTORY) != 0) == (pass == 1));
        assert(composite_shadow == (pass ? vk_dummy_view(0) : ci.shadow_view));
        assert(composite_uniform.sun_color[3] == (pass ? 0.0f : 1.0f));
        assert(composite_uniform.sun_color[0] == 7.0f && composite_uniform.sun_dir[3] == 0.1f);
        ci.shadow_view = VK_NULL_HANDLE;
    }
    rt_composite_free(cmp);
    assert_no_leaks();

    // Lazy resize when RT is disabled allocates zero GPU images.
    mock_reset();
    RtConfig off_cfg;
    rt_config_defaults(&off_cfg);
    assert(rt_init_with(&caps, &disp, &off_cfg));
    assert(!rt_active());
    rt_on_resize(1280u, 720u);
    assert(g_mock.live_images == 0u);
    rt_shutdown();
    assert_no_leaks();

    // Full orchestrator execution across frames + depth-stencil aspect mask + debug views + shutdown
    mock_reset();
    setenv("XCDE_RT_TIMING", "1", 1);
    cfg.debug_view = DEBUG_RT_GI_DENOISED;
    assert(rt_init_with(&caps, &disp, &cfg));
    assert(rt_active() == true);
    assert(rt_capturing_scene() == true);

    TexBackend depth = { (VkImage)1, VK_FORMAT_D32_SFLOAT_S8_UINT, 320, 180,
                         VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, (VkImageView)11 };
    TexBackend norm  = { (VkImage)2, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 320, 180, VK_IMAGE_ASPECT_COLOR_BIT, 0, (VkImageView)12 };
    TexBackend etc   = { (VkImage)3, VK_FORMAT_R8G8B8A8_UNORM, 320, 180, VK_IMAGE_ASPECT_COLOR_BIT, 0, (VkImageView)13 };
    TexBackend alb   = { (VkImage)4, VK_FORMAT_R8G8B8A8_UNORM, 320, 180, VK_IMAGE_ASPECT_COLOR_BIT, 0, (VkImageView)14 };
    TexBackend light = { (VkImage)5, VK_FORMAT_R16G16B16A16_SFLOAT, 320, 180, VK_IMAGE_ASPECT_COLOR_BIT, 0, (VkImageView)15 };
    RtGbufferInput gb = {
        .depth = &depth, .normal = &norm, .material_etc = &etc,
        .albedo = &alb, .lighting = &light,
        .camera = {
            .view = { 1,0,0,0, 0,1,0,0, 0,0,1,0 },
            .proj = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 },
            .viewproj = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 },
            .ok = true,
        },
        .frame_index = 1u,
    };
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0xCAFEu;
    unsigned before_upload = upload_flushes;
    rt_execute_frame(cb, &gb);
    assert(upload_flushes >= before_upload + 2); // denoise and composite uniforms
    assert(!g_mock.saw_stencil_aspect); // depth-stencil must be sampled with DEPTH_BIT only
    assert(g_mock.drain_calls >= 1u);
    assert(rt_debug_present_view() != VK_NULL_HANDLE);
    assert(g_mock.end_pass_calls == 1u);
    assert(g_mock.ext_state_calls == 1u);
    assert(g_mock.label_begins == g_mock.label_ends && g_mock.label_begins >= 4u);
    assert(g_mock.dispatch_calls > 0u);
    gb.frame_index = 2u;
    rt_execute_frame(cb, &gb);
    assert(rt_pipeline_stats()->frames_executed == 2u);

    // Direct debug views (DIAG_TRAVERSAL & RAW_HIT_RADIANCE) prepare & finish debug image properly.
    cfg.debug_view = DEBUG_RT_HIT_NORMALS;
    rt_set_config(&cfg);
    gb.frame_index = 3u;
    rt_execute_frame(cb, &gb);
    assert(rt_debug_present_view() != VK_NULL_HANDLE);

    cfg.debug_view = DEBUG_RT_RAW_HIT_RADIANCE;
    rt_set_config(&cfg);
    gb.frame_index = 4u;
    rt_execute_frame(cb, &gb);
    assert(rt_debug_present_view() != VK_NULL_HANDLE);

    // With reflections off, shadow rays still need the rigid placement that
    // leaves the view. Dynamic and water instances must never be restored.
    cfg.rt_reflections = false;
    cfg.debug_view = DEBUG_RT_OFF;
    rt_set_config(&cfg);
    RtDrawCapture rigid = { .mesh_key = 123, .is_opaque = true, .albedo_tex = &alb };
    rt_identity_transform3x4(rigid.transform);
    for (gb.frame_index = 5; gb.frame_index <= 8; ++gb.frame_index) {
        rt_begin_capture_frame(gb.frame_index);
        rigid.rigid_environment = true;
        rigid.transform[3] = 4.0f;
        rt_capture_draw(&rigid);
        if (gb.frame_index < 8) {
            rigid.transform[3] = 8.0f;
            rt_capture_draw(&rigid);
            rigid.transform[3] = 12.0f;
            rigid.is_dynamic = true;
            rt_capture_draw(&rigid);
            rigid.is_dynamic = false;
            rigid.transform[3] = 16.0f;
            rigid.surface.known = RT_WATER_TINT;
            rt_capture_draw(&rigid);
            rigid.surface.known = 0;
        }
        rt_execute_frame(cb, &gb);
        assert(rt_pipeline_stats()->retained_instances == (gb.frame_index == 8 ? 1u : 0u));
    }
    rt_texture_gone(&alb);
    rt_execute_frame(cb, &gb);
    assert(rt_pipeline_stats()->retained_instances == 0);

    // Keep returning old non-null views even when recording fails.
    cfg.rt_reflections = true;
    rt_set_config(&cfg);
    g_mock.fail_gi = g_mock.fail_reflections = true;
    unsigned dispatches = g_mock.dispatch_calls;
    rt_execute_frame(cb, &gb);
    assert(g_mock.dispatch_calls == dispatches);
    RtFrameEffects fx = rt_finish_frame();
    assert(!fx.gi && !fx.reflections && !fx.shadows);

    g_mock.fail_reflections = false;
    cfg.debug_view = DEBUG_RT_GI_DENOISED;
    rt_set_config(&cfg);
    rt_execute_frame(cb, &gb);
    assert(!rt_debug_present_view());
    fx = rt_finish_frame();
    assert(!fx.gi && fx.reflections && !fx.shadows);

    cfg.debug_view = DEBUG_RT_OFF;
    rt_set_config(&cfg);
    g_mock.fail_gi = false;
    g_mock.fail_shadow = g_mock.fail_reflections = true;
    rt_execute_frame(cb, &gb);
    fx = rt_finish_frame();
    assert(fx.gi && !fx.reflections && !fx.shadows);

    g_mock.fail_upload = true;
    dispatches = g_mock.dispatch_calls;
    rt_execute_frame(cb, &gb);
    assert(g_mock.dispatch_calls == dispatches);
    g_mock.fail_upload = g_mock.fail_shadow = g_mock.fail_reflections = false;
    g_mock.fail_descriptors = true;
    rt_execute_frame(cb, &gb);
    fx = rt_finish_frame();
    assert(!fx.gi && !fx.reflections && !fx.shadows);
    g_mock.fail_descriptors = false;
    rt_execute_frame(cb, &gb);
    fx = rt_finish_frame();
    assert(fx.gi && fx.reflections && fx.shadows);
    fx = rt_finish_frame();
    assert(!fx.gi && !fx.reflections && !fx.shadows);

    // Failing a live resize must not tear down outstanding pipelines or buffers.
    g_mock.fail_image_countdown = 2;
    cfg.half_res = !cfg.half_res;
    rt_set_config(&cfg);
    assert(!rt_active() && rt_pipeline_stats()->disabled_oom);
    completed_seq = 11;
    rt_reset();
    rt_finish_frame();
    assert(g_mock.live_buffers > 0);
    completed_seq = 12;
    rt_finish_frame();
    assert_no_leaks();
    assert(!rt_active() && rt_pipeline_stats()->disabled_oom);
    rt_shutdown();
    assert_no_leaks();
    unsetenv("XCDE_RT_TIMING");
}

static void compile_shader_check(shaderc_compiler_t comp, RtShaderId id,
                                 shaderc_target_env env, uint32_t env_ver,
                                 shaderc_spirv_version spv_ver) {
    char src[65536];
    assert(rt_shader_source(id, src, sizeof(src)));
    shaderc_compile_options_t opt = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(opt, env, env_ver);
    shaderc_compile_options_set_target_spirv(opt, spv_ver);
    shaderc_compile_options_set_optimization_level(opt, shaderc_optimization_level_performance);
    shaderc_compilation_result_t res = shaderc_compile_into_spv(
        comp, src, strlen(src), shaderc_compute_shader, rt_shader_name(id), "main", opt);
    if (shaderc_result_get_compilation_status(res) != shaderc_compilation_status_success ||
        shaderc_result_get_num_warnings(res) != 0u) {
        fprintf(stderr, "Shader %s failed (spv=%u): %s\n",
                rt_shader_name(id), (unsigned)spv_ver, shaderc_result_get_error_message(res));
        assert(0);
    }
    assert(shaderc_result_get_length(res) > 0u);
    shaderc_result_release(res);
    shaderc_compile_options_release(opt);
}

static void test_phase4_shaders(void) {
    static const RtShaderId ids[7] = {
        RT_SHD_MV_GEN,
        RT_SHD_SVGF_TEMPORAL_GI,
        RT_SHD_SVGF_TEMPORAL_REFL,
        RT_SHD_SVGF_ATROUS_GI,
        RT_SHD_SVGF_ATROUS_REFL,
        RT_SHD_BILATERAL_UPSAMPLE,
        RT_SHD_PBR_COMPOSITE,
    };
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    assert(comp != NULL);
    for (size_t i = 0u; i < 7u; i++) {
        compile_shader_check(comp, ids[i], shaderc_target_env_vulkan,
                             shaderc_env_version_vulkan_1_2, shaderc_spirv_version_1_5);
        compile_shader_check(comp, ids[i], shaderc_target_env_vulkan,
                             shaderc_env_version_vulkan_1_3, shaderc_spirv_version_1_6);
    }
    shaderc_compiler_release(comp);
}

int main(void) {
    test_math_and_energy_conservation();
    test_lifecycle_oom_and_pipeline();
    test_phase4_shaders();
    printf("PASS: test_rt_denoise (math + energy + lifecycle/OOM + pipeline + 7 shaders x SPIR-V 1.5/1.6)\n");
    return 0;
}
