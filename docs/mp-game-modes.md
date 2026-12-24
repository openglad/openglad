# Multiplayer Arenas

OpenGlad ships seven competitive game modes in one built-in campaign:
**`modes`** ("Multiplayer Arenas"), 40 scenarios. Pick it
from SET CAMPAIGN in the team-build screen's SCENARIO submenu and hit GO.
Every scenario title is prefixed with its mode:

| Mode | Levels | One line |
|------|--------|----------|
| Team Deathmatch | 300-305 | First team to the frag limit wins; kills of score-team fighters count. |
| Capture the Flag | 500-509 | Carry enemy flags home; first to the capture limit wins. |
| Onslaught | 800-803 | Destroy generators to FLIP them to your team; a team with none left is eliminated. |
| Soccer | 820-823 | Smack the ball into the enemy goal; first to the goal limit wins. |
| Basketball | 824-829 | Carry or shoot the ball through an enemy hoop; first to the point limit wins. |
| Mutant | 840-843 | Up to sixteen lone competitors; first blood crowns the Mutant, and only the Mutant can be hurt — kill it to take its place. |
| Free For All | 850-855 | Every fighter for itself, each in a color of its own; first to the frag limit wins. |

Every mode's rules, scoring, win logic, and AI directors live in the
campaign's embedded Lua pack (`modes.core`, hand-authored at
`campaigns/modes/packs/modes.core/`) — the
engine provides only the generic scripted
frame (`SCEN_TYPE_SCRIPTED` levels, `ModeState` replication, the respawn
engine, and the og.* mode bindings). All seven modes work in local
split-screen, networked play (mid-join included), the text and curses
clients, the dedicated server, and the web build.

## Capture the Flag rules


- Each active team owns a flag standing at its base. Touch an enemy flag to
  pick it up (multiple enemy flags can be carried at once).
- Carry it back to your own flag stand to **capture** — your own flag must be
  at home, so defend it. First team to the capture limit wins.
- A carrier who dies drops the flag where they fell. Enemies may pick it up
  again; a teammate's touch returns it home instantly, and an untouched flag
  returns itself after 30 seconds. Flags dropped over water or walls return
  home immediately.
- **Spell teleports drop the flag at the caster's feet** — every mage,
  archmage, and skeleton blink (marker beacons included, however short the
  hop) leaves every carried flag behind at the departure point. Riding a
  **map teleporter pad carries the flag through**. Humans and AI alike.
- Everyone **respawns**: fallen fighters return at their team's spawn anchors
  after a delay (default 10 seconds). A match never ends by team wipe.
