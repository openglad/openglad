/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The level files of a mission (docs/multi-level-design.md, section 3): the
// stack links and the interior mark of a version-12 level file, the grid
// names, the level lists, loading a mission from its entry level, carrying a
// loaded mission into another world, and the exits of a mission.

#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mission_routes.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/game_context.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_selection.h>
#include <openglad/resources/og_file.h>
#include <openglad/resources/physfs_api.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/match_stage.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using og::data::LevelFileIoError;
using og::data::LevelFileMetadata;
using og::data::MissionLinkKind;
using og::data::MissionLoadError;
using og::data::MissionLoadMode;
using og::data::MissionLoadReport;
using Link = GameWorld::StackLink;

// A level number no test writes a file for.
constexpr int kNoSuchLevel = 9998;

std::string text(const Link& link)
{
    return std::format("{}:{}:{}", link.level_id, link.dx, link.dy);
}

std::string text(const og::data::DroppedMissionLink& dropped)
{
    return std::format("{} {} {} {}", dropped.level_id, static_cast<int>(dropped.kind),
                       dropped.target_id, static_cast<int>(dropped.why));
}

std::string dropped_text(MissionLinkKind kind, int level_id, int target_id, MissionLoadError why)
{
    return text(og::data::DroppedMissionLink{level_id, kind, target_id, why});
}

std::vector<std::string> dropped_texts(const MissionLoadReport& report)
{
    std::vector<std::string> out;
    for (const auto& dropped : report.dropped)
        out.push_back(text(dropped));
    return out;
}

std::string saved_path(const std::string& filename)
{
    return "temp/scen/" + filename;
}

std::vector<std::uint8_t> saved_bytes(const std::string& filename)
{
    return og::resources::read_file(saved_path(filename).c_str());
}

bool write_bytes(const std::string& filename, const std::vector<std::uint8_t>& bytes)
{
    return og::resources::write_file(saved_path(filename).c_str(), bytes.data(), bytes.size());
}

// Saves `world` as `filename` with grid `grid` through the production writer
// and returns the file's bytes (empty when the writer fails).
std::vector<std::uint8_t> save_bytes(GameWorld& world, const std::string& filename,
                                     const std::string& grid, bool generated = false)
{
    LevelFileMetadata metadata;
    metadata.grid_file = grid;
    metadata.generated = generated;
    if (!og::data::save_level(world, filename, metadata))
        return {};
    return saved_bytes(filename);
}

// Removes the grid planes a save wrote for `grid` to the write dir's
// temp/pix/ ("{grid}.png", "{grid}_f1.png", "{grid}_d0.png", ...).
void remove_saved_grids(const std::string& grid)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> written;
    for (const auto& entry : fs::directory_iterator(fs::path(get_user_path()) / "temp" / "pix", ec))
    {
        const std::string stem = entry.path().stem().string();
        if (entry.path().extension() == ".png" && (stem == grid || stem.starts_with(grid + "_")))
            written.push_back(entry.path());
    }
    for (const fs::path& path : written)
        fs::remove(path, ec);
}

std::array<short, 6> trailing_links(const std::vector<std::uint8_t>& bytes)
{
    std::array<short, 6> links{};
    std::memcpy(links.data(), bytes.data() + bytes.size() - sizeof(links), sizeof(links));
    return links;
}

void set_trailing_links(std::vector<std::uint8_t>& bytes, const std::array<short, 6>& links)
{
    std::memcpy(bytes.data() + bytes.size() - sizeof(links), links.data(), sizeof(links));
}

// One level file: its number, interior mark, mission rule bits, stack links,
// exit pads (to these levels, in this order), team-1 soldiers and team-0
// start markers.
struct LevelSpec
{
    int id = 0;
    bool interior = false;
    char rules = 0;
    Link below{};
    Link above{};
    std::vector<int> pads{};
    int soldiers = 0;
    int markers = 0;
};

// Saves `spec` as scen<id>.fss with grid mf<id> through the production writer
// into the write dir's temp/ tree.
bool write_level(const LevelSpec& spec)
{
    TestGameWorld tw(spec.id);
    GameWorld& w = tw.world();
    w.type = static_cast<char>(spec.rules | (spec.interior ? SCEN_TYPE_INTERIOR : 0));
    w.below_link = spec.below;
    w.above_link = spec.above;
    for (std::size_t i = 0; i < spec.pads.size(); ++i)
    {
        walker* pad = w.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        if (pad == nullptr)
            return false;
        pad->setxy(static_cast<short>(64 + 32 * (i % 16)), static_cast<short>(320 + 32 * (i / 16)));
        pad->stats()->set_level(spec.pads[i]);
    }
    for (int i = 0; i < spec.soldiers; ++i)
    {
        walker* soldier = w.add_ob(Order::Living, FAMILY_SOLDIER);
        if (soldier == nullptr)
            return false;
        soldier->set_team_num(1);
        soldier->setxy(static_cast<short>(64 + 32 * i), static_cast<short>(200));
    }
    for (int i = 0; i < spec.markers; ++i)
    {
        walker* marker = w.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
        if (marker == nullptr)
            return false;
        marker->set_team_num(0);
        marker->setxy(static_cast<short>(96 + 48 * i), static_cast<short>(128));
    }
    LevelFileMetadata metadata;
    metadata.grid_file = std::format("mf{}", spec.id);
    return og::data::save_level(w, std::format("scen{}.fss", spec.id), metadata);
}

bool write_levels(std::initializer_list<LevelSpec> specs)
{
    return std::all_of(specs.begin(), specs.end(), write_level);
}

// The mission of entry level 9811, whose order of discovery is not the order
// of its numbers' files: 9811 links down to 9812 and up to 9813 and has pads
// to 9814 and 9815; 9812 and 9814 both have a pad to 9816; 9813 has a pad
// back to 9811 and one out of the mission.
bool write_diamond()
{
    constexpr char kRules = SCEN_TYPE_CAN_EXIT | SCEN_TYPE_GEN_EXIT;
    return write_levels({
        {.id = 9811, .rules = kRules, .below = {9812, 1, 2}, .above = {9813, -3, 4},
         .pads = {9814, 9815}, .soldiers = 1},
        {.id = 9812, .interior = true, .rules = SCEN_TYPE_SAVE_ALL, .above = {9811, -1, -2},
         .pads = {9816}, .soldiers = 2},
        {.id = 9813, .interior = true, .below = {9811, 3, -4}, .pads = {9811, kNoSuchLevel},
         .soldiers = 1},
        {.id = 9814, .interior = true, .pads = {9816}},
        {.id = 9815, .interior = true},
        {.id = 9816, .interior = true},
    });
}

bool on_map(const GameWorld& level, const walker* w)
{
    return level.myobmap != nullptr &&
           level.myobmap->walker_to_pos.find(const_cast<walker*>(w)) !=
               level.myobmap->walker_to_pos.end();
}

int exit_pads(const GameWorld& level)
{
    return static_cast<int>(std::count_if(level.fxlist.begin(), level.fxlist.end(), [](const auto& ob) {
        return ob->query_order() == Order::Treasure && ob->family() == FAMILY_EXIT;
    }));
}

// Points the installed gameplay context at `world` for the scope.
class ScopedContextWorld
{
public:
    explicit ScopedContextWorld(GameWorld& world) : previous_(current_game->world)
    {
        current_game->world = &world;
    }
    ~ScopedContextWorld() { current_game->world = previous_; }
    ScopedContextWorld(const ScopedContextWorld&) = delete;
    ScopedContextWorld& operator=(const ScopedContextWorld&) = delete;

private:
    GameWorld* previous_ = nullptr;
};

// Installs `context` for the scope.
class ScopedContext
{
public:
    explicit ScopedContext(GameplayContext& context) : previous_(current_game)
    {
        current_game = &context;
    }
    ~ScopedContext() { current_game = previous_; }
    ScopedContext(const ScopedContext&) = delete;
    ScopedContext& operator=(const ScopedContext&) = delete;

private:
    GameplayContext* previous_ = nullptr;
};

// A team-0 hero of `root` moved into `member` wakes it at the end of the
// root's next tick, and the member takes its first turn on the tick after:
// the member is a level of the root's mission and runs with it.
void expect_member_runs(GameWorld& root, GameWorld& member)
{
    walker* hero = root.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, hero);
    hero->set_team_num(0);
    hero->setxy(64, 128);
    ASSERT_FALSE(og::mission::is_awake(member));
    ASSERT_TRUE(og::mission::move_now(*hero, member, 64, 128));
    root.tick();
    EXPECT_TRUE(og::mission::is_awake(member));
    root.tick();
    EXPECT_EQ(1u, member.level_tick_count());
}

// A level loaded through LevelRuntimeData::load, as the game loads one.
struct LoadedMission
{
    LevelRuntimeData level;
    SaveData save;
    og::sim::SimEventLog events;
    GameContext gc;
    ScopedGameplayContext gameplay;
    bool loaded = false;

    explicit LoadedMission(int id)
        : level(id, true, &headless_level_data_hooks()), gameplay(level, save, events, cfg)
    {
        level.world().rng_.state_ = 4242u;
        level.set_sim_context(&save, &events, &cfg);
        gc.rng = &level.world().rng_;
        push_test_context(&gc);
        loaded = level.load();
    }
    ~LoadedMission() { pop_test_context(); }
    LoadedMission(const LoadedMission&) = delete;
    LoadedMission& operator=(const LoadedMission&) = delete;
};

og::sim::LobbyCharacterSlot host_slot()
{
    og::sim::LobbyCharacterData character;
    character.guy_id = 100;
    character.name = "Host";
    character.family = FAMILY_SOLDIER;
    character.strength = 10;
    character.dexterity = 11;
    character.constitution = 12;
    character.intelligence = 13;
    character.armor = 14;
    character.level = 3;
    character.teamnum = 0;
    return {.slot_index = 0u, .character = character};
}

// Mounts the write dir's temp/ tree, so the production loader finds the
// level files this suite writes as scen/scen<N>.fss and their grids as
// pix/mf<N>.png, as it would in a mounted campaign package.
class MissionFiles : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const std::string user_path = get_user_path();
        ASSERT_TRUE(og::resources::set_write_dir(user_path));
        // Fails harmlessly when the user dir is still mounted.
        (void)og::resources::mount(user_path.c_str(), nullptr, 1);
        create_dir(user_path + "temp");
        create_dir(user_path + "temp/scen");
        create_dir(user_path + "temp/pix");
        temp_path_ = user_path + "temp";
        mounted_ = og::resources::mount(temp_path_.c_str(), nullptr, 1);
        ASSERT_TRUE(mounted_);
        og::data::clear_level_exit_cache();
    }

    void TearDown() override
    {
        og::data::clear_level_exit_cache();
        if (mounted_)
            (void)og::resources::unmount(temp_path_.c_str());
    }

private:
    std::string temp_path_;
    bool mounted_ = false;
};

} // namespace

// --- The version-12 level file -----------------------------------------------

