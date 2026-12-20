// [XCDE] runtime/display_pick.h: the Display / Monitor choice by name and the exclusive fullscreen mode.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "display_pick.h"

int main(void) {
    // display choice
    const char *two[] = {"LG ULTRAGEAR", "Steam Deck"};
    const char *one[] = {"LG ULTRAGEAR"};
    const char *moved[] = {"Steam Deck", "LG ULTRAGEAR"};
    const char *twins[] = {"DELL", "DELL"};
    assert(xcde_display_resolve(two, 2, "", -1) == -1);             // automatic
    assert(xcde_display_resolve(two, 2, "Steam Deck", -1) == -1);   // automatic, even with a stale name
    assert(xcde_display_resolve(two, 2, "Steam Deck", 1) == 1);
    assert(xcde_display_resolve(moved, 2, "Steam Deck", 1) == 0);   // its place in the list moved: found by name
    assert(xcde_display_resolve(one, 1, "Steam Deck", 1) == -1);    // not streaming: automatic
    assert(xcde_display_resolve(two, 2, "Steam Deck", 0) == 1);     // a wrong saved place: the name wins
    assert(xcde_display_resolve(twins, 2, "DELL", 1) == 1);         // same names: the saved place
    assert(xcde_display_resolve(two, 2, "", 1) == 1);               // an older xcde.ini: index only
    assert(xcde_display_resolve(one, 1, "", 1) == -1);
    assert(xcde_display_resolve(one, 1, NULL, 0) == 0);

    // exclusive mode: the desktop size, not the largest one listed (the Sunshine virtual display case)
    XcdeModeInfo virt[] = {
        {3840, 2400, 60.0f, true}, {3840, 2160, 120.0f, true}, {2560, 1600, 90.0f, true},
        {1920, 1200, 60.0f, true}, {1920, 1200, 90.0f, true}, {1920, 1200, 144.0f, true}, {1280, 800, 90.0f, true},
    };
    int n = (int)(sizeof virt / sizeof virt[0]);
    assert(xcde_exclusive_mode_index(virt, n, 1920, 1200, 90.0f) == 4);    // the desktop's refresh rate
    assert(xcde_exclusive_mode_index(virt, n, 1920, 1200, 0.0f) == 5);     // no desktop rate: the fastest
    assert(xcde_exclusive_mode_index(virt, n, 1920, 1200, 100.0f) == 4);   // the nearest rate
    assert(xcde_exclusive_mode_index(virt, n, 1600, 1000, 60.0f) == 0);    // no mode of that size: the largest
    assert(xcde_exclusive_mode_index(virt, n, 0, 0, 0.0f) == 0);

    // a 4K monitor: the desktop's 240 Hz; a scaled logical mode of the same size loses to the native one
    XcdeModeInfo mon[] = {
        {3840, 2160, 240.0f, false}, {3840, 2160, 60.0f, true}, {3840, 2160, 240.0f, true}, {2560, 1440, 240.0f, true},
    };
    assert(xcde_exclusive_mode_index(mon, 4, 3840, 2160, 240.0f) == 2);
    // largest-mode fallback keeps the old order: area, native, then refresh
    assert(xcde_exclusive_mode_index(mon, 4, 1, 1, 0.0f) == 2);
    assert(xcde_exclusive_mode_index(mon, 0, 3840, 2160, 240.0f) == -1);
    printf("display pick: all assertions passed\n");
    return 0;
}
