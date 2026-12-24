/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// Who goes where in a mission of several levels (og::mission, mission_routes.h,
// docs/multi-level-design.md 6.3, 7.2 and 7.3): the way a walker with nobody
// to fight in its own level takes, the followers and summoned creatures left
// behind, the setters that never point into another level, and the exit pads
// that lead to another level of the mission.

#include "../level_move_events.h"
#include "../test_game_world_fixture.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mission_routes.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/sim_input_handler.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using og::mission::MissionLevelScope;
using og::mission::TransferKind;

bool in_list(const GameWorld::EntityList& list, const walker* w)
{
    return std::any_of(list.begin(), list.end(),
                       [w](const auto& uptr) { return uptr.get() == w; });
}

// The entry level is the fixture's TestGameWorld (level 1, a 40x60 grass
// grid); every other level is a bare GameWorld with its own grass grid.
class MissionRoutes : public ::testing::Test
{
protected:
    og::test::ScopedPackStoreState pack_store_restore_;
    TestGameWorld tw{1};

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

    // A 16x16 walker of `team` at (x, y) in `level`, of act `act`.
    walker* spawn(GameWorld& level, int team, short x, short y, char act = ACT_SIT,
                  Order order = Order::Living, int family = FAMILY_SOLDIER)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(order, family);
        EXPECT_NE(nullptr, w);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_sizex(16);
        w->set_sizey(16);
        w->setxy(x, y);
        w->set_act_type(act);
        return w;
    }

    // A bot: a walker that wanders and hunts on its own.
    walker* bot(GameWorld& level, int team, short x, short y)
    {
        return spawn(level, team, x, y, ACT_RANDOM);
    }

    // A live exit pad at (x, y) of `level` that leads to level `destination`.
    walker* pad(GameWorld& level, short x, short y, int destination)
    {
        MissionLevelScope in_level(level);
        walker* p = level.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        EXPECT_NE(nullptr, p);
        p->setxy(x, y);
        p->stats()->set_level(static_cast<short>(destination));
        return p;
    }

    // A team-0 start marker at (x, y) of `level`.
    walker* marker(GameWorld& level, int team, short x, short y)
    {
        walker* m = spawn(level, team, x, y, ACT_SIT, Order::Special, FAMILY_RESERVED_TEAM);
        return m;
    }

    void tile(GameWorld& level, int cx, int cy, unsigned char t)
    {
        level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)] = t;
    }

    // Wakes `level`: a team-0 sitter stands in it for one tick, then leaves for
    // the entry level, so the level is awake and holds nobody of the players'.
    void wake(GameWorld& level)
    {
        walker* sitter = spawn(level, 0, 600, 900);
        tick();
        ASSERT_TRUE(og::mission::is_awake(level));
        ASSERT_TRUE(og::mission::move_now(*sitter, root(), 600, 900));
    }

    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
            root().tick();
    }

    // Ticks until `done` holds, at most `limit` ticks; true when it held.
    template <typename Done>
    bool tick_until(Done done, int limit)
    {
        for (int i = 0; i < limit; ++i)
        {
            if (done())
                return true;
            tick();
        }
        return done();
    }

    // The hand-out's call: the walker's walk memory as it stood before it.
    void choose(GameWorld& level, walker& w)
    {
        MissionLevelScope in_level(level);
        og::mission::choose_way(level, w, w.stats()->last_distance());
    }

    // The tile under the centre of `w`'s box.
    static std::pair<int, int> centre(const walker& w)
    {
        return {(w.xpos() + w.sizex() / 2) / GRID_SIZE, (w.ypos() + w.sizey() / 2) / GRID_SIZE};
    }

    // Where a 16x16 walker centred on `spot` stands.
    static std::pair<int, int> centred_on(const walker& spot)
    {
        return {spot.xpos() + (spot.sizex() - 16) / 2, spot.ypos() + (spot.sizey() - 16) / 2};
    }

    // A player-controlled hero centred on `on`, faced right so every
    // walkstep(1, 0) is a movement probe.
    walker* hero_on(GameWorld& level, const walker& on)
    {
        const auto [x, y] = centred_on(on);
        walker* h = spawn(level, 0, static_cast<short>(x), static_cast<short>(y), ACT_CONTROL);
        h->set_curdir(static_cast<signed char>(FACE_RIGHT));
        h->set_enddir(static_cast<char>(FACE_RIGHT));
        return h;
    }

    // One movement probe where `w` stands (a step right and back).
    void probe(GameWorld& level, walker& w)
    {
        MissionLevelScope in_level(level);
        const short x = w.xpos();
        const short y = w.ypos();
        w.walkstep(1, 0);
        w.setxy(x, y);
    }

    int notifications(const char* needle)
    {
        return static_cast<int>(std::count_if(
            tw.events.events().begin(), tw.events.events().end(), [needle](const auto& ev) {
                return ev.kind == og::sim::EventKind::Notification &&
                       ev.text.find(needle) != std::string::npos;
            }));
    }

    int exit_prompts()
    {
        return static_cast<int>(std::count_if(
            tw.events.events().begin(), tw.events.events().end(), [](const auto& ev) {
                return ev.kind == og::sim::EventKind::RequestExitConfirmation;
            }));
    }

    // The seat's hero presses Summon Defense (Shift+Yell): the first press summons, the next
    // releases.
    SimInputResult shift_yell(walker& hero)
    {
        InputState input;
        input.clear();
        input.players[0].pressed[static_cast<int>(InputAction::Yell)] = true;
        input.players[0].held[static_cast<int>(InputAction::Yell)] = true;
        input.players[0].held[static_cast<int>(InputAction::Shift)] = true;
        SimInputDebounce debounce{};
        walker* control = &hero;
        GameWorld& level = *hero.owning_world();
        MissionLevelScope in_level(level);
        return sim_process_player_input(input.players[0], control, level, 0, 0, debounce,
                                        &tw.events);
    }

    // A seat's hero (seat `seat`) at (x, y) of `level`.
    walker* seated_hero(GameWorld& level, int seat, short x, short y)
    {
        walker* h = spawn(level, 0, x, y, ACT_CONTROL);
        h->set_user(static_cast<signed char>(seat));
        h->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
        return h;
    }

    // Makes `thief` a level-7 thief ready to cast CHARM OPPONENT (slot 3 with
    // the shift), with magic to spare: its charm reaches 44 px.
    static void ready_to_charm(walker& thief)
    {
        thief.stats()->set_level(7);
        thief.stats()->set_max_magicpoints(500.0f);
        thief.stats()->set_magicpoints(500.0f);
        thief.set_busy(0);
        thief.set_current_special(3);
        thief.set_shifter_down(1);
    }

    // A long wall along row `row` of `level`, from column `from` to column `to`.
    void wall_row(GameWorld& level, int row, int from, int to)
    {
        for (int x = from; x <= to; ++x)
            tile(level, x, row, PIX_WALL2);
    }

    // `count` sitters of `team` packed in rows 40 and on of `level`, far from
    // anything else: a crowd for the collision map.
    void crowd(GameWorld& level, int team, int count)
    {
        for (int i = 0; i < count; ++i)
            spawn(level, team, static_cast<short>((i % 36 + 2) * GRID_SIZE),
                  static_cast<short>((i / 36 + 40) * GRID_SIZE));
    }

    // The staging of the walks round a wall: the entry level holds a down
    // stair at (20, 8) and an orc of team 1 at (20, `orc_row`), with `sitters`
    // team-1 sitters far off. The heroes are in the level below. Returns the
    // orc; the walls are the test's.
    walker* orc_under_a_stair(int sitters, int orc_row)
    {
        GameWorld& below = add_level(2);
        root().below_link = GameWorld::StackLink{2, 0, 0};
        below.above_link = GameWorld::StackLink{1, 0, 0};
        spawn(below, 0, 64, 900, ACT_CONTROL);
        tile(root(), 20, 8, PIX_ZSTAIR_DOWN);
        crowd(root(), 1, sitters);
        return bot(root(), 1, static_cast<short>(20 * GRID_SIZE), static_cast<short>(orc_row * GRID_SIZE));
    }

    bool queued(const walker& w)
    {
        const auto& t = mission().transfers();
        return std::any_of(t.begin(), t.end(),
                           [&w](const auto& r) { return r.entity_id == w.entity_id(); });
    }
};

// --- The way (design 7.2) ----------------------------------------------------

TEST_F(MissionRoutes, a_lone_level_gives_no_way_and_its_pads_keep_their_prompt)
{
    // No mission: the fixture's level is a world of its own.
    walker* friend_bot = bot(root(), 0, 64, 64);
    walker* home = pad(root(), 300, 300, 1);  // leads to the level itself
    walker* hero = hero_on(root(), *home);
    tick();
    EXPECT_EQ(nullptr, friend_bot->way());

    root().level_done = 0;
    {
        MissionLevelScope in_level(root());
        EXPECT_TRUE(home->eat_me(hero));
    }
    EXPECT_EQ(1, notifications("Foes remain")) << "a lone level's pad keeps the old rules";
    og::mission::note_arrival_spots(root());  // the loader notes spots after any load
    EXPECT_EQ(nullptr, root().mission()) << "a lone level gets no mission, not even to note spots";
}

