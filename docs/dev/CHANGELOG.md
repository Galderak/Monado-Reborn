# Development changelog

New developer documentation is written in English. This file is the place for session prose that would otherwise be
appended to [`tasks.md`](tasks.md): what was done, what was measured and what is left, one section per work session.
Keep the ledger in `tasks.md` (task id + status) and the runtime edit log in [`../UPSTREAM.md`](../UPSTREAM.md)
(article X) separate from this narrative.

Older session notes live in the archived handoffs under [`archive/`](archive/) and in the historical session sections
of `tasks.md`; do not move them, they are the record.

## 2026-11-20 — documentation cleanup (Phase 1)

- Reorganized `docs/` into `adr/`, `contracts/`, `dev/`, `evidence/`, `guides/`, `history/`, `reference/` and
  `user/es/`; added the [`../README.md`](../README.md) index and the [`../adr/README.md`](../adr/README.md) index.
- English is canonical for developer documentation; the Spanish player guide is [`../user/es/README.md`](../user/es/README.md).
  The Spanish originals of `PERFORMANCE_UI`, `VULKAN_DLSS_FPS`, ADR 0011 and `UPSTREAM` are archived in
  [`../history/es/`](../history/es/).
- Archived the 2026-10-25 handoff (`archive/HANDOFF-2026-10-25.md`), the 2026-10-21 shader-pipeline handoff and the
  session 14 work log; the current status is in `tasks.md` and `../UPSTREAM.md`.
- Added `tools/check_docs.py` (documentation link/path checker), wired into `scripts/ci.sh` and CI.

## 2026-11-20 — code and tooling cleanup (Phase 2)

- Grouped `tools/` by purpose: `build/`, `gamebuild/`, `package/`, `lifter/tests/`, `tours/`, `diag/`, `media/`,
  `research/` and `setup/` (with a README in the groups that need one). The two repo-wide checkers stay at
  `tools/check_docs.py` and `tools/check_paths.py`.
- Deleted dead files: the tracked `*.bak` copies, the orphan swkbd HLE unit, the unused Vulkan 1.1 compatibility shim
  and its orphan test, the replaced menu stub, the uncompiled Metal sources, the superseded `make_dist`/`drive`
  scripts, the desktop-path image helpers and the legacy FSR 4 Lite preparation script (superseded by
  `tools/package/fsr4_prepare.py` + `tools/build/build_fsr4prep.py`). The exact list is in the commit message; the
  generated `docs/hle_audit.md` was regenerated.
- Pruned `third_party/imgui/` to the 17 files the overlay and launcher compile (removed examples, docs, misc, demo and
  unused backends: 225 files, ~3.8 MB) and added `third_party/README.md` with upstream, pin, licence and bump
  instructions. Added the missing FSR 4 Lite capture tooling row to `NOTICE.md`.
- Added `tools/check_paths.py` (repo path literals in scripts, workflows, Python tooling and `CMakeLists.txt`) with
  `tests/unit/test_check_paths.py`, wired into `scripts/ci.sh` and CI; added `docs/dev/repo-layout.md` (current tree);
  moved the GPU compatibility matrix to `docs/reference/gpu-compatibility-matrix.md`.
- Deferred: `tools/lifter/tests/test_simd.py` is still broken (it references a `test_simd_harness.c` that was never
  committed) and neither it nor `test_lift.py` can run here (no Unicorn/Capstone); Windows-only build paths were not
  executed locally.

## 2026-11-20 — cleanup follow-ups and decisions (Phase 3)

- Proposed [ADR 0013](../adr/0013-variant-seed-publication.md): a narrow, explicit Article I exception for
  `data/variants_seed.bin` (numeric pipeline-state keys only, reproducible with `tools/research/merge_variants.py`;
  no game content). The ADR is **Proposed**: accepting it needs a one-line Article I amendment plus the changelog
  entry that Article I requires.
- Removed the orphan Vulkan 1.1 compatibility header (`vk_compat`; its implementation and test were deleted in Phase 2) and the
  stale `host_menu_stub.o` cleanup line from `scripts/build_rt_gfx.sh`.
- Verified on the cleaned tree: `bash scripts/ci.sh` (113 unit tests, package guard), `tools/check_docs.py`,
  `tools/check_paths.py`, `tools/diag/hle_audit.py --check`, `package_guard --git`, a runtime-only CMake build and a
  release-mode `monado_launcher` build.
- Left open as decisions (not cleanup): consolidating the four hand-synced build paths, shipping `LICENSE`/`NOTICE`
  and the GPL notice for the FSR 4 Lite capture tooling in release packages, pruning merged remote branches and
  normalizing tag names, and pinning GitHub Actions / unifying the CI Python version.

## 2026-11-21 — fix menu/map/load backdrop corruption on dynamic resolution resize (#172)

- Cross-referencing the reporter's `last_game.log` from GitHub #172 showed `res_mode = Dynamic` stepping internal
  resolution back up (`0.80 -> 1.00`) as soon as a paused screen (Main Menu, Area Map, Load Game) dropped GPU time,
  triggering `tex_backend` reallocation of persistent 16:9 captured backdrops without preserving pixels.
- Preserved GPU-owned scalable color textures across all shared mip levels via `vkCmdBlitImage` before deferring old
  image destruction (`runtime/nvn/vulkan/textures.c`, `runtime/nvn/vulkan/tex_resize.h`), and invalidated upload state
  for CPU-backed scalable textures (`XCDE_RESIZE_PRESERVE=0` opt-out).
- Hardened new uncompressed color render-target creation in `create_image` with a zero-clear (`XCDE_CLEAR_NEW_COLOR_RT=0`
  opt-out) and added `XCDE_POISON_NEW_IMAGES=1` magenta initialization for catching unwritten-RT reads on non-RDNA3 GPUs.
- Scoped `tmp_lod_bias()` to CPU-uploaded mipmapped material textures in `exec.c` (`XCDE_TMP_LOD_BIAS_ALL=1` escape hatch)
  and extended `SamplerVariants` in `textures.c` by quality bucket so live upscaler/quality switches take effect cleanly.
- Added `tests/native/test_tex_resize.c` (wired into `scripts/native_tests.sh`) and source contract assertions in
  `tests/unit/test_vk_source_contracts.py`.

## 2026-11-21 — fix 3D menu model jitter under temporal upscalers (#168)

- Traced frame 2900 of `tests/routes/menu_all.txt` (Change Equipment): the game tonemaps the jittered 3D stage and
  character into an offscreen target (`pass 198`), draws stale field HUD into a fresh presented target (`passes 199-200`),
  overwrites the presented target with the blurred field backdrop and dim overlay (`pass 201 draws 0-1`), composites the
  offscreen 3D scene target onto the presented target (`pass 201 draw 2`), and then draws the 2D menu UI (`pass 202`).
- Because `tmp_scene_frame` was already set by the earlier 3D draws, `T220`/`T213` took `tmp_hud_snapshot()` on
  `pass 199` (pitch black), causing FSR 3 / FSR 4 Lite / DLSS to upscale a blank image and `tmp_hud.frag` to replace
  the entire 3D character and room with the raw un-dejittered render-size image (`fin`).
- Added offscreen-to-presented scene provenance tracking (`TexBackend.tmp_scene_frame`, `tmp_presented_scene_frame`,
  and pure-C11 helpers in `runtime/nvn/vulkan/tex_resize.h`, with `XCDE_TMP_SCENE_PROVENANCE=0` fallback) so the
  pre-HUD snapshot is taken right after `pass 201 draw 2` composites the 3D scene into the presented image.
- Verified on `tests/routes/menu_all.txt` (frames 2900-2905, FSR 3.1 Performance): frame-to-frame error on Shulk's
  boots dropped from `1.69-2.60` (`±1 px` shift per frame) to `0.105-0.169` (`(0, 0)` shift), character sharpness gradient
  rose from `1.732` to `1.886`, and Title (400), Field (2500), and Main Menu (2700) remained intact.

## 2026-11-21 — timestamps in the game log (T275)

- `build/last_game.log` now dates the runtime's lines: `runtime/log.c` adds `[YYYY-MM-DD HH:MM:SS.mmm]` (local
  time) to the `LOG`/`FATAL` macros, the watchdog header, crash/backtrace output and the direct diagnostics that wrote
  to stderr directly (the multi-line thread dumps of a stall stay under their timestamped header).
  The calendar text is cached per thread per second, so the per-line work is a vDSO wall-clock read plus three
  millisecond digits; one `vsnprintf` and one `fwrite` per line (about 110 ns over `fprintf` in a 200,000-line
  microbenchmark, far below the write itself). A partial line keeps one prefix and multi-line messages get one per
  line. `XCDE_LOG_TIME=0` restores the un-prefixed output.
- `runtime/platform.h`/`platform/linux.c`/`platform/windows.c`: `plat_wall_ns()` (UTC since the Unix epoch) and the
  `rt_logf` declaration; the new unit is in `RT_UNITS`, `scripts/build_*` and the link lists.
- `tests/native/test_log_timestamp.c` (wired into `scripts/native_tests.sh` and `tools/diag/validate_port.py`) checks
  first-line, partial-line and multi-line prefixes; the focused native tests that link a runtime unit using `LOG` got
  a one-line `rt_logf` stub.

## 2026-11-21 — camera follows jumps (T276b)

- The field camera's vertical look target stayed at ground level while the character jumped (`camera + 0x5300`, look
  point `+0x5400`), so with the 8x high jump the character left the frame. The new `camera_follow_jump` option raises
  both target Y values with the controlled leader's Y from the pad read and lets the game's own camera update
  (`f_70000510a0`) compute the position, pitch, collisions and smoothing; horizontal targets and the look offset stay
  native. Menus, cutscenes and event cameras are skipped (`player_in_control` + `cutscene_playing`).
- Found with an object probe and `XCDE_WATCH_BT` backtraces (`f_70000510a0` → `f_70000547b0` → `f_700072c070`); the
  renderer's view matrix confirmed the camera's world Y rising 23.99 → 28.55 while the leader went 22.99 → 27.91
  (FSR 3 probe). Option in F1 → Cheats → Exploration and the launcher, `camera_follow_jump = 0/1` in `xcde.ini`;
  `test_settings_roundtrip.c` covers the round-trip and `XCDE_CAM_TRACE=1` logs the followed values.

## 2026-11-22 — the game image never reached the swapchain after the post.c split (#210)

- Symptom: on Linux (KDE/Wayland, NVIDIA 580.196.07) the game ran — audio, 60 fps, `last_game.log` full of presents —
  but nothing was shown: the taskbar listed the window and it never mapped. `LARECOMP_WINDOW_SHOT` captures had the
  performance overlay drawn over a black game image, while the same capture with `LARECOMP_VKQ=0` was correct (the
  loading screen), which localised the defect to the deferred recording path.
- Cause: PR #210 moved the present / SMAA / FSR 1 passes out of `runtime/nvn/vulkan/exec.c` into a new
  `runtime/nvn/vulkan/post.c` without the `vkq.h` include. On Linux the ordered recording worker (T-LINUX-THREE) is on
  by default, and `exec.c`, `device.c`, `temporal.c` and `textures.c` route every `vkCmd*` through it; the new unit
  called the driver directly from the render thread while the worker replayed into the same command buffer. The present
  draw raced the worker (the game image was never composed, the Wayland surface never got its first buffer, so the
  window never mapped), and when both threads recorded at once the command stream collapsed (`free(): invalid size`
  inside `vkBeginCommandBuffer`, which then hit most launches).
