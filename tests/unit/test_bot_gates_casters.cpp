/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The bot gates of the cleric, the druid and the thief: each special a bot can roll, asked
// whether it pays off, with the Gameplay Fixes setting off (the classic
// answer) and on. The cases use the GameplayFixesBots fixture
// (bot_gate_fixture.h), shared with test_gameplay_fixes_bots.cpp.
//
// Distances are the engine's: Manhattan between top-left corners
// (walker::distance_to_ob), the finders inclusive. Every body whose gap to
// another is read is given the 16 by 16 size of a common fighter.

#include <gtest/gtest.h>

#include "bot_gate_fixture.h"

#include <openglad/core/constants.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/living.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using og::test::bot_gates::GameplayFixesBots;

namespace {

int mine_family()
{
    return og::families::resolve_family_string_id(Order::FX, "core:mine");
}

// A bloodstain (the corpse every raise and RESURRECT reads) of `team` with
// its top-left at (x, y).
walker* stain(GameWorld& w, unsigned char team, short x, short y)
{
    walker* s = w.add_fx_ob(Order::Treasure, FAMILY_STAIN);
    if (s == nullptr)
        return nullptr;
    s->set_team_num(team);
    s->setxy(x, y);
    s->set_sizex(16);
    s->set_sizey(16);
    return s;
}

// A live effect of `family` owned by `owner`.
walker* owned_fx(GameWorld& w, int family, walker* owner, short x, short y)
{
    walker* fx = w.add_ob(Order::FX, family);
    if (fx == nullptr)
        return nullptr;
    fx->setxy(x, y);
    fx->set_owner(owner);
    return fx;
}

int count_live(GameWorld& w, Order order, int family)
{
    int n = 0;
    for (auto& ob : w.oblist)
        if (ob && ob->query_order() == order && ob->family() == family &&
            !ob->dead())
            ++n;
    return n;
}

// A pocket of grass one tile high (row 12, y 192..207) between wall rows 11
// and 13, closed on the east by column 15 (columns 13..15 walled above and
// below), open to the west. A 16 by 16 cleric at (210, 192) in its mouth
// leaves 14 px (x 226..239) between itself and the wall: room for no
// skeleton (15 wide) and no soldier (16), at the corner or nudged 16 px.
void wall_pocket(GameWorld& w)
{
    const auto wall = [&w](int col, int row) {
        w.grid.data[static_cast<std::size_t>(col + w.grid.w * row)] = PIX_H_WALL1;
    };
    for (const int col : {13, 14, 15}) {
        wall(col, 11);
        wall(col, 13);
    }
    wall(15, 12);
}

}  // namespace

// ---------------------------------------------------------------------------
// The cleric
// ---------------------------------------------------------------------------

// Row 25. HEAL wants an ally within 60 px below its full health. The
// classic gate heals whenever any friend stands within 60 px.
//
// RED (the classic slot-1 branch on both values): gate(cleric, 1, 1) is true
// with the healthy ally ("a healthy ally: nothing to heal").
TEST_F(GameplayFixesBots, cleric_heal_wants_a_hurt_ally_within_60)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 100.0f), 16, 16);
    living* ally = body(add(FAMILY_SOLDIER, 1, 232, 200, 1), 16, 16);
    ASSERT_TRUE(cleric && ally);

    cleric->set_shifter_down(1);
    EXPECT_TRUE(gate(cleric, 1, 0)) << "the classic answer: a friend in reach";
    EXPECT_EQ(0, cleric->shifter_down()) << "the classic HEAL";

    EXPECT_FALSE(gate(cleric, 1, 1)) << "a healthy ally: nothing to heal (and no foe for the mace)";

    ally->stats()->set_hitpoints(399.0f);
    cleric->set_shifter_down(1);
    EXPECT_TRUE(gate(cleric, 1, 1)) << "399 of 400: HEAL";
    EXPECT_EQ(0, cleric->shifter_down()) << "HEAL is Shift 0";

    ally->setxy(260, 200);  // 60 px: the edge is in
    EXPECT_TRUE(gate(cleric, 1, 1)) << "60 px";
    ally->setxy(261, 200);  // 61 px
    EXPECT_FALSE(gate(cleric, 1, 1)) << "61 px: out of the heal's reach";
}

// Row 26. MYSTIC MACE wants a living foe within 48 px (the mace orbits on a
// 24 px circle), no mace of this cleric out, the pool at least half full and
// a hero's 50 INT. The classic gate maces whenever no friend is in reach and
// the pool is half full.
//
// RED (the classic slot-1 branch): gate(cleric, 1, 1) is true with nobody on
// the map ("alone: the mace has nobody to strike").
TEST_F(GameplayFixesBots, cleric_mace_wants_a_foe_at_its_orbit_and_no_mace_out)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 50.0f), 16, 16);
    ASSERT_NE(nullptr, cleric);

    cleric->set_shifter_down(0);
    EXPECT_TRUE(gate(cleric, 1, 0)) << "the classic answer: half the pool, nobody near";
    EXPECT_EQ(1, cleric->shifter_down()) << "the classic mace at nobody";
    EXPECT_FALSE(gate(cleric, 1, 1)) << "alone: the mace has nobody to strike";

    living* foe = body(add(FAMILY_SOLDIER, 0, 240, 200, 1), 16, 16);  // 40 px
    ASSERT_NE(nullptr, foe);
    cleric->set_shifter_down(0);
    EXPECT_TRUE(gate(cleric, 1, 1)) << "a foe at 40 px";
    EXPECT_EQ(1, cleric->shifter_down()) << "the mace is Shift 1";
    foe->setxy(248, 200);
    EXPECT_TRUE(gate(cleric, 1, 1)) << "48 px: the edge is in";
    foe->setxy(249, 200);
    EXPECT_FALSE(gate(cleric, 1, 1)) << "49 px: outside the orbit";
    foe->setxy(240, 200);

    walker* mace = owned_fx(world(), FAMILY_MAGIC_SHIELD, cleric, 200, 224);
    ASSERT_NE(nullptr, mace);
    EXPECT_FALSE(gate(cleric, 1, 1)) << "a mace of this cleric is out";
    mace->set_dead(1);
    // A living cleric (living family 5, the mace's number) the cleric owns is
    // not a mace.
    living* summoned = body(add(FAMILY_CLERIC, 1, 300, 300, 1), 16, 16);
    ASSERT_NE(nullptr, summoned);
    summoned->set_owner(cleric);
    EXPECT_TRUE(gate(cleric, 1, 1)) << "a living cleric of its own is no mace";

    cleric->stats()->set_magicpoints(24.0f);
    EXPECT_FALSE(gate(cleric, 1, 1)) << "24 of 50: under half the pool";
    EXPECT_FALSE(gate(cleric, 1, 0)) << "the classic answer: under half the pool";
    cleric->stats()->set_magicpoints(50.0f);

    cleric->set_owned_myguy(std::make_unique<guy>(FAMILY_CLERIC));
    cleric->myguy->intelligence = 49;
    EXPECT_FALSE(gate(cleric, 1, 1)) << "a hero without the 50 INT the mace asks";
    cleric->myguy->intelligence = 50;
    EXPECT_TRUE(gate(cleric, 1, 1)) << "a hero with 50 INT";
}

