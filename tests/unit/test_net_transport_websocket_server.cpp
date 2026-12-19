#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/platform/net_transport_websocket_server.h>

#include <gtest/gtest.h>

#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../test_network_fixture.h"
#include "../test_teardown_ceiling.h"

namespace {

using namespace std::chrono_literals;

class IxNetSystemScope
{
public:
    IxNetSystemScope()
    {
        if (!ix::initNetSystem())
            throw std::runtime_error("failed to initialize IXWebSocket network system");
    }

    ~IxNetSystemScope()
    {
        (void)ix::uninitNetSystem();
    }
};

class WebSocketClientProbe
{
public:
    explicit WebSocketClientProbe(std::string url)
        : url_(std::move(url))
    {
        websocket_.disableAutomaticReconnection();
        websocket_.setUrl(url_);
        websocket_.setOnMessageCallback(
            [this](const ix::WebSocketMessagePtr& message) {
                handle_message(message);
            });
    }

    ~WebSocketClientProbe()
    {
        stop();
    }

    void start()
    {
        websocket_.start();
        started_ = true;
    }

    void stop()
    {
        if (!started_)
            return;

        websocket_.stop();
        started_ = false;
    }

    bool wait_until_open(std::chrono::milliseconds timeout = 5s)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [this] {
            return open_ || !error_.empty();
        }) && open_;
    }

    bool wait_until_closed(std::chrono::milliseconds timeout = 5s)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [this] {
            return !open_;
        });
    }

    bool wait_for_binary_message_count(std::size_t expected_count,
                                       std::chrono::milliseconds timeout = 5s)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [this, expected_count] {
            return binary_messages_.size() >= expected_count || !error_.empty();
        }) && binary_messages_.size() >= expected_count;
    }

    std::vector<std::vector<std::uint8_t>> binary_messages() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return binary_messages_;
    }

    std::string error() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return error_;
    }

    std::uint16_t close_code() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return close_code_;
    }

    std::string close_reason() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return close_reason_;
    }

    bool send_text(const std::string& text)
    {
        return websocket_.sendText(text).success;
    }

    bool send_ping()
    {
        return websocket_.ping("probe").success;
    }

    bool send_binary(std::span<const std::uint8_t> bytes)
    {
        const char* raw_bytes = reinterpret_cast<const char*>(bytes.data());
        const std::string payload =
            (raw_bytes == nullptr || bytes.empty())
                ? std::string()
                : std::string(raw_bytes, raw_bytes + bytes.size());
        const ix::WebSocketSendInfo send_info = websocket_.sendBinary(payload);
        if (send_info.success)
            return true;

        std::lock_guard<std::mutex> lock(mutex_);
        if (error_.empty())
            error_ = "failed to send websocket binary payload";
        condition_.notify_all();
        return false;
    }

private:
    void handle_message(const ix::WebSocketMessagePtr& message)
    {
        if (!message)
            return;

        std::lock_guard<std::mutex> lock(mutex_);
        switch (message->type)
        {
        case ix::WebSocketMessageType::Open:
            open_ = true;
            break;

        case ix::WebSocketMessageType::Message:
            if (message->binary)
            {
                binary_messages_.emplace_back(message->str.begin(),
                                              message->str.end());
            }
            break;

        case ix::WebSocketMessageType::Close:
            open_ = false;
            close_code_ = message->closeInfo.code;
            close_reason_ = message->closeInfo.reason;
            break;

        case ix::WebSocketMessageType::Error:
            open_ = false;
            error_ = message->errorInfo.reason;
            break;

        default:
            break;
        }

        condition_.notify_all();
    }

    std::string url_;
    ix::WebSocket websocket_;
    bool started_ = false;

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    bool open_ = false;
    std::uint16_t close_code_ = 0;
    std::string close_reason_;
    std::string error_;
    std::vector<std::vector<std::uint8_t>> binary_messages_;
};

template <typename Predicate>
bool wait_until(Predicate&& predicate,
                std::chrono::milliseconds timeout = 5s)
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

std::vector<og::sim::ReceivedMessage> poll_until_messages(
    og::sim::WebSocketServerTransport& transport,
    std::size_t expected_count,
    std::chrono::milliseconds timeout = 5s)
{
    std::vector<og::sim::ReceivedMessage> messages;
    const bool ok = wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = transport.poll();
            messages.insert(messages.end(),
                            std::make_move_iterator(polled.begin()),
                            std::make_move_iterator(polled.end()));
            return messages.size() >= expected_count;
        },
        timeout);
    EXPECT_TRUE(ok);
    return messages;
}

