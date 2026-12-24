# FX review site

Visual review of the special effects of stacked levels, menus, multiplayer, and the
War of the Westlands and Long Season campaign levels: every animation is
captured from the real engine (real renderer, live `game_frame` simulation,
live palette cycling) and encoded as looping APNGs any browser plays natively.

```bash
scripts/fx_review/generate.sh            # build + capture + encode
python3 -m http.server -d build/fx-review/site 8790
```

Frames and the site are build artifacts — regenerate them; don't commit them.

## How it works

1. **Capture tests** render P6 PPM frame sequences into
   `$OG_FX_CAPTURE_DIR/<scene>/NNN.ppm`. The rendering and gameplay scenes
   are env-gated; the three MENU scenes are not — they run their oracles on
   every ctest lane and only the camera holds, the settings laps and the
   frame dump are behind `OG_FX_CAPTURE_DIR`, which is why a wedged menu
   flow is now a red test rather than a disk filling up in the dark.
   - `RenderEffects.zz_capture_effect_scenes` (`tests/integration/test_render_effects.cpp`)
     — scripted close-ups: one per effect, plus the floor-glide legs and the
     depth-mode comparison set.
   - `GameLoop.zz_capture_real_gameplay` / `zz_capture_splitscreen_gameplay` /
     `zz_capture_epic_battles` / `zz_capture_westlands` /
     `zz_capture_westlands_decor` / `zz_capture_longseason`
     (`tests/integration/test_game_loop.cpp`) — live sim on campaign levels, a real
     2-player split-screen session, and the War of the Westlands story
     levels: the six war epics plus the new showpieces (16 The White City,
     24 The Mountain of Fire) and the High Pass blizzard (5) in spectator
     mode with a mode-seeking cinematic camera, plus the Forest Road flight
     (2) and the Dead Marshes (19) as real gameplay; then the Long Season
     scenes (2 The Ferry Right, 14 The Long Toll, 17 Ashfall Gate, 18 The
     Warm Mint). `OG_FX_CAPTURE_ONLY=<level id>` records a single scene.
   - `NewSpecials.*` and `GameplayFixes.*` (`tests/integration/test_special_scenes.cpp`,
     binary `og_test_special_scenes`) — one scene per New Specials move (the
     thief's mine; the ghost's wail, siphon, possess and phase; the faerie's
     blink and swap, glimmer, hasten and wish; the orc captain's howl, eat
     corpse, hook blade and knife fan, war banner and warband; the
     skeleton's dig in, bone wall and bone storm, reassemble and legion; the
     fire elemental's immolate, meteor rain, rekindle and supernova) plus
     three of a bot using one, each cast by the seat's own keys and asserted
     on every lane; and the 21 Gameplay Fixes scenes, each played with the
     setting off and on (`<scene>-off`, `<scene>-on`).
     `--gtest_filter='NewSpecials.<test>'` plays one scene;
     `scripts/media/capture_new_specials.sh` and
     `scripts/media/capture_gameplay_fixes.sh` record and encode them.
   - `MenuCapture.zz_capture_menu_tour` / `zz_capture_menu_effects` /
     `zz_capture_menu_difficulty`
     (`tests/integration/test_menu_capture.cpp`) — injector-driven menu
     walkthroughs. The difficulty walkthrough enters through Base Camp: the
     DIFFICULTY door is on the command strip, not the main menu
     (docs/camp-controls-design.md). The menu tour goes main menu → GAME
     SETTINGS → DISPLAY, where it steps BRIGHTNESS up and back.
2. **TESTING hooks** make the blocking menu flows filmable:
   - `screen::buffer_to_screen` dumps every 3rd presented frame when
     `OG_DUMP_DIR` is set (`src/interface/screen.cpp`).
   - `g_test_menu_nav_key` drives one keyboard-nav step per pulse
     (`src/interface/ui/picker_input.cpp`) so captures show the highlight
     box moving; real key events get eaten by the hold-and-release loops.
   - `og::ui::menu_screen_testing_highlighted_button()` mirrors the menu
     loop's own highlight index (`src/interface/ui/menu_screen_runner.cpp`;
     -1 whenever no engine screen is running). It is the nav oracle the
     menu scenes assert after every step: the self-clearing nav key proves
     only that the pulse was eaten, never which button the walk landed on.
   All three hooks are pinned by always-run tests
   (`RenderEffects.capture_dump_hook_writes_ppm_frames`,
   `PickerMenuNav.capture_nav_hook_drives_one_step_and_self_clears`,
   `MenuScreenHighlightMirror.publishes_the_live_highlight_and_clears_on_exit`).
3. **`make_site.py`** encodes each scene directory into a 2x-upscaled APNG
   (pure Python, zlib only) and writes the card page. Missing scenes are
   skipped, so partial captures still produce a reviewable site.