// The shove hook casts slot 1 with whatever Shift the last coin left: with
// the setting on a shoved cleric writes Shift 0 first and heals (a shove is
// an ally at its side).
//
// RED (the classic hook): with the setting on the coin's Shift 1 summons a
// mace and the hurt ally is not healed.
TEST_F(GameplayFixesBots, cleric_shoved_heals_with_the_setting_on)
{
    for (const short fixes : {short{0}, short{1}}) {
        fresh_world();
        world().gameplay_fixes = fixes;
        living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 100.0f), 16, 16);
        living* ally = body(add(FAMILY_SOLDIER, 1, 232, 200, 1), 16, 16);
        ASSERT_TRUE(cleric && ally);
        ally->stats()->set_hitpoints(200.0f);
        cleric->set_shifter_down(1);
        og::test::on_shoved(*get_family_descriptor(FAMILY_CLERIC), cleric);
        const int maces = count_live(world(), Order::FX, FAMILY_MAGIC_SHIELD);
        if (fixes == 0) {
            EXPECT_EQ(1, maces) << "the classic hook maces on the coin's Shift";
            EXPECT_FLOAT_EQ(200.0f, ally->stats()->hitpoints());
        } else {
            EXPECT_EQ(0, maces) << "a shoved cleric never maces";
            EXPECT_GT(ally->stats()->hitpoints(), 200.0f) << "it heals";
            EXPECT_EQ(0, cleric->shifter_down());
        }
    }
}

// Row 27. RAISE UNDEAD wants the stain find_nearest_blood returns within
// 60 px and a living foe within 130 px. The classic slot-2 gate is yes.
//
// RED (the classic answer on both values): gate(cleric, 2, 1) is true with
// no foe ("a corpse and nobody to fight").
TEST_F(GameplayFixesBots, cleric_raise_undead_wants_a_corpse_and_a_foe)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 100.0f), 16, 16);
    walker* blood = stain(world(), 2, 210, 200);
    ASSERT_TRUE(cleric && blood);

    EXPECT_TRUE(gate(cleric, 2, 0)) << "the classic answer";
    EXPECT_FALSE(gate(cleric, 2, 1)) << "a corpse and nobody to fight";

    living* foe = body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16);  // 100 px
    ASSERT_NE(nullptr, foe);
    cleric->set_shifter_down(1);
    EXPECT_TRUE(gate(cleric, 2, 1)) << "a corpse 10 px off and a foe at 100";
    EXPECT_EQ(0, cleric->shifter_down()) << "the raise, nothing undead to turn";
    foe->setxy(330, 200);
    EXPECT_TRUE(gate(cleric, 2, 1)) << "130 px: the edge is in";
    foe->setxy(331, 200);
    EXPECT_FALSE(gate(cleric, 2, 1)) << "131 px: nobody to fight";
    foe->setxy(300, 200);

    blood->setxy(260, 200);  // beyond what find_nearest_blood answers
    EXPECT_FALSE(gate(cleric, 2, 1)) << "no corpse the raise can find";
    EXPECT_TRUE(gate(cleric, 2, 0)) << "the classic answer";
}

// Row 29. RAISE GHOST: the same rule at RAISE GHOST's 30 px.
//
// RED (the classic answer): gate(cleric, 3, 1) is true with no foe.
TEST_F(GameplayFixesBots, cleric_raise_ghost_wants_a_corpse_within_30_and_a_foe)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 100.0f), 16, 16);
    walker* blood = stain(world(), 2, 210, 200);
    ASSERT_TRUE(cleric && blood);

    EXPECT_TRUE(gate(cleric, 3, 0)) << "the classic answer";
    EXPECT_FALSE(gate(cleric, 3, 1)) << "a corpse and nobody to fight";

    living* foe = body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16);
    ASSERT_NE(nullptr, foe);
    EXPECT_TRUE(gate(cleric, 3, 1)) << "a corpse 10 px off and a foe at 100";
    EXPECT_EQ(0, cleric->shifter_down());

    blood->setxy(200, 230);  // 30 px: not under the 30
    EXPECT_FALSE(gate(cleric, 3, 1)) << "a corpse 30 px off";
    blood->setxy(200, 220);  // 20 px
    EXPECT_TRUE(gate(cleric, 3, 1)) << "a corpse 20 px off";
}

// Row 30. RESURRECT wants a friendly stain within 30 px (a foe's stain is
// RAISE GHOST's job at 50). The classic slot-4 gate is yes.
//
// RED (the classic answer): gate(cleric, 4, 1) is true with the hostile
// stain.
TEST_F(GameplayFixesBots, cleric_resurrect_wants_a_friendly_corpse_within_30)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 10, 600.0f), 16, 16);
    walker* blood = stain(world(), 1, 210, 200);
    ASSERT_TRUE(cleric && blood);

    EXPECT_TRUE(gate(cleric, 4, 1)) << "a stain of the cleric's team 10 px off";
    blood->set_team_num(0);
    EXPECT_TRUE(gate(cleric, 4, 0)) << "the classic answer";
    EXPECT_FALSE(gate(cleric, 4, 1)) << "a hostile stain";
    blood->set_team_num(1);
    blood->setxy(231, 200);  // 31 px
    EXPECT_FALSE(gate(cleric, 4, 1)) << "the friendly stain 31 px off";
    EXPECT_TRUE(gate(cleric, 4, 0)) << "the classic answer";
}

