// Hybrid RTGI & RT Reflections: BLAS cache, async compaction, dynamic refit, per-frame TLAS & traversal proof.
#include "rt_accel.h"
#include "rt_shaders.h"
#include "rt_skin.h"

#include <stdio.h>

#ifdef RT_STANDALONE_TEST
// Minimal standalone Vulkan/VMA/runtime seam used only by tests/native/test_rt_accel.c.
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
extern void vmaDestroyBuffer(VmaAllocator allocator, VkBuffer buf, VmaAllocation mem);
extern VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);
extern void vk_defer_buffer(VkBuffer buf, VmaAllocation mem);
extern uint64_t vk_pending_seq(void);
extern uint64_t vk_completed_seq(void);
extern void vkq_drain(void);
extern void rt_test_cmd_copy_buffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst,
                                    uint32_t count, const VkBufferCopy *regions);
extern void rt_test_cmd_reset_query_pool(VkCommandBuffer cb, VkQueryPool qp, uint32_t first, uint32_t count);
extern VkResult rt_test_get_query_pool_results(VkDevice dev, VkQueryPool qp, uint32_t first, uint32_t count,
                                               size_t data_size, void *data, VkDeviceSize stride,
                                               VkQueryResultFlags flags);
extern VkResult rt_test_create_query_pool(VkDevice dev, const VkQueryPoolCreateInfo *ci, VkQueryPool *out);
extern void rt_test_destroy_query_pool(VkDevice dev, VkQueryPool qp);
extern void rt_test_destroy_buffer(VkBuffer buf, VmaAllocation mem);
#define RT_LOG(...) ((void)0)
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_COPY_BUFFER(cb, s, d, n, r) rt_test_cmd_copy_buffer((cb), (s), (d), (n), (r))
#define RT_RESET_QUERY_POOL(cb, qp, f, c) rt_test_cmd_reset_query_pool((cb), (qp), (f), (c))
#define RT_GET_QUERY_RESULTS(dev, qp, f, c, sz, p, st, fl) rt_test_get_query_pool_results((dev), (qp), (f), (c), (sz), (p), (st), (fl))
#define RT_CREATE_QUERY_POOL(dev, ci, out) rt_test_create_query_pool((dev), (ci), (out))
#define RT_DESTROY_QUERY_POOL(dev, qp) rt_test_destroy_query_pool((dev), (qp))
#define RT_DESTROY_BUFFER(buf, mem) rt_test_destroy_buffer((buf), (mem))
#define RT_DEFER_BUFFER(buf, mem) vk_defer_buffer((buf), (mem))
#else
#include "vk.h"
#include "../../rt.h"
#define RT_LOG(...) LOG(__VA_ARGS__)
// RT modules never include vkq.h; after vkq_drain(), all commands record directly and synchronously on cb.
#define RT_BARRIER2(cb, dep) do { if (g_vk.dispatch.barrier2) g_vk.dispatch.barrier2((cb), (dep)); } while (0)
#define RT_COPY_BUFFER(cb, s, d, n, r) vkCmdCopyBuffer((cb), (s), (d), (n), (r))
#define RT_RESET_QUERY_POOL(cb, qp, f, c) vkCmdResetQueryPool((cb), (qp), (f), (c))
#define RT_GET_QUERY_RESULTS(dev, qp, f, c, sz, p, st, fl) vkGetQueryPoolResults((dev), (qp), (f), (c), (sz), (p), (st), (fl))
#define RT_CREATE_QUERY_POOL(dev, ci, out) vkCreateQueryPool((dev), (ci), NULL, (out))
#define RT_DESTROY_QUERY_POOL(dev, qp) vkDestroyQueryPool((dev), (qp), NULL)
#define RT_DESTROY_BUFFER(buf, mem) vmaDestroyBuffer(g_vk.vma, (buf), (mem))
#define RT_DEFER_BUFFER(buf, mem) vk_defer_buffer((buf), (mem))
#endif
#include "rt_upload.h"

// ma1601 alone can submit more than 2,290 distinct meshes in one frame.
static const uint32_t RT_DEFAULT_MAX_BLAS = 3072u;
static const uint32_t RT_DEFAULT_MAX_COMPACTS = 64u;
static const uint64_t RT_DEFAULT_SCRATCH_BYTES = 16ull * 1024ull * 1024ull;
static const uint64_t RT_AS_BUFFER_ALIGN = 256ull;
enum { RT_DIAG_MAX_SETS = 8u };

typedef enum {
    RT_COMPACT_NONE = 0,
    RT_COMPACT_PENDING = 1,
    RT_COMPACT_COPYING = 2,
    RT_COMPACT_DONE = 3,
} RtCompactState;

typedef struct {
    VkBuffer buf;
    VmaAllocation mem;
    VkDeviceSize size;
    VkDeviceAddress bda;
    void *mapped;
} RtGpuBuf;

typedef struct {
    bool alive;
    uint64_t mesh_key;
    uint64_t generation;
    uint64_t last_used_frame;

    // Geometry source metadata for staging & dynamic refit checks.
    VkBuffer palette;
    VkDeviceSize palette_offset;
    uint32_t palette_bytes;
    VkBuffer src_paint;
    VkDeviceSize paint_off;
    VkBuffer src_uv;
    VkDeviceSize src_uv_off;
    uint32_t uv_stride;
    VkBuffer src_vb, src_ib;
    VkDeviceSize src_vb_off, src_ib_off;
    uint32_t vertex_count, vertex_stride, pos_offset, normal_offset, uv_offset;
    VkFormat pos_format, normal_format, uv_format;
    uint32_t index_count;
    VkIndexType index_type;
    bool is_dynamic;
    bool is_opaque;

    // Staged device-local BDA geometry buffers.
    RtGpuBuf vb;
    RtGpuBuf ib;

    // BLAS handle & backing buffer.
    VkAccelerationStructureKHR as;
    RtGpuBuf as_buf;
    VkDeviceAddress as_bda;
    uint64_t as_size;
    uint64_t build_scratch_size;
    uint64_t update_scratch_size;
    bool built_once;
    bool needs_build;
    bool wants_refit;
    bool needs_geom_copy;

    // Async compaction state (static BLAS only).
    RtCompactState compact_state;
    int32_t compact_query_slot;
    uint64_t build_seq;
    uint64_t compact_seq;
    VkAccelerationStructureKHR old_as;
    RtGpuBuf old_as_buf;
} RtBlasEntry;

typedef struct {
    int32_t blas_slot;
    bool retained;
    bool is_water, reflected_water;
    float transform[12];
    bool is_opaque;
} RtPendingInstance;

typedef struct {
    bool in_use;
    int32_t blas_slot;
} RtCompactSlot;

// Independent BLAS builds have disjoint scratch slices. Keep the arrays
// alive through command recording without growing the render thread stack.
enum { RT_BUILD_BATCH = 128 };
typedef struct {
    VkAccelerationStructureBuildGeometryInfoKHR info[RT_BUILD_BATCH];
    VkAccelerationStructureGeometryKHR geom[RT_BUILD_BATCH];
    VkAccelerationStructureBuildRangeInfoKHR range[RT_BUILD_BATCH];
    const VkAccelerationStructureBuildRangeInfoKHR *ptr[RT_BUILD_BATCH];
} RtBuildBatch;

struct RtAccel {
    RtBuildBatch batch;
    bool initialized;
    RtDeviceCaps caps;
    RtDispatch dispatch;
    RtAccelDesc desc;
    RtAccelStats stats;
    uint64_t frame_index;

    uint64_t next_generation;
    // BLAS cache table (fixed-size slot pool + open-addressed mesh_key hash map).
    RtBlasEntry *blas;
    uint32_t blas_cap;
    int32_t *hash_slots;
    uint32_t hash_cap;

    // Deferred BLAS destruction list (waiting for GPU seq).
    VkAccelerationStructureKHR *dead_as;
    RtGpuBuf *dead_buf;
    uint64_t *dead_seq;
    uint32_t dead_count, dead_cap;

    // Async compaction query pool (created lazily on first BLAS build).
    VkQueryPool compact_pool;
    bool compact_pool_tried;
    RtCompactSlot *compact_slots;
    uint32_t compact_cap;

    // Per-frame submitted instances & ring-buffered TLAS instance buffers.
    RtPendingInstance *pending;
    uint32_t pending_count, pending_cap;
    VkAccelerationStructureInstanceKHR *packed;
    uint32_t packed_cap;
    RtGpuBuf inst_buf[RT_FRAMES_IN_FLIGHT];
    uint32_t inst_ring;

    // Reusable aligned scratch buffer (reset per frame).
    RtGpuBuf scratch;
    uint64_t scratch_cursor;

    // Top-level acceleration structure.
    VkAccelerationStructureKHR tlas;
    RtGpuBuf tlas_buf;
    VkDeviceAddress tlas_bda;
    uint64_t tlas_size;
    bool tlas_valid;
    // Optional subset for the full-resolution camera-to-water query.
    VkAccelerationStructureKHR water_tlas;
    RtGpuBuf water_buf;
    VkDeviceAddress water_bda;
    bool water_valid;
    uint32_t tlas_instance_count;

