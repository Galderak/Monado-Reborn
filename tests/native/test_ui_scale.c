// [XCDE] GitHub #121: HUD scale anchors (runtime/ui_scale.h). The boxes are guest pixels on the 1280x720 frame,
// measured from the field and battle HUD (XCDE_UI_SCALE_LOG); no game data.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../runtime/ui_scale.h"

static const float W = 1280, H = 720;
static UiScaleFrame f;  // (large: not on the stack)

static bool near_(float a, float b) { return fabsf(a - b) < 0.01f; }

static bool sc[32];  // (the last frame's run: each box scaled?)

// one frame of boxes through the frame grouping; the anchors (and sc) of its run
static void frame(const float (*b)[4], int n, float *ax, float *ay) {
    ui_scale_frame_begin(&f, W, H);
    for (int i = 0; i < n; i++) sc[i] = ui_scale_frame_anchor(&f, b[i], W, H, &ax[i], &ay[i]);
}
// the same at another frame rate (dt_ms per frame)
static void frame_dt(const float (*b)[4], int n, float *ax, float *ay, float dt_ms) {
    ui_scale_frame_begin_dt(&f, W, H, dt_ms);
    for (int i = 0; i < n; i++) sc[i] = ui_scale_frame_anchor(&f, b[i], W, H, &ax[i], &ay[i]);
}
static bool all_(int i0, int n, bool v) { for (int i = i0; i < n; i++) if (sc[i] != v) return false; return true; }
// a menu's draws: their own frame state (ui_scale.h UiScaleFrame.menu)
static UiScaleFrame fm;
static void frame_menu(const float (*b)[4], int n, float *ax, float *ay) {
    fm.menu = true;
    ui_scale_frame_begin(&fm, W, H);
    for (int i = 0; i < n; i++) sc[i] = ui_scale_frame_anchor(&fm, b[i], W, H, &ax[i], &ay[i]);
}

