-- core lib: gates — the predicates every bot gate is built from (cookbook: docs/lua-classpacks-design.md §3).
-- Copyright (C) 1995-2002 FSGames; ported by Sean Ford and Yan Shosh.
--
-- DRAW-ORDER DISCIPLINE (docs/gameplay-fixes.md, "Bots"): with the Gameplay
-- Fixes setting on, every draw the classic bot makes is still made, in the
-- same order. So:
--   1. Nothing here draws: no og.rand, no og.find_near_foe /
--      og.find_nearest_foe / og.check_special_ai_distance (find_near_foe
--      rolls rng(invisibility_left / 20) per cloaked candidate), no loud
--      og.query_passable or s_forward_blocked() (eat, latch, open, swing);
--      s_forward_blocked(true), og.quiet_passable, fire_pad_clear (strict too) and pad_room are ours: no draw, no change.
--   2. A family whose classic gate acquires a foe (ai.foe_within,
--      ai.foe_in_window) calls it FIRST through G.with_classic, on both
--      values of the setting, and tests after.
--   3. The engine draws the Shift coin before the hook (living.cpp:604); a gate
--      that picks an arm sets it AFTER (set_shifter_down), and only an arm
--      G.can_pay allows: setting off, nothing re-checks; on, fix AB holds unpaid.
--   4. No og.tuning here: a gate runs on every fifth act tick and on every
--      hit, and a tuning read there costs instructions (lib/ai.lua). The
--      families pass numbers in.
-- Nothing here writes a walker field.

local C = og.C
local gf = og.use("gameplay_fixes")

local M = {}

