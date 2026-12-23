#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Shared by the launcher and runtime so either can round-trip F1's HDR controls.
typedef struct {
    int display_gamma; // 0 custom, 1 sRGB, 2 gamma 2.2, 3 BT.1886 (zero black)
    int perceptual;
    int exposure, highlights, shadows, contrast, flare;
    int highlight_saturation, lut, bloom;
} HdrGrading;

#define HDR_GRADING_DEFAULTS {2, 1, 100, 100, 100, 100, 0, 90, 100, 85}

static inline bool hdr_grading_load(HdrGrading *g, const char *key, const char *value) {
    if (strncmp(key, "hdr_", 4)) return false;
    int n = atoi(value);
#define HDR_READ(field, name, lo, hi) \
    if (!strcmp(key, "hdr_" name)) { g->field = n < lo ? lo : n > hi ? hi : n; return true; }
    HDR_READ(display_gamma, "display_gamma", 0, 3)
    HDR_READ(perceptual, "perceptual_saturation", 0, 1)
    HDR_READ(exposure, "exposure_percent", 0, 200)
    HDR_READ(highlights, "highlights_percent", 25, 175)
    HDR_READ(shadows, "shadows_percent", 25, 175)
    HDR_READ(contrast, "contrast_percent", 50, 150)
    HDR_READ(flare, "glare_percent", 0, 100)
    HDR_READ(highlight_saturation, "highlight_saturation_percent", 0, 200)
    HDR_READ(lut, "lut_percent", 0, 100)
    HDR_READ(bloom, "bloom_percent", 0, 100)
#undef HDR_READ
    return false;
}

static inline void hdr_grading_save(FILE *f, const HdrGrading *g) {
    fprintf(f, "hdr_display_gamma = %d\nhdr_perceptual_saturation = %d\n"
               "hdr_exposure_percent = %d\nhdr_highlights_percent = %d\nhdr_shadows_percent = %d\n"
               "hdr_contrast_percent = %d\nhdr_glare_percent = %d\nhdr_highlight_saturation_percent = %d\n"
               "hdr_lut_percent = %d\nhdr_bloom_percent = %d\n",
            g->display_gamma, g->perceptual, g->exposure, g->highlights, g->shadows,
            g->contrast, g->flare, g->highlight_saturation, g->lut, g->bloom);
}
