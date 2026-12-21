# westlands.fire — The Company Fire

Hand-authored campaign pack for War of the Westlands (generator-exempt:
`export_campaign_tree` never touches `packs/` or this file; the level
content around it is regenerated wholesale by `tools/westlands_mapgen`,
which stages this tree into its self-checked package).

The fire IS the Base Camp. `base_camp` composes the gameplay zone every
fetch (docs/basecamp-zones-design.md): the purse heads the panel, the camp
stanza speaks, the company stands, and under it the docket carries the fight
at the company's feet (the level the cursor rests on, named by its own
scenario title), the night's own offer, and the two doors (QUARTERMASTER for
the standing trade, THE LEDGER for what the road has cost). The forward
choices out of that fight are named on the night they open — the night it is
won — so an ordinary night is three rows, which is the whole band the panel
shows at once; a road advertised early would push THE LEDGER behind a pager
arrow for the whole campaign. That is composition, not gating: a road the
company has not earned is closed by the ENGINE's own decoration, never by a
refusal written here. Back rows never render: backtracking lives in the
world's exits, where the player already walks it.

`lib/road.lua` mirrors the shipped FORWARD exits level by level (with each
edge's stake as its note, and the Bearer's SAVE_ALL levels flagged
`escort`); `lib/fronts.lua` holds the split-party derivations;
`lib/stanzas.lua` holds every line the fire speaks. The camp's text band is
three lines and its rows are 24/20 glyphs, and what those two budgets COMPOSE
has to reach the panel's 48-glyph row face beside the marker the engine
writes there — so the row under the company's feet carries no note at all
(`[CURRENT]` is its note, and a second one cost the borrowed title its last
syllables). `test_westlands_fire.cpp` sweeps the budgets and the composed
face over every state, and `westlands_mapgen`'s self-check repeats the graph
mirror, the budgets and the face against the produced package.

## Split the party

After the Falls (level 12) the roster's team chip becomes the OATH column
(`assign = { key = "road", labels = { "WAR", "BURDEN" } }`), written to each
hero's persisted `campaign_tag`. The two roads then advance independently —
war = the first uncleared of 13..17, burden = the first uncleared of 19..23
— and the docket carries one march row per live front, each stating its own
muster and the blades that wait ("party 4, 2 wait") — except the front the
company is standing on, which wears the engine's `[CURRENT]` instead. A column nobody swore
reads "all ride" rather than "unsworn": an empty muster lifts the freeze, so
that road is open to everyone.

Everything about the split is DERIVED, never stored:

