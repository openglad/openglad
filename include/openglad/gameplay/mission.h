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

#include <openglad/gameplay/mission_routes.h>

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
    Dropped,  // dead, ignored, hidden, or no longer in the source level's object list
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
    // its root and given the root's entity services, context bindings and
    // settings (hand_settings, which also stamps the mission rule bits of
    // the root's type and keeps the level's own INTERIOR bit).
    //
    // A level joins a mission empty, and its content is loaded after: from
    // then on every entity made in it draws its id from the root's counter,
    // so ids stay unique across the mission. A load clears the world it loads
    // into (type and settings included), so call hand_settings again once
    // the level's file is in.
    //
    // Refused (null, the level is destroyed) when the mission already holds
    // kMaxLevels levels, or when `level` is null, the root of a mission, a
    // level of one, or already holds an entity (in any of its lists).
    GameWorld* add_level(std::unique_ptr<GameWorld> level);
    // Takes `level` out of the mission and hands it back, a lone world with
    // its content (the level editor's Ctrl+PageDown destroys it, and its
    // objects with it). The levels after it move down one index, keeping
    // their awake flags and arrival spots; the moves queued are dropped and
    // the census and exits are made afresh. Its neighbours' stack links are
    // the caller's to change. Refused (null, nothing changes) for the root
    // and for a world that is no level of this mission. Called outside
    // every level's scope (asserted).
    std::unique_ptr<GameWorld> remove_level(GameWorld& level);

    [[nodiscard]] int level_count() const noexcept;
    // Index 0 is the root. Null outside 0..level_count()-1.
    [[nodiscard]] GameWorld* level_at(int index) const noexcept;
    // -1 when `level` is not a level of this mission.
    [[nodiscard]] int index_of(const GameWorld& level) const noexcept;
    // A level sleeps until someone from the players' side stands in it; the
    // root is awake from the start.
    [[nodiscard]] bool awake(int index) const noexcept;
    // Sets level `index`'s awake flag (1..level_count()-1): a mirror writes
    // what the server's snapshot says. The sim wakes levels itself.
    void set_awake(int index, bool awake) noexcept;

    // The moves queued this tick, in queue order.
    [[nodiscard]] const std::vector<TransferRequest>& transfers() const noexcept;
    // What became of this walker's move when the queue was last applied.
    [[nodiscard]] TransferOutcome last_outcome(std::uint32_t entity_id) const noexcept;

    // The census and the exits of the mission's levels (mission_routes.h).
    [[nodiscard]] Routes& routes() noexcept { return routes_; }
    // Is `ob` a live exit pad (GameWorld::live_exit_pad)?
    [[nodiscard]] static bool live_exit_pad(const walker& ob);
    // The arrival spot noted for level `index` (note_arrival_spots), or null
    // when none was.
    [[nodiscard]] const ArrivalSpot* arrival_spot(int index) const noexcept;
    // Replaces the noted spots, one per level index.
    void set_arrival_spots(std::vector<std::optional<ArrivalSpot>> spots);

    // The mission's tick (docs/multi-level-design.md section 5), run by the
    // root's GameWorld::tick() while the root holds the mission's state, that
    // is outside every MissionLevelScope of its levels. A tick from inside one
    // is a programming error (asserted; a release build does nothing).
    void tick(og::sim::SimEventLog& events);

