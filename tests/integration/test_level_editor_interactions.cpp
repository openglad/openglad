#include <openglad/interface/screen.h>
#include <openglad/interface/input.h>
#include <openglad/interface/ui/level_editor_state.h>
#include <openglad/interface/ui/menu_screen_spec.h>
#include <openglad/platform/game_session.h>
#include <openglad/core/test_trace.h>
#include <gtest/gtest.h>
#include <SDL3/SDL.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/gameplay/walker.h>
#include <openglad/core/terrain_types.h>
#include <openglad/core/decordefs.h>
#include "test_input_helpers.h"
#include "test_save_state_guard.h"
#include <openglad/interface/native_input.h>
#include <openglad/interface/render/view.h>
#include <openglad/resources/io_common.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

// myscreen is now a macro defined in base.h (via game_session.h)

static inline LevelEditorState& eds() { return *og::runtime::current_session->editor_; }

// From level_editor.cpp
Sint32 level_editor();
// From level_editor.cpp (TESTING): object-brush team-range regression seam.
int level_editor_test_object_brush_team_range();

// From picker_dialogs.cpp (TESTING): queue answers for yes_or_no_prompt().
void picker_testing_yes_or_no_queue_clear();
void picker_testing_yes_or_no_queue_push(bool value);
int picker_testing_yes_or_no_queue_remaining();

// From level_editor_ui.cpp (TESTING): queue answers for prompt_for_string().
void level_editor_testing_prompt_queue_clear();
void level_editor_testing_prompt_queue_push(const char* s);

// From level_editor.cpp (TESTING): the editor's LevelEditorData is a
// function-local static, so these are the only handles a test driving the real
// event loop has on the level and brushes it just edited. The scalars may be
// polled from an injector thread (each is written only in response to input
// that injector itself sent); the level pointer is read after the loop returns.
LevelRuntimeData* level_editor_testing_level();
GameWorld* level_editor_testing_edited_level();
int level_editor_testing_level_type();
int level_editor_testing_level_par_value();
int level_editor_testing_mode();
int level_editor_testing_terrain_brush();
int level_editor_testing_object_brush_order();
int level_editor_testing_object_brush_family();
int level_editor_testing_object_brush_team();
int level_editor_testing_object_brush_level();
bool level_editor_testing_object_brush_snap_to_grid();

// From level_editor_ui.cpp (TESTING): opt prompt_for_string() into the real
// blocking editor, and count its entries.
void level_editor_testing_prompt_force_real(bool enabled);
std::uint64_t level_editor_testing_prompt_real_entered_count();


struct EditorThreadState {
    bool started;
    bool finished;
};

namespace
{
struct EditorDecorToggleThreadState
{
    std::atomic<bool> stop{false};
    bool events_queued = false;
};

class EditorDecorStateGuard
{
public:
    EditorDecorStateGuard()
        : saved_editor_state_(eds()),
          saved_input_state_(input_hardware_state()),
          saved_end_(og::runtime::current_session->myscreen_->world().end)
    {
        trace_clear();
        eds().levelchanged = 0;
        eds().campaignchanged = 0;
        eds().decor_mode = false;
        og::runtime::current_session->myscreen_->world().end = 0;
    }

    ~EditorDecorStateGuard()
    {
        SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);
        input_hardware_state() = std::move(saved_input_state_);
        eds() = std::move(saved_editor_state_);
        og::runtime::current_session->myscreen_->world().end = saved_end_;
        trace_clear();
    }

private:
    LevelEditorState saved_editor_state_;
    InputHardwareState saved_input_state_;
    char saved_end_;
};

class JoinedSdlThread
{
public:
    JoinedSdlThread(
        SDL_Thread* thread, EditorDecorToggleThreadState& state)
        : thread_(thread), state_(state) {}
    ~JoinedSdlThread() { (void)join(); }

    bool valid() const { return thread_ != nullptr; }

    int join()
    {
        state_.stop.store(true, std::memory_order_release);
        if (thread_ != nullptr)
        {
            SDL_WaitThread(thread_, &result_);
            thread_ = nullptr;
        }
        return result_;
    }

private:
    SDL_Thread* thread_;
    EditorDecorToggleThreadState& state_;
    int result_ = 1;
};

bool push_checked_key_press(SDL_Keycode key)
{
    SDL_Event down{};
    down.type = SDL_EVENT_KEY_DOWN;
    down.key.key = key;
    down.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    down.key.down = true;
    if (!SDL_PushEvent(&down))
        return false;

    SDL_Delay(10);
    SDL_Event up = down;
    up.type = SDL_EVENT_KEY_UP;
    up.key.down = false;
    return SDL_PushEvent(&up);
}

int editor_decor_toggle_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& state = *static_cast<EditorDecorToggleThreadState*>(opaque);
    const Uint64 entry_deadline = SDL_GetTicks() + 5000u;
    while (!trace_contains("canvas", "editor_pin_classic"))
    {
        if (SDL_GetTicks() >= entry_deadline)
        {
            (void)push_checked_key_press(SDLK_ESCAPE);
            return 1;
        }
        SDL_Delay(1);
    }

    // O followed by T reaches Terrain mode from every possible current mode.
    bool all_events_queued =
        push_checked_key_press(SDLK_O) &&
        push_checked_key_press(SDLK_T) &&
        push_checked_key_press(SDLK_B);

    // Keep a checked Escape event available until the real editor loop exits.
    // This is event-only: the worker never races a product-state write.
    while (!state.stop.load(std::memory_order_acquire))
    {
        const bool escape_queued = push_checked_key_press(SDLK_ESCAPE);
        all_events_queued = escape_queued && all_events_queued;
        SDL_Delay(10);
    }
    const bool stopped = state.stop.load(std::memory_order_acquire);
    state.events_queued = all_events_queued && stopped;
    return state.events_queued ? 0 : 1;
}
} // namespace

TEST(LevelEditorInteractions, terrain_decor_key_toggles_through_real_event_loop)
{
    EditorDecorStateGuard state_guard;
    EditorDecorToggleThreadState state;
    JoinedSdlThread thread(
        SDL_CreateThread(
            editor_decor_toggle_injector, "editor_decor_toggle", &state),
        state);
    if (!thread.valid())
    {
        FAIL() << "failed to create the editor event injector";
        return;
    }

    (void)level_editor();

    const int thread_result = thread.join();
    const bool decor_mode_after_key = eds().decor_mode;

    EXPECT_EQ(0, thread_result);
    EXPECT_TRUE(state.events_queued);
    EXPECT_TRUE(decor_mode_after_key)
        << "B must switch a freshly entered editor from base to decor painting";
}


namespace
{
static void push_mouse_motion(int x, int y, int xrel = 0, int yrel = 0)
{
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = static_cast<float>(x);
    e.motion.y = static_cast<float>(y);
    e.motion.xrel = static_cast<float>(xrel);
    e.motion.yrel = static_cast<float>(yrel);
    SDL_PushEvent(&e);
}

// Injected SDL mouse events carry *window* coordinates; the input layer maps
// them back to 320x200 game coordinates through the viewport transform. The
// default test window is 640x400, so raw game coordinates would land at half
// position. These helpers apply the same game->window mapping the editor's
// controller-input path uses, so callers can think in game coordinates.
static int game_to_window_x(int gx)
{
    // UI-canvas-pinned map — raw viewport_*/320 math ignores the aspect-fit
    // letterbox and mismaps in non-16:10 windows (see test_interact.h). In
    // the default 640x400 window the two are identical.
    return static_cast<int>(
        ui_canvas_to_window(static_cast<float>(gx), 0.0f).first);
}

static int game_to_window_y(int gy)
{
    return static_cast<int>(
        ui_canvas_to_window(0.0f, static_cast<float>(gy)).second);
}

static void inject_click_game(int gx, int gy, int delay_ms = 20)
{
    inject_click(game_to_window_x(gx), game_to_window_y(gy), delay_ms);
}

static void push_mouse_motion_game(int gx, int gy, int gxrel, int gyrel)
{
    push_mouse_motion(game_to_window_x(gx), game_to_window_y(gy),
                      game_to_window_x(gxrel) - game_to_window_x(0),
                      game_to_window_y(gyrel) - game_to_window_y(0));
}

// A right click. test_input_helpers.h only injects the left button, and the
// editor's right button is a whole separate action (pick the brush from what
// is under the pointer), so it needs its own press/release pair.
static void push_mouse_button_game(bool down, int gx, int gy, Uint8 button)
{
    SDL_Event e{};
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = button;
    e.button.down = down;
    e.button.clicks = 1;
    e.button.x = static_cast<float>(game_to_window_x(gx));
    e.button.y = static_cast<float>(game_to_window_y(gy));
    SDL_PushEvent(&e);
}

// The gap between press and release matches inject_click()'s: the editor
// samples the held button once per pump, so a collapsed pair can be missed.
static void inject_right_click_game(int gx, int gy, int gap_ms = 20)
{
    push_mouse_button_game(true, gx, gy, SDL_BUTTON_RIGHT);
    SDL_Delay(static_cast<Uint32>(gap_ms));
    push_mouse_button_game(false, gx, gy, SDL_BUTTON_RIGHT);
}

// Wait-on-condition helpers with generous ceilings. Each returns false if the
// condition never arrives, so a broken editor fails the test instead of
// hanging it.
bool wait_for_trace_line(const char* category, const char* needle, Uint32 ceiling_ms)
{
    const Uint64 deadline = SDL_GetTicks() + ceiling_ms;
    while (!trace_contains(category, needle))
    {
        if (SDL_GetTicks() >= deadline)
            return false;
        SDL_Delay(1);
    }
    return true;
}

// The editor has consumed everything we queued once SDL's queue is empty.
bool wait_for_drained_event_queue(Uint32 ceiling_ms)
{
    const Uint64 deadline = SDL_GetTicks() + ceiling_ms;
    while (SDL_HasEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP) ||
           SDL_HasEvents(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP) ||
           SDL_HasEvent(SDL_EVENT_MOUSE_WHEEL))
    {
        if (SDL_GetTicks() >= deadline)
            return false;
        SDL_Delay(1);
    }
    return true;
}

constexpr Uint32 kEditorEntryCeilingMs = 10000u;
constexpr Uint32 kEditorDrainCeilingMs = 10000u;
// How long one authored edit may take to appear once the pump has drained the
// events that carry it. Bounds a dead editor, not a slow one.
constexpr Uint32 kEditorEditCeilingMs = 2000u;

template <typename Pred>
bool wait_until(Pred pred, Uint32 ceiling_ms)
{
    const Uint64 deadline = SDL_GetTicks() + ceiling_ms;
    while (!pred())
    {
        if (SDL_GetTicks() >= deadline)
            return false;
        SDL_Delay(1);
    }
    return true;
}

// A drained queue can precede the handler's draw or prompt. The editor's
// trace is published after the handler returns, under the trace mutex.
std::size_t completed_editor_inputs(og::input_native::EventType kind)
{
    const std::string message = "input_processed kind=" + std::to_string(static_cast<int>(kind));
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    std::size_t count = 0;
    for (const auto& entry : g_trace_buffer)
        if (entry.category == "editor" && entry.message == message)
            ++count;
    return count;
}

template<class Send>
bool editor_input_settled(og::input_native::EventType kind, Send send)
{
    if (!wait_for_trace_line("editor", "input_ready", kEditorEntryCeilingMs))
        return false;
    const auto before = completed_editor_inputs(kind);
    send();
    return wait_until([&] { return completed_editor_inputs(kind) > before; },
                      kEditorDrainCeilingMs);
}

