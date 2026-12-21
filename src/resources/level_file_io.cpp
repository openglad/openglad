/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include <openglad/resources/level_file_io.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/core/util.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mission_routes.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/og_file.h>

bool write_pixie_png(const char* filepath, const PixieData& data);

#include <openglad/resources/filesystem_sync.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using og::data::LevelFileIoError;
using og::data::LevelFileMetadata;

// v10 adds multi-floor support: per-object floor/z packed into the existing
// reserved/filler bytes, a trailing floor_count byte, and derived-name extra
// floor grid PNGs ("{grid}_f{N}.png"). v10 also carries per-placed-NPC extras
// in the same reserved block: npc_flags at [3] (bit 0 = specials disabled,
// bit 1 = guard "hold post" policy, bit 2 = SAVE_ALL "protected") and a
// uint16 delayed-spawn tick count at [4..5]; the rest of the block is
// zero-filled. v2-9 read paths are untouched
// and all-default levels still save as v9 (byte-identical). See
// docs/z-axis-design.md.
//
// v11 adds per-floor DECOR planes (BASE + DECOR tile layering): a uint8
// decor_present[floor_count] array immediately after the floor_count byte,
// plus a derived-name indexed PNG "{grid}_d{N}.png" per flagged floor
// (INCLUDING floor 0; byte = decor id from core/decordefs.h, 0 = none, same
// dims as that floor's grid). The writer downgrades to v10/v9 whenever every
// decor plane is empty, so decor-free levels re-save byte-identical (the
// parity/round-trip pin), and old engines refuse v11 cleanly instead of
// silently dropping blocking decor.
//
// v12 adds the level's two stack links of a mission of several levels
// (docs/multi-level-design.md 3.1): after the v11 tail (a floor count that
// must be 1 and its one decor flag) six little-endian i16s, below_id,
// below_dx, below_dy, above_id, above_dx, above_dy. An id of 0 or less is no
// link (read back as -1 with offset 0). The per-object floor and height bytes
// are written as 0 and not read. The writer emits v12 only for a level with
// a stack link and otherwise keeps the v11/v10/v9 cascade, so every level
// without one saves to the same bytes as before.
//
// A level holds no floors now. A v10 or v11 file of several floors still loads:
// as a mission of one level per floor (docs/multi-level-design.md 3.4, see
// import_floors below). Nothing writes several floors any more: the floor
// count byte is always 1 and no "{grid}_fN" plane is written.
constexpr char kScenarioVersion = 12;
constexpr short kMaxScenarioObjects = 4096;
// An old file of several floors becomes its entry level and one interior level
// for each number of the reserved band: at most 17 floors.
constexpr int kMaxImportedFloors =
    1 + (kImportedInteriorLevelLast - kImportedInteriorLevelFirst + 1);

bool rw_read_exact_or_log(og::io::OgFile& file, void* dst, size_t size,
                          size_t count)
{
    const size_t got = file.read(dst, size, count);
    if (got != count)
    {
        Log("Read error: expected {} items, got {}\n", count, got);
        return false;
    }
    return true;
}

unsigned char sanitize_loaded_team_num(unsigned char team_num)
{
    if (team_num <= MAX_TEAM)
        return team_num;
    LogWarn("Scenario object uses invalid team id {}. Clamping to team 0.\n",
            static_cast<int>(team_num));
    return 0;
}

void fill_fixed_field(char* dst, size_t fixed_len, std::string_view src,
                      const char* field_name)
{
    memset(dst, 0, fixed_len);
    const size_t to_copy = std::min(src.size(), fixed_len);
    memcpy(dst, src.data(), to_copy);
    if (src.size() > fixed_len)
    {
        LogWarn("Truncating {} to {} bytes for scenario serialization.\n",
                field_name, fixed_len);
    }
}

std::string ensure_png_extension(std::string_view name)
{
    std::string s(name);
    if (s.size() >= 4 && s.compare(s.size() - 4, 4, ".png") == 0)
        return s;
    const bool ends_with_legacy_pix_ext =
        s.size() >= 4 &&
        s[s.size() - 4] == '.' &&
        s[s.size() - 3] == 'p' &&
        s[s.size() - 2] == 'i' &&
        s[s.size() - 1] == 'x';
    if (ends_with_legacy_pix_ext)
        s.replace(s.size() - 4, 4, ".png");
    else
        s += ".png";
    return s;
}

void set_error(LevelFileIoError* out_error, LevelFileIoError err)
{
    if (out_error != nullptr)
        *out_error = err;
}

// A stack link as a version-12 file holds it: an id of 0 or less is no link,
// with no offset.
GameWorld::StackLink read_stack_link(short level_id, short dx, short dy)
{
    if (level_id <= 0)
        return GameWorld::StackLink{};
    return GameWorld::StackLink{level_id, dx, dy};
}

// A number of the reserved import band: an interior level made from a floor of
// an old file of several floors. No file has one.
bool in_import_band(int level_id)
{
    return level_id >= kImportedInteriorLevelFirst && level_id <= kImportedInteriorLevelLast;
}

// A stack link as the writer writes it: a link to a number of the reserved
// import band (no file has one) is written as no link.
GameWorld::StackLink written_stack_link(const GameWorld::StackLink& link)
{
    if (!link.present() || in_import_band(link.level_id))
        return GameWorld::StackLink{};
    return link;
}

// Points the installed gameplay context (if any) at the level being read, as
// LevelRuntimeData::load does for its scratch world: the walkers a level's
// file makes register in that level's collision map (setxy) and its spawn
// hooks resolve that level. Restores the context's world when done.
class LevelReadBinding
{
public:
    LevelReadBinding()
        : context_(current_game),
          original_(context_ != nullptr ? context_->world : nullptr)
    {
    }
    LevelReadBinding(const LevelReadBinding&) = delete;
    LevelReadBinding& operator=(const LevelReadBinding&) = delete;
    ~LevelReadBinding() { restore(); }

    void bind(GameWorld& level)
    {
        if (context_ != nullptr)
            context_->world = &level;
    }
    void restore()
    {
        if (context_ != nullptr)
            context_->world = original_;
    }

private:
    GameplayContext* context_ = nullptr;
    GameWorld* original_ = nullptr;
};

// One object of a level file as it was read, before it is made in its level.
struct ObjectRecord
{
    unsigned char order = 0;
    unsigned char family = 0;
    short x = 0;
    short y = 0;
    unsigned char team = 0;
    char command = 0;
    short level = 0;
    std::string name;
    std::array<char, 20> reserved{};
};

