#include <openglad/gameplay/game_client.h>
#include <openglad/platform/net_transport_relay_ws.h>

#include <gtest/gtest.h>

#include <ixwebsocket/IXGetFreePort.h>
#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXWebSocketServer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <format>
#include <string_view>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../test_game_world_fixture.h"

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

class FakeRelayServer
{
public:
    explicit FakeRelayServer(int port)
        : server_(port, "127.0.0.1", 5, 16)
    {
        sender_ = std::thread([this] { sender_loop(); });
        server_.setOnClientMessageCallback(
            [this](std::shared_ptr<ix::ConnectionState> connection_state,
                   ix::WebSocket& websocket,
                   const ix::WebSocketMessagePtr& message) {
                handle_client_message(
                    std::move(connection_state), websocket, message);
            });

        if (!server_.listenAndStart())
            throw std::runtime_error("failed to start fake relay server");
    }

    ~FakeRelayServer()
    {
        server_.stop();
        {
            std::lock_guard<std::mutex> lock(outbound_mutex_);
            stopping_ = true;
        }
        outbound_cv_.notify_all();
        sender_.join();
    }

    void drop_next_forwarded_frame(og::sim::PeerId from_peer_id,
                                   std::optional<og::sim::PeerId> target_peer_id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        drop_next_forwarded_frame_ = DropRule{
            .from_peer_id = from_peer_id,
            .target_peer_id = target_peer_id,
        };
    }

    // The next socket to open takes `peer_id` over from the socket that holds
    // it, the way the real relay lets the owner's new socket replace the old
    // one (relay/src/game-room.ts, "Superseded by owner reconnect"): the old
    // socket is forgotten and closed, the new one is told it joined as that
    // peer, and nobody else is told anything (no peer_left, no peer_joined).
    void supersede_on_next_open(og::sim::PeerId peer_id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        supersede_on_next_open_ = peer_id;
    }

    bool send_control_message(og::sim::PeerId target_peer_id,
                              const std::string& text)
    {
        const std::shared_ptr<ix::WebSocket> socket =
            socket_for_peer(target_peer_id);
        if (!socket)
            return false;
        enqueue(socket, text, false);
        return true;
    }

    bool send_binary_message(og::sim::PeerId target_peer_id,
                             std::span<const std::uint8_t> bytes)
    {
        const std::shared_ptr<ix::WebSocket> socket =
            socket_for_peer(target_peer_id);
        if (!socket)
            return false;

        enqueue(socket, std::string(bytes.begin(), bytes.end()), true);
        return true;
    }

    struct ClosedPeer {
        og::sim::PeerId peer_id = 0;
        std::uint16_t code = 0;
        std::string reason;
    };

    // Peers whose socket closed, in close order, with the close frame's code
    // and reason (what the relay would see from a client closing on it).
    std::vector<ClosedPeer> closed_peers() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_peers_;
    }