TEST_F(MissionRoutes, a_foe_whose_level_is_empty_walks_to_the_stair_toward_the_heroes)
{
    walker* hero = spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* orc = bot(below, 1, 64, 64);
    wake(below);

    tick();
    const og::mission::Way* way = orc->way();
    ASSERT_NE(nullptr, way) << "the hand-out found nobody, so the orc is given its way";
    EXPECT_EQ(12, way->tile_x);
    EXPECT_EQ(8, way->tile_y);
    EXPECT_EQ(0u, way->pad_id) << "a stair";
    EXPECT_EQ(0, way->next_level) << "up, toward the heroes in the entry level";

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*orc) == &root(); }, 1500))
        << "the orc walks onto the stair tile and the stair carries it up; it is at "
        << orc->xpos() << "," << orc->ypos();
    EXPECT_EQ(nullptr, orc->way()) << "it has arrived: the way is behind it";
    ASSERT_TRUE(tick_until([&] { return orc->foe() == hero; }, 200))
        << "in the heroes' level the hand-out gives it the hero";
}

// A level holds no floors, and a foe scan sees its own level only. A ghost (it
// flies) of the foes' side stands in the level below at the very spot where
// the hero stands in the entry level: neither foe search answers it the hero,
// and it is given the way up and takes the stair as a walker that cannot fly
// does (design 6.1 and 7.2). There, the hand-out gives it the hero.
TEST_F(MissionRoutes, a_flyer_whose_foes_are_all_in_another_level_flies_the_stair_to_them)
{
    walker* hero = spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* ghost = spawn(below, 1, 64, 64, ACT_RANDOM, Order::Living, FAMILY_GHOST);
    ASSERT_TRUE(ghost->flies()) << "the staging: the ghost flies";
    wake(below);
    {
        MissionLevelScope in_level(below);
        EXPECT_EQ(nullptr, below.find_nearest_foe(ghost))
            << "the full scan sees its own level, where nobody stands to fight";
        EXPECT_EQ(nullptr, below.find_near_foe(ghost)) << "and so does the quick search";
    }

    tick();
    const og::mission::Way* way = ghost->way();
    ASSERT_NE(nullptr, way) << "a flyer with nobody to fight in its level is given its way";
    EXPECT_EQ(12, way->tile_x);
    EXPECT_EQ(8, way->tile_y);
    EXPECT_EQ(0u, way->pad_id) << "a stair";
    EXPECT_EQ(0, way->next_level) << "up, toward the hero in the entry level";

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*ghost) == &root(); }, 1500))
        << "the ghost flies onto the stair tile and the stair carries it up; it is at "
        << ghost->xpos() << "," << ghost->ypos();
    ASSERT_TRUE(tick_until([&] { return ghost->foe() == hero; }, 200))
        << "in the hero's level the hand-out gives it the hero";
}

TEST_F(MissionRoutes, a_foe_in_line_with_its_stair_does_not_stop_short_of_the_tile)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 20, 8, PIX_ZSTAIR_UP);
    wake(below);
    // In line with the stair, 98 px from the spot centred on it: a soldier's 4 px steps bring it
    // to 10 px short, where a point walk counts itself arrived with its centre still on the tile
    // before.
    walker* orc = bot(below, 1, static_cast<short>(20 * GRID_SIZE - 98), static_cast<short>(8 * GRID_SIZE));
    choose(below, *orc);
    ASSERT_NE(nullptr, orc->way());

    ASSERT_TRUE(tick_until([&] { return centre(*orc) == std::make_pair(20, 8); }, 600))
        << "the orc walks all the way onto the stair tile, now at " << orc->xpos() << ","
        << orc->ypos();
}

TEST_F(MissionRoutes, a_foe_ignores_a_sleeping_level_and_a_route_through_one)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& start = add_level(2);
    GameWorld& sleeping_foe = add_level(3);
    GameWorld& sleeping_way = add_level(4);
    GameWorld& awake_a = add_level(5);
    GameWorld& awake_b = add_level(6);
    walker* orc = bot(start, 1, 64, 64);
    pad(start, 200, 64, 3);
    pad(start, 260, 64, 4);
    walker* to_awake = pad(start, 320, 64, 5);
    pad(sleeping_way, 200, 200, 1);
    pad(awake_a, 200, 200, 6);
    pad(awake_b, 200, 200, 1);
    spawn(sleeping_foe, 2, 300, 300);  // someone the orc fights; not of the players', so it sleeps

    walker* s1 = spawn(start, 0, 600, 900);
    walker* s2 = spawn(awake_a, 0, 600, 900);
    walker* s3 = spawn(awake_b, 0, 600, 900);
    tick();
    for (walker* s : {s1, s2, s3})
        ASSERT_TRUE(og::mission::move_now(*s, root(), 600, 900));
    ASSERT_FALSE(og::mission::is_awake(sleeping_foe));
    ASSERT_FALSE(og::mission::is_awake(sleeping_way));

    tick();
    const og::mission::Way* way = orc->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(to_awake->entity_id(), way->pad_id)
        << "not the sleeping level next door, nor the short route through a sleeping level";
    EXPECT_EQ(og::mission::index_of(awake_a), way->next_level);
}

TEST_F(MissionRoutes, a_hero_side_bot_heads_for_a_sleeping_level_with_foes)
{
    GameWorld& sleeping = add_level(2);
    walker* door = pad(root(), 120, 120, 2);
    walker* friend_bot = bot(root(), 0, 200, 200);
    walker* orc = spawn(sleeping, 1, 400, 400);
    pad(sleeping, 300, 300, 1);

    tick();
    ASSERT_FALSE(og::mission::is_awake(sleeping));
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way) << "a bot of the players' side goes after a foe in a sleeping level";
    EXPECT_EQ(door->entity_id(), way->pad_id);
    EXPECT_EQ(1, way->next_level);

    ASSERT_TRUE(tick_until([&] { return in_list(sleeping.oblist, friend_bot); }, 1500))
        << "it walks onto the pad its way names and crosses";
    EXPECT_TRUE(in_list(sleeping.oblist, orc));
}

// The players' side (design 7.1) is the player's team and the colour of every
// live walker a seat drives, in any level of the mission, the same asked from
// any level. A seat's corpse adds nothing, nor does a bot's colour.
// Break: players_colours counting a dead seat's colour.
TEST_F(MissionRoutes, the_players_side_is_the_players_team_and_the_colour_of_every_live_seat)
{
    GameWorld& inner = add_level(2);
    walker* seat = spawn(inner, 3, 200, 200, ACT_CONTROL);
    seat->set_user(1);
    walker* fallen = spawn(root(), 4, 300, 300, ACT_CONTROL);
    fallen->set_user(2);
    fallen->set_dead(1);
    walker* ally = bot(root(), 5, 400, 400);

    const std::bitset<256> colours = og::mission::players_colours(inner);
    EXPECT_TRUE(colours.test(0)) << "the player's team";
    EXPECT_TRUE(colours.test(3)) << "a seat's colour, from an interior level";
    EXPECT_FALSE(colours.test(4)) << "a seat's corpse plays no side";
    EXPECT_FALSE(colours.test(5)) << "a bot's colour is no seat's";
    EXPECT_EQ(2u, colours.count());
    EXPECT_EQ(colours, og::mission::players_colours(root())) << "the same from the entry level";
    EXPECT_TRUE(og::mission::on_players_side(*seat, colours));
    EXPECT_FALSE(og::mission::on_players_side(*ally, colours));
    EXPECT_FALSE(og::mission::on_players_side(*fallen, colours));
}

// A bot of a seat's colour is of the players' side (design 7.1 and 7.2): with
// nobody to fight in its own level it heads for a sleeping level holding a
// foe of its own, crosses into it, and the level wakes for it. Nobody of the
// player's team (0) is in the mission.
// Break: players_colours leaving the seats out (the bot, of team 2, is given
// no way into a sleeping level).
TEST_F(MissionRoutes, a_bot_of_a_seats_colour_heads_for_a_sleeping_level_and_wakes_it)
{
    GameWorld& sleeping = add_level(2);
    walker* seat = spawn(root(), 2, 600, 900, ACT_CONTROL);
    seat->set_user(1);
    walker* door = pad(root(), 120, 120, 2);
    walker* ally = bot(root(), 2, 200, 200);
    spawn(sleeping, 1, 400, 400);
    pad(sleeping, 300, 300, 1);

    tick();
    ASSERT_FALSE(og::mission::is_awake(sleeping));
    const og::mission::Way* way = ally->way();
    ASSERT_NE(nullptr, way) << "a bot of the seat's colour goes after a foe in a sleeping level";
    EXPECT_EQ(door->entity_id(), way->pad_id);
    EXPECT_EQ(1, way->next_level);

    ASSERT_TRUE(tick_until([&] { return in_list(sleeping.oblist, ally); }, 1500))
        << "it walks onto the pad its way names and crosses";
    EXPECT_TRUE(og::mission::is_awake(sleeping)) << "the level wakes for the bot of the seat's colour";
}

