/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A generator's stack made into a mission and written
// (og::mapgen::finish_stack, resources/mapgen/stack_files.h): the shipped
// interior numbers, the files of every level as the mission loader reads them
// back, the titles and briefing, a draft of one storey written to the bytes
// the level editor saves, and a level that cannot be written.

#include "../test_game_world_fixture.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_selection.h>
#include <openglad/resources/mapgen/stack_files.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <list>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace og::mapgen;

std::vector<std::uint8_t> written(const std::string& path)
{
    return og::resources::read_file(("temp/" + path).c_str());
}

void remove_written(const std::vector<int>& ids)
{
    std::error_code ec;
    for (const int id : ids)
    {
        std::filesystem::remove(get_user_path() + std::format("temp/scen/scen{}.fss", id), ec);
        const std::string grid = og::data::level_grid_name(id);
        std::filesystem::remove(get_user_path() + "temp/pix/" + grid + ".png", ec);
        std::filesystem::remove(get_user_path() + "temp/pix/" + grid + "_d0.png", ec);
    }
}

PixieData& level_grid(GameWorld& w)
{
    return w.grid;
}

PixieData& level_grid(StackDraft& d)
{
    return d.grid(0);
}

// A level of tw x th grass: one world, or a draft of one storey.
void init_level(GameWorld& w, int tw, int th)
{
    init_world(w, tw, th);
}

void init_level(StackDraft& d, int tw, int th)
{
    init_world(d, 1, tw, th);
}

// The builders asked of one world, or of the one storey of a draft.
bool decor_at(GameWorld& w, int tx, int ty, unsigned char decor_id)
{
    return paint_decor(w, tx, ty, decor_id);
}

bool decor_at(StackDraft& d, int tx, int ty, unsigned char decor_id)
{
    return paint_decor(d, 0, tx, ty, decor_id);
}

void start_at(GameWorld& w, int tx, int ty)
{
    place_start(w, tx, ty);
}

void start_at(StackDraft& d, int tx, int ty)
{
    place_start(d, 0, tx, ty);
}

walker* generator_at(GameWorld& w, int family, int team, int tx, int ty, int level)
{
    return place_generator(w, family, team, tx, ty, level);
}

walker* generator_at(StackDraft& d, int family, int team, int tx, int ty, int level)
{
    return place_generator(d, family, team, 0, tx, ty, level);
}

void exit_at(GameWorld& w, int tx, int ty, int destination)
{
    place_exit(w, tx, ty, destination);
}

void exit_at(StackDraft& d, int tx, int ty, int destination)
{
    place_exit(d, 0, tx, ty, destination);
}

StackHeader titled(const char* title)
{
    StackHeader header;
    header.title = title;
    return header;
}

void copy_services(const GameWorld& from, GameWorld& to)
{
    to.entity_factory = from.entity_factory;
    to.entity_configurator = from.entity_configurator;
    to.entity_derived_stats = from.entity_derived_stats;
}

// Writes into the write dir's temp/ tree and mounts it, so the production
// loader finds the levels written as scen/scen<N>.fss and pix/<grid>.png.
class StackFiles : public ::testing::Test
{
protected:
    void SetUp() override
    {
        user_path_ = get_user_path();
        ASSERT_TRUE(og::resources::set_write_dir(user_path_));
        (void)og::resources::mount(user_path_.c_str(), nullptr, 1);
        create_dir(user_path_ + "temp");
        create_dir(user_path_ + "temp/scen");
        create_dir(user_path_ + "temp/pix");
        temp_path_ = user_path_ + "temp";
        mounted_ = og::resources::mount(temp_path_.c_str(), nullptr, 1);
        ASSERT_TRUE(mounted_);
        og::data::clear_level_exit_cache();
    }

    void TearDown() override
    {
        og::data::clear_level_exit_cache();
        (void)og::resources::set_write_dir(user_path_);
        if (mounted_)
            (void)og::resources::unmount(temp_path_.c_str());
    }

    std::string user_path_;
    std::string temp_path_;
    bool mounted_ = false;
};

} // namespace

