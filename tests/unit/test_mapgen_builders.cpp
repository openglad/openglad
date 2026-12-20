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

// Snapshot a floor grid's bytes.
std::vector<unsigned char> grid_bytes(const GameWorld& w, int floor)
{
    const PixieData& g = w.grid_for_floor(floor);
    if (!g.valid())
        return {};
    return std::vector<unsigned char>(g.data.get(),
                                      g.data.get() + g.w * g.h);
}

// Snapshot the entity lists: (order, family, team, floor, x, y, level) in
// list order, oblist then fxlist.
using EntityRow = std::tuple<int, int, int, int, int, int, int>;
std::vector<EntityRow> entity_rows(const GameWorld& w)
{
    std::vector<EntityRow> rows;
    auto add = [&](walker* ob) {
        if (ob == nullptr)
            return;
        rows.emplace_back(static_cast<int>(ob->query_order()),
                          static_cast<int>(ob->family()),
                          static_cast<int>(ob->team_num()),
                          static_cast<int>(ob->floor()),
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
    GameWorld w(7u);
    init_world(w, 2, 10, 8);
    ASSERT_EQ(w.floor_count(), 2);
    ASSERT_TRUE(w.grid_for_floor(1).valid());
    EXPECT_EQ(w.pixmaxx, 10 * GRID_SIZE);
    EXPECT_EQ(w.pixmaxy, 8 * GRID_SIZE);

    stair_pair(w, 0, 4, 5);
    EXPECT_EQ(w.grid_for_floor(0).data[4 + 5 * 10], PIX_ZSTAIR_UP);
    EXPECT_EQ(w.grid_for_floor(1).data[4 + 5 * 10], PIX_ZSTAIR_DOWN);
}

// Fixed-seed scatter pin: exact bytes of a 12x8 grass field after
// scatter_litter(seed=0xC0FFEE, modulus=3). Pinned from the first
// implementation run; any change to position_hash or the scatter rules
// shows up here as a byte diff.
TEST(MapgenBuilders, scatter_litter_fixed_seed_byte_pin)
{
    GameWorld w(0u);
    init_world(w, 1, 12, 8);
    scatter_litter(w, 0xC0FFEEu, 0, 0, 0, 11, 7, 3);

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
    const std::vector<unsigned char> got = grid_bytes(w, 0);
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

// A small two-floor level exercising every builder family: paints, stairs,
// smoothing (world-RNG), placements and all three seeded scatters.
BuildSnapshot build_fixture(std::uint32_t seed)
{
    GameWorld w(seed);
    init_world(w, 2, 20, 14);
    wire_entity_services(w);
    paint_rect(w.grid_for_floor(0), 0, 0, 19, 0, PIX_H_WALL1);
    paint_rect(w.grid_for_floor(0), 14, 6, 17, 9, PIX_WATER1);
    paint_rect(w.grid_for_floor(1), 0, 0, 19, 13, PIX_AIR);
    paint_rect(w.grid_for_floor(1), 2, 2, 8, 6, PIX_GRASS1);
    stair_pair(w, 0, 3, 3);
    smooth_world(w);

    place_start(w, 0, 2, 10);
    place_start(w, 0, 4, 10);
    walker* foe = place_living(w, FAMILY_SOLDIER, 2, 0, 10, 10, 3);
    EXPECT_NE(foe, nullptr);
    place_living(w, FAMILY_ARCHER, 2, 1, 5, 4, 2, true);
    place_generator(w, FAMILY_TENT, 2, 0, 12, 3, 1);
    place_exit(w, 1, 7, 5, 701);

    scatter_litter(w, seed, 0, 0, 0, 19, 13, 5);
    scatter_boulders(w, seed, 0, 0, 0, 19, 13, 7);
    scatter_decor(w, seed, 0, 0, 0, 19, 13, 4, DECOR_PEBBLES,
                  {ScatterGround::Grass});

    BuildSnapshot snap;
    for (int f = 0; f < w.floor_count(); ++f)
        snap.grids.push_back(grid_bytes(w, f));
    snap.entities = entity_rows(w);
    return snap;
}

TEST(MapgenDeterminism, same_seed_identical_grids_and_entities)
{
    const BuildSnapshot a = build_fixture(20260712u);
    const BuildSnapshot b = build_fixture(20260712u);
    ASSERT_EQ(a.grids.size(), b.grids.size());
    for (std::size_t f = 0; f < a.grids.size(); ++f)
        EXPECT_EQ(a.grids[f], b.grids[f]) << "floor " << f;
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
        << "different seeds produced byte-identical grids on every floor";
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
    GameWorld w(3u);
    init_world(w, 2, 20, 14);
    wire_entity_services(w);
    stair_pair(w, 0, 5, 5);
    walker* soldier = place_living(w, FAMILY_SOLDIER, 2, 0, 10, 7, 1);
    ASSERT_NE(soldier, nullptr);

    // cell_near_entity: footprint cell, margin ring, and beyond.
    EXPECT_TRUE(cell_near_entity(w, 0, 10, 7, 0));
    EXPECT_TRUE(cell_near_entity(w, 0, 9, 6, 1));
    EXPECT_TRUE(cell_near_entity(w, 0, 11, 8, 1));
    EXPECT_FALSE(cell_near_entity(w, 0, 8, 7, 1));
    EXPECT_FALSE(cell_near_entity(w, 1, 10, 7, 1)) << "other floor is clear";

    // modulus 1 = every eligible cell: the scatter must still skip the
    // stair cell and the one-tile clearance ring around the soldier.
    scatter_litter(w, 99u, 0, 0, 0, 19, 13, 1);
    const PixieData& g = w.grid_for_floor(0);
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
    init_world(w, 1, 8, 6);
    wire_entity_services(w);

    // Team implies NOTHING: an allied-team (1) guard and an enemy-team
    // (2) guard both default to the wakeable ambush post. (An earlier
    // revision stamped hold-post on every team<=1 guard — the Westlands
    // allied-escort convention — which froze the Imaginations campaign's
    // team-1 enemy garrison into never-waking statues.)
    walker* allied =
        place_living(w, FAMILY_SOLDIER, 1, 0, 2, 2, 1, /*guard=*/true);
    walker* enemy =
        place_living(w, FAMILY_SOLDIER, 2, 0, 5, 2, 1, /*guard=*/true);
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
        place_living(w, FAMILY_SOLDIER, 1, 0, 2, 4, 1, /*guard=*/true,
                     /*hold_post=*/true);
    walker* enemy_sentry =
        place_living(w, FAMILY_SOLDIER, 2, 0, 5, 4, 1, /*guard=*/true,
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
    walker* roamer = place_living(w, FAMILY_SOLDIER, 1, 0, 6, 4, 1,
                                  /*guard=*/false, /*hold_post=*/true);
    ASSERT_NE(roamer, nullptr);
    EXPECT_NE(ACT_GUARD, roamer->act_type());
    EXPECT_FALSE(roamer->guard_hold_post())
        << "hold_post is a guard-post policy, not a free-standing flag";
}

TEST(MapgenScatters, invalid_bounds_modulus_zero_and_litter_decor_replacement)
{
    GameWorld w(16u);
    init_world(w, 1, 3, 3);
    ASSERT_TRUE(paint_decor(w, 0, 0, 0, DECOR_BONES));

    const std::vector<unsigned char> original_grid = grid_bytes(w, 0);
    scatter_boulders(w, 101u, 0, 0, 0, 2, 2, 0);
    EXPECT_EQ(original_grid, grid_bytes(w, 0))
        << "a disabled boulder scatter must not mutate base terrain";
    EXPECT_EQ(DECOR_BONES, w.decor_for_floor(0).data[0]);

    scatter_boulders(w, 101u, 0, -1, -1, -1, -1, 1);
    EXPECT_EQ(original_grid, grid_bytes(w, 0))
        << "an entirely out-of-bounds boulder scatter must be inert";
    EXPECT_EQ(DECOR_BONES, w.decor_for_floor(0).data[0]);

    ASSERT_TRUE(scatter_decor(w, 101u, 0, -1, -1, -1, -1, 1,
                              DECOR_PEBBLES, {ScatterGround::Grass}));
    EXPECT_EQ(original_grid, grid_bytes(w, 0))
        << "an out-of-bounds decor scatter must not touch base terrain";
    EXPECT_EQ(DECOR_BONES, w.decor_for_floor(0).data[0])
        << "an out-of-bounds decor scatter must not touch the decor plane";

    scatter_litter(w, 101u, 0, -1, -1, 0, 0, 1);
    const unsigned char litter = w.grid_for_floor(0).data[0];
    EXPECT_GE(litter, PIX_JAGGED_GROUND_1);
    EXPECT_LE(litter, PIX_JAGGED_GROUND_4);
    EXPECT_EQ(DECOR_NONE, w.decor_for_floor(0).data[0])
        << "a full-tile litter replacement clears prior decor";
}

// --- paint_decor / scatter_decor rules. ----------------------------------------

TEST(MapgenDecor, paint_decor_refusals_and_lazy_plane)
{
    GameWorld w(4u);
    init_world(w, 2, 10, 8);
    paint(w.grid_for_floor(0), 2, 2, PIX_AIR);
    stair_pair(w, 0, 4, 4);

    EXPECT_FALSE(w.decor_for_floor(0).valid()) << "plane must start absent";
    EXPECT_FALSE(paint_decor(w, 0, 2, 2, DECOR_BOULDER_1)) << "over air";
    EXPECT_FALSE(paint_decor(w, 0, 4, 4, DECOR_BOULDER_1)) << "over stair";
    EXPECT_FALSE(paint_decor(w, 0, -1, 0, DECOR_BOULDER_1)) << "off grid";
    EXPECT_FALSE(paint_decor(w, 0, 5, 5, DECOR_MAX)) << "id out of range";
    EXPECT_FALSE(w.decor_for_floor(0).valid())
        << "refusals must not allocate the plane";

    EXPECT_TRUE(paint_decor(w, 0, 6, 6, DECOR_BOULDER_2));
    ASSERT_TRUE(w.decor_for_floor(0).valid());
    EXPECT_EQ(w.decor_for_floor(0).data[6 + 6 * 10], DECOR_BOULDER_2);
    EXPECT_NE(w.grid_for_floor(0).data[6 + 6 * 10], PIX_AIR)
        << "base byte must stay untouched";
}

TEST(MapgenDecor, scatter_decor_ambience_rules)
{
    GameWorld w(5u);
    init_world(w, 1, 12, 10);
    wire_entity_services(w);
    paint(w.grid, 3, 3, PIX_DIRT_1);
    walker* soldier = place_living(w, FAMILY_SOLDIER, 2, 0, 6, 6, 1);
    ASSERT_NE(soldier, nullptr);
    ASSERT_TRUE(paint_decor(w, 0, 2, 2, DECOR_BONES)); // hand-placed decor

    EXPECT_FALSE(scatter_decor(w, 11u, 0, 0, 0, 11, 9, 1, DECOR_TORCH1,
                               {ScatterGround::Grass}))
        << "blocking decor id must be refused";

    ASSERT_TRUE(scatter_decor(w, 11u, 0, 0, 0, 11, 9, 1, DECOR_PEBBLES,
                              {ScatterGround::Grass}));
    const PixieData& dec = w.decor_for_floor(0);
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

    GameWorld w(17u);
    init_world(w, 1, static_cast<int>(cases.size()), 1);
    for (std::size_t x = 0; x < cases.size(); ++x)
        paint(w.grid, static_cast<int>(x), 0, cases[x].tile);

    for (std::size_t x = 0; x < cases.size(); ++x)
    {
        ASSERT_TRUE(scatter_decor(w, 202u, 0, static_cast<int>(x), 0,
                                  static_cast<int>(x), 0, 1, DECOR_PEBBLES,
                                  {cases[x].ground}))
            << cases[x].label;
    }

    const PixieData& decor = w.decor_for_floor(0);
    ASSERT_TRUE(decor.valid());
    for (std::size_t x = 0; x < cases.size(); ++x)
        EXPECT_EQ(DECOR_PEBBLES, decor.data[x]) << cases[x].label;
}

// --- Audits: footing. -----------------------------------------------------------

TEST(MapgenAudits, footing_pass_and_fail)
{
    GameWorld w(6u);
    init_world(w, 2, 12, 10);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    walker* grounded = place_living(w, FAMILY_SOLDIER, 2, 0, 6, 6, 1);
    ASSERT_NE(grounded, nullptr);
    EXPECT_TRUE(audit_footing(w).empty())
        << join_errors(audit_footing(w));

    // A ground troop on water: impassable footing.
    walker* wet = place_living(w, FAMILY_SOLDIER, 2, 0, 8, 8, 1);
    ASSERT_NE(wet, nullptr);
    paint(w.grid_for_floor(0), 8, 8, PIX_WATER1);
    {
        const auto errors = audit_footing(w);
        EXPECT_TRUE(any_error_contains(errors, "impassable ground"))
            << join_errors(errors);
    }
    paint(w.grid_for_floor(0), 8, 8, PIX_GRASS1);
    EXPECT_TRUE(audit_footing(w).empty());

    // Assert the specialized authoring diagnostic in addition to the generic
    // passability failure. Use the footprint centre, exactly as the audit does.
    const int grounded_tx =
        (grounded->xpos() + grounded->sizex() / 2) / GRID_SIZE;
    const int grounded_ty =
        (grounded->ypos() + grounded->sizey() / 2) / GRID_SIZE;
    ASSERT_TRUE(paint_decor(w, 0, grounded_tx, grounded_ty, DECOR_TORCH1));
    {
        const auto errors = audit_footing(w);
        const std::string expected =
            "ground unit family " + std::to_string(FAMILY_SOLDIER) +
            " at tile (" + std::to_string(grounded_tx) + ", " +
            std::to_string(grounded_ty) +
            ") floor 0 spawns on blocking decor " +
            std::to_string(DECOR_TORCH1);
        EXPECT_TRUE(any_error_contains(errors, expected))
            << join_errors(errors);
    }
    ASSERT_TRUE(paint_decor(w, 0, grounded_tx, grounded_ty, DECOR_NONE));
    EXPECT_TRUE(audit_footing(w).empty());

    // A ground troop over an upper-floor air hole: air-spawn violation.
    paint_rect(w.grid_for_floor(1), 0, 0, 11, 9, PIX_AIR);
    paint_rect(w.grid_for_floor(1), 3, 3, 5, 5, PIX_GRASS1);
    walker* faller = place_living(w, FAMILY_SOLDIER, 2, 1, 7, 4, 1);
    ASSERT_NE(faller, nullptr);
    {
        const auto errors = audit_footing(w);
        EXPECT_TRUE(any_error_contains(errors, "spawns over air"))
            << join_errors(errors);
    }
}

// --- Audits: stairs. -------------------------------------------------------------

TEST(MapgenAudits, stair_alignment_and_clearance)
{
    GameWorld w(8u);
    init_world(w, 2, 12, 10);
    wire_entity_services(w);

    // No stairs at all: boundary check fails, opt-out passes.
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "no aligned stair pair"));
    EXPECT_TRUE(audit_stairs(w, false).empty());

    stair_pair(w, 0, 5, 5);
    EXPECT_TRUE(audit_stairs(w, true).empty())
        << join_errors(audit_stairs(w, true));

    // An UP with no aligned DOWN does not satisfy the boundary.
    paint(w.grid_for_floor(1), 5, 5, PIX_GRASS1);
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "no aligned stair pair"));
    paint(w.grid_for_floor(1), 5, 5, PIX_ZSTAIR_DOWN);

    // An ACT_GUARD post on an arrival cell seals the staircase.
    walker* guard_post =
        place_living(w, FAMILY_SOLDIER, 2, 0, 5, 4, 1, /*guard=*/true);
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

    // ...but not on the stair itself, on either floor: the stair would carry
    // it off at once.
    const short post_x = guard_post->xpos();
    const short post_y = guard_post->ypos();
    guard_post->setxy(post_x, static_cast<short>(post_y + GRID_SIZE));
    EXPECT_TRUE(any_error_contains(
        audit_stairs(w, true), "living family " + std::to_string(FAMILY_SOLDIER) +
                                   " placed on stair cell (5, 5) floor 0 would be carried off it"))
        << join_errors(audit_stairs(w, true));
    walker* upstairs = place_living(w, FAMILY_SOLDIER, 2, 1, 5, 5, 1);
    ASSERT_NE(upstairs, nullptr);
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true),
                                   "placed on stair cell (5, 5) floor 1 would be carried off it"))
        << join_errors(audit_stairs(w, true));
    upstairs->set_dead(1);  // a corpse stays where it lies
    guard_post->setxy(post_x, post_y);
    EXPECT_TRUE(audit_stairs(w, true).empty())
        << join_errors(audit_stairs(w, true));

    // Blocking decor on an arrival cell (either floor of the pair).
    ASSERT_TRUE(paint_decor(w, 1, 4, 5, DECOR_BOULDER_1));
    EXPECT_TRUE(any_error_contains(audit_stairs(w, true), "blocking decor"));
}