    // Phase 1 diagnostic traversal pipeline.
    VkDescriptorSetLayout diag_dsl;
    VkPipeline skin_pipe;
    VkPipelineLayout skin_layout;
    VkPipelineLayout diag_layout;
    VkShaderModule diag_module;
    VkPipeline diag_pipe;
    VkSampler diag_sampler;
    VkDescriptorPool diag_dpool;
    VkDescriptorSet diag_sets[RT_DIAG_MAX_SETS];
    uint32_t diag_set_cursor;
    bool diag_init_failed;
};

static uint64_t rt_hash_u64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static uint32_t rt_next_pow2_u32(uint32_t v) {
    if (v < 8u) return 8u;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1u;
}

static uint32_t rt_triangle_count(uint32_t vertex_count, uint32_t index_count, VkIndexType index_type) {
    if (index_count > 0u && index_type != VK_INDEX_TYPE_NONE_KHR) return index_count / 3u;
    return vertex_count / 3u;
}

static uint64_t rt_index_byte_size(uint32_t index_count, VkIndexType index_type) {
    if (index_count == 0u || index_type == VK_INDEX_TYPE_NONE_KHR) return 0u;
    if (index_type == VK_INDEX_TYPE_UINT16) return (uint64_t)index_count * 2ull;
    if (index_type == VK_INDEX_TYPE_UINT32) return (uint64_t)index_count * 4ull;
    return 0u;
}

static VkDeviceAddress rt_buf_bda(const RtAccel *a, VkBuffer buf) {
    if (!a || buf == VK_NULL_HANDLE || !a->dispatch.get_buf_address) return 0;
    VkBufferDeviceAddressInfo ai = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = buf,
    };
    return a->dispatch.get_buf_address(g_vk.dev, &ai);
}

static bool rt_gpu_buf_alloc(RtAccel *a, RtGpuBuf *out, VkDeviceSize size, VkBufferUsageFlags usage,
                             bool host_visible, const char *what) {
    memset(out, 0, sizeof(*out));
    if (size == 0u) return false;
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo ai = {0};
    if (host_visible) {
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    } else {
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }
    VmaAllocationInfo info = {0};
    if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, what, &out->buf, &out->mem, &info) != VK_SUCCESS) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->size = size;
    out->mapped = info.pMappedData;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        out->bda = rt_buf_bda(a, out->buf);
        if (out->bda == 0u) {
            RT_DESTROY_BUFFER(out->buf, out->mem);
            memset(out, 0, sizeof(*out));
            return false;
        }
    }
    return true;
}

static void rt_gpu_buf_destroy_now(RtGpuBuf *b) {
    if (!b) return;
    if (b->buf != VK_NULL_HANDLE) {
        RT_DESTROY_BUFFER(b->buf, b->mem);
    }
    memset(b, 0, sizeof(*b));
}

static void rt_gpu_buf_defer(RtGpuBuf *b) {
    if (!b) return;
    if (b->buf != VK_NULL_HANDLE) {
        RT_DEFER_BUFFER(b->buf, b->mem);
    }
    memset(b, 0, sizeof(*b));
}

static void rt_enqueue_dead_as(RtAccel *a, VkAccelerationStructureKHR as, RtGpuBuf *as_buf, uint64_t seq) {
    if (as == VK_NULL_HANDLE && as_buf->buf == VK_NULL_HANDLE) return;
    if (a->dead_count >= a->dead_cap) {
        uint32_t ncap = a->dead_cap ? a->dead_cap * 2u : 32u;
        VkAccelerationStructureKHR *nas = realloc(a->dead_as, sizeof(*nas) * ncap);
        RtGpuBuf *nbuf = realloc(a->dead_buf, sizeof(*nbuf) * ncap);
        uint64_t *nseq = realloc(a->dead_seq, sizeof(*nseq) * ncap);
        if (!nas || !nbuf || !nseq) {
            // Fallback: immediately release what we have to avoid leaking.
            free(nas ? (void *)nas : (void *)a->dead_as);
            free(nbuf ? (void *)nbuf : (void *)a->dead_buf);
            free(nseq ? (void *)nseq : (void *)a->dead_seq);
            a->dead_as = NULL;
            a->dead_buf = NULL;
            a->dead_seq = NULL;
            a->dead_cap = 0u;
            a->dead_count = 0u;
            if (as != VK_NULL_HANDLE && a->dispatch.destroy_as) {
                a->dispatch.destroy_as(g_vk.dev, as, NULL);
            }
            rt_gpu_buf_destroy_now(as_buf);
            return;
        }
        a->dead_as = nas;
        a->dead_buf = nbuf;
        a->dead_seq = nseq;
        a->dead_cap = ncap;
    }
    a->dead_as[a->dead_count] = as;
    a->dead_buf[a->dead_count] = *as_buf;
    a->dead_seq[a->dead_count] = seq;
    a->dead_count++;
    memset(as_buf, 0, sizeof(*as_buf));
}

static void rt_collect_dead_as(RtAccel *a, bool force_all) {
    uint64_t done = vk_completed_seq();
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < a->dead_count; i++) {
        if (force_all || done >= a->dead_seq[i]) {
            if (a->dead_as[i] != VK_NULL_HANDLE && a->dispatch.destroy_as) {
                a->dispatch.destroy_as(g_vk.dev, a->dead_as[i], NULL);
            }
            rt_gpu_buf_destroy_now(&a->dead_buf[i]);
        } else {
            a->dead_as[out] = a->dead_as[i];
            a->dead_buf[out] = a->dead_buf[i];
            a->dead_seq[out] = a->dead_seq[i];
            out++;
        }
    }
    a->dead_count = out;
}

static void rt_emit_barrier(VkCommandBuffer cb,
                            VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                            VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkMemoryBarrier2 mb = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1u,
        .pMemoryBarriers = &mb,
    };
    RT_BARRIER2(cb, &dep);
}

static void rt_release_compact_slot(RtAccel *a, RtBlasEntry *e) {
    if (e->compact_query_slot >= 0 && (uint32_t)e->compact_query_slot < a->compact_cap) {
        a->compact_slots[e->compact_query_slot].in_use = false;
        a->compact_slots[e->compact_query_slot].blas_slot = -1;
    }
    e->compact_query_slot = -1;
}

static int32_t rt_alloc_compact_slot(RtAccel *a, int32_t blas_slot) {
    if (a->compact_pool == VK_NULL_HANDLE) return -1;
    for (uint32_t i = 0u; i < a->compact_cap; i++) {
        if (!a->compact_slots[i].in_use) {
            a->compact_slots[i].in_use = true;
            a->compact_slots[i].blas_slot = blas_slot;
            return (int32_t)i;
        }
    }
    return -1;
}

// Close only the affected linear-probe cluster on eviction.
static void rt_hash_remove(RtAccel *a, int32_t slot) {
    uint32_t mask = a->hash_cap - 1u;
    uint32_t hole = (uint32_t)rt_hash_u64(a->blas[slot].mesh_key) & mask;
    while (a->hash_slots[hole] != slot) {
        if (a->hash_slots[hole] < 0) return;
        hole = (hole + 1u) & mask;
    }
    for (uint32_t i = (hole + 1u) & mask; a->hash_slots[i] >= 0; i = (i + 1u) & mask) {
        int32_t next = a->hash_slots[i];
        uint32_t home = (uint32_t)rt_hash_u64(a->blas[next].mesh_key) & mask;
        if (((hole - home) & mask) < ((i - home) & mask)) {
            a->hash_slots[hole] = next;
            hole = i;
        }
    }
    a->hash_slots[hole] = -1;
}

static int32_t rt_hash_find(const RtAccel *a, uint64_t mesh_key) {
    if (!a->hash_slots || a->hash_cap == 0u) return -1;
    uint32_t mask = a->hash_cap - 1u;
    uint32_t h = (uint32_t)rt_hash_u64(mesh_key) & mask;
    for (uint32_t probe = 0u; probe < a->hash_cap; probe++) {
        int32_t slot = a->hash_slots[h];
        if (slot < 0) return -1;
        if (a->blas[slot].alive && a->blas[slot].mesh_key == mesh_key) return slot;
        h = (h + 1u) & mask;
    }
    return -1;
}

static void rt_hash_insert(RtAccel *a, uint64_t mesh_key, int32_t slot) {
    uint32_t mask = a->hash_cap - 1u;
    uint32_t h = (uint32_t)rt_hash_u64(mesh_key) & mask;
    while (a->hash_slots[h] >= 0) h = (h + 1u) & mask;
    a->hash_slots[h] = slot;
}

static void rt_blas_entry_release(RtAccel *a, RtBlasEntry *e, bool defer) {
    if (!e || !e->alive) return;
    rt_release_compact_slot(a, e);
    if (e->is_dynamic) {
        if (a->stats.dynamic_blas_count > 0u) a->stats.dynamic_blas_count--;
    } else {
        if (a->stats.static_blas_count > 0u) a->stats.static_blas_count--;
    }
    if (a->stats.blas_count > 0u) a->stats.blas_count--;

    if (defer) {
        rt_gpu_buf_defer(&e->vb);
        rt_gpu_buf_defer(&e->ib);
        if (e->as != VK_NULL_HANDLE || e->as_buf.buf != VK_NULL_HANDLE) {
            rt_enqueue_dead_as(a, e->as, &e->as_buf, vk_pending_seq());
        }
        if (e->old_as != VK_NULL_HANDLE || e->old_as_buf.buf != VK_NULL_HANDLE) {
            rt_enqueue_dead_as(a, e->old_as, &e->old_as_buf, vk_pending_seq());
        }
    } else {
        rt_gpu_buf_destroy_now(&e->vb);
        rt_gpu_buf_destroy_now(&e->ib);
        if (e->as != VK_NULL_HANDLE && a->dispatch.destroy_as) {
            a->dispatch.destroy_as(g_vk.dev, e->as, NULL);
        }
        rt_gpu_buf_destroy_now(&e->as_buf);
        if (e->old_as != VK_NULL_HANDLE && a->dispatch.destroy_as) {
            a->dispatch.destroy_as(g_vk.dev, e->old_as, NULL);
        }
        rt_gpu_buf_destroy_now(&e->old_as_buf);
    }
    memset(e, 0, sizeof(*e));
    e->compact_query_slot = -1;
}

