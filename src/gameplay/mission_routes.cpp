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
#include <openglad/gameplay/sim_control_policy.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <utility>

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

// The level's first team-0 start marker in object-list order (the first one
// its file placed), or nothing.
std::optional<ArrivalSpot> first_start_marker(const GameWorld& level)
{
    // plumbing: the level's object list, in order
    for (const auto& uptr : level.oblist)
    {
        const walker* ob = uptr.get();
        // rule: A level's arrival spot is the box of the first team-0 start marker in its object
        //   list when the mission is loaded (note_arrival_spots); a level with none has none.
        // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_noted_at_load_else_at_the_centre
        if (ob != nullptr && ob->query_order() == Order::Special &&
            ob->family() == FAMILY_RESERVED_TEAM && ob->team_num() == 0)
            return ArrivalSpot{ob->xpos(), ob->ypos(), ob->sizex(), ob->sizey()};
    }
    return std::nullopt;
}

// Where a walker of `mover`'s size stands centred on the box (x, y, w, h).
std::pair<std::int16_t, std::int16_t> centred_on(const walker& mover, int x, int y, int w, int h)
{
    return std::make_pair(static_cast<std::int16_t>(x + (w - mover.sizex()) / 2),
                          static_cast<std::int16_t>(y + (h - mover.sizey()) / 2));
}

}  // namespace

bool in_other_level(const walker& a, const walker& b) noexcept
{
    GameWorld* const la = a.owning_world();
    GameWorld* const lb = b.owning_world();
    return la != nullptr && lb != nullptr && la != lb && &root_of(*la) == &root_of(*lb);
}

std::bitset<256> players_colours(GameWorld& world)
{
    std::bitset<256> colours;
    colours.set(static_cast<unsigned char>(root_of(world).my_team));
    // rule: The players' side is every side a player plays: the player's team (my_team) and the
    //   colour every live walker a seat drives wears, in any level of the mission. A dead body
    //   that still wears a seat's tag plays no side. A body under a charm (a thief's or an
    //   archmage's: its own team recorded and its charm still running) names no colour either:
    //   neither the one the charm lent it nor the one it goes back to, so a charm on a seat's
    //   hero does not make the charmer's side the players', nor does a seat that took a foe its
    //   own side charmed make that foe's side theirs.
    // tests: Mission.a_seat_of_another_colour_wakes_the_level_its_hero_takes_a_stair_into
    // tests: MissionRoutes.a_bot_of_a_seats_colour_heads_for_a_sleeping_level_and_wakes_it
    // tests: MissionRoutes.a_charm_on_a_seated_hero_does_not_make_the_charmers_side_the_players
    // tests: MissionRoutes.a_seat_on_a_foe_its_side_charmed_does_not_make_the_foes_side_the_players
    for_each_object(world, [&colours](walker& w) {
        if (w.user() != -1 && !w.dead() && !og::sim::charmed_onto_team(w))
            colours.set(w.team_num());
    });
    return colours;
}

