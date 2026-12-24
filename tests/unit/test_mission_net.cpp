/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A mission of several levels over the network (docs/multi-level-design.md
// section 10): one keyframe or delta carries every level's entities, grid and
// state, a walker that changes level on the server changes level on the
// mirror, the server's work around a broadcast covers every level, and a
// replay of a mission records and verifies.

#include "../test_game_world_fixture.h"
#include "../test_zlib_helpers.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/runtime_trace.h>
#include <openglad/gameplay/dirty_field_bits.h>
#include <openglad/gameplay/event.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_action.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mode/mode_state.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/possession.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/resources/gloader.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using og::mission::MissionLevelScope;
using og::sim::WorldSnapshot;

loader& net_test_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

// The loader's walkers (sizes, stats, animations) for a world and, through
// add_level, every level of its mission: the server's walkers are made by
// add_ob and the mirror's by the snapshot apply, both through these.
void wire_loader(GameWorld& world)
{
    loader* game_loader = &net_test_loader();
    world.entity_factory = [game_loader](Order order, std::int32_t family) {
        return game_loader->create_walker_owned(order, family);
    };
    world.entity_configurator = [game_loader](walker& entity, Order order,
                                              std::int32_t family) -> const PixieData* {
        game_loader->set_walker(&entity, order, family);
        return game_loader->graphics_for(entity.query_order(), entity.family());
    };
    world.entity_derived_stats = [game_loader](walker* entity, Order order,
                                               std::int32_t family) {
        if (entity != nullptr)
            game_loader->set_derived_stats(entity, order, family);
    };
}

walker* find_in(const GameWorld::EntityList& list, std::uint32_t id)
{
    for (const auto& uptr : list)
    {
        if (uptr != nullptr && uptr->entity_id() == id)
            return uptr.get();
    }
    return nullptr;
}

std::vector<std::uint32_t> ids_of(const GameWorld::EntityList& list)
{
    std::vector<std::uint32_t> ids;
    for (const auto& uptr : list)
        ids.push_back(uptr->entity_id());
    return ids;
}

std::vector<unsigned char> grid_of(const GameWorld& level)
{
    return {level.grid.data.get(),
            level.grid.data.get() + static_cast<std::size_t>(level.grid.w) * level.grid.h};
}

unsigned char& cell(GameWorld& level, int cx, int cy)
{
    return level.grid.data[static_cast<std::size_t>(cx + cy * level.grid.w)];
}

bool on_map(const GameWorld& level, const walker* w)
{
    return level.myobmap != nullptr &&
           level.myobmap->walker_to_pos.find(const_cast<walker*>(w)) !=
               level.myobmap->walker_to_pos.end();
}

std::string difference(const std::optional<og::sim::ReplayVerificationFailure>& failure)
{
    return failure.has_value()
        ? failure->field + ": " + failure->expected_value + " vs " + failure->actual_value
        : std::string("none");
}

// One side of a link (the server's world or a mirror): a world of level 1
// that is the root of a mission of the given other levels, all of the same
// grid size, with the loader's walkers. No other level: a lone world.
class MissionSide
{
public:
    explicit MissionSide(std::initializer_list<int> member_ids = {})
    {
        wire_loader(root());
        root().my_team = 0;
        for (const int id : member_ids)
        {
            auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(id) * 977u);
            level->clear();
            level->create_new_grid();
            level->id = id;
            EXPECT_NE(nullptr, og::mission::make_root(root()).add_level(std::move(level)));
        }
    }

    GameWorld& root() { return tw_.world(); }
    GameWorld& level(int index) { return *og::mission::level_at(root(), index); }
    og::sim::SimEventLog& events() { return tw_.events; }

    // Runs fn with this side's gameplay context installed (the other side's
    // may be the current one).
    template <typename Fn>
    decltype(auto) run(Fn&& fn)
    {
        ScopedGameplayContext context(tw_.level, tw_.save, tw_.events, cfg);
        return fn();
    }

    // A stationary soldier of `team` at (x, y) in level `index`.
    walker* living(int index, int team, short x, short y)
    {
        return run([&] {
            GameWorld& in = level(index);
            MissionLevelScope in_level(in);
            walker* w = in.add_ob(Order::Living, FAMILY_SOLDIER);
            EXPECT_NE(nullptr, w);
            w->set_team_num(static_cast<unsigned char>(team));
            w->set_real_team_num(255);
            w->set_act_type(ACT_CONTROL);
            w->setxy(x, y);
            return w;
        });
    }

    void tick(int count = 1)
    {
        run([&] {
            for (int i = 0; i < count; ++i)
                root().tick();
        });
    }

    bool awake(int index) { return og::mission::is_awake(level(index)); }

private:
    TestGameWorld tw_{1};
};

// A server over `host` and one client over `mirror` (null: a client with no
// world), linked in process with every message round-tripped through the wire
// and compared field by field (the transport's serialization check). The
// server's runtime trace tells what kind of snapshot each step broadcast.
class Link
{
public:
    Link(MissionSide& host, MissionSide* mirror) : host_(host), mirror_(mirror)
    {
        og::runtime::set_runtime_trace_enabled(true);
        og::runtime::clear_runtime_trace();
        og::sim::InProcessTransport::Options options;
        options.validate_serialization = true;
        server_transport_ = og::sim::InProcessTransport::create_server(options);
        server_transport_->accept_connections();
        client_transport_ = server_transport_->create_client_transport();
        peer_ = client_transport_->local_peer_id();
        server_ = std::make_unique<og::sim::GameServer>(host.root(), host.events(),
                                                        *server_transport_);
        client_ = std::make_unique<og::sim::GameClient>(
            *client_transport_, peer_, mirror != nullptr ? &mirror->root() : nullptr);
        host.run([&] { server_->connect_client(peer_); });
    }

    ~Link()
    {
        og::runtime::clear_runtime_trace();
        og::runtime::set_runtime_trace_enabled(false);
    }
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    void bind(walker* hero)
    {
        host_.run([&] { server_->bind_player(peer_, 0u, 0, hero); });
    }

    // One server tick and broadcast, then the client takes what came (the
    // last frame's smoothing finished: alpha 1).
    void step()
    {
        og::runtime::clear_runtime_trace();
        host_.run([&] { server_->step(); });
        broadcast_.clear();
        for (const og::runtime::RuntimeTraceRecord& record : og::runtime::drain_runtime_trace())
        {
            if (record.category != "game_server")
                continue;
            if (record.event == "broadcast_delta_snapshot")
                broadcast_ = "delta";
            else if (record.event.starts_with("broadcast_keyframe"))
                broadcast_ = "keyframe";
        }
        if (mirror_ != nullptr)
            mirror_->run([&] { client_->poll_messages(1.0f); });
        else
            client_->poll_messages(1.0f);
    }

    // Steps until the client holds a baseline and the server streams it
    // deltas.
    void sync()
    {
        for (int i = 0; i < 4; ++i)
            step();
        ASSERT_TRUE(client_->baseline().has_value());
        ASSERT_EQ(host_.root().tick_count_, client_->last_seen_server_tick());
    }

    void send(const InputState& input)
    {
        client_->send_input(input, host_.root().tick_count_ + 1u);
    }

    void drop() { client_transport_->disconnect(peer_); }

    og::sim::GameServer& server() { return *server_; }
    og::sim::GameClient& client() { return *client_; }
    // What the last step broadcast: "delta", "keyframe" or nothing.
    const std::string& broadcast() const { return broadcast_; }

private:
    MissionSide& host_;
    MissionSide* mirror_;
    std::shared_ptr<og::sim::InProcessTransport> server_transport_;
    std::shared_ptr<og::sim::InProcessTransport> client_transport_;
    og::sim::PeerId peer_ = 0;
    std::unique_ptr<og::sim::GameServer> server_;
    std::unique_ptr<og::sim::GameClient> client_;
    std::string broadcast_;
};

// The id index rebuilds of each level of `side`'s mission, in index order.
std::vector<std::uint32_t> index_rebuilds(MissionSide& side)
{
    std::vector<std::uint32_t> rebuilds;
    for (int index = 0; index < og::mission::level_count(side.root()); ++index)
        rebuilds.push_back(side.level(index).id_index_rebuilds_for_test());
    return rebuilds;
}

InputState holding(InputAction action)
{
    InputState input;
    input.clear();
    input.players[0].held[static_cast<int>(action)] = true;
    return input;
}

} // namespace

// --- The snapshot of a mission ------------------------------------------------

