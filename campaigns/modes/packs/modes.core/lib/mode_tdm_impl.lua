-- Team Deathmatch rules + AI director — frag scoring over the killer channel, timeout ladder with the lowest-byte tiebreak, generator spawn caps via fire_frequency toggling, hunt-nearest steering (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- Rule spec: modes.md §3 as amended by DECISIONS D6/D9/D16 and the Phase
-- IIb contract — score_limit/time_limit come from the manifest (20/7200),
-- frags award 1 m_score point each, the director runs at cadence 15, and
-- the timeout tiebreak is: leading KILLS, ties to the LOWEST team byte.

local C = og.C
local core = og.use("mode_core")
local ai = og.use("mode_ai")
local match = og.use("mode_match")
local levels = og.use("mode_levels")
local strip = og.use("mode_strip")
local items = og.use("mode_items")

-- Mode-private slot map (header 0-7 is mode_core.SLOT).
local S = {
  TEAM_MASK = 8,
  SCORE_LIMIT = 9,
  TIME_LIMIT = 10,
  RESPAWN_TICKS = 11,
  ANCHOR_CURSOR = 12,
  KILLS = 13, -- 13..16, +team (teamkills decrement; may go negative)
  ITEM_CURSOR = 17, -- mode_items pad rotation cursor
  ITEM_LAST = 18, -- mode_items last-spawn tick (seeded at init)
}

-- Tuning (manifest score_limit/time_limit override the defaults; the
-- match_setting score request overrides the manifest).
local T = {
  score_limit = 20,
  time_limit_ticks = 7200,
  kill_score = 1, -- m_score per frag (og.award_score)
  respawn_ticks = 120,
  ai_cadence = 15,
  focus_margin = 5,
  -- A paused generator carries authored fire_frequency + this offset, so
  -- the authored value is always recoverable from the entity itself (R6:
  -- no Lua state between ticks).
  gen_pause_offset = 30000,
  -- Respawning pickups (lib/mode_items): fallback interval when the
  -- manifest row carries none — 25 s suits the 10-min attrition matches.
  item_interval = 300,
  bot_squad = { "core:soldier", "core:archer", "core:elf", "core:mage", "core:thief" },
}

local function tdm_active()
  return og.mode_get(core.SLOT.MODE_ID) == core.MODE.TDM
end

local function active_mask()
  return og.mode_get(S.TEAM_MASK)
end

local function kills_of(team)
  return og.mode_get(S.KILLS + team)
end

local function add_kills(team, delta)
  og.mode_set(S.KILLS + team, kills_of(team) + delta)
end

-- ---------------------------------------------------------------------------
-- Init
-- ---------------------------------------------------------------------------

-- The decide fold (#218 staged lobby — the old on_mode_plan body,
-- verbatim, now a local consumed by on_mode_init directly): authored
-- domain (anchor teams plus teams fielding a live Living — the old
-- census_mask rule over the census inputs), activation, fills and the
-- resolved score limit. Pure over the inputs; only the inputs decide.
local function decide(level, inputs)
  local authored_mask = 0
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    local trow = inputs.teams[team + 1]
    local present = trow.anchors > 0
    if not present then
      present = trow.roster > 0
    end
    if not present then
      present = trow.npcs > 0
    end
    if present then
      authored_mask = core.mask_add(authored_mask, team)
    end
  end
  -- The shared activation rule (lineup B1-B4): every authored team is
  -- the map's own value (no manifest default — the verified per-mode
  -- Auto asymmetry, auto_default 0), plus every occupied team; the
  -- fills rows below drop any team the knobs leave with nothing.
  local mask, starts, matched, matched_size =
      match.activation(inputs, authored_mask, 0)
  local row = levels.levels[level]
  local limit = match.resolve_limit(row, "score_limit", inputs.score_limit,
                                    T.score_limit)
  local teams, _, lineup_mask = match.fills(inputs, mask, {
    matched = matched,
    matched_size = matched_size,
  })
  -- The NONE knob can empty a backfilled team outright (lineup §3.2):
  -- the fills' narrowed mask is the decision's, and starts recounts it.
  mask = lineup_mask
  if starts then
    starts = core.mask_count(mask) >= 2
  end
  local reason = nil
  if not starts then
    reason = "tdm: fewer than two teams"
  end
  return {
    mode = "TDM",
    starts = starts,
    reason = reason,
    authored_mask = authored_mask,
    active_mask = mask,
    matched = matched,
    matched_size = matched_size,
    score_limit = og.clamp(limit, 1, 255),
    seeded_squads = false,
    teams = teams,
  }
