// A message too large for one 16-bit header travels in parts (net_transport.h,
// "Messages in parts"): the one sending rule (frame_message and the
// *_message_frames forms), the one receiving rule (MessagePartReceiver), the
// per-connection receivers inside the transports, and what each receiver of
// the game does with a broken sequence of parts.

#include <openglad/core/constants.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/net_transport_multiplex.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/world_snapshot.h>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../test_game_world_fixture.h"

namespace {

using og::sim::MessageFrames;
using og::sim::MessagePartReceiver;
using Step = og::sim::MessagePartReceiver::Step;

// A raw transport that records what it is handed and gives back what a test
// queues: every frame it polls goes through the base class's per-peer part
// receivers.
class RecordingTransport final : public og::sim::ITransport
{
public:
    void send(og::sim::PeerId peer_id, const std::uint8_t* data,
              std::size_t len) override
    {
        sent_.push_back({peer_id, std::vector<std::uint8_t>(data, data + len)});
    }

    std::vector<og::sim::ReceivedMessage> poll() override
    {
        return std::exchange(received_, {});
    }

    void accept_connections() override {}

    void disconnect(og::sim::PeerId peer_id) override
    {
        disconnected_.push_back(peer_id);
    }

    std::vector<og::sim::PeerId> connected_peers() const override
    {
        return connected_;
    }

    void set_connected_peers(std::vector<og::sim::PeerId> peers)
    {
        connected_ = std::move(peers);
    }

    // `link`: which link of the peer the frames come on (ReceivedMessage::link).
    void queue(og::sim::PeerId peer_id, const MessageFrames& frames,
               std::uint32_t link = 0)
    {
        for (const std::vector<std::uint8_t>& frame : frames)
            received_.push_back({peer_id, frame, link});
    }

    const std::vector<og::sim::ReceivedMessage>& sent() const { return sent_; }
    MessageFrames sent_frames() const
    {
        MessageFrames frames;
        for (const og::sim::ReceivedMessage& message : sent_)
            frames.push_back(message.data);
        return frames;
    }
    void clear_sent() { sent_.clear(); }
    const std::vector<og::sim::PeerId>& disconnected() const { return disconnected_; }

private:
    std::vector<og::sim::ReceivedMessage> sent_;
    std::vector<og::sim::ReceivedMessage> received_;
    std::vector<og::sim::PeerId> disconnected_;
    std::vector<og::sim::PeerId> connected_;
};

std::vector<std::uint8_t> noise(std::size_t size, std::uint32_t seed)
{
    std::vector<std::uint8_t> bytes(size);
    std::uint32_t state = seed | 1u;
    for (std::uint8_t& byte : bytes)
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        byte = static_cast<std::uint8_t>(state >> 24);
    }
    return bytes;
}

// A snapshot of `guys` guys, each named with 1000 random characters: its
// payload compresses to no less than about guys * 1000 bytes.
og::sim::WorldSnapshot snapshot_of_random_guys(std::size_t guys, std::uint32_t seed)
{
    og::sim::WorldSnapshot snapshot;
    snapshot.tick_count = 77u;
    for (std::size_t i = 0; i < guys; ++i)
    {
        og::sim::GuySnapshot guy;
        guy.guy_id = static_cast<std::int32_t>(i);
        const std::vector<std::uint8_t> name =
            noise(1000, seed + static_cast<std::uint32_t>(i) * 7919u);
        guy.name.assign(name.begin(), name.end());
        snapshot.guy_snapshots.push_back(std::move(guy));
    }
    return snapshot;
}

// A keyframe too large for one message (about 90 KB compressed).
og::sim::WorldSnapshot large_snapshot()
{
    return snapshot_of_random_guys(90, 11u);
}

// A batch of `count` events, each with a text of `text_size` characters.
og::sim::SimEventBatch event_batch(std::size_t count, std::size_t text_size,
                                   og::sim::EventKind kind)
{
    og::sim::SimEventBatch batch;
    batch.sequence = 5u;
    for (std::size_t i = 0; i < count; ++i)
    {
        og::sim::Event event;
        event.tick = 9u;
        event.kind = kind;
        event.a = static_cast<std::uint32_t>(i);
        event.text.assign(text_size, static_cast<char>('a' + static_cast<int>(i % 26)));
        batch.events.push_back(std::move(event));
    }
    return batch;
}

// The guys' names of a snapshot: what tells two of these snapshots apart.
std::vector<std::string> names(const og::sim::WorldSnapshot& snapshot)
{
    std::vector<std::string> result;
    for (const og::sim::GuySnapshot& guy : snapshot.guy_snapshots)
        result.push_back(guy.name);
    return result;
}

std::uint16_t stated_payload_length(const std::vector<std::uint8_t>& frame)
{
    og::sim::TransportEnvelope envelope;
    EXPECT_TRUE(og::sim::decode_transport_envelope(frame, envelope));
    return envelope.payload_length;
}

// A part frame built by hand: the header, carried type, index, count and
// `data`.
std::vector<std::uint8_t> part_frame(std::uint8_t carried_type, std::uint16_t index,
                                     std::uint16_t count,
                                     std::span<const std::uint8_t> data)
{
    std::vector<std::uint8_t> frame;
    og::sim::append_transport_header(
        frame, og::sim::kMessagePartMessageType,
        static_cast<std::uint16_t>(og::sim::kMessagePartFieldBytes + data.size()));
    frame.push_back(carried_type);
    frame.push_back(static_cast<std::uint8_t>(index & 0xffu));
    frame.push_back(static_cast<std::uint8_t>(index >> 8));
    frame.push_back(static_cast<std::uint8_t>(count & 0xffu));
    frame.push_back(static_cast<std::uint8_t>(count >> 8));
    frame.insert(frame.end(), data.begin(), data.end());
    return frame;
}