bool poll_until_peer_count(og::sim::WebSocketServerTransport& transport,
                           std::size_t expected_count,
                           std::chrono::milliseconds timeout = 5s)
{
    return wait_until(
        [&] {
            (void)transport.poll();
            return transport.connected_peers().size() == expected_count;
        },
        timeout);
}

std::uint32_t decode_client_ready_tick(std::span<const std::uint8_t> bytes)
{
    const auto decoded = og::sim::deserialize_client_ready_message(bytes);
    EXPECT_TRUE(decoded.has_value());
    return decoded ? decoded->last_applied_tick : 0u;
}

std::uint32_t decode_keyframe_request_tick(std::span<const std::uint8_t> bytes)
{
    const auto decoded = og::sim::deserialize_keyframe_request_message(bytes);
    EXPECT_TRUE(decoded.has_value());
    return decoded ? decoded->last_seen_tick : 0u;
}

TEST(NetTransportWebSocketServer,
     poll_defers_peer_state_until_game_thread_and_roundtrips_binary_frames)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";

    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    WebSocketClientProbe client(std::format("ws://127.0.0.1:{}", port));
    client.start();
    ASSERT_TRUE(client.wait_until_open()) << client.error();

    EXPECT_TRUE(transport.connected_peers().empty());
    EXPECT_TRUE(transport.poll().empty());

    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const og::sim::PeerId peer_id = peers.front();

    const std::vector<std::uint8_t> client_ready =
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 17u});
    ASSERT_TRUE(client.send_binary(client_ready)) << client.error();

    const auto received_messages = poll_until_messages(transport, 1u);
    ASSERT_EQ(1u, received_messages.size());
    EXPECT_EQ(peer_id, received_messages.front().peer_id);
    EXPECT_EQ(17u, decode_client_ready_tick(received_messages.front().data));

    transport.send_keyframe_request(
        peer_id,
        std::make_shared<og::sim::KeyframeRequestMessage>(
            og::sim::KeyframeRequestMessage{.last_seen_tick = 33u}));

    ASSERT_TRUE(client.wait_for_binary_message_count(1u)) << client.error();
    const auto client_messages = client.binary_messages();
    ASSERT_EQ(1u, client_messages.size());
    EXPECT_EQ(33u, decode_keyframe_request_tick(client_messages.front()));

    client.stop();
    EXPECT_EQ((std::vector<og::sim::PeerId>{peer_id}), transport.connected_peers());
    ASSERT_TRUE(poll_until_peer_count(transport, 0u));
    EXPECT_TRUE(transport.connected_peers().empty());
}