// A keyframe of a mission of three levels carries every level: the mirror,
// built as the same mission, holds each level's entities in order, its grid,
// awake flag, random state, tick and living counts after the apply, and a
// keyframe of the mirror is the server's, hash included.
// Break: capture_entity_list stamping no level index (every record lands in
// the entry level).
TEST(MissionNet, a_keyframe_of_a_three_level_mission_round_trips_every_level)
{
    MissionSide host({2, 3});
    host.living(0, 0, 160, 160);
    host.living(1, 1, 320, 320);
    host.living(1, 0, 96, 96); // a friend: level 2 wakes
    host.living(2, 1, 400, 200);
    cell(host.level(1), 3, 4) = PIX_WALL2;
    cell(host.level(2), 5, 6) = PIX_WALL2;
    host.tick(3);
    ASSERT_TRUE(host.awake(1));
    ASSERT_FALSE(host.awake(2));
    ASSERT_GT(host.level(1).level_tick_count(), 0u);

    // A consuming capture first, so the keyframe carries no removed ids.
    const WorldSnapshot keyframe = host.run([&] {
        (void)og::sim::capture_snapshot(host.root());
        return og::sim::capture_keyframe_snapshot(host.root());
    });
    ASSERT_EQ(2u, keyframe.members.size());
    const WorldSnapshot decoded =
        og::sim::deserialize_snapshot(og::sim::serialize_snapshot(keyframe));
    EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(0, keyframe, decoded)));

    MissionSide mirror({2, 3});
    ASSERT_TRUE(og::sim::apply_snapshot(mirror.root(), decoded));
    for (int index = 0; index < 3; ++index)
    {
        SCOPED_TRACE(index);
        EXPECT_EQ(ids_of(host.level(index).oblist), ids_of(mirror.level(index).oblist));
        EXPECT_FALSE(mirror.level(index).oblist.empty());
        EXPECT_EQ(grid_of(host.level(index)), grid_of(mirror.level(index)));
        EXPECT_EQ(host.awake(index), mirror.awake(index));
        EXPECT_EQ(host.level(index).rng_.state_, mirror.level(index).rng_.state_);
        EXPECT_EQ(host.level(index).level_tick_count(), mirror.level(index).level_tick_count());
        EXPECT_EQ(host.level(index).living_count, mirror.level(index).living_count);
    }
    EXPECT_EQ(PIX_WALL2, cell(mirror.level(1), 3, 4));
    EXPECT_EQ(PIX_WALL2, cell(mirror.level(2), 5, 6));

    const WorldSnapshot again =
        mirror.run([&] { return og::sim::peek_keyframe_snapshot(mirror.root()); });
    EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(0, keyframe, again)));
    EXPECT_EQ(keyframe.snapshot_hash, og::sim::compute_snapshot_hash(again));
}

// A lone world's keyframe keeps the layout it had before missions, apart from
// the format byte (19), every entity record and a zero member count at the
// very end. A record no longer carries the floor the entity stood on (one
// byte) and its height for collisions (sizez, two bytes), and it ends with
// one byte more, its level index (0). (A level with respawn anchors, which a
// classic level never has, carries one more byte per anchor: its level
// index.)
// Break: serialize_member_tail left out of the keyframe payload.
// Break: the sizez and floor fields, their dirty bits and table rows put back.
TEST(MissionNet, a_lone_worlds_keyframe_differs_from_the_old_layout_by_the_level_and_floor_bytes_only)
{
    MissionSide lone;
    lone.living(0, 1, 160, 160);
    const WorldSnapshot keyframe =
        lone.run([&] { return og::sim::capture_keyframe_snapshot(lone.root()); });
    ASSERT_TRUE(keyframe.members.empty());
    const std::vector<std::uint8_t> wire = og::sim::serialize_snapshot(keyframe);
    const std::size_t payload_length =
        static_cast<std::size_t>(wire[2]) | (static_cast<std::size_t>(wire[3]) << 8);
    const std::vector<std::uint8_t> payload = og::test_zlib::inflate_for_test(
        wire.data() + og::sim::kTransportHeaderSize, payload_length);

    // The old layout: the format byte, the 539 bytes of the world state, the
    // grid block (2 sizes, 2 flags, the u32 size, the grid, the u32 tile
    // count), no guys (u32), one ob record (u32 count first), no effects, no
    // weapons, no removed ids (a u32 count each). A record is the guy id and
    // the entity id (u32 each) and the 275 bytes of every field of protocol
    // v23 (dirty bits 1-97), of which sizez (i16) and floor (u8) are gone.
    constexpr std::size_t kWorldStateBytes = 539;
    constexpr std::size_t kOldRecordBytes = 4 + 4 + 275;
    constexpr std::size_t kFloorAndSizezBytes = 1 + 2;
    constexpr std::size_t kRecordFieldBytes = kOldRecordBytes - kFloorAndSizezBytes;
    const std::size_t grid_bytes =
        static_cast<std::size_t>(lone.root().grid.w) * lone.root().grid.h;
    const std::size_t records_offset = 1 + kWorldStateBytes + 4 + 4 + grid_bytes + 4 + 4 + 4;
    const std::size_t old_size = records_offset + kOldRecordBytes + 4 + 4 + 4;

    EXPECT_EQ(og::sim::kSnapshotFormatVersion, payload[0]);
    EXPECT_EQ(19u, payload[0]) << "the format byte";
    ASSERT_EQ(old_size - kFloorAndSizezBytes + 1 + 1, payload.size())
        << "no floor or sizez bytes, one level byte, one member count";
    EXPECT_EQ(0u, payload[records_offset + kRecordFieldBytes]) << "the record ends with level 0";
    EXPECT_EQ(0u, payload.back()) << "the payload ends with a zero member count";

    // The byte after the record's other fields is its level index.
    std::vector<std::uint8_t> moved = payload;
    moved[records_offset + kRecordFieldBytes] = 7;
    std::vector<std::uint8_t> framed(wire.begin(), wire.begin() + og::sim::kTransportHeaderSize);
    const std::vector<std::uint8_t> deflated = og::test_zlib::deflate_for_test(moved);
    framed[2] = static_cast<std::uint8_t>(deflated.size() & 0xffu);
    framed[3] = static_cast<std::uint8_t>((deflated.size() >> 8) & 0xffu);
    framed.insert(framed.end(), deflated.begin(), deflated.end());
    const WorldSnapshot read = og::sim::deserialize_snapshot(framed);
    ASSERT_EQ(1u, read.oblist.size());
    EXPECT_EQ(7u, read.oblist[0].level_index);
}

// No snapshot names more levels than a mission holds (32, the entry level
// and 31 others): the writer refuses to write one and the reader to read one.
// Break: deserialize_member_tail without its count check.
TEST(MissionNet, a_snapshot_of_more_levels_than_a_mission_holds_is_refused)
{
    MissionSide lone;
    lone.living(0, 1, 160, 160);
    WorldSnapshot most =
        lone.run([&] { return og::sim::capture_keyframe_snapshot(lone.root()); });
    constexpr auto kMostLevels = static_cast<std::size_t>(og::mission::kMaxLevels);
    most.members.resize(kMostLevels - 1);
    for (og::sim::MemberSnapshot& member : most.members)
    {
        member.grid_width = 1;
        member.grid_height = 1;
    }
    const std::vector<std::uint8_t> wire = og::sim::serialize_snapshot(most);
    EXPECT_EQ(kMostLevels - 1, og::sim::deserialize_snapshot(wire).members.size())
        << "31 other levels are a mission's most";

    // The same payload with a 32nd other level: the count byte says 32 and
    // one more well-formed level follows (each is 27 bytes: number, awake,
    // random state, tick, living count and an empty grid block of 1 x 1).
    constexpr std::size_t kMemberBytes = 2 + 1 + 4 + 4 + 4 + (1 + 1 + 1 + 1 + 4 + 4);
    const std::size_t payload_length =
        static_cast<std::size_t>(wire[2]) | (static_cast<std::size_t>(wire[3]) << 8);
    std::vector<std::uint8_t> payload = og::test_zlib::inflate_for_test(
        wire.data() + og::sim::kTransportHeaderSize, payload_length);
    const std::size_t count_at = payload.size() - (kMostLevels - 1) * kMemberBytes - 1;
    ASSERT_EQ(kMostLevels - 1, payload[count_at]) << "the member count";
    payload[count_at] = static_cast<std::uint8_t>(kMostLevels);
    const std::vector<std::uint8_t> last_level(
        payload.end() - static_cast<std::ptrdiff_t>(kMemberBytes), payload.end());
    payload.insert(payload.end(), last_level.begin(), last_level.end());
    std::vector<std::uint8_t> framed(wire.begin(), wire.begin() + og::sim::kTransportHeaderSize);
    const std::vector<std::uint8_t> deflated = og::test_zlib::deflate_for_test(payload);
    framed[2] = static_cast<std::uint8_t>(deflated.size() & 0xffu);
    framed[3] = static_cast<std::uint8_t>((deflated.size() >> 8) & 0xffu);
    framed.insert(framed.end(), deflated.begin(), deflated.end());
    EXPECT_THROW((void)og::sim::deserialize_snapshot(framed), std::runtime_error);

    most.members.resize(kMostLevels);
    EXPECT_THROW((void)og::sim::serialize_snapshot(most), std::runtime_error);
}

