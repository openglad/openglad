/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The team across the levels of a mission (og::mission,
// docs/multi-level-design.md): a seat runs in the level its hero stands in
// and looks for a body in every level; the team enters every level through
// one start rule; respawns, the protected-character search, the foe count,
// the roster fold and the win shares cover the whole mission, and so do the
// HUD's waiting foes and the foes the attract demo reads.

#include "../level_move_events.h"
#include "../test_game_world_fixture.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/respawn/respawn_state.h>
#include <openglad/gameplay/sim_control_policy.h>
#include <openglad/gameplay/sim_input_handler.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/team_start.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/platform/demo_foes.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/progression.h>
#include <openglad/resources/save_data.h>
#include <openglad/resources/win_shares.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The results screen's foe count, the HUD's team count and its pending-foe
// count (non-static for their tests).
int get_num_foes(LevelRuntimeData& level, short viewer_team);
short remaining_team_in(const GameWorld& world, char myteam);
void pending_hostile_wave_counts(const GameWorld& world, walker* viewer,
                                 short& pending, short& pending_respawn,
                                 std::uint32_t& next_wake_ticks,
                                 bool& counts_down);

namespace {

using og::mission::MissionLevelScope;
using og::team_start::MarkerChoice;
using og::team_start::StartSpot;
using og::team_start::TeamStart;

loader& team_test_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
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

walker* alive_of_family(const GameWorld& level, int family, int team)
{
    for (const auto& uptr : level.oblist)
    {
        walker* w = uptr.get();
        if (w != nullptr && !w->dead() && w->query_order() == Order::Living &&
            w->family() == family && w->team_num() == static_cast<unsigned char>(team))
            return w;
    }
    return nullptr;
}

int save_all_losses(const TestGameWorld& tw)
{
    int n = 0;
    for (const auto& ev : tw.events.events())
    {
        if (ev.kind == og::sim::EventKind::EndGame &&
            ev.a == static_cast<std::uint32_t>(SCEN_TYPE_SAVE_ALL))
            ++n;
    }
    return n;
}

class MissionTeam : public ::testing::Test
{
protected:
    TestGameWorld tw{1};

    MissionTeam()
    {
        // The loader's walkers (sizes, stats) in the root; every level added
        // later takes the root's factories.
        loader* game_loader = &team_test_loader();
        root().entity_factory = [game_loader](Order order, std::int32_t family) {
            return game_loader->create_walker_owned(order, family);
        };
        root().entity_configurator = [game_loader](walker& entity, Order order,
                                                   std::int32_t family) -> const PixieData* {
            game_loader->set_walker(&entity, order, family);
            return game_loader->graphics_for(entity.query_order(), entity.family());
        };
        root().entity_derived_stats = [game_loader](walker* entity, Order order,
                                                    std::int32_t family) {
            if (entity != nullptr)
                game_loader->set_derived_stats(entity, order, family);
        };
        root().my_team = 0;
    }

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

    // A stationary Living of `team` at (x, y) in `level`.
    walker* living(GameWorld& level, int team, short x, short y, int family = FAMILY_SOLDIER)
    {
        MissionLevelScope in_level(level);
        walker* w = level.add_ob(Order::Living, family);
        EXPECT_NE(nullptr, w);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_real_team_num(255);
        w->set_act_type(ACT_CONTROL);
        w->setxy(x, y);
        return w;
    }

    // A hero (a character record `guy_id`, owned by player `owner`).
    walker* hero(GameWorld& level, int team, short x, short y, int guy_id,
                 std::uint8_t owner = guy::kNoOwner)
    {
        walker* w = living(level, team, x, y);
        w->set_owned_myguy(std::make_unique<guy>(FAMILY_SOLDIER));
        w->myguy->id = guy_id;
        w->myguy->owner_player_index = owner;
        return w;
    }

    // A team start marker of `team` at (x, y) in `level`.
    walker* marker(GameWorld& level, int team, short x, short y)
    {
        MissionLevelScope in_level(level);
        walker* m = level.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
        EXPECT_NE(nullptr, m);
        m->setxy(x, y);
        m->set_team_num(static_cast<unsigned char>(team));
        return m;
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

    void tick(int count = 1)
    {
        for (int i = 0; i < count; ++i)
            root().tick();
    }

    // Classic respawns on (`mode`), a 12-tick delay; set before any level is
    // added, so every level takes the settings.
    void respawns(short mode)
    {
        root().respawn_mode = mode;
        root().ctf_requested_respawn_ticks = 12;
    }

    static void tile(GameWorld& level, int cx, int cy, unsigned char t)
    {
        level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)] = t;
    }

    // `upper` lies over `lower`, tile over tile.
    static void stack(GameWorld& upper, GameWorld& lower)
    {
        upper.below_link = GameWorld::StackLink{static_cast<short>(lower.id), 0, 0};
        lower.above_link = GameWorld::StackLink{static_cast<short>(upper.id), 0, 0};
    }

    // An archer of team 0 posted at (x, y) of `level` that holds its post: it
    // shoots every foe of its level and never walks.
    walker* sentry(GameWorld& level, short x, short y)
    {
        walker* g = living(level, 0, x, y, FAMILY_ARCHER);
        g->set_act_type(ACT_GUARD);
        g->set_guard_hold_post(true);
        return g;
    }

    // A foe of team 1 at its post (x, y) in `level`, as a level file places
    // one: a bot whose spawn point is where it stands, with the level byte 0
    // the file gives; it has one hit point left.
    walker* placed_foe(GameWorld& level, short x, short y)
    {
        walker* f = living(level, 1, x, y);
        f->set_act_type(ACT_RANDOM);
        f->set_spawn_point(x, y, 0);
        f->stats()->set_hitpoints(1.0f);
        return f;
    }

    // Ticks until `done` holds, at most `limit` ticks; true when it held.
    template <typename Done>
    bool tick_until(Done done, int limit)
    {
        for (int i = 0; i < limit && !done(); ++i)
            tick();
        return done();
    }

    // A live blood stain of `team` in `level`.
    static bool live_stain(const GameWorld& level, int team)
    {
        return std::any_of(level.fxlist.begin(), level.fxlist.end(), [team](const auto& uptr) {
            return !uptr->dead() && uptr->query_order() == Order::Treasure &&
                   uptr->family() == FAMILY_STAIN &&
                   uptr->team_num() == static_cast<unsigned char>(team);
        });
    }
};

InputState holding(InputAction action)
{
    InputState input;
    input.clear();
    input.players[0].held[static_cast<int>(action)] = true;
    return input;
}

PlayerInput pressing(InputAction action)
{
    PlayerInput pi;
    pi.pressed[static_cast<int>(action)] = true;
    pi.held[static_cast<int>(action)] = true;
    return pi;
}

} // namespace

// --- A seat in the level of its hero -----------------------------------------

// A seat's hero stands in an interior level: the server runs the seat's input
// in that level, so the hero walks on the interior's map and never lands on
// the entry level's.
// Break: apply_polled_inputs without its LevelScopeInMission (the hero
// registers on the entry level's map).
TEST_F(MissionTeam, a_seat_whose_hero_stands_in_an_interior_level_moves_it)
{
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(inner, 0, 320, 320, 41, 0);
    tick(); // the interior wakes; the level has started
    ASSERT_TRUE(mission().awake(1));

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    server.bind_player(peer, 0u, 0, h);
    ASSERT_EQ(h, server.player_control(0));

    const InputState right = holding(InputAction::MoveRight);
    for (int i = 0; i < 6; ++i)
    {
        client->send_input(peer, std::make_shared<InputState>(right), root().tick_count_ + 1u);
        server.step();
    }

    EXPECT_GT(h->xpos(), 320) << "the seat's input walks the hero";
    EXPECT_EQ(&inner, og::mission::level_of(*h));
    EXPECT_TRUE(on_map(inner, h)) << "the hero walks on the interior's map";
    EXPECT_FALSE(on_map(root(), h)) << "and never on the entry level's";
    EXPECT_EQ(server.player_control(0), h);
}

