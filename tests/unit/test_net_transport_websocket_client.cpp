#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/walker.h>
#include <openglad/platform/net_transport_websocket_client.h>
#include <openglad/platform/net_transport_websocket_server.h>

#include <gtest/gtest.h>

#include <ixwebsocket/IXGetFreePort.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include "../test_game_world_fixture.h"
#include "../test_teardown_ceiling.h"

namespace {

using namespace std::chrono_literals;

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
    og::sim::ITransport& transport,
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

bool poll_until_peer_count(og::sim::ITransport& transport,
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

template <typename Predicate>
std::optional<og::sim::ReceivedMessage> poll_until_matching_message(
    og::sim::ITransport& transport,
    Predicate&& predicate,
    std::chrono::milliseconds timeout = 5s)
{
    std::optional<og::sim::ReceivedMessage> matched_message;
    const bool ok = wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = transport.poll();
            for (auto& message : polled)
            {
                if (!predicate(message))
                    continue;

                matched_message = std::move(message);
                return true;
            }
            return false;
        },
        timeout);
    EXPECT_TRUE(ok);
    return matched_message;
}

template <typename SendAction, typename Predicate>
std::optional<og::sim::ReceivedMessage> send_until_matching_message(
    og::sim::ITransport& sender,
    SendAction&& send_action,
    og::sim::ITransport& receiver,
    Predicate&& predicate,
    std::chrono::milliseconds timeout = 5s)
{
    std::optional<og::sim::ReceivedMessage> matched_message;
    const bool ok = wait_until(
        [&] {
            (void)sender.poll();
            send_action();

            std::vector<og::sim::ReceivedMessage> polled = receiver.poll();
            for (auto& message : polled)
            {
                if (!predicate(message))
                    continue;

                matched_message = std::move(message);
                return true;
            }
            return false;
        },
        timeout);
    EXPECT_TRUE(ok);
    return matched_message;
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

// The picker's direct join site constructs this transport with the defaults
// (no per-site twin), so the re-dial cadence a blipping host costs a joiner is
// decided right here: IXWebSocket doubles the wait after each failed dial and
// clamps it at this value. The behavioural recovery test is withheld while the
// transport's stuck-reconnect defect is open; this pins the number it measured.
TEST(NetTransportWebSocketClient, direct_redial_wait_is_capped_at_one_second)
{
    EXPECT_EQ(1'000u,
              og::sim::WebSocketClientTransport::Options{}.max_reconnect_wait_ms)
        << "a host that comes back on the LAN must be re-dialled within a "
           "second, not after the backoff has run out to ten";
}

// Same site, same reason it is pinned here: the defaults are what the picker's
// direct join and the terminal client ship with.
TEST(NetTransportWebSocketClient, direct_handshake_timeout_is_capped_at_ten_seconds)
{
    EXPECT_EQ(10,
              og::sim::WebSocketClientTransport::Options{}.handshake_timeout_secs)
        << "a dial that nobody answers must be abandoned in ten seconds so the "
           "backoff can find a host that came back, not hold the io thread for "
           "ix's sixty-second default";
}

TEST(NetTransportWebSocketClient, direct_ping_interval_is_five_seconds)
{
    EXPECT_EQ(5,
              og::sim::WebSocketClientTransport::Options{}.ping_interval_secs)
        << "the direct link is kept honest by PING/PONG: with no interval ix's "
           "poll timeout is infinite and a half-open link is never noticed";
}

TEST(NetTransportWebSocketClient,
     validates_configuration_and_preserves_idle_state_on_noop_operations)
{
    EXPECT_THROW(
        {
            og::sim::WebSocketClientTransport client("");
        },
        std::invalid_argument);

    og::sim::WebSocketClientTransport::Options invalid_peer_options;
    invalid_peer_options.remote_peer_id = 0u;
    EXPECT_THROW(
        {
            og::sim::WebSocketClientTransport client(
                "ws://127.0.0.1:1", invalid_peer_options);
        },
        std::invalid_argument);

    og::sim::WebSocketClientTransport::Options options;
    options.remote_peer_id = 42u;
    options.min_reconnect_wait_ms = 250u;
    options.max_reconnect_wait_ms = 5u;
    auto client = std::make_unique<og::sim::WebSocketClientTransport>(
        "ws://127.0.0.1:1", options);

    const std::uint8_t payload = 0x5au;
    EXPECT_THROW(client->send(options.remote_peer_id, nullptr, 1u),
                 std::runtime_error);
    EXPECT_NO_THROW(client->send(99u, &payload, 1u));
    client->disconnect(99u);

    EXPECT_EQ(og::sim::TransportLinkState::Connecting, client->link_state());
    EXPECT_TRUE(client->connected_peers().empty());

    client->disconnect(options.remote_peer_id);
    EXPECT_EQ(og::sim::TransportLinkState::Failed, client->link_state());
    EXPECT_TRUE(client->poll().empty());
    client.reset();
}

TEST(NetTransportWebSocketClient,
     oversized_server_frame_disconnects_without_delivering_payload)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 73u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port), client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));
    ASSERT_EQ(og::sim::TransportLinkState::Connected, client.link_state());

    constexpr std::size_t kMaximumInboundFrameBytes = 128u * 1024u;
    const std::vector<std::uint8_t> oversized_payload(
        kMaximumInboundFrameBytes + 1u, 0xa5u);
    server.send(server.connected_peers().front(),
                oversized_payload.data(),
                oversized_payload.size());

    std::vector<og::sim::ReceivedMessage> received_messages;
    ASSERT_TRUE(wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = client.poll();
            received_messages.insert(
                received_messages.end(),
                std::make_move_iterator(polled.begin()),
                std::make_move_iterator(polled.end()));
            (void)server.poll();
            return client.link_state() == og::sim::TransportLinkState::Lost;
        },
        5s));

    EXPECT_TRUE(received_messages.empty());
    EXPECT_TRUE(client.connected_peers().empty());
    EXPECT_TRUE(poll_until_peer_count(server, 0u));
}