bool click_settled(int gx, int gy)
{
    return editor_input_settled(og::input_native::EventType::MouseButtonUp,
                               [=] { inject_click_game(gx, gy, 20); });
}

bool key_settled(SDL_Keycode key)
{
    return editor_input_settled(og::input_native::EventType::KeyUp,
                               [=] { inject_key_press(static_cast<int>(key), 10); });
}

bool right_click_settled(int gx, int gy)
{
    return editor_input_settled(og::input_native::EventType::MouseButtonUp,
                               [=] { inject_right_click_game(gx, gy, 20); });
}

// `send` must be an IDEMPOTENT chain (a menu walk, a brush pick, a paint
// stroke): it is repeated until `arrived` reports the value the editor writes
// when it consumes it. Never wrap a toggle in this — a second pass undoes it.
template <typename Send, typename Arrived>
bool retry_until(Send send, Arrived arrived)
{
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if (!send())
            return false;
        if (wait_until(arrived, kEditorEditCeilingMs))
            return true;
    }
    return false;
}

// Editor menu geometry in GAME coordinates. LevelEditorData's constructor
// stacks every one of these from S_RIGHT / OVERSCAN_PADDING and a 20px row
// height; the pane cells come from S_RIGHT + col*GRID_SIZE, PIX_TOP +
// row*GRID_SIZE.
constexpr int kFileX = 15, kFileY = 10;                    // File
constexpr int kFileLevelX = 32, kFileLevelY = 50;          // File > Level >
constexpr int kFileLevelNewX = 97, kFileLevelNewY = 50;    // File > Level > New
constexpr int kLevelX = 105, kLevelY = 10;                 // Level
constexpr int kLevelGoalsX = 105, kLevelGoalsY = 90;       // Level > Goals >
constexpr int kGoalEnemiesX = 255, kGoalEnemiesY = 90;     // ... Defeat enemies
constexpr int kGoalGeneratorsX = 255, kGoalGeneratorsY = 110;
constexpr int kGoalNpcsX = 255, kGoalNpcsY = 130;
constexpr int kLevelDetailsX = 105, kLevelDetailsY = 70;   // Level > Details >
constexpr int kParValueX = 255, kParValueY = 90;           // ... Par value...
// Tile pane cell (col 3, row 2) with rowsdown 0 = kDefaultBackgrounds[11],
// PIX_WATER1 — a genre the all-grass grid of a new level never holds.
constexpr int kTilePaneWaterX = 296, kTilePaneWaterY = 113;
// Object pane cell (0, 0) = Living / family 0 (FAMILY_SOLDIER).
constexpr int kObjectPaneFirstX = 246, kObjectPaneFirstY = 81;
// Object pane cell (1, 0), one GRID_SIZE right = Living / family 1
// (FAMILY_ELF): the pane is built family-by-family from index 0.
constexpr int kObjectPaneSecondX = kObjectPaneFirstX + GRID_SIZE;
constexpr int kObjectPaneSecondY = kObjectPaneFirstY;
// A map cell clear of every panel button, the menu bar and the minimap.
constexpr int kMapCellX = 160, kMapCellY = 120;

constexpr int kGoalsAll = GameWorld::TYPE_CAN_EXIT_WHENEVER |
                          GameWorld::TYPE_MUST_DESTROY_GENERATORS |
                          GameWorld::TYPE_MUST_PROTECT_NAMED_NPCS;

// eds().levelchanged is the editor's dirty flag and the only thing a paint
// stroke or an object placement publishes outside the editor's own level. The
// injector zeroes it just before a stroke so the flip back to 1 acknowledges
// THAT stroke; the write is safe because it happens only after the previous
// step's queue drained and its own acknowledgement arrived, so the editor is
// idle (same discipline as the eds().rowsdown writes the older injectors make).
bool stroke_dirties_the_level(int gx, int gy)
{
    eds().levelchanged = 0;
    return retry_until([gx, gy]() { return click_settled(gx, gy); },
                       []() { return eds().levelchanged == 1; });
}

// File > Level > New: LevelRuntimeData::clear() retitles the level "New Level",
// zeroes the goal bits and resets par to 1, and the handler dirties the level.
bool author_new_level()
{
    return retry_until(
        []() {
            // Armed for the "Discard unsaved changes?" prompt a retry can meet.
            picker_testing_yes_or_no_queue_push(true);
            return click_settled(kFileX, kFileY) &&
                   click_settled(kFileLevelX, kFileLevelY) &&
                   click_settled(kFileLevelNewX, kFileLevelNewY);
        },
        []() {
            return eds().levelchanged == 1 &&
                   level_editor_testing_level_par_value() == 1 &&
                   level_editor_testing_level_type() == 0;
        });
}

int editor_menu_authoring_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);

    if (ok)
        ok = author_new_level();

    // Level > Goals: each row XORs one goal bit into world().type. A toggle
    // cannot be retried, so every click is acknowledged by its own bit.
    if (ok)
        ok = click_settled(kLevelX, kLevelY) &&
             click_settled(kLevelGoalsX, kLevelGoalsY) &&
             click_settled(kGoalEnemiesX, kGoalEnemiesY) &&
             wait_until([]() {
                 return level_editor_testing_level_type() ==
                        GameWorld::TYPE_CAN_EXIT_WHENEVER;
             }, kEditorEditCeilingMs) &&
             click_settled(kGoalGeneratorsX, kGoalGeneratorsY) &&
             wait_until([]() {
                 return level_editor_testing_level_type() ==
                        (GameWorld::TYPE_CAN_EXIT_WHENEVER |
                         GameWorld::TYPE_MUST_DESTROY_GENERATORS);
             }, kEditorEditCeilingMs) &&
             click_settled(kGoalNpcsX, kGoalNpcsY) &&
             wait_until([]() {
                 return level_editor_testing_level_type() == kGoalsAll;
             }, kEditorEditCeilingMs);

    // Level > Details > Par value...: the prompted integer lands in par_value.
    if (ok)
        ok = retry_until(
            []() {
                level_editor_testing_prompt_queue_clear();
                level_editor_testing_prompt_queue_push("42");
                return click_settled(kLevelX, kLevelY) &&
                       click_settled(kLevelDetailsX, kLevelDetailsY) &&
                       click_settled(kParValueX, kParValueY);
            },
            []() { return level_editor_testing_level_par_value() == 42; });

    // Mode keys: T always reaches Terrain; O from Terrain reaches Object (from
    // Object it would go on to Select, so this one is never retried).
    if (ok)
        ok = retry_until([]() { return key_settled(SDLK_T); },
                         []() { return level_editor_testing_mode() == 0; });
    if (ok)
        ok = key_settled(SDLK_O) &&
             wait_until([]() { return level_editor_testing_mode() == 1; },
                        kEditorEditCeilingMs);

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

int editor_paint_and_place_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);

    // Start from a new level: empty object list, all-grass grid, draw position
    // 0,0 (so the placed object's xpos/ypos are the clicked cell).
    if (ok)
        ok = author_new_level();

    if (ok)
        ok = retry_until([]() { return key_settled(SDLK_T); },
                         []() { return level_editor_testing_mode() == 0; });

    // One warm-up stroke: a "Pick" toggle left armed by an earlier editor
    // session is consumed by the first map click, and a pick would otherwise
    // silently replace the brush chosen below.
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    // Pick water out of the tile pane, then paint the probe cell with it.
    if (ok)
    {
        eds().rowsdown = 0;
        ok = retry_until(
            []() { return click_settled(kTilePaneWaterX, kTilePaneWaterY); },
            []() { return level_editor_testing_terrain_brush() == PIX_WATER1; });
    }
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    // Object mode, pane cell (0,0) as the brush, then place one on that cell.
    if (ok)
        ok = key_settled(SDLK_O) &&
             wait_until([]() { return level_editor_testing_mode() == 1; },
                        kEditorEditCeilingMs);
    if (ok)
    {
        eds().rowsdown = 0;
        ok = retry_until(
            []() { return click_settled(kObjectPaneFirstX, kObjectPaneFirstY); },
            []() {
                return level_editor_testing_object_brush_family() == FAMILY_SOLDIER &&
                       level_editor_testing_object_brush_order() ==
                           static_cast<int>(Order::Living);
            });
    }
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    // Right click = pick the brush off whatever is under the pointer. Move
    // the brush off the soldier first (pane cell (1,0) is the elf), then
    // right-click the cell the soldier was placed on: the brush must come
    // back as that soldier.
    if (ok)
        ok = retry_until(
            []() { return click_settled(kObjectPaneSecondX, kObjectPaneSecondY); },
            []() {
                return level_editor_testing_object_brush_family() == FAMILY_ELF;
            });
    if (ok)
        ok = retry_until(
            []() { return right_click_settled(kMapCellX, kMapCellY); },
            []() {
                return level_editor_testing_object_brush_family() == FAMILY_SOLDIER &&
                       level_editor_testing_object_brush_order() ==
                           static_cast<int>(Order::Living);
            });

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}
} // namespace


