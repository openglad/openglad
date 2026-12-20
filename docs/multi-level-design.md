# Multi-level missions

Design, 2026-12-20. Replaces stacked floors inside one level
(`docs/z-axis-design.md`, `docs/floor-glide-design.md`) with several ordinary
levels that run together as one mission.

## 1. What the player gets

A **mission** is what the picker starts and what ends with the results screen.
Until now a mission was one level. A mission is now one or more levels that are
loaded together and joined by exits. A mission of one level plays exactly as
before.

1. **A level sleeps until someone from the players' side walks in.** Nothing in
   a sleeping level acts: no foe moves, no tent spawns, no script hook runs.
   From the moment it wakes it runs until the mission ends, whether or not
   anybody is still inside.
2. **Stairs, holes and exit pads carry you to another level.** A staircase puts
   you on the matching stair of the level above or below. An air tile drops you
   onto the level below. An exit pad that leads to a level inside the mission
   moves you there, with no question asked. An exit pad that leads out of the
   mission asks "Exit to ...?" and ends the mission, as today.
3. **Foes come after you.** A foe with nobody left to fight on its own level
   heads for the nearest awake level that has someone to fight, and takes the
   stairs to get there. A staircase is not a safe room.
4. **Your team comes too.** A teammate with nothing left to fight heads for the
   nearest level that still has foes, awake or asleep. A follower whose leader
   took an exit goes after the leader.
5. **Falls hurt as before.** The first level fallen is free; each further level
   of the same fall costs 15% of full health, capped at 50%, and a fall never
   kills a character at full health. Air with no level below it is a pit and
   kills.
6. **Shots do not leave their level.** A shot over an air tile flies on. Spell
   effects stay where they were cast.
7. **Levels can be stacked for the eye.** A level may name the level below it
   and the level above it. The game then draws them as storeys: the level below
   shows through air and glass, the level above casts its shadow, and the
   look-up key shows it. A level that was never visited shows frozen.
8. **The mission ends as a level ends today:** every foe in every level is
   dead, or an exit pad leading out of the mission is accepted, or the team is
   wiped out in every level.

## 2. Terms

| Term | Meaning |
|---|---|
| level | One `scenN.fss` with its own number, title, grid, objects and scripts. |
| entry level | The level a mission is named after. Its number is what exit pads, the save cursor and the picker use. |
| interior level | A level marked as belonging to whichever mission reaches it. Never listed, never completed on its own. |
| mission | The entry level plus every interior level reachable from it. |
| stack link | "The level below me is N" / "the level above me is N", with a tile offset. |
| stack | A chain of levels joined by stack links, bottom to top. |
| exit tile | A terrain tile that moves whoever stands on it along a stack link. |

## 3. Files

### 3.1 Level file version 12

`kScenarioVersion` becomes 12. The version-12 tail follows the version-11 tail
(the floor-count byte, always written as 1, and its one decor flag):

```
i16 below_id   i16 below_dx   i16 below_dy
i16 above_id   i16 above_dx   i16 above_dy
```

An id of -1 means no link; any other id of 0 or less reads as -1 with offset 0.
Offsets are in tiles: tile `(x, y)` of this level lies over tile
`(x + below_dx, y + below_dy)` of the level below, and under tile
`(x + above_dx, y + above_dy)` of the level above. The two ends of a link must
agree (`A.above = (B, dx, dy)` exactly when `B.below = (A, -dx, -dy)`).

The writer keeps its downgrade rule. A level with no stack link is written as
version 11, 10 or 9 exactly as today, so every existing single level saves to
the same bytes. The per-object floor byte is always written as 0 and the
per-object height bytes are no longer read. A version-12 file whose floor count
is not 1 does not load.

Grid names: `scen%04d` for a level number up to 9999, `lv%05d` above.

### 3.2 Interior levels

The type byte gains `SCEN_TYPE_INTERIOR = 0x80` (`GameWorld::TYPE_INTERIOR`).
An interior level:

* is skipped by `list_levels`, the level picker, the level count and the
  accessible-level set;
* is never marked completed, never becomes the save cursor, never appears as a
  destination on the results screen;
* may be the target of a stack link or of an exit pad.

