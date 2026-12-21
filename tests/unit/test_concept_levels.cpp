// Concept Playground campaign validation (dev-only, not shipped to players:
// composed into builtin-dev/). The five Z-axis demo
// levels (600-604 in builtin-dev/concept.glad) plus the scripted
// boss arena "The Ninefold Court" (605) are loaded through the production
// campaign-mount path and pinned against the authoring invariants
// tools/concept_mapgen promises: each demo a mission of two levels
// (the entry level and its interior level 1000 + 10 * number + 1) and grid
// geometry, the start markers, the seeded foes and pillar generators,
// briefing budgets, the exit chain (600→…→604→605, with the court looping
// home to 600), aligned stair pairs on the stack links that have them,
// pits that drop their fallers onto ground they can stand on, and
// every authored entity standing on ground its own footprint can occupy. The court's
// embedded pack (packs/concept.showcase/scripts/court.lua
// inside the .glad) is additionally pinned end to end: registered on
// mount, and its ward/judgment/victory phases driven through real sim
// ticks. This test is the regression pin for the committed package.
//
// The six epic war stories of stacked levels that used to ship here as levels
// 605-610 moved to builtin/westlands.glad
// (tools/westlands_mapgen, ids 15/14/8/6/17/7); that package is pinned by
// tests/unit/test_westlands_levels.cpp.

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/game_context.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/save_data.h>

#include "test_gameplay_context_scope.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Entity wiring: one shared loader for every level load (mirrors the
// production headless wiring; the concept levels use only stock families).
// ---------------------------------------------------------------------------
loader& concept_levels_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

void wire_concept_world_entity_services(GameWorld* world, LevelRuntimeData* level)
{
    (void)level;
    if (world == nullptr)
        return;
    loader* game_loader = &concept_levels_loader();
    world->entity_factory = [game_loader](Order order, std::int32_t family) {
        return game_loader->create_walker_owned(order, family);
    };
    world->entity_configurator =
        [game_loader](walker& entity, Order order,
                      std::int32_t family) -> const PixieData* {
        game_loader->set_walker(&entity, order, family);
        return game_loader->graphics_for(entity.query_order(), entity.family());
    };
    world->entity_derived_stats =
        [game_loader](walker* entity, Order order, std::int32_t family) {
            if (entity != nullptr)
                game_loader->set_derived_stats(entity, order, family);
        };
}

const LevelDataHooks& concept_levels_hooks()
{
    static const LevelDataHooks hooks = [] {
        LevelDataHooks h{};
        h.wire_world_entity_services = wire_concept_world_entity_services;
        return h;
    }();
    return hooks;
}

// Mounts the shipped concept campaign for the duration of one test and
// restores the previous mount in teardown.
class ConceptCampaignTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        restore_default_campaigns();
        previous_ = get_mounted_campaign();
        ASSERT_EQ(CampaignPackageIoError::None,
                  mount_campaign_package_with_error("concept"))
            << "builtin-dev/concept.glad should restore and mount";
    }

    void TearDown() override
    {
        (void)unmount_campaign_package_with_error("concept");
        if (!previous_.empty())
            (void)mount_campaign_package_with_error(previous_);
    }

private:
    std::string previous_;
};

// A campaign level loaded with full sim context.
struct LoadedConceptLevel
{
    LevelRuntimeData level;
    SaveData save;
    og::sim::SimEventLog events;
    FixedRandom rng{0};
    GameContext gc;
    ScopedGameplayContext gameplay;
    bool loaded = false;

    explicit LoadedConceptLevel(int id)
        : level(id, true, &concept_levels_hooks())
        , gameplay(level, save, events, cfg)
    {
        level.set_sim_context(&save, &events, &cfg);
        gc.rng = &rng;
        push_test_context(&gc);
        loaded = level.load();
    }

    ~LoadedConceptLevel() { pop_test_context(); }

    GameWorld& world() { return level.world(); }
};

// A file on disk, outside the virtual file system.
std::vector<std::uint8_t> read_disk_file(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                     std::istreambuf_iterator<char>());
}

struct ShippedDemoLevel
{
    int id;
    const char* title;
    // The interior level of the demo's mission (0: the level is alone): the
    // storey without the start marker, below the entry level (601-604) or
    // above it (600).
    int interior;
    bool interior_below;
    int grid_w;
    int grid_h;
    int start_markers;    // the demos deploy one start; the court a full crew
    int team1_livings;    // the seeded foes, over the whole mission
    int team1_generators; // the court's four warding pillars
    int exits;            // the exit that chains the tour onward
    // 603 goes down only by falling, so it carries no stair pair.
    bool stairs_every_boundary;
};

