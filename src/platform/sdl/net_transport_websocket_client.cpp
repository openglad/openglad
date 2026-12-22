#include <openglad/platform/net_transport_websocket_client.h>

#include "net_transport_websocket_common.h"

#include <ixwebsocket/IXWebSocket.h>

#include <cstdint>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace og::sim {
namespace {

constexpr std::size_t kMaxInboundFrameBytes = 128u * 1024u;
constexpr std::size_t kMaxQueuedMessages = 1024u;
constexpr std::size_t kMaxQueuedPayloadBytes = 16u * 1024u * 1024u;

} // namespace

struct WebSocketClientTransport::Impl
{
    enum class QueueEntryKind : std::uint8_t {
        Connect,
        Message,
        Disconnect,
    };

    struct QueueEntry {
        QueueEntryKind kind = QueueEntryKind::Message;
        std::uint64_t generation = 0;
        std::vector<std::uint8_t> payload;
    };

    Impl(std::string url_in, Options options_in)
        : net_system_guard()
        , url(std::move(url_in))
        , options(normalize_options(std::move(options_in)))
    {
        if (url.empty())
        {
            throw std::invalid_argument(
                "WebSocketClientTransport URL must not be empty");
        }
        if (options.remote_peer_id == 0)
        {
            throw std::invalid_argument(
                "WebSocketClientTransport remote peer id must be non-zero");
        }
    }

    static Options normalize_options(Options options)
    {
        if (options.max_reconnect_wait_ms < options.min_reconnect_wait_ms)
        {
            std::swap(options.min_reconnect_wait_ms,
                      options.max_reconnect_wait_ms);
        }
        return options;
    }

    // Runs on the ix::WebSocket callback thread. `socket` is the socket that
    // delivered `message`; it is alive for the whole call because the
    // callback runs on that socket's own background thread, which is joined
    // (websocket->stop()) before the socket is destroyed. This thread must
    // never read the `websocket` member: that raced the game thread tearing
    // the handle down in disconnect() and ~Impl().
    void handle_message(std::uint64_t generation,
                        ix::WebSocket& socket,
                        const ix::WebSocketMessagePtr& message)
    {
        if (!message)
            return;

        switch (message->type)
        {
        case ix::WebSocketMessageType::Open:
        {
            QueueEntry entry;
            entry.kind = QueueEntryKind::Connect;
            entry.generation = generation;
            enqueue(std::move(entry));
            break;
        }

        case ix::WebSocketMessageType::Message:
        {
            if (!message->binary)
                return;
            if (message->str.size() > kMaxInboundFrameBytes)
            {
                enqueue_disconnect(generation);
                socket.close(1009, "message too large");
                return;
            }

            QueueEntry entry;
            entry.kind = QueueEntryKind::Message;
            entry.generation = generation;
            entry.payload.assign(message->str.begin(), message->str.end());
            if (!enqueue(std::move(entry)))
            {
                enqueue_disconnect(generation);
                socket.close(1008, "receive queue full");
            }
            break;
        }

        case ix::WebSocketMessageType::Error:
        case ix::WebSocketMessageType::Close:
        {
            QueueEntry entry;
            entry.kind = QueueEntryKind::Disconnect;
            entry.generation = generation;
            enqueue(std::move(entry));
            break;
        }

        default:
            break;
        }
    }

    void accept_connections()
    {
        if (started)
            return;

        clear_queue();
        connected = false;
        ever_connected = false;
        link_closed = false;
        active_generation = next_generation++;
        websocket = make_websocket(active_generation);
        websocket->start();
        started = true;
    }

