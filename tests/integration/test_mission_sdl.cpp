/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A mission loaded from its level files through the game's own SDL paths
// (docs/multi-level-design.md): the saved game's load (load_saved_game), and
// the game start that loads the company and runs the level through the local
// transport shadow (glad_init, game_frame_with_result). The mission is the one
// tests/mission_play_files.h writes.

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/screen.h>
#include <openglad/platform/game_loop.h>
#include <openglad/platform/game_session.h>
#include <openglad/platform/local_transport_shadow.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>

#include "mission_play_files.h"
#include "test_live_game.h"
#include "test_save_state_guard.h"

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

    void SetUp() override
    {
        saved_difficulty_ = og::runtime::current_session->current_difficulty_;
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
        files_.reset();
    }

    static screen& scr() { return *og::runtime::current_session->myscreen_; }
};

}  // namespace

// The saved game's load gives every level of the mission the session's
// settings and scales the foe of every level to the difficulty once, before
// the first tick: an interior foe has the hit points of the entry level's
// identical foe.
// Break: load_saved_game_with_error scaling the entry level's walkers only.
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