TEST(NetTransportWebSocketClient,
     poll_defers_peer_state_until_game_thread_and_roundtrips_binary_frames)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 42u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port),
        client_options);
    client.accept_connections();

    EXPECT_TRUE(client.connected_peers().empty());
    EXPECT_TRUE(client.poll().empty());

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));

    EXPECT_EQ((std::vector<og::sim::PeerId>{client_options.remote_peer_id}),
              client.connected_peers());

    const std::vector<og::sim::PeerId> server_peers = server.connected_peers();
    ASSERT_EQ(1u, server_peers.size());
    const og::sim::PeerId server_peer_id = server_peers.front();

    client.send_client_ready(
        client_options.remote_peer_id,
        std::make_shared<og::sim::ClientReadyMessage>(
            og::sim::ClientReadyMessage{.last_applied_tick = 17u}));

    const auto received_messages = poll_until_messages(server, 1u);
    ASSERT_EQ(1u, received_messages.size());
    EXPECT_EQ(server_peer_id, received_messages.front().peer_id);
    EXPECT_EQ(17u, decode_client_ready_tick(received_messages.front().data));

    server.send_keyframe_request(
        server_peer_id,
        std::make_shared<og::sim::KeyframeRequestMessage>(
            og::sim::KeyframeRequestMessage{.last_seen_tick = 33u}));

    const auto client_messages = poll_until_messages(client, 1u);
    ASSERT_EQ(1u, client_messages.size());
    EXPECT_EQ(client_options.remote_peer_id, client_messages.front().peer_id);
    EXPECT_EQ(33u, decode_keyframe_request_tick(client_messages.front().data));

    client.disconnect(client_options.remote_peer_id);
    ASSERT_TRUE(poll_until_peer_count(client, 0u));
    ASSERT_TRUE(poll_until_peer_count(server, 0u));
}

TEST(NetTransportWebSocketClient,
     preserves_message_order_under_concurrent_bidirectional_traffic)
{
    const int port = ix::getFreePort();
    constexpr std::uint32_t kMessageCount = 32u;

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 7u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port),
        client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));

    const og::sim::PeerId server_peer_id = server.connected_peers().front();

    std::thread client_sender([&] {
        for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
        {
            client.send_client_ready(
                client_options.remote_peer_id,
                std::make_shared<og::sim::ClientReadyMessage>(
                    og::sim::ClientReadyMessage{.last_applied_tick = sequence}));
        }
    });

    std::vector<og::sim::ReceivedMessage> server_messages;
    std::vector<og::sim::ReceivedMessage> client_messages;
    server_messages.reserve(kMessageCount);
    client_messages.reserve(kMessageCount);

    for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
    {
        server.send_keyframe_request(
            server_peer_id,
            std::make_shared<og::sim::KeyframeRequestMessage>(
                og::sim::KeyframeRequestMessage{.last_seen_tick = sequence}));

        std::vector<og::sim::ReceivedMessage> polled_server = server.poll();
        server_messages.insert(server_messages.end(),
                               std::make_move_iterator(polled_server.begin()),
                               std::make_move_iterator(polled_server.end()));

        std::vector<og::sim::ReceivedMessage> polled_client = client.poll();
        client_messages.insert(client_messages.end(),
                               std::make_move_iterator(polled_client.begin()),
                               std::make_move_iterator(polled_client.end()));
    }

    client_sender.join();

    ASSERT_TRUE(wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled_server = server.poll();
            server_messages.insert(server_messages.end(),
                                   std::make_move_iterator(polled_server.begin()),
                                   std::make_move_iterator(polled_server.end()));

            std::vector<og::sim::ReceivedMessage> polled_client = client.poll();
            client_messages.insert(client_messages.end(),
                                   std::make_move_iterator(polled_client.begin()),
                                   std::make_move_iterator(polled_client.end()));
            return server_messages.size() >= kMessageCount &&
                client_messages.size() >= kMessageCount;
        },
        5s));

    ASSERT_EQ(kMessageCount, server_messages.size());
    for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
    {
        EXPECT_EQ(server_peer_id,
                  server_messages[static_cast<std::size_t>(sequence)].peer_id);
        EXPECT_EQ(sequence,
                  decode_client_ready_tick(
                      server_messages[static_cast<std::size_t>(sequence)].data));
    }

    ASSERT_EQ(kMessageCount, client_messages.size());
    for (std::uint32_t sequence = 0; sequence < kMessageCount; ++sequence)
    {
        EXPECT_EQ(client_options.remote_peer_id,
                  client_messages[static_cast<std::size_t>(sequence)].peer_id);
        EXPECT_EQ(sequence,
                  decode_keyframe_request_tick(
                      client_messages[static_cast<std::size_t>(sequence)].data));
    }

    client.disconnect(client_options.remote_peer_id);
    ASSERT_TRUE(poll_until_peer_count(server, 0u));
}

