# Boot to a save slot (`XCDE_BOOT_SAVE=N`): research notes

Goal: test runs load save slot N straight from the title in code (no menu input, no button timing). Rules for test
runs: the `recomp-test-runs` skill (claude-ai). Branch `feat/boot-save`. Evidence grades as in RECOMP_KNOWLEDGE
(static = read in the lifted code; nothing here is runtime-confirmed yet).

## Load chain found so far (static, 2026-11-29)

Save/load menu sequence (`seq`; its UI at `seq+0x130`, state handler as a member-function pair at `seq+0x38`,
next-state table at `0x7000b8e030..`):

1. **Confirm** `f_7000398330`: `f_70002839e0(ui)` returns the selected index (`ui+0xa8`, our
   `xcde_expanded_saves_capture` hook runs here) and stores it at `[[seq+0x10]+0x28] + 0x18de0`. Next state
   `f_7000398430`.
2. `f_7000398430`: waits on `f_70002839f0(ui)` (menu close / animation done). Next `f_7000398520`.
3. `f_7000398520`: save-system object at `seq+0x288`: `f_7000086e80(save, mode)` (mode from `seq+0x280` /
   `seq+0x27c`), `f_7000086ea0(save, 0)` starts the job. Next `f_7000398590`.
4. `f_7000398590`: polls `f_70000863f0(save)` until done. Next `f_70003985e0` (UI teardown), ...
5. `f_70003994c0` (same sequence family): reads the job result (variant at `save+0x1540a0`), and on success calls
   **`f_700054da90(game, data, flag)`**: start the game from loaded data. It broadcasts `MsgLoadGameRequest`
   (`f_700054df40`, synchronous send to subscribers; type registered lazily via `0x7000b85e50/e58`) and calls
   `f_70000afe10(game, data, flag & 1)`.

Other `MsgLoadGameRequest` posters (`f_7000116dd0`, async post with a 32-byte payload) are called from
`f_7000115380`, `f_70004b9c40`, `f_7000524f30`, `f_7000534330`: not yet identified (likely in-game reloads).

Title sequence code: around `0x700054a000..0x700054f000` (`game_seq_title.cpp` asserts in `f_700054a9b0`,
`f_700054be90`; `SeqTitle` name in `f_70001462c0`, `f_70004c5e90`, `f_700054c9b0`, `f_700054da90`).
`menu_seq_title.cpp` assert in `f_70003c2bb0`.

## Built and verified (2026-11-29, runtime)

`runtime/hle/boot_save.c` + 2 patches (`BOOT_SAVE_PATCHES` in `games/xcde/patches.py`) + one line in `hle/input.c`:

- **Logos / Press Any Button** (outer title sequence `game_seq_title`, `f_700054b7c0`): read the controller in code
  not hooked; `xcde_boot_save_buttons()` pulses A (4 frames down / 4 up) only while the title menu is not up yet.
  (`f_70000eab10` there is NOT an any-button query: a subsystem ready flag; forcing it built the menu request early
  and the screen stayed.)
- **Title menu idle** `f_70003c4710` (menu_seq_title; rows at `title+0x90+0x44`, 7 x {action, enabled}, selected at
  `+0x90+0x7c`, confirm = bit 0 of `+0x88`, cleared each frame by `f_70003c3c50`): row with action 2 (main story
  Load Game; 3 = Future Connected, unverified) selected and confirmed. Action dispatch `f_70003c51f0`, table at
  `0x70009d7176`: 0 ends with result 0 (Continue?), 1/2/3 sub-menus via `+0x1b0`, 4 options?, 5/6 results 3/4.
- **Load list idle** `f_70003970f0`: slot N written to `ui+0xa8`, identity from `f_7000284c00(ui)` (`0x7fff` =
  empty -> wait, then FATAL), then tail call to the load confirmation `f_70003986a0`.

Runs (deterministic, hidden, `scripts/drive_env.sh` with `DRIVE_SLOT`, `tests/routes/boot_idle.txt`, portable
saves): slot 0 -> autosave (canyon, 18:08), 1 -> file 0 (Gaur Plain, 16:43), 2 -> file 1 (18:04). Title menu up at
about frame 850, game running by about frame 950 (old menu route: about 2450). One run alone: field after ~23 s.

Speed finding: in the field a deterministic run makes only ~9.5 fps at 1280x720: `XCDE_DETERMINISTIC` turns off the
vertex cache, occlusion culling, async render and background shader builds (`exec.c`). Runs that do not compare
frame hashes should not use it (with the boot in code, timing no longer decides where a run lands).

Route anchor (2026-11-29): `diag_route_frame()` / `diag_route_anchor()` (`runtime/diag/diag.c`): with the switch,
the input replay, `XCDE_SHOTS` and `XCDE_EXIT_AFTER_SHOTS` count from the confirmed load; before it no replay input
and no capture. Verified: anchor at presented frame 771 in four runs, `boot_walk` x2 identical on 1344 frame hashes,
`boot_spin` turns the camera. Timings: `tests/routes/README.md`.

## Next (older notes, kept for reference)

1. Find the title menu's idle state (where it waits for Continue / Load Game / New Game) and how it creates the
   save/load sequence above (who sets `seq+0x288`, `seq+0x27c/0x280`).
2. Design: at the title idle state, with `XCDE_BOOT_SAVE=N`: write slot N where step 1 does, start the save job
   (step 3) and enter the polling state (step 4), so the game's own code does the rest. Alternative if the sequence
   object is not available there: drive the save object and `f_70003994c0`'s path from a runtime hook.
3. Slot numbering: native records (0 = autosave, 1..3 manual) vs the 100-record expanded list
   (`expanded_saves.c`): map N to the record identity the menu would store.
4. Fail loudly: empty slot / job error -> log + exit code, never a fallback save.

Scratch tools used: an NSO peek (strings, relocated pointers) and a per-function string/call lister over
`generated/main` (built on `tools/lifter/nso.py`); worth adding to `tools/research/` if they keep being useful.