Of the type byte only INTERIOR is per level. CAN_EXIT, GEN_EXIT, SAVE_ALL,
TOWER and SCRIPTED are mission rules read from the entry level; an interior
file's copies are ignored. The search for a protected character looks through
every level.

The exits of a mission are the pads, in any of its levels, that lead out of
it. The accessible-level scan and the editor's campaign check read them from
the whole mission and ignore pads that lead to a level inside it.

### 3.3 Which levels make a mission

`og::data::load_level` reads one file and never opens another level file. The
mission loader above it (`LevelRuntimeData::load`, and a headless entry point
beside it for tools and tests) loads level N and then its mission: breadth
first, every interior level named by a stack link or by an exit pad of a level
already in the mission. Order is fixed: the entry level is index 0; the rest
follow in discovery order (a level's below link, then its above link, then its
exit pads in object order).

A pad that names a level that is not interior does not pull that level in; it
leads out of the mission. Load errors, for play: a stack link that names a
missing level or one that is not interior; two ends of a link that disagree;
more than 32 levels. The editor instead drops such a link and says so.

### 3.4 Old files

A version 10 or 11 file with more than one floor still loads. `load_level`
returns it as a mission already built in the world it was given: the floor that
holds the most team-0 start markers (the lowest such floor on a tie; floor 0
when there are none) becomes the entry level and keeps the file's number; every
other floor becomes an interior level with a number from the reserved band
32000-32015, stack links between neighbours, offset 0. Objects keep the file's
order within their level. An object whose floor byte is not below the floor
count goes to floor 0. A file with more than 17 floors does not load.

The one-file writer never writes a band number: a link to 32000-32015 is
written as no link. Saving an imported mission from the editor gives its
interior levels real numbers first. Nothing writes a multi-floor file any more.

### 3.5 Numbers for interior levels

A number is free only if no level file in the package has it, interior levels
included. Shipped content uses `1000 + 10 * entry + k` (k = 1, 2, ...).

The tower: a tower floor's files are its mission. Interior storeys are numbered
`10000 + 2 * floor + (storey - 1)` (storey 1 or 2 above the entry). The
presence check follows the entry file's stack links and requires every
member's level file and grid; the delete removes the members with the entry,
so the fresh-run prune removes them too.

## 4. The running mission

### 4.1 Ownership

Each level is its own `GameWorld`. The entry level's world, the **root**, owns
the mission: an `og::mission::Mission` object held by the root holds the other
worlds, each on the heap. Everything that holds a world today
(`LevelRuntimeData`, `screen`, `GameServer`, `GameClient`, the fixtures, the
terminal clients, the parity runner) keeps holding one world, the root. A world
with no mission object is a mission of one level and takes none of the new code
paths.

```
GameWorld (root, index 0)
  mission_ : Mission
     members_ : GameWorld[1..N-1]     each knows its root
     awake_   : one flag per level
     transfer queue, routes, census
```

The mission object is part of a world's loaded content. The three steps that
carry a loaded world into another one (`replace_loaded_world_state`,
`LevelRuntimeData::attach_world`, `og::server::adopt_staged_world`) carry the
mission with it, drop the destination's old mission, re-point every member at
the new root, and give each member the context bindings and entity services
the root gets. The source is left a lone world. `GameWorld::clear()` drops the
mission. `GameWorld::move_entities_from` is never used on a world that has one.

`og::mission::root_of(world)`, `level_count(world)`, `level_at(world, index)`,
`index_of(world)`, `level_by_id(world, id)` work for lone worlds too.
`og::mission::find_by_id(world, id)` and `og::mission::tracks(world, walker)`
look through every level; `GameWorld::find_by_id` and `tracks` stay one level.

Helpers that deploy a crew or count a side (the server's team spawn, the text
client's, the test fixtures') walk every level of the mission.

### 4.2 What belongs to a level and what to the mission

Per level: terrain, decor, smoother, the three entity lists and the dead list,
the collision map, the reach maps, `rng_`, `level_tick_count_`, the on-load
latch, `living_count`, id, title, par, the INTERIOR bit, stack links, dirty
tiles, removed-id log.

Per mission, held by the root only:

* state the sim writes: `tick_count_`, every end-state field (`level_done`,
  `game_ended`, `ending`, `next_level`, `end`, `retry`, withdraw fields),
  `m_score`, `control_hp`, `enemy_freeze`, the palette id, pause and
  exit-prompt state, `level_unattended`, respawn state, mode state, weather,
  the entity-id and guy-id counters, the script VM, `campaign_vars`;