// RAISE UNDEAD with the setting on asks the cast's own question
// (corpses.raise_spot, the stain the cast would raise and room for the
// skeleton within 16 px of it), not only "is there a stain": a foe's stain
// boxed into the wall pocket beside the cleric (226, 192), 16 px off, is
// found by the finder, but no skeleton fits there, so the cast would refuse
// CORPSE IS BLOCKED and the gate says no. The same stain on the open side of
// the cleric (194, 192): yes. The classic gate is yes throughout.
//
// RED today: the gate asked G.corpse_near and said yes on the boxed stain.
TEST_F(GameplayFixesBots, cleric_raise_undead_wants_a_corpse_it_can_raise)
{
    wall_pocket(world());
    living* cleric = body(add(FAMILY_CLERIC, 1, 210, 192, 4, 100.0f), 16, 16);
    living* foe = body(add(FAMILY_SOLDIER, 0, 310, 192, 1), 16, 16);  // 100 px
    walker* blood = stain(world(), 2, 226, 192);
    ASSERT_TRUE(cleric && foe && blood);
    ASSERT_EQ(blood, world().find_nearest_blood(cleric));

    EXPECT_TRUE(gate(cleric, 2, 0)) << "the classic answer";
    EXPECT_FALSE(gate(cleric, 2, 1)) << "no room for the skeleton: the cast would refuse";
    EXPECT_EQ(0, cleric->shifter_down()) << "the raise, nothing undead to turn";

    blood->setxy(194, 192);
    EXPECT_TRUE(gate(cleric, 2, 1)) << "the same stain on the open side";
    EXPECT_TRUE(gate(cleric, 2, 0)) << "the classic answer";
}

// RESURRECT's twin: a friendly stain (a soldier's, 16 by 16) in the pocket
// is one the cast would refuse, so the gate says no; on the open side, yes.
//
// RED today: the gate asked G.corpse_near and said yes on the boxed stain.
TEST_F(GameplayFixesBots, cleric_resurrect_wants_a_friendly_corpse_it_can_raise)
{
    wall_pocket(world());
    living* cleric = body(add(FAMILY_CLERIC, 1, 210, 192, 10, 600.0f), 16, 16);
    walker* blood = stain(world(), 1, 226, 192);
    ASSERT_TRUE(cleric && blood);
    blood->stats()->set_old_family(FAMILY_SOLDIER);

    EXPECT_TRUE(gate(cleric, 4, 0)) << "the classic answer";
    EXPECT_FALSE(gate(cleric, 4, 1)) << "no room for the soldier: the cast would refuse";

    blood->setxy(194, 192);
    EXPECT_TRUE(gate(cleric, 4, 1)) << "the same stain on the open side";
}

// The raise gates walk every stain the finder would answer and probe up to
// 129 spots for each body, and none of it touches the world: three stains
// (two boxed into the pocket, nearest first, then one in the open with a
// drumstick on it) asked by RAISE UNDEAD, RAISE GHOST and RESURRECT with the
// setting on leave the world's stream, the three lists, the next entity id
// and the drumstick where they were. The answers show the walk reached the
// third stain: RAISE UNDEAD's only raisable corpse is the open one.
//
// RED (planted in corpses.lua: the spot also asked of og.query_passable on
// the stain, the classic probe): the open stain's box eats the drumstick
// (one draw) and the stream moves.
TEST_F(GameplayFixesBots, raise_spot_draws_nothing)
{
    wall_pocket(world());
    living* cleric = body(add(FAMILY_CLERIC, 1, 210, 192, 4, 600.0f), 16, 16);
    living* foe = body(add(FAMILY_SOLDIER, 0, 310, 192, 1), 16, 16);
    walker* a = stain(world(), 2, 224, 192);  // squared centre distance 196
    walker* b = stain(world(), 2, 226, 192);  // 256
    walker* c = stain(world(), 2, 193, 192);  // 289
    walker* drumstick = world().add_ob(Order::Treasure, FAMILY_DRUMSTICK);
    ASSERT_TRUE(cleric && foe && a && b && c && drumstick);
    drumstick->setxy(195, 194);
    drumstick->stats()->set_level(1);
    c->stats()->set_max_hitpoints(100.0f);
    c->stats()->set_hitpoints(0.0f);  // as a death leaves it: a drumstick would heal it
    ASSERT_EQ(a, world().find_nearest_blood(cleric));

    struct Ask {
        int slot;
        bool answer;
    };
    // RAISE UNDEAD: only the open stain has room. RAISE GHOST: the ethereal
    // ghost fits beside the nearest. RESURRECT: a foe's stain, no.
    const Ask asks[] = {{2, true}, {3, true}, {4, false}};
    for (const Ask& ask : asks) {
        SCOPED_TRACE(testing::Message() << "slot " << ask.slot);
        walker* before = world().add_fx_ob(Order::Treasure, FAMILY_STAIN);
        ASSERT_NE(nullptr, before);
        before->set_dead(1);  // a marker: never a corpse the gate reads
        const std::uint32_t rng = world().rng_.state_;
        const std::size_t obs = world().oblist.size();
        const std::size_t fxs = world().fxlist.size();
        const std::size_t weaps = world().weaplist.size();

        EXPECT_EQ(ask.answer, gate(cleric, ask.slot, 1));

        EXPECT_EQ(rng, world().rng_.state_);
        EXPECT_EQ(obs, world().oblist.size());
        EXPECT_EQ(fxs, world().fxlist.size());
        EXPECT_EQ(weaps, world().weaplist.size());
        walker* after = world().add_fx_ob(Order::Treasure, FAMILY_STAIN);
        ASSERT_NE(nullptr, after);
        after->set_dead(1);
        EXPECT_EQ(before->entity_id() + 1, after->entity_id())
            << "no entity was made in between";
        EXPECT_EQ(0, a->dead());
        EXPECT_EQ(0, b->dead());
        EXPECT_EQ(0, c->dead());
        EXPECT_EQ(0, drumstick->dead()) << "nothing eaten";
    }
}

// The cleric's busy casts (Gameplay Fixes W): MYSTIC MACE refuses SPECIAL
// BUSY while busy > 0, so with the setting on its gate says no while busy;
// the classic gate maces on the coin (no friend in reach, the pool half
// full) whatever busy says.
//
// RED today: with the setting on and busy 3 the gate maces.
TEST_F(GameplayFixesBots, cleric_mace_waits_while_busy_with_the_setting_on)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 50.0f), 16, 16);
    living* foe = body(add(FAMILY_SOLDIER, 0, 240, 200, 1), 16, 16);  // 40 px
    ASSERT_TRUE(cleric && foe);

    cleric->set_shifter_down(0);
    EXPECT_TRUE(gate(cleric, 1, 1)) << "not busy: a foe in the orbit";
    EXPECT_EQ(1, cleric->shifter_down()) << "the mace is Shift 1";

    cleric->set_busy(3.0f);
    EXPECT_FALSE(gate(cleric, 1, 1)) << "busy 3: the cast would refuse SPECIAL BUSY";
    cleric->set_shifter_down(0);
    EXPECT_TRUE(gate(cleric, 1, 0)) << "the classic answer";
    EXPECT_EQ(1, cleric->shifter_down()) << "the classic mace";
}

