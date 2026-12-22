#include <openglad/resources/gloader.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/io.h>
#include <openglad/legacy/pixdefs.h>
#include <openglad/core/test_trace.h>
#include <openglad/interface/input.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/render/radar.h>
#include <openglad/interface/ui/level_editor_state.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/generator_family_descriptor.h>
#include <openglad/legacy/base.h>
#include <gtest/gtest.h>
#include <SDL3/SDL.h>

#include <string>
#include <set>
#include <array>
#include <span>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>

// myscreen is now a macro defined in base.h (via game_session.h)

// From level_editor.cpp
void set_screen_pos(screen* scr, Sint32 x, Sint32 y);
Sint32 get_random_matching_tile(Sint32 whatback);
Sint32 check_collide(Sint32 x, Sint32 y, Sint32 xsize, Sint32 ysize,
                     Sint32 x2, Sint32 y2, Sint32 xsize2, Sint32 ysize2);
walker* some_hit(Sint32 x, Sint32 y, walker* ob, GameWorld& level);
bool create_new_campaign(const std::string& campaign_id);
bool does_campaign_exist(const std::string& campaign_id);
bool are_objects_outside_area(const GameWorld& level, int x, int y, int w, int h);
void get_connected_level_exits(int current_level, const std::list<int>& levels, std::set<int>& connected, std::list<std::string>& problems);
std::string get_editor_family_label(Order order, Sint32 family, std::span<const std::string> livings, const char* treasures[], const char* weapons[]);
std::string get_editor_level_label(Order order, Sint32 family, Sint32 level);
bool editor_order_supports_spawn_delay(Order order);
std::string format_editor_spawn_delay_label(int ticks);
bool prompt_for_string(const std::string& message, std::string& result);
int level_editor_test_exercise_internal_helpers();
int level_editor_test_decor_migrated_roundtrip();
int level_editor_test_mouse_release_workflows();
int level_editor_test_save_failure_reporting();
int level_editor_test_mission_save_flows();
int level_editor_test_an_old_file_of_several_floors_does_not_load();
int level_editor_test_save_with_an_unreadable_campaign_writes_nothing();
int level_editor_test_campaign_menu_flows();
int level_editor_test_nameless_selection_panel_rows();
enum class EventType;
EventType handle_basic_editor_event(const void* native_event);

static bool in_set(unsigned char v, unsigned char a, unsigned char b, unsigned char c, unsigned char d)
{
    return v == a || v == b || v == c || v == d;
}

