#include <openglad/gameplay/game_server.h>

#include <openglad/core/constants.h>
#include <openglad/core/runtime_trace.h>
#include <openglad/core/test_trace.h>
#include <openglad/core/util.h>
#include <openglad/gameplay/mode/mode_state.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/damage_number_event.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_state_net.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/possession.h>
#include <openglad/gameplay/sim_control_policy.h>
#include <openglad/gameplay/sim_emit.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstddef>
#include <format>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace
{

using EntityListKind = og::sim::SnapshotEntityListKind;
using PendingRemovedEntity = og::sim::PendingRemovedEntity;

constexpr std::size_t kMaxKeyframesPerTick = 2;

struct ServerPollResult {
    std::vector<og::sim::TypedReceivedMessage> messages;
    std::vector<og::sim::PeerId> malformed_peers;
};

bool contains_entity_id(const std::vector<std::uint32_t>& ids,
                        std::uint32_t entity_id)
{
    return std::find(ids.begin(), ids.end(), entity_id) != ids.end();
}

void erase_entity_id(std::vector<std::uint32_t>& ids, std::uint32_t entity_id)
{
    ids.erase(std::remove(ids.begin(), ids.end(), entity_id), ids.end());
}

void insert_peer_id_sorted(std::vector<og::sim::PeerId>& peers,
                           og::sim::PeerId peer_id)
{
    const auto it = std::lower_bound(peers.begin(), peers.end(), peer_id);
    if (it == peers.end() || *it != peer_id)
        peers.insert(it, peer_id);
}

void erase_peer_id_sorted(std::vector<og::sim::PeerId>& peers,
                          og::sim::PeerId peer_id)
{
    const auto it = std::lower_bound(peers.begin(), peers.end(), peer_id);
    if (it != peers.end() && *it == peer_id)
        peers.erase(it);
}

bool typed_messages_include_peer(
    const std::vector<og::sim::TypedReceivedMessage>& messages,
    og::sim::PeerId peer_id)
{
    return std::any_of(messages.begin(), messages.end(),
                       [peer_id](const og::sim::TypedReceivedMessage& message) {
                           return message.peer_id == peer_id;
                       });
}

bool dirty_mask_has_bits(const og::sim::EntitySnapshotDirtyMask& mask) noexcept
{
    return mask[0] != 0 || mask[1] != 0;
}

bool is_removed_entity_sentinel(const og::sim::EntitySnapshot& entity) noexcept
{
    return entity.dirty_mask[0] == 0 && entity.dirty_mask[1] == 0;
}

bool contains_removed_entity(
    const std::vector<PendingRemovedEntity>& removed_entities,
    std::uint32_t entity_id)
{
    return std::find_if(
               removed_entities.begin(), removed_entities.end(),
               [entity_id](const PendingRemovedEntity& removed_entity) {
                   return removed_entity.entity_id == entity_id;
               }) != removed_entities.end();
}

void upsert_grid_dirty_tile(std::vector<og::sim::GridTileSnapshot>& tiles,
                            const og::sim::GridTileSnapshot& tile)
{
    const auto it = std::find_if(
        tiles.begin(), tiles.end(),
        [&tile](const og::sim::GridTileSnapshot& existing) {
            return existing.x == tile.x && existing.y == tile.y;
        });
    if (it == tiles.end())
    {
        tiles.push_back(tile);
    }
    else
    {
        *it = tile;
    }
}

// The grid one level owes a client since its last delta: the entry level's
// four pending fields of PerClientState, or another level's grid fields of
// its pending_member_grids entry. One rule for both.
struct PendingGrid
{
    bool& dirty;
    bool& full_resend;
    std::vector<std::uint8_t>& full_grid_data;
    std::vector<og::sim::GridTileSnapshot>& dirty_tiles;
};

PendingGrid entry_level_pending_grid(og::sim::PerClientState& client_state)
{
    return {client_state.pending_grid_dirty, client_state.pending_grid_full_resend,
            client_state.pending_full_grid_data, client_state.pending_grid_dirty_tiles};
}

PendingGrid member_pending_grid(og::sim::MemberSnapshot& member)
{
    return {member.grid_dirty, member.grid_full_resend, member.full_grid_data,
            member.grid_dirty_tiles};
}

template <typename GridSnapshot>
void accumulate_grid(PendingGrid pending, const GridSnapshot& snapshot)
{
    if (snapshot.grid_full_resend)
    {
        pending.dirty = true;
        pending.full_resend = true;
        pending.full_grid_data = snapshot.full_grid_data;
        pending.dirty_tiles.clear();
    }

    if (snapshot.grid_dirty)
        pending.dirty = true;

    for (const auto& tile : snapshot.grid_dirty_tiles)
        upsert_grid_dirty_tile(pending.dirty_tiles, tile);
}

// Writes what the level owes into the delta's grid fields and forgets it.
template <typename GridSnapshot>
void hand_out_pending_grid(PendingGrid pending, GridSnapshot& delta)
{
    delta.grid_dirty = pending.dirty;
    delta.grid_full_resend = pending.full_resend;
    delta.full_grid_data = pending.full_resend ? pending.full_grid_data
                                               : std::vector<std::uint8_t>{};
    delta.grid_dirty_tiles = pending.dirty_tiles;
    pending.dirty = false;
    pending.full_resend = false;
    pending.full_grid_data.clear();
    pending.dirty_tiles.clear();
}

void accumulate_grid_for_client(og::sim::PerClientState& client_state,
                                const og::sim::WorldSnapshot& snapshot)
{
    accumulate_grid(entry_level_pending_grid(client_state), snapshot);
    client_state.pending_member_grids.resize(snapshot.members.size());
    for (std::size_t i = 0; i < snapshot.members.size(); ++i)
    {
        accumulate_grid(member_pending_grid(client_state.pending_member_grids[i]),
                        snapshot.members[i]);
    }
}

void collect_snapshot_entity_lists(
    const og::sim::WorldSnapshot& snapshot,
    std::unordered_map<std::uint32_t, EntityListKind>& entity_lists)
{
    entity_lists.clear();
    entity_lists.reserve(snapshot.oblist.size() + snapshot.fxlist.size() +
                         snapshot.weaplist.size());

    const auto collect =
        [&entity_lists](const auto& entities, EntityListKind list_kind) {
            for (const auto& entity : entities)
                entity_lists[entity.entity_id] = list_kind;
        };

    collect(snapshot.oblist, EntityListKind::Ob);
    collect(snapshot.fxlist, EntityListKind::Fx);
    collect(snapshot.weaplist, EntityListKind::Weap);
}

std::vector<og::sim::EntitySnapshot> select_delta_entities(
    const std::vector<og::sim::EntitySnapshot>& current_entities,
    const og::sim::PerClientState& client_state)
{
    std::vector<og::sim::EntitySnapshot> selected;
    selected.reserve(current_entities.size());

    for (const auto& entity : current_entities)
    {
        og::sim::EntitySnapshot delta_entity = entity;
        if (contains_entity_id(client_state.new_entity_ids, entity.entity_id))
        {
            delta_entity.dirty_mask[0] = ~0ULL;
            delta_entity.dirty_mask[1] = ~0ULL;
            selected.push_back(delta_entity);
            continue;
        }

        const auto mask_it = client_state.accumulated_dirty.find(entity.entity_id);
        if (mask_it != client_state.accumulated_dirty.end() &&
            dirty_mask_has_bits(mask_it->second))
        {
            delta_entity.dirty_mask[0] = mask_it->second[0];
            delta_entity.dirty_mask[1] = mask_it->second[1];
        }
        else
        {
            delta_entity.dirty_mask[0] = 1ULL << og::dirty::BIT_ENTITY_ID;
            delta_entity.dirty_mask[1] = 0;
        }
        selected.push_back(delta_entity);
    }

    return selected;
}

void append_removed_entity_sentinels(
    std::vector<og::sim::EntitySnapshot>& entities,
    const std::vector<PendingRemovedEntity>& removed_entities,
    EntityListKind list_kind)
{
    for (const PendingRemovedEntity& removed_entity : removed_entities)
    {
        if (removed_entity.list_kind != list_kind)
            continue;

        og::sim::EntitySnapshot sentinel;
        sentinel.entity_id = removed_entity.entity_id;
        sentinel.guy_id = og::sim::kNoGuyId;
        entities.push_back(sentinel);
    }
}

void collect_removed_entity_ids(
    const std::vector<og::sim::EntitySnapshot>& entities,
    std::vector<std::uint32_t>& removed_entity_ids)
{
    for (const auto& entity : entities)
    {
        if (is_removed_entity_sentinel(entity))
            removed_entity_ids.push_back(entity.entity_id);
    }
}

void remember_sent_entity_lists(og::sim::PerClientState& client_state,
                                const std::vector<og::sim::EntitySnapshot>& entities,
                                EntityListKind list_kind)
{
    for (const auto& entity : entities)
    {
        if (is_removed_entity_sentinel(entity))
            continue;
        client_state.known_entity_lists[entity.entity_id] = list_kind;
    }
}

bool player_input_has_activity(const PlayerInput& input)
{
    for (int key = 0; key < NUM_INPUT_KEYS; ++key)
    {
        if (input.held[key] || input.pressed[key])
            return true;
    }
    // New Ability Select: a belt entry is activity too.
    return input.belt_cast != 0;
}

const PlayerInput& select_player_input(const InputState& input,
                                       std::size_t player_index)
{
    const std::size_t bounded_index = std::min(
        player_index, static_cast<std::size_t>(MAX_PLAYERS - 1));
    if (player_input_has_activity(input.players[bounded_index]))
        return input.players[bounded_index];

    const PlayerInput* only_active_input = nullptr;
    for (int index = 0; index < MAX_PLAYERS; ++index)
    {
        if (!player_input_has_activity(input.players[index]))
            continue;
        if (only_active_input != nullptr)
            return input.players[bounded_index];
        only_active_input = &input.players[index];
    }

    return only_active_input != nullptr ? *only_active_input
                                        : input.players[bounded_index];
}

// Per-seat input pick. Multi-binding peers use STRICT slot mapping (seat k
// reads InputState slot k); single-binding peers keep the historic
// single-active-slot heuristic above, which lets legacy clients (text/curses,
// old tests) send in slot 0 while being bound to any global player index.
const PlayerInput& select_seat_input(const InputState& input,
                                     const og::sim::BoundPlayer& seat,
                                     bool strict_slot_mapping)
{
    if (strict_slot_mapping)
    {
        const std::size_t slot = std::min(
            static_cast<std::size_t>(seat.local_slot),
            static_cast<std::size_t>(MAX_PLAYERS - 1));
        return input.players[slot];
    }
    return select_player_input(input, seat.player_index);
}

bool contains_event_kind(const og::sim::SimEventBatch& batch,
                         og::sim::EventKind kind) noexcept
{
    return std::any_of(
        batch.events.begin(),
        batch.events.end(),
        [kind](const og::sim::Event& event) { return event.kind == kind; });
}

bool contains_endgame_event(const og::sim::SimEventBatch& batch) noexcept
{
    return contains_event_kind(batch, og::sim::EventKind::EndGame);
}

std::uint8_t palette_id_from_event_value(std::uint32_t value) noexcept
{
    return value == 0u ? 0u : 1u;
}

// Folds one damaged tile into the grid block of the level it is in (the
// entry level's or a member's of the tail).
template <typename GridSnapshot>
void fold_damaged_tile(GridSnapshot& grid, short tx, short ty, std::uint8_t value)
{
    bool present = false;
    for (auto& tile : grid.grid_dirty_tiles)
    {
        if (tile.x == tx && tile.y == ty)
        {
            tile.value = value;
            present = true;
            break;
        }
    }
    if (!present && !grid.grid_full_resend)
    {
        grid.grid_dirty = true;
        grid.grid_dirty_tiles.push_back({tx, ty, value});
    }
}

void apply_authoritative_event_state(GameWorld& world,
                                     const og::sim::SimEventBatch& batch,
                                     og::sim::WorldSnapshot& snapshot)
{
    for (const auto& event : batch.events)
    {
        switch (event.kind)
        {
        case og::sim::EventKind::SetPalette:
        {
            const std::uint8_t palette_id = palette_id_from_event_value(event.a);
            world.current_palette_id = palette_id;
            snapshot.current_palette_id = palette_id;
            break;
        }
        case og::sim::EventKind::DamageTile:
        {
            // Tile damage is a deterministic world-state mutation routed
            // through the sim event log (matching master, where the screen
            // event consumer calls damage_tile). The authoritative server
            // applies it here so the grid mutates server-side and the change
            // propagates to clients via the snapshot grid-sync. The snapshot
            // for this tick has already been captured, so fold the damaged
            // tile into it directly (mirroring the SetPalette pattern) instead
            // of stranding it for the next keyframe.
            // The tile is damaged in the level of the mission the event
            // happened in, and folds into that level's grid block.
            const short xpix = static_cast<short>(event.a);
            const short ypix = static_cast<short>(event.b);
            GameWorld* const level = og::mission::level_at(world, event.level);
            if (level != nullptr && level->damage_tile(xpix, ypix))
            {
                const short tx = static_cast<short>(xpix / GRID_SIZE);
                const short ty = static_cast<short>(ypix / GRID_SIZE);
                // damage_tile is the one bounds verdict: a non-zero return
                // already means the grid is valid and (tx, ty) lies inside it.
                const std::size_t gi =
                    static_cast<std::size_t>(ty) * level->grid.w + static_cast<std::size_t>(tx);
                const std::uint8_t value = level->grid.data[gi];
                if (event.level == 0)
                    fold_damaged_tile(snapshot, tx, ty, value);
                else
                    fold_damaged_tile(snapshot.members[event.level - 1u], tx, ty, value);
            }
            break;
        }
        default:
            break;
        }
    }
}

template <typename EntityList>
void consume_hurt_flash_in_entities(const EntityList& entities)
{
    for (const auto& entry : entities)
    {
        walker* const entity = entry.get();
        if (entity != nullptr && entity->hurt_flash())
            entity->set_hurt_flash(false);
    }
}

void consume_authoritative_visual_transients(GameWorld& world,
                                             og::sim::SnapshotCaptureMode mode)
{
    if (mode != og::sim::SnapshotCaptureMode::Consume)
        return;

    // Every level of the mission (the world alone when it is none).
    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        GameWorld& level = *og::mission::level_at(world, index);
        consume_hurt_flash_in_entities(level.oblist);
        consume_hurt_flash_in_entities(level.fxlist);
        consume_hurt_flash_in_entities(level.weaplist);
    }
}