private:
    friend class MissionLevelScope;
    friend std::unique_ptr<GameWorld> assemble_stack(
        std::vector<std::unique_ptr<GameWorld>> storeys, int entry_number,
        const std::function<int(int)>& interior_number);
    friend bool request_transfer(walker& mover, GameWorld& target, std::int16_t x,
                                 std::int16_t y, TransferKind kind);
    friend bool move_now(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y);
    friend bool move_exactly(walker& w, GameWorld& target, std::int16_t x, std::int16_t y);
    friend void carry_mission(GameWorld& from, GameWorld& to);
    friend void rebind_levels(GameWorld& root);
    friend void share_settings(GameWorld& world);
    friend void request_wake(GameWorld& level) noexcept;

    // Makes `member` a level of this mission: its root, the root's entity
    // services, context bindings and settings.
    void bind_member(GameWorld& member);
    // add_level for a level that already holds its content (assemble_stack):
    // every entity of it takes a new id from the root's counter, in the order
    // of its lists (objects, effects, weapons, the dead).
    void adopt_level(std::unique_ptr<GameWorld> level);
    static void rehome(GameWorld& from, GameWorld& to);
    bool queue(const TransferRequest& request);
    // Applies the queued moves in order; each one that lands pushes a
    // LevelMove event into `events` (og::sim::EventKind::LevelMove).
    void apply_transfers(og::sim::SimEventLog& events);
    TransferOutcome apply(const TransferRequest& request, og::sim::SimEventLog& events);
    static void carry(GameWorld& source, GameWorld& target, walker& w);
    // A thing `owner` owns that answered "take me" when he left `source`
    // (design 6.4): carried to `target`, centred on him, his again.
    static void take_along(GameWorld& source, GameWorld& target, walker& thing, walker& owner);
    static void move_alone(GameWorld& source, GameWorld& target, walker& w, std::int16_t x,
                           std::int16_t y);
    void move(GameWorld& source, GameWorld& target, walker& mover, std::int16_t x,
              std::int16_t y);
    void seed_streams();
    void wake_levels();
    [[nodiscard]] short census() const;

    // The entry level's world. A carry (carry_mission) hands the whole object
    // to another world and sets this, holder_ and the routes again; every
    // other field goes with the object as it is.
    GameWorld* root_;
    // The level that holds the mission's state (design 4.2): the root outside
    // every MissionLevelScope, the level a scope entered inside one.
    GameWorld* holder_;
    std::vector<std::unique_ptr<GameWorld>> members_;
    std::uint32_t awake_ = 1;  // bit i: level i is awake
    // Bit i: a script asked level i to wake (request_wake); wake_levels wakes
    // it with the levels a friend stands in and clears the bits.
    std::uint32_t wake_requests_ = 0;
    std::vector<TransferRequest> transfers_;
    std::vector<std::pair<std::uint32_t, TransferOutcome>> outcomes_;
    Routes routes_;
    std::vector<std::optional<ArrivalSpot>> arrival_spots_;  // by level index
};

// Gives `world` a mission (an empty one the first time) and returns it.
// `world` must not be a level of another world's mission.
Mission& make_root(GameWorld& world);

// --- A stack made into a mission (docs/multi-level-design.md 3.4 and 13) ----

// Which storey of a stack, given bottom (0) to top, is its entry level: the
// one that holds the most team-0 start markers, the lowest such storey on a
// tie, storey 0 when none holds any.
[[nodiscard]] int entry_storey(const std::vector<std::unique_ptr<GameWorld>>& storeys);

// Makes a mission of a stack of levels, given bottom to top (at
// least one). The entry storey (entry_storey) becomes the root and takes the
// number entry_number; every other storey takes interior_number(k), k = 1, 2,
// ... in storey order with the entry left out, and is marked INTERIOR (the
// entry's mark is cleared). Each storey is linked to its neighbours with
// offset 0. The other levels join the root's mission in the order the
// mission loader finds them from the entry (a level's below link, its above
// link, then its exit pads in effects-list order), take the mission rule
// bits of the root's type, and give every entity a new id from the root's
// counter. A stack of one storey comes back a lone world with its number.
// The storeys' walkers hold no link to one another (a foe, a leader, an
// owner): as a generator places them, or as a level file is read.
[[nodiscard]] std::unique_ptr<GameWorld> assemble_stack(
    std::vector<std::unique_ptr<GameWorld>> storeys, int entry_number,
    const std::function<int(int)>& interior_number);