// Switch Character with nobody else in the seat's level takes a teammate in
// another level, in either direction. A teammate after the hero in the seat's
// level's list comes before the other levels, and from that teammate the ring
// goes on into the interior rather than back round the seat's level to the
// hero. The new body takes the seat and spends the tick on the change.
// Break: sim_switch_control cycling only the seat's level (sim_cycle_next_character).
TEST_F(MissionTeam, switch_character_crosses_to_another_level_when_the_own_level_has_nobody)
{
    GameWorld& inner = add_level(2);
    walker* a = hero(root(), 0, 320, 320, 41);
    walker* b = living(inner, 0, 400, 400);
    b->set_act_type(ACT_RANDOM);
    b->set_curdir(static_cast<signed char>(FACE_RIGHT)); // a step right would move it at once

    for (const bool reverse : {false, true})
    {
        SCOPED_TRACE(reverse);
        a->set_user(0);
        a->set_act_type(ACT_CONTROL);
        b->set_user(-1);
        walker* control = a;
        SimInputDebounce debounce{};
        PlayerInput pi = pressing(InputAction::SwitchChar);
        if (reverse)
            pi.held[static_cast<int>(InputAction::Shift)] = true;
        pi.held[static_cast<int>(InputAction::MoveRight)] = true;
        (void)sim_process_player_input(pi, control, root(), 0, 0, debounce, &tw.events);

        EXPECT_EQ(b, control) << "the teammate in the interior takes the seat";
        EXPECT_EQ(0, b->user());
        EXPECT_EQ(-1, a->user()) << "the hero left behind goes back to its AI";
        EXPECT_EQ(400, b->xpos()) << "the change spends the tick: no step";
        EXPECT_TRUE(on_map(inner, b));
        EXPECT_FALSE(on_map(root(), b));
    }

    // A teammate after the hero in the seat's level comes first; from it the
    // ring goes on into the interior, not back round to the hero.
    walker* c = living(root(), 0, 200, 200);
    c->set_act_type(ACT_RANDOM);
    a->set_user(0);
    a->set_act_type(ACT_CONTROL);
    b->set_user(-1);
    walker* control = a;
    SimInputDebounce debounce{};
    (void)sim_process_player_input(pressing(InputAction::SwitchChar), control, root(),
                                            0, 0, debounce, &tw.events);
    EXPECT_EQ(c, control) << "the rest of the seat's level comes first";
    SimInputDebounce again{};
    (void)sim_process_player_input(pressing(InputAction::SwitchChar), control, root(),
                                            0, 0, again, &tw.events);
    EXPECT_EQ(b, control) << "after the last body of the seat's level the ring enters the interior";
}

// Switch Character with no eligible body in any level keeps the hero: a foe,
// a corpse and a teammate of another team in the interior never qualify.
// Break: sim_cycle_next_character_in_mission taking the first body of the ring
// without asking pred.
TEST_F(MissionTeam, switch_character_with_nobody_in_any_level_keeps_the_hero)
{
    GameWorld& inner = add_level(2);
    walker* a = hero(root(), 0, 320, 320, 41);
    a->set_user(0);
    living(inner, 1, 400, 400);
    walker* corpse = living(inner, 0, 460, 400);
    kill(corpse);
    living(inner, 2, 520, 400);

    walker* control = a;
    SimInputDebounce debounce{};
    (void)sim_process_player_input(pressing(InputAction::SwitchChar), control, root(),
                                            0, 0, debounce, &tw.events);
    EXPECT_EQ(a, control);
    EXPECT_EQ(0, a->user()) << "the hero is taken back under the seat's keys";
    EXPECT_EQ(nullptr, sim_cycle_next_character_in_mission(
                           root(), a, false, [](const walker* w) { return w->team_num() == 7; }));
}

// Switch Character walks the whole mission as one ring (design 7.4): from the
// seat's body on through the rest of its level, then every other level in
// index order from the next one, wrapping, each in list order, and back to
// the seat's level last; Shift walks the same ring backwards. Three levels
// with one body each: the seat reaches all three and comes back. With a
// second body in the seat's level the others are still reached, either way.
// Break: sim_cycle_next_character_in_mission searching the seat's level first
// and then the other levels from the entry level (the seat goes from the
// entry level's body to the next level's and back, and never reaches the
// third level; with two bodies in the seat's level it never leaves it).
TEST_F(MissionTeam, switch_character_walks_the_whole_mission_as_one_ring)
{
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    living(root(), 1, 480, 760);
    walker* a = hero(root(), 0, 320, 320, 41);
    walker* b = living(second, 0, 400, 400);
    walker* c = living(third, 0, 400, 400);

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    server.bind_player(peer, 0u, 0, a);
    ASSERT_EQ(a, server.player_control(0));

    // One press of Switch Character (with Shift when `back`), then a release.
    const auto press = [&](bool back) {
        InputState input;
        input.clear();
        input.players[0] = pressing(InputAction::SwitchChar);
        input.players[0].held[static_cast<int>(InputAction::Shift)] = back;
        client->send_input(peer, std::make_shared<InputState>(input), root().tick_count_ + 1u);
        server.step();
        InputState none;
        none.clear();
        client->send_input(peer, std::make_shared<InputState>(none), root().tick_count_ + 1u);
        server.step();
        return server.player_control(0);
    };

    EXPECT_EQ(b, press(false)) << "from the entry level to the next level";
    EXPECT_EQ(c, press(false)) << "and on to the third";
    EXPECT_EQ(a, press(false)) << "and round to the entry level";
    EXPECT_EQ(c, press(true)) << "Shift: back from the entry level to the last level";
    EXPECT_EQ(b, press(true));
    EXPECT_EQ(a, press(true));
    EXPECT_EQ(0, a->user());
    EXPECT_EQ(-1, b->user());
    EXPECT_EQ(-1, c->user());

    walker* a2 = living(root(), 0, 200, 200);
    a2->set_act_type(ACT_RANDOM);
    EXPECT_EQ(a2, press(false)) << "the rest of the seat's level comes first";
    EXPECT_EQ(b, press(false)) << "then the next level, not back round the seat's level";
    EXPECT_EQ(c, press(false));
    EXPECT_EQ(a, press(false));
    EXPECT_EQ(c, press(true)) << "Shift: the seat's level's bodies before the hero, none, then the last level";
    EXPECT_EQ(b, press(true));
    EXPECT_EQ(a2, press(true)) << "the seat's level's bodies after the hero come last going back";
    EXPECT_EQ(a, press(true));
}

