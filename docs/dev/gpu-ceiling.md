# GPU ceiling diagnostics

Use a scratch save directory and a repeatable camera. Warm the caches and verify that
the same scene loaded before comparing runs. Keep the output window, frame cap,
VRS, effects and upscaler settings fixed. Disable VSync and frame generation.
These options are off by default.

## Measure the frame first

Set `XCDE_FRAME_TL=1` for 240-frame timeline averages. Negative first-list or
submission offsets mean work started before the previous limiter wait returned.
Use `LARECOMP_SCALE=3`, `1.5` and `1` in separate runs for 4K, 1080p and 720p
internal rendering with the 1280×720 guest viewport. Verify actual target sizes in
the GPU log. The output window can stay at 4K. A faster run may require more
replay frames to load the save.

## Interleave controls and probes

Example from the repository root with a local save copy, replay and settings.
Adjust the profile window to fall entirely inside gameplay. The example uses Bash.

```bash
export LARECOMP_HIDDEN=1 LARECOMP_NO_AUDIO=1 LARECOMP_DATA_ROOT="$PWD"
export LARECOMP_SAVE_DIR="$PWD/build/ceiling/save" XCDE_INI="$PWD/build/ceiling/test.ini"
export XCDE_INPUT_REPLAY="$PWD/build/ceiling/load.txt" XCDE_FRAME_TL=1 XCDE_GPUPROF_LIGHT=1
export XCDE_SHOTS="8500:$PWD/build/ceiling/end.png" XCDE_EXIT_AFTER_SHOTS=1
export LARECOMP_GPUPROF_AT=$(seq -s, 7400 8 8432)
XCDE_CEILING=sweep build/linux/monado targets > build/ceiling/sweep.log 2>&1
python3 tools/diag/gpu_ceiling.py build/ceiling/sweep.log
```

Only frames explicitly scheduled with `LARECOMP_GPUPROF_AT` are modified. F12 alone
does not activate probes. Leave several normal frames between samples. In sweep
mode each probe follows an unmodified control. A single mode name repeats just
that mode. The report excludes zero-hit probes and saturated timestamp buffers.

| Mode | Work changed |
| --- | --- |
| base | Normal GPU profile |
| light | Empty scissor for clustered lighting |
| gbuffer | Empty scissor for draws with five or more color slots |
| feedback | Skip full-size copies for the four-plane a86c1aac9155bdd6 batch |
| depth | Empty scissor for colorless draws at least 256 pixels wide |
| pixels | Empty scissor for draws targeting at least 256×128 |

**Probes intentionally break images.** They can change later shading, visibility
and history. Empty scissoring preserves draw submission and vertex work. The
feedback probe leaves stale or undefined image contents. Hit counts refer to
matched draw preparations or copies. Savings include downstream effects and
overlap. Never add them together or translate them directly into expected FPS.
The report gives median paired differences and median absolute deviations (MAD).
Timeline summaries use up to four complete windows before the first profile.
GPU profiles include submission gaps and instrumentation overhead.

## Inspect compiled graphics pipelines

```bash
XCDE_SHADER_STATS=1 XCDE_PREWARM=0 build/linux/monado targets > build/ceiling/stats.log 2>&1
python3 tools/diag/gpu_ceiling.py build/ceiling/stats.log --csv build/ceiling/shaders.csv
```

This requests VK_KHR_pipeline_executable_properties and switches to whole
graphics pipelines for this run. Unsupported devices log a message and continue.
Turning off prewarming reduces unrelated records. Do timing runs separately.
Each row describes a compiled executable, including duplicates and variants.
The `stages` mask is hexadecimal (1 vertex, 10 fragment). The hashes identify the
guest program even for replacement shaders. Driver-specific counters describe
compiled resources. They do not measure achieved occupancy, stalls or cache hits.
Single-draw intervals can include transitions, copies and other work.

For an AMD Wave32 experiment, set `XCDE_FS_WAVE32_EXTRA` to up to 16 comma-separated
16-digit fragment hashes. This adds to the normal selection on supported devices.
For example, try `XCDE_FS_WAVE32_EXTRA=a5a810fdeab369ef`. Verify the reported wave
size, repeat timings without statistics, and compare images before adopting a change.
`XCDE_FS_WAVE32=0` disables the requests, leaving subgroup size to the driver.