// The entry level's world of the mission `world` is in (itself when lone).
[[nodiscard]] GameWorld& root_of(GameWorld& world) noexcept;
[[nodiscard]] int level_count(const GameWorld& world) noexcept;
[[nodiscard]] GameWorld* level_at(GameWorld& world, int index) noexcept;
[[nodiscard]] int index_of(const GameWorld& world) noexcept;
// The level of `world`'s mission whose number is level_id, or null.
[[nodiscard]] GameWorld* level_by_id(GameWorld& world, int level_id) noexcept;
[[nodiscard]] bool is_awake(const GameWorld& world) noexcept;
// The head-count that throttles spawning (a generator's roll and its stop at
// MAXOBS, og.living_count for scripts): the livings of every level of the
// mission `world` is in, asleep or awake (GameWorld::living_count summed). A
// lone world's is its own living_count.
[[nodiscard]] int living_total(const GameWorld& world) noexcept;
// Asks `level` to wake, for a script (og.wake_level): it wakes where a hero's
// arrival wakes a level, at the end of the mission's next tick (the tick being
// run, when one is), and takes its first turn on the tick after. A level that
// is awake, and a lone world, stay as they are.
void request_wake(GameWorld& level) noexcept;
// GameWorld::find_by_id and GameWorld::tracks over every level of the mission.
// find_by_id asks a lone world's own find_by_id. In a mission of several
// levels it asks every level's index first (GameWorld::find_in_index: a level
// that does not hold the id rebuilds nothing), and only when none answers
// every level's self-healing find_by_id.
[[nodiscard]] walker* find_by_id(GameWorld& world, std::uint32_t entity_id);
[[nodiscard]] bool tracks(GameWorld& world, const walker* candidate) noexcept;
// The level whose lists hold `w`, or null.
[[nodiscard]] GameWorld* level_of(const walker& w) noexcept;
// The level a body's work runs in (a seat's input, the spectator's cycle, a
// respawn): in a mission of several levels, the level whose lists hold `w`;
// else `world` itself (a lone world, no walker, or a walker in no level).
[[nodiscard]] GameWorld& level_holding(GameWorld& world, const walker* w) noexcept;

// The stack: the levels a level's stack links name inside its mission (null
// when there is no link or the named level is not in the mission), and the
// whole chain bottom to top with each level's tile offset relative to `world`.
[[nodiscard]] GameWorld* level_below(GameWorld& world) noexcept;
[[nodiscard]] GameWorld* level_above(GameWorld& world) noexcept;
[[nodiscard]] bool has_stack_link(const GameWorld& world) noexcept;
[[nodiscard]] std::vector<StackPlane> stack_of(GameWorld& world);

// Hands every field of the mission's state (design 4.2), the settings
// included, from the level that holds it to `to`: the settings are copied, so
// `from` keeps them too; of the state the sim writes, the containers are
// moved and the rest copied. `from` and `to` are two different levels of one
// mission.
void hand_over(GameWorld& from, GameWorld& to);
// Copies the settings the sim only reads from the root to a member, so a
// member that is not being run (drawing reads it) shows the session's values,
// and stamps the mission rule bits of the root's type on it (the member keeps
// its own INTERIOR bit). add_level calls it; call it again after loading a
// level's file into a member. (A snapshot's apply needs no call: it enters
// every level under its scope after the entry level took the snapshot's
// settings, and the scope hands them over.)
void hand_settings(const GameWorld& root, GameWorld& member);

// Carries the mission `from` owns to `to` (design 4.1), for the steps that
// carry a loaded world's content into another world (the level load's commit,
// LevelRuntimeData::attach_world, the staged-lobby adoption): `to`'s old
// mission is dropped and `from`'s Mission object becomes `to`'s, with all it
// holds (its levels, their awake flags, the wakes a script asked for, the
// queued moves and their outcomes, the arrival spots); its census and exits
// are made afresh for `to`. Every other level is told its new root and given
// `to`'s entity services, context bindings and settings; `from` is left a
// lone world. Call it after `to` has its services, bindings and settings.
// `from` with no mission leaves `to` with none. Neither world may be a level
// of another world's mission, and the mission is carried outside every
// level's scope (asserted).
void carry_mission(GameWorld& from, GameWorld& to);

// Hands the root's settings (hand_settings) to every other level of
// `world`'s mission, for a step that writes the session's settings into the
// root once the mission is loaded: the SDL sync from the save, the load's
// difficulty pass (scale_placed_walkers), the control policy, the host's
// settings written into an adopted staged world. A lone world has no other
// level. Call it outside every level's scope, while the
// root holds the mission's state.
void share_settings(GameWorld& world);

// The pass a load runs once over the walkers its levels placed, after the
// root holds the session's settings and difficulty and before the team is
// placed: every level of `world`'s mission is handed the settings
// (share_settings), then each of its placed walkers is scaled to its own
// level and the mission's difficulty (walker::set_difficulty), under the
// level's scope (a lone world without one).
void scale_placed_walkers(GameWorld& world);

