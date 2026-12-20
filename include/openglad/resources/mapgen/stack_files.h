/* A generator's stack made into a mission and written (og::mapgen).
 *
 * The finish of a level built with og::mapgen::StackDraft (gameplay/mapgen/
 * builders.h): the draft's storeys become the levels of one mission
 * (og::mission::assemble_stack) numbered the way the shipped campaigns number
 * them (docs/multi-level-design.md 3.5), and every level is written the way
 * the level editor saves one.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class GameWorld;

namespace og::mapgen {

class StackDraft;

// The number of the k-th interior level (k = 1, 2, ...) of a shipped mission
// whose entry level is `entry_number`.
[[nodiscard]] int shipped_interior_number(int entry_number, int k) noexcept;

// What a generator says of the mission its draft becomes.
struct StackHeader
{
    // The entry level's title; the k-th interior level's is "<title> (level
    // k+1)", the title cut short when the whole would not fit the 30 bytes
    // of a level file's title field.
    std::string title;
    // The entry level's briefing; an interior level has none.
    std::vector<std::string> description;
    // The entry level's type: its mission rule bits reach every level.
    char type = 0;
    short par_value = 1;
    short time_bonus_limit = 4000;
};

// Makes the draft's storeys a mission (og::mission::assemble_stack: the entry
// takes `entry_number`, the k-th other storey interior_number(k)) and gives
// its levels what the header says: every level the type, the par and the time
// limit, the entry level the title, the k-th interior level its own title
// (StackHeader::title). Writes nothing. A draft of one storey comes back the
// lone level it is. The draft is left with no storeys.
[[nodiscard]] std::unique_ptr<GameWorld> assemble_draft(
    StackDraft& draft, int entry_number,
    const std::function<int(int)>& interior_number, const StackHeader& header);

// Makes the draft's storeys a mission numbered the shipped way
// (assemble_draft, the k-th interior level
// shipped_interior_number(entry_number, k)) and writes every level, entry
// first, the way the level editor saves one (og::data::save_level:
// temp/scen/scen<N>.fss, temp/pix/<grid>.png and the decor plane beside it),
// marked generated, its grid named by og::data::level_grid_name. A draft of
// one storey is written as the lone level it is. Returns the mission's root,
// or null when a level could not be written (`error`, when given, says
// which). The draft is left with no storeys.
[[nodiscard]] std::unique_ptr<GameWorld> finish_stack(StackDraft& draft,
                                                      int entry_number,
                                                      const StackHeader& header,
                                                      std::string* error = nullptr);

} // namespace og::mapgen
