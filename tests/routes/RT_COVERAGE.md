# RT coverage and visual regression

Run from the checkout with a built Linux game, game data, Python 3, NumPy and Pillow.

```sh
cmake --build --preset linux --target monado_game_exe
python3 scripts/rt_sweep.py
```

The default sweep takes each main story and Future Connected slot in `save/save_0`, including autosaves, and loads it in isolation. Each replay has its own copied save and INI. It runs twice, first with GI, DDGI and reflections, then with both GI and reflections disabled. It holds the camera, turns it, and holds it again. The report checks all 24 fifteen-degree yaw sectors from the actual view matrix. Keep other GPU workloads idle when comparing timings.

## Temporal stability

Run `python3 scripts/rt_sweep.py --slots bfsgame00a --scenarios stability` for a camera turn with 12 consecutive captures at each stop. The report averages the ten overlapping flicker measurements per pixel before computing tile medians. Noise averages all eleven adjacent pairs. Standard three-frame scenarios keep their original first-pair noise measurement. Compare the same route, resolution and grading across builds.

## Neutral lighting comparison

For live comparisons, open **F1 → Graphics → Ray tracing (live)** and toggle RT global illumination and RT reflections. Keep RT half resolution and HDR grading fixed across captures.

For a comparison without changing live settings, run the following command twice, once with `--neutral` and once without it. Both RT-on and RT-off replays use the same grading. An explicit `--full-res` overrides the preset resolution.

```sh
python3 scripts/rt_sweep.py --neutral --scenarios clock --slots bfsgame00a
```

## More coverage

```sh
python3 scripts/rt_sweep.py --scenarios clock walk battle cutscene
python3 scripts/rt_sweep.py --slots bfsgame00a bfsgame04 --scenarios spin --full-res
python3 scripts/rt_sweep.py --signature-only --slots bfsgame00a --scenarios still
python3 scripts/rt_sweep.py --baseline build/rt-sweeps/previous/report.json --strict
python3 scripts/rt_sweep.py --analyze --output build/rt-sweeps/previous
```

* The clock replay includes the spin, then advances the target hour by six three times. Starting hour depends on the save. It keeps a screenshot of each Change Time menu and the resulting scene. Menu position, time restrictions and story progress can affect this replay.
* Walk, battle and cutscene use the existing controller recordings. Battle attempts to engage a nearby enemy. Cutscene walks toward a potential event and advances dialogue. Neither guarantees the event exists at that location. Inspect flagged runs before treating them as evidence of combat or cutscene coverage.
* Signature-only bypasses the known lighting hash shortcut. An alternate shader must match the HDR target, G-buffer bindings and formats, current camera and depth dimensions, and a valid directional light uniform. The verified Prison Gate pass can use the four full-size G-buffer inputs when raster shadows are disabled. Other unknown shaders still require the fifth shadow binding. RT still waits for a recognized bloom or tone mapping pass. A missing hook is recorded rather than guessing which image to overwrite.
* Use the same slots, game progress, graphics settings, resolution and routes for a baseline. The runner defaults to half resolution, disables the upscaler and overlay and requests an 800x450 window. Display scaling can change the physical size. Use `--window 1280x720` and `--timeout 480` for larger jobs. Timeouts are per process.
* Results go into a new directory under `build/rt-sweeps` or a fresh `--output` directory. Each case has on/off logs, screenshots, telemetry, inputs, settings and private save copies. Avoid sharing the entire directory. Analyze regenerates report.json from saved evidence without running the game. Failures and missing samples return nonzero. Strict also fails on warnings, including event review requests.

## Normal play

```sh
python3 scripts/rt_sweep.py --monitor
```

This launches the normal game with normal settings and saves. Enable RT in the menu. The wrapper prints the destination. For a custom launcher set `XCDE_RT_COVERAGE` to a new CSV path, `XCDE_RT_CAPTURE_DIR` to an existing capture directory, and `XCDE_RT_TIMING=1` for GPU timestamps. CSV opens in write mode. Captures include the first occurrence of each lighting/post pair and persistent missing stages after eight frames, throttled to one failure capture per 300 frames and 32 total per process. Requested screenshots take precedence. Diagnostic captures can cause a hitch.

