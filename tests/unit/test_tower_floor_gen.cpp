/* Headless unit tests for the Tower Climb floor generator (WP-5).
 *
 * Covers: floor_seed purity, the §5.6 ramp knob table, the (run_seed, N) ->
 * byte-identical .fss + PNG determinism contract over every level of the
 * floor (generate-twice compare — this contract IS the future MP door), the
 * audit sweep over floors 1-60 x 3 run seeds (the recipe's coverage engine),
 * the T0 fallback path, the headless reload self-check (westlands pattern),
 * a floor of several stories written and loaded as a mission, the
 * open-stairs briefing consistency, and the D7 .glad member-list invariant
 * (the shipped package carries the Gate ONLY — ids >= 701 would shadow and
 * freeze a run).
 * All byte/tick driven — no wall-clock timing.
 */
#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/tower_constants.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/mapgen/tower_floor_gen.h>

#include "westlands_sim_fixture.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The staged-assets dir next to the running binary (unit_main links the
// headless platform glue that defines it).
std::string get_asset_path();

namespace {

namespace fs = std::filesystem;

using og::tower::build_tower_floor;
using og::tower::floor_seed;
using og::tower::generate_tower_floor_to_user_dir;
using og::tower::storey_level;
using og::tower::TowerFloorBuild;
using og::tower::TowerFloorReport;

// Remove every possibly-left tower floor file (tests generate sparse ids,
// so the contiguous run-start prune shape is not enough here), the levels of
// the upper stories included even when their floor's entry level is gone.
void prune_all_floors()
{
    for (int floor = 1; floor <= 60; ++floor)
    {
        (void)og::data::delete_tower_floor_files(og::kTowerGateLevel + floor);
        (void)og::tower::delete_upper_storey_files(floor);
    }
}

std::vector<unsigned char> file_bytes(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)),
                                      std::istreambuf_iterator<char>());
}

// Snapshot every artifact of floor N: for its entry level and the levels of
// its upper stories, the .fss plus all grid/decor PNGs.
std::map<std::string, std::vector<unsigned char>> floor_artifacts(int floor)
{
    std::map<std::string, std::vector<unsigned char>> out;
    const fs::path user(get_user_path());
    for (const int level : {og::kTowerGateLevel + floor, storey_level(floor, 1),
                            storey_level(floor, 2)})
    {
        const fs::path fss = user / "scen" / std::format("scen{}.fss", level);
        if (fs::exists(fss))
            out[fss.filename().string()] = file_bytes(fss);
        const std::string grid = og::data::level_grid_name(level);
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(user / "pix", ec))
        {
            const std::string name = entry.path().filename().string();
            if (name.rfind(grid, 0) == 0)
                out[name] = file_bytes(entry.path());
        }
    }
    return out;
}

std::string joined(const std::vector<std::string>& lines)
{
    std::string out;
    for (const std::string& line : lines)
        out += line + "\n";
    return out;
}

class TowerFloorGenTest : public ::testing::Test
{
protected:
    void SetUp() override { prune_all_floors(); }
    void TearDown() override { prune_all_floors(); }
};

// --- floor_seed + ramp knobs. -------------------------------------------------

TEST(TowerSeed, floor_seed_pure_and_distinct)
{
    EXPECT_EQ(floor_seed(42u, 3), floor_seed(42u, 3));
    EXPECT_NE(floor_seed(42u, 3), floor_seed(42u, 4));
    EXPECT_NE(floor_seed(42u, 3), floor_seed(43u, 3));
    // Distinct across a whole lap (no accidental collisions in the small n).
    std::vector<std::uint32_t> seen;
    for (int n = 1; n <= 60; ++n)
        seen.push_back(floor_seed(0xA11CEu, n));
    std::sort(seen.begin(), seen.end());
    EXPECT_TRUE(std::adjacent_find(seen.begin(), seen.end()) == seen.end());
}

