/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A mission loaded from its level files through the game's own SDL paths
// (docs/multi-level-design.md): the saved game's load (load_saved_game), the
// game start that loads the company and runs the level through the local
// transport shadow (glad_init, game_frame_with_result), and a hosted game's
// adoption of a staged mission. The mission is the one
// tests/mission_play_files.h writes.

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/cheat_handler.h>
#include <openglad/interface/input.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/render/effects.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/replay_runtime.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/ui/level_picker.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/platform/game_loop.h>
#include <openglad/platform/game_session.h>
#include <openglad/platform/local_transport_shadow.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/match_stage.h>

#include "mission_play_files.h"
#include "test_live_game.h"
#include "test_save_state_guard.h"

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace og::test::mission_play;
using og::mission::MissionLevelScope;

// The four members of the company take the three team-0 start markers of
// the entry level and the one of the level above.
void write_company(screen& s)
{
    live_game::build_save(&s, "gladiator", kEntry, 1,
                          {FAMILY_SOLDIER, FAMILY_SOLDIER, FAMILY_SOLDIER, FAMILY_SOLDIER}, 6);
}

walker* foe_in(const GameWorld& level)
{
    for (const auto& uptr : level.oblist)
    {
        if (uptr->query_order() == Order::Living && uptr->team_num() == 1)
            return uptr.get();
    }
    return nullptr;
}

std::pair<int, int> centre(const walker& w)
{
    return {(w.xpos() + w.sizex() / 2) / GRID_SIZE, (w.ypos() + w.sizey() / 2) / GRID_SIZE};
}

// The seat's hero of the authority: the walker player `user` controls.
walker* seat_hero(GameWorld& world, int user)
{
    return og::mission::find_object(world, [user](const walker& w) {
        return !w.dead() && w.query_order() == Order::Living && w.user() == user;
    });
}

// Sets `w` on a cell of its level of the authority, centred on it.
void put_on_cell(screen& server, GameWorld& authority, walker& w, int cell_x, int cell_y)
{
    ScopedServerWorldContext in_server(server);
    MissionLevelScope in_level(og::mission::level_holding(authority, &w));
    w.setxy(static_cast<short>(cell_x * GRID_SIZE + GRID_SIZE / 2 - w.sizex() / 2),
            static_cast<short>(cell_y * GRID_SIZE + GRID_SIZE / 2 - w.sizey() / 2));
}

bool save_holds_guy_named(const SaveData& save, const std::string& name)
{
    for (const auto& member : save.team_list)
    {
        if (member != nullptr && member->name == name)
            return true;
    }
    return false;
}

// Where the cheat and replay tests set the seat's hero in the level above:
// open ground, away from its start marker, its foe and its stair.
inline constexpr short kHeroAboveX = 288;
inline constexpr short kHeroAboveY = 400;

// Presses the cheat key and `key` on view 0's seat the way viewscreen::input
// hands them to the cheat handler, with Switch Character pressed this frame
// or not (Cheat+Switch is the team hop).
void press_cheat(SDL_Keycode key, bool switch_pressed = false)
{
    screen& display = *og::runtime::current_session->myscreen_;
    viewscreen* const view = display.viewob[0].get();
    ASSERT_NE(nullptr, view);
    walker* control = view->control;
    ASSERT_NE(nullptr, control);
    SDL_Event ev{};
    ev.type = SDL_EVENT_KEY_DOWN;
    ev.key.key = key;
    PlayerInput pi;
    pi.held[static_cast<int>(InputAction::Cheat)] = true;
    pi.pressed[static_cast<int>(InputAction::SwitchChar)] = switch_pressed;
    handle_cheat_keys(control, 0, ev, pi, &display);
}

// The draw settings these tests read: the floor glide and the small hit
// point bars, on for the test and put back after it.
class DrawSettings
{
public:
    DrawSettings()
        : glide_(cfg.get_setting("effects", "floor_glide")),
          bars_(cfg.get_setting("effects", "mini_hp_bar"))
    {
        cfg.apply_setting("effects", "floor_glide", "on");
        cfg.apply_setting("effects", "mini_hp_bar", "on");
    }
    ~DrawSettings()
    {
        cfg.apply_setting("effects", "floor_glide", glide_.empty() ? "on" : glide_);
        cfg.apply_setting("effects", "mini_hp_bar", bars_.empty() ? "on" : bars_);
    }
    DrawSettings(const DrawSettings&) = delete;
    DrawSettings& operator=(const DrawSettings&) = delete;

private:
    std::string glide_;
    std::string bars_;
};

// Holds what the game writes to stderr for the test; take() hands it over
// and ends the capture, which the destructor ends otherwise.
class StderrCapture
{
public:
    StderrCapture() { ::testing::internal::CaptureStderr(); }
    ~StderrCapture()
    {
        if (!taken_)
            (void)::testing::internal::GetCapturedStderr();
    }
    std::string take()
    {
        taken_ = true;
        return ::testing::internal::GetCapturedStderr();
    }
    StderrCapture(const StderrCapture&) = delete;
    StderrCapture& operator=(const StderrCapture&) = delete;

private:
    bool taken_ = false;
};

// One frame of the game as the player sees it: the local transport shadow's
// tick, then the display drawn.
void play_frame(GameLoopFrameState& st)
{
    screen& s = *og::runtime::current_session->myscreen_;
    GameLoopDeps deps;
    deps.enable_render = false;
    deps.enable_event_poll = false;
    deps.enable_frame_timing = false;
    ASSERT_EQ(static_cast<int>(GameFrameResult::Continue),
              static_cast<int>(game_frame_with_result(s, st, deps)));
    s.redraw();
}

// Holds the seat's own key for walking right, as its player would, frame
// after frame until `done` answers true or `limit` frames have passed;
// answers the frames played.
int walk_right_until(GameLoopFrameState& st, int seat, const std::function<bool()>& done,
                     int limit)
{
    SessionKeyStateGuard keys;
    keys.set(static_cast<SDL_Keycode>(og::runtime::current_session->player_keys_[seat][KEY_RIGHT]),
             true);
    int frames = 0;
    while (!done() && frames < limit && !::testing::Test::HasFatalFailure())
    {
        play_frame(st);
        ++frames;
    }
    return frames;
}

// The floor glide's traces so far, for a failure's message.
std::string glide_traces()
{
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    std::string out;
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category == "effects" && entry.message.rfind("floor_glide", 0) == 0)
            out += entry.message + "\n";
    }
    return out;
}

// The hit point bars one pane draws when it is drawn again. The traces before
// it stay in the buffer, for a check of the whole walk.
int bars_drawn(viewscreen& pane)
{
    std::size_t from = 0;
    {
        std::lock_guard<std::mutex> lock(g_trace_mutex);
        from = g_trace_buffer.size();
    }
    pane.redraw(&og::runtime::current_session->myscreen_->level_runtime_data(), false);
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    int bars = 0;
    for (std::size_t i = from; i < g_trace_buffer.size(); ++i)
    {
        const TraceEntry& entry = g_trace_buffer[i];
        if (entry.category == "hp_bar" && entry.message.rfind("draw ", 0) == 0)
            ++bars;
    }
    return bars;
}

// The play mission with `extra` tiles laid over its levels' own (each
// against the level of that id), written over the files the fixture wrote.
bool write_play_mission_with(const std::vector<std::pair<int, Tile>>& extra)
{
    for (PlayLevel spec : play_levels())
    {
        for (const auto& [id, tile] : extra)
        {
            if (id == spec.id)
                spec.tiles.push_back(tile);
        }
        if (!write_play_level(spec))
            return false;
    }
    return true;
}