* settings the sim only reads: `my_team`, `allied_mode`, `difficulty`,
  `respawn_mode`, `generator_rate`, `keep_fallen_heroes`, `new_specials`,
  `gameplay_fixes`, `control_policy`, `player_machine`, `timer_wait`, the match
  knobs, `current_scenario`, the completed set, the mission rule bits of
  `type`.

Outside a level's turn the root holds all of it. While a level is being run,
that level holds it: the scope of 4.4 hands the mission's state from the level
that held it to the level being run on entry, and back on exit (the big parts
are moved, the rest copied). Sim code therefore reads and writes mission state
through the level being run, as it always has, and no call site changes. One
function lists every field that is handed over. A member keeps the last
settings it was handed, and is handed them again when the mission is built and
after a snapshot is applied, so drawing code that reads a setting from the
level it draws sees the session's values. The mission rule bits of `type` are
copied into every member once, when the mission is built.

### 4.3 Clocks, random numbers, ids

* One clock. Before a level's turn its `tick_count_` is set to the root's, so a
  tick stamp means the same in every level and survives a move.
* `level_tick_count_` counts the ticks a level has actually run. The root's is
  the mission timer.
* Each level has its own random stream. On the mission's first tick each
  member's stream is seeded with one draw from the root's, in index order.
* Entity ids and guy ids are unique across the mission: members draw from the
  root's counters. An entity keeps its id when it changes level.

### 4.4 Which level is "the world" for running code

Sim code reaches its world through `current_game->world`. While a level takes
its turn, a `MissionLevelScope` points the one installed context at that level
and stamps the event log with the level's index; it restores both on exit. It
never installs a second context. Every entry into sim code for a particular
level uses it: the level's turn in the tick, a seat's input, a transfer's
arrival, a respawn, a snapshot's apply, `og.in_level`.

## 5. The tick

`GameWorld::tick()` on a lone world is unchanged. On a root:

1. Mission head. Reset `game_ended`, `next_level` and `ending`. `level_done` is
   not reset: until step 5 the sim and scripts read the value the previous tick
   left (0 before the first). Advance `tick_count_`. Run the root's on-load
   latch, advance the root's `level_tick_count_`, run the unattended-mission
   timeout. Seed the members' random streams (first tick only). Run the freeze
   countdown.
2. For each awake level, in index order, under its scope: for a member, its
   on-load latch and its `level_tick_count_` first; then the level tick hook
   and the object, weapon and effect turns. A level declares no mission flag. A
   withdraw raised here stops that level's turn and the tick: the remaining
   levels and steps 3 to 6 are skipped and the transfer queue is emptied.
3. Apply the transfers queued so far, in queue order (section 6).
4. Wake every sleeping level that now holds a living, visible, non-dormant
   character friendly to `my_team`.
5. Mission tail, on the root: the foe census over every level (asleep
   included, hidden and dormant foes counted, as today) sets `level_done`: 0
   while any level holds a foe, 1 when none does and some level holds an exit
   pad that leads out of the mission, else 2. Then the scripted-mode step or
   the classic arm: on the mission's first tick the TROOPS: OWN strip and the
   lineup stage step run once, on the root, under today's staged-claim rule
   (the strip walks every level; fill squads are fielded in the entry level);
   the classic win sends the team to `entry id + 1`; the end latch; the classic
   respawn step (section 7.4).
6. Unless the tick ended the mission: for each awake level, in index order, the
   stale-link sweep, then the dead sweep.

## 6. Moving between levels

### 6.1 Exit tiles

One table says which tiles move you and how:

| Tile | Link | Trigger | Flyers | Arrival |
|---|---|---|---|---|
| `PIX_ZSTAIR_UP` | above | centre on the tile | carried | same tile + offset |
| `PIX_ZSTAIR_DOWN` | below | centre on the tile | carried | same tile + offset |
| `PIX_AIR` | below | centre on the tile | hover | same tile + offset |

A new kind of exit tile is one more row. The table is consulted only in a level
that has a stack link; in a level with none these tiles are plain ground, as
they are in a single level today. Air in a level that has a stack link but no
level below is a pit: death, which invulnerability does not prevent.

