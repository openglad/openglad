/* Headless unit tests for the og::mapgen builder library (WP-4).
 *
 * Covers: grid-byte pins (paint helpers and a fixed-seed scatter produce
 * exact tile bytes), placement clearance (scatters keep entity/stair
 * clearance), audit pass/fail fixtures (footing, stair alignment +
 * clearance, fall-line + fall-depth, A*-reachability), seed determinism
 * (same seed twice -> identical grids and entity lists; different seed ->
 * different grids), probe hygiene (the reachability audit leaves the
 * entity lists exactly as found), and the GameplayContextGuard audit
 * smoke (the GO-time no-context-installed pattern the tower generator
 * uses). All tick/byte-compare driven — no wall-clock timing.
 */
#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/gloader.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace og::mapgen;

// Snapshot a level's grid bytes.
std::vector<unsigned char> grid_bytes(const GameWorld& w)
{
    const PixieData& g = w.grid;
    if (!g.valid())
        return {};
    return std::vector<unsigned char>(g.data.get(),
                                      g.data.get() + g.w * g.h);
}

// Snapshot the entity lists: (order, family, team, x, y, level) in list
// order, oblist then fxlist.
using EntityRow = std::tuple<int, int, int, int, int, int>;
std::vector<EntityRow> entity_rows(const GameWorld& w)
{
    std::vector<EntityRow> rows;
    auto add = [&](walker* ob) {
        if (ob == nullptr)
            return;
        rows.emplace_back(static_cast<int>(ob->query_order()),
                          static_cast<int>(ob->family()),
                          static_cast<int>(ob->team_num()),
                          static_cast<int>(ob->xpos()),
                          static_cast<int>(ob->ypos()),
                          static_cast<int>(ob->stats()->level()));
    };
    for (const auto& uptr : w.oblist)
        add(uptr.get());
    for (const auto& uptr : w.fxlist)
        add(uptr.get());
    return rows;
}

bool any_error_contains(const std::vector<std::string>& errors,
                        const std::string& needle)
{
    for (const std::string& e : errors)
        if (e.find(needle) != std::string::npos)
            return true;
    return false;
}

std::string join_errors(const std::vector<std::string>& errors)
{
    std::string out;
    for (const std::string& e : errors)
    {
        out += e;
        out += '\n';
    }
    return out;
}

// GameWorld::add_ob refuses to create entities without the world's
// entity-service callbacks (production wires them via LevelRuntimeData /
// the headless hooks; the westlands tool reaches the builders through a
// LevelRuntimeData too). These tests build bare scratch GameWorlds, so wire
// the classic loader onto them the same way wire_world_loader
// (level_runtime_data.cpp) does — this is also what the tower generator's
// scratch worlds get through their own runtime data.
loader& mapgen_test_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

void wire_entity_services(GameWorld& w)
{
    loader* game_loader = &mapgen_test_loader();
    w.entity_factory = [game_loader](Order order, std::int32_t family) {
        return game_loader->create_walker_owned(order, family);
    };
    w.entity_configurator =
        [game_loader](walker& entity, Order order,
                      std::int32_t family) -> const PixieData* {
            game_loader->set_walker(&entity, order, family);
            return game_loader->graphics_for(entity.query_order(),
                                             entity.family());
        };
    w.entity_derived_stats =
        [game_loader](walker* entity, Order order, std::int32_t family) {
            if (entity != nullptr)
                game_loader->set_derived_stats(entity, order, family);
        };
}

// Builds with the world the build stands on as the current world, the way a
// generator's level is (its walkers go on its own map).
class CurrentWorld
{
public:
    explicit CurrentWorld(GameWorld& w) : previous_(current_game->world)
    {
        current_game->world = &w;
    }
    ~CurrentWorld() { current_game->world = previous_; }
    CurrentWorld(const CurrentWorld&) = delete;
    CurrentWorld& operator=(const CurrentWorld&) = delete;

private:
    GameWorld* previous_;
};

// A two-level mission built by hand: `upper` is the entry (id 50) over
// `lower` (id 51), tile (x, y) of the upper level over (x + dx, y) of the
// lower one.
struct HandMission
{
    std::unique_ptr<GameWorld> root;
    GameWorld* lower = nullptr;
};

HandMission hand_mission(int dx)
{
    HandMission m;
    m.root = std::make_unique<GameWorld>(1u);
    wire_entity_services(*m.root);
    init_world(*m.root, 12, 10);
    m.root->id = 50;
    og::mission::Mission& mission = og::mission::make_root(*m.root);
    m.lower = mission.add_level(std::make_unique<GameWorld>(2u));
    init_world(*m.lower, 12, 10);
    m.lower->id = 51;
    m.lower->type = GameWorld::TYPE_INTERIOR;
    m.root->below_link = GameWorld::StackLink{51, static_cast<short>(dx), 0};
    m.lower->above_link = GameWorld::StackLink{50, static_cast<short>(-dx), 0};
    return m;
}

// A draft made into a mission: storey 0 is the entry level (number 100) when
// no storey holds more start markers, and storey k is level 100 + k.
std::unique_ptr<GameWorld> stack_mission(StackDraft& d)
{
    return og::mission::assemble_stack(d.take_storeys(), 100, [](int k) { return 100 + k; });
}

// audit_reachability needs an installed GameplayContext (builders.h header
// note). The unit harness installs an ambient session context
// (unit_main.cpp), and the audit itself swaps/restores the context's world
// pointer — so the bare call is correct here; the guard_smoke test below
// exercises the GO-time no-ambient-context pattern explicitly.

// --- Grid-byte pins. ---------------------------------------------------------

TEST(MapgenBuilders, paint_and_paint_rect_exact_bytes)
{
    PixieData g = make_grid(6, 4, PIX_GRASS1);
    paint(g, 1, 1, PIX_H_WALL1);
    paint(g, -1, 2, PIX_WATER1);  // out of grid: ignored
    paint(g, 6, 0, PIX_WATER1);   // out of grid: ignored
    paint_rect(g, 3, 1, 5, 2, PIX_WATER1);

    static constexpr unsigned char kExpected[24] = {
        1, 1, 1, 1, 1, 1,  // row 0: untouched grass
        1, 0, 1, 2, 2, 2,  // row 1: wall at x=1, water x=3..5
        1, 1, 1, 2, 2, 2,  // row 2: water x=3..5
        1, 1, 1, 1, 1, 1,  // row 3: untouched grass
    };
    ASSERT_EQ(g.w, 6);
    ASSERT_EQ(g.h, 4);
    for (int i = 0; i < 24; ++i)
        ASSERT_EQ(g.data[static_cast<std::size_t>(i)], kExpected[i]) << "byte " << i;
}

TEST(MapgenBuilders, paint_ring_exact_bytes)
{
    PixieData g = make_grid(7, 7, PIX_GRASS1);
    paint_ring(g, 3.0, 3.0, 1.5, 2.5, PIX_WATER1);

    // Cells whose center distance from (3,3) lies in [1.5, 2.5):
    // d=2 at (+-2,0)/(0,+-2), d=sqrt(5)~2.236 at (+-1,+-2)/(+-2,+-1).
    static constexpr unsigned char G = PIX_GRASS1;
    static constexpr unsigned char W = PIX_WATER1;
    static constexpr unsigned char kExpected[49] = {
        G, G, G, G, G, G, G,
        G, G, W, W, W, G, G,
        G, W, G, G, G, W, G,
        G, W, G, G, G, W, G,
        G, W, G, G, G, W, G,
        G, G, W, W, W, G, G,
        G, G, G, G, G, G, G,
    };
    for (int i = 0; i < 49; ++i)
        ASSERT_EQ(g.data[static_cast<std::size_t>(i)], kExpected[i]) << "byte " << i;
}

TEST(MapgenBuilders, stair_pair_paints_aligned_up_down)
{
    GameWorld services(7u);
    StackDraft d(services);
    init_world(d, 2, 10, 8);
    ASSERT_EQ(d.storey_count(), 2);
    ASSERT_TRUE(d.grid(1).valid());
    EXPECT_EQ(d.storey(1).pixmaxx, 10 * GRID_SIZE);
    EXPECT_EQ(d.storey(1).pixmaxy, 8 * GRID_SIZE);

    stair_pair(d, 0, 4, 5);
    EXPECT_EQ(d.grid(0).data[4 + 5 * 10], PIX_ZSTAIR_UP);
    EXPECT_EQ(d.grid(1).data[4 + 5 * 10], PIX_ZSTAIR_DOWN);
}

// Fixed-seed scatter pin: exact bytes of a 12x8 grass field (the one storey
// of a draft) after scatter_litter(seed=0xC0FFEE, modulus=3). Pinned from the
// first implementation run; any change to position_hash or the scatter rules
// shows up here as a byte diff.
TEST(MapgenBuilders, scatter_litter_fixed_seed_byte_pin)
{
    GameWorld services(0u);
    StackDraft d(services);
    init_world(d, 1, 12, 8);
    scatter_litter(d, 0xC0FFEEu, 0, 0, 0, 11, 7, 3);
    const GameWorld& w = d.storey(0);

    // OG_MAPGEN_SCATTER_PIN: 1 = grass, 123..126 = the four jagged-litter
    // variants (position-hash cell select + variant pick).
    static constexpr unsigned char kExpected[96] = {
        1, 124, 1,   1,   1,   1,   1,   126, 1,   126, 1,   1,
        125, 1,  123, 1,   1,   1,   1,   1,   1,   1,   1,   124,
        125, 126, 123, 1,  125, 1,   1,   1,   1,   126, 1,   1,
        126, 125, 1,  1,   123, 126, 1,   1,   123, 125, 1,   1,
        125, 1,   1,  1,   1,   1,   1,   125, 1,   1,   123, 1,
        126, 1,   1,  124, 1,   1,   1,   1,   1,   1,   1,   1,
        124, 125, 1,  1,   126, 124, 1,   125, 1,   1,   1,   1,
        126, 126, 1,  1,   126, 1,   125, 123, 1,   123, 1,   125,
    };
    const std::vector<unsigned char> got = grid_bytes(w);
    ASSERT_EQ(got.size(), 96u);
    for (int i = 0; i < 96; ++i)
        ASSERT_EQ(got[static_cast<std::size_t>(i)], kExpected[i])
            << "byte " << i;
}

