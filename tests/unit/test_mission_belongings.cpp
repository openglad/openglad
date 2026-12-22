/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// What a character owns when it changes level (docs/multi-level-design.md
// 6.2 and 6.4): what is part of it goes along, an attack that rides or
// returns ends and settles what it owes, what stands stays and keeps working
// for the owner it remembers, credit follows the remembered owner, and a
// caster's caps are counted over the whole mission. Also the hidden walker
// that never moves on its own, and the follower that follows again (7.3).
//
// The tick moves every character, through a stair, a hole or a door pad; a
// cast before the move is made in the entry level, where the test stands
// outside the tick. A seat's input, through the real server, is how a hero
// acts in another level.

#include "../level_move_events.h"
#include "../test_family_hook_dispatch.h"
#include "../test_game_world_fixture.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/kit_marker_role.h>
#include <openglad/gameplay/kit_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace {

using og::mission::MissionLevelScope;
using og::mission::TransferOutcome;

constexpr short px(int cell)
{
    return static_cast<short>(cell * GRID_SIZE);
}

int fx_family(const char* id)
{
    return og::families::resolve_family_string_id(Order::FX, id);
}

int weapon_family(const char* id)
{
    return og::families::resolve_family_string_id(Order::Weapon, id);
}

struct Cast
{
    bool ok = false;
    std::string reason;
};

class MissionBelongings : public ::testing::Test
{
protected:
    og::test::ScopedPackStoreState pack_store_restore_;
    og::test::ScopedHookFailureGuard hook_failures_;
    TestGameWorld tw{1};
    std::shared_ptr<og::sim::InProcessTransport> server_transport_;
    std::shared_ptr<og::sim::InProcessTransport> client_;
    og::sim::PeerId peer_{};
    std::unique_ptr<og::sim::GameServer> server_;
    walker* seated_ = nullptr;

    MissionBelongings()
    {
        root().new_specials = 1;
        root().my_team = 0;
    }

    ~MissionBelongings() override
    {
        EXPECT_EQ(0u, hook_failures_.count()) << hook_failures_.message();
    }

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

    // `upper` lies over `lower`, tile over tile.
    static void stack(GameWorld& upper, GameWorld& lower)
    {
        upper.below_link = GameWorld::StackLink{static_cast<short>(lower.id), 0, 0};
        lower.above_link = GameWorld::StackLink{static_cast<short>(upper.id), 0, 0};
    }

    // A sleeping level joined to nothing, holding a foe: the mission stays open.
    void hold_open()
    {
        GameWorld& level = add_level(99);
        body(level, FAMILY_SOLDIER, 1, 20, 20);
    }

    // A walker of `family` and `team` on cell (cx, cy) of `level`, of
    // experience level `lvl` with `mp` mana, that stands still (no seat, no
    // AI) unless `act` says otherwise.
    walker* body(GameWorld& level, int family, int team, int cx, int cy, short lvl = 4,
                 float mp = 0.0f, char act = ACT_CONTROL)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(Order::Living, family);
        EXPECT_NE(nullptr, w);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_real_team_num(255);
        w->setxy(px(cx), px(cy));
        w->stats()->set_level(lvl);
        w->stats()->set_max_hitpoints(100.0f);
        w->stats()->set_hitpoints(100.0f);
        w->stats()->set_max_magicpoints(mp);
        w->stats()->set_magicpoints(mp);
        w->set_act_type(act);
        // Standing, not in the arrival animation a new walker starts with (a
        // walker mid-teleport cannot dig in).
        w->set_ani_type(ANI_WALK);
        w->set_cycle(0);
        return w;
    }

    // A team-0 hero of `family` with a character record of its own.
    walker* hero(GameWorld& level, int family, int cx, int cy, short lvl, float mp)
    {
        walker* w = body(level, family, 0, cx, cy, lvl, mp);
        w->set_owned_myguy(std::make_unique<guy>(family));
        return w;
    }

    static void paint(GameWorld& level, int cx, int cy, unsigned char tile)
    {
        level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)] = tile;
    }

    // Paints `tile` on the cell under `w`'s centre.
    static void paint_under(GameWorld& level, const walker* w, unsigned char tile)
    {
        paint(level, (w->xpos() + w->sizex() / 2) / GRID_SIZE, (w->ypos() + w->sizey() / 2) / GRID_SIZE,
              tile);
    }

    // The live walker of entity id `id` in `level`'s lists, or null.
    static walker* live_by_id(GameWorld& level, std::uint32_t id)
    {
        walker* w = level.find_by_id(id);
        return (w != nullptr && !w->dead()) ? w : nullptr;
    }

    // Seats player 0 on `h`, through the real server: from now on every tick
    // is a server step with that seat's input.
    void seat(walker* h)
    {
        server_transport_ = og::sim::InProcessTransport::create_server();
        server_transport_->accept_connections();
        client_ = server_transport_->create_client_transport();
        peer_ = client_->local_peer_id();
        server_ = std::make_unique<og::sim::GameServer>(root(), tw.events, *server_transport_);
        server_->connect_client(peer_);
        server_->bind_player(peer_, 0u, 0, h);
        seated_ = h;
        ASSERT_EQ(h, server_->player_control(0));
    }

    // One tick, with the seat holding (and pressing) `keys`.
    void step(const std::vector<InputAction>& keys)
    {
        if (server_ == nullptr)
        {
            root().tick();
            return;
        }
        InputState input;
        input.clear();
        for (InputAction key : keys)
        {
            input.players[0].held[static_cast<int>(key)] = true;
            input.players[0].pressed[static_cast<int>(key)] = true;
        }
        client_->send_input(peer_, std::make_shared<InputState>(input), root().tick_count_ + 1u);
        server_->step();
    }

    // One tick. After it every level's collision map holds only walkers of
    // that level's own lists: a carried thing has left the map of the level
    // it left.
    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
        {
            step({});
            const og::mission::Mission& m = mission();
            for (int at = 0; at < m.level_count(); ++at)
            {
                const walker* stray = stray_in_collision_map(*m.level_at(at));
                ASSERT_EQ(nullptr, stray)
                    << "level " << at << ", tick " << root().tick_count_ << ": family "
                    << int(stray->family()) << ", order " << int(stray->query_order());
            }
        }
    }

    // The seat presses Special on `slot` (Shift held for the alternate) for
    // one tick, then lets go for one.
    void press_special(int slot, bool shift)
    {
        seated_->set_current_special(static_cast<char>(slot));
        std::vector<InputAction> keys{InputAction::Special};
        if (shift)
            keys.push_back(InputAction::Shift);
        step(keys);
        step({});
    }

    // A cast made by `w` in the entry level, the level being run outside a
    // tick.
    Cast cast(walker* w, int slot, bool shift)
    {
        EXPECT_EQ(&root(), where(w)) << "a cast outside the tick is made in the entry level";
        w->set_current_special(static_cast<char>(slot));
        w->set_shifter_down(shift ? 1 : 0);
        Cast c;
        walker::SpecialFailure why = walker::SpecialFailure::None;
        c.ok = w->special(&why, &c.reason);
        w->set_shifter_down(0);
        return c;
    }

    static GameWorld* where(const walker* w) { return og::mission::level_of(*w); }

    // The first walker a level's collision map files that is not in one of
    // that level's lists, belongs to another level, or is dormant; null when
    // there is none.
    static const walker* stray_in_collision_map(const GameWorld& level)
    {
        for (const auto& [w, cells] : level.myobmap->walker_to_pos)
        {
            const auto holds = [w](const GameWorld::EntityList& list) {
                return std::any_of(list.begin(), list.end(),
                                   [w](const auto& p) { return p.get() == w; });
            };
            if ((!holds(level.oblist) && !holds(level.fxlist) && !holds(level.weaplist)) ||
                w->owning_world() != &level || w->dormant())
                return w;
        }
        return nullptr;
    }

    // The live walkers of `order` and `family` in `level`, in list order.
    static std::vector<walker*> live_in(const GameWorld& level, Order order, int family)
    {
        std::vector<walker*> found;
        const auto scan = [&](const GameWorld::EntityList& list) {
            for (const auto& p : list)
                if (p && !p->dead() && p->query_order() == order &&
                    static_cast<int>(static_cast<unsigned char>(p->family())) == family)
                    found.push_back(p.get());
        };
        scan(level.oblist);
        scan(level.fxlist);
        scan(level.weaplist);
        return found;
    }

    // `w`'s live kit marker playing `role` in `level`, or null.
    static walker* marker_of(const GameWorld& level, const walker* w, int role)
    {
        for (walker* m : live_in(level, Order::FX, fx_family("core:kit_marker")))
            if (m->owner() == w && m->ani_type() == role)
                return m;
        return nullptr;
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
};

bool channelling(const walker* w)
{
    return (w->kit_state() & KIT_CHANNEL) != 0;
}

bool warded(const walker* w)
{
    return (w->kit_state() & KIT_WARD) != 0;
}

}  // namespace

// --- What is part of the character goes along -------------------------------

