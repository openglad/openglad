#include <openglad/resources/gparser.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/gameplay/treasure.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/input.h>
#include <openglad/interface/platform_bridge.h>
#include <openglad/legacy/base.h>
#include <openglad/interface/game_context.h>
#include <openglad/platform/game_session.h>
#include <openglad/platform/sai2x.h>
#include <openglad/interface/screen.h>
#include <openglad/platform/screen_lifecycle.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/render/view_layout.h>
#include <openglad/core/constants.h>
#include <openglad/core/terrain_types.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/sound_source.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/mission.h>
#include <openglad/resources/company.h>
#include <openglad/resources/save_data.h>

#include <gtest/gtest.h>
#include <SDL3/SDL.h>

#include "test_network_fixture.h"
#include "test_save_state_guard.h"

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#ifndef _WIN32
#include <unistd.h>
#endif

// myscreen is now a macro defined in base.h (via game_session.h)
short new_score_panel(screen* s, short do_it);
void picker_testing_yes_or_no_queue_clear();
void picker_testing_yes_or_no_queue_push(bool value);
void picker_quit();

namespace {

void clear_level_lists()
{
    og::runtime::current_session->myscreen_->world().delete_objects();
    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 0;
    og::runtime::current_session->myscreen_->world_.withdraw_requested = false;
    og::runtime::current_session->myscreen_->world_.withdraw_level = -1;
}

GameWorld& setup_tick_world(std::uint32_t seed)
{
    GameWorld& world = og::runtime::current_session->myscreen_->world();
    world.tick_count_ = 0;
    world.rng_.state_ = seed;
    world.reset_level_progress();
    world.level_done = 0;
    world.game_ended = false;
    world.next_level = -1;
    world.ending = 0;
    world.enemy_freeze = 0;
    world.end = 0;
    world.retry = false;
    world.control_hp = 0.0f;
    world.timer_wait = 6;
    world.withdraw_requested = false;
    world.withdraw_level = -1;
    return world;
}

walker* add_living(unsigned char team)
{
    walker* w = og::runtime::current_session->myscreen_->world().add_ob(Order::Living, FAMILY_SOLDIER);
    if (!w)
        return nullptr;
    w->set_team_num(team);
    w->set_real_team_num(255);
    w->set_dead(0);
    w->set_user(-1);
    w->setxy(100, 100);
    return w;
}

treasure* add_treasure(char family, short level)
{
    walker* w = og::runtime::current_session->myscreen_->world().add_fx_ob(Order::Treasure, family);
    if (!w)
        return nullptr;
    w->stats()->set_level(level);
    w->setxy(100, 100);
    return static_cast<treasure*>(w);
}

void set_world_tile(short world_x, short world_y, unsigned char tile)
{
    auto& level = og::runtime::current_session->myscreen_->level_runtime_data();
    const int gx = world_x / GRID_SIZE;
    const int gy = world_y / GRID_SIZE;
    if (gx < 0 || gy < 0 || gx >= level.world().grid.w || gy >= level.world().grid.h)
        return;
    level.world().grid.data[static_cast<std::size_t>(gx + level.world().grid.w * gy)] = tile;
}

og::runtime::GameSession::Config prompt_flow_session_config()
{
    og::runtime::GameSession::Config config;
    config.numviews = 1;
    config.allocate_screen = true;
    config.create_display = false;
    config.allocate_prefs = true;
    config.install_legacy_globals = false;
    return config;
}

std::filesystem::path prompt_flow_save_path(const char* filename)
{
    return std::filesystem::path(get_user_path()) / "save" / filename;
}

class ScopedPlatformBridgeState
{
public:
    ScopedPlatformBridgeState() : saved_(platform_bridge()) {}

    ~ScopedPlatformBridgeState()
    {
        set_platform_bridge(std::move(saved_));
    }

    ScopedPlatformBridgeState(const ScopedPlatformBridgeState&) = delete;
    ScopedPlatformBridgeState& operator=(
        const ScopedPlatformBridgeState&) = delete;

private:
    PlatformBridge saved_;
};

// The per-seat dispatch probes split the shared display into extra views.
// Restore the count from a destructor: an ASSERT that fires mid-probe would
// otherwise hand every later test in this binary a two-view screen.
class ScopedViewCount
{
public:
    explicit ScopedViewCount(screen& game, short views)
        : game_(game), saved_(game.numviews)
    {
        game_.ready_for_battle(views);
    }

    ~ScopedViewCount()
    {
        game_.ready_for_battle(saved_);
    }

    ScopedViewCount(const ScopedViewCount&) = delete;
    ScopedViewCount& operator=(const ScopedViewCount&) = delete;

private:
    screen& game_;
    short saved_;
};

struct PhysicalFileImage
{
    bool exists = false;
    std::string bytes;
};

PhysicalFileImage read_physical_file_image(
    const std::filesystem::path& path)
{
    std::error_code error;
    const bool exists = std::filesystem::exists(path, error);
    EXPECT_FALSE(error) << "failed to inspect " << path << ": "
                        << error.message();
    if (error || !exists)
        return {};

    std::ifstream input(path, std::ios::binary);
    EXPECT_TRUE(input.is_open()) << "failed to open " << path;
    return {
        .exists = true,
        .bytes = std::string(std::istreambuf_iterator<char>(input), {}),
    };
}

bool replace_physical_file(
    const std::filesystem::path& path,
    const std::optional<std::string>& bytes)
{
    std::error_code error;
    std::filesystem::remove(path, error);
    if (error)
        return false;
    if (!bytes.has_value())
        return true;

    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes->data(),
                 static_cast<std::streamsize>(bytes->size()));
    return output.good();
}

void expect_physical_file_image(
    const std::filesystem::path& path,
    const PhysicalFileImage& expected)
{
    const PhysicalFileImage actual = read_physical_file_image(path);
    EXPECT_EQ(expected.exists, actual.exists)
        << "test changed whether " << path << " exists";
    EXPECT_EQ(expected.bytes, actual.bytes)
        << "test did not restore " << path << " byte-for-byte";
}

struct AmbientPromptFlowState
{
    og::runtime::SessionState* session = nullptr;
    og::runtime::GameSession* game_session = nullptr;
    GameplayContext* game = nullptr;
    screen* game_screen = nullptr;
    bool networked = false;
    bool gameplay_active = false;
    std::string campaign;
    short save_level = 0;
    short world_level = 0;
    char world_end = 0;
    bool withdraw_requested = false;
    short withdraw_level = -1;
};

AmbientPromptFlowState capture_ambient_prompt_flow_state()
{
    AmbientPromptFlowState state;
    state.session = og::runtime::current_session;
    state.game_session = og::runtime::current_game_session;
    state.game = current_game;
    if (state.session == nullptr)
        return state;

    state.game_screen = state.session->myscreen_;
    state.networked = state.session->networked_session_;
    state.gameplay_active = state.session->gameplay_active_;
    if (state.game_screen != nullptr)
    {
        state.campaign = state.game_screen->save_data.current_campaign;
        state.save_level = state.game_screen->save_data.scen_num;
        state.world_level = state.game_screen->world().current_scenario;
        state.world_end = state.game_screen->world().end;
        state.withdraw_requested =
            state.game_screen->world().withdraw_requested;
        state.withdraw_level = state.game_screen->world().withdraw_level;
    }
    return state;
}

void expect_ambient_prompt_flow_state(
    const AmbientPromptFlowState& expected)
{
    ASSERT_EQ(expected.session, og::runtime::current_session);
    EXPECT_EQ(expected.game_session, og::runtime::current_game_session);
    EXPECT_EQ(expected.game, current_game);
    if (expected.session == nullptr)
        return;

    EXPECT_EQ(expected.game_screen, expected.session->myscreen_);
    EXPECT_EQ(expected.networked, expected.session->networked_session_);
    EXPECT_EQ(expected.gameplay_active, expected.session->gameplay_active_);
    if (expected.game_screen != nullptr)
    {
        EXPECT_EQ(expected.campaign,
                  expected.game_screen->save_data.current_campaign);
        EXPECT_EQ(expected.save_level,
                  expected.game_screen->save_data.scen_num);
        EXPECT_EQ(expected.world_level,
                  expected.game_screen->world().current_scenario);
        EXPECT_EQ(expected.world_end, expected.game_screen->world().end);
        EXPECT_EQ(expected.withdraw_requested,
                  expected.game_screen->world().withdraw_requested);
        EXPECT_EQ(expected.withdraw_level,
                  expected.game_screen->world().withdraw_level);
    }
}

class PromptFlowTestSession
{
public:
    PromptFlowTestSession()
        : save0_restore_(prompt_flow_save_path("save0.gtl"))
        , save0_staging_restore_(
              prompt_flow_save_path("save0.tmp.gtl"))
        , active_company_("save0")
        , session_(prompt_flow_session_config())
        , scope_(session_.activate())
    {
    }

    ~PromptFlowTestSession()
    {
        picker_testing_yes_or_no_queue_clear();
    }

    PromptFlowTestSession(const PromptFlowTestSession&) = delete;
    PromptFlowTestSession& operator=(const PromptFlowTestSession&) = delete;

    [[nodiscard]] bool ready() const noexcept
    {
        return save0_restore_.ready() &&
               save0_staging_restore_.ready() &&
               active_company_.applied();
    }

    [[nodiscard]] const std::error_code& save0_error() const noexcept
    {
        return save0_restore_.error();
    }

    [[nodiscard]] const std::error_code& staging_error() const noexcept
    {
        return save0_staging_restore_.error();
    }

    [[nodiscard]] screen* game_screen() const noexcept
    {
        return session_.screen_ptr();
    }

private:
    // Destruction runs in reverse: leave the isolated session, destroy it,
    // restore the active company, restore both physical files, then restore
    // the process-wide campaign mount.
    og::test::ScopedCampaignMountState campaign_mount_restore_;
    og::test::ScopedPhysicalFileState save0_restore_;
    og::test::ScopedPhysicalFileState save0_staging_restore_;
    og::data::ScopedActiveCompany active_company_;
    ScopedPlatformBridgeState platform_bridge_restore_;
    og::runtime::GameSession session_;
    og::runtime::GameSession::SessionScope scope_;
};

} // namespace

TEST(RuntimeCoveragePaths, input_bridge_window_and_key_paths)
{
    const float saved_window_w = og::runtime::current_session->window_w_;
    const float saved_window_h = og::runtime::current_session->window_h_;
    const float saved_overscan = og::runtime::current_session->overscan_percentage_;
    const bool saved_continue = og::runtime::current_session->input_continue_;
    const short saved_key_press_event = og::runtime::current_session->key_press_event_;
    const int saved_raw_key = og::runtime::current_session->raw_key_;
    const bool saved_gameplay_active = og::runtime::current_session->gameplay_active_;
    int saved_physical_w = 0;
    int saved_physical_h = 0;
    SDL_GetWindowSize(E_Screen->window, &saved_physical_w, &saved_physical_h);

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    const short saved_scen_num = s->save_data.scen_num;
    const short saved_allied_mode = s->save_data.allied_mode;
    const std::uint32_t saved_score0 = s->save_data.m_score[0];
    const std::string saved_campaign = s->save_data.current_campaign;
    const auto saved_completed_levels = s->save_data.completed_levels;

    SDL_Event e{};

    s->save_data.current_campaign = "gladiator";
    s->save_data.completed_levels[s->save_data.current_campaign].clear();
    s->save_data.scen_num = 2;
    s->save_data.allied_mode = 0;
    s->save_data.m_score[0] = 11;

    s->world_.current_scenario = 9;
    s->world_.allied_mode = 3;
    s->world_.m_score[0] = 42;
    s->world_.completed_levels = {3, 5};

    // In picker/menu flows, SaveData is authoritative: window autosave must
    // persist SaveData directly and not overwrite it from stale GameWorld.
    og::runtime::current_session->gameplay_active_ = false;

    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);
    ASSERT_EQ(2, static_cast<int>(s->save_data.scen_num)) << "minimize autosave should preserve menu scen_num when gameplay is inactive";
    ASSERT_EQ(0, static_cast<int>(s->save_data.allied_mode)) << "minimize autosave should preserve menu allied_mode when gameplay is inactive";
    ASSERT_EQ(11, static_cast<int>(s->save_data.m_score[0])) << "minimize autosave should preserve menu score when gameplay is inactive";
    ASSERT_TRUE(s->save_data.completed_levels[s->save_data.current_campaign].empty()) << "minimize autosave should preserve menu completed levels when gameplay is inactive";

    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    handle_window_event(e);
    ASSERT_EQ(2, static_cast<int>(s->save_data.scen_num)) << "close autosave should preserve menu scen_num when gameplay is inactive";
    ASSERT_EQ(0, static_cast<int>(s->save_data.allied_mode)) << "close autosave should preserve menu allied_mode when gameplay is inactive";
    ASSERT_EQ(11, static_cast<int>(s->save_data.m_score[0])) << "close autosave should preserve menu score when gameplay is inactive";
    ASSERT_TRUE(s->save_data.completed_levels[s->save_data.current_campaign].empty()) << "close autosave should preserve menu completed levels when gameplay is inactive";

    // During active gameplay, GameWorld is authoritative and autosave must sync
    // world-backed progress into SaveData before writing.
    og::runtime::current_session->gameplay_active_ = true;
    s->world_.current_scenario = 12;
    s->world_.allied_mode = 1;
    s->world_.m_score[0] = 77;
    s->world_.completed_levels = {1, 2, 4};

    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);
    ASSERT_EQ(12, static_cast<int>(s->save_data.scen_num)) << "minimize autosave should sync scen_num from world during gameplay";
    ASSERT_EQ(1, static_cast<int>(s->save_data.allied_mode)) << "minimize autosave should sync allied_mode from world during gameplay";
    ASSERT_EQ(77, static_cast<int>(s->save_data.m_score[0])) << "minimize autosave should sync score from world during gameplay";
    ASSERT_TRUE(s->save_data.completed_levels[s->save_data.current_campaign] == s->world_.completed_levels) << "minimize autosave should sync completed levels from world during gameplay";

    s->world_.current_scenario = 14;
    s->world_.allied_mode = 2;
    s->world_.m_score[0] = 99;
    s->world_.completed_levels = {2, 6};
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    handle_window_event(e);
    ASSERT_EQ(14, static_cast<int>(s->save_data.scen_num)) << "close autosave should sync scen_num from world during gameplay";
    ASSERT_EQ(2, static_cast<int>(s->save_data.allied_mode)) << "close autosave should sync allied_mode from world during gameplay";
    ASSERT_EQ(99, static_cast<int>(s->save_data.m_score[0])) << "close autosave should sync score from world during gameplay";
    ASSERT_TRUE(s->save_data.completed_levels[s->save_data.current_campaign] == s->world_.completed_levels) << "close autosave should sync completed levels from world during gameplay";

    e.type = SDL_EVENT_WINDOW_RESTORED;
    handle_window_event(e);

    og::runtime::current_session->overscan_percentage_ = -1.0f;
    ASSERT_TRUE(SDL_SetWindowSize(E_Screen->window, 1280, 720));
    ASSERT_TRUE(SDL_SyncWindow(E_Screen->window));
    e.type = SDL_EVENT_WINDOW_RESIZED;
    e.window.data1 = 1280;
    e.window.data2 = 720;
    handle_window_event(e);
    ASSERT_EQ(1280, static_cast<int>(og::runtime::current_session->window_w_)) << "resize should update window_w";
    ASSERT_EQ(720, static_cast<int>(og::runtime::current_session->window_h_)) << "resize should update window_h";
    ASSERT_TRUE(og::runtime::current_session->overscan_percentage_ == 0.0f) << "resize path should clamp overscan";

    SDL_Event key{};
    key.type = SDL_EVENT_KEY_DOWN;
    key.key.key = SDLK_F10;
    key.key.mod = 0;
    handle_key_event(key);

    cfg.apply_setting("graphics", "overscan_percentage", "25");
    cfg.apply_setting("graphics", "width", "1110");
    cfg.apply_setting("graphics", "height", "700");
    cfg.apply_setting("graphics", "zoom", "0.5");
    cfg.apply_setting("graphics", "smoothing", "sai");
    s->apply_display_settings_from_cfg();
    const og::WorldCanvasDims zoomed_canvas = og::compute_zoom_canvas_dims(
        static_cast<int>(og::runtime::current_session->window_w_),
        static_cast<int>(og::runtime::current_session->window_h_), 5);
    ASSERT_EQ(zoomed_canvas.w, s->world_canvas_w());
    ASSERT_EQ(zoomed_canvas.h, s->world_canvas_h());
    og::runtime::current_session->overscan_percentage_ = 0.0f;
    key.type = SDL_EVENT_KEY_DOWN;
    key.key.key = SDLK_F12;
    key.key.mod = SDL_KMOD_CTRL;
    handle_key_event(key);
    ASSERT_TRUE(og::runtime::current_session->overscan_percentage_ >= 0.0f && og::runtime::current_session->overscan_percentage_ <= 0.25f) << "F12+Ctrl should reload and clamp overscan";
    ASSERT_EQ("1.0", cfg.get_setting("graphics", "zoom"));
    ASSERT_EQ("off", cfg.get_setting("graphics", "smoothing"));
    ASSERT_EQ("640", cfg.get_setting("graphics", "width"));
    ASSERT_EQ("400", cfg.get_setting("graphics", "height"));
    const og::WorldCanvasDims restored_canvas = og::compute_zoom_canvas_dims(
        static_cast<int>(og::runtime::current_session->window_w_),
        static_cast<int>(og::runtime::current_session->window_h_),
        og::kZoomStepsMax);
    ASSERT_EQ(restored_canvas.w, s->world_canvas_w())
        << "F12+Ctrl should live-apply zoom 1.0 to the real window";
    ASSERT_EQ(restored_canvas.h, s->world_canvas_h());

    og::runtime::current_session->input_continue_ = false;
    og::runtime::current_session->key_press_event_ = 0;
    key.type = SDL_EVENT_KEY_DOWN;
    key.key.key = SDLK_ESCAPE;
    key.key.mod = 0;
    handle_key_event(key);
    ASSERT_TRUE(og::runtime::current_session->input_continue_) << "escape keydown should set continue";
    ASSERT_EQ(1, static_cast<int>(og::runtime::current_session->key_press_event_)) << "keydown should set key_press_event";
    ASSERT_EQ(static_cast<int>(SDLK_ESCAPE), og::runtime::current_session->raw_key_) << "keydown should update raw_key";

    key.type = SDL_EVENT_KEY_UP;
    key.key.key = SDLK_ESCAPE;
    handle_key_event(key);

    (void)SDL_SetWindowSize(E_Screen->window,
                            saved_physical_w, saved_physical_h);
    (void)SDL_SyncWindow(E_Screen->window);
    og::runtime::current_session->window_w_ = saved_window_w;
    og::runtime::current_session->window_h_ = saved_window_h;
    og::runtime::current_session->overscan_percentage_ = saved_overscan;
    og::runtime::current_session->input_continue_ = saved_continue;
    og::runtime::current_session->key_press_event_ = saved_key_press_event;
    og::runtime::current_session->raw_key_ = saved_raw_key;
    og::runtime::current_session->gameplay_active_ = saved_gameplay_active;
    s->save_data.scen_num = saved_scen_num;
    s->save_data.allied_mode = saved_allied_mode;
    s->save_data.m_score[0] = saved_score0;
    s->save_data.current_campaign = saved_campaign;
    s->save_data.completed_levels = saved_completed_levels;
    s->sync_world_from_save_data();
    update_overscan_setting();
}


