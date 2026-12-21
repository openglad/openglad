/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// An old level file of several floors (version 10 or 11) loads as a mission of
// one level per floor (docs/multi-level-design.md 3.4), and saves as a level
// of one floor.
//
// The files are the old writer's own (tests/fixtures/old_floors):
//   scen9661: version 10, two floors. Floor 0 has a stair up at (4,4), a
//     team-0 start marker, "Downstairs" and "Stray" (whose floor byte, 7, is
//     not a floor of the file); floor 1 has a stair down at (4,4) and
//     "Upstairs".
//   scen9662: version 11, three floors, with decor on floors 0 and 2. Floor 0
//     has one team-0 marker, "Low" and "Low two" and a shrub at (1,1);
//     floor 1 two team-0 markers (records 1 and 3) and "Mid"; floor 2 "High",
//     a team-1 marker, an exit pad to level 2, air at (10,1) and shrubs at
//     (9,10) and (10,10). Stairs: 0 up / 1 down at (3,3), 1 up / 2 down at
//     (8,8).

#include "../test_game_world_fixture.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/respawn/respawn_state.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_selection.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using og::data::LevelFileIoError;
using og::data::LevelFileMetadata;
using og::data::MissionLinkKind;
using og::data::MissionLoadError;
using og::data::MissionLoadMode;
using og::data::MissionLoadReport;
using Link = GameWorld::StackLink;

// An object record of a version-10 or -11 file: 33 bytes from byte 49.
constexpr std::size_t kFirstRecord = 49;
constexpr std::size_t kRecordSize = 33;
constexpr std::size_t kTeamByte = 6;
constexpr std::size_t kFloorByte = 23;
constexpr std::size_t kTypeByte = 42;

std::string text(const Link& link)
{
    return std::format("{}:{}:{}", link.level_id, link.dx, link.dy);
}

std::vector<std::uint8_t> fixture(const std::string& name)
{
    std::ifstream in(std::string(OG_OLD_FLOORS_DIR) + "/" + name, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void set_record_byte(std::vector<std::uint8_t>& bytes, std::size_t record, std::size_t offset,
                     std::uint8_t value)
{
    bytes[kFirstRecord + kRecordSize * record + offset] = value;
}

std::vector<std::string> names(const GameWorld::EntityList& list)
{
    std::vector<std::string> out;
    for (const auto& ob : list)
        out.push_back(ob->stats()->name);
    return out;
}

unsigned char cell(const PixieData& plane, int x, int y)
{
    return plane.data[static_cast<std::size_t>(x + y * plane.w)];
}

GameWorld& level(GameWorld& root, int id)
{
    GameWorld* found = og::mission::level_by_id(root, id);
    EXPECT_NE(nullptr, found) << id;
    return found != nullptr ? *found : root;
}

bool on_map(const GameWorld& in, const walker* w)
{
    return in.myobmap != nullptr && in.myobmap->walker_to_pos.find(const_cast<walker*>(w)) !=
                                        in.myobmap->walker_to_pos.end();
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

// Mounts the write dir's temp/ tree, so the production loader finds the files
// this suite puts there as scen/<name>.fss and pix/<name>.png, as it would in
// a mounted campaign package. Every file the suite puts or saves there is
// removed again.
class MissionImport : public ::testing::Test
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
        std::error_code ec;
        for (const char* dir : {"/scen/", "/pix/"})
        {
            for (const std::string& name : written_)
                std::filesystem::remove(temp_path_ + dir + name, ec);
        }
        og::data::clear_level_exit_cache();
        if (mounted_)
            (void)og::resources::unmount(temp_path_.c_str());
    }

    // Puts `bytes` as `name` under temp/scen (a .fss) or temp/pix.
    bool put(const std::string& name, const std::vector<std::uint8_t>& bytes)
    {
        written_.insert(name);
        const std::string dir = name.ends_with(".fss") ? "temp/scen/" : "temp/pix/";
        return og::resources::write_file((dir + name).c_str(), bytes.data(), bytes.size());
    }

    bool stage(const std::string& name) { return put(name, fixture(name)); }

    bool stage_all(std::initializer_list<const char*> files)
    {
        for (const char* name : files)
        {
            if (!stage(name))
                return false;
        }
        return true;
    }

    bool stage_two_floors() { return stage_all({"scen9661.fss", "imp9661.png", "imp9661_f1.png"}); }

    bool stage_three_floor_planes()
    {
        return stage_all({"imp9662.png", "imp9662_f1.png", "imp9662_f2.png", "imp9662_d0.png",
                          "imp9662_d2.png"});
    }

    // Saves `world` as `name` with grid `grid`; the file's bytes.
    std::vector<std::uint8_t> save(GameWorld& world, const std::string& name, const std::string& grid)
    {
        written_.insert(name);
        for (const char* plane : {"", "_d0", "_d1", "_d2", "_f1", "_f2"})
            written_.insert(std::format("{}{}.png", grid, plane));
        LevelFileMetadata metadata;
        metadata.grid_file = grid;
        if (!og::data::save_level(world, name, metadata))
            return {};
        return og::resources::read_file(("temp/scen/" + name).c_str());
    }

    static bool saved_plane(const std::string& name)
    {
        return og::resources::exists(("temp/pix/" + name).c_str());
    }

    std::string temp_path_;
    std::set<std::string> written_;
    bool mounted_ = false;
};

// Every entity of the mission, by id: each id is held once.
bool ids_unique(GameWorld& root)
{
    std::set<std::uint32_t> ids;
    std::size_t count = 0;
    og::mission::for_each_object(root, [&](walker& w) {
        ids.insert(w.entity_id());
        ++count;
    });
    return ids.size() == count;
}

} // namespace