// A druid rings a cleric, who spins his MYSTIC MACE; the cleric takes a
// stair. The ring (a weapon) and the mace (an effect) are carried in the
// same move, into the same lists of the level above, his again, with their
// hit points and time; the collision maps hold each where it now is. There
// they still guard him: the mace strikes the foe standing on its orbit
// beside the stair, paying for it out of its own hit points, and the ring stands on
// him and bars a foe from the ground beside him that is his alone (it lets
// him pass). Nothing of them is left below.
// Break: effect_common.goes_along answering false (both stay below).
TEST_F(MissionBelongings, a_druids_ring_and_a_magic_shield_go_up_a_stair_with_their_wearer_and_still_protect_there)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* cleric = body(root(), FAMILY_CLERIC, 0, 8, 8, 6, 400.0f);
    walker* druid = body(root(), FAMILY_DRUID, 0, 10, 8, 10, 400.0f);
    const Cast ringed = cast(druid, 4, false);
    ASSERT_TRUE(ringed.ok) << ringed.reason;
    const Cast spun = cast(cleric, 1, true);
    ASSERT_TRUE(spun.ok) << spun.reason;
    walker* ring = nullptr;
    for (walker* r : live_in(root(), Order::Weapon, FAMILY_CIRCLE_PROTECTION))
        if (r->owner() == cleric)
            ring = r;
    ASSERT_NE(nullptr, ring) << "the druid rings the cleric";
    const std::vector<walker*> maces = live_in(root(), Order::FX, FAMILY_MAGIC_SHIELD);
    ASSERT_EQ(1u, maces.size());
    walker* mace = maces[0];
    ASSERT_EQ(cleric, mace->owner());
    const std::uint32_t ring_id = ring->entity_id();
    const std::uint32_t mace_id = mace->entity_id();
    const float ring_hp = ring->stats()->hitpoints();
    walker* beside = body(upper, FAMILY_SOLDIER, 1, 7, 7, 4);  // on the mace's orbit
    beside->stats()->set_max_hitpoints(1000.0f);
    beside->stats()->set_hitpoints(1000.0f);
    walker* barred = body(upper, FAMILY_SOLDIER, 1, 30, 30, 4);
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();

    ASSERT_EQ(&upper, where(cleric));
    EXPECT_EQ(nullptr, stray_in_collision_map(root()))
        << "the level it left keeps no carried thing in its collision map";
    EXPECT_EQ(nullptr, stray_in_collision_map(upper)) << "the level it entered only its own";
    EXPECT_EQ(ring, upper.find_by_id(ring_id)) << "the ring went up with its wearer";
    EXPECT_EQ(mace, upper.find_by_id(mace_id)) << "the mace went up with its wearer";
    EXPECT_EQ(nullptr, root().find_by_id(ring_id));
    EXPECT_EQ(nullptr, root().find_by_id(mace_id));
    EXPECT_TRUE(std::any_of(upper.weaplist.begin(), upper.weaplist.end(),
                            [ring](const auto& p) { return p.get() == ring; }))
        << "a weapon stays in the weapon list";
    EXPECT_TRUE(std::any_of(upper.oblist.begin(), upper.oblist.end(),
                            [mace](const auto& p) { return p.get() == mace; }))
        << "an effect stays in the object list";
    EXPECT_EQ(cleric, ring->owner());
    EXPECT_EQ(cleric, mace->owner());
    EXPECT_FLOAT_EQ(ring_hp, ring->stats()->hitpoints()) << "with its charge";
    EXPECT_TRUE(live_in(root(), Order::Weapon, FAMILY_CIRCLE_PROTECTION).empty());
    EXPECT_TRUE(live_in(root(), Order::FX, FAMILY_MAGIC_SHIELD).empty());

    const float mace_hp = mace->stats()->hitpoints();
    ASSERT_TRUE(tick_until([&] { return beside->stats()->hitpoints() < 1000.0f; }, 16))
        << "the mace strikes a foe beside him";
    EXPECT_LT(mace->stats()->hitpoints(), mace_hp) << "and pays for it";

    EXPECT_EQ(cleric->xpos() + cleric->sizex() / 2, ring->xpos() + ring->sizex() / 2)
        << "the ring stands on him";
    EXPECT_EQ(cleric->ypos() + cleric->sizey() / 2, ring->ypos() + ring->sizey() / 2);
    // The ground just right of him, inside the ring and clear of his body.
    const short bx = static_cast<short>(cleric->xpos() + cleric->sizex());
    const short by = cleric->ypos();
    ASSERT_GT(ring->xpos() + ring->sizex(), bx) << "the ring reaches past him";
    EXPECT_FALSE(upper.query_object_passable(bx, by, barred, true)) << "it bars a foe";
    EXPECT_TRUE(upper.query_object_passable(bx, by, cleric, true)) << "never him";
}

// A druid rings a ghost; the ghost lets out a SCARE and possesses a weak foe
// (under 30 hit points it never resists), and the foe it rides stands on a
// stair. The ghost goes up hidden in its host, and its own things are asked
// as the host's are: the ring goes up with it, its again, and the scare ends
// at the move, in neither level after that tick.
// Break: Mission::move without asking the rider's things (the ring and the
// scare stay below).
TEST_F(MissionBelongings, a_ghost_riding_its_host_up_a_stair_takes_its_ring_and_ends_its_scare)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* ghost = body(root(), FAMILY_GHOST, 0, 8, 8, 7, 400.0f);
    walker* druid = body(root(), FAMILY_DRUID, 0, 8, 11, 10, 400.0f);
    walker* host = body(root(), FAMILY_ORC, 1, 8, 8, 1, 0.0f, ACT_GUARD);  // no seat drives it
    host->setxy(static_cast<short>(ghost->xpos() + 20), ghost->ypos());
    host->stats()->set_hitpoints(20.0f);
    const Cast ringed = cast(druid, 4, false);
    ASSERT_TRUE(ringed.ok) << ringed.reason;
    walker* ring = nullptr;
    for (walker* r : live_in(root(), Order::Weapon, FAMILY_CIRCLE_PROTECTION))
        if (r->owner() == ghost)
            ring = r;
    ASSERT_NE(nullptr, ring) << "the druid rings the ghost";
    const Cast scared = cast(ghost, 1, false);
    ASSERT_TRUE(scared.ok) << scared.reason;
    walker* scare = nullptr;
    for (walker* s : live_in(root(), Order::FX, FAMILY_GHOST_SCARE))
        if (s->owner() == ghost)
            scare = s;
    ASSERT_NE(nullptr, scare) << "the scare rides the ghost";
    const Cast rode = cast(ghost, 3, false);
    ASSERT_TRUE(rode.ok) << rode.reason;
    ASSERT_EQ(host->entity_id(), ghost->possess_link()) << "the ghost rides the foe";
    ASSERT_TRUE(ghost->hidden());
    const std::uint32_t ring_id = ring->entity_id();
    const std::uint32_t scare_id = scare->entity_id();

    paint_under(root(), host, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(host));
    ASSERT_EQ(&upper, where(ghost)) << "the rider goes with its host";
    EXPECT_EQ(ring, live_by_id(upper, ring_id)) << "the ring went up with the ghost";
    EXPECT_EQ(ghost, ring->owner()) << "its again";
    EXPECT_EQ(nullptr, root().find_by_id(ring_id));
    for (GameWorld* level : {&root(), &upper})
        EXPECT_EQ(nullptr, live_by_id(*level, scare_id)) << "the scare ended at the move";
}

// The same ride up the stair tells the display one move: the host's. The
// ghost riding hidden in it and the ring that goes up with the ghost tell
// nothing; they went with the host, and the host's move is the one shown.
// Break: Mission::move pushing the event for every walker it carries.
TEST_F(MissionBelongings, a_hosts_rider_and_the_things_he_takes_along_tell_the_display_nothing)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* ghost = body(root(), FAMILY_GHOST, 0, 8, 8, 7, 400.0f);
    walker* druid = body(root(), FAMILY_DRUID, 0, 8, 11, 10, 400.0f);
    walker* host = body(root(), FAMILY_ORC, 1, 8, 8, 1, 0.0f, ACT_GUARD);  // no seat drives it
    host->setxy(static_cast<short>(ghost->xpos() + 20), ghost->ypos());
    host->stats()->set_hitpoints(20.0f);
    const Cast ringed = cast(druid, 4, false);
    ASSERT_TRUE(ringed.ok) << ringed.reason;
    walker* ring = nullptr;
    for (walker* r : live_in(root(), Order::Weapon, FAMILY_CIRCLE_PROTECTION))
        if (r->owner() == ghost)
            ring = r;
    ASSERT_NE(nullptr, ring) << "the druid rings the ghost";
    const Cast rode = cast(ghost, 3, false);
    ASSERT_TRUE(rode.ok) << rode.reason;
    ASSERT_EQ(host->entity_id(), ghost->possess_link()) << "the ghost rides the foe";

    paint_under(root(), host, PIX_ZSTAIR_UP);
    tw.events.clear();
    tick();
    ASSERT_EQ(&upper, where(host));
    ASSERT_EQ(&upper, where(ghost)) << "the rider went with its host";
    ASSERT_EQ(ring, live_by_id(upper, ring->entity_id())) << "the ring went up with the ghost";
    og::test::expect_one_told_move(tw.events, host->entity_id(), og::mission::TransferKind::Stair,
                                   0, og::mission::index_of(upper), root().tick_count_);
}

