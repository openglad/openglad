#pragma once

#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/lobby_state.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace og::sim {

struct SimEventBatch;
struct WorldSnapshot;

using PeerId = std::uint32_t;

enum class NetMessageType : std::uint8_t {
    Hello = 1,
    InputMessage = 2,
    SnapshotMessage = 3,
    DeltaSnapshotMessage = 4,
    SimEventBatchMessage = 5,
    GameFlowEventBatchMessage = 6,
    LobbyMessage = 7,
    LobbyStateMessage = 8,
    InitialSetup = 9,
    ClientReady = 10,
    KeyframeRequest = 11,
    Heartbeat = 12,
    ExitPromptBroadcast = 13,
    ExitPromptResponse = 14,
    PauseBroadcast = 15,
    PauseResponse = 16,
    ControlChange = 17,
    SnapshotHashCheck = 18,
    PackManifest = 19,
    PackRequest = 20,
    PackFileChunk = 21,
    PackTransferDone = 22,
    StagedMatchSetup = 23,
    StagedMatchKeyframe = 24,
    BeltChange = 25,
    MessagePart = 26,
};

constexpr std::uint8_t net_message_type_value(NetMessageType message_type) noexcept
{
    return static_cast<std::uint8_t>(message_type);
}

// v2: lobby settings carry the three CTF fields (team count, capture limit,
// respawn ticks) and the snapshot format moved to v4 alongside them.
// v3: lobby settings carry the CTF scenario-troops strip flag and the
// snapshot format moved to v5 alongside it.
// v4: entities carry Z-axis fields (worldz/vz/sizez/floor); snapshot format
// moved to v6 and replay to v7 alongside it. See docs/z-axis-design.md.
// v5: WorldSnapshot carries the per-level weather kind (render-only sim
// state, rolled by the authoritative side); snapshot format moved to v7 and
// replay to v8 alongside it.
// v6: difficulty submenu — lobby settings carry respawn_mode/generator_rate/
// keep_fallen_heroes, InitialSetup carries respawn_mode/generator_rate,
// WorldSnapshot carries the respawn_mode/generator_rate world scalars (after
// the CTF block), entities carry the spawn-point fields (spawn_x/spawn_y/
// spawn_floor), and CTF respawn entries carry x/y/floor; snapshot format
// moved to v8 and replay to v9 alongside them.
// v7: multiple local players per peer ("seats"). LobbyMessage/Join appends a
// u8 extra-seat count plus that many serialized LobbyPlayers (seats 1..N-1;
// seat 0 stays in the existing player field), InitialSetup's trailing
// controlled-entity-id block becomes u8-count-prefixed (sender writes
// kMaxGlobalPlayers u32 ids), and LobbyPlayerBinding carries the per-peer
// local_slot. Global player indices may now exceed MAX_PLAYERS (per-machine
// cap) up to kMaxGlobalPlayers. Snapshot format stays v8, replay stays v9,
// and the InputMessage keeps exactly MAX_PLAYERS slots (per-machine cap).
// v8: company & base camp (docs/company-basecamp-design.md §4.1).
// LobbyCharacterSlot gains a slot_flags byte after slot_index (bit0 =
// deployed, bits 1-7 reserved-zero; the serialized guy payload is unchanged),
// LobbyPlayer gains a company display-name string after name (reader clamps
// to 40 chars), lobby settings gain cross_control as the 11th i16, and
// LobbyState gains a u8 last_start_denial echo (StartDenialReason) after
// host_player_id. WorldSnapshot carries the control_policy byte and the
// u8[16] player_machine map (low 7 bits machine id, bit7 machine-deployed,
// 0xff none) after the respawn_mode/generator_rate scalars; snapshot format
// moved to v9 and replay to v10 alongside them.
// v9: stable lobby-seat and machine identity. LobbyPlayer gains server-issued
// u32 seat_id and u32 machine_id after player_index; TeamChange carries the
// seat token after its retained player_index so a queued request cannot alias
// another seat when dense P# ordinals change after a disconnect. LobbyState
// appends a recipient-specific u8 count plus u32 local_seat_ids, providing
// authoritative ownership without trusting display names. LobbySettings gains
// an authored CTF-team-mask u8. StartGame carries a u32 request_id echoed by
// its confirmation or LobbyState's u32 last_start_request_id on denial; that
// denial echo is recipient-specific (layout unchanged) — the server fills
// last_start_denial/last_start_request_id only in the copy sent to the peer
// whose StartGame produced the verdict. Join
// likewise carries a u32 request_id plus a resume-after-level flag, and
// LobbyState appends the recipient's u32 last_join_request_id and host-peer
// flag after local_seat_ids. The resume flag is the only Join form retained
// while a level has locked the lobby, preventing a seat mutation that lost a
// StartGame race from appearing silently next round; recipient host authority
// remains visible even when that machine has zero active seats. RemoveSeat
// carries the retained player_index plus the server-issued seat_id, allowing
// an owned middle seat to leave without retargeting its siblings by dense
// ordinal.
// Snapshot protocol follows the network version, so replay format moves to v11.
// v10: automatic multiplayer class-pack transfer (docs/lua-classpacks-design.md
// §8). Four new message types: PackManifest (19, host→client: pack_index/
// pack_count session set, pack id + version, FNV-1a-hashed file table),
// PackRequest (20, client→host: pack id), PackFileChunk (21, host→client:
// ≤32 KiB sequential file bytes), PackTransferDone (22, host→client: end of a
// pack's stream). Manifests are sent by the LobbyServer during the lobby
// handshake, alongside the initial LobbyState. Existing payload layouts are
// unchanged; replay format moves to v12 with the envelope byte.
// v11: LobbySettings gains a twelfth i16, infinite_gold (the DIFFICULTY
// screen's host-only free-purchase setting), appended after cross_control in
// append/read_lobby_settings. No snapshot payload change — the setting only
// gates the picker's hire/train purchases and never reaches the sim — but the
// snapshot/input protocol byte follows the network version, so replay format
// moves to v13.
// v12: snapshot format v10 — the flattened CTF world block (flags, control
// points, captures) is replaced by two generic blocks: the RespawnState
// engine block (respawn_ticks/serial, team anchors, respawn queue) and the
// ModeState block (64 vars, HUD lines, beacons, mode name, win latch) that
// every scripted mode replicates through. LobbySettings gains a thirteenth
// i16, shared_teams (host sets it from campaign_matchup(id) == "versus";
// sanitized to {0,1}), appended after infinite_gold — the lobby's
// shared-teams rule now rides the wire instead of comparing campaign ids.
// Replay format moves to v14.
// v13: staged lobby (#218). Two new message types deliver the lobby OWNER's
// staged world to joiners during the lobby phase: StagedMatchSetup (23,
// u32 stage_generation + a length-prefixed complete InitialSetup message)
// and StagedMatchKeyframe (24, u32 stage_generation + a length-prefixed
// complete keyframe SnapshotMessage of the staged tick-0 world). Pairs are
// generation-stamped; a keyframe whose generation differs from the last
// received setup's is dropped by the client. The serializers REFUSE (empty
// result, no throw) when the inner message would push the wrapper past the
// u16 payload cap. StartDenialReason gains StageFailed (4) — the owner's
// start gate denies GO while its stage is Failed. Reader-side hardening
// rides along: read_serialized_guy clamps guy names to the 11-char disk
// width and read_lobby_player clamps player names to the 40-char company
// cap. InitialSetup gains a u32 setup_generation (after generator_rate,
// before the guy list): the server bumps it every time it resets client_ready
// for a loaded level (prepare_clients_for_loaded_level), so a client can tell
// a ready-resetting re-setup from a mid-level control-mapping resend even
// when the level id is unchanged (same-level reload after "Quit this
// mission"). Snapshot format stays v10 and replay stays v15 (no world-state
// or recording layout change; the v14→v15 replay bump already broke the
// versions-move-in-lockstep convention).
// v14: sim/game-flow event payloads gain a target_player i32 (written as u32)
// between b and text — the per-seat notification addressee (-1 broadcasts,
// 0..15 is a global player index). Servers keep broadcasting whole batches;
// the filtering happens in each display client. Replay format moves to v16.
// v15: the match TIME LIMIT knob (#241). LobbySettings gains a fourteenth
// i16, time_limit (sim ticks, 0 = the map's own value), appended after
// shared_teams in append/read_lobby_settings; sanitize_settings clamps a
// non-zero request into [720, 21600]. WorldSnapshot carries the same scalar
// as the fifth match knob, appended after
// ctf_requested_strip_scenario_troops, so snapshot format moves to v11 and
// replay format to v17. The knob also persists in the GTL save (v17), which
// is versioned separately from the wire.
// v16: the eight per-team band knobs (amendment B1-B4) and the kick pair.
// LobbySettings gains fill[4] + map_units[4] as eight i16s appended
// after time_limit in append/read_lobby_settings; sanitize_settings clamps
// them through og::sim::clamp_fill / clamp_map_units. LobbyMessageKind
// gains Kick = 8 (host -> server, u32 machine id) and Kicked = 9 (server ->
// peer, empty payload, sent immediately before the disconnect). WorldSnapshot
// carries the same eight scalars, appended after ctf_requested_time_limit, so
// snapshot format moves to v12 and replay format to v18. The knobs also
// persist in the GTL save (v18), which is versioned separately from the wire.
// v17: camera viewscreens (docs/camera-views-design.md §3). ModeState gains
// a one-slot cameras array (i32 entity_id + u8 style), appended LAST inside
// the scripted-mode block in serialize/deserialize_mode_state, so every raw
// payload-offset pin addressing the mode scalars/name/vars/HUD/beacons keeps
// its number. Snapshot format moves to v13 and replay format to v19. No
// LobbySettings change — the declaration is authored by host mode Lua and
// replicates through ModeState like a beacon; docked-vs-inset is resolved per
// machine by the interface layer and never rides the wire.
// v18: floating damage/heal numbers reach the display mirror again (the 2013
// overlay, dead on every client since #106). og::sim::Event gains a third
// generic scalar `c`, appended AFTER `text` in the event payload so every
// existing event byte offset (including the #230 target_player position)
// stays put, and EventKind gains DamageNumber = 19 — lifted onto the batch by
// GameServer::broadcast_current_state, never emitted by the sim. Snapshot
// format moves to v14 (apply_entity_snapshot_fields stops clearing the
// mirror's list) and replay format to v20. No LobbySettings change.
// v19: the New Specials setting. LobbySettings gains an i16 new_specials
// appended LAST (after map_units) in append/read_lobby_settings, so every
// earlier lobby payload offset keeps its number; sanitize_settings keeps it
// in {0, 1}. InitialSetup gains an i16 new_specials after setup_generation.
// Snapshot format moves to v15: the world state gains a u8 new_specials after
// the player_machine map, and every entity gains possess_link (u32),
// kit_state (u8) and possess_ticks (i16) on dirty bits 93-95 (v24 moved them
// down by two). Replay format moves to v21. Core weapon ids now run to 21, so
// auto-assigned pack weapon ids start at 22.
// v20: a special's rest between casts. Every entity gains special_rest_left
// (i32) and special_rest_slot (i32) on dirty bits 96-97 (field count 98; v24
// moved both down by two); snapshot format v16, replay format v22. No
// LobbySettings, InitialSetup or world-state change.
// v21: the Gameplay Fixes setting. LobbySettings gains an i16 gameplay_fixes
// appended LAST (after new_specials) in append/read_lobby_settings;
// sanitize_settings keeps it in {0, 1}. InitialSetup gains an i16
// gameplay_fixes right after new_specials, before the guy list, so the
// controlled-ids block stays the message tail. Snapshot format moves to v17:
// the world state gains a u8 gameplay_fixes after new_specials, still the
// tail of the world state. Replay format moves to v23.
// v22: New Ability Select. The input message gains one u8 belt_cast per local
// seat after the four player bitfields (payload 21 -> 25).
// LobbyCharacterData, InitialSetupGuyData and GuySnapshot gain six u8 belt
// bytes appended LAST; snapshot v18; replay v24.
// v23: ABILITIES from the PAUSED menu. A new client -> server message,
// BeltChange (25: u8 local_slot, u32 entity_id, six u8 belt bytes), sets the
// six belt bytes of the guy a seat drives on the SERVER; the next delta
// carries them back to every mirror through GuySnapshot.belt. Replay format
// moves to v25 (it records the protocol byte). The snapshot format STAYS at
// v18 on purpose: not one snapshot byte changes, this protocol byte already
// rejects every v22 peer, and a content-free snapshot bump would only make
// every stored snapshot/replay fixture mismatch for no byte change.
// v24: a mission of several levels. Every entity loses sizez (i16) and
// floor (u8), v23's dirty bits 88-89, so every later bit moves down by two;
// its spawn_floor becomes spawn_level (bit 90), the index of its home level;
// and it gains a u8 level_index on dirty bit 96 (field count 97), the index
// of the mission level it is in. A respawn entry's last byte, its floor,
// becomes its level_index in the same place. Every keyframe and delta
// payload ends with the levels' tail (a u8 member count, then per other
// level: i16 number, u8 awake, u32 rng_state, u32 level_tick_count, i32
// living_count and a grid block); every sim event gains a u8 level after
// `c`; every respawn anchor gains a u8 level index after its y. Snapshot
// format v19, replay format v26. A lone world's keyframe differs from v18's
// by the format byte, each entity record (three bytes fewer for sizez and
// floor, one more at its end for the level byte), one byte per respawn
// anchor (none on a classic level) and a zero member count. A new message,
// MessagePart (26: u8 carried type, u16 part index, u16 part count, then the
// part's bytes), carries a keyframe, delta, event batch or staged keyframe
// whose payload does not fit one header in several ordinary-sized messages
// (see "Messages in parts" below); a message that fits is sent as before,
// byte for byte.
inline constexpr std::uint8_t kNetworkProtocolVersion = 24;