// A seat whose hero lies dead takes a teammate in another level when its own
// level has nobody left, and spends the tick on the change. The teammate
// drops the orders, weapon and leader the AI gave it, as any body a seat
// changes to does.
// Break: the early return after the death claim (the teammate walks in the
// seat's old level that tick); the early return without the clear of a
// changed body (the follow order and the leader stay).
TEST_F(MissionTeam, a_dead_heros_seat_takes_a_teammate_in_another_level)
{
    GameWorld& inner = add_level(2);
    walker* a = hero(root(), 0, 320, 320, 41);
    a->set_user(0);
    kill(a);
    walker* b = hero(inner, 0, 400, 400, 42);
    b->set_curdir(static_cast<signed char>(FACE_RIGHT)); // a step right would move it at once
    walker* lead = living(inner, 0, 600, 600);
    lead->set_act_type(ACT_RANDOM);
    b->set_leader(lead);
    b->stats()->add_command(COMMAND_FOLLOW, 100, 0, 0);
    b->set_default_weapon(static_cast<unsigned short>(FAMILY_KNIFE));
    b->set_current_weapon(static_cast<unsigned short>(FAMILY_ROCK));

    walker* control = a;
    SimInputDebounce debounce{};
    PlayerInput pi;
    pi.held[static_cast<int>(InputAction::MoveRight)] = true;
    const SimInputResult result =
        sim_process_player_input(pi, control, root(), 0, 0, debounce, &tw.events);

    EXPECT_FALSE(result.endgame_requested) << "the team is not wiped";
    ASSERT_EQ(b, control) << "the teammate in the interior takes the seat";
    EXPECT_EQ(0, b->user());
    EXPECT_EQ(ACT_CONTROL, b->act_type());
    EXPECT_EQ(400, b->xpos()) << "the change spends the tick: no step";
    EXPECT_TRUE(on_map(inner, b));
    EXPECT_FALSE(on_map(root(), b));
    EXPECT_TRUE(b->stats()->commands.empty()) << "the follow order is dropped";
    EXPECT_EQ(nullptr, b->leader()) << "and so is the leader";
    EXPECT_EQ(FAMILY_KNIFE, b->current_weapon()) << "the weapon is back to its own";
}

// Under owner-locked control a seat with nobody left in its level takes a
// hero of its own machine in another level, never one of another machine.
// Break: sim_find_next_control_owned's owner-locked passes searching only the
// seat's level.
TEST_F(MissionTeam, an_owner_locked_seat_takes_a_teammate_in_another_level)
{
    std::array<std::uint8_t, og::sim::kPlayerMachineSlots> machines{};
    machines.fill(og::sim::kPlayerMachineNone);
    machines[0] = og::sim::encode_player_machine(0, true);
    machines[1] = og::sim::encode_player_machine(1, true);
    og::sim::set_control_policy(root(), og::sim::kControlPolicyOwnerLocked, machines);
    GameWorld& inner = add_level(2);
    walker* foreign = hero(inner, 0, 300, 300, 51, 1);
    walker* own = hero(inner, 0, 400, 400, 52, 0);

    EXPECT_EQ(own, og::sim::sim_find_next_control_owned(root(), 0, 0))
        << "the seat's own hero in the interior";
    EXPECT_EQ(foreign, og::sim::sim_find_next_control_owned(root(), 0, 1))
        << "the other machine's seat takes its own";
    own->set_user(3);
    EXPECT_EQ(nullptr, og::sim::sim_find_next_control_owned(root(), 0, 0))
        << "never another machine's hero";
}

// In a scripted match a seat reclaims its own fighter in another level,
// whatever team byte it wears, before a team-0 prop of its own level.
// Break: the scripted owner arm searching only the seat's level.
TEST_F(MissionTeam, a_scripted_seat_reclaims_its_own_fighter_in_another_level)
{
    root().type = static_cast<char>(root().type | GameWorld::TYPE_SCRIPTED);
    GameWorld& inner = add_level(2);
    living(root(), 0, 200, 200);
    walker* fighter = hero(inner, 17, 400, 400, 61, 0);

    EXPECT_EQ(fighter, og::sim::sim_find_next_control_owned(root(), 0, 0));
}

// A seat bound in a scripted match takes its own fighter in another level,
// not a team-0 prop of the entry level; the fighter stays where it stands.
// Break: bind_player's owner search and sim_find_next_control_owned's scripted
// arm both searching only the entry level (the prop is bound). Either one
// alone is not enough: bind_player falls back to the other.
TEST_F(MissionTeam, a_scripted_bind_takes_the_seats_own_fighter_in_another_level)
{
    root().type = static_cast<char>(root().type | GameWorld::TYPE_SCRIPTED);
    GameWorld& inner = add_level(2);
    walker* prop = living(root(), 0, 200, 200);
    prop->set_act_type(ACT_RANDOM);
    walker* fighter = hero(inner, 17, 320, 320, 61, 0);
    fighter->set_act_type(ACT_RANDOM);

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    server.bind_player(peer, 0u, 0, nullptr);

    ASSERT_EQ(fighter, server.player_control(0)) << "the seat's own fighter";
    EXPECT_EQ(0, fighter->user());
    EXPECT_EQ(ACT_CONTROL, fighter->act_type());
    EXPECT_EQ(-1, prop->user()) << "the prop stays with its AI";
    EXPECT_EQ(&inner, og::mission::level_of(*fighter)) << "nothing moves: the seat drives it there";
}

// A seat left with no body while a respawn mode runs takes back the walker
// that wears its seat number (a revive leaves it so), in whichever level it
// stands.
// Break: find_match_reclaim_control searching only the entry level (the seat
// finds nobody).
TEST_F(MissionTeam, a_seat_with_no_body_reclaims_its_walker_in_another_level)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* fighter = hero(inner, 0, 320, 320, 41, 0);
    tick();

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    fighter->set_user(0);
    server.bind_player(peer, 0u, 0, nullptr);
    ASSERT_EQ(nullptr, server.player_control(0)) << "nothing unclaimed to bind";

    const InputState right = holding(InputAction::MoveRight);
    client->send_input(peer, std::make_shared<InputState>(right), root().tick_count_ + 1u);
    server.step();

    EXPECT_EQ(fighter, server.player_control(0)) << "the seat takes its walker back";
    EXPECT_EQ(0, root().ending) << "and the team is not wiped";
}

// A spectator's camera follows the heroes of every level: a controlled
// walker in an interior level, the first hero of the mission when the
// entry level only holds troops, and Switch Character across levels.
// Break: follow_level always the world (the cycle from an interior hero
// never leaves the entry level's list).
TEST_F(MissionTeam, a_spectator_follows_heroes_in_every_level)
{
    GameWorld& inner = add_level(2);
    walker* troop = living(root(), 0, 200, 200);
    walker* inside = hero(inner, 0, 400, 400, 41);

    const std::array<std::uint32_t, 1> controlled{inside->entity_id()};
    EXPECT_EQ(inside->entity_id(), og::sim::default_follow_target_id(root(), controlled))
        << "a controlled walker in an interior level is followed";
    EXPECT_EQ(inside->entity_id(), og::sim::default_follow_target_id(root(), {}))
        << "a hero in any level comes before a troop of the entry level";

    walker* outside = hero(root(), 0, 300, 300, 42);
    EXPECT_EQ(inside->entity_id(), og::sim::next_follow_target_id(root(), outside, false))
        << "from the entry level's only hero to the interior's";
    EXPECT_EQ(outside->entity_id(), og::sim::next_follow_target_id(root(), inside, false))
        << "from the interior's only hero back to the entry level's";
    EXPECT_EQ(outside->entity_id(), og::sim::next_follow_target_id(root(), inside, true));
    (void)troop;
}