// File > Level > New, the three Level > Goals rows and Level > Details > Par
// value are the editor's level-authoring menu. Each click is acknowledged by
// the exact value it writes into the editor's own level, and the level is read
// back after level_editor() returns.
TEST(LevelEditorInteractions, level_menu_authors_new_level_goal_bits_and_par_value)
{
    EditorDecorStateGuard state_guard;   // enters with both dirty flags 0
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    SDL_Thread* thread = SDL_CreateThread(
        editor_menu_authoring_injector, "editor_menu_authoring", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int injector_result = 1;
    SDL_WaitThread(thread, &injector_result);

    LevelRuntimeData* lvl = level_editor_testing_level();
    ASSERT_NE(nullptr, lvl) << "the editor must have published its level";
    const int type_after = static_cast<int>(lvl->world().type);
    const std::string title_after = lvl->world().title;
    const int par_after = static_cast<int>(lvl->world().par_value);
    const int levelchanged_after = eds().levelchanged;
    const int mode_after = level_editor_testing_mode();

    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    ASSERT_EQ(0, injector_result)
        << "every scripted click must be consumed and acknowledged by the editor";
    EXPECT_EQ(GameWorld::TYPE_CAN_EXIT_WHENEVER |
                  GameWorld::TYPE_MUST_DESTROY_GENERATORS |
                  GameWorld::TYPE_MUST_PROTECT_NAMED_NPCS,
              type_after)
        << "the three Goals rows each XOR one goal bit into world().type";
    EXPECT_EQ(std::string("New Level"), title_after)
        << "File > Level > New clears the level, which retitles it 'New Level'";
    EXPECT_EQ(42, par_after)
        << "Level > Details > Par value... stores the prompted integer";
    EXPECT_EQ(1, levelchanged_after)
        << "authoring a level through the menus dirties it";
    EXPECT_EQ(1, mode_after)
        << "T then O leaves the editor in Object mode";
}


// Terrain mode paints the clicked cell with the tile-pane brush; Object mode
// places the object-pane brush there, and a right click picks the brush back
// off whatever is under the pointer. The paint and the placement are read
// back off the editor's own level after the loop returns — the placed
// walker's snapped position is also how the painted cell is identified.
TEST(LevelEditorInteractions, terrain_brush_paints_and_object_brush_places_on_the_clicked_cell)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    SDL_Thread* thread = SDL_CreateThread(
        editor_paint_and_place_injector, "editor_paint_and_place", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int injector_result = 1;
    SDL_WaitThread(thread, &injector_result);

    LevelRuntimeData* lvl = level_editor_testing_level();
    ASSERT_NE(nullptr, lvl) << "the editor must have published its level";
    const int levelchanged_after = eds().levelchanged;
    const GameWorld* edited_after = level_editor_testing_edited_level();

    picker_testing_yes_or_no_queue_clear();

    ASSERT_EQ(0, injector_result)
        << "every scripted click must be consumed and acknowledged by the editor";
    ASSERT_EQ(1u, lvl->world().oblist.size())
        << "one Object-mode click on the map places exactly one object";
    const walker* placed = lvl->world().oblist.front().get();
    ASSERT_NE(nullptr, placed) << "the placed entry must be a live walker";
    EXPECT_EQ(FAMILY_SOLDIER, placed->family())
        << "the object pane's first cell is the Living/soldier brush";
    EXPECT_EQ(static_cast<int>(Order::Living), static_cast<int>(placed->query_order()))
        << "the placed object should carry the brush's order";
    EXPECT_EQ(&lvl->world(), edited_after)
        << "a new level is a lone entry level, and the editor edits it";
    EXPECT_EQ(1, levelchanged_after) << "placing an object dirties the level";

    // The paint stroke and the placement clicked the same map cell, so the
    // walker's snapped position names the cell the terrain brush wrote.
    const int cell_x = static_cast<int>(placed->xpos()) / GRID_SIZE;
    const int cell_y = static_cast<int>(placed->ypos()) / GRID_SIZE;
    smoother& sm = lvl->world().mysmoother;
    EXPECT_EQ(TYPE_WATER, sm.query_genre_x_y(cell_x, cell_y))
        << "the tile pane's water brush must be written into the clicked cell "
           "(a new level's grid is all grass)";
    EXPECT_EQ(TYPE_GRASS, sm.query_genre_x_y(cell_x + 2, cell_y + 2))
        << "only the clicked cell is painted; the grid two cells over stays grass";

    // The injector left the brush on the elf and then right-clicked the
    // placed soldier; the pick is what put the soldier back.
    EXPECT_EQ(FAMILY_SOLDIER, level_editor_testing_object_brush_family())
        << "a right click picks the clicked object's family into the brush";
    EXPECT_EQ(static_cast<int>(Order::Living),
              level_editor_testing_object_brush_order())
        << "a right click picks the clicked object's order into the brush";
}


namespace
{
// Reach Object mode from whatever mode an earlier test left: T always lands
// on Terrain (retryable), and one O from Terrain lands on Object.
bool enter_object_mode()
{
    return retry_until([]() { return key_settled(SDLK_T); },
                       []() { return level_editor_testing_mode() == 0; }) &&
           key_settled(SDLK_O) &&
           wait_until([]() { return level_editor_testing_mode() == 1; },
                      kEditorEditCeilingMs);
}

// A digit key sets the brush team outright, so it is safe to repeat.
bool press_team_digit(SDL_Keycode digit, int expected_team)
{
    return retry_until([digit]() { return key_settled(digit); },
                       [expected_team]() {
                           return level_editor_testing_object_brush_team() ==
                                  expected_team;
                       });
}

// ']' / '[' step the brush level by one; '[' refuses to go below 1.
bool press_brush_level(SDL_Keycode key, int expected_level)
{
    return key_settled(key) &&
           wait_until([expected_level]() {
               return level_editor_testing_object_brush_level() == expected_level;
           }, kEditorEditCeilingMs);
}

int editor_brush_key_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);

    // A known level: par 1, no goal bits, and (from the ESC arm below) a
    // dirty flag this injector controls.
    if (ok)
        ok = author_new_level();
    if (ok)
        ok = enter_object_mode();

    // Teams 0-7 are the digit row, and every digit has its own arm in the
    // editor's key handler, so every digit gets pressed and pinned here: 5
    // then 0 first, proving the digit chooses the team rather than merely
    // nudging it, then the rest of the row. The closing 1 (after the ESC
    // arm below) restores the brush default for the rest of the binary.
    if (ok)
        ok = press_team_digit(SDLK_5, 5);
    if (ok)
        ok = press_team_digit(SDLK_0, 0);
    if (ok)
        ok = press_team_digit(SDLK_2, 2);
    if (ok)
        ok = press_team_digit(SDLK_3, 3);
    if (ok)
        ok = press_team_digit(SDLK_4, 4);
    if (ok)
        ok = press_team_digit(SDLK_6, 6);
    if (ok)
        ok = press_team_digit(SDLK_7, 7);

    // Walk the brush level down to the floor first: the editor's static
    // brush carries whatever an earlier session left.
    for (int i = 0; ok && i < 24; ++i)
    {
        const int here = level_editor_testing_object_brush_level();
        if (here <= 1)
            break;
        ok = press_brush_level(SDLK_LEFTBRACKET, here - 1);
    }
    if (ok)
        ok = (level_editor_testing_object_brush_level() == 1);
    // '[' at 1 is refused, not wrapped: the press is consumed (the queue
    // drains) and the level stays 1.
    if (ok)
        ok = key_settled(SDLK_LEFTBRACKET) &&
             level_editor_testing_object_brush_level() == 1;
    if (ok)
        ok = press_brush_level(SDLK_RIGHTBRACKET, 2);
    if (ok)
        ok = press_brush_level(SDLK_RIGHTBRACKET, 3);
    if (ok)
        ok = press_brush_level(SDLK_LEFTBRACKET, 2);
    if (ok)
        ok = press_brush_level(SDLK_LEFTBRACKET, 1);

    // 'g' toggles grid snap in Object mode. A toggle is never retried; each
    // press is acknowledged by the value it flips to, and the second press
    // puts the editor's static brush back the way it was found.
    const bool snap_before = level_editor_testing_object_brush_snap_to_grid();
    if (ok)
        ok = key_settled(SDLK_G) &&
             wait_until([snap_before]() {
                 return level_editor_testing_object_brush_snap_to_grid() !=
                        snap_before;
             }, kEditorEditCeilingMs);
    if (ok)
        ok = key_settled(SDLK_G) &&
             wait_until([snap_before]() {
                 return level_editor_testing_object_brush_snap_to_grid() ==
                        snap_before;
             }, kEditorEditCeilingMs);

    // F5 resmooths the terrain and dirties the level. Zeroing the flag first
    // makes the flip back to 1 acknowledge THIS press.
    if (ok)
    {
        eds().levelchanged = 0;
        ok = retry_until([]() { return key_settled(SDLK_F5); },
                         []() { return eds().levelchanged == 1; });
    }
    // F9 reloads the scenario palette. It publishes nothing outside the
    // editor's own palette buffer, so the drained queue is the whole oracle.
    if (ok)
        ok = key_settled(SDLK_F9);

    // ESC with a dirty level asks before leaving. Answer "no" and the editor
    // must stay in its loop — proven by driving one more key through it.
    if (ok)
    {
        picker_testing_yes_or_no_queue_clear();
        picker_testing_yes_or_no_queue_push(false);
        ok = eds().levelchanged == 1 && key_settled(SDLK_ESCAPE);
    }
    if (ok)
        ok = press_team_digit(SDLK_1, 1);

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

int editor_select_delete_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);

    // Start from an empty object list and a known draw position.
    if (ok)
        ok = author_new_level();
    if (ok)
        ok = retry_until([]() { return key_settled(SDLK_T); },
                         []() { return level_editor_testing_mode() == 0; });
    // Warm-up stroke in Terrain mode: it consumes a "Pick" toggle an earlier
    // editor session may have left armed without placing anything.
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    if (ok)
        ok = key_settled(SDLK_O) &&
             wait_until([]() { return level_editor_testing_mode() == 1; },
                        kEditorEditCeilingMs);
    if (ok)
    {
        eds().rowsdown = 0;
        ok = retry_until(
            []() { return click_settled(kObjectPaneFirstX, kObjectPaneFirstY); },
            []() {
                return level_editor_testing_object_brush_family() == FAMILY_SOLDIER &&
                       level_editor_testing_object_brush_order() ==
                           static_cast<int>(Order::Living);
            });
    }
    // The placement is acknowledged by its own levelchanged flip, so an
    // editor that never places fails here rather than sliding into an empty
    // end state that would look like a successful delete.
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    // Select mode (one O from Object; never retried), then rect-select the
    // placed soldier. The first small motion anchors the rectangle near the
    // press before it is stretched over the cell.
    if (ok)
        ok = key_settled(SDLK_O) &&
             wait_until([]() { return level_editor_testing_mode() == 2; },
                        kEditorEditCeilingMs);
    if (ok)
    {
        inject_mouse_down(game_to_window_x(130), game_to_window_y(95));
        push_mouse_motion_game(135, 100, 5, 5);
        push_mouse_motion_game(200, 155, 65, 55);
        inject_mouse_up(game_to_window_x(200), game_to_window_y(155));
        ok = wait_for_drained_event_queue(kEditorDrainCeilingMs);
    }

    // DELETE removes every selected walker and dirties the level once per
    // removal, so the flip back to 1 acknowledges that something really was
    // selected and really was removed.
    if (ok)
    {
        eds().levelchanged = 0;
        ok = key_settled(SDLK_DELETE) &&
             wait_until([]() { return eds().levelchanged == 1; },
                        kEditorEditCeilingMs);
    }

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}
} // namespace


