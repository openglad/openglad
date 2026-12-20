/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A mission of several levels (og::mission, docs/multi-level-design.md):
// the levels, the mission's tick, the hand-over of the mission's state, the
// moves between levels and their landing, waking, and the census.

#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/possession.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/game_context.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/save_data.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using og::mission::MissionLevelScope;
using og::mission::TransferKind;
using og::mission::TransferOutcome;

constexpr const char* kTestPack = "test.mission";

std::string join(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& line : lines)
        out += line + "\n";
    return out;
}

bool contains(const std::vector<std::string>& lines, const std::string& line)
{
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

bool in_list(const GameWorld::EntityList& list, const walker* w)
{
    return std::any_of(list.begin(), list.end(),
                       [w](const auto& uptr) { return uptr.get() == w; });
}

bool on_map(const GameWorld& level, const walker* w)
{
    return level.myobmap != nullptr &&
           level.myobmap->walker_to_pos.find(const_cast<walker*>(w)) !=
               level.myobmap->walker_to_pos.end();
}

// The entry level is the fixture's TestGameWorld (level 1, a 40x60 grass
// grid, the real entity services); every other level is a bare GameWorld
// with its own grass grid.
class Mission : public ::testing::Test
{
protected:
    og::test::ScopedPackStoreState pack_store_restore_;
    TestGameWorld tw{1};

    ~Mission() override { og::script::unregister_pack_scripts(kTestPack); }

    GameWorld& root() { return tw.world(); }
    og::mission::Mission& mission() { return og::mission::make_root(root()); }

    GameWorld& add_level(int id)
    {
        auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(id) * 977u);
        level->clear();
        level->create_new_grid();
        level->id = id;
        GameWorld* added = mission().add_level(std::move(level));
        EXPECT_NE(nullptr, added);
        return *added;
    }

    // A 16x16 walker of `team` at (x, y) in `level`.
    walker* spawn(GameWorld& level, int team, short x, short y,
                  Order order = Order::Living, int family = FAMILY_SOLDIER)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(order, family);
        EXPECT_NE(nullptr, w);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_sizex(16);
        w->set_sizey(16);
        w->setxy(x, y);
        return w;
    }

    // A sleeping level holding a foe: the mission stays open (census 0) and
    // nothing there acts.
    GameWorld& hold_open(int id)
    {
        GameWorld& level = add_level(id);
        spawn(level, 1, 320, 320);
        return level;
    }

    void wall(GameWorld& level, int cx, int cy, unsigned char tile = PIX_WALL2)
    {
        level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)] = tile;
    }

    void lua(const std::string& source)
    {
        og::script::register_pack_script({kTestPack, "mission.lua", source});
    }

    const std::vector<std::string>& vm_log() { return root().scripts().host().log(); }

    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
            root().tick();
    }
};

// --- The tick ----------------------------------------------------------------

TEST_F(Mission, a_level_of_a_mission_never_ticks_on_its_own)
{
    GameWorld& member = add_level(2);
    EXPECT_DEBUG_DEATH(member.tick(), "ticked by its root");
    EXPECT_EQ(0u, member.tick_count_);
    EXPECT_EQ(0u, member.level_tick_count());
}

// The loader-wired entity services of a real campaign level.
loader& mission_levels_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

void wire_mission_world_entity_services(GameWorld* world, LevelRuntimeData* level)
{
    (void)level;
    loader* game_loader = &mission_levels_loader();
    world->entity_factory = [game_loader](Order order, std::int32_t family) {
        return game_loader->create_walker_owned(order, family);
    };
    world->entity_configurator = [game_loader](walker& entity, Order order,
                                               std::int32_t family) -> const PixieData* {
        game_loader->set_walker(&entity, order, family);
        return game_loader->graphics_for(entity.query_order(), entity.family());
    };
    world->entity_derived_stats = [game_loader](walker* entity, Order order,
                                                std::int32_t family) {
        game_loader->set_derived_stats(entity, order, family);
    };
}

const LevelDataHooks& mission_levels_hooks()
{
    static const LevelDataHooks hooks = [] {
        LevelDataHooks h{};
        h.wire_world_entity_services = wire_mission_world_entity_services;
        return h;
    }();
    return hooks;
}

struct LoadedLevel
{
    LevelRuntimeData level;
    SaveData save;
    og::sim::SimEventLog events;
    GameContext gc;
    ScopedGameplayContext gameplay;
    bool loaded = false;

    explicit LoadedLevel(int id)
        : level(id, true, &mission_levels_hooks()), gameplay(level, save, events, cfg)
    {
        level.world().rng_.state_ = 4242u;
        level.set_sim_context(&save, &events, &cfg);
        gc.rng = &level.world().rng_;
        push_test_context(&gc);
        loaded = level.load();
    }

    ~LoadedLevel() { pop_test_context(); }
};

// Every tick of a real level: the random stream, the census, the events, and
// what a level script read of level_done in the middle of the tick.
std::vector<std::string> run_real_level(bool as_root)
{
    LoadedLevel level(1);
    EXPECT_TRUE(level.loaded);
    GameWorld& world = level.level.world();
    // The same level either way, once with an (empty) mission of its own.
    if (as_root)
        (void)og::mission::make_root(world);
    std::vector<std::string> trace;
    for (int i = 0; i < 300; ++i)
    {
        world.tick();
        std::string line = std::to_string(world.rng_.state_) + " done=" +
                           std::to_string(world.level_done) +
                           " ended=" + std::to_string(world.game_ended ? 1 : 0) +
                           " obs=" + std::to_string(world.oblist.size());
        for (const og::sim::Event& e : level.events.drain())
            line += " [" + std::to_string(e.tick) + ":" +
                    std::to_string(static_cast<int>(e.kind)) + ":" + std::to_string(e.a) + ":" +
                    std::to_string(e.b) + ":" + std::to_string(e.c) + ":" + e.text + ":" +
                    std::to_string(e.level) + "]";
        trace.push_back(line);
    }
    for (const std::string& logged : world.scripts().host().log())
        trace.push_back(logged);
    return trace;
}