// Global networked player-index cap (seats across ALL peers). Distinct from
// MAX_PLAYERS, which stays 4 and caps the seats of ONE machine (input slots,
// viewscreens, replay slots, lobby team range). 16 keeps every player index
// u8-safe (0xff stays the "none" sentinel) and within the walker user tag's
// signed-char range.
inline constexpr std::size_t kMaxGlobalPlayers = 16;
using ControlledEntityIds = std::array<std::uint32_t, kMaxGlobalPlayers>;
inline constexpr std::size_t kTransportHeaderSize = 4;
inline constexpr std::size_t kSessionTokenSize = 16;
using SessionToken = std::array<std::uint8_t, kSessionTokenSize>;
inline constexpr SessionToken kZeroSessionToken = {};
inline bool is_zero_session_token(const SessionToken& token) noexcept
{
    return token == kZeroSessionToken;
}
inline constexpr std::size_t kSerializedHelloPayloadSize =
    3 + kSessionTokenSize + sizeof(std::uint32_t);
inline constexpr std::size_t kSerializedHelloMessageSize =
    kTransportHeaderSize + kSerializedHelloPayloadSize;
inline constexpr std::uint8_t kHelloMessageType =
    net_message_type_value(NetMessageType::Hello);
inline constexpr std::uint8_t kInputMessageType =
    net_message_type_value(NetMessageType::InputMessage);