// A seated hero a foe's thief charms (Gameplay Fixes off: the classic charm
// takes a hero a player drives) wears the thief's colour while the charm
// runs. The charm does not make the thief's side the players' (design 7.1):
// a sleeping level holding walkers of the thief's colour stays asleep, and a
// bot of that colour with nobody left to fight in its own level gets no way
// into a sleeping level holding a foe of its own (a foe walks through awake
// levels only).
// Break: players_colours counting the colour a charmed seat's walker wears
// (the level of the thief's colour wakes at the end of the first tick, and
// the bot is given the door into the other sleeping level).
TEST_F(MissionRoutes, a_charm_on_a_seated_hero_does_not_make_the_charmers_side_the_players)
{
    root().gameplay_fixes = 0;
    root().new_specials = 0;
    GameWorld& thiefs_colour = add_level(2);
    GameWorld& sleeping = add_level(3);
    walker* hero = spawn(root(), 0, 130, 100, ACT_CONTROL);
    hero->set_user(0);
    walker* thief = spawn(root(), 1, 100, 100, ACT_SIT, Order::Living, FAMILY_THIEF);
    ready_to_charm(*thief);
    walker* red = bot(root(), 1, 600, 900);
    pad(root(), 120, 400, 3);
    spawn(thiefs_colour, 1, 400, 400);
    spawn(sleeping, 3, 400, 400);

    ASSERT_TRUE(thief->special()) << "the thief casts its charm";
    ASSERT_EQ(1, hero->team_num()) << "the staging: the classic charm takes the seated hero";
    ASSERT_EQ(0, hero->real_team_num());
    ASSERT_EQ(0, hero->user()) << "the seat keeps its charmed hero";
    const std::bitset<256> colours = og::mission::players_colours(root());
    EXPECT_TRUE(colours.test(0)) << "the player's team";
    EXPECT_EQ(1u, colours.count()) << "the charmed hero names no colour";

    tick(30);
    ASSERT_EQ(1, hero->team_num()) << "the staging: the charm still runs";
    EXPECT_FALSE(og::mission::is_awake(thiefs_colour))
        << "walkers of the thief's colour do not wake their level";
    EXPECT_EQ(nullptr, red->way()) << "a bot of the thief's colour takes no way into a sleeping level";
    EXPECT_FALSE(og::mission::is_awake(sleeping));
}

// The other way round: a seat that took a foe its own side charmed (the
// classic game hands such a body to a seat whose hero died) drives a walker
// of the seat's colour whose own colour, recorded for the charm, is the
// foe's. That colour is not the players' either: a sleeping level holding
// walkers of the foe's colour stays asleep.
// Break: players_colours counting a charmed seat's walker by the colour the
// charm recorded (the true team a respawn reads): the level wakes at the end
// of the first tick.
TEST_F(MissionRoutes, a_seat_on_a_foe_its_side_charmed_does_not_make_the_foes_side_the_players)
{
    root().gameplay_fixes = 0;
    root().new_specials = 0;
    GameWorld& foes_colour = add_level(2);
    walker* thief = spawn(root(), 0, 100, 100, ACT_SIT, Order::Living, FAMILY_THIEF);
    ready_to_charm(*thief);
    walker* orc = spawn(root(), 1, 130, 100, ACT_SIT, Order::Living, FAMILY_ORC);
    spawn(foes_colour, 1, 400, 400);

    ASSERT_TRUE(thief->special()) << "the thief casts its charm";
    ASSERT_EQ(0, orc->team_num()) << "the staging: the charm takes the orc";
    ASSERT_EQ(1, orc->real_team_num());
    ASSERT_TRUE(sim_claim_control(root(), *orc, 0)) << "the seat takes the charmed orc";
    const std::bitset<256> colours = og::mission::players_colours(root());
    EXPECT_TRUE(colours.test(0)) << "the player's team";
    EXPECT_EQ(1u, colours.count()) << "the charmed orc names no colour";

    tick(30);
    ASSERT_EQ(0, orc->team_num()) << "the staging: the charm still runs";
    ASSERT_EQ(0, orc->user());
    EXPECT_FALSE(og::mission::is_awake(foes_colour))
        << "walkers of the orc's own colour do not wake their level";
}

// A bot on its way to a stair with a long wall between it and the stair, on a
// level of more than 200 bodies, where walk_to_point plans no route: given
// the same way every tick it keeps the memory of its walk, follows the wall
// round and reaches the stair.
// Break: choose_way never giving the memory back (the hand-out's foe search
// resets it every tick, and the bot steps to and fro at the wall).
TEST_F(MissionRoutes, a_bot_on_its_way_gets_round_a_wall_on_a_crowded_level)
{
    wall_row(root(), 12, 6, 34);
    walker* orc = orc_under_a_stair(210, 16);
    ASSERT_GT(root().myobmap->size(), 200u) << "the staging: a crowded collision map";
    GameWorld& below = *og::mission::level_at(root(), 1);

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*orc) == &below; }, 1500))
        << "the orc gets round the wall and takes the stair; it is at " << orc->xpos() << ","
        << orc->ypos();
}

// The same bot starting within 100 px of the stair tile, where walk_to_point
// plans no route either: the wall between it and the stair is the top of a
// pocket of wall (columns 16 to 24, rows 10 to 12) whose one way out is a gap
// at its top right corner, every cell of it within 100 px of the tile. Given
// the same way every tick it keeps the memory of its walk, follows the
// pocket's wall out through the gap and reaches the stair.
// Break: choose_way never giving the memory back (the bot steps to and fro
// under the stair and never leaves the pocket).
TEST_F(MissionRoutes, a_bot_on_its_way_gets_round_a_wall_starting_near_its_stair)
{
    wall_row(root(), 10, 16, 22);
    wall_row(root(), 12, 16, 24);
    for (int row = 9; row <= 12; ++row)
    {
        tile(root(), 16, row, PIX_WALL2);
        tile(root(), 24, row, PIX_WALL2);
    }
    walker* orc = orc_under_a_stair(0, 11);
    GameWorld& below = *og::mission::level_at(root(), 1);
    const int start = std::abs(orc->xpos() - 20 * GRID_SIZE) + std::abs(orc->ypos() - 8 * GRID_SIZE);
    ASSERT_LT(start, 100) << "the staging: within 100 px of the tile";

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*orc) == &below; }, 1500))
        << "the orc gets round the wall and takes the stair; it is at " << orc->xpos() << ","
        << orc->ypos();
}

// On a lone level nothing of the mission's ways touches a walk: the same orc
// behind the same wall on a crowded lone level, sent to the stair's spot by
// a GOTO, has its walk's memory reset by the hand-out every tick and walks
// exactly as it did before missions (positions pinned tick for tick).
// Break: the hand-out giving every walker with no foe its memory back.
TEST_F(MissionRoutes, a_bot_walking_to_a_point_on_a_lone_level_walks_as_before)
{
    tile(root(), 20, 8, PIX_ZSTAIR_DOWN);
    wall_row(root(), 12, 6, 34);
    crowd(root(), 1, 210);
    walker* orc = bot(root(), 1, static_cast<short>(20 * GRID_SIZE), static_cast<short>(16 * GRID_SIZE));
    orc->stats()->force_command(COMMAND_GOTO, 400, 20 * GRID_SIZE, 8 * GRID_SIZE);
    ASSERT_EQ(nullptr, root().mission());

    std::uint64_t trail = 1469598103934665603ull;
    std::vector<std::pair<int, int>> samples;
    for (int t = 1; t <= 200; ++t)
    {
        tick();
        ASSERT_EQ(10000u, orc->stats()->last_distance()) << "the hand-out reset it, tick " << t;
        for (const int v : {static_cast<int>(orc->xpos()), static_cast<int>(orc->ypos())})
            trail = (trail ^ static_cast<std::uint64_t>(static_cast<std::uint16_t>(v))) * 1099511628211ull;
        if (t % 50 == 0)
            samples.emplace_back(orc->xpos(), orc->ypos());
    }
    // It never gets round: it steps to and fro under the wall (row 12 ends at y 208).
    EXPECT_EQ((std::vector<std::pair<int, int>>{{336, 208}, {292, 208}, {344, 208}, {320, 208}}),
              samples);
    EXPECT_EQ(6380338511457042435ull, trail) << "every position of the 200 ticks";
}

TEST_F(MissionRoutes, the_nearest_level_wins_and_a_tie_goes_to_the_lower_index)
{
    GameWorld& far = add_level(2);
    GameWorld& middle = add_level(3);
    GameWorld& near_low = add_level(4);
    GameWorld& near_high = add_level(5);
    spawn(far, 1, 300, 300);
    spawn(near_low, 1, 300, 300);
    spawn(near_high, 1, 300, 300);
    pad(root(), 100, 100, 3);
    pad(root(), 160, 100, 5);
    walker* to_near_low = pad(root(), 220, 100, 4);
    pad(middle, 100, 100, 2);
    walker* friend_bot = bot(root(), 0, 200, 300);

    choose(root(), *friend_bot);
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(to_near_low->entity_id(), way->pad_id)
        << "levels 4 and 5 are one exit away (level 2 two): the lower index wins the tie";
    EXPECT_EQ(og::mission::index_of(near_low), way->next_level);
}

