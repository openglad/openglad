#include <openglad/gameplay/net_transport_inprocess.h>

#include <openglad/core/runtime_trace.h>
#include <openglad/gameplay/input_state_net.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/world_snapshot.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

struct TransportValidationFailure {
    std::string field;
    std::string expected_value;
    std::string actual_value;
};

template <typename T>
std::string transport_value_to_string(const T& value)
{
    if constexpr (std::is_same_v<T, bool>)
    {
        return value ? "true" : "false";
    }
    else if constexpr (std::is_enum_v<T>)
    {
        return std::format("{}", static_cast<int>(value));
    }
    else if constexpr (std::is_same_v<T, std::uint8_t> ||
                       std::is_same_v<T, std::int8_t> ||
                       std::is_same_v<T, char> ||
                       std::is_same_v<T, signed char> ||
                       std::is_same_v<T, unsigned char>)
    {
        return std::format("{}", static_cast<int>(value));
    }
    else
    {
        return std::format("{}", value);
    }
}

template <typename T>
bool compare_transport_value(std::string_view field,
                             const T& expected,
                             const T& actual,
                             TransportValidationFailure& failure)
{
    if (expected == actual)
        return true;

    failure.field = std::string(field);
    failure.expected_value = transport_value_to_string(expected);
    failure.actual_value = transport_value_to_string(actual);
    return false;
}

std::optional<TransportValidationFailure> find_first_input_difference(
    std::uint32_t expected_tick,
    const InputState& expected,
    std::uint32_t actual_tick,
    const InputState& actual)
{
    TransportValidationFailure failure;
    if (!compare_transport_value("tick", expected_tick, actual_tick, failure))
        return failure;
    if (!compare_transport_value("quit_requested", expected.quit_requested,
                                 actual.quit_requested, failure))
    {
        return failure;
    }
    if (!compare_transport_value("timer_wait_request",
                                 expected.timer_wait_request,
                                 actual.timer_wait_request,
                                 failure))
    {
        return failure;
    }

    for (int player = 0; player < MAX_PLAYERS; ++player)
    {
        for (int key = 0; key < NUM_INPUT_KEYS; ++key)
        {
            if (!compare_transport_value(
                    std::format("players[{}].held[{}]", player, key),
                    expected.players[player].held[key],
                    actual.players[player].held[key],
                    failure))
            {
                return failure;
            }

            if (!compare_transport_value(
                    std::format("players[{}].pressed[{}]", player, key),
                    expected.players[player].pressed[key],
                    actual.players[player].pressed[key],
                    failure))
            {
                return failure;
            }
        }

        // New Ability Select (protocol v22): a dropped belt byte must fail
        // the validator, not pass as an identical frame.
        if (!compare_transport_value(
                std::format("players[{}].belt_cast", player),
                expected.players[player].belt_cast,
                actual.players[player].belt_cast,
                failure))
        {
            return failure;
        }
    }

    return std::nullopt;
}

std::optional<TransportValidationFailure> find_first_event_batch_difference(
    const og::sim::SimEventBatch& expected,
    const og::sim::SimEventBatch& actual)
{
    TransportValidationFailure failure;
    if (!compare_transport_value("sequence", expected.sequence,
                                 actual.sequence, failure))
    {
        return failure;
    }
    if (!compare_transport_value("events.size", expected.events.size(),
                                 actual.events.size(), failure))
    {
        return failure;
    }

    for (std::size_t index = 0; index < expected.events.size(); ++index)
    {
        const og::sim::Event& expected_event = expected.events[index];
        const og::sim::Event& actual_event = actual.events[index];
        if (!compare_transport_value(std::format("events[{}].tick", index),
                                     expected_event.tick,
                                     actual_event.tick,
                                     failure))
        {
            return failure;
        }
        if (!compare_transport_value(std::format("events[{}].kind", index),
                                     expected_event.kind,
                                     actual_event.kind,
                                     failure))
        {
            return failure;
        }
        if (!compare_transport_value(std::format("events[{}].a", index),
                                     expected_event.a,
                                     actual_event.a,
                                     failure))
        {
            return failure;
        }
        if (!compare_transport_value(std::format("events[{}].b", index),
                                     expected_event.b,
                                     actual_event.b,
                                     failure))
        {
            return failure;
        }
        if (!compare_transport_value(std::format("events[{}].text", index),
                                     expected_event.text,
                                     actual_event.text,
                                     failure))
        {
            return failure;
        }
        // Protocol v24: a dropped level byte must fail the validator, not
        // land an interior level's event in the entry level.
        if (!compare_transport_value(std::format("events[{}].level", index),
                                     expected_event.level,
                                     actual_event.level,
                                     failure))
        {
            return failure;
        }
    }

    return std::nullopt;
}