inline constexpr std::uint8_t kInputStateMessageType = kInputMessageType;
inline constexpr std::uint8_t kSnapshotMessageType =
    net_message_type_value(NetMessageType::SnapshotMessage);
inline constexpr std::uint8_t kDeltaSnapshotMessageType =
    net_message_type_value(NetMessageType::DeltaSnapshotMessage);
inline constexpr std::uint8_t kSimEventBatchMessageType =
    net_message_type_value(NetMessageType::SimEventBatchMessage);
inline constexpr std::uint8_t kGameFlowEventBatchMessageType =
    net_message_type_value(NetMessageType::GameFlowEventBatchMessage);
inline constexpr std::uint8_t kLobbyMessageType =
    net_message_type_value(NetMessageType::LobbyMessage);
inline constexpr std::uint8_t kLobbyStateMessageType =
    net_message_type_value(NetMessageType::LobbyStateMessage);
inline constexpr std::uint8_t kInitialSetupMessageType =
    net_message_type_value(NetMessageType::InitialSetup);
inline constexpr std::uint8_t kClientReadyMessageType =
    net_message_type_value(NetMessageType::ClientReady);
inline constexpr std::uint8_t kKeyframeRequestMessageType =
    net_message_type_value(NetMessageType::KeyframeRequest);
inline constexpr std::uint8_t kHeartbeatMessageType =
    net_message_type_value(NetMessageType::Heartbeat);
inline constexpr std::uint8_t kExitPromptBroadcastMessageType =
    net_message_type_value(NetMessageType::ExitPromptBroadcast);
inline constexpr std::uint8_t kExitPromptResponseMessageType =
    net_message_type_value(NetMessageType::ExitPromptResponse);
inline constexpr std::uint8_t kPauseBroadcastMessageType =
    net_message_type_value(NetMessageType::PauseBroadcast);
inline constexpr std::uint8_t kPauseResponseMessageType =
    net_message_type_value(NetMessageType::PauseResponse);
inline constexpr std::uint8_t kControlChangeMessageType =
    net_message_type_value(NetMessageType::ControlChange);
inline constexpr std::uint8_t kSnapshotHashCheckMessageType =
    net_message_type_value(NetMessageType::SnapshotHashCheck);
inline constexpr std::uint8_t kPackManifestMessageType =
    net_message_type_value(NetMessageType::PackManifest);
inline constexpr std::uint8_t kPackRequestMessageType =
    net_message_type_value(NetMessageType::PackRequest);
inline constexpr std::uint8_t kPackFileChunkMessageType =
    net_message_type_value(NetMessageType::PackFileChunk);
inline constexpr std::uint8_t kPackTransferDoneMessageType =
    net_message_type_value(NetMessageType::PackTransferDone);
inline constexpr std::uint8_t kStagedMatchSetupMessageType =
    net_message_type_value(NetMessageType::StagedMatchSetup);
inline constexpr std::uint8_t kStagedMatchKeyframeMessageType =
    net_message_type_value(NetMessageType::StagedMatchKeyframe);
inline constexpr std::uint8_t kBeltChangeMessageType =
    net_message_type_value(NetMessageType::BeltChange);
inline constexpr std::uint8_t kMessagePartMessageType =
    net_message_type_value(NetMessageType::MessagePart);

// --- Messages in parts (protocol v24) ---------------------------------------
// A message's header states its payload length in 16 bits, so one message
// carries at most kMaxFramePayloadBytes after its header. A keyframe, delta,
// sim or game-flow event batch or staged keyframe whose payload is larger
// travels as MessagePart messages, in order and back to back: each carries
// the type of the whole message, its index (from 0) and the count of parts
// (at least 2), then the next stretch of the payload the whole message would
// have had after its header (compressed where that message compresses).
// Every part but the last is full. A payload that fits one header is always
// the one classic message, byte for byte as before parts existed.
inline constexpr std::size_t kMaxFramePayloadBytes = 0xFFFF;
inline constexpr std::size_t kMessagePartFieldBytes = 5;
inline constexpr std::size_t kMessagePartDataBytes =
    kMaxFramePayloadBytes - kMessagePartFieldBytes;
// The largest payload a message may have, on both ends: before compression
// (the sender refuses a state whose serialized payload is larger, and the
// receiver's decompression stops there) and as carried (re-assembled parts).
inline constexpr std::size_t kMaxMessagePayloadBytes = 4u * 1024u * 1024u;
// The most parts a message can need under that bound.
inline constexpr std::size_t kMaxMessageParts =
    (kMaxMessagePayloadBytes + kMessagePartDataBytes - 1) /
    kMessagePartDataBytes;
static_assert(kMaxMessageParts <= 0xFFFF,
              "a part count must fit the part's u16 count field");

// What a game says when its state has grown past kMaxMessagePayloadBytes and
// cannot be sent: the server ends the mission with it, and the staging path
// refuses a level with it.
inline constexpr const char* kLevelTooLargeText =
    "This level has grown too large to continue.";

// The messages that carry one message: one classic message, or its parts.
using MessageFrames = std::vector<std::vector<std::uint8_t>>;

// Whether a message of this type may travel in parts: the snapshot, delta,
// sim event batch, game-flow event batch and staged keyframe messages.
[[nodiscard]] bool can_travel_in_parts(std::uint8_t message_type) noexcept;

// The one sending rule: the classic message when `payload` fits one header,
// else its parts, in order. Empty when `payload` is larger than
// kMaxMessagePayloadBytes, or needs parts and its type may not travel in
// them: such a message cannot be sent.
[[nodiscard]] MessageFrames frame_message(std::uint8_t message_type,
                                          std::span<const std::uint8_t> payload);

// The frames back to back, the way a store keeps them (a staged keyframe's
// inner message, a replay's first keyframe).
[[nodiscard]] std::vector<std::uint8_t> join_frames(const MessageFrames& frames);