// A spectator watching a body gone from its level's list (dead and retired)
// has no place in that level's part of the ring: the level offers nobody, and
// the ring goes on from the next level, either way.
// Break: the ring taking the whole of the watched body's level first when the
// body is not in its list (the spectator stays in that level).
TEST_F(MissionTeam, a_spectator_watching_a_retired_body_cycles_on_from_the_next_level)
{
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    living(root(), 1, 480, 760);
    walker* x = hero(root(), 0, 300, 300, 41);
    walker* y = hero(second, 0, 300, 300, 42);
    walker* z = hero(third, 0, 300, 300, 43);
    walker* gone = living(second, 0, 400, 400);
    kill(gone);
    tick();
    ASSERT_TRUE(in_list(second.dead_list, gone)) << "the staging: the body is retired";
    ASSERT_EQ(&second, og::mission::level_of(*gone));

    EXPECT_EQ(z->entity_id(), og::sim::next_follow_target_id(root(), gone, false))
        << "on from the next level, not the body's own";
    EXPECT_EQ(x->entity_id(), og::sim::next_follow_target_id(root(), gone, true))
        << "back from the level before";
    (void)y;
}

// The team is wiped only when no level holds a living member: a seat whose
// hero dies while a teammate of another seat stands in an interior level
// does not end the game; when that teammate dies too, it does.
// Break: has_living_member_for_any_bound_team scanning only the entry level.
TEST_F(MissionTeam, the_team_is_wiped_only_when_no_level_holds_a_living_member)
{
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* a = hero(root(), 0, 320, 320, 41, 0);
    walker* b = hero(inner, 0, 400, 400, 42, 1);
    tick();

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto first = server_transport->create_client_transport();
    auto second = server_transport->create_client_transport();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(first->local_peer_id());
    server.connect_client(second->local_peer_id());
    server.bind_player(first->local_peer_id(), 0u, 0, a);
    server.bind_player(second->local_peer_id(), 1u, 0, b);

    kill(a);
    for (int i = 0; i < 3; ++i)
        server.step();
    EXPECT_EQ(0, root().ending) << "a teammate still lives in the interior";
    EXPECT_FALSE(root().game_ended);

    kill(b);
    for (int i = 0; i < 3 && root().ending == 0; ++i)
        server.step();
    EXPECT_EQ(1, root().ending) << "no level holds a living member: the team is wiped";
}

// --- The team enters every level ---------------------------------------------

// Start markers in the entry level and in an interior level place the team
// in both: each member in the level of its marker, on its map, its spawn
// point naming that level; the interior wakes on the first tick.
// Break: claim always answering the entry level.
TEST_F(MissionTeam, start_markers_in_two_levels_place_the_team_in_both)
{
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* m0 = marker(root(), 0, 64, 64);
    walker* m1 = marker(inner, 0, 192, 192);

    TeamStart start(root());
    std::vector<walker*> team;
    for (int i = 0; i < 2; ++i)
    {
        const StartSpot spot = start.claim(0, MarkerChoice::OwnTeam);
        walker* member = start.make_in(spot, [](GameWorld& level) {
            walker* w = level.add_ob(Order::Living, FAMILY_SOLDIER);
            w->set_team_num(0);
            return w;
        });
        ASSERT_NE(nullptr, member);
        start.place(*member, spot);
        member->set_spawn_point(member->xpos(), member->ypos(),
                                og::team_start::spawn_level_of(*member));
        team.push_back(member);
    }
    start.finish();

    EXPECT_EQ(&root(), og::mission::level_of(*team[0]));
    EXPECT_EQ(64, team[0]->xpos());
    EXPECT_TRUE(on_map(root(), team[0]));
    EXPECT_EQ(0, team[0]->spawn_level());
    EXPECT_EQ(&inner, og::mission::level_of(*team[1]));
    EXPECT_EQ(192, team[1]->xpos());
    EXPECT_EQ(192, team[1]->ypos());
    EXPECT_TRUE(on_map(inner, team[1]));
    EXPECT_FALSE(on_map(root(), team[1]));
    EXPECT_EQ(1, team[1]->spawn_level()) << "the spawn point names the interior";
    EXPECT_TRUE(m0->dead());
    EXPECT_TRUE(m1->dead());

    tick();
    EXPECT_TRUE(mission().awake(1)) << "the member inside wakes the interior";
}

// A test crew takes the team-0 markers of every level before a marker of any
// other team, even one listed earlier in the entry level.
// Break: the any-team search run before the team-0 one.
TEST_F(MissionTeam, a_crew_takes_team_zero_markers_of_every_level_before_any_other)
{
    GameWorld& inner = add_level(2);
    walker* other = marker(root(), 2, 64, 64);
    walker* zero = marker(inner, 0, 192, 192);

    TeamStart start(root());
    const StartSpot first = start.claim(0, MarkerChoice::TeamZeroFirst);
    EXPECT_EQ(zero, first.marker);
    EXPECT_EQ(&inner, first.level);
    ASSERT_NE(nullptr, start.make_in(first, [](GameWorld& level) {
        return level.add_ob(Order::Living, FAMILY_SOLDIER);
    }));
    const StartSpot second = start.claim(0, MarkerChoice::TeamZeroFirst);
    EXPECT_EQ(other, second.marker) << "then a marker of any team";
    EXPECT_EQ(&root(), second.level);
    EXPECT_EQ(nullptr, start.claim(0, MarkerChoice::OwnTeam).marker)
        << "a roster member never takes another team's marker";
}

// A member with no marker left is made and scattered in the entry level, not
// in the level of the last marker.
// Break: the no-marker spot naming the last level of the mission.
TEST_F(MissionTeam, a_member_with_no_marker_left_is_scattered_in_the_entry_level)
{
    GameWorld& inner = add_level(2);
    marker(inner, 0, 192, 192);

    TeamStart start(root());
    const StartSpot first = start.claim(0, MarkerChoice::OwnTeam);
    walker* inside = start.make_in(first, [](GameWorld& level) {
        return level.add_ob(Order::Living, FAMILY_SOLDIER);
    });
    ASSERT_NE(nullptr, inside);
    start.place(*inside, first);

    const StartSpot spot = start.claim(0, MarkerChoice::OwnTeam);
    EXPECT_EQ(nullptr, spot.marker);
    ASSERT_EQ(&root(), spot.level);
    walker* scattered = start.make_in(spot, [](GameWorld& level) {
        return level.add_ob(Order::Living, FAMILY_SOLDIER);
    });
    ASSERT_NE(nullptr, scattered);
    start.place(*scattered, spot);
    EXPECT_TRUE(in_list(root().oblist, scattered));
    EXPECT_EQ(&root(), og::mission::level_of(*scattered));
    EXPECT_TRUE(on_map(root(), scattered));
    EXPECT_EQ(0, og::team_start::spawn_level_of(*scattered));
}

// A member that could not be made leaves its marker to the next member.
// Break: make_in marking the marker taken when nothing was made.
TEST_F(MissionTeam, a_member_that_cannot_be_made_leaves_its_marker_to_the_next)
{
    GameWorld& inner = add_level(2);
    walker* m0 = marker(root(), 0, 64, 64);
    marker(inner, 0, 192, 192);

    TeamStart start(root());
    const StartSpot first = start.claim(0, MarkerChoice::OwnTeam);
    ASSERT_EQ(m0, first.marker);
    EXPECT_EQ(nullptr, start.make_in(first, [](GameWorld&) -> walker* { return nullptr; }));
    const StartSpot next = start.claim(0, MarkerChoice::OwnTeam);
    EXPECT_EQ(m0, next.marker) << "the marker is still free";
}

