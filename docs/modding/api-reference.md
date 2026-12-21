# OpenGlad Scripting API Reference

The class-pack Lua API, symbol by symbol. Read
[`docs/lua-classpacks-design.md`](../lua-classpacks-design.md) first — the
Determinism Cookbook (R1–R10; R1–R3 are core pack only) governs everything here, and §4 is the
declaration schema. For *how to build, run and prove* a mod, see
[`.claude/skills/openglad-modding/SKILL.md`](../../.claude/skills/openglad-modding/SKILL.md).

Everything below is generated from the registration tables in
`src/gameplay/script/bindings_entity.cpp` (`kWalkerMethods`, `kGuyMethods`,
`kOgWorldFuncs`, `kConstants`) and the sandbox/hook entry points in
`src/gameplay/script/script_host.cpp` and
`src/gameplay/script/world_scripts.cpp`. Those files are the authority; if
this file disagrees with them, they win and this file is a bug.

## Sandbox

Available: `string` (minus `dump`), all of `table`, an integer-safe `math`
subset (`floor ceil abs min max tointeger type maxinteger mininteger huge pi
ult`), `assert`, `error`, `ipairs`, `select`, `tonumber`, `type`,
`pcall`/`xpcall`, `rawget`/`rawset`/`rawequal`/`rawlen`, `setmetatable`/
`getmetatable`, `_VERSION`, `_G` (the sandbox root), an address-free
`tostring`, and `print` (an alias for `og.log`).

Absent on purpose: `pairs`/`next` (hash order is seeded per run), `io`, `os`,
`require`/`package`, `load`/`loadstring`/`loadfile`/`dofile`,
`collectgarbage`, `coroutine`, `debug`, `utf8`, `string.dump`, `math.random`,
and every transcendental. Budgets: 5M VM instructions per host entry, 32 MiB
per VM (`ScriptLimits` in `include/openglad/gameplay/script/script_host.h`).

Scripts in the same pack share one environment, so a pack's globals are
visible to its own other scripts; different packs are isolated and all
environments read through to a shared read-only root. Use `local` for
everything unless you are deliberately sharing a helper inside one pack — and
never store mutable sim state in a global or upvalue (cookbook R6).

## Deterministic arithmetic (`og.*`)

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

`og.div`/`og.mod`, the `og.f*` operations, the narrowing helpers (`og.i8`,
`og.i16`, `og.i32`, `og.u8`, `og.trunc`) and `og.cosmetic_rand` below are
that core-pack toolkit; `og.rand`, `og.rand0`, `og.max`/`og.min`/`og.clamp`/`og.sign`
and `og.log` are for every pack.

