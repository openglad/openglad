-- core:fire_arrow + core:boulder — explode on death when armed (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.

local C, gf = og.C, og.use("gameplay_fixes")
local bomb = og.use("effect_bomb")
local FX_EXPLOSION = assert(og.family_id("fx", "core:explosion"))

local function explode_on_death(self)
  -- rule: A fire arrow or boulder explodes on death only when armed (skip_exit set by the firing
  --   special); an unarmed one just dies silently.
  -- tests: WeapBehavior.weap_death_fire_arrow_exploding
  -- tests: WeapBehavior.weap_death_fire_arrow_no_explode, WeapBehavior.weap_death_boulder_exploding
  if self:skip_exit() == 0 then
    return false  -- skip_exit means we're supposed to explode :)
  end
  local owner = self:owner()
  -- rule: An exploding projectile whose shooter is gone or dead credits the explosion to the
  --   projectile itself: the explosion's owner is the projectile and its level is the projectile's
  --   own level, not the dead shooter's.
  -- tests: WeapBehavior.weap_death_fire_arrow_exploding
  -- tests: SemLibsProjectiles.an_explosion_whose_shooter_is_dead_or_gone_is_credited_to_the_projectile
  if not owner or owner:dead() ~= 0 then
    self:set_owner(self)
  end
  local explosion = og.add_ob("fx", FX_EXPLOSION)
  -- plumbing: add_ob('fx', core:explosion) failure guard ('failsafe').
  if not explosion then
    return false  -- failsafe
  end
  og.emit_positional_sound(self, C.SOUND_EXPLODE)
  gf.made_by(explosion, self:owner(), self)  -- with the setting on it wears the fire arrow's or the boulder's colour (Gameplay Fixes AZ)
  explosion.hp = 0
  -- rule: An exploding shot whose shooter left its level for another level of the mission, and
  --   lives, blows for him: the explosion remembers him (its kills pay him) and reaches with his
  --   level (effect_bomb.made_for_left_owner, design 6.4); otherwise with its owner's level, the
  --   projectile's own when the shooter is dead or gone (above).
  -- tests: MissionBelongings.an_archers_exploding_bolt_left_behind_blows_with_his_reach_and_pays_him
  -- tests: WeapBehavior.weap_death_fire_arrow_exploding
  -- tests: SemLibsProjectiles.an_explosion_whose_shooter_is_dead_or_gone_is_credited_to_the_projectile
  explosion.level = bomb.made_for_left_owner(explosion, self) or self:owner().level
  explosion.ani_type = C.ANI_EXPLODE
  explosion:center_on(self)
  -- damage is a C++ float: per-op rounding.
  explosion.damage = og.fmul(self:damage(), 2.0)
  return true
end

-- The declarations that reference this module (packs/core/families/):
--   core:fire_arrow  on_death = projectiles.explode_on_death
--   core:boulder     on_death = projectiles.explode_on_death
return {
  explode_on_death = explode_on_death,
}