TEST(NetTransportWebSocketServer,
     preserves_per_peer_message_order_under_concurrent_bidirectional_traffic)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    constexpr std::size_t kClientCount = 4;
    constexpr std::uint32_t kMessageCount = 24;
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";

    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    std::vector<std::unique_ptr<WebSocketClientProbe>> clients;
    clients.reserve(kClientCount);
    for (std::size_t index = 0; index < kClientCount; ++index)
    {
        auto client = std::make_unique<WebSocketClientProbe>(
            std::format("ws://127.0.0.1:{}", port));
        client->start();
        ASSERT_TRUE(client->wait_until_open()) << client->error();
        clients.push_back(std::move(client));
    }

    ASSERT_TRUE(poll_until_peer_count(transport, kClientCount));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(kClientCount, peers.size());

    std::vector<std::thread> sender_threads;
    sender_threads.reserve(kClientCount);
    for (std::size_t client_index = 0; client_index < clients.size(); ++client_index)
    {
        sender_threads.emplace_back([&, client_index] {
            for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
            {
                const auto bytes = og::sim::serialize_client_ready_message(
                    og::sim::ClientReadyMessage{.last_applied_tick = sequence});
                if (!clients[client_index]->send_binary(bytes))
                    return;
            }
        });
    }

    std::vector<og::sim::ReceivedMessage> inbound_messages;
    inbound_messages.reserve(kClientCount * kMessageCount);
    for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
    {
        for (const og::sim::PeerId peer_id : peers)
        {
            transport.send_keyframe_request(
                peer_id,
                std::make_shared<og::sim::KeyframeRequestMessage>(
                    og::sim::KeyframeRequestMessage{.last_seen_tick = sequence}));
        }

        std::vector<og::sim::ReceivedMessage> polled = transport.poll();
        inbound_messages.insert(inbound_messages.end(),
                                std::make_move_iterator(polled.begin()),
                                std::make_move_iterator(polled.end()));
    }

    for (auto& sender : sender_threads)
        sender.join();

    ASSERT_TRUE(wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = transport.poll();
            inbound_messages.insert(inbound_messages.end(),
                                    std::make_move_iterator(polled.begin()),
                                    std::make_move_iterator(polled.end()));
            return inbound_messages.size() >= kClientCount * kMessageCount;
        },
        5s));

    std::vector<std::vector<std::uint32_t>> inbound_sequences(peers.size());
    for (const auto& message : inbound_messages)
    {
        const auto peer_it =
            std::find(peers.begin(), peers.end(), message.peer_id);
        ASSERT_NE(peers.end(), peer_it);
        const std::size_t peer_index =
            static_cast<std::size_t>(std::distance(peers.begin(), peer_it));
        inbound_sequences[peer_index].push_back(
            decode_client_ready_tick(message.data));
    }

    for (const auto& sequences : inbound_sequences)
    {
        ASSERT_EQ(kMessageCount, sequences.size());
        for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
            EXPECT_EQ(sequence, sequences[static_cast<std::size_t>(sequence)]);
    }

    for (const auto& client : clients)
    {
        ASSERT_TRUE(client->wait_for_binary_message_count(kMessageCount)) << client->error();
        const auto client_messages = client->binary_messages();
        ASSERT_EQ(kMessageCount, client_messages.size());
        for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
        {
            EXPECT_EQ(sequence,
                      decode_keyframe_request_tick(
                          client_messages[static_cast<std::size_t>(sequence)]));
        }
    }

    for (auto& client : clients)
        client->stop();

    ASSERT_TRUE(poll_until_peer_count(transport, 0u));
}

TEST(NetTransportWebSocketServer,
     send_to_peer_with_pending_disconnect_is_ignored_until_poll_removes_it)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";

    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    WebSocketClientProbe client(std::format("ws://127.0.0.1:{}", port));
    client.start();
    ASSERT_TRUE(client.wait_until_open()) << client.error();

    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const og::sim::PeerId peer_id = peers.front();

    client.stop();
    ASSERT_TRUE(client.wait_until_closed());

    EXPECT_EQ((std::vector<og::sim::PeerId>{peer_id}), transport.connected_peers());
    EXPECT_NO_THROW(
        transport.send_keyframe_request(
            peer_id,
            std::make_shared<og::sim::KeyframeRequestMessage>(
                og::sim::KeyframeRequestMessage{.last_seen_tick = 99u})));

    ASSERT_TRUE(poll_until_peer_count(transport, 0u));
    EXPECT_TRUE(transport.connected_peers().empty());
}

// A null buffer with a nonzero length is a caller bug the game thread must
// hear about; an address that names no peer is routine (a client that left
// between two sends) and must stay silent.
TEST(NetTransportWebSocketServer,
     send_throws_on_a_null_buffer_and_ignores_addresses_with_no_peer)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";

    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    WebSocketClientProbe client(std::format("ws://127.0.0.1:{}", port));
    client.start();
    ASSERT_TRUE(client.wait_until_open()) << client.error();
    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const og::sim::PeerId peer_id = peers.front();

    // Positive arm: the same address delivers while the peer is connected.
    const std::vector<std::uint8_t> frame =
        og::sim::serialize_keyframe_request_message(
            og::sim::KeyframeRequestMessage{.last_seen_tick = 51u});
    transport.send(peer_id, frame.data(), frame.size());
    ASSERT_TRUE(client.wait_for_binary_message_count(1u)) << client.error();
    ASSERT_EQ(1u, client.binary_messages().size());
    EXPECT_EQ(51u, decode_keyframe_request_tick(client.binary_messages().front()));

    // The null-buffer guard runs before the peer lookup, so a LIVE peer still
    // throws rather than sending whatever the pointer aliased.
    EXPECT_THROW(transport.send(peer_id, nullptr, frame.size()),
                 std::runtime_error);
    // A zero-length send carries no buffer to be null about: it goes out as
    // an empty binary frame rather than throwing.
    EXPECT_NO_THROW(transport.send(peer_id, nullptr, 0u));
    ASSERT_TRUE(client.wait_for_binary_message_count(2u)) << client.error();
    ASSERT_EQ(2u, client.binary_messages().size());
    EXPECT_TRUE(client.binary_messages().back().empty());

    transport.disconnect(peer_id);
    EXPECT_TRUE(transport.connected_peers().empty());
    ASSERT_TRUE(client.wait_until_closed());

    // Both addressed calls are no-ops now, and neither reaches the wire.
    EXPECT_NO_THROW(transport.send(peer_id, frame.data(), frame.size()));
    EXPECT_NO_THROW(transport.disconnect(peer_id));
    EXPECT_TRUE(transport.connected_peers().empty());
    EXPECT_TRUE(transport.poll().empty());
    EXPECT_EQ(2u, client.binary_messages().size())
        << "a send to a departed peer must not reach the wire";
}

