// [XCDE] GitHub #121: HUD scale. The game lays its HUD out on its 1280x720 frame and every element is its own draw
// (a quad, or one instanced draw per text string) whose vertex constant buffer 3 starts with the element's 2D affine
// transform to clip space (rows a b 0 tx / c d 0 ty, y up). exec.c shrinks each UI draw by s around an anchor picked
// from where the element sits - the screen edge or corner it belongs to, or the centre - by folding that scale into
// the draw's viewport mapping (viewport and scissor follow; the shaders are untouched). Header-only: tests/native.
#pragma once
#include <stdbool.h>
#include <math.h>
#include <stdint.h>

// fraction of the frame, per axis: an element whose near side is within it hugs that edge
#define UI_SCALE_EDGE 0.1f
typedef enum {
    HUD_SCALE_PARTY, HUD_SCALE_MAP, HUD_SCALE_COMMANDS, HUD_SCALE_ENEMY,
    HUD_SCALE_ARTS, HUD_SCALE_WARNING, HUD_SCALE_MEMO, HUD_SCALE_AFFINITY,
    HUD_SCALE_VISION, HUD_SCALE_TIMING, HUD_SCALE_CHANCE, HUD_SCALE_OTHER,
    HUD_SCALE_LANDMARK, HUD_SCALE_ACHIEVEMENT,
    HUD_SCALE_WORLD_MARKER, HUD_SCALE_ENEMY_MARKER, HUD_SCALE_TARGET, HUD_SCALE_AGGRO,
    HUD_SCALE_ENEMY_EFFECTS, HUD_SCALE_WORLD_HP, HUD_SCALE_COMBAT_TEXT, HUD_SCALE_INTERACTION,
    HUD_SCALE_ITEMS, HUD_SCALE_TIME_NOTICE, HUD_SCALE_SPEECH, HUD_SCALE_NPC_NAME, HUD_SCALE_SPELL_TARGET, HUD_SCALE_AUTOSAVE,
    HUD_SCALE_GROUP_COUNT
} HudScaleGroup;

#define HUD_SCALE_DISABLED_MASK ((1u << HUD_SCALE_GROUP_COUNT) - 1u)

// Party spell targets move with the party HUD but keep their own scale group.
static inline HudScaleGroup hud_edge_group(HudScaleGroup group, bool party_spell) {
    return group == HUD_SCALE_SPELL_TARGET && party_spell ? HUD_SCALE_PARTY : group;
}

// #405: The title menu shares its font passes with the right-edge labels.
// Only move text whose layout starts to the right of clip-space centre.
static inline bool ui_title_text_at_right(const float *transform) {
    return transform && transform[3] > 0.0f;
}

// Preserve authored spacing by moving each static side group as a unit.
// The discovery banner is the exception: place its entire 16:9 layout on the right.
static inline float hud_edge_offset(bool enabled, HudScaleGroup group, float gutter, float anchor_x, float frame_w) {
    if (!enabled || gutter <= 0.0f) return 0.0f;
    switch (group) {
    case HUD_SCALE_PARTY: return -gutter;
    case HUD_SCALE_MAP:
    case HUD_SCALE_COMMANDS:
    case HUD_SCALE_MEMO:
    case HUD_SCALE_LANDMARK:
    case HUD_SCALE_ACHIEVEMENT:
    case HUD_SCALE_AFFINITY: return gutter;
    case HUD_SCALE_WARNING:
    case HUD_SCALE_VISION:
        return anchor_x == 0 ? -gutter : anchor_x == frame_w ? gutter : 0.0f;
    default: return 0.0f;
    }
}

// #486: Vertical counterpart for aspect ratios taller than 16:9 (e.g. 16:10, 4:3, 5:4).
// Move top-edge HUD groups up and bottom-edge HUD groups down by the vertical gutter
// while keeping centre-screen prompts and world-projected overlays in place.
static inline float hud_edge_offset_y(bool enabled, HudScaleGroup group, float gutter, float anchor_y, float frame_h) {
    (void)frame_h;
    if (!enabled || gutter <= 0.0f) return 0.0f;
    switch (group) {
    case HUD_SCALE_PARTY:
    case HUD_SCALE_MAP:
    case HUD_SCALE_COMMANDS:
    case HUD_SCALE_ENEMY:
    case HUD_SCALE_VISION:
        return -gutter;
    case HUD_SCALE_ENEMY_EFFECTS:
        return anchor_y == 0 ? -gutter : 0.0f;
    case HUD_SCALE_ARTS:
    case HUD_SCALE_CHANCE:
    case HUD_SCALE_WARNING:
    case HUD_SCALE_MEMO:
    case HUD_SCALE_AFFINITY:
    case HUD_SCALE_AUTOSAVE:
        return gutter;
    default:
        return 0.0f;
    }
}

// Fold the HUD affine transform into the original 16:9 sample map. Use an
// unscaled scene snapshot so lookups at a wide edge never run off the copy.
static inline float hud_edge_sample_origin(float box_origin, float scale, float offset, float texture_size) {
    return (scale * box_origin + offset) / texture_size;
}

static inline bool hud_scale_group_enabled(uint32_t disabled, HudScaleGroup group) {
    bool native_default = group == HUD_SCALE_WORLD_MARKER || group == HUD_SCALE_AGGRO ||
                          group == HUD_SCALE_INTERACTION || group == HUD_SCALE_ITEMS ||
                          group == HUD_SCALE_SPEECH || group == HUD_SCALE_NPC_NAME;
    return ((disabled >> group) & 1u) == native_default;
}

#define UI_SCALE_MIN 50  // (% : smaller and the HUD's text is no longer readable at 1080p)

// xcde.ini ui_scale (percent) -> a valid setting: 100 (the game's own size) when missing or out of range below 1
static inline int ui_scale_percent(int v) { return v <= 0 ? 100 : v < UI_SCALE_MIN ? UI_SCALE_MIN : v > 100 ? 100 : v; }

// #496: digits and their impact art share an anchor and a relative size.
static inline float hud_damage_scale(float combat_scale, int percent) {
    return combat_scale * (ui_scale_percent(percent) / 100.f);
}

// the anchor along one axis for an element spanning [lo, hi] of a frame of the given size. An element near an edge
// shrinks towards it (the minimap, the party list, the arts palette, the hints keep hugging their edge); any other
// shrinks in place, around its own centre, and the pieces of a component that end up in different groups keep their
// spacing. Across the width (centre_line), an element near a side edge and over the middle of the frame shrinks
// around the frame's centre: the arts palette stays centred whatever joined its group this frame (a corner gauge that
// comes and goes). Down the height there is no such rule: the party list reaches past the middle yet hugs the top.
// (ui_scale_hud_anchor adds the top and bottom edges; markers over people and enemies: ui_scale_frame_begin.)
static inline float ui_scale_anchor_axis_(float lo, float hi, float size, bool centre_line) {
    bool near0 = lo < size * UI_SCALE_EDGE, near1 = hi > size * (1.0f - UI_SCALE_EDGE);
    if (centre_line && (near0 || near1) && lo < size * 0.5f && hi > size * 0.5f) return size * 0.5f;
    if (near0 && near1) return size * 0.5f;
    if (near0) return 0;
    if (near1) return size;
    return 0.5f * (lo + hi);
}
static inline float ui_scale_anchor_x(float lo, float hi, float w) { return ui_scale_anchor_axis_(lo, hi, w, true); }
static inline float ui_scale_anchor_y(float lo, float hi, float h) { return ui_scale_anchor_axis_(lo, hi, h, false); }
// The Warning panels and their label/glow use separate draws at each bottom corner.
static inline bool ui_scale_warning_anchor(const float box[4], float w, float h, float *ax, float *ay) {
    float cx = (box[0] + box[2]) * 0.5f;
    if ((box[1] + box[3]) * 0.5f < 0.92f * h || (cx > 0.19f * w && cx < 0.81f * w)) return false;
    *ax = cx < w * 0.5f ? 0 : w;
    *ay = h;
    return true;
}

// The Warning shader draws both stripes in side viewports that touch the bottom.
static inline bool ui_scale_warning_viewport_anchor(const float vp[4], float w, float h, float *ax, float *ay) {
    float right = vp[0] + vp[2];
    if (vp[2] < 0.15f * w || vp[2] > 0.20f * w ||
        vp[3] < 0.04f * h || vp[3] > 0.07f * h ||
        fabsf(vp[1] + vp[3] - h) > 1.0f ||
        (fabsf(vp[0]) > 1.0f && fabsf(right - w) > 1.0f)) return false;
    *ax = vp[0] < w * 0.5f ? 0 : w;
    *ay = h;
    return true;
}

// The Party Gauge also uses 32 px sprites, as do the world action selectors.
static inline bool ui_scale_party_gauge_icon(const float box[4], float w, float h) {
    return box[0] >= 0 && box[1] >= 0 && box[2] <= 0.045f * w && box[3] <= 0.085f * h &&
           fabsf(box[2] - box[0] - 32) < 0.5f && fabsf(box[3] - box[1] - 32) < 0.5f;
}

// Chance's plate and additive sprites belong to the same bottom-centred prompt.
static inline bool ui_scale_chance_texture(unsigned w, unsigned h) {
    return (w == 400 && h == 56) || (w == 376 && (h == 72 || h == 24)) ||
           ((w == 160 || w == 168) && h == 184) || (w == 120 && h == 16);
}

// Glyph bounds can extend slightly beyond the visible plate during animation.
static inline bool ui_scale_in_plate(const float box[4], const float plate[4]) {
    return box[0] >= plate[0] - 2 && box[2] <= plate[2] + 2 &&
           box[1] >= plate[1] - 2 && box[3] <= plate[3] + 2;
}

// Notification badges are small quads drawn over the active card. The
// glow and rating stars can overhang the plate during their animation.
static inline bool ui_scale_notice_badge(const float box[4], const float plate[4]) {
    const float width = box[2] - box[0], height = box[3] - box[1];
    return width > 0 && width <= 128 && height > 0 && height <= 56 &&
           0.5f * (box[0] + box[2]) >= plate[0] &&
           0.5f * (box[1] + box[3]) >= plate[1] &&
           box[0] >= plate[0] - 16 && box[2] <= plate[2] + 16 &&
           box[1] >= plate[1] - 12 && box[3] <= plate[3] + 12;
}

typedef struct {
    float bounds[4];
    uint64_t serial;
} UiNoticePlate;

typedef struct {
    UiNoticePlate plates[8];
    unsigned count;
} UiNoticeStack;

static inline void ui_scale_record_notice(UiNoticeStack *stack, const float box[4], uint64_t serial) {
    for (unsigned i = 0; i < stack->count; i++) {
        UiNoticePlate *plate = &stack->plates[i];
        if (fabsf(plate->bounds[0] - box[0]) < 1 && fabsf(plate->bounds[1] - box[1]) < 1 &&
            fabsf(plate->bounds[2] - box[2]) < 1 && fabsf(plate->bounds[3] - box[3]) < 1) {
            plate->serial = serial;
            return;
        }
    }
    if (stack->count == sizeof stack->plates / sizeof stack->plates[0]) return;
    stack->plates[stack->count++] = (UiNoticePlate){{box[0], box[1], box[2], box[3]}, serial};
}

static inline bool ui_scale_notice_contains(const UiNoticeStack *stack, const float box[4]) {
    for (unsigned i = 0; i < stack->count; i++)
        if (ui_scale_in_plate(box, stack->plates[i].bounds)) return true;
    return false;
}

static inline bool ui_scale_notice_prompt(const UiNoticeStack *stack, const float box[4]) {
    for (unsigned i = 0; i < stack->count; i++) {
        const float *plate = stack->plates[i].bounds;
        if (box[2] >= plate[0] - 16 && box[0] <= plate[2] + 16 &&
            box[3] >= plate[1] - 16 && box[1] <= plate[3] + 48) return true;
    }
    return false;
}

static inline bool ui_scale_recent_notice_badge(const UiNoticeStack *stack, const float box[4], uint64_t serial) {
    for (unsigned i = 0; i < stack->count; i++) {
        const UiNoticePlate *plate = &stack->plates[i];
        if (serial - plate->serial <= 32 && ui_scale_notice_badge(box, plate->bounds)) return true;
    }
    return false;
}

// The Auto-run status icon sits just left of the circular minimap's upper edge.
static inline bool ui_scale_minimap_side_icon(const float box[4], float left, float w, float h) {
    return box[0] >= left - 0.045f * w && box[2] <= left + 0.035f * w &&
           box[1] >= 0.0f && box[3] <= 0.14f * h &&
           box[2] - box[0] <= 0.06f * w && box[3] - box[1] <= 0.10f * h;
}

// The clock and location stay in this right-side band in both map modes.
static inline bool ui_scale_minimap_caption(const float box[4], float w, float h) {
    return box[0] >= 0.80f * w && box[2] <= 1.02f * w &&
           box[1] >= 0.18f * h && box[3] <= 0.34f * h;
}