// The comparison behind replay checks and the transport's serialization check
// names a difference in the tail, in an entity's level or home level, or in a
// respawn anchor's or a respawn entry's level, field by field.
// Break: compare_world_snapshot without compare_members.
// Break: compare_entity_snapshot without its spawn_level row.
// Break: the respawn entry comparison without its level_index row.
TEST(MissionNet, the_first_difference_names_a_differing_tail_field)
{
    WorldSnapshot expected;
    expected.members.resize(2);
    expected.members[1].rng_state = 5;
    expected.oblist.resize(1);
    expected.oblist[0].level_index = 1;

    WorldSnapshot actual = expected;
    actual.members[1].rng_state = 6;
    std::optional<og::sim::ReplayVerificationFailure> failure =
        og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("members[1].rng_state", failure->field);
    EXPECT_EQ("5", failure->expected_value);
    EXPECT_EQ("6", failure->actual_value);

    actual = expected;
    actual.members[0].grid_dirty_tiles.push_back({1, 2, 3});
    failure = og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("members[0].grid_dirty_tiles.size", failure->field);

    actual = expected;
    actual.members.pop_back();
    failure = og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("members.size", failure->field);

    actual = expected;
    actual.oblist[0].level_index = 2;
    failure = og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("oblist[0].level_index", failure->field);

    actual = expected;
    actual.respawn.anchor_level[1][0] = 3;
    failure = og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("respawn.anchor_level[1][0]", failure->field);

    actual = expected;
    actual.oblist[0].spawn_level = 1;
    failure = og::sim::find_first_snapshot_difference(4, expected, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("oblist[0].spawn_level", failure->field) << "the home level";
    EXPECT_EQ("0", failure->expected_value);
    EXPECT_EQ("1", failure->actual_value);

    WorldSnapshot queued = expected;
    queued.respawn.respawn_queue.resize(1);
    actual = queued;
    actual.respawn.respawn_queue[0].level_index = 2;
    failure = og::sim::find_first_snapshot_difference(4, queued, actual);
    ASSERT_TRUE(failure.has_value());
    EXPECT_EQ("respawn.respawn_queue[0].level_index", failure->field)
        << "the level the body lies in";
    EXPECT_EQ("0", failure->expected_value);
    EXPECT_EQ("2", failure->actual_value);
}

// An event's level rides the wire in both event batches.
// Break: deserialize_event_payload not reading the level byte.
TEST(MissionNet, an_events_level_rides_the_wire)
{
    og::sim::SimEventBatch batch;
    batch.sequence = 9;
    og::sim::Event tile;
    tile.kind = og::sim::EventKind::DamageTile;
    tile.a = 40;
    tile.b = 56;
    tile.level = 3;
    batch.events.push_back(tile);

    const og::sim::SimEventBatch flow = og::sim::deserialize_game_flow_event_batch(
        og::sim::serialize_game_flow_event_batch(batch));
    ASSERT_EQ(1u, flow.events.size());
    EXPECT_EQ(3u, flow.events[0].level);
    EXPECT_EQ(tile, flow.events[0]);

    const og::sim::SimEventBatch sim = og::sim::deserialize_sim_event_batch(
        og::sim::serialize_sim_event_batch(batch));
    ASSERT_EQ(1u, sim.events.size());
    EXPECT_EQ(3u, sim.events[0].level);
}

// A record naming a level the mirror's mission does not have is dropped: the
// entity is made in no level, and the rest of the snapshot applies.
// Break: such a record put in the entry level instead of dropped.
TEST(MissionNet, a_record_naming_a_level_out_of_range_is_dropped)
{
    MissionSide host({2});
    walker* kept = host.living(0, 1, 160, 160);
    walker* stray = host.living(1, 1, 320, 320);
    WorldSnapshot keyframe =
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });
    for (og::sim::EntitySnapshot& record : keyframe.oblist)
    {
        if (record.entity_id == stray->entity_id())
            record.level_index = 2;
    }

    MissionSide mirror({2});
    EXPECT_TRUE(og::sim::apply_snapshot(mirror.root(), keyframe));
    EXPECT_NE(nullptr, find_in(mirror.level(0).oblist, kept->entity_id()));
    EXPECT_EQ(nullptr, og::mission::find_by_id(mirror.root(), stray->entity_id()));
    EXPECT_TRUE(mirror.level(1).oblist.empty());
}

// A respawn anchor whose level index is not below the mission's level count
// crosses the wire as it was written, and the apply drops it as it drops such
// a record: the anchors after it close up, so every anchor the mirror keeps
// stands in one of its levels (a script asking for one answers that level).
// Break: apply_mode_state copying every carried anchor (the mirror keeps three
// anchors, the second naming a level it does not hold).
TEST(MissionNet, a_respawn_anchor_naming_a_level_out_of_range_is_dropped)
{
    MissionSide host({2});
    og::sim::RespawnState& written = host.root().respawn;
    const short xs[] = {96, 128, 160};
    const std::uint8_t levels[] = {0, 2, 1};
    written.anchor_count[1] = 3;
    for (int i = 0; i < 3; ++i)
    {
        written.anchor_x[1][i] = xs[i];
        written.anchor_y[1][i] = 64;
        written.anchor_level[1][i] = levels[i];
    }
    const WorldSnapshot keyframe = og::sim::deserialize_snapshot(og::sim::serialize_snapshot(
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); })));
    ASSERT_EQ(3, keyframe.respawn.anchor_count[1]);
    EXPECT_EQ(2, keyframe.respawn.anchor_level[1][1]);

    MissionSide mirror({2});
    EXPECT_TRUE(og::sim::apply_snapshot(mirror.root(), keyframe));
    const og::sim::RespawnState& kept = mirror.root().respawn;
    ASSERT_EQ(2, kept.anchor_count[1]);
    EXPECT_EQ(96, kept.anchor_x[1][0]);
    EXPECT_EQ(0, kept.anchor_level[1][0]);
    EXPECT_EQ(160, kept.anchor_x[1][1]);
    EXPECT_EQ(64, kept.anchor_y[1][1]);
    EXPECT_EQ(1, kept.anchor_level[1][1]);
}

// A keyframe of another mission than the mirror's (here a level of another
// number) is refused whole: nothing of it is applied, and the client counts
// it as a strike until the session ends as unrecoverably out of step.
// Break: apply_snapshot without its mission shape check.
TEST(MissionNet, a_keyframe_of_another_mission_strikes)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    MissionSide mirror({3});
    Link link(host, &mirror);
    link.bind(hero);
    for (int i = 0; i < 8 && !link.client().fatal_desync(); ++i)
        link.step();
    EXPECT_TRUE(link.client().fatal_desync());
    EXPECT_TRUE(mirror.root().oblist.empty()) << "nothing of the snapshot was applied";
    EXPECT_TRUE(mirror.level(1).oblist.empty());
}

namespace {

// The server's snapshots of a two-level mission (a hero in the entry level, a
// foe in the other) reach `mirror` until the client gives up as out of step.
// Every apply must be refused whole: no level of the mirror gains a walker.
void expect_every_snapshot_refused(MissionSide& mirror)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    host.living(1, 1, 320, 320);
    {
        const WorldSnapshot keyframe =
            host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });
        EXPECT_FALSE(mirror.run([&] { return og::sim::apply_snapshot(mirror.root(), keyframe); }));
    }
    Link link(host, &mirror);
    link.bind(hero);
    for (int i = 0; i < 8 && !link.client().fatal_desync(); ++i)
        link.step();
    EXPECT_TRUE(link.client().fatal_desync());
    for (int index = 0; index < og::mission::level_count(mirror.root()); ++index)
        EXPECT_TRUE(mirror.level(index).oblist.empty()) << "level " << index << " gained walkers";
}

} // namespace

// A keyframe of a mission with another count of levels is refused whole,
// whether the mirror holds fewer levels (a lone world: the snapshot's other
// level is never looked up in it) or more.
// Break: snapshot_fits_mission without its count comparison.
TEST(MissionNet, a_keyframe_of_another_count_of_levels_strikes)
{
    {
        SCOPED_TRACE("a lone mirror");
        MissionSide lone;
        expect_every_snapshot_refused(lone);
    }
    {
        SCOPED_TRACE("a mirror of three levels");
        MissionSide larger({2, 3});
        expect_every_snapshot_refused(larger);
    }
}