TEST(LevelEditorHelpers, level_editor_set_screen_pos_and_tile_matching)
{
    set_screen_pos(og::runtime::current_session->myscreen_, 123, -45);
    ASSERT_EQ(123, (int)og::runtime::current_session->myscreen_->level_visuals_.topx) << "set_screen_pos should update topx";
    ASSERT_EQ(-45, (int)og::runtime::current_session->myscreen_->level_visuals_.topy) << "set_screen_pos should update topy";

    unsigned char t = (unsigned char)get_random_matching_tile(PIX_GRASS1);
    ASSERT_TRUE(in_set(t, PIX_GRASS1, PIX_GRASS2, PIX_GRASS3, PIX_GRASS4)) << "grass variant should be one of grass tiles";

    t = (unsigned char)get_random_matching_tile(PIX_GRASS_DARK_1);
    ASSERT_TRUE(in_set(t, PIX_GRASS_DARK_1, PIX_GRASS_DARK_2, PIX_GRASS_DARK_3, PIX_GRASS_DARK_4)) << "dark grass variant should be one of dark grass tiles";

    t = (unsigned char)get_random_matching_tile(PIX_WATER1);
    ASSERT_TRUE(t == PIX_WATER1 || t == PIX_WATER2 || t == PIX_WATER3) << "water variant should be one of water tiles";

    t = (unsigned char)get_random_matching_tile(PIX_PAVEMENT1);
    ASSERT_TRUE(t == PIX_PAVEMENT1 || t == PIX_PAVEMENT2 || t == PIX_PAVEMENT3) << "pavement variant should be one of pavement tiles";

    t = (unsigned char)get_random_matching_tile(PIX_GRASS_DARK_B1);
    ASSERT_TRUE(t == PIX_GRASS_DARK_B1 || t == PIX_GRASS_DARK_B2) << "dark grass bottom variant should be one of bottom tiles";

    t = (unsigned char)get_random_matching_tile(PIX_GRASS_DARK_R1);
    ASSERT_TRUE(t == PIX_GRASS_DARK_R1 || t == PIX_GRASS_DARK_R2) << "dark grass right variant should be one of right tiles";

    t = (unsigned char)get_random_matching_tile(PIX_COBBLE_1);
    ASSERT_TRUE(in_set(t, PIX_COBBLE_1, PIX_COBBLE_2, PIX_COBBLE_3, PIX_COBBLE_4)) << "cobble variant should be one of cobble tiles";

    t = (unsigned char)get_random_matching_tile(PIX_BOULDER_1);
    ASSERT_TRUE(in_set(t, PIX_BOULDER_1, PIX_BOULDER_2, PIX_BOULDER_3, PIX_BOULDER_4)) << "boulder variant should be one of boulder tiles";

    t = (unsigned char)get_random_matching_tile(PIX_JAGGED_GROUND_1);
    ASSERT_TRUE(in_set(t, PIX_JAGGED_GROUND_1, PIX_JAGGED_GROUND_2, PIX_JAGGED_GROUND_3, PIX_JAGGED_GROUND_4)) << "jagged variant should be one of jagged ground tiles";

    for (int i = 0; i < 64; ++i) {
        (void)get_random_matching_tile(PIX_GRASS1);
        (void)get_random_matching_tile(PIX_GRASS_DARK_1);
        (void)get_random_matching_tile(PIX_GRASS_DARK_B1);
        (void)get_random_matching_tile(PIX_GRASS_DARK_R1);
        (void)get_random_matching_tile(PIX_WATER1);
        (void)get_random_matching_tile(PIX_PAVEMENT1);
        (void)get_random_matching_tile(PIX_COBBLE_1);
        (void)get_random_matching_tile(PIX_BOULDER_1);
        (void)get_random_matching_tile(PIX_JAGGED_GROUND_1);
    }

    // Default case should return original.
    t = (unsigned char)get_random_matching_tile(222);
    ASSERT_EQ(222, (int)t) << "unknown tiles should be returned unchanged";

    // Label helpers extracted from editor rendering path.
    std::array<std::string, NUM_FAMILIES> test_livings;
    const char* test_treasures[NUM_FAMILIES] = {};
    const char* test_weapons[NUM_FAMILIES] = {};
    for (int i = 0; i < NUM_FAMILIES; ++i) {
        test_treasures[i] = "TREASURE";
        test_weapons[i] = "WEAPON";
    }
    test_livings[FAMILY_SOLDIER] = "SOLDIER";

    ASSERT_TRUE(get_editor_family_label(Order::Generator, FAMILY_TENT, test_livings, test_treasures, test_weapons) == "TENT") << "generator tent label";
    ASSERT_TRUE(get_editor_family_label(Order::Generator, FAMILY_TOWER, test_livings, test_treasures, test_weapons) == "MAGE TOWER") << "generator tower label";
    ASSERT_TRUE(get_editor_family_label(Order::Generator, FAMILY_BONES, test_livings, test_treasures, test_weapons) == "BONEPILE") << "generator bones label";
    ASSERT_TRUE(get_editor_family_label(Order::Generator, FAMILY_TREEHOUSE, test_livings, test_treasures, test_weapons) == "TREEHOUSE") << "generator treehouse label";
    ASSERT_TRUE(get_editor_family_label(Order::Generator, FAMILY_SKELETON, test_livings, test_treasures, test_weapons) == "GENERATOR") << "generic generator label";
    ASSERT_TRUE(get_editor_family_label(Order::Living, -1, test_livings, test_treasures, test_weapons) == "UNKNOWN") << "invalid family label";
    ASSERT_TRUE(get_editor_family_label(Order::Special, 0, test_livings, test_treasures, test_weapons) == "START TILE") << "special start-tile label";
    ASSERT_TRUE(get_editor_family_label(Order::Living, FAMILY_SOLDIER, test_livings, test_treasures, test_weapons) == "SOLDIER") << "living label";
    ASSERT_TRUE(get_editor_family_label(Order::Treasure, FAMILY_KEY, test_livings, test_treasures, test_weapons) == "TREASURE") << "treasure family label";
    ASSERT_TRUE(get_editor_family_label(Order::Weapon, FAMILY_DOOR, test_livings, test_treasures, test_weapons) == "WEAPON") << "weapon family label";
    ASSERT_TRUE(get_editor_family_label(static_cast<Order>(255), 0, test_livings, test_treasures, test_weapons) == "UNKNOWN") << "unknown order label fallback";

    ASSERT_TRUE(get_editor_level_label(Order::Living, FAMILY_SOLDIER, 7) == "LEVEL: 7") << "living level label";
    ASSERT_TRUE(get_editor_level_label(Order::Generator, FAMILY_TOWER, 3) == "LEVEL: 3") << "generator level label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_GOLD_BAR, 50) == "VALUE: 50") << "gold value label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_KEY, 4) == "DOOR ID: 4") << "key door label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_TELEPORTER, 2) == "GROUP: 2") << "teleporter group label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_EXIT, 9) == "EXIT TO: 9") << "exit destination label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_MAGIC_POTION, 5) == "POWER: 5") << "treasure power label";
    ASSERT_TRUE(get_editor_level_label(Order::Treasure, FAMILY_STAIN, 1).empty()) << "stain has no level label";
    ASSERT_TRUE(get_editor_level_label(Order::Weapon, FAMILY_DOOR, 6) == "DOOR ID: 6") << "weapon door label";
    ASSERT_TRUE(get_editor_level_label(Order::Weapon, FAMILY_KNIFE, 8) == "POWER: 8") << "weapon power label";
    ASSERT_TRUE(get_editor_level_label(static_cast<Order>(255), FAMILY_KNIFE, 8).empty()) << "unknown order has empty level label";

    std::string name = "Default";
    ASSERT_TRUE(prompt_for_string("Name", name)) << "prompt_for_string test-mode path should accept";
    ASSERT_EQ(0, level_editor_test_exercise_internal_helpers())
        << "internal helper exerciser should report the first failed check as a negative index";

}