// An elemental lights IMMOLATE and takes a stair: the fire goes with it. A
// foe beside it in the level above burns, the foe it left below does not;
// the other specials refuse as while burning; it can quench the fire and
// light it again there.
// Break: kit_marker's STAYS holding IMMOLATION (the fire stays below and
// goes out, the channel bit stays).
TEST_F(MissionBelongings, an_immolating_elemental_that_takes_a_stair_still_burns_there)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* e = hero(root(), FAMILY_FIREELEMENTAL, 8, 8, 4, 400.0f);
    seat(e);
    walker* below = body(root(), FAMILY_SOLDIER, 1, 8, 8, 4);
    below->setxy(static_cast<short>(e->xpos() + e->sizex() + 2), e->ypos());
    walker* above = body(upper, FAMILY_SOLDIER, 1, 8, 8, 4);
    {
        MissionLevelScope in_upper(upper);
        above->setxy(static_cast<short>(e->xpos() + e->sizex() + 2), e->ypos());
    }
    below->stats()->set_max_hitpoints(1000.0f);
    below->stats()->set_hitpoints(1000.0f);
    above->stats()->set_max_hitpoints(1000.0f);
    above->stats()->set_hitpoints(1000.0f);

    press_special(2, false);
    ASSERT_TRUE(channelling(e)) << "IMMOLATE is lit";
    ASSERT_NE(nullptr, marker_of(root(), e, MARKER_IMMOLATION));

    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(e));
    walker* fire = marker_of(upper, e, MARKER_IMMOLATION);
    ASSERT_NE(nullptr, fire) << "the fire went up with the elemental";
    EXPECT_EQ(nullptr, marker_of(root(), e, MARKER_IMMOLATION));
    const float below_hp = below->stats()->hitpoints();
    const float above_hp = above->stats()->hitpoints();
    tick(3);
    EXPECT_LT(above->stats()->hitpoints(), above_hp) << "a foe beside it in the new level burns";
    EXPECT_FLOAT_EQ(below_hp, below->stats()->hitpoints()) << "none in the level it left";
    EXPECT_TRUE(channelling(e));

    // As while burning: METEOR RAIN refuses, nothing is called down.
    press_special(3, false);
    EXPECT_EQ(nullptr, marker_of(upper, e, MARKER_METEOR_RAIN));
    EXPECT_TRUE(channelling(e));

    // Quenched there (after the latch), and lit again.
    tick(10);
    press_special(2, false);
    EXPECT_FALSE(channelling(e)) << "quenched";
    EXPECT_EQ(nullptr, marker_of(upper, e, MARKER_IMMOLATION));
    const float mp = e->stats()->magicpoints();
    press_special(2, false);
    EXPECT_TRUE(channelling(e)) << "lit again";
    EXPECT_NE(nullptr, marker_of(upper, e, MARKER_IMMOLATION));
    EXPECT_LT(e->stats()->magicpoints(), mp - 25.0f) << "and paid for";
}

// A skeleton arms its ward and falls through a hole, two levels down. The
// ward's clock went with it: it still fades on time. A second skeleton,
// warded and nearly dead, dies of the same fall and stands back up.
// Break: kit_marker's STAYS holding WARD (the clock stays above and ends
// silently: the ward never fades).
TEST_F(MissionBelongings, a_warded_skeleton_that_falls_through_a_hole_keeps_its_ward_on_its_clock)
{
    GameWorld& middle = add_level(2);
    GameWorld& bottom = add_level(3);
    stack(root(), middle);
    stack(middle, bottom);
    hold_open();
    for (GameWorld* level : {&root(), &middle})
    {
        paint(*level, 8, 8, PIX_AIR);
        paint(*level, 14, 8, PIX_AIR);
    }
    walker* skel = body(root(), FAMILY_SKELETON, 0, 8, 8, 4, 1000.0f);
    walker* frail = body(root(), FAMILY_SKELETON, 0, 14, 8, 4, 1000.0f);
    frail->stats()->set_hitpoints(3.0f);
    const std::uint32_t cast_tick = root().tick_count_;
    ASSERT_TRUE(cast(skel, 4, false).ok);
    ASSERT_TRUE(cast(frail, 4, false).ok);
    ASSERT_TRUE(warded(skel));

    ASSERT_TRUE(tick_until([&] { return where(skel) == &bottom && where(frail) == &bottom; }, 20));
    EXPECT_FALSE(frail->dead()) << "the ward saves it from the fall";
    EXPECT_FALSE(warded(frail)) << "the ward is spent";
    EXPECT_FLOAT_EQ(25.0f, frail->stats()->hitpoints()) << "it stands up at a quarter";

    ASSERT_NE(nullptr, marker_of(bottom, skel, MARKER_WARD)) << "the clock fell with it";
    const auto elapsed = [&] { return root().tick_count_ - cast_tick; };
    ASSERT_TRUE(tick_until([&] { return elapsed() >= 350u; }, 400));
    EXPECT_TRUE(warded(skel)) << "the ward holds until its time";
    ASSERT_TRUE(tick_until([&] { return !warded(skel); }, 30)) << "and fades on its clock";
    EXPECT_LE(elapsed(), 362u);
    EXPECT_EQ(nullptr, marker_of(bottom, skel, MARKER_WARD));
}

// A skeleton presses DIG IN and its centre reaches a stair on tick k of the
// burrow, for k = 0 (the cast's own tick) up to well after it went under.
// While it sinks it goes up the stair with its burrow; once under it stays
// in the ground where it went under. It is never hidden without its burrow, it never keeps the
// channel bit once the burrow is over, and it comes up.
// Break: kit_marker's STAYS holding BURROW (the burrow stays below: the
// skeleton walks on with the channel bit set and every special free).
TEST_F(MissionBelongings, a_skeleton_digging_in_on_a_stair_is_never_left_buried_without_its_burrow)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    constexpr int kTicks = 8;
    std::vector<walker*> skels;
    for (int k = 0; k < kTicks; ++k)
    {
        walker* s = body(root(), FAMILY_SKELETON, 0, 4 + 3 * k, 8, 4, 40.0f);
        skels.push_back(s);
        const Cast dug = cast(s, 2, false);
        ASSERT_TRUE(dug.ok) << dug.reason;
        ASSERT_TRUE(channelling(s));
    }
    const auto burrow_of = [&](const walker* s) {
        const GameWorld* level = where(s);
        return level == nullptr ? nullptr : marker_of(*level, s, MARKER_BURROW);
    };
    bool any_moved_hidden = false;
    std::vector<const GameWorld*> buried_in(kTicks, nullptr);
    for (int t = 0; t < 400; ++t)
    {
        if (t < kTicks)
            paint(root(), 4 + 3 * t, 8, PIX_ZSTAIR_UP);
        tick();
        for (int k = 0; k < kTicks; ++k)
        {
            const walker* s = skels[static_cast<std::size_t>(k)];
            SCOPED_TRACE(::testing::Message() << "stair on tick " << k << ", tick " << t);
            ASSERT_FALSE(s->dead());
            const GameWorld*& under = buried_in[static_cast<std::size_t>(k)];
            if (s->hidden())
            {
                ASSERT_NE(nullptr, burrow_of(s)) << "never hidden without its burrow";
                if (under == nullptr)
                    under = where(s);
                any_moved_hidden = any_moved_hidden || where(s) != under;
            }
            else
            {
                under = nullptr;
            }
            if (burrow_of(s) == nullptr)
            {
                ASSERT_FALSE(channelling(s)) << "never the channel bit without the burrow";
            }
        }
    }
    EXPECT_FALSE(any_moved_hidden) << "a buried skeleton stays in the ground";
    int went_up = 0;
    for (const walker* s : skels)
    {
        EXPECT_FALSE(s->hidden()) << "it comes up";
        EXPECT_FALSE(channelling(s));
        went_up += where(s) == &upper ? 1 : 0;
    }
    EXPECT_GT(went_up, 0) << "a sinking skeleton takes the stair";
}

// A skeleton calls LEGION and takes a stair: the window goes with it. The
// foes it kills in the level above rise on its side, and the window closes
// on its clock.
// Break: kit_marker's STAYS holding LEGION (the window stays below and
// closes at once: nobody rises).
TEST_F(MissionBelongings, a_legion_window_goes_up_a_stair_and_kills_there_still_rise)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* s = body(root(), FAMILY_SKELETON, 0, 8, 8, 10, 60.0f, ACT_RANDOM);
    std::vector<walker*> foes;
    for (int i = 0; i < 8; ++i)
    {
        walker* f = body(upper, FAMILY_SOLDIER, 1, 4 + 2 * i, 12, 1);
        f->stats()->set_max_hitpoints(1.0f);
        f->stats()->set_hitpoints(1.0f);
        foes.push_back(f);
    }
    const std::uint32_t cast_tick = root().tick_count_;
    const Cast called = cast(s, 4, true);
    ASSERT_TRUE(called.ok) << called.reason;
    ASSERT_NE(nullptr, marker_of(root(), s, MARKER_LEGION));
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(s));
    ASSERT_NE(nullptr, marker_of(upper, s, MARKER_LEGION)) << "the window went up with it";

    const auto risen = [&] {
        int n = 0;
        for (walker* w : live_in(upper, Order::Living, FAMILY_SKELETON))
            n += (w != s && w->team_num() == 0) ? 1 : 0;
        return n;
    };
    const auto elapsed = [&] { return root().tick_count_ - cast_tick; };
    ASSERT_TRUE(tick_until([&] { return elapsed() >= 295u; }, 300));
    EXPECT_GT(risen(), 0) << "its kills in the new level rise";
    EXPECT_NE(nullptr, marker_of(upper, s, MARKER_LEGION)) << "the window is open until its time";
    ASSERT_TRUE(tick_until([&] { return marker_of(upper, s, MARKER_LEGION) == nullptr; }, 10));
    EXPECT_LE(elapsed(), 301u) << "and closes on its clock";
}