TEST_F(MissionFiles, a_level_with_a_stack_link_saves_as_version_12_with_its_links_and_type)
{
    TestGameWorld tw(9701);
    GameWorld& w = tw.world();
    w.type = static_cast<char>(SCEN_TYPE_INTERIOR | SCEN_TYPE_CAN_EXIT);
    w.below_link = {9702, 3, -4};
    w.above_link = {9703, -5, 6};
    const std::vector<std::uint8_t> bytes = save_bytes(w, "scen9701.fss", "mf9701", true);
    ASSERT_GT(bytes.size(), 42u);
    EXPECT_EQ(12, bytes[3]);
    EXPECT_EQ(0xC1, bytes[42]) << "interior, generated and the free exit in the type byte";
    EXPECT_EQ((std::array<short, 6>{9702, 3, -4, 9703, -5, 6}), trailing_links(bytes));

    GameWorld loaded(0);
    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::None;
    ASSERT_TRUE(og::data::load_level("scen9701.fss", loaded, metadata, &err))
        << static_cast<int>(err);
    EXPECT_EQ("9702:3:-4", text(loaded.below_link));
    EXPECT_EQ("9703:-5:6", text(loaded.above_link));
    EXPECT_EQ(static_cast<char>(SCEN_TYPE_INTERIOR | SCEN_TYPE_CAN_EXIT), loaded.type);
    EXPECT_TRUE(metadata.generated);
}

TEST_F(MissionFiles, version_12_is_the_version_11_file_with_the_two_links_after_it)
{
    TestGameWorld tw(9704);
    GameWorld& w = tw.world();
    walker* soldier = w.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, soldier);
    soldier->set_team_num(1);
    soldier->setxy(64, 64);
    PixieData& decor = w.decor;
    decor.frames = 1;
    decor.w = w.grid.w;
    decor.h = w.grid.h;
    decor.data = std::make_unique<unsigned char[]>(
        static_cast<std::size_t>(w.grid.w) * static_cast<std::size_t>(w.grid.h));
    decor.data[7] = DECOR_TORCH1;

    const std::vector<std::uint8_t> v11 = save_bytes(w, "scen9704.fss", "mf9704");
    w.below_link = {9705, 1, 2};
    w.above_link = {9706, -3, 4};
    const std::vector<std::uint8_t> v12 = save_bytes(w, "scen9705.fss", "mf9704");
    ASSERT_GT(v11.size(), 4u);
    ASSERT_EQ(11, v11[3]);
    ASSERT_EQ(12, v12[3]);
    ASSERT_EQ(v11.size() + 12, v12.size());
    EXPECT_TRUE(std::equal(v11.begin(), v11.begin() + 3, v12.begin()));
    EXPECT_TRUE(std::equal(v11.begin() + 4, v11.end(), v12.begin() + 4))
        << "everything between the version byte and the links is the version-11 file";
    EXPECT_EQ((std::array<short, 6>{9705, 1, 2, 9706, -3, 4}), trailing_links(v12));
}

TEST_F(MissionFiles, a_level_with_no_link_keeps_its_old_version_and_bytes)
{
    TestGameWorld tw(9707);
    GameWorld& w = tw.world();
    const std::vector<std::uint8_t> plain = save_bytes(w, "scen9707.fss", "mf9707");
    ASSERT_GT(plain.size(), 42u);
    EXPECT_EQ(9, plain[3]);

    w.type = SCEN_TYPE_INTERIOR;
    std::vector<std::uint8_t> interior = save_bytes(w, "scen9708.fss", "mf9707");
    ASSERT_EQ(plain.size(), interior.size()) << "an interior level with no link is version 9 too";
    EXPECT_EQ(0x80, interior[42]);
    interior[42] = 0;
    EXPECT_EQ(plain, interior) << "the interior mark is the one byte that differs";
}

TEST_F(MissionFiles, a_shipped_level_with_no_link_saves_to_the_bytes_it_shipped_with)
{
    og::test::ScopedCampaignMountState mount_restore;
    og::test::ScopedPackStoreState pack_store_restore;
    restore_default_campaigns();

    // Files the writer wrote before version 12, one for each version a
    // shipped level with no stack link still has. (The concept campaign's
    // levels of two floors were the shipped version-10 files; they are
    // missions of one-floor levels now, and ConceptCampaignTest resaves
    // those.)
    struct ShippedLevel
    {
        const char* campaign;
        int id;
        int version;
        const char* what;
    };
    constexpr ShippedLevel kShipped[] = {
        {"gladiator", 14, 9, "one floor, nothing newer"},
        {"concept", 605, 11, "one floor with decor"},
    };
    int resaved_id = 9741;
    for (const ShippedLevel& level : kShipped)
    {
        SCOPED_TRACE(std::format("{} level {}: {}", level.campaign, level.id, level.what));
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error(level.campaign));
        const std::string file = std::format("scen{}.fss", level.id);
        const std::vector<std::uint8_t> shipped =
            og::resources::read_file(("scen/" + file).c_str());
        ASSERT_GT(shipped.size(), 3u);
        ASSERT_EQ(level.version, shipped[3]);

        TestGameWorld tw(level.id);
        LevelFileMetadata metadata;
        ASSERT_TRUE(og::data::load_level(file, tw.world(), metadata));
        const std::string resaved = std::format("scen{}.fss", resaved_id++);
        const bool saved = og::data::save_level(tw.world(), resaved, metadata);
        remove_saved_grids(metadata.grid_file);
        ASSERT_TRUE(saved);
        EXPECT_EQ(shipped, saved_bytes(resaved));
    }
}

// The numbers 32000 to 32015 are ordinary level numbers: a link to one is
// written as it stands, as a link to any number a link can hold is.
// Break: the writer writing a link to 32000-32015 as no link (the links read
// -1 and the file is version 9).
TEST_F(MissionFiles, a_link_to_any_number_up_to_32767_is_written_as_it_stands)
{
    TestGameWorld tw(9709);
    GameWorld& w = tw.world();
    for (const short number : {short{31999}, short{32000}, short{32015}, short{32016},
                               short{kMaxLinkedLevelNumber}})
    {
        w.below_link = {number, 1, 1};
        w.above_link = {number, 2, 2};
        const std::vector<std::uint8_t> bytes = save_bytes(w, "scen9710.fss", "mf9709");
        ASSERT_FALSE(bytes.empty()) << number;
        EXPECT_EQ(12, bytes[3]) << number;
        EXPECT_EQ((std::array<short, 6>{number, 1, 1, number, 2, 2}), trailing_links(bytes))
            << number;
    }
}

TEST_F(MissionFiles, a_link_to_level_zero_or_below_reads_as_no_link)
{
    TestGameWorld tw(9712);
    GameWorld& w = tw.world();
    w.below_link = {9713, 1, 1};
    std::vector<std::uint8_t> bytes = save_bytes(w, "scen9712.fss", "mf9712");
    ASSERT_FALSE(bytes.empty());
    set_trailing_links(bytes, {0, 5, 6, -7, 8, 9});
    ASSERT_TRUE(write_bytes("scen9712.fss", bytes));

    GameWorld loaded(0);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9712.fss", loaded, metadata));
    EXPECT_EQ("-1:0:0", text(loaded.below_link));
    EXPECT_EQ("-1:0:0", text(loaded.above_link));
}

TEST_F(MissionFiles, a_version_12_file_whose_floor_count_is_not_one_does_not_load)
{
    TestGameWorld tw(9714);
    GameWorld& w = tw.world();
    w.below_link = {9715, 0, 0};
    const std::vector<std::uint8_t> bytes = save_bytes(w, "scen9714.fss", "mf9714");
    ASSERT_GT(bytes.size(), 14u);
    // The floor count byte, its one decor flag, then the 12 link bytes.
    const std::size_t floor_count_at = bytes.size() - 14;
    ASSERT_EQ(1, bytes[floor_count_at]);
    for (const std::uint8_t floors : {std::uint8_t{0}, std::uint8_t{2}})
    {
        std::vector<std::uint8_t> patched = bytes;
        patched[floor_count_at] = floors;
        ASSERT_TRUE(write_bytes("scen9714.fss", patched));
        GameWorld loaded(0);
        LevelFileMetadata metadata;
        LevelFileIoError err = LevelFileIoError::None;
        EXPECT_FALSE(og::data::load_level("scen9714.fss", loaded, metadata, &err))
            << static_cast<int>(floors);
        EXPECT_EQ(LevelFileIoError::ParseFailed, err) << static_cast<int>(floors);
    }
}

TEST_F(MissionFiles, a_version_12_level_round_trips_and_its_objects_have_no_floor_or_height)
{
    TestGameWorld tw(9716);
    GameWorld& w = tw.world();
    w.below_link = {9717, 2, -2};
    walker* soldier = w.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, soldier);
    soldier->set_team_num(1);
    soldier->setxy(64, 64);
    const std::vector<std::uint8_t> flat = save_bytes(w, "scen9716.fss", "mf9716");
    soldier->set_worldz(7.0f);
    const std::vector<std::uint8_t> raised = save_bytes(w, "scen9718.fss", "mf9716");
    ASSERT_GT(flat.size(), 75u);
    EXPECT_EQ(flat, raised) << "a version-12 object's height is not written";

    // The one object's record starts after the 49-byte header: order, family,
    // x, y, team, facing, command, level (2), name (12), then its reserved
    // bytes, whose first three held the floor and height in versions 10 and 11.
    ASSERT_EQ(static_cast<std::uint8_t>(Order::Living), flat[49]);
    ASSERT_EQ(FAMILY_SOLDIER, flat[50]);
    std::vector<std::uint8_t> patched = flat;
    patched[72] = 3;
    patched[73] = 9;
    ASSERT_TRUE(write_bytes("scen9719.fss", patched));

    TestGameWorld reader(9719);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9719.fss", reader.world(), metadata));
    ASSERT_EQ(1u, reader.world().oblist.size());
    EXPECT_EQ(0.0f, reader.world().oblist.front()->worldz());

    // Loaded and saved, then loaded and saved again: the same bytes.
    TestGameWorld first(9716);
    ASSERT_TRUE(og::data::load_level("scen9716.fss", first.world(), metadata));
    EXPECT_EQ("9717:2:-2", text(first.world().below_link));
    const std::vector<std::uint8_t> once = save_bytes(first.world(), "mf_once.fss", metadata.grid_file);
    ASSERT_GT(once.size(), 4u);
    EXPECT_EQ(12, once[3]);
    TestGameWorld second(9716);
    ASSERT_TRUE(og::data::load_level("mf_once.fss", second.world(), metadata));
    EXPECT_EQ(once, save_bytes(second.world(), "mf_twice.fss", metadata.grid_file));
}

// --- Old files of several floors --------------------------------------------