// The room is shared: a peer that sends a frame the server will not accept
// loses its own connection and nothing else. Text frames and control frames
// (ping/pong) are not protocol at all and must produce no inbox entry.
TEST(NetTransportWebSocketServer,
     non_binary_frames_are_ignored_and_an_oversize_frame_drops_only_its_sender)
{
    // Mirrors kMaxInboundFrameBytes in
    // src/platform/sdl/net_transport_websocket_server.cpp (file-local).
    constexpr std::size_t kServerMaxInboundFrameBytes = 128u * 1024u;

    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";

    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    WebSocketClientProbe good_client(std::format("ws://127.0.0.1:{}", port));
    WebSocketClientProbe flooder(std::format("ws://127.0.0.1:{}", port));
    good_client.start();
    ASSERT_TRUE(good_client.wait_until_open()) << good_client.error();
    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    flooder.start();
    ASSERT_TRUE(flooder.wait_until_open()) << flooder.error();
    ASSERT_TRUE(poll_until_peer_count(transport, 2u));

    // A text frame and a ping, then a real protocol frame from the same peer.
    // Only the protocol frame may appear, so the inbox is exactly one message.
    ASSERT_TRUE(good_client.send_text("hello server"));
    ASSERT_TRUE(good_client.send_ping());
    const std::vector<std::uint8_t> client_ready =
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 17u});
    ASSERT_TRUE(good_client.send_binary(client_ready)) << good_client.error();

    const auto received = poll_until_messages(transport, 1u);
    ASSERT_EQ(1u, received.size())
        << "a text or control frame must not enter the message queue";
    EXPECT_EQ(17u, decode_client_ready_tick(received.front().data));

    // One frame past the inbound cap: the sender is closed and its payload is
    // never delivered.
    const std::vector<std::uint8_t> oversize(
        kServerMaxInboundFrameBytes + 1u, 0x5au);
    ASSERT_TRUE(flooder.send_binary(oversize)) << flooder.error();
    ASSERT_TRUE(flooder.wait_until_closed());
    ASSERT_TRUE(poll_until_peer_count(transport, 1u));

    const std::vector<og::sim::ReceivedMessage> after_flood = transport.poll();
    EXPECT_EQ(0u, after_flood.size())
        << "an over-cap frame must never be delivered";

    // The well-behaved peer kept its seat and still talks.
    ASSERT_EQ(1u, transport.connected_peers().size());
    ASSERT_TRUE(good_client.send_binary(
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 18u})));
    const auto after_drop = poll_until_messages(transport, 1u);
    ASSERT_EQ(1u, after_drop.size());
    EXPECT_EQ(18u, decode_client_ready_tick(after_drop.front().data));
}

TEST(NetTransportWebSocketServer,
     network_fixture_keeps_four_clients_in_sync_over_loopback_websocket_at_12hz)
{
    constexpr std::uint32_t kStressTicks =
        static_cast<std::uint32_t>(og::sim::DEFAULT_SIM_TICKS_PER_SEC * 5);

    og::sim::test::NetworkTestFixture fixture({
        .player_count = 4,
        .level_id = 1,
        .tick_count = kStressTicks,
        .validate_serialization = false,
        .player_teams = {},
        .input_sequence =
            [](std::size_t, std::uint32_t) {
                InputState input{};
                return input;
            },
        .transport_backend =
            og::sim::test::NetworkTransportBackend::WebSocketLoopback,
        // 90s (not 10s): this 4-client/12hz loopback-websocket sync is
        // wall-clock-bound (~60 real-time-paced sim ticks) and runs many-x slower
        // under the coverage build with `ctest --parallel $(nproc)` contention —
        // observed 11.1s at the old 10s budget AND 31.1s after a 30s bump, both
        // timing out. The logic is correct (passes in <1s locally and in
        // non-coverage CI); 90s is generous headroom, well under the 180s ctest
        // cap, so instrumented/contended runners don't flake.
        .network_timeout = 90s,
    });

    fixture.run();
    // Both oracles below are satisfied by a server that never ticked (no
    // hash check is ever exchanged, and four tick-0 mirrors match a tick-0
    // server), so pin the authoritative tick first.
    ASSERT_EQ(kStressTicks, fixture.server_world().tick_count_)
        << "the 12hz stress must actually simulate " << kStressTicks
        << " ticks";
    for (std::size_t i = 0; i < 4; ++i)
    {
        EXPECT_GE(fixture.client(i).last_seen_server_tick(), kStressTicks)
            << "client " << i << " must catch up to the authoritative tick";
    }
    EXPECT_EQ(0u, fixture.server().snapshot_hash_mismatch_count());
    fixture.expect_clients_match_server();
}