// Rewrites one u16 field of a part frame in place (its index at offset 5,
// its count at offset 7).
void set_u16(std::vector<std::uint8_t>& frame, std::size_t offset, std::uint16_t value)
{
    frame[offset] = static_cast<std::uint8_t>(value & 0xffu);
    frame[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}
inline constexpr std::size_t kIndexOffset = 5;
inline constexpr std::size_t kCountOffset = 7;
inline constexpr std::size_t kCarriedTypeOffset = 4;

std::vector<std::uint8_t> heartbeat_frame()
{
    return og::sim::serialize_heartbeat_message(og::sim::HeartbeatMessage{});
}

// The good keyframe in parts every malformed case is followed by.
MessageFrames good_keyframe_frames()
{
    MessageFrames frames = og::sim::snapshot_message_frames(large_snapshot());
    EXPECT_GE(frames.size(), 2u);
    return frames;
}

// What every receiver of a broken sequence must show, given the frames that
// break at their last one:
//   - the part receiver holds every frame before the last and answers Broken
//     to the last, holding nothing after it (the held parts are dropped);
//   - the next whole message is handled normally: an ordinary message passes
//     straight through, and a good keyframe in parts re-assembles;
//   - the game client treats the sequence as a malformed message from its
//     server (it drops the connection and keeps no baseline), and takes the
//     good keyframe that follows normally.
void expect_broken_sequence(const MessageFrames& broken)
{
    ASSERT_FALSE(broken.empty());
    {
        MessagePartReceiver receiver;
        for (std::size_t i = 0; i + 1 < broken.size(); ++i)
        {
            EXPECT_EQ(Step::Held, receiver.take(broken[i]).step) << "frame " << i;
        }
        EXPECT_EQ(Step::Broken, receiver.take(broken.back()).step);
        EXPECT_FALSE(receiver.holding()) << "a broken sequence drops the held parts";

        EXPECT_EQ(Step::Ordinary, receiver.take(heartbeat_frame()).step);
        const MessageFrames good = good_keyframe_frames();
        for (std::size_t i = 0; i + 1 < good.size(); ++i)
            EXPECT_EQ(Step::Held, receiver.take(good[i]).step);
        MessagePartReceiver::Taken whole = receiver.take(good.back());
        ASSERT_EQ(Step::Whole, whole.step);
        EXPECT_EQ(og::sim::kSnapshotMessageType, whole.message.type);
        EXPECT_EQ(names(large_snapshot()),
                  names(og::sim::deserialize_snapshot_message_payload(whole.message.payload)));
    }

    RecordingTransport transport;
    transport.set_connected_peers({7u});
    og::sim::GameClient client(transport, 7u);
    transport.queue(7u, broken);
    client.poll_messages();
    EXPECT_EQ((std::vector<og::sim::PeerId>{7u}), transport.disconnected())
        << "the client treats a broken sequence as a malformed message";
    EXPECT_FALSE(client.baseline().has_value());

    transport.queue(7u, good_keyframe_frames());
    client.poll_messages();
    ASSERT_TRUE(client.baseline().has_value())
        << "the next whole message is handled normally";
    EXPECT_EQ(77u, client.baseline()->tick_count);
    EXPECT_EQ(names(large_snapshot()),
              names(*client.baseline()));
    EXPECT_EQ((std::vector<og::sim::PeerId>{7u}), transport.disconnected());
}

} // namespace

// --- The sending rule -----------------------------------------------------

// A payload that fits one header is the one classic message, byte for byte:
// the header and the payload, as every message was before parts existed; and
// every *_message_frames form of an ordinary state is the single-message
// form's one message.
// Break: frame_message splitting payloads from 65,530 bytes (a full part's
// data) instead of from 65,536.
TEST(MessageParts, a_payload_that_fits_one_header_is_the_one_classic_message)
{
    const std::vector<std::uint8_t> payload = noise(og::sim::kMaxFramePayloadBytes, 3u);
    const MessageFrames frames =
        og::sim::frame_message(og::sim::kSnapshotMessageType, payload);
    ASSERT_EQ(1u, frames.size());
    std::vector<std::uint8_t> expected = {og::sim::kNetworkProtocolVersion,
                                          og::sim::kSnapshotMessageType, 0xffu, 0xffu};
    expected.insert(expected.end(), payload.begin(), payload.end());
    EXPECT_EQ(expected, frames.front());

    og::sim::WorldSnapshot ordinary;
    ordinary.tick_count = 12u;
    EXPECT_EQ((MessageFrames{og::sim::serialize_snapshot(ordinary)}),
              og::sim::snapshot_message_frames(ordinary));
    EXPECT_EQ((MessageFrames{og::sim::serialize_delta(ordinary)}),
              og::sim::delta_message_frames(ordinary));
    const og::sim::SimEventBatch batch =
        event_batch(3, 4, og::sim::EventKind::PlaySound);
    EXPECT_EQ((MessageFrames{og::sim::serialize_sim_event_batch(batch)}),
              og::sim::sim_event_batch_message_frames(batch));
    EXPECT_EQ((MessageFrames{og::sim::serialize_game_flow_event_batch(batch)}),
              og::sim::game_flow_event_batch_message_frames(batch));
}