// --- An attack never crosses --------------------------------------------------

// A soldier throws his one blade and spins a boomerang, then takes a stair
// before either is back. At the move the blade gives the throw back and
// ends, and the boomerang ends: nothing of them is left below. In the level
// above he throws again, and when that blade comes home he has his one
// throw: never two.
// Break: weapon_knife's on_owner_leaves_level without the refund (the blade
// ends at the move and the throw never comes back: no throw above).
TEST_F(MissionBelongings, a_soldier_with_a_blade_out_takes_a_stair_and_can_throw_again)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* s = hero(root(), FAMILY_SOLDIER, 8, 8, 1, 500.0f);
    seat(s);
    s->set_weapons_left(1);
    s->set_lastx(1.0f);
    s->set_lasty(0.0f);
    ASSERT_NE(nullptr, s->fire());
    ASSERT_EQ(0, s->weapons_left());
    const Cast boom = cast(s, 2, false);
    ASSERT_TRUE(boom.ok) << boom.reason;
    ASSERT_EQ(1u, live_in(root(), Order::FX, FAMILY_BOOMERANG).size());
    ASSERT_EQ(1u, live_in(root(), Order::Weapon, FAMILY_KNIFE).size());

    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(s));
    EXPECT_EQ(1, s->weapons_left()) << "the throw comes back at the move";
    for (GameWorld* level : {&root(), &upper})
    {
        EXPECT_TRUE(live_in(*level, Order::Weapon, FAMILY_KNIFE).empty()) << "the blade ended";
        EXPECT_TRUE(live_in(*level, Order::FX, FAMILY_BOOMERANG).empty()) << "the boomerang ended";
    }
    for (int t = 0; t < 30; ++t)
    {
        tick();
        EXPECT_TRUE(live_in(root(), Order::FX, FAMILY_KNIFE_BACK).empty()) << "no blade comes home below";
        EXPECT_EQ(1, s->weapons_left()) << "given back once";
    }

    // He throws again up there; the blade comes home: one throw, never two.
    ASSERT_TRUE(tick_until(
        [&] {
            if (!live_in(upper, Order::Weapon, FAMILY_KNIFE).empty())
                return true;
            step({InputAction::Fire});
            return !live_in(upper, Order::Weapon, FAMILY_KNIFE).empty();
        },
        10))
        << "he can throw again";
    EXPECT_EQ(0, s->weapons_left());
    short most = 0;
    for (int t = 0; t < 200; ++t)
    {
        tick();
        most = std::max(most, s->weapons_left());
    }
    EXPECT_EQ(1, s->weapons_left()) << "the blade came home";
    EXPECT_EQ(1, most) << "never a second blade";
}

// A soldier's blade is on its way home when he takes a stair: the returning
// blade ends at the move and gives the throw back, once.
// Break: effect_knife_back's on_owner_leaves_level without the refund.
TEST_F(MissionBelongings, a_soldier_whose_blade_is_flying_home_takes_a_stair_and_gets_the_throw_back_once)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* s = hero(root(), FAMILY_SOLDIER, 8, 8, 1, 50.0f);
    s->set_weapons_left(1);
    s->set_lastx(1.0f);
    s->set_lasty(0.0f);
    ASSERT_NE(nullptr, s->fire());
    ASSERT_TRUE(tick_until([&] { return !live_in(root(), Order::FX, FAMILY_KNIFE_BACK).empty(); }, 80))
        << "the blade turns home";
    ASSERT_EQ(0, s->weapons_left());

    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(s));
    EXPECT_EQ(1, s->weapons_left()) << "the throw comes back at the move";
    tick(40);
    for (GameWorld* level : {&root(), &upper})
        EXPECT_TRUE(live_in(*level, Order::FX, FAMILY_KNIFE_BACK).empty());
    EXPECT_EQ(1, s->weapons_left()) << "once";
}

// A captain throws his HOOK BLADE and a ghost lets out a SCARE; on the next
// tick both stand on a stair and go up. Each attack ends at the move: once
// that tick is over neither is alive in either level.
// Break: core:hook_blade's on_owner_leaves_level removed (the blade stays
// below, ownerless, until its next act); the same for core:ghost_scare (the
// scare stays below and runs out its frames).
TEST_F(MissionBelongings, a_hook_blade_and_a_scare_end_when_their_casters_take_a_stair)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* captain = body(root(), FAMILY_BIG_ORC, 0, 8, 8, 6, 1000.0f);
    walker* ghost = body(root(), FAMILY_GHOST, 0, 8, 14, 7, 400.0f);
    const Cast hooked = cast(captain, 3, false);
    ASSERT_TRUE(hooked.ok) << hooked.reason;
    const Cast scared = cast(ghost, 1, false);
    ASSERT_TRUE(scared.ok) << scared.reason;
    const std::vector<walker*> blades = live_in(root(), Order::FX, fx_family("core:hook_blade"));
    ASSERT_EQ(1u, blades.size());
    const std::vector<walker*> scares = live_in(root(), Order::FX, FAMILY_GHOST_SCARE);
    ASSERT_EQ(1u, scares.size());
    const std::uint32_t blade_id = blades[0]->entity_id();
    const std::uint32_t scare_id = scares[0]->entity_id();

    paint_under(root(), captain, PIX_ZSTAIR_UP);
    paint_under(root(), ghost, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(captain));
    ASSERT_EQ(&upper, where(ghost));
    for (GameWorld* level : {&root(), &upper})
    {
        EXPECT_EQ(nullptr, live_by_id(*level, blade_id)) << "the hook blade ended at the move";
        EXPECT_EQ(nullptr, live_by_id(*level, scare_id)) << "the scare ended at the move";
    }
}

// --- What stands stays, and works for its owner --------------------------------

// An elemental calls METEOR RAIN on a crowd of foes and takes a stair. The
// rain stays on its spot, remembering him: it strikes on for its whole time,
// and every foe its meteors kill is his kill and his experience.
// Break: meteor_rain_act ending the rain when its caster is not here.
TEST_F(MissionBelongings, a_meteor_rain_left_behind_runs_out_its_time_and_its_kills_are_credited)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* e = hero(root(), FAMILY_FIREELEMENTAL, 8, 8, 4, 400.0f);
    e->myguy->kills = 0;
    e->myguy->exp = 0;
    std::vector<walker*> crowd;
    for (int i = 0; i < 12; ++i)
    {
        walker* f = body(root(), FAMILY_SOLDIER, 1, 12 + (i % 4) * 2, 6 + (i / 4) * 2, 1);
        f->stats()->set_max_hitpoints(1.0f);
        f->stats()->set_hitpoints(1.0f);
        crowd.push_back(f);
    }
    const std::uint32_t cast_tick = root().tick_count_;
    const Cast called = cast(e, 3, false);
    ASSERT_TRUE(called.ok) << called.reason;
    const auto rain = [&]() -> walker* {
        for (walker* m : live_in(root(), Order::FX, fx_family("core:kit_marker")))
            if (m->ani_type() == MARKER_METEOR_RAIN)
                return m;
        return nullptr;
    };
    ASSERT_NE(nullptr, rain());
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(e));
    ASSERT_NE(nullptr, rain()) << "the rain stays on its spot";
    EXPECT_EQ(nullptr, rain()->owner());
    EXPECT_EQ(e->entity_id(), rain()->remembered_owner_id());

    const auto elapsed = [&] { return root().tick_count_ - cast_tick; };
    ASSERT_TRUE(tick_until([&] { return elapsed() >= 55u; }, 60));
    EXPECT_NE(nullptr, rain()) << "it strikes on while its caster is away";
    ASSERT_TRUE(tick_until([&] { return rain() == nullptr; }, 10)) << "and runs out on its time";
    EXPECT_LE(elapsed(), 62u);
    tick(20);
    const int fallen = static_cast<int>(std::count_if(crowd.begin(), crowd.end(),
                                                      [](const walker* f) { return f->dead(); }));
    EXPECT_GT(fallen, 0) << "its meteors kill";
    EXPECT_EQ(fallen, e->myguy->kills) << "every kill is his";
    EXPECT_GT(e->myguy->exp, 0u) << "and pays him experience";
}