- **Waypoints** (control points) sit at contested spots. Outnumbering
  everyone else on one (a strict majority of the fighters in its circle)
  for a few seconds claims it; even contests freeze the meter, and the
  owning team drains an attacker's progress at the same rate it accrued.
  Holding a waypoint halves your team's respawn wait and pulses a speed
  boost to teammates nearby. Captures also score classic points (gold for
  the winners' coffers).
- If the time limit runs out, the team with the most captures wins
  (score breaks ties).

## Match setup

Match rules live behind one door: the Base Camp docket's **SETUP** row, which
states the match you are set up for (`SETUP - SOCCER: THE PITCH  >`) and opens
the wizard. The command strip's DIFFICULTY door holds the rest of the rules,
on this campaign as on every other. SETUP is host-only in networked play — a
joiner browses the same steps and reads the values as text — and every value
is synchronized to every client by the lobby.

SETUP is a five-step wizard with a tab strip across the top. PREV and NEXT
walk the sequence, BACK (or Escape) closes it from any step, a tab jumps
straight to a step, and every value opens preselected from your save:

- **GAME** — the seven games, each noting how many arenas it holds, and a
  last row, `RANDOM - any game, any arena`, that rolls one.
- **ARENA** — the arenas of the game you are on, the current one marked
  `[CURRENT]`, and a last row, `RANDOM ARENA - any arena of this game`.
- **TEAMS** — one line per team the arena authors (its colour, the seats on
  it, and what will stand on it), the **SIDES** wheel (how many sides the
  bots fill, clamped to the sides the arena actually authors and hidden when
  it authors two), the **FILL** wheel over every fielded band at once — or
  over every side the arena authors, when none is fielded — and a door to
  LINEUP.
- **RULES** — the two rules a match of this campaign sets: **SCORE** (the
  map's authored limit or a forced 1/3/5/10, read by each game as its own win
  threshold: captures, frags, goals) and **TIME LIMIT** (the map's own clock
  or a forced 5–20 minutes). A click cycles a row forward; the `<` cell at its
  right edge — or a right-click, or `N-` at a terminal prompt — steps it back.
  RESPAWNS, SPAWN DELAY, PERMADEATH, GENERATORS, DIFFICULTY, INFINITE GOLD and
  CROSS CONTROL are on the Base Camp strip's **DIFFICULTY** door, and the step
  says so on its own line.
- **MATCH** — the whole match on one screen: the arena, every team that will
  stand with what it fields, the rules two per line, a door to VIEW LEVEL,
  and GO. GO is live exactly when the Base Camp GO would launch and says why
  on its own face when it would not (`GO - DEPLOY FOR EVERY PLAYER`,
  `GO - STAGING`).

The Base Camp docket is that one SETUP row, and the wizard's own `RANDOM` rows
are where a roll lives now: the GAME step rolls any arena of any game, a game's
ARENA page rolls one of its own. The terminal clients reach the same five steps
through Team Build → `Camp` → the SETUP row.

**LINEUP** is the per-team page behind the TEAMS step's door (and still
reachable at Base Camp → SCENARIO → LINEUP): one band per team, each with a
**FILL** wheel (`NONE`, `WEAK`, `FAIR`, `STRONG`, `BRUTAL`) and a **MAP
UNITS** box. FILL fields a bot squad on that team, sized against the human
companies at the table (see "Matched squads" below); NONE fields nothing.
MAP UNITS decides whether the fighters the map itself ships on that team
take the field.

### The arena default

On a versus campaign — one whose campaign.yaml carries `matchup: versus`,
which is the modes campaign — selecting an arena deals **FILL: FAIR** to
every team the map defines (the teams it authors start markers for) whose
band still reads NONE. Teams the map does not define stay NONE. So a solo
player who opens a two-team CTF map and presses GO faces a FAIR squad on
the other side; on a four-team deathmatch arena three squads take the
field. The deal happens once per scenario selection, and it never lifts a
choice: turn a defined team's band to NONE and it stays NONE through VIEW
LEVEL, GO, the return to Base Camp and a restart. Picking a scenario again
(SET LEVEL, either of the wizard's RANDOM rows, SET CAMPAIGN into the modes
campaign, or the advance after a match) deals FAIR back onto any defined
team that is sitting at NONE. Classic campaigns never deal anything: a
gladiator level at its defaults is exactly the level as authored.

**Soccer and basketball arenas deal STRONG instead**, because at FAIR a solo
player faces exactly one opponent there and that is the game the reporter
called too easy: opening THE PITCH fields two bots without a knob being
touched. One `<` tap on the FILL row puts it back to the FAIR 1v1, and the
choice sticks through every re-entry like any other.

A company saved before this change re-deals every arena once on its first
visit: a four-side arena that had collapsed to two sides comes back to four
with the restored bands at the arena's deal word, and an arena you had
deliberately narrowed with SIDES is re-filled once the same way — turn SIDES
again.

The wizard's TEAMS step reads the same bands: after the deal it shows
`SIDES: 2` / `FILL: FAIR` on a two-team map and `SIDES: 4` / `FILL: FAIR` on
a four-team one. One SIDES click steps the bot-side count along the wheel the
arena authors (dealing the lowest opponents in team order); one FILL click
steps every fielded band, your own included, one stop along the wheel — and
when nothing is fielded, it lights every side the arena authors at once.

VIEW LEVEL previews the result: the staged census lists every team that
will stand, with its company, its map units and its bot squad, each squad
closing its line with the fill word it was dealt; a map with only one team
standing says `MATCH WILL NOT START: FEWER THAN 2 TEAMS` instead.