// A larger payload travels in parts, in order: each a MessagePart carrying
// the whole message's type, its index and the count, every part but the
// last full (65,530 bytes of data, the largest payload one header states),
// and the parts re-assemble into the payload.
// Break: frame_message leaving the payload's last byte out of the last part
// (the re-assembled payload is short).
TEST(MessageParts, a_larger_payload_travels_in_full_parts_that_reassemble)
{
    for (const std::size_t size :
         {og::sim::kMaxFramePayloadBytes + 1, 2 * og::sim::kMessagePartDataBytes,
          2 * og::sim::kMessagePartDataBytes + 7})
    {
        SCOPED_TRACE(size);
        const std::vector<std::uint8_t> payload = noise(size, 5u);
        const MessageFrames frames =
            og::sim::frame_message(og::sim::kDeltaSnapshotMessageType, payload);
        const std::size_t count =
            (size + og::sim::kMessagePartDataBytes - 1) / og::sim::kMessagePartDataBytes;
        ASSERT_EQ(count, frames.size());

        MessagePartReceiver receiver;
        for (std::size_t i = 0; i < frames.size(); ++i)
        {
            const std::vector<std::uint8_t>& frame = frames[i];
            EXPECT_EQ(og::sim::kMessagePartMessageType, frame[1]);
            EXPECT_EQ(og::sim::kTransportHeaderSize + stated_payload_length(frame),
                      frame.size());
            EXPECT_LE(stated_payload_length(frame), og::sim::kMaxFramePayloadBytes);
            EXPECT_EQ(og::sim::kDeltaSnapshotMessageType, frame[kCarriedTypeOffset]);
            EXPECT_EQ(i, static_cast<std::size_t>(frame[5] | (frame[6] << 8)));
            EXPECT_EQ(count, static_cast<std::size_t>(frame[7] | (frame[8] << 8)));
            if (i + 1 < frames.size())
            {
                EXPECT_EQ(og::sim::kMaxFramePayloadBytes, stated_payload_length(frame));
                EXPECT_EQ(Step::Held, receiver.take(frame).step);
            }
        }
        MessagePartReceiver::Taken whole = receiver.take(frames.back());
        ASSERT_EQ(Step::Whole, whole.step);
        EXPECT_EQ(og::sim::kDeltaSnapshotMessageType, whole.message.type);
        EXPECT_EQ(payload, whole.message.payload);
        EXPECT_FALSE(receiver.holding());
    }
}

// The part count's bound is what the payload bound allows: a payload of
// exactly kMaxMessagePayloadBytes takes kMaxMessageParts parts and arrives;
// one byte more is refused (no message at all), and so is a payload that
// needs parts whose type may not travel in them.
// Break: frame_message without its payload bound (it sends 65 parts of a
// payload the receiver refuses).
// Break: can_travel_in_parts answering true for an initial setup.
TEST(MessageParts, a_payload_above_the_bound_or_of_a_type_that_cannot_travel_in_parts_is_not_sent)
{
    EXPECT_EQ(65u, og::sim::kMaxMessageParts);
    EXPECT_GE(og::sim::kMaxMessageParts * og::sim::kMessagePartDataBytes,
              og::sim::kMaxMessagePayloadBytes);
    EXPECT_LT((og::sim::kMaxMessageParts - 1) * og::sim::kMessagePartDataBytes,
              og::sim::kMaxMessagePayloadBytes);

    const std::vector<std::uint8_t> at_bound = noise(og::sim::kMaxMessagePayloadBytes, 9u);
    const MessageFrames frames =
        og::sim::frame_message(og::sim::kSimEventBatchMessageType, at_bound);
    ASSERT_EQ(og::sim::kMaxMessageParts, frames.size());
    const std::optional<og::sim::WholeMessage> whole =
        og::sim::read_one_message(og::sim::join_frames(frames));
    ASSERT_TRUE(whole.has_value());
    EXPECT_EQ(at_bound, whole->payload);

    const std::vector<std::uint8_t> above = noise(og::sim::kMaxMessagePayloadBytes + 1, 9u);
    EXPECT_TRUE(og::sim::frame_message(og::sim::kSimEventBatchMessageType, above).empty());

    const std::vector<std::uint8_t> setup = noise(og::sim::kMaxFramePayloadBytes + 1, 2u);
    EXPECT_FALSE(og::sim::can_travel_in_parts(og::sim::kInitialSetupMessageType));
    EXPECT_TRUE(og::sim::frame_message(og::sim::kInitialSetupMessageType, setup).empty());
    const std::vector<std::uint8_t> fits = noise(og::sim::kMaxFramePayloadBytes, 2u);
    EXPECT_EQ(1u, og::sim::frame_message(og::sim::kInitialSetupMessageType, fits).size());
    for (const std::uint8_t type :
         {og::sim::kSnapshotMessageType, og::sim::kDeltaSnapshotMessageType,
          og::sim::kSimEventBatchMessageType, og::sim::kGameFlowEventBatchMessageType,
          og::sim::kStagedMatchKeyframeMessageType})
    {
        EXPECT_TRUE(og::sim::can_travel_in_parts(type)) << static_cast<int>(type);
    }
    EXPECT_FALSE(og::sim::can_travel_in_parts(og::sim::kMessagePartMessageType));
}