- Fix: `post.c` includes `vkq.h` after `vk.h` (one line plus the reason) — the ordering it had inside `exec.c` — and a
  build-time `#error` keeps the invariant if the passes are split into another unit again.
- Verified (GTX 1050 Ti, driver 580.196.07, `8eb62ed` + this change): before, frame 500 captured overlay-over-black and
  launches aborted at the first present; after, fullscreen 1920x1080 with `upscaler = fsr3` renders the loading screen
  and runs 60 fps for 32 s (frame 1784) without a crash, and the title screen (frame 1800) is correct.
  `LARECOMP_VKQ=0` renders correctly on the unpatched build too: that A/B is the reproduction.

## 2026-11-23 — crash on exit with DLSS (GitHub #216)

- Symptom: the #216 report ("missing particles on the Monado") also carried the crash from that evening. Both sessions
  in its ZIP (`last_game.prev.log`, `last_game.log`) end the same way: the player closes the window (`window closed`)
  and the process faults with `0xc0000005` at the same address, `host lr … (dlss_evaluate)`. It is a crash on **exit**,
  not "after the battle": 2 of the 2 logged sessions (one of them only 3 minutes long).
- Evidence (minidump parsed): the faulting RIP lies inside **no loaded module** (the address hole between
  `nvspcap64.dll` and `libopus-0.dll`), i.e. code that had just been unloaded; the crashing thread's stack points back
  into `dlss_evaluate` and below it into `nvoglv64.dll` (the NVIDIA ICD). The guest dump has the game's threads still
  running (`nnMain` "running", 41 threads, 40 blocked).
- Cause: `exit(0)` runs the `atexit` handlers in reverse order of registration. `quick_exit_handler` in `device.c` —
  the hard exit that drains the recording queue, waits for the GPU and calls `plat_terminate()` — is registered first,
  so it ran **last**, while `dlss_init_early()` registered `atexit(dlss_shutdown)` later, so `slShutdown()` ran
  **first**: it unloaded `sl.*`/NGX while the render thread was still inside `dlss_evaluate`, and that thread's next
  Streamline call jumped into the unloaded plugin.
- Fix: no exit handler unloads the vendor SDKs. `dlss.cpp` keeps `dlss_shutdown` (and, on Linux, `dlss_shutdown_linux`,
  which had the same LIFO problem with the NGX component) but no longer registers it; the window-close path ends the
  process through `quick_exit_handler` + `plat_terminate()`, which skips the DLL teardown entirely — that is the reason
  the handler exists. A truly orderly SDK shutdown would need every renderer thread stopped first: after `slShutdown`
  the Streamline swapchain proxies the renderer holds are gone too, and the exit path cannot stop the game's threads.
- Tests: `tests/unit/test_vk_source_contracts.py` (`test_vendor_upscaler_sdks_are_not_unloaded_by_an_exit_handler`) pins
  the invariant (no `atexit(dlss_shutdown…)` in `dlss.cpp`; the `quick_exit_handler` note; `plat_terminate()`), and the
  runtime-only build (`-DMONADO_RUNTIME_ONLY=ON`) compiles the edited units. **Windows in-game verification pending**:
  exit the game 5–10 times with DLSS on and check `build/crash/` stays empty (`LARECOMP_VK_TRACE=1` logs the exit).
- Open leads from the same report (not changed here; Windows-only, unverifiable on this machine). The Streamline
  integration never calls the common plugin's `presentCommon()` (one warning per session: "internal bookkeeping and
  garbage collection will not run"), tags its resources without `sl::Resource::desc` (the SDK header says the
  description is mandatory on Vulkan) and hands the R8 reactive mask to `kBufferTypeBiasCurrentColorHint`. The session
  logs 425,692 `isFormatSupported Cannot have undefined format` errors (12 per frame, 64 MB in 10 minutes; the Streamline
  spam also buries the useful lines) and 64 `getResourceSize … format 0 native 9` (`native 9` = `VK_FORMAT_R8_UNORM`,
  the reactive mask). Worth fixing next: fill `desc` with the `VkImageCreateInfo` and tag the mask as
  `kBufferTypeReactiveMaskHint`, then re-run the same session and check the log says 0 errors.
- The report's first symptom (the Monado's ether/particles missing in in-engine cutscenes) still needs a save and a
  reference image; the cheapest A/Bs for the reporter are `cutscenes = 30` (or `XCDE_CUTSCENE_UNQUANTIZE=0`, the #181
  change shipped the day before), `occlusion = off`, a 16:9 window, `frame_gen = 0` and `XCDE_XFB_SHADOW=0`.

