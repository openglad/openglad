# Lua Class Packs: Hotpluggable Families, Scripted Objects, and Level Scripting

OpenGlad's built-in family data and family-specific behavior ship through
`packs/core/`, using the same Lua path as third-party packs. The
engine provides registries, generic entity behavior, and script dispatch; it
does not carry a second native implementation of the core families.

This document is the architecture and determinism reference: how packs are
built, loaded, identified and dispatched, and the rules any sim-facing Lua
must obey. The parity harness (`og_test_parity`) checks the core pack
against those rules.

Companion documents, each in its own lane:

| Document | Lane |
|---|---|
| [docs/modding/api-reference.md](modding/api-reference.md) | Symbol-level reference: every `og.*` function, walker/stats/guy method, constant and hook signature, plus a guided tour of the runnable example pack in `docs/modding/examples/emberwisp/`. |
| [docs/lua-style.md](lua-style.md) | Naming, headers, comments, helper modules, and compatibility style for in-tree pack Lua. |
| [.claude/skills/openglad-modding/SKILL.md](../.claude/skills/openglad-modding/SKILL.md) | The practical playbook: build, stage, test, and *prove* a mod dispatches. |
| [AGENTS.md](../AGENTS.md) | Router for non-Claude agents. |

## 1. Goals

- Character families (living/weapon/effect/treasure/generator) defined by
  **packs**: virtual directories carrying Lua family declarations, shared
  behavior modules, sprite PNGs, and animation tables. A pack may be a host directory
  or a subtree of a mounted campaign archive. No native code in packs, ever.
- The built-in living, weapon, effect, treasure, and generator families ship
  as the **core pack**, built from `packs/core/` at build time and mounted
  like built-in campaigns. The engine carries no compiled-in family-specific
  behavior.
- Campaigns may embed packs (`packs/` inside the campaign zip) that mount for
  that campaign only.
- Levels may carry scripts: level-wide hooks and per-entity hooks.
- Multiplayer transfers missing/mismatched packs host→client automatically.
- Deterministic across gcc/x86_64 and Emscripten/wasm: byte-identical sim,
  parity goldens unchanged for core families.

Non-goals: an editor UI for authoring scripts (hand-written Lua, with
the docs and agent skills covering authoring); mod security beyond
sandbox+budgets (packs are data, but Lua runs untrusted — the sandbox
handles it).

## 2. Architecture

```
og_lua (static lib)            vendored Lua 5.4.8, compiled as C++ (errors
                               become exceptions; RAII-safe with -fexceptions,
                               which the web build already sets globally)
gameplay/script/               ScriptHost (pimpl; lua.h never escapes),
                               og.* binding layer, hook trampolines
resources/packs/               pack mount/enumerate, pack hashing; runs the
                               declaration pass and pushes descriptors +
                               chunk sources into gameplay registries
```

- Component rules hold: gameplay depends only on core (+og_lua, an external
  lib like GTest); resources parses zip and the config YAML (libyaml/libzip
  stay behind resources IO); `check_vendor_leaks.sh` permits Lua headers only
  under `src/gameplay/script/`.
- **VM ownership**: each `GameWorld` lazily owns a `WorldScripts` (a
  `ScriptHost` plus the registered-hook bitmasks). Server world and local
  mirror get separate VMs — the same isolation rule as the obmap. Dispatch
  resolves the VM via `current_game->world`, the existing context mechanism.
  A separate ambient **UI instance** serves picker-side hooks (`level_up`)
  that run outside any world; it rebuilds itself when the pack set changes.
- VM lifecycle: created on first use; replays every mounted pack's scripts in
  a deterministic order (pack id lexicographic, then file name lexicographic);
  destroyed with the world. A chunk that fails to compile or errors at load
  is recorded and skipped — deterministically, on every peer.
- Presentation types the descriptors carry (`og::FamilyGlyph`,
  `og::RadarBlip`, `og::GlyphColor`) are declared in **core**, not in
  `interface`: descriptors live in `gameplay`, and gameplay may only name
  types from core or gameplay. `check_vendor_leaks.sh` enforces the whole
  matrix, including keeping `lua.h` and friends under `src/gameplay/script/`.

## 3. Determinism Cookbook

Lua 5.4 integers are int64 and exact. Lua floats are C doubles. The sim uses
C++ `float` in places (hitpoints, busy, damage).

R1–R3 are core pack only. They make core-pack Lua reproduce the classic
C++ results the parity goldens record; mods do not need them to stay in
sync across peers. A mod's plain Lua arithmetic
gives the same result on every peer: every build compiles the same pinned
Lua 5.4.8; integers are 64-bit on every platform (the browser build
included), so integer `+ - * // %` is exact, wrapping on overflow; `/`
always divides as floats; floats are IEEE doubles, and every float
operation rounds the same way on every peer. Two results are not promised.
`^` calls the C library's `pow` (only an exponent of exactly 2 is done as
a multiply), so its last bit can differ between platforms; and a NaN's
sign and payload are not fixed by IEEE 754 and can differ between
platforms, which shows when a float is turned into text or packed with
`string.pack`. The sandbox has no `sqrt`, `sin`, `exp` or `log` (R7).
`og.cosmetic_rand` (R4) is core pack only too, for the same reason.
R4–R10 apply to every pack.

Why the operators are safe and `^` is not: a Lua opcode computes one C
operation and stores the result before the next opcode runs, and no Lua
float opcode multiplies and then adds inside one operation, so there is
nothing for a compiler to fuse into a multiply-add; none of the shipped
targets (x86-64, AArch64, wasm32) computes doubles in x87 extended
precision. `pow` is the only libm call a mod can reach whose result is
not exact. `floor`, `ceil`, `abs`, `min` and `max` are exact; float `%`
is an exact `fmod` followed by one rounding. The promise covers
operations, not text. Turning text into a float (`tonumber`, a decimal
literal in source) and a float into text go through the C library, so
keep floats out of sim-visible strings (R7) and write float constants
that are exact in binary, or derive them from integers.

**R1 — Integer division and modulo (core pack only).** Use `og.div(a,b)` / `og.mod(a,b)` unless
the operand ranges prove plain `//` / `%` equivalent. The helpers use C
semantics (truncate toward zero; div-by-zero raises a script error), while
Lua `//` / `%` use floor semantics and differ for negative operands. Never
use `/` for integer division.

