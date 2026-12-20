-- core:wave3 — the weapon declaration (cookbook: docs/lua-classpacks-design.md §3).

og.family("weapon", {
  id = "core:wave3",
  wire_id = 15,
  name = "WAVE3",
  fire_sound = 10,
  skip_sit_notify = false,
  is_auto_attackable = false,
  flags = { "FLYING", "IMMORTAL", "NO_COLLIDE", "PHANTOM", "MAGICAL" },
  init_lifetime = 0,
  init_ani_type = 0,
  vz = 0,
  gravity = 0,
  sprite = og.NIL,
  glyph = "≈",
  glyph_ascii = "~",
  glyph_color = "cyan",
  glyph_bold = true,
  glyph_transparent = false,
  radar_color = "none",
  radar_jitter = 0,
})