Assign player teams with the seat rail in Base Camp. The rail is this
machine's four seats: tap a slot reading **ADD PLAYER** to claim one, then
open its **P#** seat and choose **TEAM** in the editor. Put several seats on
one team for co-op, or spread them across teams for a versus or mixed-team
match. Other machines' seats are not in the rail — the header line counts them
and **VIEW LEVEL** lists them with their teams.

A slot dims to **LOBBY FULL** when the lobby is at its sixteen-player ceiling,
and a device that seats fewer than four players shows fewer slots.

The same editor selects 4- or 8-direction movement, remaps that local player's
keys, resets that player's controls, and removes the seat. Removing a machine's
last network seat leaves it connected as a spectator; any **ADD PLAYER** slot
brings it back.
Seat membership and match team choices belong to the current session, not the
company file. A fighter's color remains its combat allegiance, so changing a
player-seat assignment does not recolor the company roster. The assignments
work locally, in split-screen and networked games, and through the dedicated
server.

### Matched squads (FILL)

A band's FILL wheel sizes the bot squad it fields to the players instead
of to the difficulty formula:

- The mode weighs every player's fighters on the field — health, armor,
  damage, firing rate, footspeed — and takes the weakest human team as the
  reference. `FAIR` solves the squad to that number; `WEAK` to three
  quarters of it, `STRONG` to one and a quarter, `BRUTAL` to one and a
  half. Each squad is fielded at whichever level lands closest, with the
  first few of its members promoted one level further to fine-tune the
  fit.
- In the brawls (deathmatch, capture the flag) squad size follows your
  roster: a solo fighter faces one opponent, a full company a full squad,
  and only the bots' LEVEL moves, between 1 and 9. In soccer and basketball
  the wheel buys fighters above FAIR: STRONG fields one more than your
  headcount and BRUTAL two, each at about one fighter's strength, up to the
  five the game shape holds — and the band fills the court toward five. A
  step the shape cannot seat falls back to the level bump, and a fresh ball
  arena deals STRONG.
- A band on a team that already holds a human company is the allies knob:
  it fields the gap up to the strongest other human team, so an
  outnumbered host can ask for help; at a solo table the gap is nothing
  and the band fields nobody.
- A band beside the map's own units fields its squad next to them; turn
  MAP UNITS off to trade the authored troops for the squad alone.
- DIFFICULTY still applies on top, and it bites harder than it looks: it
  scales health and damage together, so Easy leaves a matched squad far
  under your strength and Hard far over it. Normal is the fair fight.
- Onslaught's armies come out of generators rather than squads, and no
  band adds fighters there: whatever the wheel reads, the generators'
  output is the whole opposition.

With several human teams the weakest is the reference, so an even match for
one side can still be a hard one for a stronger ally.

## The CTF maps

The roster ramps playable area, walk time, and team count, alternating
originals and adapted classics (the playtest cut the giant maps — short
walks and dense fights won):

| # | Map | Teams | Size | Source |
|---|-----|-------|------|--------|
| 500 | CTF: FIRST BLOOD | 2 | 40×30 | original — tight starter arena |
| 501 | CTF: A BORDER FORT | 2 | 30×30 | classic scen42, siege duel |
| 502 | CTF: CASTLE CORNER | 2 | 30×40 | classic scen38, castle hall vs. mustering yard |
| 503 | CTF: THE OUTPOST | 2 | 40×60 | classic scen9, one-gate compound siege |
| 504 | CTF: RIVER RUN | 2 | 60×40 | original — bridged river lanes |
| 505 | CTF: TRIAD | 3 | 51×51 | original — 120° radial forts |
| 506 | CTF: THE UNDERPASS | 2 | 60×20 | classic scen36, single-tunnel corridor brawl |
| 507 | CTF: DUNGEON OF STARS | 4 | 70×70 | classic scen23, teleporter quadrants |
| 508 | CTF: CENTWHEIT MANOR | 3 | 50×50 | classic scen35, manor grounds |
| 509 | CTF: CROSSFIRE | 4 | 60×60 | original — pinwheel alleys, the finale (plays to 5 caps) |

Maps authored for more teams than the match fields simply mothball the extra
bases. An explicit team count takes the first N authored flag teams in team-ID
order, so a sparse custom map authored for teams 0, 2, and 3 uses teams 0 and
2 in a two-team match (the authored domain comes from team start markers). The campaign loops: winning CROSSFIRE (509) wraps the
rotation back to FIRST BLOOD (500).