// The falling dust setting (it gates the fall cue), on for the test and put
// back after it.
class DustOn
{
public:
    DustOn() : dust_(cfg.get_setting("effects", "dust"))
    {
        cfg.apply_setting("effects", "dust", "on");
    }
    ~DustOn() { cfg.apply_setting("effects", "dust", dust_.empty() ? "on" : dust_); }
    DustOn(const DustOn&) = delete;
    DustOn& operator=(const DustOn&) = delete;

private:
    std::string dust_;
};

class SdlMission : public ::testing::Test
{
protected:
    og::test::ScopedCampaignMountState mount_restore_;
    std::unique_ptr<ScopedPlayMount> files_;
    int saved_difficulty_ = 0;
    short saved_respawn_mode_ = 0;  // a session setting that SaveData::reset keeps

    void SetUp() override
    {
        saved_difficulty_ = og::runtime::current_session->current_difficulty_;
        saved_respawn_mode_ = scr().save_data.respawn_mode;
        restore_default_campaigns();
        restore_default_settings();
#ifdef TESTING
        set_mounted_campaign_for_testing("");
#endif
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));
        files_ = std::make_unique<ScopedPlayMount>();
        ASSERT_TRUE(files_->mounted());
        ASSERT_TRUE(write_play_mission());
    }

    void TearDown() override
    {
        screen& s = scr();
        s.world().delete_objects();
        og::runtime::current_session->current_difficulty_ = saved_difficulty_;
        s.save_data.respawn_mode = saved_respawn_mode_;
        files_.reset();
    }

    static screen& scr() { return *og::runtime::current_session->myscreen_; }

    // A local game of the mission (one seat), four frames in, whose seat's
    // hero the authority has set in the level above; a frame later the
    // display shows it there.
    static void start_with_hero_above(GameLoopFrameState& st, screen*& server, walker*& hero)
    {
        write_company(scr());
        glad_init();
        ASSERT_TRUE(og::runtime::current_game_session != nullptr);
        og::runtime::GameSession& session = *og::runtime::current_game_session;
        ASSERT_TRUE(og::runtime::local_transport_active(session));
        server = og::runtime::local_transport_shadow_testing_server_screen(session);
        ASSERT_NE(nullptr, server);
        GameWorld& authority = server->world();
        ASSERT_EQ(4, og::mission::level_count(authority));
        for (int i = 0; i < 4; ++i)
            ASSERT_NO_FATAL_FAILURE(play_frame(st));
        hero = seat_hero(authority, 0);
        ASSERT_NE(nullptr, hero);
        ASSERT_EQ(&authority, og::mission::level_of(*hero));
        GameWorld& above = *og::mission::level_by_id(authority, kAbove);
        {
            ScopedServerWorldContext in_server(*server);
            ASSERT_TRUE(og::mission::move_now(*hero, above, kHeroAboveX, kHeroAboveY));
        }
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ASSERT_EQ(&above, og::mission::level_of(*hero));
        const viewscreen* const pane = scr().viewob[0].get();
        ASSERT_NE(nullptr, pane->control);
        ASSERT_EQ(hero->entity_id(), pane->control->entity_id());
        ASSERT_EQ(og::mission::level_by_id(scr().world(), kAbove),
                  og::mission::level_of(*pane->control))
            << "the display shows the hero in the level above";
    }

    static void end_game()
    {
        scr().world().end = 0;
        og::runtime::clear_local_transport_shadow(*og::runtime::current_game_session);
    }
};

}  // namespace

// The saved game's load gives every level of the mission the session's
// settings and scales the foe of every level to the difficulty once, before
// the first tick: an interior foe has the hit points of the entry level's
// identical foe.
// Break: the load scaling the entry level's walkers only.
TEST_F(SdlMission, the_saved_games_load_scales_the_foes_of_every_level_once)
{
    write_company(scr());
    og::runtime::current_session->current_difficulty_ = 2;  // 200 %
    scr().save_data.respawn_mode = 1;
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    ASSERT_EQ(kEntry, root.id);
    ASSERT_EQ(4, og::mission::level_count(root));
    ASSERT_EQ(200, root.difficulty);
    const float entry_hp = foe_in(root)->stats()->max_hitpoints();
    for (int index = 1; index < og::mission::level_count(root); ++index)
    {
        GameWorld& level = *og::mission::level_at(root, index);
        EXPECT_EQ(200, level.difficulty) << level.id;
        EXPECT_EQ(1, level.respawn_mode) << level.id;
        const walker* foe = foe_in(level);
        ASSERT_NE(nullptr, foe) << level.id;
        EXPECT_EQ(entry_hp, foe->stats()->max_hitpoints()) << level.id;
        EXPECT_EQ(foe->stats()->max_hitpoints(), foe->stats()->hitpoints()) << level.id;
    }

    // The same foe at the normal difficulty has half the hit points: each
    // level was scaled once, not once per pass.
    og::runtime::current_session->current_difficulty_ = 1;  // 100 %
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    ASSERT_EQ(4, og::mission::level_count(root));
    EXPECT_EQ(entry_hp / 2.0f, foe_in(root)->stats()->max_hitpoints());
    EXPECT_EQ(entry_hp / 2.0f,
              foe_in(*og::mission::level_by_id(root, kFar))->stats()->max_hitpoints());
}

// The sync from the save hands the session's settings to every level of a
// mission already loaded, not to the entry level alone.
// Break: screen::sync_world_from_save_data writing the entry level only.
TEST_F(SdlMission, the_sync_from_the_save_hands_the_settings_to_every_level)
{
    write_company(scr());
    scr().save_data.respawn_mode = 0;
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    ASSERT_EQ(4, og::mission::level_count(root));
    GameWorld& far = *og::mission::level_by_id(root, kFar);
    ASSERT_EQ(0, far.respawn_mode);
    ASSERT_EQ(0u, far.completed_levels.count(kNext));

    scr().save_data.respawn_mode = 1;
    scr().save_data.add_level_completed("gladiator", kNext);
    scr().sync_world_from_save_data();
    for (int index = 0; index < og::mission::level_count(root); ++index)
    {
        const GameWorld& level = *og::mission::level_at(root, index);
        EXPECT_EQ(1, level.respawn_mode) << level.id;
        EXPECT_EQ(1u, level.completed_levels.count(kNext)) << level.id;
    }
}

// The local game's authority loads the mission itself and is then seeded
// with the display's first keyframe, which carries every level: each foe of
// every level has the display's id and hit points, at the player's
// difficulty, and a foe the display has wounded and moved in an interior
// level is wounded and moved on the authority too.
// Break: apply_snapshot applying the entry level's records only (the
// authority's interior foes keep the hit points its own load gave them).
TEST_F(SdlMission, the_local_games_first_keyframe_seeds_every_level_of_the_authority)
{
    write_company(scr());
    og::runtime::current_session->current_difficulty_ = 2;  // 200 %
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    ASSERT_TRUE(og::runtime::local_transport_active(session));
    screen* server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& display = scr().world();
    ASSERT_EQ(4, og::mission::level_count(server->world()));
    ASSERT_EQ(4, og::mission::level_count(display));
    const float entry_hp = foe_in(display)->stats()->max_hitpoints();
    for (int index = 0; index < og::mission::level_count(display); ++index)
    {
        GameWorld& shown = *og::mission::level_at(display, index);
        const GameWorld& run = *og::mission::level_at(server->world(), index);
        ASSERT_EQ(shown.id, run.id);
        EXPECT_EQ(200, run.difficulty) << run.id;
        const walker* const foe = foe_in(shown);
        ASSERT_NE(nullptr, foe) << shown.id;
        EXPECT_EQ(entry_hp, foe->stats()->max_hitpoints()) << shown.id;
        const walker* const twin = run.find_by_id(foe->entity_id());
        ASSERT_NE(nullptr, twin) << "the authority runs the display's foe of level " << run.id;
        EXPECT_EQ(foe->stats()->max_hitpoints(), twin->stats()->max_hitpoints()) << run.id;
        EXPECT_EQ(foe->stats()->hitpoints(), twin->stats()->hitpoints()) << run.id;
    }

    // The next round's install seeds the authority again from the display.
    walker* const far_foe = foe_in(*og::mission::level_by_id(display, kFar));
    const std::uint32_t far_id = far_foe->entity_id();
    far_foe->stats()->set_hitpoints(37.0f);
    far_foe->setxy(static_cast<short>(far_foe->xpos() + GRID_SIZE),
                   static_cast<short>(far_foe->ypos() + GRID_SIZE));
    og::runtime::reset_local_transport_shadow(session, scr());
    server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    const walker* const seeded =
        og::mission::level_by_id(server->world(), kFar)->find_by_id(far_id);
    ASSERT_NE(nullptr, seeded);
    EXPECT_EQ(37.0f, seeded->stats()->hitpoints());
    EXPECT_EQ(far_foe->xpos(), seeded->xpos());
    EXPECT_EQ(far_foe->ypos(), seeded->ypos());

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
}