// The authored rosters (tools/concept_mapgen/main.cpp). Every pin is exact:
// the demos are tiny, deliberate teaching levels, and the court is the
// level-scripting showcase.
constexpr ShippedDemoLevel kDemoLevels[] = {
    {600, "Stairs", 7001, false, 24, 18, 1, 1, 0, 1, true},
    {601, "Mind the Gap", 7011, true, 28, 18, 1, 1, 0, 1, true},
    {602, "Glasshouse", 7021, true, 22, 16, 1, 1, 0, 1, true},
    {603, "Drop Zone", 7031, true, 22, 16, 1, 1, 0, 1, false},
    {604, "Arc Range", 7041, true, 30, 16, 1, 2, 0, 1, true},
    {605, "The Ninefold Court", 0, false, 30, 22, 8, 1, 4, 1, false},
};

// The levels of a loaded mission, in the order it holds them.
std::vector<GameWorld*> mission_levels(GameWorld& root)
{
    std::vector<GameWorld*> levels;
    for (int i = 0; i < og::mission::level_count(root); ++i)
        levels.push_back(og::mission::level_at(root, i));
    return levels;
}

// SCENARIO INFORMATION dialog budget: at most 33 characters per line.
constexpr std::size_t kBriefingLineBudget = 33;

} // namespace

TEST_F(ConceptCampaignTest, demo_levels_round_trip_the_authored_structure)
{
    for (const ShippedDemoLevel& expected : kDemoLevels)
    {
        SCOPED_TRACE("scen" + std::to_string(expected.id));
        LoadedConceptLevel fx(expected.id);
        ASSERT_TRUE(fx.loaded) << "level should load from the mounted campaign";
        GameWorld& world = fx.world();

        EXPECT_EQ(expected.title, world.title) << "shipped demo title";
        EXPECT_TRUE(fx.level.generated)
            << "mapgen output carries the SCEN_TYPE_GENERATED provenance "
               "mark (metadata-side, never world.type)";
        EXPECT_EQ(0, world.type & GameWorld::TYPE_INTERIOR) << "the entry level is listed";

        // The mission: the entry level, then its interior level.
        std::vector<int> ids;
        for (GameWorld* level : mission_levels(world))
            ids.push_back(level->id);
        std::vector<int> expected_ids{expected.id};
        if (expected.interior != 0)
            expected_ids.push_back(expected.interior);
        EXPECT_EQ(expected_ids, ids) << "the levels of the mission";
        if (expected.interior != 0)
        {
            GameWorld& interior = *og::mission::level_at(world, 1);
            EXPECT_NE(0, interior.type & GameWorld::TYPE_INTERIOR);
            EXPECT_EQ(std::string(expected.title) + " (level 2)", interior.title);
            GameWorld* const below = og::mission::level_below(world);
            GameWorld* const above = og::mission::level_above(world);
            EXPECT_EQ(expected.interior_below ? &interior : nullptr, below);
            EXPECT_EQ(expected.interior_below ? nullptr : &interior, above);
            const GameWorld::StackLink& link =
                expected.interior_below ? world.below_link : world.above_link;
            EXPECT_EQ(0, link.dx) << "the storeys lie square over each other";
            EXPECT_EQ(0, link.dy);
        }

        for (GameWorld* level : mission_levels(world))
        {
            SCOPED_TRACE("level " + std::to_string(level->id));
            // A level is one map: no image of a second map ships beside its
            // grid (the old two-storey demos carried one, <grid>_f1.png).
            const std::string grid = og::data::level_grid_name(level->id);
            EXPECT_TRUE(og::resources::exists(("pix/" + grid + ".png").c_str()));
            EXPECT_FALSE(og::resources::exists(("pix/" + grid + "_f1.png").c_str()))
                << "pix/" << grid << "_f1.png ships";
            EXPECT_TRUE(level->grid.valid()) << "the grid must round-trip";
            EXPECT_EQ(expected.grid_w, static_cast<int>(level->grid.w));
            EXPECT_EQ(expected.grid_h, static_cast<int>(level->grid.h));
        }
        EXPECT_FALSE(fx.level.description.empty()) << "teaching briefing";
        for (const std::string& line : fx.level.description)
        {
            EXPECT_LE(line.size(), kBriefingLineBudget)
                << "briefing line overflows the dialog: '" << line << "'";
        }

        int livings[MAX_TEAM + 1] = {};
        int generators[MAX_TEAM + 1] = {};
        int starts = 0;
        int entry_starts = 0;
        int exits = 0;
        for (GameWorld* level : mission_levels(world))
        {
            for (const auto& uptr : level->oblist)
            {
                walker* ob = uptr.get();
                if (ob == nullptr)
                    continue;
                const int team = ob->team_num() & 7;
                if (ob->query_order() == Order::Living)
                    ++livings[team];
                else if (ob->query_order() == Order::Generator)
                    ++generators[team];
                else if (ob->query_order() == Order::Special &&
                         ob->family() == FAMILY_RESERVED_TEAM && team == 0)
                {
                    ++starts;
                    entry_starts += (level == &world) ? 1 : 0;
                }
            }
            for (const auto& uptr : level->fxlist)
            {
                walker* ob = uptr.get();
                if (ob != nullptr && ob->query_order() == Order::Treasure &&
                    ob->family() == FAMILY_EXIT)
                {
                    ++exits;
                }
            }
        }
        EXPECT_EQ(expected.start_markers, starts) << "the player starts";
        EXPECT_EQ(starts, entry_starts) << "the start markers make the entry level";
        EXPECT_EQ(0, livings[0]) << "no placed team-0 livings in the tour";
        EXPECT_EQ(expected.team1_livings, livings[1]) << "the seeded foes";
        EXPECT_EQ(expected.team1_generators, generators[1])
            << "the court's warding pillars";
        EXPECT_EQ(expected.exits, exits) << "the exit chains the tour onward";
    }
}

