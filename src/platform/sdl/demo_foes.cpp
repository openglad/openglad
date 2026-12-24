/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The foes openglad_demo reads out of a loaded mission (demo_foes.h).

#include <openglad/platform/demo_foes.h>

#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <tuple>

namespace og::demo {
namespace {

bool is_foe(const walker& w)
{
    return !w.dead() && w.order() == Order::Living && w.team_num() != 0;
}

} // namespace

std::vector<int> foe_levels(const GameWorld& world)
{
    std::vector<int> levels;
    og::mission::for_each_object(world, [&levels](walker& w) {
        if (is_foe(w))
            levels.push_back(static_cast<int>(w.stats()->level()));
    });
    return levels;
}

walker* boss(const GameWorld& world)
{
    walker* best = nullptr;
    std::tuple<bool, bool, int> best_rank{};
    for (const GameWorld* level : og::mission::levels(world))
    {
        const bool awake = og::mission::is_awake(*level);
        for (const auto& uptr : level->oblist)
        {
            walker* const w = uptr.get();
            if (w == nullptr || !is_foe(*w))
                continue;
            const std::tuple<bool, bool, int> rank{
                awake, w->stats()->query_bit_flags(BIT_NAMED) != 0,
                static_cast<int>(w->stats()->level())};
            if (best == nullptr || rank > best_rank)
            {
                best = w;
                best_rank = rank;
            }
        }
    }
    return best;
}

} // namespace og::demo