// --- Seed determinism. ---------------------------------------------------------

struct BuildSnapshot
{
    std::vector<std::vector<unsigned char>> grids;
    std::vector<EntityRow> entities;
};

// A small stack of two storeys exercising every builder family: paints,
// stairs, smoothing (the draft's one stream), placements, decor and all three
// seeded scatters.
BuildSnapshot build_fixture(std::uint32_t seed)
{
    GameWorld services(seed);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 2, 20, 14);
    paint_rect(d.grid(0), 0, 0, 19, 0, PIX_H_WALL1);
    paint_rect(d.grid(0), 14, 6, 17, 9, PIX_WATER1);
    paint_rect(d.grid(1), 0, 0, 19, 13, PIX_AIR);
    paint_rect(d.grid(1), 2, 2, 8, 6, PIX_GRASS1);
    stair_pair(d, 0, 3, 3);
    smooth_world(d);

    place_start(d, 0, 2, 10);
    place_start(d, 0, 4, 10);
    walker* foe = place_living(d, FAMILY_SOLDIER, 2, 0, 10, 10, 3);
    EXPECT_NE(foe, nullptr);
    place_living(d, FAMILY_ARCHER, 2, 1, 5, 4, 2, true);
    place_generator(d, FAMILY_TENT, 2, 0, 12, 3, 1);
    place_exit(d, 1, 7, 5, 701);
    EXPECT_NE(nullptr, place(d, Order::Living, FAMILY_ELF, 2, 1, 6, 3));

    scatter_litter(d, seed, 0, 0, 0, 19, 13, 5);
    scatter_boulders(d, seed, 0, 0, 0, 19, 13, 7);
    scatter_decor(d, seed, 0, 0, 0, 19, 13, 4, DECOR_PEBBLES,
                  {ScatterGround::Grass});
    EXPECT_TRUE(paint_decor(d, 1, 3, 4, DECOR_BONES));
    EXPECT_FALSE(paint_decor(d, 1, 0, 0, DECOR_BONES)) << "no decor over air";

    BuildSnapshot snap;
    for (int k = 0; k < d.storey_count(); ++k)
    {
        snap.grids.push_back(grid_bytes(d.storey(k)));
        for (const EntityRow& row : entity_rows(d.storey(k)))
            snap.entities.push_back(row);
    }
    return snap;
}

TEST(MapgenDeterminism, same_seed_identical_grids_and_entities)
{
    const BuildSnapshot a = build_fixture(20260712u);
    const BuildSnapshot b = build_fixture(20260712u);
    ASSERT_EQ(a.grids.size(), b.grids.size());
    for (std::size_t f = 0; f < a.grids.size(); ++f)
        EXPECT_EQ(a.grids[f], b.grids[f]) << "storey " << f;
    EXPECT_EQ(a.entities, b.entities);
}

TEST(MapgenDeterminism, different_seed_differs)
{
    const BuildSnapshot a = build_fixture(1u);
    const BuildSnapshot b = build_fixture(2u);
    ASSERT_EQ(a.grids.size(), b.grids.size());
    bool any_diff = false;
    for (std::size_t f = 0; f < a.grids.size() && !any_diff; ++f)
        any_diff = (a.grids[f] != b.grids[f]);
    EXPECT_TRUE(any_diff)
        << "different seeds produced byte-identical grids on every storey";
    // Entity placement is authored (not hashed), so the lists match — that
    // is by design: the seed drives terrain streams only.
    EXPECT_EQ(a.entities, b.entities);
}

TEST(MapgenDeterminism, position_hash_pure_and_salted)
{
    // Purity pinned against a VALUE, not against itself: these three digests
    // are the shipped murmur3-style finalizer's answers, so a re-tuned mix
    // (or a dropped term) is caught even when the inequalities below survive.
    EXPECT_EQ(0x9e6f1795u, position_hash(42u, 7, 9, 1));
    EXPECT_EQ(0x6173b8c8u, position_hash(42u, 7, 10, 1));
    EXPECT_EQ(0xbcf3d16du, position_hash(42u, 9, 7, 1));

    // All four inputs reach the mix, and x/y are NOT interchangeable — every
    // scatter keys its cell choice on both axes.
    EXPECT_NE(position_hash(42u, 7, 9, 1), position_hash(43u, 7, 9, 1));
    EXPECT_NE(position_hash(42u, 7, 9, 1), position_hash(42u, 8, 9, 1));
    EXPECT_NE(position_hash(42u, 7, 9, 1), position_hash(42u, 7, 10, 1))
        << "the y term must reach the mix";
    EXPECT_NE(position_hash(42u, 7, 9, 1), position_hash(42u, 9, 7, 1))
        << "x and y must not be transposable";
    EXPECT_NE(position_hash(42u, 7, 9, 1), position_hash(42u, 7, 9, 2));
}

// --- Placement clearance. -------------------------------------------------------

TEST(MapgenPlacement, scatters_keep_entity_and_stair_clearance)
{
    GameWorld services(3u);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 2, 20, 14);
    stair_pair(d, 0, 5, 5);
    walker* soldier = place_living(d, FAMILY_SOLDIER, 2, 0, 10, 7, 1);
    ASSERT_NE(soldier, nullptr);

    // cell_near_entity: footprint cell, margin ring, and beyond.
    EXPECT_TRUE(cell_near_entity(d, 0, 10, 7, 0));
    EXPECT_TRUE(cell_near_entity(d, 0, 9, 6, 1));
    EXPECT_TRUE(cell_near_entity(d, 0, 11, 8, 1));
    EXPECT_FALSE(cell_near_entity(d, 0, 8, 7, 1));
    EXPECT_FALSE(cell_near_entity(d, 1, 10, 7, 1)) << "the storey above is clear";

    // modulus 1 = every eligible cell: the scatter must still skip the
    // stair cell and the one-tile clearance ring around the soldier.
    scatter_litter(d, 99u, 0, 0, 0, 19, 13, 1);
    const PixieData& g = d.grid(0);
    EXPECT_EQ(g.data[5 + 5 * 20], PIX_ZSTAIR_UP) << "stair cell overwritten";
    int littered = 0;
    for (int ty = 0; ty < 14; ++ty)
        for (int tx = 0; tx < 20; ++tx)
        {
            const unsigned char t = g.data[static_cast<std::size_t>(tx + ty * 20)];
            const bool jagged =
                t >= PIX_JAGGED_GROUND_1 && t <= PIX_JAGGED_GROUND_4;
            if (jagged)
                ++littered;
            if (tx >= 9 && tx <= 11 && ty >= 6 && ty <= 8)
            {
                EXPECT_FALSE(jagged)
                    << "litter inside the soldier's clearance ring at ("
                    << tx << ", " << ty << ")";
            }
        }
    EXPECT_GT(littered, 100) << "modulus-1 scatter barely painted";
}

TEST(MapgenPlacement, hold_post_is_explicit_and_never_inferred_from_team)
{
    GameWorld w(15u);
    init_world(w, 8, 6);
    wire_entity_services(w);

    // Team implies NOTHING: an allied-team (1) guard and an enemy-team
    // (2) guard both default to the wakeable ambush post. (An earlier
    // revision stamped hold-post on every team<=1 guard — the Westlands
    // allied-escort convention — which froze the Imaginations campaign's
    // team-1 enemy garrison into never-waking statues.)
    walker* allied =
        place_living(w, FAMILY_SOLDIER, 1, 2, 2, 1, /*guard=*/true);
    walker* enemy =
        place_living(w, FAMILY_SOLDIER, 2, 5, 2, 1, /*guard=*/true);
    ASSERT_NE(allied, nullptr);
    ASSERT_NE(enemy, nullptr);
    EXPECT_EQ(ACT_GUARD, allied->act_type());
    EXPECT_FALSE(allied->guard_hold_post())
        << "team must not imply hold-post";
    EXPECT_EQ(ACT_GUARD, enemy->act_type());
    EXPECT_FALSE(enemy->guard_hold_post())
        << "guards default to the sight-triggered ambush policy";

    // The stationary-sentry policy is the explicit hold_post argument —
    // and it works identically on ANY team.
    walker* allied_sentry =
        place_living(w, FAMILY_SOLDIER, 1, 2, 4, 1, /*guard=*/true,
                     /*hold_post=*/true);
    walker* enemy_sentry =
        place_living(w, FAMILY_SOLDIER, 2, 5, 4, 1, /*guard=*/true,
                     /*hold_post=*/true);
    ASSERT_NE(allied_sentry, nullptr);
    ASSERT_NE(enemy_sentry, nullptr);
    EXPECT_EQ(ACT_GUARD, allied_sentry->act_type());
    EXPECT_TRUE(allied_sentry->guard_hold_post())
        << "hold_post=true posts a stationary sentry";
    EXPECT_EQ(ACT_GUARD, enemy_sentry->act_type());
    EXPECT_TRUE(enemy_sentry->guard_hold_post())
        << "hold_post=true works on enemy teams too";

    // hold_post without guard is meaningless: no post, no flag.
    walker* roamer = place_living(w, FAMILY_SOLDIER, 1, 6, 4, 1,
                                  /*guard=*/false, /*hold_post=*/true);
    ASSERT_NE(roamer, nullptr);
    EXPECT_NE(ACT_GUARD, roamer->act_type());
    EXPECT_FALSE(roamer->guard_hold_post())
        << "hold_post is a guard-post policy, not a free-standing flag";
}

