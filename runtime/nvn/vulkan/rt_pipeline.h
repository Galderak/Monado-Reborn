// Phase 4: Top-level RT subsystem orchestrator & single entry point for exec.c / device.c / post.c.
#pragma once

#include "rt_common.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RT_TIMING_SLOTS = 16u,
    RT_TIMING_FRAMES = 3u,
};

typedef enum {
    RT_TS_FRAME_START = 0,
    RT_TS_TLAS_BEGIN = 1,
    RT_TS_TLAS_END = 2,
    RT_TS_DDGI_BEGIN = 3,
    RT_TS_DDGI_END = 4,
    RT_TS_REFL_BEGIN = 5,
    RT_TS_REFL_END = 6,
    RT_TS_GI_BEGIN = 7,
    RT_TS_GI_END = 8,
    RT_TS_DENOISE_BEGIN = 9,
    RT_TS_DENOISE_END = 10,
    RT_TS_UPSAMPLE_BEGIN = 11,
    RT_TS_UPSAMPLE_END = 12,
    RT_TS_COMPOSITE_BEGIN = 13,
    RT_TS_COMPOSITE_END = 14,
    RT_TS_FRAME_END = 15,
} RtTimestampSlot;

typedef struct {
    bool initialized;
    bool disabled_oom;
    uint32_t width;
    uint32_t height;
    uint64_t frames_executed;
    uint64_t draws_captured;
    uint32_t retained_instances;
    uint64_t resizes;
    uint64_t resets;
    float pass_ms[7]; // tlas, ddgi, refl, gi, denoise, upsample, composite
} RtPipelineStats;

bool rt_init(void);
bool rt_init_with(const RtDeviceCaps *caps, const RtDispatch *dispatch, const RtConfig *cfg);
void rt_shutdown(void);
void rt_reset(void);
void rt_on_resize(uint32_t width, uint32_t height);

// Consume once per present. Only suppress native effects replaced by a completed composite.
typedef struct { bool gi, reflections, shadows; } RtFrameEffects;
RtFrameEffects rt_finish_frame(void);
bool rt_active(void);
bool rt_capturing_scene(void);

void rt_texture_gone(const TexBackend *b);
void rt_begin_capture_frame(uint64_t frame_index);
void rt_capture_draw(const RtDrawCapture *draw);
void rt_execute_frame(VkCommandBuffer cb, const RtGbufferInput *gb);
VkImageView rt_debug_present_view(void);

void rt_set_config(const RtConfig *cfg);
const RtConfig *rt_get_config(void);
const RtPipelineStats *rt_pipeline_stats(void);

#ifdef __cplusplus
}
#endif