The shipped core pack uses plain `//` or `%` only where audited
engine-produced ranges make the Lua and C results identical. Those ranges
are not load-time validation: save, wire, and snapshot readers can still
admit a crafted negative level, for example, and Lua floor division then
differs from the historic C truncation. Every peer still runs the same Lua,
so this does not create a desync. New code keeps `og.div`/`og.mod` unless its
intended input domain has an equally explicit proof.

**R2 — Float arithmetic is per-op through bindings (core pack only).** Every C++ float
operation maps to exactly one call: `og.fadd(a,b)`, `og.fsub`, `og.fmul`,
`og.fdiv` — each casts operands to `float`, performs the op in `float`, and
returns the widened result. Chains keep per-op float rounding this way.
  - Exception (allowed, for readability): a SINGLE `+`, `-`, or `*` is safe
    only when both operands already have the values C++ `float` would hold
    and the exact result is representable as a C++ `float`. A common
    sufficient case is integer-valued operands and result within float's
    exact integer range (up to 2^24 in magnitude). Otherwise use `og.f*`.
    Division is NEVER done in Lua (double rounding).
  - Float comparisons in Lua are safe (float→double widening is exact).

**R3 — Narrowing writes go through typed helpers (core pack only).** C++ stores into
`char`/`short`/`unsigned char` wrap. Use `og.i8(x)`, `og.i16(x)`, `og.u8(x)`,
`og.i32(x)` to reproduce the wrap at exactly the sites the C++ narrowed, and
`og.trunc(x)` for `static_cast<int32>(float)` (truncation toward zero).
Field setters additionally clamp/wrap to the underlying field type, matching
the C++ member types. The chain fork in `packs/core/lib/effect_chain.lua`
shows both helpers together: the fork damage is an `og.fmul` product that the
classic engine stored in a `Sint32`, so the Lua wraps it in `og.trunc`.

The walker property layer inherits this rule for free: `self.hp = v`,
`self.team = v`, `self.busy = v`, … route through the SAME registered
setters as the method spellings (`s_set_hitpoints`, `set_team_num`,
`set_busy`), so a property write narrows exactly like the method call and
the two spellings cannot drift. Reads resolve METHOD-FIRST: a name that is
also a method (`busy`, `dead`, `lifetime`, `damage`, `ani_type`, `foe`, …)
answers the function, so those reads stay `self:busy()`; only the
non-colliding names (`hp`, `max_hp`, `magicpoints`, `max_magicpoints`,
`level`, `team`) read as values.

**R4 — RNG only via `og.rand(n)` / `og.rand0(n)`** (routes to
`current_game->world->rng_`). Preserve the ORDER and COUNT of rand calls
exactly when translating behavior. `math.random` does not exist in the
sandbox. The core pack also uses `og.cosmetic_rand(n)` at the sites where
the classic C++ drew through its cosmetic selector (path-check cadence, elf
spread); that binding is core pack only, like R1–R3.

Chunk top level is fenced. Every world-facing `og.*` — `og.rand` included —
raises while a pack chunk or lib module is being evaluated, in the
declaration pass and in every bind replay alike. A top-level `og.rand` would
have looked harmless and drawn from whichever world happened to be current
when the VM was rebuilt, which for a mid-session rebuild is a different
stream position on every peer. Bind hooks at the top level; ask the world
from inside them.

`og.rand0(n)` is shorthand for the guarded form, with `IRandom::next`'s real
contract: `n <= 0` answers 0 **without advancing the stream** (C++ `next(0)`
returns before the LCG step), and for `n > 0` it is `og.rand` verbatim — so
replacing `if n > 0 then r = og.rand(n) end` with `r = og.rand0(n)` can never
move the stream in either case. Keep plain `og.rand` where the bound is
provably positive: its error on `n <= 0` is a loud tripwire
([lua-style.md](lua-style.md) S5 governs the choice).

**R5 — Arrays only; `pairs`/`next` do not exist.** Hash-part iteration order
depends on a per-run seed (Lua 5.4 mixes heap addresses into it), so the
sandbox does not provide `pairs`/`next` at all. Use arrays +
`ipairs`/numeric `for`; keyed lookup tables are fine (indexing is
deterministic), you just cannot enumerate them. Binding functions that
return entity sets return ARRAYS in the same order the C++ iteration
produced (oblist order). `tostring` is an address-free variant (no
`table: 0x...` text) so pointer bits can never influence script behavior.

**R6 — No hidden state.** Hook functions may use locals and read/write
walker/stats/guy fields. Upvalues and globals holding mutable sim state are
forbidden — they would escape snapshots and desync a peer that joins
mid-level. Constants (resolved family bytes, geometry, lookup tables) are the
one legitimate upvalue.

R6 gets mechanical support at two boundaries: `og.use` exports are served as
frozen read-only views, and a registered `specials` table is stored as a
PRIVATE copy. Those boundaries prevent caller-side table mutation from
changing dispatch. They cannot detect mutable closure upvalues, so module
authors must still keep chunk-level state immutable.

There is no per-entity script storage today: derive state from the world on
every dispatch instead. The world is the only durable place, and everything
in it is already snapshotted. Practical substitutes, all used in shipped
scripts:

- **Re-derive a census** each dispatch (`og.oblist()` filtered by order /
  family / team / `dead()`), rather than remembering a count.
- **Anchor cadence to the absolute tick** (`og.mod(tick, 300) == 0`), not to
  a remembered "ticks since X" origin.
- **Derive a stable subset from the entity id** — ids are assigned
  identically on every peer, so `og.mod(og.entity_id(spawn), 3) == 0` is a
  deterministic "every third spawn" with no counter.
- **Stamp the world itself** when you truly need a mark: a stats bit flag, a
  name, a lifetime. `s_name() == "Adjutant"` is snapshot-safe; a Lua table
  keyed by entity id is not.

**R7 — Sandbox floor.** Not available: `io`, `os`, `package`/`require`,
`load`/`loadstring`/`dofile`/`loadfile`, `collectgarbage`, coroutines,
`debug`, `utf8`, `pairs`/`next` (R5), `string.dump`, `math.random`, the
libm functions (`sin`, `exp`, `log`, `sqrt`); `^` exists but sits outside
the cross-peer promise above.
Available: `string` (incl. `format`; never format floats or tables into
sim-visible strings), all of `table`, an integer `math` subset (`floor`,
`ceil`, `abs`, `min`, `max`, `tointeger`, `type`, `maxinteger`,
`mininteger`, `huge`, `pi`, `ult`), `assert`, `error`, `ipairs`, `select`,
`type`, `tonumber`, address-free `tostring`, `pcall`/`xpcall`, the four
`raw*` functions, `setmetatable`/`getmetatable`, `_VERSION`, `_G` (the
sandbox root), and `print` (= `og.log`). The exact list is `kAllowedBase` /
`kAllowedMath` in `src/gameplay/script/script_host.cpp`.