// Makes `object` in `level` (the 2002 reader made each object as it read it;
// the file's floor count, which says which level an object belongs to, comes
// after the objects, so they are read first and made here).
bool make_object(GameWorld& level, const ObjectRecord& object, short version,
                 LevelFileIoError& err)
{
    const auto temporder = object.order;
    const auto tempfamily = object.family;
    const auto& reserved = object.reserved;

    // A treasure goes in the effects list in every version. The 2002
    // version-3 loader alone put it at the top of the object list ("add
    // to top of list"; version 4 had already gone back). No format the
    // writer emits can say which list a treasure was in, so a version-3
    // level came back from its first save with its treasures in the
    // effects list and in another place in the file.
    walker* new_guy = nullptr;
    if (static_cast<Order>(temporder) == Order::Treasure)
    {
        new_guy = level.add_fx_ob(static_cast<Order>(temporder),
                                  tempfamily);
    }
    else
    {
        new_guy = level.add_ob(static_cast<Order>(temporder), tempfamily);
    }

    if (new_guy == nullptr)
    {
        Log("Error creating object when loading.\n");
        err = LevelFileIoError::ParseFailed;
        return false;
    }

    // v10 repurposes the first 3 reserved/filler bytes for the object's
    // floor + sub-floor z. v2-9 leave these as legacy filler, so z defaults
    // to 0 (legacy flat behavior). The floor byte names the level of an old
    // file of several floors the object is made in (import_floors); the
    // height is applied BEFORE setxy, as it always was. A v12 file is one
    // level: its objects' floor and height bytes are not read.
    if (version >= 10 && version < 12)
    {
        short obj_z = 0;
        std::memcpy(&obj_z, &reserved[1], sizeof(short));
        new_guy->set_worldz(static_cast<float>(obj_z));
    }
    new_guy->setxy(object.x, object.y);
    new_guy->set_team_num(sanitize_loaded_team_num(object.team));

    // Honor the authored per-object command byte — for Livings, and only
    // the GUARD command (A11). The byte has been round-tripped by the
    // writer since the original 2002 format but was read-and-dropped by
    // every loader, so authored guards roamed for 24 years. Restoring is
    // deliberately narrow: no stock campaign ships a non-zero Living
    // command (scan: 0 across gladiator/tryxian/arenas/ctf/concept), so
    // legacy levels and parity goldens are byte-identical; non-Living
    // command bytes are serialization noise (e.g. treasures default act
    // 2) and stay ignored; ACT_CONTROL is never applied from files (a
    // hostile level could steal player control).
    if (static_cast<Order>(temporder) == Order::Living &&
        object.command == ACT_GUARD)
        new_guy->set_act_type(ACT_GUARD);

    if (version >= 3)
        new_guy->stats()->set_level(object.level);

    if (version >= 4)
    {
        new_guy->stats()->name = object.name;
        if (new_guy->stats()->name.size() > 1)
            new_guy->stats()->set_bit_flags(BIT_NAMED, 1);
    }

    if (version >= 10)
    {
        // (The height was applied above, before setxy.)
        // v10 also carries per-placed-NPC extras: npc_flags at reserved[3]
        // (bit 0 = specials disabled, bit 1 = guard "hold post" policy,
        // bit 2 = SAVE_ALL "protected") and a uint16 delayed-spawn tick
        // count at reserved[4..5]. The v10 writer zero-fills the reserved
        // tail, so files authored before these fields read back as
        // defaults (a zero hold-post bit = the wake-on-sight policy).
        const unsigned char npc_flags =
            static_cast<unsigned char>(reserved[3]);
        new_guy->set_specials_disabled((npc_flags & 0x01u) != 0u);
        new_guy->set_guard_hold_post((npc_flags & 0x02u) != 0u);
        new_guy->set_save_all_protected((npc_flags & 0x04u) != 0u);
        std::uint16_t spawn_delay = 0;
        std::memcpy(&spawn_delay, &reserved[4], sizeof(spawn_delay));
        new_guy->set_spawn_delay(spawn_delay);
        // A delayed walker starts the level dormant. Only oblist-resident
        // orders ever go dormant: GameWorld::tick's oblist act phase is
        // what wakes them, so a weapon (weaplist) or treasure (fxlist)
        // carrying a delay would sleep forever. (The level editor still
        // draws and edits dormant walkers; only gameplay hides them.)
        const Order loaded_order = static_cast<Order>(temporder);
        if (spawn_delay > 0 && loaded_order != Order::Weapon &&
            loaded_order != Order::Treasure)
            new_guy->set_dormant(true);
    }

    // Record the authored placement as the object's level-entry spawn
    // point (the classic respawn feature revives level-authored livings
    // here). The level byte is 0: the mission loader gives it the index of
    // the object's level once the whole mission is in
    // (og::mission::note_spawn_levels).
    new_guy->set_spawn_point(object.x, object.y, 0);
    return true;
}

// Reads one floor's planes into `level`: its grid ("{grid}.png" for floor 0,
// "{grid}_fN.png" for floor N of an old file of several floors), the doors'
// frames against it, and its decor plane "{grid}_dN.png" when the file flags
// one.
bool read_level_planes(GameWorld& level, short version, const std::string& grid_name,
                       int floor, bool decor_flagged, LevelFileIoError& err,
                       bool require_valid_grid)
{
    const std::string gridpix = ensure_png_extension(
        (floor == 0) ? grid_name : std::format("{}_f{}", grid_name, floor));
    level.grid = read_pixie_file(gridpix.c_str());
    if (!level.grid.valid())
    {
        // A declared floor plane that fails to load is corruption (the old
        // writer always emitted every plane the floor_count implies):
        // shipping the level with a void story strands gameplay on an
        // impassable floor. Hard-fail so the caller (or the tower heal path)
        // can regenerate/report instead. The editor bridge
        // (require_valid_grid == false) keeps its fix-it-up leniency.
        LogError("Failed to load scenario grid file: {}\n", gridpix);
        if (require_valid_grid)
        {
            err = LevelFileIoError::ParseFailed;
            return false;
        }
        level.pixmaxx = 0;
        level.pixmaxy = 0;
        return true;
    }

    level.pixmaxx = level.grid.w * GRID_SIZE;
    level.pixmaxy = level.grid.h * GRID_SIZE;

    if (version >= 5)
    {
        level.mysmoother.set_target(level.grid);

        // Fix up doors, etc.
        for (auto& uptr : level.weaplist)
        {
            walker* w = uptr.get();
            if (w != nullptr && w->family() == FAMILY_DOOR)
            {
                if (level.mysmoother.query_genre_x_y(
                        w->xpos() / GRID_SIZE,
                        (w->ypos() / GRID_SIZE) - 1) == TYPE_WALL)
                {
                    w->set_frame(1);
                }
            }
        }
    }

    // v11: decor planes. The file carries uint8 decor_present[floor_count]
    // immediately after the floor_count byte (read with the rest of the
    // tail), then each flagged floor loads "{grid}_dN.png". Hostile-file
    // hardening (mirrors the editor's out-of-range grid clamp / ani_count
    // posture): planes whose dims mismatch the floor's grid are dropped with a
    // log, and any byte >= DECOR_MAX clamps to DECOR_NONE. v2..v10 files never
    // flag one, so their decor planes stay invalid — byte-identical behavior.
    if (!decor_flagged)
        return true;
    const std::string dpix =
        ensure_png_extension(std::format("{}_d{}", grid_name, floor));
    PixieData dp = read_pixie_file(dpix.c_str());
    if (!dp.valid() || dp.w != level.grid.w || dp.h != level.grid.h)
    {
        Log("Dropping decor plane {}: missing or dims mismatch\n", dpix);
        return true;
    }
    const std::size_t cells =
        static_cast<std::size_t>(dp.w) * static_cast<std::size_t>(dp.h);
    for (std::size_t c = 0; c < cells; ++c)
    {
        if (dp.data[c] >= DECOR_MAX)
            dp.data[c] = DECOR_NONE;
    }
    level.decor = std::move(dp);
    return true;
}

// An old file of several floors (version 10 or 11) loads as a mission built in
// `world` (docs/multi-level-design.md 3.4). Each floor is read into a level of
// its own, its objects are made in it (an object goes to the floor its floor
// byte names, a byte not below the floor count to floor 0, in the file's
// order), and og::mission::assemble_stack makes the stack a mission: the floor
// with the most team-0 start markers (the lowest on a tie, floor 0 with none)
// is the entry level and keeps `world`'s number; the k-th other floor, bottom
// to top, is interior level 32000 + k - 1; neighbours are linked with offset 0.
// `world` then takes the entry level's place (GameWorld::take_level_content_from).
bool import_floors(GameWorld& world, short version, const std::vector<ObjectRecord>& objects,
                   int floor_count, const std::vector<unsigned char>& decor_present,
                   const std::string& grid_name, LevelFileIoError& err,
                   bool require_valid_grid)
{
    std::vector<std::unique_ptr<GameWorld>> storeys;
    for (int floor = 0; floor < floor_count; ++floor)
    {
        auto storey = std::make_unique<GameWorld>(0u);
        storey->clear();
        storey->id = world.id;
        // A floor's objects are made with the services of the world given and
        // read its settings as they are made (a door's hit points read
        // Gameplay Fixes); the levels take the mission's own when the stack
        // is assembled.
        storey->entity_factory = world.entity_factory;
        storey->entity_configurator = world.entity_configurator;
        storey->entity_derived_stats = world.entity_derived_stats;
        storey->scenario_title_provider = world.scenario_title_provider;
        og::mission::hand_settings(world, *storey);
        storey->title = world.title;
        storey->type = world.type;
        storey->par_value = world.par_value;
        storey->time_bonus_limit = world.time_bonus_limit;
        storeys.push_back(std::move(storey));
    }

    LevelReadBinding binding;
    for (const ObjectRecord& object : objects)
    {
        const int floor = static_cast<unsigned char>(object.reserved[0]);
        GameWorld& storey = *storeys[static_cast<std::size_t>((floor < floor_count) ? floor : 0)];
        binding.bind(storey);
        if (!make_object(storey, object, version, err))
            return false;
    }
    binding.restore();

    for (int floor = 0; floor < floor_count; ++floor)
    {
        const bool decor_flagged =
            version >= 11 && decor_present[static_cast<std::size_t>(floor)] != 0;
        if (!read_level_planes(*storeys[static_cast<std::size_t>(floor)], version, grid_name,
                               floor, decor_flagged, err, require_valid_grid))
            return false;
    }

    // `world` takes the entry level's place: its level content, then the
    // mission it is the root of.
    std::unique_ptr<GameWorld> entry = og::mission::assemble_stack(
        std::move(storeys), world.id,
        [](int k) { return kImportedInteriorLevelFirst + k - 1; });
    world.take_level_content_from(*entry);
    return true;
}