bool dirty_mask_has_bit(const std::uint64_t* mask, std::uint8_t bit_index)
{
    return (mask[bit_index / 64] & (1ULL << (bit_index % 64))) != 0;
}

og::sim::EntitySnapshot normalize_delta_entity_for_comparison(
    const og::sim::EntitySnapshot& entity)
{
    og::sim::EntitySnapshot normalized;
    normalized.dirty_mask[0] = entity.dirty_mask[0];
    normalized.dirty_mask[1] = entity.dirty_mask[1];
    normalized.guy_id = entity.guy_id;
    normalized.entity_id = entity.entity_id;

    for (std::uint8_t bit = 0; bit < og::dirty::FIELD_COUNT; ++bit)
    {
        if (!dirty_mask_has_bit(normalized.dirty_mask, bit))
            continue;
        og::sim::copy_entity_field(normalized, entity, bit);
    }

    return normalized;
}

void normalize_delta_snapshot_for_comparison(og::sim::WorldSnapshot& snapshot)
{
    const auto normalize = [](std::vector<og::sim::EntitySnapshot>& entities) {
        for (auto& entity : entities)
            entity = normalize_delta_entity_for_comparison(entity);
    };

    normalize(snapshot.oblist);
    normalize(snapshot.fxlist);
    normalize(snapshot.weaplist);
}

[[noreturn]] void throw_validation_failure(std::string_view label,
                                           const TransportValidationFailure& failure)
{
    throw std::runtime_error(std::format(
        "{} round-trip mismatch at {}: expected {}, got {}",
        label,
        failure.field,
        failure.expected_value,
        failure.actual_value));
}

const char* runtime_trace_snapshot_kind(
    og::sim::TypedReceivedMessageKind kind)
{
    using Kind = og::sim::TypedReceivedMessageKind;
    switch (kind)
    {
    case Kind::Snapshot:
        return "keyframe";
    case Kind::DeltaSnapshot:
        return "delta";
    case Kind::Heartbeat:
        return "heartbeat";
    case Kind::SnapshotHashCheck:
        return "snapshot_hash";
    default:
        return "";
    }
}

// The validators read a message back the way the wire carries it: its
// frames (one message, or its parts) through a part receiver and the payload
// reader. A message the wire cannot carry (no frames: above the payload
// bound) gives nullptr, and the send delivers nothing, as on the wire.
std::shared_ptr<og::sim::WorldSnapshot> validate_snapshot_roundtrip(
    const std::shared_ptr<og::sim::WorldSnapshot>& snapshot,
    bool is_delta)
{
    const og::sim::MessageFrames frames =
        is_delta ? og::sim::delta_message_frames(*snapshot)
                 : og::sim::snapshot_message_frames(*snapshot);
    if (frames.empty())
        return nullptr;
    const og::sim::WholeMessage whole =
        og::sim::read_one_message(og::sim::join_frames(frames)).value();
    og::sim::WorldSnapshot decoded =
        is_delta ? og::sim::deserialize_delta_message_payload(whole.payload)
                 : og::sim::deserialize_snapshot_message_payload(whole.payload);

    const std::optional<og::sim::ReplayVerificationFailure> failure =
        [&]() -> std::optional<og::sim::ReplayVerificationFailure> {
            if (!is_delta)
            {
                return og::sim::find_first_snapshot_difference(snapshot->tick_count,
                                                               *snapshot,
                                                               decoded);
            }

            og::sim::WorldSnapshot expected = *snapshot;
            og::sim::WorldSnapshot actual = decoded;
            normalize_delta_snapshot_for_comparison(expected);
            normalize_delta_snapshot_for_comparison(actual);
            return og::sim::find_first_snapshot_difference(snapshot->tick_count,
                                                           expected,
                                                           actual);
        }();
    if (failure.has_value())
    {
        throw std::runtime_error(std::format(
            "{} round-trip mismatch at tick {} field {}: expected {}, got {}",
            is_delta ? "delta snapshot" : "snapshot",
            failure->tick,
            failure->field,
            failure->expected_value,
            failure->actual_value));
    }

    return std::make_shared<og::sim::WorldSnapshot>(std::move(decoded));
}