TEST(TowerRamp, knob_table)
{
    using namespace og::tower;
    // L(f) = 1 + (f-1)/3, soft cap 50.
    EXPECT_EQ(1, foe_level_for_floor(1));
    EXPECT_EQ(1, foe_level_for_floor(3));
    EXPECT_EQ(2, foe_level_for_floor(4));
    EXPECT_EQ(7, foe_level_for_floor(20));
    EXPECT_EQ(50, foe_level_for_floor(148));
    EXPECT_EQ(50, foe_level_for_floor(500));
    // N(f) = min(7 + f, 30).
    EXPECT_EQ(8, foe_count_for_floor(1));
    EXPECT_EQ(29, foe_count_for_floor(22));
    EXPECT_EQ(30, foe_count_for_floor(23));
    EXPECT_EQ(30, foe_count_for_floor(90));
    // Boss floors: every 5th.
    EXPECT_FALSE(is_boss_floor(1));
    EXPECT_TRUE(is_boss_floor(5));
    EXPECT_TRUE(is_boss_floor(30));
    EXPECT_FALSE(is_boss_floor(31));
    // Bands cycle every 30 floors; the ramp (lap) never resets.
    EXPECT_EQ(0, band_index_for_floor(1));
    EXPECT_EQ(0, band_index_for_floor(5));
    EXPECT_EQ(1, band_index_for_floor(6));
    EXPECT_EQ(3, band_index_for_floor(16));
    EXPECT_EQ(5, band_index_for_floor(26));
    EXPECT_EQ(5, band_index_for_floor(30));
    EXPECT_EQ(0, band_index_for_floor(31));
    EXPECT_EQ(0, lap_for_floor(30));
    EXPECT_EQ(1, lap_for_floor(31));
    EXPECT_EQ(2, lap_for_floor(61));
    // Elites: f/5 on lap 0; +10%-of-N share per lap.
    EXPECT_EQ(1, elite_slots_for_floor(5));
    EXPECT_EQ(4, elite_slots_for_floor(20));
    EXPECT_EQ(7 + 3, elite_slots_for_floor(35)); // 35/5 + 30*10%/lap1
}

// --- Determinism (§5.4): the generate-twice byte-compare. ---------------------

TEST_F(TowerFloorGenTest, generate_twice_byte_identical)
{
    constexpr std::uint32_t kRunSeed = 0xA11CEu;
    // One floor per interesting shape: Bailey, Barracks, Spires (the air
    // template), a boss/vault floor.
    for (const int floor_number : {1, 7, 16, 20})
    {
        SCOPED_TRACE("floor " + std::to_string(floor_number));
        const int id = og::kTowerGateLevel + floor_number;

        const TowerFloorReport first =
            generate_tower_floor_to_user_dir(kRunSeed, floor_number);
        ASSERT_TRUE(first.written);
        ASSERT_TRUE(og::data::tower_floor_files_exist(id));
        const auto bytes_a = floor_artifacts(floor_number);
        ASSERT_TRUE(bytes_a.count(std::format("scen{}.fss", id)) == 1);
        ASSERT_GE(bytes_a.size(), 2u) << "expected the .fss plus >= 1 PNG";

        ASSERT_TRUE(og::data::delete_tower_floor_files(id));
        ASSERT_FALSE(og::data::tower_floor_files_exist(id));
        ASSERT_TRUE(floor_artifacts(floor_number).empty())
            << "the delete takes every level of the floor";

        const TowerFloorReport second =
            generate_tower_floor_to_user_dir(kRunSeed, floor_number);
        ASSERT_TRUE(second.written);
        EXPECT_EQ(first.attempts, second.attempts);
        const auto bytes_b = floor_artifacts(floor_number);

        ASSERT_EQ(bytes_a.size(), bytes_b.size());
        for (const auto& [name, bytes] : bytes_a)
        {
            ASSERT_TRUE(bytes_b.count(name) == 1) << name << " missing";
            EXPECT_EQ(bytes, bytes_b.at(name))
                << name << " is not byte-identical across regeneration";
        }
    }
}

TEST_F(TowerFloorGenTest, different_run_seed_differs)
{
    ASSERT_TRUE(generate_tower_floor_to_user_dir(1u, 1).written);
    const auto bytes_a = floor_artifacts(1);
    prune_all_floors();
    ASSERT_TRUE(generate_tower_floor_to_user_dir(2u, 1).written);
    const auto bytes_b = floor_artifacts(1);
    EXPECT_NE(bytes_a, bytes_b)
        << "different run seeds produced byte-identical floors";
}

// --- The audit sweep: floors 1-60 x 3 run seeds (the coverage engine). --------

