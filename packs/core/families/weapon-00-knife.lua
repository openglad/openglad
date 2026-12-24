-- core:knife — the weapon declaration, behavior in lib/weapon_knife.lua (cookbook: docs/lua-classpacks-design.md §3).

local knife = og.use("weapon_knife")

og.family("weapon", {
  id = "core:knife",
  wire_id = 0,
  name = "KNIFE",
  fire_sound = 10,
  skip_sit_notify = false,
  is_auto_attackable = false,
  flags = {},
  init_lifetime = 0,
  init_ani_type = 0,
  vz = 0.35,
  gravity = 0.05,
  sprite = og.NIL,
  glyph = "'",
  glyph_ascii = "'",
  glyph_color = "white",
  glyph_bold = false,
  glyph_transparent = false,
  radar_color = "none",
  radar_jitter = 0,

  on_death = knife.on_death,
  on_owner_leaves_level = knife.on_owner_leaves_level,
})
