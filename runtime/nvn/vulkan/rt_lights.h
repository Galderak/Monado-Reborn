#pragma once
#include "rt_common.h"

// CB4 is a reused pool. Only the point IDs referenced by the current clustered
// draw are live. A sphere can overlap a cluster even when the bulb is hidden.
static inline unsigned rt_read_point_lights(RtGbufferInput *gb, const void *header, size_t hsize,
        const void *table, size_t tsize, const uint8_t *ids, size_t isize,
        const void *cb4, size_t csize) {
    memset(gb->points, 0, sizeof(gb->points));
    if (!gb->camera.ok || !header || hsize < 28 || !table || !ids || !cb4) return 0;
    uint32_t dims[3];
    memcpy(dims, (const uint8_t *)header + 16, sizeof(dims));
    for (unsigned i = 0; i < 3; ++i)
        if (!dims[i] || dims[i] > 64) return 0;
    unsigned cells = dims[0] * dims[1] * dims[2];
    if (cells > tsize / 8) return 0;
    bool active[256] = {false};
    for (unsigned i = 0; i < cells; ++i) {
        uint32_t cell[2];
        memcpy(cell, (const uint8_t *)table + 8*i, sizeof(cell));
        unsigned off = cell[0], np = cell[1] & 65535u, ns = cell[1] >> 16;
        if (!np || np > 256 || off > isize || np + ns > isize - off) continue;
        for (unsigned j = 0; j < np; ++j) active[ids[off+j]] = true;
    }
    const float *v = gb->camera.view;
    float distances[RT_POINT_COUNT];
    unsigned count = 0;
    for (unsigned i = 0; i < 256 && i < csize / 48; ++i) {
        if (!active[i]) continue;
        float q[12];
        memcpy(q, (const uint8_t *)cb4 + 48*i, sizeof(q));
        // Exclude broad fill lights already handled by raster lighting.
        if (!(q[8] >= 1.0f/16 && q[8] < 1 && q[11] > 0 && q[11] <= 16)) continue;
        float d2 = q[4]*q[4] + q[5]*q[5] + q[6]*q[6];
        if (!(d2 < 96*96)) continue;
        RtPointLight light;
        bool valid = true;
        for (unsigned k = 0; k < 3; ++k) {
            float x = v[k]*(q[4]-v[3]) + v[k+4]*(q[5]-v[7]) + v[k+8]*(q[6]-v[11]);
            if (!isfinite(x) || !(q[k] >= 0 && q[k] <= 100)) valid = false;
            light.pos_radius[k] = x;
            light.color_power[k] = q[k];
        }
        if (!valid || q[0]+q[1]+q[2] < 0.05f) continue;
        light.pos_radius[3] = 1.0f/q[8];
        light.color_power[3] = q[11];
        unsigned j = count;
        while (j && distances[j-1] > d2) {
            if (j < RT_POINT_COUNT) {
                distances[j] = distances[j-1];
                gb->points[j] = gb->points[j-1];
            }
            --j;
        }
        if (j < RT_POINT_COUNT) {
            distances[j] = d2;
            gb->points[j] = light;
            if (count < RT_POINT_COUNT) ++count;
        }
    }
    return count;
}