TEST(TowerAuditSweep, floors_1_to_60_x3_seeds_build_clean)
{
    int fallback_builds = 0;
    int reroll_builds = 0;
    for (const std::uint32_t run_seed : {42u, 1337u, 2025u})
        for (int f = 1; f <= 60; ++f)
        {
            SCOPED_TRACE("run_seed " + std::to_string(run_seed) + " floor " +
                         std::to_string(f));
            bool clean = false;
            for (int attempt = 0; attempt < 4 && !clean; ++attempt)
            {
                const std::vector<std::string> failures =
                    build_tower_floor(run_seed, f, attempt).audit_failures;
                if (failures.empty())
                {
                    clean = true;
                    if (attempt > 0)
                        ++reroll_builds;
                    if (attempt == 3)
                        ++fallback_builds;
                    break;
                }
                if (attempt == 3)
                    ADD_FAILURE() << "even the T0 fallback failed audits:\n"
                                  << joined(failures);
            }
            EXPECT_TRUE(clean);
        }
    // The recipe should rarely need its safety nets; a drift in these
    // numbers is worth eyes even while the sweep stays green.
    std::printf("tower audit sweep: %d reroll builds, %d fallback builds "
                "(180 floors)\n",
                reroll_builds, fallback_builds);
    EXPECT_LE(fallback_builds, 9) << "T0 fallback rate exploded";
}

// --- The T0 fallback is audit-clean by construction. ---------------------------

TEST(TowerFallback, t0_fallback_is_audit_clean)
{
    for (const int f : {2, 16, 30})
    {
        SCOPED_TRACE("floor " + std::to_string(f));
        const TowerFloorBuild build =
            build_tower_floor(0xBADF00Du, f, /*attempt=*/3);
        ASSERT_NE(nullptr, build.root);
        EXPECT_TRUE(build.audit_failures.empty()) << joined(build.audit_failures);
        EXPECT_LE(og::mission::level_count(*build.root), 2)
            << "fallback keeps it simple";

        // Re-deriving a configured entity restores the FAMILY'S OWN row:
        // set_derived_stats re-reads speed, sight, damage and fire rate for
        // exactly (order, family), so the values it writes back must be the
        // ones the entity already had. Pick a deliberately non-soldier foe —
        // a wrong-row regression (hard-coded FAMILY_SOLDIER) is invisible on
        // a soldier.
        walker* const entity = og::mission::find_object(
            *build.root, [](const walker& candidate) {
                return candidate.query_order() == Order::Living &&
                       candidate.family() != FAMILY_SOLDIER;
            });
        ASSERT_NE(nullptr, entity)
            << "the fallback floor must place a non-soldier living";
        // The level of the floor the entity stands on configures it.
        GameWorld* const level = og::mission::level_of(*entity);
        ASSERT_NE(nullptr, level);
        GameWorld& world = *level;
        const Order order = entity->query_order();
        const int family = entity->family();
        const PixieData* const graphics =
            world.configure_existing_entity(*entity, order, family);
        ASSERT_NE(nullptr, graphics);
        EXPECT_EQ(order, entity->query_order());
        EXPECT_EQ(family, entity->family());

        const float step0 = entity->stepsize();
        const int los0 = entity->lineofsight();
        const float dmg0 = entity->damage();
        const float fire0 = entity->fire_frequency();
        ASSERT_NE(-101.0f, step0) << "the probe sentinels must be impossible";
        ASSERT_GT(los0, 0) << "a configured foe can see";

        entity->set_stepsize(-101.0f);
        entity->set_normal_stepsize(-102.0f);
        entity->set_lineofsight(-103);
        entity->set_damage(-104.0f);
        entity->set_fire_frequency(-105.0f);
        world.set_entity_derived_stats(
            entity, entity->query_order(), entity->family());
        EXPECT_FLOAT_EQ(step0, entity->stepsize())
            << "family " << family << ": the re-derive must restore the "
               "family's own speed, not another row's";
        EXPECT_FLOAT_EQ(step0, entity->normal_stepsize());
        EXPECT_EQ(los0, entity->lineofsight());
        EXPECT_FLOAT_EQ(dmg0, entity->damage());
        EXPECT_FLOAT_EQ(fire0, entity->fire_frequency());
    }
}