std::pair<std::shared_ptr<InputState>, std::uint32_t> validate_input_roundtrip(
    const std::shared_ptr<InputState>& input,
    std::uint32_t tick)
{
    const auto bytes = og::sim::serialize_input(tick, *input);
    const std::optional<og::sim::InputStateMessage> decoded =
        og::sim::deserialize_input_message(bytes);
    if (!decoded.has_value())
    {
        throw std::runtime_error("input round-trip failed to deserialize");
    }

    const std::optional<TransportValidationFailure> failure =
        find_first_input_difference(tick, *input,
                                    decoded->tick, decoded->input);
    if (failure.has_value())
        throw_validation_failure("input", *failure);

    return {
        std::make_shared<InputState>(decoded->input),
        decoded->tick,
    };
}

std::shared_ptr<og::sim::SimEventBatch> validate_event_batch_roundtrip(
    const std::shared_ptr<og::sim::SimEventBatch>& batch,
    bool game_flow)
{
    const og::sim::MessageFrames frames =
        game_flow ? og::sim::game_flow_event_batch_message_frames(*batch)
                  : og::sim::sim_event_batch_message_frames(*batch);
    if (frames.empty())
        return nullptr;
    const og::sim::WholeMessage whole =
        og::sim::read_one_message(og::sim::join_frames(frames)).value();
    og::sim::SimEventBatch decoded =
        game_flow
            ? og::sim::deserialize_game_flow_event_batch_message_payload(whole.payload)
            : og::sim::deserialize_sim_event_batch_message_payload(whole.payload);

    const std::optional<TransportValidationFailure> failure =
        find_first_event_batch_difference(*batch, decoded);
    if (failure.has_value())
    {
        throw_validation_failure(game_flow ? "game flow event batch"
                                           : "sim event batch",
                                 *failure);
    }

    return std::make_shared<og::sim::SimEventBatch>(std::move(decoded));
}

template <typename Message, typename SerializeFn, typename DeserializeFn>
std::shared_ptr<Message> validate_message_roundtrip(
    const std::shared_ptr<Message>& message,
    SerializeFn&& serialize_fn,
    DeserializeFn&& deserialize_fn,
    std::string_view label)
{
    const std::vector<std::uint8_t> bytes = serialize_fn(*message);
    const std::optional<Message> decoded =
        deserialize_fn(std::span<const std::uint8_t>(bytes.data(), bytes.size()));
    if (!decoded.has_value())
    {
        throw std::runtime_error(std::format(
            "{} round-trip failed to deserialize",
            label));
    }
    if (*decoded != *message)
    {
        throw std::runtime_error(std::format(
            "{} round-trip mismatch",
            label));
    }
    return std::make_shared<Message>(*decoded);
}

std::vector<std::uint8_t> copy_raw_bytes(const std::uint8_t* data, std::size_t len)
{
    if (data == nullptr || len == 0)
        return {};
    return std::vector<std::uint8_t>(data, data + len);
}

} // namespace

namespace og::sim {

#ifdef TESTING
#include "../../tests/coverage_internal/net_transport_inprocess_validation.inc"
#endif

std::shared_ptr<InProcessTransport> InProcessTransport::create_server()
{
    return create_server(Options{});
}

std::shared_ptr<InProcessTransport> InProcessTransport::create_server(
    const Options& options)
{
    return std::shared_ptr<InProcessTransport>(
        new InProcessTransport(true, 0, options));
}

InProcessTransport::LinkedPair InProcessTransport::create_linked_pair()
{
    return create_linked_pair(Options{});
}

InProcessTransport::LinkedPair InProcessTransport::create_linked_pair(
    const Options& options)
{
    LinkedPair pair;
    pair.server = create_server(options);
    pair.client = pair.server->create_client_transport();
    pair.peer_id = pair.client->local_peer_id();
    return pair;
}

std::shared_ptr<InProcessTransport> InProcessTransport::create_client_transport()
{
    if (!is_server_side_)
    {
        throw std::runtime_error(
            "InProcessTransport::create_client_transport requires a server transport");
    }

    PeerId assigned_peer_id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        assigned_peer_id = next_peer_id_++;
    }