TEST(RuntimeCoveragePaths, screen_lifecycle_session_owner_paths)
{
    picker_quit();
    ASSERT_TRUE(global_session_owner() == nullptr)
        << "picker_quit should release picker resources and clear the screen owner";

    screen* recreated = create_global_screen(1);
    ASSERT_TRUE(recreated != nullptr) << "create_global_screen should recreate session";
    ASSERT_TRUE(global_session_owner() != nullptr) << "session owner should exist after create";

    destroy_global_session();
    ASSERT_TRUE(global_session_owner() == nullptr) << "destroy_global_session should clear owner";

    // Restore expected global screen for subsequent tests.
    ASSERT_TRUE(create_global_screen(1) != nullptr) << "recreate global screen for remaining tests";
}


TEST(RuntimeCoveragePaths, game_session_auto_wires_level_data_sim_context)
{
    screen* baseline_screen = og::runtime::current_session->myscreen_;

    {
        og::runtime::GameSession::Config session_cfg;
        session_cfg.create_display = false;

        og::runtime::GameSession session(session_cfg);
        screen* session_screen = session.screen_ptr();
        ASSERT_TRUE(session_screen != nullptr) << "session should allocate a screen";
        ASSERT_TRUE(current_game == &session.game_) << "session should install current_game";
        ASSERT_TRUE(session.game_.world == &session_screen->world_) << "session gameplay world should match screen world";
        ASSERT_TRUE(session.game_.save == &session_screen->save_data) << "session gameplay save should match screen save";
        ASSERT_TRUE(session.game_.sim_events == session.ctx_.sim_events.get()) << "session gameplay events should match session context";

        walker* spawned = session_screen->world().add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_TRUE(spawned != nullptr) << "spawned entity should exist";
    }

    ASSERT_TRUE(og::runtime::current_session->myscreen_ == baseline_screen) << "session teardown should restore previous screen";
}


TEST(RuntimeCoveragePaths, game_session_subsession_construction_keeps_host_context)
{
    screen* host_screen = og::runtime::current_session->myscreen_;
    options* host_prefs = og::runtime::current_session->theprefs_;
    ASSERT_TRUE(host_screen != nullptr) << "host session should have an active screen";
    ASSERT_TRUE(host_prefs != nullptr) << "host session should have active prefs";
    if (!host_screen || !host_prefs)
        return;

    viewscreen* host_view0 = host_screen->viewob[0].get();
    ASSERT_TRUE(host_view0 != nullptr) << "host session should have view 0";
    if (!host_view0)
        return;

    {
        og::runtime::GameSession::Config sub_cfg;
        sub_cfg.create_display = false;
        sub_cfg.install_legacy_globals = false;
        og::runtime::GameSession sub_session(sub_cfg);

        screen* sub_screen = sub_session.screen_ptr();
        ASSERT_TRUE(sub_screen != nullptr) << "sub-session should allocate a screen";
        ASSERT_TRUE(sub_screen != host_screen) << "sub-session screen should not alias host";
        ASSERT_TRUE(sub_screen->viewob[0] != nullptr) << "sub-session should initialize view 0";
        ASSERT_TRUE(sub_screen->viewob[0].get() != host_view0) << "sub-session view should not alias the host's";

        ASSERT_TRUE(og::runtime::current_session->myscreen_ == host_screen) << "sub-session construction must not overwrite host myscreen";
        ASSERT_TRUE(og::runtime::current_session->theprefs_ == host_prefs) << "sub-session construction must not overwrite host prefs";
    }

    ASSERT_TRUE(og::runtime::current_session->myscreen_ == host_screen) << "host myscreen should remain active after sub-session teardown";
    ASSERT_TRUE(og::runtime::current_session->theprefs_ == host_prefs) << "host prefs should remain active after sub-session teardown";
}