// run_audits calls audit_reachability unconditionally, which is only safe
// because the audit borrows the ambient context and hands its world pointer
// back. (A context is always installed by then: the builders construct
// walkers, and walker construction aborts without one.) Pin the hand-back.
TEST(TowerAuditContext, build_leaves_the_ambient_context_world_as_it_found_it)
{
    ASSERT_NE(nullptr, current_game) << "the unit harness installs a context";
    GameWorld* const before = current_game->world;

    const TowerFloorBuild build = build_tower_floor(4242u, 7, /*attempt=*/0);
    ASSERT_NE(nullptr, build.root);

    EXPECT_EQ(before, current_game->world)
        << "run_audits must leave the ambient context's world as it found it";
    for (int index = 0; index < og::mission::level_count(*build.root); ++index)
        EXPECT_NE(og::mission::level_at(*build.root, index), current_game->world)
            << "no level of the built floor may be left installed";
    EXPECT_TRUE(build.audit_failures.empty()) << joined(build.audit_failures);
}

// --- Reload self-check (westlands pattern: LevelRuntimeData + headless hooks).

TEST_F(TowerFloorGenTest, generated_floor_reloads_headlessly)
{
    constexpr std::uint32_t kRunSeed = 20260713u;
    ASSERT_TRUE(generate_tower_floor_to_user_dir(kRunSeed, 1).written);

    westlands_fixture::LoadedWestlandsLevel fx(og::kTowerGateLevel + 1, 42u);
    ASSERT_TRUE(fx.loaded) << "generated floor must load from the user path";
    GameWorld& world = fx.world();

    EXPECT_EQ("Floor 1", world.title);
    EXPECT_NE(0, world.type & GameWorld::TYPE_TOWER);
    for (int index = 0; index < og::mission::level_count(world); ++index)
        EXPECT_TRUE(og::mission::level_at(world, index)->grid.valid())
            << "level " << index;

    ASSERT_FALSE(fx.level.description.empty());
    for (const std::string& line : fx.level.description)
        EXPECT_LE(line.size(), 33u) << line;

    int starts = 0;
    int livings = 0;
    int generators = 0;
    og::mission::for_each_object(world, [&](walker& ob) {
        if (ob.query_order() == Order::Special &&
            ob.family() == FAMILY_RESERVED_TEAM && ob.team_num() == 0)
            ++starts;
        else if (ob.query_order() == Order::Living)
        {
            ++livings;
            EXPECT_TRUE(ob.team_num() == 2 || ob.team_num() == 3)
                << "foes climb on teams 2/3 (never the hold-post teams 0/1)";
        }
        else if (ob.query_order() == Order::Generator)
            ++generators;
    });
    EXPECT_EQ(10, starts) << "the crew deploys onto 10 markers";
    EXPECT_GT(livings, 0);
    EXPECT_LE(livings + 8 * generators, 120) << "MAXOBS Frenzy budget";

    int exits = 0;
    for (const GameWorld* level : og::mission::levels(world))
        for (const auto& uptr : level->fxlist)
        {
            walker* ob = uptr.get();
            if (ob != nullptr && ob->query_order() == Order::Treasure &&
                ob->family() == FAMILY_EXIT)
            {
                ++exits;
                EXPECT_EQ(og::kTowerGateLevel + 2, ob->stats()->level())
                    << "the exit chains to the NEXT floor id";
            }
        }
    EXPECT_EQ(1, exits);

    // Round-trip footing: the audit passes on the RELOADED world too.
    const auto footing = og::mapgen::audit_footing(world);
    EXPECT_TRUE(footing.empty()) << joined(footing);
}

// --- A floor of several stories is a mission (docs/multi-level-design.md 3.5).

