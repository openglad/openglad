-- westlands.fire — sieges: a mission whose foes come to the company wakes their levels on its first tick (docs/multi-level-design.md section 9).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- A level of a mission sleeps until someone of the company stands in it,
-- and its foes do nothing until then. That is right for a level the company
-- goes down or up into; it is wrong for a siege, where the foes come to the
-- company, and for a level whose generators press the company from the
-- start. Such a mission's entry level wakes those levels on its own
-- on_load, so they act from the first tick; their foes come to the company
-- through the levels that are awake. The missions and their levels, and
-- when each one's foes reach the company, are lib/sieges.lua's table. These
-- hooks read no campaign var and draw no randomness: they run on every
-- save, decisions or none.
--
-- Under the Mountain (6) and The Frozen Wall (7) register here. The
-- Wizard's Vale (14) and The Tower of the Moon (22) are provision levels
-- too, and a level holds one on_load, so scripts/consequences.lua
-- registers theirs: it wakes the same levels, then drops the provisions.

local sieges = og.use("sieges")

local UNDER_THE_MOUNTAIN = 6
local FROZEN_WALL = 7

og.register_level_hooks(UNDER_THE_MOUNTAIN, { on_load = sieges.wake })
og.register_level_hooks(FROZEN_WALL, { on_load = sieges.wake })