// The object brush's keyboard arms: the digit row picks the team outright,
// ']' / '[' step the authored level and refuse to go below 1, 'g' toggles
// grid snap, F5 resmooths and dirties, F9 reloads the palette, and ESC over a
// dirty level obeys the "Quit without saving?" answer instead of leaving
// regardless.
TEST(LevelEditorInteractions, brush_keys_author_team_level_snap_and_f5_dirties_the_level)
{
    EditorDecorStateGuard state_guard;   // enters with both dirty flags 0
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    SDL_Thread* thread = SDL_CreateThread(
        editor_brush_key_injector, "editor_brush_keys", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int injector_result = 1;
    SDL_WaitThread(thread, &injector_result);

    const int team_after = level_editor_testing_object_brush_team();
    const int brush_level_after = level_editor_testing_object_brush_level();
    const int levelchanged_after = eds().levelchanged;
    const int yes_no_remaining = picker_testing_yes_or_no_queue_remaining();

    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    ASSERT_EQ(0, injector_result)
        << "every brush key must be consumed and acknowledged by the editor";
    EXPECT_EQ(1, team_after)
        << "the last digit pressed ('1') is the team the brush carries";
    EXPECT_EQ(1, brush_level_after)
        << "']' twice and '[' twice from the floor leave the brush at level 1";
    EXPECT_EQ(1, levelchanged_after)
        << "F5 resmooths the terrain and dirties the level";
    EXPECT_EQ(0, yes_no_remaining)
        << "ESC over a dirty level must ASK before leaving, consuming the "
           "queued 'no' answer";
}


// Rect-select plus DELETE is the editor's only way to remove a placed object
// with the keyboard. The placement is acknowledged mid-flight (levelchanged
// 0 -> 1) and so is the delete, so an editor that never placed cannot pass by
// leaving an empty list behind.
TEST(LevelEditorInteractions, select_rect_then_delete_key_removes_the_placed_object)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    SDL_Thread* thread = SDL_CreateThread(
        editor_select_delete_injector, "editor_select_delete", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int injector_result = 1;
    SDL_WaitThread(thread, &injector_result);

    LevelRuntimeData* lvl = level_editor_testing_level();
    ASSERT_NE(nullptr, lvl) << "the editor must have published its level";
    const std::size_t oblist_after = lvl->world().oblist.size();

    picker_testing_yes_or_no_queue_clear();

    ASSERT_EQ(0, injector_result)
        << "the placement and the DELETE must each be acknowledged by the "
           "editor's own dirty flag";
    EXPECT_EQ(0u, oblist_after)
        << "DELETE removes every rect-selected walker from the level";
}


namespace
{
struct EditorAuthoringThreadState
{
    bool started = false;
    bool finished = false;
    const char* step = "editor entry";
};

std::vector<std::string> editor_authoring_messages(const char* prefix)
{
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    std::vector<std::string> messages;
    for (const auto& entry : g_trace_buffer)
        if (entry.category == "editor" && entry.message.starts_with(prefix))
            messages.push_back(entry.message);
    return messages;
}

bool prepare_authoring_brush(EditorAuthoringThreadState& state)
{
    state.step = "first complete editor frame";
    if (!wait_for_trace_line("editor", "input_ready", kEditorEntryCeilingMs))
        return false;
    state.step = "clear stock objects";
    picker_testing_yes_or_no_queue_clear();
    picker_testing_yes_or_no_queue_push(true);
    if (!click_settled(90, 10) || !click_settled(90, 145) ||
        picker_testing_yes_or_no_queue_remaining() != 0)
        return false;
    state.step = "Object mode and soldier brush";
    return key_settled(SDLK_T) && key_settled(SDLK_O) &&
           click_settled(246, 81);
}

bool place_and_select_authoring_soldier(EditorAuthoringThreadState& state)
{
    // Retain the original decoy/pick-disarming stroke and selected placement.
    state.step = "soldier placement";
    if (!click_settled(120, 60) || !click_settled(160, 120) || !key_settled(SDLK_O))
        return false;
    state.step = "selection rectangle";
    return editor_input_settled(og::input_native::EventType::MouseButtonDown, [] {
               inject_mouse_down(game_to_window_x(130), game_to_window_y(95));
           }) &&
           editor_input_settled(og::input_native::EventType::MouseMotion, [] {
               push_mouse_motion_game(135, 100, 5, 5);
           }) &&
           editor_input_settled(og::input_native::EventType::MouseMotion, [] {
               push_mouse_motion_game(200, 155, 65, 55);
           }) &&
           editor_input_settled(og::input_native::EventType::MouseButtonUp, [] {
               inject_mouse_up(game_to_window_x(200), game_to_window_y(155));
           });
}

static int editor_ai_cycle_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto& state = *static_cast<EditorAuthoringThreadState*>(data);
    state.started = true;
    bool ok = prepare_authoring_brush(state) && place_and_select_authoring_soldier(state);
    state.step = ok ? "AI cycle clicks" : state.step;
    // One click per state transition. Wait for dispatch, not the desired value.
    for (int click = 0; ok && click < 3; ++click)
        ok = click_settled(60, 112);
    og::runtime::current_session->myscreen_->world().end = 1;
    state.finished = true;
    return ok ? 0 : 1;
}
} // namespace

TEST(LevelEditorInteractions, level_editor_ai_button_cycles_roam_guard_hold)
{
    EditorDecorStateGuard guard;
    eds().rowsdown = 0;
    og::runtime::current_session->myscreen_->world().end = 0;
    trace_clear();

    EditorAuthoringThreadState st;
    SDL_Thread* thread = SDL_CreateThread(editor_ai_cycle_injector, "editor_ai_cycle", &st);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);

    og::runtime::current_session->myscreen_->world().end = 0;

    ASSERT_EQ(0, thread_result) << "editor input step: " << st.step;
    ASSERT_TRUE(st.started) << "injector thread should have started";
    ASSERT_TRUE(st.finished) << "injector thread should have finished";

    ASSERT_TRUE(trace_contains("editor", "ai_cycle to=GUARD act=3 hold=0"))
        << "first AI click should author GUARD (ACT_GUARD, wake-on-sight)";
    ASSERT_TRUE(trace_contains("editor", "ai_cycle to=HOLD act=3 hold=1"))
        << "second AI click should author HOLD (ACT_GUARD + guard_hold_post)";
    ASSERT_TRUE(trace_contains("editor", "ai_cycle to=ROAM act=0 hold=0"))
        << "third AI click should return to ROAM (ACT_RANDOM)";
    EXPECT_EQ((std::vector<std::string>{"ai_cycle to=GUARD act=3 hold=0",
                                       "ai_cycle to=HOLD act=3 hold=1",
                                       "ai_cycle to=ROAM act=0 hold=0"}),
              editor_authoring_messages("ai_cycle "));
}


namespace
{
static int editor_spawn_delay_injector(void* data)
{
    og::runtime::ensure_thread_session();
    auto& state = *static_cast<EditorAuthoringThreadState*>(data);
    state.started = true;
    bool ok = prepare_authoring_brush(state);
    if (ok)
    {
        state.step = "brush spawn delay";
        level_editor_testing_prompt_queue_clear();
        level_editor_testing_prompt_queue_push("240");
        ok = click_settled(100, 112);
    }
    if (ok)
        ok = place_and_select_authoring_soldier(state);
    if (ok)
    {
        state.step = "selected soldier's seeded delay";
        level_editor_testing_prompt_queue_clear();
        ok = click_settled(100, 112);
    }
    for (const char* value : {"900", "0"})
    {
        if (!ok) break;
        state.step = "selected soldier's authored delay";
        level_editor_testing_prompt_queue_clear();
        level_editor_testing_prompt_queue_push(value);
        ok = click_settled(100, 112);
    }
    og::runtime::current_session->myscreen_->world().end = 1;
    state.finished = true;
    return ok ? 0 : 1;
}
} // namespace

// The delayed-spawn field (.fss v10 spawn_delay) already drives the sim and
// the "WAVE: Ns" HUD row; this pins the editor control that authors it.
TEST(LevelEditorInteractions, level_editor_delay_button_authors_spawn_delay)
{
    EditorDecorStateGuard guard;
    eds().rowsdown = 0;
    og::runtime::current_session->myscreen_->world().end = 0;
    trace_clear();

    EditorAuthoringThreadState st;
    SDL_Thread* thread = SDL_CreateThread(editor_spawn_delay_injector, "editor_spawn_delay", &st);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int thread_result = 0;
    SDL_WaitThread(thread, &thread_result);

    og::runtime::current_session->myscreen_->world().end = 0;
    level_editor_testing_prompt_queue_clear();

    ASSERT_EQ(0, thread_result) << "editor input step: " << st.step;
    ASSERT_TRUE(st.started) << "injector thread should have started";
    ASSERT_TRUE(st.finished) << "injector thread should have finished";

    ASSERT_TRUE(trace_contains("editor", "spawn_delay brush=240 order=0"))
        << "Object-mode Delay should preset the brush";
    ASSERT_TRUE(trace_contains("editor", "spawn_delay set=240 order=0 dormant=0"))
        << "the placed soldier should carry the brush's delay, seeded back into the prompt";
    ASSERT_TRUE(trace_contains("editor", "spawn_delay set=900 order=0 dormant=0"))
        << "Select-mode Delay should author the walker's spawn_delay and leave it awake";
    ASSERT_TRUE(trace_contains("editor", "spawn_delay set=0 order=0 dormant=0"))
        << "0 should clear the delay again";
    EXPECT_EQ((std::vector<std::string>{"spawn_delay brush=240 order=0",
                                       "spawn_delay set=240 order=0 dormant=0",
                                       "spawn_delay set=900 order=0 dormant=0",
                                       "spawn_delay set=0 order=0 dormant=0"}),
              editor_authoring_messages("spawn_delay "));
}

// The object brush's team is picked straight off a walker, whose team_num() is
// an unsigned byte. While the brush stored it in a `char`, a team above 127
// arrived negative and the team buttons — which compare against 0 and MAX_TEAM
// — cycled it further out of the authorable range instead of wrapping inside
// it. Legal teams (0..MAX_TEAM) must be completely unaffected.
TEST(LevelEditorInteractions, object_brush_team_stays_in_the_authorable_range)
{
    ASSERT_EQ(0, level_editor_test_object_brush_team_range())
        << "object-brush team range failed at the negated check index";
}

namespace
{
int count_fade_between_traces()
{
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    int fades = 0;
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category == "video" &&
            entry.message.find("FadeBetween") != std::string::npos)
            ++fades;
    }
    return fades;
}

// Ends the editor as soon as the door's two way-in fades have landed — or
// after a bounded wait, so a regression that drops one fails the pin instead
// of hanging the group.
int editor_door_fade_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    constexpr int kTimeoutMs = 8000;
    for (int waited = 0; waited < kTimeoutMs && count_fade_between_traces() < 2;
         waited += 10)
        SDL_Delay(10);
    og::runtime::current_session->myscreen_->world().end = 1;
    return 0;
}
} // namespace

// #237 flow pin, the LEVEL EDITOR door through the REAL body: the door notes
// Fade, and level_editor()'s LegacyMenuFade spends it — the still-open menu
// fades out, the editor's first composed frame fades in, and the editor
// fades itself out at its exit (before its post-loop reset draw and clear
// touch the buffer). Dropping the fade-in (as the editor once did) left the
// door at 1 fade in against 2 back, the asymmetry the invariant forbids.
// Counted here: the editor's first-frame fade-in (the test boundary leaves
// the window black, so the door's fade-out of the "menu" is a traceless
// no-op), then the editor's own exit fade-out. Its partner, the parent menu
// loop's fade-in off the black window, has no parent loop in this test —
// the black window is asserted instead, and
// MenuEngine.nested_menu_door_bracket_* pins the loop half.
TEST(LevelEditorInteractions, level_editor_door_fades_symmetrically)
{
    og::ui::menu_transition_testing_reset();
    og::runtime::current_session->myscreen_->world().end = 0;
    trace_clear();

    SDL_Thread* thread = SDL_CreateThread(editor_door_fade_injector,
                                          "editor_door_fade", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)og::ui::run_nested_menu_door(&level_editor);

    SDL_WaitThread(thread, nullptr);
    og::runtime::current_session->myscreen_->world().end = 0;

    const int total = count_fade_between_traces();
    EXPECT_EQ(2, total)
        << "over a black window the door fades the editor's first frame in, "
           "and the editor opens the way back with its own exit fade-out";
    EXPECT_TRUE(og::runtime::current_session->myscreen_->window_is_black())
        << "the editor's exit leaves the window black; the still-open parent "
           "menu loop's next present is the matching fade-in";
    og::ui::menu_transition_testing_reset();
}

// ---------------------------------------------------------------------------
// The editor-exit phantom click (the reporter's literal scenario): exit the
// LEVEL EDITOR through its own File -> Exit menu, hover BEGIN NEW GAME during
// the fade back to the main menu — and BEGIN NEW GAME activates itself.
// Mechanism: the editor pumps its own events and reads the mouse only via
// query_mouse_no_poll(), so every click made inside it mints a coordinate-less
// collapsed-tap pending click (input.cpp g_pending_left_clicks); the main
// menu's leftmouse() then pairs one with the LIVE pointer on its first
// post-door frame. The pointer-handoff rule (docs/menu-engine.md, "Pointer
// handoff") forbids exactly this: no screen may consume a click minted on
// another surface.

#include <openglad/interface/ui/picker_ui_state.h>
#include "test_interact.h"

void picker_main(Sint32 argc, char** argv);
extern int g_picker_mainmenu_calls;
extern int g_picker_max_mainmenu_calls;

static inline PickerState& pks_phantom()
{
    return *og::runtime::current_session->picker_;
}

