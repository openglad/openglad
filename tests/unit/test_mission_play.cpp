/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A mission played from its level files through the dedicated server's own
// path (docs/multi-level-design.md): the server's load of the save
// (load_headless_level_from_save, which places the team with
// spawn_team_from_save), a GameServer with seats driven by input over the
// in-process transport, and the server's own level-end hooks. The mission is
// the one tests/mission_play_files.h writes: an entry level with a level
// above it (a stair pair) and one below it (a hole down, a stair pair back),
// and a fourth level behind an exit pad of the level below, which holds the
// exit pad out of the mission.

#include "../mission_play_files.h"
#include "../test_gameplay_context_scope.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/irandom.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/sim_control_policy.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/game_context.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/headless_server_runtime.h>

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The results screen's foe count (non-static for its tests).
int get_num_foes(LevelRuntimeData& level, short viewer_team);

namespace {

using namespace og::test::mission_play;
using og::mission::MissionLevelScope;

constexpr const char* kTestPack = "test.mission_play";

// The crew, in the order its members take the team-0 start markers: the three
// of the entry level, then the one of the level above.
constexpr int kWalkerId = 101;    // seat 0
constexpr int kFallerId = 102;    // seat 1
constexpr int kFollowerId = 103;  // no seat: a bot of the team
constexpr int kAboveId = 104;     // seat 2, starts in the level above

og::sim::LobbyCharacterSlot crew_slot(std::uint8_t slot, int guy_id, const char* name)
{
    og::sim::LobbyCharacterData character;
    character.guy_id = guy_id;
    character.name = name;
    character.family = FAMILY_SOLDIER;
    character.strength = 30;
    character.dexterity = 20;
    character.constitution = 60;
    character.intelligence = 10;
    character.armor = 20;
    character.level = 8;
    character.teamnum = 0;
    return {.slot_index = slot, .character = character};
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

// The grid cell under the centre of `w`'s box.
std::pair<int, int> centre(const walker& w)
{
    return {(w.xpos() + w.sizex() / 2) / GRID_SIZE, (w.ypos() + w.sizey() / 2) / GRID_SIZE};
}

// One level's state: every object of its three lists, in order.
std::string level_state(const GameWorld& level)
{
    std::string out = std::format("level {} tick {}\n", level.id, level.level_tick_count());
    for (const auto* list : {&level.oblist, &level.weaplist, &level.fxlist})
    {
        for (const auto& uptr : *list)
        {
            const walker& w = *uptr;
            out += std::format("  {} {} {} {},{} hp {} dead {}\n", w.entity_id(),
                               static_cast<int>(w.query_order()), static_cast<int>(w.family()),
                               w.xpos(), w.ypos(), w.stats()->hitpoints(), w.dead() ? 1 : 0);
        }
    }
    return out;
}

// One server and its level, loaded from the save the way the dedicated
// server loads it, with a client holding the seats.
struct Session
{
    SaveData save;
    SaveData checkpoint;
    og::sim::SimEventLog events;
    FixedRandom rng{0};
    GameContext gc;
    LevelRuntimeData level{static_cast<short>(kEntry), true, &headless_level_data_hooks()};
    ScopedGameplayContext gameplay{level, save, events, cfg};
    std::shared_ptr<og::sim::InProcessTransport> server_transport;
    std::shared_ptr<og::sim::InProcessTransport> client;
    og::sim::PeerId peer = 0;
    std::unique_ptr<og::sim::GameServer> server;
    bool loaded = false;

    // What the client received, in order.
    std::vector<og::sim::Event> received;
    std::vector<og::sim::ExitPromptBroadcastMessage> prompts;

    Session()
    {
        level.set_sim_context(&save, &events, &cfg);
        gc.rng = &rng;
        push_test_context(&gc);
    }
    ~Session()
    {
        server.reset();
        pop_test_context();
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    GameWorld& root() { return level.world(); }

    // Reads what the server sent, as a client would: the events of every
    // batch and the exit prompts, and a ready answer to the level's setup
    // and to every keyframe, so the server goes on sending.
    void drain_client()
    {
        bool answer_ready = false;
        for (og::sim::TypedReceivedMessage& m : client->poll_typed())
        {
            answer_ready = answer_ready ||
                           m.kind == og::sim::TypedReceivedMessageKind::InitialSetup ||
                           m.kind == og::sim::TypedReceivedMessageKind::Snapshot;
            if ((m.kind == og::sim::TypedReceivedMessageKind::SimEventBatch ||
                 m.kind == og::sim::TypedReceivedMessageKind::GameFlowEventBatch) &&
                m.event_batch != nullptr)
            {
                received.insert(received.end(), m.event_batch->events.begin(),
                                m.event_batch->events.end());
            }
            if (m.kind == og::sim::TypedReceivedMessageKind::ExitPromptBroadcast &&
                m.exit_prompt_broadcast != nullptr)
                prompts.push_back(*m.exit_prompt_broadcast);
        }
        if (answer_ready)
        {
            auto ready = std::make_shared<og::sim::ClientReadyMessage>();
            ready->last_applied_tick = root().tick_count_;
            client->send_client_ready(peer, ready);
        }
    }

    void step(const InputState& input)
    {
        client->send_input(peer, std::make_shared<InputState>(input), root().tick_count_ + 1u);
        server->step();
        drain_client();
    }

    void step(int count = 1)
    {
        InputState idle;
        idle.clear();
        for (int i = 0; i < count; ++i)
            step(idle);
    }

    void answer_prompt(bool accepted)
    {
        auto message = std::make_shared<og::sim::ExitPromptResponseMessage>();
        message->accepted = accepted;
        client->send_exit_prompt_response(peer, message);
        server->step();
        drain_client();
    }
};

class MissionPlay : public ::testing::Test
{
protected:
    og::test::ScopedCampaignMountState mount_restore_;
    og::test::ScopedPackStoreState pack_store_restore_;
    std::unique_ptr<ScopedPlayMount> mount_;
    std::unique_ptr<Session> s_;

    void SetUp() override
    {
        restore_default_campaigns();
        restore_default_settings();
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));
        mount_ = std::make_unique<ScopedPlayMount>();
        ASSERT_TRUE(mount_->mounted());
        ASSERT_TRUE(write_play_mission());
    }

    void TearDown() override
    {
        s_.reset();
        mount_.reset();
        og::script::unregister_pack_scripts(kTestPack);
    }

    // Loads the mission as the dedicated server loads a level from its save
    // (the lobby's game start applied, then load_headless_level_from_save at
    // `difficulty_setting`), then seats the three seated members of the crew
    // on one client. `adjust` edits the lobby's settings; `adjust_save` the
    // server's save before the load.
    void load(int difficulty_setting = 1,
              const std::function<void(og::sim::LobbySaveDataEquivalent&)>& adjust = {},
              const std::function<void(SaveData&)>& adjust_save = {})
    {
        s_.reset();
        s_ = std::make_unique<Session>();
        og::sim::LobbySaveDataEquivalent lobby;
        lobby.current_campaign = "gladiator";
        lobby.scen_num = static_cast<std::int16_t>(kEntry);
        lobby.numplayers = 3;
        lobby.team_list = {crew_slot(0, kWalkerId, "Walker"), crew_slot(1, kFallerId, "Faller"),
                           crew_slot(2, kFollowerId, "Follower"), crew_slot(3, kAboveId, "Above")};
        if (adjust)
            adjust(lobby);
        og::server::apply_headless_lobby_game_start_config(s_->save, lobby);
        if (adjust_save)
            adjust_save(s_->save);
        og::server::copy_headless_server_save_data(s_->checkpoint, s_->save);
        s_->loaded = og::server::load_headless_level_from_save(s_->level, s_->save,
                                                               difficulty_setting, s_->events,
                                                               /*authoritative=*/true);
        ASSERT_TRUE(s_->loaded);
        ASSERT_EQ(kEntry, root().id);
        ASSERT_EQ(4, og::mission::level_count(root()));

        s_->server_transport = og::sim::InProcessTransport::create_server();
        s_->server_transport->accept_connections();
        s_->client = s_->server_transport->create_client_transport();
        s_->peer = s_->client->local_peer_id();
        s_->server = std::make_unique<og::sim::GameServer>(root(), s_->events, *s_->server_transport);
        s_->server->connect_client(s_->peer);
        s_->server->bind_player(s_->peer, 0u, 0, hero(kWalkerId), 0);
        s_->server->bind_player(s_->peer, 1u, 0, hero(kFallerId), 1);
        s_->server->bind_player(s_->peer, 2u, 0, hero(kAboveId), 2);
    }

    // The server's own level-end hooks (the dedicated server installs them),
    // with the destination each one is called with recorded.
    void install_server_hooks(int difficulty_setting = 1)
    {
        og::server::install_headless_server_callbacks(*s_->server, s_->level, s_->save,
                                                      s_->checkpoint, difficulty_setting,
                                                      s_->events);
        auto exit_hook = s_->server->on_exit_accepted;
        s_->server->on_exit_accepted = [this, exit_hook](int destination) {
            exit_to_ = destination;
            return exit_hook(destination);
        };
        auto withdraw_hook = s_->server->on_withdraw_accepted;
        s_->server->on_withdraw_accepted = [this, withdraw_hook](int destination) {
            withdrawn_to_ = destination;
            return withdraw_hook(destination);
        };
    }

    GameWorld& root() { return s_->root(); }
    GameWorld& level(int id) { return *og::mission::level_by_id(root(), id); }

    walker* hero(int guy_id)
    {
        for (walker* w : og::mission::heroes(root()))
        {
            if (w->myguy != nullptr && w->myguy->id == guy_id)
                return w;
        }
        return nullptr;
    }

    // The one foe of level `id`.
    walker* foe_of(int id)
    {
        for (const auto& uptr : level(id).oblist)
        {
            if (uptr->query_order() == Order::Living && uptr->team_num() == 1)
                return uptr.get();
        }
        return nullptr;
    }

    walker* pad_of(int id, int to)
    {
        for (const auto& uptr : level(id).fxlist)
        {
            if (uptr->family() == FAMILY_EXIT && uptr->stats()->level() == to)
                return uptr.get();
        }
        return nullptr;
    }

    // Kills `w` the way the sim does, in the level it stands in.
    void kill(walker* w)
    {
        GameWorld* in = og::mission::level_of(*w);
        ASSERT_NE(nullptr, in);
        MissionLevelScope in_level(*in);
        w->set_dead(1);
        w->death();
    }

    // Stands `w` with its centre on the middle of cell (cx, cy) of its level.
    void place(walker& w, int cx, int cy)
    {
        MissionLevelScope in_level(*og::mission::level_of(w));
        w.setxy(static_cast<short>(cx * GRID_SIZE + GRID_SIZE / 2 - w.sizex() / 2),
                static_cast<short>(cy * GRID_SIZE + GRID_SIZE / 2 - w.sizey() / 2));
    }

    static InputState holding(int seat, InputAction action, bool press = false)
    {
        InputState input;
        input.clear();
        input.players[static_cast<std::size_t>(seat)].held[static_cast<int>(action)] = true;
        if (press)
            input.players[static_cast<std::size_t>(seat)].pressed[static_cast<int>(action)] = true;
        return input;
    }

    // Seat `seat` holds `action` until `done` holds, at most `limit` steps;
    // true when it held.
    template <typename Done>
    bool hold_until(int seat, InputAction action, Done done, int limit)
    {
        for (int i = 0; i < limit && !done(); ++i)
            s_->step(holding(seat, action));
        return done();
    }

    // Steps with no input until `done` holds, at most `limit` steps.
    template <typename Done>
    bool step_until(Done done, int limit)
    {
        for (int i = 0; i < limit && !done(); ++i)
            s_->step();
        return done();
    }

    // Seat `seat`'s hero walks from beside the pad onto it.
    bool walk_onto_pad(int seat, walker& w, const walker& pad, int limit)
    {
        {
            MissionLevelScope in_level(*og::mission::level_of(w));
            w.setxy(static_cast<short>(pad.xpos() - w.sizex() - 4), pad.ypos());
        }
        const std::size_t prompts = s_->prompts.size();
        GameWorld* const from = og::mission::level_of(w);
        return hold_until(
            seat, InputAction::MoveRight,
            [&] { return og::mission::level_of(w) != from || s_->prompts.size() > prompts; },
            limit);
    }

    std::vector<std::string> vm_log() { return root().scripts().host().log(); }

    std::optional<int> exit_to_;
    std::optional<int> withdrawn_to_;
};

bool contains(const std::vector<std::string>& lines, const std::string& line)
{
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}

long count_prefixed(const std::vector<std::string>& lines, const std::string& prefix)
{
    return std::count_if(lines.begin(), lines.end(), [&prefix](const std::string& line) {
        return line.rfind(prefix, 0) == 0;
    });
}

std::string join(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& line : lines)
        out += line + "\n";
    return out;
}

}  // namespace