TEST(MapgenAudits, invalid_floor_grids_are_reported_or_safely_skipped)
{
    GameWorld w(18u);
    init_world(w, 2, 6, 6);
    w.grid_for_floor(1).free();

    const auto required = audit_stairs(w, true);
    ASSERT_EQ(1u, required.size());
    EXPECT_EQ("stairs: invalid grid on floor boundary 0<->1",
              required.front());
    EXPECT_TRUE(audit_stairs(w, false).empty())
        << "the optional stair audit must skip an invalid boundary";
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << "fall-line scanning must skip an invalid upper floor";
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
    GameWorld w(31u);
    init_world(w, 2, 10, 8);
    // Floor 1: an air field with a single standable grass cell on the left
    // edge at (0, 3). Any air cell 8-adjacent to it is a fall entry, so the
    // floor-0 cell beneath is a fall landing.
    paint_rect(w.grid_for_floor(1), 0, 0, 9, 7, PIX_AIR);
    paint(w.grid_for_floor(1), 0, 3, PIX_GRASS1);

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
    GameWorld w(9u);
    init_world(w, 2, 10, 8);
    // Floor 1: a grass patch in an air field; every border air cell is a
    // legal fall entry landing on floor-0 grass.
    paint_rect(w.grid_for_floor(1), 0, 0, 9, 7, PIX_AIR);
    paint_rect(w.grid_for_floor(1), 2, 2, 4, 4, PIX_GRASS1);
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << join_errors(audit_fall_lines(w, 4));

    // Water under one fall entry: blocked landing.
    paint(w.grid_for_floor(0), 5, 3, PIX_WATER1);
    {
        const auto errors = audit_fall_lines(w, 4);
        ASSERT_EQ(errors.size(), 1u) << join_errors(errors);
        EXPECT_TRUE(any_error_contains(errors, "lands on impassable ground"));
    }

    // A pit column (air all the way past floor 0) is a designed death, not
    // an audit failure.
    paint(w.grid_for_floor(0), 5, 3, PIX_AIR);
    EXPECT_TRUE(audit_fall_lines(w, 4).empty())
        << join_errors(audit_fall_lines(w, 4));
}