TEST_F(MissionRoutes, an_exit_tie_goes_below_then_above_then_to_the_first_pad)
{
    GameWorld& down = add_level(2);
    GameWorld& up = add_level(3);
    GameWorld& side_a = add_level(4);
    GameWorld& side_b = add_level(5);
    GameWorld& target = add_level(6);
    spawn(target, 1, 300, 300);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    root().above_link = GameWorld::StackLink{3, 0, 0};
    for (GameWorld* level : {&down, &up, &side_a, &side_b})
        pad(*level, 100, 100, 6);
    walker* first_pad = pad(root(), 400, 600, 4);
    pad(root(), 460, 600, 5);
    tile(root(), 13, 10, PIX_ZSTAIR_DOWN);
    tile(root(), 10, 13, PIX_ZSTAIR_DOWN);
    tile(root(), 30, 30, PIX_ZSTAIR_DOWN);
    tile(root(), 5, 5, PIX_ZSTAIR_UP);
    walker* friend_bot = bot(root(), 0, 160, 160);  // tile (10, 10)

    choose(root(), *friend_bot);
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(1, way->next_level) << "every exit starts a route of two: below first";
    EXPECT_EQ(0u, way->pad_id);
    EXPECT_EQ(13, way->tile_x) << "two down stairs three tiles away: the first in row-major order";
    EXPECT_EQ(10, way->tile_y);

    for (const auto& [cx, cy] : {std::pair{13, 10}, std::pair{10, 13}, std::pair{30, 30}})
        tile(root(), cx, cy, PIX_GRASS1);
    root().reach_maps.note_terrain();
    tick();
    way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(2, way->next_level) << "with no down stair, above";
    EXPECT_EQ(5, way->tile_x);
    EXPECT_EQ(5, way->tile_y);

    tile(root(), 5, 5, PIX_GRASS1);
    root().reach_maps.note_terrain();
    tick();
    way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(first_pad->entity_id(), way->pad_id) << "with no stair, the first pad";
    EXPECT_EQ(3, way->next_level);
}

TEST_F(MissionRoutes, a_stair_counts_only_with_a_level_on_its_link_and_is_read_again_when_the_terrain_changes)
{
    GameWorld& below = add_level(2);
    spawn(below, 1, 300, 300);
    tile(root(), 12, 12, PIX_ZSTAIR_DOWN);
    tile(root(), 14, 12, PIX_AIR);
    walker* friend_bot = bot(root(), 0, 64, 64);

    choose(root(), *friend_bot);
    EXPECT_EQ(nullptr, friend_bot->way()) << "no level on the down link: the stair leads nowhere";

    root().below_link = GameWorld::StackLink{2, 0, 0};
    tick();
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(12, way->tile_x) << "the stair, never the air beside it";
    EXPECT_EQ(1, way->next_level);

    walker* intruder = spawn(root(), 1, 600, 900);
    intruder->set_invisibility_left(30000);
    choose(root(), *friend_bot);
    EXPECT_NE(nullptr, friend_bot->way()) << "the census of the tick serves the rest of it";

    intruder->set_dead(1);
    tile(root(), 12, 12, PIX_GRASS1);
    tick();
    EXPECT_NE(nullptr, friend_bot->way()) << "the stair tiles are kept until the terrain changes";
    root().reach_maps.note_terrain();
    tick();
    EXPECT_EQ(nullptr, friend_bot->way()) << "read again: the stair is gone";
}

TEST_F(MissionRoutes, a_hold_post_guard_and_a_sleeping_guard_take_no_way)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* held = spawn(below, 1, 64, 64, ACT_GUARD);
    held->set_guard_hold_post(true);
    walker* sleeper = spawn(below, 1, 100, 64, ACT_GUARD);
    walker* sitter = spawn(below, 1, 140, 64, ACT_SIT);
    walker* held_wanderer = bot(below, 1, 180, 64);
    held_wanderer->set_guard_hold_post(true);
    walker* seated = bot(below, 1, 220, 64);
    seated->set_user(1);
    // A tower wanders and hunts by its act as the hunter does; only its
    // family, which never moves, keeps it from a stair it could never reach
    // (the search order of #571).
    walker* tower = spawn(below, 1, 300, 64, ACT_RANDOM, Order::Living, FAMILY_TOWER1);
    ASSERT_TRUE(tower->stationary()) << "the staging: the tower's family never moves";
    walker* hunter = bot(below, 1, 260, 64);

    for (walker* w : {held, sleeper, sitter, held_wanderer, seated, tower, hunter})
        choose(below, *w);
    EXPECT_EQ(nullptr, held->way()) << "a guard held at its post stays";
    EXPECT_EQ(nullptr, sleeper->way()) << "a guard asleep until it sees a foe stays";
    EXPECT_EQ(nullptr, sitter->way());
    EXPECT_EQ(nullptr, held_wanderer->way()) << "held at its post";
    EXPECT_EQ(nullptr, seated->way()) << "a seat's walker is the player's to move";
    // Break: may_take_way without its stationary test gives the tower a way.
    EXPECT_EQ(nullptr, tower->way()) << "a family that never moves stays";
    EXPECT_NE(nullptr, hunter->way()) << "a bot that hunts goes";
}

TEST_F(MissionRoutes, a_walker_with_a_foe_on_its_level_never_gets_a_way)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* orc = bot(below, 1, 64, 64);
    walker* cloaked = spawn(below, 0, 560, 900);
    cloaked->set_invisibility_left(30000);

    choose(below, *orc);
    EXPECT_EQ(nullptr, orc->way()) << "a foe stands in its level";

    for (int i = 0; i < 40; ++i)
    {
        tick();
        cloaked->set_invisibility_left(30000);
        ASSERT_EQ(nullptr, orc->way()) << "tick " << i << ": the cloak hides the foe from the "
                                          "hand-out, never from the census";
    }
}

TEST_F(MissionRoutes, the_census_counts_a_lone_generator_and_no_dormant_or_hidden_walker)
{
    GameWorld& dormant_only = add_level(2);
    GameWorld& hidden_only = add_level(3);
    GameWorld& tent_only = add_level(4);
    walker* sleeper = spawn(dormant_only, 1, 300, 300);
    {
        MissionLevelScope in_level(dormant_only);
        sleeper->set_dormant(true);
    }
    walker* ghost = spawn(hidden_only, 1, 300, 300);
    {
        MissionLevelScope in_level(hidden_only);
        ghost->set_hidden(true);
    }
    spawn(tent_only, 1, 300, 300, ACT_SIT, Order::Generator, FAMILY_TENT);
    pad(root(), 100, 100, 2);
    pad(root(), 160, 100, 3);
    walker* to_tent = pad(root(), 220, 100, 4);
    walker* friend_bot = bot(root(), 0, 200, 300);

    choose(root(), *friend_bot);
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way) << "an enemy tent alone is someone to fight";
    EXPECT_EQ(to_tent->entity_id(), way->pad_id)
        << "a dormant walker and a hidden one are nobody to fight; the three levels are one exit away "
           "and only the tent's counts";
    EXPECT_EQ(og::mission::index_of(tent_only), way->next_level);
}

TEST_F(MissionRoutes, the_way_is_dropped_when_a_foe_appears)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* orc = bot(below, 1, 64, 64);
    wake(below);
    tick();
    ASSERT_NE(nullptr, orc->way());

    walker* arrival = spawn(below, 0, 300, 300);
    tick();
    EXPECT_EQ(arrival, orc->foe()) << "the hand-out (or the orc's own search) finds it";
    EXPECT_EQ(nullptr, orc->way()) << "a foe ends the way";
}

TEST_F(MissionRoutes, a_way_ends_when_its_walker_arrives_in_another_level)
{
    GameWorld& other = add_level(2);
    spawn(other, 1, 300, 300);
    pad(root(), 120, 120, 2);
    walker* friend_bot = bot(root(), 0, 200, 200);
    choose(root(), *friend_bot);
    ASSERT_NE(nullptr, friend_bot->way());

    ASSERT_TRUE(og::mission::move_now(*friend_bot, other, 100, 100));
    EXPECT_EQ(nullptr, friend_bot->way()) << "the way was chosen in the level it left";
}

TEST_F(MissionRoutes, a_walker_latched_on_the_stair_its_way_starts_from_takes_no_way_until_the_latch_lets_go)
{
    spawn(root(), 0, 64, 64, ACT_CONTROL);
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    // It came down the stair and stands on the paired one, latched on its cell.
    walker* arrived = bot(below, 1, static_cast<short>(12 * GRID_SIZE), static_cast<short>(8 * GRID_SIZE));
    arrived->latch_stair_arrival();
    ASSERT_TRUE(arrived->stair_latched_on(12, 8));
    // Another came down a stair elsewhere and is still latched on that cell.
    walker* other = bot(below, 1, static_cast<short>(5 * GRID_SIZE), static_cast<short>(8 * GRID_SIZE));
    other->latch_stair_arrival();

    choose(below, *arrived);
    EXPECT_EQ(nullptr, arrived->way())
        << "a way up the stair it stands on would park it there: the latch keeps the stair from "
           "taking it";
    choose(below, *other);
    ASSERT_NE(nullptr, other->way()) << "a latch on another cell keeps nobody from this stair";
    EXPECT_EQ(12, other->way()->tile_x);
    EXPECT_EQ(8, other->way()->tile_y);

    {
        MissionLevelScope in_level(below);
        arrived->setxy(static_cast<short>(14 * GRID_SIZE), static_cast<short>(8 * GRID_SIZE));
    }
    choose(below, *arrived);
    EXPECT_EQ(nullptr, arrived->way())
        << "stepped off, but the latch still holds the stair: no way until it lets go";
}