// --- The load ---------------------------------------------------------------

// The server's load places the crew on the team-0 start markers of the entry
// level and of the level above, and only those two levels run: the level
// below and the fourth level sleep until a member of the team stands in them.
// Break: TeamStart claiming the markers of the entry level only (the fourth
// member is scattered in the entry level).
TEST_F(MissionPlay, the_server_load_places_the_crew_on_markers_in_two_levels_and_only_they_run)
{
    load();
    for (int id : {kWalkerId, kFallerId, kFollowerId})
    {
        ASSERT_NE(nullptr, hero(id)) << id;
        EXPECT_EQ(&root(), og::mission::level_of(*hero(id))) << id;
    }
    walker* above = hero(kAboveId);
    ASSERT_NE(nullptr, above);
    EXPECT_EQ(&level(kAbove), og::mission::level_of(*above));
    EXPECT_TRUE(on_map(level(kAbove), above));
    EXPECT_LE(std::abs(above->xpos() - 96), GRID_SIZE) << "it stands on the level's marker";
    EXPECT_LE(std::abs(above->ypos() - 128), GRID_SIZE);
    const short below_foe_x = foe_of(kBelow)->xpos();
    const short far_foe_x = foe_of(kFar)->xpos();

    s_->step(6);
    EXPECT_TRUE(og::mission::is_awake(root()));
    EXPECT_TRUE(og::mission::is_awake(level(kAbove)));
    EXPECT_GT(level(kAbove).level_tick_count(), 0u);
    for (int id : {kBelow, kFar})
    {
        EXPECT_FALSE(og::mission::is_awake(level(id))) << id;
        EXPECT_EQ(0u, level(id).level_tick_count()) << id;
    }
    EXPECT_EQ(below_foe_x, foe_of(kBelow)->xpos()) << "nothing acts in a sleeping level";
    EXPECT_EQ(far_foe_x, foe_of(kFar)->xpos());
}

