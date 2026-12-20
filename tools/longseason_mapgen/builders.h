/* The Long Season campaign generator — shared builder API.
 *
 * Declares the level-authoring helpers (defined in main.cpp), the
 * self-check expectation row, and the per-season entry points (defined in
 * levels_spring.cpp / levels_summer.cpp / levels_autumn.cpp /
 * levels_winter.cpp / levels_reckoning.cpp). Each season file builds its
 * levels into the staging directory and returns the expectation rows the
 * self-check validates after the package is zipped and mounted.
 *
 * A level is built storey by storey (og::mapgen::StackDraft, wrapped in this
 * tool's Draft): a lone level is a draft of one storey, and a stacked one is
 * written as a mission (docs/multi-level-design.md) — the storey with the
 * most start markers is the entry level and keeps the level's number, every
 * other storey becomes an interior level numbered 1000 + 10 * number + k.
 * The grid/paint helpers, stairs, placement and the audits are the shared
 * og::mapgen library's; the tool keeps only its own deterministic patterns
 * (pavement, path, ash) and its own scatters, whose linear cell hashes the
 * committed package was built with.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

#include <openglad/core/order.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/pixie_data.h>

#include <initializer_list>
#include <string>
#include <vector>

class GameWorld;
class walker;
struct LevelDataHooks;

namespace longseason {

// --- Error reporting (shared error counter lives in main.cpp). -------------
void fail(const std::string& message);
void warn(const std::string& message);

// --- The level under construction. --------------------------------------------
// The storeys of one level, bottom (0) to top, all of one size: each is the
// level it becomes in the written mission. (A tool type of its own, so that
// a call names this tool's builders and never the library's overloads of the
// same name.)
struct Draft
{
    // The storeys make their entities through `services`' entity services
    // and take its settings (og::mapgen::StackDraft).
    explicit Draft(const GameWorld& services) : stack(services) {}
    og::mapgen::StackDraft stack;
    // Storey k's grid.
    [[nodiscard]] PixieData& grid(int storey) const { return stack.grid(storey); }
};

// --- Grid / paint helpers. --------------------------------------------------
using og::mapgen::make_grid;
using og::mapgen::paint;
// Fill a rectangle [tx0,tx1] x [ty0,ty1] (inclusive) with a tile.
using og::mapgen::paint_rect;
// Fill every tile whose center distance from (cx, cy) lies in [r0, r1).
using og::mapgen::paint_ring;
// Deterministic pavement pattern (PAVEMENT1-3 are inert to the autotiler, so
// the variety must be painted in rather than smoothed in).
void paint_pavement(PixieData& g, int tx0, int ty0, int tx1, int ty1);
// Deterministic worn-path pattern (PATH_1-4 are likewise autotiler-inert and
// walkable: the mud track a working company's boots leave behind).
void paint_path(PixieData& g, int tx0, int ty0, int tx1, int ty1);
// Ash checker over OPEN GROUND only (the level-17 camp plain): the same
// (x * 7 + y * 13) % 2 recipe as the westlands paint_ash, but cells a plain
// ground walker cannot stand on — smoothed walls, tree eaves, water, lava,
// void — keep their tile, and so do the stairs, glass and drop blocks. One
// call ashes a whole plain around authored structures.
void paint_ash_open(PixieData& g, int tx0, int ty0, int tx1, int ty1);
// A stair pair: UP in storey s, DOWN in storey s+1 at the SAME cell (the two
// levels lie square over each other).
void stair_pair(Draft& d, int s, int tx, int ty);
// DECOR plane authoring (BASE + DECOR tile layering, .fss v11): set the
// decor id at a tile, leaving the base byte alone — the whole point is that
// the ground under a torch or boulder keeps autotiling as ground. Allocates
// the storey's plane lazily. Refuses (hard fail) decor outside the grid,
// an unknown id, and decor over air / stair / void bases: decor floating
// over a hole is nonsense and the passability composition (base AND decor)
// would be misleading there.
void paint_decor(Draft& d, int storey, int tx, int ty, unsigned char decor_id);
void paint_decor_rect(Draft& d, int storey, int tx0, int ty0, int tx1,
                      int ty1, unsigned char decor_id);
// Run the genre autotiler over every storey (grass/water/tree/wall/cobble/
// carpet shaping), bottom to top, drawing one stream. The stairs, air and
// pavement/boulder decor are genre-inert.
void smooth_world(Draft& d);

// --- Entity placement. -------------------------------------------------------
// The entity stands in its storey's level; a refusal fails the run.
walker* place(Draft& d, Order order, int family, int team, int storey, int tx,
              int ty);
// Per-placed-NPC scenario extras (level file v10, reserved[3..5]): disable the
// family special and/or delay the walker's entry into the world by
// `spawn_delay` sim ticks. Safe on any AI NPC, team 0 included: players deploy
// onto reserved-team START MARKERS (game.cpp), never onto placed livings, so a
// delayed team-0 ally simply arrives late. Defaults leave the level
// byte-identical to a v9-era save.
void set_npc_extras(walker* ob, bool specials_disabled, int spawn_delay);
walker* place_living(Draft& d, int family, int team, int storey, int tx,
                     int ty, int level, bool guard = false,
                     bool specials_disabled = false, int spawn_delay = 0);
walker* place_generator(Draft& d, int family, int team, int storey, int tx,
                        int ty, int level);
// A team-0 player START MARKER (Order::Special, FAMILY_RESERVED_TEAM). At
// level load the game deploys one team character per marker, consuming
// markers in oblist order (game.cpp) — so place the formation's lead position
// first and let the rest of the crew fill the defensive posture. Markers
// beyond the team size are simply destroyed at load. Markers are 32x32
// (2x2 tiles) — anchors need shoulder room.
void place_start(Draft& d, int storey, int tx, int ty);
// A named team-0 hero NPC. The level-file name field serializes through a
// 12-byte buffer via snprintf, so names must fit in 11 characters
// ("The Founder" exactly fills it) — an oversize name is a hard fail, not a
// silent truncation.
walker* place_hero(Draft& d, int family, int storey, int tx, int ty,
                   int level, const char* name, bool guard = false,
                   bool specials_disabled = false, int spawn_delay = 0);
// A named ENEMY (any non-0 team): The Count, Long Tom's lieutenants, The
// Founder. Same 11-character name budget as place_hero; named foes never
// interact with SAVE_ALL scoping (npc_flags bit 2 lives on team-0 NPCs only).
walker* place_named_foe(Draft& d, int family, int team, int storey, int tx,
                        int ty, int level, const char* name,
                        bool guard = false);
// An exit that names its destination level (campaign chaining).
void place_exit(Draft& d, int storey, int tx, int ty, int destination);
// True when the tile (tx, ty) of 'storey' is covered by (or within 'margin'
// tiles of) any already-placed entity's footprint.
bool cell_near_entity(const Draft& d, int storey, int tx, int ty, int margin);
// Boulder / jagged-litter scatter over a rectangle. Runs AFTER army placement
// and keeps one tile of clearance around every entity (and never covers a
// stair). Boulders are DECOR (DECOR_BOULDER_1..4 over the existing biome
// ground — snow stays snow under the rock); jagged litter stays a BASE tile
// (full-tile terrain art, blocks even projectiles — nothing to cut out), so
// keep the litter modulus high.
void scatter_boulders(Draft& d, int storey, int tx0, int ty0, int tx1,
                      int ty1, int modulus);
void scatter_litter(Draft& d, int storey, int tx0, int ty0, int tx1, int ty1,
                    int modulus);
// Ambience-decor scatter: NON-BLOCKING set dressing — pebbles, bones,
// shrubs — hashed over a rectangle, restricted to the ground classes the art
// reads on. Non-blocking ids leave passability untouched by construction
// (the helper hard-fails a blocking id), so routes, footing, fall lines and
// reachability are unaffected; cells that already carry decor (hand-placed
// torches, scattered rocks) keep it, and entity cells are skipped so nothing
// spawns standing in a bone pile. Runs AFTER army placement and AFTER the
// base-tile scatters (litter replaces its cells' bases, so dressed cells
// stay dressed).
using og::mapgen::ScatterGround;
void scatter_decor(Draft& d, int storey, int tx0, int ty0, int tx1, int ty1,
                   int modulus, unsigned char decor_id,
                   std::initializer_list<ScatterGround> grounds);

// --- Level bootstrap / save. --------------------------------------------------
// Common bootstrap: N storeys all sized tw x th, filled grass (callers paint
// specials).
void init_world(Draft& d, int storeys, int tw, int th);
// Writes the level into the staging directory: a draft of one storey as the
// lone scen{id}.fss with its grid (and decor plane), a draft of several as a
// mission (og::mapgen::finish_stack). par_value / time_bonus_limit are
// explicit: every level passes its designed values; `type` is the level's
// SCEN_TYPE_* rule bits. SAVE_ALL protectee flagging is centralized here (see
// main.cpp's save_all_protectee_name table): on a SCEN_TYPE_SAVE_ALL level
// the designed protectee — and ONLY that walker — gets npc_flags bit 2.
void save_level_files(Draft& d, int id, const char* title,
                      const std::vector<std::string>& description,
                      int par_value, int time_bonus_limit, int type = 0);

// --- Self-check expectation row. ---------------------------------------------
struct ExpectedLevel
{
    int id;
    // The levels of the mission, the entry level (id) first, in the order
    // the mission holds them; a lone level is just {id}.
    std::vector<int> levels;
    const char* title;
    // Team-0 start markers (the player crew's authored formation) plus the
    // placed team-0 allies (named heroes, defender generators), over every
    // level of the mission.
    int start_markers;
    int team0_livings;
    int team0_generators;
    int team1_livings;
    int team1_generators;
    int team2_livings;
    int team2_generators;
    // Per-NPC v10 extras that must round-trip through the package.
    int delayed_spawns;
    int specials_disabled;
    // When set, every stack link must have >= 1 aligned UP/DOWN stair pair
    // (missions traversed by falling opt out).
    bool stairs_every_boundary;
    // The exact exit-destination set (campaign_meta exit graph), over every
    // level of the mission. Every destination must also exist in the
    // package — see the PLANNED-set warn-not-fail rule in main.cpp's
    // self-check.
    std::vector<int> exit_destinations;
};

// --- Per-season entry points. --------------------------------------------------
// Each build_<season> builds its levels through the given GameWorld-factory
// context (the level-data hooks LevelRuntimeData needs); <season>_expectations
// returns the matching self-check rows.
void build_spring(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> spring_expectations();
void build_summer(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> summer_expectations();
void build_autumn(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> autumn_expectations();
void build_winter(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> winter_expectations();
void build_reckoning(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> reckoning_expectations();

} // namespace longseason