In a level that has a stack link, a walker that cannot fly never plans a step
onto air, exactly as on a stacked level today: the test that asked for more
than one floor asks for a stack link.

The timing rules carry over unchanged from the floor code: the cooldown after a
move (fall 2 ticks, stair 6, refused 6), the latch that stops an arrival on the
paired stair from bouncing straight back, corpses and ignored entities never
move, weapons never move.

Flyers now take stairs. They still do not fall.

### 6.2 Request, then apply

A walker never changes level inside its own turn; the lists are being walked.
The exit-tile check, run where `apply_z_motion` runs today, queues a request
`{walker id, kind, target level, target position}`. A walker has at most one
request per tick (the first wins) and its move cooldown starts when the request
is queued. In step 3 the queue is applied in order. A request is dropped, with
no retry, if its walker is dead, ignored, or no longer in the object list of
the level it was queued in. Otherwise:

1. Landing. The arrival spot must be passable and free of bodies in the target
   level. If it is not, the nearest clear cell is taken, searched ring by ring
   from the north-west (stairs 2 rings and never onto air, falls 4 rings). With
   nothing clear the move is refused and the walker stays (stairs), or hovers
   (falls), and tries again after the cooldown.
2. The move. The walker object itself moves: out of the source level's list,
   collision map and id index, into the target's; the living counts follow.
   The move logs no removed id in either level and marks every field of the
   walker dirty for the network.
3. Links. After a move no walker holds a pointer to a walker in another level.
   In the source level every pointer at the mover (foe, leader, owner,
   collision partner, controller) is cleared. The mover's own foe, owner,
   collision partner and controller are cleared, with its path. Leaders and
   owners lost this way, on either side, are remembered by id in fields of
   their own and taken up again when both stand in one level (section 7.3).
4. A possessed host carries its hidden rider with it in the same step.
5. Falls. Each level fallen adds one to the count; the fall settles, and
   charges its damage once, when the walker lands on anything but air.

### 6.3 Exit pads

A pad's destination is its level stat, as today. If that level is in the
mission the pad is a door: a seated hero who touches it queues a move to that
level (6.2), to the pad there that leads back, or to the spot that level's
first start marker had when loaded when there is none, or to the nearest clear
cell to the level's centre. A walker that arrives on a pad has its exit latch
set to that pad: the pad does nothing for it until it has stepped off. A
character run by the computer uses such a pad only while it is on its way
through it (section 7.2). A pad whose destination is outside the mission
behaves exactly as today; it may be used when no foe is left in any level, or
at once when the mission is a free-exit one.

### 6.4 What stays behind

Weapons, effects and treasure never change level. A shot over air flies on
(`can_drop_floors` is gone). A random blink lands in its own level. A teleport
to a marker left in another level places a fresh marker instead. Teleporter
pads pair inside their own level.

## 7. Who goes where

### 7.1 Waking

A level wakes at the end of the tick in which the first living character
friendly to `my_team` stands in it. A dormant or hidden character does not wake
a level. A foe that arrives in a sleeping level sleeps with it.

### 7.2 Nothing to fight here

Today a walker with no foe and no leader is handed the nearest foe in its
level. In a mission, when its own level has none:

* a character friendly to `my_team` looks for the nearest level, by number of
  exits crossed, that holds a foe, asleep or awake;
* any other character looks for the nearest **awake** level that holds an
  enemy of its own, by a route that crosses awake levels only.

If there is one, the walker is given a **way**: the stair or pad in its own
level that starts the shortest route there. It walks to it exactly as it would
walk to a far foe, and the exit carries it. Ties go to the lower link (below,
above, then pads in object order), then to the nearest tile. Routes use stairs
and pads only; nobody plans a fall. A walker that holds its post, sleeps until
it sees a foe, or would not chase a far foe on its own level does not take a
way either.

### 7.3 Followers

Setting a leader that stands in another level stores the remembered id, not
the pointer. A walker whose remembered leader is on another level is on its way
to that level (same route rule) and takes the leader up again on arrival; the
same holds for a summoned creature and its owner. If the leader or owner dies
or leaves the mission the memory is dropped.

### 7.4 Seats, the team, respawns