TEST(MapgenScatters, invalid_bounds_modulus_zero_and_litter_decor_replacement)
{
    // The scatters run in a storey of a draft, the only form there is.
    GameWorld services(16u);
    StackDraft d(services);
    init_world(d, 1, 3, 3);
    const GameWorld& w = d.storey(0);
    ASSERT_TRUE(paint_decor(d, 0, 0, 0, DECOR_BONES));
    const std::vector<unsigned char> original_grid = grid_bytes(w);

    scatter_boulders(d, 101u, 0, 0, 0, 2, 2, 0);
    EXPECT_EQ(original_grid, grid_bytes(w))
        << "a disabled boulder scatter must not mutate base terrain";
    EXPECT_EQ(DECOR_BONES, w.decor.data[0]);

    scatter_boulders(d, 101u, 0, -1, -1, -1, -1, 1);
    EXPECT_EQ(original_grid, grid_bytes(w))
        << "an entirely out-of-bounds boulder scatter must be inert";
    EXPECT_EQ(DECOR_BONES, w.decor.data[0]);

    ASSERT_TRUE(scatter_decor(d, 101u, 0, -1, -1, -1, -1, 1,
                              DECOR_PEBBLES, {ScatterGround::Grass}));
    EXPECT_EQ(original_grid, grid_bytes(w))
        << "an out-of-bounds decor scatter must not touch base terrain";
    EXPECT_EQ(DECOR_BONES, w.decor.data[0])
        << "an out-of-bounds decor scatter must not touch the decor plane";

    scatter_litter(d, 101u, 0, -1, -1, 0, 0, 1);
    const unsigned char litter = w.grid.data[0];
    EXPECT_GE(litter, PIX_JAGGED_GROUND_1);
    EXPECT_LE(litter, PIX_JAGGED_GROUND_4);
    EXPECT_EQ(DECOR_NONE, w.decor.data[0])
        << "a full-tile litter replacement clears prior decor";
}

// A boulder scatter over a rectangle that runs past every edge of the map
// dresses each cell of the map inside it (modulus 1 picks every cell, and
// nothing on open grass refuses one) and nothing else: the cells past the
// edge are skipped, not read through to the cells of another row.
TEST(MapgenScatters, a_boulder_scatter_past_the_maps_edges_dresses_exactly_the_cells_inside)
{
    GameWorld services(16u);
    StackDraft d(services);
    init_world(d, 1, 3, 3);
    const GameWorld& w = d.storey(0);
    const std::vector<unsigned char> original_grid = grid_bytes(w);

    scatter_boulders(d, 101u, 0, -1, -1, 3, 3, 1);
    EXPECT_EQ(original_grid, grid_bytes(w)) << "boulders on grass are decor";
    ASSERT_TRUE(w.decor.valid());
    ASSERT_EQ(3, w.decor.w);
    ASSERT_EQ(3, w.decor.h);
    for (int i = 0; i < 9; ++i)
    {
        const unsigned char rock = w.decor.data[static_cast<std::size_t>(i)];
        EXPECT_TRUE(rock >= DECOR_BOULDER_1 && rock <= DECOR_BOULDER_4)
            << "cell (" << i % 3 << ", " << i / 3 << ") holds decor " << static_cast<int>(rock);
    }

    // Each cell's rock is its own position's: the same cells scattered over
    // the map alone come out the same.
    StackDraft inside(services);
    init_world(inside, 1, 3, 3);
    scatter_boulders(inside, 101u, 0, 0, 0, 2, 2, 1);
    ASSERT_TRUE(inside.storey(0).decor.valid());
    EXPECT_TRUE(std::equal(w.decor.data.get(), w.decor.data.get() + 9,
                           inside.storey(0).decor.data.get()));
}

// --- paint_decor / scatter_decor rules. ----------------------------------------

TEST(MapgenDecor, paint_decor_refusals_and_lazy_plane)
{
    GameWorld w(4u);
    init_world(w, 10, 8);
    paint(w.grid, 2, 2, PIX_AIR);
    paint(w.grid, 4, 4, PIX_ZSTAIR_UP);

    EXPECT_FALSE(w.decor.valid()) << "plane must start absent";
    EXPECT_FALSE(paint_decor(w, 2, 2, DECOR_BOULDER_1)) << "over air";
    EXPECT_FALSE(paint_decor(w, 4, 4, DECOR_BOULDER_1)) << "over stair";
    EXPECT_FALSE(paint_decor(w, -1, 0, DECOR_BOULDER_1)) << "off grid";
    EXPECT_FALSE(paint_decor(w, 5, 5, DECOR_MAX)) << "id out of range";
    EXPECT_FALSE(w.decor.valid())
        << "refusals must not allocate the plane";

    EXPECT_TRUE(paint_decor(w, 6, 6, DECOR_BOULDER_2));
    ASSERT_TRUE(w.decor.valid());
    EXPECT_EQ(w.decor.data[6 + 6 * 10], DECOR_BOULDER_2);
    EXPECT_NE(w.grid.data[6 + 6 * 10], PIX_AIR)
        << "base byte must stay untouched";
}

TEST(MapgenDecor, scatter_decor_ambience_rules)
{
    GameWorld services(5u);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 1, 12, 10);
    GameWorld& w = d.storey(0);
    paint(w.grid, 3, 3, PIX_DIRT_1);
    walker* soldier = place_living(d, FAMILY_SOLDIER, 2, 0, 6, 6, 1);
    ASSERT_NE(soldier, nullptr);
    ASSERT_TRUE(paint_decor(d, 0, 2, 2, DECOR_BONES)); // hand-placed decor

    EXPECT_FALSE(scatter_decor(d, 11u, 0, 0, 0, 11, 9, 1, DECOR_TORCH1,
                               {ScatterGround::Grass}))
        << "blocking decor id must be refused";

    ASSERT_TRUE(scatter_decor(d, 11u, 0, 0, 0, 11, 9, 1, DECOR_PEBBLES,
                              {ScatterGround::Grass}));
    const PixieData& dec = w.decor;
    ASSERT_TRUE(dec.valid());
    EXPECT_EQ(dec.data[2 + 2 * 12], DECOR_BONES)
        << "hand-placed decor keeps its cell";
    EXPECT_EQ(dec.data[3 + 3 * 12], DECOR_NONE) << "dirt is not Grass class";
    EXPECT_EQ(dec.data[6 + 6 * 12], DECOR_NONE) << "entity cell skipped";
    EXPECT_EQ(dec.data[0 + 0 * 12], DECOR_PEBBLES)
        << "grass corner cell dressed at modulus 1";
}

TEST(MapgenDecor, every_scatter_ground_class_accepts_its_interior_tile)
{
    struct GroundCase
    {
        ScatterGround ground;
        unsigned char tile;
        const char* label;
    };
    const std::array<GroundCase, 11> cases = {{
        {ScatterGround::Grass, PIX_GRASS4, "grass"},
        {ScatterGround::LightGrass, PIX_GRASS_LIGHT_1, "light grass"},
        {ScatterGround::DarkGrass, PIX_GRASS_DARK_4, "dark grass"},
        {ScatterGround::Dirt, PIX_DIRT_1, "dirt"},
        {ScatterGround::DarkDirt, PIX_DIRT_DARK_1, "dark dirt"},
        {ScatterGround::Snow, PIX_SNOW2, "snow"},
        {ScatterGround::Marsh, PIX_MARSH2, "marsh"},
        {ScatterGround::Ash, PIX_ASH2, "ash"},
        {ScatterGround::Path, PIX_PATH_4, "path"},
        {ScatterGround::Pavement, PIX_PAVEMENT3, "pavement"},
        {ScatterGround::Cobble, PIX_COBBLE_4, "cobble"},
    }};

    GameWorld services(17u);
    StackDraft d(services);
    init_world(d, 1, static_cast<int>(cases.size()), 1);
    GameWorld& w = d.storey(0);
    for (std::size_t x = 0; x < cases.size(); ++x)
        paint(w.grid, static_cast<int>(x), 0, cases[x].tile);

    for (std::size_t x = 0; x < cases.size(); ++x)
    {
        ASSERT_TRUE(scatter_decor(d, 202u, 0, static_cast<int>(x), 0,
                                  static_cast<int>(x), 0, 1, DECOR_PEBBLES,
                                  {cases[x].ground}))
            << cases[x].label;
    }

    const PixieData& decor = w.decor;
    ASSERT_TRUE(decor.valid());
    for (std::size_t x = 0; x < cases.size(); ++x)
        EXPECT_EQ(DECOR_PEBBLES, decor.data[x]) << cases[x].label;
}

// --- Audits: footing. -----------------------------------------------------------

TEST(MapgenAudits, footing_pass_and_fail)
{
    GameWorld w(6u);
    init_world(w, 12, 10);
    wire_entity_services(w);
    place_start(w, 2, 2);
    walker* grounded = place_living(w, FAMILY_SOLDIER, 2, 6, 6, 1);
    ASSERT_NE(grounded, nullptr);
    EXPECT_TRUE(audit_footing(w).empty())
        << join_errors(audit_footing(w));

    // A ground troop on water: impassable footing.
    walker* wet = place_living(w, FAMILY_SOLDIER, 2, 8, 8, 1);
    ASSERT_NE(wet, nullptr);
    paint(w.grid, 8, 8, PIX_WATER1);
    {
        const auto errors = audit_footing(w);
        EXPECT_TRUE(any_error_contains(errors, "impassable ground"))
            << join_errors(errors);
    }
    paint(w.grid, 8, 8, PIX_GRASS1);
    EXPECT_TRUE(audit_footing(w).empty());

    // Assert the specialized authoring diagnostic in addition to the generic
    // passability failure. Use the footprint centre, exactly as the audit does.
    const int grounded_tx =
        (grounded->xpos() + grounded->sizex() / 2) / GRID_SIZE;
    const int grounded_ty =
        (grounded->ypos() + grounded->sizey() / 2) / GRID_SIZE;
    ASSERT_TRUE(paint_decor(w, grounded_tx, grounded_ty, DECOR_TORCH1));
    {
        const auto errors = audit_footing(w);
        const std::string expected =
            "ground unit family " + std::to_string(FAMILY_SOLDIER) +
            " at tile (" + std::to_string(grounded_tx) + ", " +
            std::to_string(grounded_ty) +
            ") level 0 spawns on blocking decor " +
            std::to_string(DECOR_TORCH1);
        EXPECT_TRUE(any_error_contains(errors, expected))
            << join_errors(errors);
    }
    ASSERT_TRUE(paint_decor(w, grounded_tx, grounded_ty, DECOR_NONE));
    EXPECT_TRUE(audit_footing(w).empty());

    // A ground troop over an air hole: air-spawn violation.
    paint(w.grid, 7, 4, PIX_AIR);
    walker* faller = place_living(w, FAMILY_SOLDIER, 2, 7, 4, 1);
    ASSERT_NE(faller, nullptr);
    {
        const auto errors = audit_footing(w);
        EXPECT_TRUE(any_error_contains(errors, "(7, 4) level 0 spawns over air"))
            << join_errors(errors);
    }
}