// An archer and a thief shoot at foes and take a stair before the shots
// land. The arrow and the thief's knife fly on in the level they left, and
// the kills they make are the shooters': kills, hits and experience.
// Break: pay_past_left_owners returning the head it was given.
TEST_F(MissionBelongings, an_arrow_that_kills_after_its_archer_took_a_stair_credits_him)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* archer = hero(root(), FAMILY_ARCHER, 8, 8, 4, 400.0f);
    walker* thief = hero(root(), FAMILY_THIEF, 8, 14, 4, 400.0f);
    for (walker* h : {archer, thief})
    {
        h->myguy->kills = 0;
        h->myguy->exp = 0;
        h->myguy->total_hits = 0;
        h->set_lastx(1.0f);
        h->set_lasty(0.0f);
    }
    walker* mark = body(root(), FAMILY_SOLDIER, 1, 11, 8, 1);
    walker* mark2 = body(root(), FAMILY_SOLDIER, 1, 11, 14, 1);
    for (walker* m : {mark, mark2})
    {
        m->stats()->set_max_hitpoints(1.0f);
        m->stats()->set_hitpoints(1.0f);
        m->stats()->set_armor(0.0f);  // any hit kills
    }
    ASSERT_NE(nullptr, archer->fire());
    ASSERT_NE(nullptr, thief->fire());
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    paint(root(), 8, 14, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(archer));
    ASSERT_EQ(&upper, where(thief));
    EXPECT_EQ(1u, live_in(root(), Order::Weapon, FAMILY_ARROW).size()) << "the arrow flies on";
    EXPECT_EQ(1u, live_in(root(), Order::Weapon, FAMILY_KNIFE).size()) << "the knife flies on";
    ASSERT_FALSE(mark->dead());
    ASSERT_FALSE(mark2->dead());

    ASSERT_TRUE(tick_until([&] { return mark->dead() && mark2->dead(); }, 40));
    for (walker* h : {archer, thief})
    {
        SCOPED_TRACE(h == archer ? "the archer" : "the thief");
        EXPECT_EQ(1, h->myguy->kills);
        EXPECT_EQ(1, h->myguy->total_hits);
        EXPECT_GT(h->myguy->exp, 0u);
    }
}

// An archmage sends CHAIN LIGHTNING and a ghost a WAIL at foes across the
// field, and on the next tick both take a stair. A bolt that homes on its
// foe reads its caster as it flies: it stays below and fades on its next
// act, as when its caster dies, and strikes nobody.
// Break: effect_chain's on_act flying on without its caster (the bolt
// strikes its foe).
TEST_F(MissionBelongings, a_chain_bolt_and_a_wail_whose_casters_took_a_stair_fade_and_strike_nobody)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* mage = body(root(), FAMILY_ARCHMAGE, 0, 8, 8, 10, 1000.0f);
    walker* ghost = body(root(), FAMILY_GHOST, 0, 8, 14, 7, 400.0f);
    walker* bolted = body(root(), FAMILY_SOLDIER, 1, 14, 8, 1);
    walker* wailed = body(root(), FAMILY_SOLDIER, 1, 14, 14, 1);
    for (walker* f : {bolted, wailed})
    {
        f->stats()->set_max_hitpoints(1000.0f);
        f->stats()->set_hitpoints(1000.0f);
    }
    const int wail = fx_family("core:wail");
    const Cast chained = cast(mage, 2, true);
    ASSERT_TRUE(chained.ok) << chained.reason;
    const Cast wailing = cast(ghost, 1, true);
    ASSERT_TRUE(wailing.ok) << wailing.reason;
    ASSERT_EQ(1u, live_in(root(), Order::FX, FAMILY_CHAIN).size());
    ASSERT_EQ(1u, live_in(root(), Order::FX, wail).size());

    paint_under(root(), mage, PIX_ZSTAIR_UP);
    paint_under(root(), ghost, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(mage));
    ASSERT_EQ(&upper, where(ghost));
    EXPECT_EQ(1u, live_in(root(), Order::FX, FAMILY_CHAIN).size()) << "the chain bolt stays below";
    EXPECT_EQ(1u, live_in(root(), Order::FX, wail).size()) << "and so does the wail";
    tick();
    for (GameWorld* level : {&root(), &upper})
    {
        EXPECT_TRUE(live_in(*level, Order::FX, FAMILY_CHAIN).empty()) << "the chain bolt faded";
        EXPECT_TRUE(live_in(*level, Order::FX, wail).empty()) << "the wail faded";
    }
    tick(40);
    for (const walker* f : {bolted, wailed})
    {
        EXPECT_FLOAT_EQ(1000.0f, f->stats()->hitpoints()) << "nobody is struck";
        EXPECT_TRUE(f->stats()->commands.empty()) << "nobody is frightened";
    }
}

// A thief of level 10 drops a bomb at a stair and goes down it. The bomb
// blows with his reach (55 px, not its own 19), and its blast is his. With
// the setting off it halves on his side, read in the level he went to: his
// mate beside the bomb takes half of what the foe as near takes.
// Break: bomb_on_death without the arm for a thrower who left; for the mate,
// explosion_on_death without the side of an owner who left (he takes it in
// full).
TEST_F(MissionBelongings, a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    walker* thief = hero(root(), FAMILY_THIEF, 8, 8, 10, 400.0f);
    seat(thief);
    walker* near_foe = body(root(), FAMILY_SOLDIER, 1, 8, 8, 1);
    walker* far_foe = body(root(), FAMILY_SOLDIER, 1, 8, 8, 1);
    walker* mate = body(root(), FAMILY_SOLDIER, 0, 8, 8, 1);
    near_foe->setxy(static_cast<short>(thief->xpos() + 9), static_cast<short>(thief->ypos() - 5));
    far_foe->setxy(static_cast<short>(thief->xpos() - 40), thief->ypos());
    mate->setxy(static_cast<short>(thief->xpos() - 9), static_cast<short>(thief->ypos() + 5));
    for (walker* f : {near_foe, far_foe, mate})
    {
        f->stats()->set_max_hitpoints(1000.0f);
        f->stats()->set_hitpoints(1000.0f);
    }
    const Cast dropped = cast(thief, 1, false);
    ASSERT_TRUE(dropped.ok) << dropped.reason;
    ASSERT_EQ(1u, live_in(root(), Order::FX, FAMILY_BOMB).size());
    paint(root(), 8, 8, PIX_ZSTAIR_DOWN);
    tick();
    ASSERT_EQ(&lower, where(thief));

    walker* blast = nullptr;
    ASSERT_TRUE(tick_until(
        [&] {
            const std::vector<walker*> b = live_in(root(), Order::FX, FAMILY_EXPLOSION);
            blast = b.empty() ? nullptr : b.front();
            return blast != nullptr;
        },
        80))
        << "the bomb blows";
    EXPECT_EQ(10, blast->stats()->level()) << "with his level";
    EXPECT_EQ(thief->entity_id(), blast->remembered_owner_id()) << "and it is his";
    EXPECT_LE(blast->distance_to_ob(near_foe), 19);
    EXPECT_GT(blast->distance_to_ob(far_foe), 19);
    EXPECT_LE(blast->distance_to_ob(far_foe), 55);
    ASSERT_LE(blast->distance_to_ob(mate), 19) << "in the bomb's own reach, as the near foe";
    ASSERT_TRUE(tick_until([&] { return blast->dead(); }, 40));
    EXPECT_LT(near_foe->stats()->hitpoints(), 1000.0f);
    EXPECT_LT(far_foe->stats()->hitpoints(), 1000.0f) << "his reach";
    const float foe_loss = 1000.0f - near_foe->stats()->hitpoints();
    const float mate_loss = 1000.0f - mate->stats()->hitpoints();
    EXPECT_GT(mate_loss, 0.0f) << "his mate is struck";
    EXPECT_LT(mate_loss, foe_loss * 0.75f) << "at half: his side";
}

// The same bomb when the thief died below before it blew: today's rule, the
// bomb's own reach (19 px), and no side of his: his mate beside the bomb is
// struck in full, as the foe as near. He drops it standing over a shaft and
// falls two levels; the second costs him his last hit points, at the end of
// a tick, so his body is still on the books of the level he died in when the
// bomb, its fuse cut, blows on the next tick in the level that runs first.
// Break: owner_left_elsewhere answering a dead owner.
TEST_F(MissionBelongings, a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead)
{
    GameWorld& middle = add_level(2);
    GameWorld& bottom = add_level(3);
    stack(root(), middle);
    stack(middle, bottom);
    hold_open();
    paint(root(), 8, 8, PIX_AIR);
    // He flees his bomb (a thief with no seat does): wherever he walks in the
    // middle level, he hangs over air until he falls on.
    for (int cx = 4; cx <= 12; ++cx)
        for (int cy = 4; cy <= 12; ++cy)
            paint(middle, cx, cy, PIX_AIR);
    walker* thief = hero(root(), FAMILY_THIEF, 8, 8, 10, 400.0f);
    thief->stats()->set_hitpoints(3.0f);
    walker* near_foe = body(root(), FAMILY_SOLDIER, 1, 8, 8, 1);
    walker* far_foe = body(root(), FAMILY_SOLDIER, 1, 8, 8, 1);
    walker* mate = body(root(), FAMILY_SOLDIER, 0, 8, 8, 1);
    near_foe->setxy(static_cast<short>(thief->xpos() + 9), static_cast<short>(thief->ypos() - 5));
    far_foe->setxy(static_cast<short>(thief->xpos() - 40), thief->ypos());
    mate->setxy(static_cast<short>(thief->xpos() - 9), static_cast<short>(thief->ypos() + 5));
    for (walker* f : {near_foe, far_foe, mate})
    {
        f->stats()->set_max_hitpoints(1000.0f);
        f->stats()->set_hitpoints(1000.0f);
    }
    const Cast dropped = cast(thief, 1, false);
    ASSERT_TRUE(dropped.ok) << dropped.reason;
    ASSERT_EQ(1u, live_in(root(), Order::FX, FAMILY_BOMB).size());
    walker* bomb = live_in(root(), Order::FX, FAMILY_BOMB).front();

    ASSERT_TRUE(tick_until([&] { return thief->dead(); }, 12)) << "the second level of the fall kills him";
    ASSERT_EQ(&bottom, where(thief));
    ASSERT_FALSE(bomb->dead()) << "before the bomb blows";
    bomb->set_ani_type(ANI_WALK);  // the fuse runs out on the next tick

    tick();
    const std::vector<walker*> blasts = live_in(root(), Order::FX, FAMILY_EXPLOSION);
    ASSERT_EQ(1u, blasts.size()) << "the bomb blows";
    walker* blast = blasts.front();
    EXPECT_EQ(1, blast->stats()->level()) << "the bomb's own level";
    EXPECT_LE(blast->distance_to_ob(near_foe), 19);
    EXPECT_GT(blast->distance_to_ob(far_foe), 19);
    ASSERT_LE(blast->distance_to_ob(mate), 19) << "in the bomb's own reach, as the near foe";
    ASSERT_TRUE(tick_until([&] { return blast->dead(); }, 40));
    EXPECT_LT(near_foe->stats()->hitpoints(), 1000.0f);
    EXPECT_FLOAT_EQ(1000.0f, far_foe->stats()->hitpoints()) << "its own reach";
    EXPECT_FLOAT_EQ(1000.0f - near_foe->stats()->hitpoints(), 1000.0f - mate->stats()->hitpoints())
        << "in full: a dead thief has no side";
}