static int32_t rt_alloc_blas_slot(RtAccel *a) {
    if (a->stats.blas_count < a->blas_cap) for (uint32_t i = 0u; i < a->blas_cap; i++) {
        if (!a->blas[i].alive) return (int32_t)i;
    }
    // Cache full: evict the least-recently-used entry not touched this frame.
    int32_t victim = -1;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < a->blas_cap; i++) {
        if (a->blas[i].alive && a->blas[i].last_used_frame < a->frame_index &&
            a->blas[i].last_used_frame < oldest) {
            oldest = a->blas[i].last_used_frame;
            victim = (int32_t)i;
        }
    }
    if (victim < 0) return -1;
    rt_hash_remove(a, victim);
    rt_blas_entry_release(a, &a->blas[victim], true);
    a->stats.evictions++;
    return victim;
}

static bool rt_ensure_scratch(RtAccel *a, uint64_t required_bytes) {
    uint64_t align = a->caps.min_scratch_alignment ? (uint64_t)a->caps.min_scratch_alignment : 1ull;
    uint64_t want = rt_align_up(required_bytes, align);
    if (want == 0u) return true;
    if (a->scratch.buf != VK_NULL_HANDLE && a->scratch.size >= want) return true;

    uint64_t new_cap = a->scratch.size ? a->scratch.size : a->desc.initial_scratch_bytes;
    if (new_cap < align) new_cap = align;
    while (new_cap < want) {
        if (new_cap > UINT64_MAX / 2u) {
            new_cap = want;
            break;
        }
        new_cap *= 2u;
    }
    RtGpuBuf nb;
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!rt_gpu_buf_alloc(a, &nb, new_cap, usage, false, "rt scratch buffer")) {
        return false;
    }
    if (a->scratch.buf != VK_NULL_HANDLE) {
        rt_gpu_buf_defer(&a->scratch);
    }
    a->scratch = nb;
    a->scratch_cursor = 0u;
    a->stats.scratch_capacity = nb.size;
    return true;
}

static VkDeviceAddress rt_scratch_slice(RtAccel *a, uint64_t size) {
    uint64_t align = a->caps.min_scratch_alignment ? (uint64_t)a->caps.min_scratch_alignment : 1ull;
    uint64_t start = rt_align_up(a->scratch_cursor, align);
    if (start > UINT64_MAX - size || start + size > a->scratch.size) {
        return 0;
    }
    a->scratch_cursor = start + size;
    if (a->scratch_cursor > a->stats.scratch_used) {
        a->stats.scratch_used = a->scratch_cursor;
    }
    return a->scratch.bda + start;
}

static bool rt_ensure_inst_buf(RtAccel *a, uint32_t ring, uint32_t count) {
    uint64_t need = (uint64_t)count * sizeof(VkAccelerationStructureInstanceKHR);
    if (need == 0u) return true;
    RtGpuBuf *ib = &a->inst_buf[ring % RT_FRAMES_IN_FLIGHT];
    if (ib->buf != VK_NULL_HANDLE && ib->size >= need && ib->mapped != NULL) {
        return true;
    }
    uint64_t new_cap = ib->size ? ib->size : (uint64_t)256u * sizeof(VkAccelerationStructureInstanceKHR);
    while (new_cap < need) {
        new_cap *= 2u;
    }
    RtGpuBuf nb;
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!rt_gpu_buf_alloc(a, &nb, new_cap, usage, true, "rt TLAS instance buffer")) {
        return false;
    }
    if (!nb.mapped) {
        rt_gpu_buf_destroy_now(&nb);
        return false;
    }
    if (ib->buf != VK_NULL_HANDLE) {
        rt_gpu_buf_defer(ib);
    }
    *ib = nb;
    return true;
}

static void rt_ensure_compact_pool(RtAccel *a) {
    if (a->compact_pool != VK_NULL_HANDLE || a->compact_pool_tried || a->compact_cap == 0u) return;
    a->compact_pool_tried = true;
    VkQueryPoolCreateInfo qpci = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
        .queryCount = a->compact_cap,
    };
    if (RT_CREATE_QUERY_POOL(g_vk.dev, &qpci, &a->compact_pool) != VK_SUCCESS) {
        a->compact_pool = VK_NULL_HANDLE;
    }
}

static bool rt_ensure_geom_buffers(RtAccel *a, RtBlasEntry *e, const RtDrawCapture *draw) {
    uint64_t vb_bytes = (uint64_t)draw->vertex_count * (uint64_t)draw->vertex_stride;
    vb_bytes += (uint64_t)draw->vertex_count * draw->uv_stride;
    uint64_t ib_bytes = rt_index_byte_size(draw->index_count, draw->index_type);
    vb_bytes += draw->palette_bytes;
    if (draw->paint_vb) vb_bytes += (uint64_t)draw->vertex_count * 4;
    e->src_paint = draw->paint_vb;
    e->paint_off = draw->paint_off;
    e->palette = draw->palette;
    e->palette_offset = draw->palette_offset;
    e->palette_bytes = draw->palette_bytes;
    e->src_uv = draw->uv_vb;
    e->src_uv_off = draw->uv_vb_off;
    e->uv_stride = draw->uv_stride;
    VkBufferUsageFlags gusage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    if (e->vb.buf == VK_NULL_HANDLE || e->vb.size < vb_bytes) {
        RtGpuBuf nvb;
        if (!rt_gpu_buf_alloc(a, &nvb, vb_bytes, gusage, false, "rt BLAS vertex buffer")) {
            return false;
        }
        if (e->vb.buf != VK_NULL_HANDLE) rt_gpu_buf_defer(&e->vb);
        e->vb = nvb;
    }
    if (ib_bytes > 0u) {
        if (e->ib.buf == VK_NULL_HANDLE || e->ib.size < ib_bytes) {
            RtGpuBuf nib;
            if (!rt_gpu_buf_alloc(a, &nib, ib_bytes, gusage, false, "rt BLAS index buffer")) {
                return false;
            }
            if (e->ib.buf != VK_NULL_HANDLE) rt_gpu_buf_defer(&e->ib);
            e->ib = nib;
        }
    } else if (e->ib.buf != VK_NULL_HANDLE) {
        rt_gpu_buf_defer(&e->ib);
    }
    return true;
}

static bool rt_blas_create_storage(RtAccel *a, VkAccelerationStructureTypeKHR type,
                                   uint64_t as_size, RtGpuBuf *out_buf, VkAccelerationStructureKHR *out_as,
                                   VkDeviceAddress *out_bda, const char *what) {
    uint64_t aligned_size = rt_align_up(as_size, RT_AS_BUFFER_ALIGN);
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!rt_gpu_buf_alloc(a, out_buf, aligned_size, usage, false, what)) {
        return false;
    }
    VkAccelerationStructureCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = out_buf->buf,
        .offset = 0,
        .size = aligned_size,
        .type = type,
    };
    if (a->dispatch.create_as(g_vk.dev, &ci, NULL, out_as) != VK_SUCCESS) {
        rt_gpu_buf_destroy_now(out_buf);
        *out_as = VK_NULL_HANDLE;
        *out_bda = 0;
        return false;
    }
    VkAccelerationStructureDeviceAddressInfoKHR ai = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .accelerationStructure = *out_as,
    };
    *out_bda = a->dispatch.get_as_address(g_vk.dev, &ai);
    if (*out_bda == 0u) {
        a->dispatch.destroy_as(g_vk.dev, *out_as, NULL);
        *out_as = VK_NULL_HANDLE;
        rt_gpu_buf_destroy_now(out_buf);
        return false;
    }
    return true;
}

static void rt_fill_tri_geom(const RtBlasEntry *e, VkAccelerationStructureGeometryKHR *geom) {
    memset(geom, 0, sizeof(*geom));
    geom->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom->flags = e->is_opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0u;
    geom->geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geom->geometry.triangles.vertexFormat = e->pos_format ? e->pos_format : VK_FORMAT_R32G32B32_SFLOAT;
    geom->geometry.triangles.vertexData.deviceAddress = e->vb.bda + (VkDeviceAddress)e->pos_offset;
    geom->geometry.triangles.vertexStride = (VkDeviceSize)e->vertex_stride;
    geom->geometry.triangles.maxVertex = e->vertex_count > 0u ? (e->vertex_count - 1u) : 0u;
    geom->geometry.triangles.indexType = e->index_count > 0u ? e->index_type : VK_INDEX_TYPE_NONE_KHR;
    geom->geometry.triangles.indexData.deviceAddress =
        (e->index_count > 0u && e->index_type != VK_INDEX_TYPE_NONE_KHR) ? e->ib.bda : 0u;
}

