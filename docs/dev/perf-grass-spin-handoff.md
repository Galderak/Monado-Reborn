# Handoff: camera-turn performance with Ultra grass (2026-11-28)

Branch `perf/grass-camera-spin` (off `custom`). Goal (user): hold the FPS cap (60 or 120) while turning the camera
with the grass draw distance at Ultra; a proper code fix, no quick hacks; headless test runs of about 1 minute each,
no long runs.

## Cleanup (2026-11-29, end of the seventh session)

All recordings and profiling output of this work were deleted at the user's request: `build/bench/runs/` (run logs,
`XCDE_CRIT` recordings, CPU samples), `build/bench/shots/` (incl. the `mo_*` shimmer references), the shader dumps in
`build/bench/handoff/`, and the bench exe folders (`mrg`, `nat`, `bs`, `crit`, `envf`). Run names, folders and dump paths
mentioned below no longer exist; the numbers in this doc are what is left. Kept: the bench shader cache
(`build/bench/cache`), the game library `build/gb_test4` (id `92e9a97a5c3a0e3a`, matches the current exe) and
`build/gb_res4`, the D: backups, and the tools in the code (all off by default). The bench scripts now default to
`BENCH_EXE=cur`: before a run, `mkdir build/bench/cur` and copy `build/xcde.exe` + `xcde.pdb` into it (they stop with
a message when it is missing).

## Measurement rules (learned the hard way, 2026-11-29) - read before any perf run

1. **Reproduce the user's overlay first.** Before reporting any fps, run once the way the user plays and check the
   overlay (fps, GPU busy, waiting for GPU) matches their screenshot. If it does not, the setup differs: find out why
   before measuring anything else.
2. **How the user starts the game decides the switches.** `xcde_env.ini` (`XCDE_STG_RENAME`, `XCDE_STG_HOIST`,
   `XCDE_FRAME_LAG`) is applied **only by the launcher** (`Play Monado.bat` -> `xcde_launcher.exe`, `apply_env`).
   `Steam Monado.bat` starts `build\xcde.exe` directly: none of those switches are set, and the game never reads
   `xcde_env.ini` itself. The user played via the Steam bat on 2026-11-29 (`build\last_game.log` was a day old: the
   launcher rewrites it every start), so they saw the switches-off numbers: 85 fps / GPU busy 11.47 ms, reproduced
   here visibly with the switches off at 87 fps / 11.20 ms. With the switches (launcher): 114 fps / 8.03 ms.