private:
    struct PeerState {
        og::sim::PeerId peer_id = 0;
        std::weak_ptr<ix::WebSocket> socket;
    };

    void record_close(const std::string& connection_id,
                      const ix::WebSocketMessage& message)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto peer_it = peers_.find(connection_id);
        if (peer_it == peers_.end())
            return;
        closed_peers_.push_back(ClosedPeer{
            .peer_id = peer_it->second.peer_id,
            .code = message.closeInfo.code,
            .reason = message.closeInfo.reason,
        });
    }

    struct DropRule {
        og::sim::PeerId from_peer_id = 0;
        std::optional<og::sim::PeerId> target_peer_id;
    };

    static constexpr std::uint8_t kSendToPeerTag = 1u;
    static constexpr std::uint8_t kReceiveFromPeerTag = 2u;
    static constexpr std::uint8_t kBroadcastTag = 3u;

    void handle_client_message(
        const std::shared_ptr<ix::ConnectionState>& connection_state,
        ix::WebSocket& websocket,
        const ix::WebSocketMessagePtr& message)
    {
        if (!connection_state || !message)
            return;

        switch (message->type)
        {
        case ix::WebSocketMessageType::Open:
            handle_open(connection_state->getId(), websocket);
            break;

        case ix::WebSocketMessageType::Message:
            if (message->binary)
                handle_binary(connection_state->getId(), message->str);
            break;

        case ix::WebSocketMessageType::Close:
        case ix::WebSocketMessageType::Error:
            record_close(connection_state->getId(), *message);
            handle_close(connection_state->getId());
            break;

        default:
            break;
        }
    }

    // A membership change and its fan-out are ONE step, the way the real
    // relay sends them: relay/src/game-room.ts builds a joiner's peer_list
    // from the room's peers at SEND time, so the list a peer receives always
    // includes anyone whose peer_joined it could already have been sent.
    // ixwebsocket runs every connection on its own thread, so without this
    // lock two back-to-back opens interleave: X snapshots {1,X} and unlocks,
    // Y inserts and sends peer_joined(Y) to X, and only then does X's thread
    // send X its stale peer_list [1,X] — which the client applies as a
    // REPLACEMENT of its peer set (net_transport_relay_ws.cpp's peer_list
    // handler), so X sits at {1} for good. The same holds for a close's
    // peer_left / host_changed fan-out against a concurrent open.
    //
    // The fan-out is ENQUEUED under membership_mutex_, never sent under it:
    // every outbound frame goes through the one sender thread (sender_loop),
    // in enqueue order, so a membership step's frames stay contiguous
    // without any of our mutexes being held while ixwebsocket's are taken.
    // ixwebsocket invokes this callback with its own transport lock held
    // (ThreadSanitizer on PR #345: M2 => membership_mutex_), and a send
    // takes that same family of locks (membership_mutex_ => M1 => M2), so
    // sending under membership_mutex_ was a lock-order inversion.
    //
    // Lock order: membership_mutex_ before mutex_ before outbound_mutex_;
    // the sender thread holds none of them while it calls into ixwebsocket.
    void handle_open(const std::string& connection_id, ix::WebSocket& websocket)
    {
        const std::lock_guard<std::mutex> membership(membership_mutex_);
        const std::shared_ptr<ix::WebSocket> socket = resolve_socket(websocket);
        if (!socket)
            return;

        og::sim::PeerId peer_id = 0;
        og::sim::PeerId host_peer_id = 0;
        std::vector<og::sim::PeerId> peer_ids;
        std::vector<std::shared_ptr<ix::WebSocket>> peer_joined_targets;
        std::shared_ptr<ix::WebSocket> superseded_socket;
        bool superseding = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (supersede_on_next_open_.has_value())
            {
                superseding = true;
                peer_id = *supersede_on_next_open_;
                supersede_on_next_open_.reset();
                const auto old_it = std::find_if(
                    peers_.begin(), peers_.end(), [peer_id](const auto& entry) {
                        return entry.second.peer_id == peer_id;
                    });
                if (old_it != peers_.end())
                {
                    superseded_socket = old_it->second.socket.lock();
                    peers_.erase(old_it);
                }
            }
            else
            {
                peer_id = next_peer_id_++;
            }
            peers_.emplace(connection_id,
                           PeerState{
                               .peer_id = peer_id,
                               .socket = socket,
                           });
            if (!host_peer_id_.has_value())
                host_peer_id_ = peer_id;
            host_peer_id = *host_peer_id_;

            peer_ids.reserve(peers_.size());
            for (const auto& [other_connection_id, other_peer] : peers_)
            {
                peer_ids.push_back(other_peer.peer_id);
                if (other_connection_id == connection_id)
                    continue;

                if (const std::shared_ptr<ix::WebSocket> other_socket =
                        other_peer.socket.lock())
                {
                    peer_joined_targets.push_back(other_socket);
                }
            }
        }

        std::sort(peer_ids.begin(), peer_ids.end());
        send_text(socket, make_joined_text(peer_id, host_peer_id));
        send_text(socket, make_peer_list_text(peer_ids, host_peer_id));
        if (superseding)
        {
            enqueue_close(superseded_socket, 1012, "Superseded by owner reconnect");
            return;
        }

        const std::string peer_joined_text =
            make_peer_joined_text(peer_id, host_peer_id);
        for (const auto& other_socket : peer_joined_targets)
        {
            send_text(other_socket, peer_joined_text);
        }
    }

    void handle_binary(const std::string& connection_id, const std::string& payload)
    {
        og::sim::PeerId source_peer_id = 0;
        const std::span<const std::uint8_t> bytes(
            reinterpret_cast<const std::uint8_t*>(payload.data()),
            payload.size());
        if (bytes.empty())
            return;

        if (bytes[0] == kBroadcastTag)
        {
            std::vector<std::shared_ptr<ix::WebSocket>> target_sockets;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto peer_it = peers_.find(connection_id);
                if (peer_it == peers_.end())
                    return;
                source_peer_id = peer_it->second.peer_id;

                target_sockets.reserve(peers_.size());
                for (const auto& [other_connection_id, other_peer] : peers_)
                {
                    if (other_connection_id == connection_id)
                        continue;
                    if (const std::shared_ptr<ix::WebSocket> socket =
                            other_peer.socket.lock())
                    {
                        target_sockets.push_back(socket);
                    }
                }
            }

            if (should_drop_binary(source_peer_id, std::nullopt))
                return;

            std::string outbound;
            outbound.reserve(payload.size() + 4u);
            outbound.push_back(static_cast<char>(kReceiveFromPeerTag));
            append_peer_id(outbound, source_peer_id);
            outbound.append(payload.begin() + 1, payload.end());
            for (const auto& socket : target_sockets)
                enqueue(socket, outbound, true);
            return;
        }

        if (bytes.size() < 5u || bytes[0] != kSendToPeerTag)
            return;

        std::shared_ptr<ix::WebSocket> target_socket;
        const og::sim::PeerId target_peer_id =
            static_cast<og::sim::PeerId>(bytes[1]) |
            (static_cast<og::sim::PeerId>(bytes[2]) << 8) |
            (static_cast<og::sim::PeerId>(bytes[3]) << 16) |
            (static_cast<og::sim::PeerId>(bytes[4]) << 24);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto peer_it = peers_.find(connection_id);
            if (peer_it == peers_.end())
                return;
            source_peer_id = peer_it->second.peer_id;

            const auto target_it = std::find_if(
                peers_.begin(),
                peers_.end(),
                [target_peer_id](const auto& entry) {
                    return entry.second.peer_id == target_peer_id;
                });
            if (target_it == peers_.end())
                return;

            target_socket = target_it->second.socket.lock();
        }
        if (!target_socket)
            return;

        if (should_drop_binary(source_peer_id, target_peer_id))
            return;

        std::string outbound;
        outbound.reserve(payload.size());
        outbound.push_back(static_cast<char>(kReceiveFromPeerTag));
        append_peer_id(outbound, source_peer_id);
        outbound.append(payload.begin() + 5, payload.end());
        enqueue(target_socket, std::move(outbound), true);
    }

    void handle_close(const std::string& connection_id)
    {
        const std::lock_guard<std::mutex> membership(membership_mutex_);
        og::sim::PeerId peer_id = 0;
        bool was_host = false;
        std::optional<og::sim::PeerId> new_host_peer_id;
        std::vector<std::shared_ptr<ix::WebSocket>> recipients;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto peer_it = peers_.find(connection_id);
            if (peer_it == peers_.end())
                return;

            peer_id = peer_it->second.peer_id;
            was_host =
                host_peer_id_.has_value() && *host_peer_id_ == peer_id;
            peers_.erase(peer_it);

            if (was_host)
            {
                host_peer_id_.reset();
                for (const auto& [_, peer] : peers_)
                {
                    if (!host_peer_id_.has_value() ||
                        peer.peer_id < *host_peer_id_)
                    {
                        host_peer_id_ = peer.peer_id;
                    }
                }
                new_host_peer_id = host_peer_id_;
            }

            recipients.reserve(peers_.size());
            for (const auto& [_, peer] : peers_)
            {
                if (const std::shared_ptr<ix::WebSocket> socket =
                        peer.socket.lock())
                {
                    recipients.push_back(socket);
                }
            }
        }

        send_text_to_sockets(recipients, make_peer_left_text(peer_id));
        if (was_host && new_host_peer_id.has_value())
        {
            send_text_to_sockets(
                recipients,
                make_host_changed_text(*new_host_peer_id));
        }
    }

    static std::string make_joined_text(og::sim::PeerId peer_id,
                                        og::sim::PeerId host_peer_id)
    {
        return std::format(
            "{{\"type\":\"joined\",\"peer_id\":{},\"host\":{}}}",
            peer_id,
            host_peer_id);
    }

    static std::string make_peer_joined_text(og::sim::PeerId peer_id,
                                             og::sim::PeerId host_peer_id)
    {
        return std::format(
            "{{\"type\":\"peer_joined\",\"peer_id\":{},\"is_host\":{}}}",
            peer_id,
            peer_id == host_peer_id ? "true" : "false");
    }

    static std::string make_peer_left_text(og::sim::PeerId peer_id)
    {
        return std::format(
            "{{\"type\":\"peer_left\",\"peer_id\":{}}}",
            peer_id);
    }

    static std::string make_host_changed_text(og::sim::PeerId host_peer_id)
    {
        return std::format(
            "{{\"type\":\"host_changed\",\"new_host\":{}}}",
            host_peer_id);
    }

    static std::string make_peer_list_text(
        const std::vector<og::sim::PeerId>& peer_ids,
        og::sim::PeerId host_peer_id)
    {
        std::string peers_json = "[";
        for (std::size_t index = 0; index < peer_ids.size(); ++index)
        {
            if (index != 0)
                peers_json.push_back(',');
            peers_json.append(std::to_string(peer_ids[index]));
        }
        peers_json.push_back(']');

        return std::format(
            "{{\"type\":\"peer_list\",\"peers\":{},\"host\":{}}}",
            peers_json,
            host_peer_id);
    }

    void send_text_to_sockets(
        const std::vector<std::shared_ptr<ix::WebSocket>>& sockets,
        const std::string& text)
    {
        for (const auto& socket : sockets)
            send_text(socket, text);
    }

    void send_text(const std::shared_ptr<ix::WebSocket>& socket,
                   const std::string& text)
    {
        enqueue(socket, text, false);
    }

    struct Outbound {
        std::shared_ptr<ix::WebSocket> socket;
        std::string payload;
        bool binary = false;
        // A close of the socket instead of a frame, with this code and the
        // payload as its reason.
        std::optional<std::uint16_t> close_code = std::nullopt;
    };

    // Closes `socket` from the sender thread, after every frame enqueued
    // before it, holding none of the relay's mutexes.
    void enqueue_close(const std::shared_ptr<ix::WebSocket>& socket,
                       std::uint16_t code,
                       std::string reason)
    {
        if (!socket)
            return;
        {
            std::lock_guard<std::mutex> lock(outbound_mutex_);
            outbound_.push_back(Outbound{
                .socket = socket,
                .payload = std::move(reason),
                .binary = false,
                .close_code = code,
            });
        }
        outbound_cv_.notify_one();
    }

    // The ONE place a frame leaves the fake relay. Callers may hold
    // membership_mutex_ and/or mutex_; this takes only outbound_mutex_.
    void enqueue(const std::shared_ptr<ix::WebSocket>& socket,
                 std::string payload,
                 bool binary)
    {
        if (!socket)
            return;
        {
            std::lock_guard<std::mutex> lock(outbound_mutex_);
            outbound_.push_back(Outbound{
                .socket = socket,
                .payload = std::move(payload),
                .binary = binary,
            });
        }
        outbound_cv_.notify_one();
    }

    // Drains outbound_ in FIFO order on its own thread, holding none of the
    // relay's mutexes while ixwebsocket's send locks are taken. Keeps
    // draining after stop so no enqueued frame is silently lost; sends on
    // a closed socket simply fail.
    void sender_loop()
    {
        for (;;)
        {
            std::unique_lock<std::mutex> lock(outbound_mutex_);
            outbound_cv_.wait(lock, [this] {
                return stopping_ || !outbound_.empty();
            });
            if (outbound_.empty())
                return;
            Outbound frame = std::move(outbound_.front());
            outbound_.pop_front();
            lock.unlock();
            if (frame.close_code.has_value())
                frame.socket->close(*frame.close_code, frame.payload);
            else if (frame.binary)
                (void)frame.socket->sendBinary(frame.payload);
            else
                (void)frame.socket->send(frame.payload);
        }
    }

    static void append_peer_id(std::string& payload, og::sim::PeerId peer_id)
    {
        payload.push_back(static_cast<char>(peer_id & 0xffu));
        payload.push_back(static_cast<char>((peer_id >> 8) & 0xffu));
        payload.push_back(static_cast<char>((peer_id >> 16) & 0xffu));
        payload.push_back(static_cast<char>((peer_id >> 24) & 0xffu));
    }

    std::shared_ptr<ix::WebSocket> resolve_socket(ix::WebSocket& websocket)
    {
        for (const auto& client : server_.getClients())
        {
            if (client.get() == &websocket)
                return client;
        }
        return {};
    }

    std::shared_ptr<ix::WebSocket> socket_for_peer(
        og::sim::PeerId peer_id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [_, peer] : peers_)
        {
            if (peer.peer_id == peer_id)
                return peer.socket.lock();
        }
        return {};
    }

    bool should_drop_binary(og::sim::PeerId from_peer_id,
                            std::optional<og::sim::PeerId> target_peer_id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!drop_next_forwarded_frame_.has_value())
            return false;

        const DropRule& rule = *drop_next_forwarded_frame_;
        if (rule.from_peer_id != from_peer_id ||
            rule.target_peer_id != target_peer_id)
        {
            return false;
        }

        drop_next_forwarded_frame_.reset();
        return true;
    }

    ix::WebSocketServer server_;
    // Serializes membership changes WITH the enqueue of their fan-out
    // (handle_open, handle_close); taken before mutex_, never after it.
    std::mutex membership_mutex_;
    mutable std::mutex mutex_;
    std::mutex outbound_mutex_;
    std::condition_variable outbound_cv_;
    std::deque<Outbound> outbound_;
    bool stopping_ = false;
    std::thread sender_;
    og::sim::PeerId next_peer_id_ = 1;
    std::optional<og::sim::PeerId> host_peer_id_;
    std::optional<og::sim::PeerId> supersede_on_next_open_;
    std::optional<DropRule> drop_next_forwarded_frame_;
    std::map<std::string, PeerState> peers_;
    std::vector<ClosedPeer> closed_peers_;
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