TEST(NetTransportWebSocketClient,
     automatically_reconnects_after_server_disconnect_with_configured_backoff)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 9u;
    client_options.automatic_reconnection = true;
    client_options.min_reconnect_wait_ms = 1u;
    client_options.max_reconnect_wait_ms = 20u;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port),
        client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));

    const og::sim::PeerId first_server_peer_id = server.connected_peers().front();
    server.disconnect(first_server_peer_id);

    EXPECT_NO_THROW(
        client.send_client_ready(
            client_options.remote_peer_id,
            std::make_shared<og::sim::ClientReadyMessage>(
                og::sim::ClientReadyMessage{.last_applied_tick = 55u})));

    ASSERT_TRUE(wait_until(
        [&] {
            (void)client.poll();
            (void)server.poll();
            const std::vector<og::sim::PeerId> peers = server.connected_peers();
            return peers.size() == 1u && peers.front() != first_server_peer_id;
        },
        5s));

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    EXPECT_EQ((std::vector<og::sim::PeerId>{client_options.remote_peer_id}),
              client.connected_peers());

    // Drain any residual Connect/Disconnect transitions that the tight 1-20ms
    // backoff can produce on slow CI runners (e.g. coverage builds) before
    // exercising the post-reconnect send path.
    for (int i = 0; i < 10; ++i)
    {
        (void)client.poll();
        (void)server.poll();
        std::this_thread::sleep_for(5ms);
    }

    const auto server_message = send_until_matching_message(
        client,
        [&] {
            client.send_client_ready(
                client_options.remote_peer_id,
                std::make_shared<og::sim::ClientReadyMessage>(
                    og::sim::ClientReadyMessage{.last_applied_tick = 88u}));
        },
        server,
        [first_server_peer_id](const og::sim::ReceivedMessage& message) {
            return message.peer_id != first_server_peer_id &&
                decode_client_ready_tick(message.data) == 88u;
        },
        15s);
    ASSERT_TRUE(server_message.has_value());

    const auto client_message = send_until_matching_message(
        server,
        [&] {
            const std::vector<og::sim::PeerId> peers = server.connected_peers();
            if (peers.empty())
                return;

            server.send_keyframe_request(
                peers.front(),
                std::make_shared<og::sim::KeyframeRequestMessage>(
                    og::sim::KeyframeRequestMessage{.last_seen_tick = 77u}));
        },
        client,
        [remote_peer_id = client_options.remote_peer_id](
            const og::sim::ReceivedMessage& message) {
            return message.peer_id == remote_peer_id &&
                decode_keyframe_request_tick(message.data) == 77u;
        },
        15s);
    ASSERT_TRUE(client_message.has_value());

    client.disconnect(client_options.remote_peer_id);
    ASSERT_TRUE(poll_until_peer_count(server, 0u));
}

TEST(NetTransportWebSocketClient,
     game_client_resends_hello_after_websocket_auto_reconnect)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server_transport(port, server_options);
    server_transport.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = true;
    client_options.min_reconnect_wait_ms = 1u;
    client_options.max_reconnect_wait_ms = 20u;
    og::sim::WebSocketClientTransport client_transport(
        std::format("ws://127.0.0.1:{}", port),
        client_options);
    client_transport.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client_transport, 1u));

    TestGameWorld fixture;
    og::sim::GameServer server(fixture.world(), fixture.events, server_transport);
    og::sim::GameClient client(client_transport, client_options.remote_peer_id);

    ASSERT_TRUE(wait_until(
        [&] {
            server.poll_incoming_messages();
            return server_transport.connected_peers().size() == 1u;
        },
        5s));

    const og::sim::PeerId first_server_peer_id =
        server_transport.connected_peers().front();

    walker* const available_control =
        fixture.world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, available_control);
    available_control->set_team_num(
        static_cast<unsigned char>(fixture.world().my_team));
    available_control->set_real_team_num(255);
    available_control->set_dead(0);
    available_control->set_user(-1);
    available_control->set_act_type(ACT_RANDOM);
    available_control->setxy(32, 48);

    server.bind_player(first_server_peer_id, 0u, fixture.world().my_team);
    ASSERT_EQ(available_control, server.player_control(0u));

    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            server.step();
            client.poll_messages();
            return !og::sim::is_zero_session_token(client.session_token()) &&
                client.initial_setup().has_value() &&
                client.baseline().has_value();
        },
        5s));

    const og::sim::SessionToken session_token = client.session_token();
    ASSERT_FALSE(og::sim::is_zero_session_token(session_token));

    server_transport.disconnect(first_server_peer_id);

    ASSERT_TRUE(wait_until(
        [&] {
            server.poll_incoming_messages();
            const std::vector<og::sim::PeerId> peers =
                server_transport.connected_peers();
            return peers.size() == 1u &&
                peers.front() != first_server_peer_id &&
                server.disconnected_players().size() == 1u;
        },
        10s));

    ASSERT_EQ(1u, server.disconnected_players().size());
    EXPECT_EQ(session_token, server.disconnected_players().front().session_token);
    EXPECT_EQ(available_control, server.player_control(0u));

    bool saw_reconnect_hello = false;
    bool saw_reconnect_initial_setup = false;
    bool saw_reconnect_control_change = false;
    bool saw_reconnect_snapshot = false;
    const auto note_reconnect_messages =
        [&client,
         &session_token,
         available_control,
         &saw_reconnect_hello,
         &saw_reconnect_initial_setup,
         &saw_reconnect_control_change,
         &saw_reconnect_snapshot]() {
            for (const og::sim::TypedReceivedMessage& message :
                 client.last_polled_messages())
            {
                if (message.kind == og::sim::TypedReceivedMessageKind::Hello &&
                    message.hello != nullptr &&
                    message.hello->session_token == session_token)
                {
                    saw_reconnect_hello = true;
                }

                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::InitialSetup &&
                    message.initial_setup != nullptr &&
                    message.initial_setup->controlled_entity_ids[0] ==
                        available_control->entity_id())
                {
                    saw_reconnect_initial_setup = true;
                }

                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::ControlChange &&
                    message.control_change != nullptr &&
                    message.control_change->player_index == 0u &&
                    message.control_change->entity_id ==
                        available_control->entity_id())
                {
                    saw_reconnect_control_change = true;
                }

                if (message.kind == og::sim::TypedReceivedMessageKind::Snapshot &&
                    message.snapshot != nullptr)
                {
                    saw_reconnect_snapshot = true;
                }
            }
        };

    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            note_reconnect_messages();
            server.step();
            client.poll_messages();
            note_reconnect_messages();
            return server.disconnected_players().empty() &&
                saw_reconnect_hello &&
                saw_reconnect_initial_setup &&
                saw_reconnect_control_change &&
                saw_reconnect_snapshot;
        },
        10s));

    EXPECT_TRUE(server.disconnected_players().empty());
    EXPECT_EQ(session_token, client.session_token());
    EXPECT_EQ(available_control, server.player_control(0u));
    EXPECT_EQ(0, static_cast<int>(available_control->user()));
    EXPECT_EQ(ACT_CONTROL, available_control->act_type());

    client_transport.disconnect(client_options.remote_peer_id);
    ASSERT_TRUE(wait_until(
        [&] {
            server.poll_incoming_messages();
            return server_transport.connected_peers().empty();
        },
        5s));
}