// When the team stands, every marker still alive dies, in every level.
// Break: finish killing only the entry level's markers.
TEST_F(MissionTeam, leftover_start_markers_die_in_every_level)
{
    GameWorld& inner = add_level(2);
    std::vector<walker*> markers{marker(root(), 0, 64, 64), marker(root(), 1, 128, 64),
                                 marker(inner, 0, 192, 192), marker(inner, 3, 256, 192)};

    TeamStart start(root());
    const StartSpot spot = start.claim(0, MarkerChoice::OwnTeam);
    walker* member = start.make_in(spot, [](GameWorld& level) {
        return level.add_ob(Order::Living, FAMILY_SOLDIER);
    });
    ASSERT_NE(nullptr, member);
    start.place(*member, spot);
    start.finish();

    for (const walker* m : markers)
        EXPECT_TRUE(m->dead()) << "marker at " << m->xpos() << "," << m->ypos();
}

// --- Respawns over the mission -------------------------------------------------

// A hero whose home is the entry level dies in an interior level: when its
// spawn spot is clear it comes back alive at home, on the entry level's map.
// Break: classic_fire_player_respawn without the move home (it stands up
// where it fell).
TEST_F(MissionTeam, a_hero_who_dies_in_an_interior_level_respawns_at_home_when_the_spot_is_clear)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(root(), 0, 320, 320, 41);
    h->set_spawn_point(128, 128, 0);
    ASSERT_TRUE(og::mission::move_now(*h, inner, 320, 320));
    tick();
    kill(h);
    tick(13);

    ASSERT_FALSE(h->dead());
    EXPECT_EQ(&root(), og::mission::level_of(*h)) << "the hero is home";
    EXPECT_EQ(128, h->xpos());
    EXPECT_EQ(128, h->ypos());
    EXPECT_TRUE(on_map(root(), h));
    EXPECT_FALSE(on_map(inner, h));
    EXPECT_FALSE(in_list(inner.oblist, h));
    EXPECT_TRUE(root().respawn.respawn_queue.empty());
}

// The respawn's move home is no queued move: it tells the display nothing
// (the display shows the hero at home with a cut).
// Break: the respawn's move home pushing a LevelMove event.
TEST_F(MissionTeam, a_heros_respawn_at_home_tells_the_display_no_move)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(root(), 0, 320, 320, 41);
    h->set_spawn_point(128, 128, 0);
    ASSERT_TRUE(og::mission::move_now(*h, inner, 320, 320));
    tick();
    kill(h);
    tw.events.clear();
    for (int t = 0; t < 13; ++t)
    {
        tick();
        EXPECT_TRUE(og::test::level_moves(tw.events).empty()) << "tick " << t;
    }
    ASSERT_FALSE(h->dead());
    EXPECT_EQ(&root(), og::mission::level_of(*h)) << "the hero is home";
}

// A hero whose home is the interior level it dies in comes back at home
// there: the spawn point's level byte names the level.
// Break: spawn_home taking the level the hero fell in instead of the byte.
TEST_F(MissionTeam, a_hero_who_dies_in_its_home_level_respawns_at_home_there)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(inner, 0, 320, 320, 41);
    h->set_spawn_point(128, 128, 1);
    tick();
    kill(h);
    tick(13);

    ASSERT_FALSE(h->dead());
    EXPECT_EQ(&inner, og::mission::level_of(*h));
    EXPECT_EQ(128, h->xpos());
    EXPECT_EQ(128, h->ypos());
    EXPECT_TRUE(on_map(inner, h));
}

// A hero whose home spot in the entry level is taken stands up where it fell
// in the interior.
// Break: the move home without asking whether the spot is clear.
TEST_F(MissionTeam, a_hero_whose_home_spot_is_taken_respawns_where_it_fell)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    living(root(), 0, 128, 128);
    walker* h = hero(inner, 0, 320, 320, 41);
    h->set_spawn_point(128, 128, 0);
    tick();
    kill(h);
    tick(13);

    ASSERT_FALSE(h->dead());
    EXPECT_EQ(&inner, og::mission::level_of(*h));
    EXPECT_EQ(320, h->xpos());
    EXPECT_EQ(320, h->ypos());
    EXPECT_TRUE(on_map(inner, h));
}

// Endless battle: a bot placed in an interior level (its spawn point names
// the level, as the mission loader leaves it) that dies there comes back in
// that level, at its spawn spot, with a spawn point naming the level.
// Break: bot_entry_level always answering the entry level.
TEST_F(MissionTeam, a_bot_respawns_in_its_own_level)
{
    respawns(og::sim::kRespawnModeEveryone);
    GameWorld& inner = add_level(2);
    walker* h = hero(root(), 0, 320, 320, 41);
    walker* bot = living(inner, 1, 420, 420, FAMILY_ARCHER);
    bot->set_spawn_point(400, 400, 1);
    kill(bot);
    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size());
    EXPECT_EQ(1, root().respawn.respawn_queue[0].level_index) << "the entry names the interior";
    tick(13);

    walker* back = alive_of_family(inner, FAMILY_ARCHER, 1);
    ASSERT_NE(nullptr, back) << "the bot is back in its own level";
    EXPECT_EQ(400, back->xpos());
    EXPECT_EQ(400, back->ypos());
    EXPECT_EQ(1, back->spawn_level());
    EXPECT_TRUE(on_map(inner, back));
    EXPECT_EQ(nullptr, alive_of_family(root(), FAMILY_ARCHER, 1));
    EXPECT_FALSE(root().game_ended);
    (void)h;
}

// A hero with no spawn point that dies in an interior level is queued for the
// level it lies in, and revives where it fell there.
// Break: the entry of a body with no spawn point naming the entry level.
TEST_F(MissionTeam, a_hero_with_no_spawn_point_is_queued_in_the_level_it_lies_in)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(inner, 0, 320, 320, 41);
    ASSERT_LT(h->spawn_x(), 0) << "the staging: no spawn point";
    tick();
    kill(h);
    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size());
    EXPECT_EQ(1, root().respawn.respawn_queue[0].level_index) << "the entry names the interior";
    tick(13);

    ASSERT_FALSE(h->dead());
    EXPECT_EQ(&inner, og::mission::level_of(*h)) << "revived in the level it fell in";
    EXPECT_EQ(320, h->xpos());
    EXPECT_EQ(320, h->ypos());
    EXPECT_TRUE(on_map(inner, h));
}

// Endless battle (design 7.4): a foe placed in the entry level follows the
// crew down a stair and dies below. Its respawn entry names the level of its
// spawn point, so its replacement stands at its post in the entry level; the
// body below loses its stain and is retired there on the tick the respawn
// fires.
// Break: schedule_respawn naming the level the body lies in (the replacement
// stands at the post's spot in the level below); classic_fire_ai_respawn
// looking for the body in the replacement's level only (the stain below
// stays and the body is not retired on the fire tick).
TEST_F(MissionTeam, a_foe_that_follows_the_crew_down_a_stair_respawns_at_its_post_in_the_entry_level)
{
    respawns(og::sim::kRespawnModeEveryone);
    GameWorld& below = add_level(2);
    stack(root(), below);
    tile(root(), 20, 10, PIX_ZSTAIR_DOWN);
    walker* foe = placed_foe(root(), 200, 160);
    sentry(below, 320, 256);
    og::mission::note_spawn_levels(root());  // as the mission loader does
    ASSERT_EQ(0, foe->spawn_level());

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*foe) == &below; }, 900))
        << "the foe walks to the stair after the crew; it is at " << foe->xpos() << ","
        << foe->ypos();
    ASSERT_TRUE(tick_until([&] { return foe->dead() != 0; }, 600)) << "the sentry shoots it";
    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size());
    EXPECT_EQ(0, root().respawn.respawn_queue[0].level_index) << "the entry names the post's level";
    EXPECT_TRUE(live_stain(below, 1)) << "the stain waits for the respawn";

    ASSERT_TRUE(tick_until([&] { return alive_of_family(root(), FAMILY_SOLDIER, 1) != nullptr; }, 30))
        << "the foe comes back in the entry level";
    walker* back = alive_of_family(root(), FAMILY_SOLDIER, 1);
    EXPECT_EQ(200, back->xpos()) << "at its post";
    EXPECT_EQ(160, back->ypos());
    EXPECT_EQ(0, back->spawn_level());
    EXPECT_TRUE(on_map(root(), back));
    EXPECT_EQ(nullptr, alive_of_family(below, FAMILY_SOLDIER, 1));
    EXPECT_FALSE(live_stain(below, 1)) << "the body's stain below is scrubbed";
    EXPECT_TRUE(in_list(below.dead_list, foe)) << "the body below is retired on the fire tick";
    EXPECT_FALSE(in_list(below.oblist, foe));
    EXPECT_TRUE(root().respawn.respawn_queue.empty());
}