// The tour's tail: Arc Range chains into the scripted showcase (604 → 605),
// and The Ninefold Court loops home to Stairs (605 → 600), keeping the
// whole chain inside the package.
TEST_F(ConceptCampaignTest, tour_tail_chains_through_the_court_and_home)
{
    const struct { int id; int destination; const char* why; } hops[] = {
        {604, 605, "Arc Range hands the tour to the court"},
        {605, 600, "the court loops home to Stairs"},
    };
    for (const auto& hop : hops)
    {
        SCOPED_TRACE("scen" + std::to_string(hop.id));
        LoadedConceptLevel fx(hop.id);
        ASSERT_TRUE(fx.loaded);
        walker* exit_ob = nullptr;
        for (const auto& uptr : fx.world().fxlist)
        {
            walker* ob = uptr.get();
            if (ob != nullptr && ob->query_order() == Order::Treasure &&
                ob->family() == FAMILY_EXIT)
            {
                exit_ob = ob;
                break;
            }
        }
        ASSERT_NE(nullptr, exit_ob) << "the level ships one exit";
        EXPECT_EQ(hop.destination, static_cast<int>(exit_ob->stats()->level()))
            << hop.why;
    }
}

TEST_F(ConceptCampaignTest, demo_levels_have_stairs_on_flagged_boundaries)
{
    for (const ShippedDemoLevel& expected : kDemoLevels)
    {
        if (!expected.stairs_every_boundary)
            continue;
        SCOPED_TRACE("scen" + std::to_string(expected.id));
        LoadedConceptLevel fx(expected.id);
        ASSERT_TRUE(fx.loaded);
        int links = 0;
        for (GameWorld* lo : mission_levels(fx.world()))
        {
            GameWorld* const hi = og::mission::level_above(*lo);
            if (hi == nullptr)
                continue;
            ++links;
            const PixieData& lg = lo->grid;
            const PixieData& hg = hi->grid;
            ASSERT_TRUE(lg.valid());
            ASSERT_TRUE(hg.valid());
            int pairs = 0;
            for (int ty = 0; ty < lg.h; ++ty)
                for (int tx = 0; tx < lg.w; ++tx)
                {
                    const int hx = tx + lo->above_link.dx;
                    const int hy = ty + lo->above_link.dy;
                    if (hx < 0 || hy < 0 || hx >= hg.w || hy >= hg.h)
                        continue;
                    if (lg.data[static_cast<std::size_t>(tx + ty * lg.w)] == PIX_ZSTAIR_UP &&
                        hg.data[static_cast<std::size_t>(hx + hy * hg.w)] == PIX_ZSTAIR_DOWN)
                        ++pairs;
                }
            EXPECT_GE(pairs, 1) << "the link " << lo->id << " -> " << hi->id
                                << " needs an aligned UP/DOWN stair pair";
        }
        EXPECT_EQ(1, links) << "the two levels are linked once";
    }
}

// Every level the campaign ships, the interior levels included, is a file
// the level writer wrote: read back and saved again it comes out byte for
// byte as shipped, its grid image too.
TEST_F(ConceptCampaignTest, every_shipped_level_saves_to_the_bytes_it_shipped_with)
{
    const std::string user = get_user_path();
    ASSERT_TRUE(og::resources::set_write_dir(user));
    create_dir(user + "temp");
    create_dir(user + "temp/scen");
    create_dir(user + "temp/pix");
    int resaved_id = 9761;
    int levels = 0;
    for (const ShippedDemoLevel& demo : kDemoLevels)
        for (const int id : {demo.id, demo.interior})
        {
            if (id == 0)
                continue;
            SCOPED_TRACE("level " + std::to_string(id));
            ++levels;
            const std::string file = "scen" + std::to_string(id) + ".fss";
            const std::vector<std::uint8_t> shipped =
                og::resources::read_file(("scen/" + file).c_str());
            ASSERT_GT(shipped.size(), 3u);
            EXPECT_EQ(demo.id == 605 ? 11 : 12, shipped[3])
                << "a level of a mission of two levels has its stack link";

            LevelRuntimeData level(id, true, &concept_levels_hooks());
            og::data::LevelFileMetadata metadata;
            ASSERT_TRUE(og::data::load_level(file, level.world(), metadata));
            EXPECT_EQ(og::data::level_grid_name(id), metadata.grid_file);
            const std::vector<std::uint8_t> grid =
                og::resources::read_file(("pix/" + metadata.grid_file + ".png").c_str());
            ASSERT_FALSE(grid.empty());

            // Saved under a scratch number into the write dir, beside (never
            // over) the mounted campaign.
            const std::string resaved = "scen" + std::to_string(resaved_id++) + ".fss";
            ASSERT_TRUE(og::data::save_level(level.world(), resaved, metadata));
            const std::string scen_path = user + "temp/scen/" + resaved;
            const std::string pix_path = user + "temp/pix/" + metadata.grid_file;
            const std::vector<std::uint8_t> written = read_disk_file(scen_path);
            const std::vector<std::uint8_t> written_grid = read_disk_file(pix_path + ".png");
            std::error_code ec;
            std::filesystem::remove(scen_path, ec);
            std::filesystem::remove(pix_path + ".png", ec);
            std::filesystem::remove(pix_path + "_d0.png", ec);
            EXPECT_EQ(shipped, written);
            EXPECT_EQ(grid, written_grid);
        }
    EXPECT_EQ(11, levels) << "six entry levels and five interior levels";
}