// After the server's load every level holds the session's settings, and the
// foe of every level is scaled to the mission's difficulty exactly once,
// before the first tick: an interior foe has the hit points of the entry
// level's identical foe.
// Break: scaling the entry level's walkers only (the interior foes keep their
// file's hit points); syncing the settings into the entry level only; a scope
// moving the settings (the scaling pass leaves every interior level's
// completed set empty).
TEST_F(MissionPlay, after_the_server_load_every_level_holds_the_settings_and_every_foe_is_scaled_once)
{
    load(
        /*difficulty_setting=*/2,
        [](og::sim::LobbySaveDataEquivalent& lobby) {
            lobby.respawn_mode = 1;
            lobby.ctf_respawn_ticks = 40;
            lobby.generator_rate = 2;
            lobby.keep_fallen_heroes = 1;
            lobby.new_specials = 1;
            lobby.gameplay_fixes = 1;
        },
        [](SaveData& save) { save.add_level_completed("gladiator", kNext); });
    ASSERT_EQ(200, root().difficulty);
    ASSERT_EQ(1u, root().completed_levels.count(kNext));
    const float entry_hp = foe_of(kEntry)->stats()->max_hitpoints();
    for (int index = 0; index < og::mission::level_count(root()); ++index)
    {
        const GameWorld& l = *og::mission::level_at(root(), index);
        EXPECT_EQ(200, l.difficulty) << l.id;
        EXPECT_EQ(1, l.respawn_mode) << l.id;
        EXPECT_EQ(40, l.ctf_requested_respawn_ticks) << l.id;
        EXPECT_EQ(2, l.generator_rate) << l.id;
        EXPECT_EQ(1, l.keep_fallen_heroes) << l.id;
        EXPECT_EQ(1, l.new_specials) << l.id;
        EXPECT_EQ(1, l.gameplay_fixes) << l.id;
        EXPECT_EQ(root().my_team, l.my_team) << l.id;
        EXPECT_EQ(root().allied_mode, l.allied_mode) << l.id;
        EXPECT_EQ(root().completed_levels, l.completed_levels) << l.id;
        const walker* foe = foe_of(l.id);
        ASSERT_NE(nullptr, foe) << l.id;
        EXPECT_EQ(entry_hp, foe->stats()->max_hitpoints())
            << l.id << ": scaled once, at the mission's difficulty";
        EXPECT_EQ(foe->stats()->max_hitpoints(), foe->stats()->hitpoints()) << l.id;
    }

    // The same foe at the normal difficulty has half the hit points.
    load(/*difficulty_setting=*/1);
    EXPECT_EQ(entry_hp / 2.0f, foe_of(kFar)->stats()->max_hitpoints());
}