end

-- Init (runs once, at staging): the census + the decide fold first, then
-- the world writes, strips and spawns.
local function on_mode_init(level)
  local inputs = match.census_inputs()
  local decision = decide(level, inputs)
  if not decision.starts then
    error(decision.reason)
  end
  local obs = og.oblist()
  -- FAIR banking (the fold decided matched-ness and the headcount; the
  -- power TARGET is measured here, D24) before any squad spawn reads it.
  match.bank_match_target(decision, obs)
  local mask = decision.active_mask
  og.mode_set(S.TEAM_MASK, mask)
  match.consume_markers(obs, mask)
  match.strip_inactive_teams(obs, mask)
  -- The per-team MAP UNITS strip (amendment B4), before the squad fills
  -- below, so the spawns land in the final world.
  strip.strip_authored_troops()

  -- Score limit is the decision's (request > manifest row > default,
  -- clamped); the time/respawn knobs resolve here.
  local row = levels.levels[level]
  og.mode_set(S.SCORE_LIMIT, decision.score_limit)
  local time_limit = match.resolve_time_limit(row, T.time_limit_ticks)
  og.mode_set(S.TIME_LIMIT, time_limit)
  local respawn_ticks = og.match_setting("respawn_ticks")
  if respawn_ticks <= 0 then
    respawn_ticks = T.respawn_ticks
  end
  og.mode_set(S.RESPAWN_TICKS, respawn_ticks)

  -- FILL squads where the decision said so (the empty active teams,
  -- plus any company row with an allies gap — amendment B2/B3).
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if match.wants_squad(decision.teams[team + 1]) then
      match.spawn_bots(team, T.bot_squad, S.ANCHOR_CURSOR)
    end
  end

  og.set_mode_name("TDM")
  og.mode_set(S.ITEM_LAST, og.world_tick())
  og.mode_set(core.SLOT.PHASE, 1)
  -- The activation latch: MODE_ID written LAST.
  og.mode_set(core.SLOT.MODE_ID, core.MODE.TDM)
  core.announce("DEATHMATCH! FIRST TO " .. og.mode_get(S.SCORE_LIMIT), C.SOUND_CHARGE)
end

-- ---------------------------------------------------------------------------
-- Frag scoring + respawn eligibility (the killer channel)
-- ---------------------------------------------------------------------------