namespace
{
struct PhantomClickState {
    std::atomic<bool> started{false};
    std::atomic<bool> editor_opened{false};
    std::atomic<bool> editor_closed{false};
    std::atomic<bool> phantom_fired{false};
    std::atomic<bool> finished{false};
};

// Editor clicks go through the same UI-canvas-pinned transform interact()
// uses: under picker_main the window runs at the configured scale (2x), so
// raw window coordinates would land on the wrong editor pixels. While the
// editor is open both canvases are 320x200, so the UI transform is exact.
void phantom_click_at_canvas(int game_x, int game_y, int delay_ms)
{
    const auto [wx, wy] = ui_canvas_to_window(static_cast<float>(game_x),
                                              static_cast<float>(game_y));
    if (delay_ms > 0) {
        inject_click(static_cast<int>(wx), static_cast<int>(wy), delay_ms);
    } else {
        // A quick tap: press+release land in one editor pump (a collapsed
        // tap — the exact shape the pending-click queue exists for).
        inject_mouse_down(static_cast<int>(wx), static_cast<int>(wy));
        inject_mouse_up(static_cast<int>(wx), static_cast<int>(wy));
    }
}

// Bounded wait on the FadeBetween trace count — the editor-side observable.
// allbuttons[] is NOT one: the editor never rebuilds it, so main-menu ids
// stay visible to has_interactable() while the editor is open.
bool phantom_wait_for_fades(int at_least, int timeout_ms)
{
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        if (count_fade_between_traces() >= at_least)
            return true;
        SDL_Delay(10);
    }
    return count_fade_between_traces() >= at_least;
}

void cleanup_phantom_picker_state()
{
    for (int i = 0; i < 5; i++) {
        pks_phantom().backdrops[static_cast<std::size_t>(i)].reset();
        pks_phantom().backpics[i].free();
    }
    clear_allbuttons();
    og::runtime::current_session->localbuttons_ = nullptr;
    pks_phantom().main_columns_pix.reset();
    pks_phantom().main_columns_data.free();
    pks_phantom().main_title_logo_pix.reset();
    pks_phantom().main_title_logo_data.free();
}

int editor_exit_phantom_injector(void* data)
{
    og::runtime::ensure_thread_session();
    PhantomClickState* st = static_cast<PhantomClickState*>(data);
    st->started = true;

    if (!wait_for_interactable("level_edit", 10000)) {
        st->finished = true;
        return 1;
    }
    // Settle on COMPLETED main-menu frames, not on a clock: FadeBetween is a
    // single blit under TESTING (scripts/check_injector_settles.sh), so the old
    // flat 750 ms waited for an animation that never runs and proved nothing
    // about the menu having composed.
    wait_for_menu_frames(2);
    const int fades_before_door = count_fade_between_traces();
    interact("level_edit");

    // Editor entry = the door's two way-in fades (the still-open menu's
    // fade-out plus the editor's first-frame fade-in). Bounded wait so a
    // regression fails instead of hanging the group.
    if (!phantom_wait_for_fades(fades_before_door + 2, 10000)) {
        // Recovery so the group never hangs: end whatever is open, then
        // leave; the editor_opened guard reds the test.
        og::runtime::current_session->myscreen_->world().end = 1;
        SDL_Delay(500);
        interact("quit");
        st->finished = true;
        return 2;
    }
    st->editor_opened = true;
    SDL_Delay(500);  // let the editor's loop settle on its first frames

    // The reporter's exit, at the editor's own menu geometry
    // (level_editor.cpp menu init: File 0..30 x 0..20 opens Campaign >/
    // Level >/Exit rows at x 0..65, 20px pitch — Exit is y 60..80; the
    // save-confirm it can raise is answered instantly from the TESTING
    // queue the test armed, with no event loop run).
    phantom_click_at_canvas(15, 10, 30);   // File (opens on the release)
    SDL_Delay(300);
    phantom_click_at_canvas(32, 70, 0);    // Exit — a quick collapsed tap
    // The hover: ONLY a motion, queued right behind Exit's release so the
    // pointer is over BEGIN NEW GAME (80,55 140x20 -> centre (150,65))
    // before the main menu's first post-door frame. No click follows.
    {
        const auto [mx, my] = ui_canvas_to_window(150.0f, 65.0f);
        inject_mouse_motion(static_cast<int>(mx), static_cast<int>(my));
    }

    // The way back is two more fades: the editor's own exit fade-out plus
    // the parent menu loop's fade-in off the black window.
    if (!phantom_wait_for_fades(fades_before_door + 4, 10000)) {
        og::runtime::current_session->myscreen_->world().end = 1;
        SDL_Delay(500);
        interact("quit");
        st->finished = true;
        return 3;
    }
    st->editor_closed = true;

    // The phantom: pre-fix, one of the File/Exit pending clicks is spent
    // at the hovered pointer on the menu's first post-door frame,
    // activating BEGIN NEW GAME and opening the company-name-entry screen.
    if (wait_for_interactable("company_name_accept", 2500)) {
        st->phantom_fired = true;
        wait_for_menu_frames(2);  // settle on a COMPLETED name-entry frame
        interact("back");  // escape the name entry so the test cannot hang
        SDL_Delay(300);
        wait_for_interactable("level_edit", 10000);
    }

    SDL_Delay(500);
    interact("quit");  // ends mainmenu(); the TESTING call cap does the rest
    st->finished = true;
    return 0;
}
} // namespace

TEST(LevelEditorInteractions, editor_exit_clicks_cannot_activate_the_main_menu)
{
    og::ui::menu_transition_testing_reset();
    og::runtime::current_session->myscreen_->world().end = 0;

    // A save of our own so the flow is deterministic under --gtest_shuffle
    // (picker_main loads save0 and the editor opens that campaign's level).
    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    og::runtime::current_session->myscreen_->save_data.numplayers = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign =
        "gladiator";
    og::runtime::current_session->myscreen_->save_data.save("save0");

    // The editor's entry path can mark the level changed, so File -> Exit
    // raises the "Quit without saving?" confirm. Queue the YES: the TESTING
    // prompt path answers from the queue and returns at once — it runs no
    // event loop, so the collapsed-tap pending queue the phantom rides on
    // is untouched, exactly as in the reporter's clean-exit scenario.
    picker_testing_yes_or_no_queue_clear();
    picker_testing_yes_or_no_queue_push(true);

    trace_clear();
    PhantomClickState st;
    SDL_Thread* thread = SDL_CreateThread(editor_exit_phantom_injector,
                                          "phantom_injector", &st);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    g_picker_mainmenu_calls = 0;
    g_picker_max_mainmenu_calls = 1;
    picker_main(0, nullptr);
    SDL_WaitThread(thread, nullptr);
    cleanup_phantom_picker_state();
    g_picker_max_mainmenu_calls = 0;
    og::runtime::current_session->myscreen_->world().end = 0;
    picker_testing_yes_or_no_queue_clear();

    ASSERT_TRUE(st.started.load()) << "injector thread never started";
    ASSERT_TRUE(st.finished.load()) << "injector thread never finished";
    ASSERT_TRUE(st.editor_opened.load())
        << "guard: the LEVEL EDITOR door never opened, the pin has no teeth";
    ASSERT_TRUE(st.editor_closed.load())
        << "guard: the File->Exit clicks never closed the editor";
    EXPECT_FALSE(st.phantom_fired.load())
        << "phantom click: the File->Exit clicks made INSIDE the editor were "
           "spent on the main menu — hovering BEGIN NEW GAME during the fade "
           "activated it with no click";
    og::ui::menu_transition_testing_reset();
}


// ---------------------------------------------------------------------------
// Scripted key/wheel sequences through the real editor event loop (#264).
//
// The editor's key handler is only reachable from level_editor()'s own pump,
// so these tests script real SDL events and read the result from the editor's
// function-local static AFTER the loop returns. The script-driven injector in
// THIS section never writes editor state; its one product write is
// world().end, the loop's documented exit flag. (The acknowledging injectors
// above do zero eds().levelchanged / eds().rowsdown between steps, each time
// while the pump is idle, so that the next edit's flip acknowledges itself.)
// ---------------------------------------------------------------------------

// From picker_dialogs.cpp (TESTING).
void picker_testing_yes_or_no_queue_clear();
// From level_editor.cpp (TESTING).
int level_editor_testing_default_maxrows();
LevelRuntimeData* level_editor_testing_level();

namespace
{
// One scripted input. `wheel` != 0 sends a mouse-wheel notch instead of a
// key. `wait_for` (optional) is a substring of a "dialog" trace the driver
// must observe BEFORE sending this step: timed_dialog() eats pending input
// while it is open, so anything queued behind a dialog never reaches the key
// handler.
struct EditorScriptStep
{
    SDL_Keycode key = SDLK_UNKNOWN;
    SDL_Keymod mod = SDL_KMOD_NONE;
    int wheel = 0;
    const char* wait_for = nullptr;
};

EditorScriptStep plain_key(SDL_Keycode k)
{
    return EditorScriptStep{k, SDL_KMOD_NONE, 0, nullptr};
}
EditorScriptStep ctrl_key(SDL_Keycode k)
{
    return EditorScriptStep{k, SDL_KMOD_LCTRL, 0, nullptr};
}
EditorScriptStep wheel_notch(int notches)
{
    return EditorScriptStep{SDLK_UNKNOWN, SDL_KMOD_NONE, notches, nullptr};
}
EditorScriptStep key_after_dialog(SDL_Keycode k, const char* trace_substring)
{
    return EditorScriptStep{k, SDL_KMOD_NONE, 0, trace_substring};
}

bool push_checked_key_press_mod(SDL_Keycode key, SDL_Keymod mod)
{
    SDL_Event down{};
    down.type = SDL_EVENT_KEY_DOWN;
    down.key.key = key;
    down.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    down.key.mod = mod;
    down.key.down = true;
    if (!SDL_PushEvent(&down))
        return false;

    SDL_Event up = down;
    up.type = SDL_EVENT_KEY_UP;
    up.key.down = false;
    return SDL_PushEvent(&up);
}

bool push_checked_wheel(int notches)
{
    SDL_Event wheel{};
    wheel.type = SDL_EVENT_MOUSE_WHEEL;
    wheel.wheel.y = static_cast<float>(notches);
    wheel.wheel.integer_y = notches;
    return SDL_PushEvent(&wheel);
}

struct EditorScriptState
{
    std::vector<EditorScriptStep> script;
};

int editor_key_script_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& state = *static_cast<EditorScriptState*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic", 10000u);

    if (ok)
    {
        for (const EditorScriptStep& step : state.script)
        {
            if (step.wait_for != nullptr &&
                !wait_for_trace_line("dialog", step.wait_for, 10000u))
            {
                ok = false;
                break;
            }
            ok = (step.wheel != 0 ? push_checked_wheel(step.wheel)
                                  : push_checked_key_press_mod(step.key, step.mod)) &&
                 ok;
        }
    }

    // Two drains with an inert fence key between them. The first proves the
    // pump consumed the script; the fence can only be read by the NEXT frame's
    // pump, so the second drain proves the frame that consumed the last
    // scripted event also ran the post-pump work (the tile-selector scroll).
    ok = wait_for_drained_event_queue(10000u) && ok;
    ok = push_checked_key_press_mod(SDLK_F12, SDL_KMOD_NONE) && ok;
    ok = wait_for_drained_event_queue(10000u) && ok;

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

// Runs one real editor session driven by `script`; returns the injector's exit
// code (0 = every event was queued and every awaited dialog appeared).
int run_editor_with_key_script(std::vector<EditorScriptStep> script)
{
    trace_clear();
    og::runtime::current_session->myscreen_->world().end = 0;
    EditorScriptState state;
    state.script = std::move(script);
    SDL_Thread* thread =
        SDL_CreateThread(editor_key_script_injector, "editor_key_script", &state);
    if (thread == nullptr)
        return 1;
    (void)level_editor();
    int result = 1;
    SDL_WaitThread(thread, &result);
    SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);
    return result;
}
} // namespace


