#include <memory>
#include <array>
#include <openglad/interface/button.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/render/pixien.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/walker.h>
#include <openglad/core/test_trace.h>
#include <gtest/gtest.h>
#include <SDL3/SDL.h>
#include "test_escape_tail.h"
#include "test_input_helpers.h"
#include "test_interact.h"
#include <openglad/resources/save_data.h>
#include <openglad/core/util.h>
#include <openglad/interface/ui/pause_menu.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/interface/ui/picker_lobby_client.h>

#include <atomic>
#include <functional>
#include <optional>

// myscreen is now a macro defined in base.h (via game_session.h)

// Forward declarations from picker.cpp
void picker_main(Sint32 argc, char **argv);
extern int g_picker_mainmenu_calls;
extern int g_picker_max_mainmenu_calls;
void picker_testing_yes_or_no_queue_clear();
void picker_testing_yes_or_no_queue_push(bool value);
void picker_testing_observe_next_game_frame(std::function<void()> observer);

#ifdef TESTING
extern std::atomic<bool> g_test_in_game;
extern std::atomic<int> g_test_game_epoch;
extern std::atomic<int> g_test_game_frame_ticks;
#endif

#include <openglad/interface/ui/picker_ui_state.h>
static inline PickerState& pks() { return *og::runtime::current_session->picker_; }

namespace {
constexpr Uint32 kUiSettleMs = 150;
constexpr Uint32 kMenuTransitionMs = 250;
constexpr Uint32 kCycleStepMs = 100;
constexpr int kGameStartTimeoutMs = 20000;
constexpr int kFairyDeathTimeoutMs = 60000;
constexpr int kGameFinishTimeoutMs = 20000;
constexpr int kGameAbortTimeoutMs = 20000;
constexpr short kFairyFragileConstitution = -20;
constexpr short kFairyFragileArmor = -100;
constexpr int kFairyPollMs = 10;
// How long one read of the fairy waits for the game to complete a frame.
constexpr int kFairyFrameTimeoutMs = 5000;
constexpr EscapeDoor kFairyEscapeDoors[] = {
    {"back", "back"},
    {"continue_game", "continue_game"},
    {"begin_new_game", "quit"},
};

template <typename Predicate>
bool wait_until(Predicate predicate, int timeout_ms, int poll_ms = kFairyPollMs)
{
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        if (predicate())
            return true;
        SDL_Delay(static_cast<Uint32>(poll_ms));
        elapsed += poll_ms;
    }
    return false;
}

bool wait_for_team_menu(int timeout_ms = kGameStartTimeoutMs)
{
    int elapsed = 0;
    int stable_team_menu_polls = 0;
    const int poll_ms = 50;
    while (elapsed < timeout_ms) {
        bool has_hire_troops = false;
        bool has_go = false;
        for (const std::string& id : get_button_ids()) {
            has_hire_troops = has_hire_troops || id == "hire_troops";
            has_go = has_go || id == "go";
        }
        if (has_hire_troops && has_go) {
            ++stable_team_menu_polls;
            if (stable_team_menu_polls >= 2)
                return true;
        } else {
            stable_team_menu_polls = 0;
        }

        SDL_Delay(poll_ms);
        elapsed += poll_ms;
    }
    return false;
}
}

// Picker globals that can leak across integration tests and affect menu start state

// FAERIE is at index 12 in allowable_guys[]
#define FAERIE_INDEX 12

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

    // Ensure the next test starts the hire menu from a clean state.
    og::runtime::current_session->current_guy_.reset();
    pks().old_guy = nullptr;      // Non-owning; may point into team_list[]
    og::runtime::current_session->current_type_ = 0;
    og::runtime::current_session->editguy_ = 0;
    og::runtime::current_session->current_team_num_ = 0;
}

// Test: hire a lone fairy via the UI, start level 4 at max speed, confirm the
// fairy dies in-world, then unwind back to the picker.
//
// Flow:
//   Main Menu -> Begin New Game -> (accept company name) ->
//   Hire Menu -> NEXT x12 to reach FAERIE -> HIRE ME -> BACK ->
//   Team Menu -> (set scen_num=4) -> GO -> game runs -> fairy dies ->
//   natural defeat resolves -> BACK -> exits
//
// Uses level 4 because the fairy starts near hostiles and dies quickly with no
// player input once its stats are weakened. When the defeat resolves before
// the injector thread can observe the exact death frame, the test still proves
// the natural death path by checking for the generic defeat popup.
//
// Before starting the level the test makes the hired fairy deliberately
// fragile, but still lets normal gameplay deliver the defeat.

