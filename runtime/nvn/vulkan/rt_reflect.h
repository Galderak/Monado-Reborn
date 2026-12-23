// Phase 2 RT Reflections pass: half-res (or full-res) GGX VNDF 1 spp glossy reflections.
#pragma once

#include "rt_common.h"
#include "rt_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtReflect RtReflect;

typedef struct {
    VkImageView depth_view;
    VkImageView normal_view;
    VkImageView material_etc_view;
    VkImageView env_cube_view;      // optional (VK_NULL_HANDLE -> procedural sky)
    VkImageView lit_view;           // optional (live rasterized scene lighting for screen-space hit radiance)
    VkDescriptorSetLayout ddgi_dsl; // Set 2 DDGI layout (required by shared hit-shading header)
    VkDescriptorSet ddgi_set;       // Set 2 DDGI descriptor set
    bool reset_history;
} RtReflectViews;

typedef struct {
    uint32_t full_width;
    uint32_t full_height;
    uint32_t trace_width;
    uint32_t trace_height;
    bool half_res;
    uint64_t dispatches;
    uint64_t resizes;
} RtReflectStats;

static inline void rt_reflect_calc_dims(uint32_t full_w, uint32_t full_h, bool half_res,
                                        uint32_t *out_w, uint32_t *out_h) {
    if (out_w) *out_w = half_res ? ((full_w + 1u) / 2u) : full_w;
    if (out_h) *out_h = half_res ? ((full_h + 1u) / 2u) : full_h;
}

RtReflect *rt_reflect_create(void);
void rt_reflect_free(RtReflect *r);

bool rt_reflect_init(RtReflect *r, const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg);
bool rt_reflect_resize(RtReflect *r, uint32_t full_width, uint32_t full_height, bool half_res);
void rt_reflect_destroy(RtReflect *r);

bool rt_reflect_record(RtReflect *r, VkCommandBuffer cb, RtScene *scene,
                       VkAccelerationStructureKHR tlas, const RtReflectViews *views,
                       const RtConfig *cfg);
bool rt_reflect_record_water(RtReflect *r, VkCommandBuffer cb, RtScene *scene,
                             VkAccelerationStructureKHR tlas, const RtReflectViews *views,
                             VkImageView comp_out_view, const RtConfig *cfg);

VkImage rt_reflect_raw_image(const RtReflect *r);
VkImageView rt_reflect_raw_view(const RtReflect *r);
VkFormat rt_reflect_raw_format(const RtReflect *r);
const RtReflectStats *rt_reflect_stats(const RtReflect *r);

#ifdef __cplusplus
}
#endif
