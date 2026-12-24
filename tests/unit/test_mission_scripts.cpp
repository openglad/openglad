/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The levels of a mission as scripts see them (docs/multi-level-design.md,
// section 9): og.level_id, og.mission_levels, og.level_awake, og.wake_level,
// og.in_level and walker:send_to_level; a handle belongs to the level its
// entity is in; the level hooks belong to each level and the mode hooks to the
// mission; and the classic lineup stage counts and strips every level of a
// mission.

#include "../level_move_events.h"
#include "../test_family_hook_dispatch.h"
#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/respawn/respawn_state.h>
#include <openglad/gameplay/script/family_decl.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/io_common.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace og::script {
extern std::int64_t g_test_world_instruction_budget;
}

namespace {

using og::mission::MissionLevelScope;
namespace hooks = og::script::hooks;

constexpr const char* kTestPack = "test.mission_scripts";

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

// Lines that start with `prefix`.
long count_prefixed(const std::vector<std::string>& lines, const std::string& prefix)
{
    return std::count_if(lines.begin(), lines.end(), [&prefix](const std::string& line) {
        return line.rfind(prefix, 0) == 0;
    });
}

// The world VM's per-entry instruction budget for VMs built inside the scope.
class ScopedWorldBudget
{
public:
    explicit ScopedWorldBudget(std::int64_t v) { og::script::g_test_world_instruction_budget = v; }
    ~ScopedWorldBudget() { og::script::g_test_world_instruction_budget = 0; }
    ScopedWorldBudget(const ScopedWorldBudget&) = delete;
    ScopedWorldBudget& operator=(const ScopedWorldBudget&) = delete;
};

// A mode tick's death scan for the tests below: every dead walker of the
// level being run that is not queued yet is scheduled to come back in three
// ticks.
constexpr const char* kScheduleTheDead =
    "local function schedule_the_dead()\n"
    "  local obs = og.oblist()\n"
    "  for k = 1, #obs do\n"
    "    local w = obs[k]\n"
    "    if w:dead() ~= 0 then\n"
    "      if not og.respawn_pending(w) then\n"
    "        og.respawn_schedule(w, 3)\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "end\n";

// A Lua helper every test chunk shares: whether a pcall's error is the
// stale-handle error.
constexpr const char* kStaleHelper =
    "local function stale(err)\n"
    "  return string.find(err, 'stale or dead entity handle', 1, true) ~= nil\n"
    "end\n";

// The entry level is the fixture's TestGameWorld (level 1, a 40x60 grass
// grid, the real entity services); every other level is a bare GameWorld
// with its own grass grid. Nothing makes the entry level the root of a
// mission until a level is added, so a test that adds none runs a lone level.
class MissionScripts : public ::testing::Test
{
protected:
    og::test::ScopedPackStoreState pack_store_restore_;
    TestGameWorld tw{1};

    ~MissionScripts() override { og::script::unregister_pack_scripts(kTestPack); }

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

    // A hero (character record `guy_id`) of `team` at (x, y) in `level`.
    walker* hero(GameWorld& level, int team, short x, short y, int guy_id)
    {
        walker* w = spawn(level, team, x, y);
        w->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
        w->myguy->id = guy_id;
        return w;
    }

    // Kills `w` the way the sim does, in the level it stands in.
    void kill(walker* w)
    {
        GameWorld* level = og::mission::level_of(*w);
        ASSERT_NE(nullptr, level);
        MissionLevelScope in_level(*level);
        w->set_dead(1);
        w->death();
    }

    // Makes the entry level a scripted (mode) level.
    void scripted() { root().type = static_cast<char>(root().type | GameWorld::TYPE_SCRIPTED); }

    void lua(const std::string& source, const char* chunk = "mission.lua")
    {
        og::script::register_pack_script({kTestPack, chunk, std::string(kStaleHelper) + source});
    }

    const std::vector<std::string>& vm_log() { return root().scripts().host().log(); }

    bool vm_error_contains(const std::string& needle)
    {
        for (const og::script::ScriptError& e : root().scripts().host().errors()) {
            if (e.message.find(needle) != std::string::npos)
                return true;
        }
        return false;
    }

    std::string vm_errors()
    {
        std::string out;
        for (const og::script::ScriptError& e : root().scripts().host().errors())
            out += e.message + "\n";
        return out;
    }

    // One on_tick dispatch of the entry level, outside any tick.
    void dispatch_entry_tick() { hooks::level_tick(&root()); }

    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
            root().tick();
    }
};

}  // namespace

// --- og.mission_levels, og.level_id, og.in_level --------------------------------

TEST_F(MissionScripts, in_level_runs_fn_in_that_level_and_returns_what_it_returns)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 1, 160, 160);
    spawn(third, 2, 200, 200);
    spawn(third, 2, 240, 200);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local levels = og.mission_levels()\n"
        "    og.log('levels', #levels, levels[1], levels[2], levels[3])\n"
        "    og.log('in 2', og.in_level(2, function(a, b)\n"
        "      return og.level_id(), a + b, #og.oblist()\n"
        "    end, 4, 5))\n"
        "    og.log('in 3', og.in_level(3, function()\n"
        "      return og.level_id(), #og.oblist()\n"
        "    end))\n"
        "    og.log('nested', og.in_level(2, function()\n"
        "      return og.in_level(3, og.level_id), og.level_id()\n"
        "    end))\n"
        "    og.log('same', og.in_level(1, function(...)\n"
        "      return select('#', ...), og.level_id()\n"
        "    end, nil, nil))\n"
        "    og.log('made', og.in_level(3, function()\n"
        "      return og.entity_id(og.add_ob('living', " + std::to_string(FAMILY_SOLDIER) + "))\n"
        "    end))\n"
        "    og.log('back', og.level_id(), #og.oblist())\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "levels\t3\t1\t2\t3")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "in 2\t2\t9\t1")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "in 3\t3\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "nested\t3\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "same\t2\t1"))
        << "the level being run: fn is simply called with every argument\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "back\t1\t1")) << join(vm_log());
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();

    // The walker made inside og.in_level(3) is in level 3, with an id no
    // other level's entity has.
    ASSERT_EQ(3u, third.oblist.size());
    const walker* made = third.oblist.back().get();
    EXPECT_TRUE(contains(vm_log(), "made\t" + std::to_string(made->entity_id()))) << join(vm_log());
    EXPECT_EQ(nullptr, root().find_by_id(made->entity_id()));
    EXPECT_EQ(nullptr, second.find_by_id(made->entity_id()));
    std::set<std::uint32_t> ids;
    std::size_t entities = 0;
    for (GameWorld* level : {&root(), &second, &third}) {
        for (const auto& entry : level->oblist) {
            ids.insert(entry->entity_id());
            ++entities;
        }
    }
    EXPECT_EQ(entities, ids.size()) << "every entity of the mission has its own id";
}

// og.living_count() answers the head-count of the whole mission, the livings
// of every level asleep or awake, from whichever level asks: it is the count
// that throttles spawning (design 4.2). A lone level answers its own.
// Break: og.living_count answering the level being run alone.
TEST_F(MissionScripts, living_count_answers_the_livings_of_every_level_of_the_mission)
{
    spawn(root(), 0, 64, 64);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if #og.mission_levels() == 1 then\n"
        "      og.log('lone', og.living_count())\n"
        "    else\n"
        "      og.log('mission', og.living_count(), og.in_level(2, og.living_count),\n"
        "             og.in_level(3, og.living_count))\n"
        "    end\n"
        "  end,\n"
        "})\n");
    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "lone\t1")) << join(vm_log());

    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 1, 160, 160);
    spawn(second, 1, 200, 160);
    spawn(second, 2, 240, 160);
    spawn(third, 2, 200, 200);
    spawn(third, 2, 240, 200);
    ASSERT_FALSE(og::mission::is_awake(second));
    ASSERT_FALSE(og::mission::is_awake(third));
    ASSERT_EQ(1, root().living_count);
    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "mission\t6\t6\t6"))
        << "one living in the entry level, three and two in the sleeping levels\n"
        << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

TEST_F(MissionScripts, in_level_on_a_sleeping_level_reads_the_missions_clock_and_settings)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 160);
    // Set after the level joined, so the level's own copies are stale: only
    // the hand-over of the mission's state can show them inside og.in_level.
    root().tick_count_ = 41;
    root().my_team = 2;
    root().set_level_tick_count(7);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('clock', og.world_tick(), og.in_level(2, og.world_tick))\n"
        "    og.log('team', og.my_team(), og.in_level(2, og.my_team))\n"
        "    og.log('awake', og.level_awake(1), og.level_awake(2), og.in_level(2, og.level_awake, 2))\n"
        "    og.log('ticks', og.level_tick(), og.in_level(2, og.level_tick))\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "clock\t41\t41")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "team\t2\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "awake\ttrue\tfalse\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "ticks\t7\t0")) << "each level keeps its own tick count\n"
                                                    << join(vm_log());
    EXPECT_FALSE(og::mission::is_awake(second)) << "og.in_level does not wake a level";
    EXPECT_EQ(41u, root().tick_count_);
    EXPECT_EQ(2, root().my_team);
}

