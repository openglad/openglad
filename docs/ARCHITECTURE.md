# OpenGlad Architecture

OpenGlad is a cross-platform C++ port of the DOS game **Gladiator** (1995) — a top-down, gauntlet-style action RPG with split-screen play for up to four players per machine (sixteen seats across a networked lobby), 15+ character classes, a built-in scenario editor, and campaign support. Licensed under GPL v2.

The modernized codebase has a modular architecture with enforced dependency rules, RAII ownership, a deterministic simulation layer, concurrent multi-session support, and a CMake build targeting C++20.

---

## Table of Contents

- [Repository Layout](#repository-layout)
- [Module Structure](#module-structure)
- [Dependency Direction Rules](#dependency-direction-rules)
- [Key Data Structures](#key-data-structures)
- [Concurrent Sessions](#concurrent-sessions)
- [Data-Driven Family System](#data-driven-family-system)
- [Game Loop](#game-loop)
- [Networking and Multiplayer](#networking-and-multiplayer)
- [Campaigns, Levels, and Scenarios](#campaigns-levels-and-scenarios)
- [Custom Sprite Packs](#custom-sprite-packs)
- [Build System](#build-system)
- [Test Structure](#test-structure)
- [Important Files and Entry Points](#important-files-and-entry-points)

---

## Repository Layout

```
openglad/
├── include/openglad/       Public headers (stable module API surface)
│   ├── core/               Foundation utilities and shared contracts
│   ├── gameplay/           Simulation + entities + world state
│   ├── resources/          Save/level/config/filesystem/archive APIs
│   ├── interface/          UI, input translation, rendering-facing APIs
│   ├── platform/           Runtime/session/platform bridges (SDL, text client)
│   └── legacy/             Transitional headers (base.h, etc.)
│
├── src/                    Private implementation
│   ├── core/               combat_math.cpp, util.cpp
│   ├── gameplay/           walker/living/weap/treasure/effect, game_world, sim input
│   ├── resources/          gloader, gparser, level/save IO, filesystem/zip/yaml
│   ├── interface/          screen/view/render/text, picker/help/editor/results UI
│   └── platform/           sdl runtime/session/loop/audio/video, text client
│
├── tests/                  Integration test suite (SDL)
│   └── unit/               Headless unit tests
│
├── cmake/                  CMake support files
├── scripts/                Build, test, and CI scripts
├── web/                    Emscripten HTML shell and landing page
├── docs/                   Architecture documentation
│   └── external-dependencies.md  Package targets and FetchContent pins
│
├── packs/                  Class packs (built-in core pack: families/*.lua declarations, lib/ modules)
├── cfg/                    Runtime configuration (openglad.yaml)
├── pix/                    Indexed-color sprite PNGs + Aseprite JSON sidecars (see [docs/sprite-format.md](sprite-format.md))
├── sound/                  Audio files (WAV, OGG)
├── campaigns/              Built-in campaign SOURCE trees (one dir per campaign id;
│                           the build composes each into build/<preset>/builtin/<id>.glad)
├── scen/                   Scenario data files
│
├── CMakeLists.txt          Build entry point (options, helpers, targets, install)
├── cmake/                  Build modules included by CMakeLists.txt:
│                           OpenGladSources (component source lists),
│                           OpenGladDependencies (external packages/FetchContent),
│                           OpenGladTests (test binaries + CTest),
│                           OpenGladCoverage (the coverage gate)
├── CMakePresets.json        Build presets (dev, CI, web)
└── CLAUDE.md               AI assistant instructions
```

---

## Module Structure

OpenGlad now uses **4 top-level components + a core foundation layer**. The
component targets are:

- `og_core`
- `og_gameplay`
- `og_resources`
- `og_interface`
- `og_platform_sdl`

Legacy fine-grained module names (`sim`, `data`, `entities`, `runtime`,
`render`, `input`, `ui`, etc.) remain visible in paths and headers, but
build/dependency enforcement is now done at the component level.

### `og_core` (foundation)

Pure utilities and fundamental types (`combat_math`, `util`, constants, common
interfaces). No gameplay/session ownership logic.

### `og_gameplay`

Deterministic simulation and entity behavior:

- `GameWorld`, `GameplayContext`
- `walker` family (`living`, `weap`, `treasure`, `effect`)
- pathing, combat, AI families, simulation input handling
- **networking core** (SDL-free): `GameServer` (authoritative sim host),
  `GameClient` (mirror), `LobbyServer`, `WorldSnapshot` (full + delta state
  serialization), and the `ITransport` interface with the in-process and
  multiplex implementations. See [Networking and Multiplayer](#networking-and-multiplayer).

Gameplay is intentionally sandboxable and does not own rendering/audio devices.

### `og_resources`

Data and persistence:

- campaign/level/save/config loading and parsing
- filesystem/archive/yaml wrappers
- pixie/asset loading (indexed-color PNGs + Aseprite JSON sidecars; artist
  workflow and palette contract are documented in
  [docs/sprite-format.md](sprite-format.md))
- the game-mode seam (`og::mode::IProgression` meta-progression interface,
  the shared level-win fold, and the campaign.yaml `mode:` identity key; the
  two-tier mode taxonomy and the add-a-mode checklist are documented in
  [docs/game-modes.md](game-modes.md))

### `og_interface`

UI, view, and presentation logic:

- menus (`picker`, dialogs, campaign/level picker, results/help/intro)
- rendering helpers (`view`, `text`, `radar`, `walker_draw`)
- level editor tooling/state
- player input translation and UI model state

### `og_platform_sdl`

SDL-specific platform/runtime wiring:

- `GameSession`, lifecycle, loop bridges, native input event bridge
- SDL video/audio integration and startup entrypoint support
- the lobby/gameplay bridge: `local_transport_shadow` (runs every game through
  the client-server architecture) and the picker lobby clients
  (`picker_lobby_client` / `picker_lobby_network_client`)

This is the outermost layer and can include all component headers.

Two thin transport libraries sit beside the SDL platform layer and link the
WebSocket dependency:

- `og_platform_ws_transport` — native WebSocket client/server + relay transports
  (links `og_ext_ixwebsocket`, backed by a package-manager IXWebSocket or the
  pinned upstream FetchContent dependency)
- `og_platform_emscripten_transport` — browser WebSocket + relay transports

---

## Dependency Direction Rules

Dependencies now flow through components:

```
og_core
  ↑
og_gameplay
  ↑
og_resources
  ↑
og_interface
  ↑
og_platform_sdl
```

### Include Boundary Rules

Each component target is built with restricted include roots:

- `og_gameplay`: `core/`, `gameplay/`
- `og_resources`: `core/`, `gameplay/`, `resources/`
- `og_interface`: `core/`, `gameplay/`, `resources/`, `interface/`
- `og_platform_sdl`: full tree

### Enforcement

Build and CI checks enforce boundaries:

1. CMake target-level include root restriction per component
2. `scripts/check_vendor_leaks.sh` external dependency include checks
3. `scripts/check_vendor_leaks.sh` component dependency include checks
4. `scripts/check_parity_companion_refs.sh`, an `og_test_parity` build
   dependency, checks the parity goldens' source: every old-game commit
   `tests/parity/golden/DRIFT_LEDGER.md` names (its pin line and its
   `old-game commit` cells) is on `origin/parity-companion`,
   `tests/parity/scenario_table.h` equals the pin's
   `tools/parity_scenario_table.h`, and every old-game commit that touches
   `src/` has a ledger cell. Under `GITHUB_ACTIONS` a missing ref fails it;
   locally it skips with a notice

### Runtime Context and Thread-Local Rules

There is no global context fallback:

- `set_global_context()` is removed
- `ctx()` is strictly session-backed (`current_session->ctx_`) and asserts when no session exists
- gameplay thread-local game-state pointer: `current_game`
- platform thread-local game-state pointer: `current_session`

### Process-Level Globals

Allowed process-level globals (documented exceptions):

- `cfg` (process configuration)
- `E_Screen` (global display singleton handle)
- joystick handles and hardware scratch globals (`joysticks`, etc.)
- text/render process scratch state (`letters1`, `letters_big`, `text_buffer`)
- SAI2x color masks/line buffers
- intro palette globals (`pal`, `mypalette`)

Allowed thread-local exception:

- `grass_rng` (rendering scratch RNG; non-authoritative game state)

Accepted immutable registries:

- family/effect/treasure/generator/weapon registries (`s_registry` init-once statics)

---

## Key Data Structures

### Entity System

**`walker`** is the base class for all game entities. It extends `SimEntity` (SDL-free base providing position, size, identity, state, and animation frames) and holds an optional `WalkerRender` component for graphics. It provides movement, combat, AI, and lifecycle management.

```
walker
├── Order order     — entity type (FAMILY_SOLDIER, FAMILY_MAGE, ...)
├── statistics stats — HP, MP, attack, defense, speed, ...
├── guy* myguy      — link to persistent character data (for player characters)
├── obmap* myobmap  — spatial hash for collision queries
├── commands[]      — AI command queue
└── virtual methods: act(), animate(), collide(), walk(), fire(), ...
    (draw methods live in render layer: draw_walker(), draw_walker_tile())
```

**`guy`** is the persistent player character record, tracking name, family (class), stats, experience, and level. Stored in `save_data.team_list[]` as `unique_ptr<guy>`.

**`obmap`** is a 2D spatial hash grid. Entities register their positions; collision queries are O(1) for nearby entities.

### Game World

**`screen`** (extends `video`) is the game world container:

```
screen
├── level_data     — current level tiles, objects, and metadata
│   ├── grid[][]   — tile array
│   ├── oblist     — list<walker*> of all entities
│   └── fxlist     — list<walker*> of effects/FX layer
├── save_data      — current game progress, team roster, scores
│   ├── team_list[MAX_TEAM_SIZE] — array<unique_ptr<guy>, 24>
│   ├── current_campaign
│   └── completed_levels set
├── video_impl_    — platform renderer and logical canvas routing
├── viewscreen[4]  — split-screen viewports (1–4 players)
└── timer_wait     — frame rate control
```

The display backend keeps gameplay and fixed-coordinate UI in separate
logical spaces. At zoom 1.0, the world uses master's shipped 320x200 density
and expands only the needed axis to match the display aspect; lower zoom values
enlarge that canvas to show more of the level. Menus remain 320x200. Each
active canvas is aspect-fitted into the output viewport, so widescreen
displays add centered bars around the fixed UI instead of stretching it.
Window resize and completed fullscreen transitions rebuild the world canvas
and viewscreen layout. See
[Resolution, zoom, and smoothing](resolution-and-scaling.md) for the sizing,
resource limits, and legacy-config behavior.

### Session and Context

**`GameSession`** is the RAII root that owns all runtime state. Multiple sessions can coexist in a single process (see [Concurrent Sessions](#concurrent-sessions)).

```
GameSession
├── screen_owner_       — unique_ptr<screen>
├── session_surface_    — SDL_Surface* (per-session 320x200 render target; null if display owner)
├── ctx_                — GameContext (dependency injection)
│   ├── game_screen     — pointer to screen
│   ├── prefs           — unique_ptr<options>
│   ├── config          — cfg_store*
│   ├── rng             — IRandom* (injectable: ProductionRandom, SeededRandom, FixedRandom)
│   ├── input           — InputState (per-frame snapshot)
│   └── sim_events      — unique_ptr<SimEventLog> (event accumulator for sim/render decoupling)
├── production_rng_     — default RNG (used unless allocate_seeded_rng)
├── seeded_rng_         — unique_ptr<SeededRandom> (optional, per-session deterministic RNG)
└── session pointers    — `myscreen_` and `theprefs_` owned by SessionState,
    accessed via `og::runtime::current_session`
```

**`GameSession::Config`** controls session creation:

| Field | Default | Purpose |
|-------|---------|---------|
| `numviews` | 1 | Number of split-screen views |
| `allocate_screen` | true | Create a screen object |
| `create_display` | true | Own the SDL display (false = sub-session sharing a window) |
| `install_legacy_globals` | true | Install `myscreen`/`theprefs` globals |
| `allocate_seeded_rng` | false | Create a per-session deterministic RNG |
| `rng_seed` | 0 | Seed for the per-session RNG |

### Simulation Events and Event Log

The `og::sim` module defines typed events for decoupling game logic from rendering/audio. Entity code emits events during simulation ticks via `SimEventLog`; the runtime layer drains and dispatches them after each tick.

The enumerators live in `include/openglad/gameplay/event.h` — that enum is the
only list; a copy here rots. `DamageNumber` is the one kind the sim never
emits: `GameServer` lifts it from the authoritative walkers. `LevelMove` is
pushed by the mission, not by entity code: one for each queued move between
levels it applies, for the mover only, telling the display the kind of move
(stair, fall, pad, script) so the glide and the fall cue never read it from
the tiles (docs/multi-level-design.md 6.2 and 11).

```cpp
struct Event {
    uint32_t tick;
    EventKind kind;
    uint32_t a, b;       // event-specific payload
    uint32_t c;          // third scalar: DamageNumber's packed value, PlaySound's source box
    int32_t target_player; // -1 broadcasts; 0..15 is a GLOBAL player index
    std::string text;    // optional text payload for Notification events
};
```

**Event flow:**
```
Entity code (walker::act, combat, specials, treasure pickup, ...)
  → og::sim::emit_positional_sound(w, id)  // instead of if (on_screen()) play_sound():
                                           //   placed at w, each machine plays it
                                           //   only where a view shows w (#468)
  → og::sim::emit_sound(id)                // an unplaced cue every machine plays
  → og::sim::emit_notification(msg)        // instead of viewob->set_display_text()
  → og::sim::emit_event(kind, a, b)        // generic structured event
  → SimEventLog accumulates events
       ↓
Runtime layer (after SimWorld::tick() returns)
  → drain SimEventLog
  → dispatch: play sounds, show notifications, apply palette/redraw requests,
    note level moves for the glide and the fall cue
```

**`SimEventLog`** is owned by `GameContext` (`ctx().sim_events`), making it globally accessible to entity code without passing extra parameters through the call chain.

---

## Concurrent Sessions

The engine supports multiple `GameSession` instances coexisting in a single process. This enables the demo binary (12 AI-controlled games in a grid) and is the foundation for the networked multiplayer architecture (a host runs an authoritative server session alongside its own display session — see [Networking and Multiplayer](#networking-and-multiplayer)).

### SessionScope RAII Guard

`GameSession::SessionScope` is a nested RAII class that makes a session "active" by swapping thread-local globals:

```cpp
{
    auto scope = session.activate();  // saves current globals, installs session's globals
    game_frame(screen, state);        // all code sees this session's screen/prefs/ctx
}                                     // ~SessionScope restores previous globals
```

**On activation:**
- Saves current `thread_local current_session` and `current_game`
- Installs the session's globals
- If the session has a `session_surface_`, swaps `E_Screen->render` to point to it

**On destruction:**
- Restores the previous render surface (if swapped)
- Restores previous session globals

### Per-Session Render Surfaces

Sessions that don't own the display (`create_display=false`) allocate a private 320x200 32-bit `SDL_Surface`. When activated via `SessionScope`, `E_Screen->render` is redirected to this surface, so all rendering calls write to the session's private buffer instead of the shared display.

The display-owning "host" session renders directly to the display and doesn't allocate a separate surface.

### Demo Binary (`openglad_demo`)

Demonstrates concurrent sessions by running N independent AI-controlled games in a grid layout:

```
Main thread                          Worker threads (1 per session)
─────────                            ──────────────────────────────
Signal workers to tick        ──→    game_frame() (sim only, no render)
Wait for completion           ←──    Signal done
For each session:
  SessionScope activate
  Render to session_surface_
Composite all surfaces into grid
SDL_RenderPresent (once)
```

- Fixed 6×4 grid by default; each 320×200 session surface is cover-scaled into its display cell
- 1 host session (owns SDL window) + N sub-sessions (headless render targets)
- Each sub-session gets a unique random seed and random scenario assignment
- All sessions run in spectator mode (0-player, fully AI-controlled)

#### Pacing modes

The main loop runs in one of two modes, decided once at startup:

- **Uncapped** (the default): the sim stays at exactly one tick per 81.6 ms of wall clock (a `FixedStepAccumulator` runs 0–8 catch-up ticks per loop pass; a stall past 8 periods drops the backlog with a log line instead of slowing the game), while the loop renders and presents on every pass with no sleep and vsync off. Compositing is GPU per-cell: each session surface streams into its own texture and the renderer scales it into its display cell.
- **Lockstep**: one sim tick per rendered frame, software compositing, sleep to the 81.6 ms frame period — except frame-capture runs, which never sleep (no viewer; the capture takes frames as fast as the sim produces them). This is the pixel-pinned path — `scripts/test_demo_smoke.sh` byte-compares its composite dumps.

Lockstep is selected automatically whenever the run dumps pixels — frame capture (`OPENGLAD_DEMO_CAPTURE_DIR`) or a composite dump (`OPENGLAD_DEMO_COMPOSITE_DUMP`) — and can be forced with `OPENGLAD_DEMO_LOCKSTEP=1`. The chosen mode is logged as `openglad_demo: pacing lockstep|uncapped`.

In both modes `OPENGLAD_DEMO_MAX_FRAMES` counts **sim ticks**, so a run's game-time duration is deterministic regardless of render speed. Every run ends with an exit summary:

```
openglad_demo: 61 sim ticks, 3459 rendered frames in 4.901 s (705.7 fps, 12.25 ticks/s)
```

`ticks/s` holding ≈12.25 under load shows that render cost does not slow the game; `fps` is the render benchmark.

#### Environment knobs

Every knob is opt-in: unset, the demo takes its production path.

| Variable | Effect |
|---|---|
| `OPENGLAD_DEMO_GRID` | `COLSxROWS` grid topology (default `6x4`) |
| `OPENGLAD_DEMO_ZOOM` | Extra magnification on top of the cover scale, clamped to ≥ 1.0 (default 1.1) |
| `OPENGLAD_DEMO_SEED` | Unsigned seed for scenario shuffle and per-session RNG |
| `OPENGLAD_DEMO_MAX_FRAMES` | Stop after N sim ticks (0 = run forever) |
| `OPENGLAD_DEMO_LOCKSTEP` | `1` or `on` forces lockstep pacing without a capture or dump |
| `OPENGLAD_DEMO_VSYNC` | Set to anything but `0` to keep vsync on in uncapped mode (default: off) |
| `OPENGLAD_DEMO_CAMPAIGN` | Campaign the scenarios are loaded from (default `gladiator`) |
| `OPENGLAD_DEMO_SCENARIOS` | Comma-separated scenario ids assigned to cells in order, replacing the shuffled pool |
| `OPENGLAD_DEMO_TEAM_SIZE` | Force the generated player team size |
| `OPENGLAD_DEMO_SHOW_FPS` | One whole-grid FPS readout, top-right of the composite. Unset falls back to the `graphics`/`show_fps` setting (`--show-fps`); `0` or `off` disables. Never appears in capture frames |
| `OPENGLAD_DEMO_COMPOSITE_DUMP` | BMP path for the final presented composite, written when the run ends via `OPENGLAD_DEMO_MAX_FRAMES` |
| `OPENGLAD_DEMO_CAPTURE_DIR` | Enables showcase frame capture into this directory (indexed BMPs) |
| `OPENGLAD_DEMO_CAPTURE_SESSION` | Cell index to capture, or `-1` for the whole grid at native cell resolution |
| `OPENGLAD_DEMO_CAPTURE_FOCUS` | Capture camera: `player`, `boss`, `center` or `cell:<x>,<y>`. `boss` follows the named hostile living (strongest first), falling back to the strongest unnamed hostile when the level names nobody. `cell:<x>,<y>` is the free camera aimed at a map cell (the cell lands at the viewport's top-left, clamped to the level), which is how a media recipe frames a named terrain artefact |
| `OPENGLAD_DEMO_CAPTURE_EVERY` / `_START` / `_LIMIT` | Capture frame stride, first frame, and frame count cap |

### Spectator Mode (0-Player)

Setting `save_data.numplayers = 0` enables spectator mode:

- Uses 1 viewscreen with no seat bound at all — a true spectator peer, the
  same shape as a networked spectator (the local transport shadow admits its
  display client with `connect_spectator` and calls no `bind_player`)
- The §4.5 follow camera engages on the first preferred walker; the view
  renders the `FOLLOWING <name>` caption and no classic HUD/radar
- `InputAction::SwitchChar` (Shift+ = backwards) cycles the watched target
  through the runtime's `DisplayFollowState`, so the choice survives every
  snapshot re-sync and auto-advances when the target dies; a cycle with
  nowhere to go refuses and says `NO ONE TO FOLLOW`
- Skips all other player input processing (movement, fire, special, yell)
- All characters remain AI-controlled: no seat is bound, so no hero is
  claimed (`user() == -1`, never `ACT_CONTROL`)
- A spectator level ends on a win, the 36000-tick timeout of a level
  nobody plays (a level a seat plays never times out), or QUIT
  from the pause menu — never by its own team being wiped out

In a network lobby, removing the machine's final owned seat through Base
Camp's **SPECTATE** action leaves that client connected without a gameplay
binding; **+** adds an active seat again. The old main-menu player-count
right-click no longer exists.

---

## Data-Driven Family System

Families are class-pack data. A pack's `families/*.lua` chunks call
`og.family(order, {...})`, which populates the five runtime registries and
binds that family's behavior hooks. The built-in classes use this same path
through `packs/core/`, so the engine has no separate compiled soldier, mage,
weapon, effect, or treasure implementation.

Descriptors retain the fields generic engine code needs: wire id, display
names, stats, art and animation references, presentation data, flags, and
per-family tuning. Simulation call sites dispatch behavior through
`og::script::hooks`; pack-installed descriptors carry no native behavior
callbacks.

**Adding a new family:** create a class pack containing a descriptor, any Lua
hooks it needs, and optional art. Pin an existing `wire_id` only when
intentionally replacing that slot; otherwise use deterministic automatic
assignment. Follow the schema and determinism rules in
[`lua-classpacks-design.md`](lua-classpacks-design.md) and the complete API in
[`modding/api-reference.md`](modding/api-reference.md).

**Key files:**
- `packs/core/families/`, `packs/core/lib/` — built-in pack declarations
  and the behavior modules they share
- `src/gameplay/script/family_decl.cpp` — `og.family` / `og.anims` /
  `og.pack`: the declaration pass that harvests data and the bind pass that
  installs hooks
- `src/resources/packs.cpp` — mount, memoize, and install class packs
- `include/openglad/gameplay/families/` — descriptor and registry APIs
- `include/openglad/gameplay/script/family_hooks.h`,
  `src/gameplay/script/world_scripts.cpp` — Lua registration and dispatch

---

## Game Loop

### Native Build Flow

```
main() [src/platform/sdl/glad.cpp]
  ├── io_init()                    Initialize PhysFS filesystem
  ├── cfg.load_settings()          Load openglad.yaml configuration
  ├── GameSession session(cfg)     RAII: create screen, prefs, install globals
  ├── init_input()                 Initialize keyboard/controller mappings
  ├── intro_main()                 Display splash screen
  ├── picker_main()                Enter team picker (blocking menu loop)
  │   ├── picker_mainmenu_loop()   Main menu: New Game / Continue / Load / Quit
  │   │   └── picker buttons → HireMenu, TrainMenu, ViewMenu, ...
  │   └── glad_main()              Start gameplay (called when player clicks GO)
  │       └── game loop (blocking)
  ├── text_shutdown()              Clean up text system
  └── ~GameSession()               Restore globals, free screen
```

### Per-Frame Game Loop

```
game_frame(screen& s, GameLoopFrameState& st)
  ├── SDL_PollEvent → screen::input()    Handle input events
  ├── screen::continuous_input()         Process held keys
  ├── local_transport_shadow_send_input()  Queue local InputState
  ├── local_transport_shadow_finish_tick() Run server tick + client mirror sync
  │   ├── GameWorld::tick()                Deterministic simulation
  │   │   ├── for each entity in oblist:
  │   │   │   └── walker::act()            AI, movement, combat, specials
  │   │   ├── dead entity cleanup
  │   │   ├── treasure/effect lifecycle
  │   │   └── check level completion
  │   ├── capture_snapshot()               Build authoritative state
  │   └── apply_snapshot()                 Update local client mirror
  │       └── emit events → SimEventLog
  ├── dispatch_sim_events()              Play sounds, show notifications
  └── screen::redraw()                   Render frame
      ├── Clear buffer
      ├── Draw tile grid
      ├── draw_walker() for each visible entity (render layer)
      ├── Score panel / HUD
      ├── Radar minimap
      └── Present to display
```

Sim and render are paced independently: the sim tick interval comes solely from `world.timer_wait`, while render frequency follows the `graphics` / `target_fps` setting in `openglad.yaml` (clamped to 10–240). `target_fps: 0` is the uncapped sentinel — the render pacer is bypassed entirely, every loop pass renders, and vsync is switched off at bootstrap. It is a config-file-only knob with no Options menu entry; game speed is unaffected either way.

### Emscripten (Web) Build Flow

The web build cannot use blocking loops. Instead, a state machine drives the game from `requestAnimationFrame`:

```
main()
  ├── ... same init as native ...
  ├── picker_init()
  └── emscripten_set_main_loop(emscripten_frame_wrapper)

emscripten_frame_wrapper()    (called ~60 FPS by browser)
  ├── Accumulate delta time
  ├── Check if enough time for a game frame
  └── switch (g_game_state):
      ├── Picker:  picker_frame()  → if start requested → Playing
      ├── Playing: game_frame()    → if done → Picker
      └── Quit:    cancel main loop
```

---

## Networking and Multiplayer

OpenGlad multiplayer is **server-authoritative**: one peer (the host) runs the
deterministic simulation; every peer (including the host) renders a **mirror** of
the authoritative state that it receives as snapshots. Each machine may
contribute up to 4 local seats, with up to 16 seats lobby-wide. The same
machinery also runs single-player and local split-screen — see [Local Transport
Shadow](#local-transport-shadow).

The current network compatibility line is lobby/gameplay protocol **v24**, world
snapshot format **v19**, and replay format **v26** (a mission of several
levels, below).
Protocol v13 added the
staged-lobby channel: `StagedMatchSetup`/`StagedMatchKeyframe` wrap a
complete InitialSetup / keyframe snapshot of the host's staged world so every
peer previews the exact match before GO, plus `StartDenialReason::StageFailed`.
Protocol v12 replaced the flattened CTF snapshot block with the generic
RespawnState + ModeState blocks (every scripted mode replicates through them)
and appended `LobbySettings.shared_teams`; v9 added stable, server-issued
lobby seat identity and authoritative per-recipient ownership on top of the
Company/Base Camp multiplayer state introduced by v8. Team changes
and exact-seat removal use that identity rather than the mutable dense `P#`.
Peers reject incompatible versions during the handshake, while snapshot and
replay readers independently reject unsupported payload formats.

New Specials (protocol v19, snapshot v15, replay v21) adds three per-entity
snapshot fields, `possess_link` (u32), `kit_state` (u8) and `possess_ticks`
(i16), on what were then dirty bits 93-95 (protocol v24 moved them, below),
plus the world's `new_specials` byte; see
[new-specials.md](new-specials.md). The countdown each seat sees for its own
running timed effect (`og::sim::seat_timer`, `src/gameplay/timed_effects.cpp`)
reads only fields that already ride every snapshot (`possess_ticks`, a kit
marker's role, owner and lifetime, and the classic timers `lifetime`,
`charm_left`, `frozen_delay`, `invisibility_left`, `invulnerable_left`,
`flight_left` and `speed_bonus_left`), so a display mirror answers what the
host would; the SDL HUD, the curses status line and the text client's state
all read it. The classic timers show with the setting off too; only the
kit's own effects need it on.

Protocol v20 (snapshot v16, replay v22) adds two more per-entity fields, a
special's rest between casts: `special_rest_left` (i32) and
`special_rest_slot` (i32), on what were then dirty bits 96-97 (protocol v24
moved them, below). `living::act` counts the first down; the
pack's `with_rest` wrapper starts it (FREEZE TIME, HOWL, SCARE / WAIL, MIND
CONTROL, GLIMMER). It is not a timed effect, so `seat_timer` does not show it.

Protocol v21 (snapshot v17, replay v23) carries the Gameplay Fixes setting
(see [gameplay-fixes.md](gameplay-fixes.md)) the way v19 carries New
Specials: `LobbySettings.gameplay_fixes` is an i16 appended last,
`InitialSetupMessage.gameplay_fixes` an i16 right after `new_specials` (before
the guy list, so the controlled-ids block stays the message tail), and the
world state gains a `gameplay_fixes` byte after `new_specials`. No entity
field changes. `GameWorld::gameplay_fixes` defaults to 0 (the classic game);
the shipped default, on, comes from the cfg preference, the lobby default and
the session entry points.

Protocol v22 (snapshot v18, replay v24, save GTL v21) carries New Ability
Select (see [ability-select-design.md](ability-select-design.md)). The input
message gains one u8 `belt_cast` per local seat after the four player
bitfields (payload 21 to 25 bytes): the belt entry a Special press or hold
means, resolved by the sending client from its own hero's layout, `slot |
alternate << 3`, `0x07` for an empty key, and 0 for the classic cast. The
server never reads a layout or the setting: `sim_arm_belt_entry`
(`src/gameplay/sim_input_handler.cpp`) validates every nonzero byte against
the hero's live family, level and the New Specials setting, arms the slot and
the shift, or refuses with a cue (NO ABILITY THERE, LEVEL N NEEDED). The
guy's six belt bytes (`guy::belt`) ride `LobbyCharacterData`,
`InitialSetupGuyData` and `GuySnapshot`, appended last, and the GTL record's
six former reserved bytes at guy offset +52..+57; six zeros are the class
default, so an untouched guy is byte-identical on disk. A seat with the
setting off sends 0 and today's bits, so its frame differs from v21's only
in the header and four zero bytes.

Protocol v23 (replay v25; snapshot stays v18) brings ABILITIES to the PAUSED
menu (#376). A new client -> server message, `BeltChange` (type 25: u8
`local_slot`, u32 `entity_id`, six u8 belt bytes), sets the belt of the guy a
seat drives on the server; the next snapshot's guy list carries it to every
mirror, and a won level merges it into the save. The server refuses an edit
silently when the seat is not bound, has no body, the body is dead, the
entity id is stale (the seat switched character or possessed another between
open and BACK), or there is no guy record; `GameServer::last_belt_change_verdict()`
names the last verdict for tests. In the SDL game the PAUSED menu's
ABILITIES screen calls `PauseMenuHost::set_belt`, which `game_loop.cpp` wires
to `local_transport_shadow_set_belt` (false when no client carries that
seat). The curses client's PAUSED menu (Esc, then `a`) sends it through
`CursesClientSession::set_belt`, one implementation over the session's
`GameClient::send_belt_change` shared by local, host and joiner sessions.
Both send only when the same body is still driven. The snapshot format stays v18:
not one snapshot byte changes, and the protocol byte already rejects every
v22 peer.

Protocol v24 (snapshot v19, replay v26) carries a mission of several levels
(see [multi-level-design.md](multi-level-design.md), section 10). Every
entity record loses the floor byte and the `sizez` height of the stacked
floors it replaces (v23's dirty bits 88 and 89, so every later bit moves down
by two: the spawn point is 88-90, `possess_link`, `kit_state` and
`possess_ticks` 91-93, the special's rest 94-95) and gains a `level_index`
byte on bit 96, the index of the mission level the entity is in. The spawn
point's third byte, `spawn_level`, is the index of the walker's home level,
and a respawn entry's last byte is the index of the level its body lies in.
`worldz` and `vz` (86-87) stay: they are a thrown weapon's arc.

Protocol v24 also sends a message too large for one header in parts. Every
message has a 4-byte header (the protocol byte, the type, a u16 payload
length), so one message holds at most 65,535 bytes of payload. A larger
keyframe, delta, sim or game-flow event batch, or staged keyframe goes as
`MessagePart` messages (type 26: u8 carried type, u16 index, u16 count of 2
or more, then the next piece of the payload), back to back, every one but
the last full; a message that fits goes as before, byte for byte.
`og::sim::frame_message` is the one sending rule and `MessagePartReceiver`
the one receiving rule (`include/openglad/gameplay/net_transport.h`). Every
transport keeps a receiver per connection inside `ITransport`, so the game
client, the game server, the lobby server and the lobby clients all read a
re-assembled message as they read a classic one. A sequence that cannot be
completed is lost, not an offence, because one link can lose the rest of a
message with neither end at fault (the relay replaces a host's socket
without telling its guests when the host comes back before the relay saw the
old socket die): a new message that begins while parts are held (an
ordinary message or a part of index 0) drops them and is taken as usual,
and a later part that does not continue the held sequence (an index that is
not the next, a count or carried type that changes, or nothing held) is
dropped with it and nothing is handed on (`MessagePartReceiver::Step::Lost`).
The game heals the loss as it heals any lost message: the client's next
delta does not follow its baseline, so it asks for a keyframe. A keyframe
the client asked for and lost is made good by the server's next periodic
keyframe (at most `KEYFRAME_INTERVAL_TICKS`), and a client whose first
keyframe of a level is lost never confirms the level, which waits for it
until the server cuts it at its ready deadline (`DISCONNECT_TIMEOUT_MS`),
both exactly as when the keyframe is lost whole. A part wrong
in itself is a malformed message from that peer: too short for its fields
or not the length its header states, a carried type that may not travel in
parts, a count of 0, 1 or above the bound, an index not below its count, a
short part before the last, or re-assembled bytes above the bound. A
receiver lives only while its peer is in the middle of a message. The parts
of a peer that left are dropped after the poll that saw it go, and a
transport that keeps a peer's id across a lost and re-made link (the
WebSocket clients' one server, the relay's peers) counts the links on each
frame (`ReceivedMessage::link`), so parts the old link cut off are never
continued by the new link's frames.
A payload is at most 4 MiB (`kMaxMessagePayloadBytes`). A state above it is
never sent: the server measures every broadcast, every client's first
keyframe of a level and every level it loads in-session, and above the
bound ends the mission for every client sent the level's setup, as when
they quit it, with the words "This level has grown too large to continue."
on the level end (`EndGame`'s text), which the SDL and curses displays
show. The end is terminal unless the withdraw hook loads a level
in-session, and a level too large before its first tick runs no withdraw
hook (a reload would bring it back as large). A staged match above the
bound is refused with the same words. The measure costs no serialization
of its own: `peek_measured_keyframe` takes the size from the serialization
the keyframe's hash is computed over. An event batch carries at most 4096
events (`kMaxEventBatchEvents`), the count every reader takes; the server
sends a tick's events in as many batches as that needs. A replay stores its first keyframe
the same way, so a replay whose first keyframe fits is unchanged. The relay
forwards each part as it forwards any frame (a part is at most 65,539
bytes, within its 128 KiB frame limit).

### Core components (`og_gameplay`, SDL-free)

| Component | File | Role |
|-----------|------|------|
| `GameServer` | `src/gameplay/game_server.cpp` | Owns the authoritative `GameWorld`. Applies player inputs, steps the sim, broadcasts snapshots + game-flow events, tracks connected clients and disconnects. |
| `GameClient` | `src/gameplay/game_client.cpp` | Mirror. Sends this peer's input, applies snapshots to its local mirror world, raises callbacks (initial setup, control mapping, sim/game-flow event batches, exit/pause prompts). |
| `WorldSnapshot` | `src/gameplay/world_snapshot.cpp` | Serializes world state. Full **keyframes** and **deltas** against a baseline; per-entity `GuySnapshot`s; deterministic hashing for desync detection. |
| `ITransport` | `src/gameplay/net_transport.cpp` | Typed message channel (snapshots, input, event batches, lobby messages, hello/heartbeat, exit/pause). Implementations below. |
| `LobbyServer` | `src/gameplay/lobby_server.cpp` | Pre-game lobby: roster, seat lifecycle and team assignment, settings (campaign/scenario/difficulty, and the session rules such as `new_specials` and `gameplay_fixes`), host election, start handshake. |

**Transports** (`ITransport` implementations):

- `InProcessTransport` (`og_gameplay`) — in-memory loopback (local play + the
  host's own connection to its server)
- `MultiplexTransport` (`og_gameplay`) — fans one server out over several
  transports (e.g. local + WebSocket + relay) so the host serves loopback and
  remote peers together
- WebSocket client/server + relay (`og_platform_ws_transport`, native) and the
  Emscripten equivalents (`og_platform_emscripten_transport`, browser)

### Local Transport Shadow

`src/platform/sdl/local_transport_shadow.cpp` is the bridge that makes **every**
game — single-player, local split-screen, and networked — run through the
client-server architecture. During `glad_main`, each frame:

```
local_transport_shadow_send_input()   queue this peer's InputState
local_transport_shadow_finish_tick()
  ├── (host only) server_session.activate(); GameServer::step()
  │     └── GameWorld::tick() → capture snapshot → broadcast deltas + events
  └── display_session: drain client(s) → apply snapshot to the mirror world,
        dispatch sim/game-flow event batches → render
```

The host carries **two** `GameSession`s: an authoritative *server session* (the
real sim) and its own *display session* (a mirror, like any client). A pure
client carries only a display session and a `GameClient`. For local/single-player
play the server and the single client are both in-process (`InProcessTransport`).

### Lobby → gameplay → lobby flow

Base Camp coordinates a networked start. Its seat rail is a four-slot view of
**this machine's** seats — never the whole lobby. A slot holding one of them
opens that seat's machine-local control profile and next-level team
assignment; a slot with no seat in it is an **ADD PLAYER** button that runs the
add path (dimmed to **LOBBY FULL** at the sixteen-seat ceiling, and absent
past what the device can seat). Other machines' seats are counted on the
header line and listed in VIEW LEVEL's seat report, which is why the rail
needs no pager. The interface keeps stable seat tokens behind the dense
display ordinals, so removing a middle seat cannot retarget a command to one
of its siblings.

`IPickerLobbyClient`
(`src/interface/ui/picker_lobby_client.cpp`,
`picker_lobby_network_client.cpp`) has three implementations:

- `LocalPickerLobbyClient` — single-player / local split-screen
- `HostPickerLobbyClient` — hosts a `LobbyServer` over a `MultiplexTransport`
- `JoinPickerLobbyClient` — connects to a remote host

**The staged lobby.** Every lobby OWNER (the local client, the SDL/
curses hosts, the dedicated server) owns an `og::server::MatchStage`
(`src/server/match_stage.cpp`, SDL-free, dual-listed into `og_interface`
beside `headless_server_runtime.cpp` — the `level_runtime_data.cpp`
precedent): the match's REAL world is assembled in the lobby, before GO,
through the dedicated-server pipeline (level load, roster spawn, level
`on_load`, mode init), pinned to a per-round match seed, rebuilt behind a
250 ms trailing-edge debounce whenever the launch inputs change, and held
dormant (nothing constructs a GameServer over it, so nothing can tick it).
The serialized setup+keyframe pair broadcasts to joiners, whose
`StagedPreviewMirror` heals a headless local load from the same bytes; VIEW
LEVEL renders and censuses that world on every client identically. At GO the
launch ADOPTS the staged world — object handoff for the dedicated server and
curses sessions, content transfer for the SDL shadow — so preview == launch
is a byte identity, and `GameServer::step`'s level-start gate holds tick 1
(and its event drain) until every seeded client is ready.

```
Base Camp / picker_team_build (lobby)     each peer
  ├── poll lobby, show status lines
  ├── MatchStage: observe change key → debounced restage → broadcast pair
  ├── add/remove local seats and edit owned seats
  ├── host: request_start_game() ──┐
  └── join: wait for handoff       │   StartGame broadcast
                                   ▼
  install_gameplay_runtime() → reset_network_{host,client}_transport_shadow()
        creates the per-level GameServer / GameClient on the live transport,
        ADOPTING the staged world (the display stays a keyframe-healed mirror)
  glad_main()  ── play the level ──
  glad_main returns (world.end != 0) → back to Base Camp
  resume_after_level()  reuse the SAME connection; a fresh match seed and the
        advanced cursor restage the next round's world in the lobby
```

Between levels every peer returns to Base Camp (single-player parity).
The lobby connection **persists across `glad_main`** — `install_gameplay_runtime`
keeps the host/join client's transport refs and `LobbyServer` alive (dormant
during gameplay; the lobby is never polled inside the game loop), and
`resume_after_level()` re-syncs over the live socket rather than reconnecting.
Finishing a level (win, exit-portal, or withdraw) ends every peer's display
(terminal `EndGame`); the host advances the campaign cursor and the menu starts
the next level fresh.

### Per-player save isolation

A networked session must not let one player's active company gain or lose another
player's characters. The combined live roster is written to a transient
`"netsession"` slot; each player's private company slot (`save0` by default) only
ever receives **its own**
characters (matched by transient `guy::owner_player_index` / `owner_save_slot`
tags carried on the snapshot wire), advanced as if it had played solo — see
`SaveData::merge_owned_guys_from` and `persist_owned_characters_to_save0`.

---

## Campaigns, Levels, and Scenarios

### Structure

- **Campaign** — A collection of levels with a progression order. Shipped as `.glad` packages (zip archives). The seven shipped campaigns are committed as plain source trees under `campaigns/<id>/` (campaign.yaml, scen/, pix/, icon.png); the build composes each tree into `build/<preset>/builtin/<id>.glad` with `scripts/make_glad.py` — a deterministic writer (stored members, bytewise-sorted paths, fixed timestamps), so identical trees always produce byte-identical archives. Pack-bearing campaigns (modes, concept) keep their pack Lua in the same tree, under `campaigns/<id>/packs/<pack-id>/`, which the archive holds at the same path. The build composes an archive again when its tree changes in any way, a file deleted or put back with an older modification time included: each archive's input list (every file's SHA-256, size and path) is made on every build and decides, never the files' times (`cmake/OpenGladGladArchive.cmake`). The dev-only `concept` playground composes into `build/<preset>/builtin-dev/concept.glad` instead — tests, tooling and media capture load it from a build tree, but nothing installs, packages or preloads it, so it never reaches players. `tests/unit/test_builtin_archives.cpp` pins the staged archives against the source trees byte-for-byte.
- **Level** — A single scenario file defining a tile grid, entity placements, objectives, and intro text.
- **Scenario** — The in-game term for a level. Each has a numeric ID; the player progresses through them sequentially.

### Level Data Format

Levels are stored in a binary `.fss` format (versioned). The `level_data` class handles loading and saving:

```
level_data
├── grid[GRID_SIZE][GRID_SIZE]  — tile type array (grass, stone, water, ...)
├── oblist                       — entity spawn positions and types
├── title, description           — level metadata
├── par_value                    — target completion score
├── exits[]                      — connections to other levels
└── version                      — format version for migration
```

### Save Data

`save_data` stores the player's progress across levels:

```
save_data
├── team_list[24]           — array of unique_ptr<guy> (player characters)
├── current_campaign        — active campaign name
├── current_level           — next level to play
├── completed_levels        — set of finished level IDs
├── score, cash             — team resources
└── numplayers              — runtime-only 0–4 local seat/view projection
```

Save slots are numbered 0–9. Slot 0 is the auto-save. The game saves after each completed level.
The local player count (including spectator mode at 0), active seat tokens, and
seat-team assignments are session state. They are not restored from or
persisted in a company save. Although `numplayers` remains as an in-memory
compatibility projection in `SaveData`, GTL writers emit a fixed one-player
marker and current readers ignore the old field. Direction modes and keymaps
live in the shared configuration, outside company storage.

### Campaign Packages

Campaigns can be distributed as ZIP archives. The `zip_api` module handles creation and extraction. PhysFS mounts campaign directories as virtual filesystems, allowing the game to load assets from ZIP files transparently.

### Multiplayer Arenas (scripted levels)

The seven competitive modes (player guide: [docs/mp-game-modes.md](mp-game-modes.md)) are
level-driven Lua: a level whose type byte carries `GameWorld::TYPE_SCRIPTED` (0x20) hands its
match rules to the mounted campaign pack's per-level hook registrations
(`og.register_level_hooks`: `on_mode_init`/`on_mode_tick`/`on_damage`/`on_respawn`/
`on_entity_death`). `og::sim::mode_run_tick` (src/gameplay/mode/mode_tick.cpp) owns the fixed
frame: lazy activation (a scripted map whose init fails falls to classic rules the next tick),
the per-tick win-latch re-assert (`og.end_level`/`og.declare_winner` write the latch; the tick
entry zeroes the world's end fields), the respawn timers, and the `on_mode_tick` dispatch.
`og::sim::ModeState` (64 replicated int32 vars + a generic HUD channel: 4 text lines, 4 entity
beacons, a mode name) is the ONLY durable home for Lua mode state; clients render ModeState,
never mode names in C++.

The respawn engine (`src/gameplay/respawn/respawn.cpp`, state in
`respawn/respawn_state.h`) survived the CTF engine retirement: queue, timers, team anchor
arrays, RNG-free revive/placement paths, and the classic difficulty-submenu modes. Scripted
modes schedule through `og.respawn_schedule` (eligibility is Lua's) and reposition in
`on_respawn`; corpses persist in `oblist` so control bindings and per-player save merging
survive, and team wipes never end an undecided scripted match.

`RespawnState` and `ModeState` replicate as their own `WorldSnapshot` blocks (introduced at
snapshot v11 / protocol v15 / replay v17; the live triple is `kSnapshotFormatVersion`,
`kNetworkProtocolVersion` and `kReplayFormatVersion` in include/openglad/gameplay/), so
mirrors, late joiners, replays, and the curses/text HUDs need no
extra wire messages — a mid-join keyframe restore carries a running match. Match settings
(`ctf_team_count`/`ctf_capture_limit`/`ctf_respawn_ticks`/`ctf_strip_scenario_troops`, and the
match clock `time_limit` in sim ticks — the storage names keep their historical prefix; Lua
reads them as `og.match_setting`) follow the versioned SaveData (GTL v10, `time_limit` v17) →
LobbySettings → game start → `GameWorld::ctf_requested_*` path. The session rules
`new_specials` and `gameplay_fixes` take the same LobbySettings → InitialSetup → world path but
are never written to the GTL (a per-machine cfg preference seeds them).
`LobbySettings.shared_teams` (v12) carries the versus/shared-teams rule on the wire (the host
derives it from the campaign's `matchup: versus` yaml key), and the lobby also carries the
loaded map's authored-team mask (start markers) so every peer agrees on sparse team domains.
With the type bit clear, every scripted path reduces to one false branch: zero extra RNG draws,
events, or entity changes (classic parity preserved).

The shipped modes campaign (40 scenarios: TDM 300-305, CTF 500-509, Onslaught 800-803,
Soccer 820-823, Basketball 824-829, Mutant 840-843, FFA 850-855) is generated into
`campaigns/modes/` by `tools/modes_mapgen` via `scripts/generate_modes_campaign.sh`;
the build composes that one tree — including the hand-authored pack at
`packs/modes.core/` (seven mode scripts, shared libs, flag/waypoint/ball/basketball
families, sprites), which the generator preserves except for its generated
`lib/mode_levels.lua` manifest — into the
archive, so luals/lint/coverage see exactly the shipped bytes.
`scripts/gen_modes_sprites.py` paints the pack sprites.

---

## Custom Sprite Packs

Players can drop PNG overrides into `~/.openglad/extra_pix/<pack-name>/` and select the active pack from the Options menu. PhysFS mounts the chosen directory over `pix/` at startup and on selection change, so custom assets are picked up without a restart.

### Directory Convention

Packs are flat subdirectories of the user data `extra_pix/` folder (created alongside `campaigns/`, `save/`, and `cfg/` at startup):

```
~/.openglad/extra_pix/
    my-pack/
        soldier.png
        knife.png
        ...
```

Each subdirectory name is the pack identifier. Files shadow built-in `pix/` assets by exact filename match.

### How It Works

1. **Settings persistence** — Active pack stored in `openglad.yaml` under `graphics` / `sprite_sheet` (empty string = no override).
2. **Startup mount** — `apply_sprite_sheet_setting()` in `src/resources/io/platform_io_common.cpp` is called in `glad.cpp` after `cfg.load_settings()` and before `GameSession` construction. It mounts the chosen pack directory at the PhysFS `"pix/"` mount point with prepend priority.
3. **Hot-swap** — When the user changes the selection from the Options menu, `apply_sprite_sheet_setting()` unmounts the old pack and mounts the new one, then `loader::reload_graphics_if_stale()` reloads all sprite data. Reloading frees buffers that live render components still borrow (menu buttons hold `pixieN` facings pointers into loader memory, and the SCENARIO screen keeps a loaded world), so it is only safe from a handler that returns `MENU_REDRAW`: the menu frame skeleton then re-creates every button pixie (`reset_buttons` → `init_buttons`) and re-runs the level-reload guard **before** anything draws. Live walkers can exist while the options menu is open, so that frame skeleton, not the menu, is what makes the reload safe.

### Precedence vs. campaign art

Campaign packages (`.glad`) also PREPEND on mount and may ship their own `pix/` entity art, which would silently outrank the sheet after any mid-session campaign switch. The rule is: **an explicitly configured user sprite sheet wins `pix/` lookups for the exact filenames it ships; the campaign wins for everything else.** `mount_campaign_package_with_error()` enforces it by calling `reassert_sprite_sheet_mount()` (re-prepend of the sheet) after every successful campaign mount, so the outcome no longer depends on mount order. Campaign class-pack sprites (`packs/<id>/sprites/*.png`) resolve by full virtual path and can never be shadowed by a sheet.

### Campaign-switch reloads

Loaders record the `og::resources::sprite_source_generation()` they last rebuilt at; campaign mounts/unmounts and sprite-sheet (re)mounts bump the counter (the editor-save `remount_campaign_package_with_error()` deliberately does **not** — it restores the identical source set). Every campaign-switch flow calls `loader::reload_graphics_if_stale()` at a render-safe point (picker campaign handlers, the gameplay-entry net in `game.cpp`, editor entry/campaign-switch, replay bootstrap, the headless wire chokepoint in `platform_headless.cpp`, and the text/curses pickers); a same-campaign level advance is a generation-check no-op. The networked lobby-poll campaign sync deliberately never reloads mid-menu-frame — the gameplay-entry net covers it. Under `TESTING`, `create_walker_owned` traces when a walker is created from a stale loader so tests can pin that the enumerated flows never enter gameplay stale.

### Key Files

| File | Role |
|------|------|
| `src/resources/io/platform_io_common.cpp` | `apply_sprite_sheet_setting()` / `reassert_sprite_sheet_mount()` — PhysFS mount/unmount logic, campaign-mount precedence |
| `include/openglad/resources/gloader.h` | `loader::reload_graphics()` / `reload_graphics_if_stale()`, `og::resources::sprite_source_generation()` |
| `src/interface/ui/picker.cpp` | `pick_spritesheet()` submenu and Options menu button |

---

## Build System

### CMake (Primary)

The project uses CMake 3.25+ with preset-based configuration. The root
`CMakeLists.txt` holds the options, the shared helper functions, and the
component/executable/install rules; five modules under `cmake/` carry the bulk
and are `include()`d from it, so they run in the same scope:

| Module | Contents |
|--------|----------|
| `cmake/OpenGladSources.cmake` | The component source lists — the single place a new `.cpp` is registered |
| `cmake/OpenGladDependencies.cmake` | External packages, with FetchContent as the fallback |
| `cmake/OpenGladTests.cmake` | Test executables, groups, and CTest registrations |
| `cmake/OpenGladCoverage.cmake` | The combined C++ + Lua coverage gate and the API stub drift check |
| `cmake/OpenGladGladArchive.cmake` | `og_add_glad_archive`: composes a campaign archive from its tree, again whenever the tree's input list changes; `og_add_input_list`: that list, made on every build, which the web build's preload link also depends on |

`GAME_SOURCES_NO_MAIN` is derived from the component lists rather than
maintained beside them, so a file added to a component reaches every target
that needs it. Integration tests compile those same lists under `TESTING` into
matching `og_*_test` component archives and consume them through the
`og_game_test` interface aggregate; there is no second monolithic source list.

**Configure and build:**
```bash
cmake --preset ci-test        # Configure
cmake --build --preset ci-test # Build
ctest --preset ci-test         # Run tests
```

### CMake Presets

| Preset | Purpose |
|--------|---------|
| `dev-debug` | Development debug build (Ninja, tests enabled) |
| `dev-release` | Optimized build (RelWithDebInfo, tests off) |
| `ci-test` | CI standard build + all tests |
| `ci-asan` | ASan + UBSan sanitizer build |
| `ci-tsan` | ThreadSanitizer build |
| `ci-coverage` | Coverage-instrumented build (the coverage gate) |
| `ci-fuzz` | libFuzzer targets |
| `dev-debug-vcpkg` | With vcpkg toolchain |
| `dev-debug-conan` | With Conan toolchain |
| `web-emscripten` | Emscripten/WebAssembly build |

### CMake Targets

**Component libraries** (build/dependency enforcement level):
`og_core`, `og_gameplay`, `og_resources`, `og_interface`, `og_platform_sdl`

**External libraries:**
`og_ext_lodepng`, `og_ext_yaml`, `og_ext_zlib`, `og_ext_libzip`, `og_ext_physfs`, `og_ext_ixwebsocket`, `og_lua`

**Aggregate target:**
`og_game` — INTERFACE library linking all component libraries with `--start-group`/`--end-group` for cyclic resolution.

**Executables:**
- `openglad` — The game
- `openscen` — The level editor (same source as openglad, compiled with `-DOPENSCEN`)
- `openglad_demo` — Multi-session demo (N concurrent AI-controlled games in a grid)
- `openglad_text` — Headless text-mode client (no SDL)
- `openglad_curses` — Zero-SDL **ncurses** client: a roguelike terminal renderer +
  keyboard input backend over the same simulation, menus, save/level loading, and
  networking. See [docs/ncurses-client.md](ncurses-client.md).

**Test executables (run via `ctest --preset ci-test`):**
- `og_unit_*` (e.g. `og_unit_sim`, `og_unit_families`, `og_unit_entity`, `og_unit_data`) — headless unit binaries
- `og_unit_network` — headless transport/network tests; the focused TSan target
- `og_test_*` (e.g. `og_test_walker_combat` … `og_test_mass_coverage`) — SDL integration group binaries
- `og_test_curses` — ncurses client unit + integration + networking tests (SDL-free, TTY-free)
- `openglad_text_sim` — Text client simulation tests
- `openglad_text_picker_interactive` — Text client picker tests
- `openglad_text_unsupported` — Text client unsupported-operation tests
- `emscripten_build_test` — WebAssembly build verification; native CI records its delegation to the WASM workflow

Native groups run through `tests/fixtures/run_isolated.py`, which gives each
process private writable copies of its runtime assets and configuration. CTest
owns the `scenario99_setup` / `scenario99_cleanup` fixture needed by parity and
the canary preflight CLI test. Direct canary invocations install that input with
`python3 tests/fixtures/scenario99.py setup "$PWD"`.

Cinematic recording scenarios live in `tools/capture_gameplay/` and run through
`og_capture_gameplay`. Behavioral scene tests continue to assert
their state and rendered output on ordinary test runs; recording commands
supply requested proof media.

### Compiler Settings

- **C++ Standard:** C++20 (`CMAKE_CXX_STANDARD 20`)
- **C Standard:** C11 (for fetched/package dependency C libraries)
- **Warnings:** `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
  -Wshadow` (project code only). `-Wsign-conversion` is named explicitly
  because GCC's C++ `-Wconversion` does not imply it while Clang's does.
  The tree is warning-free under both, and `OPENGLAD_WARNINGS_AS_ERRORS`
  is ON in the `ci-test`, `ci-asan` and `ci-tsan` presets to keep it that
  way — a new warning is a build failure, not a log line.
- **Fetched compatibility code:** Compiled with `-w` (dependency warnings suppressed)
- **Sanitizers:** Optional ASan + UBSan via `ENABLE_SANITIZERS`

### SDL and Headless Build Targets

The project builds three executables from shared source with platform-specific implementations:

- **`openglad`** (SDL client) — Full graphical game with rendering, audio, and input via SDL3. SDL platform code lives in `src/platform/sdl/` and `src/interface/`.
- **`openglad_text`** (headless client) — SDL-free text-mode client for simulation, testing, and scripting. Headless platform code lives in `src/platform/text/`.
- **`openglad_server`** (headless host) — SDL-free dedicated server that hosts a networked game (runs the authoritative `GameServer` + `LobbyServer` with no display); `src/server/headless_server_runtime.cpp`.
- **`openglad_curses`** (ncurses client) — SDL-free *playable* terminal client. It links the same SDL-free components the dedicated server does, plus the shared menu model (`menu_model`/`picker_common`/`picker_state`) and a new ncurses front end (`src/platform/curses/`). It runs every game through the engine's own client-server architecture (`InProcessTransport` for local play, WebSocket for networked), rendering the mirror `GameWorld` as a roguelike (one character per tile, one character per "dude" on its nearest tile) and translating key presses into the engine's `InputState`. All of its logic sits behind an `ITerminal`/`IClock` seam so the whole client is tested headlessly with no TTY (`og_test_curses`).

The SDL, text, server, and curses targets link the same core components (`og_core`, `og_gameplay`, `og_resources`; SDL also links `og_interface` and `og_platform_sdl`; the server and curses clients additionally link `og_platform_ws_transport`). The SDL/headless boundary is enforced via link-time dispatch: shared code calls functions declared in `level_data_hooks.h` (e.g., `create_level_render`, `level_data_wire_entity_from_screen`), which have separate implementations in `sdl_context_services.cpp` (SDL) and `platform_headless.cpp` (headless).

**Key boundary files:**

| File | Purpose |
|------|---------|
| `src/interface/sdl_context_services.cpp` | SDL implementations: view control wiring, entity rendering hooks, level draw |
| `src/interface/walker_render_bridge.cpp` | SDL `walker` member functions: render component, destructor, frame management |
| `src/platform/text/platform_headless.cpp` | Headless stubs: filesystem init, no-op/warning render functions |
| `src/platform/text/walker_headless.cpp` | Headless `walker` member functions: no render component, sim-only frame tracking |
| `include/openglad/resources/level_data_hooks.h` | Shared declarations enforcing signature parity between SDL and headless |

**Render component pattern:** `walker` holds an optional `std::unique_ptr<WalkerRender> render_`. SDL builds create the component in `attach_render()`; headless builds leave it null. Entity code checks `if (render_)` before delegating to the render component. `LevelData` follows the same pattern with `std::unique_ptr<LevelRender> renderer_`.

### Legacy Build Scripts

Shell scripts in `scripts/` provide convenience wrappers:

| Script | Purpose |
|--------|---------|
| `build_native.sh` | Quick native build via CMake dev-release preset |
| `build_test.sh` | Build all grouped test binaries via CMake |
| `build_web.sh` | Emscripten/WASM build to `dist/` |
| `build_coverage.sh` | Coverage instrumentation with lcov report |

### Web Build

The Emscripten build compiles to WebAssembly with the SDL3 port:

```bash
source /path/to/emsdk/emsdk_env.sh
./scripts/build_web.sh
# Output: dist/play.html, play.js, play.wasm, play.data
cd dist && python3 -m http.server 8080
```

Key flags: `--use-port=sdl3`, `-sASYNCIFY`, `-sALLOW_MEMORY_GROWTH=1`, `-sINITIAL_MEMORY=67108864` (64MB).

`play.data` is packed at link time from `cfg/`, `pix/`, `sound/`, `packs/` and the composed `builtin/` archives. The link depends on the archives and on an input list of every file under the four repository directories (`og_add_input_list`), so an incremental web build packs them again when any of those files is deleted, added, renamed or changed, and does not relink when none is.

---

## Test Structure

### Test Pyramid

```
┌─────────────────────────────────────────┐
│       SDL Integration Test Groups       │  Full game flows split across
│              (og_test_*)                │  many binaries, runs via CTest
├─────────────────────────────────────────┤
│         Text Client Tests               │  Headless simulation, picker
│     (openglad_text_*, 3 CTest entries)  │  No display required
├─────────────────────────────────────────┤
│           Headless Unit Tests           │  Pure logic, no SDL init
│              (og_unit_*)                │  GameSession RAII, sim determinism,
│                                         │  session isolation, spectator mode
└─────────────────────────────────────────┘
```

### Test Frameworks

All native test binaries use real GoogleTest (`<gtest/gtest.h>`).

**Integration tests** (`tests/integration/integration_main.cpp`):
- SDL-backed GoogleTest binaries grouped under `og_test_*`
- Standard `TEST(Suite, Name)` and `TEST_F(Fixture, Name)` cases with `ASSERT_*` / `EXPECT_*`
- Binary-local listing/filtering via `--gtest_list_tests`, `--gtest_filter`, and `--gtest_shuffle`
- Per-test world cleanup handled by a GoogleTest event listener after each case
- Trace system: `TRACE("category", "message")` for behavioral verification

**Unit tests** (`tests/unit/unit_main.cpp`):
- Headless GoogleTest binaries grouped under `og_unit_*`
- Shared headless `GameSession` plus fallback world/save/event context restored by a listener
- No SDL initialization; pure logic only

**Simulation semantics** ([sim-semantics.md](sim-semantics.md)):
- Every branch line of the simulation carries a comment above it: a
  `rule:` naming the tests that assert it, or a `plumbing:` line saying why
  there is nothing to assert
- The `semantics_check` CTest entry (`scripts/semantics/check_semantics.py`)
  fails on an uncovered branch line, a comment that covers no branch, or a
  cited test that does not exist

### UI/Menu Testing Pattern

Menu functions block in event loops. Tests use a separate thread to drive navigation:

```cpp
static int injector_thread(void* data) {
    wait_for_interactable("button_id", 5000);  // Wait for button to exist
    wait_for_menu_frames(2);                    // Settle on a completed engine frame
    interact("button_id");                      // Click by ID
    return 0;
}

TEST(MenuFlow, picker_main_unwinds) {
    SDL_Thread* t = SDL_CreateThread(injector_thread, "inj", nullptr);
    g_picker_max_mainmenu_calls = 1;  // Limit loop iterations
    picker_main(0, NULL);             // Blocks until menus unwind
    SDL_WaitThread(t, nullptr);
    cleanup_picker_state();
    g_picker_max_mainmenu_calls = 0;
}
```

### CI Pipeline

Native CI builds each configuration once with the locked Nix flake. The
producer exports its compiled bundle and dependency closure. It reads the
CTest plan through a read-only link to that output. Fresh runners check out
the same SHA, import the dependencies, and verify and restore the product NAR
directly into their writable build tree before running tests. Moving the
restored tree into place avoids a second product copy in the Nix store. Test execution happens on every run, including a Nix cache hit.
Each consumer depends on its own configuration's producer, so a slower build
does not hold up unrelated lanes.

No producer keeps a cache of its exported output. One keyed by the exact
derivation could only serve a complete rerun of an unchanged commit, and the
ASan lane's cost a probe job at the head of its serial path (1m24s) and
2.9 GiB of the repository's 10 GiB cache budget per entry. An ASan or coverage
rerun compiles nothing either way, because the compiler cache below was saved
under that commit's own key.

The ASan and coverage lanes begin with a decision
(`scripts/ci/compile_fanout.py`): it finds the newest compatible compiler
cache without downloading it and compares this commit's tree with the tree
of the commit that cache was saved for. When no more than 24 objects can
have changed and nothing wide did (a header, a build description, a path
the script does not name), the fan-out below is skipped and the producer
compiles the difference itself, in its unwarmed mode: any number of misses,
but every request through the cache and every miss compiled and stored
once. Eight warmers that found every object already cached cost 1m34s
(coverage) and 2m47s (ASan) before the producer started. The decision
changes only how long the lane takes.

Otherwise eight workers partition the complete generated
compile-command inventory, execute exactly their assigned compiler commands,
through CMake's captured compiler launcher, and publish only immutable
`sccache` result deltas. Mutable preprocessor indexes stay local to each
process; the producer recreates those indexes while resolving the transported
result objects. If independent workers serialize the same result key
differently, merge retains the first result just as a shared central cache
would. Both lanes key every object by its target path as well as its inputs:
a coverage object embeds that path, and ASan entries shared between targets
were read by a hundred targets at once, which sccache answered with
extraction failures (27 repairs against a budget of 26 after one cold
fan-out). The authoritative build requires at least 98% of compiler requests to
hit those transported objects, permits at most 32 sccache extraction-repair
compilations, and rejects ordinary cold misses, uncacheable work, compiler
failures, timeouts and cache-write errors. The repaired cache becomes the
persistent seed for later revisions: the newest entries up to 1 GiB, which
keeps everything the build just read, since sccache refreshes an entry's
timestamp when it serves it. The seed is restored into and saved from one
directory, `build/sccache-seed`, because `actions/cache` derives a cache's
version from its path as well as its key: a seed saved from any other
directory is never restored. Workers deliberately do not request Ninja
object edges, whose CMake target-order dependencies would duplicate shared
library compilation across workers. Nix's derivation-specific random seed and
self-rpath are canonicalized so all workers and the producer generate the same
objects. The producer
requires all eight matching manifests, merges them with the latest compatible
cross-commit seed, performs the ordinary full Nix build, and requires every
compiler request to hit the merged cache. Thus compilation
is distributed without transporting object trees or bypassing Ninja's final
dependency, archive, link, and gate graph. The merged cache is an explicit Nix
input, so the build remains sandboxed and reproducible. Nix may also substitute
unchanged dependencies from its configured binary caches. Worker artifacts
remain local to the workflow run, and tests execute afresh even when the
producer restores a cached bundle.
Producer summaries record measured realization/export time and closure size;
end-to-end CI timing must be read from completed runs.

Each lane's jobs run in a shell cut to what the lane uses, because every job
pays for its shell before its first step: `ci-coverage` (the producer's tools
and libraries plus gcovr and LuaLS, 0.5 GiB to fetch), `ci-sanitizer` for ASan,
TSan and the fuzzers (Clang and LLVM, 0.85 GiB), `ci-canary` (GCC and the X11
display stack, 0.55 GiB), `ci-wasm` for the web build (Emscripten and
ccache, 1.3 GiB) and `ci-verify` for the completeness jobs (an interpreter,
82 MiB). The general `ci-native` shell is 1.7 GiB and builds two packages no
bundle consumer links; no workflow uses it. Every producer exports
its bundle without the closure members the public Nix cache signed (for
coverage, the toolchain: 538 MiB beside a 1.4 GiB product): every worker's
store already holds them through its shell, and `restore` realises any it
lacks before copying the few paths the build itself made. Workers fetch the
bundle over eight byte ranges and require the digest GitHub recorded for the
artifact (`.github/actions/fetch-bundle`), falling back to the ordinary
download. The coverage gate job restores no compiled bundle; see
`scripts/coverage/README.md` ("Current CI collection") for what each worker
ships and what the gate checks. A newer push to a pull request cancels that
pull request's run in progress in every lane; runs on master, nightly runs
and manual runs are never cancelled.

The web build keeps two caches of its own. Emscripten's system libraries and
SDL3 port are restored for the pinned toolchain. Object files go through
ccache: a pull-request build reads it (an unchanged tree compiled in 15 s
against 182 s and linked a byte-identical `play.wasm`), while a master build
compiles every object and only writes it, so no deployed production artifact
contains a cached object.

Coverage uses GCC; ASan, TSan and fuzzing use the pinned Clang toolchain.
ASan and UBSan compile at `-O1` without sibling-call optimisation (3.4 to 8
times faster than `-O0` on compute-bound tests, every frame still on the
stack); coverage must stay at `-O0`, and counts with lock-free counter updates
in processes confined to one CPU (`scripts/coverage/README.md`, "The lock
prefix, and the one CPU that replaces it").
The sanitizer, fuzz and canary bundles use minimal debug information, packed
relative relocations and compressed debug sections; the coverage bundle is
compiled without debug information, which gcov never reads. The sanitizer and
fuzz producer checks execute a bundled
diagnostic fixture afresh and require exact source lines for memory errors,
integer overflow, float conversion errors, or the TSan data race. The Nix
environments disable the wrapping arithmetic flag that would otherwise hide
signed integer overflow from UBSan. Instrumented transport and PNG dependencies
retain their debug line tables.

| Workflow | Gates |
|---|---|
| `test.yml` | A fan-out decision, then (when the push is large) eight compile-cache warmers, feed one authoritative ASan build; the full ASan + UBSan suite runs in eight test shards; focused TSan over the three `og_unit_network` entries, relay typecheck/tests once, and a separate SDL-disabled server build |
| `coverage.yml` | The same decision and warmers feed one authoritative coverage build; the full semantic and parity suite runs in eight test shards that ship raw counters; one gate scans them and applies independent >98% line / 100% function gates for C++, pack Lua, and their union |
| `parity-canary.yml` | One normal configuration feeds three mutation workers, the real X11 display lane, and all campaign drift generators |
| `fuzz.yml` | Instrumented libFuzzer targets; crashes retain reproducers |
| `release.yml` | Portable optimized native packages and the reusable WASM workflow; publish only after both pass for the commit |
| `wasm-e2e.yml` | One WASM artifact feeds four browser shards and two advisory WebKit touch jobs (one per orientation); deployment follows the required tests and does not wait for the advisory ones |

`scripts/ci/test_matrix.py` reads CTest's complete inventory and groups fixture
setup, consumers and cleanup on the same worker. Recorded test times and each
entry's CTest `PROCESSORS` or `RUN_SERIAL` reservation affect placement only;
new tests always enter the plan. The timing manifest records
the configuration and outcome of its complete measurements. Each lane uses its own
measurements when available. Each test runs once. The aggregate
requires every planned shard and every JUnit result, rejects skipped or failed
CTest entries, and checks that the disjoint shard union equals the inventory.
GoogleTest partitions retain one compiled binary and divide its cases across
bounded CTest entries. Their complete index sets and filters are checked before
execution; inherited GoogleTest filters and repeat settings are cleared. The
three cleanup-leak pairs remain in their own unsplit processes. Full JUnit
output exposes internal GoogleTest skips: semantic skips fail, while existing
opt-in recording, benchmarking, live-relay and unavailable dummy-display checks
are reported by name and reason.
`emscripten_build_test` is the one explicit delegation to the required WASM
build and browser graph. TSan records its focused network selection separately.

Coverage workers scan the complete compiler-note inventory, including zero-hit
code. They emit gcovr JSON and raw per-process Lua dumps, retaining source
sidecars. The aggregate checks identical compiler notes and source grids before
merging JSON into LCOV, HTML and text reports. It then invokes the combined
reporter with the merged trace and all Lua evidence; missing artifacts fail
before the percentage gate. Profiles are never copied over another worker's
`.gcda` files. The C++ population includes `src/` and first-party
`include/openglad/` headers; the Lua population comes from the static inventory.

A second diagnostic trace uses the same product roots but omits profiles from
objects compiled with `TESTING`, as identified by `compile_commands.json`.
Workers collect and merge that object population separately. The report lists
its uncovered functions and missed lines inside `TESTING` conditionals, so a
covered aggregate function cannot hide an unexecuted production alternative.
This diagnostic has no additional percentage floor; its required artifacts
and object/source inventories are still checked for completeness.

The parity observation census runs four disjoint scenario partitions before
the original coverage gates. A fresh fixture nonce, exact scenario IDs, counts
and observations bind all four records to that run. Missing, duplicated or
stale records fail the aggregate. Fixture dependencies keep those processes
on one matrix worker; no partial census can stand in for the complete corpus.

The canary selects its complete corpus before partitioning mutation groups.
PRs select the whole Lua arm, touched C++ pins, and changed scenario specs;
harness, fixture, Nix or CI machinery edits escalate to all rows. Master pushes,
nightly runs and manual dispatches also select all rows. Three private writable
checkouts apply independent groups, and the aggregate requires every selected
row's own predicates to detect its mutation. Golden byte drift alone cannot
satisfy that check. No workflow recaptures parity goldens.

The real-display consumer runs `og_test_display_x11` through
`scripts/ci/run_x11_display_lane.sh`: one X screen with XRandR modes and openbox,
then two X screens without a window manager. Campaign drift runs all six
compiled mapgens against `campaigns/` and requires a clean generated tree.
These consumers reuse the normal canary configuration without compilation.

Release keeps the system toolchain for portable native archives: Nix-linked
ELF binaries require `/nix/store` and cannot replace the Linux tarball. The
Linux optimized package build also compiles the server and curses client and
verifies the server's SDL-free link. The WASM build uses the Nix toolchain.
Its immutable artifact and embedded version stamp pass unchanged through
browser testing to the PR preview or master deployment. Release is the sole
caller, avoiding duplicate branch-push WASM builds. On master, deployment
remains relay worker → permanent `v2-<n>` archive alias → production Pages;
PRs retain their preview link and sticky comment.

---

## Important Files and Entry Points

| File | Purpose |
|------|---------|
| `src/platform/sdl/glad.cpp` | **Entry point.** `main()`, Emscripten frame wrapper, game state machine |
| `src/platform/sdl/glad_gameplay.cpp` | `glad_main` / `glad_init`: per-level gameplay bring-up and teardown |
| `src/platform/sdl/game_session.cpp` | RAII root: creates screen, prefs, SessionScope, per-session surfaces |
| `src/platform/sdl/demo.cpp` | Multi-session demo: N concurrent AI games in a grid |
| `src/platform/game_context.cpp` | `GameContext` and `ctx()` global accessor |
| `src/platform/sdl/game_loop.cpp` | Per-frame loop: `game_frame()` and `game_frame_with_result()` |
| `src/interface/screen.cpp` | Game world wrapper: `tick_world()` drives `GameWorld::tick()`, `redraw()` renders + dispatches events |
| `src/gameplay/game_world.cpp` | `GameWorld::tick()` — the deterministic, server-authoritative simulation step |
| `src/gameplay/walker.cpp` | Base entity class — all game objects inherit from this |
| `src/gameplay/living.cpp` | AI behavior for enemies and NPCs |
| `src/gameplay/families/` | Family string-id / namespace resolution (the descriptors themselves come from class packs) |
| `packs/core/` | Built-in class pack: `families/*.lua` declarations, `lib/` behavior modules |
| `src/gameplay/sim_event_log.cpp` | Event accumulator: decouples sim from rendering/audio |
| `src/gameplay/game_server.cpp` | Authoritative `GameServer` (multiplayer + local runtime) |
| `src/gameplay/game_client.cpp` | `GameClient` mirror |
| `src/gameplay/lobby_server.cpp` | Pre-game `LobbyServer` |
| `src/gameplay/world_snapshot.cpp` | World state snapshot/delta serialization |
| `src/gameplay/net_transport.cpp` | `ITransport` interface + message serialization |
| `src/platform/sdl/local_transport_shadow.cpp` | Runs every game through the client-server runtime; lobby↔gameplay bridge |
| `src/interface/ui/picker_lobby_network_client.cpp` | Host / Join lobby clients (WebSocket + relay) |
| `src/interface/ui/picker.cpp` | Team selection UI — main menu loop |
| `src/interface/ui/level_editor.cpp` | Scenario editor (openscen binary) |
| `src/interface/render/graphlib.cpp` | SDL3 graphics layer — pixel buffer / draw primitives |
| `src/interface/render/view.cpp` | Viewport/camera system, split-screen rendering |
| `src/interface/render/walker_draw.cpp` | Entity draw methods (extracted from `walker.cpp`) |
| `src/resources/level_file_io.cpp` | Level file loading and saving |
| `src/resources/save_data.cpp` | Save game serialization |
| `src/interface/input/input.cpp` | Keyboard/controller event handling |
| `include/openglad/platform/game_session.h` | GameSession + SessionScope + Config definitions |
| `include/openglad/gameplay/families/family_descriptor.h` | `FamilyDescriptor` struct for data-driven classes |
| `include/openglad/gameplay/families/family_registry.h` | Family registry lookup API |
| `CMakeLists.txt` | Build entry point — options, helpers, component targets, install rules |
| `cmake/OpenGladSources.cmake` | Component source lists — where a new `.cpp` gets registered |
| `cmake/OpenGladTests.cmake` | Test binaries and CTest registrations |
| `CMakePresets.json` | Build presets for dev, CI, and web |
| `tests/integration/integration_main.cpp` | Integration test runner entry point |
| `tests/unit/unit_main.cpp` | Unit test runner entry point |

### Versioning

The build's identity is `<major>.<commit count>`. `cmake/OpenGladVersion.cmake`
holds the only hand-edited number (`OPENGLAD_VERSION_MAJOR`) and the only
implementation of "count the commits, read the hash" (`og_version_compute`),
which both the configure-time `project(VERSION …)` and the build-time
`cmake/GitHash.cmake` call. `GitHash.cmake` writes the generated
`og_git_hash.h`, and `src/core/version.cpp` is the single translation unit that
includes it; every other caller goes through `include/openglad/core/version.h`
(`og::version::string()`, `git_hash()`, `on_master()`, `identity()`, `stamp()`,
`cli_line()`).

The number is shown only by a master build (#508); elsewhere the stamp,
`-v` / `--version` and the help footer show the hash alone. `og_version_on_master`
in the same file decides: the `OPENGLAD_ON_MASTER` value the release and web
workflows pass from their event (or a packager passes) decides alone; else
git decides, and a master build is one whose commit passes
`git merge-base --is-ancestor HEAD origin/master` and whose tree has no
uncommitted changes to tracked files. That last test is `og_version_tree_dirty`,
the same one that puts the `+` on the hash, so a local build of a master commit
with uncommitted changes shows `7e7f4079+` and no number. The answer is "no"
whenever git cannot tell (no git, a repository with no commit, no
`origin/master`, a shallow clone). The stamp records the answer as
`OPENGLAD_VERSION_ON_MASTER`, and `og::version::on_master()` reads it.

This number is display-only — the main-menu stamp, `-v`, the help footer, the
release tag and the web archive alias. No save, replay, snapshot or wire format
reads it: each of those carries its own integer format version and is bumped
deliberately.
