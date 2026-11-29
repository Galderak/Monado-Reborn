# Handoff: camera-turn performance with Ultra grass (2026-11-28)

Branch `perf/grass-camera-spin` (off `custom`). Goal (user): hold the FPS cap (60 or 120) while turning the camera
with the grass draw distance at Ultra; a proper code fix, no quick hacks; headless test runs of about 1 minute each,
no long runs.

## Fifth session (2026-11-28, night): upstream merged - read this first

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
