#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/interface/button.h>
#include <openglad/core/test_trace.h>
#include <openglad/interface/input.h>
#include <openglad/interface/input_hardware_state.h>
#include <openglad/interface/input_mappings.h>
#include <openglad/interface/ui/input_cycler.h>
#include <openglad/interface/render/pixien.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/screen.h>
#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/interface/ui/campaign_picker_session.h>
#include <openglad/interface/ui/menu_model.h>
#include <openglad/interface/ui/menu_screen_spec.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/interface/ui/picker_lobby_client.h>
#include "../../src/interface/ui/picker_sdl_defs.h"
#include <gtest/gtest.h>
#include <SDL3/SDL.h>
#include "test_click_ladder.h"
#include "test_escape_tail.h"
#include "test_input_helpers.h"
#include "test_interact.h"
#include <openglad/resources/company.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/walker.h>
#include <openglad/core/util.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <list>
#include <string_view>
#include <utility>
#include <vector>

namespace {
constexpr int kViewMenuTransitionTimeoutMs = 15000;
constexpr int kGameStartTimeoutMs = 20000;
constexpr int kGameFinishTimeoutMs = 90000;

struct InputHardwareSnapshotGuard
{
    InputHardwareState state = input_hardware_state();
    int active[4][NUM_KEYS]{};

    InputHardwareSnapshotGuard()
    {
        for (int p = 0; p < 4; ++p)
        {
            for (int k = 0; k < NUM_KEYS; ++k)
            {
                active[p][k] =
                    og::runtime::current_session->player_keys_[p][k];
            }
        }
    }

    ~InputHardwareSnapshotGuard()
    {
        input_hardware_state() = state;
        for (int p = 0; p < 4; ++p)
        {
            for (int k = 0; k < NUM_KEYS; ++k)
            {
                og::runtime::current_session->player_keys_[p][k] =
                    active[p][k];
            }
        }
    }
};

// Seat-card labels name each local profile's INPUT mapping (design §2.3), so
// any test that pins one needs a known starting mapping. Claiming a factory
// NAME also permutes the RESET identities, hence the whole-block restore.
struct FactoryMappingGuard : InputHardwareSnapshotGuard
{
    FactoryMappingGuard()
    {
        for (int p = 0; p < 4; ++p)
        {
            clear_player_joystick(p);
            og::input::assign_mapping_to_player(
                p, og::input::factory_mapping(p));
        }
    }
};
}

// myscreen is now a macro defined in base.h (via game_session.h)

// Forward declarations from picker.cpp
void picker_main(Sint32 argc, char **argv);
extern int g_picker_mainmenu_calls;
extern int g_picker_max_mainmenu_calls;
Sint32 create_team_menu(Sint32 arg1);
Sint32 create_train_menu(Sint32 arg1);
extern bool g_start_game_requested;
void picker_testing_yes_or_no_queue_clear();
void picker_testing_yes_or_no_queue_push(bool value);
int picker_testing_yes_or_no_queue_remaining();
#ifdef TESTING
extern bool g_test_remove_exits;
extern std::atomic<bool> g_test_in_game;
extern std::atomic<int> g_test_game_epoch;
extern std::atomic<int> g_test_game_frame_ticks;
namespace og::ui {
void picker_testing_draw_menu_highlight(const MenuScreenSpec& spec,
                                        const button* buttons,
                                        int highlighted_button);
void picker_testing_apply_row_states(const MenuScreenSpec& spec,
                                     button* buttons, int num_buttons);
}
#endif

#include <openglad/interface/ui/picker_ui_state.h>
#include "walker_list_view.h"
static inline PickerState& pks() { return *og::runtime::current_session->picker_; }

// From picker_input.cpp (repo pattern: consumers declare locally).
bool handle_menu_nav(button* buttons, int& highlighted_button,
                     Sint32& retvalue, bool use_global_vbuttons = true);

namespace {

class AutoStartPickerLobbyClient final : public og::ui::IPickerLobbyClient
{
public:
    void initialize_from_save() override {}
    void shutdown() override {}
    void sync_from_save() override {}
    void sync_roster_from_save() override {}
    void sync_settings_from_save() override {}
    void poll_and_apply() override
    {
        ++poll_calls;
        g_start_game_requested = true;
    }
    void set_player_mode(int) override {}
    bool request_start_game() override
    {
        return false;
    }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    build_game_start_config() const override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    consume_game_start_config() override
    {
        return std::nullopt;
    }
    [[nodiscard]] bool start_request_pending() const noexcept override
    {
        return false;
    }
    [[nodiscard]] bool has_game_start_config() const noexcept override
    {
        return true;
    }

    int poll_calls = 0;
};

class HostVisibilityPickerLobbyClient final : public og::ui::IPickerLobbyClient
{
public:
    explicit HostVisibilityPickerLobbyClient(bool host_controls_visible)
        : host_controls_visible_(host_controls_visible)
    {
    }

    void initialize_from_save() override {}
    void shutdown() override {}
    void sync_from_save() override {}
    void sync_roster_from_save() override {}
    void sync_settings_from_save() override {}
    void poll_and_apply() override {}
    void set_player_mode(int) override {}
    bool request_start_game() override
    {
        return false;
    }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    build_game_start_config() const override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    consume_game_start_config() override
    {
        return std::nullopt;
    }
    [[nodiscard]] bool start_request_pending() const noexcept override
    {
        return false;
    }
    [[nodiscard]] bool has_game_start_config() const noexcept override
    {
        return false;
    }
    [[nodiscard]] bool host_controls_visible() const noexcept override
    {
        return host_controls_visible_;
    }

private:
    bool host_controls_visible_ = true;
};

struct ActivePickerLobbyClientGuard
{
    og::ui::IPickerLobbyClient* saved = nullptr;

    explicit ActivePickerLobbyClientGuard(og::ui::IPickerLobbyClient* client)
        : saved(og::ui::active_picker_lobby_client())
    {
        og::ui::install_active_picker_lobby_client(client);
    }

    ~ActivePickerLobbyClientGuard()
    {
        og::ui::install_active_picker_lobby_client(saved);
    }
};

// save_data.numplayers is a process-wide setting: og::ui::is_spectator_mode()
// is numplayers == 0, and viewscreen::process_input() RETURNS out of the
// spectator branch before it ever reaches the sim, so a zero left behind here
// silently disarms every later input test in the binary. SaveData::reset()
// does not restore it (the `//numplayers = 1;` line in save_data.cpp is
// commented out on purpose), so a test that seats nobody restores it itself.
struct PlayerCountGuard
{
    SaveData& save;
    unsigned char saved;

    explicit PlayerCountGuard(SaveData& s) : save(s), saved(s.numplayers) {}
    ~PlayerCountGuard() { save.numplayers = saved; }
};

} // namespace


static void cleanup_picker_state()
{
    for (int i = 0; i < 5; i++) {
        pks().backdrops[static_cast<std::size_t>(i)].reset();
        pks().backpics[i].free();
    }
    clear_allbuttons();
    og::runtime::current_session->localbuttons_ = nullptr;
    pks().main_columns_pix.reset();
    pks().main_columns_data.free();
    pks().main_title_logo_pix.reset();
    pks().main_title_logo_data.free();
}

static bool interact_match(
    const std::string& id,
    const std::function<bool(const Interactable&)>& predicate)
{
    const auto interactables = get_interactables();
    for (const auto& item : interactables) {
        if (item.id == id && !item.hidden && predicate(item)) {
            const int game_x = item.x + item.width / 2;
            const int game_y = item.y + item.height / 2;
            // UI-canvas-pinned map — raw viewport_*/320 math ignores the
            // aspect-fit letterbox and mismaps in non-16:10 windows (the
            // seed-23 og_test_menu_ui wedge class; see test_interact.h).
            const auto [mapped_x, mapped_y] =
                ui_canvas_to_window(static_cast<float>(game_x),
                                    static_cast<float>(game_y));
            const int win_x = static_cast<int>(mapped_x);
            const int win_y = static_cast<int>(mapped_y);
            fprintf(stderr, "  [interact] clicking matched '%s' at game(%d,%d) win(%d,%d)\n",
                    id.c_str(), game_x, game_y, win_x, win_y);
            inject_click(win_x, win_y);
            return true;
        }
    }
    fprintf(stderr, "  [interact] WARNING: matched '%s' not found\n", id.c_str());
    return false;
}

static bool interact_silent(const std::string& id)
{
    const auto interactables = get_interactables();
    for (const auto& item : interactables) {
        if (item.id == id && !item.hidden) {
            const int game_x = item.x + item.width / 2;
            const int game_y = item.y + item.height / 2;
            // UI-canvas-pinned map (see interact_match above).
            const auto [mapped_x, mapped_y] =
                ui_canvas_to_window(static_cast<float>(game_x),
                                    static_cast<float>(game_y));
            inject_click(static_cast<int>(mapped_x),
                         static_cast<int>(mapped_y));
            return true;
        }
    }
    return false;
}

static bool has_interactable_match(
    const std::string& id,
    const std::function<bool(const Interactable&)>& predicate)
{
    const auto interactables = get_interactables();
    for (const auto& item : interactables) {
        if (item.id == id && !item.hidden && predicate(item))
            return true;
    }
    return false;
}

static bool unwind_to_main_menu(int timeout_ms = 7000)
{
    int elapsed = 0;
    const int poll_interval = 100;
    while (elapsed < timeout_ms) {
        if (has_interactable("continue_game"))
            return true;
        if (!interact_silent("back"))
            inject_key_press(SDLK_ESCAPE, 10);
        SDL_Delay(poll_interval);
        elapsed += poll_interval;
    }
    return has_interactable("continue_game");
}

// §2.5 base camp: the roster IS the default view — wait for a roster row
// pair plus the command strip (GO/BACK at y=178).
static bool wait_for_base_camp_roster(int timeout_ms = 6000)
{
    const auto is_strip_button = [](const Interactable& item) { return item.y >= 160; };
    int elapsed = 0;
    const int poll_interval = 50;
    while (elapsed < timeout_ms) {
        if (has_interactable("roster_dep_0")
            && has_interactable("roster_row_0")
            && has_interactable_match("go", is_strip_button)
            && has_interactable_match("back", is_strip_button))
            return true;

        SDL_Delay(poll_interval);
        elapsed += poll_interval;
    }

    fprintf(stderr, "  [interact] TIMEOUT waiting for the base-camp roster (%d ms)\n", timeout_ms);
    return false;
}

static bool start_game_from_view_menu(
    int epoch_before,
    int timeout_ms,
    const std::function<bool(const Interactable&)>& is_view_menu_go)
{
    // Start from a menu-thread-acknowledged pointer baseline, then send GO
    // exactly once. Repeating the click on a wall-clock cadence can enqueue a
    // storm while synchronous save/stage work is still handling the original
    // press, preventing the menu from ever completing its handoff under load.
    if (!run_on_main_thread([] { reset_mouse_click_tracking(); }) ||
        !interact_match("go", is_view_menu_go)) {
        return false;
    }

    int elapsed = 0;
    const int poll_interval = 50;
    while (elapsed < timeout_ms) {
        if (g_test_game_epoch.load(std::memory_order_acquire) > epoch_before)
            return true;

        SDL_Delay(poll_interval);
        elapsed += poll_interval;
    }

    return g_test_game_epoch.load(std::memory_order_acquire) > epoch_before;
}

static bool enter_team_menu_from_main_menu(int timeout_ms = 15000)
{
    if (!wait_for_interactable("continue_game", 5000))
        return false;

    if (!run_on_main_thread([] { reset_mouse_click_tracking(); }))
        return false;
    fprintf(stderr, "  [test] clicking continue_game\n");
    interact("continue_game");

    int elapsed = 0;
    while (elapsed < timeout_ms && !has_interactable("hire_troops")) {
        SDL_Delay(50);
        elapsed += 50;
    }
    return has_interactable("hire_troops");
}

// Test: Continue -> base camp roster (the default view, §2.5) -> Back
//
// Verifies:
//   1. The base camp opens straight onto the roster rows
//   2. The command strip has GO and BACK
//   3. Can navigate back cleanly

struct ViewState {
    bool started;
    bool finished;
    bool saw_view_menu;
    bool clicked_back;
};

static int view_team_injector(void* data)
{
    og::runtime::ensure_thread_session();
    ViewState* state = static_cast<ViewState*>(data);
    state->started = true;

    if (!enter_team_menu_from_main_menu(20000)) {
        unwind_to_main_menu();
        state->finished = true;
        return 0;
    }

    const auto is_strip_back = [](const Interactable& item) { return item.y >= 160; };
    if (wait_for_base_camp_roster(kViewMenuTransitionTimeoutMs)) {
        state->saw_view_menu = true;
        fprintf(stderr, "  [test] clicking back from the base camp\n");
        state->clicked_back = interact_match("back", is_strip_back);
    }

    // Always try to unwind so picker_main cannot deadlock on failed interactions.
    unwind_to_main_menu();

    state->finished = true;
    return 0;
}