bool read_level_body(og::io::OgFile& infile, short version, GameWorld& world,
                     LevelFileMetadata& metadata, LevelFileIoError& err,
                     bool require_valid_grid)
{
    // Format of a scenario object list file version 6/7 is:
    // 3-byte header: 'FSS'
    // 1-byte version #
    // ----- (above is already determined by now)
    // 8-byte string = grid name to load
    // 30-byte scenario title (ver 6+)
    // 1-byte char = scenario type, default is 0
    // 2-bytes par-value, v.8+
    // 2-bytes time limit for bonus points, v9+
    // 2-bytes (short) = total objects to follow
    // List of n objects, each of 7-bytes of form:
    // 1-byte ORDER
    // 1-byte FAMILY
    // 2-byte short xpos
    // 2-byte short ypos
    // 1-byte TEAM
    // 1-byte facing
    // 1-byte command
    // 1-byte level // 2 bytes in version 7+
    // 12-bytes name
    // ---
    // 10 bytes reserved
    // 1-byte # of lines of text to load
    // List of n lines of text, each of form:
    // 1-byte character width of line
    // m bytes == characters on this line
    short currentx = 0;
    short currenty = 0;
    unsigned char temporder = 0;
    unsigned char tempfamily = 0;
    unsigned char tempteam = 0;
    char tempfacing = 0;
    char tempcommand = 0;
    char templevel = 0;
    short shortlevel = 0;
    short listsize = 0;
    std::array<char, 9> newgrid = {'g', 'r', 'i', 'd'};
    char new_scen_type = 0;
    std::array<char, 80> oneline{};
    char numlines = 0;
    char tempwidth = 0;
    std::array<char, 13> tempname{};
    std::array<char, 31> scentitle{};
    short temp_par = static_cast<short>(world.id);
    short temp_time_limit = 4000;

#define READ_OR_FAIL(ptr, size, n)                                             \
    do                                                                          \
    {                                                                           \
        if (!rw_read_exact_or_log(infile, (ptr), (size), (n)))                 \
        {                                                                       \
            err = LevelFileIoError::ParseFailed;                               \
            return false;                                                       \
        }                                                                       \
    } while (0)

    // Get grid file to load
    READ_OR_FAIL(newgrid.data(), 8, 1);
    newgrid[8] = '\0';
    // Zardus: FIX: make sure they're lowercased
    //buffers: PORT: make sure grid name is lowercase
    lowercase(newgrid.data());
    metadata.grid_file = newgrid.data();
    if (!is_safe_virtual_basename(metadata.grid_file, 32))
    {
        LogError("Rejected unsafe scenario grid file name: {}\n",
                 metadata.grid_file);
        err = LevelFileIoError::ParseFailed;
        return false;
    }

    // Get scenario title, if it exists
    if (version >= 6)
    {
        READ_OR_FAIL(scentitle.data(), 30, 1);
        world.title = std::string(scentitle.data(),
                                  strnlen(scentitle.data(), 30));
    }
    else
    {
        world.title = "New Level";
    }

    // Get the scenario type information. SCEN_TYPE_GENERATED is provenance
    // metadata, not a sim rule bit: strip it into the metadata before the
    // world sees the type (classic files carry 0 there, so their loads are
    // bit-for-bit unchanged).
    if (version >= 5)
    {
        READ_OR_FAIL(&new_scen_type, 1, 1);
        const auto raw_type = static_cast<unsigned char>(new_scen_type);
        const auto generated_bit =
            static_cast<unsigned char>(SCEN_TYPE_GENERATED);
        metadata.generated = (raw_type & generated_bit) != 0;
        world.type = static_cast<char>(raw_type &
                                       static_cast<unsigned char>(~generated_bit));
    }
    else
    {
        world.type = 0;
        metadata.generated = false;
    }
    world.respawn = {};
    world.mode = {};

    if (version >= 8)
        READ_OR_FAIL(&temp_par, 2, 1);
    world.par_value = temp_par;

    if (version >= 9)
        READ_OR_FAIL(&temp_time_limit, 2, 1);
    world.time_bonus_limit = temp_time_limit;

    // Determine number of objects to load ...
    READ_OR_FAIL(&listsize, 2, 1);
    if (listsize < 0 || listsize > kMaxScenarioObjects)
    {
        Log("Invalid scenario object count: {}\n", listsize);
        err = LevelFileIoError::ParseFailed;
        return false;
    }

    // Now read in the objects one at a time
    std::vector<ObjectRecord> objects;
    objects.reserve(static_cast<std::size_t>(listsize));
    for (short i = 0; i < listsize; ++i)
    {
        ObjectRecord& object = objects.emplace_back();
        READ_OR_FAIL(&temporder, 1, 1);
        READ_OR_FAIL(&tempfamily, 1, 1);
        READ_OR_FAIL(&currentx, 2, 1);
        READ_OR_FAIL(&currenty, 2, 1);
        READ_OR_FAIL(&tempteam, 1, 1);
        READ_OR_FAIL(&tempfacing, 1, 1);
        READ_OR_FAIL(&tempcommand, 1, 1);
        object.order = temporder;
        object.family = tempfamily;
        object.x = currentx;
        object.y = currenty;
        object.team = tempteam;
        object.command = tempcommand;

        if (version >= 7)
        {
            READ_OR_FAIL(&shortlevel, 2, 1);
            object.level = shortlevel;
        }
        else if (version >= 3)
        {
            READ_OR_FAIL(&templevel, 1, 1);
            object.level = templevel;
        }

        if (version >= 4)
        {
            READ_OR_FAIL(tempname.data(), 12, 1);
            tempname[12] = '\0';
            object.name = std::string(tempname.data(),
                                      strnlen(tempname.data(), 12));
        }

        const int reserved_width = (version == 2) ? 11 : 10;
        READ_OR_FAIL(object.reserved.data(), static_cast<size_t>(reserved_width), 1);
    }

    metadata.description.clear();
    if (version >= 3)
    {
        // Now get the lines of text to read ..
        READ_OR_FAIL(&numlines, 1, 1);
        for (short i = 0; i < numlines; ++i)
        {
            READ_OR_FAIL(&tempwidth, 1, 1);
            const int original_width = static_cast<unsigned char>(tempwidth);
            int width = original_width;
            if (width >= static_cast<int>(oneline.size()))
                width = static_cast<int>(oneline.size()) - 1;

            if (width > 0)
            {
                READ_OR_FAIL(oneline.data(), static_cast<size_t>(width), 1);
                oneline[static_cast<size_t>(width)] = 0;

                if (original_width > width)
                {
                    std::array<char, 256> discard{};
                    int remaining = original_width - width;
                    while (remaining > 0)
                    {
                        const int chunk = std::min(
                            remaining, static_cast<int>(discard.size()));
                        READ_OR_FAIL(discard.data(), static_cast<size_t>(chunk), 1);
                        remaining -= chunk;
                    }
                }
            }
            else
            {
                oneline[0] = 0;
            }

            metadata.description.emplace_back(oneline.data());
        }
    }

    short loaded_floor_count = 1;
    if (version >= 10)
    {
        unsigned char fc = 1;
        READ_OR_FAIL(&fc, 1, 1);
        // A version-12 file is one level of a mission: its floor count is 1.
        if (version >= 12 && fc != 1)
        {
            Log("A version-12 level must hold one floor, not {}\n",
                static_cast<int>(fc));
            err = LevelFileIoError::ParseFailed;
            return false;
        }
        loaded_floor_count = (fc < 1) ? 1 : static_cast<short>(fc);
        // An old file of several floors becomes a mission of one level per
        // floor, numbered from the reserved band: one with more floors than
        // the band has numbers does not load, nor does one whose own number is
        // of the band (its entry level would share a number with an interior
        // level), nor one read as a level of another world's mission.
        if (loaded_floor_count > kMaxImportedFloors)
        {
            Log("A level file of {} floors cannot be read: at most {}\n",
                static_cast<int>(loaded_floor_count), kMaxImportedFloors);
            err = LevelFileIoError::ParseFailed;
            return false;
        }
        if (loaded_floor_count > 1 && in_import_band(world.id))
        {
            Log("A level file of {} floors cannot be level {}, a number kept for its floors\n",
                static_cast<int>(loaded_floor_count), world.id);
            err = LevelFileIoError::ParseFailed;
            return false;
        }
        // Its entry level is linked to the level above or below it, and a
        // link cannot hold a number above kMaxLinkedLevelNumber.
        if (loaded_floor_count > 1 && world.id > kMaxLinkedLevelNumber)
        {
            Log("A level file of {} floors cannot be level {}: a level joined to other "
                "levels needs a number of at most {}\n",
                static_cast<int>(loaded_floor_count), world.id, kMaxLinkedLevelNumber);
            err = LevelFileIoError::ParseFailed;
            return false;
        }
        if (loaded_floor_count > 1 && world.mission_root() != nullptr)
        {
            Log("A level file of {} floors cannot be a level of another mission\n",
                static_cast<int>(loaded_floor_count));
            err = LevelFileIoError::ParseFailed;
            return false;
        }
    }

    // v11: uint8 decor_present[floor_count] right after the floor_count byte.
    // The rest of the file's tail is read here too, before the grid planes
    // (which come from separate PNGs), so a level whose grid is missing in
    // the editor's lenient load still keeps its stack links.
    std::vector<unsigned char> decor_present;
    if (version >= 11)
    {
        decor_present.assign(static_cast<std::size_t>(loaded_floor_count), 0);
        READ_OR_FAIL(decor_present.data(), 1,
                     static_cast<std::size_t>(loaded_floor_count));
    }

    // v12: the stack links. Older files have none.
    world.below_link = GameWorld::StackLink{};
    world.above_link = GameWorld::StackLink{};
    if (version >= 12)
    {
        std::array<short, 6> links{};
        READ_OR_FAIL(links.data(), sizeof(short), links.size());
        world.below_link = read_stack_link(links[0], links[1], links[2]);
        world.above_link = read_stack_link(links[3], links[4], links[5]);
    }

#undef READ_OR_FAIL

    // Now read the grid file...
    // One floor is the level itself; an old file of several floors is a
    // mission of one level per floor.
    const std::string grid_name(newgrid.data());
    if (loaded_floor_count > 1)
        return import_floors(world, version, objects, loaded_floor_count, decor_present,
                             grid_name, err, require_valid_grid);
    for (const ObjectRecord& object : objects)
    {
        if (!make_object(world, object, version, err))
            return false;
    }
    return read_level_planes(world, version, grid_name, 0,
                             version >= 11 && decor_present[0] != 0, err,
                             require_valid_grid);
}

