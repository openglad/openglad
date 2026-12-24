// A level whose state does not fit one network message, played by the real
// server and client over the real transports (net_transport.h, "Messages in
// parts"): its keyframes, deltas and replay go in parts and arrive whole, an
// ordinary game sends no part at all, a message in parts that a link loses on
// the way heals as any lost message does, and a state above the payload bound
// ends the mission for every player instead of escaping the server's tick.

#include "../test_game_world_fixture.h"

#include <gtest/gtest.h>
#include <ixwebsocket/IXGetFreePort.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/runtime_trace.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/platform/net_transport_websocket_client.h>
#include <openglad/platform/net_transport_websocket_server.h>
#include <openglad/resources/gloader.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using og::sim::WorldSnapshot;

template <typename Predicate>
bool wait_until(Predicate&& predicate, std::chrono::milliseconds timeout = 5s)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (predicate())
            return true;
        std::this_thread::sleep_for(5ms);
    }
    return predicate();
}

loader& large_state_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

// The loader's walkers for a world: the server's are made by add_ob and the
// mirror's by the snapshot apply, both through these.
void wire_loader(GameWorld& world)
{
    loader* game_loader = &large_state_loader();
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

std::string difference(const std::optional<og::sim::ReplayVerificationFailure>& failure)
{
    return failure.has_value()
        ? failure->field + ": " + failure->expected_value + " vs " + failure->actual_value
        : std::string("none");
}

// A small deterministic random source for the level's variety.
class Noise
{
public:
    explicit Noise(std::uint32_t seed) : state_(seed | 1u) {}
    std::uint32_t next(std::uint32_t bound)
    {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_ % bound;
    }

private:
    std::uint32_t state_;
};

// One side of a link: a lone world with the loader's walkers.
class Side
{
public:
    Side()
    {
        wire_loader(root());
        root().my_team = 0;
    }

    GameWorld& root() { return tw_.world(); }
    og::sim::SimEventLog& events() { return tw_.events; }

    template <typename Fn>
    decltype(auto) run(Fn&& fn)
    {
        ScopedGameplayContext context(tw_.level, tw_.save, tw_.events, cfg);
        return fn();
    }

    void tick(int count = 1)
    {
        run([&] {
            for (int i = 0; i < count; ++i)
                root().tick();
        });
    }

    // A stationary walker of `family` and `team` at (x, y).
    walker* add(int family, int team, short x, short y)
    {
        return run([&] {
            walker* w = root().add_ob(Order::Living, family);
            EXPECT_NE(nullptr, w);
            w->set_team_num(static_cast<unsigned char>(team));
            w->set_real_team_num(255);
            w->set_act_type(ACT_CONTROL);
            w->setxy(x, y);
            return w;
        });
    }

    WorldSnapshot keyframe()
    {
        return run([&] { return og::sim::peek_keyframe_snapshot(root()); });
    }

private:
    TestGameWorld tw_{1};
};

inline constexpr std::array<unsigned char, 16> kTiles = {
    PIX_GRASS1, PIX_GRASS2, PIX_GRASS3, PIX_GRASS4,
    PIX_WATER1, PIX_WATER2, PIX_WATER3, PIX_FLOOR1,
    PIX_PAVEMENT1, PIX_PAVEMENT2, PIX_PAVEMENT3, PIX_CARPET_M,
    PIX_GRASS_DARK_1, PIX_GRASS_DARK_2, PIX_GRASS_LIGHT_1, PIX_GRASS_RUBBLE,
};
inline constexpr std::array<int, 8> kFamilies = {
    FAMILY_SOLDIER, FAMILY_ELF, FAMILY_ARCHER, FAMILY_MAGE,
    FAMILY_SKELETON, FAMILY_CLERIC, FAMILY_THIEF, FAMILY_ORC,
};
inline constexpr int kLargeSide = 255;
inline constexpr std::size_t kLargeWalkers = 4000;

// The grid of a large level: 255 x 255 cells of varied tiles.
void make_large_grid(GameWorld& world, std::uint32_t seed)
{
    world.resize_grid(kLargeSide, kLargeSide);
    Noise noise(seed);
    for (std::size_t i = 0; i < static_cast<std::size_t>(kLargeSide) * kLargeSide; ++i)
        world.grid.data[i] = kTiles[noise.next(kTiles.size())];
}

// Sets a walker somewhere on the large level, facing somewhere, with some of
// its hit points.
void vary(walker& w, Noise& noise)
{
    w.setxy(static_cast<short>(16 + noise.next(kLargeSide * GRID_SIZE - 64)),
            static_cast<short>(16 + noise.next(kLargeSide * GRID_SIZE - 64)));
    w.set_curdir(static_cast<signed char>(noise.next(8)));
    w.stats()->set_hitpoints(
        1.0f + static_cast<float>(noise.next(1000)) / 1000.0f * w.stats()->max_hitpoints());
}

// A level whose first keyframe does not fit one message: the large grid and
// kLargeWalkers walkers of varied families, teams, places, facings and hit
// points.
std::vector<walker*> build_large_level(Side& side, std::uint32_t seed)
{
    make_large_grid(side.root(), seed);
    Noise noise(seed * 31u);
    std::vector<walker*> walkers;
    walkers.reserve(kLargeWalkers);
    for (std::size_t i = 0; i < kLargeWalkers; ++i)
    {
        walker* w = side.add(kFamilies[noise.next(kFamilies.size())],
                             static_cast<int>(noise.next(8)), 160, 160);
        side.run([&] { vary(*w, noise); });
        walkers.push_back(w);
    }
    return walkers;
}

// The keyframe's carried bytes in parts (what the compressed payload is) and
// its payload before compression.
struct KeyframeSizes
{
    std::size_t parts = 0;
    std::size_t carried = 0;
    std::size_t uncompressed = 0;
};

KeyframeSizes measure(const WorldSnapshot& keyframe)
{
    const og::sim::MessageFrames frames = og::sim::snapshot_message_frames(keyframe);
    KeyframeSizes sizes;
    sizes.parts = frames.size();
    sizes.uncompressed = og::sim::snapshot_payload_size(keyframe);
    const std::optional<og::sim::WholeMessage> whole =
        og::sim::read_one_message(og::sim::join_frames(frames));
    if (whole.has_value())
        sizes.carried = whole->payload.size();
    return sizes;
}

// What a side loses of a message in parts on its way in: every part after the
// first (the rest of a message a dying link cut off), or every part.
enum class Loss : std::uint8_t {
    Tail,
    Whole,
};

// A raw wire over an in-process transport: everything a side sends goes as
// bytes and is read back through the receivers' part receivers, as over a
// socket, and every frame sent is recorded. It can lose a message in parts
// on its way in.
class RawWire final : public og::sim::ITransport
{
public:
    explicit RawWire(std::shared_ptr<og::sim::InProcessTransport> inner)
        : inner_(std::move(inner))
    {
    }

    void send(og::sim::PeerId peer_id, const std::uint8_t* data, std::size_t len) override
    {
        sent_.emplace_back(data, data + len);
        inner_->send(peer_id, data, len);
    }
    std::vector<og::sim::ReceivedMessage> poll() override
    {
        std::vector<og::sim::ReceivedMessage> kept;
        for (og::sim::ReceivedMessage& message : inner_->poll())
        {
            if (!lost(message.data))
                kept.push_back(std::move(message));
        }
        return kept;
    }
    void accept_connections() override { inner_->accept_connections(); }
    void disconnect(og::sim::PeerId peer_id) override { inner_->disconnect(peer_id); }
    std::vector<og::sim::PeerId> connected_peers() const override
    {
        return inner_->connected_peers();
    }

    const og::sim::MessageFrames& sent() const { return sent_; }
    void clear_sent() { sent_.clear(); }

    // Loses the next message in parts carrying `carried_type` that arrives.
    void lose_next(std::uint8_t carried_type, Loss loss)
    {
        lose_type_ = carried_type;
        loss_ = loss;
    }
    std::size_t lost_frames() const { return lost_frames_; }

private:
    // Whether `frame` is a part of the message being lost, and lost.
    bool lost(const std::vector<std::uint8_t>& frame)
    {
        if (!loss_.has_value() || frame[1] != og::sim::kMessagePartMessageType ||
            frame[og::sim::kTransportHeaderSize] != lose_type_)
        {
            return false;
        }
        const auto index = static_cast<std::size_t>(frame[5] | (frame[6] << 8));
        const auto count = static_cast<std::size_t>(frame[7] | (frame[8] << 8));
        const bool lose = index > 0 || *loss_ == Loss::Whole;
        if (index + 1 == count)
            loss_.reset();
        lost_frames_ += lose ? 1u : 0u;
        return lose;
    }

    std::shared_ptr<og::sim::InProcessTransport> inner_;
    og::sim::MessageFrames sent_;
    std::uint8_t lose_type_ = 0;
    std::optional<Loss> loss_;
    std::size_t lost_frames_ = 0;
};

enum class Wire : std::uint8_t {
    Typed, // the in-process transport's typed path, every message validated
    Raw,   // bytes over RawWire
};

// The carried type of each part among `frames`.
std::vector<std::uint8_t> carried_types(const og::sim::MessageFrames& frames)
{
    std::vector<std::uint8_t> types;
    for (const std::vector<std::uint8_t>& frame : frames)
    {
        if (frame[1] == og::sim::kMessagePartMessageType)
            types.push_back(frame[og::sim::kTransportHeaderSize]);
    }
    return types;
}

// A server over `host` and one client per mirror, linked in process, each
// client's seat bound to a hero of its own.
class Link
{
public:
    Link(Side& host, std::vector<Side*> mirrors, Wire wire = Wire::Typed)
        : host_(host), mirrors_(std::move(mirrors))
    {
        og::runtime::set_runtime_trace_enabled(true);
        og::runtime::clear_runtime_trace();
        og::sim::InProcessTransport::Options options;
        options.validate_serialization = true;
        server_inner_ = og::sim::InProcessTransport::create_server(options);
        server_inner_->accept_connections();
        og::sim::ITransport* server_transport = server_inner_.get();
        if (wire == Wire::Raw)
        {
            server_wire_ = std::make_unique<RawWire>(server_inner_);
            server_transport = server_wire_.get();
        }
        server_ = std::make_unique<og::sim::GameServer>(host.root(), host.events(),
                                                        *server_transport);
        for (Side* mirror : mirrors_)
        {
            auto client = std::make_unique<Client>();
            client->inner = server_inner_->create_client_transport();
            client->peer = client->inner->local_peer_id();
            og::sim::ITransport* client_transport = client->inner.get();
            if (wire == Wire::Raw)
            {
                client->wire = std::make_unique<RawWire>(client->inner);
                client_transport = client->wire.get();
            }
            client->client = std::make_unique<og::sim::GameClient>(
                *client_transport, client->peer, &mirror->root());
            client->client->set_game_flow_event_batch_callback(
                [flows = &client->flows](const og::sim::SimEventBatch& batch) {
                    flows->push_back(batch);
                });
            client->client->set_sim_event_batch_callback(
                [sims = &client->sims](const og::sim::SimEventBatch& batch) {
                    sims->push_back(batch);
                });
            clients_.push_back(std::move(client));
        }
        // Each client's seat drives a hero of its own.
        for (std::size_t i = 0; i < clients_.size(); ++i)
        {
            walker* const hero =
                host.add(FAMILY_SOLDIER, 0, static_cast<short>(200 + 32 * i), 200);
            host.run([&] {
                server_->connect_client(clients_[i]->peer);
                server_->bind_player(clients_[i]->peer, i, 0, hero);
            });
        }
    }

    ~Link()
    {
        og::runtime::clear_runtime_trace();
        og::runtime::set_runtime_trace_enabled(false);
    }
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // One server step, then every client takes what came.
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
        poll_clients();
    }

    // Every client takes what came.
    void poll_clients()
    {
        for (std::size_t i = 0; i < clients_.size(); ++i)
            mirrors_[i]->run([&] { clients_[i]->client->poll_messages(1.0f); });
    }

    void sync()
    {
        for (int i = 0; i < 4; ++i)
            step();
        for (const std::unique_ptr<Client>& client : clients_)
        {
            ASSERT_TRUE(client->client->baseline().has_value());
            ASSERT_EQ(host_.root().tick_count_, client->client->last_seen_server_tick());
        }
    }

    // Every mirror holds the server's world: the same keyframe, hash
    // included.
    void expect_mirrors_match()
    {
        const WorldSnapshot server = host_.keyframe();
        for (std::size_t i = 0; i < mirrors_.size(); ++i)
        {
            SCOPED_TRACE(i);
            const WorldSnapshot mirror = mirrors_[i]->keyframe();
            EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(
                                  server.tick_count, server, mirror)));
            EXPECT_EQ(server.snapshot_hash, mirror.snapshot_hash);
            EXPECT_EQ(server.oblist.size(), mirror.oblist.size());
        }
        EXPECT_EQ(0u, server_->snapshot_hash_mismatch_count());
    }

    og::sim::GameServer& server() { return *server_; }
    og::sim::GameClient& client(std::size_t i) { return *clients_[i]->client; }
    og::sim::PeerId peer(std::size_t i) const { return clients_[i]->peer; }
    const std::vector<og::sim::SimEventBatch>& flows(std::size_t i) const
    {
        return clients_[i]->flows;
    }
    const std::vector<og::sim::SimEventBatch>& sims(std::size_t i) const
    {
        return clients_[i]->sims;
    }
    // Everything the server sent as bytes (Wire::Raw only).
    RawWire& server_wire() { return *server_wire_; }
    // What client i receives as bytes (Wire::Raw only).
    RawWire& client_wire(std::size_t i) { return *clients_[i]->wire; }
    const std::string& broadcast() const { return broadcast_; }