// TURN UNDEAD (the Shift of RAISE UNDEAD and RAISE GHOST) refuses SPECIAL
// BUSY while busy > 0, so with the setting on a busy cleric does not pick it:
// with a skeleton 50 px off (inside the fixed 60 px reach) and no corpse, the
// gate turns when idle and says no when busy (the raise has no corpse). The
// classic gate is yes, its Shift the coin's.
//
// RED today: with the setting on and busy 3 the gate turns.
TEST_F(GameplayFixesBots, cleric_turn_undead_waits_while_busy_with_the_setting_on)
{
    living* cleric = body(add(FAMILY_CLERIC, 1, 200, 200, 4, 100.0f), 16, 16);
    living* skeleton = body(add(FAMILY_SKELETON, 0, 250, 200, 1), 16, 16);
    ASSERT_TRUE(cleric && skeleton);

    for (const int slot : {2, 3}) {
        SCOPED_TRACE(testing::Message() << "slot " << slot);
        cleric->set_busy(0.0f);
        cleric->set_shifter_down(0);
        EXPECT_TRUE(gate(cleric, slot, 1)) << "not busy: an undead in reach";
        EXPECT_EQ(1, cleric->shifter_down()) << "TURN UNDEAD";

        cleric->set_busy(3.0f);
        EXPECT_FALSE(gate(cleric, slot, 1)) << "busy 3: no turn, and no corpse to raise";
        EXPECT_EQ(0, cleric->shifter_down());
        cleric->set_shifter_down(1);
        EXPECT_TRUE(gate(cleric, slot, 0)) << "the classic answer";
        EXPECT_EQ(1, cleric->shifter_down()) << "the classic gate keeps the coin";
    }
}

// ---------------------------------------------------------------------------
// The thief
// ---------------------------------------------------------------------------

// Row 31. DROP BOMB wants a living foe inside the bomb's blast around the
// thief (19 px at level 1, 31 at level 4: 15 + 4 per level, #483) and no
// ally in it. The classic gate bombs a foe within 35 px or 130 px and more
// away.
//
// RED (the classic gate): gate(thief, 1, 1) is true with the foe 20 px and
// 140 px away, and with the ally in the blast.
TEST_F(GameplayFixesBots, thief_bomb_wants_a_foe_inside_its_blast_and_no_ally)
{
    living* thief = body(add(FAMILY_THIEF, 1, 200, 200, 1, 100.0f), 16, 16);
    living* foe = body(add(FAMILY_SOLDIER, 0, 218, 200, 1), 16, 16);  // 18 px
    ASSERT_TRUE(thief && foe);
    thief->set_foe(foe);

    EXPECT_TRUE(gate(thief, 1, 0)) << "the classic answer: within 35 px";
    thief->set_shifter_down(1);
    EXPECT_TRUE(gate(thief, 1, 1)) << "a foe 18 px off: inside the 19 px blast";
    EXPECT_EQ(0, thief->shifter_down()) << "the bomb is Shift 0";

    foe->setxy(219, 200);
    EXPECT_TRUE(gate(thief, 1, 1)) << "19 px: the edge is in";
    foe->setxy(220, 200);
    EXPECT_TRUE(gate(thief, 1, 0)) << "the classic answer: within 35 px";
    EXPECT_FALSE(gate(thief, 1, 1)) << "20 px: outside the level-1 blast";

    thief->stats()->set_level(4);
    foe->setxy(231, 200);
    EXPECT_TRUE(gate(thief, 1, 1)) << "level 4, 31 px: the edge of the 31 px blast is in";
    foe->setxy(232, 200);
    EXPECT_FALSE(gate(thief, 1, 1)) << "level 4, 32 px: outside the blast";
    thief->stats()->set_level(1);

    foe->setxy(340, 200);  // 140 px
    EXPECT_TRUE(gate(thief, 1, 0)) << "the classic answer: 130 px or more";
    EXPECT_FALSE(gate(thief, 1, 1)) << "140 px: the bomb reaches nobody";

    foe->setxy(218, 200);
    living* ally = body(add(FAMILY_ORC, 1, 190, 200, 1), 16, 16);  // 10 px the other side
    ASSERT_NE(nullptr, ally);
    EXPECT_TRUE(gate(thief, 1, 0)) << "the classic answer";
    EXPECT_FALSE(gate(thief, 1, 1)) << "an ally inside the blast";
}

// Row 32. MINE (New Specials): a level-2 thief with 94 MP lays a mine where
// a foe will walk: a foe past the 23 px blast, within 130 px, hunting the
// thief; fewer than three mines down, no ally in the blast and the 70 in
// hand. Never the coin.
//
// RED (the coin): with New Specials on the gate leaves the coin's Shift 0
// for the hunter at 80 px, and answers false (the classic window).
TEST_F(GameplayFixesBots, thief_mine_waits_for_a_hunter_past_the_blast)
{
    living* thief = body(add(FAMILY_THIEF, 1, 200, 200, 2, 94.0f), 16, 16);
    living* hunter = body(add(FAMILY_SOLDIER, 0, 280, 200, 1), 16, 16);  // 80 px
    ASSERT_TRUE(thief && hunter);
    thief->set_foe(hunter);
    hunter->set_foe(thief);

    world().gameplay_fixes = 0;
    EXPECT_FALSE(kit_gate(thief, 1, 0)) << "the classic answer: a foe at 80 px is refused";

    world().gameplay_fixes = 1;
    for (const short coin : {short{0}, short{1}}) {
        thief->set_shifter_down(coin);
        EXPECT_TRUE(kit_gate(thief, 1)) << "a hunter at 80 px, coin " << coin;
        EXPECT_EQ(1, thief->shifter_down()) << "MINE, whatever the coin said";
    }
    world().gameplay_fixes = 0;
    thief->set_shifter_down(0);
    EXPECT_TRUE(kit_gate(thief, 1)) << "the MINE rule is New Specials', the setting off";
    EXPECT_EQ(1, thief->shifter_down());
    world().gameplay_fixes = 1;

    hunter->set_foe(nullptr);
    thief->set_shifter_down(1);
    EXPECT_FALSE(kit_gate(thief, 1)) << "nobody hunting the thief, and the bomb reaches nobody";
    EXPECT_EQ(0, thief->shifter_down());
    hunter->set_foe(thief);

    hunter->setxy(220, 200);  // 20 px: inside the blast
    EXPECT_TRUE(kit_gate(thief, 1)) << "the hunter inside the blast: the bomb";
    EXPECT_EQ(0, thief->shifter_down());
    hunter->setxy(280, 200);

    for (int i = 0; i < 3; ++i)
        ASSERT_NE(nullptr, owned_fx(world(), mine_family(), thief,
                                    static_cast<short>(400 + 20 * i), 400));
    EXPECT_FALSE(kit_gate(thief, 1)) << "three mines down";
    EXPECT_EQ(0, thief->shifter_down());
    for (auto& ob : world().oblist)
        if (ob && ob->query_order() == Order::FX && ob->family() == mine_family())
            ob->set_dead(1);
    EXPECT_TRUE(kit_gate(thief, 1)) << "the mines are spent";
    EXPECT_EQ(1, thief->shifter_down());

    thief->stats()->set_magicpoints(60.0f);
    EXPECT_FALSE(kit_gate(thief, 1)) << "60 MP: the mine's 70 not in hand";
    EXPECT_EQ(0, thief->shifter_down());
    thief->stats()->set_magicpoints(94.0f);

    ASSERT_NE(nullptr, body(add(FAMILY_ORC, 1, 210, 200, 1), 16, 16));
    EXPECT_FALSE(kit_gate(thief, 1)) << "an ally beside the thief";
    EXPECT_EQ(0, thief->shifter_down());
}