TEST_F(MissionScripts, og_rand_inside_in_level_draws_from_that_levels_stream)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 160);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('rand', og.in_level(2, og.rand, 1000000), og.rand(1000000))\n"
        "  end,\n"
        "})\n");
    root().scripts();  // the VM is built before the streams are copied
    og::sim::SimRandom entry_stream = root().rng_;
    og::sim::SimRandom second_stream = second.rng_;
    ASSERT_NE(entry_stream.state_, second_stream.state_);

    dispatch_entry_tick();
    const std::uint32_t inner = second_stream.next(1000000);
    const std::uint32_t outer = entry_stream.next(1000000);
    EXPECT_TRUE(contains(vm_log(), "rand\t" + std::to_string(inner) + "\t" + std::to_string(outer)))
        << "level 2's draw comes from level 2's stream and the entry level's stream is untouched\n"
        << join(vm_log());
    EXPECT_EQ(second_stream.state_, second.rng_.state_);
    EXPECT_EQ(entry_stream.state_, root().rng_.state_);
}

TEST_F(MissionScripts, an_error_inside_in_level_restores_the_level_being_run_and_reaches_the_caller)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 1, 160, 160);
    spawn(third, 1, 160, 160);
    spawn(third, 1, 200, 160);
    root().tick_count_ = 41;
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local ok, err = pcall(og.in_level, 2, function()\n"
        "      og.in_level(3, error, 'deep')\n"
        "    end)\n"
        "    og.log('caught', ok, err, og.level_id(), #og.oblist(), og.world_tick())\n"
        "    og.in_level(2, error, 'uncaught')\n"
        "    og.log('never')\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "caught\tfalse\tdeep\t1\t1\t41")) << join(vm_log());
    EXPECT_FALSE(contains(vm_log(), "never"));
    EXPECT_TRUE(vm_error_contains("uncaught")) << vm_errors();
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_EQ(41u, root().tick_count_) << "the mission's state is back on the entry level";
    {
        // The entry level holds the mission's state again, so a level can be
        // entered and left as before.
        MissionLevelScope in_third(third);
        EXPECT_EQ(&third, current_game->world);
        EXPECT_EQ(41u, third.tick_count_);
    }
    EXPECT_EQ(&root(), current_game->world);
}

TEST_F(MissionScripts, in_level_shares_the_instruction_budget_of_the_entry_that_called_it)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 160);
    ScopedWorldBudget budget(1000000);
    const std::string spin = "local x = 0\nfor i = 1, 300000 do\n  x = x + i\nend\n";
    struct Case {
        bool outer_spins;
        bool inner_spins;
        bool expect_trip;
        const char* arm;
    };
    const Case kCases[] = {
        {true, false, false, "control: the spin in the hook alone fits"},
        {false, true, false, "control: the spin inside og.in_level alone fits"},
        {true, true, true, "both spins share one budget and trip it"},
    };
    for (const Case& c : kCases) {
        SCOPED_TRACE(c.arm);
        lua("og.register_level_hooks(1, {\n"
            "  on_tick = function(level, tick)\n" +
            std::string(c.outer_spins ? spin : "") +
            "    og.in_level(2, function()\n" + std::string(c.inner_spins ? spin : "") +
            "    end)\n"
            "    og.log('done')\n"
            "  end,\n"
            "})\n");
        dispatch_entry_tick();
        EXPECT_EQ(c.expect_trip, vm_error_contains("instruction budget exceeded")) << vm_errors();
        EXPECT_EQ(!c.expect_trip, contains(vm_log(), "done")) << join(vm_log());
        EXPECT_EQ(&root(), current_game->world);
    }
}

// --- Handles belong to a level ------------------------------------------------

TEST_F(MissionScripts, a_handle_of_a_walker_in_another_level_is_stale_inside_in_level_and_usable_after)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 176);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local hero = og.oblist()[1]\n"
        "    local ok, err = og.in_level(2, pcall, hero.xpos, hero)\n"
        "    og.log('hero in 2', ok, stale(err))\n"
        "    og.log('hero alive in 2', og.in_level(2, og.is_alive, hero))\n"
        "    og.log('hero after', hero:xpos(), og.is_alive(hero))\n"
        "    local red = og.in_level(2, function()\n"
        "      return og.oblist()[1]\n"
        "    end)\n"
        "    local ok2, err2 = pcall(red.ypos, red)\n"
        "    og.log('red in 1', ok2, stale(err2), og.is_alive(red))\n"
        "    og.log('red in 2', og.in_level(2, red.ypos, red))\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "hero in 2\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "hero alive in 2\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "hero after\t64\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "red in 1\tfalse\ttrue\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "red in 2\t176")) << join(vm_log());
}

TEST_F(MissionScripts, a_dying_walkers_handle_is_gone_in_another_level_also_in_its_own_dispatch)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* red = spawn(second, 1, 160, 176);
    lua("og.register_level_hooks(2, {\n"
        "  on_entity_death = function(ent)\n"
        "    local ok, err = og.in_level(1, pcall, ent.ypos, ent)\n"
        "    og.log('dying in 1', ok, stale(err), og.in_level(1, og.is_alive, ent))\n"
        "    og.log('dying in 2', ent:ypos(), og.level_id())\n"
        "  end,\n"
        "})\n");

    {
        // In the entry level the id index does not know the walker, so only
        // its death dispatch could still reach it.
        MissionLevelScope in_second(second);
        red->set_dead(1);
        hooks::level_entity_death(red);
    }
    EXPECT_TRUE(contains(vm_log(), "dying in 1\tfalse\ttrue\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "dying in 2\t176\t2")) << join(vm_log());
}

TEST_F(MissionScripts, an_entity_hook_follows_its_entity_into_another_level)
{
    spawn(root(), 0, 64, 64);
    walker* red = spawn(root(), 1, 160, 176);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.set_entity_hooks(og.oblist()[2], { on_death = function(ent)\n"
        "      og.log('own death', og.entity_id(ent), og.level_id(), ent:xpos())\n"
        "    end })\n"
        "  end,\n"
        "})\n");
    dispatch_entry_tick();
    ASSERT_TRUE(og::mission::move_now(*red, second, 208, 224));
    {
        MissionLevelScope in_second(second);
        red->set_dead(1);
        red->death();
    }
    EXPECT_TRUE(contains(vm_log(), "own death\t" + std::to_string(red->entity_id()) + "\t2\t208"))
        << join(vm_log()) << vm_errors();
}

// --- walker:send_to_level -------------------------------------------------------

TEST_F(MissionScripts, send_to_level_moves_the_walker_at_the_end_of_the_tick)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("local kept = nil\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 1 then\n"
        "      kept = og.oblist()[1]\n"
        "      og.log('sent', kept:send_to_level(2, 96, 112))\n"
        "      og.log('again', kept:send_to_level(2, 128, 128))\n"
        "      og.log('still', og.level_id(), kept:xpos(), kept:ypos())\n"
        "    elseif tick == 2 then\n"
        "      local ok, err = pcall(kept.xpos, kept)\n"
        "      og.log('kept in 1', ok, stale(err))\n"
        "      og.log('kept via 2', og.in_level(2, kept.xpos, kept))\n"
        "    end\n"
        "  end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('in 2', tick, kept:xpos(), kept:ypos())\n"
        "  end,\n"
        "})\n");

    tick();
    EXPECT_TRUE(contains(vm_log(), "sent\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "again\tfalse")) << "the first request of a tick wins\n"
                                                    << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "still\t1\t64\t64")) << "nothing moves before the end of the tick\n"
                                                       << join(vm_log());
    EXPECT_EQ(&second, og::mission::level_of(*hero));
    EXPECT_EQ(96, hero->xpos());
    EXPECT_EQ(112, hero->ypos());
    EXPECT_EQ(og::mission::TransferOutcome::Moved, mission().last_outcome(hero->entity_id()));

    tick();
    EXPECT_TRUE(contains(vm_log(), "kept in 1\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "kept via 2\t96")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "in 2\t1\t96\t112")) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

TEST_F(MissionScripts, send_to_level_outside_a_tick_waits_for_the_next_ticks_moves)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 0 then\n"
        "      og.log('sent', og.oblist()[1]:send_to_level(2, 96, 112))\n"
        "    end\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "sent\ttrue")) << join(vm_log());
    EXPECT_EQ(&root(), og::mission::level_of(*hero)) << "queued, not moved";
    ASSERT_EQ(1u, mission().transfers().size());
    EXPECT_EQ(og::mission::TransferKind::Script, mission().transfers().front().kind);

    tick();
    EXPECT_EQ(&second, og::mission::level_of(*hero));
    EXPECT_EQ(96, hero->xpos());
    EXPECT_EQ(112, hero->ypos());
}

// A script's move tells the display one move: the walker's, a script's, from
// the entry level to the level it was sent to, stamped with it.
// Break: the event telling the move's kind as a stair (every move a stair).
TEST_F(MissionScripts, send_to_level_tells_the_display_one_script_move)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 1 then\n"
        "      og.log('sent', og.oblist()[1]:send_to_level(2, 96, 112))\n"
        "    end\n"
        "  end,\n"
        "})\n");

    tw.events.clear();
    tick();
    ASSERT_EQ(&second, og::mission::level_of(*hero)) << join(vm_log());
    og::test::expect_one_told_move(tw.events, hero->entity_id(),
                                   og::mission::TransferKind::Script, 0,
                                   og::mission::index_of(second), root().tick_count_);
}

TEST_F(MissionScripts, send_to_level_refuses_weapons_effects_and_treasure)
{
    walker* hero = spawn(root(), 0, 64, 64);
    spawn(root(), 0, 96, 64);
    walker* knife = root().add_weap_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    knife->setxy(128, 64);
    walker* mark = root().add_fx_ob(Order::FX, FAMILY_MARKER);
    ASSERT_NE(nullptr, mark);
    mark->setxy(160, 64);
    walker* stain = spawn(root(), 0, 192, 64, Order::Treasure, FAMILY_STAIN);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("local function try(label, list)\n"
        "  for i = 1, #list do\n"
        "    og.log(label, list[i]:order(), list[i]:send_to_level(2, 96, 96))\n"
        "  end\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    try('weapon', og.weaplist())\n"
        "    try('effect', og.fxlist())\n"
        "    local obs = og.oblist()\n"
        "    og.log('treasure', obs[3]:order(), obs[3]:send_to_level(2, 96, 96))\n"
        "    og.log('home', obs[2]:send_to_level(1, 96, 96))\n"
        "    og.log('hero', obs[1]:send_to_level(2, 96, 96))\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "weapon\t1\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "effect\t4\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "treasure\t2\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "home\tfalse")) << "a walker already in that level\n"
                                                   << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "hero\ttrue")) << join(vm_log());
    ASSERT_EQ(1u, mission().transfers().size()) << "only the hero's move is queued";
    EXPECT_EQ(hero->entity_id(), mission().transfers().front().entity_id);
    EXPECT_NE(nullptr, stain);
}