Chunks are compiled **text-only** (`luaL_loadbufferx(..., "t")` at every
pack-script and module compile site): a precompiled binary chunk is a load
error, exactly like a syntax error. That is the canonical Lua hardening —
`lundump` does no consistency checking, so crafted bytecode is an
arbitrary-code vector straight through the sandbox floor above — and it also
protects the coverage gate: a stripped binary chunk has function spans but no
line info, which would erase a pack file's line denominator while its
function bar stayed satisfiable (see `scripts/coverage/README.md`). Ship
`.lua` text, never `luac` output.

**R8 — Budgets.** Per host entry: instruction budget (default 5M, via a
`LUA_MASKCOUNT` hook armed on the OUTERMOST call only, so a nested dispatch
such as `g_upgrade_to_level` re-entering `level_up` does not re-arm it) and
a per-VM memory cap (default 32 MiB, counting allocator). Blowing a budget
raises a deterministic script error — a runaway loop is an error on every
peer, not a hang.

**R9 — Hook errors stop that hook deterministically.** Every peer makes the
same decision, but mutations completed before the error are not rolled back.
No native family implementation retries the operation. The caller may still
take its generic default path when the failed hook produces no result.

Validate error-prone preconditions before the first mutation whenever
possible. Every hook failure traces under `script_error`, is stored on the
host (bounded and de-duplicated; see §6), is logged at error level, and
increments the process-wide hook-failure latch used by tests.

**R10 — String hash seed is fixed** (`luai_makeseed` override) so any
incidental hash-order exposure is at least identical across builds; R5 still
applies.

## 4. Pack format

```
packs/<pack_id>/                  # virtual directory; may live in a campaign archive
├── families/<name>.lua           # family declarations — data AND behavior
├── lib/<name>.lua                # og.use modules, shared across families
├── sprites/<name>.png            # optional pack-shipped art (indexed PNG)
└── scripts/<file>.lua            # optional: behavior-only chunks (og.register_hooks)
```

A family file says what a family IS and what it DOES in one chunk. There is
no descriptor document beside it and no `script:` key pointing at one: the
stats, the art, the tuning constants and the functions that read them all sit
in the same file, so a rebalance and the code it changes are one diff.

Three places a pack can live, all mounted into the same virtual `packs/`
tree and all read the same way:

| Location | Purpose |
|---|---|
| repo `packs/` → staged to the build tree, preloaded on wasm | ships with the game (this is where `packs/core` lives) |
| `<user_path>/packs/` | user-installed packs |
| `packs/` inside a campaign zip | mounts and unmounts **with that campaign** |

Loading is a whole-tree rescan (`refresh_pack_scripts`) triggered by
`io_init`, campaign mount/unmount, and multiplayer pack transfer. It clears
the registered chunk set, re-enumerates, and reinstalls descriptor data, so
an unmounted pack never leaves a family behind. Enumeration is sorted at both
levels — pack id, then file name — which is what makes evaluation order, auto
wire-id assignment, and last-declaration-wins reproducible on every peer.

### The two passes

One family chunk is evaluated in two different contexts, because its two
halves have different lifetimes.

**DECLARE.** Once per content change, a throwaway VM evaluates every
`families/*.lua` in sorted order. There `og.family` reads the table for its
DATA and harvests it into the descriptor interchange; hooks and casts are
type-checked and dropped, because the VM that would run them does not exist
yet and this one is about to be destroyed. The result is memoized on the
exact bytes of `families/` + `lib/`, so mounting the same pack twice parses
it once.

**BIND.** Every world VM (server, mirror, the ambient UI instance) replays
the same chunks. There `og.family` installs BEHAVIOR only: it hangs the hooks
and the specials casts in that VM's hook tables, joined to the installed
descriptors **by declared id**, and touches no registry. Data installs once;
behavior installs per VM.

Consequences:

- A declaration's data half runs once no matter how many VMs exist, so
  `og.family` can never double-install a family or move an auto-assigned
  wire id by replaying.
- The join is by id, never by list position, so a pack that reorders or
  re-costs its specials keeps every cast pointing at the special it was
  written for.
- `og.family` is legal **only** in a `packs/<id>/families/*.lua` chunk.
  Anywhere else it is a load error: the declaration would bind behavior in
  every VM while its data half never installed: the split-brain family the
  two passes exist to prevent.
- `og.family_id` cannot answer a real byte during the declare pass (the ids
  are assigned by the install this declaration feeds). It returns a truthy
  placeholder so the shipped `assert(og.family_id(...))` idiom still reads,
  and USING that placeholder as a number is an error naming the problem.
- No world-facing `og.*` works while chunks are being evaluated, in EITHER
  pass — see R4.

### `og.pack` — the header

```lua
og.pack{
  id      = "org.example.mypack",
  version = "1",
  title   = "My Pack",
  authors = { "me", "you" },      -- joined with ", " for the MP manifest
}
```

Optional, legal in any family chunk, last one wins. Its only job is the
multiplayer manifest; a pack that declares no version falls back to a content
hash. The core pack puts it in `families/00-pack.lua`, which declares no
family — a chunk may carry the header alone, and `00-` sorts ahead of the
declarations so it reads like one.

### `og.family(order, {...})`

`order` is `"living"`, `"weapon"`, `"effect"` (alias `"fx"`), `"treasure"`,
or `"generator"`. A file may call it more than once: the core slime trio is
one chunk with three declarations over shared closures.

**Every key except `id` is optional, and an undeclared key changes nothing.**
The installer copies the registry slot's *current* descriptor, patches only
the fields the declaration names, and stores it back — so a pack can restate
one number about a core family without touching anything else, and a fresh
mod slot starts from the order's defaults. A later `og.family` for the same
id patches the fields it declares (the `tuning` map is replaced whole).