// The terrain brush's variant picker. Every family in the switch has four
// authored variants and the brush must be able to paint all of them: a pick
// that can never return the fourth tile makes 16cob4.png / 16stone4.png
// unpaintable in the editor even though the smoother and the mapgens place
// them. Exact-set equality, not membership, is what catches that.
TEST(LevelEditorHelpers, random_matching_tile_paints_every_cobble_and_boulder_variant)
{
    std::srand(12345);

    std::set<int> cobble;
    std::set<int> boulder;
    for (int n = 0; n < 4000; ++n) {
        cobble.insert(get_random_matching_tile(PIX_COBBLE_1));
        boulder.insert(get_random_matching_tile(PIX_BOULDER_1));
    }

    ASSERT_EQ((std::set<int>{PIX_COBBLE_1, PIX_COBBLE_2, PIX_COBBLE_3, PIX_COBBLE_4}), cobble)
        << "the brush must be able to paint every cobble variant";
    ASSERT_EQ((std::set<int>{PIX_BOULDER_1, PIX_BOULDER_2, PIX_BOULDER_3, PIX_BOULDER_4}), boulder)
        << "the brush must be able to paint every boulder variant";
}

// Spawn-delay authoring guards. Only oblist orders (Living/Generator) are put
// to sleep by the level loader, but the writer's v9/v10 cascade counts a
// nonzero spawn_delay on ANY list — so the predicate is what stops the editor
// from silently upgrading a saved level for a field nothing reads.
TEST(LevelEditorHelpers, spawn_delay_authoring_labels_and_order_guard)
{
    ASSERT_TRUE(editor_order_supports_spawn_delay(Order::Living)) << "livings hold a wave delay";
    ASSERT_TRUE(editor_order_supports_spawn_delay(Order::Generator)) << "generators hold a wave delay";
    ASSERT_FALSE(editor_order_supports_spawn_delay(Order::Weapon)) << "weapons are loaded awake";
    ASSERT_FALSE(editor_order_supports_spawn_delay(Order::Treasure)) << "treasures are loaded awake";
    ASSERT_FALSE(editor_order_supports_spawn_delay(Order::FX)) << "fx are loaded awake";
    ASSERT_FALSE(editor_order_supports_spawn_delay(Order::Special)) << "start markers are consumed at load";
    ASSERT_FALSE(editor_order_supports_spawn_delay(Order::Button1)) << "buttons hold no wave delay";

    ASSERT_EQ(std::string("Delay:0"), format_editor_spawn_delay_label(0)) << "cleared delay label";
    ASSERT_EQ(std::string("Delay:1"), format_editor_spawn_delay_label(1)) << "one-tick delay label";
    ASSERT_EQ(std::string("Delay:900"), format_editor_spawn_delay_label(900)) << "900-tick (75s) delay label";
    ASSERT_EQ(std::string("Delay:65535"), format_editor_spawn_delay_label(65535)) << "uint16 ceiling label";

    // The info box spans x 245..315 at 6 px/char, so 11 characters is the
    // widest line that fits.
    for (const int ticks : {0, 1, 12, 900, 65535})
        ASSERT_LE(format_editor_spawn_delay_label(ticks).size(), 11u)
            << "delay label must fit the info box for " << ticks << " ticks";
}

// The editor's generator captions come off GeneratorFamilyDescriptor
// (editor_label), so a class-pack generator names itself in the palette.
// Patch the descriptor the way a pack install does and the caption follows;
// a generator no pack claimed keeps the struct default, which is the
// `default:` branch the deleted switch ended with.
TEST(LevelEditorHelpers, generator_editor_labels_come_from_the_descriptor)
{
    std::array<std::string, NUM_FAMILIES> test_livings;
    const char* test_treasures[NUM_FAMILIES] = {};
    const char* test_weapons[NUM_FAMILIES] = {};

    const GeneratorFamilyDescriptor* original =
        get_generator_family_descriptor(FAMILY_TOWER);
    ASSERT_NE(nullptr, original);
    const GeneratorFamilyDescriptor saved = *original;

    GeneratorFamilyDescriptor patched = saved;
    patched.editor_label = "OBSIDIAN SPIRE";
    ASSERT_TRUE(set_generator_family_descriptor(FAMILY_TOWER, patched));
    const std::string modded = get_editor_family_label(
        Order::Generator, FAMILY_TOWER, test_livings, test_treasures, test_weapons);
    ASSERT_TRUE(set_generator_family_descriptor(FAMILY_TOWER, saved));

    ASSERT_EQ("OBSIDIAN SPIRE", modded) << "pack label reaches the palette";
    ASSERT_EQ("MAGE TOWER",
              get_editor_family_label(Order::Generator, FAMILY_TOWER,
                                      test_livings, test_treasures, test_weapons))
        << "descriptor restored";
    ASSERT_EQ("GENERATOR",
              get_editor_family_label(Order::Generator, NUM_FAMILIES - 1,
                                      test_livings, test_treasures, test_weapons))
        << "an id no generator pack claimed keeps the legacy default";
}

// BASE + DECOR tile layering, migrated-content e2e: a grid_migrate-produced
// gladiator level loads with its decor plane, one decor cell is repainted
// through the editor, and the edit survives the editor's save/reload cycle
// (in an isolated copy campaign — the stock package is never rewritten).
TEST(LevelEditorHelpers, level_editor_decor_migrated_gladiator_roundtrip)
{
    ASSERT_EQ(0, level_editor_test_decor_migrated_roundtrip())
        << "migrated-decor editor round-trip failed at the negated check index";
}