// Ctrl+S on a clean level must say exactly "No changes to save." and touch
// nothing: if that arm were dropped, a stray Ctrl+S would either repack the
// campaign or report a save that never happened. A wheel notch after the
// dialog is the positive control — it proves the event loop really ran on.
TEST(LevelEditorInteractions, ctrl_s_with_nothing_dirty_reports_no_changes_and_saves_nothing)
{
    const int maxrows = level_editor_testing_default_maxrows();
    EditorDecorStateGuard state_guard;   // enters with both dirty flags 0
    picker_testing_yes_or_no_queue_clear();
    eds().rowsdown = 0;

    std::vector<EditorScriptStep> script;
    script.push_back(ctrl_key(SDLK_S));
    // Close the timed dialog with a key the editor has no handler for, so the
    // three-second product timeout is never paid.
    script.push_back(
        key_after_dialog(SDLK_F12, "timed_dialog_open No changes to save."));
    // One wheel notch up from the first tile row wraps to the last.
    script.push_back(EditorScriptStep{SDLK_UNKNOWN, SDL_KMOD_NONE, 1,
                                      "timed_dialog_closed No changes to save."});

    const int injector_result = run_editor_with_key_script(std::move(script));

    const int levelchanged_after = eds().levelchanged;
    const int campaignchanged_after = eds().campaignchanged;
    const int rowsdown_after = eds().rowsdown;

    EXPECT_EQ(0, injector_result);
    EXPECT_TRUE(trace_contains("dialog", "timed_dialog_open No changes to save."))
        << "Ctrl+S on a clean level must say 'No changes to save.'";
    EXPECT_FALSE(trace_contains("dialog", "timed_dialog_open Saved."))
        << "nothing was dirty, so nothing may report itself saved";
    EXPECT_FALSE(trace_contains("dialog", "timed_dialog_open Failed to save level."))
        << "a clean level is never handed to saveLevel()";
    EXPECT_FALSE(trace_contains("dialog", "timed_dialog_open Failed to save campaign."))
        << "a clean campaign is never handed to saveCampaign()";
    EXPECT_EQ(0, levelchanged_after) << "a refused save leaves the level clean";
    EXPECT_EQ(0, campaignchanged_after)
        << "a refused save leaves the campaign clean";
    EXPECT_EQ(maxrows - 1, rowsdown_after)
        << "the wheel notch after the dialog reached the editor";
}

namespace
{
// Ctrl+PageUp on a lone level adds an interior level above it and edits it;
// the stroke and the placement that follow land in that level.
bool ctrl_key_settled(SDL_Keycode key)
{
    return editor_input_settled(og::input_native::EventType::KeyUp,
                                [=] { (void)push_checked_key_press_mod(key, SDL_KMOD_LCTRL); });
}

int editor_upper_level_paint_and_place_injector(void* /*data*/)
{
    og::runtime::ensure_thread_session();
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);

    // A new level: a lone entry level, all grass, no objects, drawn from 0,0.
    if (ok)
        ok = author_new_level();
    // Ctrl+PageUp adds the level above and moves the editor onto it. The
    // edited index is a scalar the editor writes only from this key.
    if (ok)
        ok = ctrl_key_settled(SDLK_PAGEUP) &&
             wait_until([]() { return eds().current_level == 1; }, kEditorEditCeilingMs);

    if (ok)
        ok = retry_until([]() { return key_settled(SDLK_T); },
                         []() { return level_editor_testing_mode() == 0; });
    // Warm-up stroke, as in the paint-and-place test: it spends a "Pick"
    // toggle an earlier session may have left armed.
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);
    if (ok)
    {
        eds().rowsdown = 0;
        ok = retry_until(
            []() { return click_settled(kTilePaneWaterX, kTilePaneWaterY); },
            []() { return level_editor_testing_terrain_brush() == PIX_WATER1; });
    }
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    if (ok)
        ok = key_settled(SDLK_O) &&
             wait_until([]() { return level_editor_testing_mode() == 1; },
                        kEditorEditCeilingMs);
    if (ok)
    {
        eds().rowsdown = 0;
        ok = retry_until(
            []() { return click_settled(kObjectPaneFirstX, kObjectPaneFirstY); },
            []() {
                return level_editor_testing_object_brush_family() == FAMILY_SOLDIER &&
                       level_editor_testing_object_brush_order() ==
                           static_cast<int>(Order::Living);
            });
    }
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);

    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}
} // namespace

// Every tool works on the level being edited: after Ctrl+PageUp, the terrain
// brush paints the level above and the object brush places into it, and the
// entry level under it keeps its grass and stays empty.
TEST(LevelEditorInteractions, terrain_and_object_brushes_work_on_the_level_added_above)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();

    SDL_Thread* thread = SDL_CreateThread(
        editor_upper_level_paint_and_place_injector, "editor_upper_level", nullptr);
    ASSERT_TRUE(thread != nullptr) << "failed to create injector thread";

    (void)level_editor();

    int injector_result = 1;
    SDL_WaitThread(thread, &injector_result);

    LevelRuntimeData* lvl = level_editor_testing_level();
    ASSERT_NE(nullptr, lvl) << "the editor must have published its level";
    GameWorld* edited = level_editor_testing_edited_level();
    picker_testing_yes_or_no_queue_clear();

    ASSERT_EQ(0, injector_result)
        << "every scripted key and click must be consumed and acknowledged by the editor";
    GameWorld& entry = lvl->world();
    ASSERT_EQ(2, og::mission::level_count(entry))
        << "Ctrl+PageUp on a lone level adds one level above it";
    ASSERT_NE(nullptr, edited);
    ASSERT_EQ(og::mission::level_above(entry), edited)
        << "the editor edits the level it added";
    EXPECT_TRUE(entry.oblist.empty()) << "nothing was placed into the entry level";
    ASSERT_EQ(1u, edited->oblist.size())
        << "the placement landed in the level being edited";
    const walker* placed = edited->oblist.front().get();
    ASSERT_NE(nullptr, placed);
    EXPECT_EQ(FAMILY_SOLDIER, placed->family());

    const int cell_x = static_cast<int>(placed->xpos()) / GRID_SIZE;
    const int cell_y = static_cast<int>(placed->ypos()) / GRID_SIZE;
    EXPECT_EQ(TYPE_WATER, edited->mysmoother.query_genre_x_y(cell_x, cell_y))
        << "the water brush painted the level being edited";
    EXPECT_EQ(TYPE_GRASS, entry.mysmoother.query_genre_x_y(cell_x, cell_y))
        << "the entry level under it keeps its grass";
}

// Page Up/Down is the whole stack authoring UI: Ctrl+PageUp on the top level
// adds an interior level above it (and lands the editor on it), plain Page
// Up/Down walk the stack, and Ctrl+PageDown takes the top level out. The entry
// level is never taken out — that is what the twelve leading Ctrl+PageDown
// presses assert.
TEST(LevelEditorInteractions, page_keys_add_step_through_and_remove_the_levels_of_a_stack)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();

    std::vector<EditorScriptStep> script;
    // Normalize: whatever stack the mounted campaign's first level carries,
    // Ctrl+PageDown changes nothing once the entry level is alone.
    for (int i = 0; i < 12; ++i)
        script.push_back(ctrl_key(SDLK_PAGEDOWN));
    script.push_back(ctrl_key(SDLK_PAGEUP));    // 1 level -> 2, editor on 1
    script.push_back(ctrl_key(SDLK_PAGEUP));    // 2 levels -> 3, editor on 2
    script.push_back(plain_key(SDLK_PAGEDOWN)); // -> level 1
    script.push_back(plain_key(SDLK_PAGEUP));   // -> level 2
    script.push_back(ctrl_key(SDLK_PAGEDOWN));  // take level 2 out -> 2 levels

    const int injector_result = run_editor_with_key_script(std::move(script));

    // The level the editor moved to after each key, in order.
    std::vector<std::string> edited_levels;
    {
        std::lock_guard<std::mutex> lock(g_trace_mutex);
        for (const auto& entry : g_trace_buffer)
            if (entry.category == "editor" && entry.message.starts_with("edit_level "))
                edited_levels.push_back(entry.message);
    }
    LevelRuntimeData* level = level_editor_testing_level();
    ASSERT_NE(nullptr, level) << "the editor must have run at least once";
    GameWorld& entry = level->world();
    const int level_count_after = og::mission::level_count(entry);
    const int current_level_after = eds().current_level;
    const int levelchanged_after = eds().levelchanged;
    GameWorld* const upper = og::mission::level_above(entry);

    EXPECT_EQ(0, injector_result);
    // The normalizing removals move the editor only on a level that came
    // with a stack; the five keys after them are the ones asserted.
    ASSERT_GE(edited_levels.size(), 5u);
    edited_levels.erase(edited_levels.begin(),
                        edited_levels.end() - 5);
    EXPECT_EQ((std::vector<std::string>{"edit_level 1", "edit_level 2", "edit_level 1",
                                        "edit_level 2", "edit_level 1"}),
              edited_levels)
        << "each add moves the editor onto the new level, Page Down and Page Up step "
           "one level, and taking out the level it stood on moves it down one";
    EXPECT_EQ(2, level_count_after)
        << "twelve refused removals, two adds and one removal leave two levels";
    EXPECT_EQ(1, current_level_after)
        << "taking out the level the editor stood on moves it down one";
    ASSERT_NE(nullptr, upper) << "the entry level links up to the level left";
    EXPECT_EQ(upper, og::mission::level_at(entry, 1));
    EXPECT_EQ(nullptr, og::mission::level_above(*upper))
        << "the level taken out no longer hangs above its old level";
    EXPECT_NE(0, upper->type & GameWorld::TYPE_INTERIOR)
        << "a level added above is an interior level";
    EXPECT_EQ(1, levelchanged_after)
        << "changing the stack dirties the level";
}

// The tile-selector wheel wraps instead of running off either end of the
// palette: one notch up from the first row lands on the last row, one notch
// down from the last row lands back on the first.
TEST(LevelEditorInteractions, one_wheel_notch_wraps_the_tile_selector_both_ways)
{
    const int maxrows = level_editor_testing_default_maxrows();
    ASSERT_EQ(29, maxrows) << "116 default background tiles, 4 to a row";

    int rowsdown_after_up = -1;
    int rowsdown_after_down = -1;
    {
        EditorDecorStateGuard state_guard;
        picker_testing_yes_or_no_queue_clear();
        eds().rowsdown = 0;
        const int result = run_editor_with_key_script({wheel_notch(1)});
        rowsdown_after_up = eds().rowsdown;
        EXPECT_EQ(0, result);
    }
    {
        EditorDecorStateGuard state_guard;
        picker_testing_yes_or_no_queue_clear();
        eds().rowsdown = maxrows - 1;
        const int result = run_editor_with_key_script({wheel_notch(-1)});
        rowsdown_after_down = eds().rowsdown;
        EXPECT_EQ(0, result);
    }

    EXPECT_EQ(maxrows - 1, rowsdown_after_up)
        << "one notch up from the first row wraps to the last row";
    EXPECT_EQ(0, rowsdown_after_down)
        << "one notch down from the last row wraps to the first";
}