private:
    struct Client
    {
        std::shared_ptr<og::sim::InProcessTransport> inner;
        std::unique_ptr<RawWire> wire;
        og::sim::PeerId peer = 0;
        std::unique_ptr<og::sim::GameClient> client;
        std::vector<og::sim::SimEventBatch> flows;
        std::vector<og::sim::SimEventBatch> sims;
    };

    Side& host_;
    std::vector<Side*> mirrors_;
    std::shared_ptr<og::sim::InProcessTransport> server_inner_;
    std::unique_ptr<RawWire> server_wire_;
    std::unique_ptr<og::sim::GameServer> server_;
    std::vector<std::unique_ptr<Client>> clients_;
    std::string broadcast_;
};

// The level ends of a client's game-flow batches: (ending, destination,
// text) of each EndGame.
struct LevelEnd
{
    std::int32_t ending = 0;
    std::int32_t destination = 0;
    std::string text;
    bool operator==(const LevelEnd&) const = default;
};

void PrintTo(const LevelEnd& end, std::ostream* os)
{
    *os << "{" << end.ending << ", " << end.destination << ", \"" << end.text << "\"}";
}

std::vector<LevelEnd> level_ends(const std::vector<og::sim::SimEventBatch>& flows)
{
    std::vector<LevelEnd> ends;
    for (const og::sim::SimEventBatch& batch : flows)
    {
        for (const og::sim::Event& event : batch.events)
        {
            if (event.kind == og::sim::EventKind::EndGame)
            {
                ends.push_back({static_cast<std::int32_t>(event.a),
                                static_cast<std::int32_t>(event.b), event.text});
            }
        }
    }
    return ends;
}