// A keyframe whose other level has the mirror's number but another grid size
// is refused whole, entities included, not only its grid.
// Break: snapshot_fits_mission without its grid size comparison.
TEST(MissionNet, a_keyframe_whose_level_has_another_grid_size_strikes)
{
    MissionSide narrower({2});
    narrower.level(1).resize_grid(30, 60);
    ASSERT_EQ(30, narrower.level(1).grid.w);
    expect_every_snapshot_refused(narrower);
}

// The session's settings ride the snapshot in the entry level's state, and
// the apply hands them to every other level of the mirror, which drawing
// code reads where a walker stands; the settings the mirror holds itself (the
// completed levels, from its own save) reach every level too, after the
// level scopes of the apply have handed the mission's state back and forth.
// Break: the level scope's hand-over not copying the settings (each level of
// the apply is entered under its scope after the entry level took them).
TEST(MissionNet, a_snapshot_hands_the_sessions_settings_to_every_level_of_the_mirror)
{
    MissionSide host({2, 3});
    host.living(0, 0, 160, 160);
    host.root().difficulty = 3;
    host.root().new_specials = 1;
    host.root().gameplay_fixes = 1;
    host.root().generator_rate = 2;
    host.root().respawn_mode = 1;
    host.root().timer_wait = 7;
    MissionSide mirror({2, 3});
    mirror.root().completed_levels = {1, 4, 9};
    ASSERT_TRUE(mirror.level(1).completed_levels.empty()) << "the set the level was loaded with";
    ASSERT_NE(host.root().difficulty, mirror.level(1).difficulty);
    ASSERT_NE(host.root().new_specials, mirror.level(1).new_specials);
    ASSERT_NE(host.root().gameplay_fixes, mirror.level(1).gameplay_fixes);
    ASSERT_NE(host.root().generator_rate, mirror.level(1).generator_rate);
    ASSERT_NE(host.root().respawn_mode, mirror.level(1).respawn_mode);
    ASSERT_NE(host.root().timer_wait, mirror.level(1).timer_wait);

    const WorldSnapshot keyframe =
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });
    ASSERT_TRUE(mirror.run([&] { return og::sim::apply_snapshot(mirror.root(), keyframe); }));
    for (int index = 1; index < 3; ++index)
    {
        SCOPED_TRACE(index);
        const GameWorld& level = mirror.level(index);
        EXPECT_EQ(3, level.difficulty);
        EXPECT_EQ(1, level.new_specials);
        EXPECT_EQ(1, level.gameplay_fixes);
        EXPECT_EQ(2, level.generator_rate);
        EXPECT_EQ(1, level.respawn_mode);
        EXPECT_EQ(7, static_cast<int>(level.timer_wait));
        EXPECT_EQ((std::set<int>{1, 4, 9}), level.completed_levels);
    }
}

// --- A move between levels -----------------------------------------------------

// The delta of the tick a walker changes level carries its full record with
// the new level and no removal, and the client's bookkeeping keeps it known.
// Break: capture_entity_list stamping no level index.
TEST(MissionNet, a_move_between_levels_sends_the_full_record_and_no_removal)
{
    MissionSide host({2});
    walker* mover = host.living(0, 1, 320, 320);
    const std::uint32_t id = mover->entity_id();
    og::sim::PerClientState state;
    host.run([&] {
        og::sim::seed_client_snapshot_baseline(state,
                                               og::sim::capture_keyframe_snapshot(host.root()));
        (void)og::sim::capture_snapshot(host.root());
        ASSERT_TRUE(og::mission::move_now(*mover, host.level(1), 480, 400));
        const WorldSnapshot snapshot = og::sim::capture_snapshot(host.root());
        og::sim::accumulate_snapshot_for_client(state, snapshot);
        const WorldSnapshot delta = og::sim::consume_delta_snapshot_for_client(state, snapshot);

        const auto records = std::count_if(delta.oblist.begin(), delta.oblist.end(),
                                           [id](const og::sim::EntitySnapshot& r) {
                                               return r.entity_id == id;
                                           });
        ASSERT_EQ(1, records) << "one record, no removal beside it";
        const auto record = std::find_if(delta.oblist.begin(), delta.oblist.end(),
                                         [id](const og::sim::EntitySnapshot& r) {
                                             return r.entity_id == id;
                                         });
        EXPECT_EQ(1u, record->level_index);
        for (std::uint8_t bit = 0; bit < og::dirty::FIELD_COUNT; ++bit)
            EXPECT_NE(0u, record->dirty_mask[bit / 64] & (1ULL << (bit % 64))) << int(bit);
        EXPECT_EQ(480, record->xpos);
        EXPECT_TRUE(std::find(delta.removed_entity_ids.begin(), delta.removed_entity_ids.end(),
                              id) == delta.removed_entity_ids.end());
        EXPECT_EQ(og::sim::SnapshotEntityListKind::Ob, state.known_entity_lists.at(id));
    });
}

// A walker that changes level on the server changes level on the mirror with
// the delta of that very tick: the same object with the same id (it keeps
// the damage numbers only the mirror holds), in the other level's list and
// collision map, its fields the server's.
// Break: apply_snapshot without move_walkers_to_their_levels (the mirror
// removes the walker and makes a new one).
TEST(MissionNet, a_walker_that_changes_level_arrives_in_the_mirrors_level_by_that_ticks_delta)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* mover = host.living(0, 1, 320, 320);
    const std::uint32_t id = mover->entity_id();
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    walker* const mirrored = find_in(mirror.level(0).oblist, id);
    ASSERT_NE(nullptr, mirrored);
    // A floating number the mirror shows; a walker made anew has none.
    mirrored->damage_numbers.emplace_back(320.0f, 300.0f, 4.0f, static_cast<unsigned char>(2));

    host.run([&] { ASSERT_TRUE(og::mission::move_now(*mover, host.level(1), 480, 400)); });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_EQ(host.root().tick_count_, link.client().last_seen_server_tick());
    EXPECT_EQ(mirrored, find_in(mirror.level(1).oblist, id)) << "the same object, moved";
    ASSERT_NE(nullptr, find_in(mirror.level(1).oblist, id));
    EXPECT_EQ(1u, find_in(mirror.level(1).oblist, id)->damage_numbers.size())
        << "not removed and made anew";
    EXPECT_EQ(nullptr, find_in(mirror.level(0).oblist, id));
    EXPECT_EQ(mover->xpos(), mirrored->xpos());
    EXPECT_EQ(mover->ypos(), mirrored->ypos());
    EXPECT_EQ(mover->stats()->hitpoints(), mirrored->stats()->hitpoints());
    EXPECT_EQ(mover->team_num(), mirrored->team_num());
    EXPECT_TRUE(on_map(mirror.level(1), mirrored));
    EXPECT_FALSE(on_map(mirror.level(0), mirrored));
    EXPECT_EQ(host.level(0).living_count, mirror.level(0).living_count);
    EXPECT_EQ(host.level(1).living_count, mirror.level(1).living_count);
}

// A possessed host whose ride ended on the tick it changed level leaves its
// former rider behind: on the mirror, which still holds the two linked, the
// host's move carries nobody, and the rider stays the same object in the
// level its own record names.
// Break: move_walkers_to_their_levels moving with og::mission::move_now (the
// mirror's stale link drags the rider along, and the level it was dragged to
// removes it).
TEST(MissionNet, a_ride_that_ended_as_its_host_moved_leaves_the_rider_where_its_record_says)
{
    MissionSide host({2});
    walker* rider = host.living(0, 0, 160, 160);
    walker* ridden = host.living(0, 1, 224, 160);
    ridden->set_act_type(ACT_GUARD); // a seat's body is never taken
    host.run([&] { ASSERT_TRUE(og::sim::possess(host.root(), *rider, *ridden, 0).ok); });
    ASSERT_TRUE(rider->hidden());

    MissionSide mirror({2});
    const WorldSnapshot linked =
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });
    ASSERT_TRUE(mirror.run([&] { return og::sim::apply_snapshot(mirror.root(), linked); }));
    walker* const mirrored_rider = find_in(mirror.level(0).oblist, rider->entity_id());
    walker* const mirrored_host = find_in(mirror.level(0).oblist, ridden->entity_id());
    ASSERT_NE(nullptr, mirrored_rider);
    ASSERT_NE(nullptr, mirrored_host);
    ASSERT_EQ(rider->entity_id(), mirrored_host->possess_link()) << "the mirror holds the ride";
    ASSERT_TRUE(mirrored_rider->hidden());

    host.run([&] {
        ASSERT_EQ(rider, og::sim::release_possession(host.root(), *ridden));
        ASSERT_TRUE(og::mission::move_now(*ridden, host.level(1), 480, 400));
    });
    ASSERT_EQ(&host.level(0), og::mission::level_of(*rider)) << "the ride ended first";
    const WorldSnapshot parted =
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });
    ASSERT_TRUE(mirror.run([&] { return og::sim::apply_snapshot(mirror.root(), parted); }));

    EXPECT_EQ(mirrored_rider, find_in(mirror.level(0).oblist, rider->entity_id()))
        << "the former rider is the same object, in the level its record names";
    EXPECT_EQ(nullptr, find_in(mirror.level(1).oblist, rider->entity_id()));
    EXPECT_EQ(mirrored_host, find_in(mirror.level(1).oblist, ridden->entity_id()));
    EXPECT_FALSE(mirrored_rider->hidden());
    EXPECT_EQ(0u, mirrored_rider->possess_link());
    const WorldSnapshot again =
        mirror.run([&] { return og::sim::peek_keyframe_snapshot(mirror.root()); });
    EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(0, parted, again)));
}