// --- Audits: stairs. -------------------------------------------------------------

TEST(MapgenAudits, stair_alignment_and_clearance)
{
    HandMission m = hand_mission(0);
    GameWorld& w = *m.root;
    GameWorld& lower = *m.lower;

    // No stairs at all: boundary check fails, opt-out passes.
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "no aligned stair pair"));
    EXPECT_TRUE(audit_stairs(w, false).empty());

    paint(lower.grid, 5, 5, PIX_ZSTAIR_UP);
    paint(w.grid, 5, 5, PIX_ZSTAIR_DOWN);
    EXPECT_TRUE(audit_stairs(w, true).empty())
        << join_errors(audit_stairs(w, true));

    // An UP with no aligned DOWN does not satisfy the boundary.
    paint(w.grid, 5, 5, PIX_GRASS1);
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "no aligned stair pair"));
    paint(w.grid, 5, 5, PIX_ZSTAIR_DOWN);

    // An ACT_GUARD post on an arrival cell seals the staircase.
    walker* guard_post = nullptr;
    {
        CurrentWorld at(lower);
        guard_post = place_living(lower, FAMILY_SOLDIER, 2, 5, 4, 1, /*guard=*/true);
    }
    ASSERT_NE(guard_post, nullptr);
    {
        const auto errors = audit_stairs(w, true);
        EXPECT_TRUE(any_error_contains(errors, "ACT_GUARD post"))
            << join_errors(errors);
        EXPECT_TRUE(any_error_contains(errors, "seal the staircase"));
    }
    guard_post->set_act_type(ACT_RANDOM); // roamers are fine
    EXPECT_TRUE(audit_stairs(w, true).empty())
        << join_errors(audit_stairs(w, true));

    // ...but not on the stair itself, in either level: the stair would carry
    // it off at once.
    const short post_x = guard_post->xpos();
    const short post_y = guard_post->ypos();
    {
        CurrentWorld at(lower);
        guard_post->setxy(post_x, static_cast<short>(post_y + GRID_SIZE));
    }
    EXPECT_TRUE(any_error_contains(
        audit_stairs(w, true), "living family " + std::to_string(FAMILY_SOLDIER) +
                                   " placed on stair cell (5, 5) level 51 would be carried off it"))
        << join_errors(audit_stairs(w, true));
    walker* upstairs = nullptr;
    {
        CurrentWorld at(w);
        upstairs = place_living(w, FAMILY_SOLDIER, 2, 5, 5, 1);
    }
    ASSERT_NE(upstairs, nullptr);
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "placed on stair cell (5, 5) level 50 would be carried off it"))
        << join_errors(audit_stairs(w, true));
    upstairs->set_dead(1);  // a corpse stays where it lies
    {
        CurrentWorld at(lower);
        guard_post->setxy(post_x, post_y);
    }
    EXPECT_TRUE(audit_stairs(w, true).empty())
        << join_errors(audit_stairs(w, true));

    // Blocking decor on an arrival cell (either level of the pair).
    ASSERT_TRUE(paint_decor(w, 4, 5, DECOR_BOULDER_1));
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true), "blocking decor"));
}

TEST(MapgenAudits, invalid_level_grids_are_reported_or_safely_skipped)
{
    HandMission m = hand_mission(0);
    GameWorld& w = *m.root;
    w.grid.free();

    const auto required = audit_stairs(w, true);
    ASSERT_EQ(1u, required.size());
    EXPECT_EQ("stairs: invalid grid on level boundary 51<->50",
              required.front());
    EXPECT_TRUE(audit_stairs(w, false).empty())
        << "the optional stair audit must skip an invalid boundary";
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << "fall-line scanning must skip an invalid upper level";
}

// --- Standability primitives: out-of-grid coordinates. ------------------------

// cell_is_fall_landing must reject negative tiles the same way its sibling
// cell_standable does. A negative tx still produces an IN-RANGE linear index
// (tx + ty * w wraps onto the previous row), so an unguarded probe silently
// answers for a cell on the wrong row instead of answering "off the grid";
// a negative ty indexes before the allocation outright. Every caller today
// filters negatives before probing (builders.cpp scatter_base_tiles /
// scatter_boulders both `continue` on x < 0 || y < 0 first), so this is a
// guard against the next caller, not a behavior change for the current ones.
TEST(MapgenBuilders, fall_landing_rejects_out_of_grid_tiles)
{
    GameWorld services(31u);
    StackDraft w(services);
    init_world(w, 2, 10, 8);
    // Storey 1: an air field with a single standable grass cell on the left
    // edge at (0, 3). Any air cell 8-adjacent to it is a fall entry, so the
    // storey-0 cell beneath is a fall landing.
    paint_rect(w.grid(1), 0, 0, 9, 7, PIX_AIR);
    paint(w.grid(1), 0, 3, PIX_GRASS1);

    // Good input is unchanged: (1, 3) sits under an air cell whose neighbor
    // (0, 3) is standable -> a landing; (5, 5) is under air with no standable
    // neighbor -> not a landing.
    EXPECT_TRUE(cell_is_fall_landing(w, 0, 1, 3));
    EXPECT_FALSE(cell_is_fall_landing(w, 0, 5, 5));

    // tx = -1 with ty = 3 computes index (-1 + 3 * 10) = 29, an in-range byte
    // belonging to tile (9, 2) — air — and the 8-neighborhood of (-1, 3)
    // includes the standable (0, 3). Unguarded, that answers TRUE for a tile
    // that is not on the map at all.
    EXPECT_FALSE(cell_is_fall_landing(w, 0, -1, 3))
        << "negative tx must be rejected, not wrapped onto the previous row";
    // ty < 0 indexes before the grid allocation (an out-of-bounds read the
    // sanitizer build traps).
    EXPECT_FALSE(cell_is_fall_landing(w, 0, 3, -1));
    EXPECT_FALSE(cell_is_fall_landing(w, 0, -4, -7));

    // The sibling primitive has always rejected these; the pair must agree.
    EXPECT_FALSE(cell_standable(w, 1, -1, 3));
    EXPECT_FALSE(cell_standable(w, 1, 3, -1));
    EXPECT_TRUE(cell_standable(w, 1, 0, 3));
}

// --- Audits: fall lines + depth. ----------------------------------------------

TEST(MapgenAudits, fall_line_landing_and_pit)
{
    HandMission m = hand_mission(0);
    GameWorld& w = *m.root;
    GameWorld& lower = *m.lower;
    // The upper level: a grass patch in an air field; every border air cell
    // is a legal fall entry landing on the lower level's grass.
    paint_rect(w.grid, 0, 0, 9, 7, PIX_AIR);
    paint_rect(w.grid, 2, 2, 4, 4, PIX_GRASS1);
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << join_errors(audit_fall_lines(w, 4));

    // Water under one fall entry: blocked landing.
    paint(lower.grid, 5, 3, PIX_WATER1);
    {
        const auto errors = audit_fall_lines(w, 4);
        ASSERT_EQ(errors.size(), 1u) << join_errors(errors);
        EXPECT_TRUE(any_error_contains(errors, "lands on impassable ground of level 51"));
    }

    // A pit column (air all the way past the bottom level) is a designed
    // death, not an audit failure.
    paint(lower.grid, 5, 3, PIX_AIR);
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << join_errors(audit_fall_lines(w, 4));
}

TEST(MapgenAudits, fall_depth_budget)
{
    GameWorld services(10u);
    StackDraft d(services);
    init_world(d, 6, 6, 6);
    // Storeys 1..4 pure air (no standable adjacency: not entries), storey 5
    // grass with one hole: a 5-story drop to storey 0.
    for (int k = 1; k <= 4; ++k)
        paint_rect(d.grid(k), 0, 0, 5, 5, PIX_AIR);
    paint(d.grid(5), 3, 3, PIX_AIR);
    const std::unique_ptr<GameWorld> root = stack_mission(d);
    ASSERT_EQ(6, og::mission::level_count(*root));

    {
        const auto errors = audit_fall_lines(*root, 4);
        ASSERT_EQ(errors.size(), 1u) << join_errors(errors);
        EXPECT_TRUE(any_error_contains(errors, "(3, 3) level 105 drops 5 stories to level 100"))
            << join_errors(errors);
    }
    EXPECT_TRUE(audit_fall_lines(*root, 5).empty())
        << join_errors(audit_fall_lines(*root, 5));
}

// --- Audits: reachability. -------------------------------------------------------

