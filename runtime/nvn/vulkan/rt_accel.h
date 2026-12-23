// Acceleration structure (BLAS cache + compaction + dynamic refit + per-frame TLAS)
// and Phase 1 diagnostic ray-query traversal pass.
#pragma once

#include "rt_common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Forward declaration (matches real VkBuffer/VmaAllocation when compiled in Monado).
typedef struct RtAccel RtAccel;

typedef struct {
    uint32_t max_blas_entries;      // default 3072
    uint32_t max_instances;         // default RT_DEFAULT_MAX_INSTANCES
    uint32_t max_pending_compacts;  // default 64
    uint64_t initial_scratch_bytes; // default 16 MiB
} RtAccelDesc;

typedef struct {
    uint32_t blas_count;
    uint32_t static_blas_count;
    uint32_t dynamic_blas_count;
    uint32_t pending_compacts;
    uint32_t tlas_instances;
    uint32_t water_instances;
    uint64_t cache_hits;
    uint64_t cache_misses;
    uint64_t evictions;
    uint64_t refits;
    uint64_t rebuilds;
    uint64_t compactions_queued;
    uint64_t compactions_done;
    uint64_t tlas_builds;
    uint64_t tlas_skipped_empty;
    uint64_t scratch_capacity;
    uint64_t scratch_used;
} RtAccelStats;

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView out_view;
    VkBuffer meta_buf;
    VkDeviceSize meta_size;
    uint32_t width;
    uint32_t height;
    float inv_view_proj[16];
    float view_3x4[12];
    bool has_view;
    float cam_pos[3];
    float max_dist;
    RtDebugView debug_view; // DEBUG_RT_HIT_NORMALS or DEBUG_RT_RAY_DISTANCE
    bool depth_minus_one;
    bool cast_reflect;
} RtDiagParams;

typedef struct {
    uint64_t generation;
    uint64_t vb_bda;
    uint64_t ib_bda;
    uint32_t vertex_stride;
    uint32_t pos_offset;
    uint32_t normal_offset;
    uint32_t uv_offset;
    VkFormat pos_format;
    VkFormat normal_format;
    VkFormat uv_format;
    VkIndexType index_type;
    bool is_opaque;
    bool is_dynamic;
} RtInstanceGeomInfo;

RtAccel *rt_accel_create(void);
void rt_accel_free(RtAccel *a);

bool rt_accel_init(RtAccel *a, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtAccelDesc *desc);
void rt_accel_reset(RtAccel *a);
void rt_accel_destroy(RtAccel *a);

void rt_accel_begin_frame(RtAccel *a, uint64_t frame_index);
// Returns instance index (>= 0) on success, or -1 if skipped/OOM.
int32_t rt_accel_submit_draw(RtAccel *a, const RtDrawCapture *draw);
// Append only if the original static BLAS is still resident. Call after all live draws.
int32_t rt_accel_reuse_static(RtAccel *a, uint64_t key, uint64_t generation, const float transform[12], bool is_opaque);
// Builds/refits dirty BLASes and builds the frame TLAS. Returns true if TLAS is valid and ready for traversal.
bool rt_accel_build_tlas(RtAccel *a, VkCommandBuffer cb);

bool rt_accel_record_diag(RtAccel *a, VkCommandBuffer cb, const RtDiagParams *params);

VkDeviceAddress rt_accel_water_address(const RtAccel *a);
VkAccelerationStructureKHR rt_accel_tlas(const RtAccel *a);
uint32_t rt_accel_instance_count(const RtAccel *a);
bool rt_accel_instance_geom(const RtAccel *a, uint32_t inst_idx, RtInstanceGeomInfo *out);
const RtAccelStats *rt_accel_stats(const RtAccel *a);
// Exposed for standalone verification of packed TLAS instance records.
const VkAccelerationStructureInstanceKHR *rt_accel_packed_instances(const RtAccel *a, uint32_t *out_count);

#ifdef __cplusplus
}
#endif