TEST(NetTransportWebSocketServer,
     websocket_initial_sync_matches_authoritative_tick_zero_hash)
{
    og::sim::test::NetworkTestFixture fixture({
        .player_count = 4,
        .level_id = 1,
        .tick_count = 0,
        .validate_serialization = false,
        .player_teams = {},
        .input_sequence = {},
        .transport_backend =
            og::sim::test::NetworkTransportBackend::WebSocketLoopback,
        .network_timeout = 10s,
    });

    fixture.load_level();
    fixture.initial_sync();

    const og::sim::WorldSnapshot server_snapshot = fixture.with_server_context([&] {
        return og::sim::capture_keyframe_snapshot(fixture.server_world());
    });
    const std::uint32_t server_hash = server_snapshot.snapshot_hash;

    for (std::size_t index = 0; index < 4; ++index)
    {
        const auto& baseline = fixture.client(index).baseline();
        ASSERT_TRUE(baseline.has_value());
        EXPECT_EQ(server_hash, baseline->snapshot_hash) << "client " << index;

        const og::sim::WorldSnapshot client_snapshot =
            fixture.with_client_context(index, [&] {
                return og::sim::capture_keyframe_snapshot(
                    fixture.client_world(index));
            });
        EXPECT_EQ(server_hash, client_snapshot.snapshot_hash) << "client " << index;
    }

    // The four hash-check ACKs ride real loopback websockets and can straggle
    // in behind initial_sync() under machine load, and every
    // poll_incoming_messages() call CLEARS the server inbox — so a single poll
    // races the slowest client (observed 3/4 under contention). Accumulate
    // per-poll counts until all four arrive, bounded by wait_until's deadline.
    std::size_t snapshot_hash_checks = 0;
    wait_until([&] {
        fixture.with_server_context([&] {
            fixture.server().poll_incoming_messages();
        });
        for (const auto& message : fixture.server_inbox())
        {
            if (!message.snapshot_hash_check)
                continue;

            ++snapshot_hash_checks;
            EXPECT_EQ(0u, message.snapshot_hash_check->tick);
            EXPECT_EQ(server_hash, message.snapshot_hash_check->snapshot_hash)
                << "peer " << message.peer_id;
        }
        return snapshot_hash_checks >= 4u;
    });
    EXPECT_EQ(4u, snapshot_hash_checks);
}

TEST(IXWebSocketMessageCallback,
     an_empty_callback_ignores_dispatch_and_the_socket_remains_usable)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    ix::WebSocket socket;
    socket.disableAutomaticReconnection();
    socket.setUrl(std::format("ws://127.0.0.1:{}", port));
    EXPECT_FALSE(socket.isOnMessageCallbackRegistered());
    socket.start();

    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const std::uint8_t payload = 0x5au;
    transport.send(peers.front(), &payload, 1u);
    // The server counts the peer when ITS side of the handshake is done; the
    // client turns Open a moment later, once it has read the server's reply,
    // and sendBinary() answers false until then (IXWebSocket::sendMessage
    // returns early while not connected). Under machine load the send below
    // raced that moment. No callback is registered here (that is the test),
    // so the socket itself is asked.
    ASSERT_TRUE(wait_until([&] {
        return socket.getReadyState() == ix::ReadyState::Open;
    })) << "the client never opened";
    ASSERT_TRUE(socket.sendBinary("reply").success);
    const std::vector<og::sim::ReceivedMessage> reply =
        poll_until_messages(transport, 1u);
    ASSERT_EQ(1u, reply.size());
    EXPECT_EQ(peers.front(), reply.front().peer_id);
    EXPECT_EQ((std::vector<std::uint8_t>{'r', 'e', 'p', 'l', 'y'}),
              reply.front().data);
    socket.stop();
    ASSERT_TRUE(poll_until_peer_count(transport, 0u));
}

