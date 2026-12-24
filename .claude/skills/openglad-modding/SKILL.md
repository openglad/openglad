---
name: openglad-modding
description: Writing, testing, and shipping OpenGlad class packs and level scripts (Lua mods — new classes, scripted objects, custom specials, per-level hooks). Use whenever the task creates or modifies anything under packs/, touches og.* Lua APIs, adds families/weapons/effects/treasures, or debugs pack loading/dispatch/determinism.
---

# OpenGlad Modding (Class Packs + Level Scripts)

Everything mod-related is Lua in a pack — never native code. This file
is the **playbook**: how to build, stage, test, and prove a mod. The three
reference documents, in reading order for any non-trivial task:

1. `docs/lua-classpacks-design.md` — architecture and pack format. **§3
   Determinism Cookbook (R1–R10) is non-negotiable law** for anything that
   runs inside the sim, except that R1–R3 are core pack only; §4 is the
   declaration schema.
2. `docs/modding/api-reference.md` — every `og.*` function, walker/stats/guy
   method, property, constant, and hook signature, plus a guided tour of the
   runnable example pack in `docs/modding/examples/emberwisp/` (one
   declaration + art).
3. `docs/lua-style.md` — the style contract (S1–S6): naming, one-line
   headers, comment policy, when a helper becomes a lib module, shim policy,
   and the `s_*` compatibility rules. Binding for all in-tree pack Lua.

Real code to read: `packs/core/families/living-00-soldier.lua` (the
canonical shape — behavior first, then the `og.family` block that names it),
`packs/core/lib/orc_specials.lua`, cast from `living-14-orc.lua` and
`living-15-orc_captain.lua`
(specials with casts, `og.rand0`, tuning reads, `add_frozen_stun`, guy exp),
`packs/core/lib/living_common.lua` + `ai.lua` + `effect_common.lua` (what
`og.use` modules look like), and the Ninefold Court's `court.lua` at
`campaigns/concept/packs/concept.showcase/scripts/`
(level hooks, per-entity hooks, generator `customize_spawn`) — a dev-only
campaign; it composes into `builtin-dev/`, not the shipped set.

## The declaration, in one screen

A family is ONE file: its behavior functions, then one `og.family` call
carrying the data AND naming those functions as hooks. A living family's
numbers live in four named blocks; everything else (`sprite`, `animation`,
`flags`, `tuning`, presentation) is a flat key — see design doc §4 for the
full list, and copy a real file rather than typing one.

```lua
local function hex(self)
  ...
end

og.family("living", {
  id = "mypack:warlock",     -- required; qualified ids are scoped
  wire_id = "auto",          -- 0..255, or "auto" (>= 21)
  name = "WARLOCK",
  stats = { strength = 6, dexterity = 8, constitution = 6,
            intelligence = 15, armor = 5, level = 1 },   -- all six REQUIRED
  combat = { hp = 90, melee_damage = 8, stepsize = 3,
             fire_delay = 6, fire_mp_cost = 4 },         -- all five REQUIRED
  costs = {                                              -- GOLD only
    hire = 400,
    train = { strength = 20, intelligence = 6 },         -- omitted axis = 0
  },
  specials = {               -- order = slot; slot N usable at level (N-1)*3+1, or `level = N`
    { id = "hex",            -- the id the cast is joined to
      name = "HEX",          -- HUD string
      mp_cost = 20,          -- MAGIC POINTS
      alternate = { name = "GREATER HEX" },  -- display only, same mp_cost
      cast = hex },          -- the handler, in the same entry as its price
  },
  on_death = function(self) ... end,
})
```

The rules worth knowing before your first load error:

- A missing member of `stats`/`combat`, or `costs` without `hire`, is
  fatal. There is no honest default for armor or hitpoints.
