// [XCDE] Test shortcut: XCDE_BOOT_SAVE=N loads save slot N straight from the title, in code. Test runs (routes,
// benches, tours) use it instead of menu input, so a slower or faster boot can never pick another slot.
//   XCDE_BOOT_SAVE=N    0 = the game's autosave, 1.. = manual saves (1 = file 00). The Load Game list has the Monado
//                       autosave as its second row (expanded_saves.c), so manual save N is list row N + 1
//   XCDE_BOOT_STORY=1   load from the Future Connected list instead of the main story (default 0)
// Only the game's own code runs: the title menu's idle state gets its Load Game row selected and confirmed (no
// input event), then the load list's idle state gets slot N selected and goes straight to the native load
// confirmation, which reads the save and starts the game exactly like a player's choice would. An empty or missing
// slot ends the run (FATAL), never a fallback to another save. Unset: no effect (both hooks return at once).
// Notes and addresses: docs/dev/boot-save-notes.md.
#include "../hle.h"
#include "../diag/diag.h"
#include "boot_save.h"

enum {
    TITLE_UI = 0x90, TITLE_UI_POINTER = 0x110, TITLE_ROWS = 0x44, TITLE_SELECTED = 0x7c, TITLE_INPUT = 0x88,
    TITLE_CONFIRM = 1u,
    LIST_UI = 0x130, UI_MODE = 0x8c, UI_TOTAL = 0x9c, UI_SELECTED = 0xa8, UI_MODE_LOAD = 1,
    ACTION_LOAD_STORY = 2,            // + story: 2 = main story, 3 = Future Connected (title dispatch table)
    EMPTY_FILE = 0x7fff,              // native record identity of an empty slot
    WAIT_FRAMES = 1200,               // idle-state calls to wait for the title rows / the save scan (~20 s)
};

static const uint64_t RECORD_IDENTITY = 0x7000284c00ull;  // (ui) -> file id | autosave << 16, selected record

static int slot = -2, story;          // -2: not read yet, -1: off
static int phase;                     // 0: wait for the title, 1: wait for the load list, 2: done
static int title_waits, list_waits;
static uint64_t anchor = UINT64_MAX;  // presented frame of the confirmed load: route frame 0

extern uint64_t renderer_present_count(void);

static bool active(void) {
    if (slot == -2) {
        const char *e = getenv("XCDE_BOOT_SAVE");
        slot = -1;
        if (e && *e) {
            char *end;
            long v = strtol(e, &end, 10);
            if (*end || v < 0 || v > 99) FATAL("[boot-save] XCDE_BOOT_SAVE=%s: expected a slot 0..99\n", e);
            slot = (int)v;
            const char *s = getenv("XCDE_BOOT_STORY");
            story = s && atoi(s) == 1;
            LOG("[boot-save] slot %d of the %s list, loaded from the title in code\n", slot,
                story ? "Future Connected" : "main story");
        }
    }
    return slot >= 0;
}

static bool range(uint64_t address, uint64_t bytes) {
    return address >= GUEST_LO && address < GUEST_HI && bytes <= GUEST_HI - address && !(address & 7);
}

// Native helper call with the same discipline as the other title / save hooks: nothing leaks into the hook site.
static uint64_t native_call(Cpu *c, uint64_t function, uint64_t x0) {
    Cpu saved = *c;
    uint64_t fpcr = rt_get_fpcr(), fpsr = rt_get_fpsr();
    if ((c->sp & 15) || c->sp < GUEST_LO + 0x400 || !range(c->sp - 0x400, 0x400))
        FATAL("[boot-save] invalid native helper stack\n");
    c->x[0] = x0;
    c->sp -= 0x400;
    guest_call(c, function);
    uint64_t result = c->x[0];
    *c = saved;
    rt_set_fpcr(fpcr);
    rt_set_fpsr(fpsr);
    return result;
}

