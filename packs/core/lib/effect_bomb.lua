-- core:bomb + core:explosion — the thief's bomb and its blast (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.

local C, gf = og.C, og.use("gameplay_fixes")
local FX_EXPLOSION = assert(og.family_id("fx", "core:explosion"))

-- Ported from the former effect.cpp compute_explosion_range(level, skip_exit); this is the only copy now.
local function compute_explosion_range(level, skip_exit)
  -- shim kept: narrows to int32 like the C++ destination.
  local range = og.i32(level * 4)
  -- rule: A blast's range is 4 px per owner level capped at 96 px, with no floor (the old game's
  --   effect.cpp FAMILY_EXPLOSION; the C++ modernization dc1a2a89 floored levels 1-3 at 16, dropped
  --   for #483); a 'magical' blast (skip_exit > 0 on the explosion, e.g. a mage-family blast) has 16
  --   whatever the level. The finder then searches 15 + range: 19 px at level 1, 23 at level 2, 31
  --   for a magical blast.
  -- tests: SemLibsBomb.a_blast_reaches_four_px_a_level_capped_at_96_and_a_magical_one_16
  -- tests: EffectAct.effect_death_explosion_blasts_only_inside_its_radius
  -- tests: parity:effect_explosion_range_scen99
  if skip_exit > 0 then
    -- The original called this "magical, ie mage": magical blasts reach
    -- 16 px whatever the caster's level.
    range = 16
  end
  -- set max range to about 6 tiles
  range = og.min(range, 96)
  return range
end