    void send(PeerId peer_id, const std::uint8_t* data, std::size_t len)
    {
        if (data == nullptr && len != 0)
        {
            throw std::runtime_error(std::format(
                "WebSocketClientTransport peer {} send buffer is null",
                peer_id));
        }

        if (peer_id != options.remote_peer_id || !connected || !websocket)
            return;

        const char* bytes = reinterpret_cast<const char*>(data);
        const std::size_t send_len = (bytes == nullptr || len == 0) ? 0 : len;
        const ix::WebSocketSendInfo send_info =
            websocket->sendBinary(ix::IXWebSocketSendData(bytes, send_len));
        if (!send_info.success)
        {
            // A send that ix refused has already closed the socket and set it
            // CLOSED on THIS thread (IXWebSocketTransport::sendOnSocket). If
            // the io thread was at the top of run() having just sampled
            // isConnected() as true, it reads that Closed and returns for
            // good with automatic reconnection still armed — no callback ever
            // fires again, so close() here would be a no-op on a corpse and
            // nothing would ever re-dial. Retire the socket and start a fresh
            // one instead of trusting ix's reconnection loop.
            //
            // Order matters. The generation goes first, so the retiring
            // socket's queued callbacks are dropped by poll(). Then the link
            // is marked down synchronously — send() and poll() both run on
            // the game thread, exactly as disconnect() does it — because that
            // is what makes the NEXT send return at the `connected` gate
            // above: without it every tick would land here again while the
            // new socket is still dialling, cancel that dial and create
            // another one. The retirement happens once per link death; the
            // flags below are the game-thread state the old queued Disconnect
            // existed to produce, so it is not enqueued twice.
            connected = false;
            link_closed = true;
            active_generation = next_generation++;
            detail::quiesce_and_stop(*websocket);
            websocket = make_websocket(active_generation);
            websocket->start();
        }
    }

    std::vector<ReceivedMessage> poll()
    {
        std::deque<QueueEntry> queued_entries;
        {
            std::unique_lock<std::mutex> lock(queue_mutex, std::try_to_lock);
            if (!lock.owns_lock())
                return {};

            if (queue.empty())
                return {};

            queued_entries.swap(queue);
            queued_message_count = 0;
            queued_payload_bytes = 0;
        }

        std::vector<ReceivedMessage> drained_messages;
        drained_messages.reserve(queued_entries.size());
        for (auto& entry : queued_entries)
        {
            if (entry.generation != active_generation)
                continue;

            switch (entry.kind)
            {
            case QueueEntryKind::Connect:
                connected = true;
                ever_connected = true;
                link_closed = false;
                // The server keeps its peer id across links: each link is
                // counted, so parts cut off by the last one are dropped.
                ++link;
                break;

            case QueueEntryKind::Message:
                if (connected)
                {
                    drained_messages.push_back(
                        {options.remote_peer_id, std::move(entry.payload), link});
                }
                break;

            case QueueEntryKind::Disconnect:
                connected = false;
                link_closed = true;
                break;
            }
        }

        return drained_messages;
    }

    void disconnect(PeerId peer_id)
    {
        if (peer_id != options.remote_peer_id)
            return;

        active_generation = 0;
        connected = false;
        link_closed = true;
        clear_queue();
        if (!started)
            return;

        started = false;
        // Teardown protocol: quiesce the callback source before the socket
        // handle dies. stop() joins the socket's background thread — the
        // only thread that runs handle_message() — so once it returns no
        // callback can race the reset below. (Moving the pointer out before
        // stopping raced the callback thread's reads of `websocket`.)
        // stop() alone is not enough: ix closes the socket before raising its
        // own stop flag, so a live reconnection loop can re-dial in that gap
        // and park the io thread in an unbounded poll() that the join below
        // would then wait on forever. quiesce_and_stop() takes the re-dial
        // away and closes until the socket is really at rest first.
        if (websocket)
            detail::quiesce_and_stop(*websocket);
        websocket.reset();
        clear_queue();
    }

    std::vector<PeerId> connected_peers() const
    {
        if (!connected || has_pending_connection_transition())
            return {};
        return {options.remote_peer_id};
    }

    // Reads the connection flags maintained by poll() on the game thread; the
    // ix callbacks only enqueue transitions, so this is game-thread state.
    TransportLinkState link_state() const noexcept
    {
        if (connected)
            return TransportLinkState::Connected;
        if (link_closed)
        {
            return ever_connected ? TransportLinkState::Lost
                                  : TransportLinkState::Failed;
        }
        return TransportLinkState::Connecting;
    }

    ~Impl()
    {
        active_generation = 0;
        // Same teardown protocol as disconnect(): join the callback thread
        // via stop() before the member teardown that follows this body, and
        // close ix's re-dial gap before that join.
        if (websocket)
            detail::quiesce_and_stop(*websocket);
    }

private:
    bool has_pending_connection_transition() const
    {
        // Only reached while `connected` (connected_peers short-circuits).
        // poll() set it after swapping out the whole queue, and every socket
        // of an older generation was joined before the swap, so every entry
        // queued since carries active_generation.
        std::lock_guard<std::mutex> lock(queue_mutex);
        for (const QueueEntry& entry : queue)
        {
            if (entry.kind == QueueEntryKind::Connect ||
                entry.kind == QueueEntryKind::Disconnect)
            {
                return true;
            }
        }

        return false;
    }

