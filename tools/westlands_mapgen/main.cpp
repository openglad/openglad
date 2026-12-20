/* War of the Westlands campaign generator.
 *
 * Produces campaigns/westlands/ (the source tree the build
 * composes into builtin/westlands.glad): a 26-level story campaign
 * (docs at scratch design + docs/z-axis-design.md) built act by act — the
 * flight east, the dark road, the war in the west, the burden's road, and
 * the convergence at the Mountain of Fire. In every battle the player's
 * crew IS the defense: team-0 start markers arranged in a tactical
 * formation deploy the whole team, a few placed team-0 allies (named
 * heroes, defender generators) fight alongside, and the enemy host is
 * team 2. SDL-free; reuses the headless platform glue, mirrors
 * tools/concept_mapgen (where the six epic war stories now numbered
 * 6, 7, 8, 14, 15 and 17 were first authored). Builds every mission as a
 * stack of levels (an entry level and its interior levels, joined by
 * stairs; docs/multi-level-design.md), zips a campaign package, mounts it,
 * and self-checks every registered mission by reloading it — including
 * exit-destination validation against the registered id set.
 *
 * Usage: westlands_mapgen [output.glad]
 *        (default: campaigns/westlands)
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include "../campaign_export.h"
#include "builders.h"

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/irandom.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/terrain_types.h>
#include <openglad/core/util.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/session_state.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/mapgen/stack_files.h>
#include <openglad/resources/save_data.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

bool write_pixie_png(const char* filepath, const PixieData& data);
void io_init(int argc, char* argv[]);
void io_exit();
std::string get_user_path();

// --- Headless process globals (same shape as the dedicated server binary). ---
namespace og::runtime {
static SessionState s_mapgen_session{};
thread_local SessionState* current_session = &s_mapgen_session;
std::atomic<SessionState*> primary_session{&s_mapgen_session};
std::atomic<GameplayContext*> primary_game{&s_mapgen_session.game_};
} // namespace og::runtime

void popup_dialog(const char* title, const char* message)
{
    std::fprintf(stderr, "[%s] %s\n", title, message);
}

std::uint32_t random(std::uint32_t x)
{
    static std::uint32_t state = 20260628u;
    if (x == 0)
        return 0;
    state = state * 1103515245u + 12345u;
    return (state >> 16) % x;
}

namespace westlands {

namespace {
int g_errors = 0;
} // namespace

void fail(const std::string& message)
{
    std::fprintf(stderr, "westlands_mapgen: ERROR: %s\n", message.c_str());
    ++g_errors;
}

void warn(const std::string& message)
{
    std::fprintf(stderr, "westlands_mapgen: WARNING: %s\n", message.c_str());
}

void paint_pavement(PixieData& g, int tx0, int ty0, int tx1, int ty1)
{
    static constexpr unsigned char variants[3] = {PIX_PAVEMENT1, PIX_PAVEMENT2,
                                                  PIX_PAVEMENT3};
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
            paint(g, x, y, variants[(x * 7 + y * 13) % 3]);
}

void paint_path(PixieData& g, int tx0, int ty0, int tx1, int ty1)
{
    static constexpr unsigned char variants[4] = {PIX_PATH_1, PIX_PATH_2,
                                                  PIX_PATH_3, PIX_PATH_4};
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
            paint(g, x, y, variants[(x * 5 + y * 3) % 4]);
}

void stair_pair(Stack& w, int s, int tx, int ty)
{
    og::mapgen::stair_pair(w.draft, s, tx, ty);
}

void paint_decor(Stack& w, int storey, int tx, int ty, unsigned char decor_id)
{
    if (!og::mapgen::paint_decor(w.draft, storey, tx, ty, decor_id))
        fail(std::format("paint_decor: decor {} refused at ({}, {}) storey {}: "
                         "outside the grid, an id out of range, or over an "
                         "air/stair/void base",
                         decor_id, tx, ty, storey));
}

void paint_decor_rect(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                      unsigned char decor_id)
{
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
            paint_decor(w, storey, x, y, decor_id);
}

void smooth_world(Stack& w)
{
    og::mapgen::smooth_world(w.draft);
}

walker* place(Stack& w, Order order, int family, int team, int storey, int tx,
              int ty)
{
    walker* ob = og::mapgen::place(w.draft, order, family, team, storey, tx, ty);
    if (ob == nullptr)
        fail(std::format("could not place order {} family {}",
                         static_cast<int>(order), family));
    return ob;
}

void set_npc_extras(walker* ob, bool specials_disabled, int spawn_delay)
{
    if (ob == nullptr)
        return;
    ob->set_specials_disabled(specials_disabled);
    ob->set_spawn_delay(static_cast<std::uint16_t>(spawn_delay));
}

walker* place_living(Stack& w, int family, int team, int storey, int tx,
                     int ty, int level, bool guard, bool specials_disabled,
                     int spawn_delay)
{
    // Guard wake policy (npc_flags bit 1): enemy guards are ambush posts —
    // they hold until a foe walks into genuine sight (range + clear ray,
    // walker::act_guard) and then hunt. Allied guards (teams 0/1) are the
    // opposite kind of post: Bearer escorts, door-wards, redoubt garrisons —
    // waking would march them off the very chokepoint they exist to hold, so
    // they keep the classic stationary-sentry policy. Audited
    // placement-by-placement (2026-07-11): every allied guard in this
    // campaign is a posted NPC/garrison, every enemy guard an ambusher. A
    // future exception can override on the returned walker; self_check_level
    // enforces the allied rule on the reloaded package either way.
    const bool hold_post = guard && team <= 1;
    walker* ob = og::mapgen::place_living(w.draft, family, team, storey, tx, ty,
                                          level, guard, hold_post,
                                          specials_disabled, spawn_delay);
    if (ob == nullptr)
        fail(std::format("could not place living family {}", family));
    return ob;
}

walker* place_generator(Stack& w, int family, int team, int storey, int tx,
                        int ty, int level)
{
    walker* ob = place(w, Order::Generator, family, team, storey, tx, ty);
    if (ob != nullptr)
        ob->stats()->set_level(level);
    return ob;
}

void place_start(Stack& w, int storey, int tx, int ty)
{
    place(w, Order::Special, FAMILY_RESERVED_TEAM, 0, storey, tx, ty);
}

walker* place_hero(Stack& w, int family, int storey, int tx, int ty, int level,
                   const char* name, bool guard, bool specials_disabled,
                   int spawn_delay)
{
    walker* ob = place_living(w, family, 0, storey, tx, ty, level, guard,
                              specials_disabled, spawn_delay);
    if (ob != nullptr)
        ob->stats()->name = name;
    return ob;
}

void place_exit(Stack& w, int storey, int tx, int ty, int destination)
{
    walker* e = place(w, Order::Treasure, FAMILY_EXIT, 0, storey, tx, ty);
    if (e != nullptr)
        e->stats()->set_level(destination);
}

bool cell_near_entity(const Stack& w, int storey, int tx, int ty, int margin)
{
    return og::mapgen::cell_near_entity(w.draft, storey, tx, ty, margin);
}

namespace {

// Scatter a 4-variant BASE tile set over a rectangle (jagged litter — a
// full-tile terrain, not decor). Runs AFTER army placement and keeps one
// tile of clearance around every entity (and never covers a Z-stair) so no
// one spawns wedged in the scenery. A full-tile base replaces the whole
// cell, decor included — legacy overwrite semantics: when litter lands on
// a cell an earlier scatter gave a boulder, the boulder goes away exactly
// as it did when both were base tiles.
//
// The Westlands scatters keep their own linear cell hashes rather than the
// seeded og::mapgen scatters: every shipped level's bytes were laid down by
// these, and the shared ones would move every boulder, bone and shrub of
// all 26 missions.
void scatter_base_tiles(Stack& w, int storey, int tx0, int ty0, int tx1,
                        int ty1, int modulus,
                        const unsigned char (&variants)[4])
{
    PixieData& g = w.grid(storey);
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
        {
            if ((x * 7 + y * 11) % modulus != 0)
                continue;
            if (x < 0 || y < 0 || x >= g.w || y >= g.h)
                continue;
            const unsigned char t = g.data[static_cast<std::size_t>(x + y * g.w)];
            if (t == PIX_ZSTAIR_UP || t == PIX_ZSTAIR_DOWN || t == PIX_VOID1)
                continue;
            if (og::mapgen::cell_is_fall_landing(w.draft, storey, x, y))
                continue; // never mine a fall landing (Wave E5)
            if (cell_near_entity(w, storey, x, y, 1))
                continue;
            paint(g, x, y, variants[(x + y) % 4]);
            PixieData& dec = w.draft.storey(storey).decor;
            if (dec.valid() && x < dec.w && y < dec.h)
                dec.data[static_cast<std::size_t>(x + y * dec.w)] = DECOR_NONE;
        }
}

} // namespace

void scatter_boulders(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                      int modulus)
{
    // Same cell hash and variant pick as the legacy base-tile scatter, but
    // the rock is now DECOR over the existing biome ground (snow stays snow
    // under it). An AIR cell keeps the legacy base-tile boulder instead: a
    // decor rock cannot plug a fall-through hole the way a base tile could
    // (paint_decor hard-fails over air by design), and the shipped levels
    // rely on the scatter sealing the odd hole of an upper storey. Bases that
    // block weapons or flyers (walls, mid-canopy trees) are skipped outright:
    // the legacy scatter ERODED such cells into weapon-permeable rock,
    // silently breaching authored walls — the composition invariant (a
    // BlocksGround decor must reproduce the combined tile's "weapons and
    // flyers pass" semantics exactly, pinned by
    // tests/unit/test_migrated_campaigns.cpp) keeps the structures intact
    // instead.
    static constexpr unsigned char decor_boulders[4] = {
        DECOR_BOULDER_1, DECOR_BOULDER_2, DECOR_BOULDER_3, DECOR_BOULDER_4};
    static constexpr unsigned char base_boulders[4] = {
        PIX_BOULDER_1, PIX_BOULDER_2, PIX_BOULDER_3, PIX_BOULDER_4};
    auto blocks_weapons_or_flyers = [](unsigned char t) {
        switch (t)
        {
            case PIX_H_WALL1:
            case PIX_WALL2:
            case PIX_WALL3:
            case PIX_WALL4:
            case PIX_WALL5:
            case PIX_WALL_LL:
            case PIX_WALLTOP_H:
            case PIX_WALL_ARROW_GRASS:
            case PIX_WALL_ARROW_FLOOR:
            case PIX_WALL_ARROW_GRASS_DARK:
            case PIX_TREE_M1:
            case PIX_TREE_ML:
            case PIX_TREE_MR:
            case PIX_TREE_MT:
            case PIX_TREE_T1:
                return true;
            default:
                return false;
        }
    };
    PixieData& g = w.grid(storey);
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
        {
            if ((x * 7 + y * 11) % modulus != 0)
                continue;
            if (x < 0 || y < 0 || x >= g.w || y >= g.h)
                continue;
            const unsigned char t = g.data[static_cast<std::size_t>(x + y * g.w)];
            if (t == PIX_ZSTAIR_UP || t == PIX_ZSTAIR_DOWN || t == PIX_VOID1)
                continue;
            if (blocks_weapons_or_flyers(t))
                continue;
            if (og::mapgen::cell_is_fall_landing(w.draft, storey, x, y))
                continue; // never mine a fall landing (Wave E5) — and never
                          // PLUG an air hole into one (a base-boulder plug
                          // under a fall entry would be a blocked landing)
            if (cell_near_entity(w, storey, x, y, 1))
                continue;
            if (t == PIX_AIR)
                paint(g, x, y, base_boulders[(x + y) % 4]);
            else
                paint_decor(w, storey, x, y, decor_boulders[(x + y) % 4]);
        }
}

void scatter_litter(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                    int modulus)
{
    static constexpr unsigned char litter[4] = {
        PIX_JAGGED_GROUND_1, PIX_JAGGED_GROUND_2, PIX_JAGGED_GROUND_3,
        PIX_JAGGED_GROUND_4};
    scatter_base_tiles(w, storey, tx0, ty0, tx1, ty1, modulus, litter);
}

namespace {

// The exact base tiles each ScatterGround class dresses. Interior tiles
// only: the smoothed edge/corner variants (shorelines, tree eaves, dirt
// aprons) are deliberately excluded so the dressing hugs the middle of a
// zone instead of crowding its seams.
bool scatter_ground_matches(unsigned char t, ScatterGround g)
{
    switch (g)
    {
        case ScatterGround::Grass:
            return t == PIX_GRASS1 || t == PIX_GRASS2 || t == PIX_GRASS3 ||
                   t == PIX_GRASS4;
        case ScatterGround::LightGrass:
            return t == PIX_GRASS_LIGHT_1;
        case ScatterGround::DarkGrass:
            return t == PIX_GRASS_DARK_1 || t == PIX_GRASS_DARK_2 ||
                   t == PIX_GRASS_DARK_3 || t == PIX_GRASS_DARK_4;
        case ScatterGround::Dirt:
            return t == PIX_DIRT_1;
        case ScatterGround::DarkDirt:
            return t == PIX_DIRT_DARK_1;
        case ScatterGround::Snow:
            return t == PIX_SNOW1 || t == PIX_SNOW2;
        case ScatterGround::Marsh:
            return t == PIX_MARSH1 || t == PIX_MARSH2;
        case ScatterGround::Ash:
            return t == PIX_ASH1 || t == PIX_ASH2;
        case ScatterGround::Path:
            return t == PIX_PATH_1 || t == PIX_PATH_2 || t == PIX_PATH_3 ||
                   t == PIX_PATH_4;
        case ScatterGround::Pavement:
            return t == PIX_PAVEMENT1 || t == PIX_PAVEMENT2 ||
                   t == PIX_PAVEMENT3;
        case ScatterGround::Cobble:
            return t == PIX_COBBLE_1 || t == PIX_COBBLE_2 ||
                   t == PIX_COBBLE_3 || t == PIX_COBBLE_4;
    }
    return false;
}

} // namespace

void scatter_decor(Stack& w, int storey, int tx0, int ty0, int tx1, int ty1,
                   int modulus, unsigned char decor_id,
                   std::initializer_list<ScatterGround> grounds)
{
    // Ambience only: a blocking id here could mine a route or a fall
    // landing the audits would then have to re-prove — refuse it outright.
    if (decor_id >= DECOR_MAX ||
        kDecorRegistry[decor_id].pass != DecorPassability::None)
    {
        fail(std::format("scatter_decor: id {} is not non-blocking ambience "
                         "decor", decor_id));
        return;
    }
    const PixieData& g = w.grid(storey);
    for (int y = ty0; y <= ty1; ++y)
        for (int x = tx0; x <= tx1; ++x)
        {
            // A different cell hash than the boulder/litter scatters so the
            // dressings interleave instead of stacking on the same cells.
            if ((x * 5 + y * 7) % modulus != 0)
                continue;
            if (x < 0 || y < 0 || x >= g.w || y >= g.h)
                continue;
            const unsigned char t = g.data[static_cast<std::size_t>(x + y * g.w)];
            bool allowed = false;
            for (const ScatterGround ground : grounds)
                if (scatter_ground_matches(t, ground))
                {
                    allowed = true;
                    break;
                }
            if (!allowed)
                continue;
            const PixieData& dec = w.draft.storey(storey).decor;
            if (dec.valid() && x < dec.w && y < dec.h &&
                dec.data[static_cast<std::size_t>(x + y * dec.w)] != DECOR_NONE)
                continue; // hand-placed decor keeps its cell
            if (cell_near_entity(w, storey, x, y, 0))
                continue; // no one spawns standing in the set dressing
            paint_decor(w, storey, x, y, decor_id);
        }
}

void save_level_files(Stack& w, int id, const char* title,
                      const std::vector<std::string>& description,
                      int par_value, int time_bonus_limit)
{
    // SAVE_ALL scoping (Wave F2): on every SAVE_ALL mission the Bearer — and
    // ONLY him — carries npc_flags bit 2 ("protected"). With any flagged
    // NPC placed, the engine watches ONLY flagged walkers, so the other
    // named allies (Ranger-King, The Lady, White Rider) and any archmage
    // summons are no longer mission-fail conditions. Centralized here so a
    // level builder cannot forget the flag or hand it to anyone else; the
    // whole stack is searched, since the Bearer may shelter on any storey.
    if ((w.type & SCEN_TYPE_SAVE_ALL) != 0)
    {
        int flagged = 0;
        for (int k = 0; k < w.storey_count(); ++k)
            for (auto& uptr : w.draft.storey(k).oblist)
            {
                walker* ob = uptr.get();
                if (ob == nullptr || ob->query_order() != Order::Living)
                    continue;
                if (ob->stats()->name == "The Bearer")
                {
                    ob->set_save_all_protected(true);
                    ++flagged;
                }
            }
        if (flagged != 1)
            fail(std::format("scen{}: a SAVE_ALL mission must carry exactly one "
                             "'The Bearer' to protect, found {}", id, flagged));
    }

    og::mapgen::StackHeader header;
    header.title = title;
    header.description = description;
    header.type = w.type;
    header.par_value = static_cast<short>(par_value);
    header.time_bonus_limit = static_cast<short>(time_bonus_limit);
    const int storeys = w.storey_count();
    std::string error;
    // Written marked generated (provenance: these levels are tool output).
    if (og::mapgen::finish_stack(w.draft, id, header, &error) == nullptr)
    {
        fail(std::format("scen{}: {}", id, error));
        return;
    }
    std::printf("westlands_mapgen: built %d '%s' (%d level%s)\n", id, title,
                storeys, storeys == 1 ? "" : "s");
}

void init_world(Stack& w, int storeys, int tw, int th)
{
    og::mapgen::init_world(w.draft, storeys, tw, th);
}

namespace {

void write_campaign_yaml(const std::string& path)
{
    std::ofstream out(path);
    out << "format_version:  1\n"
        << "title:           War of the Westlands\n"
        << "version:         1\n"
        << "first_level:     1\n"
        << "suggested_power: 0\n"
        << "authors:         OpenGlad\n"
        << "contributors:    \n"
        << "\n"
        << "description:     |\n"
        << "    The Westlands burn. A small\n"
        << "    burden must cross a great war:\n"
        << "    the flight through the forest,\n"
        << "    the dark road under the mountain,\n"
        << "    sieges of wall and gate and city,\n"
        << "    marsh and spider-pass and ash —\n"
        << "    until two roads meet again at\n"
        << "    the Mountain of Fire, and all\n"
        << "    is weighed in the crack of the\n"
        << "    world.\n";
    if (!out)
        fail(std::format("cannot write {}", path));
}

// A 32x32 icon: the White Tree — a bare white tree with three tiers of
// upswept branches on a pure black field. Painted in the engine palette's
// grey ramp (16..31 runs dark -> bright; 31 is the brightest white). No
// cycled palette bands anywhere: the sigil must not shimmer.
void write_icon(const std::string& path)
{
    constexpr int kSize = 32;
    PixieData icon = make_grid(kSize, kSize, 0); // the black field
    auto put = [&](int x, int y, unsigned char c) { paint(icon, x, y, c); };
    for (int x = 11; x <= 20; ++x)              // the root mound
        for (int y = 28; y <= 29; ++y)
            put(x, y, 24);
    for (int y = 10; y <= 27; ++y)              // the trunk, two shaded columns
    {
        put(15, y, 28);
        put(16, y, 31);
    }
    for (int i = 0; i <= 6; ++i)                // lower branch pair
    {
        put(14 - i, 21 - i, 30);
        put(17 + i, 21 - i, 30);
    }
    for (int i = 0; i <= 5; ++i)                // middle branch pair
    {
        put(14 - i, 17 - i, 30);
        put(17 + i, 17 - i, 30);
    }
    for (int i = 0; i <= 4; ++i)                // upper branch pair
    {
        put(14 - i, 13 - i, 30);
        put(17 + i, 13 - i, 30);
    }
    static constexpr int tips[6][2] = {{8, 15}, {23, 15}, {9, 12},
                                       {22, 12}, {10, 9}, {21, 9}};
    for (const auto& t : tips)                  // brightest buds at the tips
        put(t[0], t[1], 31);
    put(15, 7, 31);                             // the crown
    put(16, 7, 31);
    put(14, 8, 31);
    put(17, 8, 31);
    put(15, 6, 26);                             // a faint taper above it
    put(16, 6, 26);
    put(13, 27, 26);                            // root flare
    put(18, 27, 26);
    if (!write_pixie_png(path.c_str(), icon))
        fail(std::format("cannot write {}", path));
}

// The full designed level graph: ids 1-26, contiguous except 18 (act gap).
// Every level is now registered, so exit-destination validation is a hard
// failure: any exit naming a level absent from the package fails the build.
constexpr bool kRequireAllDestinationsBuilt = true;

bool is_planned_level(int id)
{
    return (id >= 1 && id <= 17) || (id >= 19 && id <= 26);
}

std::string join_ids(const std::vector<int>& ids)
{
    std::string out;
    for (const int id : ids)
    {
        if (!out.empty())
            out += ", ";
        out += std::to_string(id);
    }
    return out;
}

// SCENARIO INFORMATION dialog budget (33 glyphs per briefing line).
constexpr std::size_t kBriefingLineBudget = 33;

void self_check_level(const ExpectedLevel& ex, const std::set<int>& registered)
{
    LevelRuntimeData level(ex.id, true, &headless_level_data_hooks());
    if (!level.load())
    {
        fail(std::format("self-check: scen{} failed to load", ex.id));
        return;
    }
    GameWorld& world = level.world();
    std::vector<int> levels;
    for (int i = 0; i < og::mission::level_count(world); ++i)
        levels.push_back(og::mission::level_at(world, i)->id);
    if (levels != ex.levels)
        fail(std::format("self-check scen{}: the mission holds levels [{}], "
                         "expected [{}]", ex.id, join_ids(levels),
                         join_ids(ex.levels)));
    if (world.title != ex.title)
        fail(std::format("self-check scen{}: title '{}' != '{}'", ex.id,
                         world.title, ex.title));

    for (int i = 0; i < og::mission::level_count(world); ++i)
    {
        GameWorld& lv = *og::mission::level_at(world, i);
        // Every level's grid must have loaded (its PNG round-tripped).
        if (!lv.grid.valid())
        {
            fail(std::format("self-check scen{}: level {} grid invalid", ex.id,
                             lv.id));
            continue;
        }
        // Decor plane audit (BASE + DECOR layering, .fss v11): a plane that
        // round-tripped must match its level's grid dims, carry only known
        // decor ids, and never sit over air / Z-stair / void bases.
        const PixieData& dec = lv.decor;
        if (!dec.valid())
            continue;
        const PixieData& g = lv.grid;
        if (dec.w != g.w || dec.h != g.h)
        {
            fail(std::format("self-check scen{}: level {} decor plane dims "
                             "mismatch", ex.id, lv.id));
            continue;
        }
        for (int ty = 0; ty < dec.h; ++ty)
            for (int tx = 0; tx < dec.w; ++tx)
            {
                const unsigned char d = dec.data[static_cast<std::size_t>(tx + ty * dec.w)];
                if (d >= DECOR_MAX)
                    fail(std::format("self-check scen{}: level {} cell "
                                     "({}, {}) decor id {} out of range",
                                     ex.id, lv.id, tx, ty, d));
                const unsigned char base = g.data[static_cast<std::size_t>(tx + ty * g.w)];
                if (d != DECOR_NONE &&
                    (base == PIX_AIR || base == PIX_ZSTAIR_UP ||
                     base == PIX_ZSTAIR_DOWN || base == PIX_VOID1))
                {
                    fail(std::format("self-check scen{}: level {} cell "
                                     "({}, {}) decor {} over air/stair/void",
                                     ex.id, lv.id, tx, ty, d));
                }
            }
    }

    for (const std::string& line : level.description)
        if (line.size() > kBriefingLineBudget)
            fail(std::format("self-check scen{}: briefing line '{}' overflows "
                             "the {}-char budget", ex.id, line,
                             kBriefingLineBudget));

    // Army audit: exact per-team living/generator/marker counts over every
    // level of the mission, the v10 per-NPC extras round-trip, and the
    // seeded armies must leave headroom under the engine's living cap.
    int livings[MAX_TEAM + 1] = {};
    int generators[MAX_TEAM + 1] = {};
    int total_livings = 0;
    int starts = 0;
    int delayed = 0;
    int no_specials = 0;
    int protected_walkers = 0;
    bool protected_is_the_bearer = true;
    og::mission::for_each_object(world, [&](walker& obr) {
        walker* ob = &obr;
        if (ob->spawn_delay() > 0)
            ++delayed;
        if (ob->specials_disabled())
            ++no_specials;
        // Guard wake-policy audit: an allied (team 0/1) guard exists to hold
        // a post — Bearer escorts, door-wards, garrison lines. If the
        // hold-post bit failed to round-trip, the wake rule would march the
        // whole garrison off its chokepoint at first sight of the enemy.
        // Enemy guards are deliberately left waking (ambush posts); an
        // authored enemy statue is legal but must be set explicitly.
        if (ob->query_order() == Order::Living &&
            ob->act_type() == ACT_GUARD && ob->team_num() <= 1 &&
            !ob->guard_hold_post())
            fail(std::format("self-check scen{}: allied guard (family {}, "
                             "team {}) at ({}, {}) is missing hold-post",
                             ex.id, static_cast<int>(ob->family()),
                             static_cast<int>(ob->team_num()),
                             ob->xpos() / GRID_SIZE, ob->ypos() / GRID_SIZE));
        if (ob->save_all_protected())
        {
            ++protected_walkers;
            if (ob->query_order() != Order::Living ||
                ob->stats()->name != "The Bearer")
                protected_is_the_bearer = false;
        }
        const int team = ob->team_num();
        if (team < 0 || team > MAX_TEAM)
            return;
        if (ob->query_order() == Order::Living)
        {
            ++livings[team];
            ++total_livings;
        }
        else if (ob->query_order() == Order::Generator)
            ++generators[team];
        else if (ob->query_order() == Order::Special &&
                 ob->family() == FAMILY_RESERVED_TEAM && team == 0)
            ++starts;
    });
    if (starts != ex.start_markers)
        fail(std::format("self-check scen{}: {} start markers, expected {}",
                         ex.id, starts, ex.start_markers));
    if (livings[0] != ex.team0_livings || generators[0] != ex.team0_generators)
        fail(std::format("self-check scen{}: team 0 has {} livings / {} "
                         "generators, expected {} / {}", ex.id, livings[0],
                         generators[0], ex.team0_livings, ex.team0_generators));
    if (livings[1] != ex.team1_livings || generators[1] != ex.team1_generators)
        fail(std::format("self-check scen{}: team 1 has {} livings / {} "
                         "generators, expected {} / {}", ex.id, livings[1],
                         generators[1], ex.team1_livings, ex.team1_generators));
    if (livings[2] != ex.team2_livings || generators[2] != ex.team2_generators)
        fail(std::format("self-check scen{}: team 2 has {} livings / {} "
                         "generators, expected {} / {}", ex.id, livings[2],
                         generators[2], ex.team2_livings, ex.team2_generators));
    if (delayed != ex.delayed_spawns || no_specials != ex.specials_disabled)
        fail(std::format("self-check scen{}: {} delayed spawns / {} "
                         "specials-disabled NPCs, expected {} / {}", ex.id,
                         delayed, no_specials, ex.delayed_spawns,
                         ex.specials_disabled));
    if (total_livings > MAXOBS)
        fail(std::format("self-check scen{}: {} seeded livings exceed the "
                         "MAXOBS={} living cap", ex.id, total_livings, MAXOBS));

    // SAVE_ALL scoping audit (Wave F2): npc_flags bit 2 must round-trip
    // through the package on exactly the Bearer — one protected Living named
    // "The Bearer" in every SAVE_ALL mission, zero protected walkers anywhere
    // else. (The engine narrows the SAVE_ALL watch to flagged walkers the
    // moment any is present, so a stray flag would silently rewrite a
    // mission's loss condition.)
    const int expected_protected =
        ((world.type & SCEN_TYPE_SAVE_ALL) != 0) ? 1 : 0;
    if (protected_walkers != expected_protected || !protected_is_the_bearer)
        fail(std::format("self-check scen{}: {} protected walkers (bearer-only "
                         "{}), expected {} on a {} mission", ex.id,
                         protected_walkers, protected_is_the_bearer,
                         expected_protected,
                         expected_protected == 1 ? "SAVE_ALL" : "non-SAVE_ALL"));

    // Exit audit: the authored destination set, over every level of the
    // mission, must match the design graph exactly, and every destination
    // must exist in the package (warn-only for planned-but-not-yet-built
    // levels until the final integrate phase).
    std::vector<int> destinations;
    for (int i = 0; i < og::mission::level_count(world); ++i)
        for (const auto& uptr : og::mission::level_at(world, i)->fxlist)
        {
            walker* ob = uptr.get();
            if (ob != nullptr && ob->query_order() == Order::Treasure &&
                ob->family() == FAMILY_EXIT)
            {
                destinations.push_back(static_cast<int>(ob->stats()->level()));
            }
        }
    std::vector<int> expected_dests = ex.exit_destinations;
    std::sort(destinations.begin(), destinations.end());
    std::sort(expected_dests.begin(), expected_dests.end());
    if (destinations != expected_dests)
        fail(std::format("self-check scen{}: exit destinations [{}] != "
                         "expected [{}]", ex.id, join_ids(destinations),
                         join_ids(expected_dests)));
    for (const int dest : destinations)
    {
        if (registered.count(dest) != 0)
            continue;
        if (!kRequireAllDestinationsBuilt && is_planned_level(dest))
        {
            warn(std::format("scen{}: exit destination {} is planned but not "
                             "yet built", ex.id, dest));
        }
        else
        {
            fail(std::format("self-check scen{}: exit destination {} does not "
                             "exist in the package", ex.id, dest));
        }
    }

    // The level audits of og::mapgen, over the whole mission:
    //   - stairs: each stack link has at least one aligned UP/DOWN pair, and
    //     no IMMOBILE blocker (an ACT_GUARD post, a generator, or
    //     ground-blocking decor) holds a stair cell or one of its
    //     4-neighborhood arrival cells on either level of the pair (B2
    //     tooling rule, docs/z-axis-design.md: the engine's blocked-arrival
    //     nudge rescues a blocked stair at runtime, but no shipped level may
    //     RELY on it);
    //   - fall lines (Wave E5): any AIR cell a ground walker can step into
    //     lands its faller on standable ground (base AND decor) and drops at
    //     most 4 stories (the fall-damage cap knee); falling past the bottom
    //     level is a pit death, a designed mechanic, and stays legal;
    //   - footing: every authored entity stands on ground its own footprint
    //     can occupy, and no ground troop spawns over air or blocking decor;
    //   - reachability (Wave E3): every non-flying living, every generator
    //     and every exit is A*-reachable from the crew's lead start marker
    //     by a ground probe, up and down the stairs — the kill-all levels
    //     demand it, and the CAN_EXIT levels promise the player no foe is
    //     sealed away.
    std::vector<std::string> errors =
        og::mapgen::audit_stairs(world, ex.stairs_every_boundary);
    for (std::string& e : og::mapgen::audit_fall_lines(world))
        errors.push_back(std::move(e));
    for (std::string& e : og::mapgen::audit_footing(world))
        errors.push_back(std::move(e));
    for (std::string& e : og::mapgen::audit_reachability(world))
        errors.push_back(std::move(e));
    for (const std::string& e : errors)
        fail(std::format("self-check scen{}: {}", ex.id, e));
}

// --- The Company Fire pack (campaigns/westlands/packs/westlands.fire). ------
// The embedded pack must actually register and dispatch, not merely ride
// along in the zip (the concept.showcase self-check discipline). With the
// produced package mounted: the pack script registry must carry the fire
// pack; the Base Camp composition must come back well-formed and inside the
// camp's content budgets at every state the road can reach; the camp's docket
// must mirror the authored exit graph in BOTH directions; both zone submenus
// must answer; and one ticked load of scen15 with watch_paid injected must
// land the +3 allied census the decision promises — all with zero recorded
// script errors. This catches Lua syntax slips, hook-name typos, budget
// overflows, graph drift and dispatch wiring at generation time, against the
// package players actually get.
constexpr const char* kFirePackId = "westlands.fire";
constexpr std::size_t kMissionLabelBudget = 24;
constexpr std::size_t kMissionNoteBudget = 20;
constexpr std::size_t kMissionLineBudget = 38;
constexpr std::size_t kCampTextLines = 3;

void check_fire_row_budgets(const og::script::hooks::CampaignPageEntry& entry,
                            const std::string& where)
{
    if (entry.label.empty())
        fail(std::format("self-check fire [{}]: row '{}' has no label", where,
                         entry.id));
    if (entry.label.size() > kMissionLabelBudget)
        fail(std::format("self-check fire [{}]: label '{}' overflows "
                         "the {}-char budget", where, entry.label,
                         kMissionLabelBudget));
    if (entry.note.size() > kMissionNoteBudget)
        fail(std::format("self-check fire [{}]: note '{}' overflows the "
                         "{}-char budget", where, entry.note,
                         kMissionNoteBudget));
}

void check_fire_page_budgets(const og::script::hooks::CampaignPage& page,
                             const std::string& where)
{
    namespace hooks = og::script::hooks;
    if (page.lines.size() >
        static_cast<std::size_t>(hooks::kCampaignPageMaxLines))
        fail(std::format("self-check fire [{}]: {} lines exceed the {}-line "
                         "page budget", where, page.lines.size(),
                         hooks::kCampaignPageMaxLines));
    for (const std::string& line : page.lines)
        if (line.size() > kMissionLineBudget)
            fail(std::format("self-check fire [{}]: line '{}' overflows the "
                             "{}-char budget", where, line,
                             kMissionLineBudget));
    for (const hooks::CampaignPageEntry& entry : page.entries)
        check_fire_row_budgets(entry, where);
}

// The Base Camp draws a docket row into 264 pixels at six pixels a glyph:
// 42 glyphs for the row's own words AND the marker the ENGINE writes beside
// them — "  [CURRENT]" under the company's feet, "  >" on a door, the price
// on an offer. A row that overruns loses its last syllable mid-word on the
// panel while the terminals, which have room, print it whole, so the camp's
// words are budgeted here against the marker they will have to sit next to.
constexpr std::size_t kCampRowFaceBudget = 42;

std::string fire_row_face_tail(const og::script::hooks::CampaignPageEntry& e,
                               int cursor)
{
    namespace hooks = og::script::hooks;
    switch (e.kind)
    {
        case hooks::CampaignPageEntry::Kind::Level:
            // [CLEARED] is the same width as [CURRENT], and a road the camp
            // offers is one the map carries, so [CLOSED] is never the wider
            // case here.
            return e.level == cursor ? "  [CURRENT]" : "";
        case hooks::CampaignPageEntry::Kind::Page:
            return "  >";
        case hooks::CampaignPageEntry::Kind::Action:
            if (e.done)
                return "  [DONE]";
            return e.cost > 0 ? std::format("  {}g", e.cost) : "";
    }
    return "";
}

void check_fire_row_face(const og::script::hooks::CampaignPageEntry& entry,
                         int cursor, const std::string& where)
{
    std::string face = entry.label;
    if (!entry.note.empty())
        face += " - " + entry.note;
    face += fire_row_face_tail(entry, cursor);
    if (face.size() > kCampRowFaceBudget)
        fail(std::format("self-check fire [{}]: row '{}' composes {} glyphs "
                         "onto the {}-glyph camp face — the panel would cut "
                         "it mid-word", where, face, face.size(),
                         kCampRowFaceBudget));
}

// The camp's own budgets: one roster, three text lines of 38 glyphs, and a
// docket inside the zone's total row cap with every row legible.
void check_fire_zone_budgets(const og::script::hooks::CampaignZone& zone,
                             int cursor, const std::string& where)
{
    namespace hooks = og::script::hooks;
    int rosters = 0;
    std::size_t rows = 0;
    for (const hooks::CampaignZoneWidget& widget : zone.widgets)
    {
        switch (widget.kind)
        {
            case hooks::CampaignZoneWidget::Kind::Roster:
                ++rosters;
                break;
            case hooks::CampaignZoneWidget::Kind::Text:
                if (widget.lines.empty())
                    fail(std::format("self-check fire [{}]: the fire says "
                                     "nothing", where));
                if (widget.lines.size() > kCampTextLines)
                    fail(std::format("self-check fire [{}]: {} camp lines "
                                     "exceed the {}-line band", where,
                                     widget.lines.size(), kCampTextLines));
                for (const std::string& line : widget.lines)
                    if (line.size() > kMissionLineBudget)
                        fail(std::format("self-check fire [{}]: line '{}' "
                                         "overflows the {}-char budget", where,
                                         line, kMissionLineBudget));
                break;
            case hooks::CampaignZoneWidget::Kind::Actions:
                rows += widget.entries.size();
                for (const hooks::CampaignPageEntry& entry : widget.entries)
                {
                    check_fire_row_budgets(entry, where);
                    check_fire_row_face(entry, cursor, where);
                }
                break;
            case hooks::CampaignZoneWidget::Kind::Readout:
                if (widget.items.empty())
                    fail(std::format("self-check fire [{}]: an empty readout",
                                     where));
                break;
        }
    }
    if (rosters != 1)
        fail(std::format("self-check fire [{}]: {} roster widgets, expected "
                         "exactly one", where, rosters));
    if (rows > static_cast<std::size_t>(hooks::kCampaignZoneMaxActionEntries))
        fail(std::format("self-check fire [{}]: {} docket rows exceed the "
                         "{}-row zone cap", where, rows,
                         hooks::kCampaignZoneMaxActionEntries));
}

// One sworn hero for the split states the self-check drives.
og::script::hooks::CampaignRosterEntry fire_check_hero(int slot, int tag)
{
    og::script::hooks::CampaignRosterEntry hero;
    hero.name = std::format("Sword{}", slot);
    hero.family = "SOLDIER";
    hero.level = 1;
    hero.tag = tag;
    hero.save_slot = slot;
    hero.deployed = true;  // a company at the fire is a company on its feet
    return hero;
}

void self_check_fire_script(const std::vector<ExpectedLevel>& expectations)
{
    namespace hooks = og::script::hooks;

    bool registered = false;
    for (const og::script::PackScript& ps : og::script::pack_scripts())
        if (ps.pack_id == kFirePackId)
            registered = true;
    if (!registered)
    {
        fail("self-check fire: pack script not registered on mount");
        return;
    }

    // Camp fetches run in the shared UI VM (no world), exactly like the three
    // picker surfaces: park the mapgen context for the duration.
    GameplayContext* prev = current_game;
    current_game = nullptr;

    std::map<std::string, std::int32_t> state;
    std::set<int> completed;
    std::vector<hooks::CampaignRosterEntry> company;
    int cursor = 1;
    hooks::CampaignProviders providers;
    providers.state_get = [&state](const std::string& key) -> std::int32_t {
        const auto it = state.find(key);
        return it == state.end() ? 0 : it->second;
    };
    providers.level_completed = [&completed](int id) {
        return completed.count(id) != 0;
    };
    providers.current_level = [&cursor] { return cursor; };
    // The docket's first row borrows the level's shipped title, so the
    // self-check reads it out of the produced package exactly like the
    // picker surfaces do (the binding's contract is "" on a failed read).
    providers.scenario_title = [](int id) -> std::string {
        std::string title;
        if (og::data::load_scenario_title_with_error(
                ("scen" + std::to_string(id)).c_str(), title) !=
            og::data::LevelFileIoError::None)
        {
            return std::string();
        }
        return title;
    };
    providers.gold_get = [] { return static_cast<std::int64_t>(1000); };
    providers.team_snapshot = [&company] { return company; };
    hooks::install_campaign_providers(std::move(providers));

    const auto camp = [&cursor](const char* where) {
        hooks::CampaignZone zone;
        if (!hooks::campaign_zone(zone))
            fail(std::format("self-check fire [{}]: the camp did not compose",
                             where));
        else
            check_fire_zone_budgets(zone, cursor, where);
        return zone;
    };
    const auto docket = [](const hooks::CampaignZone& zone) {
        std::vector<hooks::CampaignPageEntry> rows;
        for (const hooks::CampaignZoneWidget& widget : zone.widgets)
        {
            if (widget.kind != hooks::CampaignZoneWidget::Kind::Actions)
                continue;
            for (const hooks::CampaignPageEntry& entry : widget.entries)
                rows.push_back(entry);
        }
        return rows;
    };
    const auto fetch = [](const std::string& page_id, const char* where) {
        hooks::CampaignPage page;
        if (!hooks::campaign_picker_page(page_id, page))
            fail(std::format("self-check fire [{}]: page '{}' did not "
                             "answer", where, page_id));
        else
            check_fire_page_budgets(page, page_id);
        return page;
    };

    // Fresh company at the vale: the fight underfoot and the two doors. The
    // road out is named the night the vale is won — a normal night is three
    // rows, which is the whole band the panel shows at once.
    const std::vector<hooks::CampaignPageEntry> fresh = docket(camp("fresh"));
    if (fresh.size() != 3)
        fail(std::format("self-check fire: the fresh docket has {} rows, "
                         "expected the vale and the two doors", fresh.size()));
    const hooks::CampaignPage shelf = fetch("stores", "fresh");
    if (shelf.entries.size() != 1)
        fail(std::format("self-check fire: fresh shelf has {} offers, "
                         "expected PROVISION PACKS alone",
                         shelf.entries.size()));
    fetch("ledger", "fresh");

    // The docket must mirror the authored exits at every level, in BOTH
    // directions: the camp may not offer a road the map does not carry, and
    // every shipped exit it does not offer must be the way back to a camp
    // that offers this one (back rows never render). The roads out compose
    // only once the fight underfoot is WON, so each level is walked twice:
    // the unwon night (the fight and nothing else) and the won one (the
    // roads it opens). The docket's own first row is the level underfoot,
    // which is nobody's exit — it is checked as itself and then left out of
    // the mirror.
    std::map<int, std::set<int>> offered;
    for (const ExpectedLevel& ex : expectations)
    {
        cursor = ex.id;
        completed.clear();
        for (const hooks::CampaignPageEntry& entry : docket(camp("unwon")))
        {
            if (entry.kind != hooks::CampaignPageEntry::Kind::Level)
                continue;
            if (entry.level != ex.id)
                fail(std::format("self-check fire: scen{} names the road to "
                                 "scen{} before the fight underfoot is won",
                                 ex.id, entry.level));
        }
        completed = {ex.id};
        std::set<int> rows;
        // At the Falls the third act's own rows replace the graph the moment
        // they are won — the two fronts ARE tonight's fight, so that one
        // docket carries no underfoot row to strip.
        bool underfoot = ex.id == 12;
        bool leading = true;
        for (const hooks::CampaignPageEntry& entry : docket(camp("road")))
        {
            if (entry.kind != hooks::CampaignPageEntry::Kind::Level)
                continue;
            if (leading)
            {
                leading = false;
                if (entry.level == ex.id)
                {
                    underfoot = true;
                    continue;
                }
            }
            rows.insert(entry.level);
        }
        if (!underfoot)
            fail(std::format("self-check fire: scen{}'s docket does not lead "
                             "with the fight at your feet", ex.id));
        const std::set<int> exits(ex.exit_destinations.begin(),
                                  ex.exit_destinations.end());
        for (const int level : rows)
            if (exits.count(level) == 0)
                fail(std::format("self-check fire: scen{} offers a road to "
                                 "scen{}, which it has no exit to", ex.id,
                                 level));
        offered[ex.id] = std::move(rows);
    }
    for (const ExpectedLevel& ex : expectations)
    {
        for (const int exit : ex.exit_destinations)
        {
            if (offered[ex.id].count(exit) != 0)
                continue;
            const auto back = offered.find(exit);
            if (back == offered.end() || back->second.count(ex.id) == 0)
                fail(std::format("self-check fire: scen{}'s exit to scen{} is "
                                 "neither offered nor the way back to a camp "
                                 "that offers scen{}", ex.id, exit, ex.id));
        }
    }
    cursor = 1;
    completed.clear();

    // The split, sworn and marching: the camp must freeze the oath column and
    // lock the other road's swords out of tonight's level.
    company = {fire_check_hero(0, 1), fire_check_hero(1, 1),
               fire_check_hero(2, 2), fire_check_hero(3, 2),
               fire_check_hero(4, 0)};
    completed = {12, 13};
    cursor = 14;
    const hooks::CampaignZone split = camp("split");
    for (const hooks::CampaignZoneWidget& widget : split.widgets)
    {
        if (widget.kind != hooks::CampaignZoneWidget::Kind::Roster)
            continue;
        if (!widget.assign.active || widget.assign.frozen.empty())
            fail("self-check fire: the marching split did not freeze the "
                 "oath column");
        if (widget.locks.size() != 2)
            fail(std::format("self-check fire: the war road carries {} deploy "
                             "locks, expected the Bearer's column and the "
                             "unsworn", widget.locks.size()));
    }
    if (docket(split).size() != 4)
        fail(std::format("self-check fire: the split docket has {} rows, "
                         "expected two fronts and two doors",
                         docket(split).size()));
    for (const hooks::CampaignZoneWidget& widget : split.widgets)
    {
        if (widget.kind != hooks::CampaignZoneWidget::Kind::Roster)
            continue;
        if (widget.can_hire)
            fail("self-check fire: the frozen split must close the hiring "
                 "board — a blade bought here could swear no road");
    }
    const hooks::CampaignPage split_shelf = fetch("stores", "split");
    if (std::find(split_shelf.lines.begin(), split_shelf.lines.end(),
                  std::string("No new blades until the roads meet.")) ==
        split_shelf.lines.end())
    {
        fail("self-check fire: the shelf must say why the board is shut");
    }

    // Standing on the mountain with the Bearer still out east: 17's only
    // forward exit puts every war-road-first company here, so the refusal
    // has to be on screen BEFORE the climb, not only after it.
    completed = {12, 13, 14, 15, 16, 17};
    cursor = 24;
    const hooks::CampaignZone early = camp("early summit");
    bool warned = false;
    for (const hooks::CampaignZoneWidget& widget : early.widgets)
    {
        if (widget.kind != hooks::CampaignZoneWidget::Kind::Text)
            continue;
        for (const std::string& line : widget.lines)
            if (line == "The Bearer is not yet come.")
                warned = true;
    }
    if (!warned)
        fail("self-check fire: the camp must refuse to celebrate while the "
             "cursor rests on an unfought summit");

    // The generous late book: the standing shelf, and the six-line ledger.
    completed = {3, 6, 7, 9, 12, 13, 19, 24, 26};
    cursor = 20;
    camp("late");
    const hooks::CampaignPage late_shelf = fetch("stores", "late");
    if (late_shelf.entries.size() != 2)
        fail(std::format("self-check fire: the late shelf has {} offers, "
                         "expected the packs and the Watch's pay",
                         late_shelf.entries.size()));
    state = {{"watch_paid", 1},
             {"delve_counted", 1},
             {"provisions", 2},
             {"sneak_bread", 1}};
    const hooks::CampaignPage late_ledger = fetch("ledger", "late");
    if (late_ledger.lines.size() !=
        static_cast<std::size_t>(hooks::kCampaignPageMaxLines))
        fail(std::format("self-check fire: the everything-ledger has {} "
                         "lines, expected {}", late_ledger.lines.size(),
                         hooks::kCampaignPageMaxLines));

    for (const og::script::ScriptError& err :
         og::script::active_world_scripts().host().errors())
        fail(std::format("self-check fire: script error at {}: {}",
                         err.where, err.message));

    hooks::clear_campaign_providers();
    current_game = prev;

    // One ticked load of the Deeping Wall with the decision taken: the
    // watch_paid consequence must land exactly the +3 allied census.
    LevelRuntimeData level(15, true, &headless_level_data_hooks());
    SaveData save;
    og::sim::SimEventLog events;
    level.set_sim_context(&save, &events, &cfg);
    GameplayContext script_ctx;
    script_ctx.world = &level.world();
    script_ctx.save = &save;
    script_ctx.sim_events = &events;
    script_ctx.config = &cfg;
    current_game = &script_ctx;
    if (!level.load())
    {
        fail("self-check fire: scen15 failed to load for the script check");
        current_game = prev;
        return;
    }
    level.world().campaign_vars.emplace_back("watch_paid", 1);
    const auto team0_livings = [&level] {
        int count = 0;
        for (const auto& uptr : level.world().oblist)
        {
            const walker* ob = uptr.get();
            if (ob != nullptr && ob->query_order() == Order::Living &&
                ob->team_num() == 0 && !ob->dead())
                ++count;
        }
        return count;
    };
    const int before = team0_livings();
    level.world().tick();
    const int after = team0_livings();
    if (after != before + 3)
        fail(std::format("self-check fire: scen15 watch_paid census moved "
                         "{} -> {}, expected +3", before, after));
    int wardens = 0;
    int watchmen = 0;
    for (const auto& uptr : level.world().oblist)
    {
        const walker* ob = uptr.get();
        if (ob == nullptr || ob->query_order() != Order::Living)
            continue;
        if (ob->stats()->name == "Wall-Warden")
            ++wardens;
        if (ob->stats()->name == "Watchman")
            ++watchmen;
    }
    if (wardens != 1 || watchmen != 2)
        fail(std::format("self-check fire: scen15 mustered {} Wall-Warden / "
                         "{} Watchman, expected 1 / 2", wardens, watchmen));
    for (const og::script::ScriptError& err :
         level.world().scripts().host().errors())
        fail(std::format("self-check fire: script error at {}: {}",
                         err.where, err.message));
    current_game = prev;
}

} // namespace
} // namespace westlands

int main(int argc, char* argv[])
{
    using namespace westlands;
    namespace fs = std::filesystem;

    const std::string out_tree =
        (argc > 1) ? argv[1] : "campaigns/westlands";
    const fs::path out_abs = fs::absolute(out_tree);

    fs::path scratch;
    if (const char* preset = std::getenv("OPENGLAD_CONFIG_DIR");
        preset == nullptr || preset[0] == '\0')
    {
        scratch = fs::temp_directory_path() /
                  ("westlands_mapgen_" + std::to_string(getpid()));
        fs::create_directories(scratch);
        setenv("OPENGLAD_CONFIG_DIR", scratch.c_str(), 1);
    }

    init_logging();
    io_init(argc, argv);
    if (get_mounted_campaign() != "gladiator")
    {
        std::fprintf(stderr, "westlands_mapgen: ERROR: stock campaign not "
                             "mounted; run next to staged assets (build dir)\n");
        io_exit();
        return 1;
    }
    cfg.load_settings();
    init_all_registries();

    og::runtime::SessionState& session = og::runtime::s_mapgen_session;
    static FixedRandom mapgen_rng{0};
    static GameWorld fallback_world(0);
    static SaveData fallback_save;
    session.ctx_.rng = &mapgen_rng;
    session.game_.world = &fallback_world;
    session.game_.save = &fallback_save;
    session.game_.sim_events = session.ctx_.sim_events.get();
    session.game_.config = &cfg;
    session.game_.session_rng_ref = &session.ctx_.rng;
    session.game_.gameplay_active_ref = &session.gameplay_active_;
    current_game = &session.game_;

    const std::string user = get_user_path();
    cleanup_unpacked_campaign();
    create_dir(user + "temp/");
    create_dir(user + "temp/scen/");
    create_dir(user + "temp/pix/");
    write_campaign_yaml(user + "temp/campaign.yaml");
    write_icon(user + "temp/icon.png");
    if (!og::toolexport::stage_pack_tree(
            "campaigns/westlands/packs/westlands.fire", user + "temp/",
            kFirePackId))
        fail("failed to stage the embedded Company Fire pack");

    const LevelDataHooks& hooks = headless_level_data_hooks();
    build_act1(hooks);
    build_act2(hooks);
    build_act3a(hooks);
    build_act3b(hooks);
    build_finale(hooks);

    std::vector<ExpectedLevel> expectations;
    for (auto rows : {act1_expectations(), act2_expectations(),
                      act3a_expectations(), act3b_expectations(),
                      finale_expectations()})
    {
        for (ExpectedLevel& row : rows)
            expectations.push_back(std::move(row));
    }
    std::set<int> registered;
    for (const ExpectedLevel& e : expectations)
    {
        if (!is_planned_level(e.id))
            fail(std::format("scen{} is not in the planned level graph", e.id));
        if (!registered.insert(e.id).second)
            fail(std::format("scen{} registered twice", e.id));
    }

    const std::string glad_path = user + "campaigns/westlands.glad";
    std::remove(glad_path.c_str());
    if (zip_contents_with_error(user + "temp/", glad_path) != ArchiveIoError::None)
        fail(std::format("failed to zip campaign into {}", glad_path));

    if (g_errors == 0)
    {
        if (mount_campaign_package_with_error("westlands") !=
            CampaignPackageIoError::None)
        {
            fail("failed to mount the produced campaign");
        }
        else
        {
            for (const ExpectedLevel& e : expectations)
                self_check_level(e, registered);
            self_check_fire_script(expectations);
            (void)unmount_campaign_package_with_error("westlands");
        }
    }

    int result = 1;
    if (g_errors == 0)
    {
        if (!og::toolexport::export_campaign_tree(user + "temp/", out_abs))
            fail(std::format("failed to export the campaign tree to {}",
                             out_abs.string()));
        else
        {
            std::printf("westlands_mapgen: wrote %s\n", out_abs.c_str());
            result = 0;
        }
    }

    cleanup_unpacked_campaign();
    io_exit();
    if (!scratch.empty())
    {
        std::error_code ec;
        fs::remove_all(scratch, ec);
    }
    if (result != 0)
        std::fprintf(stderr, "westlands_mapgen: FAILED with %d error(s)\n",
                     g_errors);
    return result;
}
