# Multi-level missions

Design, 2026-12-20. Replaces stacked floors inside one level
(`docs/z-axis-design.md`, `docs/floor-glide-design.md`) with several ordinary
levels that run together as one mission.

## 1. What the player gets

A **mission** is what the picker starts and what ends with the results screen.
Until now a mission was one level. A mission is now one or more levels that are
loaded together and joined by exits. A mission of one level plays exactly as
before.

1. **A level sleeps until someone from the players' side walks in.** The
   players' side is every colour a player plays: the player's team, and the
   colour of each live character a seat drives, in any level of the mission.
   Bots of those colours count. Nothing in a sleeping level acts: no foe moves,
   no tent spawns, no script hook runs.
   From the moment it wakes it runs until the mission ends, whether or not
   anybody is still inside. A level script can wake a level itself, so a
   mission whose foes come to the crew (a siege, or generators that press the
   crew) wakes them from its start.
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
exit pads in object order). Once every level is in, the loader notes each
level's arrival spot (6.3) and gives every placed walker's spawn point its
level's index (7.4).

A pad that names a level that is not interior does not pull that level in; it
leads out of the mission. Load errors, for play: a stack link that names a
missing level or one that is not interior; two ends of a link that disagree;
more than 32 levels. The editor instead drops such a link and says so.

### 3.4 Old files

A version 10 or 11 file with more than one floor does not load: the loader
says the level was saved with stacked floors and makes nothing from it. A file
of one floor loads whatever its version, and its objects' floor bytes are not
read.

### 3.5 Numbers for interior levels

A number is free only if no level file in the package has it, interior levels
included, and a stack link can hold it (1 to 32767). Shipped content uses
`1000 + 10 * entry + k` (k = 1, 2, ...).

The tower: a tower floor's files are its mission. Interior storeys are numbered
`10000 + 2 * floor + (storey - 1)` (storey 1 or 2 above the entry). The
presence check follows the entry file's stack links and requires every
member's level file and grid; a floor an earlier version saved as one file of
several storeys does not load, so it reads as absent and is made again. The
delete removes the members with the entry, each with every plane of its grid
name (the `_fN` planes such an earlier floor left too), so the fresh-run prune
removes them too.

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

A level joins a mission empty, and its content is loaded after it has joined,
so that every entity in it draws its id from the root's counter. `add_level`
refuses a world that already holds an entity in any list, dead ones included,
a world that already belongs to a mission, and a level past the limit of 32.

The mission object is part of a world's loaded content. The three steps that
carry a loaded world into another one (`replace_loaded_world_state`,
`LevelRuntimeData::attach_world`, `og::server::adopt_staged_world`) carry the
mission with it and drop the destination's old mission. The mission object
itself moves, so every field it holds goes along: its levels, which of them are
awake, the wakes a script asked for, the queued moves and their outcomes, the
arrival spots. The census and exits it made for the old root are thrown away
and made afresh on the next question. Every member is then re-pointed at the
new root and given the context bindings, entity services and settings the root
gets, by the same function that binds a member when it joins. The source is
left a lone world. The level runtime's load carries the level it read into
the world that keeps it by `GameWorld::take_level_content_from`, the one list
of a level's own content, and the mission comes with it.
`GameWorld::clear()` drops the mission. `GameWorld::move_entities_from` is
never used on a world that has one.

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