// The Auto-run sweep can extend past the right edge as it animates.
static inline bool ui_scale_command_sheen(const float box[4], float w, float h) {
    return box[0] >= 0.70f * w && box[2] >= 0.95f * w &&
           box[1] >= 0.30f * h && box[3] <= 0.48f * h &&
           fabsf(box[2] - box[0] - 320) < 1 && fabsf(box[3] - box[1] - 40) < 1;
}

// The collapsed shortcut has a dedicated bottom-right slot. Its label
// width varies with the language and its button texture can be reallocated.
static inline bool ui_scale_story_shortcut_slot(const float box[4], float w, float h) {
    const float width = box[2] - box[0], height = box[3] - box[1];
    return box[0] >= 0.84f * w && box[2] <= 1.02f * w &&
           box[1] >= 0.92f * h && box[3] <= 1.02f * h &&
           width > 0 && height > 0 && height <= 0.08f * h;
}

// The Story Memo pages, arrows, and controls are all within the lower-right panel.
static inline bool ui_scale_story_memo_piece(const float box[4], float w, float h) {
    // The left page arrow extends past the card to x=619 on a 1280-wide frame.
    return box[0] >= 0.48f * w && box[2] <= 1.03f * w &&
           box[1] >= 0.69f * h && box[3] <= 1.02f * h;
}

// The game shrinks square world indicators as the enemy gets farther away.
static inline bool ui_scale_enemy_icon_size(float width, float height, float max) {
    return width > 0 && height > 0 && fabsf(width - height) < 0.5f &&
           fmaxf(width, height) <= max + 0.5f;
}

// The reticle centre follows its marker as a 40 px dot and a 56 px layer.
static inline bool ui_scale_target_center(unsigned *expected, unsigned tw, unsigned th, float bw, float bh) {
    bool match = *expected && tw == *expected && th == tw &&
                 fabsf(bw - tw) < 0.5f && fabsf(bh - th) < 0.5f;
    *expected = match && tw == 40 ? 56 : 0;
    return match;
}

static inline bool ui_scale_arts_indicator_anchor(const float box[4], float w, float h, float *ax, float *ay) {
    float cx = (box[0] + box[2]) * 0.5f;
    float cy = (box[1] + box[3]) * 0.5f;
    if (fabsf(cx - w * 0.5f) > 0.035f * w || cy < 0.69f * h || cy > 0.82f * h) return false;
    *ax = w * 0.5f;
    *ay = h;
    return true;
}

// both axes of a HUD box. Over the middle of the width and at the top or bottom edge (a banner, the arts palette, a
// subtitle): centred across. A box on the left or right edge goes to a corner: down the height it hugs the top or the
// bottom edge it is near, else the half its top is in - the hints under the minimap, the party list, the "Location"
// popup belong to the top corner whether or not they joined the minimap's group (in place, they jumped as the area
// name came and went). inx / iny: the anchor is the box's own centre.
static inline void ui_scale_hud_anchor(const float b[4], float w, float h, float *ax, float *ay, bool *inx, bool *iny) {
    *ax = ui_scale_anchor_x(b[0], b[2], w);
    *ay = ui_scale_anchor_y(b[1], b[3], h);
    if ((b[1] < h * UI_SCALE_EDGE || b[3] > h * (1 - UI_SCALE_EDGE)) && b[0] < w * 0.5f && b[2] > w * 0.5f) *ax = w * 0.5f;
    if ((*ax == 0 || *ax == w) && *ay != 0 && *ay != h) *ay = b[1] < h * 0.5f ? 0 : h;
    *inx = *ax != 0 && *ax != w && *ax != w * 0.5f;
    *iny = *ay != 0 && *ay != h && *ay != h * 0.5f;
}

// box: the element in guest pixels (x0, y0, x1, y1; y down) on a w x h frame.
// true when the box covers the whole frame (a full-screen tint, fade or vignette).
static inline bool ui_scale_is_full_frame(const float box[4], float w, float h) {
    return box[2] - box[0] >= 0.9f * w && box[3] - box[1] >= 0.9f * h;
}
// false: leave the draw alone (it covers the frame: a full-screen tint, fade or vignette must keep covering it)
static inline bool ui_scale_anchor(const float box[4], float w, float h, float *ax, float *ay) {
    if (ui_scale_is_full_frame(box, w, h)) return false;
    bool inx, iny;
    ui_scale_hud_anchor(box, w, h, ax, ay, &inx, &iny);
    return true;
}

// The element's box from its clip-space transform: m = cb3 floats 0..7 (a b _ tx c d _ ty), the local corners
// lx0..lx1 / ly0..ly1 (or a single point: lx0 == lx1, ly0 == ly1), the draw's guest viewport vp (x, y, w, h).
// false when m does not look like a 2D transform (another shader layout: the draw is not scaled).
static inline bool ui_scale_box(const float m[8], float lx0, float ly0, float lx1, float ly1, const float vp[4], float box[4]) {
    if (m[2] != 0 || m[6] != 0) return false;
    for (int i = 0; i < 8; i++) if (!isfinite(m[i])) return false;
    if (fabsf(m[3]) > 4 || fabsf(m[7]) > 4) return false;
    float cx0 = 1e30f, cy0 = 1e30f, cx1 = -1e30f, cy1 = -1e30f;
    for (int k = 0; k < 4; k++) {
        float lx = (k & 1) ? lx1 : lx0, ly = (k & 2) ? ly1 : ly0;
        float x = m[0] * lx + m[1] * ly + m[3], y = m[4] * lx + m[5] * ly + m[7];
        cx0 = fminf(cx0, x); cx1 = fmaxf(cx1, x); cy0 = fminf(cy0, y); cy1 = fmaxf(cy1, y);
    }
    // clip (y up) -> guest pixels (y down)
    box[0] = vp[0] + (cx0 + 1) * 0.5f * vp[2];
    box[2] = vp[0] + (cx1 + 1) * 0.5f * vp[2];
    box[1] = vp[1] + (1 - cy1) * 0.5f * vp[3];
    box[3] = vp[1] + (1 - cy0) * 0.5f * vp[3];
    return true;
}

// The layout text shaders transform their unit quad before applying each glyph rectangle.
static inline void ui_scale_glyph_quad(const float *m, float x[2], float y[2]) {
    x[0] = m[2] + m[3] + fminf(0, m[0]) + fminf(0, m[1]);
    x[1] = m[2] + m[3] + fmaxf(0, m[0]) + fmaxf(0, m[1]);
    y[0] = m[6] + m[7] + fminf(0, m[4]) + fminf(0, m[5]);
    y[1] = m[6] + m[7] + fmaxf(0, m[4]) + fmaxf(0, m[5]);
}

// Pieces of one HUD component (the minimap and its icons, a hint list, a dialogue box and its text) must share one
// anchor, or a component on a zone boundary falls apart. The game draws a component's pieces one after another, so
// a draw whose box touches the current group's box (grown by a margin) joins the group and uses its anchor; any
// other draw starts a new group, anchored from its own box. The caller resets the group per frame and target.
static inline bool ui_scale_in_band_(const float b[4], float w, float h) {  // (touches the frame's edge band)
    return b[0] < w * UI_SCALE_EDGE || b[2] > w * (1 - UI_SCALE_EDGE) || b[1] < h * UI_SCALE_EDGE || b[3] > h * (1 - UI_SCALE_EDGE);
}
// Only the HUD on the frame's edges is scaled: a group that touches the edge band (the minimap and the hints, the party
// list, the arts palette, the enemy's bar, "Story"). What sits away from the edges keeps the game's size: popups and
// dialogue boxes, the area banner, markers over people and enemies, the reticle - scaled piece by piece they came apart
// (a panel and its text with different anchors) and moved off what they mark. A group that crosses the middle of the
// width and covers half the height or more is a window (a menu) and is not scaled either.
// (of the height: on the bottom edge, a group reaching no higher than UI_SCALE_STACK_TOP is a window only with a piece
// UI_SCALE_WINDOW_PIECE tall - ui_scale_frame_begin_dt)
#define UI_SCALE_WINDOW_PIECE 0.5f
#define UI_SCALE_STACK_TOP 0.3f
static inline bool ui_scale_window_(const float b[4], float w, float h) {
    return b[0] < w * 0.5f && b[2] > w * 0.5f && b[3] - b[1] >= h * 0.5f;
}
static inline bool ui_scale_hud_group_(const float b[4], float w, float h) {
    return ui_scale_in_band_(b, w, h) && !ui_scale_window_(b, w, h);
}
typedef struct {
    bool valid;
    bool scaled;   // a HUD group on the frame's edge (ui_scale_hud_group_)
    float box[4];  // the union of the group's boxes (guest pixels)
    float ax, ay;  // its anchor
} UiScaleGroup;

static inline bool ui_scale_group_anchor(UiScaleGroup *g, const float box[4], float w, float h, float *ax, float *ay) {
    if (ui_scale_is_full_frame(box, w, h)) return false;  // (full frame: not scaled, no group)
    // (32 px of the 1280x720 frame between pieces in the edge band, else 12: as ui_scale_frame_begin)
    bool band = ui_scale_in_band_(box, w, h) && g->valid && ui_scale_in_band_(g->box, w, h);
    float m = band ? h * 0.045f : h * 0.017f;
    if (g->valid && box[0] <= g->box[2] + m && box[2] >= g->box[0] - m && box[1] <= g->box[3] + m && box[3] >= g->box[1] - m) {
        g->box[0] = fminf(g->box[0], box[0]); g->box[1] = fminf(g->box[1], box[1]);
        g->box[2] = fmaxf(g->box[2], box[2]); g->box[3] = fmaxf(g->box[3], box[3]);
        bool now_scaled = ui_scale_hud_group_(g->box, w, h);
        if (!g->scaled && now_scaled) {
            if (ui_scale_anchor(g->box, w, h, &g->ax, &g->ay)) g->scaled = true;
        } else if (g->scaled && !now_scaled) {
            g->scaled = false;
        }
    } else {
        if (!ui_scale_anchor(box, w, h, &g->ax, &g->ay)) return false;
        g->valid = true;
        g->scaled = ui_scale_hud_group_(box, w, h);
        for (int i = 0; i < 4; i++) g->box[i] = box[i];
    }
    *ax = g->ax; *ay = g->ay;
    return g->scaled;
}