// A save the editor could not finish must report the failure and leave the
// dirty flag standing, so the next exit still offers to save. Each refusal in
// the exerciser sits beside the same click succeeding while the package is
// mounted.
TEST(LevelEditorHelpers, failed_saves_report_and_keep_the_level_dirty)
{
    ASSERT_EQ(0, level_editor_test_save_failure_reporting())
        << "save-failure reporting failed at the negated check index";
}

// The editor writes the mission it holds as a whole: Save writes every level
// and a reload gives the same mission, a level taken out loses its files at
// the next save (and not before), Save As copies the mission under fresh
// numbers and leaves the source loadable, Save As refuses (asking nothing) an
// interior level's number, a number of the mission it edits and, for a level
// joined to others, one above 32767, a level numbered 32001 saves and loads
// with a level above it like any other, a lone level numbered above 32767
// gets no level above it, a dropped link is named, and the campaign check
// reads exits out of interior levels.
TEST(LevelEditorHelpers, the_editor_saves_copies_and_checks_a_mission_as_a_whole)
{
    ASSERT_EQ(0, level_editor_test_mission_save_flows())
        << "a mission editing step failed at the negated check index";
}

// File > Load of an old level file of several floors fails as the load of
// any unreadable level does: the loader says why, the editor says "Failed to
// load level.", and it keeps the level it held.
// Break: drop the refusal of a floor count above one in the level reader
// (level 2 loads, and the editor holds it).
TEST(LevelEditorHelpers, the_editor_does_not_load_an_old_file_of_several_floors)
{
    testing::internal::CaptureStderr();
    const int result = level_editor_test_an_old_file_of_several_floors_does_not_load();
    const std::string log = testing::internal::GetCapturedStderr();
    ASSERT_EQ(0, result) << "an editor step failed at the negated check index\n" << log;
    EXPECT_NE(std::string::npos,
              log.find("Level 2 was saved with 2 stacked floors. This version of the game "
                       "reads one level per file."))
        << log;
    EXPECT_NE(std::string::npos, log.find("Failed to load level.")) << log;
}

// A level save into a mounted campaign whose archive cannot be unpacked must
// fail and write no archive (never repack a stale <user>/temp over it), on
// both save doors, beside the same save succeeding on a readable archive.
// The unpack-failure legs need the archive removable under the mount, which
// Windows' open PhysFS handle forbids, so the exact count is per platform.
TEST(LevelEditorHelpers, level_save_with_an_unreadable_campaign_fails_and_writes_no_archive)
{
#if !defined(_WIN32)
    constexpr int kExpectedChecks = 22;
#else
    constexpr int kExpectedChecks = 8;
#endif
    ASSERT_EQ(kExpectedChecks,
              level_editor_test_save_with_an_unreadable_campaign_writes_nothing())
        << "a negative value is minus the first failing internal check";
}

// File > Campaign > New, Load and Save As through the real menu clicks,
// each refusal/failure beside the same door succeeding.
TEST(LevelEditorHelpers, campaign_menu_new_load_and_save_as_report_and_switch_exactly)
{
    ASSERT_EQ(0, level_editor_test_campaign_menu_flows())
        << "File > Campaign > New/Load/Save As: a refused or failed step must "
           "say so and switch nothing; a confirmed one must load/save, remount "
           "and clear exactly the dirty flags it owns (the value is minus the "
           "first failing internal check)";
}

// A guy with no name must not push his family label onto the name row: the
// info box keeps one row per field so LEVEL/AI stay where the eye expects
// them. Four checks -- the family row matches the named render, the name row
// is blank, the two renders differ at all, and a single TREASURE selection
// (whose name is always empty) still writes its label on row 0.
TEST(LevelEditorHelpers, nameless_guy_keeps_the_family_label_on_the_name_row)
{
    ASSERT_EQ(4, level_editor_test_nameless_selection_panel_rows())
        << "info-panel row layout for a nameless single selection";
}

TEST(LevelEditorHelpers, mouse_release_workflows_preserve_exact_editor_state)
{
    ASSERT_EQ(0, level_editor_test_mouse_release_workflows())
        << "mouse-release workflow failed at the negated check index";
}