TEST_F(Mission, a_root_with_no_other_level_ticks_exactly_like_a_lone_world)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.log('tick', tick, og.level_done()) end,\n"
        "})\n");

    const std::vector<std::string> lone = run_real_level(false);
    const std::vector<std::string> root = run_real_level(true);
    ASSERT_GT(lone.size(), 300u) << "the level script logged nothing";
    EXPECT_EQ(join(lone), join(root));
}

TEST_F(Mission, a_sleeping_level_takes_no_turn_until_a_hero_arrives)
{
    lua("og.register_level_hooks(2, {\n"
        "  on_load = function(level) og.log('load', level) end,\n"
        "  on_tick = function(level, tick) og.log('tick', level, tick) end,\n"
        "})\n");
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    walker* red = spawn(member, 1, 160, 160);
    walker* blue = spawn(member, 2, 176, 160);
    const auto red_hp = red->stats()->hitpoints();
    const auto blue_hp = blue->stats()->hitpoints();

    tick(20);
    EXPECT_FALSE(og::mission::is_awake(member));
    EXPECT_EQ(0u, member.level_tick_count());
    EXPECT_FALSE(contains(vm_log(), "load\t2"));
    EXPECT_EQ(160, red->xpos());
    EXPECT_EQ(176, blue->xpos());
    EXPECT_EQ(red_hp, red->stats()->hitpoints());
    EXPECT_EQ(blue_hp, blue->stats()->hitpoints());
    EXPECT_EQ(0, root().level_done) << "the two foes asleep in level 2 hold the mission open";

    ASSERT_TRUE(og::mission::move_now(*hero, member, 64, 64));
    tick();
    EXPECT_TRUE(og::mission::is_awake(member)) << "woken at the end of the tick";
    EXPECT_FALSE(contains(vm_log(), "load\t2")) << "a woken level's first turn is the next tick";
    EXPECT_EQ(0u, member.level_tick_count());

    tick();
    EXPECT_EQ(1, std::count(vm_log().begin(), vm_log().end(), "load\t2"));
    EXPECT_TRUE(contains(vm_log(), "tick\t2\t1"));
    EXPECT_EQ(1u, member.level_tick_count());
    tick();
    EXPECT_EQ(1, std::count(vm_log().begin(), vm_log().end(), "load\t2"));
    EXPECT_TRUE(contains(vm_log(), "tick\t2\t2"));
    EXPECT_EQ(root().tick_count_, member.tick_count_) << "one clock for every level";
}

TEST_F(Mission, a_dormant_or_hidden_friend_does_not_wake_a_level)
{
    spawn(root(), 0, 64, 64);
    GameWorld& dormant_level = add_level(2);
    GameWorld& hidden_level = add_level(3);
    walker* sleeper = spawn(dormant_level, 0, 64, 64);
    walker* burrowed = spawn(hidden_level, 0, 64, 64);
    spawn(dormant_level, 1, 320, 320);
    {
        MissionLevelScope in_level(dormant_level);
        sleeper->set_spawn_delay(5000);
        sleeper->set_dormant(true);
    }
    {
        MissionLevelScope in_level(hidden_level);
        burrowed->set_hidden(true);
    }
    tick(3);
    EXPECT_FALSE(og::mission::is_awake(dormant_level));
    EXPECT_FALSE(og::mission::is_awake(hidden_level));

    {
        MissionLevelScope in_level(hidden_level);
        burrowed->set_hidden(false);
    }
    tick();
    EXPECT_TRUE(og::mission::is_awake(hidden_level));
    EXPECT_FALSE(og::mission::is_awake(dormant_level));
}

TEST_F(Mission, a_foe_moved_into_a_sleeping_level_sleeps_with_it)
{
    spawn(root(), 0, 64, 64);
    walker* foe = spawn(root(), 1, 400, 400);
    GameWorld& member = add_level(2);
    ASSERT_TRUE(og::mission::move_now(*foe, member, 200, 200));
    const short x = foe->xpos();
    tick(5);
    EXPECT_FALSE(og::mission::is_awake(member));
    EXPECT_EQ(x, foe->xpos());
    EXPECT_EQ(0u, member.level_tick_count());
}

TEST_F(Mission, a_foe_in_a_sleeping_level_holds_the_mission_open)
{
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    walker* foe = spawn(member, 1, 200, 200);
    tick();
    EXPECT_EQ(0, root().level_done);
    EXPECT_FALSE(root().game_ended);

    {
        MissionLevelScope in_level(member);
        foe->set_hidden(true);
    }
    tick();
    EXPECT_EQ(0, root().level_done) << "a hidden foe is still a foe";

    foe->set_dead(1);
    walker* filed_as_weapon = nullptr;
    {
        MissionLevelScope in_level(member);
        filed_as_weapon = member.add_weap_ob(Order::Living, FAMILY_SOLDIER);
        filed_as_weapon->set_team_num(1);
    }
    tick();
    EXPECT_EQ(0, root().level_done) << "a hostile Living in a weapon list holds it open too";

    filed_as_weapon->set_dead(1);
    tick();
    EXPECT_EQ(2, root().level_done);
    EXPECT_TRUE(root().game_ended);
}

TEST_F(Mission, only_an_exit_pad_that_leads_out_of_the_mission_lets_it_wait_for_the_exit)
{
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    walker* pad = nullptr;
    {
        MissionLevelScope in_level(member);
        pad = member.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        ASSERT_NE(nullptr, pad);
        pad->stats()->set_level(50);
    }
    tick();
    EXPECT_EQ(1, root().level_done) << "a pad to level 50 leads out of the mission";
    EXPECT_FALSE(root().game_ended);

    pad->stats()->set_level(2);
    tick();
    EXPECT_EQ(2, root().level_done) << "a pad to a level of the mission is a door, not an exit";
    EXPECT_TRUE(root().game_ended);
}

TEST_F(Mission, a_won_mission_names_the_level_after_its_entry_level)
{
    walker* hero = spawn(root(), 0, 64, 64);
    walker* corpse = spawn(root(), 0, 128, 64);
    GameWorld& member = add_level(7);
    ASSERT_TRUE(og::mission::move_now(*hero, member, 64, 64));
    corpse->set_dead(1);
    tick();
    EXPECT_TRUE(root().game_ended);
    EXPECT_EQ(0, root().ending);
    EXPECT_EQ(2, root().next_level) << "entry level 1 + 1, not the level the hero stands in";
    EXPECT_TRUE(in_list(root().oblist, corpse)) << "an ended tick sweeps nothing";
}