## CTF AI

Bots play the objective. Each squad fields attackers (fetch the nearest
enemy flag), escorts (shadow the carrier), defenders (hold the flag home),
interceptors (hunt the enemy carrying *your* flag), and a retriever (race to
a dropped flag). Carriers run home and fight only when cornered.

## Basketball rules

- The ball opens at center court with a **jump ball**, and every basket or
  reset restarts it there: three seconds where nobody may touch it, then it
  pops up and the first fighter to reach it owns it. There is no possession
  arrow — every restart is a scramble.
- Walk onto a loose ball to pick it up. You then **carry** it: it rides with
  you, and the carrier is marked on every radar. The shadow on the floor is
  the ball's real position; the ball itself is drawn at its height above it.
- **Throwing is your fire input.** The next weapon you fire while carrying is
  spent on the throw instead, and where you aim decides which throw it is: an
  arc shot at a hoop in range, a pass to the teammate you are pointing at (a
  fast chest pass up close, a floating lob further out), or a flat throw at
  nothing in particular. Aiming dead at a cutter passes even when a hoop sits
  behind them.
- **Two ways to score.** Carry the ball into the carpet under an enemy hoop
  and you **dunk** it for 2 — it cannot miss, but you have to walk it through
  the defense. An arc shot is worth **2 from inside the painted ring, 3 from
  beyond it**; the further out you release, the wider it scatters, and every
  enemy crowding you at release scatters it further. The dunk ignores pressure
  entirely.
- **Reading the hoops.** A live hoop is an orange rim marked at four points
  in its defending team's colour, standing on the painted carpet that is the
  dunk zone. Its net ripples when a ball drops through and the rim flashes
  when a shot clangs off it, so you can call a make or a miss from the far
  end of the court.
- **The shot clock is 35 seconds**, and it belongs to the team rather than the
  carrier. Releasing a shot clears it. Losing the ball loose does not: a
  fumble your own side scoops back up, an uncaught pass, a throw rolled dead —
  all keep the same deadline, so missing on purpose buys nothing. Your score
  line grows a countdown at 10 seconds and calls "SHOT CLOCK!" at 3. Let it
  run out and the ball turns over, with your team barred from it for the next
  10 seconds.
- **Take a hit and you fumble.** Any real hit on the carrier pops the ball
  loose — scratch damage never does, and you get a moment's grace right after
  a pickup. That is the steal, and hounding the carrier is the on-ball
  defender's whole job.
- **Blocks and goaltending.** Shoot straight into an enemy's face and they
  **deny** it: while the ball is still at body height in the first instants
  after release, an enemy on it caroms the shot off their chest into a live
  scramble — "DENIED!", a deflection, never a catch. Past that window nobody
  blocks a shot with their body: only a weapon reaching the ball low swats it
  away, which is a clean block and leaves the ball live. The top of an
  arc is out of reach by design. Swatting a *falling* shot near the rim
  is **goaltending**, and the basket counts anyway. Chest passes fly low
  enough to be picked off by hand; a lob floats over everyone's heads
  and is only contestable at its ends.
- **Rebounds and banks.** A miss clangs off the rim into a live scramble;
  anyone may tip it in the air or scoop it off the floor. A ball dropping
  through any hoop scores **2 for whoever touched it last** — tip-ins,
  put-backs and bank shots all count. Low throws bounce off walls (that is the
  bank); shots and lobs clear them. Knock it through your *own* hoop and the
  points go to the opposition.
- **Water separates flight from footing.** A basketball in the air sails
  over flooded tiles without losing speed. The instant it lands in water,
  or a loose ball rolls into it, the ball bogs down sharply. A weapon hit
  can pop a stranded loose ball back into motion, which makes a long shot
  into a flooded bay a recoverable mistake instead of an automatic re-spot.
  On THE CAUSEWAY, automatically filled teams trade the usual mage for an
  orc so hunt-AI teleports cannot strand a bot across a bay; a mage selected
  from a player's roster is unchanged.