bool has_set_end(const std::vector<og::sim::SimEventBatch>& flows)
{
    return std::any_of(flows.begin(), flows.end(), [](const og::sim::SimEventBatch& batch) {
        return std::any_of(batch.events.begin(), batch.events.end(),
                           [](const og::sim::Event& event) {
                               return event.kind == og::sim::EventKind::SetEnd;
                           });
    });
}

// A small level of a few walkers, its server and two clients synced, its
// bound lowered just above its keyframe: what the bound tests start from.
struct BoundedGame
{
    Side host;
    Side mirror_a;
    Side mirror_b;
    std::unique_ptr<Link> link;

    BoundedGame()
    {
        host.add(FAMILY_SOLDIER, 0, 160, 160);
        host.add(FAMILY_ARCHER, 1, 480, 480);
        link = std::make_unique<Link>(host, std::vector<Side*>{&mirror_a, &mirror_b});
    }

    void lower_bound_above_the_current_state()
    {
        link->server().set_max_message_payload_bytes(
            og::sim::snapshot_payload_size(host.keyframe()) + 64);
    }

    // Grows the level past the lowered bound: many walkers more.
    void grow()
    {
        for (int i = 0; i < 20; ++i)
            host.add(FAMILY_SOLDIER, 1, static_cast<short>(64 + i * 16), 320);
    }

    // The server loads the next level in-session (no return to the lobby):
    // its level hook makes the host's world that level at its first tick,
    // grown past the lowered bound when `grown`.
    void load_next_levels_in_session(bool grown)
    {
        link->server().on_level_transition = [this, grown](int next_level) {
            GameWorld& world = host.root();
            world.current_scenario = static_cast<short>(next_level);
            world.game_ended = false;
            world.next_level = -1;
            world.set_level_tick_count(0);
            if (grown)
                grow();
            return true;
        };
    }

    // The level is won with `next_level` next: its last state and level end
    // go out, then the server loads the next level, and the clients take it
    // all.
    void win_to(int next_level)
    {
        GameWorld& world = host.root();
        world.game_ended = true;
        world.ending = 0;
        world.next_level = static_cast<short>(next_level);
        host.run([&] {
            link->server().broadcast_current_state(og::sim::SnapshotCaptureMode::Peek,
                                                   og::sim::EventDeliveryMode::Drain);
        });
        link->poll_clients();
    }
};

} // namespace

// --- A large level over the in-process transport --------------------------

// A 255 x 255 level of varied tiles and 4000 varied walkers has a first
// keyframe that compresses to more than one message holds. Played over the
// in-process transport's typed path (every message validated through its
// frames and the part receiver), the mirror is the server's world after the
// first keyframe and after every tick, and the client's hash checks agree.
// Break: the in-process validator reading a keyframe back as one classic
// message (a keyframe in parts throws out of the server's send).
TEST(LargeState, a_level_whose_keyframe_needs_parts_plays_over_the_in_process_transport)
{
    Side host;
    build_large_level(host, 7u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);

    const KeyframeSizes sizes = measure(host.keyframe());
    std::cout << "large level first keyframe: " << sizes.uncompressed
              << " bytes before compression, " << sizes.carried << " compressed, "
              << sizes.parts << " parts\n";
    ASSERT_GT(sizes.carried, og::sim::kMaxFramePayloadBytes)
        << "the level must not shrink below one message";
    ASSERT_GE(sizes.parts, 2u);

    Link link(host, {&mirror});
    link.sync();
    link.expect_mirrors_match();
    for (int i = 0; i < 4; ++i)
        link.step();
    link.expect_mirrors_match();
}

// The same over a raw wire, as over a socket: every frame either side sends
// states at most 65,535 bytes of payload, the keyframe went as MessagePart
// messages carrying it, every keyframe arrived whole (no client had to ask
// for one), and the mirror is the server's world.
// Break: the server's shared keyframe broadcast sending only the first part
// (each client drops the held part at the next delta and asks for a
// keyframe; both ask at once, so the answer is a shared keyframe again, cut
// short again, and both mirrors fall behind).
TEST(LargeState, a_level_whose_keyframe_needs_parts_plays_over_a_raw_wire)
{
    Side host;
    build_large_level(host, 9u);
    Side mirror_a;
    Side mirror_b;
    mirror_a.root().resize_grid(kLargeSide, kLargeSide);
    mirror_b.root().resize_grid(kLargeSide, kLargeSide);

    Link link(host, {&mirror_a, &mirror_b}, Wire::Raw);
    link.sync();
    for (int i = 0; i < 4; ++i)
        link.step();
    link.expect_mirrors_match();
    for (std::size_t i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_EQ(0u, link.client(i).keyframe_request_count())
            << "every keyframe arrived whole";
    }

    const og::sim::MessageFrames& sent = link.server_wire().sent();
    for (const std::vector<std::uint8_t>& frame : sent)
    {
        og::sim::TransportEnvelope envelope;
        ASSERT_TRUE(og::sim::decode_transport_envelope(frame, envelope));
        EXPECT_LE(static_cast<std::size_t>(envelope.payload_length),
                  og::sim::kMaxFramePayloadBytes);
        EXPECT_EQ(og::sim::kTransportHeaderSize + envelope.payload_length, frame.size());
    }
    const std::vector<std::uint8_t> types = carried_types(sent);
    EXPECT_GE(std::count(types.begin(), types.end(), og::sim::kSnapshotMessageType), 4)
        << "each client's first keyframe went in parts";
}

