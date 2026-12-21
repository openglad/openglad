---
name: openglad-parity
description: The gameplay parity harness (og_test_parity), master-companion goldens, the mutation canary, and scenario_table.h pin discipline. Use whenever a task edits sim code under src/gameplay or packs/core, touches tests/parity, plans a golden recapture or rebaseline, adds a parity scenario, or asks whether a change "breaks parity" — and before editing ANY file named in a scenario_table.h pin, because a one-line insert silently detooths canary pins.
---

# OpenGlad parity harness

`og_test_parity` is the determinism gate: each scenario replays a scripted
sim headlessly and byte-compares the state dump against a golden captured
from the old game (branch `parity-companion`, the pre-networking e761 code
plus recorder and ported fixes), the single source of every golden; see
"Goldens and the ledger". The sim IS deterministic across
clean rebuilds — apparent non-determinism is always a stale build or a
different config sneaking in. Master itself drew AI path-recheck cadence
and elf projectile spread from libc `rand()`; the harness reproduces that
stream (`srand(1)` + a cosmetic-RNG override in `parity_runner.cpp`), which
is why production cannot byte-match master but the harness can — it proves
gameplay LOGIC given identical RNG, the strongest equivalence available
against a non-deterministic reference.

## Running it

- From the repo root, run `ctest --preset ci-test -R '^og_test_parity'`.
  CTest launches each group in a private fixture workspace. The binary has
  scenario comparisons split between `og_test_parity_a_m` (tests named
  `Parity.a*` to `Parity.m*`) and `og_test_parity` (the remaining comparisons
  and harness contracts), with four GoogleTest shards per filter. Four
  `og_test_parity_census_*` entries replay
  disjoint scenario sets; `og_test_parity_gates` then checks their combined
  observations. The aggregate requires every scenario ID exactly once and
  rejects records from an earlier fixture run. CTest fixture dependencies
  include all collectors even when only the aggregate is selected. An anchored
  `'^og_test_parity$'` still selects only one comparison slice.
- `scenario99_setup` independently creates the historical 163-byte scen99
  input through `tests/fixtures/scenario99.py`; `scenario99_cleanup` removes
  it after its consumers. CTest `FIXTURES_REQUIRED` automatically includes
  setup and cleanup even in a filtered parity run. No level-test execution or
  copy from another checkout is needed. For direct binary/canary runs, use
  `python3 tests/fixtures/scenario99.py setup "$PWD"` first and the matching
  `cleanup` command afterward. This fixture is an input, not a parity golden;
  its checksum must stay equal to the pre-extraction bytes.
- `./build/ci-test/parity_runner_smoke --scenario <id> --out <file>`
  prints the canonical branch StateDump JSON; `--evaluate-facts` runs the
  predicates. The gate's own byte compare (`tests/parity/golden_compare.h`) is
  authoritative; `scripts/parity/diff_dumps.py <dump>
  tests/parity/golden/<id>.json` (exit 0 = no field differs) is the triage tool
  that categorises the first divergence for a human and decides nothing.
  The smoke tool exits **3 and writes nothing** when the level did not load
  (broken campaign mount / PhysFS search path) — it used to exit 0 with a
  valid-looking empty-arena dump that disagreed with every golden. A
  nonzero exit means the dump never happened, not that the row moved. It also
  points `OPENGLAD_CONFIG_DIR` at a private temp dir when the variable is
  unset, so a capture never touches `~/.openglad`.