TEST_F(Mission, scripts_read_the_census_of_the_last_tick_until_this_ticks)
{
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.log('root', tick, og.level_done()) end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.log('member', tick, og.level_done()) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    spawn(member, 0, 64, 64);
    {
        MissionLevelScope in_level(member);
        walker* pad = member.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        pad->stats()->set_level(99);
    }
    tick(2);  // the member wakes on the first tick and turns on the second
    ASSERT_EQ(1, root().level_done);

    spawn(root(), 1, 600, 900);
    tick();
    EXPECT_TRUE(contains(vm_log(), "root\t3\t1")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "member\t2\t1")) << join(vm_log());
    EXPECT_EQ(0, root().level_done) << "the census after the turns counts the new foe";
}

TEST_F(Mission, a_withdraw_in_one_level_stops_the_whole_tick)
{
    lua("og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.set_withdraw_request(5) end,\n"
        "})\n"
        "og.register_level_hooks(3, {\n"
        "  on_tick = function(level, tick) og.log('three', tick) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 0, 64, 64);
    spawn(third, 0, 64, 64);
    spawn(third, 1, 400, 400);
    tick();  // both wake
    ASSERT_TRUE(og::mission::is_awake(second));
    ASSERT_TRUE(og::mission::is_awake(third));
    ASSERT_EQ(0, root().level_done);

    walker* corpse = spawn(root(), 0, 128, 64);
    corpse->set_dead(1);
    walker* traveller = spawn(root(), 0, 64, 128);
    ASSERT_TRUE(og::mission::request_transfer(*traveller, third, 64, 300, TransferKind::Script));
    tick();
    EXPECT_TRUE(root().withdraw_requested);
    EXPECT_EQ(5, root().withdraw_level);
    EXPECT_FALSE(contains(vm_log(), "three\t1")) << "level 3 takes no turn after the withdraw";
    EXPECT_TRUE(mission().transfers().empty());
    EXPECT_TRUE(in_list(root().oblist, traveller));
    EXPECT_TRUE(in_list(root().oblist, corpse)) << "no sweep";
    EXPECT_EQ(0, root().level_done) << "no census";
}

TEST_F(Mission, an_unattended_mission_times_out_on_its_entry_levels_clock)
{
    struct LimitGuard
    {
        ~LimitGuard() { og::sim::g_test_level_tick_limit_override = 0; }
    } limit_guard;
    og::sim::g_test_level_tick_limit_override = 3;
    lua("og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.log('member', tick) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    spawn(member, 0, 64, 64);
    spawn(member, 1, 400, 400);
    tick(3);
    EXPECT_FALSE(root().game_ended);
    tw.events.clear();
    tick();
    EXPECT_TRUE(root().game_ended);
    EXPECT_EQ(1, root().ending);
    EXPECT_EQ(-1, root().next_level);
    EXPECT_FALSE(contains(vm_log(), "member\t3")) << "nothing acts on the timed-out tick";
    EXPECT_TRUE(std::any_of(tw.events.events().begin(), tw.events.events().end(),
                            [](const og::sim::Event& e) {
                                return e.text == "Mission timed out. Retreating.";
                            }));
}

TEST_F(Mission, each_level_is_seeded_from_the_entry_levels_stream_on_the_first_tick)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = hold_open(2);
    GameWorld& third = add_level(3);
    root().rng_.state_ = 777u;
    og::sim::SimRandom expected(777u);
    const std::uint32_t first = expected.next(0xFFFFFFFFu);
    const std::uint32_t next = expected.next(0xFFFFFFFFu);
    tick();
    EXPECT_EQ(first, second.rng_.state_);
    EXPECT_EQ(next, third.rng_.state_);
    tick();
    EXPECT_EQ(first, second.rng_.state_) << "seeded once";
    EXPECT_EQ(next, third.rng_.state_);
}

TEST_F(Mission, troops_own_strips_every_level_on_the_missions_first_tick)
{
    root().ctf_requested_strip_scenario_troops = 2;
    spawn(root(), 1, 400, 400);
    GameWorld& member = add_level(2);
    spawn(member, 1, 200, 200);
    spawn(member, 2, 300, 300);
    tick();
    const auto livings = [](const GameWorld& level) {
        return std::count_if(level.oblist.begin(), level.oblist.end(), [](const auto& uptr) {
            return uptr->query_order() == Order::Living && !uptr->dead();
        });
    };
    EXPECT_EQ(0, livings(root()));
    EXPECT_EQ(0, livings(member)) << "the sleeping level is stripped too";
}

// --- The levels ----------------------------------------------------------------

TEST_F(Mission, a_mission_refuses_a_level_past_its_limit_and_a_level_of_another_mission)
{
    EXPECT_EQ(GameWorld::TYPE_INTERIOR, SCEN_TYPE_INTERIOR);
    root().type = static_cast<char>(GameWorld::TYPE_TOWER | GameWorld::TYPE_CAN_EXIT_WHENEVER);
    root().my_team = 2;
    auto first = std::make_unique<GameWorld>(1u);
    first->type = static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_SCRIPTED);
    GameWorld* added = mission().add_level(std::move(first));
    ASSERT_NE(nullptr, added);
    EXPECT_EQ(static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_TOWER |
                                GameWorld::TYPE_CAN_EXIT_WHENEVER),
              added->type);
    EXPECT_EQ(2, added->my_team) << "the settings are handed when the level is added";
    EXPECT_TRUE(static_cast<bool>(added->entity_factory));
    EXPECT_EQ(&root(), added->mission_root());
    EXPECT_EQ(&root(), &og::mission::root_of(*added));

    EXPECT_EQ(nullptr, mission().add_level(nullptr));
    auto other_root = std::make_unique<GameWorld>(2u);
    (void)og::mission::make_root(*other_root);
    EXPECT_EQ(nullptr, mission().add_level(std::move(other_root)));

    while (mission().level_count() < og::mission::kMaxLevels)
        ASSERT_NE(nullptr, mission().add_level(std::make_unique<GameWorld>(1u)));
    EXPECT_EQ(og::mission::kMaxLevels, mission().level_count());
    EXPECT_EQ(nullptr, mission().add_level(std::make_unique<GameWorld>(1u)));
    EXPECT_EQ(og::mission::kMaxLevels, mission().level_count());
}

