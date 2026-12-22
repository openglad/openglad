#pragma once

#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/sim_input_handler.h>
#include <openglad/gameplay/world_snapshot.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class GameWorld;
class walker;

namespace og::sim {

class SimEventLog;

enum class SnapshotCaptureMode : std::uint8_t {
    Consume,
    Peek,
};

enum class EventDeliveryMode : std::uint8_t {
    Drain,
    Skip,
};

// Which clients a forwarded event batch reaches.
enum class EventReach : std::uint8_t {
    // Clients seeded with the level's keyframe that confirmed ready.
    ReadyClients,
    // Every client sent the level's setup, seeded or not: a level end that
    // must reach the clients still waiting for their first keyframe.
    SetUpClients,
};

enum class SnapshotEntityListKind : std::uint8_t {
    Ob,
    Fx,
    Weap,
};

struct PendingRemovedEntity {
    std::uint32_t entity_id = 0;
    SnapshotEntityListKind list_kind = SnapshotEntityListKind::Ob;
};

// Phase 9 server-side snapshot bookkeeping. GameServer owns one of these per
// connected client and feeds it snapshots from capture_snapshot()/peek_snapshot().
struct PerClientState {
    std::uint32_t last_sent_tick = 0;
    std::unordered_map<std::uint32_t, EntitySnapshotDirtyMask> accumulated_dirty;
    std::vector<std::uint32_t> new_entity_ids;
    std::vector<PendingRemovedEntity> removed_entities;
    std::unordered_map<std::uint32_t, SnapshotEntityListKind> known_entity_lists;
    bool pending_grid_dirty = false;
    bool pending_grid_full_resend = false;
    std::vector<std::uint8_t> pending_full_grid_data;
    std::vector<GridTileSnapshot> pending_grid_dirty_tiles;
    // The same for every level of the mission but the entry level, by index
    // (entry i is level i + 1); only the grid fields of each are used.
    std::vector<MemberSnapshot> pending_member_grids;
};

void reset_client_snapshot_state(PerClientState& client_state) noexcept;
// The roster payload of an InitialSetup, collected from a world's entity
// lists (one entry per distinct guy). Shared by GameServer::build_initial_setup
// and the staged-lobby stager (og::server::MatchStage) so the staged and
// launch setups can never fork their roster payloads.
[[nodiscard]] std::vector<InitialSetupGuyData> collect_initial_setup_guys(
    const GameWorld& world);
void seed_client_snapshot_baseline(PerClientState& client_state,
                                   const WorldSnapshot& keyframe);
void accumulate_snapshot_for_client(PerClientState& client_state,
                                    const WorldSnapshot& snapshot);
WorldSnapshot consume_delta_snapshot_for_client(PerClientState& client_state,
                                                const WorldSnapshot& snapshot);

// Consecutive snapshot-hash mismatches (no intervening success) from one
// client before the server declares it unrecoverably desynced and disconnects
// it. Every mismatch forces a full keyframe, so an unbounded mismatch stream
// is both an infinite rubber-band for the client and a bandwidth
// amplification lever for a crafted one. A healthy heal clears within a few
// in-flight ticks; 120 (~4 seconds of ticks) is decisively pathological.
inline constexpr std::uint32_t kMaxConsecutiveSnapshotHashMismatches = 120;

// What the server did with the last BeltChange it processed (ABILITIES,
// protocol v23). Refusals are silent on the wire; this is how a caller (and
// a test) can tell which rule refused.
enum class BeltChangeVerdict : std::uint8_t {
    None,          // no BeltChange processed yet
    Accepted,
    SeatNotBound,  // the peer has no seat with that local_slot
    NoBody,        // the seat drives nothing
    DeadBody,      // the seat's body is dead
    StaleEntity,   // the seat drives a different walker than the one named
    NoGuyRecord,   // the body has no guy record (summon, raised dead, host)
};

// One bound seat of a connected peer: a peer may bind up to MAX_PLAYERS local
// seats (local_slot selects the peer's InputState slot), each mapped to a
// GLOBAL player_index < kMaxGlobalPlayers.
struct BoundPlayer {
    std::uint8_t local_slot = 0;
    std::size_t player_index = 0;
    short team_num = 0;
    walker* control = nullptr;
    bool resume_in_dead_state = false;
    std::unordered_map<std::uint32_t, PlayerInput> pending_inputs = {};
    PlayerInput last_known_input = {};
    std::uint32_t last_received_input_tick = 0;
};

struct ConnectedClientState {
    PerClientState snapshot_state;
    // Keep hashes in send order so same-tick keyframe resends remain strict.
    std::unordered_map<std::uint32_t, std::deque<std::uint32_t>>
        expected_snapshot_hashes;
    std::uint32_t consecutive_hash_mismatches = 0;
    // Bound seats, kept sorted by local_slot (bind_player upserts by slot).
    std::vector<BoundPlayer> bound_players;
    bool has_initial_snapshot = false;
    bool initial_setup_sent = false;
    bool client_ready = false;
    bool allow_initial_keyframe_without_ready = false;
    bool budget_pending_keyframe = false;
    bool force_keyframe = false;
    // Set only by a lobby-to-gameplay handoff for a connected peer that owns
    // no seats. Such a peer may complete a fresh zero-token Hello and receives
    // the same InitialSetup/snapshot stream as a player; arbitrary transport
    // arrivals remain unauthorized reconnect attempts.
    bool spectator_admitted = false;
    SessionToken session_token = kZeroSessionToken;
    std::uint64_t last_received_input_ms = 0;
    std::uint64_t last_pause_request_ms = 0;
    // Ready handshake deadline, stamped whenever an initial/catch-up keyframe
    // resets client_ready. While the level-start launch gate holds tick 1 for
    // this client (see GameServer::step), a seeded client that never confirms
    // within DISCONNECT_TIMEOUT_MS is cut by the starvation machinery so the
    // gate is always bounded. 0 = no keyframe outstanding. Local (same-
    // process) peers are exempt, as with every liveness cut.
    std::uint64_t ready_deadline_ms = 0;

