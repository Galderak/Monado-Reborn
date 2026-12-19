# RecompLauncher integration

Monado follows RecompLauncher's developer guide
([DEVELOPERS.md](https://github.com/elripalda/RecompLauncher/blob/main/docs/DEVELOPERS.md)). Everything the launcher
reads is in `recomplauncher.json`. The game, the setup step and the packages also handle a few launcher environment
variables and output formats. This page lists them so a change to one of those places doesn't break the others.

## What the launcher does with Monado

| Part | Where | Notes |
|---|---|---|
| Easy Setup: the player's copy (folder or unencrypted `.nup`, build id checked) | `recomplauncher.json` `inputs` | No XCI/NSP: Monado never reads keys (Constitution art. II). |
| Play: `--game <copy>` with `MONADO_DATA_ROOT={install}` | `start` | Windows `build/xcde_launcher.exe` starts and waits for `build/xcde.exe`; Linux the unpacked AppImage's `AppRun`, or `AppRun` from the tarball. |
| Setup step: builds the game code, optionally precompiles the shaders | `prepare`, `tools/gamebuild/gamebuild.py` | Prints `progress <0..1> <text>` and `progress 1 Already built`, and `wrong-input game <reason>` for a copy it can't use (exit 2). |
| Settings on the game's page | `config`, `settings`, `groups` | Edits `xcde.ini`. Grouped like Monado's own launcher; the Cheats and Troubleshooting groups and the finer graphics and HDR options sit behind Show Advanced Options. |
| Quality preset | `settings` `gpu_preset` | Each preset choice writes every key that preset sets (`xcde_quality_apply`), so the row shows a preset only while all of them still match, else Custom (its first choice: the launcher falls back to the first). The unit test regenerates them from `quality_policy.h` and fails on drift. |
| Keyboard and mouse bindings | `settings` `keys`, `runtime/hle/bindings.c`, `runtime/key_names.h` | One line per input, `bind_keys_<input> = F\|Return`, written next to the older two-line form (`bind_key_` / `bind_key2_`), which older builds still read. `bind_keys_` wins wherever it sits; a line with a name it can't read is skipped. The launcher's key names (`Shift`, `Numpad 4`, `Semicolon`...) are read as aliases, and names with `;` `#` `\|` or a quote are written by alias, because the launcher's INI reader would cut them. Monado's own launcher reads and writes the same lines. |
| Controller buttons (GitHub #387) | `settings` `face_buttons` and `pad`, `runtime/hle/bindings.c`, `runtime/key_names.h` | One line per Switch button, `bind_pads_<input> = LB`, written after the older `bind_pad_` line (which older builds still read) and winning over it wherever it sits; an empty line or a name it can't read (a keyboard key) is skipped. The launcher names a face button by the letter printed on it (`A` or `Cross`...: `pads.rs` `button_name`), so those are the `label_a`..`label_y` hosts, which the game resolves against the open pad's SDL labels (`input.c`); the face buttons by position are written `east` / `south` / `north` / `west` (the defaults). The `face_buttons` row switches all four between the two. The F1 Controls tab and Monado's own launcher edit the same lines. |
| Saves, logs, crash reports | `folders`, `saves`, `actions` | `save/`, `xcde.ini`, `xcde_env.ini` are backed up. |
| Big Picture mode | `runtime/nvn/vulkan/device.c` | `RECOMPLAUNCHER_MODE=bigpicture` opens full screen without changing the saved setting. |
| Controller prompts | `runtime/host/settings_ini.c` | With `button_icons = auto`, `RECOMPLAUNCHER_PAD` (`xbox` / `playstation`) picks the prompt pack. Nothing is saved. The packs are user-installed mods (`mods/icons_xbox`, `mods/icons_playstation`). |
| No self-update | `tools/launcher/launcher.cpp` | Monado's update check is off when `RECOMPLAUNCHER=1`. |
| Achievements | `runtime/hle/achievements.c` | See below. |

The manifest ships at the AppDir root of the AppImage (`tools/package/make_appimage.py`) and at the top of the Windows
ZIP (`tools/package/make_portable.py`). Linux releases also carry the same AppDir as
`Monado-<version>-Linux-x86_64.tar.zst` (`make_appimage.py --tarball`). The launcher installs the tarball only when it
can't unpack the AppImage, and starts it from `AppRun`.

Check the manifest against the launcher's schema before a release:

```sh
curl -sSL -o /tmp/rl-schema.json https://recomplauncher.com/schema/recomplauncher.json
python3 -c "import json, jsonschema; jsonschema.Draft7Validator(json.load(open('/tmp/rl-schema.json'))).validate(json.load(open('recomplauncher.json')))"
```

## Ultra Textures

On the game's settings page, **Ultra Textures** defaults to **Off**. **Essential**
includes main characters, character materials, interface and fonts. **Complete**
adds world, NPCs, enemies, props and weapons. Choose **Custom** and **Show
Advanced Options** to select any combination. Interface language follows the
game by default. Choose a specific language or all languages to override it.
Shared textures are included with every interface language.

Play checks the selected components against the worker version, game path
and interface language. With everything ready or enhancement off, Play goes
straight to the game. Otherwise, choose Generate to approve the worker download
and generation, or skip for this session. The unified worker reads extracted
copies and uncompressed `.nup` files directly. Keep the window open until the
job finishes or pause to save progress.

Enable **Manage on next Play** to open the same window once for repairs,
retries or removal. Off leaves generated files in `mods/` for reuse.
The settings live in `xcde.ini`. Generation runs on Play because the launcher
applies settings after the preparation step. Builds pinned to the older worker
require an update before generation is available through RecompLauncher.

## Achievements (Recomp Achievements)

The game already has its own list of 200 achievements: `MNU_playaward` in `romfs/bdat/bdat_menu_award.bdat`. Monado
reports each one to RecompLauncher when the player earns it. Unlock toasts, Beaten / Mastered and the leaderboards are
all handled by the launcher.

How it works:

- The vendored SDK (`third_party/rl_achievements`, Recomp Achievements License 1.0: free for games) connects to the
  launcher through `RL_SESSION`. Started any other way, every call returns at once.
- The game completes every achievement in one native function, `f_70000b5c50` (id, set, notify). Its only caller,
  the award checker `f_700007af60`, returns early when the award is already done. `games/xcde/patches.py` (`RL-ACH`)
  hooks the "set" path, so each completion is sent once, as the code event `award_<row id>` (1..200).
- Achievement 201, **A World Without Gods** (50 points, `win`), uses the separate event `main_story_clear`.
  The main game's `gameClear` script binding requests a clear save through `f_70005204f0`. The hook at
  `0x700052052c` checks bit 0 of w19 before the save prompt. Ordinary saves have that bit clear.
  Future Connected takes its own branch before the hook. Loading a cleared save does not earn this achievement.
  Monado v21.0.0 and earlier lack this event. Rebuild the runtime and game code together for testing.
- The bridge sends `save_loaded` when the game decodes a loaded save (`quickstep_save_adopt`), so unlocks right after
  a load are not Ranked. Turning on any cheat (`xcde_cheats_any_active`) sends `casual` once, and so does an input
  replay (`XCDE_INPUT_REPLAY`). From then on, that session's unlocks count as Casual. Run speed is not a cheat here: if
  the list makers want it to void Ranked, they can list the `run_speed` key in the list's `voids`.
- `rl_ach_frame()` runs once per game frame, at the native frame limiter's exit (`runtime/hle/framepace.c`).
- Achievements earned before the player started using RecompLauncher are not sent. Only live completions count.

The list itself is hosted by RecompLauncher. It is an `events` list that maps `award_<id>` to an achievement.
`tools/achievements/make_list.py <dump>` drafts it from your own copy: the game's text, points from the award's
difficulty (5 / 10 / 25). Paste that draft into RecompLauncher's
[List Builder](https://recomplauncher.com/achievements/make) or send it to the RecompLauncher team. It contains game
text, so never commit it.

Check a session in the log: `[achievements] connected to RecompLauncher (monado-fix-portable <version>)` at start, and
`[achievements] award <id> completed: event award_<id>` for each one. Without the launcher, no `[achievements]`
lines appear. `tests/native/test_achievements.c` runs the bridge against a stand-in channel
(`scripts/native_tests_linux.sh`).

Monado's own launcher must not read the channel or show the lists: the licence requires written permission for
launchers (section 3).

## Not done on purpose

- **Settings the launcher's page can't hold.** Per-PC lists (graphics adapter, monitor, audio device), the RCAS
  sharpness (its default is the word `default`, not a number), the hotkeys, and Monado's own launcher options
  (`launcher_lang`, `skip_launcher`). They stay in Monado's launcher and the F1 menu.
  `tests/unit/test_recomplauncher_achievements.py` loads and saves every value the manifest writes through
  `settings_ini.c`, so a key or format change on either side fails there.

- **Data in `{data}` instead of `{install}`.** The guide prefers `{data}` (`RECOMPLAUNCHER_DATA`). Monado writes to
  `{install}`, which the guide also allows. Moving existing players means moving their saves too (the `saves` entries
  change in place), and that risk needs its own release note. Until then, `MONADO_DATA_ROOT={install}` stays.
- **`keeps_copy`.** The game reads the romfs from the player's copy at every start, so a build without the copy has
  no use.