ServerPollResult poll_server_messages(
    og::sim::ITransport& transport)
{
    // One decode (og::sim::poll_decoded_messages) and one acceptance rule
    // (og::sim::is_server_bound) for raw and typed transports alike: a peer
    // whose frame is Malformed or not server-bound is marked, and nothing it
    // sends after that in this poll is forwarded.
    ServerPollResult result;
    std::unordered_set<og::sim::PeerId> malformed_peers;
    for (og::sim::TypedReceivedMessage& message :
         og::sim::poll_decoded_messages(transport))
    {
        if (malformed_peers.contains(message.peer_id))
            continue;
        if (!og::sim::is_server_bound(message.kind))
        {
            malformed_peers.insert(message.peer_id);
            continue;
        }

        result.messages.push_back(std::move(message));
    }

    result.malformed_peers.assign(malformed_peers.begin(), malformed_peers.end());
    std::sort(result.malformed_peers.begin(), result.malformed_peers.end());
    return result;
}

og::sim::WorldSnapshot capture_server_snapshot(GameWorld& world,
                                               og::sim::SnapshotCaptureMode mode)
{
    if (mode == og::sim::SnapshotCaptureMode::Peek)
        return og::sim::peek_snapshot(world);
    return og::sim::capture_snapshot(world);
}

og::sim::MeasuredKeyframe capture_server_keyframe(GameWorld& world,
                                                  og::sim::SnapshotCaptureMode mode)
{
    if (mode == og::sim::SnapshotCaptureMode::Peek)
        return og::sim::peek_measured_keyframe(world);
    return og::sim::capture_measured_keyframe(world);
}

// `batch` as batches of at most kMaxEventBatchEvents events, in order, each
// numbered from `next_sequence` on (which it advances): none for no events.
std::vector<og::sim::SimEventBatch> bounded_event_batches(
    og::sim::SimEventBatch batch, std::uint32_t& next_sequence)
{
    std::vector<og::sim::SimEventBatch> batches;
    for (std::size_t first = 0; first < batch.events.size();
         first += og::sim::kMaxEventBatchEvents)
    {
        const std::size_t last =
            std::min(batch.events.size(), first + og::sim::kMaxEventBatchEvents);
        og::sim::SimEventBatch& part = batches.emplace_back();
        part.sequence = next_sequence++;
        part.events.assign(
            std::make_move_iterator(batch.events.begin() +
                                    static_cast<std::ptrdiff_t>(first)),
            std::make_move_iterator(batch.events.begin() +
                                    static_cast<std::ptrdiff_t>(last)));
    }
    return batches;
}

bool has_living_member_for_any_bound_team(
    const GameWorld& world,
    const std::unordered_map<og::sim::PeerId, og::sim::ConnectedClientState>& clients,
    const std::vector<og::sim::DisconnectedPlayer>& disconnected_players) noexcept
{
    std::array<bool, MAX_TEAM + 1> tracked_teams = {};
    auto track_team = [&tracked_teams](short team_num) {
        if (team_num >= 0 &&
            team_num < static_cast<short>(tracked_teams.size()))
        {
            tracked_teams[static_cast<std::size_t>(team_num)] = true;
        }
    };

    for (const auto& [peer_id, client] : clients)
    {
        (void)peer_id;
        for (const og::sim::BoundPlayer& seat : client.bound_players)
            track_team(seat.team_num);
    }

    for (const og::sim::DisconnectedPlayer& disconnected : disconnected_players)
        track_team(disconnected.team_num);

    // Every level of the mission: the team is wiped only when no level holds
    // a living member.
    return og::mission::find_object(world, [&tracked_teams](const walker& entity) {
               const unsigned char team_num = entity.team_num();
               return !entity.dead() && entity.query_order() == Order::Living &&
                      team_num < tracked_teams.size() && tracked_teams[team_num];
           }) != nullptr;
}


std::string player_name_from_control(const walker* control,
                                     std::size_t player_index)
{
    if (control != nullptr)
    {
        if (control->myguy != nullptr && !control->myguy->name.empty())
            return control->myguy->name;
        if (control->stats() != nullptr && !control->stats()->name.empty())
            return control->stats()->name;
    }

    return std::format("Player {}", player_index + 1);
}

// Leaves belt_cast alone on purpose: a seat repeated while disconnected
// (or carried as last_known_input) holding a belt key keeps casting the same
// entry each tick, exactly as a held classic Special repeats.
void clear_pressed(PlayerInput& input)
{
    for (bool& pressed : input.pressed)
        pressed = false;
}

bool session_tokens_equal(const og::sim::SessionToken& lhs,
                          const og::sim::SessionToken& rhs) noexcept
{
    std::uint8_t diff = 0;
    for (std::size_t index = 0; index < lhs.size(); ++index)
        diff |= static_cast<std::uint8_t>(lhs[index] ^ rhs[index]);
    return diff == 0;
}

} // namespace