// A replay of a mission plays back at the difficulty it was recorded at,
// whatever the session's is now: every level holds it, and each level's foe
// stands as recorded, scaled once at that difficulty, the wounded one of the
// level above wounded.
// Break: apply_snapshot applying the entry level's records only (the foe
// above stands unwounded, as the playback's own load placed it).
TEST_F(SdlMission, a_replay_of_a_mission_plays_back_every_level_at_the_recorded_difficulty)
{
    write_company(scr());
    og::runtime::current_session->current_difficulty_ = 2;  // 200 %
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    ASSERT_EQ(4, og::mission::level_count(root));
    const float recorded_max = foe_in(root)->stats()->max_hitpoints();
    walker* const wounded = foe_in(*og::mission::level_by_id(root, kAbove));
    ASSERT_NE(nullptr, wounded);
    wounded->stats()->set_hitpoints(41.0f);
    const std::uint32_t wounded_id = wounded->entity_id();

    og::runtime::begin_replay_recording(scr());
    ASSERT_TRUE(og::runtime::current_session->replay_recorder_.has_value());
    const std::vector<std::uint8_t> bytes =
        og::runtime::current_session->replay_recorder_->serialize();
    og::runtime::current_session->replay_recorder_.reset();
    og::sim::ReplayPlayer player;
    og::sim::ReplayIoError io_error = og::sim::ReplayIoError::None;
    ASSERT_TRUE(player.load_bytes(bytes, &io_error));
    ASSERT_EQ(200, player.header().difficulty);

    og::runtime::current_session->current_difficulty_ = 1;  // 100 %
    ASSERT_TRUE(og::runtime::initialize_replay_screen(scr(), player));
    og::runtime::current_session->replay_playback_active_ = false;
    GameWorld& played = scr().world();
    ASSERT_EQ(4, og::mission::level_count(played));
    for (int index = 0; index < og::mission::level_count(played); ++index)
    {
        const GameWorld& level = *og::mission::level_at(played, index);
        EXPECT_EQ(200, level.difficulty) << level.id;
        const walker* const foe = foe_in(level);
        ASSERT_NE(nullptr, foe) << level.id;
        EXPECT_EQ(recorded_max, foe->stats()->max_hitpoints()) << level.id;
    }
    const walker* const replayed =
        og::mission::level_by_id(played, kAbove)->find_by_id(wounded_id);
    ASSERT_NE(nullptr, replayed);
    EXPECT_EQ(41.0f, replayed->stats()->hitpoints());
}

// A hosted game that adopts a staged mission writes the host's team and
// cadence into the staged entry level; every other level of the mission
// holds them too.
// Break: the adoption writing the entry level only.
TEST_F(SdlMission, a_hosted_game_that_adopts_a_staged_mission_hands_the_hosts_settings_to_every_level)
{
    write_company(scr());
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    scr().world().my_team = 2;
    scr().world().timer_wait = 9;

    og::sim::LobbyCharacterData character;
    character.guy_id = 100;
    character.name = "Staged";
    character.family = FAMILY_SOLDIER;
    character.level = 3;
    character.teamnum = 0;
    og::server::MatchStageInputs inputs;
    inputs.equivalent.current_campaign = "gladiator";
    inputs.equivalent.scen_num = static_cast<std::int16_t>(kEntry);
    inputs.equivalent.numplayers = 1;
    inputs.equivalent.team_list = {og::sim::LobbyCharacterSlot{.slot_index = 0u, .character = character}};
    inputs.difficulty = 1;
    inputs.match_seed = 1234u;
    og::server::MatchStageConfig stage_config;
    stage_config.networked = false;
    og::server::MatchStage stage(stage_config);
    stage.observe_inputs(inputs, og::server::stage_clock_now_ms());
    ASSERT_EQ(og::server::StageStatus::Staged, stage.status());
    ASSERT_EQ(4, og::mission::level_count(*stage.world()));
    ASSERT_EQ(0, og::mission::level_by_id(*stage.world(), kFar)->my_team);

    auto server_transport = og::sim::InProcessTransport::create_server();
    auto host_client = server_transport->create_client_transport();
    const std::vector<og::sim::LobbyPlayerBinding> bindings = {
        og::sim::LobbyPlayerBinding{
            .peer_id = host_client->local_peer_id(), .player_index = 0u, .team = 0},
    };
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    og::runtime::reset_network_host_transport_shadow(session, scr(), server_transport, host_client,
                                                     bindings, &stage);
    ASSERT_TRUE(og::runtime::local_transport_active(session));
    ASSERT_EQ(og::server::StageStatus::Empty, stage.status()) << "the stage was adopted";
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    ASSERT_EQ(2, authority.my_team);
    for (int index = 1; index < og::mission::level_count(authority); ++index)
    {
        const GameWorld& level = *og::mission::level_at(authority, index);
        EXPECT_EQ(2, level.my_team) << level.id;
        EXPECT_EQ(9, level.timer_wait) << level.id;
    }

    og::runtime::clear_local_transport_shadow(session);
}

// A mission already won loads with the foes of every level gone and every
// exit pad and member of the team kept.
// Break: the completed-level purge sweeping the entry level only.
TEST_F(SdlMission, a_completed_mission_loads_with_the_foes_of_every_level_purged)
{
    write_company(scr());
    scr().save_data.add_level_completed("gladiator", kEntry);
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    ASSERT_EQ(4, og::mission::level_count(root));
    int team = 0;
    int pads = 0;
    for (int index = 0; index < og::mission::level_count(root); ++index)
    {
        GameWorld& level = *og::mission::level_at(root, index);
        for (const auto& uptr : level.oblist)
        {
            if (uptr->query_order() != Order::Living)
                continue;
            if (uptr->team_num() == 1)
            {
                EXPECT_TRUE(uptr->dead()) << level.id;
            }
            else if (!uptr->dead())
            {
                ++team;
            }
        }
        for (const auto& uptr : level.fxlist)
        {
            if (uptr->family() == FAMILY_EXIT && !uptr->dead())
                ++pads;
        }
    }
    EXPECT_EQ(4, team);
    EXPECT_EQ(3, pads);
}