3. **Perf numbers come from visible fullscreen runs at the user's settings** (`bench_vis.sh` without
   `BENCH_HIDDEN` / `BENCH_WINDOWED` / `BENCH_NOAUDIO`: fullscreen 4K, the user's FPS cap, audio, `xcde_env.ini`),
   with a screenshot of the overlay at the end of each run. Headless differs (standing, switches on: visible 8.65 ms
   median vs hidden windowed 9.60 ms): use it only for A/B direction, never for "fps you will see".
   **Fixed 2026-11-29 (`runtime/host/env_file.c`):** the game now reads `xcde_env.ini` itself, first thing in `main`
   (next to `XCDE_INI`, else `<install>` from `<install>\build\xcde.exe`, else `MONADO_DATA_ROOT`, else the working
   folder; variables already set win). Log line `[env] <file>: applied ...`. Verified like RecompLauncher's Steam
   shortcut (`build\xcde.exe --game <dump>` from another folder, no switches in the environment): all three applied,
   117 fps / GPU busy 7.88 ms visible at the open-field spot. Deployed to D: (backup `backup-before-env-file\`).
   Note for such tests: runs with `XCDE_INPUT_REPLAY` ignore the player's `xcde.ini` unless `XCDE_INI` names it
   (`settings_load`), so the first try ran at the 30 fps default.
4. **The user's "save 2" = the second row of the Load list = `XCDE_BOOT_SAVE=1`** (0 = autosave): Gaur Plain open
   field facing the stone arch and waterfall. Slot 2 is a cliff base.
5. Say which switches a number was measured with, every time ("switches on/off", frame lag on/off).

## Seventh session (2026-11-29): post-merge re-measure with a fresh cache

Build: runtime at `3c3cb63` (merge + `XCDE_BOOT_SAVE`) in `build/bench/bs/`, game library `build/gb_test4/lasgame.dll`
(id `92e9a97a5c3a0e3a`, portable PGO profile; needed for the boot-save hooks). Shader cache current (`404a9308`, no
translator change since the precompile). Headless 4K windowed, DLSS native, Ultra, uncapped, slot 2 loaded in code,
frame times over route frames 600-2900 (`tools/diag/rt_summary.py <log> <anchor+600> <anchor+2900>`, anchor = the
`presented frame N = route frame 0` line). Runner: `BENCH_EXE=bs BENCH_GAMELIB=<gb_test4 dll> XCDE_BOOT_SAVE=2
BENCH_END=3000 BENCH_HIDDEN=1 BENCH_NOAUDIO=1 BENCH_WINDOWED=1 bench_vis.sh tests/routes/boot_{idle,spin}.txt 150 <tag>
"fps=unlimited"`; switches off with `XCDE_STG_RENAME=0 XCDE_STG_HOIST=0`. Runs 35-41 s each.

**The reference place is slot 1** (`XCDE_BOOT_SAVE=1` = `bfsgame00`, the second row of the Load list: Gaur Plain looking
out over the open field; the user's "second save slot"). Slot 2 (`bfsgame01`) faces a cliff base and is much lighter:
not the reference. Slot 1 loads slower: field up at route frame ~1000; measure route frames 1300-3600, `BENCH_END=3700`,
~50 s a run.

| Slot 1, open field | median ms | p99 ms | pre-merge (`9b7c74e`, visible, same view) |
|---|---|---|---|
| standing, rename/hoist on (x2) | 10.79 / 10.68 | 12.26 / 12.56 | 10.6 / 11.4 |
| standing, off | 11.75 | 13.19 | 12.3 / 13.1 |
| turning (`boot_spin`), on (x2) | 9.82 / 9.79 | 13.30 / 13.08 | - |
| turning, off | 10.91 | 13.92 | 10.9 / 13.1 |

(Slot 2, cliff base, for reference: standing 7.5-8.2 ms with the switches, turning 9.6-9.7 / p99 13.5-14.2.)

- **The merge changed almost nothing in the open field:** ~93 fps standing with the switches (10.7 ms vs 10.6
  pre-merge), ~85 fps off. Turning averages ~102 fps (the turn sweeps through lighter views) with p99 ~13 ms (~76 fps).
  120 (8.3 ms) is held in neither case: the gap is ~2.4 ms standing.
- Rename/hoist still save ~1.0-1.1 ms (standing and turning), consistent across runs (noise ~0.1 ms here).
- Overlay in the field: GPU busy ~8.0-8.9 ms of a 10-11 ms frame, GPU ~79 %: CPU and GPU both matter (as in the
  third session: CPU and GPU take turns, frame lag off).
- Not done: a visible fullscreen confirmation (turning is clearly under 120 headless), GPU pass profile / CPU sampler of
  the turning case (next step to pick the fix), the D: deploy of this build (needs the new lasgame.dll + re-precompile check).

### Profile of the open field (slot 1, standing / turning, same session)

Presented-frame windows (profilers count presented frames, not route frames): the load anchor varied 3431-4526 between
runs, so use presented 5600-7000 (in the field for any anchor seen). Runs in `build/bench/runs/p_*`, `c_*`.

**Critical path** (`XCDE_CRIT=5600-7000`, ported this session: `runtime/kernel.c`, `tools/diag/crit_path.py`; the
recording adds ~0.7 ms a frame), per frame:

| | standing (11.4 ms) | turning (10.5 ms) |
|---|---|---|
| presenting thread 0x117 runs (game logic) | 3.75 | 3.39 |
| presenting thread waits for GPU | 1.60 | 1.55 |
| render thread 0x101 waits for GPU | 2.66 | 3.95 |
| render thread waits for the render worker | 2.43 | 0.65 |
| render thread runs | 0.72 | 0.66 |

Only ~4.6 ms of each frame is CPU work on the path; the rest is guest threads waiting for the GPU (directly or through
the worker, which itself sits in `vk_wait_seq` ~37 % of its time). No thread is saturated (sampler: 1.5 cores busy;
t83 0.39 cores, t80 0.35, vk-render 0.22). So: **GPU-bound, plus ~1.8 ms of CPU/GPU taking turns** (GPU busy ~8.9 ms
in a 10.7 ms frame). `XCDE_FRAME_LAG=1` (off by default) gave only 10.5 / 9.85 ms: something else still makes the
render thread wait for the GPU each frame (the `nvnSyncWait` path, `objects.c`; which fence is the next question:
tag the crit host waits with `wait_why`).

**GPU per pass** (`LARECOMP_GPUPROF_AT`, timestamps inflate the frame ~1.5x: 13.6-14.7 ms profiled vs ~8.9 busy;
shares are what count), standing:
- One G-buffer-format pass (5 colour targets, vs `72c4e77600`, ~31 draws, 2 segments): **3.4 ms (24 %)**: the Ultra
  grass draws themselves (the 2958-draw main geometry pass is 1.2 ms). Turning: 3.6 ms.
- DLSS at native (`tmp_upscale`): 1.5 ms (11 %).
- Writer passes without attachments (upstream's discard passes, ~30 a frame): 0.9 ms; 72 tiny 64x64 passes: 0.6 ms;
  depth-only passes (`0c`): ~0.8 ms.
- Idle gaps inside a frame's submissions: 0.17 ms (the turn-taking is between frames, not inside).

**Which wait (tagged recording, `crit_path.py --sites`, host waits carry `wait_why` + guest lr):**

| wait (guest call site) | lag off, stand | lag on, stand | lag on, turn |
|---|---|---|---|
| `nvnSyncWait` at `70005bd038` (frame-end limiter), GPU | 2.45 | 0.01 | 0.01 |
| same site, waiting for the render worker first | 2.35 | 1.98 | 0.53 |
| `nvnWindowAcquireTexture` at `700061293c` (frame begin `f_7000612830`) | 1.51 | 3.50 | 4.61 |

Frame lag moves the limiter's wait into the window acquire (2 swap textures: T255 `window_reuse.h` waits for the GPU
of the frame two back), so it gains nothing by itself. **The cause of the GPU idling:** with `LARECOMP_VK_PROF=1`
the render worker waits **~7 ms a frame on "rename ring"** (`rn_alloc`, exec.c), the worker blocks, submissions
stop, the GPU starves. Not capacity (a 108 MB ring changed nothing: ~0.3 MB written a frame, 2 wraps in ~1000
frames): `rn_alloc` waited whenever a chunk's last user was an earlier submission still in flight, i.e. ~3 times a
frame for fresh, non-overlapping bytes in the same 4 MB chunk.

**Fixed (T-STG-RING):** wait only when the head enters a chunk in a new lap (the previous lap's slices). Ring stays
32 MB (`XCDE_STG_RING_MB` override, shrunk to the room after the heap: ~108 MB with the 3220 MB heap); the rename
limits are unchanged. Result: 0 ring waits (17 wraps). Deterministic shots old vs new (slot 1, turning, route frames
1100/1130/1160, 4 wraps in the new run): pixel-identical.

(Headless runs, switches on: good for the before/after direction only. Visible at the user's settings, cap 120,
switches + frame lag on: median 8.65 ms, overlay 114 fps / GPU busy 8.03 ms; walking 8.50 ms, 120 fps.)

| open field, headless, uncapped, switches on | before | fix, lag off | fix, lag on |
|---|---|---|---|
| standing median / p99 ms | 10.7 / 12.4 | 9.42 / 11.02 | **8.73 / 10.76** |
| turning median / p99 ms | 9.8 / 13.2 | 8.45 / 11.29 | **8.06 / 11.13** |

Frame lag now pays ~0.4-0.7 ms; it is off by default upstream (effect corruption #171): a play-test decision.
Deployed to D: 2026-11-29 (runtime `6e7b6da`, `gb_test4` game library id `92e9a97a5c3a0e3a` + staged builder
resources, `XCDE_FRAME_LAG=1` added to `xcde_env.ini`; cache still current; backup `backup-before-ring-fix\`).

**GPU after the fix** (`LARECOMP_GPUPROF_AT=6000,6400,6800`, standing, frame lag on; runs `g_ultra` / `g_high`):
the earlier "grass pass 3.4 ms" was GPU idle from the ring stall inside that pass's interval. Now a profiled frame
is **~8.2 ms at Ultra, ~7.7 at High**; the grass draw (`72c4e77600`) is ~0.4-0.6 ms. Largest items (Ultra):
DLSS native 1.31 ms; **29 attachment-free writer passes 1.0 ms** (High 0.63), one draw each, almost all of it in two
draws of vs `72c2922800` (0.41 ms for 1476 vertices, 0.18 ms): shader cost or a barrier drain booked to them, not
yet known; skinned-mesh G-buffer passes `72c2938600` x6 0.56 ms.

**Writer draws, timed after their barriers** (`XCDE_GPUPROF_VS=72c2922800,72c2923800,72c292a400`, run `wr_draws`):
the 0.41 ms was mostly barrier drain. `72c2922800`: 2 draws (1476 / 1627 points) ~0.17 ms each; `72c2923800`: ~20
draws (61-691 points) 0.02-0.05 ms each, ~0.6 ms together (mostly fixed per-draw cost). They run every other frame
(none in the middle profiled frame): ~0.5 ms a frame on average. Shader dumps (`LARECOMP_SAVE_MSL=1`, run from a
scratch cwd so the annotated misses stay out of the bench cache): `build/bench/handoff/72c2922800_vs.glsl`. It is a
trivial scatter: per point, read 16 bytes at `cb0[17] + a1.w * 32`, write them back at +16 and the new position
(`a0.xyz`, `a1.x`) in front: one 16-byte load, seven 4-byte stores, no loop. **Hypothesis:** the cost is PCIe:
global memory is the guest heap imported from system RAM (`gmem_import`, VK_EXT_external_memory_host) and the
rename ring lives inside that import, so every 4-byte store is a small PCIe write (~10,000 per 1500-point draw
~ 0.17 ms); the skinned readers fetch the same data over PCIe. Not proven yet. A fix would be a device-local ring
(a second storage buffer; translator routing of ring addresses: a shader-signature change, users re-precompile)
or wider stores.
Left for 120 standing: ~0.4 ms; p99 ~11 ms in both: candidate (2), the Ultra grass draw cost.

**Candidates** (catalog: 2.7 hidden full waits, 1.x frame ahead (TotK `vk_ahead.c`), 5.3 game LOD tuning):
1. Find the per-frame GPU wait the render thread still makes with frame lag on (tag crit host waits with the wait
   reason / guest lr) and make it wait one frame behind: worth up to ~1.8 ms.
2. Grass draw cost at Ultra: per-draw GPU profile of `72c4e77600` (`XCDE_GPUPROF_VS`), then shader cost (fp16 alpha
   test, overdraw) or the Ultra density/radius curve (`grass_lod.h`).
3. Small: fold the 72 tiny passes / discard writer passes.

## Sixth session (2026-11-29): stale shader cache after the merge

**Next task: re-measure performance after the upstream merge** (none of the numbers below are current), with a fresh
shader cache. Load the `recomp-test-runs` skill first (time budget, per-run estimates, cache check).

**What happened.** After the merge the user saw a shimmer along cliff bases while turning (tan 2x2 specks in the
grass at the cliff edge, new positions every frame). Cause: **a stale precompiled shader cache**, not a code bug.
Since upstream #272 (issue #261, `runtime/nvn/vulkan/shaders.c` `vk_spirv`), a SPIR-V cache miss during gameplay is
compiled **unoptimized (O0)** under a separate key and stays that way. The merge changed the translator (#283), so
every shader missed the cache precompiled for the old translator; at O0 the fp16 grass shaders round differently and
alpha edges flip. The user re-precompiled; verified clean (cliff-strip flicker 18.63 vs 20.55 speckled, 18.88 pre-merge).
A file-level bisect pointed at #283's `translate.c`, but *any* change to the translator's output brought the specks
back, whatever it meant: that pattern is the stale-cache signature. (Also ruled out along the way: the merge's
default-on switches, resolution caps, rename/hoist, cliff batching, texture-upload sampling, descriptor reuse.)

The fifth session's "captures no longer identical run to run" was measured on the same stale bench cache. Re-check
it with the fresh cache before bisecting upstream's draw paths.

**Before every run: check the cache is current** for the build under test, for the bench and for the D: portable.
- `cd D:/Recomps/monado-fix-portable && <exe> --precompile-status D:/Recomps/monado-fix-portable/targets`. Run it
  **from the portable folder**: its `xcde.ini` / `xcde_env.ini` are signature inputs, and from `build/bench` it says
  "stale" even when current.
- Stale: ask the user to re-precompile (launcher), or `<exe> --precompile <targets>` (~90 s full).
- Bench: `build/bench/cache` now holds the user's fresh cache (signature `404a9308d39a34e7`, copied 2026-11-29),
  current for `build/bench/mrg/xcde.exe` and the D: deploy. After a translator change, refresh it the same way
  (copy `spirv.pack`, `spirv.idx`, `vk_pipelines.bin`, `variants.bin`, `precompile_done.txt` from the portable when
  the exes match) or precompile for the bench.
- `LARECOMP_VK_OPT=1` forces optimized compiles on misses (diagnostic: slower first frames).
- In a run log, `[shader] spirv cache: N hits, M compiled` appears every 50 misses: no such line means < 50 compiles.

**State of builds**
- Branch at `27af3e4` (merge + re-timed `load_spin_slot2`). No code changes this session (a NaN-safe-math experiment
  in `translate.c` was reverted; it made no difference).
- D: portable: runtime `27af3e4`, `gamebuild/lasgame.dll` from `build/gb_test3` (id `7ee336c335c45ef7`, built with the
  portable's older PGO profile: no `llvm-profdata` here), shaders precompiled 2026-11-29, `xcde_env.ini` has
  `XCDE_STG_RENAME=1` / `XCDE_STG_HOIST=1`. Backup of the pre-merge deploy: `backup-before-upstream-merge\`.
- Bench exe folders (the only ones left; `bench.sh` and `bench_vis.sh` now default to `mrg`; the pre-merge `base`,
  `diag` and `test` exes and all older runs/shots were deleted 2026-11-29: they no longer match the deployed game
  library): `mrg` = current branch build; `nat` = pre-merge `d3370e3`, run with
  `BENCH_GAMELIB=C:/Users/Galderak/Documents/Development/Monado-Reborn/build/gb_test2/lasgame.dll`. Note: the bench
  cache is optimized for the *merged* translator only, so `nat` runs now compile at O0 (precompile for it first if you
  compare against it).

**Tools added**
- Route `tests/routes/load_spin_slot3.txt`: loads the newest save (the user's slot 3, Gaur Plain facing a cliff base)
  and spins from frame 2600. Deterministic: title menu ~1500, save list ~1760, field by ~2450.
- `build/bench/handoff/bench.sh` takes `BENCH_GAMELIB=<dll>` (gitignored, like the rest of that folder).
- `build/bench/handoff/flicker_shots.py <outdir> <first> <last> <tagA> <tagB> [box]`: second temporal difference
  `|f(t+1) - 2f(t) + f(t-1)|` over consecutive deterministic shots (cancels steady panning, keeps shimmer); default box
  is the cliff strip `0,780,2400,900` at 4K; writes heat maps and a flip-book GIF. `zoomtags.py` (crops one frame from
  several runs), `pixdiff_shots.py` (pixel diff). Run with the repo `.venv` python (PIL only, no numpy there).
- Reference shots kept: `build/bench/shots/mo_old` (pre-merge), `mo_new` (speckled), `mo_fresh` (fixed), frames 2640+.

**Measured run times (deterministic capture, `load_spin_slot3`):** boot to frame ~2060 (title menus) ~29 s, field to
2640 ~20 s, each 4K PNG ~1.1 s: 8 shots ~65 s per run, 20 shots ~78 s. A runtime-only rebuild is under a minute; a game
library build is ~2.5 min (only when `tools/build/game_id.py` inputs change).

**For the perf re-measure**
- The real-time visible routes `load_stand_slot2` / `load_standspin_slot2` are **not re-timed** for the current saves:
  probe them first, and check a screenshot of where each measured run is (third session: numbers were once taken in
  the wrong place).
- Another session is building `XCDE_BOOT_SAVE` (direct load from the title into slot N) in
  `.claude/worktrees/boot-save` (branch `feat/boot-save`). Once it lands, use it instead of menu presses (saves ~50 s
  a run and removes the route re-timing problem).
- Compare: merged build with rename/hoist on vs off, and against the pre-merge numbers in the tables below (only with
  a fresh cache on both sides).
- Open, not started: a boot-time warning when the cache is stale, and/or re-optimizing O0 shaders in the background
  (possibly an upstream issue: O0 SPIR-V renders differently here, not just slower); the critical-path port
  (`XCDE_CRIT` from `../Monado` `1d6a8c7`); FMA detection via cpuid in `runtime/hle/foliage_build.c`.

## Fifth session (2026-11-28, night): upstream merged

- `main` = upstream `4e1a943` (draw batching / MDI, scoped barriers, EDS3, discard passes without attachments, repeat-draw
  fast path, per-stage descriptor reuse, PGO refresh, collision BVH, FSR4). Merged into `custom` (`88b7d22`), then
  here (`508bce0`). Four rename/hoist fixes for upstream's new paths are in that merge commit's message
  (descriptor reuse generation on redirect, fast path and MDI look-ahead vs pending slices, `pass_is_discard` / `open_rt`
  in `RnCtx`).
- **All numbers below are from before the merge.** Upstream claims 79 -> 107 fps on its own: re-measure before the
  next optimisation (and with upstream's PGO: no `llvm-profdata` here, so the verification game library
  `build/gb_test3/lasgame.dll`, id `7ee336c335c45ef7`, was built with the portable's older indexed profile).
- **Routes:** the title flow takes longer with the portable's saves of 2026-11-28 (autosave at Jabos Rock, 17:47).
  `load_spin_slot2` is re-timed for deterministic runs (save list ~1760, Gaur Plain by ~2450, spin from 2600).
  `load_stand_slot2` / `load_standspin_slot2` (real-time, visible) are NOT re-timed: probe them before use.
  Deterministic field captures run at ~5-8 fps: frame 2850 takes ~2.5 min.
- **Verified (deterministic, `load_spin_slot2`, frames 2550 / 2700 / 2850, Ultra):** rename + hoist engage (32,768
  writers renamed, all hoisted); `XCDE_GRASS_NATIVE=check` 0 differences (~457,000 writes a frame); pictures correct
  (Shulk and Reyn normal, no black grass).
- **New: captures are no longer identical run to run.** Switches off vs check mode (which draws the same) differ in
  1.5-1.9 % of pixels, almost all by a few levels, as sparse specks in the near grass; switches on vs off differ the
  same way. Before the merge the same comparison was pixel-identical. Likely one of upstream's new draw paths (MDI,
  fast path, #261 async draw skip): bisect with their switches (`XCDE_MDI_BATCH=0`, `XCDE_FAST_DRAW=0`) before using
  pixel identity as the rename/hoist check again.
- Native tests on Windows: see GOTCHAS for the environment-only failures (objidl `-Werror`, `test_prop_lod`,
  shaderc DLL path).

## Third session (2026-11-28 evening)

**The numbers further down were measured in the wrong place.** `load_spin_slot2` presses the Load menu at fixed
frames; in real-time runs it loaded the autosave (a canyon on Bionis' Leg), only the deterministic captures reached
Gaur Plain. In the real field (the user's screenshot: standing still, 4K, DLSS native, Ultra, cap 120) it ran at
47 fps, GPU 18.5-22.7 ms a frame. Hidden window, windowed mode, audio and the overlay made no difference.

Fixed (`9b7c74e`, T-VC-SPAN): the vertex cache made ~45 overlapping device-local entries for one CPU-written 2.3 MB
stream the game binds at sliding offsets, and copied every written page into each (~83 MB over PCIe a frame). Ranges
are now rounded to whole 1 MB chunks and a miss reuses a containing entry. `XCDE_VC_DUMP=<frame>` lists the entries.

Field, standing still, 4K Ultra, DLSS native, visible fullscreen (median / p99 frame ms, frames 1900-2850):

| Build | median | p99 | GPU / frame |
|---|---|---|---|
| `13b1a1a`, switches off | 21.1 | 26.6 | 18.5-22.7 |
| `9b7c74e`, switches off | 12.3 | 13.1 | 9.8 |
| `9b7c74e` + `XCDE_STG_RENAME=1 XCDE_STG_HOIST=1` | 10.6 | 11.4 | 8.6 |
| same + `XCDE_FRAME_LAG=1` | 9.9 | 11.0 | 7.5 |
| `9b7c74e`, switches off, DLSS Quality | 10.3 | 11.1 | 9.7 |

Camera turning (`load_standspin_slot2`, frames 2450-3200): 18.6 / 41.4 -> 10.9 / 13.1 ms (switches off).

What is left between ~10 ms and 8.3 ms:
- **CPU (game render thread t83):** with frame lag the CPU side is the limit (~10 ms a frame). Half of t83 is one
  game function, `f_700065e9f0`: the MPF grass instance builder (per instance: cell hash jitter, sinf / cosf through
  import stubs, a loop over bender points with distance tests, writes to the per-draw instance stream). Ultra's 3x
  radius makes it 9x the work. Candidate: a native replacement (T-FOLIAGE-HLE), four loop variants in one function.
- **GPU:** 8.6 ms with rename/hoist: G-buffer pass 1.6 ms, DLSS (native) 1.3, grass segments ~0.8 (the grass
  transform-feedback writers still break passes, T136), the rest spread over ~300 passes. It hardly scales with
  resolution (Quality: 9.7 vs 9.8 ms), so per-pass / per-draw fixed costs dominate.
- **CPU and GPU take turns** without frame lag (~2 ms a frame serial). `XCDE_FRAME_LAG=1` overlaps them but is off by
  default upstream (`9fc1ebd`, effect corruption #171) and raised GPU time without the switches.

Tools: `build/bench/handoff/bench_vis.sh` (visible fullscreen, reads the portable's `xcde_env.ini` like the
launcher), routes `tests/routes/load_stand_slot2.txt` / `load_standspin_slot2.txt` (later presses). The sampler now
names guest functions inside `lasgame.dll` (`4705974`). Check a screenshot of where every measured run is.

**Status (second session, 2026-11-28): implemented, behind switches.** `XCDE_STG_RENAME=1 XCDE_STG_HOIST=1`: the
skinning palette writers are renamed into a scratch ring and run ahead of the scene pass (section "Result" below).
Gaur Plain 4K Ultra, camera turning: mean 113 -> 140-142 fps uncapped, 119 fps at the 120 cap. Deterministic captures
pixel-identical to the switches off: `load_spin_slot2` frames 1800-2400 (grass, Shulk and Reyn) and `battle_b`
3000-3800 (with this save it walks a canyon path: skinned characters, no combat). Not covered yet: a real battle and
cutscenes - `new_game_h` does not work with the bench (with the portable's saves it ends in the Load menu, with an
empty profile at an "XC2 Player Bonus" prompt the route does not expect). Next: the user plays with both switches in
the portable's `xcde_env.ini` (battles, cutscenes), then on by default; the remaining frames over 8.3 ms (see "Left over").

**Deployed for play testing (2026-11-28 15:44):** the build of `13b1a1a` is `D:\Recomps\monado-fix-portable\build\xcde.exe`
(game id `e32f0707aebab9b5` matches the folder's `lasgame.dll.id`), and the folder's `xcde_env.ini` ends with
`XCDE_STG_RENAME=1` / `XCDE_STG_HOIST=1` (the launcher's Diagnostics tab may rewrite that file). The previous exe and
ini are in `D:\Recomps\monado-fix-portable\backup-before-stg-hoist\`. The user is testing with `Play Monado.bat`:
ask what they saw (fps when turning in grass; characters stretched / exploding / flickering in fights and cutscenes;
black grass flashes) before turning the switches on by default.

## Result (T-STG-RENAME / T-STG-HOIST)

Three parts, each its own commit:
1. **Translator proof** (`translate.c` `vstore_analyze`, `ShaderInfo.vstore_*`, `tests/native/test_translate_vstore.c`):
   a vertex program whose straight-line code (to its first unconditional EXIT; the self-branch padding after it is
   ignored) stores only through the IADD.CC / IADD.X pair over a storage buffer's driver-cbuf entry plus
   `k * VertexIndex + c` gets slot, stride and byte range. Proves the eight palette writers (stride 48, slots 0 and
   2) and nothing else in Gaur Plain. `XCDE_VSTORE_DEBUG=1` logs results and why a program fails.
2. **Renaming** (`exec.c` "T-STG-RENAME", `XCDE_STG_RENAME=1`): 32 MB ring committed after the heap and imported with
   it (`rn_ring_want` in `gmem_info`; off when there is no room, the import does not cover it, or the heap grows into
   it). A proven writer stores into its own slice; later draws that only load that buffer (exact binding) read the
   newest slice; anything else that could see the real range first gets the pending slices copied back in order
   (`rn_flush`, mirrors refreshed), and every submit does. ~3 write-backs a frame.
3. **Hoist** (`exec.c` "T-STG-HOIST", `XCDE_STG_HOIST=1`): a renamed writer whose vertex streams sit on pages the
   GPU never wrote goes into a per-submission "pre" command buffer (submitted upload, pre, main), recorded through
   `draw_` with the pass state swapped (`RnCtx`); the game's 0x21 barrier after it ends no pass when nothing in the
   main buffer wrote memory since the last barrier. In Gaur Plain every renamed writer is hoisted.

Measured (same exe, same session, 4K windowed, frames 1700-3500 of `load_spin_slot2`):

| Run | mean | p50 | p90 | p99 | frames > 8.6 ms |
|---|---|---|---|---|---|
| switches off | 8.82 ms (113 fps) | 8.66 | 9.91 | 11.65 | 51.8 % |
| rename + hoist, uncapped | 7.06 ms (142 fps) | 6.80 | 8.16 | 10.55 | 5.2 % |
| rename + hoist, cap 120 | 8.42 ms (119 fps) | 8.33 | 8.80 | 10.84 | 14.9 % |

Left over: the grass transform-feedback writers (`72c293a800`, `72c292a400`) still break passes (T136; their
readers use the device-local T175 mirror, so host-memory renaming does not fit them); the GPU time of the pre buffer
is not in the T260 frame timestamps (dynamic resolution sees a little less GPU time); the first hoisted writers
compile attachment-free pipeline variants (one run of the title route desynced on those build waits, the rerun was
fine).

## Uncommitted state

| What | Where | Keep? |
|---|---|---|
| `XCDE_GRAPHICS_LIVE` accepts `grass_lod=<low..ultra>` (same path as F1: `xcde_foliage_set_preset`) | `runtime/hle/graphics.c` | yes, test hook |
| Route: load the 2nd save slot (Gaur Plain), spin the camera right from frame 1600 | `tests/routes/load_spin_slot2.txt` | yes |
| `XCDE_HOIST_LOG=<from>-<to>`: one `[hoist]` line per draw / barrier / inline uniform update / buffer copy / clear / dispatch in those frames, with the ranges each touches (`hoist_log_on`) | `runtime/nvn/vulkan/exec.c` | yes, diagnostic (off by default) |
| `ShaderInfo.uses_gmem_load`: the shader reads global memory (LDG, ATOM); `uses_gmem` alone covers loads and stores. No GLSL change, shader cache stays valid | `runtime/nvn/maxwell/translate.c`, `shader.h` | yes |
| Offline check: per writer "free" (plain hoist) / "WAR" (needs renaming) / "RAW" (no hoist), and its consumers | `tools/diag/hoist_check.py` | yes |
| Bench runner, experiment diffs, writer shader GLSL, one-frame draw/barrier trace | `build/bench/handoff/` (gitignored) | reference |
| Bench folder: copy of the portable's shader cache + DLSS DLLs, `base/xcde.exe` (= portable exe), `test/xcde.exe` | `build/bench/` (~2.4 GB) | delete when done |

## How to run a measurement (headless, ~75 s)

The portable's game files on D: cannot be reached through the repo's `targets` junction from the Claude Code
environment (Windows: "untrusted mount point"), so `drive_env.sh` / `rt_run.sh` fail with `cannot load
targets/exefs/main`. `build/bench/handoff/bench.sh` passes `D:/Recomps/monado-fix-portable/targets` to the exe
directly, uses `build/bench` as cwd (its own cache copy), a fresh copy of the portable's save and an ini made from the
user's `xcde.ini` (windowed 3840x2160) plus overrides. Run the Bash tool with the sandbox disabled (the game must read D:).

```bash
H=build/bench/handoff
# baseline exe (build/bench/base), Ultra, uncapped once in the field (frame 1550), exit at frame 3600:
XCDE_FPS_AFTER_FRAMES=1550 BENCH_END=3600 bash $H/bench.sh tests/routes/load_spin_slot2.txt 150 ultra_a "grass_lod=ultra;fps=unlimited"
# a new build: cmake into build/xcde.exe, copy it (+ .pdb) to build/bench/test/, then BENCH_EXE=test
# GPU time per pass: LARECOMP_GPUPROF_AT=2000,2300,2600,2900,3200 ; CPU sampler: XCDE_SAMPLE=2000:3400 XCDE_SAMPLE_OUT=<file>
# frame-time summary:
.venv/Scripts/python.exe tools/diag/rt_summary.py build/bench/runs/ultra_a/game.log 1700 3500
```

Pitfalls found on the way:
- The exe must be named `xcde.exe` (lasgame.dll imports from it), hence the `base/` and `test/` folders.
- `XCDE_SHOTS` splits on `:`, so shot paths must be relative (no `C:`). Max ~32 shots a run.
- With `fps=120/unlimited` from the start, the title runs faster and the route's button presses come too early:
  always use `XCDE_FPS_AFTER_FRAMES=1550`.
- A changed shader source compiles fresh during the load and the load runs past frame 1550 (the run then measures the
  loading screen: 500+ fps, 14 GPU marks a frame). Run once to warm the cache, then measure.
- Skipping the writers from the start hangs the loading screen (the load needs them).
- Build: `PATH=/c/msys64/ucrt64/bin:$PATH .venv/Lib/site-packages/cmake/data/bin/cmake.exe --build build/cmake/release`
  (no cmake on PATH; the release build is `MONADO_RELEASE=ON`, game code from the portable's `gamebuild/lasgame.dll`).

## Baseline (4K windowed, DLSS at native, the user's settings, Gaur Plain, camera turning)

| Grass | median frame | p99 | avg FPS | frames > 40 ms |
|---|---|---|---|---|
| High (default) | 8.10 ms | 9.89 ms | ~120 | 0 |
| Ultra | 8.40 ms | 11.54 ms | ~113 | 0 |
| Ultra, switched live from High at frame 1800 | 8.45 ms | 11.97 ms | same | 0 |
| Ultra, cap 120 | 8.49 ms | 11.86 ms | 101-119 | 0 |

60 FPS is never at risk on this PC (RTX 4090); 120 is not held. The user's reported drops to ~40-50 FPS were in
sessions that still had `XCDE_UI_EDGE_LOG=1` (100,000 trace lines in 57 s, 1920x1200, 60 cap); that setting is gone
from the portable's `xcde_env.ini`. The user said not to pursue it further.

## Where the time goes

- **GPU-bound.** Game thread ~2 ms busy a frame (same at High and Ultra: the guest's grass patch selection is not the
  cost); vk-render ~0.26 cores, vk-record ~0.15. GPU frame 7.4-9.1 ms (gpuprof first-to-last, no idle).
- **~45 "writer" draws a frame cost ~2.5 ms of GPU time.** Vertex shaders `72c2920c00 / 72c2921000 / 72c2921600 /
  72c2921c00` (fs 0, rasterizer discard, point lists of 3-475 points) store into the 384 KB buffer `7263f11400` (it
  has a T197 store mirror). Correction from the hoist measurement: most readers are not grass but skinned-mesh draws
  that load it as a storage buffer (48 bytes a point = a 3x4 bone matrix); a few fetch it as vertex streams. Each comes as a pair: a second draw of the same
  program writes `7263f6f130 +384000` (a T-STG-WRITERS writer). They run in both the depth prepass (0 colour targets)
  and the G-buffer pass (5 colour targets).
- **The game brackets every pair with its own barriers** (trace: `build/bench/handoff/wlog2.txt`):
  `BARRIER 0x1` (ORDER_PRIMITIVES) -> writer pair -> `BARRIER 0x21` (ORDER_PRIMITIVES | INVALIDATE_SHADER) -> readers.
  Vulkan cannot express a shader-write -> vertex-fetch dependency inside a render pass (dynamic rendering, even with
  local_read: framebuffer-space stages only), so each barrier ends the pass and the scene pass restarts.
- **Store address** (`build/bench/handoff/writer_72c2921c00.glsl`): `cb0[17]` (64-bit, constant buffer 0 offset
  0x110) + `gl_VertexIndex * 48`, three 16-byte stores per point. So each draw's write range is predictable:
  `[cb0[0x110] + first*48, cb0[0x110] + (first+count)*48)`.

## Experiments (all reverted; diffs in `build/bench/handoff/`)

| Experiment | GPU frame | FPS | Verdict |
|---|---|---|---|
| Baseline | 7.4-9.1 ms | 104-125 | |
| Grass transform-feedback writers (`72c293a800`, `72c292a400`) without pass breaks | 7.1-7.9 | ~same | small (~0.6 ms) |
| Writers store straight into the device-local mirror (write-through: GMap/GFast for vertex STG), no 384 KB copy after each | 7.7-8.1 | same | copies were not the cost |
| Writers store only to the mirror (no heap/PCIe stores) | 7.6-7.7 | same | heap stores not the cost |
| **Skip the 72c2921 writers (test, wrong pictures)** | **4.9-5.8** | **145-170** | upper bound |
| **Writers kept inside the scene pass, no breaks (test, races)** | **5.7-6.0** | **140-160** | the breaks are the cost |
| No attachment barrier at those breaks | 7.6-7.8 | same | not it |
| No memory barrier at those breaks (pass still restarts) | 7.1-7.7 | 113-133 | ~0.3 ms |
| Writers in an attachment-free pass (one 4K scene restart per writer instead of two; worked: 305 empty passes) | 7.6-7.8 | same | not it |

Conclusion: the cost is the scene render pass being interrupted ~90 times a frame (end + restart), not the copies,
the barriers or which targets the writer pass opens.

## Hoist measurement (option 1, step 1)

Run (66 s, exits normally; build/bench `test/` exe with the log):

```bash
XCDE_HOIST_LOG=2400-2402 BENCH_EXE=test XCDE_FPS_AFTER_FRAMES=1550 BENCH_END=2500 \
  bash build/bench/handoff/bench.sh tests/routes/load_spin_slot2.txt 120 hoist_log2 "grass_lod=ultra;fps=unlimited"
R=build/bench/runs/hoist_log2; grep "\[hoist\]" $R/game.log | sed 's/^.*\[hoist\]/[hoist]/' > $R/hoist.txt
.venv/Scripts/python.exe tools/diag/hoist_check.py $R/hoist.txt --verbose
```

The checker splits each frame into segments with the same colour 0 / depth targets (the pass the writers interrupt
today) and asks, for every writer, what moving it to the start of its segment would break. Write range: the writer's
`sb0.0` from `first*48` to `(first+count)*48` (`--stride`; 48 is verified only for `72c2921c00`). Reads: the storage
buffers of draws with `uses_gmem_load`, and the vertex-stream ranges each draw fetches.

Results (frames 2400-2402, same in all three; ~1110 draws and ~313 passes a frame):

| Segment | Passes today | Writers | WAR (renaming) | free | RAW |
|---|---|---|---|---|---|
| G-buffer (8 colour targets) | 71-74 | 35-37 | 33-35 | 2 | 0 |
| depth-only (the prepass) | 28 | 14 | 13 | 1 | 0 |
| depth-only, earlier | 15 | 7 | 6 | 1 | 0 |
| writers only, 8 targets (`72c2922800` -> `72c2923800`) | 20 | 20 | 0 | 2 | 18 |

- **Every writer stores from index 0.** Each batch refills the same scratch (`7263f11400`, and `7263f6f130` for the
  second draw of the pair) from the start, so the game's `BARRIER 0x1` before each writer is real: a plain hoist
  would hand earlier draws the wrong data (T133 / T136 pattern).
- **No writer in the three costly segments reads anything an earlier draw of its segment writes.** All conflicts are
  WAR against the previous batch's readers. Renaming (a slice of its own per writer) removes them: ~114 of the ~313
  passes a frame, matching the ~2 ms measured before. Scratch needed: ~230 KB a frame.
- **The writer-only segment is a real chain.** `72c2923800` loads (`uses_gmem_load`) what `72c2922800` just wrote to
  `7265f03e00`; leave it as today (20 restarts).
- **How consumers read** (frame 2400): mostly as storage buffers (`gm`, `sb0.0`); `72c2921000`, `72c292a400` and
  `72c293a800` output is also fetched as vertex streams (`vb1` stride 24, `vb2` stride 32), so those writers do not
  all use a 48-byte stride. Some consumers sit in later segments under other targets (42 draws after `72c2921000`):
  after the pass the real guest range must hold the last batch's values (copy back, or leave the last batch
  un-renamed).
- **The address is Monado's to redirect.** The writer's store base `cb0[0x110]` is `st.sbuf[0][0].addr`, written by
  `cbuf_info` into the driver constant buffer (`exec.c` near "Constant buffer k of a stage"); consumers get their
  storage addresses the same way. Shaders address the whole `HEAP_MAX` range (`maxwell_gmem_size`), so a renamed slice
  inside the imported range needs no shader change; vertex-stream consumers just get another binding.
- **Inputs are safe to record early:** constant buffers are copied when a draw is recorded (`cbuf_info` ->
  `guest_copy`), so an inline `UpdateUniformBuffer` later in the pass cannot leak into a hoisted writer. No CPU
  copy, buffer clear or dispatch appeared inside the costly segments.
- Writer shader check: `72c2921c00` only stores (no gmem loads); `uses_gmem_load` now tells this per program.

### Corrections after a closer look (same session)

The checker first took a transform-feedback writer's write range from `sb0.0`; it writes its capture buffer (the
`xfb` field). Fixed in `hoist_check.py`, which now also prints, per writer, its kind, its consumers inside / after the
segment (and how they read), and what writes its range next. GLSL of the writers (`LARECOMP_SAVE_MSL=1`, needs a
`build/glsl` folder under the bench cwd: `mkdir -p build/bench/build/glsl`):

| Program | Kind | Stores at |
|---|---|---|
| `72c2920c00`, `72c2921000`, `72c2921600`, `72c2921c00` | palette writer: stores only (12 word stores), no gmem loads | `cb0[17]` (sb0) + `gl_VertexIndex * 0x30` + 0 / 16 / 32: exact range `[sb0 + first*48, sb0 + (first+count)*48)` |
| `72c2922800`, `72c2923800` | loads and stores (the writer-only chain, seg 7) | `cb0[17]` based, no `gl_VertexIndex` |
| `72c292a400`, `72c293a800`, `72c291df00` | transform feedback emulated with stores (`xfbp`), 24 / 16-byte records | the capture buffer (`7263f11400` for the grass) |

Frame 2400 by segment:
- **Depth prepass (seg 27): 14 palette writers**, every consumer a storage-buffer load inside the segment, nothing
  reads their output after it.
- **G-buffer (seg 9): 28 palette writers + 7 grass transform-feedback writers at the end.** Palette consumers: storage
  loads inside the segment; the last pair's second writer (`72c2921000`, `7263f6f130`) also has 42 consumers after the
  segment (storage loads and `vb/24` fetches). The grass writers then overwrite the start of `7263f11400` (palette
  bytes): the order of writes into that buffer matters.
- **Seg 8 (depth only): 7 grass transform-feedback writers**, consumers fetch `vb1` stride 24 through the T175
  device-local mirror.

Consequences for step 2:
- **Grass transform-feedback writers stay as they are.** Renaming them into host memory would take their readers off
  the device-local mirror (T175 measured that at 6.8 of 13.4 ms at 4K). Ceiling of the hoist: the ~85 restarts of
  the palette writers (seg 9 and 27), not all 114.
- **Renaming has to keep the time order for everyone not redirected.** A renamed writer leaves the real buffer as it
  was; its slice is written back ("lazy write-back") before anything else touches that range: a non-renamed writer
  (the grass writers: they end the pass anyway, T136), a draw that reads the range without being redirected, a copy /
  clear / dispatch, and the segment's end. That gives each such reader the data it would have seen in the original
  order. The write-back also refreshes overlapping T197 / T175 mirrors.
- **Write-back needs each writer's exact write range**, so renaming must be limited to programs whose store pattern
  is proven: all STGs at `cbuf0 sbuf slot + gl_VertexIndex * K + c` with `c < K`, no loads. Matching by program
  address is not enough (other game versions / builds); the translator should recognise the pattern and record `K`.

### Step 2 (proposed, not started)

1. **Renaming:** each writer of a segment gets a slice of a scratch ring inside the GPU-visible guest range; the
   writer and its consumers in that pass are pointed there (sbuf address in the driver cbuf, vertex-stream bindings);
   after the pass the last slice is copied back to the real address. Must work with the T197 store mirror (the first
   writer of each pair is mirror-relevant, `xsh_stage_relevant`).
2. **Hoisting:** record a segment's writers into a command buffer that runs before the segment (one attachment-free
   pass with all writers, then one barrier). Needs a submission to hold a list of command buffers instead of today's
   `upload` + `main` (`Sub`, `vk_cmd()`), with the cached state (`ss_*`, dynamic state, query pools) per buffer.
3. **Fallback to today's behaviour** for anything outside the measured pattern: a writer with `uses_gmem_load`, an
   unknown layout, a CPU copy / clear / dispatch in the segment. Behind `XCDE_STG_HOIST` (off until verified).
4. Verify: Ultra bench (FPS, `LARECOMP_GPUPROF_AT`), grass / character captures against the baseline exe, battle_b
   and new_game_h (T133 / T124 skinning, T136 black grass), native tests.

First open question: where the scratch ring lives. Check whether host memory just past the game's heap can be
reserved and included in the GPU import (`gmem_info`, `gmem_size`). If not, the fallback is the device-local
address-table path compute uses (GMap / GFast, `gfind`), at the cost of a lookup per load in the skinned-mesh shaders.

Considered and set aside: moving the scene pass to a classic `VkRenderPass` with a subpass self-dependency
(vertex-shader write -> vertex-shader read is legal there, not under dynamic rendering). Readers already load in the
shader, but it means two pass paths in `begin_pass`, and an in-pass barrier still costs a drain.

## Next step options

1. **Hoist the writers ahead of the scene pass (big, risky, the real win: ~2 ms of 7.7 ms at 4K, ~+30 % FPS here).**
   Step 1 (measurement) done: see "Hoist measurement" above.
   Record the writer pairs of a pass before that pass begins (or into a command buffer that runs before it), with one
   barrier after them, so the scene pass never restarts. Safe only when no writer's output overlaps data that an
   earlier draw in the same pass still reads (the game's `BARRIER 0x1` before each writer asks for exactly that
   ordering), and when nothing earlier in the pass writes a writer's inputs. Needs each writer's write range: either
   derived in the translator (store address = cbuf 64-bit value + vertex index x stride + constant; mark such
   programs) or measured on the GPU (atomic min/max of written addresses) and checked every frame, with a fallback to
   today's behaviour whenever a range is unknown or overlaps. Regression risk: the black-grass flashes of T136 and the
   skinning explosions of T133/T124; check grass captures against the current build and battle_b / new_game_h.
2. **DLSS log spam (small, not started).** Streamline logs `vulkan.cpp:3077[isFormatSupported] Cannot have undefined
   format` ~16 times every frame (36,000 lines in a 75 s run) through `sl_log` (`runtime/nvn/vulkan/dlss.cpp:68`),
   every message going to the game log. Fix: log each distinct message (key: the text after Streamline's `...us]`
   time stamp) a few times, then a periodic count. Separately, find which tagged resource has an undefined format
   (`tex()` at `dlss.cpp:290`, the tags at 372-386: maybe the depth or HUD resource, or a view format).

Not worth repeating: write-through mirrors, attachment-free writer passes, dropping barriers at the breaks.

## Fourth session (2026-11-28, late): native grass instance loop (T-FOLIAGE-NATIVE)

- Deployed to the portable: the `74a5ff5` exe (vertex cache fix; rename/hoist on via `xcde_env.ini`). Backup of the
  previous exe + ini: `D:\Recomps\monado-fix-portable\backup-before-vc-span\`. The native grass loop is NOT deployed
  (it changes the game id: needs the matching `lasgame.dll`, built here in `build/gb_test2/`, id `4ec135239eebd9b8`).
- `runtime/hle/foliage_build.c` + two patches (`games/xcde/patches.py`, 0x7000660190 / 0x7000660a84): the per-instance
  loop of `f_700065e9f0` runs natively, instruction-order exact (guest sinf / cosf called once per distinct angle,
  fused ops as fmaf, tbl as pshufb). `XCDE_GRASS_NATIVE=check` compares every write with the lifted loop: 0 differences
  in ~457,000 writes a frame over 500+ frames (Gaur Plain, Ultra). `=0` turns it off.
- Effect so far: render thread t83 0.73 -> 0.49 cores, but the frame barely moved (10.69 -> 10.61 ms median; 9.88
  with frame lag). t83 is not the limit. Open: `__builtin_cpu_supports("fma")` returns 0 under this toolchain, so the
  FMA path is unused (`fmaf` library calls are ~12 % of t83): detect with cpuid instead.
- What limits the frame now is unclear. The main thread t80 (0.65 cores) spends ~30 % in the SDK mutex lock / unlock
  (`f_70040d58c0`, `f_70040d59b0`: exclusive load/store loops), plus `rt_dispatch`. Next: a critical-path view of
  t80 / t83 / vk-render per frame (catalog 10.10) before more optimisation.
- Tools added: sampler `XCDE_SAMPLE_FN=<guest hex>` (samples inside one game-library function by host offset; map
  offsets by compiling that unit with `-gline-tables-only` and the same flags from `gamebuild.log`, then
  `objdump -d -l`). Game library build: `gamebuild_stage.py --dest build/gb_res2 --platform windows --link-file
  build/gamebuild/xcde_imports.a --pgo <portable pgo profdata>`, copy `xcde_imports.a` to
  `build/gb_res2/build/gamebuild/`, then `gamebuild.py --root D:/Recomps/monado-fix-portable/targets --out
  build/gb_test2 --resources build/gb_res2` (sandbox off; ~3 min). Bench: `BENCH_GAMELIB=<dll> BENCH_EXE=nat`.