// A hidden walker (a possession rider, a buried skeleton) is never sent on
// its own: the end of the tick would drop its move, so the script is told no
// and nothing is queued; the same walker in sight is sent.
TEST_F(MissionScripts, send_to_level_refuses_a_hidden_walker)
{
    walker* rider = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    rider->set_hidden(true);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('sent', og.find_by_id(" + std::to_string(rider->entity_id()) +
        "):send_to_level(2, 96, 96))\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "sent\tfalse")) << join(vm_log());
    EXPECT_TRUE(mission().transfers().empty()) << "nothing is queued";

    rider->set_hidden(false);
    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "sent\ttrue")) << "in sight it is sent\n" << join(vm_log());
    EXPECT_EQ(1u, mission().transfers().size());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// A pack's script lays a marker in the effect list (og.add_fx_ob) and gives
// it to a hero (set_owner), then sends him to another level. The marker
// stays and remembers him. The next level's script sends him back: the
// marker is his again on the tick he lands, and the first script reads it as
// his on its next tick. Nothing in the effect list takes a turn, so only the
// move that brings the two into one level can give it back.
// Break: take_up_on_arrival not asking the effect list (the marker stays
// nobody's).
TEST_F(MissionScripts, an_effect_a_script_gave_a_hero_is_his_again_on_the_tick_he_comes_back)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(third, 1, 400, 400);  // a foe in a sleeping level keeps the mission going
    const std::string hero_id = std::to_string(hero->entity_id());
    lua("local mark = nil\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 1 then\n"
        "      local h = og.find_by_id(" + hero_id + ")\n"
        "      mark = og.add_fx_ob('fx', " + std::to_string(FAMILY_MARKER) + ")\n"
        "      mark:set_owner(h)\n"
        "      og.log('sent', h:send_to_level(2, 96, 96))\n"
        "    else\n"
        "      local owner = mark:owner()\n"
        "      og.log('owner', tick, owner and og.entity_id(owner) or 0)\n"
        "    end\n"
        "  end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 1 then\n"
        "      og.log('back', og.find_by_id(" + hero_id + "):send_to_level(1, 64, 64))\n"
        "    end\n"
        "  end,\n"
        "})\n");

    tick();
    ASSERT_TRUE(contains(vm_log(), "sent\ttrue")) << join(vm_log()) << vm_errors();
    walker* mark = nullptr;
    for (const auto& uptr : root().fxlist)
        if (uptr != nullptr && uptr->query_order() == Order::FX &&
            static_cast<int>(static_cast<unsigned char>(uptr->family())) == FAMILY_MARKER)
            mark = uptr.get();
    ASSERT_NE(nullptr, mark) << "the script laid it in the effect list";
    ASSERT_EQ(&second, og::mission::level_of(*hero)) << "he goes";
    ASSERT_EQ(nullptr, mark->owner());
    ASSERT_EQ(hero->entity_id(), mark->remembered_owner_id()) << "the marker stays and remembers him";

    tick();
    ASSERT_TRUE(contains(vm_log(), "back\ttrue")) << join(vm_log()) << vm_errors();
    ASSERT_EQ(&root(), og::mission::level_of(*hero)) << "he comes back";
    EXPECT_TRUE(contains(vm_log(), "owner\t2\t0")) << "nobody's while he was away\n"
                                                   << join(vm_log());
    EXPECT_EQ(hero, mark->owner()) << "his again on the tick he lands";
    EXPECT_EQ(0u, mark->remembered_owner_id());

    tick();
    EXPECT_TRUE(contains(vm_log(), "owner\t3\t" + hero_id)) << "the script reads it as his\n"
                                                           << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// A thing left by its owner in another level names him: his entity id and
// the number of his level. A thing whose owner stands in its own level, a
// thing that remembers nobody, and a thing whose remembered owner died
// answer nil.
TEST_F(MissionScripts, owner_elsewhere_names_the_owner_a_thing_was_left_by_while_he_lives)
{
    walker* here = spawn(root(), 0, 64, 64);
    walker* left = spawn(root(), 0, 96, 64);
    walker* fallen_left = spawn(root(), 0, 128, 64);
    walker* nobodys = spawn(root(), 0, 160, 64);
    GameWorld& second = add_level(2);
    walker* owner = spawn(second, 0, 400, 400);
    walker* fallen = spawn(second, 0, 300, 400);
    here->set_owner(spawn(root(), 0, 200, 200));
    left->set_owner(owner);
    fallen_left->set_owner(fallen);
    ASSERT_EQ(owner->entity_id(), left->remembered_owner_id());
    ASSERT_EQ(nullptr, left->owner());
    fallen->set_dead(1);
    const auto id = [](const walker* w) { return std::to_string(w->entity_id()); };
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('left', og.find_by_id(" + id(left) + "):owner_elsewhere())\n"
        "    og.log('here', og.find_by_id(" + id(here) + "):owner_elsewhere())\n"
        "    og.log('fallen', og.find_by_id(" + id(fallen_left) + "):owner_elsewhere())\n"
        "    og.log('nobody', og.find_by_id(" + id(nobodys) + "):owner_elsewhere())\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "left\t" + id(owner) + "\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "here\tnil")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "fallen\tnil")) << "a dead owner is today's rule\n"
                                                    << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "nobody\tnil")) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// set_owner_by_id points a thing at an owner in its own level, remembers one
// in another (no pointer crosses levels), and leaves the thing as it is for
// an id that is no entity id or that no level holds.
TEST_F(MissionScripts, set_owner_by_id_points_at_an_owner_here_and_remembers_one_elsewhere)
{
    walker* thing = spawn(root(), 0, 64, 64);
    walker* near_owner = spawn(root(), 0, 96, 64);
    GameWorld& second = add_level(2);
    walker* far_owner = spawn(second, 0, 400, 400);
    const auto id = [](const walker* w) { return std::to_string(w->entity_id()); };
    lua("local call = 0\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local thing = og.find_by_id(" + id(thing) + ")\n"
        "    call = call + 1\n"
        "    if call == 1 then\n"
        "      thing:set_owner_by_id(" + id(near_owner) + ")\n"
        "    elseif call == 2 then\n"
        "      thing:set_owner_by_id(" + id(far_owner) + ")\n"
        "    else\n"
        "      thing:set_owner_by_id(0)\n"
        "      thing:set_owner_by_id(-5)\n"
        "      thing:set_owner_by_id(8589934592)\n"
        "      thing:set_owner_by_id(4000000000)\n"
        "    end\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_EQ(near_owner, thing->owner()) << "a pointer in its own level";
    EXPECT_EQ(0u, thing->remembered_owner_id());
    dispatch_entry_tick();
    EXPECT_EQ(nullptr, thing->owner()) << "no pointer into another level";
    EXPECT_EQ(far_owner->entity_id(), thing->remembered_owner_id()) << "remembered instead";
    dispatch_entry_tick();
    EXPECT_EQ(nullptr, thing->owner());
    EXPECT_EQ(far_owner->entity_id(), thing->remembered_owner_id())
        << "no entity id, and an id no level holds, change nothing";
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// og.family_tuning serves the tuning a walker of that family reads, by the
// family's number, and refuses a number that is no family's.
TEST_F(MissionScripts, family_tuning_serves_a_familys_table_by_its_number)
{
    walker* soldier = spawn(root(), 0, 64, 64);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local mine = og.family_id('fx', 'core:mine')\n"
        "    og.log('mine', og.family_tuning('fx', mine).mine_cap)\n"
        "    og.log('same', og.family_tuning('living', og.find_by_id(" +
        std::to_string(soldier->entity_id()) + "):family()) == og.tuning(og.find_by_id(" +
        std::to_string(soldier->entity_id()) + ")))\n"
        "    for _, n in ipairs({-1, 256}) do\n"
        "      local ok, err = pcall(og.family_tuning, 'fx', n)\n"
        "      og.log('refused', n, ok, string.find(err, 'is not a family number', 1, true) ~= nil)\n"
        "    end\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "mine\t3")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "same\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "refused\t-1\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "refused\t256\tfalse\ttrue")) << join(vm_log());
}

// --- walker:level_id ------------------------------------------------------------

// A walker's level number is the level that holds it. Its handle resolves
// only while that level is being run, so the entry level's hero reads 1, the
// walkers of levels 2 and 3 read 2 and 3 inside og.in_level, and a handle of
// level 2 is stale in the entry level. A walker moved to level 2 reads 2
// through its old handle, inside og.in_level(2). `self.level` stays the
// walker's experience level.
TEST_F(MissionScripts, level_id_of_a_walker_is_the_level_that_holds_it)
{
    walker* hero = spawn(root(), 0, 64, 64);
    hero->stats()->set_level(4);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 1, 160, 176);
    spawn(third, 2, 200, 200);
    lua("local kept = nil\n"
        "local function first_level_id()\n"
        "  return og.oblist()[1]:level_id()\n"
        "end\n"
        "local function first()\n"
        "  return og.oblist()[1]\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if kept == nil then\n"
        "      kept = og.oblist()[1]\n"
        "      og.log('entry', kept:level_id(), type(kept.level), kept.level)\n"
        "      og.log('interior', og.in_level(2, first_level_id), og.in_level(3, first_level_id))\n"
        "      local red = og.in_level(2, first)\n"
        "      local ok, err = pcall(red.level_id, red)\n"
        "      og.log('red in 1', ok, stale(err))\n"
        "      og.log('red in 2', og.in_level(2, red.level_id, red))\n"
        "    else\n"
        "      local ok, err = pcall(kept.level_id, kept)\n"
        "      og.log('moved in 1', ok, stale(err))\n"
        "      og.log('moved in 2', og.in_level(2, kept.level_id, kept))\n"
        "    end\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    ASSERT_TRUE(og::mission::move_now(*hero, second, 96, 96));
    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "entry\t1\tnumber\t4"))
        << "the level number is level_id(); self.level is still the experience level\n"
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "interior\t2\t3")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "red in 1\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "red in 2\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "moved in 1\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "moved in 2\t2")) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// A walker whose handle resolves but whom no level's lists hold (here one
// the entity factory made and nothing placed, met in a death dispatch of
// level 2) reads the number of the level being run, not the entry level's.
TEST_F(MissionScripts, level_id_of_a_walker_no_level_holds_is_the_level_being_run)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 176);
    lua("og.register_level_hooks(2, {\n"
        "  on_entity_death = function(ent)\n"
        "    og.log('unheld', ent:level_id(), og.level_id(), og.entity_id(ent))\n"
        "  end,\n"
        "})\n");
    std::unique_ptr<walker> unheld = root().entity_factory(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, unheld);
    ASSERT_EQ(nullptr, og::mission::level_of(*unheld));
    {
        MissionLevelScope in_second(second);
        unheld->set_dead(1);
        hooks::level_entity_death(unheld.get());
    }
    EXPECT_TRUE(contains(vm_log(), "unheld\t2\t2\t0")) << join(vm_log()) << vm_errors();
}