- Update (same evening, the reporter's own A/Bs): with FSR 3.1 and with the bilinear upscaler the Monado FX are
  still missing, and those two sessions exit **cleanly** — so the presentation stack (DLSS, FSR 3, frame
  generation, jitter/HUD snapshot) is out, and the exit crash reproduces only when DLSS is enabled, which is the
  control for the fix above. The triage note records both runs.

- The missing FX is the **#181 cutscene unquantize's third gate** (2026-11-23, found with the reporter's save): at more
  than 30 FPS the snap-track time bypass misses the exact 30 Hz key times and the cutscene track that enables the
  Monado's ether glow / ring lens never triggers. `XCDE_CUTSCENE_UNQUANTIZE=0` and a binary-patched build with only that
  gate requantized both restore it; occlusion was ruled out. Fix: the third bypass is removed from
  `games/xcde/patches.py` (the clock and camera gates keep the #181 smoothness); regeneration and the #181 re-measure
  are pending. Workaround meanwhile: `cutscenes = 30` in the launcher.

Triage of both symptoms, the minidump findings and the A/B table:
[summary.md](../evidence/2026-11-23-issue-216/summary.md).

## 2026-11-23 — launcher under non-ASCII install paths (GitHub #218)

- Symptom: on Windows, with the package under a folder like `C:\Users\João Santos\Monado`, the launcher starts
  nothing — "Could not start the game code build (error 267)", "curl.exe could not be started (error 267)" — and its
  settings file is not read (defaults silently).
- Cause: the launcher's paths are UTF-8 (`SDL_GetBasePath`, the environment), but they went to the ANSI Win32 calls
  (`CreateProcessA`'s `lpCurrentDirectory`, `CreateFileA`, `MoveFileExA`, `SetEnvironmentVariableA`,
  `FindFirstFileA`, `ShellExecuteA`) and to the CRT (`fopen`, `remove`, `stat`). Windows reads those bytes in the system
  code page: `João` (`C3 A3` in UTF-8) is `JoÃ£o` in CP1252, a folder that does not exist, so `CreateProcessA` failed
  with `ERROR_DIRECTORY` (267) before the child started.
- Fix: new `runtime/host/utf8_path.h` (UTF-8 → UTF-16, then `_wfopen`/`_wremove`/`_wrename`/`MoveFileExW`; plain libc
  elsewhere). `atomic_file.h` and `ini_writer.h` save through it, so the game's settings/caches get the same handling.
  The launcher starts all six children with `CreateProcessW` (wide executable, command line, working folder), opens its
  logs and progress files with the wrappers, reads/writes `PATH` and the Diagnostics environment as UTF-16, lists mods
  and builds the report with the wide APIs, opens folders with `ShellExecuteW`, and uses `SDL_GetPathInfo` instead of
  `stat`. `curl` writes to the relative `build/update_check.json` (its working folder is the root already) so a child
  that decodes argv in the system code page cannot mangle the path.
- Tests: `tests/native/test_utf8_paths.c` (Linux and Windows; wired into `scripts/native_tests_linux.sh`,
  `scripts/native_tests.sh` and `tools/diag/validate_port.py`) makes a `João-😀` folder, opens/renames/replaces/removes
  files there, round-trips the shared INI writer and — on Windows — starts `cmd.exe` in it with `CreateProcessA` (the
  reporter's 267) and with `CreateProcessW` (must run). `tests/unit/test_launcher_utf8_paths.py` pins the source
  contracts (no ANSI Win32 call left, wide children, UTF-8 file helpers, shared writers).
- Verified under Wine 11 (Proton-CachyOS, code page 1252) with the real Windows launcher built by zig + the project's
  ucrt64 SDK: the fixed build writes `build/launcher.log` and starts stand-ins for `curl.exe` and
  `monado-gamebuild.exe` under `Z:\…\João-😀\…`; the same test with `launcher.cpp` from `HEAD` starts neither and
  writes no log (`CreateProcessA` 267). Route, outputs and limits:
  [summary.md](../evidence/2026-11-23-issue-218/summary.md).
- Still open: the game's own paths are ANSI on Windows (`plat_exe_path` = `GetModuleFileNameA`, `getcwd`, `stat`,
  `fopen` in `runtime/paths.c` and the ~90 file calls elsewhere), so a package under a non-ASCII folder is expected to
  stop at the game's data-root check. Tracked as `T-UTF8-RUNTIME`; a run of the shipped package under
  `C:\Users\João\…` is still worth doing. The Windows CI job (windows-latest) built the launcher with the ucrt64
  SDK and ran `tests/native/test_utf8_paths.c` green (run 45093578036: `test_utf8_paths_build: PASS`,
  `test_utf8_paths: PASS`).

## 2026-11-23 — the game under non-ASCII paths (GitHub #218, second half)

- Measured, not assumed: with the #220 launcher fix the game could start under `Z:\…\João-😀\…`, but stopped at
  `[fs] no romfs folder at targets/romfs` → `FATAL: cannot open targets/romfs.bin`. mingw's `opendir()` makes the path
  absolute with `_tfullpath` → `GetFullPathNameA` (ANSI, MAX_PATH); in a non-ASCII working folder the search runs in
  "JoÃ£o" and returns no entries, while relative `fopen`/`fstat`/`read` (resolved by the OS against the wide working
  folder) kept working. Proof: a relative folder with 2 files listed **0 entries** from inside `João-😀`, 5 from an
  ASCII folder, and `FindFirstFileW("targets\\romfs\\*")` works in the João folder.
- Fix: `runtime/platform/dir_utf8.h` (new) — `xcde_opendir/readdir/closedir/telldir/seekdir` over
  `FindFirstFileW`, names as UTF-8, `d_type` from the Windows attributes; the whole folder is read at open (the game
  asks for an entry count before reading). `services/fs.c`, `services/romfs_virtual.c`, `nvn/vulkan/precompile.c` and
  `paths.c` use it; on Linux it is `opendir`/`readdir`.
- The other absolute-path sites: `runtime/host/utf8_path.h` grew `_wopen`, `wstat`, `_wmkdir`, `_wrmdir`, `_wchdir`,
  `_wgetcwd`, `GetEnvironmentVariableW` and `LoadLibraryW` wrappers. `runtime/loader.c`, `services/fs.c`,
  `services/romfs_fd_cache.h` and `services/romfs_virtual.c` open, stat and read through them (a `--game <absolute
  dump>` path with accents works), `gamelib.c` loads the game library with `LoadLibraryW` and reads `LARECOMP_*`
  paths as UTF-8, `settings_ini.c` reads `XCDE_INI`/`xcde.ini` the same way, `fsr4.c` loads APS components and model
  paths the same way, and `platform/windows.c` gained `plat_argv_utf8` (argv parsed from the wide command line) and
  writes `lasrecomp.log` next to the exe with `GetModuleFileNameW`/`_wfreopen`.
- T135 relaunch (`runtime/host/main_boot.c`) and the crash minidump helper (`runtime/diag/crashdump.c`) start their
  child with `CreateProcessW` and the wide exe/command line; `enter_install_dir` uses `_wchdir`. `XCDE_TEST_RESERVE_FAIL=1`
  forces the relaunch once (the collision is random) so the route can be re-tested.
- Tests: `tests/native/test_utf8_paths.c` now also chdirs into the `João-😀` folder, enumerates `.` through the shim
  and (on Windows) reports the CRT's 0 entries next to it, and reads a UTF-16 environment value; new
  `tests/unit/test_runtime_utf8_paths.py` pins the source contracts.
- Verified with the Wine test bed (`docs/evidence/2026-11-23-issue-218/summary.md`): the game boots and renders
  thousands of frames from `João-😀\Built` with a relative `targets/` (the run after the last change: 2,055 frames at
  30 fps); `XCDE_TEST_RESERVE_FAIL=1` relaunches into the game; `XCDE_TEST_CRASH_AT=150` writes
  `crash/crash_*.txt` **and a 296 KB `.dmp`** (minidump helper exit 0); a detached launch (no standard handles) writes
  `build/lasrecomp.log` in the João folder; `--game` with the absolute `João-😀\…\targets` path loads the game and
  renders (3,463 frames). Linux native tests and CI are green; the Windows CI job compiles the runtime and runs the
  native test on windows-latest.
- Review follow-ups (same PR): `xcde_opendir` sets `errno` like the CRT it replaces (`ENOENT`/`EACCES`/`ENOTDIR`/
  `ENOMEM`/`EIO`, and `services/fs.c`'s `OpenDirectory` reports it to the game) and gives up on a folder whose
  enumeration fails mid-way; the precompiler's own `stat`/`fopen`, `XCDE_PRECOMPILE_LIST` and `XCDE_VARIANTS_SEED`
  use the UTF-8 wrappers (an absolute non-ASCII `--precompile` root works); `plat_argv_utf8` keeps the complete CRT
  argv if one argument cannot be converted instead of dropping it; the save-tree `mkdir`/`rmdir`/`rename`/`remove`
  calls and the path-valued diagnostic variables (`XCDE_DUMP_MEM`/`_EACH`, `XCDE_DUMP_HEAP`, `XCDE_FRAME_HASH`,
  `XCDE_INPUT_REPLAY`/`RECORD`, `XCDE_USAGE`, `XCDE_HLE_COVERAGE`, `XCDE_SAMPLE_OUT`, `XCDE_TOUR`) use them too.
- Leftovers (none on the start/play path): `services/kbicons.c` still opens its cache / mod icon files with the
  narrow CRT (relative ASCII names in practice), `platform/win_compat.h`'s `realpath` shim (`_fullpath`) is not used
  by the game, and developer-only debug switches that take a path (`XCDE_GLSL_DIR`, `XCDE_REC_OUT`) are still narrow.
  The reported install, dump and save paths are covered.

## RecompLauncher support (T279, 2026-11-23)

- `recomplauncher.json`: the player's copy is the named input `game` (the top-level `game` field and `{game}` are
  deprecated in RecompLauncher's format); one file covers the Windows zip and the Linux AppImage (`start.program` and
  `prepare.program` list both, with one argument list); `prepare.timeout` (not in the schema) is gone, `prepare.done`
  is `gamebuild/build.json`; `system` (Windows 10, glibc 2.39, Vulkan 1.2) and `exit_codes` (2: no copy) added.
  Validated against https://recomplauncher.com/schema/recomplauncher.json (the old file failed it on
  `prepare.timeout`, and release packages added `prepare.version`).
- `tools/package/make_portable.py` copies the manifest unchanged (RecompLauncher runs the setup step again after
  every new release; the builder's fingerprint makes that a no-op when nothing changed).
  `tools/package/make_appimage.py` puts it at the AppDir root, where RecompLauncher reads it from the AppImage.
- `packaging/linux/AppRun`: `--game <dump>` plays without the `targets` link, `--prepare` runs the bundled builder.
  RecompLauncher passes `MONADO_DATA_ROOT={install}`, so the Linux install keeps the Windows layout.
- `tools/gamebuild/gamebuild.py`: `--prepare` is accepted (and ignored), and with `RECOMPLAUNCHER=1` every progress
  update is also printed as `progress <0..1> <text>`; "Already built" when the build is up to date.
- `runtime/nvn/vulkan/device.c`: `RECOMPLAUNCHER_MODE=bigpicture` opens the window fullscreen without changing the
  saved setting. `tools/launcher/launcher.cpp`: no update check at start under RecompLauncher.
- Shaders in the setup step: `prepare.options` has a "Prepare the shaders now" tick (on by default) that adds
  `--precompile`. `tools/gamebuild/gamebuild.py` then runs `<game> --precompile <dump>` from the data root after the
  game code (built or already up to date), with the game from `MONADO_GAME_EXE` (AppRun) or `build/xcde.exe` beside
  the Windows builder. The bar is 70% build, 30% shaders; a precompile whose `cache/precompile_done.txt` stamp matches the
  executable is skipped (the launcher's own check), and a failed one is logged in `build/last_precompile.log` without
  failing the setup. A frozen builder gives the game back the original `LD_LIBRARY_PATH` and resets its Windows DLL
  folder first.
- Tests: `tests/unit/test_recomplauncher_support.py`, `tests/unit/test_make_portable.py`; the unit suite, the package
  guard and the documentation/path checks pass on Linux. Not done here: a full setup and Play from RecompLauncher
  (needs a dump), and a Windows build of the two C/C++ edits (CI compiles them).

## .nup packages as the dump (T280, 2026-11-23)

- **Constitution art. II.1 changed** (needs a changelog entry with the reason): from "only exefs/ and romfs/ already
  extracted" to "already decrypted: extracted to folders, or in a `.nup` package that stores them uncompressed, read
  in place and never converted". Reason: a `.nup` is a plain, already-decrypted container of the same exefs and
  romfs (RecompLauncher reads it by build ID without keys), so accepting it keeps the article's intent (the player's
  own dump, no keys, nothing decrypted by Monado) while sparing players an extraction step and 15 GB of loose files.
  Encrypted containers (`.nsp`, `.xci`, `.nca`) are still refused.
- `runtime/services/game_files.c` and its header (new): the dump as a folder or a package; `gf_init`, `gf_source`/`gf_read`/
  `gf_pread`/`gf_open` for a game path, and the package tree (`gf_pkg_*`) for listings. A compressed or incomplete
  package is refused with the reason.
- Readers moved onto it: `runtime/loader.c` (NSOs), `runtime/host/main_boot.c` (`gf_init`, `main.npdm`),
  `runtime/services/romfs_virtual.c` (`scan_package`, files read at their offset in the package),
  `runtime/services/fs.c`, `runtime/hle/movie.c` (FFmpeg custom I/O), `runtime/hle/quickstep_native.c`,
  `runtime/services/kbicons.c`, `runtime/nvn/vulkan/precompile.c` (`list_package`). A folder dump reads exactly as
  before.
- Builds: `services/game_files` added to CMake, `scripts/build_{boot,linux,rt_gfx}.sh`, `scripts/link_{boot,gfx}.sh`
  and `tools/diag/validate_port.py`.
- Tools: `tools/extract/nup.py` (new), `check_dump.py` (a package's exefs and romfs manifest), `manifest.py`
  (`manifest_of`), `gamebuild.py` (`exefs_folder`, a fingerprint by module size and build ID, exit code 2 for a
  package that can't be used), the frozen builder bundles `nup`.
- AppRun `--game` takes a `.nup`; `recomplauncher.json` offers a folder or a `.nup` file.
- Tests: `tests/native/test_nup_package.c` (in `scripts/native_tests_linux.sh`), `tests/unit/test_nup_package.py`;
  `test_runtime_utf8_paths.py` follows the reads into `game_files.c`. Checked on a real XCDE package (base game):
  parsed, 18,544 files, refused by build ID. Not done: the Windows native test (the Windows `pread` lives in
  `runtime/platform/windows.c`).
- 64-bit offsets on Windows: the Windows build has a 32-bit `off_t` and its stat size is 32-bit (`_wstat64i32`), so
  the first real run did not see a 15 GB package as one (no shader files found) and reads past 2 GB would have been
  cut. `gf_pread_at` (ReadFile with a 64-bit OVERLAPPED offset; `pread` elsewhere) and `GetFileSizeEx` replace them for
  package reads, its size and its detection; `romfs_virtual.c` and `movie.c` read through it.
- Played from a real 2.0.0 package (14.6 GB, base game plus the v262144 update) on Windows with the release runtime
  (RTX 5080): the setup step built the game code (126 s) and precompiled 9,823 programs from the package's 8,124
  shader files (0 failed); the game reached the title screen at 30 FPS. A cutscene from a package was not reached.

## Shader precompile speed and progress (T281, 2026-11-23)

- Why it was slow (measured on the low-end dev PC: i7-3770K, GTX 1050 Ti, 16 GB; an LD_PRELOAD timer around
  `shaderc_compile_into_spv`, `vkCreateGraphicsPipelines` and `uncompress` on an unmodified build, plus a 312-file
  subset of the dump): the cost is the CPU compilers. A fragment shader costs 82 ms of shaderc on average (29 ms
  median, p90 273 ms) because fragments run spirv-opt by default – 7.5x a vertex shader (5.3 ms) and ~80 % of the
  per-stage CPU; NVIDIA's own compile of each new module adds 27–55 ms. Maxwell → GLSL translation itself is trivial
  (0.2–1 ms per stage) but was serialized behind one global lock; with warm caches that lock was the whole critical
  path. The scan reads 8.1 GB and inflates 14.0 GB, and the 25 >64 MB map/model files were processed last and one at
  a time: a ~29 s serial tail of the 52 s phase.
- `runtime/nvn/maxwell/translate.c` + `shader.h`: the translator is re-entrant now – the `RSC2`/`img_coord` scratch
  rings and the guest-heap range (`maxwell_gmem_base/size`) are thread-local. `runtime/nvn/vulkan/exec.c`:
  `xlat_lock`/`xlat_unlock` skip the global lock for threads running their own precompile jobs (`tl_inline_jobs`); the
  game's single translator thread still takes it.
- `runtime/nvn/vulkan/precompile.c`: the offline precompile uses all logical CPUs but one (was the in-game
  `xcde_shader_workers`, cpus-4 = 4 here), with only 4 build workers during the scan and the rest joining after it
  (7 workers starved the zlib inflate: 32.4 s vs 21.8 s scan); the scan sorts the biggest files first and allows up
  to N >64 MB files at once (N by RAM: 4 at 16 GB, 2 at 8 GB) instead of the serial tail; progress reports the four
  passes (scan, build, seed, pipelines) weighted by the previous run's measured pass times
  (`cache/precompile_times.txt`), so the launcher's bar moves through the seed and pipeline passes and can show the
  time left (it used to reach 100 % at the end of the build, stand still, then jump back for the pipelines pass); the
  seed pass skips the jobs the program pass already built (465 of 1,170 on the subset; 5,484 of 9,045 for the whole
  game); jobs on the crash skip list are reported as "skipped", not "failed".
- `tools/launcher/launcher.cpp`: reads the new progress format and shows "pass N of 4 · name · done/total · ~min
  left"; `pc_stop` deletes `cache/precompile_inflight.bin` because a stop the user asked for is not a driver crash
  (the next run used to move those in-flight jobs to the permanent skip list – the 92 entries in the dev cache were
  ~23 cancels × 4 workers); the explicit "Precompile shaders" button clears the skip list and a stale in-flight
  record so the failed jobs are retried. `tools/gamebuild/gamebuild.py` reads the same progress format.
- Measured, old vs new build back to back: warm rerun 8.37 → 1.55 s (5.4x), warm with driver libraries and whole
  pipelines 24.8 → 3.6 s (6.9x), cold SPIR-V 32.1 → 27.8 s (-13 %, shaderc-bound with 7 threads on 4 cores), full-dump
  scan 40.6 → 21.1 s (-48 %). The SPIR-V cache after a cold subset run is identical old vs new (2,133 entries, same
  bytes): the parallel translation and the seed dedupe change no output.
- Tests: `tests/unit/test_recomplauncher_support.py` (the new parser, the cancel/skip-list source contracts), the
  full unit suite (196) and `scripts/native_tests_linux.sh`. Left open: the fragment-spirv-opt default needs an
  in-game FPS A/B (86 % of a fragment compile is spirv-opt); a build-time fingerprint of the translator inputs to
  skip the rerun after builds that cannot change any shader; and the whole-pipeline pass policy on low-end PCs.

## 2026-11-24 — incremental shader precompile (T282)

- The user asked to "do incremental precompile": after T281 a rebuild that cannot change the shaders still precompiled
  everything again, because `cache/precompile_done.txt` named the executable's size and time (T211). Measured on the
  low-end PC, full dump, warm cache: a full re-run took 367.8 s (scan 32.7, build 316.3, seed 1.0, pipelines 16.6) and
  393.3 s back to back - every time the game executable changed for any reason.
- `tools/build/shader_sig.py` (new) fingerprints the sources that decide the precompiled artifacts: the Maxwell-to-GLSL
  translator (`runtime/nvn/maxwell/`, recursively), the GLSL-to-SPIR-V compiler (`runtime/nvn/vulkan/shaders.c`, `shaders.h`, `vk.h`),
  the precompile's own program/key guesses (`runtime/nvn/vulkan/precompile.c`), the shader content hash it duplicates
  (`runtime/nvn/objects.c`) and the runtime acceptance of the precompiled SPIR-V (`runtime/cache_validation.h`). CMake
  generates `build/inc/shader_sig.h` from it with a custom command (only `precompile_sig.c` includes it, so a
  translator change recompiles that one unit); both shell build scripts generate it, and `tools/diag/validate_port.py`
  compiles the unit with `-DXCDE_SHADER_SIG="validation"` instead (it never generates the header). exec.c's build path
  is covered by `runtime/nvn/vulkan/precompile_rev.h` (`XCDE_PRECOMPILE_ARTIFACTS_REV`), which is mixed into the
  signature.
- `runtime/nvn/vulkan/precompile_sig.c` (new; native test `tests/native/test_precompile_sig.c`) computes the run
  signature: the build fingerprint, the artifacts revision, the environment switches (presence and value: the SPIR-V
  optimisation `LARECOMP_VK_OPT`/`XCDE_FS_OPT`, the translator switches that change the emitted GLSL and the
  precompile's `XCDE_PRECOMPILE_LIBS`/`PIPELINES` pass policy), every file under `<dump>/romfs` by relative name, size
  and mtime (for a `.nup` package: its 64-bit size and mtime - Windows' struct stat is 32-bit, the T280 trap) and the
  shipped variant seed. A root must be a dump folder with a readable `romfs/` or a `.nup` package file; one unreadable
  file inside romfs is skipped like the shader scan skips it. Deliberately not covered: `cache/variants.bin` (it grows
  while playing and must not invalidate the cache) and the graphics driver, including the Vulkan route / selected
  adapter from xcde.ini (after a driver update, a GPU switch or a route change press "Precompile shaders").
- `runtime/nvn/vulkan/precompile.c`: the done stamp gained a `sig <hex>` line and lost the `exe <size> <mtime>` one;
  new `--precompile-status <dump>` mode (exit 0 current, 1 needs preparing, 2 game files unreadable) that touches no
  cache, no scan and no Vulkan device; `--precompile` exits at once when the stamp's signature matches the sources
  (`XCDE_PRECOMPILE_FORCE=1` runs the passes anyway). `runtime/host/main_boot.c` dispatches the new mode before any
  platform/GPU init.
- `tools/launcher/launcher.cpp`: `pc_done()` runs `<game> --precompile-status targets` (and writes its one line to
  `build/last_precompile_status.log`) instead of parsing the stamp; the answer is memoized because the UI asks every
  frame, and dropped when the builder creates the executable, a precompile ends, another dump is selected, the settings
  or the environment rows are edited, or the executable itself changed (it asks again; the runtime then decides by
  fingerprint, so an unrelated rebuild still keeps the cache). The status child gets the same `xcde_env.ini` environment
  as the precompile (`apply_env()`), because those options are signature inputs, and it is asked before the window is
  shown. The explicit "Precompile shaders" button passes `XCDE_PRECOMPILE_FORCE=1` to its child instead of deleting the
  done stamp (a spawn that fails cannot lose a valid cache; the runtime clears the crash/in-flight lists itself), and
  exit code 2 ("game files unreadable") does not start a doomed run. `tools/gamebuild/gamebuild.py`:
  `precompile_status` runs the same command from the data root with a timeout and keeps 0/1/2 apart before
  RecompLauncher's setup step.
- The measurements also exposed an older reason slow reruns never got faster: the cache never converged (consecutive
  full runs compiled 19,878 / 7,685 / 6,959 SPIR-V stages). The found shaders' named-input masks
  (`found[].int_in`/`named`) were never initialized after the `realloc`: every container that does not name its inputs
  left heap garbage there, so the build made random integer-input variants of those shaders (17,251-19,610 "named
  variants" per run; the real count is 87). And since T281 the build workers started during the scan, copying the
  masks while the scanners were still merging them. Both fixed: the fields are initialized when a shader is added and
  the build workers start after the scan. A forced warm full run is now 54.8 s / 57.6 s (scan 20.2/21.8, build
  13.3/14.2, seed 1.0/1.2, pipelines 19.3/19.7) with 8 and then 0 SPIR-V compiled - deterministic.
- Measured after the fix: `--precompile-status` on the full dump 78-108 ms (18,544-file walk, including process start);
  `--precompile` with a current cache 87/95 ms ("nothing to do") instead of a 55-393 s run; touching the executable (a
  rebuild that changes no shader source) keeps the cache current; `XCDE_FS_OPT=0` and a changed game-file mtime report
  "needs preparing" in ~50 ms; the subset functional runs (312 files, 1,464 programs) show the same: cold 1,464
  programs in 41.6 s (2,301 SPIR-V compiled), then status 57 ms, early exit 52 ms, forced warm re-run 1.9 s (0 SPIR-V
  compiled). Two forced full runs after the fix compiled 8 and then 0 stages: the SPIR-V cache is deterministic now.
  The game booted to the title with the new binary at 30 FPS, 619 frames, 0 compile failures.
- Tests: `tests/unit/test_precompile_incremental.py` (fingerprint and the runtime/launcher/builder/build contracts),
  `tests/unit/test_recomplauncher_support.py` (the builder asks the status and does not start a current precompile),
  `tests/unit/test_launcher_utf8_paths.py` (the new wide-API child process), the native suite (the new signature test),
  `python -m unittest discover -s tests/unit`, `tools/check_docs.py`, `tools/check_paths.py`, `package_guard.py --git`
  and a runtime-only CMake configure that builds the generated header and the new unit.
- Not verified here: the Windows build (the new code uses the existing wide-API patterns; CMake, both shell scripts and
  `validate_port.py` were updated) and a real RecompLauncher setup run.

## 2026-11-24 — PR review fixes (T281/T282)

Review follow-ups on the two commits above (the Windows runtime is still not executed here):

- Precompile: clamp `nscanners` to the 64-entry thread array (a >128-logical-CPU Linux host overflowed the stack; the
  CPUs count is not bounded); bound the >64 MB scan budget by bytes (`RAM/8`) as well as by file count; require
  `cache/spirv.idx` for "current" (a truncated pack alone must not claim the cache is there); remove the done stamp only
  after `gf_init` validated the root; `XCDE_PRECOMPILE_FORCE=1` now also clears the crash skip list and the in-flight
  record, so the launcher button can force a retry without deleting anything itself; `job_built()` is recorded only for
  variants that actually built (the seed pass no longer skips a failed variant); an exact `sig ` line match; a
  `--precompile` with a plain file as root exits 2 and leaves the stamp alone (the signature validates the root).
- Signature: 64-bit root metadata on Windows through the wide API (the T280 `.nup` case: a 15 GB package through
  `_wstat64i32`); environment switches are mixed by presence *and* value (a set-but-empty `XCDE_FS_OPT=` is not unset);
  the translator's GLSL switches and the precompile's pass switches are covered; `runtime/nvn/objects.c` and
  `runtime/cache_validation.h` join the build fingerprint, the translator folder is hashed recursively, and
  `precompile_rev.h` covers exec.c's build path; an unreadable entry inside romfs is skipped like the scan skips it, a
  directory recursion cap turns a symlink loop into "unreadable", and a folder without `romfs/` or a package without
  the `NUP` magic is "unreadable", not "stale".
- Translator re-entrancy: the remaining function-scope statics reachable from `maxwell_translate` (the lazy `getenv`
  caches and the two diagnostic counters) are `_Thread_local`; `g_wide_box_possible` is `_Atomic` (the render thread
  writes it on a resize while precompile workers read it).
- Build/launcher: a selective `scripts/build_rt_gfx.sh <unit>` rebuild always regenerates the fingerprint header and
  recompiles `precompile_sig` (a translator edit + relink could otherwise carry a stale fingerprint and skip the
  re-precompile); `validate_port.py` builds `test_precompile_sig` once (it was listed twice) and warning-strict; the
  status probe is skipped while a precompile runs, answered before the window is shown, and `--shot … precompile` forces
  a run so the screenshot still shows the bar; the Windows `pc_stop` retries the in-flight delete (TerminateProcess is
  asynchronous) and the memo is dropped when a stop happens.
- Tests: native signature test now builds a unique temp root (a killed run + PID reuse cannot wedge it), checks the
  isolated removal, a same-size mtime-only edit, a plain-file root, a folder without romfs, set-empty vs unset options,
  a translator switch and a pass switch; new `tests/native/test_translate_threads.c` translates the two scratch-ring
  users on 8 threads and compares every GLSL source with the serial output (Linux native suite and Windows
  validate_port); unit tests updated for the force/memo/exit-code contracts and the new fingerprint inputs.
  `scripts/ci.sh`: 220 unit tests (10 skipped); native suite and a runtime-only CMake build of the changed units pass.

## 2026-11-24 — post-merge PR #231 review fixes

- Windows cache validation now uses a 64-bit file-size query, so a valid `cache/spirv.pack` larger than 2 GiB does not force a
  full precompile after every build.
- The translator's remaining lazy diagnostics caches are thread-local. The parallel translation test now holds workers at a
  start gate, compares their concurrent first translations with a serial baseline generated only after they join, and checks
  thread-creation failures.
- A precompile writes a current signature only after the scan and all build passes complete without unexpected failures.
  Source reads and xbc1 decompression share RAM-bounded admission budgets; scanner count is RAM-aware and every worker phase
  joins only threads that started.
- A forced rerun validates the root and invalidates the old stamp before deleting crash-retry records, and performs that
  deletion only after Vulkan initialization succeeds. Loose-SPIR-V mode has its own completion marker; a persistence-disabled
  run cannot stamp the cache current.
- The build fingerprint now includes the game-file reader and the GLSL replacement headers (bloom and GTAO). The runtime
  signature includes the corresponding replacement/patch switches, GPL/layout policy and SPIR-V cache-mode options; the
  artifacts revision was bumped for the GTAO change already on main.
- The launcher no longer reports an unknown status probe as prepared, retries verification explicitly, and restores/unsets
  Diagnostics environment rows when they are removed. RecompLauncher's builder skips the unbounded full run after a failed
  status probe and treats a full-run spawn failure as non-fatal.
- Validation: 242 unit tests (10 skipped), the Linux native suite, focused Clang/GCC signature tests, a cold-start translator
  TSAN run, targeted Clang compilation of `precompile.c`, and ASan/UBSan cache-mode/scanner harnesses (including a sparse
  3 GiB pack) pass. The Windows branch was source-reviewed but not executed locally.

## 2026-11-24 — PR #247 review follow-up

- Only required scan/base-program failures block a current stamp. Extra/named guesses, seed records and whole pipelines
  remain best-effort; their failures are reported without forcing a full rerun on every launch. `n_built` counts base
  programs again, and incompatible variant-record sizes are skipped before creating jobs.
- `--precompile-status` returns 3 when SPIR-V persistence is disabled. The launcher and RecompLauncher builder show that
  precompilation does not apply and skip the repeated full pass; the explicit Precompile button is disabled and
  `pc_start` refuses to spawn the same no-stamp run.
- The scan budget has a separate large-file slot counter, so small files no longer delay a `>64 MiB` container. Unreadable
  shader containers and directories make the signature/scan incomplete instead of being silently skipped. Only entries
  proven irrelevant are skipped (a known non-directory type and `ENOENT`/`ENOTDIR`, e.g. a dangling mod file); `EACCES`,
  other errors and `DT_UNKNOWN` stay fatal so an inaccessible subtree cannot be missed.
- A shared `xcde_utf8_file_info()` helper gives the game-file reader, signature walk, precompile listing and cache validator
  64-bit metadata on Windows. The native UTF-8 path test now creates a sparse 3 GiB file and verifies its reported size.
- `XCDE_GLSL_DIR` hashes the override `.glsl` bytes as well as the directory path, so in-place debug-shader edits invalidate
  the precompile signature. exec.c now accepts an override only when it is a regular file and seek/tell/read succeed (a
  directory can be `fopen`ed on Linux and used to look like an empty shader); non-regular or unreadable entries are
  skipped with a warning, and regular files of any size are hashed.
- POSIX `xcde_opendir` now checks `readdir`'s error state, so a partial directory listing cannot make the signature or the
  precompile scan look complete. The signature walk and precompile listing share one path limit.
- Diagnostics environment edits invalidate the memoized precompile status. The explicit Precompile button checks the
  applied environment directly for `LARECOMP_VK_NO_SPIRV_CACHE`, so it needs no synchronous status walk and re-enables as
  soon as the variable is removed.
- A precompile run that finds no shader files but recorded scan failures (a missing/corrupt package `romfs`, for example)
  now exits 2 as unreadable instead of 1 as stale, so the launcher and builder do not retry a doomed run.
- Variant records are validated before they can become jobs and again as the last line of defence: `ncolor` is limited to
  the eight fixed colour slots, and sample counts, attribute bindings/streams, topology, logic-op and the shader-key
  fields are range-checked. A correctly sized but corrupt `cache/variants.bin` or seed can no longer reach
  `pipeline_whole()`'s `cba[8]`/`write_mask[8]`; the game's own prewarm uses the same validator.
- The effective `xcde.ini` GPU pipeline policy (`gpu_profile` compatibility, `gpu_gpl` on/off) is loaded before
  `LARECOMP_HIDDEN` makes `settings_load()` ignore the file, and is part of the cache signature. The precompile now warms
  the same libraries/whole pipelines the game will ask for, and changing the policy invalidates the cache. PLAY and the
  explicit precompile save pending settings before the status probe/child starts: the probe and the child read
  `xcde.ini`, so without the save they could approve (or warm) the previous policy while the game starts with the new one.
- Diagnostics environment edits and "Clear shader cache" also drop the footer's previous status line. The clear button
  is disabled while a precompile or game-code build is running, so it cannot delete cache files underneath it, and it
  removes the loose `cache/spirv/*.spv` files too (previously the non-empty directory was left in place).
- A status probe that takes a second or more is no longer retried automatically from the launcher's render path; the
  retry deadline is measured after the probe, and only PLAY or another explicit action retries a slow UNKNOWN.
- "Clear shader cache" removes `cache/precompile_done.txt` and `cache/precompile_loose_done.txt` (the old code removed the
  never-written `cache/precompile_sig.txt`) and drops the memoized status, so the next frame cannot keep reporting CURRENT.
- Validation: 258 unit tests, the Linux native suite, focused Clang/GCC signature and sparse-file tests,
  targeted Clang syntax checks for `precompile.c`/`exec.c`, and the Linux launcher syntax check pass. Windows execution is
  still pending; the sparse-file test is included in the Windows validation suite.

## 2026-11-26 — HUD at the screen edges on 16:10 (T283)

- At 16:10 the HUD sat in the centred 16:9 box, with a gap above and below it. HUD groups on the top or bottom edge
  now move to the window's edge. This reuses the HUD-size grouping (`runtime/ui_scale.h`), so HUD size and edge
  placement work together. Menus, markers, speech bubbles and popups away from the edges stay where they are.
  There is no setting: it follows the window shape (`XCDE_UI_EDGES=0` turns it off, for comparison captures).
- Frosted / scene-sampling HUD pieces read a copy of the window moved the same way (scale plus offset). The copy's
  blit is clipped, because a shifted source goes past the window texture.
- Area switches: the load-screen fade (#183 programs) now keeps the 16:10 shape held, so the black screen fills the
  window instead of dropping to a 16:9 box for the length of the load.
- Prior art: xcx-recomp `8b528f4` solves the same problem by grouping on the game's UI node and moving menus too.
  Recorded in the shared catalog (TECHNIQUES.md §11) and in [RECOMP_KNOWLEDGE.md](../reference/RECOMP_KNOWLEDGE.md) §17.
- 16:10 camera: the scene now keeps the 16:9 horizontal view and shows more at the top and bottom (vertical field of
  view 40.0 -> 44.0 degrees at 16:10). Before, it kept the vertical view and cut the sides, so the target reticle and
  the bars over heads, placed with the game's 16:9 projection, drifted off what they mark (25 px at mid-screen at
  1280x800). Game-code patch at `0x70006f822c` -> `xcde_scene_fov`; `XCDE_TALL_VIEW=0` restores the old view. This
  changes GAMELIB_ID, so the launcher rebuilds the game code once.
- Battle: the bottom HUD (the arts palette's help line, the palette) no longer jumps up and back at a battle's start.
  The game's zooming ring effect, one window-sized draw, was grouped with the HUD and turned it into a "window" that is
  left as drawn. Effects (window-sized, changing size) now join no group, and a piece on the top or bottom edge keeps
  its edge for up to 45 frames while its group disagrees. Also fixes the same pop at HUD sizes under 100 %.
- At 60 / 120 fps (the FPS option) the arts palette still flicked up and back after the battle-start ring: the HUD's
  holds counted frames and were 2-4x shorter there. They are now game time (each frame weighs 30 / the FPS option, so
  30 fps is unchanged), a window-sized glow shown for less than 400 ms counts as an effect, and the "menu open" check
  is 4 frames of 30 fps (16 at 120).
- Battle: the "Chance" banner over the arts palette no longer jumps up and back (many times a fight at 16:10). It sits
  40 px over the palette, slides in by a few pixels, and sparks around it made the bottom HUD a "window" for a moment;
  each of those left it at its 16:9 place. A wide banner centred just over the bottom HUD now belongs to it, is never
  taken for a marker, and keeps its edge like the palette does. Found in real play with a new log,
  `XCDE_UI_EDGE_LOG=1` (off by default).
- Battle: the "!" badges on the arts, the art slots as the palette changes, and the slot selector no longer drop to
  their 16:9 place for a few frames. A HUD piece that has been on the bottom (or top) edge since it appeared keeps it
  while the rest of its group is there, even through a moment when an effect over it makes the group look like a window.
  The "!" badges themselves wobble by half a pixel, which made them count as markers in the world (never moved); a
  marker must now have travelled more than 6 px from where it appeared.
- Menus at 16:10: the title bar and the button bar (and the description line over it) are at the window's edges, like
  the HUD; panels, lists and windows stay where the game puts them. Main menu, its screens, the System menu and the Load
  list checked; nothing to set (`XCDE_UI_EDGES=0` turns both off).
- Fixed a rare crash at boot: the checks that swap in the improved bloom / GTAO / lighting shaders read past the end of
  a small shader's copy.
- 16:10 (2026-11-28): a quest screen's button bar and the title screen's corners and lower lines no longer jump back
  to their 16:9 place 1.5 s in. A big layer behind them (the quest panel, the title's logo) no longer groups with them.
  Later the same day, after play still showed both: pieces shown as drawn and pieces shown on the edge since they
  appeared are never grouped together, so the title's menu stays at its 16:9 place and the quest bar at the edge.
  A menu's icon and its label in one row are never kept apart (the quest screen's "Y Categories" icon sat higher),
  and the row's background, drawn without a size, now moves with them.
- 16:10 (2026-11-29): the arts palette's "!" badges, and the palette's slots right of the centre, no longer jump between
  the bottom edge and their 16:9 place in battle (120 fps, real-time runs of the new `tests/routes/boot_battle_arts.txt`:
  128-185 such switches a fight before, 0 after). Several causes, all in `runtime/ui_scale.h`: the slots right of the
  centre are drawn before any piece they go with, so they were at 16:9 for the palette's first frame each time it was
  shown, and so never "on the edge since they appeared" - an effect drawn as is over the palette then took them into
  its group (fixed by remembering pieces that went away while on an edge, by taking a scaled neighbour's anchor when
  the two together are no window, and by counting a piece on its edge for 400 ms as established there); a badge with
  its glow made the palette's group 363+ px tall, a "window" (a group of stacked pieces on the bottom edge is now a window
  only with a piece as tall as one); a new badge touching an enemy's marker over it went with the marker (a new piece
  above the band and on an established edge piece now goes with that piece first); and damage numbers, which the game
  steps at 30 fps, were never taken for markers at 120 fps (the "3 moves in 6 frames" test now counts frames of 30
  fps). Checked with an offline replay of `XCDE_UI_SCALE_TRACE` traces through the header (identical decisions to the
  game with the old code). Left: an enemy standing still just over the palette can still pull a badge off the edge.
- 16:10 (2026-11-29, later): icons over enemies (and HP bars, damage numbers) no longer jump between an edge and their
  place before they are targeted. An enemy standing still has still icons, taken for HUD and chained into the name bar
  or the arts palette. The game draws the world's markers as one batch before its HUD (the minimap first): a piece out
  of the edge band drawn before the frame's HUD (a piece established on the top edge, or one continuing a HUD piece of
  the last frame) is left as drawn, and a moving marker out of the band is never moved with the bottom HUD. Play runs
  at 120 fps: 31-76 such switches a fight -> 2-8. Then (user log, 1920x1200, Gaur Plain): icons in the edge band - high
  on the screen, at the sides, past them - still jumped; the rule now holds there too, and only a wide top piece (the
  minimap) ends the world layer. Field replay: 50-63 switches -> 0-6.
- 16:10 (2026-11-29, evening): the HUD now moves by the game's own UI objects. Box-guessing kept finding new cases (the
  user still saw art-icon badges and enemy icons jump, and edges were turned off with `XCDE_UI_EDGES=0`). The game draws
  its interface as a tree: a root loop (main+0x764000) calls each top-level object's draw (main+0x75fc90), and every UI
  draw now records that object and whether it is a 2D screen layout ("ABCD" at +0x110) or a world object (enemy icons,
  "!" bubbles, damage numbers, speech bubbles: never moved) - `runtime/nvn/cmdbuf.c` `record_draw`. Each screen object
  takes one edge for all its pieces (`ui_scale.h` `UiScaleObj`, `ui_scale_object_anchor`); objects drawn before the
  HUD's first object (the minimap) are the world's (the target reticle is drawn among them); an object that keeps
  moving (a ring that follows the targeted enemy) or has under 20 % of its box in the edge band never moves; a still
  object keeps its edge. Traced 120 fps fight and field: every object one state for its whole life, 0 switches;
  palette, party list, minimap, name bar, hints, popups on their edges; reticle and markers on their enemies. Menus and
  draws outside the UI tree keep the box rules. `XCDE_UI_OBJECTS=0` turns the object path off.
- 16:10 Area Map / Fast Travel (2026-11-29, late): the map's left panel no longer jumps 40 px as it opens. Its draws go
  through the HUD rules until the map's blurred backdrop turns the menu rules on; an object that draws a piece 60 % of
  the height or taller is a menu panel and is left as drawn (`UiScaleObj.panel`). The panel's frame and header bar are
  also a zero-size draw at its corner, inside the menu's top band: each draw now notes its object's extent
  (`ui_scale_objext_note`), and a menu piece whose object reaches out of the band stays (`ui_scale_menu_object_keeps`).
- 16:10 (2026-11-30): the minimap and the button hints on the right keep the top edge while the Area Map opens and
  closes (also when fast travelling). They fade out while the menu rules are on, and their objects reach out of the
  band, so they dropped to 16:9 for a moment. A menu draw of a HUD object that has been on an edge for 1 s without a
  gap now keeps the HUD's edge (`ui_scale_hud_object_held`; the HUD state is not touched while a menu is open).
- 16:10 (2026-11-30): pieces that span the 16:9 frame's height edge to edge (the main menu's layer with its dark right
  side, the left panel) are stretched to the window's height instead of stopping 40 px short of the top
  (`ui_scale_fills_height`, `draw_` `ui_fill_y`: viewport only, the scissor follows). Under the HUD rules too, so the
  shade is right from the menu's first frame. The Area Map's map image reaches far past the frame and is not stretched.
  User confirmed all three in play (1280x800, 120 fps).
- Verified in hidden scripted runs at 1280x800 (and 1280x720 as control): field, battle (reticle on the enemy), main
  menu (unchanged, in the 16:9 box), an area switch (the load screen is black across the whole window). Unit tests:
  `test_ui_scale`, `test_settings_roundtrip`, `test_output_scale`, `tests/unit/test_patches.py`.

## 2026-11-26 — save writes cannot silently tear (T037)

- `runtime/services/fs.c` now validates `IFile.Write` offset/size for every file and keeps writing through short
  `pwrite()` results (retrying `EINTR`); a zero-length write or any remaining error is reported to the guest. `Flush`
  reports `fsync()` failures, `fsync_tree()` propagates the first stat/open/flush error, and `Commit` keeps the journal
  and stays dirty when the flush fails. A journal that cannot be created also refuses the change instead of writing an
  unprotected save. `copy_tree()` treats read errors and partial writes as failures.
- Added `tests/native/test_fs_commit.c` (short writes, ENOSPC, failed fsync, journal kept on a failed commit), wired into
  `scripts/native_tests_linux.sh`, `scripts/native_tests.sh` and the Windows validation suite.

## 2026-11-29 — collectible orb glow, Effects resolution High, "Exit to Desktop" (T-ORB-EDGE)

- The field collectibles' blue glow looked too opaque at night (a filled egg-shaped haze with a burnt-white core).
  Ruled out first by A/B on the user's install: frame lag (`XCDE_FRAME_LAG`) and our bloom replacements
  (`XCDE_BLOOM_PREFILTER=0`, `XCDE_BLOOM_FILTER=0`) - no change. `XCDE_HUNT` then found two programs: `9dff9c25e62dd6ba`
  is the depth-aware composite of the whole half-resolution effects buffer (shared, left alone) and `f8851c6328f738ac`
  draws the orbs (sprite x vertex colour, alpha = sprite a x vertex a x mask `t1.a` x soft-particle fade).
- `exec.c orb_edge_src` patches that program's translated GLSL (matched by content hash, own SPIR-V cache identity):
  `XCDE_ORB_EDGE` (power on the sprite alpha, default 2), `XCDE_ORB_MASK` (power on the mask alpha - this is what shapes
  the egg, default 1.3), `XCDE_ORB_ALPHA` (final alpha x, default 0.9), `XCDE_ORB_CORE` (soft knee on the HDR colour,
  1 / (1 + max / L), dims the white core much more than the halo, default 0.8). Defaults tuned by eye by the user
  (Gaur Plain, night, 4K). `EDGE=1 MASK=1 ALPHA=1 CORE=0` is the game's look. All four are precompile-signature inputs.
  The program looks like a general particle material: other effects drawn with it change too.
  2026-12-06: the user went back to the game's glow, so the defaults are now the game's values (no patch); the tuned
  look above is still available with `XCDE_ORB_EDGE=2 XCDE_ORB_MASK=1.3 XCDE_ORB_ALPHA=0.9 XCDE_ORB_CORE=0.8`.
- Pitfall: a patch number written with `%g` gave `2f` for whole values, not a GLSL literal - the program failed to
  compile and every draw with it was skipped (the orbs vanished). Patch literals use `%f`; the patched source was
  compile-checked with `glslc` from the `XCDE_DUMP_FS_HASH` dump before each deploy.
- "Effects resolution (restart)" is back in the launcher / F1 Effects group with Original (default, the 1.25x cap on
  <= 640x360 targets) and High (2x, `textures.c subres_scale_cap`): at 4K the effects buffer is 1280x720 instead of
  800x450, so glows and smoke are less blocky. The cap also covers bloom, AO, god rays, SSR and blur (GPU cost; the user
  saw no fps loss on their NVIDIA card). `XCDE_SUBRES_SCALE_CAP` still overrides. Retired `full` still loads as Original.
- The title / System menu row reads "Exit to Desktop" (title case like the other rows).
- Tests: `test_graphics_options` (High round trip, `full` -> Original, no lib_nx writes), `test_precompile_sig`,
  `tests/unit/test_precompile_incremental.py`.

## 2026-11-30 — Streamline console spam: DLSS reactive mask format (Windows)

- With DLSS on, Streamline logged `isFormatSupported: Cannot have undefined format` several times a frame (about 30,000
  lines in 35 s, in the console window and `last_game.log`). The DLSS bias-current-colour hint (`temporal.c` `img[5]`,
  the T260 reactive mask) was `VK_FORMAT_R8_UNORM`, which Streamline cannot map (`getResourceSize ... format 0
  native 9`), so the hint was most likely dropped. Upstream code (unchanged in `custom` until this fix).
- On Windows the mask is now `R8G8B8A8_UNORM` (FSR is told the same, `FFX_MASK`); the prep shader writes all four
  channels (`oHud` is a `vec4`). Linux's NGX path keeps R8 (`dlss_linux.cpp` checks for it). A Streamline message
  repeated every frame is logged three times only (`dlss.cpp` `sl_log`). `XCDE_TMP_NO_REACTIVE=1` still turns the
  mask off. User confirmed in play: console quiet, motion looks fine.

## 2026-11-30 — 16:10: the L3-enlarged minimap keeps its edge (T283 follow-up)

- Bug (user, 1280x800): pressing L3 (keyboard Left Shift) to enlarge the minimap sent the minimap to its 16:9 place
  (40 px lower) for good; after the first fixes, the minimap and the time under it still dropped as the map opened.
- Cause, from the user's `XCDE_UI_EDGE_LOG`: the minimap's game object (frame, icons, compass, the time under it)
  draws the enlarged map itself (290,-211-1255,736 of 1280x720, 684 px tall). A piece that tall made the object a
  menu panel (`UiScaleObj.panel`, left as drawn). The flags never cleared while the object kept drawing, and with the
  minimap off the top edge the party list became the HUD's boundary, so the minimap counted as the world layer.
- Fix (`runtime/ui_scale.h`): an object that has held its edge for 1 s (`UI_SCALE_OBJ_HELD`) and then draws a tall
  piece has grown (`ui_scale_obj_grown_`): no panel, window or mover rules while so, it keeps its edge and anchor. A
  menu's panel (the Area Map's) is a new object and stays one. Safety nets kept: `moved` ends after 1 s still,
  `panel` in the first frame without a tall piece, and an object back in the box it last sat still in on an edge
  (`hbox`) takes its edge at once; last frame's boundary object stays the boundary while it is drawn.
  `XCDE_UI_EDGE_LOG` object lines now print `panel`.
- Unit cases in `test_ui_scale` (a tall piece, the user's logged boxes, a scrolling first piece with the party list
  drawn after it). User confirmed in play. Runtime only: game library id and shader cache unchanged.
- Lesson: the first two attempts guessed from the code; the edge log (object ids and boxes) showed which object drew
  what at once. Get it first for any HUD jump.

## 2026-11-29 — T283 Enhanced bloom

- F1 switches live among Off, Original and Enhanced. Existing `bloom = on` settings load as Enhanced.
- Enhanced starts its own bloom pyramid at half the render width and height and applies normalized 13-tap
  filtering to each reduction. The overlapping filter uses the design described in
  [Jorge Jimenez's SIGGRAPH 2014 presentation](https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare/).
- Ordinary quarter-resolution targets follow the render scale by default. An explicit
  `XCDE_QRES_SCALE_CAP` still overrides the default.
- The Linux CMake release build and local CI passed, along with the focused native graphics-options and
  shader-signature tests. A deterministic `load_walk.txt` replay on a Radeon RX 7900 XTX (RADV, Vulkan 1.4)
  compared frames 2079–2081 against base `4e1a943`, with 3840×2160 internal rendering and a 2560×1440
  capture. The local frame-2080 draw logs showed a first bloom target of 320×180 on the base with its
  default cap and 1920×1080 with Enhanced and the new default. Both reconstructed bloom at 1920×1080.
  Local logs and game-derived captures are excluded. Visual jitter reduction and GPU cost remain unmeasured.

## 2026-11-30 — T284 Enhanced bloom falloff

- Enhanced Bloom uses the Original target extent as a reference for its overlapping reductions.
  Normalized tent sampling at combine and reconstruction retains the guest's level weights and
  colour processing.
- Fixed Enhanced tuning uses 300% blur radius, 50% horizontal spread, 50% vertical spread, and
  200% combine spread. F1 and the launcher expose the existing bloom mode selector.
- Replayed `tests/routes/load_walk.txt` from the same save in the Clang Release PR build and the
  prior adjustable build at the fixed values. At frame 2083 (2560×1440, RX 7900 XTX, Mesa RADV
  26.2.7), mean absolute RGB differences were below 0.005 per channel in 8-bit units. This
  checks the fixed preset at one field frame. Camera-motion stability was not measured.

## 2026-12-02 — release preparation for Monado Reborn 1.0 (build 21.0.0)

- **Change of rules (Article I):** accepted [ADR 0013](../adr/0013-variant-seed-publication.md). `CONTRIBUTING.md`
  Article I.5 now names `data/variants_seed.bin` as the one allowed exception: numeric pipeline-state keys recorded by
  our own runtime, no shader code, assets or text. Reason: the seed has shipped in every release on purpose and makes
  the first-start shader precompile useful; leaving the exception unwritten made the constitution inaccurate.
- **Versions:** from v21.0.0 the project follows semantic versioning and v21 is published as "1.0" (new "Versions"
  section in `CONTRIBUTING.md`; `upd_display` in `tools/launcher/update_check.h`). Tags keep rising, so update checks
  are unaffected.
- **Packages:** both packagers now ship `LICENSE` and `NOTICE.md` (`copy_legal` in `tools/package/make_portable.py`,
  `make_appimage.py`), with tests in `tests/unit/test_make_portable.py`.
- **Task ledger:** reviewed every open item in [`tasks.md`](tasks.md). 28 items done by later work are closed with
  their evidence, and the rest are grouped in the new "Release review" section: what must close before 1.0, what is
  fixed and waiting for confirmation, known bugs, and the backlog after 1.0.
- Draft release notes: [`RELEASE_NOTES_v21.0.0.md`](../../RELEASE_NOTES_v21.0.0.md).

## 2026-12-07 — custom: merge of upstream v21.0.0-pre2

- **Enemy draw distance:** custom's T284 option (`enemy_range`: Original / High / Ultra 255) is retired for upstream's
  Monster draw distance (`actor_distance`: 0.5x-3x), which scales the same enemy-manager radii at their reads; both
  on would have multiplied. The talk-scene cap (`cutscene_enemy_range`) now holds `actor_distance` at 1x in talk
  scenes. Findings stay in [`enemy-draw-distance.md`](enemy-draw-distance.md).
- **Effects resolution:** custom's "High" choice is gone (upstream keeps one choice; its 2x half-res cap default
  already gives what High did).
- **HUD edges:** upstream's ultrawide screen-edge HUD (`hud_screen_edges`, sideways on frames wider than 16:9) and
  custom's 16:10 edges (up / down on taller frames) are combined in `exec.c`; upstream's menu clipping skips the
  draws the 16:10 edges move or stretch.
- **T-STG-RENAME:** its scratch ring now has to end below upstream's world instance banks
  (`XCDE_WORLD_UPLOAD_OFFSET`); with the game's heap there is no room, so it turns itself off (it was opt-in and
  already off while the skin hoist runs).

## 2026-12-07 — Japanese gameplay subtitles

- Added local caption catalog generation and native speaker cards for matched Japanese gameplay dialogue.
- Select one of the nine supported caption locales at startup and wrap CJK text at UTF-8 character boundaries.
- Proposed a narrow Article I exception to ship project-authored subtitle catalogs and their match metadata by default (ADR 0014).

## 2026-12-10 - crash on field entry: guest memcpy must not be the host memcpy

- A new-game session died about 25 s after entering the field (`FATAL: no function at 71`, guest lr
  `f_70004c03bc`): the scene-graph update broadcast a message to SpawnManager, whose slot erase
  (`f_70004c0270`, mm_mtl vector + intrusive list) called vtable slot 1 of an entry whose list node was
  already self-linked — the same entry destroyed twice, the second time on freed memory.
- Cause: `mm_mtl` vector erase shifts elements left through the guest `memcpy` PLT
  (`f_70004c0368: bl 0x70008b6b48`, dest = src − 16). The SDK memcpy copies forward in order, so that
  overlap is safe on Switch; the native-PLT replacement (Dec 7) emitted the host `memcpy`, and MinGW's
  corrupts exactly that shape (32-byte copy shifted by 16 duplicates the last element instead of
  shifting), leaving `[last, last]` in the vector for the erase loop to destroy twice.
- Fix: the guest `memcpy` native PLT stub now emits `memmove` (`tools/lifter/gen.py`,
  `NATIVE_PLT_STUBS`), which has the overlap-safe semantics the guest code was compiled against. Guarded
  by `tests/unit/test_native_plt.py`. Measured with the build's zig/MinGW CRT: host memcpy corrupts
  shift-16 copies of length 32–47 (and most shift-8 copies ≥ 16); memmove is correct for all of them.
- Left: regenerate the game code and rebuild. The published PGO record's lifter digest is refreshed
  for this change (separate commit): the emitted CFG is unchanged — only the callee name at the memcpy
  PLT expansions — so the profile's per-function control-flow hashes still match and its counts still
  apply; a full retrain on Linux remains advisable at the next training round.

## 2026-12-14 — T-VOICE-LOCALES — Battle and overworld subtitles

The launcher game language selects a pair of catalogs. Audio fingerprints select
the performance, so a Japanese line and its English counterpart can have different
wording and timing even when they share a media ID. Each track falls back to
English independently. Local packet checks covered 383 clips per dub in nine
languages. The new captions are machine-assisted drafts pending language review.

## 2026-12-17 — T286, optional Linux and Windows texture generation

Added on-demand Linux and Windows workers, checkbox activation and progress controls. The local HTTPS test resumed a staged pack and installed 7,603 losslessly compressed DDS files for 10,845 entries. The standalone tests rebuilt and verified 299 files. See ADR 0015 for the proposed Article I exception. Publication and full in-game visual verification remain pending.

## 2026-12-20 — custom: merge of upstream v21.0.1

- Built on the 2026-12-07 pre2 merge (`custom-v21p2-merge`), so its decisions above still hold.
- **HUD edges and live subtitles:** upstream's live subtitle plates also run through the HUD path while a menu is
  latched. A menu draw now goes through `ui_scale_element` with the menu's own state; a subtitle plate keeps
  upstream's handling, any other menu piece only gets the 16:10 menu edge (never HUD size, Hide HUD or the
  ultrawide shift).