namespace og::sim {

// Shared with the staged-lobby stager (og::server::MatchStage builds the
// broadcast InitialSetup from its dormant world), so the staged setup and the
// launch setup can never fork their roster payloads.
std::vector<og::sim::InitialSetupGuyData> collect_initial_setup_guys(
    const GameWorld& world)
{
    std::unordered_set<std::int32_t> seen_ids;
    std::vector<og::sim::InitialSetupGuyData> guys;

    const auto collect = [&seen_ids, &guys](const auto& entities) {
        for (const auto& entry : entities)
        {
            const walker* const entity = entry.get();
            if (entity == nullptr || entity->myguy == nullptr)
                continue;

            const guy& source = *entity->myguy;
            if (!seen_ids.insert(source.id).second)
                continue;

            og::sim::InitialSetupGuyData data;
            data.guy_id = source.id;
            // Writer-side clamp: the world guy keeps its full name; the wire
            // copy is bounded so serialize/deserialize stays lossless (see
            // clamp_lobby_guy_name in lobby_state.h).
            data.name = og::sim::clamp_lobby_guy_name(source.name);
            data.family = source.family;
            data.strength = source.strength;
            data.dexterity = source.dexterity;
            data.constitution = source.constitution;
            data.intelligence = source.intelligence;
            data.armor = source.armor;
            data.exp = source.exp;
            data.kills = source.kills;
            data.level_kills = source.level_kills;
            data.total_damage = source.total_damage;
            data.total_hits = source.total_hits;
            data.total_shots = source.total_shots;
            data.teamnum = source.teamnum;
            data.scen_damage = source.scen_damage;
            data.scen_kills = source.scen_kills;
            data.scen_damage_taken = source.scen_damage_taken;
            data.scen_min_hp = source.scen_min_hp;
            data.scen_shots = source.scen_shots;
            data.scen_hits = source.scen_hits;
            data.level = source.level;
            data.belt = source.belt;
            guys.push_back(std::move(data));
        }
    };

    collect(world.oblist);
    collect(world.fxlist);
    collect(world.weaplist);
    return guys;
}

void reset_client_snapshot_state(PerClientState& client_state) noexcept
{
    client_state.last_sent_tick = 0;
    client_state.accumulated_dirty.clear();
    client_state.new_entity_ids.clear();
    client_state.removed_entities.clear();
    client_state.known_entity_lists.clear();
    client_state.pending_grid_dirty = false;
    client_state.pending_grid_full_resend = false;
    client_state.pending_full_grid_data.clear();
    client_state.pending_grid_dirty_tiles.clear();
    client_state.pending_member_grids.clear();
}

void seed_client_snapshot_baseline(PerClientState& client_state,
                                   const WorldSnapshot& keyframe)
{
    reset_client_snapshot_state(client_state);
    client_state.last_sent_tick = keyframe.tick_count;
    collect_snapshot_entity_lists(keyframe, client_state.known_entity_lists);
}

void accumulate_snapshot_for_client(PerClientState& client_state,
                                    const WorldSnapshot& snapshot)
{
    accumulate_grid_for_client(client_state, snapshot);

    auto accumulate_entities = [&client_state](const auto& entities,
                                               EntityListKind list_kind) {
        for (const auto& entity : entities)
        {
            auto known_it = client_state.known_entity_lists.find(entity.entity_id);
            if (known_it == client_state.known_entity_lists.end())
            {
                if (!contains_entity_id(client_state.new_entity_ids,
                                        entity.entity_id))
                {
                    client_state.new_entity_ids.push_back(entity.entity_id);
                }
                continue;
            }

            known_it->second = list_kind;
            if (contains_entity_id(client_state.new_entity_ids, entity.entity_id))
                continue;

            if (entity.dirty_mask[0] == 0 && entity.dirty_mask[1] == 0)
                continue;

            EntitySnapshotDirtyMask& accumulated =
                client_state.accumulated_dirty[entity.entity_id];
            accumulated[0] |= entity.dirty_mask[0];
            accumulated[1] |= entity.dirty_mask[1];
        }
    };

    accumulate_entities(snapshot.oblist, EntityListKind::Ob);
    accumulate_entities(snapshot.fxlist, EntityListKind::Fx);
    accumulate_entities(snapshot.weaplist, EntityListKind::Weap);

    for (std::uint32_t removed_id : snapshot.removed_entity_ids)
    {
        client_state.accumulated_dirty.erase(removed_id);
        if (contains_entity_id(client_state.new_entity_ids, removed_id))
        {
            erase_entity_id(client_state.new_entity_ids, removed_id);
            continue;
        }

        const auto known_it = client_state.known_entity_lists.find(removed_id);
        if (known_it == client_state.known_entity_lists.end())
            continue;

        const PendingRemovedEntity removed_entity = {
            removed_id,
            known_it->second,
        };
        client_state.known_entity_lists.erase(known_it);

        if (!contains_removed_entity(client_state.removed_entities, removed_id))
            client_state.removed_entities.push_back(removed_entity);
    }
}

WorldSnapshot consume_delta_snapshot_for_client(PerClientState& client_state,
                                                const WorldSnapshot& snapshot)
{
    WorldSnapshot delta = snapshot;
    hand_out_pending_grid(entry_level_pending_grid(client_state), delta);
    client_state.pending_member_grids.resize(snapshot.members.size());
    for (std::size_t i = 0; i < delta.members.size(); ++i)
    {
        hand_out_pending_grid(member_pending_grid(client_state.pending_member_grids[i]),
                              delta.members[i]);
    }
    delta.oblist = select_delta_entities(snapshot.oblist, client_state);
    delta.fxlist = select_delta_entities(snapshot.fxlist, client_state);
    delta.weaplist = select_delta_entities(snapshot.weaplist, client_state);
    append_removed_entity_sentinels(delta.oblist, client_state.removed_entities,
                                    EntityListKind::Ob);
    append_removed_entity_sentinels(delta.fxlist, client_state.removed_entities,
                                    EntityListKind::Fx);
    append_removed_entity_sentinels(delta.weaplist, client_state.removed_entities,
                                    EntityListKind::Weap);

    delta.removed_entity_ids.clear();
    delta.removed_entity_ids.reserve(client_state.removed_entities.size());
    collect_removed_entity_ids(delta.oblist, delta.removed_entity_ids);
    collect_removed_entity_ids(delta.fxlist, delta.removed_entity_ids);
    collect_removed_entity_ids(delta.weaplist, delta.removed_entity_ids);

    remember_sent_entity_lists(client_state, delta.oblist, EntityListKind::Ob);
    remember_sent_entity_lists(client_state, delta.fxlist, EntityListKind::Fx);
    remember_sent_entity_lists(client_state, delta.weaplist, EntityListKind::Weap);

    client_state.last_sent_tick = snapshot.tick_count;
    client_state.accumulated_dirty.clear();
    client_state.new_entity_ids.clear();
    client_state.removed_entities.clear();
    return delta;
}

GameServer::GameServer(GameWorld& world, SimEventLog& events, ITransport& transport)
    : world_(world)
    , events_(events)
    , transport_(transport)
{
    wall_clock_ms_source_ = [] {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
    };
}

void GameServer::set_wall_clock_ms_source(std::function<std::uint64_t()> source)
{
    wall_clock_ms_source_ = std::move(source);
}

std::uint64_t GameServer::now_ms() const
{
    return wall_clock_ms_source_ ? wall_clock_ms_source_() : 0;
}

SessionToken GameServer::allocate_session_token()
{
    SessionToken token = kZeroSessionToken;
    std::random_device random_device;
    while (is_zero_session_token(token))
    {
        for (std::size_t index = 0; index < token.size(); ++index)
        {
            token[index] =
                static_cast<std::uint8_t>(random_device() & 0xffu);
        }
    }
    return token;
}

void GameServer::connect_client(PeerId peer_id)
{
    erase_peer_id_sorted(pending_transport_disconnects_, peer_id);
    ConnectedClientState& client = clients_[peer_id];
    client.last_received_input_ms = now_ms();
    if (!host_peer_id_.has_value() && clients_.size() == 1u)
        host_peer_id_ = peer_id;
}

void GameServer::connect_spectator(PeerId peer_id)
{
    connect_client(peer_id);
    clients_[peer_id].spectator_admitted = true;
}

void GameServer::mark_peer_local(PeerId peer_id)
{
    const auto it = std::lower_bound(
        local_peer_ids_.begin(), local_peer_ids_.end(), peer_id);
    if (it == local_peer_ids_.end() || *it != peer_id)
        local_peer_ids_.insert(it, peer_id);
}

bool GameServer::is_local_peer(PeerId peer_id) const noexcept
{
    return std::binary_search(
        local_peer_ids_.begin(), local_peer_ids_.end(), peer_id);
}

void GameServer::restamp_input_freshness()
{
    const std::uint64_t now = now_ms();
    for (auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        client.last_received_input_ms = now;
        // An outstanding ready handshake gets the same treatment: the
        // suspension window must not count against the ready deadline — a
        // genuinely dead handshake still times out one full window later.
        if (client.ready_deadline_ms != 0)
            client.ready_deadline_ms = now + DISCONNECT_TIMEOUT_MS;
    }
}

void GameServer::handle_transport_disconnect(
    PeerId peer_id,
    bool close_transport,
    std::optional<std::uint64_t> grace_started_at_ms)
{
    erase_peer_id_sorted(connected_transport_peers_, peer_id);
    erase_peer_id_sorted(pending_transport_disconnects_, peer_id);
    erase_peer_id_sorted(local_peer_ids_, peer_id);
    const bool was_host = host_peer_id_.has_value() && *host_peer_id_ == peer_id;
    if (was_host)
        host_peer_id_.reset();

    const auto it = clients_.find(peer_id);
    if (it == clients_.end())
    {
        if (close_transport)
            transport_.disconnect(peer_id);
        return;
    }

    const ConnectedClientState client = it->second;

    // Tell the remaining players that someone dropped — a transient on-field
    // banner like the other in-game event notifications, once per seat. Only
    // while the level is live: during teardown every client disconnects and
    // there is no display left to read it (and a level-end is not a
    // "disconnect").
    if (client.has_player_binding() && world_.end == 0 && !world_.game_ended)
    {
        for (const BoundPlayer& seat : client.bound_players)
        {
            events_.push_notification(
                std::format("Player {} disconnected", seat.player_index + 1),
                40);
        }
    }

    const auto matches_any_seat = [&client](std::size_t player_index) {
        return std::any_of(client.bound_players.begin(),
                           client.bound_players.end(),
                           [player_index](const BoundPlayer& seat) {
                               return seat.player_index == player_index;
                           });
    };
    if (pending_pause_state_.has_value() &&
        matches_any_seat(pending_pause_state_->player_index))
    {
        clear_pause_state();
    }
    if (pending_exit_prompt_state_.has_value() &&
        matches_any_seat(pending_exit_prompt_state_->triggering_player_index))
    {
        clear_pending_exit_prompt();
    }

    if (client.has_player_binding() &&
        !is_zero_session_token(client.session_token))
    {
        // One DisconnectedPlayer PER SEAT, all sharing the peer's session
        // token so a single reconnect hello rebinds every seat.
        for (const BoundPlayer& seat : client.bound_players)
        {
            const auto existing = std::find_if(
                disconnected_players_.begin(),
                disconnected_players_.end(),
                [&client, &seat](const DisconnectedPlayer& disconnected) {
                    return disconnected.player_index == seat.player_index ||
                        (session_tokens_equal(disconnected.session_token,
                                              client.session_token) &&
                         disconnected.local_slot == seat.local_slot);
                });

            DisconnectedPlayer replacement;
            replacement.session_token = client.session_token;
            replacement.local_slot = seat.local_slot;
            replacement.player_index = seat.player_index;
            replacement.team_num = seat.team_num;
            replacement.control = seat.control;
            replacement.repeated_input = seat.last_known_input;
            std::optional<std::uint32_t> newest_pending_tick = std::nullopt;
            for (const auto& [tick, pending_input] : seat.pending_inputs)
            {
                if (!newest_pending_tick.has_value() ||
                    tick > *newest_pending_tick)
                {
                    newest_pending_tick = tick;
                    replacement.repeated_input = pending_input;
                }
            }
            clear_pressed(replacement.repeated_input);
            replacement.grace_started_at_ms =
                grace_started_at_ms.value_or(now_ms());
            replacement.disconnected_at_ms = now_ms();
            replacement.ai_control_enabled = false;
            replacement.was_host = was_host && seat.local_slot == 0;

            if (existing != disconnected_players_.end())
                *existing = replacement;
            else
                disconnected_players_.push_back(replacement);
        }
    }
    else if (client.spectator_admitted &&
             !is_zero_session_token(client.session_token))
    {
        const auto existing = std::find_if(
            disconnected_spectators_.begin(),
            disconnected_spectators_.end(),
            [&client](const DisconnectedSpectator& disconnected) {
                return session_tokens_equal(disconnected.session_token,
                                            client.session_token);
            });
        const DisconnectedSpectator replacement{
            .session_token = client.session_token,
            .disconnected_at_ms = now_ms(),
            .was_host = was_host,
        };
        if (existing != disconnected_spectators_.end())
            *existing = replacement;
        else
            disconnected_spectators_.push_back(replacement);
    }

    clients_.erase(it);
    if (close_transport)
        transport_.disconnect(peer_id);
}

void GameServer::disconnect_client(PeerId peer_id)
{
    const bool was_host = host_peer_id_.has_value() && *host_peer_id_ == peer_id;
    std::vector<PeerId> peers_to_disconnect;
    if (was_host)
    {
        peers_to_disconnect.reserve(clients_.size());
        for (const auto& [other_peer_id, client] : clients_)
        {
            (void)client;
            if (other_peer_id != peer_id)
                peers_to_disconnect.push_back(other_peer_id);
        }
        host_peer_id_.reset();
    }

    const auto disconnect_one = [this](PeerId disconnected_peer_id) {
        erase_peer_id_sorted(connected_transport_peers_, disconnected_peer_id);
        erase_peer_id_sorted(pending_transport_disconnects_, disconnected_peer_id);
        erase_peer_id_sorted(local_peer_ids_, disconnected_peer_id);

        std::vector<std::size_t> disconnected_player_indices;
        const auto it = clients_.find(disconnected_peer_id);
        if (it != clients_.end())
        {
            const ConnectedClientState& client = it->second;
            for (const BoundPlayer& seat : client.bound_players)
            {
                disconnected_player_indices.push_back(seat.player_index);
                if (seat.control != nullptr &&
                    seat.control->user() ==
                        static_cast<int>(seat.player_index))
                {
                    seat.control->set_user(-1);
                    seat.control->restore_act_type();
                }

                if (pending_pause_state_.has_value() &&
                    pending_pause_state_->player_index == seat.player_index)
                {
                    clear_pause_state();
                }
                if (pending_exit_prompt_state_.has_value() &&
                    pending_exit_prompt_state_->triggering_player_index ==
                        seat.player_index)
                {
                    clear_pending_exit_prompt();
                }
            }

            clients_.erase(it);
        }

        if (!disconnected_player_indices.empty())
        {
            disconnected_players_.erase(
                std::remove_if(
                    disconnected_players_.begin(),
                    disconnected_players_.end(),
                    [&disconnected_player_indices](
                        const DisconnectedPlayer& disconnected) {
                        return std::find(disconnected_player_indices.begin(),
                                         disconnected_player_indices.end(),
                                         disconnected.player_index) !=
                            disconnected_player_indices.end();
                    }),
                disconnected_players_.end());
        }

        transport_.disconnect(disconnected_peer_id);
    };

    disconnect_one(peer_id);

    if (was_host)
    {
        for (const PeerId other_peer_id : peers_to_disconnect)
            disconnect_one(other_peer_id);
    }
}

void GameServer::bind_player(PeerId peer_id,
                             std::size_t player_index,
                             short team_num,
                             walker* control,
                             std::uint8_t local_slot)
{
    if (player_index >= kMaxGlobalPlayers)
    {
        throw std::out_of_range(
            "GameServer player index exceeds kMaxGlobalPlayers");
    }
    if (static_cast<std::size_t>(local_slot) >=
        static_cast<std::size_t>(MAX_PLAYERS))
    {
        throw std::out_of_range("GameServer local slot exceeds MAX_PLAYERS");
    }

    ConnectedClientState& client = clients_[peer_id];
    client.spectator_admitted = false;
    const bool control_was_supplied = (control != nullptr);
    if (control == nullptr)
    {
        // Versus matches (scripted modes): prefer the binding player's OWN
        // hero. Several humans may share a team in versus lobbies, and the
        // generic first-unclaimed scan would hand the first binder a
        // teammate's character. Classic and allied worlds keep the original
        // pool claim (allied deliberately treats the combined roster as a
        // shared pool in oblist order). The claim deliberately ignores the
        // seat team: FFA reseats fighters onto band team bytes
        // (docs/ffa-design.md §3), and the owner tag is a strictly stronger
        // identity than team_num.
        if ((world_.type & GameWorld::TYPE_SCRIPTED) != 0)
        {
            // Every level of the mission, the entry level first.
            control = og::mission::find_object(world_, [this, player_index](const walker& w) {
                // With Gameplay Fixes on, a seat never claims a walker a
                // charm has borrowed (#354).
                return !w.dead() && w.query_order() == Order::Living && w.user() == -1 &&
                       og::sim::seat_may_claim(world_, w) && w.myguy != nullptr &&
                       w.myguy->owner_player_index == static_cast<std::uint8_t>(player_index);
            });
        }
        if (control == nullptr)
        {
            // Under owner-locked a seat with nothing claimable — a 0-deploy
            // machine, or every candidate owned by a foreign machine —
            // binds null: a follow seat whose watched walkers keep their
            // AI. Site 4 (rebind_players_for_loaded_level) funnels through
            // this same claim.
            control = og::sim::sim_find_next_control_owned(
                world_, team_num, static_cast<short>(player_index));
        }
    }

    // §4.4 site 3: the bind-time claim honors the control policy (policy off
    // delegates to the legacy pool scan). It applies to whatever control this
    // seat ended up with, auto-selected OR supplied by the installer. An
    // installer-supplied control used to skip it, so its walker went out in
    // the initial keyframe still reading user == -1 while the same keyframe's
    // InitialSetup already named it as the player's control; the first tick
    // then claimed it in sim_process_player_input, which made the tick-0
    // keyframe the only snapshot in the session that disagreed with the
    // mirror the display actually renders, and cost the desync detector its
    // first tick (issue #175). The scans above already applied the policy to
    // a candidate they picked, so only a supplied control is re-checked here.
    if (control != nullptr && control->user() == -1 && !control->dead() &&
        (!control_was_supplied ||
         og::sim::control_claim_allowed(world_, control,
                                        static_cast<short>(player_index))))
    {
        control->set_user(static_cast<signed char>(player_index));
        control->set_act_type(ACT_CONTROL);
        if (control->stats() != nullptr)
            control->stats()->clear_command();
    }

    // Upsert the seat keyed by local_slot, keeping seats sorted by slot.
    auto seat_it = std::find_if(
        client.bound_players.begin(), client.bound_players.end(),
        [local_slot](const BoundPlayer& seat) {
            return seat.local_slot >= local_slot;
        });
    if (seat_it == client.bound_players.end() ||
        seat_it->local_slot != local_slot)
    {
        seat_it = client.bound_players.insert(
            seat_it, BoundPlayer{.local_slot = local_slot});
    }
    seat_it->player_index = player_index;
    seat_it->team_num = team_num;
    seat_it->control = control;
    if (is_zero_session_token(client.session_token))
        client.session_token = allocate_session_token();
    player_controls_[player_index] = control;
    if (control != nullptr && control->stats() != nullptr)
        world_.control_hp = control->stats()->hitpoints();
}

void GameServer::set_player_control(std::size_t player_index,
                                    walker* control) noexcept
{
    if (player_index >= kMaxGlobalPlayers)
        return;

    player_controls_[player_index] = control;
    for (auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        for (BoundPlayer& seat : client.bound_players)
        {
            if (seat.player_index == player_index)
                seat.control = control;
        }
    }
    maybe_send_control_change(player_index, control);
}

walker* GameServer::player_control(std::size_t player_index) const noexcept
{
    return player_index < kMaxGlobalPlayers
        ? player_controls_[player_index]
        : nullptr;
}

InitialSetupMessage GameServer::build_initial_setup(PeerId peer_id) const
{
    const ConnectedClientState& client = clients_.at(peer_id);

    InitialSetupMessage message;
    message.level_id = world_.id;
    message.level_title = world_.title;
    message.level_type = static_cast<std::int8_t>(world_.type);
    message.par_value = world_.par_value;
    message.time_bonus_limit = world_.time_bonus_limit;
    message.difficulty = world_.difficulty;
    message.pixmaxx = world_.pixmaxx;
    message.pixmaxy = world_.pixmaxy;
    // A multi-seat peer's display team follows its first seat (lowest slot).
    message.my_team = client.bound_players.empty()
        ? 0
        : client.bound_players.front().team_num;
    message.allied_mode = world_.allied_mode;
    message.current_scenario = world_.current_scenario;
    message.respawn_mode = world_.respawn_mode;
    message.generator_rate = world_.generator_rate;
    message.setup_generation = setup_generation_;
    message.new_specials = world_.new_specials;
    message.gameplay_fixes = world_.gameplay_fixes;
    message.guys = collect_initial_setup_guys(world_);
    message.completed_levels.assign(world_.completed_levels.begin(),
                                    world_.completed_levels.end());
    for (std::size_t index = 0; index < message.controlled_entity_ids.size(); ++index)
    {
        message.controlled_entity_ids[index] =
            player_controls_[index] != nullptr
                ? player_controls_[index]->entity_id()
                : 0U;
    }

    return message;
}

void GameServer::send_initial_setup(PeerId peer_id)
{
    InitialSetupMessage message = build_initial_setup(peer_id);
    clients_[peer_id].initial_setup_sent = true;
    transport_.send_initial_setup(
        peer_id,
        std::make_shared<InitialSetupMessage>(std::move(message)));
}

void GameServer::handle_hello(PeerId peer_id, const HelloMessage& message)
{
    const auto client_it = clients_.find(peer_id);
    if (client_it == clients_.end())
        return;

    ConnectedClientState& client = client_it->second;
    client.last_received_input_ms = now_ms();

    HelloMessage response;
    response.protocol_version = kNetworkProtocolVersion;
    response.min_protocol_version = kNetworkProtocolVersion;

    if (client.has_player_binding())
    {
        if (!is_zero_session_token(client.session_token) &&
            !is_zero_session_token(message.session_token) &&
            !session_tokens_equal(message.session_token, client.session_token))
        {
            handle_transport_disconnect(peer_id, true);
            return;
        }

        response.session_token = client.session_token;
        transport_.send_hello(peer_id, std::make_shared<HelloMessage>(response));
        return;
    }

    if (client.spectator_admitted)
    {
        if (!is_zero_session_token(client.session_token) &&
            !is_zero_session_token(message.session_token) &&
            !session_tokens_equal(message.session_token, client.session_token))
        {
            handle_transport_disconnect(peer_id, true);
            return;
        }

        if (is_zero_session_token(client.session_token))
            client.session_token = allocate_session_token();
        response.session_token = client.session_token;
        transport_.send_hello(peer_id, std::make_shared<HelloMessage>(response));
        return;
    }

    const auto disconnected_spectator = std::find_if(
        disconnected_spectators_.begin(),
        disconnected_spectators_.end(),
        [&message](const DisconnectedSpectator& disconnected) {
            return !is_zero_session_token(message.session_token) &&
                session_tokens_equal(disconnected.session_token,
                                     message.session_token);
        });
    if (disconnected_spectator != disconnected_spectators_.end())
    {
        const DisconnectedSpectator reconnect = *disconnected_spectator;
        client.spectator_admitted = true;
        client.session_token = reconnect.session_token;
        client.initial_setup_sent = false;
        client.has_initial_snapshot = false;
        client.client_ready = false;
        client.allow_initial_keyframe_without_ready = true;
        client.budget_pending_keyframe = true;
        client.force_keyframe = true;
        client.expected_snapshot_hashes.clear();
        reset_client_snapshot_state(client.snapshot_state);
        if (reconnect.was_host)
            host_peer_id_ = peer_id;

        send_initial_setup(peer_id);
        response.session_token = client.session_token;
        transport_.send_hello(
            peer_id, std::make_shared<HelloMessage>(response));
        disconnected_spectators_.erase(disconnected_spectator);
        return;
    }

    if (is_zero_session_token(message.session_token))
    {
        handle_transport_disconnect(peer_id, true);
        return;
    }

    // Collect EVERY disconnected seat carrying this token (a multi-seat peer
    // leaves one entry per seat, all sharing its session token), in slot
    // order, and rebind them all under this one reconnected connection.
    std::vector<DisconnectedPlayer> matching_seats;
    for (const DisconnectedPlayer& disconnected : disconnected_players_)
    {
        if (session_tokens_equal(disconnected.session_token,
                                 message.session_token))
        {
            matching_seats.push_back(disconnected);
        }
    }
    if (matching_seats.empty())
    {
        handle_transport_disconnect(peer_id, true);
        return;
    }
    std::sort(matching_seats.begin(), matching_seats.end(),
              [](const DisconnectedPlayer& lhs, const DisconnectedPlayer& rhs) {
                  return lhs.local_slot < rhs.local_slot;
              });

    client.session_token = matching_seats.front().session_token;
    for (const DisconnectedPlayer& seat_entry : matching_seats)
    {
        bind_player(peer_id,
                    seat_entry.player_index,
                    seat_entry.team_num,
                    seat_entry.control,
                    seat_entry.local_slot);
    }

    ConnectedClientState& reconnected = clients_[peer_id];
    if (std::any_of(matching_seats.begin(), matching_seats.end(),
                    [](const DisconnectedPlayer& seat_entry) {
                        return seat_entry.was_host;
                    }))
    {
        host_peer_id_ = peer_id;
    }
    reconnected.session_token = matching_seats.front().session_token;
    reconnected.initial_setup_sent = false;
    reconnected.has_initial_snapshot = false;
    reconnected.client_ready = false;
    reconnected.allow_initial_keyframe_without_ready = true;
    reconnected.budget_pending_keyframe = true;
    reconnected.force_keyframe = true;
    reconnected.expected_snapshot_hashes.clear();
    reconnected.last_received_input_ms = now_ms();
    reset_client_snapshot_state(reconnected.snapshot_state);

    for (std::size_t entry_index = 0; entry_index < matching_seats.size();
         ++entry_index)
    {
        const DisconnectedPlayer& seat_entry = matching_seats[entry_index];
        // bind_player above upserted exactly these slots into a client that
        // had no seats (a bound client never reaches this path), and both
        // lists are sorted by local_slot, so the indices line up.
        BoundPlayer& seat = reconnected.bound_players[entry_index];
        seat.resume_in_dead_state =
            seat.control != nullptr && seat.control->dead();
        seat.pending_inputs.clear();
        seat.last_known_input = seat_entry.repeated_input;
        clear_pressed(seat.last_known_input);

        if (seat.resume_in_dead_state)
        {
            if (seat.control->user() == static_cast<int>(seat.player_index))
            {
                seat.control->set_user(-1);
                seat.control->restore_act_type();
            }
        }
        else if (seat.control != nullptr && seat.control->user() == -1)
        {
            seat.control->set_user(
                static_cast<signed char>(seat.player_index));
            seat.control->set_act_type(ACT_CONTROL);
            if (seat.control->stats() != nullptr)
                seat.control->stats()->clear_command();
        }

        player_controls_[seat.player_index] = seat.control;
    }

    send_initial_setup(peer_id);
    for (const BoundPlayer& seat : reconnected.bound_players)
        maybe_send_control_change(seat.player_index, seat.control);

    response.session_token = reconnected.session_token;
    transport_.send_hello(peer_id, std::make_shared<HelloMessage>(response));
    disconnected_players_.erase(
        std::remove_if(disconnected_players_.begin(),
                       disconnected_players_.end(),
                       [&message](const DisconnectedPlayer& disconnected) {
                           return session_tokens_equal(
                               disconnected.session_token,
                               message.session_token);
                       }),
        disconnected_players_.end());
}

void GameServer::handle_heartbeat(PeerId peer_id)
{
    clients_.at(peer_id).last_received_input_ms = now_ms();
}

void GameServer::update_disconnected_players(std::uint64_t now)
{
    disconnected_spectators_.erase(
        std::remove_if(
            disconnected_spectators_.begin(),
            disconnected_spectators_.end(),
            [now](const DisconnectedSpectator& disconnected) {
                return now >= disconnected.disconnected_at_ms &&
                    now - disconnected.disconnected_at_ms >= PAUSE_TIMEOUT_MS;
            }),
        disconnected_spectators_.end());

    for (auto it = disconnected_players_.begin();
         it != disconnected_players_.end();)
    {
        const bool expired =
            now >= it->disconnected_at_ms &&
            now - it->disconnected_at_ms >= PAUSE_TIMEOUT_MS;
        if (expired)
        {
            it = disconnected_players_.erase(it);
            continue;
        }

        const bool grace_expired =
            !it->ai_control_enabled &&
            now >= it->grace_started_at_ms &&
            now - it->grace_started_at_ms >= DISCONNECT_TIMEOUT_MS;
        if (grace_expired)
        {
            if (it->control != nullptr && !it->control->dead() &&
                it->control->user() == static_cast<int>(it->player_index))
            {
                it->control->set_user(-1);
                it->control->restore_act_type();
                if (it->control->stats() != nullptr)
                    it->control->stats()->clear_command();
            }
            it->ai_control_enabled = true;
        }

        ++it;
    }
}

// Keep a grace-window seat playing itself out of its last known input. Unlike
// the connected-seat path this one can neither switch character nor request the
// endgame: repeated_input has every pressed flag cleared when the seat is
// parked (see handle_transport_disconnect), and the guard below skips a null or
// dead control, so the two branches of sim_process_player_input that rewrite
// `control` or set control_hp_changed / endgame_requested are both out of
// reach. A parked seat on a body whose ride ended with this seat's ghost dead
// (#535) is first sent to the dead ghost, as after any death of its hero, so
// the guard skips it too: it waits on its dead hero and is handed no new one
// while parked. The live copy of those rules is the connected-seat path in
// apply_polled_inputs.
void GameServer::process_disconnected_players(std::uint32_t expected_tick)
{
    (void)expected_tick;

    for (auto& disconnected : disconnected_players_)
    {
        // Same CTF-revive reclaim as apply_polled_inputs: a player who
        // disconnected while dead with no control gets its revived walker
        // rebound during the grace window so it is not a statue.
        if (!disconnected.ai_control_enabled &&
            disconnected.control == nullptr &&
            disconnected.player_index < kMaxGlobalPlayers)
        {
            if (walker* reclaimed =
                    find_match_reclaim_control(disconnected.player_index))
            {
                disconnected.control = reclaimed;
                player_controls_[disconnected.player_index] = reclaimed;
                maybe_send_control_change(disconnected.player_index, reclaimed);
                if (reclaimed->stats() != nullptr)
                    world_.control_hp = reclaimed->stats()->hitpoints();
            }
        }

        // #535: a parked seat whose ghost died riding a body goes to the dead
        // ghost before the guard below, which then skips it as it skips a
        // seat parked on any dead hero; every mirror hears the move.
        // rule: #535: a seat parked by a dropped connection on a body whose ride ended with this
        //   seat's ghost dead goes to that dead ghost and stays there while parked, as after any
        //   death of its hero: it is handed no new hero.
        // tests: KitPossession.a_networked_seat_whose_ghost_a_script_kills_in_a_body_is_handed_its_next_hero
        if (!disconnected.ai_control_enabled &&
            disconnected.player_index < kMaxGlobalPlayers &&
            og::sim::possession_seat_to_dead_rider(
                og::mission::level_holding(world_, disconnected.control), disconnected.control,
                static_cast<short>(disconnected.player_index)))
        {
            player_controls_[disconnected.player_index] = disconnected.control;
            maybe_send_control_change(disconnected.player_index,
                                      disconnected.control);
        }

        if (disconnected.ai_control_enabled || disconnected.control == nullptr ||
            disconnected.control->dead() ||
            disconnected.player_index >= kMaxGlobalPlayers)
        {
            continue;
        }

        walker* const previous_control = disconnected.control;
        {
            // The seat's input runs in the level its body stands in.
            GameWorld& level = og::mission::level_holding(world_, disconnected.control);
            const og::mission::LevelScopeInMission in_level(level);
            sim_process_player_input(
                disconnected.repeated_input,
                disconnected.control,
                level,
                static_cast<short>(disconnected.player_index),
                disconnected.team_num,
                player_input_debounce_[disconnected.player_index],
                &events_);
        }

        player_controls_[disconnected.player_index] = disconnected.control;
        // A possession moves a parked seat too (into the body its ghost took,
        // or back out when the body is let go); every mirror must hear it.
        if (disconnected.control != previous_control)
            maybe_send_control_change(disconnected.player_index,
                                      disconnected.control);
    }
}

void GameServer::synchronize_transport_peers()
{
    const std::vector<PeerId> current_peers = transport_.connected_peers();

    std::vector<PeerId> added_peers;
    std::vector<PeerId> removed_peers;
    std::set_difference(current_peers.begin(), current_peers.end(),
                        connected_transport_peers_.begin(),
                        connected_transport_peers_.end(),
                        std::back_inserter(added_peers));
    std::set_difference(connected_transport_peers_.begin(),
                        connected_transport_peers_.end(),
                        current_peers.begin(), current_peers.end(),
                        std::back_inserter(removed_peers));

    for (const PeerId peer_id : added_peers)
    {
        if (clients_.find(peer_id) == clients_.end())
            connect_client(peer_id);
    }

    connected_transport_peers_ = current_peers;

    for (const PeerId peer_id : removed_peers)
    {
        const bool has_pending_for_peer = std::any_of(
            pending_inbound_messages_.begin(),
            pending_inbound_messages_.end(),
            [peer_id](const og::sim::TypedReceivedMessage& message) {
                return message.peer_id == peer_id;
            });
        if (typed_messages_include_peer(last_polled_messages_, peer_id) ||
            has_pending_for_peer)
        {
            insert_peer_id_sorted(pending_transport_disconnects_, peer_id);
        }
        else
        {
            handle_transport_disconnect(peer_id, false);
        }
    }
}

void GameServer::apply_transport_disconnects()
{
    std::vector<PeerId> disconnected_peers = std::move(pending_transport_disconnects_);
    pending_transport_disconnects_.clear();
    for (const PeerId peer_id : disconnected_peers)
        handle_transport_disconnect(peer_id, false);
}

void GameServer::poll_incoming_messages()
{
    poll_incoming_messages(INT_MAX);
}

void GameServer::poll_incoming_messages(int max_messages)
{
    apply_transport_disconnects();
    ServerPollResult poll_result = poll_server_messages(transport_);

    for (auto& message : poll_result.messages)
        pending_inbound_messages_.push_back(std::move(message));
    poll_result.messages.clear();

    const std::size_t available = pending_inbound_messages_.size();
    const std::size_t budget =
        max_messages <= 0 ? 0u : static_cast<std::size_t>(max_messages);
    const std::size_t to_drain = std::min(available, budget);

    last_polled_messages_.clear();
    last_polled_messages_.reserve(to_drain);
    for (std::size_t i = 0; i < to_drain; ++i)
    {
        last_polled_messages_.push_back(
            std::move(pending_inbound_messages_.front()));
        pending_inbound_messages_.pop_front();
    }
    messages_drained_last_call_ = static_cast<int>(
        std::min(to_drain, static_cast<std::size_t>(INT_MAX)));

    for (const PeerId peer_id : poll_result.malformed_peers)
    {
        LogError("game_server_malformed_message peer={}\n", peer_id);
        handle_transport_disconnect(peer_id, true);
    }
    synchronize_transport_peers();
}

#ifdef TESTING
#include "../../tests/coverage_internal/game_server_observers.inc"
#endif

PlayerInput GameServer::select_effective_input(BoundPlayer& seat,
                                               std::uint32_t expected_tick)
{
    std::vector<std::uint32_t> pending_ticks;
    pending_ticks.reserve(seat.pending_inputs.size());
    for (const auto& [tick, input] : seat.pending_inputs)
    {
        (void)input;
        if (tick <= expected_tick)
            pending_ticks.push_back(tick);
    }
    std::sort(pending_ticks.begin(), pending_ticks.end());

    PlayerInput effective = seat.last_known_input;
    clear_pressed(effective);
    std::array<bool, NUM_INPUT_KEYS> late_pressed = {};
    // New Ability Select: the entry of a late Special press (a tap released
    // between two server ticks keeps its entry beside its OR'd press bit).
    std::uint8_t late_belt_cast = 0;
    bool has_exact_input = false;

    for (const std::uint32_t tick : pending_ticks)
    {
        const auto input_it = seat.pending_inputs.find(tick);

        const PlayerInput& received = input_it->second;
        for (int key = 0; key < NUM_INPUT_KEYS; ++key)
            seat.last_known_input.held[key] = received.held[key];
        seat.last_known_input.belt_cast = received.belt_cast;

        if (tick == expected_tick)
        {
            effective = received;
            has_exact_input = true;
        }
        else if (expected_tick - tick <= MAX_LATE_PRESS_TICKS)
        {
            for (int key = 0; key < NUM_INPUT_KEYS; ++key)
                late_pressed[static_cast<std::size_t>(key)] = late_pressed[static_cast<std::size_t>(key)] || received.pressed[key];
            if (received.belt_cast != 0 &&
                received.was_pressed(InputAction::Special))
                late_belt_cast = received.belt_cast;
        }

        seat.pending_inputs.erase(input_it);
    }

    if (!has_exact_input)
    {
        for (int key = 0; key < NUM_INPUT_KEYS; ++key)
            effective.held[key] = seat.last_known_input.held[key];
        effective.belt_cast = seat.last_known_input.belt_cast;
    }

    for (int key = 0; key < NUM_INPUT_KEYS; ++key)
        effective.pressed[key] = effective.pressed[key] || late_pressed[static_cast<std::size_t>(key)];
    // An exact-tick input brings its own byte; a late press only fills an
    // effective byte that is still 0 (classic), never overrides one.
    if (effective.belt_cast == 0)
        effective.belt_cast = late_belt_cast;

    return effective;
}

void GameServer::process_non_input_messages(std::uint32_t expected_tick)
{
    for (const auto& message : last_polled_messages_)
    {
        auto client_it = clients_.find(message.peer_id);
        if (client_it == clients_.end())
            continue;

        ConnectedClientState& client = client_it->second;
        switch (message.kind)
        {
        case TypedReceivedMessageKind::Input:
            if (!client.has_player_binding() && !client.spectator_admitted)
                break;
            // A zero-seat display still sends the shared InputState envelope
            // every tick. Count that valid traffic before the seat gate so an
            // admitted spectator does not time out while GameClient suppresses
            // redundant heartbeats after outbound input.
            client.last_received_input_ms = now_ms();
            if (host_peer_id_.has_value() &&
                message.peer_id == *host_peer_id_ &&
                message.input->timer_wait_request != kNoTimerWaitRequest)
            {
                world_.timer_wait = static_cast<signed char>(std::clamp<int>(
                    message.input->timer_wait_request,
                    0,
                    20));
            }
            if (!client.has_player_binding())
                break;
            {
                // The tick is attacker-controlled (raw wire u32). Drop inputs
                // whose tick sits absurdly far ahead of the live window: only
                // ticks <= expected_tick are ever consumed/erased by
                // select_effective_input, so a flood of distinct far-future
                // ticks would otherwise grow pending_inputs without bound
                // (memory-exhaustion DoS). Compute the delta in 64-bit to avoid
                // uint32 wraparound making a far-future tick look "recent".
                constexpr std::int64_t kMaxFutureInputTicks =
                    static_cast<std::int64_t>(KEYFRAME_INTERVAL_TICKS);
                const std::int64_t tick_delta =
                    static_cast<std::int64_t>(message.tick) -
                    static_cast<std::int64_t>(expected_tick);
                if (tick_delta > kMaxFutureInputTicks)
                    break;
                // Defense in depth: cap pending entries per seat and ignore
                // new keys once full, so the invariant holds even if the window
                // logic above ever changes.
                constexpr std::size_t kMaxPendingInputsPerSeat = 256;
                const bool strict_slot_mapping = client.bound_players.size() > 1;
                for (BoundPlayer& seat : client.bound_players)
                {
                    if (seat.pending_inputs.size() >= kMaxPendingInputsPerSeat &&
                        seat.pending_inputs.find(message.tick) ==
                            seat.pending_inputs.end())
                    {
                        continue;
                    }
                    seat.pending_inputs[message.tick] = select_seat_input(
                        *message.input, seat, strict_slot_mapping);
                    seat.last_received_input_tick = message.tick;
                }
            }
            break;

        case TypedReceivedMessageKind::Hello:
            if (message.hello)
                handle_hello(message.peer_id, *message.hello);
            break;

        case TypedReceivedMessageKind::ClientReady:
            client.client_ready = true;
            client.ready_deadline_ms = 0;
            client.allow_initial_keyframe_without_ready = false;
            client.budget_pending_keyframe = false;
            client.force_keyframe = true;
            break;

        case TypedReceivedMessageKind::KeyframeRequest:
            client.budget_pending_keyframe = true;
            client.force_keyframe = true;
            break;

        case TypedReceivedMessageKind::Heartbeat:
            handle_heartbeat(message.peer_id);
            break;

        case TypedReceivedMessageKind::ExitPromptResponse:
            if (message.exit_prompt_response)
            {
                if (message.exit_prompt_response->abort_request)
                {
                    // Abort ("Quit this mission") is intentionally any-player.
                    abort_level_for_all();
                }
                else if (pending_exit_prompt_state_.has_value())
                {
                    // Only the player who was actually prompted may resolve the
                    // exit/withdraw. The broadcast was restricted to the
                    // triggering player; accept a response solely from that
                    // bound peer. When the trigger couldn't be identified the
                    // prompt was broadcast to everyone, so any bound peer may
                    // answer in that fallback case.
                    const auto trig =
                        pending_exit_prompt_state_->triggering_player_index;
                    const bool trig_is_local_seat = std::any_of(
                        client.bound_players.begin(),
                        client.bound_players.end(),
                        [trig](const BoundPlayer& seat) {
                            return seat.player_index == trig;
                        });
                    if (client.has_player_binding() &&
                        (trig == static_cast<std::size_t>(-1) ||
                         trig_is_local_seat))
                    {
                        handle_exit_prompt_response(
                            message.exit_prompt_response->accepted,
                            /*player_answered=*/true);
                    }
                }
            }
            break;

        case TypedReceivedMessageKind::PauseBroadcast:
            handle_pause_request(message.peer_id);
            break;

        case TypedReceivedMessageKind::PauseResponse:
            if (message.pause_response && message.pause_response->resume)
                handle_pause_response();
            break;

        case TypedReceivedMessageKind::BeltChange:
            if (message.belt_change)
                handle_belt_change(client, *message.belt_change);
            break;

        case TypedReceivedMessageKind::SnapshotHashCheck:
            if (message.snapshot_hash_check)
            {
                bool mismatch = false;
                std::uint32_t expected_hash = 0;
                auto hash_it =
                    client.expected_snapshot_hashes.find(message.snapshot_hash_check->tick);
                if (hash_it == client.expected_snapshot_hashes.end() ||
                    hash_it->second.empty())
                {
                    mismatch = true;
                }
                else
                {
                    expected_hash = hash_it->second.front();
                    // Consume the expectation either way: every remembered
                    // snapshot gets exactly ONE comparison. Leaving a
                    // mismatched entry at the front used to wedge the queue —
                    // with the world PAUSED the tick never advances, so the
                    // stale entry could neither match a later check nor age
                    // out of the prune window, and every subsequent check
                    // struck it until the 120-strike disconnect cut the peer
                    // (mid-game seat add/remove under the pause menu died
                    // exactly this way: the display's next send then threw
                    // "InProcessTransport peer N is not connected").
                    hash_it->second.pop_front();
                    if (hash_it->second.empty())
                        client.expected_snapshot_hashes.erase(hash_it);
                    if (expected_hash !=
                        message.snapshot_hash_check->snapshot_hash)
                    {
                        mismatch = true;
                    }
                    else
                    {
                        client.consecutive_hash_mismatches = 0;
                    }
                }
                if (mismatch)
                {
                    ++snapshot_hash_mismatch_count_;
                    ++client.consecutive_hash_mismatches;
                    client.budget_pending_keyframe = true;
                    client.force_keyframe = true;
                    LogError(
                        "snapshot_hash_mismatch peer={} tick={} server={} client={} entities={}\n",
                        message.peer_id,
                        message.snapshot_hash_check->tick,
                        expected_hash,
                        message.snapshot_hash_check->snapshot_hash,
                        world_.oblist.size() + world_.fxlist.size() +
                            world_.weaplist.size());
                    if (client.consecutive_hash_mismatches >=
                        kMaxConsecutiveSnapshotHashMismatches)
                    {
                        const bool host_peer = host_peer_id_.has_value() &&
                            *host_peer_id_ == message.peer_id;
                        if (host_peer || is_local_peer(message.peer_id))
                        {
                            // NEVER cut the host peer or any same-process
                            // peer (a background local seat's in-process
                            // client): closing such a transport makes the
                            // very next local send throw — the app dies on
                            // an in-process bookkeeping blip. Keep
                            // force-keyframing (rate-limited by the strike
                            // reset) and stay alive.
                            LogError(
                                "snapshot_hash_mismatch_limit peer={} "
                                "strikes={} — host/local peer kept alive\n",
                                message.peer_id,
                                client.consecutive_hash_mismatches);
                            client.consecutive_hash_mismatches = 0;
                        }
                        else
                        {
                            // Bounded loud failure: no number of keyframes
                            // has healed this client — cut the infinite
                            // force-keyframe rubber-band instead of retrying
                            // forever. (A true resync would need an
                            // InitialSetup re-handshake; the reconnect path
                            // provides one.)
                            LogError(
                                "snapshot_hash_mismatch_limit peer={} "
                                "strikes={} — disconnecting desynced "
                                "client\n",
                                message.peer_id,
                                client.consecutive_hash_mismatches);
                            TRACE("net", "server_desync_disconnect peer=%u",
                                  static_cast<unsigned>(message.peer_id));
                            // Invalidates `client`; nothing may touch it
                            // after.
                            handle_transport_disconnect(
                                message.peer_id,
                                /*close_transport=*/true);
                        }
                    }
                }
            }
            break;

        case TypedReceivedMessageKind::Snapshot:
        case TypedReceivedMessageKind::DeltaSnapshot:
        case TypedReceivedMessageKind::SimEventBatch:
        case TypedReceivedMessageKind::GameFlowEventBatch:
        case TypedReceivedMessageKind::LobbyMessage:
        case TypedReceivedMessageKind::LobbyState:
        case TypedReceivedMessageKind::InitialSetup:
        case TypedReceivedMessageKind::ExitPromptBroadcast:
        case TypedReceivedMessageKind::ControlChange:
        // Pack transfers belong to the lobby phase (LobbyServer); the
        // gameplay server ignores stragglers.
        case TypedReceivedMessageKind::PackManifest:
        case TypedReceivedMessageKind::PackRequest:
        case TypedReceivedMessageKind::PackFileChunk:
        case TypedReceivedMessageKind::PackTransferDone:
        // Staged-lobby broadcasts (v13) likewise belong to the lobby phase;
        // an upstream client cannot stage anything on the server.
        case TypedReceivedMessageKind::StagedMatchSetup:
        case TypedReceivedMessageKind::StagedMatchKeyframe:
        // poll_server_messages turns a Malformed marker into a disconnect
        // and never forwards it, so none reaches this loop.
        case TypedReceivedMessageKind::Malformed:
            break;
        }
    }

    apply_transport_disconnects();
    (void)expected_tick;
    update_timeouts();
}

void GameServer::update_timeouts()
{
    const bool suspended_for_ui =
        pending_exit_prompt_state_.has_value() || pending_pause_state_.has_value();
    if (pending_exit_prompt_state_.has_value() &&
        pending_exit_prompt_state_->triggering_player_index <
            kMaxGlobalPlayers)
    {
        walker* const triggering_control =
            player_control(pending_exit_prompt_state_->triggering_player_index);
        if (triggering_control == nullptr || triggering_control->dead())
        {
            handle_exit_prompt_response(false, /*player_answered=*/false);
            return;
        }
    }

    const std::uint64_t now = now_ms();
    if (pending_exit_prompt_state_.has_value() &&
        now >= pending_exit_prompt_state_->opened_at_ms &&
        now - pending_exit_prompt_state_->opened_at_ms >= EXIT_PROMPT_TIMEOUT_MS)
    {
        handle_exit_prompt_response(false, /*player_answered=*/false);
    }

    if (pending_pause_state_.has_value() &&
        now >= pending_pause_state_->opened_at_ms &&
        now - pending_pause_state_->opened_at_ms >= PAUSE_TIMEOUT_MS)
    {
        clear_pause_state();
    }

    if (suspended_for_ui)
    {
        update_disconnected_players(now);
        return;
    }

    std::vector<std::pair<PeerId, std::uint64_t>> timed_out_peers;
    timed_out_peers.reserve(clients_.size());
    for (const auto& [peer_id, client] : clients_)
    {
        // Same-process peers cannot input-starve; cutting one closes a
        // transport whose next local send throws (see mark_peer_local).
        if (is_local_peer(peer_id))
            continue;

        // Ready-deadline cut: a client that never confirms its handshake
        // would hold the level-start launch gate forever (its heartbeats
        // keep refreshing last_received_input_ms, so the starvation clause
        // below never fires). This covers BOTH gate-closing states: seeded
        // but unready (keyframe sent, ready owed) and transition limbo
        // (setup re-sent by prepare_clients_for_loaded_level, ready + then
        // keyframe owed — has_initial_snapshot false, so the deadline is
        // stamped at the re-setup). The gate must be bounded: cut the dead
        // handshake through the same disconnect machinery.
        if (!client.client_ready &&
            client.ready_deadline_ms != 0 && now >= client.ready_deadline_ms)
        {
            timed_out_peers.push_back(
                {peer_id, client.ready_deadline_ms - DISCONNECT_TIMEOUT_MS});
            continue;
        }

        if (client.last_received_input_ms == 0 || now < client.last_received_input_ms)
            continue;

        if (now - client.last_received_input_ms >= DISCONNECT_TIMEOUT_MS)
            timed_out_peers.push_back({peer_id, client.last_received_input_ms});
    }

    for (const auto& [peer_id, grace_start_ms] : timed_out_peers)
    {
        TRACE("net", "server_timeout_disconnect peer=%u stale_ms=%u",
              static_cast<unsigned>(peer_id),
              static_cast<unsigned>(now - grace_start_ms));
        handle_transport_disconnect(peer_id, true, grace_start_ms);
    }

    update_disconnected_players(now);
}

void GameServer::clear_pending_exit_prompt()
{
    world_.pending_exit_prompt = false;
    world_.withdraw_requested = false;
    world_.withdraw_level = -1;
    pending_exit_prompt_state_.reset();
    // The suspension masked the starvation check while every client was
    // legitimately quiet; the silence must not count now that it lifted.
    restamp_input_freshness();
}

void GameServer::clear_pause_state()
{
    world_.paused = false;
    world_.pause_player_index = kNoPausePlayerIndex;
    pending_pause_state_.reset();
    // Same freshness restart as clear_pending_exit_prompt: without it, the
    // very step that processes a RESUME after a long pause menu would
    // starvation-cut every quiet peer (the mid-game ZOOM crash — the display
    // client's next send then threw "InProcessTransport peer 1 is not
    // connected").
    restamp_input_freshness();
}

void GameServer::handle_exit_prompt_response(bool accepted,
                                             bool player_answered)
{
    if (!pending_exit_prompt_state_.has_value())
        return;

    const PendingExitPromptState prompt = *pending_exit_prompt_state_;
    clear_pending_exit_prompt();

    if (!accepted)
    {
        // rule: With Gameplay Fixes off (the old game, treasure.cpp FAMILY_EXIT), a player who
        //   declines "Withdraw to X?" on a CAN_EXIT_WHENEVER level is asked "Exit to X?" next, for
        //   the same destination and seat; yes there ends the level as a win. With the setting on
        //   such a level never asks Withdraw (treasure_navigation.lua), and a timeout or a dead
        //   trigger is never a player's answer, so nothing follows. The level type is a set of
        //   flags: the CAN_EXIT_WHENEVER bit counts whatever other bits the type carries (the old
        //   game asks for the whole type with the setting off, a deliberate difference, #491).
        // tests: GameServerCoverage.a_declined_withdraw_on_a_can_exit_level_asks_exit_next_with_the_fixes_off
        // tests: GameServerCoverage.a_declined_withdraw_asks_nothing_more_with_the_fixes_on_or_on_a_plain_level_or_after_a_timeout
        // tests: GameServerCoverage.the_exit_after_a_declined_withdraw_reads_the_free_exit_bit_whatever_other_bits_are_set
        if (player_answered && prompt.withdraw_prompt &&
            world_.gameplay_fixes == 0 &&
            (world_.type & GameWorld::TYPE_CAN_EXIT_WHENEVER) != 0)
        {
            PendingExitPromptState exit_prompt;
            exit_prompt.destination_level = prompt.destination_level;
            exit_prompt.withdraw_prompt = false;
            constexpr std::string_view kWithdrawPrefix = "Withdraw to ";
            exit_prompt.prompt_text =
                prompt.prompt_text.starts_with(kWithdrawPrefix)
                ? "Exit to " + prompt.prompt_text.substr(kWithdrawPrefix.size())
                : std::format("Exit to Level {}?", prompt.destination_level);
            exit_prompt.opened_at_ms = now_ms();
            exit_prompt.triggering_player_index =
                prompt.triggering_player_index;
            open_exit_prompt(exit_prompt);
        }
        return;
    }

    bool handled = false;
    if (prompt.withdraw_prompt)
    {
        // The withdraw hook may reload or replace the old-level roster. Send
        // its last authoritative state first so EndGame cannot tally a stale
        // client mirror (especially while that client is awaiting a resync).
        send_forced_keyframe_to_ready_clients();
        handled = on_withdraw_accepted
            ? on_withdraw_accepted(prompt.destination_level)
            : false;
    }
    else
    {
        // An accepted exit completes the level like a win, but synchronously:
        // this path never ticks the world between the accept and the roster
        // persist inside on_exit_accepted, so the in-tick end-of-level
        // revive-all cannot cover it. Revive every hero still awaiting a
        // classic respawn first, or the finalize would drop it as dead.
        og::sim::classic_respawn_flush_pending(world_);
        send_forced_keyframe_to_ready_clients();
        handled = on_exit_accepted
            ? on_exit_accepted(prompt.destination_level)
            : false;
    }

    if (!handled)
        return;

    // Deliver the old level's outcome before either returning to the lobby or
    // sending the next level's InitialSetup. In particular, dedicated-server
    // exit wins used to transition without EndGame, so clients persisted their
    // pre-win wallet/cursor.
    forward_level_end_to_clients(prompt.withdraw_prompt ? 1 : 0,
                                 prompt.destination_level,
                                 /*terminal=*/return_to_lobby_mode_);
    if (return_to_lobby_mode_)
        return;

    prepare_clients_for_loaded_level();
}

void GameServer::abort_level_for_all()
{
    // A player chose "Quit this mission". Treat it as a deliberate party-wide
    // WITHDRAW to the current level: revert the roster to the level's start and
    // return every peer to the team-build menu (retry available) — rather than
    // the requesting client simply leaving and its character becoming AI. Any
    // player (host or client) may trigger this.
    withdraw_every_player(WithdrawCause::PlayerQuit);
}

void GameServer::end_mission_too_large()
{
    LogError("game_server_state_too_large level={} bound={}\n",
             world_.current_scenario, max_message_payload_bytes_);
    ended_too_large_ = true;
    withdraw_every_player(WithdrawCause::StateTooLarge);
}

void GameServer::withdraw_every_player(WithdrawCause cause)
{
    clear_pending_exit_prompt();
    clear_pause_state();

    const bool too_large = cause == WithdrawCause::StateTooLarge;
    const int destination = static_cast<int>(world_.current_scenario);
    // As with a prompted withdraw, the hook can restore the checkpoint before
    // EndGame is forwarded. Preserve ordering: old-level state, then outcome.
    // A state too large to send has no last state to send.
    if (!too_large)
        send_forced_keyframe_to_ready_clients();
    // A level too large before its first tick has nothing to undo, and a
    // reload would bring it back as large.
    const bool runs_hook = !too_large || world_.level_tick_count() != 0;
    const bool handled = (runs_hook && on_withdraw_accepted)
        ? on_withdraw_accepted(destination)
        : false;
    if (!handled && !too_large)
        return;

    const bool loads_in_session = handled && !return_to_lobby_mode_;
    forward_level_end_to_clients(
        1, destination, /*terminal=*/!loads_in_session,
        too_large ? std::string_view(kLevelTooLargeText) : std::string_view{},
        too_large ? EventReach::SetUpClients : EventReach::ReadyClients);
    if (!loads_in_session)
        return;

    prepare_clients_for_loaded_level();
}

bool GameServer::handle_level_transition(std::int16_t next_level)
{
    if (next_level < 0 || !on_level_transition)
        return false;

    if (on_save_sync)
        on_save_sync();

    if (!on_level_transition(next_level))
        return false;

    // Return-to-lobby: the hook finalized the cursor only (no next-level load).
    // The win's terminal EndGame was already forwarded for this game-ended tick,
    // so every display ends and returns to the menu — skip the in-session
    // client reload.
    if (return_to_lobby_mode_)
        return true;

    prepare_clients_for_loaded_level();
    return true;
}

void GameServer::forward_level_end_to_clients(int ending, int next_level,
                                              bool terminal,
                                              std::string_view reason,
                                              EventReach reach)
{
    SimEventBatch batch;

    Event set_palette_event;
    set_palette_event.kind = EventKind::SetPalette;
    set_palette_event.a = world_.current_palette_id;
    set_palette_event.b = 0u;
    batch.events.push_back(std::move(set_palette_event));

    Event request_redraw_event;
    request_redraw_event.kind = EventKind::RequestRedraw;
    batch.events.push_back(std::move(request_redraw_event));

    // A positive EndGame destination normally means an in-session transition.
    // Return-to-lobby uses that same destination to advance each private save,
    // so mark the batch explicitly as terminal. The display runtime treats a
    // SetEnd that accompanies EndGame as a marker and still runs the win fold.
    if (terminal)
    {
        Event set_end_event;
        set_end_event.kind = EventKind::SetEnd;
        batch.events.push_back(std::move(set_end_event));
    }

    Event endgame_event;
    endgame_event.kind = EventKind::EndGame;
    endgame_event.a =
        static_cast<std::uint32_t>(static_cast<std::int32_t>(ending));
    endgame_event.b =
        static_cast<std::uint32_t>(static_cast<std::int32_t>(next_level));
    // Why the level ended, when the server ended it (the displays say it).
    endgame_event.text = std::string(reason);
    batch.events.push_back(std::move(endgame_event));
    og::sim::normalize_endgame_event_order(batch);

    forward_event_batch(batch, reach);
}

void GameServer::send_forced_keyframe_to_ready_clients()
{
    const WorldSnapshot full = peek_keyframe_snapshot(world_);
    for (auto& [peer_id, client] : clients_)
    {
        if (!should_send_to_client(client))
            continue;

        WorldSnapshot per_client = full;
        seed_client_snapshot_baseline(client.snapshot_state, per_client);
        client.budget_pending_keyframe = false;
        client.force_keyframe = false;
        remember_snapshot_hash(client, per_client);
        transport_.send_snapshot(
            peer_id,
            std::make_shared<WorldSnapshot>(std::move(per_client)));
    }
}

void GameServer::prepare_clients_for_loaded_level()
{
    // A freshly loaded level must start live: drop any pause / exit-prompt that
    // was in effect when the transition was requested (e.g. a withdraw/exit
    // chosen from the pause menu). These server-side optionals gate step() but
    // are invisible to the level-load path, so without this the new level would
    // stay frozen — "in a level but no one can move".
    clear_pause_state();
    clear_pending_exit_prompt();
    ended_too_large_ = false;

    events_.clear();
    world_.clear_removed_entity_ids();
    world_.clear_grid_dirty_tiles();
    next_sim_event_sequence_ = 1;
    next_game_flow_event_sequence_ = 1;
    disconnected_players_.clear();
    disconnected_spectators_.clear();
    player_controls_.fill(nullptr);
    player_input_debounce_ = {};
    world_.control_hp = 0.0f;

    // Every client below gets its client_ready reset: the re-sent setups
    // carry a fresh generation so clients treat them as transitions (and
    // re-ready) even when the destination is the SAME level (quit-mission
    // reload).
    ++setup_generation_;

    const std::uint64_t now = now_ms();
    for (auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        client.initial_setup_sent = false;
        client.has_initial_snapshot = false;
        client.client_ready = false;
        client.allow_initial_keyframe_without_ready = false;
        // Bound the transition limbo: this client is owed a ClientReady (then
        // a keyframe, then a re-ready) before the launch gate can open, and
        // its heartbeats keep the input-starvation clock fresh — so the ready
        // deadline must start counting NOW, not at the (never-sent-without-
        // ready) keyframe. update_timeouts cuts an unready client one full
        // window after this stamp; the pause-suspension restamp extends any
        // nonzero deadline, so suspensions never count against it.
        client.ready_deadline_ms = now + DISCONNECT_TIMEOUT_MS;
        client.budget_pending_keyframe = false;
        client.force_keyframe = true;
        for (BoundPlayer& seat : client.bound_players)
        {
            seat.resume_in_dead_state = false;
            seat.pending_inputs.clear();
            seat.last_known_input = {};
            seat.last_received_input_tick = 0;
        }
        // Do not discard old-level hash expectations here. Full-snapshot
        // acknowledgements travel asynchronously and can arrive after this
        // synchronous level load; transport ordering keeps old and new
        // same-tick hashes strict in each per-tick deque.
        client.last_received_input_ms = now;
        reset_client_snapshot_state(client.snapshot_state);
    }

    rebind_players_for_loaded_level();

    for (const auto& [peer_id, client] : clients_)
    {
        (void)client;
        send_initial_setup(peer_id);
    }

    poll_incoming_messages();
    // Discard stale old-level inputs as before, but requeue messages that can
    // legitimately race the synchronous load: old snapshot acknowledgements,
    // plus the one-shot ClientReady a fast peer can send in response to the
    // InitialSetup above. Reverse iteration preserves their original wire
    // order when pushing onto the front of the pending queue.
    for (auto it = last_polled_messages_.rbegin();
         it != last_polled_messages_.rend(); ++it)
    {
        if (it->kind == TypedReceivedMessageKind::SnapshotHashCheck ||
            it->kind == TypedReceivedMessageKind::ClientReady)
        {
            pending_inbound_messages_.push_front(std::move(*it));
        }
    }
    last_polled_messages_.clear();

    // A level too large to send from its first tick ends as it loads: no
    // client could be sent its first keyframe of it.
    if (peek_measured_keyframe(world_).payload_bytes > max_message_payload_bytes_)
        end_mission_too_large();
}

void GameServer::rebind_players_for_loaded_level()
{
    struct PlayerBinding {
        PeerId peer_id = 0;
        std::size_t player_index = 0;
        short team_num = 0;
        std::uint8_t local_slot = 0;
    };

    std::vector<PlayerBinding> bindings;
    bindings.reserve(clients_.size());
    for (const auto& [peer_id, client] : clients_)
    {
        for (const BoundPlayer& seat : client.bound_players)
        {
            bindings.push_back(PlayerBinding{
                .peer_id = peer_id,
                .player_index = seat.player_index,
                .team_num = seat.team_num,
                .local_slot = seat.local_slot,
            });
        }
    }

    std::sort(bindings.begin(), bindings.end(),
              [](const PlayerBinding& lhs, const PlayerBinding& rhs) {
                  if (lhs.player_index != rhs.player_index)
                      return lhs.player_index < rhs.player_index;
                  return lhs.peer_id < rhs.peer_id;
              });

    for (const PlayerBinding& binding : bindings)
    {
        bind_player(binding.peer_id, binding.player_index, binding.team_num,
                    nullptr, binding.local_slot);
    }
}

std::size_t GameServer::infer_exit_triggering_player_index() const noexcept
{
    constexpr std::size_t kNoPlayer = static_cast<std::size_t>(-1);
    std::size_t fallback = kNoPlayer;

    for (const auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        for (const BoundPlayer& seat : client.bound_players)
        {
            if (seat.control == nullptr || seat.control->dead())
                continue;

            if (seat.control->skip_exit() == 10)
                return seat.player_index;

            if (fallback == kNoPlayer && seat.control->skip_exit() > 1)
                fallback = seat.player_index;
        }
    }

    return fallback;
}

void GameServer::handle_pause_request(PeerId peer_id)
{
    if (pending_exit_prompt_state_.has_value())
        return;

    const auto client_it = clients_.find(peer_id);
    if (client_it == clients_.end() || !client_it->second.has_player_binding())
        return;

    ConnectedClientState& client = client_it->second;
    const std::uint64_t now = now_ms();

    if (pending_pause_state_.has_value())
    {
        // Keep-alive: a repeat request from the peer whose seat OWNS the
        // pending pause refreshes the auto-resume deadline (the pause menu
        // re-requests while open, defeating PAUSE_TIMEOUT_MS). No
        // re-broadcast, no rate-limit stamp; any other peer's repeat is
        // still rejected.
        const std::size_t owner = pending_pause_state_->player_index;
        const bool owns_pause = std::any_of(
            client.bound_players.begin(), client.bound_players.end(),
            [owner](const BoundPlayer& seat) {
                return seat.player_index == owner;
            });
        if (owns_pause)
            pending_pause_state_->opened_at_ms = now;
        return;
    }

    // The anti-grief rate limit applies to REMOTE peers only. The host peer
    // is this machine's own display client: its pause menu must always be
    // able to re-pause (close + reopen within the window), and there is no
    // one for the local machine to grief.
    const bool host_peer =
        host_peer_id_.has_value() && *host_peer_id_ == peer_id;
    if (!host_peer &&
        client.last_pause_request_ms != 0 &&
        now >= client.last_pause_request_ms &&
        now - client.last_pause_request_ms < PAUSE_RATE_LIMIT_MS)
    {
        return;
    }

    // The pause wire message carries no seat slot; attribute the pause to the
    // peer's first seat.
    const BoundPlayer& seat = client.bound_players.front();
    client.last_pause_request_ms = now;
    world_.paused = true;
    world_.pause_player_index = static_cast<std::uint8_t>(seat.player_index);

    PendingPauseState state;
    state.player_index = seat.player_index;
    state.player_name = player_name_from_control(seat.control, seat.player_index);
    state.opened_at_ms = now;
    pending_pause_state_ = state;

    PauseBroadcastMessage message;
    message.player_index = static_cast<std::uint8_t>(seat.player_index);
    message.player_name = state.player_name;
    for (const auto& [other_peer_id, other_client] : clients_)
    {
        (void)other_client;
        transport_.send_pause_broadcast(
            other_peer_id,
            std::make_shared<PauseBroadcastMessage>(message));
    }
}

// ABILITIES (protocol v23): a seat sets the ability layout of the character
// it drives. The edit lands on the SERVER's guy record; nothing else reads a
// belt here, so no tick and no broadcast: the next snapshot's guy list carries
// the bytes to every mirror, and a mission win merges the guy (belt included)
// into the save. Accepted paused or running. Every refusal is silent on the
// wire (the client's next delta simply shows the old layout).
void GameServer::handle_belt_change(ConnectedClientState& client,
                                    const BeltChangeMessage& message)
{
    const auto refuse = [&](BeltChangeVerdict verdict, const char* why) {
        last_belt_change_verdict_ = verdict;
        (void)why; // TRACE is a no-op outside TESTING builds
        TRACE("belt", "refused: %s (seat %u, entity %u)", why,
              static_cast<unsigned>(message.local_slot),
              static_cast<unsigned>(message.entity_id));
    };

    // 1. The seat is one this peer has bound.
    const auto seat_it = std::find_if(
        client.bound_players.begin(),
        client.bound_players.end(),
        [&message](const BoundPlayer& seat) {
            return seat.local_slot == message.local_slot;
        });
    if (seat_it == client.bound_players.end())
        return refuse(BeltChangeVerdict::SeatNotBound, "seat not bound");

    // 2. The seat still drives a live walker, and it is the one the screen
    //    opened on. A Switch, or a ghost's POSSESS that moves control to the
    //    host body, between open and BACK makes the id stale.
    walker* const control = seat_it->control;
    if (control == nullptr)
        return refuse(BeltChangeVerdict::NoBody, "seat drives nothing");
    if (control->dead())
        return refuse(BeltChangeVerdict::DeadBody, "body is dead");
    if (control->entity_id() != message.entity_id)
        return refuse(BeltChangeVerdict::StaleEntity, "stale entity");

    // 3. Only a character with a guy record has a layout to keep. Summons,
    //    raised dead and possessed hosts have none and keep using the class
    //    default.
    if (control->myguy == nullptr)
        return refuse(BeltChangeVerdict::NoGuyRecord, "no guy record");

    // 4. Ownership is control: the seat drives this walker, so it may set its
    //    keys (under owner-locked policy a seat can only drive its own
    //    machine's heroes anyway).
    control->myguy->belt = message.belt;
    last_belt_change_verdict_ = BeltChangeVerdict::Accepted;
    TRACE("belt", "accepted: seat %u entity %u",
          static_cast<unsigned>(message.local_slot),
          static_cast<unsigned>(message.entity_id));
}

void GameServer::handle_pause_response()
{
    clear_pause_state();
}

bool GameServer::apply_polled_inputs(std::uint32_t expected_tick)
{
    bool should_tick_world = true;

    // Deterministic application order: every bound seat across every peer,
    // sorted by GLOBAL player index (the unordered_map iteration order was
    // never deterministic; multi-seat peers make imposing one cheap and
    // worthwhile now).
    std::vector<BoundPlayer*> ordered_seats;
    ordered_seats.reserve(clients_.size());
    for (auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        for (BoundPlayer& seat : client.bound_players)
            ordered_seats.push_back(&seat);
    }
    std::sort(ordered_seats.begin(), ordered_seats.end(),
              [](const BoundPlayer* lhs, const BoundPlayer* rhs) {
                  return lhs->player_index < rhs->player_index;
              });

    for (BoundPlayer* const seat_ptr : ordered_seats)
    {
        BoundPlayer& seat = *seat_ptr;
        const std::size_t player_index = seat.player_index;
        walker* const previous_control = seat.control;
        if (seat.resume_in_dead_state && seat.control != nullptr &&
            seat.control->dead())
        {
            player_controls_[player_index] = seat.control;
            continue;
        }

        seat.resume_in_dead_state = false;
        if (seat.control == nullptr)
        {
            // A CTF revive restored this player's walker in place with its
            // user tag intact; rebind it (the previous_control diff below
            // broadcasts the ControlChange to every mirror).
            if (walker* reclaimed = find_match_reclaim_control(player_index))
            {
                seat.control = reclaimed;
                if (reclaimed->stats() != nullptr)
                    world_.control_hp = reclaimed->stats()->hitpoints();
            }
        }
        const PlayerInput input = select_effective_input(seat, expected_tick);
        SimInputResult result;
        {
            // The seat's input runs in the level its body stands in; every
            // write to the server's world below waits for the scope to close.
            GameWorld& level = og::mission::level_holding(world_, seat.control);
            const og::mission::LevelScopeInMission in_level(level);
            result = sim_process_player_input(
                input,
                seat.control,
                level,
                static_cast<short>(player_index),
                seat.team_num,
                player_input_debounce_[player_index],
                &events_);
        }

        player_controls_[player_index] = seat.control;
        if (seat.control != previous_control)
            maybe_send_control_change(player_index, seat.control);
        if (result.control_hp_changed)
            world_.control_hp = result.control_hp;
        if (result.endgame_requested &&
            !og::sim::respawn_suppress_team_wipe_endgame(
                world_, seat.team_num))
        {
            if (has_living_member_for_any_bound_team(
                    world_, clients_, disconnected_players_))
            {
                continue;
            }

            world_.ending = result.endgame_type;
            emit_event(&events_, EventKind::EndGame,
                       static_cast<std::uint32_t>(result.endgame_type),
                       static_cast<std::uint32_t>(-1));
            should_tick_world = false;
        }
    }

    return should_tick_world;
}

bool GameServer::send_first_keyframe(PeerId peer_id,
                                     SnapshotCaptureMode capture_mode)
{
    MeasuredKeyframe keyframe = capture_server_keyframe(world_, capture_mode);
    if (keyframe.payload_bytes > max_message_payload_bytes_)
        return false;
    ConnectedClientState& client = clients_.at(peer_id);
    seed_client_snapshot_baseline(client.snapshot_state, keyframe.snapshot);
    client.has_initial_snapshot = true;
    client.client_ready = false;
    client.ready_deadline_ms = now_ms() + DISCONNECT_TIMEOUT_MS;
    client.allow_initial_keyframe_without_ready = false;
    client.budget_pending_keyframe = false;
    client.force_keyframe = false;
    remember_snapshot_hash(client, keyframe.snapshot);
    transport_.send_snapshot(
        peer_id, std::make_shared<WorldSnapshot>(std::move(keyframe.snapshot)));
    return true;
}

void GameServer::send_initial_snapshot(PeerId peer_id,
                                       SnapshotCaptureMode capture_mode)
{
    send_initial_setup(peer_id);
    if (!send_first_keyframe(peer_id, capture_mode))
        end_mission_too_large();
}

void GameServer::send_initial_snapshots(SnapshotCaptureMode capture_mode)
{
    // Every client gets its setup, so the level end of a state too large
    // reaches each of them; no keyframe is tried after the first refused.
    bool too_large = false;
    for (const auto& [peer_id, client] : clients_)
    {
        (void)client;
        send_initial_setup(peer_id);
        too_large = too_large || !send_first_keyframe(peer_id, capture_mode);
    }
    if (too_large)
        end_mission_too_large();
}

bool GameServer::should_send_to_client(const ConnectedClientState& client) const
{
    return client.has_initial_snapshot && client.client_ready;
}

bool GameServer::should_send_keyframe(const ConnectedClientState& client,
                                      const WorldSnapshot& snapshot) const
{
    const bool should_send =
        client.force_keyframe ||
        (snapshot.tick_count != 0 &&
         (snapshot.tick_count % KEYFRAME_INTERVAL_TICKS) == 0) ||
        pending_exit_prompt_state_.has_value() ||
        pending_pause_state_.has_value() ||
        snapshot.tick_count <= client.snapshot_state.last_sent_tick;

    og::runtime::RuntimeTraceRecord trace =
        og::runtime::make_runtime_trace_record(
            "game_server",
            should_send ? "keyframe_required" : "delta_snapshot_allowed");
    trace.tick = snapshot.tick_count;
    trace.snapshot_kind = should_send ? "keyframe" : "delta";
    og::runtime::emit_runtime_trace(std::move(trace));
    return should_send;
}

void GameServer::forward_event_batch(const SimEventBatch& batch, EventReach reach)
{
    if (batch.events.empty())
        return;

    SimEventBatch sim_batch;
    SimEventBatch game_flow_batch;
    og::sim::split_event_batches(batch, sim_batch, game_flow_batch);
    // No reader takes a batch of more than kMaxEventBatchEvents events: a
    // longer run goes as consecutive batches, each with its own sequence.
    const std::vector<SimEventBatch> sim_batches =
        bounded_event_batches(std::move(sim_batch), next_sim_event_sequence_);
    const std::vector<SimEventBatch> game_flow_batches = bounded_event_batches(
        std::move(game_flow_batch), next_game_flow_event_sequence_);

    for (const auto& [peer_id, client] : clients_)
    {
        const bool reached = reach == EventReach::SetUpClients
            ? client.initial_setup_sent
            : should_send_to_client(client);
        if (!reached)
            continue;

        for (const SimEventBatch& part : sim_batches)
        {
            transport_.send_sim_event_batch(
                peer_id,
                std::make_shared<SimEventBatch>(part));
        }
        for (const SimEventBatch& part : game_flow_batches)
        {
            transport_.send_game_flow_event_batch(
                peer_id,
                std::make_shared<SimEventBatch>(part));
        }
    }
}

void GameServer::remember_snapshot_hash(ConnectedClientState& client,
                                        const WorldSnapshot& snapshot,
                                        bool expect_client_hash_check)
{
    if (!expect_client_hash_check)
        return;

    client.expected_snapshot_hashes[snapshot.tick_count].push_back(
        snapshot.snapshot_hash);
    const std::uint32_t oldest_tick =
        snapshot.tick_count > (KEYFRAME_INTERVAL_TICKS * 2)
            ? snapshot.tick_count - (KEYFRAME_INTERVAL_TICKS * 2)
            : 0U;
    for (auto it = client.expected_snapshot_hashes.begin();
         it != client.expected_snapshot_hashes.end();)
    {
        if (it->first < oldest_tick)
            it = client.expected_snapshot_hashes.erase(it);
        else
            ++it;
    }
}

walker* GameServer::find_match_reclaim_control(std::size_t player_index) const
{
    // Gate on an active scripted match or an active classic respawn mode
    // so plain non-respawning behavior is untouched.
    if (!og::sim::mode_scripted_active(world_) &&
        !og::sim::classic_respawn_active(world_))
        return nullptr;

    // Every level of the mission, the entry level first.
    return og::mission::find_object(world_, [player_index](const walker& entity) {
        return !entity.dead() && !entity.hidden() && entity.query_order() == Order::Living &&
               entity.user() == static_cast<int>(player_index);
    });
}

void GameServer::maybe_send_control_change(std::size_t player_index, walker* control)
{
    ControlChangeMessage message;
    message.player_index = static_cast<std::uint8_t>(player_index);
    message.entity_id = control != nullptr ? control->entity_id() : 0U;

    for (const auto& [peer_id, client] : clients_)
    {
        (void)client;
        transport_.send_control_change(
            peer_id,
            std::make_shared<ControlChangeMessage>(message));
    }
}

void GameServer::maybe_resolve_world_events(SimEventBatch& batch,
                                            WorldSnapshot& snapshot)
{
    std::optional<Event> exit_request = std::nullopt;
    std::optional<Event> withdraw_request = std::nullopt;
    std::vector<Event> filtered;
    filtered.reserve(batch.events.size());

    for (const auto& event : batch.events)
    {
        switch (event.kind)
        {
        case EventKind::RequestExitConfirmation:
            if (!exit_request.has_value())
                exit_request = event;
            break;

        case EventKind::WithdrawToLevel:
            if (!withdraw_request.has_value())
                withdraw_request = event;
            break;

        default:
            filtered.push_back(event);
            break;
        }
    }

    batch.events = std::move(filtered);
    og::sim::normalize_endgame_event_order(batch);

    if (!exit_request.has_value() || pending_exit_prompt_state_.has_value())
        return;

    PendingExitPromptState prompt;
    prompt.destination_level = static_cast<std::int16_t>(
        static_cast<std::int32_t>(exit_request->a));
    prompt.withdraw_prompt = exit_request->b != 0;
    prompt.prompt_text = exit_request->text.empty()
        ? (prompt.withdraw_prompt
               ? std::format("Withdraw to Level {}?", prompt.destination_level)
               : std::format("Exit to Level {}?", prompt.destination_level))
        : exit_request->text;
    prompt.opened_at_ms = now_ms();
    prompt.triggering_player_index = infer_exit_triggering_player_index();
    open_exit_prompt(prompt);

    snapshot.pending_exit_prompt = true;
    snapshot.withdraw_requested = world_.withdraw_requested;
    snapshot.withdraw_level = world_.withdraw_level;

    (void)withdraw_request;
}

void GameServer::open_exit_prompt(const PendingExitPromptState& prompt)
{
    pending_exit_prompt_state_ = prompt;

    world_.pending_exit_prompt = true;
    world_.withdraw_requested = prompt.withdraw_prompt;
    world_.withdraw_level = prompt.withdraw_prompt
        ? prompt.destination_level
        : -1;

    ExitPromptBroadcastMessage message;
    message.destination_level = prompt.destination_level;
    message.withdraw_prompt = prompt.withdraw_prompt;
    message.prompt_text = prompt.prompt_text;

    // Prompt ONLY the player who triggered the exit/withdraw. Showing the
    // blocking yes/no on every display would (a) force the whole party to
    // confirm and (b) freeze the host's loop — and therefore the server — on its
    // own modal, so a client's "Yes" couldn't be processed until the host also
    // answered. The triggering player's confirmation drives the exit/withdraw
    // for everyone (handle_exit_prompt_response -> forward_level_end_to_clients).
    const auto send_prompt_to = [&](og::sim::PeerId peer_id) {
        transport_.send_exit_prompt_broadcast(
            peer_id, std::make_shared<ExitPromptBroadcastMessage>(message));
    };

    bool prompted_trigger = false;
    if (prompt.triggering_player_index != static_cast<std::size_t>(-1))
    {
        for (const auto& [peer_id, client] : clients_)
        {
            const bool owns_trigger_seat = std::any_of(
                client.bound_players.begin(),
                client.bound_players.end(),
                [&prompt](const BoundPlayer& seat) {
                    return seat.player_index ==
                        prompt.triggering_player_index;
                });
            if (owns_trigger_seat)
            {
                send_prompt_to(peer_id);
                prompted_trigger = true;
                break;
            }
        }
    }

    if (!prompted_trigger)
    {
        // Couldn't identify the triggering player (e.g. a synthesized event):
        // fall back to prompting everyone — an extra confirmation beats a stuck
        // exit.
        for (const auto& [peer_id, client] : clients_)
        {
            (void)client;
            send_prompt_to(peer_id);
        }
    }
}

void GameServer::broadcast_current_state(SnapshotCaptureMode capture_mode,
                                         EventDeliveryMode event_mode)
{
    // The mission ended for its size: nothing more is sent until a level
    // loads.
    if (ended_too_large_)
        return;
    og::runtime::emit_runtime_trace(
        og::runtime::make_runtime_trace_record(
            "game_server", "broadcast_current_state_begin"));
    WorldSnapshot snapshot = capture_server_snapshot(world_, capture_mode);
    if (pending_exit_prompt_state_.has_value())
    {
        snapshot.pending_exit_prompt = true;
        snapshot.withdraw_requested = world_.withdraw_requested;
        snapshot.withdraw_level = world_.withdraw_level;
    }
    if (pending_pause_state_.has_value())
    {
        snapshot.paused = true;
        snapshot.pause_player_index = world_.pause_player_index;
    }

    std::optional<SimEventBatch> drained_batch = std::nullopt;
    if (event_mode == EventDeliveryMode::Drain)
    {
        drained_batch = drain_sim_events(events_);
        // Lift the tick's floating damage/heal numbers off EVERY
        // authoritative walker and onto the batch (and drain every walker's
        // list, closing the headless growth: render is the only eraser).
        // Seat-bound owners go first under a per-tick budget; which pane
        // paints which number stays a render rule. Cosmetic-only, so
        // it rides the drained batch before the ordering/state helpers below
        // — both filter by specific kinds and ignore this one. Keyframe
        // resends to late joiners take the other arm and lift nothing.
        lift_damage_number_events(world_, player_controls_,
                                  drained_batch->events);
        maybe_resolve_world_events(*drained_batch, snapshot);
        apply_authoritative_event_state(world_, *drained_batch, snapshot);
        if (snapshot.game_ended)
        {
            // Synthesize level-completion display events from authoritative
            // snapshot state. The deterministic sim (GameWorld::tick) no longer
            // emits these (matching master, which signals level-end
            // imperatively via screen.cpp/endgame()); the broadcast layer
            // re-derives them here so the client mirror still receives the
            // palette/redraw/end notifications it consumes.
            if (!contains_event_kind(*drained_batch, EventKind::SetPalette))
            {
                Event set_palette_event;
                set_palette_event.kind = EventKind::SetPalette;
                set_palette_event.a = snapshot.current_palette_id;
                set_palette_event.b = 0u;
                drained_batch->events.push_back(std::move(set_palette_event));
            }
            if (!contains_event_kind(*drained_batch, EventKind::RequestRedraw))
            {
                Event request_redraw_event;
                request_redraw_event.kind = EventKind::RequestRedraw;
                drained_batch->events.push_back(std::move(request_redraw_event));
            }
            // SetEnd tells the display to end its session (world.end=1). Only
            // send it for a terminal outcome (no next level). When the win
            // auto-advances to a next level the display must NOT end — it
            // follows the server into the next level via the transition
            // InitialSetup; sending SetEnd here would freeze the next level.
            if ((snapshot.next_level < 0 || return_to_lobby_mode_) &&
                !contains_event_kind(*drained_batch, EventKind::SetEnd))
            {
                Event set_end_event;
                set_end_event.kind = EventKind::SetEnd;
                drained_batch->events.push_back(std::move(set_end_event));
            }
            if (!contains_endgame_event(*drained_batch))
            {
                Event endgame_event;
                endgame_event.kind = EventKind::EndGame;
                endgame_event.a = static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(snapshot.ending));
                endgame_event.b = static_cast<std::uint32_t>(
                    static_cast<std::int32_t>(snapshot.next_level));
                drained_batch->events.push_back(std::move(endgame_event));
                og::sim::normalize_endgame_event_order(*drained_batch);
            }
        }
    }