TEST_F(Mission, clearing_the_entry_level_drops_its_mission)
{
    add_level(2);
    root().below_link = GameWorld::StackLink{2, 1, 1};
    ASSERT_NE(nullptr, root().mission());
    root().clear();
    EXPECT_EQ(nullptr, root().mission());
    EXPECT_FALSE(og::mission::has_stack_link(root()));
    EXPECT_EQ(1, og::mission::level_count(root()));
}

TEST_F(Mission, ids_are_unique_across_the_levels_of_a_mission)
{
    std::set<std::uint32_t> ids;
    std::vector<walker*> walkers;
    walkers.push_back(spawn(root(), 0, 64, 64));
    GameWorld& second = add_level(2);
    walkers.push_back(spawn(second, 0, 64, 64));
    walkers.push_back(spawn(root(), 0, 96, 64));
    GameWorld& third = add_level(3);
    walkers.push_back(spawn(third, 0, 64, 64));
    walkers.push_back(spawn(second, 0, 96, 64));
    for (walker* w : walkers)
        ids.insert(w->entity_id());
    EXPECT_EQ(walkers.size(), ids.size());

    // A level that already holds walkers moves the counter past its ids.
    auto loaded = std::make_unique<GameWorld>(5u);
    loaded->clear();
    loaded->entity_factory = root().entity_factory;
    for (int i = 0; i < 40; ++i)
        loaded->add_ob(Order::Living, FAMILY_SOLDIER);
    GameWorld* fourth = mission().add_level(std::move(loaded));
    ASSERT_NE(nullptr, fourth);
    walker* fresh = spawn(root(), 0, 128, 64);
    EXPECT_GT(fresh->entity_id(), 40u);
}