// A delta above the limit: every one of the 4000 walkers moves, turns and
// is hurt in one tick, the server sends that tick's delta in parts, and the
// mirror applies it.
// Break: ITransport::send_delta_snapshot sending the single-message form (a
// throw out of the server's tick).
TEST(LargeState, a_delta_above_the_limit_arrives_in_parts_and_applies)
{
    Side host;
    const std::vector<walker*> walkers = build_large_level(host, 13u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    Link link(host, {&mirror}, Wire::Raw);
    link.sync();
    link.expect_mirrors_match();

    Noise noise(99u);
    host.run([&] {
        for (walker* w : walkers)
            vary(*w, noise);
    });
    link.server_wire().clear_sent();
    link.step();
    ASSERT_EQ("delta", link.broadcast());
    const std::vector<std::uint8_t> types = carried_types(link.server_wire().sent());
    EXPECT_GE(std::count(types.begin(), types.end(), og::sim::kDeltaSnapshotMessageType), 2)
        << "the delta went in parts";
    link.expect_mirrors_match();
}

// A game whose messages all fit sends no part message at all: every frame
// of an ordinary game is a classic message.
// Break: frame_message sending parts from 65 bytes on (every message of a
// game would go in parts).
TEST(LargeState, an_ordinary_game_sends_no_part_message)
{
    Side host;
    host.add(FAMILY_SOLDIER, 0, 160, 160);
    host.add(FAMILY_ARCHER, 1, 480, 480);
    Side mirror;
    Link link(host, {&mirror}, Wire::Raw);
    link.sync();
    for (int i = 0; i < 8; ++i)
        link.step();
    link.expect_mirrors_match();
    ASSERT_FALSE(link.server_wire().sent().empty());
    for (const std::vector<std::uint8_t>& frame : link.server_wire().sent())
        EXPECT_NE(og::sim::kMessagePartMessageType, frame[1]);
}

// --- A message in parts lost on its way ----------------------------------------

namespace {

// Whether the mirror holds the server's world: the same snapshot hash.
bool mirror_matches(Side& host, Side& mirror)
{
    return mirror.keyframe().snapshot_hash == host.keyframe().snapshot_hash;
}

// The steps a lost message costs today, found by losing one whole: the next
// delta does not follow the client's baseline, so the client asks for a
// keyframe (GameClient::apply_delta_snapshot), and the server sends it at its
// next step (GameServer::broadcast_current_state, a forced keyframe).
inline constexpr int kStepsToHealALostMessage = 2;
inline constexpr int kMostHealSteps = 8;

// What losing one message in parts cost client 0, from the step after the one
// that lost it: whether it is still connected to the server, the steps until
// its mirror held the server's world again (0: not within kMostHealSteps),
// the keyframes it asked for, and the hash checks the server found wrong.
struct Healing
{
    bool connected = false;
    int steps = 0;
    std::uint32_t keyframe_requests = 0;
    std::size_t hash_mismatches = 0;
};

Healing heal(Link& link, Side& host, Side& mirror)
{
    Healing healing;
    for (int step = 1; step <= kMostHealSteps && healing.steps == 0; ++step)
    {
        link.step();
        if (mirror_matches(host, mirror))
            healing.steps = step;
    }
    healing.connected = !link.client_wire(0).connected_peers().empty();
    healing.keyframe_requests = link.client(0).keyframe_request_count();
    healing.hash_mismatches = link.server().snapshot_hash_mismatch_count();
    return healing;
}

// The large level played over a raw wire; the delta of a tick in which every
// walker changes goes in parts, and client 0 loses it on its way.
Healing lose_one_delta(Loss loss)
{
    Side host;
    const std::vector<walker*> walkers = build_large_level(host, 13u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    Link link(host, {&mirror}, Wire::Raw);
    link.sync();
    EXPECT_TRUE(mirror_matches(host, mirror));

    Noise noise(99u);
    host.run([&] {
        for (walker* w : walkers)
            vary(*w, noise);
    });
    link.client_wire(0).lose_next(og::sim::kDeltaSnapshotMessageType, loss);
    link.step();
    EXPECT_EQ("delta", link.broadcast());
    EXPECT_GE(link.client_wire(0).lost_frames(), 1u) << "a delta in parts was lost";
    EXPECT_FALSE(mirror_matches(host, mirror)) << "the client is behind";
    return heal(link, host, mirror);
}

// The large level played over a raw wire; the keyframe the server forces when
// client 0 confirms its first keyframe (the client's second keyframe of the
// level) goes in parts, and the client loses it on its way.
Healing lose_the_forced_keyframe(Loss loss)
{
    Side host;
    build_large_level(host, 19u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    Link link(host, {&mirror}, Wire::Raw);
    link.step();
    EXPECT_TRUE(link.client(0).baseline().has_value()) << "the first keyframe arrived";
    link.client_wire(0).lose_next(og::sim::kSnapshotMessageType, loss);
    link.step();
    EXPECT_EQ("keyframe", link.broadcast()) << "the client's ready forced a keyframe";
    EXPECT_GE(link.client_wire(0).lost_frames(), 1u) << "a keyframe in parts was lost";
    EXPECT_FALSE(mirror_matches(host, mirror)) << "the client is behind";
    return heal(link, host, mirror);
}

// What losing the keyframe client 0 asked for cost it.
struct RequestedKeyframeLost
{
    Healing healing;
    // The steps from the lost keyframe to the server's next periodic one.
    int steps_to_the_next_periodic_keyframe = 0;
};

// The large level, started a few ticks before a periodic keyframe, played
// over a raw wire; client 0 asks for a keyframe, and the keyframe that
// answers goes in parts and is lost on its way.
RequestedKeyframeLost lose_a_requested_keyframe(Loss loss)
{
    Side host;
    build_large_level(host, 29u);
    host.root().tick_count_ = og::sim::KEYFRAME_INTERVAL_TICKS - 10;
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    Link link(host, {&mirror}, Wire::Raw);
    link.sync();
    EXPECT_TRUE(mirror_matches(host, mirror));

    link.client(0).send_keyframe_request();
    link.client_wire(0).lose_next(og::sim::kSnapshotMessageType, loss);
    link.step();
    EXPECT_EQ("keyframe", link.broadcast()) << "the server answered the request";
    EXPECT_GE(link.client_wire(0).lost_frames(), 1u) << "a keyframe in parts was lost";
    EXPECT_FALSE(mirror_matches(host, mirror)) << "the client is behind";
    RequestedKeyframeLost lost;
    lost.steps_to_the_next_periodic_keyframe =
        og::sim::KEYFRAME_INTERVAL_TICKS -
        static_cast<int>(host.root().tick_count_ % og::sim::KEYFRAME_INTERVAL_TICKS);
    lost.healing = heal(link, host, mirror);
    return lost;
}

// What a client whose first keyframe of the level is lost meets.
struct FirstKeyframeLost
{
    // Three steps on: whether the client is still connected and has a
    // baseline, and the server's tick (the level waits at its start, at 0,
    // for the client to confirm it).
    bool connected_while_waiting = false;
    bool baseline_while_waiting = false;
    std::uint32_t tick_while_waiting = 0;
    // Still connected one millisecond before the ready deadline.
    bool connected_before_the_deadline = false;
    // Cut by the server at the deadline, its seat among the disconnected.
    bool cut_at_the_deadline = false;
    std::size_t disconnected_players = 0;

    bool operator==(const FirstKeyframeLost&) const = default;
};

FirstKeyframeLost lose_the_first_keyframe(Loss loss)
{
    std::uint64_t now_ms = 1000;
    Side host;
    build_large_level(host, 23u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    Link link(host, {&mirror}, Wire::Raw);
    link.server().set_wall_clock_ms_source([&now_ms] { return now_ms; });
    const auto connected = [&link] { return !link.client_wire(0).connected_peers().empty(); };
    // The client sends its seat's input every step, as a display sends it
    // every frame, so the server hears from it all along.
    InputState idle;
    idle.clear();
    const auto step = [&] {
        link.client(0).send_input(idle, host.root().tick_count_ + 1u);
        link.step();
    };

    // The level starts as the game starts one: every client is sent its
    // setup and first keyframe before the first step.
    link.client_wire(0).lose_next(og::sim::kSnapshotMessageType, loss);
    host.run([&] {
        link.server().send_initial_snapshots(og::sim::SnapshotCaptureMode::Peek);
    });
    link.poll_clients();
    EXPECT_GE(link.client_wire(0).lost_frames(), 1u) << "the first keyframe was lost";
    for (int i = 0; i < 3; ++i)
        step();
    FirstKeyframeLost lost;
    lost.connected_while_waiting = connected();
    lost.baseline_while_waiting = link.client(0).baseline().has_value();
    lost.tick_while_waiting = host.root().tick_count_;
    now_ms += og::sim::DISCONNECT_TIMEOUT_MS - 1;
    step();
    lost.connected_before_the_deadline = connected();
    now_ms += 1;
    step();
    lost.cut_at_the_deadline = !connected();
    lost.disconnected_players = link.server().disconnected_players().size();
    return lost;
}

} // namespace

// One delta lost on its way to the client, whole or by its tail (every part
// after the first: what a dying link cuts off): the client stays connected,
// and its mirror is the server's world again two steps later, by the one
// keyframe it asks for. A tail lost costs exactly what a whole lost delta
// costs; no hash check goes wrong.
// Break: MessagePartReceiver::take answering Malformed to any new message
// while it holds parts, as before (the client drops the server at the message
// after the lost tail).
TEST(LargeState, a_delta_that_loses_its_tail_heals_as_a_lost_delta_does)
{
    const Healing whole = lose_one_delta(Loss::Whole);
    const Healing tail = lose_one_delta(Loss::Tail);
    EXPECT_TRUE(whole.connected);
    EXPECT_EQ(kStepsToHealALostMessage, whole.steps);
    EXPECT_EQ(1u, whole.keyframe_requests);
    EXPECT_TRUE(tail.connected) << "a lost sequence is no offence";
    EXPECT_EQ(whole.steps, tail.steps);
    EXPECT_EQ(1u, tail.keyframe_requests);
    EXPECT_EQ(0u, tail.hash_mismatches);
}

// The same for the keyframe the server forces when the client confirms its
// first: lost whole or by its tail, the client stays connected and its mirror
// is the server's world again two steps later, by the one keyframe it asks
// for when the next delta does not follow its baseline.
// Break: MessagePartReceiver::take answering Malformed to any new message
// while it holds parts, as before (the client drops the server).
TEST(LargeState, a_forced_keyframe_that_loses_its_tail_heals_as_a_lost_delta_does)
{
    const Healing whole = lose_the_forced_keyframe(Loss::Whole);
    const Healing tail = lose_the_forced_keyframe(Loss::Tail);
    EXPECT_TRUE(whole.connected);
    EXPECT_EQ(kStepsToHealALostMessage, whole.steps);
    EXPECT_EQ(1u, whole.keyframe_requests);
    EXPECT_TRUE(tail.connected) << "a lost sequence is no offence";
    EXPECT_EQ(whole.steps, tail.steps);
    EXPECT_EQ(1u, tail.keyframe_requests);
    EXPECT_EQ(0u, tail.hash_mismatches);
}

// A keyframe the client asked for, lost whole or by its tail, is waited for
// as a requested keyframe never delivered: the client keeps waiting for it
// and lets the deltas pass, asks for nothing more, and its mirror is the
// server's world again at the server's next periodic keyframe (every
// KEYFRAME_INTERVAL_TICKS ticks), more than a lost delta costs but the same
// whether the keyframe was lost whole or by its tail. The client stays
// connected.
// Break: MessagePartReceiver::take answering Malformed to any new message
// while it holds parts, as before (the client drops the server).
TEST(LargeState, a_requested_keyframe_that_loses_its_tail_is_waited_for_as_one_never_delivered)
{
    const RequestedKeyframeLost whole = lose_a_requested_keyframe(Loss::Whole);
    const RequestedKeyframeLost tail = lose_a_requested_keyframe(Loss::Tail);
    EXPECT_TRUE(whole.healing.connected);
    EXPECT_GT(whole.steps_to_the_next_periodic_keyframe, kStepsToHealALostMessage);
    EXPECT_EQ(whole.steps_to_the_next_periodic_keyframe, whole.healing.steps);
    EXPECT_EQ(1u, whole.healing.keyframe_requests) << "nothing asks again";
    EXPECT_TRUE(tail.healing.connected) << "a lost sequence is no offence";
    EXPECT_EQ(whole.steps_to_the_next_periodic_keyframe,
              tail.steps_to_the_next_periodic_keyframe);
    EXPECT_EQ(whole.healing.steps, tail.healing.steps);
    EXPECT_EQ(1u, tail.healing.keyframe_requests);
    EXPECT_EQ(0u, tail.healing.hash_mismatches);
}

// A client whose first keyframe of the level loses its tail is where a client
// is whose first keyframe never arrives: with no baseline it never confirms
// the level and asks for nothing, the level waits at its start for every
// player, and the server cuts the client at its ready deadline,
// DISCONNECT_TIMEOUT_MS after the keyframe went out, as it cuts a client
// whose first keyframe was lost whole. The client's own receiver never drops
// the connection.
// Break: GameServer::update_timeouts without its ready-deadline cut (neither
// client is ever cut).
TEST(LargeState, a_first_keyframe_that_loses_its_tail_ends_as_one_never_delivered)
{
    const FirstKeyframeLost whole = lose_the_first_keyframe(Loss::Whole);
    const FirstKeyframeLost tail = lose_the_first_keyframe(Loss::Tail);
    EXPECT_TRUE(whole.connected_while_waiting);
    EXPECT_FALSE(whole.baseline_while_waiting);
    EXPECT_EQ(0u, whole.tick_while_waiting) << "the level waits at its start";
    EXPECT_TRUE(whole.connected_before_the_deadline);
    EXPECT_TRUE(whole.cut_at_the_deadline);
    EXPECT_EQ(1u, whole.disconnected_players);
    EXPECT_EQ(whole, tail);
}

// --- The payload bound -------------------------------------------------------

// With the server's bound lowered, a level that grows past it ends for every
// player at the next tick, told once in plain words: each client gets one
// level end, a withdraw to the current level (no win) carrying the words,
// marked terminal; the server's withdraw hook (what "Quit this mission"
// runs) runs once; no exception leaves the server's step; and nothing more
// is broadcast after it.
// Break: GameServer::broadcast_current_state without its bound check (the
// level plays on past the bound).
// Break: end_mission_too_large without its latch (every later tick ends the
// level again).
TEST(LargeState, a_level_grown_past_the_lowered_bound_ends_for_every_player_with_the_words)
{
    BoundedGame game;
    game.link->server().set_return_to_lobby_mode(true);
    std::vector<int> withdrawals;
    game.link->server().on_withdraw_accepted = [&](int destination) {
        withdrawals.push_back(destination);
        return true;
    };
    game.link->sync();
    game.lower_bound_above_the_current_state();
    game.link->step();
    ASSERT_TRUE(level_ends(game.link->flows(0)).empty()) << "the level fits its bound";

    game.grow();
    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(game.link->step());
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_NE(std::string::npos, log.find("game_server_state_too_large"));
    const int level = game.host.root().current_scenario;
    const std::vector<LevelEnd> expected = {{1, level, og::sim::kLevelTooLargeText}};
    EXPECT_EQ(expected, level_ends(game.link->flows(0)));
    EXPECT_EQ(expected, level_ends(game.link->flows(1)));
    EXPECT_TRUE(has_set_end(game.link->flows(0)));
    EXPECT_TRUE(has_set_end(game.link->flows(1)));
    EXPECT_EQ((std::vector<int>{level}), withdrawals);

    const std::size_t flows_before = game.link->flows(0).size();
    const std::uint32_t seen_before = game.link->client(0).last_seen_server_tick();
    for (int i = 0; i < 3; ++i)
        EXPECT_NO_THROW(game.link->step());
    EXPECT_EQ(flows_before, game.link->flows(0).size()) << "told once";
    EXPECT_EQ(seen_before, game.link->client(0).last_seen_server_tick())
        << "nothing more is broadcast";
    EXPECT_EQ(1u, withdrawals.size());
}

// A server with no withdraw hook (or one that fails) still ends the level
// for every player with the words, once: the players must be told, and the
// level cannot go on. No level loads after it, so the end is terminal even
// outside return-to-lobby mode: no display waits for a next level.
// Break: GameServer::withdraw_every_player returning before the level end
// when the hook did not take the withdraw.
// Break: withdraw_every_player marking the end terminal only in
// return-to-lobby mode (each display waits for a level that never loads).
TEST(LargeState, without_a_withdraw_hook_the_level_still_ends_once_with_the_words)
{
    BoundedGame game;
    game.link->sync();
    game.lower_bound_above_the_current_state();
    game.grow();
    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(game.link->step());
    (void)testing::internal::GetCapturedStderr();
    const int level = game.host.root().current_scenario;
    const std::vector<LevelEnd> expected = {{1, level, og::sim::kLevelTooLargeText}};
    EXPECT_EQ(expected, level_ends(game.link->flows(0)));
    EXPECT_EQ(expected, level_ends(game.link->flows(1)));
    EXPECT_TRUE(has_set_end(game.link->flows(0)))
        << "no level loads after it: the end is terminal";
    EXPECT_TRUE(has_set_end(game.link->flows(1)));
    for (int i = 0; i < 3; ++i)
        game.link->step();
    EXPECT_EQ(expected, level_ends(game.link->flows(0))) << "told once";
}

// On a server that reloads the level in-session (no return to the lobby),
// the withdraw hook's reload makes every client load the level again, and the
// reloaded level streams again: the latch is released when a level loads.
// (The hook stands in for a reload of a level that fits by raising the bound
// again.)
// Break: prepare_clients_for_loaded_level not releasing the latch (the
// reloaded level is never sent).
TEST(LargeState, a_level_reloaded_by_the_withdraw_streams_again)
{
    BoundedGame game;
    game.link->sync();
    const std::uint32_t generation = game.link->client(0).initial_setup()->setup_generation;
    game.lower_bound_above_the_current_state();
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        game.link->server().set_max_message_payload_bytes(og::sim::kMaxMessagePayloadBytes);
        return true;
    };
    game.grow();

    testing::internal::CaptureStderr();
    game.link->step();
    (void)testing::internal::GetCapturedStderr();
    EXPECT_EQ(1, withdrawals);
    EXPECT_EQ(1u, level_ends(game.link->flows(0)).size());
    game.link->step();
    // Each display has loaded the level again (what its setup callback does
    // in the game).
    game.link->client(0).send_client_ready();
    game.link->client(1).send_client_ready();
    for (int i = 0; i < 4; ++i)
        game.link->step();
    ASSERT_TRUE(game.link->client(0).initial_setup().has_value());
    EXPECT_LT(generation, game.link->client(0).initial_setup()->setup_generation)
        << "the clients load the level again";
    EXPECT_EQ(game.host.root().tick_count_, game.link->client(0).last_seen_server_tick())
        << "and the server streams it again";
    EXPECT_EQ(1u, level_ends(game.link->flows(0)).size());
    game.link->expect_mirrors_match();
}

// On a server that loads the next level in-session, a level too large as it
// loads ends at once for every player, with the words: in the step that loads
// it each client gets the win's level end, the new level's setup and then a
// terminal level end carrying the words, so none waits for a first keyframe
// it could never be sent (until the ready deadline cut it). The withdraw hook
// does not run: a withdraw would only load the level again, as large. Nothing
// more is sent after it, even once the clients confirm the level.
// Break: prepare_clients_for_loaded_level without its measure (the clients
// are told nothing as the level loads).
// Break: withdraw_every_player running the withdraw hook before the level's
// first tick.
TEST(LargeState, a_level_too_large_as_it_loads_in_session_ends_at_once_for_every_player)
{
    BoundedGame game;
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        return false;
    };
    constexpr int kNextLevel = 7;
    game.load_next_levels_in_session(/*grown=*/true);
    game.link->sync();
    const std::uint32_t generation = game.link->client(0).initial_setup()->setup_generation;
    game.lower_bound_above_the_current_state();

    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(game.win_to(kNextLevel));
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_NE(std::string::npos, log.find("game_server_state_too_large"));
    const std::vector<LevelEnd> expected = {{0, kNextLevel, ""},
                                            {1, kNextLevel, og::sim::kLevelTooLargeText}};
    for (std::size_t i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_EQ(expected, level_ends(game.link->flows(i)));
        EXPECT_TRUE(has_set_end(game.link->flows(i)));
        ASSERT_TRUE(game.link->client(i).initial_setup().has_value());
        EXPECT_LT(generation, game.link->client(i).initial_setup()->setup_generation)
            << "the client was sent the new level's setup";
    }
    EXPECT_EQ(0, withdrawals);

    const std::size_t flows_before = game.link->flows(0).size();
    game.link->client(0).send_client_ready();
    game.link->client(1).send_client_ready();
    for (int i = 0; i < 3; ++i)
        EXPECT_NO_THROW(game.link->step());
    EXPECT_EQ(flows_before, game.link->flows(0).size()) << "told once";
    EXPECT_EQ(expected, level_ends(game.link->flows(1)));
}

// A level that grows past the bound after it loaded in-session, before its
// first keyframes went out, ends then, for every player, with the words: the
// clients that confirmed the new level are told by a terminal level end
// instead of being sent a keyframe the wire refuses; the withdraw hook does
// not run (nothing was played); and nothing more is sent however long the
// clients wait and confirm.
// Break: send_first_keyframe without its measure (the keyframe goes out).
// Break: broadcast_launch_handshake without its latch (each later step ends
// the level again).
TEST(LargeState, a_level_grown_past_the_bound_before_its_first_keyframes_ends_for_every_player)
{
    BoundedGame game;
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        return false;
    };
    constexpr int kNextLevel = 8;
    game.load_next_levels_in_session(/*grown=*/false);
    game.link->sync();
    game.lower_bound_above_the_current_state();
    game.win_to(kNextLevel);
    ASSERT_EQ((std::vector<LevelEnd>{{0, kNextLevel, ""}}), level_ends(game.link->flows(0)))
        << "the level fits as it loads";
    const std::uint32_t seen = game.link->client(0).last_seen_server_tick();

    game.grow();
    game.link->client(0).send_client_ready();
    game.link->client(1).send_client_ready();
    testing::internal::CaptureStderr();
    EXPECT_NO_THROW(game.link->step());
    (void)testing::internal::GetCapturedStderr();
    const std::vector<LevelEnd> expected = {{0, kNextLevel, ""},
                                            {1, kNextLevel, og::sim::kLevelTooLargeText}};
    for (std::size_t i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_EQ(expected, level_ends(game.link->flows(i)));
        EXPECT_TRUE(has_set_end(game.link->flows(i)));
    }
    EXPECT_EQ(seen, game.link->client(0).last_seen_server_tick()) << "no keyframe went out";
    EXPECT_EQ(0, withdrawals);

    for (int i = 0; i < 3; ++i)
    {
        game.link->client(0).send_client_ready();
        game.link->client(1).send_client_ready();
        EXPECT_NO_THROW(game.link->step());
    }
    EXPECT_EQ(expected, level_ends(game.link->flows(0))) << "told once";
    EXPECT_EQ(expected, level_ends(game.link->flows(1)));
    EXPECT_EQ(seen, game.link->client(1).last_seen_server_tick());
}

// A level too large for the first keyframes of the session that starts on it
// ends before any is sent: each client gets the level's setup and a terminal
// level end with the words, and no keyframe; the withdraw hook does not run.
// Break: send_initial_snapshots not ending the mission when a first keyframe
// is refused (the clients are told nothing).
TEST(LargeState, a_level_too_large_for_its_first_keyframes_ends_before_any_is_sent)
{
    BoundedGame game;
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        return false;
    };
    game.link->server().set_max_message_payload_bytes(
        og::sim::snapshot_payload_size(game.host.keyframe()) - 1);
    testing::internal::CaptureStderr();
    game.host.run([&] {
        game.link->server().send_initial_snapshots(og::sim::SnapshotCaptureMode::Peek);
    });
    game.link->step();
    (void)testing::internal::GetCapturedStderr();
    const int level = game.host.root().current_scenario;
    for (std::size_t i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(i);
        EXPECT_TRUE(game.link->client(i).initial_setup().has_value());
        EXPECT_FALSE(game.link->client(i).baseline().has_value()) << "no keyframe";
        EXPECT_EQ((std::vector<LevelEnd>{{1, level, og::sim::kLevelTooLargeText}}),
                  level_ends(game.link->flows(i)));
        EXPECT_TRUE(has_set_end(game.link->flows(i)));
    }
    EXPECT_EQ(0, withdrawals);
}