// The display damages a tile in the level of the mission the server damaged
// it in: a blast in the level below chars that level's grass and leaves the
// entry level's same cell as it was; a level the mission lacks damages none.
// Break: the dispatch damaging the entry level's tile (screen::damage_tile).
TEST_F(SdlMission, a_tile_damaged_in_an_interior_level_is_damaged_there_on_the_display)
{
    write_company(scr());
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    ASSERT_EQ(4, og::mission::level_count(root));
    GameWorld& below = *og::mission::level_by_id(root, kBelow);
    constexpr int kCellX = 5;
    constexpr int kCellY = 5;
    std::vector<unsigned char> before;
    for (int index = 0; index < og::mission::level_count(root); ++index)
    {
        GameWorld& level = *og::mission::level_at(root, index);
        const std::size_t cell = static_cast<std::size_t>(kCellY * level.grid.w + kCellX);
        level.grid.data[cell] = PIX_GRASS2;
        if (level.decor.valid())
            level.decor.data[cell] = DECOR_NONE;
        before.push_back(level.grid.data[cell]);
    }

    og::sim::GameFlowEventBatch batch;
    og::sim::Event blast;
    blast.kind = og::sim::EventKind::DamageTile;
    blast.a = static_cast<std::uint32_t>(kCellX * GRID_SIZE + 3);
    blast.b = static_cast<std::uint32_t>(kCellY * GRID_SIZE + 3);
    blast.level = static_cast<std::uint8_t>(og::mission::index_of(below));
    batch.events.push_back(blast);
    og::sim::Event outside = blast;
    outside.level = 9;
    batch.events.push_back(outside);
    scr().dispatch_game_flow_events(batch);

    for (int index = 0; index < og::mission::level_count(root); ++index)
    {
        const GameWorld& level = *og::mission::level_at(root, index);
        const unsigned char tile =
            level.grid.data[static_cast<std::size_t>(kCellY * level.grid.w + kCellX)];
        if (&level == &below)
            EXPECT_EQ(PIX_GRASS1_DAMAGED, tile) << "the level the blast was in";
        else
            EXPECT_EQ(before[static_cast<std::size_t>(index)], tile) << level.id;
    }
}

// The game start loads the company into the mission and runs it through the
// local transport shadow, for two players with a pane each. The authority
// holds every level; the first player's hero, walking onto the up stair, is
// in the level above, latched on the paired stair, while the frames go on.
// The display follows it: the first pane's character is that hero, with its
// guy, in the display's level above, and the pane draws that level, gliding
// up the stair (no frame showed the hero on the stair it took), while the
// second pane, whose hero stayed,
// draws the entry level. A wounded foe sent up the stair after the hero is
// drawn on the pane that shows the level above and not on the other, and on
// both once the second hero, set on the stair, has been carried up after it,
// its pane gliding up the stair too. The foe strikes a hero there. No guy
// goes missing and no damage number loses its owner on the way.
// Breaks: the root's tick running the entry level alone (the move the stair
// asks for is never applied); a pane drawing the entry level whatever level
// holds its character (viewscreen::shown_level); the display reading the
// kind of a move from the tiles around the cell the walker was last seen on
// (the second pane cuts); the display attaching a damage number to an owner
// of its entry level only (the hit's number is dropped as having no owner).
TEST_F(SdlMission, the_local_game_loop_carries_a_hero_up_the_stair)
{
    live_game::build_save(&scr(), "gladiator", kEntry, 2,
                          {FAMILY_SOLDIER, FAMILY_SOLDIER, FAMILY_SOLDIER, FAMILY_SOLDIER}, 6);
    DrawSettings draw_settings;
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    ASSERT_TRUE(og::runtime::local_transport_active(session));
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(kEntry, authority.id);
    ASSERT_EQ(4, og::mission::level_count(authority));
    GameWorld& above = *og::mission::level_by_id(authority, kAbove);
    GameWorld& display = scr().world();
    ASSERT_EQ(4, og::mission::level_count(display));
    GameWorld* const shown_above = og::mission::level_by_id(display, kAbove);
    ASSERT_EQ(2, scr().numviews);
    viewscreen* const first = scr().viewob[0].get();
    viewscreen* const second = scr().viewob[1].get();
    StderrCapture captured;

    GameLoopFrameState st;
    for (int i = 0; i < 4; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st));

    walker* const hero = seat_hero(authority, 0);
    walker* const other = seat_hero(authority, 1);
    ASSERT_NE(nullptr, hero);
    ASSERT_NE(nullptr, other);
    // The first player walks onto the up stair from the cell beside it.
    put_on_cell(*server, authority, *hero, kStairUpX - 1, kStairUpY);
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    // The frames a hero walking from the cell beside the stair takes to
    // reach it (measured): the stair carries it the tick its step gets there.
    constexpr int kStepsOntoTheStair = 4;
    // A damage number the display could not attach to its owner, latched
    // before each clear of the traces and read at the end.
    bool owner_lost = trace_contains("damage_numbers", "drop unknown owner");
    trace_clear();
    int frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &above; }, 20);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&above, og::mission::level_of(*hero)) << "after " << frames << " frames";
    EXPECT_LE(frames, kStepsOntoTheStair)
        << "the stair takes the hero the tick its step reaches it";
    EXPECT_EQ(std::make_pair(kStairUpX, kStairUpY), centre(*hero));
    EXPECT_TRUE(hero->stair_latched_on(kStairUpX, kStairUpY));

    // The display follows the hero up.
    ASSERT_NE(nullptr, first->control);
    EXPECT_EQ(hero->entity_id(), first->control->entity_id());
    EXPECT_EQ(shown_above, og::mission::level_of(*first->control));
    ASSERT_NE(nullptr, first->control->myguy);
    ASSERT_NE(nullptr, hero->myguy);
    EXPECT_EQ(hero->myguy->name, first->control->myguy->name);
    EXPECT_TRUE(save_holds_guy_named(scr().save_data, first->control->myguy->name))
        << first->control->myguy->name;
    EXPECT_EQ(og::mission::index_of(*shown_above), first->shown_level_);
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=1 from=1 to=2"))
        << "the pane glides up the stair\n" << glide_traces();
    ASSERT_NE(nullptr, second->control);
    EXPECT_EQ(other->entity_id(), second->control->entity_id());
    EXPECT_EQ(0, second->shown_level_) << "the second hero stayed in the entry level";

    for (int i = 0; i < 30; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st)) << "frame " << i << " after the stair";
    EXPECT_EQ(&above, og::mission::level_of(*hero));
    EXPECT_EQ(og::mission::index_of(*shown_above), first->shown_level_);
    EXPECT_EQ(0, second->shown_level_);

    // A wounded foe follows the hero up the stair. The heroes are made too
    // strong for its blows to show a bar of their own.
    walker* const foe = foe_in(authority);
    ASSERT_NE(nullptr, foe);
    for (walker* const strong : {hero, other})
    {
        strong->stats()->set_max_hitpoints(30000.0f);
        strong->stats()->set_hitpoints(30000.0f);
    }
    foe->stats()->set_hitpoints(foe->stats()->max_hitpoints() / 2.0f);
    live_game::stop_hp_regen(foe);
    put_on_cell(*server, authority, *foe, kStairUpX, kStairUpY);
    frames = 0;
    while (og::mission::level_of(*foe) != &above && frames < 10)
    {
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ++frames;
    }
    ASSERT_EQ(&above, og::mission::level_of(*foe)) << "after " << frames << " frames";
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    const walker* const shown_foe = og::mission::find_by_id(display, foe->entity_id());
    ASSERT_NE(nullptr, shown_foe);
    EXPECT_EQ(shown_above, og::mission::level_of(*shown_foe));
    EXPECT_EQ(1, bars_drawn(*first)) << "the pane that shows the level above draws the foe";
    EXPECT_EQ(0, bars_drawn(*second)) << "the pane that shows the entry level does not";

    put_on_cell(*server, authority, *other, kStairUpX, kStairUpY);
    frames = 0;
    owner_lost = owner_lost || trace_contains("damage_numbers", "drop unknown owner");
    trace_clear();
    while (og::mission::level_of(*other) != &above && frames < 10)
    {
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ++frames;
    }
    ASSERT_EQ(&above, og::mission::level_of(*other)) << "after " << frames << " frames";
    EXPECT_LE(frames, 2) << "a seated hero set on the stair is carried at once";
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=1 from=1 to=2"))
        << "the second pane glides up the stair\n" << glide_traces();
    // The glide over, the second pane draws the level above as its own.
    frames = 0;
    while (second->floor_glide_frames_left() > 0 && frames < 20)
    {
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ++frames;
    }
    ASSERT_EQ(0, second->floor_glide_frames_left()) << "after " << frames << " frames";
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(og::mission::index_of(*shown_above), second->shown_level_);
    EXPECT_EQ(1, bars_drawn(*first));
    EXPECT_EQ(1, bars_drawn(*second)) << "both panes show the level above, and the foe in it";

    // The foe strikes a hero in the level above; the hit's damage number
    // reaches the display, which finds its owner in its own level above.
    const auto struck = [&] {
        return hero->stats()->hitpoints() < 30000.0f || other->stats()->hitpoints() < 30000.0f;
    };
    frames = 0;
    while (!struck() && frames < 90)
    {
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ++frames;
    }
    ASSERT_TRUE(struck()) << "after " << frames << " frames";
    ASSERT_NO_FATAL_FAILURE(play_frame(st));

    const std::string err = captured.take();
    EXPECT_EQ(std::string::npos, err.find("apply_snapshot: missing guy")) << err;
    owner_lost = owner_lost || trace_contains("damage_numbers", "drop unknown owner");
    EXPECT_FALSE(owner_lost) << "a damage number lost its owner on the way";

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
}