bool on_players_side(const walker& w, const std::bitset<256>& colours)
{
    return !w.dead() && colours.test(w.fights_for_team());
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
    players_ = players_colours(root);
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
            // rule: A level holds a foe of a walker when a walker of another colour than the one
            //   the walker fights for stands in it that the hand-out's own test counts as a body to
            //   fight (GameWorld::foe_body: a live Living or Generator, neither dormant nor hidden),
            //   with no cloak roll. Asleep or awake, every level is counted.
            // tests: MissionRoutes.a_walker_with_a_foe_on_its_level_never_gets_a_way
            // tests: MissionRoutes.a_hero_side_bot_heads_for_a_sleeping_level_with_foes
            // tests: MissionRoutes.the_census_counts_a_lone_generator_and_no_dormant_or_hidden_walker
            if (ob != nullptr && GameWorld::foe_body(*ob))
                out.colours.set(ob->fights_for_team());
        }

        out.pads.clear();
        // plumbing: the level's effects list, in order
        for (const auto& uptr : level.fxlist)
        {
            const walker* ob = uptr.get();
            // rule: An exit pad that leads to another level of the mission (door_leads_in) is an
            //   exit of its level; a dead pad, a pad that leads out of the mission and a pad that
            //   leads to its own level are not.
            // tests: MissionRoutes.a_bot_crosses_a_pad_only_on_its_way
            // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
            // tests: MissionRoutes.a_pad_out_of_the_mission_or_into_its_own_level_carries_nobody
            if (ob != nullptr && door_leads_in(level, *ob))
                out.pads.push_back({ob->entity_id(), centre_tile(*ob),
                                    index_of(*level_by_id(root, ob->stats()->level()))});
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

namespace {

// `w` takes up the leader it remembered, now in its level (follow_memory).
void take_up_leader(walker& w, walker& leader)
{
    statistics* const stats = w.stats();
    // rule: A follower that rejoins its leader follows again (design 7.3): a walker Yell could
    //   recruit (a living, not seated, not on Summon Defense's follow) whose order queue is empty
    //   when it takes its leader up, or that was on a FOLLOW order when the leader left, gets
    //   the order Yell gives (FOLLOW, 100 rounds), so it walks to him, lets go by the usual rules
    //   and answers the next Yell. Any other walker only takes the leader up (a grunt on a march,
    //   a helper called by a yell for help).
    // tests: MissionBelongings.a_follower_that_rejoins_its_leader_in_a_level_with_no_foe_follows_and_answers_the_next_yell
    // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
    const bool follows = w.query_order() == Order::Living && w.act_type() != ACT_CONTROL &&
                         w.action() != ACTION_FOLLOW && stats != nullptr &&
                         (stats->commands.empty() || w.remembered_follow());
    w.set_leader(&leader);
    // rule: (the same rule: only such a walker is given the order)
    // tests: MissionBelongings.a_follower_that_rejoins_its_leader_in_a_level_with_no_foe_follows_and_answers_the_next_yell
    if (follows)
        stats->force_command(COMMAND_FOLLOW, 100, 0, 0);
}

// The owner half of follow_memory: `w`, which remembers an owner, takes him up
// when he stands in `level`, and forgets him when he is dead or gone.
void take_up_owner(GameWorld& level, walker& w)
{
    walker* const owner = find_by_id(level, w.remembered_owner_id());
    // rule: A walker that remembers an owner takes it up again (set_owner) once they stand in the
    //   same level, and forgets it when it is dead or gone from the mission (follow_memory's rule
    //   for an owner; also asked at once of the things an owner left standing in a level he
    //   arrives in, Mission::move).
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    // tests: MissionRoutes.the_memory_is_dropped_when_the_leader_dies_or_leaves_the_mission
    // tests: MissionBelongings.a_skeleton_that_leaves_and_returns_can_shatter_its_walls_and_they_count_toward_its_cap
    // tests: MissionExits.a_marker_left_in_another_level_stays_there_and_a_fresh_one_is_laid
    if (owner == nullptr || owner->dead())
        w.set_remembered_owner_id(0);
    else if (owner->owning_world() == &level)
        w.set_owner(owner);
}

}  // namespace

void follow_memory(GameWorld& level, walker& w)
{
    // rule: A walker that remembers a leader takes it up again (set_leader) once they stand in the
    //   same level, and forgets it when it is dead or gone from the mission; the same for a
    //   remembered owner (set_owner). Asked in the move that brings the two into one level, and of
    //   every walker the hand-out reaches, before it.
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
            take_up_leader(w, *leader);
    }
    // rule: (the same rule for a remembered owner)
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    // tests: MissionExits.a_marker_left_in_another_level_stays_there_and_a_fresh_one_is_laid
    if (w.remembered_owner_id() != 0)
        take_up_owner(level, w);
}

