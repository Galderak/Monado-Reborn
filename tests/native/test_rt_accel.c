// Standalone unit & shader compilation tests for Phase 1 (rt_common.h, rt_shaders.h, rt_accel.c).
#define _POSIX_C_SOURCE 200809L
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
#include "vulkan/rt_shaders.h"
#include "vulkan/rt_skin.h"

// ---- Minimal mock runtime & Vulkan layer for RT_STANDALONE_TEST ----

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
    uint64_t pending_seq;
    uint64_t completed_seq;
    uint32_t live_buffers;
    uint32_t live_as;
    uint32_t live_query_pools;
    uint32_t drain_calls;
    uint32_t last_drain_before_as_cmd;
    uint32_t largest_batch;
    uint32_t as_build_calls;
    uint32_t blas_build_calls;
    uint32_t blas_refit_calls;
    uint32_t tlas_build_calls;
    uint32_t copy_as_calls;
    uint32_t write_as_props_calls;
    uint32_t label_begin_calls;
    uint32_t label_end_calls;
    uint32_t copy_buf_calls;
    VkDeviceSize last_vb_copy_src_off;
    uint32_t barrier_calls;
    bool saw_tlas_to_compute_barrier;
    bool scratch_align_ok;
    uint64_t checked_scratch_align;
    uint64_t mock_compact_size;
    VkQueryResultFlags last_qr_flags;
    bool fail_next_alloc;
    void *mapped_ptrs[256];
    VkBuffer mapped_bufs[256];
    uint32_t mapped_count;
} MockState;

static MockState g_mock;
RtTestVkG g_vk;

static void mock_reset(uint64_t scratch_align) {
    memset(&g_mock, 0, sizeof(g_mock));
    g_mock.next_id = 1;
    g_mock.next_bda = 0x10000000ull;
    g_mock.pending_seq = 1;
    g_mock.completed_seq = 0;
    g_mock.scratch_align_ok = true;
    g_mock.checked_scratch_align = scratch_align;
    g_mock.mock_compact_size = 512;
}

static void *mock_find_mapped(VkBuffer buf) {
    for (uint32_t i = 0; i < g_mock.mapped_count; i++) {
        if (g_mock.mapped_bufs[i] == buf) return g_mock.mapped_ptrs[i];
    }
    return NULL;
}

static void mock_free_mapped(VkBuffer buf) {
    for (uint32_t i = 0; i < g_mock.mapped_count; i++) {
        if (g_mock.mapped_bufs[i] == buf) {
            free(g_mock.mapped_ptrs[i]);
            g_mock.mapped_ptrs[i] = g_mock.mapped_ptrs[g_mock.mapped_count - 1];
            g_mock.mapped_bufs[i] = g_mock.mapped_bufs[g_mock.mapped_count - 1];
            g_mock.mapped_count--;
            return;
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL mock_barrier2(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    (void)cb;
    g_mock.barrier_calls++;
    if (!dep) return;
    for (uint32_t i = 0; i < dep->memoryBarrierCount; i++) {
        const VkMemoryBarrier2 *mb = &dep->pMemoryBarriers[i];
        if ((mb->srcStageMask & VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR) &&
            (mb->srcAccessMask & VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR) &&
            (mb->dstStageMask & VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) &&
            (mb->dstAccessMask & VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR) &&
            (mb->dstAccessMask & VK_ACCESS_2_SHADER_READ_BIT)) {
            g_mock.saw_tlas_to_compute_barrier = true;
        }
    }
}

void vkq_drain(void) {
    g_mock.drain_calls++;
}

uint64_t vk_pending_seq(void) {
    return g_mock.pending_seq;
}

uint64_t vk_completed_seq(void) {
    return g_mock.completed_seq;
}

VkResult vkm_buffer(const VkBufferCreateInfo *bi, const VmaAllocationCreateInfo *ai, int cls,
                    const char *what, VkBuffer *buf, VmaAllocation *mem, VmaAllocationInfo *info) {
    (void)cls;
    (void)what;
    if (g_mock.fail_next_alloc) {
        g_mock.fail_next_alloc = false;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    VkBuffer handle = (VkBuffer)(uintptr_t)(g_mock.next_id++);
    *buf = handle;
    *mem = (VmaAllocation)(uintptr_t)(g_mock.next_id++);
    g_mock.live_buffers++;
    if (info) {
        memset(info, 0, sizeof(*info));
        if (ai && (ai->flags & 0x00000004u)) { // MAPPED_BIT
            void *p = calloc(1, (size_t)bi->size);
            assert(p != NULL);
            assert(g_mock.mapped_count < 256);
            g_mock.mapped_bufs[g_mock.mapped_count] = handle;
            g_mock.mapped_ptrs[g_mock.mapped_count] = p;
            g_mock.mapped_count++;
            info->pMappedData = p;
        }
    }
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
    assert(g_mock.live_buffers > 0);
    g_mock.live_buffers--;
    if (mock_find_mapped(buf)) mock_free_mapped(buf);
}

void vk_defer_buffer(VkBuffer buf, VmaAllocation mem) {
    rt_test_destroy_buffer(buf, mem);
}

void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer buf, VmaAllocation mem) {
    (void)allocator;
    rt_test_destroy_buffer(buf, mem);
}

VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name) {
    (void)src;
    (void)stage;
    (void)name;
    return VK_NULL_HANDLE;
}

void rt_test_cmd_copy_buffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst,
                             uint32_t count, const VkBufferCopy *regions) {
    (void)cb; (void)dst;
    if (count > 0u && regions && src == (VkBuffer)(uintptr_t)0xAA01) {
        g_mock.last_vb_copy_src_off = regions[0].srcOffset;
    }
    g_mock.copy_buf_calls++;
}

void rt_test_cmd_reset_query_pool(VkCommandBuffer cb, VkQueryPool qp, uint32_t first, uint32_t count) {
    (void)cb; (void)qp; (void)first; (void)count;
}

VkResult rt_test_get_query_pool_results(VkDevice dev, VkQueryPool qp, uint32_t first, uint32_t count,
                                        size_t data_size, void *data, VkDeviceSize stride,
                                        VkQueryResultFlags flags) {
    (void)dev; (void)qp; (void)first; (void)count; (void)stride;
    g_mock.last_qr_flags = flags;
    if (data_size >= sizeof(uint64_t) && data) {
        memcpy(data, &g_mock.mock_compact_size, sizeof(uint64_t));
        return VK_SUCCESS;
    }
    return VK_NOT_READY;
}

VkResult rt_test_create_query_pool(VkDevice dev, const VkQueryPoolCreateInfo *ci, VkQueryPool *out) {
    (void)dev; (void)ci;
    *out = (VkQueryPool)(uintptr_t)(g_mock.next_id++);
    g_mock.live_query_pools++;
    return VK_SUCCESS;
}

void rt_test_destroy_query_pool(VkDevice dev, VkQueryPool qp) {
    (void)dev;
    if (qp == VK_NULL_HANDLE) return;
    assert(g_mock.live_query_pools > 0);
    g_mock.live_query_pools--;
}

// Stub Vulkan loader entrypoints referenced by rt_diag_ensure_pipeline/record_diag/destroy (no libvulkan needed).
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *o) { (void)d; (void)ci; (void)a; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineLayout *o) { (void)d; (void)ci; (void)a; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *o) { (void)d; (void)pc; (void)n; (void)ci; (void)a; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d, VkPipeline h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d, VkShaderModule h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice d, const VkSamplerCreateInfo *ci, const VkAllocationCallbacks *a, VkSampler *o) { (void)d; (void)ci; (void)a; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice d, VkSampler h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *o) { (void)d; (void)ci; (void)a; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *o) { (void)d; (void)ai; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc, const VkCopyDescriptorSet *c) { (void)d; (void)nw; (void)w; (void)nc; (void)c; }
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) { (void)cb; (void)bp; (void)p; }
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout l, uint32_t fs, uint32_t sc, const VkDescriptorSet *s, uint32_t dc, const uint32_t *o) { (void)cb; (void)bp; (void)l; (void)fs; (void)sc; (void)s; (void)dc; (void)o; }
VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cb, VkPipelineLayout l, VkShaderStageFlags sf, uint32_t off, uint32_t sz, const void *v) { (void)cb; (void)l; (void)sf; (void)off; (void)sz; (void)v; }
VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) { (void)cb; (void)x; (void)y; (void)z; }

