// [XCDE] Test shortcut: XCDE_BOOT_SAVE=N loads save slot N from the title in code (no menu input, no timing).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "../cpu.h"

// Logos / "Press Any Button": A pulses while the title menu is not up yet (0 otherwise). OR into the pad buttons.
uint64_t xcde_boot_save_buttons(uint64_t frame);
// Title menu idle state entry (x0 = title sequence): once, select the Load Game row and confirm it.
void xcde_boot_save_title(Cpu *c);
// Save/load list idle state entry (x0 = list sequence): true = slot N is selected, run the native load
// confirmation now (the patch tail-calls it and skips the idle state).
bool xcde_boot_save_list(Cpu *c);