// A whole message: its type and its payload, re-assembled when it came in
// parts.
struct WholeMessage {
    std::uint8_t type = 0;
    std::vector<std::uint8_t> payload;
};

// The one receiving rule, one per connection: takes each incoming message
// and says whether it is an ordinary message (read it as it is), a part held
// until the rest arrives, the last part of a whole message (its type and
// re-assembled payload), a part lost with the sequence it does not continue,
// or a malformed part.
//
// A sequence that cannot be completed is lost, not an offence: one link can
// lose the rest of a message without either end doing anything wrong (the
// relay replaces a host's socket without telling its guests). A new message
// that begins while parts are held (an ordinary message, or a part of index
// 0) drops the held parts and is taken as it would be with nothing held. A
// later part that does not continue the held sequence (an index that is not
// the next one, a count or carried type other than the first part's, or any
// later part when nothing is held) is Lost: it is dropped with the held
// parts, nothing is handed on, and the receiver waits for the next message
// to begin. The game heals the loss as it heals any lost message (a delta
// that does not follow its baseline asks for a keyframe).
//
// A part wrong in itself is Malformed, an offence from its peer, and drops
// the held parts too: a frame too short for the part's fields or whose
// header states another length, a carried type that may not travel in
// parts, a count below 2 or above kMaxMessageParts, an index not below its
// count, a part other than the last that is not full, or a re-assembled
// payload above kMaxMessagePayloadBytes.
class MessagePartReceiver
{
public:
    enum class Step : std::uint8_t {
        Ordinary,
        Held,
        Whole,
        Lost,
        Malformed,
    };

    struct Taken {
        Step step = Step::Ordinary;
        WholeMessage message;
        // This frame dropped parts held before it: their sequence was lost.
        bool dropped_held = false;
    };

    [[nodiscard]] Taken take(std::span<const std::uint8_t> frame);
    [[nodiscard]] bool holding() const noexcept { return count_ != 0; }
    // The payload bytes of the parts held now: never more than one
    // sequence's, and never above kMaxMessagePayloadBytes.
    [[nodiscard]] std::size_t held_bytes() const noexcept { return payload_.size(); }

private:
    // Drops every held part; whether any was held.
    bool drop_held();

    std::uint8_t type_ = 0;
    std::uint16_t count_ = 0;
    std::uint16_t next_index_ = 0;
    std::vector<std::uint8_t> payload_;
};

// Reads stored frames (one classic message, or the parts of one message
// back to back) through a fresh MessagePartReceiver. nullopt unless they
// hold exactly one whole message and nothing more: parts of a sequence that
// another message cut off, or that is lost, make no stored message.
[[nodiscard]] std::optional<WholeMessage> read_one_message(
    std::span<const std::uint8_t> frames);

// Hello payload wire format:
// - byte 0: current protocol version
// - byte 1: minimum supported protocol version
// - byte 2: snapshot format version
// - bytes 3-18: session token
// - bytes 19-22: little-endian campaign content hash
struct HelloMessage {
    std::uint8_t protocol_version = kNetworkProtocolVersion;
    std::uint8_t min_protocol_version = kNetworkProtocolVersion;
    std::uint8_t snapshot_format_version = 0;
    SessionToken session_token = {};
    std::uint32_t campaign_content_hash = 0;

    bool operator==(const HelloMessage&) const = default;
};

struct InitialSetupGuyData {
    std::int32_t guy_id = 0;
    std::string name;
    // Wire byte 0..255; wider than the byte for the same reason as
    // LobbyCharacterData::family (see lobby_state.h).
    std::int16_t family = 0;
    std::int16_t strength = 0;
    std::int16_t dexterity = 0;
    std::int16_t constitution = 0;
    std::int16_t intelligence = 0;
    std::int16_t armor = 0;
    std::uint32_t exp = 0;
    std::int16_t kills = 0;
    std::int32_t level_kills = 0;
    std::int32_t total_damage = 0;
    std::int32_t total_hits = 0;
    std::int32_t total_shots = 0;
    std::int16_t teamnum = 0;
    float scen_damage = 0.0f;
    std::int16_t scen_kills = 0;
    float scen_damage_taken = 0.0f;
    float scen_min_hp = 0.0f;
    std::int16_t scen_shots = 0;
    std::int16_t scen_hits = 0;
    std::int16_t level = 0;
    // New Ability Select (protocol v22): the guy's six belt bytes, as is
    // (guy::belt). Serialized LAST.
    std::array<std::uint8_t, 6> belt{};

    bool operator==(const InitialSetupGuyData&) const = default;
};

struct InitialSetupMessage {
    std::int32_t level_id = 0;
    std::string level_title;
    std::int8_t level_type = 0;
    std::int16_t par_value = 0;
    std::int16_t time_bonus_limit = 0;
    std::int16_t difficulty = 0;
    std::int32_t pixmaxx = 0;
    std::int32_t pixmaxy = 0;
    std::int16_t my_team = 0;
    std::int16_t allied_mode = 0;
    std::int16_t current_scenario = 0;
    std::int16_t respawn_mode = 0;
    std::int16_t generator_rate = 0;
    // v13: the server's ready-resetting generation. Bumped once per
    // prepare_clients_for_loaded_level, so a re-setup that expects a fresh
    // ClientReady is detectable even when level_id/current_scenario are
    // unchanged (a same-level reload). Mid-level resends (control mapping,
    // reconnect catch-up) carry the unchanged generation and must not make a
    // display client reload its level.
    std::uint32_t setup_generation = 0;
    // v19: the session's New Specials setting (0 = the classic kits).
    std::int16_t new_specials = 0;
    // v21: the session's Gameplay Fixes setting (0 = the classic game, bugs
    // included).
    std::int16_t gameplay_fixes = 0;
    std::vector<InitialSetupGuyData> guys;
    std::vector<std::int32_t> completed_levels;
    // Keyed by GLOBAL player index (u8-count-prefixed on the wire).
    ControlledEntityIds controlled_entity_ids = {};

    bool operator==(const InitialSetupMessage&) const = default;
};

struct ClientReadyMessage {
    std::uint32_t last_applied_tick = 0;

    bool operator==(const ClientReadyMessage&) const = default;
};

struct KeyframeRequestMessage {
    std::uint32_t last_seen_tick = 0;

    bool operator==(const KeyframeRequestMessage&) const = default;
};

struct HeartbeatMessage {
    bool operator==(const HeartbeatMessage&) const = default;
};

struct ExitPromptBroadcastMessage {
    std::int16_t destination_level = -1;
    bool withdraw_prompt = false;
    std::string prompt_text;

    bool operator==(const ExitPromptBroadcastMessage&) const = default;
};

struct ExitPromptResponseMessage {
    bool accepted = false;
    // Client -> server unilateral "quit this mission" request (no pending
    // prompt). The server withdraws ALL players to the current level so every
    // peer returns to the team-build menu together — instead of this one client
    // leaving and its character being converted to AI.
    bool abort_request = false;

    bool operator==(const ExitPromptResponseMessage&) const = default;
};