// The control policy the networked installs stamp on the entry level reaches
// every level of the mission.
// Break: set_control_policy writing the entry level only.
TEST_F(MissionPlay, the_control_policy_reaches_every_level)
{
    load();
    std::vector<og::sim::LobbyPlayerBinding> bindings = {
        {.peer_id = s_->peer, .local_slot = 0, .player_index = 0, .team = 0},
        {.peer_id = s_->peer + 1, .local_slot = 0, .player_index = 1, .team = 0},
    };
    og::sim::install_control_policy(root(), /*networked=*/true, /*cross_control=*/false, bindings,
                                    std::span<const std::unique_ptr<guy>>(s_->save.team_list));
    ASSERT_EQ(og::sim::kControlPolicyOwnerLocked, root().control_policy);
    for (int index = 1; index < og::mission::level_count(root()); ++index)
    {
        const GameWorld& l = *og::mission::level_at(root(), index);
        EXPECT_EQ(root().control_policy, l.control_policy) << l.id;
        EXPECT_EQ(root().player_machine, l.player_machine) << l.id;
    }
}

// A completed mission loads with the foes of every level gone and its exit
// pads kept.
// Break: the completed-level purge sweeping the entry level only.
TEST_F(MissionPlay, a_completed_mission_loads_with_the_foes_of_every_level_purged)
{
    load(1, {}, [](SaveData& save) { save.add_level_completed("gladiator", kEntry); });
    for (int index = 0; index < og::mission::level_count(root()); ++index)
    {
        const GameWorld& l = *og::mission::level_at(root(), index);
        for (const auto& uptr : l.oblist)
        {
            if (uptr->query_order() == Order::Living && uptr->team_num() == 1)
            {
                EXPECT_TRUE(uptr->dead()) << l.id;
            }
        }
    }
    EXPECT_FALSE(pad_of(kFar, kNext)->dead()) << "the exit pads stay";
    EXPECT_FALSE(pad_of(kBelow, kFar)->dead());
}

