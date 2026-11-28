# Plan: menus at the screen edges on 16:10 (follow-up to T283)

Status: **done for the main menu, its screens, the System menu and the Load list** (2026-11-27, branch
`feat/hud-edges-16-10`; see T283 in tasks.md for the rules that came out of the captures). The title screen keeps
the HUD rules, with its logo as a backdrop and its menu kept as drawn (2026-11-28): no jumps. Not checked: the map.
No setting: like the HUD, menus at the edges are automatic on windows taller than 16:9 (user decision, 2026-11-27).

## Where T283 left things

At 16:10 (e.g. 1280x800, 1920x1200), these work and are checked in scripted runs and in play:

- **HUD at the edges.** HUD groups on the top or bottom edge move out to the window's edge
  (`ui_scale_edge_shift` in `runtime/ui_scale.h`, applied in `runtime/nvn/vulkan/exec.c`). Automatic, no setting; `XCDE_UI_EDGES=0` turns it off for A/B.
- **Area-switch load screen.** It fills the window (`XCDE_LOAD_HOLD`, `device.c`).
- **Tall view.** The camera keeps the 16:9 horizontal view, so the target reticle and the bars over heads sit on what
  they mark. This is the game-code patch at `0x70006f822c` → `xcde_scene_fov`; `XCDE_TALL_VIEW=0` gives the old view.
  GAMELIB_ID is `e32f0707aebab9b5`.

Still in the centred 16:9 box: **menus**. Examples: the Load list, the main menu, the equipment and skill screens, the
system menu and the map. At 1680x1050 that leaves about 52 px of blurred background above and below, so the menus'
top and bottom bars stop short of the window edges.

## How menus are handled today (exec.c, around lines 7615-7720)

- **Menu detection.** "A menu is open" while, in the last 4 frames, the game drew either of these:
  - the blurred-scene backdrop (fs `b46dac89bce794ea`, as a composite);
  - the menu frame shader (fs `ccc3653e158b51c9`).

  Two flags come out of this:
  - `ui_menu` keys on the backdrop only. The frame shader is also drawn by the battle HUD, see #121.
  - `menu_open` uses both. It turns off `wide_ui` (#97), so menus stay clipped to the 16:9 box. Menu decorations are
    drawn slightly past the Switch screen and would hang into the sides on wide windows.
- **Menus skip the HUD grouping.** The grouping call `ui_scale_element` is skipped when `ui_menu` is set (#121: "the
  HUD only - menus are whole-screen layouts"). So menu draws never get the edge shift, the HUD size or Hide HUD.
- **The title screen is not a menu.** It draws no backdrop, so it is already treated as HUD. The Load list reached from
  the title does draw the backdrop, so it counts as a menu.
- **A shifted draw moves its own viewport and scissor** (`vp_oy += ui_e_dy`). Pieces moved to the edge are therefore
  not clipped by the box, and `wide_ui` can stay off for menus.
- **The change is runtime only.** There is no game-code change, so GAMELIB_ID and `lasgame.dll` stay the same.
  Deploying means copying `build\xcde.exe` only.

## Plan

1. **Baseline captures at 1280x800**, with the current build, before any change:
   - `tests/routes/menu_all.txt`: every main-menu entry, every system-menu entry, and the map;
   - the Load list from the title: `load_a.txt` around frames 1000-1400;
   - the equipment screen with the 3D character preview.

   Look at each menu's layout. Note which pieces sit in the top or bottom band, and which panels span the whole
   height.
2. **Code (exec.c).** When `edge_pad > 0` (the window is taller than 16:9), run `ui_scale_element` for menu draws too. For
   menu draws, keep these off:
   - the HUD size: use an effective scale of 1 for the fold and the backdrop;
   - Hide HUD: menus must never be hidden;
   - `wide_ui`.

   Pieces away from the edges stay put: list, cards, load slots.
3. **No setting.** Nothing is added to the F1 menu or `xcde.ini`. The hidden `XCDE_UI_EDGES=0` switch (exec.c
   `ui_edges_on`) turns off both the HUD and the menu shift, for baseline captures.
4. **Fix menu-specific problems the captures show.** Expected:
   - **Pieces pulled apart.** The transitive grouping can join a header to the list under it, so the list moves up
     with it. Or a panel can span top to bottom, take a centre anchor and stay, while its own header moves. Possible
     menu-only rule: only pieces lying within the top or bottom band move. Don't chain groups across the band edge.
   - **The cursor left behind.** An animated cursor or highlight can be mistaken for an in-world marker ("moved, same
     size") and not move with its list item. A marker inside a larger element already takes that element's anchor;
     check this holds in menus.
   - **Menu open and close.** `ui_menu` turns on within 4 frames of the backdrop, so pieces may jump during the
     opening animation. Check the first frames after X and after B.

   Each new rule gets a case in `tests/native/test_ui_scale.c`.
5. **Test.**
   - Re-run step 1 at 1280x800 and compare with the baseline.
   - Run at 1280x720: 16:9 must be pixel-identical (`box_oy` is 0, so nothing moves).
   - Re-run `load_a` and `battle_a` at 1280x800 for HUD regressions.
   - Unit tests: `test_ui_scale`, `test_output_scale`, and
     `python -m unittest tests.unit.test_patches`.
6. **Docs and deploy.**
   - Update the T283 entry in `docs/dev/tasks.md`, `docs/dev/CHANGELOG.md`, and `docs/reference/RECOMP_KNOWLEDGE.md`
     §17.
   - In `recomp-knowledge/TECHNIQUES.md` §11.2, add that menus are moved too, still grouped by draw boxes. xcx-recomp
     `8b528f4` groups by UI node and moves menus as well.
   - Rebuild the exe and copy `build\xcde.exe` to `D:\Recomps\monado-fix-portable\build\`. The user said no backup is
     needed.

## How to run the scripted checks

The release runtime must run under its own name, `xcde.exe`, because `lasgame.dll` imports from it by name. Point it
at the D: game code, or at a local build in `build/gb_test/`.

```bash
export DRIVE_EXE=build/xcde.exe DRIVE_SAVE=save \
       LARECOMP_GAME_LIB=D:/Recomps/monado-fix-portable/gamebuild/lasgame.dll
LARECOMP_WINDOW=1280x800 bash scripts/drive_env.sh tests/routes/menu_all.txt <frames,...> 900 menus1610
LARECOMP_WINDOW=1280x720 bash scripts/drive_env.sh tests/routes/menu_all.txt <frames,...> 900 menus169
```

- Captures land in `build/<name>_<frame>.png`.
- Pick the frames from the comments in `menu_all.txt`.
- Several runs with different names can run in parallel.
- `XCDE_UI_SCALE_LOG=1` logs the grouping decisions.

## Build notes

- **Configure the release runtime:** `cmake --preset windows -B build/cmake/release -DMONADO_RELEASE=ON`. It needs
  `.venv` and MSYS2 clang on PATH.
- **Build:** `cmake --build build/cmake/release`. Executables land in `build/`.
- **GAMELIB_ID** is computed at configure time. Reconfigure after editing `games/xcde/patches.py`; this plan doesn't
  need that.
- **Native tests:** build them with `/c/msys64/ucrt64/bin/clang`. Tests that include `windows.h` fail under zig `-Werror`
  on the current MSYS2 headers.