TEST_F(MissionImport, a_file_of_two_floors_loads_as_a_mission_of_one_level_per_floor)
{
    ASSERT_TRUE(stage_two_floors());
    TestGameWorld tw(9661);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::None;
    ASSERT_TRUE(og::data::load_level("scen9661.fss", root, metadata, &err)) << static_cast<int>(err);

    ASSERT_EQ(2, og::mission::level_count(root));
    GameWorld& upper = *og::mission::level_at(root, 1);
    EXPECT_EQ(9661, root.id) << "the entry level keeps the number it was loaded as";
    EXPECT_EQ(kImportedInteriorLevelFirst, upper.id);
    EXPECT_EQ("32000:0:0", text(root.above_link));
    EXPECT_FALSE(root.below_link.present());
    EXPECT_EQ("9661:0:0", text(upper.below_link));
    EXPECT_FALSE(upper.above_link.present());
    EXPECT_EQ(0, root.type & SCEN_TYPE_INTERIOR);
    EXPECT_NE(0, upper.type & SCEN_TYPE_INTERIOR);
    EXPECT_EQ("imp9661", metadata.grid_file);

    // Each floor's grid, "{grid}.png" and "{grid}_f1.png", is its level's.
    EXPECT_EQ(PIX_ZSTAIR_UP, cell(root.grid, 4, 4));
    EXPECT_EQ(PIX_ZSTAIR_DOWN, cell(upper.grid, 4, 4));
    EXPECT_EQ(12 * GRID_SIZE, root.pixmaxx);
    EXPECT_EQ(12 * GRID_SIZE, root.pixmaxy);
    EXPECT_EQ(12 * GRID_SIZE, upper.pixmaxx);
    EXPECT_EQ(12 * GRID_SIZE, upper.pixmaxy);
    EXPECT_TRUE(root.smoothers_in_sync());
    EXPECT_TRUE(upper.smoothers_in_sync());

    // Each object is in the level of its floor, in the file's order, on that
    // level's map; a floor byte the file has no floor for is floor 0.
    EXPECT_EQ((std::vector<std::string>{"", "Stray", "Downstairs"}), names(root.oblist));
    EXPECT_EQ((std::vector<std::string>{"Upstairs"}), names(upper.oblist));
    // Each level counts its own Livings ("Stray" and "Downstairs"; the start
    // marker is none): a tent of the entry level spawns by that count.
    EXPECT_EQ(2, root.living_count);
    EXPECT_EQ(1, upper.living_count);
    for (const auto& ob : root.oblist)
        EXPECT_TRUE(on_map(root, ob.get())) << ob->stats()->name;
    EXPECT_TRUE(on_map(upper, upper.oblist.front().get()));
    EXPECT_EQ(144, upper.oblist.front()->xpos());
    EXPECT_EQ(144, upper.oblist.front()->ypos());
    EXPECT_TRUE(ids_unique(root));
}