TEST(MapgenAudits, fall_depth_budget)
{
    GameWorld w(10u);
    init_world(w, 6, 6, 6);
    // Floors 1..4 pure air (no standable adjacency: not entries), floor 5
    // grass with one hole: a 5-story drop to floor 0.
    for (int f = 1; f <= 4; ++f)
        paint_rect(w.grid_for_floor(f), 0, 0, 5, 5, PIX_AIR);
    paint(w.grid_for_floor(5), 3, 3, PIX_AIR);

    {
        const auto errors = audit_fall_lines(w, 4);
        ASSERT_EQ(errors.size(), 1u) << join_errors(errors);
        EXPECT_TRUE(any_error_contains(errors, "drops 5 stories"))
            << join_errors(errors);
    }
    EXPECT_TRUE(audit_fall_lines(w, 5).empty())
        << join_errors(audit_fall_lines(w, 5));
}

// --- Audits: reachability. -------------------------------------------------------

TEST(MapgenAudits, reachability_pass_fail_and_probe_hygiene)
{
    GameWorld w(12u);
    init_world(w, 1, 20, 14);
    wire_entity_services(w);
    // A wall column splits the map; the lead marker is west, foe and exit
    // east.
    paint_rect(w.grid, 10, 0, 10, 13, PIX_H_WALL1);
    place_start(w, 0, 2, 2);
    place_living(w, FAMILY_SOLDIER, 2, 0, 15, 5, 1);
    place_exit(w, 0, 16, 8, 701);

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
    walker* ghost = place_living(w, FAMILY_GHOST, 2, 0, 17, 11, 1);
    ASSERT_NE(ghost, nullptr);
    ASSERT_TRUE(ghost->stats()->query_bit_flags(BIT_FLYING));
    paint(w.grid, 10, 7, PIX_GRASS1);
    EXPECT_TRUE(audit_reachability(w).empty())
        << join_errors(audit_reachability(w));
}