// An archer of level 10 looses an EXPLODING BOLT at a foe and takes a stair
// before it lands. The bolt flies on in the level he left and blows on that
// foe: the blast is his (it remembers him), it reaches with his level (55
// px, not the bolt's own 19), and the weak foe it kills out there is his
// kill.
// Break: made_for_left_owner answering nil without naming the owner (the
// blast is the bolt's: its own level and reach, and once the bolt is gone it
// pays nobody).
TEST_F(MissionBelongings, an_archers_exploding_bolt_left_behind_blows_with_his_reach_and_pays_him)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* archer = hero(root(), FAMILY_ARCHER, 8, 8, 10, 400.0f);
    archer->myguy->kills = 0;
    archer->set_lastx(1.0f);
    archer->set_lasty(0.0f);
    walker* struck = body(root(), FAMILY_SOLDIER, 1, 12, 8, 1);
    struck->stats()->set_max_hitpoints(10000.0f);
    struck->stats()->set_hitpoints(10000.0f);
    walker* weak = body(root(), FAMILY_SOLDIER, 1, 11, 6, 1);
    weak->stats()->set_max_hitpoints(1.0f);
    weak->stats()->set_hitpoints(1.0f);
    weak->stats()->set_armor(0.0f);  // any blow kills
    const Cast loosed = cast(archer, 3, false);
    ASSERT_TRUE(loosed.ok) << loosed.reason;
    ASSERT_EQ(1u, live_in(root(), Order::Weapon, FAMILY_FIRE_ARROW).size());
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(archer));
    ASSERT_EQ(1u, live_in(root(), Order::Weapon, FAMILY_FIRE_ARROW).size()) << "the bolt flies on";

    walker* blast = nullptr;
    ASSERT_TRUE(tick_until(
        [&] {
            const std::vector<walker*> b = live_in(root(), Order::FX, FAMILY_EXPLOSION);
            blast = b.empty() ? nullptr : b.front();
            return blast != nullptr;
        },
        20))
        << "the bolt blows on the foe";
    EXPECT_EQ(10, blast->stats()->level()) << "with his level";
    EXPECT_EQ(nullptr, blast->owner());
    EXPECT_EQ(archer->entity_id(), blast->remembered_owner_id()) << "and it is his";
    EXPECT_GT(blast->distance_to_ob(weak), 19);
    EXPECT_LE(blast->distance_to_ob(weak), 55);
    ASSERT_FALSE(weak->dead());
    ASSERT_EQ(0, archer->myguy->kills);
    ASSERT_TRUE(tick_until([&] { return blast->dead(); }, 40));
    EXPECT_TRUE(weak->dead()) << "his reach";
    EXPECT_FALSE(struck->dead());
    EXPECT_EQ(1, archer->myguy->kills) << "his kill";
}

// A thief of level 10 lays a mine and takes a stair. A foe steps on it in
// the level he left: the mine blows, and the poison puff it leaves (a mine of
// level 7 and up does) is his: it remembers him, and a foe it kills once the
// blast is over is his kill.
// Break: made_for_left_owner answering nil without naming the owner (the
// puff is the mine's, and once the mine is gone it pays nobody).
TEST_F(MissionBelongings, a_kill_by_the_puff_of_a_mine_left_behind_pays_its_thief)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* thief = hero(root(), FAMILY_THIEF, 8, 8, 10, 1000.0f);
    seat(thief);
    thief->myguy->kills = 0;
    const int mine = fx_family("core:mine");
    const Cast laid = cast(thief, 1, true);
    ASSERT_TRUE(laid.ok) << laid.reason;
    ASSERT_EQ(1u, live_in(root(), Order::FX, mine).size());
    walker* m = live_in(root(), Order::FX, mine).front();
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(thief));
    ASSERT_FALSE(m->dead());
    paint(root(), 8, 8, PIX_GRASS1);  // the foe steps on ground, not on the stair

    walker* tripper = body(root(), FAMILY_SOLDIER, 1, 0, 0, 1);
    tripper->stats()->set_max_hitpoints(10000.0f);
    tripper->stats()->set_hitpoints(10000.0f);
    tripper->setxy(m->xpos(), m->ypos());
    walker* puff = nullptr;
    ASSERT_TRUE(tick_until(
        [&] {
            const std::vector<walker*> p = live_in(root(), Order::FX, FAMILY_CLOUD);
            puff = p.empty() ? nullptr : p.front();
            return puff != nullptr;
        },
        4))
        << "the mine blows and leaves its puff";
    EXPECT_EQ(nullptr, puff->owner());
    EXPECT_EQ(thief->entity_id(), puff->remembered_owner_id()) << "the puff is his";

    ASSERT_TRUE(tick_until([&] { return live_in(root(), Order::FX, FAMILY_EXPLOSION).empty(); }, 10))
        << "the blast is over";
    ASSERT_FALSE(puff->dead()) << "the puff outlasts it";
    ASSERT_EQ(0, thief->myguy->kills);
    walker* weak = body(root(), FAMILY_SOLDIER, 1, 0, 0, 1);
    weak->stats()->set_max_hitpoints(1.0f);
    weak->stats()->set_hitpoints(1.0f);
    weak->stats()->set_armor(0.0f);  // any blow kills
    weak->setxy(static_cast<short>(puff->xpos() + puff->sizex() / 2 - weak->sizex() / 2),
                static_cast<short>(puff->ypos() + puff->sizey() / 2 - weak->sizey() / 2));
    ASSERT_TRUE(tick_until([&] { return weak->dead(); }, 6)) << "the puff kills it";
    EXPECT_EQ(1, thief->myguy->kills) << "his kill";
}

// --- Caps count the whole mission ----------------------------------------------

// A captain calls his full warband (six grunts) and drops through a hole the
// grunts cannot follow. In the level below WARBAND is refused: his six still
// stand in the level above.
// Break: og.owned counting only the things that point at him.
TEST_F(MissionBelongings, a_captain_with_a_full_warband_in_another_level_is_refused_a_second)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    walker* captain = hero(root(), FAMILY_BIG_ORC, 8, 8, 6, 1000.0f);
    seat(captain);
    for (int i = 0; i < 3; ++i)
    {
        const Cast called = cast(captain, 4, true);
        ASSERT_TRUE(called.ok) << called.reason;
        tick();
    }
    ASSERT_EQ(6u, live_in(root(), Order::Living, FAMILY_ORC).size()) << "a full warband";
    paint(root(), 8, 8, PIX_AIR);
    tick();
    ASSERT_EQ(&lower, where(captain));
    paint(root(), 8, 8, PIX_GRASS1);  // the grunts walk to where he stood: ground again
    tick(12);
    ASSERT_EQ(6u, live_in(root(), Order::Living, FAMILY_ORC).size()) << "they stay above";

    const float mp = captain->stats()->magicpoints();
    press_special(4, true);
    EXPECT_TRUE(live_in(lower, Order::Living, FAMILY_ORC).empty()) << "no second warband";
    EXPECT_GE(captain->stats()->magicpoints(), mp) << "the refusal is free";
}

// A thief lays his three mines and takes a stair: in the new level MINE is
// refused, his three still wait in the level he left.
// Break: kit_thief counting only the mines that point at him.
TEST_F(MissionBelongings, a_thief_with_its_mines_in_another_level_lays_no_fresh_one)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* thief = hero(root(), FAMILY_THIEF, 8, 8, 4, 1000.0f);
    seat(thief);
    const int mine = fx_family("core:mine");
    for (int i = 0; i < 3; ++i)
    {
        const Cast laid = cast(thief, 1, true);
        ASSERT_TRUE(laid.ok) << laid.reason;
    }
    ASSERT_EQ(3u, live_in(root(), Order::FX, mine).size());
    paint(root(), 8, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(thief));
    tick(4);

    const float mp = thief->stats()->magicpoints();
    press_special(1, true);
    EXPECT_TRUE(live_in(upper, Order::FX, mine).empty()) << "no fresh mine";
    EXPECT_EQ(3u, live_in(root(), Order::FX, mine).size()) << "his three still wait";
    EXPECT_GE(thief->stats()->magicpoints(), mp) << "the refusal is free";
}