- **DLSS log:** upstream's #455 filter ("Cannot have undefined format" logged once) runs first, then custom's
  repeat limit (any other Streamline message logged at most 3 times).
- **Precompile revision:** both sides had taken 9 (T-ORB-EDGE, GPU-resolved vertex formats); now 10.
- **Launcher:** upstream's English-msgid catalog replaces the Spanish-keyed table; custom's extra Steam-shortcut
  sentence under Environment variables is dropped (every launcher string has to be in the translated catalog).

## 2026-12-20 — custom: Display / Monitor for a streaming display, exclusive fullscreen, 90 FPS

Streaming to a Steam Deck through Sunshine (a 1920x1200 90 Hz virtual display) showed three problems:
- **Choosing a display did nothing in fullscreen:** the window was moved and put back into fullscreen in the same
  frame, before the move landed, and the exclusive mode was picked for the old display. `xcde_window_to_display`
  (device.c) now leaves fullscreen, moves the window and waits for it (`SDL_SyncWindow`) before fullscreen opens
  again on the chosen display, at start and from the F1 menu.
- **The choice is remembered by name** (`display_name`, with `display_index` as before;
  [`display_pick.h`](../../runtime/display_pick.h)): a virtual display that only exists while streaming changes its
  place in the list. A named display that is not connected means automatic.