struct PauseBroadcastMessage {
    std::uint8_t player_index = 0xff;
    std::string player_name;

    bool operator==(const PauseBroadcastMessage&) const = default;
};

struct PauseResponseMessage {
    bool resume = true;

    bool operator==(const PauseResponseMessage&) const = default;
};

struct ControlChangeMessage {
    std::uint8_t player_index = 0xff;
    std::uint32_t entity_id = 0;

    bool operator==(const ControlChangeMessage&) const = default;
};

// Client -> server (protocol v23): set the ability layout (guy::belt) of the
// character one of the sender's seats drives. `local_slot` is the seat
// (BoundPlayer::local_slot), `entity_id` the walker that seat drove when the
// ABILITIES screen opened (a stale id is refused), `belt` the six bytes,
// stored as sent: the reader never normalises them, so a round trip is
// lossless. Wire: u8 local_slot, u32 entity_id, 6 x u8 = 11 payload bytes.
struct BeltChangeMessage {
    std::uint8_t local_slot = 0xff;
    std::uint32_t entity_id = 0;
    std::array<std::uint8_t, 6> belt{};

    bool operator==(const BeltChangeMessage&) const = default;
};

struct SnapshotHashCheckMessage {
    std::uint32_t tick = 0;
    std::uint32_t snapshot_hash = 0;

    bool operator==(const SnapshotHashCheckMessage&) const = default;
};

// --- Class-pack transfer messages (protocol v10) ---------------------------
// Class packs are directories under the virtual path packs/<pack_id>/. The
// host offers its non-core mounted packs; a client that lacks a pack (or
// whose local content differs) requests it and receives the files over the
// reliable transport, before play. Path validation and the transfer state
// machines live in <openglad/gameplay/pack_transfer.h>; the wire-level caps
// below are enforced by the deserializers themselves.

// Chunk payload cap. Keeps every PackFileChunk comfortably inside the u16
// transport payload limit (32 KiB data + id/indices < 64 KiB).
inline constexpr std::size_t kPackFileChunkMaxBytes = 32u * 1024u;
// Manifest shape caps (wire-structural; the byte-volume caps kMaxPackBytes/
// kMaxSessionPackBytes are semantic and live in pack_transfer.h).
inline constexpr std::size_t kMaxPackManifestFiles = 512;
inline constexpr std::size_t kMaxPackIdLength = 64;
inline constexpr std::size_t kMaxPackVersionLength = 32;
inline constexpr std::size_t kMaxPackRelativePathLength = 160;
inline constexpr std::size_t kMaxPacksPerSession = 16;

// One file of a pack manifest. `path` is relative to the pack root
// (forward-slash separated, validated by is_safe_pack_relative_path);
// `hash64` is FNV-1a over the file bytes (integrity/versioning only — see
// <openglad/core/fnv1a.h>).
struct PackManifestFileEntry {
    std::string path;
    std::uint32_t size_bytes = 0;
    std::uint64_t hash64 = 0;

    bool operator==(const PackManifestFileEntry&) const = default;
};

// Host → client. The session's pack set is announced as pack_count messages
// with pack_index 0..pack_count-1; pack_count == 0 is the explicit "no packs
// needed" announcement (empty id/version/files). A manifest with
// pack_index == 0 starts a fresh announcement generation on the client.
struct PackManifestMessage {
    std::uint8_t pack_index = 0;
    std::uint8_t pack_count = 0;
    std::string pack_id;
    std::string version;
    std::vector<PackManifestFileEntry> files;

    [[nodiscard]] std::uint64_t total_bytes() const noexcept
    {
        std::uint64_t total = 0;
        for (const PackManifestFileEntry& file : files)
            total += file.size_bytes;
        return total;
    }

    bool operator==(const PackManifestMessage&) const = default;
};

// Client → host: send me this pack's files.
struct PackRequestMessage {
    std::string pack_id;

    bool operator==(const PackRequestMessage&) const = default;
};

// Host → client: sequential slice of manifest file `file_index`, starting at
// byte `offset`. Payload capped at kPackFileChunkMaxBytes (32 KiB).
struct PackFileChunkMessage {
    std::string pack_id;
    std::uint32_t file_index = 0;
    std::uint32_t offset = 0;
    std::vector<std::uint8_t> data;

    bool operator==(const PackFileChunkMessage&) const = default;
};

// Host → client: every chunk of the pack has been sent; verify and mount.
struct PackTransferDoneMessage {
    std::string pack_id;

    bool operator==(const PackTransferDoneMessage&) const = default;
};

// --- Staged-lobby messages (protocol v13, #218) -----------------------------
// The lobby OWNER broadcasts its staged world to joiners after every
// completed restage: a StagedMatchSetup followed by a StagedMatchKeyframe,
// both stamped with the stage generation so a client can pair them (a
// keyframe whose generation differs from the last received setup's is
// dropped; restage races resolve to the newest pair). The inner bytes are
// COMPLETE existing wire messages — an InitialSetup and a keyframe
// SnapshotMessage respectively — so receivers reuse the existing
// deserializers verbatim and the payloads never fork from the launch wire.

// The wrapper payload is u32 generation + u32 inner length + inner bytes;
// the inner setup message may occupy at most the u16 transport cap minus
// those eight bytes (the setup is always one message). The staged
// serializers REFUSE (empty result) beyond this so an oversize staged world
// can never throw out of the owner's poll loop — the owner reports
// StageStatus::Failed instead.
inline constexpr std::size_t kMaxStagedInnerMessageBytes = 65527;
// The staged keyframe goes in parts when it does not fit one message, so its
// inner bytes (the keyframe's own message, or its parts back to back) may
// fill a message's whole payload bound but the wrapper's eight bytes.
inline constexpr std::size_t kMaxStagedKeyframeInnerBytes =
    kMaxMessagePayloadBytes - 8;

// Owner → client: the staged world's level identity/metadata (the fields a
// snapshot cannot carry). `setup_bytes` is a complete serialized
// InitialSetupMessage (deserialize_initial_setup_message applies).
struct StagedMatchSetupMessage {
    std::uint32_t stage_generation = 0;
    std::vector<std::uint8_t> setup_bytes;

    bool operator==(const StagedMatchSetupMessage&) const = default;
};

// Owner → client: the staged world itself. `snapshot_bytes` is a complete
// serialized keyframe SnapshotMessage of the dormant tick-0 staged world, or
// its parts back to back when it does not fit one message
// (deserialize_snapshot_frames applies).
struct StagedMatchKeyframeMessage {
    std::uint32_t stage_generation = 0;
    std::vector<std::uint8_t> snapshot_bytes;

    bool operator==(const StagedMatchKeyframeMessage&) const = default;
};

struct ReceivedMessage {
    PeerId peer_id = 0;
    std::vector<std::uint8_t> data;
    // Which link of the peer the frame came on. A transport that keeps a
    // peer's id across a lost and re-made link (a client's one server, a
    // relay's peers) counts the links here, so the parts of a message cut off
    // by the old link are dropped instead of breaking the first message of
    // the new one. Stays 0 where a peer id is never used for a second link.
    std::uint32_t link = 0;
};