// Stored frames (a staged keyframe's inner bytes, a replay's first keyframe)
// read back as one whole message, classic or in parts, and as nothing when
// they hold anything else: more than one message, a cut-off sequence, a frame
// whose header states more bytes than follow, a foreign protocol byte, a
// broken sequence, or nothing at all.
// Break: read_one_message returning the first whole message without checking
// that it ends the bytes.
TEST(MessageParts, stored_frames_read_back_as_one_whole_message_and_nothing_more)
{
    const std::vector<std::uint8_t> classic = heartbeat_frame();
    const std::optional<og::sim::WholeMessage> heartbeat = og::sim::read_one_message(classic);
    ASSERT_TRUE(heartbeat.has_value());
    EXPECT_EQ(og::sim::kHeartbeatMessageType, heartbeat->type);
    EXPECT_EQ(std::vector<std::uint8_t>(classic.begin() + 4, classic.end()),
              heartbeat->payload);

    const MessageFrames parts = good_keyframe_frames();
    const std::vector<std::uint8_t> joined = og::sim::join_frames(parts);
    const std::optional<og::sim::WholeMessage> keyframe = og::sim::read_one_message(joined);
    ASSERT_TRUE(keyframe.has_value());
    EXPECT_EQ(og::sim::kSnapshotMessageType, keyframe->type);
    EXPECT_EQ(names(large_snapshot()),
              names(og::sim::deserialize_snapshot_frames(joined)));

    std::vector<std::uint8_t> two = joined;
    two.insert(two.end(), classic.begin(), classic.end());
    EXPECT_FALSE(og::sim::read_one_message(two).has_value());
    std::vector<std::uint8_t> classic_twice = classic;
    classic_twice.insert(classic_twice.end(), classic.begin(), classic.end());
    EXPECT_FALSE(og::sim::read_one_message(classic_twice).has_value());

    const std::vector<std::uint8_t> cut_off =
        og::sim::join_frames(MessageFrames(parts.begin(), parts.end() - 1));
    EXPECT_FALSE(og::sim::read_one_message(cut_off).has_value());
    EXPECT_THROW((void)og::sim::deserialize_snapshot_frames(cut_off), std::runtime_error);
    EXPECT_FALSE(og::sim::read_one_message(
                     std::span<const std::uint8_t>(classic).first(classic.size() - 1))
                     .has_value());
    std::vector<std::uint8_t> foreign = classic;
    foreign[0] = static_cast<std::uint8_t>(og::sim::kNetworkProtocolVersion + 1);
    EXPECT_FALSE(og::sim::read_one_message(foreign).has_value());
    const std::vector<std::uint8_t> restart =
        og::sim::join_frames(MessageFrames{parts[0], parts[0]});
    EXPECT_FALSE(og::sim::read_one_message(restart).has_value());
    EXPECT_FALSE(og::sim::read_one_message({}).has_value());
    EXPECT_THROW((void)og::sim::deserialize_snapshot_frames(classic), std::runtime_error)
        << "a whole message that is no keyframe is no stored keyframe";
}

// --- The receiving rule: each broken sequence ------------------------------

// A part whose index is not the next one.
// Break: MessagePartReceiver::take not comparing a held sequence's index.
TEST(MessageParts, a_part_whose_index_is_not_the_next_one_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    std::vector<std::uint8_t> skipped = good[1];
    set_u16(skipped, kIndexOffset, 2);
    expect_broken_sequence({good[0], skipped});
    expect_broken_sequence({good[1]}); // a sequence that starts past index 0
}

// A part whose count is not the first part's: a later part that counts more,
// and a last part that counts fewer than the first part said.
// Break: MessagePartReceiver::take not comparing a held sequence's count (the
// recounted last part completes the message).
TEST(MessageParts, a_part_whose_count_is_not_the_first_parts_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    std::vector<std::uint8_t> recounted = good[1];
    set_u16(recounted, kCountOffset, static_cast<std::uint16_t>(good.size() + 1));
    expect_broken_sequence({good[0], recounted});
    std::vector<std::uint8_t> first_counts_more = good[0];
    set_u16(first_counts_more, kCountOffset, static_cast<std::uint16_t>(good.size() + 1));
    expect_broken_sequence({first_counts_more, good[1]});
}

// A part whose carried type is not the first part's.
// Break: MessagePartReceiver::take not comparing a held sequence's carried
// type.
TEST(MessageParts, a_part_whose_carried_type_is_not_the_first_parts_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    std::vector<std::uint8_t> retyped = good[1];
    retyped[kCarriedTypeOffset] = og::sim::kDeltaSnapshotMessageType;
    expect_broken_sequence({good[0], retyped});
}

// A part carrying a type that may not travel in parts.
// Break: MessagePartReceiver::take without can_travel_in_parts.
TEST(MessageParts, a_part_carrying_a_type_that_may_not_travel_in_parts_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    std::vector<std::uint8_t> setup = good[0];
    setup[kCarriedTypeOffset] = og::sim::kInitialSetupMessageType;
    expect_broken_sequence({setup});
    std::vector<std::uint8_t> nested = good[0];
    nested[kCarriedTypeOffset] = og::sim::kMessagePartMessageType;
    expect_broken_sequence({nested});
}

// A count of 0 or 1, or above the bound.
// Break: MessagePartReceiver::take accepting a count of 1 (a one-part message
// a classic message carries).
// Break: MessagePartReceiver::take without its kMaxMessageParts bound.
TEST(MessageParts, a_part_count_below_two_or_above_the_bound_breaks_the_sequence)
{
    const std::vector<std::uint8_t> data = noise(og::sim::kMessagePartDataBytes, 4u);
    for (const std::uint16_t count :
         {std::uint16_t{0}, std::uint16_t{1},
          static_cast<std::uint16_t>(og::sim::kMaxMessageParts + 1)})
    {
        SCOPED_TRACE(count);
        expect_broken_sequence({part_frame(og::sim::kSnapshotMessageType, 0, count, data)});
    }
}

// A part other than the last that is not full.
// Break: MessagePartReceiver::take accepting a short part before the last.
TEST(MessageParts, a_part_before_the_last_that_is_not_full_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    const std::vector<std::uint8_t> short_data =
        noise(og::sim::kMessagePartDataBytes - 1, 6u);
    expect_broken_sequence({part_frame(og::sim::kSnapshotMessageType, 0,
                                       static_cast<std::uint16_t>(good.size()),
                                       short_data)});
}

// Any other message while parts are held.
// Break: MessagePartReceiver::take passing an ordinary message through while
// it holds parts.
TEST(MessageParts, another_message_while_parts_are_held_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    expect_broken_sequence({good[0], heartbeat_frame()});
    std::vector<std::uint8_t> foreign = heartbeat_frame();
    foreign[0] = static_cast<std::uint8_t>(og::sim::kNetworkProtocolVersion + 1);
    expect_broken_sequence({good[0], foreign});
}

