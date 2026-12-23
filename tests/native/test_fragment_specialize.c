#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The matcher only inspects the sampler handle. Keep this test GPU independent.
typedef struct { uintptr_t sampler; } VkDescriptorImageInfo;
static uint64_t hmix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
#include "nvn/vulkan/fragment_specialize.h"
#include "nvn/vulkan/cluster_cull.h"

int main(void) {
    assert(!native_cluster_src("void main() {}"));
    assert(!native_cluster_src("    r38 = as_u(float(r9));\nchanged\n    r21 = as_u((as_f(r7) * as_f(r21)));"));
    assert(!native_light_src("void main() {}"));
    assert(!native_light_src("    r38 = as_u(saturate((as_f(r38) + as_f(0xbf800000u))));\n"
                             "changed\n    { vec4 t = texture(t8, vec2(as_f(r39), as_f(r28)));"));
    char block[13000];
    memset(block, ' ', sizeof block);
    memcpy(block, "begin", 5);
    char *end = block + sizeof block - 4;
    strcpy(end, "end");
    assert(!replace_light_loops(block, block + 5, block + 6));
    assert(!replace_light_loops(block, block + 5, block + 4000));
    char *lights = replace_light_loops(block, block + 5, end);
    assert(lights && !strncmp(lights, "begin", 5));
    const char *point = strstr(lights, "subgroupBroadcastFirst(r8)");
    assert(point && strstr(point, "bool spot = false;"));
    const char *spot = strstr(point, "subgroupBroadcastFirst(r8+r41)");
    assert(spot && strstr(spot, "bool spot = true;"));
    assert(strstr(spot, "subgroupBroadcastFirst(r35)"));
    assert(!strcmp(lights + strlen(lights) - 3, "end"));
    assert(!strstr(lights, "nd > -1e-5"));
    free(lights);
    char *lights_cull = replace_light_loops_ex(block, block + 5, end, true);
    assert(lights_cull && strstr(lights_cull, "if (!(nd > -1e-5)) continue;"));
    free(lights_cull);

    assert(!sampler_split(0, 10));
    assert(!sampler_split(0x40387bf6ab109d48ull, 11));
    assert(sampler_split(0x40387bf6ab109d48ull, 10) == 10);
    assert(sampler_split(0x6e4c3ff7d830c3daull, 15) == 15);
    assert(sampler_split(0xa0705298ac9b78bdull, 17) == 17);
    assert(sampler_split(0xf934ec04bdfac73full, 16) == 12);
    assert(sampler_split(0x8221617e3267badeull, 25) == 21);

    VkDescriptorImageInfo inputs[25];
    for (int i = 0; i < 25; ++i) inputs[i].sampler = i < 21 ? 123 : 456;
    assert(samplers_match(inputs, 25, 21));
    assert(!samplers_match(inputs, 25, 25));
    assert(!samplers_match(inputs, 25, 0));
    for (int i = 0; i < 25; ++i) {
        uintptr_t old = inputs[i].sampler;
        inputs[i].sampler = 789;
        assert(!samplers_match(inputs, 25, 21));
        inputs[i].sampler = old;
    }
    inputs[0].sampler = 0;
    assert(!samplers_match(inputs, 1, 1));

    char src[4096] = "#version 450\n";
    for (unsigned i = 0; i < 25; ++i) {
        size_t used = strlen(src);
        snprintf(src + used, sizeof src - used, "layout(set = 1, binding = %u) uniform sampler2D t%u;\n", 32 + i, i);
    }
    strcat(src, "void main() { vec4 v = texture(t24, vec2(0)); }\n");
    char *result = shared_sampler_src(src, 25, 21);
    assert(result && strstr(result, "#version 450\n"));
    assert(strstr(result, "binding = 56) uniform texture2D tex24;"));
    assert(strstr(result, "#define t20 sampler2D(tex20, sharedS0)"));
    assert(strstr(result, "#define t24 sampler2D(tex24, sharedS21)"));
    assert(!strstr(result, "uniform sampler sharedS20;"));
    assert(strstr(result, "void main() { vec4 v = texture(t24, vec2(0)); }"));
    free(result);
    assert(!shared_sampler_src(src, 26, 21));
    assert(!shared_sampler_src(src, 25, 26));
    *strstr(src, "t19;") = 'x';
    assert(!shared_sampler_src(src, 25, 21));

    // Cluster 3D AABB culling guards and behavior
    uint32_t hdr[12] = {64, 60, 0, 0, 20, 12, 16, 0, 0, 0, 0, 0};
    float *fhdr = (float *)hdr;
    fhdr[8] = -1.60944f; fhdr[9] = 3.25219f; fhdr[10] = 15.0f;
    float cb3[16] = {0};
    cb3[0] = 0.73638f; cb3[5] = 0.41421f; cb3[11] = -1.0f;
    float cb4[24] = {0}; // 2 point lights
    // pt0: right side (x=+20, y=0, z=-10, R=5 -> invR=0.2); cannot reach left cluster ix=0
    cb4[4] = 20.0f; cb4[5] = 0.0f; cb4[6] = -10.0f; cb4[8] = 0.2f;
    // pt1: center (x=0, y=0, z=-10, R=20 -> invR=0.05); reaches cluster (ix=10, iy=6, iz=3)
    cb4[12 + 4] = 0.0f; cb4[12 + 5] = 0.0f; cb4[12 + 6] = -10.0f; cb4[12 + 8] = 0.05f;
    float cb5[32] = {0}; // 2 spot lights
    // sp0: at (0,0,-10), R=20 (invR=0.05), cone pointing +z (behind camera, so dot(center-p, cone) < 0 for z < -10)
    // Wait: for z in [-12.6, -9.2], p.z can be -9.2 > -10, so put sp0 at z=-5 with cone (0,0,-1) pointing away from deeper slices!
    // Wait: cone = (0,0,1), center=(0,0,-15), p.z in [-9.2, -6.8] => (cz - pz)*1 = -15 - (-6.8) = -8.2 < 0 => culled!
    cb5[4] = 0.0f; cb5[5] = 0.0f; cb5[6] = -15.0f; cb5[8] = 0.5f; cb5[12] = 0.0f; cb5[13] = 0.0f; cb5[14] = 1.0f; cb5[15] = 0.05f;
    uint32_t tbl[3840 * 2] = {0};
    uint8_t lst[64] = {0};
    // Cluster (ix=0, iy=6, iz=2): left edge, z in [-9.2, -6.8], contains pt0 (miss), pt1 (hit), sp0 (cone miss)
    uint32_t c_left = (0u * 12u + 6u) * 16u + 2u;
    tbl[c_left * 2] = 0; tbl[c_left * 2 + 1] = 2u | (1u << 16);
    lst[0] = 0; lst[1] = 1; lst[2] = 0;
    ClusterCullStats cs;
    assert(cluster_cull_tighten(hdr, sizeof hdr, tbl, sizeof tbl, lst, sizeof lst,
                                cb3, sizeof cb3, cb4, sizeof cb4, cb5, sizeof cb5, &cs));
    assert(cs.ran && cs.orig_entries == 3u && cs.kept_entries == 1u);
    assert((tbl[c_left * 2 + 1] & 0xffffu) == 1u && (tbl[c_left * 2 + 1] >> 16) == 0u);
    assert(lst[tbl[c_left * 2]] == 1u);
    // Guard rejection: skewed projection leaves table untouched
    cb3[1] = 0.25f;
    assert(!cluster_cull_tighten(hdr, sizeof hdr, tbl, sizeof tbl, lst, sizeof lst,
                                 cb3, sizeof cb3, cb4, sizeof cb4, cb5, sizeof cb5, &cs));
    assert(!cs.ran);
    puts("fragment specialization guards passed");
}