struct FairyState {
    bool started;
    bool finished;
    bool observed_natural_death = false;
    bool saw_generic_defeat = false;
    float original_speed;
    const char* failure_message = nullptr;
    std::atomic<bool> menu_returned{false};
};

enum class FairyLifeState {
    NotSpawned,
    Alive,
    DeadOrGone,
};

static FairyLifeState query_hired_fairy_life_state()
{
    screen* const screen = og::runtime::current_session->myscreen_;
    if (screen == nullptr)
        return FairyLifeState::NotSpawned;

    for (const auto& entity_up : screen->world().oblist) {
        walker* const entity = entity_up.get();
        if (entity == nullptr || entity->myguy == nullptr)
            continue;
        if (entity->myguy->family != FAMILY_FAERIE ||
            entity->myguy->teamnum != 0) {
            continue;
        }
        if (entity->dead() ||
            (entity->stats() != nullptr &&
             entity->stats()->hitpoints() <= 0.0f)) {
            return FairyLifeState::DeadOrGone;
        }
        return FairyLifeState::Alive;
    }

    return FairyLifeState::NotSpawned;
}

// One read of the hired fairy, handed from the game thread to the injector.
// Shared-owned: a level that ends with the read armed can run it while the
// injector disarms it, and neither may hold the other's stack frame.
struct FairyReadHandoff {
    FairyLifeState state = FairyLifeState::NotSpawned;
    std::atomic<bool> done{false};
};

// The hired fairy's state, read on the GAME thread right after a completed
// frame (picker_testing_observe_next_game_frame), while the sim is between
// two ticks. Read from the injector thread, the walk over the object list
// raced the game thread: it ticks that list, and clears it when the level
// ends (the address checker caught a heap-use-after-free there). Empty when
// the level ended, or no frame completed in time, before the read ran.
static std::optional<FairyLifeState> read_hired_fairy_on_the_game_thread()
{
    auto handoff = std::make_shared<FairyReadHandoff>();
    picker_testing_observe_next_game_frame([handoff] {
        handoff->state = query_hired_fairy_life_state();
        handoff->done.store(true, std::memory_order_release);
    });
    for (int waited_ms = 0; waited_ms < kFairyFrameTimeoutMs &&
                            !handoff->done.load(std::memory_order_acquire) &&
                            g_test_in_game.load(std::memory_order_acquire);
         waited_ms += kFairyPollMs) {
        SDL_Delay(kFairyPollMs);
    }
    picker_testing_observe_next_game_frame(nullptr);
    if (!handoff->done.load(std::memory_order_acquire))
        return std::nullopt;
    return handoff->state;
}

static void unwind_picker_after_failure(FairyState* state)
{
    set_game_speed(state->original_speed);
    picker_testing_yes_or_no_queue_clear();

    if (g_test_in_game.load(std::memory_order_acquire)) {
        // One Esc opens the PAUSED menu; the queued Quit outcome aborts.
        og::ui::pause_menu_testing_clear_queue();
        og::ui::pause_menu_testing_queue_outcome(
            og::ui::PauseMenuResult::Quit, /*release_pause=*/false);
        inject_key_press(SDLK_ESCAPE);

        int waited_ms = 0;
        while (g_test_in_game.load(std::memory_order_acquire) &&
               waited_ms < kGameAbortTimeoutMs) {
            SDL_Delay(kFairyPollMs);
            waited_ms += kFairyPollMs;
        }
        og::ui::pause_menu_testing_clear_queue();
        picker_testing_yes_or_no_queue_clear();
    }

    for (int step = 0; step < 2; ++step) {
        if (wait_for_interactable("begin_new_game", 1000))
            return;
        if (!wait_for_interactable("back", 2000))
            return;
        SDL_Delay(kUiSettleMs);
        interact("back");
        SDL_Delay(kUiSettleMs);
    }
}