TEST_F(MissionImport, a_floor_byte_below_the_floor_count_names_its_floor_and_one_not_below_it_floor_zero)
{
    ASSERT_TRUE(stage_two_floors());
    std::vector<std::uint8_t> bytes = fixture("scen9661.fss");
    set_record_byte(bytes, 2, kFloorByte, 1); // "Stray": the top floor
    ASSERT_TRUE(put("scen9663.fss", bytes));
    set_record_byte(bytes, 2, kFloorByte, 2); // the floor count itself
    ASSERT_TRUE(put("scen9664.fss", bytes));

    TestGameWorld top(9663);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9663.fss", top.world(), metadata));
    EXPECT_EQ((std::vector<std::string>{"Upstairs", "Stray"}),
              names(level(top.world(), kImportedInteriorLevelFirst).oblist));

    TestGameWorld past(9664);
    ASSERT_TRUE(og::data::load_level("scen9664.fss", past.world(), metadata));
    EXPECT_EQ((std::vector<std::string>{"", "Stray", "Downstairs"}), names(past.world().oblist));
}

TEST_F(MissionImport, three_floors_enter_at_the_floor_with_the_most_team_zero_markers_and_number_the_others_bottom_to_top)
{
    ASSERT_TRUE(stage_three_floor_planes());
    ASSERT_TRUE(stage("scen9662.fss"));
    TestGameWorld tw(9662);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9662.fss", root, metadata));

    ASSERT_EQ(3, og::mission::level_count(root));
    GameWorld& low = *og::mission::level_at(root, 1);
    GameWorld& high = *og::mission::level_at(root, 2);
    EXPECT_EQ(kImportedInteriorLevelFirst, low.id) << "floor 0, the first floor that is not the entry";
    EXPECT_EQ(kImportedInteriorLevelFirst + 1, high.id) << "floor 2";

    // Floor 1 (two team-0 markers; floor 0 has one, floor 2 a team-1 one).
    EXPECT_EQ(PIX_ZSTAIR_DOWN, cell(root.grid, 3, 3));
    EXPECT_EQ(PIX_ZSTAIR_UP, cell(root.grid, 8, 8));
    EXPECT_EQ((std::vector<std::string>{"", "", "Mid"}), names(root.oblist));
    EXPECT_EQ("32000:0:0", text(root.below_link));
    EXPECT_EQ("32001:0:0", text(root.above_link));

    EXPECT_EQ(PIX_ZSTAIR_UP, cell(low.grid, 3, 3));
    EXPECT_EQ((std::vector<std::string>{"", "Low", "Low two"}), names(low.oblist));
    EXPECT_FALSE(low.below_link.present());
    EXPECT_EQ("9662:0:0", text(low.above_link));

    EXPECT_EQ(PIX_ZSTAIR_DOWN, cell(high.grid, 8, 8));
    EXPECT_EQ(PIX_AIR, cell(high.grid, 10, 1));
    EXPECT_EQ((std::vector<std::string>{"High", ""}), names(high.oblist));
    ASSERT_EQ(1u, high.fxlist.size()) << "the exit pad is in its floor's effects list";
    EXPECT_EQ(FAMILY_EXIT, high.fxlist.front()->family());
    EXPECT_EQ(2, high.fxlist.front()->stats()->level());
    EXPECT_EQ("9662:0:0", text(high.below_link));
    EXPECT_FALSE(high.above_link.present());

    // Every level is the file's: its title, its rules, its par and time limit.
    for (GameWorld* each : {&root, &low, &high})
    {
        EXPECT_EQ("Three old floors", each->title) << each->id;
        EXPECT_EQ(SCEN_TYPE_CAN_EXIT, each->type & SCEN_TYPE_CAN_EXIT) << each->id;
        EXPECT_EQ(7, each->par_value) << each->id;
        EXPECT_EQ(900, each->time_bonus_limit) << each->id;
    }
    EXPECT_EQ(0, root.type & SCEN_TYPE_INTERIOR);
    EXPECT_NE(0, low.type & SCEN_TYPE_INTERIOR);
    EXPECT_NE(0, high.type & SCEN_TYPE_INTERIOR);
    EXPECT_TRUE(ids_unique(root));
}