TEST(RuntimeCoveragePaths, treasure_core_methods_and_teleport_target_search)
{
    clear_level_lists();

    treasure standalone;
    ASSERT_TRUE(standalone.act()) << "treasure::act should return true";
    standalone.set_direct_frame(7);
    ASSERT_EQ(7, standalone.frame()) << "set_direct_frame should update frame";
    walker eater_default;
    ASSERT_TRUE(standalone.eat_me(&eater_default)) << "eat_me should safely return true without descriptor";

    treasure* tele_a = add_treasure(FAMILY_TELEPORTER, 3);
    treasure* tele_b = add_treasure(FAMILY_TELEPORTER, 3);
    ASSERT_TRUE(tele_a->find_teleport_target() == tele_b) << "teleporter should find next live matching target";

    tele_b->set_dead(1);
    treasure* tele_c = add_treasure(FAMILY_TELEPORTER, 3);
    ASSERT_TRUE(tele_a->find_teleport_target() == tele_c) << "teleporter should skip dead targets";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_exit_and_teleporter_navigation_paths)
{
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    og::runtime::current_session->myscreen_->save_data.scen_num = 1;
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->sync_world_from_save_data();
    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 1;
    treasure* exit_fx = add_treasure(FAMILY_EXIT, 2);
    walker* controller = add_living(0);
    controller->set_act_type(ACT_CONTROL);
    controller->set_skip_exit(0);
    controller->set_in_act(false);

    ASSERT_TRUE(exit_fx->eat_me(controller)) << "exit eater path should return true";
    ASSERT_EQ(10, static_cast<int>(controller->skip_exit())) << "exit path should set skip_exit debounce";
    bool saw_request_confirmation = false;
    bool saw_withdraw_request = false;
    for (const auto& ev : sim_events.events())
    {
        if (ev.kind == og::sim::EventKind::RequestExitConfirmation &&
            static_cast<short>(ev.a) == 2 && ev.b == 0)
        {
            saw_request_confirmation = true;
        }
        if (ev.kind == og::sim::EventKind::WithdrawToLevel)
            saw_withdraw_request = true;
    }
    ASSERT_TRUE(saw_request_confirmation) << "exit should emit RequestExitConfirmation event";
    ASSERT_TRUE(!saw_withdraw_request) << "normal exit should not emit WithdrawToLevel";

    // Teleporter: near target path sets skip_exit and centers on destination.
    clear_level_lists();
    sim_events.clear();
    treasure* tele_1 = add_treasure(FAMILY_TELEPORTER, 4);
    treasure* tele_2 = add_treasure(FAMILY_TELEPORTER, 4);
    tele_1->setxy(100, 100);
    tele_2->setxy(130, 100);
    walker* mover = add_living(0);
    mover->setxy(103, 100);
    mover->set_skip_exit(0);
    tele_1->eat_me(mover);
    ASSERT_TRUE(mover->skip_exit() >= 20) << "teleport should increase skip_exit cooldown";
    ASSERT_TRUE(tele_1->leader() == tele_2) << "teleport should select the linked target";

    // Teleporter close-range debounce path.
    mover->setxy(100, 100);
    mover->set_skip_exit(1);
    tele_1->eat_me(mover);
    ASSERT_EQ(8, static_cast<int>(mover->skip_exit())) << "close + skip_exit path should set skip_exit=8";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_navigation_early_returns_and_withdraw_decline)
{
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    // Exit early return: eater currently in act.
    treasure* exit_fx = add_treasure(FAMILY_EXIT, 3);
    walker* eater = add_living(0);
    ASSERT_TRUE(exit_fx != nullptr && eater != nullptr) << "exit/eater created";
    if (!(exit_fx && eater))
        return;
    eater->set_act_type(ACT_CONTROL);
    eater->set_skip_exit(0);
    eater->set_in_act(true);
    ASSERT_TRUE(exit_fx->eat_me(eater)) << "in_act early return should succeed";
    ASSERT_EQ(0, static_cast<int>(eater->skip_exit())) << "in_act path should not update skip_exit";

    // Exit early return: not ACT_CONTROL.
    eater->set_in_act(false);
    eater->set_act_type(0);
    ASSERT_TRUE(exit_fx->eat_me(eater)) << "non-control early return should succeed";
    ASSERT_EQ(0, static_cast<int>(eater->skip_exit())) << "non-control path should not update skip_exit";

    // Withdraw branch with decline: level is completed, current isn't, enemies still present.
    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 5;
    og::runtime::current_session->myscreen_->save_data.add_level_completed(og::runtime::current_session->myscreen_->save_data.current_campaign, 3);
    og::runtime::current_session->myscreen_->sync_world_from_save_data();
    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 0; // enemies still present
    eater->set_act_type(ACT_CONTROL);
    eater->set_skip_exit(0);
    exit_fx->stats()->set_level(3);
    sim_events.clear();
    ASSERT_TRUE(exit_fx->eat_me(eater)) << "withdraw decline path should return true";
    ASSERT_EQ(10, static_cast<int>(eater->skip_exit())) << "withdraw prompt path should set skip_exit debounce";
    ASSERT_TRUE(og::runtime::current_session->myscreen_->world_.withdraw_requested) << "withdraw branch should set world.withdraw_requested";
    bool saw_withdraw_prompt = false;
    bool saw_withdraw_event = false;
    for (const auto& ev : sim_events.events())
    {
        if (ev.kind == og::sim::EventKind::RequestExitConfirmation && ev.b == 1)
            saw_withdraw_prompt = true;
        if (ev.kind == og::sim::EventKind::WithdrawToLevel &&
            static_cast<short>(ev.a) == 3)
            saw_withdraw_event = true;
    }
    ASSERT_TRUE(saw_withdraw_prompt) << "withdraw branch should emit withdraw confirmation request";
    ASSERT_TRUE(saw_withdraw_event) << "withdraw branch should emit WithdrawToLevel event";

    // Teleporter early returns: skip_exit > 1 and distance too far.
    clear_level_lists();
    treasure* tele = add_treasure(FAMILY_TELEPORTER, 9);
    walker* mover = add_living(0);
    ASSERT_TRUE(tele != nullptr && mover != nullptr) << "teleporter/mover created";
    if (!(tele && mover))
        return;

    tele->setxy(200, 200);
    mover->setxy(200, 200);
    mover->set_skip_exit(5);
    ASSERT_TRUE(tele->eat_me(mover)) << "teleporter skip_exit guard should return true";
    ASSERT_EQ(5, static_cast<int>(mover->skip_exit())) << "skip_exit guard should not alter cooldown";

    mover->set_skip_exit(0);
    mover->setxy(400, 400);
    ASSERT_TRUE(tele->eat_me(mover)) << "teleporter far-distance guard should return true";
    ASSERT_EQ(0, static_cast<int>(mover->skip_exit())) << "far-distance path should not alter cooldown";

    // No target teleporter available.
    mover->setxy(200, 200);
    ASSERT_TRUE(tele->eat_me(mover)) << "teleporter without target should return true";
    ASSERT_TRUE(mover->skip_exit() >= 20) << "no-target path still applies cooldown increment";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_batch3_find_target_wraparound_and_no_match)
{
    clear_level_lists();

    treasure* tele_a = add_treasure(FAMILY_TELEPORTER, 7);
    treasure* tele_b = add_treasure(FAMILY_TELEPORTER, 8);
    treasure* tele_c = add_treasure(FAMILY_TELEPORTER, 7);
    ASSERT_TRUE(tele_a && tele_b && tele_c) << "teleporters created";
    if (!(tele_a && tele_b && tele_c))
        return;

    tele_b->set_dead(1);
    ASSERT_TRUE(tele_c->find_teleport_target() == tele_a) << "teleporter should wrap to earlier matching target when no later target matches";

    tele_a->set_dead(1);
    ASSERT_TRUE(tele_c->find_teleport_target() == nullptr) << "teleporter should return nullptr when no live matching target exists";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_batch3_teleporter_leader_and_blocked_destination)
{
    clear_level_lists();
    og::runtime::current_session->myscreen_->world().create_new_grid();

    treasure* tele_src = add_treasure(FAMILY_TELEPORTER, 4);
    treasure* tele_dst = add_treasure(FAMILY_TELEPORTER, 4);
    walker* mover = add_living(0);
    ASSERT_TRUE(tele_src && tele_dst && mover) << "teleporter source/destination and mover created";
    if (!(tele_src && tele_dst && mover))
        return;

    tele_src->setxy(100, 100);
    tele_dst->setxy(160, 160);
    tele_src->set_leader(tele_dst); // Force the "use leader" branch.
    mover->setxy(100, 100);
    mover->set_skip_exit(0);

    // Make destination impassable so teleporter recenters mover back to source.
    set_world_tile(160, 160, PIX_H_WALL1);

    ASSERT_TRUE(tele_src->eat_me(mover)) << "teleporter eat should still return true when destination blocked";
    ASSERT_EQ(100, (int)mover->xpos()) << "blocked destination should recenter mover to source X";
    ASSERT_EQ(100, (int)mover->ypos()) << "blocked destination should recenter mover to source Y";
    ASSERT_TRUE(tele_src->leader() == tele_dst) << "leader-based destination should remain set";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_batch3_exit_withdraw_accept_path)
{
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 8; // Current level is not marked complete.
    og::runtime::current_session->myscreen_->save_data.add_level_completed(og::runtime::current_session->myscreen_->save_data.current_campaign, 5);
    (void)og::runtime::current_session->myscreen_->save_data.save("save0");
    og::runtime::current_session->myscreen_->sync_world_from_save_data();

    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 0; // enemies still present -> guys_here != 0

    treasure* exit_fx = add_treasure(FAMILY_EXIT, 5);
    walker* eater = add_living(0);
    walker* ally = add_living(0);
    ASSERT_TRUE(exit_fx && eater && ally) << "exit/eater/ally created";
    if (!(exit_fx && eater && ally))
        return;

    eater->set_act_type(ACT_CONTROL);
    eater->set_in_act(false);
    eater->set_skip_exit(0);

    ASSERT_TRUE(exit_fx->eat_me(eater)) << "withdraw accept path should return true";
    ASSERT_TRUE(og::runtime::current_session->myscreen_->world_.withdraw_requested) << "withdraw path should mark withdraw_requested for tick short-circuit";
    bool saw_withdraw_event = false;
    bool saw_prompt_event = false;
    for (const auto& ev : sim_events.events())
    {
        if (ev.kind == og::sim::EventKind::WithdrawToLevel &&
            static_cast<short>(ev.a) == 5)
        {
            saw_withdraw_event = true;
        }
        if (ev.kind == og::sim::EventKind::RequestExitConfirmation &&
            static_cast<short>(ev.a) == 5 && ev.b == 1)
        {
            saw_prompt_event = true;
        }
    }
    ASSERT_TRUE(saw_withdraw_event) << "withdraw accept path should emit WithdrawToLevel";
    ASSERT_TRUE(saw_prompt_event) << "withdraw accept path should emit withdraw prompt request";

    ASSERT_EQ(8, (int)og::runtime::current_session->myscreen_->save_data.scen_num) << "withdraw transition should be deferred to runtime prompt handling";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, screen_withdraw_aborts_when_autosave_load_fails)
{
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    s->save_data.reset();
    s->save_data.current_campaign = "missing-campaign";
    s->save_data.scen_num = 7;
    ASSERT_TRUE(s->save_data.save("save0")) << "fixture save with missing campaign should write";
    s->sync_world_from_save_data();

    walker* ally = add_living(0);
    walker* foe = add_living(1);
    ASSERT_TRUE(ally && foe) << "ally/foe should exist so the level does not auto-end";
    if (!(ally && foe))
        return;

    picker_testing_yes_or_no_queue_clear();
    picker_testing_yes_or_no_queue_push(true);

    sim_events.push_with_text(og::sim::EventKind::RequestExitConfirmation,
                              "Withdraw to Level 4?", 4, 1);
    sim_events.push(og::sim::EventKind::WithdrawToLevel, 4, 0);

    og::sim::test::NetworkTestConfig config;
    config.level_id = 1;
    config.tick_count = 1;
    og::sim::test::NetworkTestFixture fixture(config);
    fixture.run();

    bool saw_game_flow_batch = false;
    bool dispatch_result = false;
    const auto dispatch_batch = &screen::dispatch_sim_event_batch;
    fixture.client(0).set_game_flow_event_batch_callback(
        [&dispatch_batch, &saw_game_flow_batch, &dispatch_result, s](
            const og::sim::SimEventBatch& batch) {
            saw_game_flow_batch = true;
            dispatch_result = (s->*dispatch_batch)(batch);
        });

    const og::sim::SimEventBatch batch = og::sim::drain_sim_events(sim_events);
    fixture.with_server_context([&] {
        fixture.server().forward_event_batch(batch);
    });
    fixture.poll_client_messages(0);

    ASSERT_TRUE(saw_game_flow_batch)
        << "network fixture should deliver the withdraw batch";
    ASSERT_TRUE(dispatch_result)
        << "dispatch should continue after failed withdraw load";
    ASSERT_EQ(7, static_cast<int>(s->save_data.scen_num)) << "failed withdraw load should not change scen_num";
    ASSERT_EQ(7, static_cast<int>(s->world_.current_scenario)) << "failed withdraw load should keep world scenario unchanged";
    ASSERT_EQ(static_cast<int>(SaveDataIoError::CampaignLoadFailed), static_cast<int>(s->save_data.last_io_error())) << "withdraw load failure should be surfaced as campaign load failure";
    ASSERT_TRUE(!s->world_.withdraw_requested) << "failed withdraw load should clear world.withdraw_requested";
    ASSERT_EQ(-1, static_cast<int>(s->world_.withdraw_level)) << "failed withdraw load should clear world.withdraw_level";

    picker_testing_yes_or_no_queue_clear();
    clear_level_lists();

    // Restore a valid baseline save for subsequent tests.
    s->save_data.reset();
    s->sync_world_from_save_data();
    ASSERT_TRUE(s->save_data.save("save0")) << "cleanup save0 should succeed";
}

TEST(RuntimeCoveragePaths, screen_tick_world_splits_cosmetic_and_game_flow_batches)
{
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr)
        << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    GameWorld& world = setup_tick_world(4242);
    walker* ally = add_living(0);
    walker* foe = add_living(1);
    ASSERT_TRUE(ally && foe) << "living fixtures should exist";
    if (!(ally && foe))
        return;

    sim_events.push_sound(7);
    sim_events.push_notification("Tick cosmetic", 3);
    sim_events.push(og::sim::EventKind::SetPalette, 1, 0);
    sim_events.push(og::sim::EventKind::RequestRedraw);
    sim_events.push(og::sim::EventKind::ScoreChange, 2, 125);
    sim_events.push_with_text(og::sim::EventKind::RequestExitConfirmation,
                              "Exit to Level 4?", 4, 0);

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    const auto [cosmetic_batch, game_flow_batch] = s->tick_world();

    ASSERT_TRUE(sim_events.empty()) << "tick_world should drain the sim event log";
    ASSERT_EQ(world.tick_count_, cosmetic_batch.sequence)
        << "cosmetic batch sequence should match the producing tick";
    ASSERT_EQ(world.tick_count_, game_flow_batch.sequence)
        << "game flow batch sequence should match the producing tick";

    ASSERT_EQ(4u, cosmetic_batch.events.size())
        << "cosmetic batch should contain only non-game-flow events";
    ASSERT_EQ(2u, game_flow_batch.events.size())
        << "game flow batch should contain the score and exit events";

    ASSERT_TRUE(cosmetic_batch.events[0].kind == og::sim::EventKind::PlaySound);
    ASSERT_TRUE(cosmetic_batch.events[1].kind == og::sim::EventKind::Notification);
    ASSERT_TRUE(cosmetic_batch.events[2].kind == og::sim::EventKind::SetPalette);
    ASSERT_TRUE(cosmetic_batch.events[3].kind == og::sim::EventKind::RequestRedraw);

    ASSERT_TRUE(game_flow_batch.events[0].kind == og::sim::EventKind::ScoreChange);
    ASSERT_TRUE(game_flow_batch.events[1].kind ==
                og::sim::EventKind::RequestExitConfirmation);

    clear_level_lists();
}

TEST(RuntimeCoveragePaths, screen_dispatch_cosmetic_events_updates_view_state)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    s->redrawme = 0;
    s->world_.current_palette_id = 0;
    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();

    og::sim::SimEventBatch batch;
    og::sim::Event notification_event;
    notification_event.kind = og::sim::EventKind::Notification;
    notification_event.a = 9;
    notification_event.text = "Cosmetic dispatch";
    batch.events.push_back(notification_event);

    og::sim::Event palette_event;
    palette_event.kind = og::sim::EventKind::SetPalette;
    palette_event.a = 1;
    batch.events.push_back(palette_event);

    og::sim::Event redraw_event;
    redraw_event.kind = og::sim::EventKind::RequestRedraw;
    batch.events.push_back(redraw_event);

    s->dispatch_cosmetic_events(batch);

    ASSERT_EQ(1, static_cast<int>(s->redrawme))
        << "cosmetic redraw event should mark the screen dirty";
    ASSERT_EQ(1, static_cast<int>(s->world_.current_palette_id))
        << "palette event should switch to the freeze palette id";
    ASSERT_EQ(std::string("Cosmetic dispatch"), s->viewob[0]->textlist[0])
        << "notification event should reach the active view";
    ASSERT_EQ(9, static_cast<int>(s->viewob[0]->textcycles[0]))
        << "notification duration should be preserved";

    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();
}

// #230: a Notification carrying target_player reaches only the view bound to
// that GLOBAL player index. Broadcasts (-1) still reach every view, and a
// spectator view (no seat, index -1) sees broadcasts only.
TEST(RuntimeCoveragePaths, screen_dispatch_filters_targeted_notifications_per_seat)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    ScopedViewCount two_views(*s, 2);
    ASSERT_TRUE(s->viewob[0] != nullptr && s->viewob[1] != nullptr)
        << "two views should exist for the per-seat dispatch test";

    // Local view 1 holds a non-adjacent global seat on purpose: the filter
    // must compare the global index, never the local view slot.
    s->viewob[0]->global_player_index_ = 0;
    s->viewob[1]->global_player_index_ = 6;
    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();

    og::sim::SimEventBatch batch;
    og::sim::Event to_seat_six;
    to_seat_six.kind = og::sim::EventKind::Notification;
    to_seat_six.target_player = 6;
    to_seat_six.text = "Yours alone";
    batch.events.push_back(to_seat_six);

    og::sim::Event broadcast;
    broadcast.kind = og::sim::EventKind::Notification;
    broadcast.text = "Everyone";
    batch.events.push_back(broadcast);

    s->dispatch_cosmetic_events(batch);

    ASSERT_EQ(std::string("Everyone"), s->viewob[0]->textlist[0])
        << "view 0 should see the broadcast and nothing else";
    ASSERT_TRUE(s->viewob[0]->textlist[1].empty())
        << "view 0 must not receive a line addressed to global player 6";
    ASSERT_EQ(std::string("Yours alone"), s->viewob[1]->textlist[0])
        << "view 1 owns global player 6 and should see the targeted line";
    ASSERT_EQ(std::string("Everyone"), s->viewob[1]->textlist[1])
        << "view 1 should also see the broadcast";

    // Spectator seat: no player binding, so targeted lines pass it by.
    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();
    s->viewob[1]->global_player_index_ = -1;
    s->dispatch_cosmetic_events(batch);
    ASSERT_EQ(std::string("Everyone"), s->viewob[1]->textlist[0])
        << "a spectator view sees broadcasts only";
    ASSERT_TRUE(s->viewob[1]->textlist[1].empty())
        << "a spectator view must not receive targeted lines";

    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();
}

// #222/#230: a cue's clang is part of the cue, so it carries the same target
// as its line. The audio deck is one per machine, not one per view, so the
// rule is "play once if ANY local view holds that seat" — and the comparison
// happens in the event's own 32-bit width, or an out-of-range target would
// wrap onto a real seat and leak the line to the wrong player.
TEST(RuntimeCoveragePaths, screen_dispatch_filters_targeted_sounds_per_machine)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    ScopedViewCount two_views(*s, 2);
    ASSERT_TRUE(s->viewob[0] != nullptr && s->viewob[1] != nullptr)
        << "two views should exist for the per-seat dispatch test";
    s->viewob[0]->global_player_index_ = 0;
    s->viewob[1]->global_player_index_ = 6;
    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();

    ScopedPlatformBridgeState restore_bridge;
    std::vector<int> played;
    PlatformBridge recorder = platform_bridge();
    recorder.play_sound = [&played](int sound_id) { played.push_back(sound_id); };
    set_platform_bridge(recorder);

    auto sound_to = [](std::int32_t target, std::uint32_t id) {
        og::sim::Event ev;
        ev.kind = og::sim::EventKind::PlaySound;
        ev.a = id;
        ev.target_player = target;
        return ev;
    };

    og::sim::SimEventBatch batch;
    batch.events.push_back(sound_to(6, 11));   // a seat this machine holds
    batch.events.push_back(sound_to(3, 12));   // a seat on some other machine
    batch.events.push_back(sound_to(-1, 13));  // the world's own noise
    s->dispatch_cosmetic_events(batch);

    ASSERT_EQ(2u, played.size())
        << "only the addressed cue and the broadcast should play";
    ASSERT_EQ(11, played[0]) << "the seat this machine holds hears its cue";
    ASSERT_EQ(13, played[1]) << "and every machine hears a broadcast";

    // Out of range, both kinds: 65536 truncates to 0 in a short and would
    // hand seat 0 another player's line and clang.
    played.clear();
    og::sim::SimEventBatch wrapped;
    wrapped.events.push_back(sound_to(65536, 14));
    og::sim::Event wrapped_line;
    wrapped_line.kind = og::sim::EventKind::Notification;
    wrapped_line.target_player = 65536;
    wrapped_line.text = "Nobody's line";
    wrapped.events.push_back(wrapped_line);
    s->dispatch_cosmetic_events(wrapped);

    ASSERT_TRUE(played.empty())
        << "an out-of-range target must not alias onto a local seat";
    ASSERT_TRUE(s->viewob[0]->textlist[0].empty())
        << "nor must its line reach seat 0";

    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();
}