// Endless battle (design 7.4): a foe placed in the level below follows the
// crew up a stair and dies in the entry level: it comes back at its post
// below, and the body above loses its stain and is retired. The level below
// is woken by a crewman who stands on its stair up and is carried up.
// Break: the mission loader's stamp of the spawn level left out (the spawn
// point names the entry level: the foe comes back above).
TEST_F(MissionTeam, a_foe_authored_below_that_dies_above_respawns_below)
{
    respawns(og::sim::kRespawnModeEveryone);
    GameWorld& below = add_level(2);
    stack(root(), below);
    tile(below, 20, 10, PIX_ZSTAIR_UP);
    walker* crewman = living(below, 0, 320, 160);
    walker* foe = placed_foe(below, 200, 160);
    sentry(root(), 320, 256);
    og::mission::note_spawn_levels(root());  // as the mission loader does
    ASSERT_EQ(1, foe->spawn_level()) << "the loader's stamp: the spawn point names the level below";

    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*crewman) == &root(); }, 10))
        << "the crewman wakes the level below and its stair carries him up";
    ASSERT_TRUE(tick_until([&] { return og::mission::level_of(*foe) == &root(); }, 900))
        << "the foe walks up the stair after the crew; it is at " << foe->xpos() << ","
        << foe->ypos();
    ASSERT_TRUE(tick_until([&] { return foe->dead() != 0; }, 600)) << "the sentry shoots it";
    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size());
    EXPECT_EQ(1, root().respawn.respawn_queue[0].level_index) << "the entry names the post's level";

    ASSERT_TRUE(tick_until([&] { return alive_of_family(below, FAMILY_SOLDIER, 1) != nullptr; }, 30))
        << "the foe comes back in the level below";
    walker* back = alive_of_family(below, FAMILY_SOLDIER, 1);
    EXPECT_EQ(200, back->xpos()) << "at its post";
    EXPECT_EQ(160, back->ypos());
    EXPECT_EQ(1, back->spawn_level());
    EXPECT_TRUE(on_map(below, back));
    EXPECT_EQ(nullptr, alive_of_family(root(), FAMILY_SOLDIER, 1));
    EXPECT_FALSE(live_stain(root(), 1)) << "the body's stain above is scrubbed";
    EXPECT_TRUE(in_list(root().dead_list, foe)) << "the body above is retired";
}

// A bot's entry naming no level of the mission (a crafted or stale queue)
// fields its bot in the entry level.
// Break: the fallback naming the last level of the mission.
TEST_F(MissionTeam, a_bot_entry_naming_no_level_of_the_mission_respawns_in_the_entry_level)
{
    respawns(og::sim::kRespawnModeEveryone);
    GameWorld& inner = add_level(2);
    hero(root(), 0, 320, 320, 41);
    living(inner, 1, 600, 600);
    og::sim::RespawnEntry entry;
    entry.kind = 1;
    entry.team = 1;
    entry.family = FAMILY_ARCHER;
    entry.level = 1;
    entry.ticks_left = 1;
    entry.x = 400;
    entry.y = 400;
    entry.level_index = 7;
    root().respawn.respawn_queue.push_back(entry);
    tick(2);

    walker* back = alive_of_family(root(), FAMILY_ARCHER, 1);
    ASSERT_NE(nullptr, back);
    EXPECT_EQ(400, back->xpos());
    EXPECT_EQ(nullptr, alive_of_family(inner, FAMILY_ARCHER, 1));
}

// A hero revived while its player drives another body in another level
// joins the AI and leaves the seat where it is.
// Break: the user-conflict search reading only the revived hero's level.
TEST_F(MissionTeam, a_revived_hero_whose_player_drives_a_body_in_another_level_joins_the_ai)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(root(), 0, 320, 320, 41);
    h->set_user(0);
    h->set_spawn_point(128, 128, 0);
    kill(h);
    tick();
    walker* body = living(inner, 0, 400, 400);
    body->set_user(0);
    tick(13);

    ASSERT_FALSE(h->dead());
    EXPECT_EQ(-1, h->user()) << "the revived hero joins the AI";
    EXPECT_EQ(ACT_RANDOM, h->act_type());
    EXPECT_EQ(0, body->user());
}

// A hero's corpse whose character walks again in another level is never
// scheduled for a respawn.
// Break: live_duplicate_exists reading only the corpse's level.
TEST_F(MissionTeam, a_character_walking_in_another_level_is_never_scheduled_again)
{
    respawns(og::sim::kRespawnModeHeroes);
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(root(), 0, 320, 320, 41);
    h->myguy->name = "TWIN";
    walker* twin = hero(inner, 0, 400, 400, 41);
    twin->myguy->name = "TWIN";
    kill(h);
    tick(2);

    EXPECT_TRUE(root().respawn.respawn_queue.empty())
        << "the character walks again inside";
    EXPECT_TRUE(h->dead());
}

// The end of a mission revives every pending hero where it lies, in every
// level: the flush never moves a hero home across levels.
// Break: classic_respawn_flush_pending firing with the move across levels.
TEST_F(MissionTeam, the_end_flush_revives_heroes_where_they_lie_in_every_level)
{
    respawns(og::sim::kRespawnModeHeroes);
    root().ctf_requested_respawn_ticks = 600;
    GameWorld& inner = add_level(2);
    living(root(), 1, 480, 760);
    walker* h = hero(inner, 0, 320, 320, 41);
    h->set_spawn_point(128, 128, 0);
    tick();
    kill(h);
    tick();
    ASSERT_EQ(1u, root().respawn.respawn_queue.size());

    root().end = 1;
    tick();
    ASSERT_TRUE(root().game_ended);
    ASSERT_FALSE(h->dead()) << "the end revives the pending hero";
    EXPECT_EQ(&inner, og::mission::level_of(*h)) << "where it lies";
    EXPECT_EQ(320, h->xpos());
    EXPECT_TRUE(on_map(inner, h));
}

// Endless battle: a foe that dies in a sleeping interior level on the tick
// the last live foe count reaches zero keeps the mission open: its corpse is
// due to respawn.
// Break: classic_respawn_pending_hostile_foe scanning only the entry level's
// corpses.
TEST_F(MissionTeam, a_hostile_corpse_due_to_respawn_in_another_level_keeps_the_mission_open)
{
    respawns(og::sim::kRespawnModeEveryone);
    GameWorld& inner = add_level(2);
    hero(root(), 0, 320, 320, 41);
    walker* foe = living(inner, 1, 420, 420);
    foe->set_spawn_point(420, 420, 1);
    tick();
    ASSERT_FALSE(mission().awake(1));
    kill(foe);
    tick();

    EXPECT_FALSE(root().game_ended) << "the foe inside is coming back";
    EXPECT_EQ(1u, root().respawn.respawn_queue.size());
}