TEST(LevelEditorHelpers, basic_event_outcomes_report_exact_release_and_quit_state)
{
    InputHardwareState saved_input = input_hardware_state();
    LevelEditorState& editor =
        *og::runtime::current_session->editor_;
    const int saved_mouse_up_button = editor.mouse_up_button;
    const char saved_world_end =
        og::runtime::current_session->myscreen_->world().end;
    struct RestoreState
    {
        InputHardwareState& input;
        InputHardwareState saved_input;
        LevelEditorState& editor;
        int mouse_up_button;
        char& world_end;
        char saved_world_end;

        ~RestoreState()
        {
            input = std::move(saved_input);
            editor.mouse_up_button = mouse_up_button;
            world_end = saved_world_end;
            trace_clear();
        }
    } restore{
        input_hardware_state(), std::move(saved_input), editor,
        saved_mouse_up_button,
        og::runtime::current_session->myscreen_->world().end,
        saved_world_end};

    // The finger/text/joystick arms below write session-wide latches; put them
    // back so the next test in the binary sees the state it expects.
    struct RestoreEventLatches
    {
        LevelEditorState& editor;
        int motion_x;
        int motion_y;
        std::string text;
        short text_event;
        short key_press_event;
        unsigned key_press_serial;

        ~RestoreEventLatches()
        {
            editor.mouse_motion_x = motion_x;
            editor.mouse_motion_y = motion_y;
            og::runtime::current_session->raw_text_input_ = text;
            og::runtime::current_session->text_input_event_ = text_event;
            og::runtime::current_session->key_press_event_ = key_press_event;
            og::runtime::current_session->key_press_serial_ = key_press_serial;
        }
    } restore_latches{editor, editor.mouse_motion_x, editor.mouse_motion_y,
                      og::runtime::current_session->raw_text_input_,
                      og::runtime::current_session->text_input_event_,
                      og::runtime::current_session->key_press_event_,
                      og::runtime::current_session->key_press_serial_};

    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(nullptr)))
        << "an absent native event is handled without changing state";

    MouseState& mouse = query_mouse_no_poll();
    mouse.left = false;
    mouse.right = false;
    SDL_Event mouse_up{};
    mouse_up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    mouse_up.button.button = SDL_BUTTON_LEFT;
    mouse_up.button.down = false;
    EXPECT_EQ(
        5, static_cast<int>(handle_basic_editor_event(&mouse_up)));
    EXPECT_EQ(0, editor.mouse_up_button)
        << "an already-released button reports no synthetic release";

    // A release the editor DID hold names the button it let go of: the
    // editor's click handlers dispatch on mouse_up_button, so mislabelling a
    // release would fire the right-click (delete) action on a left click.
    mouse.left = true;
    mouse.right = false;
    editor.mouse_up_button = -1;
    EXPECT_EQ(
        5, static_cast<int>(handle_basic_editor_event(&mouse_up)));
    EXPECT_EQ(MOUSE_LEFT, editor.mouse_up_button)
        << "a held left button reports a left release";
    EXPECT_FALSE(mouse.left) << "the release clears the held left button";

    SDL_Event right_up{};
    right_up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    right_up.button.button = SDL_BUTTON_RIGHT;
    right_up.button.down = false;
    mouse.left = false;
    mouse.right = true;
    editor.mouse_up_button = -1;
    EXPECT_EQ(
        5, static_cast<int>(handle_basic_editor_event(&right_up)));
    EXPECT_EQ(MOUSE_RIGHT, editor.mouse_up_button)
        << "a held right button reports a right release";
    EXPECT_FALSE(mouse.right) << "the release clears the held right button";

    // An event type the editor has no case for is swallowed: it must not be
    // mistaken for a release (that would replay the last click's action) and
    // must not end the editor session.
    SDL_Event unhandled{};
    unhandled.type = SDL_EVENT_CLIPBOARD_UPDATE;
    editor.mouse_up_button = MOUSE_RIGHT;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&unhandled)));
    EXPECT_EQ(MOUSE_RIGHT, editor.mouse_up_button)
        << "an unhandled event leaves the recorded release alone";
    EXPECT_EQ(
        saved_world_end,
        og::runtime::current_session->myscreen_->world().end)
        << "an unhandled event does not end the editor session";

    // Window events go to the window handler and come back as Handled: a
    // window event reported as a release or a scroll would replay the last
    // click's action on every focus change or restore.
    editor.mouse_up_button = MOUSE_RIGHT;
    SDL_Event window_event{};
    window_event.type = SDL_EVENT_WINDOW_RESTORED;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&window_event)))
        << "a window event is handled, never reported as input";
    EXPECT_EQ(MOUSE_RIGHT, editor.mouse_up_button)
        << "a window event leaves the recorded release alone";

    // Text input is reported as Text (1) and the typed bytes land in the
    // session's text buffer verbatim -- that buffer is what the editor's
    // name/description editors read one character at a time.
    og::runtime::current_session->raw_text_input_.clear();
    og::runtime::current_session->text_input_event_ = 0;
    SDL_Event text_event{};
    text_event.type = SDL_EVENT_TEXT_INPUT;
    text_event.text.text = "Qz";
    EXPECT_EQ(
        1, static_cast<int>(handle_basic_editor_event(&text_event)))
        << "a text-input event is reported as Text";
    EXPECT_EQ(std::string("Qz"),
              og::runtime::current_session->raw_text_input_)
        << "the typed characters reach the session text buffer verbatim";
    EXPECT_EQ(
        1, static_cast<int>(og::runtime::current_session->text_input_event_))
        << "a text-input event raises the session's text latch";

    // A finger swipe is a pointer delta. SDL normalizes dx/dy to the whole
    // window, so the editor scales them through the aspect-fitted viewport
    // into canvas pixels: half a window swiped is half a canvas crossed.
    const og::CanvasViewport viewport = active_canvas_viewport();
    ASSERT_EQ(static_cast<int>(og::runtime::current_session->window_w_),
              viewport.w)
        << "this arithmetic assumes an unletterboxed viewport";
    ASSERT_EQ(static_cast<int>(og::runtime::current_session->window_h_),
              viewport.h)
        << "this arithmetic assumes an unletterboxed viewport";
    const int canvas_w = og::runtime::current_session->myscreen_->canvas_w();
    const int canvas_h = og::runtime::current_session->myscreen_->canvas_h();
    ASSERT_GT(canvas_w, 0) << "the session must have a canvas to scale into";
    ASSERT_GT(canvas_h, 0) << "the session must have a canvas to scale into";
    editor.mouse_motion_x = -1;
    editor.mouse_motion_y = -1;
    SDL_Event finger_motion{};
    finger_motion.type = SDL_EVENT_FINGER_MOTION;
    finger_motion.tfinger.dx = 0.5f;
    finger_motion.tfinger.dy = 0.25f;
    EXPECT_EQ(
        3, static_cast<int>(handle_basic_editor_event(&finger_motion)))
        << "a finger swipe is reported as MouseMotion";
    EXPECT_EQ(canvas_w / 2, editor.mouse_motion_x)
        << "a half-window finger swipe moves the pointer half a canvas across";
    EXPECT_EQ(canvas_h / 4, editor.mouse_motion_y)
        << "a quarter-window finger swipe moves it a quarter canvas down";

    SDL_Event finger_down{};
    finger_down.type = SDL_EVENT_FINGER_DOWN;
    EXPECT_EQ(
        4, static_cast<int>(handle_basic_editor_event(&finger_down)))
        << "a finger press is reported as MouseDown";

    // A finger release runs the same held-button bookkeeping as a mouse
    // release. handle_mouse_event has no finger case -- finger events reach
    // it through handle_events/handle_basic_editor_event as mouse events --
    // so no held button changes here and the release must name NO button,
    // which is what stops a stray touch event from replaying the last left
    // click's action.
    mouse.left = true;
    mouse.right = false;
    editor.mouse_up_button = -1;
    SDL_Event finger_up{};
    finger_up.type = SDL_EVENT_FINGER_UP;
    EXPECT_EQ(
        5, static_cast<int>(handle_basic_editor_event(&finger_up)))
        << "a finger release is reported as MouseUp";
    EXPECT_EQ(0, editor.mouse_up_button)
        << "no held button changed, so the release names no button";
    EXPECT_TRUE(mouse.left)
        << "a desktop build's finger release leaves the mouse state alone";

    // Joystick events feed only the "press any key" edge: an axis beyond the
    // dead zone and a button press each raise the latch and advance the press
    // serial exactly once; a button release advances neither.
    og::runtime::current_session->key_press_event_ = 0;
    const unsigned serial_before =
        og::runtime::current_session->key_press_serial_;
    SDL_Event joy_axis{};
    joy_axis.type = SDL_EVENT_JOYSTICK_AXIS_MOTION;
    joy_axis.jaxis.axis = 1;
    joy_axis.jaxis.value = 30000;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&joy_axis)))
        << "a joystick axis event is handled, never reported as input";
    EXPECT_EQ(
        1, static_cast<int>(og::runtime::current_session->key_press_event_))
        << "an axis past the dead zone counts as a key press";
    EXPECT_EQ(serial_before + 1u,
              og::runtime::current_session->key_press_serial_)
        << "the axis event advances the press serial exactly once";

    og::runtime::current_session->key_press_event_ = 0;
    SDL_Event joy_down{};
    joy_down.type = SDL_EVENT_JOYSTICK_BUTTON_DOWN;
    joy_down.jbutton.button = 2;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&joy_down)))
        << "a joystick button press is handled, never reported as input";
    EXPECT_EQ(
        1, static_cast<int>(og::runtime::current_session->key_press_event_))
        << "a joystick button press counts as a key press";
    EXPECT_EQ(serial_before + 2u,
              og::runtime::current_session->key_press_serial_)
        << "the button press advances the press serial exactly once";

    og::runtime::current_session->key_press_event_ = 0;
    SDL_Event joy_up{};
    joy_up.type = SDL_EVENT_JOYSTICK_BUTTON_UP;
    joy_up.jbutton.button = 2;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&joy_up)))
        << "a joystick button release is handled, never reported as input";
    EXPECT_EQ(
        0, static_cast<int>(og::runtime::current_session->key_press_event_))
        << "a joystick button release is not a press";
    EXPECT_EQ(serial_before + 2u,
              og::runtime::current_session->key_press_serial_)
        << "a joystick button release does not advance the press serial";

    trace_clear();
    SDL_Event quit_event{};
    quit_event.type = SDL_EVENT_QUIT;
    EXPECT_EQ(
        0, static_cast<int>(handle_basic_editor_event(&quit_event)));
    EXPECT_EQ(1, trace_count("picker"));
    EXPECT_TRUE(trace_contains(
        "picker", "quit called (test mode - not exiting)"));
    EXPECT_EQ(
        saved_world_end,
        og::runtime::current_session->myscreen_->world().end);
}