    const bool delivering_endgame =
        snapshot.game_ended ||
        (drained_batch.has_value() && contains_endgame_event(*drained_batch));

    // SDL network sessions return to their live lobby between levels. Commit
    // that terminal result before any peer can consume the synthesized
    // EndGame; otherwise a failed save would be discovered only after every
    // display had already returned to the menu. A failed terminal persist is
    // unrecoverable for this outcome (the fold is not safely replayable), so
    // report it loudly and still deliver one coherent terminal result.
    bool transition_attempted_before_delivery = false;
    if (snapshot.game_ended && snapshot.next_level != -1 &&
        return_to_lobby_mode_)
    {
        transition_attempted_before_delivery = true;
        if (!handle_level_transition(snapshot.next_level))
        {
            LogError(
                "terminal_level_persistence_failed level={} next={} "
                "continuing_with_unrecoverable_terminal_outcome\n",
                world_.current_scenario,
                snapshot.next_level);
        }
    }

    std::optional<MeasuredKeyframe> keyframe = std::nullopt;
    const auto ensure_keyframe = [&]() -> const WorldSnapshot& {
        if (!keyframe.has_value())
            keyframe = peek_measured_keyframe(world_);
        return keyframe->snapshot;
    };
    snapshot.snapshot_hash = ensure_keyframe().snapshot_hash;