// --- Moving through the mission ---------------------------------------------

// A seat walks its hero onto the up stair and the hero is in the level above
// on the next tick, latched on the paired stair; the seat's input still walks
// it there, and the shot it fires there is made in that level. Its follower,
// with no foe left in the entry level, comes after it up the same stair and
// takes it up again as its leader.
// Break: the server running a seat's input in the entry level only (the shot
// the hero fires in the level above is made in the entry level).
TEST_F(MissionPlay, a_seat_walks_its_hero_up_the_stair_and_its_follower_comes_after_it)
{
    load();
    walker* walker_hero = hero(kWalkerId);
    walker* follower = hero(kFollowerId);
    kill(foe_of(kEntry));
    s_->step(holding(0, InputAction::Yell, /*press=*/true));
    ASSERT_EQ(walker_hero, follower->leader()) << "the yell recruits the bot";

    place(*walker_hero, kStairUpX - 1, kStairUpY);
    std::uint32_t entered = 0;
    ASSERT_TRUE(hold_until(
        0, InputAction::MoveRight,
        [&] {
            if (entered == 0 && centre(*walker_hero) == std::make_pair(kStairUpX, kStairUpY))
                entered = root().tick_count_;
            return og::mission::level_of(*walker_hero) == &level(kAbove);
        },
        40))
        << "the hero stands at " << walker_hero->xpos() << "," << walker_hero->ypos();
    EXPECT_LE(root().tick_count_, entered + 1u) << "it is above on the tick after it stepped on";
    EXPECT_EQ(std::make_pair(kStairUpX, kStairUpY), centre(*walker_hero));
    EXPECT_TRUE(walker_hero->stair_latched_on(kStairUpX, kStairUpY));
    EXPECT_TRUE(on_map(level(kAbove), walker_hero));
    EXPECT_FALSE(on_map(root(), walker_hero));
    EXPECT_EQ(walker_hero, s_->server->player_control(0)) << "the seat keeps its hero";

    const short x = walker_hero->xpos();
    for (int i = 0; i < 4; ++i)
        s_->step(holding(0, InputAction::MoveRight));
    EXPECT_GT(walker_hero->xpos(), x) << "the seat's input walks it in the level above";
    EXPECT_EQ(&level(kAbove), og::mission::level_of(*walker_hero));

    const auto shot_of = [walker_hero](const GameWorld& l) {
        return std::any_of(l.weaplist.begin(), l.weaplist.end(), [walker_hero](const auto& uptr) {
            return uptr != nullptr && !uptr->dead() &&
                   (uptr->owner() == walker_hero ||
                    uptr->remembered_owner_id() == walker_hero->entity_id());
        });
    };
    ASSERT_TRUE(hold_until(
        0, InputAction::Fire, [&] { return shot_of(level(kAbove)) || shot_of(root()); }, 20))
        << "the seat fires";
    EXPECT_TRUE(shot_of(level(kAbove))) << "the shot is made in the level the hero stands in";
    EXPECT_FALSE(shot_of(root()));

    ASSERT_TRUE(step_until([&] { return follower->leader() == walker_hero; }, 1500))
        << "the follower stands at " << follower->xpos() << "," << follower->ypos() << " in "
        << og::mission::level_of(*follower)->id;
    EXPECT_EQ(&level(kAbove), og::mission::level_of(*follower));
    EXPECT_EQ(0u, follower->remembered_leader_id());
}

// A second seat walks its hero into the hole: it falls to the same cell of the
// level below, unhurt (the first level of a fall is free), and wakes that
// level. There it walks onto the exit pad to the fourth level and arrives on
// that level's pad back, latched on it.
// Break: a pad into the mission carrying nobody (the hero stays in the level
// below).
TEST_F(MissionPlay, a_hero_falls_through_the_hole_and_takes_the_pad_to_the_fourth_level)
{
    load();
    walker* faller = hero(kFallerId);
    place(*faller, kHoleX - 1, kHoleY);
    const float hp = faller->stats()->hitpoints();
    ASSERT_TRUE(hold_until(
        1, InputAction::MoveRight,
        [&] { return og::mission::level_of(*faller) == &level(kBelow); }, 40))
        << "the hero stands at " << faller->xpos() << "," << faller->ypos();
    EXPECT_EQ(std::make_pair(kHoleX, kHoleY), centre(*faller)) << "straight down";
    EXPECT_EQ(hp, faller->stats()->hitpoints()) << "a fall of one level is free";
    EXPECT_TRUE(on_map(level(kBelow), faller));
    s_->step();
    EXPECT_TRUE(og::mission::is_awake(level(kBelow)));

    const walker* back = pad_of(kFar, kBelow);
    ASSERT_TRUE(walk_onto_pad(1, *faller, *pad_of(kBelow, kFar), 40))
        << "the hero stands at " << faller->xpos() << "," << faller->ypos();
    EXPECT_EQ(&level(kFar), og::mission::level_of(*faller));
    EXPECT_TRUE(s_->prompts.empty()) << "a pad into the mission asks nothing";
    EXPECT_EQ(back->xpos() + (back->sizex() - faller->sizex()) / 2, faller->xpos());
    EXPECT_EQ(back->ypos() + (back->sizey() - faller->sizey()) / 2, faller->ypos());
    EXPECT_TRUE(faller->exit_latched()) << "it lands on the pad back, latched";
}