// A foe crosses by a real stair move (the stair tile under it, the move the
// stair asks for, the landing latched on the paired stair) and, once the
// heroes leave the level it came to, its way leads straight back up that
// stair: it steps off, the latch lets go, it is given its way and it crosses.
// Break: keeping the latch while the walker stands off its cell (the orc
// stands beside the stair for good).
TEST_F(MissionRoutes, a_foe_that_came_down_a_stair_goes_back_up_it_when_the_heroes_leave)
{
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    tile(root(), 12, 8, PIX_ZSTAIR_DOWN);
    tile(below, 12, 8, PIX_ZSTAIR_UP);
    walker* hero = spawn(below, 0, 64, 64, ACT_CONTROL);
    walker* orc = bot(root(), 1, 64, 300);

    ASSERT_TRUE(tick_until([&] { return in_list(below.oblist, orc); }, 1500))
        << "the orc walks down the stair toward the hero, now at " << orc->xpos() << ","
        << orc->ypos();
    EXPECT_EQ(std::make_pair(12, 8), centre(*orc)) << "it lands on the paired stair";
    ASSERT_TRUE(orc->stair_latched_on(12, 8)) << "and is latched on it";

    ASSERT_TRUE(og::mission::move_now(*hero, root(), 64, 64));
    bool stepped_off = false;
    bool let_go = false;
    bool had_way_up = false;
    const bool crossed = tick_until(
        [&] {
            if (!in_list(below.oblist, orc))
                return true;
            stepped_off = stepped_off || centre(*orc) != std::make_pair(12, 8);
            let_go = let_go || !orc->stair_latched_on(12, 8);
            const og::mission::Way* way = orc->way();
            had_way_up = had_way_up ||
                         (way != nullptr && way->tile_x == 12 && way->tile_y == 8 && way->next_level == 0);
            return false;
        },
        600);
    EXPECT_TRUE(stepped_off) << "it steps off the stair it stands on";
    EXPECT_TRUE(let_go) << "the latch lets go once it stands off the stair's cell";
    EXPECT_TRUE(had_way_up) << "it is given its way up the stair";
    ASSERT_TRUE(crossed) << "and goes back up within 600 ticks; it stands at " << orc->xpos() << ","
                         << orc->ypos() << " latched " << orc->stair_latched_on(12, 8);
    EXPECT_TRUE(in_list(root().oblist, orc));
    EXPECT_EQ(std::make_pair(12, 8), centre(*orc));
}

// --- Followers (design 7.3) --------------------------------------------------

TEST_F(MissionRoutes, a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again)
{
    GameWorld& other = add_level(2);
    walker* door = pad(root(), 120, 120, 2);
    walker* back = pad(other, 200, 200, 1);
    walker* leader = spawn(root(), 0, 300, 300, ACT_CONTROL);
    walker* follower = bot(root(), 0, 64, 120);
    follower->set_leader(leader);
    ASSERT_EQ(leader, follower->leader());

    ASSERT_TRUE(og::mission::move_now(*leader, other, 400, 400));
    EXPECT_EQ(nullptr, follower->leader());
    ASSERT_EQ(leader->entity_id(), follower->remembered_leader_id());

    tick();
    const og::mission::Way* way = follower->way();
    ASSERT_NE(nullptr, way) << "it walks after the leader it lost";
    EXPECT_EQ(door->entity_id(), way->pad_id);

    ASSERT_TRUE(tick_until([&] { return follower->leader() == leader; }, 1500))
        << "it crosses and takes up its leader again";
    EXPECT_TRUE(in_list(other.oblist, follower));
    EXPECT_EQ(0u, follower->remembered_leader_id());
    EXPECT_EQ(nullptr, follower->way());
    EXPECT_TRUE(follower->exit_latched()) << "it came through a pad onto the pad back";
    (void)back;
}

// A move takes up at once what it brings into one level (design 6.2, 7.3):
// a hero who comes back to the level where a follower and a summoned
// creature of its own stayed is their leader and owner again as it lands, and
// a follower moved to the level its leader stands in follows it as it lands.
// Nothing waits for a turn of the next tick.
// Break: Mission::move not taking up the walkers that remember the mover
// (each link stays remembered by id until that walker's next turn).
TEST_F(MissionRoutes, a_leader_back_in_its_followers_level_is_taken_up_by_them_in_the_move)
{
    GameWorld& other = add_level(2);
    walker* hero = spawn(root(), 0, 300, 300, ACT_CONTROL);
    walker* follower = spawn(root(), 0, 64, 120);  // sitters: they stay where they are
    follower->set_leader(hero);
    walker* summoned = spawn(root(), 0, 64, 400);
    summoned->set_summoned(true);
    summoned->set_owner(hero);
    summoned->set_lifetime(500);
    walker* bystander = spawn(root(), 0, 64, 600);

    ASSERT_TRUE(og::mission::move_now(*hero, other, 400, 400));
    ASSERT_EQ(nullptr, follower->leader());
    ASSERT_EQ(hero->entity_id(), follower->remembered_leader_id());
    ASSERT_EQ(nullptr, summoned->owner());
    ASSERT_EQ(hero->entity_id(), summoned->remembered_owner_id());

    ASSERT_TRUE(og::mission::move_now(*hero, root(), 300, 300));
    EXPECT_EQ(hero, follower->leader()) << "the follower takes its leader up as it lands";
    EXPECT_EQ(0u, follower->remembered_leader_id());
    EXPECT_EQ(hero, summoned->owner()) << "the summoned creature takes its owner up as it lands";
    EXPECT_EQ(0u, summoned->remembered_owner_id());
    EXPECT_EQ(nullptr, bystander->leader()) << "a walker that remembers nobody is left alone";

    // The other way round: the follower is the one that moves.
    ASSERT_TRUE(og::mission::move_now(*hero, other, 400, 400));
    ASSERT_EQ(hero->entity_id(), follower->remembered_leader_id());
    ASSERT_TRUE(og::mission::move_now(*follower, other, 200, 200));
    EXPECT_EQ(hero, follower->leader()) << "a follower that lands by its leader follows it at once";
    EXPECT_EQ(0u, follower->remembered_leader_id());
}

TEST_F(MissionRoutes, a_summoned_creature_follows_its_owner_into_another_level)
{
    GameWorld& other = add_level(2);
    walker* door = pad(root(), 120, 120, 2);
    pad(other, 200, 200, 1);
    walker* owner = spawn(root(), 0, 300, 300, ACT_CONTROL);
    // A summoned creature as the game makes one: owned, with a lifetime.
    walker* summoned = bot(root(), 0, 64, 120);
    summoned->set_summoned(true);
    summoned->set_owner(owner);
    summoned->set_lifetime(3000);
    walker* owned = bot(root(), 0, 64, 400);
    owned->set_owner(owner);

    ASSERT_TRUE(og::mission::move_now(*owner, other, 400, 400));
    ASSERT_EQ(owner->entity_id(), summoned->remembered_owner_id());
    ASSERT_EQ(owner->entity_id(), owned->remembered_owner_id());

    tick();
    const og::mission::Way* way = summoned->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(door->entity_id(), way->pad_id);
    EXPECT_EQ(nullptr, owned->way()) << "only a summoned creature goes after its owner";

    ASSERT_TRUE(tick_until([&] { return summoned->owner() == owner; }, 1500))
        << "it crosses and takes up its owner again, alive: " << summoned->dead();
    EXPECT_FALSE(summoned->dead());
    EXPECT_EQ(0u, summoned->remembered_owner_id());
    EXPECT_TRUE(in_list(root().oblist, owned)) << "the other one stayed";
}

TEST_F(MissionRoutes, a_summoned_creature_left_behind_lives_while_its_owner_lives_elsewhere)
{
    GameWorld& other = add_level(2);
    walker* owner = spawn(root(), 0, 300, 300, ACT_CONTROL);
    walker* summoned = spawn(root(), 0, 64, 120);  // a sitter: it takes no way and stays
    summoned->set_summoned(true);
    summoned->set_owner(owner);
    summoned->set_lifetime(500);

    ASSERT_TRUE(og::mission::move_now(*owner, other, 400, 400));
    ASSERT_EQ(nullptr, summoned->owner());
    ASSERT_EQ(owner->entity_id(), summoned->remembered_owner_id());
    tick(10);
    EXPECT_FALSE(summoned->dead()) << "its owner lives, in another level";
    EXPECT_EQ(490, summoned->lifetime()) << "and its lifetime counts down as before";

    owner->set_dead(1);
    tick(2);
    EXPECT_TRUE(summoned->dead()) << "with its owner dead it dies, as in one level";
}

