/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// Exit tiles of a mission (og::mission, mission_exits.cpp; docs/multi-level-
// design.md 6.1 and 6.2): stairs carry a walker to the level above or below,
// air drops it onto the level below or is a pit, falls hurt as they always
// did. These are the rules the stacked floors of one level stated until
// 2026-12-21, over hand-built missions of stacked levels.
//
// The heroes stand still (ACT_CONTROL with no seat), so the only thing that
// moves them is the exit tile under them. A level holding a foe and joined to
// nothing keeps every mission open.

#include "../level_move_events.h"
#include "../test_game_world_fixture.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/sound_ids.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/pathfinding_grid.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using og::mission::MissionLevelScope;
using og::mission::TransferKind;
using og::mission::TransferOutcome;

constexpr short px(int cell)
{
    return static_cast<short>(cell * GRID_SIZE);
}

class MissionExits : public ::testing::Test
{
protected:
    TestGameWorld tw{1};

    GameWorld& root() { return tw.world(); }
    og::mission::Mission& mission() { return og::mission::make_root(root()); }

    // A level of the mission: a bare world with its own 40x60 grass grid.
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

    // `upper` lies over `lower`: tile (x, y) of upper over (x + dx, y + dy) of
    // lower; both ends of the link agree.
    static void stack(GameWorld& upper, GameWorld& lower, short dx = 0, short dy = 0)
    {
        upper.below_link = GameWorld::StackLink{static_cast<short>(lower.id), dx, dy};
        lower.above_link =
            GameWorld::StackLink{static_cast<short>(upper.id), static_cast<short>(-dx),
                                 static_cast<short>(-dy)};
    }

    // A sleeping level joined to nothing, holding a foe: the mission stays open.
    void hold_open()
    {
        GameWorld& level = add_level(99);
        spawn(level, 1, 20, 20);
    }

    // A 16x16 walker of `team` on cell (cx, cy) of `level`.
    walker* spawn(GameWorld& level, int team, int cx, int cy, Order order = Order::Living,
                  int family = FAMILY_SOLDIER)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(order, family);
        EXPECT_NE(nullptr, w);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_sizex(16);
        w->set_sizey(16);
        w->setxy(px(cx), px(cy));
        return w;
    }

    // A walker of `team` that stands still: no seat drives it and it has no AI.
    walker* stander(GameWorld& level, int team, int cx, int cy)
    {
        walker* w = spawn(level, team, cx, cy);
        w->set_act_type(ACT_CONTROL);
        return w;
    }

    walker* hero(GameWorld& level, int cx, int cy) { return stander(level, 0, cx, cy); }

    static void paint(GameWorld& level, int cx, int cy, unsigned char tile)
    {
        level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)] = tile;
    }

    static void fill(GameWorld& level, unsigned char tile)
    {
        std::fill_n(level.grid.data.get(),
                    static_cast<std::size_t>(level.grid.w) * static_cast<std::size_t>(level.grid.h),
                    tile);
    }

    // Puts `w` on cell (cx, cy) of the level it is in.
    static void put(walker* w, int cx, int cy)
    {
        MissionLevelScope in_level(*og::mission::level_of(*w));
        w->setxy(px(cx), px(cy));
    }

    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
            root().tick();
    }

    static GameWorld* where(const walker* w) { return og::mission::level_of(*w); }

    static bool on_cell(const walker* w, int cx, int cy)
    {
        return w->xpos() == px(cx) && w->ypos() == px(cy);
    }

    // A shaft of `levels` levels stacked under the entry level (the top),
    // numbered 2, 3, ... downwards, with air at (cx, cy) in every level but the
    // bottom one. Returns the levels top to bottom.
    std::vector<GameWorld*> shaft(int levels, int cx, int cy)
    {
        std::vector<GameWorld*> out{&root()};
        for (int k = 1; k < levels; ++k)
        {
            GameWorld& next = add_level(1 + k);
            stack(*out.back(), next);
            out.push_back(&next);
        }
        for (int k = 0; k + 1 < levels; ++k)
            paint(*out[static_cast<std::size_t>(k)], cx, cy, PIX_AIR);
        return out;
    }

    // Ticks until `w` stands in `level`, at most `limit` ticks; the ticks taken.
    int tick_until_in(walker* w, const GameWorld& level, int limit)
    {
        int ticks = 0;
        while (where(w) != &level && ticks < limit)
        {
            tick();
            ++ticks;
        }
        return ticks;
    }

    static bool holds_heart(const GameWorld& level)
    {
        const auto heart = [](const auto& uptr) {
            return uptr->query_order() == Order::Treasure && uptr->family() == FAMILY_LIFE_GEM;
        };
        return std::any_of(level.oblist.begin(), level.oblist.end(), heart) ||
               std::any_of(level.fxlist.begin(), level.fxlist.end(), heart);
    }

    // A seat's caster of `family` lays a teleport marker in each level of a
    // stack of two and lays one again on its first tick back in the first
    // (defined with the tests that use it).
    void lay_markers_by_seat_up_and_back(int family);
};

// --- Stairs ------------------------------------------------------------------------

TEST_F(MissionExits, a_stair_up_moves_to_the_level_above)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);

    tick();
    EXPECT_EQ(&upper, where(a)) << "an up-stair carries the walker to the level above";
    EXPECT_TRUE(on_cell(a, 8, 8)) << "onto the same tile";
    EXPECT_EQ(TransferOutcome::Moved, mission().last_outcome(a->entity_id()));
}

TEST_F(MissionExits, a_stair_down_moves_to_the_level_below)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_DOWN);
    walker* b = hero(root(), 20, 8);
    paint(root(), 20, 8, PIX_ZSTAIR_DOWN);
    paint(lower, 20, 8, PIX_ZSTAIR_UP);
    walker* blocker = stander(lower, 1, 20, 8);

    tick();
    EXPECT_EQ(&lower, where(a));
    EXPECT_TRUE(on_cell(a, 8, 8));
    EXPECT_EQ(&lower, where(b)) << "a body on the landing does not stop the descent";
    EXPECT_TRUE(on_cell(b, 19, 7)) << "nudged: ring 1, first in row order";
    EXPECT_TRUE(on_cell(blocker, 20, 8));
    MissionLevelScope in_lower(lower);
    EXPECT_TRUE(lower.query_object_passable(b->xpos(), b->ypos(), b))
        << "the arrival never overlaps the body on the landing";
}

TEST_F(MissionExits, a_blocked_stair_arrival_lands_beside_the_blocker)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    stander(upper, 1, 8, 8);

    tick();
    EXPECT_EQ(&upper, where(a)) << "a guard on the stair top does not seal the staircase";
    EXPECT_TRUE(on_cell(a, 7, 7)) << "nudged: ring 1, first in row order";
    MissionLevelScope in_upper(upper);
    EXPECT_TRUE(upper.query_object_passable(a->xpos(), a->ypos(), a))
        << "the arrival does not overlap the blocker";
}