TEST(ViewTeam, view_team) {
    trace_clear();

    // Set up a team so view has something to show
    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;

    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    // Give the team strong stats so the launched game finishes quickly.
    soldier->strength = soldier->dexterity = soldier->constitution = soldier->intelligence = soldier->armor = 200;
    archer->strength = archer->dexterity = archer->constitution = archer->intelligence = archer->armor = 200;
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_list[1] = std::move(archer);
    og::runtime::current_session->myscreen_->save_data.team_size = 2;

    og::runtime::current_session->myscreen_->save_data.save("save0");

    ViewState state = { false, false, false, false };
    SDL_Thread* thread = SDL_CreateThread(view_team_injector, "view_test", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    g_picker_mainmenu_calls = 0;
    g_picker_max_mainmenu_calls = 1;

    picker_main(0, nullptr);

    int thread_result;
    SDL_WaitThread(thread, &thread_result);

    cleanup_picker_state();
    g_picker_max_mainmenu_calls = 0;

    ASSERT_TRUE(state.finished) << "injector thread should have completed";
    ASSERT_TRUE(state.saw_view_menu)
        << "CONTINUE must open the base-camp roster (roster rows + GO/BACK strip)";
    ASSERT_TRUE(state.clicked_back)
        << "the base camp's command strip must offer a BACK control to click";
    // The base camp really ran its entry composition (create_team_menu's
    // zone fetch), so the roster the injector saw was this screen's, not a
    // stale button table left behind by an earlier screen.
    ASSERT_TRUE(trace_contains("zone", "entry_fetch"))
        << "CONTINUE must enter the base-camp screen, not merely redraw";
    // NOTE: with g_picker_max_mainmenu_calls == 1 the main menu does NOT
    // reappear after the back-out (picker_main leaves for good), so the
    // main-menu door cannot be this test's BACK oracle. The
    // CONTINUE -> BACK -> main menu round trip is pinned by
    // BackToMainmenu.continue_then_back_returns_to_mainmenu, which runs the
    // loop twice on purpose.
}


struct ViewTeamGoState {
    bool started;
    bool finished;
    bool saw_view_menu;
    bool game_started;
    bool game_finished;
    float original_speed;
};

static int view_team_go_injector(void* data)
{
    og::runtime::ensure_thread_session();
    ViewTeamGoState* state = static_cast<ViewTeamGoState*>(data);
    state->started = true;

    if (!enter_team_menu_from_main_menu(20000)) {
        unwind_to_main_menu();
        state->finished = true;
        return 0;
    }

    const auto is_view_menu_go = [](const Interactable& item) { return item.y >= 160; };
    if (!wait_for_base_camp_roster(kViewMenuTransitionTimeoutMs)) {
        unwind_to_main_menu();
        state->finished = true;
        return 0;
    }
    state->saw_view_menu = true;
    SDL_Delay(100);

    g_test_remove_exits = true;
    og::sim::g_test_level_tick_limit_override = 15;
    set_game_speed(0.0f);

    const int epoch_before = g_test_game_epoch.load(std::memory_order_acquire);
    state->game_started = start_game_from_view_menu(
        epoch_before, kGameStartTimeoutMs, is_view_menu_go);

    int waited_ms = 0;
    const int poll_ms = 50;
    while (g_test_in_game.load(std::memory_order_acquire)
           && waited_ms < kGameFinishTimeoutMs) {
        SDL_Delay(poll_ms);
        waited_ms += poll_ms;
    }
    state->game_finished = !g_test_in_game.load(std::memory_order_acquire);

    set_game_speed(state->original_speed);
    g_test_remove_exits = false;
    og::sim::g_test_level_tick_limit_override = 0;

    unwind_to_main_menu(9000);

    state->finished = true;
    return 0;
}

TEST(ViewTeam, go_starts_level) {
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;

    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    soldier->strength = soldier->dexterity = soldier->constitution = soldier->intelligence = soldier->armor = 200;
    archer->strength = archer->dexterity = archer->constitution = archer->intelligence = archer->armor = 200;
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_list[1] = std::move(archer);
    og::runtime::current_session->myscreen_->save_data.team_size = 2;
    og::runtime::current_session->myscreen_->save_data.save("save0");

    ViewTeamGoState state = { false, false, false, false, false, og::runtime::current_session->g_game_speed_factor_ };
    SDL_Thread* thread = SDL_CreateThread(view_team_go_injector, "view_team_go", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    g_picker_mainmenu_calls = 0;
    g_picker_max_mainmenu_calls = 1;

    picker_main(0, nullptr);

    int thread_result;
    SDL_WaitThread(thread, &thread_result);

    cleanup_picker_state();
    g_picker_max_mainmenu_calls = 0;

    ASSERT_TRUE(state.finished) << "injector thread should have completed";
    ASSERT_TRUE(state.saw_view_menu) << "should have entered the view team menu";
    ASSERT_TRUE(state.game_started) << "GO from view team should start the game";
    ASSERT_TRUE(state.game_finished) << "started game should return to picker";
}


// ---------------------------------------------------------------------------
// The base-camp injectors' escape hatch.
//
// A pushed key event is NOT a keystate: inject_key_down builds an SDL_Event
// and SDL_PushEvent()s it, which never runs SDL_SendKeyboardKey, so SDL's
// keyboard state array — the array og::runtime::current_session->keystates_
// points at, assigned once from SDL_GetKeyboardState() — does not move. The
// menu engine's BACK control is a hotkey (KEYSTATE_ESCAPE) and the only two
// things that fire it, leftmouse() and vbutton::leftclick(), both read that
// array. run_menu_screen has no other Escape path. So a pushed Escape can
// never close an engine menu screen, and an injector that bails out with one
// leaves its body spinning until the CTest timeout kills the whole binary.
//
// Clicking the visible BACK control is the affordance the engine actually
// listens to. A timed-out injector can be one screen deep inside another (the
// TRAIN screen opened from the base camp), so the hatch keeps clicking while
// the engine still offers a BACK; the raw-key push stays as the fallback for
// the legacy loops that read raw_key_ (dialogs, the networking menu), where it
// does work.
// ---------------------------------------------------------------------------
static bool cancel_menu_screen(int timeout_ms = 2000)
{
    bool clicked = false;
    const Uint64 deadline = SDL_GetTicks() + static_cast<Uint64>(timeout_ms);
    // At most three: the deepest nesting a base-camp injector can be caught in
    // is base camp -> train/scenario screen -> modal, and once the body has
    // returned allbuttons_ still holds the last screen's BACK, so an unbounded
    // loop would keep clicking into nothing until the deadline.
    for (int level = 0; level < 3; ++level) {
        if (SDL_GetTicks() >= deadline || !has_interactable("back"))
            break;
        if (!interact("back"))
            break;
        clicked = true;
        SDL_Delay(150);
    }
    if (!clicked)
        inject_key_press(SDLK_ESCAPE, 10);
    return clicked;
}

// §2.5 flow 4 via the §9.11 row-body affordance: tapping a roster row's
// visible NAME (inside the name/class/level body — the TRAIN column is
// deleted) opens the train screen seeded ON THAT CHARACTER (no more
// enter-then-cycle), and
// backing out returns to the base camp with the roster intact.
struct BaseCampRowTrainState {
    bool finished;
    bool saw_train_menu;
    int seeded_slot;
};

static int base_camp_row_train_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampRowTrainState*>(data);

    if (!wait_for_interactable("roster_row_1", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(750);  // entry settle (fades are instant under TESTING)
    // Tap the rendered name itself, not the center of the wide row hit zone.
    // Round 6 places NAME at x=88; row 1 remains y=59..68.
    const auto [mapped_x, mapped_y] =
        ui_canvas_to_window(90.0f, 64.0f);
    inject_click(static_cast<int>(mapped_x), static_cast<int>(mapped_y), 100);

    if (!wait_for_interactable("inc_str", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    state->saw_train_menu = true;
    if (pks().train_session != nullptr)
        state->seeded_slot = pks().train_session->current_slot();

    SDL_Delay(300);
    interact("back");  // exit the train screen back to the base camp

    if (!wait_for_interactable("roster_dep_0", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(300);
    interact("back");  // exit the base camp

    state->finished = true;
    return 0;
}

TEST(ViewTeam, base_camp_name_tap_opens_train_seeded_on_that_character)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign =
        "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;

    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    soldier->name = "FRONT";
    archer->name = "SECOND";
    og::runtime::current_session->myscreen_->save_data.team_list[0] =
        std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_list[1] =
        std::move(archer);
    og::runtime::current_session->myscreen_->save_data.team_size = 2;
    og::runtime::current_session->myscreen_->save_data.save("save0");

    BaseCampRowTrainState state = { false, false, -1 };
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_row_train_injector, "base_camp_row_train", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "injector thread should have completed";
    ASSERT_TRUE(state.saw_train_menu)
        << "tapping a roster name should open the train screen";
    EXPECT_EQ(1, state.seeded_slot)
        << "row 1's body must seed the session on team_list slot 1 (§9.11)";
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";
}

// The visible TEAM-color square is an independent column before NAME.
// Coordinate-level coverage keeps it from regressing into the train zone.
struct BaseCampTeamChipTapState {
    bool finished = false;
    bool saw_team_change = false;
    // Set by the MAIN thread once create_team_menu has returned; the escape
    // tail presses its way out until then.
    std::atomic<bool> test_finished{false};
};

// The tap's own consumption oracle: the team the chip WRITES, read on the
// menu thread. A press the chip consumed moves team_list[0] 0 -> 1; a second
// consumed press would move it on to 2, so the ladder below re-taps only
// after this read still says 0 (the toggle-safety rule).
static bool base_camp_slot0_team_is(int want, int wait_ms)
{
    const Uint64 started_at = SDL_GetTicks();
    for (;;) {
        int team = -1;
        const bool read = run_on_main_thread([&team] {
            const SaveData& save =
                og::runtime::current_session->myscreen_->save_data;
            team = save.team_list[0] != nullptr ? save.team_list[0]->teamnum
                                                : -1;
        });
        if (read && team == want)
            return true;
        if (SDL_GetTicks() - started_at >= static_cast<Uint64>(wait_ms))
            return false;
        SDL_Delay(50);
    }
}

static int base_camp_team_chip_tap_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampTeamChipTapState*>(data);
    // Every give-up walks Base Camp out through BACK (kPickerEscapeDoors), so
    // create_team_menu always returns and the main thread always joins.
    const auto escape = [state](int leg, const char* why) {
        return escape_to_the_main_thread(state->test_finished, leg, why);
    };

    if (!wait_for_interactable("roster_team_0", 10000) ||
        !wait_for_menu_frames(2))
        return escape(1, "Base Camp never composed its roster TEAM chip");

    // The chip is a coordinate on the roster band, not a button of its own,
    // so the ladder is handed the press itself; the trace the chip emits as
    // it writes is the landing witness.
    const bool cycled = click_until_edge(
        [] {
            const auto [mapped_x, mapped_y] =
                ui_canvas_to_window(66.0f, 49.0f);
            inject_click(static_cast<int>(mapped_x),
                         static_cast<int>(mapped_y), 100);
        },
        "roster TEAM chip (66,49)",
        [](int wait_ms) { return base_camp_slot0_team_is(1, wait_ms); },
        "team slot=0 team=1", 3, 2500, "basecamp");
    if (!cycled)
        return escape(2, "the TEAM chip tap never moved slot 0's team to 1");
    state->saw_team_change = true;

    // The exit is the tail's own: BACK while Base Camp is up, watched until
    // it goes, re-pressed only if it did not. A ladder here would spend its
    // acknowledge posts on a main thread that has already left the menu.
    state->finished = true;
    return escape(0, "");
}

TEST(ViewTeam, base_camp_color_tap_cycles_team_without_opening_train)
{
    trace_clear();
    og::data::set_active_company_slot("save0");

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    soldier->name = "COLOR TAP";
    soldier->teamnum = 0;
    save.team_list[0] = std::move(soldier);
    save.team_size = 1;
    save.save("save0");

    BaseCampTeamChipTapState state;
    g_escape_tail_drops.store(0);
    g_escape_tail_presses.store(0);
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_team_chip_tap_injector, "base_camp_team_chip", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);

    state.test_finished.store(true);
    int thread_result = -1;
    SDL_WaitThread(thread, &thread_result);
    escape_tail_join_hygiene();
    cleanup_picker_state();

    EXPECT_EQ(0, thread_result)
        << "the injector gave up at leg " << thread_result
        << " (1=Base Camp composed, 2=TEAM chip tap consumed)";
    ASSERT_TRUE(state.finished) << "team-chip injector should complete";
    ASSERT_TRUE(state.saw_team_change)
        << "tapping the team color should advance that character's team";
    EXPECT_TRUE(trace_contains("basecamp", "team slot=0 team=1"));
    EXPECT_FALSE(trace_contains("basecamp", "train slot="));
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";
}

// §9.14: the rendered solo SCEN status line is itself a click target for
// the Scenario menu. Use an ink coordinate rather than interact(id), so the
// test pins the player-facing affordance and not merely its hidden geometry.
struct BaseCampScenarioLineState {
    bool finished;
    bool saw_scenario_menu;
};

static int base_camp_scenario_line_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampScenarioLineState*>(data);

    if (!wait_for_interactable("scenario_line", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(750);  // entry settle (fades are instant under TESTING)
    const auto [mapped_x, mapped_y] =
        ui_canvas_to_window(30.0f, 19.0f);
    inject_click(static_cast<int>(mapped_x), static_cast<int>(mapped_y), 100);

    if (!wait_for_interactable("set_level", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    state->saw_scenario_menu = true;
    SDL_Delay(300);
    interact("back");  // Scenario menu -> Base Camp

    if (!wait_for_interactable("scenario_line", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(300);
    interact("back");  // Base Camp -> main menu caller
    state->finished = true;
    return 0;
}

TEST(ViewTeam, base_camp_scenario_line_tap_opens_scenario_menu)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    soldier->name = "SCOUT";
    save.team_list[0] = std::move(soldier);
    save.team_size = 1;

    BaseCampScenarioLineState state = {false, false};
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_scenario_line_injector, "base_camp_scenario_line", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "scenario-line injector should complete";
    ASSERT_TRUE(state.saw_scenario_menu)
        << "tapping the visible SCEN line should open the Scenario menu";
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";
}

struct DirectMenuClickState {
    bool finished;
    bool clicked_target;
    const char* target_id;
    int min_y;
    std::atomic<bool>* menu_done;
};

static int direct_menu_click_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<DirectMenuClickState*>(data);

    int elapsed = 0;
    const int poll_interval = 50;
    int esc_cooldown_ms = 0;
    int click_cooldown_ms = 0;

    while (!state->menu_done->load(std::memory_order_acquire)) {
        if (click_cooldown_ms <= 0) {
            auto interactables = get_interactables();
            for (const auto& item : interactables) {
                if (item.id == state->target_id && !item.hidden && item.y >= state->min_y) {
                    const int game_x = item.x + item.width / 2;
                    const int game_y = item.y + item.height / 2;
                    // UI-canvas-pinned map (see interact_match above).
                    const auto [mapped_x, mapped_y] =
                        ui_canvas_to_window(static_cast<float>(game_x),
                                            static_cast<float>(game_y));
                    const int win_x = static_cast<int>(mapped_x);
                    const int win_y = static_cast<int>(mapped_y);
                    inject_click(win_x, win_y);
                    state->clicked_target = true;
                    click_cooldown_ms = 200;
                    break;
                }
            }
        }

        // Safety valve: if we still haven't found the target button after a few
        // seconds, keep nudging ESC until the menu loop unwinds.
        if (elapsed >= 5000 && esc_cooldown_ms <= 0) {
            inject_key_press(SDLK_ESCAPE, 10);
            esc_cooldown_ms = 200;
        }

        SDL_Delay(poll_interval);
        elapsed += poll_interval;
        if (click_cooldown_ms > 0)
            click_cooldown_ms -= poll_interval;
        if (esc_cooldown_ms > 0)
            esc_cooldown_ms -= poll_interval;
    }

    state->finished = true;
    return 0;
}

struct DirectMenuVisibilityState {
    bool finished;
    bool saw_menu;
    bool go_visible;
    bool set_level_visible;
    bool set_campaign_visible;
    bool scenario_visible;
    int min_y;
    std::atomic<bool>* menu_done;
    // Ids the entry gate pass must have hidden before the snapshot counts as
    // settled. run_menu_screen publishes the live buttons with the static
    // table's visibility FIRST (init_buttons) and only then runs the pre-loop
    // apply_row_states/rewire pass that hides host-gated rows, so an injector
    // sampling on first sight of 'back' can capture that pre-sync state (the
    // ASan create_scenario_menu visibility failure). Empty = capture on
    // sight, for screens whose settled state equals the static table.
    std::vector<const char*> settle_hidden;
};

static int direct_menu_visibility_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<DirectMenuVisibilityState*>(data);

    const auto in_menu_band = [state](const Interactable& item) {
        return item.y >= state->min_y;
    };

    // Bounded settle window: a genuine product regression (host-only rows
    // never hidden) runs the deadline out, captures the bad snapshot, and
    // still clicks BACK so the menu exits and the assertions report it —
    // never a wedge, never a masked failure.
    const Uint64 settle_deadline = SDL_GetTicks() + 5000;

    while (!state->menu_done->load(std::memory_order_acquire)) {
        const auto interactables = get_interactables();
        const auto visible = [&](const char* id) {
            return std::any_of(
                interactables.begin(),
                interactables.end(),
                [id, &in_menu_band](const Interactable& item) {
                    return item.id == id && !item.hidden && in_menu_band(item);
                });
        };

        if (visible("back")) {
            const bool pre_sync = std::any_of(
                state->settle_hidden.begin(),
                state->settle_hidden.end(),
                visible);
            if (pre_sync && SDL_GetTicks() < settle_deadline) {
                SDL_Delay(5);
                continue;
            }
            state->saw_menu = true;
            state->go_visible = visible("go");
            state->set_level_visible = visible("set_level");
            state->set_campaign_visible = visible("set_campaign");
            state->scenario_visible = visible("scenario");
            interact_match("back", in_menu_band);
            break;
        }

        SDL_Delay(50);
    }

    state->finished = true;
    return 0;
}

TEST(ViewTeam, create_team_menu_direct_back)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_size = 1;

    std::atomic<bool> menu_done{false};
    DirectMenuClickState state = { false, false, "back", 100, &menu_done };
    SDL_Thread* thread = SDL_CreateThread(direct_menu_click_injector, "direct_team_back", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create direct team-menu injector thread";

    const Sint32 ret = create_team_menu(0);
    menu_done.store(true, std::memory_order_release);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "direct team-menu injector should complete";
    ASSERT_TRUE(state.clicked_target) << "direct team-menu injector should click back";
    ASSERT_TRUE(ret & 1) << "create_team_menu(back) should propagate EXIT";
}

TEST(ViewTeam, create_team_menu_remote_start_exits_as_start_game)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_size = 1;

    AutoStartPickerLobbyClient client;
    ActivePickerLobbyClientGuard guard(&client);
    g_start_game_requested = false;
    pks().selected_menu_item = nullptr;

    const Sint32 ret = create_team_menu(0);
    const og::ui::PickerMenuItem* const selected = pks().selected_menu_item;
    cleanup_picker_state();

    EXPECT_GT(client.poll_calls, 0);
    ASSERT_TRUE(ret & 1);
    ASSERT_NE(nullptr, selected);
    EXPECT_EQ(og::ui::PickerMenuCommand::StartGame, selected->command);

    g_start_game_requested = false;
}

TEST(ViewTeam, create_team_menu_hides_host_only_controls_for_non_host_client)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_size = 1;

    HostVisibilityPickerLobbyClient client(false);
    ActivePickerLobbyClientGuard guard(&client);
    std::atomic<bool> menu_done{false};
    DirectMenuVisibilityState state{
        .finished = false,
        .saw_menu = false,
        .go_visible = false,
        .set_level_visible = false,
        .set_campaign_visible = false,
        .scenario_visible = false,
        .min_y = 100,
        .menu_done = &menu_done,
        .settle_hidden = {"go", "set_level", "set_campaign"},
    };
    SDL_Thread* thread =
        SDL_CreateThread(direct_menu_visibility_injector, "direct_team_visibility", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create team-menu visibility injector thread";

    const Sint32 ret = create_team_menu(0);
    menu_done.store(true, std::memory_order_release);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "team-menu visibility injector should complete";
    ASSERT_TRUE(state.saw_menu) << "team menu should become visible";
    EXPECT_FALSE(state.go_visible) << "GO is host-gated on team build";
    EXPECT_FALSE(state.set_level_visible)
        << "set_level lives in the SCENARIO subscreen now";
    EXPECT_FALSE(state.set_campaign_visible)
        << "set_campaign lives in the SCENARIO subscreen now";
    EXPECT_TRUE(state.scenario_visible)
        << "the SCENARIO entry stays visible for joiners";
    ASSERT_TRUE(ret & 1) << "create_team_menu(back) should propagate EXIT";
}

// The SCENARIO subscreen keeps SET CAMPAIGN / SET LEVEL host-only while
// VIEW LEVEL / PROGRESS stay visible; BACK returns MENU_REDRAW.
TEST(ViewTeam, create_scenario_menu_hides_host_only_controls_for_non_host_client)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_size = 1;

    HostVisibilityPickerLobbyClient client(false);
    ActivePickerLobbyClientGuard guard(&client);
    std::atomic<bool> menu_done{false};
    DirectMenuVisibilityState state{
        .finished = false,
        .saw_menu = false,
        .go_visible = false,
        .set_level_visible = false,
        .set_campaign_visible = false,
        .scenario_visible = false,
        .min_y = 0,
        .menu_done = &menu_done,
        .settle_hidden = {"set_level", "set_campaign"},
    };
    SDL_Thread* thread = SDL_CreateThread(
        direct_menu_visibility_injector, "direct_scenario_visibility", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create scenario visibility injector thread";

    const Sint32 ret = create_scenario_menu(0);
    menu_done.store(true, std::memory_order_release);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "scenario visibility injector should complete";
    ASSERT_TRUE(state.saw_menu) << "scenario menu should become visible";
    EXPECT_FALSE(state.set_level_visible)
        << "set_level is host-only inside the subscreen";
    EXPECT_FALSE(state.set_campaign_visible)
        << "set_campaign is host-only inside the subscreen";
    ASSERT_TRUE(ret & 2) << "create_scenario_menu(back) should return REDRAW";
}

// ... and the host keeps them: the same direct screen with host controls on.
TEST(ViewTeam, create_scenario_menu_shows_host_controls_for_host)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_size = 1;

    HostVisibilityPickerLobbyClient client(true);
    ActivePickerLobbyClientGuard guard(&client);
    std::atomic<bool> menu_done{false};
    DirectMenuVisibilityState state{
        .finished = false,
        .saw_menu = false,
        .go_visible = false,
        .set_level_visible = false,
        .set_campaign_visible = false,
        .scenario_visible = false,
        .min_y = 0,
        .menu_done = &menu_done,
        // Host keeps every row: the settled state equals the static table,
        // so there is nothing to wait out — capture on sight.
        .settle_hidden = {},
    };
    SDL_Thread* thread = SDL_CreateThread(
        direct_menu_visibility_injector, "direct_scenario_host", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create scenario host injector thread";

    const Sint32 ret = create_scenario_menu(0);
    menu_done.store(true, std::memory_order_release);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "scenario host injector should complete";
    ASSERT_TRUE(state.saw_menu) << "scenario menu should become visible";
    EXPECT_TRUE(state.set_level_visible)
        << "the host keeps SET LEVEL in the subscreen";
    EXPECT_TRUE(state.set_campaign_visible)
        << "the host keeps SET CAMPAIGN in the subscreen";
    ASSERT_TRUE(ret & 2) << "create_scenario_menu(back) should return REDRAW";
}

struct ViewTeamGoLevel17State {
    bool finished;
    bool saw_view_menu;
    bool game_started;
    bool game_finished;
    bool frame_progressed;
    float original_speed;
};

static int view_team_go_level17_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<ViewTeamGoLevel17State*>(data);

    if (!enter_team_menu_from_main_menu(20000)) {
        unwind_to_main_menu();
        state->finished = true;
        return 0;
    }

    const auto is_view_menu_go = [](const Interactable& item) { return item.y >= 160; };
    if (!wait_for_base_camp_roster(7000)) {
        unwind_to_main_menu();
        state->finished = true;
        return 0;
    }
    state->saw_view_menu = true;

    g_test_remove_exits = true;
    og::sim::g_test_level_tick_limit_override = 15;
    set_game_speed(0.0f);
    const int epoch_before = g_test_game_epoch.load(std::memory_order_acquire);
    state->game_started =
        start_game_from_view_menu(epoch_before, 10000, is_view_menu_go);

    int waited_ms = 0;
    int stable_polls = 0;
    const int poll_ms = 100;
    while (g_test_in_game.load(std::memory_order_acquire) && waited_ms < 90000) {
        SDL_Delay(poll_ms);
        waited_ms += poll_ms;
        const int frames_seen = g_test_game_frame_ticks.load(std::memory_order_acquire);
        if (frames_seen > 0) {
            state->frame_progressed = true;
            stable_polls = 0;
        } else {
            stable_polls++;
            if (stable_polls >= 100) {
                // No frame advance for 10s while still in game => likely stall.
                break;
            }
        }
    }
    if (g_test_game_frame_ticks.load(std::memory_order_acquire) > 0)
        state->frame_progressed = true;
    state->game_finished = !g_test_in_game.load(std::memory_order_acquire);

    set_game_speed(state->original_speed);
    g_test_remove_exits = false;
    og::sim::g_test_level_tick_limit_override = 0;

    unwind_to_main_menu(9000);

    state->finished = true;
    return 0;
}

TEST(ViewTeam, go_level17_no_hang)
{
    trace_clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 17;

    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    auto cleric = std::make_unique<guy>(FAMILY_CLERIC);
    auto mage = std::make_unique<guy>(FAMILY_MAGE);
    for (guy* g : {soldier.get(), archer.get(), cleric.get(), mage.get()}) {
        g->strength = g->dexterity = g->constitution = g->intelligence = g->armor = 200;
        g->level = 20;
    }

    og::runtime::current_session->myscreen_->save_data.team_list[0] = std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_list[1] = std::move(archer);
    og::runtime::current_session->myscreen_->save_data.team_list[2] = std::move(cleric);
    og::runtime::current_session->myscreen_->save_data.team_list[3] = std::move(mage);
    og::runtime::current_session->myscreen_->save_data.team_size = 4;
    og::runtime::current_session->myscreen_->save_data.save("save0");

    ViewTeamGoLevel17State state{};
    state.original_speed = og::runtime::current_session->g_game_speed_factor_;
    SDL_Thread* thread = SDL_CreateThread(view_team_go_level17_injector, "view_team_go_lv17", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create level17 injector thread";

    g_picker_mainmenu_calls = 0;
    g_picker_max_mainmenu_calls = 1;
    picker_main(0, nullptr);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);

    cleanup_picker_state();
    g_picker_max_mainmenu_calls = 0;

    ASSERT_TRUE(state.finished) << "injector thread should complete";
    ASSERT_TRUE(state.saw_view_menu) << "should enter view team menu";
    ASSERT_TRUE(state.game_started) << "GO should start level 17";
    ASSERT_TRUE(state.frame_progressed) << "level 17 should advance frames";
    ASSERT_TRUE(state.game_finished) << "level 17 should return to picker (no hang)";
}

// ---------------------------------------------------------------------------
// §3.3 positional-index refresh after a WIN: update_guys' fold drops the
// dead and REORDERS the roster (survivors first, held-back appended), so the
// base-camp screen state must re-derive its display rows and a click
// captured against the pre-fold layout must be guarded, never dereference a
// vacated slot. This drives the SCREEN-level state (BaseCampScreenState +
// the spec's on_spec_row dispatch) directly; the pure reorder itself is
// pinned in test_picker_common.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_win_fold_rederives_rows_and_guards_stale_clicks)
{
    trace_clear();

    // The deploy dispatch below runs the base-camp mutation tail, which
    // lazily creates the local lobby client outside picker_main — pair it
    // with a shutdown or later picker loops read a stale roster cache (the
    // documented promote-wedge class).
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;

    // 13 members so a second page exists (8 rows/page, §9.14); M03 is
    // held back.
    for (int i = 0; i < 13; ++i) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = std::format("M{:02}", i);
        save.team_list[static_cast<std::size_t>(i)] = std::move(member);
    }
    save.team_list[3]->deployed = false;
    save.team_size = 13;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(13u, state.slots.size());
    ASSERT_EQ(2, state.page.page_count());
    ASSERT_TRUE(state.page.step(1)) << "page 2 should be reachable";
    ASSERT_EQ(8, state.page.first_index());

    // The win fold: only one deployed member survived; every other deployed
    // member died. Pass 2 appends the held-back M03 behind the survivor.
    {
        std::list<std::unique_ptr<walker>> oblist;
        auto survivor = std::make_unique<walker>();
        auto survivor_guy = std::make_unique<guy>(FAMILY_SOLDIER);
        survivor_guy->name = "SURVIVOR";
        survivor->set_dead(0);
        survivor->set_owned_myguy(std::move(survivor_guy));
        oblist.push_back(std::move(survivor));
        save.update_guys(walkers_of(oblist));
    }
    ASSERT_EQ(2, static_cast<int>(save.team_size));

    // Stale window: the fold landed this frame; a click captured against
    // the OLD page-2 layout dispatches before the frame tick refreshes.
    // Both the deploy toggle and the §9.11 row-body train zone must no-op
    // (the vacated slot guard), never crash or open a session on a
    // dangling slot.
    const og::ui::MenuScreenHost& host =
        og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild);
    ASSERT_EQ(og::ui::MenuScreenHost::Kind::Engine, host.kind);
    ASSERT_NE(nullptr, host.spec);
    const og::ui::MenuScreenSpec& spec = *host.spec;
    ASSERT_NE(nullptr, spec.on_spec_row);
    EXPECT_EQ(0, spec.on_spec_row(0, &state))
        << "stale deploy click on a vacated slot must be guarded";
    EXPECT_EQ(0, spec.on_spec_row(kBaseCampRowBodyBase + 0, &state))
        << "stale row-body click on a vacated slot must be guarded";
    EXPECT_FALSE(trace_contains("basecamp", "train slot="))
        << "a stale row-body click must not seed a session";

    // §3.3: the refresh re-derives the rows and clamps the page window.
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(2u, state.slots.size());
    EXPECT_EQ(1, state.page.page_count());
    EXPECT_EQ(0, state.page.page);
    EXPECT_TRUE(state.slots[0].owned && state.slots[1].owned)
        << "solo display rows are all owned";
    EXPECT_EQ("SURVIVOR", save.team_list[static_cast<std::size_t>(state.slots[0].save_slot)]->name)
        << "pass 1 seats the survivor first";
    EXPECT_EQ("M03", save.team_list[static_cast<std::size_t>(state.slots[1].save_slot)]->name)
        << "pass 2 appends the held-back member";
    EXPECT_FALSE(save.team_list[static_cast<std::size_t>(state.slots[1].save_slot)]->deployed)
        << "the held-back flag survives the fold";

    // A fresh click maps to the CURRENT occupant: row 1 toggles M03 back on.
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(save.team_list[static_cast<std::size_t>(state.slots[1].save_slot)]->deployed);
    EXPECT_TRUE(trace_contains("basecamp", "deploy slot=1 on"))
        << "the post-refresh toggle should hit the re-derived slot";
}

// ---------------------------------------------------------------------------
// §2.0 U6: roster-row tap debounce. A second ACCEPTED deploy toggle of the
// SAME display row within 250 ms is silently ignored (a touch mistap
// double-toggle would be a spurious §4.3 MP ready-clear); a different row
// is never debounced, and the window expires (the test rewinds the public
// stamp instead of sleeping).
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_deploy_toggle_debounces_same_row_taps)
{
    trace_clear();
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    for (int i = 0; i < 2; ++i) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = std::format("TAP{:02}", i);
        save.team_list[static_cast<std::size_t>(i)] = std::move(member);
    }
    save.team_size = 2;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(2u, state.slots.size());

    const og::ui::MenuScreenHost& host =
        og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild);
    ASSERT_EQ(og::ui::MenuScreenHost::Kind::Engine, host.kind);
    const og::ui::MenuScreenSpec& spec = *host.spec;
    ASSERT_NE(nullptr, spec.on_spec_row);

    // First tap toggles row 1 off and stamps the debounce state.
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy slot=1 off"));
    EXPECT_FALSE(save.team_list[1]->deployed);

    // Immediate second tap of the SAME row: silently ignored (U6).
    EXPECT_GE(state.last_deploy_toggle_ms, 0)
        << "an accepted toggle must stamp the debounce clock";
    // The debounce is real wall clock (steady_clock, 250 ms). Re-stamping to
    // now keeps "the second tap lands inside the window" a property of the
    // test rather than of the scheduler — a loaded machine can otherwise put
    // more than 250 ms between these two calls and the mistap sails through.
    state.last_deploy_toggle_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy_debounced slot=1"))
        << "the mistap must be traced as debounced";
    EXPECT_FALSE(trace_contains("basecamp", "deploy slot=1"))
        << "the mistap must not re-toggle";
    EXPECT_FALSE(save.team_list[1]->deployed)
        << "a double-tap within 250 ms must not flip the flag back";

    // Rewinding the stamp past the window re-arms the same row.
    state.last_deploy_toggle_ms -= 251;
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy slot=1 on"));
    EXPECT_TRUE(save.team_list[1]->deployed);

    // A DIFFERENT row right afterwards is never debounced.
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(0, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy slot=0 off"));
    EXPECT_FALSE(save.team_list[0]->deployed);

    save.reset();
}