// Order-free groups, kept steady from frame to frame. The boxes of a whole frame are grouped and the next frame's draws
// find their box among them (the HUD barely moves between frames) and use that group's anchor; a draw with no match (an
// element that just appeared) takes the anchor of a still element it lies in, else the in-order chaining above.
//  - Markers in the world (the target reticle, name plates, speech bubbles over people, damage numbers) move with the
//    camera: an element away from the frame's edges that kept moving without changing size (UI_SCALE_MOVES of 6
//    frames, not with a HUD element beside it: a palette slot shaking as its art fires, a panel sliding) is one for as
//    long as it stays there (near an edge it is the HUD's: pieces slide in there, markers seldom go). A marker is never
//    scaled (unless it lies in a HUD element: an icon in a panel) and never joins the HUD's groups: markers came and went
//    from them and swung their anchors (the battle HUD, the reticle and the bubbles shook).
//  - The rest groups within the margin, transitively; only a group on the frame's edge is scaled (ui_scale_hud_group_).
//    An element changes an established anchor, or whether it is scaled, only once its group has disagreed for
//    UI_SCALE_SETTLE frames: an element that joins a group for a frame or two no longer moves it.
//  - An effect (ui_scale_is_fx_) - one draw the size of a window on its own that is not still, or was shown less than
//    UI_SCALE_SETTLE ago: a ring zooming in at a battle's start, the glow it leaves for a moment - joins no group.
//    Grouped, it made the HUD it passed over one "window" for its length, and that HUD dropped its edge anchor
//    (16:10: the battle's bottom row and the arts palette jumped up by the band and back).
//  - A still element (or one that just appeared) whose edge anchor (top or bottom) its group stops agreeing with keeps
//    it for UI_SCALE_EDGE_HOLD, even when young: whatever passes over the HUD for a moment must not move it.
// The holds are game time, counted in frames of 30 fps (ui_scale_frame_begin_dt; exec.c passes 1000 / the FPS option
// per frame): the game runs its UI at that rate (60, 120), and counted in frames they were 2-4 times shorter there - a
// glow that outlasted them moved the HUD.
#define UI_SCALE_MAX_ITEMS 768
#define UI_SCALE_SETTLE 12     // (30 fps frames: 400 ms)
#define UI_SCALE_EDGE_HOLD 45  // (30 fps frames: 1.5 s)
#define UI_SCALE_FLAT_SET 2    // (30 fps frames: a piece shown as is, or on its edge, this long keeps that against the other kind)
#define UI_SCALE_FRAME_MS (1000.0f / 30.0f)
#define UI_SCALE_MOVES 3  // (moves in the last 6 frames of 30 fps that make a marker)
// an effect: a box that is a window on its own (across the middle, half the height or more), not still or just shown
static inline bool ui_scale_is_fx_(const float b[4], bool still, bool young, float w, float h) {
    return (!still || young) && b[0] < w * 0.5f && b[2] > w * 0.5f && b[3] - b[1] >= h * 0.5f;
}
// A banner over the arts palette: a wide piece across the middle of the width in the lower half, above the bottom edge
// band (the battle's "Chance" popup, 392..762 x 445..517 of 1280x720, about 40 px over the palette's slots). It belongs
// to the bottom HUD below it (ui_scale_stacked_) and is never a marker: it slides in by a few pixels, which made it one,
// and it was 40 px over the palette, more than a piece away from the edges may be from its group - drawn at its 16:9
// place for its first frame, and whenever sparks around it made the bottom group a "window" (16:10: it jumped up by
// the band and back, many times a fight). XCDE_UI_EDGE_LOG traces.
static inline bool ui_scale_banner_(const float b[4], float w, float h) {
    return b[0] < w * 0.5f && b[2] > w * 0.5f && b[2] - b[0] >= w * 0.2f && b[1] >= h * 0.5f && b[3] <= h * (1 - UI_SCALE_EDGE);
}
// one box a banner, the other a piece on the bottom edge band under it (overlapping across, at most 47 px of 720 below)
static inline bool ui_scale_stacked_(const float *a, const float *b, float w, float h) {
    if (!ui_scale_banner_(a, w, h)) { const float *t = a; a = b; b = t; }
    if (!ui_scale_banner_(a, w, h) || !(b[3] > h * (1 - UI_SCALE_EDGE))) return false;
    return a[0] < b[2] && a[2] > b[0] && a[1] < b[1] && b[1] - a[3] <= h * 0.065f;
}
typedef struct {
    float box[4];
    int match;       // the last frame's element it continues (-1: new)
    bool still;      // the same box as that one
    bool fx;         // an effect (ui_scale_is_fx_): in no group, not scaled
    bool world;      // a marker in the world (it or an element it continues kept moving without changing size)
    bool layer;      // drawn in the world layer (before the frame's HUD: UiScaleFrame.hud_seen)
    bool layer_on;   // ...and left as drawn for it (the last frame had a world layer)
    bool was_world;  // (the element it continues was one)
    uint32_t moves;  // its moves over the last frames (bit 0: this one)
    float dx, dy;    // its move since the last frame
    float org[2];    // its centre when it appeared (a marker travels from there; a wobbling badge stays)
    bool scaled;     // this frame's decision (for later draws in the same frame)
    float ax, ay;
} UiScaleItem;
typedef struct {
    float box[4];
    float ax, ay;    // the anchor its successor uses
    bool inx, iny;   // that anchor is the element's group centre (it follows a moving element)
    bool scaled;     // its group is scaled (the HUD on the frame's edges)
    bool world;
    bool fx;         // an effect (ui_scale_is_fx_)
    bool layer;      // (UiScaleItem.layer)
    uint32_t moves;
    float edge_hold; // how long its edge anchor has been held against its group (UI_SCALE_EDGE_HOLD)
    float cx, cy;    // the group's anchor when it differs from the one held, and for how long it has
    float settle;
    float age;       // how long the anchor has been in use (a young one - an element just shown - is not held)
    float life;      // how long the element has been shown
    float gb[4];     // its group's box (diagnostics: XCDE_UI_EDGE_LOG)
    bool edge_life;  // drawn on the top or bottom edge (edge_ay) every frame since it appeared
    bool flat_life;  // drawn as is (not scaled) every frame since it appeared
    float org[2];    // (UiScaleItem.org)
    float edge_ay;
    float edge_t;    // how long it has been on that edge without a break
} UiScalePrev;      // (times in 30 fps frames)
// A HUD piece established on the top or bottom edge that is gone (UiScaleFrame.ghost): a new piece at exactly its box
// is that piece shown again and starts on that edge. The arts palette is hidden and shown again (a battle's end and
// the next one, menus, a talent art): its slots right of the centre are drawn before any piece they go with, and were
// drawn at their 16:9 place for that first frame (16:10: a flash, then on the edge).
#define UI_SCALE_GHOSTS 256  // (the slots' rings shake: many boxes each)
typedef struct { float box[4]; float ax, ay; uint32_t stamp; } UiScaleGhost;
// A top-level UI object of the game (cmdbuf.c record_draw: the object its draw hangs off, and whether it is a 2D screen
// layout). Its pieces move as one: its edge is decided per frame from all of them, and changes only after the new one
// has held for UI_SCALE_SETTLE. Never moved: a world object (enemy icons, "!" bubbles, damage numbers), an object drawn
// before the HUD's first object - the game draws the world's things first, the target reticle among them, then the HUD
// from the minimap on (UiScaleFrame.boundary) - and one that first appeared away from the edge band.
// Nor a menu's panel (UiScaleObj.panel): an object with a piece UI_SCALE_OBJ_PANEL of the height or taller. A menu is
// drawn through these HUD rules until its blurred backdrop turns the menu rules on, a few frames in: the Area Map's left
// panel (one piece, 580 of 720 px, its header bar in the top band) went to the top corner as a side box for those frames
// and then dropped 40 px to its 16:9 place (16:10, the user's screenshots). HUD objects stay far smaller: the minimap
// 226 px, a badge's glow over the arts palette 315.
#define UI_SCALE_OBJ_PANEL 0.6f
#define UI_SCALE_OBJECTS 128
typedef struct {
    uint64_t id;
    bool screen;          // a 2D screen layout (else a world object)
    float cur[4], curh;   // this frame's box and tallest piece so far
    bool cur_any;
    float first[4];       // this frame's first piece (the object's own frame, panel or icon)
    bool first_any;
    float last[4], lasth; // the last frame's
    bool last_any;
    float pfirst[4];      // the last frame's first piece
    float travel;         // how far the first piece has moved (same size) since it was seen (diagnostics)
    float mtime;          // how long it has been moving
    bool moved;           // moving longer than a panel sliding in (UI_SCALE_OBJ_MOVING): it follows something
    bool panel;           // has drawn a piece UI_SCALE_OBJ_PANEL tall: a menu's panel, left as drawn from then on
    float still;          // how long its first piece has not moved (UI_SCALE_OBJ_CALM: moved / mtime clear)
    float flat;           // how long it has drawn no piece UI_SCALE_OBJ_PANEL tall (UI_SCALE_OBJ_CALM: panel clears)
    float hbox[4];        // its box when it last sat still (UI_SCALE_OBJ_MOVING) on an edge: back in it, moved / panel end
    bool home_any;
    float etime;          // how long it has held its edge (UI_SCALE_OBJ_HELD: it keeps it when it grows)
    bool layer;          // drawn before the HUD's first object this frame: the world's, left as drawn
    int seq;              // the order of its first draw this frame
    float top_age;        // how long it has been on the top edge (the boundary is the oldest there)
    bool seq_first;       // (its first draw in its first frame: the provisional edge is taken there)
    float dbox[4];        // its box when its edge was decided: a still object keeps it (a popup half way down a side)
    bool eligible;        // first seen touching the edge band
    bool decided;
    int8_t edge;          // 0 none, 1 bottom, 2 top (what its pieces are drawn with)
    int8_t logged;        // (the edge last reported: XCDE_UI_EDGE_LOG)
    float ax;             // its anchor across (a corner or the centre)
    float pend;           // how long the new edge has disagreed
    float idle;           // how long it has not been drawn
    float age;            // how long it has been drawn without a gap (ui_scale_hud_object_held)
} UiScaleObj;
typedef struct {
    UiScaleItem cur[UI_SCALE_MAX_ITEMS];  // this frame's elements so far
    int ncur;
    UiScalePrev prev[UI_SCALE_MAX_ITEMS]; // the last frame's
    int nprev;
    UiScaleGroup chain;
    bool world_panel;
    float world_panel_box[4];
    bool bubble;     // the draws since a speech bubble's panel (ui_scale_frame_anchor) are the bubble's
    float bx, by;    // that panel's point
    bool dlg;        // GitHub #241: a non-cutscene bottom dialogue speaker bar was seen this frame
    bool footer, footer_prev; // A full-width bottom footer was drawn this frame or last frame.
    bool arts, arts_prev; // The Arts palette was identified this frame or last frame.
    bool dlg_prev;   // ...or last frame (the "A" icon and dialogue text draw before the bar)
    bool menu;       // a menu's draws (ui_scale_menu_group_): set once by the caller, its own frame state
    float u;         // the last frame's length in frames of 30 fps (0: 1)
    bool hud_seen, hud_seen_prev;  // this / the last frame drew a HUD piece established on its edge (the world layer ends)
    UiScaleGhost ghost[UI_SCALE_GHOSTS];  // (HUD only) the last pieces gone while established on an edge
    int nghost;
    uint32_t gclock;
    UiScaleObj obj[UI_SCALE_OBJECTS];     // (HUD only) the game's UI objects (ui_scale_object_anchor)
    int nobj;
    uint64_t boundary;  // the HUD's first object last frame (the minimap): the objects drawn before it are the world's
    bool hud_started;   // ...drawn this frame
    int objseq;
} UiScaleFrame;

// GitHub #241: non-cutscene gameplay dialogue lays out its speaker name (y ~491..543), speaker name bar (y ~535..574,
// 426x39 px), Line 1 (y ~563..612), Line 2 (y ~563..661) and "A" button (y ~657..715) across the bottom of the 1280x720
// frame. Line 1 sits above the 10% bottom edge band (y > 648), so the dialogue stayed at 100% for 1-2 s until Line 2
// wrapped into the band and then shrank to (w/2, h). Detecting the speaker bar anchors the whole dialogue at (w/2, h)
// from its very first frame.
// Menus on frames taller than 16:9 (16:10): a menu is a whole-screen layout - its panels cross the middle and span the
// height, a "window" to the HUD rules - with a title bar at the top left, the L / R character switch at the top right
// and a button bar across the bottom. Only a group lying within the top or bottom band (UI_SCALE_MENU_TOP / _BOTTOM) moves
// to that edge; a group reaching out of it (a panel, a list, the stat tabs under the switch) stays. A menu's pieces
// group by lying mostly inside one another (ui_scale_inside_: text and icons in a bar, rows in a panel) or side by side
// in a row (ui_scale_side_: the "L" icon beside the switch's portraits, whose element reaches to 178 - the "L" moved
// alone and the switch came apart), never by being stacked: the panels touch the bars over and under them (the stats
// panel ends at 682, the button bar starts at 680; the title bar meets the first panel), and grouped by nearness
// nothing moved. A new piece inside nothing decides alone, unless a piece beside it reaches out of the band. A piece
// spanning the whole height (the layer behind the main menu, its left half's dark panel), or the whole width and
// reaching out of the band (a quest screen's lower panel, 0..1290 x 338..720), is a backdrop (ui_scale_backdrop_): in
// no group, not moved - the button bar and the description line lie inside them. Grouped, the bar was that panel's,
// held at the edge for UI_SCALE_EDGE_HOLD and then dropped to its 16:9 place (the user's log: a jump 1.5 s in).
// (Measured at 1280x800 in the main menu's screens, the System menu and the Load list, menu_all / load_a.)
#define UI_SCALE_MENU_TOP 0.13f     // (94 px of 720: the title bar reaches 82, its icon's glow 87; the stat tabs 105)
#define UI_SCALE_MENU_BOTTOM 0.11f  // (641 px: the description line over the button bar starts at 648)
static inline bool ui_scale_menu_group_(const float b[4], float w, float h) {
    (void)w;
    return b[3] <= h * UI_SCALE_MENU_TOP || b[1] >= h * (1 - UI_SCALE_MENU_BOTTOM);
}
// The HUD's backdrop: one piece that is a window on its own (across the middle, half the height or more - the title
// screen's logo, 184..1096 x -1..463) joins no group either. Linked by nearness it chained its menu (New Game ...,
// Event Theatre, Extra Story) and the corners (the version, the copyright) into one "window": shown on the edges for
// their first frames, then held there 1.5 s and dropped to their 16:9 place (16:10: everything jumped back at once).
static inline bool ui_scale_backdrop_(const UiScaleFrame *f, const float b[4], float w, float h) {
    if (!f->menu) return b[0] < w * 0.5f && b[2] > w * 0.5f && b[3] - b[1] >= h * 0.5f;
    if (b[1] < h * UI_SCALE_EDGE && b[3] > h * (1 - UI_SCALE_EDGE)) return true;
    return b[0] < w * UI_SCALE_EDGE && b[2] > w * (1 - UI_SCALE_EDGE) && !ui_scale_menu_group_(b, w, h);
}
// A UI piece (menu or HUD rules) spanning the frame's height edge to edge (the layer behind the main menu, 0..1356 x -15..720, its dark
// right side; the left half's panel, -68..640 x 0..720; a full-screen tint) is stretched to the window's height on a
// taller frame (16:10): drawn in the 16:9 box, its shade stopped 40 px short of the window's top (the user's
// screenshot, 1280x800); by the HUD's rules too - a menu's first frames, before its backdrop, are drawn by them
// (the layer jumped ~0.5 s into the main menu). No HUD element spans the height so. Not a piece reaching far past the frame (the Area Map's map, -198..1053): its icons are
// drawn over it at their 16:9 places.
#define UI_SCALE_FILL_SLACK 0.05f
static inline bool ui_scale_fills_height(const float b[4], float h) {
    return b[1] <= h * 0.01f && b[1] >= -h * UI_SCALE_FILL_SLACK && b[3] >= h * 0.99f && b[3] <= h * (1 + UI_SCALE_FILL_SLACK);
}
static inline bool ui_scale_group_ok_(const UiScaleFrame *f, const float b[4], float w, float h) {
    return f->menu ? ui_scale_menu_group_(b, w, h) : ui_scale_hud_group_(b, w, h);
}
static inline bool ui_scale_is_dlg_bar_(const float b[4], float w, float h) {
    float bw = b[2] - b[0], bh = b[3] - b[1];
    return b[1] >= 0.72f * h && b[1] <= 0.77f * h && b[3] >= 0.77f * h && b[3] <= 0.82f * h &&
           bw >= 0.25f * w && bw <= 0.45f * w && bh >= 0.03f * h && bh <= 0.08f * h;
}
static inline bool ui_scale_in_dlg_(const float b[4], float w, float h) {
    return b[1] >= 0.65f * h && b[3] <= h + 0.02f * h && b[0] < 0.88f * w;
}