// A hero that falls through the entry level's hole is shown the level below,
// the pane gliding down with it; on the exit pad there it is shown the fourth
// level at once, a cut, as the fourth level is in no stack of the others.
// Break: a pane drawing the entry level whatever level holds its character
// (viewscreen::shown_level).
TEST_F(SdlMission, the_display_follows_a_hero_down_the_hole_and_through_a_pad)
{
    write_company(scr());
    DrawSettings draw_settings;
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    GameWorld& below = *og::mission::level_by_id(authority, kBelow);
    GameWorld& far = *og::mission::level_by_id(authority, kFar);
    GameWorld& display = scr().world();
    GameWorld* const shown_below = og::mission::level_by_id(display, kBelow);
    GameWorld* const shown_far = og::mission::level_by_id(display, kFar);
    viewscreen* const pane = scr().viewob[0].get();

    GameLoopFrameState st;
    for (int i = 0; i < 4; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
    walker* const hero = seat_hero(authority, 0);
    ASSERT_NE(nullptr, hero);
    EXPECT_EQ(0, pane->shown_level_);

    // The player walks into the hole from the cell beside it.
    put_on_cell(*server, authority, *hero, kHoleX - 1, kHoleY);
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    trace_clear();
    int frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &below; }, 30);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&below, og::mission::level_of(*hero)) << "after " << frames << " frames";
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    ASSERT_NE(nullptr, pane->control);
    EXPECT_EQ(hero->entity_id(), pane->control->entity_id());
    EXPECT_EQ(shown_below, og::mission::level_of(*pane->control));
    EXPECT_EQ(og::mission::index_of(*shown_below), pane->shown_level_);
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=2 from=1 to=0"))
        << "the pane glides down with the fall\n" << glide_traces();

    // The exit pad of the level below leads to the fourth level.
    for (int i = 0; i < 20; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st)) << "the glide ends";
    {
        ScopedServerWorldContext in_server(*server);
        MissionLevelScope in_below(below);
        hero->setxy(static_cast<short>(kPadToFarX - hero->sizex() - 4), kPadToFarY);
    }
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    trace_clear();
    frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &far; }, 40);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&far, og::mission::level_of(*hero)) << "after " << frames << " frames";
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(shown_far, og::mission::level_of(*pane->control));
    EXPECT_EQ(og::mission::index_of(*shown_far), pane->shown_level_);
    EXPECT_FALSE(trace_contains("effects", "floor_glide start")) << "a pad cuts";
    EXPECT_EQ(0, pane->floor_glide_frames_left());
    EXPECT_EQ(0, pane->current_floor_) << "the fourth level is a stack of one";

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
}

// A hero takes the entry level's down stair from the cell beside it, and the
// cell of the level below under the stair is a wall: the stair's landing
// search puts it on the nearest clear cell, one row up and one column left,
// which in the entry level is a hole's air, beside the cell it was last seen
// on. Seen from the tiles, that is a fall through that air; the move itself
// was a stair step, and the pane glides as a stair step, with no fall cue.
// Break: the display reading the kind of a move from the tiles around the
// cell the walker left (the pane glides a fall and plays the fall cue).
TEST_F(SdlMission, a_stair_step_nudged_beside_a_hole_glides_as_a_stair_step)
{
    ASSERT_TRUE(write_play_mission_with({{kEntry, {kStairBackX - 1, kStairBackY - 1, PIX_AIR}},
                                         {kBelow, {kStairBackX, kStairBackY, PIX_WALL2}}}));
    write_company(scr());
    DrawSettings draw_settings;
    DustOn dust;
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    GameWorld& below = *og::mission::level_by_id(authority, kBelow);
    viewscreen* const pane = scr().viewob[0].get();

    GameLoopFrameState st;
    for (int i = 0; i < 4; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
    walker* const hero = seat_hero(authority, 0);
    ASSERT_NE(nullptr, hero);
    put_on_cell(*server, authority, *hero, kStairBackX - 1, kStairBackY);
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    trace_clear();
    const int frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &below; }, 20);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&below, og::mission::level_of(*hero)) << "after " << frames << " frames";
    ASSERT_EQ(std::make_pair(kStairBackX - 1, kStairBackY - 1), centre(*hero))
        << "nudged onto the cell under the entry level's air";

    ASSERT_NE(nullptr, pane->control);
    EXPECT_EQ(hero->entity_id(), pane->control->entity_id());
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=1 from=1 to=0"))
        << "the pane glides down the stair\n" << glide_traces();
    EXPECT_EQ(1, pane->floor_glide_cause()) << "a stair step";
    EXPECT_EQ(0u, effects_fall_cue_frames_left(hero->entity_id())) << "no fall cue for a stair";

    end_game();
}

// A hero walks into the entry level's hole from the cell beside it, and the
// cell of the level below under the hole is a wall: the fall's landing search
// puts it on the nearest clear cell, one row up and one column left, which in
// the entry level is an up stair, beside the cell it was last seen on. Seen
// from the tiles, that is a stair step; the move itself was a fall, and the
// pane glides as a fall, the fall cue playing where it landed.
// Break: the display reading the kind of a move from the tiles around the
// cell the walker left (the pane glides a stair step, with no fall cue).
TEST_F(SdlMission, a_fall_nudged_under_a_stair_glides_as_a_fall)
{
    ASSERT_TRUE(write_play_mission_with({{kEntry, {kHoleX - 1, kHoleY - 1, PIX_ZSTAIR_UP}},
                                         {kBelow, {kHoleX, kHoleY, PIX_WALL2}}}));
    write_company(scr());
    DrawSettings draw_settings;
    DustOn dust;
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    GameWorld& below = *og::mission::level_by_id(authority, kBelow);
    viewscreen* const pane = scr().viewob[0].get();

    GameLoopFrameState st;
    for (int i = 0; i < 4; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
    walker* const hero = seat_hero(authority, 0);
    ASSERT_NE(nullptr, hero);
    put_on_cell(*server, authority, *hero, kHoleX - 1, kHoleY);
    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    trace_clear();
    const int frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &below; }, 30);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&below, og::mission::level_of(*hero)) << "after " << frames << " frames";
    ASSERT_EQ(std::make_pair(kHoleX - 1, kHoleY - 1), centre(*hero))
        << "nudged onto the cell under the entry level's stair";

    ASSERT_NE(nullptr, pane->control);
    EXPECT_EQ(hero->entity_id(), pane->control->entity_id());
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=2 from=1 to=0"))
        << "the pane glides down with the fall\n" << glide_traces();
    EXPECT_EQ(2, pane->floor_glide_cause()) << "a fall";
    EXPECT_GT(effects_fall_cue_frames_left(hero->entity_id()), 0u) << "the fall cue plays";

    end_game();
}