// ---------------------------------------------------------------------------
// §3.8 hook inventory row "team cycle": cycling a character's team mutates
// the persisted roster (teamnum), so it runs the shared mutation tail — the
// new team round-trips from the active company file with no manual save.
// The Base Camp exposes that mutation directly on each rendered team color
// chip. Its MenuSpecRow ordinal must target the visible character, cycle the
// team, and run the shared autosave tail without opening TRAIN.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_team_chip_cycles_and_autosaves_solo_team_change)
{
    trace_clear();
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;
    og::data::set_active_company_slot("save0");

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    auto member = std::make_unique<guy>(FAMILY_SOLDIER);
    member->name = "CHIPPER";
    member->teamnum = 0;
    save.team_list[0] = std::move(member);
    save.team_size = 1;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;

    ASSERT_EQ(MENU_OK,
              spec.on_spec_row(kBaseCampTeamChipBase, &state));
    ASSERT_TRUE(save.team_list[0] != nullptr);
    EXPECT_EQ(1, static_cast<int>(save.team_list[0]->teamnum));
    EXPECT_TRUE(trace_contains("basecamp", "team slot=0 team=1"));
    EXPECT_FALSE(trace_contains("basecamp", "train slot="));

    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    ASSERT_TRUE(reloaded.team_list[0] != nullptr);
    EXPECT_EQ(1, static_cast<int>(reloaded.team_list[0]->teamnum));

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// A team click must mutate only the selected guy's teamnum. The local lobby
// echo addresses characters by their private save slot; compacting the one
// newly active team ahead of the preserved slots used to rotate the roster
// when a middle row changed teams.
TEST(ViewTeam, base_camp_team_chip_keeps_private_roster_order)
{
    trace_clear();
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;
    picker_lobby_shutdown();
    og::data::set_active_company_slot("save0");

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    constexpr std::array<std::string_view, 4> names = {
        "ALPHA", "BRAVO", "CHARLIE", "DELTA"};
    for (int slot = 0; slot < static_cast<int>(names.size()); ++slot) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = names[static_cast<std::size_t>(slot)];
        member->teamnum = 0;
        save.team_list[static_cast<std::size_t>(slot)] = std::move(member);
    }
    save.team_size = static_cast<unsigned char>(names.size());

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;

    ASSERT_EQ(MENU_OK,
              spec.on_spec_row(kBaseCampTeamChipBase + 2, &state));
    for (int slot = 0; slot < static_cast<int>(names.size()); ++slot) {
        ASSERT_NE(nullptr, save.team_list[static_cast<std::size_t>(slot)]) << "slot " << slot;
        EXPECT_EQ(names[static_cast<std::size_t>(slot)],
                  save.team_list[static_cast<std::size_t>(slot)]->name)
            << "a team click must not reorder private save slots";
        EXPECT_EQ(slot == 2 ? 1 : 0,
                  static_cast<int>(save.team_list[static_cast<std::size_t>(slot)]->teamnum));
    }

    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(names.size(), state.slots.size());
    for (int row = 0; row < static_cast<int>(names.size()); ++row)
        EXPECT_EQ(row, state.slots[static_cast<std::size_t>(row)].save_slot);

    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    for (int slot = 0; slot < static_cast<int>(names.size()); ++slot) {
        ASSERT_NE(nullptr, reloaded.team_list[static_cast<std::size_t>(slot)]);
        EXPECT_EQ(names[static_cast<std::size_t>(slot)],
                  reloaded.team_list[static_cast<std::size_t>(slot)]->name);
    }

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

TEST(ViewTeam, base_camp_move_up_pages_and_autosaves_roster_order)
{
    trace_clear();
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;
    picker_lobby_shutdown();
    og::data::set_active_company_slot("save0");

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    for (int slot = 0; slot < 9; ++slot) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = std::format("MEMBER{:02}", slot);
        save.team_list[static_cast<std::size_t>(slot)] = std::move(member);
    }
    save.team_size = 9;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.on_spec_row);

    button* buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    int highlighted = kBaseCampRowBodyBase;
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_TRUE(buttons[kBaseCampMoveUpBase].hidden)
        << "the first roster member has no predecessor";
    EXPECT_FALSE(buttons[kBaseCampMoveUpBase + 1].hidden);
    EXPECT_EQ(kBaseCampMoveUpBase + 1,
              buttons[kBaseCampRowBodyBase + 1].nav.right);

    ASSERT_EQ(MENU_OK,
              spec.on_spec_row(kBaseCampPageNextIndex, &state));
    ASSERT_EQ(1, state.page.page);
    buttons = picker_createmenu_buttons();
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_FALSE(buttons[kBaseCampMoveUpBase].hidden)
        << "page two's first row can move ahead of page one's last row";
    EXPECT_EQ(kBaseCampMoveUpBase,
              buttons[kBaseCampRowBodyBase].nav.right);

    ASSERT_EQ(MENU_OK, spec.on_spec_row(kBaseCampMoveUpBase, &state));
    ASSERT_NE(nullptr, save.team_list[7]);
    ASSERT_NE(nullptr, save.team_list[8]);
    EXPECT_EQ("MEMBER08", save.team_list[7]->name);
    EXPECT_EQ("MEMBER07", save.team_list[8]->name);
    EXPECT_TRUE(trace_contains("basecamp", "move_up slot=8 to=7"));

    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"))
        << "move-up must use the shared Base Camp mutation autosave";
    ASSERT_NE(nullptr, reloaded.team_list[7]);
    ASSERT_NE(nullptr, reloaded.team_list[8]);
    EXPECT_EQ("MEMBER08", reloaded.team_list[7]->name);
    EXPECT_EQ("MEMBER07", reloaded.team_list[8]->name);

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// Team chips retain the four gameplay ramps and overlay their one-based team
// number. Pin every glyph pixel so 1-4 cannot disappear into the colored face
// or regress to the shaded font treatment used elsewhere.
TEST(ViewTeam, base_camp_team_chips_draw_one_based_labels_for_all_teams)
{
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;
    picker_lobby_shutdown();

    screen* const output = og::runtime::current_session->myscreen_;
    SaveData& save = output->save_data;
    save.reset();
    save.current_campaign = "gladiator";
    for (int team = 0; team < static_cast<int>(SCORE_TEAM_COUNT); ++team) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = std::format("TEAM{}", team + 1);
        member->teamnum = static_cast<short>(team);
        save.team_list[static_cast<std::size_t>(team)] = std::move(member);
    }
    save.team_size = SCORE_TEAM_COUNT;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);
    spec.draw_background(&state);
    spec.draw_content(&state);

    text& font = output->text_normal;
    ASSERT_NE(nullptr, font.letters);
    ASSERT_TRUE(font.letters->valid());
    const std::size_t stride = static_cast<std::size_t>(font.sizex) *
                               static_cast<std::size_t>(font.sizey);
    constexpr std::array<int, SCORE_TEAM_COUNT> label_x = {65, 64, 64, 64};
    constexpr int first_label_y = 48;
    constexpr int row_pitch = 14;
    for (int team = 0; team < static_cast<int>(SCORE_TEAM_COUNT); ++team) {
        const unsigned char label = static_cast<unsigned char>('1' + team);
        const unsigned char* const glyph =
            font.letters->data.get() + static_cast<std::size_t>(label) * stride;
        const int team_color = team * 16 + 40;
        for (Sint32 row = 0; row < font.sizey; ++row) {
            for (Sint32 col = 0; col < font.sizex; ++col) {
                int actual = -1;
                output->get_pixel(label_x[static_cast<std::size_t>(team)] + col,
                                  first_label_y + row_pitch * team + row,
                                  &actual);
                const unsigned char source =
                    glyph[static_cast<std::size_t>(row * font.sizex + col)];
                EXPECT_EQ(source == 0 ? team_color : PURE_BLACK, actual)
                    << "team " << team + 1 << " chip pixel " << col << ","
                    << row;
            }
        }
    }

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// The seat rail is dense enough that the normal exterior keyboard-focus pulse
// can reach a neighboring card or pager, while an unconstrained interior pulse
// can cross the numbered chip at the selected card's right edge. Render the
// real Base Camp spec and sample a full pulse interval: every rail pixel
// outside card 2's chip-free label face must remain byte-identical.
TEST(ViewTeam, base_camp_seat_card_focus_preserves_neighbors_and_team_chip)
{
    struct ScreenStateGuard {
        ~ScreenStateGuard()
        {
            og::ui::install_base_camp_state_for_screen(nullptr);
            clear_allbuttons();
            pks().menu_nav_enabled = false;
            og::runtime::current_session->myscreen_->save_data.reset();
        }
    } guard;

    screen* const output = og::runtime::current_session->myscreen_;
    SaveData& save = output->save_data;
    save.reset();
    save.save_name = "IRON KETTLE BAND";
    save.current_campaign = "gladiator";

    og::ui::BaseCampScreenState state;
    state.page = og::ui::PageModel::make(0, kBaseCampRosterRowsPerPage);
    for (int index = 0; index < 5; ++index) {
        state.seats.push_back(og::sim::LobbyPlayer{
            .player_index = static_cast<std::uint8_t>(index),
            .name = std::format("net-{}", index),
            .company = index < 2 ? "IRON KETTLE BAND" : "RED LANTERN CREW",
            .team = static_cast<short>(index % SCORE_TEAM_COUNT),
            .character_slots = {},
            .ready = false,
            .is_host = index == 0,
        });
    }
    state.local_seat_indices = {0, 1};
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);

    button* const buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    init_buttons(buttons, count);
    int highlighted = kBaseCampSeatCardBase + 1;
    spec.nav.rewire(buttons, count, highlighted);
    ASSERT_EQ(kBaseCampSeatCardBase + 1, highlighted);
    // Two of this machine's seats and two ADD PLAYER placeholders: the three
    // remote seats are counted on the header line, never in the rail.
    for (int slot = 0; slot < kBaseCampSeatCardsPerPage; ++slot)
        ASSERT_FALSE(buttons[kBaseCampSeatCardBase + slot].hidden) << slot;

    constexpr int kCanvasWidth = 320;
    constexpr int kCanvasHeight = 200;
    // The whole rail, from the first slot on the panel's left edge to the
    // last on its right rail. The selected card's rect comes off the live
    // button so a re-gridded rail cannot silently aim this probe at a
    // gutter.
    constexpr int kRailLeft = 8;
    constexpr int kRailTop = 162;
    constexpr int kRailRight = 313;
    constexpr int kRailBottom = 176;
    constexpr int kRailWidth = kRailRight - kRailLeft + 1;
    constexpr int kRailHeight = kRailBottom - kRailTop + 1;
    const int kSelectedCardX = buttons[kBaseCampSeatCardBase + 1].x;
    const int kSelectedCardY = buttons[kBaseCampSeatCardBase + 1].y;
    const int kLabelFocusRight = kSelectedCardX + 59;
    const int kFocusBottom = kSelectedCardY + 10;
    const int kChipX = kSelectedCardX + 60;
    const int kChipY = kSelectedCardY + 1;
    constexpr int kChipSize = 8;

    const auto capture = [&]() {
        std::array<Uint32, kRailWidth * kRailHeight> frame{};
        for (int y = kRailTop; y <= kRailBottom; ++y) {
            for (int x = kRailLeft; x <= kRailRight; ++x) {
                Uint8 red = 0;
                Uint8 green = 0;
                Uint8 blue = 0;
                output->get_pixel(x, y, &red, &green, &blue);
                frame[static_cast<std::size_t>(
                    (y - kRailTop) * kRailWidth + x - kRailLeft)] =
                    (static_cast<Uint32>(red) << 16) |
                    (static_cast<Uint32>(green) << 8) |
                    static_cast<Uint32>(blue);
            }
        }
        return frame;
    };
    const auto render_without_focus = [&]() {
        output->fastbox(0, 0, kCanvasWidth, kCanvasHeight, PURE_BLACK);
        spec.draw_background(&state);
        draw_buttons(buttons, count);
        spec.draw_content(&state);
    };

    render_without_focus();
    const auto baseline = capture();
    bool focus_was_visible = false;
    for (int sample = 0; sample < 100; ++sample) {
        render_without_focus();
        pks().menu_nav_enabled = true;
        og::ui::picker_testing_draw_menu_highlight(
            spec, buttons, highlighted);
        const auto focused = capture();

        for (int y = kRailTop; y <= kRailBottom; ++y) {
            for (int x = kRailLeft; x <= kRailRight; ++x) {
                const std::size_t offset =
                    static_cast<std::size_t>(
                        (y - kRailTop) * kRailWidth + x - kRailLeft);
                const bool in_label_focus =
                    x >= kSelectedCardX && x <= kLabelFocusRight &&
                    y >= kSelectedCardY && y <= kFocusBottom;
                if (in_label_focus) {
                    focus_was_visible =
                        focus_was_visible ||
                        focused[offset] != baseline[offset];
                    continue;
                }
                ASSERT_EQ(baseline[offset], focused[offset])
                    << "focus escaped the seat label at (" << x << "," << y
                    << ")";
            }
        }

        for (int y = kChipY; y < kChipY + kChipSize; ++y) {
            for (int x = kChipX; x < kChipX + kChipSize; ++x) {
                const std::size_t offset =
                    static_cast<std::size_t>(
                        (y - kRailTop) * kRailWidth + x - kRailLeft);
                ASSERT_EQ(baseline[offset], focused[offset])
                    << "focus overwrote team chip pixel (" << x << "," << y
                    << ")";
            }
        }
        SDL_Delay(10);
    }
    EXPECT_TRUE(focus_was_visible)
        << "test must observe a visible focus pulse inside the seat label";

}

// The interior focus ring is bounded to the compact seat rail / move-up band
// (kBaseCampInteriorRingFirstIndex..kBaseCampInteriorRingLastIndex). The
// appended gameplay-zone rows past it are full-width faces
// (kBaseCampZoneActionRowWidth, the whole panel since round 4) where a
// 3px-inset
// ring would read as a stray box inside the row, so they take the normal
// exterior pulse. Pin BOTH directions: nothing may paint in the row's
// interior band, and the exterior band must actually light up.
TEST(ViewTeam, base_camp_zone_action_row_focus_takes_the_exterior_ring)
{
    struct ScreenStateGuard {
        ~ScreenStateGuard()
        {
            og::ui::install_base_camp_state_for_screen(nullptr);
            clear_allbuttons();
            pks().menu_nav_enabled = false;
            og::runtime::current_session->myscreen_->save_data.reset();
        }
    } guard;

    screen* const output = og::runtime::current_session->myscreen_;
    SaveData& save = output->save_data;
    save.reset();
    save.save_name = "IRON KETTLE BAND";
    save.current_campaign = "gladiator";
    save.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    save.team_list[0]->name = "Alpha";
    save.team_size = 1;

    // A composition whose first band is an actions widget: its rows un-park
    // at x=12, sizex=kBaseCampZoneActionRowWidth (the full panel width).
    og::script::hooks::CampaignZone raw;
    {
        og::script::hooks::CampaignZoneWidget actions;
        actions.kind = og::script::hooks::CampaignZoneWidget::Kind::Actions;
        actions.weight = 2;
        for (int i = 0; i < 2; ++i)
        {
            og::script::hooks::CampaignPageEntry entry;
            entry.id = std::format("act{}", i);
            entry.label = std::format("ACT {}", i);
            entry.kind = og::script::hooks::CampaignPageEntry::Kind::Action;
            actions.entries.push_back(std::move(entry));
        }
        raw.widgets.push_back(actions);
        og::script::hooks::CampaignZoneWidget roster;
        roster.kind = og::script::hooks::CampaignZoneWidget::Kind::Roster;
        raw.widgets.push_back(roster);
    }
    og::ui::CampaignZoneSession zone(save);
    ASSERT_TRUE(zone.adopt(raw));

    og::ui::BaseCampScreenState state;
    state.zone = &zone;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);

    button* const buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    init_buttons(buttons, count);
    int highlighted = kBaseCampZoneActionBase;
    spec.nav.rewire(buttons, count, highlighted);
    ASSERT_FALSE(buttons[kBaseCampZoneActionBase].hidden)
        << "the actions widget must un-park its first row";
    ASSERT_GT(kBaseCampZoneActionBase, kBaseCampInteriorRingLastIndex)
        << "zone rows must sit past the interior-ring band";

    const button& face = buttons[kBaseCampZoneActionBase];
    ASSERT_EQ(12, face.x);
    ASSERT_EQ(kBaseCampZoneActionRowWidth, face.sizex);

    // Sample bands three pixels wide on each side of the face's left edge,
    // clear of the ring's corners so only the vertical run is observed.
    const int band_top = face.y + 4;
    const int band_bottom = face.y + face.sizey - 4;
    ASSERT_GT(band_bottom, band_top);
    const auto capture_band = [&](int left, int right) {
        std::vector<Uint32> pixels;
        for (int y = band_top; y <= band_bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                Uint8 red = 0;
                Uint8 green = 0;
                Uint8 blue = 0;
                output->get_pixel(x, y, &red, &green, &blue);
                pixels.push_back((static_cast<Uint32>(red) << 16) |
                                 (static_cast<Uint32>(green) << 8) |
                                 static_cast<Uint32>(blue));
            }
        }
        return pixels;
    };
    const auto render_without_focus = [&]() {
        output->fastbox(0, 0, 320, 200, PURE_BLACK);
        spec.draw_background(&state);
        draw_buttons(buttons, count);
        spec.draw_content(&state);
    };

    render_without_focus();
    const std::vector<Uint32> inside_baseline =
        capture_band(face.x + 1, face.x + 3);
    const std::vector<Uint32> outside_baseline =
        capture_band(face.x - 3, face.x - 1);

    // The inset is a sine of the wall clock, so sample a full pulse.
    bool exterior_ring_seen = false;
    for (int sample = 0; sample < 100; ++sample) {
        render_without_focus();
        pks().menu_nav_enabled = true;
        og::ui::picker_testing_draw_menu_highlight(spec, buttons,
                                                   highlighted);
        const std::vector<Uint32> inside =
            capture_band(face.x + 1, face.x + 3);
        const std::vector<Uint32> outside =
            capture_band(face.x - 3, face.x - 1);
        for (std::size_t i = 0; i < inside.size(); ++i) {
            ASSERT_EQ(inside_baseline[i], inside[i])
                << "an interior ring painted inside the zone row face "
                   "(sample " << sample << ", offset " << i << ")";
        }
        exterior_ring_seen = exterior_ring_seen ||
            outside != outside_baseline;
        SDL_Delay(10);
    }
    EXPECT_TRUE(exterior_ring_seen)
        << "the zone row must draw the exterior focus pulse";
}

// Identity text stays readable while the old View Team palette survives as
// a real eight-shade family ramp immediately after the class label.
TEST(ViewTeam, base_camp_draws_crisp_identity_text_and_family_ramp_swatches)
{
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;
    picker_lobby_shutdown();

    screen* const output = og::runtime::current_session->myscreen_;
    SaveData& save = output->save_data;
    save.reset();
    save.current_campaign = "gladiator";

    auto deployed = std::make_unique<guy>(FAMILY_ELF);
    deployed->name = "ELENA";
    deployed->deployed = true;
    save.team_list[0] = std::move(deployed);
    auto benched = std::make_unique<guy>(FAMILY_MAGE);
    benched->name = "MIRA";
    benched->deployed = false;
    save.team_list[1] = std::move(benched);
    save.team_size = 2;

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);
    spec.draw_background(&state);
    spec.draw_content(&state);

    text& font = output->text_normal;
    ASSERT_NE(nullptr, font.letters);
    ASSERT_TRUE(font.letters->valid());
    const std::size_t stride = static_cast<std::size_t>(font.sizex) *
                               static_cast<std::size_t>(font.sizey);
    const auto expect_flat_glyph = [&](char label, int x, int y,
                                       int expected_color) {
        const unsigned char* const glyph =
            font.letters->data.get() +
            static_cast<std::size_t>(static_cast<unsigned char>(label)) *
                stride;
        int opaque_pixels = 0;
        for (Sint32 row = 0; row < font.sizey; ++row) {
            for (Sint32 col = 0; col < font.sizex; ++col) {
                const unsigned char source =
                    glyph[static_cast<std::size_t>(row * font.sizex + col)];
                if (source == 0)
                    continue;
                ++opaque_pixels;
                int actual = -1;
                output->get_pixel(x + col, y + row, &actual);
                EXPECT_EQ(expected_color, actual)
                    << label << " pixel " << col << "," << row;
            }
        }
        EXPECT_GT(opaque_pixels, 0);
    };

    constexpr int name_x = 88;
    constexpr int class_x = 164;
    constexpr int first_text_y = 47;
    constexpr int row_pitch = 14;
    expect_flat_glyph('E', name_x, first_text_y, PURE_BLACK);
    expect_flat_glyph('E', class_x, first_text_y, PURE_BLACK);
    expect_flat_glyph('M', name_x, first_text_y + row_pitch, 21);
    expect_flat_glyph('M', class_x, first_text_y + row_pitch, 21);

    const auto expect_swatch = [&](std::string_view cls, int row_y,
                                   int ramp_start) {
        const int swatch_x = class_x + font.query_width(cls) + 1;
        int actual = -1;
        output->get_pixel(swatch_x, row_y + 1, &actual);
        EXPECT_EQ(PURE_BLACK, actual) << "swatch border";
        for (int shade = 0; shade < 8; ++shade) {
            output->get_pixel(swatch_x + 1 + shade, row_y + 2, &actual);
            EXPECT_EQ(ramp_start + shade, actual) << "shade " << shade;
        }
        output->get_pixel(swatch_x + 9, row_y + 8, &actual);
        EXPECT_EQ(PURE_BLACK, actual) << "swatch lower-right border";
    };
    expect_swatch("ELF", 45, 32);
    expect_swatch("MAGE", 45 + row_pitch, 64);

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// ---------------------------------------------------------------------------
// §2.5 MP presentation (stage mp-columns): the merged display list splits
// into own rows (private-save authority, editable) and foreign rows
// (read-only hit zones). Foreign clicks pop OWNED BY <full company name>
// (U9), the client-side 24-cap guard denies a toggle-ON at 24 deployed
// (§4.2 pre-empt), and an accepted own-row toggle runs the §4.3 ready-clear
// + roster-sync mutation tail. Also drives the networked draw pass (READY
// n/m + DEP n/m header, COMPANY column, foreign X/- glyphs).
// ---------------------------------------------------------------------------
namespace {

class NetworkedRosterLobbyClient final : public og::ui::IPickerLobbyClient
{
public:
    void initialize_from_save() override {}
    void shutdown() override {}
    void sync_from_save() override {}
    void sync_roster_from_save() override { ++roster_syncs; }
    void sync_settings_from_save() override { ++settings_syncs; }
    void poll_and_apply() override {}
    void set_player_mode(int) override {}
    bool add_local_seat() override
    {
        ++add_seat_calls;
        if (!add_seat_accept)
            return false;
        if (active_local_count.has_value())
            ++*active_local_count;
        if (seat_to_publish_on_add.has_value()) {
            local_indices.push_back(
                seat_to_publish_on_add->player_index);
            players.push_back(std::move(*seat_to_publish_on_add));
            seat_to_publish_on_add.reset();
        }
        return true;
    }
    bool remove_local_seat(std::uint8_t player_index,
                           og::sim::LobbySeatId seat_id) override
    {
        remove_seat_calls.emplace_back(player_index, seat_id);
        if (!remove_seat_accept)
            return false;
        const auto player = std::find_if(
            players.begin(), players.end(),
            [player_index, seat_id](const og::sim::LobbyPlayer& candidate) {
                return candidate.player_index == player_index &&
                    candidate.seat_id == seat_id;
            });
        const auto local = std::find(
            local_indices.begin(), local_indices.end(), player_index);
        if (player == players.end() || local == local_indices.end())
            return false;
        players.erase(player);
        local_indices.erase(local);
        if (active_local_count.has_value() && *active_local_count > 0)
            --*active_local_count;
        return true;
    }
    [[nodiscard]] std::size_t local_seat_count() const override
    {
        if (active_local_count.has_value())
            return *active_local_count;
        return IPickerLobbyClient::local_seat_count();
    }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    build_game_start_config() const override { return std::nullopt; }
    [[nodiscard]] std::optional<og::ui::PickerLobbyGameStartConfig>
    consume_game_start_config() override { return std::nullopt; }
    [[nodiscard]] bool start_request_pending() const noexcept override
    {
        return false;
    }
    [[nodiscard]] bool host_controls_visible() const noexcept override
    {
        return host;
    }
    bool set_ready(bool ready) override
    {
        ready_calls.push_back(ready);
        // Mimic the production convergence: both SDL network clients block
        // until the echo lands, so local_ready() reflects the send in-call.
        ready_state = ready;
        return true;
    }
    [[nodiscard]] bool local_ready() const noexcept override
    {
        return ready_state;
    }
    bool request_seat_team_change(std::uint8_t player_index,
                                  short team) override
    {
        seat_team_calls.emplace_back(player_index, team);
        if (!seat_team_accept)
            return false;
        const auto found = std::find_if(
            players.begin(), players.end(),
            [player_index](const og::sim::LobbyPlayer& player) {
                return player.player_index == player_index;
            });
        if (found == players.end() ||
            std::find(local_indices.begin(), local_indices.end(),
                      player_index) == local_indices.end())
        {
            return false;
        }
        found->team = team;
        ready_state = false;
        return true;
    }
    bool request_start_game() override
    {
        requested = true;
        return false;
    }
    [[nodiscard]] og::sim::StartDenialReason last_start_denial()
        const noexcept override
    {
        return denial;
    }
    [[nodiscard]] std::vector<og::sim::LobbyPlayer> lobby_players()
        const override
    {
        return players;
    }
    [[nodiscard]] std::vector<std::uint8_t> local_player_indices()
        const override
    {
        return local_indices;
    }
    [[nodiscard]] bool is_networked_session() const noexcept override
    {
        return networked;
    }