// GitHub #153: the area a speech bubble's pieces lie in, from its panel's point (the panel is drawn at its top-left
// corner, a bit left of it: the line text, the name and its bar, the tail, an icon past the right end). Measured at
// 1280x720 (XCDE_UI_SCALE_TRACE): line text from +80 / +34, the tail to +106 down, a shop icon to +542 across.
static inline bool ui_scale_in_bubble_(const float b[4], float px, float py, float w, float h) {
    return b[0] >= px - 0.04f * w && b[2] <= px + 0.5f * w && b[1] >= py - 0.08f * h && b[3] <= py + 0.3f * h;
}

static inline int ui_scale_find_(int *p, int i) { while (p[i] != i) i = p[i] = p[p[i]]; return i; }
static inline bool ui_scale_near_(const float *a, const float *b, float m) {
    return a[0] <= b[2] + m && a[2] >= b[0] - m && a[1] <= b[3] + m && a[3] >= b[1] - m;
}
static inline float ui_scale_overlap_(const float *a, const float *b) {
    float ox = fminf(a[2], b[2]) - fmaxf(a[0], b[0]), oy = fminf(a[3], b[3]) - fmaxf(a[1], b[1]);
    return ox > 0 && oy > 0 ? ox * oy : 0;
}
static inline bool ui_scale_inside_(const float *a, const float *b) {  // (one mostly inside the other)
    float aa = (a[2] - a[0]) * (a[3] - a[1]), ab = (b[2] - b[0]) * (b[3] - b[1]);
    return ui_scale_overlap_(a, b) >= 0.6f * fminf(aa, ab);
}
// side by side in a row: overlapping down the height by half the smaller one, beside each other across - at most m
// apart, overlapping by 2 px at most (an overlapping piece is no neighbour: the title bar's icon glow lies over it)
static inline bool ui_scale_side_(const float *a, const float *b, float m) {
    float oy = fminf(a[3], b[3]) - fmaxf(a[1], b[1]), hmin = fminf(a[3] - a[1], b[3] - b[1]);
    float gx = fmaxf(a[0], b[0]) - fminf(a[2], b[2]);  // (the gap across; negative: overlapping)
    return hmin > 0 && oy >= 0.5f * hmin && gx <= m && gx >= -2.0f;
}
// one over the other (overlapping across, at most m apart down the height): a "!" badge on the arts palette
static inline bool ui_scale_rests_on_(const float *a, const float *b, float m) {
    float ox = fminf(a[2], b[2]) - fmaxf(a[0], b[0]), gy = fmaxf(a[1], b[1]) - fminf(a[3], b[3]);
    return ox > 0 && gy <= m;
}
static inline bool ui_scale_same_(const float *a, const float *b) {
    return fabsf(a[0] - b[0]) < 0.25f && fabsf(a[1] - b[1]) < 0.25f && fabsf(a[2] - b[2]) < 0.25f && fabsf(a[3] - b[3]) < 0.25f;
}
// how much of a box lies in the frame's edge band (0..1): an object takes an edge only with UI_SCALE_OBJ_BAND of it there
// - the minimap ~40 %, the palette's ~34 %, the hints ~70 %; the ring that follows the targeted enemy, high on the
// screen at a fight's start, 5 % (it grazed the band and rode the top edge for half a second)
#define UI_SCALE_OBJ_BAND 0.2f
static inline float ui_scale_band_frac_(const float b[4], float w, float h) {
    float bw = b[2] - b[0], bh = b[3] - b[1];
    if (!(bw > 0) || !(bh > 0)) return ui_scale_in_band_(b, w, h) ? 1.0f : 0.0f;
    float ex = w * UI_SCALE_EDGE, ey = h * UI_SCALE_EDGE;
    // (the inner part, out of every band: the rest is in one)
    float ix = fmaxf(0, fminf(b[2], w - ex) - fmaxf(b[0], ex)), iy = fmaxf(0, fminf(b[3], h - ey) - fmaxf(b[1], ey));
    return 1.0f - (ix * iy) / (bw * bh);
}
// The objects at a frame's end (u: its length in frames of 30 fps): each one's edge for the next frame.
#define UI_SCALE_OBJ_MOVING 15.0f  // (30 fps frames, 0.5 s: moving longer, an object follows something)
#define UI_SCALE_OBJ_IDLE 900.0f   // (30 fps frames, 30 s: an object not drawn that long is forgotten)
// moved ends once the object has been still for UI_SCALE_OBJ_CALM, panel in the first frame it draws no tall piece, and
// its edge is then decided again at once. Pressing L3 enlarges the minimap in its own object (a tall, scrolling map): it
// became a panel / a mover and stayed at its 16:9 place for good after shrinking back (16:10, the user's report); then,
// with the flag held 1 s, the time under the minimap (that object's only piece once the map shrank) sat at its 16:9
// place for that second and jumped (the user's XCDE_UI_EDGE_LOG). The ring that follows the target moves all the time
// it is shown, a menu's panel draws its tall piece every frame: both keep the flag.
#define UI_SCALE_OBJ_CALM 30.0f    // (30 fps frames, 1 s)
// An object that has held its edge UI_SCALE_OBJ_HELD and then draws a tall piece has grown, not become a menu's panel:
// no panel, no window, no mover while it is so - it keeps its edge and anchor. L3 enlarges the minimap in its own object
// (the frame, the icons, the time under it: 290,-211-1255,736, 684 px of 720, the user's XCDE_UI_EDGE_LOG at 1280x800):
// as a panel it dropped 40 px to its 16:9 place as the map opened (16:10, the user). A menu's panel is a new object
// whose tall piece comes in its first frames (the Area Map's), and stays one.
#define UI_SCALE_OBJ_HELD 30.0f    // (30 fps frames, 1 s)
static inline bool ui_scale_obj_grown_(const UiScaleObj *o, float tallest, float h) {
    return o->decided && o->edge && o->etime >= UI_SCALE_OBJ_HELD && tallest >= h * UI_SCALE_OBJ_PANEL;
}
static inline void ui_scale_objects_frame_(UiScaleFrame *f, float w, float h, float u) {
    // the HUD's first object: on the top edge for 2 s or more, wide, drawn this frame - the first so drawn (the
    // minimap; a reticle drawn before it is in the world layer from its first frame, and is never on an edge)
    uint64_t bound = 0;
    int bseq = 1 << 30;
    // (last frame's, drawn again: stays - the minimap enlarged by L3 left the top edge for a while, the party list
    // drawn after it took over, and the minimap, now before the boundary, was the world's for good)
    for (int i = 0; f->boundary && i < f->nobj; i++) {
        const UiScaleObj *o = &f->obj[i];
        if (o->id == f->boundary && o->cur_any && o->screen && !o->layer) { bound = o->id; bseq = -1; }
    }
    for (int i = 0; bseq >= 0 && i < f->nobj; i++) {
        const UiScaleObj *o = &f->obj[i];
        if (o->cur_any && o->screen && !o->layer && o->decided && o->edge == 2 && o->cur[1] < h * UI_SCALE_EDGE &&
            o->cur[2] - o->cur[0] >= w * 0.1f && o->top_age >= UI_SCALE_EDGE_HOLD * 4.0f / 3.0f && o->seq < bseq) {
            bound = o->id;
            bseq = o->seq;
        }
    }
    f->boundary = bound;
    f->hud_started = false;
    f->objseq = 0;
    for (int i = 0; i < f->nobj; i++) {
        UiScaleObj *o = &f->obj[i];
        if (!o->cur_any) {  // (not drawn: keeps what it had, to come back with it)
            o->idle += u;
            if (o->idle > UI_SCALE_OBJ_MOVING) o->age = 0;
            if (o->idle > UI_SCALE_OBJ_IDLE) f->obj[i--] = f->obj[--f->nobj];
            continue;
        }
        o->idle = 0;
        o->age += u;
        // the first piece: the same size as last frame's and moved -> how far (a panel sliding in moves a little, the
        // reticle over its enemy all the time)
        bool moving = false;
        bool grown = ui_scale_obj_grown_(o, o->curh, h);
        if (o->last_any && o->first_any && !grown) {
            const float *a = o->pfirst, *b = o->first;
            if (fabsf((a[2] - a[0]) - (b[2] - b[0])) < 0.5f && fabsf((a[3] - a[1]) - (b[3] - b[1])) < 0.5f) {
                float d = fabsf(0.5f * (a[0] + a[2] - b[0] - b[2])) + fabsf(0.5f * (a[1] + a[3] - b[1] - b[3]));
                o->travel += d;
                if (d > 0.05f) { o->mtime += u; moving = true; }
            }
        }
        // (moving for longer than a panel sliding in: the party list slides in for 6 frames at 120 fps, a ring drawn
        // with the HUD follows the targeted enemy for as long as it is shown)
        if (o->mtime > UI_SCALE_OBJ_MOVING) o->moved = true;
        // (still / without a tall piece for UI_SCALE_OBJ_CALM: the flag ends, the edge is decided again below)
        bool recover = false;
        o->still = moving ? 0 : o->still + u;
        if (o->still >= UI_SCALE_OBJ_CALM) {
            o->mtime = 0;
            if (o->moved) { o->moved = false; recover = true; }
        }
        o->flat = o->curh >= h * UI_SCALE_OBJ_PANEL ? 0 : o->flat + u;
        if (o->panel && o->flat > 0) { o->panel = false; recover = !o->moved; }
        // (back in the box it last sat still in on an edge, not moving, with no tall piece: both flags end now. The
        // minimap shrinking back after L3 sat at its 16:9 place for UI_SCALE_OBJ_CALM, then jumped: the user)
        if (o->home_any && (o->moved || o->panel) && !moving && o->curh < h * UI_SCALE_OBJ_PANEL) {
            bool home = true;
            for (int k = 0; k < 4; k++) home &= fabsf(o->cur[k] - o->hbox[k]) <= h * (8.0f / 720);
            if (home) { o->moved = o->panel = false; o->mtime = 0; recover = true; }
        }
        if (o->decided && o->edge && !o->moved && !o->panel && o->still >= UI_SCALE_OBJ_MOVING) {
            for (int k = 0; k < 4; k++) o->hbox[k] = o->cur[k];
            o->home_any = true;
        }
        if (!o->last_any && !o->decided) o->eligible = ui_scale_band_frac_(o->cur, w, h) >= UI_SCALE_OBJ_BAND;
        for (int k = 0; k < 4; k++) { o->last[k] = o->cur[k]; o->pfirst[k] = o->first[k]; }
        o->lasth = o->curh; o->last_any = true;
        // its edge now: a screen object, still, that started at the edges, whose box is HUD on an edge - not a window,
        // unless only stacked pieces make it one (the arts palette with a badge's glow over it)
        int8_t want = 0;
        float ax = w * 0.5f, ay = h * 0.5f;
        bool inx, iny;
        int8_t e0 = o->edge;
        if (grown) { want = o->edge; ax = o->ax; }  // (grown: as it was)
        else if (o->screen && !o->layer && !o->moved && !o->panel && o->eligible) {
            ui_scale_hud_anchor(o->last, w, h, &ax, &ay, &inx, &iny);
            bool window = ui_scale_window_(o->last, w, h) && o->lasth >= h * UI_SCALE_WINDOW_PIECE;
            if (!window && ui_scale_in_band_(o->last, w, h)) want = ay == 0 ? 2 : ay == h ? 1 : 0;
        }
        // (a box that has not changed keeps its edge: a popup across the middle of a side has one corner by its first
        // piece and the other by all of them - drawn with both in its first frame)
        bool changed = false;
        for (int k = 0; k < 4; k++) changed |= fabsf(o->last[k] - o->dbox[k]) > h * (8.0f / 720);
        if (!o->decided) {  // (its first frame: what it was drawn with, unless that was nothing)
            if (!o->edge) o->edge = want;
            o->pend = 0; o->decided = true;
            for (int k = 0; k < 4; k++) o->dbox[k] = o->last[k];
        } else if (o->moved || o->panel) { o->edge = 0; o->pend = 0; }
        else if (recover) {  // (as on its first frame: its box now is the one it keeps)
            o->edge = want; o->pend = 0;
            for (int k = 0; k < 4; k++) o->dbox[k] = o->last[k];
        }
        else if (!changed) o->pend = 0;
        else if (want != o->edge) {
            o->pend += u;
            if (o->pend >= UI_SCALE_SETTLE) {
                o->edge = want; o->pend = 0;
                for (int k = 0; k < 4; k++) o->dbox[k] = o->last[k];
            }
        } else {
            o->pend = 0;
            for (int k = 0; k < 4; k++) o->dbox[k] = o->last[k];
        }
        if (want == o->edge) o->ax = ax;
        o->etime = o->edge && o->edge == e0 ? o->etime + u : 0;
        o->top_age =o->edge == 2 && !o->layer ? o->top_age + u : 0;
        o->cur_any = o->first_any = false;
        o->curh = 0;
    }
}

