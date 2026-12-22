/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// A stack of levels made into a mission (og::mission::entry_storey
// and og::mission::assemble_stack, docs/multi-level-design.md 3.4 and 13):
// the entry storey, the numbers, the INTERIOR marks, the links, the order the
// levels join in, the ids, the arrival spots and the script VM a storey built
// alone gives up.

#include "../test_game_world_fixture.h"
#include "unit_pack_store_guard.h"

#include <gtest/gtest.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <cstdint>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using og::mission::assemble_stack;
using og::mission::entry_storey;
using Stack = std::vector<std::unique_ptr<GameWorld>>;

// The interior numbers these tests give: 900 + k.
int interior(int k)
{
    return 900 + k;
}

class MissionStack : public ::testing::Test
{
protected:
    // A level made with the fixture world's entity services.
    std::unique_ptr<GameWorld> storey()
    {
        auto level = std::make_unique<GameWorld>(0u);
        level->entity_factory = tw_.world().entity_factory;
        level->entity_configurator = tw_.world().entity_configurator;
        level->entity_derived_stats = tw_.world().entity_derived_stats;
        return level;
    }

    // A stack of `count` empty storeys.
    Stack stack(int count)
    {
        Stack storeys;
        for (int k = 0; k < count; ++k)
            storeys.push_back(storey());
        return storeys;
    }

    static walker* marker(GameWorld& level, int team, int x = 32, int y = 48)
    {
        walker* ob = level.add_ob(Order::Special, FAMILY_RESERVED_TEAM);
        ob->set_team_num(static_cast<unsigned char>(team));
        ob->setxy(static_cast<short>(x), static_cast<short>(y));
        return ob;
    }

    static walker* pad(GameWorld& level, int destination)
    {
        walker* ob = level.add_fx_ob(Order::Treasure, FAMILY_EXIT);
        ob->stats()->set_level(destination);
        return ob;
    }

    static std::vector<int> ids_in_order(GameWorld& root)
    {
        std::vector<int> ids;
        for (int i = 0; i < og::mission::level_count(root); ++i)
            ids.push_back(og::mission::level_at(root, i)->id);
        return ids;
    }

    TestGameWorld tw_;
};

} // namespace

TEST_F(MissionStack, the_entry_is_the_storey_with_the_most_start_markers_the_lowest_on_a_tie)
{
    Stack none = stack(3);
    marker(*none[1], 1); // another team's marker counts for nothing
    EXPECT_EQ(0, entry_storey(none)) << "no team-0 marker anywhere: the bottom storey";

    Stack most = stack(3);
    marker(*most[0], 0);
    marker(*most[2], 0);
    marker(*most[2], 0);
    marker(*most[1], 1);
    marker(*most[1], 1);
    marker(*most[1], 1);
    EXPECT_EQ(2, entry_storey(most));

    Stack tie = stack(4);
    marker(*tie[1], 0);
    marker(*tie[1], 0);
    marker(*tie[3], 0);
    marker(*tie[3], 0);
    EXPECT_EQ(1, entry_storey(tie)) << "two storeys with two each: the lower one";
}

TEST_F(MissionStack, a_stack_becomes_a_mission_entered_at_its_entry_storey)
{
    Stack storeys = stack(3);
    GameWorld* const bottom = storeys[0].get();
    GameWorld* const middle = storeys[1].get();
    GameWorld* const top = storeys[2].get();
    marker(*middle, 0, 64, 80);
    marker(*top, 0, 96, 112);
    marker(*middle, 0);
    middle->type = static_cast<char>(GameWorld::TYPE_CAN_EXIT_WHENEVER | GameWorld::TYPE_INTERIOR);
    bottom->type = GameWorld::TYPE_TOWER;

    std::unique_ptr<GameWorld> root = assemble_stack(std::move(storeys), 640, interior);
    ASSERT_EQ(middle, root.get()) << "the storey with two markers is the entry";
    ASSERT_NE(nullptr, root->mission());
    EXPECT_EQ(3, og::mission::level_count(*root));

    EXPECT_EQ(640, middle->id);
    EXPECT_EQ(901, bottom->id) << "interior 1: the first other storey, bottom up";
    EXPECT_EQ(902, top->id);
    EXPECT_EQ(0, middle->type & GameWorld::TYPE_INTERIOR) << "the entry is no interior level";
    EXPECT_NE(0, bottom->type & GameWorld::TYPE_INTERIOR);
    EXPECT_NE(0, top->type & GameWorld::TYPE_INTERIOR);
    EXPECT_EQ(GameWorld::TYPE_CAN_EXIT_WHENEVER, bottom->type & GameWorld::TYPE_MISSION_RULES)
        << "an interior level takes the entry's rule bits, not its own";
    EXPECT_EQ(GameWorld::TYPE_CAN_EXIT_WHENEVER, top->type & GameWorld::TYPE_MISSION_RULES);
    EXPECT_EQ(root.get(), bottom->mission_root());
    EXPECT_EQ(root.get(), top->mission_root());

    const auto link = [](const GameWorld::StackLink& l) {
        return std::vector<int>{l.level_id, l.dx, l.dy};
    };
    EXPECT_FALSE(bottom->below_link.present());
    EXPECT_EQ((std::vector<int>{640, 0, 0}), link(bottom->above_link));
    EXPECT_EQ((std::vector<int>{901, 0, 0}), link(middle->below_link));
    EXPECT_EQ((std::vector<int>{902, 0, 0}), link(middle->above_link));
    EXPECT_EQ((std::vector<int>{640, 0, 0}), link(top->below_link));
    EXPECT_FALSE(top->above_link.present());
    EXPECT_EQ(bottom, og::mission::level_below(*middle));
    EXPECT_EQ(top, og::mission::level_above(*middle));

    // The mission notes each level's arrival spot once every level is in:
    // the box of its first team-0 marker; a level with none has none.
    const og::mission::Mission& mission = *root->mission();
    const og::mission::ArrivalSpot* entry_spot = mission.arrival_spot(0);
    ASSERT_NE(nullptr, entry_spot);
    EXPECT_EQ(64, entry_spot->x);
    EXPECT_EQ(80, entry_spot->y);
    EXPECT_EQ(nullptr, mission.arrival_spot(og::mission::index_of(*bottom)));
    const og::mission::ArrivalSpot* top_spot = mission.arrival_spot(og::mission::index_of(*top));
    ASSERT_NE(nullptr, top_spot);
    EXPECT_EQ(96, top_spot->x);
    EXPECT_EQ(112, top_spot->y);
}