* The team is placed on its start markers in every level of the mission, in
  level index order and object order within a level. A hero's spawn point is
  its marker's spot and level. Leftover markers are removed in every level.
  A level that holds a hero after placement wakes at the end of the first tick
  by the normal rule; the entry level is awake from the start.
* Input for a seat runs in the level its character stands in.
* Switching character, and the search for a new character when yours dies,
  look in your own level first and then in the other levels in index order. The
  team is wiped out only when no level holds a living member.
* The respawn step reads every level: the death scan, the pending-foe test, the
  duplicate test and the corpse lookup. A respawn entry's floor byte is the
  index of the level the body lies in. A revive runs under that level's scope.
  A respawn that brings a hero home moves it at once, inside the respawn step,
  by steps 2 and 3 of 6.2; when the home spot is not clear the hero revives
  where it fell.

## 8. Ending, score, save

* Score is kept by the root whichever level the kill happened in.
* The win fold, the win shares and the roster written to the save read the
  heroes of every level. The end-of-mission flush of pending respawns covers
  every level, on the server and on each mirror, and revives a hero where it
  lies.
* The results screen counts foes over every level and reloads the whole
  mission to count the total.
* The completion mark, the cursor, the time bonus (the entry level's par and
  limit against the mission timer) and withdraw use the entry level's number.
* Pause, the exit question and a freeze stop or slow the whole mission.

## 9. Scripts

* All levels of a mission share the root's script VM. Entity hooks set in one
  level still fire after the entity has moved.
* Level hooks are per level, keyed by the level's own number. `on_load` runs on
  a level's first tick, which for an interior level is the tick it wakes.
  `on_tick` runs only while the level is awake. `on_lineup_stage` is looked up
  once per mission, by the entry level's number.
* A handle belongs to the level its entity is in. While another level is being
  run it reads as gone ("stale or dead entity handle"), also inside the
  dispatch that made it. Scripts carry numbers across levels, not handles.

API (`og.api.version` becomes 6):

| Gone | Instead |
|---|---|
| `w:floor()`, `w:set_floor(n)` | `w:level_id()` gives the level number; it is not `w:level()`, because `self.level` is already the walker's experience level and a method of that name would hide it. `w:send_to_level(id, x, y)` queues a move (6.2); it works on a sleeping level too. |
| the floor argument of `query_genre`, `query_grid_passable`, `query_passable`, `query_object_passable`, `spawn_spot_clear`, `scrub_corpse_stain`, `body_spot_near` | `og.in_level(id, fn)` runs `fn` under that level's scope and returns what it returns. It works on a sleeping level. It is a script error for a number outside the mission, during load, and during campaign hooks. |
| third result of `og.map_size()` | `og.mission_levels()` lists the level numbers; `og.level_awake(id)`. |
| `w:sizez()` | nothing |

`og.level_id()` gives the number of the level being run. `w:worldz()` stays: it
is the height of a thrown weapon's arc and nothing else. The weapon keys
`sizez` and `can_drop_floors` are still accepted, so old packs load, and are
ignored. `og.body_spot_near` takes five arguments; a call with six is a script
error that names the removed floor argument.

## 10. Network

One server, one mirror, one snapshot stream. Version bump, one commit:
`kNetworkProtocolVersion` 24, `kSnapshotFormatVersion` 19,
`kReplayFormatVersion` 26.

* Keyframe and delta both end with a tail: the member count, then for each
  member, asleep or awake: its number, awake flag, `rng_state`,
  `level_tick_count`, `living_count` and a grid block. In a keyframe the grid
  block is the full grid. In a delta it is that member's dirty tiles, or a full
  resend, by the rule the root's grid uses, tracked per client per level. The
  world state before the tail is the root's and keeps its layout.
* Entity records stay one flat set per list kind. The `floor` byte becomes the
  level index; `spawn_floor` becomes the home level index; `sizez` and its
  dirty bit go.
* A capture's removed-id list is the union of every level's log; an id that is
  present in any level at capture time is never in it. A consuming capture
  takes the removed ids, dirty tiles and dirty masks of every level, and an
  apply clears them in every level.