enum class TypedReceivedMessageKind : std::uint8_t {
    Snapshot,
    DeltaSnapshot,
    Input,
    SimEventBatch,
    GameFlowEventBatch,
    LobbyMessage,
    LobbyState,
    InitialSetup,
    Hello,
    ClientReady,
    KeyframeRequest,
    Heartbeat,
    ExitPromptBroadcast,
    ExitPromptResponse,
    PauseBroadcast,
    PauseResponse,
    ControlChange,
    SnapshotHashCheck,
    PackManifest,
    PackRequest,
    PackFileChunk,
    PackTransferDone,
    StagedMatchSetup,
    StagedMatchKeyframe,
    BeltChange,
    Malformed,
};

// Which decoded kinds a GameServer accepts from a peer. Everything else —
// client-bound kinds, Malformed — marks the peer malformed and disconnects it
// (GameServer::poll_incoming_messages). One rule for raw and typed transports.
[[nodiscard]] constexpr bool is_server_bound(TypedReceivedMessageKind kind) noexcept
{
    switch (kind)
    {
    case TypedReceivedMessageKind::LobbyMessage:
    case TypedReceivedMessageKind::LobbyState:
    case TypedReceivedMessageKind::Input:
    case TypedReceivedMessageKind::Hello:
    case TypedReceivedMessageKind::ClientReady:
    case TypedReceivedMessageKind::KeyframeRequest:
    case TypedReceivedMessageKind::Heartbeat:
    case TypedReceivedMessageKind::ExitPromptResponse:
    case TypedReceivedMessageKind::PauseBroadcast:
    case TypedReceivedMessageKind::PauseResponse:
    case TypedReceivedMessageKind::BeltChange:
    case TypedReceivedMessageKind::SnapshotHashCheck:
    // Pack transfers are a lobby-phase concern (LobbyServer); a stale request
    // that slips into the gameplay stream is legal traffic the dispatcher
    // ignores, never a malformed peer.
    case TypedReceivedMessageKind::PackRequest:
        return true;
    default:
        return false;
    }
}

// Which decoded kinds a lobby client (host or joiner, SDL or curses) consumes
// from its lobby poll. Anything else, Malformed included, is dropped before
// the client sees it (poll_lobby_bound_messages).
[[nodiscard]] constexpr bool is_lobby_bound(TypedReceivedMessageKind kind) noexcept
{
    switch (kind)
    {
    case TypedReceivedMessageKind::LobbyMessage:
    case TypedReceivedMessageKind::LobbyState:
    case TypedReceivedMessageKind::PackManifest:
    case TypedReceivedMessageKind::PackFileChunk:
    case TypedReceivedMessageKind::PackTransferDone:
    case TypedReceivedMessageKind::StagedMatchSetup:
    case TypedReceivedMessageKind::StagedMatchKeyframe:
        return true;
    default:
        return false;
    }
}

struct TypedReceivedMessage {
    PeerId peer_id = 0;
    TypedReceivedMessageKind kind = TypedReceivedMessageKind::Snapshot;
    std::shared_ptr<WorldSnapshot> snapshot;
    std::shared_ptr<InputState> input;
    std::shared_ptr<SimEventBatch> event_batch;
    std::shared_ptr<LobbyMessage> lobby_message;
    std::shared_ptr<LobbyState> lobby_state;
    std::shared_ptr<InitialSetupMessage> initial_setup;
    std::shared_ptr<HelloMessage> hello;
    std::shared_ptr<ClientReadyMessage> client_ready;
    std::shared_ptr<KeyframeRequestMessage> keyframe_request;
    std::shared_ptr<HeartbeatMessage> heartbeat;
    std::shared_ptr<ExitPromptBroadcastMessage> exit_prompt_broadcast;
    std::shared_ptr<ExitPromptResponseMessage> exit_prompt_response;
    std::shared_ptr<PauseBroadcastMessage> pause_broadcast;
    std::shared_ptr<PauseResponseMessage> pause_response;
    std::shared_ptr<ControlChangeMessage> control_change;
    std::shared_ptr<SnapshotHashCheckMessage> snapshot_hash_check;
    std::shared_ptr<PackManifestMessage> pack_manifest;
    std::shared_ptr<PackRequestMessage> pack_request;
    std::shared_ptr<PackFileChunkMessage> pack_file_chunk;
    std::shared_ptr<PackTransferDoneMessage> pack_transfer_done;
    std::shared_ptr<StagedMatchSetupMessage> staged_match_setup;
    std::shared_ptr<StagedMatchKeyframeMessage> staged_match_keyframe;
    std::shared_ptr<BeltChangeMessage> belt_change;
    std::uint32_t tick = 0;
};

std::vector<std::uint8_t> serialize_initial_setup_message(
    const InitialSetupMessage& message);
std::optional<InitialSetupMessage> deserialize_initial_setup_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_lobby_message(const LobbyMessage& message);
std::optional<LobbyMessage> deserialize_lobby_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_lobby_state_message(
    const LobbyState& state);
std::optional<LobbyState> deserialize_lobby_state_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_client_ready_message(
    const ClientReadyMessage& message);
std::optional<ClientReadyMessage> deserialize_client_ready_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_heartbeat_message(
    const HeartbeatMessage& message);
std::optional<HeartbeatMessage> deserialize_heartbeat_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_keyframe_request_message(
    const KeyframeRequestMessage& message);
std::optional<KeyframeRequestMessage> deserialize_keyframe_request_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_exit_prompt_broadcast_message(
    const ExitPromptBroadcastMessage& message);