// A skeleton of level 1 keeps two walls (six segments). It raises two walls,
// goes down a stair, raises one below and comes back up another stair. Its
// walls above are its own again the moment it arrives: BONE STORM, pressed on
// its first tick back, shatters them (and only them: the one below stands).
// Then the wall below counts toward its cap: it raises two new walls here,
// and the second stands whole while the first gives up every segment past
// six with the three below; the one below never falls from here.
// Break: Mission::move without take_up_on_arrival (on its first tick back
// the walls are not yet its own: NO WALL STANDING).
TEST_F(MissionBelongings, a_skeleton_that_leaves_and_returns_can_shatter_its_walls_and_they_count_toward_its_cap)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    const int wall = weapon_family("core:bone_wall");
    walker* s = hero(root(), FAMILY_SKELETON, 8, 8, 1, 1000.0f);
    seat(s);
    const auto ids_of = [&](const GameWorld& level) {
        std::vector<std::uint32_t> ids;
        for (walker* w : live_in(level, Order::Weapon, wall))
            ids.push_back(w->entity_id());
        return ids;
    };
    const auto standing = [&](const GameWorld& level, const std::vector<std::uint32_t>& ids) {
        int n = 0;
        for (std::uint32_t id : ids)
        {
            const walker* w = level.find_by_id(id);
            n += (w != nullptr && !w->dead()) ? 1 : 0;
        }
        return n;
    };
    s->set_curdir(static_cast<signed char>(FACE_UP));
    const Cast up = cast(s, 3, false);
    ASSERT_TRUE(up.ok) << up.reason;
    s->set_curdir(static_cast<signed char>(FACE_DOWN));
    const Cast down = cast(s, 3, false);
    ASSERT_TRUE(down.ok) << down.reason;
    const std::vector<std::uint32_t> above = ids_of(root());
    ASSERT_EQ(6u, above.size());

    paint(root(), 8, 8, PIX_ZSTAIR_DOWN);
    paint(lower, 11, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&lower, where(s));
    tick(12);
    press_special(3, false);
    const std::vector<std::uint32_t> below = ids_of(lower);
    ASSERT_EQ(3u, below.size()) << "a wall below";
    EXPECT_EQ(6, standing(root(), above)) << "three below and six above: none here was older";
    ASSERT_TRUE(tick_until(
        [&] {
            step({InputAction::MoveRight});
            return where(s) == &root();
        },
        40))
        << "it walks to the stair up and comes back";

    press_special(3, true);
    EXPECT_EQ(0, standing(root(), above)) << "BONE STORM shatters its walls here";
    EXPECT_EQ(3, standing(lower, below)) << "and only here";

    tick(30);
    step({InputAction::MoveUp});
    press_special(3, false);
    std::vector<std::uint32_t> first;
    for (std::uint32_t id : ids_of(root()))
        first.push_back(id);
    ASSERT_EQ(3u, first.size());
    tick(30);
    step({InputAction::MoveDown});
    step({InputAction::MoveDown});
    press_special(3, false);
    std::vector<std::uint32_t> second;
    for (std::uint32_t id : ids_of(root()))
        if (std::find(first.begin(), first.end(), id) == first.end())
            second.push_back(id);
    ASSERT_FALSE(second.empty()) << "a second wall rises";
    const int segments = static_cast<int>(second.size());
    EXPECT_EQ(segments, standing(root(), second)) << "the new wall stands whole";
    EXPECT_EQ(3 - segments, standing(root(), first))
        << "three below count: the older wall here gives up what is past six";
    EXPECT_EQ(3, standing(lower, below)) << "the one below never falls from here";
}

// A captain plants his banner, goes down a stair and comes back up another.
// On his first tick back he plants a second on a fresh corpse: the first
// comes down, one banner stands.
// Break: live_banner scanning the weapon list for the banners that point at
// him.
TEST_F(MissionBelongings, a_captain_who_returns_to_his_banner_does_not_stand_a_second)
{
    GameWorld& lower = add_level(2);
    stack(root(), lower);
    hold_open();
    const int banner = weapon_family("core:war_banner");
    walker* captain = hero(root(), FAMILY_BIG_ORC, 8, 8, 6, 1000.0f);
    seat(captain);
    const auto stain_at = [&](int cx, int cy) {
        walker* stain = root().add_fx_ob(Order::Treasure, FAMILY_STAIN);
        ASSERT_NE(nullptr, stain);
        stain->set_team_num(1);
        stain->set_dead(0);
        stain->setxy(px(cx), px(cy));
        stain->stats()->set_old_family(FAMILY_SOLDIER);
        stain->stats()->set_level(3);
    };
    stain_at(8, 8);
    const Cast planted = cast(captain, 4, false);
    ASSERT_TRUE(planted.ok) << planted.reason;
    const std::vector<walker*> first = live_in(root(), Order::Weapon, banner);
    ASSERT_EQ(1u, first.size());
    const std::uint32_t first_id = first[0]->entity_id();
    stain_at(11, 8);

    paint(root(), 8, 8, PIX_ZSTAIR_DOWN);
    paint(lower, 11, 8, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&lower, where(captain));
    tick(12);
    ASSERT_TRUE(tick_until(
        [&] {
            step({InputAction::MoveRight});
            return where(captain) == &root();
        },
        40))
        << "he walks to the stair up and comes back";

    captain->set_current_special(4);
    step({InputAction::Special});
    const std::vector<walker*> now = live_in(root(), Order::Weapon, banner);
    ASSERT_EQ(1u, now.size()) << "one banner stands";
    EXPECT_NE(first_id, now[0]->entity_id()) << "the new one";
    EXPECT_EQ(captain, now[0]->owner());
}

// --- A hidden walker never moves on its own ---------------------------------------

namespace {

// A computer-run ghost of level 7 standing on a stair up, a weaker orc on
// guard beside it, in a two-level mission held open by a foe in a sleeping
// third level; the entry level's random stream starts at `seed`.
struct GhostOnAStair
{
    TestGameWorld tw;
    GameWorld* upper = nullptr;
    walker* ghost = nullptr;
    walker* host = nullptr;

    explicit GhostOnAStair(std::uint32_t seed) : tw(1)
    {
        GameWorld& root = tw.world();
        root.new_specials = 1;
        root.my_team = 0;
        og::mission::Mission& mission = og::mission::make_root(root);
        for (int id : {2, 99})
        {
            auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(id) * 977u);
            level->clear();
            level->create_new_grid();
            level->id = id;
            GameWorld* added = mission.add_level(std::move(level));
            if (id == 2)
                upper = added;
            else
            {
                MissionLevelScope in_level(*added);
                walker* foe = added->add_ob(Order::Living, FAMILY_SOLDIER);
                foe->set_team_num(1);
                foe->setxy(px(20), px(20));
            }
        }
        upper->below_link = GameWorld::StackLink{static_cast<short>(root.id), 0, 0};
        root.above_link = GameWorld::StackLink{static_cast<short>(upper->id), 0, 0};
        ghost = root.add_ob(Order::Living, FAMILY_GHOST);
        ghost->set_team_num(0);
        ghost->set_real_team_num(255);
        ghost->setxy(64, 64);
        ghost->stats()->set_level(7);
        ghost->stats()->set_max_hitpoints(100.0f);
        ghost->stats()->set_hitpoints(100.0f);
        ghost->stats()->set_max_magicpoints(100.0f);
        ghost->stats()->set_magicpoints(100.0f);
        ghost->set_act_type(ACT_RANDOM);
        host = root.add_ob(Order::Living, FAMILY_ORC);
        host->set_team_num(1);
        host->set_real_team_num(255);
        host->setxy(80, 64);
        host->stats()->set_level(1);
        host->stats()->set_max_hitpoints(140.0f);
        host->stats()->set_hitpoints(140.0f);
        host->set_act_type(ACT_GUARD);
        root.grid.data[static_cast<std::size_t>(4 + 4 * root.grid.w)] = PIX_ZSTAIR_UP;
        root.rng_.state_ = seed;
    }

    // The ghost queued the stair's move and possessed, both in the first tick.
    bool both_in_one_tick()
    {
        tw.world().tick();
        return ghost->possess_link() != 0 &&
               og::mission::make_root(tw.world()).last_outcome(ghost->entity_id()) !=
                   TransferOutcome::None;
    }
};

}  // namespace