TEST_F(MissionExits, a_stair_with_nothing_clear_within_two_rings_is_refused_until_its_arrival_clears)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            paint(upper, 8 + dx, 8 + dy, PIX_H_WALL1);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    walker* blocker = stander(upper, 1, 8, 8);

    for (int t = 0; t < 20; ++t)
    {
        tick();
        ASSERT_EQ(&root(), where(a)) << "clear ground at ring 3 is out of a stair's reach (tick "
                                     << t << ")";
        ASSERT_TRUE(on_cell(a, 8, 8));
    }

    put(blocker, 14, 14);
    tick_until_in(a, upper, 8);
    EXPECT_EQ(&upper, where(a)) << "the stair works again once its far side clears";
    EXPECT_TRUE(on_cell(a, 8, 8)) << "aligned, no nudge needed";
}

TEST_F(MissionExits, a_stair_arrival_is_never_nudged_onto_air)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    fill(upper, PIX_AIR);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    walker* blocker = stander(upper, 1, 8, 8);

    for (int t = 0; t < 20; ++t)
    {
        tick();
        ASSERT_EQ(&root(), where(a)) << "air beside the stair top would drop the climber straight "
                                        "back: the climb is refused (tick "
                                     << t << ")";
    }

    put(blocker, 14, 14);
    tick_until_in(a, upper, 8);
    EXPECT_EQ(&upper, where(a)) << "the climb goes on once the stair top clears";
    EXPECT_TRUE(on_cell(a, 8, 8));
}

TEST_F(MissionExits, an_arrival_on_the_paired_stair_does_not_go_back)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);

    tick();
    ASSERT_EQ(&upper, where(a));
    for (int t = 0; t < 30; ++t)
    {
        tick();
        ASSERT_EQ(&upper, where(a)) << "standing on the arrival stair (tick " << t << ")";
    }

    // A step of two pixels inside the arrival cell.
    {
        MissionLevelScope in_upper(upper);
        a->setxy(static_cast<short>(a->xpos() + 2), static_cast<short>(a->ypos() + 2));
    }
    for (int t = 0; t < 30; ++t)
    {
        tick();
        ASSERT_EQ(&upper, where(a)) << "moving inside the arrival cell (tick " << t << ")";
    }
}

TEST_F(MissionExits, leaving_the_arrival_cell_rearms_the_stair)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);

    tick();
    ASSERT_EQ(&upper, where(a));
    put(a, 10, 8);
    tick(8);
    ASSERT_EQ(&upper, where(a));

    put(a, 8, 8);
    tick_until_in(a, root(), 8);
    EXPECT_EQ(&root(), where(a)) << "stepping back onto the stair after leaving it goes down";
    for (int t = 0; t < 30; ++t)
    {
        tick();
        ASSERT_EQ(&root(), where(a)) << "the arrival on the up-stair latches too (tick " << t
                                     << ")";
    }
}

TEST_F(MissionExits, a_nudged_arrival_leaves_the_paired_stair_armed)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    walker* blocker = hero(upper, 8, 8);

    tick();
    ASSERT_EQ(&upper, where(a));
    ASSERT_TRUE(on_cell(a, 7, 7)) << "nudged beside the blocker";

    put(blocker, 14, 8);
    put(a, 8, 8);
    tick_until_in(a, root(), 8);
    EXPECT_EQ(&root(), where(a))
        << "a nudged arrival latched its own cell, not the stair: the stair takes it down";
}

TEST_F(MissionExits, a_flyer_is_carried_by_a_stair)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* winged = hero(root(), 8, 8);
    winged->stats()->set_bit_flags(BIT_FLYING, 1);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    walker* potion = hero(upper, 20, 8);
    potion->set_flight_left(200);
    paint(upper, 20, 8, PIX_ZSTAIR_DOWN);

    tick();
    EXPECT_EQ(&upper, where(winged)) << "a flyer takes the up-stair like anyone";
    tick_until_in(potion, root(), 3);
    EXPECT_EQ(&root(), where(potion)) << "a flight potion's flyer takes the down-stair";
}

TEST_F(MissionExits, a_stair_with_no_level_on_its_link_does_nothing_and_starts_no_cooldown)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(root(), 10, 8, PIX_AIR);

    tick(5);
    EXPECT_EQ(&root(), where(a)) << "nothing lies above the entry level";
    EXPECT_TRUE(on_cell(a, 8, 8));
    EXPECT_FALSE(a->dead());

    put(a, 10, 8);
    tick();
    EXPECT_EQ(&lower, where(a)) << "the dead stair started no cooldown: the air drops it at once";
}

TEST_F(MissionExits, a_stair_into_a_sleeping_level_puts_the_walker_there_and_a_hero_wakes_it)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(root(), 20, 8, PIX_ZSTAIR_UP);
    walker* foe = stander(root(), 1, 20, 8);
    walker* a = hero(root(), 8, 10);

    tick();
    EXPECT_EQ(&upper, where(foe)) << "a foe takes the stair into the sleeping level";
    EXPECT_FALSE(og::mission::is_awake(upper)) << "a foe does not wake it";
    tick();
    EXPECT_EQ(0u, upper.level_tick_count());

    put(a, 8, 8);
    tick();
    EXPECT_EQ(&upper, where(a));
    EXPECT_TRUE(og::mission::is_awake(upper)) << "a hero that arrives by stair wakes the level";
}

// --- Falls ----------------------------------------------------------------------------

TEST_F(MissionExits, a_walker_over_air_falls_to_the_level_below)
{
    const auto levels = shaft(2, 6, 6);
    hold_open();
    walker* a = hero(root(), 6, 6);

    tick();
    EXPECT_EQ(levels[1], where(a)) << "a walker that cannot fly falls through air";
    EXPECT_TRUE(on_cell(a, 6, 6));
}

TEST_F(MissionExits, a_fall_onto_a_wall_lands_on_the_nearest_clear_cell_ring_by_ring)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    walker* a = hero(root(), 7, 7);
    paint(root(), 7, 7, PIX_AIR);
    paint(lower, 7, 7, PIX_H_WALL1);
    walker* b = hero(root(), 20, 20);
    paint(root(), 20, 20, PIX_AIR);
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
            paint(lower, 20 + dx, 20 + dy, PIX_H_WALL1);

    tick();
    EXPECT_EQ(&lower, where(a));
    EXPECT_TRUE(on_cell(a, 6, 6)) << "ring 1, first in row order";
    EXPECT_EQ(&lower, where(b));
    EXPECT_TRUE(on_cell(b, 18, 18)) << "ring 2, first in row order";
    MissionLevelScope in_lower(lower);
    EXPECT_TRUE(lower.query_grid_passable(a->xpos(), a->ypos(), a));
    EXPECT_TRUE(lower.query_grid_passable(b->xpos(), b->ypos(), b));
}