    bool networked = true;
    bool host = false;
    bool ready_state = false;
    bool requested = false;
    og::sim::StartDenialReason denial = og::sim::StartDenialReason::None;
    std::vector<og::sim::LobbyPlayer> players;
    std::vector<std::uint8_t> local_indices;
    std::vector<bool> ready_calls;
    std::vector<std::pair<std::uint8_t, short>> seat_team_calls;
    bool seat_team_accept = true;
    bool add_seat_accept = true;
    std::optional<std::size_t> active_local_count;
    std::optional<og::sim::LobbyPlayer> seat_to_publish_on_add;
    int add_seat_calls = 0;
    bool remove_seat_accept = true;
    std::vector<std::pair<std::uint8_t, og::sim::LobbySeatId>>
        remove_seat_calls;
    int roster_syncs = 0;
    int settings_syncs = 0;
};

og::sim::LobbyPlayer make_foreign_lobby_player(std::uint8_t player_index,
                                               const char* name,
                                               const char* company,
                                               int deployed_slots,
                                               int benched_slots)
{
    og::sim::LobbyPlayer player;
    player.seat_id =
        static_cast<og::sim::LobbySeatId>(1000 + player_index);
    player.player_index = player_index;
    player.name = name;
    player.company = company;
    int slot_index = 0;
    for (int i = 0; i < deployed_slots + benched_slots; ++i) {
        og::sim::LobbyCharacterSlot slot;
        slot.slot_index = static_cast<std::uint8_t>(slot_index++);
        slot.deployed = i < deployed_slots;
        slot.character.name = std::format("{}-{}", company, i);
        slot.character.family = FAMILY_ELF;
        slot.character.level = 5;
        slot.character.strength = 10;
        slot.character.dexterity = 10;
        slot.character.constitution = 10;
        slot.character.intelligence = 10;
        player.character_slots.push_back(std::move(slot));
    }
    return player;
}

// --- The placeholder paths, end to end through the REAL click dispatch ----
//
// The direct on_spec_row drives above pin the rule; these pin that a finger
// on the rail reaches it. A bare slot is an ordinary button, so it goes
// through leftmouse -> vbutton::leftclick -> MenuSpecRow like every other
// row, and a full lobby's slot is an ordinary DISABLED button, which the
// engine makes inert before the handler ever sees it.

struct SlotClickFlowState
{
    bool finished = false;
    bool saw_rail = false;
    bool slot_offered_a_seat = false;
    bool slot_became_a_card = false;
    std::string slot_one_label_after;
};

int add_player_slot_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<SlotClickFlowState*>(data);
    if (!wait_for_interactable("seat_card_1", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    state->saw_rail = true;
    state->slot_offered_a_seat =
        wait_for_interactable_label("seat_card_1", "ADD PLAYER", 5000);
    SDL_Delay(300);
    interact("seat_card_1");
    // Wait on the SEAT, not on a clock: the slot stops offering a seat only
    // once the lobby has actually published one.
    state->slot_became_a_card =
        wait_for_interactable_label_change("seat_card_1", "ADD PLAYER", 5000);
    state->slot_one_label_after = interactable_label("seat_card_1");
    SDL_Delay(300);
    interact("back");
    state->finished = true;
    return 0;
}

int lobby_full_slot_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<SlotClickFlowState*>(data);
    if (!wait_for_interactable("seat_card_1", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    state->saw_rail = true;
    state->slot_offered_a_seat =
        wait_for_interactable_label("seat_card_1", "LOBBY FULL", 5000);
    SDL_Delay(300);
    interact("seat_card_1");
    SDL_Delay(500);
    state->slot_one_label_after = interactable_label("seat_card_1");
    interact("back");
    state->finished = true;
    return 0;
}

} // namespace

// ADD PLAYER SUCCESS. A click on the bare slot beside the card claims a seat
// and the slot becomes that seat's card — the placeholder is the door, and
// the door is the same one the retired [+] opened.
TEST(ViewTeam, base_camp_add_player_slot_claims_a_seat_through_a_real_click)
{
    trace_clear();
    FactoryMappingGuard mapping_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.save_name = "IRON KETTLE BAND";
    auto hero = std::make_unique<guy>(FAMILY_SOLDIER);
    hero->name = "GORT";
    save.team_list[0] = std::move(hero);
    save.team_size = 1;

    SlotClickFlowState state;
    SDL_Thread* thread =
        SDL_CreateThread(add_player_slot_injector, "add_player_slot", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    (void)create_team_menu(0);
    SDL_WaitThread(thread, nullptr);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "the injector should unwind";
    ASSERT_TRUE(state.saw_rail) << "flow must reach the seat rail";
    EXPECT_TRUE(state.slot_offered_a_seat)
        << "slot one must read ADD PLAYER beside a single claimed seat";
    EXPECT_TRUE(state.slot_became_a_card)
        << "the click must claim a seat, not just repaint";
    // Exact, not a prefix: ensure_unique_seat_mapping lands the second seat
    // on the arrow profile, so the whole face is known — "P2 " + the arrow
    // glyphs + the two load-bearing chip-clearance pads.
    EXPECT_EQ(std::format("P2 {}  ", og::input::kArrowGlyphs),
              state.slot_one_label_after)
        << "the new seat lands in the slot that was clicked, as P2";
    EXPECT_TRUE(trace_contains("basecamp", "seat_add local_count=2"))
        << "the slot runs the add path itself, gates included";
    EXPECT_EQ(2, static_cast<int>(save.numplayers));
    save.reset();
}

// LOBBY FULL. Sixteen seats in the lobby and one of them this machine's: the
// three slots this machine could otherwise fill go DIMMED, and a click on one
// is eaten by the engine's Disabled gate — no add, no popup, no seat.
TEST(ViewTeam, base_camp_lobby_full_slot_is_inert_under_a_real_click)
{
    trace_clear();
    FactoryMappingGuard mapping_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.save_name = "IRON KETTLE BAND";

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;
    lobby.active_local_count = 1u;
    for (std::uint8_t index = 0;
         index < static_cast<std::uint8_t>(og::sim::kMaxGlobalPlayers);
         ++index)
    {
        lobby.players.push_back(make_foreign_lobby_player(
            index, "net-crowd", index == 0 ? "IRON KETTLE BAND" : "OTHERS",
            0, 0));
    }
    lobby.local_indices = {0};
    ActivePickerLobbyClientGuard client_guard(&lobby);

    SlotClickFlowState state;
    SDL_Thread* thread =
        SDL_CreateThread(lobby_full_slot_injector, "lobby_full_slot", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    (void)create_team_menu(0);
    SDL_WaitThread(thread, nullptr);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "the injector should unwind";
    ASSERT_TRUE(state.saw_rail) << "flow must reach the seat rail";
    EXPECT_TRUE(state.slot_offered_a_seat)
        << "a slot the lobby cannot fill must say so, not vanish";
    EXPECT_EQ("LOBBY FULL", state.slot_one_label_after)
        << "and it must still say so after the click";
    EXPECT_TRUE(
        trace_contains("menu_engine", "disabled_row_click seat_card_1"))
        << "the click landed on the dimmed slot";
    EXPECT_EQ(0, lobby.add_seat_calls)
        << "a dimmed slot must never reach the add path";
    EXPECT_FALSE(trace_contains("basecamp", "seat_add"));
    save.reset();
}

TEST(ViewTeam, stable_seat_token_rejects_reindexed_display_handle)
{
    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {4};
    og::sim::LobbyPlayer displayed =
        make_foreign_lobby_player(
            4, "same-name", "SAME COMPANY", 0, 0);
    displayed.seat_id = 900;
    lobby.players = {displayed};

    const std::uint8_t stale_player_index = displayed.player_index;
    const og::sim::LobbySeatId stale_seat_id = displayed.seat_id;

    // A later state reuses P5 for a different owned seat with indistinguishable
    // display metadata. The index-only compatibility call could address it,
    // but the live UI's (index, token) pair must fail closed.
    lobby.players.front().seat_id = 901;
    og::ui::IPickerLobbyClient& client = lobby;
    EXPECT_FALSE(client.request_seat_team_change(
        stale_player_index, stale_seat_id, 2));
    EXPECT_TRUE(lobby.seat_team_calls.empty());

    EXPECT_TRUE(client.request_seat_team_change(
        stale_player_index, lobby.players.front().seat_id, 2));
    ASSERT_EQ(1u, lobby.seat_team_calls.size());
    EXPECT_EQ(std::make_pair(stale_player_index, short{2}),
              lobby.seat_team_calls.front());
}

TEST(ViewTeam, base_camp_mp_columns_gate_foreign_rows_and_cap_deploys)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.save_name = "MY OWN BAND";

    auto own_deployed = std::make_unique<guy>(FAMILY_SOLDIER);
    own_deployed->name = "OWN FRONT";
    auto own_benched = std::make_unique<guy>(FAMILY_ARCHER);
    own_benched->name = "OWN RESERVE";
    own_benched->deployed = false;
    save.team_list[0] = std::move(own_deployed);
    save.team_list[1] = std::move(own_benched);
    save.team_size = 2;

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;  // joiner machine: GO hidden by the production rewire
    lobby.local_indices = {7};
    // The local machine's own replicated seat must be SKIPPED (the private
    // save is the authority for own rows); the host machine's slots are the
    // foreign read-only rows.
    lobby.players.push_back(
        make_foreign_lobby_player(3, "net-host", "IRON HOST BAND", 1, 1));
    {
        og::sim::LobbyPlayer self =
            make_foreign_lobby_player(7, "net-me", "MY OWN BAND", 2, 0);
        lobby.players.push_back(std::move(self));
    }
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(4u, state.slots.size())
        << "2 own rows + the host machine's 2 replicated rows";
    EXPECT_TRUE(state.slots[0].owned);
    EXPECT_EQ(0, state.slots[0].save_slot);
    EXPECT_TRUE(state.slots[1].owned);
    EXPECT_EQ(1, state.slots[1].save_slot);
    EXPECT_FALSE(state.slots[2].owned);
    EXPECT_EQ(3, state.slots[2].owner_player_index);
    EXPECT_EQ("IRON HOST BAND", state.slots[2].company)
        << "the COMPANY column reads LobbyPlayer::company off the wire";
    EXPECT_TRUE(state.slots[2].deployed);
    EXPECT_FALSE(state.slots[3].deployed);

    const og::ui::BaseCampDeployCounts counts =
        og::ui::count_base_camp_display_deploys(state.slots, save);
    EXPECT_EQ(2, counts.deployed);
    EXPECT_EQ(4, counts.total);

    const og::ui::MenuScreenHost& host =
        og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild);
    ASSERT_EQ(og::ui::MenuScreenHost::Kind::Engine, host.kind);
    const og::ui::MenuScreenSpec& spec = *host.spec;

    // The production rewire shapes the ownership row: foreign dep buttons
    // widen into no_draw hit zones and their §9.11 row-body zones hide.
    og::ui::install_base_camp_state_for_screen(&state);
    button* buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    int highlighted = 0;
    ASSERT_NE(nullptr, spec.nav.rewire);
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_FALSE(buttons[0].no_draw);
    EXPECT_EQ(14, buttons[0].sizex);
    EXPECT_FALSE(buttons[kBaseCampRowBodyBase + 0].hidden);
    EXPECT_FALSE(buttons[kBaseCampTeamChipBase + 0].hidden)
        << "B6: the own-row chip is networked-editable (the FIGHTERS list "
           "retired into it)";
    EXPECT_TRUE(buttons[kBaseCampMoveUpBase + 0].hidden)
        << "the first owned roster member has no move-up action";
    EXPECT_FALSE(buttons[kBaseCampMoveUpBase + 1].hidden)
        << "a later owned member remains reorderable in multiplayer";
    EXPECT_TRUE(buttons[2].no_draw) << "foreign row = no_draw hit zone";
    EXPECT_EQ(12, buttons[2].x);
    EXPECT_EQ(300, buttons[2].sizex)
        << "foreign rows use the full padded roster width";
    EXPECT_TRUE(buttons[kBaseCampRowBodyBase + 2].hidden)
        << "foreign rows have no row-body train zone";
    EXPECT_TRUE(buttons[kBaseCampMoveUpBase + 2].hidden);
    EXPECT_TRUE(buttons[kBaseCampMoveUpBase + 3].hidden)
        << "foreign roster rows never expose reorder controls";
    EXPECT_TRUE(buttons[kCreateMenuGoIndex].hidden)
        << "joiner machine: GO hidden by the production rewire";

    // B6: the own-row chip is LIVE networked — the cycle lands through the
    // ONE shared predicate and the mutation tail re-syncs the lobby roster
    // (server clears ready on the content change) + drops local ready.
    const short assigned_team = save.team_list[0]->teamnum;
    EXPECT_EQ(MENU_OK,
              spec.on_spec_row(kBaseCampTeamChipBase + 0, &state));
    EXPECT_EQ(static_cast<short>(assigned_team + 1),
              save.team_list[0]->teamnum)
        << "the networked own-row chip cycles the fighting colour (B6)";
    EXPECT_EQ(1, lobby.roster_syncs)
        << "the chip's mutation tail re-syncs the lobby roster";
    ASSERT_EQ(1u, lobby.ready_calls.size());
    EXPECT_FALSE(lobby.ready_calls[0]);

    // Foreign clicks are read-only: OWNED BY <full company name> (U9).
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(2, &state));
    EXPECT_TRUE(trace_contains("popup", "OWNED BY: IRON HOST BAND"))
        << "foreign deploy hit zone names the owning company";
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampRowBodyBase + 3, &state));
    EXPECT_FALSE(trace_contains("basecamp", "train slot="))
        << "a foreign row-body ordinal must not seed a session";
    EXPECT_TRUE(save.team_list[0]->deployed);
    EXPECT_FALSE(save.team_list[1]->deployed);
    EXPECT_EQ(1u, lobby.ready_calls.size())
        << "a denied foreign click must not touch ready";
    EXPECT_EQ(1, lobby.roster_syncs)
        << "...nor re-sync the roster";

    // Client-side 24-cap guard: 23 foreign deploys + 1 own deployed = 24 —
    // toggling the own benched row ON is denied with the popup.
    lobby.players[0] =
        make_foreign_lobby_player(3, "net-host", "IRON HOST BAND", 23, 0);
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(25u, state.slots.size())
        << ">24 display slots replicate (the §4.2 full-roster rule)";
    EXPECT_EQ(4, state.page.page_count())
        << "the page window grows defensively past 3 pages";
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy_cap_denied deployed=24"));
    EXPECT_TRUE(trace_contains("popup", "DEPLOY LIMIT 24"));
    EXPECT_FALSE(save.team_list[1]->deployed)
        << "a denied toggle must not flip the flag";
    EXPECT_EQ(1u, lobby.ready_calls.size());

    // Under the cap the toggle lands and runs the §4.3 mutation tail:
    // roster re-sync (server clears ready on the content change) + the
    // optimistic local ready drop.
    lobby.players[0] =
        make_foreign_lobby_player(3, "net-host", "IRON HOST BAND", 22, 1);
    og::ui::base_camp_refresh_rows(state);
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(1, &state));
    EXPECT_TRUE(trace_contains("basecamp", "deploy slot=1 on"));
    EXPECT_TRUE(save.team_list[1]->deployed);
    ASSERT_EQ(2u, lobby.ready_calls.size())
        << "an own-row mutation clears this machine's ready";
    EXPECT_FALSE(lobby.ready_calls[1]);
    EXPECT_EQ(2, lobby.roster_syncs);

    // Networked draw pass: §9.12 session-status header, COMPANY column,
    // foreign X/- glyphs (smoke + coverage; the strings are unit-pinned in
    // test_picker_common).
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);
    spec.draw_background(&state);
    spec.draw_content(&state);

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// The rail is THIS MACHINE'S seats. A five-seat lobby in which this client
// owns exactly one (global P5) shows ONE card and three ADD PLAYER slots —
// the four remote seats are counted on the header line and listed in VIEW
// LEVEL's SEATS report, and no rail slot ever names another company.
TEST(ViewTeam, base_camp_seat_rail_shows_only_this_machines_seats)
{
    trace_clear();
    FactoryMappingGuard mapping_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.save_name = "MY COMPANY";
    auto hero = std::make_unique<guy>(FAMILY_SOLDIER);
    hero->name = "UNCHANGED HERO";
    hero->teamnum = 2;
    save.team_list[0] = std::move(hero);
    save.team_size = 1;

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;
    lobby.local_indices = {4};
    // Deliberately reverse/mix the wire order: Base Camp must present the
    // authoritative global player indexes as P1..P5.
    for (const int player_index : {4, 2, 0, 3, 1})
    {
        og::sim::LobbyPlayer player = make_foreign_lobby_player(
            static_cast<std::uint8_t>(player_index),
            player_index == 4 ? "net-me" : "net-remote",
            player_index == 4 ? "MY COMPANY" : "Iron Host",
            0, 0);
        player.team = static_cast<short>(
            player_index == 4 ? SCORE_TEAM_COUNT - 1
                              : player_index % SCORE_TEAM_COUNT);
        lobby.players.push_back(std::move(player));
    }
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(5u, state.seats.size());
    ASSERT_EQ(1u, state.local_seat_indices.size());
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(i, state.seats[static_cast<std::size_t>(i)].player_index);

    const og::ui::MenuScreenSpec& base_spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, base_spec.on_spec_row);
    ASSERT_NE(nullptr, base_spec.nav.rewire);
    og::ui::install_base_camp_state_for_screen(&state);

    button* buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    int highlighted = kBaseCampSeatCardBase;
    base_spec.nav.rewire(buttons, count, highlighted);
    // The owned card names this machine's FIRST local profile (design §2.3):
    // global P5, local slot 0, factory WASD. Slot zero, not slot four — the
    // rail indexes local slots, so a machine that owns one seat shows it
    // first however high its global P# runs.
    EXPECT_EQ("P5 WASD  ", buttons[kBaseCampSeatCardBase].label);
    for (int slot = 1; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        EXPECT_FALSE(buttons[kBaseCampSeatCardBase + slot].hidden) << slot;
        EXPECT_EQ("ADD PLAYER", buttons[kBaseCampSeatCardBase + slot].label)
            << slot;
    }
    // The four remote seats are on the header line's census, never in the
    // rail: "Iron Host" appears on no slot face.
    for (int slot = 0; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        EXPECT_EQ(std::string::npos,
                  buttons[kBaseCampSeatCardBase + slot].label.find("IRO"))
            << "slot " << slot << " names a foreign company";
    }
    EXPECT_TRUE(lobby.seat_team_calls.empty());

    // Clicking that card opens the stable-token editor in production. Drive
    // its TEAM row directly here so the test never depends on a blocking
    // nested menu, and pin that P5/local-profile-1 identity all the way
    // through the action.
    const auto local = std::find_if(
        lobby.players.begin(), lobby.players.end(),
        [](const og::sim::LobbyPlayer& player) {
            return player.player_index == 4;
        });
    ASSERT_NE(lobby.players.end(), local);
    og::ui::SeatSettingsScreenState editor_state{
        .seat_id = local->seat_id,
        .player_index = local->player_index,
        .local_slot = 0,
    };
    og::ui::install_seat_settings_state_for_screen(&editor_state);
    const og::ui::MenuScreenSpec& editor_spec =
        og::ui::seat_settings_menu_screen_spec();
    ASSERT_NE(nullptr, editor_spec.on_spec_row);
    ASSERT_NE(nullptr, editor_spec.nav.rewire);

    button* editor_buttons = editor_spec.buttons_accessor();
    const int editor_count = editor_spec.count_accessor();
    int editor_highlight = kSeatSettingsTeamIndex;
    editor_spec.nav.rewire(
        editor_buttons, editor_count, editor_highlight);
    EXPECT_EQ("TEAM 4", editor_buttons[kSeatSettingsTeamIndex].label);
    EXPECT_EQ("SPECTATE",
              editor_buttons[kSeatSettingsRemoveIndex].label);

    lobby.ready_state = true;
    EXPECT_EQ(MENU_OK,
              editor_spec.on_spec_row(
                  kSeatSettingsTeamIndex, &editor_state));
    ASSERT_EQ(1u, lobby.seat_team_calls.size());
    EXPECT_EQ(4, lobby.seat_team_calls[0].first)
        << "P5 must target global player_index 4, never local seat zero";
    EXPECT_EQ(0, lobby.seat_team_calls[0].second)
        << "classic team 4 wraps to team 1";
    EXPECT_FALSE(lobby.ready_state)
        << "an accepted assignment clears the owning machine's ready";
    ASSERT_NE(nullptr, save.team_list[0]);
    EXPECT_EQ(2, save.team_list[0]->teamnum)
        << "seat assignment must not recolor a saved hero";
    EXPECT_TRUE(trace_contains("basecamp", "seat_team player=5 team=1"));

    // A denied request reports the failure and leaves hero allegiance alone.
    lobby.seat_team_accept = false;
    trace_clear();
    EXPECT_EQ(MENU_OK,
              editor_spec.on_spec_row(
                  kSeatSettingsTeamIndex, &editor_state));
    ASSERT_EQ(2u, lobby.seat_team_calls.size());
    EXPECT_TRUE(trace_contains("popup", "CHANGE DENIED"));
    EXPECT_EQ(2, save.team_list[0]->teamnum);

    // Explicit two-team versus wraps the same exact P5 target within {1,2}
    // (the shipped modes campaign carries matchup: versus).
    lobby.seat_team_accept = true;
    save.current_campaign = "modes";
    save.ctf_team_count = 2;
    local->team = 1;
    og::ui::base_camp_refresh_rows(state);
    EXPECT_EQ(MENU_OK,
              editor_spec.on_spec_row(
                  kSeatSettingsTeamIndex, &editor_state));
    ASSERT_EQ(3u, lobby.seat_team_calls.size());
    const std::pair<std::uint8_t, short> expected_ctf_request{4, 0};
    EXPECT_EQ(expected_ctf_request, lobby.seat_team_calls.back());
    EXPECT_EQ(2, save.team_list[0]->teamnum);

    // Auto follows authored marker teams rather than exposing NOT ON MAP
    // choices. Stamp start markers for teams 0 and 2 onto the mounted picker
    // world: a P5 seat on team 0 must advance directly to team 2.
    const std::string old_mounted_campaign = get_mounted_campaign();
    set_mounted_campaign_for_testing("modes");
    GameWorld& world = og::runtime::current_session->myscreen_->world();
    const int old_world_id = world.id;
    const auto old_world_type = world.type;
    const std::size_t old_ob_size = world.oblist.size();
    std::vector<std::pair<walker*, unsigned char>> old_marker_teams;
    for (const auto& ob : world.oblist)
    {
        if (ob && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM)
        {
            old_marker_teams.emplace_back(ob.get(), ob->team_num());
            ob->set_team_num(0);
        }
    }
    world.id = save.scen_num;
    world.type |= GameWorld::TYPE_SCRIPTED;
    walker* marker0 = world.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
    walker* marker2 = world.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
    EXPECT_NE(nullptr, marker0);
    EXPECT_NE(nullptr, marker2);
    if (marker0 != nullptr)
        marker0->set_team_num(0);
    if (marker2 != nullptr)
        marker2->set_team_num(2);
    save.ctf_team_count = 0;
    local->team = 0;
    og::ui::base_camp_refresh_rows(state);
    EXPECT_EQ(MENU_OK,
              editor_spec.on_spec_row(
                  kSeatSettingsTeamIndex, &editor_state));
    EXPECT_EQ(4u, lobby.seat_team_calls.size());
    const std::pair<std::uint8_t, short> expected_auto_request{4, 2};
    if (!lobby.seat_team_calls.empty()) {
        EXPECT_EQ(expected_auto_request, lobby.seat_team_calls.back());
    }
    EXPECT_EQ(2, save.team_list[0]->teamnum);

    // Explicit N is also authored-order, not a numeric [0,N) range. With
    // sparse markers {0,2}, explicit 2 keeps both and advances 0 to 2.
    save.ctf_team_count = 2;
    local->team = 0;
    og::ui::base_camp_refresh_rows(state);
    EXPECT_EQ(MENU_OK,
              editor_spec.on_spec_row(
                  kSeatSettingsTeamIndex, &editor_state));
    ASSERT_EQ(5u, lobby.seat_team_calls.size());
    const std::pair<std::uint8_t, short> expected_sparse_explicit{4, 2};
    EXPECT_EQ(expected_sparse_explicit, lobby.seat_team_calls.back());
    EXPECT_EQ(2, save.team_list[0]->teamnum);

    for (const auto& [marker, team] : old_marker_teams)
        marker->set_team_num(team);
    while (world.oblist.size() > old_ob_size)
        world.oblist.pop_back();
    world.id = old_world_id;
    world.type = old_world_type;
    set_mounted_campaign_for_testing(old_mounted_campaign);

    // Dropping this machine's only seat while four remote ones remain leaves
    // a rail of four ADD PLAYER slots — never a rail of other people's seats.
    lobby.players.erase(
        std::remove_if(
            lobby.players.begin(), lobby.players.end(),
            [](const og::sim::LobbyPlayer& player) {
                return player.player_index == 4;
            }),
        lobby.players.end());
    lobby.local_indices.clear();
    og::ui::base_camp_refresh_rows(state);
    EXPECT_EQ(4u, state.seats.size());
    EXPECT_TRUE(state.local_seat_indices.empty());
    buttons = picker_createmenu_buttons();
    base_spec.nav.rewire(buttons, count, highlighted);
    for (int slot = 0; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        EXPECT_FALSE(buttons[kBaseCampSeatCardBase + slot].hidden) << slot;
        EXPECT_EQ("ADD PLAYER", buttons[kBaseCampSeatCardBase + slot].label)
            << slot;
    }

    og::ui::install_seat_settings_state_for_screen(nullptr);
    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