- **Stale-table trap** (cost hours): `kScenarios` is `inline constexpr` in
  `scenario_table.h`, and incremental builds do not reliably recompile the
  TUs embedding it. Before capturing or measuring, force-clean the dumper
  and harness object dirs (`rm -rf build/ci-test/CMakeFiles/og_test_parity.dir`
  and the companion's `build/ci-test/obj/*.o` (its build is a hand g++
  script, not CMake; delete the dumper's object)), rebuild, and verify the
  dump's `tick` equals the row's budget as a staleness canary.
- After a failed headless run, `git status cfg/` — a session with nothing
  mounted rewrites `cfg/openglad.yaml` via the cwd fallback; restore it
  before trusting later results.

## The old game (branch `parity-companion`)

The old game is the branch `parity-companion`, pushed to
`origin/parity-companion`: the e761 tree rebuilt as `a2d9d470`, plus two
kinds of commit. Recorder-only commits touch `tools/parity_*` (table
mirrors, the golden capture tool `parity_dump_master`) or only the
recorder blocks of `src/`. Behaviour ports carry a deliberate current-game
fix into the old game's C++, one fix per commit; the message names the
current-game commit it mirrors. Every commit that touches `src/` has an
`old-game commit` cell in the ledger's "Ported fixes".

The goldens come from the commit the ledger pins (its header line
"Old-game commit the goldens are captured from: `<sha>`"), which is not
necessarily the branch tip: a recapture uses a worktree at the pin. The
build and capture commands live in one place, the ledger's "Recapturing
every golden from the old game"; this section keeps only the traps. A
working worktree for authoring ports conventionally lives at
`../openglad-master`. It is e761-era code that needs SDL2 and has no CMake
build.

- The `nix develop <checkout>` you build in must carry this flake.nix; a
  checkout at an older commit runs the old shell, where the build script
  exits 1. The dev shell carries `sdl2-compat` and `SDL2_mixer` from the
  flake's locked nixpkgs. Do not export `PKG_CONFIG_PATH` or run `nix
  build --no-link`, and never use `nix shell nixpkgs#…`: a floating
  channel's glibc does not match the shell's, and the link fails with
  `GLIBC_2.43` symbol errors.
- The two libraries are not GC roots. `nix-collect-garbage` can delete
  them; the next `nix develop` re-fetches the same store paths from the
  locked rev, so the already-built dumper (its RUNPATH names those paths)
  loads again without a rebuild. To keep them across a garbage
  collection, run `nix develop --profile <dir>/dev-shell
  /home/yans/code/openglad -c true` once, with `<dir>` outside any
  directory that gets wiped.
- The build script only recompiles a `.cpp` newer than its `.o`: after
  any old-game header edit (`src/*.h`, `tools/*.h`), `rm -rf
  <old-game worktree>/build/ci-test/obj` before rebuilding.
- `tests/parity/scenario_table.h` and the old game's
  `tools/parity_scenario_table.h` must be **byte-identical** (`cmp`)
  before any capture. Commit both trees, the old game first.
- A header-only table change hits the same guard: wipe the old game's
  `obj/` first or a new id fails with "unknown scenario".
- If a behavior depends on a render-driven field (the `drawcycle` lesson:
  render-only counters FREEZE in a headless sim), the old game must
  replicate the render-loop bump as a cosmetic override — otherwise the
  golden encodes a frozen artifact and goes green while the real game
  misbehaves. Never just skip or branch-internal such a scenario.
- Capturing every id into two directories before and after an old-game
  commit and `diff -rq`-ing them is the proof of what that commit moves:
  nothing for a recorder-only commit, exactly the ported rows for a
  behaviour port.
- Sync history (which old-game commit mirrored which table change, and
  the control captures that proved each mirror moved nothing) lives in
  `tests/parity/golden/DRIFT_LEDGER.md`, not here. The old game's
  `tools/fact_predicate.h` declares the same FactKinds in the same order
  as the current game's (the floor kind the current game once had between
  them went with the stacked floors). Nothing depends on that: the old game
  never evaluates a FactKind — it only declares the ones the shared table
  constructs, which is why the byte-identical table compiles there at all —
  so a kind added to one side only is harmless.

## Goldens and the ledger

The rule (Yan, 2026-10-04): every parity golden is a capture from the old
game, made by the golden capture tool
(`scripts/parity/capture_master_golden.sh`), and no golden is ever captured
from the current game. The SemanticParity arm byte-compares the canonical
current-game dump against that golden; there is no waiver.

- **A deliberate departure from classic behaviour** is four steps: fix the
  current game; port the same fix into the old game's C++, one fix per
  commit, message naming the current-game commit; capture every id from
  the old game before and after the port (`--all --out-dir`), `diff -rq`
  the two, and `cmp` each moved capture against the current game's dump;
  commit the recaptured goldens. A port that does not reach byte identity
  is reported with its `diff_dumps.py` output, never forced or blessed.
- `tests/parity/golden/DRIFT_LEDGER.md` pins the old-game commit the
  goldens are captured from, holds the recapture recipe, and records every
  port. A port commit gets an `old-game commit` cell, the pin moves to the
  new old-game commit, and `scripts/check_parity_companion_refs.sh`
  enforces both (ancestry on `origin/parity-companion`, the table `cmp`
  at the pin, a cell for every `src/` commit). Write an old-game sha you
  want checked only in such a cell; prose shas are not read.