- **Exclusive fullscreen shrank the view:** it took the largest mode the display lists (a virtual display lists modes
  far larger than the stream). It now keeps the display's desktop size at its desktop refresh rate; the largest mode
  is only the fallback. Test: `tests/native/test_display_pick.c`.
- **90 FPS** in Frame rate target > Advanced (90 / 120 / 144 / 165), for a 90 Hz screen without an outside limiter.
- **A Steam start writes `build\lasrecomp.log`:** Steam hands the game an output handle nobody reads; with
  `SteamGameId` set the log goes to the file unless the output already is a file (`Steam Monado.bat`) or a console.
- `[window]` log lines: the chosen display, the move, the exclusive mode, where fullscreen opened.

## 2026-12-20 — custom: 16:10 quest screen and Area Map after the v21.0.1 merge

Reported at 1920x1200 (Steam Deck stream): the quest accept bar under its text, the requester name over the
description, Area Map icons and labels jumping between their 16:9 and 16:10 places while panning (right third,
near the top), the map cut at the 16:9 box's top, and later its icons cut there.
- **Quest screen** (`3016504`): upstream `10daee0` made the UI child render loop (main+0x75fc90) native C; it pushes
  no guest frame, so `record_draw`'s frame walk found no UI object and every object rule was off. The native loop now
  publishes the top-level object (`g_ui_top_object`, `collision_bvh.c` / `cmdbuf.c`).