// Re-assembled bytes above the payload bound: kMaxMessageParts full parts
// hold more than kMaxMessagePayloadBytes, and the part that crosses it breaks
// the sequence.
// Break: MessagePartReceiver::take without its re-assembled payload bound.
TEST(MessageParts, reassembled_bytes_above_the_bound_break_the_sequence)
{
    const std::vector<std::uint8_t> data = noise(og::sim::kMessagePartDataBytes, 8u);
    const auto count = static_cast<std::uint16_t>(og::sim::kMaxMessageParts);
    const std::size_t crossing =
        og::sim::kMaxMessagePayloadBytes / og::sim::kMessagePartDataBytes;
    ASSERT_LT(crossing, og::sim::kMaxMessageParts);
    MessageFrames frames;
    for (std::size_t index = 0; index <= crossing; ++index)
    {
        frames.push_back(part_frame(og::sim::kSnapshotMessageType,
                                    static_cast<std::uint16_t>(index), count, data));
    }
    expect_broken_sequence(frames);
}

// A part too short for its own fields, or whose header states another length
// than the frame holds (a last part, which may be short, cut by a byte).
// Break: MessagePartReceiver::take not comparing a part's length with its
// header's (the cut last part completes a short payload).
TEST(MessageParts, a_part_too_short_for_its_fields_breaks_the_sequence)
{
    const MessageFrames good = good_keyframe_frames();
    std::vector<std::uint8_t> stub;
    og::sim::append_transport_header(stub, og::sim::kMessagePartMessageType, 4);
    stub.insert(stub.end(), {og::sim::kSnapshotMessageType, 1, 0, 2});
    expect_broken_sequence({good[0], stub});
    std::vector<std::uint8_t> long_header = good[0];
    long_header.pop_back();
    expect_broken_sequence({long_header});
    std::vector<std::uint8_t> cut_last = good.back();
    cut_last.pop_back();
    expect_broken_sequence({good[0], cut_last});
}

// --- The other receivers ----------------------------------------------------

// The game server treats a client's broken sequence as it treats any
// malformed message: it disconnects that peer, and another peer's ordinary
// message is handled.
// Break: ITransport::decode_incoming answering nothing (instead of Malformed)
// for a broken sequence.
TEST(MessageParts, the_server_disconnects_a_peer_whose_parts_break)
{
    TestGameWorld fixture;
    RecordingTransport transport;
    og::sim::GameServer server(fixture.world(), fixture.events, transport);
    transport.set_connected_peers({7u, 8u});
    server.poll_incoming_messages();

    const MessageFrames good = good_keyframe_frames();
    transport.queue(7u, {good[0], heartbeat_frame()});
    transport.queue(8u, {heartbeat_frame()});
    server.poll_incoming_messages();
    EXPECT_EQ((std::vector<og::sim::PeerId>{7u}), transport.disconnected());
    ASSERT_EQ(1u, server.last_polled_messages().size());
    EXPECT_EQ(8u, server.last_polled_messages().front().peer_id);
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Heartbeat,
              server.last_polled_messages().front().kind);
}

// The lobby server treats a broken sequence as a malformed message: it
// disconnects that peer, and another peer's join is handled.
// Break: LobbyServer's poll dropping Malformed messages without marking
// their peer.
TEST(MessageParts, the_lobby_server_disconnects_a_peer_whose_parts_break)
{
    RecordingTransport transport;
    og::sim::LobbyServer server(transport);
    server.connect_client(11u);
    server.connect_client(22u);

    og::sim::LobbyCharacterData character;
    character.guy_id = 200;
    character.name = "Kept Guy";
    character.family = FAMILY_ARCHER;
    character.strength = 10;
    character.dexterity = 11;
    character.constitution = 12;
    character.intelligence = 13;
    character.armor = 14;
    character.level = 3;
    og::sim::LobbyPlayer player;
    player.name = "Kept";
    player.character_slots.push_back({.slot_index = 0u, .character = character});
    og::sim::LobbyMessage join;
    join.payload = og::sim::LobbyJoinMessage{.player = std::move(player), .request_id = 0};

    const MessageFrames good = good_keyframe_frames();
    transport.queue(11u, {good[0], good[0]});
    transport.queue(22u, {og::sim::serialize_lobby_message(join)});
    server.poll_incoming_messages();
    EXPECT_EQ((std::vector<og::sim::PeerId>{11u}), transport.disconnected());
    ASSERT_EQ(1u, server.state().players.size());
    EXPECT_EQ("Kept", server.state().players.front().name);
}

// A lobby client drops a broken sequence (as it drops every malformed
// message) and takes the staged keyframe in parts that follows it whole.
// Break: poll_lobby_bound_messages keeping Malformed messages.
TEST(MessageParts, a_lobby_client_drops_broken_parts_and_takes_the_next_staged_keyframe)
{
    og::sim::StagedMatchKeyframeMessage staged;
    staged.stage_generation = 4u;
    staged.snapshot_bytes = og::sim::join_frames(good_keyframe_frames());
    const MessageFrames staged_frames =
        og::sim::staged_match_keyframe_message_frames(staged);
    ASSERT_GE(staged_frames.size(), 2u) << "the staged keyframe needs parts itself";
    EXPECT_TRUE(og::sim::serialize_staged_match_keyframe_message(staged).empty())
        << "the single-message form refuses a keyframe that needs parts";

    RecordingTransport transport;
    transport.queue(1u, {staged_frames[0], staged_frames[0]});
    transport.queue(1u, staged_frames);
    const std::vector<og::sim::TypedReceivedMessage> messages =
        og::sim::poll_lobby_bound_messages(transport);
    ASSERT_EQ(1u, messages.size());
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::StagedMatchKeyframe, messages[0].kind);
    ASSERT_NE(nullptr, messages[0].staged_match_keyframe);
    EXPECT_EQ(staged, *messages[0].staged_match_keyframe);
    EXPECT_EQ(names(large_snapshot()),
              names(og::sim::deserialize_snapshot_frames(
                  messages[0].staged_match_keyframe->snapshot_bytes)));
}

