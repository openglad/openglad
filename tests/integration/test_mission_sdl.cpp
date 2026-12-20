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
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/input.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/replay_runtime.h>
#include <openglad/interface/screen.h>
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

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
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
// both once the second hero, set on the stair, has been carried up after it.
// The foe strikes a hero there. No guy goes missing and no damage number
// loses its owner on the way.
// Breaks: the root's tick running the entry level alone (the move the stair
// asks for is never applied); a pane drawing the entry level whatever level
// holds its character (viewscreen::shown_level); the display reading a stair
// step between levels only from the cell the walker was last seen on (the
// pane cuts); the display attaching a damage number to an owner of its entry
// level only (the hit's number is dropped as having no owner).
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
    constexpr int kStepsOntoTheStair = 0;
    // A damage number the display could not attach to its owner, latched
    // before each clear of the traces and read at the end.
    bool owner_lost = trace_contains("damage_numbers", "drop unknown owner");
    trace_clear();
    int frames = walk_right_until(
        st, 0, [&] { return og::mission::level_of(*hero) == &above; }, 20);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_EQ(&above, og::mission::level_of(*hero)) << "after " << frames << " frames";
    EXPECT_EQ(kStepsOntoTheStair, frames)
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
    while (og::mission::level_of(*other) != &above && frames < 10)
    {
        ASSERT_NO_FATAL_FAILURE(play_frame(st));
        ++frames;
    }
    ASSERT_EQ(&above, og::mission::level_of(*other)) << "after " << frames << " frames";
    EXPECT_LE(frames, 2) << "a seated hero set on the stair is carried at once";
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