short load_version_bridge(og::io::OgFile& infile, GameWorld* world,
                          LevelFileMetadata* metadata, short version)
{
    if (world == nullptr || metadata == nullptr)
        return 0;

    world->delete_objects();
    world->delete_grid();

    LevelFileIoError err = LevelFileIoError::None;
    if (!read_level_body(infile, version, *world, *metadata, err, false))
        return 0;

    return 1;
}

} // namespace

namespace og::data {

bool load_level(const std::string& path,
                GameWorld& world,
                LevelFileMetadata& metadata,
                LevelFileIoError* out_error)
{
    set_error(out_error, LevelFileIoError::None);
    if (!is_safe_virtual_basename(path, 64))
    {
        LogError("Rejected unsafe level file name for load: {}\n", path);
        set_error(out_error, LevelFileIoError::OpenReadFailed);
        return false;
    }

    // Zardus: much much better this way
    auto infile = og::io::og_open_read("scen/", path.c_str());
    if (!infile)
    {
        LogError("Cannot open level file for reading: {}\n", path);
        set_error(out_error, LevelFileIoError::OpenReadFailed);
        return false;
    }

    std::array<char, 4> header = {};
    char versionnumber = 0;
    if (!rw_read_exact_or_log(*infile, header.data(), 1, 3))
    {
        set_error(out_error, LevelFileIoError::ParseFailed);
        return false;
    }

    if (std::string(header.data(), 3) != "FSS")
    {
        LogError("File {} is not a valid scenario!\n", path);
        set_error(out_error, LevelFileIoError::InvalidHeader);
        return false;
    }

    if (!rw_read_exact_or_log(*infile, &versionnumber, 1, 1))
    {
        set_error(out_error, LevelFileIoError::ParseFailed);
        return false;
    }

    if (versionnumber < 2 || versionnumber > kScenarioVersion)
    {
        Log("Scenario {} is version-level {}, and cannot be read.\n", world.id,
            static_cast<int>(versionnumber));
        set_error(out_error, LevelFileIoError::UnsupportedVersion);
        return false;
    }

    world.clear();
    metadata.description.clear();

    LevelFileIoError io_err = LevelFileIoError::None;
    if (!read_level_body(*infile, versionnumber, world, metadata, io_err, true))
    {
        set_error(out_error, io_err);
        return false;
    }

    set_error(out_error, LevelFileIoError::None);
    return true;
}

bool load_level(const std::string& path,
                GameWorld& world,
                std::string& grid_file,
                std::list<std::string>& description,
                const std::function<void()>& prepare_for_load,
                LevelFileIoError* out_error)
{
    LevelFileMetadata metadata;
    metadata.grid_file = grid_file;
    metadata.description = description;

    if (prepare_for_load)
        prepare_for_load();

    if (!load_level(path, world, metadata, out_error))
        return false;

    grid_file = std::move(metadata.grid_file);
    description = std::move(metadata.description);
    return true;
}

namespace {

// True when the level's decor plane is valid AND carries at least one nonzero
// byte. Shared by the writer's version cascade / presence flag and by
// save_level's "_d0" plane emission so the two always agree. An allocated
// all-zero plane counts as empty: erasing decor in the editor downgrades the
// format again (parity-friendly byte-identity for decor-free levels).
bool decor_nonempty(const GameWorld& world)
{
    const PixieData& dp = world.decor;
    if (!dp.valid())
        return false;
    const std::size_t cells =
        static_cast<std::size_t>(dp.w) * static_cast<std::size_t>(dp.h);
    for (std::size_t c = 0; c < cells; ++c)
    {
        if (dp.data[c] != 0)
            return true;
    }
    return false;
}

bool write_scenario_payload(og::io::OgFile& outfile,
                            std::string_view path_for_log,
                            GameWorld& world,
                            const LevelFileMetadata& metadata,
                            LevelFileIoError* out_error)
{
    auto write_field = [&](const void* src, std::size_t size,
                           std::size_t count) -> bool {
        if (outfile.write(src, size, count) != count)
        {
            Log("Failed to write scenario file: {}\n", path_for_log);
            set_error(out_error, LevelFileIoError::SerializeFailed);
            return false;
        }
        return true;
    };

    const std::array<char, 3> header = {'F', 'S', 'S'};
    // Levels with all-default data save as v9 (byte-identical to pre-Z); only
    // levels using the per-NPC extras stored in the v10 reserved-block layout
    // (specials-disabled / guard hold-post / delayed spawn / protected) emit
    // v10. This is the key guard against re-encoding the ~180 parity
    // scenarios.
    auto list_has_npc_extras =
        [](const std::list<std::unique_ptr<walker>>& list) {
            for (const auto& uptr : list)
            {
                const walker* ob = uptr.get();
                if (ob != nullptr &&
                    (ob->specials_disabled() || ob->guard_hold_post() ||
                     ob->save_all_protected() || ob->spawn_delay() > 0))
                    return true;
            }
            return false;
        };
    const bool has_npc_extras = list_has_npc_extras(world.oblist) ||
                                list_has_npc_extras(world.fxlist) ||
                                list_has_npc_extras(world.weaplist);
    // Version cascade: v11 only when the level carries decor; otherwise the
    // v10/v9 downgrade above keeps decor-free levels emitting today's exact
    // bytes (protects the parity scenarios and every editor round-trip).
    const bool has_decor = decor_nonempty(world);
    // One more rung on top: v12 for a level with a stack link (a link to the
    // reserved import band is written as none, so it does not count).
    const GameWorld::StackLink below_link = written_stack_link(world.below_link);
    const GameWorld::StackLink above_link = written_stack_link(world.above_link);
    const bool has_link = below_link.present() || above_link.present();
    char temp_version = has_link
        ? static_cast<char>(12)
        : (has_decor
            ? static_cast<char>(11)
            : (has_npc_extras ? static_cast<char>(10) : static_cast<char>(9)));
    std::array<char, 20> temp_grid = {};
    std::array<char, 30> scentitle = {};
    std::array<char, 20> filler = {'M', 'S', 'T', 'R', 'M', 'S', 'T', 'R',
                                   'M', 'S', 'T', 'R', 'M', 'S', 'T', 'R'};

    if (!write_field(header.data(), 3, 1) || !write_field(&temp_version, 1, 1))
        return false;

    // Write name of current grid...
    fill_fixed_field(temp_grid.data(), 8, metadata.grid_file, "grid_file");
    if (!write_field(temp_grid.data(), 8, 1))
        return false;

    // Write the scenario title, if it exists
    fill_fixed_field(scentitle.data(), 30, world.title, "title");
    if (!write_field(scentitle.data(), 30, 1))
        return false;

    // Write the scenario type info, restoring the provenance mark the
    // loader stripped (metadata.generated round-trips through editor
    // saves; the sim-side world.type never carries the bit).
    char temp_scen_type = world.type;
    if (metadata.generated)
    {
        temp_scen_type = static_cast<char>(
            static_cast<unsigned char>(temp_scen_type) |
            static_cast<unsigned char>(SCEN_TYPE_GENERATED));
    }
    if (!write_field(&temp_scen_type, 1, 1))
        return false;

    // Write our par value (version 8+)
    short temp_par = world.par_value;
    if (!write_field(&temp_par, 2, 1))
        return false;

    // Write the time limit (version 9+)
    short temp_time_limit = world.time_bonus_limit;
    if (!write_field(&temp_time_limit, 2, 1))
        return false;

    // Determine size of object list ...
    const size_t total_objects =
        world.oblist.size() + world.fxlist.size() + world.weaplist.size();
    const size_t serialized_objects =
        std::min(total_objects, static_cast<size_t>(kMaxScenarioObjects));
    if (serialized_objects != total_objects)
    {
        Log("Scenario object count {} exceeds {}, truncating on save.\n",
            total_objects, kMaxScenarioObjects);
    }

    short listsize = static_cast<short>(serialized_objects);
    if (!write_field(&listsize, 2, 1))
        return false;

    size_t remaining_objects = serialized_objects;
    auto write_object_list = [&](const std::list<std::unique_ptr<walker>>& list,
                                 const char* null_label) -> bool {
        for (auto& uptr : list)
        {
            if (remaining_objects == 0)
                break;

            walker* ob = uptr.get();
            if (ob == nullptr)
            {
                Log("Unexpected nullptr {} object.\n", null_label);
                set_error(out_error, LevelFileIoError::SerializeFailed);
                return false;
            }

            unsigned char temporder =
                static_cast<unsigned char>(ob->query_order());
            unsigned char tempfamily = ob->family();
            std::int32_t currentx = ob->xpos();
            std::int32_t currenty = ob->ypos();
            char tempteam = static_cast<char>(ob->team_num());
            char tempfacing = ob->curdir();
            char tempcommand = static_cast<char>(ob->act_type());
            short shortlevel = static_cast<short>(ob->stats()->level());
            std::array<char, 12> tempname = {};
            snprintf(tempname.data(), tempname.size(), "%s", ob->stats()->name.c_str());

            // v9: legacy "MSTR" filler (byte-identical). v10 owns the whole
            // block: [0] floor, [1..2] sub-floor z, [3] npc_flags (bit 0 =
            // specials disabled, bit 1 = guard "hold post" policy, bit 2 =
            // SAVE_ALL "protected"), [4..5] uint16 delayed-spawn ticks,
            // [6..9] zero padding reserved for future per-object fields.
            // A level is one floor: the floor byte is always 0. v12 writes
            // the height bytes as 0 too.
            std::array<char, 10> obj_reserved{};
            if (temp_version >= 10)
            {
                if (temp_version < 12)
                {
                    short zval = static_cast<short>(ob->worldz());
                    std::memcpy(&obj_reserved[1], &zval, sizeof(short));
                }
                const unsigned char npc_flags = static_cast<unsigned char>(
                    (ob->specials_disabled() ? 0x01u : 0x00u) |
                    (ob->guard_hold_post() ? 0x02u : 0x00u) |
                    (ob->save_all_protected() ? 0x04u : 0x00u));
                obj_reserved[3] = static_cast<char>(npc_flags);
                const std::uint16_t spawn_delay = ob->spawn_delay();
                std::memcpy(&obj_reserved[4], &spawn_delay,
                            sizeof(spawn_delay));
            }
            else
            {
                std::memcpy(obj_reserved.data(), filler.data(),
                            obj_reserved.size());
            }

            if (!write_field(&temporder, 1, 1) ||
                !write_field(&tempfamily, 1, 1) ||
                !write_field(&currentx, 2, 1) ||
                !write_field(&currenty, 2, 1) ||
                !write_field(&tempteam, 1, 1) ||
                !write_field(&tempfacing, 1, 1) ||
                !write_field(&tempcommand, 1, 1) ||
                !write_field(&shortlevel, 2, 1) ||
                !write_field(tempname.data(), 12, 1) ||
                !write_field(obj_reserved.data(), 10, 1))
            {
                return false;
            }

            --remaining_objects;
        }
        return true;
    };

    if (!write_object_list(world.oblist, "regular") ||
        !write_object_list(world.fxlist, "fx") ||
        !write_object_list(world.weaplist, "weap"))
    {
        return false;
    }

    const std::uint8_t numlines =
        static_cast<std::uint8_t>(metadata.description.size());
    if (!write_field(&numlines, 1, 1))
        return false;
    for (const auto& line : metadata.description)
    {
        const size_t serialized_width = std::min<size_t>(line.size(), 0xffu);
        const std::uint8_t tempwidth =
            static_cast<std::uint8_t>(serialized_width);
        if (!write_field(&tempwidth, 1, 1))
            return false;
        if (serialized_width > 0 &&
            !write_field(line.data(), serialized_width, 1))
        {
            return false;
        }
    }

    // The floor count: a level is one floor.
    if (temp_version >= 10)
    {
        const std::uint8_t floor_count_byte = 1;
        if (!write_field(&floor_count_byte, 1, 1))
            return false;
    }

    // v11: the one floor's decor_present flag right after the floor_count
    // byte. save_level writes the "{grid}_d0.png" plane exactly when it is
    // set (same decor_nonempty predicate).
    if (temp_version >= 11)
    {
        const std::uint8_t present = has_decor ? 1 : 0;
        if (!write_field(&present, 1, 1))
            return false;
    }

    // v12: the two stack links after the v11 tail.
    if (temp_version >= 12)
    {
        const std::array<short, 6> links = {
            below_link.level_id, below_link.dx, below_link.dy,
            above_link.level_id, above_link.dx, above_link.dy};
        if (!write_field(links.data(), sizeof(short), links.size()))
            return false;
    }

    return true;
}

} // namespace

bool save_grid_file(const char* gridname, const PixieData& grid)
{
    if (gridname == nullptr || !is_safe_virtual_basename(gridname, 32))
    {
        Log("Rejected unsafe grid file name for save: {}\n",
            gridname == nullptr ? "" : gridname);
        return false;
    }
    std::string fullpath(gridname);
    fullpath += ".png";
    //buffers: PORT: make sure grid name is lowercase
    lowercase(fullpath);

    const std::string full_with_dir = "temp/pix/" + fullpath;
    if (!write_pixie_png(full_with_dir.c_str(), grid))
    {
        Log("Failed to save map file: {}\n", full_with_dir);
        return false;
    }
    return true;
}

bool save_level_scenario_file(GameWorld& world,
                              const std::string& path,
                              const LevelFileMetadata& metadata,
                              LevelFileIoError* out_error)
{
    set_error(out_error, LevelFileIoError::None);

    auto outfile = og::io::og_open_write(path.c_str());
    if (!outfile)
    {
        Log("Could not open file for writing: {}\n", path);
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }

    if (!write_scenario_payload(*outfile, path, world, metadata, out_error))
        return false;

    set_error(out_error, LevelFileIoError::None);
    return true;
}

bool save_level(GameWorld& world,
                const std::string& path,
                const LevelFileMetadata& metadata,
                LevelFileIoError* out_error)
{
    set_error(out_error, LevelFileIoError::None);
    if (!is_safe_virtual_basename(path, 64))
    {
        Log("Rejected unsafe scenario file name for save: {}\n", path);
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }

    const std::string scenario_path = std::string("temp/scen/") + path;
    if (!save_level_scenario_file(world, scenario_path, metadata, out_error))
        return false;

    // Save map (grid) file
    if (!save_grid_file(metadata.grid_file.c_str(), world.grid))
    {
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }

    // The v11 decor plane uses the derived name "{grid}_d0", written exactly
    // when the payload flagged it as present. A level whose decor was erased
    // downgrades below v11 and simply stops writing the plane; any previously
    // written "_dN" file is inert to v<=10 loaders.
    if (decor_nonempty(world))
    {
        const std::string dname = metadata.grid_file + "_d0";
        if (!save_grid_file(dname.c_str(), world.decor))
        {
            set_error(out_error, LevelFileIoError::OpenWriteFailed);
            return false;
        }
    }

    Log("Scenario saved.\n");
    set_error(out_error, LevelFileIoError::None);
    return true;
}

std::string level_grid_name(int level_id)
{
    // The 8-byte grid field: "scen" and four digits, then "lv" and five.
    if (level_id <= 9999)
        return std::format("scen{:04d}", level_id);
    return std::format("lv{:05d}", level_id);
}

// --- Tower Climb user-dir level pipeline (docs/tower-triple-design.md D7). ---

namespace {

// What the tower's file walk reads of a level file's tail: its floor count
// (an old multi-floor file's extra floors live in "{grid}_fN" planes) and the
// two stack links a version-12 file carries.
struct SkimmedLevel
{
    int floor_count = 1;
    GameWorld::StackLink below;
    GameWorld::StackLink above;
};

// Skim a .fss for its tail without building a world. Follows
// read_level_body's exact stream layout (grid name, versioned header fields,
// object records, description lines, floor_count, the decor flags, the stack
// links) but only seeks; any short read = a torn/truncated file = nullopt,
// and so is a version-12 file whose floor count is not 1 (the loader refuses
// it). Kept next to the writer/loader so the three stay in lockstep.
std::optional<SkimmedLevel> skim_level_tail(const std::filesystem::path& fss_path)
{
    std::ifstream in(fss_path, std::ios::binary);
    if (!in)
        return std::nullopt;

    const auto read_u8 = [&in]() -> std::optional<unsigned char> {
        char byte = 0;
        if (!in.read(&byte, 1))
            return std::nullopt;
        return static_cast<unsigned char>(byte);
    };
    const auto skip = [&in](std::streamoff count) -> bool {
        return static_cast<bool>(in.seekg(count, std::ios::cur)) &&
               in.peek() != std::char_traits<char>::eof();
    };

    std::array<char, 3> header = {};
    if (!in.read(header.data(), 3) || std::string_view(header.data(), 3) != "FSS")
        return std::nullopt;
    const auto version_byte = read_u8();
    if (!version_byte.has_value())
        return std::nullopt;
    const int version = static_cast<int>(*version_byte);
    if (version < 2 || version > kScenarioVersion)
        return std::nullopt;
    SkimmedLevel level;
    if (version < 10)
        return level; // pre-Z formats have no floor_count byte: always one floor

    // Header: grid name 8; title 30 (v6+); type 1 (v5+); par 2 (v8+);
    // time bonus limit 2 (v9+). v10+ implies all of them.
    if (!skip(8 + 30 + 1 + 2 + 2))
        return std::nullopt;

    // Object list: 2-byte count, then fixed-width records. For v7+ each
    // record is order/family (2) + x/y (4) + team/facing/command (3) +
    // level (2) + name (12) + reserved (10) = 33 bytes.
    std::array<char, 2> listsize_bytes = {};
    if (!in.read(listsize_bytes.data(), 2))
        return std::nullopt;
    std::int16_t listsize = 0;
    std::memcpy(&listsize, listsize_bytes.data(), sizeof(listsize));
    if (listsize < 0 || listsize > kMaxScenarioObjects)
        return std::nullopt;
    if (listsize > 0 &&
        !skip(static_cast<std::streamoff>(listsize) * 33))
        return std::nullopt;

    // Description: 1-byte line count, then (1-byte width + width) per line.
    const auto numlines = read_u8();
    if (!numlines.has_value())
        return std::nullopt;
    for (int line = 0; line < static_cast<int>(*numlines); ++line)
    {
        const auto width = read_u8();
        if (!width.has_value())
            return std::nullopt;
        if (*width > 0 && !skip(static_cast<std::streamoff>(*width)))
            return std::nullopt;
    }

    const auto floor_count = read_u8();
    if (!floor_count.has_value())
        return std::nullopt;
    if (version >= 12 && *floor_count != 1)
        return std::nullopt;
    level.floor_count = std::max(1, static_cast<int>(*floor_count));

    // v11: one decor flag per floor.
    if (version >= 11)
    {
        for (int f = 0; f < level.floor_count; ++f)
        {
            if (!read_u8().has_value())
                return std::nullopt;
        }
    }

    // v12: the stack links, below then above, three i16s each.
    if (version >= 12)
    {
        std::array<short, 6> links{};
        if (!in.read(reinterpret_cast<char*>(links.data()),
                     static_cast<std::streamsize>(sizeof(short) * links.size())))
            return std::nullopt;
        level.below = read_stack_link(links[0], links[1], links[2]);
        level.above = read_stack_link(links[3], links[4], links[5]);
    }
    return level;
}

// A required file counts only when it exists AND is non-empty (a zero-byte
// file is the classic torn-persistence shape — e.g. an interrupted IDBFS
// sync on the web build).
bool file_present_nonempty(const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) &&
           std::filesystem::file_size(path, ec) > 0;
}

// A tower floor's files are its mission (docs/multi-level-design.md 3.5): the
// floor's entry level and every level a stack link of a level of the set
// names, each once, in the order found. `complete` holds when every one of
// them has its whole required file set in user_path: a non-empty .fss that
// skims whole, its non-empty grid PNG, and a "{grid}_fN" plane for every
// extra floor an old multi-floor file declares. A torn set (truncated .fss,
// missing or zero-byte member — e.g. interrupted IDBFS persistence) is not
// complete, so the caller regenerates the whole floor from (seed, N) instead
// of the loader refusing it or shipping an impassable void story. Decor
// ("_dN") planes are deliberately NOT required: the writer skips empty
// planes, so absence is ambiguous — the loader treats decor loss as cosmetic
// and drops it with a log.
struct TowerFloorSet
{
    std::vector<int> levels;
    bool complete = true;
};

TowerFloorSet tower_floor_set(int id)
{
    namespace fs = std::filesystem;
    const fs::path user(get_user_path());
    TowerFloorSet set;
    set.levels.push_back(id);
    for (std::size_t at = 0; at < set.levels.size(); ++at)
    {
        const int level = set.levels[at];
        const fs::path fss = user / "scen" / std::format("scen{}.fss", level);
        const std::string grid = level_grid_name(level);
        if (!file_present_nonempty(fss) ||
            !file_present_nonempty(user / "pix" / (grid + ".png")))
            set.complete = false;
        const std::optional<SkimmedLevel> skimmed = skim_level_tail(fss);
        if (!skimmed.has_value())
        {
            set.complete = false;
            continue;
        }
        for (int f = 1; f < skimmed->floor_count; ++f)
        {
            if (!file_present_nonempty(user / "pix" /
                                       std::format("{}_f{}.png", grid, f)))
                set.complete = false;
        }
        for (const GameWorld::StackLink& link : {skimmed->below, skimmed->above})
        {
            if (link.present() &&
                std::find(set.levels.begin(), set.levels.end(),
                          link.level_id) == set.levels.end())
                set.levels.push_back(link.level_id);
        }
    }
    return set;
}

// Removes scen{level}.fss and its grid PNG with every plane derived from it
// ("{grid}_fN" floor grids, "{grid}_dN" decor) from user_path. True when
// anything was removed.
bool remove_level_files(int level)
{
    namespace fs = std::filesystem;
    const std::string user = get_user_path();
    std::error_code ec;
    bool removed_any = false;

    if (fs::remove(fs::path(user) / "scen" / std::format("scen{}.fss", level), ec))
        removed_any = true;

    // A directory scan handles any floor count without baking a cap in here.
    const std::string grid = level_grid_name(level);
    const fs::path pix_dir = fs::path(user) / "pix";
    std::error_code iter_ec;
    for (const auto& entry : fs::directory_iterator(pix_dir, iter_ec))
    {
        const std::string name = entry.path().filename().string();
        const bool base_grid = (name == grid + ".png");
        const bool derived_plane =
            (name.rfind(grid + "_f", 0) == 0 || name.rfind(grid + "_d", 0) == 0) &&
            name.size() > 4 && name.compare(name.size() - 4, 4, ".png") == 0;
        if (!base_grid && !derived_plane)
            continue;
        if (fs::remove(entry.path(), ec))
            removed_any = true;
    }
    return removed_any;
}

} // namespace