bool poll_until_peer_count(og::sim::RelayWebSocketTransport& transport,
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

bool wait_until_host_owns_room(og::sim::RelayWebSocketTransport& transport,
                               std::chrono::milliseconds timeout = 5s)
{
    return wait_until(
        [&] {
            (void)transport.poll();
            return transport.local_peer_id().has_value() &&
                transport.host_peer_id() == transport.local_peer_id();
        },
        timeout);
}

std::vector<og::sim::ReceivedMessage> poll_until_messages(
    og::sim::RelayWebSocketTransport& transport,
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

og::sim::InitialSetupMessage make_initial_setup_for_test()
{
    og::sim::InitialSetupMessage message;
    message.level_id = 1;
    message.level_title = "Relay Recovery";
    message.current_scenario = 1;
    message.my_team = 1;
    return message;
}

// The relay leg re-dials Cloudflare, not a peer on the LAN, so it keeps the
// ten-second clamp the direct transport gave up. The two defaults are a
// deliberate pair: lowering this one would change the cadence every live relay
// room sees.
TEST(NetTransportRelayWs, relay_redial_wait_stays_capped_at_ten_seconds)
{
    EXPECT_EQ(10'000u,
              og::sim::RelayWebSocketTransport::Options{}.max_reconnect_wait_ms)
        << "the live relay's re-dial cadence is deliberately unchanged";
}

TEST(NetTransportRelayWs,
     validates_configuration_and_preserves_idle_state_on_noop_operations)
{
    EXPECT_THROW(
        {
            og::sim::RelayWebSocketTransport transport(" \t\n ");
        },
        std::invalid_argument);

    og::sim::RelayWebSocketTransport::Options options;
    options.min_reconnect_wait_ms = 250u;
    options.max_reconnect_wait_ms = 5u;
    auto transport = std::make_unique<og::sim::RelayWebSocketTransport>(
        "ws://127.0.0.1:1/api/room/IDLE", options);

    const std::uint8_t payload = 0x5au;
    EXPECT_THROW(transport->send(1u, nullptr, 1u), std::runtime_error);
    EXPECT_THROW(transport->broadcast(nullptr, 1u), std::runtime_error);
    EXPECT_NO_THROW(transport->send(1u, &payload, 1u));
    EXPECT_NO_THROW(transport->broadcast(&payload, 1u));
    transport->disconnect(0u);

    EXPECT_EQ(og::sim::TransportLinkState::Connecting,
              transport->link_state());
    EXPECT_TRUE(transport->connected_peers().empty());
    EXPECT_FALSE(transport->local_peer_id().has_value());
    EXPECT_FALSE(transport->host_peer_id().has_value());

    transport.reset();
}

TEST(NetTransportRelayWs,
     malformed_protocol_frames_are_ignored_without_corrupting_peer_state)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-PROTOCOL", port),
        options);
    transport.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(transport));
    ASSERT_EQ(std::optional<og::sim::PeerId>(1u), transport.local_peer_id());

    // Peer 20 is deliberately blocked before the relay advertises it. The
    // final peer list is an ordering sentinel: seeing it proves every malformed
    // control frame sent before it has also been consumed by poll().
    transport.disconnect(20u);
    ASSERT_TRUE(server.send_control_message(1u, R"({"missing":"field"})"));
    ASSERT_TRUE(server.send_control_message(1u, R"({"type"})"));
    ASSERT_TRUE(server.send_control_message(1u, R"({"type":   )"));
    ASSERT_TRUE(server.send_control_message(1u, R"({"type":7})"));
    ASSERT_TRUE(
        server.send_control_message(1u, R"({"type":"unterminated})"));
    ASSERT_TRUE(server.send_control_message(
        1u, R"({"type":"not\"recognized"})"));
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_joined","peer_id":17,"is_host":true})"));
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_joined","peer_id":4294967296,"is_host":false})"));
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_joined","peer_id":"oops","is_host":false})"));
    ASSERT_TRUE(server.send_control_message(
        1u, R"({"type":"peer_joined","peer_id":18})"));
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_joined","peer_id":19,"is_host":null})"));
    ASSERT_TRUE(server.send_control_message(
        1u, R"({"type":"peer_list","peers":null,"host":17})"));
    ASSERT_TRUE(server.send_control_message(
        1u, R"({"type":"host_changed","new_host":0})"));
    ASSERT_TRUE(server.send_control_message(1u, R"({"type":"joined"})"));
    ASSERT_TRUE(server.send_control_message(
        1u, R"({"type":"joined","peer_id":1,"host":17})"));
    // A non-numeric element ENDS the peer array scan instead of wedging the
    // reader on a character it cannot consume. Without that exit the relay
    // reader spins forever on 'x' and no later frame — including the
    // well-formed list below and the binary payload — is ever delivered.
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_list","peers":[ 17 , x21 ],"host":17})"));
    ASSERT_TRUE(server.send_control_message(
        1u,
        R"({"type":"peer_list","peers":[ 0 , 1 , 17 , 20 ],"host":17})"));

    const std::array<std::uint8_t, 3> too_short{{2u, 17u, 0u}};
    const std::array<std::uint8_t, 5> wrong_tag{{9u, 17u, 0u, 0u, 0u}};
    const std::array<std::uint8_t, 5> zero_peer{{2u, 0u, 0u, 0u, 0u}};
    const std::array<std::uint8_t, 6> blocked_peer{
        {2u, 20u, 0u, 0u, 0u, 0xeeu}};
    const std::array<std::uint8_t, 6> valid_peer{
        {2u, 17u, 0u, 0u, 0u, 0xaau}};
    ASSERT_TRUE(server.send_binary_message(1u, too_short));
    ASSERT_TRUE(server.send_binary_message(1u, wrong_tag));
    ASSERT_TRUE(server.send_binary_message(1u, zero_peer));
    ASSERT_TRUE(server.send_binary_message(1u, blocked_peer));
    ASSERT_TRUE(server.send_binary_message(1u, valid_peer));

    std::vector<og::sim::ReceivedMessage> received_messages;
    ASSERT_TRUE(wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = transport.poll();
            received_messages.insert(
                received_messages.end(),
                std::make_move_iterator(polled.begin()),
                std::make_move_iterator(polled.end()));
            return received_messages.size() == 1u &&
                transport.local_peer_id() ==
                std::optional<og::sim::PeerId>(1u) &&
                transport.host_peer_id() ==
                std::optional<og::sim::PeerId>(17u) &&
                transport.connected_peers() ==
                std::vector<og::sim::PeerId>{17u};
        },
        5s));

    ASSERT_EQ(1u, received_messages.size());
    EXPECT_EQ(17u, received_messages.front().peer_id);
    EXPECT_EQ((std::vector<std::uint8_t>{0xaau}),
              received_messages.front().data);
    EXPECT_EQ(og::sim::TransportLinkState::Connected,
              transport.link_state());
}

