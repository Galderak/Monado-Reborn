// Monado autosave file IDs are 01a..10a. The game owns 00a.
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { MONADO_AUTOSAVE_MAX = 10 };

static inline int monado_autosave_limit(long count) {
    return count < 1 ? 1 : count > MONADO_AUTOSAVE_MAX ? MONADO_AUTOSAVE_MAX : (int)count;
}

typedef struct {
    uint16_t ids[MONADO_AUTOSAVE_MAX]; // newest first, never includes the game's autosave
    unsigned count;
    uint16_t next;
} AutosaveHistory;

AutosaveHistory xcde_autosave_history(unsigned story, int limit);
bool xcde_poll_autosave_target(unsigned story, int limit, uint64_t generation, uint16_t *file);
bool xcde_manual_delete_available(void);
bool xcde_delete_manual_save(unsigned story, unsigned file);
