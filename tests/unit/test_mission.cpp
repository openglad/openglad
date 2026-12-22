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

#include "../level_move_events.h"
#include "../test_family_hook_dispatch.h"
#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/tower_constants.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/living.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_transport_inprocess.h>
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
#include <initializer_list>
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

bool holds_id(const GameWorld::EntityList& list, std::uint32_t id)
{
    return std::any_of(list.begin(), list.end(),
                       [id](const auto& uptr) { return uptr->entity_id() == id; });
}

bool logged(const std::vector<std::uint32_t>& removed, std::uint32_t id)
{
    return std::find(removed.begin(), removed.end(), id) != removed.end();
}

// A Living that only counts the turns the tick gives it.
struct CountingWalker : walker
{
    int acts = 0;
    bool act() override
    {
        ++acts;
        return true;
    }
};

// Every setting of a mission (design 4.2) set from one number n: each value
// differs from the field's default and from the value any other n gives.
void set_settings(GameWorld& w, int n)
{
    const auto s = [n](int base) { return static_cast<short>(base + n); };
    w.difficulty = s(100);
    w.timer_wait = static_cast<signed char>(6 + n);
    w.my_team = s(0);
    w.allied_mode = s(0);
    w.ctf_requested_team_count = s(10);
    w.ctf_requested_capture_limit = s(20);
    w.ctf_requested_respawn_ticks = s(30);
    w.ctf_requested_strip_scenario_troops = s(0);
    w.ctf_requested_time_limit = s(40);
    w.ctf_requested_fill = {s(0), s(1), s(2), s(3)};
    w.ctf_requested_map_units = {s(50), 0, s(0), 0};
    w.respawn_mode = s(0);
    w.generator_rate = static_cast<short>(50 * n);
    w.keep_fallen_heroes = s(0);
    w.new_specials = s(0);
    w.gameplay_fixes = s(0);
    w.control_policy = static_cast<std::uint8_t>(n);
    w.player_machine.fill(static_cast<std::uint8_t>(n));
    w.current_scenario = s(60);
    w.completed_levels = {n, 70 + n};
}

void expect_settings(const GameWorld& w, int n, const std::string& where)
{
    const auto s = [n](int base) { return static_cast<short>(base + n); };
    EXPECT_EQ(s(100), w.difficulty) << where;
    EXPECT_EQ(6 + n, w.timer_wait) << where;
    EXPECT_EQ(s(0), w.my_team) << where;
    EXPECT_EQ(s(0), w.allied_mode) << where;
    EXPECT_EQ(s(10), w.ctf_requested_team_count) << where;
    EXPECT_EQ(s(20), w.ctf_requested_capture_limit) << where;
    EXPECT_EQ(s(30), w.ctf_requested_respawn_ticks) << where;
    EXPECT_EQ(s(0), w.ctf_requested_strip_scenario_troops) << where;
    EXPECT_EQ(s(40), w.ctf_requested_time_limit) << where;
    EXPECT_EQ((std::array<short, 4>{s(0), s(1), s(2), s(3)}), w.ctf_requested_fill) << where;
    EXPECT_EQ((std::array<short, 4>{s(50), 0, s(0), 0}), w.ctf_requested_map_units) << where;
    EXPECT_EQ(s(0), w.respawn_mode) << where;
    EXPECT_EQ(50 * n, w.generator_rate) << where;
    EXPECT_EQ(s(0), w.keep_fallen_heroes) << where;
    EXPECT_EQ(s(0), w.new_specials) << where;
    EXPECT_EQ(s(0), w.gameplay_fixes) << where;
    EXPECT_EQ(n, w.control_policy) << where;
    EXPECT_TRUE(std::all_of(w.player_machine.begin(), w.player_machine.end(),
                            [n](std::uint8_t m) { return m == n; }))
        << where;
    EXPECT_EQ(s(60), w.current_scenario) << where;
    EXPECT_EQ((std::set<int>{n, 70 + n}), w.completed_levels) << where;
}

// Every field of the state a mission's sim writes (design 4.2), set from one
// number n (1 or 2): each value differs from the field's default and from the
// value the other n gives.
void set_state(GameWorld& w, int n)
{
    const bool odd = (n % 2) == 1;
    w.tick_count_ = 100u + static_cast<std::uint32_t>(n);
    w.level_done = static_cast<short>(n);
    w.game_ended = odd;
    w.completion_events_emitted = odd;
    w.next_level = static_cast<short>(10 + n);
    w.ending = static_cast<short>(n);
    w.enemy_freeze = 20 + n;
    w.end = static_cast<char>(n);
    w.retry = odd;
    w.control_hp = 0.5f * static_cast<float>(n);
    w.withdraw_requested = odd;
    w.withdraw_level = static_cast<short>(30 + n);
    w.level_unattended = odd;
    for (int i = 0; i < 4; ++i)
        w.m_score[i] = static_cast<std::uint32_t>(10 * n + i);
    w.respawn.respawn_ticks = static_cast<std::uint16_t>(40 + n);
    w.respawn.respawn_queue.resize(static_cast<std::size_t>(n + 1));
    w.mode.vars[3] = 50 + n;
    w.guy_id_counter = 60 + n;
    w.current_palette_id = static_cast<std::uint8_t>(n);
    w.pending_exit_prompt = odd;
    w.paused = odd;
    w.pause_player_index = static_cast<std::uint8_t>(n);
    w.campaign_vars = {{"v", n}};
    w.set_weather(odd ? WeatherKind::Rain : WeatherKind::Snow);
}