TEST_F(MissionStack, the_levels_join_in_the_order_the_mission_loader_finds_them)
{
    // Entry at the bottom of four: its above link finds storey 1, then each
    // level's above link the next one up.
    Stack plain = stack(4);
    std::unique_ptr<GameWorld> root = assemble_stack(std::move(plain), 640, interior);
    EXPECT_EQ((std::vector<int>{640, 901, 902, 903}), ids_in_order(*root));

    // Entry in the middle: below first, then above.
    Stack middle = stack(3);
    marker(*middle[1], 0);
    root = assemble_stack(std::move(middle), 640, interior);
    EXPECT_EQ((std::vector<int>{640, 901, 902}), ids_in_order(*root));

    // A pad of the entry that leads to the top storey brings it in after the
    // entry's links, before the storey its link order would have found next;
    // a pad that leads out of the stack, or back to the entry, brings in
    // nothing.
    Stack padded = stack(4);
    pad(*padded[0], 640);
    pad(*padded[0], 77);
    pad(*padded[0], 903);
    root = assemble_stack(std::move(padded), 640, interior);
    EXPECT_EQ((std::vector<int>{640, 901, 903, 902}), ids_in_order(*root));
}

TEST_F(MissionStack, every_entity_of_an_assembled_mission_has_an_id_of_its_own)
{
    Stack storeys = stack(3);
    std::vector<walker*> walkers;
    for (auto& level : storeys)
    {
        walkers.push_back(level->add_ob(Order::Living, FAMILY_SOLDIER));
        walkers.push_back(level->add_fx_ob(Order::Treasure, FAMILY_EXIT));
        walkers.push_back(level->add_weap_ob(Order::Weapon, FAMILY_KNIFE));
        // A body on the dead list was a living of the level first.
        walker* corpse = level->add_ob(Order::Living, FAMILY_SOLDIER);
        level->retire_corpse(corpse);
        ASSERT_EQ(corpse, level->dead_list.back().get());
        walkers.push_back(corpse);
        // A removed entity leaves its id in the level's log.
        (void)level->remove_ob(level->add_ob(Order::Living, FAMILY_ARCHER));
        ASSERT_FALSE(level->removed_entity_ids().empty());
    }
    marker(*storeys[2], 0);
    walkers.push_back(storeys[2]->oblist.back().get());
    ASSERT_EQ(1u, walkers[0]->entity_id()) << "every storey numbered its own from 1";
    ASSERT_EQ(1u, walkers[4]->entity_id());

    std::unique_ptr<GameWorld> root = assemble_stack(std::move(storeys), 640, interior);
    std::set<std::uint32_t> ids;
    for (walker* w : walkers)
    {
        EXPECT_NE(0u, w->entity_id());
        ids.insert(w->entity_id());
    }
    EXPECT_EQ(walkers.size(), ids.size()) << "no two entities of the mission share an id";

    // An entity's statistics name the entity itself as their controller, by
    // pointer and by its new id.
    for (walker* w : walkers)
    {
        EXPECT_EQ(w, w->stats()->controller());
        EXPECT_EQ(w->entity_id(), w->stats()->controller_id())
            << "family " << static_cast<int>(w->family()) << " in level "
            << w->owning_world()->id;
    }

    for (int i = 0; i < og::mission::level_count(*root); ++i)
    {
        GameWorld& level = *og::mission::level_at(*root, i);
        for (const auto& uptr : level.oblist)
            EXPECT_EQ(uptr.get(), level.find_by_id(uptr->entity_id())) << "level " << level.id;
        for (const auto& uptr : level.fxlist)
            EXPECT_EQ(uptr.get(), level.find_by_id(uptr->entity_id())) << "level " << level.id;
        if (i > 0)
        {
            EXPECT_TRUE(level.removed_entity_ids().empty())
                << "an adopted level's old removed ids name nothing of the mission";
        }
        // The reconciling of pointers and ids every snapshot capture makes
        // keeps every controller: a controller whose id named another entity
        // would be dropped, and its walker would take no more orders.
        for (GameWorld::EntityList* list : {&level.oblist, &level.fxlist, &level.weaplist})
            for (const auto& uptr : *list)
            {
                uptr->sync_ids_from_pointers();
                EXPECT_EQ(uptr.get(), uptr->stats()->controller())
                    << "family " << static_cast<int>(uptr->family()) << " in level " << level.id;
                EXPECT_EQ(uptr->entity_id(), uptr->stats()->controller_id());
            }
    }

    // An entity made afterwards in any level draws a fresh id from the root.
    walker* later = og::mission::level_at(*root, 1)->add_ob(Order::Living, FAMILY_SOLDIER);
    EXPECT_FALSE(ids.contains(later->entity_id()));
}