- First team to the point limit (21, or 11 on THE PLAYGROUND) wins; otherwise
  the clock decides it on points, and a shot already in the air at the buzzer
  is allowed to land. Fallen fighters respawn on the usual difficulty setting
  (five seconds by default), and a team wiped off the floor is put back at the
  next restart.
- Bots play the scheme rather than the ball: a handler who shoots when open,
  drives when pressed and passes when covered, two cutters working the wings,
  a rim protector in the dunk lane, and an on-ball defender hunting the
  fumble.
- **The drumsticks come back.** Ball contact chips everyone all match long, so
  every court's food returns to its own spot on a twenty-second trickle — one
  drumstick per refill, and a fighter standing on a spot holds it empty until
  they move.

## The basketball courts

| # | Court | Teams | Size | Twist |
|---|-------|-------|------|-------|
| 824 | Basketball: CENTER COURT | 2 | 45×25 | the reference floor — full arc, nothing in the way |
| 825 | Basketball: THE PLAYGROUND | 2 | 31×19 | cramped, short arc, everything is a three; plays to 11 |
| 826 | Basketball: FOUR HOOPS | 4 | 41×41 | a hoop on every wall; every rebound has four claimants |
| 827 | Basketball: THE BANKHOUSE | 2 | 45×27 | jutting backboards and pillars — straight passes die, banks live |
| 828 | Basketball: BENCHWARMERS | 2 | 47×29 | a tent per side raising skeleton substitutes, four at a time |
| 829 | Basketball: THE CAUSEWAY | 2 | 49×29 | four flooded corners; feet take the dry cross while airborne passes cut straight over |

Rim size never changes; the courts vary the arc, the walk and the furniture.
FOUR HOOPS fielded with fewer than four teams simply leaves the unused hoops
dead — they neither score nor need defending, and a dead goal is bare carpet
with no rim standing on it, so the live baskets are obvious at a glance.

## Free For All rules

- **Every character you field is its own fighter.** FFA does not read the
  lobby: at the gate every deployed character — yours, your ally's, and the
  second one you seated on your own team — is put on a color of its own,
  and from there everyone is hostile to everyone. The hero you drive fights
  the rest of your own company, and the TEAMS macro has nothing to say
  about it.
- **Sixteen fighters, controlled heroes first.** Every seat's controlled
  hero takes a slot before any benchwarmer does, so a full lobby never
  loses a player to the cap; anyone past sixteen is turned away at the gate
  with a toast counting them. Bots join from the LINEUP bands: every FFA
  arena defines all four teams, so the arena default deals FAIR onto each
  of them and the field fills out with matched squads, cycling through
  soldier, archer, elf, mage and thief; turn a band to NONE to keep that
  slot empty.
- **Sixteen colors, drawn fresh every match**: RED, GREEN, BLUE, YELLOW,
  MAGENTA, CYAN, TAN, ROSE, LAVENDER, SALMON, ORANGE, PINK, VIOLET, and
  three mixed for this mode — TEAL, GOLD and SLATE. Who wears which is
  shuffled at the gate, so last match's color tells you nothing about this
  one; within a match the color is the fighter, on the sprite, the radar
  dot, the beacon and the HUD row alike.
- **A kill is a point.** Killing another fighter scores 1. Killing yourself
  — in practice, dying on your own color while charmed — costs 1, and a
  count can go below zero. Wildlife, your own summons, and deaths the map
  hands out score nothing; a kill your summon lands counts as yours (FFA
  has no generators: the mode clears them from the map at the start).
- **First to 15 kills wins** — the limit every arena authors; the Score
  Limit setting forces 1-10 as it does everywhere else. If the ten minutes
  run out first the most kills wins, and a tie goes to the earlier color in
  the list above.
- **You come back in seven and a half seconds, anywhere.** A start marker
  is a position pool here rather than a base: the map's four clusters are
  walked in rotation, so you return wherever the rotation lands, never at
  "your" corner. Nobody is eliminated and no wipe ends a match.
- **Join mid-match and you are in the fight at once**: you take the first
  free color, or the lowest-scoring bot's if all sixteen are spoken for —
  that bot leaves and its count restarts at zero for you. Arrive at a full
  field with no bots left to make room and you fight on your seat's color
  instead, hostile to everyone all the same.