std::optional<ExitPromptBroadcastMessage>
deserialize_exit_prompt_broadcast_message(std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_exit_prompt_response_message(
    const ExitPromptResponseMessage& message);
std::optional<ExitPromptResponseMessage>
deserialize_exit_prompt_response_message(std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pause_broadcast_message(
    const PauseBroadcastMessage& message);
std::optional<PauseBroadcastMessage> deserialize_pause_broadcast_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pause_response_message(
    const PauseResponseMessage& message);
std::optional<PauseResponseMessage> deserialize_pause_response_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_control_change_message(
    const ControlChangeMessage& message);
std::optional<ControlChangeMessage> deserialize_control_change_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_belt_change_message(
    const BeltChangeMessage& message);
std::optional<BeltChangeMessage> deserialize_belt_change_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_snapshot_hash_check_message(
    const SnapshotHashCheckMessage& message);
std::optional<SnapshotHashCheckMessage> deserialize_snapshot_hash_check_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pack_manifest_message(
    const PackManifestMessage& message);
std::optional<PackManifestMessage> deserialize_pack_manifest_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pack_request_message(
    const PackRequestMessage& message);
std::optional<PackRequestMessage> deserialize_pack_request_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pack_file_chunk_message(
    const PackFileChunkMessage& message);
std::optional<PackFileChunkMessage> deserialize_pack_file_chunk_message(
    std::span<const std::uint8_t> bytes);
std::vector<std::uint8_t> serialize_pack_transfer_done_message(
    const PackTransferDoneMessage& message);
std::optional<PackTransferDoneMessage> deserialize_pack_transfer_done_message(
    std::span<const std::uint8_t> bytes);
// Staged serializers refuse oversize (empty result — see
// kMaxStagedInnerMessageBytes) instead of throwing.
std::vector<std::uint8_t> serialize_staged_match_setup_message(
    const StagedMatchSetupMessage& message);
std::optional<StagedMatchSetupMessage> deserialize_staged_match_setup_message(
    std::span<const std::uint8_t> bytes);
// The staged keyframe as one message: empty when it needs parts or is
// refused.
std::vector<std::uint8_t> serialize_staged_match_keyframe_message(
    const StagedMatchKeyframeMessage& message);
// The staged keyframe as it is sent: one message, or its parts when its
// payload does not fit one header. Empty (refused, never a throw) when the
// inner keyframe is empty or longer than kMaxStagedKeyframeInnerBytes.
MessageFrames staged_match_keyframe_message_frames(
    const StagedMatchKeyframeMessage& message);
std::optional<StagedMatchKeyframeMessage>
deserialize_staged_match_keyframe_message(std::span<const std::uint8_t> bytes);
// The same reader over a payload without its header (re-assembled parts).
std::optional<StagedMatchKeyframeMessage>
deserialize_staged_match_keyframe_payload(std::span<const std::uint8_t> payload);
// Decodes one classic message (stateless: a part is Malformed here; a
// connection's frames go through ITransport's per-peer receivers).
TypedReceivedMessage decode_received_message(const ReceivedMessage& message);

// Coarse health of a transport's upstream link, for client-side status UI.
// Implementations derive it on the poll() thread from their existing
// connect/disconnect bookkeeping; transports without a single upstream socket
// (in-process pairs, server listeners) simply report Connected.
enum class TransportLinkState : std::uint8_t {
    Connecting, // link started (or not yet started), never connected so far
    Connected,  // link is up
    Failed,     // link closed or errored before ever connecting
    Lost,       // link closed after having been connected
};

class ITransport {
public:
    virtual ~ITransport() = default;

    virtual void send(PeerId peer_id,
                      const std::uint8_t* data,
                      std::size_t len) = 0;
    virtual void broadcast(const std::uint8_t* data, std::size_t len);

    void send(PeerId peer_id, std::span<const std::uint8_t> bytes)
    {
        send(peer_id, bytes.data(), bytes.size());
    }

    void broadcast(std::span<const std::uint8_t> bytes)
    {
        broadcast(bytes.data(), bytes.size());
    }

    [[nodiscard]] virtual bool supports_typed_messages() const noexcept;
    virtual void send_snapshot(PeerId peer_id,
                               std::shared_ptr<WorldSnapshot> snapshot);
    virtual void send_delta_snapshot(PeerId peer_id,
                                     std::shared_ptr<WorldSnapshot> snapshot);
    virtual void send_input(PeerId peer_id,
                            std::shared_ptr<InputState> input,
                            std::uint32_t tick);
    void send_input(PeerId peer_id, std::shared_ptr<InputState> input)
    {
        send_input(peer_id, std::move(input), 0);
    }
    virtual void send_sim_event_batch(PeerId peer_id,
                                      std::shared_ptr<SimEventBatch> batch);
    virtual void send_game_flow_event_batch(PeerId peer_id,
                                            std::shared_ptr<SimEventBatch> batch);
    virtual void send_lobby_message(PeerId peer_id,
                                    std::shared_ptr<LobbyMessage> message);
    virtual void send_lobby_state(PeerId peer_id,
                                  std::shared_ptr<LobbyState> state);
    virtual void send_initial_setup(PeerId peer_id,
                                    std::shared_ptr<InitialSetupMessage> message);
    virtual void send_hello(PeerId peer_id,
                            std::shared_ptr<HelloMessage> message);
    virtual void send_client_ready(PeerId peer_id,
                                   std::shared_ptr<ClientReadyMessage> message);
    virtual void send_keyframe_request(
        PeerId peer_id,
        std::shared_ptr<KeyframeRequestMessage> message);
    virtual void send_heartbeat(
        PeerId peer_id,
        std::shared_ptr<HeartbeatMessage> message);
    virtual void send_exit_prompt_broadcast(
        PeerId peer_id,
        std::shared_ptr<ExitPromptBroadcastMessage> message);
    virtual void send_exit_prompt_response(
        PeerId peer_id,
        std::shared_ptr<ExitPromptResponseMessage> message);
    virtual void send_pause_broadcast(
        PeerId peer_id,
        std::shared_ptr<PauseBroadcastMessage> message);
    virtual void send_pause_response(
        PeerId peer_id,
        std::shared_ptr<PauseResponseMessage> message);
    virtual void send_control_change(PeerId peer_id,
                                     std::shared_ptr<ControlChangeMessage> message);
    virtual void send_belt_change(PeerId peer_id,
                                  std::shared_ptr<BeltChangeMessage> message);
    virtual void send_snapshot_hash_check(
        PeerId peer_id,
        std::shared_ptr<SnapshotHashCheckMessage> message);
    // Pack-transfer sends (v10) intentionally have no typed fast path: they
    // always serialize and go through send(), so every transport (including
    // the in-process pair) exercises the real wire encoding.
    virtual void send_pack_manifest(PeerId peer_id,
                                    std::shared_ptr<PackManifestMessage> message);
    virtual void send_pack_request(PeerId peer_id,
                                   std::shared_ptr<PackRequestMessage> message);
    virtual void send_pack_file_chunk(
        PeerId peer_id,
        std::shared_ptr<PackFileChunkMessage> message);
    virtual void send_pack_transfer_done(
        PeerId peer_id,
        std::shared_ptr<PackTransferDoneMessage> message);
    // Staged-lobby sends (v13): like the pack-transfer sends, deliberately no
    // typed fast path — they always serialize and go through send(), so every
    // transport (including the in-process pair) exercises the real wire
    // encoding. A keyframe that does not fit one message goes in parts. An
    // oversize inner message serializes to nothing and is skipped here; the
    // OWNER detects that shape before sending (stage status Failed), never
    // mid-broadcast.
    virtual void send_staged_match_setup(
        PeerId peer_id,
        std::shared_ptr<StagedMatchSetupMessage> message);
    virtual void send_staged_match_keyframe(
        PeerId peer_id,
        std::shared_ptr<StagedMatchKeyframeMessage> message);

    [[nodiscard]] virtual std::vector<ReceivedMessage> poll() = 0;
    [[nodiscard]] virtual std::vector<TypedReceivedMessage> poll_typed();
    virtual void accept_connections() = 0;
    virtual void disconnect(PeerId peer_id) = 0;
    [[nodiscard]] virtual std::vector<PeerId> connected_peers() const = 0;

    // Must be queried from the poll() thread; see TransportLinkState.
    [[nodiscard]] virtual TransportLinkState link_state() const noexcept
    {
        return TransportLinkState::Connected;
    }

    // How many peers are in the middle of a message in parts: whose parts
    // this transport holds until the rest arrives. Poll thread only.
    [[nodiscard]] std::size_t peers_in_mid_message() const noexcept
    {
        return held_parts_.size();
    }

protected:
    // Hands each frame of a message to send(), back to back. A message that
    // cannot be sent (no frames: above kMaxMessagePayloadBytes) is logged and
    // skipped.
    void send_frames(PeerId peer_id, const MessageFrames& frames,
                     const char* what);

    // The one decode of a frame that arrived from a peer, through that
    // peer's MessagePartReceiver: an ordinary message decodes as
    // decode_received_message does; a part held until the rest of its
    // message arrives gives nullopt; the last part gives the whole message;
    // a part lost with the sequence it does not continue gives nullopt (the
    // peer goes on, as if the message had never been sent); a malformed part
    // gives Malformed for the peer. Parts held from an earlier link of the
    // peer (another ReceivedMessage::link) are dropped first: the new link
    // starts clean. Called on the poll() thread only.
    [[nodiscard]] std::optional<TypedReceivedMessage> decode_incoming(
        const ReceivedMessage& message);

    // Drops the held parts of every peer connected_peers() no longer lists,
    // so a peer that left in the middle of a message leaves no bytes behind.
    // Called after each pass of decode_incoming over one poll, on the poll()
    // thread, never under a lock connected_peers() takes.
    void drop_parts_of_departed_peers();

private:
    // Only peers in the middle of a message are here, with the link their
    // parts came on.
    struct HeldParts {
        std::uint32_t link = 0;
        MessagePartReceiver receiver;
    };
    std::map<PeerId, HeldParts> held_parts_;
};

// One poll, decoded once: poll_typed() on a typed transport, otherwise every
// raw poll() frame through its peer's part receiver and
// decode_received_message (a frame that fails to decode — bad envelope,
// unknown type, short payload, a throwing reader, a malformed part —
// arrives as a Malformed message for its peer; a part held until the rest
// of its message arrives gives nothing yet, and a part lost with its
// sequence gives nothing at all). Arrival order is kept.
[[nodiscard]] std::vector<TypedReceivedMessage> poll_decoded_messages(
    ITransport& transport);
// The lobby clients' one poll (SDL host/joiner, curses): poll_decoded_messages
// with everything that is not is_lobby_bound — Malformed included — dropped.
[[nodiscard]] std::vector<TypedReceivedMessage> poll_lobby_bound_messages(
    ITransport& transport);

struct TransportEnvelope {
    std::uint8_t protocol_version = kNetworkProtocolVersion;
    std::uint8_t message_type = 0;
    std::uint16_t payload_length = 0;
};

inline void append_transport_header(std::vector<std::uint8_t>& bytes,
                                    std::uint8_t message_type,
                                    std::uint16_t payload_length)
{
    bytes.push_back(kNetworkProtocolVersion);
    bytes.push_back(message_type);
    bytes.push_back(static_cast<std::uint8_t>(payload_length & 0xffu));
    bytes.push_back(static_cast<std::uint8_t>((payload_length >> 8) & 0xffu));
}

template <std::size_t N>
inline void write_transport_header(std::array<std::uint8_t, N>& bytes,
                                   std::uint8_t message_type,
                                   std::uint16_t payload_length)
{
    static_assert(N >= kTransportHeaderSize);
    bytes[0] = kNetworkProtocolVersion;
    bytes[1] = message_type;
    bytes[2] = static_cast<std::uint8_t>(payload_length & 0xffu);
    bytes[3] = static_cast<std::uint8_t>((payload_length >> 8) & 0xffu);
}

inline bool decode_transport_envelope(std::span<const std::uint8_t> bytes,
                                      TransportEnvelope& envelope) noexcept
{
    if (bytes.size() < kTransportHeaderSize ||
        bytes[0] != kNetworkProtocolVersion)
    {
        return false;
    }

    envelope.protocol_version = bytes[0];
    envelope.message_type = bytes[1];
    const std::uint16_t payload_lo = static_cast<std::uint16_t>(bytes[2]);
    const std::uint16_t payload_hi =
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[3]) << 8);
    envelope.payload_length =
        static_cast<std::uint16_t>(payload_lo | payload_hi);
    return true;
}