// A scripted mode's respawn anchors are the start markers of every level, in
// level order.
// Break: respawn_scan_anchors reading only the entry level.
TEST_F(MissionTeam, respawn_anchors_are_the_start_markers_of_every_level)
{
    GameWorld& inner = add_level(2);
    marker(root(), 0, 64, 64);
    marker(inner, 0, 192, 160);
    marker(inner, 1, 256, 224);

    og::sim::respawn_scan_anchors(root());
    const og::sim::RespawnState& r = root().respawn;
    ASSERT_EQ(2, r.anchor_count[0]);
    EXPECT_EQ(64, r.anchor_x[0][0]);
    EXPECT_EQ(0, r.anchor_level[0][0]) << "the entry level's marker";
    EXPECT_EQ(192, r.anchor_x[0][1]);
    EXPECT_EQ(160, r.anchor_y[0][1]);
    EXPECT_EQ(1, r.anchor_level[0][1]) << "each anchor names the level of its marker";
    ASSERT_EQ(1, r.anchor_count[1]);
    EXPECT_EQ(256, r.anchor_x[1][0]);
    EXPECT_EQ(1, r.anchor_level[1][0]);
}

// --- The protected characters --------------------------------------------------

// On a save-everyone mission a protected character with no name dies in an
// interior level: the mission is lost by the protected rule.
// Break: has_save_all_protected searching only the entry level.
TEST_F(MissionTeam, a_protected_character_dying_in_an_interior_level_loses_the_mission)
{
    root().type = SCEN_TYPE_SAVE_ALL;
    GameWorld& inner = add_level(2);
    ASSERT_NE(0, inner.type & SCEN_TYPE_SAVE_ALL);
    walker* p = living(inner, 0, 320, 320);
    p->stats()->name.clear();
    p->set_save_all_protected(true);

    EXPECT_TRUE(root().has_save_all_protected());
    kill(p);
    EXPECT_EQ(1, save_all_losses(tw));
}

// A named ally dies in the entry level while a protected character waits in
// an interior level: only the protected are watched, so the mission goes on
// until the protected one dies.
// Break: has_save_all_protected searching only the level it is asked of.
TEST_F(MissionTeam, a_named_ally_death_in_the_entry_level_never_loses_when_a_protected_one_waits_inside)
{
    root().type = SCEN_TYPE_SAVE_ALL;
    GameWorld& inner = add_level(2);
    walker* ally = living(root(), 0, 128, 128);
    ally->stats()->name = "Ranger-King";
    walker* p = living(inner, 0, 320, 320);
    p->stats()->name = "Bearer";
    p->set_save_all_protected(true);

    kill(ally);
    EXPECT_EQ(0, save_all_losses(tw)) << "the named ally is not protected";
    kill(p);
    EXPECT_EQ(1, save_all_losses(tw));
}

// --- Counts over the mission --------------------------------------------------

// The foe count covers every level: the HUD's count, asked of any level, the
// results screen's count, the HUD's team count and its waiting foes.
// Break: remaining_foes reading only the level it is asked of.
TEST_F(MissionTeam, the_foe_count_covers_every_level_of_the_mission)
{
    GameWorld& inner = add_level(2);
    walker* h = hero(root(), 0, 320, 320, 41);
    living(root(), 1, 480, 760);
    living(inner, 1, 400, 400);
    walker* waiting = living(inner, 1, 460, 400);
    {
        MissionLevelScope in_level(inner);
        waiting->set_dormant(true);
        waiting->set_spawn_delay(50);
    }
    walker* dead = living(inner, 1, 520, 400);
    kill(dead);
    living(inner, 0, 580, 400);

    EXPECT_EQ(3, root().remaining_foes(h));
    EXPECT_EQ(3, inner.remaining_foes(h));
    EXPECT_EQ(3, get_num_foes(tw.level, 0));
    EXPECT_EQ(2, remaining_team_in(root(), 0)) << "the HUD's team count";
    EXPECT_EQ(3, remaining_team_in(inner, 1));
    short pending = 0;
    short pending_respawn = 0;
    std::uint32_t next_wake = 0;
    bool counts_down = true;
    pending_hostile_wave_counts(root(), h, pending, pending_respawn, next_wake, counts_down);
    EXPECT_EQ(1, pending) << "the waiting foe inside";
    EXPECT_EQ(0, pending_respawn);
    EXPECT_FALSE(counts_down) << "nobody has entered its level: its clock does not run";
    EXPECT_EQ(0u, next_wake);
}

// The HUD's WAVE line counts down only in levels that are awake. A foe waiting
// in a level nobody of the players' side has entered stays among the waiting
// foes, but that level's clock does not run, so it gives no countdown and
// does not hide the one of the level being played; once someone walks in,
// its wake counts down on its level's clock.
// Break: pending_hostile_wave_counts folding the countdown over sleeping
// levels too (the line stays at 151 ticks while the entry level's runs down).
TEST_F(MissionTeam, the_wave_line_counts_down_only_in_levels_that_are_awake)
{
    GameWorld& inner = add_level(2);
    walker* h = hero(root(), 0, 320, 320, 41);
    const auto waiting = [this](GameWorld& level, short x, short y, std::uint16_t delay) {
        walker* w = living(level, 1, x, y);
        MissionLevelScope in_level(level);
        w->set_dormant(true);
        w->set_spawn_delay(delay);
        return w;
    };
    waiting(root(), 480, 760, 600);
    waiting(inner, 400, 400, 150);

    struct Line
    {
        short pending = 0;
        bool counts_down = false;
        std::uint32_t ticks = 0;
    };
    const auto read = [&] {
        Line line;
        short pending_respawn = 0;
        pending_hostile_wave_counts(root(), h, line.pending, pending_respawn, line.ticks,
                                    line.counts_down);
        EXPECT_EQ(0, pending_respawn);
        return line;
    };

    Line line = read();
    EXPECT_EQ(2, line.pending);
    EXPECT_TRUE(line.counts_down);
    EXPECT_EQ(601u, line.ticks) << "the entry level's foe; the one inside has no clock";

    tick(100);
    ASSERT_FALSE(mission().awake(1)) << "nobody has entered the inner level";
    line = read();
    EXPECT_EQ(2, line.pending) << "the foe inside still waits";
    EXPECT_TRUE(line.counts_down);
    EXPECT_EQ(501u, line.ticks) << "the line runs down with the entry level's clock";

    // The hero walks in: the level wakes at the end of the tick and its clock
    // starts with its first turn, on the next.
    ASSERT_TRUE(og::mission::move_now(*h, inner, 320, 320));
    tick();
    ASSERT_TRUE(mission().awake(1));
    line = read();
    EXPECT_EQ(2, line.pending);
    EXPECT_TRUE(line.counts_down);
    EXPECT_EQ(151u, line.ticks) << "the foe inside, from the start of its level's clock";

    tick(10);
    line = read();
    EXPECT_EQ(141u, line.ticks) << "and running down with it";
}

// --- The attract demo over a mission -------------------------------------------

