# Cutscene frame pacing (2026-12-01)

Goal: cutscenes hold the FPS cap (user: 120 fps, 4K, DLSS native, frame lag on) instead of swinging.

Test scene: the user's "save 2" (`XCDE_BOOT_SAVE=1`, Gaur Plain), run forward into Sharla's "Thank you for helping
Juju" scene: `tests/routes/boot_run_cutscene.txt`. The cutscene runs presented frames ~2416-15396 (~108 s).
Runs: `build/bench/handoff/bench_vis.sh` (visible fullscreen, the user's ini and `xcde_env.ini`).

## Causes found

1. **Present pacer pushed late frames a whole period** (most of the swings). In cutscenes the game thread sometimes
   ends a frame 1-5 ms late. `xcde_present_pacer_frame_start` then set the present deadline to *now + a period*, so the
   render thread slept ~6 ms before presenting a frame that was already late: 17-20 ms frames. With frame lag the
   pacer also paired each present with the *next* frame's start (work measured ~2 ms instead of ~8). Found with
   `XCDE_PACE_TRACE=1` (`[pacetr] S` = frame start, `P` = present). `XCDE_PRESENT_PACE=0` alone: >15 ms frames 83 -> 17.
2. **Camera cuts with Ultra grass**: a cut makes the game re-select every grass patch around the new view in one frame
   on its render thread (MPF selection `f_7000657150` / `f_70006581b0` / `f_7000659be0`): 65-77 ms at Ultra (3x radius,
   ~9x area), the main thread waiting meanwhile. Found with `XCDE_HITCH_SAMPLE=1 XCDE_SAMPLE_CALLERS=1`;
   `grass_lod = original` removed it (max frame 74 -> 11.7 ms).
3. The old cutscene detector (`0x70012b9410` / `0x70012d47b4` pattern, 4-frame debounce) missed this scene entirely.

Not a cutscene cause, noted: ~3 hitches of 26-56 ms in the first second after every load (optimized pipelines built
after the first draws, T218); some cutscene shots need ~8.8 ms of GPU at 4K native.

## Fixes

- `runtime/fps_limiter.h`: a late frame start leaves the deadline alone (`before_present` re-anchors when the frame is
  ready); `start_free`: under frame lag frame starts are not paced (`vk_frame_lag_on()`, exec.c). Tests in
  `tests/native/test_fps_limiter.c` (the late-start case fails on the old header).
- `runtime/hle/framepace.c`: `xcde_in_cutscene()` = the cutscene engine (rtmevt) evaluated something this frame, marked
  in `xcde_cutscene_unquantize()` (called by the T224 / #181 patches); on at the first marked frame, off after 2 without.
  No game-library change. `XCDE_CUTSCENE_DETECT=0`: the old heuristic. Also fires on the title screen's background scene.
- Grass capped at Original during cutscenes (`foliage_distance.c xcde_foliage_begin`, through the existing live
  refresh); `xcde.ini cutscene_grass = original | same` (default original). Each switch costs one 11-14 ms frame.

## Results (visible, 4K, 120 fps cap, frame lag on)

| Build | Window | Frames > 15 ms | p99 | Max | Avg fps |
|---|---|---|---|---|---|
| before (`c1_base`) | 14-60 s after load | 83 | 20.3 ms | 72 ms | 116.8 |
| pacer fix (`f1_1`, `f1_2`) | 14-60 s | 2-3 | 9.0 ms | 68-75 ms | 119.3 |
| + detector + grass cap (`d1`, `d2`) | whole cutscene | 0 | 8.7 ms | 14.3-14.9 ms | 119.9 |

Measurement pitfalls seen: `XCDE_SHOTS` captures stall ~1 s each at 4K (keep one, at the end);
`LARECOMP_LOG_FILES=1` adds hitches and moves the stall; `--precompile-status` must run with cwd = the portable.

## Open

- Post-load pipeline burst (above): build the optimized pipelines during the loading-screen hold.
- GPU-heavy shots at 4K native: DLSS Quality, or deeper CPU/GPU overlap.