TEST_F(Mission, a_level_of_a_mission_runs_its_hooks_in_the_roots_script_vm)
{
    lua("og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.log('member', level, tick) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    spawn(member, 0, 64, 64);
    spawn(member, 1, 400, 400);
    EXPECT_EQ(&root().scripts(), &member.scripts());
    tick(2);
    EXPECT_TRUE(contains(vm_log(), "member\t2\t1")) << join(vm_log());
}

TEST_F(Mission, settings_set_on_the_entry_level_are_read_in_every_level)
{
    lua("og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.log('team', og.my_team()) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    spawn(member, 0, 64, 64);
    spawn(member, 1, 400, 400);
    tick();
    tick();
    EXPECT_TRUE(contains(vm_log(), "team\t0")) << join(vm_log());
    root().my_team = 3;
    tick();
    EXPECT_TRUE(contains(vm_log(), "team\t3")) << join(vm_log());
    EXPECT_EQ(3, root().my_team) << "and the root keeps them after the turn";
}

TEST_F(Mission, a_score_won_in_any_level_lands_in_the_missions_score)
{
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.award_score(0, 5) end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.award_score(0, 7) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    spawn(member, 0, 64, 64);
    spawn(member, 1, 400, 400);
    tick(2);  // level 2 turns on the second tick only
    EXPECT_EQ(17u, root().m_score[0]);
}

TEST_F(Mission, events_pushed_in_a_levels_turn_carry_its_index)
{
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.award_score(0, 5) end,\n"
        "})\n"
        "og.register_level_hooks(3, {\n"
        "  on_tick = function(level, tick) og.award_score(1, 7) end,\n"
        "})\n");
    spawn(root(), 0, 64, 64);
    hold_open(2);
    GameWorld& third = add_level(3);
    spawn(third, 0, 64, 64);
    tick();
    tw.events.clear();
    tick();
    std::vector<std::pair<std::uint32_t, std::uint8_t>> scores;
    for (const og::sim::Event& e : tw.events.events())
        if (e.kind == og::sim::EventKind::ScoreChange)
            scores.emplace_back(e.a, e.level);
    ASSERT_EQ(2u, scores.size());
    EXPECT_EQ(std::make_pair(0u, std::uint8_t{0}), scores[0]);
    EXPECT_EQ(std::make_pair(1u, std::uint8_t{2}), scores[1]) << "level 3 is index 2";
    EXPECT_EQ(0, tw.events.current_level_) << "the stamp goes back after the turn";
}

TEST_F(Mission, a_scope_hands_the_missions_state_to_the_level_and_back)
{
    GameWorld& member = add_level(2);
    root().tick_count_ = 40;
    root().respawn.respawn_queue.resize(2);
    root().mode.vars[3] = 7;
    root().m_score[1] = 11;
    root().withdraw_level = 4;
    root().level_done = 1;
    root().end = 1;
    root().completed_levels = {3};
    root().campaign_vars = {{"x", 5}};
    root().guy_id_counter = 9;
    root().set_weather(WeatherKind::Rain);

    {
        MissionLevelScope same(root());
        EXPECT_EQ(&root(), current_game->world) << "entering the current level does nothing";
        EXPECT_EQ(40u, root().tick_count_);
    }
    {
        MissionLevelScope in_member(member);
        EXPECT_EQ(&member, current_game->world);
        EXPECT_EQ(1, tw.events.current_level_);
        EXPECT_EQ(40u, member.tick_count_);
        EXPECT_EQ(2u, member.respawn.respawn_queue.size());
        EXPECT_EQ(7, member.mode.vars[3]);
        EXPECT_EQ(11u, member.m_score[1]);
        EXPECT_EQ(4, member.withdraw_level);
        EXPECT_EQ(1, member.level_done);
        EXPECT_EQ(1, member.end);
        EXPECT_EQ(1u, member.completed_levels.count(3));
        ASSERT_EQ(1u, member.campaign_vars.size());
        EXPECT_EQ(9, member.guy_id_counter);
        EXPECT_EQ(WeatherKind::Rain, member.weather());
        member.m_score[1] = 12;
        member.mode.vars[3] = 8;
        member.respawn.respawn_queue.resize(3);
        member.campaign_vars.emplace_back("y", 6);
        member.guy_id_counter = 10;
        {
            MissionLevelScope back_in_root(root());
            EXPECT_EQ(&root(), current_game->world);
            EXPECT_EQ(0, tw.events.current_level_);
            EXPECT_EQ(12u, root().m_score[1]);
            root().m_score[1] = 13;
        }
        EXPECT_EQ(&member, current_game->world);
        EXPECT_EQ(13u, member.m_score[1]);
    }
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_EQ(0, tw.events.current_level_);
    EXPECT_EQ(13u, root().m_score[1]);
    EXPECT_EQ(8, root().mode.vars[3]);
    EXPECT_EQ(3u, root().respawn.respawn_queue.size());
    EXPECT_EQ(2u, root().campaign_vars.size());
    EXPECT_EQ(10, root().guy_id_counter);

    // Entered from a world outside the mission: the root holds the state.
    GameWorld outsider(3u);
    current_game->world = &outsider;
    {
        MissionLevelScope in_member(member);
        EXPECT_EQ(&member, current_game->world);
        EXPECT_EQ(13u, member.m_score[1]);
        member.m_score[1] = 14;
    }
    EXPECT_EQ(&outsider, current_game->world);
    EXPECT_EQ(14u, root().m_score[1]);

    // With no event log there is nothing to stamp.
    current_game->world = &root();
    og::sim::SimEventLog* const log = current_game->sim_events;
    current_game->sim_events = nullptr;
    {
        MissionLevelScope in_member(member);
        EXPECT_EQ(&member, current_game->world);
    }
    current_game->sim_events = log;
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_EQ(0, tw.events.current_level_);
}

// --- Moving between levels ---------------------------------------------------------

TEST_F(Mission, a_move_carries_the_walker_with_its_id_census_and_collision_entries)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    const std::uint32_t id = hero->entity_id();
    const int root_living = root().living_count;
    const int member_living = member.living_count;
    root().clear_removed_entity_ids();
    member.clear_removed_entity_ids();
    hero->clear_dirty();
    ASSERT_TRUE(on_map(root(), hero));

    ASSERT_TRUE(og::mission::move_now(*hero, member, 128, 96));
    EXPECT_EQ(id, hero->entity_id());
    EXPECT_FALSE(in_list(root().oblist, hero));
    EXPECT_TRUE(in_list(member.oblist, hero));
    EXPECT_EQ(nullptr, root().find_by_id(id));
    EXPECT_EQ(hero, member.find_by_id(id));
    EXPECT_EQ(hero, og::mission::find_by_id(root(), id));
    EXPECT_EQ(hero, og::mission::find_by_id(member, id));
    EXPECT_EQ(&member, og::mission::level_of(*hero));
    EXPECT_EQ(&member, hero->owning_world());
    EXPECT_FALSE(root().tracks(hero));
    EXPECT_TRUE(og::mission::tracks(root(), hero));
    EXPECT_EQ(root_living - 1, root().living_count);
    EXPECT_EQ(member_living + 1, member.living_count);
    EXPECT_FALSE(on_map(root(), hero));
    EXPECT_TRUE(on_map(member, hero));
    EXPECT_EQ(128, hero->xpos());
    EXPECT_EQ(96, hero->ypos());
    EXPECT_TRUE(root().take_removed_entity_ids().empty());
    EXPECT_TRUE(member.take_removed_entity_ids().empty());
    EXPECT_EQ(~0ULL, hero->dirty_mask_word(0));
    EXPECT_EQ(~0ULL, hero->dirty_mask_word(1));

    // Back to the spot it already has there: it is still filed.
    ASSERT_TRUE(og::mission::move_now(*hero, root(), 128, 96));
    EXPECT_TRUE(on_map(root(), hero));
    EXPECT_EQ(root_living, root().living_count);
}

TEST_F(Mission, a_hidden_walker_arrives_outside_the_collision_map)
{
    walker* ghost = spawn(root(), 0, 64, 64);
    ghost->set_hidden(true);
    GameWorld& member = add_level(2);
    ASSERT_TRUE(og::mission::move_now(*ghost, member, 96, 96));
    EXPECT_FALSE(on_map(member, ghost));
    EXPECT_TRUE(in_list(member.oblist, ghost));
}

TEST_F(Mission, a_move_drops_every_link_between_the_two_levels_and_remembers_leaders)
{
    walker* mover = spawn(root(), 0, 64, 64);
    walker* follower = spawn(root(), 0, 96, 64);
    walker* hunter = spawn(root(), 1, 128, 64);
    walker* bumped = spawn(root(), 0, 160, 64);
    walker* puppet = spawn(root(), 0, 192, 64);
    walker* shot = root().add_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, shot);
    follower->set_leader(mover);
    hunter->set_foe(mover);
    bumped->set_collide_ob(mover);
    puppet->stats()->set_controller(mover);
    shot->set_owner(mover);

    walker* its_leader = spawn(root(), 0, 224, 64);
    walker* its_owner = spawn(root(), 0, 256, 64);
    walker* its_foe = spawn(root(), 1, 288, 64);
    walker* its_controller = spawn(root(), 0, 320, 64);
    mover->set_leader(its_leader);
    mover->set_owner(its_owner);
    mover->set_foe(its_foe);
    mover->set_collide_ob(its_foe);
    mover->stats()->set_controller(its_controller);
    mover->path_to_foe.resize(3);

    walker* self_run = spawn(root(), 0, 64, 96);
    ASSERT_EQ(self_run, self_run->stats()->controller());

    GameWorld& member = add_level(2);
    ASSERT_TRUE(og::mission::move_now(*mover, member, 64, 64));
    EXPECT_EQ(nullptr, follower->leader());
    EXPECT_EQ(mover->entity_id(), follower->remembered_leader_id());
    EXPECT_EQ(nullptr, hunter->foe());
    EXPECT_EQ(nullptr, bumped->collide_ob());
    EXPECT_EQ(nullptr, puppet->stats()->controller());
    EXPECT_EQ(nullptr, shot->owner());
    EXPECT_EQ(mover->entity_id(), shot->remembered_owner_id());

    EXPECT_EQ(nullptr, mover->leader());
    EXPECT_EQ(nullptr, mover->owner());
    EXPECT_EQ(nullptr, mover->foe());
    EXPECT_EQ(nullptr, mover->collide_ob());
    EXPECT_EQ(nullptr, mover->stats()->controller());
    EXPECT_TRUE(mover->path_to_foe.empty());
    EXPECT_EQ(its_leader->entity_id(), mover->remembered_leader_id());
    EXPECT_EQ(its_owner->entity_id(), mover->remembered_owner_id());

    ASSERT_TRUE(og::mission::move_now(*self_run, member, 64, 96));
    EXPECT_EQ(self_run, self_run->stats()->controller()) << "a walker keeps controlling itself";
}