// The mission loader's step once every level's file is in and before the team
// is placed (design 7.4): the spawn point of every walker in the object list
// of a level of `world`'s mission names that level, by its index, so that a
// foe that follows the crew into another level and dies there respawns at its
// post in its own level. A level file is read with the byte at 0 (the file
// does not know the level's place in the mission: an old file of several
// floors orders its levels only once its stack is assembled), which is the
// entry level's index, so only the other levels' walkers change. A lone world
// changes nothing.
void note_spawn_levels(GameWorld& world);

// Gives every other level of `root`'s mission the root's entity services,
// context bindings and settings again, as add_level and carry_mission do, for
// a step that changes the root's once its mission is built
// (LevelRuntimeData::set_sim_context). A lone world has no other level. Call
// it outside every level's scope, while the root holds the mission's state.
void rebind_levels(GameWorld& root);

// Runs fn on every level of `world`'s mission, in index order, each under its
// MissionLevelScope; on a world with no mission, on the world itself.
void for_each_level(GameWorld& world, const std::function<void(GameWorld&)>& fn);

// Every level of the mission `world` belongs to, in index order (a lone
// world alone). Opens no scope.
[[nodiscard]] std::vector<const GameWorld*> levels(const GameWorld& world);
// Every walker in the object list of every level of `world`'s mission (the
// world alone when it has none): levels in index order, each list in its
// order. Opens no scope: for scans that read, and for writes that do not need
// the walker's level to be "the world". fn may add to a level's list (a list
// keeps its order and the new walker is visited when its turn comes).
void for_each_object(const GameWorld& world, const std::function<void(walker&)>& fn);
// The first walker, in for_each_object's order, for which pred holds; null
// when none does.
[[nodiscard]] walker* find_object(const GameWorld& world,
                                  const std::function<bool(const walker&)>& pred);
// The walkers of the mission that carry a character (myguy), dead or alive,
// in for_each_object's order: the team the end of a mission folds into the
// save.
[[nodiscard]] std::vector<walker*> heroes(const GameWorld& world);
// `world` first, then every other level of its mission in index order: the
// first level for which find answers a walker gives the answer; null when no
// level does. Opens no scope. The search for a new character when a seat's
// dies looks in the seat's own level first this way (Switch Character walks
// the mission as a ring instead: sim_cycle_next_character_in_mission).
[[nodiscard]] walker* search_from(GameWorld& world,
                                  const std::function<walker*(GameWorld& level)>& find);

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
// Moves `w` itself, and nothing with it, to exactly (x, y) of `target`, at
// once: no landing search, no hidden rider carried, no removal logged. For a
// mirror, which puts every walker where the server's snapshot says (a rider
// whose own record names the new level is moved by its own call). Refused,
// as move_now is, for a walker that is not in the object list of another
// level of the target's mission.
bool move_exactly(walker& w, GameWorld& target, std::int16_t x, std::int16_t y);

// Makes `level` "the world" for running code (design 4.4): on entry the
// mission's state is handed from the level that holds it to `level`,
// current_game->world points at `level` and the event log is stamped with
// its index; on exit all three go back. The mission records which level
// holds its state (the root outside every scope); a world that is current
// when a scope opens and belongs to the same mission must be that level
// (asserted: a level made current without a scope does not hold the state).
// Entering the level that is already current does nothing. Never installs a
// second GameplayContext.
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
    Mission* mission_ = nullptr;     // null for a lone world
    GameWorld* entered_ = nullptr;   // null: the scope does nothing
    GameWorld* holder_ = nullptr;    // the level that held the state
    GameWorld* previous_ = nullptr;  // current_game->world before
    og::sim::SimEventLog* log_ = nullptr;
    std::uint8_t previous_stamp_ = 0;
};

// The MissionLevelScope of `level` when `level` belongs to a mission of more
// than one level; nothing at all for a lone world, which runs as it always
// has (no scope, whatever world is current). For code that runs the same in
// both: a seat's input, a respawn, a team's start.
class LevelScopeInMission
{
public:
    explicit LevelScopeInMission(GameWorld& level);

private:
    std::optional<MissionLevelScope> scope_;
};

}  // namespace og::mission
