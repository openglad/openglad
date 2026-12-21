/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <vector>

class GameWorld;
class PixieData;

namespace og::io {
class OgFile;
}

namespace og::data {

struct LevelFileMetadata {
    std::string grid_file;
    std::list<std::string> description;
    // Provenance mark (SCEN_TYPE_GENERATED in the .fss type byte): true
    // when a campaign generator emitted the scen. File-side metadata only —
    // the loader strips the bit before GameWorld::type is assigned and the
    // writer ORs it back from here, so the sim never sees it. Classic
    // files carry 0 and default to false.
    bool generated = false;
};

enum class LevelFileIoError {
    None = 0,
    OpenReadFailed,
    OpenWriteFailed,
    InvalidHeader,
    ParseFailed,
    UnsupportedVersion,
    SerializeFailed
};

// Reads one level file into `world` (cleared first) and never opens another
// level's file. A version-12 file carries the level's two stack links
// (docs/multi-level-design.md 3.1). An old file of several floors (version 10
// or 11) is read as a mission of one level per floor, built in `world`
// (docs/multi-level-design.md 3.4): the entry level is the floor with the
// most team-0 start markers (the lowest on a tie, floor 0 with none) and
// keeps `world`'s number; the others, bottom to top, are interior levels
// 32000, 32001, ... (kImportedInteriorLevelFirst), each joined to its
// neighbours with offset 0. Such a file with more than 17 floors does not
// load, nor does one read into a level of another world's mission, nor one
// whose own number is of the band or above kMaxLinkedLevelNumber (a link
// could not name its entry level).
bool load_level(const std::string& path,
                GameWorld& world,
                LevelFileMetadata& metadata,
                LevelFileIoError* out_error = nullptr);

// --- A mission of several levels (docs/multi-level-design.md 3.3) ------------

// Why a mission did not load, or why a link of it was dropped.
enum class MissionLoadError : std::uint8_t {
    None = 0,
    LevelFile,         // a level's file did not load (file_error says why)
    MissingLevel,      // a stack link names a level whose file cannot be read
    NotInterior,       // a stack link names a level that is not interior
    LinkEndsDisagree,  // the two ends of a stack link do not name each other
    TooManyLevels,     // the mission would hold more than 32 levels
};

// Strict: any of the errors above fails the whole load (play). Lenient: a
// stack link with a broken target or a disagreeing end is dropped, and a
// level past the 32nd is left out, each reported (the level editor).
enum class MissionLoadMode : std::uint8_t { Strict, Lenient };

// Which way a level of the mission named the level it could not have.
enum class MissionLinkKind : std::uint8_t { Below, Above, Pad };

// One link or pad the lenient load dropped. A dropped stack link is set to no
// link in the loaded level; a dropped pad stays, and names a level that is
// not in the mission.
struct DroppedMissionLink {
    int level_id = 0;   // the level that holds the link or the pad
    MissionLinkKind kind = MissionLinkKind::Below;
    int target_id = 0;  // the level it names
    MissionLoadError why = MissionLoadError::None;
};

struct MissionLoadReport {
    MissionLoadError error = MissionLoadError::None;
    LevelFileIoError file_error = LevelFileIoError::None;
    // The level whose file did not load, or that holds the failing link or
    // pad; for a link or a pad, target_id is the level it names (else 0).
    int level_id = 0;
    int target_id = 0;
    // The file metadata of every level but the entry, in mission index order:
    // level i's is at [i - 1]. A level made from a floor of an old file of
    // several floors has no file of its own: its metadata names only its
    // grid, by its level number (level_grid_name), and the file's provenance.
    std::vector<LevelFileMetadata> member_metadata;
    std::vector<DroppedMissionLink> dropped;
};

// Loads level `entry_id` (scen<entry_id>.fss) into `root` with load_level,
// then its mission: breadth first, every interior level named by a stack link
// or an exit pad of a level already in it, each into a new world added to
// root's mission before its file is read (so its entities take their ids
// from the root's counter). Order: the entry level is index 0, then the
// levels in the order they are found: a level's below link, its above link,
// then its exit pads in object order. A pad naming a level that is not
// interior, or has no file, pulls nothing in (it leads out of the mission).
// Then every stack link must agree with its other end, and the arrival spot
// of every level is noted (og::mission::note_arrival_spots: its first team-0
// start marker, before any team takes it). A level with no link and no pad
// into a mission stays a lone world (no mission object). An entry file of
// several floors arrives as a mission already (load_level), whose levels are
// walked like any other. No file is opened for a number of the import band
// (32000-32015): a stack link to one that is not in the mission names a
// missing level, and a pad to one leads out of the mission.
// While a level's file is read, the installed gameplay context (if any)
// points at that level; it is restored on return. On failure `root` is
// cleared (no mission, no content) and `report` says why.
bool load_mission(int entry_id,
                  GameWorld& root,
                  LevelFileMetadata& metadata,
                  MissionLoadReport* report = nullptr,
                  MissionLoadMode mode = MissionLoadMode::Strict);

// The grid name of level `level_id`, which also names the planes derived from
// it: "scen%04d" up to 9999, "lv%05d" above (both fit the file's 8-byte grid
// field).
std::string level_grid_name(int level_id);

bool load_level(const std::string& path,
                GameWorld& world,
                std::string& grid_file,
                std::list<std::string>& description,
                const std::function<void()>& prepare_for_load,
                LevelFileIoError* out_error = nullptr);

bool save_level(GameWorld& world,
                const std::string& path,
                const LevelFileMetadata& metadata,
                LevelFileIoError* out_error = nullptr);

// Serialize only the scenario (.fss) payload. Does not write the grid .png file.
bool save_level_scenario_file(GameWorld& world,
                              const std::string& path,
                              const LevelFileMetadata& metadata,
                              LevelFileIoError* out_error = nullptr);

// Helpers kept for compatibility tests and legacy wrappers.
short load_version_2(og::io::OgFile& infile, GameWorld* world, LevelFileMetadata* metadata);
short load_version_3(og::io::OgFile& infile, GameWorld* world, LevelFileMetadata* metadata);
short load_version_4(og::io::OgFile& infile, GameWorld* world, LevelFileMetadata* metadata);
short load_version_5(og::io::OgFile& infile, GameWorld* world, LevelFileMetadata* metadata);
short load_version_6(og::io::OgFile& infile, GameWorld* world, LevelFileMetadata* metadata,
                     short version);
short load_scenario_version(og::io::OgFile& infile, GameWorld* world,
                            LevelFileMetadata* metadata, short version);

bool save_grid_file(const char* gridname, const PixieData& grid);

// --- Tower Climb user-dir level pipeline (docs/tower-triple-design.md D7). ---
// Generated tower floors are written DIRECTLY to <user_path>/scen/ and
// <user_path>/pix/ (the PhysFS write dir), NOT through the editor's temp/
// staging — no runtime repack/remount. Loads fall through the mounted
// tower .glad miss (it carries only the Gate, ids >= 701 are never members)
// to the appended user-path mount. Same payload/PNG writers as save_level,
// so the version cascade is preserved (a level with a stack link is written
// as version 12). metadata.grid_file may be left empty: it defaults to
// level_grid_name(id).
bool save_level_to_user_dir(GameWorld& world,
                            int id,
                            const LevelFileMetadata& metadata,
                            LevelFileIoError* out_error = nullptr);

// A tower floor's files are its mission (docs/multi-level-design.md 3.5): the
// entry level `id` and every level its stack links reach, following the links
// of each level found in turn. True when every one of them has its COMPLETE
// required file set non-empty in user_path: the .fss, its grid PNG, and every
// "{grid}_fN" extra floor plane an old multi-floor .fss's floor_count
// implies. A torn set (a truncated .fss, a missing or zero-byte member file —
// e.g. interrupted IDBFS persistence) reads as absent, so the caller
// regenerates the whole floor from (seed, N). Decor ("_dN") planes are not
// required: the writer skips empty ones, so absence is ambiguous and the
// loader treats decor loss as cosmetic.
bool tower_floor_files_exist(int id);

// Removes the tower floor's files from user_path: for the entry level `id` and
// every level its stack links reach (read before anything is removed),
// scen<level>.fss plus every derived grid/decor PNG (level_grid_name(level)
// and its "_f"/"_d" planes). Returns true when anything was removed — the
// run-start prune (tower_progression.cpp) stops at the first floor that left
// nothing (floors are contiguous). A level the links cannot reach because the
// entry level's file is gone or torn stays; the prune removes a floor's upper
// storeys by number as well (og::tower::delete_upper_storey_files).
bool delete_tower_floor_files(int id);

// Read a scenario title from a .fss file with typed error reporting.
LevelFileIoError load_scenario_title_with_error(const char* filename,
                                                std::string& out_title);

// Read a scenario title from a .fss file. Returns "none" on failure.
std::string load_scenario_title(const char* filename);

// Read the type byte of scen/<stem>.fss from its header alone (the raw byte,
// SCEN_TYPE_GENERATED included). A version-2 to 4 file has none and reads as
// 0; a version this build cannot read is UnsupportedVersion. out_type is 0
// on any error.
LevelFileIoError load_scenario_type_with_error(const std::string& stem,
                                               unsigned char& out_type);

// True when scen<level_id>.fss reads and is marked SCEN_TYPE_INTERIOR.
bool level_is_interior(int level_id);

} // namespace og::data
