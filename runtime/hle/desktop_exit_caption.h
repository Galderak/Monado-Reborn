// [XCDE] (ported from Monado II, MIT; LINUX-033) caption ownership shared by native desktop-exit dialogs.
#pragma once
#include <stdint.h>
#include "../cpu.h"

// Shared guest-visible strings for the title and System menus.
typedef struct {
    char row[32], options_row[32], title[32], body[96], help[96], options_help[96], confirm[16];
    int32_t no;
} DesktopExitStrings;
const DesktopExitStrings *xcde_exit_strings(void);

// The native MsgClient's result context is the endpoint carried by its packet.
// Register only while constructing an authored desktop-exit confirmation.
void xcde_exit_caption_begin(uint64_t context);
void xcde_exit_caption_end(uint64_t context);
void xcde_exit_caption_render(Cpu *c);
