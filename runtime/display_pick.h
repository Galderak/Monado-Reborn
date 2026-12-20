// [XCDE] Display / Monitor choice (xcde.ini display_name + display_index) and the exclusive fullscreen mode, without
// SDL so the rules are unit-tested (tests/native/test_display_pick.c). Shared by the runtime (device.c, menu_vk.cpp)
// and the launcher.
//
// A display is remembered by name as well as by its place in SDL's list: a streaming host's virtual display (Sunshine,
// "Steam Deck") exists only while a client is connected, so its place in the list moves between sessions.
#pragma once
#include <stdbool.h>
#include <string.h>

#define XCDE_DISPLAY_NAME_MAX 64

// The index of the chosen display among the n present ones, or -1 for automatic (the window's current display).
// With a saved name: that display wherever it now is (its saved place first, when two displays share the name);
// a named display that is not connected now means automatic, never whichever display took its old place.
// Without a name (an xcde.ini from before display_name): the saved place, if it exists.
static inline int xcde_display_resolve(const char *const *names, int n, const char *want_name, int want_index) {
    if (want_index < 0) return -1;
    if (want_name && want_name[0]) {
        if (want_index < n && names[want_index] && !strcmp(names[want_index], want_name)) return want_index;
        for (int i = 0; i < n; i++)
            if (names[i] && !strcmp(names[i], want_name)) return i;
        return -1;
    }
    return want_index < n ? want_index : -1;
}

// One fullscreen display mode, in physical pixels (SDL size x pixel density).
typedef struct {
    int w, h;
    float hz;
    bool native;  // pixel density 1: not a scaled logical mode (HiDPI / Wayland fractional scaling)
} XcdeModeInfo;

// Exclusive fullscreen keeps the display's own desktop size (a virtual display also lists modes far larger than the
// stream, which shrank the picture): among the modes of that size, a native one, then the desktop's refresh rate,
// then the fastest. Without a mode of the desktop size (or no desktop size): the largest native mode, fastest first,
// as before. Returns the index into m, or -1 when n is 0.
static inline int xcde_exclusive_mode_index(const XcdeModeInfo *m, int n, int desk_w, int desk_h, float desk_hz) {
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (desk_w <= 0 || desk_h <= 0 || m[i].w != desk_w || m[i].h != desk_h) continue;
        if (best < 0) { best = i; continue; }
        const XcdeModeInfo *a = &m[i], *b = &m[best];
        if (a->native != b->native) { if (a->native) best = i; continue; }
        if (desk_hz > 0) {
            float da = a->hz > desk_hz ? a->hz - desk_hz : desk_hz - a->hz;
            float db = b->hz > desk_hz ? b->hz - desk_hz : desk_hz - b->hz;
            if (da < db - 0.01f) { best = i; continue; }
            if (db < da - 0.01f) continue;
        }
        if (a->hz > b->hz) best = i;
    }
    if (best >= 0) return best;
    long long best_area = -1;
    for (int i = 0; i < n; i++) {
        long long area = (long long)m[i].w * m[i].h;
        bool better = area > best_area;
        if (!better && area == best_area && best >= 0) {
            if (m[i].native != m[best].native) better = m[i].native;
            else better = m[i].hz > m[best].hz;
        }
        if (better) { best = i; best_area = area; }
    }
    return best;
}