- **Any unrecognised key is a load error**, at the top level and inside the
  blocks alike, with a did-you-mean. `step_size` stops the pack instead of
  installing a default nobody wrote. `ext = {}` is the reserved opaque
  escape hatch, and `og.api.version` is there for feature detection.
- `combat.mp`, `combat.ranged_damage`, `combat.range`, `combat.defense` are
  refused by name: max MP is `10 + INT*3` or `init_max_magicpoints`, ranged
  damage belongs to the weapon family, reach is `ai_line_of_sight`, armor
  is `stats.armor`.
- Up to five specials; omit the key for a family with none. Absence IS the
  disabled state — an `mp_cost` of 5000 or more (the registry's own "no
  special here" marker) is a load error. A declared slot that is castable
  with no `cast`, no `default_cast` and no `do_special` is a pack error;
  `cast = false` is the deliberate charged no-op.
- `new_kit = true` on an entry (or inside its `alternate`) puts it behind
  the New Specials setting: with the setting off an entry reads `"NONE"` at
  cost 5000 everywhere; a hidden alternate reads `"NONE"` and its price is
  never charged (the slot keeps its own). An `alternate` may carry its own `mp_cost`
  and its own `detail` (a line or two; the DETAILS page wraps it at 22 characters). Every `ai`
  gate on a new-kit slot, and any `on_kill`, starts with
  `if og.match_setting("new_specials") == 0 then return true end` (a gate
  that answered `false` would skip a classic RNG draw). See
  `docs/new-specials.md`.
- `costs.train.level` is vestigial — nothing reads it — but the core files
  ship 200, so an override must restate it.
- Omitting a key keeps whatever the slot already had; `og.NIL` on a
  nullable field (`short_name`, `sprite`, `promotes_to`, `death_message`,
  `description`) explicitly clears it.

## Pack anatomy

```
packs/<pack_id>/
├── families/*.lua       # ONE file per family: behavior + the og.family
│                        # call. Evaluated in sorted filename order.
│                        # og.family is legal NOWHERE ELSE.
├── lib/*.lua            # og.use modules: pure exports, loaded once per VM
├── sprites/*.png        # optional pack-shipped art (indexed PNG)
└── scripts/*.lua        # optional behavior-only chunks (og.register_hooks),
                         # for overriding a family someone else declared
```

Packs under the repo `packs/` dir ship with the game (staged to the build
tree, preloaded on wasm). User packs live in `<user_path>/packs/`. Campaign
zips may embed `packs/`, mounted for that campaign only. The shipped core
pack names its files `families/<order>-<NN>-<slug>.lua` (NN = pinned wire
id) and puts its `og.pack` header in `families/00-pack.lua`.

Each family chunk is evaluated TWICE: once in a throwaway VM that harvests
the data (hooks type-checked and dropped), and again in every world VM,
where the same `og.family` call binds only the behavior, joined to the
installed descriptor by id. So: data installs once per content change,
behavior per VM, and no world-facing `og.*` works at a chunk's top level in
either pass.

## The rules that bite

- **Determinism**: randomness is ONLY via `og.rand` / `og.rand0`.
  `og.rand(n)` errors on `n <= 0`; `og.rand0(n)` answers 0 there WITHOUT
  advancing the stream (exactly C++ `next(0)`) — use `og.rand0` when the
  bound can legitimately reach zero (level/tuning-scaled), plain `og.rand`
  when it is provably positive (the error is a tripwire). No `pairs` (it
  does not exist). Arrays only. Never format a float into a sim-visible
  string.
- **Core-pack arithmetic (cookbook R1–R3)**: R1–R3 are core pack only. They
  make core-pack Lua reproduce the classic C++ results the parity goldens
  record; mods do not need them to stay in sync across peers. A mod's plain
  Lua arithmetic gives the same result on every peer: every build compiles
  the same pinned Lua 5.4.8; integers are 64-bit on every platform (the
  browser build included), so integer `+ - * // %` is exact, wrapping on
  overflow; `/` always divides as floats; floats are IEEE doubles, and every
  float operation rounds the same way on every peer. Two results are not
  promised. `^` calls the C library's `pow` (only an exponent of exactly 2
  is done as a multiply), so its last bit can differ between platforms; and
  a NaN's sign and payload are not fixed by IEEE 754 and can differ between
  platforms, which shows when a float is turned into text or packed with
  `string.pack`. The sandbox has no `sqrt`, `sin`, `exp` or `log` (R7).
  In the core pack, integer division and remainder use `og.div`/`og.mod`
  unless documented operand ranges prove Lua `//`/`%` identical to C; never use `/`
  for integer division. Every float op maps to one `og.f*` call (plain
  `+`/`-`/`*` is fine only when the operands already equal their C++
  `float` values and the exact result is float-representable, commonly an
  integer-valued result within 2^24). `og.cosmetic_rand` stands in for
  `og.rand` at the classic C++ cosmetic-selector sites.