| Function | Semantics |
|---|---|
| `og.div(a,b)` / `og.mod(a,b)` | C integer division/remainder (truncate toward zero, sign of dividend). Errors on `b == 0` and on overflow. The core pack uses it for every integer `/` and `%` (R1). |
| `og.fadd/fsub/fmul/fdiv(a,b)` | One operation performed in C `float`, returned as the exact widened double. The core pack makes one call per C++ float operator (R2). |
| `og.i8/i16/i32/u8(x)` | Modular narrowing of an integer, matching the C++ cast (R3). |
| `og.trunc(x)` | `(int64)trunc(double)` — C cast-float-to-int semantics. Errors on NaN / out of range. |
| `og.max(a,b)` / `og.min(a,b)` | `std::max` / `std::min` exactly: `og.max` answers `b` only when `a < b`, `og.min` answers `b` only when `b < a`, every tie answers `a`. Exact mixed integer/float ordering (never a lossy int64→double round-trip); the winning argument comes back unchanged, so integer subtype survives. Arguments must be numbers (no string coercion); NaN is an error. |
| `og.clamp(v,lo,hi)` | `std::clamp`: `lo` when `v < lo`, else `hi` when `hi < v`, else `v` itself. `hi < lo` (std's UB precondition) is a script error. Same ordering/subtype/NaN rules as `og.max`. |
| `og.sign(x)` | `-1`, `0` or `1` as an integer, for any number (`og.sign(-0.0)` is 0; NaN is an error) — the guarded `v /= abs(v)` idiom as a total function. |
| `og.rand(n)` | Sim RNG, uniform over `[0, n)`. The only randomness source. `n` must be in `[1, 2147483647]`. Errors when `n <= 0` (C++ `next(0)` silently returns 0 — guard the call, or use `og.rand0`) and when `n > 2147483647` (see the range note below). |
| `og.rand0(n)` | `og.rand` with `IRandom`'s real `n <= 0` contract: answers 0 **without advancing the stream** (C++ `next(0)` returns before the LCG step), which is what the hand-written `if n > 0 then r = og.rand(n) end` guard trios encode. Negative `n` behaves as 0 too. For `n > 0` it is `og.rand` verbatim — including the `n > 2147483647` error — so swapping a guarded `og.rand` for `og.rand0` cannot move the stream. Requires an active world on every path. |
| `og.cosmetic_rand(n)` | Draws from the parity harness's cosmetic stream when one is installed, else the sim RNG — the C++ `cosmetic_rng_override()` pattern. Core pack only: it is used where the classic C++ drew through that selector (path-check cadence, elf spread). Same bound range as `og.rand`: errors when `n <= 0` and when `n > 2147483647`. |
| `og.log(...)` / `print(...)` | Diagnostics. Traces under category `script`, and appends to the host's bounded transcript. |

A Lua integer is 64-bit; the C++ generator behind all three RNG bindings
takes a `std::uint32_t` bound. A bound above `2147483647` (INT32_MAX)
therefore cannot make the trip intact: it would reach the generator as
`n mod 2^32` — a distribution nobody asked for — and exactly `2^32` would
arrive as `next(0)`, answering a constant 0 without advancing the stream.
Since a wrapped bound is a desync rather than a rounding error, the bindings
raise a script error instead of quietly clamping. Bounds in
`[1, 2147483647]` are passed through exactly and draw what they always drew.

Some calls draw from the sim RNG without looking like it: `attack()`,
`og.query_object_passable`, `og.charm_duration`, `og.freeze_duration` and
`og.heal_amount`. Reordering or short-circuiting them changes the stream
(R4).

## Declaring a family (`og.family`)

```lua
og.family(order, { id = "mypack:warlock", <data keys>, <hook names> })
```

`order` is `"living" | "weapon" | "treasure" | "generator" | "fx"` (`"effect"`
is an accepted alias for `"fx"`). Every key of the table is either a
descriptor field or a hook name for that order, and a key that is neither is
a load error with a did-you-mean.

`og.family` is legal only in a `packs/<id>/families/*.lua` chunk, and that
chunk is evaluated twice: once in a throwaway VM that harvests the DATA (and
type-checks the functions, then drops them), and again in every world VM,
where the same call binds the hooks and the specials casts against the
already-installed descriptor, joined **by id**. Data installs once per
content change; behavior installs per VM. Every descriptor key, per order,
is in [design doc §4](../lua-classpacks-design.md); the rest of this section
is the behavior half.

Three companions live in the same chunk:

| call | |
|---|---|
| `og.pack{ id, version, title, authors }` | the pack header, for the multiplayer manifest. Optional, last one wins. |
| `og.anims(name, { rows = N, frames = { {0,1,2}, false, ... } })` | a pack-shipped frame table a family can name in `animation` (`false` is a null row) |
| `og.NIL` | the present-null: `sprite = og.NIL` CLEARS the field, where omitting the key keeps whatever is there |
| `og.api.version` | `6` for this pack format (6 added the levels of a mission: `og.in_level`, `og.mission_levels`, `og.level_awake`, `og.wake_level`, `w:level_id`, `w:send_to_level`, `og.owned`, `og.family_tuning`, `w:owner_elsewhere`, `w:set_owner_by_id` and the `on_owner_leaves_level` hook); use it for feature detection when a pack supports several engine releases; `ext = {}` is accepted and ignored on any declaration |

None of the world API works at a chunk's top level — see R4 in the design
doc. Declare, bind, and ask the world from inside a hook.

Non-living orders (`weapon`, `effect`/`fx`, `treasure`, `generator`) take an
`hp` key for base hitpoints — they have no `stats` block of their own, and
weapon HP is what gives shipped scenery its durability. Omit it (or declare
`0`) to keep whatever the engine's row supplies. A declared `hp` counts with
or without art of the pack's own, and for the door (`core:door`, wire id 18)
it is every door's hit points on both settings of Gameplay Fixes; with none
declared a door has 5,000, or 7,500 with the setting on (Gameplay Fixes BN).

A weapon declaration may still carry `sizez` and `can_drop_floors`, the
height keys of the stacked floors a level could once hold. They are accepted
so an older pack still loads, and nothing reads them: a level has no floors.

Two weapon keys make a weapon family act as standing scenery (the New
Specials bone wall and war banner use both):

- `blocks_placement = true`: no teleport, respawn or move between levels
  lands a walker on a live weapon of this family, exactly as for a door, tree or
  boulder. Allies still walk through it and enemy missiles still pass it
  about six probes in ten (the obmap's weapon-against-weapon miss roll).
- `rally_radius = N` (pixels, default 0): while the New Specials setting is
  on, every walker friendly to a live weapon of this family and within `N`
  pixels of it never flees (`og.fearless`). `N` may not be
  negative.

`radar_landmark` and `radar_ping` are independent presentation fields.
`radar_landmark` is accepted only on treasure and effect families; with a
drawable `radar_color`, it makes treasure blips visible without treasure sight
and effect blips visible to opposing radars. It has no curses effect.
`radar_ping` is accepted on all five orders and changes emphasis, not
visibility: an SDL radar blip already eligible to draw becomes an oversized
pulse driven by a render-only counter, and the curses glyph becomes bold. Ping
does not supply a colour or grant landmark status. Public objectives normally
combine both flags.

`description` is plain prose: the HIRE screen auto-flows it to its box at
render time, so do NOT hand-wrap it to a column or pad it with trailing
spaces. `'\n\n'` is a paragraph break; a single `'\n'` is soft and joins
with a space. Do not end it with a `Special: ...` line: the HIRE screen adds
one, generated from the family's `specials` as the New Specials setting sees
them.

## Hooks

Hooks are keys on the declaration table, beside the data they act on:

```lua
og.family("living", {
  id = "mypack:warlock",
  is_undead = true,
  on_death = function(self) ... end,
})
```

The same names are also the vocabulary of the **override seam**:

```lua
og.register_hooks(order, family_id_string, { hook_name = function ... })
```

`og.register_hooks` binds behavior over a family someone else already
declared, without restating its data — which is how one pack re-skins
another's family. Inside `packs/core` it is lint-forbidden: the house style
is inline, and a core family whose behavior lived away from its declaration
would be back where the split format was.

**The namespace is a real scope.** `og::families::resolve_family_string_id`
tries three forms, in this order:

1. **Positional escape** `"<pack>:#<byte>"` (or bare `"#<byte>"`) — the family
   at that exact wire byte, valid only if something occupies it. The
   namespace is ignored here.
2. **Fully-qualified id** `"<pack>:<name>"` — an exact match against the `id`
   a mounted pack declared for the family. This is what makes packs
   pluggable: two packs may each ship a family named `WARLOCK` and stay
   addressable as `alpha:warlock` and `beta:warlock`.
3. **Bare-name fallback** — the part after the first `:` (or the whole string)
   matched against the descriptor's `name`, namespace ignored. The lowest
   matching byte wins.

Matching is case-insensitive and treats a space and an underscore as the same
character, on both sides. Consequences:

- **Address families by their fully-qualified id.** `og.family_id("living",
  "mypack:warlock")` means *your* warlock even if three other mounted packs
  ship one.
- Form 3 is back-compat, not a scope check: a bare `"soldier"` resolves, and
  so does a namespace nobody declared — `"mypack:soldier"` still finds core's
  SOLDIER when `mypack` ships no `soldier`. Don't lean on that; a later pack
  version that *does* add a `soldier` silently changes what the string means.
- Give every mod family a `name` no other mounted family uses if you want the
  bare form to stay unambiguous. A living family that omits `name` inherits
  the registry default `BEAST` and its bare form resolves to whichever `BEAST`
  sits at the lowest byte.
- When registry names genuinely collide (the slime trio is all `SLIME`),
  form 1 addresses the exact byte — e.g. `core:#9` for the small slime,
  which is why the core pack's `families/*.lua` declarations carry ids
  like `core:#9`.

An unknown order, an unresolvable family, a non-function hook value, or a
table with no recognised hook name is a **load error**: the whole chunk is
rejected. A hook that errors at *runtime* is treated as absent for that
dispatch — identically on every peer — and the error is recorded (see
[Script errors](#script-errors-and-logging)). What the hook changed before
its error stays, and the engine's default for that call runs in its place
where it has one (`on_death` leaves the stain, `level_up` adds the default
gains, `hit_response` attacks the attacker); a hook with no default, such
as `on_shoved`, `do_special` or `on_create`, leaves nothing in its place.

`og.family_id(order, "core:name")` performs the same resolution and returns
the wire byte, or `nil`. Resolve family bytes once at chunk load and keep them
in a `local` — they are constants, which is the one kind of upvalue R6 allows.
When the named family is one your own pack declares, wrap the lookup:
`local FX_X = assert(og.family_id("fx", "mypack:x"))`. `assert` narrows the
`integer?` away for the type checker, and a typo'd id fails loudly at pack
load instead of surfacing as a nil three hooks later. Keep the bare, nilable
form only when probing for a family another pack may or may not ship.

### Hook signatures

Returns are coerced to boolean where the caller uses them, except special cast
handlers: those require the strict `true, nil` success or `false, reason`
refusal pair described below. A hook listed without a return value may still
return anything; it is ignored.

**living** (registered against `FamilyDescriptor`):

| Hook | Signature | Notes |
|---|---|---|
| `do_special` | `(self) → true` or `(self) → false, reason` | Return `true` on success; return a bounded reason on refusal. Usually registered as a [`specials` table](#specials) instead. |
| `check_special_ai` | `(self) → bool` | AI's "should I special now?" |
| `hit_response` | `(self, foe)` | `self` is the stats OWNER (`statistics::controller()`), not a stats handle. |
| `set_difficulty` | `(self, level)` | |
| `level_up` | `(guy, level_diff)` | First argument is a **guy handle** (`g_*` methods only), not a walker. Runs picker-side with no world. |
| `on_death` | `(self) → bool` | Returning a value at all suppresses the default bloodspot path. |
| `on_act_living` | `(self)` | |
| `on_shoved` | `(self)` | |
| `on_fire_weapon` | `(self, weapon) → bool` | `false` blocks the shot (the weapon is discarded). |
| `handle_teleport` | `(self) → bool` | |
| `on_create` | `(self)` | |
| `customize_weapon` | `(self, weapon)` | |
| `on_ani_complete` | `(self) → bool` | |
| `on_melee_hit` | `(self, target)` | |
| `on_act_override` | `(self) → bool` | Called in the living's act right after `on_act_living`; `true` means the act is handled and the rest of it (animation, commands, AI) is skipped for the tick. No C++ family carries it. |
| `on_kill` | `(self, victim)` | `self` killed `victim`, a living. Runs after the victim's `death()` has returned, so its corpse stain and a hero's life gem already exist; it does not run when the victim got back up inside `death()` (a REASSEMBLE ward). `self` is the head of the owner chain (the owner of the knife, explosion or cloud that landed the blow) and must be a living; it may itself already be dead, so test `self:dead()` before acting for it. It does not run when `self` stands in another level of the mission than `victim` (a meteor rain or a bomb left behind still pays its caster's record, but his family hears nothing). The return is ignored. |

**weapon**: `on_death(self) → bool`, `on_animate(self) → bool` (`false` = die),
`on_hit_target(weapon, target, owner)`, `on_owner_leaves_level(self, owner) → bool`.

**fx** / **effect**: `on_act(self) → bool` (`true` = handled this tick),
`on_death(self) → bool`, `on_owner_leaves_level(self, owner) → bool`.

`on_owner_leaves_level(self, owner)` runs when `owner`, a walker that owns the
live `self`, is moved to another level of the mission (a stair, a hole, a door
pad, `w:send_to_level`), before the move drops its links. Every live thing he
owns in the level he leaves is asked once, in list order (objects, effects,
weapons), with that level as the level being run, so both handles resolve; a
possessed host's hidden rider is asked about its own things too, after him.
Return `true` to go along: the thing moves with him in the same step, centred
on him, owned by him again, with its time and hit points (a protection that
rides him, a kit marker that keeps his clock). Return anything else, or
declare no hook, and the thing stays in its level remembering him by id: a
shot flies on, a trap stands. An attack that rides or returns to him ends
itself here (`self:set_death_called(1)`, `self:set_dead(1)`, so no `on_death`
runs) and settles what it owes, as the soldier's knife gives the throw back.
A hook that errors counts as no hook. See
[the design, section 6.4](../multi-level-design.md#64-what-stays-behind).

**treasure**: `on_eat(self, eater) → bool`.

**generator**: `customize_spawn(generator, spawn)` — runs after the
descriptor-driven spawn setup (level roll, lifetime, ani). Generators carry no
C++ callbacks at all, so this hook is the only generator behavior there is.

### Specials

A special's handler is written into the entry that declares it:

```lua
og.family("living", {
  id = "core:orc",
  specials = {
    { id = "howl", name = "HOWL", mp_cost = 25, cast = yell },
    default_cast = eat_corpse,   -- every other slot
  },
  ...
})
```

`cast` is the handler for that slot; `default_cast` on the list is the
any-slot handler. Both are optional, but a slot that is castable with
neither — and no family-level `do_special` — is a **pack error at the end of
the load**, naming the special and what the wasted cast would cost. Say
`cast = false` if the charged no-op is deliberate; that counts as answered.
Also refused: an `mp_cost` of 5000 or more (the registry's own "disabled"
marker — leave the special out of the list, which is what absence means),
and mixing per-entry `cast` with a family-level `do_special`, which is
two answers to one question.

Per-entry `ai = fn` is sugar for one family-level `check_special_ai` — same
call count, same order. Mixing it with an explicit `check_special_ai` is a
load error for the same reason.

The override seam spells the same thing as a table keyed by declared id
(register this or a `do_special` function per call — both is a load error):

```lua
og.register_hooks("living", "core:orc", {
  specials = {
    howl = yell,            -- the id the orc's declaration gives slot 1
    default = eat_corpse,   -- every other slot
  },
  ...
})
```

Both spellings build the same int-keyed table, so everything below describes
both.

Dispatch implements the slot semantics directly:
`self:current_special()` selects the entry, a missing slot falls to
`default`, and a table with neither consumes the dispatch as a **successful
no-op** — result `true`, with no Lua call at all (no budget armed, no RNG
touched). Each entry has the plain `do_special` signature: `(self) → true`
or `(self) → false, reason`. A refusal returns exactly `false, reason`, where
`reason` is a nonblank printable ASCII string of at most 24 bytes, keeping the
player cue within the compact HUD. Returning `false` without a reason, a
non-boolean first result, or a non-string/empty/overlong
reason raises a hook error; the cast does not charge MP, and mutations made
before the error are not rolled back. `cast = false` in a declaration remains
the explicit charged successful no-op.

From Lua, `self:special()` returns `true, nil` on success or `false, reason` on
a refusal. AI casts stay silent. A player-input refusal is shown only to that
seat and is throttled. Script refusals are suppressed on held-key repeats. A hook
error reaches the player as `SPECIAL SCRIPT ERROR`.

**Keys are declared ids.** A key is the special's declared `id` from the
family's `specials` list, resolved to a slot ONCE, at registration — the
cast path never sees the id. What the id buys is that the cost and the
handler name each other: reordering the list cannot silently re-bind a
handler, and a misspelling on either side is a load error naming the ids the
family does declare.

Which slot an id is, and when a player can reach it, is the list order:
entry *i* is slot *i+1*, selectable from level `(N-1)*3+1` unless the entry says `level = N`.

Rules:

- Living orders only; keys are a declared special id or the string
  `"default"`; every value must be a function; an empty table is a load
  error.
- A slot number for a key is a load error, listing the ids the family
  declares:

  ```
  og.register_hooks: 'specials' key [1] is a slot number; specials keys are
  the family's declared special ids, or 'default' (living family
  'core:soldier', declared ids: charge, boomerang, whirlwind, disarm)
  ```

  A position bound a handler to whatever slot the list happened to put
  there, which is the failure the ids exist to prevent.
- An id key against a family whose descriptor declares no special ids at
  all (a declaration with no `specials` list) is a load error that says so.
- The engine stores a **private copy** at registration — mutating the
  caller's table afterwards cannot change dispatch (R6 at the registration
  boundary).
- The table occupies the `do_special` hook slot, so duplicate-registration
  reporting and last-wins override behave like any named hook, including
  across packs.

**The cost contract around either form** (`walker_specials.cpp`): the engine
gates the dispatch on `magicpoints >= special_cost(current_special)` (the
slot's `mp_cost` in the family's `specials` list) *before* calling the
hook, and deducts that cost only after the hook answers `true`. A refusal
returns its reason without charging MP; specials that price themselves (a
pool vent, a scaling drain) do their own extra deduction inside the entry.

A castable slot with neither a handler nor a `default` still charges — that
is the defined unmatched-slot behavior and it has not changed. What happens
about it depends on who could have known: a slot the declaring pack itself
left unhandled is that pack's error, and a slot the engine filled from C++
(`install_classpack_data`) only warns.

**Alternates.** A special may declare `alternate = { name = "...", mp_cost = N,
new_kit = true, detail = "...", icon = "..." }`. Those five keys are the only ones accepted
(any other, `level` included, is a load error), and `name` is required. The name is shown while Shift is
held. There is no separate engine dispatch: the slot's handler forks on
`self:shifter_down()` (or `self:alternate_down()`, below). Without
`mp_cost` the alternate spends the slot's own `mp_cost`, as every classic
alternate does. With `mp_cost` it has its own price: while Shift is held
(and the alternate is in play) the engine gates the cast on that price,
charges it, turns the HUD cost red below it, and a bot that rolled Shift but
cannot pay it drops the Shift before choosing. The same 5000-and-up and
negative refusals apply as for a slot's `mp_cost`.

**Abilities on keys (New Ability Select).** With the New Ability Select
setting on (the default), a player does not cycle through a class's
specials: each slot's primary and each alternate is an ability of its own,
and six of them sit on keys (SPEC 1/2/3, and SPEC 1/2/3 with SHIFTER held).
The rest wait on the bench, and TRAIN > ABILITIES moves them. What that
means for a pack ([ability-select-design.md](../ability-select-design.md)
has the whole design):

- A pack may declare up to ten abilities: five `specials` entries, each
  with an `alternate`. Six go on keys; the rest start on the bench. The
  class default fills the keys in slot order (a primary on the next free
  key, its alternate on SHIFTER + the same key when that is free), and an
  alternate whose `name` repeats an earlier ability's is listed only once.
- A saved layout names abilities by slot number and alternate flag, not by
  `id`. Reordering or renumbering a family's `specials` therefore changes
  what every saved hero's layout names: a player who put slot 3 on key 1
  finds whatever is slot 3 now on that key. Heroes still on the class
  default just follow the new default.
- On a key press the engine sets the walker's slot and alternate flag from
  the ability before it calls the slot's handler, so `self:shifter_down()`
  and `self:alternate_down()` fork exactly as they do for a Shift-held
  cast; the physical Shift key is not read. After the cast they keep the
  values of the ability cast last.
- An `alternate` under a primary named `"NONE"` is an ability of its own:
  it can go on a key and the server accepts it. But without an `mp_cost`
  of its own it costs its slot's price, and a `"NONE"` slot's price is the
  5000 "not available" price, so every cast is refused. Give such an
  alternate its own `mp_cost`.

**Details (`detail`).** A `specials` entry, and its `alternate`, may carry
`detail = "..."`: the prose the TRAIN -> DETAILS page shows under the
special's name (the alternate's under a `Shift: <name>` line, `Also: <name>`
with New Ability Select on). Write it as plain prose; the page wraps it at
22 characters. Keep a primary's `detail` to about four lines and an
alternate's to a line or two (the game's own are one line each), so a
special and its alternate read as one short block; a longer one is not cut, it runs on
into the next column or page. Without `detail` the page shows the name
alone. The page and the HIRE screen follow the New Specials setting: a
hidden slot or alternate is not listed. Every special is listed with its
`detail`; one above the character's level shows the level it opens at
after its name, `<Name> (L<N>)`.

**Icons (`icon`).** A `specials` entry, and its `alternate`, may carry
`icon = "..."`: the ability's picture, which New Ability Select draws in its
slot on the HUD and on the TRAIN > ABILITIES screen instead of the name. It
is a 16x16 indexed PNG in the engine palette, one frame, no sidecar, and the
string is resolved exactly like a family's `sprite`: core art passes a bare
name under `pix/` (`icon = "icons/teleport.png"`), a pack passes its own
file under its mount point (`icon = "packs/<pack_id>/sprites/<name>.png"`;
the example pack `docs/modding/examples/emberwisp` ships one). Two abilities
may name the same file; it is loaded once. A special with no `icon`, or one
whose file does not load as a 16x16 picture, draws the generic question-mark
tile, and the ability stays usable. Leave index 0 transparent and keep off
the cycled (208-231), team (248-255) and UI (1-15) bands: the icon is drawn
on a dark slot and greyed for a locked slot. Draw it as a text grid and
compile it with `scripts/ability_icons/generate.py`, whose README has the
format, the palette rules and the gates a grid must pass. The sim never
reads the key.

**New Specials (`new_kit`).** `new_kit = true` on a `specials` entry, or
inside its `alternate`, puts that special behind the New Specials setting.
`og.match_setting("new_specials")` answers the setting as this session plays
it: `1` on, `0` the classic kits. With the setting off the engine reads the
table as if the entry were not there:

- a hidden slot's name reads `"NONE"` and its cost 5000, so the player's
  special cycling skips it and a bot's slot pick passes over it;
- a hidden alternate's name reads `"NONE"`, `self:alternate_down()` answers
  `false`, and its price is never charged;
- an alternate is never in play on a slot that is hidden, whatever its own
  `new_kit` says.

The loader still stamps the declared price into the walker's stats
(`s_special_cost(i)` reads it); the substitution happens where the price is
read, so nothing a snapshot carries changes with the setting.

Two rules keep a setting-off game identical to the game before the kits:

- A per-entry `ai` gate on a `new_kit` slot can still be called with the
  setting off (a struck bot asks its current slot, and slot 1 can be new).
  Make `if og.match_setting("new_specials") == 0 then return true end` its
  FIRST statement, before any finder, list scan or RNG call. It must answer
  `true`: the engine's caller short-circuits on a `false` and skips an RNG
  draw the classic game makes.
- An `on_kill` hook is called whatever the setting, so a kit's `on_kill`
  starts with the same guard (`return` instead of `return true` is fine
  there; the result is ignored).

**Two free-press states.** While a walker carries `og.C.KIT_HIDDEN` (dug in,
or a ghost riding a body) or `og.C.KIT_CHANNEL` (a channelled special is
running), every slot costs it 0: the press that surfaces or ends the special
must not need magic the walker cannot regain. Two consequences for a kit:
a channelling special must refuse the walker's OTHER specials itself while
it runs (the fire elemental refuses with `QUENCH IMMOLATE FIRST`), and a
toggle should refuse its own second arm for a few ticks after the first
(the core kits refuse for `kit_latch`, 10 ticks, with a `<NAME> SETTLING`
reason). A refusal is silent under a held key, so a held key cannot flip a
toggle straight back.

**Gameplay Fixes.** `og.match_setting("gameplay_fixes")` answers the
Gameplay Fixes setting as this session plays it: `1` on (the shipped
default), `0` the classic specials, bugs included
([gameplay-fixes.md](../gameplay-fixes.md)). It is a pure read: it draws
nothing and has no side effect, so a gate may ask it anywhere. A fix to a
classic special keeps the classic statements as they are, in their order,
and puts its change behind `if og.match_setting("gameplay_fixes") ~= 0 then`
(or the core pack's `gf.on()`): either a draw-free check that refuses before
anything is written, or a different write inside that branch. Never skip or
reorder a random draw the classic game makes, so the setting-off game stays
the classic game byte for byte.

A bot gate that decides the Shift on purpose writes it with
`self:set_shifter_down(0 or 1)` after the engine's Shift coin (the gate runs
after the coin and after the engine drops a Shift the bot cannot pay), so
the write is final for the cast that follows. The classic cleric gate does
this, and so do the Gameplay Fixes gates of the cleric, the thief and the
archmage; the coin itself is still drawn.

The core pack's helpers for these fixes live in one lib module,
`packs/core/lib/gameplay_fixes.lua` (`local gf = og.use("gameplay_fixes")`):

| function | result |
|---|---|
| `gf.on()` | `true` when the setting is on. |
| `gf.turn_range(self, t)` | TURN UNDEAD's reach for `self` with tuning `t`: `t.turn_undead_range_per_level * self.level`, and with the setting on never under `t.turn_undead_range_min`. |
| `gf.take_back(self, rocks)` | Takes back `rocks` weapon costs from `self`'s magic: a cast that pre-refunded weapon costs and then could not fire. |
| `gf.charmable(foe, fixes)` | `true` when a charm can take `foe`: never charmed (`real_team_num() == 255`) and living; when `fixes` is true, also not a hero a player drives (`foe:seat_driven()`). `fixes` is the caller's one read of the setting. |
| `gf.nearest_charmable(self, foes, max_level)` | The nearest charmable foe in the list `foes` by `distance_to_ob` (a tie goes to the first in the list), or `nil`; `max_level` `nil` means any level, otherwise only a foe at or below it. Draws nothing. |
| `gf.special_busy(self)` | `true` when `self` is too busy for the soldier's WHIRLWIND and DISARM and the archer's BARRAGE and EXPLODING BOLT: `self:busy() ~= 0` in the classic game, and with the setting on `self:busy() > 0`, so a hero whose fractional fire delay left busy a little below zero is not refused for good. Draws nothing. |
| `gf.pad_blocked_by_terrain(self, weapon)` | `true` only with the setting on, when the grid refuses the launch pad of the weapon family `weapon` (`nil`: the current weapon): `self:fire_pad_answer(weapon) == "terrain"` (a wall face, the map edge, a tree crown for a weapon that does not walk the forest; never water). A body on the pad does not count. A cast asks it to refuse before it pays. Draws nothing. |
| `gf.scale_summon(summon, caster)` | Scales `summon` for the difficulty at its level (`summon:set_difficulty(summon.level)`); with the setting on it first gives `summon` the team of `caster`, so a foe's summon takes the difficulty percent. The caller writes the team afterwards as before. Draws nothing. |
| `gf.made_by(made, owner [, from])` | Gives `made` the owner `owner` and, with the setting on, the team of `from` (`owner`'s when `from` is `nil`): a thing a walker makes with `og.add_ob` keeps that team whatever happens to its maker (fix AZ). Draws nothing. |
| `gf.take_team(made, from)` | With the setting on, gives `made` the team of `from` (a child of a thing takes its parent's, never its owner's current one). Draws nothing. |
| `gf.rides(thing)` | With the setting on, marks a weapon or effect that rides the walker who owns it (`KIT_RIDER`), so that it goes with him: while he lives it fights for whatever side he is on now, and it turns back with him when a charm ends. A pack's guard that rides its owner is marked so; unmarked, it keeps the colour it was made with. Mark only a weapon or an effect that sits on its owner: the mark is read on any walker, so a marked summon would follow its caster's side again. Answers `thing`, so it wraps the call that makes it (`nil` stays `nil`). |
| `gf.guard_passes_by(body)` | `true` for a body the guard of a MAGIC SHIELD, a BOOMERANG or a hook blade leaves standing instead of destroying it as a shot: on both settings a weapon whose family declares `blocks_placement` (a bone wall, a war banner), and with the setting on also a door or a grown tree (Gameplay Fixes BG; asked as weapon order and that family, so a living golem, whose family number is a door's, is not a door). The guard asks it only of the enemy weapons in its ring. Draws nothing. |

### Duplicate registration: last one wins

Registering a hook slot a previous chunk already filled is legal and the later
registration wins. Because pack scripts load pack-id-lexicographically and then
filename-lexicographically inside a pack, this is the supported way to
**override a core family**: a mod pack that registers `core:soldier` replaces
the core pack's soldier behavior. Overriding by id keeps working exactly as
before — `core:soldier` resolves to core's soldier through form 2, since that
is the id the core pack declared for it.

To override a stock family's *data* (stats, sprite, description) rather than
its behavior, declare that family's `wire_id` **and keep its `id`** —
`id = "core:soldier"`, `wire_id = 0`. The wire slot is the family's
identity, so a declaration that claims slot 0 under a different `id` retires
`core:soldier`: the id stops resolving (except through the bare-name
fallback, if you left `name` alone) and the install warns. A data-only
override keeps the original behavior, because casts and hooks are joined by
id at bind time.

Every collision logs a warning naming the order, family, hook and the source
location of the later registration, and is recorded as a script error record,
so an accidental clash inside your own pack is diagnosable instead of silent.
If two of your own scripts claim the same family, the lexicographically later
filename wins — split multi-file packs by family, not by concern.

## Entity handles

Hooks receive entity handles (a walker handle, or a guy handle for
`level_up`). A handle is valid for the dispatch that produced it; do not stash
it in a global or upvalue (R6). `==` compares entity identity. `nil` means "no
entity" — e.g. `self:foe()` when there is no foe.

Walker handles resolve through the world's entity-id index, with a fallback to
the raw pointer for entities already dying (so `on_death` can still read
`self`) guarded by the dispatch generation. A handle used after its dispatch
raises `stale or dead entity handle`. Guy handles are strictly
dispatch-scoped.

A handle belongs to the level its entity is in. In a mission of several
levels, while another level is the level being run (inside `og.in_level`, or
in another level's hooks) the handle reads as gone, exactly like a dead
entity's: a call that needs it raises `stale or dead entity handle`,
`og.is_alive` answers `false`, and this holds also for a dying entity inside
the dispatch that produced its handle. The same handle works again once its
own level is the level being run. An entity that changes level keeps its
entity id, so its handle follows it. A lone level keeps every handle it
always kept.

| Function | Result |
|---|---|
| `og.is_alive(h)` | Handle still resolves AND `dead() == 0`. |
| `og.entity_id(h)` | Stable sim entity id, `0` for an untracked entity. |
| `og.family_id(order, id_str)` | Wire byte, or `nil`. |

`og.entity_id` is the standard trick for "every Nth spawn" style logic without
mutable state: entity ids are assigned identically on every peer, so
`og.mod(og.entity_id(spawn), 3) == 0` selects a stable subset.

## Walker methods

Getters return integers for integer-typed C++ fields and numbers for
float-typed ones. Setters narrow through the exact C++ parameter type, so an
out-of-range value wraps the same way the C++ store did — you do not need an
extra `og.i16()` around a plain setter call.

### Properties

A walker handle also exposes a small set of dotted properties — **the
preferred spelling wherever one exists** (style contract S6). Each one
routes through the SAME registered accessor as its method spelling — same
value, same narrowing, same `stale or dead entity handle` on a bad handle —
so the two spellings cannot drift apart:

| Property | Backing accessors | Notes |
|---|---|---|
| `self.hp` | `s_hitpoints` / `s_set_hitpoints` | float |
| `self.max_hp` | `s_max_hitpoints` / `s_set_max_hitpoints` | float |
| `self.magicpoints` | `s_magicpoints` / `s_set_magicpoints` | float |
| `self.max_magicpoints` | `s_max_magicpoints` / `s_set_max_magicpoints` | float |
| `self.level` | `s_level` / `s_set_level` | int32 |
| `self.team` | `team_num` / `set_team_num` | narrows unsigned char |
| `self.busy` | write-only property | reads stay `self:busy()` |
| `self.dead` | write-only property | reads stay `self:dead()` |
| `self.weapons_left` | write-only property | reads stay the method |
| `self.lifetime`, `self.damage`, `self.ani_type`, `self.current_special`, `self.foe` | write-only properties | reads stay methods |
| `self.xpos`, `self.ypos` | read-only slots | writing errors (they read as methods) |

**Read resolution is method-first.** `self:busy()` is sugar for
`self.busy(self)`, so a name that is both a method and a property can only
serve one spelling — and every existing script calls the method. Reading a
name in the table above that is also a method (`busy`, `dead`,
`weapons_left`, `lifetime`, `damage`, `ani_type`, `current_special`, `foe`,
`xpos`, `ypos`) therefore answers the method function, exactly as before;
reading `hp`, `max_hp`, `magicpoints`, `max_magicpoints`, `level` or `team`
answers the value. **Writes have no such conflict** — assignment never
resolved methods — so every writable property above works as a write,
including the shadowed-read names: `self.busy = 5` runs `set_busy`'s float
path today.

Bad writes are script errors with distinct messages: a read-only property
(`walker property 'xpos' is read-only`), a method name (`'death' is a
walker method, not a writable property`), anything else (`cannot assign
unknown walker field '...'`). Unknown reads still answer `nil`.

**Float-valued** (getter returns a double holding an exact `float`):
`worldx worldy worldz lastx lasty stepsize damage fire_frequency busy
speed_bonus`.

### Position, size, level

`xpos()` `ypos()` `sizex()` `sizey()` `worldx()` `worldy()`
`worldz()` `setxy(x,y) → bool`
`setworldxy(x,y)` `center_on(other)` `distance_to_ob(other) → int`
`distance_to_ob_center(other) → int` `spaces_clear() → int`
`facing(x,y) → int` `level_id() → int`
`send_to_level(level_id, x, y) → bool`.

`level_id()` is the number of the level the walker is in. A handle only
resolves while its walker's level is the level being run (see Entity
handles), so for a live walker this is `og.level_id()`; inside
`og.in_level` it is the number of that level. A walker no level holds
answers the number of the level being run. (It is not `level`: `self.level`
is the walker's experience level.)

A walker has no `floor()`, `set_floor(n)` or `sizez()`: they went with the
stacked floors a level could once hold. A pack that still calls one stops at
the call with a script error that names the method.

`send_to_level(level_id, x, y)` queues a move of the walker to pixel
`(x, y)` of that level of the mission; the move is made at the end of the
tick, with every other move between levels. It lands on `(x, y)` when that
spot is clear, else on the nearest clear cell within four rings of it that is
not open air; with nothing clear in reach the walker stays where it is. The
level may be asleep. A call
made outside a tick waits for the next tick's moves. It answers `true` when
the move is queued, and `false`, queueing nothing, for a weapon, an effect or
a treasure (they never change level on their own; what goes with its owner is
asked by `on_owner_leaves_level`), for a hidden walker (a possession rider
goes only with its host, a buried skeleton stays in the ground), for a walker
already in that level, and for a walker that already has a move queued this
tick (the first one wins). The things the walker owns go along or stay as
section 6.4 of the design says, when the move is made. A
number that names no level of the mission is a script error, and so is an
`x` or a `y` outside -32768..32767.

Positions are pixels, not tiles; `og.C.GRID_SIZE` converts.

### Movement, facing, animation

`lastx()/set_lastx(v)` `lasty()/set_lasty(v)` `stepsize()/set_stepsize(v)`
`curdir()/set_curdir(v)` `ani_type()/set_ani_type(v)` `cycle()/set_cycle(v)`
`drawcycle()` `set_frame(v) → int` `animate() → bool` `in_act() → bool`
`set_ignore(v)` `lineofsight()/set_lineofsight(v)`.

`act_type()` / `set_act_type(n)` / `restore_act_type()`: the AI act type
(`og.C.ACT_*`). `set_act_type` refuses `ACT_CONTROL` (that belongs to player
seats); `restore_act_type()` is a one-deep undo of the last `set_act_type`.
A weapon that stands as scenery sets `ACT_SIT` (pair it with
`skip_sit_notify = true` in the declaration).

### Identity, team, life state

`family()` `order()` `user()` `has_guy() → bool`
`team_num()/set_team_num(v)` `real_team_num()/set_real_team_num(v)`
`dead()/set_dead(v)` `death_called()/set_death_called(v)`
`summoned()/set_summoned(bool)`
`save_all_protected()/set_save_all_protected(bool)`
`dormant() → bool` (read-only: a delayed-spawn walker that has not woken
yet — outside the obmap, outside snapshot capture, and skipped by every
census; waking it is the engine's decision)
`is_friendly(other) → bool`
`sides_friendly(other) → bool` (`is_friendly` without its dead test, so a
walker that acts from its own death, a blast going off, can ask it; with
the Gameplay Fixes setting on it answers whether the two fight for one
colour, fix AZ)
`fights_for_team() → int` (read-only: the colour this walker fights for.
With the Gameplay Fixes setting on that is the colour it wears, except for
a weapon or effect marked `KIT_RIDER` (`gf.rides`) whose walker lives: it
fights for its walker's colour of the moment, fix AZ. With the setting off,
the colour of the head of its owner chain. A mode that asks whose blow it
was by colour reads it from the striking thing.)
`seat_driven() → bool` (read-only: a seat drives this body, by a user tag
or the player-control act; `og::sim::seat_driven`, the one rule POSSESS
and the Gameplay Fixes charm casts refuse a hero by).

### Timers and charges

`lifetime()` `invulnerable_left()` `invisibility_left()` `flight_left()`
`charm_left()` `speed_bonus()` `speed_bonus_left()` `bonus_rounds()`
`weapons_left()` `keys()` `view_all()` `skip_exit()` `shifter_down()` — each
with a matching `set_*`.

`special_rest_left()` `special_rest_slot()` (each with a matching `set_*`):
a special's rest between casts, the ticks left and the 1-based slot that
rests (0 = none). `living::act` counts `special_rest_left` down one per
turn; `packs/core/lib/living_common.lua` `with_rest` starts it and refuses
the rested slot's cast while it runs, and `gate_with_rest` holds a bot's
gate. Both ride every snapshot.

`alternate_down() → bool`: Shift is held AND the current slot's alternate
is in play this session. A slot cast whose alternate is `new_kit` forks on
this instead of `shifter_down()`, so the classic special still runs with
the setting off. It also answers `true` on a shifted classic slot that
declares no alternate at all (it means "not hidden by the setting").
"Shift is held" here is the walker's `shifter_down()`: on a cast from a
New Ability Select key that is the ability's alternate flag, not the
physical Shift key (see "Abilities on keys" above).

### Kit state (New Specials)

| Method | Result |
|---|---|
| `kit_state() → int` | The walker's kit marks, a byte of `og.C.KIT_*` bits: `KIT_HIDDEN` 1, `KIT_FEARLESS` 2, `KIT_WARD` 4, `KIT_CHANNEL` 8, `KIT_QUARTER_FREEZE` 16 (on a weapon: the freeze it lays is a quarter of the rolled one), `KIT_NOVA` 32 (on an explosion: a SUPERNOVA blast, which spares its own team half the damage by team colour), `KIT_RIDER` 64 (on a weapon or effect: with the Gameplay Fixes setting on it rides the walker who owns it and goes with him: while he lives it fights for whatever side he is on now; the core pack sets it with `gf.rides` where it makes a ring of protection, a mace, a boomerang, a hook blade, a scare, IMMOLATE's fire or a returning knife's probe, and the F2 cheat on its shield; a pack class's guard that rides its owner is marked so that it goes with him, and unmarked it keeps the colour it was made with, so with the setting on it turns on its owner once he is charmed). Separate from the classic bit flags: a corpse stain never inherits it and a transform never wipes it. Rides every snapshot. |
| `set_kit_state(n)` | Writes the byte. A change of the HIDDEN bit goes through `set_hidden`, so it may be turned away (a possessed body never hides); the other bits land as written. |
| `hidden() → bool` | The HIDDEN bit: the walker does not act, is out of the collision table, is skipped by every finder and target scan, cannot be hit, and is drawn only to its own team. It stays in snapshots. |
| `set_hidden(v)` | `v` is a boolean or `0`/`1`. Hides or reveals (a revealed walker rejoins the collision table unless it is ignored or dormant). Refused for a walker whose possession partner is hidden. |
| `possess_link() → int` | The entity id of the walker's possession partner, 0 when none. Resolve it with `og.find_by_id`. |
| `possess_ticks() → int` | On a possessed host: the ticks left (0 = for good). |
| `last_attacker_id() → int` | The entity id of whoever last damaged this walker, 0 when nobody has. |
| `init_fire() → bool` | The engine's own attack start: turns toward the facing first, refuses while busy, otherwise starts the attack row so the weapon leaves at its end (`fire()` at once for a walker with no attack row). |
| `blocks_placement() → bool` | True for a weapon whose family declares `blocks_placement` (solid scenery: a bone wall, a war banner); false for anything else. A guard that cuts down incoming shots uses it to leave scenery standing (the core pack's guards ask it through `guard_passes_by` in `packs/core/lib/gameplay_fixes.lua`, which with the Gameplay Fixes setting on also leaves a door and a grown tree standing). |
| `alternate_cost(slot) → int` | The price of the slot's shifted alternate as this game sees it: 0 when the alternate has no price of its own (it costs the slot's price) or is not in play (a `new_kit` alternate with the setting off). `slot` outside 0..5 raises `alternate_cost index out of range`. |
| `cast_cost(slot [, shifted]) → int` | The price the engine gates the slot's cast on and charges, as this game sees it: 5000 (priced out) for a slot the New Specials setting takes out of play, 0 for a hidden or channelling walker's next press, the alternate's own price when `shifted` and it has one in play, else the slot's price. A bot gate's price check (`G.can_pay`) reads it. `slot` outside 0..5 raises `cast_cost index out of range`. |

### Combat and weapons

`damage()/set_damage(v)` `busy()/set_busy(v)`
`fire_frequency()/set_fire_frequency(v)`
`current_weapon()/set_current_weapon(v)`
`current_special()/set_current_special(v)`
`default_weapon()/set_default_weapon(v)`
`do_bounce()/set_do_bounce(v)` — **weapons only**; errors on any other order.

`can_approach_weapon_range(objective) → bool` is the read-only eligibility
query used when an AI may have to approach a non-living objective before it
fires. It finalizes a detached current-weapon profile through the same loader,
owner level/stat scaling, and cardinal/diagonal scaling as a real shot. It then
traces the living's current movement step toward the objective and answers
false when water blocks that approach before the weapon's exact
`trunc(stepsize) * lineofsight` range. Dry terrain never rejects the query:
ordinary `COMMAND_ATTACK` remains responsible for facing, walls, pathing,
mana, cooldown, animation, and the actual projectile ray. The probe has no
entity id, never enters an object list, consumes no RNG, and dispatches no
hooks. A family with either a Lua or native `customize_weapon` or
`on_fire_weapon` callback is conservatively ineligible because arbitrary
customization, launch rewriting, and launch vetoes cannot be safely dry-run.
A missing loader profile is likewise ineligible; a valid profile whose exact
range is zero remains valid (and can therefore reach an exactly overlapping
objective). Against water, the direct un-clamped full-step and one-pixel
approach attempts mirror the ordinary command; the query declines rather than
predicting its stateful perpendicular wall slide, so this rule may omit a
usable shooter but cannot reserve one that must enter water before getting into
range.

### References

`foe()/set_foe(h)` `leader()/set_leader(h)` `owner()/set_owner(h)`
`collide_ob()`. Setters accept `nil` to clear.

`set_owner(h)` raises a script error naming both walkers when this walker is
already on `h`'s owner chain (the link would close an owner loop); `nil` and
owning itself stay legal. A loop that reaches the game another way (a
snapshot) is cut where it closes the first time a climb meets it, so
`chain_head()` always answers.

`chain_head()` (read-only) answers the head of this walker's owner chain by
the game's one climb (Gameplay Fixes AP, #429), the person behind a blow (the
score gate's hero, experience and credit): up through every owner, a dead one
included, stopping at a self-loop and, with Gameplay Fixes on, at a charmed
walker. With the setting on friendliness does not read it: every walker
fights for the colour it wears (fix AZ). A walker with no owner is its own
head, so the answer is never `nil`.

`owner_elsewhere() → id, level_id` (or `nil`) names the owner this walker
was left by in another level of the mission, while he lives: his entity id
and the number of his level. It answers `nil` when the walker has an owner in
its own level, remembers none, or remembers one who is dead or gone. A thing
left standing reads its owner's values through it, inside
`og.in_level(level_id, fn)` with `og.find_by_id(id)`, and keeps its old rule
for a dead owner (the core meteor rain and bomb do; design 6.4).

`set_owner_by_id(id)` makes the walker of that entity id, in any level of the
mission, this walker's owner: pointed at when he stands in this walker's
level, remembered by id when he stands in another, so the hits and kills of
a thing made for him pay him (design 6.4). An id no level holds sets nothing.

### Actions

| Method | Result |
|---|---|
| `attack(target)` | `bool`. **Draws from the RNG** — reordering or short-circuiting it changes the stream. |
| `fire()` | New weapon handle, or `nil`. |
| `fire_pad_clear([weapon_family [, weapons_block]]) → bool` | Would `fire()` launch this living's weapon instead of meeting something on its pad? The pad `fire()` uses, probed quietly with a detached weapon of the same family, owner and team: own-team bodies pass; a wall, the map edge, an enemy living or a generator blocks, and so does a tree's crown or trunk unless the weapon flies or walks the forest (a rock does); every weapon crosses water; an enemy grown tree or weapon in flight passes too (the probe is a weapon, and a weapon passes another weapon-order body: the real `fire()` rolls for those and blocks 4 times in 10), and so does an enemy door with the setting off; with it on an enemy door blocks, as it blocks the real `fire()` every time (Gameplay Fixes BM). `weapon_family` (an `og.family_id("weapon", ...)` id) probes that weapon instead of the current one, for a cast that swaps a weapon in for its `fire()` (the archer's EXPLODING BOLT fires `core:fire_arrow`); an id outside the family slots is an error. With `weapons_block` true the question is strict: an enemy grown tree or weapon in flight on the pad (and with the setting off an enemy door) is in the way too, the roll `fire()` would make taken as lost (Gameplay Fixes AV; the elf's volleys and BARRAGE ask it, and since Gameplay Fixes BH every other rule of the core pack that asks a pad: `G.pad_clear_of_weapons`, and `G.summon_pad_clear` for its pad). No entity is made, nothing draws, nothing is eaten or opened. `false` for a non-living or a weapon the loader cannot make. A bot gate's question (see Terrain). |
| `fire_pad_answer([weapon_family [, weapons_block]]) → string` | What that pad holds, by the same probe: `"clear"` (the weapon would fly; `fire_pad_clear` is exactly this answer), `"terrain"` (the grid refuses it: a wall, the map edge, a tree the weapon cannot cross), `"body"` (an enemy living or a generator `fire()` would strike in melee, and with the setting on an enemy door, Gameplay Fixes BM), `"weapon"` (asked with `weapons_block` only: an enemy grown tree or weapon in flight, and with the setting off an enemy door), `"none"` (a non-living, or a weapon the loader cannot make). |
| `pad_room(order, family [, weapon_family]) → bool` | Is there room on the pad `fire()` would place this living's weapon on (the current one, or `weapon_family`) for a body of that order (`"living"`, ...) and family of its own, owned by it and on its team? The cast's own passability question (`og.query_passable` with the body) for a summon it stands where its weapon stands (the druid's SUMMON FAERIE), asked quietly with a detached body: an own-team weapon passes, an ally, an enemy living, door, tree or weapon in flight, a wall and an arrow slit block, water lets a flyer pass. Never asked with the caster's own body. No entity is made, nothing draws, nothing is eaten or opened. `false` for a non-living, or a weapon or body the loader cannot make; an unknown order word is an error. A bot gate's question (Gameplay Fixes AR). |
| `special()` | `true, nil` on success; `false, reason` on refusal. Player hook errors show as `SPECIAL SCRIPT ERROR`. |
| `death()` | `bool`. |
| `teleport()` | `bool`. |
| `teleport_ranged(range)` | `bool`. |
| `find_teleport_target()` | Handle or `nil`. **Treasures only** (errors otherwise). |
| `turn_undead(range, power)` | `int`: the number of undead destroyed; `-1` when no foe at all is within `range`; `-2`, only with the Gameplay Fixes setting on, when foes are in range but none of them can be turned (nothing is rolled and nothing should be spent). The roll's strength is `range * 40` with the setting off and `power * 160` with it on. |
| `undead_foes_in_range(range)` | `int`: the foes within `range` that TURN UNDEAD could turn (undead and not warded). Draws nothing, whatever the setting. |
| `do_summon(family, lifetime)` | Handle or `nil`. |
| `do_heal_effects(healer_or_nil, target, amount)` | — |
| `transform_to(order, family)` | — |
| `transfer_stats(target)` | — |
| `collide(other)` | `bool` — invokes the collision handler (this is `walker::collide`; the getter is `collide_ob()`). |
| `clear_myguy()` | — |
| `move_myguy_to(target)` | — |
| `set_difficulty(level)` | — |

### Exit pads into another level of the mission

A mission of several levels (an entry level and the interior levels it
leads to) runs them as one game. An exit pad whose destination is a level of
the mission is a door between two of them: it asks nothing and says nothing.
The core pack's `exit_on_eat` lets a player-controlled walker through, and a
computer-run walker only when its way out of the level names that pad.

| Method | Result |
|---|---|
| `mission_door()` | `bool`: is this walker a live exit pad that leads to another level of the mission it stands in? `false` for a pad that leads out of the mission, for a pad that names its own level, and for every pad of a level that is a mission of its own (those keep the exit prompt). |
| `way_leads_through(pad)` | `bool`: does this walker's way out of its level name that pad? A bot with nobody to fight in its own level is given a way toward the nearest level that holds someone it would fight (on the players' side any such level, otherwise an awake one by awake levels); a follower whose leader went to another level, or a summoned creature whose owner did, is given a way toward that level. Draws nothing. |
| `pass_door(mover)` | `bool`: queues `mover`'s move through this pad, applied after every level's turn. It lands on the destination's first pad that leads back, else on the spot the destination's first team-0 start marker had when the mission was loaded, else at its centre, or on the nearest clear cell around that spot; it arrives latched to the pad it lands on, so it goes back only by stepping off and on again. `false`, and nothing queued, for a pad that leads out of the mission and for a refused move (a second move of the tick, or a mover already in that level). |

## Statistics (`s_` prefix, called on the walker)

The `statistics` record is flattened onto the walker handle.

> **Deprecation (style contract S6).** The `s_*` getter/setter spellings
> leak the 1995 struct layout and are **legacy aliases**: they keep working
> indefinitely (removing them would break out-of-tree packs), but new and
> refactored code uses the [property spellings](#properties) where one
> exists (`self.hp`, not `self:s_hitpoints()`) and the fused verbs
> (`add_frozen_stun`, `heal_clamped`) instead of get→combine→set chains.
> The methods below that have no property or fused-verb replacement
> (command queue, bit flags, special costs, the raw/read-only extras) are
> not deprecated — they are the API for what they do.

**Float-valued**: `s_hitpoints s_max_hitpoints s_magicpoints
s_max_magicpoints s_armor s_magic_per_round s_heal_per_round` — each with
`s_set_*`.

**Integer-valued**: `s_level s_weapon_cost s_frozen_delay s_current_distance
s_last_distance s_max_heal_delay s_current_heal_delay s_max_magic_delay
s_current_magic_delay` — each with `s_set_*`.

**Read-only extras**

| Method | Meaning |
|---|---|
| `s_frozen_delay_raw()` | The unmasked value. Negatives are the thaw-immunity phase that the plain `s_frozen_delay()` getter hides (the orc howl needs the raw number). |
| `s_old_family()` | Pre-transform family — how cleric resurrect restores a corpse's original family. |
| `s_controller()` | The walker that owns this stats record, or `nil`. |
| `s_name()` / `s_set_name(str)` | Entity name string. |

**Fused verbs**

| Method | Meaning |
|---|---|
| `add_frozen_stun(n)` | `s_set_frozen_delay(og.combat.stun_total(s_frozen_delay_raw(), n))` fused into one call, in exactly that order: RAW read (thaw-immunity negatives are seen by the policy, not masked to 0 first), `stun_total`'s discard/cap, then the short-narrowing setter. The universal application pattern for orc-yell-style stun adds. |
| `heal_clamped(amount [, source])` | The self-heal cluster (orc eat-corpse shape), fused in exactly this order: (1) `s_set_hitpoints(og.fadd(s_hitpoints(), amount))`, (2) `do_heal_effects(source, self, og.i16(amount))` — the marker carries the FULL amount, int16-narrowed, even when the clamp follows, (3) clamp to `s_max_hitpoints()`. `amount` is an integer; `source` may be omitted or `nil` (only the target's marker lands then). Requires an active world BEFORE any mutation. |

**Specials and flags**

`s_special_cost(i) → int` and `s_set_special_cost(i, v)` — `i` must be in
`[0, og.C.NUM_SPECIALS)`, out-of-range is an error, not a clamp. These read
and write the raw stamped price: a slot the New Specials setting hides still
reads its declared cost here, and a priced alternate's cost is not in it.
`s_query_bit_flags(flag) → bool` and `s_set_bit_flags(flag, 0|1)`, with flag
values from `og.C.BIT_*`.

**Command queue**

| Method | Meaning |
|---|---|
| `s_add_command(cmd, iterations, info1, info2)` | Append. |
| `s_force_command(cmd, iterations, info1, info2)` | Prepend as a forced command. |
| `s_set_command(cmd, iterations, info1, info2)` | Replace. |
| `s_clear_command()` | Empty the queue, reset the weapon to the default and clear the leader. Never touches the team: a charm ends on its `charm_left` timer (#317). |
| `s_has_commands() → bool` | |
| `s_do_command() → int` | Execute one queued step. The only binding that *runs* the queue; the rest only edit it. |
| `s_force_fright(iterations, info1, info2)` | The ghost-scare fright injection (`statistics::force_fright`). NOT interchangeable with `s_force_command`: it MERGES into an existing forced `COMMAND_WALK` at the queue front so overlapping scares cannot stack end to end. Does nothing to a fearless walker (`og.fearless`). |
| `s_front_command() → int` | The front queue entry's command type, 0 when the queue is empty. |
| `s_refresh_front(iterations, com1, com2)` | Rewrites the FRONT entry's lease and payload in place, never its type and never growing the queue (the refresh-in-place idiom a mode director uses when `s_front_command()` already answers the wanted type). Errors on an empty queue. |
| `s_forward_blocked([quiet]) → bool` | Is the one-pixel step along `curdir` blocked? Without `quiet` (or `false`) it is the classic probe and keeps its side effects: a body in front gets `collide()` (a living starts a swing), a treasure is eaten, a keyed door opens. `quiet` `true` gives the same answer with none of them and no draw. |

## Guy record (`g_` prefix)

Called on a **walker that has a guy** (`has_guy()`; otherwise the call errors
with `walker has no guy record`):

`g_strength g_dexterity g_constitution g_intelligence g_armor g_exp
g_total_shots g_scen_shots g_total_hits g_scen_hits` — each with `g_set_*`.
Read-only: `g_level()`, `g_name()`.

| Method | Meaning |
|---|---|
| `g_update_derived_stats(walker)` | Recompute the walker's derived stats from the guy record. |
| `g_upgrade_to_level(level [, set_xp])` | `guy::upgrade_to_level`. `set_xp` defaults to true. Re-dispatches the family's `level_up` hook internally; the nested VM entry is fine (budgets arm on the outermost call only). |

**The guy handle passed to `level_up` carries a smaller set**: `g_strength`,
`g_dexterity`, `g_constitution`, `g_intelligence`, `g_armor` (each with
`g_set_*`), plus read-only `g_level`, `g_exp`, `g_name`. The shot/hit
counters and the two methods above are not on it. `level_up` typically
delegates to `og.apply_level_up(guy, diff, str, dex, con, intel, armor)`,
which accepts either a guy handle or a walker.

## World API (`og.*`)

### Spawning

| Function | Result |
|---|---|
| `og.add_ob(order, family [, atstart])` | Handle or `nil`. Adds to the ob list (weapons go to the weapon list). Dispatches `on_entity_spawn` for livings and generators. The new thing has team 0 (red) and no owner. With the Gameplay Fixes setting on an owner no longer gives a made thing its side (fix AZ): a thing made here and given an owner with `set_owner` but no `team` fights for red, so give it its maker's team (a core-pack script calls `gf.made_by`). |
| `og.add_fx_ob(order, family)` | Handle or `nil` — fx list. |
| `og.add_weap_ob(order, family)` | Handle or `nil` — weapon list. |
| `og.summon(self, order, family)` | Handle or `nil` — spawns at the summoner with `owner` set and the summoner's team; with the Gameplay Fixes setting on that team is its side for good, it does not follow its summoner afterwards (fix AZ). |
| `og.summon_configured(self, order, family, opts)` | `og.summon` plus the standard configuration cluster (soldier-boomerang shape), applied in this FIXED order: `ani_type` (char narrowing), `lifetime` (int32), `hp_add` (float add onto hitpoints), `max_hp_from_hp` (truthy: copy hp into max hp), `damage_add` (float add onto damage). Absent keys apply nothing; every present key is type-checked and an unknown key is an error BEFORE the summon happens (a typo'd option must not half-configure a live entity). A failed summon answers `nil` exactly like `og.summon`. |

`order` is the same string vocabulary as `og.register_hooks`; `family` is a
**byte**, so resolve it with `og.family_id` first.

### Queries

| Function | Result |
|---|---|
| `og.find_near_foe(self)` | Handle or `nil`. First foe met by the searcher's obmap spiral; nearest foe if the spiral finds none or leaves the map. |
| `og.find_nearest_blood(self)` | Handle or `nil`: the nearest live blood stain whose squared centre distance from `self` is under 800 (about 28 px). Draw-free. |
| `og.blood_in_reach(self)` | Array — every stain `og.find_nearest_blood` would consider (a live stain whose squared centre distance from `self` is under 800, about 28 px), nearest first; equal distances keep fx-list order. Draw-free. |
| `og.foes_in_range(self, range)` | Array — the `for_each_foe_in_range` traversal. |
| `og.find_foes_in_range(list, range, self)` | Array, count. |
| `og.find_friends_in_range(list, range, self)` | Array, count. Other live friendly Living actors in range; excludes `self`. |
| `og.find_in_range(list, range, self)` | Array, count. |
| `og.find_foe_weapons_in_range(list, range, self)` | Array, count. Live hostile weapons in range; normal projectiles use list `"weap"`. With the Gameplay Fixes setting off allegiance follows the owner chain; with it on each weapon's own colour decides (fix AZ). |
| `og.oblist()` | Array of every entity in the ob list, in list order. `og.add_ob` and `og.summon` put every non-weapon here, effects included, so this is the list to scan for a live effect a kit spawned. |
| `og.fxlist()` | Array of the fx list, in list order: what `og.add_fx_ob` adds (flags, exit pads, balls, stains). |
| `og.weaplist()` | Array of the weapon list, in list order. |
| `og.find_by_id(id)` | Entity id → handle; `nil` for 0, an absent id or one already swept. |
| `og.owned(caster, order, family)` | Count, first. The live walkers of that order (an `og.C.ORDER_*` number) and family (an `og.family_id` byte) whose owner is `caster`, or who remember him as the owner they were left by, counted over every level of the mission in a fixed order (a lone level answers for itself); weapons come from each weapon list (only tangible ones, as `og.find_in_range` finds them), everything else from each object list. `first` is the first of them, in list order, in the level being run, or `nil`. Use it for a caster's caps, so a level change does not give fresh ones. |
| `og.living_count()` | `int`: the mission's head-count, the livings of every level of the mission, asleep or awake (each level's living counter, summed); a lone level answers its own. It is the count that throttles spawning: a generator's roll and its stop at `og.C.MAXOBS` read it, and so does a big slime's split. NOT derivable from an `og.oblist()` scan — the counter can legitimately drift (an editor map resize erases livings without decrementing), and `og.oblist()` lists the level being run only — so a script that needs the head count reads this. |
| `og.remaining_foes(self)` | `int`. |

`list` selects which world entity list to scan: `"ob"`, `"weap"`, or
`"fx"`. Any other string is an error. All arrays are in the engine's list
order; walk them with `for i = 1, #t` (there is no `pairs`).

### Terrain

`og.query_passable(x, y, self)`, `og.query_grid_passable(x, y, self)`,
`og.query_object_passable(x, y, self)` — all `→ bool`, all take pixel
coordinates. `og.query_object_passable` **draws from the RNG** through the
obmap miss roll.

Every probe in this section answers for the level being run; probe another
level of the mission inside `og.in_level`. A level has no floors, so none of
them takes a floor: a call that still passes the floor argument these probes
once took (a fourth argument to the three above and to
`og.spawn_spot_clear`, a third to `og.query_genre` and
`og.scrub_corpse_stain`, a sixth to `og.body_spot_near`) is a script error
that names the probe, whatever the value, `nil` included, and the probe
reads and changes nothing.

`og.spawn_spot_clear(ent, x, y) → bool` is the placement probe:
can `ent` stand at pixel `(x, y)`? It eats nothing and opens nothing (never
use `og.query_passable` to probe: its collision route can eat a drumstick or
pick up a flag).

The same rule (never `og.query_passable` for a probe) has three more probes,
each draw-free and eat-free:

- `og.quiet_passable(x, y, ent) → bool` is `og.query_passable`'s answer,
  asked quietly: no obmap miss roll (an enemy weapon in flight
  passes), no arrow-slit roll (the slit passes a weapon), no treasure eaten,
  no door opened (a door still blocks), no `collide()`. Ask it for a spot
  `ent`'s own box would step to.
- `og.body_spot_near(order, family, x, y, radius) → x, y | nil` asks
  where a body that does not exist yet would fit: a detached body of that
  family (its own box and flags) is put through the `og.spawn_spot_clear`
  rule, and never onto a delayed spawn. It tries `(x, y)`, then
  for `r = 1 .. radius` the eight offsets `(-r,0) (r,0) (0,-r) (0,r) (-r,-r)
  (r,-r) (-r,r) (r,r)`, and answers the first that fits. `family` is a byte
  (`og.family_id`); `nil` for a family the loader cannot make (no family of
  that order at that id; a living id is never stood in for by a soldier; a
  negative id, or one past the family byte (255)).
- `walker:fire_pad_clear([weapon_family [, weapons_block]]) → bool` and
  `walker:fire_pad_answer([weapon_family [, weapons_block]]) → string` (the
  walker methods above) probe the pad `fire()` would use, for the current
  weapon or a named one; the answer says whether terrain or a body is in the
  way, and, asked strictly, an enemy weapon-order body.
- `walker:pad_room(order, family [, weapon_family]) → bool` asks whether a
  summon of the walker's own of that family would have room where its
  weapon stands: the cast's own question with the summoned body, never the
  caster's.

`og.scrub_corpse_stain(x, y)` removes the fresh stain and life gem
dropped at a corpse's top-left corner, so the body cannot be raised again or
farmed for gem score; a stain a pending respawn is waiting on is kept.

`og.query_genre(tile_x, tile_y) → int` asks what the terrain *is*
rather than whether it can be walked on — compare the result against
`og.C.TYPE_*` (`TYPE_WALL`, `TYPE_WATER`, `TYPE_TREES`, …). It is the one
terrain call that takes **tile** coordinates, because the smoother it reads
does; divide pixels by `og.C.GRID_SIZE` first. Out-of-range tiles report
`TYPE_GRASS`, so there is no nil case. Open-water tiles and the water-dominant
`PIX_WATERGRASS_*` shoreline variants report `TYPE_WATER`; the inverse,
grass-dominant `PIX_GRASSWATER_*` corner variants report `TYPE_GRASS`.
Marsh remains the distinct `TYPE_MARSH`.

`BIT_SWIMMING` is deliberately narrower than `BIT_FLYING`: an entity whose
live stats carry it passes water in `og.query_grid_passable`, but it does not
pass trees, lava, wall sides, torches, columns, boulders, or decor marked
`BlocksGround`. The flag means that water is traversable, not that scripts
must ignore water contact; a mode can still use `query_genre` for drag or
other surface behavior.

### Family data

`og.family_flag(order, family_byte, flag_name) → bool | nil` — a read-only
view of living-descriptor flags, for scripts branching on another entity's
family traits. Only `order == "living"` is supported (anything else errors).
Recognised flags: `has_returning_weapon`, `is_undead`, `leaves_bloodspot`,
`is_stationary`. An unknown flag name is an error; an unpopulated family byte
returns `nil`.

**`og.tuning(self) → frozen table`** — the `tuning` map self's family
declared, for lifting balance constants out of behavior code:

```lua
og.family("living", {
  id = "mymod:brute",
  tuning = {
    yell_stun = 10,      -- integer → Lua integer
    heal_scale = 2.5,    -- decimal → Lua float
    eats_corpses = true, -- boolean
    label = "5",         -- a string stays a string
  },
})
```

```lua
local stun = og.tuning(self).yell_stun or 10
```

**`og.family_tuning(order, family) → frozen table`** — the same table for a
family named by order word (`"living"`, `"weapon"`, `"fx"`, ...) and byte,
when none of its walkers is at hand (the thief's mine cap while all his mines
stand in other levels). A family byte outside 0..255 is an error.

Key access only: reads are plain indexing, absent keys answer `nil` (so
scripts can carry defaults), writes raise `attempt to modify a read-only
table`, and no iteration is provided — the no-`pairs` rule never comes up.
A family that declared nothing gets an empty frozen table. Tuning is
LOAD-TIME pack content exactly like the rest of the descriptor: it rides
multiplayer pack transfer inside the declaration and never appears in a
snapshot, and identical values mean byte-identical sim.

### Animation tables

A consumer reads the row through these two calls rather than indexing a raw
table, because the bound accessor applies the `walker::ani_count` invariant
that protects the four `animate()` sites from snapshot-driven out-of-range
rows.

| Function | Result |
|---|---|
| `og.ani_frame(entity, row, index)` | The single frame value, or `nil`. `nil` means the walker has no animation table, or the row/index is bad; skip the `set_frame` call then. The sentinel slot itself is addressable (`index == length`), so a legitimately empty row reads back the `-1` sentinel. |
| `og.ani_row(entity, row)` | Array of the frames up to (excluding) the `-1` sentinel, or `nil`. An empty table means "present but zero-length" (`seq_len <= 0`); `nil` means no table, row past `ani_count`, a null row, or a missing sentinel. |

Row layout matches the built-in tables: `row = ani_type * 8 + curdir`.

### Sim events

| Function | Effect |
|---|---|
| `og.emit_sound(id)` | `og.C.SOUND_*`. A cue every machine hears, wherever its views are: a mode's or a level script's announcement. |
| `og.emit_positional_sound(self, id)` | An in-world sound placed at the walker `self` (any walker: the caster, the treasure, the blast): each machine hears it only while one of its own views shows that walker, as the old game played its sounds only on screen (#468). Use it for anything that happens at a place on the map. |
| `og.emit_notification(text [, duration [, target]])` | Integers and plain strings only — never format a float into sim-visible text. `target` is a walker (the line goes to whoever controls it) or a global player index; omitted, or any index outside `0..15`, broadcasts. |
| `og.emit_event(kind, a, b)` | Raw event; `kind` from `og.C.EVENT_*`. `a`/`b` default to 0. |

### World state

| Function | Result |
|---|---|
| `og.level_id()` | The number of the level being run. |
| `og.mission_levels()` | The level numbers of the mission, the entry level first, then the other levels in the order the mission holds them. A lone level answers `{ og.level_id() }`. |
| `og.level_awake(level_id) → bool` | Whether that level of the mission is awake: the entry level always is, any other level from the first tick someone from the players' side stands in it, or from the tick a script wakes it. A number that names no level of the mission is a script error. |
| `og.wake_level(level_id) → true` | Wakes that level of the mission, for a level whose foes come to the crew (a siege, an ambush): it wakes exactly as a hero's arrival wakes it, at the end of the tick, and takes its first turn on the next tick, its `on_load` first; `og.level_awake` reads `false` until the tick ends. It stays awake until the mission ends. Its foes then act and come up the stairs to the crew. A foe travels through awake levels only, so wake the levels that hold the attackers or the pacing generators, and every level between them and the crew's entry level. The answer is always `true`: the level is awake, or will be from the next tick. A level that is already awake stays as it is; a lone level answers `true` for its own number. A number that names no level of the mission is a script error, and so is a call while the pack loads or from a campaign hook. Call it from the entry level's `on_load` to wake a level on the mission's first tick. |
| `og.in_level(level_id, fn, ...)` | Calls `fn(...)` with that level of the mission as the level being run and returns what `fn` returns; see below. |
| `og.level_tick()` | Tick counter for this level. |
| `og.world_tick()` | The absolute world tick counter (snapshotted, so it survives a mid-level restore). In a mission it is the mission's clock, the same in every level. |
| `og.match_setting(name)` | A session setting by name, read from the live world. `"new_specials"` is the New Specials setting (1 on, 0 the classic kits); `"gameplay_fixes"` is the Gameplay Fixes setting (1 on, 0 the classic specials, bugs included); the match knobs (`"team_count"`, `"respawn_mode"`, `"time_limit"`, `"difficulty"` and the rest) are read the same way. |
| `og.level_done()` | `int`. |
| `og.game_ended()` | `bool`. |
| `og.my_team()` | The local team number. |
| `og.enemy_freeze()` / `og.set_enemy_freeze(v)` | The freeze bank. |
| `og.set_palette(id)` | Sets `current_palette_id`. Pair it with an `EVENT_SET_PALETTE` emit: the field alone changes no pixels. |
| `og.current_scenario()` | Current scenario number. |
| `og.level_completed(level) → bool` | Whether that level is in the completed set. |
| `og.world_can_exit_whenever() → bool` | The `TYPE_CAN_EXIT_WHENEVER` world flag. |
| `og.scenario_title(name) → string` | Reads a scenario's display title through the world's provider seam; `"none"` when there is no provider or the read fails, so a caller's existing fallback still works. |

`og.in_level(level_id, fn, ...)` runs `fn` as if that level were the level
being run: `og.oblist()`, `og.add_ob`, `og.rand` and the other world calls
reach that level (`og.rand` draws from that level's own stream, and the
caller's level's stream is untouched), handles of that level's entities
resolve and the caller's level's do not (see Entity handles), and the
mission's clock, score and settings read the same as outside. It works on a
sleeping level, without waking it. Calls nest; calling it for the level that
is already being run just calls `fn`. The instruction budget of the hook
that called it keeps counting. An error inside `fn` puts the caller's level
back before it reaches the caller, so `pcall(og.in_level, id, fn)` is safe.
A number that names no level of the mission is a script error, and so is a
call from a chunk's top level or from a campaign hook.

### Score, exit flow, CTF

| Function | Effect |
|---|---|
| `og.award_score(team, points)` | Bumps the team's score and emits `ScoreChange`. Teams outside the score table are silently ignored (the engine's `is_valid_score_team()` guard): any number outside 0..3, including one a byte would wrap onto a real team (256, -255). |
| `og.set_withdraw_request(level)` | Latches the exit pad's withdraw request (`withdraw_requested` + `withdraw_level` together). |
| `og.emit_exit_confirmation(prompt, dest_level [, is_withdraw])` | `RequestExitConfirmation` with the exit pad's payload. |
| `og.emit_withdraw_to_level(level)` | `WithdrawToLevel`. |

### Shared helpers

These engine helpers are exposed so pack code does not have to re-derive
them or risk changing their RNG draws.

| Function | Result |
|---|---|
| `og.soften(raw, knee, ceiling)` | `int` — the soft-knee cap. |
| `og.charm_duration(level_diff)` | `int`. Draws RNG. |
| `og.freeze_duration(level, con)` | `int`. Draws RNG. |
| `og.heal_amount(mp, level)` | `amount, cost`. Draws RNG. |
| `og.scare_duration(level)` | `int`. |
| `og.scare_radius(level)` | `int`. |
| `og.elemental_lifetime(level)` | `int`. |
| `og.image_lifetime(level)` | `int`. |
| `og.entity_display_name(self [, fallback])` | `string`. |
| `og.exp_from_action(self, target_or_nil, action, value)` | `int`. `action` ∈ `attack`, `kill`, `heal`, `turn_undead`, `raise_skeleton`, `raise_ghost`, `resurrect`, `resurrect_penalty`, `protection`, `eat_corpse`; anything else is an error. |
| `og.apply_level_up(guy, diff, str, dex, con, intel, armor)` | — |
| `og.apply_difficulty_scaling(self, level, hp, mp, dmg, armor)` | — Livings only. |
| `og.check_special_ai_distance(self, threshold) → bool` | Livings only. |

### New Specials verbs

All are RNG-free.

| Function | Result |
|---|---|
| `og.possess(rider, host, ticks)` | `true`, or `false, reason`. The rider enters the host for `ticks` ticks (0 = for good, at most 32767): the rider hides and follows the host, the host fights on the rider's team, and a seat that drove the rider now drives the host. Reasons: `CANNOT POSSESS` (rider and host the same walker, either not a living, or the rider dead, hidden, dormant, already linked or charmed), `NO HOST IN REACH` (host dead, hidden or dormant), `ALREADY POSSESSED`, `UNDEAD RESIST`, `HERO RESISTS` (a seat drives the host), `HOST IS CHARMED`. A rider a script marks dead without its `death()` ends the ride at the host's next act: the host goes home, the rider's body stays hidden. A ride that ends with the rider dead, either way, sends a seat that drove the host to the dead rider, so the player is handed the next hero as after any death. |
| `og.release_possession(ent)` | Ends the possession from either side and answers the rider, or `nil` when `ent` was not in one. |
| `og.fearless(ent) → bool` | The walker never flees: it carries `KIT_FEARLESS`, or (setting on) it stands within a friendly live weapon's `rally_radius`. |
| `og.map_size()` | `pixmaxx, pixmaxy` of the level being run. |
| `og.line_clear(a, b) → bool` | No wall between the two walkers' centres. |
| `og.swap_places(a, b) → bool` | The two walkers trade position. Probes nothing (nothing underfoot is eaten); `false`, nothing moved, for a dead, dormant or hidden walker or the same walker twice. |
| `og.rejoin_obmap(ent)` | Puts a walker a kit took out of the collision table back at its current spot (never a dead, dormant, hidden or ignored one). |
| `og.timer_seconds(ticks)` | Whole seconds, rounded to the nearest: the HUD's countdown rule (`og::sim::timer_seconds`), for a refusal that names the seconds left. |

### `og.combat.*` — combat_math.h, bound directly

Draw-free bindings over the `og::combat` constexpr helpers in
`include/openglad/core/combat_math.h` — the formulas pack scripts used to
re-implement by hand or compose from `og.soften` plus copied constants.
Prefer these over spelling the formula out: the knee/cap policy then has
exactly one definition. (The four flat spellings that predate the namespace
— `og.scare_duration`, `og.scare_radius`, `og.elemental_lifetime`,
`og.image_lifetime` — stay as they are; new combat_math surface lands here.)

| Function | Engine formula (`combat_math.h`) |
|---|---|
| `og.combat.yell_radius(level)` | `yell_radius` — orc yell radius, `160 + 20*L` px, flat cap 420. |
| `og.combat.stun_total(cur_raw, add)` | `stun_total` — orc yell stun accumulator over RAW `frozen_delay`: `cur_raw < 0` (thaw immunity) discards the add; negative adds count as 0; monotonic cap at 150 (an over-cap value is answered unchanged). |
| `og.combat.bomb_damage(level)` | `bomb_damage` — thief bomb, `soften(15*(L+1), 210, 300)`. |
| `og.combat.cloak_total(cur, gain)` | `cloak_total` — thief cloak accumulator, `max(cur, min(cur + gain, 350))`; never reduces a potion-granted over-cap value. |
| `og.combat.glow_bonus(level)` | `glow_bonus` — cleric glow lifetime bonus, `110*L`, FLAT cap 2200 (deliberately not a soften). |
| `og.combat.druid_faerie_lifetime(level)` | `druid_faerie_lifetime` — `soften(50 + 40*L, 570, 800)`. |
| `og.combat.skeleton_lifetime(level)` | `skeleton_lifetime` — `soften(125 + 40*L, 645, 900)`. |
| `og.combat.ghost_raise_lifetime(level)` | `ghost_raise_lifetime` — `soften(150 + 40*L, 670, 925)`. |

## Pack lib modules (`og.use`)

The sandbox strips `require` on purpose, so shared helpers used to be
impossible — every chunk was an island and duplication was forced. The
engine-provided replacement: a pack may ship modules as
`packs/<id>/lib/<name>.lua`, and a chunk of that pack binds them with

```lua
local common = og.use("living_common")
```

Rules, each of which is deterministic by construction:

* **Load once, eagerly, in order.** Every new VM loads each registered
  module exactly once — pack-id-lexicographic, then filename-lexicographic,
  before any pack script runs — and memoizes the export `og.use` answers.
  A module may `og.use` a later module of its own pack; it loads on demand
  inside that load, once.
* **`return` your exports.** A module must end with
  `return <table of functions/constants>`; falling off the end is a load
  error. A non-table export (a bare constant) is allowed and passes through
  unwrapped.
* **Exports are frozen.** The returned table is served as a read-only view:
  writes raise (`attempt to modify a read-only table`), `#` works, the
  metatable is fenced. The freeze is shallow — which is not an invitation:
  lib modules must be PURE (tables of functions and constants, no
  chunk-level mutable state). That is cookbook R6 at the module boundary;
  the shallow freeze cannot detect mutable closure upvalues.
* **Pack-relative.** A chunk of pack P resolves P's modules only; the error
  for a missing module names the expected path
  (`packs/<id>/lib/<name>.lua`).
* **Load-time only.** `og.use` works while a pack chunk (script or module)
  is loading and errors at dispatch time — bind modules to locals at the
  top of the chunk. A dispatch-time `og.use` would be hidden coupling the
  reader cannot see.
* **Same fences as every chunk.** Text-only compile, instruction/memory
  budgets, fresh isolated environment per module (modules communicate
  through exports, never globals). Cycles are detected
  (`circular dependency on module '...'`) and a failed module latches: every
  later `og.use` of it errors the same way instead of re-running it.
* **They ride everything automatically.** Lib files are ordinary pack
  content: the multiplayer transfer manifest ships them, the coverage
  denominator counts them, and the statement-per-line lint scans them —
  the same as `scripts/`.

## Level scripts

```lua
og.register_level_hooks(level_id, {   -- level_id -1 = every level
  on_load         = function(level) ... end,
  on_tick         = function(level, tick) ... end,
  on_entity_death = function(ent, killer, killer_team) ... end,
  on_entity_spawn = function(ent) ... end,
  on_damage       = function(target, attacker, amount, striker) ... end,
  on_mode_init    = function(level) ... end,           -- scripted modes
  on_mode_tick    = function(level, tick) ... end,     -- scripted modes
  on_respawn      = function(ent) ... end,             -- scripted modes
  on_lineup_stage = function(level) ... end,           -- the lineup stage
})

og.set_entity_hooks(ent, { on_death = function(ent) ... end })
```

- `on_load` fires on the first tick of the level **on this peer** — fresh
  start and mid-join alike. Derive everything from the world and make it
  idempotent.
- `on_tick` fires every tick, before entity acts.
- `on_entity_death` fires for **living and generator** deaths. Generators
  dispatch it after their death FX, so the hook observes the same world a
  living-death hook would; a pillar or tower falling is an event, not
  something to poll for. `killer` and `killer_team` name the last blow's
  credited walker (the topmost living on the hitter's owner chain) and its
  team, stamped within 48 ticks of the death; `killer_team` is -1 for an
  environment death. With the Gameplay Fixes setting on the team is the
  colour of the thing that struck, also when no living was behind it
  (`killer` `nil`), so a mode that pays kills should read `killer_team`, not
  test `killer` for `nil`.
- `on_entity_spawn` fires only for sim-authored living/generator spawns
  through `add_ob`. Snapshot and replay insertion paths bypass it and stay
  silent.
- `on_damage` gates each hit before it lands. Return `nil` (or nothing) to
  keep `amount`, a number to replace it (clamped to 0..32767, fraction
  truncated), or `false` to cancel the hit outright. `attacker` is `nil` for
  environment damage, and only the first return value is read. `striker` is
  the walker the blow comes from: the shot, the blast or the spell effect, or
  `attacker` itself for a melee blow. With the Gameplay Fixes setting on a
  thing fights for the colour it wears, or a thing that rides a walker for
  his (fix AZ), so a mode that asks whose blow it was by colour reads
  `striker:fights_for_team()`; `attacker`, the owner one hop up, is the
  person behind it.

  **`return 0` is not a cancel.** Zero is a replacement amount: the hit still
  lands for zero damage, the target still retaliates, and the engine still
  runs its own `hp <= 0` death check afterwards — so a zero-damage hit on a
  target that is already at 0 hp kills it. Return `false` when the hit must
  not happen at all, and check the target's hp before returning 0. (That
  death check is unconditional and belongs to the engine, not to the hook: a
  classic hit fully absorbed by damage reduction reaches it the same way with
  no hook registered.)
- `on_mode_init`, `on_mode_tick` and `on_respawn` are the scripted-mode hooks.
  `on_mode_init` runs once, when the host stages the match (#218 staged
  lobby: the lobby assembles the real world before GO and the VIEW LEVEL
  preview reads that world; worlds that never stage — unit fixtures, the
  dedicated server's later levels — run the same hook lazily at their first
  tick). Its success is the activation condition, and it builds its own
  census over the live world (`og.oblist`/`og.fxlist`/
  `og.respawn_anchor_count`/`og.match_setting`; the shipped modes share
  `mode_match.census_inputs`) and folds its activation decision in-body —
  an init that errors is contained: the mode stays inactive and classic
  rules own the level. `on_mode_tick` runs after entity acts each tick; and
  `on_respawn` runs after the respawn engine revives an entity in place, so
  the hook can reposition it.
- `og.respawn_anchor_count(team)` and `og.respawn_anchor(team, i) → x, y,
  level_id` read a team's respawn anchors: its start markers, from every
  level of a mission in level order (`i` is 0-based; past the count is a
  script error). `level_id` is the number of the level the marker stands
  in, the level being run's own in a lone level. A walker is put on an
  anchor of its own level with `setxy` after an `og.spawn_spot_clear`
  probe; an anchor in another level is reached with
  `w:send_to_level(level_id, x, y)`, which moves the walker at the end of
  the tick and finds it the nearest clear spot there. That anchor cannot be
  probed first (the walker's handle reads as gone inside another level), so
  when nothing within four rings of it is clear the move is refused and the
  walker stays where it was. The shipped modes' placement (`core:lineup`'s
  `place_at_anchor`, and CTF's) does exactly that: it answers `true` once
  the move is queued, and a refused move is followed by no ring walk and no
  teleport.
- An exact-level registration shadows a wildcard (`-1`) one **per hook kind**.
- In a mission of several levels, `on_load`, `on_tick`, `on_entity_death`,
  `on_entity_spawn` and `on_damage` belong to each level: they are looked up
  by the number of the level they happen in, with that level being run, and
  `on_load`/`on_tick` run only for an awake level (a level's `on_load` runs
  on the tick it wakes). `on_mode_init`, `on_mode_tick`, `on_respawn` and
  `on_lineup_stage` belong to the mission: whichever level they run in, they
  are looked up by the entry level's number. `on_mode_init` and
  `on_lineup_stage` are handed that number, `on_mode_tick` that number and
  the entry level's tick count (the mission timer), and `on_respawn`, as
  everywhere, the revived entity. Every level
  shares one script VM, so an entity hook set with `og.set_entity_hooks`
  fires when its entity dies in whatever level it is by then.
- `og.set_entity_hooks` requires a tracked entity (`og.entity_id(h) ~= 0`).
  The registration is consumed when it fires, so a dead entity id never fires
  twice. Register them from `on_load` or `on_entity_spawn` after selecting
  entities via `og.oblist()`, position, or family.
- Win/lose logic belongs in `on_tick` via the world-state getters.
- Registering a table with no hook at all (`{}`) is a load error, and so is
  any key that is not one of the nine names above: a misspelled one
  (`on_tik` beside a valid `on_load`) gets a did-you-mean, a non-string key
  says so, and the refused call installs nothing. The declaration pass
  checks the keys too, so a family chunk's typo rejects its pack.
  `og.set_entity_hooks` refuses any key but `on_death` the same way, as a
  script error at the call.

A campaign ships level scripts inside its embedded pack
(`packs/<pack_id>/scripts/` in the campaign zip), keyed by its level ids. The
pack mounts and unmounts with the campaign.

## Constants (`og.C.*`)

| Group | Members |
|---|---|
| Orders | `ORDER_LIVING ORDER_WEAPON ORDER_TREASURE ORDER_GENERATOR ORDER_FX` |
| Commands | `COMMAND_` + `WALK FIRE RANDOM_WALK DIE FOLLOW RUSH MULTIDO QUICK_FIRE SET_WEAPON RESET_WEAPON SEARCH ATTACK RIGHT_WALK UNCHARM` |
| Stat bit flags | `BIT_` + `FLYING SWIMMING ANIMATE INVINCIBLE NO_RANGED IMMORTAL NO_COLLIDE PHANTOM NAMED FORESTWALK MAGICAL FIRE ETHEREAL` |
| Animation types | `ANI_` + `WALK ATTACK TELE_OUT TELE_IN SKEL_GROW SLIME_SPLIT EXPLODE GROW GLOWGROW GLOWPULSE EXPAND_8 DOOR_OPEN SCARE BOMB SPIN` |
| Act types | `ACT_` + `RANDOM FIRE CONTROL GUARD GENERATE DIE SIT` |
| Sounds | `SOUND_` + `BOW CLANG DIE1 BLAST SPARKLE TELEPORT YO BOLT HEAL CHARGE FWIP EXPLODE DIE2 ROAR MONEY EAT` |
| Sim event kinds | `EVENT_` + `PLAY_SOUND NOTIFICATION SET_PALETTE REQUEST_REDRAW DAMAGE_TILE` |
| Combat caps | `SHOT_DRAIN_CAP MP_POOL_DAMAGE_CAP ENEMY_FREEZE_BANK_CAP STARBURST_ADD_CAP MACE_LIFE_CAP SPRINKLE_REFRESH_OWNER_LEVEL SPRINKLE_REFRESH_FLOOR` |
| Facings | `FACE_` + `UP UP_RIGHT RIGHT DOWN_RIGHT DOWN DOWN_LEFT LEFT UP_LEFT`, plus `NUM_FACINGS` |
| Terrain genres | `TYPE_` + `GRASS WATER TREES DIRT COBBLE GRASS_DARK DIRT_DARK WALL CARPET GRASS_LIGHT AIR GLASS DROP_BLOCK ZSTAIRS SNOW LAVA MARSH ASH UNKNOWN` |
| Kit marks | `KIT_` + `HIDDEN FEARLESS WARD CHANNEL` (the `kit_state()` bits) |
| Misc | `GRID_SIZE NUM_SPECIALS MAXOBS` |

## Script errors and logging

Two engine behaviors you will meet the first time a pack misbehaves:

- **Errors are traced, bounded and de-duplicated.** Every occurrence traces
  under the `script_error` category with its source location and message —
  that is the live signal and it never collapses. The stored record vector is
  capped at `kMaxStoredScriptErrors` (64) *distinct* `(where, message)` pairs;
  a repeat bumps that record's `count` instead of appending, and occurrences
  past the cap only increment `dropped_error_count()`. So a hook that errors
  every tick on every instance costs one record, not one per tick, and the
  first errors — the ones that explain the break — are the ones kept.
- **A family hook's first failure prints one operator line.** It reads
  `class pack: family hook hook:<name> FAILED — treated as absent, ...` and
  says which of two things followed: the engine's default ran in the hook's
  place, or the hook has no engine default and nothing ran. Either way the
  changes the hook made before its error stay.
- **The log transcript is a bounded tail.** `og.log`/`print` always traces
  under the `script` category, but the stored transcript keeps only the most
  recent `kMaxStoredScriptLogLines` (512) lines, evicting oldest-first, with
  the evicted count in `dropped_log_line_count()`.

Both stores live on the `ScriptHost` and are per-world (server world and
local mirror have separate VMs, the same isolation rule as the obmap).

## Worked example: a complete class pack

`docs/modding/examples/emberwisp/` is a runnable pack you can read end to
end in a few minutes. Nothing in it is inherited from a core family: it
ships its own sprite sheet, its own animation table, its own descriptor data
and its own behavior.

```
docs/modding/examples/emberwisp/
├── families/emberwisp.lua    one living family: data, hooks and its special
└── sprites/
    ├── emberwisp.png         16x16, 8 frames, indexed to the engine palette
    └── emberwisp.json        Aseprite "Hash" sidecar describing the frames
```

The declaration is written in the current idiom
([lua-style.md](../lua-style.md)): walker properties, `og.tuning`, a
`specials` table, `og.rand` where the bound is a positive literal and
`og.rand0` where tuning can drive it to zero, and the `add_frozen_stun`
fused verb. It deliberately does *not* use `og.use` — that is for helpers
shared by two or more files (S4), and a one-script pack keeps helpers
local. `packs/core/lib/` has the real modules.

It deliberately sits outside `packs/`, because everything under `packs/` is
mounted at startup and a new living family would change the hire menu, the
registries and the auto-assigned wire ids of the shipped game. Mount it
explicitly instead — the mount point is what fixes the pack id and makes the
`sprite` path resolve:

```cpp
og::resources::mount("docs/modding/examples/emberwisp", "packs/emberwisp/", 1);
og::resources::refresh_pack_scripts();      // re-evaluates and reinstalls
og::resources::note_sprite_source_changed(); // raw mounts don't auto-bump
loader.reload_graphics_if_stale();          // picks up the pack's sprites
```

(A campaign-embedded pack needs none of this by hand: mounting the campaign
bumps the sprite-source generation and every campaign-switch flow calls
`reload_graphics_if_stale()` — see `docs/ARCHITECTURE.md`, "Campaign-switch
reloads".)

Its README covers the art pipeline. The parts worth reading here are the
data block, the animation table, and the hooks — all three in one file.

### The family, in `families/emberwisp.lua`

```lua
og.family("living", {
  id = "example:emberwisp",
  wire_id = "auto",                   -- next free id >= 21 (weapons >= 22), deterministic;
                                      -- or an integer 0..255; anything else
                                      -- (300, -1, "61", "atuo") is a load error
  name = "EMBERWISP",                 -- THE identity hooks resolve against
  stats = {                           -- all six required
    strength = 8, dexterity = 14, constitution = 7,
    intelligence = 16, armor = 4,
    level = 1,                        -- starting level
  },
  combat = {                          -- all five required
    hp = 70,
    melee_damage = 11,
    stepsize = 5,                     -- px per step
    fire_delay = 9,                   -- busy ticks AFTER an attack;
                                      -- lower is faster
    fire_mp_cost = 2,                 -- MP per ranged shot
  },
  costs = {                           -- gold only
    hire = 400,
    train = { strength = 30, dexterity = 8, constitution = 30,
              intelligence = 8, armor = 60 },
  },
  specials = {                        -- order = slot; slot N at level
    { id = "flare_burst",             -- (N-1)*3+1, or `level = N`
      name = "FLARE BURST",           -- HUD string
      mp_cost = 5,                    -- engine-gated, engine-deducted
      cast = flare_burst },           -- the handler, right here
  },
  flags = { "FLYING", "FORESTWALK" },
  default_weapon = "core:fireball",   -- via the weapon registry
  init_max_magicpoints = 40,          -- the live max-MP knob (the usual
                                      -- maximum is 10 + INT*3)
  leaves_bloodspot = false,
  magic_damage_modifier = 0.5,
  death_message = "EMBERWISP GUTTERS OUT",
  sprite = "packs/emberwisp/sprites/emberwisp.png",  -- virtual-FS path
  animation = "emberwisp_motion",     -- this pack's own set, below
  playable = true,
  playable_order = 90,
  glyph = "✦",                        -- one UTF-8 codepoint
  glyph_ascii = "*",                  -- one byte, for ASCII terminals
  glyph_color = "yellow",
  glyph_bold = true,
  radar_color = 228,
  radar_jitter = 3,                   -- adds rand(3) — a real RNG call
  -- radar_ping = true,               -- styling only: an oversized pulsing
                                      -- SDL radar blip when already visible
                                      -- (render-side counter, rng-free)
                                      -- and a bold curses glyph (#209);
                                      -- it grants no radar visibility
  tuning = {                          -- balance data, read by the hooks
    flare_cost = 6.0,                 -- decimal → Lua float
    burn_floor = 10,                  -- integer → Lua integer
    burst_range = 80,
    stun_base = 4,
    stun_per_level = 8,
  },
  on_create = on_create,              -- the hooks, same table
  on_fire_weapon = on_fire_weapon,
})
```

Every key except `id` is optional, and an undeclared key changes nothing:
the installer copies the registry slot's current descriptor and patches only
what the declaration names. Every key it does NOT recognise is a load error
with a did-you-mean, so a typo cannot quietly do nothing. A list (`flags`,
`names`, the pack's `authors`, the `specials` list, `og.anims` frames and
each of their rows) takes positional entries only: `flags = { FLYING = true }`
is a load error naming `FLYING` (write `flags = { "FLYING" }`), and so is a
key that is not a position 1..n, such as `[0]`; the `specials` list's
named keys are `default_cast` and `ext`. The `tuning` block
is the family's own dial panel — `og.tuning(self)` serves it back to the
hooks as a frozen table, and it sits a screen above the function that reads
it.

### Its animation table

```lua
og.anims("emberwisp_motion", {
  rows = 16,                       -- two ani_types over eight facings
  frames = {
    { 0, 1, 2, 3, 2, 1 },          -- ani_type 0 (walk), facing 0
    -- ... facings 1..7, same list (the wisp has no directional art)
    { 4, 5, 6, 7 },                -- ani_type 1 (attack), facing 0
    -- ... facings 1..7
  },
})
```

Row index is `ani_type * 8 + curdir`; frames are indices into the sprite's
frame stack; there is no `-1` because the row's end *is* the end. Declaring
fewer rows than `rows` asks for repeats them **cyclically**, so two declared
rows over `rows = 16` would alternate walk/attack per facing rather than
filling eight of each — write every row out unless the cycle is exactly what
you want.

### Its behavior, in the same file

```lua
local C = og.C

-- Each wisp starts with a random slice of its ember already spent.
-- Exactly one draw, unconditional, so the RNG stream advances identically
-- on every peer (R4). The bound is a positive literal, so plain og.rand
-- is right — its error on n <= 0 is a tripwire worth keeping; og.rand0 is
-- for bounds that can legitimately reach zero (see flare_burst).
local function on_create(self)
  local spent = og.rand(16)
  self.magicpoints = self.max_magicpoints - spent
  self.ani_type = C.ANI_WALK
end

-- Returning false blocks the shot: a wisp below the flare cost cannot
-- fire. One that can flares into ani_type 1 — rows 8..15 of this pack's
-- own animation table.
local function on_fire_weapon(self)
  if self.magicpoints < og.tuning(self).flare_cost then
    return false
  end
  self.ani_type = C.ANI_ATTACK
  self:set_cycle(0)
  return true
end

-- Special 1, FLARE BURST: vent every point of ember above the burn floor
-- as a stunning flash. A refusal returns a short reason, so the engine skips
-- the special's descriptor MP cost and shows that reason to the player.
local function flare_burst(self)
  local t = og.tuning(self)
  local ember = og.trunc(self.magicpoints) - t.burn_floor
  if ember <= 0 then
    return false, "NOT ENOUGH EMBER"
  end
  -- Tuning is modder data: clamp it into a sane sim window before use.
  local range = og.clamp(t.burst_range, C.GRID_SIZE, 320)
  local foes = og.foes_in_range(self, range)
  for i = 1, #foes do
    -- One stun roll per foe, in list order (R4). The bound is tuning-
    -- driven and may be zero: og.rand0 answers 0 then WITHOUT advancing
    -- the stream (IRandom::next(0) semantics).
    local roll = og.rand0(self.level * t.stun_per_level)
    -- add_frozen_stun is combat_math.stun_total fused with the setter;
    -- the thaw-immunity discard and the 150 cap are its policy, not ours.
    foes[i]:add_frozen_stun(t.stun_base + roll)
  end
  self.magicpoints = self.magicpoints - ember
  self.busy = self:busy() + 4.0
  og.emit_positional_sound(self, C.SOUND_EXPLODE)
  return true
end

-- ...and the declaration above closes over them:
--   specials = { { id = "flare_burst", ..., cast = flare_burst } },
--   on_create = on_create,
--   on_fire_weapon = on_fire_weapon,
```

`self.magicpoints` reads the property, but the `busy` *read* stays
`self:busy()`: reads resolve method-first and `busy` is also a method name,
while the `self.busy =` write works for every writable property. The
arithmetic uses plain Lua operators; the `og.f*` and `og.div` shims are a
core-pack rule (cookbook R1–R3). Both `og.rand` and `og.rand0` appear, each
where its contract fits.

### Where to go for more

| Pattern | Read |
|---|---|
| A whole family, canonical style | `packs/core/families/living-00-soldier.lua` — one file: behavior, then the declaration that names it |
| Specials, `og.rand0`, tuning reads, `add_frozen_stun` | `packs/core/lib/orc_specials.lua` (the orc's HOWL and EAT CORPSE, shared with the orc captain), cast from `packs/core/families/living-14-orc.lua` |
| The New Specials kits (`new_kit`, priced alternates, setting guards, `on_kill`, helper markers) | `packs/core/lib/kit_*.lua`; the player and engine notes are in [new-specials.md](../new-specials.md) |
| `og.use` lib modules (shared preludes, parameterized AI gates, shared effect geometry) | `packs/core/lib/living_common.lua`, `packs/core/lib/ai.lua`, `packs/core/lib/effect_common.lua` |
| Level hooks, per-entity hooks, generator `customize_spawn` | `campaigns/concept/packs/concept.showcase/scripts/court.lua` |
| Every descriptor key, per order | [design doc §4](../lua-classpacks-design.md) |
| Naming, headers, comments, shim policy | [lua-style.md](../lua-style.md) (S1–S6) |

### One statement per line

The build checks shipped Lua with `scripts/check_lua_statement_lines.py`.
The rule exists for line coverage (see `scripts/coverage/README.md`):
`if low then flee() end` on one line makes the branch body share a coverage
point with the test that guards it, so a branch nothing ever takes reads as
covered. Write it out:

```lua
-- rejected by scripts/check_lua_statement_lines.py
if self:busy() > 0 then return false end

-- what to write instead
if self:busy() > 0 then
  return false
end
```

The rule is mechanical: no statement after `then` / `do` / `else` / `repeat`,
after a `;`, or on a function's header line, and no two statements run
together. An empty block (`function() end`, `if x then end`) is fine — it
hides nothing. The check runs on every build over `.lua` files under
`packs/`, `docs/` and `campaigns/` at any depth, `.lua` members of `.glad`
campaign archives, and the declared product-C++ `R"LUA(` chunks
(`scripts/lua_inventory.py` is the one list; a `.lua` under `tests/` or
`scripts/` is a fixture and is not linted).

### Two limits worth knowing before you design

- **A living family with no `sprite` has no graphics and cannot be drawn.**
  Sprite lookup tries `pix/<value>` first, then `<value>` as a virtual-FS
  path, and the frame sidecar is resolved with whichever prefix opened the
  PNG — so a pack's `.json` always sits beside its own `.png` and can
  neither shadow nor be shadowed by anything under `pix/`.
- **Pack families of the four non-living orders get only art, motion and
  hit points from their descriptor.** A declared `hp` is the family's base
  hit points, with or without art (the `hp` key above). Act type, stepsize,
  damage and line of sight for weapons/effects/treasures/generators come
  from the loader's `EntityDef` table, which pins core ids only; a mod
  weapon therefore starts at zero for all of them, and for its hit points
  when it declares no `hp`, and must set what it needs on the entity after
  spawning it. Living families do not have this gap — their loader stats
  come from the declaration's `combat` block.