// Row 33. CLOAK wants a living foe within 130 px hunting the thief and no
// invisibility left. The classic slot-2 gate is yes.
//
// RED (the classic answer): gate(thief, 2, 1) is true while cloaked.
TEST_F(GameplayFixesBots, thief_cloak_wants_a_hunter_and_no_cloak_left)
{
    living* thief = body(add(FAMILY_THIEF, 1, 200, 200, 7, 200.0f), 16, 16);
    living* hunter = body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16);  // 100 px
    ASSERT_TRUE(thief && hunter);
    hunter->set_foe(thief);

    EXPECT_TRUE(gate(thief, 2, 0)) << "the classic answer";
    EXPECT_TRUE(gate(thief, 2, 1)) << "a hunter at 100 px";

    thief->set_invisibility_left(5);
    EXPECT_FALSE(gate(thief, 2, 1)) << "still cloaked";
    EXPECT_TRUE(gate(thief, 2, 0)) << "the classic answer";
    thief->set_invisibility_left(0);

    living* other = body(add(FAMILY_ORC, 1, 400, 400, 1), 16, 16);
    ASSERT_NE(nullptr, other);
    hunter->set_foe(other);
    EXPECT_FALSE(gate(thief, 2, 1)) << "the soldier hunts someone else";
    hunter->set_foe(thief);
    hunter->setxy(331, 200);  // 131 px
    EXPECT_FALSE(gate(thief, 2, 1)) << "the hunter 131 px off";
    hunter->setxy(330, 200);
    EXPECT_TRUE(gate(thief, 2, 1)) << "130 px: the edge is in";

    hunter->set_dead(1);
    EXPECT_FALSE(gate(thief, 2, 1)) << "alone";
    EXPECT_TRUE(gate(thief, 2, 0)) << "the classic answer alone";
}

// Row 34. TAUNT wants a living foe and an ally other than the thief inside
// the taunt's reach (108 px at level 7). The classic gate asks for a foe in
// reach.
//
// RED (the classic gate): gate(thief, 3, 1) is true with no ally.
TEST_F(GameplayFixesBots, thief_taunt_wants_a_foe_and_an_ally_in_reach)
{
    living* thief = body(add(FAMILY_THIEF, 1, 200, 200, 7, 200.0f), 16, 16);
    living* foe = body(add(FAMILY_SOLDIER, 0, 260, 200, 1), 16, 16);  // 60 px
    living* ally = body(add(FAMILY_ORC, 1, 110, 200, 1), 16, 16);     // 90 px
    ASSERT_TRUE(thief && foe && ally);

    thief->set_shifter_down(1);
    EXPECT_TRUE(gate(thief, 3, 1)) << "a foe at 60 px, an ally at 90";
    EXPECT_EQ(0, thief->shifter_down()) << "TAUNT: nobody to charm in 44 px";

    ally->setxy(92, 200);  // 108 px: the edge is in
    EXPECT_TRUE(gate(thief, 3, 1)) << "the ally at 108 px";
    ally->setxy(91, 200);  // 109 px
    EXPECT_FALSE(gate(thief, 3, 1)) << "the ally at 109 px: nobody backs the thief";

    ally->set_dead(1);
    thief->set_shifter_down(0);
    EXPECT_TRUE(gate(thief, 3, 0)) << "the classic answer: the foe alone";
    EXPECT_FALSE(gate(thief, 3, 1)) << "no ally";

    // A generator is no foe a taunt can pull.
    living* ally2 = body(add(FAMILY_ORC, 1, 150, 200, 1), 16, 16);
    ASSERT_NE(nullptr, ally2);
    foe->set_dead(1);
    walker* tent = world().add_ob(Order::Generator, FAMILY_TENT);
    ASSERT_NE(nullptr, tent);
    tent->set_team_num(0);
    tent->setxy(260, 200);
    EXPECT_FALSE(gate(thief, 3, 1)) << "a tent and an ally: the taunt pulls nobody";
}

// Row 36. POISON CLOUD wants two living foes at blows with the thief and no
// cloud of the thief's alive. The classic slot-4 gate is yes.
//
// RED (the classic answer): gate(thief, 4, 1) is true with one foe at blows.
TEST_F(GameplayFixesBots, thief_poison_cloud_wants_two_foes_at_blows_and_no_cloud)
{
    living* thief = body(add(FAMILY_THIEF, 1, 200, 200, 10, 600.0f), 16, 16);
    ASSERT_NE(nullptr, thief);
    EXPECT_TRUE(gate(thief, 4, 0)) << "the classic answer alone";
    EXPECT_FALSE(gate(thief, 4, 1)) << "alone";

    living* east = body(add(FAMILY_SOLDIER, 0, 217, 200, 1), 16, 16);  // a 1 px gap
    ASSERT_NE(nullptr, east);
    EXPECT_FALSE(gate(thief, 4, 1)) << "one foe at blows";
    living* west = body(add(FAMILY_SOLDIER, 0, 183, 200, 1), 16, 16);  // a 1 px gap
    ASSERT_NE(nullptr, west);
    EXPECT_TRUE(gate(thief, 4, 1)) << "two foes at blows";
    west->setxy(178, 200);  // a 6 px gap
    EXPECT_FALSE(gate(thief, 4, 1)) << "the second a pixel out of a blow";
    west->setxy(183, 200);

    walker* cloud = owned_fx(world(), FAMILY_CLOUD, thief, 200, 200);
    ASSERT_NE(nullptr, cloud);
    EXPECT_FALSE(gate(thief, 4, 1)) << "a cloud of the thief's alive";
    cloud->set_dead(1);
    // A living slime (living family 8, the cloud's number) the thief owns is
    // not a cloud.
    living* slime = body(add(FAMILY_SLIME, 1, 400, 400, 1), 16, 16);
    ASSERT_NE(nullptr, slime);
    slime->set_owner(thief);
    EXPECT_TRUE(gate(thief, 4, 1)) << "a slime of its own is no cloud";
}