TEST(NetTransportRelayWs,
     oversized_binary_frame_disconnects_without_delivering_payload)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-LARGE-BINARY", port),
        options);
    transport.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(transport));

    constexpr std::size_t kMaximumInboundFrameBytes = 128u * 1024u;
    const std::vector<std::uint8_t> oversized_frame(
        kMaximumInboundFrameBytes + 1u, 0xa5u);
    ASSERT_TRUE(server.send_binary_message(
        *transport.local_peer_id(), oversized_frame));

    std::vector<og::sim::ReceivedMessage> received_messages;
    ASSERT_TRUE(wait_until(
        [&] {
            std::vector<og::sim::ReceivedMessage> polled = transport.poll();
            received_messages.insert(
                received_messages.end(),
                std::make_move_iterator(polled.begin()),
                std::make_move_iterator(polled.end()));
            return transport.link_state() == og::sim::TransportLinkState::Lost;
        },
        5s));

    EXPECT_TRUE(received_messages.empty());
    EXPECT_TRUE(transport.connected_peers().empty());
    EXPECT_FALSE(transport.local_peer_id().has_value());
    EXPECT_FALSE(transport.host_peer_id().has_value());
}

TEST(NetTransportRelayWs,
     oversized_control_frame_disconnects_and_clears_peer_identity)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-LARGE-TEXT", port),
        options);
    transport.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(transport));

    constexpr std::size_t kMaximumInboundControlBytes = 8u * 1024u;
    const std::string oversized_control(
        kMaximumInboundControlBytes + 1u, 'x');
    ASSERT_TRUE(server.send_control_message(
        *transport.local_peer_id(), oversized_control));

    bool received_unexpected_payload = false;
    ASSERT_TRUE(wait_until(
        [&] {
            if (!transport.poll().empty())
                received_unexpected_payload = true;
            return transport.link_state() == og::sim::TransportLinkState::Lost;
        },
        5s));

    EXPECT_FALSE(received_unexpected_payload);
    EXPECT_TRUE(transport.connected_peers().empty());
    EXPECT_FALSE(transport.local_peer_id().has_value());
    EXPECT_FALSE(transport.host_peer_id().has_value());
}