// #468: an in-world sound is placed at its source (Event::c, sound_source.h),
// and a machine plays it only while one of its own seat views shows that box:
// the old game's on-screen test (touching an edge counts as on), asked per
// machine. An unplaced cue plays everywhere, and the seat check still comes
// first: a placed sound addressed to a seat on another machine stays silent
// even inside a local view.
TEST(RuntimeCoveragePaths, screen_dispatch_plays_a_placed_sound_only_where_a_local_view_shows_it)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    ScopedViewCount two_views(*s, 2);
    ASSERT_TRUE(s->viewob[0] != nullptr && s->viewob[1] != nullptr)
        << "two views should exist for the placed-sound dispatch test";
    s->viewob[0]->global_player_index_ = 0;
    s->viewob[1]->global_player_index_ = 6;
    // View 0 shows world x 0..160, y 0..200; view 1 x 1000..1160, y 1000..1200.
    s->viewob[0]->topx = 0;
    s->viewob[0]->topy = 0;
    s->viewob[0]->xview = 160;
    s->viewob[0]->yview = 200;
    s->viewob[1]->topx = 1000;
    s->viewob[1]->topy = 1000;
    s->viewob[1]->xview = 160;
    s->viewob[1]->yview = 200;

    ScopedPlatformBridgeState restore_bridge;
    std::vector<int> played;
    PlatformBridge recorder = platform_bridge();
    recorder.play_sound = [&played](int sound_id) { played.push_back(sound_id); };
    set_platform_bridge(recorder);

    auto sound_at = [](std::uint32_t id, std::int32_t x, std::int32_t y,
                       std::int32_t target = -1) {
        og::sim::Event ev;
        ev.kind = og::sim::EventKind::PlaySound;
        ev.a = id;
        ev.target_player = target;
        ev.c = og::sim::pack_sound_source(x, y, 16, 16);
        return ev;
    };
    og::sim::Event cue;
    cue.kind = og::sim::EventKind::PlaySound;
    cue.a = 25;  // c == 0: unplaced

    og::sim::SimEventBatch batch;
    batch.events.push_back(sound_at(21, 50, 50));        // inside view 0
    batch.events.push_back(sound_at(22, 1050, 1050));    // inside view 1
    batch.events.push_back(sound_at(23, 160, 50));       // on view 0's right edge
    batch.events.push_back(sound_at(24, 161, 50));       // one pixel past every view
    batch.events.push_back(cue);                         // unplaced: everywhere
    batch.events.push_back(sound_at(26, 50, 50, 3));     // in view, another machine's seat
    batch.events.push_back(sound_at(27, 1000 - 16, 1100)); // touching view 1's left edge
    batch.events.push_back(sound_at(28, 1000 - 17, 1100)); // one pixel short of it
    s->dispatch_cosmetic_events(batch);

    EXPECT_EQ((std::vector<int>{21, 22, 23, 25, 27}), played)
        << "placed sounds play only inside (or touching) a local view; the cue "
           "plays everywhere; another machine's seat hears its own";

    for (short view_index = 0; view_index < s->numviews; ++view_index)
        s->viewob[view_index]->clear_text();
}

// In a mission of several levels a placed sound is heard only by a view that
// shows the level it was made in, and only inside that view's box; an
// unplaced cue is heard everywhere (docs/multi-level-design.md section 11).
TEST(RuntimeCoveragePaths, screen_dispatch_plays_a_placed_sound_only_for_a_view_of_its_level)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    ScopedViewCount two_views(*s, 2);
    ASSERT_TRUE(s->viewob[0] != nullptr && s->viewob[1] != nullptr);
    GameWorld& world = s->world();
    auto made = std::make_unique<GameWorld>(7u);
    made->clear();
    made->create_new_grid();
    made->id = 77;
    GameWorld* const cellar = og::mission::make_root(world).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);
    walker* const upstairs = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, upstairs);
    walker* downstairs = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        downstairs = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
    }
    ASSERT_NE(nullptr, downstairs);

    // View 0 shows level 0, x 0..160, y 0..200; view 1 shows level 1,
    // x 1000..1160, y 1000..1200.
    for (short v = 0; v < 2; ++v)
    {
        s->viewob[v]->global_player_index_ = v;
        s->viewob[v]->topx = v * 1000;
        s->viewob[v]->topy = v * 1000;
        s->viewob[v]->xview = 160;
        s->viewob[v]->yview = 200;
    }
    s->viewob[0]->control = upstairs;
    s->viewob[1]->control = downstairs;

    ScopedPlatformBridgeState restore_bridge;
    std::vector<int> played;
    PlatformBridge recorder = platform_bridge();
    recorder.play_sound = [&played](int sound_id) { played.push_back(sound_id); };
    set_platform_bridge(recorder);

    auto sound_at = [](std::uint32_t id, std::int32_t x, std::int32_t y, std::uint8_t level) {
        og::sim::Event ev;
        ev.kind = og::sim::EventKind::PlaySound;
        ev.a = id;
        ev.target_player = -1;
        ev.level = level;
        ev.c = og::sim::pack_sound_source(x, y, 16, 16);
        return ev;
    };
    og::sim::Event cue;
    cue.kind = og::sim::EventKind::PlaySound;
    cue.a = 35;  // c == 0: unplaced
    cue.level = 1;

    og::sim::SimEventBatch batch;
    batch.events.push_back(sound_at(31, 50, 50, 0));      // level 0, in view 0
    batch.events.push_back(sound_at(32, 50, 50, 1));      // level 1, but view 0's box
    batch.events.push_back(sound_at(33, 1050, 1050, 1));  // level 1, in view 1
    batch.events.push_back(sound_at(34, 1050, 1050, 0));  // level 0, but view 1's box
    batch.events.push_back(cue);                          // unplaced: everywhere
    s->dispatch_cosmetic_events(batch);

    EXPECT_EQ((std::vector<int>{31, 33, 35}), played)
        << "a placed sound plays only for a view showing its level and its spot";

    for (short view_index = 0; view_index < s->numviews; ++view_index)
    {
        s->viewob[view_index]->control = nullptr;
        s->viewob[view_index]->clear_text();
    }
    clear_level_lists();
}

// A dead hero waiting to stand up at its spawn point is shown the level of
// that spot, not the level its body lies in: a placed sound is heard there,
// one in the body's level is not.
TEST(RuntimeCoveragePaths, screen_dispatch_plays_a_sound_of_the_level_a_dead_hero_will_stand_up_in)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    ScopedViewCount one_view(*s, 1);
    ASSERT_TRUE(s->viewob[0] != nullptr);
    GameWorld& world = s->world();
    const short saved_respawn_mode = world.respawn_mode;
    const char saved_type = world.type;
    world.respawn_mode = og::sim::kRespawnModeHeroes;
    world.type = 0;
    world.respawn = {};

    auto made = std::make_unique<GameWorld>(7u);
    made->clear();
    made->create_new_grid();
    made->id = 77;
    GameWorld* const cellar = og::mission::make_root(world).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);
    ASSERT_EQ(1, og::mission::index_of(*cellar));

    // The body lies in level 0; the hero's spawn point is in the cellar.
    walker* const hero = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, hero);
    hero->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
    hero->setxy(40, 40);
    hero->set_spawn_point(60, 60, 1);
    hero->set_dead(1);
    og::sim::RespawnEntry entry;
    entry.kind = 0;
    entry.ticks_left = 60;
    entry.walker_entity_id = hero->entity_id();
    entry.x = 60;
    entry.y = 60;
    entry.level_index = 0;  // the level the body lies in
    world.respawn.respawn_queue.push_back(entry);

    viewscreen& view = *s->viewob[0];
    view.global_player_index_ = 0;
    view.topx = 0;
    view.topy = 0;
    view.xview = 160;
    view.yview = 200;
    view.control = hero;

    ScopedPlatformBridgeState restore_bridge;
    std::vector<int> played;
    PlatformBridge recorder = platform_bridge();
    recorder.play_sound = [&played](int sound_id) { played.push_back(sound_id); };
    set_platform_bridge(recorder);

    auto sound_at = [](std::uint32_t id, std::uint8_t level) {
        og::sim::Event ev;
        ev.kind = og::sim::EventKind::PlaySound;
        ev.a = id;
        ev.target_player = -1;
        ev.level = level;
        ev.c = og::sim::pack_sound_source(50, 50, 16, 16);
        return ev;
    };
    og::sim::SimEventBatch batch;
    batch.events.push_back(sound_at(41, 0));  // the body's level
    batch.events.push_back(sound_at(42, 1));  // the level of the spawn point
    s->dispatch_cosmetic_events(batch);

    EXPECT_EQ(hero, view.control) << "the dead hero keeps its seat while it waits";
    EXPECT_EQ((std::vector<int>{42}), played)
        << "the view shows the level the hero will stand up in";

    view.control = nullptr;
    view.clear_text();
    world.respawn = {};
    world.respawn_mode = saved_respawn_mode;
    world.type = saved_type;
    clear_level_lists();
}

TEST(RuntimeCoveragePaths, screen_dispatch_game_flow_events_handles_direct_batches)
{
    clear_level_lists();

    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr) << "active screen should be available";
    if (!s)
        return;

    s->world_.end = 0;
    s->world_.withdraw_requested = true;
    s->world_.withdraw_level = 6;
    s->redrawme = 0;

    picker_testing_yes_or_no_queue_clear();
    picker_testing_yes_or_no_queue_push(false);

    og::sim::GameFlowEventBatch batch;

    og::sim::Event set_end_event;
    set_end_event.kind = og::sim::EventKind::SetEnd;
    batch.events.push_back(set_end_event);

    og::sim::Event score_change_event;
    score_change_event.kind = og::sim::EventKind::ScoreChange;
    score_change_event.a = 0;
    score_change_event.b = 50;
    batch.events.push_back(score_change_event);

    og::sim::Event exit_prompt_event;
    exit_prompt_event.kind = og::sim::EventKind::RequestExitConfirmation;
    exit_prompt_event.a = 6;
    exit_prompt_event.b = 0;
    exit_prompt_event.text = "Exit to Level 6?";
    batch.events.push_back(exit_prompt_event);

    ASSERT_TRUE(s->dispatch_game_flow_events(batch))
        << "game flow batch should preserve the continue/stop contract";
    ASSERT_EQ(1, static_cast<int>(s->world_.end))
        << "SetEnd should flip the world end flag";
    ASSERT_EQ(1, static_cast<int>(s->redrawme))
        << "ScoreChange should still request a redraw";
    ASSERT_TRUE(!s->world_.withdraw_requested)
        << "declining the prompt should clear pending withdraw state";
    ASSERT_EQ(-1, static_cast<int>(s->world_.withdraw_level))
        << "declining the prompt should clear the withdraw destination";

    picker_testing_yes_or_no_queue_clear();
    s->world_.end = 0;
    clear_level_lists();
}

TEST(RuntimeCoveragePaths,
     screen_accepts_generated_exit_prompt_and_advances_the_campaign)
{
    const AmbientPromptFlowState ambient_before =
        capture_ambient_prompt_flow_state();
    const std::string campaign_before = get_mounted_campaign();
    const std::filesystem::path save0_path =
        prompt_flow_save_path("save0.gtl");
    const std::filesystem::path staging_path =
        prompt_flow_save_path("save0.tmp.gtl");
    const PhysicalFileImage save0_before =
        read_physical_file_image(save0_path);
    const PhysicalFileImage staging_before =
        read_physical_file_image(staging_path);

    {
        PromptFlowTestSession context;
        ASSERT_TRUE(context.ready())
            << "save0 snapshot: " << context.save0_error().message()
            << "; staging snapshot: "
            << context.staging_error().message();
        screen* const s = context.game_screen();
        ASSERT_NE(nullptr, s);

        s->save_data.reset();
        s->save_data.scen_num = 1;
        s->sync_world_from_save_data();
        s->world().end = 0;
        s->world().retry = false;
        s->world().withdraw_requested = true;
        s->world().withdraw_level = 9;

        // The networked display exercises the same accepted game-flow
        // transition while deliberately leaving the private company alone.
        og::runtime::current_session->networked_session_ = true;
        picker_testing_yes_or_no_queue_clear();
        picker_testing_yes_or_no_queue_push(true);

        og::sim::GameFlowEventBatch batch;
        batch.events.push_back(og::sim::Event{
            .kind = og::sim::EventKind::RequestExitConfirmation,
            .a = 2,
            .b = 0,
            .text = {},
        });

        EXPECT_TRUE(s->dispatch_game_flow_events(batch));
        EXPECT_EQ(1, static_cast<int>(s->world().end));
        EXPECT_EQ(2, static_cast<int>(s->save_data.scen_num));
        EXPECT_TRUE(s->save_data.is_level_completed(1));
        EXPECT_FALSE(s->world().withdraw_requested);
        EXPECT_EQ(-1, static_cast<int>(s->world().withdraw_level));
    }

    expect_ambient_prompt_flow_state(ambient_before);
    EXPECT_EQ(campaign_before, get_mounted_campaign());
    expect_physical_file_image(save0_path, save0_before);
    expect_physical_file_image(staging_path, staging_before);
}

