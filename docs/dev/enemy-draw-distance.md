# Enemy draw distance (T284): handoff

> **Retired 2026-12-07** (merge of upstream v21.0.0-pre2 into `custom`). Upstream's own "Monster draw distance"
> (`actor_distance`: 0.5x / 1x / 2x / 3x, T-ENEMY-DISTANCE) scales the same manager fields (+0xc8/+0xcc,
> +0xb8/+0xbc) at their reads; with both on the scales would multiply, so T284's option, its two map-setup patches,
> runtime/enemy_range.h and its test were removed. The talk-scene cap (`cutscene_enemy_range`) now holds
> `actor_distance` at 1x while a talk scene plays (`runtime/hle/graphics.c` `xcde_live_enemy_radius`). The notes
> below stay for the findings (where the game keeps the radii, the Ultra = 255 Future Connected radius, the perf runs).

Branch `feat/enemy-draw-distance` (off `custom`). Goal: an F1 / launcher option "Enemy draw distance" with Original,
High and Ultra, where Ultra still holds 120 fps in the field. Test save: the user's "save 2" = `XCDE_BOOT_SAVE=1`
(`bfsgame00`, Gaur Plain looking out over the open field).

## Status

| Step | State |
|---|---|
| 1. Find where the game keeps the enemy radius | done (below) |
| 2. Hook both managers, tiers, live F1 change | done in code, unit test tests/native/test_enemy_range.c (removed) passes |
| 3. Build release runtime + lasgame.dll | done (id `060c15f967dc0048`) |
| 4. Trace run: radii logged at map setup and on a live change | done |
| 5. Screenshots Original vs Ultra (same spot) | done: Ultra shows far enemies |
| 6. Perf: user's view, then Original / High / Ultra, visible fullscreen | done: Ultra holds 120 at save 2 |
| 7. Deploy to D:, user checks pop-in in play | deployed 2026-11-30 (`1c1a23c`, backup `backup-before-enemy-range\`); user tested, merged into `custom` |
| 8. Claw back the Ultra cost while running around | **next session** (see "User play test" below) |

## User play test (2026-11-30) and the next step

The option works in play. Running around with enemy distance **Ultra** and grass **Ultra**, fps drops from 120 to
**~90 in some spots** (the bench's standing camera spin at save 2 held 120: it does not cover running, where new
enemies keep spawning and more are alive at once). Next session: find where those frames go, then cut the cost.

Where to start:
- Reproduce first: a running route from save 2 (`boot_walk.txt` circles, or a longer straight run across Gaur Plain),
  visible fullscreen at the user's settings, Original vs Ultra, both with grass Ultra; find the spots under 120.
- Split game thread vs GPU: `[pace]` busy, the overlay's GPU numbers, the critical-path tools (`XCDE_CRIT`, catalog
  10.10) from the grass-spin work (`docs/dev/perf-grass-spin-handoff.md`). Spawning (model / animation / AI setup) vs
  steady cost of more live enemies (skinning palettes: the STG rename / hoist path, draws, shadows).
- Candidates: per-tier radius tuning (High 1.6x may already be the right default), keeping far enemies' AI / animation
  cheaper (a lower update rate beyond the original radius), spreading spawns across frames, and the recomp-knowledge
  catalog (5.3 LOD tuning, frame-ahead / async work) plus xcx-recomp's draw-distance notes.

## How enemies appear (static analysis, 2026-11-30)

- `bdat_common.bdat` `FLD_maplist`, one row per map: `ene_disp_r` (u8), `ene_release_r` (u8, despawn margin),
  `ene_release_h` (u8, height band), `npc_release_r` (50 everywhere; no code reads it by name). Field maps:
  `ene_disp_r` 80-120 (Colony 9 / Gaur Plain 80, Valak 120); every Future Connected map 255, including `ma5101`, which
  reuses Colony 9's `ma0101` geometry. 255 is the largest radius the game ships, so it is Ultra.
  Dump: `PYTHONIOENCODING=utf-8 python tools/tours/bdat1.py targets/romfs/bdat/bdat_common.bdat FLD_maplist`.
- The `poplist<map>` spawn tables have no distance of their own except `Radius` (a spawn point's scatter, often 0).
- Readers of the column names (string xrefs `0x70009afaa6` ene_disp_r, `...ab1` ene_release_r, `...abf` ene_release_h):
  - **Manager A** `f_7000101be0` (called from the map-event handler `f_7000102750`, vtable slot `0x7000b3e140`):
    `+0xc8` = disp, `+0xcc` = disp + release_r, `+0xd0` = release_h. No map: 90 / 100 / 30.
    Readers: `f_70000fee10` (every spawn point, every frame: `dist_xz^2 - Radius^2 < (+0xcc * point+0x50)^2` and
    `|dy| < +0xd0 * point+0x54`), `f_70000ff5a0` (+0xc8 -> a 10-bit spawn priority, `(r^2-d^2)/r^2 * 1000`).
  - **Manager B** `f_70001362f0` (handler `f_7000136780`, vtable slot `0x7000b40698`): `+0xb8` = (1.5 x disp)^2,
    `+0xbc` = (1.5 x disp + release_r)^2, `+0xc0` = release_h. Reader `f_70001348d0` (per object).
- No RTTI names for either class.

## Implementation

- `games/xcde/patches.py` T284: hooks at both setups' single epilogue (`ldr d8,[sp,#0x10]`, word `0xfd400be8`,
  `0x7000101d00` and `0x7000136428`), x19 = manager -> `xcde_enemy_range_setup(manager, kind)`.
- runtime/enemy_range.h (removed): tiers (High 1.6x capped at 255, never below the map; Ultra 255), manager layouts.
  Margin and height stay as authored.
- `runtime/hle/graphics.c`: records each manager's game values, writes the tier's. Live F1 change: rewritten from
  `xcde_graphics_finish` (game thread, per view per frame), only where the floats still hold what we wrote. The
  per-frame readers are deliberately not patched: a patched function loses the lifter's register locals.
- Option `enemy_range` = original / high / ultra in `graphics_options.h` (F1 and launcher "Detail" group, xcde.ini).
- Switches: `XCDE_ENEMY_RANGE=<factor>` (1-4, overrides the tier, for experiments past 255),
  `XCDE_ENEMY_RANGE_TRACE=1` (logs `[enemy-range]` lines at map setup and live changes),
  `XCDE_GRAPHICS_LIVE=<frame>:enemy_range=ultra` (live change at a frame, same path as F1).

## Risks to check

- More live enemies = game-thread CPU (AI, animation) and character draws; area grows with radius^2 (Gaur Plain
  80 -> 255 is ~10x the area).
- A cap on live enemies or a separate character culling distance could hide the effect.
- xcx-recomp (same engine family) crashed in a city at a larger field-object spawn offset: if a crash shows up,
  retest with this option alone first (TotK lesson).

## Build and run recipe

- Runtime: `PATH=/c/msys64/ucrt64/bin:$PATH .venv/Lib/site-packages/cmake/data/bin/cmake.exe build/cmake/release`
  (reconfigure after any patches.py change), then `--build build/cmake/release`; copy `build/xcde.exe` + `.pdb` into
  `build/bench/t284/` (the exe needs the DLLs of its cwd: `build/bench` or the portable's `build/`).
- Game library: `gamebuild_stage.py --dest build/gb_res5 --platform windows --link-file build/gamebuild/xcde_imports.a
  --pgo D:/Recomps/monado-fix-portable/build/gamebuild/pgo/monado.profdata`, copy `xcde_imports.a` into
  `build/gb_res5/build/gamebuild/`, then `gamebuild.py --root D:/Recomps/monado-fix-portable/targets --out
  build/gb_t284 --resources build/gb_res5`. GAMELIB_ID with T284: `060c15f967dc0048`.
- `XCDE_GRAPHICS_LIVE` frames are now route frames (from the confirmed load under `XCDE_BOOT_SAVE`, like
  `XCDE_SHOTS`; unchanged without it): `device.c`.
- Runs: `build/bench/handoff/bench_vis.sh` with `BENCH_EXE=t284 BENCH_GAMELIB=build/gb_t284/lasgame.dll`.
- Shader cache: on 2026-11-30 `--precompile-status` (cwd = portable, portable `build/` on PATH) said "needs
  preparing" for the D: exe too, so it was stale before this branch.

## Run log

**2026-11-30, build `060c15f967dc0048`, save 2 (`XCDE_BOOT_SAVE=1`): this spot's map row has `ene_disp_r` 100,
`ene_release_r` 5 (the title screen's map: 70 / 10).**

- Live check (`t284_live`, hidden 4K windowed, `boot_idle`, 47 s): `[enemy-range]` lines show both managers set up at
  100 on the map load, rewritten to 255 at route frame 1500 and back to 100 at 2400. Shots: on Ultra two enemies appear
  under the far trees (top right) that Original does not show. After going back to Original they were still there 9 s
  later: the game does not despawn enemies it already has just because the radius shrank (no harm; noted).
- Perf, visible fullscreen at the user's xcde.ini (1280x800 borderless, DLSS, `xcde_env.ini` STG_RENAME / STG_HOIST /
  FRAME_LAG), `boot_spin`, tier set live at 1300, measured route frames 1600-3600 (2000 frames), ~33-48 s a run:

| Run | Mean | p50 | p95 | p99 | max | frames > 8.6 ms |
|---|---|---|---|---|---|---|
| uncapped Original | 6.27 ms (160 fps) | 5.96 | 8.22 | 9.09 | 15.0 | 49 |
| uncapped High | 6.40 ms (156 fps) | 6.13 | 8.43 | 9.16 | 17.6 | 59 |
| uncapped Ultra | 6.61 ms (151 fps) | 6.26 | 9.08 | 10.10 | 14.7 | 172 |
| 120 cap Original | 8.39 ms (119 fps) | 8.33 | 8.36 | 8.47 | 73.8 | 8 |
| 120 cap Ultra | 8.35 ms (120 fps) | 8.33 | 8.45 | 8.85 | 10.7 | 31 |

  Ultra costs ~0.34 ms a frame on average here and holds 120 fps (overlay 120 FPS / 8.3 ms in the end shots).
  Only one place measured: denser maps (Satorl Marsh, Makna, Eryth Sea) or a crowded city may cost more.

Scripts (scratchpad, recreate from here): a live run sets `XCDE_GRAPHICS_LIVE="1500:enemy_range=ultra,2400:enemy_range=original"`
with shots at 1450 / 2350 / 3250; the perf runs set `XCDE_GRAPHICS_LIVE="1300:enemy_range=<tier>,1600:enemy_range=<tier>"`,
`XCDE_SHOTS=3600:...`, and average the `[pace] period` lines after the `[graphics-live] frame 1600` line.