static void rt_process_compactions(RtAccel *a, VkCommandBuffer cb) {
    if (a->compact_pool == VK_NULL_HANDLE) return;
    uint64_t done_seq = vk_completed_seq();
    bool any_copied = false;

    for (uint32_t i = 0u; i < a->compact_cap; i++) {
        if (!a->compact_slots[i].in_use) continue;
        int32_t slot = a->compact_slots[i].blas_slot;
        if (slot < 0 || (uint32_t)slot >= a->blas_cap || !a->blas[slot].alive) {
            a->compact_slots[i].in_use = false;
            a->compact_slots[i].blas_slot = -1;
            continue;
        }
        RtBlasEntry *e = &a->blas[slot];
        if (e->compact_state == RT_COMPACT_COPYING) {
            if (done_seq >= e->compact_seq) {
                if (e->old_as != VK_NULL_HANDLE && a->dispatch.destroy_as) {
                    a->dispatch.destroy_as(g_vk.dev, e->old_as, NULL);
                    e->old_as = VK_NULL_HANDLE;
                }
                rt_gpu_buf_destroy_now(&e->old_as_buf);
                e->compact_state = RT_COMPACT_DONE;
                rt_release_compact_slot(a, e);
            }
            continue;
        }
        if (e->compact_state != RT_COMPACT_PENDING || done_seq < e->build_seq) continue;

        uint64_t compact_size = 0u;
        VkResult qr = RT_GET_QUERY_RESULTS(g_vk.dev, a->compact_pool, i, 1u,
                                           sizeof(compact_size), &compact_size,
                                           sizeof(compact_size), VK_QUERY_RESULT_64_BIT);
        if (qr != VK_SUCCESS) continue;

        if (compact_size == 0u || compact_size >= e->as_size) {
            e->compact_state = RT_COMPACT_DONE;
            rt_release_compact_slot(a, e);
            continue;
        }
        RtGpuBuf new_buf;
        VkAccelerationStructureKHR new_as = VK_NULL_HANDLE;
        VkDeviceAddress new_bda = 0u;
        if (!rt_blas_create_storage(a, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                    compact_size, &new_buf, &new_as, &new_bda, "rt BLAS compacted")) {
            e->compact_state = RT_COMPACT_DONE;
            rt_release_compact_slot(a, e);
            continue;
        }
        if (!any_copied) {
            vkq_drain();
            any_copied = true;
        }
        VkCopyAccelerationStructureInfoKHR cpy = {
            .sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR,
            .src = e->as,
            .dst = new_as,
            .mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR,
        };
        a->dispatch.cmd_copy_as(cb, &cpy);

        e->old_as = e->as;
        e->old_as_buf = e->as_buf;
        e->as = new_as;
        e->as_buf = new_buf;
        e->as_bda = new_bda;
        e->as_size = new_buf.size;
        e->compact_seq = vk_pending_seq();
        e->compact_state = RT_COMPACT_COPYING;
        a->stats.compactions_done++;
    }

    if (any_copied) {
        rt_emit_barrier(cb,
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR,
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    }
}

RtAccel *rt_accel_create(void) {
    return calloc(1u, sizeof(RtAccel));
}

void rt_accel_free(RtAccel *a) {
    if (!a) return;
    rt_accel_destroy(a);
    free(a);
}

bool rt_accel_init(RtAccel *a, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtAccelDesc *desc) {
    if (!a || !caps || !dispatch) return false;
    memset(a, 0, sizeof(*a));
    if (!caps->supported || !caps->buffer_device_address || !rt_dispatch_as_ready(dispatch)) {
        return false;
    }
    a->caps = *caps;
    a->dispatch = *dispatch;
    a->desc.max_blas_entries = (desc && desc->max_blas_entries) ? desc->max_blas_entries : RT_DEFAULT_MAX_BLAS;
    a->desc.max_instances = (desc && desc->max_instances) ? desc->max_instances : RT_DEFAULT_MAX_INSTANCES;
    a->desc.max_pending_compacts = (desc && desc->max_pending_compacts) ? desc->max_pending_compacts : RT_DEFAULT_MAX_COMPACTS;
    a->desc.initial_scratch_bytes = (desc && desc->initial_scratch_bytes) ? desc->initial_scratch_bytes : RT_DEFAULT_SCRATCH_BYTES;

    a->blas_cap = a->desc.max_blas_entries;
    a->hash_cap = rt_next_pow2_u32(a->blas_cap * 2u);
    a->compact_cap = a->desc.max_pending_compacts;
    a->pending_cap = a->desc.max_instances;
    a->packed_cap = a->desc.max_instances;

    a->blas = calloc(a->blas_cap, sizeof(*a->blas));
    a->hash_slots = malloc(sizeof(*a->hash_slots) * a->hash_cap);
    a->compact_slots = calloc(a->compact_cap, sizeof(*a->compact_slots));
    a->pending = calloc(a->pending_cap, sizeof(*a->pending));
    a->packed = calloc(a->packed_cap, sizeof(*a->packed));
    if (!a->blas || !a->hash_slots || !a->compact_slots || !a->pending || !a->packed) {
        rt_accel_destroy(a);
        return false;
    }
    for (uint32_t i = 0u; i < a->blas_cap; i++) a->blas[i].compact_query_slot = -1;
    for (uint32_t i = 0u; i < a->hash_cap; i++) a->hash_slots[i] = -1;
    for (uint32_t i = 0u; i < a->compact_cap; i++) a->compact_slots[i].blas_slot = -1;

    a->initialized = true;
    return true;
}

void rt_accel_reset(RtAccel *a) {
    if (!a) return;
    if (a->blas) {
        for (uint32_t i = 0u; i < a->blas_cap; i++) {
            if (a->blas[i].alive) {
                rt_blas_entry_release(a, &a->blas[i], false);
            }
        }
    }
    if (a->hash_slots) {
        for (uint32_t i = 0u; i < a->hash_cap; i++) a->hash_slots[i] = -1;
    }
    if (a->compact_slots) {
        for (uint32_t i = 0u; i < a->compact_cap; i++) {
            a->compact_slots[i].in_use = false;
            a->compact_slots[i].blas_slot = -1;
        }
    }
    rt_collect_dead_as(a, true);

    if (a->tlas != VK_NULL_HANDLE && a->dispatch.destroy_as) {
        a->dispatch.destroy_as(g_vk.dev, a->tlas, NULL);
        a->tlas = VK_NULL_HANDLE;
    }
    if (a->water_tlas && a->dispatch.destroy_as)
        a->dispatch.destroy_as(g_vk.dev, a->water_tlas, NULL);
    a->water_tlas = VK_NULL_HANDLE;
    a->water_bda = 0;
    a->water_valid = false;
    rt_gpu_buf_destroy_now(&a->water_buf);
    rt_gpu_buf_destroy_now(&a->tlas_buf);
    a->tlas_bda = 0u;
    a->tlas_size = 0u;
    a->tlas_valid = false;
    a->tlas_instance_count = 0u;

    a->pending_count = 0u;
    a->scratch_cursor = 0u;
    a->stats.blas_count = 0u;
    a->stats.static_blas_count = 0u;
    a->stats.dynamic_blas_count = 0u;
    a->stats.pending_compacts = 0u;
    a->stats.tlas_instances = 0u;
    a->stats.scratch_used = 0u;
}

static void rt_diag_destroy(RtAccel *a) {
    if (a->diag_pipe != VK_NULL_HANDLE) {
        vkDestroyPipeline(g_vk.dev, a->diag_pipe, NULL);
        a->diag_pipe = VK_NULL_HANDLE;
    }
    if (a->diag_module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(g_vk.dev, a->diag_module, NULL);
        a->diag_module = VK_NULL_HANDLE;
    }
    if (a->diag_layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(g_vk.dev, a->diag_layout, NULL);
        a->diag_layout = VK_NULL_HANDLE;
    }
    if (a->diag_dsl != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(g_vk.dev, a->diag_dsl, NULL);
        a->diag_dsl = VK_NULL_HANDLE;
    }
    if (a->diag_dpool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(g_vk.dev, a->diag_dpool, NULL);
        a->diag_dpool = VK_NULL_HANDLE;
    }
    if (a->diag_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(g_vk.dev, a->diag_sampler, NULL);
        a->diag_sampler = VK_NULL_HANDLE;
    }
    memset(a->diag_sets, 0, sizeof(a->diag_sets));
    a->diag_set_cursor = 0u;
    a->diag_init_failed = false;
}

void rt_accel_destroy(RtAccel *a) {
    if (!a) return;
    rt_accel_reset(a);
    rt_gpu_buf_destroy_now(&a->scratch);
    for (uint32_t i = 0u; i < RT_FRAMES_IN_FLIGHT; i++) {
        rt_gpu_buf_destroy_now(&a->inst_buf[i]);
    }
    if (a->compact_pool != VK_NULL_HANDLE) {
        RT_DESTROY_QUERY_POOL(g_vk.dev, a->compact_pool);
        a->compact_pool = VK_NULL_HANDLE;
    }
    rt_diag_destroy(a);
    if (a->skin_pipe) vkDestroyPipeline(g_vk.dev, a->skin_pipe, NULL);
    if (a->skin_layout) vkDestroyPipelineLayout(g_vk.dev, a->skin_layout, NULL);
    free(a->blas);
    free(a->hash_slots);
    free(a->compact_slots);
    free(a->pending);
    free(a->packed);
    free(a->dead_as);
    free(a->dead_buf);
    free(a->dead_seq);
    memset(a, 0, sizeof(*a));
}

void rt_accel_begin_frame(RtAccel *a, uint64_t frame_index) {
    if (!a || !a->initialized) return;
    a->frame_index = frame_index;
    a->pending_count = 0u;
    a->scratch_cursor = 0u;
    a->stats.tlas_instances = 0u;
    rt_collect_dead_as(a, false);
}

typedef struct {
    VkDeviceAddress data;
    uint32_t count, stride_words, matrices;
} RtSkinParams;

static bool rt_skin_ready(RtAccel *a) {
    if (a->skin_pipe) return true;
    if (!a->skin_layout) {
        VkPushConstantRange range = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RtSkinParams) };
        VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &range };
        if (vkCreatePipelineLayout(g_vk.dev, &layout, NULL, &a->skin_layout) != VK_SUCCESS) return false;
    }
    VkShaderModule module = vk_compile_glsl(rt_skin_source, STAGE_COMPUTE, "rt_skin.comp");
    if (!module) return false;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .layout = a->skin_layout, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main" } };
    VkResult result = vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &ci, NULL, &a->skin_pipe);
    vkDestroyShaderModule(g_vk.dev, module, NULL);
    return result == VK_SUCCESS;
}

