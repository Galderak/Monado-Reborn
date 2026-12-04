# Feedback snapshot copies (T-FBX): handoff

> **Superseded (2026-12-03).** Upstream v21.0.0-pre1 (merged into custom `1f58ff1`) brought T-FB-BOUNDS: feedback
> copies bounded to each draw's own pixels plus dirty-region partial copies. On the merged build save 4 (grass +
> enemy Ultra, visible, the user's settings) runs at 120 fps on the cap (p99 8.5 ms) against 102-104 before, with more
> but cheaper copies. Uncapped (same route, `fps = unlimited`, custom `abe86de`): 238 fps average, median frame
> 3.0 ms, so the copies no longer limit anything at the 120 cap. The T-FBX code was not merged: it stays on branch `perf/feedback-copies` (`1d3e76a`) for
> reference. This doc is kept for its measurements and the attempts that failed.
>
> **Correction (2026-12-04).** Those 2026-12-03 numbers (120 capped, 238 uncapped, and the cutscene / talk-scene runs)
> used **FSR 1, not DLSS**: the bench exe folder had no DLSS DLLs next to it (`[upscaler] DLSS requested: unavailable,
> FSR 1 spatial`), **and** their window (route frames 600-1800) mostly held loading-screen frames: route frame 0 is
> when the load *starts*, and save 4's load lasts ~950-1280 frames (presented at 200-450 fps), so the averages were
> inflated (the 238 fps run's load ended at frame ~1283).
>
> **Method from now on:** `BENCH_END=3000`, window = 1200 frames starting 120 frames after the last loading frame
> (the last present period under 2 ms after route frame 0). DLSS Native AA loaded (vendor DLLs copied next to the
> bench exe; runtime DLLs from the portable's `build\` on PATH), save 4 idle, uncapped, visible fullscreen,
> cwd = portable, setups interleaved, one warm-up run first. Check every log's `[upscaler]` line says DLSS.
>
> | Build | runs (avg fps) | mean | median ms |
> |---|---|---|---|
> | custom `abe86de` (12-03 deploy; old T-SKIN-HOIST, on by default) | 131.1 / 137.3 / 138.2 | 135.5 | 7.49 / 7.27 / 7.21 |
> | custom `abe86de`, `XCDE_SKIN_HOIST=0` | 120.6 / 124.2 / 127.5 | 124.1 | 8.14 / 7.98 / 7.82 |
> | custom `7888696` (upstream `20c1bab`: faithful hoist, off by default) | 126.6 / 125.9 / 123.6 | 125.4 | 7.89 / 7.97 / 8.06 |
> | custom `7888696`, `XCDE_SKIN_HOIST=1` | 125.6 / 122.8 / 127.7 | 125.4 | 7.97 / 7.94 / 7.79 |
>
> So the 20c1bab merge costs ~10 fps on save 4, and all of it is the old skin hoist: the old build without it runs
> like the new build, and the faithful hoist (78 merges + 3 spills a frame here, `[skin]` log line) gains nothing.
> The old hoist's gain came from dropping writes upstream found are needed (#337, Hazzai Cape). `XCDE_STG_RENAME=1
> XCDE_STG_HOIST=1` on the new build did not recover it either (old window only, 2 runs: equal to the new build).
> Open: with the earlier window (load + ~220 to + ~820 frames) the same builds read ~100 fps, so fps climbs for a
> while after the load; the user's 12-01 overlay (98-102) was likely taken soon after loading.

Branch `perf/feedback-copies` (off `perf/cutscene-pacing` = the D: deploy). The code is in WIP commit `1d3e76a`
(`runtime/nvn/vulkan/exec.c`). Goal: steady 120 fps at 4K Ultra (grass + enemy distance), starting from save 4.

## Where things stand (2026-12-01, end of session)

- The redraw refresh works and is pixel-identical, but it causes **one ~1 s stall about 10 s after a load** (open
  bug below).
- The user picked the next step: **attachment-only snapshots** (see "Next step").
- Off by default (`XCDE_FB_REDRAW` unset), so the build behaves as before without the switch.

## Background (measured at PCIe x16, 2026-12-01)

Earlier GPU numbers (grass, enemies, cutscenes) were taken with the 4090 in the chipset x4 slot; the card has since
moved to the CPU x16 slot. Re-measured:

| Place (visible, user's settings, DLSS Native AA) | fps |
|---|---|
| Save 2 running (`boot_run`), enemy Ultra / Original | 119 / 120 (the Nov 30 drop was mostly x4) |
| Save 4 standing, grass + enemy Ultra | 98-102 (user's overlay reproduced) |
| Save 4, enemy Original, grass Ultra | 111 |
| Save 4, enemy Ultra, grass Original | 103 (grass is nearly free there) |

Enemy Ultra at save 4 costs 0.5-0.8 ms, almost all of it **feedback snapshot copies**. One enemy material (skinned,
vs `72c59efd00` / fs `72c59f0400` in those runs; addresses change per load) reads its own pixel from the G-buffer and
writes it. Per enemy the game issues: skin writer `72c2921000` -> barrier `0x21` -> barrier `0x4` -> **one** G-buffer
draw. Each `0x4` barrier is a visibility boundary, so each enemy got four full 4K copies (3 sets a frame on Ultra
against 1 on Original). Found with the new `XCDE_TILED_TRACE=<presented frame>` trace (`[tt]` lines: barriers, runs
of draws by program, copies with their constant buffers).

Ruled out on the way, with numbers:

- **Half-rate far skinning:** the skinning barriers `0x1`/`0x21` end no passes at all, so it would remove no copies.
- **Native feedback reads** (`XCDE_FEEDBACK_CACHE=0`, as in xcx-recomp): 69 fps against 99. It's CPU-bound (draws
  ~300k -> ~760k per 2 s) because the cliff batcher turns off without a snapshot. This is the third failed attempt
  (also Nov 30 x2): don't retry without fixing `cliff_feedback_stable`, and the in-draw self-overlap question
  (copies exist for correctness, commit `d32137b`, issue #7).
- **A projected bounding rectangle:** possible, but it would need the skin writer's math on the CPU and an assumption
  about skin weights. The redraw was chosen instead.

## Design (implemented)

All in `exec.c`, tagged `[XCDE] T-FBX`.

1. **Write counter `g_wgen`** (`WGEN_BUMP(site)`): advances on every recorded image write. Covers draws with colour
   targets, clears (fast clear, clear attachments, clear draw), `vk_watch()` (every copy, blit and upload), dispatches,
   `vk_feedback_write_boundary()` (uploads and storage writes), and passes that load with `CLEAR` or `DONT_CARE`.
   **Not** the game's `CMD_BARRIER`: it now only advances `feedback_visibility`. Counting barriers as writes was the
   first bug: reuse stayed 0.
2. **Content stamps:** `Snap.wgen` is set after a copy or a redraw. In `resolve_feedback`, a cached self-read snapshot
   with `wgen == g_wgen` is reused even across a visibility boundary (`content_hit`). That's exact: a new copy would be
   identical.
3. **Redraw (`fbx_redraw`):** after a self-reading draw whose snapshots were all equal to their targets, the same mesh
   is drawn again into the snapshots. It uses the program's own vertex shader and vertex input, the bound
   buffers/sets (set 0, layout-compatible), the same draw parameters, no culling and no depth, plus a copy fragment
   shader (`texelFetch` of the target at `gl_FragCoord`). Then it stamps the snapshots. Pipelines are cached per
   program and vertex layout (`fbx_pipeline`); the fragment shader is generated per target count and kind.
4. **Learning:** `Prog.fbx_iso` counts visibility periods in a row in which the program had exactly one self-reading
   draw. Only programs with `fbx_iso >= 2` that are the first draw of their period are redrawn, so cliffs (thousands
   of draws a period) never are. A wrong guess costs time, never pixels.
5. **Switches:** `XCDE_FB_REDRAW=1` = stamps + redraw (snapshot images also get `COLOR_ATTACHMENT` usage);
   `=2` = stamps only (no usage bit); unset = off. Stats are appended to the `[vk] t=` line when
   `LARECOMP_VK_PROF=1` is set: `fbx reuse N redraw N (failed N)`.

## Results (save 4 Ultra, `XCDE_FB_REDRAW=1`)

- Copies per 2 s: 2,400 -> ~800 (one set a frame). Reuse ~1,600 and redraws ~600 per 2 s, 0 failed.
- **Pixel-identical:** deterministic shots at route frame 900 (`det_c0a` / `det_c0b` copies, `det_r1` redraw):
  0.000 % of pixels differ.
- GPU per frame (gpuprof): ~9.4-11.1 -> 8.0-8.4 ms. Steady fps ~100-105 against ~93-99. Run-to-run noise is about
  ±4 fps, so A/B needs back-to-back runs.

## Open bug: a one-time stall after a load

- **Symptom:** about 10 s after the save loads, ~1-2 s of frames at 35-160 ms (`[vk] acquire blocked` 35-155 ms).
  The GPU is only ~35-45 % busy in that window, the CPU isn't saturated, and memory reports are identical to copy
  runs. It doesn't come back in a 60 s run (`s4_fbx_long`).
- **Only with `COLOR_ATTACHMENT` usage on the snapshot images:** mode 2 with the usage bit stalls, mode 2 without it
  doesn't.
- **Partial fix in the code:** in redraw mode, a re-copy into an already-written snapshot transitions from
  `SHADER_READ_ONLY_OPTIMAL` and not from `UNDEFINED` (`Snap.inited`). That took the run from 20 acquire blocks to 9;
  another run still had 20.
- **Hypothesis:** on NVIDIA, transfer writes (`vkCmdCopyImage`, and discards) into images that may be compressed as
  colour attachments trigger a slow path once. Not proven. `VK_EXT_image_compression_control` isn't available on this
  driver.

## Next step (user's choice): attachment-only snapshots

In redraw mode, make the snapshot images never receive transfer writes:

- `snapshot_image()`, mode 1: usage `SAMPLED | COLOR_ATTACHMENT`, no `TRANSFER_DST`.
- In the copy flush (`v12 (plan B, #7): flush of the pending copies`), for colour snapshots in mode 1: replace
  `vkCmdCopyImage` with one full-screen pass. Use a full-screen triangle vertex shader (see the internal shaders in
  `shaders.c` ~line 511: "Each draws a fullscreen triangle"; `vk_builtin_shader`) plus the same copy fragment shader
  (`fbx_fs_module`), with all targets of the batch as attachments, `LOAD_OP_DONT_CARE` the first time and `LOAD`
  after. Layouts: source -> `SHADER_READ_ONLY` (or `GENERAL` if it has storage), snapshot `SHADER_READ_ONLY` /
  `UNDEFINED` (first time) -> `COLOR_ATTACHMENT_OPTIMAL` -> `SHADER_READ_ONLY`.
- Then: the `s4_fbx_long` run (look for `acquire blocked`), the deterministic pixel check, and the save 4 A/B.
- If the stall stays: trace it with Windows GPUView/ETW or Nsight Systems before changing more code.

After that, also check the save 3 talk scene, a cutscene, and the save 2 running route, and then default on. The
remaining ~1 ms at save 4 has nothing to do with copies (the DLAA upscale alone is 1.25 ms) and gets profiled next.

## Run recipe

- Bench exe folder `build/bench/x16d` holds the working build. **Copy the D: vendor DLLs (sl.*, nvngx_dlss,
  NvLowLatencyVk, amd_fidelityfx_vk, dlss-runtime.json) next to any new bench exe**, or DLSS falls back to FSR and the
  numbers don't match the user's.
- Build: `cmake build/cmake/release` **then** `cmake --build build/cmake/release` (reconfigure, or the exe keeps a
  stale GAMELIB_ID), then check `grep -ac 552c5a72cd80fe0d build/xcde.exe`.
- Save 4 = 4th Load row = `XCDE_BOOT_SAVE=3`; save 2 = `XCDE_BOOT_SAVE=1`; save 3 = `XCDE_BOOT_SAVE=2`.
- Perf: `XCDE_FB_REDRAW=1 XCDE_BOOT_SAVE=3 BENCH_EXE=x16d BENCH_END=1800 bash build/bench/handoff/bench_vis.sh
  tests/routes/boot_idle.txt 150 <tag>` (~37 s). Compare two runs with `build/bench/handoff/enemy_cmp.py
  <logA> <logB> [lo hi]` (pace over route frames, gpuprof groups; its `pass ends` part needs `LARECOMP_VK_PROF=1`).
- Pixel check: add `XCDE_DETERMINISTIC=1 BENCH_HIDDEN=1 BENCH_NOAUDIO=1 BENCH_END=900` (~80 s a run), rename
  `shots/<tag>/end_900.png` to `shot_900.png`, then `.venv/Scripts/python.exe build/bench/handoff/pixdiff_shots.py
  <ref> <a>,<b> 900`.
- Running route `boot_run.txt` lives on `feat/enemy-spawn-pacing` (`git show feat/enemy-spawn-pacing:tests/routes/boot_run.txt`).
- The shader cache in `build/bench/cache` is current for this build (signature `93db075c2a93bec9`, pipeline cache
  rebuilt for driver 621.47).
