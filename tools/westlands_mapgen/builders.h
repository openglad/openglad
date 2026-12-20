/* War of the Westlands campaign generator — shared builder API.
 *
 * Declares the level-authoring helpers (defined in main.cpp), the
 * self-check expectation row, and the per-act entry points (defined in
 * levels_act*.cpp / levels_finale.cpp). Each act file builds its missions
 * into the staging directory and returns the expectation rows the
 * self-check validates after the package is zipped and mounted.
 *
 * A mission is built as a stack of storeys, bottom (0) to top, each storey a
 * level of its own (og::mapgen::StackDraft, docs/multi-level-design.md 3.5).
 * The storey with the most crew start markers becomes the entry level and
 * keeps the mission's number; the others become its interior levels.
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

namespace westlands {

// --- Error reporting (shared error counter lives in main.cpp). -------------
void fail(const std::string& message);
void warn(const std::string& message);

// --- The mission being built. -----------------------------------------------
// The storeys of one mission and the rule bits it is written with. Every
// helper below takes the stack and the number of the storey it works on.
struct Stack
{
    // The storeys make their entities through `services`' entity services
    // (the LevelRuntimeData world of the mission's number).
    explicit Stack(const GameWorld& services) : draft(services) {}

    og::mapgen::StackDraft draft;
    // The mission's SCEN_TYPE_* bits: every level of it carries them.
    char type = 0;

    // Storey k's grid (0 = the bottom storey).
    [[nodiscard]] PixieData& grid(int storey) const { return draft.grid(storey); }
    [[nodiscard]] int storey_count() const { return draft.storey_count(); }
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
// walkable: the dirt track an army's boots leave behind).
void paint_path(PixieData& g, int tx0, int ty0, int tx1, int ty1);
// A vertically-aligned Z-stair pair: UP on storey s, DOWN on storey s+1 at
// the SAME cell (the stair leads to the level over or under it).
void stair_pair(Stack& w, int s, int tx, int ty);
// DECOR plane authoring (BASE + DECOR tile layering, .fss v11): set the
// decor id at a tile, leaving the base byte alone — the whole point is that
// the ground under a torch or boulder keeps autotiling as ground. Allocates
// the storey's plane lazily. Refuses (hard fail) decor over air / Z-stair /
// void bases: decor floating over a hole is nonsense and the passability
// composition (base AND decor) would be misleading there.
void paint_decor(Stack& w, int storey, int tx, int ty, unsigned char decor_id);
void paint_decor_rect(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                      unsigned char decor_id);
// Run the genre autotiler over every storey (grass/water/tree/wall/cobble/
// carpet shaping). The Z tiles and pavement/boulder decor are genre-inert.
void smooth_world(Stack& w);

// --- Entity placement. -------------------------------------------------------
walker* place(Stack& w, Order order, int family, int team, int storey, int tx,
              int ty);
// Per-placed-NPC scenario extras (level file v10, reserved[3..5]): disable the
// family special and/or delay the walker's entry into the world by
// `spawn_delay` sim ticks. Safe on any AI NPC, team 0 included: players deploy
// onto reserved-team START MARKERS (game.cpp), never onto placed livings, so a
// delayed team-0 ally simply arrives late. Defaults leave the level
// byte-identical to a v9-era save.
void set_npc_extras(walker* ob, bool specials_disabled, int spawn_delay);
walker* place_living(Stack& w, int family, int team, int storey, int tx,
                     int ty, int level, bool guard = false,
                     bool specials_disabled = false, int spawn_delay = 0);
walker* place_generator(Stack& w, int family, int team, int storey, int tx,
                        int ty, int level);
// A team-0 player START MARKER (Order::Special, FAMILY_RESERVED_TEAM). At
// mission start the game deploys one team character per marker, consuming
// the entry level's markers first, in object order, then each interior
// level's (og::team_start) — so place the formation's lead position first
// and let the rest of the crew fill the defensive posture. Markers beyond
// the team size are simply destroyed at load. Markers are 32x32 (2x2
// tiles) — anchors need shoulder room.
void place_start(Stack& w, int storey, int tx, int ty);
// A named team-0 hero NPC. The level-file name field serializes through a
// 12-byte buffer via snprintf, so names must fit in 11 characters
// ("Grey Wizard" and "White Rider" exactly fill it).
walker* place_hero(Stack& w, int family, int storey, int tx, int ty, int level,
                   const char* name, bool guard = false,
                   bool specials_disabled = false, int spawn_delay = 0);
// An exit that names its destination level (campaign chaining).
void place_exit(Stack& w, int storey, int tx, int ty, int destination);
// True when the tile (tx, ty) of 'storey' is covered by (or within 'margin'
// tiles of) any already-placed entity's footprint.
bool cell_near_entity(const Stack& w, int storey, int tx, int ty, int margin);
// Boulder / jagged-litter scatter over a rectangle. Runs AFTER army placement
// and keeps one tile of clearance around every entity (and never covers a
// Z-stair). Boulders are DECOR (DECOR_BOULDER_1..4 over the existing biome
// ground — snow stays snow under the rock); jagged litter stays a BASE tile
// (full-tile terrain art, blocks even projectiles — nothing to cut out), so
// keep the litter modulus high.
void scatter_boulders(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                      int modulus);
void scatter_litter(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                    int modulus);
// Ambience-decor scatter (Wave E7): NON-BLOCKING set dressing — pebbles,
// bones, shrubs — hashed over a rectangle, restricted to the ground classes
// the art reads on. Non-blocking ids leave passability untouched by
// construction (the helper hard-fails a blocking id), so routes, footing,
// fall lines and reachability are unaffected; cells that already carry decor
// (hand-placed torches, scattered rocks) keep it, and entity cells are
// skipped so nothing spawns standing in a bone pile. Runs AFTER army
// placement and AFTER the base-tile scatters (litter replaces its cells'
// bases, so dressed cells stay dressed).
using og::mapgen::ScatterGround;
void scatter_decor(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                   int modulus, unsigned char decor_id,
                   std::initializer_list<ScatterGround> grounds);

// --- Mission bootstrap / save. ------------------------------------------------
// Common bootstrap: N storeys all sized tw x th, every one filled grass
// (callers paint specials).
void init_world(Stack& w, int storeys, int tw, int th);
// Makes the stack a mission numbered `id` and writes scen{id}.fss for its
// entry level, scen{1000 + 10*id + k}.fss for its k-th interior level, and
// every level's grid and decor PNGs into the staging directory
// (og::mapgen::finish_stack). par_value / time_bonus_limit are explicit:
// every level passes its designed values (campaign-lead ratification 3).
void save_level_files(Stack& w, int id, const char* title,
                      const std::vector<std::string>& description,
                      int par_value, int time_bonus_limit);

// --- Self-check expectation row. ---------------------------------------------
struct ExpectedLevel
{
    int id;
    // The numbers of the mission's levels in the order the loaded mission
    // holds them: the entry level (the mission's own number) first.
    std::vector<int> levels;
    const char* title;
    // Team-0 start markers (the player crew's authored formation) plus the
    // placed team-0 allies (named heroes, defender generators), counted over
    // every level of the mission.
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
    // (levels traversed by falling opt out).
    bool stairs_every_boundary;
    // The exact exit-destination set (design.md level graph). Every
    // destination must also exist in the package — see the PLANNED-set
    // warn-not-fail rule in main.cpp's self-check.
    std::vector<int> exit_destinations;
};

// --- Per-act entry points. -----------------------------------------------------
// Each build_actN builds its missions through the given GameWorld-factory
// context (the level-data hooks LevelRuntimeData needs); actN_expectations
// returns the matching self-check rows.
void build_act1(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> act1_expectations();
void build_act2(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> act2_expectations();
void build_act3a(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> act3a_expectations();
void build_act3b(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> act3b_expectations();
void build_finale(const LevelDataHooks& hooks);
std::vector<ExpectedLevel> finale_expectations();

} // namespace westlands