The head-count that throttles spawning is the mission's: the sum of
`living_count` over every level of the mission, asleep or awake
(`og::mission::living_total`), as the one map's count was the whole map's. A
generator's roll and its stop at MAXOBS read it, and so does `og.living_count`
(a big slime's split). The roll still draws twice, in the same order; only the
bound of its threshold reads the mission's count. A lone level's count is its
own, so a level that is not part of a mission spawns exactly as before.
`living_count` itself stays per level: it is on the wire per level and
compared per level by replays.

Per mission, held by one level at a time (the root, outside every level's turn):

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
that held it to the level being run on entry, and back on exit. The settings
are copied, so the level that hands them keeps them; of the state the sim
writes, the big parts are moved and the rest copied. Sim code therefore reads
and writes mission state through the level being run, as it always has, and no
call site changes. One function lists every field that is handed over. The
mission records which level holds the state now. Only that level may be entered
from, and only the root may run the mission's tick; anything else is a
programming error, asserted in a debug build.

A member keeps the last settings it was handed. It is handed them again when
the mission is built, after a snapshot is applied, when the root is given new
context bindings (the text client's staged start), and after every step that
writes the session's settings into the root once the mission is loaded: the SDL
sync from the save, the load's difficulty pass (below, SDL and headless), the
control policy, and the host's team and cadence written into an adopted staged
world. Drawing code that reads a setting from the level it draws therefore sees
the session's values. The mission rule bits of `type` are copied into every
member once, when the mission is built.

A load scales the walkers its levels placed to the difficulty once, every level
under its own scope, before the first tick (`og::mission::scale_placed_walkers`,
used by the SDL game, the headless server, the replay runner and the text
client). A foe in an interior level has the same hit points at the first tick
as the same foe in the entry level. In the local game the authority loads the
mission itself and the display's first keyframe then seeds every level of it,
so the authority's foes have the display's hit points whatever difficulty the
authority's own session holds.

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
   character of the players' side (7.1): friendly to `my_team`, or of the
   colour of a live character a seat drives in any level of the mission. A
   level a script asked to wake
   (`og.wake_level`, since the last time this step ran) wakes here too, by the
   same step, and takes its first turn on the next tick.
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
no retry, if its walker is dead, ignored, hidden, or no longer in the object
list of the level it was queued in. A hidden walker moves only as a rider with
its host (point 4): a ghost that queued a move and then possessed someone in
the same tick stays with its host, and a skeleton buried by DIG IN stays in
the ground. For the same reason a script's `w:send_to_level` answers false for
a hidden walker. Otherwise:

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
   collision partner, controller) is cleared. The mover drops its own foe,
   leader, owner, collision partner and a controller other than itself, with
   its path. Leaders and owners lost this way, on either side, are remembered
   by id in fields of their own and taken up again when both stand in one level
   (section 7.3): the move that brings them into one level takes them up, the
   mover its remembered leader or owner there, and every live thing of the
   arrival level that remembers the mover, in list order (objects, effects,
   weapons), so no seat's input and no turn of the next tick sees the two
   unlinked. Nothing in the effect list takes a turn, so for a thing there the
   move is the only step that takes its owner up again. No shipped thing of
   that list is led or owned by a walker that changes level (a teleporter
   pad's leader is its partner pad, which never moves), but a pack's script
   can give one an owner (`og.add_fx_ob`, then `set_owner`). No setter ever
   stores a pointer to a walker in another level: a foe there is refused, and
   a leader or owner there is remembered by id.
4. A possessed host carries its hidden rider with it in the same step. The
   move takes up for the rider what it takes up for the host (point 3): the
   leader or owner it remembers there, and everything there that remembers
   it. A hidden rider takes no turn, so a leader it remembers would otherwise
   stay unlinked for as long as it rides.
5. Belongings. Before the links are dropped, the things the mover (and its
   rider) owns are asked whether they go along (6.4).
6. Falls. Each level fallen adds one to the count; the fall settles, and
   charges its damage once, when the walker lands on anything but air.
7. Word to the display. A move applied pushes one `LevelMove` sim event, for
   the mover only: its entity id, the kind of move (stair, fall, pad or
   script) and the indexes of the level it left and the level it came to.
   Its rider and the things taken along push none, nor does a move refused or
   dropped. A move made at once (`move_now`: a hero's respawn at home;
   `move_exactly`: a new seat's walker, the mirror) pushes none either. The display
   reads the kind from this event, never from the tiles around the walker
   (section 11).

### 6.3 Exit pads

A pad's destination is its level stat, as today. If that level is another
level of the mission the pad is a door: a seated hero who touches it queues a
move to that level (6.2) with no prompt and no "Foes remain". It lands on the
first live pad there, in effects-list order, that leads back. With none, it
lands on that level's arrival spot. With no arrival spot either, it lands at
the centre of the level. The landing search of 6.2 then takes the nearest clear
cell. A walker that arrives on a pad has its exit latch set to that pad: the
pad does nothing for it until it has stepped off. A character run by the
computer uses such a pad only while its way names it (section 7.2).

A level's arrival spot is the box of the first team-0 start marker in its
object list. The mission loader notes it for every level once the whole
mission is loaded, before the team is placed and the markers are removed. A
level with no team-0 marker has no arrival spot.

A pad that names its own level is not a door: it keeps the rules of an exit
out, like a pad whose destination is outside the mission. Such a pad behaves
exactly as today; it may be used when no foe is left in any level, or at once
when the mission is a free-exit one. It does not count as an exit for routes,
and it does not let the census wait for the exit (section 5).

### 6.4 What stays behind

Weapons, effects and treasure never change level on their own. A shot over air
flies on (`can_drop_floors` is gone). A random blink lands in its own level. A
teleport to a marker left in another level places a fresh marker instead.
Teleporter pads pair inside their own level. A script cannot send a weapon, an
effect or a treasure to another level.

When a character changes level, every live thing it owns in the level it
leaves is asked, once, in list order (objects, effects, weapons), what it does.
A possessed host's hidden rider is asked about its own things too, after the
host's. The level it leaves is the level being run while they answer. The
question is the family hook `on_owner_leaves_level(self, owner)`. There are
three answers.

* **It goes along.** What is part of the character answers true: the hidden
  rider of a possession (it goes anyway, 6.2), a kit marker that keeps time or
  state for the character (a burrow, a LEGION window, IMMOLATE's fire, PHASE's
  veil, a ward), and a protection that rides it (the druid's ring, and the
  magic shield that the cleric's MYSTIC MACE and the F2 cheat spin about
  him). It moves in the same step, into the same list of the new level,
  centred on its owner, his again, with its remaining time and hit points.
* **It ends.** An attack that rides its owner or comes back to him ends at the
  move, quietly, and settles what it owes: the soldier's knife in flight and
  his blade on its way home each give the throw back once; a boomerang, a hook
  blade and a scare just go. An attack never crosses a level.
* **It stays.** Everything else has no hook and stays where it is: a shot in
  flight flies on and hits what it hits; a mine, a bomb, a banner, bone walls,
  embers and a meteor rain stand and keep working. A thing that stays
  remembers its owner by id (6.2, point 3). A bolt that homes on a foe and
  needs its caster as it flies (chain lightning, a ghost's wail) stays too, and
  fades on its next act, as when its caster dies: it strikes nobody.

A thing that stays reads what it needs from its owner (reach, cadence, spread,
tuning, team) from the cast, or from the remembered owner while he lives in
another level. What it leaves when it dies is his in the same way: the blast
of a bomb, a mine or an exploding shot (an archer's bolt, a barbarian's
boulder) remembers him, reaches and shoves with his level and, with Gameplay
Fixes off, halves on his side; a mine's poison puff remembers him. An owner
who is dead keeps today's rule exactly: a bomb whose thrower died blows with
its own reach. When the owner comes back, his standing things are his again
the moment he arrives, before any of them or he acts there, weapons included,
so caps and abilities that look for "my wall" or "my banner" see them.

Credit follows the remembered owner. A hit or a kill by a thing whose owner
lives in another level pays that owner: experience, hits, kills and score, and
the kill stamp names him. His family's `on_kill` hook does not run for a
victim in another level. The victim's answer and the owner's new foe stay with
the walkers of the level.

Counts of a caster's things are made over the whole mission (`og.owned`): a
captain with a full warband in another level is refused a second, a thief
does not get three fresh mines in each level, and a skeleton's walls in other
levels count toward its cap.

## 7. Who goes where

### 7.1 Waking

A level wakes at the end of the tick in which the first living character of
the players' side stands in it. A character is of the players' side when it is
friendly to `my_team`, or to the colour of a live character a seat drives
(`user() != -1`) in any level of the mission. A bot of a seat's colour counts,
so a second seat of another colour, and its bots, wake the levels they walk
into. A seat's character under a charm (a thief's or an archmage's: its own
team recorded and its charm still running) names no colour until the charm
runs out, neither the one the charm lent it nor the one it goes back to: a
foe's charm on a seat's hero does not make the charmer's side the players',
and a seat that took a foe its own side charmed does not make that foe's side
theirs. (A woken level never sleeps again, so a wrong colour would wake levels
for good; a seat of another colour than `my_team` whose only character is
charmed only stops counting until the charm runs out.) One predicate (`og::mission::on_players_side` over `players_colours`)
answers for waking here and for the routes of 7.2. A dormant or hidden
character does not wake a level. A foe that arrives in a sleeping level sleeps
with it.

### 7.2 Nothing to fight here

Today a walker with no foe and no leader is handed the nearest foe in its
level. In a mission, when its own level has none:

* a character of the players' side (7.1) looks for the nearest level, by
  number of exits crossed, that holds a foe, asleep or awake;
* any other character looks for the nearest **awake** level that holds an
  enemy of its own, by a route that crosses awake levels only.

If there is one, the walker is given a **way**: the stair or pad in its own
level that starts the shortest route there. It walks to it exactly as it would
walk to a far foe, and the exit carries it. Routes use stairs and pads only;
nobody plans a fall.

How the way is chosen:

* The way is asked for by the foe hand-out, for a walker it left with no foe,
  and only in a mission of several levels. A walker with a foe in its own level
  takes no way. Setting a foe ends the way.
* Only a computer-run Living on its own (`ACT_RANDOM`) takes a way: not a
  seat's walker, a guard asleep at its post or held at it, a sitter, or a
  family that does not move.
* A level's exits, in order: its down stairs, its up stairs, then its doors
  (6.3) in effects-list order. A stair counts only while a level of the
  mission lies on its side of the stack. Air is never an exit.
* Routes are counted in exits crossed, breadth first. Each level keeps the
  first exit of the walker's level that reached it, so of two shortest routes
  the one that starts with the earlier exit wins. Of two target levels at the
  same distance, the one with the lower mission index wins.
* A level holds a foe of the walker when it holds a live Living or generator
  of another colour, neither dormant nor hidden. There is no cloak roll.
* A route for a walker that is not of the players' side crosses awake levels
  only.
* Of the stair tiles that start the route, the walker takes the nearest
  (Manhattan distance from the tile of its box's top-left corner), the first in
  row-major order on a tie. A door is walked onto at its centre.
* A walker still latched on the stair tile or pad its way would start from (it
  arrived there and has not stepped off) takes no way until the latch lets go.
  A stair latch lets go once the walker's centre leaves the arrival cell, so a
  foe that came down a stair and has nobody left to fight goes back up it.
* A bot with a way takes it instead of wandering: a SEARCH order of 300
  rounds that walks the way while the bot has no live foe. It draws no random
  number for this.
* The walk to the way's tile is a walk to a point: it keeps a memory of the
  closest it has come, and while it is no closer it follows the wall on its
  right. The hand-out's foe search resets that memory every tick. A walker
  given again the way it is walking (the same tile of the same level) gets the
  memory back, so where no route is planned (a level of more than 200 bodies,
  or within 100 px of the tile) it follows a wall round instead of stepping to
  and fro against it. A new way, or a way to another tile or level, starts
  afresh. A lone level is untouched: no walker there has a way.

### 7.3 Followers

Setting a leader that stands in another level stores the remembered id, not
the pointer. Setting a leader in the walker's own level follows it and ends
both the memory and the way; setting no leader leaves the memory as it is. A
walker whose remembered leader is on another level is on its way to that level
(same route rule, asleep or awake levels alike) and takes the leader up again
once both stand in one level. A walker that Yell could recruit (a living, not
a seat's, not already on Summon Defense's follow) takes its leader up with
Yell's order to follow if its order queue is empty at that moment, or if it was
on that order when the leader left; so it walks to its leader and answers the
next Yell. A summoned creature does the same for a
remembered owner, after its leader. Any other walker that remembers an owner
(a tent's troop, for one) does not go after it. If the leader or owner dies or
leaves the mission the memory is dropped.

The fallbacks:

* When no route reaches the remembered leader's level, the follower keeps the
  memory and takes the way any walker of its side would take (7.2).
* A walker set to follow by Summon Defense takes as leader the nearest seat's
  walker of its own level. With none there, it takes the live seat's walker of
  the nearest level a route reaches (fewest exits, asleep or awake, the lower
  index on a tie), which it remembers and goes after.
* Releasing men (the second press of Summon Defense) reaches every level of the
  mission in index order. It also ends the memory of every walker, in any
  level, that remembers the hero as the leader it lost.
* A creature with a lifetime (a summon, a tent's troop) dies when it has no
  owner. An owner remembered by id in another level counts as an owner, so the
  creature lives on, its lifetime counting down as usual, while that owner
  lives. A tent's troop that followed the heroes through a pad lives on while
  its tent stands.

### 7.4 Seats, the team, respawns

* The team is placed on its start markers in every level of the mission, in
  level index order and object order within a level. A member of a save's
  roster takes the first live start marker of its own team; a test crew member
  takes a team-0 marker first, then one of any team. A marker a member took is
  never handed out again. A member is made in the level of its marker; a member
  with no marker left is made in the entry level. A hero's spawn point is its
  marker's spot and level. Leftover markers are removed in every level. A level
  that holds a hero after placement wakes at the end of the first tick by the
  normal rule; the entry level is awake from the start.
* Input for a seat runs in the level its character stands in. A seat whose new
  body stands in another level spends the tick on the change: the body takes
  the seat and drops its queued commands, weapon and leader, as any body the
  seat changes to does, and does nothing else until the seat's next input.
* The seat search order. Switch Character walks the whole mission as one
  ring: after the current body, the rest of the seat's level in list order;
  then every other level in index order, starting after the seat's level and
  wrapping, each entered at its first eligible body and walked in list order;
  the seat's level's bodies before the current one come last. Shift walks the
  same ring backwards. A lone level cycles exactly as before. The search for a
  new character when yours dies, with either control policy, looks in your
  own level first and then in the other levels in index order. The team is
  wiped out only when no level holds a living member.
* The respawn step reads every level: the death scan, the pending-foe test, the
  duplicate test and the corpse lookup. A respawn entry's level byte is the
  level its spawn point names when the walker has one, and the index of the
  level the body lies in when it has none. A bot is replaced under the scope of
  the level its entry names: a foe that followed the crew into another level
  and died there comes back at its post, in its post's level. Its body is
  looked for in every level; its stain is scrubbed and it is retired under the
  scope of the level it lies in. A lone level's entries keep byte 0.
* Spawn levels. A level file gives every object it places a spawn point with
  level byte 0; the file does not know its level's place in the mission. Once
  every level's file is in, before the team is placed, the mission loader
  stamps every walker of every level with its level's index
  (`og::mission::note_spawn_levels`). A lone level keeps byte 0, so its bytes
  on the wire do not move.
* Respawn homes. A hero's home is its spawn point: the spot in the level its
  spawn point names (the level of the marker it was placed on). A hero who died
  in another level is moved home at once, inside the respawn step, by steps 2
  and 3 of 6.2 with no landing search, when its home spot is clear, and
  revives there. When the home spot is not clear it revives where it fell. The
  flush at the end of a mission never moves a hero. A scripted mode's respawn
  anchors per team are the team start markers of every level. A fired
  respawn calls the mode's on_respawn in the level the revived walker stands
  in, after the move home, so its handle reads there. The shipped modes
  schedule the dead, score kills and count each team over every level
  (docs/mp-game-modes.md, "Making your own mode map").

## 8. Ending, score, save

* Score is kept by the root whichever level the kill happened in.
* The win fold, the win shares and the roster written to the save read the
  heroes of every level. The end-of-mission flush of pending respawns covers
  every level, on the server and on each mirror, and revives a hero where it
  lies.
* The results screen counts foes over every level and reloads the whole
  mission to count the total. Its troop rows come from the heroes of every
  level, so a hero who ends the mission in an interior level shows what it
  earned there.
* The foe count beside the counters (`GameWorld::remaining_foes`, and
  `og.remaining_foes` for scripts) counts the live hostile Livings of every
  level.
* A load of a mission already completed purges the foes of every level and
  keeps the team and the exit pads, in the SDL game and on the headless server.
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
* The classic lineup stage runs once, on the root. It counts and strips every
  level, asleep or awake, the entry level first: a team's units, its deployed
  fighters and where they stand are added up over the levels, and a deployed
  fighter in any level keeps its team from fielding. A team's start marker is
  its first one in level order. A squad with no site of its own is measured
  against every level but looks for its spot in the entry level, and fill
  squads are fielded there.
* The fill's human power census adds up the heroes of every level, asleep or
  awake, the entry level first, each level's heroes read in that level.
* `og.remaining_foes(w)` counts the mission (section 8).

API (`og.api.version` becomes 6):

| Gone | Instead |
|---|---|
| `w:floor()`, `w:set_floor(n)` | `w:level_id()` gives the level number; it is not `w:level()`, because `self.level` is already the walker's experience level and a method of that name would hide it. `w:send_to_level(id, x, y)` queues a move (6.2); it works on a sleeping level too. |
| the floor argument of `query_genre`, `query_grid_passable`, `query_passable`, `query_object_passable`, `spawn_spot_clear`, `scrub_corpse_stain`, `body_spot_near` | `og.in_level(id, fn)` runs `fn` under that level's scope and returns what it returns. It works on a sleeping level. It is a script error for a number outside the mission, during load, and during campaign hooks. |
| third result of `og.map_size()` | `og.mission_levels()` lists the level numbers; `og.level_awake(id)`. |
| a floor whose foes climbed to the crew from the first tick | `og.wake_level(id)` wakes that level as a hero's arrival would (section 5, step 4) and answers true; it stays awake until the mission ends. A mission whose foes come to the crew (a siege, an ambush, generators that pace the crew) calls it from the entry level's `on_load`. It is a script error for a number outside the mission, during load, and during campaign hooks. |
| `w:sizez()` | nothing |

`og.level_id()` gives the number of the level being run. `w:worldz()` stays: it
is the height of a thrown weapon's arc and nothing else. The weapon keys
`sizez` and `can_drop_floors` are gone: a weapon declaration that carries one
is refused as an unknown key. `og.body_spot_near` takes five arguments; a call
with six is a script error that names the removed floor argument.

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
* `LevelMove` (event kind 20) tells the display what kind of move a walker
  made (6.2, point 7): `a` the mover's entity id, `b` the kind, the source
  index shifted 8 and the target index shifted 16, `c` 0, its level the
  target's index, for every seat. It is a sim event, not a game-flow event,
  and rides the existing event record: no version changes. The server sends a
  tick's snapshot and then its events, so a client can take the snapshot that
  shows a move a frame before the event that tells its kind, and always takes
  the event before any later tick's snapshot (section 11).
* The server runs each seat's input under that seat's level. Its work around a
  broadcast covers every level: lifting and emptying damage numbers, clearing
  the hit flash, the living-member check, and the hero search when a seat is
  bound.
* Everything that resolves a seat's, a camera's or a follow target's walker by
  id, checks a pane's walker pointer, or attaches a damage number to its owner
  uses the mission-wide lookup, on the server and on every client.
* When a record's level index changes, the client starts that entity's
  smoothing afresh at its new position.
* A message whose payload is above 65,535 bytes goes in parts (a
  MessagePart of protocol v24 carries the message's type, the part's index,
  the count and the next piece of the payload) and arrives whole; a message
  that fits goes as before, byte for byte. Keyframes, deltas, event batches,
  staged keyframes and a replay's first keyframe may go in parts. A
  sequence of parts that cannot be completed is lost, not an offence: a new
  message that begins while parts are held (an ordinary message or a first
  part) drops them and is taken as usual, and a later part that does not
  continue the held sequence (another index, count or carried type, or
  nothing held) is dropped with it. The receiver goes on as if the message
  had never been sent, and the game heals the loss as it heals any lost
  message: a delta that does not follow the client's baseline makes it ask
  for a keyframe, two ticks in all. A keyframe the client asked for is not
  asked for again when it is lost: the server's next periodic keyframe makes
  it good, at most 60 ticks (5 s) later. A client whose first keyframe of a
  level is lost ends as one that never received it: it never confirms the
  level, the level waits at its start for every player, and the server cuts
  that client at its ready deadline, 10 s after the keyframe went out. A
  part wrong in itself stays an offence
  from its peer (malformed): too short for its fields or not the length its
  header states, a carried type that may not travel in parts, a count below 2
  or above the bound, an index not below its count, a part before the last
  that is not full, or re-assembled bytes above the bound. A state
  whose payload before compression is above 4 MiB is not sent: the server
  ends the mission for every player as when they quit it, and tells each of
  them "This level has grown too large to continue."; no win is awarded and
  nothing is saved as cleared. The bound is measured at every broadcast, at
  every client's first keyframe of a level and when a level loads
  in-session, so no player waits for a state that cannot be sent; a level
  too large as it loads ends there, for good. A staged match above the same
  bound is refused with the same words. Every shipped mission's first keyframe still
  fits one snapshot message; a test measures each.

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
* A stair step and a fall between stack neighbours glide, each in its own
  way; a pad, a script's move and a move with no event cut. The kind is the
  one the move's `LevelMove` event tells (section 10), never one read from the
  tiles around the walker. Falls told one after another in one frame glide as
  one fall of their height; two stair steps in one frame cut. The display
  looks for a change of level at every draw, so with the frame rate Uncapped,
  where several draws share one tick of the effects clock, a move glides on
  the draw that first shows it.
* A change of level the display sees before its event holds the camera at
  the height of the level left, over the walker where it now stands, while
  the mission's clock stands still, and is a cut if the clock moves on with
  no event. The held picture is the one a glide starts from: a walker that
  went up shows only its shadow on it (the levels above are drawn only while
  the look-up key is held), and one that went down is drawn under the level
  it left, seen through that level's air and glass. A pause that comes before
  the clock moves keeps that picture until play resumes.
* The label by the counters reads `FLR: k/n` in a stack of n > 1. The tower
  keeps `FLR: N` and `FN: k/n`.
* The counters' foe row counts the delayed spawns of every level in the `+k`
  of `FOES: a+k`; the WAVE row counts down only those of awake levels. A
  delayed spawn waits for its level's own tick count, which starts when the
  level wakes, so one in a sleeping level gives no countdown. When no awake
  level holds one and no respawn is queued, the WAVE row is left out.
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
  follows, even when another mission also reaches it (an interior level
  belongs to one stack; a second mission that reached it would already fail
  in play). Deleting an entry level deletes its interior levels.
* A mission whose links disagree or name a missing level opens with that link
  dropped and a message; only play refuses it.
* A level file of several floors (3.4) does not open: the editor says "Failed
  to load level." as for any level it cannot read and keeps the level it
  holds.

## 13. Shipped content

All 23 multi-floor levels (Westlands 13, Long Season 4, Concept 5, Imaginations
1) and the tower's multi-storey floors come out of the generators as missions.
The entry level is the storey that holds the most team-0 start markers (the
lowest such storey on a tie, the bottom one when none holds any:
`og::mission::entry_storey`); the other floors become interior levels. Campaign scripts that named a floor name a level. The balance tables
for these missions are measured again, because a mission now wakes one level at
a time. In four of the 23 the foes come at the crew from a level where nobody
of the crew's side stands at the start. A foe travels through awake levels
only (7.2), so such a mission wakes the levels that hold the attackers or the
pacing generators, and every level between them and the crew's entry level.
The entry level wakes them on the first tick (`og.wake_level`, from the
campaign's pack), so their foes act and their generators muster from the
start. The Frozen Wall (Westlands 7) is staged as an attack: it wakes the
wall's foot, where the Wild and its two generators stand, and the galleries
the Wild climbs through to the crew. Three pace the crew with generators.
Under the Mountain (6) wakes the deep den's vault under the descent and the
gallery between the vault and the hall, so the den's skeletons climb to the
crew from the start. The Wizard's Vale (14) and The Tower of the Moon (22)
wake the two storeys of each tower that hold its generators (the lower one
lies between the upper and the entry level), which send their mages down
from the first tick. A generator's roll and its MAXOBS stop count the livings
of every level of the mission (4.2), as the one map's head-count did. Played
on to tick 6,000 on ten seeds, the two towers hold 80.1 and 67.7 foes on
average; as one map they held 50.7 and 51.8, and 127.5 and 113.2 while each
generator counted the livings of its own level. The rest is the blink. As
one map a mage's random blink drew a floor as well as a spot; most such
blinks put it over the air beside the tower, and its falls killed 38 of the
tower's mages a run by tick 6,000 on 14 (37 on 22), nearly all after the
stand-in crew was gone. A blink lands in its own level (6.4), and the one
map with its blink kept on the caster's floor holds 78.0 and 81.3 foes at
tick 6,000. In every other mission the
crew goes to the foes (a descent, a delve, a tower, a climb) or the attackers
stand in the entry level, and a generator in an interior level starts when
someone of the crew's side reaches its level. The campaign pack's README
(`westlands.fire`, Sieges) has the measures.

## 14. Removed

`extra_floors_`, `floor_count`, `set_floor_count`, the per-floor grid, decor
and smoother accessors, floor-keyed collision buckets, the floor in reach cells
and path states, stair edges in A*, `walker::floor`, `sizez`, `change_floor`,
`apply_z_motion`, the cross-floor foe rules, the per-floor Lua API, the editor's
floor and height tools, and the floor loop of the renderer. Then the import of
old files of several floors: a version 10 or 11 file of several floors loaded
as a mission whose interior levels took numbers from a band kept for them,
32000-32015, and the editor and the writer kept that band apart. It is gone
with the band, and so are the weapon keys `sizez` and `can_drop_floors`, which
were accepted and ignored so that old packs loaded.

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
