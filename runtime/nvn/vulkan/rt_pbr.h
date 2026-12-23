#pragma once
#include "rt_material.h"

// Inputs to the guest metallic/smoothness expressions. Texture IDs are
// one-based like RtLayerBindings. CB4 offsets below are in floats.
typedef struct {
    uint8_t texture[3];
    float value[8];
    uint32_t kind;
} RtPropertyPlan;

static inline RtPropertyPlan rt_property_plan(uint64_t fs, uint32_t mode, RtCbView cb) {
    RtPropertyPlan p = {0};
    uint32_t expected = 0;
    uint8_t offsets[8] = {0};
    unsigned n = 0;
    // Layered plans require the already validated VS, layout and color inputs.
#define INPUTS(layer, a, b, c, ...) do { \
    expected = RT_LAYER_##layer; \
    p = (RtPropertyPlan){.texture = {a,b,c}, .kind = 1}; \
    const uint8_t args[] = {0, __VA_ARGS__}; \
    n = sizeof(args)-1; memcpy(offsets, args+1, n); \
} while (0)
    switch (fs) {
    case 0x9fc29dfa76b86ffbull: INPUTS(LIGHTEN, 10,9,0, 10); break;
    case 0x1e0da936056c7f11ull: INPUTS(OVERLAYS, 6,7,10); break;
    case 0x5ee92265312280abull: INPUTS(MULTI_MASK, 9,0,0, 15,13); break;
    case 0x5070c5020898ba46ull: INPUTS(DARKEN, 10,0,0); break;
    case 0xf934ec04bdfac73full: INPUTS(TILE_DARKEN, 11,12,0); break;
    case 0x77ab0d72468541c7ull: INPUTS(PROJECTED_UV, 9,0,0, 19,17); break;
    case 0x7deb692a29ba4fadull: INPUTS(MULTI_UV, 7,18,0, 0,18); break;
    case 0x943f6b7427a09f83ull: INPUTS(MULTI_UV, 6,13,0, 16,13); break;
    case 0xd4a4b63fd76e837eull: INPUTS(MULTI_UV, 11,18,23, 1,20,0); break;
    case 0xa256df7f17521742ull:
    case 0xe2547ff82aaec0c0ull: INPUTS(PROJECTED, 0,0,0, 14,0,13); break;
    case 0xe1de23944ab9ee2dull: INPUTS(PROJECTED_PAINT, 9,0,0, 12,11); break;
    case 0x414c354eadda16e0ull: INPUTS(PROJECTED_SUM, 5,0,0, 7,6); break;
    case 0xfeac494f4cc08c6cull: INPUTS(TILE_OVERLAY, 0,0,0, 20,1,19,0,18); break;
    case 0xacaca92ff948992dull: INPUTS(TILE_HEIGHT, 0,0,0, 27,2,25,1,0,24); break;
    case 0xd4d890319b7d97e2ull:
    case 0x0229ccf08797cb03ull: INPUTS(TILE_HEIGHT, 0,0,0, 19,1,17,0); break;
    case 0xa9efdf3bb3b02166ull: INPUTS(HEIGHT_MASK_SUM, 0,0,0, 20,2,1,0); break;
    case 0x25d956f23c94c022ull: INPUTS(HEIGHT_THREE, 0,0,0, 13,2,1,0); break;
    case 0xb940e1d30f8f7498ull: INPUTS(SKIN_PAINT, 7,0,0, 4,3); break;
    case 0x5f3c58c8c0579890ull:
    case 0x497c7746f9d71047ull:
    case 0xeaacd5de3c92db83ull:
    case 0xf42dc8ac350a98c0ull: {
        bool blue = fs == 0xf42dc8ac350a98c0ull;
        p.kind = blue ? 3 : 2;
        p.texture[0] = blue || fs == 0xeaacd5de3c92db83ull ? 4 : 3;
        offsets[0] = blue ? 6 : 1;
        offsets[1] = blue ? 5 : 0;
        n = 2;
        break;
    }
    default: return p;
    }
#undef INPUTS
    if (expected != mode) return (RtPropertyPlan){0};
    for (unsigned i = 0; i < n; ++i)
        if (!rt_material_read(cb, offsets[i], 1, p.value+i)) return (RtPropertyPlan){0};
    return p;
}

// Water's own G-buffer targets are CB4[13].y and unit smoothness.
// The original raster pass blends them against a projected attachment.
static inline bool rt_water_inputs(RtCbView cb, RtDrawCapture *cap) {
    RtLayer l = {0};
    float metallic;
    if (!rt_material_read(cb, 32, 4, l.params) || !rt_material_read(cb, 36, 4, l.second) ||
        !rt_material_read(cb, 40, 1, l.pbr) || !rt_material_read(cb, 44, 3, l.pbr+1) ||
        !rt_material_read(cb, 67, 1, l.pbr+4) || !rt_material_read(cb, 53, 1, &metallic))
        return false;
    cap->surface.layer = l;
    cap->metallic = metallic;
    cap->roughness = 0.0f;
    cap->surface.known |= RT_WATER_TINT | RT_HAS_METAL | RT_HAS_SMOOTH;
    return true;
}

