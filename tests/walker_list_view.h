// walker_list_view.h — the walkers of a hand-built object list, in order.
//
// The roster folds (SaveData::update_guys, SaveData::merge_owned_guys_from)
// take the walkers themselves: in play the heroes of every level of a
// mission (og::mission::heroes). A test that builds a bare list of walkers
// hands them over through walkers_of.
#pragma once

#include <openglad/gameplay/walker.h>

#include <list>
#include <memory>
#include <vector>

inline std::vector<walker*> walkers_of(const std::list<std::unique_ptr<walker>>& list)
{
    std::vector<walker*> walkers;
    walkers.reserve(list.size());
    for (const auto& entry : list)
        walkers.push_back(entry.get());
    return walkers;
}