TEST(NetTransportWebSocketClient,
     link_state_reports_failed_when_server_is_unreachable)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port),
        client_options);

    EXPECT_EQ(og::sim::TransportLinkState::Connecting, client.link_state());
    client.accept_connections();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)client.poll();
            return client.link_state() ==
                og::sim::TransportLinkState::Failed;
        },
        5s)) << "connection refused should surface as Failed, never Lost";
    EXPECT_TRUE(client.connected_peers().empty());
}

TEST(NetTransportWebSocketClient,
     link_state_reports_lost_after_server_drops_connection)
{
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    auto server = std::make_unique<og::sim::WebSocketServerTransport>(
        port, server_options);
    server->accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port),
        client_options);
    client.accept_connections();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)client.poll();
            return client.link_state() ==
                og::sim::TransportLinkState::Connected;
        },
        5s));

    server.reset();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)client.poll();
            return client.link_state() == og::sim::TransportLinkState::Lost;
        },
        5s)) << "a drop after connecting should surface as Lost, not Failed";
    EXPECT_TRUE(client.connected_peers().empty());
}

TEST(NetTransportWebSocketClient,
     disconnect_returns_while_the_auto_reconnect_loop_is_live)
{
    // ix::WebSocket::stop() closes the socket and only afterwards raises its
    // own stop flag, so with automatic reconnection live the io thread can
    // re-dial inside that gap: the fresh socket comes up OPEN and parks in an
    // unbounded poll(), and the join inside stop() then never returns. Tear a
    // reconnecting transport down right after the server dropped it (the
    // widest re-dial window) and require disconnect() to come back.
    //
    // The same re-dial is what puts a half-finished connection on the server,
    // so the server is torn down under a ceiling of its own rather than on
    // this thread — a wedge on either leg has to name itself.
    //
    // Gated by a cycle COUNT, not a clock.
    constexpr int kCycles = 200;
    constexpr auto kTeardownCeiling = 30s;

    for (int cycle = 0; cycle < kCycles; ++cycle)
    {
        og::sim::WebSocketServerTransport::Options server_options;
        server_options.host = "127.0.0.1";
        og::test::ListeningWebSocketServer listening =
            og::test::listen_websocket_server_on_available_port(server_options);
        const int port = listening.port;
        auto server = std::move(listening.transport);

        og::sim::WebSocketClientTransport::Options client_options;
        client_options.remote_peer_id = 9u;
        client_options.automatic_reconnection = true;
        client_options.min_reconnect_wait_ms = 1u;
        client_options.max_reconnect_wait_ms = 20u;
        auto client = std::make_unique<og::sim::WebSocketClientTransport>(
            std::format("ws://127.0.0.1:{}", port),
            client_options);
        client->accept_connections();

        ASSERT_TRUE(poll_until_peer_count(*client, 1u)) << "cycle " << cycle;
        ASSERT_TRUE(poll_until_peer_count(*server, 1u)) << "cycle " << cycle;

        // Drop the link from the far end: the client's io thread is now inside
        // its reconnection loop, which is what races the teardown below.
        server->disconnect(server->connected_peers().front());

        const bool client_torn_down = og::test::finishes_within(
            kTeardownCeiling,
            [peer_id = client_options.remote_peer_id,
             owned = std::move(client)]() mutable {
                owned->disconnect(peer_id);
            });
        if (!client_torn_down)
        {
            // Leave the far end of the wedged socket standing too.
            (void)server.release();
            FAIL() << "client transport teardown wedged on cycle " << cycle
                   << ": ix re-dialled between close() and _stop, and stop()'s "
                      "join never returned";
        }

        const bool server_torn_down = og::test::finishes_within(
            kTeardownCeiling,
            [owned = std::move(server)]() mutable { owned.reset(); });
        if (!server_torn_down)
        {
            FAIL() << "server transport teardown wedged on cycle " << cycle
                   << ": the reconnecting client left a connection parked in "
                      "ix's poll, so the gc join never returned";
        }
    }
}