* `apply_delta` copies the tail into the baseline. `apply_snapshot` moves an
  entity between the mirror's level worlds when its record's level index
  changes, writes a member's scalars after that member's entities exist, its
  random state last, and refreshes the members' settings. The snapshot hash
  covers the tail, with every member's grid filled in from its world.
  `find_first_snapshot_difference` compares the tail.
* A keyframe whose member count, member numbers or grid sizes differ from the
  mirror's mission fails to apply and is counted as a full-grid size mismatch
  is today. A record or event whose level index is not below the level count
  is dropped.
* Each sim event carries the index of the level it happened in. An event that
  changes a level (tile damage) is applied in that level, by the server and by
  the display.
* The server runs each seat's input under that seat's level. Its work around a
  broadcast covers every level: lifting and emptying damage numbers, clearing
  the hit flash, the living-member check, and the hero search when a seat is
  bound.
* Everything that resolves a seat's, a camera's or a follow target's walker by
  id, checks a pane's walker pointer, or attaches a damage number to its owner
  uses the mission-wide lookup, on the server and on every client.
* When a record's level index changes, the client starts that entity's
  smoothing afresh at its new position.
* Every shipped mission's first keyframe must fit one snapshot message; a test
  measures each and fails on one that does not.

## 11. Drawing

* A pane's level is the level that holds its character. Two panes may show two
  levels.
* The compositor draws a list of **planes**, bottom to top: the levels of the
  stack the camera's level belongs to, each with its offset. Everything the
  floor loop did per floor it does per plane: see-through air and glass, depth
  fade, parallax, overhang and blob shadows, dust, fall cues, clouds on the top
  plane, the look-up overlay. A stack of one takes the single-level path, byte
  for byte. The look-up key is read and its hold traced for every pane, in a
  stack of one too.
* A move to a stack neighbour glides; any other move cuts.
* The label by the counters reads `FLR: k/n` in a stack of n > 1. The tower
  keeps `FLR: N` and `FN: k/n`.
* The minimap shows the camera's level.
* A sound placed in the world is heard only by a pane showing its level.
* The curses client draws the followed character's level. The text client's
  `grid`, `obat` and entity output name a level index where they named a floor.

## 12. Editor

The editor holds the whole mission. PageUp and PageDown step along the stack.
Ctrl+PageUp on the top level adds an interior level above (same size, filled
with air, next free number) and links it; Ctrl+PageDown removes the top level.
Saving writes every level of the mission. The object-height brush is gone.

* Save As copies the mission: every interior level gets a fresh number, the
  links are rewritten, and the source files are not touched.
* The overwrite question and "next free number" see interior levels.
* Removing a level changes memory only; its file is deleted by the save that
  follows. Deleting an entry level deletes its interior levels.
* A mission whose links disagree or name a missing level opens with that link
  dropped and a message; only play refuses it.

## 13. Shipped content

All 23 multi-floor levels (Westlands 13, Long Season 4, Concept 5, Imaginations
1) and the tower's multi-storey floors come out of the generators as missions.
The entry level is chosen by the rule of 3.4; the other floors become interior
levels. Campaign scripts that named a floor name a level. The balance tables
for these missions are measured again, because a mission now wakes one level at
a time.

## 14. Removed

`extra_floors_`, `floor_count`, `set_floor_count`, the per-floor grid, decor
and smoother accessors, floor-keyed collision buckets, the floor in reach cells
and path states, stair edges in A*, `walker::floor`, `sizez`, `change_floor`,
`apply_z_motion`, the cross-floor foe rules, the per-floor Lua API, the editor's
floor and height tools, and the floor loop of the renderer.

The same change marks `docs/z-axis-design.md` and `docs/floor-glide-design.md`
as superseded, rewrites the floor statements in the modding reference, the
skills, the campaign READMEs and the generator comments, and adds a row to
`scripts/retired_phrases.txt` for each retired fact.

## 15. What must not move

* A mission of one level: same sim, same snapshot content apart from the
  version and the empty tail, same picture.
* Every old-game parity golden. No golden has a floor.
* Every single-level file's saved bytes.

The parity table does change: the three `z_*` rows, the `WalkerOnFloor` fact
and the floor fields of a row are deleted, and their rules move to unit tests
over missions; the state dump stops writing `floor`; pins on deleted floor
lines get new text proven by a canary run. Each change is mirrored to the
old-game branch with the ledger pin moved in the same pull request.