TEST_F(MissionExits, a_fall_with_nothing_clear_below_hovers_and_tries_again_after_six_ticks)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    fill(lower, PIX_H_WALL1);
    walker* a = hero(root(), 7, 7);
    paint(root(), 7, 7, PIX_AIR);

    tick();
    EXPECT_EQ(TransferOutcome::Refused, mission().last_outcome(a->entity_id()));
    for (int t = 1; t < 22; ++t)
    {
        tick();
        ASSERT_EQ(&root(), where(a)) << "nowhere to land: it hovers on its air (tick " << t << ")";
        ASSERT_FALSE(a->dead());
    }
    // Refused on ticks 1, 8, 15 and 22; then the level below clears.
    ASSERT_EQ(TransferOutcome::Refused, mission().last_outcome(a->entity_id()));
    fill(lower, PIX_GRASS1);
    tick(6);
    EXPECT_EQ(&root(), where(a)) << "a refused move waits six ticks, not a fall's two";
    tick();
    EXPECT_EQ(&lower, where(a)) << "and tries again on the seventh";
}

TEST_F(MissionExits, a_walker_waits_out_its_exit_cooldown_before_the_next_exit)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* climber = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 10, 8, PIX_AIR);

    tick();
    ASSERT_EQ(&upper, where(climber));
    put(climber, 10, 8);
    tick(6);
    EXPECT_EQ(&upper, where(climber)) << "a stair's cooldown is six ticks";
    tick();
    EXPECT_EQ(&root(), where(climber)) << "the air takes it on the seventh";

    // A fall's cooldown is two ticks: a second level of air waits for it.
    GameWorld& lower = add_level(3);
    stack(root(), lower);
    GameWorld& bottom = add_level(4);
    stack(lower, bottom);
    walker* faller = hero(root(), 20, 20);
    paint(root(), 20, 20, PIX_AIR);
    paint(lower, 20, 20, PIX_AIR);
    tick();
    ASSERT_EQ(&lower, where(faller));
    tick(2);
    EXPECT_EQ(&lower, where(faller)) << "two ticks of cooldown after a fall";
    tick();
    EXPECT_EQ(&bottom, where(faller));
}

TEST_F(MissionExits, a_fall_of_one_level_is_free)
{
    const auto levels = shaft(2, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();
    ASSERT_GT(max_hp, 0.0f);

    tick();
    EXPECT_EQ(levels[1], where(a));
    EXPECT_EQ(max_hp, a->stats()->hitpoints()) << "the first level of a fall costs nothing";
    EXPECT_TRUE(a->damage_numbers.empty());
    EXPECT_EQ(0, a->fall_stories_for_test());
}

TEST_F(MissionExits, a_fall_of_two_levels_costs_fifteen_percent_in_the_level_it_lands_in)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();

    tick();
    ASSERT_EQ(levels[1], where(a));
    EXPECT_EQ(1, a->fall_stories_for_test()) << "mid-fall the count holds the levels so far";
    EXPECT_EQ(max_hp, a->stats()->hitpoints()) << "nothing is charged mid-fall";
    EXPECT_TRUE(a->damage_numbers.empty());

    tw.events.clear();
    tick_until_in(a, *levels[2], 6);
    ASSERT_EQ(levels[2], where(a));
    EXPECT_NEAR(max_hp * 0.85f, a->stats()->hitpoints(), 0.01f) << "two levels: 15% of full health";
    ASSERT_EQ(1u, a->damage_numbers.size());
    EXPECT_EQ(RED, a->damage_numbers.back().color);
    EXPECT_NEAR(max_hp * 0.15f, a->damage_numbers.back().value, 0.01f);
    EXPECT_EQ(50, a->regen_delay());
    EXPECT_EQ(0, a->fall_stories_for_test());

    const std::vector<og::sim::Event> events = tw.events.drain();
    const auto clang = std::find_if(events.begin(), events.end(), [](const og::sim::Event& e) {
        return e.kind == og::sim::EventKind::PlaySound &&
               e.a == static_cast<std::uint32_t>(SOUND_CLANG);
    });
    ASSERT_NE(events.end(), clang) << "a charged landing sounds";
    EXPECT_EQ(2, clang->level) << "the landing is settled in the level it lands in";
}

TEST_F(MissionExits, a_fall_of_five_levels_is_capped_at_half)
{
    const auto levels = shaft(6, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();

    tick_until_in(a, *levels[5], 20);
    ASSERT_EQ(levels[5], where(a));
    EXPECT_NEAR(max_hp * 0.50f, a->stats()->hitpoints(), 0.01f)
        << "15% x 4 = 60% is capped at 50%: a walker at full health survives any fall";
    EXPECT_FALSE(a->dead());
}

// Between two levels and the cap the charge grows by 15% of full health for
// every level past the first, and a long fall still settles once: one damage
// number, one clang, in the level it lands in. Two columns of one shaft: the
// one at (7, 7) is air down to the bottom (four levels fallen), the one at
// (9, 7) stops on the fourth level (three levels fallen).
TEST_F(MissionExits, a_fall_of_three_or_four_levels_costs_fifteen_percent_a_level_past_the_first)
{
    const auto levels = shaft(5, 7, 7);
    paint(*levels[0], 9, 7, PIX_AIR);
    paint(*levels[1], 9, 7, PIX_AIR);
    paint(*levels[2], 9, 7, PIX_AIR);
    hold_open();
    walker* four = hero(root(), 7, 7);
    walker* three = hero(root(), 9, 7);
    for (walker* w : {four, three})
    {
        w->stats()->set_max_hitpoints(100.0f);
        w->stats()->set_hitpoints(100.0f);
    }

    tw.events.clear();
    tick_until_in(four, *levels[4], 20);
    tick_until_in(three, *levels[3], 20);
    ASSERT_EQ(levels[4], where(four));
    ASSERT_EQ(levels[3], where(three));
    tick(4); // nothing more happens once both have landed

    EXPECT_FLOAT_EQ(55.0f, four->stats()->hitpoints()) << "four levels: 15% x 3 = 45%";
    ASSERT_EQ(1u, four->damage_numbers.size()) << "four levels: one settle";
    EXPECT_FLOAT_EQ(45.0f, four->damage_numbers.back().value);
    EXPECT_FLOAT_EQ(70.0f, three->stats()->hitpoints()) << "three levels: 15% x 2 = 30%";
    ASSERT_EQ(1u, three->damage_numbers.size()) << "three levels: one settle";
    EXPECT_FLOAT_EQ(30.0f, three->damage_numbers.back().value);

    const std::vector<og::sim::Event> events = tw.events.drain();
    const auto clangs_in = [&events](int level) {
        return std::count_if(events.begin(), events.end(), [level](const og::sim::Event& e) {
            return e.kind == og::sim::EventKind::PlaySound &&
                   e.a == static_cast<std::uint32_t>(SOUND_CLANG) && e.level == level;
        });
    };
    EXPECT_EQ(1, clangs_in(4)) << "four levels: one clang, in the level it lands in";
    EXPECT_EQ(1, clangs_in(3)) << "three levels: one clang, in the level it lands in";
    const auto clangs = std::count_if(events.begin(), events.end(), [](const og::sim::Event& e) {
        return e.kind == og::sim::EventKind::PlaySound &&
               e.a == static_cast<std::uint32_t>(SOUND_CLANG);
    });
    EXPECT_EQ(2, clangs) << "no clang mid-fall";
}

TEST_F(MissionExits, a_fall_that_would_round_to_nothing_still_costs_one_hitpoint)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    a->stats()->set_max_hitpoints(5.0f);
    a->stats()->set_hitpoints(5.0f);
    // The control, over a second column of air beside the first.
    walker* b = hero(root(), 9, 7);
    b->stats()->set_max_hitpoints(100.0f);
    b->stats()->set_hitpoints(100.0f);
    paint(*levels[0], 9, 7, PIX_AIR);
    paint(*levels[1], 9, 7, PIX_AIR);

    tick_until_in(a, *levels[2], 6);
    tick_until_in(b, *levels[2], 6);
    ASSERT_EQ(levels[2], where(a));
    EXPECT_FLOAT_EQ(4.0f, a->stats()->hitpoints()) << "0.15 x 5 = 0.75 is charged as one hit point";
    ASSERT_EQ(1u, a->damage_numbers.size());
    EXPECT_FLOAT_EQ(1.0f, a->damage_numbers.back().value);
    ASSERT_EQ(levels[2], where(b));
    EXPECT_FLOAT_EQ(85.0f, b->stats()->hitpoints()) << "above one hit point the percentage stands";
}