static VKAPI_ATTR VkResult VKAPI_CALL mock_create_as(
    VkDevice dev, const VkAccelerationStructureCreateInfoKHR *ci,
    const VkAllocationCallbacks *alloc, VkAccelerationStructureKHR *out) {
    (void)dev; (void)ci; (void)alloc;
    *out = (VkAccelerationStructureKHR)(uintptr_t)(g_mock.next_id++);
    g_mock.live_as++;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL mock_destroy_as(
    VkDevice dev, VkAccelerationStructureKHR as, const VkAllocationCallbacks *alloc) {
    (void)dev; (void)alloc;
    if (as == VK_NULL_HANDLE) return;
    assert(g_mock.live_as > 0);
    g_mock.live_as--;
}

static VKAPI_ATTR void VKAPI_CALL mock_get_build_sizes(
    VkDevice dev, VkAccelerationStructureBuildTypeKHR type,
    const VkAccelerationStructureBuildGeometryInfoKHR *info,
    const uint32_t *max_prims, VkAccelerationStructureBuildSizesInfoKHR *out) {
    (void)dev; (void)type;
    uint32_t prims = max_prims ? max_prims[0] : 1u;
    out->accelerationStructureSize = rt_align_up(2048ull + (uint64_t)prims * 64ull, 256ull);
    // Deliberately unaligned scratch sizes to verify rt_accel honors minAccelerationStructureScratchOffsetAlignment.
    out->buildScratchSize = 512ull + (uint64_t)prims * 13ull;
    out->updateScratchSize = (info && info->type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR)
        ? (256ull + (uint64_t)prims * 7ull) : 256ull;
}

static VKAPI_ATTR void VKAPI_CALL mock_cmd_build_as(
    VkCommandBuffer cb, uint32_t count,
    const VkAccelerationStructureBuildGeometryInfoKHR *infos,
    const VkAccelerationStructureBuildRangeInfoKHR *const *ranges) {
    (void)cb;
    assert(g_mock.drain_calls > 0);
    if (count > g_mock.largest_batch) g_mock.largest_batch = count;
    for (uint32_t i = 0; i < count; ++i) {
        assert(ranges[i] && ranges[i]->primitiveCount);
        if (!i) continue;
        assert(infos[i].type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
        assert(infos[i].scratchData.deviceAddress > infos[i-1].scratchData.deviceAddress);
        assert(infos[i].pGeometries != infos[i-1].pGeometries);
        assert(infos[i].dstAccelerationStructure != infos[i-1].dstAccelerationStructure);
    }
    for (uint32_t i = 0; i < count; i++) {
        g_mock.as_build_calls++;
        if (g_mock.checked_scratch_align > 1) {
            if ((infos[i].scratchData.deviceAddress % g_mock.checked_scratch_align) != 0) {
                g_mock.scratch_align_ok = false;
            }
        }
        if (infos[i].type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
            g_mock.tlas_build_calls++;
        } else if (infos[i].mode == VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR) {
            assert(infos[i].srcAccelerationStructure == infos[i].dstAccelerationStructure);
            g_mock.blas_refit_calls++;
        } else {
            g_mock.blas_build_calls++;
        }
    }
}

static VKAPI_ATTR void VKAPI_CALL mock_cmd_copy_as(
    VkCommandBuffer cb, const VkCopyAccelerationStructureInfoKHR *info) {
    (void)cb;
    assert(g_mock.drain_calls > 0);
    assert(info->mode == VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR);
    g_mock.copy_as_calls++;
}

static VKAPI_ATTR void VKAPI_CALL mock_cmd_write_as_props(
    VkCommandBuffer cb, uint32_t count, const VkAccelerationStructureKHR *as,
    VkQueryType qtype, VkQueryPool qp, uint32_t first) {
    (void)cb; (void)count; (void)as; (void)qp; (void)first;
    assert(g_mock.drain_calls > 0);
    assert(qtype == VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR);
    g_mock.write_as_props_calls++;
}

static VKAPI_ATTR VkDeviceAddress VKAPI_CALL mock_get_as_addr(
    VkDevice dev, const VkAccelerationStructureDeviceAddressInfoKHR *info) {
    (void)dev;
    return 0x80000000ull + ((uint64_t)(uintptr_t)info->accelerationStructure << 8);
}

static VKAPI_ATTR VkDeviceAddress VKAPI_CALL mock_get_buf_addr(
    VkDevice dev, const VkBufferDeviceAddressInfo *info) {
    (void)dev;
    return g_mock.next_bda + ((uint64_t)(uintptr_t)info->buffer << 12);
}

static VKAPI_ATTR void VKAPI_CALL mock_begin_label(VkCommandBuffer cb, const VkDebugUtilsLabelEXT *lbl) {
    (void)cb; (void)lbl;
    assert(g_mock.drain_calls > 0);
    g_mock.label_begin_calls++;
}

static VKAPI_ATTR void VKAPI_CALL mock_end_label(VkCommandBuffer cb) {
    (void)cb;
    g_mock.label_end_calls++;
}

static RtDeviceCaps make_caps(uint32_t scratch_align) {
    RtDeviceCaps c = {
        .supported = true,
        .buffer_device_address = true,
        .descriptor_indexing = true,
        .scalar_block_layout = true,
        .debug_labels = true,
        .min_scratch_alignment = scratch_align,
        .max_bindless_textures = 1024u,
        .max_primitive_count = 1000000ull,
        .max_instance_count = 4096ull,
    };
    return c;
}

static RtDispatch make_dispatch(void) {
    RtDispatch d = {
        .create_as = mock_create_as,
        .destroy_as = mock_destroy_as,
        .get_build_sizes = mock_get_build_sizes,
        .cmd_build_as = mock_cmd_build_as,
        .cmd_copy_as = mock_cmd_copy_as,
        .cmd_write_as_props = mock_cmd_write_as_props,
        .get_as_address = mock_get_as_addr,
        .get_buf_address = mock_get_buf_addr,
        .cmd_begin_label = mock_begin_label,
        .cmd_end_label = mock_end_label,
    };
    return d;
}

static RtDrawCapture make_draw(uint64_t key, uint32_t vcount, uint32_t icount,
                               bool is_dynamic, bool is_opaque, float tx, float ty, float tz) {
    RtDrawCapture d;
    memset(&d, 0, sizeof(d));
    d.mesh_key = key;
    d.vb = (VkBuffer)(uintptr_t)0xAA01;
    d.ib = icount ? (VkBuffer)(uintptr_t)0xBB01 : VK_NULL_HANDLE;
    d.vertex_count = vcount;
    d.vertex_stride = 32u;
    d.pos_offset = 0u;
    d.normal_offset = 12u;
    d.uv_offset = 24u;
    d.pos_format = VK_FORMAT_R32G32B32_SFLOAT;
    d.index_count = icount;
    d.index_type = icount ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_NONE_KHR;
    d.is_dynamic = is_dynamic;
    d.is_opaque = is_opaque;
    rt_identity_transform3x4(d.transform);
    d.transform[3] = tx;
    d.transform[7] = ty;
    d.transform[11] = tz;
    return d;
}

// ---- Unit tests ----

static void test_layout_and_alignment(void) {
    assert(sizeof(RtInstanceMeta) == 264);
    assert(offsetof(RtInstanceMeta, maps) == 64);
    assert(offsetof(RtInstanceMeta, known) == 120);
    assert(offsetof(RtInstanceMeta, layer) == 124);
    assert(offsetof(RtInstanceMeta, vb_bda) == 0);
    assert(offsetof(RtInstanceMeta, ib_bda) == 8);
    assert(offsetof(RtInstanceMeta, vertex_stride) == 16);
    assert(offsetof(RtInstanceMeta, normal_offset) == 20);
    assert(offsetof(RtInstanceMeta, uv_offset) == 24);
    assert(offsetof(RtInstanceMeta, index_type_flags) == 28);
    assert(offsetof(RtInstanceMeta, albedo_tex_idx) == 32);
    assert(offsetof(RtInstanceMeta, material_tex_idx) == 36);
    assert(offsetof(RtInstanceMeta, base_color_rgba8) == 40);
    assert(offsetof(RtInstanceMeta, rough_metal_emissive_packed) == 44);
    assert(offsetof(RtInstanceMeta, pos_offset) == 48);
    assert(offsetof(RtInstanceMeta, reserved) == 52);

    assert(DEBUG_RT_OFF == 0);
    assert(DEBUG_FINAL_COMPOSITE == 10);
    assert(DEBUG_RT_COUNT == 11);

    assert(rt_align_up(0, 256) == 0);
    assert(rt_align_up(1, 256) == 256);
    assert(rt_align_up(256, 256) == 256);
    assert(rt_align_up(257, 256) == 512);
    assert(rt_align_up(13, 1) == 13);
    assert(rt_align_up(13, 0) == 13);
    assert(rt_align_up(100, 128) == 128);
    assert(rt_align_up(10, 6) == 12);
    assert(rt_align_up(UINT64_MAX - 5, 256) == UINT64_MAX - 5);

    uint32_t rme = rt_pack_rme(0.5f, 1.0f, 2.0f);
    assert((rme & 0xFFu) == 128u);
    assert(((rme >> 8) & 0xFFu) == 255u);
    assert(((rme >> 16) & 0xFFFFu) == 0x4000u); // 2.0 in IEEE fp16

    // Current position follows the normal and UV. Never select the previous pose.
    uint32_t fm[] = {103, 106, 92, 37, 106, 106, 109, 109, 109, 37};
    uint32_t offsets[] = {12, 20, 32, 40, 0, 12, 0, 16, 32, 48};
    uint32_t bindings[] = {0, 0, 0, 0, 1, 1, 2, 2, 2, 2};
    uint32_t strides[] = {56, 24, 56}, divisors[] = {0, 0, 1};
    assert(rt_split_position(0x3ff, fm, bindings, offsets, strides, divisors) == 4);
    offsets[4] = 12;
    assert(!rt_split_position(0x3ff, fm, bindings, offsets, strides, divisors));
    uint32_t compact_fmt[] = {103, 106, 37, 106, 106, 109, 109, 109, 37};
    uint32_t compact_off[] = {12, 20, 32, 0, 12, 0, 16, 32, 48};
    uint32_t compact_bind[] = {0, 0, 0, 1, 1, 2, 2, 2, 2};
    strides[0] = 48;
    assert(rt_split_position(0x1ff, compact_fmt, compact_bind, compact_off, strides, divisors) == 3);
    compact_off[3] = 12;
    assert(!rt_split_position(0x1ff, compact_fmt, compact_bind, compact_off, strides, divisors));
    uint32_t short_fmt[] = {103, 37, 106, 106, 109, 109, 109, 37};
    uint32_t short_off[] = {12, 20, 0, 12, 0, 16, 32, 48};
    uint32_t short_bind[] = {0, 0, 1, 1, 2, 2, 2, 2};
    strides[0] = 36;
    assert(rt_split_position(0xff, short_fmt, short_bind, short_off, strides, divisors) == 2);
    short_bind[4] = 1;
    assert(!rt_split_position(0xff, short_fmt, short_bind, short_off, strides, divisors));
    uint32_t packed_bind[] = {0, 0, 0, 0, 0, 1, 1, 1, 1};
    uint32_t packed_off[] = {12, 20, 32, 40, 0, 0, 16, 32, 48};
    uint32_t packed_fmt[] = {103, 106, 92, 37, 106, 109, 109, 109, 37};
    uint32_t packed_stride[] = {44, 56}, packed_div[] = {0, 1};
    assert(rt_interleaved_foliage(0x1ff, packed_fmt, packed_bind, packed_off, packed_stride, packed_div));
    packed_off[4] = 12;
    assert(!rt_interleaved_foliage(0x1ff, packed_fmt, packed_bind, packed_off, packed_stride, packed_div));
    uint32_t sf[] = {81, 103, 106, 37, 106}, sb[] = {0, 0, 2, 2, 2};
    uint32_t so[] = {0, 4, 0, 12, 16}, ss[] = {12, 0, 32}, sd[] = {0, 0, 0};
    assert(rt_skin_position(0x125e36f7063636cfull, 31, sf, sb, so, ss, sd) == 2);
    assert(!rt_skin_position(0, 31, sf, sb, so, ss, sd));
    sd[2] = 1;
    assert(!rt_skin_position(0x125e36f7063636cfull, 31, sf, sb, so, ss, sd));

    // Vertex attribute format encoding & packing.
    assert(rt_encode_attr_fmt(VK_FORMAT_R32G32B32_SFLOAT) == RT_ATTR_FMT_R32G32B32_F);
    assert(rt_encode_attr_fmt(VK_FORMAT_R16G16B16A16_SFLOAT) == RT_ATTR_FMT_R16G16B16A16_F);
    assert(rt_encode_attr_fmt(VK_FORMAT_A2B10G10R10_SNORM_PACK32) == RT_ATTR_FMT_A2B10G10R10_SNORM);
    assert(rt_encode_attr_fmt(VK_FORMAT_R8G8B8A8_SNORM) == RT_ATTR_FMT_R8G8B8A8_SNORM);
    assert(rt_encode_attr_fmt(VK_FORMAT_R16G16_SFLOAT) == RT_ATTR_FMT_R16G16_F);
    assert(rt_encode_attr_fmt(VK_FORMAT_R16G16_UNORM) == RT_ATTR_FMT_R16G16_UNORM);
    assert(rt_encode_attr_fmt(VK_FORMAT_R32_UINT) == RT_ATTR_FMT_NONE);
    assert(rt_pos_format_as_supported(VK_FORMAT_R32G32B32_SFLOAT));
    assert(rt_pos_format_as_supported(VK_FORMAT_R16G16B16A16_SFLOAT));
    assert(!rt_pos_format_as_supported(VK_FORMAT_R8G8B8A8_UNORM));
    uint32_t packed_fmts = rt_pack_attr_fmts(VK_FORMAT_R32G32B32_SFLOAT,
                                             VK_FORMAT_A2B10G10R10_SNORM_PACK32,
                                             VK_FORMAT_R16G16_SFLOAT);
    assert((packed_fmts & 0xFu) == RT_ATTR_FMT_R32G32B32_F);
    assert(((packed_fmts >> 4) & 0xFu) == RT_ATTR_FMT_A2B10G10R10_SNORM);
    assert(((packed_fmts >> 8) & 0xFu) == RT_ATTR_FMT_R16G16_F);

    // View->world inverse rotation quaternion round-trip.
    {
        const float id_v[12] = { 1,0,0,5, 0,1,0,-3, 0,0,1,9 };
        float q[4];
        rt_view3x4_inv_rot_quat(id_v, q);
        assert(fabsf(q[0]) < 1e-5f && fabsf(q[1]) < 1e-5f && fabsf(q[2]) < 1e-5f && fabsf(fabsf(q[3]) - 1.0f) < 1e-5f);

        // 90 deg rotation around Y: world->view maps (1,0,0)->(0,0,-1), (0,0,1)->(1,0,0)
        // So inverse (view->world) must map view (0,0,-1)->(1,0,0) and (1,0,0)->(0,0,1).
        const float rot_y[12] = { 0,0,1,0, 0,1,0,0, -1,0,0,0 };
        rt_view3x4_inv_rot_quat(rot_y, q);
        float ql = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
        assert(fabsf(ql - 1.0f) < 1e-5f);
        // Rotate v=(0,0,-1) by q: v + 2*cross(q.xyz, cross(q.xyz, v) + q.w*v)
        float v[3] = { 0.0f, 0.0f, -1.0f };
        float t[3] = {
            q[1]*v[2] - q[2]*v[1] + q[3]*v[0],
            q[2]*v[0] - q[0]*v[2] + q[3]*v[1],
            q[0]*v[1] - q[1]*v[0] + q[3]*v[2]
        };
        float out[3] = {
            v[0] + 2.0f * (q[1]*t[2] - q[2]*t[1]),
            v[1] + 2.0f * (q[2]*t[0] - q[0]*t[2]),
            v[2] + 2.0f * (q[0]*t[1] - q[1]*t[0])
        };
        assert(fabsf(out[0] - 1.0f) < 1e-4f && fabsf(out[1]) < 1e-4f && fabsf(out[2]) < 1e-4f);

        // NaN view matrix falls back to identity quaternion.
        const float nan_v[12] = { NAN,0,0,0, 0,1,0,0, 0,0,1,0 };
        rt_view3x4_inv_rot_quat(nan_v, q);
        assert(fabsf(q[3] - 1.0f) < 1e-6f);
    }
}

static void test_config_env(void) {
    unsetenv("XCDE_RT_GI");
    unsetenv("XCDE_RT_REFLECTIONS");
    unsetenv("XCDE_RT_DDGI");
    unsetenv("XCDE_RT_HALF_RES");
    unsetenv("XCDE_RT_ROUGHNESS_CUTOFF");
    unsetenv("XCDE_RT_REFLECTION_INTENSITY");
    unsetenv("XCDE_RT_ROUGH_REFLECTION_INTENSITY");
    unsetenv("XCDE_RT_DEBUG");

    RtConfig cfg;
    rt_config_defaults(&cfg);
    assert(!cfg.rt_gi);
    assert(!cfg.rt_reflections);
    assert(cfg.rt_ddgi);
    assert(cfg.half_res);
    assert(cfg.gi_intensity == 1.0f && cfg.shadow_strength == 1.0f);
    assert(cfg.reflection_intensity == 1.0f && cfg.rough_reflection_intensity == 1.0f);
    assert(fabsf(cfg.roughness_cutoff - 0.72f) < 1e-6f);
    assert(fabsf(cfg.firefly_clamp - 12.0f) < 1e-6f);
    assert(fabsf(cfg.ddgi_hysteresis - 0.97f) < 1e-6f);
    assert(cfg.ddgi_rays_per_probe == 32u);
    assert(cfg.svfg_atrous_gi == 3u);
    assert(cfg.svfg_atrous_refl == 2u);
    assert(cfg.debug_view == DEBUG_RT_OFF);

    setenv("XCDE_RT_GI", "1", 1);
    setenv("XCDE_RT_REFLECTIONS", "true", 1);
    setenv("XCDE_RT_DDGI", "0", 1);
    setenv("XCDE_RT_HALF_RES", "off", 1);
    setenv("XCDE_RT_ROUGHNESS_CUTOFF", "0.42", 1);
    setenv("XCDE_RT_GI_INTENSITY", "0", 1);
    setenv("XCDE_RT_SHADOW_STRENGTH", "1.75", 1);
    setenv("XCDE_RT_REFLECTION_INTENSITY", "0", 1);
    setenv("XCDE_RT_ROUGH_REFLECTION_INTENSITY", "1.5", 1);
    setenv("XCDE_RT_DEBUG", "2", 1);
    rt_config_apply_env(&cfg);
    assert(cfg.rt_gi);
    assert(cfg.rt_reflections);
    assert(!cfg.rt_ddgi);
    assert(!cfg.half_res);
    assert(fabsf(cfg.roughness_cutoff - 0.42f) < 1e-5f);
    assert(cfg.debug_view == DEBUG_RT_RAY_DISTANCE);
    assert(cfg.gi_intensity == 0.0f && cfg.shadow_strength == 1.75f);
    setenv("XCDE_RT_GI_INTENSITY", "3", 1);
    setenv("XCDE_RT_SHADOW_STRENGTH", "-1", 1);
    assert(cfg.reflection_intensity == 0.0f && cfg.rough_reflection_intensity == 1.5f);
    setenv("XCDE_RT_REFLECTION_INTENSITY", "2.5", 1);
    setenv("XCDE_RT_ROUGH_REFLECTION_INTENSITY", "nan", 1);

    setenv("XCDE_RT_ROUGHNESS_CUTOFF", "2.5", 1);
    setenv("XCDE_RT_DEBUG", "hit_normals", 1);
    rt_config_apply_env(&cfg);
    assert(fabsf(cfg.roughness_cutoff - 1.0f) < 1e-6f);
    assert(cfg.debug_view == DEBUG_RT_HIT_NORMALS);
    assert(cfg.gi_intensity == 2.0f && cfg.shadow_strength == 0.0f);
    unsetenv("XCDE_RT_GI_INTENSITY");
    unsetenv("XCDE_RT_SHADOW_STRENGTH");
    assert(cfg.reflection_intensity == 2.0f && cfg.rough_reflection_intensity == 1.5f);
    unsetenv("XCDE_RT_REFLECTION_INTENSITY");
    unsetenv("XCDE_RT_ROUGH_REFLECTION_INTENSITY");

    setenv("XCDE_RT_ROUGHNESS_CUTOFF", "nan", 1);
    setenv("XCDE_RT_DEBUG", "99", 1);
    rt_config_apply_env(&cfg);
    assert(fabsf(cfg.roughness_cutoff - 1.0f) < 1e-6f); // rejected invalid NaN
    assert(cfg.debug_view == DEBUG_RT_HIT_NORMALS);     // rejected out-of-range
}

static void test_accel_cache_compaction_refit_and_tlas(void) {
    const uint32_t scratch_align = 256u;
    mock_reset(scratch_align);
    g_vk.dev = (VkDevice)(uintptr_t)0x1234;
    g_vk.dispatch.barrier2 = mock_barrier2;

    RtDeviceCaps caps = make_caps(scratch_align);
    RtDispatch dispatch = make_dispatch();
    RtAccelDesc desc = {
        .max_blas_entries = 4u,
        .max_instances = 16u,
        .max_pending_compacts = 8u,
        .initial_scratch_bytes = 4096u,
    };

    RtAccel *a = rt_accel_create();
    assert(a != NULL);
    assert(rt_accel_init(a, &caps, &dispatch, &desc));
    assert(g_mock.live_query_pools == 0u); // lazy compaction pool: zero GPU allocs before first build
    assert(g_mock.live_buffers == 0u);
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)0x5678;

    // A translated, rotated camera must not move a stationary mesh in the TLAS.
    const float view[12] = {0,0,1,10, 0,1,0,20, -1,0,0,30};
    float mv[12] = {0,0,1,13, 0,1,0,22, -1,0,0,29};
    const float world[12] = {1,0,0,1, 0,1,0,2, 0,0,1,3};
    rt_unview_transform(mv, view);
    for (unsigned k = 0; k < 12; ++k) assert(fabsf(mv[k] - world[k]) < 1e-5f);

    // Frame 0: empty frame must NOT build TLAS.
    rt_accel_begin_frame(a, 0);
    assert(!rt_accel_build_tlas(a, cb));
    assert(rt_accel_tlas(a) == VK_NULL_HANDLE);
    assert(rt_accel_stats(a)->tlas_skipped_empty == 1u);
    assert(g_mock.tlas_build_calls == 0u);

    // Frame 1: 2 static instances sharing 1 BLAS + 1 dynamic instance.
    rt_accel_begin_frame(a, 1);
    g_mock.pending_seq = 10;
    RtDrawCapture s1 = make_draw(0x1001ull, 36, 36, false, true, 1.0f, 2.0f, 3.0f);
    RtDrawCapture s2 = make_draw(0x1001ull, 36, 36, false, false, -4.0f, 5.0f, -6.0f);
    s2.surface.known |= RT_WATER_TINT;
    s2.transform[0] = 0.0f; s2.transform[1] = -1.0f;
    s2.transform[4] = 1.0f; s2.transform[5] = 0.0f;
    RtDrawCapture dyn = make_draw(0x2001ull, 120, 120, true, true, 0.0f, 1.5f, 0.0f);
    // Test non-finite transform fallback to identity.
    dyn.transform[3] = NAN;

    assert(rt_accel_submit_draw(a, &s1) == 0);
    assert(rt_accel_submit_draw(a, &s2) == 1);
    assert(rt_accel_submit_draw(a, &dyn) == 2);
    assert(rt_accel_build_tlas(a, cb));

    assert(g_mock.scratch_align_ok);
    assert(g_mock.saw_tlas_to_compute_barrier);
    assert(g_mock.largest_batch == 2u);
    assert(g_mock.blas_build_calls == 2u); // 1 static + 1 dynamic
    assert(g_mock.tlas_build_calls == 2u);
    VkDeviceAddress water_address = rt_accel_water_address(a);
    assert(water_address && water_address != 0x80000000ull + ((uint64_t)(uintptr_t)rt_accel_tlas(a) << 8));
    assert(g_mock.write_as_props_calls == 1u); // static BLAS compaction query queued
    assert(g_mock.label_begin_calls == g_mock.label_end_calls);

    uint32_t inst_count = 0;
    const VkAccelerationStructureInstanceKHR *insts = rt_accel_packed_instances(a, &inst_count);
    assert(insts != NULL && inst_count == 3u);
    assert(insts[0].instanceCustomIndex == 0u && insts[0].mask == 0x0bu);
    assert(fabsf(insts[0].transform.matrix[0][3] - 1.0f) < 1e-6f);
    assert(fabsf(insts[0].transform.matrix[1][3] - 2.0f) < 1e-6f);
    assert(fabsf(insts[0].transform.matrix[2][3] - 3.0f) < 1e-6f);
    assert(insts[0].flags & VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR);
    assert(insts[1].instanceCustomIndex == 1u && insts[1].mask == 0x07u);
    assert(insts[1].flags & VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR);
    assert(insts[1].accelerationStructureReference == insts[0].accelerationStructureReference);
    assert(fabsf(insts[1].transform.matrix[0][1] - (-1.0f)) < 1e-6f);
    assert(fabsf(insts[1].transform.matrix[1][0] - 1.0f) < 1e-6f);
    // NaN transform fell back to identity.
    assert(fabsf(insts[2].transform.matrix[0][0] - 1.0f) < 1e-6f);
    assert(fabsf(insts[2].transform.matrix[0][3] - 0.0f) < 1e-6f);

    RtInstanceGeomInfo gi;
    assert(rt_accel_instance_geom(a, 0, &gi));
    assert(gi.vb_bda != 0u && gi.ib_bda != 0u && gi.vertex_stride == 32u);
    assert(gi.pos_format == VK_FORMAT_R32G32B32_SFLOAT);

    // Unsupported pos_format and negative base_vertex are rejected cleanly.
    {
        RtDrawCapture bad_fmt = make_draw(0x1098ull, 24, 24, false, true, 0.0f, 0.0f, 0.0f);
        bad_fmt.pos_format = VK_FORMAT_R8G8B8A8_UNORM;
        assert(rt_accel_submit_draw(a, &bad_fmt) == -1);
        RtDrawCapture bad_bv = make_draw(0x1097ull, 24, 24, false, true, 0.0f, 0.0f, 0.0f);
        bad_bv.base_vertex = -1;
        assert(rt_accel_submit_draw(a, &bad_bv) == -1);
    }

    // Frame 2: static build finished -> triggers async compaction copy; dynamic refits in-place.
    g_mock.completed_seq = 10;
    g_mock.pending_seq = 11;
    rt_accel_begin_frame(a, 2);
    assert(rt_accel_submit_draw(a, &s1) == 0);
    assert(rt_accel_submit_draw(a, &dyn) == 1);
    assert(rt_accel_build_tlas(a, cb));
    assert(rt_accel_water_address(a) == 0x80000000ull + ((uint64_t)(uintptr_t)rt_accel_tlas(a) << 8));
    assert(g_mock.copy_as_calls == 1u);
    assert(g_mock.last_qr_flags == VK_QUERY_RESULT_64_BIT);
    assert(g_mock.blas_refit_calls == 1u);
    assert(g_mock.blas_build_calls == 2u); // no rebuild for unchanged dynamic topology

    // Frame 3: dynamic vertex count grows -> triggers clean rebuild; old compacted AS released.
    g_mock.completed_seq = 11;
    g_mock.pending_seq = 12;
    rt_accel_begin_frame(a, 3);
    RtDrawCapture dyn_big = make_draw(0x2001ull, 240, 240, true, true, 0.0f, 1.5f, 0.0f);
    assert(rt_accel_submit_draw(a, &dyn_big) == 0);
    RtInstanceGeomInfo dyn_geom;
    assert(rt_accel_instance_geom(a, 0, &dyn_geom));
    assert(rt_accel_reuse_static(a, dyn_big.mesh_key, dyn_geom.generation, s1.transform, false) < 0);
    assert(rt_accel_reuse_static(a, s1.mesh_key, gi.generation + 1, s1.transform, false) < 0);
    assert(rt_accel_reuse_static(a, s1.mesh_key, gi.generation, s1.transform, false) == 1);
    assert(rt_accel_build_tlas(a, cb));
    assert(g_mock.blas_build_calls == 3u);
    insts = rt_accel_packed_instances(a, &inst_count);
    assert(inst_count == 2 && insts[1].mask == 0x0au && insts[1].instanceCustomIndex == 1);
    assert(insts[1].flags & VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR);
    assert(insts[1].transform.matrix[2][3] == 3.0f);
    assert(g_mock.scratch_align_ok);

    // Frame 4: cache LRU eviction (max_blas_entries = 4, currently 2 live).
    g_mock.completed_seq = 12;
    g_mock.pending_seq = 13;
    rt_accel_begin_frame(a, 4);
    for (uint64_t k = 0; k < 4; k++) {
        RtDrawCapture m = make_draw(0x3000ull + k, 18, 0, false, true, (float)k, 0.0f, 0.0f);
        assert(rt_accel_submit_draw(a, &m) >= 0);
    }
    assert(rt_accel_stats(a)->evictions == 2u);
    assert(rt_accel_reuse_static(a, s1.mesh_key, gi.generation, s1.transform, false) < 0);
    assert(rt_accel_stats(a)->blas_count == 4u);
    assert(rt_accel_build_tlas(a, cb));

    assert(g_mock.largest_batch == 4u);
    // Removing old slots must preserve lookups for the rest of each probe chain.
    uint64_t hits = rt_accel_stats(a)->cache_hits;
    rt_accel_begin_frame(a, 5);
    for (uint64_t k = 0; k < 4; ++k) {
        RtDrawCapture m = make_draw(0x3000ull + k, 18, 0, false, true, (float)k, 0, 0);
        assert(rt_accel_submit_draw(a, &m) >= 0);
    }
    assert(rt_accel_stats(a)->cache_hits == hits + 4);
    assert(rt_accel_stats(a)->evictions == 2u);

    // Frame 6: non-zero base_vertex offsets source VB copy and preserves attribute formats.
    g_mock.completed_seq = 13;
    g_mock.pending_seq = 14;
    rt_accel_begin_frame(a, 6);
    RtDrawCapture bv = make_draw(0x4001ull, 24, 24, false, true, 0.0f, 0.0f, 0.0f);
    bv.vb_off = 64u;
    bv.base_vertex = 4;
    bv.normal_format = VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    bv.uv_format = VK_FORMAT_R16G16_SFLOAT;
    int32_t bv_idx = rt_accel_submit_draw(a, &bv);
    assert(bv_idx == 0);
    assert(rt_accel_build_tlas(a, cb));
    assert(g_mock.last_vb_copy_src_off == 64u + 4u * 32u);
    RtInstanceGeomInfo gi_bv;
    assert(rt_accel_instance_geom(a, 0u, &gi_bv));
    assert(gi_bv.normal_format == VK_FORMAT_A2B10G10R10_SNORM_PACK32);
    assert(gi_bv.uv_format == VK_FORMAT_R16G16_SFLOAT);

    // Scene reload reset & full destroy leave zero leaked mock objects.
    rt_accel_reset(a);
    assert(rt_accel_tlas(a) == VK_NULL_HANDLE);
    assert(rt_accel_stats(a)->blas_count == 0u);
    assert(g_mock.live_as == 0u);

    rt_accel_free(a);
    assert(g_mock.live_as == 0u);
    assert(g_mock.live_buffers == 0u);
    assert(g_mock.live_query_pools == 0u);
}

static void compile_shader_target(shaderc_compiler_t compiler, const char *src, const char *name,
                                  shaderc_env_version vk_ver, shaderc_spirv_version spv_ver,
                                  const char *label) {
    shaderc_compile_options_t opts = shaderc_compile_options_initialize();
    assert(opts);
    shaderc_compile_options_set_target_env(opts, shaderc_target_env_vulkan, (uint32_t)vk_ver);
    shaderc_compile_options_set_target_spirv(opts, spv_ver);
    shaderc_compile_options_set_optimization_level(opts, shaderc_optimization_level_performance);
    shaderc_compile_options_set_warnings_as_errors(opts);

    shaderc_compilation_result_t res = shaderc_compile_into_spv(
        compiler, src, strlen(src), shaderc_compute_shader, name, "main", opts);
    assert(res);
    if (shaderc_result_get_compilation_status(res) != shaderc_compilation_status_success) {
        fprintf(stderr, "shader %s (%s) failed: %s\n",
                name, label, shaderc_result_get_error_message(res));
        assert(0);
    }
    assert(shaderc_result_get_num_warnings(res) == 0u);
    assert(shaderc_result_get_length(res) > 0u);
    shaderc_result_release(res);
    shaderc_compile_options_release(opts);
}

static void test_diag_shader_compilation(void) {
    char src[32768];
    assert(rt_shader_source(RT_SHD_DIAG_TRAVERSAL, src, sizeof(src)));
    assert(strstr(src, "GL_EXT_ray_query") != NULL);
    assert(strstr(src, "rayQueryEXT") != NULL);

    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    assert(compiler);
    compile_shader_target(compiler, src, rt_shader_name(RT_SHD_DIAG_TRAVERSAL),
                          shaderc_env_version_vulkan_1_2, shaderc_spirv_version_1_5, "VK1.2/SPV1.5");
    compile_shader_target(compiler, src, rt_shader_name(RT_SHD_DIAG_TRAVERSAL),
                          shaderc_env_version_vulkan_1_3, shaderc_spirv_version_1_6, "VK1.3/SPV1.6");
    compile_shader_target(compiler, rt_skin_source, "rt_skin.comp",
                          shaderc_env_version_vulkan_1_2, shaderc_spirv_version_1_5, "VK1.2/SPV1.5");
    shaderc_compiler_release(compiler);
}

int main(void) {
    test_layout_and_alignment();
    test_config_env();
    test_accel_cache_compaction_refit_and_tlas();
    assert(upload_flushes > 0);
    test_diag_shader_compilation();
    puts("test_rt_accel: all Phase 1 unit and shader tests passed (SPV 1.5 & 1.6)");
    return 0;
}