| State | Derivation | What the camp does |
|---|---|---|
| Swearing window | past the Falls, no road level cleared | the oath column cycles freely, both roads offered, thin/empty columns warned about in prose |
| Frozen | a road level cleared AND both musters >= 1 | `frozen = "The Falls parted the company."`; the other road's column and the unsworn are locked out of tonight's level ("WITH THE BEARER" / "ON THE WAR ROAD" / "WAITS AT THE FALLS", and "WAITS AT THE MOUNTAIN" once that column's road is walked). The hiring board shuts too — see below |
| Unsworn bypass | a road level cleared, nobody sworn | no freeze, no locks, both roads live, an honest nag ("No road is sworn. The fire waits.") — v1 click-forward play is preserved, never punished |
| Collapse | a road level cleared, one column empty (dead or sold) | the locks lift and the fire says so ("The east fire is ashes. All ride."); the company may re-form the column |
| One front done | one road walked | only the other road is offered; its column waits at the mountain |
| Early summit | the cursor RESTS on 24, or 24 is cleared, with a road unwalked | "The Bearer is not yet come." — 17's only forward exit is the mountain, so the war-road-first company arrives there by default; the engine cannot block GO, so the fire refuses before the climb and again after it |
| Reunion | both roads walked, 24 pending | the oath retires, the team chip returns, one row: THE MOUNTAIN OF FIRE |

Deploy locks are derived from the SET level, never from a stored "current
front", so tonight's road decides who is free — and they are MECHANICAL: the
fetch that composes a lock stands the refused own heroes down (engine side,
`CampaignZoneSession::Enforce::Locks`), because a company is deployed before
the freeze exists and a lock consulted only on the deploy toggle would let
the other column march while the fire narrated a split. Choose the road,
then muster the column; the camp says so when nobody is standing ("No sword
is deployed. None march.").

The hiring board shuts while the split is frozen (`can_hire = false`, and
the QUARTERMASTER page says why). A blade bought after the Falls would carry
no oath: the frozen column refuses to swear him and the unsworn lock refuses
to deploy him, so the camp declines the sale rather than take gold for a
hero who can only stand at the waterfall. A wiped column lifts the freeze
and reopens the board with it.

The tags are machine-local save state (never a session field), and so is the
roster snapshot the muster censuses: a networked client reads its OWN sworn
heroes, so freeze, locks and prose all derive from the local book. A company
that never swore plays the unsworn-bypass shape by derivation; a guest who
swore in solo may see a different front state than the host. On a dedicated
server there is no company file at all and every var reads 0.

## Decisions and their keys

| Key | Set by | Sim consequence |
|---|---|---|
| `watch_paid` | THE WATCH'S PAY, 900g, on the QUARTERMASTER page once level 7 is cleared | Level 15: Wall-Warden (lvl 6) and two Watchmen (lvl 5) join the gate |
| `delve_counted` | COUNT THE DELVE GOLD (+800g), at the fire while `completed(9) and not completed(11)` | Level 11: two Gold-Wraiths (team-2 ghosts, lvl 6) rise off the far bank |
| `provisions` | PROVISION PACKS, 300g each, capped at 3 | Levels 13-17 and 19-23: one drumstick per tier, plus a magic potion from tier 2, beside the lead start marker of the mission's entry level |
| `sneak_bread` | BREAD FOR SNEAK, 60g, at the fire in the 19..21 window | Level 21: Sneak waits at lvl 5 on half strength (property writes; the betrayal itself stands) |
| `delve_sunk` | SINK IT IN THE RIVER — **not a registered var**; narration only | None, by construction |

Level 26: when `watch_paid` and `sneak_bread` are set and `delve_counted`
is not, The Pilgrim (team-0 archmage, lvl 10) waits on the quay. The ledger
hints at that with "Grace follows the open hand." once two of the three
kindnesses hold and the hoard is uncounted — never after it is counted, so
the hint cannot promise what the quay will not deliver.

The two hot one-shot offers (the delve pair, the bread) live at the FIRE and
nowhere else: the moral fork belongs on the night it matters, and one door
means one one-shot re-check. The quartermaster keeps the standing trade and
RETIRES its rows with `done` instead of hiding them — a bought tier and an
honored debt stay legible, quote no price, and refuse a second click.

Every consequence hook's first statement is its `var == 0` early return, so
with no decisions recorded the shipped levels run byte-identical (all
calibration floors, battle smokes, and parity goldens hold). The wakes of
the Sieges below are no decision's consequence: they run on every save,
the on_load of 14 and 22 included, ahead of those two's provisions drop. All spawn
tiles are fixed data in `lib/spawns.lua`; the pack draws no randomness
anywhere. Spawned allies keep the default ACT_RANDOM (they are relief that
marches, not posts that hold — the mapgen allied hold-post rule binds only
ACT_GUARD placements).

Each action re-checks its own key against a direct dispatch, and the
provision cap refuses past tier 3 — so the 26→1 replay loop and the
backtrack exits can re-farm score, but never re-open a source or a sink.

## Sieges

A level of a mission sleeps until someone of the company stands in it
(docs/multi-level-design.md). A foe travels through awake levels only, so a
mission whose foes come to the company, or whose generators pace it, wakes
the levels that hold the attackers or the pacing generators, and every level
between them and the entry level, where the company enters. The entry
level's `on_load` wakes them (`og.wake_level`), so they act and muster from
the first tick, as they did while each mission was one map of several
floors. A generator's roll, and its stop once the mission holds 150 livings,
count the livings of every level of the mission, asleep or awake, as the one
map's head-count did. `lib/sieges.lua` holds the table of those levels and
the wake; `scripts/sieges.lua` registers it for 6 and 7, and
`scripts/consequences.lua` for 14 and 22, whose `on_load` already carries
the provisions drop (a level holds one `on_load`). The wake reads no var and
draws no randomness, and it runs on every save, so on these missions a run
with the pack is not a run without it.

| Mission | Levels woken | Why |
|---|---|---|
| 6 Under the Mountain | 1061 (the vault and its deep den), 1062 (the gallery) | The den's generator paces the descent, and its skeletons climb to the company in the hall through the gallery between. |
| 7 The Frozen Wall | 1071 (the wall's foot), 1072 (the galleries) | "Hold the Wall through the night": the Wild and its two generators stand at the foot, and the Wild climbs through the galleries to the Watch on the top, where the company enters. |
| 14 The Wizard's Vale | 1141, 1142 (the two storeys of the tower that hold its generators) | The tower sends its mages down to the ring while the company breaks it; the first storey lies between the second and the ring. The observatory (1143) waits for the company. |
| 22 The Tower of the Moon | 1221, 1222 (the two storeys that hold the alarms) | The alarms thicken the answer behind the slow squad from the first tick; the first storey lies between the second and the court. The moon-court (1223) waits for the company. |

Every other mission of stacked levels is one the company walks into, or one
whose attackers stand in the entry level already. The generators of 4, 8,
15, 16 and 17 stand in the entry level; 9 has none, and 10's stand in the
entry level while its canopy holds elves of the company's side. The basin
of The Falls (12) holds both of its generators and wakes on the first tick
without the pack, as the Ranger-King and his men stand in it. The tower on
the terrace of The Mountain of Fire (24) serves the host's camps, not the
company's pace, and waits for the company.

Measured on the stand-in crew of eight (crew levels 4, 7 and 8 for 6, 14 and
22), Gameplay Fixes and New Specials on, forty seeds, survivors at tick 600
and the crew's damage taken by then. "Own level" is the wake of the den
alone, each generator counting the livings of its own level; "now" is the
wake above, each generator counting the mission's:

| Mission | As one map | Asleep | Own level | Now |
|---|---|---|---|---|
| 6 Under the Mountain | 6.45 (0.23), 1,046 | 6.78 (0.19), 563 | 7.03 (0.14), 569 | 7.53 (0.12), 810 |
| 14 The Wizard's Vale | 0.12 (0.12), 2,826 | 0.00, 2,925 | 0.10 (0.10), 2,889 | 0.10 (0.08), 2,903 |
| 22 The Tower of the Moon | 0.15 (0.08), 3,028 | 0.07 (0.06), 2,868 | 0.10 (0.05), 2,929 | 0.07 (0.04), 2,913 |

The gallery watch of Under the Mountain was eased (2/3 -> 1/2) while the
gallery slept until the company came down into it, and the asleep and own
level columns were measured eased. Now the gallery wakes with the vault, as
the den's way up to the hall, and the watch is back at 2/3 (2026-12-20):
eased, the mission read 7.95 (0.03) survivors and damage taken 267, farther
from the one map than the authored watch. The descent still reads easier
than the one map, by 1.07 survivors at an error of 0.26.

The Wizard's Vale and The Tower of the Moon sit on the floor of the
survivors, so they are played on to tick 6,000 (`scripts/westlands_playtest.sh`,
the same crew, ten seeds). The crew is gone by tick 600 on most runs of
every measure (as one map 10 and 8 of 10, own level 9 and 7, now 9 and 10,
the rest by tick 900). Asleep, the generators never start, and the towers'
foes stay at 23.0 and about 20. Woken, the foes on average:

| Foes at tick | 600 | 1,200 | 3,000 | 6,000 |
|---|---|---|---|---|
| 14 as one map | 29.8 | 35.4 | 44.2 | 50.7 |
| 14 own level | 32.7 | 41.8 | 74.0 | 127.5 |
| 14 now | 30.7 | 36.2 | 54.0 | 80.1 |
| 14 as one map, the blink kept on its floor | 29.9 | 36.8 | 54.1 | 78.0 |
| 22 as one map | 26.3 | 31.3 | 41.6 | 51.8 |
| 22 own level | 30.9 | 36.5 | 62.9 | 113.2 |
| 22 now | 27.1 | 29.4 | 45.6 | 67.7 |
| 22 as one map, the blink kept on its floor | 26.6 | 31.0 | 50.7 | 81.3 |

Counting the livings of its own storey, a tower's generator neither slowed
nor stopped once its mages had gone down, and on seed 42 The Tower of the
Moon held 165 foes at tick 6,000, past the one map's stop. Counting the
mission's, the towers' generators muster as the one map's did: logged per
generator and per 300 ticks, they act on as many ticks, win their rolls at
the rate the roll gives for the head-count, and find their spawn spot
blocked as seldom (two or three times a run in either).

The rest of the difference is foes dying. As one map, a mage's blink drew a
floor at random as well as a spot, and a bot mage blinks whenever no foe
stands within 110 pixels of it, all the time once the crew is gone. Most of
those blinks put it over the open air beside the tower, and it fell two or
three floors at 15% of its health for each floor past the first. The
towers' mages wore themselves down so: on the ten seeds, 38 of them on
average died of their falls by tick 6,000 on 14, and 37 on 22. A blink now
lands in the caster's own level (docs/multi-level-design.md, 6.4), so no
mage dies so and the foes add up. The one map with its blink kept on the
caster's floor holds as many foes as the missions do (the rows above).

The stand-in crew is gone before the difference opens. Of the one map's
380 fall deaths on 14 and 373 on 22, 3 and 5 came while someone of the
company's side still stood. On three of the ten seeds of 22 one of the two
soldiers placed with the company (1,173 hit points) still stands at tick
6,000 and kills the mages that come down to the court; on the other seven
the tower holds 84.4 foes at tick 6,000.

Every other mission of stacked levels was measured again with the mission's
head-count (the crew of eight at curve, forty seeds, survivors at tick 600,
seed for seed against the one map). Two read easier than the one map with
their authored numbers and stay as authored. The White City (16) reads 1.25
survivors (0.55 as one map, 1.50 while each generator counted its own
level): 0.70 over the one map at an error of 0.20. The Black Gate (17)
reads 5.95 survivors and 2,067
damage taken (5.17 and 2,224 as one map, 5.50 and 2,217 while each
generator counted its own level): 0.78 over the one map at an error of 0.28.
The interior levels' foes now count in the roll of the entry level's
generators, so those muster more slowly than while each counted its own
level.

Measured on The Frozen Wall with the stand-in crew of eight at crew level 4,
Gameplay Fixes and New Specials on, forty seeds: survivors at tick 600 read
0.10 (0.05) when the wall was one map of three floors, 0.15 (0.08) with the
foot asleep, 0.17 (0.11) woken with each generator counting its own level,
and 0.12 (0.05) now; the crew's damage taken by then 2,049, 1,916, 1,917 and
1,922. The crew is wiped out by then on almost every seed of every measure,
so the survivors sit on their floor and cannot judge the level. Played on to
tick 6,000 (`scripts/westlands_playtest.sh`, the same crew, ten seeds), the
crew is gone by tick 600 on nine runs of ten as one map (the last at tick
1,500), on eight with each generator counting its own level (the other two
at tick 900) and on eight now (the other two at tick 900), and the Wild ends
the run 34.0 strong on average as one map, 38.1 with each generator counting
its own level and 41.5 now. The stand-in crew does not hold the posts: in
the run traced (seed 42, four soldiers) it walked off the ribbon and fell
into the foot within its first 45 ticks, which wakes the foot without the
pack, so these measures see the wake only in those ticks. A player who holds
the wall meets the Wild only because the foot is woken.

Measured again on 2026-12-21, once every rule of a mission was in place
(the bots, the route finder and the reach maps last): the figures above
for the missions as they ship read the same, seed for seed, on the forty
seeds and on the playtests of 6, 7, 14 and 22 to tick 6,000, and every
mission of one level reads seed for seed what it read before missions.

The catacomb of The Lost Delve (9), level 1091, waits for the company. Four
of its ghosts were dormant until tick 900, so that a crew that lingered in
the vault above found the catacomb thicker when it came down. A dormant foe
wakes on its own level's clock, and the catacomb's clock starts when the
company comes down, so the four came out 900 ticks after the company's
arrival however long it had lingered, one of them beside the deep road's
door while the kill-all waited on them. Since 2026-12-21 they are posted
from the start, where a crew that came down after tick 900 met them on the
one map; a crew that comes down sooner meets them at once. Measured as above
(the crew of eight at curve 6, forty seeds, survivors at tick 600 and the
crew's damage taken by then): as one map 0.85 (0.19) and 2,702, with the
four dormant 0.825 (0.17) and 2,711, posted 0.825 (0.17) and 2,711, the
survivors seed for seed as with the four dormant. Only the damage taken
moved, on seeds 3 and 107 (2,361 to 2,359 and 2,897 to 2,889), where the
catacomb was awake before tick 600. The survivors sit on their floor, so the
measure cannot judge the mission. Played on to tick 6,000
(`scripts/westlands_playtest.sh`, the same crew, ten seeds), the crew is
gone by tick 1,800 on every seed with the four dormant and posted alike.
Someone of the company reached the catacomb on one seed, before tick 300,
and there the Bearer was dead by tick 900 posted and by tick 600 dormant; on
the other nine the four stayed dormant to tick 6,000, and posted they change
nothing else.

## Networked play

Campaign state is per-machine, like the campaign cursor: the host's camp
drives the shared session, while each company file keeps its own decision
book — a guest's ledger speaks only for its own company, never for the
table. The oath tags read the same local book (see "Split the party"), and
the deploy locks derived from them touch only own, editable slots — never
another machine's hero. On a dedicated server there is no company file:
every var reads 0, no camp composes, and the levels run stock.