namespace {

// A level file as tests/fixtures/old_floors holds it: the old writer's own
// files of several floors. scen9661 is a version-10 file of two floors and
// scen9662 a version-11 file of three; their grid planes are gone, since the
// loader opens none of them.
std::vector<std::uint8_t> old_floors_file(const std::string& name)
{
    std::ifstream in(std::string(OG_OLD_FLOORS_DIR) + "/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A seed of the scenario fuzzer's corpus (tests/fuzz/corpus/scenario).
std::vector<std::uint8_t> fuzz_seed(const std::string& name)
{
    std::ifstream in(std::string(OG_FUZZ_SCENARIO_CORPUS_DIR) + "/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The one error the loader gives for a file of several floors.
std::string stacked_floors_refusal(int level_id, int floors)
{
    return std::format("Level {} was saved with {} stacked floors. This version of the game "
                       "reads one level per file.",
                       level_id, floors);
}

bool holds_nothing(const GameWorld& world)
{
    return world.mission() == nullptr && world.oblist.empty() && world.fxlist.empty() &&
           world.weaplist.empty();
}

// A 12 x 12 grid of grass with `tile` at (x, y).
PixieData grass_grid(int x, int y, unsigned char tile)
{
    auto* cells = new unsigned char[12 * 12];
    std::fill_n(cells, 12 * 12, static_cast<unsigned char>(PIX_GRASS1));
    cells[y * 12 + x] = tile;
    return PixieData(1, 12, 12, cells);
}

walker* named_living(GameWorld& level, int family, const char* name, short x, short y)
{
    walker* ob = level.add_ob(Order::Living, family);
    if (ob == nullptr)
        return nullptr;
    ob->set_team_num(1);
    ob->setxy(x, y);
    ob->stats()->name = name;
    return ob;
}

// The mission the old file scen9661 held on its two floors, as two
// version-12 level files: entry level `entry`, 12 x 12 grass with a stair up
// at (4, 4), a team-0 start marker at (32, 32), "Stray", a soldier at
// (144, 32), and "Downstairs", an archer at (32, 144); and above it interior
// level `upper`, the same grass with a stair down at (4, 4) and "Upstairs",
// a soldier at (144, 144). The three are of team 1.
bool write_two_storeys(int entry, int upper)
{
    {
        TestGameWorld tw(entry);
        GameWorld& w = tw.world();
        w.grid = grass_grid(4, 4, PIX_ZSTAIR_UP);
        w.above_link = Link{static_cast<short>(upper), 0, 0};
        walker* marker = w.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
        if (marker == nullptr || named_living(w, FAMILY_SOLDIER, "Stray", 144, 32) == nullptr ||
            named_living(w, FAMILY_ARCHER, "Downstairs", 32, 144) == nullptr)
            return false;
        marker->set_team_num(0);
        marker->setxy(32, 32);
        if (save_bytes(w, std::format("scen{}.fss", entry), std::format("mf{}", entry)).empty())
            return false;
    }
    TestGameWorld tw(upper);
    GameWorld& w = tw.world();
    w.grid = grass_grid(4, 4, PIX_ZSTAIR_DOWN);
    w.type = SCEN_TYPE_INTERIOR;
    w.below_link = Link{static_cast<short>(entry), 0, 0};
    if (named_living(w, FAMILY_SOLDIER, "Upstairs", 144, 144) == nullptr)
        return false;
    return !save_bytes(w, std::format("scen{}.fss", upper), std::format("mf{}", upper)).empty();
}

std::vector<std::string> names(const GameWorld::EntityList& list)
{
    std::vector<std::string> out;
    for (const auto& ob : list)
        out.push_back(ob->stats()->name);
    return out;
}

} // namespace

// A level file holds one level. The old writer's files of two and three
// floors, and the fuzzer's seed of two, are refused at their floor count with
// one error that names the level and the floors, before the loader makes
// anything from them or opens a grid: by the file reader, and by the mission
// loader as play loads a mission (strict) and as the editor opens one
// (lenient). The world they were read into holds no mission and no object.
// Break: drop the refusal of a floor count above one in read_level_body (the
// file is read as one floor: its objects are made and its grid is missing).
TEST_F(MissionFiles, an_old_file_of_several_floors_is_refused_with_its_level_and_floors_named)
{
    struct OldFile
    {
        int id;
        std::vector<std::uint8_t> bytes;
        int floors;
    };
    const std::vector<OldFile> files = {
        {9661, old_floors_file("scen9661.fss"), 2},
        {9662, old_floors_file("scen9662.fss"), 3},
        {9671, fuzz_seed("v10_two_floors.fss"), 2},
    };
    for (const OldFile& file : files)
    {
        SCOPED_TRACE(file.id);
        ASSERT_GT(file.bytes.size(), 4u);
        ASSERT_TRUE(write_bytes(std::format("scen{}.fss", file.id), file.bytes));
        const std::string refusal = stacked_floors_refusal(file.id, file.floors);

        TestGameWorld tw(file.id);
        LevelFileMetadata metadata;
        LevelFileIoError err = LevelFileIoError::None;
        testing::internal::CaptureStderr();
        const bool loaded =
            og::data::load_level(std::format("scen{}.fss", file.id), tw.world(), metadata, &err);
        std::string log = testing::internal::GetCapturedStderr();
        EXPECT_FALSE(loaded);
        EXPECT_EQ(LevelFileIoError::ParseFailed, err);
        EXPECT_NE(std::string::npos, log.find(refusal)) << log;
        EXPECT_EQ(std::string::npos, log.find("grid file")) << "no grid is opened: " << log;
        EXPECT_TRUE(holds_nothing(tw.world()));

        for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
        {
            TestGameWorld root(1);
            MissionLoadReport report;
            testing::internal::CaptureStderr();
            EXPECT_FALSE(og::data::load_mission(file.id, root.world(), metadata, &report, mode));
            log = testing::internal::GetCapturedStderr();
            EXPECT_EQ(MissionLoadError::LevelFile, report.error);
            EXPECT_EQ(file.id, report.level_id);
            EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error);
            EXPECT_NE(std::string::npos, log.find(refusal)) << log;
            EXPECT_TRUE(holds_nothing(root.world()));
        }
    }
}

// Play loads a level through the level runtime: an old file of several floors
// does not load there either, says why, and leaves its world with nothing of
// the file.
// Break: drop the refusal of a floor count above one in read_level_body.
TEST_F(MissionFiles, the_play_loader_refuses_an_old_file_of_several_floors)
{
    for (const auto& [id, floors] : {std::pair{9661, 2}, std::pair{9662, 3}})
    {
        SCOPED_TRACE(id);
        ASSERT_TRUE(write_bytes(std::format("scen{}.fss", id),
                                old_floors_file(std::format("scen{}.fss", id))));
        testing::internal::CaptureStderr();
        LoadedMission mission(id);
        const std::string log = testing::internal::GetCapturedStderr();
        EXPECT_FALSE(mission.loaded);
        EXPECT_EQ(LevelRuntimeData::IoError::ParseFailed, mission.level.last_io_error());
        EXPECT_NE(std::string::npos, log.find(stacked_floors_refusal(id, floors))) << log;
        EXPECT_TRUE(holds_nothing(mission.level.world()));
    }
}

// An old file of several floors marked interior, reached by a pad of another
// level, is refused as that mission's level: the mission does not load.
TEST_F(MissionFiles, an_old_file_of_several_floors_reached_by_a_pad_fails_the_mission)
{
    std::vector<std::uint8_t> bytes = old_floors_file("scen9661.fss");
    ASSERT_GT(bytes.size(), 42u);
    bytes[42] = static_cast<std::uint8_t>(SCEN_TYPE_INTERIOR); // the type byte
    ASSERT_TRUE(write_bytes("scen9665.fss", bytes));
    ASSERT_TRUE(write_levels({{.id = 9664, .pads = {9665}, .soldiers = 1}}));

    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(9664);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        testing::internal::CaptureStderr();
        EXPECT_FALSE(og::data::load_mission(9664, tw.world(), metadata, &report, mode));
        const std::string log = testing::internal::GetCapturedStderr();
        EXPECT_EQ(MissionLoadError::LevelFile, report.error);
        EXPECT_EQ(9665, report.level_id);
        EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error);
        EXPECT_NE(std::string::npos, log.find(stacked_floors_refusal(9665, 2))) << log;
        EXPECT_TRUE(holds_nothing(tw.world()));
    }
}

// A version-10 file the writer wrote (its guard holds its post) says it has
// two floors, and its second floor's grid plane lies beside it: it is
// refused. The same file saying one floor loads, and saves back to the bytes
// it was read from.
// Break: drop the refusal of a floor count above one in read_level_body.
TEST_F(MissionFiles, a_version_10_file_of_two_floors_is_refused_and_of_one_floor_loads)
{
    std::vector<std::uint8_t> one_floor;
    {
        TestGameWorld tw(9761);
        walker* guard = named_living(tw.world(), FAMILY_SOLDIER, "Guard", 64, 64);
        ASSERT_NE(nullptr, guard);
        guard->set_guard_hold_post(true);
        one_floor = save_bytes(tw.world(), "scen9761.fss", "mf9761");
    }
    ASSERT_GT(one_floor.size(), 4u);
    ASSERT_EQ(10, one_floor[3]);
    ASSERT_EQ(1, one_floor.back()) << "the floor count";
    std::vector<std::uint8_t> two_floors = one_floor;
    two_floors.back() = 2;
    ASSERT_TRUE(write_bytes("scen9762.fss", two_floors));
    const std::vector<std::uint8_t> grid = og::resources::read_file("temp/pix/mf9761.png");
    ASSERT_FALSE(grid.empty());
    ASSERT_TRUE(og::resources::write_file("temp/pix/mf9761_f1.png", grid.data(), grid.size()));

    TestGameWorld refused(9762);
    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::None;
    testing::internal::CaptureStderr();
    EXPECT_FALSE(og::data::load_level("scen9762.fss", refused.world(), metadata, &err));
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
    EXPECT_NE(std::string::npos, log.find(stacked_floors_refusal(9762, 2))) << log;
    EXPECT_TRUE(holds_nothing(refused.world()));

    TestGameWorld loaded(9761);
    ASSERT_TRUE(og::data::load_level("scen9761.fss", loaded.world(), metadata));
    EXPECT_EQ(nullptr, loaded.world().mission());
    ASSERT_EQ(1u, loaded.world().oblist.size());
    EXPECT_TRUE(loaded.world().oblist.front()->guard_hold_post());
    EXPECT_EQ(one_floor, save_bytes(loaded.world(), "scen9763.fss", "mf9761"));
    remove_saved_grids("mf9761");
}

// A version 10 or 11 file of one floor loads as it did: the floor byte of
// each object is read and not used (an object whose byte names floor 7 is
// made on the one floor, at its place), a floor count of 0 reads as one
// floor, and a version-11 file's one decor plane, "{grid}_d0", is its
// level's decor.
// Break: read_level_planes reading the decor plane "{grid}_d1" (the decor
// plane is missing).
TEST_F(MissionFiles, a_version_10_or_11_file_of_one_floor_loads_its_objects_grid_and_decor)
{
    TestGameWorld tw(9765);
    GameWorld& w = tw.world();
    w.grid = grass_grid(2, 3, PIX_WATER1);
    walker* guard = named_living(w, FAMILY_SOLDIER, "Guard", 96, 64);
    ASSERT_NE(nullptr, guard);
    guard->set_guard_hold_post(true);
    const std::vector<std::uint8_t> v10 = save_bytes(w, "scen9765.fss", "mf9765");
    ASSERT_GT(v10.size(), 73u);
    ASSERT_EQ(10, v10[3]);
    auto* decor = new unsigned char[12 * 12];
    std::fill_n(decor, 12 * 12, static_cast<unsigned char>(DECOR_NONE));
    decor[1 * 12 + 1] = DECOR_SHRUB;
    w.decor = PixieData(1, 12, 12, decor);
    const std::vector<std::uint8_t> v11 = save_bytes(w, "scen9766.fss", "mf9766");
    ASSERT_GT(v11.size(), 73u);
    ASSERT_EQ(11, v11[3]);
    ASSERT_EQ(1, v11[v11.size() - 2]) << "the floor count";
    ASSERT_EQ(1, v11.back()) << "the decor flag";

    // The one object's record starts after the 49-byte header; its floor
    // byte is the first of its reserved bytes, 23 bytes in.
    std::vector<std::uint8_t> floor_seven = v10;
    floor_seven[72] = 7;
    std::vector<std::uint8_t> no_floor_count = v10;
    no_floor_count.back() = 0;
    std::vector<std::uint8_t> v11_floor_seven = v11;
    v11_floor_seven[72] = 7;
    struct Variant
    {
        const char* what;
        const std::vector<std::uint8_t>* bytes;
        int id;
        bool decor;
    };
    const Variant variants[] = {
        {"version 10", &v10, 9767, false},
        {"version 10, its object's floor byte 7", &floor_seven, 9768, false},
        {"version 10, a floor count of 0", &no_floor_count, 9769, false},
        {"version 11", &v11, 9770, true},
        {"version 11, its object's floor byte 7", &v11_floor_seven, 9771, true},
    };
    for (const Variant& variant : variants)
    {
        SCOPED_TRACE(variant.what);
        ASSERT_TRUE(write_bytes(std::format("scen{}.fss", variant.id), *variant.bytes));
        TestGameWorld loaded(variant.id);
        LevelFileMetadata metadata;
        ASSERT_TRUE(og::data::load_level(std::format("scen{}.fss", variant.id), loaded.world(),
                                         metadata));
        const GameWorld& level = loaded.world();
        EXPECT_EQ(nullptr, level.mission());
        ASSERT_EQ((std::vector<std::string>{"Guard"}), names(level.oblist));
        EXPECT_EQ(96, level.oblist.front()->xpos());
        EXPECT_EQ(64, level.oblist.front()->ypos());
        EXPECT_TRUE(level.oblist.front()->guard_hold_post());
        EXPECT_TRUE(on_map(level, level.oblist.front().get()));
        ASSERT_TRUE(level.grid.valid());
        EXPECT_EQ(12, level.grid.w);
        EXPECT_EQ(12, level.grid.h);
        EXPECT_EQ(PIX_WATER1, level.grid.data[3 * 12 + 2]);
        EXPECT_EQ(PIX_GRASS1, level.grid.data[0]);
        ASSERT_EQ(variant.decor, level.decor.valid());
        if (variant.decor)
        {
            EXPECT_EQ(DECOR_SHRUB, level.decor.data[1 * 12 + 1]);
            EXPECT_EQ(DECOR_NONE, level.decor.data[0]);
        }
    }
    remove_saved_grids("mf9765");
    remove_saved_grids("mf9766");
}

// The mission the old file scen9661 held, from two version-12 files: a hero
// on the entry level's stair up takes it to the level above, onto the same
// tile.
// Break: og::mission::stair_link (or the exit-tile check) not moving a
// walker on PIX_ZSTAIR_UP of a level with a link above.
TEST_F(MissionFiles, a_hero_takes_the_stair_of_a_loaded_mission_to_the_level_above)
{
    ASSERT_TRUE(write_two_storeys(9881, 9882));
    LoadedMission loaded(9881);
    ASSERT_TRUE(loaded.loaded);
    GameWorld& root = loaded.level.world();
    ASSERT_EQ(2, og::mission::level_count(root));
    GameWorld* upper = og::mission::level_by_id(root, 9882);
    ASSERT_NE(nullptr, upper);

    walker* hero = nullptr;
    {
        og::mission::MissionLevelScope in_root(root);
        hero = root.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, hero);
        hero->set_team_num(0);
        hero->set_sizex(16);
        hero->set_sizey(16);
        hero->set_act_type(ACT_CONTROL);
        hero->setxy(4 * GRID_SIZE, 4 * GRID_SIZE);
    }