TEST(IXWebSocketMessageCallback,
     dispatch_snapshots_share_mutable_callback_state)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    ix::WebSocket socket;
    socket.disableAutomaticReconnection();
    socket.setUrl(std::format("ws://127.0.0.1:{}", port));

    std::mutex mutex;
    std::condition_variable condition;
    std::vector<int> observed_counts;
    socket.setOnMessageCallback(
        [&, dispatch_count = 0](const ix::WebSocketMessagePtr& message) mutable {
            if (!message ||
                (message->type != ix::WebSocketMessageType::Open &&
                 message->type != ix::WebSocketMessageType::Message))
            {
                return;
            }
            std::lock_guard<std::mutex> lock(mutex);
            observed_counts.push_back(++dispatch_count);
            condition.notify_all();
        });
    socket.start();

    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const std::array<std::uint8_t, 2> payloads = {0x31u, 0x32u};
    transport.send(peers.front(), &payloads[0], 1u);
    transport.send(peers.front(), &payloads[1], 1u);

    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, 5s, [&] {
            return observed_counts.size() == 3u;
        }));
        EXPECT_EQ((std::vector<int>{1, 2, 3}), observed_counts);
    }
    socket.stop();
}

TEST(IXWebSocketMessageCallback,
     replacement_completes_while_the_prior_dispatch_retains_its_target)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options options;
    options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport transport(port, options);
    transport.accept_connections();

    ix::WebSocket socket;
    socket.disableAutomaticReconnection();
    socket.setUrl(std::format("ws://127.0.0.1:{}", port));

    std::mutex mutex;
    std::condition_variable condition;
    bool entered = false;
    bool release = false;
    auto lifetime = std::make_shared<int>(17);
    std::weak_ptr<int> observed_lifetime = lifetime;
    socket.setOnMessageCallback(
        [&, lifetime](const ix::WebSocketMessagePtr& message) {
            (void)lifetime;
            if (!message || message->type != ix::WebSocketMessageType::Message)
                return;
            std::unique_lock<std::mutex> lock(mutex);
            entered = true;
            condition.notify_all();
            condition.wait(lock, [&] { return release; });
        });
    lifetime.reset();
    socket.start();

    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    const std::vector<og::sim::PeerId> peers = transport.connected_peers();
    ASSERT_EQ(1u, peers.size());
    const std::uint8_t payload = 0x71u;
    transport.send(peers.front(), &payload, 1u);
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(condition.wait_for(lock, 5s, [&] { return entered; }));
    }

    std::future<void> replacement = std::async(std::launch::async, [&] {
        socket.setOnMessageCallback(
            [](const ix::WebSocketMessagePtr&) {});
    });
    const std::future_status replacement_status = replacement.wait_for(2s);
    EXPECT_EQ(std::future_status::ready, replacement_status)
        << "callback dispatch must not hold the registration mutex";
    EXPECT_FALSE(observed_lifetime.expired())
        << "the in-flight dispatch must retain the callback it copied";

    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
    }
    condition.notify_all();
    replacement.get();
    EXPECT_TRUE(wait_until([&] { return observed_lifetime.expired(); }))
        << "the replaced callback must be released after dispatch returns";
    socket.stop();
}

TEST(IXWebSocketMessageCallback,
     registration_and_registration_queries_are_thread_safe)
{
    ix::WebSocket socket;
    constexpr int kRounds = 20'000;
    std::atomic<bool> start = false;
    std::atomic<int> writes = 0;
    std::atomic<int> reads = 0;

    std::thread writer([&] {
        while (!start.load(std::memory_order_acquire))
            std::this_thread::yield();
        for (int round = 0; round < kRounds; ++round)
        {
            if ((round & 1) == 0)
                socket.setOnMessageCallback(
                    [](const ix::WebSocketMessagePtr&) {});
            else
                socket.setOnMessageCallback({});
            writes.fetch_add(1, std::memory_order_relaxed);
        }
    });
    std::thread reader([&] {
        while (!start.load(std::memory_order_acquire))
            std::this_thread::yield();
        for (int round = 0; round < kRounds; ++round)
        {
            (void)socket.isOnMessageCallbackRegistered();
            reads.fetch_add(1, std::memory_order_relaxed);
        }
    });

    start.store(true, std::memory_order_release);
    writer.join();
    reader.join();
    EXPECT_EQ(kRounds, writes.load(std::memory_order_relaxed));
    EXPECT_EQ(kRounds, reads.load(std::memory_order_relaxed));

    socket.setOnMessageCallback([](const ix::WebSocketMessagePtr&) {});
    EXPECT_TRUE(socket.isOnMessageCallbackRegistered());
    socket.setOnMessageCallback({});
    EXPECT_FALSE(socket.isOnMessageCallbackRegistered());
}