## 4K G-buffer feedback experiment

`XCDE_FB_GROUP` (default on; set `=0` to disable) enables a bounded replacement for the four full-resolution
snapshot copies in the recognized five-target material sequence. The default
is off. This uses the existing feedback bounds feature and its device
requirements. Leave `XCDE_CEILING` unset for real performance measurements.

The first reader samples four planes that it also writes. Other materials can
read the same pre-draw contents. Direct sampling of the live attachments would
change those reads. Instead the executor scans a bounded run of indexed draws
and repeatable bindings, then records a depth-tested coverage pass with color,
depth and stencil writes suppressed. With LEQUAL and no fragment depth exports,
earlier draws can only tighten the depth test. Ignoring stencil during coverage
can admit extra pixels but cannot remove required ones.

The GPU expands the combined rectangle for filtering and copies it once per
plane using the existing compute path. The executor restores the original
bindings and replays the draws in order. The snapshots remain region-only.
Only a complete recognized run can reuse them. Unknown programs, barriers,
unsupported states and groups above 256 draws keep the regular path. A probe
failure rewinds before shading. The optimization is limited to 3840×2160
attachments with the standard guest viewport. `Snap.owner_fs` prevents a
group's `region_only` snapshot from poisoning `fbb_shared` on unrelated
single-draw readers in the same visibility epoch.

Compare `XCDE_FB_GROUP=0` and `1` in separate runs. Look for
`[fb-group] 16/16 readers, bounded` (counts depend on the scene). Include
both the preceding bounds draw and the bounded copies in the cost. The
ordinary single-reader bounds operation can appear earlier in the frame.
Check pre-profile timeline windows for the net effect of additional CPU
recording. This does not shrink the allocation of the snapshot images.

### Grouped feedback variants

Each of these requires `XCDE_FB_GROUP=1` and defaults to on (set `=0` to disable).
Set them before launching the game. They can be used independently or together.

| Switch | Work affected |
| --- | --- |
| `XCDE_FB_TILES=1` | Mark 32×32 tiles touched by each subgroup, including the eight-pixel filter margin. Skip image reads and stores in unmarked tiles. |
| `XCDE_FB_FUSE=1` | Use a separate compute pipeline with four input and four output descriptors. Copy all four planes with one indirect dispatch. |
| `XCDE_FB_SKIP_FS=1` | Skip preparing and binding guest fragment descriptors during the coverage pass. Shading still prepares them normally. |

The mask has 68 rows of four 32-bit words. Its last eight bits per row
are padding. The dispatch still covers the rectangle, so the savings depend
on the gaps inside it. Fusion reduces dispatch and binding work. It keeps
the same formats and bytes per copied pixel. The group rejects aliased
destinations. Ordinary single-reader and half-resolution copies keep their
own pipeline and descriptor layout.

Use `XCDE_FRAME_TL=1` with GPU profiling on a later frame range. Run
`python3 tools/diag/gpu_ceiling.py game.log` to see coverage, copy and
combined medians by reader count. The combined value is the median of
the paired sums. Compare the same camera path and count how often groups
are recognized. Include a camera turn where geometry reaches both edges.
Treat the frame timeline separately from the GPU timestamps. CPU recording
overlaps the GPU, so the savings cannot simply be added together.

For a correctness check, preserve the pre-draw contents of all five color
targets, depth and stencil. Capture the optimized result, restore all seven
planes, invalidate snapshots and replay from the saved bindings with original
copies. Compare every byte of the two results within that frame. Do this
separately from timing runs. A channel that stays constant with one camera
can change on rotation, especially in the second and fifth targets.

## Pass and submission experiments

These switches are independent of grouped feedback. All three default to on (set `=0` to disable).

| Switch | Behavior |
| --- | --- |
| `XCDE_DIRECT_CLEAR=1` | When a full single-target color clear is pending for a different render target, close the previous pass and use the existing transfer clear path. |
| `XCDE_GB_CLEAR=1` | Discard old contents on eligible whole-image 3840×2160 RGBA8 and RGB10A2 UNORM clears and use the transfer destination layout. |
| `XCDE_FIRST_KICK=1` | On the RADV Navi 21 4K submission path, request the first submission at the next pass boundary after 600 logical draws. Subsequent requests stay at 750. Explicit submission overrides take precedence. |