// The member of the crew in the level above walks down the stair; its level's
// foe, with no enemy left there, is given its way down the same stair and
// comes after it into the entry level.
// Break: choose_way ignoring a stair (the foe stays above).
TEST_F(MissionPlay, a_foe_with_no_enemy_left_comes_down_the_stair_after_the_hero)
{
    load();
    walker* above = hero(kAboveId);
    walker* foe = foe_of(kAbove);
    place(*above, kStairUpX - 1, kStairUpY);
    ASSERT_TRUE(hold_until(
        2, InputAction::MoveRight, [&] { return og::mission::level_of(*above) == &root(); }, 40));
    for (int i = 0; i < 6; ++i)
        s_->step(holding(2, InputAction::MoveDown));  // off the stair it came down

    bool had_way_down = false;
    ASSERT_TRUE(step_until(
        [&] {
            const og::mission::Way* way = foe->way();
            had_way_down = had_way_down || (way != nullptr && way->tile_x == kStairUpX &&
                                            way->tile_y == kStairUpY && way->next_level == 0);
            return og::mission::level_of(*foe) == &root();
        },
        2000))
        << "the foe stands at " << foe->xpos() << "," << foe->ypos();
    EXPECT_TRUE(had_way_down) << "its way leads down the stair to the entry level";
    EXPECT_EQ(std::make_pair(kStairUpX, kStairUpY), centre(*foe));
    EXPECT_TRUE(foe->stair_latched_on(kStairUpX, kStairUpY));
    EXPECT_TRUE(on_map(root(), foe));
}

// --- The end of the mission -------------------------------------------------

// The mission is not done while a foe lives in any level, a sleeping one
// included; with the last foe dead, wherever it was, the exit pads out of the
// mission open: a seat walks its hero onto the one in the fourth level, the
// prompt names the level after the entry level, and the server's win, once
// accepted, keeps every hero of every level in the roster with what each
// earned.
// Break: the census counting the awake levels only (the mission opens with
// the foe of the sleeping fourth level alive); the win fold reading the
// entry level's list only.
TEST_F(MissionPlay, the_pad_out_opens_only_when_the_last_foe_dies_and_the_win_keeps_every_hero)
{
    load();
    install_server_hooks();
    for (int id : {kEntry, kAbove, kBelow})
    {
        kill(foe_of(id));
        s_->step();
        ASSERT_EQ(kEntry, root().id) << "the mission goes on: no level after it was loaded";
        ASSERT_EQ(0, root().level_done) << "the foe of the sleeping fourth level lives";
    }
    walker* walker_hero = hero(kWalkerId);
    ASSERT_TRUE(og::mission::move_now(*walker_hero, level(kFar), 64, 64));
    s_->step();
    walker* out = pad_of(kFar, kNext);
    EXPECT_FALSE(walk_onto_pad(0, *walker_hero, *out, 12)) << "foes remain: no prompt";
    EXPECT_TRUE(std::any_of(s_->received.begin(), s_->received.end(), [](const og::sim::Event& ev) {
        return ev.kind == og::sim::EventKind::Notification &&
               ev.text.find("Foes remain") != std::string::npos;
    })) << "the pad says why";

    kill(foe_of(kFar));
    s_->step();
    EXPECT_EQ(1, root().level_done) << "no foe left, and a pad leads out";
    EXPECT_FALSE(root().game_ended) << "the mission ends through the pad";

    // What each hero earned on the way, wherever it stands.
    const std::array<int, 4> ids = {kWalkerId, kFallerId, kFollowerId, kAboveId};
    std::array<std::uint32_t, 4> earned_exp{};
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        walker* h = hero(ids[i]);
        h->myguy->exp += static_cast<std::uint32_t>(100 * (i + 1));
        earned_exp[i] = h->myguy->exp;
    }
    walker_hero->set_skip_exit(0);
    ASSERT_TRUE(walk_onto_pad(0, *walker_hero, *out, 30));
    ASSERT_EQ(1u, s_->prompts.size());
    EXPECT_EQ(kEntry + 1, s_->prompts.front().destination_level);
    EXPECT_FALSE(s_->prompts.front().withdraw_prompt);

    s_->answer_prompt(true);
    ASSERT_TRUE(exit_to_.has_value());
    EXPECT_EQ(kEntry + 1, *exit_to_);
    EXPECT_TRUE(s_->save.is_level_completed(kEntry));
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        const auto kept = std::find_if(
            s_->save.team_list.begin(), s_->save.team_list.end(),
            [&](const std::unique_ptr<guy>& g) { return g != nullptr && g->id == ids[i]; });
        ASSERT_NE(s_->save.team_list.end(), kept) << ids[i];
        EXPECT_EQ(earned_exp[i], (*kept)->exp) << ids[i];
    }
}