- **Preferred API surface** (use these over raw method chains):
  - *Properties*: `self.hp`, `self.max_hp`, `self.magicpoints`,
    `self.max_magicpoints`, `self.level`, `self.team` read AND write;
    `self.busy = v`, `self.dead = 1`, `self.ani_type = v`, `self.foe = h`,
    `self.lifetime = v`, `self.damage = v` write-only. **Reads resolve
    method-first**: `self.busy` (no parens) answers the method *function*,
    not the value — reads of `busy`/`dead`/`ani_type`/`foe`/… stay method
    calls (`self:busy()`). Property writes narrow through the same setter
    the method used.
  - *Fused verbs*: `ob:add_frozen_stun(n)` (stun_total over RAW
    frozen_delay + setter), `self:heal_clamped(amount[, source])`,
    `og.summon_configured(self, order, family, opts)` — each documents and
    preserves an exact C++ op order; never re-spell those sequences.
  - *`og.combat.*`*: draw-free combat_math.h formulas (`yell_radius`,
    `stun_total`, `bomb_damage`, `cloak_total`, `glow_bonus`, lifetimes).
    Never hand-inline a formula that exists there.
  - *`og.max/min/clamp/sign`*: std:: tie semantics, C++-covered branches —
    use instead of if/else clamp ladders.
  - *`og.tuning(self)`*: the family's declared `tuning` map, frozen.
    Balance constants belong there, not inline in behavior code. Key access
    only; absent keys answer nil; no iteration.
  - *specials*: `cast = fn` in the entry (or `default_cast` on the list)
    instead of a `current_special()` elseif ladder. The
    key is the `id` the family's `specials:` list declares for that slot,
    or `default` — nothing else. A key that names no declared id, and a
    bare slot number like `[1]`, are both load errors listing the ids that
    exist. Missing slot → `default`;
    neither → successful no-op (`true`, no Lua call) that STILL charges,
    and now warns at load. A cast handler returns `true` on success or
    `false, reason` on refusal. The reason must be nonblank printable ASCII
    and at most 24 bytes so the player cue fits the compact HUD. A missing,
    invalid, or non-boolean result is a hook error; no MP is charged, mutations
    are not rolled back, and player input shows `SPECIAL SCRIPT ERROR`. The
    engine gates on the slot's
    `mp_cost` before dispatch and deducts it only on a `true` answer. AI calls
    stay silent; player refusals are seat-targeted and throttled, and held-key
    script refusals are suppressed. `self:special()` returns `true, nil` on
    success or `false, reason` on refusal.
  - *`og.use("name")`*: binds `packs/<id>/lib/<name>.lua` (own pack only),
    at chunk load time only, frozen pure exports. A helper used by 2+ files
    goes in lib/; a single-file helper stays a `local function`.
- **Hook errors stop that hook; mutations are not rolled back.** There is no
  native family implementation to retry. The caller may still take its
  generic default path when the hook produces no result, so validate
  error-prone preconditions before the first mutation.