The direct path checks the attachment view, dimensions and format before
ending the previous pass. It excludes pending submission splits, depth,
presented images, storage images, layered targets, mip chains and tracked
aliases. Several consecutive clears may then use the existing out-of-pass
path. Count the resulting passes separately from direct path entries.

The G-buffer experiment only applies to full transfer clears of single-level,
single-layer targets. It preserves the dependency on earlier commands and
leaves the layout tracked for the next use. It neither changes precision nor
removes any material outputs. The format and size gates can also match other
full-size offscreen targets. Physical bandwidth savings are driver dependent.

Use `XCDE_FRAME_TL=1` and profile a later range with `LARECOMP_GPUPROF_AT`.
The diagnostics report worker time to first submission, pre-frame idle and
gaps between submissions. Look for `[direct-clear]` and `[gb-clear]` in
profiled frames. The count of passes without recorded draws also includes
passes with unmarked work. It is not a count of redundant passes. Profile
marks can span a submission gap, so use the pre-profile timeline for net
throughput. Compare against a run with the same feedback settings.

## Cluster addressing and material samplers

`XCDE_NATIVE_CLUSTER` defaults to `3` (mode 1 + mode 2 + mode 3); set it to
`0`, `1` or `2` to disable or select an earlier tier. `XCDE_SHARED_SAMPLERS`
and `XCDE_CLUSTER_CULL` default to off. All work with the feedback and
submission switches above and leave the guest shader binaries untouched.

* `XCDE_NATIVE_CLUSTER=1` specializes the cluster address calculation of
  `fb48fdd184e13d08` when the light-list translation is active. It replaces
  the verified XMAD sequences with unsigned products and computes the two
  header addresses from one base. It retains the two quotient corrections,
  depth slices, independent guest-memory bounds checks, original light order
  and BRDF. A changed translation fingerprint, GLSL override or unsuccessful
  compilation leaves the original shader path available.
* `XCDE_NATIVE_CLUSTER=2` includes mode 1 and replaces the local point and
  spot light loops with native GLSL. Each loop broadcasts a common list
  address and count to the active lanes, then consumes four byte indices
  per aligned word. The first read, an offset wrap and every new word
  trigger a checked load. Point lights accumulate before spots. The
  directional lights, environment sampling and final composition stay
  translated. If the light-loop source fingerprint changes or compilation
  fails, the renderer retries mode 1. Set the value to 0 for the original
  light-list translation.
* `XCDE_SHARED_SAMPLERS=1` builds an additional fragment module for five
  texture-heavy materials. Each texture still has its own image. The shader
  can reuse a sampler only when all handles in its group match on that draw.
  The two feedback shaders give their four feedback inputs a separate group.
  The normal combined descriptors remain the layout authority. A missing
  match or variant uses the original pipeline. The extra pipeline is built
  on first matching use, so measure cold-start hitches separately.

For timing, set `XCDE_GPUPROF_LIGHT=1` and inspect the `lighting draw` rows.
Use a separate run with `XCDE_SHADER_STATS=1 XCDE_PREWARM=0` and export
the CSV. Compare `main` and `shared` at the same FS hash, attachment count,
wave size and fragment stage. The `override` coverage shader has a different
job. Count each material once when aggregating spills. Scalar spill counts
can change while scratch stays at zero. Check time independently.

For validation, run reference and candidate fragment functions on identical
inputs. Compare float bit patterns on both lighting outputs or all five
material outputs and count surviving mismatches using an occlusion query.
Check that a positive control passes samples for each program under test.

### Native 4K measurements on RX 6900 XT with RADV

The baseline enabled FB_GROUP, FB_SKIP_FS, FB_TILES, FB_FUSE, DIRECT_CLEAR,
GB_CLEAR and FIRST_KICK (all prefixed with `XCDE_`). In one scene, 80
interleaved 60-frame windows gave these median frame times.

| Additional specialization | Frame time (ms) |
| --- | ---: |
| None | 4.5830 |
| Cluster addressing | 4.5365 |
| Shared samplers | 4.5690 |
| Both | 4.5495 |

