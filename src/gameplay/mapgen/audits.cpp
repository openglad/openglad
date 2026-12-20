/* Deterministic level audits (og::mapgen) — see builders.h.
 *
 * COPIED from tools/westlands_mapgen/main.cpp self_check_level
 * (stair alignment :1119-1134, stair clearance :1146-1216, fall lines
 * :1218-1261, footing :1263-1316, A*-reachability :887-894 + :1318-1398)
 * with the WP-4 adaptations: each audit is a standalone function over a
 * GameWorld returning failure strings (no fail() global / error counter),
 * the fall-line audit additionally enforces a maximum fall DEPTH (tower
 * recipe: <= 4 stories), the reachability audit also proves every EXIT
 * reachable and removes its probe again (the tool leaked it into a
 * discarded scratch level; a library must leave the entity lists exactly
 * as found), and there is no per-level exception allowlist (generated
 * content rerolls instead of excusing).
 *
 * audit_generator_spawn_exits is NOT from the westlands tool: it is new
 * (PR #174 playtest ruling §4), and models walker::fire()'s fixed spawn
 * placement rather than the A* the other audits share. See builders.h for
 * its contract.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <openglad/gameplay/mapgen/builders.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mission_exits.h>
#include <openglad/gameplay/mission_routes.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/pathfinding_grid.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace og::mapgen {

namespace {

// Multi-floor A* path-state encoding (walker_pathing.cpp's MAKE_STATE).
PathState make_path_state(int x, int y, int floor)
{
    return reinterpret_cast<PathState>(
        static_cast<intptr_t>(floor) * FLOOR_STRIDE +
        static_cast<intptr_t>(y / GRID_SIZE) * MAP_WIDTH + (x / GRID_SIZE));
}

bool in_mission(const GameWorld& world)
{
    return world.mission() != nullptr || world.mission_root() != nullptr;
}

// The levels an audit walks: every level of a mission in index order, or the
// one world.
std::vector<GameWorld*> audited_levels(GameWorld& world)
{
    std::vector<GameWorld*> levels;
    for (int i = 0; i < og::mission::level_count(world); ++i)
        levels.push_back(og::mission::level_at(world, i));
    return levels;
}

// How a message names a floor of `world`: "floor 1" on a world of floors,
// "level 7001" for a level of a mission (its one floor).
std::string plane_name(const GameWorld& world, int floor)
{
    if (in_mission(world))
        return std::format("level {}", world.id);
    return std::format("floor {}", floor);
}

// A floor of a world, or a level of a mission (its floor 0), with the planes
// over and under it: tile (x, y) of this plane lies over tile (x + below_dx,
// y + below_dy) of the plane below and under tile (x + above_dx,
// y + above_dy) of the plane above.
struct Plane
{
    GameWorld* world = nullptr;
    int floor = 0;
    int below = -1;
    int above = -1;
    int below_dx = 0;
    int below_dy = 0;
    int above_dx = 0;
    int above_dy = 0;

    [[nodiscard]] const PixieData& grid() const { return world->grid_for_floor(floor); }
    [[nodiscard]] std::string name() const { return plane_name(*world, floor); }
    [[nodiscard]] bool in_grid(int tx, int ty) const
    {
        const PixieData& g = grid();
        return g.valid() && tx >= 0 && ty >= 0 && tx < g.w && ty < g.h;
    }
    [[nodiscard]] unsigned char tile(int tx, int ty) const
    {
        const PixieData& g = grid();
        return g.data[static_cast<std::size_t>(tx + ty * g.w)];
    }
};

// The planes of a world of floors (bottom to top, each over the one under it
// at offset 0), or of a mission (its levels in index order, linked by their
// stack links).
std::vector<Plane> planes_of(GameWorld& world)
{
    std::vector<Plane> planes;
    if (!in_mission(world))
    {
        const int floors = world.floor_count();
        for (int f = 0; f < floors; ++f)
            planes.push_back(Plane{&world, f, f - 1, (f + 1 < floors) ? f + 1 : -1});
        return planes;
    }
    for (GameWorld* level : audited_levels(world))
    {
        Plane plane{level, 0};
        if (GameWorld* below = og::mission::level_below(*level))
        {
            plane.below = og::mission::index_of(*below);
            plane.below_dx = level->below_link.dx;
            plane.below_dy = level->below_link.dy;
        }
        if (GameWorld* above = og::mission::level_above(*level))
        {
            plane.above = og::mission::index_of(*above);
            plane.above_dx = level->above_link.dx;
            plane.above_dy = level->above_link.dy;
        }
        planes.push_back(plane);
    }
    return planes;
}

// The plane an entity of `world` on `floor` stands on.
int plane_index(const std::vector<Plane>& planes, const GameWorld& world, int floor)
{
    for (std::size_t i = 0; i < planes.size(); ++i)
        if (planes[i].world == &world && planes[i].floor == floor)
            return static_cast<int>(i);
    return -1;
}

// The first team-0 start marker of a world, or of a mission's entry level.
walker* lead_marker(GameWorld& world)
{
    GameWorld& entry = og::mission::root_of(world);
    for (const auto& uptr : entry.oblist)
    {
        walker* ob = uptr.get();
        if (ob != nullptr && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM && ob->team_num() == 0)
            return ob;
    }
    return nullptr;
}

// A door of a mission: an exit pad that leads into another level of the
// mission (og::mission::door_leads_in), with the tile a walker coming through
// it lands on there (og::mission::pad_arrival; `mover` sets the size it is
// centred for).
struct Door
{
    const walker* pad = nullptr;
    GameWorld* target = nullptr;
    int land_tx = 0;
    int land_ty = 0;
};

// The doors of `level`, in effects-list order. A lone world has none.
std::vector<Door> doors_of(GameWorld& level, const walker& mover)
{
    std::vector<Door> doors;
    for (const auto& uptr : level.fxlist)
    {
        const walker* pad = uptr.get();
        if (pad->query_order() != Order::Treasure || pad->family() != FAMILY_EXIT ||
            !og::mission::door_leads_in(level, *pad))
            continue;
        GameWorld& target = *og::mission::level_by_id(level, pad->stats()->level());
        const auto [ax, ay] = og::mission::pad_arrival(level, target, mover);
        doors.push_back(Door{pad, &target, ax / GRID_SIZE, ay / GRID_SIZE});
    }
    return doors;
}

} // namespace

// Footing audit: every authored entity stands on a tile of its own floor
// that its own footprint can occupy, and no ground troop spawns over air or
// on BlocksGround decor.
std::vector<std::string> audit_footing(GameWorld& audited)
{
    std::vector<std::string> errors;
    for (GameWorld* level : audited_levels(audited))
    {
        GameWorld& world = *level;
        auto check_footing = [&](walker* ob)
        {
            if (ob == nullptr)
                return;
            if (!world.query_grid_passable(static_cast<float>(ob->xpos()),
                                           static_cast<float>(ob->ypos()), ob,
                                           ob->floor()))
            {
                errors.push_back(std::format(
                    "footing: order {} family {} at tile ({}, {}) {} "
                    "stands on impassable ground",
                    static_cast<int>(ob->query_order()),
                    static_cast<int>(ob->family()),
                    ob->xpos() / GRID_SIZE, ob->ypos() / GRID_SIZE,
                    plane_name(world, ob->floor())));
            }
            if (ob->query_order() == Order::Living &&
                !ob->stats()->query_bit_flags(BIT_FLYING))
            {
                const PixieData& g = world.grid_for_floor(ob->floor());
                const int tx = (ob->xpos() + ob->sizex() / 2) / GRID_SIZE;
                const int ty = (ob->ypos() + ob->sizey() / 2) / GRID_SIZE;
                if (tx >= 0 && ty >= 0 && tx < g.w && ty < g.h &&
                    g.data[static_cast<std::size_t>(tx + ty * g.w)] == PIX_AIR)
                {
                    errors.push_back(std::format(
                        "footing: ground unit family {} at tile ({}, {}) {} "
                        "spawns over air",
                        static_cast<int>(ob->family()), tx, ty,
                        plane_name(world, ob->floor())));
                }
                // No ground footprint on BlocksGround decor: the scatters keep
                // entity clearance and hand-placed decor must not pin troops.
                const PixieData& dec = world.decor_for_floor(ob->floor());
                if (dec.valid() && tx >= 0 && ty >= 0 && tx < dec.w && ty < dec.h)
                {
                    const unsigned char d = dec.data[static_cast<std::size_t>(tx + ty * dec.w)];
                    if (d < DECOR_MAX &&
                        kDecorRegistry[d].pass == DecorPassability::BlocksGround)
                    {
                        errors.push_back(std::format(
                            "footing: ground unit family {} at tile ({}, {}) "
                            "{} spawns on blocking decor {}",
                            static_cast<int>(ob->family()), tx, ty,
                            plane_name(world, ob->floor()), d));
                    }
                }
            }
        };
        for (const auto& uptr : world.oblist)
            check_footing(uptr.get());
        for (const auto& uptr : world.fxlist)
            check_footing(uptr.get());
    }
    return errors;
}

// Stair audit: each floor boundary reachable through at least one
// vertically-aligned UP/DOWN pair, and no stair sealed by an immobile post.
std::vector<std::string> audit_stairs(GameWorld& world,
                                      bool require_every_boundary)
{
    std::vector<std::string> errors;
    const std::vector<Plane> planes = planes_of(world);
    // The boundaries: each plane with a plane over it.
    auto boundary_name = [&](const Plane& lo, const Plane& hi) {
        if (in_mission(*lo.world))
            return std::format("level boundary {}<->{}", lo.world->id, hi.world->id);
        return std::format("floor boundary {}<->{}", lo.floor, hi.floor);
    };
    // A stair pair: UP at (tx, ty) of the lower plane, DOWN at the cell over
    // it, at the link's offset.
    auto paired = [](const Plane& lo, const Plane& hi, int tx, int ty) {
        const int hx = tx + lo.above_dx;
        const int hy = ty + lo.above_dy;
        return lo.tile(tx, ty) == PIX_ZSTAIR_UP && hi.in_grid(hx, hy) &&
               hi.tile(hx, hy) == PIX_ZSTAIR_DOWN;
    };

    if (require_every_boundary)
    {
        for (const Plane& lo : planes)
        {
            if (lo.above < 0)
                continue;
            const Plane& hi = planes[static_cast<std::size_t>(lo.above)];
            if (!lo.grid().valid() || !hi.grid().valid())
            {
                errors.push_back(std::format(
                    "stairs: invalid grid on {}", boundary_name(lo, hi)));
                continue;
            }
            int pairs = 0;
            for (int ty = 0; ty < lo.grid().h; ++ty)
                for (int tx = 0; tx < lo.grid().w; ++tx)
                    if (paired(lo, hi, tx, ty))
                        ++pairs;
            if (pairs < 1)
                errors.push_back(std::format(
                    "stairs: no aligned stair pair on {}", boundary_name(lo, hi)));
        }
    }

    // Stair-clearance audit (B2 tooling rule, docs/z-axis-design.md): the
    // engine's blocked-arrival nudge rescues a blocked stair at runtime, but
    // no shipped level may RELY on it — and before the nudge an IMMOBILE
    // blocker (an ACT_GUARD post, a generator, or ground-blocking decor)
    // sitting on a stair cell seals the staircase outright. Rule: neither
    // the stair-pair cell nor any of its 4-neighborhood arrival cells, on
    // EITHER floor of the pair, may hold an ACT_GUARD post, a generator, or
    // BlocksGround decor. Roaming livings are fine (they move off; the
    // nudge covers the transient).
    static constexpr int kArrivalOffsets[5][2] = {
        {0, 0}, {0, -1}, {-1, 0}, {1, 0}, {0, 1}};
    auto audit_arrival_cell = [&](const Plane& plane, int nx, int ny)
    {
        if (!plane.in_grid(nx, ny))
            return;
        const PixieData& dec = plane.world->decor_for_floor(plane.floor);
        if (dec.valid() && nx < dec.w && ny < dec.h)
        {
            const unsigned char d = dec.data[static_cast<std::size_t>(nx + ny * dec.w)];
            if (d < DECOR_MAX &&
                kDecorRegistry[d].pass == DecorPassability::BlocksGround)
            {
                errors.push_back(std::format(
                    "stairs: blocking decor {} on stair cell/arrival "
                    "({}, {}) {}", d, nx, ny, plane.name()));
            }
        }
        const int x0 = nx * GRID_SIZE;
        const int y0 = ny * GRID_SIZE;
        for (const auto& uptr : plane.world->oblist)
        {
            walker* ob = uptr.get();
            if (ob == nullptr || ob->floor() != plane.floor)
                continue;
            const Order order = ob->query_order();
            const bool immobile_post =
                order == Order::Generator ||
                (order == Order::Living && ob->act_type() == ACT_GUARD);
            if (!immobile_post)
                continue;
            if (ob->xpos() + ob->sizex() > x0 &&
                ob->xpos() < x0 + GRID_SIZE &&
                ob->ypos() + ob->sizey() > y0 &&
                ob->ypos() < y0 + GRID_SIZE)
            {
                errors.push_back(std::format(
                    "stairs: {} (family {}) posted on stair cell/arrival "
                    "({}, {}) {} would seal the staircase",
                    order == Order::Generator ? "generator"
                                              : "ACT_GUARD post",
                    static_cast<int>(ob->family()), nx, ny, plane.name()));
            }
        }
    };
    for (const Plane& lo : planes)
    {
        if (lo.above < 0)
            continue;
        const Plane& hi = planes[static_cast<std::size_t>(lo.above)];
        if (!lo.grid().valid() || !hi.grid().valid())
            continue;
        for (int ty = 0; ty < lo.grid().h; ++ty)
            for (int tx = 0; tx < lo.grid().w; ++tx)
            {
                if (!paired(lo, hi, tx, ty))
                    continue;
                for (const auto& off : kArrivalOffsets)
                {
                    audit_arrival_cell(lo, tx + off[0], ty + off[1]);
                    audit_arrival_cell(hi, tx + lo.above_dx + off[0],
                                       ty + lo.above_dy + off[1]);
                }
            }
    }

    // A stair carries any walker whose centre stands on it and that did not
    // arrive by it, so a living placed on a stair that leads to another plane
    // is carried off as soon as it acts and never stands where the level put
    // it (it also takes the landing of whoever comes the other way). No
    // living, roaming or posted, may be placed on such a stair.
    for (const Plane& plane : planes)
    {
        for (const auto& uptr : plane.world->oblist)
        {
            walker* const ob = uptr.get();
            if (ob == nullptr || ob->dead() || ob->floor() != plane.floor ||
                ob->query_order() != Order::Living)
                continue;
            const int tx = (ob->xpos() + ob->sizex() / 2) / GRID_SIZE;
            const int ty = (ob->ypos() + ob->sizey() / 2) / GRID_SIZE;
            if (!plane.in_grid(tx, ty))
                continue;
            const unsigned char t = plane.tile(tx, ty);
            if ((t == PIX_ZSTAIR_UP && plane.above >= 0) ||
                (t == PIX_ZSTAIR_DOWN && plane.below >= 0))
            {
                errors.push_back(std::format(
                    "stairs: living family {} placed on stair cell ({}, {}) {} "
                    "would be carried off it",
                    static_cast<int>(ob->family()), tx, ty, plane.name()));
            }
        }
    }
    return errors;
}

// Fall-line audit: any AIR cell a ground walker can actually step into —
// 8-adjacent to a standable cell of the SAME floor — must land its faller
// cleanly. Chase the column down through stacked AIR; the landing cell must
// be standable (base AND decor): never a wall top, water, lava or blocking
// decor — and the drop must not exceed max_fall_depth stories. Falling past
// floor 0 is a pit death, a designed mechanic, and stays legal. The
// engine's A5 nudge can rescue a blocked landing, but no level may RELY on
// the nudge.
std::vector<std::string> audit_fall_lines(GameWorld& world,
                                          int max_fall_depth)
{
    std::vector<std::string> errors;
    const std::vector<Plane> planes = planes_of(world);
    for (const Plane& top : planes)
    {
        // Air on a plane with nothing under it is a pit: a designed
        // mechanic, legal.
        if (top.below < 0 || !top.grid().valid())
            continue;
        const PixieData& g = top.grid();
        for (int ty = 0; ty < g.h; ++ty)
        {
            for (int tx = 0; tx < g.w; ++tx)
            {
                if (top.tile(tx, ty) != PIX_AIR)
                    continue;
                bool fall_entry = false;
                for (int dy = -1; dy <= 1 && !fall_entry; ++dy)
                    for (int dx = -1; dx <= 1 && !fall_entry; ++dx)
                        if ((dx != 0 || dy != 0) &&
                            cell_standable(*top.world, top.floor, tx + dx, ty + dy))
                            fall_entry = true;
                if (!fall_entry)
                    continue; // open sky no walker can step into
                // Chase the column down through stacked air, along each
                // plane's link to the plane under it.
                const Plane* landing = &planes[static_cast<std::size_t>(top.below)];
                int lx = tx + top.below_dx;
                int ly = ty + top.below_dy;
                int depth = 1;
                auto air = [](const Plane& p, int x, int y) {
                    return p.in_grid(x, y) && p.tile(x, y) == PIX_AIR;
                };
                while (landing->below >= 0 && air(*landing, lx, ly))
                {
                    lx += landing->below_dx;
                    ly += landing->below_dy;
                    landing = &planes[static_cast<std::size_t>(landing->below)];
                    ++depth;
                }
                if (air(*landing, lx, ly))
                    continue; // fell past the bottom: pit death by design
                if (!cell_standable(*landing->world, landing->floor, lx, ly))
                {
                    errors.push_back(std::format(
                        "fall line at tile ({}, {}) {} lands on "
                        "impassable ground of {} (the level must not "
                        "rely on the engine's landing nudge)",
                        tx, ty, top.name(), landing->name()));
                }
                else if (depth > max_fall_depth)
                {
                    errors.push_back(std::format(
                        "fall line at tile ({}, {}) {} drops {} "
                        "stories to {} (max fall depth {})",
                        tx, ty, top.name(), depth, landing->name(),
                        max_fall_depth));
                }
            }
        }
    }
    return errors;
}

// Reachability audit: every non-flying living, every generator and every
// exit must be A*-reachable from the crew's lead start marker by a ground
// probe, respecting passability, air holes, lava and Z-stairs. Flyers are
// exempt (ghosts hover over lava, meres and air pits by design).
namespace {

std::string unreachable(const walker& ob, const std::string& plane)
{
    return std::format(
        "reachability: order {} family {} at tile ({}, {}) {} "
        "is unreachable from the lead start marker",
        static_cast<int>(ob.query_order()), static_cast<int>(ob.family()),
        ob.xpos() / GRID_SIZE, ob.ypos() / GRID_SIZE, plane);
}

// The goals of the walk in one level or world: every non-flying living and
// every generator of its object list, then every exit of its effects list.
template <class Check>
void for_each_goal(GameWorld& world, const walker* skip, Check&& check)
{
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob == nullptr || ob == skip)
            continue;
        const Order order = ob->query_order();
        if (order != Order::Living && order != Order::Generator)
            continue;
        if (order == Order::Living &&
            ob->stats()->query_bit_flags(BIT_FLYING))
        {
            continue; // flyers cross lava/water/pits by design
        }
        check(ob);
    }
    // Exits too (tower recipe step 11): a floor whose staircase-out cannot
    // be walked to is unwinnable however clean its armies are.
    for (const auto& uptr : world.fxlist)
    {
        walker* ob = uptr.get();
        if (ob != nullptr && ob->query_order() == Order::Treasure &&
            ob->family() == FAMILY_EXIT)
            check(ob);
    }
}

// The walk of a mission: each level is walked on its own from the spots a
// ground walker reaches it at (the lead marker in the entry level; the
// landing of a stair or a pad it walked to in another level), until no walk
// finds a new spot.
std::vector<std::string> audit_mission_reachability(GameWorld& root, walker& lead)
{
    std::vector<std::string> errors;
    const int count = og::mission::level_count(root);
    std::vector<std::vector<std::pair<int, int>>> spots(static_cast<std::size_t>(count));
    std::vector<walker*> probes(static_cast<std::size_t>(count), nullptr);
    spots[0].emplace_back(lead.xpos() / GRID_SIZE, lead.ypos() / GRID_SIZE);

    // Erases the probes again (remove_ob also restores living_count).
    auto erase_probes = [&]() {
        for (int index = 0; index < count; ++index)
        {
            walker* probe = probes[static_cast<std::size_t>(index)];
            if (probe == nullptr)
                continue;
            GameWorld& level = *og::mission::level_at(root, index);
            og::mission::MissionLevelScope in_level(level);
            (void)level.remove_ob(probe);
        }
    };
    // A ground probe in each level, taken off the map so it never
    // self-blocks a solve (a solve starts from the spot it is given, not
    // from where the probe stands).
    for (int index = 0; index < count; ++index)
    {
        GameWorld& level = *og::mission::level_at(root, index);
        og::mission::MissionLevelScope in_level(level);
        walker* probe = level.add_ob(Order::Living, FAMILY_SOLDIER);
        if (probe == nullptr)
        {
            erase_probes();
            errors.push_back("reachability: could not seed the probe");
            return errors;
        }
        probe->set_team_num(0);
        probe->set_real_team_num(0);
        probe->setxy(0, 0);
        (void)level.myobmap->remove(probe);
        probes[static_cast<std::size_t>(index)] = probe;
    }
    // Does a ground walker get from a spot of level `index` to pixel (x, y)?
    // In a level no walk got into, to nowhere.
    auto reaches = [&](int index, int x, int y) {
        GameWorld& level = *og::mission::level_at(root, index);
        walker* probe = probes[static_cast<std::size_t>(index)];
        og::mission::MissionLevelScope in_level(level);
        GameplayPathfindingState* pathing = ensure_pathfinding_state(*current_game);
        const PathState goal = make_path_state(x, y, 0);
        for (const auto& [sx, sy] : spots[static_cast<std::size_t>(index)])
        {
            const PathState start = make_path_state(sx * GRID_SIZE, sy * GRID_SIZE, 0);
            if (goal == start)
                return true;
            std::vector<PathState> path;
            float total_cost = 0.0f;
            pathing->solve_for_point(probe, static_cast<short>(x), static_cast<short>(y),
                                     start, goal, path, total_cost);
            if (!path.empty())
                return true;
        }
        return false;
    };
    // A new spot of level `index`; false when it already is one.
    auto add_spot = [&](int index, int tx, int ty) {
        auto& list = spots[static_cast<std::size_t>(index)];
        if (std::find(list.begin(), list.end(), std::make_pair(tx, ty)) != list.end())
            return false;
        list.emplace_back(tx, ty);
        return true;
    };

    for (bool found = true; found;)
    {
        found = false;
        for (int index = 0; index < count; ++index)
        {
            if (spots[static_cast<std::size_t>(index)].empty())
                continue;
            GameWorld& level = *og::mission::level_at(root, index);
            walker* probe = probes[static_cast<std::size_t>(index)];
            const PixieData& g = level.grid;
            // A stair the walk gets to takes it to the cell over or under,
            // at the link's offset, when the terrain there lets it land.
            for (int ty = 0; ty < g.h; ++ty)
                for (int tx = 0; tx < g.w; ++tx)
                {
                    const og::mission::ExitTile* exit = og::mission::exit_at(level, tx, ty);
                    if (exit == nullptr || exit->kind != og::mission::TransferKind::Stair)
                        continue;
                    const og::mission::ExitTarget target = og::mission::exit_target(level, *exit);
                    if (target.level == nullptr)
                        continue;
                    const int lx = tx + target.dx;
                    const int ly = ty + target.dy;
                    const int to = og::mission::index_of(*target.level);
                    if (std::find(spots[static_cast<std::size_t>(to)].begin(),
                                  spots[static_cast<std::size_t>(to)].end(),
                                  std::make_pair(lx, ly)) != spots[static_cast<std::size_t>(to)].end())
                        continue;
                    if (!target.level->query_grid_passable(static_cast<float>(lx * GRID_SIZE),
                                                           static_cast<float>(ly * GRID_SIZE),
                                                           probe, 0))
                        continue;
                    if (reaches(index, tx * GRID_SIZE, ty * GRID_SIZE))
                        found = add_spot(to, lx, ly) || found;
                }
            // A pad the walk gets to that leads to another level of the
            // mission takes it where a walker coming through lands.
            for (const Door& door : doors_of(level, *probe))
            {
                const int to = og::mission::index_of(*door.target);
                if (std::find(spots[static_cast<std::size_t>(to)].begin(),
                              spots[static_cast<std::size_t>(to)].end(),
                              std::make_pair(door.land_tx, door.land_ty)) !=
                    spots[static_cast<std::size_t>(to)].end())
                    continue;
                if (reaches(index, door.pad->xpos(), door.pad->ypos()))
                    found = add_spot(to, door.land_tx, door.land_ty) || found;
            }
        }
    }

    for (int index = 0; index < count; ++index)
    {
        GameWorld& level = *og::mission::level_at(root, index);
        for_each_goal(level, probes[static_cast<std::size_t>(index)], [&](walker* ob) {
            if (!reaches(index, ob->xpos(), ob->ypos()))
                errors.push_back(unreachable(*ob, plane_name(level, ob->floor())));
        });
    }

    erase_probes();
    return errors;
}

} // namespace

std::vector<std::string> audit_reachability(GameWorld& world)
{
    std::vector<std::string> errors;

    walker* lead = nullptr;
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob != nullptr && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM && ob->team_num() == 0)
        {
            lead = ob;
            break;
        }
    }
    if (in_mission(world))
        lead = lead_marker(world);
    if (lead == nullptr || current_game == nullptr ||
        world.myobmap == nullptr)
    {
        errors.push_back("reachability: audit needs a lead start marker, an "
                         "installed gameplay context and an obmap");
        return errors;
    }
    if (in_mission(world))
        return audit_mission_reachability(og::mission::root_of(world), *lead);

    GameWorld* const prev_world = current_game->world;
    current_game->world = &world;
    // A ground probe on the lead marker; removed from the obmap so it never
    // self-blocks a solve, and erased from the oblist again before
    // returning (the library must leave the entity lists exactly as found).
    walker* probe = world.add_ob(Order::Living, FAMILY_SOLDIER);
    if (probe == nullptr)
    {
        errors.push_back("reachability: could not seed the probe");
        current_game->world = prev_world;
        return errors;
    }
    probe->set_team_num(0);
    probe->set_real_team_num(0);
    probe->set_floor(lead->floor());
    probe->setxy(lead->xpos(), lead->ypos());
    (void)world.myobmap->remove(probe);
    GameplayPathfindingState* pathing =
        ensure_pathfinding_state(*current_game);
    const PathState start =
        make_path_state(probe->xpos(), probe->ypos(), probe->floor());

    auto check_reachable = [&](walker* ob)
    {
        const PathState goal =
            make_path_state(ob->xpos(), ob->ypos(), ob->floor());
        if (goal == start)
            return;
        std::vector<PathState> path;
        float total_cost = 0.0f;
        pathing->solve_for_point(probe, static_cast<short>(ob->xpos()),
                                 static_cast<short>(ob->ypos()), start, goal,
                                 path, total_cost);
        if (path.empty())
            errors.push_back(unreachable(*ob, plane_name(world, ob->floor())));
    };
    for_each_goal(world, probe, check_reachable);

    // Erase the probe again (remove_ob also restores living_count; ~walker
    // deregisters from the owning world's obmap — already removed above,
    // which remove() tolerates).
    (void)world.remove_ob(probe);
    current_game->world = prev_world;
    return errors;
}

std::array<SpawnExit, 8> generator_spawn_exits(int gx, int gy, int gen_w,
                                               int gen_h, int spawn_w,
                                               int spawn_h) noexcept
{
    // walker::fire()'s eight setxy() arms, verbatim.
    const int right = gx + gen_w + 1;
    const int left = gx - spawn_w - 1;
    const int down = gy + gen_h + 1;
    const int up = gy - spawn_h - 1;
    const int mid_x = gx + (gen_w - spawn_w) / 2;
    const int mid_y = gy + (gen_h - spawn_h) / 2;
    return {{{right, mid_y},   // FACE_RIGHT
             {left, mid_y},    // FACE_LEFT
             {mid_x, down},    // FACE_DOWN
             {mid_x, up},      // FACE_UP
             {right, up},      // FACE_UP_RIGHT
             {left, up},       // FACE_UP_LEFT
             {right, down},    // FACE_DOWN_RIGHT
             {left, down}}};   // FACE_DOWN_LEFT
}

namespace {

// A generator's pixel footprint — the durable obstruction the spawn-egress
// audit models (see the builders.h note).
struct GeneratorBox
{
    int x0, y0, x1, y1; // half-open [x0, x1) x [y0, y1)
    int plane;          // the plane (planes_of) it stands on
};

bool box_blocked(const std::vector<GeneratorBox>& bodies, int plane, int x,
                 int y, int w, int h)
{
    for (const GeneratorBox& b : bodies)
        if (b.plane == plane && b.x1 > x && b.x0 < x + w && b.y1 > y &&
            b.y0 < y + h)
            return true;
    return false;
}

// Tile-granular occlusion for the walk-out flood: a generator owns a tile
// when its body covers the tile's CENTER. Generator art is not tile-aligned
// (the bone pile is 50x40, the mage tower 50x58), so an exact box test would
// condemn whole tiles over a two-pixel overhang and invent pockets in
// corridors a spawn walks down every match; conversely a body over the
// center leaves no lane worth the name.
bool tile_body_blocked(const std::vector<GeneratorBox>& bodies, int plane,
                       int tx, int ty)
{
    const int cx = tx * GRID_SIZE + GRID_SIZE / 2;
    const int cy = ty * GRID_SIZE + GRID_SIZE / 2;
    for (const GeneratorBox& b : bodies)
        if (b.plane == plane && cx >= b.x0 && cx < b.x1 && cy >= b.y0 &&
            cy < b.y1)
            return true;
    return false;
}

// The spawn's own body fits at pixel (x, y): terrain (the engine's grid arm
// of query_passable, so a flyer's or an ethereal's escapes apply) plus the
// generator bodies.
bool spawn_body_fits(const Plane& plane, int index,
                     const std::vector<GeneratorBox>& bodies, walker* probe,
                     int x, int y)
{
    return plane.world->query_grid_passable(static_cast<float>(x),
                                            static_cast<float>(y), probe,
                                            plane.floor) &&
           !box_blocked(bodies, index, x, y, probe->sizex(), probe->sizey());
}

// 8-connected flood from the lead marker's tile over the tiles the spawn can
// stand on, with the engine's no-corner-cutting rule, its positional Z-stair
// edges (along each plane's link, at its offset) and, in a mission, its doors
// (a pad's tile leads to its landing in the other level, as the reachability
// walk takes it). A lead marker on a floor that is no plane (start_plane -1)
// floods nothing. Returns a reached mask per plane, (ty, tx)-indexed.
std::vector<std::vector<char>> flood_spawn_reach(
    const std::vector<Plane>& planes, const std::vector<GeneratorBox>& bodies,
    walker* probe, int start_plane, int start_tx, int start_ty)
{
    std::vector<std::vector<char>> seen;
    std::vector<std::vector<Door>> doors;
    for (const Plane& plane : planes)
    {
        seen.emplace_back(static_cast<std::size_t>(plane.grid().w) *
                              static_cast<std::size_t>(plane.grid().h),
                          0);
        doors.push_back(doors_of(*plane.world, *probe));
    }
    auto index = [&](int p, int tx, int ty) {
        return static_cast<std::size_t>(ty * planes[static_cast<std::size_t>(p)].grid().w + tx);
    };
    auto standable = [&](int p, int tx, int ty) {
        const Plane& plane = planes[static_cast<std::size_t>(p)];
        return plane.in_grid(tx, ty) &&
               plane.world->query_grid_passable(static_cast<float>(tx * GRID_SIZE),
                                                static_cast<float>(ty * GRID_SIZE),
                                                probe, plane.floor) &&
               !tile_body_blocked(bodies, p, tx, ty);
    };
    if (start_plane < 0 ||
        !planes[static_cast<std::size_t>(start_plane)].in_grid(start_tx, start_ty))
        return seen;

    // The marker cell is seeded unconditionally: the crew stands there by
    // construction, and refusing a start would flood nothing and report
    // every generator sealed.
    std::vector<std::array<int, 3>> stack;
    seen[static_cast<std::size_t>(start_plane)][index(start_plane, start_tx, start_ty)] = 1;
    stack.push_back({start_plane, start_tx, start_ty});
    while (!stack.empty())
    {
        const auto [p, tx, ty] = stack.back();
        stack.pop_back();
        std::vector<char>& mask = seen[static_cast<std::size_t>(p)];
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                const int nx = tx + dx;
                const int ny = ty + dy;
                if (!standable(p, nx, ny) || mask[index(p, nx, ny)] != 0)
                    continue;
                // No corner cutting: a full-cell body sweeping a diagonal
                // overlaps both flanking cells.
                if (dx != 0 && dy != 0 &&
                    (!standable(p, tx + dx, ty) || !standable(p, tx, ty + dy)))
                    continue;
                mask[index(p, nx, ny)] = 1;
                stack.push_back({p, nx, ny});
            }
        // Positional Z-stair edge (UP -> the plane above, DOWN -> the plane
        // below), mirroring the engine graph. A plane with nothing over or
        // under it never takes it.
        const Plane& plane = planes[static_cast<std::size_t>(p)];
        const unsigned char tile = plane.tile(tx, ty);
        int np = -1;
        int nx = tx;
        int ny = ty;
        if (tile == PIX_ZSTAIR_UP && plane.above >= 0)
        {
            np = plane.above;
            nx += plane.above_dx;
            ny += plane.above_dy;
        }
        else if (tile == PIX_ZSTAIR_DOWN && plane.below >= 0)
        {
            np = plane.below;
            nx += plane.below_dx;
            ny += plane.below_dy;
        }
        if (np >= 0 && standable(np, nx, ny) &&
            seen[static_cast<std::size_t>(np)][index(np, nx, ny)] == 0)
        {
            seen[static_cast<std::size_t>(np)][index(np, nx, ny)] = 1;
            stack.push_back({np, nx, ny});
        }
        // A door on this tile: its landing is seeded as the marker cell is
        // (the engine puts whoever comes through there), the way the
        // reachability walk adds it as a spot.
        for (const Door& door : doors[static_cast<std::size_t>(p)])
        {
            if (door.pad->xpos() / GRID_SIZE != tx || door.pad->ypos() / GRID_SIZE != ty)
                continue;
            const int dp = plane_index(planes, *door.target, 0);
            if (dp < 0 || !planes[static_cast<std::size_t>(dp)].in_grid(door.land_tx, door.land_ty) ||
                seen[static_cast<std::size_t>(dp)][index(dp, door.land_tx, door.land_ty)] != 0)
                continue;
            seen[static_cast<std::size_t>(dp)][index(dp, door.land_tx, door.land_ty)] = 1;
            stack.push_back({dp, door.land_tx, door.land_ty});
        }
    }
    return seen;
}

} // namespace

std::vector<std::string> audit_generator_spawn_exits(GameWorld& world)
{
    std::vector<std::string> errors;
    const std::vector<Plane> planes = planes_of(world);

    std::vector<walker*> generators;
    std::vector<GeneratorBox> bodies;
    for (GameWorld* level : audited_levels(world))
        for (const auto& uptr : level->oblist)
        {
            walker* ob = uptr.get();
            if (ob == nullptr || ob->query_order() != Order::Generator)
                continue;
            generators.push_back(ob);
            bodies.push_back({ob->xpos(), ob->ypos(),
                              ob->xpos() + ob->sizex(),
                              ob->ypos() + ob->sizey(),
                              plane_index(planes, *level, ob->floor())});
        }
    if (generators.empty())
        return errors;
    walker* const lead = lead_marker(world);
    if (lead == nullptr || current_game == nullptr || world.myobmap == nullptr ||
        !world.grid_for_floor(0).valid())
    {
        errors.push_back("spawn exits: audit needs a lead start marker, an "
                         "installed gameplay context, an obmap and a grid");
        return errors;
    }

    const int start_plane = plane_index(planes, *lead->owning_world(), lead->floor());
    const int start_tx = lead->xpos() / GRID_SIZE;
    const int start_ty = lead->ypos() / GRID_SIZE;

    for (std::size_t g = 0; g < generators.size(); ++g)
    {
        walker* gen = generators[g];
        const int gen_plane = bodies[g].plane;
        if (gen_plane < 0)
        {
            // A generator on a floor its world does not have (a level of a
            // mission has one) stands on no map, and none of its spawns can
            // be judged.
            errors.push_back(std::format(
                "spawn exits: generator family {} at tile ({}, {}) {}: it stands "
                "on a floor its level does not have",
                static_cast<int>(gen->family()), gen->xpos() / GRID_SIZE,
                gen->ypos() / GRID_SIZE, plane_name(*gen->owning_world(), gen->floor())));
            continue;
        }
        const Plane& plane = planes[static_cast<std::size_t>(gen_plane)];
        og::mission::MissionLevelScope in_level(*plane.world);
        // Probe the family this generator actually pours out (walker.cpp
        // :1388): the spawn's own size sets both the fire() offsets and the
        // footprint that has to fit.
        walker* probe = plane.world->add_ob(Order::Living,
                                            static_cast<int>(gen->default_weapon()));
        if (probe == nullptr)
        {
            errors.push_back(std::format(
                "spawn exits: generator family {} at tile ({}, {}) {}: "
                "could not seed the spawn probe",
                static_cast<int>(gen->family()), gen->xpos() / GRID_SIZE,
                gen->ypos() / GRID_SIZE, plane.name()));
            continue;
        }
        probe->set_team_num(gen->team_num());
        probe->set_real_team_num(gen->team_num());
        probe->set_floor(gen->floor());
        (void)plane.world->myobmap->remove(probe);

        const std::vector<std::vector<char>> reached = flood_spawn_reach(
            planes, bodies, probe, start_plane, start_tx, start_ty);
        const std::vector<char>& mask = reached[static_cast<std::size_t>(gen_plane)];
        const PixieData& grid = plane.grid();
        auto candidate_connected = [&](int x, int y) {
            for (int ty = y / GRID_SIZE; ty <= (y + probe->sizey() - 1) / GRID_SIZE;
                 ++ty)
                for (int tx = x / GRID_SIZE;
                     tx <= (x + probe->sizex() - 1) / GRID_SIZE; ++tx)
                {
                    if (tx < 0 || ty < 0 || tx >= grid.w || ty >= grid.h)
                        continue;
                    if (mask[static_cast<std::size_t>(ty * grid.w + tx)] != 0)
                        return true;
                }
            return false;
        };

        const std::array<SpawnExit, 8> exits = generator_spawn_exits(
            gen->xpos(), gen->ypos(), gen->sizex(), gen->sizey(),
            probe->sizex(), probe->sizey());
        std::vector<SpawnExit> usable;
        std::vector<SpawnExit> stranded;
        for (const SpawnExit& e : exits)
        {
            if (!spawn_body_fits(plane, gen_plane, bodies, probe, e.x, e.y))
                continue; // the engine discards this round's spawn
            usable.push_back(e);
            if (!candidate_connected(e.x, e.y))
                stranded.push_back(e);
        }
        const auto anchor = std::format(
            "spawn exits: generator family {} at tile ({}, {}) {}",
            static_cast<int>(gen->family()), gen->xpos() / GRID_SIZE,
            gen->ypos() / GRID_SIZE, plane.name());
        if (usable.empty())
        {
            // Nothing can ever be born here: every one of the eight is
            // walled or body-blocked, so the generator is dead scenery that
            // still burns a cadence roll. Always a bug.
            errors.push_back(
                std::format("{}: no usable spawn exit (all 8 engine spawn "
                            "positions blocked)", anchor));
        }
        else if (stranded.size() == usable.size())
        {
            // Everything it pours out lands off the crew's walking map. On
            // an ordinary level that is the sealed-alcove bug; a level whose
            // generator is served by transport instead of feet (teleporter
            // courts) says so through its own reachability exception, which
            // the caller matches against this same anchor.
            errors.push_back(std::format(
                "{}: every spawn exit is cut off from the lead start marker "
                "({} of 8 usable)", anchor, usable.size()));
        }
        else
        {
            // A working exit AND a stranded one: a deterministic share of
            // the spawns piles up in the closed cell forever.
            for (const SpawnExit& p : stranded)
                errors.push_back(std::format(
                    "{}: spawn pocket at ({}, {})", anchor,
                    p.x / GRID_SIZE, p.y / GRID_SIZE));
        }

        (void)plane.world->remove_ob(probe);
    }
    return errors;
}

} // namespace og::mapgen
