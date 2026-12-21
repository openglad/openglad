-- core lib: kit_marker — the invisible helper entity the New Specials kits hang timers and windows on (cookbook: docs/lua-classpacks-design.md §3).

local C = og.C
local FX_KIT_MARKER = assert(og.family_id("fx", "core:kit_marker"))

local M = {}

-- The roles a marker can play, stored in its ani_type byte. The engine never
-- animates an effect whose on_act answers true, so the byte is free, and it
-- rides every snapshot. The numbers live in one place, the engine's
-- kit_marker_role.h, because the HUD's countdown labels a marker by its role.
M.BURROW = C.MARKER_BURROW
M.LEGION = C.MARKER_LEGION
M.IMMOLATION = C.MARKER_IMMOLATION
M.PHASE_VEIL = C.MARKER_PHASE_VEIL
M.METEOR_RAIN = C.MARKER_METEOR_RAIN
M.WARD = C.MARKER_WARD

-- role -> handler(marker). A dispatch table of functions, filled only while
-- the kit libs load (each kit lib registers its own handlers), never written
-- from a hook, so after loading it is a constant like a resolved family id.
M.roles = {}

-- Called by a kit lib at load time. A role registered twice is a load error:
-- two kits answering one role would make the winner depend on load order.
function M.register(role, handler)
  assert(M.roles[role] == nil, "kit_marker: role registered twice")
  M.roles[role] = handler
end

-- A fresh marker on the owner's spot, owned by it, on its team.
-- lifetime 0 means the role's handler never counts down. The spawn tick is
-- stamped in lineofsight (unused by a marker) so age() works with or without
-- a countdown. Returns the marker, or nil when the world is full.
function M.spawn(owner, role, lifetime)
  local marker = og.summon(owner, "fx", FX_KIT_MARKER)
  -- plumbing: og.summon nil (world full): spawn answers nil, each kit refuses its own COULD NOT ...
  --   reason
  if not marker then
    return nil
  end
  marker.ani_type = role
  marker:set_ignore(1)
  marker.lifetime = lifetime
  marker:set_lineofsight(og.world_tick())
  return marker
end

-- core:kit_marker on_act. A marker whose role has no handler (a kit that is
-- not loaded) dies at once; a handler decides everything else, including
-- killing the marker when its owner is gone.
function M.on_act(self)
  local handler = M.roles[self:ani_type()]
  -- rule: A kit marker runs its role's handler every tick; a marker whose role has no handler (its
  --   kit not loaded, or a stray role byte from a snapshot) dies at once.
  -- tests: KitLuaTest.kit_marker_spawns_finds_ages_and_dispatches_by_role
  if handler then
    handler(self)
    return true
  end
  M.finish(self)
  return true
end

-- The roles whose marker stays in its level when its owner leaves for another
-- level of the mission (design 6.4): a meteor rain stands on its spot and
-- keeps striking. Every other role keeps time or state for the character
-- (a burrow, a LEGION window, IMMOLATE's fire, PHASE's veil, a ward) and goes
-- with him.
local STAYS = { [M.METEOR_RAIN] = true }

-- core:kit_marker on_owner_leaves_level: true ("take me") for a marker that
-- goes with its owner, nothing for one that stays.
function M.on_owner_leaves_level(self)
  -- rule: A kit marker that keeps time or state for its character (a burrow, a LEGION window,
  --   IMMOLATE's fire, PHASE's veil, a ward) goes with him to another level of the mission and
  --   keeps its remaining time there; a meteor rain stands on its spot, remembering him (design
  --   6.4).
  -- tests: MissionBelongings.an_immolating_elemental_that_takes_a_stair_still_burns_there
  -- tests: MissionBelongings.a_warded_skeleton_that_falls_through_a_hole_keeps_its_ward_on_its_clock
  -- tests: MissionBelongings.a_skeleton_digging_in_on_a_stair_is_never_left_buried_without_its_burrow
  -- tests: MissionBelongings.a_legion_window_goes_up_a_stair_and_kills_there_still_rise
  -- tests: MissionBelongings.a_meteor_rain_left_behind_runs_out_its_time_and_its_kills_are_credited
  return not STAYS[self:ani_type()]
end

-- A marker's end: every kit's role handlers end their markers through here.
function M.finish(marker)
  marker.dead = 1
  marker:death()
end

-- The owner's live marker playing `role`, or nil. Markers are summoned, and
-- summon puts every non-weapon in the oblist, so that is the list to scan.
function M.find(owner, role)
  local obs = og.oblist()
  -- rule: A kit's live marker is found by owner AND role: another walker's marker, a dead one or
  --   another role's never answers (so IMMOLATE's second press, PHASE's ALREADY PHASED and the HUD
  --   countdown see only their own).
  -- tests: KitElemental.second_press_ends_it_free_after_the_latch
  -- tests: KitGhost.phase_doubles_speed_blocks_attacks_and_expires_clean
  -- tests: KitLuaTest.kit_marker_spawns_finds_ages_and_dispatches_by_role
  -- tests: SemLibsMarker.a_kit_marker_answers_only_for_its_live_owner
  for i = 1, #obs do
    local ob = obs[i]
    -- rule: A kit's live marker is found by owner AND role.
    -- tests: KitElemental.second_press_ends_it_free_after_the_latch
    -- tests: KitGhost.phase_doubles_speed_blocks_attacks_and_expires_clean
    -- tests: KitLuaTest.kit_marker_spawns_finds_ages_and_dispatches_by_role
    -- tests: SemLibsMarker.a_kit_marker_answers_only_for_its_live_owner
    if ob:order() == C.ORDER_FX
        and ob:family() == FX_KIT_MARKER
        and ob:dead() == 0
        and ob:ani_type() == role
        and ob:owner() == owner then
      return ob
    end
  end
  return nil
end

-- Ticks since the marker was spawned (the second-press latch reads this).
function M.age(marker)
  return og.world_tick() - marker:lineofsight()
end

-- The declarations that reference this module (packs/core/families/):
--   core:kit_marker  on_act = kit_marker.on_act
--   core:kit_marker  on_owner_leaves_level = kit_marker.on_owner_leaves_level
return M
