/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// A mission of several levels (docs/multi-level-design.md, sections 4 to 7).
//
// Each level is its own GameWorld. The entry level's world, the root, owns a
// Mission, which owns every other level of the mission (its members); each
// member knows its root. A world with no Mission is a mission of one level and
// takes none of this code; every free function below answers for it too (its
// root is itself, one level, index 0).
//
// The mission's state (the clock, the end flags, the score, the respawn and
// mode state, the counters, the session's settings) is held by one level at a
// time: by the root outside a level's turn, and by the level being run inside
// one. MissionLevelScope hands it from the level that holds it to the level it
// enters and back, so sim code keeps reading and writing it through
// current_game->world as it always has.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

class GameWorld;
class walker;
namespace og::sim { class SimEventLog; }

namespace og::mission {

// A mission holds at most this many levels, the root included.
inline constexpr int kMaxLevels = 32;

// How a walker changes level: decides the landing search (section 6.2).
enum class TransferKind : std::uint8_t { Stair, Fall, Pad, Script };

// What became of a queued move when the queue was applied.
enum class TransferOutcome : std::uint8_t
{
    None,     // no request of that walker was applied on the last tick
    Moved,    // the walker is in the target level
    Refused,  // nothing within reach of the arrival spot was clear: it stayed
    Dropped,  // dead, ignored, or no longer in the source level's object list
};

// A move to another level, queued by request_transfer and applied by the
// mission's tick after every level's turn. Levels are mission indexes.
struct TransferRequest
{
    std::uint32_t entity_id = 0;
    int source_level = 0;
    TransferKind kind = TransferKind::Script;
    int target_level = 0;
    std::int16_t x = 0;
    std::int16_t y = 0;
};

// One level of a stack (stack_of) and its tile offset: tile (x, y) of the
// level stack_of was asked about lies over or under tile (x + dx, y + dy) of
// this one.
struct StackPlane
{
    GameWorld* level = nullptr;
    int dx = 0;
    int dy = 0;
};

class Mission
{
public:
    explicit Mission(GameWorld& root) noexcept;
    ~Mission();
    Mission(const Mission&) = delete;
    Mission& operator=(const Mission&) = delete;
    Mission(Mission&&) = delete;
    Mission& operator=(Mission&&) = delete;

    // Adds `level` as the next level (index = the count so far). It is told
    // its root, given the root's entity services, the mission rule bits of
    // the root's type (keeping its own INTERIOR bit) and the session's
    // settings (hand_settings); the root's entity-id counter moves past every
    // id the level already uses. Refused (null, the level is destroyed) when
    // the mission already holds kMaxLevels levels, or when `level` is null,
    // the root of a mission or a level of one.
    GameWorld* add_level(std::unique_ptr<GameWorld> level);

    [[nodiscard]] int level_count() const noexcept;
    // Index 0 is the root. Null outside 0..level_count()-1.
    [[nodiscard]] GameWorld* level_at(int index) const noexcept;
    // -1 when `level` is not a level of this mission.
    [[nodiscard]] int index_of(const GameWorld& level) const noexcept;
    // A level sleeps until someone from the players' side stands in it; the
    // root is awake from the start.
    [[nodiscard]] bool awake(int index) const noexcept;

    // The moves queued this tick, in queue order.
    [[nodiscard]] const std::vector<TransferRequest>& transfers() const noexcept;
    // What became of this walker's move when the queue was last applied.
    [[nodiscard]] TransferOutcome last_outcome(std::uint32_t entity_id) const noexcept;

    // The mission's tick (docs/multi-level-design.md section 5), run by the
    // root's GameWorld::tick() while the root holds the mission's state.
    void tick(og::sim::SimEventLog& events);

private:
    friend bool request_transfer(walker& mover, GameWorld& target, std::int16_t x,
                                 std::int16_t y, TransferKind kind);
    friend bool move_now(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y);

    bool queue(const TransferRequest& request);
    void apply_transfers();
    TransferOutcome apply(const TransferRequest& request);
    static void carry(GameWorld& source, GameWorld& target, walker& w);
    void move(GameWorld& source, GameWorld& target, walker& mover, std::int16_t x,
              std::int16_t y);
    void seed_streams();
    void wake_levels();
    [[nodiscard]] short census() const;