TEST(MapgenAudits, reachability_requires_lead_marker)
{
    GameWorld w(13u);
    init_world(w, 1, 10, 8);
    wire_entity_services(w);
    place_living(w, FAMILY_SOLDIER, 2, 0, 5, 5, 1);
    const auto errors = audit_reachability(w);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_TRUE(any_error_contains(errors, "lead start marker"));
}

TEST(MapgenAudits, reachability_reports_probe_creation_failure_and_restores_context)
{
    GameWorld w(19u);
    init_world(w, 1, 10, 8);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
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
    init_world(w, 1, 10, 8);
    wire_entity_services(w);
    place_start(w, 0, 3, 3);
    ASSERT_FALSE(w.oblist.empty());
    walker* const lead = w.oblist.front().get();
    place_exit(w, 0, 3, 3, 701);
    ASSERT_FALSE(w.fxlist.empty());
    walker* const colocated_exit = w.fxlist.front().get();
    ASSERT_EQ(lead->xpos(), colocated_exit->xpos());
    ASSERT_EQ(lead->ypos(), colocated_exit->ypos());
    ASSERT_EQ(lead->floor(), colocated_exit->floor());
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
    GameWorld w(14u);
    init_world(w, 2, 16, 12);
    wire_entity_services(w);
    stair_pair(w, 0, 8, 6);
    place_start(w, 0, 2, 2);
    place_living(w, FAMILY_SOLDIER, 2, 0, 12, 9, 1);
    place_living(w, FAMILY_SOLDIER, 2, 1, 8, 5, 1);
    place_exit(w, 1, 3, 3, 701);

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

// Wall a rectangle of the floor-0 grid (the alcove shells below).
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
    init_world(w, 1, 30, 24);
    wire_entity_services(w);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 0, 12, 10, 4);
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
    init_world(w, 1, 24, 20);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 0, 6, 6, 2);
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
    init_world(w, 1, 24, 20);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 0, 10, 10, 2);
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
    init_world(w, 1, 24, 20);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 0, 5, 5, 2);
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
    init_world(w, 1, 24, 20);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 0, 10, 10, 2));
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TREEHOUSE, 3, 0, 16, 6, 2));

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
        init_world(w, 1, 12, 10);
        wire_entity_services(w);
        place_start(w, 0, 2, 2);
        EXPECT_TRUE(audit_generator_spawn_exits(w).empty())
            << "a level with no generator has nothing to audit";
    }
    {
        GameWorld w(37u);
        init_world(w, 1, 12, 10);
        wire_entity_services(w);
        ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 0, 5, 5, 2));
        const auto errors = audit_generator_spawn_exits(w);
        ASSERT_EQ(1u, errors.size());
        EXPECT_TRUE(any_error_contains(errors, "lead start marker"))
            << join_errors(errors);
    }
}

