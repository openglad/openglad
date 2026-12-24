-- westlands.fire — decision consequences: watch allies (15), gold-wraiths (11), provision drops (13-17, 19-23), the softened knife (21), The Pilgrim (26) (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- Every consequence helper's FIRST statement is its var == 0 early return,
-- before any world read, spawn, or notification — with the campaign vars
-- unset (every fresh save, every calibration floor, every battle smoke,
-- every parity golden, every dedicated server) each helper returns having
-- made zero world calls and drawn zero randomness, so the shipped levels
-- stay byte-identical. This pack draws no randomness on ANY path: every
-- spawn tile is fixed data in lib/spawns.lua. (The on_load of 14 and 22
-- also wakes the levels of their sieges, lib/sieges.lua, on every save:
-- that is no decision's consequence, see the registration below.)
--
-- Spawned allies keep the walker default ACT_RANDOM (the allowed choice:
-- the map's allied hold-post rule binds ACT_GUARD posts; these three are
-- relief that marches, not a post that holds).

local C = og.C
local sieges = og.use("sieges")
local spawns = og.use("spawns")

local FAM_SOLDIER = og.family_id("living", "core:soldier")
local FAM_ARCHMAGE = og.family_id("living", "core:archmage")
local FAM_GHOST = og.family_id("living", "core:ghost")
local FAM_DRUMSTICK = og.family_id("treasure", "core:drumstick")
local FAM_MAGIC_POTION = og.family_id("treasure", "core:magic_potion")

-- One spawned living in the level being run, mirroring the mode packs'
-- bot recipe (level via s_set_level + set_difficulty).
local function make_living(family, team, level, name, x, y)
  local ally = og.add_ob("living", family)
  if ally == nil then
    return
  end
  ally:set_team_num(team)
  ally:set_real_team_num(team)
  ally:s_set_level(level)
  ally:set_difficulty(level)
  ally:s_set_name(name)
  ally:setxy(x * C.GRID_SIZE, y * C.GRID_SIZE)
end

-- One dropped treasure in the level being run (fx list, like every placed
-- bar and drumstick).
local function make_treasure(family, x, y)
  local item = og.add_fx_ob("treasure", family)
  if item == nil then
    return
  end
  item:set_team_num(0)
  item:set_real_team_num(0)
  item:setxy(x * C.GRID_SIZE, y * C.GRID_SIZE)
end

-- The two above, made in the level of the mission numbered level_id (a
-- sleeping interior level stays asleep). No handle comes back: a handle
-- belongs to the level it was made in.
local function spawn_living(level_id, family, team, level, name, x, y)
  og.in_level(level_id, make_living, family, team, level, name, x, y)
end

local function drop_treasure(level_id, family, x, y)
  og.in_level(level_id, make_treasure, family, x, y)
end

-- Level 15: the paid Watch sends three swords to the gate.
local function watch_allies()
  if og.campaign_var("watch_paid") == 0 then
    return
  end
  local posts = spawns.WATCH
  for i = 1, #posts do
    local post = posts[i]
    spawn_living(post.level_id, FAM_SOLDIER, 0, post.level, post.name,
                 post.x, post.y)
  end
  og.emit_notification("The Watch remembers its wages.", 80)
end

-- Level 11: the counted hoard's debt follows on the water.
local function wraith_pursuit()
  if og.campaign_var("delve_counted") == 0 then
    return
  end
  local posts = spawns.WRAITHS
  for i = 1, #posts do
    local post = posts[i]
    spawn_living(post.level_id, FAM_GHOST, 2, spawns.WRAITH_LEVEL,
                 spawns.WRAITH_NAME, post.x, post.y)
  end
  og.emit_notification("Something pale keeps pace on the water.", 80)
end

-- Levels 13-17 and 19-23: the pack-train delivers beside the lead start
-- marker of the mission's entry level, where the company stands from the
-- first tick — one drumstick per tier, the physic potion from tier two.
local function provisions_drop(level)
  if og.campaign_var("provisions") == 0 then
    return
  end
  local tier = og.min(og.campaign_var("provisions"), 3)
  local spot = spawns.PROVISIONS[level]
  for i = 1, tier do
    drop_treasure(spot.level_id, FAM_DRUMSTICK, spot.tiles[i][1],
                  spot.tiles[i][2])
  end
  if tier >= 2 then
    drop_treasure(spot.level_id, FAM_MAGIC_POTION, spot.tiles[4][1],
                  spot.tiles[4][2])
  end
end

-- Level 21: the knife remembers the bread. The betrayal stands — Sneak
-- keeps his post and his team — but the placed lvl-8 guide waits at
-- lvl 5 on half his strength (walker property writes; the adjudicated
-- mechanism, not the Oath-Keeper fallback).
local function soften_sneak()
  if og.campaign_var("sneak_bread") == 0 then
    return
  end
  local obs = og.oblist()
  local sneak = nil
  for i = 1, #obs do
    local ob = obs[i]
    if ob:order() == C.ORDER_LIVING then
      if ob:team_num() == 2 then
        if ob:s_name() == "Sneak" then
          sneak = ob
        end
      end
    end
  end
  if sneak == nil then
    return
  end
  sneak.level = 5
  -- hitpoints are a C++ float: one og.f* call per float op.
  sneak.hp = og.fdiv(sneak.hp, 2.0)
  og.emit_notification("For a breath, the knife hesitates.", 80)
end

-- Level 26: the finale's earned surprise — generosity on all three
-- counts (wages paid, bread shared, hoard refused) is answered on the
-- quay. Three guards in sequence keep the first-statement rule: with
-- every var at zero the first returns before any world call.
local function pilgrim_on_quay()
  if og.campaign_var("watch_paid") == 0 then
    return
  end
  if og.campaign_var("sneak_bread") == 0 then
    return
  end
  if og.campaign_var("delve_counted") ~= 0 then
    return
  end
  local post = spawns.PILGRIM
  spawn_living(post.level_id, FAM_ARCHMAGE, 0, spawns.PILGRIM_LEVEL,
               spawns.PILGRIM_NAME, post.x, post.y)
  og.emit_notification("A grey figure waits upon the quay.", 80)
end

-- ---------------------------------------------------------------------------
-- Registration: explicit per-id hooks, never id -1. Level-hook slots are
-- last-wins per (level, hook), so 15 and 21 merge their two consequences
-- into one on_load each, and 14 and 22 their siege's wake and the drop;
-- every helper re-guards its own var. Each id is a
-- mission's own number, so its hook runs for the mission's entry level, on
-- the mission's first tick; every consequence lands in the level its row
-- names (lib/spawns.lua), through og.in_level, today always the entry level.
-- ---------------------------------------------------------------------------

local function on_load_15(level)
  watch_allies()
  provisions_drop(level)
end

local function on_load_21(level)
  soften_sneak()
  provisions_drop(level)
end

-- The Wizard's Vale (14) and The Tower of the Moon (22) are sieges too
-- (lib/sieges.lua): their towers' generators press the company from the
-- first tick. Their one on_load wakes those levels, on every save, and then
-- drops the provisions.
local function siege_and_provisions(level)
  sieges.wake(level)
  provisions_drop(level)
end

og.register_level_hooks(11, { on_load = wraith_pursuit })
og.register_level_hooks(14, { on_load = siege_and_provisions })
og.register_level_hooks(15, { on_load = on_load_15 })
og.register_level_hooks(21, { on_load = on_load_21 })
og.register_level_hooks(22, { on_load = siege_and_provisions })
og.register_level_hooks(26, { on_load = pilgrim_on_quay })

local PROVISION_LEVELS = { 13, 16, 17, 19, 20, 23 }
for i = 1, #PROVISION_LEVELS do
  og.register_level_hooks(PROVISION_LEVELS[i],
                          { on_load = provisions_drop })
end