// A client's first keyframe sent outside a broadcast (a seat added during a
// level) is measured as every other: above the bound, the mission ends for
// every player with the words there and then, before another step, and the
// withdraw hook runs once (the level was played).
// Break: send_initial_snapshot not ending the mission when the keyframe is
// refused (the players are told only by the next step's broadcast).
TEST(LargeState, a_first_keyframe_sent_during_a_level_above_the_bound_ends_it)
{
    BoundedGame game;
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        return false;
    };
    game.link->sync();
    game.lower_bound_above_the_current_state();
    game.grow();
    testing::internal::CaptureStderr();
    game.host.run([&] {
        game.link->server().send_initial_snapshot(game.link->peer(1),
                                                  og::sim::SnapshotCaptureMode::Peek);
    });
    game.link->poll_clients();
    (void)testing::internal::GetCapturedStderr();
    const int level = game.host.root().current_scenario;
    const std::vector<LevelEnd> expected = {{1, level, og::sim::kLevelTooLargeText}};
    EXPECT_EQ(expected, level_ends(game.link->flows(0)));
    EXPECT_EQ(expected, level_ends(game.link->flows(1)));
    EXPECT_EQ(1, withdrawals);
    game.link->step();
    EXPECT_EQ(expected, level_ends(game.link->flows(0))) << "told once";
    EXPECT_EQ(1, withdrawals);
}

