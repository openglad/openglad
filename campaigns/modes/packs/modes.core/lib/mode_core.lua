-- modes shared toolkit — slot/header conventions, team masks + the activation clamp, packed positions, absolute value and walker centers, announce/win/HUD/scrub helpers, manifest registration (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.

local C = og.C

-- Absolute value lives in the shared core pack now (the D22 solver's argmin
-- moved there with the match machinery, docs/lineup-design.md C1); the
-- modes' geometry keeps its name through this re-export.
local lineup = og.use("core:lineup")

-- Well-known mode-var header (slots 0-7; 8+ are mode-private — each mode's
-- map lives with its impl module). MODE_ID doubles as the activation latch:
-- every impl writes it LAST in on_mode_init, so family hooks (flag on_eat)
-- can gate on it exactly like the C++ hooks gated on ctf.active.
local SLOT = {
  MODE_ID = 0,
  PHASE = 1,
}

-- SLOT.MODE_ID values (0 = none).
local MODE = {
  TDM = 1,
  CTF = 2,
  ONSLAUGHT = 3,
  SOCCER = 4,
  MUTANT = 5,
  BASKETBALL = 6,
  FFA = 7,
}

-- Packed pixel positions: one int32 mode var carries (x, y), each within
-- [0, 4095] (a 255-tile grid tops out at 4080px).
local function pos_pack(x, y)
  return x * 4096 + y
end

local function pos_x(v)
  return og.div(v, 4096)
end

local function pos_y(v)
  return og.mod(v, 4096)
end

-- A walker's CENTER pixel. Mode geometry reads centers — contact radii,
-- aim vectors, drive targets — while xpos/ypos AND the GOTO destination
-- are the top-left corner, so the half-body correction lives in one place
-- and the two frames never get mixed up by accident.
local function walker_center(w)
  local cx = w:xpos() + og.div(w:sizex(), 2)
  local cy = w:ypos() + og.div(w:sizey(), 2)
  return cx, cy
end

-- Team bitmask helpers over the 4 score teams (integer arithmetic only —
-- no float exponentiation, no bitwise operators).
local TEAM_BIT = { 1, 2, 4, 8 }

local function mask_has(mask, team)
  return og.mod(og.div(mask, TEAM_BIT[team + 1]), 2) == 1
end

local function mask_add(mask, team)
  if mask_has(mask, team) then
    return mask
  end
  return mask + TEAM_BIT[team + 1]
end

local function mask_count(mask)
  local count = 0
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if mask_has(mask, team) then
      count = count + 1
    end
  end
  return count
end

-- The TROOPS: FAIR sentinel — the third value of the scenario-troops
-- setting; must equal the C++ kTroopsMatched (lobby_state.h). The equality
-- is pinned via an og.match_setting("strip_troops") round-trip in
-- test_mode_bindings (matched-teams D27/D29).
local MATCHED_TROOPS = 3

-- One normalization rule for the manifest team count: Auto (raw <= 0)
-- means "no numeric clamp" — count 0; junk counts (5+) pass through to
-- activate_teams' clamp. The lobby TEAMS request that once fed this is
-- retired (lineup amendment A1/A3): the only count left is the manifest
-- row's own default, and the OFF wheel value is how a team leaves the
-- mask now (mode_match.activation).
local function normalize_team_count(raw)
  if raw <= 0 then
    return 0
  end
  return raw
end

-- The team-activation clamp over an arbitrary authored domain (CTF
-- activates flag teams, not marker teams): a normalized count of 0
-- (count <= 0) takes every authored team; otherwise the first
-- clamp(count, 2, 4) authored teams in index order. `count` is the
-- map's own value — the manifest row.teams under TROOPS: ALL — never a
-- lobby request.
local function activate_teams(authored_mask, count)
  count = normalize_team_count(count)
  if count <= 0 then
    return authored_mask
  end
  local remaining = og.clamp(count, 2, C.SCORE_TEAM_COUNT)
  local mask = 0
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if remaining > 0 then
      if mask_has(authored_mask, team) then
        mask = mask + TEAM_BIT[team + 1]
        remaining = remaining - 1
      end
    end
  end
  return mask
end

-- Notification + sound pair (every mode announcement is both).
local function announce(text, sound)
  og.emit_notification(text)
  og.emit_sound(sound)
end

-- Match decided: the "{COLOR} TEAM WINS!" announcement (17 chars worst
-- case, inside the 25-char budget) then the engine win latch, which
-- flush-revives, computes winner_is_player and re-asserts every tick.
local function declare_team_win(team)
  announce(og.team_color_name(team) .. " TEAM WINS!", C.SOUND_CHARGE)
  og.declare_winner(team)
end

-- Kill the fresh stain/life-gem drops under a corpse that will never
-- respawn. Scheduled player corpses keep their stain until revive; mode death
-- hooks call this for permanent bodies to keep cleric resurrects and score
-- farming away from them.
local function scrub_corpse(corpse)
  og.scrub_corpse_stain(corpse:xpos(), corpse:ypos())
end

-- One HUD score row per team: "RED 2/3" (max "YELLOW 999/999" = 14 chars,
-- inside the 25-char row budget), tinted with the team ramp.
local function hud_score_line(slot, team, score, limit)
  og.set_hud_line(slot, og.team_color_name(team) .. " " .. score .. "/" .. limit, team)
end

-- ---------------------------------------------------------------------------
-- A mode over every level of its mission
-- ---------------------------------------------------------------------------
--
-- A mission of several levels runs one match: the mode's hooks are the
-- entry level's, its tick runs once, on the entry level, and its vars,
-- scores and respawn queue are the mission's. The helpers below are how a
-- mode reaches the other levels. Each takes the direct path of a lone level
-- when the mission has one level (the same calls, in the same order, as
-- the mode made before missions had levels), and otherwise visits every
-- level in the mission's order, the entry level first, running the work
-- for a level inside that level (og.in_level), because a handle reads only
-- in the level that holds its walker.

-- The mission's level numbers, or nil when the mission is one level.
local function several_levels()
  local ids = og.mission_levels()
  if #ids == 1 then
    return nil
  end
  return ids
end

-- The live Livings of one level's list, in list order: the list a
-- director steers (a foe is always in its hunter's own level).
local function livings_of(obs)
  local livings = {}
  for k = 1, #obs do
    local w = obs[k]
    if w:dead() == 0 then
      if w:order() == C.ORDER_LIVING then
        livings[#livings + 1] = w
      end
    end
  end
  return livings
end

-- fn(og.oblist(), ...) for the level being run: what og.in_level calls.
local function call_with_oblist(fn, ...)
  return fn(og.oblist(), ...)
end

-- fn(obs, ...) once per level, each with that level's list and inside that
-- level. On a lone level it is fn(obs, ...) with the caller's own list.
local function each_level(obs, fn, ...)
  local ids = several_levels()
  if ids == nil then
    fn(obs, ...)
    return
  end
  for i = 1, #ids do
    og.in_level(ids[i], call_with_oblist, fn, ...)
  end
end

-- Per-team (or per-byte) counts over every level of the mission: the sum,
-- entry by entry, of count_fn(level's list, ...) over the levels. On a
-- lone level it is `here`, the caller's own count of its list.
local function levels_total(obs, here, count_fn, ...)
  local ids = several_levels()
  if ids == nil then
    return here
  end
  local total = og.in_level(ids[1], call_with_oblist, count_fn, ...)
  for i = 2, #ids do
    local counts = og.in_level(ids[i], call_with_oblist, count_fn, ...)
    for k = 1, #counts do
      total[k] = total[k] + counts[k]
    end
  end
  return total
end

-- Whether the level being run holds the entity numbered id.
local function holds(id)
  return og.find_by_id(id) ~= nil
end

-- fn(walker numbered id, ...) for the level being run.
local function call_with_entity(id, fn, ...)
  return fn(og.find_by_id(id), ...)
end

-- fn(w, ...) for the walker numbered id, inside the level that holds it,
-- answering what fn answers; nil (fn not called) when no level holds it.
-- On a lone level it is og.find_by_id(id) and fn on what it found.
local function with_entity(id, fn, ...)
  local ids = several_levels()
  if ids == nil then
    local w = og.find_by_id(id)
    if w == nil then
      return nil
    end
    return fn(w, ...)
  end
  for i = 1, #ids do
    if og.in_level(ids[i], holds, id) then
      return og.in_level(ids[i], call_with_entity, id, fn, ...)
    end
  end
  return nil
end

-- The hooks the engine looks up by the number of the level an event
-- happens in: a death, a spawn, a hit. The mode hooks (on_mode_init,
-- on_mode_tick, on_respawn) are looked up by the entry level's number, and
-- on_load and on_tick describe one level's own map, so neither is carried
-- to the other levels. Nil when the table has none of the three.
local function event_hooks(hooks)
  local events = {}
  local count = 0
  if hooks.on_entity_death ~= nil then
    events.on_entity_death = hooks.on_entity_death
    count = count + 1
  end
  if hooks.on_entity_spawn ~= nil then
    events.on_entity_spawn = hooks.on_entity_spawn
    count = count + 1
  end
  if hooks.on_damage ~= nil then
    events.on_damage = hooks.on_damage
    count = count + 1
  end
  if count == 0 then
    return nil
  end
  return events
end

-- Register the event hooks for every level of the mission but the entry
-- level (whose own registration carries them).
local function register_in_other_levels(events)
  local ids = several_levels()
  if ids == nil then
    return
  end
  for i = 2, #ids do
    og.register_level_hooks(ids[i], events)
  end
end

-- The hook table a mode registers for its levels: `hooks` itself when it
-- has no event hooks; otherwise a copy whose on_mode_tick first registers
-- the event hooks for every other level of the mission, then runs the
-- mode's own on_mode_tick when it has one. Registering on every tick (one
-- call per other level, nothing on a lone level) keeps no state in Lua
-- (R6) and reaches a world restored from a save, whose new VM knows only
-- the registration scripts (on_mode_init never runs again there). The mode
-- tick runs at the end of the mission's tick and the other levels sleep
-- through its first tick, so a new match registers before any of them
-- takes a turn. A VM built in the middle of a match (a restored save, a
-- changed pack set) registers at the end of its first tick, so during
-- that one tick the other levels have no death, spawn or hit hook of the
-- mode: a kill there scores nothing (the mode tick's death scan still
-- schedules the body) and a lethal hit there is not turned aside.
-- The registration replaces whatever death, spawn and hit hooks the other
-- levels registered under their own numbers, and it stays in the VM, for
-- those numbers, until the pack set changes; each shipped mode's hooks do
-- nothing unless its own mode is the one being played.
local function mission_hooks(hooks)
  local events = event_hooks(hooks)
  if events == nil then
    return hooks
  end
  local mode_tick = hooks.on_mode_tick
  local copy = {
    on_mode_init = hooks.on_mode_init,
    on_respawn = hooks.on_respawn,
    on_lineup_stage = hooks.on_lineup_stage,
    on_load = hooks.on_load,
    on_tick = hooks.on_tick,
    on_entity_death = hooks.on_entity_death,
    on_entity_spawn = hooks.on_entity_spawn,
    on_damage = hooks.on_damage,
  }
  copy.on_mode_tick = function(level, tick)
    register_in_other_levels(events)
    if mode_tick ~= nil then
      return mode_tick(level, tick)
    end
  end
  return copy
end

-- The D9 level-id band the manifest may populate (mirrors mode_match).
local FIRST_LEVEL_ID = 300
local LAST_LEVEL_ID = 899

-- Register one mode's hook table for every manifest row carrying its name.
-- Accepts either a row ARRAY ({ id = level_id, mode = "ctf", ... } entries)
-- or the og.use("mode_levels") module itself — an id-keyed map with holes,
-- scanned over the D9 band because the sandbox has no pairs. The table is
-- registered through mission_hooks, so its event hooks reach every level
-- of a mission.
local function register_mode(levels, mode_name, hooks)
  local rows = levels
  if levels.levels ~= nil then
    rows = {}
    for id = FIRST_LEVEL_ID, LAST_LEVEL_ID do
      local row = levels.levels[id]
      if row ~= nil then
        rows[#rows + 1] = { id = id, mode = row.mode }
      end
    end
  end
  local registered = mission_hooks(hooks)
  for i = 1, #rows do
    local row = rows[i]
    if row.mode == mode_name then
      og.register_level_hooks(row.id, registered)
    end
  end
end

return {
  SLOT = SLOT,
  MODE = MODE,
  TEAM_BIT = TEAM_BIT,
  MATCHED_TROOPS = MATCHED_TROOPS,
  pos_pack = pos_pack,
  pos_x = pos_x,
  pos_y = pos_y,
  iabs = lineup.iabs,
  walker_center = walker_center,
  mask_has = mask_has,
  mask_add = mask_add,
  mask_count = mask_count,
  activate_teams = activate_teams,
  announce = announce,
  declare_team_win = declare_team_win,
  scrub_corpse = scrub_corpse,
  hud_score_line = hud_score_line,
  livings_of = livings_of,
  each_level = each_level,
  levels_total = levels_total,
  with_entity = with_entity,
  mission_hooks = mission_hooks,
  register_mode = register_mode,
}