TEST_F(Mission, a_possessed_host_carries_its_hidden_rider)
{
    walker* rider = spawn(root(), 0, 64, 64);
    walker* host = spawn(root(), 1, 96, 64);
    ASSERT_TRUE(og::sim::possess(root(), *rider, *host, 0).ok);
    ASSERT_TRUE(rider->hidden());
    GameWorld& member = add_level(2);
    ASSERT_TRUE(og::mission::move_now(*host, member, 200, 200));
    EXPECT_TRUE(in_list(member.oblist, rider));
    EXPECT_FALSE(in_list(root().oblist, rider));
    EXPECT_EQ(host->entity_id(), rider->possess_link());
    EXPECT_EQ(rider->entity_id(), host->possess_link());
    EXPECT_TRUE(rider->hidden());
    EXPECT_FALSE(on_map(member, rider));
    EXPECT_EQ(host->xpos() + host->sizex() / 2, rider->xpos() + rider->sizex() / 2);

    // The hidden rider is no host: moving it carries nobody.
    ASSERT_TRUE(og::mission::move_now(*rider, root(), 64, 64));
    EXPECT_TRUE(in_list(member.oblist, host));

    // A link that names a visible walker, not linked back, is no ride.
    walker* bystander = spawn(member, 1, 300, 300);
    host->set_possess_link(bystander->entity_id());
    ASSERT_TRUE(og::mission::move_now(*host, root(), 96, 64));
    EXPECT_TRUE(in_list(member.oblist, bystander));
}

TEST_F(Mission, move_now_moves_at_once_and_refuses_a_walker_outside_the_mission)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    EXPECT_FALSE(og::mission::move_now(*hero, root(), 64, 64)) << "already there";

    walker* flash = root().add_fx_ob(Order::FX, FAMILY_FLASH);
    ASSERT_NE(nullptr, flash);
    EXPECT_FALSE(og::mission::move_now(*flash, member, 64, 64)) << "effects stay behind";

    GameWorld stranger(9u);
    stranger.clear();
    stranger.entity_factory = root().entity_factory;
    walker* outsider = stranger.add_ob(Order::Living, FAMILY_SOLDIER);
    EXPECT_FALSE(og::mission::move_now(*outsider, member, 64, 64));
    EXPECT_FALSE(og::mission::move_now(*hero, stranger, 64, 64));
    EXPECT_FALSE(og::mission::request_transfer(*hero, stranger, 64, 64, TransferKind::Pad));

    EXPECT_TRUE(og::mission::move_now(*hero, member, 64, 64));
    EXPECT_TRUE(in_list(member.oblist, hero));
}

TEST_F(Mission, a_request_needs_a_walker_in_another_level_of_the_same_mission)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = add_level(2);
    EXPECT_FALSE(og::mission::request_transfer(*hero, root(), 64, 64, TransferKind::Pad));
    walker loose;
    EXPECT_FALSE(og::mission::request_transfer(loose, member, 64, 64, TransferKind::Pad));
    GameWorld other(4u);
    other.clear();
    auto other_level = std::make_unique<GameWorld>(5u);
    other_level->clear();
    other_level->id = 5;
    GameWorld* other_member = og::mission::make_root(other).add_level(std::move(other_level));
    ASSERT_NE(nullptr, other_member);
    EXPECT_FALSE(og::mission::request_transfer(*hero, *other_member, 64, 64, TransferKind::Pad));
    EXPECT_TRUE(og::mission::request_transfer(*hero, member, 64, 64, TransferKind::Pad));
    ASSERT_EQ(1u, mission().transfers().size());
    const og::mission::TransferRequest& queued = mission().transfers().front();
    EXPECT_EQ(hero->entity_id(), queued.entity_id);
    EXPECT_EQ(0, queued.source_level);
    EXPECT_EQ(1, queued.target_level);
    EXPECT_EQ(TransferKind::Pad, queued.kind);
}

TEST_F(Mission, a_walkers_first_request_of_a_tick_wins)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = hold_open(2);
    EXPECT_TRUE(og::mission::request_transfer(*hero, member, 100, 120, TransferKind::Pad));
    EXPECT_FALSE(og::mission::request_transfer(*hero, member, 300, 300, TransferKind::Stair));
    EXPECT_EQ(1u, mission().transfers().size());
    tick();
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(hero->entity_id()));
    EXPECT_EQ(100, hero->xpos());
    EXPECT_EQ(120, hero->ypos());
    EXPECT_TRUE(mission().transfers().empty());
}

TEST_F(Mission, a_request_of_a_walker_that_dies_before_the_moves_are_applied_is_dropped)
{
    walker* hero = spawn(root(), 0, 64, 64);
    walker* doomed = spawn(root(), 0, 96, 64);
    GameWorld& member = hold_open(2);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.find_by_id(" + std::to_string(doomed->entity_id()) +
        "):set_dead(1) end,\n"
        "})\n");
    ASSERT_TRUE(og::mission::request_transfer(*doomed, member, 200, 200, TransferKind::Pad));
    ASSERT_FALSE(doomed->dead());
    tick();
    EXPECT_TRUE(doomed->dead());
    EXPECT_EQ(TransferOutcome::Dropped, mission().last_outcome(doomed->entity_id()));
    EXPECT_FALSE(in_list(member.oblist, doomed));
    EXPECT_EQ(TransferOutcome::None, mission().last_outcome(hero->entity_id()));
}