// ---------------------------------------------------------------------------
// Liveness bounds on the DIRECT link.
//
// Both production users of this transport (the picker's direct-join button,
// src/platform/sdl/picker_lobby_network_client.cpp, and the terminal client,
// src/platform/curses/curses_network.cpp) construct it with the defaults, so
// whatever bounds the defaults carry ARE the shipped joiner behaviour.

TEST(NetTransportWebSocketClient,
     a_black_holed_dial_is_abandoned_inside_the_handshake_timeout)
{
#ifdef _WIN32
    GTEST_SKIP() << "the black-hole listener below is POSIX-only";
#else
    // ix's acceptor accepts a connection and then, when the server is already
    // stopping, returns WITHOUT closing the descriptor it just accepted
    // (IXSocketServer.cpp:415, `if (_stop) return;`). A joiner that re-dials
    // while the host tears its lobby transport down — the common case, since
    // the joiner's link dies at that same instant — is left with a connection
    // that is ESTABLISHED and unserviced: no RST, no data, nobody reading its
    // upgrade request. ix's io thread then parks in the HTTP status-line read
    // for the whole handshake timeout and issues no further dials while it
    // waits, so the host can come back and never be found.
    //
    // Reproduce that state exactly rather than racing it: accept the dial,
    // hold the descriptor, answer nothing.
    const int port = ix::getFreePort();

    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(listen_fd, 0);
    const int enable = 1;
    ASSERT_EQ(0,
              ::setsockopt(
                  listen_fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = ::htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    ASSERT_EQ(0,
              ::bind(listen_fd,
                     reinterpret_cast<const sockaddr*>(&address),
                     sizeof(address)));
    ASSERT_EQ(0, ::listen(listen_fd, 4));

    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port));
    client.accept_connections();

    // poll() rather than a blocking accept(): a transport that never dials has
    // to name itself instead of hanging the whole binary.
    pollfd waiting_listener{};
    waiting_listener.fd = listen_fd;
    waiting_listener.events = POLLIN;
    ASSERT_EQ(1, ::poll(&waiting_listener, 1, 10'000))
        << "the transport never dialled the black-hole listener";

    const int held_fd = ::accept(listen_fd, nullptr, nullptr);
    ASSERT_GE(held_fd, 0);
    // Only the LISTENING descriptor is closed. The accepted one stays open for
    // the rest of the test, which is what keeps the client's connection
    // ESTABLISHED with its upgrade request unread — the leaked-fd state
    // observed in /proc on the real host.
    ASSERT_EQ(0, ::close(listen_fd));

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    // Ceiling, derived from the options this transport ships with:
    //   handshake_timeout_secs (10 s) — the bound this test is about, the
    //     longest the black-holed dial may occupy the io thread
    // + max_reconnect_wait_ms (1 s)  — the clamp the next dial waits out
    // + 2 s of margin for a loaded box.
    // ix's own untouched default is 60 s, so an unbounded client is still
    // parked in the first dial when this expires.
    constexpr auto kReturnCeiling = 13s;
    const bool returned = wait_until(
        [&] {
            (void)client.poll();
            (void)server.poll();
            return client.connected_peers().size() == 1u;
        },
        kReturnCeiling);
    EXPECT_TRUE(returned)
        << "the joiner never gave up on a dial the host answered with silence: "
           "with no handshake bound ix waits its 60 s default before it looks "
           "for the host again";

    client.disconnect(1u);
    ::close(held_fd);
#endif
}

TEST(NetTransportWebSocketClient,
     a_failed_send_retires_the_link_before_the_next_send_is_attempted)
{
    // A send runs on the GAME thread, and ix's sendOnSocket closes the socket
    // and sets CLOSED on that thread when the write fails
    // (IXWebSocketTransport.cpp:1069-1090). If the io thread was at the top of
    // run() having just sampled isConnected() as true, it reads that Closed and
    // returns FOR GOOD with automatic reconnection still armed — no further
    // callback ever fires, so the queued Disconnect that poll() used to rely on
    // is the last word the transport ever hears, and until poll() runs the
    // game thread still believes the link is up.
    //
    // Force the failing send deterministically instead of racing it: take the
    // host away, wait for the close to reach the queue WITHOUT polling (a
    // queued transition empties connected_peers() on its own), then send.
    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    auto server = std::make_unique<og::sim::WebSocketServerTransport>(
        port, server_options);
    server->accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 9u;
    client_options.automatic_reconnection = true;
    client_options.min_reconnect_wait_ms = 1u;
    client_options.max_reconnect_wait_ms = 20u;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port), client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(*server, 1u));

    server.reset();

    // No poll() in this wait on purpose: connected_peers() reports empty as
    // soon as a transition is QUEUED, while the game-thread `connected` flag
    // still says Connected because only poll() moves it.
    ASSERT_TRUE(wait_until(
        [&] { return client.connected_peers().empty(); }, 10s))
        << "the client never noticed the host going away";
    ASSERT_EQ(og::sim::TransportLinkState::Connected, client.link_state())
        << "the game thread must still believe the link is up when the failing "
           "send below runs — that is the state the defect lived in";

    // ix reports failure for any send on a socket that is not OPEN
    // (IXWebSocket.cpp:536-540), so this send fails and takes the branch.
    client.send_client_ready(
        client_options.remote_peer_id,
        std::make_shared<og::sim::ClientReadyMessage>(
            og::sim::ClientReadyMessage{.last_applied_tick = 11u}));

    EXPECT_EQ(og::sim::TransportLinkState::Lost, client.link_state())
        << "a send that failed has already closed the socket on this thread; "
           "the link must be marked down here and now, not on some later "
           "poll() that a dead io thread will never feed";
    EXPECT_TRUE(client.connected_peers().empty());

    // The second send is the storm test. With the link marked down
    // synchronously it returns at send()'s `connected` gate, so it cannot tear
    // the freshly created socket down and start another dial; without that it
    // would reach ix again, fail again, and cancel the in-flight dial every
    // tick for as long as the game keeps sending.
    client.send_client_ready(
        client_options.remote_peer_id,
        std::make_shared<og::sim::ClientReadyMessage>(
            og::sim::ClientReadyMessage{.last_applied_tick = 12u}));
    EXPECT_EQ(og::sim::TransportLinkState::Lost, client.link_state());
    EXPECT_TRUE(client.connected_peers().empty());

    // And the retired socket must have been replaced by one that still dials:
    // a host returning on the same port is found again.
    og::sim::WebSocketServerTransport returning_server(port, server_options);
    returning_server.accept_connections();

    EXPECT_TRUE(wait_until(
        [&] {
            (void)client.poll();
            (void)returning_server.poll();
            return client.connected_peers().size() == 1u &&
                returning_server.connected_peers().size() == 1u;
        },
        15s))
        << "the transport stopped dialling after the failed send";

    client.disconnect(client_options.remote_peer_id);
}

