-- westlands.fire — sieges: a mission whose foes come to the company wakes their levels on its first tick (docs/multi-level-design.md section 9).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- A level of a mission sleeps until someone of the company stands in it,
-- and its foes do nothing until then. That is right for a level the company
-- goes down or up into; it is wrong for a siege, where the foes come to the
-- company. Such a mission's entry level wakes the levels the attackers stand
-- in, on its own on_load, so they act from the first tick and climb to the
-- company. These hooks read no campaign var and draw no randomness: they run
-- on every save, decisions or none.
--
-- The Frozen Wall (7): "Hold the Wall through the night." The company stands
-- on the wall top (the entry level, 7) at the Watch posts; the Wild masses at
-- the wall's foot (level 1071) and climbs the end stairs through the
-- galleries (level 1072) to the top. A foe goes only through awake levels,
-- so the galleries wake with the foot (the Watch's archers there wake them
-- on the first tick in any case).

local FROZEN_WALL = 7
local WALL_FOOT = 1071
local GALLERIES = 1072

local function the_wild_climbs()
  og.wake_level(WALL_FOOT)
  og.wake_level(GALLERIES)
end

og.register_level_hooks(FROZEN_WALL, { on_load = the_wild_climbs })