TEST(MapgenAudits, reachability_pass_fail_and_probe_hygiene)
{
    GameWorld w(12u);
    init_world(w, 20, 14);
    wire_entity_services(w);
    // A wall column splits the map; the lead marker is west, foe and exit
    // east.
    paint_rect(w.grid, 10, 0, 10, 13, PIX_H_WALL1);
    place_start(w, 2, 2);
    place_living(w, FAMILY_SOLDIER, 2, 15, 5, 1);
    place_exit(w, 16, 8, 701);

    const std::size_t obs_before = w.oblist.size();
    const std::size_t fx_before = w.fxlist.size();
    {
        const auto errors = audit_reachability(w);
        EXPECT_TRUE(any_error_contains(errors, "unreachable"))
            << join_errors(errors);
        EXPECT_GE(errors.size(), 2u)
            << "both the foe and the exit are sealed away:\n"
            << join_errors(errors);
    }
    EXPECT_EQ(w.oblist.size(), obs_before)
        << "the audit probe leaked into the oblist";
    EXPECT_EQ(w.fxlist.size(), fx_before);

    // Carve a gap: everything reachable.
    paint(w.grid, 10, 7, PIX_GRASS1);
    EXPECT_TRUE(audit_reachability(w).empty())
        << join_errors(audit_reachability(w));
    EXPECT_EQ(w.oblist.size(), obs_before);

    // Flyers are exempt: a ghost re-sealed behind the wall is fine.
    paint(w.grid, 10, 7, PIX_H_WALL1);
    walker* ghost = place_living(w, FAMILY_GHOST, 2, 17, 11, 1);
    ASSERT_NE(ghost, nullptr);
    ASSERT_TRUE(ghost->stats()->query_bit_flags(BIT_FLYING));
    paint(w.grid, 10, 7, PIX_GRASS1);
    EXPECT_TRUE(audit_reachability(w).empty())
        << join_errors(audit_reachability(w));
}

TEST(MapgenAudits, reachability_requires_lead_marker)
{
    GameWorld w(13u);
    init_world(w, 10, 8);
    wire_entity_services(w);
    place_living(w, FAMILY_SOLDIER, 2, 5, 5, 1);
    const auto errors = audit_reachability(w);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_TRUE(any_error_contains(errors, "lead start marker"));
}

TEST(MapgenAudits, reachability_reports_probe_creation_failure_and_restores_context)
{
    GameWorld w(19u);
    init_world(w, 10, 8);
    wire_entity_services(w);
    place_start(w, 2, 2);
    ASSERT_FALSE(w.oblist.empty());
    ASSERT_NE(nullptr, w.myobmap);
    ASSERT_NE(nullptr, current_game);

    const std::vector<EntityRow> entities_before = entity_rows(w);
    const int living_before = w.living_count;
    GameWorld* const ambient_world = current_game->world;
    w.entity_factory = nullptr;

    const auto errors = audit_reachability(w);
    GameWorld* const observed_world = current_game->world;
    current_game->world = ambient_world;

    ASSERT_EQ(1u, errors.size());
    EXPECT_EQ("reachability: could not seed the probe", errors.front());
    EXPECT_EQ(entities_before, entity_rows(w));
    EXPECT_EQ(living_before, w.living_count);
    EXPECT_EQ(ambient_world, observed_world)
        << "the failed-probe path must restore the ambient context world";
}

TEST(MapgenAudits, colocated_goal_skips_pathfinding_without_leaking_probe)
{
    GameWorld w(20u);
    init_world(w, 10, 8);
    wire_entity_services(w);
    place_start(w, 3, 3);
    ASSERT_FALSE(w.oblist.empty());
    walker* const lead = w.oblist.front().get();
    place_exit(w, 3, 3, 701);
    ASSERT_FALSE(w.fxlist.empty());
    walker* const colocated_exit = w.fxlist.front().get();
    ASSERT_EQ(lead->xpos(), colocated_exit->xpos());
    ASSERT_EQ(lead->ypos(), colocated_exit->ypos());
    ASSERT_NE(nullptr, current_game);

    const std::vector<EntityRow> entities_before = entity_rows(w);
    const int living_before = w.living_count;
    GameWorld* const ambient_world = current_game->world;

    const auto errors = audit_reachability(w);
    GameWorld* const observed_world = current_game->world;
    current_game->world = ambient_world;

    EXPECT_TRUE(errors.empty()) << join_errors(errors);
    EXPECT_EQ(entities_before, entity_rows(w))
        << "the reachability probe changed the authored entity list";
    EXPECT_EQ(living_before, w.living_count)
        << "probe cleanup must restore the living count";
    EXPECT_EQ(ambient_world, observed_world)
        << "the normal path must restore the ambient context world";
}

// The GO-time execution pattern (tower spec D8/§5.6): no gameplay context
// is installed while generating, so the generator wraps the audits in a
// GameplayContextGuard over a scratch context. The guard's non-reentrancy
// assert is satisfied because generation runs outside any installed
// context; here we simulate that window by clearing the ambient test
// context around the guarded audit.
TEST(MapgenAudits, gameplay_context_guard_smoke)
{
    GameWorld services(14u);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 2, 16, 12);
    stair_pair(d, 0, 8, 6);
    place_start(d, 0, 2, 2);
    place_living(d, FAMILY_SOLDIER, 2, 0, 12, 9, 1);
    place_living(d, FAMILY_SOLDIER, 2, 1, 8, 5, 1);
    place_exit(d, 1, 3, 3, 701);
    const std::unique_ptr<GameWorld> root = stack_mission(d);
    GameWorld& w = *root;

    GameplayContext* const ambient = current_game;
    current_game = nullptr; // the GO-time window: nothing installed
    {
        GameplayContext scratch{};
        scratch.world = &w;
        GameplayContextGuard guard(&scratch);
        ASSERT_EQ(current_game, &scratch);
        const auto errors = audit_reachability(w);
        EXPECT_TRUE(errors.empty()) << join_errors(errors);
        EXPECT_EQ(current_game->world, &w)
            << "the audit must restore the context's world pointer";
    }
    EXPECT_EQ(current_game, nullptr) << "guard must restore the prior state";
    current_game = ambient;
}

// --- Audits: generator spawn egress. ------------------------------------------

// Wall a rectangle of the level's grid (the alcove shells below).
void wall_rect(GameWorld& w, int x0, int y0, int x1, int y1)
{
    paint_rect(w.grid, x0, y0, x1, y1, PIX_H_WALL1);
}

TEST(MapgenSpawnExits, candidate_offsets_match_the_engine)
{
    // Pure arithmetic pin of walker::fire()'s eight setxy() arms.
    const auto exits = generator_spawn_exits(100, 200, 32, 58, 16, 12);
    EXPECT_EQ(100 + 32 + 1, exits[0].x); // RIGHT
    EXPECT_EQ(200 + (58 - 12) / 2, exits[0].y);
    EXPECT_EQ(100 - 16 - 1, exits[1].x); // LEFT
    EXPECT_EQ(200 + (58 - 12) / 2, exits[1].y);
    EXPECT_EQ(100 + (32 - 16) / 2, exits[2].x); // DOWN
    EXPECT_EQ(200 + 58 + 1, exits[2].y);
    EXPECT_EQ(100 + (32 - 16) / 2, exits[3].x); // UP
    EXPECT_EQ(200 - 12 - 1, exits[3].y);
    EXPECT_EQ(exits[0].x, exits[4].x); // UP_RIGHT
    EXPECT_EQ(exits[3].y, exits[4].y);
    EXPECT_EQ(exits[1].x, exits[5].x); // UP_LEFT
    EXPECT_EQ(exits[3].y, exits[5].y);
    EXPECT_EQ(exits[0].x, exits[6].x); // DOWN_RIGHT
    EXPECT_EQ(exits[2].y, exits[6].y);
    EXPECT_EQ(exits[1].x, exits[7].x); // DOWN_LEFT
    EXPECT_EQ(exits[2].y, exits[7].y);
}

// The pin that keeps the audit honest against future walker.cpp placement
// changes WITHOUT touching walker.cpp: drive a real generator through
// init_fire() in all eight directions and prove every position the engine
// actually materializes is one the audit predicts.
TEST(MapgenSpawnExits, engine_spawns_land_on_predicted_candidates)
{
    GameWorld w(31u);
    init_world(w, 30, 24);
    wire_entity_services(w);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 12, 10, 4);
    ASSERT_NE(nullptr, gen);
    ASSERT_GT(gen->sizex(), 0) << "the test loader must supply sprite dims";
    GameWorld* const ambient_world = current_game->world;
    current_game->world = &w;

    std::vector<std::pair<int, int>> predicted;
    walker* const size_probe =
        w.add_ob(Order::Living, static_cast<int>(gen->default_weapon()));
    ASSERT_NE(nullptr, size_probe);
    for (const SpawnExit& e :
         generator_spawn_exits(gen->xpos(), gen->ypos(), gen->sizex(),
                               gen->sizey(), size_probe->sizex(),
                               size_probe->sizey()))
        predicted.emplace_back(e.x, e.y);
    (void)w.remove_ob(size_probe);

    static constexpr int kDirs[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                                        {1, -1}, {-1, -1}, {1, 1}, {-1, 1}};
    std::vector<std::pair<int, int>> observed;
    for (const auto& dir : kDirs)
    {
        const std::size_t before = w.oblist.size();
        // init_fire() spends the first call turning/animating when the
        // generator is mid-walk cycle; three tries is plenty.
        for (int attempt = 0; attempt < 3 && w.oblist.size() == before;
             ++attempt)
        {
            gen->set_busy(0);
            gen->stats()->set_magicpoints(1000);
            // fire() reads the walker's OWN lastx/lasty, which is what
            // act_generate rolls before calling init_fire (walker.cpp
            // :1582-1586) — the arguments only steer the turn branch.
            gen->set_lastx(static_cast<float>(dir[0]));
            gen->set_lasty(static_cast<float>(dir[1]));
            (void)gen->init_fire(static_cast<short>(dir[0]),
                                 static_cast<short>(dir[1]));
        }
        ASSERT_GT(w.oblist.size(), before)
            << "no spawn for direction " << dir[0] << "," << dir[1];
        walker* const spawn = w.oblist.back().get();
        ASSERT_NE(nullptr, spawn);
        observed.emplace_back(spawn->xpos(), spawn->ypos());
        (void)w.remove_ob(spawn);
    }
    current_game->world = ambient_world;

    for (const auto& seen : observed)
    {
        EXPECT_NE(std::find(predicted.begin(), predicted.end(), seen),
                  predicted.end())
            << "engine spawned at (" << seen.first << ", " << seen.second
            << "), which generator_spawn_exits() does not predict";
    }
    // Every candidate is live: the eight directions cover the whole set.
    std::sort(observed.begin(), observed.end());
    observed.erase(std::unique(observed.begin(), observed.end()),
                   observed.end());
    std::sort(predicted.begin(), predicted.end());
    predicted.erase(std::unique(predicted.begin(), predicted.end()),
                    predicted.end());
    EXPECT_EQ(predicted, observed);
}