TEST(MapgenSpawnExits, reports_probe_creation_failure_and_restores_context)
{
    GameWorld w(38u);
    init_world(w, 1, 16, 12);
    wire_entity_services(w);
    place_start(w, 0, 2, 2);
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 0, 8, 6, 2));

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

// Multi-floor: the flood takes the engine's positional Z-stair edge, so a
// generator one floor up is judged against the crew's real walking map.
TEST(MapgenSpawnExits, z_stair_edge_joins_the_floors)
{
    GameWorld w(39u);
    init_world(w, 2, 16, 12);
    wire_entity_services(w);
    stair_pair(w, 0, 8, 6);
    place_start(w, 0, 2, 2);
    ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 1, 4, 4, 2));

    GameWorld* const ambient_world = current_game->world;
    const auto with_stair = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    EXPECT_TRUE(with_stair.empty()) << join_errors(with_stair);

    // Remove the staircase: floor 1 is now its own island and the upper
    // generator's spawns can never reach the crew.
    paint(w.grid_for_floor(0), 8, 6, PIX_GRASS1);
    paint(w.grid_for_floor(1), 8, 6, PIX_GRASS1);
    const auto without_stair = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    ASSERT_EQ(1u, without_stair.size()) << join_errors(without_stair);
    EXPECT_TRUE(any_error_contains(without_stair,
                                   "cut off from the lead start marker"))
        << join_errors(without_stair);
}