int32_t rt_accel_submit_draw(RtAccel *a, const RtDrawCapture *draw) {
    if (!a || !a->initialized || !draw) return -1;
    if (draw->vb == VK_NULL_HANDLE || draw->vertex_count < 3u || draw->vertex_stride < 12u) return -1;
    if (draw->base_vertex < 0) return -1;
    if (draw->uv_stride && (!draw->uv_vb || !draw->is_dynamic ||
        (uint64_t)draw->vertex_count * draw->vertex_stride > UINT32_MAX)) return -1;
    if (draw->paint_vb && (!draw->palette_bytes || (draw->paint_off & 3u))) return -1;
    if (draw->palette_bytes && (!draw->palette || draw->vertex_stride != 32 ||
        (draw->uv_stride != 12 && draw->uv_stride != 16) || draw->vertex_count > 65535u * 64u ||
        !rt_skin_ready(a))) return -1;
    bool is_water = (draw->surface.known & RT_WATER_TINT) != 0u;
    uint32_t limit = (!is_water && a->pending_cap > 64u) ? (a->pending_cap - 64u) : a->pending_cap;
    if (a->pending_count >= limit) return -1;

    VkFormat pos_fmt = draw->pos_format ? draw->pos_format : VK_FORMAT_R32G32B32_SFLOAT;
    if (!rt_pos_format_as_supported(pos_fmt)) return -1;

    uint32_t vtx_off_count = (draw->index_count > 0u && draw->index_type != VK_INDEX_TYPE_NONE_KHR)
        ? (uint32_t)draw->base_vertex
        : draw->first_vertex;
    VkDeviceSize eff_vb_off = draw->vb_off + (VkDeviceSize)vtx_off_count * (VkDeviceSize)draw->vertex_stride;

    uint32_t tris = rt_triangle_count(draw->vertex_count, draw->index_count, draw->index_type);
    if (tris == 0u) return -1;
    if (draw->index_count > 0u && draw->index_type != VK_INDEX_TYPE_NONE_KHR && draw->ib == VK_NULL_HANDLE) {
        return -1;
    }
    if (a->caps.max_primitive_count && tris > a->caps.max_primitive_count) return -1;

    int32_t slot = rt_hash_find(a, draw->mesh_key);
    RtBlasEntry *e = NULL;
    if (slot >= 0) {
        e = &a->blas[slot];
        a->stats.cache_hits++;
        e->last_used_frame = a->frame_index;
        e->is_opaque = draw->is_opaque;
        // Repeated placements share the same source geometry and staging buffers.
        bool same_source = e->needs_geom_copy && e->src_vb == draw->vb && e->src_vb_off == eff_vb_off &&
                           e->src_ib == draw->ib && e->src_ib_off == draw->ib_off &&
                           e->src_paint == draw->paint_vb && e->paint_off == draw->paint_off &&
                           e->src_uv == draw->uv_vb && e->src_uv_off == draw->uv_vb_off &&
                           e->palette == draw->palette && e->palette_offset == draw->palette_offset &&
                           e->vertex_count == draw->vertex_count && e->index_count == draw->index_count &&
                           e->vertex_stride == draw->vertex_stride && e->pos_format == pos_fmt &&
                           e->pos_offset == draw->pos_offset && e->index_type == draw->index_type &&
                           e->uv_stride == draw->uv_stride && e->palette_bytes == draw->palette_bytes;
        if (draw->is_dynamic && !same_source) {
            bool can_refit = e->is_dynamic && e->built_once &&
                             e->vertex_count == draw->vertex_count &&
                             e->index_count == draw->index_count &&
                             e->index_type == draw->index_type &&
                             e->vertex_stride == draw->vertex_stride &&
                             e->pos_offset == draw->pos_offset &&
                             e->pos_format == draw->pos_format;
            e->src_vb = draw->vb;
            e->src_vb_off = eff_vb_off;
            e->src_ib = draw->ib;
            e->src_ib_off = draw->ib_off;
            e->normal_offset = draw->normal_offset;
            e->uv_offset = draw->uv_offset;
            e->normal_format = draw->normal_format;
            e->uv_format = draw->uv_format;
            e->needs_geom_copy = true;
            if (can_refit) {
                e->wants_refit = true;
                e->needs_build = false;
            } else {
                e->vertex_count = draw->vertex_count;
                e->vertex_stride = draw->vertex_stride;
                e->pos_offset = draw->pos_offset;
                e->pos_format = pos_fmt;
                e->index_count = draw->index_count;
                e->index_type = draw->index_type;
                e->wants_refit = false;
                e->needs_build = true;
            }
            if (!rt_ensure_geom_buffers(a, e, draw)) {
                return -1;
            }
        }
    } else {
        a->stats.cache_misses++;
        slot = rt_alloc_blas_slot(a);
        if (slot < 0) return -1;
        e = &a->blas[slot];
        memset(e, 0, sizeof(*e));
        e->compact_query_slot = -1;
        e->alive = true;
        e->generation = ++a->next_generation;
        e->mesh_key = draw->mesh_key;
        e->last_used_frame = a->frame_index;
        e->src_vb = draw->vb;
        e->src_vb_off = eff_vb_off;
        e->src_ib = draw->ib;
        e->src_ib_off = draw->ib_off;
        e->vertex_count = draw->vertex_count;
        e->vertex_stride = draw->vertex_stride;
        e->pos_offset = draw->pos_offset;
        e->normal_offset = draw->normal_offset;
        e->uv_offset = draw->uv_offset;
        e->pos_format = pos_fmt;
        e->normal_format = draw->normal_format;
        e->uv_format = draw->uv_format;
        e->index_count = draw->index_count;
        e->index_type = (draw->index_count > 0u) ? draw->index_type : VK_INDEX_TYPE_NONE_KHR;
        e->is_dynamic = draw->is_dynamic;
        e->is_opaque = draw->is_opaque;
        e->needs_build = true;
        e->wants_refit = false;
        e->needs_geom_copy = true;

        if (!rt_ensure_geom_buffers(a, e, draw)) {
            memset(e, 0, sizeof(*e));
            e->compact_query_slot = -1;
            return -1;
        }
        rt_hash_insert(a, draw->mesh_key, slot);
        a->stats.blas_count++;
        if (e->is_dynamic) a->stats.dynamic_blas_count++;
        else a->stats.static_blas_count++;
    }

    int32_t inst_idx = (int32_t)a->pending_count++;
    RtPendingInstance *pi = &a->pending[inst_idx];
    pi->retained = false;
    pi->is_water = is_water;
    pi->reflected_water = (draw->surface.known & RT_REFLECTED_WATER) != 0;
    pi->blas_slot = slot;
    pi->is_opaque = draw->is_opaque;
    if (rt_transform3x4_finite(draw->transform)) {
        memcpy(pi->transform, draw->transform, sizeof(pi->transform));
    } else {
        rt_identity_transform3x4(pi->transform);
    }
    return inst_idx;
}

int32_t rt_accel_reuse_static(RtAccel *a, uint64_t key, uint64_t generation, const float transform[12], bool is_opaque) {
    if (!a || !a->initialized || !transform || a->pending_count >= a->pending_cap ||
        (a->caps.max_instance_count && a->pending_count >= a->caps.max_instance_count)) return -1;
    int32_t slot = rt_hash_find(a, key);
    if (slot < 0) return -1;
    const RtBlasEntry *e = &a->blas[slot];
    if (e->generation != generation || e->is_dynamic || !e->built_once || !e->as_bda ||
        e->needs_geom_copy || e->needs_build || e->wants_refit) return -1;

    // Do not refresh LRU age. Visible draws always have priority over history.
    RtPendingInstance *pi = &a->pending[a->pending_count];
    pi->blas_slot = slot;
    pi->retained = true;
    pi->is_water = pi->reflected_water = false;
    // Instances sharing a BLAS can have different alpha tests.
    pi->is_opaque = is_opaque;
    memcpy(pi->transform, transform, sizeof(pi->transform));
    return (int32_t)a->pending_count++;
}