    Options options;
    options.validate_serialization = validate_serialization_;
    auto client = std::shared_ptr<InProcessTransport>(
        new InProcessTransport(false, assigned_peer_id, options));

    attach_peer(assigned_peer_id, client);
    client->attach_peer(assigned_peer_id, shared_from_this());
    return client;
}

bool InProcessTransport::supports_typed_messages() const noexcept
{
    return true;
}

void InProcessTransport::send(PeerId peer_id,
                              const std::uint8_t* data,
                              std::size_t len)
{
    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    peer->enqueue_raw(peer_id, copy_raw_bytes(data, len));
}

void InProcessTransport::send_snapshot(PeerId peer_id,
                                       std::shared_ptr<WorldSnapshot> snapshot)
{
    if (!snapshot)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage message;
    message.peer_id = peer_id;
    message.kind = TypedReceivedMessageKind::Snapshot;
    message.snapshot = validate_serialization_
        ? validate_snapshot_roundtrip(snapshot, false)
        : std::move(snapshot);
    if (!message.snapshot)
        return;
    peer->enqueue_typed(std::move(message));
}

void InProcessTransport::send_delta_snapshot(
    PeerId peer_id,
    std::shared_ptr<WorldSnapshot> snapshot)
{
    if (!snapshot)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage message;
    message.peer_id = peer_id;
    message.kind = TypedReceivedMessageKind::DeltaSnapshot;
    message.snapshot = validate_serialization_
        ? validate_snapshot_roundtrip(snapshot, true)
        : std::move(snapshot);
    if (!message.snapshot)
        return;
    peer->enqueue_typed(std::move(message));
}

void InProcessTransport::send_input(PeerId peer_id,
                                    std::shared_ptr<InputState> input,
                                    std::uint32_t tick)
{
    if (!input)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage message;
    message.peer_id = peer_id;
    message.kind = TypedReceivedMessageKind::Input;
    if (validate_serialization_)
    {
        auto [validated_input, validated_tick] =
            validate_input_roundtrip(input, tick);
        message.input = std::move(validated_input);
        message.tick = validated_tick;
    }
    else
    {
        message.input = std::move(input);
        message.tick = tick;
    }
    peer->enqueue_typed(std::move(message));
}

void InProcessTransport::send_sim_event_batch(
    PeerId peer_id,
    std::shared_ptr<SimEventBatch> batch)
{
    if (!batch)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage message;
    message.peer_id = peer_id;
    message.kind = TypedReceivedMessageKind::SimEventBatch;
    message.event_batch = validate_serialization_
        ? validate_event_batch_roundtrip(batch, false)
        : std::move(batch);
    if (!message.event_batch)
        return;
    peer->enqueue_typed(std::move(message));
}

void InProcessTransport::send_game_flow_event_batch(
    PeerId peer_id,
    std::shared_ptr<SimEventBatch> batch)
{
    if (!batch)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage message;
    message.peer_id = peer_id;
    message.kind = TypedReceivedMessageKind::GameFlowEventBatch;
    message.event_batch = validate_serialization_
        ? validate_event_batch_roundtrip(batch, true)
        : std::move(batch);
    if (!message.event_batch)
        return;
    peer->enqueue_typed(std::move(message));
}