TEST(NetTransportWebSocketClient,
     a_send_that_fails_across_a_close_still_reconnects)
{
    // The scenario half of the test above. The race it hunts — the game
    // thread's failed send retiring ix's io thread while the far end is still
    // there — cannot be forced, so this is gated by a CYCLE COUNT: each cycle
    // drops the link from the far end and keeps sending across the close for a
    // fixed window, which is the shape the recon measured at 3 hits in 40
    // cycles (a single post-drop send hits about 1 in 300). kCycles below is
    // sized to og_unit_sim's time budget rather than to certainty: on an
    // unfixed tree a run is red with probability ~1 - 0.925^kCycles, and the
    // deterministic statement of the same defect is the test above.
    //
    // The oracle is "the server eventually holds a peer it has not retired" —
    // NOT "exactly one peer, and it is new": under a 300 ms send window the
    // client legitimately reconnects more than once per cycle.
    constexpr int kCycles = 24;
    constexpr auto kSendWindow = 300ms;
    constexpr auto kReturnCeiling = 10s;

    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 9u;
    client_options.automatic_reconnection = true;
    client_options.min_reconnect_wait_ms = 1u;
    client_options.max_reconnect_wait_ms = 20u;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port), client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));

    // The server hands out peer ids in order, so "not retired yet" is "above
    // every id this test has already dropped".
    og::sim::PeerId retired_high_water = 0u;

    for (int cycle = 0; cycle < kCycles; ++cycle)
    {
        for (const og::sim::PeerId peer : server.connected_peers())
        {
            retired_high_water = std::max(retired_high_water, peer);
            server.disconnect(peer);
        }
        ASSERT_NE(0u, retired_high_water) << "cycle " << cycle;

        const auto send_until = std::chrono::steady_clock::now() + kSendWindow;
        while (std::chrono::steady_clock::now() < send_until)
        {
            client.send_client_ready(
                client_options.remote_peer_id,
                std::make_shared<og::sim::ClientReadyMessage>(
                    og::sim::ClientReadyMessage{.last_applied_tick = 55u}));
            (void)server.poll();
        }

        ASSERT_TRUE(wait_until(
            [&] {
                (void)client.poll();
                (void)server.poll();
                const std::vector<og::sim::PeerId> peers =
                    server.connected_peers();
                return std::any_of(
                    peers.begin(),
                    peers.end(),
                    [retired_high_water](og::sim::PeerId peer) {
                        return peer > retired_high_water;
                    });
            },
            kReturnCeiling))
            << "cycle " << cycle
            << ": the client never came back after a send that failed across "
               "the close — its io thread left the run loop for good and the "
               "transport went on reporting the dead peer as connected";
    }

    client.disconnect(client_options.remote_peer_id);
}

TEST(NetTransportWebSocketClient, a_healthy_link_survives_a_ping_interval)
{
    // The direct client sends a heartbeat every ping_interval_secs and closes
    // the link on the next one if no pong came back (kPingTimeoutMessage), so
    // a server that does not answer pings would turn every quiet lobby into a
    // reconnect blip. Our server transport is an ix::WebSocketServer, which
    // answers by default — this is the test that says so.
    //
    // Held just past the first pong-timeout decision (the heartbeat ix sends
    // at open, then the check one interval later), not for a clock's worth of
    // idling.
    constexpr auto kHold = 6'500ms;

    const int port = ix::getFreePort();

    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", port));
    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(client, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));
    const og::sim::PeerId server_peer_id = server.connected_peers().front();

    const auto hold_until = std::chrono::steady_clock::now() + kHold;
    while (std::chrono::steady_clock::now() < hold_until)
    {
        (void)client.poll();
        (void)server.poll();
        ASSERT_EQ(og::sim::TransportLinkState::Connected, client.link_state())
            << "the idle link was closed while the server was answering pings";
        std::this_thread::sleep_for(25ms);
    }

    ASSERT_EQ((std::vector<og::sim::PeerId>{server_peer_id}),
              server.connected_peers())
        << "the client re-dialled during an idle link that never broke";

    const auto delivered = send_until_matching_message(
        client,
        [&] {
            client.send_client_ready(
                1u,
                std::make_shared<og::sim::ClientReadyMessage>(
                    og::sim::ClientReadyMessage{.last_applied_tick = 31u}));
        },
        server,
        [server_peer_id](const og::sim::ReceivedMessage& message) {
            return message.peer_id == server_peer_id &&
                decode_client_ready_tick(message.data) == 31u;
        });
    EXPECT_TRUE(delivered.has_value());

    client.disconnect(1u);
}