Across matched windows, cluster addressing saved a median 0.028 ms and
won 31 of 40 comparisons. A separate interleaved draw test measured
0.912 ms for the original lighting draw and 0.876 ms for the candidate.
Shared samplers won 20 of 40 comparisons with a median saving of 0.0005 ms.
Prefer cluster addressing alone for this scene.

Lighting matched bitwise across 4,747 draw checks including a camera turn.
Three materials had visible coverage. For the other two (6e4c and a070),
4,873 synthetic draws used gradient inputs with the game's bound textures
and constants. Only the expected 16 × 64 control strip survived in each
64 × 64 draw. Real visible coverage of these two materials remains untested.

### Native local lights (mode 2)

With the same seven switches enabled, mode 2 reduced the median lighting
draw from 0.877 to 0.862 ms in an interleaved native 4K run (49 mode 1
samples and 48 mode 2 samples). RADV reported 1,207 instructions versus
1,284 in mode 1. Both used wave32, 64 VGPRs and zero scratch. An independent
4,800-frame comparison gave median window times of 4.5425 ms in mode 1
and 4.5350 ms in mode 2. Mode 2 won 23 of 40 matched comparisons, with
a median paired saving of 0.010 ms. Frame-time variation exceeded the
saving, so leave mode 2 opt-in.

Both lighting outputs matched mode 1 bitwise in 4,729 draw checks, including
1,001 during a camera turn. A separate forced five-spotlight test varied
the starting byte alignment and retained a one-pixel control column.
All 1,001 camera-turn checks returned exactly the expected 2,160 samples.
Repeat these checks after changes to the BRDF expressions. A scalar-vector
version produced different bits when combining diffuse and specular light.

### Conservative light rejection and 3D cluster culling

Two additional opt-in experiments target the remaining local-light work in
`fb48fdd184e13d08`:

* `XCDE_NATIVE_CLUSTER=3` (default) extends mode 2 with an early back-face check
  (`dot(N, center - pos) > -1e-5`) before `d2`, `sqrt`, `log2`, `exp2`,
  `inversesqrt`, spotlight cone evaluation and the BRDF. The `-1e-5` margin
  avoids 1-ULP FMA sign flips near grazing angles. Bitwise GPU validation
  recorded zero mismatches across 5,248 camera-turn draws (with a 1-pixel
  positive control column).
* `XCDE_CLUSTER_CULL=1` runs conservative view-space frustum-AABB light
  culling on the CPU before `fb48fdd184e13d08`, pruning guest-listed point
  and spot lights whose padded radius (or spotlight half-space) cannot reach
  the cluster box while preserving guest light order. `XCDE_CLUSTER_CULL=2`
  runs the same culling in-place on the GPU via a 64-thread compute shader
  using `storageBuffer8BitAccess` (`0.014 ms` dispatch, zero CPU loop cost).
  Unrecognized headers or projections leave the guest tables untouched. GPU
  validation fed only the culled entries into the lighting pass across 5,238
  camera-turn draws and recorded zero surviving pixels outside the positive
  control column.

On the RX 6900 XT at native 4K (on top of the seven feedback/pass switches):

* Interleaved lighting draw timing (50 samples each): `0.862 ms` (mode 2) ->
  `0.846 ms` (mode 3) -> `0.842 ms` (mode 2 + cluster cull) -> **`0.818 ms`**
  (mode 3 + cluster cull, **-0.044 ms**).
* Interleaved 4,800-frame whole-frame A/B (80 × 60-frame windows):
  * Mode 3 alone reduced GPU busy by `0.020 ms` (31/40 wins) and median frame
    time from `4.482 ms` (223.1 FPS) to `4.461 ms` (224.2 FPS, 23/40 wins).
  * CPU cluster culling cut `(cluster, light)` entries by 42.6% (26,736 ->
    15,247) and reduced GPU busy by `0.0165 ms` (31/40 wins; `0.036 ms`
    combined with mode 3, 19/20 wins), but its ~0.115 ms CPU worker pass
    offset the whole-frame gain on this GPU (`4.473 ms` combined, 223.6 FPS).
  * Prefer `XCDE_NATIVE_CLUSTER=3` alone on RX 6900 XT; `XCDE_CLUSTER_CULL=1`
    remains opt-in for heavier GPU-bound scenes or slower GPUs.
