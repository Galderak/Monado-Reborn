// [XCDE] Key names in bind_keys_<input> lines (runtime/hle/bindings.c, tools/launcher/launcher.cpp): the one-line form
// RecompLauncher's key-bindings list reads and writes (recomplauncher.json). The launcher writes a pressed key under
// its own name ("Shift", "Numpad 4", "Semicolon": the browser's KeyboardEvent.code for the rest), Monado under SDL's
// ("Left Shift", "Keypad 4", ";"). Both are read; a line is written with the names both can read back: RecompLauncher's
// INI reader ends a value at ';' or '#' and unquotes one that starts and ends with a quote, and '|' joins the keys,
// so a name holding one of those goes by its alias.
#pragma once
#include <string.h>

static const char *const xcde_key_aliases[][2] = {
    {"Shift", "Left Shift"}, {"Ctrl", "Left Ctrl"}, {"Alt", "Left Alt"}, {"Page Up", "PageUp"},
    {"Page Down", "PageDown"}, {"Caps Lock", "CapsLock"}, {"ContextMenu", "Menu"}, {"Mouse 4", "Mouse X1"},
    {"Mouse 5", "Mouse X2"}, {"Minus", "-"}, {"Equal", "="}, {"BracketLeft", "["}, {"BracketRight", "]"},
    {"Backslash", "\\"}, {"Semicolon", ";"}, {"Quote", "'"}, {"Backquote", "`"}, {"Comma", ","}, {"Period", "."},
    {"Slash", "/"}, {"Hash", "#"}, {"Numpad 0", "Keypad 0"}, {"Numpad 1", "Keypad 1"}, {"Numpad 2", "Keypad 2"},
    {"Numpad 3", "Keypad 3"}, {"Numpad 4", "Keypad 4"}, {"Numpad 5", "Keypad 5"}, {"Numpad 6", "Keypad 6"},
    {"Numpad 7", "Keypad 7"}, {"Numpad 8", "Keypad 8"}, {"Numpad 9", "Keypad 9"}, {"NumpadAdd", "Keypad +"},
    {"NumpadSubtract", "Keypad -"}, {"NumpadMultiply", "Keypad *"}, {"NumpadDivide", "Keypad /"},
    {"NumpadDecimal", "Keypad ."}, {"NumpadEqual", "Keypad ="}, {"Keypad Hash", "Keypad #"},
    {"Keypad Bar", "Keypad |"}, {"Keypad Double Bar", "Keypad ||"},
};
enum { XCDE_KEY_ALIAS_COUNT = sizeof xcde_key_aliases / sizeof xcde_key_aliases[0] };

static inline int xcde_key_name_eq(const char *a, const char *b) {  // (ASCII, case-insensitive)
    for (; *a && *b; a++, b++) {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a, y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y) return 0;
    }
    return !*a && !*b;
}
// RecompLauncher's name -> Monado's (SDL's), or NULL when it isn't one of the aliases.
static inline const char *xcde_key_alias(const char *name) {
    for (int i = 0; i < XCDE_KEY_ALIAS_COUNT; i++)
        if (xcde_key_name_eq(name, xcde_key_aliases[i][0])) return xcde_key_aliases[i][1];
    return NULL;
}
// The name to write in a bind_keys_ line: Monado's, unless it holds ';', '#', '|' or a quote.
static inline const char *xcde_key_ini_safe(const char *name) {
    if (!strpbrk(name, ";#|'\"")) return name;
    for (int i = 0; i < XCDE_KEY_ALIAS_COUNT; i++)
        if (!strcmp(name, xcde_key_aliases[i][1])) return xcde_key_aliases[i][0];
    return name;
}

// [XCDE] GitHub #387: controller buttons in bind_pads_<input> lines, RecompLauncher's controller list (one button per
// Switch input). The launcher names a pressed button by its Xbox name, or its PlayStation name for a PlayStation pad,
// and a face button by the letter printed on it (src-tauri/src/pads.rs button_name: a Switch pad's A is "A" though it
// sits on the right), so A / B / X / Y and Cross... are the PADB_LABEL_* hosts. Hosts are the bind_pad_ values
// (runtime/input_bind.h PADB: SDL_GamepadButton order, 26 / 27 the triggers, 28..31 the face letters). Monado writes
// the launcher's name, and the bind_pad_ name for the rest (south, east... the face buttons by position, rpaddle1...);
// both are read.
static const struct { const char *name; int host; } xcde_pad_names[] = {
    {"A", 28}, {"B", 29}, {"X", 30}, {"Y", 31}, {"Back", 4}, {"Start", 6}, {"LS", 7}, {"RS", 8}, {"LB", 9}, {"RB", 10},
    {"D-Pad Up", 11}, {"D-Pad Down", 12}, {"D-Pad Left", 13}, {"D-Pad Right", 14}, {"LT", 26}, {"RT", 27},
    {"Cross", 28}, {"Circle", 29}, {"Square", 30}, {"Triangle", 31}, {"Share", 4}, {"Options", 6}, {"L3", 7},
    {"R3", 8}, {"L1", 9}, {"R1", 10}, {"L2", 26}, {"R2", 27},
};
enum { XCDE_PAD_NAME_COUNT = sizeof xcde_pad_names / sizeof xcde_pad_names[0], XCDE_PAD_HOSTS = 32 };
// A bind_pads_ value -> host, or -1 (empty, a keyboard key, a name neither side writes). ini: the bind_pad_ names.
static inline int xcde_pad_from_name(const char *name, const char *const *ini) {
    for (int i = 0; i < XCDE_PAD_NAME_COUNT; i++) if (xcde_key_name_eq(name, xcde_pad_names[i].name)) return xcde_pad_names[i].host;
    for (int h = 0; h < XCDE_PAD_HOSTS; h++) if (xcde_key_name_eq(name, ini[h])) return h;
    return -1;
}
// The name to write for host h: the launcher's, else the bind_pad_ one.
static inline const char *xcde_pad_name(int h, const char *const *ini) {
    for (int i = 0; i < XCDE_PAD_NAME_COUNT; i++) if (xcde_pad_names[i].host == h) return xcde_pad_names[i].name;
    return h >= 0 && h < XCDE_PAD_HOSTS ? ini[h] : "";
}
// Face buttons in one go: [layout][A, B, X, Y]. 0 the Switch layout by position (the defaults: A right, B bottom,
// X top, Y left, whatever is printed there), 1 by the letter printed on the pad (A on the button marked A or Cross...):
// for an 8BitDo / GuliKit pad in XInput mode, which sends its Switch-printed A as the Xbox A (the bottom place).
static const int xcde_pad_face_layouts[2][4] = {{1, 0, 3, 2}, {28, 29, 30, 31}};