- The ledger's "Open" list (goldens that are not old-game captures) has
  been empty since #349 (2026-10-05), and it may only shrink: a departure
  lands with its port and recapture. Never paste an old-game capture over
  a golden without the port; the row's facts can sit inside the cross-arm
  drift.
- **Merge-base adjudication is a diagnostic, never a source.** Reproducing
  a row at the PR's merge base tells you whether a divergence is yours
  (`branch == merge base`: it predates the PR; `branch != merge base`: a PR
  regression). It never makes the current-game dump a golden.
- Any deliberate gameplay fix gets a `docs/GAMEPLAY_FIXES_FROM_CLASSIC.md`
  row, including one no parity row reaches (it says "this branch only" and
  why it is golden-neutral).

## How CI gets the old game

Every workflow job checks out with `fetch-depth: 0`, which fetches
`refs/heads/*`, so `origin/parity-companion` is in every CI clone (test,
coverage, fuzz, wasm-e2e, parity-canary and release; proof: PR #345's
canary job log shows `* [new branch] parity-companion ->
origin/parity-companion`). No workflow builds the old game; CI sees it
through the committed goldens' bytes, which `og_test_parity`
byte-compares (`tests/parity/golden_compare.h`), and through
`scripts/check_parity_companion_refs.sh`, which runs as an `og_test_parity`
build dependency in every lane that builds it, with the ref required
under `GITHUB_ACTIONS` (a missing ref is an error there, not a skip).
Locally, an absent ref is a skip with a notice.

- Push `origin/parity-companion` BEFORE CI runs on the PR. A PR whose
  ledger names an unpushed old-game commit, or whose pin is not on
  `origin/parity-companion`, turns every lane that builds
  `og_test_parity` red.
- Never fetch the old game with `--depth`: a shallow clone cannot prove
  ancestry, and the check refuses it.
- The release lanes build with `-DBUILD_TESTING=OFF`, so the check never
  runs there.

## Adding a scenario (the coordinated edits)

1. `tests/parity/scenario_table.h`: `kInputs_*`, `kFamilySpawns_*`,
   `kFacts_*`, `kMut_*`, and the `ScenarioSpec` row.
2. `tests/parity/test_parity_scenarios.cpp`: `OG_PARITY_TEST(<id>)` —
   without it the per-name gtest does not exist.
3. Mirror the table to the old game (byte-identical, a recorder-only
   commit), rebuild `parity_dump_master`, capture via
   `MASTER_WORKTREE=<old-game worktree> OG_PARITY_SCEN99_FSS=<repo>/temp/scen/scen99.fss scripts/parity/capture_master_golden.sh <id>`.
   Export both from a `.claude/worktrees/*` checkout: `MASTER_WORKTREE`
   defaults to `../openglad-master` relative to the repo root, and an
   unreadable or unset fixture variable makes the tool fall back to other
   scen99 bytes. Never run the script with no ids and no `--out-dir`: that
   is `--all` into `tests/parity/golden`. The mirror commit becomes the
   ledger's pin (the table is checked at the pin), and it is pushed to
   `origin/parity-companion` before CI runs.
4. `tests/parity/scenario_facts_generated.json` is regenerated by ctest
   (write_scenario_facts_json) — commit it.
5. Prove the mutation flips (see canary below) before calling it done.

Do not mark a row `is_branch_internal` to get it off the old game: that
switches `og_test_parity` to the determinism double-run and stops
evaluating the row's predicates, which costs the row its teeth.