// A multiplexed raw endpoint's frames go through the multiplex's part
// receivers under the public peer id.
// Break: MultiplexTransport::poll_typed decoding a raw endpoint's frames one
// by one (each part arrives Malformed).
TEST(MessageParts, a_multiplex_reassembles_parts_from_a_raw_endpoint)
{
    auto endpoint = std::make_shared<RecordingTransport>();
    endpoint->set_connected_peers({5u});
    og::sim::MultiplexTransport multiplex({endpoint});
    endpoint->queue(5u, good_keyframe_frames());
    const std::vector<og::sim::TypedReceivedMessage> messages = multiplex.poll_typed();
    ASSERT_EQ(1u, messages.size());
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Snapshot, messages[0].kind);
    EXPECT_NE(0u, messages[0].peer_id);
    ASSERT_NE(nullptr, messages[0].snapshot);
    EXPECT_EQ(names(large_snapshot()),
              names(*messages[0].snapshot));
}

// --- Lost links and departed peers ---------------------------------------------

// Parts cut off by a lost link are dropped and the next link starts clean: the
// client holds the first part of a keyframe, its link to the server drops and
// is made again within one poll (the server keeps its peer id), and the
// keyframe sent again on the new link reaches the client whole. The client
// keeps its connection and holds nothing afterwards.
// Break: ITransport::decode_incoming continuing held parts whatever link a
// frame came on (the new first part breaks the old sequence: Malformed, and
// the client drops the connection).
TEST(MessageParts, parts_cut_off_by_a_lost_link_are_dropped_and_the_next_link_starts_clean)
{
    const MessageFrames good = good_keyframe_frames();
    RecordingTransport transport;
    transport.set_connected_peers({7u});
    og::sim::GameClient client(transport, 7u);
    transport.queue(7u, {good[0]}, 1u);
    transport.queue(7u, good, 2u);
    client.poll_messages();
    EXPECT_TRUE(transport.disconnected().empty())
        << "the first part on the new link is no broken sequence";
    ASSERT_TRUE(client.baseline().has_value());
    EXPECT_EQ(names(large_snapshot()), names(*client.baseline()));
    EXPECT_EQ(0u, transport.peers_in_mid_message());
}

// A peer that leaves in the middle of a message leaves no parts behind, while
// a peer still connected keeps its held parts from one poll to the next and
// its message arrives whole.
// Break: ITransport::poll_typed not dropping a departed peer's parts (peer 7's
// first part stays held after it left).
TEST(MessageParts, a_peer_that_leaves_in_the_middle_of_a_message_leaves_no_parts_behind)
{
    const MessageFrames good = good_keyframe_frames();
    RecordingTransport transport;
    transport.set_connected_peers({7u, 8u});
    transport.queue(7u, {good[0]});
    transport.queue(8u, {good[0]});
    EXPECT_TRUE(og::sim::poll_decoded_messages(transport).empty());
    EXPECT_EQ(2u, transport.peers_in_mid_message());

    transport.set_connected_peers({8u});
    EXPECT_TRUE(og::sim::poll_decoded_messages(transport).empty());
    EXPECT_EQ(1u, transport.peers_in_mid_message()) << "peer 7 left: its part is dropped";

    transport.queue(8u, MessageFrames(good.begin() + 1, good.end()));
    const std::vector<og::sim::TypedReceivedMessage> messages =
        og::sim::poll_decoded_messages(transport);
    ASSERT_EQ(1u, messages.size());
    EXPECT_EQ(8u, messages[0].peer_id);
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Snapshot, messages[0].kind);
    ASSERT_NE(nullptr, messages[0].snapshot);
    EXPECT_EQ(names(large_snapshot()), names(*messages[0].snapshot));
    EXPECT_EQ(0u, transport.peers_in_mid_message());
}

// The in-process and multiplexed transports, which read raw frames through
// their own part receivers, keep nothing of a peer that sent the first part of
// a message and left; while it was connected, its part was held.
// Break: InProcessTransport::poll_typed not dropping a departed peer's parts.
// Break: MultiplexTransport::poll_typed not dropping a departed peer's parts.
TEST(MessageParts, in_process_and_multiplexed_transports_keep_no_parts_of_a_departed_peer)
{
    const MessageFrames good = good_keyframe_frames();

    og::sim::InProcessTransport::LinkedPair pair =
        og::sim::InProcessTransport::create_linked_pair();
    pair.client->send(pair.peer_id, good[0].data(), good[0].size());
    EXPECT_TRUE(pair.server->poll_typed().empty());
    EXPECT_EQ(1u, pair.server->peers_in_mid_message());
    pair.client->disconnect(pair.peer_id);
    EXPECT_TRUE(pair.server->connected_peers().empty());
    EXPECT_TRUE(pair.server->poll_typed().empty());
    EXPECT_EQ(0u, pair.server->peers_in_mid_message());

    auto endpoint = std::make_shared<RecordingTransport>();
    endpoint->set_connected_peers({5u});
    og::sim::MultiplexTransport multiplex({endpoint});
    endpoint->queue(5u, {good[0]});
    EXPECT_TRUE(multiplex.poll_typed().empty());
    EXPECT_EQ(1u, multiplex.peers_in_mid_message());
    endpoint->set_connected_peers({});
    EXPECT_TRUE(multiplex.poll_typed().empty());
    EXPECT_EQ(0u, multiplex.peers_in_mid_message());
}

