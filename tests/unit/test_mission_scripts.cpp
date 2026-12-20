/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The levels of a mission as scripts see them (docs/multi-level-design.md,
// section 9): og.level_id, og.mission_levels, og.level_awake, og.in_level and
// walker:send_to_level; a handle belongs to the level its entity is in; the
// level hooks belong to each level and the mode hooks to the mission; and
// the classic lineup stage counts and strips every level of a mission.

#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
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

// --- Level numbers outside the mission, and the lone level ------------------------

TEST_F(MissionScripts, a_number_outside_the_mission_is_a_script_error_for_every_level_binding)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    spawn(second, 1, 400, 400);
    lua("local function try(label, f, ...)\n"
        "  local ok, err = pcall(f, ...)\n"
        "  og.log(label, ok, err)\n"
        "end\n"
        "og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick)\n"
        "    local hero = og.oblist()[1]\n"
        "    try('in_level', og.in_level, 9, og.level_id)\n"
        "    try('awake', og.level_awake, 9)\n"
        "    try('send', hero.send_to_level, hero, 9, 96, 96)\n"
        "    try('wide', og.in_level, 4294967297, og.level_id)\n"
        "    try('negative', og.level_awake, -1)\n"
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
    EXPECT_TRUE(contains(vm_log(), "send\tfalse\tsend_to_level: level 9 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "wide\tfalse\tog.in_level: level 4294967297 is not in the mission"))
        << "a number too large for a level number never wraps onto a level\n" << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "negative\tfalse\tog.level_awake: level -1 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "not a function\tfalse\ttrue")) << join(vm_log());
    EXPECT_TRUE(vm_error_contains("og.in_level: the world API is dispatch-time only")) << vm_errors();
    EXPECT_TRUE(mission().transfers().empty());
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
        "    og.log('same', og.in_level(1, function(a, b)\n"
        "      return og.level_id(), a + b\n"
        "    end, 2, 3))\n"
        "    og.log('elsewhere', pcall(og.in_level, 2, og.level_id))\n"
        "    og.log('home', og.oblist()[1]:send_to_level(1, 96, 96))\n"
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
    EXPECT_TRUE(contains(vm_log(), "same\t1\t5")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "elsewhere\tfalse\tog.in_level: level 2 is not in the mission"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "home\tfalse")) << join(vm_log());
}

// --- Hooks -------------------------------------------------------------------------

TEST_F(MissionScripts, the_missions_own_hooks_are_the_entry_levels_in_every_level)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* red = spawn(second, 1, 160, 160);
    root().set_level_tick_count(7);
    second.set_level_tick_count(3);
    lua("og.register_level_hooks(1, {\n"
        "  on_mode_init = function(level) og.log('init', level, og.level_id()) end,\n"
        "  on_mode_tick = function(level, tick) og.log('mode tick', level, tick, og.level_id()) end,\n"
        "  on_respawn = function(ent) og.log('respawn', og.entity_id(ent), og.level_id()) end,\n"
        "  on_lineup_stage = function(level) og.log('lineup', level, og.level_id()) end,\n"
        "})\n"
        "og.register_level_hooks(2, {\n"
        "  on_mode_init = function(level) og.log('level 2 init') end,\n"
        "  on_mode_tick = function(level, tick) og.log('level 2 mode tick') end,\n"
        "  on_respawn = function(ent) og.log('level 2 respawn') end,\n"
        "  on_lineup_stage = function(level) og.log('level 2 lineup') end,\n"
        "})\n");

    {
        MissionLevelScope in_second(second);
        EXPECT_TRUE(hooks::level_mode_init(&second));
        hooks::level_mode_tick(&second);
        hooks::level_respawn(&second, red);
        EXPECT_TRUE(hooks::level_lineup_stage(&second));
    }
    EXPECT_TRUE(contains(vm_log(), "init\t1\t2")) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "mode tick\t1\t7\t2")) << "the entry level's tick count\n"
                                                         << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "respawn\t" + std::to_string(red->entity_id()) + "\t2"))
        << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "lineup\t1\t2")) << join(vm_log());
    EXPECT_EQ(0, count_prefixed(vm_log(), "level 2")) << join(vm_log());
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
// shipped lineup stage at tick 1 (test_sem_libs_5.cpp's LineupWorld).
struct LineupMission : TestGameWorld
{
    LineupMission() : TestGameWorld(9800)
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
        auto level = std::make_unique<GameWorld>(4242u);
        level->clear();
        level->create_new_grid();
        level->id = 9801;
        second = og::mission::make_root(world()).add_level(std::move(level));
    }

    walker* thing(GameWorld& level, Order order, int family, int team, int x, int y)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(order, family);
        if (w == nullptr)
            return nullptr;
        w->setxy(static_cast<short>(x), static_cast<short>(y));
        w->set_team_num(static_cast<unsigned char>(team));
        return w;
    }

    // A sitting authored living.
    walker* npc(GameWorld& level, int team, int x, int y)
    {
        walker* w = thing(level, Order::Living, FAMILY_SOLDIER, team, x, y);
        if (w == nullptr)
            return nullptr;
        w->set_real_team_num(255);
        w->set_act_type(ACT_SIT);
        return w;
    }

    walker* marker(GameWorld& level, int team, int x, int y)
    {
        return thing(level, Order::Special, FAMILY_RESERVED_TEAM, team, x, y);
    }

    GameWorld* second = nullptr;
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