    [[nodiscard]] bool has_player_binding() const noexcept
    {
        return !bound_players.empty();
    }
};

struct DisconnectedPlayer {
    SessionToken session_token = kZeroSessionToken;
    // Seat slot on the disconnected peer; every seat of one peer shares the
    // peer's session token, so reconnects rebind all matching entries.
    std::uint8_t local_slot = 0;
    std::size_t player_index = 0;
    short team_num = 0;
    walker* control = nullptr;
    PlayerInput repeated_input = {};
    std::uint64_t grace_started_at_ms = 0;
    std::uint64_t disconnected_at_ms = 0;
    bool ai_control_enabled = false;
    bool was_host = false;
};

struct DisconnectedSpectator {
    SessionToken session_token = kZeroSessionToken;
    std::uint64_t disconnected_at_ms = 0;
    bool was_host = false;
};

struct PendingExitPromptState {
    std::int16_t destination_level = -1;
    bool withdraw_prompt = false;
    std::string prompt_text;
    std::uint64_t opened_at_ms = 0;
    std::size_t triggering_player_index = static_cast<std::size_t>(-1);
};

struct PendingPauseState {
    std::size_t player_index = static_cast<std::size_t>(-1);
    std::string player_name;
    std::uint64_t opened_at_ms = 0;
};

class GameServer
{
public:
    GameServer(GameWorld& world, SimEventLog& events, ITransport& transport);

    void connect_client(PeerId peer_id);
    // Admit a lobby-authorized, zero-seat peer to the gameplay stream. This is
    // intentionally distinct from connect_client(): transport discovery alone
    // must not let an unknown zero-token connection become a spectator.
    void connect_spectator(PeerId peer_id);
    void disconnect_client(PeerId peer_id);
    // Declare a peer to live in THIS process (an in-process client of the
    // local transport shadow). Same-process peers are never liveness- or
    // desync-disconnected: "timing out" a peer that shares our event loop is
    // definitionally a bookkeeping bug, and closing its transport makes the
    // very next local send throw ("InProcessTransport peer N is not
    // connected" — the app dies). Remote peers keep the full timeout and
    // strike-out semantics. Idempotent; cleared when the peer disconnects.
    void mark_peer_local(PeerId peer_id);
    // Upserts the peer's seat keyed by local_slot (defaults keep historic
    // single-seat callers source-compatible: their one binding is slot 0).
    void bind_player(PeerId peer_id,
                     std::size_t player_index,
                     short team_num,
                     walker* control = nullptr,
                     std::uint8_t local_slot = 0);
    void set_player_control(std::size_t player_index, walker* control) noexcept;
    [[nodiscard]] walker* player_control(std::size_t player_index) const noexcept;