// The opening logos and "Press Any Button" read the controller in code not hooked here, so until the title menu is
// up (phase 0) the input layer holds A in a 4-frames-down / 4-frames-up pulse: it skips the logos and passes the
// press screen as soon as the game accepts it, whatever the boot time. It stops the moment the title hook takes
// over, so the title menu and the save list never see input from here. Called once per input fill.
uint64_t xcde_boot_save_buttons(uint64_t frame) {
    if (!active() || phase != 0) return 0;
    static bool logged;
    if (!logged) {
        logged = true;
        LOG("[boot-save] logos / Press Any Button: A pulses until the title menu is up (frame %llu)\n",
            (unsigned long long)frame);
    }
    return (frame >> 2) & 1 ? 0 : 1;  // bit 0 = A
}

void xcde_boot_save_title(Cpu *c) {
    if (!active() || phase != 0) return;
    uint64_t sequence = c->x[0], ui = sequence + TITLE_UI;
    if (!range(sequence, 0x280) || LD64(sequence + TITLE_UI_POINTER) != ui) return;  // not the title menu
    int32_t want = ACTION_LOAD_STORY + story, row = -1;
    for (int i = 0; i < 7; ++i) {
        uint64_t r = ui + TITLE_ROWS + i * 8;
        if ((int32_t)LD32(r) == want && LD8(r + 4)) row = i;
    }
    if (row < 0) {
        if (++title_waits >= WAIT_FRAMES)
            FATAL("[boot-save] the title has no enabled Load Game row for the %s (no saves?)\n",
                  story ? "Future Connected" : "main story");
        return;
    }
    ST32(ui + TITLE_SELECTED, (uint32_t)row);
    ST32(sequence + TITLE_INPUT, LD32(sequence + TITLE_INPUT) | TITLE_CONFIRM);
    phase = 1;
    LOG("[boot-save] title: Load Game row %d confirmed in code (after %d idle frames)\n", row, title_waits);
}

bool xcde_boot_save_list(Cpu *c) {
    if (!active() || phase != 1) return false;
    uint64_t sequence = c->x[0];
    if (!range(sequence, 0x290)) return false;
    uint64_t ui = LD64(sequence + LIST_UI);
    if (!range(ui, 0xb0)) return false;
    if (LD32(ui + UI_MODE) != UI_MODE_LOAD)
        FATAL("[boot-save] the title opened a save list, not a load list (mode %u)\n", LD32(ui + UI_MODE));
    uint32_t total = LD32(ui + UI_TOTAL), row = slot ? (uint32_t)slot + 1 : 0;
    if (row >= total) FATAL("[boot-save] slot %d is outside the load list (%u entries)\n", slot, total);
    uint32_t before = LD32(ui + UI_SELECTED);
    ST32(ui + UI_SELECTED, row);
    uint32_t identity = (uint32_t)native_call(c, RECORD_IDENTITY, ui);
    if ((identity & 0xffff) == EMPTY_FILE) {
        ST32(ui + UI_SELECTED, before);  // not scanned yet or empty: leave the list as it was and wait
        if (++list_waits >= WAIT_FRAMES)
            FATAL("[boot-save] slot %d is empty (still empty after %d frames of save scan)\n", slot, list_waits);
        return false;
    }
    // (the list's rows moved once, with upstream's Monado autosave row: never load a save the caller did not name)
    if ((identity & 0xffffff) != (slot ? (uint32_t)slot - 1 : 0x10000u))
        FATAL("[boot-save] load list row %u holds file %u%s, not slot %d\n", row, identity & 0xffff,
              (identity >> 16) & 0xff ? " (autosave)" : "", slot);
    phase = 2;
    anchor = renderer_present_count();
    LOG("[boot-save] load list: slot %d (file %u%s) selected in code after %d frames; native load starts "
        "(presented frame %llu = route frame 0)\n", slot, identity & 0xffff, (identity >> 16) & 0xff ? ", autosave" : "",
        list_waits, (unsigned long long)anchor);
    diag_route_anchor(anchor);  // route frame 0 (diag_route_frame: replay, XCDE_SHOTS, XCDE_EXIT_AFTER_SHOTS)
    return true;
}