int main(void) {
    assert(near_(hud_damage_scale(1.f, 60), .6f));
    assert(near_(hud_damage_scale(.8f, 75), .6f));
    assert(near_(hud_damage_scale(.8f, 100), .8f));
    assert(near_(hud_damage_scale(1.f, 20), .5f));
    float ax, ay, box[4];

    // settings: missing / 0 = the game's size, clamped to 50..100
    assert(ui_scale_percent(0) == 100 && ui_scale_percent(30) == UI_SCALE_MIN && ui_scale_percent(75) == 75 &&
           ui_scale_percent(150) == 100);

    // Approximate guest bounds from the 1720x720 screenshots, with the
    // 220 px centered-box gutter removed from the detached layers.
    const float notice_plate[] = {952, 395, 1296, 483};
    const float notice_icon[] = {966, 427, 990, 451};
    const float reputation_stars[] = {1052, 422, 1140, 454};
    const float unrelated_marker[] = {925, 384, 941, 400};
    assert(ui_scale_notice_badge(notice_icon, notice_plate));
    assert(ui_scale_notice_badge(reputation_stars, notice_plate));
    assert(!ui_scale_notice_badge(unrelated_marker, notice_plate));
    assert(!ui_scale_notice_badge(notice_plate, notice_plate));

    UiNoticeStack notices = {0};
    const float upper_plate[] = {952, 310, 1296, 398};
    const float upper_badge[] = {970, 343, 1002, 375};
    const float upper_prompt[] = {1230, 400, 1260, 423};
    ui_scale_record_notice(&notices, upper_plate, 100);
    ui_scale_record_notice(&notices, notice_plate, 106);
    ui_scale_record_notice(&notices, upper_plate, 108);
    assert(notices.count == 2);
    assert(ui_scale_notice_contains(&notices, upper_badge));
    assert(ui_scale_notice_contains(&notices, notice_icon));
    assert(ui_scale_notice_prompt(&notices, upper_prompt));
    assert(ui_scale_recent_notice_badge(&notices, upper_badge, 120));
    assert(ui_scale_recent_notice_badge(&notices, notice_icon, 120));
    assert(ui_scale_recent_notice_badge(&notices, reputation_stars, 120));
    assert(!ui_scale_recent_notice_badge(&notices, upper_badge, 141));
    assert(!ui_scale_recent_notice_badge(&notices, unrelated_marker, 120));
    notices.count = 0;
    assert(!ui_scale_notice_contains(&notices, upper_badge));

    const float compact_auto_run[] = {1059, 4, 1130.4f, 75.4f};
    const float expanded_auto_run[] = {1207, 4, 1278.4f, 75.4f};
    assert(ui_scale_minimap_side_icon(compact_auto_run, 1095, W, H));
    assert(!ui_scale_minimap_side_icon(expanded_auto_run, 1095, W, H));

    const float auto_run_sheen[] = {960, 274, 1280, 314};
    const float auto_run_sweep[] = {1080, 274, 1400, 314};
    const float map_panel[] = {316, 46, 944, 674};
    const float story_button[] = {1221, 666, 1269, 714};
    const float localized_story[] = {1100, 681, 1228, 705};
    assert(ui_scale_command_sheen(auto_run_sheen, W, H));
    assert(ui_scale_command_sheen(auto_run_sweep, W, H));
    assert(!ui_scale_command_sheen(map_panel, W, H));
    assert(ui_scale_story_shortcut_slot(story_button, W, H));
    assert(ui_scale_story_shortcut_slot(localized_story, W, H));
    assert(!ui_scale_story_shortcut_slot(auto_run_sheen, W, H));

    // Clock layers precede the moon and area name in the expanded map capture.
    const float clock[] = {1194.8f, 167.2f, 1251, 198.8f};
    const float moon[] = {1144, 155, 1200, 211};
    const float area_name[] = {1027.2f, 195.5f, 1251.3f, 230.5f};
    assert(ui_scale_minimap_caption(clock, W, H));
    assert(ui_scale_minimap_caption(moon, W, H));
    assert(ui_scale_minimap_caption(area_name, W, H));
    assert(!ui_scale_minimap_caption(map_panel, W, H));
    assert(!ui_scale_minimap_caption(auto_run_sheen, W, H));

    // #405: first transform rows from the 1680x720 title replay, frames 596 and 850.
    assert(!ui_title_text_at_right((float[]){0.4125f, 0, 0, -0.20625f})); // centered menu rows
    assert(ui_title_text_at_right((float[]){0.68749f, 0, 0, 0.278052f})); // Press Any Button
    assert(ui_title_text_at_right((float[]){0.1f, 0, 0, 0.771875f}));      // version
    assert(ui_title_text_at_right((float[]){0.7f, 0, 0, 0.275f}));         // copyright
    assert(!ui_title_text_at_right(NULL));

    // At native size, the 16:9 box moves without changing widget size or its authored edge margin.
    const float widths[] = {1680, 1720, 2560, 3840}; // ultrawide output widths at 720 px tall
    for (unsigned i = 0; i < sizeof widths / sizeof widths[0]; i++) {
        const float gutter = (widths[i] - W) * 0.5f;
        assert(near_(gutter + 24 + hud_edge_offset(true, HUD_SCALE_PARTY, gutter, 0, W), 24));
        assert(near_(gutter + W - 24 + hud_edge_offset(true, HUD_SCALE_MAP, gutter, W, W), widths[i] - 24));
        assert(hud_edge_offset(true, HUD_SCALE_COMMANDS, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_MEMO, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_ACHIEVEMENT, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_AFFINITY, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_LANDMARK, gutter, W / 2, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_WARNING, gutter, 0, W) == -gutter);
        assert(hud_edge_offset(true, HUD_SCALE_WARNING, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_VISION, gutter, W, W) == gutter);
        assert(hud_edge_offset(true, HUD_SCALE_VISION, gutter, W / 2, W) == 0);
        assert(hud_edge_offset(false, HUD_SCALE_MEMO, gutter, W, W) == 0);
        assert(hud_edge_offset(true, HUD_SCALE_ARTS, gutter, W / 2, W) == 0);
        assert(hud_edge_offset(true, HUD_SCALE_ENEMY_EFFECTS, gutter, W / 2, W) == 0);
        assert(hud_edge_offset(true, HUD_SCALE_WORLD_MARKER, gutter, W, W) == 0);
        assert(hud_edge_offset(true, hud_edge_group(HUD_SCALE_SPELL_TARGET, true), gutter, 0, W) == -gutter);
        assert(hud_edge_offset(true, hud_edge_group(HUD_SCALE_SPELL_TARGET, false), gutter, 0, W) == 0);
        assert(hud_edge_offset(true, HUD_SCALE_OTHER, gutter, W, W) == 0);
        // The shifted snapshot lookup must stay in the actual scene even at 50% on 48:9.
        const float right = gutter + W - 24;
        assert(near_(hud_edge_sample_origin(gutter, 1, gutter, widths[i]) * widths[i] + W - 24, right + gutter));
        const float zoom = .5f, pivot = gutter + W;
        const float sample = hud_edge_sample_origin(gutter, zoom, (1 - zoom) * pivot + gutter, widths[i]) *
                             widths[i] + zoom * (W - 24);
        assert(near_(sample, widths[i] - zoom * 24));
    }
    assert(hud_edge_offset(true, HUD_SCALE_MAP, 0, W, W) == 0);

    // #486: Vertical edge placement on aspect ratios taller than 16:9 (16:10, 3:2, 4:3, 5:4).
    const float heights[] = {800, 853.333f, 960, 1024}; // output heights at 1280 px wide
    for (unsigned i = 0; i < sizeof heights / sizeof heights[0]; i++) {
        const float gutter = (heights[i] - H) * 0.5f;
        assert(near_(gutter + 24 + hud_edge_offset_y(true, HUD_SCALE_PARTY, gutter, 0, H), 24));
        assert(near_(gutter + 24 + hud_edge_offset_y(true, HUD_SCALE_MAP, gutter, 0, H), 24));
        assert(hud_edge_offset_y(true, HUD_SCALE_COMMANDS, gutter, 0, H) == -gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_ENEMY, gutter, 0, H) == -gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_VISION, gutter, 0, H) == -gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_ENEMY_EFFECTS, gutter, 0, H) == -gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_ENEMY_EFFECTS, gutter, H * 0.5f, H) == 0);
        assert(near_(gutter + H - 24 + hud_edge_offset_y(true, HUD_SCALE_ARTS, gutter, H, H), heights[i] - 24));
        assert(hud_edge_offset_y(true, HUD_SCALE_CHANCE, gutter, H, H) == gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_WARNING, gutter, H, H) == gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_MEMO, gutter, H, H) == gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_AFFINITY, gutter, H, H) == gutter);
        assert(hud_edge_offset_y(true, HUD_SCALE_AUTOSAVE, gutter, H, H) == gutter);
        assert(hud_edge_offset_y(false, HUD_SCALE_ARTS, gutter, H, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_ACHIEVEMENT, gutter, H * 0.5f, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_LANDMARK, gutter, H * 0.5f, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_TIMING, gutter, H * 0.5f, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_ITEMS, gutter, 0.435f * H, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_TIME_NOTICE, gutter, 312.0f, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_WORLD_MARKER, gutter, 0, H) == 0);
        assert(hud_edge_offset_y(true, hud_edge_group(HUD_SCALE_SPELL_TARGET, true), gutter, 0, H) == -gutter);
        assert(hud_edge_offset_y(true, hud_edge_group(HUD_SCALE_SPELL_TARGET, false), gutter, 0, H) == 0);
        assert(hud_edge_offset_y(true, HUD_SCALE_OTHER, gutter, H, H) == 0);
        // Shifted snapshot lookup along Y at native and 50% HUD scale.
        const float bottom = gutter + H - 24;
        assert(near_(hud_edge_sample_origin(gutter, 1, gutter, heights[i]) * heights[i] + H - 24, bottom + gutter));
        const float zoom = .5f, pivot = gutter + H;
        const float sample = hud_edge_sample_origin(gutter, zoom, (1 - zoom) * pivot + gutter, heights[i]) *
                             heights[i] + zoom * (H - 24);
        assert(near_(sample, heights[i] - zoom * 24));
    }
    assert(hud_edge_offset_y(true, HUD_SCALE_MAP, 0, 0, H) == 0);

    // per-axis anchors: an edge it hugs, else its own centre; across the width, over the middle = the centre
    assert(ui_scale_anchor_x(1095, 1285, W) == W);                 // minimap: right edge
    assert(ui_scale_anchor_y(-5, 185, H) == 0);                    // ... top edge
    assert(ui_scale_anchor_x(540, 740, W) == 640);                 // reticle alone: in place
    assert(ui_scale_anchor_y(300, 400, H) == 350);
    assert(ui_scale_anchor_x(0, 1084, W) == W / 2);                // the palette grouped with the left gauge: centred
    assert(ui_scale_anchor_y(27, 412, H) == 0);                    // the party list reaches past the middle: still the top
    assert(ui_scale_anchor_x(-1, 1281, W) == W / 2);               // a bar across the screen

    // a full-frame draw (fade, tint) is never scaled; sub-frame 2D quads (e.g. Arts level bar fills, #243) are not full-frame
    float full[4] = {0, 0, 1280, 720};
    assert(ui_scale_is_full_frame(full, W, H));
    assert(!ui_scale_anchor(full, W, H, &ax, &ay));
    float art_bar[4] = {150, 290, 290, 304}, thin_h[4] = {0, 350, 1280, 370}, thin_v[4] = {620, 0, 660, 720};
    assert(!ui_scale_is_full_frame(art_bar, W, H));
    assert(!ui_scale_is_full_frame(thin_h, W, H));
    assert(!ui_scale_is_full_frame(thin_v, W, H));

    // the clip-space transform at the start of vertex cbuf 3 (y up) -> guest pixels (y down)
    const float m[8] = {2, 0, 0, 0.859375f, -0.0f, -3.55556f, 0, 0.75f}, vp[4] = {0, 0, 1280, 720};
    assert(ui_scale_box(m, -0.06875f, -0.06875f, 0.06875f, 0.06875f, vp, box));
    assert(fabsf(box[0] - 1101.5f) < 1 && fabsf(box[2] - 1277.5f) < 1 && box[1] < 2 && fabsf(box[3] - 177.5f) < 1);
    assert(!ui_scale_is_full_frame(box, W, H));
    const float m_full[8] = {2, 0, 0, 0, 0, 2, 0, 0};
    assert(ui_scale_box(m_full, -0.5f, -0.5f, 0.5f, 0.5f, vp, box));
    assert(ui_scale_is_full_frame(box, W, H));
    const float m3[8] = {1, 0, 0.5f, 0, 0, 1, 0, 0};  // (a z term: some other layout, not a 2D element)
    assert(!ui_scale_box(m3, 0, 0, 1, 1, vp, box));

    // order-free groups: the field HUD's minimap, area name and hints (drawn bottom-up) share the top-right corner
    const float field[][4] = {
        {1095, -5, 1285, 185}, {1027, 196, 1251, 231},                       // minimap, area name
        {1138, 281, 1225, 309}, {1219, 276, 1255, 312},                      // "Auto-run" + icon
        {1095, 257, 1225, 285}, {1219, 252, 1255, 288},                      // "Move Camera" + icon
        {1157, 233, 1225, 261}, {1243, 228, 1279, 264},                      // "Target" + icon
        {1163, 675, 1228, 710}, {1221, 666, 1269, 714},                      // "Story" + icon
    };
    const int nf = (int)(sizeof field / sizeof field[0]);
    float fx[16], fy[16];
    frame(field, nf, fx, fy);  // (first frame: in-order chaining)
    frame(field, nf, fx, fy);  // (second: they are seen again)
    frame(field, nf, fx, fy);  // (third: still - the groups of the still elements)
    assert(all_(0, nf, true));
    for (int i = 0; i < 8; i++) assert(fx[i] == W && fy[i] == 0);
    assert(fx[8] == W && fy[8] == H && fx[9] == W && fy[9] == H);

    // the battle party list: rows 29 and 37 px apart stay one group - one anchor, on the left edge
    const float party[][4] = {{4, 139, 158, 175}, {13, 147, 33, 167}, {16, 204, 26, 216}, {121, 217, 149, 245},
                              {0, 250, 162, 296}, {4, 255, 158, 291}, {118, 333, 146, 361}, {14, 335, 24, 348},
                              {-2, 366, 159, 412}, {1, 371, 156, 407}};
    float px[10], py[10];
    for (int k = 0; k < 3; k++) frame(party, 10, px, py);
    assert(all_(0, 10, true));
    for (int i = 0; i < 10; i++) assert(px[i] == 0 && py[i] == py[0]);

    // Reward text and its enlarged glow stay with the party rows, including on their first frame.
    const float reward[][4] = {
        {150, 106, 205, 122}, {143, 101, 213, 127},
        {150, 222, 205, 238}, {143, 217, 213, 243},
        {150, 338, 205, 354}, {143, 333, 213, 359},
    };
    for (int k = 0; k < UI_SCALE_SETTLE + 2; k++) {
        frame(reward, k % 2 ? 4 : 6, px, py);
        int n = k % 2 ? 4 : 6;
        for (int i = 0; i < n; i++) assert(sc[i] && px[i] == 0 && py[i] == 0);
    }
    // Party HUD pieces recorded in f->cur[] let adjacent elements past 0.18*W chain to (0, 0).
    const float party_ext[][4] = {
        {24, 140, 216, 172}, {222, 144, 270, 168},
    };
    frame(party_ext, 2, px, py);
    assert(sc[0] && px[0] == 0 && py[0] == 0);
    assert(sc[1] && px[1] == 0 && py[1] == 0);

    const float glyph_m[8] = {1.4f, 0, -0.2f, 0, 0, -1.6f, 1.3f, 0};
    float gx_bounds[2], gy_bounds[2];
    ui_scale_glyph_quad(glyph_m, gx_bounds, gy_bounds);
    assert(near_(gx_bounds[0], -0.2f) && near_(gx_bounds[1], 1.2f));
    assert(near_(gy_bounds[0], -0.3f) && near_(gy_bounds[1], 1.3f));

    // the arts palette with the strip behind the help line and the left gauge: centred, at the bottom
    const float bottom[][4] = {{-1, 640, 639, 720}, {0, 610, 196, 720}, {584, 546, 696, 658}, {523, 680, 946, 710}};
    float bx[4], by[4];
    for (int k = 0; k < 3; k++) frame(bottom, 4, bx, by);
    assert(all_(0, 4, true));
    for (int i = 0; i < 4; i++) assert(bx[i] == W / 2 && by[i] == H);

    // the battle's top banner: its strips slide in every frame; the banner's anchor must not follow them
    float banner[][4] = {{498, 1, 782, 91}, {504, 13, 776, 79}, {616, 10, 664, 18}, {420, 44, 788, 64}, {598, 64, 966, 84}};
    float tx[5], ty[5], t0x = 0;
    for (int k = 0; k < 20; k++) {
        banner[3][0] += 7; banner[3][2] += 7; banner[4][0] -= 11; banner[4][2] -= 11;  // (the strips)
        frame(banner, 5, tx, ty);
        if (k == 3) t0x = tx[0];
        if (k > 3) for (int i = 0; i < 3; i++) assert(sc[i] && tx[i] == t0x && ty[i] == 0);
    }
    assert(t0x == W / 2);  // (the banner crosses the middle of the frame)

    // the target reticle: four pieces moving with the camera (and stopping) keep the game's size - they stay on the
    // enemy - and never join the HUD at the top (which is scaled)
    float ret[][4] = {{1, 1, 782, 91}, {544, 218, 624, 266}, {544, 120, 624, 168}, {509, 151, 557, 231}, {610, 151, 658, 231}};
    float rx[5], ry[5];
    for (int k = 0; k < 30; k++) {
        float d = k < 10 ? 3 : 0;  // (the camera stops after 10 frames)
        for (int i = 1; i < 5; i++) { ret[i][0] += d; ret[i][2] += d; }
        frame(ret, 5, rx, ry);
        if (k > 2) assert(sc[0] && all_(1, 5, false));
    }
    // ...and with the camera at rest from the start, the reticle 22 px under the enemy's bar
    const float rest[][4] = {{498, 1, 782, 91}, {561, 113, 606, 158}, {544, 195, 624, 243}, {509, 151, 557, 231}, {610, 151, 658, 231}};
    for (int k = 0; k < 20; k++) frame(rest, 5, rx, ry);
    assert(sc[0] && all_(1, 5, false));

    // a speech bubble and its text, a dialogue box, a popup window, the area banner: away from the edges, as drawn
    float bub[][4] = {{600, 200, 700, 240}, {615, 210, 685, 230}};
    float ux[2], uy[2];
    for (int k = 0; k < 10; k++) {
        for (int i = 0; i < 2; i++) { bub[i][0] -= 2; bub[i][2] -= 2; bub[i][1] += 1; bub[i][3] += 1; }
        frame(bub, 2, ux, uy);
        if (k > 1) assert(all_(0, 2, false));
    }
    const float popup[][4] = {{360, 175, 732, 380}, {450, 185, 645, 207}, {480, 240, 800, 310}, {515, 395, 765, 416}};
    float ox_[4], oy_[4];
    for (int k = 0; k < 4; k++) { frame(popup, 4, ox_, oy_); assert(all_(0, 4, false)); }
    // a window that crosses the middle and covers half the height (the party menu) is not scaled even at the top edge
    const float window[][4] = {{427, 27, 707, 418}, {527, 160, 753, 236}, {545, 559, 735, 580}};
    for (int k = 0; k < 4; k++) { frame(window, 3, ox_, oy_); assert(all_(0, 3, false)); }

    // a palette slot shaking for a frame as its art fires stays with the palette
    float pal[][4] = {{-1, 640, 639, 720}, {0, 610, 196, 720}, {584, 546, 696, 658}, {523, 680, 946, 710}, {820, 578, 876, 634},
                      {404, 578, 460, 634}, {468, 578, 524, 634}, {532, 578, 588, 634}, {692, 578, 748, 634}, {756, 578, 812, 634}};
    float qx[10], qy[10];
    for (int k = 0; k < 20; k++) {
        float d = k == 8 ? -2.5f : k == 9 ? 2.5f : 0;
        pal[4][0] += d; pal[4][2] += d;
        frame(pal, 10, qx, qy);
        if (k > 3) for (int i = 2; i < 10; i++) assert(sc[i] && qx[i] == W / 2 && qy[i] == H);
    }

    // Active-battle slots and labels keep their anchor without a connecting strip.
    const float detached_arts[][4] = {
        {583, 521, 697, 650}, {361, 578, 417, 634}, {850, 578, 906, 634},
        {327, 677, 949, 710}, {545, 400, 710, 455},
    };
    frame(bottom, 0, qx, qy);
    for (int k = 0; k < UI_SCALE_SETTLE + 2; k++) {
        frame(detached_arts, 5, qx, qy);
        for (int i = 0; i < 4; i++) assert(sc[i] && qx[i] == W / 2 && qy[i] == H);
        assert(!sc[4]);
    }

    // a hint icon sliding in by the right edge stays with its text (the edge band is the HUD's)
    float hint[][4] = {{1095, 257, 1225, 285}, {1180, 252, 1216, 288}};
    float hx[2], hy[2];
    for (int k = 0; k < 6; k++) { hint[1][0] += 7; hint[1][2] += 7; frame(hint, 2, hx, hy); }
    assert(all_(0, 2, true) && hx[1] == W && hx[0] == W && hy[1] == 0 && hy[0] == 0);
    // ...and the hints keep the top corner when the minimap's group lets them go
    const float hints[][4] = {{1095, 257, 1225, 285}, {1157, 233, 1225, 261}};
    for (int k = 0; k < 3; k++) frame(hints, 2, hx, hy);
    assert(hx[0] == W && hy[0] == 0 && hx[1] == W && hy[1] == 0);

    // hint text missing for a frame, with a marker (not scaled) over it, comes back with the HUD's corner
    const float h2[][4] = {{1157, 233, 1225, 261}, {1095, 257, 1225, 285}, {1031, 198, 1102, 270}};
    float gx[3], gy[3];
    float mv[][4] = {{1157, 233, 1225, 261}, {1031, 198, 1102, 270}};
    for (int k = 0; k < 10; k++) { frame(h2, 3, gx, gy); }
    for (int k = 0; k < 4; k++) { mv[1][0] += 3; mv[1][2] += 3; frame(mv, 2, gx, gy); }  // (the marker moves; the text is out)
    frame(h2, 2, gx, gy);
    assert(sc[0] && sc[1] && gx[1] == W && gy[1] == 0);

    // an element established as drawn, away from the edges, keeps that when a piece reaching the edge band joins it:
    // the group stays as drawn (it used to follow the new group after UI_SCALE_SETTLE - the title's menu jumped down)
    const float lonely[][4] = {{600, 400, 680, 440}}, joined[][4] = {{600, 400, 680, 440}, {640, 440, 1270, 470}};
    float lx[2], ly[2];
    for (int k = 0; k < UI_SCALE_SETTLE + 4; k++) frame(lonely, 1, lx, ly);  // (established: away from the edges)
    assert(!sc[0]);
    for (int k = 0; k < 3 * UI_SCALE_SETTLE; k++) { frame(joined, 2, lx, ly); assert(!sc[0] && (k == 0 || !sc[1])); }

    // an element that just appeared (no box last frame): chained in draw order; away from the edges it is as drawn
    frame(bottom, 0, bx, by);
    float lone[4] = {600, 300, 680, 340}, edge[4] = {1200, 300, 1270, 340};
    assert(!ui_scale_frame_anchor(&f, lone, W, H, &ax, &ay));
    assert(ui_scale_frame_anchor(&f, edge, W, H, &ax, &ay) && ax == W);

    // a box of no size (a speech bubble panel whose shape is not in its vertex positions) is left as drawn
    float point[4] = {461, 183, 461, 183};
    for (int k = 0; k < 3; k++) { frame(hints, 2, hx, hy); assert(!ui_scale_frame_anchor(&f, point, W, H, &ax, &ay)); }

    // GitHub #153: a bubble near the frame's right edge (a wide window, XCDE_UI_SCALE_TRACE): its pieces after the
    // panel - an icon past the edge, the tail, the line text reaching the edge band, the name bar and name - keep the
    // game's size; the minimap drawn next ends the bubble and is scaled as before, and so are the hints under it
    const float sb[][4] = {
        {813.6f, 169.7f, 813.6f, 169.7f},  // panel
        {1285.2f, 136.5f, 1355.3f, 204.5f}, {1075.6f, 275.8f, 1106.5f, 318.3f}, {893.1f, 203.7f, 1310, 268.7f},
        {853.6f, 161.1f, 853.6f, 161.1f},  // name bar
        {874.7f, 163.9f, 935.8f, 196},
        {1102, 2, 1278, 178}, {1027.2f, 195.5f, 1251.3f, 230.5f},  // minimap, hints
    };
    float sbx[8], sby[8];
    for (int k = 0; k < UI_SCALE_SETTLE + 2; k++) frame(sb, 8, sbx, sby);
    assert(all_(0, 6, false) && sc[6] && sc[7] && sbx[6] == W && sby[6] == 0 && sbx[7] == W && sby[7] == 0);
    // (without a panel first the same text is the edge's HUD - after a frame more: drawn before the minimap, it was in
    // the world layer, ui_scale_frame_anchor)
    frame(sb + 3, 1, sbx, sby); frame(sb + 3, 1, sbx, sby); frame(sb + 3, 1, sbx, sby);
    assert(sc[0]);

    // GitHub #241: non-cutscene dialogue text appearing in gameplay must scale on its very first frame (no 100% flash)
    // 1) dialogue panel + unrelated HUD draw + dialogue text appearing on the same frame
    frame(bottom, 0, bx, by);
    const float dlg_same[][4] = {
        {140, 560, 1140, 690},  // bottom dialogue panel (touches bottom edge band)
        {1102, 2, 1278, 178},   // unrelated minimap draw in between (resets chain)
        {240, 595, 258, 622},   // first glyph of dialogue text inside the panel (not itself in edge band)
    };
    float dx_[3], dy_[3];
    frame(dlg_same, 3, dx_, dy_);
    assert(sc[0] && sc[1] && sc[2] && dx_[2] == W / 2 && dy_[2] == H);

    // 2) typewriter dialogue text growing across frames (doubling width, then wrapping to line 2) stays scaled
    const float dlg_grow1[][4] = {{140, 650, 1140, 695}, {240, 620, 260, 644}};   // adjacent (6px above) to bottom bar
    const float dlg_grow2[][4] = {{140, 650, 1140, 695}, {240, 620, 320, 644}};   // 4x wider (d < 0.5)
    const float dlg_grow3[][4] = {{140, 650, 1140, 695}, {240, 620, 760, 672}};   // wraps to 2 lines (height > 2x)
    float dgx[2], dgy[2];
    frame(bottom, 0, bx, by);
    frame(dlg_grow1, 1, dgx, dgy);  // bar established on previous frame
    frame(dlg_grow1, 2, dgx, dgy);  // text appears adjacent to bar: scaled on frame 1
    assert(sc[0] && sc[1] && dgx[1] == W / 2 && dgy[1] == H);
    frame(dlg_grow2, 2, dgx, dgy);  // width quadruples: continues match, stays scaled
    assert(sc[0] && sc[1] && dgx[1] == W / 2 && dgy[1] == H);
    frame(dlg_grow3, 2, dgx, dgy);  // line wrap: continues match, stays scaled
    assert(sc[0] && sc[1] && dgx[1] == W / 2 && dgy[1] == H);

    // 3) chain joining into edge band upgrades g->scaled on frame 1
    UiScaleGroup cg = {0};
    float c1[4] = {240, 615, 760, 642}, c2[4] = {140, 645, 1140, 690};
    assert(!ui_scale_group_anchor(&cg, c1, W, H, &ax, &ay));
    assert(ui_scale_group_anchor(&cg, c2, W, H, &ax, &ay) && ax == W / 2 && ay == H);

    // 4) traced non-cutscene gameplay dialogue (XCDE_UI_SCALE_TRACE frames 6710, 6725, 8858, 15226):
    //    speaker bar + speaker name appear first (above y=648), then "A" button + Line 1 (still above y=648),
    //    then Line 2 wraps past y=648; all pieces scale immediately around (W/2, H) from frame 1 with no 100% delay.
    frame(bottom, 0, bx, by);
    const float dlg_open[][4] = {
        {207.0f, 535.0f, 633.0f, 574.0f},   // speaker name bar
        {235.3f, 491.6f, 419.3f, 543.5f},   // speaker name text
    };
    const float dlg_line1[][4] = {
        {1013.6f, 658.6f, 1068.0f, 713.0f}, // "A" button prompt
        {264.8f, 563.6f, 319.8f, 612.4f},   // Line 1 typing (above y=648)
        {207.0f, 535.0f, 633.0f, 574.0f},   // speaker name bar
        {235.3f, 491.6f, 419.3f, 543.5f},   // speaker name text
    };
    const float dlg_wide[][4] = {
        {62.0f, 535.0f, 488.0f, 574.0f},    // wide dialogue shifts speaker bar into left edge band
        {90.3f, 491.6f, 502.3f, 543.5f},
    };
    float dlx[4], dly[4];
    frame(dlg_open, 2, dlx, dly);
    assert(all_(0, 2, true) && dlx[0] == W / 2 && dly[0] == H && dlx[1] == W / 2 && dly[1] == H);
    for (int k = 0; k < UI_SCALE_SETTLE + 5; k++) {
        frame(dlg_line1, 4, dlx, dly);
        assert(all_(0, 4, true));
        for (int i = 0; i < 4; i++) assert(dlx[i] == W / 2 && dly[i] == H);
    }
    frame(dlg_wide, 2, dlx, dly);
    assert(all_(0, 2, true) && dlx[0] == W / 2 && dly[0] == H && dlx[1] == W / 2 && dly[1] == H);
    // after dialogue ends, normal HUD/popups resume cleanly
    frame(popup, 4, ox_, oy_);
    frame(popup, 4, ox_, oy_);
    assert(all_(0, 4, false));

    // F9 frame 5703: the bubble panel, tail, name and line remain aligned.
    const float field_bubble[][4] = {
        {649.9f, 184.1f, 1198.0f, 268.9f}, {900, 253.8f, 928.6f, 292.3f},
        {728.9f, 216.7f, 1117.4f, 248.4f}, {693.1f, 178.1f, 917.6f, 215.0f},
        {712.1f, 180.6f, 894.5f, 209.7f}, {1102, 2, 1278, 178},
    };
    ui_scale_frame_begin(&f, W, H);
    for (int i = 0; i < 5; i++) assert(ui_scale_world_panel(&f, field_bubble[i], H, i == 0));
    assert(!ui_scale_world_panel(&f, field_bubble[5], H, false));
    assert(ui_scale_frame_anchor(&f, field_bubble[5], W, H, &ax, &ay) && ax == W);

    // F9 frame 2454: the Talk prompt keeps its label, button and selector dots.
    const float action[][4] = {
        {730.1f, 405.6f, 956.1f, 450.4f}, {770.1f, 414.1f, 812.9f, 441.9f},
        {736.3f, 411.7f, 768.8f, 444.3f}, {680, 412, 712, 444}, {708, 440, 740, 472},
    };
    for (int i = 0; i < 5; i++) assert(ui_scale_world_panel(&f, action[i], H, i == 0));
    ui_scale_frame_begin(&f, W, H);
    assert(!ui_scale_world_panel(&f, action[1], H, false));

    // The cutscene pause footer and its right-aligned prompts stay at 100%.
    const float footer[][4] = {
        {0, 680, 1280, 720}, {0, 679, 1280, 681},
        {969, 689, 1106, 711}, {1145, 689, 1253, 711},
    };
    frame(bottom, 0, bx, by);
    frame(footer, 4, bx, by);
    assert(all_(0, 4, false));
    frame(footer + 2, 2, bx, by);
    assert(all_(0, 2, false));
    frame(field + 8, 2, bx, by);
    assert(all_(0, 2, true));

    // F9 frame 8272: the pages, arrow and controls share the corner anchor.
    const float memo[][4] = {
        {666, 506, 1278, 688}, {650, 514, 1262, 696},
        {619, 573, 683, 637}, {1229, 573, 1293, 637},
        {1219.4f, 683.5f, 1254.7f, 718.7f},
    };
    for (int i = 0; i < (int)(sizeof memo / sizeof memo[0]); i++) assert(ui_scale_story_memo_piece(memo[i], W, H));
    assert(!ui_scale_story_memo_piece(field[0], W, H));
    float msx = 3, msy = 3, mox = 0, moy = 0;
    ui_scale_fold(0.6f, W * msx, H * msy, &msx, &msy, &mox, &moy);
    assert(near_(W * msx + mox, 3840) && near_(H * msy + moy, 2160));

    // F9 frame 4799: Chance's plate and both flares use the same anchor.
    assert(ui_scale_chance_texture(400, 56) && ui_scale_chance_texture(376, 72));
    assert(ui_scale_chance_texture(160, 184) && ui_scale_chance_texture(168, 184));
    assert(ui_scale_chance_texture(376, 24) && ui_scale_chance_texture(120, 16));
    assert(!ui_scale_chance_texture(32, 32));
    // Frame 3155: the glyph draw stays with the plate even without a flare.
    const float chance_plate[4] = {442, 462, 838, 512};
    const float chance_text[4] = {576.9f, 464.6f, 707.2f, 509.5f};
    const float arts_help[4] = {510, 677, 740, 709};
    assert(ui_scale_in_plate(chance_text, chance_plate));
    assert(!ui_scale_in_plate(arts_help, chance_plate));
    // Frame 6039: the atlas strip inside the enemy banner scales with the banner.
    const float enemy_plate[4] = {368, 16, 912, 98};
    const float upa_strip[4] = {816, 42, 880, 64};
    const float field_strip[4] = {133.7f, 262.3f, 183, 279.2f};
    assert(ui_scale_in_plate(upa_strip, enemy_plate));
    assert(!ui_scale_in_plate(field_strip, enemy_plate));
    const float gauge_icon[4] = {17, 17, 49, 49};
    const float action_dot[4] = {708, 384, 740, 416};
    assert(ui_scale_party_gauge_icon(gauge_icon, W, H));
    assert(!ui_scale_party_gauge_icon(action_dot, W, H));

    // F9 frame 7985: distant enemy indicators keep their game-authored size.
    assert(ui_scale_enemy_icon_size(36.1f, 36.1f, 44.8f));
    assert(ui_scale_enemy_icon_size(12.9f, 12.9f, 16));
    assert(ui_scale_enemy_icon_size(13.7f, 13.7f, 16));
    assert(!ui_scale_enemy_icon_size(20, 20, 16)); // Screen-space enemy banner icon.
    assert(!ui_scale_enemy_icon_size(56, 56, 44.8f)); // Shared Arts sprite size.

    // F9 frame 5461: the two layers that immediately follow the marker
    // belong to the reticle even when the marker is far above its centre.
    unsigned expected = 40;
    assert(ui_scale_target_center(&expected, 40, 40, 40, 40));
    assert(ui_scale_target_center(&expected, 56, 56, 56, 56));
    assert(!ui_scale_target_center(&expected, 56, 56, 56, 56));
    expected = 40;
    assert(!ui_scale_target_center(&expected, 32, 32, 32, 32));
    assert(!ui_scale_target_center(&expected, 40, 40, 40, 40));

    const float stripes_left[4] = {0, 680, 232, 40};
    const float stripes_right[4] = {1048, 680, 232, 40};
    const float minimap_vp[4] = {1118, 18, 144, 144};
    assert(ui_scale_warning_viewport_anchor(stripes_left, W, H, &ax, &ay) && ax == 0 && ay == H);
    assert(ui_scale_warning_viewport_anchor(stripes_right, W, H, &ax, &ay) && ax == W && ay == H);
    assert(!ui_scale_warning_viewport_anchor(minimap_vp, W, H, &ax, &ay));
    // In a 4K frame at 60%, the outer viewport edges stay at 0 and 3840.
    float wsx = 3, wsy = 3, wox = 0, woy = 0;
    assert(ui_scale_warning_viewport_anchor(stripes_right, W, H, &ax, &ay));
    ui_scale_fold(0.6f, ax * wsx, ay * wsy, &wsx, &wsy, &wox, &woy);
    assert(near_((stripes_right[0] + stripes_right[2]) * wsx + wox, 3840));

    const float warning_left[4] = {0, 680, 232, 720};
    const float warning_right[4] = {1048, 680, 1280, 720};
    const float warning_glow[4] = {0, 658, 232, 722};
    const float indicator[4] = {600, 492, 680, 572};
    assert(ui_scale_warning_anchor(warning_left, W, H, &ax, &ay) && ax == 0 && ay == H);
    assert(ui_scale_warning_anchor(warning_right, W, H, &ax, &ay) && ax == W && ay == H);
    assert(ui_scale_warning_anchor(warning_glow, W, H, &ax, &ay) && ax == 0 && ay == H);
    assert(ui_scale_arts_indicator_anchor(indicator, W, H, &ax, &ay) && ax == W / 2 && ay == H);
    assert(!ui_scale_arts_indicator_anchor(warning_left, W, H, &ax, &ay));

    // the fold: X = gx * sx + ox, scaled by s around (ax, ay); the anchor stays put
    float sx = 1.5f, sy = 1.5f, ox = 0, oy = 0;
    ui_scale_fold(0.5f, 1920, 0, &sx, &sy, &ox, &oy);
    assert(near_(1280 * sx + ox, 1920) && near_(0 * sy + oy, 0) && near_(640 * sx + ox, 1440));

    // HUD at the screen edges (16:10, 1280x800: the 1280x720 box leaves 40 px above and below)
    const float pad = 40;
    assert(ui_scale_edge_shift(0, H, pad) == -pad);       // top edge / top corner: up to the window's top
    assert(ui_scale_edge_shift(H, H, pad) == pad);        // bottom edge / bottom corner (arts palette, dialogue bar)
    assert(ui_scale_edge_shift(H / 2, H, pad) == 0);      // the middle of a side: stays
    assert(ui_scale_edge_shift(350, H, pad) == 0);        // in place (its own centre)
    assert(ui_scale_edge_shift(0, H, 0) == 0 && ui_scale_edge_shift(H, H, -1) == 0);  // 16:9 / wider: no band
    // a world marker's anchor (its own centre) above the frame's top reads as the top edge: world groups never shift
    assert(ui_scale_edge_shift(-30, H, pad) == -pad);
    assert(hud_scale_group_world(HUD_SCALE_WORLD_MARKER) && hud_scale_group_world(HUD_SCALE_NPC_NAME) &&
           hud_scale_group_world(HUD_SCALE_SPEECH) && hud_scale_group_world(HUD_SCALE_INTERACTION));
    assert(!hud_scale_group_world(HUD_SCALE_MAP) && !hud_scale_group_world(HUD_SCALE_MEMO) &&
           !hud_scale_group_world(HUD_SCALE_ENEMY) && !hud_scale_group_world(HUD_SCALE_OTHER));
    // through the frame grouping: the minimap (top right) goes up, the palette (bottom centre) goes down, the
    // reticle in the middle stays
    const float edge_hud[][4] = {
        {1095, -5, 1285, 185},    // minimap
        {380, 610, 900, 715},     // arts palette
        {540, 300, 740, 400},     // reticle
    };
    float eax[3], eay[3];
    frame(edge_hud, 3, eax, eay);
    frame(edge_hud, 3, eax, eay);
    assert(sc[0] && ui_scale_edge_shift(eay[0], H, pad) == -pad);
    assert(sc[1] && ui_scale_edge_shift(eay[1], H, pad) == pad);
    assert(!sc[2]);  // (not a HUD group on the edge: drawn as is, no shift)
    // shift then HUD size: the mapping Y = gy * sy + oy moved by t, then scaled by s around the moved anchor
    float sy2 = 1.0f, sx2 = 1.0f, ox2 = 0, oy2 = 40;      // (the box at 1280x800)
    oy2 += pad;                                            // a bottom group
    float wa = H * sy2 + oy2;                              // its anchor (guest bottom) in the window
    assert(near_(wa, 800));                                // = the window's bottom edge
    ui_scale_fold(0.5f, 640, wa, &sx2, &sy2, &ox2, &oy2);
    assert(near_(H * sy2 + oy2, 800));                     // still hugs it after the shrink
    // the backdrop: a piece at its unmoved place p (window pixels) must see window(s * p + origin) = where it is now
    float p = 700, s = 0.5f, t = pad, a0 = 760;            // unmoved anchor 760 (box bottom), moved 800
    float moved = s * (p + t) + (1 - s) * (a0 + t);        // the piece's point after shift + fold
    assert(near_(s * p + ui_scale_backdrop_origin(s, a0 + t, t), moved));
    assert(near_(ui_scale_backdrop_origin(1, 123, t), t));  // shift only: a plain offset
    assert(near_(ui_scale_backdrop_origin(s, a0, 0), (1 - s) * a0));  // HUD size only: as before

    // an effect passing over the HUD (XCDE_UI_SCALE_TRACE of battle_a at 1280x800, frames 2722-2750): a ring that
    // zooms in from past the frame at a battle's start, one draw the size of a window, not still. The arts palette
    // and the bottom text row (just appeared) keep the bottom anchor all the way; before, both lost it (one "window"
    // group) and the row jumped up by the 16:10 band for 25 frames
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    float rb[3][4] = {
        {392, 566, 888, 654},     // arts palette (its slots' union)
        {334.6f, 680.6f, 946.4f, 711.4f},  // the bottom text row
        {0, 0, 0, 0},             // the ring
    };
    float rgx[3], rgy[3];
    for (int k = 0; k < UI_SCALE_SETTLE + 2; k++) frame(rb, 1, rgx, rgy);  // (palette established)
    assert(sc[0] && rgy[0] == H);
    frame(rb, 2, rgx, rgy); frame(rb, 2, rgx, rgy);  // (the row appears)
    assert(sc[1] && rgy[1] == H);
    for (int k = 0; k < 25; k++) {
        float t = k / 24.0f;  // (159, -121, 1121, 841) -> (302, 22, 977, 697)
        rb[2][0] = 159 + t * 143; rb[2][1] = -121 + t * 143; rb[2][2] = 1121 - t * 144; rb[2][3] = 841 - t * 144;
        frame(rb, 3, rgx, rgy);
        assert(sc[0] && sc[1] && !sc[2] && rgy[0] == H && rgy[1] == H);
    }
    frame(rb, 2, rgx, rgy);
    assert(sc[0] && sc[1] && rgy[0] == H && rgy[1] == H);
    // a still window over the row (one piece, a window on its own) is a backdrop: the row keeps the bottom edge for
    // good (it used to be held there UI_SCALE_EDGE_HOLD and then dropped - the title screen's jump); the window itself
    // is never scaled
    const float win[][4] = {{334.6f, 680.6f, 946.4f, 711.4f}, {300, 100, 980, 700}};
    float wx[2], wy[2];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    frame(win, 1, wx, wy); frame(win, 1, wx, wy);  // (the row, young)
    assert(sc[0] && wy[0] == H);
    for (int k = 0; k < 2 * UI_SCALE_EDGE_HOLD; k++) { frame(win, 2, wx, wy); assert(sc[0] && wy[0] == H && !sc[1]); }
    // the edge hold: a still window of two halves (neither a window alone) that joins the row leaves it on the bottom
    // edge for a while (the row's anchor settles, then the edge hold), then the window wins (as drawn)
    const float win_halves[][4] = {{334.6f, 680.6f, 946.4f, 711.4f}, {300, 100, 639, 700}, {641, 100, 980, 700}};
    float whx[3], why[3];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    frame(win_halves, 1, whx, why); frame(win_halves, 1, whx, why);
    assert(sc[0] && why[0] == H);
    for (int k = 0; k < UI_SCALE_EDGE_HOLD; k++) { frame(win_halves, 3, whx, why); assert(sc[0] && why[0] == H); }
    for (int k = 0; k < 2 * UI_SCALE_SETTLE + 4; k++) frame(win_halves, 3, whx, why);
    assert(!sc[0] && !sc[1] && !sc[2]);

    // 120 fps (the FPS option): the holds are times, not frames. Traced at 1280x800 / 120 fps (battle_a, frames
    // 10930-10943): after the ring the game holds a still glow over the middle for 12 frames (100 ms). Grouped with
    // the arts palette (slots above the bottom band, the centre art in it) it turned the palette into a "window" for
    // those frames - the palette flicked up by the band and back
    const float dt120 = 1000.0f / 120.0f;
    float pal120[][4] = {
        {340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634},  // slots (above the band)
        {384, 558, 480, 654}, {512, 558, 608, 654},                        // slot backgrounds (reach into it)
        {584, 546, 696, 658},                                              // the centre art (in it)
        {398, 118, 882, 602},                                              // the glow
    };
    float plx[7], ply[7];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 8; k++) frame_dt(pal120, 6, plx, ply, dt120);  // (the palette, just shown at the battle's start)
    assert(all_(0, 6, true) && ply[0] == H && ply[5] == H);
    for (int k = 0; k < 12; k++) {
        frame_dt(pal120, 7, plx, ply, dt120);
        assert(all_(0, 6, true) && !sc[6] && ply[0] == H && ply[5] == H);
    }
    frame_dt(pal120, 6, plx, ply, dt120);
    assert(all_(0, 6, true) && ply[0] == H);
    // ...and a window that stays is still left as drawn, after the same time as at 30 fps (4x the frames)
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    frame_dt(win_halves, 1, whx, why, dt120); frame_dt(win_halves, 1, whx, why, dt120);
    for (int k = 0; k < 4 * UI_SCALE_EDGE_HOLD; k++) { frame_dt(win_halves, 3, whx, why, dt120); assert(sc[0] && why[0] == H); }
    for (int k = 0; k < 4 * (2 * UI_SCALE_SETTLE + 4); k++) frame_dt(win_halves, 3, whx, why, dt120);
    assert(!sc[0] && !sc[1] && !sc[2]);

    // the battle's "Chance" banner over the arts palette (XCDE_UI_EDGE_LOG, real play at 1920x1200 / 30 fps): 40 px
    // over the slots, it was drawn at its 16:9 place on its first frame, while it slid in by a few pixels (a "marker"),
    // and when sparks around it made the bottom group a window - it jumped up by the band and back, many times a fight
    float chance[][4] = {
        {340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634},  // the palette (pal120's)
        {384, 558, 480, 654}, {512, 558, 608, 654}, {584, 546, 696, 658},
        {392, 445, 762, 517}, {436, 462, 832, 512}, {575, 465, 706, 509},  // the banner, its second plate, its text
        {470, 296, 520, 440},                                              // a spark over it
    };
    float chx[10], chy[10];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 20; k++) frame(chance, 6, chx, chy);
    frame(chance, 9, chx, chy);  // (its first frame: on the bottom edge with the palette)
    assert(all_(0, 9, true) && chy[6] == H && chy[7] == H && chy[8] == H);
    for (int k = 0; k < 8; k++) {  // sliding in: 2 px every other frame
        if (k & 1) { chance[6][0] += 2; chance[6][2] += 2; chance[7][0] += 2; chance[7][2] += 2; chance[8][0] += 1; chance[8][2] += 1; }
        frame(chance, 9, chx, chy);
        assert(all_(0, 9, true) && chy[6] == H && chy[7] == H && chy[8] == H);
    }
    for (int k = 0; k < 6; k++) {  // sparks (a new size each frame): the bottom group is 362+ px tall, a "window"
        chance[9][1] = 296.0f - 4 * k;
        frame(chance, 10, chx, chy);
        assert(all_(0, 9, true) && chy[6] == H && chy[8] == H);
    }
    for (int k = 0; k < 4; k++) { frame(chance, 9, chx, chy); assert(all_(0, 9, true) && chy[6] == H); }
    // ...and a narrow piece 40 px over the palette (a damage number) is not pulled to the edge
    float dmg[][4] = {{340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634}, {384, 558, 480, 654},
                      {512, 558, 608, 654}, {584, 546, 696, 658}, {610, 470, 670, 512}};
    for (int k = 0; k < 20; k++) frame(dmg, 6, chx, chy);
    frame(dmg, 7, chx, chy);
    assert(all_(0, 6, true) && !sc[6]);
    // ...but a wide block far over the bottom pieces (the title screen's menu, 105 px over them) keeps no hold: once the
    // bottom piece that pulled it to the edge is gone, it is left as drawn at once (held, it sat low for 1.5 s)
    float title[][4] = {{354, 423, 926, 517}, {541, 527, 739, 577}, {546, 583, 734, 621}, {492, 622, 788, 650}};
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 20; k++) frame(title, 4, chx, chy);
    assert(all_(0, 4, true) && chy[0] == H);
    for (int k = 0; k < UI_SCALE_SETTLE + 2; k++) frame(title, 3, chx, chy);  // (the settle time, well inside the hold)
    assert(all_(0, 3, false));
    // ...nor when it was drawn as is at first and the line under it appeared (the title screen in XCDE_UI_EDGE_LOG: it
    // pulled the menu to the edge, a jump), nor when something tall then joins: the menu, established as drawn, keeps
    // that, and the new line goes with it
    float title2[][4] = {{354, 423, 926, 517}, {541, 527, 739, 577}, {546, 583, 734, 621}, {492, 622, 788, 650},
                         {600, 100, 700, 420}};
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 6; k++) frame(title2, 3, chx, chy);
    assert(all_(0, 3, false));
    for (int k = 0; k < 3; k++) { frame(title2, 4, chx, chy); assert(all_(0, 3, false) && (k == 0 || !sc[3])); }
    for (int k = 0; k < 4; k++) { frame(title2, 5, chx, chy); assert(all_(0, 5, false)); }

    // the "!" badges over the arts (XCDE_UI_EDGE_LOG, real play at 60 fps): new pieces over two slots, pulsing, with a
    // tall burst over them that made the bottom group a window for a few frames - the badges and the slots (above the
    // band) dropped to their 16:9 place and back
    float badge[][4] = {
        {340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634},  // the palette (pal120's)
        {384, 558, 480, 654}, {512, 558, 608, 654}, {584, 546, 696, 658},
        {480, 555, 546, 621}, {600, 555, 666, 621},                        // the badges (on a slot, the centre art)
        {476, 251, 630, 570},                                              // the burst
    };
    float bgx[9], bgy[9];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 20; k++) frame(badge, 6, bgx, bgy);
    frame(badge, 8, bgx, bgy);
    assert(all_(0, 8, true) && bgy[6] == H && bgy[7] == H);
    for (int k = 0; k < 6; k++) {  // pulsing (3 px a side, the centre kept) under the burst
        float d = (k & 1) ? 3.0f : -3.0f;
        badge[6][0] -= d; badge[6][1] -= d; badge[6][2] += d; badge[6][3] += d;
        badge[7][0] -= d; badge[7][1] -= d; badge[7][2] += d; badge[7][3] += d;
        frame(badge, 9, bgx, bgy);
        assert(all_(0, 8, true) && bgy[0] == H && bgy[6] == H && bgy[7] == H);
    }
    frame(badge, 8, bgx, bgy);
    assert(all_(0, 8, true) && bgy[6] == H);
    // the "!" badges themselves (third log): tall pieces over two slots that wobble by half a pixel every other frame -
    // taken for markers after three wobbles, they dropped to their 16:9 place each time one appeared
    float bang[][4] = {{340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634}, {384, 558, 480, 654},
                       {512, 558, 608, 654}, {584, 546, 696, 658}, {476, 390, 630, 570}, {645, 390, 811, 570}};
    for (int k = 0; k < 20; k++) frame(bang, 6, bgx, bgy);
    for (int k = 0; k < 16; k++) {
        float d = (k % 4 == 1) ? 0.5f : (k % 4 == 3) ? -0.5f : 0.0f;
        bang[6][0] += d; bang[6][2] += d; bang[7][0] -= d; bang[7][2] -= d;
        frame(bang, 8, bgx, bgy);
        assert(all_(0, 8, true) && bgy[6] == H && bgy[7] == H);
    }
    // the ring at the palette's centre, shown all battle long but not on the edge when it first appeared (before the
    // palette): once on the edge a while it is held too when a burst makes the group a window
    float ring[][4] = {{600, 508, 680, 588}, {340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634},
                       {384, 558, 480, 654}, {512, 558, 608, 654}, {584, 546, 696, 658}, {476, 251, 630, 570}};
    float rnx[8], rny[8];
    frame(edge_hud, 0, eax, eay); frame(edge_hud, 0, eax, eay);
    for (int k = 0; k < 4; k++) frame(ring, 1, rnx, rny);
    assert(!sc[0]);
    for (int k = 0; k < 20; k++) frame(ring, 7, rnx, rny);
    assert(all_(0, 7, true) && rny[0] == H);
    for (int k = 0; k < UI_SCALE_SETTLE + 6; k++) { frame(ring, 8, rnx, rny); assert(all_(0, 7, true) && rny[0] == H); }  // (past the settle time)
    // the slot selector under the palette slides along it in the band: it keeps its edge while moving
    float sel[][4] = {{340, 578, 396, 634}, {404, 578, 460, 634}, {468, 578, 524, 634}, {384, 558, 480, 654},
                      {512, 558, 608, 654}, {584, 546, 696, 658}, {558, 655, 614, 679}, {476, 258, 630, 570}};
    for (int k = 0; k < 20; k++) frame(sel, 6, bgx, bgy);  // (the selector just shown: no settle time)
    for (int k = 0; k < 6; k++) {
        sel[6][0] -= 10; sel[6][2] -= 10;
        frame(sel, k >= 2 ? 8 : 7, bgx, bgy);
        assert(sc[6] && bgy[6] == H);
    }

    // menus at the screen edges (16:10): the main menu's Change Equipment screen and the System menu (menu_all at
    // 1280x800, XCDE_UI_SCALE_TRACE, guest pixels): only what lies within the top or bottom band moves - the title bar,
    // the button bar, the description line over it; the panels (touching the bars: the stats panel ends at 682, the
    // bar starts at 680), the stat tabs, a window stay, and the L / R switch stays whole (its portraits' element reaches
    // to 178; the "L" icon beside it moved alone)
    float eq[][4] = {
        {0, 0, 490, 82}, {87, 2, 349, 43},                                  // the title bar and its text
        {1102, 2, 1278, 178},                                               // the L / R switch (its portraits' element)
        {888, 68, 1262, 105}, {930, 75, 1040, 100},                         // the stat tabs (reach out of the band)
        {14, 82, 500, 402}, {35, 95, 135, 118},                             // the equipment panel (meets the bar), its header
        {881, 66, 1267, 682},                                               // the stats panel
        {0, 680, 1280, 720}, {463, 687, 527, 711}, {1158, 675, 1228, 710},  // the button bar, two hints
        {0, 648, 640, 680}, {37, 650, 444, 680},                            // a description line over it (System)
        {32, 113, 1248, 628},                                               // a window (the tutorial popup)
        {0, 0, 0, 0},
        {0, -15, 1356, 720}, {-68, 0, 640, 720},                            // backdrops (the main menu's layer, left panel)
    };
    float mx[17], my[17];
    eq[14][0] = 1075; eq[14][1] = 22; eq[14][2] = 1100; eq[14][3] = 45;  // the "L" icon beside it
    for (int k = 0; k < 4; k++) frame_menu(eq, 17, mx, my);
    assert(sc[0] && sc[1] && my[0] == 0 && my[1] == 0);
    assert(!sc[2] && !sc[14] && !sc[3] && !sc[4] && !sc[5] && !sc[6] && !sc[7] && !sc[13]);
    assert(!sc[15] && !sc[16]);
    assert(sc[8] && sc[9] && sc[10] && sc[11] && sc[12] && my[8] == H && my[9] == H && my[11] == H && my[12] == H);
    // ...from the menu's first frame (just opened, nothing to match): the title bar and the button bar move at once,
    // the title bar with its icon's glow over it (reaching 87, past a band of 86)
    UiScaleFrame fresh = {0};
    fm = fresh;
    eq[15][0] = -12; eq[15][1] = -15; eq[15][2] = 89; eq[15][3] = 87;  // (in place of the main menu's layer)
    frame_menu(eq, 17, mx, my);
    assert(sc[15] && my[15] == 0);
    assert(sc[0] && my[0] == 0 && sc[8] && my[8] == H && !sc[5] && !sc[7] && !sc[13] && !sc[2] && !sc[14]);
    // a quest screen's "Y Categories" at the top right (16:10 play): the icon, in the top band, showed first and took
    // the top edge alone; its label then came inside a panel reaching out of the band and stayed as drawn - kept apart
    // for good once both were established, the icon 40 px over its label. A row (side by side) is never kept apart: the
    // icon goes with its label, as drawn
    const float ycat[][4] = {
        {803, 22, 825, 44},                         // the "Y" icon
        {837, 20, 940, 46}, {830, 10, 1100, 130},   // "Categories", its panel (out of the band)
    };
    float ycx[3], ycy[3];
    fm = fresh;
    for (int k = 0; k < 4; k++) frame_menu(ycat, 1, ycx, ycy);
    assert(sc[0] && ycy[0] == 0);  // (alone: the top edge)
    frame_menu(ycat, 3, ycx, ycy);
    for (int k = 0; k < 3 * UI_SCALE_EDGE_HOLD; k++) {
        frame_menu(ycat, 3, ycx, ycy);
        if (k >= 4) assert(!sc[0] && !sc[1] && !sc[2]);  // (after the panel is established)
    }
    // ...and the same row as drawn in the quest screen (menu_all, XCDE_UI_SCALE_TRACE f 7060): its background is drawn
    // from constants (boxes of no size at points on the icon and the label), then the rest of its text. The background
    // goes with the piece its point lies on, and the text after it is no speech bubble's: the whole row together
    const float yrow[][4] = {
        {801, 59, 829, 87}, {836, 58, 942, 85},          // the "Y" icon, "Categories"
        {799, 57, 799, 57}, {827, 59, 827, 59}, {940, 60, 940, 60},  // the row's background (no size)
        {949, 58, 1026, 85},                             // the rest of its text
    };
    float yrx[6], yry[6];
    fm = fresh;
    for (int k = 0; k < 6; k++) frame_menu(yrow, 6, yrx, yry);
    for (int i = 0; i < 6; i++) assert(sc[i] == sc[0] && (!sc[i] || yry[i] == yry[0]));
    // ...and the row sliding out as the quest screen closes (menu_all / quest_field60, XCDE_UI_SCALE_TRACE f 5795-5808:
    // 801 -> 803 -> 800 -> 796 ...): no marker in a menu, it keeps the top edge while it moves
    float slide[6][4];
    memcpy(slide, yrow, sizeof slide);
    for (int k = 0; k < 12; k++) {
        float dx = k < 2 ? 1.0f : k % 2 ? -3.0f : -4.0f;
        for (int i = 0; i < 6; i++) { slide[i][0] += dx; slide[i][2] += dx; }
        frame_menu(slide, 6, yrx, yry);
        assert(all_(0, 6, true) && yry[0] == 0 && yry[2] == 0 && yry[5] == 0);
    }
    // ...and the HUD's grouping is untouched by it (the menu's frames are its own)
    assert(!f.menu);

    // a quest screen (the user's log at 1920x1200, XCDE_UI_EDGE_LOG): a full-width panel over the lower half shown
    // after the button bar is a backdrop - the bar keeps the bottom edge (it was the panel's, held 1.5 s, then dropped)
    const float quest[][4] = {
        {0, 0, 490, 82},                                                        // the title bar
        {0, 680, 1280, 720}, {817, 688, 917, 716}, {911, 683, 947, 719}, {961, 688, 1087, 716},  // the button bar
        {0, 338, 1290, 720},                                                    // the panel
    };
    float qsx[7], qsy[7];
    fm = fresh;
    for (int k = 0; k < 4; k++) frame_menu(quest, 5, qsx, qsy);
    assert(all_(0, 5, true) && qsy[0] == 0 && qsy[1] == H && qsy[4] == H);
    for (int k = 0; k < 3 * UI_SCALE_EDGE_HOLD; k++) {
        frame_menu(quest, 6, qsx, qsy);
        assert(all_(0, 5, true) && !sc[5] && qsy[0] == 0 && qsy[1] == H && qsy[2] == H && qsy[3] == H && qsy[4] == H);
    }
    // ...and the same panel drawn as several pieces (the user's second log: group 0..1292 x 338..720, no one piece of
    // it full width), its right part over the buttons: the panel's pieces, shown as drawn, never take the bar along
    const float quest2[][4] = {
        {0, 0, 490, 82},
        {0, 680, 1280, 720}, {817, 688, 917, 716}, {911, 683, 947, 719}, {961, 688, 1087, 716},
        {0, 338, 640, 720}, {640, 338, 1292, 720},
    };
    fm = fresh;
    for (int k = 0; k < 4; k++) frame_menu(quest2, 5, qsx, qsy);
    assert(all_(0, 5, true) && qsy[1] == H);
    for (int k = 0; k < 3 * UI_SCALE_EDGE_HOLD; k++) {
        frame_menu(quest2, 7, qsx, qsy);
        assert(all_(0, 5, true) && !sc[5] && !sc[6] && qsy[0] == 0 && qsy[1] == H && qsy[2] == H && qsy[4] == H);
    }
    // ...and a button that appears in the bar later (inside the bar and the panel) goes with the bar
    const float quest3[][4] = {
        {0, 0, 490, 82},
        {0, 680, 1280, 720}, {817, 688, 917, 716}, {911, 683, 947, 719}, {961, 688, 1087, 716},
        {0, 338, 640, 720}, {640, 338, 1292, 720}, {1169, 688, 1225, 716},
    };
    float q3x[8], q3y[8];
    frame_menu(quest3, 8, q3x, q3y);
    for (int k = 0; k < 3 * UI_SCALE_EDGE_HOLD; k++) {
        frame_menu(quest3, 8, q3x, q3y);
        assert(all_(0, 5, true) && !sc[5] && !sc[6] && sc[7] && q3y[7] == H && q3y[1] == H);
    }

    // the title screen (title_idle, 1280x800, frames 650-657, XCDE_UI_SCALE_TRACE): the logo (a window on its own)
    // shows first, then the version and the copyright in the corners, then the menu row by row (New Game ... Exit to
    // desktop), then Event Theatre and the line under it, then Extra Story. The logo is a backdrop: with it in the group
    // every piece was left as drawn after the edge hold (the corners jumped back 1.5 s in). The lines under the menu
    // linked it to Extra Story, in the edge band, and the menu, drawn as is while it faded in, jumped down to the
    // bottom edge (16:10, in play). Now the corners keep their edges and the menu with its lines stays as drawn.
    const float title_scr[][4] = {
        {183.6f, -0.8f, 1096.3f, 462.8f},                                       // 0 the logo
        {994, 0, 1280, 108}, {1158, 13, 1201, 41}, {1204, 9, 1267, 43},        // 1-3 the version's plate, its text
        {680, 640, 1280, 720}, {904, 683, 1267, 711}, {891, 688, 907, 706},    // 4-6 the copyright's plate, its text
        {354, 423, 926, 517}, {571, 408, 709, 446}, {566, 452, 714, 490},      // 7-9 the menu's glow, New Game, Load
        {587, 496, 693, 534}, {541, 540, 739, 578}, {566, 450, 606, 490},      // 10-12 Options, Exit, the cursor
        {546, 584, 734, 622}, {492, 622, 788, 650}, {569, 651, 711, 689},      // 13-15 Event Theatre, the line, Extra Story
    };
    float tsx[16], tsy[16];
    bool t_sc[16];
    float t_y[16];
    f = fresh;
    frame(title_scr, 1, tsx, tsy);   // (650: the logo)
    frame(title_scr, 7, tsx, tsy);   // (651: the corners)
    assert(!sc[0] && sc[1] && tsy[1] == 0 && sc[4] && tsy[4] == H);
    frame(title_scr, 9, tsx, tsy); frame(title_scr, 11, tsx, tsy); frame(title_scr, 11, tsx, tsy);  // (652-654: rows)
    frame(title_scr, 13, tsx, tsy);  // (655: Exit to desktop)
    frame(title_scr, 15, tsx, tsy);  // (656: Event Theatre - as drawn from its first frame - and the line)
    assert(all_(7, 14, false));
    frame(title_scr, 16, tsx, tsy);  // (657: Extra Story)
    for (int k = 0; k < 2; k++) {
        frame(title_scr, 16, tsx, tsy);
        assert(!sc[0] && sc[1] && tsy[1] == 0 && sc[4] && tsy[4] == H && all_(7, 16, false));
    }
    for (int i = 0; i < 16; i++) { t_sc[i] = sc[i]; t_y[i] = tsy[i]; }
    for (int k = 0; k < 3 * UI_SCALE_EDGE_HOLD; k++) {
        frame(title_scr, 16, tsx, tsy);
        for (int i = 0; i < 16; i++) assert(sc[i] == t_sc[i] && (!sc[i] || tsy[i] == t_y[i]));
    }

    // the arts palette in battle at the FPS option's 120 (XCDE_UI_SCALE_TRACE, real-time runs of boot_battle_arts at
    // 1280x800, frame lag on), in draw order: the help line, the slots right of the centre, then left, the talent art,
    // the selector, the slots' rings, the centre ring (the one piece in the edge band besides the talent art)
    const float pal_rt[][4] = {
        {-1, 640, 639, 720}, {496, 680, 944, 711},                                              // 0-1 the "Warning" strip, the help line
        {884, 578, 940, 634}, {820, 578, 876, 634}, {756, 578, 812, 634}, {692, 578, 748, 634}, // 2-5 slots right of the centre
        {532, 578, 588, 634}, {468, 578, 524, 634}, {404, 578, 460, 634}, {340, 578, 396, 634}, // 6-9 slots left of it
        {608, 624, 672, 688}, {620, 636, 660, 676},                                             // 10-11 the talent art
        {608, 516, 672, 580}, {620, 528, 660, 568}, {600, 508, 680, 588},                       // 12-14 the selector
        {744, 566, 824, 646}, {456, 566, 536, 646}, {680, 566, 760, 646}, {520, 566, 600, 646}, // 15-18 the rings
        {588, 550, 692, 654},                                                                   // 19 the centre ring
        {456, 371, 616, 530}, {378, 292, 693, 606},                                             // 20-21 a "!" badge, its glow
        {540, 326, 585, 370},                                                                   // 22 a marker over it (still)
    };
    float prx[24], pry[24];
    // shown again (after a battle, a menu, a talent art): the slots right of the centre, drawn before anything they go
    // with, are on the bottom edge from their first frame (they were at their 16:9 place for it: a flash)
    f = fresh;
    for (int k = 0; k < 80; k++) frame_dt(pal_rt, 20, prx, pry, dt120);  // (established: UI_SCALE_SETTLE of 30 fps)
    assert(all_(0, 20, true));
    for (int k = 0; k < 40; k++) frame_dt(pal_rt, 2, prx, pry, dt120);  // (the palette hidden)
    frame_dt(pal_rt, 20, prx, pry, dt120);
    assert(all_(2, 20, true));
    for (int i = 2; i < 20; i++) assert(pry[i] == H);
    // a "!" badge and its glow ring over the palette: the group is 363+ px tall, a "window" by size - the badge, its
    // glow and the slots under them dropped to 16:9 and back as it pulsed. Now they stay on the bottom edge
    for (int k = 0; k < 40; k++) {
        float d = (k & 4) ? 6.0f : 0.0f;  // (pulsing: the badge grows by 6 px a side, its glow by 12)
        float pb[24][4];
        memcpy(pb, pal_rt, sizeof pal_rt);
        pb[20][0] -= d; pb[20][1] -= d; pb[20][2] += d; pb[20][3] += d;
        pb[21][0] -= 2 * d; pb[21][1] -= 2 * d; pb[21][2] += 2 * d; pb[21][3] += 2 * d;
        frame_dt((const float (*)[4])pb, 22, prx, pry, dt120);
        assert(all_(2, 22, true) && pry[20] == H && pry[21] == H && pry[5] == H);
    }
    // ...and a badge shown beside a marker drawn as is over it (an enemy's, standing still): on the edge from its first
    // frame - it took the marker's state for its first frames, at 16:9, then went down to the palette
    f = fresh;
    float mk[24][4];
    memcpy(mk, pal_rt, sizeof pal_rt);
    memcpy(mk[20], pal_rt[22], sizeof mk[20]);  // (the marker in place of the badge, first)
    for (int k = 0; k < 40; k++) frame_dt((const float (*)[4])mk, 21, prx, pry, dt120);
    assert(all_(0, 20, true) && !sc[20]);
    memcpy(mk[21], pal_rt[20], sizeof mk[21]);  // (the badge)
    for (int k = 0; k < 12; k++) {
        frame_dt((const float (*)[4])mk, 22, prx, pry, dt120);
        assert(all_(0, 20, true) && !sc[20] && sc[21] && pry[21] == H);
    }
    // a damage number just over the palette steps up every 4th frame at 120 fps (the game animates it at 30): counted
    // in frames it never made a marker and went with the palette under it, between the edge and its place
    f = fresh;
    float dn[24][4];
    memcpy(dn, pal_rt, sizeof pal_rt);
    for (int k = 0; k < 40; k++) frame_dt((const float (*)[4])dn, 20, prx, pry, dt120);
    dn[20][0] = 473; dn[20][1] = 498; dn[20][2] = 525; dn[20][3] = 562;
    int dn_flips = 0;
    bool dn_last = false;
    for (int k = 0; k < 64; k++) {
        if (k && k % 4 == 0) { dn[20][1] -= 3; dn[20][3] -= 3; }
        frame_dt((const float (*)[4])dn, 21, prx, pry, dt120);
        assert(all_(0, 20, true));
        if (k > 0 && sc[20] != dn_last) dn_flips++;
        dn_last = sc[20];
    }
    assert(!sc[20] && dn_flips <= 1);  // (a marker once it travelled: left as drawn, and stays so)
    // the world layer: an enemy's icon, standing still just over the palette (2 px over the selector), drawn before the
    // HUD as the game does - before the minimap. Still, it was taken for HUD and went down with the palette and back
    f = fresh;
    float wl[24][4];
    const float wl_icon[4] = {610, 470, 650, 506}, wl_map[4] = {1102, 2, 1278, 178};
    memcpy(wl[0], wl_icon, sizeof wl_icon);
    memcpy(wl[1], wl_map, sizeof wl_map);
    memcpy(wl[2], pal_rt, sizeof pal_rt[0] * 20);
    for (int k = 0; k < 120; k++) {
        frame_dt((const float (*)[4])wl, 22, prx, pry, dt120);
        if (k >= 40) assert(!sc[0] && sc[1] && pry[1] == 0 && all_(2, 22, true));
    }
    // ...in the edge band too: an enemy's "!" high on the screen (the user's XCDE_UI_EDGE_LOG at 1920x1200, Gaur Plain,
    // 406,58-446,99) and an icon at the left side (by the party list's band), both still, drawn before the minimap -
    // they went to the top edge and back (60 px at 1920x1200)
    f = fresh;
    const float wb[][4] = {{406, 58, 446, 99}, {123, 214, 168, 258}, {1102, 2, 1278, 178}, {16, 127, 146, 155}};
    float wbx[4], wby[4];
    for (int k = 0; k < 120; k++) {
        frame_dt(wb, 4, wbx, wby, dt120);
        if (k >= 40) assert(!sc[0] && !sc[1] && sc[2] && wby[2] == 0 && sc[3] && wby[3] == 0);
    }

    // The game's UI objects (cmdbuf.c record_draw, ui_scale_object_anchor): a fight at 120 fps as XCDE_UI_ORIGIN_TRACE
    // showed it - the world's objects first (an enemy's icons: not a screen layout; the target reticle: a screen layout
    // drawn among them), then the HUD from the minimap on. Each HUD object goes to its edge as one piece and stays.
    {
        enum { O_ICONS = 1, O_RETICLE, O_MAP, O_PARTY, O_PAL };
        float ob_box[16][4];
        uint64_t ob_id[16];
        bool ob_scr[16];
        float obx[16], oby[16];
        bool osc[16];
        int on = 0;
#define OBJ_PIECE(i, s, x0, y0, x1, y1) (ob_id[on] = (i), ob_scr[on] = (s), ob_box[on][0] = (x0), ob_box[on][1] = (y0), \
                                         ob_box[on][2] = (x1), ob_box[on][3] = (y1), on++)
        f = fresh;
        for (int k = 0; k < 480; k++) {                                   // (the field for 2.7 s, then the fight)
            bool fight = k >= 320;
            float ty = k < 380 ? 40.0f : 40.0f + (float)(k - 380);       // (the reticle high on the screen, then moving)
            float py = fight && k < 326 ? -60.0f + 10.0f * (k - 320) : 0.0f;  // (the party list sliding in at the fight's start)
            on = 0;
            OBJ_PIECE(O_ICONS, false, 600, 20, 640, 60);                 // an enemy's icon in the top band (still)
            if (fight) OBJ_PIECE(O_RETICLE, true, 560, ty, 720, ty + 150);  // the reticle
            else OBJ_PIECE(O_ICONS, false, 640, 20, 680, 60);
            OBJ_PIECE(O_MAP, true, 1102, 2, 1278, 178);                  // the minimap
            OBJ_PIECE(O_MAP, true, 1175, 75, 1204, 104);
            OBJ_PIECE(O_PARTY, true, 4, 46 + py, 158, 175 + py);         // the party list
            OBJ_PIECE(O_PAL, true, -1, 640, 639, 720);                   // the arts palette's object
            OBJ_PIECE(O_PAL, true, 588, 550, 692, 654);
            if (k >= 330 && k < 370) OBJ_PIECE(O_PAL, true, 378, 292, 693, 606);  // a badge's glow over it (315 px)
            ui_scale_frame_begin_dt(&f, W, H, dt120);
            for (int i = 0; i < on; i++) osc[i] = ui_scale_object_anchor(&f, ob_box[i], W, H, ob_id[i], ob_scr[i], &obx[i], &oby[i]);
            assert(!osc[0]);                                             // (a world object: never)
            assert(osc[2] && oby[2] == 0 && osc[3] && oby[3] == 0);      // (the minimap, as one)
            assert(osc[4] && oby[4] == 0);                               // (the party list, from its first frame, sliding)
            assert(osc[5] && oby[5] == H && osc[6] && oby[6] == H);      // (the palette)
            if (on > 7) assert(osc[7] && oby[7] == H);                   // (...its glow with it)
            if (fight) assert(!osc[1]);                                  // (the reticle: the world's, drawn before the minimap)
        }
        // ...a ring drawn with the HUD (after the minimap) that follows the targeted enemy, from the top band, drifting:
        // left as drawn once it has moved longer than a panel slides in, and for good (the fight at 120 fps: 1 drop)
        {
            float ring_y = 61, rbx[2], rby[2];
            bool rsc[2], drawn_flat = false;
            for (int k = 0; k < 400; k++) {
                ring_y += 0.2f;
                float rb[2][4] = {{1102, 2, 1278, 178}, {324, ring_y, 541, ring_y + 211}};
                uint64_t rid[2] = {O_MAP, 77};
                ui_scale_frame_begin_dt(&f, W, H, dt120);
                for (int i = 0; i < 2; i++) rsc[i] = ui_scale_object_anchor(&f, rb[i], W, H, rid[i], true, &rbx[i], &rby[i]);
                assert(rsc[0] && rby[0] == 0);
                assert(!rsc[1]);  // (5 % of it in the band: never on an edge - and it would leave one once it moved)
                (void)drawn_flat;
            }
        }
        // ...a popup half way down the right side (the field at 120 fps: 942,326-1287,412) whose first piece lies below
        // the middle and the rest above: one edge for all its pieces from its first frame, and it keeps it
        {
            const float pp[4][4] = {{1102, 2, 1278, 178}, {1195, 375, 1287, 412}, {942, 326, 1286, 412}, {967, 365, 1076, 393}};
            uint64_t pid[4] = {O_MAP, 88, 88, 88};
            float ppx[4], ppy[4], first_y = -1;
            bool psc[4];
            for (int k = 0; k < 200; k++) {
                ui_scale_frame_begin_dt(&f, W, H, dt120);
                for (int i = 0; i < 4; i++) psc[i] = ui_scale_object_anchor(&f, pp[i], W, H, pid[i], true, &ppx[i], &ppy[i]);
                assert(psc[1] && psc[2] && psc[3] && ppy[1] == ppy[2] && ppy[2] == ppy[3]);
                if (first_y < 0) first_y = ppy[1];
                assert(ppy[1] == first_y);
            }
        }
        // ...L3 enlarges the minimap in its own object (16:10, the user's report: back at its 16:9 place for good once it
        // shrank). A tall piece (case 0), and the user's XCDE_UI_EDGE_LOG (case 2, 1280x800, 120 fps: the minimap's
        // object - frame, icons, the time under it - draws the enlarged map, 290,-211-1255,736, 684 px tall, then only
        // the time's strip 1144,155-1255,211): it has grown, not become a panel - on the top-right edge every frame,
        // opening and closing (it dropped 40 px to its 16:9 place as the map opened, the user). A scrolling first piece
        // (case 1, a mover for 2 s): back on the top edge the frame after it is back in its box, and stays there
        for (int l3_case = 0; l3_case < 3; l3_case++) {
            float l3x, l3y;
            int l3_back = -1;
            for (int k = 0; k < 600; k++) {
                bool big = k < 240;
                float scroll = 0.5f * (float)k;
                float l3b[4] = {1102, 2, 1278, 178};
                float l3icon[4] = {1175, 75, 1204, 104};
                if (big && l3_case == 0) { l3b[0] = 640; l3b[1] = 40; l3b[2] = 1240; l3b[3] = 560; }
                if (big && l3_case == 1) { l3b[0] = 1102 - scroll; l3b[2] = 1278 - scroll; }
                if (big && l3_case == 2) { l3b[0] = 290; l3b[1] = -211; l3b[2] = 1255; l3b[3] = 736; }
                if (!big && l3_case == 2 && k < 420) {
                    const float strip[4] = {1144, 155, 1255, 211}, txt[4] = {1160, 170, 1240, 200};
                    memcpy(l3b, strip, sizeof l3b);
                    memcpy(l3icon, txt, sizeof l3icon);
                }
                ui_scale_frame_begin_dt(&f, W, H, dt120);
                bool l3sc = ui_scale_object_anchor(&f, l3b, W, H, O_MAP, true, &l3x, &l3y);
                bool l3isc = ui_scale_object_anchor(&f, l3icon, W, H, O_MAP, true, &l3x, &l3y);
                float l3party[4] = {4, 46, 158, 175}, l3px, l3py;          // (the party list, drawn after it: the
                bool l3psc = ui_scale_object_anchor(&f, l3party, W, H, O_PARTY, true, &l3px, &l3py);  // HUD stays the HUD)
                if (k >= 8) assert(l3psc && l3py == 0);
                assert(l3sc == l3isc);                                     // (as one)
                if (l3_case != 1) { assert(l3sc && l3y == 0 && l3x == W); continue; }  // (grown: never leaves the edge)
                if (big && k >= 200) assert(!l3sc);                       // (scrolling: as drawn)
                if (!big && l3sc && l3y == 0 && l3_back < 0) l3_back = k;
                if (l3_back >= 0) assert(l3sc && l3y == 0);               // (back on the top edge, and it stays)
            }
            if (l3_case == 1) assert(l3_back >= 240 && l3_back <= 240 + 2);  // (back in its box: at once, not 1 s later)
        }
        // ...a frame without the minimap (it went away): no world layer, nothing that was on an edge leaves it
        on = 0;
        OBJ_PIECE(O_PARTY, true, 4, 46, 158, 175);
        OBJ_PIECE(O_PAL, true, -1, 640, 639, 720);
        for (int k = 0; k < 3; k++) {
            ui_scale_frame_begin_dt(&f, W, H, dt120);
            for (int i = 0; i < on; i++) osc[i] = ui_scale_object_anchor(&f, ob_box[i], W, H, ob_id[i], ob_scr[i], &obx[i], &oby[i]);
            if (k >= 1) assert(osc[0] && oby[0] == 0 && osc[1] && oby[1] == H);
        }
        // the Area Map opening before its backdrop turns the menu rules on (the user's screenshots, 16:10): its left
        // panel's object - header bar in the top band first, then the frame, one piece 580 px tall - stays as drawn
        // (it went to the top corner and dropped 40 px a few frames later); the minimap's object keeps its edge
        {
            enum { O_AMAP_PANEL = 40 };
            int amap_moved = 0;
            for (int k = 0; k < 60; k++) {
                on = 0;
                OBJ_PIECE(O_MAP, true, 1102, 2, 1278, 178);
                OBJ_PIECE(O_AMAP_PANEL, true, 50, 48, 380, 88);          // header bar
                OBJ_PIECE(O_AMAP_PANEL, true, 50, 48, 380, 628);         // the panel's frame
                OBJ_PIECE(O_AMAP_PANEL, true, 150, 58, 280, 80);         // "Colony 9"
                ui_scale_frame_begin_dt(&f, W, H, dt120);
                for (int i = 0; i < on; i++) osc[i] = ui_scale_object_anchor(&f, ob_box[i], W, H, ob_id[i], ob_scr[i], &obx[i], &oby[i]);
                assert(!osc[2]);                                         // (the frame: never)
                if (k >= 1) assert(!osc[1] && !osc[3]);                  // (its header and title from the next frame on)
                amap_moved += osc[1] || osc[3];
                assert(osc[0] && oby[0] == 0);
            }
            assert(amap_moved <= 1);
        }
        // ...and once its menu rules are on (the user's log, 1280x800 at 120 fps): the panel's frame and header bar are a
        // zero-size draw at its corner (40,78: in the top band) drawn before the panel (51,115-379,666), the same object;
        // the title "Area Map" and its ring are another object (0,0-490,82). By its object the corner stays, every frame;
        // the title still goes to the top edge, the button bar's object to the bottom
        {
            UiScaleObjExts amx = {0};
            const uint64_t P = 0x72d7fcf468ull, T = 0x72d7f819b8ull, B = 0x72d7f969a8ull;
            const float corner[4] = {40, 78, 40, 78}, panel[4] = {51, 115, 379, 666}, title[4] = {85, 2, 224, 42},
                        ring[4] = {0, 0, 490, 82}, bar[4] = {0, 680, 1280, 720};
            float ex[4];
            for (uint64_t fr = 4680; fr < 4760; fr++) {
                ui_scale_objext_note(&amx, P, corner, fr, ex);
                if (fr > 4680) assert(ui_scale_menu_object_keeps(ex, W, H));  // (the corner: as drawn)
                ui_scale_objext_note(&amx, P, panel, fr, ex);
                assert(ui_scale_menu_object_keeps(ex, W, H));
                ui_scale_objext_note(&amx, T, ring, fr, ex);
                ui_scale_objext_note(&amx, T, title, fr, ex);
                assert(!ui_scale_menu_object_keeps(ex, W, H));                 // (the title: to the top edge)
                ui_scale_objext_note(&amx, B, bar, fr, ex);
                assert(!ui_scale_menu_object_keeps(ex, W, H));                 // (the button bar: to the bottom edge)
            }
            // an object back after a long gap starts its extent again (a corner alone, its first frame: not kept)
            ui_scale_objext_note(&amx, P, corner, 6000, ex);
            assert(!ui_scale_menu_object_keeps(ex, W, H));
        }
        // Menus by object (ui_scale_menu_object_edge): the user's Area Map at 1920x1200, 90 fps, boxes from the log. The
        // map is one object (72d7fbf508): its layers reach far out of the bands, its icons and labels lie in the top band
        // anywhere across (here in the right third, where they flipped). The title (72d7f819b8) and the button bar
        // (72d7f969a8) are objects of their own. Hold 500 ms at 90 fps = 45 frames. Screen layouts (cmdbuf.c record_draw,
        // route boot_area_map_scroll's log): the title and the button bar are; the map and the left panel are not.
        {
            const bool SCR = true, NOSCR = false;
            UiScaleObjExts mox = {0};
            const uint64_t MAPO = 0x72d7fbf508ull, TITLE = 0x72d7f819b8ull, BAR = 0x72d7f969a8ull, PANEL = 0x72d7fcf468ull;
            const uint64_t HOLD = 45;
            const float layer[4] = {-216, -410, 2014, 530}, icon_r[4] = {1208, 29, 1248, 69}, label_r[4] = {1060, 74, 1200, 98},
                        icon_m[4] = {601, 4, 641, 44}, ttl[4] = {0, 0, 490, 82}, bbar[4] = {0, 680, 1280, 720},
                        pcorner[4] = {40, 78, 40, 78}, ppanel[4] = {51, 115, 379, 666};
            float mx4[4];
            int ms;
            for (uint64_t fr = 2821; fr < 3200; fr++) {
                // (the layers left out for two frames now and then: zooming, the undiscovered part)
                bool gap = (fr >= 2900 && fr < 2902) || (fr >= 3050 && fr < 3052);
                if (!gap) {
                    ms = ui_scale_objext_note(&mox, MAPO, layer, fr, mx4);
                    assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, NOSCR) == 0);
                }
                const float *pieces[3] = {icon_r, label_r, icon_m};
                for (int k = 0; k < 3; k++) {
                    ms = ui_scale_objext_note(&mox, MAPO, pieces[k], fr, mx4);
                    // (every icon and label of the map as drawn, every frame)
                    assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, NOSCR) == 0);
                }
                ms = ui_scale_objext_note(&mox, TITLE, ttl, fr, mx4);
                assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, SCR) == 2);  // (the title: top, frame one)
                ms = ui_scale_objext_note(&mox, BAR, bbar, fr, mx4);
                assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, SCR) == 1);  // (the button bar: bottom)
            }
            // scrolled so that every icon the map draws lies in the top band, for far longer than the hold (the run's
            // f 3302: 261,-78-301,-38 alone, then -7,-32-306,94): the map's icons stay as drawn all the same
            for (uint64_t fr = 3200; fr < 3400; fr++) {
                ms = ui_scale_objext_note(&mox, MAPO, (fr & 1) ? icon_r : icon_m, fr, mx4);
                assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, NOSCR) == 0);
            }
            // ...and a screen object that reached out and then lies in the band waits for the hold before it moves (3400
            // reaches out; 3401's extent still joins it; the top band holds from 3402)
            for (uint64_t fr = 3400; fr < 3400 + HOLD + 5; fr++) {
                ms = ui_scale_objext_note(&mox, BAR, fr == 3400 ? layer : icon_r, fr, mx4);
                int8_t e = ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, SCR);
                assert(e == (fr >= 3402 + HOLD ? 2 : 0));
            }
            // the Area Map panel (Nov 29): its frame and header bar are a zero-size draw at its corner, in the top band,
            // drawn before the panel itself. Not a screen object: as drawn from its very first frame
            for (uint64_t fr = 4680; fr < 4760; fr++) {
                ms = ui_scale_objext_note(&mox, PANEL, pcorner, fr, mx4);
                assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, NOSCR) == 0);
                ms = ui_scale_objext_note(&mox, PANEL, ppanel, fr, mx4);
                assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, fr, HOLD, NOSCR) == 0);
            }
            // a title bar back after its menu was closed (not drawn for more than UI_SCALE_OBJEXT_GAP frames): on its edge
            // from its first frame again
            ms = ui_scale_objext_note(&mox, TITLE, ttl, 9000, mx4);
            assert(ui_scale_menu_object_edge(&mox, ms, mx4, H, 9000, HOLD, SCR) == 2);
        }
        // ...and the HUD fading out once the map's menu rules are on: the minimap's object (on the top edge for seconds)
        // keeps that edge in the menu's draws; the map's own objects - drawn a few frames by the HUD's rules - do not
        {
            enum { O_HINTS = 50, O_AMAP_ICON = 51 };
            float hmx, hmy;
            const float mapbox[4] = {1102, 2, 1278, 178};
            assert(ui_scale_hud_object_held(&f, O_MAP, mapbox, W, H, &hmx, &hmy) && hmy == 0);
            assert(!ui_scale_hud_object_held(&f, 999, mapbox, W, H, &hmx, &hmy));                // (unknown)
            // the button hints beside the minimap (new, 2 s) and a map icon in the top band (5 frames before the backdrop)
            const float hints[4] = {960, 10, 1090, 60}, micon[4] = {700, 30, 730, 60};
            for (int k = 0; k < 240; k++) {
                ui_scale_frame_begin_dt(&f, W, H, dt120);
                ui_scale_object_anchor(&f, mapbox, W, H, O_MAP, true, &hmx, &hmy);
                ui_scale_object_anchor(&f, hints, W, H, O_HINTS, true, &hmx, &hmy);
                if (k >= 235) ui_scale_object_anchor(&f, micon, W, H, O_AMAP_ICON, true, &hmx, &hmy);
            }
            ui_scale_frame_begin_dt(&f, W, H, dt120);
            assert(ui_scale_hud_object_held(&f, O_HINTS, hints, W, H, &hmx, &hmy) && hmy == 0);
            assert(!ui_scale_hud_object_held(&f, O_AMAP_ICON, micon, W, H, &hmx, &hmy));   // (too young)
            assert(!ui_scale_hud_object_held(&f, 40, mapbox, W, H, &hmx, &hmy));           // (the map's panel)
            // the HUD state is not touched in the menu: still held after it, unless the object was gone a while
            for (int k = 0; k < 8; k++) ui_scale_frame_begin_dt(&f, W, H, dt120);  // (0.07 s without the hints)
            assert(ui_scale_hud_object_held(&f, O_HINTS, hints, W, H, &hmx, &hmy));
            for (int k = 0; k < 80; k++) ui_scale_frame_begin_dt(&f, W, H, dt120);  // (0.7 s more)
            assert(!ui_scale_hud_object_held(&f, O_HINTS, hints, W, H, &hmx, &hmy));
        }
#undef OBJ_PIECE
    }

    // menu pieces spanning the frame's height are stretched to the window's (the main menu's layer and its dark right
    // side, the left panel, a full-screen tint); the Area Map's map, far past the frame, and a tall panel are not
    {
        const float layer[4] = {0, -15, 1356, 720}, lpanel[4] = {-68, 0, 640, 720}, tint[4] = {0, 0, 1280, 720},
                    amap[4] = {97.6f, -198.5f, 1711.5f, 1053.5f}, stats[4] = {881, 66, 1267, 682};
        assert(ui_scale_fills_height(layer, H) && ui_scale_fills_height(lpanel, H) && ui_scale_fills_height(tint, H));
        assert(!ui_scale_fills_height(amap, H) && !ui_scale_fills_height(stats, H));
    }

    puts("test_ui_scale: ok");
    return 0;
}