    void poll_incoming_messages();
    void poll_incoming_messages(int max_messages);
    [[nodiscard]] int messages_drained_last_call() const noexcept
    {
        return messages_drained_last_call_;
    }
    [[nodiscard]] std::size_t pending_inbound_message_count() const noexcept
    {
        return pending_inbound_messages_.size();
    }
    void send_initial_snapshot(
        PeerId peer_id,
        SnapshotCaptureMode capture_mode = SnapshotCaptureMode::Consume);
    void send_initial_snapshots(
        SnapshotCaptureMode capture_mode = SnapshotCaptureMode::Consume);
    // Sends `batch` in batches of at most kMaxEventBatchEvents events each, in
    // order, to the clients `reach` names.
    void forward_event_batch(const SimEventBatch& batch,
                             EventReach reach = EventReach::ReadyClients);
    void broadcast_current_state(
        SnapshotCaptureMode capture_mode = SnapshotCaptureMode::Consume,
        EventDeliveryMode event_mode = EventDeliveryMode::Drain);
    void step();

    void set_wall_clock_ms_source(std::function<std::uint64_t()> source);

    // In return-to-lobby mode a completed level does NOT auto-advance into the
    // next level in the same session. Instead the server persists per-player
    // progress + advances the campaign cursor (the on_level_transition /
    // on_exit_accepted / on_withdraw_accepted hooks finalize-only, without
    // loading the next level) and every display ends its session (terminal
    // EndGame), so each peer's glad_main returns to the team-build menu —
    // matching single-player. The next level is started fresh from the menu over
    // the persisted connection. Off (default) preserves the in-session
    // auto-advance used by tests/local split-screen.
    void set_return_to_lobby_mode(bool enabled) noexcept
    {
        return_to_lobby_mode_ = enabled;
    }
    [[nodiscard]] bool return_to_lobby_mode() const noexcept
    {
        return return_to_lobby_mode_;
    }
    // The largest payload a state may have before compression
    // (kMaxMessagePayloadBytes unless lowered; a test lowers it to reach it).
    // A keyframe above it cannot be sent, even in parts: the mission ends for
    // every player with kLevelTooLargeText, the way "Quit this mission" ends
    // it (no win, nothing saved as cleared). The bound is measured at every
    // broadcast, at every client's first keyframe of a level and when a level
    // loads in-session.
    void set_max_message_payload_bytes(std::size_t bytes) noexcept
    {
        max_message_payload_bytes_ = std::min(bytes, kMaxMessagePayloadBytes);
    }

    [[nodiscard]] bool pending_exit_prompt() const noexcept
    {
        return pending_exit_prompt_state_.has_value();
    }
    [[nodiscard]] bool paused() const noexcept
    {
        return pending_pause_state_.has_value();
    }
    [[nodiscard]] BeltChangeVerdict last_belt_change_verdict() const noexcept
    {
        return last_belt_change_verdict_;
    }
    [[nodiscard]] std::size_t snapshot_hash_mismatch_count() const noexcept
    {
        return snapshot_hash_mismatch_count_;
    }

    [[nodiscard]] const std::vector<TypedReceivedMessage>&
    last_polled_messages() const noexcept
    {
        return last_polled_messages_;
    }
    [[nodiscard]] const std::vector<DisconnectedPlayer>&
    disconnected_players() const noexcept
    {
        return disconnected_players_;
    }

#ifdef TESTING
    // Transport receipt edge for real-socket integration tests. Poll and
    // classify inbound messages without advancing the authoritative world;
    // callers can then wait until a named player's input tick is queued before
    // asking step() to consume it.
    void testing_poll_transport_without_step();
    [[nodiscard]] std::uint32_t testing_last_received_input_tick(
        std::size_t player_index) const noexcept;
#endif