// A hero that changes level keeps its character on the mirror: the walker in
// the mirror's other level is the same object, with the guy of the same id
// and name, and the mirror's keyframe is the server's.
// Break: rebind_guys binding the walkers of the entry level only.
TEST(MissionNet, a_hero_keeps_its_character_on_the_mirror_when_it_changes_level)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    {
        auto character = std::make_unique<guy>(FAMILY_SOLDIER);
        character->name = "Tamsin";
        character->id = 41;
        hero->set_owned_myguy(std::move(character));
    }
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    walker* const mirrored = find_in(mirror.level(0).oblist, hero->entity_id());
    ASSERT_NE(nullptr, mirrored);
    ASSERT_NE(nullptr, mirrored->myguy);

    host.run([&] { ASSERT_TRUE(og::mission::move_now(*hero, host.level(1), 320, 320)); });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_EQ(host.root().tick_count_, link.client().last_seen_server_tick());
    EXPECT_EQ(mirrored, find_in(mirror.level(1).oblist, hero->entity_id()))
        << "the same object, in the level above";
    ASSERT_NE(nullptr, mirrored->myguy) << "the hero kept its character";
    EXPECT_EQ(41, mirrored->myguy->id);
    EXPECT_EQ("Tamsin", mirrored->myguy->name);

    const WorldSnapshot server_view =
        host.run([&] { return og::sim::peek_keyframe_snapshot(host.root()); });
    const WorldSnapshot mirror_view =
        mirror.run([&] { return og::sim::peek_keyframe_snapshot(mirror.root()); });
    EXPECT_EQ("none",
              difference(og::sim::find_first_snapshot_difference(0, server_view, mirror_view)));
    EXPECT_EQ(server_view.snapshot_hash, mirror_view.snapshot_hash);
}

// A walker that changes level starts its smoothing afresh at its new spot;
// one that walks inside its level keeps gliding from where it was.
// Break: update_render_interpolation keeping the history across a level change.
TEST(MissionNet, smoothing_starts_afresh_when_a_walker_changes_level)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* mover = host.living(0, 1, 320, 320);
    walker* walking = host.living(0, 1, 480, 160);
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();

    host.run([&] {
        ASSERT_TRUE(og::mission::move_now(*mover, host.level(1), 96, 400));
        walking->setxy(512, 160);
    });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    const auto moved = link.client().render_position(mover->entity_id(), 0.0f);
    ASSERT_TRUE(moved.has_value());
    EXPECT_EQ(mover->worldx(), moved->worldx) << "no glide from the level it left";
    EXPECT_EQ(mover->worldy(), moved->worldy);
    const auto glided = link.client().render_position(walking->entity_id(), 0.0f);
    ASSERT_TRUE(glided.has_value());
    EXPECT_EQ(480.0f, glided->worldx) << "a walk inside a level glides from its old spot";
}

// --- The broadcast covers every level ---------------------------------------------

// A capture takes the ids removed in every level, once.
// Break: capture_snapshot_impl taking the removed ids of the entry level only.
TEST(MissionNet, a_capture_takes_the_ids_removed_in_every_level)
{
    MissionSide host({2, 3});
    walker* near = host.living(0, 1, 160, 160);
    walker* far = host.living(2, 1, 320, 320);
    const std::uint32_t near_id = near->entity_id();
    const std::uint32_t far_id = far->entity_id();
    host.run([&] {
        (void)og::sim::capture_snapshot(host.root());
        host.root().remove_ob(near);
        {
            MissionLevelScope in_level(host.level(2));
            host.level(2).remove_ob(far);
        }
        const WorldSnapshot first = og::sim::capture_snapshot(host.root());
        std::vector<std::uint32_t> removed = first.removed_entity_ids;
        std::sort(removed.begin(), removed.end());
        std::vector<std::uint32_t> expected = {near_id, far_id};
        std::sort(expected.begin(), expected.end());
        EXPECT_EQ(expected, removed);
        EXPECT_TRUE(host.level(2).removed_entity_ids().empty()) << "taken from the level";
        EXPECT_TRUE(og::sim::capture_snapshot(host.root()).removed_entity_ids.empty())
            << "and named once";
    });
}

// A measured keyframe tells the size of its payload (snapshot_payload_size)
// to the byte, without serializing it again, for a mission whose keyframe
// carries removed ids and changed tiles in more than one level: the hash's
// payload, plus the removed ids and dirty tiles a keyframe carries and the
// hash leaves out. A consuming capture tells it as a peek does, and a keyframe
// with nothing removed or changed too.
// Break: measured_keyframe_impl not adding the removed ids back.
// Break: measured_keyframe_impl counting only the entry level's dirty tiles.
TEST(MissionNet, a_measured_keyframe_tells_its_payload_size_to_the_byte)
{
    MissionSide host({2, 3});
    walker* const near = host.living(0, 1, 160, 160);
    walker* const far = host.living(2, 1, 320, 320);
    host.living(1, 0, 96, 96);
    cell(host.level(0), 4, 5) = PIX_GRASS1;
    cell(host.level(2), 4, 5) = PIX_GRASS1;
    host.run([&] {
        (void)og::sim::capture_snapshot(host.root());
        host.root().remove_ob(near);
        ASSERT_NE(0, host.root().damage_tile(static_cast<short>(4 * GRID_SIZE + 2),
                                             static_cast<short>(5 * GRID_SIZE + 2)));
        {
            MissionLevelScope in_level(host.level(2));
            host.level(2).remove_ob(far);
            ASSERT_NE(0, host.level(2).damage_tile(static_cast<short>(4 * GRID_SIZE + 2),
                                                   static_cast<short>(5 * GRID_SIZE + 2)));
        }

        const og::sim::MeasuredKeyframe peeked = og::sim::peek_measured_keyframe(host.root());
        ASSERT_EQ(2u, peeked.snapshot.removed_entity_ids.size());
        ASSERT_EQ(1u, peeked.snapshot.grid_dirty_tiles.size());
        ASSERT_EQ(2u, peeked.snapshot.members.size());
        ASSERT_EQ(1u, peeked.snapshot.members[1].grid_dirty_tiles.size());
        EXPECT_EQ(og::sim::snapshot_payload_size(peeked.snapshot), peeked.payload_bytes);

        const og::sim::MeasuredKeyframe captured =
            og::sim::capture_measured_keyframe(host.root());
        EXPECT_EQ(peeked.payload_bytes, captured.payload_bytes);
        EXPECT_EQ(og::sim::snapshot_payload_size(captured.snapshot), captured.payload_bytes);

        const og::sim::MeasuredKeyframe clean = og::sim::peek_measured_keyframe(host.root());
        EXPECT_TRUE(clean.snapshot.removed_entity_ids.empty()) << "the capture took them";
        EXPECT_TRUE(clean.snapshot.grid_dirty_tiles.empty());
        EXPECT_EQ(og::sim::snapshot_payload_size(clean.snapshot), clean.payload_bytes);
        EXPECT_LT(clean.payload_bytes, captured.payload_bytes);
    });
}

