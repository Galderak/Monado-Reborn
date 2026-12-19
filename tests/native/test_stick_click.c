// T266: middle-button stick click = a pulse on the press, dropped while ZL is held (camera stuck behind the player).
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../runtime/input_bind.h"

static void test_quick_chord(uint32_t first, uint32_t other) {
    QuickChord chord = {0};
    assert(!quick_chord_update(&chord, first, 10, true));
    assert(chord.first == first);
    assert(quick_chord_update(&chord, first | other, 30, true));
    assert(!quick_chord_update(&chord, first | other, 31, true));
    assert(!quick_chord_update(&chord, other, 50, true));
    assert(!quick_chord_update(&chord, first | other, 60, true));
    assert(chord.consumed);
    assert(!quick_chord_update(&chord, 0, 70, true));
    assert(!chord.consumed);
    assert(quick_chord_update(&chord, first | other, 80, true));
    assert(!quick_chord_update(&chord, 0, 90, true));

    // A longer hold, a party shortcut or a disabled option owns this press.
    assert(!quick_chord_update(&chord, first, 100, true));
    assert(!quick_chord_update(&chord, first | other, 100 + QUICK_CHORD_MS, true));
    assert(chord.passthrough);
    assert(!quick_chord_update(&chord, 0, 200, true));
    assert(!quick_chord_update(&chord, first, 210, false));
    assert(!quick_chord_update(&chord, first | other, 220, true));
    assert(chord.passthrough);
}

int main(void) {
    test_quick_chord(QUICK_LT, QUICK_RT);
    test_quick_chord(QUICK_RT, QUICK_LT);
    bool held = false, swap = false;
    const uint64_t up = 1ull << BIND_UP, down = 1ull << BIND_DOWN, zl = 1ull << BIND_ZL;
    assert(input_swap_field_dpad(up, true, &held, &swap) == down);
    assert(input_swap_field_dpad(up, false, &held, &swap) == down);
    assert(input_swap_field_dpad(0, false, &held, &swap) == 0);
    assert(input_swap_field_dpad(up, false, &held, &swap) == up);
    assert(input_swap_field_dpad(0, true, &held, &swap) == 0);
    assert(input_swap_field_dpad(down | zl, true, &held, &swap) == (down | zl));
    assert(input_swap_field_dpad(down, true, &held, &swap) == down);
    assert(input_swap_field_dpad(0, true, &held, &swap) == 0);
    assert(input_swap_field_dpad(down, true, &held, &swap) == up);

    XcdeStickClick s = {0};
    // plain click: one pulse start, nothing while it stays held, nothing on release
    assert(xcde_stick_click_edge(&s, true, false) == 1);
    assert(xcde_stick_click_edge(&s, true, false) == 0);
    assert(xcde_stick_click_edge(&s, false, false) == -1);  // (release: the pulse ends)
    memset(&s, 0, sizeof s);
    // ZL first, then the click: dropped for the whole press, and ZL released first does not bring it back
    assert(xcde_stick_click_edge(&s, false, true) == 0);
    assert(xcde_stick_click_edge(&s, true, true) == 0);
    assert(xcde_stick_click_edge(&s, true, false) == 0);
    assert(xcde_stick_click_edge(&s, false, false) == 0);
    // next press (no ZL) works again
    assert(xcde_stick_click_edge(&s, true, false) == 1);
    // click first, ZL pressed during the pulse: the pulse is cut, ZL released does not restart it
    assert(xcde_stick_click_edge(&s, true, true) == -1);
    assert(xcde_stick_click_edge(&s, true, false) == 0);
    assert(xcde_stick_click_edge(&s, false, false) == 0);
    puts("test_stick_click: ok");
    return 0;
}