// These programs multiply interpolated RGBA8 vertex color by a live tint,
// then mix toward luma. On the 24-byte variants t0.r supplies alpha only.
static inline bool rt_vertex_paint(uint64_t vs, uint64_t fs, RtCbView cb3, RtCbView cb4,
                                   RtDrawCapture *cap) {
    // This effect uses both 2D textures for normal perturbation. Its
    // MRT0 is CB4[4].rgb desaturated first, then multiplied by a2.rgb.
    if (cap->vertex_stride == 32 && vs == 0xe864e50bfe0a87a9ull && fs == 0x457964060640b867ull) {
        RtLayer l = {0};
        float gray;
        if (!rt_material_read(cb4, 16, 3, l.params) || !rt_material_read(cb4, 9, 1, &gray)) return false;
        float y = .30f*l.params[0] + .59f*l.params[1] + .11f*l.params[2];
        for (unsigned i = 0; i < 3; ++i) l.params[i] += (y - l.params[i])*gray;
        cap->surface.layer = l;
        cap->surface.known |= RT_VERTEX_PAINT;
        return true;
    }
    unsigned tint = 8, gray = 4;
    RtCbView cb = cb4;
    if (cap->vertex_stride == 20) {
        if (vs == 0x463da3c66d0b578dull && fs == 0xbabb7392cbd44bceull) gray = 5;
        else if (vs == 0xf76418d1a58d9943ull && fs == 0x42ce406660490d54ull) gray = 6;
        else if (!(vs == 0x463da3c66d0b578dull && fs == 0x4cf5d7a642644bceull) &&
                 !(vs == 0xf76418d1a58d9943ull && fs == 0x9f3cc49ed3890d54ull)) return false;
    } else if (cap->vertex_stride == 24) {
        if (vs == 0xbf23600d0aa17715ull && fs == 0xb998572b9d522e7bull) cb = cb3;
        else if (vs != 0x5a3ef6836a1f5310ull || fs != 0x648480d39d522e7bull) return false;
        tint = 4;
        gray = 0;
    } else if (cap->vertex_stride == 32 && vs == 0xc653a6fffb8c1532ull &&
               fs == 0x6db81251f703ab5bull && cap->paint_vb) {
        gray = 5;
    } else return false;
    RtLayer l = {0};
    if (!rt_material_read(cb, tint, 3, l.params) || !rt_material_read(cb, gray, 1, l.params+3)) return false;
    cap->surface.layer = l;
    cap->surface.known |= RT_VERTEX_PAINT;
    return true;
}

// Other projected water programs keep their own raster surface. Only a
// reflected ray needs these optical inputs when the projection is unavailable.
static inline bool rt_reflected_water(uint64_t vs, uint64_t fs, RtCbView cb, RtDrawCapture *cap) {
    if (cap->vertex_stride == 32 &&
        ((vs == 0x199b40ba9b3b4335ull &&
          (fs == 0x1a83f80e400a89d5ull || fs == 0x731109702d563253ull || fs == 0x2b6424b48a208c9cull)) ||
         (vs == 0x464a527fd162cfe4ull && (fs == 0xfe65f0bd838cac1bull || fs == 0x7d38119516983c8cull)))) {
        if (!rt_water_inputs(cb, cap)) return false;
        cap->surface.known = (cap->surface.known & ~RT_WATER_TINT) | RT_REFLECTED_WATER;
        return true;
    }
    if (vs != 0x357f5f7749c38810ull || cap->vertex_stride != 44) return false;
    unsigned row, opacity;
    switch (fs) {
    case 0x9f09f6cfc46b85d3ull: row = 17; opacity = 29; break;
    case 0x3cbdb8a933a55e96ull: row = 16; opacity = 29; break;
    case 0x5310092efc171134ull: row = 17; opacity = 31; break;
    case 0xdea8392ac0c1af00ull: row = 17; opacity = 32; break;
    case 0x98ce9a8e4681af00ull: row = 18; opacity = 32; break;
    default: return false;
    }
    // Two sets of four CB4 rows, mixed by attribute 3.rg at byte 28.
    RtLayer l = {0};
    if (!rt_material_read(cb, row*4, 4, l.params) || !rt_material_read(cb, row*4+4, 4, l.second) ||
        !rt_material_read(cb, row*4+8, 8, l.pbr) || !rt_material_read(cb, row*4+16, 8, l.scales) ||
        !rt_material_read(cb, row*4+24, 4, l.uv_scale) || !rt_material_read(cb, row*4+28, 4, l.plane) ||
        !rt_material_read(cb, opacity*4+3, 1, &l.gray)) return false;
    cap->surface.layer = l;
    cap->roughness = 0;
    cap->surface.known |= RT_REFLECTED_WATER | RT_HAS_SMOOTH;
    return true;
}