    root.tick();
    EXPECT_EQ(upper, og::mission::level_of(*hero)) << "the stair up of the entry level leads up";
    EXPECT_EQ(4 * GRID_SIZE, hero->xpos());
    EXPECT_EQ(4 * GRID_SIZE, hero->ypos());
}

// The mission loader names every walker's level in its spawn point once the
// mission is in (design 7.4): "Upstairs", placed in the interior level above
// the entry level, has a spawn point in that level, and the entry level's
// walkers keep the entry level. With respawns on Everyone, Upstairs shot dead
// by a sentry in its level comes back there, at its post.
// Break: MissionLoader::run without og::mission::note_spawn_levels (the spawn
// point names the entry level, and Upstairs comes back in the entry level).
TEST_F(MissionFiles, a_foe_placed_in_an_interior_level_respawns_in_that_level)
{
    ASSERT_TRUE(write_two_storeys(9883, 9884));
    LoadedMission loaded(9883);
    ASSERT_TRUE(loaded.loaded);
    GameWorld& root = loaded.level.world();
    ASSERT_EQ(2, og::mission::level_count(root));
    ASSERT_NE(nullptr, og::mission::level_by_id(root, 9884));
    GameWorld& upper = *og::mission::level_by_id(root, 9884);
    ASSERT_EQ(1, og::mission::index_of(upper));
    ASSERT_EQ((std::vector<std::string>{"Upstairs"}), names(upper.oblist));
    const std::vector<std::string> entry_names = names(root.oblist);
    EXPECT_EQ(1, std::ranges::count(entry_names, "Stray"));
    EXPECT_EQ(1, std::ranges::count(entry_names, "Downstairs"));
    EXPECT_EQ(0, std::ranges::count(entry_names, "Upstairs"));
    walker* upstairs = upper.oblist.front().get();
    EXPECT_EQ(1, upstairs->spawn_level());
    EXPECT_EQ(144, upstairs->spawn_x());
    EXPECT_EQ(144, upstairs->spawn_y());
    for (const auto& ob : root.oblist)
        EXPECT_EQ(0, ob->spawn_level()) << ob->stats()->name;

    root.respawn_mode = og::sim::kRespawnModeEveryone;
    root.ctf_requested_respawn_ticks = 12;
    const int family = upstairs->family();
    upstairs->stats()->set_hitpoints(1.0f);
    for (GameWorld* posted : {&root, &upper})
    {
        og::mission::MissionLevelScope in_level(*posted);
        walker* sentry = posted->add_ob(Order::Living, FAMILY_ARCHER);
        ASSERT_NE(nullptr, sentry);
        sentry->set_team_num(0);
        sentry->set_act_type(ACT_GUARD);
        sentry->set_guard_hold_post(true);
        sentry->stats()->set_hitpoints(5000.0f);
        sentry->setxy(16, 144);
    }

    for (int t = 0; t < 600 && !upstairs->dead(); ++t)
        root.tick();
    ASSERT_TRUE(upstairs->dead()) << "the sentry in its level shoots Upstairs";
    walker* back = nullptr;
    for (int t = 0; t < 40 && back == nullptr; ++t)
    {
        root.tick();
        for (const auto& ob : upper.oblist)
        {
            if (ob.get() != upstairs && !ob->dead() && ob->team_num() == 1 && ob->family() == family)
                back = ob.get();
        }
    }
    ASSERT_NE(nullptr, back) << "Upstairs comes back in its level";
    EXPECT_EQ(144, back->xpos());
    EXPECT_EQ(144, back->ypos());
    EXPECT_EQ(1, back->spawn_level());
}

// The numbers 32000 to 32015 are ordinary level numbers: a stack link and an
// exit pad to interior levels so numbered bring them into the mission.
// Break: the mission loader opening no file for a number from 32000 to
// 32015 (the link names a missing level).
TEST_F(MissionFiles, interior_levels_numbered_32000_and_32015_join_a_mission_like_any_other)
{
    ASSERT_TRUE(write_levels({
        {.id = 9866, .below = {32000, 0, 0}, .pads = {32015}, .soldiers = 1},
        {.id = 32000, .interior = true, .above = {9866, 0, 0}},
        {.id = 32015, .interior = true},
    }));
    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(9866);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        ASSERT_TRUE(og::data::load_mission(9866, tw.world(), metadata, &report, mode));
        EXPECT_TRUE(report.dropped.empty());
        ASSERT_EQ(3, og::mission::level_count(tw.world()));
        EXPECT_EQ(32000, og::mission::level_at(tw.world(), 1)->id);
        EXPECT_EQ(32015, og::mission::level_at(tw.world(), 2)->id);
        EXPECT_EQ("32000:0:0", text(tw.world().below_link));
        ASSERT_EQ(2u, report.member_metadata.size());
        EXPECT_EQ("mf32000", report.member_metadata[0].grid_file);
        EXPECT_EQ("mf32015", report.member_metadata[1].grid_file);
    }
}

TEST_F(MissionFiles, the_grid_name_of_a_level_is_scen_and_four_digits_then_lv_and_five)
{
    EXPECT_EQ("scen0001", og::data::level_grid_name(1));
    EXPECT_EQ("scen0820", og::data::level_grid_name(820));
    EXPECT_EQ("scen9999", og::data::level_grid_name(9999));
    EXPECT_EQ("lv10000", og::data::level_grid_name(10000));
    EXPECT_EQ("lv32767", og::data::level_grid_name(32767));
}