void choose_way(GameWorld& level, walker& w, std::uint32_t memory)
{
    // rule: Only a mission of several levels gives ways; a lone level takes none of this.
    // tests: MissionRoutes.a_lone_level_gives_no_way_and_its_pads_keep_their_prompt
    // tests: MissionRoutes.a_bot_walking_to_a_point_on_a_lone_level_walks_as_before
    if (level_count(level) < 2)
        return;
    // rule: A walker given again the way it walks (the same tile of the same level) keeps the
    //   closest-ever memory of its walk, which the hand-out's foe search reset to 10000: with it the
    //   walk to the exit follows a wall round where it has no planned route (a crowded level, or
    //   within 100 px of the tile). A new way, another tile or another level starts afresh.
    // tests: MissionRoutes.a_bot_on_its_way_gets_round_a_wall_on_a_crowded_level
    // tests: MissionRoutes.a_bot_on_its_way_gets_round_a_wall_starting_near_its_stair
    const Way before = (w.way() != nullptr) ? *w.way() : Way{};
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
    //   for that level, asleep or awake, by the fewest exits. When no route reaches that level it
    //   keeps the memory and takes the way any walker of its side would take (below).
    // tests: MissionRoutes.a_follower_left_behind_walks_after_its_leader_and_takes_it_up_again
    // tests: MissionRoutes.a_summoned_creature_follows_its_owner_into_another_level
    // tests: MissionRoutes.a_follower_whose_leader_no_route_reaches_keeps_it_and_goes_after_foes
    if (followed != nullptr)
    {
        map = routes_from(root, routes, here, false);
        const int wanted = index_of(*followed->owning_world());
        // rule: (the same rule: only a level a route reaches is headed for)
        // tests: MissionRoutes.a_follower_whose_leader_no_route_reaches_keeps_it_and_goes_after_foes
        if (map.distance[static_cast<std::size_t>(wanted)] > 0)
            target = wanted;
    }
    // rule: A walker with no level to follow anyone into looks for foes: one with a foe of its own
    //   in its level takes no way (the hand-out's cloak roll may have hidden it this tick).
    // tests: MissionRoutes.a_walker_with_a_foe_on_its_level_never_gets_a_way
    // tests: MissionRoutes.a_follower_whose_leader_no_route_reaches_keeps_it_and_goes_after_foes
    if (target < 0)
    {
        // rule: (the same rule: a foe in its own level keeps it here)
        // tests: MissionRoutes.a_walker_with_a_foe_on_its_level_never_gets_a_way
        if (routes.holds_foe_of(here, w))
            return;
        // rule: A walker of the players' side (on_players_side: the player's team, or the colour of
        //   a seat's walker, bots included) heads for the nearest level holding a foe of its own,
        //   asleep or awake; any other walker for the nearest awake level holding one, by a route
        //   through awake levels only. Nearest is the fewest exits crossed; a tie goes to the lower
        //   mission index.
        // tests: MissionRoutes.a_hero_side_bot_heads_for_a_sleeping_level_with_foes
        // tests: MissionRoutes.a_foe_ignores_a_sleeping_level_and_a_route_through_one
        // tests: MissionRoutes.the_nearest_level_wins_and_a_tie_goes_to_the_lower_index
        // tests: MissionRoutes.a_bot_of_a_seats_colour_heads_for_a_sleeping_level_and_wakes_it
        map = routes_from(root, routes, here, !on_players_side(w, routes.players()));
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
    // rule: With no level to go to, a walker takes no way (it wanders as before).
    // tests: MissionRoutes.a_foe_ignores_a_sleeping_level_and_a_route_through_one
    // tests: MissionRoutes.a_follower_whose_leader_no_route_reaches_keeps_it_and_goes_after_foes
    if (target < 0)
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
            //   from the tile of its box's top-left corner), the first in row-major order on a tie.
            // tests: MissionRoutes.an_exit_tie_goes_below_then_above_then_to_the_first_pad
            if (best < 0 || d < best)
            {
                best = d;
                way.tile_x = tile.x;
                way.tile_y = tile.y;
            }
        }
        // rule: A walker whose stair latch still holds the stair tile its way would start from (it
        //   arrived on that stair and has not yet stepped off it) takes no way until the latch lets
        //   go, as on a pad: it would stand on the tile for good, the stair never taking it back.
        // tests: MissionRoutes.a_walker_latched_on_the_stair_its_way_starts_from_takes_no_way_until_the_latch_lets_go
        if (w.stair_latched_on(way.tile_x, way.tile_y))
            return;
        way.next_level = (exit == 0) ? mine.below : mine.above;
    }
    w.set_way(way);
    // rule: (the same rule: the same way again keeps the walk's memory)
    // tests: MissionRoutes.a_bot_on_its_way_gets_round_a_wall_on_a_crowded_level
    // tests: MissionRoutes.a_bot_on_its_way_gets_round_a_wall_starting_near_its_stair
    if (way.level == before.level && way.tile_x == before.tile_x && way.tile_y == before.tile_y)
        w.stats()->set_last_distance(memory);
}