TEST(RuntimeCoveragePaths,
     screen_accepts_generated_withdraw_prompt_and_persists_destination)
{
    const AmbientPromptFlowState ambient_before =
        capture_ambient_prompt_flow_state();
    const std::string campaign_before = get_mounted_campaign();
    const std::filesystem::path save0_path =
        prompt_flow_save_path("save0.gtl");
    const std::filesystem::path staging_path =
        prompt_flow_save_path("save0.tmp.gtl");
    const PhysicalFileImage save0_before =
        read_physical_file_image(save0_path);
    const PhysicalFileImage staging_before =
        read_physical_file_image(staging_path);

    {
        PromptFlowTestSession context;
        ASSERT_TRUE(context.ready())
            << "save0 snapshot: " << context.save0_error().message()
            << "; staging snapshot: "
            << context.staging_error().message();
        screen* const s = context.game_screen();
        ASSERT_NE(nullptr, s);

        s->save_data.reset();
        s->save_data.scen_num = 1;
        EXPECT_EQ(SaveDataIoError::None,
                  s->save_data.save_with_error("save0"));
        s->sync_world_from_save_data();
        s->world().end = 0;
        s->world().retry = false;
        s->world().withdraw_requested = true;
        s->world().withdraw_level = 3;
        og::runtime::current_session->networked_session_ = false;

        picker_testing_yes_or_no_queue_clear();
        picker_testing_yes_or_no_queue_push(true);

        og::sim::GameFlowEventBatch batch;
        batch.events.push_back(og::sim::Event{
            .kind = og::sim::EventKind::RequestExitConfirmation,
            .a = 3,
            .b = 1,
            .text = {},
        });
        // The explicit withdraw event is authoritative when its destination
        // differs from the prompt's provisional destination.
        batch.events.push_back(og::sim::Event{
            .kind = og::sim::EventKind::WithdrawToLevel,
            .a = 4,
            .text = {},
        });

        EXPECT_TRUE(s->dispatch_game_flow_events(batch));
        EXPECT_EQ(1, static_cast<int>(s->world().end));
        EXPECT_EQ(4, static_cast<int>(s->save_data.scen_num));
        EXPECT_EQ(4, static_cast<int>(s->world().current_scenario));
        EXPECT_FALSE(s->save_data.is_level_completed(1))
            << "withdrawing must not award a level completion";

        SaveData persisted;
        EXPECT_EQ(SaveDataIoError::None,
                  persisted.load_with_error("save0"));
        EXPECT_EQ(4, static_cast<int>(persisted.scen_num));
        EXPECT_FALSE(persisted.is_level_completed(1));
    }

    expect_ambient_prompt_flow_state(ambient_before);
    EXPECT_EQ(campaign_before, get_mounted_campaign());
    expect_physical_file_image(save0_path, save0_before);
    expect_physical_file_image(staging_path, staging_before);
}

TEST(RuntimeCoveragePaths,
     screen_rejects_corrupt_withdraw_saves_and_clears_stale_requests)
{
    const AmbientPromptFlowState ambient_before =
        capture_ambient_prompt_flow_state();
    const std::string campaign_before = get_mounted_campaign();
    const std::filesystem::path save0_path =
        prompt_flow_save_path("save0.gtl");
    const std::filesystem::path staging_path =
        prompt_flow_save_path("save0.tmp.gtl");
    const PhysicalFileImage save0_before =
        read_physical_file_image(save0_path);
    const PhysicalFileImage staging_before =
        read_physical_file_image(staging_path);

    {
        PromptFlowTestSession context;
        ASSERT_TRUE(context.ready())
            << "save0 snapshot: " << context.save0_error().message()
            << "; staging snapshot: "
            << context.staging_error().message();
        screen* const s = context.game_screen();
        ASSERT_NE(nullptr, s);

        struct CorruptSaveCase
        {
            const char* label;
            std::optional<std::string> bytes;
            SaveDataIoError expected_error;
        };
        const std::array<CorruptSaveCase, 4> cases = {{
            {"missing", std::nullopt, SaveDataIoError::OpenReadFailed},
            {"truncated", std::string("GTL", 3),
             SaveDataIoError::ReadFailed},
            {"bad header", std::string("BAD", 3),
             SaveDataIoError::InvalidHeader},
            {"unsupported version", std::string("GTL\0", 4),
             SaveDataIoError::UnsupportedVersion},
        }};

        for (const CorruptSaveCase& test_case : cases)
        {
            SCOPED_TRACE(test_case.label);
            ASSERT_TRUE(
                replace_physical_file(save0_path, test_case.bytes));
            const PhysicalFileImage corrupt_image =
                read_physical_file_image(save0_path);

            SaveData probe;
            EXPECT_EQ(test_case.expected_error,
                      probe.load_with_error("save0"))
                << "fixture must reach the intended typed load failure";

            s->save_data.reset();
            s->save_data.scen_num = 7;
            s->sync_world_from_save_data();
            s->world().end = 0;
            s->world().m_score[0] = 91;
            s->world().completed_levels = {2};
            s->world().withdraw_requested = true;
            s->world().withdraw_level = 4;
            picker_testing_yes_or_no_queue_clear();
            picker_testing_yes_or_no_queue_push(true);

            og::sim::GameFlowEventBatch batch;
            batch.events.push_back(og::sim::Event{
                .kind = og::sim::EventKind::RequestExitConfirmation,
                .a = 4,
                .b = 1,
                .text = {},
            });

            EXPECT_TRUE(s->dispatch_game_flow_events(batch));
            EXPECT_EQ(0, static_cast<int>(s->world().end));
            EXPECT_EQ(7, static_cast<int>(s->save_data.scen_num));
            EXPECT_EQ(91u, s->save_data.m_score[0]);
            EXPECT_TRUE(s->save_data.is_level_completed(2));
            EXPECT_FALSE(s->world().withdraw_requested);
            EXPECT_EQ(-1, static_cast<int>(s->world().withdraw_level));
            expect_physical_file_image(save0_path, corrupt_image);
        }

        s->world().end = 0;
        s->world().withdraw_requested = true;
        s->world().withdraw_level = 11;
        const short scenario_before = s->save_data.scen_num;
        og::sim::GameFlowEventBatch orphan_withdraw;
        orphan_withdraw.events.push_back(og::sim::Event{
            .kind = og::sim::EventKind::WithdrawToLevel,
            .a = 9,
            .text = {},
        });
        EXPECT_TRUE(s->dispatch_game_flow_events(orphan_withdraw));
        EXPECT_FALSE(s->world().withdraw_requested);
        EXPECT_EQ(-1, static_cast<int>(s->world().withdraw_level));
        EXPECT_EQ(scenario_before, s->save_data.scen_num)
            << "a withdraw event without its confirmation must not move "
               "the campaign cursor";
        EXPECT_EQ(0, static_cast<int>(s->world().end));
    }

    expect_ambient_prompt_flow_state(ambient_before);
    EXPECT_EQ(campaign_before, get_mounted_campaign());
    expect_physical_file_image(save0_path, save0_before);
    expect_physical_file_image(staging_path, staging_before);
}

// A withdraw whose company save cannot be written is abandoned, not half
// applied: the world keeps playing (end stays 0), both withdraw flags clear,
// the in-memory save cursor goes back to the world's level, and the file on
// disk is untouched. The write is made to fail the way a real read-only save
// does: the file's write permission is removed for the duration of the
// dispatch.
TEST(RuntimeCoveragePaths, screen_abandons_a_withdraw_whose_save_cannot_be_written)
{
#ifndef _WIN32
    ASSERT_NE(0u, static_cast<unsigned>(geteuid()))
        << "run the tests as a non-root user (CI's ubuntu-latest is non-root)";
#endif
    const AmbientPromptFlowState ambient_before =
        capture_ambient_prompt_flow_state();
    const std::string campaign_before = get_mounted_campaign();
    const std::filesystem::path save0_path =
        prompt_flow_save_path("save0.gtl");
    const std::filesystem::path staging_path =
        prompt_flow_save_path("save0.tmp.gtl");
    const PhysicalFileImage save0_before =
        read_physical_file_image(save0_path);
    const PhysicalFileImage staging_before =
        read_physical_file_image(staging_path);

    {
        PromptFlowTestSession context;
        ASSERT_TRUE(context.ready())
            << "save0 snapshot: " << context.save0_error().message()
            << "; staging snapshot: "
            << context.staging_error().message();
        screen* const s = context.game_screen();
        ASSERT_NE(nullptr, s);

        s->save_data.reset();
        s->save_data.scen_num = 1;
        ASSERT_EQ(SaveDataIoError::None,
                  s->save_data.save_with_error("save0"));
        const PhysicalFileImage valid_image =
            read_physical_file_image(save0_path);
        ASSERT_TRUE(valid_image.exists);

        // Read-only for the dispatch; write permission comes back before the
        // context restores the original file, even if an assertion fires.
        struct ReadOnlyFile
        {
            std::filesystem::path path;
            std::filesystem::perms saved;
            explicit ReadOnlyFile(std::filesystem::path p)
                : path(std::move(p)),
                  saved(std::filesystem::status(path).permissions())
            {
                std::filesystem::permissions(
                    path,
                    std::filesystem::perms::owner_write |
                        std::filesystem::perms::group_write |
                        std::filesystem::perms::others_write,
                    std::filesystem::perm_options::remove);
            }
            ~ReadOnlyFile()
            {
                std::error_code ignored;
                std::filesystem::permissions(
                    path, saved, std::filesystem::perm_options::replace,
                    ignored);
            }
            ReadOnlyFile(const ReadOnlyFile&) = delete;
            ReadOnlyFile& operator=(const ReadOnlyFile&) = delete;
        } read_only(save0_path);

        // The fixture must actually reach the typed write failure.
        SaveData probe;
        ASSERT_EQ(SaveDataIoError::None, probe.load_with_error("save0"));
        ASSERT_EQ(SaveDataIoError::OpenWriteFailed,
                  probe.save_with_error("save0"))
            << "a read-only save file must refuse the write";

        s->sync_world_from_save_data();
        s->world().end = 0;
        s->world().retry = false;
        s->world().withdraw_requested = true;
        s->world().withdraw_level = 4;
        og::runtime::current_session->networked_session_ = false;
        picker_testing_yes_or_no_queue_clear();
        picker_testing_yes_or_no_queue_push(true);

        og::sim::GameFlowEventBatch batch;
        batch.events.push_back(og::sim::Event{
            .kind = og::sim::EventKind::RequestExitConfirmation,
            .a = 4,
            .b = 1,
            .text = {},
        });

        EXPECT_TRUE(s->dispatch_game_flow_events(batch));
        EXPECT_EQ(0, static_cast<int>(s->world().end))
            << "an unsaved withdraw must not end the level";
        EXPECT_FALSE(s->world().withdraw_requested)
            << "the abandoned withdraw clears its request";
        EXPECT_EQ(-1, static_cast<int>(s->world().withdraw_level));
        EXPECT_EQ(1, static_cast<int>(s->save_data.scen_num))
            << "the save cursor goes back to the world's level, not the "
               "withdraw destination";
        expect_physical_file_image(save0_path, valid_image);
    }

    expect_ambient_prompt_flow_state(ambient_before);
    EXPECT_EQ(campaign_before, get_mounted_campaign());
    expect_physical_file_image(save0_path, save0_before);
    expect_physical_file_image(staging_path, staging_before);
}

TEST(RuntimeCoveragePaths, screen_reports_unsupported_scenario_title_version)
{
    constexpr const char* kScenarioStem =
        "runtime_coverage_unsupported_title";
    const std::filesystem::path scenario_path =
        std::filesystem::current_path() / "scen" /
        (std::string(kScenarioStem) + ".fss");
    og::test::ScopedPhysicalFileState restore(scenario_path);
    ASSERT_TRUE(restore.ready())
        << "failed to snapshot scenario fixture: "
        << restore.error().message();
    ASSERT_TRUE(replace_physical_file(
        scenario_path, std::string("FSS\1", 4)));

    screen* const s = og::runtime::current_session->myscreen_;
    ASSERT_NE(nullptr, s);
    std::string title = "sentinel";
    EXPECT_EQ(screen::ScenarioTitleError::UnsupportedVersion,
              s->get_scen_title_with_error(kScenarioStem, title));
    EXPECT_EQ("none", title);
    EXPECT_STREQ("none", s->get_scen_title(kScenarioStem, s));
}

TEST(RuntimeCoveragePaths,
     screen_zero_view_and_dependency_guards_preserve_observable_state)
{
    ScopedPlatformBridgeState restore_bridge;
    og::runtime::GameSession::Config config;
    config.numviews = 1;
    config.create_display = false;
    config.install_legacy_globals = false;
    og::runtime::GameSession session(config);
    auto session_scope = session.activate();
    screen* const s = session.screen_ptr();
    ASSERT_NE(nullptr, s);

    loader* const installed_loader = s->myloader;
    ASSERT_NE(nullptr, installed_loader);
    s->myloader = nullptr;
    EXPECT_EQ(nullptr, s->set_walker(nullptr, Order::Living, FAMILY_SOLDIER));
    s->myloader = installed_loader;

    s->cleanup(0);
    s->initialize_views();
    EXPECT_EQ(0, static_cast<int>(s->numviews));
    for (const auto& view : s->viewob)
        EXPECT_EQ(nullptr, view);

    s->redrawme = 37;
    s->refresh();
    EXPECT_EQ(37, static_cast<int>(s->redrawme));
    EXPECT_EQ(1, static_cast<int>(s->input(nullptr)));

    og::sim::SimEventLog* const installed_events = session.game_.sim_events;
    ASSERT_NE(nullptr, installed_events);
    session.game_.sim_events = nullptr;
    s->world().tick_count_ = 123;
    const screen::TickWorldBatches batches = s->tick_world();
    EXPECT_TRUE(batches.first.events.empty());
    EXPECT_TRUE(batches.second.events.empty());
    EXPECT_EQ(123u, s->world().tick_count_);
    session.game_.sim_events = installed_events;

    s->reset(1);
    ASSERT_EQ(1, static_cast<int>(s->numviews));
    ASSERT_NE(nullptr, s->viewob[0]);
    s->viewob[0]->prefs[PREF_VIEW] = PREF_VIEW_PANELS;
    s->viewob[0]->resize(PREF_VIEW_PANELS);
    const og::view_layout::ViewLayout chrome =
        og::view_layout::compute_view_layout(
            s->numviews, 0, og::view_layout::kModePanels,
            s->gameplay_ui_canvas_w(), s->gameplay_ui_canvas_h());
    ASSERT_TRUE(chrome.applies);
    const int end_x = chrome.x + chrome.w;
    const int end_y = chrome.y + chrome.h;
    const int mid_x = chrome.x + chrome.w / 2;
    const int mid_y = chrome.y + chrome.h / 2;
    ASSERT_GT(chrome.x - 5, 0);
    ASSERT_GT(chrome.y - 4, 0);
    ASSERT_LT(end_x + 4, s->gameplay_ui_canvas_w());
    ASSERT_LT(end_y + 4, s->gameplay_ui_canvas_h());

    constexpr int kUntouched = 7;
    {
        ScopedGameplayUiCanvas gameplay_ui(*s);
        s->draw_box(0, 0, s->canvas_w() - 1, s->canvas_h() - 1,
                    kUntouched, 1, 1);
    }
    s->draw_panel_chrome(1);

    {
        ScopedGameplayUiCanvas gameplay_ui(*s);
        const auto expect_palette_index =
            [s](int x, int y, int expected, const char* description)
        {
            int actual = -1;
            EXPECT_EQ(expected, s->get_pixel(x, y, &actual))
                << description << " at (" << x << ", " << y << ')';
            EXPECT_EQ(expected, actual)
                << description << " at (" << x << ", " << y << ')';
        };

        expect_palette_index(mid_x, chrome.y - 3, 15,
                             "raised bevel top edge");
        expect_palette_index(mid_x, end_y + 3, 11,
                             "raised bevel bottom edge");
        expect_palette_index(chrome.x - 4, mid_y, 14,
                             "raised bevel left edge");
        expect_palette_index(end_x + 3, mid_y, 12,
                             "raised bevel right edge");

        expect_palette_index(mid_x, chrome.y - 1, 0,
                             "black inner frame top");
        expect_palette_index(mid_x, end_y, 0,
                             "black inner frame bottom");
        expect_palette_index(chrome.x - 1, mid_y, 0,
                             "black inner frame left");
        expect_palette_index(end_x, mid_y, 0,
                             "black inner frame right");
        expect_palette_index(chrome.x, chrome.y, 13,
                             "panel chrome face");

        expect_palette_index(chrome.x - 5, mid_y, kUntouched,
                             "pixel immediately outside left edge");
        expect_palette_index(end_x + 4, mid_y, kUntouched,
                             "pixel immediately outside right edge");
        expect_palette_index(mid_x, chrome.y - 4, kUntouched,
                             "pixel immediately outside top edge");
        expect_palette_index(mid_x, end_y + 4, kUntouched,
                             "pixel immediately outside bottom edge");
    }

    s->reset(0);
    EXPECT_EQ(0, static_cast<int>(s->numviews));
    for (const auto& view : s->viewob)
        EXPECT_EQ(nullptr, view);
}