TEST_F(MissionFiles, the_type_peek_reads_the_raw_type_byte_and_refuses_what_the_loader_refuses)
{
    const auto peek = [](const std::string& stem, unsigned char expected_type) {
        unsigned char type = 0xEE;
        const LevelFileIoError err = og::data::load_scenario_type_with_error(stem, type);
        EXPECT_EQ(expected_type, type) << stem;
        return err;
    };
    const auto header = [](std::uint8_t version, std::size_t filler, int type) {
        std::vector<std::uint8_t> bytes = {'F', 'S', 'S', version};
        bytes.resize(bytes.size() + filler, 'x');
        if (type >= 0)
            bytes.push_back(static_cast<std::uint8_t>(type));
        return bytes;
    };

    EXPECT_EQ(LevelFileIoError::OpenReadFailed, peek(std::format("scen{}", kNoSuchLevel), 0));
    EXPECT_EQ(LevelFileIoError::OpenReadFailed, peek("../scen9723", 0));

    ASSERT_TRUE(write_bytes("scen9723.fss", {'F', 'S'}));
    EXPECT_EQ(LevelFileIoError::ParseFailed, peek("scen9723", 0));
    ASSERT_TRUE(write_bytes("scen9723.fss", {'X', 'Y', 'Z', 12}));
    EXPECT_EQ(LevelFileIoError::InvalidHeader, peek("scen9723", 0));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(13, 38, 0x80)));
    EXPECT_EQ(LevelFileIoError::UnsupportedVersion, peek("scen9723", 0));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(1, 38, 0x80)));
    EXPECT_EQ(LevelFileIoError::UnsupportedVersion, peek("scen9723", 0));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(4, 8, -1)));
    EXPECT_EQ(LevelFileIoError::None, peek("scen9723", 0)) << "version 4 has no type byte";
    ASSERT_TRUE(write_bytes("scen9723.fss", header(5, 8, 0x80)));
    EXPECT_EQ(LevelFileIoError::None, peek("scen9723", 0x80)) << "version 5 has no title";
    EXPECT_TRUE(og::data::level_is_interior(9723));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(12, 38, -1)));
    EXPECT_EQ(LevelFileIoError::ParseFailed, peek("scen9723", 0));
    EXPECT_FALSE(og::data::level_is_interior(9723));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(12, 38, 0xC0)));
    EXPECT_EQ(LevelFileIoError::None, peek("scen9723", 0xC0));
    EXPECT_TRUE(og::data::level_is_interior(9723));
    ASSERT_TRUE(write_bytes("scen9723.fss", header(12, 38, 0x40)));
    EXPECT_EQ(LevelFileIoError::None, peek("scen9723", 0x40));
    EXPECT_FALSE(og::data::level_is_interior(9723));
}

// --- The level lists ---------------------------------------------------------

TEST_F(MissionFiles, the_level_lists_leave_interior_levels_out_and_the_full_list_keeps_them)
{
    ASSERT_TRUE(write_levels({{.id = 9731}, {.id = 9732, .interior = true}}));
    // A file whose header does not read is listed, as it always was.
    ASSERT_TRUE(write_bytes("scen9733.fss", {'j', 'u', 'n', 'k'}));

    const std::list<int> levels = list_levels();
    const std::vector<int> levels_v = list_levels_v();
    const std::vector<int> all = list_all_level_numbers();
    const auto has = [](const auto& list, int id) {
        return std::find(list.begin(), list.end(), id) != list.end();
    };
    EXPECT_TRUE(has(levels, 9731));
    EXPECT_FALSE(has(levels, 9732));
    EXPECT_TRUE(has(levels, 9733));
    EXPECT_EQ(std::vector<int>(levels.begin(), levels.end()), levels_v);
    EXPECT_TRUE(has(all, 9731));
    EXPECT_TRUE(has(all, 9732));
    EXPECT_TRUE(has(all, 9733));
    // The full list less the interior levels, in the same order.
    std::vector<int> playable;
    std::copy_if(all.begin(), all.end(), std::back_inserter(playable),
                 [](int id) { return !og::data::level_is_interior(id); });
    EXPECT_EQ(playable, levels_v);
    EXPECT_TRUE(std::is_sorted(levels_v.begin(), levels_v.end()));
    EXPECT_TRUE(std::is_sorted(all.begin(), all.end()));
}

// --- Loading a mission -------------------------------------------------------

TEST_F(MissionFiles, a_level_with_no_link_and_no_pad_into_an_interior_level_loads_alone)
{
    ASSERT_TRUE(write_levels({
        {.id = 9801, .pads = {9802, kNoSuchLevel}, .soldiers = 2},
        {.id = 9802},
    }));
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9801, root, metadata, &report));
    EXPECT_EQ(9801, root.id);
    EXPECT_EQ(1, og::mission::level_count(root)) << "pads to other playable levels lead out";
    EXPECT_EQ(nullptr, root.mission()) << "a level that loads alone has no mission object";
    EXPECT_EQ(2u, root.oblist.size());
    EXPECT_EQ(2, exit_pads(root));
    EXPECT_EQ("mf9801", metadata.grid_file);
    EXPECT_EQ(MissionLoadError::None, report.error);
    EXPECT_TRUE(report.member_metadata.empty());
    EXPECT_TRUE(report.dropped.empty());
}

TEST_F(MissionFiles, a_mission_is_loaded_breadth_first_from_its_entry_level)
{
    ASSERT_TRUE(write_diamond());
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9811, root, metadata, &report));

    // The entry level, its links (below, above), its pads in object order,
    // then what the first of those reaches.
    const std::vector<int> expected = {9811, 9812, 9813, 9814, 9815, 9816};
    ASSERT_EQ(static_cast<int>(expected.size()), og::mission::level_count(root));
    for (int i = 0; i < og::mission::level_count(root); ++i)
        EXPECT_EQ(expected[static_cast<std::size_t>(i)], og::mission::level_at(root, i)->id) << i;
    ASSERT_EQ(expected.size() - 1, report.member_metadata.size());
    for (std::size_t i = 1; i < expected.size(); ++i)
        EXPECT_EQ(std::format("mf{}", expected[i]), report.member_metadata[i - 1].grid_file);
    EXPECT_EQ("mf9811", metadata.grid_file);
    EXPECT_TRUE(report.dropped.empty());
    EXPECT_EQ("9812:1:2", text(root.below_link));
    EXPECT_EQ("9813:-3:4", text(root.above_link));
    EXPECT_EQ("9811:-1:-2", text(og::mission::level_by_id(root, 9812)->above_link));
    EXPECT_EQ(og::mission::level_by_id(root, 9812), og::mission::level_below(root));
    EXPECT_EQ(og::mission::level_by_id(root, 9813), og::mission::level_above(root));
}

TEST_F(MissionFiles, each_loaded_level_holds_its_objects_on_its_own_map_with_ids_unique_across_the_mission)
{
    ASSERT_TRUE(write_diamond());
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_mission(9811, root, metadata));
    EXPECT_EQ(&root, current_game->world) << "the context is the root's again";

    const std::vector<std::size_t> soldiers = {1, 2, 1, 0, 0, 0};
    std::set<std::uint32_t> ids;
    std::size_t objects = 0;
    for (int i = 0; i < og::mission::level_count(root); ++i)
    {
        GameWorld& level = *og::mission::level_at(root, i);
        EXPECT_EQ(soldiers[static_cast<std::size_t>(i)], level.oblist.size()) << level.id;
        for (const auto& ob : level.oblist)
        {
            EXPECT_TRUE(on_map(level, ob.get())) << level.id;
            for (int j = 0; j < og::mission::level_count(root); ++j)
            {
                if (j != i)
                {
                    EXPECT_FALSE(on_map(*og::mission::level_at(root, j), ob.get())) << level.id;
                }
            }
        }
        for (const auto* list : {&level.oblist, &level.fxlist})
        {
            for (const auto& ob : *list)
            {
                ids.insert(ob->entity_id());
                ++objects;
            }
        }
    }
    EXPECT_EQ(10u, objects) << "4 soldiers and 6 pads";
    EXPECT_EQ(objects, ids.size()) << "every object of the mission has its own id";
}

TEST_F(MissionFiles, every_loaded_level_takes_the_entry_levels_rules_and_settings_and_keeps_its_interior_mark)
{
    ASSERT_TRUE(write_diamond());
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    root.gameplay_fixes = 7;
    root.new_specials = 5;
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_mission(9811, root, metadata));

    EXPECT_EQ(static_cast<char>(SCEN_TYPE_CAN_EXIT | SCEN_TYPE_GEN_EXIT), root.type);
    for (int i = 1; i < og::mission::level_count(root); ++i)
    {
        const GameWorld& level = *og::mission::level_at(root, i);
        EXPECT_EQ(static_cast<char>(SCEN_TYPE_INTERIOR | SCEN_TYPE_CAN_EXIT | SCEN_TYPE_GEN_EXIT),
                  level.type)
            << level.id << ": the file's own rule bits give way to the entry level's";
        EXPECT_EQ(7, level.gameplay_fixes) << level.id;
        EXPECT_EQ(5, level.new_specials) << level.id;
    }
}

// Break: dropping the arrival-spot note from the mission's loader (every
// level then has none, and a pad with no pad back lands at the centre).
TEST_F(MissionFiles, loading_a_mission_notes_each_levels_first_team_zero_marker_as_its_arrival_spot)
{
    ASSERT_TRUE(write_levels({
        {.id = 9781, .below = {9782, 0, 0}, .pads = {9783}, .markers = 1},
        {.id = 9782, .interior = true, .above = {9781, 0, 0}},
        {.id = 9783, .interior = true, .pads = {kNoSuchLevel}, .markers = 2},
    }));
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_mission(9781, root, metadata));
    ASSERT_EQ(3, og::mission::level_count(root));
    const og::mission::Mission* mission = root.mission();
    ASSERT_NE(nullptr, mission);

    const auto box = [](const og::mission::ArrivalSpot* spot) {
        return spot == nullptr ? std::string("none")
                               : std::format("{},{} {}x{}", spot->x, spot->y, spot->w, spot->h);
    };
    const auto first_marker = [](const GameWorld& level) {
        for (const auto& ob : level.oblist)
        {
            if (ob->query_order() == Order::Special && ob->family() == FAMILY_RESERVED_TEAM)
                return std::format("{},{} {}x{}", ob->xpos(), ob->ypos(), ob->sizex(), ob->sizey());
        }
        return std::string("none");
    };
    EXPECT_EQ(first_marker(root), box(mission->arrival_spot(0)));
    EXPECT_EQ("none", box(mission->arrival_spot(1))) << "a level with no team-0 marker has no spot";
    GameWorld& padded = *og::mission::level_by_id(root, 9783);
    EXPECT_EQ("96,128", first_marker(padded).substr(0, 6));
    EXPECT_EQ(first_marker(padded), box(mission->arrival_spot(2)))
        << "the first of the level's two markers, read from its file";

    // The team takes the markers (they are swept as the team stands on them);
    // the spot stays, and a pad into 9783 lands on it, not at the centre.
    walker* hero = root.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, hero);
    hero->set_team_num(0);
    for (const auto& ob : padded.oblist)
        ob->set_dead(1);
    const auto landing = og::mission::pad_arrival(root, padded, *hero);
    EXPECT_EQ(96 + (padded.oblist.front()->sizex() - hero->sizex()) / 2, landing.first);
    EXPECT_EQ(128 + (padded.oblist.front()->sizey() - hero->sizey()) / 2, landing.second);
}

TEST_F(MissionFiles, a_link_to_a_missing_level_fails_a_strict_load_and_is_dropped_by_a_lenient_one)
{
    ASSERT_TRUE(write_levels({{.id = 9821, .below = {kNoSuchLevel, 0, 0}, .soldiers = 1}}));
    {
        TestGameWorld tw(1);
        GameWorld& root = tw.world();
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(9821, root, metadata, &report));
        EXPECT_EQ(MissionLoadError::MissingLevel, report.error);
        EXPECT_EQ(9821, report.level_id);
        EXPECT_EQ(kNoSuchLevel, report.target_id);
        EXPECT_EQ(LevelFileIoError::OpenReadFailed, report.file_error);
        EXPECT_TRUE(root.oblist.empty()) << "a failed load leaves the root cleared";
        EXPECT_EQ(1, og::mission::level_count(root));
        EXPECT_EQ(&root, current_game->world);
    }
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9821, root, metadata, &report, MissionLoadMode::Lenient));
    EXPECT_EQ(MissionLoadError::None, report.error);
    EXPECT_FALSE(root.below_link.present());
    EXPECT_EQ(1u, root.oblist.size());
    EXPECT_EQ(std::vector<std::string>{dropped_text(MissionLinkKind::Below, 9821, kNoSuchLevel,
                                                    MissionLoadError::MissingLevel)},
              dropped_texts(report));
}