TEST_F(MissionImport, each_floor_keeps_its_own_decor_plane)
{
    ASSERT_TRUE(stage_three_floor_planes());
    ASSERT_TRUE(stage("scen9662.fss"));
    TestGameWorld tw(9662);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9662.fss", root, metadata));

    EXPECT_FALSE(root.decor.valid()) << "floor 1 has no decor flag";
    const GameWorld& low = level(root, kImportedInteriorLevelFirst);
    ASSERT_TRUE(low.decor.valid());
    EXPECT_EQ(DECOR_SHRUB, cell(low.decor, 1, 1));
    EXPECT_EQ(DECOR_NONE, cell(low.decor, 10, 10));
    const GameWorld& high = level(root, kImportedInteriorLevelFirst + 1);
    ASSERT_TRUE(high.decor.valid());
    EXPECT_EQ(DECOR_SHRUB, cell(high.decor, 10, 10));
    EXPECT_EQ(DECOR_SHRUB, cell(high.decor, 9, 10));
    EXPECT_EQ(DECOR_NONE, cell(high.decor, 1, 1));
}

TEST_F(MissionImport, the_entry_is_the_lowest_floor_on_a_tie_and_floor_zero_with_no_marker)
{
    ASSERT_TRUE(stage_three_floor_planes());
    std::vector<std::uint8_t> bytes = fixture("scen9662.fss");
    set_record_byte(bytes, 3, kTeamByte, 1); // floor 1 keeps one team-0 marker
    ASSERT_TRUE(put("scen9663.fss", bytes));
    set_record_byte(bytes, 0, kTeamByte, 1);
    set_record_byte(bytes, 1, kTeamByte, 1); // no team-0 marker anywhere
    ASSERT_TRUE(put("scen9664.fss", bytes));

    for (const int id : {9663, 9664})
    {
        TestGameWorld tw(id);
        GameWorld& root = tw.world();
        LevelFileMetadata metadata;
        ASSERT_TRUE(og::data::load_level(std::format("scen{}.fss", id), root, metadata));
        ASSERT_EQ(3, og::mission::level_count(root));
        EXPECT_EQ(PIX_ZSTAIR_UP, cell(root.grid, 3, 3)) << id << ": floor 0 is the entry";
        EXPECT_EQ((std::vector<std::string>{"", "Low", "Low two"}), names(root.oblist)) << id;
        EXPECT_EQ("32000:0:0", text(root.above_link)) << id;
        GameWorld& middle = level(root, kImportedInteriorLevelFirst);
        EXPECT_EQ(PIX_ZSTAIR_DOWN, cell(middle.grid, 3, 3)) << id;
        EXPECT_EQ("32001:0:0", text(middle.above_link)) << id;
    }
}