TEST_F(MissionExits, an_invulnerable_walker_takes_no_fall_damage)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* potion = hero(root(), 7, 7);
    potion->set_invulnerable_left(200);
    walker* innate = hero(root(), 9, 7);
    innate->stats()->set_bit_flags(BIT_INVINCIBLE, 1);
    paint(*levels[0], 9, 7, PIX_AIR);
    paint(*levels[1], 9, 7, PIX_AIR);

    tick_until_in(potion, *levels[2], 6);
    tick_until_in(innate, *levels[2], 6);
    ASSERT_EQ(levels[2], where(potion));
    EXPECT_EQ(potion->stats()->max_hitpoints(), potion->stats()->hitpoints());
    EXPECT_TRUE(potion->damage_numbers.empty());
    ASSERT_EQ(levels[2], where(innate));
    EXPECT_EQ(innate->stats()->max_hitpoints(), innate->stats()->hitpoints());
}

TEST_F(MissionExits, a_wounded_walker_dies_of_a_fall_and_nobody_is_credited)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    a->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
    a->myguy->kills = 0;
    walker* bystander = hero(root(), 30, 30);
    bystander->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
    bystander->myguy->kills = 0;
    bystander->myguy->exp = 0;
    a->stats()->set_hitpoints(a->stats()->max_hitpoints() * 0.10f);
    a->set_regen_delay(1000);  // no regeneration on the way down
    std::array<std::uint32_t, 4> scores{};
    std::copy(std::begin(root().m_score), std::end(root().m_score), scores.begin());
    tw.events.clear();

    tick(12);
    EXPECT_TRUE(a->dead()) << "15% of full health is more than the 10% it had left";
    EXPECT_EQ(levels[2], where(a)) << "it dies where it lands";
    EXPECT_TRUE(holds_heart(*levels[2])) << "its heart drops in the level it landed in";
    EXPECT_FALSE(holds_heart(root()));
    EXPECT_TRUE(std::equal(scores.begin(), scores.end(), std::begin(root().m_score)))
        << "no team scores";
    const std::vector<og::sim::Event> events = tw.events.drain();
    EXPECT_EQ(0, std::count_if(events.begin(), events.end(), [](const og::sim::Event& e) {
                  return e.kind == og::sim::EventKind::ScoreChange;
              }));
    EXPECT_EQ(0, a->myguy->kills);
    EXPECT_EQ(0, bystander->myguy->kills);
    EXPECT_EQ(0u, bystander->myguy->exp);
    EXPECT_EQ(0u, a->last_attacker_id()) << "no attacker";
}

TEST_F(MissionExits, air_with_no_level_below_is_a_pit_even_for_the_invulnerable)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 7, 7);
    a->set_invulnerable_left(200);
    paint(root(), 7, 7, PIX_AIR);
    walker* b = hero(root(), 12, 9);
    paint(root(), 12, 7, PIX_AIR);

    tick();
    EXPECT_TRUE(a->dead()) << "the entry level has a level above and none below: its air is a pit";
    EXPECT_TRUE(a->damage_numbers.empty()) << "a pit is no damage";
    ASSERT_FALSE(b->dead()) << "b stands on ground";

    // A link to a level that is not in the mission leads nowhere either.
    upper.below_link = GameWorld::StackLink{};
    root().above_link = GameWorld::StackLink{};
    root().below_link = GameWorld::StackLink{40, 0, 0};
    put(b, 12, 7);
    tick();
    EXPECT_TRUE(b->dead());
}

// living::act_round asks dead() again after the exit tile: a walker that dies in a pit does
// nothing more in that turn. It has a foe beside it and would queue an order against it, as the
// control on ground beside it does, and its timers would run.
TEST_F(MissionExits, a_walker_that_dies_in_a_pit_stops_acting_that_same_turn)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    paint(root(), 7, 7, PIX_AIR);
    const auto fighter = [this](int cx, int cy) {
        walker* w = spawn(root(), 0, cx, cy);
        w->set_act_type(ACT_RANDOM);
        w->set_invulnerable_left(5);
        w->set_foe(stander(root(), 1, cx + 1, cy));
        return w;
    };
    walker* a = fighter(7, 7);
    walker* control = fighter(7, 12);

    EXPECT_FALSE(a->act()) << "a pit death ends the act: it answers 0";
    EXPECT_TRUE(a->dead());
    EXPECT_EQ(5, a->invulnerable_left()) << "no timer runs after the pit";
    EXPECT_FALSE(a->stats()->has_commands()) << "no order is queued after the pit";

    control->act();
    ASSERT_FALSE(control->dead()) << "the control stands on ground";
    EXPECT_EQ(4, control->invulnerable_left()) << "the control's turn runs its timers";
    EXPECT_TRUE(control->stats()->has_commands()) << "the control queues an order against its foe";
}

TEST_F(MissionExits, a_flyer_hovers_over_air)
{
    shaft(2, 7, 7);
    hold_open();
    walker* winged = hero(root(), 7, 7);
    winged->stats()->set_bit_flags(BIT_FLYING, 1);
    paint(root(), 9, 7, PIX_AIR);
    walker* potion = hero(root(), 9, 7);
    potion->set_flight_left(200);

    tick(10);
    EXPECT_EQ(&root(), where(winged)) << "a flyer never falls";
    EXPECT_EQ(&root(), where(potion));
    EXPECT_EQ(winged->stats()->max_hitpoints(), winged->stats()->hitpoints());
    EXPECT_EQ(0, winged->fall_stories_for_test());
}

