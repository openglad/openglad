/* A generator's stack made into a mission and written — see stack_files.h.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <openglad/resources/mapgen/stack_files.h>

#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/mission.h>
#include <openglad/resources/level_file_io.h>

#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace og::mapgen {

namespace {

// The bytes a level file's title field holds (og::data::save_level cuts a
// longer title there).
constexpr std::size_t kTitleBytes = 30;

} // namespace

int shipped_interior_number(int entry_number, int k) noexcept
{
    return 1000 + 10 * entry_number + k;
}

std::unique_ptr<GameWorld> assemble_draft(StackDraft& draft, int entry_number,
                                          const std::function<int(int)>& interior_number,
                                          const StackHeader& header)
{
    std::vector<std::unique_ptr<GameWorld>> storeys = draft.take_storeys();
    const std::size_t entry =
        static_cast<std::size_t>(og::mission::entry_storey(storeys));
    int k = 0;
    for (std::size_t s = 0; s < storeys.size(); ++s)
    {
        GameWorld& storey = *storeys[s];
        storey.type = header.type;
        storey.par_value = header.par_value;
        storey.time_bonus_limit = header.time_bonus_limit;
        if (s == entry)
        {
            storey.title = header.title;
            continue;
        }
        // The k-th interior level, in storey order with the entry left out,
        // is the one assemble_stack numbers interior_number(k). The number is
        // what tells the interior levels apart: a long entry title gives up
        // its end to it, so that the file's title field holds all of it.
        const std::string suffix = std::format(" (level {})", ++k + 1);
        storey.title = header.title.substr(0, kTitleBytes - suffix.size()) + suffix;
    }
    return og::mission::assemble_stack(std::move(storeys), entry_number,
                                       interior_number);
}

std::unique_ptr<GameWorld> finish_stack(StackDraft& draft, int entry_number,
                                        const StackHeader& header,
                                        std::string* error)
{
    std::unique_ptr<GameWorld> root = assemble_draft(
        draft, entry_number,
        [entry_number](int k) { return shipped_interior_number(entry_number, k); },
        header);

    for (int index = 0; index < og::mission::level_count(*root); ++index)
    {
        GameWorld& level = *og::mission::level_at(*root, index);
        og::data::LevelFileMetadata metadata;
        metadata.grid_file = og::data::level_grid_name(level.id);
        metadata.generated = true;
        if (index == 0)
            metadata.description.assign(header.description.begin(),
                                        header.description.end());
        const std::string file = std::format("scen{}.fss", level.id);
        if (!og::data::save_level(level, file, metadata))
        {
            if (error != nullptr)
                *error = std::format("could not write level {} ({})", level.id, file);
            return nullptr;
        }
    }
    return root;
}

} // namespace og::mapgen
