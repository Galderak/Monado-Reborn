// Optional render-thread diagnostics. One row per present, even when RT never ran.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t lighting, post, candidate;
    unsigned world, instances, retained, blas, textures, probes, invalid_planes;
    unsigned miss_layout, miss_vertex, miss_range, miss_builder;
    unsigned eligible, captured_draws, accepted;
    unsigned base_color, metal, smooth, normal_map, cutout;
    uint64_t resets, cuts;
    bool inferred, camera, inputs, shadow, sun, tlas, ddgi, gi, reflections, denoise, upsample, composite;
    float gpu_ms, yaw, light;
    uint64_t sampled;
    uint32_t counters[20];
} RtCoverage;

extern RtCoverage rt_cov;
const char *rt_coverage_present(uint64_t frame, bool active, bool gi, bool reflections, bool ddgi);

#ifndef RT_STANDALONE_TEST
#include <vulkan/vulkan.h>
void rt_sample_init(PFN_vkGetBufferDeviceAddress address);
uint64_t rt_sample_begin(uint64_t frame);
void rt_sample_end(VkCommandBuffer cb);
bool rt_sample_enabled(void);
void rt_sample_destroy(void);
#endif