TEST_F(MissionFiles, a_link_to_a_level_that_is_not_interior_fails_a_strict_load_and_is_dropped_by_a_lenient_one)
{
    ASSERT_TRUE(write_levels({
        {.id = 9831, .above = {9832, 2, 2}},
        {.id = 9832, .below = {9831, -2, -2}},
    }));
    {
        TestGameWorld tw(1);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(9831, tw.world(), metadata, &report));
        EXPECT_EQ(MissionLoadError::NotInterior, report.error);
        EXPECT_EQ(9831, report.level_id);
        EXPECT_EQ(9832, report.target_id);
        EXPECT_EQ(LevelFileIoError::None, report.file_error);
    }
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9831, root, metadata, &report, MissionLoadMode::Lenient));
    EXPECT_EQ(1, og::mission::level_count(root));
    EXPECT_FALSE(root.above_link.present());
    EXPECT_EQ(std::vector<std::string>{dropped_text(MissionLinkKind::Above, 9831, 9832,
                                                    MissionLoadError::NotInterior)},
              dropped_texts(report));
}

TEST_F(MissionFiles, link_ends_that_disagree_fail_a_strict_load_and_are_dropped_by_a_lenient_one)
{
    ASSERT_TRUE(write_levels({
        // The offsets of the two ends must be opposite: dy is not.
        {.id = 9841, .below = {9842, 1, 1}},
        {.id = 9842, .interior = true, .above = {9841, -1, 1}},
        // Nor is dx here.
        {.id = 9843, .above = {9844, 2, 3}},
        {.id = 9844, .interior = true, .below = {9843, 2, -3}},
        // A link to the level itself has no other end.
        {.id = 9845, .above = {9845, 0, 0}},
    }));
    for (const int entry : {9841, 9843, 9845})
    {
        TestGameWorld tw(1);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(entry, tw.world(), metadata, &report)) << entry;
        EXPECT_EQ(MissionLoadError::LinkEndsDisagree, report.error) << entry;
        EXPECT_EQ(entry, report.level_id);
        EXPECT_EQ(1, og::mission::level_count(tw.world())) << entry;
    }

    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9841, root, metadata, &report, MissionLoadMode::Lenient));
    ASSERT_EQ(2, og::mission::level_count(root)) << "the level stays; its link goes";
    EXPECT_FALSE(root.below_link.present());
    EXPECT_FALSE(og::mission::level_by_id(root, 9842)->above_link.present());
    EXPECT_EQ((std::vector<std::string>{
                  dropped_text(MissionLinkKind::Below, 9841, 9842, MissionLoadError::LinkEndsDisagree),
                  dropped_text(MissionLinkKind::Above, 9842, 9841, MissionLoadError::LinkEndsDisagree),
              }),
              dropped_texts(report));

    TestGameWorld self(1);
    MissionLoadReport self_report;
    ASSERT_TRUE(og::data::load_mission(9845, self.world(), metadata, &self_report,
                                       MissionLoadMode::Lenient));
    EXPECT_FALSE(self.world().above_link.present());
    EXPECT_EQ(std::vector<std::string>{dropped_text(MissionLinkKind::Above, 9845, 9845,
                                                    MissionLoadError::LinkEndsDisagree)},
              dropped_texts(self_report));
}

TEST_F(MissionFiles, a_mission_of_more_than_32_levels_fails_a_strict_load_and_a_lenient_one_stops_at_32)
{
    LevelSpec entry{.id = 9901};
    for (int id = 9902; id <= 9933; ++id)
        entry.pads.push_back(id);
    ASSERT_TRUE(write_level(entry));
    ASSERT_TRUE(write_level({.id = 9902, .interior = true, .below = {9934, 0, 0}}));
    for (int id = 9903; id <= 9933; ++id)
        ASSERT_TRUE(write_level({.id = id, .interior = true}));
    ASSERT_TRUE(write_level({.id = 9934, .interior = true, .above = {9902, 0, 0}}));
    {
        TestGameWorld tw(1);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(9901, tw.world(), metadata, &report));
        EXPECT_EQ(MissionLoadError::TooManyLevels, report.error);
        EXPECT_EQ(9901, report.level_id);
        EXPECT_EQ(9933, report.target_id) << "the 32nd pad would be the 33rd level";
        EXPECT_EQ(1, og::mission::level_count(tw.world()));
    }
    TestGameWorld tw(1);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9901, root, metadata, &report, MissionLoadMode::Lenient));
    EXPECT_EQ(og::mission::kMaxLevels, og::mission::level_count(root));
    EXPECT_EQ(nullptr, og::mission::level_by_id(root, 9933));
    EXPECT_EQ(32, exit_pads(root)) << "the pad stays; it leads nowhere in this mission";
    EXPECT_FALSE(og::mission::level_by_id(root, 9902)->below_link.present());
    EXPECT_EQ((std::vector<std::string>{
                  dropped_text(MissionLinkKind::Pad, 9901, 9933, MissionLoadError::TooManyLevels),
                  dropped_text(MissionLinkKind::Below, 9902, 9934, MissionLoadError::TooManyLevels),
              }),
              dropped_texts(report));
}

TEST_F(MissionFiles, a_level_file_that_does_not_load_fails_the_mission_in_either_mode)
{
    ASSERT_TRUE(write_levels({
        {.id = 9851, .below = {9852, 0, 0}, .soldiers = 1},
        {.id = 9852, .interior = true, .above = {9851, 0, 0}},
    }));
    std::filesystem::remove(get_user_path() + "temp/pix/mf9852.png");
    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(1);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(9851, tw.world(), metadata, &report, mode));
        EXPECT_EQ(MissionLoadError::LevelFile, report.error);
        EXPECT_EQ(9852, report.level_id);
        EXPECT_EQ(0, report.target_id);
        EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error) << "its grid is gone";
        EXPECT_TRUE(tw.world().oblist.empty());
        EXPECT_EQ(1, og::mission::level_count(tw.world()));
    }

    TestGameWorld tw(1);
    LevelFileMetadata metadata;
    MissionLoadReport report;
    EXPECT_FALSE(og::data::load_mission(kNoSuchLevel, tw.world(), metadata, &report));
    EXPECT_EQ(MissionLoadError::LevelFile, report.error);
    EXPECT_EQ(kNoSuchLevel, report.level_id);
    EXPECT_EQ(LevelFileIoError::OpenReadFailed, report.file_error);
}

// --- Carrying a loaded mission ----------------------------------------------

TEST_F(MissionFiles, loading_a_mission_through_the_level_runtime_carries_it_into_its_world)
{
    ASSERT_TRUE(write_diamond());
    ASSERT_TRUE(write_levels({
        {.id = 9801},
        {.id = 9841, .below = {9842, 1, 1}},
        {.id = 9842, .interior = true, .above = {9841, -1, 1}},
    }));

    LoadedMission mission(9811);
    ASSERT_TRUE(mission.loaded);
    GameWorld& root = mission.level.world();
    ASSERT_EQ(6, og::mission::level_count(root));
    for (int i = 1; i < og::mission::level_count(root); ++i)
        EXPECT_EQ(&root, &og::mission::root_of(*og::mission::level_at(root, i))) << i;
    EXPECT_EQ("9812:1:2", text(root.below_link));
    EXPECT_EQ("9813:-3:4", text(root.above_link));
    expect_member_runs(root, *og::mission::level_by_id(root, 9813));

    // A lone level loaded into the same world leaves it a lone world.
    root.id = 9801;
    ASSERT_TRUE(mission.level.load());
    EXPECT_EQ(1, og::mission::level_count(root));
    EXPECT_EQ(nullptr, root.mission());
    EXPECT_FALSE(root.below_link.present());

    LoadedMission broken(9841);
    EXPECT_FALSE(broken.loaded);
    EXPECT_EQ(LevelRuntimeData::IoError::ParseFailed, broken.level.last_io_error())
        << "a mission whose links do not agree is a level that does not parse";
    LoadedMission missing(kNoSuchLevel);
    EXPECT_FALSE(missing.loaded);
    EXPECT_EQ(LevelRuntimeData::IoError::OpenReadFailed, missing.level.last_io_error());
}

TEST_F(MissionFiles, a_new_sim_context_reaches_every_level_of_the_mission)
{
    ASSERT_TRUE(write_diamond());
    LoadedMission mission(9811);
    ASSERT_TRUE(mission.loaded);
    GameWorld& root = mission.level.world();
    ASSERT_EQ(6, og::mission::level_count(root));

    // A launch that took a staged mission rewires it to the session's save,
    // event log and settings store.
    SaveData session_save;
    og::sim::SimEventLog session_events;
    cfg_store session_config;
    mission.level.set_sim_context(&session_save, &session_events, &session_config);
    for (int i = 0; i < og::mission::level_count(root); ++i)
    {
        GameplayContext context;
        ASSERT_TRUE(og::mission::level_at(root, i)->populate_gameplay_context(context)) << i;
        EXPECT_EQ(&session_save, context.save) << "level " << i;
        EXPECT_EQ(&session_events, context.sim_events) << "level " << i;
        EXPECT_EQ(&session_config, context.config) << "level " << i;
    }
}