// A pad, a script's move and a move nothing tells of (a hero's respawn at
// home is one) between two levels of one stack cut: the pane shows the level
// the hero came to at once, with no glide and no fall cue, whatever lies
// beside the cell it left (the entry level's hole, its up stair). A move
// nothing tells of holds the pane's level for the frame that shows it, until
// the mission's next tick shows no word came.
// Break: a pad or a script's move read as a stair step or a fall (the pane
// glides), or a move nothing tells of read as one.
TEST_F(SdlMission, a_pad_a_scripts_move_and_an_untold_move_between_stack_neighbours_cut)
{
    write_company(scr());
    DrawSettings draw_settings;
    DustOn dust;
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    viewscreen* const pane = scr().viewob[0].get();

    GameLoopFrameState st;
    for (int i = 0; i < 4; ++i)
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
    walker* const hero = seat_hero(authority, 0);
    ASSERT_NE(nullptr, hero);

    struct Case
    {
        const char* name;
        int cell_x; // the entry level's cell it leaves from
        int cell_y;
        int to;     // the level it goes to
        int place;  // that level's place in the stack
        std::optional<og::mission::TransferKind> told;
    };
    const Case cases[] = {
        {"a pad down beside the hole", kHoleX - 1, kHoleY, kBelow, 0,
         og::mission::TransferKind::Pad},
        {"a script's move up beside the up stair", kStairUpX - 1, kStairUpY, kAbove, 2,
         og::mission::TransferKind::Script},
        {"a move nothing tells of, down beside the hole", kHoleX - 1, kHoleY, kBelow, 0,
         std::nullopt},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        if (og::mission::level_of(*hero) != &authority)
        {
            ScopedServerWorldContext in_server(*server);
            ASSERT_TRUE(og::mission::move_now(*hero, authority, hero->xpos(), hero->ypos()));
        }
        put_on_cell(*server, authority, *hero, c.cell_x, c.cell_y);
        for (int i = 0; i < 20; ++i)
            ASSERT_NO_FATAL_FAILURE(play_frame(st)) << "the pane settles in the entry level";
        ASSERT_EQ(1, pane->current_floor_) << "the entry level, between the two others";
        ASSERT_EQ(0, pane->floor_glide_frames_left());

        GameWorld& target = *og::mission::level_by_id(authority, c.to);
        trace_clear();
        {
            ScopedServerWorldContext in_server(*server);
            if (c.told.has_value())
                ASSERT_TRUE(og::mission::request_transfer(*hero, target, hero->xpos(),
                                                          hero->ypos(), *c.told));
            else
                ASSERT_TRUE(og::mission::move_now(*hero, target, hero->xpos(), hero->ypos()));
        }
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ASSERT_EQ(&target, og::mission::level_of(*hero));
        if (!c.told.has_value())
        {
            EXPECT_EQ(1, pane->current_floor_) << "the pane holds its level for word";
            EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=1 to=0"))
                << glide_traces();
            ASSERT_NO_FATAL_FAILURE(play_frame(st));
        }
        else
        {
            EXPECT_FALSE(trace_contains("effects", "floor_glide wait"))
                << "the local game takes a tick's snapshot and its events in one frame";
        }
        EXPECT_EQ(c.place, pane->current_floor_) << glide_traces();
        EXPECT_EQ(0, pane->floor_glide_frames_left());
        EXPECT_TRUE(trace_contains("effects", "floor_glide snap kind=2")) << glide_traces();
        EXPECT_FALSE(trace_contains("effects", "floor_glide start")) << glide_traces();
        EXPECT_EQ(0u, effects_fall_cue_frames_left(hero->entity_id()));
    }

    end_game();
}

// The level browser (SET LEVEL, the editor's Load and Save As) and the
// PROGRESS report count the foes of every level of the mission a row starts,
// and its Exits line lists the pads, in any of its levels, that lead out of
// it: here one foe in each of the four levels, and the fourth level's pad out
// to the level after the entry level. The pads between the mission's levels
// are doors, not exits.
// Break: getLevelStats walking the entry level's own lists (one foe, no exit).
TEST_F(SdlMission, the_level_browser_counts_the_foes_and_lists_the_exits_of_every_level)
{
    LevelRuntimeData entry(kEntry, false, &sdl_level_data_hooks());
    ASSERT_TRUE(entry.load());
    ASSERT_EQ(4, og::mission::level_count(entry.world()));
    int max_level = 0;
    float average_level = 0.0f;
    int foes = 0;
    float difficulty = 0.0f;
    std::list<int> exits;
    getLevelStats(entry, &max_level, &average_level, &foes, &difficulty, exits);
    EXPECT_EQ(4, foes) << "one foe in each level of the mission";
    EXPECT_EQ(kFoeLevel, max_level);
    EXPECT_FLOAT_EQ(static_cast<float>(kFoeLevel), average_level);
    EXPECT_FLOAT_EQ(static_cast<float>(4 * 3 * kFoeLevel), difficulty)
        << "three points a level for each foe of the mission";
    EXPECT_EQ(std::list<int>({kNext}), exits)
        << "the pad out of the mission, in its fourth level, and no door";
}

// Under the Mountain (westlands 6) keeps all 21 of its foes and both of its
// ways out (to levels 8 and 9) in its two interior levels: the browser shows
// what it showed before the level was a mission.
// Break: getLevelStats walking the entry level's own lists (Enemies: 0, no
// Exits line).
TEST(SdlMissionScreens, the_level_browser_shows_the_foes_and_exits_of_under_the_mountain)
{
    og::test::ScopedCampaignMountState mount_restore;
    ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("westlands"));
    LevelRuntimeData mission(6, false, &sdl_level_data_hooks());
    ASSERT_TRUE(mission.load());
    ASSERT_EQ(3, og::mission::level_count(mission.world()));
    int max_level = 0;
    float average_level = 0.0f;
    int foes = 0;
    float difficulty = 0.0f;
    std::list<int> exits;
    getLevelStats(mission, &max_level, &average_level, &foes, &difficulty, exits);
    EXPECT_EQ(21, foes);
    EXPECT_GT(max_level, 0);
    EXPECT_GT(average_level, 0.0f);
    EXPECT_GT(difficulty, 0.0f);
    EXPECT_EQ(std::list<int>({8, 9}), exits);
}

// The scenario roster of Under the Mountain (VIEW SCENARIO and the camp's
// report, in every client) lists the 21 foes and the generator its two
// interior levels hold, as it listed them before the level was a mission.
// Break: the roster's row scan walking the entry level's list only (no foe
// row and no generator row).
TEST(SdlMissionScreens, the_scenario_roster_lists_the_foes_of_under_the_mountain)
{
    og::test::ScopedCampaignMountState mount_restore;
    ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("westlands"));
    LevelRuntimeData mission(6, false, &sdl_level_data_hooks());
    ASSERT_TRUE(mission.load());
    ASSERT_EQ(3, og::mission::level_count(mission.world()));
    SaveData save;
    const og::ui::ScenarioRosterReport report = og::ui::build_scenario_roster_report(
        nullptr, og::ui::StagePreviewStatus::None, save, &mission.world());
    int foes = 0;
    int generators = 0;
    for (const og::ui::ScenarioRosterRow& row : report.rows)
    {
        if (row.is_generator)
            generators += row.count;
        else if (row.team != 0)
            foes += row.count;
    }
    EXPECT_EQ(21, foes);
    EXPECT_EQ(1, generators);
}