TEST_F(MissionRoutes, a_tent_troop_that_follows_the_heroes_through_a_pad_lives_on)
{
    spawn(root(), 0, 500, 800, ACT_CONTROL);
    GameWorld& camp = add_level(2);
    walker* tent = spawn(camp, 1, 400, 400, ACT_SIT, Order::Generator, FAMILY_TENT);
    // A tent's troop as the tent makes one: owned by the tent, with a lifetime.
    walker* troop = bot(camp, 1, 300, 300);
    troop->set_owner(tent);
    troop->set_lifetime(900);
    pad(camp, 120, 120, 1);
    pad(root(), 100, 100, 2);
    wake(camp);

    ASSERT_TRUE(tick_until([&] { return in_list(root().oblist, troop); }, 1500))
        << "with nobody to fight in the camp the troop goes after the heroes";
    EXPECT_EQ(nullptr, troop->owner());
    EXPECT_EQ(tent->entity_id(), troop->remembered_owner_id());
    const int lifetime = troop->lifetime();
    tick(20);
    EXPECT_FALSE(troop->dead()) << "its tent stands, in the level it left";
    EXPECT_TRUE(in_list(root().oblist, troop)) << "not a summoned creature: it does not go back";
    EXPECT_EQ(lifetime - 20, troop->lifetime());
}

TEST_F(MissionRoutes, the_memory_is_dropped_when_the_leader_dies_or_leaves_the_mission)
{
    GameWorld& other = add_level(2);
    pad(root(), 120, 120, 2);
    walker* leader = spawn(other, 0, 300, 300, ACT_CONTROL);
    walker* follower = bot(root(), 0, 64, 120);
    walker* lost = bot(root(), 0, 64, 300);
    walker* summoned = bot(root(), 0, 64, 400);
    summoned->set_summoned(true);
    follower->set_remembered_leader_id(leader->entity_id());
    lost->set_remembered_leader_id(999999);
    summoned->set_remembered_owner_id(999998);

    tick();
    ASSERT_NE(nullptr, follower->way()) << "the leader lives in the other level";
    EXPECT_EQ(0u, lost->remembered_leader_id()) << "a leader gone from the mission is forgotten";
    EXPECT_EQ(0u, summoned->remembered_owner_id()) << "an owner gone from the mission is forgotten";

    leader->set_dead(1);
    summoned->set_remembered_owner_id(leader->entity_id());
    tick();
    EXPECT_EQ(0u, follower->remembered_leader_id()) << "a dead leader is forgotten";
    EXPECT_EQ(0u, summoned->remembered_owner_id()) << "a dead owner is forgotten";
    EXPECT_EQ(nullptr, follower->way());
}

TEST_F(MissionRoutes, a_follower_whose_leader_no_route_reaches_keeps_it_and_goes_after_foes)
{
    GameWorld& leaders = add_level(2);  // no exit leads here
    GameWorld& foes = add_level(3);
    walker* leader = spawn(leaders, 0, 300, 300, ACT_CONTROL);
    pad(leaders, 100, 100, 1);  // one way out of it, none in
    walker* to_foes = pad(root(), 120, 120, 3);
    walker* orc = spawn(foes, 1, 300, 300);
    walker* asleep = spawn(root(), 1, 600, 900);  // keeps the mission open, fights nobody
    {
        MissionLevelScope in_level(root());
        asleep->set_dormant(true);
    }
    walker* follower = bot(root(), 0, 200, 200);
    follower->set_remembered_leader_id(leader->entity_id());

    choose(root(), *follower);
    const og::mission::Way* way = follower->way();
    ASSERT_NE(nullptr, way) << "no route reaches its leader: it goes after the foes it can reach";
    EXPECT_EQ(to_foes->entity_id(), way->pad_id);
    EXPECT_EQ(og::mission::index_of(foes), way->next_level);
    EXPECT_EQ(leader->entity_id(), follower->remembered_leader_id()) << "and keeps its leader";

    orc->set_dead(1);
    tick();
    EXPECT_EQ(nullptr, follower->way()) << "nothing it can reach to follow or to fight: no way";
    EXPECT_EQ(leader->entity_id(), follower->remembered_leader_id());
}

TEST_F(MissionRoutes, summoned_defenders_go_after_their_hero_through_a_pad)
{
    GameWorld& other = add_level(2);
    GameWorld& held = add_level(3);
    spawn(held, 1, 300, 300);  // a foe no route reaches keeps the mission open
    pad(root(), 600, 600, 2);
    pad(other, 200, 200, 1);
    walker* hero = seated_hero(root(), 0, 300, 300);
    const std::vector<walker*> defenders{bot(root(), 0, 100, 100), bot(root(), 0, 520, 120),
                                         bot(root(), 0, 120, 520)};

    ASSERT_EQ("SUMMONING DEFENSE!", shift_yell(*hero).notify_text);
    for (walker* d : defenders)
        ASSERT_EQ(ACTION_FOLLOW, d->action());
    ASSERT_TRUE(tick_until(
        [&] {
            return std::all_of(defenders.begin(), defenders.end(),
                               [&](const walker* d) { return d->distance_to_ob(hero) < 80; });
        },
        600))
        << "the defenders gather round their hero";
    // A defender next to its hero lets go of it between two follow steps: wait for a tick that
    // ends with one let go, and take the hero away then.
    ASSERT_TRUE(tick_until(
        [&] {
            return std::any_of(defenders.begin(), defenders.end(),
                               [](const walker* d) { return d->leader() == nullptr; });
        },
        60));
    std::vector<walker*> let_go;
    std::copy_if(defenders.begin(), defenders.end(), std::back_inserter(let_go),
                 [](const walker* d) { return d->leader() == nullptr; });
    ASSERT_TRUE(og::mission::move_now(*hero, other, 400, 400));
    for (const walker* d : let_go)
        ASSERT_EQ(0u, d->remembered_leader_id()) << "it held no leader the move could remember";

    ASSERT_TRUE(tick_until(
        [&] {
            return std::all_of(defenders.begin(), defenders.end(),
                               [&](const walker* d) { return in_list(other.oblist, d); });
        },
        3000))
        << "every defender goes after its hero, the ones that had let go of it too";
    tick();
    for (const walker* d : defenders)
    {
        EXPECT_EQ(ACTION_FOLLOW, d->action());
        EXPECT_EQ(0u, d->remembered_leader_id()) << "the hero is at hand again";
    }
}

TEST_F(MissionRoutes, a_defender_takes_the_hero_of_the_nearest_level_a_route_reaches)
{
    GameWorld& far = add_level(2);
    GameWorld& middle = add_level(3);
    GameWorld& cut_off = add_level(4);
    GameWorld& fallen = add_level(5);
    GameWorld& near_low = add_level(6);
    GameWorld& near_high = add_level(7);
    pad(root(), 100, 100, 3);
    pad(middle, 100, 100, 2);
    pad(root(), 160, 100, 5);
    pad(root(), 220, 100, 6);
    pad(root(), 280, 100, 7);
    walker* far_hero = seated_hero(far, 0, 300, 300);
    seated_hero(cut_off, 1, 300, 300);
    walker* dead_hero = seated_hero(fallen, 2, 300, 300);
    dead_hero->set_dead(1);
    walker* low_hero = seated_hero(near_low, 3, 300, 300);
    walker* high_hero = seated_hero(near_high, 0, 300, 300);
    walker* defender = bot(root(), 0, 200, 300);
    MissionLevelScope in_level(root());

    EXPECT_EQ(low_hero, og::mission::nearest_player(root(), *defender))
        << "one exit away, a dead hero passed over, the lower index of two";
    low_hero->set_user(-1);
    high_hero->set_user(-1);
    EXPECT_EQ(far_hero, og::mission::nearest_player(root(), *defender))
        << "two exits away beats a level no route reaches";
    walker* at_hand = seated_hero(root(), 1, 900, 900);
    EXPECT_EQ(at_hand, og::mission::nearest_player(root(), *defender))
        << "a hero in its own level, however far, comes first";
    (void)middle;
}

TEST_F(MissionRoutes, no_setter_stores_a_pointer_into_another_level)
{
    GameWorld& other = add_level(2);
    walker* here = bot(root(), 0, 64, 64);
    walker* near_foe = spawn(root(), 1, 200, 200);
    walker* near_friend = spawn(root(), 0, 300, 300);
    walker* far = spawn(other, 1, 64, 64);

    here->set_foe(near_foe);
    here->set_foe(far);
    EXPECT_EQ(near_foe, here->foe()) << "a foe in another level is refused";
    EXPECT_EQ(near_foe->entity_id(), here->foe_id());

    here->set_leader(far);
    EXPECT_EQ(nullptr, here->leader()) << "a leader in another level is remembered, not pointed at";
    EXPECT_EQ(0u, here->leader_id());
    EXPECT_EQ(far->entity_id(), here->remembered_leader_id());
    here->set_leader(nullptr);
    EXPECT_EQ(far->entity_id(), here->remembered_leader_id()) << "no leader keeps the memory";
    here->set_leader(near_friend);
    EXPECT_EQ(near_friend, here->leader());
    EXPECT_EQ(0u, here->remembered_leader_id()) << "a leader at hand ends the memory";

    here->set_owner(far);
    EXPECT_EQ(nullptr, here->owner());
    EXPECT_EQ(0u, here->owner_id());
    EXPECT_EQ(far->entity_id(), here->remembered_owner_id());
    here->set_owner(nullptr);
    EXPECT_EQ(far->entity_id(), here->remembered_owner_id());
    here->set_owner(near_friend);
    EXPECT_EQ(near_friend, here->owner());
    EXPECT_EQ(0u, here->remembered_owner_id());

    EXPECT_FALSE(og::mission::in_other_level(*here, *near_foe));
    EXPECT_TRUE(og::mission::in_other_level(*here, *far));
}