TEST(MapgenSpawnExits, sealed_alcove_reports_no_usable_exit)
{
    GameWorld w(32u);
    init_world(w, 24, 20);
    wire_entity_services(w);
    place_start(w, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 6, 6, 2);
    ASSERT_NE(nullptr, gen);
    // A wall ring flush against the 32x32 body: every one of the eight
    // engine positions is inside masonry.
    wall_rect(w, 5, 5, 8, 5);
    wall_rect(w, 5, 8, 8, 8);
    wall_rect(w, 5, 5, 5, 8);
    wall_rect(w, 8, 5, 8, 8);

    const std::vector<EntityRow> before = entity_rows(w);
    const int living_before = w.living_count;
    GameWorld* const ambient_world = current_game->world;
    const auto errors = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;

    ASSERT_EQ(1u, errors.size()) << join_errors(errors);
    EXPECT_TRUE(any_error_contains(errors, "no usable spawn exit"))
        << join_errors(errors);
    EXPECT_TRUE(any_error_contains(errors, "at tile (6, 6)"))
        << join_errors(errors);
    EXPECT_EQ(before, entity_rows(w)) << "the audit leaked a spawn probe";
    EXPECT_EQ(living_before, w.living_count);
}

TEST(MapgenSpawnExits, sealed_room_cuts_every_exit_off_from_the_lead)
{
    GameWorld w(33u);
    init_world(w, 24, 20);
    wire_entity_services(w);
    place_start(w, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 10, 10, 2);
    ASSERT_NE(nullptr, gen);
    // A closed room with room to spare: spawns appear, none can walk out.
    wall_rect(w, 8, 8, 14, 8);
    wall_rect(w, 8, 14, 14, 14);
    wall_rect(w, 8, 8, 8, 14);
    wall_rect(w, 14, 8, 14, 14);

    GameWorld* const ambient_world = current_game->world;
    const auto errors = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;

    ASSERT_EQ(1u, errors.size()) << join_errors(errors);
    EXPECT_TRUE(
        any_error_contains(errors, "cut off from the lead start marker"))
        << join_errors(errors);

    // Knock a doorway through and the same map is clean.
    paint(w.grid, 8, 11, PIX_GRASS1);
    const auto fixed = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    EXPECT_TRUE(fixed.empty()) << join_errors(fixed);
}

TEST(MapgenSpawnExits, half_open_alcove_reports_the_pocket)
{
    GameWorld w(34u);
    init_world(w, 24, 20);
    wire_entity_services(w);
    place_start(w, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 5, 5, 2);
    ASSERT_NE(nullptr, gen);
    // The 32x32 body owns tiles 5..6 x 5..6. Leave the RIGHT group
    // (column 7, rows 5..6) open to the map and seal the DOWN group
    // (tiles 5..6, row 7) behind walls on three sides — the generator's own
    // body closes the fourth.
    wall_rect(w, 4, 4, 7, 4); // north
    wall_rect(w, 4, 4, 4, 8); // west
    wall_rect(w, 4, 8, 7, 8); // south
    paint(w.grid, 7, 7, PIX_H_WALL1); // seals the DOWN nook's east side

    GameWorld* const ambient_world = current_game->world;
    const auto errors = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;

    ASSERT_EQ(1u, errors.size()) << join_errors(errors);
    EXPECT_TRUE(any_error_contains(errors, "spawn pocket at ("))
        << join_errors(errors);
    EXPECT_TRUE(any_error_contains(errors, "at tile (5, 5)"))
        << join_errors(errors);

    // Open the nook's east side: the pocket joins the map and the level is
    // clean.
    paint(w.grid, 7, 7, PIX_GRASS1);
    const auto fixed = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    EXPECT_TRUE(fixed.empty()) << join_errors(fixed);
}

TEST(MapgenSpawnExits, open_ground_is_clean_and_leaves_the_lists_alone)
{
    GameWorld w(35u);
    init_world(w, 24, 20);
    wire_entity_services(w);
    place_start(w, 2, 2);
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 10, 10, 2));
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TREEHOUSE, 3, 16, 6, 2));

    const std::vector<EntityRow> before = entity_rows(w);
    const int living_before = w.living_count;
    GameWorld* const ambient_world = current_game->world;
    const auto errors = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;

    EXPECT_TRUE(errors.empty()) << join_errors(errors);
    EXPECT_EQ(before, entity_rows(w)) << "the audit leaked a spawn probe";
    EXPECT_EQ(living_before, w.living_count);
}

TEST(MapgenSpawnExits, generator_free_level_and_missing_lead_marker)
{
    {
        GameWorld w(36u);
        init_world(w, 12, 10);
        wire_entity_services(w);
        place_start(w, 2, 2);
        EXPECT_TRUE(audit_generator_spawn_exits(w).empty())
            << "a level with no generator has nothing to audit";
    }
    {
        GameWorld w(37u);
        init_world(w, 12, 10);
        wire_entity_services(w);
        ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 5, 5, 2));
        const auto errors = audit_generator_spawn_exits(w);
        ASSERT_EQ(1u, errors.size());
        EXPECT_TRUE(any_error_contains(errors, "lead start marker"))
            << join_errors(errors);
    }
}

TEST(MapgenSpawnExits, reports_probe_creation_failure_and_restores_context)
{
    GameWorld w(38u);
    init_world(w, 16, 12);
    wire_entity_services(w);
    place_start(w, 2, 2);
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 8, 6, 2));

    const std::vector<EntityRow> before = entity_rows(w);
    GameWorld* const ambient_world = current_game->world;
    w.entity_factory = nullptr;
    const auto errors = audit_generator_spawn_exits(w);
    GameWorld* const observed_world = current_game->world;
    current_game->world = ambient_world;

    ASSERT_EQ(1u, errors.size()) << join_errors(errors);
    EXPECT_TRUE(any_error_contains(errors, "could not seed the spawn probe"))
        << join_errors(errors);
    EXPECT_EQ(before, entity_rows(w));
    EXPECT_EQ(ambient_world, observed_world)
        << "the failed-probe path must restore the ambient context world";
}

// A stack of two levels: the flood takes the stair into the level above, so
// a generator one level up is judged against the crew's real walking map.
TEST(MapgenSpawnExits, a_stair_joins_the_levels)
{
    GameWorld services(39u);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 2, 16, 12);
    stair_pair(d, 0, 8, 6);
    place_start(d, 0, 2, 2);
    ASSERT_NE(nullptr, place_generator(d, FAMILY_TENT, 3, 1, 4, 4, 2));
    const std::unique_ptr<GameWorld> root = stack_mission(d);
    GameWorld& w = *root;
    GameWorld& upper = *og::mission::level_at(w, 1);

    GameWorld* const ambient_world = current_game->world;
    const auto with_stair = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    EXPECT_TRUE(with_stair.empty()) << join_errors(with_stair);

    // Remove the staircase: the upper level is now its own island and its
    // generator's spawns can never reach the crew.
    paint(w.grid, 8, 6, PIX_GRASS1);
    paint(upper.grid, 8, 6, PIX_GRASS1);
    const auto without_stair = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    ASSERT_EQ(1u, without_stair.size()) << join_errors(without_stair);
    EXPECT_TRUE(any_error_contains(without_stair,
                                   "cut off from the lead start marker"))
        << join_errors(without_stair);
}

// The spawn-exit audit treats another generator's BODY as solid: a
// generator walled in on three sides whose only open side is filled by a
// neighbouring generator has no usable exit and is reported. Without the
// neighbour (the paired control) the same opening is a working exit and the
// map is clean.
TEST(MapgenSpawnExits, neighbouring_generator_body_blocks_the_only_exit)
{
    for (const bool neighbour : {false, true})
    {
        GameWorld w(39u);
        init_world(w, 24, 20);
        wire_entity_services(w);
        place_start(w, 2, 2);
        ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 6, 6, 2));
        // The sealed-alcove ring, with its east side (column 8, rows 6..7)
        // left open.
        wall_rect(w, 5, 5, 8, 5);
        wall_rect(w, 5, 8, 8, 8);
        wall_rect(w, 5, 5, 5, 8);
        paint(w.grid, 8, 5, PIX_H_WALL1);
        paint(w.grid, 8, 8, PIX_H_WALL1);
        if (neighbour)
        {
            ASSERT_NE(nullptr,
                      place_generator(w, FAMILY_TENT, 3, 8, 6, 2));
        }

        GameWorld* const ambient_world = current_game->world;
        const auto errors = audit_generator_spawn_exits(w);
        current_game->world = ambient_world;

        std::vector<std::string> sealed;
        for (const std::string& e : errors)
            if (e.find("at tile (6, 6)") != std::string::npos)
                sealed.push_back(e);
        if (neighbour)
        {
            ASSERT_EQ(1u, sealed.size()) << join_errors(errors);
            EXPECT_NE(std::string::npos,
                      sealed.front().find("no usable spawn exit"))
                << join_errors(errors);
        }
        else
        {
            EXPECT_TRUE(errors.empty()) << join_errors(errors);
        }
    }
}

} // namespace

