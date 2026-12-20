/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// The planes a pane draws, bottom to top (docs/multi-level-design.md section
// 11). A plane is one level: its grid, decor plane, smoother and entity
// lists, and the tile offset at which it lies under or over the pane's own
// level.
//
// * A level of a mission's stack of more than one level gives the levels of
//   the stack (og::mission::stack_of), each with its offset.
// * Any other level (a lone level, a level with no stack link) is one plane,
//   which takes the single-level path of every drawing gate.

#include <cstdint>
#include <vector>

class GameWorld;

struct DrawPlane
{
    GameWorld* world = nullptr;  // whose grid, decor, smoother and lists
    // Tile (x, y) of the pane's own level lies over or under tile
    // (x + dx, y + dy) of this plane.
    int dx = 0;
    int dy = 0;
};

class DrawPlanes
{
public:
    explicit DrawPlanes(GameWorld& level);

    [[nodiscard]] int count() const noexcept;
    // Plane f, 0 the lowest; f is below count().
    [[nodiscard]] DrawPlane at(int f) const noexcept;
    // True when the planes are the levels of a mission's stack.
    [[nodiscard]] bool is_stack() const noexcept;
    // The pane's own plane: its level's place in the stack (0 for a level
    // that is one plane).
    [[nodiscard]] int own() const noexcept { return own_; }
    // The pane's own level, the one the planes were asked for.
    [[nodiscard]] GameWorld& level() const noexcept { return *level_; }

private:
    GameWorld* level_;
    std::vector<DrawPlane> stack_;  // empty for a level that is one plane
    int own_ = 0;
};