// Mirrors the receive-queue caps in
// src/platform/sdl/net_transport_websocket_client.cpp (file-local).
constexpr std::size_t kClientMaxQueuedMessages = 1024u;
constexpr std::size_t kClientMaxInboundFrameBytes = 128u * 1024u;

struct DirectLink
{
    int port = ix::getFreePort();
    og::sim::WebSocketServerTransport server;
    og::sim::WebSocketClientTransport client;

    DirectLink()
        : server(port, server_options()),
          client(std::format("ws://127.0.0.1:{}", port), client_options())
    {
    }

    static og::sim::WebSocketServerTransport::Options server_options()
    {
        og::sim::WebSocketServerTransport::Options options;
        options.host = "127.0.0.1";
        return options;
    }

    static og::sim::WebSocketClientTransport::Options client_options()
    {
        og::sim::WebSocketClientTransport::Options options;
        options.remote_peer_id = 73u;
        options.automatic_reconnection = false;
        return options;
    }
};

// Rule (net_transport_websocket_client.cpp accept_connections): calling
// accept_connections on a client that already started is a no-op: it neither
// re-dials (the server keeps exactly its one peer) nor drops frames already
// queued for the game thread.
TEST(NetTransportWebSocketClient,
     accept_connections_on_a_started_client_neither_redials_nor_drops_frames)
{
    DirectLink link;
    link.server.accept_connections();
    link.client.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(link.client, 1u));
    ASSERT_TRUE(poll_until_peer_count(link.server, 1u));
    const og::sim::PeerId server_peer = link.server.connected_peers().front();

    const auto send_tick = [&](std::uint32_t tick) {
        link.server.send_keyframe_request(
            server_peer,
            std::make_shared<og::sim::KeyframeRequestMessage>(
                og::sim::KeyframeRequestMessage{.last_seen_tick = tick}));
    };
    // One frame in flight to (or already in) the client's queue, the repeated
    // accept, then one frame on the original connection after it. Both must
    // arrive: a re-dial would clear the queue and orphan the old connection.
    send_tick(41u);
    link.client.accept_connections();
    send_tick(42u);

    const auto delivered = poll_until_messages(link.client, 2u);
    ASSERT_EQ(2u, delivered.size())
        << "frames on the original connection must survive a repeated "
           "accept_connections";
    EXPECT_EQ(41u, decode_keyframe_request_tick(delivered[0].data));
    EXPECT_EQ(42u, decode_keyframe_request_tick(delivered[1].data));
    EXPECT_EQ(og::sim::TransportLinkState::Connected, link.client.link_state());
    (void)link.server.poll();
    EXPECT_EQ((std::vector<og::sim::PeerId>{server_peer}),
              link.server.connected_peers())
        << "a started client must not dial a second connection";
}

// Rule (net_transport_websocket_client.cpp handle_message/enqueue): a server
// flooding frames faster than the game thread polls is capped at 1024 queued
// frames; the frame past the cap closes the link 1008 and the game sees the
// link Lost after the 1024 queued frames are delivered in order.
TEST(NetTransportWebSocketClient,
     a_frame_flood_past_the_queue_count_cap_closes_the_link_as_lost)
{
    DirectLink link;
    link.server.accept_connections();
    link.client.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(link.client, 1u));
    ASSERT_TRUE(poll_until_peer_count(link.server, 1u));
    const og::sim::PeerId server_peer = link.server.connected_peers().front();

    for (std::uint32_t tick = 0; tick <= kClientMaxQueuedMessages; ++tick)
    {
        const std::vector<std::uint8_t> frame =
            og::sim::serialize_keyframe_request_message(
                og::sim::KeyframeRequestMessage{.last_seen_tick = tick});
        link.server.send(server_peer, frame.data(), frame.size());
    }
    // The client's close reaches the server; the client is not polled yet.
    ASSERT_TRUE(poll_until_peer_count(link.server, 0u))
        << "the flooded client must close its link";

    const std::vector<og::sim::ReceivedMessage> delivered = link.client.poll();
    ASSERT_EQ(kClientMaxQueuedMessages, delivered.size());
    for (std::size_t index = 0; index < delivered.size(); ++index)
    {
        ASSERT_EQ(index, decode_keyframe_request_tick(delivered[index].data))
            << "queued frames keep their order";
    }
    EXPECT_EQ(og::sim::TransportLinkState::Lost, link.client.link_state())
        << "the game must see the flood-closed link as lost";
    EXPECT_TRUE(link.client.connected_peers().empty());
}

// Rule (net_transport_websocket_client.cpp enqueue): the 16 MiB queued-byte
// budget closes the link well under the frame-count cap: 128 maximum-size
// frames (exactly 16 MiB) are held, the 129th closes it 1008 and the game
// sees Lost.
TEST(NetTransportWebSocketClient,
     a_byte_flood_past_16_mib_closes_the_link_as_lost)
{
    DirectLink link;
    link.server.accept_connections();
    link.client.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(link.client, 1u));
    ASSERT_TRUE(poll_until_peer_count(link.server, 1u));
    const og::sim::PeerId server_peer = link.server.connected_peers().front();

    constexpr std::size_t kFramesInBudget = 128u;
    const std::vector<std::uint8_t> max_frame(kClientMaxInboundFrameBytes, 0x3cu);
    for (std::size_t frame = 0; frame <= kFramesInBudget; ++frame)
        link.server.send(server_peer, max_frame.data(), max_frame.size());
    ASSERT_TRUE(poll_until_peer_count(link.server, 0u, 20s))
        << "the flooded client must close its link";

    const std::vector<og::sim::ReceivedMessage> delivered = link.client.poll();
    EXPECT_EQ(kFramesInBudget, delivered.size())
        << "exactly the frames within the 16 MiB budget are delivered";
    EXPECT_EQ(og::sim::TransportLinkState::Lost, link.client.link_state());
}