// Cheat+T on a hero in the level above changes its shape in that level: its
// body stays filed in that level's collision map and the entry level's map
// never holds it, before the next tick or after.
// Break: the shape change run with the entry level as "the world" (the
// entry level's map files the hero at its spot in the level above).
TEST_F(SdlMission, the_shape_change_cheat_keeps_a_hero_in_the_level_it_stands_in)
{
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    GameWorld& above = *og::mission::level_by_id(authority, kAbove);
    ASSERT_EQ(0u, authority.myobmap->walker_to_pos.count(hero));
    ASSERT_EQ(1u, above.myobmap->walker_to_pos.count(hero));
    ASSERT_EQ(FAMILY_SOLDIER, static_cast<int>(hero->family()));

    press_cheat(SDLK_T);
    EXPECT_EQ((FAMILY_SOLDIER + 1) % NUM_FAMILIES, static_cast<int>(hero->family()));
    EXPECT_EQ(&above, og::mission::level_of(*hero));
    EXPECT_EQ(0u, authority.myobmap->walker_to_pos.count(hero))
        << "the entry level's collision map never files a hero of another level";
    EXPECT_EQ(1u, above.myobmap->walker_to_pos.count(hero));

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(0u, authority.myobmap->walker_to_pos.count(hero));
    EXPECT_EQ(1u, above.myobmap->walker_to_pos.count(hero));
    end_game();
}

// Cheat+F12 with the hero in the level above kills the foes of every level of
// the mission. The hero strikes the foe of its own level (a kill on its
// record); a foe of another level just dies.
// Breaks: the kill loop walking the entry level's list (the foes of the other
// three levels live); the hero striking every foe (four kills on its record).
TEST_F(SdlMission, the_kill_cheat_kills_the_foes_of_every_level_of_the_mission)
{
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    std::vector<std::uint32_t> foes;
    for (int index = 0; index < og::mission::level_count(authority); ++index)
    {
        const walker* const foe = foe_in(*og::mission::level_at(authority, index));
        ASSERT_NE(nullptr, foe) << "level " << index;
        ASSERT_FALSE(foe->dead());
        foes.push_back(foe->entity_id());
    }
    ASSERT_NE(nullptr, hero->myguy);
    const int kills_before = hero->myguy->kills;

    press_cheat(SDLK_F12);
    for (const std::uint32_t id : foes)
    {
        const walker* const foe = og::mission::find_by_id(authority, id);
        ASSERT_NE(nullptr, foe);
        EXPECT_NE(0, static_cast<int>(foe->death_called())) << "foe " << id << " dies";
        EXPECT_LE(foe->stats()->hitpoints(), 0.0f) << "foe " << id;
    }
    EXPECT_EQ(kills_before + 1, static_cast<int>(hero->myguy->kills))
        << "the hero strikes the foe of its own level only";
    EXPECT_FALSE(hero->dead());

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    for (const std::uint32_t id : foes)
    {
        const walker* const foe = og::mission::find_by_id(authority, id);
        EXPECT_TRUE(foe == nullptr || foe->dead()) << "foe " << id << " stays dead";
    }
    end_game();
}

// Cheat+F12 with the hero in the level above kills the foes of the other
// levels whose death leaves no stain (a skeleton, a ghost, a giant skeleton):
// each is dead at once, no level holds a foe any more, and after the next
// tick the mission waits for its way out.
// Break: a foe of another level given its death effects without being marked
// dead (the three stay alive, the mission counts three foes and is not
// cleared).
TEST_F(SdlMission, the_kill_cheat_kills_a_foe_that_leaves_no_stain_in_another_level)
{
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    const std::vector<std::pair<int, int>> stainless = {
        {kEntry, FAMILY_SKELETON}, {kBelow, FAMILY_GHOST}, {kFar, FAMILY_GIANT_SKELETON}};
    std::vector<walker*> foes;
    for (const auto& [id, family] : stainless)
    {
        GameWorld& level = *og::mission::level_by_id(authority, id);
        walker* const foe = foe_in(level);
        ASSERT_NE(nullptr, foe) << "level " << id;
        {
            ScopedServerWorldContext in_server(*server);
            MissionLevelScope in_level(level);
            foe->transform_to(Order::Living, family);
        }
        ASSERT_EQ(family, static_cast<int>(foe->family()));
        ASSERT_EQ(1, static_cast<int>(foe->team_num()));
        foes.push_back(foe);
    }
    ASSERT_EQ(4, authority.remaining_foes(hero)) << "one foe in each level";

    press_cheat(SDLK_F12);
    for (const walker* const foe : foes)
        EXPECT_TRUE(foe->dead()) << "family " << static_cast<int>(foe->family());
    EXPECT_EQ(0, authority.remaining_foes(hero)) << "no level holds a foe";

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(1, authority.level_done) << "the mission waits for its way out";
    end_game();
}

// Cheat+F2 with the hero in the level above makes the shield in that level,
// owned by the hero, and it is still there guarding him a tick later.
// Break: the shield made in the entry level (no owner there; it dies on its
// first turn).
TEST_F(SdlMission, the_shield_cheat_guards_a_hero_in_the_level_above)
{
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    GameWorld& above = *og::mission::level_by_id(authority, kAbove);
    const auto shield_in = [](const GameWorld& level) -> walker* {
        for (const auto& uptr : level.oblist)
        {
            if (uptr->family() == FAMILY_MAGIC_SHIELD && uptr->query_order() == Order::FX)
                return uptr.get();
        }
        return nullptr;
    };
    ASSERT_EQ(nullptr, shield_in(authority));
    ASSERT_EQ(nullptr, shield_in(above));

    press_cheat(SDLK_F2);
    EXPECT_EQ(nullptr, shield_in(authority)) << "no shield in the entry level";
    walker* const shield = shield_in(above);
    ASSERT_NE(nullptr, shield) << "the shield is made in the hero's level";
    EXPECT_EQ(hero, shield->owner());
    const std::uint32_t shield_id = shield->entity_id();

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    const walker* const kept = og::mission::find_by_id(authority, shield_id);
    ASSERT_NE(nullptr, kept) << "the shield outlasts the tick";
    EXPECT_FALSE(kept->dead());
    EXPECT_EQ(hero, kept->owner());
    end_game();
}

// Cheat+Switch with the hero in the level above takes the next team's body
// in that level first: the foe of the level above, not the entry level's.
// The team it lands on is the mission's, on the entry level and in the save.
// Break: the hop scanning the entry level first (it takes the entry level's
// foe).
TEST_F(SdlMission, the_team_hop_cheat_takes_a_body_in_the_heros_own_level_first)
{
    const short saved_save_team = scr().save_data.my_team;
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    walker* const target = foe_in(*og::mission::level_by_id(authority, kAbove));
    ASSERT_NE(nullptr, target);
    ASSERT_NE(foe_in(authority), target);
    og::sim::GameServer* const game_server =
        og::runtime::local_transport_shadow_testing_server(*og::runtime::current_game_session);
    ASSERT_NE(nullptr, game_server);

    // A frame with Switch released first frees the hop's debounce.
    press_cheat(SDLK_UNKNOWN, false);
    press_cheat(SDLK_UNKNOWN, true);
    EXPECT_EQ(target, game_server->player_control(0));
    EXPECT_EQ(0, static_cast<int>(target->user()));
    EXPECT_EQ(-1, static_cast<int>(hero->user()));
    EXPECT_EQ(1, server->save_data.my_team);
    EXPECT_EQ(1, authority.my_team);

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(1, authority.my_team) << "the team stays the mission's after the tick";
    ASSERT_NE(nullptr, scr().viewob[0]->control);
    EXPECT_EQ(target->entity_id(), scr().viewob[0]->control->entity_id())
        << "view 0 follows the seat to the new body";

    press_cheat(SDLK_UNKNOWN, false);
    end_game();
    scr().save_data.my_team = saved_save_team;
    scr().world().my_team = saved_save_team;
}