static int fail_fairy_run(FairyState* state, const char* message)
{
    fprintf(stderr, "  [test] ERROR: %s\n", message);
    state->failure_message = message;
    unwind_picker_after_failure(state);
    return escape_to_the_main_thread(state->menu_returned, 1, message,
                                     kFairyEscapeDoors);
}

static int fairy_injector(void* data)
{
    og::runtime::ensure_thread_session();
    FairyState* state = static_cast<FairyState*>(data);
    state->started = true;

    // -- Main Menu --
    wait_for_interactable("begin_new_game", 5000);
    SDL_Delay(kUiSettleMs);

    fprintf(stderr, "  [test] clicking begin_new_game\n");
    interact("begin_new_game");

    // §2.2: accept the generated company name at the name-entry screen.
    accept_generated_company_name();

    // The founded campaign's intro plays inside the founding and dismisses
    // itself after its first frame under TESTING (#490: no campaign list on
    // a new game); an Escape here would BACK out of the team-build screen
    // instead.

    // New games now land on team build first, then enter hire explicitly.
    SDL_Delay(kUiSettleMs);
    wait_for_interactable("hire_troops", 10000);
    SDL_Delay(kUiSettleMs);
    interact("hire_troops");
    SDL_Delay(kUiSettleMs);
    wait_for_interactable("hire_me", 10000);
    SDL_Delay(kUiSettleMs);

    // -- Hire Menu: cycle to FAERIE and hire --
    if (!pks().hire_session)
        return fail_fairy_run(state, "hire session did not start");

    // Starts at allowable_guys[0] (SOLDIER). Drive the active hire session
    // directly so coverage builds do not depend on processing 12 injected NEXT
    // clicks before the HIRE ME button path is exercised.
    fprintf(stderr, "  [test] cycling to fairy (cycle_guy x%d)\n", FAERIE_INDEX);
    // The hire screen draws current_guy_ every frame, so replacing that
    // unique_ptr from here would free a portrait the menu thread is reading
    // (#257). The whole cycle runs as one task between two frames.
    //
    // pks().hire_session is a raw pointer to the HireSession that lives on
    // create_hire_menu's stack and is nulled on the way out, so the task
    // re-checks it on the menu thread: a task that lands on the frame the
    // hire screen exits must cycle nothing rather than dereference the dead
    // session. The family check below then fails the run honestly.
    if (!run_on_main_thread([] {
            auto* const session = pks().hire_session;
            if (session == nullptr)
                return;
            for (int i = 0; i < FAERIE_INDEX + 2 &&
                            (!og::runtime::current_session->current_guy_ ||
                             og::runtime::current_session->current_guy_->family !=
                                 FAMILY_FAERIE);
                 i++) {
                session->next_family();
                og::runtime::current_session->current_type_ =
                    session->family_index();
                if (const guy* recruit = session->current_recruit())
                    og::runtime::current_session->current_guy_ =
                        std::make_unique<guy>(*recruit);
            }
        })) {
        return fail_fairy_run(state, "hire menu cycle never reached the menu thread");
    }

    if (!og::runtime::current_session->current_guy_ ||
        og::runtime::current_session->current_guy_->family != FAMILY_FAERIE) {
        return fail_fairy_run(state, "hire menu did not reach fairy");
    }

    fprintf(stderr, "  [test] hiring fairy\n");
    const short team_size_before =
        og::runtime::current_session->myscreen_->save_data.team_size;
    interact("hire_me");
    if (!wait_until(
            [team_size_before] {
                return og::runtime::current_session->myscreen_->save_data.team_size >
                    team_size_before;
            },
            5000,
            kCycleStepMs)) {
        return fail_fairy_run(state,
                              "expected hired fairy before starting level");
    }

    // The roster size becomes visible before add_guy's main-thread callback
    // finishes its input reset, recruit sync, and autosave tail. Let that real
    // callback finish before sending the one BACK click that exits Hire.
    SDL_Delay(750);
    fprintf(stderr, "  [test] clicking back from hire menu\n");
    interact("back");

    // -- Team Menu: GO at max speed --
    if (!wait_for_team_menu())
        return fail_fairy_run(state, "team menu did not appear after hiring");
    SDL_Delay(kUiSettleMs);

    // Roster stats and the level id land on the menu thread too: the team
    // menu's per-frame label sync reads both (#257). A lobby poll also rebuilds
    // every roster unique_ptr from the authoritative state, so resolve the
    // current slot inside this task and push both edits before another poll can
    // replace it. No raw guy pointer may cross that frame boundary.
    bool fairy_configured = false;
    if (!run_on_main_thread([&fairy_configured] {
            SaveData& save =
                og::runtime::current_session->myscreen_->save_data;
            if (save.team_size < 1 || !save.team_list[0] ||
                save.team_list[0]->family != FAMILY_FAERIE) {
                return;
            }

            save.team_list[0]->constitution = kFairyFragileConstitution;
            save.team_list[0]->armor = kFairyFragileArmor;
            save.scen_num = 4;
            picker_lobby_sync_from_save();

            const std::unique_ptr<guy>& synced_fairy = save.team_list[0];
            fairy_configured = synced_fairy &&
                synced_fairy->family == FAMILY_FAERIE &&
                synced_fairy->constitution == kFairyFragileConstitution &&
                synced_fairy->armor == kFairyFragileArmor &&
                save.scen_num == 4;
        })) {
        return fail_fairy_run(
            state, "fairy setup never reached the menu thread");
    }
    if (!fairy_configured) {
        return fail_fairy_run(
            state, "expected synchronized lone fairy on level 4");
    }
    set_game_speed(0.0f);

    fprintf(stderr, "  [test] clicking go\n");
    int epoch_before = g_test_game_epoch.load(std::memory_order_acquire);
    interact("go");

    // -- Wait for the hired fairy to die, then unwind through the normal
    // abort-mission prompt --
    fprintf(stderr, "  [test] waiting for fairy to die...\n");
    {
        int waited_ms = 0;
        while (g_test_game_epoch.load(std::memory_order_acquire) == epoch_before
               && waited_ms < kGameStartTimeoutMs) {
            SDL_Delay(kFairyPollMs);
            waited_ms += kFairyPollMs;
        }
        if (g_test_game_epoch.load(std::memory_order_acquire) == epoch_before) {
            return fail_fairy_run(state, "game never started (epoch unchanged)");
        }

        waited_ms = 0;
        while (g_test_game_frame_ticks.load(std::memory_order_acquire) == 0 &&
               g_test_in_game.load(std::memory_order_acquire) &&
               waited_ms < kGameStartTimeoutMs) {
            SDL_Delay(kFairyPollMs);
            waited_ms += kFairyPollMs;
        }
        if (g_test_game_frame_ticks.load(std::memory_order_acquire) == 0) {
            return fail_fairy_run(state, "game never advanced a frame");
        }

        bool saw_fairy_alive = false;
        waited_ms = 0;
        while (g_test_in_game.load(std::memory_order_acquire) &&
               waited_ms < kFairyDeathTimeoutMs) {
            if (read_hired_fairy_on_the_game_thread() == FairyLifeState::Alive) {
                saw_fairy_alive = true;
                break;
            }
            SDL_Delay(kFairyPollMs);
            waited_ms += kFairyPollMs;
        }

        if (!saw_fairy_alive) {
            return fail_fairy_run(state, "fairy never spawned alive in-world");
        }

        waited_ms = 0;
        while (g_test_in_game.load(std::memory_order_acquire) &&
               waited_ms < kFairyDeathTimeoutMs) {
            const std::optional<FairyLifeState> now =
                read_hired_fairy_on_the_game_thread();
            if (now.has_value() && *now != FairyLifeState::Alive) {
                state->observed_natural_death = true;
                break;
            }
            SDL_Delay(kFairyPollMs);
            waited_ms += kFairyPollMs;
        }

        if (g_test_in_game.load(std::memory_order_acquire) &&
            !state->observed_natural_death) {
            return fail_fairy_run(state, "fairy never died within timeout");
        }

        state->saw_generic_defeat =
            trace_contains("popup", "YOUR MEN ARE CRUSHED");

        if (g_test_in_game.load(std::memory_order_acquire)) {
            fprintf(stderr,
                    "  [test] fairy died, waiting for natural defeat to resolve\n");
            waited_ms = 0;
            while (g_test_in_game.load(std::memory_order_acquire) &&
                   waited_ms < kGameFinishTimeoutMs) {
                SDL_Delay(kFairyPollMs);
                waited_ms += kFairyPollMs;
            }
            if (g_test_in_game.load(std::memory_order_acquire)) {
                fprintf(stderr,
                        "  [test] natural defeat stalled; aborting after observed fairy death\n");
                // One Esc now opens the PAUSED menu; a queued Quit outcome
                // stands in for clicking QUIT MISSION + the confirm.
                og::ui::pause_menu_testing_clear_queue();
                og::ui::pause_menu_testing_queue_outcome(
                    og::ui::PauseMenuResult::Quit, /*release_pause=*/false);
                inject_key_press(SDLK_ESCAPE);

                waited_ms = 0;
                while (g_test_in_game.load(std::memory_order_acquire) &&
                       waited_ms < kGameAbortTimeoutMs) {
                    SDL_Delay(kFairyPollMs);
                    waited_ms += kFairyPollMs;
                }
                if (g_test_in_game.load(std::memory_order_acquire)) {
                    return fail_fairy_run(
                        state,
                        "game did not exit after aborting post-death stall");
                }
            }
        }

        fprintf(stderr, "  [test] game exited after fairy death path\n");
        state->saw_generic_defeat =
            trace_contains("popup", "YOUR MEN ARE CRUSHED");
        if (!state->observed_natural_death && !state->saw_generic_defeat) {
            return fail_fairy_run(state,
                                  "expected observed fairy death or generic defeat");
        }
        SDL_Delay(kMenuTransitionMs + kUiSettleMs);
        set_game_speed(state->original_speed);
        state->finished = true;
        return escape_to_the_main_thread(state->menu_returned, 0, "",
                                         kFairyEscapeDoors);
    }
}