// A keyframe of tick `tick` too large for one message: 90 guys, each named
// with 1000 characters drawn from `seed` (about 90 KB compressed).
og::sim::WorldSnapshot keyframe_too_large_for_one_message(
    std::uint32_t tick = 31u, std::uint32_t seed = 0x2545f491u)
{
    og::sim::WorldSnapshot snapshot;
    snapshot.tick_count = tick;
    std::uint32_t state = seed;
    for (std::int32_t guy_id = 0; guy_id < 90; ++guy_id)
    {
        og::sim::GuySnapshot guy;
        guy.guy_id = guy_id;
        guy.name.resize(1000);
        for (char& character : guy.name)
        {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            character = static_cast<char>(state >> 24);
        }
        snapshot.guy_snapshots.push_back(std::move(guy));
    }
    return snapshot;
}

// Rule (net_transport_websocket_client.cpp poll): the server keeps its peer id
// across the client's links, so the client counts them. The game client holds
// the first part of a keyframe when the server drops the link; the client
// re-dials on its own. On the new link the server first sends the rest of
// another keyframe, which would fit the held sequence (same type, same count,
// the next index): it continues nothing and is lost, so the game client keeps
// its connection, has no baseline and holds nothing. The keyframe the server
// then sends reaches the game client whole. The game client does not poll
// while the link drops and comes back, so the drop, the new link and the
// first frames on it are read together.
// Break: the Connect arm not counting the link (the other keyframe's rest
// continues the held first part, the joined bytes do not read: Malformed, and
// the game client drops the connection).
TEST(NetTransportWebSocketClient,
     parts_cut_off_by_a_dropped_link_are_dropped_after_the_client_redials)
{
    const int port = ix::getFreePort();
    og::sim::WebSocketServerTransport::Options server_options;
    server_options.host = "127.0.0.1";
    og::sim::WebSocketServerTransport server(port, server_options);
    server.accept_connections();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 9u;
    client_options.automatic_reconnection = true;
    client_options.min_reconnect_wait_ms = 1u;
    client_options.max_reconnect_wait_ms = 20u;
    og::sim::WebSocketClientTransport transport(
        std::format("ws://127.0.0.1:{}", port), client_options);
    transport.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(transport, 1u));
    ASSERT_TRUE(poll_until_peer_count(server, 1u));
    og::sim::GameClient client(transport, client_options.remote_peer_id);

    const og::sim::WorldSnapshot keyframe = keyframe_too_large_for_one_message();
    const og::sim::MessageFrames parts = og::sim::snapshot_message_frames(keyframe);
    ASSERT_GE(parts.size(), 2u);
    const og::sim::MessageFrames other = og::sim::snapshot_message_frames(
        keyframe_too_large_for_one_message(47u, 0x9e3779b9u));
    ASSERT_EQ(parts.size(), other.size())
        << "the other keyframe's rest fits the held sequence";
    const og::sim::PeerId first_peer = server.connected_peers().front();
    server.send(first_peer, parts[0].data(), parts[0].size());
    ASSERT_TRUE(wait_until([&] {
        client.poll_messages();
        return transport.peers_in_mid_message() == 1u;
    })) << "the first part is held";

    server.disconnect(first_peer);
    og::sim::PeerId second_peer = 0;
    ASSERT_TRUE(wait_until(
        [&] {
            (void)server.poll();
            const std::vector<og::sim::PeerId> peers = server.connected_peers();
            if (peers.size() != 1u || peers.front() == first_peer)
                return false;
            second_peer = peers.front();
            return true;
        },
        10s))
        << "the client re-dials the server on its own";
    for (std::size_t index = 1; index < other.size(); ++index)
        server.send(second_peer, other[index].data(), other[index].size());
    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            return transport.peers_in_mid_message() == 0u;
        },
        10s))
        << "the first part held from the old link is dropped";
    ASSERT_EQ((std::vector<og::sim::PeerId>{client_options.remote_peer_id}),
              transport.connected_peers())
        << "the other keyframe's rest is lost, not an offence";
    EXPECT_FALSE(client.baseline().has_value())
        << "the other keyframe's rest makes no keyframe";

    server.send_snapshot(second_peer, std::make_shared<og::sim::WorldSnapshot>(keyframe));

    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            return client.baseline().has_value();
        },
        10s))
        << "the keyframe on the new link arrives whole";
    EXPECT_EQ(keyframe.tick_count, client.baseline()->tick_count);
    ASSERT_EQ(keyframe.guy_snapshots.size(), client.baseline()->guy_snapshots.size());
    EXPECT_EQ(keyframe.guy_snapshots.back().name,
              client.baseline()->guy_snapshots.back().name);
    EXPECT_EQ(0u, transport.peers_in_mid_message());
    EXPECT_EQ((std::vector<og::sim::PeerId>{client_options.remote_peer_id}),
              transport.connected_peers());

    transport.disconnect(client_options.remote_peer_id);
    ASSERT_TRUE(poll_until_peer_count(server, 0u));
}

} // namespace
