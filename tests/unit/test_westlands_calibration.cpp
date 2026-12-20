/* Curve-level battle sanity for War of the Westlands
 * (scratchpad westlands/levels/campaign_meta.md, "F4 calibration table").
 *
 * Per level, the 8-unit mixed fresh team (4 soldiers, elf, archer, cleric,
 * barbarian, the playtest harness's representative full-lobby roster) is
 * deployed at the campaign_meta difficulty-curve crew level exactly the way
 * the harness deploys it, and the sim runs 600 ticks on seed 42. The test
 * asserts that the fight happened: the level loads and deploys the whole
 * crew, it fields an army against it, the crew takes damage and the crew
 * deals damage. A damage sink that stops landing, foes that never engage or
 * a level that no longer loads reds the row.
 *
 * Survivor counts are no longer asserted (2026-11-02). Until then every row
 * also carried a survival floor and a hot-side ceiling measured on seeds
 * {42, 1337, 2025} and asserted on seed 42. These brawls are chaotic: on
 * the three Westlands rows measured over a hundred seeds the unchanged game
 * missed its own band on 5 to 28 of them, so the four campaign calibration
 * suites went red on nearly every simulation change and were re-pinned
 * eight times. The pins were a seed lottery, not a contract, and the
 * maintainer deleted them once the semantic tests in
 * tests/unit/test_sem_*.cpp asserted every game rule directly. Campaign
 * balance is the playtest harness's business
 * (scripts/westlands_playtest.sh).
 *
 * Measurement mode: set WESTLANDS_CALIBRATION_MEASURE=1 to print the
 * per-seed survivor counts for seeds {42, 1337, 2025} and the seed-42
 * battle line (alive / host / damage taken / damage dealt) instead of
 * asserting. With OG_CALIBRATION_SEEDS also set (westlands_sim_fixture.h,
 * calibration_seeds()) it plays every listed seed instead and prints two
 * lines per row, CALIBN (survivors per seed) and CALIBN-TAKEN (the crew's
 * damage taken per seed); scripts/calibration/seed_table.py runs it and
 * compares two runs. It is a measuring tool for balance work: it asserts
 * nothing and runs only when asked.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include "westlands_sim_fixture.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iterator>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace {

using westlands_fixture::WestlandsCampaignTest;
using westlands_fixture::CurveBattle;

struct CurveLevel
{
    int level_id;
    int crew_level; // campaign_meta curve, upper value of ranges
};

// The difficulty-curve contract (campaign_meta.md): each level and the
// crew level a fresh team enters it at. 18 is the unused act gap.
constexpr CurveLevel kCurve[] = {
    {1, 1},  {2, 2},  {3, 2},  {4, 3},  {5, 3},  {6, 4},  {7, 4},
    {8, 5},  {9, 6},  {10, 5}, {11, 6}, {12, 6}, {13, 6}, {14, 7},
    {15, 7}, {16, 8}, {17, 8}, {19, 6}, {20, 7}, {21, 7}, {22, 8},
    {23, 8}, {24, 8}, {25, 9}, {26, 9},
};

constexpr int kCalibrationTicks = 600;

CurveBattle battle_at_600(int level_id, int crew_level, std::uint32_t seed)
{
    // The suite plays the shipped default (both settings on);
    // OG_CALIBRATION_<NAME>=0 measures the classic value
    // (westlands_sim_fixture.h).
    return westlands_fixture::mixed_crew_battle(level_id, crew_level, seed,
                                                kCalibrationTicks);
}

} // namespace

// Each original curve row still runs once with the same seed/ticks and
// assertions. Separate cases bound instrumentation cost without a sanitizer
// skip; the original semantic test ID owns partition zero.
//
// Twelve partitions, not four: under coverage instrumentation the four-way
// split left one case at 321 s (GitHub run 43221548149, 2026-11-12), which
// put its CTest entry at 525 s of a 600 s ceiling and made it the floor of
// the whole coverage lane. The cost is two rows, not the row count: scen7
// and scen16 are about half of the suite between them (30% and 20% of an
// uninstrumented run), and a stride of twelve gives each of them a case it
// shares with one light row. The rows, seed, ticks and assertions are
// unchanged.
namespace {
constexpr std::size_t kCurvePartitions = 12;

void check_curve_partition(std::size_t partition)
{
    ASSERT_LT(partition, kCurvePartitions)
        << "a partition past the stride plays no row and passes vacuously";
    const bool measure =
        std::getenv("WESTLANDS_CALIBRATION_MEASURE") != nullptr;
    const std::vector<std::uint32_t> seeds =
        measure ? westlands_fixture::calibration_seeds()
                : std::vector<std::uint32_t>{};
    if (measure && ::testing::Test::HasFailure())
        return; // calibration_seeds() named what is wrong with the list

    for (std::size_t index = partition; index < std::size(kCurve);
         index += kCurvePartitions)
    {
        const CurveLevel& lvl = kCurve[index];
        SCOPED_TRACE("scen" + std::to_string(lvl.level_id) + " at crew level " +
                     std::to_string(lvl.crew_level));
        if (measure && !seeds.empty())
        {
            std::vector<int> alive;
            std::vector<float> taken;
            for (const std::uint32_t seed : seeds)
            {
                const CurveBattle b =
                    battle_at_600(lvl.level_id, lvl.crew_level, seed);
                alive.push_back(b.alive);
                taken.push_back(b.crew_taken);
            }
            westlands_fixture::print_calibn_lines(
                "", std::format("level={} cl={}", lvl.level_id, lvl.crew_level),
                alive, taken);
            continue;
        }
        if (measure)
        {
            std::printf("CALIB level=%d cl=%d survivors@600:", lvl.level_id,
                        lvl.crew_level);
            for (std::uint32_t seed : {42u, 1337u, 2025u})
                std::printf(" %d", battle_at_600(lvl.level_id,
                                                 lvl.crew_level, seed).alive);
            const CurveBattle m =
                battle_at_600(lvl.level_id, lvl.crew_level, 42u);
            std::printf("  [seed42 alive=%d host=%d taken=%.0f dealt=%.0f]\n",
                        m.alive, m.host_alive, m.crew_taken, m.crew_dealt);
            std::fflush(stdout);
            continue;
        }
        const CurveBattle r = battle_at_600(lvl.level_id, lvl.crew_level, 42u);
        ASSERT_GE(r.alive, 0) << "level failed to load or deploy the crew";
        EXPECT_GT(r.host_alive, 0) << "the level must field an army";
        EXPECT_GT(r.crew_taken, 0.0f)
            << "the crew came home untouched: the level stopped biting (a "
               "damage sink that never lands, foes that never engage)";
        EXPECT_GT(r.crew_dealt, 0.0f)
            << "the crew never landed a hit in 600 ticks: it is not fighting "
               "the level at all";
    }
}
} // namespace

// ---------------------------------------------------------------------------
// The measured battle fields what the game fields. Every host scales the
// walkers each level of a mission placed once after the load
// (og::mission::scale_placed_walkers), so a foe asleep in an interior level
// has its full hit points when the company walks in. The crew deploy of the
// calibration battles must do the same, or every survivor count of a mission
// of several levels is measured against a weaker host than the player meets.
// ---------------------------------------------------------------------------
namespace {

struct PlacedStats
{
    int level_index = 0;
    float max_hitpoints = 0.0f;
    float hitpoints = 0.0f;
    float damage = 0.0f;
    float armor = 0.0f;
};

// Every live Living and generator of every level of `world`'s mission, by
// entity id.
std::map<std::uint32_t, PlacedStats> placed_stats(GameWorld& world)
{
    std::map<std::uint32_t, PlacedStats> out;
    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        GameWorld* level = og::mission::level_at(world, index);
        if (level == nullptr)
            continue;
        for (const auto& uptr : level->oblist)
        {
            const walker* w = uptr.get();
            if (w == nullptr || w->dead() ||
                (w->query_order() != Order::Living &&
                 w->query_order() != Order::Generator))
                continue;
            out[w->entity_id()] = PlacedStats{
                index, w->stats()->max_hitpoints(), w->stats()->hitpoints(),
                w->damage(), w->stats()->armor()};
        }
    }
    return out;
}

enum class Scaling
{
    None,     // as the file placed them
    GameLoad, // the pass every host runs after a load
    CrewDeploy, // the calibration battles' deploy
};

std::map<std::uint32_t, PlacedStats> mission_after(int level_id, Scaling how,
                                                   int crew_level)
{
    westlands_fixture::LoadedWestlandsLevel fx(
        level_id, 42u, westlands_fixture::calibration_settings());
    EXPECT_TRUE(fx.loaded);
    if (!fx.loaded)
        return {};
    GameWorld& world = fx.world();
    if (how == Scaling::GameLoad)
        og::mission::scale_placed_walkers(world);
    std::map<std::uint32_t, PlacedStats> placed = placed_stats(world);
    if (how == Scaling::CrewDeploy)
    {
        const std::vector<walker*> crew = westlands_fixture::deploy_crew(
            fx.level, world, {FAMILY_SOLDIER, FAMILY_ELF}, crew_level);
        EXPECT_EQ(2u, crew.size());
        placed = placed_stats(world);
        for (const walker* member : crew)
            if (member != nullptr)
                placed.erase(member->entity_id());
    }
    return placed;
}

} // namespace

TEST_F(WestlandsCampaignTest, the_measured_company_meets_every_level_scaled_as_the_game_loads_it)
{
    int interior_walkers = 0;
    int interior_raised = 0;
    for (const CurveLevel& lvl : kCurve)
    {
        SCOPED_TRACE("scen" + std::to_string(lvl.level_id));
        const auto as_placed = mission_after(lvl.level_id, Scaling::None, 0);
        const auto game = mission_after(lvl.level_id, Scaling::GameLoad, 0);
        const auto deployed =
            mission_after(lvl.level_id, Scaling::CrewDeploy, lvl.crew_level);
        ASSERT_FALSE(game.empty()) << "the mission fields no army";
        ASSERT_EQ(game.size(), deployed.size())
            << "the deploy changed which walkers the mission holds";
        for (const auto& [id, want] : game)
        {
            SCOPED_TRACE("entity " + std::to_string(id) + " in level index " +
                         std::to_string(want.level_index));
            const auto got = deployed.find(id);
            ASSERT_NE(deployed.end(), got);
            EXPECT_EQ(want.level_index, got->second.level_index);
            EXPECT_EQ(want.max_hitpoints, got->second.max_hitpoints);
            EXPECT_EQ(want.hitpoints, got->second.hitpoints);
            EXPECT_EQ(want.damage, got->second.damage);
            EXPECT_EQ(want.armor, got->second.armor);
            if (want.level_index == 0)
                continue;
            ++interior_walkers;
            const auto raw = as_placed.find(id);
            ASSERT_NE(as_placed.end(), raw);
            if (want.max_hitpoints != raw->second.max_hitpoints)
                ++interior_raised;
        }
    }
    // The comparison reaches the sleeping levels and their walkers really
    // take a level there: neither side of it is an unscaled world.
    EXPECT_GT(interior_walkers, 0)
        << "no mission of the curve places a walker in an interior level";
    EXPECT_GT(interior_raised, 0)
        << "the game's load scaled no walker of an interior level";
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(0));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_1)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(1));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_2)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(2));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_3)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(3));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_4)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(4));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_5)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(5));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_6)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(6));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_7)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(7));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_8)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(8));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_9)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(9));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_10)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(10));
}

TEST_F(WestlandsCampaignTest, curve_levels_load_field_an_army_and_fight_at_600_ticks_part_11)
{
    ASSERT_NO_FATAL_FAILURE(check_curve_partition(11));
}