TEST(FairyDeath, fairy_death) {
    trace_clear();

    // Some integration tests leave the picker globals set, which changes the
    // starting class in the hire menu. Reset here so NEXT x12 always lands on FAERIE.
    og::runtime::current_session->current_guy_.reset();
    pks().old_guy = nullptr;
    og::runtime::current_session->current_type_ = 0;
    og::runtime::current_session->editguy_ = 0;
    og::runtime::current_session->current_team_num_ = 0;

    // Start with empty team
    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.save("save0");

    FairyState state = { false,
                         false,
                         false,
                         false,
                         og::runtime::current_session->g_game_speed_factor_,
                         nullptr };
    g_escape_tail_drops.store(1);
    SDL_Thread* thread = SDL_CreateThread(fairy_injector, "fairy_injector", &state);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    g_picker_mainmenu_calls = 0;
    g_picker_max_mainmenu_calls = 1;

    // picker_main blocks — the injector thread drives all navigation
    picker_main(0, nullptr);
    state.menu_returned.store(true, std::memory_order_release);

    int thread_result = -1;
    SDL_WaitThread(thread, &thread_result);
    escape_tail_join_hygiene();
    const int remaining_escape_drops = g_escape_tail_drops.exchange(0);

    cleanup_picker_state();
    g_picker_max_mainmenu_calls = 0;

    EXPECT_EQ(0, thread_result)
        << "the injector gave up at leg " << thread_result;
    EXPECT_EQ(0, remaining_escape_drops)
        << "the fairy flow's escape tail must retry its planted drop";
    ASSERT_TRUE(state.finished)
        << (state.failure_message != nullptr
                ? state.failure_message
                : "injector thread should have completed");

    // The injector polls the world every kFairyPollMs; at max game speed the
    // fairy's death and the resulting defeat can resolve between two polls.
    // The team is the lone fairy, so the generic defeat popup is equally
    // conclusive proof of the in-world death (see the flow comment above).
    ASSERT_TRUE(state.observed_natural_death || state.saw_generic_defeat)
        << "the lone fairy run should observe the hired fairy die in-world, "
           "either directly or via the team-wipe defeat popup";
    // We lost — level 4 should NOT be marked completed
    ASSERT_TRUE(!og::runtime::current_session->myscreen_->save_data.is_level_completed(4)) << "level 4 should NOT be completed (fairy should have died)";

    fprintf(stderr, "  [test] Fairy died as expected via UI hire flow\n");
}
