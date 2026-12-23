// Stable IDs shared between the capture plans and GLSL material evaluation.
#pragma once

#define RT_LAYER_MODES(X) \
    X(HEIGHT, 1) \
    X(OVERLAY, 2) \
    X(MASK, 3) \
    X(PAINT, 4) \
    X(ADD, 5) \
    X(SCALED_HEIGHT, 6) \
    X(MASK_ADD, 7) \
    X(DOUBLE_HEIGHT, 8) \
    X(HEIGHT_MASK, 9) \
    X(SUM, 10) \
    X(DARKEN, 11) \
    X(LIGHTEN, 12) \
    X(TRIPLE, 13) \
    X(MASK_SUM, 14) \
    X(PAINT_ADD, 15) \
    X(PAINT_SCALE, 16) \
    X(SUBTRACT, 17) \
    X(OVERLAYS, 18) \
    X(MULTI_MASK, 19) \
    X(PROJECTED, 20) \
    X(SUM_SCALED, 21) \
    X(HEIGHT_SUM, 22) \
    X(MASK_HEIGHT, 23) \
    X(PROJECTED_PAINT, 24) \
    X(PROJECTED_SUM, 25) \
    X(TILE_OVERLAY, 26) \
    X(TILE_HEIGHT, 27) \
    X(TILE_DARKEN, 28) \
    X(DECAL_DARKEN, 29) \
    X(PROJECTED_UV, 30) \
    X(PAIR_MASK, 31) \
    X(HEIGHT_MIX, 32) \
    X(HEIGHT_THREE, 33) \
    X(MULTI_UV, 34) \
    X(SKIN_PAINT, 35) \
    X(HEIGHT_TILED, 36) \
    X(HEIGHT_MASK_SUM, 37)

#define RT_LAYER_ENUM(name, id) RT_LAYER_##name = id,
enum { RT_LAYER_MODES(RT_LAYER_ENUM) };
#undef RT_LAYER_ENUM