bool rt_accel_build_tlas(RtAccel *a, VkCommandBuffer cb) {
    if (!a || !a->initialized || cb == VK_NULL_HANDLE) return false;

    const float lbl_color[4] = { 0.20f, 0.72f, 0.96f, 1.0f };
    a->water_valid = false;
    rt_process_compactions(a, cb);

    if (a->pending_count == 0u) {
        a->tlas_valid = false;
        a->tlas_instance_count = 0u;
        a->stats.tlas_instances = 0u;
        a->stats.tlas_skipped_empty++;
        return false;
    }

    uint64_t align = a->caps.min_scratch_alignment ? (uint64_t)a->caps.min_scratch_alignment : 1ull;
    uint64_t total_scratch = 0u;
    bool any_geom_copy = false;
    bool any_blas_build = false;

    // Pass 1: stage geometry copies & compute exact aligned scratch requirement across all dirty BLASes.
    for (uint32_t i = 0u; i < a->blas_cap; i++) {
        RtBlasEntry *e = &a->blas[i];
        if (!e->alive || e->last_used_frame != a->frame_index) continue;
        if (!e->needs_build && !e->wants_refit) continue;

        // An update preserves topology and build flags. Reuse its original size query.
        if (e->wants_refit && e->built_once && !e->needs_build) {
            uint64_t bytes = e->update_scratch_size ? e->update_scratch_size : e->build_scratch_size;
            total_scratch = rt_align_up(total_scratch, align) + bytes;
            any_geom_copy |= e->needs_geom_copy;
            any_blas_build = true;
            continue;
        }
        VkAccelerationStructureGeometryKHR geom;
        rt_fill_tri_geom(e, &geom);
        uint32_t tris = rt_triangle_count(e->vertex_count, e->index_count, e->index_type);
        VkBuildAccelerationStructureFlagsKHR flags = e->is_dynamic
            ? (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
               VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR)
            : (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
               VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR);
        VkAccelerationStructureBuildGeometryInfoKHR bgi = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
            .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
            .flags = flags,
            .mode = e->wants_refit ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                   : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
            .geometryCount = 1u,
            .pGeometries = &geom,
        };
        VkAccelerationStructureBuildSizesInfoKHR sizes = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
        };
        a->dispatch.get_build_sizes(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                    &bgi, &tris, &sizes);
        e->build_scratch_size = sizes.buildScratchSize;
        e->update_scratch_size = sizes.updateScratchSize;

        if (e->needs_build) {
            if (e->as == VK_NULL_HANDLE || e->as_size < sizes.accelerationStructureSize) {
                if (e->as != VK_NULL_HANDLE || e->as_buf.buf != VK_NULL_HANDLE) {
                    rt_enqueue_dead_as(a, e->as, &e->as_buf, vk_pending_seq());
                    e->as = VK_NULL_HANDLE;
                    e->as_bda = 0u;
                    e->as_size = 0u;
                }
                if (!rt_blas_create_storage(a, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                            sizes.accelerationStructureSize, &e->as_buf, &e->as, &e->as_bda,
                                            e->is_dynamic ? "rt BLAS dynamic" : "rt BLAS static")) {
                    e->needs_build = false;
                    e->wants_refit = false;
                    continue;
                }
                e->as_size = e->as_buf.size;
                e->built_once = false;
            }
            total_scratch = rt_align_up(total_scratch, align) + sizes.buildScratchSize;
        } else {
            total_scratch = rt_align_up(total_scratch, align) +
                            (sizes.updateScratchSize ? sizes.updateScratchSize : sizes.buildScratchSize);
        }
        if (e->needs_geom_copy) any_geom_copy = true;
        any_blas_build = true;
    }

    // Reserve TLAS instance count & query TLAS build sizes.
    uint32_t max_inst = a->pending_count;
    if (a->caps.max_instance_count && max_inst > a->caps.max_instance_count) {
        max_inst = (uint32_t)a->caps.max_instance_count;
    }
    uint32_t ring = (uint32_t)(a->frame_index % RT_FRAMES_IN_FLIGHT);
    a->inst_ring = ring;
    enum { WATER_CAP = 64 };
    if (!rt_ensure_inst_buf(a, ring, max_inst + WATER_CAP) && !rt_ensure_inst_buf(a, ring, max_inst)) {
        a->tlas_valid = false;
        return false;
    }
    RtGpuBuf *ib = &a->inst_buf[ring];

    uint32_t active_inst = 0u;
    uint32_t water_inst = 0u;
    VkAccelerationStructureInstanceKHR water[WATER_CAP];
    for (uint32_t i = 0u; i < max_inst; i++) {
        const RtPendingInstance *pi = &a->pending[i];
        const RtBlasEntry *e = &a->blas[pi->blas_slot];
        if (!e->alive || e->as == VK_NULL_HANDLE || e->as_bda == 0u) continue;

        VkAccelerationStructureInstanceKHR *inst = &a->packed[active_inst];
        memset(inst, 0, sizeof(*inst));
        memcpy(inst->transform.matrix, pi->transform, sizeof(float) * 12u);
        // Preserve original submission index `i` so instanceCustomIndex always matches RtScene metas[i].
        inst->instanceCustomIndex = i & 0x00FFFFFFu;
        // Water primary rays use 0x04. Secondary rays use 0x08 so opaque
        // land hits stay in hardware while alpha-tested foliage still runs GLSL.
        inst->mask = (pi->retained ? 0x02u : 0x03u) | (pi->is_water ? 0x04u : pi->reflected_water ? 0u : 0x08u);
        inst->instanceShaderBindingTableRecordOffset = 0u;
        inst->flags = pi->is_opaque
            ? (VkGeometryInstanceFlagsKHR)VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR
            : (VkGeometryInstanceFlagsKHR)(VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                                           VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR);
        inst->accelerationStructureReference = e->as_bda;
        if (pi->is_water) {
            if (water_inst < WATER_CAP) water[water_inst] = *inst;
            ++water_inst;
        }
        active_inst++;
    }
    a->stats.water_instances = water_inst;
    if (active_inst == 0u) {
        a->tlas_valid = false;
        a->tlas_instance_count = 0u;
        a->stats.tlas_instances = 0u;
        a->stats.tlas_skipped_empty++;
        return false;
    }

    memcpy(ib->mapped, a->packed, sizeof(VkAccelerationStructureInstanceKHR) * active_inst);

    VkAccelerationStructureGeometryKHR tlas_geom = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry.instances = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .arrayOfPointers = VK_FALSE,
            .data.deviceAddress = ib->bda,
        },
    };
    VkAccelerationStructureBuildGeometryInfoKHR tlas_bgi = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                 VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1u,
        .pGeometries = &tlas_geom,
    };
    VkAccelerationStructureBuildSizesInfoKHR tlas_sizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    a->dispatch.get_build_sizes(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                &tlas_bgi, &active_inst, &tlas_sizes);
    total_scratch = rt_align_up(total_scratch, align) + tlas_sizes.buildScratchSize;

    if (!rt_ensure_scratch(a, total_scratch)) {
        a->tlas_valid = false;
        return false;
    }
    if (a->tlas == VK_NULL_HANDLE || a->tlas_size < tlas_sizes.accelerationStructureSize) {
        if (a->tlas != VK_NULL_HANDLE || a->tlas_buf.buf != VK_NULL_HANDLE) {
            rt_enqueue_dead_as(a, a->tlas, &a->tlas_buf, vk_pending_seq());
            a->tlas = VK_NULL_HANDLE;
            a->tlas_bda = 0u;
            a->tlas_size = 0u;
        }
        if (!rt_blas_create_storage(a, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                                    tlas_sizes.accelerationStructureSize,
                                    &a->tlas_buf, &a->tlas, &a->tlas_bda, "rt TLAS")) {
            a->tlas_valid = false;
            return false;
        }
        a->tlas_size = a->tlas_buf.size;
    }

    // Append copies without changing the order, masks or custom indices of
    // the main TLAS. Oversized sets or allocation failures use its 0x04 mask.
    VkAccelerationStructureBuildSizesInfoKHR ws = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    if (water_inst && water_inst <= WATER_CAP && ib->size >= (active_inst + water_inst)*sizeof(*water)) {
        a->dispatch.get_build_sizes(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                    &tlas_bgi, &water_inst, &ws);
        if (a->water_buf.size < ws.accelerationStructureSize && a->water_tlas) {
            rt_enqueue_dead_as(a, a->water_tlas, &a->water_buf, vk_pending_seq());
            a->water_tlas = VK_NULL_HANDLE;
            a->water_bda = 0;
        }
        if (!a->water_tlas)
            rt_blas_create_storage(a, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                                   ws.accelerationStructureSize, &a->water_buf, &a->water_tlas,
                                   &a->water_bda, "rt water TLAS");
        if (a->water_tlas && rt_ensure_scratch(a, rt_align_up(total_scratch, align) + ws.buildScratchSize)) {
            memcpy((VkAccelerationStructureInstanceKHR *)ib->mapped + active_inst, water, water_inst*sizeof(*water));
            a->water_valid = true;
        }
    }

    rt_flush_upload(ib->mem, sizeof(*a->packed) * (active_inst + (a->water_valid ? water_inst : 0u)));
    RT_GP_MARK(cb, "rt: tlas build (%u inst)", active_inst);
    vkq_drain();
    rt_cmd_label_begin(&a->dispatch, cb, "RT: AS Build/Update", lbl_color);

    // Copy staged vertex/index slices before building BLASes.
    if (any_geom_copy) {
        bool skin = false;
        // Order previous traversal and pose writers before recycling BLAS inputs.
        rt_emit_barrier(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
        for (uint32_t i = 0u; i < a->blas_cap; i++) {
            RtBlasEntry *e = &a->blas[i];
            if (!e->alive || e->last_used_frame != a->frame_index || !e->needs_geom_copy) continue;
            uint64_t vb_bytes = (uint64_t)e->vertex_count * (uint64_t)e->vertex_stride;
            if (e->src_vb != VK_NULL_HANDLE && e->vb.buf != VK_NULL_HANDLE && vb_bytes > 0u) {
                VkBufferCopy c = { .srcOffset = e->src_vb_off, .dstOffset = 0u, .size = vb_bytes };
                RT_COPY_BUFFER(cb, e->src_vb, e->vb.buf, 1u, &c);
            }
            if (e->uv_stride && e->src_uv) {
                VkBufferCopy uv = { .srcOffset = e->src_uv_off, .dstOffset = vb_bytes,
                                    .size = (uint64_t)e->vertex_count * e->uv_stride };
                RT_COPY_BUFFER(cb, e->src_uv, e->vb.buf, 1u, &uv);
            }
            if (e->palette_bytes) {
                VkBufferCopy copy = { .srcOffset = e->palette_offset, .size = e->palette_bytes,
                    .dstOffset = vb_bytes + (uint64_t)e->vertex_count * e->uv_stride };
                RT_COPY_BUFFER(cb, e->palette, e->vb.buf, 1, &copy);
                if (e->src_paint) {
                    VkBufferCopy paint = { .srcOffset = e->paint_off, .size = (uint64_t)e->vertex_count * 4,
                                           .dstOffset = copy.dstOffset + copy.size };
                    RT_COPY_BUFFER(cb, e->src_paint, e->vb.buf, 1, &paint);
                }
                skin = true;
            }
            uint64_t ib_bytes = rt_index_byte_size(e->index_count, e->index_type);
            if (e->src_ib != VK_NULL_HANDLE && e->ib.buf != VK_NULL_HANDLE && ib_bytes > 0u) {
                VkBufferCopy c = { .srcOffset = e->src_ib_off, .dstOffset = 0u, .size = ib_bytes };
                RT_COPY_BUFFER(cb, e->src_ib, e->ib.buf, 1u, &c);
            }
            e->needs_geom_copy = false;
        }
        rt_emit_barrier(cb,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                        VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        if (skin) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, a->skin_pipe);
            for (uint32_t i = 0; i < a->blas_cap; ++i) {
                RtBlasEntry *e = &a->blas[i];
                if (!e->alive || e->last_used_frame != a->frame_index || !e->palette_bytes ||
                    (!e->needs_build && !e->wants_refit)) continue;
                RtSkinParams pc = {e->vb.bda, e->vertex_count, e->uv_stride / 4, e->palette_bytes / 48};
                vkCmdPushConstants(cb, a->skin_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cb, (e->vertex_count + 63) / 64, 1, 1);
            }
            rt_emit_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
                            VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        }
    }

    // Batch independent builds and refits before the TLAS reads their results.
    uint32_t pending_compact_count = 0u;
    // Guard against WAW on shared scratch buffer from any previous frame's AS builds.
    rt_emit_barrier(cb,
                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
    if (any_blas_build) {
        rt_ensure_compact_pool(a);
        vkq_drain();
        RtBuildBatch *batch = &a->batch;
        uint32_t n = 0;
        uint32_t queries[RT_BUILD_BATCH];
        uint32_t nq = 0;
        for (uint32_t i = 0u; i < a->blas_cap; i++) {
            RtBlasEntry *e = &a->blas[i];
            if (!e->alive || e->last_used_frame != a->frame_index) continue;
            if (!e->needs_build && !e->wants_refit) continue;
            if (e->as == VK_NULL_HANDLE) continue;

            VkAccelerationStructureGeometryKHR geom;
            rt_fill_tri_geom(e, &geom);
            uint32_t tris = rt_triangle_count(e->vertex_count, e->index_count, e->index_type);
            bool is_refit = e->wants_refit && e->built_once;
            uint64_t scratch_req = is_refit
                ? (e->update_scratch_size ? e->update_scratch_size : e->build_scratch_size)
                : e->build_scratch_size;
            VkDeviceAddress scratch_addr = rt_scratch_slice(a, scratch_req);
            if (scratch_addr == 0u) {
                RT_LOG("[rt] scratch slice exhausted for BLAS mesh_key=0x%llx\n",
                       (unsigned long long)e->mesh_key);
                break;
            }
            VkBuildAccelerationStructureFlagsKHR flags = e->is_dynamic
                ? (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR)
                : (VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR);
            VkAccelerationStructureBuildGeometryInfoKHR bgi = {
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                .flags = flags,
                .mode = is_refit ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                                 : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                .srcAccelerationStructure = is_refit ? e->as : VK_NULL_HANDLE,
                .dstAccelerationStructure = e->as,
                .geometryCount = 1u,
                .pGeometries = &geom,
                .scratchData.deviceAddress = scratch_addr,
            };
            VkAccelerationStructureBuildRangeInfoKHR range = {
                .primitiveCount = tris,
                .primitiveOffset = 0u,
                .firstVertex = 0u,
                .transformOffset = 0u,
            };
            batch->geom[n] = geom;
            batch->info[n] = bgi;
            batch->info[n].pGeometries = &batch->geom[n];
            batch->range[n] = range;
            batch->ptr[n] = &batch->range[n];
            if (++n == RT_BUILD_BATCH) {
                a->dispatch.cmd_build_as(cb, n, batch->info, batch->ptr);
                n = 0;
            }

            if (is_refit) a->stats.refits++;
            else a->stats.rebuilds++;

            e->built_once = true;
            e->needs_build = false;
            e->wants_refit = false;

            if (!e->is_dynamic && a->compact_pool && e->compact_state == RT_COMPACT_NONE &&
                nq < RT_BUILD_BATCH) queries[nq++] = i;
        }
        if (n) a->dispatch.cmd_build_as(cb, n, batch->info, batch->ptr);
        // Barrier: BLAS writes -> TLAS build reads.
        rt_emit_barrier(cb,
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                        VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);
        // Use the same build-to-read dependency for all compacted-size queries.
        for (uint32_t j = 0; j < nq; ++j) {
            int32_t q = rt_alloc_compact_slot(a, (int32_t)queries[j]);
            if (q < 0) break;
            RtBlasEntry *e = &a->blas[queries[j]];
            RT_RESET_QUERY_POOL(cb, a->compact_pool, (uint32_t)q, 1u);
            a->dispatch.cmd_write_as_props(cb, 1u, &e->as,
                VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, a->compact_pool, (uint32_t)q);
            e->compact_query_slot = q;
            e->compact_state = RT_COMPACT_PENDING;
            e->build_seq = vk_pending_seq();
            a->stats.compactions_queued++;
        }
    }

    // Ensure host writes to inst_buf are visible to the TLAS build.
    rt_emit_barrier(cb,
                    VK_PIPELINE_STAGE_2_HOST_BIT,
                    VK_ACCESS_2_HOST_WRITE_BIT,
                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR);

    VkDeviceAddress tlas_scratch = rt_scratch_slice(a, tlas_sizes.buildScratchSize);
    if (tlas_scratch == 0u) {
        rt_cmd_label_end(&a->dispatch, cb);
        a->tlas_valid = false;
        return false;
    }

    tlas_bgi.dstAccelerationStructure = a->tlas;
    tlas_bgi.scratchData.deviceAddress = tlas_scratch;
    VkAccelerationStructureBuildRangeInfoKHR tlas_range = {
        .primitiveCount = active_inst,
        .primitiveOffset = 0u,
        .firstVertex = 0u,
        .transformOffset = 0u,
    };
    const VkAccelerationStructureBuildRangeInfoKHR *ptlas_range = &tlas_range;
    a->dispatch.cmd_build_as(cb, 1u, &tlas_bgi, &ptlas_range);
    if (a->water_valid) {
        tlas_bgi.scratchData.deviceAddress = rt_scratch_slice(a, ws.buildScratchSize);
        a->water_valid = tlas_bgi.scratchData.deviceAddress != 0;
        if (a->water_valid) {
            tlas_geom.geometry.instances.data.deviceAddress += active_inst*sizeof(*water);
            tlas_bgi.dstAccelerationStructure = a->water_tlas;
            tlas_range.primitiveCount = water_inst;
            a->dispatch.cmd_build_as(cb, 1u, &tlas_bgi, &ptlas_range);
        }
    }

    // Barrier: AS build write -> compute shader ray-query read.
    rt_emit_barrier(cb,
                    VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                    VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_READ_BIT);

    rt_cmd_label_end(&a->dispatch, cb);

    for (uint32_t i = 0u; i < a->compact_cap; i++) {
        if (a->compact_slots[i].in_use) pending_compact_count++;
    }
    a->stats.pending_compacts = pending_compact_count;
    a->tlas_valid = true;
    a->tlas_instance_count = active_inst;
    a->stats.tlas_instances = active_inst;
    a->stats.tlas_builds++;
    return true;
}