// A re-assembled message that does not read (here a staged keyframe whose
// inner length is short, and a keyframe whose compressed bytes are noise) is
// a malformed message, as its classic form would be.
// Break: decode_whole_message letting a reader's error escape (a throwing
// reader escapes the poll).
TEST(MessageParts, a_reassembled_message_that_does_not_read_is_malformed)
{
    for (const std::uint8_t type :
         {og::sim::kSnapshotMessageType, og::sim::kStagedMatchKeyframeMessageType})
    {
        SCOPED_TRACE(static_cast<int>(type));
        RecordingTransport transport;
        transport.queue(3u, og::sim::frame_message(
                                type, noise(og::sim::kMaxFramePayloadBytes + 10, 12u)));
        const std::vector<og::sim::TypedReceivedMessage> messages =
            og::sim::poll_decoded_messages(transport);
        ASSERT_EQ(1u, messages.size());
        EXPECT_EQ(og::sim::TypedReceivedMessageKind::Malformed, messages[0].kind);
        EXPECT_EQ(3u, messages[0].peer_id);
    }
}

// --- The sends ----------------------------------------------------------------

// Every default send of the five kinds hands a large message to the transport
// in parts, back to back, and a raw receiver reads each back whole, in order.
// Break: ITransport::send_snapshot sending only the first frame.
TEST(MessageParts, the_default_sends_hand_a_large_message_over_in_parts_back_to_back)
{
    const og::sim::WorldSnapshot snapshot = large_snapshot();
    const og::sim::SimEventBatch sim_batch =
        event_batch(3000, 8, og::sim::EventKind::PlaySound);
    const og::sim::SimEventBatch flow_batch =
        event_batch(3000, 8, og::sim::EventKind::Notification);
    og::sim::StagedMatchKeyframeMessage staged;
    staged.stage_generation = 2u;
    staged.snapshot_bytes = noise(og::sim::kMaxStagedInnerMessageBytes + 1, 21u);

    RecordingTransport sender;
    sender.send_snapshot(9u, std::make_shared<og::sim::WorldSnapshot>(snapshot));
    sender.send_delta_snapshot(9u, std::make_shared<og::sim::WorldSnapshot>(snapshot));
    sender.send_sim_event_batch(9u, std::make_shared<og::sim::SimEventBatch>(sim_batch));
    sender.send_game_flow_event_batch(
        9u, std::make_shared<og::sim::SimEventBatch>(flow_batch));
    sender.send_staged_match_keyframe(
        9u, std::make_shared<og::sim::StagedMatchKeyframeMessage>(staged));

    MessageFrames expected;
    for (const MessageFrames& frames :
         {og::sim::snapshot_message_frames(snapshot), og::sim::delta_message_frames(snapshot),
          og::sim::sim_event_batch_message_frames(sim_batch),
          og::sim::game_flow_event_batch_message_frames(flow_batch),
          og::sim::staged_match_keyframe_message_frames(staged)})
    {
        EXPECT_GE(frames.size(), 2u);
        expected.insert(expected.end(), frames.begin(), frames.end());
    }
    EXPECT_EQ(expected, sender.sent_frames());
    for (const og::sim::ReceivedMessage& sent : sender.sent())
    {
        EXPECT_EQ(9u, sent.peer_id);
        EXPECT_EQ(og::sim::kMessagePartMessageType, sent.data[1]);
    }

    RecordingTransport receiver;
    receiver.queue(1u, sender.sent_frames());
    const std::vector<og::sim::TypedReceivedMessage> messages =
        og::sim::poll_decoded_messages(receiver);
    ASSERT_EQ(5u, messages.size());
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Snapshot, messages[0].kind);
    EXPECT_EQ(names(snapshot),
              names(*messages[0].snapshot));
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::DeltaSnapshot, messages[1].kind);
    EXPECT_EQ(names(snapshot),
              names(*messages[1].snapshot));
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::SimEventBatch, messages[2].kind);
    EXPECT_EQ(sim_batch.events.size(), messages[2].event_batch->events.size());
    EXPECT_EQ(sim_batch.events.back().text, messages[2].event_batch->events.back().text);
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::GameFlowEventBatch, messages[3].kind);
    EXPECT_EQ(flow_batch.events.size(), messages[3].event_batch->events.size());
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::StagedMatchKeyframe, messages[4].kind);
    EXPECT_EQ(staged, *messages[4].staged_match_keyframe);
}

// A message whose payload is above the bound is sent by no send path: the
// default sends log it and send nothing, the in-process transport's validator
// delivers nothing (as the wire would), and a replay refuses to store such a
// first keyframe.
// Break: the in-process validator delivering a keyframe it could not frame
// (the typed path hands over what the wire refuses).
TEST(MessageParts, a_message_above_the_bound_is_sent_by_no_send_path)
{
    const og::sim::WorldSnapshot huge = snapshot_of_random_guys(4300, 31u);
    ASSERT_GT(og::sim::snapshot_payload_size(huge), og::sim::kMaxMessagePayloadBytes);
    const og::sim::SimEventBatch huge_batch =
        event_batch(4096, 1024, og::sim::EventKind::Notification);
    og::sim::StagedMatchKeyframeMessage huge_staged;
    huge_staged.snapshot_bytes = noise(og::sim::kMaxStagedKeyframeInnerBytes + 1, 1u);
    EXPECT_TRUE(og::sim::snapshot_message_frames(huge).empty());
    EXPECT_TRUE(og::sim::delta_message_frames(huge).empty());
    EXPECT_TRUE(og::sim::sim_event_batch_message_frames(huge_batch).empty());
    EXPECT_TRUE(og::sim::staged_match_keyframe_message_frames(huge_staged).empty());
    EXPECT_THROW((void)og::sim::serialize_snapshot(huge), std::runtime_error);

    RecordingTransport transport;
    testing::internal::CaptureStderr();
    transport.send_snapshot(9u, std::make_shared<og::sim::WorldSnapshot>(huge));
    transport.send_delta_snapshot(9u, std::make_shared<og::sim::WorldSnapshot>(huge));
    transport.send_sim_event_batch(9u, std::make_shared<og::sim::SimEventBatch>(huge_batch));
    transport.send_game_flow_event_batch(
        9u, std::make_shared<og::sim::SimEventBatch>(huge_batch));
    transport.send_staged_match_keyframe(
        9u, std::make_shared<og::sim::StagedMatchKeyframeMessage>(huge_staged));
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_TRUE(transport.sent().empty());
    EXPECT_NE(std::string::npos, log.find("transport_message_too_large kind=snapshot peer=9"));
    EXPECT_NE(std::string::npos, log.find("transport_message_too_large kind=staged keyframe"));

    og::sim::InProcessTransport::Options options;
    options.validate_serialization = true;
    og::sim::InProcessTransport::LinkedPair pair =
        og::sim::InProcessTransport::create_linked_pair(options);
    pair.server->send_snapshot(pair.peer_id, std::make_shared<og::sim::WorldSnapshot>(huge));
    pair.server->send_delta_snapshot(pair.peer_id,
                                     std::make_shared<og::sim::WorldSnapshot>(huge));
    pair.server->send_sim_event_batch(
        pair.peer_id, std::make_shared<og::sim::SimEventBatch>(huge_batch));
    pair.server->send_game_flow_event_batch(
        pair.peer_id, std::make_shared<og::sim::SimEventBatch>(huge_batch));
    EXPECT_TRUE(pair.client->poll_typed().empty());

    og::sim::ReplayHeader header;
    header.campaign_id = "test";
    EXPECT_THROW((void)og::sim::serialize_replay(header, huge, {}), std::runtime_error);
}