**Unknown keys are load errors, with a did-you-mean suggestion.** That
applies at the top level, inside `stats` / `combat` / `costs`, inside a
specials entry, and to hook names (family hooks, level hooks and the
entity hook table alike). A list (`flags`, `names`, `authors`, the
`specials` list, `og.anims` frames and each row) takes positional entries
only: a named entry or a key that is not a position 1..n is a load error
naming it. `ext` is not accepted inside a pure list (`flags`, `names`,
`authors`, frames: a list holds values and has no block to extend); the
`specials` list keeps its named keys, `default_cast` and `ext`. There is no
silent forward-compatibility tier: a key the engine does not know is a key
that would have done nothing, and a pack is better off being told. Two
escape hatches for a pack straddling engine releases: `ext = { ... }` is
accepted and ignored in a block (opaque, reserved),
and `og.api.version` reports the format version so a pack can branch. The
current format version is 5.

**`og.NIL` is the present-null.** Because the installer patches, "I did not
say" and "I say: none" are different answers, and the nullable fields
(`short_name`, `sprite`, `promotes_to`, `death_message`, `description`) can
express both: omit the key to keep whatever is there, write `og.NIL` to
clear it. On a non-nullable field `og.NIL` is a load error rather than a
silent zero.

Fields, by order (names match the descriptor struct members):

```lua
og.family("living", {
  id = "core:soldier",             -- required declared id; qualified ids are scoped (§5)
  wire_id = 0,                     -- integer 0..255, or "auto" (>= 21; weapons >= 22);
                                   -- anything else is a load error
  name = "SOLDIER",                -- display name and bare-id fallback (§5)
  short_name = og.NIL,             -- nullable: picker label override
  stats = {                        -- attribute scores; all six required
    strength = 12, dexterity = 6, constitution = 12,
    intelligence = 8, armor = 9,
    level = 1,                     -- starting level
  },
  combat = {                       -- field numbers; all five required
    hp = 120,
    melee_damage = 20,
    stepsize = 4,                  -- px per step
    fire_delay = 6,                -- busy ticks AFTER each attack; lower is
                                   -- faster (Lua: self:fire_frequency())
    fire_mp_cost = 2,              -- MAGIC POINTS per ranged shot
  },
  costs = {                        -- gold, and only gold
    hire = 250,
    train = {                      -- per-point price on each stats axis;
      strength = 6,                --   an omitted axis is 0
      dexterity = 10, constitution = 6, intelligence = 25, armor = 50,
      level = 200,                 -- vestigial (see below)
    },
  },
  specials = {                     -- up to five, in slot order
    { id = "charge",    name = "CHARGE",    mp_cost = 25,  cast = charge },
    { id = "boomerang", name = "BOOMERANG", mp_cost = 100, cast = throw_boomerang },
    { id = "whirlwind", name = "WHIRLWIND", mp_cost = 120, cast = whirlwind },
    { id = "disarm",    name = "DISARM",    mp_cost = 150, cast = disarm },
  },
  default_weapon = "core:knife",   -- resolved through the weapon registry
  flags = {},                      -- names minus the BIT_ prefix: FLYING, ...
  init_ani_type = 0,
  init_max_magicpoints = 0,        -- 0 = the usual 10 + INT*3
  leaves_bloodspot = true,
  magic_damage_modifier = 1,
  is_stationary = false,
  has_returning_weapon = true,
  is_undead = false,
  promotes_to = og.NIL,            -- nullable family id string
  promotion_level_req = 0,
  death_message = "SOLDIER SLAIN",
  ai_line_of_sight = 7,
  description = "Your basic grunt...",
                                   -- auto-flowed at render time: write
                                   -- plain prose, do NOT hand-wrap. '\n\n'
                                   -- is a paragraph break; a single '\n'
                                   -- is soft (joins with a space).
  names = { "Lothar", "Arthur" },  -- random-name pool
  playable = true,
  playable_order = 0,
  tuning = {                       -- optional scalar map, any order's entry;
    charge_bonus = 12,             --   read back via og.tuning(self) as a
    whirlwind_range_base = 60,     --   frozen table. Lua integers stay
  },                               --   integers, decimals become floats,
                                   --   strings stay strings.
  -- + sprite, animation, the presentation block, and the hooks (below)
})

og.family("weapon", {
  id = "core:knife", wire_id = 0, name = "KNIFE",
  fire_sound = 10,
  skip_sit_notify = false,
  is_auto_attackable = false,
  flags = {},
  init_lifetime = 0,
  init_ani_type = 0,
  vz = 0.35, gravity = 0.05, sizez = 0,
  can_drop_floors = true,
  hp = 50,                           -- base hitpoints; see the note below
  rally_radius = 0,                  -- px; >0: friends this close never flee
                                     --   (New Specials setting on only)
  blocks_placement = false,          -- true: no teleport, respawn or floor
                                     --   landing puts a walker on it
})

og.family("effect", {                -- "fx" is accepted as an alias
  id = "core:expand", wire_id = 0, name = "EXPAND",
  loops_animation = false,
  creates_hit_effect = false,
  flags = {},
  hp = 0,
})

og.family("treasure", {
  id = "core:stain", wire_id = 0, name = "STAIN",
  init_ignore = true,
  init_frame = -1,
  hp = 0,
})

og.family("generator", {
  id = "core:tent", wire_id = 0, name = "TENT",
  default_weapon = "core:skeleton",  -- what it spawns
  has_lifetime = true,
  spawn_ani_type = 0,
  clear_owner = false,
  editor_label = "TENT",             -- level-editor palette caption
  hp = 100,
})
```

`hp` on a non-living family is its base hitpoints. Non-livings have no
`stats`/`combat` block, so this is the only place to declare one — and it
matters most for scenery a pack ships, because weapon HP doubles as
durability: core's TREE is 50 and its DOOR is 5000, which is what makes them
take several hits instead of breaking on the first. Omitting the key (or
declaring `0`) means "keep whatever the engine's own row supplies", so a pack
that says nothing about `hp` changes nothing — including for a core family
whose art it overrides.

A declared `hp` counts whether or not the pack ships art of its own for
the family. For the door it is every door's hit points on both settings
of Gameplay Fixes: declare it, and the engine creates each door with
exactly that many and the same maximum, whatever the setting. Say nothing
about `hp` and the engine's own number applies: the classic 5,000 with
the setting off, and 7,500 with it on (Gameplay Fixes BN, a door has
7,500 hit points). A pack does not need to know that the setting exists.