TEST_F(ConceptCampaignTest, demo_level_entities_stand_on_passable_ground)
{
    for (const ShippedDemoLevel& expected : kDemoLevels)
    {
        SCOPED_TRACE("scen" + std::to_string(expected.id));
        LoadedConceptLevel fx(expected.id);
        ASSERT_TRUE(fx.loaded);
        for (GameWorld* level : mission_levels(fx.world()))
        {
            GameWorld& world = *level;
            auto check_footing = [&](walker* ob)
            {
                if (ob == nullptr)
                    return;
                EXPECT_TRUE(world.query_grid_passable(
                    static_cast<float>(ob->xpos()),
                    static_cast<float>(ob->ypos()), ob))
                    << "order " << static_cast<int>(ob->query_order())
                    << " family " << static_cast<int>(ob->family()) << " at tile ("
                    << ob->xpos() / GRID_SIZE << ", " << ob->ypos() / GRID_SIZE
                    << ") level " << world.id << " stands on impassable ground";
                // Ground troops must not spawn hanging over an air hole.
                if (ob->query_order() == Order::Living &&
                    !ob->stats()->query_bit_flags(BIT_FLYING))
                {
                    const PixieData& g = world.grid;
                    const int tx = (ob->xpos() + ob->sizex() / 2) / GRID_SIZE;
                    const int ty = (ob->ypos() + ob->sizey() / 2) / GRID_SIZE;
                    ASSERT_TRUE(tx >= 0 && ty >= 0 && tx < g.w && ty < g.h);
                    EXPECT_NE(PIX_AIR, g.data[static_cast<std::size_t>(tx + ty * g.w)])
                        << "ground unit family " << static_cast<int>(ob->family())
                        << " spawns over air at tile (" << tx << ", " << ty
                        << ") level " << world.id;
                }
            };
            for (const auto& uptr : world.oblist)
                check_footing(uptr.get());
            for (const auto& uptr : world.fxlist)
                check_footing(uptr.get());
        }
    }
}

// A stair carries whoever stands on it and did not arrive by it, so a living
// placed on one is carried off as soon as it acts and never stands where its
// level put it (602's skeleton once stood on the stair under the glass and
// went up to the glass at once, and the hero who dropped in was nudged off
// the landing). No mission places a living on a stair cell of its level.
// Break: build_glasshouse putting the skeleton back on the stair at (10, 8).
TEST_F(ConceptCampaignTest, no_mission_places_a_living_on_a_stair)
{
    int livings = 0;
    int foes = 0;
    for (const ShippedDemoLevel& expected : kDemoLevels)
    {
        SCOPED_TRACE("scen" + std::to_string(expected.id));
        foes += expected.team1_livings;
        LoadedConceptLevel fx(expected.id);
        ASSERT_TRUE(fx.loaded);
        for (GameWorld* level : mission_levels(fx.world()))
        {
            const PixieData& g = level->grid;
            for (const auto& uptr : level->oblist)
            {
                walker* const ob = uptr.get();
                if (ob == nullptr || ob->query_order() != Order::Living)
                    continue;
                ++livings;
                const int tx = (ob->xpos() + ob->sizex() / 2) / GRID_SIZE;
                const int ty = (ob->ypos() + ob->sizey() / 2) / GRID_SIZE;
                ASSERT_TRUE(tx >= 0 && ty >= 0 && tx < g.w && ty < g.h);
                const unsigned char tile = g.data[static_cast<std::size_t>(tx + ty * g.w)];
                EXPECT_TRUE(tile != PIX_ZSTAIR_UP && tile != PIX_ZSTAIR_DOWN)
                    << "family " << static_cast<int>(ob->family()) << " stands on the stair at ("
                    << tx << ", " << ty << ") of level " << level->id;
            }
        }
    }
    EXPECT_GE(livings, foes) << "every seeded foe of every mission was looked at";
}