TEST_F(MissionExits, any_footing_but_air_ends_a_fall_uncharged)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();

    tick();
    ASSERT_EQ(levels[1], where(a));
    ASSERT_EQ(1, a->fall_stories_for_test());
    // It walks off the hole before the fall goes on.
    put(a, 10, 10);
    tick(4);
    EXPECT_EQ(levels[1], where(a));
    EXPECT_EQ(0, a->fall_stories_for_test()) << "ground under it ends the fall, uncharged";
    EXPECT_EQ(max_hp, a->stats()->hitpoints());
    EXPECT_TRUE(a->damage_numbers.empty());

    // A fresh fall of two levels charges its own two levels, not the one abandoned.
    ASSERT_TRUE(og::mission::move_now(*a, root(), px(7), px(7)));
    tick_until_in(a, *levels[2], 8);
    ASSERT_EQ(levels[2], where(a));
    EXPECT_NEAR(max_hp * 0.85f, a->stats()->hitpoints(), 0.01f);
}

// A blink in the middle of a fall ends the fall at once, uncharged (walker::teleport): the next
// fall counts only its own levels.
TEST_F(MissionExits, a_blink_mid_fall_ends_the_fall_uncharged)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();

    tick();
    ASSERT_EQ(levels[1], where(a));
    ASSERT_EQ(1, a->fall_stories_for_test()) << "mid-fall: one level so far";
    {
        MissionLevelScope in_level(*levels[1]);
        ASSERT_TRUE(a->teleport()) << "the random blink finds a clear cell";
    }
    EXPECT_EQ(levels[1], where(a)) << "a blink stays in its level";
    EXPECT_EQ(0, a->fall_stories_for_test()) << "the blink ends the fall";
    EXPECT_EQ(max_hp, a->stats()->hitpoints()) << "and charges nothing";

    // Back over the hole: this fall is one level, and one level is free.
    put(a, 7, 7);
    tick_until_in(a, *levels[2], 8);
    ASSERT_EQ(levels[2], where(a));
    EXPECT_EQ(max_hp, a->stats()->hitpoints())
        << "the level fallen before the blink is not added to this fall";
}

// The two ends of a link disagree here (the loader refuses such a mission; a hand-built one can
// hold it): level 2 names level 3 below it, and level 3 names nothing above it. Level 3 has no
// stack link, so its air is plain ground, and a fall that lands on it has landed.
TEST_F(MissionExits, a_fall_onto_the_air_of_a_level_with_no_stack_link_lands_there)
{
    const auto levels = shaft(3, 7, 7);
    levels[2]->above_link = GameWorld::StackLink{};
    paint(*levels[2], 7, 7, PIX_AIR);
    ASSERT_FALSE(og::mission::has_stack_link(*levels[2]));
    hold_open();
    walker* a = hero(root(), 7, 7);
    const float max_hp = a->stats()->max_hitpoints();

    tick_until_in(a, *levels[2], 6);
    ASSERT_EQ(levels[2], where(a));
    ASSERT_TRUE(on_cell(a, 7, 7)) << "it lands on the air";
    EXPECT_NEAR(max_hp * 0.85f, a->stats()->hitpoints(), 0.01f)
        << "the fall of two levels settles there: 15% of full health";
    ASSERT_EQ(1u, a->damage_numbers.size());
    EXPECT_EQ(0, a->fall_stories_for_test()) << "the fall is over";
}

// --- What the display is told ------------------------------------------------------

// A stair up tells the display one move: the walker's, a stair step from the
// entry level to the level above, stamped with the level above.
// Break: Mission::apply without the LevelMove event (no word at all).
TEST_F(MissionExits, a_stair_up_tells_the_display_one_stair_move)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);

    tw.events.clear();
    tick();
    ASSERT_EQ(&upper, where(a));
    og::test::expect_one_told_move(tw.events, a->entity_id(), TransferKind::Stair, 0,
                                   og::mission::index_of(upper), root().tick_count_);
}

// A stair down from an interior level tells one stair step from that level to
// the one below, even where the landing was blocked and the walker nudged.
// Break: the event telling the level the walker came to as the level it left.
TEST_F(MissionExits, a_stair_down_tells_the_display_one_stair_move)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* a = hero(upper, 8, 8);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    stander(root(), 1, 8, 8);

    // The level above takes its turn once it wakes; the last tick's events
    // are the move's.
    for (int ticks = 0; where(a) != &root() && ticks < 4; ++ticks)
    {
        tw.events.clear();
        tick();
    }
    ASSERT_EQ(&root(), where(a));
    EXPECT_TRUE(on_cell(a, 7, 7)) << "nudged off the blocked landing";
    og::test::expect_one_told_move(tw.events, a->entity_id(), TransferKind::Stair,
                                   og::mission::index_of(upper), 0, root().tick_count_);
}

// A fall of two levels is two moves, each told on its own tick: a fall from
// the entry level to the middle level, then from there to the bottom one.
// Break: the event telling the move's kind as a stair (every move a stair).
TEST_F(MissionExits, a_fall_tells_the_display_one_fall_move)
{
    const auto levels = shaft(3, 7, 7);
    hold_open();
    walker* a = hero(root(), 7, 7);

    tw.events.clear();
    tick();
    ASSERT_EQ(levels[1], where(a));
    og::test::expect_one_told_move(tw.events, a->entity_id(), TransferKind::Fall, 0,
                                   og::mission::index_of(*levels[1]), root().tick_count_);

    tw.events.clear();
    int ticks = 0;
    while (where(a) == levels[1] && ticks < 6)
    {
        EXPECT_TRUE(og::test::level_moves(tw.events).empty()) << "nothing told while it hovers";
        tw.events.clear();
        tick();
        ++ticks;
    }
    ASSERT_EQ(levels[2], where(a));
    og::test::expect_one_told_move(tw.events, a->entity_id(), TransferKind::Fall,
                                   og::mission::index_of(*levels[1]),
                                   og::mission::index_of(*levels[2]), root().tick_count_);
}

// --- Links and offsets -------------------------------------------------------------------

TEST_F(MissionExits, exits_land_on_the_same_tile_shifted_by_the_links_offset)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower, 3, -2);
    hold_open();
    walker* a = hero(root(), 7, 7);
    paint(root(), 7, 7, PIX_AIR);

    tick();
    ASSERT_EQ(&lower, where(a));
    EXPECT_TRUE(on_cell(a, 10, 5)) << "tile (7, 7) of the entry level lies over (10, 5) below";

    paint(lower, 12, 9, PIX_ZSTAIR_UP);
    put(a, 12, 9);
    tick_until_in(a, root(), 4);
    ASSERT_EQ(&root(), where(a));
    EXPECT_TRUE(on_cell(a, 9, 11)) << "tile (12, 9) below lies under (9, 11) of the entry level";
}