typedef struct {
    float inv_view_proj[16];
    float cam_pos_max_dist[4];
    uint32_t params[4];
    float inv_view_quat[4];
} RtDiagPushConst;

_Static_assert(sizeof(RtDiagPushConst) == 112, "RtDiagPushConst must be 112 bytes (<= 128B Vulkan min)");

static bool rt_diag_ensure_pipeline(RtAccel *a) {
    if (a->diag_pipe != VK_NULL_HANDLE) return true;
    if (a->diag_init_failed) return false;

    char src[32768];
    if (!rt_shader_source(RT_SHD_DIAG_TRAVERSAL, src, sizeof(src))) {
        a->diag_init_failed = true;
        return false;
    }
    a->diag_module = vk_compile_glsl(src, STAGE_COMPUTE, rt_shader_name(RT_SHD_DIAG_TRAVERSAL));
    if (a->diag_module == VK_NULL_HANDLE) {
        a->diag_init_failed = true;
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[5] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 3, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 4, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo dsl_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 5u,
        .pBindings = bindings,
    };
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dsl_ci, NULL, &a->diag_dsl) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }

    VkPushConstantRange pcr = {
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0u,
        .size = sizeof(RtDiagPushConst),
    };
    VkPipelineLayoutCreateInfo pl_ci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1u,
        .pSetLayouts = &a->diag_dsl,
        .pushConstantRangeCount = 1u,
        .pPushConstantRanges = &pcr,
    };
    if (vkCreatePipelineLayout(g_vk.dev, &pl_ci, NULL, &a->diag_layout) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }

    VkComputePipelineCreateInfo cp_ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = a->diag_module,
            .pName = "main",
        },
        .layout = a->diag_layout,
    };
    if (vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &a->diag_pipe) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }

    VkSamplerCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .maxLod = 0.0f,
    };
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &a->diag_sampler) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }

    VkDescriptorPoolSize pool_sizes[4] = {
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, RT_DIAG_MAX_SETS },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_DIAG_MAX_SETS * 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RT_DIAG_MAX_SETS },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RT_DIAG_MAX_SETS },
    };
    VkDescriptorPoolCreateInfo dp_ci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = RT_DIAG_MAX_SETS,
        .poolSizeCount = 4u,
        .pPoolSizes = pool_sizes,
    };
    if (vkCreateDescriptorPool(g_vk.dev, &dp_ci, NULL, &a->diag_dpool) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }

    VkDescriptorSetLayout layouts[RT_DIAG_MAX_SETS];
    for (uint32_t i = 0u; i < RT_DIAG_MAX_SETS; i++) layouts[i] = a->diag_dsl;
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = a->diag_dpool,
        .descriptorSetCount = RT_DIAG_MAX_SETS,
        .pSetLayouts = layouts,
    };
    if (vkAllocateDescriptorSets(g_vk.dev, &dsai, a->diag_sets) != VK_SUCCESS) {
        rt_diag_destroy(a);
        a->diag_init_failed = true;
        return false;
    }
    return true;
}