// A lead marker or a generator on a floor the world does not have: the crew
// on such a marker reaches nothing, so every spawn exit of a generator on
// open ground is cut off from it; a generator on such a floor is named for
// it. Neither is looked for past the world's floors.
TEST(MapgenSpawnExits, a_marker_or_a_generator_on_a_floor_the_world_does_not_have)
{
    GameWorld w(40u);
    init_world(w, 1, 16, 12);
    wire_entity_services(w);
    place_start(w, 1, 2, 2);
    walker* const marker = w.oblist.back().get();
    walker* const gen = place_generator(w, FAMILY_TENT, 3, 0, 8, 6, 2);
    ASSERT_NE(nullptr, gen);
    GameWorld* const ambient_world = current_game->world;

    const auto lost_marker = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    ASSERT_EQ(1u, lost_marker.size()) << join_errors(lost_marker);
    EXPECT_TRUE(any_error_contains(
        lost_marker, std::format("generator family {} at tile (8, 6) floor 0: every spawn exit "
                                 "is cut off from the lead start marker",
                                 static_cast<int>(FAMILY_TENT))))
        << join_errors(lost_marker);

    // The marker on the world's floor: the same map is clean.
    marker->set_floor(0);
    const auto found = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    EXPECT_TRUE(found.empty()) << join_errors(found);

    gen->set_floor(2);
    const auto lost_generator = audit_generator_spawn_exits(w);
    current_game->world = ambient_world;
    ASSERT_EQ(1u, lost_generator.size()) << join_errors(lost_generator);
    EXPECT_EQ(std::format("spawn exits: generator family {} at tile (8, 6) floor 2: it stands on "
                          "a floor its level does not have",
                          static_cast<int>(FAMILY_TENT)),
              lost_generator.front());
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
        init_world(w, 1, 24, 20);
        wire_entity_services(w);
        place_start(w, 0, 2, 2);
        ASSERT_NE(nullptr, place_generator(w, FAMILY_TENT, 3, 0, 6, 6, 2));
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
                      place_generator(w, FAMILY_TENT, 3, 0, 8, 6, 2));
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
// eligible cell of the same world.
TEST(MapgenDecor, scatter_decor_contract_modulus_zero_scatters_nothing)
{
    GameWorld w(23u);
    init_world(w, 1, 12, 10);

    EXPECT_TRUE(scatter_decor(w, 11u, 0, 0, 0, 11, 9, 0, DECOR_PEBBLES,
                              {ScatterGround::Grass}))
        << "a disabled scatter still reports success";
    EXPECT_FALSE(w.decor_for_floor(0).valid())
        << "modulus 0 must not allocate or dress the decor plane";

    ASSERT_TRUE(scatter_decor(w, 11u, 0, 0, 0, 11, 9, 1, DECOR_PEBBLES,
                              {ScatterGround::Grass}));
    const PixieData& dec = w.decor_for_floor(0);
    ASSERT_TRUE(dec.valid());
    int dressed = 0;
    for (int i = 0; i < dec.w * dec.h; ++i)
        if (dec.data[static_cast<std::size_t>(i)] == DECOR_PEBBLES)
            ++dressed;
    EXPECT_EQ(12 * 10, dressed)
        << "control: modulus 1 dresses every cell of the all-grass 12x10 world";
}

// --- A stack built level by level (StackDraft). ---------------------------------