// The fall-line audit the generator's self-check runs, run on the shipped
// package as loaded: in the three demos built round a pit (601, 603 and
// 604), every air cell a ground walker can step into drops its faller onto
// ground it can stand on in the level below.
// Break: build_drop_zone painting a wall under a corner of the pit, with the
// generator's own fall-line audit taken out so that it writes the level.
TEST_F(ConceptCampaignTest, every_pit_lands_its_faller_on_standable_ground)
{
    int missions_with_a_pit = 0;
    for (const ShippedDemoLevel& expected : kDemoLevels)
    {
        SCOPED_TRACE("scen" + std::to_string(expected.id));
        LoadedConceptLevel fx(expected.id);
        ASSERT_TRUE(fx.loaded);
        bool pit = false;
        for (GameWorld* level : mission_levels(fx.world()))
        {
            const PixieData& g = level->grid;
            for (int i = 0; i < g.w * g.h; ++i)
                pit = pit || g.data[static_cast<std::size_t>(i)] == PIX_AIR;
        }
        missions_with_a_pit += pit ? 1 : 0;
        for (const std::string& err : og::mapgen::audit_fall_lines(fx.world()))
            ADD_FAILURE() << err;
    }
    EXPECT_EQ(3, missions_with_a_pit) << "the audit had the three pits to walk";
}

// ---------------------------------------------------------------------------
// The Ninefold Court's embedded level script (the scripting showcase).
// ---------------------------------------------------------------------------

namespace {

constexpr const char* kShowcasePackId = "concept.showcase";

std::vector<std::string> drain_notifications(og::sim::SimEventLog& events)
{
    std::vector<std::string> out;
    for (const og::sim::Event& ev : events.drain())
        if (ev.kind == og::sim::EventKind::Notification)
            out.push_back(ev.text);
    return out;
}

bool contains_text(const std::vector<std::string>& lines, const char* needle)
{
    for (const std::string& line : lines)
        if (line.find(needle) != std::string::npos)
            return true;
    return false;
}

} // namespace

// The .glad carries packs/concept.showcase/scripts/court.lua;
// campaign packs follow campaign mounts (test_campaign_packs.cpp pins the
// mechanism, this pins the shipped payload).
TEST_F(ConceptCampaignTest, court_embedded_pack_registers_on_mount)
{
    bool registered = false;
    for (const auto& script : og::script::pack_scripts())
        if (script.pack_id == kShowcasePackId)
            registered = true;
    EXPECT_TRUE(registered)
        << "mounting the concept campaign must register the embedded "
           "showcase pack's court.lua";
}