// With no pad out of the mission left, the death of the last foe, in a level
// nobody has entered, wins the mission and names the level after the entry
// level.
// Break: the census reading the awake levels only.
TEST_F(MissionPlay, with_no_pad_out_left_the_last_foe_dying_in_a_sleeping_level_wins)
{
    load();
    {
        MissionLevelScope in_far(level(kFar));
        pad_of(kFar, kNext)->set_dead(1);
    }
    for (int id : {kEntry, kAbove, kBelow})
        kill(foe_of(id));
    s_->step();
    EXPECT_EQ(0, root().level_done);
    EXPECT_FALSE(root().game_ended);
    ASSERT_FALSE(og::mission::is_awake(level(kFar)));

    kill(foe_of(kFar));
    s_->step();
    EXPECT_TRUE(root().game_ended);
    EXPECT_EQ(0, root().ending) << "a win";
    EXPECT_EQ(kEntry + 1, root().next_level);
}

// A hero who dies in an interior level comes back by the respawn rules: at
// its home, the start marker it took, in the level of that marker.
// Break: spawn_home reading the spawn point in the level the hero fell in.
TEST_F(MissionPlay, a_hero_who_died_in_an_interior_level_respawns_at_home)
{
    load(1, [](og::sim::LobbySaveDataEquivalent& lobby) {
        lobby.respawn_mode = 1;
        lobby.ctf_respawn_ticks = 12;
    });
    walker* faller = hero(kFallerId);
    const short home_x = faller->xpos();
    const short home_y = faller->ypos();
    place(*faller, kHoleX - 1, kHoleY);
    ASSERT_TRUE(hold_until(
        1, InputAction::MoveRight,
        [&] { return og::mission::level_of(*faller) == &level(kBelow); }, 40));
    kill(faller);
    ASSERT_TRUE(step_until([&] { return !faller->dead(); }, 60)) << "it comes back";
    EXPECT_EQ(&root(), og::mission::level_of(*faller)) << "home is the entry level";
    EXPECT_EQ(home_x, faller->xpos());
    EXPECT_EQ(home_y, faller->ypos());
    EXPECT_TRUE(on_map(root(), faller));
    EXPECT_FALSE(in_list(level(kBelow).oblist, faller));

    walker* above = hero(kAboveId);
    const short above_x = above->xpos();
    kill(above);
    ASSERT_TRUE(step_until([&] { return !above->dead(); }, 60));
    EXPECT_EQ(&level(kAbove), og::mission::level_of(*above)) << "its home is the level above";
    EXPECT_EQ(above_x, above->xpos());
}

// A hero in the fourth level steps on the pad out of the mission while foes
// remain, to a level already won: the server asks to withdraw there, and the
// withdraw, accepted, ends the mission (the server loads the destination).
// Break: the completed set not handed to the level being run (the pad in the
// interior level sees no won destination and says "Foes remain").
TEST_F(MissionPlay, a_withdraw_from_an_interior_level_ends_the_mission)
{
    load(1, {}, [](SaveData& save) { save.add_level_completed("gladiator", kNext); });
    install_server_hooks();
    walker* walker_hero = hero(kWalkerId);
    ASSERT_TRUE(og::mission::move_now(*walker_hero, level(kFar), 64, 64));
    s_->step();
    ASSERT_TRUE(walk_onto_pad(0, *walker_hero, *pad_of(kFar, kNext), 30));
    ASSERT_EQ(1u, s_->prompts.size());
    EXPECT_TRUE(s_->prompts.front().withdraw_prompt);
    EXPECT_EQ(kNext, s_->prompts.front().destination_level);
    EXPECT_TRUE(root().withdraw_requested);
    EXPECT_EQ(kNext, root().withdraw_level);

    s_->answer_prompt(true);
    ASSERT_TRUE(withdrawn_to_.has_value());
    EXPECT_EQ(kNext, *withdrawn_to_);
    EXPECT_NE(kEntry, root().id) << "the mission is over: another level is loaded";
    EXPECT_EQ(nullptr, root().mission());
    EXPECT_FALSE(s_->save.is_level_completed(kEntry)) << "a withdraw is no win";
}

