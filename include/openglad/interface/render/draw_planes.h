/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// The planes a pane draws, bottom to top (docs/multi-level-design.md section
// 11). A plane is one grid, one decor plane, one smoother and one set of
// entity lists, and the tile offset at which it lies under or over the
// pane's own level.
//
// * A world with stacked floors gives one plane per floor, all at offset 0:
//   the picture the floor loop has always drawn.
// * A level of a mission's stack of more than one level gives the levels of
//   the stack (og::mission::stack_of), each on its one floor, with its
//   offset.
// * Any other level (a lone level, a level with no stack link) is a world of
//   one floor: one plane, which takes the single-level path of every drawing
//   gate.

#include <cstdint>
#include <vector>

class GameWorld;
class walker;

struct DrawPlane
{
    GameWorld* world = nullptr;  // whose grid, decor, smoother and lists
    int floor = 0;               // the stacked floor of `world`; 0 in a stack
    // Tile (x, y) of the pane's own level lies over or under tile
    // (x + dx, y + dy) of this plane.
    int dx = 0;
    int dy = 0;
};

class DrawPlanes
{
public:
    // whole_stack false keeps to the level's own floors: a camera fixed on a
    // floor (viewscreen::editor_floor_override_).
    explicit DrawPlanes(GameWorld& level, bool whole_stack = true);

    [[nodiscard]] int count() const noexcept;
    // Plane f, 0 the lowest. On a world's own floors any f names floor f of
    // that world (its per-floor lookups fall back to floor 0 outside its
    // floors, as they always have); in a stack f is below count().
    [[nodiscard]] DrawPlane at(int f) const noexcept;
    // True when the planes are the levels of a mission's stack: the pane's
    // own plane is then own(). On a world's own floors the pane's plane is
    // its character's floor.
    [[nodiscard]] bool is_stack() const noexcept;
    [[nodiscard]] int own() const noexcept { return own_; }
    // The pane's own level, the one the planes were asked for.
    [[nodiscard]] GameWorld& level() const noexcept { return *level_; }

private:
    struct Level
    {
        GameWorld* world;
        int dx;
        int dy;
    };
    GameWorld* level_;
    std::vector<Level> stack_;  // empty on a world's own floors
    int own_ = 0;
};

// Is `w` drawn on plane p? Every entity of a world with one floor is; on a
// world with stacked floors, the entities on p's floor.
[[nodiscard]] bool on_plane(const walker& w, const DrawPlane& p) noexcept;
