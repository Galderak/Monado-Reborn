#pragma once
#include <stdio.h>
#include <string.h>

// The bit order is the worker protocol. Keep Custom independent of the two presets.
static const char *const ultra_names[] = {"characters", "world", "npcs", "enemies", "props", "weapons", "interface", "materials"};
static const char *const ultra_presets[] = {"off", "essential", "complete", "custom"};
static const char *const ultra_languages[] = {"auto", "en-US", "es", "fr", "de", "it", "ja", "ko", "zh-Hans", "zh-Hant", "all"};
static int ultra_configured, ultra_preset, ultra_language, ultra_custom = 255, ultra_manage;

static inline int ultra_mask(void) {
    return ultra_preset == 1 ? 193 : ultra_preset == 2 ? 255 : ultra_preset == 3 ? ultra_custom : 0;
}

static inline int ultra_component_index(const char *name) {
    if (!name || strncmp(name, "zzzzzzz-ultra-", 14)) return -1;
    for (int i = 0; i < 8; ++i)
        if (!strcmp(name + 14, ultra_names[i])) return i;
    return -1;
}

// Editing an installed component turns the effective preset into a Custom selection.
static inline void ultra_set_components(int bits, int enabled) {
    ultra_custom = enabled ? ultra_mask() | bits : ultra_mask() & ~bits;
    ultra_preset = 3;
    ultra_configured = 1;
}

static inline int ultra_parse(const char *key, const char *value) {
    if (strncmp(key, "ultra_", 6)) return 0;
    key += 6;
    if (!strcmp(key, "preset")) {
        ultra_configured = 1;
        for (int i = 0; i < 4; ++i) if (!strcmp(value, ultra_presets[i])) ultra_preset = i;
    } else if (!strcmp(key, "language")) {
        for (int i = 0; i < 11; ++i) if (!strcmp(value, ultra_languages[i])) ultra_language = i;
    } else if (!strcmp(key, "manage")) ultra_manage = !strcmp(value, "1");
    else for (int i = 0; i < 8; ++i) if (!strcmp(key, ultra_names[i])) {
        if (!strcmp(value, "1")) ultra_custom |= 1 << i;
        if (!strcmp(value, "0")) ultra_custom &= ~(1 << i);
    }
    return 1;
}

static inline void ultra_write(FILE *f) {
    fprintf(f, "ultra_preset = %s\nultra_language = %s\nultra_manage = %d\n",
            ultra_presets[ultra_preset], ultra_languages[ultra_language], ultra_manage);
    for (int i = 0; i < 8; ++i) fprintf(f, "ultra_%s = %d\n", ultra_names[i], (ultra_custom >> i) & 1);
}