TEST(NetTransportWebSocketServer,
     destruction_returns_while_a_client_is_still_connected)
{
    // ix::WebSocketServer::stop() closes the clients it can see and then joins
    // its gc thread, which only exits once every connection thread has ended.
    // A connection that is already in the client set but still inside its
    // handshake when that close pass runs ignores the close, comes up OPEN
    // afterwards and parks in an unbounded poll(), so its thread never ends,
    // the gc thread spins on closeTerminatedThreads() forever, and the server
    // destructor never returns. Stand a live client up, put more connections
    // into that handshake window, and require ~WebSocketServerTransport to
    // come back.
    //
    // Gated by a cycle COUNT, not a clock.
    IxNetSystemScope net_system;
    constexpr int kCycles = 200;
    constexpr int kRacingProbes = 3;
    constexpr auto kTeardownCeiling = 30s;

    for (int cycle = 0; cycle < kCycles; ++cycle)
    {
        og::sim::WebSocketServerTransport::Options options;
        options.host = "127.0.0.1";
        og::test::ListeningWebSocketServer listening =
            og::test::listen_websocket_server_on_available_port(options);
        const int port = listening.port;
        auto transport = std::move(listening.transport);

        const std::string url = std::format("ws://127.0.0.1:{}", port);
        std::vector<std::unique_ptr<WebSocketClientProbe>> probes;
        probes.push_back(std::make_unique<WebSocketClientProbe>(url));
        probes.back()->start();
        ASSERT_TRUE(probes.back()->wait_until_open())
            << "cycle " << cycle << ": " << probes.back()->error();
        ASSERT_TRUE(poll_until_peer_count(*transport, 1u)) << "cycle " << cycle;

        // These are deliberately not waited on: each one is somewhere between
        // accept() and the end of its handshake when the server goes away.
        for (int probe_index = 0; probe_index < kRacingProbes; ++probe_index)
        {
            probes.push_back(std::make_unique<WebSocketClientProbe>(url));
            probes.back()->start();
        }

        const bool destroyed = og::test::finishes_within(
            kTeardownCeiling,
            [owned = std::move(transport)]() mutable { owned.reset(); });
        if (!destroyed)
        {
            // Never touch the sockets still attached to a wedged server.
            for (auto& probe : probes)
                (void)probe.release();
            FAIL() << "server transport destruction wedged on cycle " << cycle
                   << ": a connection accepted around stop() stayed in an "
                      "unbounded poll(), so the gc join never returned";
        }

        probes.clear();
    }
}

// Mirrors the receive-queue caps in
// src/platform/sdl/net_transport_websocket_server.cpp (file-local).
constexpr std::size_t kServerMaxQueuedMessages = 1024u;
constexpr std::size_t kServerMaxInboundFrameBytes = 128u * 1024u;

// Drains the server until only `survivor` remains connected (bounded), and
// returns every frame delivered on the way.
std::vector<og::sim::ReceivedMessage> drain_until_only(
    og::sim::WebSocketServerTransport& transport,
    og::sim::PeerId survivor)
{
    std::vector<og::sim::ReceivedMessage> delivered;
    const bool dropped = wait_until([&] {
        std::vector<og::sim::ReceivedMessage> polled = transport.poll();
        delivered.insert(delivered.end(),
                         std::make_move_iterator(polled.begin()),
                         std::make_move_iterator(polled.end()));
        return transport.connected_peers() ==
            std::vector<og::sim::PeerId>{survivor};
    });
    EXPECT_TRUE(dropped) << "the flooder must be disconnected";
    return delivered;
}

struct FloodedServer
{
    IxNetSystemScope net_system;
    int port = ix::getFreePort();
    og::sim::WebSocketServerTransport transport;
    WebSocketClientProbe good_client;
    WebSocketClientProbe flooder;

    FloodedServer()
        : transport(port, loopback_options()),
          good_client(std::format("ws://127.0.0.1:{}", port)),
          flooder(std::format("ws://127.0.0.1:{}", port))
    {
    }