TEST(NetTransportRelayWs,
     relay_targeted_frames_roundtrip_with_distinct_peer_ids)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport host(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    host.accept_connections();

    ASSERT_TRUE(wait_until_host_owns_room(host));
    ASSERT_EQ(std::optional<og::sim::PeerId>(1u), host.local_peer_id());
    ASSERT_EQ(host.local_peer_id(), host.host_peer_id());

    client.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(host, 1u));
    ASSERT_TRUE(poll_until_peer_count(client, 1u));

    const og::sim::PeerId host_peer_id = *host.local_peer_id();
    const og::sim::PeerId client_peer_id = *client.local_peer_id();

    EXPECT_EQ(std::optional<og::sim::PeerId>(2u), client.local_peer_id());
    EXPECT_EQ(host.local_peer_id(), client.host_peer_id());
    EXPECT_EQ((std::vector<og::sim::PeerId>{client_peer_id}), host.connected_peers());
    EXPECT_EQ((std::vector<og::sim::PeerId>{host_peer_id}), client.connected_peers());

    client.send_client_ready(
        host_peer_id,
        std::make_shared<og::sim::ClientReadyMessage>(
            og::sim::ClientReadyMessage{.last_applied_tick = 17u}));

    const auto host_messages = poll_until_messages(host, 1u);
    ASSERT_EQ(1u, host_messages.size());
    EXPECT_EQ(2u, host_messages.front().peer_id);
    EXPECT_EQ(17u, decode_client_ready_tick(host_messages.front().data));

    host.send_keyframe_request(
        client_peer_id,
        std::make_shared<og::sim::KeyframeRequestMessage>(
            og::sim::KeyframeRequestMessage{.last_seen_tick = 33u}));

    const auto client_messages = poll_until_messages(client, 1u);
    ASSERT_EQ(1u, client_messages.size());
    EXPECT_EQ(1u, client_messages.front().peer_id);
    EXPECT_EQ(33u, decode_keyframe_request_tick(client_messages.front().data));

    client.disconnect(host_peer_id);
    EXPECT_TRUE(client.connected_peers().empty());
    EXPECT_FALSE(client.host_peer_id().has_value());
    client.disconnect(0u);
}

TEST(NetTransportRelayWs, relay_broadcast_reaches_all_other_connected_peers)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport host(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client_one(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client_two(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    host.accept_connections();

    ASSERT_TRUE(wait_until_host_owns_room(host));
    client_one.accept_connections();
    client_two.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(host, 2u, 15s));
    ASSERT_TRUE(poll_until_peer_count(client_one, 2u, 15s));
    ASSERT_TRUE(poll_until_peer_count(client_two, 2u, 15s));

    const std::vector<std::uint8_t> broadcast_payload =
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 41u});
    host.broadcast(broadcast_payload);

    const auto client_one_messages = poll_until_messages(client_one, 1u);
    const auto client_two_messages = poll_until_messages(client_two, 1u);

    ASSERT_EQ(1u, client_one_messages.size());
    ASSERT_EQ(1u, client_two_messages.size());
    EXPECT_EQ(host.local_peer_id(), std::optional<og::sim::PeerId>(client_one_messages.front().peer_id));
    EXPECT_EQ(host.local_peer_id(), std::optional<og::sim::PeerId>(client_two_messages.front().peer_id));
    EXPECT_EQ(41u, decode_client_ready_tick(client_one_messages.front().data));
    EXPECT_EQ(41u, decode_client_ready_tick(client_two_messages.front().data));
}

// A relay peer keeps its id when it leaves the room and comes back (the owner
// always does), so the relay transport counts each peer's links: two frames
// from the host between membership changes carry the same link number, and a
// frame after the host left and came back another. That is what drops the
// parts of a message the host's old link cut off instead of letting them
// break its next message.
// Break: the relay's BinaryMessage arm not stamping the frame's link.
TEST(NetTransportRelayWs, a_peer_that_leaves_and_comes_back_starts_a_new_link)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport host(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport joiner(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    host.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(host));
    joiner.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(host, 1u));
    ASSERT_TRUE(poll_until_peer_count(joiner, 1u));
    const og::sim::PeerId host_peer_id = *host.local_peer_id();
    const og::sim::PeerId joiner_peer_id = *joiner.local_peer_id();

    std::vector<std::uint8_t> from_host = {
        2u,
        static_cast<std::uint8_t>(host_peer_id & 0xffu),
        static_cast<std::uint8_t>((host_peer_id >> 8) & 0xffu),
        static_cast<std::uint8_t>((host_peer_id >> 16) & 0xffu),
        static_cast<std::uint8_t>((host_peer_id >> 24) & 0xffu),
    };
    const std::vector<std::uint8_t> heartbeat =
        og::sim::serialize_heartbeat_message(og::sim::HeartbeatMessage{});
    from_host.insert(from_host.end(), heartbeat.begin(), heartbeat.end());

    ASSERT_TRUE(server.send_binary_message(joiner_peer_id, from_host));
    ASSERT_TRUE(server.send_binary_message(joiner_peer_id, from_host));
    ASSERT_TRUE(server.send_control_message(
        joiner_peer_id,
        std::format(R"({{"type":"peer_left","peer_id":{}}})", host_peer_id)));
    ASSERT_TRUE(server.send_control_message(
        joiner_peer_id,
        std::format(R"({{"type":"peer_joined","peer_id":{},"is_host":true}})",
                    host_peer_id)));
    ASSERT_TRUE(server.send_binary_message(joiner_peer_id, from_host));

    const std::vector<og::sim::ReceivedMessage> messages =
        poll_until_messages(joiner, 3u);
    ASSERT_EQ(3u, messages.size());
    for (const og::sim::ReceivedMessage& message : messages)
    {
        EXPECT_EQ(host_peer_id, message.peer_id);
        EXPECT_EQ(heartbeat, message.data);
    }
    EXPECT_EQ(messages[0].link, messages[1].link);
    EXPECT_NE(messages[1].link, messages[2].link);
    EXPECT_EQ((std::vector<og::sim::PeerId>{host_peer_id}), joiner.connected_peers());
}