// Regression: the level editor reaches radar::update() on a radar that never
// saw start() (LevelEditorData's constructor doesn't start the radar, but
// clear_terrain() -> resmooth_terrain() -> myradar.update()), and its resize
// paths can change the grid out from under a started radar. update() used to
// loop i<sizex, j<sizey over whatever extents were recorded (uninitialized
// garbage in the never-started case) and write bmp[i+sizex*j] into a buffer
// sized for the OLD extents (empty in the never-started case) — a flaky
// heap-overflow SEGFAULT. update() must re-derive the extents and the bmp
// from the live grid whenever they disagree.
TEST(LevelEditorHelpers, radar_update_resyncs_to_live_grid_dimensions)
{
    LevelRuntimeData* data =
        &og::runtime::current_session->myscreen_->level_runtime_data();
    // Own grid so the test is order-independent (40x60 editor default).
    data->world().create_new_grid();
    const int orig_w = data->world().grid.w;
    const int orig_h = data->world().grid.h;
    ASSERT_GT(orig_w, 0) << "test needs a live grid";
    ASSERT_GT(orig_h, 0) << "test needs a live grid";

    // Never-started radar (the editor's clear_terrain path): update() must
    // size itself from the live grid before writing.
    radar fresh(nullptr, og::runtime::current_session->myscreen_, 0);
    ASSERT_EQ(0, (int)fresh.sizex) << "fresh radar extents must be zeroed";
    ASSERT_EQ(0, (int)fresh.sizey) << "fresh radar extents must be zeroed";
    ASSERT_EQ((size_t)0, fresh.bmp.size()) << "fresh radar bmp must be empty";
    fresh.update(data);
    ASSERT_EQ(orig_w, (int)fresh.sizex) << "update should adopt grid width";
    ASSERT_EQ(orig_h, (int)fresh.sizey) << "update should adopt grid height";
    ASSERT_EQ((size_t)(orig_w * orig_h), fresh.bmp.size())
        << "update should allocate the bmp for the live grid";

    // Editor grid resize (e.g. 40x60 -> 6x6) followed by resmooth/update
    // without a start(): the radar must re-derive, not write with stale
    // extents.
    data->resize_grid(6, 6);
    fresh.update(data);
    ASSERT_EQ(6, (int)fresh.sizex) << "update should track a shrunken grid";
    ASSERT_EQ(6, (int)fresh.sizey) << "update should track a shrunken grid";
    ASSERT_EQ((size_t)36, fresh.bmp.size())
        << "bmp should be reallocated for the shrunken grid";

    // And back up: growing must also reallocate before the writes.
    data->resize_grid(orig_w, orig_h);
    fresh.update(data);
    ASSERT_EQ(orig_w, (int)fresh.sizex) << "update should track a grown grid";
    ASSERT_EQ((size_t)(orig_w * orig_h), fresh.bmp.size())
        << "bmp should be reallocated for the grown grid";
}


