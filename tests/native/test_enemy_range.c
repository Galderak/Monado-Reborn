// [XCDE] T284: enemy draw distance tiers and the two managers' float layouts (runtime/enemy_range.h).
#undef NDEBUG
#include "../../runtime/enemy_range.h"
#include "../../runtime/graphics_options.h"
#include <assert.h>
#include <stdio.h>
void rt_logf(const char *fmt, ...) { (void)fmt; }
static int near_eq(float a, float b) { return fabsf(a - b) <= 1e-3f * fmaxf(1, fabsf(b)); }
int main(void) {
    // Tiers: Original keeps the map's radius; High 1.6x capped at 255 but never below the map; Ultra 255 (FC range).
    assert(enemy_range_radius(80, ENEMY_RANGE_ORIGINAL, 0) == 80);
    assert(near_eq(enemy_range_radius(80, ENEMY_RANGE_HIGH, 0), 128));
    assert(enemy_range_radius(200, ENEMY_RANGE_HIGH, 0) == 255);
    assert(enemy_range_radius(255, ENEMY_RANGE_HIGH, 0) == 255);
    assert(enemy_range_radius(80, ENEMY_RANGE_ULTRA, 0) == 255);
    assert(enemy_range_radius(255, ENEMY_RANGE_ULTRA, 0) == 255);
    // XCDE_ENEMY_RANGE factor wins, clamped to 1..4; bad radii pass through untouched.
    assert(enemy_range_radius(80, ENEMY_RANGE_ORIGINAL, 3) == 240);
    assert(enemy_range_radius(80, ENEMY_RANGE_ULTRA, 0.5f) == 80);
    assert(enemy_range_radius(80, ENEMY_RANGE_ORIGINAL, 10) == 320);
    assert(enemy_range_radius(0, ENEMY_RANGE_ULTRA, 0) == 0);

    // Manager A: Gaur Plain (ene_disp_r 80, ene_release_r 5) -> +0xc8 80, +0xcc 85.
    float out[2];
    EnemyRangeBase a = enemy_range_base_a(80, 85);
    enemy_range_apply_a(a, ENEMY_RANGE_ORIGINAL, 0, out); assert(out[0] == 80 && out[1] == 85);
    enemy_range_apply_a(a, ENEMY_RANGE_ULTRA, 0, out);    assert(out[0] == 255 && out[1] == 260);
    // Manager B: (1.5 x 80)^2 = 14400, (120 + 5)^2 = 15625. Original restores the game's exact values.
    EnemyRangeBase b = enemy_range_base_b(14400, 15625);
    assert(near_eq(b.display, 80) && near_eq(b.margin, 5));
    enemy_range_apply_b(b, ENEMY_RANGE_ORIGINAL, 0, out); assert(near_eq(out[0], 14400) && near_eq(out[1], 15625));
    enemy_range_apply_b(b, ENEMY_RANGE_ULTRA, 0, out);
    assert(near_eq(out[0], 382.5f * 382.5f) && near_eq(out[1], 387.5f * 387.5f));

    // The option round-trips through xcde.ini keys and the packed request, and sits in the F1 detail group.
    for (int v = 0; v < gfx_count(GFX_ENEMY_RANGE); v++) {
        GraphicsOptions o = {{0}};
        assert(gfx_load_key(&o, "enemy_range", gfx_choice(GFX_ENEMY_RANGE, v)) && o.value[GFX_ENEMY_RANGE] == v);
        assert(gfx_value(gfx_pack(&o), GFX_ENEMY_RANGE) == v);
    }
    assert(gfx_count(GFX_ENEMY_RANGE) == ENEMY_RANGE_TIERS);
    int listed = 0;
    for (unsigned i = 0; i < sizeof gfx_ui_detail / sizeof *gfx_ui_detail; i++) listed |= gfx_ui_detail[i] == GFX_ENEMY_RANGE;
    assert(listed);
    puts("Enemy draw distance tiers, manager layouts and option round-trip: OK");
}