## Interpretation

One row corresponds to one present. Stage flags indicate command recording. World counts eligible draws, instances count accepted TLAS instances including retained geometry. A missing camera and no world draws normally indicate a menu or load screen. No-scene frames alone cannot rule out a completely unrecognized renderer. GPU milliseconds are delayed pass timestamps and exclude the rest of the game.

With CSV diagnostics enabled the shader samples one invocation per 8x8 grid every 30th frame. Read counters only when sample_frame is nonzero. It identifies the original frame for delayed GPU results. Busy or unsupported readback can skip samples. Counters track reflection rays, hits with instance metadata, hits with albedo bindings, surface cache reuse, GI luminance, DDGI ray luminance, and valid temporal inputs versus rejected history. A lit probe ray may be sky. A cache miss or a reflective surface outside the view may be legitimate. These checks do not prove material accuracy.

Image values are display luma on a 0–255 scale. Difference is mean absolute RT-on/off change. Noise estimates adjacent-frame variation and flicker measures half the mean absolute second difference over three frames. The median tile flicker metric takes the median of those means across a 16×9 grid to reduce the influence of localized motion such as an NPC walking past. Check the whole-frame value too, since the median can hide localized artifacts. Animation, water, camera motion and a different game state can affect all three metrics. Flagged cases are review leads. A clean run describes the tested frames only.

## Touring destinations beyond the save locations

The runner also splits the repository's existing [debugger tours](../../tools/tours/README.md) into one isolated pair of launches per destination. Test a small range before a long sweep.

```sh
python3 scripts/rt_sweep.py --tour maps_all --first 1 --limit 3
python3 scripts/rt_sweep.py --tour battle_types --limit 1
python3 scripts/rt_sweep.py --tour events_all --first 4 --limit 1
python3 scripts/rt_sweep.py --tour fc_all --limit 1
```

Omit the limit to cover every entry in the chosen list. The current lists contain 219 landmark jobs in maps_all, 1,381 location jobs in full_all, 306 encounters in battle_types, 190 events in events_all and 32 locations in fc_all. Lists overlap. Full campaigns can take many hours and consume substantial disk space. Use separate output folders for successive ranges. The runner picks the appropriate autosave or first available slot. Override with a single matching slot via `--slots`. Each replay receives a fresh copy. The debugger can teleport inside that copy. The event runner requests each named event on its map and filters out story edits to avoid invalidating the current quest state. The original slot stays untouched.

The tour waits for loading input before it starts. Look jobs rotate for 420 frames. Encounter and event jobs sample a 1,500-frame window after the expected warp wait, so long cinematics are sampled only in part. The report checks both logs for warp and battle or event evidence. A logged request is insufficient to confirm an event. Unusual loading times, unavailable story objects, FMVs and encounters that never begin can all need review. The report records the requested destination separately from the evidence.

## Geometry accounting

With RT active, pre-lighting world color draws bypass indirect batching so each draw can supply its own transform, material and geometry. Other passes and RT-off keep their normal batching. This can cost CPU time. In the report, geometry totals count submissions across the measured frames. Older recordings without these fields report null.

* `world` counts world color draws before lighting.
* `eligible` counts triangle list draws with pipeline data and nonnegative base vertex that reach the capture checks.
* `captured_draws` counts those draws for which the acceleration structure builder accepted at least one instance. `accepted` counts the individual accepted instances.
* `missed_draws` counts eligible draws with no accepted instance. Nonzero values trigger review, including for unsupported vertex formats or unavailable buffers.

A pass status of `ok` describes recording the required rendering stages. It cannot certify individual triangle visibility, all instances of a draw, or correct shading. Use GPU sample counts and paired captures alongside draw totals.