// Its first story is the entry level 700 + N; each story above it is an
// interior level 10000 + 2N + (story - 1) with a grid of its own, linked to
// the story under it at offset 0 (the stairs line up); the start markers
// stand on the entry level and the exit to the next floor on the top story.
// Read back from its files, the mission passes the audits its build passed.
// Paired control: a floor of one story is the lone level it always was.
TEST_F(TowerFloorGenTest, a_floor_of_several_stories_is_written_and_loaded_as_a_mission)
{
    constexpr std::uint32_t kRunSeed = 42u;
    constexpr int kFloor = 16; // a Spires floor of three stories on this seed
    const int entry = og::kTowerGateLevel + kFloor;
    ASSERT_EQ(10032, storey_level(kFloor, 1));
    ASSERT_EQ(10033, storey_level(kFloor, 2));
    ASSERT_TRUE(generate_tower_floor_to_user_dir(kRunSeed, kFloor).written);

    const fs::path user(get_user_path());
    const std::vector<std::pair<int, std::string>> files = {
        {entry, "scen0716"}, {10032, "lv10032"}, {10033, "lv10033"}};
    for (const auto& [level, grid] : files)
    {
        SCOPED_TRACE("level " + std::to_string(level));
        EXPECT_TRUE(fs::exists(user / "scen" / std::format("scen{}.fss", level)));
        EXPECT_TRUE(fs::exists(user / "pix" / (grid + ".png")));
        EXPECT_FALSE(fs::exists(user / "pix" / (grid + "_f1.png")))
            << "no level of the mission stacks a second grid (_f1)";
    }
    EXPECT_TRUE(og::data::tower_floor_files_exist(entry));

    {
        westlands_fixture::LoadedWestlandsLevel fx(entry, 42u);
        ASSERT_TRUE(fx.loaded) << "the floor's mission must load from the user path";
        GameWorld& root = fx.world();
        ASSERT_EQ(3, og::mission::level_count(root));
        GameWorld& first = *og::mission::level_at(root, 0);
        GameWorld& second = *og::mission::level_at(root, 1);
        GameWorld& third = *og::mission::level_at(root, 2);
        EXPECT_EQ(&root, &first) << "the entry level is the mission's root";
        EXPECT_EQ(entry, first.id);
        EXPECT_EQ(10032, second.id);
        EXPECT_EQ(10033, third.id);

        EXPECT_EQ("Floor 16", first.title);
        EXPECT_EQ("Floor 16 (level 2)", second.title);
        EXPECT_EQ("Floor 16 (level 3)", third.title);
        EXPECT_EQ(0, first.type & GameWorld::TYPE_INTERIOR);
        for (const GameWorld* level : {&first, &second, &third})
        {
            SCOPED_TRACE("level " + std::to_string(level->id));
            EXPECT_NE(0, level->type & GameWorld::TYPE_TOWER);
            if (level != &first)
            {
                EXPECT_NE(0, level->type & GameWorld::TYPE_INTERIOR);
            }
        }

        const auto expect_link = [](const GameWorld::StackLink& link, int level_id) {
            EXPECT_EQ(level_id, link.level_id);
            EXPECT_EQ(0, link.dx);
            EXPECT_EQ(0, link.dy);
        };
        EXPECT_FALSE(first.below_link.present());
        expect_link(first.above_link, 10032);
        expect_link(second.below_link, entry);
        expect_link(second.above_link, 10033);
        expect_link(third.below_link, 10032);
        EXPECT_FALSE(third.above_link.present());

        const auto starts_on = [](const GameWorld& level) {
            int starts = 0;
            for (const auto& uptr : level.oblist)
                if (uptr != nullptr && uptr->query_order() == Order::Special &&
                    uptr->family() == FAMILY_RESERVED_TEAM && uptr->team_num() == 0)
                    ++starts;
            return starts;
        };
        const auto exits_on = [](const GameWorld& level) {
            std::vector<int> destinations;
            for (const auto& uptr : level.fxlist)
                if (uptr != nullptr && uptr->query_order() == Order::Treasure &&
                    uptr->family() == FAMILY_EXIT)
                    destinations.push_back(uptr->stats()->level());
            return destinations;
        };
        EXPECT_EQ(10, starts_on(first)) << "the crew deploys on the first story";
        EXPECT_EQ(0, starts_on(second));
        EXPECT_EQ(0, starts_on(third));
        EXPECT_TRUE(exits_on(first).empty());
        EXPECT_TRUE(exits_on(second).empty());
        EXPECT_EQ(std::vector<int>{og::kTowerGateLevel + kFloor + 1}, exits_on(third))
            << "the top story's exit leads to the next floor";

        EXPECT_EQ("F16: 1/3", floor_hud_label(first, 0));
        EXPECT_EQ("F16: 2/3", floor_hud_label(second, 0));
        EXPECT_EQ("F16: 3/3", floor_hud_label(third, 0));

        // The mission read back from its files passes the audits its build
        // passed: the stairs pair up across the levels at the links'
        // offsets, every fall lands, every walker stands, and the walk from
        // the lead start marker climbs the stairs to every foe and to the
        // exit on the top story.
        const std::vector<std::string> footing = og::mapgen::audit_footing(root);
        EXPECT_TRUE(footing.empty()) << joined(footing);
        const std::vector<std::string> stairs =
            og::mapgen::audit_stairs(root, /*require_every_boundary=*/true);
        EXPECT_TRUE(stairs.empty()) << joined(stairs);
        const std::vector<std::string> falls =
            og::mapgen::audit_fall_lines(root, /*max_fall_depth=*/4);
        EXPECT_TRUE(falls.empty()) << joined(falls);
        const std::vector<std::string> reach = og::mapgen::audit_reachability(root);
        EXPECT_TRUE(reach.empty()) << joined(reach);
    }

    // The control: floor 1 has one story, and is written as one level.
    ASSERT_TRUE(generate_tower_floor_to_user_dir(kRunSeed, 1).written);
    EXPECT_FALSE(fs::exists(user / "scen" /
                            std::format("scen{}.fss", storey_level(1, 1))));
    westlands_fixture::LoadedWestlandsLevel lone(og::kTowerGateLevel + 1, 42u);
    ASSERT_TRUE(lone.loaded);
    EXPECT_EQ(1, og::mission::level_count(lone.world()));
    EXPECT_FALSE(og::mission::has_stack_link(lone.world()));
    EXPECT_EQ(0, lone.world().type & GameWorld::TYPE_INTERIOR);
    EXPECT_EQ("FLR: 1", floor_hud_label(lone.world(), 0));
}