// CONTRACT test — scatter_decor contract: modulus 0 scatters nothing. The
// product's only callers (tower_floor_gen.cpp, the four dressing passes)
// pass literal moduli 19/23/27/29, so a non-positive modulus is a builder
// contract input, not a product state: the pass is disabled, succeeds, and
// leaves the decor plane unallocated. Control: modulus 1 dresses every
// eligible cell of the same storey.
TEST(MapgenDecor, scatter_decor_contract_modulus_zero_scatters_nothing)
{
    GameWorld services(23u);
    StackDraft d(services);
    init_world(d, 1, 12, 10);
    const GameWorld& w = d.storey(0);

    EXPECT_TRUE(scatter_decor(d, 11u, 0, 0, 0, 11, 9, 0, DECOR_PEBBLES,
                              {ScatterGround::Grass}))
        << "a disabled scatter still reports success";
    EXPECT_FALSE(w.decor.valid())
        << "modulus 0 must not allocate or dress the decor plane";

    ASSERT_TRUE(scatter_decor(d, 11u, 0, 0, 0, 11, 9, 1, DECOR_PEBBLES,
                              {ScatterGround::Grass}));
    const PixieData& dec = w.decor;
    ASSERT_TRUE(dec.valid());
    int dressed = 0;
    for (int i = 0; i < dec.w * dec.h; ++i)
        if (dec.data[static_cast<std::size_t>(i)] == DECOR_PEBBLES)
            ++dressed;
    EXPECT_EQ(12 * 10, dressed)
        << "control: modulus 1 dresses every cell of the all-grass 12x10 world";
}

// --- A stack built level by level (StackDraft). ---------------------------------

TEST(MapgenStackDraft, an_entity_placed_in_a_storey_stands_on_that_levels_map)
{
    GameWorld services(5u);
    wire_entity_services(services);
    StackDraft d(services);
    init_world(d, 3, 10, 8);
    GameWorld* const ambient = current_game->world;

    walker* elf = place(d, Order::Living, FAMILY_ELF, 1, 2, 4, 4);
    ASSERT_NE(nullptr, elf);
    EXPECT_EQ(ambient, current_game->world) << "the current world is put back";
    EXPECT_TRUE(d.storey(2).myobmap->walker_to_pos.contains(elf));
    EXPECT_FALSE(d.storey(0).myobmap->walker_to_pos.contains(elf));
    EXPECT_FALSE(d.storey(1).myobmap->walker_to_pos.contains(elf));
    EXPECT_EQ(&d.storey(2), elf->owning_world());
}

TEST(MapgenStackDraft, handing_the_storeys_over_gives_each_level_its_own_stream)
{
    GameWorld services(9u);
    services.rng_.state_ = 4242u;
    StackDraft d(services);
    init_world(d, 3, 6, 6);
    EXPECT_EQ(4242u, d.storey(0).rng_.state_) << "the stream starts where the services' stands";
    EXPECT_TRUE(d.storey(0).smoothers_in_sync());
    EXPECT_FALSE(d.storey(1).smoothers_in_sync()) << "drafting, every storey draws storey 0's";
    EXPECT_FALSE(d.storey(2).smoothers_in_sync());

    std::vector<std::unique_ptr<GameWorld>> storeys = d.take_storeys();
    ASSERT_EQ(3u, storeys.size());
    EXPECT_EQ(0, d.storey_count()) << "the draft is left with none";
    for (const auto& level : storeys)
        EXPECT_TRUE(level->smoothers_in_sync());
}

// --- The audits on a mission. -----------------------------------------------------

namespace {

// Three storeys with a failure for every audit: a walled pocket on the bottom
// storey (a soldier and a generator no one walks to), a fall from the middle
// storey onto water, a two-storey drop from the top, a guard on a stair's
// arrival cell, a ground soldier over air. The middle storey holds the start
// markers; stairs join each storey to the next.
void build_audit_stack(StackDraft& t)
{
    init_world(t, 3, 16, 12);
    paint_rect(t.grid(0), 11, 7, 15, 11, PIX_H_WALL1);
    paint_rect(t.grid(0), 12, 8, 14, 10, PIX_GRASS1);
    paint(t.grid(0), 5, 5, PIX_WATER1);
    paint(t.grid(1), 5, 5, PIX_AIR);
    paint(t.grid(1), 12, 3, PIX_AIR);
    paint(t.grid(2), 12, 3, PIX_AIR);
    stair_pair(t, 0, 3, 8);
    stair_pair(t, 1, 8, 8);

    place_start(t, 1, 2, 2);
    place_start(t, 1, 2, 4);
    place_living(t, FAMILY_SOLDIER, 2, 0, 13, 9, 1);
    place_generator(t, FAMILY_TENT, 2, 0, 12, 8, 1);
    place_living(t, FAMILY_ARCHER, 2, 2, 8, 7, 1, /*guard=*/true);
    place_living(t, FAMILY_SOLDIER, 2, 2, 12, 3, 1);
    place_exit(t, 2, 14, 2, 77);
}

struct Verdicts
{
    std::vector<std::string> footing;
    std::vector<std::string> stairs;
    std::vector<std::string> falls;
    std::vector<std::string> reach;
    std::vector<std::string> spawns;
};

Verdicts audit_all(GameWorld& w)
{
    return {audit_footing(w), audit_stairs(w, true), audit_fall_lines(w, 1),
            audit_reachability(w), audit_generator_spawn_exits(w)};
}

} // namespace

TEST(MapgenMissionAudits, a_stack_made_a_mission_is_audited_level_by_level)
{
    GameWorld services(31u);
    wire_entity_services(services);
    StackDraft d(services);
    build_audit_stack(d);
    std::unique_ptr<GameWorld> root = og::mission::assemble_stack(
        d.take_storeys(), 600, [](int k) { return 7000 + k; });
    ASSERT_EQ(3, og::mission::level_count(*root));
    ASSERT_EQ(600, root->id) << "the middle storey holds the markers";
    const std::array<int, 3> ids{7001, 600, 7002};
    std::vector<std::size_t> held;
    for (int i = 0; i < 3; ++i)
        held.push_back(og::mission::level_at(*root, i)->oblist.size());
    const Verdicts levels = audit_all(*root);

    // Every audit finds its failure, in the level the storey became.
    ASSERT_EQ(ids[1], og::mission::level_at(*root, 0)->id);
    EXPECT_TRUE(any_error_contains(levels.footing, std::format("level {} spawns over air", ids[2])))
        << join_errors(levels.footing);
    EXPECT_TRUE(any_error_contains(levels.falls, std::format("(5, 5) level {} lands on impassable "
                                                             "ground of level {}",
                                                             ids[1], ids[0])))
        << join_errors(levels.falls);
    EXPECT_TRUE(any_error_contains(levels.falls, std::format("(12, 3) level {} drops 2 stories to "
                                                             "level {}",
                                                             ids[2], ids[0])))
        << join_errors(levels.falls);
    EXPECT_TRUE(any_error_contains(levels.stairs,
                                   std::format("(8, 7) level {} would seal the staircase", ids[2])))
        << join_errors(levels.stairs);
    EXPECT_TRUE(any_error_contains(levels.reach,
                                   std::format("at tile (13, 9) level {} is unreachable", ids[0])))
        << join_errors(levels.reach);
    EXPECT_FALSE(any_error_contains(levels.reach, "at tile (14, 2)"))
        << "the exit up the stairs is reachable";
    EXPECT_TRUE(any_error_contains(levels.spawns, std::format("at tile (12, 8) level {}", ids[0])))
        << join_errors(levels.spawns);

    // The walk leaves no probe behind in any level.
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(held[static_cast<std::size_t>(i)], og::mission::level_at(*root, i)->oblist.size())
            << "level " << og::mission::level_at(*root, i)->id;
}

TEST(MapgenMissionAudits, the_audits_follow_a_links_offset_and_name_levels)
{
    // The lower level: a wall down column 4 splits it; its UP stair at (3, 5)
    // lies under the upper level's DOWN stair at (5, 5) (offset 2).
    HandMission m = hand_mission(-2);
    GameWorld& upper = *m.root;
    GameWorld& lower = *m.lower;
    paint_rect(lower.grid, 4, 0, 4, 9, PIX_H_WALL1);
    paint(lower.grid, 3, 5, PIX_ZSTAIR_UP);
    paint(upper.grid, 5, 5, PIX_ZSTAIR_DOWN);
    paint(upper.grid, 8, 2, PIX_AIR);
    paint(lower.grid, 6, 2, PIX_WATER1);
    {
        CurrentWorld at(upper);
        place_start(upper, 1, 1);
        place_living(upper, FAMILY_ARCHER, 2, 5, 4, 1, /*guard=*/true);
    }
    {
        CurrentWorld at(lower);
        place_living(lower, FAMILY_SOLDIER, 2, 1, 8, 1);
    }

    const std::vector<std::string> stairs = audit_stairs(upper, true);
    EXPECT_FALSE(any_error_contains(stairs, "no aligned stair pair")) << join_errors(stairs);
    EXPECT_TRUE(any_error_contains(stairs, "(5, 4) level 50 would seal the staircase"))
        << "the arrival cells over the lower stair, at the offset: " << join_errors(stairs);

    const std::vector<std::string> falls = audit_fall_lines(upper, 4);
    ASSERT_EQ(1u, falls.size()) << join_errors(falls);
    EXPECT_EQ("fall line at tile (8, 2) level 50 lands on impassable ground of level 51 "
              "(the level must not rely on the engine's landing nudge)",
              falls.front());

    const std::vector<std::string> reach = audit_reachability(upper);
    EXPECT_TRUE(reach.empty()) << "down the stair at the offset, onto the soldier's side: "
                               << join_errors(reach);

    // A DOWN stair two tiles east, over the far side of the wall, pairs
    // with nothing and leads where the soldier cannot be walked to.
    paint(upper.grid, 5, 5, PIX_GRASS1);
    paint(upper.grid, 7, 5, PIX_ZSTAIR_DOWN);
    EXPECT_TRUE(any_error_contains(audit_stairs(upper, true),
                                   "stairs: no aligned stair pair on level boundary 51<->50"));
    const std::vector<std::string> cut_off = audit_reachability(upper);
    ASSERT_EQ(1u, cut_off.size()) << join_errors(cut_off);
    EXPECT_NE(std::string::npos, cut_off.front().find("at tile (1, 8) level 51 is unreachable"));

    // A living placed on the lower level's stair, which leads up to the
    // upper level, is carried off it at once.
    {
        CurrentWorld at(lower);
        ASSERT_NE(nullptr, place_living(lower, FAMILY_SOLDIER, 2, 3, 5, 1));
    }
    EXPECT_TRUE(any_error_contains(audit_stairs(upper, true),
                                   "placed on stair cell (3, 5) level 51 would be carried off it"))
        << join_errors(audit_stairs(upper, true));
}