// a new frame (or target) begins: group the elements of the one before, which was shown for dt_ms
static inline void ui_scale_frame_begin_dt(UiScaleFrame *f, float w, float h, float dt_ms) {
    // (the frame's length in 30 fps frames: 1 at 30 fps, 0.25 at 120; a hitch counts as at most 4)
    float u = dt_ms > 0 ? fminf(dt_ms / UI_SCALE_FRAME_MS, 4.0f) : 1.0f;
    f->u = u;
    if (!f->menu) ui_scale_objects_frame_(f, w, h, u);
    static int parent[UI_SCALE_MAX_ITEMS], owner[UI_SCALE_MAX_ITEMS];
    static float gb[UI_SCALE_MAX_ITEMS][4];
    static UiScalePrev next[UI_SCALE_MAX_ITEMS];
    int n = f->ncur;
    float m = h * 0.065f;  // (47 px of the 1280x720 frame: the party list's rows are 29 and 37 px apart, the hints sit under the area name)
    const UiScaleItem *it = f->cur;
    // an element that only now counts as a marker but moves with a HUD element beside it (a whole panel sliding) is
    // the HUD's
    static bool wf[UI_SCALE_MAX_ITEMS];
    for (int i = 0; i < n; i++) {
        wf[i] = it[i].world;
        if (!wf[i] || it[i].was_world) continue;
        for (int j = 0; j < n && wf[i]; j++)
            if (!it[j].world && !it[j].still && it[j].match >= 0 && ui_scale_near_(it[i].box, it[j].box, m) &&
                fabsf(it[i].dx - it[j].dx) < 0.5f && fabsf(it[i].dy - it[j].dy) < 0.5f)
                wf[i] = false;
    }
    // ...and one inside a banner (ui_scale_banner_: the "Chance" text, sliding in with its plate) is the banner's
    for (int i = 0; i < n; i++) {
        if (!wf[i]) continue;
        float a = (it[i].box[2] - it[i].box[0]) * (it[i].box[3] - it[i].box[1]);
        for (int j = 0; j < n && wf[i]; j++)
            if (j != i && !it[j].world && ui_scale_banner_(it[j].box, w, h) && ui_scale_overlap_(it[i].box, it[j].box) >= 0.6f * a)
                wf[i] = false;
    }
    // (the world layer - enemy icons and bars, damage numbers, drawn before the HUD: in no group either, but not kept as
    // markers: a HUD piece may take that box later)
    static bool wmot[UI_SCALE_MAX_ITEMS];
    for (int i = 0; i < n; i++) { wmot[i] = wf[i]; wf[i] = wf[i] || it[i].layer_on; }
    for (int i = 0; i < n; i++) parent[i] = i;
    // (the HUD's elements: within the margin when both are in the frame's edge band, else nearly touching - the target
    // reticle is 22 px under the enemy's name bar, and that would pull it to the top when the camera rests)
    static bool band[UI_SCALE_MAX_ITEMS];
    for (int i = 0; i < n; i++) {
        band[i] = ui_scale_in_band_(it[i].box, w, h);
    }
    float m_mid = h * 0.017f;  // (12 px: the arts palette's slots are 8 px apart)
    // Established pieces keep how they were shown: a group with a piece drawn as is since it appeared (for
    // UI_SCALE_FLAT_SET or more, out of the edge band) is never joined to one with a piece on its edge since it
    // appeared, and a group with such a piece is drawn as is. A new piece between the two goes with the pieces drawn as
    // is on the HUD (those links are made first), with the edge's in a menu (a new button in a bar over a panel). The title screen's menu (drawn as is while it fades in, row by row) was pulled to the bottom
    // edge when its last row ("Exit to desktop") appeared 6 px over "Event Theatre", which was already there; a
    // quest screen's panels, shown 1.5 s after its button bar and containing it, pulled the bar off the edge once the
    // edge hold ran out (16:10: both jumped, in play).
    static uint8_t gst[UI_SCALE_MAX_ITEMS];  // (per group root: 1 a piece drawn as is, 2 a piece on its edge)
    for (int i = 0; i < n; i++) {
        const UiScalePrev *p = it[i].match >= 0 && it[i].match < f->nprev ? &f->prev[it[i].match] : NULL;
        gst[i] = 0;
        bool on_band = false;  // (lying over a piece in the edge band: the ring at the arts palette's centre, shown
                               // before the palette, is the palette's)
        for (int j = 0; j < n && !on_band && !f->menu; j++)
            on_band = j != i && band[j] && !wf[j] && !it[j].fx && ui_scale_overlap_(it[i].box, it[j].box) > 0;
        // (a menu's panels reach into the band - the quest screen's, over its button bar - and are no HUD)
        if (p && p->flat_life && p->life >= UI_SCALE_FLAT_SET && (f->menu || (!band[i] && !on_band)) && !wf[i] && !it[i].fx)
            gst[i] |= 1;
        // (or on it for UI_SCALE_SETTLE without a break: the arts palette's slots, once drawn as is for a frame as the
        // palette appeared, were never established on the edge again - an effect drawn as is over the palette then
        // took the slots right of its centre into its group, and they dropped to their 16:9 place under it)
        if (p && (p->edge_life || p->edge_t >= UI_SCALE_SETTLE) && p->life >= UI_SCALE_FLAT_SET && it[i].scaled) gst[i] |= 2;
    }
    // (HUD, pass -1: a new piece lying over a piece established on its edge goes with that one first - the "!" badges
    // over the arts, shown beside an effect drawn as is over the palette, went with the effect: dropped to 16:9)
    for (int pass = f->menu ? 0 : -3; pass < 2; pass++)
        for (int i = 0; i < n; i++)
            for (int j = i + 1; j < n; j++) {
                if (wf[i] || wf[j] || it[i].fx || it[j].fx) continue;
                if (ui_scale_backdrop_(f, it[i].box, w, h) || ui_scale_backdrop_(f, it[j].box, w, h)) continue;
                int a = ui_scale_find_(parent, i), b = ui_scale_find_(parent, j);
                if (a == b) continue;
                if (pass < 0) {  // (a new piece drawn on that edge this frame, above the edge band: one in it - the
                                 // title's Extra Story, over the copyright's plate - goes with the menu drawn as is
                                 // beside it. Run three times: a badge reaches the palette through its glow rings)
                    bool ea = (gst[a] & 2) && !(gst[a] & 1) && !gst[b] && !band[j] && it[j].scaled && it[j].ay == it[i].ay;
                    bool eb = (gst[b] & 2) && !(gst[b] & 1) && !gst[a] && !band[i] && it[i].scaled && it[i].ay == it[j].ay;
                    if (!(ea || eb) || !it[i].scaled || (it[i].ay != 0 && it[i].ay != h) ||
                        !ui_scale_near_(it[i].box, it[j].box, m_mid))
                        continue;
                    if (eb) { int t = a; a = b; b = t; }
                    parent[b] = a; gst[a] |= gst[b];
                    continue;
                }
                if (pass == 0 && ((gst[a] | gst[b]) & (f->menu ? 1 : 2))) continue;
                // (a menu's row - an icon beside its label - is one piece: never kept apart. The quest screen's "Y"
                // took the top edge alone on its first frame while "Categories" beside it stayed, and so for good)
                bool row = f->menu && ui_scale_side_(it[i].box, it[j].box, m_mid);
                if (!row && (((gst[a] & 1) && (gst[b] & 2)) || ((gst[a] & 2) && (gst[b] & 1)))) continue;
                if (f->menu ? !ui_scale_inside_(it[i].box, it[j].box) && !row :
                              !ui_scale_near_(it[i].box, it[j].box, band[i] && band[j] ? m : m_mid) && !ui_scale_stacked_(it[i].box, it[j].box, w, h)) continue;
                parent[b] = a; gst[a] |= gst[b];
            }
    // (and each group's tallest piece: a HUD group on the bottom edge is a window only with a piece as tall as one. The
    // "!" badges over the arts - 160-190 px pieces at 350-550, pulsing, with glow rings up to 315 px tall around them -
    // made the palette's group 363+ px tall, a "window": the badges, their glow and the slots under them dropped to
    // 16:9. Not at the top: there the party list, the enemy's markers and its name bar chain across the frame)
    static float gmh[UI_SCALE_MAX_ITEMS];
    for (int i = 0; i < n; i++) { gb[i][0] = gb[i][1] = 1e30f; gb[i][2] = gb[i][3] = -1e30f; gmh[i] = 0; }
    for (int i = 0; i < n; i++) {
        int g = ui_scale_find_(parent, i);
        gb[g][0] = fminf(gb[g][0], it[i].box[0]); gb[g][1] = fminf(gb[g][1], it[i].box[1]);
        gb[g][2] = fmaxf(gb[g][2], it[i].box[2]); gb[g][3] = fmaxf(gb[g][3], it[i].box[3]);
        gmh[g] = fmaxf(gmh[g], it[i].box[3] - it[i].box[1]);
    }
    // a marker mostly inside a larger element - text in its speech bubble, the reticle's centre in its frame, an icon
    // in a HUD panel - takes that element's anchor (the largest such element)
    for (int i = 0; i < n; i++) {
        owner[i] = ui_scale_find_(parent, i);
        if (!wf[i]) continue;
        float a = (it[i].box[2] - it[i].box[0]) * (it[i].box[3] - it[i].box[1]), best = a;
        for (int j = 0; j < n; j++) {
            float aj = (it[j].box[2] - it[j].box[0]) * (it[j].box[3] - it[j].box[1]);
            if (j == i || aj <= best || ui_scale_overlap_(it[i].box, it[j].box) < 0.6f * a) continue;
            best = aj; owner[i] = ui_scale_find_(parent, j);
        }
    }
    // the groups with a piece in the bottom (1) or top (2) edge band drawn on that edge this frame
    static uint8_t root_edge[UI_SCALE_MAX_ITEMS];
    for (int i = 0; i < n; i++) root_edge[i] = 0;
    for (int i = 0; i < n; i++) {
        if (!it[i].scaled || wf[i] || it[i].fx) continue;
        int g = ui_scale_find_(parent, i);
        if (it[i].ay == h && it[i].box[3] > h * (1 - UI_SCALE_EDGE)) root_edge[g] |= 1;
        if (it[i].ay == 0 && it[i].box[1] < h * UI_SCALE_EDGE) root_edge[g] |= 2;
    }
    for (int i = 0; i < n; i++) {
        int g = owner[i];
        bool inx, iny;
        float ax, ay;
        ui_scale_hud_anchor(gb[g], w, h, &ax, &ay, &inx, &iny);
        bool scaled = !wf[g] && !it[g].fx && ui_scale_group_ok_(f, gb[g], w, h);  // (markers, effects and what is away from the edges: as drawn)
        if (!f->menu && !scaled && !wf[g] && !it[g].fx && gb[g][3] > h * (1 - UI_SCALE_EDGE) &&
            gb[g][1] >= h * UI_SCALE_STACK_TOP && gmh[g] < h * UI_SCALE_WINDOW_PIECE)
            scaled = true;  // (a "window" of pieces stacked on the bottom edge: the HUD's)
        if (it[i].layer_on) scaled = false;
        // (a marker out of the edge band stays as drawn, also lying in a piece of the bottom HUD: damage numbers over
        // a badge's glow went down with the palette and back)
        if (wf[i] && !band[i] && gb[g][3] > h * (1 - UI_SCALE_EDGE)) scaled = false;
        if (gst[g] & 1) scaled = false;  // (a group with pieces established as drawn stays so: the title's menu and the lines shown under it after it)
        if (f->menu && scaled) { ay = gb[g][3] <= h * UI_SCALE_MENU_TOP ? 0 : h; iny = false; }  // (a menu: the edge of its band)
        UiScalePrev *o = &next[i];
        for (int k = 0; k < 4; k++) o->box[k] = it[i].box[k];
        o->inx = inx; o->iny = iny; o->scaled = scaled; o->layer = it[i].layer; o->world = wmot[i]; o->fx = it[i].fx; o->moves = it[i].moves;
        o->ax = ax; o->ay = ay; o->cx = ax; o->cy = ay; o->settle = 0; o->age = 0; o->edge_hold = 0;
        for (int k = 0; k < 4; k++) o->gb[k] = gb[g][k];
        const UiScalePrev *p = it[i].match >= 0 && it[i].match < f->nprev ? &f->prev[it[i].match] : NULL;
        o->life = p ? p->life + u : 0;
        o->org[0] = it[i].org[0]; o->org[1] = it[i].org[1];
        if (p) {
            bool same = p->scaled == scaled && (!scaled || (fabsf(p->ax - ax) <= 0.5f && fabsf(p->ay - ay) <= 0.5f));
            if (same) o->age = p->age + u;
            else if (p->age >= UI_SCALE_SETTLE) {
                // an element keeps an established anchor (or size) until its group has disagreed with it for a while
                // (then takes the latest: a group whose own centre wobbles by a pixel must not hold an old one forever)
                float k = p->settle + u;
                if (k < UI_SCALE_SETTLE) {
                    o->ax = p->ax; o->ay = p->ay; o->inx = p->inx; o->iny = p->iny; o->scaled = p->scaled;
                    o->settle = k; o->age = p->age;
                }
            }
        }
        // the edge hold: the anchor this element was drawn with this frame was the top or bottom edge and the grouping
        // now says otherwise -> keep that edge for up to UI_SCALE_EDGE_HOLD. Held: a piece in that edge's band (moving
        // too: the slot selector sliding along the palette - a marker is never in the band); and a piece above the band
        // that has been on that edge since it appeared, while its group still has a band piece drawn there, unless it
        // moved by 4 px or more (the "!" badges over the arts, the slots as the palette is rebuilt, the "Chance" banner:
        // new pieces, so no settle time, and the group a "window" for a few frames from sparks over them). Not a corner
        // anchor of a piece mid-height on a side, nor the title screen's menu (drawn as is at first, then pulled to the
        // edge for a frame by the hints under it).
        bool used_edge = it[i].scaled && ((it[i].ay == 0 && it[i].box[1] < h * UI_SCALE_EDGE) ||
                                          (it[i].ay == h && it[i].box[3] > h * (1 - UI_SCALE_EDGE)));
        bool on_edge = it[i].scaled && (it[i].ay == 0 || it[i].ay == h);
        // (a piece drawn as is for its first moments only - less than UI_SCALE_FLAT_SET, so not established as drawn -
        // and then on its edge counts as on it since it appeared: a "!" badge drawn as is on its first frame, beside a
        // marker over it, had no edge hold under its glow)
        o->edge_life = on_edge && (!p || (p->edge_life && p->edge_ay == it[i].ay) ||
                                   (p->flat_life && p->life < UI_SCALE_FLAT_SET));
        o->flat_life = !it[i].scaled && (!p || p->flat_life);
        o->edge_t = on_edge && p && p->edge_ay == it[i].ay ? p->edge_t + u : 0;
        o->edge_ay = it[i].ay;
        bool small = fabsf(it[i].dx) < 4.0f && fabsf(it[i].dy) < 4.0f;
        // (or for UI_SCALE_SETTLE without a break: the ring at the palette's centre, shown all battle long)
        bool kept = !used_edge && on_edge && (!p || p->edge_life || p->edge_t >= UI_SCALE_SETTLE) && (root_edge[ui_scale_find_(parent, i)] & (it[i].ay == h ? 1 : 2)) &&
                    (it[i].still || it[i].match < 0 || small);
        bool agrees = o->scaled && o->ay == it[i].ay;  // (the same edge: a new anchor across it is taken at once)
        // (in a group with pieces established as drawn too, for a piece on the edge since it appeared: "!" badges over
        // the palette, with an enemy's markers standing still just above them, dropped to 16:9 each time a glow linked
        // them to the markers)
        bool held_flat = (gst[ui_scale_find_(parent, i)] & 1) && !(kept && p && p->edge_life && !band[i]);
        if ((used_edge || kept) && !agrees && !wf[i] && !it[i].fx && !held_flat) {
            float k = (p ? p->edge_hold : 0) + u;
            if (k <= UI_SCALE_EDGE_HOLD) {
                o->ax = it[i].ax; o->ay = it[i].ay; o->inx = o->iny = false; o->scaled = true;
                o->edge_hold = k;
            }
        }
    }
    if (!f->menu) {  // the ghosts (UiScaleGhost): a piece shown again is no ghost; a piece gone while on its edge is one
        static bool cont[UI_SCALE_MAX_ITEMS];
        for (int k = 0; k < f->nprev; k++) cont[k] = false;
        for (int i = 0; i < n; i++) {
            if (it[i].match >= 0 && it[i].match < f->nprev) cont[it[i].match] = true;
            for (int g = 0; it[i].match < 0 && g < f->nghost; g++)  // (shown again: new this frame)
                if (ui_scale_same_(it[i].box, f->ghost[g].box)) f->ghost[g--] = f->ghost[--f->nghost];
        }
        f->gclock++;
        for (int k = 0; k < f->nprev; k++) {
            const UiScalePrev *q = &f->prev[k];
            // (not a piece in the edge band: on its edge from its first frame anyway - the minimap's icons, coming and
            // going all the time, pushed the palette's slots out)
            if (cont[k] || !q->scaled || q->world || q->fx || q->edge_t < UI_SCALE_SETTLE || q->ay != q->edge_ay ||
                (q->ay != 0 && q->ay != h) || ui_scale_in_band_(q->box, w, h))
                continue;
            int g = 0;
            while (g < f->nghost && !ui_scale_same_(q->box, f->ghost[g].box)) g++;
            if (g == f->nghost) {
                if (f->nghost < UI_SCALE_GHOSTS) f->nghost++;
                else for (int o = g = 0; o < f->nghost; o++) if (f->ghost[o].stamp < f->ghost[g].stamp) g = o;
            }
            UiScaleGhost *gh = &f->ghost[g];
            for (int c = 0; c < 4; c++) gh->box[c] = q->box[c];
            gh->ax = q->ax; gh->ay = q->ay; gh->stamp = f->gclock;
        }
    }
    for (int i = 0; i < n; i++) f->prev[i] = next[i];
    f->nprev = n;
    f->ncur = 0;
    f->chain.valid = false;
    f->world_panel = false;
    f->bubble = false;
    f->footer_prev = f->footer;
    f->footer = false;
    f->arts_prev = f->arts;
    f->arts = false;
    f->dlg_prev = f->dlg;
    f->hud_seen_prev = f->hud_seen;
    f->hud_seen = false;
    f->dlg = false;
}
// (a frame of 30 fps: the unit tests, and callers without a clock)
static inline void ui_scale_frame_begin(UiScaleFrame *f, float w, float h) { ui_scale_frame_begin_dt(f, w, h, UI_SCALE_FRAME_MS); }