bool save_level_to_user_dir(GameWorld& world,
                            int id,
                            const LevelFileMetadata& metadata_in,
                            LevelFileIoError* out_error)
{
    set_error(out_error, LevelFileIoError::None);

    LevelFileMetadata metadata = metadata_in;
    if (metadata.grid_file.empty())
        metadata.grid_file = level_grid_name(id);

    const std::string user = get_user_path();
    if (!create_dir(user + "scen") || !create_dir(user + "pix"))
    {
        Log("save_level_to_user_dir: cannot create user scen/pix dirs\n");
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }

    // Same .fss payload writer as save_level, minus the temp/ staging prefix:
    // the file lands directly where the og_file fallback chain loads it from.
    const std::string fss = user + std::format("scen/scen{}.fss", id);
    if (!save_level_scenario_file(world, fss, metadata, out_error))
        return false;

    // The grid, then the decor plane "{grid}_d0" exactly when the payload
    // flagged it as present — mirrors save_level's emission set
    // byte-for-byte.
    const std::string pix_base = user + "pix/" + metadata.grid_file;
    if (!write_pixie_png((pix_base + ".png").c_str(), world.grid))
    {
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }
    if (decor_nonempty(world) &&
        !write_pixie_png((pix_base + "_d0.png").c_str(), world.decor))
    {
        set_error(out_error, LevelFileIoError::OpenWriteFailed);
        return false;
    }

    // Persist through IDBFS on Emscripten (native no-op) — tower floors must
    // survive a reload the same way save0 does.
    sync_filesystem();

    set_error(out_error, LevelFileIoError::None);
    return true;
}

