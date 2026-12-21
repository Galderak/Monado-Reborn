// Phase 3 Step 4B: Half-res (or full-res) per-pixel 1st-bounce cosine-weighted diffuse RTGI pass.
#pragma once

#include "rt_common.h"
#include "rt_ddgi.h"
#include "rt_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtGi RtGi;

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView material_etc_view;
    VkImageView env_cube_view; // optional (VK_NULL_HANDLE -> procedural sky)
    VkImageView lit_view;      // optional (live rasterized scene lighting for screen-space hit radiance)
    VkImageView shadow_view;
    VkImageView velocity_view; // optional (XCDE gTVelocity for full-res shadow temporal reprojection)
    bool reset_history;
} RtGiViews;

typedef struct {
    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;
    bool half_res;
    uint64_t dispatches;
    uint64_t resizes;
} RtGiStats;

static inline void rt_gi_calc_dims(uint32_t full_w, uint32_t full_h, bool half_res,
                                   uint32_t *out_w, uint32_t *out_h) {
    if (out_w) *out_w = half_res ? ((full_w + 1u) / 2u) : full_w;
    if (out_h) *out_h = half_res ? ((full_h + 1u) / 2u) : full_h;
}

RtGi *rt_gi_create(void);
void rt_gi_free(RtGi *g);

bool rt_gi_init(RtGi *g, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg);
bool rt_gi_resize(RtGi *g, uint32_t full_width, uint32_t full_height, bool half_res);
void rt_gi_destroy(RtGi *g);

// Records dedicated full-res hardware RT directional sun/moon shadow pass + temporal/edge-aware denoiser.
bool rt_gi_record_shadow(RtGi *g, VkCommandBuffer cb, RtScene *scene, RtDdgi *ddgi,
                         VkAccelerationStructureKHR tlas, const RtGiViews *views,
                         const RtConfig *cfg);

// Records 1 spp cosine-weighted diffuse RTGI pass into strictly separate raw diffuse target.
// ddgi must be initialized so Set 2 descriptor bindings stay valid (disable via cfg->rt_ddgi = false).
bool rt_gi_record(RtGi *g, VkCommandBuffer cb, RtScene *scene, RtDdgi *ddgi,
                  VkAccelerationStructureKHR tlas, const RtGiViews *views,
                  const RtConfig *cfg);

VkImage rt_gi_raw_image(const RtGi *g);
VkImageView rt_gi_raw_view(const RtGi *g);
VkImageView rt_gi_shadow_view(const RtGi *g);
VkFormat rt_gi_raw_format(const RtGi *g);
const RtGiStats *rt_gi_stats(const RtGi *g);

#ifdef __cplusplus
}
#endif