TEST_F(MissionImport, a_file_of_seventeen_floors_loads_and_one_of_eighteen_does_not)
{
    ASSERT_TRUE(stage_two_floors());
    const std::vector<std::uint8_t> upper = fixture("imp9661_f1.png");
    for (int floor = 2; floor <= 17; ++floor)
        ASSERT_TRUE(put(std::format("imp9661_f{}.png", floor), upper));
    std::vector<std::uint8_t> bytes = fixture("scen9661.fss");
    bytes.back() = 17;
    ASSERT_TRUE(put("scen9663.fss", bytes));
    bytes.back() = 18;
    ASSERT_TRUE(put("scen9664.fss", bytes));

    TestGameWorld seventeen(9663);
    GameWorld& root = seventeen.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9663.fss", root, metadata));
    ASSERT_EQ(17, og::mission::level_count(root));
    EXPECT_EQ(kImportedInteriorLevelLast, og::mission::level_at(root, 16)->id)
        << "the top floor takes the last number of the band";
    EXPECT_EQ(std::format("{}:0:0", kImportedInteriorLevelLast - 1),
              text(og::mission::level_at(root, 16)->below_link));
    EXPECT_EQ((std::vector<std::string>{"Stray"}),
              names(level(root, kImportedInteriorLevelFirst + 6).oblist))
        << "floor byte 7 is a floor of a file of 17";

    TestGameWorld eighteen(9664);
    LevelFileIoError err = LevelFileIoError::None;
    EXPECT_FALSE(og::data::load_level("scen9664.fss", eighteen.world(), metadata, &err));
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
}

TEST_F(MissionImport, a_file_of_several_floors_numbered_from_the_import_band_does_not_load)
{
    // Its entry level would keep the number its first interior level takes:
    // the mission would hold one floor fewer and a link to itself.
    ASSERT_TRUE(stage_two_floors());
    ASSERT_TRUE(put("scen32000.fss", fixture("scen9661.fss")));

    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(kImportedInteriorLevelFirst);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(kImportedInteriorLevelFirst, tw.world(), metadata,
                                            &report, mode));
        EXPECT_EQ(MissionLoadError::LevelFile, report.error);
        EXPECT_EQ(kImportedInteriorLevelFirst, report.level_id);
        EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error);
        EXPECT_EQ(nullptr, tw.world().mission()) << "no mission is left";
        EXPECT_TRUE(tw.world().oblist.empty());
    }

    // The same bytes under a number of their own load as a mission.
    TestGameWorld control(9661);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_mission(9661, control.world(), metadata));
    EXPECT_EQ(2, og::mission::level_count(control.world()));
}

TEST_F(MissionImport, a_file_of_several_floors_numbered_above_32767_does_not_load)
{
    // Its entry level would be linked to its first interior level, and a link
    // holds a number of at most 32767: the link back down would name another
    // level.
    ASSERT_TRUE(stage_two_floors());
    ASSERT_TRUE(put("scen40000.fss", fixture("scen9661.fss")));
    ASSERT_TRUE(put("scen32767.fss", fixture("scen9661.fss")));

    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(40000);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(40000, tw.world(), metadata, &report, mode));
        EXPECT_EQ(MissionLoadError::LevelFile, report.error);
        EXPECT_EQ(40000, report.level_id);
        EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error);
        EXPECT_EQ(nullptr, tw.world().mission()) << "no mission is left";
        EXPECT_TRUE(tw.world().oblist.empty());
    }

    // The highest number a link holds loads as a mission whose interior level
    // links back down to it.
    TestGameWorld control(kMaxLinkedLevelNumber);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_mission(kMaxLinkedLevelNumber, control.world(), metadata));
    ASSERT_EQ(2, og::mission::level_count(control.world()));
    EXPECT_EQ(std::format("{}:0:0", kMaxLinkedLevelNumber),
              text(og::mission::level_at(control.world(), 1)->below_link));
}

