// [XCDE] T284: enemy draw distance (graphics option "enemy_range": original / high / ultra).
//
// Each map's FLD_maplist row (bdat_common.bdat) holds ene_disp_r (u8: 80-120 in the field maps, 255 in every Future
// Connected map), ene_release_r (the despawn margin, 3-10) and ene_release_h (height band). Two map-setup routines
// read them as bytes and keep floats (games/xcde/patches.py T284):
//   A  f_7000101be0: +0xc8 display radius, +0xcc display + release margin, +0xd0 height. The spawn-point check
//      f_70000fee10 compares distance^2 with (+0xcc x point scale)^2 and |dy| with +0xd0 x point scale every frame;
//      f_70000ff5a0 turns +0xc8 into a spawn priority.
//   B  f_70001362f0: +0xb8 (1.5 x display)^2, +0xbc (1.5 x display + margin)^2, +0xc0 height (checked per object
//      in f_70001348d0).
// Both setups run from the managers' map-event handlers (f_7000102750, f_7000136780), so a new radius set there
// holds until the next map load; runtime/hle/graphics.c also rewrites the floats live when the F1 option changes.
// We scale the display radius and keep the margin and height as authored. Ultra is 255, the radius the game itself
// runs on the same map geometry in Future Connected (ma5101 reuses ma0101 at 255); High is 1.6x, at most 255.
#pragma once
#include <math.h>

enum { ENEMY_RANGE_ORIGINAL, ENEMY_RANGE_HIGH, ENEMY_RANGE_ULTRA, ENEMY_RANGE_TIERS };
#define ENEMY_RANGE_HIGH_SCALE 1.6f
#define ENEMY_RANGE_ULTRA_RADIUS 255.0f
#define ENEMY_RANGE_MAX_SCALE 4.0f  // XCDE_ENEMY_RANGE=<factor> experiments, beyond what the game ships

// The display radius for a map whose authored radius is d. override_scale > 0 (XCDE_ENEMY_RANGE) wins over the tier,
// clamped to 1..ENEMY_RANGE_MAX_SCALE. Never smaller than the authored radius.
static inline float enemy_range_radius(float d, int tier, float override_scale) {
    if (!isfinite(d) || d <= 0) return d;
    if (override_scale > 0 && isfinite(override_scale)) {
        float s = override_scale < 1 ? 1 : override_scale > ENEMY_RANGE_MAX_SCALE ? ENEMY_RANGE_MAX_SCALE : override_scale;
        return d * s;
    }
    if (tier == ENEMY_RANGE_HIGH) return fmaxf(d, fminf(d * ENEMY_RANGE_HIGH_SCALE, ENEMY_RANGE_ULTRA_RADIUS));
    if (tier == ENEMY_RANGE_ULTRA) return fmaxf(d, ENEMY_RANGE_ULTRA_RADIUS);
    return d;
}

// The game's values for one manager, as its map setup stored them (unscaled).
typedef struct { float display, margin; } EnemyRangeBase;

// Manager A keeps plain radii: base from (+0xc8, +0xcc), result written back to the same two floats.
static inline EnemyRangeBase enemy_range_base_a(float c8, float cc) { EnemyRangeBase b = {c8, cc - c8}; return b; }
static inline void enemy_range_apply_a(EnemyRangeBase b, int tier, float override_scale, float out[2]) {
    float d = enemy_range_radius(b.display, tier, override_scale);
    out[0] = d;
    out[1] = d + b.margin;
}

// Manager B keeps squares of 1.5 x display and of 1.5 x display + margin.
static inline EnemyRangeBase enemy_range_base_b(float b8, float bc) {
    float r = sqrtf(fmaxf(b8, 0)), rr = sqrtf(fmaxf(bc, 0));
    EnemyRangeBase b = {r / 1.5f, rr - r};
    return b;
}
static inline void enemy_range_apply_b(EnemyRangeBase b, int tier, float override_scale, float out[2]) {
    float r = 1.5f * enemy_range_radius(b.display, tier, override_scale), rr = r + b.margin;
    out[0] = r * r;
    out[1] = rr * rr;
}