bool tower_floor_files_exist(int id)
{
    return tower_floor_set(id).complete;
}

bool delete_tower_floor_files(int id)
{
    // The set is read before anything is removed: the entry's links name the
    // levels above it.
    const TowerFloorSet set = tower_floor_set(id);
    bool removed_any = false;
    for (const int level : set.levels)
        removed_any = remove_level_files(level) || removed_any;
    return removed_any;
}

short load_version_2(og::io::OgFile& infile, GameWorld* world,
                     LevelFileMetadata* metadata)
{
    return load_version_bridge(infile, world, metadata, 2);
}

short load_version_3(og::io::OgFile& infile, GameWorld* world,
                     LevelFileMetadata* metadata)
{
    return load_version_bridge(infile, world, metadata, 3);
}

short load_version_4(og::io::OgFile& infile, GameWorld* world,
                     LevelFileMetadata* metadata)
{
    return load_version_bridge(infile, world, metadata, 4);
}

short load_version_5(og::io::OgFile& infile, GameWorld* world,
                     LevelFileMetadata* metadata)
{
    return load_version_bridge(infile, world, metadata, 5);
}

short load_version_6(og::io::OgFile& infile, GameWorld* world,
                     LevelFileMetadata* metadata, short version)
{
    return load_version_bridge(infile, world, metadata, version);
}