namespace {

// The storey grid / floor grid a fixture paints, for either kind of build.
PixieData& build_grid(GameWorld& w, int f)
{
    return w.grid_for_floor(f);
}

PixieData& build_grid(StackDraft& d, int k)
{
    return d.grid(k);
}

// build_fixture's level, built into either a world of floors or a draft.
template <class Target>
void build_fixture_into(Target& t, std::uint32_t seed)
{
    init_world(t, 2, 20, 14);
    paint_rect(build_grid(t, 0), 0, 0, 19, 0, PIX_H_WALL1);
    paint_rect(build_grid(t, 0), 14, 6, 17, 9, PIX_WATER1);
    paint_rect(build_grid(t, 1), 0, 0, 19, 13, PIX_AIR);
    paint_rect(build_grid(t, 1), 2, 2, 8, 6, PIX_GRASS1);
    stair_pair(t, 0, 3, 3);
    smooth_world(t);

    place_start(t, 0, 2, 10);
    place_start(t, 0, 4, 10);
    place_living(t, FAMILY_SOLDIER, 2, 0, 10, 10, 3);
    place_living(t, FAMILY_ARCHER, 2, 1, 5, 4, 2, true);
    place_generator(t, FAMILY_TENT, 2, 0, 12, 3, 1);
    place_exit(t, 1, 7, 5, 701);
    place(t, Order::Living, FAMILY_ELF, 2, 1, 6, 3);

    scatter_litter(t, seed, 0, 0, 0, 19, 13, 5);
    scatter_boulders(t, seed, 0, 0, 0, 19, 13, 7);
    scatter_decor(t, seed, 0, 0, 0, 19, 13, 4, DECOR_PEBBLES,
                  {ScatterGround::Grass});
    paint_decor(t, 1, 3, 4, DECOR_BONES);
}

// The rows of one floor of a world, or of one storey of a draft (whose
// entities stand on its level's floor 0), with the floor column set to f.
std::vector<EntityRow> rows_on(const GameWorld& w, int f)
{
    std::vector<EntityRow> rows;
    for (EntityRow row : entity_rows(w))
        if (std::get<3>(row) == f || w.floor_count() == 1)
        {
            std::get<3>(row) = f;
            rows.push_back(row);
        }
    return rows;
}

std::vector<unsigned char> decor_bytes(const GameWorld& w, int floor)
{
    const PixieData& d = w.decor_for_floor(floor);
    if (!d.valid())
        return {};
    return std::vector<unsigned char>(d.data.get(), d.data.get() + d.w * d.h);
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

} // namespace

TEST(MapgenStackDraft, a_draft_builds_what_a_world_of_floors_builds)
{
    constexpr std::uint32_t kSeed = 20261220u;
    GameWorld w(kSeed);
    wire_entity_services(w);
    build_fixture_into(w, kSeed);

    GameWorld services(kSeed);
    wire_entity_services(services);
    StackDraft d(services);
    build_fixture_into(d, kSeed);

    ASSERT_EQ(2, d.storey_count());
    int landings = 0;
    int near = 0;
    for (int f = 0; f < 2; ++f)
    {
        SCOPED_TRACE(std::format("storey {}", f));
        EXPECT_EQ(grid_bytes(w, f), grid_bytes(d.storey(f), 0))
            << "the paints, the stairs, the smoothing and the scatters";
        EXPECT_EQ(decor_bytes(w, f), decor_bytes(d.storey(f), 0));
        EXPECT_EQ(rows_on(w, f), rows_on(d.storey(f), f)) << "the entities, in order";
        EXPECT_EQ(1, d.storey(f).floor_count()) << "each storey is a level of one floor";
        for (int ty = -1; ty <= 14; ++ty)
            for (int tx = -1; tx <= 20; ++tx)
            {
                ASSERT_EQ(cell_standable(w, f, tx, ty), cell_standable(d, f, tx, ty))
                    << tx << "," << ty;
                ASSERT_EQ(cell_is_fall_landing(w, f, tx, ty), cell_is_fall_landing(d, f, tx, ty))
                    << tx << "," << ty;
                ASSERT_EQ(cell_near_entity(w, f, tx, ty, 1), cell_near_entity(d, f, tx, ty, 1))
                    << tx << "," << ty;
                landings += cell_is_fall_landing(d, f, tx, ty) ? 1 : 0;
                near += cell_near_entity(d, f, tx, ty, 1) ? 1 : 0;
            }
    }
    EXPECT_GT(landings, 0) << "the fixture has fall landings to agree on";
    EXPECT_GT(near, 0) << "and entity rings";
    EXPECT_FALSE(paint_decor(d, 1, 0, 0, DECOR_BONES)) << "no decor over air";
    EXPECT_FALSE(paint_decor(w, 1, 0, 0, DECOR_BONES));
}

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
    EXPECT_EQ(0, elf->floor());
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

// Three floors with a failure for every audit: a walled pocket on the bottom
// floor (a soldier and a generator no one walks to), a fall from the middle
// floor onto water, a two-storey drop from the top, a guard on a stair's
// arrival cell, a ground soldier over air. The middle floor holds the start
// markers; stairs join each floor to the next.
template <class Target>
void build_audit_stack(Target& t)
{
    init_world(t, 3, 16, 12);
    paint_rect(build_grid(t, 0), 11, 7, 15, 11, PIX_H_WALL1);
    paint_rect(build_grid(t, 0), 12, 8, 14, 10, PIX_GRASS1);
    paint(build_grid(t, 0), 5, 5, PIX_WATER1);
    paint(build_grid(t, 1), 5, 5, PIX_AIR);
    paint(build_grid(t, 1), 12, 3, PIX_AIR);
    paint(build_grid(t, 2), 12, 3, PIX_AIR);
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

// A floor's verdict as the mission names it: "floor k" is the level storey k
// became.
std::vector<std::string> as_levels(std::vector<std::string> lines,
                                   const std::array<int, 3>& ids)
{
    for (std::string& line : lines)
    {
        for (std::size_t a = 0; a < 3; ++a)
            for (std::size_t b = 0; b < 3; ++b)
            {
                const std::string from = std::format("floor boundary {}<->{}", a, b);
                const std::size_t at = line.find(from);
                if (at != std::string::npos)
                    line.replace(at, from.size(),
                                 std::format("level boundary {}<->{}", ids[a], ids[b]));
            }
        for (std::size_t f = 0; f < 3; ++f)
        {
            const std::string from = std::format("floor {}", f);
            for (std::size_t at = line.find(from); at != std::string::npos; at = line.find(from))
                line.replace(at, from.size(), std::format("level {}", ids[f]));
        }
    }
    std::sort(lines.begin(), lines.end());
    return lines;
}

std::vector<std::string> sorted(std::vector<std::string> lines)
{
    std::sort(lines.begin(), lines.end());
    return lines;
}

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
    init_world(*m.root, 1, 12, 10);
    m.root->id = 50;
    og::mission::Mission& mission = og::mission::make_root(*m.root);
    m.lower = mission.add_level(std::make_unique<GameWorld>(2u));
    init_world(*m.lower, 1, 12, 10);
    m.lower->id = 51;
    m.lower->type = GameWorld::TYPE_INTERIOR;
    m.root->below_link = GameWorld::StackLink{51, static_cast<short>(dx), 0};
    m.lower->above_link = GameWorld::StackLink{50, static_cast<short>(-dx), 0};
    return m;
}

} // namespace