    // A state above the payload bound cannot be sent, even in parts: the
    // mission ends for every player, as when they quit it. A tick that ends
    // the level on its own ends as it ended.
    if (!delivering_endgame &&
        keyframe->payload_bytes > max_message_payload_bytes_)
    {
        end_mission_too_large();
        return;
    }

    std::vector<PeerId> ordered_peers;
    ordered_peers.reserve(clients_.size());
    for (const auto& [peer_id, client] : clients_)
    {
        (void)client;
        ordered_peers.push_back(peer_id);
    }
    std::sort(ordered_peers.begin(), ordered_peers.end());

    bool can_broadcast_keyframe = !ordered_peers.empty();
    for (const PeerId peer_id : ordered_peers)
    {
        const ConnectedClientState& client = clients_.at(peer_id);
        if (!client.initial_setup_sent ||
            !client.has_initial_snapshot ||
            !should_send_to_client(client) ||
            (!delivering_endgame &&
             !should_send_keyframe(client, snapshot)) ||
            client.allow_initial_keyframe_without_ready ||
            client.budget_pending_keyframe)
        {
            can_broadcast_keyframe = false;
            break;
        }
    }

    bool broadcast_keyframe_sent = false;
    std::size_t keyframe_budget_remaining = kMaxKeyframesPerTick;
    for (const PeerId peer_id : ordered_peers)
    {
        ConnectedClientState& client = clients_.at(peer_id);
        if (!client.initial_setup_sent)
        {
            if (!client.has_player_binding() && !client.spectator_admitted)
                continue;
            // The state was measured above: it fits, or this tick ends the
            // level on its own and the joiner goes unseeded.
            send_initial_setup(peer_id);
            (void)send_first_keyframe(peer_id, SnapshotCaptureMode::Peek);
            continue;
        }

        if (!client.has_initial_snapshot)
        {
            if (!client.client_ready && !client.allow_initial_keyframe_without_ready)
                continue;
            const bool budgeted_initial_keyframe =
                client.allow_initial_keyframe_without_ready ||
                client.budget_pending_keyframe;
            if (budgeted_initial_keyframe && keyframe_budget_remaining == 0)
            {
                client.force_keyframe = true;
                continue;
            }

            WorldSnapshot full = ensure_keyframe();
            seed_client_snapshot_baseline(client.snapshot_state, full);
            client.has_initial_snapshot = true;
            client.client_ready = false;
            client.ready_deadline_ms = now_ms() + DISCONNECT_TIMEOUT_MS;
            client.allow_initial_keyframe_without_ready = false;
            client.budget_pending_keyframe = false;
            client.force_keyframe = false;
            remember_snapshot_hash(client, full);
            transport_.send_snapshot(
                peer_id,
                std::make_shared<WorldSnapshot>(std::move(full)));
            if (budgeted_initial_keyframe && keyframe_budget_remaining > 0)
                --keyframe_budget_remaining;
            continue;
        }

        if (!should_send_to_client(client))
            continue;

        // A terminal event must never outrun the state it tallies. Force a
        // full snapshot even when the ordinary cadence would send a delta;
        // this also heals any client-side gap before EndGame is dispatched.
        const bool keyframe_required =
            delivering_endgame || should_send_keyframe(client, snapshot);
        const bool budgeted_keyframe =
            !delivering_endgame &&
            (client.allow_initial_keyframe_without_ready ||
             (client.force_keyframe && client.budget_pending_keyframe));
        if (keyframe_required)
        {
            if (can_broadcast_keyframe)
            {
                const WorldSnapshot& full = ensure_keyframe();
                if (!broadcast_keyframe_sent)
                {
                    og::runtime::RuntimeTraceRecord trace =
                        og::runtime::make_runtime_trace_record(
                            "game_server", "broadcast_keyframe_shared");
                    trace.tick = full.tick_count;
                    trace.snapshot_kind = "keyframe";
                    og::runtime::emit_runtime_trace(std::move(trace));
                    // Parts of one keyframe go back to back to every peer.
                    for (const std::vector<std::uint8_t>& frame :
                         snapshot_message_frames(full))
                    {
                        transport_.broadcast(frame.data(), frame.size());
                    }
                    broadcast_keyframe_sent = true;
                }
                seed_client_snapshot_baseline(client.snapshot_state, full);
                client.allow_initial_keyframe_without_ready = false;
                client.budget_pending_keyframe = false;
                client.force_keyframe = false;
                remember_snapshot_hash(client, full);
                continue;
            }

            if (budgeted_keyframe && keyframe_budget_remaining == 0)
            {
                client.force_keyframe = true;
                continue;
            }
            WorldSnapshot full = ensure_keyframe();
            og::runtime::RuntimeTraceRecord trace =
                og::runtime::make_runtime_trace_record(
                    "game_server", "broadcast_keyframe_direct");
            trace.tick = full.tick_count;
            trace.snapshot_kind = "keyframe";
            og::runtime::emit_runtime_trace(std::move(trace));
            seed_client_snapshot_baseline(client.snapshot_state, full);
            client.allow_initial_keyframe_without_ready = false;
            client.budget_pending_keyframe = false;
            client.force_keyframe = false;
            remember_snapshot_hash(client, full);
            transport_.send_snapshot(
                peer_id,
                std::make_shared<WorldSnapshot>(std::move(full)));
            if (budgeted_keyframe && keyframe_budget_remaining > 0)
                --keyframe_budget_remaining;
            continue;
        }

        accumulate_snapshot_for_client(client.snapshot_state, snapshot);
        WorldSnapshot delta =
            consume_delta_snapshot_for_client(client.snapshot_state, snapshot);
        client.budget_pending_keyframe = false;
        client.force_keyframe = false;
        og::runtime::RuntimeTraceRecord trace =
            og::runtime::make_runtime_trace_record(
                "game_server", "broadcast_delta_snapshot");
        trace.tick = delta.tick_count;
        trace.snapshot_kind = "delta";
        og::runtime::emit_runtime_trace(std::move(trace));
        // Clients only auto-send hash checks for full snapshots and periodic
        // delta ticks. Skipping non-periodic deltas avoids same-tick pause or
        // exit keyframes being compared against an earlier delta hash for the
        // same authoritative tick.
        remember_snapshot_hash(
            client,
            delta,
            delta.tick_count != 0 &&
                (delta.tick_count % KEYFRAME_INTERVAL_TICKS) == 0);
        transport_.send_delta_snapshot(
            peer_id,
            std::make_shared<WorldSnapshot>(std::move(delta)));
    }