// --- The fill's strength census ---------------------------------------------------

// lineup.census_power adds up the heroes of every level of a mission, the
// same from whichever level it is asked: team 0 has a hero in the entry level
// and one in level 2, team 1 a far stronger one in level 2, and team 2's
// soldier, who carries no guy, adds nothing. The reference is the weaker
// team's sum, team 0's two heroes together.
TEST_F(MissionScripts, the_fills_power_census_adds_up_every_level)
{
    og::test::mount_core_pack();
    walker* first = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* other = spawn(second, 0, 160, 160);
    walker* strong = spawn(second, 1, 200, 160);
    spawn(second, 2, 240, 160);
    for (walker* w : {first, other, strong})
        w->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
    strong->stats()->set_level(9);
    strong->stats()->set_max_hitpoints(2000.0f);
    strong->stats()->set_hitpoints(2000.0f);
    lua("local lineup = og.use('core:lineup')\n"
        "local function census_here()\n"
        "  return lineup.census_power(og.oblist())\n"
        "end\n"
        "local function powers_here()\n"
        "  local obs = og.oblist()\n"
        "  return lineup.walker_power(obs[1]), lineup.walker_power(obs[2])\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('powers', lineup.walker_power(og.oblist()[1]), og.in_level(2, powers_here))\n"
        "    local ref, sums = census_here()\n"
        "    og.log('from 1', ref, sums[1], sums[2], sums[3], sums[4])\n"
        "    ref, sums = og.in_level(2, census_here)\n"
        "    og.log('from 2', ref, sums[1], sums[2], sums[3], sums[4])\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    long long p_first = 0;
    long long p_other = 0;
    long long p_strong = 0;
    for (const std::string& line : vm_log()) {
        if (line.rfind("powers\t", 0) == 0) {
            std::istringstream in(line.substr(std::string("powers\t").size()));
            in >> p_first >> p_other >> p_strong;
        }
    }
    ASSERT_GT(p_first, 0) << join(vm_log()) << vm_errors();
    ASSERT_GT(p_other, 0);
    ASSERT_GT(p_strong, p_first + p_other) << "team 1 is the stronger side";
    const std::string team_0 = std::to_string(p_first + p_other);
    const std::string sums = team_0 + "\t" + team_0 + "\t" + std::to_string(p_strong) + "\t0\t0";
    EXPECT_TRUE(contains(vm_log(), "from 1\t" + sums))
        << "both of team 0's heroes and team 1's, whichever level they are in\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "from 2\t" + sums)) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// --- Level numbers outside the mission, and the lone level ------------------------

TEST_F(MissionScripts, a_number_outside_the_mission_is_a_script_error_for_every_level_binding)
{
    spawn(root(), 0, 64, 64);
    walker* edge = spawn(root(), 0, 96, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("local function try(label, f, ...)\n"
        "  local ok, err = pcall(f, ...)\n"
        "  og.log(label, ok, err)\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local hero = og.oblist()[1]\n"
        "    local edge = og.oblist()[2]\n"
        "    try('in_level', og.in_level, 9, og.level_id)\n"
        "    try('awake', og.level_awake, 9)\n"
        "    try('wake', og.wake_level, 9)\n"
        "    try('wake negative', og.wake_level, -1)\n"
        "    try('send', hero.send_to_level, hero, 9, 96, 96)\n"
        "    try('wide', og.in_level, 4294967297, og.level_id)\n"
        "    try('negative', og.level_awake, -1)\n"
        "    try('far x', hero.send_to_level, hero, 2, 65632, 112)\n"
        "    try('far y', hero.send_to_level, hero, 2, 96, -32769)\n"
        "    try('edge', edge.send_to_level, edge, 2, 32767, -32768)\n"
        "    local ok, err = pcall(og.in_level, 2, 5)\n"
        "    og.log('not a function', ok, string.find(err, 'function expected', 1, true) ~= nil)\n"
        "  end,\n"
        "})\n");
    lua("og.in_level(1, og.level_id)\n", "top_level.lua");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "in_level\tfalse\tog.in_level: level 9 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "awake\tfalse\tog.level_awake: level 9 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wake\tfalse\tog.wake_level: level 9 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wake negative\tfalse\tog.wake_level: level -1 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "send\tfalse\tsend_to_level: level 9 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wide\tfalse\tog.in_level: level 4294967297 is not in the mission"))
        << "a number too large for a level number never wraps onto a level\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "negative\tfalse\tog.level_awake: level -1 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "far x\tfalse\tsend_to_level: position (65632, 112) is out of range"))
        << "a position too large for a walker never wraps onto another spot\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "far y\tfalse\tsend_to_level: position (96, -32769) is out of range"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "edge\ttrue\ttrue")) << "the extreme positions a walker can hold\n"
                                                       << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "not a function\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(vm_error_contains("og.in_level: the world API is dispatch-time only")) << vm_errors();
    ASSERT_EQ(1u, mission().transfers().size()) << "only the move to a position a walker can hold";
    const og::mission::TransferRequest& queued = mission().transfers().front();
    EXPECT_EQ(edge->entity_id(), queued.entity_id);
    EXPECT_EQ(32767, queued.x);
    EXPECT_EQ(-32768, queued.y);
}

TEST_F(MissionScripts, a_lone_world_is_a_mission_of_one_level)
{
    lua("og.register_level_hooks(1, {\n"
        "  on_entity_spawn = function(ent)\n"
        "    og.log('spawned', og.is_alive(ent))\n"
        "  end,\n"
        "  on_tick = function(level, tick)\n"
        "    local levels = og.mission_levels()\n"
        "    og.log('levels', #levels, levels[1])\n"
        "    og.log('awake', og.level_awake(1))\n"
        "    og.log('other', pcall(og.level_awake, 2))\n"
        "    og.log('wake self', og.wake_level(1), og.level_awake(1))\n"
        "    og.log('wake other', pcall(og.wake_level, 2))\n"
        "    og.log('same', og.in_level(1, function(a, b)\n"
        "      return og.level_id(), a + b\n"
        "    end, 2, 3))\n"
        "    og.log('elsewhere', pcall(og.in_level, 2, og.level_id))\n"
        "    og.log('home', og.oblist()[1]:send_to_level(1, 96, 96))\n"
        "    og.log('level_id', og.oblist()[1]:level_id())\n"
        "  end,\n"
        "})\n");

    // A walker of another world, met in a dispatch of this lone level (its
    // id is in no index here): the dispatch's handle keeps reaching it, as
    // handles always did outside a mission.
    GameWorld other(5u);
    other.clear();
    other.create_new_grid();
    other.entity_factory = root().entity_factory;
    other.entity_configurator = root().entity_configurator;
    other.entity_derived_stats = root().entity_derived_stats;
    walker* stray = other.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, stray);
    ASSERT_EQ(nullptr, root().find_by_id(stray->entity_id()));
    EXPECT_TRUE(contains(vm_log(), "spawned\ttrue")) << join(vm_log());

    spawn(root(), 0, 64, 64);
    dispatch_entry_tick();
    EXPECT_EQ(nullptr, root().mission()) << "the scripts made no mission of the lone level";
    EXPECT_TRUE(contains(vm_log(), "levels\t1\t1")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "awake\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "other\tfalse\tog.level_awake: level 2 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wake self\ttrue\ttrue")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wake other\tfalse\tog.wake_level: level 2 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "same\t1\t5")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "elsewhere\tfalse\tog.in_level: level 2 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "home\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "level_id\t1")) << join(vm_log());
}

