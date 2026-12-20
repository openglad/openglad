-- westlands.fire lib: spawns — the fixed spawn tiles every decision consequence lands on (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- Pure data for scripts/consequences.lua (og.use("spawns")). Every tile is
-- fixed pack data — no og.rand, no runtime probing — chosen against the
-- shipped grids and validated by test_westlands_fire.cpp (footing at the
-- spawn footprint) and by westlands_mapgen's self_check_fire_script.
-- Coordinates are TILES (og.C.GRID_SIZE pixels each); livings stand 2x2
-- tiles, treasures 1x1. Every row names the level of the mission it lands
-- in (level_id, og.in_level): the mission's own number for its entry level,
-- 1000 + 10 * mission + k for its k-th interior level.
local M = {}

-- Level 15, The Deeping Wall: the Watch's wages come home as swords.
-- Inside the wall, flanking the processional way at the gate's back —
-- clear of the courtyard start markers, the keep, and the treehouse
-- muster at (35,9). { level_id, tile_x, tile_y, level, name }.
M.WATCH = {
  { level_id = 15, x = 39, y = 9, level = 6, name = "Wall-Warden" },
  { level_id = 15, x = 34, y = 11, level = 5, name = "Watchman" },
  { level_id = 15, x = 43, y = 11, level = 5, name = "Watchman" },
}

-- Level 11, The Great River: the counted hoard's debt keeps pace on the
-- water — two ghosts over the river off the far (east) bank, clear of the
-- fords, the isles and the treasure shoals. Ghosts fly; the risen Riders
-- set the placed-on-water precedent.
M.WRAITHS = {
  { level_id = 11, x = 40, y = 20 },
  { level_id = 11, x = 40, y = 28 },
}
M.WRAITH_LEVEL = 6
M.WRAITH_NAME = "Gold-Wraith"

-- The pack-train's drop tiles, one cluster per hard-road mission, in its
-- entry level beside the lead start marker there (the first team-0 marker,
-- where the company's lead stands): slots 1-3 take one drumstick per
-- provision tier, slot 4 the tier-2 magic potion. The Deeping Wall's lies
-- in the courtyard, north-west of the lead's marker at (36,16).
M.PROVISIONS = {
  [13] = { level_id = 13, tiles = { { 76, 23 }, { 77, 23 }, { 76, 26 }, { 77, 26 } } },
  [14] = { level_id = 14, tiles = { { 29, 44 }, { 30, 44 }, { 29, 45 }, { 30, 45 } } },
  [15] = { level_id = 15, tiles = { { 35, 14 }, { 36, 14 }, { 35, 15 }, { 36, 15 } } },
  [16] = { level_id = 16, tiles = { { 46, 24 }, { 47, 24 }, { 46, 25 }, { 47, 25 } } },
  [17] = { level_id = 17, tiles = { { 43, 22 }, { 43, 23 }, { 43, 26 }, { 43, 27 } } },
  [19] = { level_id = 19, tiles = { { 12, 7 }, { 13, 7 }, { 12, 8 }, { 13, 8 } } },
  [20] = { level_id = 20, tiles = { { 16, 24 }, { 17, 24 }, { 16, 25 }, { 17, 25 } } },
  [21] = { level_id = 21, tiles = { { 11, 20 }, { 12, 20 }, { 11, 21 }, { 12, 21 } } },
  [22] = { level_id = 22, tiles = { { 27, 44 }, { 28, 44 }, { 31, 44 }, { 32, 44 } } },
  [23] = { level_id = 23, tiles = { { 4, 23 }, { 5, 23 }, { 4, 24 }, { 5, 24 } } },
}

-- Level 26, The Grey Ships: the quay tile where The Pilgrim waits, on the
-- pier pavement between the gangplank torches and the strand.
M.PILGRIM = { level_id = 26, x = 10, y = 17 }
M.PILGRIM_LEVEL = 10
M.PILGRIM_NAME = "The Pilgrim"

return M