bool rt_accel_record_diag(RtAccel *a, VkCommandBuffer cb, const RtDiagParams *params) {
    if (!a || !a->initialized || !a->tlas_valid || cb == VK_NULL_HANDLE || !params) return false;
    if (params->width == 0u || params->height == 0u) return false;
    if (params->depth_view == VK_NULL_HANDLE || params->normal_view == VK_NULL_HANDLE ||
        params->out_view == VK_NULL_HANDLE) {
        return false;
    }
    if (params->debug_view != DEBUG_RT_HIT_NORMALS && params->debug_view != DEBUG_RT_RAY_DISTANCE) {
        return false;
    }
    if (!rt_diag_ensure_pipeline(a)) return false;

    VkDescriptorSet set = a->diag_sets[a->diag_set_cursor % RT_DIAG_MAX_SETS];
    a->diag_set_cursor++;

    VkWriteDescriptorSetAccelerationStructureKHR as_write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1u,
        .pAccelerationStructures = &a->tlas,
    };
    VkDescriptorImageInfo depth_ii = {
        .sampler = a->diag_sampler,
        .imageView = params->depth_view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    VkDescriptorImageInfo norm_ii = {
        .sampler = a->diag_sampler,
        .imageView = params->normal_view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    VkDescriptorImageInfo out_ii = {
        .imageView = params->out_view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    bool has_meta = (params->meta_buf != VK_NULL_HANDLE && params->meta_size >= sizeof(RtInstanceMeta));
    VkBuffer fb_buf = a->inst_buf[a->inst_ring % RT_FRAMES_IN_FLIGHT].buf;
    VkDescriptorBufferInfo meta_bi = {
        .buffer = has_meta ? params->meta_buf : fb_buf,
        .offset = 0u,
        .range = has_meta ? params->meta_size : VK_WHOLE_SIZE,
    };
    VkWriteDescriptorSet writes[5] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &as_write,
          .dstSet = set, .dstBinding = 0u, .descriptorCount = 1u,
          .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &depth_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = &norm_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 3u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = &out_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 4u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &meta_bi },
    };
    vkUpdateDescriptorSets(g_vk.dev, 5u, writes, 0u, NULL);

    RtDiagPushConst pc;
    memcpy(pc.inv_view_proj, params->inv_view_proj, sizeof(pc.inv_view_proj));
    pc.cam_pos_max_dist[0] = rt_sanitize_f32(params->cam_pos[0], 0.0f);
    pc.cam_pos_max_dist[1] = rt_sanitize_f32(params->cam_pos[1], 0.0f);
    pc.cam_pos_max_dist[2] = rt_sanitize_f32(params->cam_pos[2], 0.0f);
    pc.cam_pos_max_dist[3] = rt_clamp_f32(params->max_dist > 0.0f ? params->max_dist : 1000.0f, 1.0f, 100000.0f);
    pc.params[0] = params->width;
    pc.params[1] = params->height;
    pc.params[2] = (uint32_t)params->debug_view;
    pc.params[3] = (params->depth_minus_one ? 1u : 0u) |
                   (params->cast_reflect ? 2u : 0u) |
                   (has_meta ? 4u : 0u);
    if (params->has_view) {
        rt_view3x4_inv_rot_quat(params->view_3x4, pc.inv_view_quat);
    } else {
        pc.inv_view_quat[0] = 0.0f;
        pc.inv_view_quat[1] = 0.0f;
        pc.inv_view_quat[2] = 0.0f;
        pc.inv_view_quat[3] = 1.0f;
    }

    const float lbl_color[4] = { 0.90f, 0.45f, 0.95f, 1.0f };
    RT_GP_MARK(cb, "rt: diag traversal (%s)", rt_debug_view_name(params->debug_view));
    vkq_drain();
    rt_cmd_label_begin(&a->dispatch, cb, "RT: Diag Traversal", lbl_color);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, a->diag_pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, a->diag_layout, 0u, 1u, &set, 0u, NULL);
    vkCmdPushConstants(cb, a->diag_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, sizeof(pc), &pc);
    vkCmdDispatch(cb, (params->width + 7u) / 8u, (params->height + 7u) / 8u, 1u);
    rt_cmd_label_end(&a->dispatch, cb);
    return true;
}

VkDeviceAddress rt_accel_water_address(const RtAccel *a) {
    if (!a || !a->tlas_valid) return 0;
    return a->water_valid ? a->water_bda : a->tlas_bda;
}

VkAccelerationStructureKHR rt_accel_tlas(const RtAccel *a) {
    return (a && a->tlas_valid) ? a->tlas : VK_NULL_HANDLE;
}

uint32_t rt_accel_instance_count(const RtAccel *a) {
    return (a && a->tlas_valid) ? a->tlas_instance_count : 0u;
}

bool rt_accel_instance_geom(const RtAccel *a, uint32_t inst_idx, RtInstanceGeomInfo *out) {
    if (!a || !out || inst_idx >= a->pending_count) return false;
    const RtPendingInstance *pi = &a->pending[inst_idx];
    if (pi->blas_slot < 0 || (uint32_t)pi->blas_slot >= a->blas_cap) return false;
    const RtBlasEntry *e = &a->blas[pi->blas_slot];
    if (!e->alive) return false;
    out->generation = e->generation;
    out->vb_bda = e->vb.bda;
    out->ib_bda = e->ib.bda;
    out->vertex_stride = e->vertex_stride;
    out->pos_offset = e->pos_offset;
    out->normal_offset = e->normal_offset;
    out->uv_offset = e->uv_offset;
    out->pos_format = e->pos_format;
    out->normal_format = e->normal_format;
    out->uv_format = e->uv_format;
    out->index_type = e->index_type;
    out->is_opaque = e->is_opaque;
    out->is_dynamic = e->is_dynamic;
    return true;
}

const RtAccelStats *rt_accel_stats(const RtAccel *a) {
    return a ? &a->stats : NULL;
}

const VkAccelerationStructureInstanceKHR *rt_accel_packed_instances(const RtAccel *a, uint32_t *out_count) {
    if (out_count) *out_count = (a && a->tlas_valid) ? a->tlas_instance_count : 0u;
    return (a && a->tlas_valid) ? a->packed : NULL;
}