// Drives the court's whole scripted arc through real sim ticks: the ward
// stamped and announced at load, the pillar ledger, the ward failing with
// the last pillar, the ninefold judgment pulse on the 300-tick anchor, and
// the per-entity victory hook on the Magistrate's death. The engine's own
// win logic is untouched by the script, so this is pure decoration — but
// it is decoration the package promises, end to end.
TEST_F(ConceptCampaignTest, court_script_runs_the_ninefold_fight)
{
    LoadedConceptLevel fx(605);
    ASSERT_TRUE(fx.loaded);
    GameWorld& world = fx.world();

    walker* boss = nullptr;
    std::vector<walker*> pillars;
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob == nullptr)
            continue;
        if (ob->query_order() == Order::Living &&
            ob->family() == FAMILY_ARCHMAGE)
            boss = ob;
        else if (ob->query_order() == Order::Generator)
            pillars.push_back(ob);
        else if (ob->query_order() == Order::Special &&
                 ob->family() == FAMILY_RESERVED_TEAM)
        {
            // Production never ticks with live start markers (the crew
            // deploy consumes them); mirror that here.
            ob->set_dead(1);
        }
    }
    ASSERT_NE(nullptr, boss) << "the Magistrate holds the bench";
    ASSERT_EQ(4u, pillars.size()) << "four warding pillars";
    EXPECT_EQ("Magistrate", boss->stats()->name) << "named boss round-trips";
    EXPECT_EQ(ACT_GUARD, boss->act_type()) << "he sits the bench";
    EXPECT_TRUE(boss->guard_hold_post()) << "hold-post keeps him on the dais";
    EXPECT_FALSE(boss->stats()->query_bit_flags(BIT_INVINCIBLE))
        << "the ward is script-stamped, not level data";

    // Tick 1: on_load stamps the ward and announces the gimmick.
    world.tick();
    std::vector<std::string> lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "wards hold"))
        << "on_load announces the gimmick";
    EXPECT_TRUE(boss->stats()->query_bit_flags(BIT_INVINCIBLE))
        << "the Magistrate is warded while pillars stand";

    // One pillar falls. Generator deaths dispatch on_entity_death, so the
    // announcement lands during death() itself -- no tick has to elapse and
    // the script keeps no pillar ledger of its own.
    pillars[0]->set_dead(1);
    pillars[0]->death();
    lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "A pillar falls: 3 wards remain."))
        << "pillar fall is event-driven, not polled";
    EXPECT_TRUE(boss->stats()->query_bit_flags(BIT_INVINCIBLE));

    // The rest fall: the ward breaks on the last one, again immediately.
    for (std::size_t i = 1; i < pillars.size(); ++i)
    {
        pillars[i]->set_dead(1);
        pillars[i]->death();
    }
    lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "The wards fail"))
        << "last pillar drops the ward";
    EXPECT_FALSE(boss->stats()->query_bit_flags(BIT_INVINCIBLE))
        << "the Magistrate stands exposed";
    world.tick();

    // Let the pillar-death explosions burn out, then discard their events.
    while (world.level_tick_count() < 30u)
        world.tick();
    (void)fx.events.drain();

    // The judgment phase: a ninefold ring on the 300-tick anchor. The
    // explosions deal their damage on animation end, so give the pulse a
    // short settle window and count the DamageTile events it leaves.
    while (world.level_tick_count() < 300u)
        world.tick();
    lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "The Court passes judgment!"))
        << "the pulse announces itself on the 300-tick anchor";
    for (int settle = 0; settle < 40; ++settle)
        world.tick();
    int strikes = 0;
    for (const og::sim::Event& ev : fx.events.drain())
        if (ev.kind == og::sim::EventKind::DamageTile)
            ++strikes;
    EXPECT_EQ(9, strikes) << "the Court judges ninefold: eight ring "
                             "strikes and the center";

    // The Magistrate falls: the per-entity on_death hook (consumed on
    // fire) plays the victory beat.
    boss->set_dead(1);
    boss->death();
    lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "The Magistrate falls!"))
        << "victory fanfare";
    EXPECT_TRUE(contains_text(lines, "The Ninefold Court is broken."))
        << "victory notification";

    // The whole arc must have run without a single script error.
    for (const og::script::ScriptError& err :
         world.scripts().host().errors())
        ADD_FAILURE() << "script error at " << err.where << ": "
                      << err.message;
}

// The court's fourth scripted rule, and the one the fight test above never
// reaches because it breaks the pillars before they can work: every third
// generator spawn is promoted to an Adjutant through the generator
// `customize_spawn` hook. "Every third" is derived from the spawn's sim
// entity id (cookbook R6 forbids a mutable counter in a family hook), so the
// promotion is deterministic and identical on every peer.
//
// This drives it the way the game does — real ticks, real generator fire —
// rather than calling the hook by hand, because what is worth pinning is that
// the pillars' spawns arrive already promoted.
TEST_F(ConceptCampaignTest, court_pillars_promote_every_third_spawn)
{
    LoadedConceptLevel fx(605);
    ASSERT_TRUE(fx.loaded);
    GameWorld& world = fx.world();

    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        // Production never ticks with live start markers.
        if (ob != nullptr && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM)
            ob->set_dead(1);
    }

    // Let the pillars work. Generators fire on their own cadence, so this
    // runs until the first promotion lands rather than guessing a tick count.
    walker* adjutant = nullptr;
    int spawns = 0;
    for (unsigned t = 0; t < 900u && adjutant == nullptr; ++t)
    {
        world.tick();
        spawns = 0;
        for (const auto& uptr : world.oblist)
        {
            walker* ob = uptr.get();
            if (ob == nullptr || ob->dead() != 0 ||
                ob->query_order() != Order::Living || ob->team_num() == 0)
                continue;
            if (ob->family() == FAMILY_ARCHMAGE)
                continue;  // the Magistrate is authored, not spawned
            ++spawns;
            if (ob->stats()->name == std::string("Adjutant"))
                adjutant = ob;
        }
    }
    ASSERT_GT(spawns, 0) << "the pillars must actually raise something";
    ASSERT_NE(nullptr, adjutant)
        << "no spawn was promoted in 900 ticks: customize_spawn never fired, "
           "or the derived every-third rule stopped selecting anything";

    // The writ of office: extra rank, a speed bonus, a hardier body healed to
    // its new maximum, and a heavier blow.
    EXPECT_GE(adjutant->stats()->level(), 4)
        << "promotion adds three levels to the generator's own roll (>=1)";
    EXPECT_GT(adjutant->stepsize(), 0.0f);
    EXPECT_FLOAT_EQ(adjutant->stats()->max_hitpoints(),
                    adjutant->stats()->hitpoints())
        << "the promotion heals to the new maximum, so it is visible";

    // Striking one from the rolls is announced — the other half of the level
    // death hook, which only an Adjutant can reach.
    (void)fx.events.drain();
    adjutant->set_dead(1);
    adjutant->death();
    const std::vector<std::string> lines = drain_notifications(fx.events);
    EXPECT_TRUE(contains_text(lines, "An Adjutant is struck from the rolls."))
        << "the level death hook recognises its own promotions by name";

    for (const og::script::ScriptError& err :
         world.scripts().host().errors())
        ADD_FAILURE() << "script error at " << err.where << ": "
                      << err.message;
}