void InProcessTransport::send_lobby_message(
    PeerId peer_id,
    std::shared_ptr<LobbyMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::LobbyMessage;
    typed_message.lobby_message = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_lobby_message,
              deserialize_lobby_message,
              "lobby message")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_lobby_state(
    PeerId peer_id,
    std::shared_ptr<LobbyState> state)
{
    if (!state)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::LobbyState;
    typed_message.lobby_state = validate_serialization_
        ? validate_message_roundtrip(
              state,
              serialize_lobby_state_message,
              deserialize_lobby_state_message,
              "lobby state")
        : std::move(state);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_initial_setup(
    PeerId peer_id,
    std::shared_ptr<InitialSetupMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::InitialSetup;
    typed_message.initial_setup = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_initial_setup_message,
              deserialize_initial_setup_message,
              "initial setup")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_hello(
    PeerId peer_id,
    std::shared_ptr<HelloMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::Hello;
    typed_message.hello = validate_serialization_
        ? validate_message_roundtrip(
              message,
              [](const HelloMessage& value) {
                  const auto bytes = serialize_hello(value);
                  return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
              },
              deserialize_hello_message,
              "hello")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_client_ready(
    PeerId peer_id,
    std::shared_ptr<ClientReadyMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::ClientReady;
    typed_message.client_ready = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_client_ready_message,
              deserialize_client_ready_message,
              "client ready")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_keyframe_request(
    PeerId peer_id,
    std::shared_ptr<KeyframeRequestMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::KeyframeRequest;
    typed_message.keyframe_request = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_keyframe_request_message,
              deserialize_keyframe_request_message,
              "keyframe request")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_heartbeat(
    PeerId peer_id,
    std::shared_ptr<HeartbeatMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::Heartbeat;
    typed_message.heartbeat = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_heartbeat_message,
              deserialize_heartbeat_message,
              "heartbeat")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_exit_prompt_broadcast(
    PeerId peer_id,
    std::shared_ptr<ExitPromptBroadcastMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::ExitPromptBroadcast;
    typed_message.exit_prompt_broadcast = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_exit_prompt_broadcast_message,
              deserialize_exit_prompt_broadcast_message,
              "exit prompt broadcast")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_exit_prompt_response(
    PeerId peer_id,
    std::shared_ptr<ExitPromptResponseMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::ExitPromptResponse;
    typed_message.exit_prompt_response = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_exit_prompt_response_message,
              deserialize_exit_prompt_response_message,
              "exit prompt response")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_pause_broadcast(
    PeerId peer_id,
    std::shared_ptr<PauseBroadcastMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::PauseBroadcast;
    typed_message.pause_broadcast = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_pause_broadcast_message,
              deserialize_pause_broadcast_message,
              "pause broadcast")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_pause_response(
    PeerId peer_id,
    std::shared_ptr<PauseResponseMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::PauseResponse;
    typed_message.pause_response = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_pause_response_message,
              deserialize_pause_response_message,
              "pause response")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_control_change(
    PeerId peer_id,
    std::shared_ptr<ControlChangeMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::ControlChange;
    typed_message.control_change = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_control_change_message,
              deserialize_control_change_message,
              "control change")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_belt_change(
    PeerId peer_id,
    std::shared_ptr<BeltChangeMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::BeltChange;
    typed_message.belt_change = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_belt_change_message,
              deserialize_belt_change_message,
              "belt change")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

void InProcessTransport::send_snapshot_hash_check(
    PeerId peer_id,
    std::shared_ptr<SnapshotHashCheckMessage> message)
{
    if (!message)
        return;

    const std::shared_ptr<InProcessTransport> peer = resolve_peer(peer_id);
    TypedReceivedMessage typed_message;
    typed_message.peer_id = peer_id;
    typed_message.kind = TypedReceivedMessageKind::SnapshotHashCheck;
    typed_message.snapshot_hash_check = validate_serialization_
        ? validate_message_roundtrip(
              message,
              serialize_snapshot_hash_check_message,
              deserialize_snapshot_hash_check_message,
              "snapshot hash check")
        : std::move(message);
    peer->enqueue_typed(std::move(typed_message));
}

std::vector<ReceivedMessage> InProcessTransport::poll()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ReceivedMessage> drained = std::move(raw_messages_);
    raw_messages_.clear();
    if (!drained.empty())
    {
        og::runtime::emit_runtime_trace(
            og::runtime::make_runtime_trace_record(
                "inprocess_transport", "poll_raw_drained"));
    }
    return drained;
}

std::vector<TypedReceivedMessage> InProcessTransport::poll_typed()
{
    std::vector<ReceivedMessage> raw_drained;
    std::vector<TypedReceivedMessage> typed_drained;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        raw_drained = std::move(raw_messages_);
        raw_messages_.clear();
        typed_drained = std::move(typed_messages_);
        typed_messages_.clear();
    }

    // The raw frames are decoded outside the lock: the part receivers belong
    // to this poll thread, and dropping a departed peer's parts asks
    // connected_peers(), which takes the lock.
    std::vector<TypedReceivedMessage> drained;
    drained.reserve(typed_drained.size() + raw_drained.size());
    for (const ReceivedMessage& message : raw_drained)
    {
        if (std::optional<TypedReceivedMessage> typed = decode_incoming(message))
            drained.push_back(std::move(*typed));
    }
    drop_parts_of_departed_peers();

    drained.insert(drained.end(),
                   std::make_move_iterator(typed_drained.begin()),
                   std::make_move_iterator(typed_drained.end()));
    for (const TypedReceivedMessage& message : drained)
    {
        og::runtime::RuntimeTraceRecord trace =
            og::runtime::make_runtime_trace_record(
                "inprocess_transport", "poll_typed_drained");
        trace.snapshot_kind = runtime_trace_snapshot_kind(message.kind);
        if (message.snapshot)
            trace.tick = message.snapshot->tick_count;
        else if (message.snapshot_hash_check)
            trace.tick = message.snapshot_hash_check->tick;
        else if (message.input)
            trace.tick = message.tick;
        og::runtime::emit_runtime_trace(std::move(trace));
    }
    return drained;
}