void expect_state(const GameWorld& w, int n, const std::string& where)
{
    const bool odd = (n % 2) == 1;
    EXPECT_EQ(100u + static_cast<std::uint32_t>(n), w.tick_count_) << where;
    EXPECT_EQ(n, w.level_done) << where;
    EXPECT_EQ(odd, w.game_ended) << where;
    EXPECT_EQ(odd, w.completion_events_emitted) << where;
    EXPECT_EQ(10 + n, w.next_level) << where;
    EXPECT_EQ(n, w.ending) << where;
    EXPECT_EQ(20 + n, w.enemy_freeze) << where;
    EXPECT_EQ(n, w.end) << where;
    EXPECT_EQ(odd, w.retry) << where;
    EXPECT_FLOAT_EQ(0.5f * static_cast<float>(n), w.control_hp) << where;
    EXPECT_EQ(odd, w.withdraw_requested) << where;
    EXPECT_EQ(30 + n, w.withdraw_level) << where;
    EXPECT_EQ(odd, w.level_unattended) << where;
    for (int i = 0; i < 4; ++i)
        EXPECT_EQ(static_cast<std::uint32_t>(10 * n + i), w.m_score[i]) << where << " score " << i;
    EXPECT_EQ(40 + n, w.respawn.respawn_ticks) << where;
    EXPECT_EQ(static_cast<std::size_t>(n + 1), w.respawn.respawn_queue.size()) << where;
    EXPECT_EQ(50 + n, w.mode.vars[3]) << where;
    EXPECT_EQ(60 + n, w.guy_id_counter) << where;
    EXPECT_EQ(n, w.current_palette_id) << where;
    EXPECT_EQ(odd, w.pending_exit_prompt) << where;
    EXPECT_EQ(odd, w.paused) << where;
    EXPECT_EQ(n, w.pause_player_index) << where;
    ASSERT_EQ(1u, w.campaign_vars.size()) << where;
    EXPECT_EQ(n, w.campaign_vars.front().second) << where;
    EXPECT_EQ(odd ? WeatherKind::Rain : WeatherKind::Snow, w.weather()) << where;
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

    // A team-`team` CountingWalker at (x, y) in `level`.
    CountingWalker* counter(GameWorld& level, int team, short x, short y)
    {
        MissionLevelScope in_level(level);
        auto w = std::make_unique<CountingWalker>();
        w->set_order_family(Order::Living, FAMILY_ORC);
        w->set_sizex(16);
        w->set_sizey(16);
        w->set_team_num(static_cast<unsigned char>(team));
        w->set_real_team_num(255);
        CountingWalker* out = w.get();
        level.oblist.push_back(std::move(w));
        out->setxy(x, y);
        return out;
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

TEST_F(Mission, a_dormant_or_hidden_friend_or_a_friendly_tent_does_not_wake_a_level)
{
    spawn(root(), 0, 64, 64);
    GameWorld& dormant_level = add_level(2);
    GameWorld& hidden_level = add_level(3);
    walker* sleeper = spawn(dormant_level, 0, 64, 64);
    walker* burrowed = spawn(hidden_level, 0, 64, 64);
    spawn(dormant_level, 1, 320, 320);
    spawn(dormant_level, 0, 128, 128, Order::Generator, FAMILY_TENT);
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

// Two seats of two colours (design 7.1): the second seat's hero, of team 2,
// walks down a stair into a level nobody of the player's team (0) has
// entered. The level wakes for it, its on_load runs once, and the hero walks
// on to that level's stair up and back into the entry level.
// Break: wake_levels waking only for a walker friendly to my_team (the level
// below sleeps: its on_load never runs and its stair never carries the hero).
TEST_F(Mission, a_seat_of_another_colour_wakes_the_level_its_hero_takes_a_stair_into)
{
    lua("og.register_level_hooks(2, {\n"
        "  on_load = function(level) og.log('load', level) end,\n"
        "})\n");
    GameWorld& below = add_level(2);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{1, 0, 0};
    hold_open(3);
    wall(root(), 10, 8, PIX_ZSTAIR_DOWN);
    wall(below, 14, 8, PIX_ZSTAIR_UP);
    walker* first = spawn(root(), 0, 64, 600);
    walker* second = spawn(root(), 2, 8 * GRID_SIZE, 8 * GRID_SIZE);

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto client = server_transport->create_client_transport();
    const og::sim::PeerId peer = client->local_peer_id();
    og::sim::GameServer server(root(), tw.events, *server_transport);
    server.connect_client(peer);
    server.bind_player(peer, 0u, 0, first, 0);
    server.bind_player(peer, 1u, 2, second, 1);
    ASSERT_EQ(0, first->user());
    ASSERT_EQ(1, second->user());

    InputState right;
    right.clear();
    right.players[1].held[static_cast<int>(InputAction::MoveRight)] = true;
    const auto step = [&] {
        client->send_input(peer, std::make_shared<InputState>(right), root().tick_count_ + 1u);
        server.step();
    };
    for (int i = 0; i < 60 && og::mission::level_of(*second) != &below; ++i)
        step();
    ASSERT_EQ(&below, og::mission::level_of(*second))
        << "the stair down carries the second seat's hero; it is at " << second->xpos() << ","
        << second->ypos();
    EXPECT_TRUE(og::mission::is_awake(below)) << "woken at the end of the tick it arrived in";

    for (int i = 0; i < 120 && og::mission::level_of(*second) != &root(); ++i)
        step();
    EXPECT_EQ(1, std::count(vm_log().begin(), vm_log().end(), "load\t2")) << "its on_load ran once";
    EXPECT_EQ(&root(), og::mission::level_of(*second))
        << "the level's stair up carries the hero back; it is at " << second->xpos() << ","
        << second->ypos();
    EXPECT_EQ(&root(), og::mission::level_of(*first)) << "the first seat's hero never moved";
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
    walker* last_foe = spawn(third, 1, 400, 400);
    tick();  // both wake
    ASSERT_TRUE(og::mission::is_awake(second));
    ASSERT_TRUE(og::mission::is_awake(third));
    ASSERT_EQ(0, root().level_done);

    walker* corpse = spawn(root(), 0, 128, 64);
    corpse->set_dead(1);
    walker* traveller = spawn(root(), 0, 64, 128);
    ASSERT_TRUE(og::mission::request_transfer(*traveller, third, 64, 300, TransferKind::Script));
    // With the last foe dead a census would find none, and the classic win would end the mission.
    last_foe->set_dead(1);
    tick();
    EXPECT_TRUE(root().withdraw_requested);
    EXPECT_EQ(5, root().withdraw_level);
    EXPECT_FALSE(contains(vm_log(), "three\t1")) << "level 3 takes no turn after the withdraw";
    EXPECT_TRUE(mission().transfers().empty());
    EXPECT_TRUE(in_list(root().oblist, traveller));
    EXPECT_TRUE(in_list(root().oblist, corpse)) << "no sweep";
    EXPECT_EQ(0, root().level_done) << "no census: the last tick's count stands";
    EXPECT_FALSE(root().game_ended) << "no completion decision";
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

TEST_F(Mission, every_awake_level_is_swept_at_the_end_of_the_tick_and_a_sleeping_one_is_not)
{
    spawn(root(), 0, 64, 64);
    GameWorld& awake_level = add_level(2);
    GameWorld& sleeping = add_level(3);
    spawn(awake_level, 0, 64, 64);
    tick();  // level 2 wakes
    ASSERT_TRUE(og::mission::is_awake(awake_level));
    ASSERT_FALSE(og::mission::is_awake(sleeping));

    // In each level: a dead Living with no hero record, a spent effect, and a
    // hidden foe (it holds the mission open and takes no turn) whose foe is
    // the corpse.
    struct Leftovers
    {
        GameWorld* level;
        walker* corpse;
        std::uint32_t spent_id;
        walker* watcher;
        int living;
    };
    std::vector<Leftovers> left;
    for (GameWorld* level : {&root(), &awake_level, &sleeping})
    {
        walker* corpse = spawn(*level, 1, 200, 64);
        walker* watcher = spawn(*level, 1, 300, 300);
        MissionLevelScope in_level(*level);
        watcher->set_hidden(true);
        watcher->set_foe(corpse);
        walker* spent = level->add_fx_ob(Order::FX, FAMILY_FLASH);
        ASSERT_NE(nullptr, spent);
        corpse->set_dead(1);
        spent->set_dead(1);
        level->clear_removed_entity_ids();
        left.push_back({level, corpse, spent->entity_id(), watcher, level->living_count});
    }

    tick();
    ASSERT_FALSE(root().game_ended) << "the hidden foes hold the mission open";
    for (const Leftovers& l : left)
    {
        const bool swept = l.level != &sleeping;
        const std::string where = "level " + std::to_string(l.level->id);
        const std::vector<std::uint32_t> removed = l.level->take_removed_entity_ids();
        EXPECT_EQ(!swept, in_list(l.level->oblist, l.corpse)) << where;
        EXPECT_EQ(swept, in_list(l.level->dead_list, l.corpse)) << where;
        EXPECT_EQ(l.living - (swept ? 1 : 0), l.level->living_count) << where;
        EXPECT_EQ(!swept, holds_id(l.level->fxlist, l.spent_id)) << where;
        EXPECT_EQ(swept ? nullptr : l.corpse, l.watcher->foe()) << where;
        EXPECT_EQ(swept, logged(removed, l.corpse->entity_id())) << where;
        EXPECT_EQ(swept, logged(removed, l.spent_id)) << where;
    }
}

TEST_F(Mission, a_freeze_counts_down_once_a_tick_and_stops_foes_in_every_level)
{
    spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    spawn(second, 0, 64, 64);
    spawn(third, 0, 64, 64);
    CountingWalker* foe = counter(third, 1, 500, 500);
    tick();  // both wake
    ASSERT_TRUE(og::mission::is_awake(second));
    ASSERT_TRUE(og::mission::is_awake(third));
    ASSERT_EQ(0, foe->acts) << "level 3 took no turn while it slept";

    const auto palettes = [this] {
        std::vector<og::sim::Event> out;
        for (const og::sim::Event& e : tw.events.events())
            if (e.kind == og::sim::EventKind::SetPalette)
                out.push_back(e);
        return out;
    };
    root().enemy_freeze = 5;
    root().current_palette_id = 7;
    tw.events.clear();
    for (int left = 4; left >= 2; --left)
    {
        tick();
        EXPECT_EQ(left, root().enemy_freeze) << "one a tick, however many levels";
        EXPECT_EQ(7, root().current_palette_id);
        EXPECT_TRUE(palettes().empty());
        EXPECT_EQ(0, foe->acts) << "a foe in another level is frozen too";
    }
    tick();
    EXPECT_EQ(1, root().enemy_freeze);
    EXPECT_EQ(0, root().current_palette_id) << "the freeze's last tick restores the palette";
    ASSERT_EQ(1u, palettes().size());
    EXPECT_EQ(0u, palettes().front().a);
    EXPECT_EQ(root().tick_count_, palettes().front().tick);
    EXPECT_EQ(0, palettes().front().level) << "pushed by the entry level";
    EXPECT_EQ(0, foe->acts);

    tick();
    EXPECT_EQ(0, root().enemy_freeze);
    EXPECT_EQ(1, foe->acts) << "and it acts again once the freeze is over";
    EXPECT_EQ(1u, palettes().size());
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

TEST_F(Mission, a_level_added_to_a_mission_takes_the_roots_services_bindings_and_settings)
{
    // The root's entity services, made so that a level using them can be told.
    PixieData root_graphics;
    root().entity_configurator = [&root_graphics](walker&, Order, std::int32_t) {
        return static_cast<const PixieData*>(&root_graphics);
    };
    root().entity_derived_stats = [](walker* w, Order, std::int32_t) { w->set_team_num(7); };
    root().scenario_title_provider = [](const char*) { return std::string("the root's titles"); };
    root().type = static_cast<char>(GameWorld::TYPE_TOWER | GameWorld::TYPE_SCRIPTED);
    root().rng_.state_ = 22u;
    set_settings(root(), 3);
    set_state(root(), 1);

    auto level = std::make_unique<GameWorld>(5u);
    level->clear();
    level->id = 2;
    level->title = "Inner";
    level->type = static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_CAN_EXIT_WHENEVER);
    level->par_value = 9;
    level->rng_.state_ = 11u;
    GameWorld* member = mission().add_level(std::move(level));
    ASSERT_NE(nullptr, member);

    walker probe;
    EXPECT_EQ(&root_graphics, member->configure_existing_entity(probe, Order::Living, FAMILY_SOLDIER));
    member->set_entity_derived_stats(&probe, Order::Living, FAMILY_SOLDIER);
    EXPECT_EQ(7, probe.team_num());
    EXPECT_EQ("the root's titles", member->scenario_title_provider("scen0002.fss"));

    GameplayContext context;
    ASSERT_NE(member, current_game->world);
    EXPECT_TRUE(member->populate_gameplay_context(context));
    EXPECT_EQ(&tw.save, context.save) << "the root's save, event log and config";
    EXPECT_EQ(&tw.events, context.sim_events);
    EXPECT_EQ(&cfg, context.config);

    expect_settings(*member, 3, "the level added");
    EXPECT_EQ(static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_TOWER |
                                GameWorld::TYPE_SCRIPTED),
              member->type)
        << "the root's rule bits, the level's own INTERIOR bit";

    // What is the level's own stays its own, and the mission's state stays the root's.
    EXPECT_EQ(2, member->id);
    EXPECT_EQ("Inner", member->title);
    EXPECT_EQ(9, member->par_value);
    EXPECT_EQ(11u, member->rng_.state_);
    EXPECT_EQ(0u, member->tick_count_);
    EXPECT_EQ(0u, member->m_score[0]);
    EXPECT_EQ(0, member->enemy_freeze);
    EXPECT_TRUE(member->respawn.respawn_queue.empty());
    EXPECT_TRUE(member->campaign_vars.empty());
    expect_settings(root(), 3, "the root, after the settings were copied");
    expect_state(root(), 1, "the root");
    EXPECT_EQ(22u, root().rng_.state_);
}

TEST_F(Mission, handing_the_settings_again_after_a_load_restores_the_missions_rules)
{
    root().type = static_cast<char>(GameWorld::TYPE_TOWER | GameWorld::TYPE_CAN_EXIT_WHENEVER);
    set_settings(root(), 2);
    GameWorld& member = add_level(2);

    // What loading the level's file does: the world is cleared, then its own type is read.
    member.clear();
    member.type = static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_SCRIPTED);
    ASSERT_EQ(&root(), member.mission_root()) << "a cleared level stays in its mission";
    ASSERT_EQ(0, member.my_team) << "the clear dropped the settings";

    og::mission::hand_settings(root(), member);
    EXPECT_EQ(static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_TOWER |
                                GameWorld::TYPE_CAN_EXIT_WHENEVER),
              member.type);
    expect_settings(member, 2, "handed again");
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

// The level editor's Ctrl+PageDown takes a level out of the mission it holds.
// Break: erasing the level without moving the later levels' awake flags down
// (the level after it reads as asleep); leaving the removed level's arrival
// spot at its index (the level after it takes the removed one's spot).
TEST_F(Mission, taking_a_level_out_moves_the_later_levels_down_with_their_flags_and_spots)
{
    walker* hero = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    GameWorld& fourth = add_level(4);
    walker* in_third = spawn(third, 1, 320, 320);
    ASSERT_TRUE(og::mission::move_now(*hero, fourth, 64, 64));
    tick();
    ASSERT_TRUE(og::mission::is_awake(fourth));
    ASSERT_FALSE(og::mission::is_awake(second));
    ASSERT_FALSE(og::mission::is_awake(third));
    mission().set_arrival_spots({std::nullopt, og::mission::ArrivalSpot{2, 2, 16, 16},
                                 og::mission::ArrivalSpot{3, 3, 16, 16},
                                 og::mission::ArrivalSpot{4, 4, 16, 16}});

    EXPECT_EQ(nullptr, mission().remove_level(root())) << "the entry level stays";
    GameWorld stranger(5u);
    EXPECT_EQ(nullptr, mission().remove_level(stranger));
    EXPECT_EQ(4, mission().level_count());

    std::unique_ptr<GameWorld> removed = mission().remove_level(third);
    ASSERT_EQ(&third, removed.get());
    EXPECT_EQ(nullptr, removed->mission_root()) << "a lone world once out";
    EXPECT_TRUE(in_list(removed->oblist, in_third)) << "its objects go with it";
    EXPECT_EQ(3, mission().level_count());
    EXPECT_EQ(&second, og::mission::level_at(root(), 1));
    EXPECT_EQ(&fourth, og::mission::level_at(root(), 2));
    EXPECT_EQ(nullptr, og::mission::level_by_id(root(), 3));
    EXPECT_TRUE(og::mission::is_awake(fourth)) << "the awake flag moves down with its level";
    EXPECT_FALSE(og::mission::is_awake(second));
    const og::mission::ArrivalSpot* spot = mission().arrival_spot(2);
    ASSERT_NE(nullptr, spot);
    EXPECT_EQ(4, spot->x) << "the spot moves down with its level";
    EXPECT_EQ(nullptr, mission().arrival_spot(3));

    // A level past the noted spots has none to take out.
    mission().set_arrival_spots({std::nullopt});
    EXPECT_NE(nullptr, mission().remove_level(fourth));
    EXPECT_EQ(2, mission().level_count());
    EXPECT_EQ(nullptr, mission().arrival_spot(1));
}

// A carry hands the Mission object itself to the new root, so whatever it
// holds goes along (a field added to the class later included): its levels,
// which of them are awake, the moves queued and the outcome of the last ones,
// the arrival spots, the wakes a script asked for. Its census and exits, made
// for the world it left, are made afresh for the new root, even within the
// same tick. (A launch runs the entry level's on_load in the lobby's staged
// world and carries that world's mission into the playing one, so a wake its
// on_load asks for must survive the carry and wake the level on the first
// tick.)
// Break: copying the fields one by one into a new Mission (the arrival spots
// were left behind); keeping the routes the old root's census made; clearing
// the script's wakes in the carry.
TEST_F(Mission, a_carried_mission_is_the_same_object_with_every_field_it_held)
{
    GameWorld& held = hold_open(2);
    GameWorld& marked = add_level(3);
    root().below_link = GameWorld::StackLink{2, 0, 0};
    held.above_link = GameWorld::StackLink{1, 0, 0};
    wall(root(), 3, 3, PIX_ZSTAIR_DOWN);
    walker* first_marker = spawn(marked, 0, 200, 100, Order::Special, FAMILY_RESERVED_TEAM);
    og::mission::note_arrival_spots(root());
    walker* mover = spawn(root(), 0, 64, 64);
    walker* waiting = spawn(root(), 1, 128, 64);  // a foe: level 2 stays asleep
    ASSERT_TRUE(og::mission::move_now(*mover, marked, 400, 400));
    ASSERT_TRUE(og::mission::request_transfer(*waiting, held, 64, 64, TransferKind::Script));
    tick();  // level 3 wakes; the move of `waiting` is applied
    ASSERT_FALSE(mission().awake(1));
    ASSERT_TRUE(mission().awake(2));
    ASSERT_EQ(TransferOutcome::Moved, mission().last_outcome(waiting->entity_id()));
    ASSERT_TRUE(og::mission::request_transfer(*mover, root(), 96, 96, TransferKind::Script));
    og::mission::request_wake(held);  // what og.wake_level in an on_load asks
    ASSERT_FALSE(mission().awake(1)) << "a wake waits for the waking step of a tick";
    mission().routes().refresh(root());
    ASSERT_EQ(1u, mission().routes().level(0).down.size());
    og::mission::Mission* const carried = root().mission();

    // The new root: the same clock, a down stair elsewhere.
    GameWorld to(9u);
    to.clear();
    to.create_new_grid();
    to.id = 1;
    to.tick_count_ = root().tick_count_;
    to.below_link = GameWorld::StackLink{2, 0, 0};
    wall(to, 7, 7, PIX_ZSTAIR_DOWN);
    og::mission::carry_mission(root(), to);

    EXPECT_EQ(nullptr, root().mission()) << "the world it left is lone";
    ASSERT_EQ(carried, to.mission()) << "the very object changed hands";
    ASSERT_EQ(3, carried->level_count());
    EXPECT_EQ(&held, carried->level_at(1));
    EXPECT_EQ(&marked, carried->level_at(2));
    EXPECT_EQ(&to, carried->level_at(0));
    EXPECT_EQ(&to, &og::mission::root_of(marked));
    EXPECT_FALSE(carried->awake(1));
    EXPECT_TRUE(carried->awake(2));
    EXPECT_EQ(TransferOutcome::Moved, carried->last_outcome(waiting->entity_id()));
    ASSERT_EQ(1u, carried->transfers().size());
    EXPECT_EQ(mover->entity_id(), carried->transfers().front().entity_id);
    const og::mission::ArrivalSpot* spot = carried->arrival_spot(2);
    ASSERT_NE(nullptr, spot) << "the arrival spot noted at load came along";
    EXPECT_EQ(first_marker->xpos(), spot->x);
    EXPECT_EQ(first_marker->ypos(), spot->y);
    EXPECT_EQ(first_marker->sizex(), spot->w);
    EXPECT_EQ(first_marker->sizey(), spot->h);

    carried->routes().refresh(to);
    const auto& down = carried->routes().level(0).down;
    ASSERT_EQ(1u, down.size()) << "the new root's stairs are read";
    EXPECT_EQ(7, down.front().x);
    EXPECT_EQ(7, down.front().y);

    // The wake asked before the carry is the new root's to apply: level 2
    // still holds only a foe, so nothing but that request wakes it.
    to.tick();
    EXPECT_TRUE(carried->awake(1)) << "the script's wake came along and woke level 2";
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

    // A level that already holds an entity, in any of its lists, numbered it
    // from its own counter: its ids could be the root's, so it is refused.
    const auto holding = [this](const std::function<void(GameWorld&)>& fill) {
        auto level = std::make_unique<GameWorld>(5u);
        level->clear();
        level->entity_factory = root().entity_factory;
        fill(*level);
        return level;
    };
    auto with_walker = holding([](GameWorld& w) { w.add_ob(Order::Living, FAMILY_SOLDIER); });
    ASSERT_EQ(1u, with_walker->oblist.begin()->get()->entity_id())
        << "the id of the root's first walker";
    EXPECT_EQ(nullptr, mission().add_level(std::move(with_walker)));
    EXPECT_EQ(nullptr, mission().add_level(holding(
                           [](GameWorld& w) { w.add_fx_ob(Order::FX, FAMILY_FLASH); })));
    EXPECT_EQ(nullptr, mission().add_level(holding(
                           [](GameWorld& w) { w.add_weap_ob(Order::Weapon, FAMILY_KNIFE); })));
    EXPECT_EQ(nullptr, mission().add_level(holding([](GameWorld& w) {
                  w.dead_list.push_back(w.entity_factory(Order::Living, FAMILY_SOLDIER));
              })));
    EXPECT_EQ(3, mission().level_count());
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

TEST_F(Mission, every_field_of_the_missions_state_goes_to_the_level_being_run_and_back)
{
    root().type = static_cast<char>(GameWorld::TYPE_TOWER);
    GameWorld& member = add_level(2);
    spawn(member, 1, 64, 64);
    spawn(root(), 0, 64, 64);
    spawn(root(), 0, 96, 64);
    // What is each level's own.
    root().title = "Entry";
    root().par_value = 3;
    root().time_bonus_limit = 300;
    root().rng_.state_ = 22u;
    root().set_level_tick_count(5);
    root().above_link = GameWorld::StackLink{2, 0, 0};
    member.title = "Inner";
    member.type = static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_TOWER);
    member.par_value = 9;
    member.time_bonus_limit = 900;
    member.rng_.state_ = 11u;
    member.set_level_tick_count(7);
    member.below_link = GameWorld::StackLink{1, 0, 0};
    const int root_living = root().living_count;
    const int member_living = member.living_count;
    ASSERT_NE(root_living, member_living);
    const auto expect_own = [](const GameWorld& w, int id, const char* title, char type, short par,
                               short limit, std::uint32_t rng, std::uint32_t turns, int below,
                               int above, int living) {
        const std::string where = std::string("the own fields of ") + title;
        EXPECT_EQ(id, w.id) << where;
        EXPECT_EQ(title, w.title) << where;
        EXPECT_EQ(type, w.type) << where;
        EXPECT_EQ(par, w.par_value) << where;
        EXPECT_EQ(limit, w.time_bonus_limit) << where;
        EXPECT_EQ(rng, w.rng_.state_) << where;
        EXPECT_EQ(turns, w.level_tick_count()) << where;
        EXPECT_EQ(below, w.below_link.level_id) << where;
        EXPECT_EQ(above, w.above_link.level_id) << where;
        EXPECT_EQ(living, w.living_count) << where;
    };
    const auto expect_root_own = [&] {
        expect_own(root(), 1, "Entry", GameWorld::TYPE_TOWER, 3, 300, 22u, 5u, -1, 2, root_living);
    };
    const auto expect_member_own = [&] {
        expect_own(member, 2, "Inner",
                   static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_TOWER), 9, 900,
                   11u, 7u, 1, -1, member_living);
    };

    set_settings(root(), 1);
    set_state(root(), 1);
    {
        MissionLevelScope in_member(member);
        expect_settings(member, 1, "handed to the level");
        expect_state(member, 1, "handed to the level");
        expect_member_own();
        expect_root_own();
        set_settings(member, 2);
        set_state(member, 2);
    }
    expect_settings(root(), 2, "handed back to the root");
    expect_state(root(), 2, "handed back to the root");
    expect_root_own();
    expect_member_own();
}

// The settings are copied both ways, so the level that hands them keeps them:
// the root while another level runs, and a level after its turn (a member
// keeps the last settings it was handed).
// Break: hand_over moving the settings (the completed set is left empty).
TEST_F(Mission, a_scope_copies_the_settings_so_both_levels_keep_them)
{
    GameWorld& member = add_level(2);
    set_settings(root(), 1);
    {
        MissionLevelScope in_member(member);
        expect_settings(root(), 1, "the root, while the level runs");
    }
    expect_settings(member, 1, "the level, after its turn");
    expect_settings(root(), 1, "the root, after the level's turn");
}

TEST_F(Mission, only_the_level_that_holds_the_missions_state_may_be_current)
{
    GameWorld& second = add_level(2);
    GameWorld& third = add_level(3);
    root().respawn.respawn_queue.resize(2);
    const std::uint32_t clock = root().tick_count_;

    // A level made "the world" without a scope does not hold the mission's
    // state; a scope opened then takes it from the level that does.
    EXPECT_DEBUG_DEATH(
        {
            current_game->world = &second;
            {
                MissionLevelScope in_third(third);
            }
            current_game->world = &root();
        },
        "only while it holds");
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_EQ(2u, root().respawn.respawn_queue.size()) << "the root keeps its respawn queue";

    // The mission ticks only while its root holds the state.
    EXPECT_DEBUG_DEATH(
        {
            MissionLevelScope in_second(second);
            root().tick();
        },
        "while its root holds");
    EXPECT_EQ(clock, root().tick_count_);
    EXPECT_EQ(&root(), current_game->world);
    EXPECT_EQ(2u, root().respawn.respawn_queue.size());

    // Scopes nest: each hands the state on and back, and the root holds it at rest.
    {
        MissionLevelScope in_second(second);
        {
            MissionLevelScope in_third(third);
            EXPECT_EQ(2u, third.respawn.respawn_queue.size());
            third.respawn.respawn_queue.resize(4);
        }
        EXPECT_EQ(4u, second.respawn.respawn_queue.size());
    }
    EXPECT_EQ(4u, root().respawn.respawn_queue.size());
    root().tick();
    EXPECT_EQ(clock + 1, root().tick_count_) << "at rest the root holds the state and ticks";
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

TEST_F(Mission, an_ignored_dormant_or_hidden_walker_arrives_outside_the_collision_map)
{
    walker* ghost = spawn(root(), 0, 64, 64);
    ghost->set_hidden(true);
    walker* sleeper = spawn(root(), 0, 96, 64);
    sleeper->set_spawn_delay(5000);
    sleeper->set_dormant(true);
    walker* stain = spawn(root(), 0, 128, 64);
    stain->set_ignore(1);
    GameWorld& member = add_level(2);
    ASSERT_TRUE(og::mission::move_now(*ghost, member, 96, 96));
    // Each of the other two to the spot it already has.
    ASSERT_TRUE(og::mission::move_now(*sleeper, member, 96, 64));
    ASSERT_TRUE(og::mission::move_now(*stain, member, 128, 64));
    for (walker* w : {ghost, sleeper, stain})
    {
        EXPECT_FALSE(on_map(member, w)) << "family " << static_cast<int>(w->family()) << " at "
                                        << w->xpos();
        EXPECT_TRUE(in_list(member.oblist, w));
    }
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

// A mirror's move: the walker itself, to exactly the spot named, and nothing
// with it; a possessed host leaves its hidden rider where it was. Refused as
// move_now is.
TEST_F(Mission, move_exactly_moves_that_walker_alone_and_refuses_one_outside_the_mission)
{
    walker* rider = spawn(root(), 0, 64, 64);
    walker* host = spawn(root(), 1, 96, 64);
    ASSERT_TRUE(og::sim::possess(root(), *rider, *host, 0).ok);
    GameWorld& member = add_level(2);
    const int living_before = root().living_count;

    ASSERT_TRUE(og::mission::move_exactly(*host, member, 200, 216));
    EXPECT_TRUE(in_list(member.oblist, host));
    EXPECT_EQ(200, host->xpos());
    EXPECT_EQ(216, host->ypos());
    EXPECT_TRUE(on_map(member, host));
    EXPECT_FALSE(on_map(root(), host));
    EXPECT_TRUE(in_list(root().oblist, rider)) << "the rider stays behind";
    EXPECT_FALSE(in_list(member.oblist, rider));
    EXPECT_EQ(living_before - 1, root().living_count);
    EXPECT_TRUE(root().removed_entity_ids().empty()) << "a move logs no removal";

    // The rider's own move takes it too, still hidden and off the map.
    ASSERT_TRUE(og::mission::move_exactly(*rider, member, 200, 216));
    EXPECT_TRUE(in_list(member.oblist, rider));
    EXPECT_FALSE(on_map(member, rider));

    EXPECT_FALSE(og::mission::move_exactly(*host, member, 64, 64)) << "already there";
    walker* flash = root().add_fx_ob(Order::FX, FAMILY_FLASH);
    ASSERT_NE(nullptr, flash);
    EXPECT_FALSE(og::mission::move_exactly(*flash, member, 64, 64)) << "effects stay behind";
    GameWorld stranger(9u);
    stranger.clear();
    stranger.entity_factory = root().entity_factory;
    walker* outsider = stranger.add_ob(Order::Living, FAMILY_SOLDIER);
    EXPECT_FALSE(og::mission::move_exactly(*outsider, member, 64, 64));
    EXPECT_FALSE(og::mission::move_exactly(*host, stranger, 64, 64));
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

// A move refused (nothing clear where it lands) and a move dropped (its walker
// died before the moves were applied) tell the display nothing; the move that
// landed in the same tick tells its own.
// Break: the event pushed for every request applied, whatever its outcome.
TEST_F(Mission, a_refused_or_dropped_move_tells_the_display_nothing)
{
    walker* hero = spawn(root(), 0, 64, 64);
    walker* walled = spawn(root(), 0, 128, 64);
    walker* doomed = spawn(root(), 0, 96, 64);
    GameWorld& member = hold_open(2);
    for (int y = 6; y <= 14; ++y)
        for (int x = 21; x <= 29; ++x)
            wall(member, x, y);
    lua("og.register_level_hooks(1, {\n"
        "  on_tick = function(level, tick) og.find_by_id(" + std::to_string(doomed->entity_id()) +
        "):set_dead(1) end,\n"
        "})\n");
    ASSERT_TRUE(og::mission::request_transfer(*walled, member, 400, 160, TransferKind::Pad));
    ASSERT_TRUE(og::mission::request_transfer(*doomed, member, 200, 200, TransferKind::Pad));
    ASSERT_TRUE(og::mission::request_transfer(*hero, member, 160, 480, TransferKind::Pad));

    tw.events.clear();
    tick();
    ASSERT_EQ(TransferOutcome::Refused, mission().last_outcome(walled->entity_id()));
    ASSERT_EQ(TransferOutcome::Dropped, mission().last_outcome(doomed->entity_id()));
    ASSERT_EQ(TransferOutcome::Moved, mission().last_outcome(hero->entity_id()));
    og::test::expect_one_told_move(tw.events, hero->entity_id(), TransferKind::Pad, 0,
                                   og::mission::index_of(member), root().tick_count_);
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

// The id index rebuilds of each level of the mission, in index order.
std::vector<std::uint32_t> index_rebuilds(GameWorld& world)
{
    std::vector<std::uint32_t> rebuilds;
    for (int index = 0; index < og::mission::level_count(world); ++index)
        rebuilds.push_back(og::mission::level_at(world, index)->id_index_rebuilds_for_test());
    return rebuilds;
}

// Every level's index up to date: a lookup in each level rebuilds an index
// marked dirty.
void bring_indexes_up_to_date(std::initializer_list<walker*> one_per_level)
{
    for (walker* w : one_per_level)
        ASSERT_EQ(w, w->owning_world()->find_by_id(w->entity_id()));
}

// A lookup across a mission asks the levels in index order. A level that
// does not hold the id answers from its index, with no rebuild: an id held by
// the last level of three costs the two before it nothing, from whichever
// level the lookup starts.
// Break: og::mission::find_by_id asking each level's find_by_id first (it
// rebuilds the index of every level before the one that holds the id).
TEST_F(Mission, a_lookup_across_a_mission_rebuilds_no_index_for_an_id_its_last_level_holds)
{
    walker* const home = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* const middle = spawn(second, 1, 64, 64);
    GameWorld& third = add_level(3);
    walker* const last = spawn(third, 1, 64, 64);
    ASSERT_NO_FATAL_FAILURE(bring_indexes_up_to_date({home, middle, last}));
    const std::vector<std::uint32_t> before = index_rebuilds(root());

    EXPECT_EQ(last, og::mission::find_by_id(root(), last->entity_id()));
    EXPECT_EQ(last, og::mission::find_by_id(second, last->entity_id()));
    EXPECT_EQ(middle, og::mission::find_by_id(third, middle->entity_id()));
    EXPECT_EQ(home, og::mission::find_by_id(third, home->entity_id()));
    EXPECT_EQ(before, index_rebuilds(root())) << "no level's index was rebuilt";
}

// An index may hold an entry that no longer names its walker (the walker took
// another id in place). A lookup across a mission takes no such entry. When no
// level's index holds the id it asks every level's self-healing lookup, as a
// lookup always did: each level's index is rebuilt once, in index order, and
// a walker its level holds under an id no index knew is found.
// Break: find_in_index taking an entry whose walker has another id.
// Break: og::mission::find_by_id with no fall back to find_by_id.
TEST_F(Mission, a_lookup_across_a_mission_takes_no_stale_entry_and_heals_it_as_before)
{
    walker* const home = spawn(root(), 0, 64, 64);
    GameWorld& second = add_level(2);
    walker* const middle = spawn(second, 1, 64, 64);
    GameWorld& third = add_level(3);
    walker* const renamed = spawn(third, 1, 64, 64);
    const std::uint32_t old_id = renamed->entity_id();
    ASSERT_NO_FATAL_FAILURE(bring_indexes_up_to_date({home, middle, renamed}));
    std::vector<std::uint32_t> expected = index_rebuilds(root());
    const auto each_level_once_more = [&expected]() {
        for (std::uint32_t& count : expected)
            ++count;
    };

    renamed->set_entity_id(old_id + 1000u);
    EXPECT_EQ(nullptr, og::mission::find_by_id(root(), old_id))
        << "the third level's entry for the old id names a walker with another id";
    each_level_once_more();
    EXPECT_EQ(expected, index_rebuilds(root()))
        << "no level answered: each level's self-healing lookup rebuilt its index";
    EXPECT_EQ(renamed, og::mission::find_by_id(root(), old_id + 1000u))
        << "the healed index holds the walker under its new id";
    EXPECT_EQ(expected, index_rebuilds(root())) << "and answers with no rebuild";

    renamed->set_entity_id(old_id + 2000u);
    EXPECT_EQ(renamed, og::mission::find_by_id(second, old_id + 2000u))
        << "an id no index knows, held by the third level's list, is found by the heal";
    each_level_once_more();
    EXPECT_EQ(expected, index_rebuilds(root()));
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

// The label by the counters: in a stack of several levels each level is a
// story, counted from the bottom. A level with no stack link is a single
// level.
TEST_F(Mission, the_floor_label_counts_the_levels_of_a_stack_from_the_bottom)
{
    GameWorld& middle = add_level(2);
    GameWorld& bottom = add_level(3);
    GameWorld& apart = add_level(4);
    root().below_link = GameWorld::StackLink{2, 1, 2};
    middle.above_link = GameWorld::StackLink{1, -1, -2};
    middle.below_link = GameWorld::StackLink{3, 5, 0};
    bottom.above_link = GameWorld::StackLink{2, -5, 0};

    EXPECT_EQ("FLR: 1/3", floor_hud_label(bottom));
    EXPECT_EQ("FLR: 2/3", floor_hud_label(middle));
    EXPECT_EQ("FLR: 3/3", floor_hud_label(root())) << "a level's place is its place in the stack";
    EXPECT_EQ("", floor_hud_label(apart)) << "a level with no stack is one story";
}

// A tower floor with levels stacked under it keeps the floor's number (its
// entry level's), and every level of its stack shows it with its place.
TEST_F(Mission, a_tower_floor_s_stack_keeps_its_floor_number)
{
    root().type = GameWorld::TYPE_TOWER;
    root().id = static_cast<short>(og::kTowerGateLevel + 23);
    GameWorld& below = add_level(2);
    GameWorld& apart = add_level(5);
    ASSERT_NE(0, below.type & GameWorld::TYPE_TOWER) << "a member carries the tower bit";
    root().below_link = GameWorld::StackLink{2, 0, 0};
    below.above_link = GameWorld::StackLink{static_cast<short>(root().id), 0, 0};

    EXPECT_EQ("F23: 2/2", floor_hud_label(root()));
    EXPECT_EQ("F23: 1/2", floor_hud_label(below))
        << "a level under the tower floor shows that floor's number";
    EXPECT_EQ("FLR: 23", floor_hud_label(apart))
        << "a level of the floor outside its stack is a single story of it";
}


// --- The crowd: the head-count that throttles spawning ------------------------------

// A generator's roll alone: walker's act routines are protected, and a member
// pointer formed through a derived class reaches them on any walker (never
// instantiated).
struct GeneratorRoll : walker
{
    static bool roll(walker& w) { return (w.*(&GeneratorRoll::act_generate))(); }
};

// The first sim stream state from which a level-3 generator's level draw
// (bound 9) comes out at its highest, 8, and its threshold draw comes out
// under 8 (the roll wins) with every bound in `wins` and at 8 or more (the
// roll fails) with every bound in `fails`. 0 when no state up to a million
// does (the test then fails on it).
std::uint32_t roll_state(std::initializer_list<std::uint32_t> wins,
                         std::initializer_list<std::uint32_t> fails)
{
    for (std::uint32_t seed = 1; seed < 1000000u; ++seed)
    {
        og::sim::SimRandom probe(seed);
        if (probe.next(9) != 8)
            continue;
        const auto threshold = [&probe](std::uint32_t bound) {
            og::sim::SimRandom copy(probe.state_);
            return copy.next(bound);
        };
        const bool all_win = std::all_of(wins.begin(), wins.end(),
                                         [&](std::uint32_t b) { return threshold(b) < 8; });
        const bool all_fail = std::all_of(fails.begin(), fails.end(),
                                          [&](std::uint32_t b) { return threshold(b) >= 8; });
        if (all_win && all_fail)
            return seed;
    }
    ADD_FAILURE() << "no stream state up to a million rolls as asked";
    return 0;
}

// The state after `draws` draws from `state`.
std::uint32_t after_draws(std::uint32_t state, int draws)
{
    og::sim::SimRandom probe(state);
    for (int i = 0; i < draws; ++i)
        (void)probe.next(1000);
    return probe.state_;
}

class MissionCrowd : public Mission
{
protected:
    void SetUp() override { og::test::mount_core_pack(); }

    // A team-1 tower of generator level `level` at (x, y) in `world`,
    // mustering mages, idle and ready to fire.
    walker* tower(GameWorld& world, short x, short y, short level)
    {
        walker* gen = spawn(world, 1, x, y, Order::Generator, FAMILY_TOWER);
        MissionLevelScope in_level(world);
        gen->stats()->set_level(level);
        gen->set_act_type(ACT_GENERATE);
        gen->set_default_weapon(FAMILY_MAGE);
        gen->set_current_weapon(FAMILY_MAGE);
        gen->set_busy(0.0f);
        gen->set_ani_type(ANI_WALK);
        return gen;
    }

    // `count` more team-1 soldiers in `level`, in rows from its top-left.
    void crowd(GameWorld& level, int count)
    {
        for (int i = 0; i < count; ++i)
        {
            const int at = level.living_count;
            spawn(level, 1, static_cast<short>(32 + 20 * (at % 25)),
                  static_cast<short>(32 + 20 * (at / 25)));
        }
    }

    // The mages a fresh level-5 tower in the entry level musters in `acts`
    // turns from `seed`; the entry level is emptied again afterwards.
    int mages(int acts, std::uint32_t seed)
    {
        walker* gen = tower(root(), 400, 600, 5);
        root().rng_.state_ = seed;
        for (int i = 0; i < acts; ++i)
            (void)gen->act();
        const auto count = std::count_if(root().oblist.begin(), root().oblist.end(),
                                         [](const auto& uptr) {
                                             return uptr->query_order() == Order::Living &&
                                                    uptr->family() == FAMILY_MAGE;
                                         });
        root().delete_level_objects();
        return static_cast<int>(count);
    }
};

// A generator rolls against the livings of its whole mission (design 4.2):
// the same tower on the same stream musters far fewer mages beside a level
// that holds a crowd than beside an empty one, and none at all once the
// mission holds MAXOBS livings, though the tower's own level holds none.
// Break: act_generate reading its own level's living_count.
TEST_F(MissionCrowd, a_generator_rolls_against_the_livings_of_every_level_of_its_mission)
{
    GameWorld& beside = add_level(2);
    mission().set_awake(1, true);
    constexpr int kActs = 800;
    constexpr std::uint32_t kSeed = 0x5EED5EEDu;

    const int alone = mages(kActs, kSeed);
    crowd(beside, 120);
    ASSERT_EQ(120, og::mission::living_total(root()));
    const int beside_a_crowd = mages(kActs, kSeed);
    EXPECT_GT(alone, 0) << "the level-5 tower musters beside an empty level";
    EXPECT_LT(3 * beside_a_crowd, alone)
        << "beside 120 livings the tower musters " << beside_a_crowd << " mages, "
        << "beside none " << alone;

    crowd(beside, MAXOBS - 120);
    ASSERT_EQ(0, root().living_count);
    ASSERT_EQ(MAXOBS, og::mission::living_total(root()));
    EXPECT_EQ(0, mages(kActs, kSeed)) << "a full mission: the tower musters nothing";
    walker* gen = tower(root(), 400, 600, 5);
    root().rng_.state_ = kSeed;
    for (int i = 0; i < 20; ++i)
        (void)GeneratorRoll::roll(*gen);
    EXPECT_EQ(kSeed, root().rng_.state_) << "a full mission: the roll draws nothing";
}

// A sleeping level counts in the crowd: its livings take no turn, but they
// stand in the mission. The stream state below wins the roll against the
// entry level's own count (bound 300) and fails it against the mission's
// (300 + 8 * 20); either way the roll draws exactly twice, so the stream
// goes on as the classic one does.
// Break: a crowd that counts the awake levels only.
TEST_F(MissionCrowd, a_sleeping_level_counts_in_the_crowd_a_generator_rolls_against)
{
    GameWorld& sleeping = add_level(2);
    crowd(sleeping, 20);
    walker* gen = tower(root(), 400, 600, 3);
    ASSERT_FALSE(og::mission::is_awake(sleeping));
    ASSERT_EQ(0, root().living_count);
    ASSERT_EQ(20, og::mission::living_total(sleeping));
    const std::uint32_t state = roll_state({300}, {460});

    root().rng_.state_ = state;
    (void)GeneratorRoll::roll(*gen);
    EXPECT_EQ(ANI_WALK, gen->ani_type()) << "the twenty sleeping livings hold the roll back";
    EXPECT_EQ(after_draws(state, 2), root().rng_.state_) << "two draws, as ever";

    {
        MissionLevelScope in_level(sleeping);
        sleeping.delete_level_objects();
    }
    ASSERT_EQ(0, og::mission::living_total(root()));
    root().rng_.state_ = state;
    (void)GeneratorRoll::roll(*gen);
    EXPECT_EQ(ANI_ATTACK, gen->ani_type()) << "control: with the level beside emptied it fires";
}

// A lone level is a mission of one: its crowd is its own living_count, the
// bound the classic roll drew against (the old-game parity rows judge it,
// generator_saturation_scen99 among them). With five livings the state below
// wins (bound 340); one more living makes it fail (348), and so would a
// crowd that left the level's own livings out (300).
// Break: living_total answering anything but a lone world's living_count.
TEST_F(MissionCrowd, a_lone_levels_generator_rolls_against_its_own_livings_as_before)
{
    crowd(root(), 5);
    walker* first = tower(root(), 400, 600, 3);
    ASSERT_EQ(1, og::mission::level_count(root()));
    ASSERT_EQ(5, root().living_count);
    const std::uint32_t state = roll_state({340}, {348, 300});

    root().rng_.state_ = state;
    (void)GeneratorRoll::roll(*first);
    EXPECT_EQ(ANI_ATTACK, first->ani_type()) << "five livings: bound 340, the roll wins";

    crowd(root(), 1);
    walker* second = tower(root(), 400, 700, 3);
    root().rng_.state_ = state;
    (void)GeneratorRoll::roll(*second);
    EXPECT_EQ(ANI_WALK, second->ani_type()) << "six livings: bound 348, the same state fails";
    EXPECT_EQ(after_draws(state, 2), root().rng_.state_) << "two draws, as ever";
}

// A big slime splits only while the mission has room for one more body: a
// level beside it that holds the rest of MAXOBS refuses the split, though
// the slime stands alone in its own level (its gate reads og.living_count,
// the mission's head-count).
// Break: og.living_count answering the level being run alone.
TEST_F(MissionCrowd, a_big_slime_does_not_split_while_another_level_fills_the_mission)
{
    walker* slime = spawn(root(), 1, 400, 600, Order::Living, FAMILY_SLIME);
    living* body = dynamic_cast<living*>(slime);
    ASSERT_NE(nullptr, body);
    slime->stats()->set_level(3);
    GameWorld& other = add_level(2);
    crowd(other, MAXOBS - 1);
    ASSERT_EQ(1, root().living_count);
    ASSERT_EQ(MAXOBS, og::mission::living_total(root()));
    const FamilyDescriptor* desc = get_family_descriptor(FAMILY_SLIME);
    ASSERT_NE(nullptr, desc);
    EXPECT_FALSE(og::test::check_special_ai(*desc, body))
        << "the level beside holds the rest of MAXOBS: no split";

    {
        MissionLevelScope in_level(other);
        other.remove_ob(other.oblist.front().get());
    }
    ASSERT_EQ(MAXOBS - 1, og::mission::living_total(root()));
    EXPECT_TRUE(og::test::check_special_ai(*desc, body))
        << "control: one place left in the mission, the split is allowed";
}

}  // namespace