// ---------------------------------------------------------------------------
// The druid (the classic druid has no gate: every answer is yes)
// ---------------------------------------------------------------------------

// Row 42. GROW TREE wants the druid's nearest living foe faced (the fire
// heading: UP at spawn), within 60 px and not yet at blows.
//
// RED (no gate): the hook answers nothing, so gate(druid, 1, 0) is false.
TEST_F(GameplayFixesBots, druid_tree_wants_a_faced_foe_closing_but_not_touching)
{
    living* druid = body(add(FAMILY_DRUID, 1, 200, 200, 1, 100.0f), 16, 16);
    ASSERT_NE(nullptr, druid);
    EXPECT_TRUE(gate(druid, 1, 0)) << "the classic answer alone";
    EXPECT_FALSE(gate(druid, 1, 1)) << "alone";

    living* foe = body(add(FAMILY_SOLDIER, 0, 200, 160, 1), 16, 16);  // 40 px above
    ASSERT_NE(nullptr, foe);
    EXPECT_TRUE(gate(druid, 1, 1)) << "a foe 40 px ahead (the spawn heading UP)";
    foe->setxy(200, 183);  // a 1 px gap
    EXPECT_FALSE(gate(druid, 1, 1)) << "the foe at blows: it blocks the tree";
    foe->setxy(200, 240);  // 40 px below
    EXPECT_FALSE(gate(druid, 1, 1)) << "the foe behind the druid";
    EXPECT_TRUE(gate(druid, 1, 0)) << "the classic answer";
    druid->set_lasty(1.0f);  // the druid now faces DOWN
    EXPECT_TRUE(gate(druid, 1, 1)) << "faced once the heading turns";
    druid->set_lasty(0.0f);
    foe->setxy(200, 139);  // 61 px above
    EXPECT_FALSE(gate(druid, 1, 1)) << "61 px: not closing yet";
    foe->setxy(200, 140);
    EXPECT_TRUE(gate(druid, 1, 1)) << "60 px: the edge is in";
}

// Row 43. SUMMON FAERIE wants a living foe within 130 px and no faerie of
// the druid's alive.
//
// RED (no gate): gate(druid, 2, 0) is false.
TEST_F(GameplayFixesBots, druid_faerie_wants_a_foe_near_and_no_faerie_out)
{
    living* druid = body(add(FAMILY_DRUID, 1, 200, 200, 4, 300.0f), 16, 16);
    ASSERT_NE(nullptr, druid);
    EXPECT_TRUE(gate(druid, 2, 0)) << "the classic answer alone";
    EXPECT_FALSE(gate(druid, 2, 1)) << "alone";

    living* foe = body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16);  // 100 px
    ASSERT_NE(nullptr, foe);
    EXPECT_TRUE(gate(druid, 2, 1)) << "a foe at 100 px";
    foe->setxy(331, 200);
    EXPECT_FALSE(gate(druid, 2, 1)) << "131 px";
    foe->setxy(330, 200);
    EXPECT_TRUE(gate(druid, 2, 1)) << "130 px: the edge is in";

    walker* blade = owned_fx(world(), FAMILY_BOOMERANG, druid, 220, 220);
    ASSERT_NE(nullptr, blade);
    EXPECT_TRUE(gate(druid, 2, 1)) << "an FX boomerang (family 7) is no faerie";
    living* faerie = body(add(FAMILY_FAERIE, 1, 220, 180, 1), 16, 16);
    ASSERT_NE(nullptr, faerie);
    faerie->set_owner(druid);
    EXPECT_FALSE(gate(druid, 2, 1)) << "a faerie of the druid's is out";
    EXPECT_TRUE(gate(druid, 2, 0)) << "the classic answer";
}

// Row 44. REVEAL is never cast by a bot.
//
// RED (no gate): gate(druid, 3, 0) is false.
TEST_F(GameplayFixesBots, druid_reveal_is_never_cast_by_a_bot)
{
    living* druid = body(add(FAMILY_DRUID, 1, 200, 200, 7, 1000.0f), 16, 16);
    ASSERT_TRUE(druid && body(add(FAMILY_SOLDIER, 0, 217, 200, 1), 16, 16));
    EXPECT_TRUE(gate(druid, 3, 0)) << "the classic answer";
    EXPECT_FALSE(gate(druid, 3, 1)) << "a foe beside it and 1000 MP: still no";
}

// Row 45. PROTECTION wants an ally within 60 px with a living foe at blows
// with it, and no circle on that ally or one under 50 hp.
//
// RED (no gate): gate(druid, 4, 0) is false.
TEST_F(GameplayFixesBots, druid_protection_wants_an_ally_under_blows_without_a_fresh_circle)
{
    living* druid = body(add(FAMILY_DRUID, 1, 200, 200, 10, 1250.0f), 16, 16);
    living* ally = body(add(FAMILY_ORC, 1, 240, 200, 1), 16, 16);  // 40 px
    ASSERT_TRUE(druid && ally);
    EXPECT_TRUE(gate(druid, 4, 0)) << "the classic answer: an idle ally";
    EXPECT_FALSE(gate(druid, 4, 1)) << "an idle ally";

    living* foe = body(add(FAMILY_SOLDIER, 0, 257, 200, 1), 16, 16);  // a 1 px gap
    ASSERT_NE(nullptr, foe);
    EXPECT_TRUE(gate(druid, 4, 1)) << "the ally at blows";
    foe->setxy(262, 200);  // a 6 px gap
    EXPECT_FALSE(gate(druid, 4, 1)) << "the foe a pixel out of a blow";
    foe->setxy(257, 200);

    walker* circle = world().add_weap_ob(Order::Weapon, FAMILY_CIRCLE_PROTECTION);
    ASSERT_NE(nullptr, circle);
    circle->setxy(240, 200);
    circle->set_owner(ally);
    circle->stats()->set_hitpoints(50.0f);
    EXPECT_FALSE(gate(druid, 4, 1)) << "a fresh circle on the ally";
    circle->stats()->set_hitpoints(30.0f);
    EXPECT_TRUE(gate(druid, 4, 1)) << "a worn circle (30 hp)";

    ally->setxy(261, 160);  // 61 + 40 = 101 px from the druid
    foe->setxy(278, 160);
    EXPECT_FALSE(gate(druid, 4, 1)) << "the ally out of the druid's 60 px";
}