// --- Hooks -------------------------------------------------------------------------

// The mission's own hooks are the entry level's in every level. A scripted
// mission runs the entry level's on_mode_init and on_mode_tick on its tick,
// handed the entry level's number and tick count; the two dispatchers,
// handed the second level, run the entry level's hooks with the entry
// level's number and tick count all the same; for a hero revived in the
// second level it runs the entry level's on_respawn inside the second level;
// and the lineup step, handed the second level, runs the entry level's hook.
// The second level's own table of the four never runs.
// Break: level_respawn looking on_respawn up by the number of the level being
// run (the second level's hook runs).
// Break: level_mode_init and level_mode_tick looking their hook up by the
// number of the level they are handed (the second level's hooks run).
// Break: level_mode_tick handing the tick count of the level it is handed
// (30, the second level's).
TEST_F(MissionScripts, the_missions_own_hooks_are_the_entry_levels_in_every_level)
{
    scripted();
    GameWorld& second = add_level(2);
    second.set_level_tick_count(30);
    walker* home_in_second = hero(root(), 0, 64, 64, 41);
    home_in_second->set_spawn_point(160, 160, 1);
    lua(std::string(kScheduleTheDead) +
        "og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) og.log('init', level, og.level_id()) end,\n"
        "  on_mode_tick = function(level, tick)\n"
        "    og.log('mode tick', level, tick, og.level_id())\n"
        "    schedule_the_dead()\n"
        "  end,\n"
        "  on_respawn = function(ent) og.log('respawn', og.entity_id(ent), og.level_id()) end,\n"
        "  on_lineup_stage = function(level) og.log('lineup', level, og.level_id()) end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_mode_init = function(level) og.log('level 2 init') end,\n"
        "  on_mode_tick = function(level, tick) og.log('level 2 mode tick') end,\n"
        "  on_respawn = function(ent) og.log('level 2 respawn') end,\n"
        "  on_lineup_stage = function(level) og.log('level 2 lineup') end,\n"
        "})\n");

    tick();
    EXPECT_TRUE(contains(vm_log(), "init\t1\t1")) << join(vm_log());
    const std::string entry_mode_tick =
        "mode tick\t1\t" + std::to_string(root().level_tick_count()) + "\t1";
    EXPECT_TRUE(contains(vm_log(), entry_mode_tick)) << "the entry level's tick count\n"
                                                     << join(vm_log());

    // Handed the second level, the two dispatchers still run the entry
    // level's hooks, with its number and its tick count (the second level
    // has run 30 ticks of its own).
    ASSERT_NE(root().level_tick_count(), second.level_tick_count());
    EXPECT_TRUE(hooks::level_mode_init(&second));
    hooks::level_mode_tick(&second);
    EXPECT_EQ(2, count_prefixed(vm_log(), "init\t1\t1")) << join(vm_log());
    EXPECT_EQ(2, count_prefixed(vm_log(), entry_mode_tick)) << join(vm_log());
    kill(home_in_second);
    for (int i = 0; i < 20 && home_in_second->dead(); ++i)
        tick();
    ASSERT_FALSE(home_in_second->dead()) << vm_errors();
    ASSERT_EQ(&second, og::mission::level_of(*home_in_second)) << "revived at home";
    EXPECT_TRUE(contains(vm_log(), "respawn\t" + std::to_string(home_in_second->entity_id()) +
                                       "\t2"))
        << join(vm_log());
    EXPECT_TRUE(hooks::level_lineup_stage(&second));
    EXPECT_TRUE(contains(vm_log(), "lineup\t1\t1")) << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "level 2")) << join(vm_log());
}

// A hero whose home is the second level dies in the entry level. When its
// respawn fires it stands up at home, in the second level, and on_respawn
// reads it there (its team and its level) with no script error.
// Break: respawn_run_timers dispatching on_respawn with the entry level being
// run (every read of the handle raises "stale or dead entity handle").
TEST_F(MissionScripts, on_respawn_reads_a_hero_revived_in_an_interior_level)
{
    scripted();
    GameWorld& second = add_level(2);
    walker* h = hero(root(), 3, 64, 64, 41);
    h->set_spawn_point(160, 160, 1);
    lua(std::string(kScheduleTheDead) +
        "og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) end,\n"
        "  on_mode_tick = function(level, tick) schedule_the_dead() end,\n"
        "  on_respawn = function(ent)\n"
        "    og.log('respawn', ent:team_num(), ent:level_id(), og.level_id())\n"
        "  end,\n"
        "})\n");
    tick();
    kill(h);
    for (int i = 0; i < 20 && h->dead(); ++i)
        tick();
    ASSERT_FALSE(h->dead()) << vm_errors();
    EXPECT_EQ(&second, og::mission::level_of(*h));
    EXPECT_EQ(160, h->xpos());
    EXPECT_EQ(160, h->ypos());
    EXPECT_TRUE(contains(vm_log(), "respawn\t3\t2\t2")) << join(vm_log()) << vm_errors();
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// og.declare_winner on the mode tick counts the heroes of every level: team
// 0's only live hero stands in the second level, so the win is the players'
// and the next level is the one after the entry level. The flush before it
// revives the second level's dead heroes where they lie, the queued one
// included (never moved home), and empties the queue.
// Break: mode_declare_winner looking for the hero in the entry level's list
// only (the players' win reads as a rematch of the entry level).
TEST_F(MissionScripts, a_winner_declared_on_the_mode_tick_counts_a_hero_in_an_interior_level)
{
    scripted();
    GameWorld& second = add_level(5);
    spawn(root(), 1, 400, 400);
    hero(second, 0, 160, 160, 41);
    walker* unqueued = hero(second, 0, 320, 320, 42);
    walker* queued = hero(second, 0, 420, 420, 43);
    queued->set_spawn_point(128, 128, 0);
    kill(unqueued);
    kill(queued);
    lua("og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) end,\n"
        "  on_mode_tick = function(level, tick)\n"
        "    og.in_level(5, function()\n"
        "      og.respawn_schedule(og.find_by_id(" + std::to_string(queued->entity_id()) + "), 100)\n"
        "    end)\n"
        "    og.log('queued', og.respawn_pending_count(0))\n"
        "    og.declare_winner(0)\n"
        "  end,\n"
        "})\n");

    tick();
    ASSERT_TRUE(contains(vm_log(), "queued\t1")) << join(vm_log()) << vm_errors();
    ASSERT_TRUE(root().mode.win_latched) << vm_errors();
    EXPECT_TRUE(root().mode.winner_is_player) << "the hero in the second level counts";
    EXPECT_EQ(2, root().mode.win_next_level) << "the level after the entry level";
    EXPECT_EQ(2, root().next_level);
    EXPECT_FALSE(unqueued->dead()) << "the unqueued hero is revived";
    EXPECT_EQ(&second, og::mission::level_of(*unqueued));
    EXPECT_EQ(320, unqueued->xpos());
    EXPECT_FALSE(queued->dead()) << "the queued hero is revived";
    EXPECT_EQ(&second, og::mission::level_of(*queued)) << "where it lay, not at home";
    EXPECT_EQ(420, queued->xpos());
    EXPECT_TRUE(root().respawn.respawn_queue.empty());
}

// og.declare_winner called from a hook that runs in an interior level's turn
// names the level after the entry level (not after the interior one) and
// counts the heroes of every level; the flush revives that level's dead
// heroes where they lie and empties the queue.
// Break: mode_declare_winner naming the next level from the number of the
// level being run (6, the level after the interior one).
TEST_F(MissionScripts, a_winner_declared_in_an_interior_levels_turn_names_the_level_after_the_entry)
{
    scripted();
    GameWorld& second = add_level(5);
    spawn(root(), 1, 400, 400);
    hero(second, 0, 160, 160, 41);
    walker* unqueued = hero(second, 0, 320, 320, 42);
    walker* queued = hero(second, 0, 420, 420, 43);
    queued->set_spawn_point(128, 128, 0);
    kill(unqueued);
    kill(queued);
    lua("local function schedule_queued()\n"
        "  local w = og.find_by_id(" + std::to_string(queued->entity_id()) + ")\n"
        "  if not og.respawn_pending(w) then\n"
        "    og.respawn_schedule(w, 100)\n"
        "  end\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) end,\n"
        "  on_mode_tick = function(level, tick) og.in_level(5, schedule_queued) end,\n"
        "})\n"
        "og.register_level_hooks(5, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('declared in', og.level_id())\n"
        "    og.declare_winner(0)\n"
        "  end,\n"
        "})\n");

    tick();
    ASSERT_FALSE(root().mode.win_latched) << "the second level wakes at the end of the first tick";
    ASSERT_EQ(1u, root().respawn.respawn_queue.size()) << vm_errors();
    tick();
    EXPECT_TRUE(contains(vm_log(), "declared in\t5")) << join(vm_log()) << vm_errors();
    ASSERT_TRUE(root().mode.win_latched);
    EXPECT_TRUE(root().mode.winner_is_player);
    EXPECT_EQ(2, root().mode.win_next_level) << "the level after the entry level";
    EXPECT_EQ(2, root().next_level);
    EXPECT_FALSE(unqueued->dead());
    EXPECT_EQ(&second, og::mission::level_of(*unqueued));
    EXPECT_EQ(320, unqueued->xpos());
    EXPECT_FALSE(queued->dead());
    EXPECT_EQ(&second, og::mission::level_of(*queued)) << "where it lay, not at home";
    EXPECT_EQ(420, queued->xpos());
    EXPECT_TRUE(root().respawn.respawn_queue.empty());
}

// og.end_level called from a hook that runs in an interior level's turn ends
// the match with the next level the script named; the flush before it
// revives that level's dead heroes where they lie and empties the queue.
// Break: the win flush reviving the unqueued heroes of the entry level only
// (the unqueued hero in the second level stays dead).
TEST_F(MissionScripts, a_level_ended_in_an_interior_levels_turn_revives_its_dead_where_they_lay)
{
    scripted();
    GameWorld& second = add_level(5);
    spawn(root(), 1, 400, 400);
    hero(second, 0, 160, 160, 41);
    walker* unqueued = hero(second, 0, 320, 320, 42);
    walker* queued = hero(second, 0, 420, 420, 43);
    queued->set_spawn_point(128, 128, 0);
    kill(unqueued);
    kill(queued);
    lua("local function schedule_queued()\n"
        "  local w = og.find_by_id(" + std::to_string(queued->entity_id()) + ")\n"
        "  if not og.respawn_pending(w) then\n"
        "    og.respawn_schedule(w, 100)\n"
        "  end\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) end,\n"
        "  on_mode_tick = function(level, tick) og.in_level(5, schedule_queued) end,\n"
        "})\n"
        "og.register_level_hooks(5, {\n"
        "  on_tick = function(level, tick) og.end_level(0, 7) end,\n"
        "})\n");

    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size()) << vm_errors();
    tick();
    ASSERT_TRUE(root().mode.win_latched) << vm_errors();
    EXPECT_EQ(7, root().next_level) << "the level the script named";
    EXPECT_FALSE(unqueued->dead());
    EXPECT_EQ(&second, og::mission::level_of(*unqueued));
    EXPECT_EQ(320, unqueued->xpos());
    EXPECT_FALSE(queued->dead());
    EXPECT_EQ(&second, og::mission::level_of(*queued)) << "where it lay, not at home";
    EXPECT_EQ(420, queued->xpos());
    EXPECT_TRUE(root().respawn.respawn_queue.empty());
}