local function on_entity_death(ent, killer, killer_team)
  if not tdm_active() then
    return
  end
  if ent:order() ~= C.ORDER_LIVING then
    return
  end
  local mask = active_mask()
  local victim_team = ent:team_num()
  local victim_scores = false
  if victim_team < C.SCORE_TEAM_COUNT then
    victim_scores = core.mask_has(mask, victim_team)
  end

  -- Respawn eligibility mirrors the scan; ineligible bodies (wildlife,
  -- neutral teams, generator spawns, summons) never respawn — scrub the
  -- fresh stain under them (D6).
  local eligible = victim_scores
  if eligible then
    eligible = match.owns_its_life(ent)
  end
  if eligible then
    if not og.respawn_pending(ent) then
      og.respawn_schedule(ent, og.mode_get(S.RESPAWN_TICKS))
    end
  else
    core.scrub_corpse(ent)
  end

  -- Frag ledger. No-score arms: environment/suicide (nil killer or self),
  -- non-score victims (wildlife/neutral), owned victims (summons and
  -- generator spawns), killers outside the active mask.
  -- Gameplay Fixes AZ (#502): with the setting on a kill by a thing with no
  -- living behind it (a dead archer's arrow, a dead thief's bomb), or by a
  -- walker swept from the world since its blow, arrives with no killer and
  -- the team the blow wore, and frags for that team; classic, no killer
  -- scores nothing.
  if killer == nil then
    if og.match_setting("gameplay_fixes") == 0 then
      return
    end
  end
  if not victim_scores then
    return
  end
  if not match.owns_its_life(ent) then
    return
  end
  if killer == ent then
    return
  end
  if killer_team < 0 then
    return
  end
  if killer_team >= C.SCORE_TEAM_COUNT then
    return
  end
  if not core.mask_has(mask, killer_team) then
    return
  end
  if killer_team == victim_team then
    -- Teamkill: the team's frag count decrements (may go negative).
    add_kills(victim_team, -1)
    return
  end
  add_kills(killer_team, 1)
  og.award_score(killer_team, T.kill_score)
end

-- ---------------------------------------------------------------------------
-- Generator spawn caps (D5 mechanism, D16 arena identity)
-- ---------------------------------------------------------------------------

-- Live-spawn census per team byte. Wildlife bytes (at or beyond the score
-- range) count every live member — nothing else plays there. Score bytes
-- count only generator-owned livings, so players and bots never starve
-- their own team's generator (the shipped score-team caps are tents,
-- which keep owner; a clear_owner family on a score team would evade its
-- cap — no shipped map authors that).
local function spawn_census(obs)
  local spawned = { 0, 0, 0, 0, 0, 0, 0, 0 }
  for k = 1, #obs do
    local w = obs[k]
    if w:dead() == 0 then
      if w:order() == C.ORDER_LIVING then
        local team = w:team_num()
        if team < 8 then
          local counted = false
          if team >= C.SCORE_TEAM_COUNT then
            counted = true
          else
            local own = w:owner()
            if own ~= nil then
              counted = own:order() == C.ORDER_GENERATOR
            end
          end
          if counted then
            spawned[team + 1] = spawned[team + 1] + 1
          end
        end
      end
    end
  end
  return spawned
end

-- Toggles every capped team's generators between the authored
-- fire_frequency and authored + gen_pause_offset (the marker is the
-- entity's own field, so the authored value is always recoverable — R6).
-- fire_frequency only lands in busy AT fire time, so the marker alone
-- would leak one spawn and then jam busy with the inflated cooldown;
-- the same-pass busy top-up is the actual fire gate (init_fire refuses
-- while busy > 0) and keeps the inflated value from ever landing.
-- caps is the manifest's team-keyed table (integer keys WITH HOLES —
-- index directly, never iterate).
local function toggle_generators(obs, spawned, caps)
  for k = 1, #obs do
    local w = obs[k]
    if w:dead() == 0 then
      if w:order() == C.ORDER_GENERATOR then
        local team = w:team_num()
        local cap = nil
        if team < 8 then
          cap = caps[team]
        end
        if cap ~= nil then
          local freq = w:fire_frequency()
          local paused = freq >= T.gen_pause_offset
          if spawned[team + 1] >= cap then
            if not paused then
              w:set_fire_frequency(og.fadd(freq, T.gen_pause_offset))
            end
            if w:busy() < T.ai_cadence + 1 then
              w:set_busy(T.ai_cadence + 1)
            end
          elseif paused then
            w:set_fire_frequency(og.fsub(freq, T.gen_pause_offset))
          end
        end
      end
    end
  end
end

-- A cap is the team's over the whole mission: the census adds up every
-- level, and every level's generators toggle by it.
local function run_generator_caps(obs, caps)
  local spawned = core.levels_total(obs, spawn_census(obs), spawn_census)
  core.each_level(obs, toggle_generators, spawned, caps)
end

-- ---------------------------------------------------------------------------
-- AI director (hunt-nearest steering; zero RNG, oblist order)
-- ---------------------------------------------------------------------------