    static og::sim::WebSocketServerTransport::Options loopback_options()
    {
        og::sim::WebSocketServerTransport::Options options;
        options.host = "127.0.0.1";
        return options;
    }
};

// Rule (net_transport_websocket_server.cpp enqueue): a peer that floods
// frames faster than the game thread polls is capped at 1024 queued frames.
// The frame past the cap closes that peer 1008 "receive queue full" and
// disconnects it; the 1024 frames already queued are still delivered in
// order, and every other peer keeps working.
TEST(NetTransportWebSocketServer,
     a_frame_flood_past_the_queue_count_cap_closes_and_drops_only_the_flooder)
{
    FloodedServer fx;
    fx.transport.accept_connections();
    fx.good_client.start();
    ASSERT_TRUE(fx.good_client.wait_until_open()) << fx.good_client.error();
    ASSERT_TRUE(poll_until_peer_count(fx.transport, 1u));
    const og::sim::PeerId good_peer = fx.transport.connected_peers().front();
    fx.flooder.start();
    ASSERT_TRUE(fx.flooder.wait_until_open()) << fx.flooder.error();
    ASSERT_TRUE(poll_until_peer_count(fx.transport, 2u));

    // The game thread does not poll during the flood.
    for (std::uint32_t tick = 0; tick <= kServerMaxQueuedMessages; ++tick)
    {
        const std::vector<std::uint8_t> frame =
            og::sim::serialize_client_ready_message(
                og::sim::ClientReadyMessage{.last_applied_tick = tick});
        if (!fx.flooder.send_binary(frame))
            break;
    }
    ASSERT_TRUE(fx.flooder.wait_until_closed());
    EXPECT_EQ(1008, fx.flooder.close_code());
    EXPECT_EQ("receive queue full", fx.flooder.close_reason());

    const std::vector<og::sim::ReceivedMessage> delivered =
        drain_until_only(fx.transport, good_peer);
    ASSERT_EQ(kServerMaxQueuedMessages, delivered.size())
        << "exactly the frames queued before the cap must be delivered";
    for (std::size_t index = 0; index < delivered.size(); ++index)
    {
        ASSERT_EQ(index, decode_client_ready_tick(delivered[index].data))
            << "queued frames keep their order";
    }

    ASSERT_TRUE(fx.good_client.send_binary(
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 7u})));
    const auto after_flood = poll_until_messages(fx.transport, 1u);
    ASSERT_EQ(1u, after_flood.size());
    EXPECT_EQ(good_peer, after_flood.front().peer_id);
    EXPECT_EQ(7u, decode_client_ready_tick(after_flood.front().data));
}

// Rule (net_transport_websocket_server.cpp enqueue): the 16 MiB queued-byte
// budget caps a flooder long before the frame-count cap: 128 maximum-size
// frames (exactly 16 MiB) are held, the 129th closes the sender 1008.
TEST(NetTransportWebSocketServer,
     a_byte_flood_past_16_mib_closes_the_flooder_under_the_count_cap)
{
    FloodedServer fx;
    fx.transport.accept_connections();
    fx.good_client.start();
    ASSERT_TRUE(fx.good_client.wait_until_open()) << fx.good_client.error();
    ASSERT_TRUE(poll_until_peer_count(fx.transport, 1u));
    const og::sim::PeerId good_peer = fx.transport.connected_peers().front();
    fx.flooder.start();
    ASSERT_TRUE(fx.flooder.wait_until_open()) << fx.flooder.error();
    ASSERT_TRUE(poll_until_peer_count(fx.transport, 2u));

    constexpr std::size_t kFramesInBudget = 128u;
    const std::vector<std::uint8_t> max_frame(kServerMaxInboundFrameBytes, 0x3cu);
    for (std::size_t frame = 0; frame <= kFramesInBudget; ++frame)
    {
        if (!fx.flooder.send_binary(max_frame))
            break;
    }
    ASSERT_TRUE(fx.flooder.wait_until_closed(20s));
    EXPECT_EQ(1008, fx.flooder.close_code());
    EXPECT_EQ("receive queue full", fx.flooder.close_reason());

    const std::vector<og::sim::ReceivedMessage> delivered =
        drain_until_only(fx.transport, good_peer);
    EXPECT_EQ(kFramesInBudget, delivered.size())
        << "exactly the frames within the 16 MiB budget are delivered";
}

} // namespace
