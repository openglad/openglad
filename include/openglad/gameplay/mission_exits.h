/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// Exit tiles (docs/multi-level-design.md, section 6.1): the terrain tiles that
// move whoever stands on them along a stack link of their level, to the level
// above or below. Stairs carry everyone, flyers too; air drops whoever cannot
// fly onto the level below, and is a pit when there is none.
//
// The table is read only in a level that has a stack link; in any other level
// these tiles are plain ground. The check is walker::take_exit_tile, run in
// every turn of a living (living::act_round); it queues the move with
// request_transfer, and finish_exit (walker::finish_exit_move) finishes it once
// the mission has applied the moves of the tick.

#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/mission.h>

#include <array>
#include <cstdint>

class GameWorld;

namespace og::mission {

// The stack link an exit tile follows.
enum class ExitLink : std::uint8_t { Below, Above };

// One kind of exit tile. A new kind of exit tile is one more row of kExitTiles.
struct ExitTile
{
    int tile = 0;                  // the terrain tile (PIX_*)
    ExitLink link = ExitLink::Below;
    bool carries_flyers = false;   // a flyer is carried too; otherwise it hovers
    TransferKind kind = TransferKind::Stair;  // the landing search and what follows the move
    int cooldown = 0;              // ticks before the walker's next exit tile, once queued
};

// The cooldown after a move that was refused (nothing clear where it lands).
inline constexpr int kRefusedExitCooldown = 6;

inline constexpr std::array<ExitTile, 3> kExitTiles{{
    {PIX_ZSTAIR_UP, ExitLink::Above, true, TransferKind::Stair, 6},
    {PIX_ZSTAIR_DOWN, ExitLink::Below, true, TransferKind::Stair, 6},
    {PIX_AIR, ExitLink::Below, false, TransferKind::Fall, 2},
}};

// The row of kExitTiles for a terrain tile, or null when the tile is no exit.
[[nodiscard]] const ExitTile* exit_tile(int tile) noexcept;

// The row for the tile at grid cell (cx, cy) of `level`, or null (off the map
// the terrain reads as grass). It does not ask whether the level has a stack
// link: walker::take_exit_tile asks that first.
[[nodiscard]] const ExitTile* exit_at(GameWorld& level, std::int32_t cx, std::int32_t cy);

// True for an exit that drops whoever stands on it (air): a fall goes on while
// the walker's footing is one, and settles on anything else.
[[nodiscard]] bool falls(const ExitTile* exit) noexcept;

// Where an exit of `level` leads: the level its link names inside the mission
// (null when there is none) and the link's tile offset.
struct ExitTarget
{
    GameWorld* level = nullptr;
    int dx = 0;
    int dy = 0;
};
[[nodiscard]] ExitTarget exit_target(GameWorld& level, const ExitTile& exit) noexcept;

// Finishes an exit tile's move after the mission applied it (design 6.2):
// called by the mission for every request it applied, with its outcome. A
// stair's arrival latches, a fall counts its level and lands, a refused move
// waits; a move of another kind, and a dropped one, are left as they are.
void finish_exit(GameWorld& root, const TransferRequest& request, TransferOutcome outcome);

}  // namespace og::mission
