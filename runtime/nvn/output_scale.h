// Output resolution (runtime/nvn/output_scale.c), shared by the Metal and Vulkan backends.
#pragma once
#include <math.h>
#include <stdbool.h>

typedef struct {
    double sx, sy;             // render-target scale (relative to the game's frame size, output_scale_set_base)
    unsigned fsr_w, fsr_h;    // fixed FSR output in pixels, or zero to use the presentation size
    double shape;              // window aspect / 16:9 when the camera is widened, else 1
    double vx, vy, vw, vh;     // where the image is drawn in the window (pixels)
} OutScale;

// [XCDE] T283: the camera's stored vertical field of view for a widened aspect under 16:9 (16:10): the 16:9 horizontal
// angle is kept and the vertical one grows (tan of the half angle times (16/9) / aspect), so the scene is not cut at
// the sides and the game's 16:9 marker projection lands where the scene draws. `half` turns the stored value into the
// half angle in radians (the camera's tanf argument). Wider aspects (and a bad half) return the value unchanged.
static inline float output_scale_tall_fov(float stored, float half, float aspect) {
    const float a169 = 16.0f / 9.0f;
    if (!(aspect > 0.1f && aspect < a169 - 0.001f) || !(half > 0) || !(stored > 0)) return stored;
    float t = tanf(stored * half) * (a169 / aspect);
    float r = atanf(t) / half;
    return r > 0 && r < 3.1f / half ? r : stored;
}

// dw x dh: the window's drawable size in pixels; now: seconds; gpu_ms: GPU time of the last frame (< 0: unknown)
void output_scale(double dw, double dh, bool reshape_allowed, double now, double gpu_ms, OutScale *o);
double output_scale_dynamic_factor(void);
// [XCDE] T146: the game's own frame size (its NVN window textures); the scale is relative to it (default 1920x1080)
void output_scale_set_base(int w, int h);