- **Family ids resolve by byte, declared id, then display name.** Three forms
  in order: `"pack:#<byte>"` or `"#<byte>"` (exact populated byte; namespace
  ignored), any non-positional string matching the complete declared `id:`
  (a namespace here is a real scope, so two packs can both ship a `WARLOCK`),
  then a fallback that takes the local part and returns the lowest matching
  display `name:`. Matching is case-insensitive and treats spaces like
  underscores. Prefer qualified declared ids; the fallback means
  `mypack:soldier` still finds core's SOLDIER when your pack has no `soldier`,
  which is convenience, not a scope check. Give a new family a
  meaningful `name:` and avoid reuse when bare lookup must be unambiguous;
  never omit it, since a free living slot defaults to `BEAST`, which every
  other nameless family would answer to as well. Genuine core name
  collisions use `"core:#<id>"`. `og.family_id(order, id_str)` resolves or returns nil; call
  it once at chunk load into a `local`.
- **The line lints.** One *statement* per line (`if low then flee() end`
  makes the branch body share a coverage point with its guard, so an
  untested branch reads as covered), one *short-circuit* (`and`/`or`) per
  line, one `function` keyword per line.
  `scripts/check_lua_statement_lines.py` rejects violations on every build
  (statements also after `;`, after `do`/`else`/`repeat`, and on a function
  header line; empty blocks are fine). Applies to `packs/` (scripts AND
  lib), the example packs under `docs/modding/`, and pack Lua inside a C++
  `R"LUA(` literal.
- **No mutable sim state in globals or upvalues.** There is no per-entity
  script storage. Re-derive from the world every dispatch: census via
  `og.oblist()`, cadence via `og.mod(tick, N)`, stable subsets via
  `og.mod(og.entity_id(e), N)`, marks via a stats bit flag or `s_set_name`.
  The same rule applies at the module boundary: `og.use` exports are frozen,
  and a lib module must be a pure table of functions/constants — no
  chunk-level mutable state.

## Testing pack changes

```bash
cmake --build --preset ci-test --target stage_runtime_assets  # after .lua edits
./build/ci-test/og_test_parity            # 256/256 required for core changes
./build/ci-test/og_unit_script --gtest_brief=1
./build/ci-test/og_unit_families --gtest_brief=1
OPENGLAD_CONFIG_DIR=$(mktemp -d) ./build/ci-test/og_unit_data --gtest_brief=1
```

- `.lua` edits (declarations, lib modules) need only re-staging, never a
  C++ rebuild.
