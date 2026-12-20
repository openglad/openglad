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
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/screen.h>
#include <openglad/platform/game_loop.h>
#include <openglad/platform/game_session.h>
#include <openglad/platform/local_transport_shadow.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/match_stage.h>

#include "mission_play_files.h"
#include "test_live_game.h"
#include "test_save_state_guard.h"

#include <cstdint>
#include <memory>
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

walker* foe_in(GameWorld& level)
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
// with the display's entry level only: its interior foes are scaled at the
// player's difficulty all the same, so they match the entry level's foe and
// the display's own interior foes.
// Break: the authority's session keeping the default difficulty (the interior
// foes have half the hit points).
TEST_F(SdlMission, the_local_games_authority_scales_the_interior_foes_at_the_players_difficulty)
{
    write_company(scr());
    og::runtime::current_session->current_difficulty_ = 2;  // 200 %
    glad_init();
    ASSERT_TRUE(og::runtime::current_game_session != nullptr);
    og::runtime::GameSession& session = *og::runtime::current_game_session;
    ASSERT_TRUE(og::runtime::local_transport_active(session));
    screen* const server = og::runtime::local_transport_shadow_testing_server_screen(session);
    ASSERT_NE(nullptr, server);
    GameWorld& authority = server->world();
    GameWorld& display = scr().world();
    ASSERT_EQ(4, og::mission::level_count(authority));
    ASSERT_EQ(4, og::mission::level_count(display));
    const float entry_hp = foe_in(authority)->stats()->max_hitpoints();
    ASSERT_EQ(foe_in(display)->stats()->max_hitpoints(), entry_hp);
    for (int id : {kBelow, kAbove, kFar})
    {
        const walker* foe = foe_in(*og::mission::level_by_id(authority, id));
        ASSERT_NE(nullptr, foe) << id;
        EXPECT_EQ(entry_hp, foe->stats()->max_hitpoints()) << id;
        EXPECT_EQ(foe_in(*og::mission::level_by_id(display, id))->stats()->max_hitpoints(),
                  foe->stats()->max_hitpoints())
            << id;
    }

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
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

// The game start loads the company into the mission and runs it through the
// local transport shadow: the authority holds every level, and the seat's
// hero, set on the up stair, is in the level above on the next frame,
// latched on the paired stair, while the frames go on.
// Break: the root's tick running the entry level alone (the move the stair
// asks for is never applied).
TEST_F(SdlMission, the_local_game_loop_carries_a_hero_up_the_stair)
{
    write_company(scr());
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

    GameLoopFrameState st;
    GameLoopDeps deps;
    deps.enable_render = false;
    deps.enable_event_poll = false;
    deps.enable_frame_timing = false;
    for (int i = 0; i < 4; ++i)
        ASSERT_EQ(static_cast<int>(GameFrameResult::Continue),
                  static_cast<int>(game_frame_with_result(scr(), st, deps)));

    walker* const hero = live_game::find_seat_control(authority);
    ASSERT_NE(nullptr, hero);
    {
        ScopedServerWorldContext in_server(*server);
        MissionLevelScope in_entry(authority);
        hero->setxy(static_cast<short>(kStairUpX * GRID_SIZE + GRID_SIZE / 2 - hero->sizex() / 2),
                    static_cast<short>(kStairUpY * GRID_SIZE + GRID_SIZE / 2 - hero->sizey() / 2));
    }
    int frames = 0;
    while (og::mission::level_of(*hero) != &above && frames < 10)
    {
        ASSERT_EQ(static_cast<int>(GameFrameResult::Continue),
                  static_cast<int>(game_frame_with_result(scr(), st, deps)));
        ++frames;
    }
    ASSERT_EQ(&above, og::mission::level_of(*hero)) << "after " << frames << " frames";
    EXPECT_LE(frames, 2);
    EXPECT_EQ(std::make_pair(kStairUpX, kStairUpY), centre(*hero));
    EXPECT_TRUE(hero->stair_latched_on(kStairUpX, kStairUpY));

    for (int i = 0; i < 30; ++i)
        ASSERT_EQ(static_cast<int>(GameFrameResult::Continue),
                  static_cast<int>(game_frame_with_result(scr(), st, deps)))
            << "frame " << i << " after the stair";
    EXPECT_EQ(&above, og::mission::level_of(*hero));

    scr().world().end = 0;
    og::runtime::clear_local_transport_shadow(session);
}