namespace
{
// #202 pointer-dispatch contract: menu_click_x/y carry the UI-canvas click
// that activated a button (stamped by the mouse dispatch site), and -1/-1 on
// every coordinate-free activation. Restore both plus the row stash so a
// direct on_spec_row drive never leaks into shuffled neighbors.
struct MenuClickStashGuard
{
    ~MenuClickStashGuard()
    {
        pks().menu_click_x = -1;
        pks().menu_click_y = -1;
        pks().menu_spec_clicked_row = -1;
    }
};
} // namespace

// ---------------------------------------------------------------------------
// #202: a pointer click on a seat card's team-square region (the 8x8 chip at
// card_x+48, with 2px grace on its left, out to the card's right edge) cycles
// the seat's team IN PLACE through the seat editor's exact mutation path —
// same selectable-team sequence and wrap, same denial popup, same
// ready-withdraw side effect, same trace — without opening the seat editor.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_seat_chip_pointer_click_cycles_team_in_place)
{
    trace_clear();
    FactoryMappingGuard mapping_guard;
    MenuClickStashGuard click_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.save_name = "MY COMPANY";

    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {0};
    lobby.players.push_back(
        make_foreign_lobby_player(0, "net-me", "MY COMPANY", 0, 0));
    lobby.players.front().team = 0;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(1u, state.seats.size());
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.on_spec_row);
    ASSERT_NE(nullptr, spec.nav.rewire);
    button* buttons = picker_createmenu_buttons();
    // The rail lays itself out per frame, so the chip zone has to be read off
    // the LIVE card, not the static table. One local seat on an ordinary
    // desktop puts that card in slot zero with three ADD PLAYER slots beside
    // it; the chip zone is the face's last ten pixels plus 2px of grace.
    int highlighted = kBaseCampSeatCardBase;
    spec.nav.rewire(buttons, picker_createmenu_button_count(), highlighted);
    const button& card = buttons[kBaseCampSeatCardBase];
    ASSERT_EQ(70, card.sizex) << "card face width is the chip zone's anchor";
    ASSERT_EQ(8, card.x) << "the rail's first slot opens on the left rail";

    // Chip-body click (the drawn 8x8 chip starts at card_x+60).
    pks().menu_click_x = card.x + 65;
    pks().menu_click_y = card.y + 5;
    lobby.ready_state = true;
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(1u, lobby.seat_team_calls.size());
    const std::pair<std::uint8_t, short> first_request{0, 1};
    EXPECT_EQ(first_request, lobby.seat_team_calls.back())
        << "classic team 1 advances to team 2";
    EXPECT_TRUE(trace_contains("basecamp", "seat_team player=1 team=2"));
    EXPECT_FALSE(lobby.ready_state)
        << "the chip ride carries the editor's ready-withdraw side effect";
    ASSERT_EQ(1u, state.seats.size());
    EXPECT_EQ(1, state.seats[0].team)
        << "the handler re-collects seats so this frame's chip digit is new";

    // Zone left boundary: card_x+58 (2px grace before the drawn chip).
    pks().menu_click_x = card.x + 58;
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(2u, lobby.seat_team_calls.size());
    EXPECT_EQ(2, lobby.seat_team_calls.back().second);
    EXPECT_TRUE(trace_contains("basecamp", "seat_team player=1 team=3"));

    // Zone right boundary: the card face's last pixel.
    pks().menu_click_x = card.x + card.sizex - 1;
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(3u, lobby.seat_team_calls.size());
    EXPECT_EQ(3, lobby.seat_team_calls.back().second);
    EXPECT_TRUE(trace_contains("basecamp", "seat_team player=1 team=4"));

    // The wrap: classic team 4 advances back to team 1 — the seat editor's
    // exact sequence (its own test pins the same wrap).
    pks().menu_click_x = card.x + 65;
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(4u, lobby.seat_team_calls.size());
    EXPECT_EQ(0, lobby.seat_team_calls.back().second);
    EXPECT_TRUE(trace_contains("basecamp", "seat_team player=1 team=1"));

    // A denied request pops the editor's exact denial and mutates nothing.
    lobby.seat_team_accept = false;
    lobby.ready_state = true;
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(5u, lobby.seat_team_calls.size());
    EXPECT_TRUE(trace_contains("popup", "CHANGE DENIED"));
    EXPECT_FALSE(trace_contains("basecamp", "seat_team"));
    EXPECT_TRUE(lobby.ready_state)
        << "a denied assignment must not clear ready";

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// ---------------------------------------------------------------------------
// #202 gating, redesigned: the chip zone can no longer reach a foreign seat
// because no rail slot ever holds one. The rail is this machine's seats, so a
// chip-region click on a slot this machine has not claimed lands on the ADD
// PLAYER door instead — never on someone else's team.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_seat_chip_click_never_reaches_a_foreign_seat)
{
    trace_clear();
    FactoryMappingGuard mapping_guard;
    MenuClickStashGuard click_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.save_name = "MY COMPANY";

    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {1};
    lobby.players.push_back(
        make_foreign_lobby_player(0, "net-remote", "Iron Host", 0, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(1, "net-me", "MY COMPANY", 0, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(2u, state.seats.size());
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.on_spec_row);
    button* buttons = picker_createmenu_buttons();
    int highlighted = kBaseCampSeatCardBase;
    spec.nav.rewire(buttons, picker_createmenu_button_count(), highlighted);

    // Slot zero is THIS machine's seat (global P2), not the host's P1 — the
    // remote seat is on the header line's census and in VIEW LEVEL's SEATS
    // report, and nowhere on this row.
    EXPECT_EQ("P2 WASD  ", buttons[kBaseCampSeatCardBase].label);
    for (int slot = 1; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        EXPECT_EQ("ADD PLAYER", buttons[kBaseCampSeatCardBase + slot].label)
            << slot;
    }

    // A chip-region click on slot ONE (a placeholder) runs the add door, not
    // a team cycle: there is no seat under it whose team could change.
    const button& placeholder = buttons[kBaseCampSeatCardBase + 1];
    pks().menu_click_x = placeholder.x + 65;
    pks().menu_click_y = placeholder.y + 5;
    trace_clear();
    EXPECT_EQ(MENU_OK,
              spec.on_spec_row(kBaseCampSeatCardBase + 1, &state));
    EXPECT_TRUE(lobby.seat_team_calls.empty())
        << "a placeholder's chip region must never issue a team change";
    EXPECT_FALSE(trace_contains("popup", "Iron Host"))
        << "no rail slot may name another company";

    // The owned slot's chip still cycles: the gate is ownership of the SLOT,
    // and this machine owns slot zero.
    const button& own_card = buttons[kBaseCampSeatCardBase];
    pks().menu_click_x = own_card.x + 65;
    pks().menu_click_y = own_card.y + 5;
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase, &state));
    ASSERT_EQ(1u, lobby.seat_team_calls.size());
    EXPECT_EQ(1, lobby.seat_team_calls.back().first)
        << "the chip targets the seat's GLOBAL player index";

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// ---------------------------------------------------------------------------
// The rail's ink. A bare slot used to be a GHOST — an empty recess drawn by
// the content pass, unclickable chrome. It is a real labelled button now, so
// this pins that the ADD PLAYER ink lands on the slot's own grid x, that a
// placeholder is a raised button rather than the old recess, that a full
// lobby dims the same face, and that the team chip moved with the widened
// card.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_seat_rail_draws_labelled_placeholders_and_the_chip)
{
    struct ScreenStateGuard {
        ~ScreenStateGuard()
        {
            og::ui::install_base_camp_state_for_screen(nullptr);
            clear_allbuttons();
            pks().menu_nav_enabled = false;
            og::runtime::current_session->myscreen_->save_data.reset();
        }
    } guard;
    FactoryMappingGuard mapping_guard;

    screen* const output = og::runtime::current_session->myscreen_;
    SaveData& save = output->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.save_name = "MY COMPANY";

    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {0};
    lobby.players.push_back(
        make_foreign_lobby_player(0, "net-me", "MY COMPANY", 0, 0));
    lobby.players.front().team = 0;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(1u, state.seats.size());
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);

    button* const buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    init_buttons(buttons, count);
    int highlighted = kBaseCampSeatCardBase;
    spec.nav.rewire(buttons, count, highlighted);

    // One card and three ADD PLAYER slots on the fixed grid.
    const button& card = buttons[kBaseCampSeatCardBase];
    ASSERT_EQ(8, card.x);
    ASSERT_EQ(164, card.y);
    ASSERT_EQ(70, card.sizex);
    for (int slot = 1; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        const button& face = buttons[kBaseCampSeatCardBase + slot];
        ASSERT_FALSE(face.hidden) << "a placeholder is a real button now";
        ASSERT_EQ(8 + 78 * slot, face.x) << "slot " << slot;
        ASSERT_EQ("ADD PLAYER", face.label) << "slot " << slot;
    }
    constexpr int kSlotOneX = 86;
    constexpr int kSlotTwoX = 164;
    constexpr int kStaleCardX = 46;  // where the retired rail put card 0

    const auto render = [&]() {
        output->fastbox(0, 0, 320, 200, PURE_BLACK);
        spec.draw_background(&state);
        draw_buttons(buttons, count);
        spec.draw_content(&state);
    };
    const auto capture_block = [&](int x0, int y0, int w, int h) {
        std::vector<Uint32> block;
        block.reserve(static_cast<std::size_t>(w * h));
        for (int y = y0; y < y0 + h; ++y) {
            for (int x = x0; x < x0 + w; ++x) {
                Uint8 red = 0;
                Uint8 green = 0;
                Uint8 blue = 0;
                output->get_pixel(x, y, &red, &green, &blue);
                block.push_back((static_cast<Uint32>(red) << 16) |
                                (static_cast<Uint32>(green) << 8) |
                                static_cast<Uint32>(blue));
            }
        }
        return block;
    };

    render();

    // The chip's 8x8 black surround sits at card_x + 60 now (the face's last
    // ten pixels, one of which stays face so the chip is not nipped by the
    // right bevel). Its whole top row is one solid PURE_BLACK run, which the
    // backdrop and the card face never produce — so the run is its signature.
    const auto solid_black_run = [&](int x0, int y) {
        Uint8 red = 0;
        Uint8 green = 0;
        Uint8 blue = 0;
        output->get_pixel(0, 0, &red, &green, &blue);
        const Uint32 black = (static_cast<Uint32>(red) << 16) |
            (static_cast<Uint32>(green) << 8) | static_cast<Uint32>(blue);
        const std::vector<Uint32> run = capture_block(x0, y, 8, 1);
        return std::all_of(run.begin(), run.end(),
                           [black](Uint32 pixel) { return pixel == black; });
    };
    EXPECT_TRUE(solid_black_run(card.x + 60, card.y + 1))
        << "the team chip draws on the card the rail actually placed";
    EXPECT_FALSE(solid_black_run(kStaleCardX + 48, card.y + 1))
        << "nothing is left behind at the retired rail's card slot";

    // The two ADD PLAYER slots paint the same face and the same ink, on the
    // grid, and neither is the empty recess a ghost used to be.
    const std::vector<Uint32> slot_one =
        capture_block(kSlotOneX, card.y, 70, 10);
    const std::vector<Uint32> slot_two =
        capture_block(kSlotTwoX, card.y, 70, 10);
    const std::vector<Uint32> offset_by_one =
        capture_block(kSlotOneX - 1, card.y, 70, 10);
    EXPECT_EQ(slot_one, slot_two)
        << "the two ADD PLAYER slots are the same button on the same grid";
    EXPECT_NE(slot_one, offset_by_one)
        << "the probe would pass one pixel off, so the match above is real";
    output->draw_button_inverted(8, 100, 70, 10);
    const std::vector<Uint32> empty_recess = capture_block(8, 100, 70, 10);
    EXPECT_NE(empty_recess, slot_one)
        << "a placeholder is a labelled button, not the retired ghost recess";
    // ...and it is not a blank raised face either: the ADD PLAYER INK is on
    // it. Blank slot two's label, redraw, and compare the two faces — same
    // rect, same bevel, same button, differing only by the glyphs. An empty
    // or unwritten label would make these identical.
    vbutton* const slot_two_live =
        og::runtime::current_session
            ->allbuttons_[static_cast<std::size_t>(kBaseCampSeatCardBase + 2)];
    ASSERT_NE(nullptr, slot_two_live);
    const std::string kept_label = slot_two_live->label;
    slot_two_live->label = "";
    render();
    const std::vector<Uint32> blank_face =
        capture_block(kSlotTwoX, card.y, 70, 10);
    slot_two_live->label = kept_label;
    render();
    EXPECT_NE(blank_face, slot_two)
        << "the ADD PLAYER glyphs must actually be painted on the slot";
    EXPECT_NE(blank_face, empty_recess)
        << "and even bare, the slot is a raised button, not the old recess";
    // And specifically the LAST glyph. "ADD PLAYER" is ten characters with no
    // trailing pad, so vdisplay centers it from x+6 and the final "R" occupies
    // x+60..x+64 — the very columns a card's chip clearance cuts away. The
    // focus-ring probe below is only meaningful because this ink is there.
    constexpr int kLastGlyphFirstCol = 60;
    constexpr int kLastGlyphCols = 5;
    const auto last_glyph_columns = [&](const std::vector<Uint32>& block) {
        std::vector<Uint32> ink;
        for (int row = 0; row < 10; ++row) {
            for (int col = 0; col < kLastGlyphCols; ++col) {
                ink.push_back(block[static_cast<std::size_t>(
                    row * 70 + kLastGlyphFirstCol + col)]);
            }
        }
        return ink;
    };
    EXPECT_NE(last_glyph_columns(blank_face), last_glyph_columns(slot_two))
        << "the final glyph of ADD PLAYER lands in the card's chip columns";

    // KEYBOARD FOCUS on a bare slot. A card's ring is cut back ten pixels so
    // it cannot paint over the numbered team chip; a placeholder has no chip
    // and a pad-less ten-glyph label, so it takes the FULL face ring. Sample
    // the pulse until both extremes have been seen and hold the rule at each:
    // the ring is yellow, it stays inside the slot, it hugs the full 70px face
    // symmetrically, and it never touches that last glyph.
    output->fastbox(0, 0, 4, 4, YELLOW);
    Uint8 yellow_r = 0;
    Uint8 yellow_g = 0;
    Uint8 yellow_b = 0;
    output->get_pixel(1, 1, &yellow_r, &yellow_g, &yellow_b);
    const Uint32 kYellow = (static_cast<Uint32>(yellow_r) << 16) |
        (static_cast<Uint32>(yellow_g) << 8) |
        static_cast<Uint32>(yellow_b);

    // The whole rail band, so a ring that escaped onto a neighbour or the
    // panel bevel is caught rather than sampled around.
    constexpr int kRailLeft = 8;
    constexpr int kRailTop = 162;
    constexpr int kRailWidth = 313 - kRailLeft + 1;
    constexpr int kRailHeight = 176 - kRailTop + 1;
    const auto probe_placeholder_focus = [&](int slot, const char* what) {
        const button& face = buttons[kBaseCampSeatCardBase + slot];
        const int face_x = face.x;
        const int face_y = face.y;
        render();
        const std::vector<Uint32> baseline =
            capture_block(kRailLeft, kRailTop, kRailWidth, kRailHeight);
        // The pulse insets by 0..3px. Both ends must be observed: the widest
        // ring is the one a chip clearance would visibly cut, and the tightest
        // proves the probe is reading a live pulse rather than a still frame.
        // (The extremes are sampled as bands — sinf lands EXACTLY on +/-1 for
        // a vanishing slice of the period, so pinning inset == 0 would be a
        // coin flip.)
        bool saw_wide_ring = false;
        bool saw_tight_ring = false;
        for (int sample = 0;
             sample < 500 && !(saw_wide_ring && saw_tight_ring); ++sample)
        {
            render();
            pks().menu_nav_enabled = true;
            og::ui::picker_testing_draw_menu_highlight(
                spec, buttons, kBaseCampSeatCardBase + slot);
            const std::vector<Uint32> focused =
                capture_block(kRailLeft, kRailTop, kRailWidth, kRailHeight);

            int min_x = kRailLeft + kRailWidth;
            int max_x = kRailLeft - 1;
            int min_y = kRailTop + kRailHeight;
            int max_y = kRailTop - 1;
            for (int y = 0; y < kRailHeight; ++y) {
                for (int x = 0; x < kRailWidth; ++x) {
                    const std::size_t at =
                        static_cast<std::size_t>(y * kRailWidth + x);
                    if (focused[at] == baseline[at])
                        continue;
                    const int px = kRailLeft + x;
                    const int py = kRailTop + y;
                    ASSERT_EQ(kYellow, focused[at])
                        << what << ": focus painted something that is not the "
                                   "ring at (" << px << "," << py << ")";
                    // The interior ring's own convention: draw_highlight_
                    // interior boxes x..x+sizex inclusive, so the outermost
                    // pulse lands one past the face's last column (the same
                    // edge the move-up column's ring uses).
                    ASSERT_GE(px, face_x) << what;
                    ASSERT_LE(px, face_x + face.sizex) << what;
                    ASSERT_GE(py, face_y) << what;
                    ASSERT_LE(py, face_y + face.sizey) << what;
                    min_x = std::min(min_x, px);
                    max_x = std::max(max_x, px);
                    min_y = std::min(min_y, py);
                    max_y = std::max(max_y, py);
                }
            }
            ASSERT_LE(min_x, max_x) << what << ": no focus ring was drawn";

            // THE RULE. Both insets are measured against the FULL 70px face.
            // A chip clearance here would push the right inset out to ten and
            // strand the ring inside the label.
            const int left_inset = min_x - face_x;
            const int right_inset = face_x + face.sizex - max_x;
            EXPECT_LE(left_inset, 3) << what;
            EXPECT_LE(right_inset, 3)
                << what << ": the ring must hug the bare slot's full face, "
                           "not a card's chip-cleared one";
            EXPECT_LE(std::abs(left_inset - right_inset), 1)
                << what << ": the pulse insets both edges by the same step "
                           "(float truncation allows one pixel)";

            // The last glyph survives. Only the ring's two horizontal runs
            // (min_y / max_y) may cross the label at all.
            for (int py = min_y + 1; py < max_y; ++py) {
                for (int col = 0; col < kLastGlyphCols; ++col) {
                    const int px = face_x + kLastGlyphFirstCol + col;
                    const std::size_t at = static_cast<std::size_t>(
                        (py - kRailTop) * kRailWidth + px - kRailLeft);
                    ASSERT_EQ(baseline[at], focused[at])
                        << what << ": the ring struck through the label's "
                                   "last glyph at (" << px << "," << py << ")";
                }
            }

            if (right_inset <= 1)
                saw_wide_ring = true;
            if (right_inset >= 3)
                saw_tight_ring = true;
            SDL_Delay(5);
        }
        EXPECT_TRUE(saw_wide_ring)
            << what << ": never observed the ring near its outermost, where a "
                       "chip clearance would show";
        EXPECT_TRUE(saw_tight_ring)
            << what << ": never observed the ring at its innermost";
        pks().menu_nav_enabled = false;
    };
    probe_placeholder_focus(1, "ADD PLAYER");

    // A FULL LOBBY dims the same face — and the dim comes from the ENGINE'S
    // gate pass (menu_screen_runner apply_row_states: Disabled =>
    // live->color = GREY), driven here exactly as the loop drives it, so a
    // test that painted grey by hand can never stand in for it.
    for (int i = 0; i < 15; ++i)
    {
        lobby.players.push_back(make_foreign_lobby_player(
            static_cast<std::uint8_t>(i + 1), "net-x", "OTHER", 0, 0));
    }
    og::ui::base_camp_refresh_rows(state);
    spec.nav.rewire(buttons, count, highlighted);
    ASSERT_NE(nullptr,
              spec.rows[kBaseCampSeatCardBase + 1].state_override);
    EXPECT_EQ(og::ui::RowState::Disabled,
              spec.rows[kBaseCampSeatCardBase + 1].state_override(
                  og::ui::MenuLabelContext{}));
    EXPECT_EQ("LOBBY FULL", buttons[kBaseCampSeatCardBase + 1].label);
    og::ui::picker_testing_apply_row_states(spec, buttons, count);
    for (int slot = 1; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        const int ordinal = kBaseCampSeatCardBase + slot;
        vbutton* const live =
            og::runtime::current_session
                ->allbuttons_[static_cast<std::size_t>(ordinal)];
        ASSERT_NE(nullptr, live);
        EXPECT_EQ(GREY, live->color)
            << "slot " << slot << ": the gate pass dims a Disabled slot";
        EXPECT_EQ(0, live->myfunc)
            << "slot " << slot << ": and makes it inert";
        EXPECT_EQ("LOBBY FULL", live->label) << "slot " << slot;
    }
    render();
    const std::vector<Uint32> dimmed =
        capture_block(kSlotOneX, card.y, 70, 10);
    EXPECT_NE(slot_one, dimmed)
        << "a slot the lobby cannot fill must not look like one it can";
    EXPECT_EQ(dimmed, capture_block(kSlotTwoX, card.y, 70, 10))
        << "every dimmed slot wears the same face";
    // LOBBY FULL is Disabled but still navigable, so keyboard focus lands on
    // it too — and its ten pad-less glyphs need the same clearance-free ring.
    probe_placeholder_focus(1, "LOBBY FULL");

    save.reset();
}