    std::unique_ptr<ix::WebSocket> make_websocket(std::uint64_t generation)
    {
        auto socket = std::make_unique<ix::WebSocket>();
        socket->setUrl(url);
        if (options.automatic_reconnection)
            socket->enableAutomaticReconnection();
        else
            socket->disableAutomaticReconnection();

        socket->setMinWaitBetweenReconnectionRetries(
            options.min_reconnect_wait_ms);
        socket->setMaxWaitBetweenReconnectionRetries(
            options.max_reconnect_wait_ms);
        // Bound the dial itself, not just the wait between dials: a
        // connection accepted by ix's acceptor and then abandoned unclosed
        // (IXSocketServer.cpp:415) never answers and never resets, so only a
        // client-side deadline ends it. The leak is upstream at a pinned rev,
        // so this bound is the fix available to us.
        socket->setHandshakeTimeout(options.handshake_timeout_secs);
        // Keep the link honest once it is up: with a ping interval ix's poll
        // timeout is finite, so a half-open link ends in a pong timeout and a
        // re-dial instead of an io thread that spins or waits forever.
        socket->setPingInterval(options.ping_interval_secs);
        // The callback receives the socket that owns the callback thread, so
        // handle_message() never has to read the cross-thread `websocket`
        // member. The raw pointer cannot dangle: the callback only runs on
        // this socket's background thread, and teardown joins that thread
        // (stop()) before destroying the socket.
        ix::WebSocket* raw_socket = socket.get();
        socket->setOnMessageCallback(
            [this, generation, raw_socket](
                const ix::WebSocketMessagePtr& message) {
                handle_message(generation, *raw_socket, message);
            });
        return socket;
    }

    void enqueue_disconnect(std::uint64_t generation)
    {
        QueueEntry entry;
        entry.kind = QueueEntryKind::Disconnect;
        entry.generation = generation;
        enqueue(std::move(entry));
    }

    void clear_queue()
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        queue.clear();
        queued_message_count = 0;
        queued_payload_bytes = 0;
    }

    bool enqueue(QueueEntry entry)
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        // Only frames are capped (count and bytes). A Connect/Disconnect
        // transition must always get through: capping the whole queue here
        // dropped the very Disconnect the queue-full path enqueues, leaving a
        // closed link reading Connected forever.
        if (entry.kind == QueueEntryKind::Message)
        {
            if (queued_message_count >= kMaxQueuedMessages ||
                entry.payload.size() >
                    kMaxQueuedPayloadBytes - queued_payload_bytes)
            {
                return false;
            }
            ++queued_message_count;
            queued_payload_bytes += entry.payload.size();
        }
        queue.push_back(std::move(entry));
        return true;
    }

    detail::IxNetSystemGuard net_system_guard;
    std::string url;
    Options options;
    std::unique_ptr<ix::WebSocket> websocket;
    std::uint64_t next_generation = 1;
    std::uint64_t active_generation = 0;
    bool started = false;
    bool connected = false;
    bool ever_connected = false;
    bool link_closed = false;
    // The links made so far (ReceivedMessage::link); game thread only.
    std::uint32_t link = 0;

    mutable std::mutex queue_mutex;
    mutable std::deque<QueueEntry> queue;
    std::size_t queued_message_count = 0;
    std::size_t queued_payload_bytes = 0;
};

WebSocketClientTransport::WebSocketClientTransport(std::string url)
    : WebSocketClientTransport(std::move(url), Options{})
{
}

WebSocketClientTransport::WebSocketClientTransport(std::string url,
                                                   Options options)
    : impl_(std::make_unique<Impl>(std::move(url), std::move(options)))
{
}

WebSocketClientTransport::~WebSocketClientTransport() = default;

void WebSocketClientTransport::send(PeerId peer_id,
                                    const std::uint8_t* data,
                                    std::size_t len)
{
    impl_->send(peer_id, data, len);
}

std::vector<ReceivedMessage> WebSocketClientTransport::poll()
{
    return impl_->poll();
}

void WebSocketClientTransport::accept_connections()
{
    impl_->accept_connections();
}

void WebSocketClientTransport::disconnect(PeerId peer_id)
{
    impl_->disconnect(peer_id);
}

std::vector<PeerId> WebSocketClientTransport::connected_peers() const
{
    return impl_->connected_peers();
}

TransportLinkState WebSocketClientTransport::link_state() const noexcept
{
    return impl_->link_state();
}

} // namespace og::sim