TEST_F(MissionScripts, the_level_hooks_run_for_the_level_they_happen_in)
{
    lua("og.register_level_hooks(1, {\n"
        "  on_entity_spawn = function(ent) og.log('spawn', 1, og.level_id()) end,\n"
        "  on_entity_death = function(ent) og.log('death', 1, og.level_id()) end,\n"
        "  on_damage = function(target, attacker, amount) og.log('damage', 1, og.level_id()) end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_entity_spawn = function(ent) og.log('spawn', 2, og.level_id()) end,\n"
        "  on_entity_death = function(ent) og.log('death', 2, og.level_id()) end,\n"
        "  on_damage = function(target, attacker, amount) og.log('damage', 2, og.level_id()) end,\n"
        "})\n");
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* red = spawn(second, 1, 160, 160);
    {
        MissionLevelScope in_second(second);
        hooks::level_damage_gate(red, nullptr, 5, red);
        red->set_dead(1);
        red->death();
    }
    hooks::level_damage_gate(hero, nullptr, 5, hero);

    const std::vector<std::string> want = {"spawn\t1\t1", "spawn\t2\t2", "damage\t2\t2",
                                           "death\t2\t2", "damage\t1\t1"};
    std::vector<std::string> got;
    for (const std::string& line : vm_log()) {
        if (line.rfind("spawn", 0) == 0 || line.rfind("damage", 0) == 0 || line.rfind("death", 0) == 0)
            got.push_back(line);
    }
    EXPECT_EQ(join(want), join(got));
}

TEST_F(MissionScripts, a_levels_on_load_runs_when_it_wakes_and_its_on_tick_only_while_awake)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    og.log('entry', tick, og.level_awake(2), og.world_tick())\n"
        "  end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_load = function(level) og.log('load', level, og.world_tick()) end,\n"
        "  on_tick = function(level, tick) og.log('turn', level, tick, og.world_tick()) end,\n"
        "})\n");

    tick(3);
    EXPECT_EQ(0, count_prefixed(vm_log(), "load")) << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "turn")) << join(vm_log());
    const std::string clock_3 = std::to_string(root().tick_count_);
    EXPECT_EQ(1, count_prefixed(vm_log(), "entry\t3\tfalse\t")) << join(vm_log());

    ASSERT_TRUE(og::mission::move_now(*hero, second, 64, 64));
    tick();  // level 2 wakes at the end of this tick
    EXPECT_EQ(1, count_prefixed(vm_log(), "entry\t4\tfalse\t")) << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "turn")) << join(vm_log());

    tick();
    // Level 2's hooks read the same clock as the entry level's in that tick.
    std::string entry_clock;
    for (const std::string& line : vm_log()) {
        if (line.rfind("entry\t5\ttrue\t", 0) == 0)
            entry_clock = line.substr(std::string("entry\t5\ttrue\t").size());
    }
    ASSERT_FALSE(entry_clock.empty()) << join(vm_log());
    EXPECT_NE(clock_3, entry_clock);
    EXPECT_TRUE(contains(vm_log(), "load\t2\t" + entry_clock)) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "turn\t2\t1\t" + entry_clock)) << join(vm_log());
    EXPECT_EQ(1, count_prefixed(vm_log(), "load")) << join(vm_log());
}

TEST_F(MissionScripts, a_level_that_first_dispatches_late_registers_nothing_twice)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.log('chunk ran')\n"
        "og.register_level_hooks(2, {\n"
        "  on_tick = function(level, tick) og.log('turn', tick) end,\n"
        "})\n");
    tick();
    ASSERT_TRUE(og::mission::move_now(*hero, second, 64, 64));
    tick(3);
    EXPECT_EQ(&root().scripts(), &second.scripts()) << "one VM for every level";
    EXPECT_TRUE(contains(vm_log(), "turn\t2")) << join(vm_log());
    EXPECT_EQ(1, count_prefixed(vm_log(), "chunk ran")) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// --- og.wake_level -----------------------------------------------------------------

TEST_F(MissionScripts, wake_level_wakes_a_sleeping_level_at_the_end_of_the_tick)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 1, 400, 400);
    spawn(third, 1, 400, 400);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if tick == 2 then\n"
        "      og.log('wake', og.wake_level(2), og.level_awake(2))\n"
        "    end\n"
        "    if tick >= 4 then\n"
        "      og.log('again', og.wake_level(2), og.wake_level(1))\n"
        "    end\n"
        "    og.log('entry', tick, og.level_awake(2), og.level_awake(3))\n"
        "  end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_load = function(level) og.log('load', level, og.level_tick()) end,\n"
        "  on_tick = function(level, tick) og.log('turn', level, tick) end,\n"
        "})\n"
        "og.register_level_hooks(3, {\n"
        "  on_load = function(level) og.log('load', level) end,\n"
        "  on_tick = function(level, tick) og.log('turn', level, tick) end,\n"
        "})\n");

    tick(2);
    EXPECT_TRUE(contains(vm_log(), "wake\ttrue\tfalse"))
        << "the answer is true, and the level is not awake before the end of the tick\n"
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "entry\t2\tfalse\tfalse")) << join(vm_log());
    EXPECT_TRUE(og::mission::is_awake(second)) << "awake at the end of the tick it was asked in";
    EXPECT_EQ(0, count_prefixed(vm_log(), "load")) << "its first turn is on the next tick\n"
                                                  << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "turn")) << join(vm_log());
    EXPECT_EQ(0u, second.level_tick_count());

    tick(4);
    EXPECT_TRUE(contains(vm_log(), "load\t2\t0")) << "its on_load runs first, on its first turn\n"
                                                 << join(vm_log());
    EXPECT_EQ(1, count_prefixed(vm_log(), "load\t2")) << "once, though it was asked again\n"
                                                     << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "turn\t2\t1")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "turn\t2\t4")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "entry\t3\ttrue\tfalse")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "again\ttrue\ttrue")) << join(vm_log());
    EXPECT_EQ(4u, second.level_tick_count()) << "it stays awake with nobody of the players' in it";
    EXPECT_FALSE(og::mission::is_awake(third)) << "asking one level wakes no other";
    EXPECT_EQ(0, count_prefixed(vm_log(), "load\t3")) << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "turn\t3")) << join(vm_log());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