// ---------------------------------------------------------------------------
// #202 keyboard rule: FIRE on a highlighted seat card is a coordinate-free
// dispatch — handle_menu_nav must clear any stale pointer stamp left by an
// earlier chip click, so consuming the row opens the seat editor instead of
// silently re-cycling the team.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_seat_card_keyboard_fire_clears_stale_pointer)
{
    FactoryMappingGuard mapping_guard;
    MenuClickStashGuard click_guard;

    button* buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    vbutton* local = init_buttons(buttons, count);
    ASSERT_NE(nullptr, local);

    const bool old_nav_enabled = pks().menu_nav_enabled;
    pks().menu_nav_enabled = true;
    // A chip click's stamp, gone stale: FIRE must not reuse it.
    pks().menu_click_x = buttons[kBaseCampSeatCardBase].x + 52;
    pks().menu_click_y = buttons[kBaseCampSeatCardBase].y + 5;
    pks().menu_spec_clicked_row = -1;

    InputHardwareState& hw = input_hardware_state();
    hw.touch_keystate[0][KEY_FIRE] = true;
    int highlighted = kBaseCampSeatCardBase;
    Sint32 retvalue = 0;
    handle_menu_nav(buttons, highlighted, retvalue, true);
    hw.touch_keystate[0][KEY_FIRE] = false;

    EXPECT_EQ(kBaseCampSeatCardBase, pks().menu_spec_clicked_row)
        << "FIRE on the card must dispatch the card row";
    EXPECT_EQ(-1, pks().menu_click_x)
        << "a keyboard dispatch must clear the stale pointer x";
    EXPECT_EQ(-1, pks().menu_click_y)
        << "a keyboard dispatch must clear the stale pointer y";

    // Observe the release so the FIRE latch never leaks into later tests.
    handle_menu_nav(buttons, highlighted, retvalue, true);
    pks().menu_nav_enabled = old_nav_enabled;
    clear_allbuttons();
    og::runtime::current_session->localbuttons_ = nullptr;
}

TEST(ViewTeam, seat_settings_draws_selected_identity_and_direction_mode)
{
    FactoryMappingGuard mapping_guard;
    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {6};
    lobby.players.push_back(
        make_foreign_lobby_player(6, "net-me", "WATCHING BAND", 0, 0));
    lobby.players.front().team = 2;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::SeatSettingsScreenState state{
        .seat_id = lobby.players.front().seat_id,
        .player_index = lobby.players.front().player_index,
        // Deliberately stale/global-looking: the live seat token must resolve
        // global P7 back to this machine's first controller profile.
        .local_slot = 2,
    };
    og::ui::install_seat_settings_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        og::ui::seat_settings_menu_screen_spec();
    ASSERT_NE(nullptr, spec.draw_content);
    ASSERT_NE(nullptr, spec.nav.rewire);

    screen* const output = og::runtime::current_session->myscreen_;
    text& font = output->text_normal;

    const auto identity_band_hash = [&] {
        std::uint64_t hash = 1469598103934665603ULL;
        for (int y = 13; y < 13 + font.sizey; ++y) {
            for (int x = 0; x < 320; ++x) {
                int pixel = 0;
                output->get_pixel(x, y, &pixel);
                hash ^= static_cast<std::uint8_t>(pixel);
                hash *= 1099511628211ULL;
            }
        }
        return hash;
    };
    const auto expected_identity_hash = [&](const char* label) {
        output->clearbuffer();
        font.write_xy_center(160, 13, DARK_BLUE, "%s", label);
        return identity_band_hash();
    };

    const int old_mode = get_player_control_mode(0);
    const int old_four_yell = get_player_key_binding_for_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection), KEY_YELL);
    const int old_eight_yell = get_player_key_binding_for_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection), KEY_YELL);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    set_player_key_binding(0, KEY_YELL, SDLK_E);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    set_player_key_binding(0, KEY_YELL, SDLK_S);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    output->clearbuffer();
    spec.draw_content(&state);
    EXPECT_EQ(0, state.local_slot)
        << "global P7 must use local controller profile 1, not profile 3";
    EXPECT_EQ(static_cast<int>(SDLK_E),
              og::runtime::current_session->player_keys_[0][KEY_YELL])
        << "local player 1 uses E to yell in 4-direction mode";
    for (int y = 43; y < 51; ++y) {
        for (int x = 93; x < 101; ++x) {
            int pixel = -1;
            output->get_pixel(x, y, &pixel);
            EXPECT_EQ(PURE_BLACK, pixel)
                << "the TEAM face owns its whole label; no color chip at "
                << x << "," << y;
        }
    }
    const std::uint64_t selected_identity = identity_band_hash();
    EXPECT_EQ(expected_identity_hash("LOCAL PLAYER 1 / P7"),
              selected_identity);

    button* buttons = spec.buttons_accessor();
    const int count = spec.count_accessor();
    int highlighted = kSeatSettingsTeamIndex;
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ("TEAM 3", buttons[kSeatSettingsTeamIndex].label);
    EXPECT_EQ("4-DIRECTION", buttons[kSeatSettingsModeIndex].label);

    EXPECT_EQ("INPUT: WASD", buttons[kSeatSettingsInputRow].label)
        << "the cycler face names the seat's derived mapping";

    // §7.1: the ZOOM + HUD labels ride the same rewire pass, live from the
    // seat's viewscreen prefs (slot 0 -> viewob[0]).
    {
        viewscreen* const seat_view0 = output->viewob[0].get();
        ASSERT_NE(nullptr, seat_view0);
        const signed char old_radar = seat_view0->prefs[PREF_RADAR];
        const signed char old_life = seat_view0->prefs[PREF_LIFE];
        const Sint32 old_zoom = seat_view0->view_zoom_step_;
        seat_view0->prefs[PREF_RADAR] = PREF_RADAR_OFF;
        seat_view0->prefs[PREF_LIFE] = PREF_LIFE_TEXT;  // legacy => ON
        seat_view0->view_zoom_step_ = 2;
        spec.nav.rewire(buttons, count, highlighted);
        EXPECT_EQ("RADAR: OFF", buttons[kSeatSettingsHudRadarRow].label);
        EXPECT_EQ("HP: ON", buttons[kSeatSettingsHudLifeRow].label)
            << "legacy TEXT displays as ON";
        EXPECT_EQ("ZOOM: 0.8X", buttons[kSeatSettingsZoomRow].label);
        seat_view0->prefs[PREF_RADAR] = old_radar;
        seat_view0->prefs[PREF_LIFE] = old_life;
        seat_view0->view_zoom_step_ = old_zoom;
        spec.nav.rewire(buttons, count, highlighted);
    }

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ("8-DIRECTION", buttons[kSeatSettingsModeIndex].label);
    EXPECT_EQ(static_cast<int>(SDLK_S),
              og::runtime::current_session->player_keys_[0][KEY_YELL])
        << "local player 1 uses S to yell in 8-direction mode";

    // A joystick-driven seat reads the DEVICE bindings, not the keyboard
    // names it still reserves. Bind the profile directly: the content pass
    // only reads JoyData, so no SDL device is needed.
    // §7.1: the panel spans x=12..208 (top y=78, first binding line y=93)
    // and the ACTIONS column sits at x=104, so the movement-line hash stops
    // short of it.
    const auto movement_line_hash = [&] {
        std::uint64_t hash = 1469598103934665603ULL;
        for (int y = 93; y < 93 + font.sizey; ++y) {
            for (int x = 12; x < 104; ++x) {
                int pixel = 0;
                output->get_pixel(x, y, &pixel);
                hash ^= static_cast<std::uint8_t>(pixel);
                hash *= 1099511628211ULL;
            }
        }
        return hash;
    };
    const auto expected_movement_hash = [&](const std::string& line) {
        output->clearbuffer();
        output->draw_button(12, 78, 208, 161, 2, 1);
        font.write_xy(20, 93, DARK_BLUE, "%s", line.c_str());
        return movement_line_hash();
    };

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    const std::uint64_t keyboard_expected = expected_movement_hash(
        std::format("UP: {}",
                    player_control_key_display_name(0, KEY_UP)));
    output->clearbuffer();
    spec.draw_content(&state);
    EXPECT_EQ(keyboard_expected, movement_line_hash())
        << "a keyboard seat lists its key names";

    player_joy[0].index = 0;
    player_joy[0].key_type[KEY_UP] = JoyData::BUTTON;
    player_joy[0].key_index[KEY_UP] = 3;
    ASSERT_TRUE(playerHasJoystick(0));
    const std::uint64_t joystick_expected = expected_movement_hash("UP: B3");
    output->clearbuffer();
    spec.draw_content(&state);
    EXPECT_EQ(joystick_expected, movement_line_hash())
        << "a joystick seat lists its device bindings";
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ("INPUT: JOY1", buttons[kSeatSettingsInputRow].label);
    clear_player_joystick(0);
    EXPECT_EQ("WASD", og::ui::current_input_selection(0).name)
        << "unbinding the device falls the seat back to its keyboard name";

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    set_player_key_binding(0, KEY_YELL, old_four_yell);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    set_player_key_binding(0, KEY_YELL, old_eight_yell);
    set_player_control_mode(0, old_mode);
    og::ui::install_seat_settings_state_for_screen(nullptr);
}

TEST(ViewTeam, seat_settings_offline_p1_uses_profile1_when_roster_is_out_of_order)
{
    NetworkedRosterLobbyClient lobby;
    lobby.networked = false;
    lobby.active_local_count = 3;
    lobby.players.push_back(
        make_foreign_lobby_player(1, "local-two", "MY COMPANY", 0, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(2, "local-three", "MY COMPANY", 0, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(0, "local-one", "MY COMPANY", 0, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    const int old_mode = get_player_control_mode(0);
    const int old_four_yell = get_player_key_binding_for_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection), KEY_YELL);
    const int old_eight_yell = get_player_key_binding_for_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection), KEY_YELL);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    set_player_key_binding(0, KEY_YELL, SDLK_E);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    set_player_key_binding(0, KEY_YELL, SDLK_S);

    const og::sim::LobbyPlayer& p1 = lobby.players.back();
    og::ui::SeatSettingsScreenState state{
        // Offline/legacy callers may not have an authority-issued seat token;
        // resolution must then use the stable displayed player index.
        .seat_id = og::sim::kInvalidLobbySeatId,
        .player_index = p1.player_index,
        .local_slot = 2,
    };
    og::ui::install_seat_settings_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        og::ui::seat_settings_menu_screen_spec();
    button* buttons = spec.buttons_accessor();
    const int count = spec.count_accessor();
    int highlighted = kSeatSettingsModeIndex;

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ(0, state.local_slot)
        << "offline displayed P1 must resolve by dense P# order";
    EXPECT_EQ(static_cast<int>(SDLK_E),
              og::runtime::current_session->player_keys_[0][KEY_YELL]);

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ(0, state.local_slot);
    EXPECT_EQ(static_cast<int>(SDLK_S),
              og::runtime::current_session->player_keys_[0][KEY_YELL]);

    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    set_player_key_binding(0, KEY_YELL, old_four_yell);
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::EightDirection));
    set_player_key_binding(0, KEY_YELL, old_eight_yell);
    set_player_control_mode(0, old_mode);
    og::ui::install_seat_settings_state_for_screen(nullptr);
}

TEST(ViewTeam, seat_settings_remove_uses_exact_token_and_compacts_profiles)
{
    InputHardwareSnapshotGuard input_guard;
    picker_testing_yes_or_no_queue_clear();
    reset_default_player_controls();
    set_player_control_mode(
        0, static_cast<int>(ControlDirectionMode::FourDirection));
    set_player_control_mode(
        1, static_cast<int>(ControlDirectionMode::EightDirection));

    NetworkedRosterLobbyClient lobby;
    lobby.local_indices = {1, 4};
    lobby.active_local_count = 2;
    lobby.players.push_back(
        make_foreign_lobby_player(4, "net-second", "MY COMPANY", 0, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(1, "net-first", "MY COMPANY", 0, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    const auto selected = std::find_if(
        lobby.players.begin(), lobby.players.end(),
        [](const og::sim::LobbyPlayer& player) {
            return player.player_index == 1;
        });
    ASSERT_NE(lobby.players.end(), selected);
    const std::uint8_t selected_index = selected->player_index;
    const og::sim::LobbySeatId selected_token = selected->seat_id;
    og::ui::SeatSettingsScreenState state{
        .seat_id = selected_token,
        .player_index = selected_index,
        .local_slot = 0,
    };
    og::ui::install_seat_settings_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        og::ui::seat_settings_menu_screen_spec();
    ASSERT_NE(nullptr, spec.on_spec_row);
    ASSERT_NE(nullptr, spec.frame_tick);
    button* buttons = spec.buttons_accessor();
    const int count = spec.count_accessor();
    int highlighted = kSeatSettingsRemoveIndex;
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ("REMOVE PLAYER",
              buttons[kSeatSettingsRemoveIndex].label);

    // A NO answer is a full stop. The prompt is deliberately NO-first
    // BECAUSE this branch throws a seat (and its key bindings) away: a
    // declined REMOVE must ask authority for nothing at all.
    picker_testing_yes_or_no_queue_push(false);
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kSeatSettingsRemoveIndex, &state));
    EXPECT_TRUE(lobby.remove_seat_calls.empty())
        << "a declined REMOVE must not ask authority to drop the seat";
    EXPECT_FALSE(state.removed) << "and the editor stays open on its seat";
    EXPECT_EQ(2u, lobby.local_indices.size())
        << "both seats are still seated";
    EXPECT_EQ(0, picker_testing_yes_or_no_queue_remaining())
        << "the prompt WAS put to the player; only the answer was no";

    // REMOVE is deliberately NO-first; the queued affirmative drives the
    // destructive branch without weakening the live confirmation contract.
    picker_testing_yes_or_no_queue_push(true);
    EXPECT_EQ(
        MENU_REDRAW,
        spec.on_spec_row(kSeatSettingsRemoveIndex, &state));
    ASSERT_EQ(1u, lobby.remove_seat_calls.size());
    EXPECT_EQ(
        std::make_pair(selected_index, selected_token),
        lobby.remove_seat_calls.front())
        << "the dense P# and authority token must name the same live seat";
    EXPECT_TRUE(state.removed);
    EXPECT_EQ(0, picker_testing_yes_or_no_queue_remaining())
        << "the accepted answer is consumed too";
    EXPECT_FALSE(spec.frame_tick(&state, 0))
        << "the editor exits immediately after its selected seat leaves";
    ASSERT_TRUE(lobby.active_local_count.has_value());
    EXPECT_EQ(1u, *lobby.active_local_count);
    EXPECT_EQ(std::vector<std::uint8_t>({4}), lobby.local_indices);

    // Local profile 2 follows its surviving seat down to profile 1; the
    // removed profile rotates to the inactive tail for the next added seat.
    EXPECT_EQ(
        static_cast<int>(ControlDirectionMode::EightDirection),
        get_player_control_mode(0));
    EXPECT_EQ(
        static_cast<int>(ControlDirectionMode::FourDirection),
        get_player_control_mode(1));
    EXPECT_EQ(
        static_cast<int>(SDLK_UP),
        get_player_key_binding_for_mode(
            0, static_cast<int>(ControlDirectionMode::EightDirection),
            KEY_UP));
    EXPECT_EQ(
        static_cast<int>(SDLK_W),
        get_player_key_binding_for_mode(
            1, static_cast<int>(ControlDirectionMode::FourDirection),
            KEY_UP));

    // Drive the real Base Camp ADD PLAYER boundary through the first BARE
    // slot (this machine holds one seat, so slot one is the door). Authority
    // appends the replacement to this machine's local-seat order, so it must
    // resolve to the freed tail profile (WASD), not clone the surviving arrow
    // profile.
    og::ui::install_seat_settings_state_for_screen(nullptr);
    lobby.seat_to_publish_on_add =
        make_foreign_lobby_player(
            7, "net-readded", "MY COMPANY", 0, 0);
    og::ui::BaseCampScreenState base_state;
    og::ui::base_camp_refresh_rows(base_state);
    og::ui::install_base_camp_state_for_screen(&base_state);
    const og::ui::MenuScreenSpec& base_spec =
        *og::ui::menu_screen_host(
             og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, base_spec.on_spec_row);
    EXPECT_EQ(
        MENU_OK,
        base_spec.on_spec_row(kBaseCampSeatCardBase + 1, &base_state));
    ASSERT_TRUE(lobby.active_local_count.has_value());
    EXPECT_EQ(2u, *lobby.active_local_count);
    EXPECT_EQ(
        std::vector<std::uint8_t>({4, 7}), lobby.local_indices);
    EXPECT_EQ(1, lobby.add_seat_calls);
    og::ui::install_base_camp_state_for_screen(nullptr);

    const auto replacement = std::find_if(
        lobby.players.begin(), lobby.players.end(),
        [](const og::sim::LobbyPlayer& candidate) {
            return candidate.player_index == 7;
        });
    ASSERT_NE(lobby.players.end(), replacement);
    og::ui::SeatSettingsScreenState replacement_state{
        .seat_id = replacement->seat_id,
        .player_index = replacement->player_index,
        .local_slot = 0,
    };
    og::ui::install_seat_settings_state_for_screen(
        &replacement_state);
    buttons = spec.buttons_accessor();
    highlighted = kSeatSettingsModeIndex;
    spec.nav.rewire(buttons, spec.count_accessor(), highlighted);
    EXPECT_EQ(1, replacement_state.local_slot);
    EXPECT_EQ(
        static_cast<int>(SDLK_W),
        get_player_key_binding_for_mode(
            replacement_state.local_slot,
            static_cast<int>(ControlDirectionMode::FourDirection),
            KEY_UP));
    EXPECT_EQ(
        static_cast<int>(SDLK_D),
        get_player_key_binding_for_mode(
            replacement_state.local_slot,
            static_cast<int>(ControlDirectionMode::FourDirection),
            KEY_RIGHT));
    EXPECT_EQ(
        MENU_OK,
        spec.on_spec_row(
            kSeatSettingsResetIndex, &replacement_state));
    EXPECT_EQ(
        static_cast<int>(SDLK_W),
        get_player_key_binding_for_mode(
            replacement_state.local_slot,
            static_cast<int>(ControlDirectionMode::FourDirection),
            KEY_UP))
        << "RESET must follow the freed profile's factory identity";
    EXPECT_EQ(
        static_cast<int>(SDLK_D),
        get_player_key_binding_for_mode(
            replacement_state.local_slot,
            static_cast<int>(ControlDirectionMode::FourDirection),
            KEY_RIGHT));

    picker_testing_yes_or_no_queue_clear();
    reset_default_player_controls();
    og::ui::install_seat_settings_state_for_screen(nullptr);
}

// Offline, the LAST seat cannot leave: there is nobody left to hand the
// game to, so the row is a no-op that never even puts the question. Asking
// and then refusing would be worse than not asking — the player answers YES
// and watches nothing happen. (Networked, the same row IS offered: leaving
// the last local seat there means spectating, which is a real thing to do.)
TEST(ViewTeam, seat_settings_remove_never_asks_the_last_offline_seat)
{
    InputHardwareSnapshotGuard input_guard;
    picker_testing_yes_or_no_queue_clear();
    reset_default_player_controls();

    NetworkedRosterLobbyClient lobby;
    lobby.networked = false;
    lobby.local_indices = {0};
    lobby.active_local_count = 1;
    lobby.players.push_back(
        make_foreign_lobby_player(0, "solo", "MY COMPANY", 0, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::SeatSettingsScreenState state{
        .seat_id = lobby.players.front().seat_id,
        .player_index = lobby.players.front().player_index,
        .local_slot = 0,
    };
    og::ui::install_seat_settings_state_for_screen(&state);
    const og::ui::MenuScreenSpec& spec =
        og::ui::seat_settings_menu_screen_spec();
    ASSERT_NE(nullptr, spec.on_spec_row);

    // A YES is queued: if the row asked, it would remove the seat.
    picker_testing_yes_or_no_queue_push(true);
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kSeatSettingsRemoveIndex, &state));
    EXPECT_TRUE(lobby.remove_seat_calls.empty())
        << "the last offline seat is never dropped";
    EXPECT_FALSE(state.removed);
    EXPECT_EQ(1u, lobby.local_indices.size());
    EXPECT_EQ(1, picker_testing_yes_or_no_queue_remaining())
        << "the question was never put to the player";

    // The paired control: with a SECOND offline seat the same row does ask,
    // and the queued YES drops the seat.
    lobby.local_indices.push_back(1);
    lobby.active_local_count = 2;
    lobby.players.push_back(
        make_foreign_lobby_player(1, "duo", "MY COMPANY", 0, 0));
    EXPECT_EQ(MENU_REDRAW,
              spec.on_spec_row(kSeatSettingsRemoveIndex, &state));
    ASSERT_EQ(1u, lobby.remove_seat_calls.size());
    EXPECT_TRUE(state.removed);
    EXPECT_EQ(0, picker_testing_yes_or_no_queue_remaining())
        << "this time the answer was consumed";

    picker_testing_yes_or_no_queue_clear();
    reset_default_player_controls();
    og::ui::install_seat_settings_state_for_screen(nullptr);
}

TEST(ViewTeam, base_camp_zero_seat_state_activates_through_the_first_slot)
{
    FactoryMappingGuard mapping_guard;
    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    PlayerCountGuard player_count_guard(save);
    save.reset();
    save.numplayers = 0;
    save.current_campaign = "gladiator";

    NetworkedRosterLobbyClient lobby;
    lobby.players.push_back(
        make_foreign_lobby_player(6, "spectator", "WATCHING BAND", 0, 0));
    lobby.players.front().team = 0;
    lobby.active_local_count = 0;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.on_spec_row);

    // Local sessions own every synthetic seat, including the one retained
    // for a zero-player spectator. They do not need a network ownership list.
    // The old Player Settings right-click painted a separate SPECTATOR status;
    // Base Camp makes that state actionable in place — the seat reads SPEC and
    // the slot beside it is the ADD PLAYER door.
    lobby.networked = false;
    lobby.local_indices.clear();
    {
        og::ui::BaseCampScreenState state;
        og::ui::base_camp_refresh_rows(state);
        ASSERT_EQ(1u, state.seats.size());
        ASSERT_EQ(1u, state.local_seat_indices.size());
        EXPECT_EQ(6, state.local_seat_indices.front());

        og::ui::install_base_camp_state_for_screen(&state);
        button* buttons = picker_createmenu_buttons();
        int highlighted = kBaseCampSeatCardBase;
        spec.nav.rewire(
            buttons, picker_createmenu_button_count(), highlighted);
        EXPECT_FALSE(buttons[kBaseCampSeatCardBase].hidden);
        EXPECT_EQ("P7 SPEC  ", buttons[kBaseCampSeatCardBase].label);
        // The door out of the spectator state is the slot beside the SPEC
        // card, not a [+] somewhere else on the row.
        EXPECT_FALSE(buttons[kBaseCampSeatCardBase + 1].hidden);
        EXPECT_EQ("ADD PLAYER", buttons[kBaseCampSeatCardBase + 1].label);
        ASSERT_NE(nullptr,
                  spec.rows[kBaseCampSeatCardBase + 1].state_override);
        EXPECT_EQ(
            og::ui::RowState::Visible,
            spec.rows[kBaseCampSeatCardBase + 1].state_override(
                og::ui::MenuLabelContext{}));
        // The SPEC card itself opens its own editor rather than popping a
        // note about a button that no longer exists.
        EXPECT_TRUE(lobby.seat_team_calls.empty());
        og::ui::install_base_camp_state_for_screen(nullptr);
    }

    // A current network spectator publishes no owned placeholder at all:
    // the dormant reconnect token is server-private, so the client sees zero
    // cards and cannot READY. The first slot asks authority to activate and
    // publish P1.
    lobby.networked = true;
    lobby.players.clear();
    lobby.local_indices.clear();
    lobby.active_local_count = 0;
    lobby.seat_to_publish_on_add =
        make_foreign_lobby_player(0, "net-me", "WATCHING BAND", 0, 0);
    {
        og::ui::BaseCampScreenState state;
        og::ui::base_camp_refresh_rows(state);
        EXPECT_TRUE(state.seats.empty());
        EXPECT_TRUE(state.local_seat_indices.empty());

        og::ui::install_base_camp_state_for_screen(&state);
        button* buttons = picker_createmenu_buttons();
        int highlighted = kBaseCampSeatCardBase;
        spec.nav.rewire(
            buttons, picker_createmenu_button_count(), highlighted);
        // Four ADD PLAYER slots and no card at all: the rail of a machine
        // sitting in a lobby with nobody of its own in it.
        for (int slot = 0; slot < kBaseCampSeatCardsPerPage; ++slot)
        {
            EXPECT_FALSE(buttons[kBaseCampSeatCardBase + slot].hidden)
                << slot;
            EXPECT_EQ("ADD PLAYER",
                      buttons[kBaseCampSeatCardBase + slot].label)
                << slot;
        }
        EXPECT_TRUE(buttons[kCreateMenuReadyIndex].hidden);
        ASSERT_NE(nullptr,
                  spec.rows[kBaseCampSeatCardBase].state_override);
        EXPECT_EQ(
            og::ui::RowState::Visible,
            spec.rows[kBaseCampSeatCardBase].state_override(
                og::ui::MenuLabelContext{}));
        EXPECT_TRUE(lobby.seat_team_calls.empty());

        // Activating slot zero asks authority to activate the dormant token
        // and publish its new active seat. One touch-collapsed duplicate is
        // debounced.
        trace_clear();
        EXPECT_EQ(MENU_OK,
                  spec.on_spec_row(kBaseCampSeatCardBase, &state));
        ASSERT_EQ(1, lobby.add_seat_calls);
        ASSERT_TRUE(lobby.active_local_count.has_value());
        EXPECT_EQ(1u, *lobby.active_local_count);
        buttons = picker_createmenu_buttons();
        spec.nav.rewire(
            buttons, picker_createmenu_button_count(), highlighted);
        EXPECT_EQ("P1 WASD  ", buttons[kBaseCampSeatCardBase].label);
        // The seat landed in slot zero, so the SECOND slot is the door now —
        // and the debounce is on the DOOR, not on the ordinal.
        EXPECT_EQ(MENU_OK,
                  spec.on_spec_row(kBaseCampSeatCardBase + 1, &state));
        EXPECT_EQ(1, lobby.add_seat_calls);
        EXPECT_TRUE(trace_contains("basecamp", "seat_add_debounced"));
        og::ui::install_base_camp_state_for_screen(nullptr);
    }

    save.reset();
}