TEST_F(MissionImport, an_interior_level_drops_the_script_vm_its_floor_was_made_in)
{
    // A floor's objects are made in a level of their own, numbered as the
    // file, before the levels make a mission, and a Living made there runs
    // the level's spawn hook in that level's own script VM. A level of a
    // mission runs its scripts in the root's VM, so the one of its own is
    // dropped when it joins rather than kept, unreachable, for as long as the
    // mission lasts.
    og::test::ScopedPackStoreState pack_store_restore;
    og::script::register_pack_script(
        {"test.import", "import.lua",
         "local function spawned(ent) og.log('spawn', og.entity_id(ent)) end\n"
         "og.register_level_hooks(9662, { on_entity_spawn = spawned })\n"
         "og.register_level_hooks(32001, { on_entity_spawn = spawned })\n"});
    ASSERT_TRUE(stage_three_floor_planes());
    ASSERT_TRUE(stage("scen9662.fss"));
    TestGameWorld tw(9662);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9662.fss", root, metadata));
    ASSERT_EQ(3, og::mission::level_count(root));

    // Floor 2, where "High" was made, taken out of the mission: a lone level
    // again, with a VM of its own once more.
    GameWorld& high = level(root, kImportedInteriorLevelFirst + 1);
    ASSERT_EQ((std::vector<std::string>{"High", ""}), names(high.oblist));
    std::unique_ptr<GameWorld> taken = root.mission()->remove_level(high);
    ASSERT_NE(nullptr, taken);
    GameWorld* const was = current_game->world;
    current_game->world = taken.get();
    walker* spawned = taken->add_ob(Order::Living, FAMILY_SOLDIER);
    current_game->world = was;
    ASSERT_NE(nullptr, spawned);

    // Its VM is a new one: it heard the one spawn made now, not "High"'s.
    EXPECT_EQ((std::vector<std::string>{std::format("spawn\t{}", spawned->entity_id())}),
              taken->scripts().host().log());
}

TEST_F(MissionImport, an_old_file_of_several_floors_reached_as_a_level_of_another_mission_fails_the_mission)
{
    ASSERT_TRUE(stage_two_floors());
    std::vector<std::uint8_t> bytes = fixture("scen9661.fss");
    bytes[kTypeByte] = static_cast<std::uint8_t>(SCEN_TYPE_INTERIOR);
    ASSERT_TRUE(put("scen9665.fss", bytes));
    {
        TestGameWorld entry(9664);
        walker* pad = entry.world().add_fx_ob(Order::Treasure, FAMILY_EXIT);
        ASSERT_NE(nullptr, pad);
        pad->setxy(64, 64);
        pad->stats()->set_level(9665);
        ASSERT_FALSE(save(entry.world(), "scen9664.fss", "mi9664").empty());
    }

    for (const MissionLoadMode mode : {MissionLoadMode::Strict, MissionLoadMode::Lenient})
    {
        TestGameWorld tw(9664);
        LevelFileMetadata metadata;
        MissionLoadReport report;
        EXPECT_FALSE(og::data::load_mission(9664, tw.world(), metadata, &report, mode));
        EXPECT_EQ(MissionLoadError::LevelFile, report.error);
        EXPECT_EQ(9665, report.level_id);
        EXPECT_EQ(LevelFileIoError::ParseFailed, report.file_error);
    }
}

TEST_F(MissionImport, the_mission_loader_takes_an_imported_mission_with_metadata_for_each_level)
{
    ASSERT_TRUE(stage_three_floor_planes());
    ASSERT_TRUE(stage("scen9662.fss"));
    TestGameWorld tw(9662);
    GameWorld& root = tw.world();
    LevelFileMetadata metadata;
    MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(9662, root, metadata, &report));

    EXPECT_EQ(MissionLoadError::None, report.error);
    EXPECT_TRUE(report.dropped.empty());
    ASSERT_EQ(3, og::mission::level_count(root));
    EXPECT_EQ("imp9662", metadata.grid_file);
    ASSERT_EQ(2u, report.member_metadata.size());
    EXPECT_EQ("lv32000", report.member_metadata[0].grid_file);
    EXPECT_EQ("lv32001", report.member_metadata[1].grid_file);
    EXPECT_FALSE(report.member_metadata[1].generated);
    EXPECT_TRUE(report.member_metadata[1].description.empty());
}