TEST_F(MissionExits, an_arrival_outside_the_target_grid_is_refused)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower, 25, 0);
    hold_open();
    walker* a = hero(root(), 15, 7);
    paint(root(), 15, 7, PIX_AIR);

    tick();
    EXPECT_EQ(&root(), where(a))
        << "(40, 7) is off the 40-wide level below: nothing is clear, though (39, 6) is ground";
    EXPECT_FALSE(a->dead()) << "it hovers";
    EXPECT_EQ(TransferOutcome::None, mission().last_outcome(a->entity_id())) << "nothing was queued";

    root().below_link.dx = 0;
    lower.above_link.dx = 0;
    tick(6);
    EXPECT_EQ(&root(), where(a)) << "a refused move waits six ticks";
    tick();
    EXPECT_EQ(&lower, where(a));
    EXPECT_TRUE(on_cell(a, 15, 7));
}

// --- Who takes an exit ---------------------------------------------------------------------

TEST_F(MissionExits, a_corpse_an_ignored_walker_or_a_weapon_never_takes_an_exit_tile)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    for (int x = 4; x <= 10; x += 2)
        paint(root(), x, 7, PIX_AIR);
    walker* corpse = hero(root(), 4, 7);
    corpse->set_dead(1);
    walker* ignored = hero(root(), 6, 7);
    ignored->set_ignore(1);
    walker* knife = spawn(root(), 0, 8, 7, Order::Weapon, FAMILY_KNIFE);
    walker* live = hero(root(), 10, 7);

    corpse->take_exit_tile();
    ignored->take_exit_tile();
    knife->take_exit_tile();
    EXPECT_TRUE(mission().transfers().empty()) << "a corpse, an ignored walker and a weapon stay";

    live->take_exit_tile();
    ASSERT_EQ(1u, mission().transfers().size()) << "the control: a live walker over air falls";
    EXPECT_EQ(live->entity_id(), mission().transfers().front().entity_id);
    EXPECT_EQ(TransferKind::Fall, mission().transfers().front().kind);
}

TEST_F(MissionExits, a_shot_over_air_flies_on)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    paint(root(), 5, 6, PIX_AIR);
    paint(root(), 9, 6, PIX_AIR);
    const auto shot = [this](int family, int cx) {
        walker* k = spawn(root(), 0, cx, 6, Order::Weapon, family);
        k->set_act_type(ACT_FIRE);
        k->set_lineofsight(30);
        k->set_lastx(0.0f);
        k->set_lasty(0.0f);
        return k;
    };
    walker* knife = shot(FAMILY_KNIFE, 5);
    walker* rock = shot(FAMILY_ROCK, 9);

    knife->act();
    rock->act();
    EXPECT_FALSE(knife->dead()) << "a shot over air flies on";
    EXPECT_FALSE(rock->dead()) << "a rock, which once dropped through air to the floor below, flies on too";
    EXPECT_EQ(&root(), where(knife)) << "a shot never leaves its level";
    EXPECT_EQ(&root(), where(rock));
    EXPECT_TRUE(mission().transfers().empty());
}

TEST_F(MissionExits, air_and_stairs_are_plain_ground_in_a_level_with_no_stack_link)
{
    // A lone level.
    paint(root(), 7, 7, PIX_AIR);
    paint(root(), 10, 7, PIX_ZSTAIR_UP);
    paint(root(), 13, 7, PIX_ZSTAIR_DOWN);
    walker* on_air = hero(root(), 7, 7);
    walker* on_up = hero(root(), 10, 7);
    walker* on_down = hero(root(), 13, 7);
    stander(root(), 1, 30, 50);
    ASSERT_EQ(nullptr, root().mission());
    tick(20);
    for (walker* w : {on_air, on_up, on_down})
    {
        EXPECT_FALSE(w->dead()) << "no pit in a lone level";
        EXPECT_EQ(&root(), where(w));
    }
    EXPECT_TRUE(on_cell(on_air, 7, 7));
    EXPECT_TRUE(on_cell(on_up, 10, 7));
    EXPECT_TRUE(on_cell(on_down, 13, 7));

    // A level of a mission joined to the others by exit pads only.
    GameWorld& other = add_level(2);
    stander(other, 1, 20, 20);
    tick(20);
    for (walker* w : {on_air, on_up, on_down})
    {
        EXPECT_FALSE(w->dead()) << "no stack link: no pit";
        EXPECT_EQ(&root(), where(w)) << "no stack link: no stairs";
    }
}

TEST_F(MissionExits, a_walker_with_a_move_already_queued_takes_no_exit_that_tick)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    GameWorld& elsewhere = add_level(3);
    GameWorld& under_elsewhere = add_level(4);
    stack(elsewhere, under_elsewhere);
    hold_open();
    walker* a = hero(root(), 8, 8);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(elsewhere, 6, 4, PIX_AIR);

    ASSERT_TRUE(og::mission::request_transfer(*a, elsewhere, px(4), px(4), TransferKind::Script));
    tick();
    ASSERT_EQ(&elsewhere, where(a)) << "the first request of the tick wins over the stair";

    put(a, 6, 4);
    tick();
    EXPECT_EQ(&under_elsewhere, where(a))
        << "the stair queued nothing, so it started no cooldown: the air drops it at once";
}

TEST_F(MissionExits, a_refused_move_of_another_kind_starts_no_exit_cooldown)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    GameWorld& walled = add_level(3);
    fill(walled, PIX_H_WALL1);
    hold_open();
    walker* a = hero(root(), 4, 4);
    paint(root(), 6, 4, PIX_AIR);

    ASSERT_TRUE(og::mission::request_transfer(*a, walled, px(10), px(10), TransferKind::Script));
    tick();
    ASSERT_EQ(TransferOutcome::Refused, mission().last_outcome(a->entity_id()));
    ASSERT_EQ(&root(), where(a));

    put(a, 6, 4);
    tick();
    EXPECT_EQ(&lower, where(a)) << "a script's refused move is no exit tile's: no cooldown";
}

TEST_F(MissionExits, a_dropped_exit_move_leaves_its_walker_where_it_went)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    GameWorld& elsewhere = add_level(3);
    hold_open();
    walker* a = hero(root(), 8, 8);

    ASSERT_TRUE(og::mission::request_transfer(*a, upper, px(8), px(8), TransferKind::Stair));
    ASSERT_TRUE(og::mission::move_now(*a, elsewhere, px(5), px(5)));
    tick();
    EXPECT_EQ(TransferOutcome::Dropped, mission().last_outcome(a->entity_id()));
    EXPECT_EQ(&elsewhere, where(a));
    EXPECT_TRUE(on_cell(a, 5, 5));
}

// --- Route planning -----------------------------------------------------------------------