TEST_F(MissionScripts, a_level_woken_by_the_entry_levels_on_load_sends_its_foes_up_the_stair)
{
    walker* hero = spawn(root(), 0, 64, 64);
    hero->set_act_type(ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    below.grid.data[static_cast<std::size_t>(12 + 8 * below.grid.w)] = PIX_ZSTAIR_UP;
    walker* orc = spawn(below, 1, 64, 64);
    orc->set_act_type(ACT_RANDOM);
    lua("og.register_level_hooks(1, {\n"
        "  on_load = function(level) og.log('siege', og.wake_level(2)) end,\n"
        "})\n");

    tick();
    EXPECT_TRUE(contains(vm_log(), "siege\ttrue")) << join(vm_log());
    ASSERT_TRUE(og::mission::is_awake(below)) << "woken on the mission's first tick";
    EXPECT_EQ(0u, below.level_tick_count()) << "its first turn is the next tick";
    EXPECT_EQ(64, orc->xpos());
    EXPECT_EQ(64, orc->ypos());

    int ticks = 0;
    while (og::mission::level_of(*orc) != &root() && ticks < 1500)
    {
        tick();
        ++ticks;
    }
    ASSERT_EQ(&root(), og::mission::level_of(*orc))
        << "the orc walks to the stair, through the awake level, and up to the heroes; it is at "
        << orc->xpos() << "," << orc->ypos();
    ticks = 0;
    while (orc->foe() != hero && ticks < 200)
    {
        tick();
        ++ticks;
    }
    EXPECT_EQ(hero, orc->foe()) << "in the heroes' level it goes after the hero";
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

TEST_F(MissionScripts, wake_level_is_refused_while_the_pack_loads)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("og.wake_level(2)\n", "top_level.lua");

    tick(3);
    EXPECT_TRUE(vm_error_contains("og.wake_level: the world API is dispatch-time only")) << vm_errors();
    EXPECT_FALSE(og::mission::is_awake(second));
}

TEST_F(MissionScripts, the_pack_api_version_is_6)
{
    EXPECT_EQ(6, og::script::kPackApiVersion);
    lua("og.log('api', og.api.version)\n");
    EXPECT_TRUE(contains(vm_log(), "api\t6")) << join(vm_log());
}

// --- The classic lineup stage over a mission -------------------------------------

namespace {

constexpr std::int32_t kBotMarkBit = 65536;  // lineup.lua BOT_MARK_BIT

loader& lineup_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

// A mode-less entry level wired to the real loader, so its tick runs the
// shipped lineup stage at tick 1 (test_sem_libs_5.cpp's LineupWorld), with
// a second level (9801) unless `lone`.
struct LineupMission : TestGameWorld
{
    explicit LineupMission(bool lone = false) : TestGameWorld(9800)
    {
        loader* gl = &lineup_loader();
        world().entity_factory = [gl](Order order, std::int32_t family) {
            return gl->create_walker_owned(order, family);
        };
        world().entity_configurator = [gl](walker& entity, Order order,
                                           std::int32_t family) -> const PixieData* {
            gl->set_walker(&entity, order, family);
            return gl->graphics_for(entity.query_order(), entity.family());
        };
        world().entity_derived_stats = [gl](walker* entity, Order order, std::int32_t family) {
            if (entity != nullptr)
                gl->set_derived_stats(entity, order, family);
        };
        if (lone)
            return;
        auto made = std::make_unique<GameWorld>(4242u);
        made->clear();
        made->create_new_grid();
        made->id = 9801;
        second = og::mission::make_root(world()).add_level(std::move(made));
    }

    walker* thing(GameWorld& into, Order order, int family, int team, int x, int y)
    {
        MissionLevelScope in_level(into);
        walker* w = into.add_ob(order, family);
        if (w == nullptr)
            return nullptr;
        w->setxy(static_cast<short>(x), static_cast<short>(y));
        w->set_team_num(static_cast<unsigned char>(team));
        return w;
    }

    // A sitting authored living.
    walker* npc(GameWorld& into, int team, int x, int y)
    {
        walker* w = thing(into, Order::Living, FAMILY_SOLDIER, team, x, y);
        if (w == nullptr)
            return nullptr;
        w->set_real_team_num(255);
        w->set_act_type(ACT_SIT);
        return w;
    }

    walker* marker(GameWorld& into, int team, int x, int y)
    {
        return thing(into, Order::Special, FAMILY_RESERVED_TEAM, team, x, y);
    }

    // A deployed roster fighter (carries a guy) of experience level `rank`
    // and `hp` hit points (the soldier's own when 0).
    walker* hero(GameWorld& into, int team, int x, int y, int rank = 1, float hp = 0.0f)
    {
        walker* w = npc(into, team, x, y);
        if (w == nullptr)
            return nullptr;
        w->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
        w->myguy->id = next_guy_id++;
        w->stats()->set_level(rank);
        if (hp > 0.0f) {
            w->stats()->set_max_hitpoints(hp);
            w->stats()->set_hitpoints(hp);
        }
        return w;
    }

    GameWorld* second = nullptr;
    int next_guy_id = 100;
};

// The FILL squad on `team` (bot-marked, guy-less live livings), in spawn order.
std::vector<walker*> squad_on(GameWorld& level, int team)
{
    std::vector<walker*> out;
    for (const auto& entry : level.oblist) {
        walker* w = entry.get();
        if (w == nullptr || w->dead() || w->query_order() != Order::Living ||
            w->myguy != nullptr || w->team_num() != static_cast<unsigned char>(team))
            continue;
        if ((w->stats()->bit_flags() & kBotMarkBit) != 0)
            out.push_back(w);
    }
    return out;
}

// Live authored (not bot-marked) livings of `team` in `level`.
int authored_on(GameWorld& level, int team)
{
    int count = 0;
    for (const auto& entry : level.oblist) {
        const walker* w = entry.get();
        if (w->dead() == 0 && w->query_order() == Order::Living &&
            w->team_num() == static_cast<unsigned char>(team) &&
            (w->stats()->bit_flags() & kBotMarkBit) == 0)
            ++count;
    }
    return count;
}

std::pair<int, int> first_member(GameWorld& level, int team)
{
    const std::vector<walker*> squad = squad_on(level, team);
    if (squad.empty())
        return {-99, -99};
    return {squad.front()->xpos(), squad.front()->ypos()};
}

class MissionLineupStage : public ::testing::Test
{
protected:
    og::test::ScopedPackStoreState pack_store_restore_;
    og::test::ScopedCampaignMountState mount_restore_;

    void SetUp() override
    {
        restore_default_campaigns();
        restore_default_settings();
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));
    }
};

}  // namespace

// The census covers every level, so team 1's squad anchors at the centroid of
// all of its units, (96,96) in the entry level and (128,96) and (112,128) in
// level 2: (112,96) snapped. MAP UNITS off strips the team's units in both
// levels, and the squad fields in the entry level only.
TEST_F(MissionLineupStage, the_lineup_stage_counts_and_strips_every_level_and_fields_in_the_entry_level)
{
    LineupMission fx;
    ASSERT_NE(nullptr, fx.second);
    ASSERT_NE(nullptr, fx.npc(fx.world(), 1, 96, 96));
    ASSERT_NE(nullptr, fx.npc(*fx.second, 1, 128, 96));
    ASSERT_NE(nullptr, fx.npc(*fx.second, 1, 112, 128));
    fx.world().ctf_requested_fill[1] = og::sim::kFillStrong;
    fx.world().ctf_requested_map_units[1] = og::sim::kMapUnitsOff;

    fx.world().tick();
    EXPECT_EQ((std::pair<int, int>{112, 96}), first_member(fx.world(), 1))
        << "the squad anchors at the centroid of the team's units in every level";
    EXPECT_EQ(5u, squad_on(fx.world(), 1).size());
    EXPECT_TRUE(squad_on(*fx.second, 1).empty()) << "squads field in the entry level only";
    EXPECT_EQ(0, authored_on(fx.world(), 1));
    EXPECT_EQ(0, authored_on(*fx.second, 1)) << "the strip runs in every level";
    EXPECT_TRUE(fx.world().scripts().host().errors().empty());
}

// A team's start marker is its first in level order, the entry level first: a
// marker in level 2 anchors a team that has none in the entry level, and the
// entry level's marker wins over level 2's.
TEST_F(MissionLineupStage, a_teams_start_marker_is_its_first_in_level_order)
{
    {
        SCOPED_TRACE("a marker in level 2 only");
        LineupMission fx;
        ASSERT_NE(nullptr, fx.marker(*fx.second, 1, 320, 480));
        fx.world().ctf_requested_fill[1] = og::sim::kFillStrong;
        fx.world().tick();
        EXPECT_EQ((std::pair<int, int>{320, 480}), first_member(fx.world(), 1));
        EXPECT_TRUE(fx.world().scripts().host().errors().empty());
    }
    {
        SCOPED_TRACE("a marker in both levels");
        LineupMission fx;
        ASSERT_NE(nullptr, fx.marker(fx.world(), 1, 320, 480));
        ASSERT_NE(nullptr, fx.marker(*fx.second, 1, 560, 800));
        fx.world().ctf_requested_fill[1] = og::sim::kFillStrong;
        fx.world().tick();
        EXPECT_EQ((std::pair<int, int>{320, 480}), first_member(fx.world(), 1));
        EXPECT_TRUE(fx.world().scripts().host().errors().empty());
    }
}

// A team with a deployed fighter fields no squad, wherever in the mission the
// fighter stands: team 1's only fighter is in level 2, and team 1's turned
// wheel fields nothing in either level. Without the fighter the same wheel
// fields five at team 1's start marker.
TEST_F(MissionLineupStage, a_deployed_fighter_in_any_level_keeps_its_team_from_fielding)
{
    for (const bool fighter : {true, false}) {
        SCOPED_TRACE(fighter ? "a team-1 fighter in level 2" : "control: no fighter");
        LineupMission fx;
        ASSERT_NE(nullptr, fx.marker(fx.world(), 1, 320, 480));
        if (fighter) {
            ASSERT_NE(nullptr, fx.hero(*fx.second, 1, 160, 160));
        }
        fx.world().ctf_requested_fill[1] = og::sim::kFillStrong;
        fx.world().tick();
        EXPECT_EQ(fighter ? 0u : 5u, squad_on(fx.world(), 1).size());
        EXPECT_TRUE(squad_on(*fx.second, 1).empty());
        EXPECT_TRUE(fx.world().scripts().host().errors().empty());
    }
}