// A batch of more events than a reader takes is sent by no send path, however
// small its payload: the frame forms give nothing for kMaxEventBatchEvents + 1
// events, and for kMaxEventBatchEvents the message (in parts) a reader takes
// whole.
// Break: event_batch_frames without its event count bound (a batch goes out
// that every reader refuses).
TEST(MessageParts, a_batch_of_more_events_than_a_reader_takes_is_not_sent)
{
    const og::sim::SimEventBatch at_bound =
        event_batch(og::sim::kMaxEventBatchEvents, 0, og::sim::EventKind::PlaySound);
    for (const MessageFrames& frames :
         {og::sim::sim_event_batch_message_frames(at_bound),
          og::sim::game_flow_event_batch_message_frames(at_bound)})
    {
        ASSERT_GE(frames.size(), 2u);
        const std::optional<og::sim::WholeMessage> whole =
            og::sim::read_one_message(og::sim::join_frames(frames));
        ASSERT_TRUE(whole.has_value());
        EXPECT_EQ(og::sim::kMaxEventBatchEvents,
                  og::sim::deserialize_sim_event_batch_message_payload(whole->payload)
                      .events.size());
    }

    const og::sim::SimEventBatch above =
        event_batch(og::sim::kMaxEventBatchEvents + 1, 0, og::sim::EventKind::PlaySound);
    EXPECT_TRUE(og::sim::sim_event_batch_message_frames(above).empty());
    EXPECT_TRUE(og::sim::game_flow_event_batch_message_frames(above).empty());
    RecordingTransport transport;
    testing::internal::CaptureStderr();
    transport.send_sim_event_batch(9u, std::make_shared<og::sim::SimEventBatch>(above));
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_TRUE(transport.sent().empty());
    EXPECT_NE(std::string::npos, log.find("transport_message_too_large"));
}

// The in-process transport's validator reads each of the four kinds back the
// way the wire carries it, in parts when it is large, and delivers what it
// read; its raw path re-assembles parts too.
// Break: validate_snapshot_roundtrip serializing with the single-message
// form (a large keyframe throws out of the send).
TEST(MessageParts, the_in_process_validator_reads_a_large_message_back_through_its_parts)
{
    og::sim::InProcessTransport::Options options;
    options.validate_serialization = true;
    og::sim::InProcessTransport::LinkedPair pair =
        og::sim::InProcessTransport::create_linked_pair(options);
    const og::sim::WorldSnapshot snapshot = large_snapshot();
    const og::sim::SimEventBatch batch = event_batch(3000, 8, og::sim::EventKind::PlaySound);

    pair.server->send_snapshot(pair.peer_id, std::make_shared<og::sim::WorldSnapshot>(snapshot));
    pair.server->send_delta_snapshot(pair.peer_id,
                                     std::make_shared<og::sim::WorldSnapshot>(snapshot));
    pair.server->send_sim_event_batch(pair.peer_id,
                                      std::make_shared<og::sim::SimEventBatch>(batch));
    pair.server->send_game_flow_event_batch(pair.peer_id,
                                            std::make_shared<og::sim::SimEventBatch>(batch));
    for (const std::vector<std::uint8_t>& frame : og::sim::snapshot_message_frames(snapshot))
        pair.server->send(pair.peer_id, frame.data(), frame.size());

    const std::vector<og::sim::TypedReceivedMessage> messages = pair.client->poll_typed();
    ASSERT_EQ(5u, messages.size());
    // The raw path drains first.
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Snapshot, messages[0].kind);
    EXPECT_EQ(names(snapshot), names(*messages[0].snapshot));
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::Snapshot, messages[1].kind);
    EXPECT_EQ(names(snapshot),
              names(*messages[1].snapshot));
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::DeltaSnapshot, messages[2].kind);
    EXPECT_EQ(names(snapshot),
              names(*messages[2].snapshot));
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::SimEventBatch, messages[3].kind);
    EXPECT_EQ(batch.events.size(), messages[3].event_batch->events.size());
    EXPECT_EQ(og::sim::TypedReceivedMessageKind::GameFlowEventBatch, messages[4].kind);
    EXPECT_EQ(batch.events.size(), messages[4].event_batch->events.size());
}