-- The level of the walker of entity id `id` in the level being run (og.in_level
-- reads an owner who left the bomb's level).
local function level_of_walker(id)
  return (og.find_by_id(id) --[[@as og.Walker]]).level
end

-- The colour the walker of entity id `id` fights for, in the level being run
-- (og.in_level reads an owner who left the blast's level).
local function side_of_walker(id)
  return (og.find_by_id(id) --[[@as og.Walker]]):fights_for_team()
end

-- What a dying bomb, mine or exploding shot (`from`) leaves (`made`: its
-- blast, or a mine's poison puff) when the owner `from` was left by lives in
-- another level of the mission (design 6.4): `made` remembers him, so its
-- blows pay him, and the answer is his level, which a blast takes for its
-- reach and its shove. With the owner here, dead or gone, `made` is left as it
-- is and the answer is nil.
local function made_for_left_owner(made, from)
  local owner_id, where = from:owner_elsewhere()
  -- rule: A blast or a poison puff left by a bomb, a mine or an exploding shot whose owner left its
  --   level for another level of the mission, and lives, is his: it remembers him, so its blows pay
  --   him, and a blast reaches and shoves with his level (design 6.4). An owner who is here, dead
  --   or gone keeps the rules of the dying thing's own owner arm.
  -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
  -- tests: MissionBelongings.a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead
  -- tests: MissionBelongings.an_archers_exploding_bolt_left_behind_blows_with_his_reach_and_pays_him
  -- tests: MissionBelongings.a_kill_by_the_puff_of_a_mine_left_behind_pays_its_thief
  if not owner_id then
    return nil
  end
  made:set_owner_by_id(owner_id)
  -- owner_elsewhere answers the id and the level together: an owner has a level
  return og.in_level(where --[[@as integer]], level_of_walker, owner_id)
end

-- The colour the owner a blast was left by fights for, read in his level,
-- while he lives in another level of the mission; nil otherwise.
local function left_owner_side(blast)
  local owner_id, where = blast:owner_elsewhere()
  -- rule: Classic, a blast whose owner left its level for another level of the mission, and lives,
  --   halves on his side (explosion_on_death); an owner who is here, dead or gone has no side
  --   read in another level.
  -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
  -- tests: MissionBelongings.a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead
  if not owner_id then
    return nil
  end
  -- owner_elsewhere answers the id and the level together: an owner has a level
  return og.in_level(where --[[@as integer]], side_of_walker, owner_id)
end

-- Whether `w` fights for `side`, the side of an owner who left the blast's
-- level (left_owner_side); with no such owner (nil) nobody does, and `w` is
-- not asked.
local function fights_for(w, side)
  -- rule: Classic, a blast halves on the side of a live owner who left its level
  --   (explosion_on_death); with no such owner no walker is on it.
  -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
  -- tests: MissionBelongings.a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead
  if side == nil then
    return false
  end
  return w:fights_for_team() == side
end

-- bomb_on_death: the bomb itself carries no blast; dying it spawns the
-- EXPLOSION effect centred on itself, inheriting owner/level/damage.
local function bomb_on_death(self)
  -- rule: A bomb (or blast) whose thrower is gone or dead becomes its own owner: it still blows,
  --   with its own level for the blast's reach and shove; classic, no one counts as the owner's
  --   ally (its own team gets full damage), and with Gameplay Fixes AZ its own colour is halved.
  -- tests: EffectMorePaths.effect_batch3_bomb_owner_dead_fallback_path
  -- tests: KitElemental.an_unmarked_ownerless_blast_hits_its_own_colour_in_full, SemLibsBomb.a_blast_halves_on_the_colour_it_wears_with_the_setting_on
  -- tests: parity:effect_explosion_ally_tier_scen99, parity:effect_explosion_range_scen99
  if not self:owner() or self:owner():dead() ~= 0 then
    self:set_owner(self)
  end
  og.emit_positional_sound(self, C.SOUND_EXPLODE)
  local blast = og.add_ob("fx", FX_EXPLOSION)
  -- rule: A bomb that goes off in a full world still makes its explosion sound and dies, but no
  --   blast hurts anyone.
  -- tests: EffectMorePaths.effect_batch3_bomb_owner_dead_fallback_path
  -- unreachable: divergence: with no explosion entity the current game still sounds and returns
  --   true; the old game's FAMILY_BOMB death dereferences add_ob's result unchecked (no defined
  --   behaviour); reachable only through a failing entity factory | triage: Unreachable in play:
  --   GameWorld::add_ob returns nullptr only when the entity factory fails (no factory or unknown
  --   family), and the world has no object cap.
  if not blast then
    return true
  end
  gf.made_by(blast, self:owner(), self)  -- with the setting on the blast wears the bomb's or the mine's colour (Gameplay Fixes AZ)
  blast.hp = 0
  -- rule: A bomb or a mine whose thrower left its level for another level of the mission, and
  --   lives, blows for him: the blast remembers him and reaches with his level (made_for_left_owner,
  --   design 6.4); otherwise with its owner's level, its own when the thrower is dead (above).
  -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
  -- tests: MissionBelongings.a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead
  -- tests: EffectMorePaths.effect_batch3_bomb_owner_dead_fallback_path
  blast.level = made_for_left_owner(blast, self) or self:owner().level
  blast.ani_type = C.ANI_EXPLODE
  blast:center_on(self)
  blast.damage = self:damage()
  return true
end

-- explosion_on_death: the blast proper. Everything in range is
-- shoved away from the centre and struck — the owner at quarter damage,
-- allies at half, everyone else in full.
local function explosion_on_death(self)
  -- rule: A bomb (or blast) whose thrower is gone or dead becomes its own owner.
  -- tests: EffectMorePaths.effect_batch3_bomb_owner_dead_fallback_path
  -- tests: KitElemental.an_unmarked_ownerless_blast_hits_its_own_colour_in_full
  -- tests: parity:effect_explosion_ally_tier_scen99, parity:effect_explosion_range_scen99
  if not self:owner() or self:owner():dead() ~= 0 then
    self:set_owner(self)
  end
  local range = compute_explosion_range(self:owner().level,
                                        self:skip_exit())
  local nearby, nearby_count = og.find_in_range("ob", 15 + range, self)

  -- DamageTile goes out as an event (the sim never touches the screen).
  og.emit_event(C.EVENT_DAMAGE_TILE,
                self:xpos() + self:sizex() // 2,
                self:ypos() + self:sizey() // 2)
  -- rule: A blast always scorches the tile under its centre (EVENT_DAMAGE_TILE) even when no object
  --   is in reach; with nothing in reach it hurts nothing and answers 'not handled'.
  -- tests: EffectMorePaths.effect_death_explosion_shoves_nearby_targets
  -- tests: EffectAct.effect_death_explosion_blasts_only_inside_its_radius
  -- tests: SemLibsBomb.a_blast_with_nobody_in_reach_scorches_its_centre_and_answers_false
  if nearby_count < 1 then
    return false
  end

  -- Classic, the side a blast halves on is its live owner's; one who left the
  -- blast's level for another level of the mission is read there, once.
  local left_side = nil
  -- rule: Classic (Gameplay Fixes off), a blast whose owner left its level for another level of the
  --   mission, and lives, halves on his side as if he stood here (design 6.4); with the setting on
  --   the blast's own colour decides (below), and no side is read.
  -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
  -- tests: SemLibsBomb.a_blast_halves_on_the_colour_it_wears_with_the_setting_on
  if not gf.on() then
    left_side = left_owner_side(self)
  end

  -- plumbing: iterates the finder's result; rules below
  for i = 1, #nearby do
    local w = nearby[i]
    -- rule: A blast shoves and strikes only live walkers, weapons and generators: treasure and
    --   effects are never blown about and the dead are left alone. A 'magical' blast
    --   (skip_exit > 0) never touches its own owner at all: no shove, no quarter damage.
    -- tests: EffectMorePaths.effect_death_explosion_shoves_nearby_targets
    -- tests: PackLuaExplosion.a_blast_throws_even_an_invulnerable_bystander_clear
    -- tests: SemLibsBomb.a_blast_leaves_treasure_effects_and_the_dead_alone
    -- tests: PackLuaExplosion.a_skip_exit_blast_leaves_its_owner_alone_entirely
    -- tests: PackLuaExplosion.a_blast_softens_but_does_not_spare_its_own_side
    -- tests: parity:effect_bomb_bystander_scen99
    if w and w:dead() == 0
        and w:order() ~= C.ORDER_TREASURE
        and w:order() ~= C.ORDER_FX
        and (self:skip_exit() == 0
             or w ~= self:owner()) then
      --shove the target
      local dx = og.sign(w:xpos() - self:xpos())
      local dy = og.sign(w:ypos() - self:ypos())
      -- Set the distance to 'shove' by explosion
      local shove = og.min(2 + self:owner().level // 15, 8)
      w:s_force_command(C.COMMAND_WALK, shove, dx, dy)
      -- Damage (attack) the object
      -- rule: A blast strikes its owner at a quarter (known by who he is). With Gameplay Fixes AZ (#502, #533)
      --   it halves on its own side (walker:sides_friendly: what wears its colour), so a dead or charmed
      --   thrower's blast still softens on his side; classic, the owner's live allies, the side of a
      --   live owner who left its level (design 6.4) and a SUPERNOVA's colour.
      -- tests: PackLuaExplosion.a_blast_softens_but_does_not_spare_its_own_side, parity:effect_explosion_ally_tier_scen99
      -- tests: KitElemental.an_unmarked_ownerless_blast_hits_its_own_colour_in_full, KitElemental.supernova_spends_all_health_blasts_a_ring_and_the_starburst_follows
      -- tests: SemLibsBomb.a_blast_halves_on_the_colour_it_wears_with_the_setting_on, SemLibsBomb.a_dying_tents_blasts_halve_on_the_tents_colour_only_with_the_setting_on, parity:thief_bomb_charmed_thrower_fixes_scen99
      -- tests: MissionBelongings.a_thiefs_bomb_left_at_a_stair_blows_with_his_reach_while_he_lives_below
      -- tests: MissionBelongings.a_thiefs_bomb_left_behind_blows_with_its_own_reach_when_he_is_dead
      if w == self:owner() then
        local full_damage = self:damage()
        -- shim kept: damage is a C++ float: the quarter cut rounds through float.
        self.damage = og.fdiv(full_damage, 4.0)
        self:attack(w)
        self.damage = full_damage
      elseif gf.on() and self:sides_friendly(w)
          or not gf.on()
             and (self:owner():dead() == 0
                  and self:owner():is_friendly(w)
                  or fights_for(w, left_side)
                  or (self:kit_state() & C.KIT_NOVA) ~= 0
                     and w:team_num() == self:team_num()) then
        local full_damage = self:damage()
        -- shim kept: damage is a C++ float: the half cut rounds through float.
        self.damage = og.fdiv(full_damage, 2.0)
        self:attack(w)
        self.damage = full_damage
      else
        self:attack(w)
      end
    end
  end
  return true
end

-- The declarations that reference this module (packs/core/families/):
--   core:bomb       on_death = bomb.bomb_on_death
--   core:explosion  on_death = bomb.explosion_on_death
-- (lib/effect_mine.lua and lib/weapon_projectiles.lua call made_for_left_owner)
return {
  bomb_on_death = bomb_on_death,
  explosion_on_death = explosion_on_death,
  made_for_left_owner = made_for_left_owner,
}