// ---------------------------------------------------------------------------
// The Low-Magic Clinic: the campaign-var-fenced capture rig on Stairs (600)
// (packs/concept.showcase/scripts/clinic.lua inside the .glad).
// ---------------------------------------------------------------------------

namespace {

// Live livings only, by stamped name -- the same census clinic.lua keeps.
walker* find_living_named(GameWorld& world, const char* name)
{
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob == nullptr || ob->dead() != 0)
            continue;
        if (ob->query_order() == Order::Living && ob->stats()->name == name)
            return ob;
    }
    return nullptr;
}

int count_livings_named(GameWorld& world, const char* name)
{
    int found = 0;
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob == nullptr || ob->dead() != 0)
            continue;
        if (ob->query_order() == Order::Living && ob->stats()->name == name)
            ++found;
    }
    return found;
}

// Live livings of another team than the players'.
int count_live_foes(GameWorld& world)
{
    int found = 0;
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob != nullptr && ob->dead() == 0 && ob->query_order() == Order::Living &&
            ob->team_num() != 0)
            ++found;
    }
    return found;
}

int count_text(const std::vector<std::string>& lines, const char* needle)
{
    int found = 0;
    for (const std::string& line : lines)
        if (line.find(needle) != std::string::npos)
            ++found;
    return found;
}

// Production never ticks with live start markers (the crew deploy consumes
// them); mirror that, as the court tests do.
void retire_start_markers(GameWorld& world)
{
    for (const auto& uptr : world.oblist)
    {
        walker* ob = uptr.get();
        if (ob != nullptr && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM)
            ob->set_dead(1);
    }
}

// Ticks to an absolute level tick, accumulating every notification emitted on
// the way (the log is drained by reading, so it has to be collected as it
// goes).
void tick_to(LoadedConceptLevel& fx, unsigned target,
             std::vector<std::string>& lines)
{
    while (fx.world().level_tick_count() < target)
    {
        fx.world().tick();
        for (std::string& line : drain_notifications(fx.events))
            lines.push_back(std::move(line));
    }
}

void expect_no_script_errors(GameWorld& world)
{
    for (const og::script::ScriptError& err : world.scripts().host().errors())
        ADD_FAILURE() << "script error at " << err.where << ": "
                      << err.message;
}

} // namespace

