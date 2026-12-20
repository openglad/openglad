-- westlands.fire lib: sieges — the levels a mission wakes on its first tick, because their foes come to the company (docs/multi-level-design.md section 9).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- A level of a mission sleeps until someone of the company stands in it,
-- and nothing in it acts until then: no foe moves, no generator musters.
-- That is right for a level the company goes down or up into; it is wrong
-- for a level whose foes the mission sends at the company, by a siege or
-- by generators that pace it. Such a mission's entry level wakes those
-- levels on its own on_load (scripts/sieges.lua, and scripts/
-- consequences.lua where the mission's on_load also drops provisions: a
-- level holds one on_load). og.wake_level wakes a level as a hero's
-- arrival does, and it stays awake until the mission ends. Nothing here
-- reads a campaign var or draws randomness: the wakes run on every save.
--
-- Each row is a mission's own number and the levels it wakes, numbered
-- 1000 + 10 * mission + k, k counting its interior levels from the bottom
-- of the stack up. A row lists the levels that hold the attackers or the
-- pacing generators, and a level between them and the company only where
-- the mission needs its foes to pass through it from the first tick (7's
-- galleries).
local M = {}

M.WAKES = {
  -- Under the Mountain (6): the deep den under the vault (level 1061)
  -- sends its skeletons up the stairs for as long as it stands; the den
  -- paces the descent. The gallery between (1062) wakes when the company
  -- comes down into it: until then the den's skeletons gather in the vault,
  -- and from then on they climb through it. Woken here too, the gallery's
  -- own watch would climb to the hall from the first tick, and the mission
  -- measured farther from the one map than with the den alone (the README,
  -- Sieges).
  [6] = { 1061 },
  -- The Frozen Wall (7): "Hold the Wall through the night." The Wild
  -- masses at the wall's foot (1071) and climbs the end stairs through the
  -- galleries (1072) to the company on the top. A foe goes only through
  -- awake levels, so the galleries wake with the foot.
  [7] = { 1071, 1072 },
  -- The Wizard's Vale (14): the tower musters on its first and second
  -- storeys (1141 and 1142) while the company breaks the ring below, and
  -- the answer thickens. The observatory above (1143) waits for the climb.
  [14] = { 1141, 1142 },
  -- The Tower of the Moon (22): "The pale tower never sleeps." Its two
  -- alarms, on the first and second storeys (1221 and 1222), thicken the
  -- answer behind a slow squad. The moon-court on top (1223) waits for the
  -- climb.
  [22] = { 1221, 1222 },
}

-- Wakes every level the mission numbered `mission` lists above.
function M.wake(mission)
  local levels = M.WAKES[mission]
  for i = 1, #levels do
    og.wake_level(levels[i])
  end
end

return M