- `og_unit_data` carries the descriptor install tests, and
  needs an isolated config dir (a headless run with nothing mounted otherwise
  rewrites the repo's `cfg/openglad.yaml` through the cwd fallback).
- **Dispatch proof** (mandatory when changing core behavior): perturb one
  constant in the STAGED copy (`build/ci-test/packs/...` — a behavior line
  or a `tuning` value, both in the same staged file), confirm the
  targeted parity scenarios flip, restore, confirm green. A green run with
  no flip on perturbation means your hook never dispatched — either a load
  error (check the diagnostics below) or no scenario coverage; say which.
- **Refactoring the shipped core pack** (not new mods): run parity with the
  Lua coverage recorder off and armed, generate the coverage report, and run
  `scripts/parity/check_mutation_pins.py`.

### Reading the diagnostics

- Load and runtime errors trace under `script_error` with source location and
  message, on **every** occurrence.
- The stored error records are capped at 64 *distinct* `(where, message)`
  pairs and repeats collapse into a `count`, so "this fired once" in the
  record list can mean "this fired 40,000 times". Read the count, and read
  `dropped_error_count()` before concluding a pack is clean.
- `og.log(...)` / `print(...)` traces under `script`; the stored transcript
  is the most recent 512 lines, oldest evicted.
- A duplicate hook registration logs a warning naming the order, family, hook
  and source location, and is recorded as an error too.

### Choosing a perturbation that actually proves dispatch

The parity dump records sim state, not presentation. Perturbing these proves
nothing — they are **parity-invisible**:

| Invisible | Visible |
|---|---|
| sounds, notifications | hitpoints, dead flag |
| lifetimes, MP grants¹ | positions, weapon tracks |
| damage values that never land² | level, team, charm/freeze state |
| glyphs, radar colours, editor labels | |

¹ potion stat grants are invisible; only the *consumption* (set_dead) shows.
² an explosion nobody is standing in changes no recorded state.

If every perturbation you try is inert, the honest conclusion is usually
"this path has no parity coverage" — say so rather than inventing a proof.

### Order-of-evaluation traps

When porting core-pack behavior from C++: C++ leaves evaluation order
unspecified where Lua does not. Adjudicated per site by parity, and the
answers genuinely differ:

- `rng(a) >= rng(b)` (comparison operands) → **left-first** (thief, orc)
- `f(..., rng(3), rng(3))` (call arguments) → **right-first** (slime grow)

Write explicit temporaries, pick an order, and flip it if parity fails. Never
assume the previous site's answer generalises.

Also: calls that *look* pure consume the RNG stream. `attack()`,
`query_object_passable()` (via the obmap miss roll), `og.charm_duration`,
`og.freeze_duration` and `og.heal_amount` all draw. Reordering or
short-circuiting them changes the stream even if nothing else differs.

## New-class quickstart

1. Copy `docs/modding/examples/emberwisp/` (a runnable pack with its own
   art, animation table, tuning block and specials-table special), or lift
   the closest core family's `packs/core/families/<order>-<NN>-<slug>.lua`.
2. Set `id = "<pack>:<name>"`, a meaningful `name`, `wire_id = "auto"`, and
   a `sprite` (a living with no sprite has no graphics and cannot be drawn).
   Reusing a display name is legal, but makes bare-name lookup ambiguous.
   Pick an `animation` — reuse a built-in set (`standard`, `mage`,
   `skeleton`, `giant_skeleton`, `slime`, `small_slime`, `static`) before
   authoring your own `anims:` table.
3. Give it presentation so it reads correctly outside the SDL client:
   `glyph` / `glyph_ascii` / `glyph_color` for the curses client,
   `radar_color` for the minimap, `editor_label` for a generator. Undeclared
   presentation falls back to the legacy "unknown family" look, which is a
   valid but anonymous result.
4. Write the behavior above the `og.family` call in the same file and name
   the functions as hook keys — start from the emberwisp declaration's
   shape (properties, `og.tuning`, a special with its `cast`). Balance
   constants go in the family's `tuning` block, not inline; each special
   carries its own `cast`, and the engine gates and charges its `mp_cost`.
5. Stage, then run the game or `openglad_text`. A family appears in the
   hire menu when it declares `playable = true` AND `og::ui::kAllowableGuys`
   (include/openglad/interface/ui/picker_common.h) lists it; `playable`
   alone does nothing in the game.

## Shipping a family that replaces a core one

Registration is last-wins: pack chunks load in pack-id order, then
filename-lexicographically within a pack. A mod that intentionally overrides
`core:soldier` must therefore sort after the `core` pack and register that
same declared id. The engine warns on every re-registration, naming the
family and hook, so an accidental collision is diagnosable.

Consequence for multi-file packs: if two of your own scripts register the
same family, the lexicographically later filename wins. Split by family, not
by concern.

Replacing its **data** (stats, sprite, description) likewise requires the
overriding pack to sort after `core`. Its declaration pins the stock
family's `wire_id` and **keeps its `id`** —
`id = "core:soldier"`, `wire_id = 0`. The wire slot
is the identity: a declaration claiming slot 0 under some other `id` retires
`core:soldier`, which then only resolves through the bare-name fallback (and
not at all if you renamed it too). The installer warns when an install
changes a slot's declared id. A sparse declaration patches only the fields
it declares — but any declaration that touches a slot replaces that slot's
`tuning` map whole. Casts and hooks are joined by id at bind time, so a
data-only override keeps the original behavior.

## Level scripts

Level hooks are ordinary pack scripts registered against level ids
(`og.register_level_hooks(level_id, {...})`, `-1` = every level); a campaign
ships them in an embedded pack that mounts and unmounts with it.

- `on_load` runs on the **first tick of the level on this peer** — fresh
  start and mid-join alike. Derive everything from the world; be idempotent.
  There is no "start of fight" moment you can assume.
- `on_entity_death` covers living **and generator** deaths, so a tower or
  pillar falling is an event, not something to poll for.
- `on_entity_spawn` covers only sim-authored `add_ob` spawns; snapshot and
  replay paths stay silent.
- `og.set_entity_hooks(ent, { on_death = fn })` attaches a one-shot
  per-entity hook (consumed when it fires); register from `on_load` or
  `on_entity_spawn` after selecting the entity.
- `on_damage(target, attacker, amount, striker)` gates each hit (`striker` is
  the walker the blow comes from: the shot, the blast, or `attacker` itself in
  melee): `nil` keeps the
  amount, a number replaces it, `false` cancels. **`return 0` is not a
  cancel** — it is a zero-damage hit, and the engine still runs its `hp <= 0`
  death check afterwards, so 0 against a target already at 0 hp kills it.
  Check the target's hp before returning 0.
- A **versus campaign's** `picker_menu("")` root is not a page of its own
  any more: it is what the SETUP wizard's GAME step hosts, and the ARENA
  step is that book at depth >= 2. Return the game index from `""`.
- `match_knobs` (optional campaign hook, one pure table, seven keys:
  `teams`, `fill`, `score`, `time`, `lines`, `arena_page`, `deal`) tells the
  wizard which knobs this game uses, which root row lists the cursor's
  arena, and what FILL word a fresh arena deals. Absent = every knob on, a
  FAIR deal, no lines. See `docs/match-setup-design.md` §3.2.

## Mode/sim scripting traps (paid for across five game-mode builds)

- **`og.add_fx_ob` entities never act**: GameWorld::tick acts oblist +
  weaplist only; fxlist is passive (exits, stains, flags). An entity
  needing `on_act` or any per-tick engine act must be spawned with
  `og.add_ob` (the cloud precedent: oblist FX + NO_COLLIDE). Symptom of
  getting it wrong: perturbation proofs stay green because the hook
  never dispatches. Corollary: a never-acting fx entity's replicated
  `cycle` field is free storage for Lua-driven animation state.
- **Guard every facing-indexed table**: core specials (soldier
  whirlwind, archer volley) park `curdir` at a **-1 sentinel**, so
  `FACING_X[curdir + 1]` indexes nil and kills the script host. Any new
  facing lookup needs the sentinel guard.
- **`attack()` refuses friendly fire before the damage gate**
  (is_friendly early-return), so a same-team `on_damage` arm is
  unreachable via attack() — test cross-team instead.
- **Deterministic damage staging**: `compute_base_damage(d) = d -
  sqrt(d)/2 + rng(floor(sqrt(d)))`; stage `d <= 3.99` so the rng bound
  is ≤1 and the draw is exactly 0. Reduction = armor/2 capped at
  amount-1.
- **ACT_SIT is the directable-but-inert test idiom**; ACT_GUARD
  self-issues COMMAND_FIRE via find_near_foe and blocks director
  preemption. The act phase re-faces livings toward `enddir` — stage
  curdir AND enddir.
- **Generator pause idiom**: pause = `fire_frequency += 16384` (the
  authored value rides inside), resume = subtract and clamp `busy`.
- **Weaplist scans see fire_check probes**: `walker::fire_check` leaves
  DEAD probe weapons on the weaplist (unpaid, carrier-owned). The
  discriminator for a genuinely consumed weapon is `death_called()==1`;
  a naive dead-gate produces phantom releases and mana minting.
- **Float read boundary**: every walker/stat getter except `s_level`
  returns FLOAT to Lua, and `og.div` throws "no integer representation"
  on them — `og.trunc` at the read boundary is part of any metric
  definition. Also measure engine spawn defaults (e.g. bot base mp is
  50), never assume loader tables.
- **No `pairs` means map-shaped manifests need an id-range scan**
  (`for id = 0, 1023`); array iteration over a map registers nothing —
  a shipped registration was a silent no-op this way.
- **Twin-world test fixtures**: two live script-bound worlds resolve
  bindings against the LAST-constructed one — run twin fixtures
  strictly sequentially.
- Palette/art rules for pack sprites (cycled bands, static fire ramp)
  live in the openglad-campaign-design skill.

## Gotchas index

- Two RNG draws in one C++ expression: adjudicate per site (above).
- **Property reads are method-first.** `local b = self.busy` hands you the
  method *function* (truthy!), not the value — a `if self.busy > 0` typo is
  a comparison error at best. Value reads for the shadowed names stay
  method calls; only `hp`/`max_hp`/`magicpoints`/`max_magicpoints`/
  `level`/`team` read as values. All listed properties *write* correctly.
- `og.use` works at chunk load only (bind to a `local` at the top; a
  dispatch-time call errors) and resolves within the calling pack — you
  cannot import another pack's lib.
- `og.tuning(self)` is frozen (writes raise) and non-iterable; absent keys
  answer `nil`, so `t.key or DEFAULT` is the out-of-tree pattern (in-tree
  core declarations read keys bare — the declaration is the single source
  of truth). Any declaration that touches a slot replaces its tuning WHOLE.
- A cast slot with no handler and no `default_cast` is a *successful*
  no-op: the engine still deducts the slot's MP cost (that is the defined
  unmatched-slot behavior), and for a slot the pack itself DECLARED it is
  also a pack error at the end of the load. `cast = false` is the explicit
  charged successful no-op. A cast function that refuses must return
  `false, reason`, with a nonblank printable ASCII reason no longer than 24
  bytes; a bare or malformed refusal is a hook error.
