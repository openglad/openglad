/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

// The earned-roads level-selection gate (docs/camp-controls-design.md).
// One frontier computation and one predicate, shared by every surface that
// can write the campaign cursor — the SDL browsers, the Lua camp/book level
// rows, and the raw terminal prompts. Lives in og::data so the SDL-free
// terminals reach the same rule the SDL client applies.

#include <string>
#include <utility>
#include <vector>

class GameWorld;
class SaveData;

namespace og::data {

// The exits of a loaded mission (`world` is its entry level): the
// destinations of every exit pad, in any level of it, that lead out of it (a
// pad to a level of the mission is a door inside it), sorted and
// deduplicated. The accessible-level scan and the level editor's campaign
// check read a mission's exits here.
std::vector<int> mission_exits(GameWorld& world);

// The number and grid name of every level of the mission level `level_id`
// of the mounted campaign starts, the entry first, then in mission order,
// read with the lenient loader (a broken link leaves its target out); empty
// when the entry level does not load. Deleting a level from the editor's
// level list deletes the interior levels found here with it.
std::vector<std::pair<int, std::string>> mission_level_files(int level_id);

// The ACCESSIBLE set for the mounted campaign, sorted ascending:
// {campaign.yaml first_level} ∪ {save.scen_num} ∪
// completed_levels[campaign] ∪ exits(completed), less every interior level.
// The exits of a level are the pads, in any level of the mission it starts,
// that lead out of that mission. Exemptions do not apply here — this is the
// raw frontier (the PROGRESS report shows it verbatim).
std::vector<int> accessible_levels(const SaveData& save);

// False when the save's campaign is exempt from progression gating:
// `matchup: versus` (an arena picker's whole point is free field selection)
// or `mode: tower` (its own IProgression; never writes completed_levels).
bool level_selection_gating_active(const SaveData& save);

// The gate: true when a player-facing surface may set the cursor to
// `level` — always for an exempt campaign, otherwise iff `level` is in the
// ACCESSIBLE set. Refusals speak kCampaignLevelClosedMessage and return
// before any autosave tail.
bool level_selection_allowed(const SaveData& save, int level);

// Drop the memoized per-level exit scans and interior marks (keyed on the
// mounted campaign).
// clear_campaign_metadata_cache() calls this so an editor save or package
// rewrite re-derives the road graph.
void clear_level_exit_cache();

} // namespace og::data
