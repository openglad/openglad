/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// The foes the attract and capture demo (openglad_demo) reads out of the
// mission it loaded: the crew it fields is sized and levelled from them, and
// its Boss camera follows one of them. A foe is a live Living of any team but
// 0, the crew's. Every level of the mission counts, as every floor of one map
// did before a mission had several levels.

#include <vector>

class GameWorld;
class walker;

namespace og::demo {

// The experience level of every foe in every level of the mission `world` is
// in, asleep or awake: levels in index order, each object list in its order.
// The demo fields one hero per foe, at the foe's level.
[[nodiscard]] std::vector<int> foe_levels(const GameWorld& world);

// The foe the Boss camera follows: a named one (a campaign names its boss)
// before an unnamed one, then the highest level, the first in level and list
// order on a tie. A foe in a level that sleeps stands frozen until someone of
// the players' side walks in, so it is taken only when no awake level holds a
// foe. Null when the mission holds none.
[[nodiscard]] walker* boss(const GameWorld& world);

} // namespace og::demo