std::vector<std::pair<int, int>> route(walker* w, int gx, int gy)
{
    w->path_to_foe.clear();
    w->find_path_to_point(px(gx), px(gy));
    std::vector<std::pair<int, int>> cells;
    for (PathState s : w->path_to_foe)
        cells.emplace_back(GET_STATE_X(s) / GRID_SIZE, GET_STATE_Y(s) / GRID_SIZE);
    return cells;
}

// Cells of a route on row 6 other than the gap at x = 18.
int steps_on_air(const std::vector<std::pair<int, int>>& cells)
{
    return static_cast<int>(std::count_if(cells.begin(), cells.end(), [](const auto& c) {
        return c.second == 6 && c.first != 18;
    }));
}

TEST_F(MissionExits, a_non_flyers_route_goes_round_air_in_a_linked_level)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    GameWorld& unlinked = add_level(3);
    // A row of air across both levels, with one gap of ground at x = 18.
    for (int x = 0; x < 40; ++x)
    {
        paint(root(), x, 6, PIX_AIR);
        paint(unlinked, x, 6, PIX_AIR);
    }
    paint(root(), 18, 6, PIX_GRASS1);
    paint(unlinked, 18, 6, PIX_GRASS1);

    walker* grounder = spawn(root(), 0, 4, 4);
    const auto round = route(grounder, 4, 10);
    ASSERT_FALSE(round.empty());
    EXPECT_EQ(0, steps_on_air(round)) << "a walker that cannot fly plans no step onto the air";
    EXPECT_NE(round.end(), std::find(round.begin(), round.end(), std::make_pair(18, 6)))
        << "it crosses the row at the gap";

    walker* flyer = spawn(root(), 0, 4, 4);
    flyer->stats()->set_bit_flags(BIT_FLYING, 1);
    EXPECT_GT(steps_on_air(route(flyer, 4, 10)), 0) << "a flyer crosses the air";

    {
        MissionLevelScope in_unlinked(unlinked);
        walker* plain = spawn(unlinked, 0, 4, 4);
        EXPECT_GT(steps_on_air(route(plain, 4, 10)), 0)
            << "with no stack link the air is plain ground to the route";
    }

    // The same rule in the maps a bot's route is read from (Gameplay Fixes).
    root().gameplay_fixes = 1;
    walker* bot = spawn(root(), 0, 4, 4);
    ASSERT_TRUE(bot->is_bot());
    const auto mapped = route(bot, 4, 10);
    EXPECT_GT(root().reach_maps.builds(), 0u) << "the bot's route was read from the maps";
    ASSERT_FALSE(mapped.empty());
    EXPECT_EQ(0, steps_on_air(mapped)) << "the maps keep the bot's route off the air too";
}


// --- What stays behind ---------------------------------------------------------------

// The live teleport markers of `mage` in `level`'s object list.
std::vector<walker*> markers_of(const GameWorld& level, const walker* mage)
{
    std::vector<walker*> out;
    for (const auto& uptr : level.oblist)
        if (uptr->query_order() == Order::FX && uptr->family() == FAMILY_MARKER &&
            !uptr->dead() && (mage == nullptr || uptr->owner() == mage))
            out.push_back(uptr.get());
    return out;
}

// A teleport to a marker left in another level places a fresh marker instead
// (design 6.4). A mage lays its marker in the entry level and climbs the
// stair: the marker stays where it was laid, with its owner remembered by
// number. Up there a teleport finds no marker of the mage's in its own level
// and blinks inside that level; the marker below keeps its uses. Laying a
// marker there lays a second one, and the first, in another level, is not
// the mage's to take away. Back down the stair, the first marker is the
// mage's again as it arrives (an owner takes back at once what it left
// standing in a level), and a teleport lands the mage on it.
// Each teleport runs as the game runs it: an unshifted TELEPORT starts the
// fade-out, and the teleport itself is made when the fade-out ends, in the
// mage's own turn of the mission's tick, which runs it in the mage's level.
// Break: walker::teleport looking for the caster's marker in the entry
// level's list by its remembered owner too (in the level above the mage is
// set on the spot of the marker below, which spends a use).
// Break: Mission::move not handing a mover the things it left in the level
// it arrives in (back in the entry level the marker has no owner on the tick
// of the arrival).
TEST_F(MissionExits, a_marker_left_in_another_level_stays_there_and_a_fresh_one_is_laid)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    walker* mage = spawn(root(), 0, 24, 24, Order::Living, FAMILY_MAGE);
    mage->set_act_type(ACT_CONTROL);
    mage->stats()->set_level(8); // a bot's marker holds 8 / 4 + 1 = 3 uses
    mage->stats()->set_max_magicpoints(1000.0f);
    mage->stats()->set_magicpoints(1000.0f);
    mage->set_shifter_down(1);
    const auto lay_marker = [mage](GameWorld& level) {
        MissionLevelScope in_level(level);
        mage->set_busy(0.0f);
        mage->set_current_special(1);
        std::string reason;
        EXPECT_TRUE(mage->special(nullptr, &reason)) << "TELEPORT MARKER: " << reason;
    };

    lay_marker(root());
    const std::vector<walker*> laid = markers_of(root(), mage);
    ASSERT_EQ(1u, laid.size());
    walker* const first = laid.front();
    const short first_x = first->xpos();
    const short first_y = first->ypos();
    ASSERT_EQ(3, first->lifetime());

    put(mage, 8, 8);
    tick();
    ASSERT_EQ(&upper, where(mage)) << "the stair took the mage up";
    EXPECT_EQ(&root(), where(first)) << "the marker stays in the level it was laid in";
    EXPECT_EQ(nullptr, first->owner()) << "no pointer into another level";
    EXPECT_EQ(mage->entity_id(), first->remembered_owner_id()) << "the owner is remembered";

    // Where the mage would stand, centred on the first marker.
    const short on_first_x = static_cast<short>(first_x + first->sizex() / 2 - mage->sizex() / 2);
    const short on_first_y = static_cast<short>(first_y + first->sizey() / 2 - mage->sizey() / 2);
    // An unshifted TELEPORT's fade-out (what the cast starts), then ticks
    // until the fade-out ends and the teleport is made, and on until the
    // fade-in that follows it ends: true when the teleport was made and the
    // mage walks again.
    const auto teleport_in_the_tick = [&]() {
        mage->set_ani_type(static_cast<char>(ANI_TELE_OUT));
        mage->set_cycle(0);
        for (int t = 0; t < 40 && mage->ani_type() == ANI_TELE_OUT; ++t)
            tick();
        const bool made = mage->ani_type() == ANI_TELE_IN;
        for (int t = 0; t < 40 && mage->ani_type() == ANI_TELE_IN; ++t)
            tick();
        return made && mage->ani_type() == ANI_WALK;
    };
    const short stair_x = mage->xpos();
    const short stair_y = mage->ypos();
    ASSERT_TRUE(teleport_in_the_tick()) << "the fade-out ended and the teleport was made";
    EXPECT_EQ(&upper, where(mage)) << "a blink stays in its level";
    EXPECT_FALSE(mage->xpos() == stair_x && mage->ypos() == stair_y)
        << "the random blink found a clear cell";
    EXPECT_FALSE(mage->xpos() == on_first_x && mage->ypos() == on_first_y)
        << "the marker in the level below is no destination";
    EXPECT_EQ(3, first->lifetime()) << "and spends no use";
    EXPECT_EQ(0, first->dead());

    lay_marker(upper);
    const std::vector<walker*> above = markers_of(upper, mage);
    ASSERT_EQ(1u, above.size()) << "a fresh marker in the level above";
    walker* const second = above.front();
    EXPECT_NE(first, second);
    EXPECT_EQ(0, first->dead()) << "the marker below is not taken away";
    EXPECT_EQ(first_x, first->xpos());
    EXPECT_EQ(first_y, first->ypos());
    EXPECT_EQ(&root(), where(first));
    EXPECT_EQ(1u, markers_of(root(), nullptr).size()) << "two live markers, one in each level";
    EXPECT_EQ(1u, markers_of(upper, nullptr).size());

    put(mage, 10, 8); // off the stair it arrived on, which rearms it
    tick(8);
    ASSERT_EQ(&upper, where(mage));
    put(mage, 8, 8);
    tick_until_in(mage, root(), 8);
    ASSERT_EQ(&root(), where(mage)) << "the stair took the mage down";
    EXPECT_EQ(mage, first->owner()) << "the first marker is the mage's again as it arrives";
    EXPECT_EQ(0u, first->remembered_owner_id());

    ASSERT_TRUE(teleport_in_the_tick()) << "the fade-out ended and the teleport was made";
    EXPECT_EQ(&root(), where(mage));
    EXPECT_EQ(on_first_x, mage->xpos()) << "the teleport lands the mage on its first marker";
    EXPECT_EQ(on_first_y, mage->ypos());
    EXPECT_EQ(2, first->lifetime()) << "the trip spends one use";
    EXPECT_EQ(0, second->dead()) << "the marker above stays where it was laid";
    EXPECT_EQ(&upper, where(second));
}