// GROW TREE fires the lightning the tree grows from (living-13-druid.lua,
// plant_tree): with a wall under the lightning's pad fire() makes nothing
// and the cast refuses COULD NOT FIRE. With the setting on the gate asks
// the pad (G.pad_clear_of_weapons since fix BH) and says no; the classic gate says yes. The druid
// faces RIGHT from (192, 192): the pad starts at x 209, inside grid cell
// (13, 12); the foe stands 40 px east, past that cell, faced and not at
// blows.
//
// RED (the gate's pad term removed): gate(druid, 1, 1) is true with the
// wall under the pad.
TEST_F(GameplayFixesBots, druid_tree_refuses_a_pad_on_a_wall)
{
    living* druid = settle_body(body(add(FAMILY_DRUID, 1, 192, 192, 1, 100.0f), 16, 16));
    living* foe = settle_body(body(add(FAMILY_SOLDIER, 0, 232, 192, 1), 16, 16));  // 40 px east
    ASSERT_TRUE(druid && foe);
    druid->set_lastx(1.0f);
    druid->set_lasty(0.0f);

    EXPECT_TRUE(gate(druid, 1, 1)) << "open grass: faced, closing, the pad clear";
    EXPECT_TRUE(gate(druid, 1, 0)) << "the classic answer";
    pad_wall(world(), 13, 12);
    ASSERT_EQ(walker::PadAnswer::Terrain, druid->fire_pad_answer())
        << "precondition: the wall is under the lightning's pad";
    EXPECT_TRUE(gate(druid, 1, 0)) << "the classic answer: the druid casts every roll";
    EXPECT_FALSE(gate(druid, 1, 1)) << "a wall under the pad: COULD NOT FIRE";
}

// SUMMON FAERIE fires the lightning the faerie rides out on (summon_faerie):
// a foe's body on the pad takes fire()'s melee blow instead and the cast
// refuses COULD NOT FIRE. The druid faces RIGHT from (200, 200): the pad is
// x 217 on; a foe stands 100 px east (inside 130). (An ally on the pad is
// passed by the bolt but not by the faerie: fix AR, the next test.)
//
// RED (the gate's pad term removed): gate(druid, 2, 1) is true with the
// second foe on the pad.
TEST_F(GameplayFixesBots, druid_faerie_refuses_a_pad_on_a_foe)
{
    living* druid = settle_body(body(add(FAMILY_DRUID, 1, 200, 200, 4, 300.0f), 16, 16));
    living* foe = settle_body(body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16));  // 100 px
    ASSERT_TRUE(druid && foe);
    druid->set_lastx(1.0f);
    druid->set_lasty(0.0f);
    EXPECT_TRUE(gate(druid, 2, 1)) << "a foe at 100 px, the pad clear";

    living* on_pad = settle_body(body(add(FAMILY_SOLDIER, 0, 217, 200, 1), 16, 16));
    ASSERT_NE(nullptr, on_pad);
    ASSERT_EQ(walker::PadAnswer::Body, druid->fire_pad_answer())
        << "precondition: the second foe stands on the lightning's pad";
    EXPECT_TRUE(gate(druid, 2, 0)) << "the classic answer: the druid casts every roll";
    EXPECT_FALSE(gate(druid, 2, 1)) << "a foe's body on the pad: COULD NOT FIRE";

    on_pad->setxy(600, 600);  // off the pad and out of range
    EXPECT_TRUE(gate(druid, 2, 1)) << "the body moved off: the pad clear";
}