// A tick of more events than one batch may carry reaches every client whole
// and in order: the server sends them as consecutive batches of at most
// kMaxEventBatchEvents events, each numbered, which every reader takes, over
// the in-process transport (each batch read back as the wire carries it) and
// over a raw wire; the client stays with the server.
// Break: GameServer::forward_event_batch sending a tick's events as one batch
// (no reader takes it: the in-process transport delivers nothing, and a raw
// reader drops the connection).
TEST(LargeState, a_tick_of_more_events_than_a_batch_carries_reaches_every_client_in_batches)
{
    for (const Wire wire : {Wire::Typed, Wire::Raw})
    {
        SCOPED_TRACE(wire == Wire::Typed ? "typed" : "raw");
        Side host;
        host.add(FAMILY_SOLDIER, 0, 160, 160);
        host.add(FAMILY_ARCHER, 1, 480, 480);
        Side mirror;
        Link link(host, {&mirror}, wire);
        link.sync();
        const std::size_t sims_before = link.sims(0).size();

        constexpr std::uint32_t kMarker = 0x5eedu;
        const std::size_t count = og::sim::kMaxEventBatchEvents + 1;
        for (std::size_t i = 0; i < count; ++i)
        {
            host.events().push(og::sim::EventKind::PlaySound,
                               static_cast<std::uint32_t>(i), kMarker);
        }
        link.step();

        std::vector<std::uint32_t> sounds;
        std::vector<std::uint32_t> sequences;
        for (std::size_t b = sims_before; b < link.sims(0).size(); ++b)
        {
            const og::sim::SimEventBatch& batch = link.sims(0)[b];
            EXPECT_LE(batch.events.size(), og::sim::kMaxEventBatchEvents);
            sequences.push_back(batch.sequence);
            for (const og::sim::Event& event : batch.events)
            {
                if (event.kind == og::sim::EventKind::PlaySound && event.b == kMarker)
                    sounds.push_back(event.a);
            }
        }
        ASSERT_EQ(count, sounds.size());
        for (std::size_t i = 0; i < count; ++i)
            ASSERT_EQ(i, sounds[i]) << "in order";
        ASSERT_GE(sequences.size(), 2u);
        for (std::size_t b = 1; b < sequences.size(); ++b)
            EXPECT_EQ(sequences[b - 1] + 1u, sequences[b]);
        link.step();
        EXPECT_EQ(host.root().tick_count_, link.client(0).last_seen_server_tick())
            << "the client stays with the server";
    }
}