TEST(RuntimeCoveragePaths, sim_world_tick_branches_for_end_freeze_and_cleanup)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(1337);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;
    events.clear();
    world.my_team = 0;

    world.enemy_freeze = 2;
    world.end = 0;

    walker* ally = add_living(0);
    (void)ally;
    walker* foe = add_living(1);
    foe->set_team_num(1);

    world.tick();
    ASSERT_EQ(1, static_cast<int>(world.enemy_freeze)) << "enemy_freeze should decrement";
    ASSERT_EQ(1, static_cast<int>(world.tick_count_)) << "first tick should increment tick_count";

    bool saw_set_palette = false;
    for (const auto& ev : events.events())
    {
        if (ev.kind == og::sim::EventKind::SetPalette)
            saw_set_palette = true;
    }
    ASSERT_TRUE(saw_set_palette) << "enemy_freeze transition to 1 should emit SetPalette";

    // end flag branch (when level_done is not 2).
    world.end = 1;
    events.clear();
    world.tick();
    ASSERT_TRUE(world.game_ended) << "end flag should terminate tick when battle not auto-finished";

    // Level_done==1 path via exit treasure and no enemies.
    clear_level_lists();
    add_treasure(FAMILY_EXIT, 2);
    world.enemy_freeze = 0;
    world.end = 0;
    events.clear();
    world.tick();
    ASSERT_TRUE(world.level_done == 1) << "exit with no foes should set level_done=1";
    ASSERT_TRUE(!world.game_ended) << "level_done=1 should not auto-end game";

    // Cleanup path: dead refs are nulled and dead entities removed.
    clear_level_lists();
    walker* owner = add_living(0);
    walker* dead_foe = add_living(1);
    owner->set_foe(dead_foe);
    owner->set_leader(dead_foe);
    owner->set_owner(dead_foe);
    owner->set_collide_ob(dead_foe);
    dead_foe->set_dead(1);
    dead_foe->myguy = nullptr;
    walker* dead_fx = og::runtime::current_session->myscreen_->world().add_fx_ob(Order::FX, FAMILY_FLASH);
    walker* dead_weap = og::runtime::current_session->myscreen_->world().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_TRUE(dead_fx != nullptr) << "expected fx walker";
    ASSERT_TRUE(dead_weap != nullptr) << "expected weapon walker";
    dead_fx->set_dead(1);
    dead_weap->set_dead(1);

    world.enemy_freeze = 0;
    world.end = 0;
    events.clear();
    world.tick();
    ASSERT_TRUE(owner->foe() == nullptr) << "dead foe pointer should be cleared";
    ASSERT_TRUE(owner->leader() == nullptr) << "dead leader pointer should be cleared";
    clear_level_lists();
}


TEST(RuntimeCoveragePaths, treasure_find_teleport_target_wraparound_and_missing_self)
{
    clear_level_lists();

    treasure* tele_a = add_treasure(FAMILY_TELEPORTER, 6);
    treasure* tele_b = add_treasure(FAMILY_TELEPORTER, 6);
    treasure* tele_c = add_treasure(FAMILY_TELEPORTER, 6);
    ASSERT_TRUE(tele_a && tele_b && tele_c) << "teleporters created";
    if (!(tele_a && tele_b && tele_c))
        return;

    ASSERT_TRUE(tele_c->find_teleport_target() == tele_a) << "last teleporter should wrap to first matching teleporter";

    tele_a->stats()->set_level(7);
    tele_b->set_dead(1);
    ASSERT_TRUE(tele_c->find_teleport_target() == nullptr) << "teleporter should return nullptr when no live same-level target exists";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, sim_world_freeze_countdown_is_hud_state_and_weap_cleanup)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(2026);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;
    events.clear();
    world.my_team = 1; // team 0 is hostile from this perspective

    // Non-friendly living should be frozen while freeze is active.
    walker* hostile_team0 = add_living(0);
    ASSERT_TRUE(hostile_team0 != nullptr) << "hostile team0 living created";
    if (!hostile_team0)
        return;
    hostile_team0->set_act_type(ACT_CONTROL);

    // Additional frozen enemy for loop iteration volume.
    walker* frozen_enemy = add_living(2);
    ASSERT_TRUE(frozen_enemy != nullptr) << "frozen enemy created";

    world.enemy_freeze = 11;
    world.end = 0;
    world.tick();
    ASSERT_EQ(10, (int)world.enemy_freeze) << "enemy_freeze should decrement from 11 to 10";
    ASSERT_EQ(0, (int)world.level_done) << "a frozen hostile living still keeps the level active (#231)";
    ASSERT_FALSE(world.game_ended) << "freeze must not complete the level while hostiles live";

    // #232: the countdown is HUD state read off enemy_freeze, not feed
    // traffic. The old per-tick "TIME LEFT" notification evicted every other
    // message for the whole freeze; nothing may push one any more.
    int time_left_messages = 0;
    for (const auto& ev : events.events())
    {
        if (ev.kind == og::sim::EventKind::Notification && ev.text.find("TIME LEFT:") != std::string::npos)
            time_left_messages++;
    }
    ASSERT_EQ(0, time_left_messages) << "freeze countdown must not push notifications (#232)";

    // A modulo-10 tick was the old emitter's trigger; it is now just another
    // tick of the counter the HUD reads.
    world.tick();
    ASSERT_EQ(9, (int)world.enemy_freeze) << "freeze counter keeps counting down for the HUD";

    // Weapon cleanup branch: clear dead pointer links and erase dead weapon/fx.
    clear_level_lists();
    walker* owner = add_living(0);
    walker* dead_ref = add_living(2);
    ASSERT_TRUE(owner && dead_ref) << "owner and dead ref created";
    if (!(owner && dead_ref))
        return;
    dead_ref->set_dead(1);
    owner->set_foe(dead_ref);
    owner->set_leader(dead_ref);
    owner->set_owner(dead_ref);
    owner->set_collide_ob(dead_ref);

    walker* weap_owner = og::runtime::current_session->myscreen_->world().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    walker* dead_fx = og::runtime::current_session->myscreen_->world().add_fx_ob(Order::FX, FAMILY_FLASH);
    walker* dead_weap = og::runtime::current_session->myscreen_->world().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_TRUE(weap_owner && dead_fx && dead_weap) << "weapon/fx walkers created";
    if (weap_owner) {
        weap_owner->set_foe(dead_ref);
        weap_owner->set_leader(dead_ref);
        weap_owner->set_owner(dead_ref);
        weap_owner->set_collide_ob(dead_ref);
    }
    if (dead_fx)
        dead_fx->set_dead(1);
    if (dead_weap)
        dead_weap->set_dead(1);

    world.enemy_freeze = 0;
    world.end = 0;
    events.clear();
    world.tick();
    ASSERT_TRUE(owner->foe() == nullptr) << "oblist dead foe pointer should be cleared";
    ASSERT_TRUE(owner->leader() == nullptr) << "oblist dead leader pointer should be cleared";
    ASSERT_TRUE(weap_owner == nullptr || weap_owner->foe() == nullptr) << "weaplist dead foe pointer should be cleared";

    clear_level_lists();
}


// score_panel.cpp gates the whole HUD block -- the name plate, the HP/MP
// column, the frozen-time cell and the TEAM/FOES counter box -- on
// `control && !control->dead() && control->user() != -1`. A view whose control
// walker is null is a spectator camera: it must draw NO HUD at all (and must
// never dereference control), even with PREF_OVERLAY/SCORE/FOES/LIFE all on.
// new_score_panel() has exactly one `return 1;`, so the return value proves
// nothing; the pixels do.
TEST(RuntimeCoveragePaths, runtime_score_panel_draws_no_hud_for_a_null_control_walker)
{
    screen* const s = og::runtime::current_session->myscreen_;
    ASSERT_NE(nullptr, s);
    ASSERT_GE(static_cast<int>(s->numviews), 1) << "a view must exist";
    viewscreen* const v = s->viewob[0].get();
    ASSERT_NE(nullptr, v) << "view should exist";

    constexpr int kOverscanPadding = 0;

    walker* const old_control = v->control;
    const signed char old_overlay = v->prefs[PREF_OVERLAY];
    const signed char old_score = v->prefs[PREF_SCORE];
    const signed char old_foes = v->prefs[PREF_FOES];
    const signed char old_life = v->prefs[PREF_LIFE];
    const bool old_show_fps = og::runtime::current_session->show_fps_;
    struct ViewRestore
    {
        viewscreen* view;
        walker* control;
        signed char overlay;
        signed char score;
        signed char foes;
        signed char life;
        bool show_fps;
        ~ViewRestore()
        {
            view->control = control;
            view->prefs[PREF_OVERLAY] = overlay;
            view->prefs[PREF_SCORE] = score;
            view->prefs[PREF_FOES] = foes;
            view->prefs[PREF_LIFE] = life;
            og::runtime::current_session->show_fps_ = show_fps;
        }
    } restore{v, old_control, old_overlay, old_score, old_foes, old_life,
              old_show_fps};

    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
    v->prefs[PREF_SCORE] = PREF_SCORE_ON;
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_LIFE] = PREF_LIFE_BOTH;
    og::runtime::current_session->show_fps_ = false;

    // Mirror the panel's own margin arithmetic, inside the same scopes it
    // computes them in.
    Sint32 lm = 0;
    Sint32 tm = 0;
    Sint32 rm = 0;
    {
        ScopedGameplayUiCanvas canvas(*s);
        ScopedGameplayUiViewLayout layout(*v, *s);
        lm = v->xloc + kOverscanPadding;
        tm = v->yloc + kOverscanPadding;
        rm = v->endx - kOverscanPadding;
    }

    constexpr int kUntouched = 7;
    const auto fill_canvas = [s]() {
        ScopedGameplayUiCanvas canvas(*s);
        s->draw_box(0, 0, s->canvas_w() - 1, s->canvas_h() - 1, kUntouched, 1, 1);
    };
    const auto index_at = [s](int x, int y) {
        ScopedGameplayUiCanvas canvas(*s);
        int value = -1;
        s->get_pixel(x, y, &value);
        return value;
    };

    // The three probes below sit on the name-plate button's bevels and on the
    // TEAM/FOES box's top bevel -- pixels only the gated block ever writes.
    const int plate_top_x = static_cast<int>(lm) + 30;
    const int plate_top_y = static_cast<int>(tm) + 2;
    const int plate_right_x = static_cast<int>(lm) + 63;
    const int plate_right_y = static_cast<int>(tm) + 5;
    const int counter_x = static_cast<int>(rm) - 30;
    const int counter_y = static_cast<int>(tm) + 1;

    // Negative: no control walker at all.
    v->control = nullptr;
    fill_canvas();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    EXPECT_EQ(kUntouched, index_at(plate_top_x, plate_top_y))
        << "a null control walker must not draw the name plate";
    EXPECT_EQ(kUntouched, index_at(plate_right_x, plate_right_y))
        << "a null control walker must not draw the name plate";
    EXPECT_EQ(kUntouched, index_at(counter_x, counter_y))
        << "a null control walker must not draw the TEAM/FOES box";

    // Positive control: the very same call with a live, human-claimed walker
    // paints the button bevels the gated block is made of.
    clear_level_lists();
    walker* const hero = add_living(0);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);
    hero->set_dead(0);
    v->control = hero;
    fill_canvas();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    EXPECT_EQ(15, index_at(plate_top_x, plate_top_y))
        << "the name plate's raised top bevel";
    EXPECT_EQ(12, index_at(plate_right_x, plate_right_y))
        << "the name plate's shadowed right bevel";
    EXPECT_EQ(15, index_at(counter_x, counter_y))
        << "the TEAM/FOES box's raised top bevel";

    v->control = nullptr;
    clear_level_lists();
}

TEST(RuntimeCoveragePaths, sim_world_batch5_game_end_paths)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(99);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;
    events.clear();
    world.my_team = 0;

    // No foes and no exits => level_done stays 2 and game ends.
    world.enemy_freeze = 0;
    world.end = 0;
    world.tick();
    ASSERT_TRUE(world.game_ended) << "empty level should trigger game_ended path";
    ASSERT_EQ(0, (int)world.ending) << "empty level ending should be 0";

    // end flag path when level is not fully done.
    clear_level_lists();
    walker* foe = add_living(1);
    ASSERT_TRUE(foe != nullptr) << "foe created";
    if (!foe)
        return;
    foe->set_act_type(ACT_CONTROL);
    world.end = 1;
    world.tick();
    ASSERT_TRUE(world.game_ended) << "end flag should force game end";
    ASSERT_EQ(0, (int)world.level_done) << "hostile living should keep level_done at 0 before end flag handling";
}


TEST(RuntimeCoveragePaths, treasure_batch5_default_eat_and_missing_self_target_lookup)
{
    clear_level_lists();

    // Unknown treasure family should take default eat_me() return path.
    treasure standalone;
    standalone.set_order_family(Order::Treasure, 127);
    walker eater;
    ASSERT_TRUE(standalone.eat_me(&eater)) << "unknown treasure family should use default eat_me return true";

    // find_teleport_target should return nullptr when object is not in fxlist.
    standalone.set_order_family(Order::Treasure, FAMILY_TELEPORTER);
    standalone.stats()->set_level(4);
    ASSERT_TRUE(standalone.find_teleport_target() == nullptr) << "teleport target lookup should fail when teleporter is not present in fxlist";
}