TEST_F(StackFiles, a_draft_is_written_as_the_mission_the_loader_reads_back)
{
    EXPECT_EQ(7401, shipped_interior_number(640, 1));
    EXPECT_EQ(7402, shipped_interior_number(640, 2));
    EXPECT_EQ(1052, shipped_interior_number(5, 2));

    TestGameWorld tw(640);
    StackDraft d(tw.world());
    init_world(d, 3, 10, 8);
    stair_pair(d, 0, 2, 2);
    stair_pair(d, 1, 5, 5);
    place_start(d, 1, 1, 1);
    place_living(d, FAMILY_ELF, 1, 0, 6, 6, 1);
    place_exit(d, 2, 7, 6, 77);

    StackHeader header;
    header.title = "Stair Well";
    header.description = {"Up the stairs and", "down again."};
    header.type = GameWorld::TYPE_CAN_EXIT_WHENEVER;
    header.par_value = 3;
    header.time_bonus_limit = 3500;
    std::unique_ptr<GameWorld> root = finish_stack(d, 640, header);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ(0, d.storey_count());
    EXPECT_EQ(640, root->id) << "the middle storey holds the start marker";

    // Every level is a file of its own, named by its number.
    for (const int id : {640, 7401, 7402})
    {
        SCOPED_TRACE(std::format("level {}", id));
        EXPECT_FALSE(written(std::format("scen/scen{}.fss", id)).empty());
        EXPECT_FALSE(written("pix/" + og::data::level_grid_name(id) + ".png").empty());
    }

    // The mission loader reads them back as the mission finish_stack made.
    TestGameWorld loaded(640);
    og::data::LevelFileMetadata metadata;
    og::data::MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(640, loaded.world(), metadata, &report))
        << static_cast<int>(report.error) << " at " << report.level_id;
    ASSERT_EQ(og::mission::level_count(*root), og::mission::level_count(loaded.world()));
    for (int i = 0; i < og::mission::level_count(*root); ++i)
    {
        const GameWorld& made = *og::mission::level_at(*root, i);
        const GameWorld& read = *og::mission::level_at(loaded.world(), i);
        SCOPED_TRACE(std::format("level {}", made.id));
        EXPECT_EQ(made.id, read.id) << "the same level at the same index";
        EXPECT_EQ(made.title, read.title);
        EXPECT_EQ(made.type, read.type);
        EXPECT_EQ(3, read.par_value);
        EXPECT_EQ(3500, read.time_bonus_limit);
        EXPECT_EQ(made.below_link.level_id, read.below_link.level_id);
        EXPECT_EQ(made.above_link.level_id, read.above_link.level_id);
        EXPECT_EQ(made.oblist.size(), read.oblist.size());
        EXPECT_EQ(made.fxlist.size(), read.fxlist.size());
    }
    EXPECT_EQ((std::vector<int>{640, 7401, 7402}),
              (std::vector<int>{og::mission::level_at(*root, 0)->id,
                                og::mission::level_at(*root, 1)->id,
                                og::mission::level_at(*root, 2)->id}));
    EXPECT_EQ("Stair Well", og::mission::level_at(*root, 0)->title);
    EXPECT_EQ("Stair Well (level 2)", og::mission::level_at(*root, 1)->title);
    EXPECT_EQ("Stair Well (level 3)", og::mission::level_at(*root, 2)->title);
    EXPECT_EQ(GameWorld::TYPE_CAN_EXIT_WHENEVER,
              og::mission::level_at(*root, 2)->type & GameWorld::TYPE_MISSION_RULES);
    EXPECT_EQ("scen0640", metadata.grid_file);
    EXPECT_TRUE(metadata.generated);
    EXPECT_EQ((std::list<std::string>{"Up the stairs and", "down again."}), metadata.description);

    // An interior level is marked generated and carries no briefing.
    TestGameWorld interior(7401);
    og::data::LevelFileMetadata interior_metadata;
    ASSERT_TRUE(og::data::load_level("scen7401.fss", interior.world(), interior_metadata));
    EXPECT_EQ("scen7401", interior_metadata.grid_file);
    EXPECT_TRUE(interior_metadata.generated);
    EXPECT_TRUE(interior_metadata.description.empty());

    remove_written({640, 7401, 7402});
}