- **The winner is a name, not a color.** The scoreboard line becomes
  `WINNER: <name>` in the winner's color — the character's own name,
  falling back to the color name for a bot or an unnamed fighter — and the
  results screen banner names the winning color.
- **The HUD carries the standing**: a **1ST** and a **2ND** row, each with
  a fighter's name and count in that fighter's color, and a **GOAL** row
  with the limit. Once the leader comes within three of the limit it grows
  a beacon on every radar — and every bot on the field turns and hunts it.
  The classic score box beside those rows is not the standing; it reads
  `SC: 0` all match.
- **No switching characters.** The others in your company are competitors
  in their own right, fighting under their own AI, so the switch-character
  input finds nothing to switch to: you play the one hero you are bound to,
  start to finish.
- **The arena is cleared at the gate.** Whatever garrison, squad or
  generator the map ships is retired before the first tick; wildlife stays
  as arena furniture unless its team's MAP UNITS box clears it too. Food and speed potions
  come back at their pads every 15 seconds — sixteen fighters eat a map
  bare.
- **The bands size the bots.** FFA retires the map's own fighters on every
  setting; the squads the FILL bands field are matched to your company
  like any other mode's, with DIFFICULTY on top.
- **The terminal clients only have eight colors**, so two fighters can
  share one in the curses and text views; the HUD names are what tell them
  apart.
- **Cloaking drops you off every radar but your own.** A radar keeps an
  invisible fighter's blip only for viewers wearing its color, and in a
  free-for-all nobody else wears yours.

## The FFA arenas

| # | Arena | Fighters | Size | Twist |
|---|-------|----------|------|-------|
| 850 | FFA: THE MELEE | 8 | 34×34 | an open colosseum under a ring of columns — the whole fight in one sightline |
| 851 | FFA: CROSSFIRE | 10 | 40×40 | a cobble island in a drowning moat, four plank bridges in |
| 852 | FFA: SHARDS | 12 | 44×44 | a broken hall of rooms, boulders strewn; no sightline longer than one room |
| 853 | FFA: THE ROSE | 16 | 45×45 | eight wall spokes off a cobble heart, one center pad, every petal a lane back to it |
| 854 | FFA: SCRAMBLE | 16 | 48×48 | a lattice of stub walls and twin mid-field pads — cover everywhere, safety nowhere |
| 855 | FFA: NIGHTFALL | 16 | 50×50 | a torch-lit corridor loop with offset mouths, chamber at the heart |

The fighter counts are the bot-fill targets, not caps: field more characters
than the number above and they all play, up to sixteen.

## The other modes, briefly

- **Team Deathmatch** (300-305, the six adapted arenas): kills of fighters
  on scoring teams count; wildlife, suicides, and environment deaths score
  nothing. With the Gameplay Fixes setting on, a kill by a shot or a blast
  whose maker has died since counts for the colour it wears. Everyone
  respawns.
- **Onslaught** (800-803): sprawling generator fields. A lethal hit on a
  generator never destroys it — it flips, full-HP, to the attacker's team
  (with the Gameplay Fixes setting on, to the colour of the shot, blast or
  spell that struck it, even when its maker has been charmed or has died
  since) and starts pumping that team's fighters (existing troops keep their old
  colors and their old loyalty: they fight on for the side they wear and
  they can take the post back). Every troop's kills count for the color it
  wears, a post's own troops and released ones alike: a generator is not a
  fighter, so its troop is credited with its own kills. With the setting on
  a kill by a shot whose maker has died counts for the shot's colour too. A
  team whose last
  generator flips away has a short grace to take one back — its HUD row
  counts the seconds down — and is eliminated when the clock runs out.
  Last team standing wins.
- **Soccer** (820-823): hit the ball to send it flying; a fast ball hurts
  and bounces off whoever it hits. Fully inside the enemy goal strip = a
  goal for the last-touching team. With the Gameplay Fixes setting on a shot
  touches the ball for the colour it wears, whatever became of the one who
  threw it. A ball that reaches water floats onward
  while steadily slowing, then bogs sharply at the far shore; strike it again
  with a projectile to shoot it loose.
  THE MUDBOWL's two pools make that recovery part of the field. Its automatic
  teams trade the usual mage for an orc so hunt-AI teleports cannot strand a
  bot across a pool; player-roster mages are unchanged. Dead heroes respawn,
  and the pitch's drumsticks come back to their own spots on a fifteen-second
  trickle — a full pitch is the hungriest field in the campaign.