// The relay replaces the host's socket without a word to the guests when the
// host comes back before the relay saw its old socket die (relay/src/
// game-room.ts, "Superseded by owner reconnect"): no peer_left, no
// peer_joined, so a guest sees no new link. When the old socket died in the
// middle of a message in parts, the guest still holds its first part when
// the host's next message arrives on the new socket. The guest's game client
// drops the part, reads that message and stays connected to the host.
// Break: MessagePartReceiver::take answering Malformed to an ordinary message
// while it holds parts, as before (the guest drops the host).
TEST(NetTransportRelayWs,
     a_guest_holding_parts_when_the_relay_replaces_the_hosts_socket_reads_the_next_message)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);
    const std::string url = std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port);

    og::sim::RelayWebSocketTransport::Options no_redial;
    no_redial.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport old_host(url, no_redial);
    og::sim::RelayWebSocketTransport guest(url);
    old_host.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(old_host));
    guest.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(old_host, 1u));
    ASSERT_TRUE(poll_until_peer_count(guest, 1u));
    const og::sim::PeerId host_peer_id = *old_host.local_peer_id();
    const og::sim::PeerId guest_peer_id = *guest.local_peer_id();
    og::sim::GameClient client(guest, host_peer_id);

    // The first part of a keyframe in parts reaches the guest; the rest dies
    // with the old socket.
    const og::sim::MessageFrames parts = og::sim::frame_message(
        og::sim::kSnapshotMessageType,
        std::vector<std::uint8_t>(og::sim::kMaxFramePayloadBytes + 1, 0x5au));
    ASSERT_EQ(2u, parts.size());
    old_host.send(guest_peer_id, parts[0].data(), parts[0].size());
    ASSERT_TRUE(wait_until([&] {
        client.poll_messages();
        return guest.peers_in_mid_message() == 1u;
    })) << "the guest holds the first part";

    server.supersede_on_next_open(host_peer_id);
    og::sim::RelayWebSocketTransport new_host(url, no_redial);
    new_host.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(new_host));
    ASSERT_EQ(std::optional<og::sim::PeerId>(host_peer_id), new_host.local_peer_id());
    ASSERT_TRUE(poll_until_peer_count(new_host, 1u));
    ASSERT_TRUE(wait_until([&] {
        (void)old_host.poll();
        return old_host.link_state() == og::sim::TransportLinkState::Lost;
    })) << "the old socket was closed";
    client.poll_messages();
    EXPECT_EQ(1u, guest.peers_in_mid_message()) << "the guest was told nothing";
    EXPECT_EQ((std::vector<og::sim::PeerId>{host_peer_id}), guest.connected_peers());

    og::sim::WorldSnapshot next;
    next.tick_count = 42u;
    new_host.send_snapshot(guest_peer_id, std::make_shared<og::sim::WorldSnapshot>(next));
    ASSERT_TRUE(wait_until([&] {
        client.poll_messages();
        return client.baseline().has_value();
    })) << "the guest reads the host's next message";
    EXPECT_EQ(42u, client.baseline()->tick_count);
    EXPECT_EQ(0u, guest.peers_in_mid_message());
    EXPECT_EQ((std::vector<og::sim::PeerId>{host_peer_id}), guest.connected_peers())
        << "the guest stays connected to the host";
}

TEST(NetTransportRelayWs,
     dropped_relay_delta_triggers_keyframe_request_and_client_recovery)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    og::sim::RelayWebSocketTransport host(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client_transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    host.accept_connections();

    ASSERT_TRUE(wait_until_host_owns_room(host));
    client_transport.accept_connections();

    ASSERT_TRUE(poll_until_peer_count(host, 1u));
    ASSERT_TRUE(poll_until_peer_count(client_transport, 1u));

    const og::sim::PeerId host_peer_id = *host.local_peer_id();
    const og::sim::PeerId client_peer_id = *client_transport.local_peer_id();

    og::sim::GameClient client(client_transport, host_peer_id);

    host.send_initial_setup(
        client_peer_id,
        std::make_shared<og::sim::InitialSetupMessage>(
            make_initial_setup_for_test()));

    TestGameWorld fixture;
    fixture.world().timer_wait = 4;
    fixture.world().current_palette_id = 0;
    fixture.world().tick_count_ = 1u;
    const og::sim::WorldSnapshot initial_snapshot =
        og::sim::capture_keyframe_snapshot(fixture.world());
    host.send_snapshot(
        client_peer_id,
        std::make_shared<og::sim::WorldSnapshot>(initial_snapshot));

    bool saw_client_ready = false;
    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            for (const auto& message : host.poll_typed())
            {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::ClientReady &&
                    message.client_ready != nullptr)
                {
                    saw_client_ready = true;
                }
            }
            return saw_client_ready && client.baseline().has_value() &&
                client.baseline()->tick_count == initial_snapshot.tick_count;
        },
        5s));
    EXPECT_FALSE(client.waiting_for_keyframe());

    server.drop_next_forwarded_frame(host_peer_id, client_peer_id);

    fixture.world().current_palette_id = 1;
    fixture.world().tick_count_ = 2u;
    const og::sim::WorldSnapshot dropped_delta =
        og::sim::capture_snapshot(fixture.world());
    host.send_delta_snapshot(
        client_peer_id,
        std::make_shared<og::sim::WorldSnapshot>(dropped_delta));

    fixture.world().current_palette_id = 2;
    fixture.world().tick_count_ = 3u;
    const og::sim::WorldSnapshot late_delta =
        og::sim::capture_snapshot(fixture.world());
    host.send_delta_snapshot(
        client_peer_id,
        std::make_shared<og::sim::WorldSnapshot>(late_delta));

    std::optional<std::uint32_t> requested_tick;
    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            for (const auto& message : host.poll_typed())
            {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::KeyframeRequest &&
                    message.keyframe_request != nullptr)
                {
                    requested_tick = message.keyframe_request->last_seen_tick;
                    return true;
                }
            }
            return false;
        },
        5s));

    EXPECT_TRUE(client.waiting_for_keyframe());
    EXPECT_EQ(1u, client.keyframe_request_count());
    ASSERT_TRUE(requested_tick.has_value());
    EXPECT_EQ(initial_snapshot.tick_count, *requested_tick);

    const og::sim::WorldSnapshot recovery_snapshot =
        og::sim::capture_keyframe_snapshot(fixture.world());
    host.send_snapshot(
        client_peer_id,
        std::make_shared<og::sim::WorldSnapshot>(recovery_snapshot));

    ASSERT_TRUE(wait_until(
        [&] {
            client.poll_messages();
            (void)host.poll_typed();
            return !client.waiting_for_keyframe() &&
                client.baseline().has_value() &&
                client.baseline()->tick_count == recovery_snapshot.tick_count;
        },
        5s));

    ASSERT_TRUE(client.baseline().has_value());
    EXPECT_EQ(recovery_snapshot.current_palette_id,
              client.baseline()->current_palette_id);
}

TEST(NetTransportRelayWs, host_disconnect_reassigns_host_and_updates_peer_sets)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);

    auto host = std::make_unique<og::sim::RelayWebSocketTransport>(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client_one(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    og::sim::RelayWebSocketTransport client_two(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port));
    host->accept_connections();

    ASSERT_TRUE(wait_until_host_owns_room(*host));
    ASSERT_EQ(std::optional<og::sim::PeerId>(1u), host->local_peer_id());

    client_one.accept_connections();
    ASSERT_TRUE(wait_until(
        [&] {
            (void)host->poll();
            (void)client_one.poll();
            return host->connected_peers().size() == 1u &&
                client_one.connected_peers().size() == 1u;
        },
        5s));

    client_two.accept_connections();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)host->poll();
            (void)client_one.poll();
            (void)client_two.poll();
            return host->connected_peers().size() == 2u &&
                client_one.connected_peers().size() == 2u &&
                client_two.connected_peers().size() == 2u;
        },
        5s));

    const og::sim::PeerId client_one_peer_id = *client_one.local_peer_id();
    const og::sim::PeerId client_two_peer_id = *client_two.local_peer_id();

    host.reset();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)client_one.poll();
            (void)client_two.poll();
            return client_one.connected_peers().size() == 1u &&
                client_two.connected_peers().size() == 1u &&
                client_one.host_peer_id() == std::optional<og::sim::PeerId>(client_one_peer_id) &&
                client_two.host_peer_id() == std::optional<og::sim::PeerId>(client_one_peer_id);
        },
        5s));

    EXPECT_EQ(std::optional<og::sim::PeerId>(2u), client_one.local_peer_id());
    EXPECT_EQ(std::optional<og::sim::PeerId>(3u), client_two.local_peer_id());
    EXPECT_EQ((std::vector<og::sim::PeerId>{client_two_peer_id}), client_one.connected_peers());
    EXPECT_EQ((std::vector<og::sim::PeerId>{client_one_peer_id}), client_two.connected_peers());
}