TEST(LevelEditorHelpers, level_editor_check_collide_quadrants)
{
    ASSERT_EQ(1, (int)check_collide(0, 0, 10, 10, 5, 5, 3, 3)) << "overlap should collide";
    ASSERT_EQ(0, (int)check_collide(0, 0, 10, 10, 20, 20, 3, 3)) << "separated should not collide";
    ASSERT_EQ(1, (int)check_collide(10, 10, 5, 5, 8, 8, 10, 10)) << "overlap with x>=x2,y>=y2 should collide";
    ASSERT_EQ(1, (int)check_collide(10, 5, 5, 5, 8, 8, 10, 10)) << "overlap with x>=x2,y<y2 should collide";
    ASSERT_EQ(1, (int)check_collide(5, 10, 5, 5, 8, 8, 10, 10)) << "overlap with x<x2,y>=y2 should collide";
}


struct ListsSwap {
    std::list<std::unique_ptr<walker>> saved_ob, saved_fx, saved_weap;
    ListsSwap()
    {
        og::runtime::current_session->myscreen_->world().oblist.splice_into(saved_ob);
        og::runtime::current_session->myscreen_->world().fxlist.splice_into(saved_fx);
        og::runtime::current_session->myscreen_->world().weaplist.splice_into(saved_weap);
    }
    ~ListsSwap()
    {
        og::runtime::current_session->myscreen_->world().oblist.splice(og::runtime::current_session->myscreen_->world().oblist.end(), saved_ob);
        og::runtime::current_session->myscreen_->world().fxlist.splice(og::runtime::current_session->myscreen_->world().fxlist.end(), saved_fx);
        og::runtime::current_session->myscreen_->world().weaplist.splice(og::runtime::current_session->myscreen_->world().weaplist.end(), saved_weap);
    }
};

static std::unique_ptr<walker> make_living(unsigned char family)
{
    loader* l = og::runtime::current_session->myscreen_->myloader;
    if (!l)
        return nullptr;
    auto w = l->create_walker_owned(Order::Living, family);
    if (w) {
        w->set_dead(0);
        w->set_user(-1);
    }
    return w;
}

TEST(LevelEditorHelpers, level_editor_some_hit_checks_all_lists)
{
    ListsSwap swap;

    auto probe = make_living(FAMILY_SOLDIER);
    ASSERT_TRUE(probe != nullptr) << "probe should be created";
    walker* probep = probe.get();
    probep->setxy(10, 10);

    // oblist hit
    auto target1 = make_living(FAMILY_ORC);
    ASSERT_TRUE(target1 != nullptr) << "target1 should be created";
    walker* target1p = target1.get();
    target1p->setxy(10, 10);
    og::runtime::current_session->myscreen_->world().oblist.push_back(std::move(target1));

    walker* hit = some_hit(10, 10, probep, og::runtime::current_session->myscreen_->world());
    ASSERT_TRUE(hit == target1p) << "some_hit should find hit in oblist";
    ASSERT_TRUE(probep->collide_ob() == target1p) << "collide_ob should be set";

    og::runtime::current_session->myscreen_->world().oblist.clear();

    // fxlist hit
    auto target2 = make_living(FAMILY_ORC);
    walker* target2p = target2.get();
    target2p->setxy(10, 10);
    og::runtime::current_session->myscreen_->world().fxlist.push_back(std::move(target2));
    hit = some_hit(10, 10, probep, og::runtime::current_session->myscreen_->world());
    ASSERT_TRUE(hit == target2p) << "some_hit should find hit in fxlist";

    og::runtime::current_session->myscreen_->world().fxlist.clear();

    // weaplist hit
    auto target3 = make_living(FAMILY_ORC);
    walker* target3p = target3.get();
    target3p->setxy(10, 10);
    og::runtime::current_session->myscreen_->world().weaplist.push_back(std::move(target3));
    hit = some_hit(10, 10, probep, og::runtime::current_session->myscreen_->world());
    ASSERT_TRUE(hit == target3p) << "some_hit should find hit in weaplist";

    og::runtime::current_session->myscreen_->world().weaplist.clear();

    // no hit
    hit = some_hit(1000, 1000, probep, og::runtime::current_session->myscreen_->world());
    ASSERT_TRUE(hit == nullptr) << "some_hit should return null when no overlap";
    ASSERT_TRUE(probep->collide_ob() == nullptr) << "collide_ob should be cleared on miss";
}