    consume_authoritative_visual_transients(world_, capture_mode);

    if (drained_batch.has_value())
        forward_event_batch(*drained_batch);

    if (snapshot.game_ended && snapshot.next_level != -1 &&
        !transition_attempted_before_delivery)
    {
        (void)handle_level_transition(snapshot.next_level);
    }

    og::runtime::emit_runtime_trace(
        og::runtime::make_runtime_trace_record(
            "game_server", "broadcast_current_state_end"));
}

bool GameServer::launch_gate_closed() const
{
    // Level-start only: once tick 1 has run this level, the gate is open for
    // good (mid-level joins and spectators heal through the normal catch-up
    // arms without freezing the world).
    if (world_.level_tick_count() != 0)
        return false;

    for (const auto& [peer_id, client] : clients_)
    {
        (void)peer_id;
        // Seeded but unconfirmed: draining now would drop the tick-1 batch
        // at the should_send_to_client refusal (#239).
        if (client.has_initial_snapshot && !client.client_ready)
            return true;
        // Level-transition limbo: prepare_clients_for_loaded_level re-sent
        // the InitialSetup but reset the snapshot seed, so this client is
        // still owed its keyframe. The dedicated server's level 2+ first
        // tick historically drained into exactly this window.
        if (client.initial_setup_sent && !client.has_initial_snapshot)
            return true;
    }
    return false;
}