// Speech panels and action prompts draw their background before the label
// and icons. Keep those pieces together until the sequence leaves the panel.
static inline bool ui_scale_world_panel(UiScaleFrame *f, const float box[4], float h, bool begins) {
    if (begins) {
        f->world_panel = true;
        for (int i = 0; i < 4; i++) f->world_panel_box[i] = box[i];
        return true;
    }
    if (!f->world_panel) return false;
    const float *p = f->world_panel_box;
    float x = 0.08f * h, y = 0.065f * h;
    f->world_panel = box[0] >= p[0] - x && box[2] <= p[2] + x &&
                     box[1] >= p[1] - y && box[3] <= p[3] + y;
    return f->world_panel;
}

// this draw's anchor; false: not scaled (away from the frame's edges, a marker, a window, or it covers the frame)
static inline bool ui_scale_frame_anchor(UiScaleFrame *f, const float box[4], float w, float h, float *ax, float *ay) {
    if (ui_scale_is_full_frame(box, w, h)) return false;
    // The cutscene pause footer spans both sides of the frame. Preserve its
    // background, border and button prompts at the game's layout size.
    // [XCDE] (merge) these HUD rules (footer, party gauge, Arts palette) skip a menu's draws (f->menu, 16:10 menu
    // edges): a menu's button bar has the footer's shape and its top-left panels the party gauge's place
    if (!f->menu && box[0] <= 0.01f * w && box[2] >= 0.99f * w &&
        box[1] >= 0.93f * h && box[1] <= 0.96f * h && box[3] <= 1.02f * h) {
        if (box[3] >= 0.99f * h) f->footer = true;
        return false;
    }
    if (!f->menu && (f->footer || f->footer_prev) && box[0] >= 0.70f * w && box[2] <= 1.01f * w &&
        box[1] >= 0.93f * h && box[3] <= 1.02f * h) return false;
    // a box of no size: the draw's shape does not come from the positions read (an NPC's speech bubble panel, built
    // from its constants) - its extent is unknown, it is left as drawn
    if (box[2] - box[0] < 0.5f && box[3] - box[1] < 0.5f) {
        if (f->menu) {
            // (a menu draws a row's background this way - the quest screen's "Y Categories" row, at points 799,57 /
            // 827,59 / 940,60 on its icon and label: on a small piece moved to its edge last frame it takes that
            // piece's anchor and starts no bubble - as one, the row's next text was left as drawn under the moved icon
            // and label. Not on a large one: a party card's outline has a point on the title bar and went up with it)
            int on = -1;
            float best = w * h * 0.01f;
            for (int i = 0; i < f->nprev; i++) {
                const float *pb = f->prev[i].box;
                if (f->prev[i].world || f->prev[i].fx) continue;
                float tol = h * 0.017f;  // (12 px: the row slides by a few px a frame as the screen closes)
                if (box[0] < pb[0] - tol || box[0] > pb[2] + tol || box[1] < pb[1] - tol || box[1] > pb[3] + tol) continue;
                float a = (pb[2] - pb[0]) * (pb[3] - pb[1]);
                if (a < best) { best = a; on = i; }
            }
            if (on >= 0 && f->prev[on].scaled) {
                *ax = f->prev[on].ax; *ay = f->prev[on].ay;
                return true;
            }
        }
        f->bubble = true; f->bx = box[0]; f->by = box[1];
        return false;
    }
    // GitHub #153: the bubble's own pieces, drawn right after its panel (its text, name, tail), are left as drawn too.
    // Near the frame's side they fell in the edge band and shrank towards a corner, out of the panel - on a wide
    // window the widened view puts people there all the time. The first draw outside the bubble ends it (the HUD).
    if (f->bubble) {
        if (ui_scale_in_bubble_(box, f->bx, f->by, w, h)) return false;
        f->bubble = false;
    }
    // GitHub #241: non-cutscene bottom dialogue (speaker bar + speaker name + Line 1/2 text + "A" icon) scales
    // immediately around bottom-center (w/2, h) from frame 1 instead of staying at 100% until Line 2 wraps.
    if (!f->menu && ui_scale_is_dlg_bar_(box, w, h)) {
        f->dlg = true;
        *ax = w * 0.5f; *ay = h;
        return true;
    }
    if (!f->menu && (f->dlg || f->dlg_prev) && ui_scale_in_dlg_(box, w, h)) {
        *ax = w * 0.5f; *ay = h;
        return true;
    }
    // the last frame's element this one continues: the same box, else the one it overlaps most - at least half of the
    // larger area (2 px of slack for thin pieces): an element that was not drawn last frame (hint text blinking out for
    // a frame) took the state of a marker it merely touched
    int best = -1;
    bool still = false;
    float bd = 0.5f, cx = 0.5f * (box[0] + box[2]), cy = 0.5f * (box[1] + box[3]);
    float ga[4] = {box[0] - 2, box[1] - 2, box[2] + 2, box[3] + 2}, area = (ga[2] - ga[0]) * (ga[3] - ga[1]);
    for (int i = 0; i < f->nprev; i++) {
        const float *pb = f->prev[i].box;
        if (ui_scale_same_(box, pb)) { best = i; still = true; break; }
        float pg[4] = {pb[0] - 2, pb[1] - 2, pb[2] + 2, pb[3] + 2};
        float d = ui_scale_overlap_(ga, pg) / fmaxf(area, (pg[2] - pg[0]) * (pg[3] - pg[1]));
        if (d > bd) { bd = d; best = i; }
    }
    // GitHub #241: typewriter / growing dialogue text (same top-left or top-center origin, growing right/down) can
    // double in width or height in one frame (d <= 0.5). Keep its continuation from the previous frame so it does not
    // drop back to 100% mid-line or on line wrap.
    if (best < 0) {
        float best_pa = 0;
        float bh = box[3] - box[1];
        for (int i = 0; i < f->nprev; i++) {
            if (f->prev[i].world) continue;
            const float *pb = f->prev[i].box;
            float ph = pb[3] - pb[1];
            if (fabsf(box[1] - pb[1]) > 2.0f) continue;
            bool same_left = fabsf(box[0] - pb[0]) <= 2.0f;
            bool same_cx = fabsf(cx - 0.5f * (pb[0] + pb[2])) <= 2.0f;
            if (!same_left && !same_cx) continue;
            if (box[0] > pb[0] + 2.0f || box[2] < pb[2] - 2.0f || box[3] < pb[3] - 2.0f) continue;
            if (bh > fmaxf(3.5f * ph, ph + 0.12f * h)) continue;
            float pg[4] = {pb[0] - 2, pb[1] - 2, pb[2] + 2, pb[3] + 2};
            float pa = (pg[2] - pg[0]) * (pg[3] - pg[1]);
            if (pa > best_pa && ui_scale_overlap_(ga, pg) >= 0.85f * pa) { best_pa = pa; best = i; }
        }
    }
    const UiScalePrev *p = best >= 0 ? &f->prev[best] : NULL;
    float dx = p ? cx - 0.5f * (p->box[0] + p->box[2]) : 0, dy = p ? cy - 0.5f * (p->box[1] + p->box[3]) : 0;
    bool band = ui_scale_in_band_(box, w, h);
    // (shown for less than UI_SCALE_SETTLE: a window-sized one is still an effect - a glow held for a moment)
    bool fx = ui_scale_is_fx_(box, still, !p || p->life < UI_SCALE_SETTLE, w, h);
    int cur_idx = -1;
    if (f->ncur < UI_SCALE_MAX_ITEMS) {
        cur_idx = f->ncur++;
        UiScaleItem *c = &f->cur[cur_idx];
        for (int k = 0; k < 4; k++) c->box[k] = box[k];
        c->match = best; c->still = still; c->dx = dx; c->dy = dy;
        c->fx = fx;
        // moved, same size: a marker in the world
        bool moved = p && !still && fabsf((box[2] - box[0]) - (p->box[2] - p->box[0])) < 0.5f &&
                     fabsf((box[3] - box[1]) - (p->box[3] - p->box[1])) < 0.5f && (fabsf(dx) > 0.2f || fabsf(dy) > 0.2f);
        // (in the edge band it is the HUD's: the party list slides in at a battle's start; a marker there is rare)
        c->moves = (p ? p->moves << 1 : 0) | (uint32_t)moved;
        int nm = 0;
        // (over 6 frames of 30 fps, as the game animates: at the FPS option's 120 a damage number steps every 4th
        // frame, and in 6 frames it moved once or twice - never a marker, it went with the arts palette under it)
        int nwin = (int)(6.0f / (f->u > 0 ? f->u : 1.0f) + 0.5f);
        nwin = nwin < 6 ? 6 : nwin > 32 ? 32 : nwin;
        for (int k = 0; k < nwin; k++) nm += (c->moves >> k) & 1;
        c->was_world = p && p->world;
        // (and it has gone more than 6 px of 720 from where it appeared: the "!" badges over the arts wobble by half a
        // pixel every other frame, and two draws of a slot's glow 4 px apart matched each other - "markers", dropped
        // from the palette's group to their 16:9 place, many times a fight; a marker following the camera travels)
        c->org[0] = p ? p->org[0] : cx; c->org[1] = p ? p->org[1] : cy;
        bool travelled = fabsf(cx - c->org[0]) > h * (6.0f / 720) || fabsf(cy - c->org[1]) > h * (6.0f / 720);
        // (never in a menu: no markers there, and a menu's row sliding out as it closes - the quest screen's "Y
        // Categories", a few px a frame - was taken for one and flipped between its edge and 16:9 every frame)
        c->world = !f->menu && (c->was_world || (nm >= UI_SCALE_MOVES && travelled)) && !band && !ui_scale_banner_(box, w, h);
        c->scaled = false; c->ax = 0; c->ay = 0;
        // The game draws the world's markers - enemy icons and HP bars, damage numbers, the target reticle - as one batch
        // before its HUD (the minimap first). The layer ends at a HUD piece established on the top edge, or
        // (once there was a layer last frame) at the first piece continuing one of the last frame's HUD pieces; a piece
        // before that is the world's and is left as drawn whether it moves or not (an enemy standing still: its icons
        // were taken for HUD, chained to the name bar or the arts palette, and jumped between the edge and 16:9). Only
        // with a layer last frame: without one (the title, a cutscene's end) the HUD establishes itself first.
        bool est = p && p->scaled && !p->world && !p->fx && (p->edge_life || p->edge_t >= UI_SCALE_SETTLE) &&
                   p->edge_ay == 0 && p->box[1] < h * UI_SCALE_EDGE && p->box[2] - p->box[0] >= w * 0.1f;
        // (the top's, and a wide one: the minimap, drawn first - not an enemy's icon high on the screen)
        bool cont_hud = p && !p->layer && !p->world && !p->fx;
        if (!f->menu && !f->hud_seen && (est || (f->hud_seen_prev && cont_hud))) f->hud_seen = true;
        c->layer = !f->menu && !f->hud_seen;
        // (in the edge band too: enemies' icons high on the screen, at the sides or past them were HUD there and jumped
        // to the edge and back - in play at 1920x1200. A few pieces flying into the party list, drawn before the
        // markers, now stay at their place too)
        c->layer_on = c->layer && f->hud_seen_prev;
        if (c->layer_on) return false;
    }
    if (fx) return false;  // (an effect: as drawn, and kept out of the draw-order chain)
    bool res = false;
    if (p) {  // (an anchor in the element's own place moves with it)
        if (p->scaled) {
            *ax = p->ax + (p->inx ? dx : 0);
            *ay = p->ay + (p->iny ? dy : 0);
            res = true;
        }
    } else {
        // just appeared: a HUD piece gone while on its edge, shown again (UiScaleGhost) -> that edge
        for (int g = 0; !f->menu && g < f->nghost; g++)
            if (ui_scale_same_(box, f->ghost[g].box)) {
                *ax = f->ghost[g].ax; *ay = f->ghost[g].ay;
                if (cur_idx >= 0) { f->cur[cur_idx].scaled = true; f->cur[cur_idx].ax = *ax; f->cur[cur_idx].ay = *ay; }
                return true;
            }
        // just appeared: inside a HUD element of the last frame -> its anchor
        float box_area = (box[2] - box[0]) * (box[3] - box[1]);
        float bestin = 0.6f * box_area;
        int in = -1;
        for (int i = 0; i < f->nprev; i++) {
            if (f->prev[i].world || f->prev[i].fx) continue;  // (not inside an effect passing over it)
            if (ui_scale_backdrop_(f, f->prev[i].box, w, h)) continue;  // (nor a backdrop)
            float ov = ui_scale_overlap_(box, f->prev[i].box);
            if (ov > bestin) { bestin = ov; in = i; }
        }
        if (in >= 0) {
            if (f->prev[in].scaled) { *ax = f->prev[in].ax; *ay = f->prev[in].ay; res = true; }
        } else {
            // GitHub #241: inside an element drawn earlier in the same frame (e.g. a dialogue panel and its text
            // appearing together, even when unrelated draws sit between them and reset f->chain)
            int prev_cur = cur_idx >= 0 ? cur_idx : f->ncur;
            float best_cur = 0.6f * box_area;
            int in_cur = -1;
            for (int i = 0; i < prev_cur; i++) {
                if (f->cur[i].world || f->cur[i].fx) continue;
                if (ui_scale_backdrop_(f, f->cur[i].box, w, h)) continue;
                float ov = ui_scale_overlap_(box, f->cur[i].box);
                if (ov > best_cur) { best_cur = ov; in_cur = i; }
            }
            if (in_cur >= 0) {
                if (f->cur[in_cur].scaled) { *ax = f->cur[in_cur].ax; *ay = f->cur[in_cur].ay; res = true; }
            } else if (f->menu) {  // (a menu's piece inside nothing: alone, by its own box - not beside one out of the band)
                res = ui_scale_menu_group_(box, w, h);
                for (int i = 0; res && i < f->nprev; i++)
                    if (ui_scale_side_(box, f->prev[i].box, h * 0.017f) && !ui_scale_menu_group_(f->prev[i].box, w, h)) res = false;
                for (int i = 0; res && i < prev_cur; i++)
                    if (ui_scale_side_(box, f->cur[i].box, h * 0.017f) && !ui_scale_menu_group_(f->cur[i].box, w, h)) res = false;
                if (res) { *ax = w * 0.5f; *ay = box[3] <= h * UI_SCALE_MENU_TOP ? 0 : h; }
            } else {
                // GitHub #241: adjacent (within the frame-grouping margin) to an already-scaled HUD element from last
                // frame or earlier in this frame -> scale immediately on frame 1 instead of popping from 100% on frame 2
                float m_edge = h * 0.065f, m_mid = h * 0.017f;
                // (beside a piece drawn as is since it appeared, not over it: it goes with that one - the title's lines under its
                // menu, each shown a frame after the last; at the edge for that frame, they flickered as they faded in)
                // (first, above the edge band and lying over a piece established on its edge: with that one - the "!"
                // badges over the arts, touching a marker drawn as is over them, were drawn at their 16:9 place for
                // their first frames; as ui_scale_frame_begin_dt's pass -1)
                int over = -1;
                for (int i = 0; i < f->nprev && !band; i++) {
                    const UiScalePrev *q = &f->prev[i];
                    if (q->world || q->fx || !q->scaled || (q->ay != 0 && q->ay != h) || q->edge_ay != q->ay) continue;
                    if (!(q->edge_life || q->edge_t >= UI_SCALE_SETTLE) || q->life < UI_SCALE_FLAT_SET) continue;
                    if (ui_scale_rests_on_(box, q->box, h * 0.017f)) { over = i; break; }
                }
                if (over >= 0) {
                    *ax = f->prev[over].ax; *ay = f->prev[over].ay;
                    if (cur_idx >= 0) { f->cur[cur_idx].scaled = true; f->cur[cur_idx].ax = *ax; f->cur[cur_idx].ay = *ay; }
                    return true;
                }
                bool by_flat = false;
                for (int i = 0; i < f->nprev && !by_flat; i++) {
                    const UiScalePrev *q = &f->prev[i];
                    by_flat = q->flat_life && !q->world && !q->fx && ui_scale_near_(box, q->box, m_mid) &&
                              ui_scale_overlap_(box, q->box) <= 0;
                }
                // (the two together need not reach the edge band, only not be a window: the arts palette's slots right
                // of the centre are drawn before its centre ring, the piece in the band - beside the scaled slots left
                // of it but out of the band with them, they were drawn at their 16:9 place on the palette's first frame
                // at every battle's start, then lost the edge's established state, edge_life)
                int near_p = -1;
                for (int i = 0; i < f->nprev && !by_flat; i++) {
                    if (f->prev[i].world || !f->prev[i].scaled) continue;
                    const float *pb = f->prev[i].box;
                    float mg = (band && ui_scale_in_band_(pb, w, h)) ? m_edge : m_mid;
                    if (!ui_scale_near_(box, pb, mg) && !ui_scale_stacked_(box, pb, w, h)) continue;
                    float u[4] = {fminf(box[0], pb[0]), fminf(box[1], pb[1]), fmaxf(box[2], pb[2]), fmaxf(box[3], pb[3])};
                    if (ui_scale_window_(u, w, h)) continue;
                    near_p = i; break;
                }
                if (by_flat) {
                    res = false;
                } else if (near_p >= 0) {
                    *ax = f->prev[near_p].ax; *ay = f->prev[near_p].ay; res = true;
                } else {
                    int near_c = -1;
                    for (int i = 0; i < prev_cur; i++) {
                        if (f->cur[i].world || !f->cur[i].scaled) continue;
                        const float *cb = f->cur[i].box;
                        float mg = (band && ui_scale_in_band_(cb, w, h)) ? m_edge : m_mid;
                        if (!ui_scale_near_(box, cb, mg) && !ui_scale_stacked_(box, cb, w, h)) continue;
                        float u[4] = {fminf(box[0], cb[0]), fminf(box[1], cb[1]), fmaxf(box[2], cb[2]), fmaxf(box[3], cb[3])};
                        if (ui_scale_window_(u, w, h)) continue;
                        near_c = i; break;
                    }
                    if (near_c >= 0) {
                        *ax = f->cur[near_c].ax; *ay = f->cur[near_c].ay; res = true;
                    } else {
                        res = ui_scale_group_anchor(&f->chain, box, w, h, ax, ay);
                    }
                }
            }
        }
    }
    // The party gauge, rows and reward text share the upper-left anchor.
    // Keep them in f->cur[] so adjacent party HUD pieces extending past 0.18*w can chain.
    if (!f->menu && box[0] >= -0.025f * w && box[2] <= 0.18f * w &&
        box[1] >= -0.025f * h && box[3] <= 0.59f * h) {
        *ax = 0; *ay = 0;
        res = true;
    }
    // The Arts palette uses the same transform with or without the bottom strip.
    // Keep its geometry in the frame groups for the neighbouring HUD pieces.
    float bw = box[2] - box[0], bh = box[3] - box[1];
    if (fabsf(cx - w * 0.5f) <= 0.01f * w &&
        bw >= 0.08f * w && bw <= 0.095f * w &&
        bh >= 0.14f * h && bh <= 0.19f * h &&
        box[1] >= 0.71f * h && box[1] <= 0.79f * h &&
        box[3] >= 0.90f * h) f->arts = true;
    if (!f->menu && (f->arts || f->arts_prev) && box[0] >= 0.18f * w && box[2] <= 0.82f * w &&
        box[1] >= 0.71f * h && box[3] <= 1.02f * h) {
        *ax = w * 0.5f; *ay = h;
        res = true;
    }
    if (cur_idx >= 0) {
        f->cur[cur_idx].scaled = res;
        if (res) { f->cur[cur_idx].ax = *ax; f->cur[cur_idx].ay = *ay; }
    }
    return res;
}