short load_scenario_version(og::io::OgFile& infile, GameWorld* world,
                            LevelFileMetadata* metadata, short version)
{
    if (world == nullptr)
        return 0;

    switch (version)
    {
    case 2:
        return load_version_2(infile, world, metadata);
    case 3:
        return load_version_3(infile, world, metadata);
    case 4:
        return load_version_4(infile, world, metadata);
    case 5:
        return load_version_5(infile, world, metadata);
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
        // read_level_body branches on the version it is handed, so the v6
        // bridge covers every later single-pass layout including v10-v12.
        return load_version_6(infile, world, metadata, version);
    default:
        Log("Scenario {} is version-level {}, and cannot be read.\n", world->id,
            version);
        return 0;
    }
}

LevelFileIoError load_scenario_title_with_error(const char* filename,
                                                std::string& out_title)
{
    out_title = "none";
    if (filename == nullptr || filename[0] == '\0')
        return LevelFileIoError::OpenReadFailed;
    if (!is_safe_virtual_basename(filename, 64))
        return LevelFileIoError::OpenReadFailed;

    // Zardus: first get the file from scen/
    std::string tempfile = std::string(filename) + ".fss";
    auto infile = og::io::og_open_read("scen/", tempfile.c_str());
    if (!infile)
        return LevelFileIoError::OpenReadFailed;

    std::array<char, 4> header = {};
    char versionnumber = 0;
    std::array<char, 8> gridname = {};
    std::array<char, 31> buffer = {};

    // Are we a scenario file?
    if (!rw_read_exact_or_log(*infile, header.data(), 1, 3))
        return LevelFileIoError::ParseFailed;
    if (std::string(header.data(), 3) != "FSS")
        return LevelFileIoError::InvalidHeader;
    // Check the version number
    if (!rw_read_exact_or_log(*infile, &versionnumber, 1, 1))
        return LevelFileIoError::ParseFailed;
    if (versionnumber < 6)
        return LevelFileIoError::UnsupportedVersion;
    // Discard the grid name ...
    if (!rw_read_exact_or_log(*infile, gridname.data(), 1, 8))
        return LevelFileIoError::ParseFailed;
    // Return the title, 30 bytes
    if (!rw_read_exact_or_log(*infile, buffer.data(), 1, 30))
        return LevelFileIoError::ParseFailed;
    out_title = std::string(buffer.data());
    return LevelFileIoError::None;
}

std::string load_scenario_title(const char* filename)
{
    std::string out_title;
    if (load_scenario_title_with_error(filename, out_title) !=
        LevelFileIoError::None)
        return "none";
    return out_title;
}

LevelFileIoError load_scenario_type_with_error(const std::string& stem,
                                               unsigned char& out_type)
{
    out_type = 0;
    if (!is_safe_virtual_basename(stem, 64))
        return LevelFileIoError::OpenReadFailed;
    auto infile = og::io::og_open_read("scen/", (stem + ".fss").c_str());
    if (!infile)
        return LevelFileIoError::OpenReadFailed;

    // The header as read_level_body reads it: magic, version, grid name (8),
    // title (30, version 6 and up), type (version 5 and up).
    std::array<char, 3> magic = {};
    char version = 0;
    if (!rw_read_exact_or_log(*infile, magic.data(), 1, magic.size()) ||
        !rw_read_exact_or_log(*infile, &version, 1, 1))
        return LevelFileIoError::ParseFailed;
    if (std::string_view(magic.data(), magic.size()) != "FSS")
        return LevelFileIoError::InvalidHeader;
    if (version < 2 || version > kScenarioVersion)
        return LevelFileIoError::UnsupportedVersion;
    if (version < 5)
        return LevelFileIoError::None;
    std::array<char, 8 + 30> skipped = {};
    const std::size_t skip = (version >= 6) ? skipped.size() : 8;
    unsigned char type = 0;
    if (!rw_read_exact_or_log(*infile, skipped.data(), 1, skip) ||
        !rw_read_exact_or_log(*infile, &type, 1, 1))
        return LevelFileIoError::ParseFailed;
    out_type = type;
    return LevelFileIoError::None;
}