// A site-less squad (team 1: no units, no marker) flees every team of the
// mission but looks for its spot in the entry level, where it fields. Team
// 0's one fighter stands at (96,96) of level 2, so the spot farthest from it
// in the entry level's scan, (0,0)..(96,96), is (0,0). Two wildlife soldiers
// in level 2, one beside (0,0) and one far off at (480,480), neither refuse
// (0,0) nor widen the scan. Moved to the entry level, the one beside (0,0)
// refuses it (the next best spot is (64,0)), and the far one widens the scan
// to (576,576), which is then the farthest spot.
TEST_F(MissionLineupStage, a_siteless_squad_measures_every_level_but_looks_for_its_spot_in_the_entry_level)
{
    struct Case {
        const char* arm;
        bool near_in_entry;
        bool far_in_entry;
        std::pair<int, int> want;
    };
    for (const Case& c : {Case{"both wildlife in level 2", false, false, {0, 0}},
                          Case{"control: the near one in the entry level", true, false, {64, 0}},
                          Case{"control: the far one in the entry level", false, true, {576, 576}}}) {
        SCOPED_TRACE(c.arm);
        LineupMission fx;
        ASSERT_NE(nullptr, fx.hero(*fx.second, 0, 96, 96));
        ASSERT_NE(nullptr, fx.npc(c.near_in_entry ? fx.world() : *fx.second, 4, 16, 16));
        ASSERT_NE(nullptr, fx.npc(c.far_in_entry ? fx.world() : *fx.second, 4, 480, 480));
        fx.world().ctf_requested_fill[1] = og::sim::kFillStrong;
        fx.world().tick();
        EXPECT_EQ(c.want, first_member(fx.world(), 1));
        EXPECT_EQ(5u, squad_on(fx.world(), 1).size());
        EXPECT_TRUE(squad_on(*fx.second, 1).empty());
        EXPECT_TRUE(fx.world().scripts().host().errors().empty());
    }
}

namespace {

// The squad's members' levels, in spawn order.
std::vector<int> levels_of(const std::vector<walker*>& squad)
{
    std::vector<int> out;
    for (const walker* w : squad)
        out.push_back(static_cast<int>(w->stats()->level()));
    return out;
}

// The FILL squad team 1 fields at FAIR against team 0's fighters, given as
// (level, x, y): the stored plan (lineup.lua MATCHED.PLAN, mode var 3) and
// the members' levels. The fighters stand in the entry level, except those
// marked for level 2 in a mission.
struct Solved {
    std::int32_t plan = 0;
    std::vector<int> levels;
};

Solved solve_against(bool mission, const std::vector<std::pair<bool, std::pair<int, int>>>& fighters)
{
    LineupMission fx(!mission);
    for (const auto& [in_second, at] : fighters) {
        GameWorld& into = in_second ? *fx.second : fx.world();
        EXPECT_NE(nullptr, fx.hero(into, 0, at.first, at.second, 5, 600.0f));
    }
    EXPECT_NE(nullptr, fx.marker(fx.world(), 1, 320, 480));
    fx.world().ctf_requested_fill[1] = og::sim::kFillFair;
    fx.world().tick();
    EXPECT_TRUE(fx.world().scripts().host().errors().empty());
    return {fx.world().mode.vars[3], levels_of(squad_on(fx.world(), 1))};
}

}  // namespace

// The fill measures a company spread over the levels at its full strength:
// one of team 0's four fighters in the entry level and three in level 2 make
// the same squad as all four in one level, and a stronger one than the entry
// level's fighter alone.
TEST_F(MissionLineupStage, a_squad_is_solved_against_the_heroes_of_every_level)
{
    const Solved split = solve_against(true, {{false, {96, 96}},
                                              {true, {96, 96}},
                                              {true, {128, 96}},
                                              {true, {160, 96}}});
    const Solved together = solve_against(false, {{false, {96, 96}},
                                                  {false, {128, 96}},
                                                  {false, {160, 96}},
                                                  {false, {192, 96}}});
    const Solved alone = solve_against(false, {{false, {96, 96}}});
    ASSERT_EQ(5u, split.levels.size());
    EXPECT_EQ(together.plan, split.plan);
    EXPECT_EQ(together.levels, split.levels);
    EXPECT_NE(alone.plan, together.plan)
        << "control: three more fighters make a stronger squad (plans " << alone.plan << " and "
        << together.plan << ")";
    EXPECT_LT(alone.levels.front(), together.levels.front());
}

// --- Respawn anchors in another level -----------------------------------------------

// A team's respawn anchors are its start markers in every level, each with
// the number of its level (og.respawn_anchor's third result). The shared
// placement (core:lineup's place_at_anchor) puts a walker on an anchor of its
// own level as in a lone level, probed and set at once; an anchor of another
// level it does not probe there: it sends the walker, which stands on the
// anchor after the moves of the next tick.
// Break: place_at_anchor probing every anchor in the walker's own level (the
// walker is set on the interior anchor's spot in the entry level).
TEST_F(MissionScripts, lineup_places_a_walker_at_an_anchor_in_another_level)
{
    og::test::mount_core_pack();
    walker* runner = spawn(root(), 1, 400, 400);
    spawn(root(), 1, 96, 192, Order::Special, FAMILY_RESERVED_TEAM);
    GameWorld& second = add_level(2);
    spawn(second, 1, 160, 160, Order::Special, FAMILY_RESERVED_TEAM);
    og::sim::respawn_scan_anchors(root());
    ASSERT_EQ(2, root().respawn.anchor_count[1]);
    lua("local lineup = og.use('core:lineup')\n"
        "local done = false\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if done then return end\n"
        "    done = true\n"
        "    local x0, y0, l0 = og.respawn_anchor(1, 0)\n"
        "    local x1, y1, l1 = og.respawn_anchor(1, 1)\n"
        "    og.log('anchors', x0, y0, l0, x1, y1, l1)\n"
        "    local obs = og.oblist()\n"
        "    local w = nil\n"
        "    for i = 1, #obs do\n"
        "      if obs[i]:xpos() == 400 and obs[i]:ypos() == 400 then w = obs[i] end\n"
        "    end\n"
        "    og.log('own', lineup.place_at_anchor(w, 1, 20, false), w:xpos(), w:ypos(),\n"
        "           og.mode_get(20))\n"
        "    og.log('other', lineup.place_at_anchor(w, 1, 20, false), w:xpos(), w:ypos(),\n"
        "           w:level_id(), og.mode_get(20))\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "anchors\t96\t192\t1\t160\t160\t2")) << join(vm_log())
                                                                        << vm_errors();
    EXPECT_TRUE(contains(vm_log(), "own\ttrue\t96\t192\t1"))
        << "the entry level's anchor: probed and taken at once\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "other\ttrue\t96\t192\t1\t2"))
        << "level 2's anchor: the walker is sent, and stays until the moves\n" << join(vm_log());
    EXPECT_EQ(&root(), og::mission::level_of(*runner));

    tick();
    EXPECT_EQ(&second, og::mission::level_of(*runner)) << "moved with the next tick's moves";
    EXPECT_EQ(160, runner->xpos());
    EXPECT_EQ(160, runner->ypos());
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}

// The placement cannot probe an anchor of another level (the walker's handle
// reads as gone there), so it answers true once the move is queued. When
// nothing within four rings of that anchor is clear, the move is refused with
// the next tick's moves and the walker stays where it was: no ring walk and no
// teleport follow, even for a placement that allows the teleport.
// Break: a refused move between levels of a script retried, or the walker set
// on the anchor's spot in its own level.
TEST_F(MissionScripts, a_refused_move_to_an_anchor_in_another_level_leaves_the_walker_where_it_was)
{
    og::test::mount_core_pack();
    walker* runner = spawn(root(), 1, 400, 400);
    runner->set_act_type(ACT_CONTROL);  // it stands where it is put
    GameWorld& second = add_level(2);
    std::fill(second.grid.data.get(),
              second.grid.data.get() + static_cast<std::size_t>(second.grid.w) * second.grid.h,
              static_cast<unsigned char>(PIX_WALL2));
    spawn(second, 1, 160, 160, Order::Special, FAMILY_RESERVED_TEAM);
    og::sim::respawn_scan_anchors(root());
    ASSERT_EQ(1, root().respawn.anchor_count[1]);
    lua("local lineup = og.use('core:lineup')\n"
        "local done = false\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    if done then return end\n"
        "    done = true\n"
        "    local obs = og.oblist()\n"
        "    local w = nil\n"
        "    for i = 1, #obs do\n"
        "      if obs[i]:xpos() == 400 and obs[i]:ypos() == 400 then w = obs[i] end\n"
        "    end\n"
        "    og.log('sent', lineup.place_at_anchor(w, 1, 20, true), w:xpos(), w:ypos(),\n"
        "           w:level_id())\n"
        "  end,\n"
        "})\n");

    dispatch_entry_tick();
    EXPECT_TRUE(contains(vm_log(), "sent\ttrue\t400\t400\t1")) << join(vm_log()) << vm_errors();

    tick();
    EXPECT_EQ(og::mission::TransferOutcome::Refused,
              mission().last_outcome(runner->entity_id()));
    EXPECT_EQ(&root(), og::mission::level_of(*runner)) << "the move was refused";
    EXPECT_EQ(400, runner->xpos());
    EXPECT_EQ(400, runner->ypos());
    tick(8);
    EXPECT_EQ(&root(), og::mission::level_of(*runner)) << "and never tried again";
    EXPECT_TRUE(root().scripts().host().errors().empty()) << vm_errors();
}