TEST(NetTransportRelayWs, link_state_reports_failed_when_relay_is_unreachable)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport refused(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-DEAD", port),
        options);

    EXPECT_EQ(og::sim::TransportLinkState::Connecting, refused.link_state());
    refused.accept_connections();

    ASSERT_TRUE(wait_until(
        [&] {
            (void)refused.poll();
            return refused.link_state() ==
                og::sim::TransportLinkState::Failed;
        },
        5s)) << "connection refused should surface as Failed, never Lost";
    EXPECT_TRUE(refused.connected_peers().empty());
}

TEST(NetTransportRelayWs, link_state_reports_lost_after_relay_drops_connection)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    auto server = std::make_unique<FakeRelayServer>(port);

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport client(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-TEST", port),
        options);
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

// Rule (net_transport_relay_ws.cpp retire_and_redial): a send or broadcast
// that ix refuses has already closed the socket on the GAME thread, and if
// ix's io thread sampled the socket just before, it leaves run() for good
// with reconnection armed -- nothing would ever fire again, so a queued
// Disconnect that only poll() turns into link state is not enough. The
// failed send itself marks the link Lost, the next send returns at the
// `connected` gate (no dial storm), and the retired socket is replaced by
// one that dials the relay again. The loop below never calls poll() on the
// host: the transition must come from the failing send alone.
enum class RelaySendPath { Targeted, Broadcast };

void expect_failed_send_retires_and_redials(RelaySendPath path)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    auto server = std::make_unique<FakeRelayServer>(port);

    og::sim::RelayWebSocketTransport::Options options;
    options.min_reconnect_wait_ms = 1u;
    options.max_reconnect_wait_ms = 20u;
    const std::string url =
        std::format("ws://127.0.0.1:{}/api/room/GLAD-REDIAL", port);
    og::sim::RelayWebSocketTransport host(url, options);
    og::sim::RelayWebSocketTransport joiner(url, options);
    host.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(host));
    joiner.accept_connections();
    ASSERT_TRUE(poll_until_peer_count(host, 1u));
    ASSERT_TRUE(poll_until_peer_count(joiner, 1u));
    const og::sim::PeerId joiner_id = *joiner.local_peer_id();

    const std::vector<std::uint8_t> payload =
        og::sim::serialize_client_ready_message(
            og::sim::ClientReadyMessage{.last_applied_tick = 7u});
    const auto send_once = [&] {
        if (path == RelaySendPath::Targeted)
            host.send(joiner_id, payload.data(), payload.size());
        else
            host.broadcast(payload);
    };

    // Positive control: a send over a healthy link leaves it Connected.
    send_once();
    ASSERT_EQ(og::sim::TransportLinkState::Connected, host.link_state())
        << "a send that succeeded must not move the link";

    server.reset();

    EXPECT_TRUE(wait_until(
        [&] {
            send_once();
            return host.link_state() == og::sim::TransportLinkState::Lost;
        },
        10s))
        << "a send that failed must mark the relay link Lost on the game "
           "thread, without waiting for a poll() a dead io thread never feeds";
    EXPECT_TRUE(host.connected_peers().empty());
    EXPECT_FALSE(host.local_peer_id().has_value())
        << "the retired socket's room membership is gone";

    // Storm half: the next send returns at the `connected` gate instead of
    // tearing the replacement socket down and dialling yet again.
    send_once();
    EXPECT_EQ(og::sim::TransportLinkState::Lost, host.link_state());

    // The replacement socket still dials: a relay back on the same port is
    // re-joined and the link reads Connected with a fresh room membership.
    FakeRelayServer returning_server(port);
    EXPECT_TRUE(wait_until(
        [&] {
            (void)host.poll();
            (void)joiner.poll();
            return host.link_state() ==
                       og::sim::TransportLinkState::Connected &&
                host.local_peer_id().has_value();
        },
        15s))
        << "the relay transport stopped dialling after the failed send";
}

TEST(NetTransportRelayWs, a_failed_send_retires_the_link_and_redials_the_relay)
{
    expect_failed_send_retires_and_redials(RelaySendPath::Targeted);
}

TEST(NetTransportRelayWs,
     a_failed_broadcast_retires_the_link_and_redials_the_relay)
{
    expect_failed_send_retires_and_redials(RelaySendPath::Broadcast);
}