// Cheat+F1 with the hero in the level above still freezes the mission: the
// freeze is the mission's state, held by the entry level.
// Break: running the whole cheat as the hero's level (the scope hands the
// state back over the entry level's and the freeze is lost).
TEST_F(SdlMission, the_freeze_cheat_freezes_the_mission_with_the_hero_in_the_level_above)
{
    GameLoopFrameState st;
    screen* server = nullptr;
    walker* hero = nullptr;
    ASSERT_NO_FATAL_FAILURE(start_with_hero_above(st, server, hero));
    GameWorld& authority = server->world();
    ASSERT_EQ(0, authority.enemy_freeze);

    press_cheat(SDLK_F1);
    EXPECT_EQ(50, authority.enemy_freeze);
    EXPECT_EQ(1, static_cast<int>(authority.current_palette_id));

    ASSERT_NO_FATAL_FAILURE(play_frame(st));
    EXPECT_EQ(49, authority.enemy_freeze) << "the mission's freeze counts down";
    EXPECT_EQ(49, scr().world().enemy_freeze) << "and the display shows it";
    end_game();
    scr().world().current_palette_id = 0;
    set_palette(scr().ourpalette);
}

// A replay whose opening state holds the seat's hero in the level above binds
// the seat to that hero, though an unseated teammate stands in the entry
// level: one walker carries the seat, and the view follows it.
// Break: the bound-hero search reading the entry level only (the teammate
// is given the seat too).
TEST_F(SdlMission, a_replay_binds_the_seat_to_its_recorded_hero_in_the_level_above)
{
    write_company(scr());
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    GameWorld& root = scr().world();
    walker* const hero = seat_hero(root, 0);
    ASSERT_NE(nullptr, hero);
    ASSERT_EQ(&root, og::mission::level_of(*hero));
    const auto unseated_teammate = [](const GameWorld& level) {
        for (const auto& uptr : level.oblist)
        {
            if (!uptr->dead() && uptr->query_order() == Order::Living && uptr->team_num() == 0 &&
                uptr->user() == -1)
                return true;
        }
        return false;
    };
    ASSERT_TRUE(unseated_teammate(root));
    ASSERT_TRUE(og::mission::move_now(*hero, *og::mission::level_by_id(root, kAbove), kHeroAboveX,
                                      kHeroAboveY));
    ASSERT_TRUE(unseated_teammate(root)) << "a teammate the seat could take stays in the entry level";
    const std::uint32_t hero_id = hero->entity_id();

    og::runtime::begin_replay_recording(scr());
    ASSERT_TRUE(og::runtime::current_session->replay_recorder_.has_value());
    const std::vector<std::uint8_t> bytes =
        og::runtime::current_session->replay_recorder_->serialize();
    og::runtime::current_session->replay_recorder_.reset();
    og::sim::ReplayPlayer player;
    og::sim::ReplayIoError io_error = og::sim::ReplayIoError::None;
    ASSERT_TRUE(player.load_bytes(bytes, &io_error));

    ASSERT_TRUE(og::runtime::initialize_replay_screen(scr(), player));
    og::runtime::current_session->replay_playback_active_ = false;
    GameWorld& played = scr().world();
    const viewscreen* const pane = scr().viewob[0].get();
    ASSERT_NE(nullptr, pane->control);
    EXPECT_EQ(hero_id, pane->control->entity_id());
    EXPECT_EQ(og::mission::level_by_id(played, kAbove), og::mission::level_of(*pane->control));
    int seated = 0;
    og::mission::for_each_object(played, [&seated](walker& w) {
        if (!w.dead() && w.query_order() == Order::Living && w.user() == 0)
            ++seated;
    });
    EXPECT_EQ(1, seated) << "one walker carries the seat";
}

// A replay recorded against a mission whose files have since lost a level does
// not start: its opening state does not fit the levels loaded now. With the
// files as they were, the same recording starts.
// Break: initialize_replay_screen ignoring apply_snapshot's refusal (the
// playback starts from the fresh load).
TEST_F(SdlMission, a_replay_of_a_mission_that_has_since_lost_a_level_does_not_start)
{
    write_company(scr());
    ASSERT_EQ(LoadSavedGameError::None, load_saved_game_with_error(nullptr, &scr()));
    ASSERT_EQ(4, og::mission::level_count(scr().world()));
    og::runtime::begin_replay_recording(scr());
    ASSERT_TRUE(og::runtime::current_session->replay_recorder_.has_value());
    const std::vector<std::uint8_t> bytes =
        og::runtime::current_session->replay_recorder_->serialize();
    og::runtime::current_session->replay_recorder_.reset();
    og::sim::ReplayPlayer player;
    og::sim::ReplayIoError io_error = og::sim::ReplayIoError::None;
    ASSERT_TRUE(player.load_bytes(bytes, &io_error));

    // The entry level and the level above are no longer joined: the mission
    // is three levels now.
    std::vector<PlayLevel> specs = play_levels();
    ASSERT_EQ(kEntry, specs[0].id);
    ASSERT_EQ(kAbove, specs[2].id);
    specs[0].above = {};
    specs[2].below = {};
    ASSERT_TRUE(write_play_level(specs[0]));
    ASSERT_TRUE(write_play_level(specs[2]));
    EXPECT_FALSE(og::runtime::initialize_replay_screen(scr(), player));
    EXPECT_FALSE(og::runtime::current_session->replay_playback_active_);
    EXPECT_EQ(3, og::mission::level_count(scr().world()));

    ASSERT_TRUE(write_play_mission());
    EXPECT_TRUE(og::runtime::initialize_replay_screen(scr(), player));
    EXPECT_TRUE(og::runtime::current_session->replay_playback_active_);
    og::runtime::current_session->replay_playback_active_ = false;
}

// The local game's authority loads the mission from the files and is seeded
// with the display's keyframe. When that keyframe does not fit the mission it
// loaded (here the display's mission has lost its fourth level), no shadow is
// installed, by the local install or the hosted one, as when the load fails.
// Breaks: either install ignoring apply_snapshot's refusal (a shadow runs the
// authority's own load).
TEST_F(SdlMission, no_local_game_runs_when_the_displays_keyframe_does_not_fit_the_loaded_mission)
{
    write_company(scr());
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    ASSERT_TRUE(og::runtime::local_transport_active(session)) << "the mission as loaded runs";

    GameWorld& display = scr().world();
    GameWorld* const far = og::mission::level_by_id(display, kFar);
    ASSERT_NE(nullptr, far);
    std::unique_ptr<GameWorld> gone = display.mission()->remove_level(*far);
    ASSERT_NE(nullptr, gone);
    ASSERT_EQ(3, og::mission::level_count(display));

    trace_clear();
    og::runtime::reset_local_transport_shadow(session, scr());
    EXPECT_FALSE(og::runtime::local_transport_active(session));
    EXPECT_TRUE(trace_contains("transport_shadow", "display seed refused"));

    trace_clear();
    auto server_transport = og::sim::InProcessTransport::create_server();
    auto host_client = server_transport->create_client_transport();
    const std::vector<og::sim::LobbyPlayerBinding> bindings = {
        og::sim::LobbyPlayerBinding{
            .peer_id = host_client->local_peer_id(), .player_index = 0u, .team = 0},
    };
    og::runtime::reset_network_host_transport_shadow(session, scr(), server_transport, host_client,
                                                     bindings, nullptr);
    EXPECT_FALSE(og::runtime::local_transport_active(session));
    EXPECT_TRUE(trace_contains("transport_shadow", "display seed refused"));

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
}