TEST_F(MissionRoutes, releasing_men_reaches_every_level_of_the_mission)
{
    GameWorld& other = add_level(2);
    walker* hero = seated_hero(root(), 0, 300, 300);
    walker* stranger = spawn(root(), 0, 400, 300);
    walker* follower = bot(other, 0, 64, 64);   // lost the hero in a move
    walker* unmarked = bot(other, 0, 96, 64);   // on Follow, remembers nobody
    walker* not_mine = bot(other, 0, 128, 64);  // remembers another walker
    walker* enemy = bot(other, 1, 160, 64);     // on Follow, of another team
    follower->set_leader(hero);
    ASSERT_EQ(hero->entity_id(), follower->remembered_leader_id());
    not_mine->set_remembered_leader_id(stranger->entity_id());
    for (walker* w : {follower, unmarked, not_mine, enemy})
        w->set_action(ACTION_FOLLOW);
    hero->set_action(ACTION_FOLLOW);

    ASSERT_EQ("RELEASING MEN!", shift_yell(*hero).notify_text);
    EXPECT_EQ(0u, follower->remembered_leader_id()) << "the hero it lost is forgotten";
    for (const walker* w : {follower, unmarked, not_mine})
        EXPECT_EQ(0, w->action()) << "every teammate, in every level, returns to normal operation";
    EXPECT_EQ(stranger->entity_id(), not_mine->remembered_leader_id())
        << "the memory of another walker stays";
    EXPECT_EQ(ACTION_FOLLOW, enemy->action()) << "another team's walker is not the hero's man";
}

// --- Exit pads (design 6.3) --------------------------------------------------

TEST_F(MissionRoutes, a_hero_on_a_pad_into_the_mission_moves_with_no_prompt_and_lands_latched_on_the_return_pad)
{
    GameWorld& other = add_level(2);
    GameWorld& sleeping = add_level(3);
    spawn(sleeping, 1, 300, 300);  // a foe remains
    walker* door = pad(root(), 120, 120, 2);
    pad(other, 100, 500, 99);  // out of the mission: not the pad back
    walker* back = pad(other, 300, 200, 1);
    pad(other, 400, 400, 1);
    walker* hero = hero_on(root(), *door);
    tick();
    ASSERT_EQ(0, root().level_done) << "a foe lives in the sleeping level";

    probe(root(), *hero);
    EXPECT_TRUE(queued(*hero)) << "the hero's move is queued at once";
    EXPECT_EQ(TransferKind::Pad, mission().transfers().front().kind);
    EXPECT_EQ(0, notifications("Foes remain")) << "no 'Foes remain!' on a pad into the mission";
    EXPECT_EQ(0, exit_prompts()) << "and no prompt";

    tick();
    ASSERT_TRUE(in_list(other.oblist, hero));
    EXPECT_EQ(centred_on(*back), std::make_pair(static_cast<int>(hero->xpos()),
                                                static_cast<int>(hero->ypos())))
        << "it lands on the first pad that leads back";
    EXPECT_TRUE(hero->exit_latched());

    for (int i = 0; i < 5; ++i)
    {
        probe(other, *hero);
        tick();
    }
    EXPECT_TRUE(in_list(other.oblist, hero)) << "moving on the pad does not send it back";
    EXPECT_EQ(0, notifications("Foes remain"));

    {
        MissionLevelScope in_level(other);
        hero->setxy(static_cast<short>(back->xpos() + 100), back->ypos());
    }
    tick();
    EXPECT_FALSE(hero->exit_latched()) << "stepped off";
    {
        MissionLevelScope in_level(other);
        const auto [x, y] = centred_on(*back);
        hero->setxy(static_cast<short>(x), static_cast<short>(y));
    }
    probe(other, *hero);
    EXPECT_TRUE(queued(*hero)) << "stepping on again sends it back";
    tick();
    EXPECT_TRUE(in_list(root().oblist, hero));
    EXPECT_TRUE(hero->exit_latched()) << "latched on the pad it came through";
    EXPECT_EQ(0, exit_prompts());
}

// A pad into the mission tells the display one move: the hero's, a pad's,
// from the entry level to the level the pad leads to, stamped with it.
// Break: the event telling the move's kind as a stair (every move a stair).
TEST_F(MissionRoutes, a_pad_into_the_mission_tells_the_display_one_pad_move)
{
    GameWorld& other = add_level(2);
    GameWorld& sleeping = add_level(3);
    spawn(sleeping, 1, 300, 300);  // a foe remains
    walker* door = pad(root(), 120, 120, 2);
    pad(other, 300, 200, 1);
    walker* hero = hero_on(root(), *door);
    tick();

    probe(root(), *hero);
    ASSERT_TRUE(queued(*hero));
    tw.events.clear();
    tick();
    ASSERT_TRUE(in_list(other.oblist, hero));
    og::test::expect_one_told_move(tw.events, hero->entity_id(), TransferKind::Pad, 0,
                                   og::mission::index_of(other), root().tick_count_);
}

TEST_F(MissionRoutes, a_bot_crosses_a_pad_only_on_its_way)
{
    GameWorld& empty = add_level(2);
    GameWorld& held = add_level(3);
    spawn(held, 1, 300, 300);
    walker* to_empty = pad(root(), 120, 120, 2);
    walker* to_held = pad(root(), 400, 120, 3);
    walker* out = pad(root(), 400, 400, 99);
    walker* friend_bot = bot(root(), 0, 200, 300);
    walker* sitter = spawn(root(), 0, 300, 300);
    tick();
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    ASSERT_EQ(to_held->entity_id(), way->pad_id);

    {
        MissionLevelScope in_level(root());
        EXPECT_TRUE(to_empty->eat_me(friend_bot));
        EXPECT_TRUE(to_empty->eat_me(sitter));
        EXPECT_TRUE(out->eat_me(friend_bot));
    }
    EXPECT_TRUE(mission().transfers().empty())
        << "a pad off its way, a walker with no way, a pad out of the mission: nothing";
    EXPECT_EQ(0, exit_prompts());
    EXPECT_EQ(0, notifications("Foes remain"));

    {
        MissionLevelScope in_level(root());
        EXPECT_TRUE(to_held->eat_me(friend_bot));
    }
    EXPECT_TRUE(queued(*friend_bot)) << "the pad its way names";
    tick();
    EXPECT_TRUE(in_list(held.oblist, friend_bot));
    EXPECT_TRUE(in_list(root().oblist, sitter));
    (void)empty;
}

TEST_F(MissionRoutes, a_bot_latched_on_the_pad_its_way_starts_with_steps_off_first)
{
    GameWorld& held = add_level(2);
    spawn(held, 1, 300, 300);
    walker* door = pad(root(), 120, 120, 2);
    const auto [x, y] = centred_on(*door);
    walker* friend_bot = bot(root(), 0, static_cast<short>(x), static_cast<short>(y));
    friend_bot->latch_exit_contact(door);

    choose(root(), *friend_bot);
    EXPECT_EQ(nullptr, friend_bot->way()) << "still latched on the pad: no way until it steps off";

    {
        MissionLevelScope in_level(root());
        friend_bot->setxy(300, 300);
    }
    tick();
    ASSERT_FALSE(friend_bot->exit_latched());
    const og::mission::Way* way = friend_bot->way();
    ASSERT_NE(nullptr, way);
    EXPECT_EQ(door->entity_id(), way->pad_id);
}