// #249: a phone is a single-seat device — its touchscreen is the only
// controller it has. The card names the SCREEN (naming a keyboard mapping
// would name keys the device does not have), the rail shrinks to ONE slot
// while nothing else is attached (an offer the hardware cannot accept is
// worse than no offer), and a seat the player cycled onto a real pad keeps
// naming that pad.
TEST(ViewTeam, base_camp_single_seat_device_names_screen_and_closes_the_rail)
{
    FactoryMappingGuard mapping_guard;
    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.save_name = "MY COMPANY";
    auto hero = std::make_unique<guy>(FAMILY_SOLDIER);
    hero->name = "PHONE HERO";
    hero->teamnum = 0;
    save.team_list[0] = std::move(hero);
    save.team_size = 1;

    NetworkedRosterLobbyClient lobby;
    lobby.networked = false;
    lobby.local_indices = {0};
    lobby.players.push_back(
        make_foreign_lobby_player(0, "net-me", "MY COMPANY", 0, 0));
    lobby.active_local_count = 1u;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    ASSERT_NE(nullptr, spec.nav.rewire);
    ASSERT_NE(nullptr, spec.on_spec_row);
    ASSERT_NE(nullptr, spec.rows[kBaseCampSeatCardBase + 1].state_override);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    ASSERT_EQ(1u, state.seats.size());
    ASSERT_EQ(1u, state.local_seat_indices.size());
    og::ui::install_base_camp_state_for_screen(&state);

    int highlighted = kBaseCampSeatCardBase;
    button* buttons = picker_createmenu_buttons();
    spec.nav.rewire(buttons, picker_createmenu_button_count(), highlighted);
    // Desktop: the card names the seat's keyboard mapping, and three ADD
    // PLAYER slots stand beside it on the fixed grid.
    EXPECT_EQ("P1 WASD  ", buttons[kBaseCampSeatCardBase].label);
    EXPECT_EQ(og::ui::RowState::Visible,
              spec.rows[kBaseCampSeatCardBase + 1].state_override(
                  og::ui::MenuLabelContext{}));
    EXPECT_EQ(8, buttons[kBaseCampSeatCardBase].x);
    EXPECT_EQ(86, buttons[kBaseCampSeatCardBase + 1].x);
    EXPECT_EQ("ADD PLAYER", buttons[kBaseCampSeatCardBase + 1].label);

    input_hardware_state().single_seat_device = true;
    buttons = picker_createmenu_buttons();
    spec.nav.rewire(buttons, picker_createmenu_button_count(), highlighted);
    EXPECT_EQ("P1 SCRN  ", buttons[kBaseCampSeatCardBase].label);
    // The phone's rail is ONE card and nothing else: no slot on this device
    // can be claimed, so no slot is offered. The lone card starts where every
    // other left-aligned control does.
    EXPECT_EQ(8, buttons[kBaseCampSeatCardBase].x);
    EXPECT_EQ(buttons[kCreateMenuBackIndex].x,
              buttons[kBaseCampSeatCardBase].x)
        << "the lone card opens on BACK's left edge";
    for (int slot = 1; slot < kBaseCampSeatCardsPerPage; ++slot)
    {
        EXPECT_TRUE(buttons[kBaseCampSeatCardBase + slot].hidden)
            << "slot " << slot << " must not offer a seat the phone cannot "
                                  "seat";
        EXPECT_EQ(og::ui::RowState::Hidden,
                  spec.rows[kBaseCampSeatCardBase + slot].state_override(
                      og::ui::MenuLabelContext{}))
            << "slot " << slot;
    }
    EXPECT_LE(buttons[kBaseCampSeatCardBase].label.size(),
              static_cast<std::size_t>(kBaseCampSeatCardLabelBudget));
    EXPECT_EQ(' ', buttons[kBaseCampSeatCardBase].label.back())
        << "the team-chip clearance pad is load-bearing";
    // A slot the device cap hides is still the add DOOR if something drives
    // it anyway (a stale click, a scripted dispatch): the gate lives in the
    // handler, so it answers with the hardware instruction, not a seat.
    trace_clear();
    EXPECT_EQ(MENU_OK, spec.on_spec_row(kBaseCampSeatCardBase + 1, &state));
    EXPECT_TRUE(trace_contains("popup", "ATTACH A GAMEPAD TO ADD SEATS"));
    EXPECT_EQ(0, lobby.add_seat_calls);

    // A pad the seat was cycled onto is a real controller: it keeps its name.
    player_joy[0].index = 0;
    buttons = picker_createmenu_buttons();
    spec.nav.rewire(buttons, picker_createmenu_button_count(), highlighted);
    EXPECT_EQ("P1 JOY1  ", buttons[kBaseCampSeatCardBase].label);

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// ---------------------------------------------------------------------------
// Empty-state treatment: the fixed View Team-style grey roster panel remains
// visible with zero rows and the content pass centers the ORANGE line inside
// it.
//
// The panel is draw_button(8,28,311,160,2,1) — a two-ring bevel (top 15,
// left 14, right 12, bottom 11) around a flat face of 13 — and the empty
// line is write_xy_center(160, 92, ORANGE_START, "NO SOLDIERS - HIRE YOUR
// FIRST"), which the 6px advance centers starting at x=73. Both are read back
// off the canvas here, and the null install and an installed-but-empty state
// are required to paint the panel band IDENTICALLY.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_empty_state_draws_framed_panel)
{
    const og::ui::MenuScreenHost& host =
        og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild);
    ASSERT_EQ(og::ui::MenuScreenHost::Kind::Engine, host.kind);
    const og::ui::MenuScreenSpec& spec = *host.spec;
    ASSERT_NE(nullptr, spec.draw_background);
    ASSERT_NE(nullptr, spec.draw_content);

    screen* const output = og::runtime::current_session->myscreen_;
    ASSERT_NE(nullptr, output);

    // Null state == zero visible rows == the empty-roster shape.
    og::ui::install_base_camp_state_for_screen(nullptr);
    output->fastbox(0, 0, 320, 200, PURE_BLACK);
    spec.draw_background(nullptr);

    // The panel's own chrome, drawn regardless of state.
    const auto pixel = [&](int x, int y) {
        int index = -1;
        output->get_pixel(x, y, &index);
        return index;
    };
    EXPECT_EQ(15, pixel(9, 28)) << "panel top bevel";
    EXPECT_EQ(14, pixel(8, 29)) << "panel left bevel";
    EXPECT_EQ(12, pixel(311, 29)) << "panel right bevel";
    EXPECT_EQ(11, pixel(9, 160)) << "panel bottom bevel";
    EXPECT_EQ(13, pixel(160, 140)) << "panel grey face";
    EXPECT_EQ(13, pixel(20, 50)) << "panel grey face";

    spec.draw_content(nullptr);

    text& font = output->text_normal;
    ASSERT_NE(nullptr, font.letters);
    ASSERT_TRUE(font.letters->valid());
    ASSERT_EQ(5, (int)font.sizex) << "the 5x5 text font sets the 6px advance";
    const std::size_t stride = static_cast<std::size_t>(font.sizex) *
                               static_cast<std::size_t>(font.sizey);
    const auto expect_empty_state_glyph = [&](char letter, int x, int y) {
        const unsigned char* const glyph =
            font.letters->data.get() +
            static_cast<std::size_t>(static_cast<unsigned char>(letter)) *
                stride;
        int opaque = 0;
        for (Sint32 row = 0; row < font.sizey; ++row)
            for (Sint32 col = 0; col < font.sizex; ++col)
            {
                if (glyph[static_cast<std::size_t>(row * font.sizex + col)] == 0)
                    continue;
                ++opaque;
                EXPECT_EQ(static_cast<int>(ORANGE_START), pixel(x + col, y + row))
                    << "empty-state '" << letter << "' pixel " << col << ","
                    << row;
            }
        EXPECT_GT(opaque, 0) << "glyph has ink to check";
    };
    // "NO SOLDIERS - HIRE YOUR FIRST" is 29 characters on a 6px advance, so
    // centering on x=160 starts it at 73 and ends the last glyph at 241.
    constexpr int kEmptyLineY = 92;
    constexpr int kEmptyLineX = 73;
    expect_empty_state_glyph('N', kEmptyLineX, kEmptyLineY);
    expect_empty_state_glyph('T', kEmptyLineX + 28 * 6, kEmptyLineY);

    // No roster row is inked: the first row's name cell is bare face.
    for (Sint32 row = 0; row < font.sizey; ++row)
        for (Sint32 col = 0; col < font.sizex; ++col)
            EXPECT_EQ(13, pixel(88 + col, 47 + row))
                << "an empty roster must not ink a row name (" << col << ","
                << row << ")";

    // Capture the whole panel band for the identity comparison below.
    const auto capture_panel = [&] {
        std::vector<int> band;
        band.reserve(304 * 133);
        for (int y = 28; y <= 160; ++y)
            for (int x = 8; x <= 311; ++x)
                band.push_back(pixel(x, y));
        return band;
    };
    const std::vector<int> null_band = capture_panel();

    // An installed-but-empty state windows zero rows and draws the same
    // shape (the page model clamps to an empty slot list).
    og::ui::BaseCampScreenState empty_state;
    og::ui::install_base_camp_state_for_screen(&empty_state);
    output->fastbox(0, 0, 320, 200, PURE_BLACK);
    spec.draw_background(&empty_state);
    spec.draw_content(&empty_state);
    EXPECT_EQ(null_band, capture_panel())
        << "an installed-but-empty state must paint the same empty panel as "
           "the null install";
    og::ui::install_base_camp_state_for_screen(nullptr);
}

