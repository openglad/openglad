/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The level files of a small mission that the play tests load through the
// game's own loaders (docs/multi-level-design.md), written by the production
// level writer into the write dir's temp/ tree and found there through an
// appended mount, after the campaign's own files:
//
//   9873 (interior, above)      a team-0 start marker, a foe, the down stair
//     | stair (20,10)
//   9870 (entry)                three team-0 start markers, a foe, the up
//     | hole (30,20) down         stair, a hole and the down stair back
//     | stair (10,40) back up
//   9872 (interior, below)      a foe, the up stair, an exit pad to 9874
//     | pad
//   9874 (interior, no link)    a foe, the pad back to 9872 and the exit pad
//                               out of the mission, to 9871
//
// 9871 is the level after the entry level; no file is written for it.
#pragma once

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_selection.h>

#include <format>
#include <string>
#include <vector>

namespace og::test::mission_play {

inline constexpr int kEntry = 9870;
inline constexpr int kNext = 9871;  // the level after the entry level: no file
inline constexpr int kBelow = 9872;
inline constexpr int kAbove = 9873;
inline constexpr int kFar = 9874;

// Grid cells of the exit tiles. The stair pairs sit on the same cell of both
// levels (the links have no offset), and the hole falls onto the same cell
// below.
inline constexpr int kStairUpX = 20;  // the entry level's up stair, the level above's down stair
inline constexpr int kStairUpY = 10;
inline constexpr int kHoleX = 30;  // the entry level's air
inline constexpr int kHoleY = 20;
inline constexpr int kStairBackX = 10;  // the level below's up stair, the entry level's down stair
inline constexpr int kStairBackY = 40;

// Where the exit pads stand.
inline constexpr short kPadToFarX = 288;  // in the level below
inline constexpr short kPadToFarY = 608;
inline constexpr short kPadBackX = 160;  // in the fourth level, back to the level below
inline constexpr short kPadBackY = 160;
inline constexpr short kPadOutX = 480;  // in the fourth level, out of the mission
inline constexpr short kPadOutY = 480;

// Every level's one foe stands in its far corner.
inline constexpr short kFoeX = 560;
inline constexpr short kFoeY = 880;
inline constexpr int kFoeLevel = 2;

struct Spot
{
    short x = 0;
    short y = 0;
};

struct Tile
{
    int x = 0;
    int y = 0;
    unsigned char pix = 0;
};

struct Pad
{
    short x = 0;
    short y = 0;
    int to = 0;
};

struct PlayLevel
{
    int id = 0;
    bool interior = false;
    GameWorld::StackLink below{};
    GameWorld::StackLink above{};
    std::vector<Tile> tiles{};
    std::vector<Pad> pads{};
    std::vector<Spot> markers{};  // team-0 start markers
    std::vector<Spot> foes{};     // team-1 soldiers of level kFoeLevel
};

inline std::vector<PlayLevel> play_levels()
{
    const Spot foe{kFoeX, kFoeY};
    return {
        {.id = kEntry,
         .below = {kBelow, 0, 0},
         .above = {kAbove, 0, 0},
         .tiles = {{kStairUpX, kStairUpY, PIX_ZSTAIR_UP},
                   {kHoleX, kHoleY, PIX_AIR},
                   {kStairBackX, kStairBackY, PIX_ZSTAIR_DOWN}},
         .markers = {{96, 128}, {160, 128}, {224, 128}},
         .foes = {foe}},
        {.id = kBelow,
         .interior = true,
         .above = {kEntry, 0, 0},
         .tiles = {{kStairBackX, kStairBackY, PIX_ZSTAIR_UP}},
         .pads = {{kPadToFarX, kPadToFarY, kFar}},
         .foes = {foe}},
        {.id = kAbove,
         .interior = true,
         .below = {kEntry, 0, 0},
         .tiles = {{kStairUpX, kStairUpY, PIX_ZSTAIR_DOWN}},
         .markers = {{96, 128}},
         .foes = {foe}},
        {.id = kFar,
         .interior = true,
         .pads = {{kPadBackX, kPadBackY, kBelow}, {kPadOutX, kPadOutY, kNext}},
         .foes = {foe}},
    };
}

// Saves `spec` as scen<id>.fss with grid mp<id> through the production writer.
inline bool write_play_level(const PlayLevel& spec)
{
    LevelRuntimeData level(spec.id, true);
    level.create_new_grid();
    GameWorld& w = level.world();
    w.type = static_cast<char>(spec.interior ? SCEN_TYPE_INTERIOR : 0);
    w.below_link = spec.below;
    w.above_link = spec.above;
    for (const Tile& t : spec.tiles)
        w.grid.data[static_cast<std::size_t>(t.x + t.y * w.grid.w)] = t.pix;
    for (const Pad& p : spec.pads)
    {
        walker* pad = w.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        if (pad == nullptr)
            return false;
        pad->setxy(p.x, p.y);
        pad->stats()->set_level(static_cast<short>(p.to));
    }
    for (const Spot& m : spec.markers)
    {
        walker* marker = w.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
        if (marker == nullptr)
            return false;
        marker->set_team_num(0);
        marker->setxy(m.x, m.y);
    }
    for (const Spot& f : spec.foes)
    {
        walker* foe = w.add_ob(Order::Living, FAMILY_SOLDIER);
        if (foe == nullptr)
            return false;
        foe->set_team_num(1);
        foe->setxy(f.x, f.y);
        foe->stats()->set_level(static_cast<short>(kFoeLevel));
    }
    og::data::LevelFileMetadata metadata;
    metadata.grid_file = std::format("mp{}", spec.id);
    return og::data::save_level(w, std::format("scen{}.fss", spec.id), metadata);
}

inline bool write_play_mission()
{
    for (const PlayLevel& spec : play_levels())
    {
        if (!write_play_level(spec))
            return false;
    }
    return true;
}

// The write dir's temp/ tree, mounted after whatever is mounted already (the
// campaign's files keep their place), for the scope: the loaders find the
// level files the writer put there as scen/scen<N>.fss and their grids as
// pix/mp<N>.png.
class ScopedPlayMount
{
public:
    ScopedPlayMount()
    {
        const std::string user_path = get_user_path();
        if (!og::resources::set_write_dir(user_path))
            return;
        // Fails harmlessly when the user dir is mounted already.
        (void)og::resources::mount(user_path.c_str(), nullptr, 1);
        create_dir(user_path + "temp");
        create_dir(user_path + "temp/scen");
        create_dir(user_path + "temp/pix");
        temp_path_ = user_path + "temp";
        mounted_ = og::resources::mount(temp_path_.c_str(), nullptr, 1);
        og::data::clear_level_exit_cache();
    }
    ~ScopedPlayMount()
    {
        og::data::clear_level_exit_cache();
        if (mounted_)
            (void)og::resources::unmount(temp_path_.c_str());
    }
    ScopedPlayMount(const ScopedPlayMount&) = delete;
    ScopedPlayMount& operator=(const ScopedPlayMount&) = delete;

    [[nodiscard]] bool mounted() const noexcept { return mounted_; }

private:
    std::string temp_path_;
    bool mounted_ = false;
};

}  // namespace og::test::mission_play