// The end-to-end pin for the cleric heal floor (PR #292, P5) AND for the rig
// that films it: a cleric holding 3 MP -- over HEAL's declared mp_cost of 2,
// under the 4 that would price the pool-scaled surcharge above zero -- heals
// its hurt neighbour for exactly level*5 through the real walker::special
// gate, driven from a level hook on a real campaign level.
//
// Both halves of the fence are here. With the campaign var unset, Stairs is
// stock: no rig, no notifications, the orc waiting in the level up the stair. That is not decoration -- campaigns/concept
// is walked by tooling and by the rest of this file, and a rig that staged
// itself unasked would change every one of those.
TEST_F(ConceptCampaignTest, clinic_rig_heals_a_thin_pool_patient_through_the_engine)
{
    // --- Control: clinic unset. The fence holds; Stairs plays as authored.
    {
        LoadedConceptLevel fx(600);
        ASSERT_TRUE(fx.loaded) << "Stairs should load from the mounted campaign";
        ASSERT_TRUE(fx.world().campaign_vars.empty())
            << "the control arm must run with no campaign decision at all";
        retire_start_markers(fx.world());

        std::vector<std::string> lines;
        tick_to(fx, 95u, lines);

        EXPECT_EQ(nullptr, find_living_named(fx.world(), "Clinic"))
            << "on_load is fenced on og.campaign_var('clinic'): an unset var "
               "must leave the level exactly as tools/concept_mapgen authored it";
        EXPECT_EQ(nullptr, find_living_named(fx.world(), "Patient"))
            << "no Patient either: the fence covers the whole staging";
        EXPECT_EQ(0, count_text(lines, "The clinic opens."))
            << "the rig must announce nothing when it is not staged";
        EXPECT_EQ(0, count_text(lines, "Cleric healed"))
            << "and cast nothing";
        GameWorld* upstairs = og::mission::level_by_id(fx.world(), 7001);
        ASSERT_NE(nullptr, upstairs) << "Stairs' interior level, up the stair";
        EXPECT_EQ(1, count_live_foes(*upstairs)) << "the orc waits upstairs";
        expect_no_script_errors(fx.world());
    }

    // --- Staged: clinic=1. The rig runs and the heal lands.
    LoadedConceptLevel fx(600);
    ASSERT_TRUE(fx.loaded) << "Stairs should load from the mounted campaign";
    fx.world().campaign_vars.emplace_back("clinic", 1);
    retire_start_markers(fx.world());

    std::vector<std::string> lines;
    tick_to(fx, 30u, lines);

    walker* clinic = find_living_named(fx.world(), "Clinic");
    ASSERT_NE(nullptr, clinic) << "on_load stages a cleric named Clinic";
    walker* patient = find_living_named(fx.world(), "Patient");
    ASSERT_NE(nullptr, patient) << "on_load stages a soldier named Patient";
    EXPECT_EQ(1, count_text(lines, "The clinic opens."))
        << "on_load announces itself exactly once";
    GameWorld* upstairs = og::mission::level_by_id(fx.world(), 7001);
    ASSERT_NE(nullptr, upstairs);
    EXPECT_EQ(0, count_live_foes(*upstairs))
        << "the clinic clears the orc out of the level up the stair, which the "
           "entry level's hooks reach through og.in_level";
    EXPECT_EQ(0, count_live_foes(fx.world()));
    EXPECT_EQ(4, static_cast<int>(clinic->stats()->level()))
        << "level 4 is what makes the heal exactly 20 (level*5)";
    EXPECT_FLOAT_EQ(120.0f, patient->stats()->max_hitpoints())
        << "the Patient is staged at 20 of 120";

    // Tick 30, the first cast. mp 3 clears walker::special's mp_cost gate (2)
    // and compute_heal_amount prices the surcharge at 0 (trunc(3)/4 == 0), so
    // the heal is base 0 + level*5 == 20 -- the exact case the fix restored.
    EXPECT_FLOAT_EQ(40.0f, patient->stats()->hitpoints())
        << "the first cast must LAND for level*5: a pool too thin to price "
           "the surcharge still pays the slot price and heals";
    EXPECT_EQ(1, count_text(lines, "Cleric healed 1 man!"))
        << "exactly one heal notification after the first cast";
    EXPECT_LE(clinic->stats()->magicpoints(), 3.0f)
        << "on_tick re-pins the pool into the 2..7 window the scene films";

    // A peer joining mid-level runs on_load again; the census keeps the rig
    // single. (This is the dispatch GameWorld::run_pending_level_on_load
    // latches away after the first tick.)
    og::script::hooks::level_load(&fx.world());
    EXPECT_EQ(1, count_livings_named(fx.world(), "Clinic"))
        << "on_load is idempotent by census: a second dispatch must not "
           "stage a second clinic";
    EXPECT_EQ(1, count_livings_named(fx.world(), "Patient"))
        << "nor a second patient";

    // Tick 90, the second cast on the 60-tick cadence.
    tick_to(fx, 90u, lines);
    patient = find_living_named(fx.world(), "Patient");
    ASSERT_NE(nullptr, patient) << "the Patient sits through the scene";
    EXPECT_FLOAT_EQ(60.0f, patient->stats()->hitpoints())
        << "the second cast lands another level*5 and nothing else moves the "
           "bar (the Patient's own regeneration is staged off)";
    EXPECT_EQ(2, count_text(lines, "Cleric healed 1 man!"))
        << "one notification per cast, on ticks 30 and 90";

    // Strike the cleric: on_tick's census finds nobody and the rig goes quiet
    // instead of erroring.
    clinic = find_living_named(fx.world(), "Clinic");
    ASSERT_NE(nullptr, clinic);
    clinic->set_dead(1);
    tick_to(fx, 155u, lines);
    patient = find_living_named(fx.world(), "Patient");
    ASSERT_NE(nullptr, patient);
    EXPECT_FLOAT_EQ(60.0f, patient->stats()->hitpoints())
        << "no cleric, no third heal";
    EXPECT_EQ(2, count_text(lines, "Cleric healed 1 man!"))
        << "the 150-tick cadence slot passes silently once the clinic is gone";

    expect_no_script_errors(fx.world());
}

// The fence is only usable because the campaign REGISTERS the var: a save's
// decision book is copied into the sim world filtered to the registered names
// (screen::sync_world_from_save_data and its headless twin), so an
// unregistered "clinic" would read 0 in every real session and
// OPENGLAD_DEMO_CAMPAIGN_STATE=clinic=1 would stage nothing at all.
TEST_F(ConceptCampaignTest, clinic_var_is_registered_without_giving_the_camp_a_book)
{
    const std::vector<std::string> vars =
        og::script::hooks::campaign_registered_vars();
    ASSERT_EQ(1u, vars.size())
        << "the concept campaign registers exactly the clinic rig's var";
    EXPECT_EQ("clinic", vars.front())
        << "the name the capture script seeds and clinic.lua fences on";

    og::script::hooks::CampaignPage root;
    EXPECT_FALSE(og::script::hooks::campaign_picker_page(std::string(), root))
        << "the rig's registration composes no page, so the Base Camp grows "
           "no book door for a dev-only capture campaign";
}