TEST(RuntimeCoveragePaths, treasure_batch6_find_teleport_target_full_loop_paths)
{
    clear_level_lists();

    treasure* tele_a = add_treasure(FAMILY_TELEPORTER, 5);
    treasure* tele_b = add_treasure(FAMILY_TELEPORTER, 5);
    treasure* tele_c = add_treasure(FAMILY_TELEPORTER, 6);
    ASSERT_TRUE(tele_a && tele_b && tele_c) << "teleporters created";
    if (!(tele_a && tele_b && tele_c))
        return;

    // Forward scan success branch.
    ASSERT_TRUE(tele_a->find_teleport_target() == tele_b) << "first teleporter should find next same-level teleporter";

    // Wraparound scan success branch (mark later candidate dead first).
    tele_b->set_dead(1);
    ASSERT_TRUE(tele_c->find_teleport_target() == nullptr) << "mismatched level with dead later target should return nullptr";
    tele_b->set_dead(0);
    tele_c->stats()->set_level(5);
    ASSERT_TRUE(tele_c->find_teleport_target() == tele_a) << "last teleporter should wrap around to first same-level teleporter";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, sim_world_batch6_cleanup_and_erase_paths_with_hostiles_present)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(6060);
    world.my_team = 0;
    const short saved_allied_mode = world.allied_mode;
    world.allied_mode = 0;

    walker* ally = add_living(0);
    walker* hostile = add_living(1);
    treasure* const exit_treasure = add_treasure(FAMILY_EXIT, 1);
    ASSERT_NE(nullptr, exit_treasure) << "exit treasure created";
    ASSERT_TRUE(ally && hostile) << "ally/hostile created";
    // A live, unlinked walker: the control that proves the sweep below erases
    // only the DEAD entries. It needs health, because add_living() leaves
    // hitpoints at zero.
    walker* const bystander = add_living(0);
    ASSERT_NE(nullptr, bystander) << "bystander created";
    bystander->set_act_type(ACT_CONTROL);
    bystander->stats()->set_hitpoints(50.0f);
    bystander->stats()->set_max_hitpoints(50.0f);
    bystander->setxy(200, 200);
    ally->set_act_type(ACT_CONTROL);
    hostile->set_act_type(ACT_CONTROL);

    // Force find_nearest_foe path by clearing references.
    ally->set_foe(nullptr);
    ally->set_leader(nullptr);

    // Dead linked object used for pointer cleanup.
    walker* dead_link = add_living(2);
    ASSERT_TRUE(dead_link != nullptr) << "dead link created";
    dead_link->set_dead(1);
    ally->set_owner(dead_link);
    ally->set_collide_ob(dead_link);
    hostile->set_foe(dead_link);
    hostile->set_leader(dead_link);
    hostile->set_owner(dead_link);
    hostile->set_collide_ob(dead_link);

    walker* weap_owner = og::runtime::current_session->myscreen_->world().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    walker* dead_fx = og::runtime::current_session->myscreen_->world().add_fx_ob(Order::FX, FAMILY_FLASH);
    walker* dead_weap = og::runtime::current_session->myscreen_->world().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_TRUE(weap_owner && dead_fx && dead_weap) << "weapon/fx created";
    if (!(weap_owner && dead_fx && dead_weap))
        return;
    weap_owner->set_foe(dead_link);
    weap_owner->set_leader(dead_link);
    weap_owner->set_owner(dead_link);
    weap_owner->set_collide_ob(dead_link);
    dead_fx->set_dead(1);
    dead_weap->set_dead(1);

    // Dead living without myguy should decrement numobs during erase.
    walker* dead_living = add_living(3);
    ASSERT_TRUE(dead_living != nullptr) << "dead living created";
    if (!dead_living)
        return;
    dead_living->myguy = nullptr;
    dead_living->set_dead(1);

    world.enemy_freeze = 0;
    world.end = 0;

    // The erase half of the cleanup, which this test's name promises: after
    // the stale cross-refs are nulled, tick() moves every dead myguy-less
    // living into dead_list (decrementing living_count) and erases every dead
    // entry from fxlist and weaplist. Erased entries are FREED, so identify
    // them by entity id -- a raw pointer can be handed straight back to a
    // walker allocated later in the same tick.
    const std::uint32_t exit_id = exit_treasure->entity_id();
    const std::uint32_t dead_fx_id = dead_fx->entity_id();
    const std::uint32_t weap_owner_id = weap_owner->entity_id();
    const std::uint32_t dead_weap_id = dead_weap->entity_id();
    const std::uint32_t dead_link_id = dead_link->entity_id();
    const std::uint32_t dead_living_id = dead_living->entity_id();
    const std::uint32_t bystander_id = bystander->entity_id();
    const auto holds = [](const auto& list, std::uint32_t id) {
        for (const auto& uptr : list)
            if (uptr && uptr->entity_id() == id)
                return true;
        return false;
    };
    ASSERT_EQ(std::size_t{2}, world.fxlist.size())
        << "the FAMILY_EXIT treasure and the dead effect share fxlist";
    const std::size_t weap_before = world.weaplist.size();
    ASSERT_EQ(std::size_t{2}, weap_before)
        << "one live and one dead weapon share weaplist";
    ASSERT_EQ(std::size_t{5}, world.oblist.size())
        << "ally, hostile, the bystander and the two dead livings share oblist";
    ASSERT_EQ(std::size_t{0}, world.dead_list.size());

    world.tick();

    ASSERT_TRUE(ally->owner() == nullptr && ally->collide_ob() == nullptr) << "dead links should be cleared on oblist entities";
    ASSERT_TRUE(hostile->foe() == nullptr && hostile->leader() == nullptr) << "all dead references should be cleared";

    EXPECT_FALSE(holds(world.fxlist, dead_fx_id))
        << "the dead effect is erased from fxlist";
    EXPECT_TRUE(holds(world.fxlist, exit_id))
        << "the live FAMILY_EXIT treasure survives";
    EXPECT_FALSE(holds(world.weaplist, dead_weap_id))
        << "the dead weapon is erased from weaplist";
    EXPECT_TRUE(holds(world.weaplist, weap_owner_id))
        << "the live weapon survives";
    EXPECT_EQ(weap_before - 1, world.weaplist.size())
        << "exactly one weapon left weaplist";

    // ally and hostile both carry the dead link as their OWNER, and
    // living::act kills a living whose owner has died -- so this tick ends
    // with four corpses (they also drop loot into fxlist) and one survivor.
    EXPECT_FALSE(holds(world.oblist, dead_link_id))
        << "the dead link leaves oblist";
    EXPECT_FALSE(holds(world.oblist, dead_living_id))
        << "the dead myguy-less living leaves oblist";
    EXPECT_TRUE(holds(world.dead_list, dead_link_id))
        << "it is moved into dead_list, not destroyed";
    EXPECT_TRUE(holds(world.dead_list, dead_living_id))
        << "it is moved into dead_list, not destroyed";
    EXPECT_TRUE(holds(world.oblist, bystander_id))
        << "the live, unlinked walker is left alone by the sweep";
    EXPECT_EQ(std::size_t{1}, world.oblist.size())
        << "only the bystander is still in oblist";
    EXPECT_EQ(std::size_t{4}, world.dead_list.size())
        << "the four corpses all reached dead_list";
    EXPECT_EQ(1, static_cast<int>(world.living_count))
        << "living_count drops once per erased Living";

    clear_level_lists();
    world.allied_mode = saved_allied_mode;
}


TEST(RuntimeCoveragePaths, sim_world_freeze_branch_allows_non_living_actions)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(777);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;
    events.clear();
    world.my_team = 0;

    walker* gen = og::runtime::current_session->myscreen_->world().add_ob(Order::Generator, FAMILY_TENT);
    ASSERT_TRUE(gen != nullptr) << "generator created";
    if (!gen)
        return;
    gen->set_team_num(2);
    gen->set_act_type(ACT_CONTROL); // deterministic no-op-ish act path

    // Two ticks left: the freeze branch runs this tick AND the unfreeze
    // palette event fires, which is this test's proof that the log is wired
    // and listening. Without a positive control the loop below would pass on
    // an empty log — silence is not evidence.
    world.enemy_freeze = 2;
    world.end = 0;
    world.tick();
    ASSERT_EQ(1, (int)world.enemy_freeze) << "freeze counter should decrement";
    ASSERT_TRUE(world.game_ended) << "no hostile living and no exits should auto-end level";

    int palette_events = 0;
    int countdown_lines = 0;
    for (const auto& ev : events.events())
    {
        if (ev.kind == og::sim::EventKind::SetPalette)
            palette_events++;
        if (ev.kind == og::sim::EventKind::Notification &&
            ev.text.find("TIME LEFT:") != std::string::npos)
            countdown_lines++;
    }
    ASSERT_EQ(1, palette_events)
        << "the freeze-branch tick must have reached this event log";
    // #232: enemy_freeze is the countdown. The HUD reads it every frame, and
    // the freeze branch keeps the feed to itself.
    ASSERT_EQ(0, countdown_lines)
        << "freeze branch must not push a countdown notification (#232)";
}


TEST(RuntimeCoveragePaths, sim_world_assigns_far_foe_when_no_target_and_hostiles_present)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(9090);
    world.my_team = 0;

    walker* ally = add_living(0);
    walker* foe_near = add_living(1);
    walker* foe_far = add_living(1);
    ASSERT_TRUE(ally && foe_near && foe_far) << "ally and foes created";
    if (!(ally && foe_near && foe_far))
        return;

    ally->set_act_type(ACT_CONTROL);
    ally->set_foe(nullptr);
    ally->set_leader(nullptr);
    foe_near->setxy(140, 100);
    foe_far->setxy(300, 100);

    world.enemy_freeze = 0;
    world.end = 0;
    world.tick();
    ASSERT_EQ(0, (int)world.level_done) << "hostile living should keep level unfinished";
    ASSERT_TRUE(ally->foe() != nullptr) << "sim world should assign a far foe when none is set";
    ASSERT_TRUE(ally->foe() == foe_near) << "nearest hostile should be selected as far foe";
}


TEST(RuntimeCoveragePaths, sim_world_round8_end_flag_short_circuit_and_palette_unfreeze_event)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(1234);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;
    events.clear();
    world.my_team = 0;

    walker* ally = add_living(0);
    walker* hostile = add_living(1);
    ASSERT_TRUE(ally && hostile) << "ally/hostile created";
    if (!(ally && hostile))
        return;
    ally->set_act_type(ACT_CONTROL);
    hostile->set_act_type(ACT_CONTROL);

    world.enemy_freeze = 2; // decrements to 1 -> SetPalette(0) branch
    world.end = 1;          // explicit end short-circuit branch
    world.tick();
    ASSERT_TRUE(world.game_ended) << "end flag should force game_ended";
    ASSERT_EQ(1, (int)world.enemy_freeze) << "freeze should decrement before end short-circuit";

    bool saw_palette_reset = false;
    for (const auto& ev : events.events())
    {
        if (ev.kind == og::sim::EventKind::SetPalette && ev.a == 0)
            saw_palette_reset = true;
    }
    ASSERT_TRUE(saw_palette_reset) << "enemy_freeze transition to 1 should emit SetPalette reset event";

    clear_level_lists();
}


TEST(RuntimeCoveragePaths, sim_world_round9_no_hostiles_or_exit_sets_next_level_and_ending_zero)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(31337);
    world.my_team = 0;

    // Only friendly living => level_done remains 2 and should trigger game end path.
    walker* ally = add_living(0);
    ASSERT_TRUE(ally != nullptr) << "ally created";
    if (!ally)
        return;
    ally->set_act_type(ACT_CONTROL);

    og::runtime::current_session->myscreen_->world().id = 41;
    world.enemy_freeze = 0;
    world.end = 0;
    world.tick();

    ASSERT_TRUE(world.game_ended) << "no hostiles and no exits should end level";
    ASSERT_EQ(0, (int)world.ending) << "auto-end path should set ending to zero";
    ASSERT_EQ(42, (int)world.next_level) << "auto-end path should advance to next level id";

    clear_level_lists();
}

TEST(RuntimeCoveragePaths, sim_world_completion_events_reset_between_level_attempts)
{
    clear_level_lists();

    GameWorld& world = setup_tick_world(4242);
    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr)
        << "current_game sim_events should be wired";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& events = *current_game->sim_events;

    // Master contract: the deterministic sim signals level completion
    // IMPERATIVELY (game_ended / ending / next_level set in-place); it does
    // NOT push SetEnd/EndGame display events into the sim event log. The
    // display/redraw work is done by screen.cpp::endgame() (and, for the
    // networking path, re-derived from the WorldSnapshot in
    // GameServer::broadcast_current_state). So completing a level via tick()
    // must leave the sim event log free of completion-display events.
    auto saw_completion_events = [&events]() {
        bool saw_set_end = false;
        bool saw_end_game = false;
        for (const auto& ev : events.events())
        {
            if (ev.kind == og::sim::EventKind::SetEnd)
                saw_set_end = true;
            if (ev.kind == og::sim::EventKind::EndGame)
                saw_end_game = true;
        }
        return saw_set_end || saw_end_game;
    };

    world.my_team = 0;
    world.id = 51;
    world.end = 0;
    events.clear();
    world.tick();
    ASSERT_TRUE(world.game_ended)
        << "first empty-level completion should mark the level ended";
    ASSERT_EQ(0, (int)world.ending)
        << "empty-level completion path should set ending to zero";
    ASSERT_EQ(52, (int)world.next_level)
        << "empty-level completion path should advance to next level id";
    ASSERT_TRUE(!saw_completion_events())
        << "deterministic tick() must NOT push SetEnd/EndGame display events "
           "(master signals level-end imperatively, not via the sim log)";

    // Drive a second completion on the same GameWorld. reset_level_progress()
    // re-arms per-level counters (matching master, which resets only
    // level_tick_count_/last_level_id_); the real level loader clears
    // game_ended between attempts, which we emulate here so the second
    // completion edge is observable.
    events.clear();
    world.id = 52;
    world.reset_level_progress();
    world.game_ended = false;
    world.tick();
    ASSERT_TRUE(world.game_ended)
        << "second empty-level completion should mark the level ended again";
    ASSERT_EQ(53, (int)world.next_level)
        << "second completion should advance next level id again";
    ASSERT_TRUE(!saw_completion_events())
        << "second completion on the same GameWorld must also stay silent on "
           "SetEnd/EndGame in the sim event log";

    clear_level_lists();
}


// --- Issue #98 regression tests: exits triggerable without beating scenario ---