// A capture drops from its removed ids every id a level's lists still hold,
// also a walker's that has not entered the world yet (it has no record). The
// ids the levels hold are gathered once: a removed id, which no level's index
// holds, costs no lookup and no index is rebuilt, however many were removed.
// Break: the capture asking og::mission::find_by_id for each removed id (no
// index holds it, so every level's is rebuilt for each).
TEST(MissionNet, a_capture_after_removals_rebuilds_no_index)
{
    MissionSide host({2, 3});
    walker* const reused = host.living(0, 1, 96, 96);
    walker* const doomed_second = host.living(1, 1, 96, 96);
    walker* const doomed_third = host.living(2, 1, 96, 96);
    walker* const doomed_third_too = host.living(2, 1, 160, 160);
    host.living(0, 0, 160, 160);
    walker* const waiting = host.living(1, 1, 160, 160);
    host.run([&] {
        (void)og::sim::capture_snapshot(host.root());
        const std::uint32_t reused_id = reused->entity_id();
        std::vector<std::uint32_t> expected = {doomed_second->entity_id(),
                                               doomed_third->entity_id(),
                                               doomed_third_too->entity_id()};
        std::sort(expected.begin(), expected.end());
        host.root().remove_ob(reused);
        {
            MissionLevelScope in_level(host.level(1));
            host.level(1).remove_ob(doomed_second);
            // A delayed spawn in the second level holds the id the entry level
            // logged as removed.
            waiting->set_dormant(true);
            waiting->set_entity_id(reused_id);
        }
        {
            MissionLevelScope in_level(host.level(2));
            host.level(2).remove_ob(doomed_third);
            host.level(2).remove_ob(doomed_third_too);
        }
        const std::vector<std::uint32_t> before = index_rebuilds(host);

        const WorldSnapshot snapshot = og::sim::capture_snapshot(host.root());
        EXPECT_EQ(before, index_rebuilds(host)) << "no level's index was rebuilt";
        std::vector<std::uint32_t> removed = snapshot.removed_entity_ids;
        std::sort(removed.begin(), removed.end());
        EXPECT_EQ(expected, removed) << "the id a level holds again is not named removed";
    });
}

// A mirror applies the server's whole state on every delta. A record is
// looked up in its own level first and found there, so no level's index is
// rebuilt for a record another level holds. The first apply reorders every
// level's lists, which leaves each level's index to be rebuilt once; the
// second apply of the same state rebuilds each index that holds a record once,
// whatever the count of records in the levels before it, and the entry level,
// which the crew has left empty, not at all.
// Break: create_missing_entities asking og::mission::find_by_id first (it
// rebuilds the entry level's index, which holds no record).
TEST(MissionNet, applying_a_missions_state_again_rebuilds_no_index_for_a_record_of_another_level)
{
    MissionSide host({2, 3});
    host.living(1, 0, 96, 96);
    host.living(1, 1, 160, 160);
    host.living(1, 1, 224, 224);
    host.living(2, 1, 96, 96);
    host.living(2, 1, 160, 160);
    host.living(2, 1, 224, 224);
    const WorldSnapshot keyframe =
        host.run([&] { return og::sim::capture_keyframe_snapshot(host.root()); });

    MissionSide mirror({2, 3});
    mirror.run([&] {
        ASSERT_TRUE(og::sim::apply_snapshot(mirror.root(), keyframe));
        const std::vector<std::uint32_t> before = index_rebuilds(mirror);
        ASSERT_TRUE(og::sim::apply_snapshot(mirror.root(), keyframe));
        EXPECT_EQ((std::vector<std::uint32_t>{before[0], before[1] + 1u, before[2] + 1u}),
                  index_rebuilds(mirror));
    });
    for (int index = 0; index < 3; ++index)
        EXPECT_EQ(ids_of(host.level(index).oblist), ids_of(mirror.level(index).oblist)) << index;
    EXPECT_TRUE(mirror.root().oblist.empty());
}

// An entity removed in an interior level disappears from the mirror's level
// by delta.
// Break: apply_snapshot removing the walkers with no record from the entry
// level only.
TEST(MissionNet, an_entity_removed_in_an_interior_level_leaves_the_mirror_by_delta)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* foe = host.living(1, 1, 320, 320);
    const std::uint32_t id = foe->entity_id();
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    ASSERT_NE(nullptr, find_in(mirror.level(1).oblist, id));

    host.run([&] {
        MissionLevelScope in_level(host.level(1));
        host.level(1).remove_ob(foe);
    });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_EQ(host.root().tick_count_, link.client().last_seen_server_tick());
    EXPECT_EQ(nullptr, og::mission::find_by_id(mirror.root(), id));
    EXPECT_TRUE(mirror.level(1).oblist.empty());
}

// A tile changed in an interior level reaches the mirror's level by delta,
// and no other level's grid moves.
// Break: accumulate_grid_for_client without the members' pending grids.
TEST(MissionNet, a_tile_changed_in_an_interior_level_reaches_the_mirror_by_delta)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    cell(host.level(0), 4, 5) = PIX_GRASS1;
    cell(host.level(1), 4, 5) = PIX_GRASS1;
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    ASSERT_EQ(PIX_GRASS1, cell(mirror.level(1), 4, 5));

    host.run([&] {
        MissionLevelScope in_level(host.level(1));
        ASSERT_NE(0, host.level(1).damage_tile(static_cast<short>(4 * GRID_SIZE + 2),
                                               static_cast<short>(5 * GRID_SIZE + 2)));
    });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_EQ(host.root().tick_count_, link.client().last_seen_server_tick());
    EXPECT_EQ(PIX_GRASS1_DAMAGED, cell(mirror.level(1), 4, 5));
    EXPECT_EQ(PIX_GRASS1, cell(mirror.level(0), 4, 5));
    EXPECT_EQ(grid_of(host.level(1)), grid_of(mirror.level(1)));
}

// A tile-damage event is applied in the level it happened in, on the server,
// and reaches the same level of the mirror.
// Break: apply_authoritative_event_state damaging the entry level's tile.
TEST(MissionNet, tile_damage_lands_in_the_level_it_happened_in_on_both_sides)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    cell(host.level(0), 6, 7) = PIX_GRASS1;
    cell(host.level(1), 6, 7) = PIX_GRASS1;
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();

    host.run([&] {
        MissionLevelScope in_level(host.level(1));
        host.events().push(og::sim::EventKind::DamageTile,
                           static_cast<std::uint32_t>(6 * GRID_SIZE + 3),
                           static_cast<std::uint32_t>(7 * GRID_SIZE + 3));
    });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    EXPECT_EQ(PIX_GRASS1_DAMAGED, cell(host.level(1), 6, 7));
    EXPECT_EQ(PIX_GRASS1, cell(host.level(0), 6, 7));
    EXPECT_EQ(PIX_GRASS1_DAMAGED, cell(mirror.level(1), 6, 7));
    EXPECT_EQ(PIX_GRASS1, cell(mirror.level(0), 6, 7));
}

// A level that wakes on the server wakes on the mirror with that tick's
// delta, and its clock rides the deltas after.
// Break: apply_snapshot not writing the member's awake flag.
TEST(MissionNet, a_level_waking_on_the_server_wakes_in_the_mirror_by_delta)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* scout = host.living(0, 0, 200, 160);
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    ASSERT_FALSE(mirror.awake(1));

    host.run([&] { ASSERT_TRUE(og::mission::move_now(*scout, host.level(1), 320, 320)); });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_TRUE(host.awake(1));
    EXPECT_TRUE(mirror.awake(1));
    link.step();
    link.step();
    ASSERT_EQ(2u, host.level(1).level_tick_count());
    EXPECT_EQ(2u, mirror.level(1).level_tick_count());
    EXPECT_EQ(host.level(1).rng_.state_, mirror.level(1).rng_.state_);
}

// A level a script wakes on the server (og.wake_level asks request_wake), with
// nobody of the players' side in it, wakes on the mirror with that tick's
// delta, and its clock rides the deltas after.
// Break: wake_levels leaving out the levels a script asked to wake.
TEST(MissionNet, a_level_a_script_wakes_on_the_server_wakes_in_the_mirror_by_delta)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    host.living(1, 1, 560, 560); // a foe in the sleeping level: the mission goes on
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    ASSERT_FALSE(host.awake(1));
    ASSERT_FALSE(mirror.awake(1));

    host.run([&] { og::mission::request_wake(host.level(1)); });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_TRUE(host.awake(1));
    EXPECT_TRUE(mirror.awake(1));
    link.step();
    ASSERT_EQ(1u, host.level(1).level_tick_count());
    EXPECT_EQ(1u, mirror.level(1).level_tick_count());
    EXPECT_EQ(host.level(1).rng_.state_, mirror.level(1).rng_.state_);
}