// A HUD draw that belongs to a game UI object (id, screen: cmdbuf.c record_draw): the object's anchor, the same for all
// its pieces; false: left as drawn (a world object, a moving one, one away from the edges, a full-frame draw).
static inline bool ui_scale_object_anchor(UiScaleFrame *f, const float box[4], float w, float h, uint64_t id, bool screen,
                                          float *ax, float *ay) {
    if (ui_scale_is_full_frame(box, w, h)) return false;
    int i = 0;
    while (i < f->nobj && f->obj[i].id != id) i++;
    if (i == f->nobj) {
        if (f->nobj == UI_SCALE_OBJECTS) {  // (full: the longest unseen one goes)
            i = 0;
            for (int k = 1; k < f->nobj; k++) if (f->obj[k].idle > f->obj[i].idle) i = k;
        } else f->nobj++;
        UiScaleObj z = {0};
        f->obj[i] = z;
        f->obj[i].id = id;
    }
    UiScaleObj *o = &f->obj[i];
    o->screen = screen;
    if (f->boundary && id == f->boundary) f->hud_started = true;
    if (!o->cur_any) {  // (its first draw this frame)
        for (int k = 0; k < 4; k++) o->cur[k] = box[k];
        o->cur_any = true;
        o->seq = f->objseq++;
        o->layer = f->boundary && !f->hud_started;
        o->seq_first = !o->decided;
    }
    else {
        o->cur[0] = fminf(o->cur[0], box[0]); o->cur[1] = fminf(o->cur[1], box[1]);
        o->cur[2] = fmaxf(o->cur[2], box[2]); o->cur[3] = fmaxf(o->cur[3], box[3]);
    }
    o->curh = fmaxf(o->curh, box[3] - box[1]);
    if (!o->first_any) { for (int k = 0; k < 4; k++) o->first[k] = box[k]; o->first_any = true; }
    if (!o->decided && o->seq_first) {  // (its first frame: by its first piece, for all its pieces in that frame)
        o->seq_first = false;
        o->edge = 0;
        if (screen && !o->layer && ui_scale_band_frac_(o->cur, w, h) >= UI_SCALE_OBJ_BAND &&
            !(ui_scale_window_(o->cur, w, h) && o->curh >= h * UI_SCALE_WINDOW_PIECE)) {
            float x, y;
            bool inx, iny;
            ui_scale_hud_anchor(o->cur, w, h, &x, &y, &inx, &iny);
            o->edge = y == 0 ? 2 : y == h ? 1 : 0;
            o->ax = x;
        }
    }
    // (a menu's panel: from this piece on, all its pieces as drawn - the ones before it in its first frame, its header
    // bar, were already drawn with the provisional edge)
    if (screen && box[3] - box[1] >= h * UI_SCALE_OBJ_PANEL && !ui_scale_obj_grown_(o, box[3] - box[1], h)) {
        o->panel = true; o->edge = 0; o->pend = 0;
    }
    if (!o->edge || o->layer || !screen || o->panel) return false;
    *ax = o->ax; *ay = o->edge == 2 ? 0 : h;
    return true;
}