-- Per team, in oblist order: repair members with broken foes onto the
-- nearest enemy, and under endgame focus (some enemy team within
-- focus_margin of the limit) retarget every preemptable member at the
-- leader's nearest member. Foes are livings, so no leaders are parked
-- (the auto-foe backstop is harmless here) — mode_ai discipline otherwise.
local function run_director(livings, mask)
  local limit = og.mode_get(S.SCORE_LIMIT)
  local focus_team = -1
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if core.mask_has(mask, team) then
      if kills_of(team) >= limit - T.focus_margin then
        if focus_team < 0 then
          focus_team = team
        end
      end
    end
  end
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if core.mask_has(mask, team) then
      for k = 1, #livings do
        local member = livings[k]
        if ai.is_directable(member, team) then
          local needs_foe = not match.foe_scores(member:foe(), mask, team)
          if needs_foe then
            local target = match.nearest_enemy(livings, mask, team, member:xpos(), member:ypos(), -1)
            if target ~= nil then
              member:set_foe(target)
              ai.issue_front(member, C.COMMAND_SEARCH, 120, 0, 0)
            end
          elseif focus_team >= 0 then
            if focus_team ~= team then
              if ai.may_preempt(member:s_front_command()) then
                local target = match.nearest_enemy(livings, mask, team, member:xpos(), member:ypos(), focus_team)
                if target ~= nil then
                  member:set_foe(target)
                  ai.issue_front(member, C.COMMAND_SEARCH, 120, 0, 0)
                end
              end
            end
          end
        end
      end
    end
  end
end

-- ---------------------------------------------------------------------------
-- Win / timeout / HUD
-- ---------------------------------------------------------------------------

local function run_win_check(mask, level_tick)
  local limit = og.mode_get(S.SCORE_LIMIT)
  local winner = -1
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if winner < 0 then
      if core.mask_has(mask, team) then
        if kills_of(team) >= limit then
          winner = team
        end
      end
    end
  end
  if winner < 0 then
    if level_tick >= og.mode_get(S.TIME_LIMIT) then
      winner = match.timeout_leader(mask, kills_of)
    end
  end
  if winner >= 0 then
    core.declare_team_win(winner)
  end
end

local function update_hud(mask)
  local limit = og.mode_get(S.SCORE_LIMIT)
  for team = 0, C.SCORE_TEAM_COUNT - 1 do
    if core.mask_has(mask, team) then
      core.hud_score_line(team, team, kills_of(team), limit)
    end
  end
end

-- ---------------------------------------------------------------------------
-- Per-tick phases (post-act)
-- ---------------------------------------------------------------------------

-- The director of one level: its livings hunt each other (a foe is
-- always in the hunter's own level).
local function direct_level(obs, mask)
  run_director(core.livings_of(obs), mask)
end

-- Every level of a mission is the arena: owned lives are marked, corpses
-- scheduled and hunters steered in each, the entry level first.
local function on_mode_tick(level, tick)
  local obs = og.oblist()
  local mask = active_mask()
  core.each_level(obs, match.mark_owned_lives)
  core.each_level(obs, match.schedule_dead, mask, og.mode_get(S.RESPAWN_TICKS))
  if og.mod(og.world_tick(), T.ai_cadence) == 0 then
    core.each_level(obs, direct_level, mask)
    local row = levels.levels[level]
    if row ~= nil then
      if row.spawn_caps ~= nil then
        run_generator_caps(obs, row.spawn_caps)
      end
    end
  end
  items.run(levels.levels[level], S.ITEM_CURSOR, S.ITEM_LAST, T.item_interval)
  run_win_check(mask, tick)
  update_hud(mask)
end

-- Engine handoff: the timer fire revived the walker in place — apply the
-- anchor-cursor placement on top.
local function on_respawn(ent)
  if not tdm_active() then
    return
  end
  match.place_at_anchor(ent, ent:team_num(), S.ANCHOR_CURSOR, false)
end

return {
  S = S,
  T = T,
  on_mode_init = on_mode_init,
  on_mode_tick = on_mode_tick,
  on_entity_death = on_entity_death,
  on_respawn = on_respawn,
}