// ---------------------------------------------------------------------------
// Held pan keys. The editor samples WASD from keystates_ every frame (not from
// key events), and a pushed SDL key event never moves SDL's keyboard-state
// array, so the session's keystates_ is pointed at a test-owned array BEFORE
// level_editor() is entered and restored after it returns (the injector
// thread never touches it). While a key is held the camera moves one
// SCROLLSIZE (8 px) step per frame and stops at the first step past its pan
// limit (level_editor.cpp PAN_LIMIT_*), so after enough frames the position
// is pinned to an 8-pixel window, whatever the entry position.
//
// The editor resets the camera to (0,0) on exit, so the position is sampled
// by the injector inside the session, after the last fence frame. Every
// fence round trip passes through the SDL event-queue lock on both threads,
// and once the camera sits past its limit the editor stops writing it, so
// the sample reads a value last written several synchronised frames earlier.
// ---------------------------------------------------------------------------
namespace
{
class HeldEditorKeys
{
public:
    HeldEditorKeys()
        : saved_(og::runtime::current_session->keystates_)
    {
        keys_.fill(false);
        og::runtime::current_session->keystates_ = keys_.data();
    }
    ~HeldEditorKeys()
    {
        og::runtime::current_session->keystates_ = saved_;
    }
    HeldEditorKeys(const HeldEditorKeys&) = delete;
    HeldEditorKeys& operator=(const HeldEditorKeys&) = delete;

    void hold(int key) { keys_[static_cast<std::size_t>(key)] = true; }

private:
    const bool* saved_;
    std::array<bool, SDL_SCANCODE_COUNT> keys_{};
};

// More editor frames than any accepted pan distance needs: a limit of
// kMaxPanTiles tiles is at most (GRID_SIZE * kMaxPanTiles + 60) / 8 steps
// from any on-map start.
constexpr int kPanFrames = 400;
constexpr int kMaxPanTiles = 180;

struct EditorPanSample
{
    int frames = 0;
    bool sampled = false;
    Sint32 topx = 0;
    Sint32 topy = 0;
    int grid_w = 0;
    int grid_h = 0;
};

// Drives `frames` editor frames (each inert fence key is consumed by exactly
// one pump, so every drained fence is one more completed frame), samples the
// camera, then ends the session.
int editor_pan_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& state = *static_cast<EditorPanSample*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic", 10000u);
    for (int i = 0; ok && i < state.frames; ++i)
    {
        ok = push_checked_key_press_mod(SDLK_F12, SDL_KMOD_NONE) &&
             wait_for_drained_event_queue(10000u);
    }
    if (ok)
    {
        LevelRuntimeData* level = level_editor_testing_level();
        if (level != nullptr)
        {
            state.topx = level->level_visuals().topx;
            state.topy = level->level_visuals().topy;
            state.grid_w = level->world().grid.w;
            state.grid_h = level->world().grid.h;
            state.sampled = true;
        }
    }
    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

int run_editor_pan_session(EditorPanSample& sample)
{
    trace_clear();
    og::runtime::current_session->myscreen_->world().end = 0;
    SDL_Thread* thread =
        SDL_CreateThread(editor_pan_injector, "editor_pan", &sample);
    if (thread == nullptr)
        return 1;
    (void)level_editor();
    int result = 1;
    SDL_WaitThread(thread, &result);
    SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);
    return result;
}
} // namespace

TEST(LevelEditorInteractions, held_pan_keys_scroll_the_camera_to_each_pan_limit)
{
    EditorPanSample right_down;
    right_down.frames = kPanFrames;
    {
        EditorDecorStateGuard state_guard;
        picker_testing_yes_or_no_queue_clear();
        HeldEditorKeys keys;
        keys.hold(KEYSTATE_d);
        keys.hold(KEYSTATE_s);
        ASSERT_EQ(0, run_editor_pan_session(right_down));
    }
    EditorPanSample left_up;
    left_up.frames = kPanFrames;
    {
        EditorDecorStateGuard state_guard;
        picker_testing_yes_or_no_queue_clear();
        HeldEditorKeys keys;
        keys.hold(KEYSTATE_a);
        keys.hold(KEYSTATE_w);
        ASSERT_EQ(0, run_editor_pan_session(left_up));
    }
    ASSERT_TRUE(right_down.sampled && left_up.sampled);
    ASSERT_GT(right_down.grid_w, 0);
    ASSERT_LE(right_down.grid_w, kMaxPanTiles) << "kPanFrames would not reach the limit";
    ASSERT_GT(right_down.grid_h, 0);
    ASSERT_LE(right_down.grid_h, kMaxPanTiles) << "kPanFrames would not reach the limit";

    // PAN_LIMIT_RIGHT = GRID_SIZE*w - 320 + 80 and PAN_LIMIT_DOWN =
    // GRID_SIZE*h - 200 + 80; PAN_LIMIT_LEFT = PAN_LIMIT_UP = -60. A step is
    // taken while the position is still at or inside the limit, so the camera
    // comes to rest within one 8-px step past it.
    const Sint32 limit_right = GRID_SIZE * right_down.grid_w - 320 + 80;
    const Sint32 limit_down = GRID_SIZE * right_down.grid_h - 200 + 80;
    EXPECT_GT(right_down.topx, limit_right) << "holding D pans right to the limit";
    EXPECT_LE(right_down.topx, limit_right + 8) << "and stops one step past it";
    EXPECT_GT(right_down.topy, limit_down) << "holding S pans down to the limit";
    EXPECT_LE(right_down.topy, limit_down + 8) << "and stops one step past it";
    EXPECT_LT(left_up.topx, -60) << "holding A pans left to the limit";
    EXPECT_GE(left_up.topx, -60 - 8) << "and stops one step past it";
    EXPECT_LT(left_up.topy, -60) << "holding W pans up to the limit";
    EXPECT_GE(left_up.topy, -60 - 8) << "and stops one step past it";
}

// ---------------------------------------------------------------------------
// Held-mouse editor flows. The editor's held-left-button work (minimap
// recentre, decor brush) runs once per frame WHILE the button is down, and
// the mouse-up paths that follow are covered on their own, so every sample
// below is taken with the button still held and only then released: an
// oracle read after the release could be satisfied by the up path alone.
// ---------------------------------------------------------------------------
namespace
{
// Menu rows in GAME coordinates (LevelEditorData's constructor: File 0..30,
// Campaign 30..85, Level 85..125; rows 20 px from y=20; submenus open to the
// right of their parent).
constexpr int kCampaignX = 57, kCampaignY = 10;                 // Campaign
constexpr int kCampaignProfileX = 59, kCampaignProfileY = 50;   // Profile >
constexpr int kCampaignTitleX = 136, kCampaignTitleY = 50;      // Title...
constexpr int kMapSizeX = 255, kMapSizeY = 70;                  // Map size...

bool enter_terrain_mode()
{
    return retry_until([]() { return key_settled(SDLK_T); },
                       []() { return level_editor_testing_mode() == 0; });
}

void press_left_game(int gx, int gy)
{
    push_mouse_button_game(true, gx, gy, SDL_BUTTON_LEFT);
}

bool release_left_game(int gx, int gy)
{
    push_mouse_button_game(false, gx, gy, SDL_BUTTON_LEFT);
    return wait_for_drained_event_queue(kEditorDrainCeilingMs);
}

struct EditorMinimapSample
{
    bool ok = false;
    int grid_w = 0;
    int grid_h = 0;
    Sint32 topx_before = 0;
    Sint32 topy_before = 0;
    Sint32 topx_held = 0;
    Sint32 topy_held = 0;
    Sint32 expected_topx = 0;
    Sint32 expected_topy = 0;
};

// A held press on the minimap recentres the camera on the pressed map cell:
// set_draw_pos(radarx*GRID + rel_x*GRID - 160, radary*GRID + rel_y*GRID - 100)
// with rel_* the offset into the minimap block. A new level is 40x60, so the
// radar block is 40x44 (RADAR_X/Y clamp), radarx is pinned to 0 and radary
// stays 0 for any camera y below 22 tiles.
int editor_minimap_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& sample = *static_cast<EditorMinimapSample*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);
    if (ok)
        ok = author_new_level();
    if (ok)
        ok = enter_terrain_mode();
    LevelRuntimeData* level = ok ? level_editor_testing_level() : nullptr;
    if (level == nullptr)
        ok = false;
    if (ok)
    {
        sample.grid_w = level->world().grid.w;
        sample.grid_h = level->world().grid.h;
        sample.topx_before = level->level_visuals().topx;
        sample.topy_before = level->level_visuals().topy;
        ok = sample.grid_w == 40 && sample.grid_h == 60;
    }
    if (ok)
    {
        const viewscreen& view = *og::runtime::current_session->myscreen_->viewob[0];
        constexpr int kRelX = 20;
        constexpr int kRelY = 12;
        const int block_x = static_cast<int>(view.endx) - 40 - 4;
        const int block_y = static_cast<int>(view.endy) - 44 - 4;
        const int gx = block_x + kRelX;
        const int gy = block_y + kRelY;
        sample.expected_topx = kRelX * GRID_SIZE - 160;
        sample.expected_topy = kRelY * GRID_SIZE - 100;
        press_left_game(gx, gy);
        ok = wait_until(
            [&]() {
                return level->level_visuals().topx == sample.expected_topx &&
                       level->level_visuals().topy == sample.expected_topy;
            },
            kEditorEditCeilingMs);
        sample.topx_held = level->level_visuals().topx;
        sample.topy_held = level->level_visuals().topy;
        ok = release_left_game(gx, gy) && ok;
    }
    sample.ok = ok;
    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

struct EditorDecorSample
{
    bool ok = false;
    bool decor_mode = false;
    int dirty_while_held = -1;
    int decor_cells = -1;
    int decor_value = -1;
    int base_genre = -1;
};

// Decor mode (B in Terrain mode) paints the current floor's decor plane
// under the held button and dirties the level; the base grid under the
// stroke is left alone. The brush is the editor's default, DECOR_TORCH1.
int editor_decor_brush_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& sample = *static_cast<EditorDecorSample*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);
    if (ok)
        ok = author_new_level();
    if (ok)
        ok = enter_terrain_mode();
    // Warm-up stroke: a "Pick" left armed by an earlier session is consumed
    // by the first map click (the paint test's discipline).
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX + 3 * GRID_SIZE, kMapCellY);
    if (ok)
        ok = key_settled(SDLK_B) &&
             wait_until([]() { return eds().decor_mode; }, kEditorEditCeilingMs);
    sample.decor_mode = eds().decor_mode;
    if (ok)
    {
        eds().levelchanged = 0;   // idle: the previous step was acknowledged
        press_left_game(kMapCellX, kMapCellY);
        ok = wait_until([]() { return eds().levelchanged == 1; },
                        kEditorEditCeilingMs);
        sample.dirty_while_held = eds().levelchanged;
        LevelRuntimeData* level = level_editor_testing_level();
        if (ok && level != nullptr)
        {
            GameWorld& world = level->world();
            const PixieData& plane = world.decor_for_floor(0);
            int cells = 0;
            if (plane.valid())
            {
                for (int y = 0; y < plane.h; ++y)
                    for (int x = 0; x < plane.w; ++x)
                    {
                        const unsigned char d =
                            plane.data[static_cast<std::size_t>(y * plane.w + x)];
                        if (d == DECOR_NONE)
                            continue;
                        ++cells;
                        sample.decor_value = d;
                        sample.base_genre =
                            world.smoother_for_floor(0).query_genre_x_y(x, y);
                    }
            }
            sample.decor_cells = cells;
        }
        ok = release_left_game(kMapCellX, kMapCellY) && ok;
    }
    sample.ok = ok;
    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