-- A melee blow lands across a gap of at most 5 px on each axis (the 6 px
-- weapon box sits 1 px outside the attacker and collide() moves the other
-- body's near edge in by 1 px: walker.cpp, obmap.cpp). The same at every level.
M.BLOW_GAP = 5
-- A scan radius that holds every pair at blows: the widest body is the
-- 25 x 29 tower, 29 + 5 = 34 per axis, 68 Manhattan.
M.BLOW_SCAN = 80
-- A scan radius above the longest flight a ring throws (a level-16 hero's
-- fire arrow goes about 200 px straight).
M.RING_SCAN = 400
-- "Everywhere": the mage's freeze cue scans the whole map.
M.FAR = 30000
-- A bolt whose lastx / lasty the cast sets to +-1 after the fire (WARP
-- SPACE's ring, mage.lua) moves one pixel a tick on every heading: its step
-- is 1 and a straight heading does not scale it. No fired weapon of the
-- table has a step of 1 (gloader.cpp).
M.UNIT_STEP = 1

function M.living(w)
  return w:order() == C.ORDER_LIVING
end

-- The living foes within range px (Manhattan between top-left corners, the
-- finder's own compare; it already skips the dead, the dormant and the
-- hidden), on the caster's floor when floor_only. A generator is never one.
function M.living_foes(self, range, floor_only)
  local found = og.find_foes_in_range("ob", range, self)
  local out = {}
  local floor = self:floor()
  -- rule: A bot gate's 'foes' are living bodies only (a generator the finder counts as a foe is
  --   never one), within the finder's Manhattan range between top-left corners (inclusive), and,
  --   when asked, only those on the caster's own floor.
  -- tests: BotGatesLib.living_foes_skips_generators
  for i = 1, #found do
    local w = found[i]
    -- rule: A bot gate's 'foes' are living bodies only (a generator the finder counts as a foe is
    --   never one), within the finder's Manhattan range between top-left corners (inclusive), and,
    --   when asked, only those on the caster's own floor.
    -- tests: BotGatesLib.living_foes_skips_generators
    if w:order() == C.ORDER_LIVING then
      -- rule: A bot gate's 'foes' are living bodies only (a generator the finder counts as a foe is
      --   never one), within the finder's Manhattan range between top-left corners (inclusive),
      --   and, when asked, only those on the caster's own floor.
      -- tests: BotGatesLib.living_foes_skips_generators
      if not floor_only or w:floor() == floor then
        out[#out + 1] = w
      end
    end
  end
  return out
end

-- "At least n living foes within range": the one check most gates are.
-- rule: 'At least n foes (allies) within range' is an inclusive count of LIVING bodies only
--   (living_foes / allies, above / below): exactly n passes, a generator never
--   counts. Contrast below (targets_within), which counts generators.
-- tests: BotGatesLib.targets_within_counts_a_generator
-- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
function M.foes_within(self, n, range, floor_only)
  return #M.living_foes(self, range, floor_only) >= n
end

-- "At least n bodies the finder counts as foes", generators included: for a
-- cast that acts on a generator (WHIRLWIND strikes it, HOWL stuns it; fix K).
-- rule: 'At least n targets within range' counts everything the finder counts as a foe, generators
--   INCLUDED (fix K: WHIRLWIND strikes a tent, HOWL stuns one), inclusive of n and of the range
--   (Manhattan between top-left corners). Consumed by living-14-orc.lua,
--   living-00-soldier.lua and kit_captain.lua (a stunned tent is the point).
-- tests: BotGatesLib.targets_within_counts_a_generator
function M.targets_within(self, n, range)
  local _, count = og.find_foes_in_range("ob", range, self)
  return count >= n
end

-- The nearest living foe within range, a tie to list order; never assigns
-- self.foe (that is the classic acquisition's job, and it draws).
function M.nearest_living_foe(self, range, floor_only)
  local foes = M.living_foes(self, range, floor_only)
  local best = nil
  local best_dist = 0
  -- rule: The nearest living foe in range is the one at the smallest finder distance; a tie goes to
  --   the one the object list holds first; a nearer generator is passed over; the gate never
  --   assigns self.foe.
  -- tests: BotGatesLib.nearest_living_foe_ties_to_list_order
  for i = 1, #foes do
    local dist = self:distance_to_ob(foes[i])
    -- rule: The nearest living foe in range is the one at the smallest finder distance.
    -- tests: BotGatesLib.nearest_living_foe_ties_to_list_order
    if best == nil or dist < best_dist then
      best = foes[i]
      best_dist = dist
    end
  end
  return best
end

-- The living friends within range; the finder skips the caller itself.
function M.allies(self, range)
  local found = og.find_friends_in_range("ob", range, self)
  local out = {}
  -- rule: A bot's 'allies' are living friends in range, never the caster itself and never a
  --   friendly generator. (The finder og.find_friends_in_range is already Living-only and skips the
  --   caller, game_world.cpp; the ORDER_LIVING filter here is belt-and-braces, so a
  --   friendly generator is excluded by both.)
  -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
  for i = 1, #found do
    -- rule: A bot's 'allies' are living friends in range, never the caster itself and never a
    --   friendly generator.
    -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
    if found[i]:order() == C.ORDER_LIVING then
      out[#out + 1] = found[i]
    end
  end
  return out
end

function M.allies_within(self, n, range)
  return #M.allies(self, range) >= n
end

-- The edge-to-edge gap between the bodies of a and b on each axis (negative
-- where the boxes overlap). Positions and sizes are METHOD calls: `a.xpos`
-- is the method itself, never a number.
function M.gap(a, b)
  local gap_x = og.max(b:xpos() - (a:xpos() + a:sizex()),
                       a:xpos() - (b:xpos() + b:sizex()))
  local gap_y = og.max(b:ypos() - (a:ypos() + a:sizey()),
                       a:ypos() - (b:ypos() + b:sizey()))
  return gap_x, gap_y
end

-- Within a blow: both gaps at most BLOW_GAP.
function M.at_blows(a, b)
  local gap_x, gap_y = M.gap(a, b)
  -- rule: Two bodies are at blows (a melee swing connects) when the edge-to-edge gap is at most 5
  --   px on BOTH axes.
  -- tests: BotGatesLib.at_blows_gap_five_in_six_out
  return gap_x <= M.BLOW_GAP and gap_y <= M.BLOW_GAP
end

-- The living foes at blows with the caster.
function M.foes_at_blows(self)
  local foes = M.living_foes(self, M.BLOW_SCAN, false)
  local out = {}
  -- rule: The foes at blows with the caster are the living foes within a blow on both axes; a
  --   friend at blows is not one.
  -- tests: BotGatesLib.at_blows_gap_five_in_six_out
  for i = 1, #foes do
    -- rule: The foes at blows with the caster are the living foes within a blow on both axes; a
    --   friend at blows is not one.
    -- tests: BotGatesLib.at_blows_gap_five_in_six_out
    if M.at_blows(self, foes[i]) then
      out[#out + 1] = foes[i]
    end
  end
  return out
end

-- The allies' fight: how many living foes are at blows with an ally other
-- than the caster (foe-major: a foe at blows with two allies counts once),
-- and whether such an ally is under a quarter of its health. FREEZE TIME's
-- cue; the body of the former mage.lua freeze_wanted.
function M.allies_fight(self)
  local allies = M.allies(self, M.FAR)
  local foes = M.living_foes(self, M.FAR, false)
  local engaged = 0
  local hurt = false
  -- rule: The allies' fight (FREEZE TIME's cue): count each living foe at blows with any ally other
  --   than the caster once (foe-major), and report whether any such engaged ally is under a quarter
  --   of its health.
  -- tests: BotGatesLib.allies_fight_counts_a_foe_once
  for i = 1, #foes do
    local near = false
    -- rule: The allies' fight (FREEZE TIME's cue).
    -- tests: BotGatesLib.allies_fight_counts_a_foe_once
    for j = 1, #allies do
      local ally = allies[j]
      -- rule: The allies' fight (FREEZE TIME's cue).
      -- tests: BotGatesLib.allies_fight_counts_a_foe_once
      if M.at_blows(ally, foes[i]) then
        near = true
        -- rule: The allies' fight (FREEZE TIME's cue).
        -- tests: BotGatesLib.allies_fight_counts_a_foe_once
        if ally.hp * 4 < ally.max_hp then
          hurt = true
        end
      end
    end
    -- rule: The allies' fight (FREEZE TIME's cue).
    -- tests: BotGatesLib.allies_fight_counts_a_foe_once
    if near then
      engaged = engaged + 1
    end
  end
  return engaged, hurt