TEST_F(MissionImport, no_file_is_opened_for_a_number_of_the_import_band)
{
    // Interior files at the band's first two numbers that a link and a pad of
    // level 9666 name: were they opened, the mission would load them.
    for (const int id : {32000, 32001})
    {
        TestGameWorld tw(id);
        tw.world().type = SCEN_TYPE_INTERIOR;
        tw.world().above_link = Link{9666, 0, 0};
        ASSERT_FALSE(save(tw.world(), std::format("scen{}.fss", id), std::format("lv{}", id)).empty());
    }
    {
        TestGameWorld entry(9666);
        entry.world().below_link = Link{9667, 0, 0};
        walker* pad = entry.world().add_fx_ob(Order::Treasure, FAMILY_EXIT);
        ASSERT_NE(nullptr, pad);
        pad->setxy(64, 64);
        pad->stats()->set_level(32001);
        std::vector<std::uint8_t> bytes = save(entry.world(), "scen9666.fss", "mi9666");
        ASSERT_GT(bytes.size(), 12u);
        ASSERT_EQ(12, bytes[3]);
        const std::array<short, 6> links{32000, 0, 0, -1, 0, 0};
        std::memcpy(bytes.data() + bytes.size() - sizeof(links), links.data(), sizeof(links));
        ASSERT_TRUE(put("scen9666.fss", bytes));
    }

    TestGameWorld strict(9666);
    LevelFileMetadata metadata;
    MissionLoadReport report;
    EXPECT_FALSE(og::data::load_mission(9666, strict.world(), metadata, &report));
    EXPECT_EQ(MissionLoadError::MissingLevel, report.error);
    EXPECT_EQ(9666, report.level_id);
    EXPECT_EQ(kImportedInteriorLevelFirst, report.target_id);

    TestGameWorld lenient(9666);
    ASSERT_TRUE(og::data::load_mission(9666, lenient.world(), metadata, &report,
                                       MissionLoadMode::Lenient));
    EXPECT_EQ(1, og::mission::level_count(lenient.world()))
        << "the pad to 32001 leads out of the mission";
    ASSERT_EQ(1u, report.dropped.size());
    EXPECT_EQ(MissionLinkKind::Below, report.dropped[0].kind);
    EXPECT_EQ(kImportedInteriorLevelFirst, report.dropped[0].target_id);
    EXPECT_EQ(MissionLoadError::MissingLevel, report.dropped[0].why);
}

TEST_F(MissionImport, an_imported_entry_level_saves_as_a_level_of_one_floor_and_saves_again_to_the_same_bytes)
{
    ASSERT_TRUE(stage_two_floors());
    ASSERT_TRUE(stage_three_floor_planes());
    std::vector<std::uint8_t> tie = fixture("scen9662.fss");
    set_record_byte(tie, 3, kTeamByte, 1); // floor 0, with its decor, is the entry
    ASSERT_TRUE(put("scen9663.fss", tie));

    {
        TestGameWorld tw(9661);
        LevelFileMetadata metadata;
        ASSERT_TRUE(og::data::load_level("scen9661.fss", tw.world(), metadata));
        const std::vector<std::uint8_t> once = save(tw.world(), "scen9667.fss", "mi9667");
        ASSERT_GT(once.size(), 4u);
        EXPECT_EQ(9, once[3]) << "no floors, and its link to the band is written as none";
        EXPECT_TRUE(saved_plane("mi9667.png"));
        EXPECT_FALSE(saved_plane("mi9667_f1.png"));

        TestGameWorld again(9667);
        ASSERT_TRUE(og::data::load_level("scen9667.fss", again.world(), metadata));
        EXPECT_EQ(nullptr, again.world().mission()) << "one level";
        EXPECT_EQ((std::vector<std::string>{"", "Stray", "Downstairs"}), names(again.world().oblist));
        EXPECT_EQ(once, save(again.world(), "scen9668.fss", "mi9667"));
    }
    {
        TestGameWorld tw(9663);
        LevelFileMetadata metadata;
        ASSERT_TRUE(og::data::load_level("scen9663.fss", tw.world(), metadata));
        const std::vector<std::uint8_t> once = save(tw.world(), "scen9669.fss", "mi9669");
        ASSERT_GT(once.size(), 4u);
        EXPECT_EQ(11, once[3]);
        EXPECT_EQ(1, once[once.size() - 2]) << "a floor count of 1";
        EXPECT_EQ(1, once.back()) << "and its one decor flag";
        EXPECT_TRUE(saved_plane("mi9669_d0.png"));
        for (const char* plane : {"mi9669_f1.png", "mi9669_f2.png", "mi9669_d1.png", "mi9669_d2.png"})
            EXPECT_FALSE(saved_plane(plane)) << plane;

        TestGameWorld again(9669);
        ASSERT_TRUE(og::data::load_level("scen9669.fss", again.world(), metadata));
        EXPECT_EQ(nullptr, again.world().mission());
        ASSERT_TRUE(again.world().decor.valid());
        EXPECT_EQ(DECOR_SHRUB, cell(again.world().decor, 1, 1));
        EXPECT_EQ(once, save(again.world(), "scen9670.fss", "mi9669"));
    }
}

