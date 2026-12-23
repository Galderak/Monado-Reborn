# Test routes (FR-063)

A route is a recording of controller input: one line per change, `<frame> <buttons hex> <lx> <ly> <rx> <ry>`.
Buttons: A=1 B=2 X=4 Y=8 L=0x40 R=0x80 ZL=0x100 ZR=0x200 Plus=0x400 Minus=0x800, d-pad left / up / right / down =
0x1000 / 0x2000 / 0x4000 / 0x8000. Lines starting with `#` are comments.

- Record: `XCDE_INPUT_RECORD=tests/routes/my_route.txt build/xcde.exe targets` (play; every state change is written).
- Replay: `XCDE_INPUT_REPLAY=tests/routes/my_route.txt build/xcde.exe targets` (overrides the host input).
- With `XCDE_DETERMINISTIC=1 XCDE_FRAME_HASH=build/h.txt` you also get each frame's hash; compare two runs with
  `python tools/diag/hash_diff.py a.txt b.txt`. `scripts/drive_env.sh` wraps all of this (hidden window, captures, a save
  to start from).

`input_sample.txt` is a minimal example route (A, Plus and stick up on the title); it holds no game data. Routes that
load a save (`load_*`, `save_a`, `menu_*`, `battle_*`) expect `DRIVE_SAVE=<folder with save_0/>`.

## Loading a save without the menus (`XCDE_BOOT_SAVE`)

New test runs load their save in code, not through title and save-list presses (which land on the wrong slot when the
boot is slower or faster): `DRIVE_SAVE=<folder> DRIVE_SLOT=<n> scripts/drive_env.sh <route> <shots> <secs> <name>`
(`XCDE_BOOT_SAVE=<n>`: 0 = the game's autosave, 1.. = manual saves, 1 = file 00; the list's second row, the Monado
autosave, has no number; `XCDE_BOOT_STORY=1` for the Future Connected list). An empty slot ends the run with a FATAL. How it works: `runtime/hle/boot_save.c`,
`docs/dev/boot-save-notes.md`.

With the switch, **route frames, `XCDE_SHOTS` frames and `XCDE_EXIT_AFTER_SHOTS` count from the confirmed load** (route
frame 0), so boot time never shifts a route. Routes hold only the test input: `boot_idle.txt` (stand still),
`boot_spin.txt` (turn the camera right from 300), `boot_walk.txt` (`load_walk`'s circles from 300),
`boot_battle_arts.txt` (slot 2 of `save/`, a cave fight: target with L / R at 300, engage, then the d-pad and A use arts
every 3 s - the arts palette, its "!" badges and damage numbers; at the FPS option's 120 multiply its frames by 4). The old `load_*`
routes still press through the menus: don't combine them with `DRIVE_SLOT`.

Measured 2026-11-29 (deterministic, hidden, 1280x720, portable saves, slot 1 = Gaur Plain):

| Phase | Frames | Time (one run alone) |
|---|---|---|
| Boot, logos, Press Any Button, title, load list | load confirmed at presented frame 771 | ~15 s |
| Loading screen | route frames 0..~200 | ~8 s |
| Field up (location banner) | route frame ~250 | |
| Field, deterministic mode | ~9.5 fps | ~35 s per 300 frames |

The deterministic mode (`drive_env.sh` always sets it) turns off the vertex cache, occlusion culling, async render and
background shader builds for reproducible frames, hence the low field frame rate: expect long runs.

Real-time perf runs (2026-11-29, `build/bench/handoff/bench_vis.sh` with `BENCH_HIDDEN=1 BENCH_NOAUDIO=1
BENCH_WINDOWED=1 XCDE_BOOT_SAVE=2 BENCH_END=3000`, 4K Ultra, `fps=unlimited`, warm shader cache): the load is confirmed
at presented frame ~3690 (~16 s, the uncapped title spins fast), the field is up within ~2 s, and route frames
600-3000 take ~18 s: **35-41 s a run**, exit on the shot. Slot 2 = `bfsgame01` (Gaur Plain, cliff base). Slot 1 =
`bfsgame00` (Gaur Plain looking out over the open field, the grass-perf reference; the user's "save 2" = the second
row of the Load list, after the autosave) loads slower: field up at route
frame ~1000; route frames 1300-3600 with `BENCH_END=3700` take **~50 s a run**. Two runs of
`boot_walk` gave identical hashes on all 1344 frames. Runs in parallel share the GPU: fine for checks, never for
anything performance-related.