TEST_F(MissionFiles, attaching_another_world_carries_the_mission_and_leaves_the_old_world_lone)
{
    ASSERT_TRUE(write_diamond());
    GameWorld external(77u);
    {
        // A mission the attached world held is dropped.
        auto stale = std::make_unique<GameWorld>(5u);
        stale->clear();
        stale->create_new_grid();
        stale->id = 5;
        ASSERT_NE(nullptr, og::mission::make_root(external).add_level(std::move(stale)));
    }
    LoadedMission mission(9811);
    ASSERT_TRUE(mission.loaded);
    GameWorld& owned = mission.level.world();
    GameWorld* const member = og::mission::level_by_id(owned, 9812);
    ASSERT_NE(nullptr, member);

    mission.level.attach_world(&external);
    ASSERT_EQ(&external, &mission.level.world());
    EXPECT_EQ(6, og::mission::level_count(external));
    EXPECT_EQ(nullptr, og::mission::level_by_id(external, 5));
    EXPECT_EQ(member, og::mission::level_by_id(external, 9812));
    EXPECT_EQ(&external, &og::mission::root_of(*member));
    EXPECT_EQ(nullptr, owned.mission()) << "the old world is left with no mission object";
    EXPECT_EQ(1, og::mission::level_count(owned));
    EXPECT_EQ("9812:1:2", text(external.below_link));
    walker* hero = nullptr;
    {
        ScopedContextWorld in_external(external);
        expect_member_runs(external, *member);
        const auto found = std::find_if(member->oblist.begin(), member->oblist.end(),
                                        [](const auto& ob) { return ob->team_num() == 0; });
        ASSERT_NE(member->oblist.end(), found);
        hero = found->get();
        // One move applied on a tick (the hero comes up to the entry level),
        // then one queued and not yet applied (back down).
        ASSERT_TRUE(og::mission::request_transfer(*hero, external, 64, 128,
                                                  og::mission::TransferKind::Stair));
        external.tick();
        ASSERT_EQ(&external, og::mission::level_of(*hero));
        ASSERT_TRUE(og::mission::request_transfer(*hero, *member, 64, 128,
                                                  og::mission::TransferKind::Stair));
    }
    const std::uint32_t hero_id = hero->entity_id();

    mission.level.attach_world(nullptr);
    EXPECT_EQ(6, og::mission::level_count(owned));
    EXPECT_EQ(&owned, &og::mission::root_of(*member));
    EXPECT_EQ(nullptr, external.mission()) << "the old world is left with no mission object";
    EXPECT_EQ(1, og::mission::level_count(external));
    // The mission goes on where it was: the level that woke stays awake, the
    // last tick's move keeps its outcome, and the queued move comes along and
    // is applied on the next tick.
    EXPECT_TRUE(og::mission::is_awake(*member));
    ASSERT_NE(nullptr, owned.mission());
    EXPECT_EQ(og::mission::TransferOutcome::Moved, owned.mission()->last_outcome(hero_id));
    ASSERT_EQ(1u, owned.mission()->transfers().size());
    EXPECT_EQ(hero_id, owned.mission()->transfers().front().entity_id);
    owned.tick();
    EXPECT_EQ(member, og::mission::level_of(*hero));

    // A world carried into itself keeps its mission.
    og::mission::carry_mission(owned, owned);
    EXPECT_EQ(6, og::mission::level_count(owned));

    // A world with no mission carried into one that has one leaves it lone.
    {
        auto stale = std::make_unique<GameWorld>(6u);
        stale->clear();
        stale->create_new_grid();
        stale->id = 6;
        ASSERT_NE(nullptr, og::mission::make_root(external).add_level(std::move(stale)));
    }
    GameWorld lone(3u);
    og::mission::carry_mission(lone, external);
    EXPECT_EQ(nullptr, external.mission());
    EXPECT_EQ(1, og::mission::level_count(external));
    EXPECT_EQ(1, og::mission::level_count(lone));
}

TEST_F(MissionFiles, a_mission_carried_into_a_fresh_world_draws_ids_none_of_its_levels_hold)
{
    ASSERT_TRUE(write_diamond());
    LoadedMission mission(9811);
    ASSERT_TRUE(mission.loaded);
    GameWorld& from = mission.level.world();
    std::set<std::uint32_t> held;
    for (int i = 0; i < og::mission::level_count(from); ++i)
    {
        const GameWorld& level = *og::mission::level_at(from, i);
        for (const auto* list : {&level.oblist, &level.fxlist, &level.weaplist})
            for (const auto& ob : *list)
                held.insert(ob->entity_id());
    }
    ASSERT_FALSE(held.empty());
    const std::uint32_t highest = *held.rbegin();

    // A world that has drawn no id yet takes the mission.
    TestGameWorld fresh(1);
    GameWorld& to = fresh.world();
    og::mission::carry_mission(from, to);
    ASSERT_EQ(6, og::mission::level_count(to));
    for (std::uint32_t n = 0; n <= highest; ++n)
    {
        walker* spawned = to.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, spawned);
        EXPECT_EQ(0u, held.count(spawned->entity_id()))
            << "id " << spawned->entity_id() << " is held by a level of the mission";
    }
}

TEST_F(MissionFiles, adopting_a_staged_mission_carries_it_with_the_staged_settings)
{
    og::test::ScopedCampaignMountState mount_restore;
    og::test::ScopedPackStoreState pack_store_restore;
    restore_default_campaigns();
    restore_default_settings();
    ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));

    og::server::MatchStage stage({.networked = false});
    og::server::MatchStageInputs inputs;
    inputs.equivalent.current_campaign = "gladiator";
    inputs.equivalent.scen_num = 1;
    inputs.equivalent.numplayers = 1;
    inputs.equivalent.team_list = {host_slot()};
    inputs.difficulty = 1;
    inputs.match_seed = 7u;
    stage.observe_inputs(inputs, /*now_ms=*/0);
    ASSERT_EQ(og::server::StageStatus::Staged, stage.status());
    GameWorld& staged = *stage.world();

    LevelRuntimeData dst_level(1, /*headless=*/true, &headless_level_data_hooks());
    SaveData dst_save;
    GameWorld& dst = dst_level.world();
    og::sim::SimEventLog dst_events;
    IRandom* dst_rng = &dst.rng_;
    bool dst_active = false;
    GameplayContext dst_ctx;
    dst_ctx.world = &dst;
    dst_ctx.save = &dst_save;
    dst_ctx.sim_events = &dst_events;
    dst_ctx.config = &cfg;
    dst_ctx.session_rng_ref = &dst_rng;
    dst_ctx.gameplay_active_ref = &dst_active;
    dst.tick_count_ = 0;
    dst.reset_level_progress();

    // The staged settings differ from the world the stage is adopted into,
    // and the staged mission has a second level, which takes them.
    staged.keep_fallen_heroes = static_cast<short>(dst.keep_fallen_heroes + 1);
    staged.new_specials = static_cast<short>(dst.new_specials + 1);
    staged.gameplay_fixes = static_cast<short>(dst.gameplay_fixes + 1);
    staged.control_policy = static_cast<std::uint8_t>(dst.control_policy + 1);
    auto fresh = std::make_unique<GameWorld>(5u);
    fresh->clear();
    fresh->create_new_grid();
    fresh->id = 2;
    GameWorld* const member = og::mission::make_root(staged).add_level(std::move(fresh));
    ASSERT_NE(nullptr, member);

    const short keep_fallen_heroes = staged.keep_fallen_heroes;
    const short new_specials = staged.new_specials;
    const short gameplay_fixes = staged.gameplay_fixes;
    const std::uint8_t control_policy = staged.control_policy;

    ScopedContext in_dst(dst_ctx);
    ASSERT_TRUE(og::server::adopt_staged_world(dst_level, dst_save, stage));
    EXPECT_EQ(nullptr, staged.mission()) << "the staged world is left with no mission object";
    EXPECT_EQ(1, og::mission::level_count(staged));
    stage.dispose();

    ASSERT_EQ(2, og::mission::level_count(dst));
    EXPECT_EQ(member, og::mission::level_by_id(dst, 2));
    EXPECT_EQ(&dst, &og::mission::root_of(*member));
    EXPECT_EQ(keep_fallen_heroes, member->keep_fallen_heroes);
    EXPECT_EQ(new_specials, member->new_specials);
    EXPECT_EQ(gameplay_fixes, member->gameplay_fixes);
    EXPECT_EQ(control_policy, member->control_policy);

    expect_member_runs(dst, *member);
}

// --- The exits of a mission --------------------------------------------------

TEST_F(MissionFiles, the_exits_of_a_level_are_the_pads_of_its_mission_that_lead_out_and_no_interior_level_is_accessible)
{
    ASSERT_TRUE(write_levels({
        {.id = 9951, .below = {9952, 0, 0}, .pads = {9953, 9955}},
        {.id = 9952, .interior = true, .above = {9951, 0, 0}, .pads = {9956, 9951}},
        {.id = 9953, .interior = true, .pads = {9957}},
    }));
    const std::string campaign = "mission_files_test";
    SaveData save;
    save.reset();
    save.current_campaign = campaign;
    save.scen_num = 9951;
    save.add_level_completed(campaign, 9951);
    save.add_level_completed(campaign, 9953);

    const std::vector<int> expected = {og::data::campaign_first_level(campaign), 9951, 9955, 9956,
                                       9957};
    EXPECT_EQ(expected, og::data::accessible_levels(save))
        << "the exits of 9951's mission are in 9951 and in 9952; 9953's lead to 9957; neither "
           "interior level is accessible on its own, completed or not";
    EXPECT_EQ(expected, og::data::accessible_levels(save));
    EXPECT_FALSE(og::data::level_selection_allowed(save, 9952));
}

// --- A loaded mission over the network ----------------------------------------

// Two machines load the same mission files; the server's mission plays on (a
// hero moves into an interior level and wakes it, a tile changes there) and
// its keyframe, through the wire, makes the other machine's mission the same
// level for level: objects, grids, clocks and the snapshot hash.
// Break: apply_snapshot leaving the other levels' grids as they were.
TEST_F(MissionFiles, a_keyframe_of_a_loaded_mission_makes_another_machines_loaded_copy_the_same)
{
    ASSERT_TRUE(write_diamond());
    LoadedMission host(9811);
    ASSERT_TRUE(host.loaded);
    LoadedMission mirror(9811);
    ASSERT_TRUE(mirror.loaded);
    GameWorld& server = host.level.world();
    GameWorld& client = mirror.level.world();
    ASSERT_EQ(6, og::mission::level_count(client));

    std::vector<std::uint8_t> wire;
    {
        ScopedGameplayContext on_host(host.level, host.save, host.events, cfg);
        GameWorld& interior = *og::mission::level_by_id(server, 9812);
        walker* hero = server.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, hero);
        hero->set_team_num(0);
        hero->setxy(64, 128);
        ASSERT_TRUE(og::mission::move_now(*hero, interior, 96, 160));
        for (int i = 0; i < 3; ++i)
            server.tick();
        ASSERT_TRUE(og::mission::is_awake(interior));
        interior.grid.data[static_cast<std::size_t>(5 + 6 * interior.grid.w)] = PIX_WALL2;
        // A consuming capture first, as the server's broadcast does, so the
        // keyframe names no removed ids.
        (void)og::sim::capture_snapshot(server);
        wire = og::sim::serialize_snapshot(og::sim::capture_keyframe_snapshot(server));
    }
    const og::sim::WorldSnapshot keyframe = og::sim::deserialize_snapshot(wire);
    ASSERT_EQ(5u, keyframe.members.size());
    ASSERT_TRUE(og::sim::apply_snapshot(client, keyframe));

    for (int i = 0; i < og::mission::level_count(server); ++i)
    {
        const GameWorld& from = *og::mission::level_at(server, i);
        const GameWorld& to = *og::mission::level_at(client, i);
        SCOPED_TRACE(from.id);
        EXPECT_EQ(from.id, to.id);
        EXPECT_EQ(from.oblist.size(), to.oblist.size());
        for (const auto& ob : from.oblist)
        {
            const std::uint32_t id = ob->entity_id();
            const walker* copy = og::mission::find_object(
                client, [id](const walker& w) { return w.entity_id() == id; });
            ASSERT_NE(nullptr, copy);
            EXPECT_EQ(&to, og::mission::level_of(*copy));
            EXPECT_TRUE(on_map(to, copy));
        }
        EXPECT_TRUE(std::equal(from.grid.data.get(),
                               from.grid.data.get() + static_cast<std::size_t>(from.grid.w) * from.grid.h,
                               to.grid.data.get()));
        EXPECT_EQ(og::mission::is_awake(from), og::mission::is_awake(to));
        EXPECT_EQ(from.level_tick_count(), to.level_tick_count());
        EXPECT_EQ(from.rng_.state_, to.rng_.state_);
    }
    const og::sim::WorldSnapshot again = og::sim::peek_keyframe_snapshot(client);
    const auto difference = og::sim::find_first_snapshot_difference(3, keyframe, again);
    EXPECT_FALSE(difference.has_value()) << difference->field;
    EXPECT_EQ(keyframe.snapshot_hash, og::sim::compute_snapshot_hash(again));
}