    std::function<bool(int level_id)> on_level_transition;
    std::function<void()> on_save_sync;
    std::function<bool(int destination)> on_exit_accepted;
    std::function<bool(int destination)> on_withdraw_accepted;

private:
    void synchronize_transport_peers();
    void apply_transport_disconnects();
    void handle_transport_disconnect(
        PeerId peer_id,
        bool close_transport,
        std::optional<std::uint64_t> grace_started_at_ms = std::nullopt);
    [[nodiscard]] bool apply_polled_inputs(std::uint32_t expected_tick);
    void process_non_input_messages(std::uint32_t expected_tick);
    void update_timeouts();
    void update_disconnected_players(std::uint64_t now_ms);
    [[nodiscard]] bool is_local_peer(PeerId peer_id) const noexcept;
    // Restart every connected client's input-starvation clock. Called when a
    // UI suspension (pause / exit prompt) lifts: while one is pending the
    // pausing machine legitimately sends no input (its menu blocks the game
    // loop), and the per-step forced keyframes make every client answer hash
    // checks — outbound activity that suppresses its heartbeats — so
    // last_received_input_ms freezes for the whole suspension. None of that
    // window may count against DISCONNECT_TIMEOUT_MS; a genuinely dead peer
    // still times out one full window after the resume.
    void restamp_input_freshness();
    void process_disconnected_players(std::uint32_t expected_tick);
    void clear_pending_exit_prompt();
    void clear_pause_state();
    // `player_answered` is false for a timeout or a dead trigger: only a
    // player's own "no" can open the classic follow-up prompt.
    void handle_exit_prompt_response(bool accepted, bool player_answered);
    // Make `prompt` the pending exit prompt: the world's prompt flags, and
    // the broadcast to the trigger seat's peer (everyone when no peer owns it).
    void open_exit_prompt(const PendingExitPromptState& prompt);
    // Withdraw ALL players to the current level (any peer's "quit this mission").
    void abort_level_for_all();
    // The same withdraw when the state has grown past the payload bound: the
    // last state cannot be sent, and the level end carries kLevelTooLargeText.
    // Nothing more is broadcast until a level loads.
    void end_mission_too_large();
    // Why every player is withdrawn.
    enum class WithdrawCause : std::uint8_t {
        // A player chose "Quit this mission": the last state goes out first,
        // and the level ends only when the withdraw hook took the withdraw.
        PlayerQuit,
        // The state has grown past the payload bound: it cannot be sent, and
        // the level ends regardless, with kLevelTooLargeText, for every
        // client sent the level's setup. A level too large before its first
        // tick runs no withdraw hook: nothing was played to undo, and the
        // level would only load as large again.
        StateTooLarge,
    };
    // The withdraw both share. The level end is terminal unless the hook
    // loaded a level in-session.
    void withdraw_every_player(WithdrawCause cause);
    [[nodiscard]] bool handle_level_transition(std::int16_t next_level);
    // Forward an EndGame (plus palette/redraw, and SetEnd when `terminal`) to
    // the displays `reach` names, so each shows the results screen and,
    // when terminal, returns to the menu. Used by the exit-portal / withdraw
    // paths (the win path's EndGame is already synthesized by
    // broadcast_current_state). `reason` is why the server ended the level,
    // which the displays say.
    void forward_level_end_to_clients(int ending, int next_level, bool terminal,
                                      std::string_view reason = {},
                                      EventReach reach = EventReach::ReadyClients);
    // A client's first keyframe of the level, after its setup: false, with
    // nothing sent and the client left unseeded, when the state is above the
    // payload bound.
    [[nodiscard]] bool send_first_keyframe(PeerId peer_id,
                                           SnapshotCaptureMode capture_mode);
    // Exit acceptance can finalize and load the next world synchronously,
    // outside the normal tick broadcast. Flush one full old-level snapshot
    // first so every EndGame consumer folds the authoritative score/tick.
    void send_forced_keyframe_to_ready_clients();
    void handle_pause_request(PeerId peer_id);
    void handle_pause_response();
    void handle_belt_change(ConnectedClientState& client,
                            const BeltChangeMessage& message);
    void handle_hello(PeerId peer_id, const HelloMessage& message);
    void handle_heartbeat(PeerId peer_id);
    void prepare_clients_for_loaded_level();
    void rebind_players_for_loaded_level();
    void remember_snapshot_hash(ConnectedClientState& client,
                                const WorldSnapshot& snapshot,
                                bool expect_client_hash_check = true);
    [[nodiscard]] std::size_t infer_exit_triggering_player_index() const noexcept;
    void maybe_send_control_change(std::size_t player_index, walker* control);
    // CTF respawn reclaim: a revived player walker keeps its user tag, but a
    // player whose control was nulled at death (no fallback body) has no
    // rebind path through sim_find_next_control (which only claims user==-1
    // walkers). During an active CTF/scripted match, find the live walker
    // still
    // wearing this player's exact user tag so the caller can rebind it.
    [[nodiscard]] walker* find_match_reclaim_control(
        std::size_t player_index) const;
    void maybe_resolve_world_events(SimEventBatch& batch, WorldSnapshot& snapshot);
    void maybe_broadcast_special_state();
    [[nodiscard]] SessionToken allocate_session_token();
    [[nodiscard]] std::uint64_t now_ms() const;
    [[nodiscard]] InitialSetupMessage build_initial_setup(PeerId peer_id) const;
    void send_initial_setup(PeerId peer_id);
    [[nodiscard]] bool should_send_to_client(const ConnectedClientState& client) const;
    [[nodiscard]] bool should_send_keyframe(const ConnectedClientState& client,
                                            const WorldSnapshot& snapshot) const;
    // LEVEL-START LAUNCH GATE (#239). True while this level has never ticked
    // (level_tick_count == 0) and any client is still mid-handshake — seeded
    // but not ready, or re-setup but still owed its keyframe (the level-
    // transition limbo prepare_clients_for_loaded_level leaves behind). While
    // closed, step() holds world_.tick() AND the event drain, so the tick-1
    // batch (level on_load announcements, mode-init text) is drained only
    // when every seeded client is past should_send_to_client. Mid-level
    // joins never close it (the gate is level-start-only), and a client that
    // never readies is cut at ready_deadline_ms, so the gate is bounded.
    [[nodiscard]] bool launch_gate_closed() const;
    // The narrow broadcast used while the launch gate is closed: serve
    // initial setups + catch-up keyframes to clients that lack one (the
    // existing send_initial_snapshot / catch-up shapes, Peek capture) and
    // send NOTHING to already-seeded clients — no per-step tick-0 keyframe
    // storm, and never an event drain.
    void broadcast_launch_handshake();
    [[nodiscard]] PlayerInput select_effective_input(BoundPlayer& seat,
                                                     std::uint32_t expected_tick);