template <typename Sample>
int run_editor_with_injector(SDL_ThreadFunction injector, Sample& sample,
                             const char* name)
{
    trace_clear();
    og::runtime::current_session->myscreen_->world().end = 0;
    SDL_Thread* thread = SDL_CreateThread(injector, name, &sample);
    if (thread == nullptr)
        return 1;
    (void)level_editor();
    int result = 1;
    SDL_WaitThread(thread, &result);
    SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_KEY_UP);
    SDL_FlushEvents(SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP);
    return result;
}
} // namespace

TEST(LevelEditorInteractions, held_press_on_the_minimap_recentres_the_camera_on_that_cell)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();
    EditorMinimapSample sample;
    const int result = run_editor_with_injector(editor_minimap_injector,
                                                sample, "editor_minimap");
    picker_testing_yes_or_no_queue_clear();

    EXPECT_EQ(0, result);
    EXPECT_EQ(40, sample.grid_w) << "File > Level > New builds a 40x60 grid";
    EXPECT_EQ(60, sample.grid_h);
    EXPECT_EQ(160, sample.expected_topx);
    EXPECT_EQ(92, sample.expected_topy);
    EXPECT_NE(sample.expected_topx, sample.topx_before)
        << "control: the camera did not already sit on the target";
    EXPECT_EQ(sample.expected_topx, sample.topx_held)
        << "a held press 20 cells into the minimap puts that cell at the "
           "camera centre (x)";
    EXPECT_EQ(sample.expected_topy, sample.topy_held)
        << "and 12 cells down (y)";
}

TEST(LevelEditorInteractions, held_decor_brush_paints_the_decor_plane_and_dirties_the_level)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();
    EditorDecorSample sample;
    const int result = run_editor_with_injector(editor_decor_brush_injector,
                                                sample, "editor_decor_brush");
    picker_testing_yes_or_no_queue_clear();

    EXPECT_EQ(0, result);
    EXPECT_TRUE(sample.decor_mode) << "B switches Terrain mode to decor painting";
    EXPECT_EQ(1, sample.dirty_while_held)
        << "the held decor stroke dirties the level before the button is up";
    EXPECT_EQ(1, sample.decor_cells)
        << "exactly the pressed cell carries decor on a new level";
    EXPECT_EQ(static_cast<int>(DECOR_TORCH1), sample.decor_value)
        << "the default decor brush is the torch";
    EXPECT_EQ(static_cast<int>(TYPE_GRASS), sample.base_genre)
        << "control: the decor brush leaves the base tile under it alone";
}

namespace
{
struct EditorSaveSample
{
    bool ok = false;
    int levelchanged_before_save = -1;
    int campaignchanged_before_save = -1;
    int levelchanged_after_save = -1;
    int campaignchanged_after_save = -1;
};

constexpr const char* kSavedCampaignTitle = "Cov98 Ctrl S Title";

// Dirty BOTH the level (a paint stroke) and the campaign (Campaign > Profile
// > Title... answered from the prompt queue), then Ctrl+S.
int editor_ctrl_s_both_dirty_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& sample = *static_cast<EditorSaveSample*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);
    if (ok)
        ok = enter_terrain_mode();
    if (ok)
        ok = stroke_dirties_the_level(kMapCellX, kMapCellY);
    if (ok)
        ok = retry_until(
            []() {
                level_editor_testing_prompt_queue_clear();
                level_editor_testing_prompt_queue_push(kSavedCampaignTitle);
                return click_settled(kCampaignX, kCampaignY) &&
                       click_settled(kCampaignProfileX, kCampaignProfileY) &&
                       click_settled(kCampaignTitleX, kCampaignTitleY);
            },
            []() { return eds().campaignchanged == 1; });
    sample.levelchanged_before_save = eds().levelchanged;
    sample.campaignchanged_before_save = eds().campaignchanged;
    if (ok)
        ok = push_checked_key_press_mod(SDLK_S, SDL_KMOD_LCTRL) &&
             wait_for_trace_line("dialog", "timed_dialog_open Saved.", 20000u);
    // Close the timed dialog with an inert key (its product timeout is 3 s).
    if (ok)
        ok = push_checked_key_press_mod(SDLK_F12, SDL_KMOD_NONE) &&
             wait_for_trace_line("dialog", "timed_dialog_closed Saved.", 10000u);
    if (ok)
        ok = wait_for_drained_event_queue(kEditorDrainCeilingMs);
    sample.levelchanged_after_save = eds().levelchanged;
    sample.campaignchanged_after_save = eds().campaignchanged;
    sample.ok = ok;
    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

int count_dialog_traces(const std::string& substring)
{
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    int count = 0;
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category == "dialog" &&
            entry.message.find(substring) != std::string::npos)
            ++count;
    }
    return count;
}
} // namespace

// Ctrl+S with BOTH the level and the campaign dirty saves both, clears both
// dirty flags and says exactly "Saved." once. The editor saves into the
// user-dir gladiator package, so its bytes are restored afterwards and the
// campaign remounted (the smoke test's discipline). The negative twin is
// ctrl_s_with_nothing_dirty_reports_no_changes_and_saves_nothing.
TEST(LevelEditorInteractions, ctrl_s_with_level_and_campaign_dirty_saves_both_and_says_saved)
{
    namespace fs = std::filesystem;
    const fs::path archive = fs::path(get_user_path()) / "campaigns/gladiator.glad";
    std::string saved_title;
    EditorSaveSample sample;
    int result = 1;
    {
        og::test::ScopedPhysicalFileState glad_guard(archive);
        ASSERT_TRUE(glad_guard.ready());
        EditorDecorStateGuard state_guard;
        picker_testing_yes_or_no_queue_clear();
        level_editor_testing_prompt_queue_clear();
        result = run_editor_with_injector(editor_ctrl_s_both_dirty_injector,
                                          sample, "editor_ctrl_s_both");
        level_editor_testing_prompt_queue_clear();
        CampaignData reread("gladiator");
        if (reread.load())
            saved_title = reread.title;
        EXPECT_EQ(1, count_dialog_traces("timed_dialog_open Saved."))
            << "one Ctrl+S reports one save";
        EXPECT_EQ(0, count_dialog_traces("timed_dialog_open Failed to save"))
            << "neither save may fail";
        EXPECT_EQ(0, count_dialog_traces("timed_dialog_open No changes to save."));
    }
    (void)unmount_campaign_package_with_error("gladiator");
    (void)mount_campaign_package_with_error("gladiator");

    EXPECT_EQ(0, result);
    EXPECT_EQ(1, sample.levelchanged_before_save) << "control: the level was dirty";
    EXPECT_EQ(1, sample.campaignchanged_before_save)
        << "control: the campaign was dirty";
    EXPECT_EQ(0, sample.levelchanged_after_save)
        << "a successful level save clears the level's dirty flag";
    EXPECT_EQ(0, sample.campaignchanged_after_save)
        << "a successful campaign save clears the campaign's dirty flag";
    EXPECT_EQ(std::string(kSavedCampaignTitle), saved_title)
        << "the campaign save wrote the new title into the package";
}

namespace
{
struct EditorResizeSample
{
    bool ok = false;
    int w_before = -1, h_before = -1, w_after = -1, h_after = -1;
};

// Open Level > Details > Map size... with the REAL prompt (the blocking
// input_string_ex editor, observed through text_input_is_active()).
bool open_map_size_prompt(std::uint64_t entered_before)
{
    if (!(click_settled(kLevelX, kLevelY) &&
          click_settled(kLevelDetailsX, kLevelDetailsY)))
        return false;
    inject_click_game(kMapSizeX, kMapSizeY, 20);
    return wait_until(
        [entered_before]() {
            return level_editor_testing_prompt_real_entered_count() >
                       entered_before &&
                   og::input_native::text_input_is_active();
        },
        kEditorDrainCeilingMs);
}

bool answer_real_prompt(SDL_Keycode key, std::uint64_t entered_target)
{
    (void)entered_target;
    return push_checked_key_press_mod(key, SDL_KMOD_NONE);
}

bool close_resize_canceled_dialog(int expected_total)
{
    if (!wait_until(
            [expected_total]() {
                return count_dialog_traces("timed_dialog_open Resize canceled.") ==
                       expected_total;
            },
            10000u))
        return false;
    return push_checked_key_press_mod(SDLK_F12, SDL_KMOD_NONE) &&
           wait_until(
               [expected_total]() {
                   return count_dialog_traces(
                              "timed_dialog_closed Resize canceled.") ==
                          expected_total;
               },
               10000u);
}

// Escape at the WIDTH prompt cancels; then RETURN keeps the width and Escape
// at the HEIGHT prompt cancels. Both arms say "Resize canceled." and leave
// the grid alone.
int editor_resize_cancel_injector(void* opaque)
{
    og::runtime::ensure_thread_session();
    auto& sample = *static_cast<EditorResizeSample*>(opaque);
    bool ok = wait_for_trace_line("canvas", "editor_pin_classic",
                                  kEditorEntryCeilingMs);
    LevelRuntimeData* level = ok ? level_editor_testing_level() : nullptr;
    if (level != nullptr)
    {
        sample.w_before = level->world().grid.w;
        sample.h_before = level->world().grid.h;
    }
    // Width prompt: Escape.
    std::uint64_t entered = level_editor_testing_prompt_real_entered_count();
    if (ok)
        ok = open_map_size_prompt(entered) &&
             answer_real_prompt(SDLK_ESCAPE, entered + 1) &&
             close_resize_canceled_dialog(1);
    // Width prompt: RETURN keeps the width; height prompt: Escape.
    entered = level_editor_testing_prompt_real_entered_count();
    if (ok)
        ok = open_map_size_prompt(entered) &&
             answer_real_prompt(SDLK_RETURN, entered + 1) &&
             wait_until(
                 [entered]() {
                     return level_editor_testing_prompt_real_entered_count() >=
                                entered + 2 &&
                            og::input_native::text_input_is_active();
                 },
                 kEditorDrainCeilingMs) &&
             answer_real_prompt(SDLK_ESCAPE, entered + 2) &&
             close_resize_canceled_dialog(2);
    if (ok)
        ok = wait_for_drained_event_queue(kEditorDrainCeilingMs);
    if (level != nullptr)
    {
        sample.w_after = level->world().grid.w;
        sample.h_after = level->world().grid.h;
    }
    sample.ok = ok;
    og::runtime::current_session->myscreen_->world().end = 1;
    return ok ? 0 : 1;
}

struct ForceRealPromptGuard
{
    ForceRealPromptGuard() { level_editor_testing_prompt_force_real(true); }
    ~ForceRealPromptGuard() { level_editor_testing_prompt_force_real(false); }
};
} // namespace

TEST(LevelEditorInteractions, map_size_prompt_escape_cancels_the_resize_at_either_prompt)
{
    EditorDecorStateGuard state_guard;
    picker_testing_yes_or_no_queue_clear();
    level_editor_testing_prompt_queue_clear();
    EditorResizeSample sample;
    int result = 1;
    {
        ForceRealPromptGuard force_real;
        result = run_editor_with_injector(editor_resize_cancel_injector,
                                          sample, "editor_resize_cancel");
    }

    EXPECT_EQ(0, result);
    EXPECT_EQ(2, count_dialog_traces("timed_dialog_open Resize canceled."))
        << "Escape at the width prompt and at the height prompt each cancel";
    EXPECT_EQ(0, count_dialog_traces("timed_dialog_open Resized map"))
        << "a canceled resize never resizes";
    EXPECT_GT(sample.w_before, 0);
    EXPECT_EQ(sample.w_before, sample.w_after) << "the grid width is unchanged";
    EXPECT_EQ(sample.h_before, sample.h_after) << "the grid height is unchanged";
}