- **Map cut at the 16:9 top** (`a1c0c7e`): upstream `9a70857`'s menu clip (the ultrawide selection glow) is sideways only.
- **Menus decide per game object** (`990f264`, `a1c0c7e`): one edge for all of an object's pieces, and only objects the
  game marks as screen layouts (`ABCD`, title and button bars) move; the map and its panels never do.
- **The jumps themselves** (`00522ea`, `4aedc2d`): two field-HUD shape rules ran for menu draws too, before any object
  rule and without a log line: the minimap's corner (x > 0.8 w, above the minimap's bottom: the minimap is still drawn
  behind the Area Map) and the command legend's box (text, x > 0.8 w, y 0.30..0.48 h). Map pieces panned through them
  went to the top-right edge. Both are HUD-only now; `XCDE_UI_EDGE_LOG` reports menu draws they leave out.
- **Icons cut at the 16:9 top** (`8953b97`): menus keep the 16:9 viewport (#97 widening is off while a menu is open);
  a menu draw whose object's extent reaches past the frame's top or bottom gets the widened viewport along y.
- **Steam log** (`81de0f1`): a Steam shortcut that starts `xcde.exe` directly gives it a console of its own; that no
  longer counts as a terminal, so the run logs to `build\lasrecomp.log`.
- A 500 ms extent hysteresis (`5af35d5`) did not help and was reverted (`b16164a`).

Lessons (also in `handoff-hud-menu-edges` notes and recomp-knowledge §11.2):
- Three fixes went to the object rules while the moves came from older shape rules that run first and log nothing.
  When the edge log shows no switch for a piece that visibly jumps, look for the unlogged paths. Every rule that moves
  a draw needs a log line.
- The scripted runs (save 2, `tests/routes/boot_area_map_scroll.txt`) never showed the jump: in that save's map area
  no visible piece crossed the corner while the minimap was drawn. Two screenshots from the user (before / after)
  solved it: the pieces off by exactly the 60 px band, and where they stopped being off, named the rule's thresholds.
  Ask for them first.

## 2026-12-20 — custom: T-FV96, full 96-entry lists no longer crash (actor_distance 3x)

- **Crash** (user, boss fight streamed to a Steam Deck, `actor_distance = 3x`): write to `0x1f60de7b7f8` in
  `f_70003eb990`. That function is a filter (lambda) that `f_70003e8800` runs over a container of 0x110-byte objects;
  it pushes each match's index into a `fixed_vector<u32, 96>` on the caller's stack (`f_70004a1f40`, one of the 180
  commands of a candidate-narrowing handler: build the list, find the first entry of a given kind, keep that group).
  The game's `size() < capacity()` assert (`fixed_vector.h:227`, `f_70005ab020`) is compiled out, so the 97th push
  wrote over the list's own size (`0x6100000062` afterwards) and the next one went to `list + size * 4`. The original
  radius never filled these lists; 3x keeps about 9x the area's enemies alive (risk noted in `enemy-draw-distance.md`).
- **Fix:** every inlined push into a 96-entry `fixed_vector` the finder can prove (`games/xcde/fixed_vector_sites.py`,
  19 of 20) gets a `SyncedOpPatch` on its overflow-only `mov w2, #0xe3`: `runtime/hle/fixed_vector.c` logs the site
  (`[fixed-vector] 96-entry list full at ...`, at the 1st, 2nd, 4th... skip per site) and the lifted code jumps past
  the size store. The push is skipped; the list keeps 96 entries and its size. Below 96 nothing changes.
  `XCDE_FIXED_VECTOR_SKIP=0` keeps the original overflow for A/B.
- The finder accepts a site only when the 96-entry check, the assert's args, the `size + 1` store and the jump target
  are proven, and every register or flag the skipped instructions write is dead where the jump lands (walked over the
  function's control flow; calls per AAPCS64). Rejected: `f_70001023c0` (8-byte entries), which reads the new size
  right after storing it and masks `w27` inside the push; it keeps the original behaviour.
- The table lives in `patches.py` (the player's build stages only that file); `tests/unit/test_fixed_vector_sites.py`
  checks it against the finder when the dump is present.
- Not proven yet: what a skipped entry means for the fight. The log names the site; a skip close to a fight followed by
  odd behaviour (an add never targeted, a stuck event) is the thing to report. 1x keeps every list where the game
  was tested. Other capacities (about 1,060 push sites) are not patched.
- **User test** (same boss and more play at 3x): no crashes, nothing odd seen. The log showed the crash site
  (`0x70003eba6c`) full again (128+ skips) and a busier one, `0x70003eb880` (`f_70003eb810`, called from
  `f_70003e7930`'s loop): a sorted range sweep over the same 0x110-byte objects (stops past `+0x70`, skips past
  `+0x78`, pushes overlaps), full thousands of times per second in places. Before the fix that list overflowed
  silently (its size became an index, no crash), so 3x had been corrupting it without anyone seeing it.

## 2026-12-20 — custom: 16:10 Area Map with the ZL quest panel; HUD shape rules never take menu draws

- **Bug** (the user, 16:10): with the ZL quest panel open behind the Area Map, map icons and labels flipped 60 px as the
  map was panned - the same kind of bug as the minimap corner and command legend (`00522ea`, `4aedc2d`).
- **Cause:** `ui_scale_element` (exec.c) runs the HUD's shape rules before the per-object code, and in a menu a rule
  that returns a top or bottom anchor moves the piece to that edge. Twelve such rules still ran for menu draws:
  route dots, Warning, affinity, Arts strip, enemy plate and effects, auto-save, party gauge, Chance, Vision cards and
  the story memo / Area bubble (the quest panel at the bottom right: "any piece in the memo's box").
- **Fix** (`007d720`): all of them are HUD-only (`hud_rules`), so every menu draw goes to the per-object menu code. The
  HUD's own pieces under a menu keep their edge through `ui_scale_hud_object_held`. The subtitle rows still run in
  menus (upstream's live subtitles). User confirmed the map fixed.
- Also in it: world-anchored groups (markers, names, interaction, combat text, `hud_scale_group_world`) never get the
  edge shift: their anchor is their own centre, and above the frame's top `ui_scale_edge_shift` took it for the top
  edge. That was a guess for the "!" bubbles over NPCs jumping 60 px; it did not fix them. The user then saw the
  flips at 3840x2160 16:9, where the edge code does not run, only while the NPC or enemy was behind a tree: not a
  16:10 bug. Lead: the T139 occlusion counters (reported "visible" until resolved), under test.
- Edge log (`0aaaf0a`): the "menu draw of HUD object held" line once per object a second (it filled the 20000 lines
  in 10 s of Area Map), and a line for each HUD object draw that changes edge, with its texture, shaders and counts.
- Lesson: before a fix for a "jump", check the resolution of the user's run - the same symptom at 16:9 rules the
  16:10 code out at once.

## 2026-12-21 — T-QUEST-MARKER — steady quest bubbles over occluded enemies

- The projected position in `f_7000336ae0` stayed smooth. The enemy badge disappearing changed the
  marker flags at `+0x2c` from `0x433` to `0x430`. The test at `0x7000336a0c` then sent 0 instead of
  0.28 to the `h_ctrl` track through `f_7000267e40`. When the badge returned, the bubble snapped up.
- For kind 4 only, `games/xcde/patches.py` tests the badge setting (0x400) independently of active
  badge state (0x2). The marker keeps the same clearance even when the badge is out of view.
- Repro with a copy of slot 4 near the flying quest targets, `XCDE_BOOT_SAVE=4`, 120 fps,
  `XCDE_INPUT_REPLAY=tests/routes/boot_quest_marker.txt`, `occlusion = auto`, `XCDE_OCCLUSION=1`.
  Deterministic mode disables automatic occlusion unless explicitly overridden.
- At 1280×800, compare projected Y at `0x7000336b3c` with the centre of the matching 672×384
  field atlas draw. The largest one-frame offset change went from 28.26 to 0.02 UI pixels across
  two enemies. The unpatched control with occlusion off also measured 0.02.
- Not checked: "!" markers over ordinary NPCs (other marker kinds keep the original test), and whether the
  marker sits higher than before over an enemy whose badge is not showing.
- `tools/diag/guest_probe.py`: the method used here as a tool. It puts log lines or test changes into the
  generated C of single game functions and relinks the game library in seconds.

## 2026-12-22 — custom: merge of upstream 195f29f (64 commits after v21.0.1, unreleased)

- Two merge commits: up to PR #506, then Vulkan ray tracing (#508, #510), so ray tracing can be left out alone.
- **HUD on frames taller than 16:9:** upstream's #486 moves HUD groups vertically when `hud_screen_edges` is on. The
  16:10 edges here (T283) stay in charge on those frames, because they also cover menus and follow each game object.
  Upstream's shift runs there only with `XCDE_UI_EDGES=0`; ultrawide placement is upstream's.
- **Damage number size (#496)** works together with the 16:10 edges and the HUD size.
- **`XCDE_BOOT_SAVE`:** upstream's Load list has the Monado autosave as its second row. The numbers keep their meaning
  (0 = the game's autosave, 1 = file 00), and the run ends if the row holds another file.
- **"Exit to Desktop"** title case now sits in upstream's shared strings (`desktop_exit_caption.c`).
- `test_prop_lod` got the stubs it needs to link with custom's `graphics.c` and `foliage_distance.c`.
- Tested on Windows, RTX 4090, 1920x1200, on copies of the saves: field HUD, Area Map scroll, battle HUD and quest
  bubbles look the same as the build before (id `fa36f76cc07b8a65`). Boot slots 0, 1, 2, 3 and 4 load the right files.
- Speed, slot 3 (Viliera Hill, standing still), fullscreen, DLSS, uncapped, HDR on, ray tracing off, 600 frames, three
  interleaved runs each: before 120.6 / 110.8 / 111.5 fps, merge 117.6 / 111.1 / 121.5 fps. No measurable difference;
  the two levels follow how long the load took, in both builds. Only this one place was measured.
- Timed autosave (off by default): one written at 1 minute left the other save files byte-identical, and the build
  before the merge still loads that folder. A "rename to ... save_0.journal failed" line in the log is the first try
  of upstream's retry (#477); only "journal ... could not be written" means the save was refused.
- Not checked: ray tracing switched on, HDR picture with upstream's new grading defaults, ultrawide, quick save,
  deleting saves, Linux.
- Open: the build before this merge crashed once in `nvnCommandBufferBindVertexBuffer` (bad command buffer pointer read
  from the game's object) in 10 runs; not seen in 17 runs of the merge. That code is the same in both, so it can still
  happen. Cause not found.

## 2026-12-24 — custom: merge of upstream v21.1.0-pre1 (ee4e4cd, PRs #512, #513, #514)

- `main` is at the tag, not at upstream's tip (b217d56): the tip only deletes `RELEASE_NOTES_v21.0.0.md`, which this file
  links to, so upstream's own docs check fails there.
- One conflict, in `exec.c` `draw()`: `rn_draw_end` (T-STG-RENAME) and upstream's `finish_vrs_draw` are both kept,
  `rn_draw_end` first, because it goes back to the main command buffer. Upstream's source test expects that order now.
- New game id `bfda470a36d72193` (upstream's retrained PGO profile): needs a new `lasgame.dll` and a new precompile.
- Tested on Windows, RTX 4090, 1920x1200, on copies of the saves, against the build before (id `807a501409b29d8c`): field
  HUD, Area Map scroll, battle start and HUD, quest route look the same; slots 0, 2, 3 and 4 load.
- Speed, slot 3 (Viliera Hill), fullscreen, DLSS, uncapped, HDR on, ray tracing off, three interleaved runs each:
  - Camera spin, 1200 frames: before 124.6 / 126.1 / 123.1 fps, merge 127.4 / 127.6 / 126.6 fps (+2%).
  - Standing, first 600 frames: before 116.0 / 115.0 / 115.9 fps, merge 116.4 fps, and 112.4 / 113.3 fps in two runs
    whose load screen ran about 1,090 frames instead of about 410. Such runs were as low on 2026-12-22 in the older
    builds (110.8 / 111.5 / 111.1 fps), so this is not counted as a slowdown.
- Not checked: ray tracing on, variable rate shading on, ultrawide, cutscenes, running through Gaur Plain, Linux.
- Open: with ray tracing on, a build of 2026-12-22 lost the GPU device after the main menu opened. The suspected cause (the
  known-light path does not check that the depth image has the lighting target's size) is still in this version. It was
  read from the code, not reproduced.