// ---------------------------------------------------------------------------
// §2.6 READY twin (stage ready-go-slot): a networked joiner gets READY in
// GO's exact rect; the click drives the shared lobby flag through the
// production ToggleLobbyReady handler with the client deploy gate
// (cross-control OFF + brought-but-benched => popup; active empty-roster
// seats have no deploy minimum [NET-R9]; cross-control ON removes it too).
// True zero-seat clients have no READY twin and are covered separately.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_ready_twin_toggles_and_gates)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.save_name = "JOINER BAND";

    auto own = std::make_unique<guy>(FAMILY_SOLDIER);
    own->name = "OWN FRONT";
    save.team_list[0] = std::move(own);
    save.team_size = 1;

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;
    lobby.local_indices = {7};
    lobby.players.push_back(
        make_foreign_lobby_player(3, "net-host", "IRON HOST BAND", 1, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(7, "net-me", "JOINER BAND", 1, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    og::ui::BaseCampScreenState state;
    og::ui::base_camp_refresh_rows(state);
    og::ui::install_base_camp_state_for_screen(&state);

    const og::ui::MenuScreenSpec& spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    button* buttons = picker_createmenu_buttons();
    const int count = picker_createmenu_button_count();
    int highlighted = 0;
    spec.nav.rewire(buttons, count, highlighted);

    // The dual-role slot: READY occupies GO's exact rect on a joiner.
    EXPECT_TRUE(buttons[kCreateMenuGoIndex].hidden);
    ASSERT_FALSE(buttons[kCreateMenuReadyIndex].hidden);
    EXPECT_EQ(buttons[kCreateMenuGoIndex].x,
              buttons[kCreateMenuReadyIndex].x);
    EXPECT_EQ(buttons[kCreateMenuGoIndex].sizex,
              buttons[kCreateMenuReadyIndex].sizex);
    EXPECT_EQ("READY", buttons[kCreateMenuReadyIndex].label);
    EXPECT_EQ(kCreateMenuReadyIndex,
              buttons[kCreateMenuNetworkingIndex].nav.right)
        << "the strip chains into the visible half of the pair";
    {
        const og::ui::ReadyGoPresentation p =
            picker_compute_ready_go_presentation();
        EXPECT_EQ(og::ui::ReadyGoState::ClientUnready, p.state);
        EXPECT_EQ(og::ui::kReadyGoFaceUnready, p.face_color);
    }

    // Deployed roster: the toggle acts directly through the Base Camp
    // twin's own ordinal -- the click dispatches the READY descriptor's own
    // action through do_call.
    ASSERT_EQ(button_action_id(ButtonAction::ToggleLobbyReady),
              buttons[kCreateMenuReadyIndex].myfun);
    vbutton ready_dispatcher;
    EXPECT_EQ(MENU_OK,
              ready_dispatcher.do_call(buttons[kCreateMenuReadyIndex].myfun,
                                       buttons[kCreateMenuReadyIndex].arg1));
    ASSERT_EQ(1u, lobby.ready_calls.size());
    EXPECT_TRUE(lobby.ready_calls[0]);
    EXPECT_TRUE(lobby.ready_state);
    {
        const og::ui::ReadyGoPresentation p =
            picker_compute_ready_go_presentation();
        EXPECT_EQ(og::ui::ReadyGoState::ClientReady, p.state);
        EXPECT_EQ("UNREADY", p.label);
        EXPECT_EQ(og::ui::kReadyGoFaceGo, p.face_color);
    }
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_EQ("UNREADY", buttons[kCreateMenuReadyIndex].label)
        << "the rewire stamps the presentation label on the descriptor";
    EXPECT_EQ(MENU_OK, teams_toggle_ready());
    ASSERT_EQ(2u, lobby.ready_calls.size());
    EXPECT_FALSE(lobby.ready_calls[1]);

    // Brought-but-benched + cross-control OFF: the ready click popups and
    // sends nothing (§2.6 client gate).
    save.team_list[0]->deployed = false;
    save.cross_control = 0;
    trace_clear();
    EXPECT_EQ(MENU_OK, teams_toggle_ready());
    EXPECT_TRUE(trace_contains("basecamp", "ready_gated"));
    EXPECT_TRUE(trace_contains("popup", "DEPLOY AT LEAST ONE"));
    EXPECT_EQ(2u, lobby.ready_calls.size()) << "gated click sends nothing";

    // Cross-control ON removes the per-machine minimum.
    save.cross_control = 1;
    EXPECT_EQ(MENU_OK, teams_toggle_ready());
    ASSERT_EQ(3u, lobby.ready_calls.size());
    EXPECT_TRUE(lobby.ready_calls[2]);
    lobby.ready_state = false;
    save.cross_control = 0;

    // Active seat with an empty roster: readies freely [NET-R9]; the slot
    // stays visible and reachable on an all-foreign display. A true zero-seat
    // spectator has no READY action.
    save.team_list[0].reset();
    save.team_size = 0;
    og::ui::base_camp_refresh_rows(state);
    spec.nav.rewire(buttons, count, highlighted);
    EXPECT_FALSE(buttons[kCreateMenuReadyIndex].hidden)
        << "[NET-R9]: the active empty-roster seat keeps the READY button";
    trace_clear();
    EXPECT_EQ(MENU_OK, teams_toggle_ready());
    ASSERT_EQ(4u, lobby.ready_calls.size());
    EXPECT_TRUE(lobby.ready_calls[3]);
    EXPECT_FALSE(trace_contains("popup", "DEPLOY AT LEAST ONE"));

    // The engine's per-frame bindings (the runner's label/color pass)
    // re-derive the twin from the same presentation — drive the spec-row
    // formatters directly (both label states, both faces).
    const og::ui::MenuButtonSpec& ready_row =
        spec.rows[kCreateMenuReadyIndex];
    ASSERT_NE(nullptr, ready_row.label_binding.formatter);
    ASSERT_NE(nullptr, ready_row.color);
    og::ui::MenuLabelContext binding_context;
    lobby.ready_state = false;
    EXPECT_EQ("READY", ready_row.label_binding.formatter(binding_context));
    EXPECT_EQ(og::ui::kReadyGoFaceUnready, ready_row.color(binding_context));
    lobby.ready_state = true;
    EXPECT_EQ("UNREADY", ready_row.label_binding.formatter(binding_context));
    EXPECT_EQ(og::ui::kReadyGoFaceGo, ready_row.color(binding_context));
    const og::ui::MenuButtonSpec& go_row = spec.rows[kCreateMenuGoIndex];
    ASSERT_NE(nullptr, go_row.color);
    EXPECT_EQ(og::ui::kReadyGoFaceGrey, go_row.color(binding_context))
        << "GO keeps the default face while hidden on a joiner";

    // Base Camp is the sole ready affordance: re-running its own rewire
    // (the MATCHUP READY mirror retired with that screen, #218) must not
    // touch the lobby flag.
    int rewire_highlight = kCreateMenuReadyIndex;
    spec.nav.rewire(buttons, count, rewire_highlight);
    EXPECT_FALSE(buttons[kCreateMenuReadyIndex].hidden);
    EXPECT_EQ(4u, lobby.ready_calls.size())
        << "a visibility rewire must not toggle readiness";

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

// ---------------------------------------------------------------------------
// §2.6 host GO gating (states 3-4): a networked host's GO pre-checks the
// lobby BEFORE sending — machines-not-ready popups WAITING FOR: <companies>
// (rule 3 outranks rule 4), an all-benched lobby popups NO ONE IS DEPLOYED,
// and only a fully-gated GO sends the start request. A denial that arrives
// asynchronously (the [NET-R4] echo) still renders its reason, and the solo
// deploy popup carries the §2.6 state-2 wording.
// ---------------------------------------------------------------------------
TEST(ViewTeam, base_camp_go_host_gate_popups_and_denial_display)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.save_name = "HOST BAND";

    auto own = std::make_unique<guy>(FAMILY_SOLDIER);
    own->name = "HOST FRONT";
    save.team_list[0] = std::move(own);
    save.team_size = 1;

    NetworkedRosterLobbyClient lobby;
    lobby.host = true;
    lobby.local_indices = {0};
    {
        og::sim::LobbyPlayer self =
            make_foreign_lobby_player(0, "net-host", "HOST BAND", 1, 0);
        self.is_host = true;
        lobby.players.push_back(std::move(self));
    }
    lobby.players.push_back(
        make_foreign_lobby_player(3, "net-join", "IRON JOIN BAND", 1, 0));
    ActivePickerLobbyClientGuard client_guard(&lobby);

    const og::ui::MenuScreenSpec& tb_spec =
        *og::ui::menu_screen_host(og::ui::MenuScreenId::TeamBuild).spec;
    const og::ui::MenuButtonSpec& go_row = tb_spec.rows[kCreateMenuGoIndex];
    ASSERT_NE(nullptr, go_row.color);
    og::ui::MenuLabelContext binding_context;

    // State 3, rule 3: the joiner machine is unready — popup names it, no
    // request is sent. The GO color binding stamps the yellow face.
    {
        const og::ui::ReadyGoPresentation p =
            picker_compute_ready_go_presentation();
        EXPECT_EQ(og::ui::ReadyGoState::HostGated, p.state);
        EXPECT_EQ(og::ui::kReadyGoFaceGated, p.face_color);
        EXPECT_EQ(og::ui::kReadyGoFaceGated, go_row.color(binding_context));
    }
    trace_clear();
    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(trace_contains("basecamp", "go_gated ready=0/1"));
    EXPECT_TRUE(trace_contains("popup", "WAITING FOR:"));
    EXPECT_TRUE(trace_contains("popup", "IRON JOIN BAND"))
        << "the blocker popup names the unready company";
    EXPECT_FALSE(lobby.requested) << "state 3 sends NOTHING";

    // Rule 4 after rule 3 clears: everyone ready but every slot benched.
    lobby.players[1].ready = true;
    lobby.players[0].character_slots[0].deployed = false;
    lobby.players[1].character_slots[0].deployed = false;
    save.team_list[0]->deployed = false;
    trace_clear();
    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(trace_contains("popup", "NO ONE IS DEPLOYED"));
    EXPECT_FALSE(lobby.requested);
    {
        const og::ui::ReadyGoPresentation p =
            picker_compute_ready_go_presentation();
        EXPECT_EQ(og::ui::ReadyGoState::HostGated, p.state);
    }

    // Gates met => the request goes out (state 4, green face).
    lobby.players[0].character_slots[0].deployed = true;
    lobby.players[1].character_slots[0].deployed = true;
    save.team_list[0]->deployed = true;
    {
        const og::ui::ReadyGoPresentation p =
            picker_compute_ready_go_presentation();
        EXPECT_EQ(og::ui::ReadyGoState::HostGo, p.state);
        EXPECT_EQ(og::ui::kReadyGoFaceGo, p.face_color);
        EXPECT_EQ(og::ui::kReadyGoFaceGo, go_row.color(binding_context))
            << "the color binding stamps the green face on the last ready";
    }
    trace_clear();
    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(lobby.requested);
    EXPECT_FALSE(trace_contains("popup", "WAITING FOR:"));

    // An async server denial that beat the pre-check still renders its
    // reason from the cached echo (best-effort, [NET-R4] client mirror).
    lobby.requested = false;
    lobby.denial = og::sim::StartDenialReason::MachinesNotReady;
    lobby.players[1].ready = false;
    trace_clear();
    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(trace_contains("popup", "WAITING FOR:"))
        << "the pre-check catches it, or the denial display does — either "
           "way the reason shows";

    og::ui::install_base_camp_state_for_screen(nullptr);
    save.reset();
}

TEST(ViewTeam, base_camp_go_uses_explicit_local_seat_teams_for_control_gate)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 2;
    save.allied_mode = 0; // legacy Split would derive teams 0 and 1
    save.current_campaign = "gladiator";
    save.scen_num = 1;

    for (int slot = 0; slot < 2; ++slot)
    {
        save.team_list[static_cast<std::size_t>(slot)] = std::make_unique<guy>(FAMILY_SOLDIER);
        save.team_list[static_cast<std::size_t>(slot)]->teamnum = 0;
        save.team_list[static_cast<std::size_t>(slot)]->deployed = true;
    }
    save.team_size = 2;

    NetworkedRosterLobbyClient lobby;
    lobby.networked = false;
    lobby.players.push_back(
        make_foreign_lobby_player(0, "local-1", "LOCAL BAND", 0, 0));
    lobby.players.push_back(
        make_foreign_lobby_player(1, "local-2", "LOCAL BAND", 0, 0));
    lobby.players[0].team = 0;
    lobby.players[1].team = 0;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(lobby.requested)
        << "the explicit [0,0] seats have two deployed team-0 heroes";
    EXPECT_FALSE(trace_contains("popup", "DEPLOY FOR EVERY PLAYER"));

    save.reset();
}

// ---------------------------------------------------------------------------
// §2.7 cross-control at its re-homed DIFFICULTY row (#218): the same gate
// shape the retired MATCHUP row carried — visible to ALL networked peers,
// host-only actionable with the HOST CONTROLS popup, sanitize-to-{0,1},
// settings sync on a host toggle — driven through change_cross_control(),
// the rule's one implementation, and the DIFFICULTY descriptor label
// surface.
// ---------------------------------------------------------------------------
TEST(ViewTeam, difficulty_cross_control_row_gates_and_syncs)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.cross_control = 0;

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    // Networked joiner: the six LobbySettings rows hide, the CTRL row shows
    // read-only at its appended band slot.
    button* buttons = picker_difficulty_menu_buttons();
    const int count = picker_difficulty_menu_button_count();
    ASSERT_EQ(kDifficultyMenuButtonCount, count);
    int highlighted = kDifficultyMenuGeneratorRateIndex;
    sync_difficulty_menu_visibility(buttons, count, highlighted);
    EXPECT_FALSE(buttons[kDifficultyMenuCrossControlIndex].hidden)
        << "§2.7: joiners must SEE the mode that changes their rights";
    for (int i = kDifficultyMenuDifficultyIndex;
         i < kDifficultyMenuCrossControlIndex; ++i)
        EXPECT_TRUE(buttons[i].hidden) << buttons[i].id;
    EXPECT_EQ(kDifficultyMenuBackIndex, highlighted)
        << "the highlight must be pulled off the hidden rows";
    EXPECT_EQ(90, buttons[kDifficultyMenuCrossControlIndex].x);
    EXPECT_EQ(173, buttons[kDifficultyMenuCrossControlIndex].y);
    EXPECT_EQ(140, buttons[kDifficultyMenuCrossControlIndex].sizex);
    EXPECT_EQ(15, buttons[kDifficultyMenuCrossControlIndex].sizey);
    EXPECT_EQ("CROSS CONTROL: OWN", buttons[kDifficultyMenuCrossControlIndex].label);
    EXPECT_EQ(kDifficultyMenuCrossControlIndex,
              buttons[kDifficultyMenuBackIndex].nav.up);
    EXPECT_EQ(kDifficultyMenuBackIndex,
              buttons[kDifficultyMenuCrossControlIndex].nav.up);

    // Non-host click: popup, no change, no settings sync.
    trace_clear();
    EXPECT_EQ(MENU_OK, change_cross_control());
    EXPECT_TRUE(trace_contains("teams", "cross_control_denied"));
    EXPECT_TRUE(trace_contains("popup", "HOST CONTROLS THIS SETTING"));
    EXPECT_EQ(0, save.cross_control);
    EXPECT_EQ(0, lobby.settings_syncs);

    // Host click: toggles, TRACEs, syncs settings, and writes the
    // DIFFICULTY descriptor label surface the same frame.
    lobby.host = true;
    trace_clear();
    EXPECT_EQ(MENU_OK, change_cross_control());
    EXPECT_TRUE(trace_contains("teams", "cross_control 1"));
    EXPECT_EQ(1, save.cross_control);
    EXPECT_EQ(1, lobby.settings_syncs);
    ASSERT_GT(static_cast<int>(pks().difficulty_menu_buttons.size()),
              kDifficultyMenuCrossControlIndex);
    EXPECT_EQ("CROSS CONTROL: ALL",
              pks().difficulty_menu_buttons[kDifficultyMenuCrossControlIndex]
                  .label);

    EXPECT_EQ(MENU_OK, change_cross_control());
    EXPECT_EQ(0, save.cross_control);
    EXPECT_EQ("CROSS CONTROL: OWN",
              pks().difficulty_menu_buttons[kDifficultyMenuCrossControlIndex]
                  .label);

    // Sanitization: junk counts as ON and lands on exactly 0.
    save.cross_control = 7;
    EXPECT_EQ(MENU_OK, change_cross_control());
    EXPECT_EQ(0, save.cross_control);

    // Local session: cross-control decides nothing, so the row hides and
    // the classic vertical cycle returns.
    lobby.networked = false;
    lobby.host = true;
    sync_difficulty_menu_visibility(buttons, count, highlighted);
    EXPECT_TRUE(buttons[kDifficultyMenuCrossControlIndex].hidden);
    EXPECT_EQ(kDifficultyMenuInfiniteGoldIndex,
              buttons[kDifficultyMenuBackIndex].nav.up);
    EXPECT_EQ(kDifficultyMenuBackIndex,
              buttons[kDifficultyMenuInfiniteGoldIndex].nav.down);

    save.cross_control = 0;
    save.reset();
}

// ---------------------------------------------------------------------------
// SCENARIO carries no knob any more. TEAMS retired with A1/A3, TROOPS with
// B5, and SCORE with #304 — the match's target has ONE surface now, the
// SETUP wizard's RULES row, host-gated by the session rather than by a
// per-callback popup. All three ordinals are parked spares on EVERY frame,
// for host and joiner, versus campaign and classic alike: that invariance
// is what this case pins, because a park that only holds on one axis is a
// row waiting to come back.
// ---------------------------------------------------------------------------
TEST(ViewTeam, scenario_carries_no_knob_for_host_or_joiner)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    // The shipped modes campaign carries matchup: versus.
    save.current_campaign = "modes";
    save.scen_num = 500;
    save.ctf_team_count = 0;
    save.ctf_capture_limit = 0;

    NetworkedRosterLobbyClient lobby;
    lobby.host = false;
    ActivePickerLobbyClientGuard client_guard(&lobby);

    button* buttons = picker_scenariomenu_buttons();
    const int count = picker_scenariomenu_button_count();
    ASSERT_EQ(kScenarioMenuButtonCount, count);
    int highlighted = kScenarioMenuBackIndex;
    sync_scenario_menu_host_control_visibility(buttons, count, highlighted);

    // Joiner + versus: three parked cells, no label on any of them, and
    // the host-gated SET CAMPAIGN / SET LEVEL hidden.
    EXPECT_TRUE(buttons[kScenarioMenuSpareIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuCtfCapsIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuTroopsIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuSetCampaignIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuSetLevelIndex].hidden);
    EXPECT_FALSE(buttons[kScenarioMenuLineupIndex].hidden)
        << "the LINEUP door is never gated (docs/lineup-design.md §2.3)";
    EXPECT_EQ("", buttons[kScenarioMenuCtfCapsIndex].label)
        << "a parked cell carries no face";

    // A value in the save can no longer wake the cell: the read-only
    // re-derive that used to write "SCORE: 5" here went with the row, so
    // nothing this screen draws depends on the match's target.
    save.ctf_capture_limit = 5;
    sync_scenario_menu_host_control_visibility(buttons, count, highlighted);
    EXPECT_TRUE(buttons[kScenarioMenuCtfCapsIndex].hidden)
        << "the spare never wakes, whatever the save holds";
    EXPECT_EQ("", buttons[kScenarioMenuCtfCapsIndex].label);
    EXPECT_EQ(0, lobby.settings_syncs)
        << "and nothing on this screen syncs a match setting any more";

    // The HOST axis does not wake it either.
    lobby.host = true;
    save.ctf_capture_limit = 0;
    sync_scenario_menu_host_control_visibility(buttons, count, highlighted);
    EXPECT_TRUE(buttons[kScenarioMenuCtfCapsIndex].hidden);
    EXPECT_EQ(0, (int)save.ctf_team_count) << "inert since A3";
    // Nav closes over the gap: the y=100 row drops onto BACK and BACK
    // climbs into VIEW LEVEL, with no link left pointing at the spare.
    EXPECT_EQ(kScenarioMenuBackIndex,
              buttons[kScenarioMenuViewScenarioIndex].nav.down);
    EXPECT_EQ(kScenarioMenuBackIndex,
              buttons[kScenarioMenuLineupIndex].nav.down);
    EXPECT_EQ(kScenarioMenuViewScenarioIndex,
              buttons[kScenarioMenuBackIndex].nav.up);

    // ...nor the campaign axis, which is the one that used to gate it.
    save.current_campaign = "gladiator";
    sync_scenario_menu_host_control_visibility(buttons, count, highlighted);
    EXPECT_TRUE(buttons[kScenarioMenuSpareIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuCtfCapsIndex].hidden);
    EXPECT_TRUE(buttons[kScenarioMenuTroopsIndex].hidden)
        << "the retired TROOPS cell never wakes (B5)";

    save.reset();
}

// §2.6 state 2 wording (solo reword pin): a solo hired-but-benched roster
// gets the DEPLOY AT LEAST ONE popup (was NO ONE DEPLOYED).
TEST(ViewTeam, solo_go_benched_roster_popups_deploy_at_least_one)
{
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;

    auto own = std::make_unique<guy>(FAMILY_SOLDIER);
    own->name = "BENCHED";
    own->deployed = false;
    save.team_list[0] = std::move(own);
    save.team_size = 1;

    trace_clear();
    EXPECT_EQ(MENU_REDRAW, go_menu(0));
    EXPECT_TRUE(trace_contains("popup", "DEPLOY AT LEAST ONE"))
        << "§2.6 state 2 wording";
    save.reset();
}

// ---------------------------------------------------------------------------
// The injector escape hatch, pinned. Every base-camp injector below bails out
// through a hatch when one of its waits times out; if that hatch cannot close
// the screen, create_team_menu never returns and the whole binary dies at its
// CTest timeout with no attribution. So the hatch itself is a test subject:
// a deliberately-absent id times out, the hatch fires, and reaching the line
// after create_team_menu IS the assertion.
// ---------------------------------------------------------------------------
struct BaseCampHatchState {
    std::atomic<bool> finished{false};
    bool absent_wait_failed = false;
    bool hatch_closed_the_screen = false;
};

static int base_camp_hatch_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampHatchState*>(data);

    // A wait proven able to fail: no roster row 99 exists on any page.
    state->absent_wait_failed = !wait_for_interactable("roster_row_99", 1500);
    state->hatch_closed_the_screen = cancel_menu_screen();
    state->finished.store(true, std::memory_order_relaxed);
    return 0;
}

// The seam itself, so the next author does not re-adopt the dead hatch: a
// pushed key event is not a keystate.
TEST(ViewTeam, a_pushed_escape_never_reaches_the_keystate_the_hotkey_reads)
{
    ASSERT_TRUE(og::runtime::current_session->keystates_ != nullptr);
    ASSERT_FALSE(og::runtime::current_session->keystates_[KEYSTATE_ESCAPE])
        << "precondition: nothing is holding Escape";

    inject_key_down(SDLK_ESCAPE);
    get_input_events(POLL);
    EXPECT_FALSE(og::runtime::current_session->keystates_[KEYSTATE_ESCAPE])
        << "SDL_PushEvent does not run SDL_SendKeyboardKey, so the keyboard "
           "state array the BACK hotkey is read from never moves — click the "
           "button instead";

    inject_key_up(SDLK_ESCAPE);
    get_input_events(POLL);
    og::runtime::current_session->raw_key_ = 0;
}

TEST(ViewTeam, base_camp_injector_hatch_closes_the_screen_when_a_wait_times_out)
{
    trace_clear();

    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    soldier->name = "HATCH1";
    archer->name = "HATCH2";
    save.team_list[0] = std::move(soldier);
    save.team_list[1] = std::move(archer);
    save.team_size = 2;

    BaseCampHatchState state;
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_hatch_injector, "base_camp_hatch", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);  // must RETURN

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished.load(std::memory_order_relaxed));
    ASSERT_TRUE(state.absent_wait_failed)
        << "the absent-id wait must time out, or the hatch was never taken";
    ASSERT_TRUE(state.hatch_closed_the_screen)
        << "the hatch must use the affordance the engine listens to: a pushed "
           "SDL key event never reaches keystates_, which is the only thing "
           "that fires a menu screen's ESCAPE hotkey";
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";
}

// ...and from one screen deeper. The scenario-line and seat-card injectors
// bail out with the Scenario menu still open on top of the base camp, so the
// hatch has to unwind TWO engine screens, not one — the level the first hatch
// test never reaches.
struct BaseCampDeepHatchState {
    std::atomic<bool> finished{false};
    bool saw_scenario_menu = false;
    bool absent_wait_failed = false;
    bool hatch_closed_the_screen = false;
};

static int base_camp_deep_hatch_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampDeepHatchState*>(data);

    if (!wait_for_interactable("scenario_line", 10000)) {
        state->finished.store(true, std::memory_order_relaxed);
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(750);  // entry settle (fades are instant under TESTING)
    const auto [mapped_x, mapped_y] = ui_canvas_to_window(30.0f, 19.0f);
    inject_click(static_cast<int>(mapped_x), static_cast<int>(mapped_y), 100);

    // One screen deep now: the Scenario menu is the one publishing set_level.
    state->saw_scenario_menu = wait_for_interactable("set_level", 10000);
    // A wait proven able to fail: the Scenario menu publishes no such row.
    state->absent_wait_failed = !wait_for_interactable("set_level_99", 1500);
    state->hatch_closed_the_screen = cancel_menu_screen();
    state->finished.store(true, std::memory_order_relaxed);
    return 0;
}

TEST(ViewTeam, base_camp_injector_hatch_closes_two_screens_when_a_wait_times_out)
{
    trace_clear();

    SaveData& save = og::runtime::current_session->myscreen_->save_data;
    save.reset();
    save.numplayers = 1;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    soldier->name = "DEEPHATCH";
    save.team_list[0] = std::move(soldier);
    save.team_size = 1;

    BaseCampDeepHatchState state;
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_deep_hatch_injector, "base_camp_deep_hatch", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);  // must RETURN

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished.load(std::memory_order_relaxed));
    ASSERT_TRUE(state.saw_scenario_menu)
        << "precondition: the hatch must be taken from inside the Scenario "
           "menu, not from the base camp";
    ASSERT_TRUE(state.absent_wait_failed)
        << "the absent-id wait must time out, or the hatch was never taken";
    ASSERT_TRUE(state.hatch_closed_the_screen)
        << "the hatch must click its way out of both screens";
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";
}


// ---------------------------------------------------------------------------
// §2.5 flow 4 + rename: the train screen's RENAME button, reached through a
// §9.11 row-body click's seed, renames THAT character (editguy_ follows the
// seeded slot) and the rename accept autosaves the company (§3.8).
// ---------------------------------------------------------------------------
struct BaseCampRenameState {
    bool finished;
    bool saw_train_menu;
    bool saw_rename_button;
};

static int base_camp_train_rename_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto* state = static_cast<BaseCampRenameState*>(data);

    if (!wait_for_interactable("roster_row_1", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(750);  // entry settle (fades are instant under TESTING)
    interact("roster_row_1");

    if (!wait_for_interactable("rename", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    state->saw_train_menu = true;
    state->saw_rename_button = true;
    SDL_Delay(300);
    interact("rename");

    // name_guy(1)'s modal is live now: the first text event replaces the
    // prefilled name, RETURN accepts it.
    SDL_Delay(400);
    inject_text_input("ZEDNAME");
    SDL_Delay(150);
    inject_key_press(SDLK_RETURN, 10);

    if (!wait_for_interactable("inc_str", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(300);
    interact("back");  // exit the train screen back to the base camp

    if (!wait_for_interactable("roster_dep_0", 10000)) {
        state->finished = true;
        cancel_menu_screen();
        return 0;
    }
    SDL_Delay(300);
    interact("back");  // exit the base camp

    state->finished = true;
    return 0;
}

TEST(ViewTeam, base_camp_row_train_rename_renames_seeded_character)
{
    trace_clear();

    // The rename accept runs the base-camp mutation tail (lazy local lobby
    // client) — shut it down on every exit path.
    struct LobbyShutdownGuard {
        ~LobbyShutdownGuard() { picker_lobby_shutdown(); }
    } lobby_guard;

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign =
        "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;

    auto soldier = std::make_unique<guy>(FAMILY_SOLDIER);
    auto archer = std::make_unique<guy>(FAMILY_ARCHER);
    soldier->name = "FRONT";
    archer->name = "SECOND";
    og::runtime::current_session->myscreen_->save_data.team_list[0] =
        std::move(soldier);
    og::runtime::current_session->myscreen_->save_data.team_list[1] =
        std::move(archer);
    og::runtime::current_session->myscreen_->save_data.team_size = 2;
    og::runtime::current_session->myscreen_->save_data.save("save0");

    BaseCampRenameState state = { false, false, false };
    SDL_Thread* thread = SDL_CreateThread(
        base_camp_train_rename_injector, "base_camp_rename", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    pks().selected_menu_item = nullptr;
    const Sint32 ret = create_team_menu(0);

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);
    cleanup_picker_state();

    ASSERT_TRUE(state.finished) << "injector thread should have completed";
    ASSERT_TRUE(state.saw_train_menu)
        << "a roster row-body click should open the train screen";
    ASSERT_TRUE(ret & 1) << "base camp BACK should propagate EXIT";

    // The SEEDED character was renamed; its neighbor was not.
    EXPECT_EQ("ZEDNAME",
              og::runtime::current_session->myscreen_->save_data
                  .team_list[1]->name)
        << "RENAME from a seeded train screen must target the seeded slot";
    EXPECT_EQ("FRONT",
              og::runtime::current_session->myscreen_->save_data
                  .team_list[0]->name)
        << "slot 0 must be untouched by the seeded rename";

    // §3.8: the rename accept AUTOSAVED — the new name is on disk without
    // any manual save.
    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    ASSERT_EQ(2, static_cast<int>(reloaded.team_size));
    ASSERT_TRUE(reloaded.team_list[1] != nullptr);
    EXPECT_EQ("ZEDNAME", reloaded.team_list[1]->name)
        << "the rename mutation must persist via the company autosave";
}