For newer recordings, `geometry.miss_reasons` splits missed draws into four mutually exclusive stages. The analyzer checks their sum against `missed_draws`.

* `layout` means the position layout or binding was unsupported.
* `vertex` means the position buffer was unavailable or its stride was too small.
* `range` covers missing indices, invalid vertex ranges and unavailable pose inputs.
* `builder` covers draws reaching the transform and acceleration structure submission stage without an accepted instance.

The split-stream path uses current positions and preserves UVs from a separate buffer. For the two recognized skinning programs it snapshots the current matrix palette, applies it on the GPU before BLAS refit, and converts view space back to world space through the instance transform. Unknown layouts stay visible in the rejection counters. The existing per-draw instance limit and scene budgets still apply.

### Reflection material coverage

For captures with material counters, each sampled reflection triangle hit contributes to exactly one source.

* `screen_hits` use the current frame's lit surface.
* `cache_hits` reuse an earlier raster observation.
* `material_hits` shade from game material inputs, including layered color, interpolated vertex paint, animated 3D textures and the water shader’s shallow and deep tints. The subset `pbr_hits` also has metallic and smoothness inputs.
* `unresolved_hits` have no usable base color or observation. The reflection pass marks them untraced.

Divide each count by `refl_hits` for the same sample window. These counts exclude rays that missed geometry. The sweep warns on any unresolved sample. The difference between `material_hits` and `pbr_hits` measures missing inputs. Even a zero difference cannot establish shader equivalence. Projected materials use the surface values before the game's framebuffer blend. Materials with only a base color lack the full specular response.

Offscreen water in reflections uses a single secondary ray. The shader uses the triangle normal, an air/water IOR of 1.333 and the game's optical constants and vertex alpha. The primary water query uses a compact copy of the water instances with the same transforms and mesh references. It falls back to the full scene with the water visibility mask if the subset exceeds 64 instances or allocation fails. The shader uses the sky for the above-water Fresnel reflection and skips further water interfaces. It preserves the first hit distance for denoising.

* `water_rays` counts secondary queries, including `water_tir` rays redirected by total internal reflection.
* `water_hits` counts queries that found non-water geometry after cutout testing.
* `water_lit` counts those with a resolved surface and weighted radiance above 0.00001 luma before denoising. Deep water, grazing angles and dark backing surfaces can reduce it.

Secondary rays do not increment the primary hit or source counts.

The renderer matches a depth pass to a color draw within the same frame using its source geometry key, or uses the same alpha texture when a color pass independently identifies it as albedo. Property reuse requires agreement between the matching color draws. The alpha-texture fallback requires agreement across all eligible draws using that albedo.

CPU counts such as `base_color` and `normal_map` count accepted instances, including repeated meshes, before descriptor allocation.

## Quick map coverage

Run `python3 scripts/rt_maps.py --output build/rt-sweeps/maps` with the main and
Future Connected autosaves installed. Use a fresh output directory. Add
`--analyze` to rebuild the report from an existing run. This hidden, muted
RT-on test batches the location tours into two isolated processes. It selects
one destination per distinct map and submap, waits 240 frames between a warp
and a camera turn, and saves one image just before each turn. The last capture
ends each process. It leaves the original saves and settings alone.

The report in `maps.json` checks the logged warp against the scheduled frame,
a camera sample within 35 m of the target, 61 frames of RT telemetry,
geometry misses, sampled rays and flat images.
It flags unresolved primary reflection hits and missing material counters in
both the still window and each recorded turn. Check the separate `turn`
object when the still window passes but the map fails. Review the screenshots for
load screens, unusual spawn heights and story-dependent geometry. A matching
warp request alone cannot prove arrival. Check `unresolved_hits` alongside
`refl_hits` for reflection coverage. A hit can lack both a source material
and a recent on-screen observation even with full geometry coverage.

This is a smoke test. Use the paired save replays for visual and timing
comparisons. Each map can have many more viewpoints, weather states and events.