bool level_is_interior(int level_id)
{
    unsigned char type = 0;
    return load_scenario_type_with_error(std::format("scen{}", level_id), type) ==
               LevelFileIoError::None &&
           (type & static_cast<unsigned char>(SCEN_TYPE_INTERIOR)) != 0;
}

// --- Loading a mission (docs/multi-level-design.md 3.3) ---------------------

namespace {

// The level numbers the exit pads of `level` lead to, in object order.
std::vector<int> pad_destinations(const GameWorld& level)
{
    std::vector<int> destinations;
    for (const auto& uptr : level.fxlist)
    {
        const walker* ob = uptr.get();
        if (ob->query_order() == Order::Treasure && ob->family() == FAMILY_EXIT)
            destinations.push_back(ob->stats()->level());
    }
    return destinations;
}

class MissionLoader
{
public:
    MissionLoader(GameWorld& root, MissionLoadReport& report, MissionLoadMode mode)
        : root_(root), report_(report), lenient_(mode == MissionLoadMode::Lenient)
    {
    }

    bool run(int entry_id, LevelFileMetadata& metadata)
    {
        root_.id = entry_id;
        binding_.bind(root_);
        LevelFileIoError io_error = LevelFileIoError::None;
        // Build up the file name (scen#.fss)
        if (!load_level(std::format("scen{}.fss", entry_id), root_, metadata, &io_error))
            return fail(MissionLoadError::LevelFile, entry_id, 0, io_error);
        // An old file of several floors arrives as a mission already built
        // (import_floors): its other levels have no files of their own, and
        // their metadata names each grid by its level's number.
        for (int index = 1; index < og::mission::level_count(root_); ++index)
        {
            LevelFileMetadata imported;
            imported.grid_file = level_grid_name(og::mission::level_at(root_, index)->id);
            imported.generated = metadata.generated;
            report_.member_metadata.push_back(std::move(imported));
        }

        // Breadth first: a level's index is the order it was found in, so the
        // walk over the indexes is the queue.
        for (int index = 0; index < og::mission::level_count(root_); ++index)
        {
            GameWorld& level = *og::mission::level_at(root_, index);
            if (!follow_link(level, MissionLinkKind::Below, level.below_link) ||
                !follow_link(level, MissionLinkKind::Above, level.above_link))
                return false;
            for (const int destination : pad_destinations(level))
            {
                if (!follow_pad(level, destination))
                    return false;
            }
        }

        for (int index = 0; index < og::mission::level_count(root_); ++index)
        {
            GameWorld& level = *og::mission::level_at(root_, index);
            if (!check_link_ends(level, MissionLinkKind::Below, level.below_link,
                                 &GameWorld::above_link) ||
                !check_link_ends(level, MissionLinkKind::Above, level.above_link,
                                 &GameWorld::below_link))
                return false;
        }
        // Every level's file is in and no team stands on a marker yet: a
        // level's first team-0 start marker is where a pad with no pad back
        // into it lands, and every walker's spawn point names its level.
        og::mission::note_arrival_spots(root_);
        og::mission::note_spawn_levels(root_);
        binding_.restore();
        return true;
    }

private:
    bool fail(MissionLoadError error, int level_id, int target_id, LevelFileIoError file_error)
    {
        report_.error = error;
        report_.level_id = level_id;
        report_.target_id = target_id;
        report_.file_error = file_error;
        report_.member_metadata.clear();
        binding_.restore();
        root_.clear();
        return false;
    }

    // A lenient load leaves the link or pad out and says so; a strict one fails.
    bool refuse(const GameWorld& level, MissionLinkKind kind, int target_id,
                MissionLoadError why, LevelFileIoError file_error)
    {
        if (!lenient_)
            return fail(why, level.id, target_id, file_error);
        report_.dropped.push_back(DroppedMissionLink{level.id, kind, target_id, why});
        return true;
    }

    // A stack link pulls in the level it names, which must be an interior
    // level with a file (or a level already in the mission).
    bool follow_link(GameWorld& level, MissionLinkKind kind, GameWorld::StackLink& link)
    {
        if (!link.present() || og::mission::level_by_id(root_, link.level_id) != nullptr)
            return true;
        const int target_id = link.level_id;
        unsigned char type = 0;
        // A number of the import band has no file: none is opened for it.
        const LevelFileIoError peek =
            in_import_band(target_id)
                ? LevelFileIoError::OpenReadFailed
                : load_scenario_type_with_error(std::format("scen{}", target_id), type);
        MissionLoadError why = MissionLoadError::None;
        if (peek != LevelFileIoError::None)
            why = MissionLoadError::MissingLevel;
        else if ((type & static_cast<unsigned char>(SCEN_TYPE_INTERIOR)) == 0)
            why = MissionLoadError::NotInterior;
        else if (og::mission::level_count(root_) >= og::mission::kMaxLevels)
            why = MissionLoadError::TooManyLevels;
        if (why != MissionLoadError::None)
        {
            link = GameWorld::StackLink{};
            return refuse(level, kind, target_id, why, peek);
        }
        return add_level(target_id);
    }

    // A pad pulls in the level it leads to only when that level is interior;
    // any other pad leads out of the mission, as does a pad to a number of
    // the import band that is not in it (no file is opened for one).
    bool follow_pad(const GameWorld& level, int destination)
    {
        if (og::mission::level_by_id(root_, destination) != nullptr ||
            in_import_band(destination) || !level_is_interior(destination))
            return true;
        if (og::mission::level_count(root_) >= og::mission::kMaxLevels)
            return refuse(level, MissionLinkKind::Pad, destination,
                          MissionLoadError::TooManyLevels, LevelFileIoError::None);
        return add_level(destination);
    }

    // The level joins the mission empty and its file is read into it after,
    // so its entities draw their ids from the root's counter; the load
    // clears its type and settings, which the root hands it again.
    bool add_level(int level_id)
    {
        auto fresh = std::make_unique<GameWorld>(0u);
        fresh->id = level_id;
        GameWorld* member = og::mission::make_root(root_).add_level(std::move(fresh));
        assert(member != nullptr && "an empty level below the limit joins its mission");
        LevelFileMetadata metadata;
        LevelFileIoError io_error = LevelFileIoError::None;
        binding_.bind(*member);
        const bool loaded =
            load_level(std::format("scen{}.fss", level_id), *member, metadata, &io_error);
        binding_.bind(root_);
        if (!loaded)
            return fail(MissionLoadError::LevelFile, level_id, 0, io_error);
        og::mission::hand_settings(root_, *member);
        report_.member_metadata.push_back(std::move(metadata));
        return true;
    }

    // The two ends of a stack link name each other with opposite offsets:
    // A.above = (B, dx, dy) exactly when B.below = (A, -dx, -dy). A link to
    // the level itself has no other end.
    bool check_link_ends(GameWorld& level, MissionLinkKind kind, GameWorld::StackLink& link,
                         GameWorld::StackLink GameWorld::*other_end)
    {
        if (!link.present())
            return true;
        // Every link the walk above kept names a level of the mission.
        const GameWorld* other = og::mission::level_by_id(root_, link.level_id);
        assert(other != nullptr && "a kept stack link names a level of the mission");
        const GameWorld::StackLink& back = other->*other_end;
        if (other != &level && back.level_id == level.id && back.dx == -link.dx &&
            back.dy == -link.dy)
            return true;
        const int target_id = link.level_id;
        link = GameWorld::StackLink{};
        return refuse(level, kind, target_id, MissionLoadError::LinkEndsDisagree,
                      LevelFileIoError::None);
    }

    GameWorld& root_;
    MissionLoadReport& report_;
    bool lenient_ = false;
    LevelReadBinding binding_;
};

} // namespace

bool load_mission(int entry_id,
                  GameWorld& root,
                  LevelFileMetadata& metadata,
                  MissionLoadReport* report,
                  MissionLoadMode mode)
{
    MissionLoadReport local_report;
    MissionLoadReport& out = (report != nullptr) ? *report : local_report;
    out = MissionLoadReport{};
    return MissionLoader(root, out, mode).run(entry_id, metadata);
}

} // namespace og::data