// A seat drives a caster (a bot of the family: no intelligence to ask). It
// lays a marker in the entry level, climbs the stair and lays one in the
// level above: one marker in each level, the first untouched. It comes back
// down and, on its first tick back, the seat lays a marker again. A seat's
// input runs before any turn of the tick; the marker left in the entry level
// took its owner up in the move, so the new marker retires it and the caster
// keeps one marker in each level, never two in one.
void MissionExits::lay_markers_by_seat_up_and_back(int family)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(upper, 8, 8, PIX_ZSTAIR_DOWN);
    walker* caster = spawn(root(), 0, 24, 24, Order::Living, family);
    caster->stats()->set_level(8);
    caster->stats()->set_max_magicpoints(1000.0f);
    caster->stats()->set_magicpoints(1000.0f);
    caster->set_current_special(1);

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    server.bind_player(peer, 0u, 0, caster);
    ASSERT_EQ(caster, server.player_control(0));

    // One server step: the seat's input, then the mission's tick. With `lay`
    // the seat presses Special with Shift held: TELEPORT MARKER.
    const auto step = [&](bool lay) {
        InputState input;
        input.clear();
        input.players[0].pressed[static_cast<int>(InputAction::Special)] = lay;
        input.players[0].held[static_cast<int>(InputAction::Special)] = lay;
        input.players[0].held[static_cast<int>(InputAction::Shift)] = lay;
        client->send_input(peer, std::make_shared<InputState>(input), root().tick_count_ + 1u);
        server.step();
    };
    // A press of TELEPORT MARKER by a caster whose busy has run out, then a
    // release.
    const auto lay = [&]() {
        caster->set_busy(0.0f);
        step(true);
        step(false);
    };
    // Steps until the caster stands in `level`, at most `limit` steps.
    const auto step_until_in = [&](const GameWorld& level, int limit) {
        for (int i = 0; i < limit && where(caster) != &level; ++i)
            step(false);
    };
    // The ids of the live markers in `level`, whoever owns them.
    const auto marker_ids = [](const GameWorld& level) {
        std::vector<std::uint32_t> ids;
        for (const walker* m : markers_of(level, nullptr))
            ids.push_back(m->entity_id());
        return ids;
    };

    lay();
    const std::vector<walker*> laid = markers_of(root(), caster);
    ASSERT_EQ(1u, laid.size()) << "the seat lays a marker in the entry level";
    walker* const first = laid.front();
    const std::uint32_t first_id = first->entity_id();

    put(caster, 8, 8);
    step_until_in(upper, 8);
    ASSERT_EQ(&upper, where(caster)) << "the stair took the caster up";
    lay();
    const std::vector<walker*> above = markers_of(upper, caster);
    ASSERT_EQ(1u, above.size()) << "the seat lays a marker in the level above";
    const std::uint32_t second_id = above.front()->entity_id();
    EXPECT_EQ(0, first->dead()) << "the marker in the entry level is not taken away";
    EXPECT_EQ(std::vector<std::uint32_t>{first_id}, marker_ids(root()))
        << "one marker in each level";

    put(caster, 10, 8); // off the stair it arrived on, which rearms it
    for (int i = 0; i < 8; ++i)
        step(false);
    put(caster, 8, 8);
    step_until_in(root(), 8);
    ASSERT_EQ(&root(), where(caster)) << "the stair took the caster down";
    EXPECT_EQ(caster, first->owner()) << "the marker it left there took its owner up in the move";

    // The first tick back: the seat's press runs before any turn of the tick.
    caster->set_busy(0.0f);
    step(true);
    const std::vector<walker*> back = markers_of(root(), nullptr);
    ASSERT_EQ(1u, back.size()) << "one live marker in the entry level, not two";
    EXPECT_NE(first_id, back.front()->entity_id()) << "a new one: the one left there is retired";
    EXPECT_EQ(caster, back.front()->owner());
    EXPECT_EQ(std::vector<std::uint32_t>{second_id}, marker_ids(upper))
        << "the marker in the level above stays";
}

// Break: Mission::move not taking up the walkers that remember the mover (the
// marker left in the entry level has no owner when the seat's press runs, so
// a second marker is laid beside it and the mage owns two there).
TEST_F(MissionExits, a_seated_mage_back_in_a_level_lays_one_marker_there_on_its_first_tick)
{
    lay_markers_by_seat_up_and_back(FAMILY_MAGE);
}

// The archmage's marker scan is the mage's: its own level, its own markers.
// Break: Mission::move not taking up the walkers that remember the mover (the
// archmage owns two live markers in the entry level).
TEST_F(MissionExits, a_seated_archmage_keeps_one_marker_in_each_level)
{
    lay_markers_by_seat_up_and_back(FAMILY_ARCHMAGE);
}

}  // namespace