`flags` install on living, weapon, and effect instances. `SWIMMING` has one
narrow movement meaning: water (including shoreline variants) is passable.
It does not confer height or bypass trees, lava, wall furniture, boulders, or
blocking decor, and it does not stop a script from detecting water contact
with `og.query_genre` to apply its own surface physics.

### The living blocks: `stats` / `combat` / `costs` / `specials`

Those four blocks are the only place the "undeclared changes nothing" rule
is tightened, because a default in any of them would be a gameplay trap.

- **Every member of `stats` and `combat` is required** when the block
  appears. A missing `armor` would install a 0-armor class, and nothing
  in the game would say so.
- **`costs.hire` is required; every `costs.train` axis is optional** (an
  omitted axis prices at 0, which is what an unpriced axis has always
  shipped). `costs.train.level` is vestigial — levels are priced by the
  exp curve and nothing reads the entry — but the core files ship 200 and
  it is honoured, so a pack restating a core family must restate it too or
  price the axis at 0. New packs should omit it.
- **`costs` is gold and `combat` is magic points.** `fire_mp_cost` is
  what a ranged shot spends from the caster's MP; it lives beside
  `fire_delay` and not among the prices, because the two currencies must
  never share the word "cost".
- **`combat.mp`, `combat.ranged_damage`, `combat.range` and
  `combat.defense` are refused by name.** They were columns of the old
  positional array that never had a reader. Max MP is `10 + INT*3` (or
  `init_max_magicpoints`), a ranged attack's damage belongs to the weapon
  family, reach is `ai_line_of_sight`, and armor is `stats.armor`.

`specials` is a list of up to five entries and its ORDER is the slot:
entry *i* is slot *i+1*, which the player can select from level
`(N-1)*3+1` — so slot 5 unlocks at 13 — unless the entry says `level = N`.
An entry may name its own `slot = N`
to leave a hole; slots must strictly increase. A family with no specials
leaves the key out or writes `specials = {}`. Each entry takes:

| key | |
|---|---|
| `id` | required, `[a-z0-9_]+`, unique in the family (`default` is reserved) |
| `name` | required, the HUD string |
| `mp_cost` | required, magic points per cast |
| `cast` | optional function: the handler for this slot |
| `ai` | optional function: sugar for one family-level `check_special_ai` |
| `alternate = { name = "...", mp_cost = N, new_kit = true, detail = "...", icon = "..." }` | optional; `name` (required) is shown while Shift is held; `mp_cost` (optional) is the alternate's own price, gated and charged while Shift is held, else the slot's `mp_cost`; `new_kit` (optional) hides the alternate while the New Specials setting is off; `detail` (optional) is its short DETAILS page prose, at most two lines of 22 characters; `icon` (optional) is its picture, as for the entry's `icon`. No other key is accepted |
| `new_kit` | optional boolean: the slot exists only while the New Specials setting is on; with it off the slot reads `"NONE"` at cost 5000 everywhere (see [new-specials.md](new-specials.md)) |
| `detail` | optional string: the prose the TRAIN -> DETAILS page shows under the special's name, wrapped at 22 characters (keep it to about four lines; a longer one runs on into the next column or page, never cut) |
| `icon` | optional string: the ability's picture on the HUD and the ABILITIES screen, a 16x16 indexed PNG in the engine palette with no sidecar, resolved exactly like a family's `sprite` (a bare name is core art under `pix/`, so core says `icon = "icons/teleport.png"`; a pack names its own file, `icon = "packs/<pack_id>/sprites/<name>.png"`). Absent, or a file that does not load as 16x16, draws the generic question-mark tile. The sim never reads it. Author it as a text grid with `scripts/ability_icons/generate.py` (its README has the format, the palette rules and the gates) |
| `slot = N` | optional, 2..5, to skip a hole |
| `level = N` | optional integer, the level the slot opens at: 1 up to its default `(N-1)*3+1`, never below the previous entry's level (the open slots stay a run from slot 1). Not accepted inside `alternate`: an alternate opens with its slot |

**Absence is how a slot is disabled.** 5000 is the registry's own marker for
"this slot holds no special", so an `mp_cost` at or above it is a load error
telling the author to leave the special out of the list instead.

**A castable special with no handler is a pack error at the end of the
load** — not a warning, and not a surprise at cast time. Three ways to
answer: give the entry a `cast`, give the list a `default_cast = fn`
(the any-slot handler, same shape as the family-level `do_special`), or
write `cast = false`, which is the explicit "spends the MP and does
nothing, on purpose" spelling and counts as handled. The check runs after
the mount-time bind pass, so a cross-file `og.register_hooks` override
satisfies it too. A slot that arrived through `install_classpack_data` from
C++ rather than from a declaration still only warns: the pack could not have
known about it.

The per-entry `ai` is sugar. It lowers to exactly one family-level
`check_special_ai` — same call count, same order — so it cannot change
dispatch cost. Mixing it with an explicit `check_special_ai` is a load
error, as is mixing per-entry `cast` with a family-level `do_special`: those
are two answers to one question, and picking a winner silently is worse than
stopping. The core pack writes the family-level forms.

### Hooks

Hooks are inline keys on the same table, beside the data they act on:

```lua
og.family("living", {
  id = "mypack:warlock",
  is_undead = true,
  on_death = function(self) ... end,
  do_special = do_special,
})
```

| order | hook names |
|---|---|
| living | `do_special`, `check_special_ai`, `hit_response`, `set_difficulty`, `level_up`, `on_death`, `on_act_living`, `on_shoved`, `on_fire_weapon`, `handle_teleport`, `on_create`, `customize_weapon`, `on_ani_complete`, `on_melee_hit`, `on_act_override`, `on_kill` |
| weapon | `on_death`, `on_animate`, `on_hit_target` |
| effect | `on_act`, `on_death` |
| treasure | `on_eat` |
| generator | `customize_spawn` |