inline std::array<std::uint8_t, kSerializedHelloMessageSize>
serialize_hello(const HelloMessage& message)
{
    std::array<std::uint8_t, kSerializedHelloMessageSize> bytes{};
    write_transport_header(bytes, kHelloMessageType,
                           static_cast<std::uint16_t>(kSerializedHelloPayloadSize));

    bytes[kTransportHeaderSize + 0] = message.protocol_version;
    bytes[kTransportHeaderSize + 1] = message.min_protocol_version;
    bytes[kTransportHeaderSize + 2] = message.snapshot_format_version;

    for (std::size_t i = 0; i < kSessionTokenSize; ++i)
    {
        bytes[kTransportHeaderSize + 3 + i] = message.session_token[i];
    }

    const std::size_t hash_offset = kTransportHeaderSize + 3 + kSessionTokenSize;
    bytes[hash_offset + 0] =
        static_cast<std::uint8_t>(message.campaign_content_hash & 0xffu);
    bytes[hash_offset + 1] = static_cast<std::uint8_t>(
        (message.campaign_content_hash >> 8) & 0xffu);
    bytes[hash_offset + 2] = static_cast<std::uint8_t>(
        (message.campaign_content_hash >> 16) & 0xffu);
    bytes[hash_offset + 3] = static_cast<std::uint8_t>(
        (message.campaign_content_hash >> 24) & 0xffu);

    return bytes;
}

inline std::optional<HelloMessage> deserialize_hello_message(
    std::span<const std::uint8_t> bytes)
{
    if (bytes.size() != kSerializedHelloMessageSize)
    {
        return std::nullopt;
    }

    TransportEnvelope envelope;
    if (!decode_transport_envelope(bytes, envelope) ||
        envelope.message_type != kHelloMessageType ||
        envelope.payload_length != kSerializedHelloPayloadSize)
    {
        return std::nullopt;
    }

    HelloMessage message;
    message.protocol_version = bytes[kTransportHeaderSize + 0];
    message.min_protocol_version = bytes[kTransportHeaderSize + 1];
    message.snapshot_format_version = bytes[kTransportHeaderSize + 2];

    if (message.protocol_version != envelope.protocol_version ||
        message.min_protocol_version > message.protocol_version)
    {
        return std::nullopt;
    }

    for (std::size_t i = 0; i < kSessionTokenSize; ++i)
    {
        message.session_token[i] = bytes[kTransportHeaderSize + 3 + i];
    }

    const std::size_t hash_offset = kTransportHeaderSize + 3 + kSessionTokenSize;
    message.campaign_content_hash =
        static_cast<std::uint32_t>(bytes[hash_offset + 0]) |
        (static_cast<std::uint32_t>(bytes[hash_offset + 1]) << 8) |
        (static_cast<std::uint32_t>(bytes[hash_offset + 2]) << 16) |
        (static_cast<std::uint32_t>(bytes[hash_offset + 3]) << 24);
    return message;
}

} // namespace og::sim