// --- Determinism ------------------------------------------------------------

// The same seed and the same inputs give the same events and the same final
// state of every level.
// Break: seeding the levels' streams from a clock (two runs part).
TEST_F(MissionPlay, the_same_seed_and_inputs_give_the_same_events_and_levels)
{
    const auto run = [this]() {
        load();
        root().rng_.state_ = 0x5eedu;
        walker* walker_hero = hero(kWalkerId);
        walker* faller = hero(kFallerId);
        place(*walker_hero, kStairUpX - 1, kStairUpY);
        place(*faller, kHoleX - 1, kHoleY);
        s_->step(holding(0, InputAction::Yell, /*press=*/true));
        for (int i = 0; i < 20; ++i)
        {
            InputState input = holding(0, InputAction::MoveRight);
            input.players[1].held[static_cast<int>(InputAction::MoveRight)] = true;
            s_->step(input);
        }
        s_->step(300);
        std::string events;
        for (const og::sim::Event& ev : s_->received)
            events += std::format("{} {} {} {} {} {}\n", ev.tick, static_cast<int>(ev.kind), ev.a,
                                  ev.b, ev.c, ev.text);
        std::string levels;
        for (int index = 0; index < og::mission::level_count(root()); ++index)
            levels += level_state(*og::mission::level_at(root(), index));
        return std::make_pair(events, levels);
    };
    const auto first = run();
    const auto second = run();
    ASSERT_FALSE(first.first.empty());
    EXPECT_EQ(first.first, second.first);
    EXPECT_EQ(first.second, second.second);
    EXPECT_NE(std::string::npos, first.second.find(std::format("level {} tick", kBelow)));
}

// --- Level scripts ----------------------------------------------------------

// The hooks keyed to an interior level run when it wakes and not before: its
// on_load on its first turn, its on_tick on every turn after; og.in_level
// reads another level from it, and a handle of a walker of another level is
// stale there.
// Break: a sleeping level taking its turn (its on_load logs before the hero
// falls in).
TEST_F(MissionPlay, an_interior_levels_hooks_run_when_it_wakes_and_not_before)
{
    og::script::register_pack_script(
        {kTestPack, "mission_play.lua",
         std::format("local seen = false\n"
                     "og.register_level_hooks({0}, {{\n"
                     "  on_load = function(level)\n"
                     "    og.log('below load', og.level_id())\n"
                     "  end,\n"
                     "  on_tick = function(level, tick)\n"
                     "    if seen then return end\n"
                     "    seen = true\n"
                     "    og.log('below tick', og.level_id(), og.level_tick())\n"
                     "    og.log('entry from below', og.in_level({1}, og.level_id))\n"
                     "    local other = og.in_level({1}, function() return og.oblist()[1] end)\n"
                     "    local ok, err = pcall(other.xpos, other)\n"
                     "    og.log('entry handle in below', ok,\n"
                     "      string.find(err, 'stale or dead entity handle', 1, true) ~= nil)\n"
                     "  end,\n"
                     "}})\n",
                     kBelow, kEntry)});
    load();
    s_->step(5);
    EXPECT_EQ(0, count_prefixed(vm_log(), "below")) << join(vm_log());

    walker* faller = hero(kFallerId);
    place(*faller, kHoleX - 1, kHoleY);
    ASSERT_TRUE(hold_until(
        1, InputAction::MoveRight,
        [&] { return og::mission::level_of(*faller) == &level(kBelow); }, 40));
    EXPECT_EQ(0, count_prefixed(vm_log(), "below")) << "asleep until the end of this tick";
    s_->step(3);
    EXPECT_TRUE(contains(vm_log(), std::format("below load\t{}", kBelow))) << join(vm_log());
    EXPECT_EQ(1, count_prefixed(vm_log(), "below load"));
    EXPECT_TRUE(contains(vm_log(), std::format("below tick\t{}\t1", kBelow))) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), std::format("entry from below\t{}", kEntry))) << join(vm_log());
    EXPECT_TRUE(contains(vm_log(), "entry handle in below\tfalse\ttrue")) << join(vm_log());
}

// --- The results screen -----------------------------------------------------

// The results screen's foe total, a fresh load of the mission's entry level,
// counts the foes of every level, and the count of those left reads every
// level of the live mission.
// Break: get_num_foes reading the entry level's list only.
TEST_F(MissionPlay, the_results_screens_foe_counts_read_every_level_of_the_mission)
{
    load();
    {
        LevelRuntimeData original(static_cast<short>(kEntry), true, &headless_level_data_hooks());
        ASSERT_TRUE(original.load());
        EXPECT_EQ(4, get_num_foes(original, 0)) << "one foe in each of the four levels";
    }
    kill(foe_of(kFar));
    EXPECT_EQ(3, get_num_foes(s_->level, 0));
}