void InProcessTransport::accept_connections()
{
    std::lock_guard<std::mutex> lock(mutex_);
    accepting_connections_ = true;
}

void InProcessTransport::disconnect(PeerId peer_id)
{
    std::shared_ptr<InProcessTransport> peer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = peers_.find(peer_id);
        if (it == peers_.end())
            return;
        peer = it->second.lock();
        peers_.erase(it);
    }

    if (peer)
        peer->detach_peer(peer_id);
}

std::vector<PeerId> InProcessTransport::connected_peers() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PeerId> peers;
    peers.reserve(peers_.size());
    for (const auto& [peer_id, peer] : peers_)
    {
        if (!peer.expired())
            peers.push_back(peer_id);
    }
    std::sort(peers.begin(), peers.end());
    return peers;
}

InProcessTransport::InProcessTransport(bool is_server_side,
                                       PeerId local_peer_id,
                                       const Options& options)
    : is_server_side_(is_server_side)
    , local_peer_id_(local_peer_id)
    , validate_serialization_(options.validate_serialization)
{
}

void InProcessTransport::attach_peer(
    PeerId peer_id,
    const std::shared_ptr<InProcessTransport>& peer_transport)
{
    std::lock_guard<std::mutex> lock(mutex_);
    peers_[peer_id] = peer_transport;
}

void InProcessTransport::detach_peer(PeerId peer_id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    peers_.erase(peer_id);
}

std::shared_ptr<InProcessTransport> InProcessTransport::resolve_peer(
    PeerId peer_id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = peers_.find(peer_id);
    if (it == peers_.end())
    {
        throw std::runtime_error(
            std::format("InProcessTransport peer {} is not connected", peer_id));
    }

    const std::shared_ptr<InProcessTransport> peer = it->second.lock();
    if (!peer)
    {
        throw std::runtime_error(
            std::format("InProcessTransport peer {} has expired", peer_id));
    }
    return peer;
}

void InProcessTransport::enqueue_raw(PeerId peer_id, std::vector<std::uint8_t> bytes)
{
    std::lock_guard<std::mutex> lock(mutex_);
    raw_messages_.push_back({peer_id, std::move(bytes)});
    og::runtime::emit_runtime_trace(
        og::runtime::make_runtime_trace_record(
            "inprocess_transport", "enqueue_raw"));
}

void InProcessTransport::enqueue_typed(TypedReceivedMessage message)
{
    og::runtime::RuntimeTraceRecord trace =
        og::runtime::make_runtime_trace_record(
            "inprocess_transport", "enqueue_typed");
    trace.snapshot_kind = runtime_trace_snapshot_kind(message.kind);
    if (message.snapshot)
        trace.tick = message.snapshot->tick_count;
    else if (message.snapshot_hash_check)
        trace.tick = message.snapshot_hash_check->tick;
    else if (message.input)
        trace.tick = message.tick;
    og::runtime::emit_runtime_trace(std::move(trace));

    std::lock_guard<std::mutex> lock(mutex_);
    typed_messages_.push_back(std::move(message));
}

} // namespace og::sim
