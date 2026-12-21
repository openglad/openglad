/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// Who goes where in a mission of several levels (docs/multi-level-design.md,
// sections 6.3, 7.2 and 7.3): the exits of each level, the way a walker with
// nobody to fight in its own level takes toward a level that holds someone,
// the followers and summoned creatures a leader or an owner left behind, and
// the exit pads that lead to another level of the mission.
//
// An exit of a level is a PIX_ZSTAIR_DOWN tile when a level lies below it, a
// PIX_ZSTAIR_UP tile when a level lies above it, or a live exit pad whose
// destination is a level of the mission. Air is never an exit. A route is
// counted in exits crossed.
//
// A world with no mission, or a mission of one level, takes none of this.

#include <bitset>
#include <cstdint>
#include <utility>
#include <vector>

class GameWorld;
class walker;

namespace og::mission {

// The way out of a walker's level: the exit its route starts with, chosen in
// the level it stands in (GameWorld::run_level_turn's hand-out). Server-only,
// never replicated. A walker holds at most one (walker::way).
struct Way
{
    // The level the way was chosen in; null for no way. Compared, never read.
    const GameWorld* level = nullptr;
    // The exit's tile: the stair tile, or the tile under the pad's centre.
    std::int16_t tile_x = 0;
    std::int16_t tile_y = 0;
    // The pad's entity id; 0 for a stair.
    std::uint32_t pad_id = 0;
    // The mission index of the level the exit leads to.
    int next_level = -1;
};

// A level's arrival spot: the box of the first team-0 start marker its file
// placed, as it stood when the mission was loaded (note_arrival_spots).
struct ArrivalSpot
{
    std::int16_t x = 0;
    std::int16_t y = 0;
    std::int16_t w = 0;
    std::int16_t h = 0;
};

// True when `a` and `b` stand in two different levels of one mission.
[[nodiscard]] bool in_other_level(const walker& a, const walker& b) noexcept;

// The players' side of a mission (design 7.1) is every side a player plays:
// the colours of the player's team (the root's my_team) and of every live
// walker a seat drives, in any level of `world`'s mission. A seat's walker
// under a charm (og::sim::charmed_onto_team) names no colour while the charm
// runs.
[[nodiscard]] std::bitset<256> players_colours(GameWorld& world);
// Does `w` fight for the players' side: is it friendly
// (walker::is_friendly_to_team) to one of `colours` (players_colours)? Bots of
// a seat's colour count. A level wakes for such a walker, and such a walker
// heads for a level with foes asleep or awake.
[[nodiscard]] bool on_players_side(const walker& w, const std::bitset<256>& colours);

// The census and the exits of every level of one mission, made on the first
// question of a tick and kept for the rest of it (a level's stair tiles are
// read again only when its terrain changed). Each Mission holds one.
class Routes
{
public:
    // The tile of an exit.
    struct Tile
    {
        std::int16_t x = 0;
        std::int16_t y = 0;
    };
    // A live exit pad that leads to another level of the mission.
    struct PadExit
    {
        std::uint32_t id = 0;
        Tile tile;
        int level = -1;
    };
    // What one level holds.
    struct Level
    {
        // The colours (walker::fights_for_team) of its live Livings and
        // Generators that are neither dormant nor hidden.
        std::bitset<256> colours;
        bool stairs_read = false;
        std::uint64_t terrain = 0;
        std::vector<Tile> down;  // PIX_ZSTAIR_DOWN tiles, row-major
        std::vector<Tile> up;    // PIX_ZSTAIR_UP tiles, row-major
        int below = -1;          // the level the down stairs lead to; -1 for none
        int above = -1;          // the level the up stairs lead to; -1 for none
        std::vector<PadExit> pads;  // in effects-list order
    };

