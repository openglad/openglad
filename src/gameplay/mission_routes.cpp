/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <openglad/gameplay/mission_routes.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <cstddef>
#include <cstdlib>

namespace og::mission {

namespace {

// The mission `world` is in, or null for a lone world.
Mission* mission_of(GameWorld& world) noexcept
{
    GameWorld* root = world.mission_root();
    // plumbing: a level of a mission asks its root; a root or a lone world asks itself
    return (root != nullptr) ? root->mission() : world.mission();
}

// The tile under the centre of `w`'s box.
Routes::Tile centre_tile(const walker& w)
{
    return {static_cast<std::int16_t>((w.xpos() + w.sizex() / 2) / GRID_SIZE),
            static_cast<std::int16_t>((w.ypos() + w.sizey() / 2) / GRID_SIZE)};
}

// Do the boxes of `a` and `b` overlap?
bool boxes_overlap(const walker& a, const walker& b)
{
    return a.xpos() < b.xpos() + b.sizex() && b.xpos() < a.xpos() + a.sizex() &&
           a.ypos() < b.ypos() + b.sizey() && b.ypos() < a.ypos() + a.sizey();
}

// The stair tiles of `level`'s own grid, row-major.
void read_stairs(const GameWorld& level, Routes::Level& out)
{
    out.down.clear();
    out.up.clear();
    const PixieData& g = level.grid;
    // plumbing: row-major grid scan for stair tiles; the rule is Routes::refresh's
    for (int y = 0; y < g.h; ++y)
    {
        // plumbing: (the same scan)
        for (int x = 0; x < g.w; ++x)
        {
            const unsigned char tile = g.data[static_cast<std::size_t>(x + y * g.w)];
            const Routes::Tile at{static_cast<std::int16_t>(x), static_cast<std::int16_t>(y)};
            // rule: A down stair tile and an up stair tile are the stair exits of a level (each
            //   counts only while a level lies on its side of the stack, Routes::refresh).
            // tests: MissionRoutes.a_stair_counts_only_with_a_level_on_its_link_and_is_read_again_when_the_terrain_changes
            if (tile == PIX_ZSTAIR_DOWN)
                out.down.push_back(at);
            else if (tile == PIX_ZSTAIR_UP)
                out.up.push_back(at);
        }
    }
    out.terrain = level.reach_maps.terrain_count();
    out.stairs_read = true;
}

// Calls fn(exit, next level) for each exit of `level`, in the exits' order:
// the down stairs (exit 0), the up stairs (exit 1), then each pad (2 + its place).
template <typename Fn>
void each_exit(const Routes::Level& level, Fn&& fn)
{
    // rule: The exits of a level, in their order: its down stairs, its up stairs, then its pads
    //   into the mission in effects-list order.
    // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
    if (level.below >= 0)
        fn(0, level.below);
    if (level.above >= 0)
        fn(1, level.above);
    // plumbing: (the same order: the pads last, in effects-list order)
    for (std::size_t i = 0; i < level.pads.size(); ++i)
        fn(2 + static_cast<int>(i), level.pads[i].level);
}

// May `w` take a way at all (design 7.2)? A bot that wanders and hunts on its
// own: one no seat drives, of the act that sends it after a far foe
// (ACT_RANDOM: not a guard asleep at its post, not a sitter), not held at its
// post and not a stationary family.
bool may_take_way(const walker& w)
{
    return w.is_bot() && w.act_type() == ACT_RANDOM && !w.guard_hold_post() && !w.stationary();
}

// The walker `w` remembers and would follow into another level: its
// remembered leader, or, for a summoned creature, its remembered owner. Null
// when it remembers neither (follow_memory has dropped the dead and the gone
// and taken up the ones in its own level before this is asked).
const walker* followed_elsewhere(GameWorld& level, const walker& w)
{
    // rule: A walker that remembers a leader in another level follows it there; a summoned
    //   creature that remembers an owner in another level follows the owner (the leader first).
    //   Any other walker that remembers an owner does not go after it.
    // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    if (w.remembered_leader_id() != 0)
        return find_by_id(level, w.remembered_leader_id());
    if (w.summoned() && w.remembered_owner_id() != 0)
        return find_by_id(level, w.remembered_owner_id());
    return nullptr;
}

// The level's first team-0 start marker (the lowest id: the first one its
// file placed), dead ones included (the level bootstrap consumes the markers
// it places the players' team on), or null.
const walker* first_start_marker(const GameWorld& level)
{
    const walker* first = nullptr;
    const auto look = [&first](const GameWorld::EntityList& list) {
        // plumbing: every walker of one list
        for (const auto& uptr : list)
        {
            const walker* ob = uptr.get();
            // rule: A level's arrival spot is its first team-0 start marker (the one with the
            //   lowest id, the first the level file placed), consumed (dead) or not.
            // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_else_at_the_centre
            if (ob != nullptr && ob->query_order() == Order::Special &&
                ob->family() == FAMILY_RESERVED_TEAM && ob->team_num() == 0 &&
                (first == nullptr || ob->entity_id() < first->entity_id()))
                first = ob;
        }
    };
    look(level.oblist);
    look(level.dead_list);
    return first;
}

}  // namespace

bool in_other_level(const walker& a, const walker& b) noexcept
{
    GameWorld* const la = a.owning_world();
    GameWorld* const lb = b.owning_world();
    return la != nullptr && lb != nullptr && la != lb && &root_of(*la) == &root_of(*lb);
}

// --- Routes -----------------------------------------------------------------

void Routes::refresh(GameWorld& root)
{
    const int count = level_count(root);
    // rule: The census and the exits of a mission are made on the first question of a tick and
    //   serve the rest of it.
    // tests: MissionRoutes.a_stair_counts_only_with_a_level_on_its_link_and_is_read_again_when_the_terrain_changes
    if (made_ && tick_ == root.tick_count_ && levels_.size() == static_cast<std::size_t>(count))
        return;
    made_ = true;
    tick_ = root.tick_count_;
    levels_.resize(static_cast<std::size_t>(count));
    // plumbing: every level in index order
    for (int index = 0; index < count; ++index)
    {
        GameWorld& level = *level_at(root, index);
        Level& out = levels_[static_cast<std::size_t>(index)];
        // rule: A level's stair tiles are read again only when its terrain changed.
        // tests: MissionRoutes.a_stair_counts_only_with_a_level_on_its_link_and_is_read_again_when_the_terrain_changes
        if (!out.stairs_read || out.terrain != level.reach_maps.terrain_count())
            read_stairs(level, out);
        GameWorld* const below = level_below(level);
        GameWorld* const above = level_above(level);
        // rule: A stair is an exit only while a level of the mission lies on its side of the stack
        //   (the level's link names one), and air is never an exit.
        // tests: MissionRoutes.a_stair_counts_only_with_a_level_on_its_link_and_is_read_again_when_the_terrain_changes
        out.below = (below != nullptr && !out.down.empty()) ? index_of(*below) : -1;
        out.above = (above != nullptr && !out.up.empty()) ? index_of(*above) : -1;

        out.colours.reset();
        // plumbing: the census of the level's object list
        for (const auto& uptr : level.oblist)
        {
            const walker* ob = uptr.get();
            // rule: A level holds a foe of a walker when a live Living or Generator of another
            //   colour than the one the walker fights for stands in it, neither dormant nor hidden:
            //   the hand-out's own test (GameWorld::foe_candidate) without the cloak roll. Asleep or
            //   awake, every level is counted.
            // tests: MissionRoutes.a_walker_with_a_foe_on_its_level_never_gets_a_way
            // tests: MissionRoutes.a_hero_side_bot_heads_for_a_sleeping_level_with_foes
            if (ob != nullptr && !ob->dead() && !ob->dormant() && !ob->hidden() &&
                (ob->query_order() == Order::Living || ob->query_order() == Order::Generator))
                out.colours.set(ob->fights_for_team());
        }

        out.pads.clear();
        // plumbing: the level's effects list, in order
        for (const auto& uptr : level.fxlist)
        {
            const walker* ob = uptr.get();
            // rule: A live exit pad whose destination is a level of the mission is an exit of its
            //   level; a dead pad, and a pad that leads out of the mission, is not.
            // tests: MissionRoutes.a_bot_crosses_a_pad_only_on_its_way
            // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
            if (ob == nullptr || !GameWorld::live_exit_pad(*ob))
                continue;
            GameWorld* const destination = level_by_id(root, ob->stats()->level());
            // rule: (the same rule: a pad out of the mission is no exit)
            // tests: MissionRoutes.a_bot_crosses_a_pad_only_on_its_way
            if (destination != nullptr)
                out.pads.push_back({ob->entity_id(), centre_tile(*ob), index_of(*destination)});
        }
    }
}

const Routes::Level& Routes::level(int index) const
{
    return levels_[static_cast<std::size_t>(index)];
}

bool Routes::holds_foe_of(int index, const walker& w) const
{
    std::bitset<256> others = level(index).colours;
    others.reset(w.fights_for_team());
    return others.any();
}

RouteMap routes_from(GameWorld& root, const Routes& routes, int from, bool awake_only)
{
    const auto count = static_cast<std::size_t>(level_count(root));
    RouteMap map{std::vector<int>(count, -1), std::vector<int>(count, -1)};
    map.distance[static_cast<std::size_t>(from)] = 0;
    std::vector<int> queue;
    const auto reach = [&](int next, int exit, int distance) {
        const auto at = static_cast<std::size_t>(next);
        // rule: Routes are counted in exits crossed, breadth first; a level keeps the first exit of
        //   the walker's level that reached it, the exits taken in their order, so of two shortest
        //   routes the one that starts with the earlier exit wins. A route for a walker that does
        //   not fight for the players' side crosses awake levels only.
        // tests: MissionRoutes.a_foe_ignores_a_sleeping_level_and_a_route_through_one
        // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
        if (map.distance[at] >= 0 || (awake_only && !is_awake(*level_at(root, next))))
            return;
        map.distance[at] = distance;
        map.first_exit[at] = exit;
        queue.push_back(next);
    };
    each_exit(routes.level(from), [&](int exit, int next) { reach(next, exit, 1); });
    // plumbing: breadth-first over the levels reached
    for (std::size_t head = 0; head < queue.size(); ++head)
    {
        const auto at = static_cast<std::size_t>(queue[head]);
        each_exit(routes.level(queue[head]), [&](int, int next) {
            reach(next, map.first_exit[at], map.distance[at] + 1);
        });
    }
    return map;
}

void follow_memory(GameWorld& level, walker& w)
{
    // rule: A walker that remembers a leader takes it up again (set_leader) once they stand in the
    //   same level, and forgets it when it is dead or gone from the mission; the same for a
    //   remembered owner (set_owner). Asked of every walker the hand-out reaches, before it.
    // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
    // tests: MissionRoutes.the_memory_is_dropped_when_the_leader_dies_or_leaves_the_mission
    if (w.remembered_leader_id() != 0)
    {
        walker* const leader = find_by_id(level, w.remembered_leader_id());
        // rule: (the same rule: the dead and the gone are forgotten, the near taken up)
        // tests: MissionRoutes.the_memory_is_dropped_when_the_leader_dies_or_leaves_the_mission
        // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
        if (leader == nullptr || leader->dead())
            w.set_remembered_leader_id(0);
        else if (leader->owning_world() == &level)
            w.set_leader(leader);
    }
    // rule: (the same rule for a remembered owner)
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    if (w.remembered_owner_id() != 0)
    {
        walker* const owner = find_by_id(level, w.remembered_owner_id());
        // rule: (the same rule: the dead and the gone are forgotten, the near taken up)
        // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
        // tests: MissionRoutes.the_memory_is_dropped_when_the_leader_dies_or_leaves_the_mission
        if (owner == nullptr || owner->dead())
            w.set_remembered_owner_id(0);
        else if (owner->owning_world() == &level)
            w.set_owner(owner);
    }
}

void choose_way(GameWorld& level, walker& w)
{
    // rule: Only a mission of several levels gives ways; a lone level takes none of this.
    // tests: MissionRoutes.a_foe_whose_level_is_empty_walks_to_the_stair_toward_the_heroes
    if (level_count(level) < 2)
        return;
    w.drop_way();
    // rule: No way for a walker that would not go after a far foe: a seat's walker, a guard asleep
    //   at its post or held at it, a sitter, a stationary family, anything but a Living (the dead,
    //   the dormant, the hidden and the led never reach the hand-out that asks).
    // tests: MissionRoutes.a_hold_post_guard_and_a_sleeping_guard_take_no_way
    if (!may_take_way(w))
        return;
    GameWorld& root = root_of(level);
    Routes& routes = mission_of(level)->routes();
    routes.refresh(root);
    const int here = index_of(level);
    const walker* const followed = followed_elsewhere(level, w);

    int target = -1;
    RouteMap map;
    // rule: A follower (or a summoned creature) whose leader (owner) is in another level heads
    //   for that level, asleep or awake, by the fewest exits.
    // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    if (followed != nullptr)
    {
        map = routes_from(root, routes, here, false);
        target = index_of(*followed->owning_world());
    }
    else
    {
        // rule: A walker with a foe of its own in its level takes no way (the hand-out's cloak
        //   roll may have hidden it this tick).
        // tests: MissionRoutes.a_walker_with_a_foe_on_its_level_never_gets_a_way
        if (routes.holds_foe_of(here, w))
            return;
        // rule: A walker that fights for the players' side heads for the nearest level holding a
        //   foe of its own, asleep or awake; any other walker for the nearest awake level holding
        //   one, by a route through awake levels only. Nearest is the fewest exits crossed; a tie
        //   goes to the lower mission index.
        // tests: MissionRoutes.a_hero_side_bot_heads_for_a_sleeping_level_with_foes
        // tests: MissionRoutes.a_foe_ignores_a_sleeping_level_and_a_route_through_one
        // tests: MissionRoutes.the_nearest_level_wins_and_a_tie_goes_to_the_lower_index
        const bool players_side = w.is_friendly_to_team(static_cast<unsigned char>(root.my_team)) != 0;
        map = routes_from(root, routes, here, !players_side);
        // plumbing: every level in index order; the rule is above
        for (int index = 0; index < level_count(root); ++index)
        {
            const int distance = map.distance[static_cast<std::size_t>(index)];
            // rule: (the same rule: the nearest reachable level with a foe, the lower index on a tie)
            // tests: MissionRoutes.the_nearest_level_wins_and_a_tie_goes_to_the_lower_index
            if (distance > 0 && routes.holds_foe_of(index, w) &&
                (target < 0 || distance < map.distance[static_cast<std::size_t>(target)]))
                target = index;
        }
    }
    // rule: With no route to the level it wants, a walker takes no way (it wanders as before).
    // tests: MissionRoutes.a_foe_ignores_a_sleeping_level_and_a_route_through_one
    if (target < 0 || map.distance[static_cast<std::size_t>(target)] < 0)
        return;

    const int exit = map.first_exit[static_cast<std::size_t>(target)];
    const Routes::Level& mine = routes.level(here);
    Way way;
    way.level = &level;
    // rule: A pad that starts the route is walked onto at its centre; a walker still latched on
    //   that pad (it came through it, or stood on it off its way) takes no way until it has
    //   stepped off.
    // tests: MissionRoutes.a_bot_crosses_a_pad_only_on_its_way
    // tests: MissionRoutes.a_bot_latched_on_the_pad_its_way_starts_with_steps_off_first
    if (exit >= 2)
    {
        const Routes::PadExit& pad = mine.pads[static_cast<std::size_t>(exit - 2)];
        const walker* const pad_walker = level.find_by_id(pad.id);
        // rule: (the same rule: no way while latched on that pad)
        // tests: MissionRoutes.a_bot_latched_on_the_pad_its_way_starts_with_steps_off_first
        if (w.exit_latched() && boxes_overlap(w, *pad_walker))
            return;
        way.tile_x = pad.tile.x;
        way.tile_y = pad.tile.y;
        way.pad_id = pad.id;
        way.next_level = pad.level;
    }
    else
    {
        // rule: A stair that starts the route is the down stairs for exit 0, the up stairs for exit 1
        //   (each_exit's order); the way leads to the level on that side of the stack.
        // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
        const std::vector<Routes::Tile>& tiles = (exit == 0) ? mine.down : mine.up;
        const int mygx = w.xpos() / GRID_SIZE;
        const int mygy = w.ypos() / GRID_SIZE;
        long best = -1;
        // plumbing: the stair tiles in row-major order; the rule is below
        for (const Routes::Tile& tile : tiles)
        {
            const long d = std::abs(tile.x - mygx) + std::abs(tile.y - mygy);
            // rule: Of the stair tiles that start the route, the walker takes the nearest (Manhattan,
            //   from the tile of its box's top-left corner), the first in row-major order on a tie,
            //   as path_toward_stair does.
            // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
            if (best < 0 || d < best)
            {
                best = d;
                way.tile_x = tile.x;
                way.tile_y = tile.y;
            }
        }
        way.next_level = (exit == 0) ? mine.below : mine.above;
    }
    w.set_way(way);
}

bool door_leads_in(GameWorld& level, const walker& pad)
{
    return level_count(level) > 1 && GameWorld::live_exit_pad(pad) &&
           level_by_id(level, pad.stats()->level()) != nullptr;
}

bool way_leads_through(const walker& w, const walker& pad)
{
    const Way* const way = w.way();
    return way != nullptr && way->pad_id == pad.entity_id();
}

std::pair<std::int16_t, std::int16_t> pad_arrival(GameWorld& source, GameWorld& target,
                                                  const walker& mover)
{
    const auto centred_on = [&mover](const walker& spot) {
        return std::make_pair(
            static_cast<std::int16_t>(spot.xpos() + (spot.sizex() - mover.sizex()) / 2),
            static_cast<std::int16_t>(spot.ypos() + (spot.sizey() - mover.sizey()) / 2));
    };
    // plumbing: the destination's effects list, in order
    for (const auto& uptr : target.fxlist)
    {
        const walker* ob = uptr.get();
        // rule: A walker that comes through a pad lands on the first live pad of the destination
        //   (effects-list order) that leads back to the level it came from; with none, on the
        //   destination's arrival spot; with none, at the destination's centre. The move's landing
        //   search then takes the nearest clear cell within reach.
        // tests: MissionRoutes.a_hero_on_a_pad_into_the_mission_moves_with_no_prompt_and_lands_latched_on_the_return_pad
        // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_else_at_the_centre
        if (ob != nullptr && GameWorld::live_exit_pad(*ob) && ob->stats()->level() == source.id)
            return centred_on(*ob);
    }
    const walker* const marker = first_start_marker(target);
    // rule: (the same rule: the arrival spot, else the centre)
    // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_else_at_the_centre
    if (marker != nullptr)
        return centred_on(*marker);
    return {static_cast<std::int16_t>((target.grid.w / 2) * GRID_SIZE + (GRID_SIZE - mover.sizex()) / 2),
            static_cast<std::int16_t>((target.grid.h / 2) * GRID_SIZE + (GRID_SIZE - mover.sizey()) / 2)};
}

bool pass_door(GameWorld& level, const walker& pad, walker& mover)
{
    // rule: Only a pad that leads to a level of the mission carries a walker there.
    // tests: MissionRoutes.a_pad_out_of_the_mission_carries_nobody
    if (!door_leads_in(level, pad))
        return false;
    GameWorld& target = *level_by_id(level, pad.stats()->level());
    const auto [x, y] = pad_arrival(level, target, mover);
    return request_transfer(mover, target, x, y, TransferKind::Pad);
}

void latch_arrival(GameWorld& level, walker& w)
{
    // plumbing: the arrival level's effects list, in order
    for (const auto& uptr : level.fxlist)
    {
        const walker* ob = uptr.get();
        // rule: A walker that came through a pad is latched to the live pad it lands on (the first
        //   whose box its box overlaps), as a first contact latches it: standing on it, or moving
        //   on it, does not send it back; stepping off and on again does.
        // tests: MissionRoutes.a_hero_on_a_pad_into_the_mission_moves_with_no_prompt_and_lands_latched_on_the_return_pad
        if (ob != nullptr && GameWorld::live_exit_pad(*ob) && boxes_overlap(w, *ob))
        {
            w.latch_exit_contact(ob);
            return;
        }
    }
}

void release_followers(GameWorld& level, const walker& leader)
{
    // plumbing: every level of the mission, in index order
    for (int index = 0; index < level_count(level); ++index)
    {
        // plumbing: (the same walk, over the level's object list)
        for (const auto& uptr : level_at(level, index)->oblist)
        {
            walker* const w = uptr.get();
            // rule: Releasing men (Summon Defense pressed again) ends the follow of the walkers
            //   that remember the hero as their leader, in every level of the mission: they forget
            //   it and return to normal operation.
            // tests: MissionRoutes.releasing_men_forgets_the_followers_in_other_levels
            if (w != nullptr && w->remembered_leader_id() == leader.entity_id())
            {
                w->set_remembered_leader_id(0);
                w->set_action(0);
            }
        }
    }
}

}  // namespace og::mission