- `stats` accessors are flattened onto the walker with the `s_` prefix; the
  guy record uses `g_`. Where a property or fused verb exists, the `s_*`
  spelling is a legacy alias (style S6) — new code uses the property.
  `s_do_command()` is the only binding that *runs* the
  command queue; the rest only edit it. `s_force_fright` MERGES into a
  forced walk at the queue front — it is not `s_force_command`.
- `hit_response`'s Lua `self` is the stats OWNER (the C++ got a `statistics*`).
- `level_up`'s first argument is a **guy handle** (`g_*` methods only), and it
  runs picker-side with no world.
- Handles are dispatch-scoped; `==` compares entity id. Stashing one is a
  clean script error on next use, not UB.
- `find_teleport_target()` is treasures-only and `do_bounce`/`set_do_bounce`
  are weapons-only; both error on any other order.
- A walker has no `floor()`, `set_floor()` or `sizez()` any more, and the
  terrain/placement probes take no floor argument: a call that passes one is
  a script error. Another level of the mission is probed through
  `og.in_level(id, fn, ...)`, and `w:send_to_level(id, x, y)` moves a walker
  there. A weapon declaration that carries `sizez` or `can_drop_floors` is
  refused as an unknown key.
- Registering an empty hook table is a load error by design; a family with
  no family-specific hooks gets a comment-only chunk (see tower1.lua).
- Instruction budget 5M per host entry, memory 32 MiB per VM — a runaway loop
  is a deterministic script error on every peer, not a hang. The budget arms
  on the outermost entry only, so nested dispatch (`g_upgrade_to_level`
  re-entering `level_up`) does not re-arm it.