// A ghost on a stair queues the stair's move at the top of its turn and, in
// the same turn, possesses the orc beside it. Hidden in its host, its move
// is dropped at the end of the tick: it stays with its host, in its host's
// level, and goes on riding it.
// Break: Mission::apply moving a hidden walker.
TEST(MissionBelongingsGhost, a_ghost_that_queues_a_stair_move_and_possesses_in_the_same_tick_stays_with_its_host)
{
    og::test::ScopedPackStoreState pack_store_restore;
    og::test::ScopedHookFailureGuard hook_failures;
    std::uint32_t seed = 0;
    for (std::uint32_t s = 1; s <= 3000 && seed == 0; ++s)
    {
        GhostOnAStair scene(s);
        if (scene.both_in_one_tick())
            seed = s;
    }
    ASSERT_NE(0u, seed) << "no seed in 3000 lets the ghost possess on its stair";

    GhostOnAStair scene(seed);
    ASSERT_TRUE(scene.both_in_one_tick());
    GameWorld& root = scene.tw.world();
    EXPECT_EQ(TransferOutcome::Dropped,
              og::mission::make_root(root).last_outcome(scene.ghost->entity_id()))
        << "the hidden mover's move is dropped";
    EXPECT_EQ(&root, og::mission::level_of(*scene.ghost));
    EXPECT_TRUE(scene.ghost->hidden());
    EXPECT_EQ(scene.ghost->entity_id(), scene.host->possess_link());
    for (int t = 0; t < 20; ++t)
    {
        root.tick();
        ASSERT_EQ(&root, og::mission::level_of(*scene.ghost)) << "tick " << t;
        ASSERT_EQ(scene.host->entity_id(), scene.ghost->possess_link()) << "tick " << t;
    }
    EXPECT_EQ(0u, hook_failures.count()) << hook_failures.message();
}

// --- A follower follows again ------------------------------------------------------

// The hero yells, his fighter follows; he takes a door pad to a level with
// no foe. The fighter walks after him and takes him up again with a FOLLOW
// order: it walks to him and lets go, as after a Yell. The next Yell
// gathers it again.
// Break: follow_memory without the FOLLOW order (the fighter keeps the
// leader for good and the Yell passes it over).
TEST_F(MissionBelongings, a_follower_that_rejoins_its_leader_in_a_level_with_no_foe_follows_and_answers_the_next_yell)
{
    GameWorld& other = add_level(2);
    hold_open();
    const auto pad = [](GameWorld& level, short x, short y, int destination) {
        MissionLevelScope in_level(level);
        walker* p = level.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        EXPECT_NE(nullptr, p);
        p->setxy(x, y);
        p->stats()->set_level(static_cast<short>(destination));
    };
    pad(root(), 120, 120, 2);
    pad(other, 200, 200, 1);
    walker* leader = hero(root(), FAMILY_SOLDIER, 0, 0, 4, 0.0f);
    leader->setxy(96, 120);
    seat(leader);
    walker* fighter = body(root(), FAMILY_SOLDIER, 0, 20, 20, 4, 0.0f, ACT_RANDOM);

    step({InputAction::Yell});
    ASSERT_EQ(leader, fighter->leader()) << "the Yell gathers it";
    ASSERT_TRUE(tick_until(
        [&] {
            step({InputAction::MoveRight});
            return where(leader) == &other;
        },
        20))
        << "he walks onto the pad";
    EXPECT_EQ(leader->entity_id(), fighter->remembered_leader_id());
    EXPECT_TRUE(fighter->remembered_follow()) << "it was following when he left";

    ASSERT_TRUE(tick_until([&] { return fighter->leader() == leader; }, 1500))
        << "it walks after him and takes him up again";
    ASSERT_EQ(&other, where(fighter));
    ASSERT_FALSE(fighter->stats()->commands.empty());
    EXPECT_EQ(COMMAND_FOLLOW, fighter->stats()->commands.front().commandtype)
        << "with a FOLLOW order";
    ASSERT_TRUE(tick_until([&] { return fighter->leader() == nullptr; }, 120))
        << "it walks to him and lets go";

    // Its FOLLOW order runs out; then the hero yells and the fighter answers:
    // it has a FOLLOW order again.
    const auto following = [&] {
        const auto& orders = fighter->stats()->commands;
        return !orders.empty() && orders.front().commandtype == COMMAND_FOLLOW;
    };
    ASSERT_TRUE(tick_until([&] { return !following(); }, 150)) << "the order runs out";
    ASSERT_EQ(nullptr, fighter->leader());
    step({InputAction::Yell});
    EXPECT_TRUE(following()) << "the next Yell gathers it";
}

// The hero yells and a computer-run ghost follows him. The ghost possesses a
// weak orc and rides it, hidden. The hero takes a stair: the ghost, hidden in
// the orc below, remembers him as the leader it lost. Then the orc takes the
// stair and carries the ghost into the hero's level. A hidden rider takes no
// turn, so only the move can give the ghost its leader back: he is its
// leader from the tick it lands, and stays so while it rides. The orc
// remembered nobody and is left as it was.
// Break: Mission::move not taking up what the move brings into one level for
// the rider (the ghost keeps him only as a memory for as long as it rides).
TEST_F(MissionBelongings, a_ghost_riding_a_host_into_its_leaders_level_follows_him_from_the_tick_it_lands)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* leader = hero(root(), FAMILY_SOLDIER, 20, 20, 4, 0.0f);
    seat(leader);
    walker* ghost = body(root(), FAMILY_GHOST, 0, 8, 8, 7, 400.0f, ACT_RANDOM);

    step({InputAction::Yell});
    ASSERT_EQ(leader, ghost->leader()) << "the Yell gathers the ghost";

    walker* host = body(root(), FAMILY_ORC, 1, 8, 8, 1, 0.0f, ACT_GUARD);  // no seat drives it
    host->setxy(static_cast<short>(ghost->xpos() + 20), ghost->ypos());
    host->stats()->set_hitpoints(20.0f);
    const Cast rode = cast(ghost, 3, false);
    ASSERT_TRUE(rode.ok) << rode.reason;
    ASSERT_EQ(host->entity_id(), ghost->possess_link()) << "the ghost rides the orc";
    ASSERT_TRUE(ghost->hidden());
    ASSERT_EQ(leader, ghost->leader()) << "a possession leaves the rider's leader alone";

    paint_under(root(), leader, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(leader)) << "the hero goes up the stair";
    ASSERT_EQ(&root(), where(ghost));
    ASSERT_EQ(nullptr, ghost->leader());
    ASSERT_EQ(leader->entity_id(), ghost->remembered_leader_id())
        << "the ghost left below remembers the hero";

    paint_under(root(), host, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(host)) << "the orc goes up the stair";
    ASSERT_EQ(&upper, where(ghost)) << "carrying the ghost";
    ASSERT_TRUE(ghost->hidden());
    EXPECT_EQ(leader, ghost->leader()) << "the hero leads the ghost from the tick it lands";
    EXPECT_EQ(0u, ghost->remembered_leader_id());
    EXPECT_EQ(nullptr, host->leader()) << "the orc remembered nobody";
    EXPECT_EQ(0u, host->remembered_leader_id());

    tick(5);
    ASSERT_EQ(host->entity_id(), ghost->possess_link()) << "still riding";
    EXPECT_EQ(leader, ghost->leader()) << "and still led by him";
}

// A seated ghost yells and a fighter of its side, on guard, follows it. The
// ghost possesses a weak orc and rides it, hidden; the seat drives the orc.
// The fighter takes a stair alone: in the level above it remembers the ghost
// as the leader it lost. Then the orc takes the stair and carries the ghost
// into the fighter's level. The move takes up for the rider what it takes up
// for the host, so the ghost leads the fighter from the tick it lands, before
// the seat's next input and the fighter's next turn. The orc remembered
// nobody and nobody remembered it.
// Break: Mission::move taking up for the rider only the leader it remembers
// itself (follow_memory alone): the fighter is still unlinked on that tick.
TEST_F(MissionBelongings, a_ghost_riding_a_host_into_its_followers_level_leads_it_from_the_tick_it_lands)
{
    GameWorld& upper = add_level(2);
    stack(upper, root());
    hold_open();
    walker* ghost = hero(root(), FAMILY_GHOST, 8, 8, 7, 400.0f);
    seat(ghost);
    walker* fighter = body(root(), FAMILY_SOLDIER, 0, 16, 8, 4, 0.0f, ACT_GUARD);

    step({InputAction::Yell});
    ASSERT_EQ(ghost, fighter->leader()) << "the Yell gathers the fighter";

    walker* host = body(root(), FAMILY_ORC, 1, 8, 8, 1, 0.0f, ACT_GUARD);
    host->setxy(static_cast<short>(ghost->xpos() + 20), ghost->ypos());
    host->stats()->set_hitpoints(20.0f);
    const Cast rode = cast(ghost, 3, false);
    ASSERT_TRUE(rode.ok) << rode.reason;
    ASSERT_EQ(host->entity_id(), ghost->possess_link()) << "the ghost rides the orc";
    ASSERT_TRUE(ghost->hidden());
    ASSERT_EQ(0, host->user()) << "the seat drives the orc";
    ASSERT_EQ(ghost, fighter->leader()) << "a possession leaves the follower's leader alone";

    paint_under(root(), fighter, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(fighter)) << "the fighter goes up the stair";
    ASSERT_EQ(&root(), where(host));
    ASSERT_EQ(nullptr, fighter->leader());
    ASSERT_EQ(ghost->entity_id(), fighter->remembered_leader_id())
        << "the fighter above remembers the ghost";

    paint_under(root(), host, PIX_ZSTAIR_UP);
    tick();
    ASSERT_EQ(&upper, where(host)) << "the orc goes up the stair";
    ASSERT_EQ(&upper, where(ghost)) << "carrying the ghost";
    ASSERT_TRUE(ghost->hidden());
    EXPECT_EQ(ghost, fighter->leader()) << "the ghost leads the fighter from the tick it lands";
    EXPECT_EQ(0u, fighter->remembered_leader_id());
    EXPECT_EQ(nullptr, host->leader()) << "the orc remembered nobody";
    EXPECT_EQ(0u, host->remembered_leader_id());
}