    // Makes the census and the exits of `root`'s mission for this tick, unless
    // they were made already.
    void refresh(GameWorld& root);
    [[nodiscard]] const Level& level(int index) const;
    // Does level `index` hold a walker `w` would fight (GameWorld::foe_body:
    // a live Living or Generator, neither dormant nor hidden; not of the
    // colour `w` fights for)?
    [[nodiscard]] bool holds_foe_of(int index, const walker& w) const;
    // The colours of the players' side (players_colours) when the census
    // was made.
    [[nodiscard]] const std::bitset<256>& players() const noexcept { return players_; }

private:
    bool made_ = false;
    std::uint32_t tick_ = 0;
    std::vector<Level> levels_;
    std::bitset<256> players_;
};

// The routes from `from`, counted in exits crossed: the distance to each
// level (-1 where no route reaches) and, for each level reached, the exit of
// `from` its shortest route starts with, as an index into the exits of `from`
// in their order (below, above, then its pads in effects-list order). With
// awake_only, a route crosses awake levels only.
struct RouteMap
{
    std::vector<int> distance;
    std::vector<int> first_exit;
};
[[nodiscard]] RouteMap routes_from(GameWorld& root, const Routes& routes, int from,
                                   bool awake_only);

// A walker that remembers a leader (or an owner) in another level takes it up
// again when they stand in the same level, and forgets it when it is dead or
// gone from the mission. Asked in the move that brings the two into one level
// (Mission::move), so the taking up happens there, and of every walker before
// the hand-out, where a dead or gone one is forgotten.
void follow_memory(GameWorld& level, walker& w);
// The owner half of follow_memory: `w`, which remembers an owner, takes him up
// when he stands in `level`, and forgets him when he is dead or gone.
void take_up_owner(GameWorld& level, walker& w);
// After the hand-out left `w` with no foe: chooses its way (walker::set_way)
// or drops it. `memory` is the walker's closest-ever distance
// (statistics::last_distance) as it stood before the hand-out's foe search
// reset it: a walker given again the way it walks (the same tile of the same
// level) keeps it, so that its walk to the exit can follow a wall round.
void choose_way(GameWorld& level, walker& w, std::uint32_t memory);
// The leader a walker on Follow (Summon Defense, living::do_action) takes: the
// nearest seat's walker of its own level (GameWorld::find_nearest_player);
// with none there, in a mission of several levels, the live one of the
// nearest level a route reaches (fewest exits, the lower index on a tie), so
// that walker::set_leader remembers it and the follower goes after it. Null
// when there is none.
[[nodiscard]] walker* nearest_player(GameWorld& level, walker& w);

// Exit pads (packs/core/lib/treasure_navigation.lua, exit_on_eat).
// Does `pad`, an exit pad of `level`, lead to another level of `level`'s
// mission, a mission of several levels?
[[nodiscard]] bool door_leads_in(GameWorld& level, const walker& pad);
// Does `w`'s way name `pad`?
[[nodiscard]] bool way_leads_through(const walker& w, const walker& pad);
// Notes the arrival spot of every level of `root`'s mission: the box of the
// first team-0 start marker (FAMILY_RESERVED_TEAM) in its object list; a
// level with none has no arrival spot. The mission loader calls it once, when
// every level's file is in and before the team is placed on the markers. A
// lone world has no mission and notes nothing.
void note_arrival_spots(GameWorld& root);
// Where `mover` lands when it comes from `source` through an exit pad into
// `target`: on the first live pad of `target` that leads back to `source`;
// else on the arrival spot noted for `target`; else at the level's centre.
// The move's landing search then takes the nearest clear cell.
[[nodiscard]] std::pair<std::int16_t, std::int16_t>
pad_arrival(GameWorld& source, GameWorld& target, const walker& mover);
// Queues `mover`'s move through `pad` (TransferKind::Pad). False, and nothing
// is queued, when the pad does not lead to another level of the mission or the
// move is refused (request_transfer).
bool pass_door(GameWorld& level, const walker& pad, walker& mover);
// After a move through a pad: the walker is latched to the pad it stands on,
// if any, so it does not go straight back.
void latch_arrival(GameWorld& level, walker& w);

}  // namespace og::mission