// Every shipped mission's first keyframe fits one snapshot message: the
// transport header's 16-bit length holds its compressed payload, which now
// carries a level byte per walker and a tail per interior level. A larger
// keyframe now goes in parts (net_transport.h, "Messages in parts"), so this
// is no longer what lets a mission be played: it measures that every shipped
// mission still sends its first keyframe the way it always did. Each
// campaign's playable levels are loaded as play loads them, as missions, and
// each mission's keyframe is written as a message. All 144 playable levels
// are measured, each from its campaign's package, and the 23 missions of
// several levels among them (Westlands 13, The Long Season 4, Concept 5,
// Imaginations 1) are measured whole. The largest message is printed.
// Break: one loaded mission given walkers past what a message holds; the
// loader leaving an entry level's interior levels unloaded (the missions of
// several levels are measured as lone levels); a campaign's levels taken
// from somewhere other than its package (they are not measured).
TEST_F(MissionFiles, every_shipped_missions_first_keyframe_fits_one_snapshot_message)
{
    og::test::ScopedCampaignMountState mount_restore;
    og::test::ScopedPackStoreState pack_store_restore;
    restore_default_campaigns();
    constexpr std::size_t kLargestMessage =
        og::sim::kTransportHeaderSize + std::numeric_limits<std::uint16_t>::max();
    // Each campaign's playable levels and the missions of several levels
    // among them: counted from the headers of campaigns/<name>/scen/*.fss (a
    // level whose type byte has the interior bit 0x80 is not playable; an
    // entry level with a stack link or a pad to an interior level starts a
    // mission of several levels) and read off a run of this test. The
    // Concept campaign is installed for the tests (the builtin-dev campaigns
    // are restored).
    const std::map<std::string, std::pair<int, int>> kShipped = {
        {"concept", {6, 5}},      {"gladiator", {37, 0}}, {"imaginations", {3, 1}},
        {"longseason", {19, 4}},  {"modes", {40, 0}},     {"tower", {1, 0}},
        {"tryxian", {13, 0}},     {"westlands", {25, 13}},
    };
    // The suite's own level files, written into the user directory, have
    // numbers from here up; no campaign ships one.
    constexpr int kFirstScratchLevel = 9000;
    std::map<std::string, std::pair<int, int>> measured;
    int missions = 0;
    int of_several_levels = 0;
    std::size_t largest = 0;
    std::string largest_name;
    for (const std::string& campaign : list_campaigns())
    {
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error(campaign))
            << campaign;
        std::pair<int, int>& counted = measured[campaign];
        for (const int id : list_levels_v())
        {
            // A shipped level comes from the campaign's package. A file the
            // tests wrote is not shipped; any other level from elsewhere is
            // one the package should have provided, and is not measured.
            const std::filesystem::path source =
                og::io::physfs_real_dir(std::format("scen/scen{}.fss", id));
            if (source.filename() != campaign + ".glad")
            {
                EXPECT_GE(id, kFirstScratchLevel)
                    << campaign << " level " << id << " comes from " << source.string()
                    << ", not from " << campaign << ".glad";
                continue;
            }
            SCOPED_TRACE(std::format("{} level {}", campaign, id));
            LoadedMission mission(id);
            ASSERT_TRUE(mission.loaded);
            GameWorld& root = mission.level.world();
            const og::sim::WorldSnapshot keyframe = og::sim::capture_keyframe_snapshot(root);
            std::vector<std::uint8_t> message;
            ASSERT_NO_THROW(message = og::sim::serialize_snapshot(keyframe))
                << "the first keyframe does not fit one message";
            EXPECT_LE(message.size(), kLargestMessage);
            if (message.size() > largest)
            {
                largest = message.size();
                largest_name = std::format("{} level {} ({} levels)", campaign, id,
                                           og::mission::level_count(root));
            }
            ++missions;
            ++counted.first;
            if (og::mission::level_count(root) > 1)
            {
                ++of_several_levels;
                ++counted.second;
            }
        }
    }
    EXPECT_EQ(kShipped, measured)
        << "each campaign's playable levels and missions of several levels";
    EXPECT_EQ(144, missions) << "every shipped playable level was measured";
    EXPECT_EQ(23, of_several_levels) << "every mission of several levels, whole";
    RecordProperty("largest_first_keyframe_bytes", static_cast<int>(largest));
    std::printf("largest first keyframe: %zu bytes of %zu, %s; %d missions of several levels "
                "among %d\n",
                largest, kLargestMessage, largest_name.c_str(), of_several_levels, missions);
}

// Every level file of the two hand-made campaigns, gladiator (37 files) and
// tryxian (13 files), both with files of versions 9 and 11 (gladiator 3 and
// 34, tryxian 5 and 8, by byte 3 of campaigns/<name>/scen/*.fss), saves to
// the bytes it shipped with: loaded as the editor loads a level and saved
// again under a scratch number, each comes out byte for byte as shipped
// (design 15: every single-level file's saved bytes stay as they were), the
// grid image it writes holds the shipped grid's tiles, and the decor plane
// it writes holds the shipped plane's cells. Every version-11 file ships a
// decor plane, "<grid>_d0.png" in the campaign's pix (gladiator 34, tryxian
// 8); the level file holds only a byte that says the plane is there, so a
// plane resaved with its cells moved leaves the level file's bytes as they
// were. (The images themselves differ in bytes: these campaigns' grids and
// planes were not encoded by the writer, and a run shows all 50 grids
// differ.) The generated campaigns are written by the level writer through
// their generators, and the regeneration drift check holds them to its
// bytes.
// Break: the level writer writing another version-9 filler for a level whose
// type lets the player exit at will (gladiator 36, tryxian 111 and 113).
// Break: the loader moving each cell of a decor plane one cell along.
TEST_F(MissionFiles, every_level_of_the_hand_made_campaigns_saves_to_the_bytes_it_shipped_with)
{
    og::test::ScopedCampaignMountState mount_restore;
    og::test::ScopedPackStoreState pack_store_restore;
    restore_default_campaigns();
    const std::map<std::string, int> kFiles = {{"gladiator", 37}, {"tryxian", 13}};
    const std::map<std::string, int> kDecorPlanes = {{"gladiator", 34}, {"tryxian", 8}};
    constexpr int kFirstScratchLevel = 9541;
    std::map<std::string, int> resaved;
    std::map<std::string, int> decor_planes;
    int scratch = kFirstScratchLevel;
    for (const auto& [campaign, files] : kFiles)
    {
        ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error(campaign))
            << campaign;
        int& count = resaved[campaign];
        int& with_decor = decor_planes[campaign];
        for (const int id : list_all_level_numbers())
        {
            const std::string file = std::format("scen{}.fss", id);
            const std::filesystem::path source = og::io::physfs_real_dir("scen/" + file);
            if (source.filename() != campaign + ".glad")
            {
                // A file another test wrote into the user directory.
                EXPECT_GE(id, 9000) << campaign << " " << file << " comes from "
                                    << source.string();
                continue;
            }
            SCOPED_TRACE(std::format("{} level {}", campaign, id));
            ++count;
            const std::vector<std::uint8_t> shipped =
                og::resources::read_file(("scen/" + file).c_str());
            ASSERT_GT(shipped.size(), 3u);

            TestGameWorld tw(id);
            LevelFileMetadata metadata;
            ASSERT_TRUE(og::data::load_level(file, tw.world(), metadata));
            const std::string grid_png = metadata.grid_file + ".png";
            const PixieData shipped_grid = read_pixie_file(grid_png.c_str());
            ASSERT_TRUE(shipped_grid.valid()) << grid_png;
            // The decor plane, when the campaign's package ships one.
            const std::string decor_png = metadata.grid_file + "_d0.png";
            const bool ships_decor = og::resources::exists(("pix/" + decor_png).c_str());
            PixieData shipped_decor;
            if (ships_decor)
            {
                ++with_decor;
                EXPECT_EQ(campaign + ".glad",
                          std::filesystem::path(og::io::physfs_real_dir("pix/" + decor_png))
                              .filename()
                              .string())
                    << decor_png << " comes from the campaign's package";
                shipped_decor = read_pixie_file(decor_png.c_str());
                ASSERT_TRUE(shipped_decor.valid()) << decor_png;
            }
            const std::string again = std::format("scen{}.fss", scratch++);
            const bool saved = og::data::save_level(tw.world(), again, metadata);
            const std::vector<std::uint8_t> written = saved_bytes(again);
            const PixieData written_grid =
                read_pixie_file(("temp/pix/" + grid_png).c_str());
            const std::string written_decor_path = "temp/pix/" + decor_png;
            const bool writes_decor = og::resources::exists(written_decor_path.c_str());
            const PixieData written_decor =
                writes_decor ? read_pixie_file(written_decor_path.c_str()) : PixieData{};
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(get_user_path()) / saved_path(again), ec);
            remove_saved_grids(metadata.grid_file);
            ASSERT_TRUE(saved);
            EXPECT_EQ(shipped, written) << "the writer's bytes differ from the shipped file's";
            ASSERT_TRUE(written_grid.valid()) << grid_png;
            ASSERT_EQ(shipped_grid.w, written_grid.w) << grid_png;
            ASSERT_EQ(shipped_grid.h, written_grid.h) << grid_png;
            const std::size_t cells = static_cast<std::size_t>(shipped_grid.w) * shipped_grid.h;
            EXPECT_TRUE(std::equal(shipped_grid.data.get(), shipped_grid.data.get() + cells,
                                   written_grid.data.get()))
                << "the grid's tiles differ: " << grid_png;
            ASSERT_EQ(ships_decor, writes_decor)
                << "the writer writes a decor plane exactly when the level shipped one";
            if (!ships_decor)
                continue;
            ASSERT_TRUE(written_decor.valid()) << decor_png;
            ASSERT_EQ(shipped_decor.w, written_decor.w) << decor_png;
            ASSERT_EQ(shipped_decor.h, written_decor.h) << decor_png;
            const std::size_t decor_cells =
                static_cast<std::size_t>(shipped_decor.w) * shipped_decor.h;
            EXPECT_TRUE(std::equal(shipped_decor.data.get(),
                                   shipped_decor.data.get() + decor_cells,
                                   written_decor.data.get()))
                << "the decor plane's cells differ: " << decor_png;
        }
    }
    EXPECT_EQ(kFiles, resaved) << "every file of both campaigns was resaved";
    EXPECT_EQ(kDecorPlanes, decor_planes) << "every decor plane of both campaigns was resaved";
}