TEST_F(MissionRoutes, a_pad_with_no_pad_back_lands_on_the_arrival_spot_noted_at_load_else_at_the_centre)
{
    GameWorld& marked = add_level(2);
    GameWorld& bare = add_level(3);
    GameWorld& with_back = add_level(4);
    GameWorld& held_open = add_level(5);
    GameWorld& late = add_level(6);
    spawn(held_open, 1, 300, 300);  // a foe keeps the mission going, so its levels are swept
    marker(marked, 1, 40, 40);
    walker* first = marker(marked, 0, 200, 100);
    marker(marked, 0, 300, 300);
    walker* dead_back = pad(with_back, 60, 60, 1);
    walker* live_back = pad(with_back, 200, 300, 1);
    walker* hero = spawn(root(), 0, 64, 64, ACT_CONTROL);
    og::mission::note_arrival_spots(root());  // as the mission's loader does, once every file is in
    marker(late, 0, 100, 100);  // a marker that came after the load sets no arrival spot
    const auto first_spot = centred_on(*first);

    // The team stands on the first marker, which the level consumes and sweeps; a snapshot applied
    // to the level (a replay's start) forgets the swept.
    first->set_dead(1);
    wake(marked);
    tick();
    ASSERT_TRUE(in_list(marked.dead_list, first));
    marked.dead_list.clear();
    dead_back->set_dead(1);

    const auto spot = [](std::pair<std::int16_t, std::int16_t> p) {
        return std::make_pair(static_cast<int>(p.first), static_cast<int>(p.second));
    };
    const auto centre_spot = std::make_pair(20 * GRID_SIZE, 30 * GRID_SIZE);
    EXPECT_EQ(first_spot, spot(og::mission::pad_arrival(root(), marked, *hero)))
        << "the spot the first team-0 start marker had when the mission was loaded";
    EXPECT_EQ(centre_spot, spot(og::mission::pad_arrival(root(), late, *hero)))
        << "nobody noted a spot for this level: its centre";
    EXPECT_EQ(centre_spot, spot(og::mission::pad_arrival(root(), bare, *hero)))
        << "with neither, the level's centre";
    EXPECT_EQ(centred_on(*live_back), spot(og::mission::pad_arrival(root(), with_back, *hero)))
        << "a dead pad leads nowhere";

    walker* door = pad(root(), 120, 120, 3);
    {
        MissionLevelScope in_level(root());
        ASSERT_TRUE(og::mission::pass_door(root(), *door, *hero));
    }
    tick();
    ASSERT_TRUE(in_list(bare.oblist, hero));
    EXPECT_EQ(20 * GRID_SIZE, hero->xpos());
    EXPECT_EQ(30 * GRID_SIZE, hero->ypos());
    EXPECT_FALSE(hero->exit_latched()) << "no pad where it lands";
}

TEST_F(MissionRoutes, a_pad_out_of_the_mission_or_into_its_own_level_carries_nobody)
{
    GameWorld& other = add_level(2);
    spawn(other, 1, 300, 300);  // a foe remains
    walker* out = pad(root(), 120, 120, 99);
    walker* own = pad(root(), 300, 120, 1);  // names the level it stands in
    walker* hero = spawn(root(), 0, 64, 64, ACT_CONTROL);
    root().level_done = 0;
    MissionLevelScope in_level(root());
    EXPECT_FALSE(og::mission::door_leads_in(root(), *out));
    EXPECT_FALSE(og::mission::pass_door(root(), *out, *hero));
    EXPECT_FALSE(og::mission::door_leads_in(root(), *own)) << "a pad into its own level is no door";
    EXPECT_FALSE(og::mission::pass_door(root(), *own, *hero));
    EXPECT_TRUE(mission().transfers().empty());

    EXPECT_TRUE(own->eat_me(hero));
    EXPECT_EQ(1, notifications("Foes remain")) << "it keeps the rules of a pad out of the mission";
    EXPECT_TRUE(mission().transfers().empty());
}

TEST_F(MissionRoutes, a_pad_out_of_the_mission_still_prompts_and_says_foes_remain_for_a_foe_in_a_sleeping_level)
{
    GameWorld& sleeping = add_level(2);
    walker* orc = spawn(sleeping, 1, 300, 300);
    walker* out = pad(root(), 120, 120, 99);
    walker* hero = hero_on(root(), *out);
    tick();
    ASSERT_FALSE(og::mission::is_awake(sleeping));
    ASSERT_EQ(0, root().level_done);

    probe(root(), *hero);
    EXPECT_EQ(1, notifications("Foes remain")) << "the foe in the sleeping level holds it shut";
    EXPECT_EQ(0, exit_prompts());
    EXPECT_TRUE(mission().transfers().empty());

    orc->set_dead(1);
    tick();
    ASSERT_EQ(1, root().level_done);
    hero->set_skip_exit(0);
    {
        MissionLevelScope in_level(root());
        EXPECT_TRUE(out->eat_me(hero));
    }
    EXPECT_EQ(1, exit_prompts()) << "with the last foe gone, the exit prompt";
}

TEST_F(MissionRoutes, the_free_exit_bit_of_the_entry_level_holds_on_a_pad_out_of_the_mission_in_any_level)
{
    GameWorld& member = add_level(2);
    GameWorld& sleeping = add_level(3);
    spawn(sleeping, 1, 300, 300);
    walker* out = pad(member, 120, 120, 99);
    walker* hero = hero_on(member, *out);
    tick(2);
    ASSERT_TRUE(og::mission::is_awake(member));
    ASSERT_EQ(0, root().level_done);

    member.type = static_cast<char>(member.type | GameWorld::TYPE_CAN_EXIT_WHENEVER);
    og::mission::hand_settings(root(), member);  // as after the level's file is loaded
    {
        MissionLevelScope in_level(member);
        EXPECT_TRUE(out->eat_me(hero));
    }
    EXPECT_EQ(1, notifications("Foes remain")) << "the level's own bit gives way to the entry level's";
    EXPECT_EQ(0, exit_prompts());

    root().type = static_cast<char>(root().type | GameWorld::TYPE_CAN_EXIT_WHENEVER);
    og::mission::hand_settings(root(), member);
    hero->set_skip_exit(0);
    {
        MissionLevelScope in_level(member);
        EXPECT_TRUE(out->eat_me(hero));
    }
    EXPECT_EQ(1, exit_prompts()) << "the entry level's free exit holds in every level";
}


// --- What stays behind ---------------------------------------------------------------

// Teleporter pads pair inside their own level (design 6.4). The entry level
// and an interior level each hold two teleporters of channel 3, and each one
// of channel 5. A hero stepping on a teleporter of channel 3 in the interior
// level lands on the other pad of that channel in that level; one stepping
// on the interior level's pad of channel 5, which has no partner there, goes
// nowhere, though the entry level has a pad of channel 5. (A pad's search
// runs on from itself to the end of its level's list and then from the top:
// the hero steps on the interior level's last pad of channel 3, so a search
// that ran on into the entry level's list would find a pad there first.)
// Each step is taken as the game takes it: each hero, centred on its pad,
// walks one step in its own turn of the mission's tick, which runs it in the
// interior level, and the step's probe touches the pad. A third level holds
// a foe and keeps the mission open.
// Break: treasure::find_teleport_target searching the pads of every level of
// the mission, in level order.
TEST_F(MissionRoutes, teleporter_pads_pair_inside_their_own_level)
{
    GameWorld& inner = add_level(2);
    GameWorld& held = add_level(3);
    spawn(held, 1, 300, 300);
    const auto teleporter = [](GameWorld& level, short x, short y, short channel) {
        MissionLevelScope in_level(level);
        walker* t = level.add_fx_ob(Order::Treasure, FAMILY_TELEPORTER);
        EXPECT_NE(nullptr, t);
        t->setxy(x, y);
        t->stats()->set_level(channel);
        return t;
    };
    teleporter(root(), 96, 96, 3);
    teleporter(root(), 480, 640, 3);
    teleporter(root(), 200, 720, 5);
    walker* const partner = teleporter(inner, 320, 320, 3);
    walker* const stepped_on = teleporter(inner, 112, 112, 3);
    walker* const lone = teleporter(inner, 512, 160, 5);

    walker* const traveller = hero_on(inner, *stepped_on);
    walker* const stranded = hero_on(inner, *lone);
    const auto at = [](const walker& w) {
        return std::make_pair(static_cast<int>(w.xpos()), static_cast<int>(w.ypos()));
    };
    const auto stranded_from = at(*stranded);
    tick();
    ASSERT_TRUE(og::mission::is_awake(inner)) << "the heroes woke their level";
    ASSERT_EQ(0, root().level_done) << "a foe lives in the third level";
    EXPECT_EQ(centred_on(*stepped_on), at(*traveller)) << "nobody stepped while the level slept";

    traveller->stats()->add_command(COMMAND_WALK, 1, 1, 0);
    stranded->stats()->add_command(COMMAND_WALK, 1, 1, 0);
    tick();

    EXPECT_EQ(&inner, og::mission::level_of(*traveller));
    const auto [partner_x, partner_y] = centred_on(*partner);
    EXPECT_EQ(partner_y, at(*traveller).second)
        << "the other pad of channel 3 in the hero's own level";
    EXPECT_LT(std::abs(at(*traveller).first - partner_x), GRID_SIZE)
        << "on that pad, a step at most to the right of its centre";
    EXPECT_EQ(partner, stepped_on->leader()) << "the pad remembers its partner";

    EXPECT_EQ(&inner, og::mission::level_of(*stranded));
    EXPECT_EQ(stranded_from.second, at(*stranded).second)
        << "no partner of channel 5 in its level: the hero goes nowhere";
    EXPECT_LT(std::abs(at(*stranded).first - stranded_from.first), GRID_SIZE)
        << "it took its step and no more";
    EXPECT_EQ(nullptr, lone->leader());
    EXPECT_EQ(20, stranded->skip_exit()) << "the pad took the step";
}

}  // namespace