    GameWorld& root_;
    std::vector<std::unique_ptr<GameWorld>> members_;
    std::uint32_t awake_ = 1;  // bit i: level i is awake
    std::vector<TransferRequest> transfers_;
    std::vector<std::pair<std::uint32_t, TransferOutcome>> outcomes_;
};

// Gives `world` a mission (an empty one the first time) and returns it.
// `world` must not be a level of another world's mission.
Mission& make_root(GameWorld& world);

// The entry level's world of the mission `world` is in (itself when lone).
[[nodiscard]] GameWorld& root_of(GameWorld& world) noexcept;
[[nodiscard]] int level_count(const GameWorld& world) noexcept;
[[nodiscard]] GameWorld* level_at(GameWorld& world, int index) noexcept;
[[nodiscard]] int index_of(const GameWorld& world) noexcept;
// The level of `world`'s mission whose number is level_id, or null.
[[nodiscard]] GameWorld* level_by_id(GameWorld& world, int level_id) noexcept;
[[nodiscard]] bool is_awake(const GameWorld& world) noexcept;
// GameWorld::find_by_id and GameWorld::tracks over every level of the mission.
[[nodiscard]] walker* find_by_id(GameWorld& world, std::uint32_t entity_id);
[[nodiscard]] bool tracks(GameWorld& world, const walker* candidate) noexcept;
// The level whose lists hold `w`, or null.
[[nodiscard]] GameWorld* level_of(const walker& w) noexcept;

// The stack: the levels a level's stack links name inside its mission (null
// when there is no link or the named level is not in the mission), and the
// whole chain bottom to top with each level's tile offset relative to `world`.
[[nodiscard]] GameWorld* level_below(GameWorld& world) noexcept;
[[nodiscard]] GameWorld* level_above(GameWorld& world) noexcept;
[[nodiscard]] bool has_stack_link(const GameWorld& world) noexcept;
[[nodiscard]] std::vector<StackPlane> stack_of(GameWorld& world);

// Hands every field of the mission's state (design 4.2), the settings
// included, from the level that holds it to `to`: containers are moved, the
// rest copied. `from` and `to` are two different levels of one mission.
void hand_over(GameWorld& from, GameWorld& to);
// Copies the settings the sim only reads from the root to a member, so a
// member that is not being run (drawing reads it) shows the session's values.
void hand_settings(const GameWorld& root, GameWorld& member);

// Runs fn on every level of `world`'s mission, in index order, each under its
// MissionLevelScope; on a world with no mission, on the world itself.
void for_each_level(GameWorld& world, const std::function<void(GameWorld&)>& fn);

// Queues a move of `mover` to (x, y) of `target`, applied after every level's
// turn this tick (design 6.2). One request per walker per tick: the first
// wins. False (nothing queued) for a walker that is in no level of the
// target's mission or already in `target`, and for a second request.
bool request_transfer(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y,
                      TransferKind kind);
// Moves `mover` to (x, y) of `target` at once, with no landing search, for a
// caller outside every walk over a level's lists. False, and nothing moves,
// when `mover` is not in the object list of another level of the mission.
bool move_now(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y);

// Makes `level` "the world" for running code (design 4.4): on entry the
// mission's state is handed from the level that holds it to `level`,
// current_game->world points at `level` and the event log is stamped with
// its index; on exit all three go back. The holder is current_game->world
// when that is a level of the same mission, else the mission's root (which
// holds the state outside a level's turn). Entering the level that is
// already current does nothing. Never installs a second GameplayContext.
class MissionLevelScope
{
public:
    explicit MissionLevelScope(GameWorld& level);
    ~MissionLevelScope();
    MissionLevelScope(const MissionLevelScope&) = delete;
    MissionLevelScope& operator=(const MissionLevelScope&) = delete;
    MissionLevelScope(MissionLevelScope&&) = delete;
    MissionLevelScope& operator=(MissionLevelScope&&) = delete;

private:
    GameWorld* entered_ = nullptr;   // null: the scope does nothing
    GameWorld* holder_ = nullptr;    // the level that held the state
    GameWorld* previous_ = nullptr;  // current_game->world before
    og::sim::SimEventLog* log_ = nullptr;
    std::uint8_t previous_stamp_ = 0;
};

}  // namespace og::mission