TEST(MapgenMissionAudits, a_stack_audited_as_floors_and_as_a_mission_gets_the_same_verdicts)
{
    GameWorld w(31u);
    wire_entity_services(w);
    Verdicts floors;
    {
        CurrentWorld building(w);
        build_audit_stack(w);
    }
    floors = audit_all(w);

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

    // Every audit has a verdict to agree on.
    EXPECT_FALSE(floors.footing.empty());
    EXPECT_FALSE(floors.stairs.empty());
    EXPECT_FALSE(floors.falls.empty());
    EXPECT_FALSE(floors.reach.empty());
    EXPECT_FALSE(floors.spawns.empty());
    EXPECT_TRUE(any_error_contains(floors.falls, "lands on impassable ground of floor 0"));
    EXPECT_TRUE(any_error_contains(floors.falls, "drops 2 stories to floor 0"));
    EXPECT_TRUE(any_error_contains(floors.stairs, "(8, 7) floor 2 would seal the staircase"));
    EXPECT_TRUE(any_error_contains(floors.reach, "at tile (13, 9) floor 0 is unreachable"));
    EXPECT_FALSE(any_error_contains(floors.reach, "at tile (14, 2)"))
        << "the exit up the stairs is reachable";

    EXPECT_EQ(as_levels(floors.footing, ids), sorted(levels.footing)) << join_errors(levels.footing);
    EXPECT_EQ(as_levels(floors.stairs, ids), sorted(levels.stairs)) << join_errors(levels.stairs);
    EXPECT_EQ(as_levels(floors.falls, ids), sorted(levels.falls)) << join_errors(levels.falls);
    EXPECT_EQ(as_levels(floors.reach, ids), sorted(levels.reach)) << join_errors(levels.reach);
    EXPECT_EQ(as_levels(floors.spawns, ids), sorted(levels.spawns)) << join_errors(levels.spawns);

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
        place_start(upper, 0, 1, 1);
        place_living(upper, FAMILY_ARCHER, 2, 0, 5, 4, 1, /*guard=*/true);
    }
    {
        CurrentWorld at(lower);
        place_living(lower, FAMILY_SOLDIER, 2, 0, 1, 8, 1);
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
        ASSERT_NE(nullptr, place_living(lower, FAMILY_SOLDIER, 2, 0, 3, 5, 1));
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
        place_start(entry, 0, 1, 1);
        place_exit(entry, 0, 8, 6, 51);
    }
    // A soldier walled in, which no walk reaches.
    paint_rect(other.grid, 0, 0, 2, 2, PIX_H_WALL1);
    paint(other.grid, 1, 1, PIX_GRASS1);
    {
        CurrentWorld at(other);
        place_living(other, FAMILY_SOLDIER, 2, 0, 9, 8, 1);
        place_living(other, FAMILY_SOLDIER, 2, 0, 1, 1, 1);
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
        place_start(entry, 0, 1, 1);
        place_exit(entry, 0, 8, 6, 51);
    }
    walker* gen = nullptr;
    {
        CurrentWorld at(other);
        gen = place_generator(other, FAMILY_TENT, 3, 0, 2, 2, 2);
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

TEST(MapgenMissionAudits, a_probe_that_cannot_be_made_in_a_level_fails_the_walk_and_leaves_the_mission_as_found)
{
    HandMission m = hand_mission(0);
    {
        CurrentWorld at(*m.root);
        place_start(*m.root, 0, 1, 1);
        place_exit(*m.root, 0, 8, 6, 1);
    }
    {
        CurrentWorld at(*m.lower);
        place_living(*m.lower, FAMILY_SOLDIER, 2, 0, 9, 8, 1);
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