TEST_F(MissionImport, the_fuzzers_old_two_floor_seed_loads_as_a_mission_and_its_entry_saves_stably)
{
    std::ifstream in(std::string(OG_FUZZ_SCENARIO_CORPUS_DIR) + "/v10_two_floors.fss", std::ios::binary);
    const std::vector<std::uint8_t> seed{std::istreambuf_iterator<char>(in),
                                         std::istreambuf_iterator<char>()};
    ASSERT_FALSE(seed.empty());
    ASSERT_TRUE(put("scen9671.fss", seed));
    ASSERT_TRUE(put("fuzz.png", fixture("imp9661.png")));
    ASSERT_TRUE(put("fuzz_f1.png", fixture("imp9661_f1.png")));

    TestGameWorld tw(9671);
    LevelFileMetadata metadata;
    ASSERT_TRUE(og::data::load_level("scen9671.fss", tw.world(), metadata));
    ASSERT_EQ(2, og::mission::level_count(tw.world()));
    EXPECT_TRUE(tw.world().oblist.empty());
    const GameWorld& upper = level(tw.world(), kImportedInteriorLevelFirst);
    ASSERT_EQ(1u, upper.oblist.size());
    EXPECT_EQ("Fuzz guard", upper.oblist.front()->stats()->name);
    EXPECT_EQ(5, upper.oblist.front()->spawn_delay());

    const std::vector<std::uint8_t> once = save(tw.world(), "scen9672.fss", "mi9672");
    ASSERT_FALSE(once.empty());
    TestGameWorld again(9672);
    ASSERT_TRUE(og::data::load_level("scen9672.fss", again.world(), metadata));
    EXPECT_EQ(once, save(again.world(), "scen9673.fss", "mi9672"));
}

TEST_F(MissionImport, a_hero_takes_the_stair_of_an_imported_mission_to_the_floor_above)
{
    ASSERT_TRUE(stage_two_floors());
    LoadedMission loaded(9661);
    ASSERT_TRUE(loaded.loaded);
    GameWorld& root = loaded.level.world();
    ASSERT_EQ(2, og::mission::level_count(root));
    GameWorld& upper = level(root, kImportedInteriorLevelFirst);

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
    EXPECT_EQ(&upper, og::mission::level_of(*hero)) << "the stair up of floor 0 leads to floor 1";
    EXPECT_EQ(4 * GRID_SIZE, hero->xpos());
    EXPECT_EQ(4 * GRID_SIZE, hero->ypos());
}

// The mission loader names every walker's level in its spawn point once the
// mission is in (design 7.4): "Upstairs", placed on floor 1 of an old file of
// two floors, has a spawn point in the level that floor became, and the entry
// level's walkers keep the entry level. With respawns on Everyone, Upstairs
// shot dead by a sentry in its level comes back there, at its post.
// Break: MissionLoader::run without og::mission::note_spawn_levels (the spawn
// point names the entry level, and Upstairs comes back in the entry level).
TEST_F(MissionImport, an_old_files_foe_on_its_upper_floor_respawns_on_that_level)
{
    ASSERT_TRUE(stage_two_floors());
    LoadedMission loaded(9661);
    ASSERT_TRUE(loaded.loaded);
    GameWorld& root = loaded.level.world();
    ASSERT_EQ(2, og::mission::level_count(root));
    GameWorld& upper = level(root, kImportedInteriorLevelFirst);
    ASSERT_EQ(1, og::mission::index_of(upper));
    ASSERT_EQ((std::vector<std::string>{"Upstairs"}), names(upper.oblist));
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