void GameServer::broadcast_launch_handshake()
{
    // The mission ended for its size: no first keyframe is sent until a level
    // loads.
    if (ended_too_large_)
        return;
    std::vector<PeerId> ordered_peers;
    ordered_peers.reserve(clients_.size());
    for (const auto& [peer_id, client] : clients_)
    {
        (void)client;
        ordered_peers.push_back(peer_id);
    }
    std::sort(ordered_peers.begin(), ordered_peers.end());

    // Every client owed a setup gets it, so the level end of a state too large
    // reaches each of them; no keyframe is tried after the first refused.
    bool too_large = false;
    std::size_t keyframe_budget_remaining = kMaxKeyframesPerTick;
    for (const PeerId peer_id : ordered_peers)
    {
        ConnectedClientState& client = clients_.at(peer_id);
        if (!client.initial_setup_sent)
        {
            if (!client.has_player_binding() && !client.spectator_admitted)
                continue;
            send_initial_setup(peer_id);
            too_large =
                too_large || !send_first_keyframe(peer_id, SnapshotCaptureMode::Peek);
            continue;
        }

        if (client.has_initial_snapshot)
            continue;

        // The catch-up keyframe for a re-setup client (level transition):
        // same shape and budget as broadcast_current_state's arm, Peek-only.
        if (!client.client_ready && !client.allow_initial_keyframe_without_ready)
            continue;
        const bool budgeted_initial_keyframe =
            client.allow_initial_keyframe_without_ready ||
            client.budget_pending_keyframe;
        if (budgeted_initial_keyframe && keyframe_budget_remaining == 0)
        {
            client.force_keyframe = true;
            continue;
        }
        if (too_large || !send_first_keyframe(peer_id, SnapshotCaptureMode::Peek))
        {
            too_large = true;
            continue;
        }
        if (budgeted_initial_keyframe && keyframe_budget_remaining > 0)
            --keyframe_budget_remaining;
    }
    if (too_large)
        end_mission_too_large();
}

