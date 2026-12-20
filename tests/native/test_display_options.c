// [XCDE] T256/T257/T258: route, SDK queue and native-FPS behavior without GPU/game assets.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "../../runtime/vulkan_policy.h"
#include "../../runtime/fps_meter.h"
#include "../../runtime/dlss_policy.h"
int main(void) {
    bool fallback;
    assert(xcde_vulkan_route(XCDE_VK12 | XCDE_VK13 | XCDE_VK14, 14, 0, &fallback) == 14 && !fallback);
    assert(xcde_vulkan_route(XCDE_VK12 | XCDE_VK13, 14, 12, &fallback) == 12 && !fallback);
    assert(xcde_vulkan_route(XCDE_VK13, 14, 12, &fallback) == 13 && fallback);
    assert(xcde_vulkan_route(XCDE_VK12 | XCDE_VK13 | XCDE_VK14, 13, 14, &fallback) == 13 && fallback);
    assert(!xcde_vulkan_route(0, 14, 0, &fallback));
    uint32_t graphics, compute;
    xcde_dlss_queue_indices(0, 0, &graphics, &compute); assert(graphics == 0 && compute == 0);
    xcde_dlss_queue_indices(2, 3, &graphics, &compute); assert(graphics == 1 && compute == 3);
    xcde_dlss_queue_indices(0, 1, &graphics, &compute); assert(graphics == 0 && compute == 1);
    const int rates[] = {30, 60, 120, 144, 165};
    for (unsigned j = 0; j < sizeof rates / sizeof rates[0]; ++j) {
        XcdeFpsMeter meter = {0};
        for (int i = 0; i <= rates[j] * 2; ++i) xcde_fps_tick(&meter, (uint64_t)i * 1000000000ull / (unsigned)rates[j]);
        assert(fabs(meter.fps - rates[j]) < 0.001);
        assert(fabs(meter.ms - 1000.0 / rates[j]) < 0.001);
        double old = meter.fps; xcde_fps_tick(&meter, meter.last); assert(meter.fps == old);
        xcde_fps_tick(&meter, meter.last + 3000000000ull); assert(!meter.fps && !meter.intervals);
    }
    // [XCDE] GH-406: a suspension resume re-anchors the meter at the resume tick, so a <2 s gap (which the
    // >2 s gap rule above would count as a frame) does not publish as a huge frame time.
    {
        XcdeFpsMeter meter = {0};
        uint64_t t = 5000000000ull;
        for (int i = 0; i <= 60; i++) xcde_fps_tick(&meter, t + (uint64_t)i * 16666667ull);
        assert(meter.fps > 59.0 && meter.fps < 61.0);
        uint64_t resume = t + 1000000000ull + 1500000000ull;  // 1.5 s spent suspended
        xcde_fps_meter_reset(&meter, resume);
        assert(!meter.fps && !meter.ms && !meter.intervals);
        xcde_fps_tick(&meter, resume); assert(!meter.fps && !meter.intervals);  // the resume tick itself
        xcde_fps_tick(&meter, resume + 29000000ull);  // first resumed frame (~29 ms at parked clocks): skipped
        assert(!meter.fps && !meter.intervals && meter.last == resume + 29000000ull);
        for (int i = 1; i <= 36; i++) xcde_fps_tick(&meter, resume + 29000000ull + (uint64_t)i * 16666667ull);
        assert(fabs(meter.fps - 60.0) < 1.0 && fabs(meter.ms - 1000.0 / 60.0) < 1.0);
    }
    puts("display options: Vulkan routes, zero-extra SL queues and native FPS passed"); return 0;
}