    GameWorld& world_;
    SimEventLog& events_;
    ITransport& transport_;
    std::vector<PeerId> connected_transport_peers_;
    std::vector<PeerId> pending_transport_disconnects_;
    std::unordered_map<PeerId, ConnectedClientState> clients_;
    std::vector<DisconnectedPlayer> disconnected_players_;
    std::vector<DisconnectedSpectator> disconnected_spectators_;
    std::array<walker*, kMaxGlobalPlayers> player_controls_ = {};
    std::array<SimInputDebounce, kMaxGlobalPlayers> player_input_debounce_ = {};
    std::vector<TypedReceivedMessage> last_polled_messages_;
    std::deque<TypedReceivedMessage> pending_inbound_messages_;
    int messages_drained_last_call_ = 0;
    std::optional<PendingExitPromptState> pending_exit_prompt_state_ =
        std::nullopt;
    std::optional<PendingPauseState> pending_pause_state_ = std::nullopt;
    BeltChangeVerdict last_belt_change_verdict_ = BeltChangeVerdict::None;
    std::size_t snapshot_hash_mismatch_count_ = 0;
    std::uint32_t next_sim_event_sequence_ = 1;
    std::uint32_t next_game_flow_event_sequence_ = 1;
    // The ready-resetting setup generation stamped into every InitialSetup
    // (v13). Bumped once per prepare_clients_for_loaded_level: clients detect
    // a re-setup that expects a fresh ClientReady even when the level id is
    // unchanged (same-level reload after "Quit this mission"), while
    // mid-level resends (control mapping, reconnect) keep the generation and
    // stay non-transitional.
    std::uint32_t setup_generation_ = 1;
    std::optional<PeerId> host_peer_id_ = std::nullopt;
    // Sorted peer ids living in this process (see mark_peer_local).
    std::vector<PeerId> local_peer_ids_;
    std::function<std::uint64_t()> wall_clock_ms_source_;
    bool return_to_lobby_mode_ = false;
    std::size_t max_message_payload_bytes_ = kMaxMessagePayloadBytes;
    // Set when the mission ended for its size; cleared when a level loads.
    bool ended_too_large_ = false;
};

} // namespace og::sim