void GameServer::step()
{
    og::runtime::emit_runtime_trace(
        og::runtime::make_runtime_trace_record(
            "game_server", "step_begin"));
    const std::uint32_t next_tick = world_.tick_count_ + 1;
    events_.current_tick_ = next_tick;
    poll_incoming_messages();
    process_non_input_messages(next_tick);

    // LEVEL-START LAUNCH GATE (#239): while any seeded client has not
    // confirmed ready, tick 1 must not run and the event log must not drain —
    // the tick-1 batch (level on_load announcements, mode-init text) plays
    // for everyone or not yet. Message polling and timeouts above still run
    // every step, and the narrow handshake broadcast below serves initial
    // snapshots so the gate makes progress; the ready deadline bounds it.
    if (launch_gate_closed())
    {
        broadcast_launch_handshake();
        og::runtime::RuntimeTraceRecord gate_trace =
            og::runtime::make_runtime_trace_record(
                "game_server", "step_launch_gate_held");
        gate_trace.tick = world_.tick_count_;
        og::runtime::emit_runtime_trace(std::move(gate_trace));
        return;
    }

    bool should_tick_world =
        !pending_exit_prompt_state_.has_value() && !pending_pause_state_.has_value();
    if (should_tick_world)
        should_tick_world = apply_polled_inputs(next_tick);
    if (should_tick_world)
        process_disconnected_players(next_tick);
    if (should_tick_world)
    {
        // #466: only a level nobody plays times out. A seat counts while its
        // client is connected or its dropped player is still in the grace
        // window, so a brief link loss never ends a long level.
        world_.level_unattended =
            std::none_of(clients_.begin(), clients_.end(),
                         [](const auto& entry) { return entry.second.has_player_binding(); }) &&
            std::none_of(disconnected_players_.begin(), disconnected_players_.end(),
                         [](const DisconnectedPlayer& d) { return !d.ai_control_enabled; });
        world_.tick();
    }

    broadcast_current_state(SnapshotCaptureMode::Consume,
                            EventDeliveryMode::Drain);
    og::runtime::RuntimeTraceRecord trace =
        og::runtime::make_runtime_trace_record(
            "game_server", "step_end");
    trace.tick = world_.tick_count_;
    og::runtime::emit_runtime_trace(std::move(trace));
}

} // namespace og::sim