TEST(LevelEditorHelpers, level_editor_create_new_campaign_and_detect_exists)
{
    std::string id = std::string("test.") + std::to_string(::getpid());
    // Ensure a clean slate.
    delete_campaign(id);

    ASSERT_TRUE(!does_campaign_exist(id)) << "campaign should not exist before create";
    ASSERT_TRUE(create_new_campaign(id)) << "create_new_campaign should succeed";
    ASSERT_TRUE(does_campaign_exist(id)) << "campaign should exist after create";

    // Exercise recursive graph traversal over level exits in a real campaign.
    std::list<int> levels{1, 2, 3, 4, 5};
    std::set<int> connected;
    std::list<std::string> problems;
    get_connected_level_exits(1, levels, connected, problems);
    ASSERT_TRUE(connected.find(1) != connected.end()) << "connected set should include starting level";

    // Error path for missing level id.
    std::set<int> missing_connected;
    std::list<std::string> missing_problems;
    get_connected_level_exits(9999, levels, missing_connected, missing_problems);
    ASSERT_TRUE(!missing_problems.empty()) << "missing level should report at least one problem";

    // Area bounds checks for inside/outside object detection.
    og::runtime::current_session->myscreen_->world().create_new_grid();
    walker* inside = og::runtime::current_session->myscreen_->world().add_ob(Order::Living, FAMILY_SOLDIER);
    walker* outside = og::runtime::current_session->myscreen_->world().add_ob(Order::Living, FAMILY_ORC);
    ASSERT_TRUE(inside != nullptr && outside != nullptr) << "test objects should be created";
    if (inside && outside) {
        inside->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
        outside->setxy(GRID_SIZE * 20, GRID_SIZE * 20);
        ASSERT_TRUE(are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "outside object should be detected";
        outside->setxy(GRID_SIZE * 3, GRID_SIZE * 3);
        ASSERT_TRUE(!are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "all objects inside area should report false";

        loader* l = og::runtime::current_session->myscreen_->myloader;
        auto fx_inside = l ? l->create_walker_owned(Order::FX, FAMILY_FLASH) : nullptr;
        auto fx_outside = l ? l->create_walker_owned(Order::FX, FAMILY_FLASH) : nullptr;
        ASSERT_TRUE(fx_inside != nullptr && fx_outside != nullptr) << "fx objects should be created";
        if (fx_inside && fx_outside) {
            walker* fx_inside_p = fx_inside.get();
            walker* fx_outside_p = fx_outside.get();
            og::runtime::current_session->myscreen_->world().fxlist.push_back(std::move(fx_inside));
            og::runtime::current_session->myscreen_->world().fxlist.push_back(std::move(fx_outside));
            fx_inside_p->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            fx_outside_p->setxy(GRID_SIZE * 20, GRID_SIZE * 20);
            ASSERT_TRUE(are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "outside fx object should be detected";
            fx_outside_p->setxy(GRID_SIZE * 3, GRID_SIZE * 3);
            ASSERT_TRUE(!are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "inside fx objects should report false";
        }

        auto weap_inside = l ? l->create_walker_owned(Order::Weapon, FAMILY_BOMB) : nullptr;
        auto weap_outside = l ? l->create_walker_owned(Order::Weapon, FAMILY_BOMB) : nullptr;
        ASSERT_TRUE(weap_inside != nullptr && weap_outside != nullptr) << "weapon objects should be created";
        if (weap_inside && weap_outside) {
            walker* weap_inside_p = weap_inside.get();
            walker* weap_outside_p = weap_outside.get();
            og::runtime::current_session->myscreen_->world().weaplist.push_back(std::move(weap_inside));
            og::runtime::current_session->myscreen_->world().weaplist.push_back(std::move(weap_outside));
            weap_inside_p->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
            weap_outside_p->setxy(GRID_SIZE * 20, GRID_SIZE * 20);
            ASSERT_TRUE(are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "outside weapon object should be detected";
            weap_outside_p->setxy(GRID_SIZE * 3, GRID_SIZE * 3);
            ASSERT_TRUE(!are_objects_outside_area(og::runtime::current_session->myscreen_->world(), 0, 0, 10, 10)) << "inside weapon objects should report false";
        }
    }
    og::runtime::current_session->myscreen_->world().delete_objects();

    delete_campaign(id);
}