TEST_F(Mission, a_request_of_a_walker_that_left_its_level_is_dropped)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = hold_open(2);
    GameWorld& third = add_level(3);
    ASSERT_TRUE(og::mission::request_transfer(*hero, member, 200, 200, TransferKind::Pad));
    ASSERT_TRUE(og::mission::move_now(*hero, third, 64, 64));
    tick();
    EXPECT_EQ(TransferOutcome::Dropped, mission().last_outcome(hero->entity_id()));
    EXPECT_TRUE(in_list(third.oblist, hero));

    // A walker filed in the weapon list is in its level but not in its object list.
    walker* filed = root().add_weap_ob(Order::Living, FAMILY_SOLDIER);
    filed->set_team_num(1);
    ASSERT_FALSE(filed->dead());
    ASSERT_FALSE(filed->ignore());
    ASSERT_TRUE(og::mission::request_transfer(*filed, member, 200, 200, TransferKind::Script));
    tick();
    EXPECT_EQ(TransferOutcome::Dropped, mission().last_outcome(filed->entity_id()))
        << "only the object list's walkers change level";
    EXPECT_TRUE(in_list(root().weaplist, filed));

    walker* ignored = spawn(root(), 0, 96, 64);
    ignored->set_ignore(1);
    ASSERT_TRUE(og::mission::request_transfer(*ignored, member, 200, 200, TransferKind::Pad));
    tick();
    EXPECT_EQ(TransferOutcome::Dropped, mission().last_outcome(ignored->entity_id()));
}

// --- Landing ---------------------------------------------------------------------------

TEST_F(Mission, an_arrival_on_a_clear_spot_lands_exactly_there)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = hold_open(2);
    ASSERT_TRUE(og::mission::request_transfer(*hero, member, 101, 117, TransferKind::Stair));
    tick();
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(hero->entity_id()));
    EXPECT_TRUE(in_list(member.oblist, hero));
    EXPECT_EQ(101, hero->xpos());
    EXPECT_EQ(117, hero->ypos());
    EXPECT_TRUE(on_map(member, hero));
}

TEST_F(Mission, a_blocked_arrival_takes_the_nearest_clear_cell_ring_by_ring)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = hold_open(2);
    wall(member, 10, 10);                 // the arrival cell
    wall(member, 9, 9);                   // ring 1, first in row order
    spawn(member, 1, 160, 144);           // ring 1, second: a body
    ASSERT_TRUE(og::mission::request_transfer(*hero, member, 160, 160, TransferKind::Pad));
    tick();
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(hero->entity_id()));
    EXPECT_EQ(176, hero->xpos()) << "cell (11, 9): the third cell of ring 1";
    EXPECT_EQ(144, hero->ypos());
}

TEST_F(Mission, a_stair_searches_two_rings_and_a_fall_four)
{
    walker* climber = spawn(root(), 1, 64, 64);
    walker* faller = spawn(root(), 1, 96, 64);
    walker* runner = spawn(root(), 1, 128, 64);
    GameWorld& member = hold_open(2);
    for (int y = 18; y <= 22; ++y)
        for (int x = 18; x <= 22; ++x)
            wall(member, x, y);

    ASSERT_TRUE(og::mission::request_transfer(*climber, member, 320, 320, TransferKind::Stair));
    tick();
    EXPECT_EQ(TransferOutcome::Refused, mission().last_outcome(climber->entity_id()));
    EXPECT_TRUE(in_list(root().oblist, climber)) << "a refused move leaves the walker where it is";
    EXPECT_EQ(64, climber->xpos());

    ASSERT_TRUE(og::mission::request_transfer(*faller, member, 320, 320, TransferKind::Fall));
    tick();
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(faller->entity_id()));
    EXPECT_EQ(272, faller->xpos()) << "cell (17, 17): the first cell of ring 3";
    EXPECT_EQ(272, faller->ypos());

    ASSERT_TRUE(og::mission::request_transfer(*runner, member, 320, 320, TransferKind::Pad));
    tick();
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(runner->entity_id()));
    EXPECT_EQ(288, runner->xpos()) << "cell (18, 17): the faller holds (17, 17)";
    EXPECT_EQ(272, runner->ypos());
}

TEST_F(Mission, only_a_fall_lands_on_air)
{
    walker* faller = spawn(root(), 1, 64, 64);
    walker* climber = spawn(root(), 1, 96, 64);
    walker* scripted = spawn(root(), 1, 128, 64);
    GameWorld& member = hold_open(2);
    wall(member, 30, 30, PIX_AIR);

    ASSERT_TRUE(og::mission::request_transfer(*climber, member, 480, 480, TransferKind::Stair));
    tick();
    EXPECT_EQ(464, climber->xpos()) << "cell (29, 29), not the air of (30, 30)";
    EXPECT_EQ(464, climber->ypos());

    ASSERT_TRUE(og::mission::request_transfer(*faller, member, 480, 480, TransferKind::Fall));
    tick();
    EXPECT_EQ(480, faller->xpos()) << "a fall lands on the air it was sent to";
    EXPECT_EQ(480, faller->ypos());

    ASSERT_TRUE(og::mission::request_transfer(*scripted, member, 480, 480, TransferKind::Script));
    tick();
    EXPECT_EQ(480, scripted->xpos()) << "cell (30, 29): (29, 29) is taken";
    EXPECT_EQ(464, scripted->ypos());
}

TEST_F(Mission, an_arrival_with_nothing_clear_in_reach_is_refused)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& member = hold_open(2);
    for (int y = 6; y <= 14; ++y)
        for (int x = 21; x <= 29; ++x)
            wall(member, x, y);
    ASSERT_TRUE(og::mission::request_transfer(*hero, member, 400, 160, TransferKind::Pad));
    tick();
    EXPECT_EQ(TransferOutcome::Refused, mission().last_outcome(hero->entity_id()));
    EXPECT_TRUE(in_list(root().oblist, hero));
    EXPECT_EQ(64, hero->xpos());
    EXPECT_EQ(64, hero->ypos());
}

