/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

// The earned-roads gate (docs/camp-controls-design.md): the frontier
// computation moved here from src/interface/ui/picker_accessible_levels.cpp
// (which now forwards) so the SDL-free terminal clients apply the same rule.

#include <openglad/resources/level_selection.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/game_mode.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/save_data.h>

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace og::data {

namespace {

// A resources-owned entity loader for the scan loads (the shared headless
// loader lives in the platform layer, out of reach from here). Graphics
// re-derive when the mounted sprite sources change, exactly like every
// other long-lived loader.
loader& scan_loader()
{
    static loader instance{EntityFactory{}};
    return instance;
}

// The scan world gets the FACTORY and nothing else. The other two walker
// callbacks a played world installs — entity_configurator (reached only
// through walker::transform_to) and entity_derived_stats (guy attach) —
// need a running sim, a team spawn or a snapshot apply, and a scan does
// none of those: it loads a level, reads the exit treasures and drops the
// world. Installing them anyway would ship two callbacks nothing can call.
void wire_scan_world(GameWorld& world)
{
    scan_loader().reload_graphics_if_stale();
    loader* game_loader = &scan_loader();
    world.entity_factory = [game_loader](Order order, std::int32_t family) {
        return game_loader->create_walker_owned(order, family);
    };
}

std::map<std::pair<std::string, int>, std::vector<int>>& exit_cache()
{
    static std::map<std::pair<std::string, int>, std::vector<int>> cache;
    return cache;
}

std::map<std::pair<std::string, int>, bool>& interior_cache()
{
    static std::map<std::pair<std::string, int>, bool> cache;
    return cache;
}

// Whether a level of the mounted campaign is interior (a header read,
// memoized beside the exit scans and cleared with them).
bool interior_level(int level_id)
{
    auto& cache = interior_cache();
    const auto key = std::make_pair(get_mounted_campaign(), level_id);
    const auto found = cache.find(key);
    if (found != cache.end())
        return found->second;
    return cache.emplace(key, level_is_interior(level_id)).first->second;
}

// Loads the mission level `level_id` of the mounted campaign starts into
// `world` with the scan loader: a full .fss parse of every level of the
// mission (walkers included). The load rides the same two scoped bindings
// LevelRuntimeData::load installs: current_game->world points at the world
// being built (the level scripts' spawn hooks resolve it) and load-time rolls
// come from the throwaway world's own rng, never the session's.
bool scan_mission(int level_id, GameWorld& world, LevelFileMetadata& metadata,
                  MissionLoadReport* report, MissionLoadMode mode)
{
    world.id = static_cast<short>(level_id);
    wire_scan_world(world);

    GameplayContext* const context = current_game;
    GameWorld* const original_world =
        context != nullptr ? context->world : nullptr;
    if (context != nullptr)
        context->world = &world;
    IRandom* scan_rng = &world.rng_;
    const bool own_rng_override = gameplay_rng_override() == nullptr;
    if (own_rng_override)
        set_gameplay_rng_override(&scan_rng);

    const bool loaded = load_mission(level_id, world, metadata, report, mode);

    if (own_rng_override)
        set_gameplay_rng_override(nullptr);
    if (context != nullptr)
        context->world = original_world;
    return loaded;
}

// The exits of the mission a level of the mounted campaign starts
// (mission_exits), lifted here from the getLevelStats exit scan so the
// SDL-free clients reach it. A scan parses every level of the mission, so
// results are memoized per (mounted campaign, level) until
// clear_level_exit_cache(); a mission that will not load answers no exits.
const std::vector<int>& level_exits(int level_id)
{
    auto& cache = exit_cache();
    const auto key = std::make_pair(get_mounted_campaign(), level_id);
    auto found = cache.find(key);
    if (found != cache.end())
        return found->second;

    std::vector<int> exits;
    GameWorld world(0);
    LevelFileMetadata metadata;
    if (scan_mission(level_id, world, metadata, nullptr, MissionLoadMode::Strict))
        exits = mission_exits(world);
    return cache.emplace(key, std::move(exits)).first->second;
}

} // namespace

std::vector<int> mission_exits(GameWorld& world)
{
    std::vector<int> exits;
    for (int index = 0; index < og::mission::level_count(world); ++index)
    {
        for (auto& uptr : og::mission::level_at(world, index)->fxlist)
        {
            walker* ob = uptr.get();
            if (ob->query_order() == Order::Treasure &&
                ob->family() == FAMILY_EXIT &&
                og::mission::level_by_id(world, ob->stats()->level()) == nullptr)
            {
                exits.push_back(ob->stats()->level());
            }
        }
    }
    std::sort(exits.begin(), exits.end());
    exits.erase(std::unique(exits.begin(), exits.end()), exits.end());
    return exits;
}

std::vector<std::pair<int, std::string>> mission_level_files(int level_id)
{
    std::vector<std::pair<int, std::string>> files;
    GameWorld world(0);
    LevelFileMetadata metadata;
    MissionLoadReport report;
    if (!scan_mission(level_id, world, metadata, &report, MissionLoadMode::Lenient))
        return files;
    files.emplace_back(level_id, metadata.grid_file);
    for (int index = 1; index < og::mission::level_count(world); ++index)
    {
        files.emplace_back(og::mission::level_at(world, index)->id,
                           report.member_metadata[static_cast<std::size_t>(index - 1)].grid_file);
    }
    return files;
}

// Get list of accessible levels (cleared levels + their exits)
std::vector<int> accessible_levels(const SaveData& save)
{
    std::set<int> accessible;
    std::set<int> to_process;

    // Start with the campaign's entry level (always accessible; the mounted
    // campaign.yaml names it — level 1 for classics, 300 for the modes
    // campaign, whose PROGRESS list used to show a phantom "1" row) and the
    // current level.
    const int first_level = campaign_first_level(get_mounted_campaign());
    accessible.insert(first_level);
    to_process.insert(first_level);

    // Add current level
    accessible.insert(save.scen_num);

    // Add all cleared levels
    const std::string& campaign = save.current_campaign;
    auto it = save.completed_levels.find(campaign);
    if (it != save.completed_levels.end()) {
        for (int level : it->second) {
            accessible.insert(level);
            to_process.insert(level);
        }
    }

    // For each cleared level, add its exits
    while (!to_process.empty()) {
        int level_id = *to_process.begin();
        to_process.erase(to_process.begin());

        if (save.is_level_completed(level_id)) {
            for (int exit_id : level_exits(level_id)) {
                if (accessible.find(exit_id) == accessible.end()) {
                    accessible.insert(exit_id);
                }
            }
        }
    }

    // Convert to sorted vector. An interior level is never accessible on its
    // own: it is played as part of the mission that reaches it.
    std::vector<int> result(accessible.begin(), accessible.end());
    std::erase_if(result, interior_level);
    std::sort(result.begin(), result.end());
    return result;
}

bool level_selection_gating_active(const SaveData& save)
{
    if (campaign_matchup(save.current_campaign) == "versus")
        return false;
    return og::mode::kind_for_mode_string(
               campaign_mode(save.current_campaign)) !=
           og::mode::ProgressionKind::Tower;
}

bool level_selection_allowed(const SaveData& save, int level)
{
    if (!level_selection_gating_active(save))
        return true;
    const std::vector<int> frontier = accessible_levels(save);
    return std::binary_search(frontier.begin(), frontier.end(), level);
}

void clear_level_exit_cache()
{
    exit_cache().clear();
    interior_cache().clear();
}

} // namespace og::data