// Gameplay Fixes AR (#435): SUMMON FAERIE stands the faerie where the bolt
// stands and refuses NO ROOM TO SUMMON when the faerie's body has no room
// there (the cast's og.query_passable with the faerie). A bolt passes an
// ally of the druid's, a faerie does not, so the pad alone said yes to an
// ally on the faerie's spot. With the setting on the rule also asks the
// cast's question of a faerie of the druid's on the bolt's spot
// (G.summon_pad_clear, walker:pad_room), quietly and never with the druid's
// own body (#423). The spot is read from an open-ground cast. The druid
// (level 4, team 1) faces RIGHT from (200, 200); a foe stands 100 px east.
// With an ally on the spot the rule says no (the classic druid casts), the
// stream is unmoved, and the cast refuses NO ROOM TO SUMMON on both
// settings: the rule's no is the cast's refusal. With the ally 8 px lower,
// where a 16x16 box on the spot would meet it and the faerie's own box does
// not, the rule says yes and the cast stands one faerie. A tree of the
// druid's own team on the spot passes; an enemy tree or an enemy arrow in
// flight there passes the lenient pad but not the faerie (nor, since fix BH,
// the rule's strict pad question).
// RED (planted): living-13-druid.lua:305 `G.summon_pad_clear(self,
// "living", LIVING_FAERIE)` -> `G.pad_clear(self)` (the ally arm reads
// true); summon_room_at asking with the owner as the probe (the 8 px arm
// reads false).
TEST_F(GameplayFixesBots, druid_faerie_wants_room_where_the_bolt_stands)
{
    const auto cast = [&](walker* w, short fixes, std::string& reason) {
        world().gameplay_fixes = fixes;
        w->set_current_special(2);
        walker::SpecialFailure why = walker::SpecialFailure::None;
        return w->special(&why, &reason);
    };
    const auto live_faeries = [&]() {
        std::vector<walker*> out;
        for (const auto& ob : world().oblist)
            if (ob && ob->dead() == 0 && ob->query_order() == Order::Living &&
                ob->family() == static_cast<char>(FAMILY_FAERIE))
                out.push_back(ob.get());
        return out;
    };
    const auto scene = [&]() -> living* {
        fresh_world();
        living* druid = settle_body(body(add(FAMILY_DRUID, 1, 200, 200, 4, 300.0f), 16, 16));
        living* foe = settle_body(body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16));  // 100 px
        if (druid == nullptr || foe == nullptr)
            return nullptr;
        druid->set_lastx(1.0f);
        druid->set_lasty(0.0f);
        return druid;
    };

    // Where the faerie lands: an open-ground cast.
    living* druid = scene();
    ASSERT_NE(nullptr, druid);
    std::string reason;
    ASSERT_TRUE(cast(druid, 0, reason)) << reason;
    ASSERT_EQ(1u, live_faeries().size());
    const walker* landed = live_faeries()[0];
    const short fx = landed->xpos();
    const short fy = landed->ypos();
    const short fsx = landed->sizex();
    const short fsy = landed->sizey();
    ASSERT_EQ(8, fsx) << "the faerie's 8 px box (pix/faerie.json)";
    ASSERT_EQ(8, fsy);

    // An ally on the spot.
    druid = scene();
    ASSERT_NE(nullptr, druid);
    EXPECT_TRUE(gate(druid, 2, 1)) << "the control: a foe at 100 px, the spot open";
    living* ally = settle_body(body(add(FAMILY_SOLDIER, 1, fx, fy, 1), 16, 16));
    ASSERT_NE(nullptr, ally);
    ASSERT_EQ(walker::PadAnswer::Clear, druid->fire_pad_answer())
        << "precondition: the bolt passes the druid's own team";
    world().rng_.state_ = 4242u;
    EXPECT_TRUE(gate(druid, 2, 0)) << "the classic answer: the druid casts every roll";
    EXPECT_FALSE(gate(druid, 2, 1)) << "the faerie would land on the ally";
    EXPECT_EQ(4242u, world().rng_.state_) << "the rule draws nothing";
    for (const short fixes : {short{0}, short{1}}) {
        SCOPED_TRACE(testing::Message() << "the cast, setting " << fixes);
        reason.clear();
        EXPECT_FALSE(cast(druid, fixes, reason));
        EXPECT_EQ("NO ROOM TO SUMMON", reason) << "the rule's no is the cast's refusal";
        EXPECT_EQ(0u, live_faeries().size());
        EXPECT_FLOAT_EQ(300.0f, druid->stats()->magicpoints()) << "nothing paid";
    }

    // The ally 8 px lower: a 16x16 box on the spot meets it, the faerie's does not.
    druid = scene();
    ASSERT_NE(nullptr, druid);
    ally = settle_body(body(add(FAMILY_SOLDIER, 1, fx, static_cast<short>(fy + 8), 1), 16, 16));
    ASSERT_NE(nullptr, ally);
    ASSERT_EQ(1, collide(fx, fy, 16, 16, ally->xpos(), ally->ypos(), 16, 16))
        << "precondition: a caster-sized box on the spot would meet the ally";
    ASSERT_EQ(0, collide(fx, fy, fsx, fsy, ally->xpos(), ally->ypos(), 16, 16))
        << "precondition: the faerie's own box does not";
    EXPECT_TRUE(gate(druid, 2, 1)) << "the faerie fits: asked with its own body (#423)";
    reason.clear();
    EXPECT_TRUE(cast(druid, 1, reason)) << reason;
    EXPECT_EQ(1u, live_faeries().size()) << "the cast stands its faerie";

    struct Arm { const char* what; int family; unsigned char team; short sx; short sy; bool room; };
    for (const Arm arm : {Arm{"a tree of the druid's own team", FAMILY_TREE, 1, 16, 16, true},
                          Arm{"an enemy tree", FAMILY_TREE, 0, 16, 16, false},
                          Arm{"an enemy arrow in flight", FAMILY_ARROW, 0, 7, 7, false}}) {
        SCOPED_TRACE(arm.what);
        druid = scene();
        ASSERT_NE(nullptr, druid);
        walker* w = world().add_weap_ob(Order::Weapon, arm.family);
        ASSERT_NE(nullptr, w);
        w->set_team_num(arm.team);
        body(w, arm.sx, arm.sy)->setxy(fx, fy);
        settle_body(w);
        ASSERT_EQ(walker::PadAnswer::Clear, druid->fire_pad_answer())
            << "precondition: the lenient pad passes it";
        EXPECT_TRUE(gate(druid, 2, 0)) << "the classic answer";
        EXPECT_EQ(arm.room, gate(druid, 2, 1));
    }
}

// Gameplay Fixes BH (#590): GROW TREE's rule asks the lightning's pad with
// the strict question (G.pad_clear_of_weapons), as the elf's volleys do (fix
// AV). An enemy door, an enemy grown tree or an enemy arrow in flight on the
// pad passed the plain question, and fire() met it on 4 rolls in 10: the
// cast then refused COULD NOT FIRE after the rule's yes (since Gameplay Fixes
// BM a door stops both, every time). With the setting on
// the rule says no to each, a door of the druid's own team passes, the
// classic druid casts every roll and nothing draws (expect_a_strict_pad).
// The staging is druid_tree_refuses_a_pad_on_a_wall's: the druid faces RIGHT
// from (192, 192), its foe 40 px east, faced, closing and not at blows.
// RED (the rule broken: living-13-druid.lua:278 asking `G.pad_clear(self)`):
// the tree's and the arrow's arms read true with the setting on (the door's
// stays no: since Gameplay Fixes BM the plain question refuses a door too).
TEST_F(GameplayFixesBots, druid_tree_wants_its_pad_clear_of_a_door_a_grown_tree_and_a_shot)
{
    living* druid = settle_body(body(add(FAMILY_DRUID, 1, 192, 192, 1, 100.0f), 16, 16));
    living* foe = settle_body(body(add(FAMILY_SOLDIER, 0, 232, 192, 1), 16, 16));  // 40 px east
    ASSERT_TRUE(druid && foe);
    druid->set_lastx(1.0f);
    druid->set_lasty(0.0f);
    expect_a_strict_pad(druid, 1);
}

// Gameplay Fixes BH (#590): SUMMON FAERIE's rule (G.summon_pad_clear) asks
// the lightning's pad with the strict question too. The faerie stands on the
// bolt's spot in a box of the bolt's size (8 px), and a faerie meets every
// enemy body there, so the faerie's room (fix AR) says no to the three enemy
// bodies as well: this test holds the rule's answers, and
// BotGatesLib.summon_pad_clear_asks_the_weapons_pad_the_strict_way shows the
// strict half alone. The staging is druid_faerie_refuses_a_pad_on_a_foe's:
// the level-4 druid faces RIGHT from (200, 200), its foe 100 px east, no
// faerie of its own out.
// RED (the rule broken: the rule asking the plain pad and no room,
// living-13-druid.lua:305 `G.summon_pad_clear(...)` -> `G.pad_clear(self)`):
// the tree's and the arrow's arms read true with the setting on (the door's
// stays no: since Gameplay Fixes BM the plain question refuses a door too).
TEST_F(GameplayFixesBots, druid_faerie_wants_its_pad_clear_of_a_door_a_grown_tree_and_a_shot)
{
    living* druid = settle_body(body(add(FAMILY_DRUID, 1, 200, 200, 4, 300.0f), 16, 16));
    living* foe = settle_body(body(add(FAMILY_SOLDIER, 0, 300, 200, 1), 16, 16));  // 100 px
    ASSERT_TRUE(druid && foe);
    druid->set_lastx(1.0f);
    druid->set_lasty(0.0f);
    expect_a_strict_pad(druid, 2);
}