// A tick that ends the level on its own ends as it ended, even above the
// bound: its own level end goes out, without the words, and no withdraw runs.
// Break: the bound check ahead of the tick's own level end (the win becomes
// a withdraw).
TEST(LargeState, a_tick_that_ends_the_level_itself_ends_as_it_ended_above_the_bound)
{
    BoundedGame game;
    int withdrawals = 0;
    game.link->server().on_withdraw_accepted = [&](int) {
        ++withdrawals;
        return true;
    };
    game.link->sync();
    game.lower_bound_above_the_current_state();
    game.grow();
    game.host.events().push(og::sim::EventKind::EndGame, 0u, static_cast<std::uint32_t>(-1));
    game.link->step();
    const std::vector<LevelEnd> ends = level_ends(game.link->flows(0));
    ASSERT_EQ(1u, ends.size());
    EXPECT_EQ(0, ends[0].ending);
    EXPECT_TRUE(ends[0].text.empty());
    EXPECT_EQ(0, withdrawals);
}

// --- A replay ----------------------------------------------------------------

// A replay whose first keyframe needs parts records it in parts (its own
// length field holds them) and plays back to the same state; a replay whose
// first keyframe fits stores it byte for byte as the one message it always
// was.
// Break: serialize_replay storing the single-message form (a throw on the
// large level).
TEST(LargeState, a_replay_whose_first_keyframe_needs_parts_records_and_plays_back)
{
    Side host;
    build_large_level(host, 17u);
    og::sim::ReplayHeader header;
    header.campaign_id = "test";
    header.level_id = 1;
    og::sim::ReplayRecorder recorder(header);
    host.run([&] { recorder.record_initial_world(host.root()); });
    ASSERT_GE(og::sim::snapshot_message_frames(recorder.initial_snapshot()).size(), 2u);
    InputState idle;
    idle.clear();
    for (std::uint32_t tick = 1; tick <= 4; ++tick)
    {
        recorder.record_input(tick, idle);
        host.tick();
        host.run([&] { recorder.record_world_keyframe(tick, host.root()); });
    }

    og::sim::ReplayPlayer player;
    ASSERT_TRUE(player.load_bytes(recorder.serialize()));
    player.set_checkpoints(recorder.checkpoints());
    Side playback;
    playback.root().resize_grid(kLargeSide, kLargeSide);
    ASSERT_TRUE(playback.run(
        [&] { return og::sim::apply_snapshot(playback.root(), player.initial_snapshot()); }));
    for (std::uint32_t tick = 1; tick <= 4; ++tick)
    {
        playback.tick();
        const std::optional<og::sim::ReplayVerificationFailure> failure =
            playback.run([&] { return player.verify_world(playback.root(), tick); });
        EXPECT_EQ("none", difference(failure)) << "tick " << tick;
    }
    EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(
                          4, host.keyframe(), playback.keyframe())));

    Side small;
    small.add(FAMILY_SOLDIER, 0, 160, 160);
    og::sim::ReplayRecorder small_recorder(header);
    small.run([&] { small_recorder.record_initial_world(small.root()); });
    const std::vector<std::uint8_t> bytes = small_recorder.serialize();
    const std::vector<std::uint8_t> classic =
        og::sim::serialize_snapshot(small_recorder.initial_snapshot());
    EXPECT_NE(bytes.end(), std::search(bytes.begin(), bytes.end(), classic.begin(), classic.end()))
        << "a fitting first keyframe is stored as its one classic message";
}