- **Mutant** (840-843): a true free-for-all until the first kill crowns
  the Mutant. Every deployed character enters as its own competitor in a
  color of its own — up to sixteen of them, whatever teams the lobby put
  their seats on, two players sharing a team included — with the LINEUP
  bands' squads (FAIR on every defined team by the arena default) filling
  the field out on the shipped arenas. The crown then works as it
  always did: the Mutant is buffed, marked on every HUD, its health always
  decaying and healed only by kills. Non-mutants cannot hurt each other;
  kill the Mutant to become it. Teleports are range-clamped so nobody
  blinks across the map.

## Making your own mode map

`tools/modes_mapgen` (built via `scripts/generate_modes_campaign.sh`)
generates the shipped campaign and is the reference for authoring:

1. A mode level is a normal `.fss` scenario whose **type byte has bit
   `0x20`** set (`SCEN_TYPE_SCRIPTED`). The campaign pack's Lua registers
   per-level hooks by scenario id (`pack/lib/mode_levels.lua` is the
   generated manifest).
2. Give each team a cluster of team start markers — they define the
   authored team domain AND double as respawn anchors.
3. CTF maps place one **flag** treasure (wire byte 13, `modes:flag`) per
   team and optional **waypoint** treasures (wire byte 14,
   `modes:waypoint`); both families ship IN the campaign pack.
4. Basketball maps paint a 3×3 dunk carpet per hoop — its center tile marks
   the rim — and the manifest records each hoop center, the three-point
   radius, and the jump-ball spot. The ball, its shadow and the rims are
   spawned by the mode, not authored.
5. FFA maps still author four marker clusters, but **interleaved** around
   the arena instead of parked in four corners: the mode reads them as
   position pools rather than bases and walks them in rotation, so
   consecutive spawns land far apart. Keep the list a whole number of
   rounds (spot *i* belongs to team *i* mod 4) or one pool ends up with
   more stops than the others. The manifest row's `fighters` count is the
   bot-fill target, and there is nothing else to author — no bases, no
   objective props.
6. Remove exits (mode maps should not have portals).
7. A mode can also be played over a mission of several levels (stairs and
   doors between them, `docs/multi-level-design.md`); the mode is the
   entry level's row. Over the whole mission it schedules and revives the
   dead, scores kills, counts each team's tents, its spawn cap and its
   live fighters, takes in free-for-all and Mutant fighters who stand in
   any level, turns an onslaught post struck down in any level to the
   striker's side, kills an eliminated onslaught team in every level, and
   places a revived fighter at any of its team's start markers, in
   whatever level the marker stands. In team deathmatch, free for all and
   Mutant the bots' director steers the bots of each level against the
   fighters of that level, so only the hunters who share the Mutant's
   level close in on it; the free-for-all leader's beacon and the
   Mutant's follow them into any level, and a radar shows them only
   while it shows that level. Capture the flag, soccer,
   basketball and onslaught keep their objectives in the entry level: the
   flags, the waypoints, the ball and the hoops, the director that plays
   them and their beacons. A ball never takes an exit, a flag carrier who
   leaves the entry level drops the flag, and a bot of these four modes
   in another level fights by the ordinary rules. The start of the match
   (its census, the strips, the first placement) and the respawning items
   are the entry level's in every mode.

   The mode registers its death, spawn and hit hooks for the other levels
   of the mission at the end of each of its ticks. They replace any hooks
   of those three kinds that an interior level registers for itself, and
   they stay registered for that level's number until the pack set
   changes (each shipped mode's hooks do nothing unless its own mode is
   being played). A match restored from a save registers them at the end
   of its first tick, so during that tick a kill in another level scores
   nothing and an onslaught post there can be destroyed.

The mode's Lua validates maps at match start; a scripted map whose mode
fails to activate (or that registers no hooks) falls back to classic
rules on the next tick.