Exact signatures are in
[the API reference](modding/api-reference.md#hook-signatures). A misspelled
hook name is a load error naming the ones that exist — in `og.family` and in
`og.register_hooks` alike.

`og.register_hooks(order, id, { ... })` survives as the **behavior-only
override seam**: it binds hooks over an already-declared family without
restating its data, which is how one pack re-skins another pack's family.
Inside `packs/core` it is lint-forbidden — the house style is inline, and a
core family that split its behavior away from its declaration would put the
rebalance and the code it changes in two different files again.

### Shared behavior: `lib/` modules

A behavior that several families share lives in `lib/<name>.lua`, a module
with no declaration in it, pulled in with `og.use`:

```lua
-- families/weapon-10-fire_arrow.lua
local projectiles = og.use("weapon_projectiles")

og.family("weapon", {
  id = "core:fire_arrow",
  ...
  on_death = projectiles.explode_on_death,
})
```

The module returns a table; `og.use` serves it as a frozen read-only view
(R6), and the same module used by two families is evaluated once per VM.
Modules are pure — they may not declare families, which is the `families/`
rule above.

### Art, animation, and presentation (all five orders)

```lua
  sprite = "packs/org.example.mypack/sprites/warlock.png",
  animation = "warlock_walk",
  glyph = "w",                  -- exactly one UTF-8 codepoint
  glyph_ascii = "w",            -- exactly one byte
  glyph_color = "magenta",      -- default black red green yellow blue
                                -- magenta cyan white team
  glyph_bold = true,
  glyph_transparent = false,    -- the curses "draw nothing here" flag
  radar_color = 40,             -- palette index, or "none" / "team"
  radar_jitter = 2,             -- adds rand(jitter); 0 = NO rng call
  radar_landmark = true,        -- public radar landmark; treasure/effect only
  radar_ping = true,            -- emphasize an otherwise eligible blip
```

`sprite` is nullable (`og.NIL` clears it) and its value is passed to the
sprite loader untouched: the loader tries `pix/<value>` first, then `<value>`
as a path in the mounted virtual tree. Core families name a bare file in
`pix/`; a pack shipping its own art gives the full virtual path starting at
its mount point (`packs/<pack_id>/sprites/<name>.png`). A living family with
no sprite has no graphics at all and cannot be drawn.

Frame metadata comes from a per-PNG Aseprite "Hash" JSON sidecar named after
the PNG; a PNG with no sidecar is a single-frame sprite. The sidecar is
resolved with **whichever prefix opened the PNG** and no other, so a pack's
`.json` always sits beside its own `.png`: a file under `pix/` cannot shadow
a pack's sidecar (`pix/` is user-mountable through the sprite-sheet setting)
and a pack's sidecar can never be applied to core art. `meta.size` must equal
`frame w` × `frame h × frame count`, which is the cross-check that catches a
sidecar drifting away from its art.

`animation` names either one of the seven built-in living tables —
`standard`, `mage`, `skeleton`, `giant_skeleton`, `slime`, `small_slime`,
`static` — or one of this pack's `og.anims` sets. **Built-in names are
reserved and win**, so the legacy tables keep working unchanged; naming a
built-in on a living also clears any pack table back to `nil`. The other four
orders can only name a pack set (the built-in tables are living-shaped).

Presentation replaces the family switches the UI layers used to carry (the
curses glyph table, the radar blip colour, the editor's generator captions).
It lives on the descriptors, so — per the component rules — its types are
declared in `core`: `og::FamilyGlyph`, `og::RadarBlip`, `og::GlyphColor` in
`include/openglad/core/family_presentation.h`. `og::GlyphColor` mirrors
`og::curses::Color` entry-for-entry and adds `Team`, meaning "resolve to the
entity's team colour". `radar_color` has two sentinels: `none`
(`og::kRadarColorNone`, draw no blip) and `team` (`og::kRadarColorTeam`).
`radar_jitter = 0` means *make no RNG call*, matching the legacy draw path
where only flickering families rolled — the call count is observable.
`radar_landmark = true` (default false, treasure/effect only) makes a family
with a drawable `radar_color` a public SDL radar landmark: treasures do not
require treasure sight, and effects remain visible to opposing radars. It has
no curses effect. `radar_ping = true` (default false, all five orders) changes
emphasis, not visibility. An SDL blip already eligible to draw becomes an
oversized pulse driven by a render-only counter (never the game rng, so the
sim stream is untouched), and the curses client makes the family glyph bold.
Ping does not supply a colour or grant landmark status. Public objectives
normally combine both flags.

Presentation is cosmetic, so a malformed value (a multi-character `glyph`, an
unknown `glyph_color`, a negative `radar_jitter`) warns and keeps the current
setting rather than sinking the pack.

### `og.anims` — pack-shipped frame tables

```lua
og.anims("warlock_walk", {
  rows = 16,             -- optional: pad to this many rows by cycling the
                         -- declared ones (so one row + rows = 16 reproduces
                         -- the legacy uniform tables). Must be >= rows given.
  frames = {
    { 0, 1, 2, 3 },      -- row index = ani_type * 8 + facing
    { 4, 5, 6, 7 },
    false,               -- an explicit null row (as anislime rows 24..31 are)
  },
})
```

Frames are sprite indices; there is no `-1` in the declaration because the
row's end *is* the end — the loader appends the sentinel. Caps, each a
warn-and-drop of the whole **set** (families naming a dropped set keep
whatever animation they had): at most 256 rows, 1..255 frames per row, frame
indices `0..127`. A duplicate set name keeps the first.

Materialized rows and row-pointer arrays live in the process-lifetime
classpack store (`src/resources/packs.cpp`), so a descriptor's
`anim_table` pointer is valid for the life of the process. The descriptor
carries `anim_table` (nullptr = use the built-in table selected by
`animation_type`) and `anim_row_count`, which is **authoritative**:
consumers read both off the descriptor and never re-derive the count.
`anim_row_count` bounds `walker::ani_count`, which is what keeps the four
`animate()` sites safe against a snapshot- or save-driven `ani_type`/`curdir`
walking off the end of a table. `anim_table_count()` only recognises the
built-in tables and answers 0 for a pack table, and `ani_count == 0` means
"legacy direct indexing, bounds checks OFF" — so the loader must never
recompute a count a descriptor already supplied.

### What a pack family does NOT get

Automatically assigned class-pack families claim registry ids at or above
21. Families in those slots cannot use the historic `PIX(order, family)`
addressing, so the loader keeps their graphics in a second block appended
after the core one. That block is rebuilt from descriptors on every
`reload_graphics()`, which is what lets an unmounted pack's family disappear
cleanly. A pack may instead pin an existing slot explicitly to patch or
replace that family.

The consequence: **for the four non-living orders, a pack family gets only
what its declaration holds: the sprite, its animation table when it ships
one, and the hit points it declares.** Of the loader's own numbers only
the hit points come from a declaration: a declared `hp` is the family's
base hit points, with or without art (the `hp` paragraph above). Act type,
stepsize, damage and line of sight for weapons, effects, treasures and
generators come from the loader's `EntityDef` table, which pins core ids
only, so a mod weapon starts at zero for all of them, and for its hit
points when it declares no `hp`, and has to set what it needs on the
entity after spawning it. Living families have no such gap: their loader
stats come from the `combat` block.

## 5. Identity: string ids, wire bytes, palette

- Runtime keeps one-byte family ids: unsigned (0..255) on the walker, its
  corpse and in snapshots since #443 and on a company character's record
  since #500, the same byte in level files and saves. That costs nothing on
  the hot path and leaves the wire format's shape unchanged.
- Registries resolve string ids to bytes per order. **Core pack ids are
  pinned** to the legacy bytes (soldier=0 … tower1=20; likewise for the legacy
  weapon/effect/treasure/generator numeric ids), so existing levels, saves,
  goldens, and the wire stay byte-compatible.
- Mod families get bytes assigned at mount: campaign-embedded packs declare
  `wire_id = "auto"` and receive deterministic ids (assignment order = pack
  id lexicographic, then declaration order, first automatic byte from 21 up, from
  22 up for weapons, whose core ids 20 and 21 are reserved). Levels,
  saves, and snapshots continue to store family bytes; the mounted pack set
  determines what those bytes mean.
- **A positional id is exact.** `#<byte>` or
  `<any-namespace>:#<byte>` addresses that populated slot directly; the
  namespace is ignored.
- **A declared `id:` is authoritative.** For any non-positional string,
  resolution first compares the complete normalized input against every
  populated descriptor's declared id. A namespace, when present, is
  therefore a real scope:
  `alpha:warlock` and `beta:warlock` can name distinct families even when
  both descriptors use the display `name: "WARLOCK"`.
- **Display `name:` is a compatibility fallback.** If no declared id matches,
  the resolver takes the part after the first `:` (or the whole bare string)
  and returns the lowest populated slot whose display name matches. This is
  why `soldier` resolves, and why `mypack:soldier` still reaches the core
  soldier when no descriptor declared `mypack:soldier`. Do not use that
  fallback as a scope check; register hooks and references with declared ids.
- Matching is case-insensitive and treats spaces like underscores. A new
  family should still declare a meaningful `name:` for display and bare-name
  compatibility. Reusing a display name is legal, but its bare form is
  ambiguous and resolves to the lowest byte.
- The core pack explicitly declares positional ids for historic display-name
  collisions such as the `SLIME` group.
- There is no string-id provenance or remapping in the save, level, or
  snapshot formats. A byte that belongs to a mod must be loaded with the
  compatible pack set. Core ids remain safe across legacy data because the
  core pack pins their historic bytes.

## 6. Dispatch

Sim call sites do not invoke descriptor function pointers directly. They go
through the `og::script::hooks::*` helpers
(`include/openglad/gameplay/script/family_hooks.h`), each of which:

1. resolves the active `WorldScripts` (the current world's, or a shared UI
   instance for picker-side hooks like `level_up` that run outside any world,
   lazily built and rebuilt whenever the pack set changes);
2. checks a per-`(order, family)` bitmask of registered hooks;
3. looks the function up in the VM registry, pushes typed arguments, and
   pcalls it with the budget armed on the outermost entry;
4. converts the result and applies R9 on error. No native family behavior is
   retried; a helper that reports no result leaves only the call site's
   generic default path.

Walker handles carry an entity id plus a raw pointer and a dispatch
generation. Resolution prefers the world's id index; the raw pointer is only
honoured when the handle's generation matches the current dispatch, which is
what lets `on_death` still read a `self` that has already left the index
while making a stashed handle a clean script error (`stale or dead entity
handle`) instead of UB. Guy handles are generation-only, so they are strictly
dispatch-scoped.

**Diagnostics are bounded.** Both stores live on the `ScriptHost`:

- Errors always trace (`script_error`, every occurrence). The stored vector
  holds at most `kMaxStoredScriptErrors` (64) *distinct* `(where, message)`
  pairs; a repeat bumps that record's `count`, and overflow only increments
  `dropped_error_count()`. Without this, a hook erroring once per tick per
  instance — an effect's `on_act`, a flag's touch handler — would append a
  fresh traceback for the life of the world.
- `og.log`/`print` always traces (`script`). The transcript keeps the most
  recent `kMaxStoredScriptLogLines` (512) lines, evicting oldest-first so
  `log().back()` still means "most recent", with the loss counted in
  `dropped_log_line_count()`.

**Duplicate hook registration warns; last registration wins.** Since scripts
replay in pack-id then filename order, that ordering is deterministic. A mod
pack that sorts after `core` can intentionally override a core hook by
registering the same declared id, such as `core:soldier`. The warning names
the order, family, hook and source location, and is recorded as a script
error, so an accidental in-pack collision is diagnosable rather than silent.

**Specials dispatch (the table form of `do_special`).** A living family may
register `specials = { charge = fn, …, default = fn }` instead of a
`do_special` function (one or the other per call — both is a load error).
`self:current_special()` selects the entry; a missing slot falls to
`default`; a table with neither consumes the dispatch as a **successful
no-op** — result `true`, no Lua call, no budget armed, no stream touched.
Every value is a function, an empty table is a load error, and the table
occupies the `do_special` hook slot, so collision reporting and last-wins
behave like any named hook.

An `og.family` declaration builds the same table: each entry's `cast` lands
in that entry's slot and the list's `default_cast` becomes `default`, so
everything here describes both spellings. What differs is the diagnosis — a
DECLARED slot that is castable with nothing to run is a pack error rather
than a warning, because one author wrote its cost and its cast in one table
(§4).

A key is the string `default` or one of the `id`s the family's `specials`
list declares (§4). The id is resolved to its slot ONCE, at registration,
and stored in an int-keyed private copy, so the cast path never sees it —
what it buys is that the data and the behavior reference each other by
name. Reordering the list cannot silently re-bind a handler, and a key
naming no declared id is a load error listing the ids that exist.

A slot number for a key is refused outright — the same load error, naming
the key and the ids that would have worked. Slot numbers were the original
spelling and they bound a handler to a position in the list; nothing in the
tree keys that way any more.

Around either form the engine's MP and dispatch rules remain the same
(`walker_specials.cpp`): the caller gates on `magicpoints() >=
special_cost(current_special)` BEFORE dispatch and deducts that cost only
after a `true` answer. A cast handler must return `true` on success or
`false, reason` on refusal, where `reason` is a nonblank printable ASCII
string no longer than 24 bytes so the player cue fits the compact HUD. A
missing reason, a non-boolean result, or an invalid reason is a hook error; no
MP is charged, and mutations made before the error are not rolled back. The
no-op fall-through, answering `true`, is charged like the ladders' unmatched
case always was. `cast = false` remains a
declaration-level charged successful no-op. `self:special()` exposes `true, nil`
on success or `false, reason` on refusal. AI calls stay silent; player refusals are
seat-targeted and throttled, held-key script refusals are suppressed, and a
hook error is shown as `SPECIAL SCRIPT ERROR`. Independently, every VM build sweeps
the living families and warns for each castable slot the final table handles
neither directly nor through `default`, naming the special and the MP a cast
would waste.

## 7. Level and entity scripting

Level scripts are ordinary pack scripts — a campaign embeds a pack
(`packs/<pack_id>/` inside its zip) that mounts and unmounts
with the campaign — and they register against level ids rather than families:

```lua
og.register_level_hooks(level_id, {   -- level_id -1 = every level
  on_load         = function(level) ... end,
  on_tick         = function(level, tick) ... end,
  on_entity_death = function(ent) ... end,
  on_entity_spawn = function(ent) ... end,
  on_damage       = function(target, attacker, amount, striker) ... end,
})
og.set_entity_hooks(ent, { on_death = function(ent) ... end })
```

- `on_load` fires on the **first tick of the level on this peer** — fresh
  start and mid-join alike. It must derive everything from the world and be
  idempotent; there is no "start of fight" moment it can assume.
- `on_tick` fires every tick, before entity acts. Win/lose logic lives here.
- `on_entity_death` fires for living **and generator** deaths. Generators
  dispatch it after their death FX, so a level script sees a tent, tower or
  pillar falling as an event rather than something to poll for.
- `on_damage` fires before each hit lands, on levels that register it: `nil`
  keeps the amount, a number replaces it (clamped to 0..32767), and `false`
  cancels the hit. `return 0` is a zero-damage hit rather than a cancel — the
  engine's `hp <= 0` death check still runs after it, so 0 against a target
  already at 0 hp kills it.
- `on_entity_spawn` fires only for sim-authored living/generator spawns
  through `add_ob`; snapshot and replay insertion paths stay silent.
- An exact-level registration shadows a wildcard one **per hook kind**.
- `og.set_entity_hooks` attaches a per-entity `on_death` at runtime (usually
  from `on_load` or `on_entity_spawn`, after selecting the entity via
  `og.oblist()`, position or family). The registration is consumed when it
  fires, so an entity id never fires twice, and it requires a tracked entity.
- Any key but the nine level hook names (`on_load`, `on_tick`,
  `on_entity_death`, `on_entity_spawn`, `on_damage`, `on_mode_init`,
  `on_mode_tick`, `on_respawn`, `on_lineup_stage`) is a load error with a
  did-you-mean, in the declaration pass too, and the refused call installs
  nothing; `og.set_entity_hooks` takes `on_death` alone.

Every level dispatcher early-outs when no pack registered that hook kind, so
script-less sims pay nothing and stay byte-identical.

The worked showcase is the Ninefold Court (scen 605), whose `court.lua`
(`campaigns/concept/packs/concept.showcase/scripts/court.lua`)
uses `on_load` to stamp ward
invulnerability and hang a per-entity death hook, `on_entity_death` to run
the ward phase machine off generator deaths, `on_tick` for the judgment
cadence, and a generator `customize_spawn` to promote every third spawn.

## 8. Multiplayer pack transfer (protocol v10)

- The host announces a manifest for every mounted non-core pack needed by the
  session. Each manifest carries the pack id and version plus every relative
  file path, size, and FNV-1a content hash.
- A client compares the manifest with an already mounted pack or a cache
  directory at
  `<user_path>/packs_cache/<pack_id>@<manifest-hash>/`. It requests a
  missing or mismatched pack, receives sequential 32 KiB file chunks over
  the reliable transport, verifies every file, persists the cache entry, and
  mounts it for the session.
- Limits are 16 packs and 512 files per manifest, 16 MiB per pack, and
  64 MiB for the session. Unsafe ids or paths, malformed manifests,
  out-of-order chunks, hash mismatches, and cap violations fail the transfer
  with a reason.
- Protocol v10 defines the manifest, request, file-chunk, and completion
  messages. The built-in `core` pack is never transferred.

## 9. Verification and coverage

The core pack is runtime data, not an optional behavior overlay. `io_init`
installs it and refuses to start if any required core family slot is
unpopulated. All core descriptor data and all family-specific behavior come
from the same `packs/core/families/*.lua` declarations. Hook failures are
therefore loud, and tests that dispatch core behavior assert a clean
hook-failure latch rather than expecting another implementation to retry.

The verification layers cover different promises:

- **Unit tests** exercise the sandbox, budgets, arithmetic helpers,
  descriptor parsing and installation, id resolution, hook dispatch, level
  hooks, and pack transfer.
- **Parity** requires byte-identical recorder output for the core scenarios,
  both with the recorder off and armed. It proves only paths the scenario
  corpus reaches, so uncovered behavior needs a focused unit or integration
  test.
- **Mutation pins** for family behavior and data target the shipped
  declarations and lib modules (engine-side pins stay in the C++ sim files). The pin-map
  check must report no toothless mutation; changing a pinned behavior or
  datum must flip its expected scenarios.
- **Integration tests** cover mounted campaign packs, picker visibility,
  save/load behavior, multiplayer transfer, and descriptor-driven
  presentation.

Shipped pack Lua is part of the project's coverage gate; how it is measured
is described in `scripts/coverage/README.md`. Shipped Lua is held to one
statement per line (`scripts/check_lua_statement_lines.py`, a build
dependency of `og_gameplay`): `.lua` files under `packs/`, `docs/` and
`campaigns/` at any depth, `.lua` members of `.glad` campaign archives, and
the declared product-C++ `R"LUA(` chunks (`scripts/lua_inventory.py` is the
one list; a `.lua` under `tests/` or `scripts/` is a fixture and is not
linted). Line coverage counts lines, so
`if low then flee() end` on one line hides a branch the metric cannot see.