walker* nearest_player(GameWorld& level, walker& w)
{
    walker* const here = level.find_nearest_player(&w);
    // rule: The leader of a walker on Follow (Summon Defense) is the nearest seat's walker of its own
    //   level; in a mission of several levels with none there, the live seat's walker of the
    //   nearest level a route reaches (fewest exits, asleep or awake; the lower index on a tie),
    //   which set_leader remembers so that the follower goes after it.
    // tests: MissionRoutes.summoned_defenders_go_after_their_hero_through_a_pad
    // tests: MissionRoutes.a_defender_takes_the_hero_of_the_nearest_level_a_route_reaches
    if (here != nullptr || level_count(level) < 2)
        return here;
    GameWorld& root = root_of(level);
    Routes& routes = mission_of(level)->routes();
    routes.refresh(root);
    const RouteMap map = routes_from(root, routes, index_of(level), false);
    walker* best = nullptr;
    int best_distance = 0;
    // plumbing: every level in index order; the rule is above
    for (int index = 0; index < level_count(root); ++index)
    {
        const int distance = map.distance[static_cast<std::size_t>(index)];
        // rule: (the same rule: only a level a route reaches, and only one nearer than the level
        //   found so far, the lower index on a tie)
        // tests: MissionRoutes.a_defender_takes_the_hero_of_the_nearest_level_a_route_reaches
        if (distance <= 0 || (best != nullptr && distance >= best_distance))
            continue;
        walker* const player = level_at(root, index)->find_nearest_player(&w);
        // rule: (the same rule: the level's nearest seat's walker, when it lives)
        // tests: MissionRoutes.a_defender_takes_the_hero_of_the_nearest_level_a_route_reaches
        if (player != nullptr && !player->dead())
        {
            best = player;
            best_distance = distance;
        }
    }
    return best;
}

bool door_leads_in(GameWorld& level, const walker& pad)
{
    // rule: An exit pad is a door into the mission when it is live and its destination is another
    //   level of a mission of several levels; a pad that names its own level, or a level outside
    //   the mission, keeps the rules of an exit out.
    // tests: MissionRoutes.a_pad_out_of_the_mission_or_into_its_own_level_carries_nobody
    // tests: MissionRoutes.a_lone_level_gives_no_way_and_its_pads_keep_their_prompt
    if (level_count(level) < 2 || !Mission::live_exit_pad(pad))
        return false;
    const GameWorld* const destination = level_by_id(level, pad.stats()->level());
    return destination != nullptr && destination != &level;
}

bool way_leads_through(const walker& w, const walker& pad)
{
    const Way* const way = w.way();
    return way != nullptr && way->pad_id == pad.entity_id();
}

void note_arrival_spots(GameWorld& root)
{
    Mission* const mission = root.mission();
    // plumbing: a lone world has no mission to note spots for
    if (mission == nullptr)
        return;
    std::vector<std::optional<ArrivalSpot>> spots;
    // plumbing: every level in index order
    for (int index = 0; index < mission->level_count(); ++index)
        spots.push_back(first_start_marker(*mission->level_at(index)));
    mission->set_arrival_spots(std::move(spots));
}

std::pair<std::int16_t, std::int16_t> pad_arrival(GameWorld& source, GameWorld& target,
                                                  const walker& mover)
{
    // plumbing: the destination's effects list, in order
    for (const auto& uptr : target.fxlist)
    {
        const walker* ob = uptr.get();
        // rule: A walker that comes through a pad lands on the first live pad of the destination
        //   (effects-list order) that leads back to the level it came from; with none, on the
        //   destination's arrival spot noted when the mission was loaded (the markers it was read
        //   from may be gone since); with none, at the destination's centre. The move's landing
        //   search then takes the nearest clear cell within reach.
        // tests: MissionRoutes.a_hero_on_a_pad_into_the_mission_moves_with_no_prompt_and_lands_latched_on_the_return_pad
        // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_noted_at_load_else_at_the_centre
        if (ob != nullptr && Mission::live_exit_pad(*ob) && ob->stats()->level() == source.id)
            return centred_on(mover, ob->xpos(), ob->ypos(), ob->sizex(), ob->sizey());
    }
    const ArrivalSpot* const spot = mission_of(target)->arrival_spot(index_of(target));
    // rule: (the same rule: the arrival spot, else the centre)
    // tests: MissionRoutes.a_pad_with_no_pad_back_lands_on_the_arrival_spot_noted_at_load_else_at_the_centre
    if (spot != nullptr)
        return centred_on(mover, spot->x, spot->y, spot->w, spot->h);
    return centred_on(mover, (target.grid.w / 2) * GRID_SIZE, (target.grid.h / 2) * GRID_SIZE,
                      GRID_SIZE, GRID_SIZE);
}

bool pass_door(GameWorld& level, const walker& pad, walker& mover)
{
    // rule: Only a pad that leads to another level of the mission carries a walker there.
    // tests: MissionRoutes.a_pad_out_of_the_mission_or_into_its_own_level_carries_nobody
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
        if (ob != nullptr && Mission::live_exit_pad(*ob) && boxes_overlap(w, *ob))
        {
            w.latch_exit_contact(ob);
            return;
        }
    }
}

}  // namespace og::mission