// Live end-to-end check against the DEPLOYED Cloudflare relay: native TLS
// (https:// room create + wss:// room sockets through ixwebsocket/OpenSSL)
// plus the full owner/guest handshake and frame forwarding. Opt-in because it
// needs internet access and a healthy production relay:
//   OPENGLAD_TEST_LIVE_RELAY=1 ./og_unit_sim --gtest_filter='*live_cloudflare*'
TEST(NetTransportRelayWs, live_cloudflare_relay_end_to_end)
{
    const char* const enabled = std::getenv("OPENGLAD_TEST_LIVE_RELAY");
    if (enabled == nullptr || std::string_view(enabled) != "1")
        GTEST_SKIP() << "set OPENGLAD_TEST_LIVE_RELAY=1 to run against the "
                        "deployed relay";

    IxNetSystemScope net_system;
    const std::string base_url = [] {
        const char* const override_url = std::getenv("OPENGLAD_RELAY_BASE_URL");
        return std::string(
            override_url != nullptr && override_url[0] != '\0'
                ? override_url
                : "https://openglad.pages.dev/relay");
    }();

    // Create a room over HTTPS exactly like the native picker client does.
    ix::HttpClient http_client;
    const std::string create_url = base_url +
        "/api/create?campaign=live-test&campaign_name=Live%20Test&host=gtest";
    ix::HttpRequestArgsPtr args =
        http_client.createRequest(create_url, ix::HttpClient::kPost);
    args->connectTimeout = 10;
    args->transferTimeout = 15;
    const ix::HttpResponsePtr response =
        http_client.post(create_url, std::string(), args);
    ASSERT_TRUE(response) << "no HTTPS response from the live relay";
    ASSERT_GE(response->statusCode, 200);
    ASSERT_LT(response->statusCode, 300)
        << "room create failed: " << response->body;

    const auto extract_field = [&](std::string_view field) {
        const std::string needle = std::format("\"{}\":\"", field);
        const std::size_t start = response->body.find(needle);
        if (start == std::string::npos)
            return std::string();
        const std::size_t value_start = start + needle.size();
        const std::size_t end = response->body.find('"', value_start);
        if (end == std::string::npos)
            return std::string();
        return response->body.substr(value_start, end - value_start);
    };
    const std::string room_code = extract_field("code");
    const std::string owner_token = extract_field("owner_token");
    ASSERT_FALSE(room_code.empty()) << response->body;
    ASSERT_FALSE(owner_token.empty()) << response->body;

    const std::string ws_base = "wss://" + base_url.substr(std::string("https://").size());

    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport owner(
        std::format("{}/api/room/{}?owner_token={}", ws_base, room_code, owner_token),
        options);
    owner.accept_connections();
    ASSERT_TRUE(wait_until(
        [&] {
            (void)owner.poll();
            return owner.link_state() == og::sim::TransportLinkState::Connected &&
                owner.local_peer_id() == 1;
        },
        15s)) << "owner wss:// connect + joined handshake against the live relay";
    EXPECT_EQ(std::optional<og::sim::PeerId>(1), owner.host_peer_id());

    og::sim::RelayWebSocketTransport guest(
        std::format("{}/api/room/{}", ws_base, room_code),
        options);
    guest.accept_connections();
    ASSERT_TRUE(wait_until(
        [&] {
            (void)guest.poll();
            (void)owner.poll();
            return guest.link_state() == og::sim::TransportLinkState::Connected &&
                !guest.connected_peers().empty() &&
                !owner.connected_peers().empty();
        },
        15s)) << "guest join + peer_joined propagation on the live relay";

    // A broadcast frame from the guest must arrive at the owner intact.
    const std::array<std::uint8_t, 5> payload{{0xde, 0xad, 0xbe, 0xef, 0x42}};
    guest.broadcast(payload.data(), payload.size());
    std::vector<std::uint8_t> received;
    ASSERT_TRUE(wait_until(
        [&] {
            for (const og::sim::ReceivedMessage& message : owner.poll())
                received = message.data;
            return received.size() == payload.size();
        },
        15s)) << "guest->owner broadcast through the live relay";
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), received.begin()));
}

// Mirrors the receive-queue caps in
// src/platform/sdl/net_transport_relay_ws.cpp (file-local).
constexpr std::size_t kRelayMaxQueuedMessages = 1024u;
constexpr std::size_t kRelayMaxInboundFrameBytes = 128u * 1024u;

std::vector<std::uint8_t> relay_frame_from(og::sim::PeerId source,
                                           std::span<const std::uint8_t> payload)
{
    std::vector<std::uint8_t> frame = {
        2u,
        static_cast<std::uint8_t>(source & 0xffu),
        static_cast<std::uint8_t>((source >> 8) & 0xffu),
        static_cast<std::uint8_t>((source >> 16) & 0xffu),
        static_cast<std::uint8_t>((source >> 24) & 0xffu),
    };
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

bool wait_for_close_of(const FakeRelayServer& server,
                       og::sim::PeerId peer_id,
                       FakeRelayServer::ClosedPeer& closed,
                       std::chrono::milliseconds timeout = 5s)
{
    return wait_until(
        [&] {
            for (const auto& entry : server.closed_peers())
            {
                if (entry.peer_id == peer_id)
                {
                    closed = entry;
                    return true;
                }
            }
            return false;
        },
        timeout);
}

// Rule (net_transport_relay_ws.cpp handle_message/enqueue): a relay peer
// flooding frames faster than the game thread polls is capped at 1024 queued
// frames; the frame past the cap closes the relay link 1008 "receive queue
// full", and the game sees the link Lost after the queued frames drain.
TEST(NetTransportRelayWs, a_frame_flood_past_the_queue_count_cap_loses_the_link)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);
    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-FLOOD", port), options);
    transport.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(transport));

    for (std::uint32_t tick = 0; tick <= kRelayMaxQueuedMessages; ++tick)
    {
        const std::vector<std::uint8_t> payload =
            og::sim::serialize_client_ready_message(
                og::sim::ClientReadyMessage{.last_applied_tick = tick});
        if (!server.send_binary_message(1u, relay_frame_from(17u, payload)))
            break;
    }
    FakeRelayServer::ClosedPeer closed;
    ASSERT_TRUE(wait_for_close_of(server, 1u, closed))
        << "the flooded link must close";
    EXPECT_EQ(1008, closed.code);
    EXPECT_EQ("receive queue full", closed.reason);

    const std::vector<og::sim::ReceivedMessage> delivered = transport.poll();
    ASSERT_EQ(kRelayMaxQueuedMessages, delivered.size());
    for (std::size_t index = 0; index < delivered.size(); ++index)
    {
        ASSERT_EQ(17u, delivered[index].peer_id);
        ASSERT_EQ(index, decode_client_ready_tick(delivered[index].data))
            << "queued frames keep their order";
    }
    EXPECT_EQ(og::sim::TransportLinkState::Lost, transport.link_state())
        << "the game must see the flood-closed relay link as lost";
}

// Rule (net_transport_relay_ws.cpp enqueue): the 16 MiB queued-byte budget
// closes the relay link long before the frame-count cap: 128 maximum-size
// frames (exactly 16 MiB) are held, the 129th closes the link 1008.
TEST(NetTransportRelayWs, a_byte_flood_past_16_mib_loses_the_link)
{
    IxNetSystemScope net_system;
    const int port = ix::getFreePort();
    FakeRelayServer server(port);
    og::sim::RelayWebSocketTransport::Options options;
    options.automatic_reconnection = false;
    og::sim::RelayWebSocketTransport transport(
        std::format("ws://127.0.0.1:{}/api/room/GLAD-BYTES", port), options);
    transport.accept_connections();
    ASSERT_TRUE(wait_until_host_owns_room(transport));

    constexpr std::size_t kFramesInBudget = 128u;
    const std::vector<std::uint8_t> payload(kRelayMaxInboundFrameBytes - 5u,
                                            0x3cu);
    const std::vector<std::uint8_t> max_frame = relay_frame_from(17u, payload);
    ASSERT_EQ(kRelayMaxInboundFrameBytes, max_frame.size());
    for (std::size_t frame = 0; frame <= kFramesInBudget; ++frame)
    {
        if (!server.send_binary_message(1u, max_frame))
            break;
    }
    FakeRelayServer::ClosedPeer closed;
    ASSERT_TRUE(wait_for_close_of(server, 1u, closed, 20s))
        << "the flooded link must close";
    EXPECT_EQ(1008, closed.code);
    EXPECT_EQ("receive queue full", closed.reason);

    const std::vector<og::sim::ReceivedMessage> delivered = transport.poll();
    EXPECT_EQ(kFramesInBudget, delivered.size())
        << "exactly the frames within the 16 MiB budget are delivered";
    EXPECT_EQ(og::sim::TransportLinkState::Lost, transport.link_state());
}

} // namespace