end

-- An ally within range that has a living foe at blows with it: the ally
-- and that foe, or nil.
function M.ally_at_blows(self, range)
  local allies = M.allies(self, range)
  local foes = M.living_foes(self, range + M.BLOW_SCAN, false)
  -- rule: An ally within range that has a living foe at blows with it: the first such ally
  --   (ally-major list order) and that foe, else nil.
  -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
  for i = 1, #allies do
    -- rule: An ally within range that has a living foe at blows with it: the first such ally
    --   (ally-major list order) and that foe, else nil.
    -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
    for j = 1, #foes do
      -- rule: An ally within range that has a living foe at blows with it: the first such ally
      --   (ally-major list order) and that foe, else nil.
      -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
      if M.at_blows(allies[i], foes[j]) then
        return allies[i], foes[j]
      end
    end
  end
  return nil
end

-- The living foes within range that are hunting the caster (their foe is
-- self); the first of them, or nil, from hunted_by.
function M.hunters(self, range)
  local foes = M.living_foes(self, range, false)
  local out = {}
  -- rule: The foes hunting the caster are the living foes in range whose current foe is the caster;
  --   hunted_by answers the first in list order.
  -- tests: BotGatesLib.hunters_are_the_foes_whose_foe_is_the_caster
  for i = 1, #foes do
    -- rule: The foes hunting the caster are the living foes in range whose current foe is the
    --   caster; hunted_by answers the first in list order.
    -- tests: BotGatesLib.hunters_are_the_foes_whose_foe_is_the_caster
    if foes[i]:foe() == self then
      out[#out + 1] = foes[i]
    end
  end
  return out
end

function M.hunted_by(self, range)
  return M.hunters(self, range)[1]
end

-- An ally within range below its maximum health.
function M.hurt_ally(self, range)
  local allies = M.allies(self, range)
  -- rule: A hurt ally is the first living ally in range below its maximum health.
  -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
  for i = 1, #allies do
    -- rule: A hurt ally is the first living ally in range below its maximum health.
    -- tests: BotGatesLib.allies_hurt_ally_and_ally_at_blows
    if allies[i].hp < allies[i].max_hp then
      return allies[i]
    end
  end
  return nil
end

-- hp below num/den of max_hp. hp and max_hp are C++ floats: one float
-- multiply each side keeps the comparison free of decimal fractions.
-- rule: A bot gate's 'hurt below a fraction' test is strict: a body at exactly num/den of its max
--   hp is NOT below it; the comparison is two C++ float products (hp*den vs max*num), no decimal
--   fraction. Consumed by kit_skeleton.lua/686/709, living-17-archmage.lua/242,
--   living-14-orc.lua gates, which rely on this boundary.
-- tests: BotGatesLib.hp_below_centre_and_heading_to
function M.hp_below(w, num, den)
  return og.fmul(w.hp, den) < og.fmul(w.max_hp, num)
end

-- rule: The heading from a caster to a target is the engine facing of the centre-to-centre vector,
--   each centre the top-left plus half the size floored (integer division). Every 'faces / fan
--   covers / in flight' gate reads it.
-- tests: BotGatesLib.hp_below_centre_and_heading_to
function M.centre(w)
  return w:xpos() + w:sizex() // 2, w:ypos() + w:sizey() // 2
end

-- The engine facing from the caster's centre to the target's.
function M.heading_to(self, target)
  local sx, sy = M.centre(self)
  local tx, ty = M.centre(target)
  return self:facing(tx - sx, ty - sy)
end

-- Where a fired weapon leaves: facing(lastx, lasty), NOT curdir (walker.cpp
-- fire; at spawn lastx = lasty = 0 and facing(0, 0) is FACE_UP). lastx and
-- lasty are C++ floats; the facing binding takes integers and the C++
-- narrows a float to short by truncation.
-- rule: Where a fired weapon leaves is facing(lastx, lasty), not curdir: at spawn lastx = lasty = 0
--   and facing(0, 0) is FACE_UP (while curdir is DOWN); a fractional aim is truncated toward zero
--   first, so lastx -0.5 reads as 0 and the heading is UP.
-- tests: BotGatesLib.fire_heading_is_up_at_spawn_and_follows_lastx_lasty
-- tests: BotGatesLib.faces_aimed_at_and_fan_faces_read_the_fire_heading
function M.fire_heading(self)
  return self:facing(og.trunc(self:lastx()), og.trunc(self:lasty()))
end

-- The caster has a heading at all: walk(0, 0) and a rush along (0, 0) move
-- nothing.
function M.has_heading(self)
  -- rule: A walker has a heading only once it has an aim (lastx or lasty non-zero); a fresh spawn
  --   has none and a rush would go nowhere.
  -- tests: BotGatesLib.has_heading_is_false_at_spawn
  return self:lastx() ~= 0.0 or self:lasty() ~= 0.0
end

-- The caster's fired weapon would leave toward the target.
function M.faces(self, target)
  return M.heading_to(self, target) == M.fire_heading(self)
end

-- The caster has a heading and it is toward the target (CHARGE's rush).
function M.aimed_at(self, target)
  -- rule: A caster is aimed at a target (CHARGE's rush) only when it has a heading AND its fire
  --   heading points at the target.
  -- tests: BotGatesLib.faces_aimed_at_and_fan_faces_read_the_fire_heading
  return M.has_heading(self) and M.faces(self, target)
end

-- The heading to the target is `facing` (0 .. 7) or one of its two
-- neighbours: the three lines a fan of knives flies along or a bone wall
-- rises across. The kit passes the facing its own cast uses.
function M.fan_covers(self, facing, target)
  local h = M.heading_to(self, target)
  -- rule: A fan (three knives, a bone wall) covers the facing it is cast along and its two
  --   neighbouring headings, wrapping round 0/7.
  -- tests: BotGatesLib.fan_covers_takes_the_facing_the_kit_passes
  -- tests: BotGatesLib.faces_aimed_at_and_fan_faces_read_the_fire_heading
  return h == facing
      or h == og.mod(facing + 1, 8)
      or h == og.mod(facing + 7, 8)
end

-- The target is on the fire heading or one of its two neighbours (a fan).
function M.fan_faces(self, target)
  return M.fan_covers(self, M.fire_heading(self), target)
end

local function straight(heading)
  -- rule: A fired weapon's flight is longer on the four straight headings than on diagonals (the
  --   engine's 309/256 range and 362/256 step scaling apply only there).
  -- tests: BotGatesLib.flight_px_matches_the_engine
  -- tests: GameplayFixesBots.elemental_starburst_wants_a_crowd_or_a_foe_behind
  -- tests: SemGatesProbe.a_shot_flies_further_on_all_four_straight_headings_than_on_a_diagonal
  return heading == C.FACE_UP
      or heading == C.FACE_RIGHT
      or heading == C.FACE_DOWN
      or heading == C.FACE_LEFT
end

-- How far a fired weapon (table step / los) goes PER AXIS from this caster
-- along heading, as walker::configure_weapon_profile_base shapes it: a hero
-- adds strength / 23 + dexterity / 31 to los, every caster adds level / 3,
-- and on the four straight headings los is scaled by 309 / 256 (integer)
-- and the step by 362 / 256 (float; never a UNIT_STEP). A volley's los multiplier (los_num /
-- los_den) and an additive los bonus (los_add) are applied after, as the
-- casts apply them to the fired bolt. The bolt's first walk only turns it,
-- so los - 1 steps move. The product is a C++ float: truncated.
function M.flight_px(self, step, los, heading, los_num, los_den, los_add)
  local steps = los
  -- rule: How far a fired weapon flies per axis: a hero adds strength/23 + dexterity/31 to the
  --   range, every caster adds level/3, straight headings scale range by 309/256 and step by
  --   362/256 (except a 1 px/tick bolt), then a volley's multiplier and an additive bonus apply;
  --   los-1 steps move.
  -- tests: BotGatesLib.flight_px_matches_the_engine
  -- tests: BotGatesLib.in_flight_takes_the_elf_multiplier_and_the_mage_add
  if self:has_guy() then
    steps = steps + self:g_strength() // 23 + self:g_dexterity() // 31
  end
  steps = steps + self.level // 3
  local px = step
  if straight(heading) then
    steps = steps * 309 // 256
    -- rule: How far a fired weapon flies per axis. Here: `step ~= M.UNIT_STEP`.
    -- tests: BotGatesLib.flight_px_matches_the_engine
    -- tests: BotGatesLib.in_flight_takes_the_elf_multiplier_and_the_mage_add
    if step ~= M.UNIT_STEP then
      px = og.fdiv(og.fmul(step, 362), 256)
    end
  end
  if los_num then
    steps = steps * los_num // los_den
  end
  if los_add then
    steps = steps + los_add
  end
  return og.trunc(og.fmul(steps - 1, px))
end

-- The target is within the weapon's flight along the heading to it: the
-- edge gap on the dominant axis is at most the reach (the bolt starts just
-- outside the caster's body and stops at the target's edge).
-- rule: A target is within a fired weapon's flight when the edge-to-edge gap on the DOMINANT axis
--   is at most the reach along the heading to it (flight_px, above), inclusive; it is not a
--   corner-to-corner or Manhattan distance. The elf multiplier and the mage's ring add flow through
--   flight_px.
-- tests: BotGatesLib.in_flight_measures_the_edge_gap
-- tests: BotGatesLib.in_flight_takes_the_elf_multiplier_and_the_mage_add
function M.in_flight(self, target, step, los, los_num, los_den, los_add)
  local heading = M.heading_to(self, target)
  local reach = M.flight_px(self, step, los, heading, los_num, los_den, los_add)
  local gap_x, gap_y = M.gap(self, target)
  return og.max(gap_x, gap_y) <= reach
end

-- A ring (the same bolt along all eight headings) pays where one bolt would
-- not: at least two living foes in its flight (each along its own heading),
-- or exactly one the caster does not face.
function M.ring_pays(self, step, los, los_add)
  local foes = M.living_foes(self, M.RING_SCAN, false)
  local in_ring, unfaced = 0, false
  -- rule: A ring cast (one bolt on all eight headings) pays over a single bolt only when two or
  --   more living foes are in its flight, or exactly one that the caster does not already face.
  -- tests: BotGatesLib.ring_pays_two_in_or_one_unfaced
  for i = 1, #foes do
    -- rule: A ring cast (one bolt on all eight headings) pays over a single bolt only when two or
    --   more living foes are in its flight, or exactly one that the caster does not already face.
    -- tests: BotGatesLib.ring_pays_two_in_or_one_unfaced
    if M.in_flight(self, foes[i], step, los, nil, nil, los_add) then
      in_ring = in_ring + 1
      -- rule: A ring cast (one bolt on all eight headings) pays over a single bolt only when two or
      --   more living foes are in its flight, or exactly one that the caster does not already face.
      -- tests: BotGatesLib.ring_pays_two_in_or_one_unfaced
      if not M.faces(self, foes[i]) then
        unfaced = true
      end
    end
  end
  if in_ring >= 2 then
    return true
  end
  return in_ring == 1 and unfaced
end

-- The explosion's reach: find_in_range(15 + min(4 * level, 96)).
-- rule: An explosion's reach is 15 + 4*level capped at 96 (no floor): 19 px at level 1, rising 4 px
--   a level, capped 111 px from level 24 (the explosion's own find_in_range).
-- tests: BotGatesLib.blast_reach_is_the_explosions
function M.blast_reach(level)
  return 15 + og.min(level * 4, 96)
end

-- No ally of the CASTER within reach of the blast's centre (Manhattan, as
-- the blast measures), and, when check_self, the caster not in it either.
-- find_friends_in_range answers friends of the body it is given, so the
-- caster's allies are scanned around the caster and sifted by their
-- distance to the centre; the centre may be a foe.
function M.blast_clear(self, centre, reach, check_self)
  -- rule: A blast cast is clear when no living ally of the CASTER stands within the blast's reach
  --   of its centre (the centre's own friends do not count), and, if asked, the caster itself is
  --   outside it.
  -- tests: BotGatesLib.blast_clear_sees_the_casters_allies_around_a_foe
  if check_self and centre ~= self
      and self:distance_to_ob(centre) <= reach then
    return false
  end
  local scan = reach
  if centre ~= self then
    scan = scan + self:distance_to_ob(centre)
  end
  local allies = M.allies(self, scan)
  for i = 1, #allies do
    -- rule: A blast cast is clear when no living ally of the CASTER stands within the blast's reach
    --   of its centre (the centre's own friends do not count), and, if asked, the caster itself is
    --   outside it.
    -- tests: BotGatesLib.blast_clear_sees_the_casters_allies_around_a_foe
    if centre:distance_to_ob(allies[i]) <= reach then
      return false
    end
  end
  return true
end

-- The live objects of `order` / `family` the caster owns: count, and the
-- first one. An FX or living order scans og.oblist() (effects and summoned
-- livings live there); the weapon order scans the weapon list (the druid's
-- circle). The order is tested because family numbers collide across
-- orders (boomerang 7 is the faerie's number, cloud 8 the slime's).
function M.owned(self, order, family)
  local obs
  -- rule: A caster's own live summons are counted by order AND family (family numbers collide
  --   across orders), weapons from the weapon list and everything else from the object list; dead
  --   ones and others' do not count.
  -- tests: BotGatesLib.owned_tests_the_order
  -- tests: SemGatesProbe.owned_answers_zero_and_no_first_when_the_caster_owns_none
  if order == C.ORDER_WEAPON then
    obs = og.find_in_range("weap", M.FAR, self)
  else
    obs = og.oblist()
  end
  local count = 0
  local first = nil
  for i = 1, #obs do
    local ob = obs[i]
    -- rule: A caster's own live summons are counted by order AND family (family numbers collide
    --   across orders), weapons from the weapon list and everything else from the object list.
    -- tests: BotGatesLib.owned_tests_the_order
    -- tests: SemGatesProbe.owned_answers_zero_and_no_first_when_the_caster_owns_none
    if ob and ob:order() == order
        and ob:family() == family
        and ob:dead() == 0
        and ob:owner() == self then
      count = count + 1
      -- rule: A caster's own live summons are counted by order AND family (family numbers collide
      --   across orders), weapons from the weapon list and everything else from the object list.
      -- tests: BotGatesLib.owned_tests_the_order
      -- tests: SemGatesProbe.owned_answers_zero_and_no_first_when_the_caster_owns_none
      first = first or ob
    end
  end
  return count, first
end

-- A phantom of the caster's: a summoned living with max_hp 1.
function M.owned_phantom(self)
  local obs = og.oblist()
  -- rule: A phantom (SUMMON IMAGE) is a live living the caster owns whose max_hp is 1.
  -- tests: BotGatesLib.owned_phantom_wants_max_hp_one
  for i = 1, #obs do
    local ob = obs[i]
    -- rule: A phantom (SUMMON IMAGE) is a live living the caster owns whose max_hp is 1.
    -- tests: BotGatesLib.owned_phantom_wants_max_hp_one
    if ob and ob:order() == C.ORDER_LIVING
        and ob:dead() == 0
        and ob:owner() == self
        and ob.max_hp == 1 then
      return ob
    end
  end
  return nil
end

-- The stain find_nearest_blood returns (only ever on the caster's floor), by the meal's
-- compare: squared centre distance (the finder never answers beyond about 28 px of centre).
function M.corpse_underfoot(self, reach_sq)
  local blood = og.find_nearest_blood(self)
  -- rule: A corpse is underfoot when the nearest blood stain on the caster's floor (the finder
  --   answers no other floor and never beyond ~28 px of centre) is within the squared centre
  --   distance asked (inclusive).
  -- tests: BotGatesLib.corpse_underfoot_is_capped_by_the_finder
  if not blood then
    return nil
  end
  if self:distance_to_ob_center(blood) <= reach_sq then
    return blood
  end
  return nil
end

-- FACE_UP .. FACE_UP_LEFT as unit steps.
local STEP_X = { [0] = 0, 1, 1, 1, 0, -1, -1, -1 }
local STEP_Y = { [0] = -1, -1, 0, 1, 1, 1, 0, -1 }

-- The first of foes whose box, shrunk 1 px on every side as collide()
-- shrinks it, meets the box at (ax, ay) of size aw x ah (already shrunk);
-- collide() compares inclusively.
local function foe_meeting(foes, ax, ay, aw, ah)
  -- rule: Two bodies collide as the engine's collide() sees them: both boxes shrunk 1 px each side,
  --   compared inclusively; the first such foe in list order.
  -- tests: BotGatesLib.ahead_blocked_by_foe_mirrors_collide
  -- tests: BotGatesLib.rush_strikes_walks_the_charge_path
  for i = 1, #foes do
    local f = foes[i]
    local fx, fy = f:xpos() + 1, f:ypos() + 1
    local fw, fh = f:sizex() - 2, f:sizey() - 2
    -- rule: Two bodies collide as the engine's collide() sees them: both boxes shrunk 1 px each
    --   side, compared inclusively; the first such foe in list order.
    -- tests: BotGatesLib.ahead_blocked_by_foe_mirrors_collide
    -- tests: BotGatesLib.rush_strikes_walks_the_charge_path
    if ax <= fx + fw
        and ax + aw >= fx
        and ay <= fy + fh
        and ay + ah >= fy then
      return f
    end
  end
  return nil
end

-- A living foe within reach whose box meets the caster's box moved one
-- pixel along curdir (DISARM's forward_blocked steps CHECK_STEP_SIZE = 1
-- along curdir and asks query_passable, whose collide() shrinks both boxes
-- by 1 px on every side and compares inclusively). From positions alone.
function M.ahead_blocked_by_foe(self, reach)
  local d = self:curdir()
  -- rule: A foe blocks the caster's front when its box meets the caster's box moved one pixel along
  --   curdir (DISARM's probe), same floor, within reach; a caster parked on the curdir -1 sentinel
  --   (after FIRE ARROWS / WHIRLWIND) has no front.
  -- tests: BotGatesLib.ahead_blocked_by_foe_mirrors_collide
  if d < 0 or d > 7 then
    return nil
  end
  local ax = self:xpos() + STEP_X[d] + 1
  local ay = self:ypos() + STEP_Y[d] + 1
  local aw, ah = self:sizex() - 2, self:sizey() - 2
  return foe_meeting(M.living_foes(self, reach, true), ax, ay, aw, ah)
end

-- The living foe a rush along the caster's heading runs into. CHARGE
-- queues COMMAND_RUSH for three acts, and each act walks three steps of
-- stepsize px along trunc(lastx / stepsize), trunc(lasty / stepsize) (the
-- step soldier.lua's charge passes) and strikes and shoves the body it ran
-- into (stats.cpp). The first living foe whose box meets the caster's box
-- moved k such steps, k = 1 .. steps (collide()'s shrink), or nil; nil with
-- no heading, where the rush walks nowhere. A wall, an ally, a door or a
-- generator before the foe refuses, and so does a front the cast itself
-- finds blocked.
function M.rush_strikes(self, steps)
  -- The cast refuses PATH BLOCKED when the one-pixel step along curdir is
  -- blocked (a wall, any body, a door): the same question, asked quietly
  -- (Gameplay Fixes U); a foe already pressed against the front is a blow,
  -- not a charge.
  -- rule: CHARGE's rush (nine walksteps along the truncated aim) strikes the first living foe its
  --   path meets; it strikes nobody when its 1 px front is already blocked (PATH BLOCKED, Gameplay
  --   Fixes U, asked quietly), when it has no heading, or when a wall, ally, door or generator
  --   stops it earlier. Asking draws nothing and changes nothing.
  -- tests: BotGatesLib.rush_strikes_walks_the_charge_path, BotGatesLib.rush_strikes_stops_at_a_wall
  -- tests: BotGatesLib.pad_clear_and_the_front_probe_draw_nothing
  if self:s_forward_blocked(true) then
    return nil
  end
  local step = self:stepsize()
  local ux = og.trunc(og.fdiv(self:lastx(), step))
  local uy = og.trunc(og.fdiv(self:lasty(), step))
  if ux == 0 and uy == 0 then
    return nil
  end
  local span = og.max(og.max(ux, -ux), og.max(uy, -uy))
  local run = og.trunc(og.fmul(steps * span, step))
  local foes = M.living_foes(self, 2 * run + M.BLOW_SCAN, true)
  local aw, ah = self:sizex() - 2, self:sizey() - 2
  for k = 1, steps do
    local ax = self:xpos() + og.trunc(og.fmul(ux * k, step)) + 1
    local ay = self:ypos() + og.trunc(og.fmul(uy * k, step)) + 1
    local f = foe_meeting(foes, ax, ay, aw, ah)
    -- rule: CHARGE's rush (nine walksteps along the truncated aim) strikes the first living foe its
    --   path meets. Here: `f`.
    -- tests: BotGatesLib.rush_strikes_walks_the_charge_path
    -- tests: BotGatesLib.rush_strikes_stops_at_a_wall
    -- tests: BotGatesLib.pad_clear_and_the_front_probe_draw_nothing
    if f then
      return f
    end
    -- Nothing struck here: the rush must be able to stand here on its way.
    -- A wall, an ally, a door or a generator at this step stops it before
    -- any later foe (COMMAND_RUSH strikes whatever its walksteps bump into).
    -- rule: CHARGE's rush (nine walksteps along the truncated aim) strikes the first living foe its
    --   path meets. Here: `not og.quiet_passable`.
    -- tests: BotGatesLib.rush_strikes_walks_the_charge_path
    -- tests: BotGatesLib.rush_strikes_stops_at_a_wall
    -- tests: BotGatesLib.pad_clear_and_the_front_probe_draw_nothing
    if not og.quiet_passable(ax - 1, ay - 1, self) then
      return nil
    end
  end
  return nil
end

-- The pad fire() would place the caster's weapon on is clear: the weapon would fly
-- instead of meeting a wall, the map edge, a tree it cannot cross, a foe's body or a
-- generator there (walker:fire_pad_clear, the same spot and weapon rules, asked
-- quietly). A body of the caster's own team passes; so does an enemy grown tree or
-- shot in flight, and with the setting off an enemy door (on, a door is a no: Gameplay
-- Fixes BM), which fire() meets on 4 rolls in 10. Since fix BH every core rule that asks
-- a pad asks it the strict way (pad_clear_of_weapons, summon_pad_clear), which takes that
-- roll as lost, so its yes is a cast that leaves. `weapon`, optional: the weapon family
-- the cast fires when not the current one (EXPLODING BOLT's); a gate never does the swap.
function M.pad_clear(self, weapon)
  return self:fire_pad_clear(weapon)
end

-- pad_clear's question with an enemy weapon in flight or grown tree on the pad
-- in the way too (fix AV; setting off, a door too, and on a door is a no to both
-- questions, BM), which the quiet probe passes and fire() meets on 4 rolls in 10.
-- A rule may not draw that roll, so it takes it as lost (fire_pad_clear with
-- weapons_block). Own-team bodies still pass. Draws nothing.
function M.pad_clear_of_weapons(self, weapon)
  -- rule: The strict pad question is clear only when fire() would launch on any clash roll: no
  --   wall or map edge, no foe's body and no enemy weapon-order body (a weapon in flight, a door,
  --   a grown tree) on the pad; the caster's own team's bodies pass. Draws nothing.
  -- tests: GameplayFixesBots.elf_rocks_refuse_an_enemy_weapon_on_the_pad
  -- tests: QuietProbe.a_strict_pad_probe_takes_the_clash_roll_as_lost
  return self:fire_pad_clear(weapon, true)
end

-- A cast that fires its weapon and stands a summon where the weapon stands
-- (the druid's SUMMON FAERIE puts the faerie on the bolt's spot): the weapon's
-- pad is clear by the strict question (Gameplay Fixes BH), and the summoned
-- body, the caster's own, has room there (walker:pad_room: the cast's own
-- passability question, asked quietly with a detached body of that family,
-- never with the caster, #423). `order` is an order word ("living"). Draws nothing.
function M.summon_pad_clear(self, order, family, weapon)
  -- rule: A summon that stands where the caster's weapon stands pays only when the weapon's pad is
  --   clear by the strict question (fix BH: no enemy door, grown tree or shot in flight on it) and the
  --   summoned body has room on it (an ally passes the weapon but blocks the body); asked with the body, never with the caster. Draws nothing.
  -- tests: GameplayFixesBots.druid_faerie_refuses_a_pad_on_a_foe, GameplayFixesBots.druid_faerie_wants_room_where_the_bolt_stands
  -- tests: GameplayFixesBots.druid_faerie_wants_its_pad_clear_of_a_door_a_grown_tree_and_a_shot, BotGatesLib.summon_pad_clear_asks_the_weapons_pad_the_strict_way
  if not self:fire_pad_clear(weapon, true) then
    return false
  end
  return self:pad_room(order, family, weapon)
end

-- The bot can pay the slot, or its Shift arm when shifted, at the price the
-- engine gates the cast on and charges (walker:cast_cost, og::sim::cast_cost):
-- a slot out of play is priced out, a hidden or channelling walker's next
-- press is free, a priced alternate in play costs its own price, every other
-- press the slot's.
function M.can_pay(self, slot, shifted)
  -- rule: A bot can pay a slot (or its Shift arm while shifted) when its magic covers the price the
  --   engine charges for it (og::sim::cast_cost): the alternate's own price while shifted, the
  --   slot's when unshifted or when the alternate has none; 0 for a hidden or channelling
  --   walker's next press; never a slot out of play (#437).
  -- tests: BotGatesLib.can_pay_falls_back_to_the_slot_price_when_the_alternate_has_none
  -- tests: BotGatesLib.can_pay_reads_the_price_the_cast_charges
  return self.magicpoints >= self:cast_cost(slot, shifted)
end

-- The slot's rest is running (living_common gate_with_rest reads the same).
function M.resting(self, slot)
  -- rule: A slot is resting when the walker's rest clock is on that slot and still running.
  -- tests: BotGatesLib.resting_reads_the_slot_and_the_clock
  return self:special_rest_slot() == slot and self:special_rest_left() > 0
end

-- TELEPORT MARKER pays for a bot when it will come back here: no marker of
-- its own stands yet, a hero has the INT the cast asks, and half of what
-- is left after the slot's price (the marker's surcharge) still leaves the
-- price of next_slot, so marking does not cost the bot its fighting special.
function M.marker_pays(self, fx_marker, next_slot, int_req)
  -- rule: TELEPORT MARKER pays for a bot only when no marker of its own stands, a hero has the INT
  --   the cast asks, and half the magic left after the slot's price still covers the next slot's
  --   price.
  -- tests: BotGatesLib.marker_pays_once_and_only_when_funded
  if self:has_guy() and self:g_intelligence() < int_req then
    return false
  end
  local count = M.owned(self, C.ORDER_FX, fx_marker)
  if count > 0 then
    return false
  end
  local spare = og.trunc(og.fsub(self.magicpoints,
                                 self:s_special_cost(self:current_special())))
  return og.div(spare, 2) >= self:s_special_cost(next_slot)
end

-- The combinator every family with a classic foe-acquiring gate uses:
-- `classic` runs first on both values (its draws and its foe assignment
-- are the classic bot's); with the setting off its answer stands; with it
-- on `fixed(self, classic_answer)` decides.
function M.with_classic(classic, fixed)
  return function(self)
    local classic_answer = classic(self)
    -- rule: A family whose classic gate acquires a foe always runs that classic gate first (same
    --   draws, same foe on both settings); with Gameplay Fixes off its answer stands, with it on
    --   the fixed rule decides, seeing the classic answer.
    -- tests: BotGatesLib.with_classic_calls_classic_first_on_both_values
    if not gf.on() then
      return classic_answer
    end
    return fixed(self, classic_answer)
  end
end

-- The walkers of `list` that stand on `floor`, in list order, as a new
-- array. The finders are floor-blind by design; a rule whose cast acts on
-- one floor asks this of what they found. Nothing is drawn.
function M.on_floor(list, floor)
  local out = {}
  -- rule: on_floor keeps, in list order, the walkers of a list that stand on the floor asked, and
  --   only those; it draws nothing.
  -- tests: BotGatesLib.on_floor_keeps_only_the_floor_asked_in_list_order
  for i = 1, #list do
    -- rule: on_floor keeps, in list order, the walkers of a list that stand on the floor asked, and
    --   only those; it draws nothing.
    -- tests: BotGatesLib.on_floor_keeps_only_the_floor_asked_in_list_order
    if list[i]:floor() == floor then
      out[#out + 1] = list[i]
    end
  end
  return out
end

return M
