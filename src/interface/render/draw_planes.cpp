/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <openglad/interface/render/draw_planes.h>

#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>

DrawPlanes::DrawPlanes(GameWorld& level)
    : level_(&level)
{
    const std::vector<og::mission::StackPlane> stack = og::mission::stack_of(level);
    // A stack of one is one plane.
    if (stack.size() <= 1)
        return;
    stack_.reserve(stack.size());
    for (const og::mission::StackPlane& plane : stack)
    {
        if (plane.level == &level)
            own_ = static_cast<int>(stack_.size());
        stack_.push_back(DrawPlane{plane.level, plane.dx, plane.dy});
    }
}

int DrawPlanes::count() const noexcept
{
    return stack_.empty() ? 1 : static_cast<int>(stack_.size());
}

DrawPlane DrawPlanes::at(int f) const noexcept
{
    if (stack_.empty())
        return DrawPlane{level_, 0, 0};
    return stack_[static_cast<std::size_t>(f)];
}

bool DrawPlanes::is_stack() const noexcept
{
    return !stack_.empty();
}