Sim mechanics that constrain scenario design: SpawnSpec x/y are RAW
PIXELS (GRID_SIZE is 16); hp predicates are in cents (hp×100); spawns
PREPEND, so the player walker is the LAST team-0 living in the spawn
array; a team-0 treasure/prop can steal the player-control takeover —
spawn props on a non-zero team; only the player team follows the input
transcript, other teams act as AI; each hit sets `regen_delay=50`, so
scenarios ending within 50 ticks of combat see no regen drift; treasure
eating is positional — place consumables at the walker's final stop;
default fire heading is FACE_UP; dead entities are never reaped once
`game_ended` latches, so enemy-free arenas reap nothing (park a distant
hostile TOWER1 to hold `level_done=0`). `WalkerOfTeamAlive` counts livings
only (#448): count an effect, a treasure or a generator in oblist with
`WalkerOfOrderFamilyAlive` (live entries) or `WalkerOfOrderFamilyCount`
(alive or dead); a taken treasure is `WalkerOfOrderFamilyAlive(F,
kOrderTreasure, 0, 0)`, because its dead entry stays listed once the level
has ended. In a row that starts from an emptied level, a treasure or
generator count must name a family the row spawns in that order (lint
policy P6): nothing else puts one in the list these facts count.

## The mutation canary (teeth oracle)

`scripts/parity/run_mutation_canary.sh` applies a scenario's `kMut_*`
from/to swap to real source (or to the staged pack copy, which needs no
compiler), re-evaluates every row that names that pin, and requires that
at least one PREDICATE of the row flips.

**It runs in CI**: `.github/workflows/parity-canary.yml`. On a pull
request the job runs `--touched <merge-base>` — the whole Lua arm (free,
no rebuild), every C++ pin whose file the PR changed, and every row whose
parsed spec differs from the base table — escalating to `--all` when the
PR touches the machinery itself (`scripts/parity/`, `tests/parity`
sources, `tests/fixtures/`, `cmake/OpenGladTests.cmake`, `CMakePresets.json`,
`flake.nix`/`flake.lock`, `nix/`, `scripts/ci/`, or the workflow), because a change
there can detooth a pin without editing one. Master pushes, nightly runs at
03:30 UTC and `workflow_dispatch` run `--all`. The selected mutation groups
are partitioned across three private checkouts; the aggregate requires every
selected row exactly once. Red is any nonzero exit of the
script: a `0 flips` row, a PREDICATE-TOOTHLESS row, an environment abort,
a staged-mirror mismatch or a dirty tree, with one `::error::` line per
offending row and the tallies in the step summary. There is no
`continue-on-error`, no narrowing filter and no retry.
`check_mutation_pins.py` still validates anchors at build time; the two
gates ask different questions — does the pin still APPLY, and does it
still BITE. Facts:

- Predicate flips and the gtest verdict are counted SEPARATELY, and the
  predicates are the oracle. Since #283 the SemanticParity gtest
  byte-compares the dump against the golden, so every mutation that moves
  a byte reds the row for free; counting that as a flip would mark a row
  guarded when its own facts are inert. The run prints
  `predicate_flips=N gtest_flip=0|1` per row and two tallies: rows with
  ZERO flips of any kind (`0 flips`, which must be 0, always) and rows
  with zero PREDICATE flips (`PREDICATE-TOOTHLESS`, carried by the byte
  compare only). Both fail the run.
- The nine PREDICATE-TOOTHLESS rows measured on 2026-09-08 were retuned
  on 2026-09-15: each now carries one exact fact that flips under its own
  pin, recorded as a table in `tests/parity/golden/DRIFT_LEDGER.md`
  ("The remaining nine, retuned"). That list may only shrink — a row that
  reds only the byte compare is debt, never a pass. Every row flips
  something, `smoke_empty_scen99` included (its `TickReached(1)` is
  evaluated inside the Invariant arm's gtest as well as by
  `--evaluate-facts`).
- `--all` exits 0 as of `ed0076cb` — the first full re-measure since those
  retunes, and the run this CI lane was accepted on: `rows=222 groups=197
  rebuilds=64 zero_flips=0 predicate_toothless=0`, 19 minutes of wall
  clock at `CMAKE_BUILD_PARALLEL_LEVEL=2` (ledger:
  "The full `--all` re-measure"). That run rebuilt twice per rebuild-cpp
  group, once with the mutation and once after restoring it. Since PR #509
  a group's source is restored as soon as its rows are captured and the
  NEXT group's build compiles both files, so `rebuilds` is the number of
  rebuild-cpp groups plus one per unbroken run of them (plus one in all
  for `--all` or a shard, whose rebuilding groups come last, together): 33
  for those 32 groups. Fewer means a group was captured on stale objects;
  more means a rebuild ran that nothing needed. The two tallies that must
  stay 0 are unchanged.
- Modes, all mutually exclusive: `--scenario <id>`, `--filter <glob>`,
  `--all`, `--touched <ref>`. On any of them, `--plan` prints the plan and
  runs the preflight while mutating NOTHING (the cheap "could this run at
  all?"), and `--report <path>` writes the per-row verdicts and the
  tallies as JSON. `--changed-files-from <file>` is a test seam that
  feeds `--touched` a changed-file list instead of `git diff --name-only`.
  Selection and grouping live in `scripts/parity/canary_plan.py`
  (`--self-test`), not in the shell.
- The table lint (`scripts/parity/lint_scenario_facts.py`) has its own
  `--self-test`, which runs every rule over synthetic tables and pins each
  verdict exactly; it is wired as the ctest entry
  `lint_scenario_facts_selftest`. Add a case there for any rule you add
  before you trust that rule on the real table.
- Rows are GROUPED BY PIN, not by row: the group key is the pin's whole
  tuple (file, line, from, to, context_before), so 63 C++ rows sharing 32
  pins pay 32 mutations instead of 63, while two sibling pins that sit on
  one line stay separate groups.
- A Lua pin needs NO rebuild, and the script exploits that itself:
  `build/ci-test/packs` is a byte mirror of `packs/` written by
  `stage_runtime_assets`, and every binary resolves assets exe-adjacent,
  so the staged copy is what the run mutates. The precondition is that
  the mirror IS a mirror — `diff -rq packs build/ci-test/packs` must be
  clean before the run and the restore must `cmp` equal after it (exit 9
  either way) — and no build may run while a staged mutation is in
  flight, since a build re-mirrors the directory and would silently
  un-apply it. That is why the plan orders the whole staged arm ahead of
  the rebuilding one. Driving a single pin by hand follows the same
  recipe: copy aside → `_apply_mutation.py` on the STAGED path →
  `parity_runner_smoke --evaluate-facts` → restore → `cmp`.
- Branch-internal rows are excluded from every canary mode BY DESIGN
  (as they are in `lint.parse_scenarios` and the companion's
  `list_scenarios`): an Invariant row compares two dumps of the SAME
  mutated binary, so no mutation can flip its compare. Their pins
  (`kMut_snapshot_dirty`, `kMut_treasure_exit_open_prompt`) are anchored
  and checked, never canaried.
- Exit codes: 0 every selected row flipped a predicate of its own;
  1 teeth failure (a zero-flip row, or a PREDICATE-TOOTHLESS row);
  2 usage error or a dirty worktree; 3 the selection is empty;
  7 environment abort (a missing binary, fixture or measurement —
  nothing was measured, so nothing is reported as guarded);
  9 staged-packs mirror mismatch, before or after the run.
- The canary restores files via `git checkout --` and will DESTROY
  uncommitted changes in mutated files. On a dirty tree, drive mutations
  by hand: back up bytes → `_apply_mutation.py` → rebuild → gtest filter
  → restore the backup bytes.
- C++ canary runs leave the MUTATED binary in build/ci-test — rebuild
  before running anything else from that tree. (The staged arm never
  rebuilds, so it cannot leave mutated objects.)
- Run the FULL suite under a mutation, not a single filter: collateral
  flips (a mutation that kills a whole Lua chunk reds many rows) are only
  measurable that way, and named-control greenness is the honesty check.

## Pin discipline (the six known rot modes)

Every pin is `{file, LINE, from-text, to-text}` applied on that exact
line, plus an optional `context_before`: a line that must sit VERBATIM
(indentation included) within 16 lines above the pinned one, which is how
a pin whose text repeats in its file says which occurrence it means. The
window rule lives once in `_apply_mutation.py` (`CONTEXT_WINDOW`,
`context_ok()`); the applier exits 8 when it fails, the checker imports
the same routine, and `kMutationContextWindow` in scenario_table.h
mirrors the number for the in-suite C++ gate. Carrying a context is not
enough: both gates ask `_apply_mutation.anchor_lines()` how many lines of
the file the pin plus its context could be applied at, and an ambiguous
pin whose context still leaves more than one is refused exactly like one
with no context at all.
`scripts/parity/check_mutation_pins.py` validates anchors and is a
build dependency of og_test_parity; `--fix` re-points drifted pins — but
READ THE DIFF after, and know the blind spots:

1. **Line drift**: any insert above a pin in a pinned file shifts it;
   nothing fails, the teeth just go. After editing ANY sim file, grep it
   against scenario_table.h pins — this applies to every sim file, not
   just walker.cpp (a toast commit in a treasure file once broke 4 pins
   silently).
2. **Anchors are not teeth**: a pin can resolve perfectly yet mutate a
   value the engine no longer reads (data moved to YAML/Lua). Only a
   canary RUN detects this class. After any refactor that changes where a
   value lives, run the canary, don't just validate anchors.
3. **Generic to-texts false-positive** the checker's either-side accept:
   a short to-text like `return false` can substring-match an unrelated
   line. Only an apply attempt or staged-copy flip run catches it
   (mutate the staged `build/ci-test/packs` copy per .lua pin, require a
   flip — ~3s/pin, no rebuild).
4. **Same-text multiple occurrences**: a mechanical "+N lines" repin can
   land a pin on the WRONG occurrence of a repeated statement. After any
   mechanical repin of a text appearing on several lines, re-verify the
   flip at runtime. A pin whose from-text is applicable on more than one
   line of its file MUST carry a `context_before` — the lint and the
   `mutation_canary_discriminating_power_gate` both hard-fail without
   one — and both hard-fail on a context that is true above several of
   the twins, so the context has to actually separate them. Pick the
   enclosing `case`/`local function`, but check it is not also within 16
   lines above a sibling — for near neighbours it will be, and you have
   to reach further up.
5. **Lua-syntax-error to-texts** (bare mid-block `return false`) kill the
   whole chunk on apply and flip rows via collateral damage — fake teeth.
   Use `do return false end`.
6. **Boundary-dead predicates**: a mutated value landing exactly ON an
   inclusive fact bound is inert; the per-fact flip check
   (`parity_runner_smoke --evaluate-facts` under mutation) is the
   detector.

`scenario_table.h` is compiled INTO og_test_parity — after editing pins,
rebuild before trusting the in-suite gate.

## Harness blind spots (check reachability before planning a rebaseline)

- `apply_post_load_spawns` never calls `walker::set_difficulty`, so
  difficulty-scaling sim changes move ZERO goldens. Verify a change is
  reachable from the harness before predicting/promising a recapture.
- The harness is render-blind (both sides headless): render-driven
  behavior needs direct sim tests, not goldens. `worldz`/`vz` are not in
  the state dump, so Z arcs are parity-invisible by design (load-bearing).
- No parity scenario places guards or dormant walkers; act-type-specific
  code there is uncovered by goldens.
- Presentation is parity-invisible: sounds, notifications, glyphs, radar
  colors, damage that never lands. If every perturbation you try is
  inert, the honest conclusion is "no parity coverage here" — say so
  rather than inventing a proof.

## Sim-determinism test idioms (unit groups)

Two independent streams, and a test has to say which one it means. The
GAMEPLAY stream (walker construction via `walker_rng()`, combat rolls,
autotiling) is installed by handing a `GameContext` to
`push_test_context`, which every fixture does. The SIM stream is
`GameWorld::rng_` — `living::act`, `act_random`, `act_guard`,
`walker::death`, `statistics::try_command` — and `push_test_context` does
not touch it.

`og::sim::set_sim_random_override` is the hook for the sim stream. It is
an UNCONDITIONAL gameplay hook (no `#ifdef TESTING` on the declarations or
on the check inside the inline `SimRandom::next`), so there is exactly one
body of that function in the tree and an installed override steers draws
made inside og_gameplay-compiled code in every binary — headless unit
groups included, where og_gameplay is built without `-DTESTING`. Install
it through the one shared guard, `ScopedSimRandom`
(tests/test_sim_random_scope.h); guards nest and restore the ref they
replaced. (It was TESTING-only until PR #292; a spy installed from a unit
group then recorded NOTHING and every assertion on it went vacuous. If
you meet a test comment that still says so, it is stale.)

The state-pin idiom stays the right tool when you want the REAL LCG at a
known point: set `world.rng_.state_ = <constant>` and assert observable
outcomes. `next(0)` returns early WITHOUT advancing state — and before it
consults the override — so "state unchanged across the call" proves no
draw happened. Conversely, while an override is installed the LCG never
steps at all, so an unchanged `state_` also proves the override answered.

The parity runner points the sim override and the gameplay override at
the SAME slot (parity_runner.cpp `RngOverrideGuard`): master drew both
from libc `rand()`, and that routing is what the goldens encode.