// Damage numbers and the hit flash of a walker in an interior level reach
// the mirror's walker, and the server empties and clears them after the
// broadcast.
// Break: lift_damage_number_events walking the entry level only.
TEST(MissionNet, damage_numbers_and_hit_flashes_of_an_interior_level_reach_the_mirror)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* foe = host.living(1, 1, 320, 320);
    MissionSide mirror({2});
    Link link(host, &mirror);
    link.bind(hero);
    link.sync();
    walker* const mirrored = find_in(mirror.level(1).oblist, foe->entity_id());
    ASSERT_NE(nullptr, mirrored);
    ASSERT_TRUE(mirrored->damage_numbers.empty());

    host.run([&] {
        foe->damage_numbers.emplace_back(320.0f, 300.0f, 7.0f, static_cast<unsigned char>(3));
        foe->set_hurt_flash(true);
    });
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    ASSERT_EQ(1u, mirrored->damage_numbers.size());
    EXPECT_EQ(7.0f, mirrored->damage_numbers.front().value);
    EXPECT_TRUE(mirrored->hurt_flash());
    EXPECT_TRUE(foe->damage_numbers.empty()) << "the server emptied the list";
    EXPECT_FALSE(foe->hurt_flash()) << "and cleared the flash";
}

// A client with no world of its own (a seat in the background) keeps every
// level in its baseline: a walker's level, and each level's clock and awake
// flag, as the server's deltas name them.
// Break: apply_delta not merging the levels' tail.
TEST(MissionNet, a_client_with_no_world_keeps_every_level_in_its_baseline)
{
    MissionSide host({2});
    walker* hero = host.living(0, 0, 160, 160);
    walker* scout = host.living(0, 0, 200, 160);
    host.living(0, 1, 560, 560); // a foe far off: the level goes on, deltas flow
    Link link(host, nullptr);
    link.bind(hero);
    link.sync();

    host.run([&] { ASSERT_TRUE(og::mission::move_now(*scout, host.level(1), 320, 320)); });
    for (int i = 0; i < 3; ++i)
    {
        link.step();
        ASSERT_EQ("delta", link.broadcast());
    }
    const std::optional<WorldSnapshot>& baseline = link.client().baseline();
    ASSERT_TRUE(baseline.has_value());
    ASSERT_EQ(1u, baseline->members.size());
    EXPECT_TRUE(baseline->members[0].awake);
    EXPECT_EQ(host.level(1).level_tick_count(), baseline->members[0].level_tick_count);
    ASSERT_EQ(2u, host.level(1).level_tick_count());
    EXPECT_EQ(host.level(1).rng_.state_, baseline->members[0].rng_state);
    const auto record = std::find_if(baseline->oblist.begin(), baseline->oblist.end(),
                                     [id = scout->entity_id()](const og::sim::EntitySnapshot& r) {
                                         return r.entity_id == id;
                                     });
    ASSERT_NE(baseline->oblist.end(), record);
    EXPECT_EQ(1u, record->level_index);
}

// A seat whose player dropped keeps running its last input on a hero in an
// interior level, in that level.
// Break: process_disconnected_players without its LevelScopeInMission.
TEST(MissionNet, a_dropped_seats_hero_in_an_interior_level_walks_in_that_level)
{
    MissionSide host({2});
    host.living(0, 1, 480, 760);
    walker* hero = host.living(1, 0, 320, 320);
    host.tick(); // the interior wakes
    ASSERT_TRUE(host.awake(1));
    Link link(host, nullptr);
    link.bind(hero);
    link.sync();

    link.send(holding(InputAction::MoveRight));
    link.step();
    const short before = hero->xpos();
    link.drop();
    for (int i = 0; i < 6; ++i)
        link.step();
    EXPECT_GT(hero->xpos(), before) << "the dropped seat keeps walking";
    EXPECT_EQ(&host.level(1), og::mission::level_of(*hero));
    EXPECT_TRUE(on_map(host.level(1), hero));
    EXPECT_FALSE(on_map(host.level(0), hero));
}

// The teams a level offers in the lobby are those with a start marker in any
// level of its mission.
// Break: authored_team_mask reading the entry level only.
TEST(MissionNet, the_authored_team_mask_counts_the_start_markers_of_every_level)
{
    MissionSide side({2, 3});
    const auto marker = [&side](int index, unsigned char team) {
        return side.run([&] {
            GameWorld& in = side.level(index);
            MissionLevelScope in_level(in);
            walker* m = in.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
            EXPECT_NE(nullptr, m);
            m->set_team_num(team);
            return m;
        });
    };
    marker(0, 0);
    marker(2, 3)->set_dead(1);
    marker(1, 5);
    EXPECT_EQ(0b1001, og::sim::authored_team_mask(side.root()))
        << "team 3's consumed marker in level 3 counts; team 5 is no score team";
}

// --- Replay -------------------------------------------------------------------------

// A replay of a mission records its first keyframe with every level, and a
// mission rebuilt from it runs the same ticks: every checkpoint verifies, and
// the two missions end alike.
// Break: apply_snapshot making every record in the entry level.
TEST(MissionNet, a_replay_of_a_mission_records_and_verifies)
{
    MissionSide host({2});
    host.living(0, 0, 160, 160);
    host.living(0, 1, 640, 640);
    host.living(1, 0, 300, 300); // level 2 wakes on the first tick
    host.living(1, 1, 340, 300);

    og::sim::ReplayHeader header;
    header.campaign_id = "test";
    header.level_id = 1;
    og::sim::ReplayRecorder recorder(header);
    host.run([&] { recorder.record_initial_world(host.root()); });
    ASSERT_EQ(1u, recorder.initial_snapshot().members.size());
    InputState idle;
    idle.clear();
    for (std::uint32_t tick = 1; tick <= 30; ++tick)
    {
        recorder.record_input(tick, idle);
        host.tick();
        if (tick % 10 == 0)
            host.run([&] { recorder.record_world_keyframe(tick, host.root()); });
    }
    ASSERT_TRUE(host.awake(1));

    og::sim::ReplayPlayer player;
    ASSERT_TRUE(player.load_bytes(recorder.serialize()));
    player.set_checkpoints(recorder.checkpoints());
    ASSERT_EQ(1u, player.initial_snapshot().members.size());

    MissionSide playback({2});
    ASSERT_TRUE(playback.run(
        [&] { return og::sim::apply_snapshot(playback.root(), player.initial_snapshot()); }));
    for (std::uint32_t tick = 1; tick <= 30; ++tick)
    {
        playback.tick();
        const std::optional<og::sim::ReplayVerificationFailure> failure =
            playback.run([&] { return player.verify_world(playback.root(), tick); });
        EXPECT_EQ("none", difference(failure)) << "tick " << tick;
    }
    EXPECT_TRUE(playback.awake(1));
    const WorldSnapshot recorded =
        host.run([&] { return og::sim::peek_keyframe_snapshot(host.root()); });
    const WorldSnapshot replayed =
        playback.run([&] { return og::sim::peek_keyframe_snapshot(playback.root()); });
    EXPECT_EQ("none",
              difference(og::sim::find_first_snapshot_difference(30, recorded, replayed)));
    EXPECT_FALSE(playback.level(1).oblist.empty());
}

// --- The snapshot hash ----------------------------------------------------------------

