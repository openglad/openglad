-- core:door — broken door hands its spot to the opening effect (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.

local C = og.C
local FX_DOOR_OPEN = assert(og.family_id("fx", "core:door_open"))

-- door_on_death: a broken door hands its spot to the DOOR_OPEN effect that
-- plays the opening animation.
local function on_death(self)
  local opened = og.add_weap_ob("fx", FX_DOOR_OPEN)
  -- plumbing: add_weap_ob('fx', core:door_open) failure guard: no opening effect, hook reports
  --   unhandled.
  if not opened then
    return false
  end
  opened:set_ani_type(C.ANI_DOOR_OPEN)
  opened:setxy(self:xpos(), self:ypos())
  opened.level = self.level
  opened.team = self.team
  -- What way are we 'facing'? A wall above us picks FACE_RIGHT.
  -- (og.query_genre reads the smoother of the level being run, the door's
  -- own: the C++ `current_game->world->mysmoother` this replaces; the tile
  -- conversion is og.div — C trunc.)
  -- rule: A broken door is replaced by an opening-door effect on its spot (same experience level
  --   and team); with a wall directly above the door, in the mission level it stands in, the
  --   effect faces right (a vertical door), otherwise — verbatim classic quirk — FACE_UP is
  --   written onto the dead DOOR and the effect keeps its spawn facing (down).
  -- tests: WeapBehavior.weap_death_door
  -- tests: SemScriptEntity.a_door_in_an_interior_level_reads_the_wall_above_it_in_its_own_level
  if og.query_genre(og.div(self:xpos(), C.GRID_SIZE),
                    og.div(self:ypos(), C.GRID_SIZE) - 1) == C.TYPE_WALL then
    opened:set_curdir(C.FACE_RIGHT)
  else
    -- Kept verbatim: the original writes SELF's facing here, not the new
    -- effect's.
    self:set_curdir(C.FACE_UP)
  end
  return true
end

-- The declarations that reference this module (packs/core/families/):
--   core:door  on_death = door.on_death
return {
  on_death = on_death,
}