TEST(MapgenMissionAudits, the_walk_goes_through_an_exit_pad_into_another_level)
{
    HandMission m = hand_mission(0);
    GameWorld& entry = *m.root;
    GameWorld& other = *m.lower;
    // No stairs: only the pad leads from the entry to the other level.
    {
        CurrentWorld at(entry);
        place_start(entry, 1, 1);
        place_exit(entry, 8, 6, 51);
    }
    // A soldier walled in, which no walk reaches.
    paint_rect(other.grid, 0, 0, 2, 2, PIX_H_WALL1);
    paint(other.grid, 1, 1, PIX_GRASS1);
    {
        CurrentWorld at(other);
        place_living(other, FAMILY_SOLDIER, 2, 9, 8, 1);
        place_living(other, FAMILY_SOLDIER, 2, 1, 1, 1);
    }

    // A pad out of the mission leads nowhere the walk can follow: the other
    // level is never entered, and nothing in it is reachable.
    walker* pad = entry.fxlist.back().get();
    pad->stats()->set_level(77);
    const std::vector<std::string> unentered = audit_reachability(entry);
    ASSERT_EQ(2u, unentered.size()) << join_errors(unentered);
    EXPECT_TRUE(any_error_contains(unentered, "at tile (9, 8) level 51 is unreachable"));
    EXPECT_TRUE(any_error_contains(unentered, "at tile (1, 1) level 51 is unreachable"));
    pad->stats()->set_level(51);

    const std::vector<std::string> reach = audit_reachability(entry);
    ASSERT_EQ(1u, reach.size()) << join_errors(reach);
    EXPECT_NE(std::string::npos, reach.front().find("at tile (1, 1) level 51 is unreachable"))
        << join_errors(reach);
}

TEST(MapgenMissionAudits, the_spawn_exits_are_judged_through_an_exit_pad_as_the_walk_goes)
{
    HandMission m = hand_mission(0);
    GameWorld& entry = *m.root;
    GameWorld& other = *m.lower;
    // No stairs: only the pad leads from the entry to the other level, where
    // a tent stands on open ground.
    {
        CurrentWorld at(entry);
        place_start(entry, 1, 1);
        place_exit(entry, 8, 6, 51);
    }
    walker* gen = nullptr;
    {
        CurrentWorld at(other);
        gen = place_generator(other, FAMILY_TENT, 3, 2, 2, 2);
    }
    ASSERT_NE(nullptr, gen);
    const std::vector<EntityRow> entry_before = entity_rows(entry);
    const std::vector<EntityRow> other_before = entity_rows(other);
    GameWorld* const ambient = current_game->world;

    const std::vector<std::string> reach = audit_reachability(entry);
    EXPECT_TRUE(reach.empty()) << join_errors(reach);
    const std::vector<std::string> spawns = audit_generator_spawn_exits(entry);
    EXPECT_TRUE(spawns.empty()) << "the spawns walk to the pad and through it: "
                                << join_errors(spawns);
    EXPECT_EQ(ambient, current_game->world);
    EXPECT_EQ(entry_before, entity_rows(entry));
    EXPECT_EQ(other_before, entity_rows(other));

    // A pad out of the mission: neither audit gets into the other level.
    entry.fxlist.back()->stats()->set_level(77);
    const std::vector<std::string> unentered = audit_reachability(entry);
    ASSERT_EQ(1u, unentered.size()) << join_errors(unentered);
    EXPECT_NE(std::string::npos, unentered.front().find("at tile (2, 2) level 51 is unreachable"))
        << join_errors(unentered);
    const std::vector<std::string> cut_off = audit_generator_spawn_exits(entry);
    ASSERT_EQ(1u, cut_off.size()) << join_errors(cut_off);
    EXPECT_NE(std::string::npos,
              cut_off.front().find("at tile (2, 2) level 51: every spawn exit is cut off "
                                   "from the lead start marker"))
        << join_errors(cut_off);
}

// The walk follows a stair only to a level on its side of the stack and only
// onto ground it can land on: an up stair in the top level leads nowhere, and
// a down stair over a wall of the level below carries nobody down.
TEST(MapgenMissionAudits, the_walk_takes_a_stair_only_to_a_level_and_ground_it_can_land_on)
{
    HandMission m = hand_mission(0);
    GameWorld& upper = *m.root;
    GameWorld& lower = *m.lower;
    paint(upper.grid, 3, 3, PIX_ZSTAIR_UP);
    paint(upper.grid, 5, 5, PIX_ZSTAIR_DOWN);
    paint(lower.grid, 5, 5, PIX_H_WALL1);
    {
        CurrentWorld at(upper);
        place_start(upper, 1, 1);
    }
    {
        CurrentWorld at(lower);
        place_living(lower, FAMILY_SOLDIER, 2, 9, 8, 1);
    }

    const std::vector<std::string> walled = audit_reachability(upper);
    ASSERT_EQ(1u, walled.size()) << join_errors(walled);
    EXPECT_NE(std::string::npos, walled.front().find("at tile (9, 8) level 51 is unreachable"))
        << join_errors(walled);

    // Ground under the down stair: the walk goes down it, and the up stair
    // still leads nowhere.
    paint(lower.grid, 5, 5, PIX_GRASS1);
    const std::vector<std::string> landed = audit_reachability(upper);
    EXPECT_TRUE(landed.empty()) << join_errors(landed);
}

// A living whose centre stands past the edge of its level's map is on no
// stair: off the map the ground reads as grass. (The cell one past the end
// of row 2 is not the first cell of row 3, which here is a stair.)
TEST(MapgenMissionAudits, a_living_past_the_maps_edge_is_on_no_stair)
{
    HandMission m = hand_mission(0);
    GameWorld& upper = *m.root;
    GameWorld& lower = *m.lower;
    ASSERT_EQ(12, lower.grid.w);
    paint(lower.grid, 0, 3, PIX_ZSTAIR_UP);
    paint(upper.grid, 0, 3, PIX_ZSTAIR_DOWN);
    {
        CurrentWorld at(lower);
        walker* past = place_living(lower, FAMILY_SOLDIER, 2, 12, 2, 1);
        ASSERT_NE(nullptr, past);
        ASSERT_EQ(12, (past->xpos() + past->sizex() / 2) / GRID_SIZE);
        ASSERT_EQ(2, (past->ypos() + past->sizey() / 2) / GRID_SIZE);
        ASSERT_NE(nullptr, place_living(lower, FAMILY_SOLDIER, 2, 0, 3, 1));
    }

    const std::vector<std::string> stairs = audit_stairs(upper, true);
    EXPECT_TRUE(any_error_contains(stairs, "placed on stair cell (0, 3) level 51 would be carried off it"))
        << "control, the living on the stair: " << join_errors(stairs);
    EXPECT_FALSE(any_error_contains(stairs, "stair cell (12, 2)")) << join_errors(stairs);
}

// The spawns' walk through a pad and back through the pad that leads back
// seeds each landing once, and ends.
TEST(MapgenMissionAudits, the_spawn_walk_through_a_pad_and_its_pad_back_ends)
{
    HandMission m = hand_mission(0);
    GameWorld& entry = *m.root;
    GameWorld& other = *m.lower;
    {
        CurrentWorld at(entry);
        place_start(entry, 1, 1);
        place_exit(entry, 8, 6, 51);
    }
    {
        CurrentWorld at(other);
        place_exit(other, 3, 3, 50);
        ASSERT_NE(nullptr, place_generator(other, FAMILY_TENT, 3, 7, 2, 2));
    }

    const std::vector<std::string> spawns = audit_generator_spawn_exits(entry);
    EXPECT_TRUE(spawns.empty()) << "the spawns walk to the pad back and through it: "
                                << join_errors(spawns);

    // The entry level's pad lands on the pad back: walled in there, the walk
    // gets no further, and the tent's exits are cut off.
    paint_rect(other.grid, 2, 2, 4, 4, PIX_H_WALL1);
    paint(other.grid, 3, 3, PIX_GRASS1);
    const std::vector<std::string> walled = audit_generator_spawn_exits(entry);
    ASSERT_EQ(1u, walled.size()) << join_errors(walled);
    EXPECT_NE(std::string::npos,
              walled.front().find("at tile (7, 2) level 51: every spawn exit is cut off "
                                  "from the lead start marker"))
        << join_errors(walled);
}

TEST(MapgenMissionAudits, a_probe_that_cannot_be_made_in_a_level_fails_the_walk_and_leaves_the_mission_as_found)
{
    HandMission m = hand_mission(0);
    {
        CurrentWorld at(*m.root);
        place_start(*m.root, 1, 1);
        place_exit(*m.root, 8, 6, 1);
    }
    {
        CurrentWorld at(*m.lower);
        place_living(*m.lower, FAMILY_SOLDIER, 2, 9, 8, 1);
    }
    const std::vector<EntityRow> entry_before = entity_rows(*m.root);
    const std::vector<EntityRow> lower_before = entity_rows(*m.lower);
    const int entry_living = m.root->living_count;
    const int lower_living = m.lower->living_count;
    GameWorld* const ambient = current_game->world;

    // The entry level's probe is made; the other level's cannot be.
    m.lower->entity_factory = nullptr;
    const std::vector<std::string> errors = audit_reachability(*m.root);
    ASSERT_EQ(1u, errors.size()) << join_errors(errors);
    EXPECT_EQ("reachability: could not seed the probe", errors.front());
    EXPECT_EQ(entry_before, entity_rows(*m.root)) << "the probe made is erased again";
    EXPECT_EQ(lower_before, entity_rows(*m.lower));
    EXPECT_EQ(entry_living, m.root->living_count);
    EXPECT_EQ(lower_living, m.lower->living_count);
    EXPECT_EQ(ambient, current_game->world);
}