// The snapshot hash covers the tail (design 10): a keyframe of a mission of
// two levels hashes differently when any one field of its interior level's
// entry changes (its number, awake flag, random state, tick count, living
// count, or one cell of its grid). A mirror whose interior level drifted from
// the server's therefore reports a hash the server's does not match, and is
// sent the keyframe that repairs it.
// An incremental capture carries no grid for the interior level, so the hash
// fills it in from the level's world: the capture's hash is the keyframe's,
// and one tile changed in the interior level changes it.
// Break: serialize_snapshot_payload_for_hash writing the member count and no
// member (every hash below stays the keyframe's).
// Break: the interior level's grid hashed as the capture carries it, never
// read from its world (the incremental capture hashes as no grid).
TEST(MissionNet, the_snapshot_hash_covers_every_field_of_an_interior_level)
{
    MissionSide host({2});
    host.living(0, 0, 160, 160);
    host.living(1, 0, 320, 320); // a friend: level 2 wakes
    host.living(1, 1, 400, 200);
    host.tick(3);
    ASSERT_TRUE(host.awake(1));

    // A consuming capture first, so the keyframe carries no removed ids.
    const WorldSnapshot keyframe = host.run([&] {
        (void)og::sim::capture_snapshot(host.root());
        return og::sim::capture_keyframe_snapshot(host.root());
    });
    ASSERT_EQ(1u, keyframe.members.size());
    ASSERT_EQ(grid_of(host.level(1)), keyframe.members[0].full_grid_data)
        << "a keyframe carries the interior level's whole grid";
    const std::uint32_t hash = og::sim::compute_snapshot_hash(keyframe);
    ASSERT_EQ(keyframe.snapshot_hash, hash);

    struct Change
    {
        const char* field;
        void (*apply)(og::sim::MemberSnapshot&);
    };
    const Change changes[] = {
        {"level_id", [](og::sim::MemberSnapshot& m) { m.level_id = 3; }},
        {"awake", [](og::sim::MemberSnapshot& m) { m.awake = !m.awake; }},
        {"rng_state", [](og::sim::MemberSnapshot& m) { m.rng_state += 1u; }},
        {"level_tick_count", [](og::sim::MemberSnapshot& m) { m.level_tick_count += 1u; }},
        {"living_count", [](og::sim::MemberSnapshot& m) { m.living_count += 1; }},
        {"grid cell (5, 6)", [](og::sim::MemberSnapshot& m) {
             std::uint8_t& c = m.full_grid_data[static_cast<std::size_t>(5 + 6 * m.grid_width)];
             c = (c == PIX_WALL2) ? static_cast<std::uint8_t>(PIX_GRASS1)
                                  : static_cast<std::uint8_t>(PIX_WALL2);
         }},
    };
    for (const Change& change : changes)
    {
        SCOPED_TRACE(change.field);
        WorldSnapshot changed = keyframe;
        change.apply(changed.members[0]);
        ASSERT_TRUE(og::sim::find_first_snapshot_difference(0, keyframe, changed).has_value())
            << "the change is a real one";
        EXPECT_NE(hash, og::sim::compute_snapshot_hash(changed))
            << "one field of the interior level moves the hash on its own";
    }

    host.run([&] {
        const WorldSnapshot peeked = og::sim::peek_keyframe_snapshot(host.root());
        ASSERT_EQ(hash, peeked.snapshot_hash) << "nothing changed since the keyframe";
        const WorldSnapshot quiet = og::sim::capture_snapshot(host.root());
        ASSERT_EQ(1u, quiet.members.size());
        ASSERT_TRUE(quiet.members[0].full_grid_data.empty())
            << "an incremental capture carries no grid for an unchanged level";
        EXPECT_EQ(peeked.snapshot_hash, quiet.snapshot_hash)
            << "the interior level's grid is filled in from its world";

        unsigned char& tile = cell(host.level(1), 7, 8);
        tile = (tile == PIX_WALL2) ? static_cast<unsigned char>(PIX_GRASS1)
                                   : static_cast<unsigned char>(PIX_WALL2);
        const WorldSnapshot changed = og::sim::capture_snapshot(host.root());
        ASSERT_TRUE(changed.members[0].full_grid_data.empty());
        EXPECT_NE(quiet.snapshot_hash, changed.snapshot_hash)
            << "one tile changed in the interior level's world moves the hash";
    });
}

// --- Replay ---------------------------------------------------------------------

// A replay of a mission steers a seat's hero through it. The hero stands in
// an interior level (number 2), walks right onto the stair up to the level
// above (number 3) and throws a knife there; every tick's input is recorded
// as the server took it, with a checkpoint every tick. (The entry level has
// a wall across the hero's way where level 2 has none: a walk run in the
// wrong level stops at it.) Played back on a mission rebuilt from the
// replay's first keyframe, through a server of its own fed the frames the
// replay holds, the same input runs in the same levels: every one of the 40
// checkpoints is verified and matches, and the hero ends in level 3 at the
// spot it reached in the recording.
// Break: GameServer::apply_polled_inputs running each seat's input in the
// entry level, whatever level holds the seat's hero (the walk stops at the
// entry level's wall).
// Break: ReplayRecorder::record_input keeping no frame (the playback has no
// input to feed and verifies no checkpoint).
TEST(MissionNet, a_replay_steers_a_hero_through_interior_levels_and_verifies_every_tick)
{
    // Level 2 lies under level 3, offset 0; the stair up is tile (12, 10)
    // of level 2, the paired stair down the same tile of level 3.
    const auto stack_two_over_three = [](MissionSide& side) {
        side.level(1).above_link = GameWorld::StackLink{3, 0, 0};
        side.level(2).below_link = GameWorld::StackLink{2, 0, 0};
        cell(side.level(1), 12, 10) = PIX_ZSTAIR_UP;
        cell(side.level(2), 12, 10) = PIX_ZSTAIR_DOWN;
        for (int cy = 8; cy <= 12; ++cy)
            cell(side.root(), 11, cy) = PIX_WALL2;
    };
    MissionSide host({2, 3});
    stack_two_over_three(host);
    host.living(0, 1, 560, 560); // a foe in the entry level: the mission goes on
    walker* hero = host.living(1, 0, 160, 160);
    const std::uint32_t hero_id = hero->entity_id();
    Link link(host, nullptr);
    link.bind(hero);
    link.sync();
    ASSERT_TRUE(host.awake(1));
    ASSERT_FALSE(host.awake(2));

    og::sim::ReplayHeader header;
    header.campaign_id = "test";
    header.level_id = 1;
    og::sim::ReplayRecorder recorder(header);
    host.run([&] { recorder.record_initial_world(host.root()); });
    ASSERT_EQ(2u, recorder.initial_snapshot().members.size());

    // Ticks 1-30 walk right, 31 throws, 32-40 stand.
    constexpr std::uint32_t kTicks = 40;
    const std::uint32_t first_tick = host.root().tick_count_ + 1u;
    InputState idle;
    idle.clear();
    std::set<const walker*> knives_in_level_three;
    const auto is_knife = [](const walker& w) {
        return w.query_order() == Order::Weapon && w.family() == FAMILY_KNIFE;
    };
    for (std::uint32_t step = 1; step <= kTicks; ++step)
    {
        const InputState input = step <= 30 ? holding(InputAction::MoveRight)
                                 : step == 31 ? holding(InputAction::Fire)
                                              : idle;
        recorder.record_input(host.root().tick_count_ + 1u, input);
        link.send(input);
        link.step();
        host.run([&] { recorder.record_world_keyframe(host.root().tick_count_, host.root()); });
        if (step == 30)
        {
            ASSERT_EQ(&host.level(2), og::mission::level_of(*hero))
                << "the walk took the hero up the stair to level 3";
            ASSERT_TRUE(host.awake(2)) << "and its arrival woke level 3";
        }
        if (step >= 31)
        {
            // The knife leaves when the throw's animation ends, a few ticks
            // after the press.
            for (const auto& shot : host.level(2).weaplist)
                if (is_knife(*shot) && shot->owner() == hero)
                    knives_in_level_three.insert(shot.get());
            for (int index : {0, 1})
                for (const auto& shot : host.level(index).weaplist)
                    EXPECT_FALSE(is_knife(*shot)) << "a knife in level " << index;
        }
    }
    ASSERT_EQ(1u, knives_in_level_three.size()) << "the throw flew in the hero's own level";
    ASSERT_EQ(first_tick + kTicks - 1u, host.root().tick_count_);

    og::sim::ReplayPlayer player;
    ASSERT_TRUE(player.load_bytes(recorder.serialize()));
    player.set_checkpoints(recorder.checkpoints());
    ASSERT_EQ(kTicks, player.frame_count());
    ASSERT_EQ(kTicks, player.checkpoints().size());

    MissionSide playback({2, 3});
    stack_two_over_three(playback);
    ASSERT_TRUE(playback.run(
        [&] { return og::sim::apply_snapshot(playback.root(), player.initial_snapshot()); }));
    walker* const replayed = og::mission::find_by_id(playback.root(), hero_id);
    ASSERT_NE(nullptr, replayed);
    ASSERT_EQ(&playback.level(1), og::mission::level_of(*replayed));
    Link replay(playback, nullptr);
    replay.bind(replayed);

    std::uint32_t verified = 0;
    while (const std::optional<og::sim::InputStateMessage> frame = player.next_frame())
    {
        ASSERT_EQ(playback.root().tick_count_ + 1u, frame->tick);
        replay.send(frame->input);
        replay.step();
        ASSERT_EQ(frame->tick, playback.root().tick_count_);
        const bool checkpointed =
            std::any_of(player.checkpoints().begin(), player.checkpoints().end(),
                        [&frame](const og::sim::ReplayCheckpoint& c) { return c.tick == frame->tick; });
        const std::optional<og::sim::ReplayVerificationFailure> failure =
            playback.run([&] { return player.verify_world(playback.root(), frame->tick); });
        EXPECT_EQ("none", difference(failure)) << "tick " << frame->tick;
        if (checkpointed && !failure.has_value())
            ++verified;
    }
    EXPECT_EQ(kTicks, verified) << "a checkpoint verified on every tick";
    EXPECT_FALSE(player.first_divergence().has_value());
    EXPECT_EQ(&playback.level(2), og::mission::level_of(*replayed)) << "the hero ends in level 3";
    EXPECT_EQ(hero->xpos(), replayed->xpos());
    EXPECT_EQ(hero->ypos(), replayed->ypos());
}