// --- Lookups -----------------------------------------------------------------------------

TEST_F(Mission, free_functions_answer_for_a_lone_world_as_a_mission_of_one)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& lone = root();
    EXPECT_EQ(&lone, &og::mission::root_of(lone));
    EXPECT_EQ(1, og::mission::level_count(lone));
    EXPECT_EQ(&lone, og::mission::level_at(lone, 0));
    EXPECT_EQ(nullptr, og::mission::level_at(lone, 1));
    EXPECT_EQ(0, og::mission::index_of(lone));
    EXPECT_EQ(&lone, og::mission::level_by_id(lone, 1));
    EXPECT_EQ(nullptr, og::mission::level_by_id(lone, 2));
    EXPECT_TRUE(og::mission::is_awake(lone));
    EXPECT_EQ(hero, og::mission::find_by_id(lone, hero->entity_id()));
    EXPECT_EQ(nullptr, og::mission::find_by_id(lone, 999999u));
    EXPECT_TRUE(og::mission::tracks(lone, hero));
    EXPECT_EQ(&lone, og::mission::level_of(*hero));
    walker loose;
    EXPECT_EQ(nullptr, og::mission::level_of(loose));
    EXPECT_FALSE(og::mission::tracks(lone, &loose));

    std::vector<int> visited;
    og::mission::for_each_level(lone, [&visited](GameWorld& level) { visited.push_back(level.id); });
    EXPECT_EQ(std::vector<int>{1}, visited);

    // A world with no mission is run as it is: the installed world stays.
    GameWorld elsewhere(3u);
    GameWorld* seen = nullptr;
    og::mission::for_each_level(elsewhere, [&seen](GameWorld&) { seen = current_game->world; });
    EXPECT_EQ(&root(), seen);
}

TEST_F(Mission, free_functions_answer_across_the_levels_of_a_mission)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = hold_open(2);
    GameWorld& third = add_level(3);
    EXPECT_EQ(3, og::mission::level_count(third));
    EXPECT_EQ(&second, og::mission::level_at(third, 1));
    EXPECT_EQ(nullptr, og::mission::level_at(third, 3));
    EXPECT_EQ(nullptr, mission().level_at(-1));
    EXPECT_EQ(2, og::mission::index_of(third));
    GameWorld stranger(1u);
    EXPECT_EQ(-1, mission().index_of(stranger));
    EXPECT_EQ(&third, og::mission::level_by_id(second, 3));
    EXPECT_TRUE(og::mission::is_awake(root()));
    EXPECT_FALSE(og::mission::is_awake(third));
    EXPECT_FALSE(mission().awake(-1));
    EXPECT_FALSE(mission().awake(og::mission::kMaxLevels));

    std::vector<std::pair<int, GameWorld*>> visited;
    og::mission::for_each_level(second, [&visited](GameWorld& level) {
        visited.emplace_back(level.id, current_game->world);
    });
    ASSERT_EQ(3u, visited.size());
    EXPECT_EQ(std::make_pair(1, &root()), visited[0]);
    EXPECT_EQ(std::make_pair(2, &second), visited[1]) << "each level under its scope";
    EXPECT_EQ(std::make_pair(3, &third), visited[2]);
    EXPECT_EQ(&root(), current_game->world);
}

TEST_F(Mission, a_stack_lists_its_levels_bottom_to_top_with_their_offsets)
{
    GameWorld& middle = add_level(2);
    GameWorld& bottom = add_level(3);
    root().below_link = GameWorld::StackLink{2, 1, 2};
    middle.above_link = GameWorld::StackLink{1, -1, -2};
    middle.below_link = GameWorld::StackLink{3, 5, 0};
    bottom.above_link = GameWorld::StackLink{2, -5, 0};

    EXPECT_EQ(&middle, og::mission::level_below(root()));
    EXPECT_EQ(nullptr, og::mission::level_above(root()));
    EXPECT_EQ(&root(), og::mission::level_above(middle));
    EXPECT_TRUE(og::mission::has_stack_link(bottom));

    const auto from_top = og::mission::stack_of(root());
    ASSERT_EQ(3u, from_top.size());
    EXPECT_EQ(&bottom, from_top[0].level);
    EXPECT_EQ(6, from_top[0].dx);
    EXPECT_EQ(2, from_top[0].dy);
    EXPECT_EQ(&middle, from_top[1].level);
    EXPECT_EQ(1, from_top[1].dx);
    EXPECT_EQ(2, from_top[1].dy);
    EXPECT_EQ(&root(), from_top[2].level);
    EXPECT_EQ(0, from_top[2].dx);

    const auto from_middle = og::mission::stack_of(middle);
    ASSERT_EQ(3u, from_middle.size());
    EXPECT_EQ(&bottom, from_middle[0].level);
    EXPECT_EQ(5, from_middle[0].dx);
    EXPECT_EQ(&middle, from_middle[1].level);
    EXPECT_EQ(&root(), from_middle[2].level);
    EXPECT_EQ(-1, from_middle[2].dx);
    EXPECT_EQ(-2, from_middle[2].dy);

    // A chain that comes back round stops at the level it already holds.
    bottom.below_link = GameWorld::StackLink{1, 0, 0};
    root().above_link = GameWorld::StackLink{3, 0, 0};
    EXPECT_EQ(3u, og::mission::stack_of(root()).size());

    // A link to a level outside the mission, or to the level itself, is none.
    bottom.below_link = GameWorld::StackLink{40, 0, 0};
    EXPECT_EQ(nullptr, og::mission::level_below(bottom));
    bottom.below_link = GameWorld::StackLink{3, 0, 0};
    EXPECT_EQ(nullptr, og::mission::level_below(bottom));
    root().above_link = GameWorld::StackLink{1, 0, 0};
    EXPECT_EQ(nullptr, og::mission::level_above(root()));
    middle.above_link = GameWorld::StackLink{};
    middle.below_link = GameWorld::StackLink{};
    EXPECT_FALSE(og::mission::has_stack_link(middle));
    EXPECT_EQ(1u, og::mission::stack_of(middle).size());
}

}  // namespace