// The attract demo fields one hero per foe, at the foe's level, and counts the
// foes of every level of the mission, asleep or awake: a mission whose entry
// level is a quiet start room still gets a crew sized for the fight upstairs.
// Break: og::demo::foe_levels reading only the entry level (no foe there, so
// the demo fields no crew at all).
TEST_F(MissionTeam, the_demo_sizes_its_crew_from_the_foes_of_every_level)
{
    GameWorld& inner = add_level(2);
    hero(root(), 0, 320, 320, 41);
    living(inner, 1, 400, 400)->stats()->set_level(3);
    living(inner, 2, 460, 400)->stats()->set_level(5);
    kill(living(inner, 1, 520, 400));
    living(inner, 0, 580, 400);
    ASSERT_FALSE(mission().awake(1)) << "the foes' level sleeps";

    EXPECT_EQ((std::vector<int>{3, 5}), og::demo::foe_levels(root()))
        << "the live foes of the sleeping level; no ally, no corpse";

    living(root(), 1, 480, 760)->stats()->set_level(2);
    EXPECT_EQ((std::vector<int>{2, 3, 5}), og::demo::foe_levels(root()))
        << "the entry level's foes first, then the next level's";
}

// The demo's Boss camera follows a named foe before an unnamed one, then the
// highest level, in any level of the mission. A foe in a level that sleeps
// stands frozen until someone of the players' side walks in, so it is filmed
// only when no awake level holds a foe.
// Break: og::demo::boss reading only the entry level (the captain inside is
// never filmed), or ranking a sleeping level's foes with the awake ones (the
// camera films the frozen king while the fight runs elsewhere).
TEST_F(MissionTeam, the_demo_films_the_boss_of_the_awake_levels_first)
{
    GameWorld& inner = add_level(2);
    GameWorld& vault = add_level(3);
    walker* grunt = living(root(), 1, 480, 760);
    grunt->stats()->set_level(2);
    walker* escort = living(inner, 1, 460, 400);
    escort->stats()->set_level(6);
    walker* captain = living(inner, 1, 400, 400);
    captain->stats()->set_level(4);
    captain->stats()->set_bit_flags(BIT_NAMED, 1);
    walker* king = living(vault, 1, 400, 400);
    king->stats()->set_level(9);
    king->stats()->set_bit_flags(BIT_NAMED, 1);
    mission().set_awake(1, true);
    ASSERT_FALSE(mission().awake(2));

    EXPECT_EQ(captain, og::demo::boss(root()))
        << "the named foe of the awake levels, above a stronger escort";
    kill(captain);
    EXPECT_EQ(escort, og::demo::boss(root())) << "then the strongest awake foe";
    kill(escort);
    kill(grunt);
    EXPECT_EQ(king, og::demo::boss(root())) << "no awake level holds a foe: the vault's";
    kill(king);
    EXPECT_EQ(nullptr, og::demo::boss(root()));
}

// --- The roster and the win shares ----------------------------------------------

// The win fold keeps a hero who ends the mission in an interior level: the
// solo roster fold, the networked merge and the win shares all count it.
// Break: og::mission::heroes reading only the entry level.
TEST_F(MissionTeam, the_win_fold_keeps_a_hero_who_ends_the_mission_in_an_interior_level)
{
    GameWorld& inner = add_level(2);
    walker* outside = hero(root(), 0, 320, 320, 21, 0);
    outside->myguy->name = "OUTSIDE";
    outside->myguy->owner_save_slot = 0;
    walker* inside = hero(inner, 0, 400, 400, 22, 0);
    inside->myguy->name = "INSIDE";
    inside->myguy->owner_save_slot = 1;
    inside->myguy->exp = 5000;

    const std::vector<walker*> heroes = og::mission::heroes(root());
    ASSERT_EQ(2u, heroes.size());

    SaveData save;
    save.reset();
    save.current_campaign = "test_mission_team";
    save.scen_num = 3;
    og::progression::WinFoldContext ctx;
    ctx.outcome.ending = 0;
    ctx.outcome.next_level = 4;
    og::progression::apply_win_fold(save, root(), ctx);
    ASSERT_EQ(2, static_cast<int>(save.team_size));
    const auto kept = std::find_if(save.team_list.begin(), save.team_list.end(),
                                   [](const std::unique_ptr<guy>& g) {
                                       return g != nullptr && g->id == 22;
                                   });
    ASSERT_NE(save.team_list.end(), kept) << "the hero inside is kept";
    EXPECT_EQ(5000u, (*kept)->exp);

    // The networked merge overlays each owned character on its own slot of
    // the disk roster.
    SaveData merged;
    merged.reset();
    for (std::size_t slot = 0; slot < 2; ++slot)
    {
        merged.team_list[slot] = std::make_unique<guy>(FAMILY_SOLDIER);
        merged.team_list[slot]->id = static_cast<int>(21 + slot);
        merged.team_list[slot]->name = (slot == 0) ? "OUTSIDE" : "INSIDE";
    }
    merged.team_size = 2;
    merged.merge_owned_guys_from(og::mission::heroes(root()), std::uint8_t{0});
    ASSERT_EQ(2, static_cast<int>(merged.team_size));
    ASSERT_NE(nullptr, merged.team_list[1]);
    EXPECT_EQ(5000u, merged.team_list[1]->exp) << "the hero inside is merged";

    const std::vector<og::progression::WinShareContributor> shares =
        og::progression::collect_deployed_contributors(root());
    EXPECT_EQ(2u, shares.size()) << "the hero inside shares the win";
}

// --- The time bonus ---------------------------------------------------------------

// The time bonus of a mission is the entry level's par and limit against the
// mission timer, the entry level's tick count (design 8), wherever the
// mission ended. Here the entry level has par 5 and a limit of 1000 ticks,
// the interior level par 2 and a limit of 200 (a generated mission gives
// every level the same figures; one made in the editor need not). The last
// foe falls in the interior level, where the hero stands, on the entry
// level's 500th tick and the interior's 100th. calculate_win_time_bonus,
// handed the mission's root as the headless server and the terminal client
// hand it, answers the score of 400 times (1 + 5/10) times
// (1000 - 500) / 1000, 300. (With the interior level's figures it would be
// 400 x 1.2 x 100 / 200 = 240.) This pins the function only: the server's
// own fold of a mission's win is
// HeadlessServerRuntimeTest.a_missions_time_bonus_is_the_entry_levels_par_and_limit_on_the_mission_timer,
// the SDL game's is the results screen's test of the same name.
// Break: calculate_win_time_bonus reading the par, the limit and the tick
// count of the level the first hero stands in.
TEST_F(MissionTeam, the_time_bonus_of_a_mission_is_the_entry_levels_par_and_limit_on_the_mission_timer)
{
    GameWorld& inner = add_level(2);
    root().par_value = 5;
    root().time_bonus_limit = 1000;
    inner.par_value = 2;
    inner.time_bonus_limit = 200;
    walker* h = hero(inner, 0, 320, 320, 41, 0);
    walker* last_foe = living(inner, 1, 480, 320);
    tick(); // the interior wakes
    ASSERT_TRUE(mission().awake(1));
    root().set_level_tick_count(499);
    inner.set_level_tick_count(99);

    kill(last_foe);
    tick();
    ASSERT_EQ(2, root().level_done) << "no foe is left in any level and no exit leads out";
    ASSERT_EQ(500u, root().level_tick_count()) << "the mission timer";
    ASSERT_EQ(100u, inner.level_tick_count());
    ASSERT_EQ(&inner, og::mission::level_of(*h)) << "the mission ended with the hero inside";

    SaveData save;
    save.reset();
    save.current_campaign = "test_mission_team";
    save.scen_num = 1;
    save.m_score[0] = 400;
    EXPECT_EQ(300u, og::progression::calculate_win_time_bonus(root(), save, 0))
        << "the entry level's par and limit on the mission timer";
}