// --- The real WebSocket pair --------------------------------------------------

// The large level's first keyframe crosses the real WebSocket server and
// client transports in parts (each frame within both ends' frame limits) and
// arrives whole: the mirror is the server's world.
// Break: the WebSocket client's inbound frame limit lowered to 65,536 bytes,
// below a full part's 65,539 (the keyframe never arrives).
TEST(NetTransportWebSocketServer, a_keyframe_in_parts_crosses_the_real_websocket_pair_whole)
{
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server_transport(port, server_options);
    server_transport.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client_transport(
        std::format("ws://127.0.0.1:{}", port), client_options);
    client_transport.accept_connections();
    ASSERT_TRUE(wait_until([&] {
        (void)client_transport.poll();
        return client_transport.connected_peers().size() == 1u;
    }));

    Side host;
    build_large_level(host, 21u);
    ASSERT_GE(og::sim::snapshot_message_frames(host.keyframe()).size(), 2u);
    Side mirror;
    mirror.root().resize_grid(kLargeSide, kLargeSide);
    og::sim::GameServer server(host.root(), host.events(), server_transport);
    og::sim::GameClient client(client_transport, client_options.remote_peer_id,
                               &mirror.root());

    ASSERT_TRUE(wait_until([&] {
        host.run([&] { server.poll_incoming_messages(); });
        return server_transport.connected_peers().size() == 1u;
    }));
    walker* const hero = host.add(FAMILY_SOLDIER, 0, 320, 320);
    host.run([&] { server.bind_player(server_transport.connected_peers().front(), 0u, 0, hero); });

    ASSERT_TRUE(wait_until(
        [&] {
            mirror.run([&] { client.poll_messages(1.0f); });
            if (!client.baseline().has_value())
                host.run([&] { server.step(); });
            return client.baseline().has_value();
        },
        30s))
        << "the first keyframe never arrived whole";
    ASSERT_TRUE(wait_until([&] {
        mirror.run([&] { client.poll_messages(1.0f); });
        return client.last_seen_server_tick() == host.root().tick_count_;
    }));
    const WorldSnapshot server_keyframe = host.keyframe();
    const WorldSnapshot mirror_keyframe = mirror.keyframe();
    EXPECT_EQ("none", difference(og::sim::find_first_snapshot_difference(
                          server_keyframe.tick_count, server_keyframe, mirror_keyframe)));
    EXPECT_EQ(server_keyframe.snapshot_hash, mirror_keyframe.snapshot_hash);
    EXPECT_EQ(kLargeWalkers + 1, mirror_keyframe.oblist.size());
}