TEST(RuntimeCoveragePaths, issue98_can_exit_flag_should_show_exit_not_withdraw)
{
    // Regression test for GitHub issue #98.
    // When TYPE_CAN_EXIT_WHENEVER is set and Withdraw conditions are also met,
    // the Exit dialog should show (not Withdraw). Before the fix, the Withdraw
    // dialog fired first, and accepting it changed scen_num (retreat behavior).
    // After the fix, the Exit dialog fires instead and scen_num is unchanged
    // (normal level completion path).
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    // Setup: CAN_EXIT_WHENEVER flag, enemies still present, dest level completed,
    // current scenario NOT completed → both Withdraw AND Exit conditions met.
    og::runtime::current_session->myscreen_->world().type = GameWorld::TYPE_CAN_EXIT_WHENEVER;
    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 0; // enemies still present

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 5; // current level (not completed)
    og::runtime::current_session->myscreen_->save_data.add_level_completed(og::runtime::current_session->myscreen_->save_data.current_campaign, 3);
    (void)og::runtime::current_session->myscreen_->save_data.save("save0");
    og::runtime::current_session->myscreen_->sync_world_from_save_data();

    treasure* exit_fx = add_treasure(FAMILY_EXIT, 3); // exit points to level 3
    walker* eater = add_living(0);
    ASSERT_TRUE(exit_fx && eater) << "exit/eater created";
    if (!(exit_fx && eater))
        return;

    eater->set_act_type(ACT_CONTROL);
    eater->set_in_act(false);
    eater->set_skip_exit(0);

    exit_fx->eat_me(eater);
    bool saw_exit_prompt = false;
    bool saw_withdraw_event = false;
    for (const auto& ev : sim_events.events())
    {
        if (ev.kind == og::sim::EventKind::RequestExitConfirmation &&
            static_cast<short>(ev.a) == 3 && ev.b == 0)
        {
            saw_exit_prompt = true;
        }
        if (ev.kind == og::sim::EventKind::WithdrawToLevel)
            saw_withdraw_event = true;
    }
    ASSERT_TRUE(saw_exit_prompt) << "CAN_EXIT_WHENEVER path should emit normal exit prompt";
    ASSERT_TRUE(!saw_withdraw_event) << "CAN_EXIT_WHENEVER path should not emit withdraw event";

    // Exit trigger should not mutate save immediately; transition is deferred.
    ASSERT_EQ(5, static_cast<int>(og::runtime::current_session->myscreen_->save_data.scen_num)) << "CAN_EXIT_WHENEVER should show Exit (scen_num unchanged), not Withdraw";

    og::runtime::current_session->myscreen_->world().type = 0;
    clear_level_lists();
}


TEST(RuntimeCoveragePaths, issue98_no_double_dialog_on_withdraw_exit)
{
    // Regression test for GitHub issue #98.
    // Before the fix, when CAN_EXIT_WHENEVER was set and Withdraw conditions
    // were met, BOTH Withdraw and Exit dialogs fired in sequence — consuming
    // two prompt answers. After the fix, only one dialog fires.
    //
    // We verify this by pushing 2 answers and checking how many remain:
    // - Buggy code: 2 dialogs fire → 2 answers consumed → 0 remaining
    // - Fixed code: 1 dialog fires → 1 answer consumed → 1 remaining
    clear_level_lists();

    ASSERT_TRUE(current_game != nullptr && current_game->sim_events != nullptr) << "sim events should be available";
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return;
    og::sim::SimEventLog& sim_events = *current_game->sim_events;
    sim_events.clear();

    og::runtime::current_session->myscreen_->world().type = GameWorld::TYPE_CAN_EXIT_WHENEVER;
    og::runtime::current_session->myscreen_->level_runtime_data().level_done = 0; // enemies still present

    og::runtime::current_session->myscreen_->save_data.reset();
    og::runtime::current_session->myscreen_->save_data.current_campaign = "gladiator";
    og::runtime::current_session->myscreen_->save_data.scen_num = 5;
    og::runtime::current_session->myscreen_->save_data.add_level_completed(og::runtime::current_session->myscreen_->save_data.current_campaign, 3);
    (void)og::runtime::current_session->myscreen_->save_data.save("save0");
    og::runtime::current_session->myscreen_->sync_world_from_save_data();

    treasure* exit_fx = add_treasure(FAMILY_EXIT, 3);
    walker* eater = add_living(0);
    ASSERT_TRUE(exit_fx && eater) << "exit/eater created";
    if (!(exit_fx && eater))
        return;

    eater->set_act_type(ACT_CONTROL);
    eater->set_in_act(false);
    eater->set_skip_exit(0);

    exit_fx->eat_me(eater);
    int confirmation_events = 0;
    for (const auto& ev : sim_events.events())
    {
        if (ev.kind == og::sim::EventKind::RequestExitConfirmation)
            confirmation_events++;
    }
    ASSERT_EQ(1, confirmation_events) << "Only one confirmation event should be emitted";

    og::runtime::current_session->myscreen_->world().type = 0;
    clear_level_lists();
}

// --- §3.8 WindowEvent autosaves through the company choke point -----------
// [SAVE-F2]: no company write during networked GAMEPLAY; [SAVE-F1]: a
// networked LOBBY WindowEvent becomes an owner-preserving merge write.

#include <openglad/interface/ui/picker_common.h>
#include <openglad/interface/ui/picker_lobby_client.h>
#include <openglad/resources/company.h>
#include <openglad/resources/io_common.h>
#include <openglad/gameplay/guy.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

namespace {

std::string read_save0_bytes()
{
    std::ifstream in(std::filesystem::path(get_user_path()) / "save" /
                         "save0.gtl",
                     std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

// Minimal networked lobby client so the input bridge's
// picker_lobby_is_networked() sees a genuine networked session without any
// sockets.
class FakeNetworkedLobbyClient final : public og::ui::IPickerLobbyClient
{
public:
    void initialize_from_save() override {}
    void shutdown() override {}
    void sync_from_save() override {}
    void sync_roster_from_save() override {}
    void sync_settings_from_save() override {}
    void poll_and_apply() override {}
    void set_player_mode(int) override {}
    bool request_start_game() override { return false; }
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
    [[nodiscard]] bool is_networked_session() const noexcept override
    {
        return true;
    }
};

// Restores every piece of process state the WindowEvent autosave tests touch
// — session flags, the installed lobby client, the pinned company clock and
// the campaign mount — even when an EXPECT fails (the shuffle-safety rule).
class WindowAutosaveTestEnv
{
public:
    WindowAutosaveTestEnv()
        : saved_gameplay_active_(og::runtime::current_session->gameplay_active_)
        , saved_networked_session_(
              og::runtime::current_session->networked_session_)
        , saved_client_(og::ui::active_picker_lobby_client())
        , mounted_before_(get_mounted_campaign())
    {
    }

    ~WindowAutosaveTestEnv()
    {
        og::runtime::current_session->gameplay_active_ = saved_gameplay_active_;
        og::runtime::current_session->networked_session_ =
            saved_networked_session_;
        og::ui::install_active_picker_lobby_client(saved_client_);
        og::data::set_company_clock_for_tests(std::nullopt);
        const std::string mounted_after = get_mounted_campaign();
        if (mounted_after != mounted_before_ && !mounted_before_.empty())
        {
            (void)unmount_campaign_package_with_error(mounted_after);
            (void)mount_campaign_package_with_error(mounted_before_);
        }
    }

private:
    bool saved_gameplay_active_;
    bool saved_networked_session_;
    og::ui::IPickerLobbyClient* saved_client_;
    std::string mounted_before_;
};

} // namespace

TEST(RuntimeCoveragePaths, window_autosave_targets_company_and_gates_networked_gameplay)
{
    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr);
    WindowAutosaveTestEnv env;

    const std::string saved_campaign = s->save_data.current_campaign;
    const short saved_scen_num = s->save_data.scen_num;
    const std::int64_t saved_last_played = s->save_data.last_played_unix_s;

    // Local menus (no gameplay, no lobby): the minimize autosave routes
    // through the §3.8 choke point — stamped timestamp, atomic write to the
    // active company, no staging file left behind.
    og::runtime::current_session->gameplay_active_ = false;
    og::runtime::current_session->networked_session_ = false;
    og::ui::install_active_picker_lobby_client(nullptr);
    og::data::set_company_clock_for_tests(5150);

    SDL_Event e{};
    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);

    const auto header = og::data::read_company_header("save0");
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(5150, header->last_played_unix_s)
        << "the WindowEvent autosave must stamp the active company";
    EXPECT_EQ(5150, s->save_data.last_played_unix_s);
    EXPECT_FALSE(user_file_exists("save/save0.tmp.gtl"))
        << "the §3.6 atomic write must leave no staging file";

    // [SAVE-F2]: during a NETWORKED level neither minimize nor close may
    // touch the company file — bytes unchanged, timestamp un-promoted, and
    // no world->save sync side effect either.
    const std::string bytes_before = read_save0_bytes();
    ASSERT_FALSE(bytes_before.empty());
    og::runtime::current_session->gameplay_active_ = true;
    og::runtime::current_session->networked_session_ = true;
    og::data::set_company_clock_for_tests(6280);
    s->save_data.scen_num = 42;
    s->world_.current_scenario = 77;

    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    handle_window_event(e);

    EXPECT_EQ(bytes_before, read_save0_bytes())
        << "[SAVE-F2] networked gameplay must leave the company file "
           "byte-unchanged";
    EXPECT_EQ(42, static_cast<int>(s->save_data.scen_num))
        << "the gate must fire before the world->save sync";
    EXPECT_EQ(5150, og::data::read_company_header("save0")->last_played_unix_s)
        << "the company timestamp must stay un-promoted";

    s->save_data.current_campaign = saved_campaign;
    s->save_data.scen_num = saved_scen_num;
    s->save_data.last_played_unix_s = saved_last_played;
}

TEST(RuntimeCoveragePaths, window_autosave_networked_lobby_is_a_merge_write)
{
    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr);
    WindowAutosaveTestEnv env;

    // Private company on disk: cursor at level 4, wallet 500 on team 0, one
    // roster member of its own.
    {
        SaveData priv;
        priv.save_name = "Bridge Merge Co";
        priv.current_campaign = "gladiator";
        priv.scen_num = 4;
        priv.my_team = 0;
        priv.numplayers = 1;
        priv.m_totalcash[0] = 500;
        priv.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        priv.team_list[0]->name = "Dana";
        priv.team_list[0]->teamnum = 0;
        priv.team_size = 1;
        ASSERT_TRUE(priv.save("save0"));
    }

    // Shape the in-memory save the way apply_lobby_state_to_save leaves it:
    // HOST cursor/seat fields, this machine's private roster stamped onto
    // its session team. Stash the screen's real roster first.
    std::array<std::unique_ptr<guy>, MAX_TEAM_SIZE> stashed_roster;
    for (std::size_t i = 0; i < stashed_roster.size(); ++i)
        stashed_roster[i] = std::move(s->save_data.team_list[i]);
    const unsigned char saved_team_size = s->save_data.team_size;
    const std::string saved_campaign = s->save_data.current_campaign;
    const short saved_scen_num = s->save_data.scen_num;
    const short saved_my_team = s->save_data.my_team;
    const std::int64_t saved_last_played = s->save_data.last_played_unix_s;
    const std::uint32_t saved_cash1 = s->save_data.m_totalcash[1];

    s->save_data.current_campaign = "gladiator";
    s->save_data.scen_num = 11; // the HOST's level, not ours
    s->save_data.my_team = 1;
    s->save_data.m_totalcash[1] = 250; // owned wallet post-spend
    s->save_data.team_list[0] = std::make_unique<guy>(FAMILY_ELF);
    s->save_data.team_list[0]->name = "Echo";
    s->save_data.team_list[0]->teamnum = 1;
    s->save_data.team_size = 1;

    og::runtime::current_session->gameplay_active_ = false;
    og::runtime::current_session->networked_session_ = false;
    FakeNetworkedLobbyClient fake_lobby;
    og::ui::install_active_picker_lobby_client(&fake_lobby);
    og::data::set_company_clock_for_tests(6000);

    SDL_Event e{};
    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);

    og::ui::install_active_picker_lobby_client(nullptr);

    // [SAVE-F1]: the disk company keeps its own cursor/seat fields while the
    // roster and the owned wallet arrive from the lobby session.
    SaveData reloaded;
    EXPECT_EQ(SaveDataIoError::None, reloaded.load_with_error("save0"));
    EXPECT_EQ(4, reloaded.scen_num)
        << "the private campaign cursor must survive a lobby minimize";
    EXPECT_EQ(0, reloaded.my_team);
    EXPECT_EQ(500u, reloaded.m_totalcash[0])
        << "non-owned wallets keep their disk values";
    EXPECT_EQ(250u, reloaded.m_totalcash[1]) << "owned wallet overlaid";
    EXPECT_EQ(6000, reloaded.last_played_unix_s);
    ASSERT_TRUE(reloaded.team_list[0] != nullptr);
    EXPECT_EQ("Echo", reloaded.team_list[0]->name)
        << "the machine's own (lobby-held) roster is what persists";
    EXPECT_EQ(saved_last_played, s->save_data.last_played_unix_s)
        << "the merge stamps only the merged disk copy";

    for (std::size_t i = 0; i < stashed_roster.size(); ++i)
        s->save_data.team_list[i] = std::move(stashed_roster[i]);
    s->save_data.team_size = saved_team_size;
    s->save_data.current_campaign = saved_campaign;
    s->save_data.scen_num = saved_scen_num;
    s->save_data.my_team = saved_my_team;
    s->save_data.last_played_unix_s = saved_last_played;
    s->save_data.m_totalcash[1] = saved_cash1;
}

// A window-close autosave that cannot write reports
// 'window_autosave_failed event=close error=<n>' and leaves the company file
// byte-unchanged. The obstruction is a real filesystem state: an occupied
// directory squatting on the atomic write's staging name. Control: the
// minimize autosave in window_autosave_targets_company_and_gates_networked_gameplay.
TEST(RuntimeCoveragePaths, window_close_autosave_failure_is_reported_and_harmless)
{
    screen* s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s != nullptr);
    WindowAutosaveTestEnv env;
    const std::int64_t saved_last_played = s->save_data.last_played_unix_s;

    og::runtime::current_session->gameplay_active_ = false;
    og::runtime::current_session->networked_session_ = false;
    og::ui::install_active_picker_lobby_client(nullptr);
    og::data::set_company_clock_for_tests(7070);

    // A company on disk to protect.
    SDL_Event e{};
    e.type = SDL_EVENT_WINDOW_MINIMIZED;
    handle_window_event(e);
    const std::string bytes_before = read_save0_bytes();
    ASSERT_FALSE(bytes_before.empty());

    const std::filesystem::path staging =
        std::filesystem::path(get_user_path()) / "save" / "save0.tmp.gtl";
    std::error_code ec;
    std::filesystem::remove_all(staging, ec);
    std::filesystem::create_directories(staging, ec);
    ASSERT_FALSE(ec) << ec.message();
    struct StagingCleanup
    {
        std::filesystem::path path;
        ~StagingCleanup()
        {
            std::error_code cleanup_ec;
            std::filesystem::remove_all(path, cleanup_ec);
        }
    } staging_cleanup{staging};
    {
        std::ofstream occupant(staging / "occupant");
        occupant << "x";
    }

    og::data::set_company_clock_for_tests(8080);
    ::testing::internal::CaptureStderr();
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    handle_window_event(e);
    const std::string stderr_text = ::testing::internal::GetCapturedStderr();

    EXPECT_NE(std::string::npos,
              stderr_text.find(
                  "[ERROR] window_autosave_failed event=close error=2\n"))
        << stderr_text;
    EXPECT_EQ(bytes_before, read_save0_bytes())
        << "a failed close autosave must leave the company byte-unchanged";
    EXPECT_EQ(7070, og::data::read_company_header("save0")->last_played_unix_s)
        << "the on-disk timestamp must not be promoted by a failed write";
    s->save_data.last_played_unix_s = saved_last_played;
}