TEST_F(MissionStack, a_stack_of_one_storey_comes_back_a_lone_level)
{
    Stack one = stack(1);
    GameWorld* const only = one[0].get();
    only->type = static_cast<char>(GameWorld::TYPE_INTERIOR | GameWorld::TYPE_SCRIPTED);
    only->below_link = GameWorld::StackLink{5, 1, 1};
    only->above_link = GameWorld::StackLink{6, 0, 0};
    walker* soldier = only->add_ob(Order::Living, FAMILY_SOLDIER);
    const std::uint32_t id = soldier->entity_id();

    std::unique_ptr<GameWorld> root = assemble_stack(std::move(one), 605, interior);
    ASSERT_EQ(only, root.get());
    EXPECT_EQ(605, root->id);
    EXPECT_EQ(nullptr, root->mission()) << "a lone level has no mission";
    EXPECT_EQ(GameWorld::TYPE_SCRIPTED, root->type) << "no INTERIOR mark; its rules kept";
    EXPECT_FALSE(root->below_link.present());
    EXPECT_FALSE(root->above_link.present());
    EXPECT_EQ(id, soldier->entity_id()) << "a lone level's entities keep their ids";
}

// A storey a generator builds alone runs the level's spawn hook for each
// Living placed in it, in a script VM of its own. A level of a mission runs
// its scripts in the root's VM, so the storey's own VM is dropped as the stack
// becomes a mission rather than kept, unreachable, for as long as the mission
// lasts: taken out of the mission again, the level builds a new VM, which has
// heard only the spawn made after.
// Break: drop `member.scripts_.reset()` from Mission::bind_member (the level
// taken out still has its first VM, whose log holds the first spawn too).
TEST_F(MissionStack, a_storey_built_alone_drops_its_own_script_vm_as_it_joins_the_mission)
{
    og::test::ScopedPackStoreState pack_store_restore;
    og::script::register_pack_script(
        {"test.stack", "stack.lua",
         "local function spawned(ent) og.log('spawn', og.entity_id(ent)) end\n"
         "og.register_level_hooks(77, { on_entity_spawn = spawned })\n"
         "og.register_level_hooks(901, { on_entity_spawn = spawned })\n"});
    GameWorld* const was = current_game->world;
    const auto spawn_in = [was](GameWorld& level) {
        current_game->world = &level;
        walker* spawned = level.add_ob(Order::Living, FAMILY_SOLDIER);
        current_game->world = was;
        return spawned;
    };

    Stack storeys = stack(2);
    marker(*storeys[0], 0);
    GameWorld* const upper = storeys[1].get();
    upper->id = 77;
    walker* placed = spawn_in(*upper);
    ASSERT_NE(nullptr, placed);
    ASSERT_EQ((std::vector<std::string>{std::format("spawn\t{}", placed->entity_id())}),
              upper->scripts().host().log())
        << "the storey built alone heard its Living in a VM of its own";

    std::unique_ptr<GameWorld> root = assemble_stack(std::move(storeys), 640, interior);
    ASSERT_NE(nullptr, root->mission());
    ASSERT_EQ(901, upper->id);
    std::unique_ptr<GameWorld> taken = root->mission()->remove_level(*upper);
    ASSERT_EQ(upper, taken.get());
    walker* spawned = spawn_in(*taken);
    ASSERT_NE(nullptr, spawned);

    EXPECT_EQ((std::vector<std::string>{std::format("spawn\t{}", spawned->entity_id())}),
              taken->scripts().host().log());
}