// A menu's draw of an object the HUD has been showing on an edge (hud: the HUD's frame state, read only): that edge.
// Opening the Area Map, the minimap and the button hints on the right fade out while the menu rules are already on
// (the map's blurred backdrop): their objects reach out of the band (the minimap's 226 px), so the menu rules left
// them as drawn - at 16:9 - and they jumped back to the edge as the map closed (16:10, the user's report). The HUD's
// state is not touched while a menu is open: they keep the edge they had. Only an object drawn UI_SCALE_OBJ_HUD_AGE
// without a gap: a menu's own objects are drawn by the HUD's rules for a few frames before its backdrop.
#define UI_SCALE_OBJ_HUD_AGE 30.0f  // (30 fps frames: 1 s)
static inline bool ui_scale_hud_object_held(const UiScaleFrame *hud, uint64_t id, const float box[4], float w, float h,
                                            float *ax, float *ay) {
    if (ui_scale_is_full_frame(box, w, h)) return false;
    for (int i = 0; i < hud->nobj; i++) {
        const UiScaleObj *o = &hud->obj[i];
        if (o->id != id) continue;
        if (!o->screen || o->layer || o->moved || o->panel || !o->decided || !o->edge || o->age < UI_SCALE_OBJ_HUD_AGE)
            return false;
        *ax = o->ax; *ay = o->edge == 2 ? 0 : h;
        return true;
    }
    return false;
}

// The extent of each game UI object (cmdbuf.c record_draw), from every UI draw, HUD or menu: its box this frame so far,
// joined with its last frame's. A menu's piece moves to its band's edge only if its whole object lies in that band
// (ui_scale_menu_object_keeps). The Area Map's and Fast Travel's left panels draw their frame and header bar as a
// zero-size draw at the panel's top-left corner (40,78 / 92,90 of 720: in the top band) before the panel's own pieces
// (to 666): alone in the band, it switched between the top edge and its place every few frames as the map opened (the
// user's log, 16:10, 120 fps). Their objects reach far out of the band; the title bar's object (0..490 x 0..82) and the
// button bar's (0..1280 x 680..750) lie in theirs. Also kept in place: the map's icons near its top and bottom.
#define UI_SCALE_OBJEXT 128
#define UI_SCALE_OBJEXT_GAP 8  // (presented frames: an object not drawn longer starts its extent again)
typedef struct {
    uint64_t id, frame;
    float cur[4], prev[4];
    bool prev_any;
    // (menus: the object's own edge, ui_scale_menu_object_edge)
    bool m_decided;
    int8_t m_edge, m_want;  // 0 none, 1 bottom, 2 top: what its pieces are drawn with / what its extent says now
    uint64_t m_seen;        // the last frame a menu draw of it was decided
    uint64_t m_since;       // since when its extent has said m_want without a break
} UiScaleObjExt;
typedef struct { UiScaleObjExt e[UI_SCALE_OBJEXT]; int n; } UiScaleObjExts;
// (returns the object's slot in t: ui_scale_menu_object_edge)
static inline int ui_scale_objext_note(UiScaleObjExts *t, uint64_t id, const float box[4], uint64_t frame, float ext[4]) {
    int i = 0;
    while (i < t->n && t->e[i].id != id) i++;
    if (i == t->n) {
        if (t->n == UI_SCALE_OBJEXT) {  // (full: the longest unseen goes)
            i = 0;
            for (int k = 1; k < t->n; k++) if (t->e[k].frame < t->e[i].frame) i = k;
        } else t->n++;
        UiScaleObjExt z = {0};
        z.id = id; z.frame = frame;
        for (int k = 0; k < 4; k++) z.cur[k] = box[k];
        t->e[i] = z;
    } else {
        UiScaleObjExt *e = &t->e[i];
        if (e->frame != frame) {
            e->prev_any = frame > e->frame && frame - e->frame <= UI_SCALE_OBJEXT_GAP;
            for (int k = 0; k < 4; k++) { e->prev[k] = e->cur[k]; e->cur[k] = box[k]; }
            e->frame = frame;
        } else {
            e->cur[0] = fminf(e->cur[0], box[0]); e->cur[1] = fminf(e->cur[1], box[1]);
            e->cur[2] = fmaxf(e->cur[2], box[2]); e->cur[3] = fmaxf(e->cur[3], box[3]);
        }
    }
    const UiScaleObjExt *e = &t->e[i];
    for (int k = 0; k < 4; k++) ext[k] = e->cur[k];
    if (e->prev_any) {
        ext[0] = fminf(ext[0], e->prev[0]); ext[1] = fminf(ext[1], e->prev[1]);
        ext[2] = fmaxf(ext[2], e->prev[2]); ext[3] = fmaxf(ext[3], e->prev[3]);
    }
    return i;
}
// true: a menu's piece stays as drawn - its object (ext) does not lie within the top or bottom band (ui_scale_menu_group_)
static inline bool ui_scale_menu_object_keeps(const float ext[4], float w, float h) {
    return !ui_scale_menu_group_(ext, w, h);
}
// A menu's draw of a game object: the object's edge, one for all its pieces, as the HUD's objects have
// (ui_scale_object_anchor) - 2 top, 1 bottom, 0 none (drawn as is). Its extent (ui_scale_objext_note: this frame so far
// joined with the last) lying within the top band takes the top edge, within the bottom band the bottom edge; anything
// reaching out of the bands stays. The box rules decided a menu's pieces one by one before, with this extent only as a
// veto: on the Area Map, icons and labels in the top and bottom bands switched between their 16:10 and 16:9 places
// whenever they scrolled into the right third (16:10, the user's Steam Deck), while the map's object reaches far out of
// the bands. Hysteresis in game time (hold: presented frames for UI_SCALE_MENU_OBJ_HOLD_MS at the FPS option's rate):
// reaching out of the bands is taken at once (a title bar never does), going to an edge only after the extent has lain
// in that band for hold without a break (the map's layers left out for a frame or two). An object's first decision, or
// the first after it was not drawn for UI_SCALE_OBJEXT_GAP frames, is taken at once: a menu's title bar is on its edge
// from its first frame.
// Only an object the game marks as a 2D screen layout (screen: cmdbuf.c record_draw, "ABCD" at +0x110) moves at all,
// as on the HUD, where a world object never moves. A scripted run on the Area Map at 1920x1200 (route
// boot_area_map_scroll, pre-merge and current builds) showed it: the title bar and the button bar are screen objects;
// the map's icons and labels, the left panel and the backdrop are not. Scrolled so that every icon the map draws lay
// in the top band, the map's object fit the band for over half a second and went to the top edge, then dropped back
// as the next icon came into view (the right third: the user's Steam Deck). The pre-merge box rules flipped there too.
#define UI_SCALE_MENU_OBJ_HOLD_MS 500
static inline int8_t ui_scale_menu_object_edge(UiScaleObjExts *t, int slot, const float ext[4], float h, uint64_t frame,
                                               uint64_t hold, bool screen) {
    UiScaleObjExt *e = &t->e[slot];
    int8_t want = !screen ? 0 : ext[3] <= h * UI_SCALE_MENU_TOP ? 2 : ext[1] >= h * (1 - UI_SCALE_MENU_BOTTOM) ? 1 : 0;
    bool fresh = !e->m_decided || frame < e->m_seen || frame - e->m_seen > UI_SCALE_OBJEXT_GAP;
    e->m_seen = frame;
    if (fresh || want != e->m_want) { e->m_want = want; e->m_since = frame; }
    if (fresh) { e->m_decided = true; e->m_edge = want; }
    else if (want != e->m_edge && (want == 0 || frame - e->m_since >= hold)) e->m_edge = want;
    return e->m_edge;
}

// Fold "scale by s around (ax, ay) in window pixels" into the draw's guest -> window mapping X = gx * sx + ox.
static inline void ui_scale_fold(float s, float ax, float ay, float *sx, float *sy, float *ox, float *oy) {
    *sx *= s; *sy *= s;
    *ox = s * *ox + (1 - s) * ax;
    *oy = s * *oy + (1 - s) * ay;
}

// [XCDE] HUD at the screen edges (frames taller than 16:9, e.g. 16:10). The HUD is laid out in a centred 16:9 box,
// which on a 16:10 window leaves a band of pad window pixels above and below it. A HUD group anchored to the top edge
// (the minimap, the party list, the hints under the minimap) moves up by pad, one anchored to the bottom edge (the arts
// palette, the dialogue bar, the bottom corners) down by pad; everything else (centred, markers, popups) stays.
// ay: the group's anchor in guest pixels on a frame h high (ui_scale_frame_anchor); the shift is in window pixels.
static inline float ui_scale_edge_shift(float ay, float h, float pad) {
    if (!(pad > 0)) return 0;
    if (ay <= 0.5f) return -pad;
    if (ay >= h - 0.5f) return pad;
    return 0;
}

// [XCDE] Groups anchored at a world position (over a person, an enemy, a pickup): their anchor is the piece's own place
// on screen, never an edge, and they never move to the 16:10 edges. Their anchor passes above the frame's top (or
// below its bottom) as the camera turns, which ui_scale_edge_shift took for the top (bottom) edge: a "!" over an NPC
// jumped 60 px up each time it crossed the 16:9 top (the user, 1920x1200).
static inline bool hud_scale_group_world(HudScaleGroup g) {
    switch (g) {
    case HUD_SCALE_WORLD_MARKER: case HUD_SCALE_ENEMY_MARKER: case HUD_SCALE_TARGET: case HUD_SCALE_AGGRO:
    case HUD_SCALE_WORLD_HP: case HUD_SCALE_COMBAT_TEXT: case HUD_SCALE_INTERACTION: case HUD_SCALE_SPEECH:
    case HUD_SCALE_NPC_NAME: case HUD_SCALE_SPELL_TARGET:
        return true;
    default:
        return false;
    }
}

// The scene under a moved HUD piece (shifted by t, then scaled by s around a, both in window pixels, a after the
// shift): the piece samples the window texture at its unmoved place p, and must see what is now under it,
// window(s * p + origin). Per axis; t = 0 is the HUD-size-only case, (1 - s) * a.
static inline float ui_scale_backdrop_origin(float s, float a, float t) { return (1 - s) * a + s * t; }