TEST_F(StackFiles, a_long_title_gives_up_its_end_to_an_interior_levels_number)
{
    // A title that fills the level file's 30-byte title field.
    const std::string title = "Thirty Characters Of Long Name";
    ASSERT_EQ(30u, title.size());

    TestGameWorld tw(650);
    StackDraft d(tw.world());
    init_world(d, 2, 8, 8);
    place_start(d, 0, 1, 1);
    std::unique_ptr<GameWorld> root = finish_stack(d, 650, titled(title.c_str()));
    ASSERT_NE(nullptr, root);
    ASSERT_EQ(2, og::mission::level_count(*root));
    EXPECT_EQ(title, root->title) << "the entry keeps its title whole";
    EXPECT_EQ("Thirty Characters Of (level 2)", og::mission::level_at(*root, 1)->title);

    // The files hold the titles the mission was made with.
    TestGameWorld loaded(650);
    og::data::LevelFileMetadata metadata;
    og::data::MissionLoadReport report;
    ASSERT_TRUE(og::data::load_mission(650, loaded.world(), metadata, &report))
        << static_cast<int>(report.error) << " at " << report.level_id;
    ASSERT_EQ(2, og::mission::level_count(loaded.world()));
    EXPECT_EQ(title, og::mission::level_at(loaded.world(), 0)->title);
    EXPECT_EQ(og::mission::level_at(*root, 1)->title,
              og::mission::level_at(loaded.world(), 1)->title);

    remove_written({650, shipped_interior_number(650, 1)});
}

TEST_F(StackFiles, a_draft_of_one_storey_writes_the_bytes_the_level_editor_saves)
{
    TestGameWorld tw(9301);
    const auto build = [](auto& target) {
        init_level(target, 12, 9);
        PixieData& g = level_grid(target);
        paint_rect(g, 0, 0, 11, 8, PIX_WALL2);
        paint_rect(g, 1, 1, 10, 7, PIX_COBBLE_1);
        decor_at(target, 2, 2, DECOR_BRAZIER);
        start_at(target, 4, 4);
        generator_at(target, FAMILY_TENT, 1, 7, 3, 2);
        exit_at(target, 9, 6, 1);
        smooth_world(target);
    };

    // The level built in one world and saved the way the generators saved
    // a level before.
    GameWorld world(77u);
    copy_services(tw.world(), world);
    build(world);
    world.title = "One Room";
    world.par_value = 2;
    world.time_bonus_limit = 3000;
    og::data::LevelFileMetadata metadata;
    metadata.grid_file = "scen9301";
    metadata.generated = true;
    metadata.description = {"A room."};
    ASSERT_TRUE(og::data::save_level(world, "scen9301.fss", metadata));
    const std::vector<std::uint8_t> fss = written("scen/scen9301.fss");
    const std::vector<std::uint8_t> grid = written("pix/scen9301.png");
    const std::vector<std::uint8_t> decor = written("pix/scen9301_d0.png");
    ASSERT_FALSE(fss.empty());
    ASSERT_FALSE(decor.empty()) << "the level has decor";
    remove_written({9301});

    // The same level as a draft of one storey.
    GameWorld services(77u);
    copy_services(tw.world(), services);
    StackDraft d(services);
    build(d);
    StackHeader header;
    header.title = "One Room";
    header.description = {"A room."};
    header.par_value = 2;
    header.time_bonus_limit = 3000;
    std::unique_ptr<GameWorld> root = finish_stack(d, 9301, header);
    ASSERT_NE(nullptr, root);
    EXPECT_EQ(nullptr, root->mission());
    EXPECT_EQ(fss, written("scen/scen9301.fss"));
    EXPECT_EQ(grid, written("pix/scen9301.png"));
    EXPECT_EQ(decor, written("pix/scen9301_d0.png"));
    remove_written({9301});
}

TEST_F(StackFiles, a_level_that_cannot_be_written_fails_the_finish_and_says_which)
{
    TestGameWorld tw(640);
    StackDraft d(tw.world());
    init_world(d, 2, 6, 6);
    place_start(d, 0, 1, 1);

    // A write dir with no temp/scen/ in it takes no level file.
    const std::string nowhere = user_path_ + "stack_files_nowhere";
    std::error_code ec;
    std::filesystem::remove_all(nowhere, ec);
    create_dir(nowhere);
    ASSERT_TRUE(og::resources::set_write_dir(nowhere));
    std::string error;
    std::unique_ptr<GameWorld> root = finish_stack(d, 640, titled("Nowhere"), &error);
    ASSERT_TRUE(og::resources::set_write_dir(user_path_));
    EXPECT_EQ(nullptr, root);
    EXPECT_EQ("could not write level 640 (scen640.fss)", error);

    // Without an error string the failure is still a null root.
    StackDraft again(tw.world());
    init_world(again, 1, 6, 6);
    ASSERT_TRUE(og::resources::set_write_dir(nowhere));
    EXPECT_EQ(nullptr, finish_stack(again, 641, titled("Nowhere")));
    ASSERT_TRUE(og::resources::set_write_dir(user_path_));
    std::filesystem::remove_all(nowhere, ec);
}