// --- Open-stairs floors and their briefing line agree. -------------------------

TEST(TowerOpenStairs, type_bit_and_briefing_agree_and_boss_floors_never_open)
{
    int open_floors = 0;
    for (int f = 1; f <= 20; ++f)
    {
        SCOPED_TRACE("floor " + std::to_string(f));
        const TowerFloorBuild build = build_tower_floor(42u, f, /*attempt=*/0);
        ASSERT_NE(nullptr, build.root);
        const GameWorld& world = *build.root;
        const bool open = (world.type & SCEN_TYPE_CAN_EXIT) != 0;
        bool announced = false;
        for (const std::string& line : build.description)
            if (line == "The stairs stand open.")
                announced = true;
        EXPECT_EQ(open, announced);
        EXPECT_NE(0, world.type & GameWorld::TYPE_TOWER);
        if (og::tower::is_boss_floor(f))
        {
            EXPECT_FALSE(open) << "boss floors never leave the stairs open";
        }
        if (open)
            ++open_floors;
    }
    EXPECT_GT(open_floors, 0) << "~1 in 4 non-boss floors should be open";
    EXPECT_LT(open_floors, 10);
}

// --- D7: the shipped package holds the Gate ONLY (unit-test enforcement). ------

TEST(TowerPackage, glad_member_list_has_no_floor_ids)
{
    // The staged archive next to the test binary — composed from
    // campaigns/tower/ by the build (og_builtin_campaigns).
    const fs::path package =
        fs::path(get_asset_path()) / "builtin" / "tower.glad";
    ASSERT_TRUE(fs::exists(package))
        << package << " missing — the build did not compose it";

    const std::string mountpoint = "tower_pkg_check";
    ASSERT_TRUE(og::resources::mount(package.string().c_str(),
                                     mountpoint.c_str(), 1))
        << og::resources::filesystem_last_error();

    const std::list<std::string> root =
        og::resources::list_files(mountpoint.c_str());
    EXPECT_TRUE(std::find(root.begin(), root.end(), "campaign.yaml") !=
                root.end());
    EXPECT_TRUE(std::find(root.begin(), root.end(), "icon.png") != root.end());

    const std::list<std::string> scens =
        og::resources::list_files((mountpoint + "/scen").c_str());
    EXPECT_EQ(1u, scens.size());
    for (const std::string& name : scens)
        EXPECT_EQ("scen700.fss", name)
            << "a floor id >= 701 in the package would shadow (and freeze) "
               "every generated run";

    const std::list<std::string> pix =
        og::resources::list_files((mountpoint + "/pix").c_str());
    for (const std::string& name : pix)
        EXPECT_EQ("scen0700.png", name);

    // The shipped Gate is tower_mapgen output: its type byte (offset 42)
    // carries the SCEN_TYPE_GENERATED provenance mark next to the sim
    // bits. Runtime-generated floors (701+) live in the user dir, never in
    // the package, and are not marked.
    const std::vector<std::uint8_t> gate_bytes =
        og::resources::read_file((mountpoint + "/scen/scen700.fss").c_str());
    ASSERT_GT(gate_bytes.size(), 42u);
    EXPECT_NE(0u, gate_bytes[42] &
                      static_cast<unsigned char>(SCEN_TYPE_GENERATED))
        << "the committed Gate scen must carry the provenance mark";

    EXPECT_TRUE(og::resources::unmount(package.string().c_str()));
}

} // namespace
