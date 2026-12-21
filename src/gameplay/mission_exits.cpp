/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// Exit tiles (docs/multi-level-design.md, sections 6.1 and 6.2): stairs and
// air move a walker to the level above or below along its level's stack link.
// The rules are those of the stacked floors one level held until 2026-12-21,
// one for one, with "the floor above/below" read as "the level above/below"
// and the floor change replaced by a move the mission applies after every
// level's turn.

#include <openglad/gameplay/mission_exits.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>

namespace og::mission {

const ExitTile* exit_tile(int tile) noexcept
{
    const auto found = std::find_if(kExitTiles.begin(), kExitTiles.end(),
                                    [tile](const ExitTile& row) { return row.tile == tile; });
    // plumbing: a tile with no row in the table is no exit
    return (found != kExitTiles.end()) ? &*found : nullptr;
}

const ExitTile* exit_at(GameWorld& level, std::int32_t cx, std::int32_t cy)
{
    // rule: The exit table is read only in a level that has a stack link: in a level with none,
    //   air and stairs are plain ground, so a fall that lands on such a level's air has landed.
    // tests: MissionExits.a_fall_onto_the_air_of_a_level_with_no_stack_link_lands_there
    if (!has_stack_link(level))
        return nullptr;
    // Off the map the terrain reads as grass, which is no exit.
    return exit_tile(level.mysmoother.query_x_y(cx, cy));
}

bool falls(const ExitTile* exit) noexcept
{
    return exit != nullptr && exit->kind == TransferKind::Fall;
}

ExitTarget exit_target(GameWorld& level, const ExitTile& exit) noexcept
{
    // rule: An exit tile follows its row's stack link: a down-stair and air the link to the level
    //   below, an up-stair the link to the level above. The level is the one the link names inside
    //   the mission; the arrival is the same tile shifted by the link's offset.
    // tests: MissionExits.a_stair_up_moves_to_the_level_above
    // tests: MissionExits.a_stair_down_moves_to_the_level_below
    // tests: MissionExits.exits_land_on_the_same_tile_shifted_by_the_links_offset
    if (exit.link == ExitLink::Below)
        return ExitTarget{level_below(level), level.below_link.dx, level.below_link.dy};
    return ExitTarget{level_above(level), level.above_link.dx, level.above_link.dy};
}

void finish_exit(GameWorld& root, const TransferRequest& request, TransferOutcome outcome)
{
    // rule: Once the moves of the tick are applied, a stair's or a fall's move is finished
    //   (finish_exit_move): one that moved, or one that was refused. A move of another kind (an exit
    //   pad's, a script's) has no exit-tile rule after it, and a dropped move leaves its walker
    //   alone.
    // tests: MissionExits.a_refused_move_of_another_kind_starts_no_exit_cooldown
    // tests: MissionExits.a_dropped_exit_move_leaves_its_walker_where_it_went
    if ((request.kind != TransferKind::Stair && request.kind != TransferKind::Fall) ||
        outcome == TransferOutcome::Dropped)
        return;
    const bool moved = outcome == TransferOutcome::Moved;

    // rule: A move that landed is finished in the level it arrived in, under that level's scope
    //   (a fall's damage, its sound and a death it causes belong there); a refused one in the level
    //   the walker stayed in.
    // tests: MissionExits.a_fall_of_two_levels_costs_fifteen_percent_in_the_level_it_lands_in
    // tests: MissionExits.a_wounded_walker_dies_of_a_fall_and_nobody_is_credited
    // tests: MissionExits.a_fall_with_nothing_clear_below_hovers_and_tries_again_after_six_ticks
    GameWorld& level = *level_at(root, moved ? request.target_level : request.source_level);
    MissionLevelScope in_level(level);
    level.find_by_id(request.entity_id)->finish_exit_move(request.kind, moved);
}

}  // namespace og::mission

void walker::take_exit_tile()
{
    GameWorld& level = *current_game->world;
    // rule: Exit tiles are read only in a level that has a stack link: in a lone level, or a level
    //   of a mission joined to the others by exit pads only, stairs and air are plain ground (no
    //   move, no fall, no pit, no cooldown).
    // tests: MissionExits.air_and_stairs_are_plain_ground_in_a_level_with_no_stack_link
    if (!og::mission::has_stack_link(level))
        return;
    // rule: Corpses, ignored walkers and weapons never take an exit tile.
    // tests: MissionExits.a_corpse_an_ignored_walker_or_a_weapon_never_takes_an_exit_tile
    if (dead() || ignore() || order() == Order::Weapon)
        return;

    // rule: After a move by exit tile is queued (stair 6 ticks, fall 2) or refused (6 ticks) the
    //   walker waits out a cooldown, one tick per turn, before it takes another exit tile.
    // tests: MissionExits.a_walker_waits_out_its_exit_cooldown_before_the_next_exit
    // tests: MissionExits.a_fall_with_nothing_clear_below_hovers_and_tries_again_after_six_ticks
    if (exit_cooldown_ > 0)
    {
        --exit_cooldown_;
        return;
    }

    const std::int32_t cx = (xpos() + sizex() / 2) / GRID_SIZE;
    const std::int32_t cy = (ypos() + sizey() / 2) / GRID_SIZE;
    // rule: A walker that arrived by stair stands on the paired stair but is not carried back: the
    //   stair takes it again only once its centre has left the arrival cell.
    // tests: MissionExits.an_arrival_on_the_paired_stair_does_not_go_back
    // tests: MissionExits.leaving_the_arrival_cell_rearms_the_stair
    // tests: MissionExits.a_nudged_arrival_leaves_the_paired_stair_armed
    if (exit_stair_latched_ && (cx != exit_stair_latch_cx_ || cy != exit_stair_latch_cy_))
        exit_stair_latched_ = false;

    const og::mission::ExitTile* exit = og::mission::exit_at(level, cx, cy);
    // rule: Any footing but air (ground, a stair, the edge of a hole a hovering walker walked off)
    //   ends a fall with no charge.
    // tests: MissionExits.any_footing_but_air_ends_a_fall_uncharged
    if (!og::mission::falls(exit))
        fall_stories_ = 0;
    // rule: A tile that is no exit moves nobody; a walker that flies (BIT_FLYING or a flight
    //   potion) is carried by a stair but hovers over air.
    // tests: MissionExits.a_flyer_is_carried_by_a_stair
    // tests: MissionExits.a_flyer_hovers_over_air
    if (exit == nullptr || (flies() && !exit->carries_flyers))
        return;
    // rule: (the stair latch above: the arrival stair does nothing until the centre leaves it)
    // tests: MissionExits.an_arrival_on_the_paired_stair_does_not_go_back
    if (exit->kind == og::mission::TransferKind::Stair && exit_stair_latched_)
        return;

    const og::mission::ExitTarget to = og::mission::exit_target(level, *exit);
    // rule: A stair whose link names no level of the mission does nothing and starts no cooldown;
    //   air with no level below it is a pit.
    // tests: MissionExits.a_stair_with_no_level_on_its_link_does_nothing_and_starts_no_cooldown
    // tests: MissionExits.air_with_no_level_below_is_a_pit_even_for_the_invulnerable
    if (to.level == nullptr)
    {
        // rule: Air in a level that has a stack link but no level below it is a pit: the walker
        //   dies (no damage, no credit), and invulnerability does not save it.
        // tests: MissionExits.air_with_no_level_below_is_a_pit_even_for_the_invulnerable
        // tests: MissionExits.a_walker_that_dies_in_a_pit_stops_acting_that_same_turn
        if (exit->kind == og::mission::TransferKind::Fall)
        {
            set_dead(1);
            death();
        }
        return;
    }

    const std::int32_t to_cx = cx + to.dx;
    const std::int32_t to_cy = cy + to.dy;
    // rule: An arrival whose centre cell lies outside the target level's grid has nothing clear: the
    //   move is refused as one with nothing clear where it lands.
    // tests: MissionExits.an_arrival_outside_the_target_grid_is_refused
    if (to_cx < 0 || to_cy < 0 || to_cx >= to.level->grid.w || to_cy >= to.level->grid.h)
    {
        finish_exit_move(exit->kind, false);
        return;
    }
    // rule: The move is queued for the end of the tick, to the same spot shifted by the link's
    //   offset, and the cooldown starts (the row's: stair 6, fall 2); a walker that already has a
    //   move queued this tick (the first request wins) starts none.
    // tests: MissionExits.a_walker_waits_out_its_exit_cooldown_before_the_next_exit
    // tests: MissionExits.a_walker_with_a_move_already_queued_takes_no_exit_that_tick
    if (og::mission::request_transfer(*this, *to.level,
                                      static_cast<std::int16_t>(xpos() + to.dx * GRID_SIZE),
                                      static_cast<std::int16_t>(ypos() + to.dy * GRID_SIZE),
                                      exit->kind))
        exit_cooldown_ = exit->cooldown;
}

void walker::finish_exit_move(og::mission::TransferKind kind, bool moved)
{
    // rule: A refused exit move (nothing clear where it lands) leaves the walker where it is, on its
    //   stair or hovering over its air, and it tries again after 6 ticks.
    // tests: MissionExits.a_stair_with_nothing_clear_within_two_rings_is_refused_until_its_arrival_clears
    // tests: MissionExits.a_fall_with_nothing_clear_below_hovers_and_tries_again_after_six_ticks
    // tests: MissionExits.an_arrival_outside_the_target_grid_is_refused
    if (!moved)
    {
        exit_cooldown_ = og::mission::kRefusedExitCooldown;
        return;
    }
    // rule: A stair's arrival latches the cell the walker arrived in (aligned or nudged).
    // tests: MissionExits.an_arrival_on_the_paired_stair_does_not_go_back
    // tests: MissionExits.a_nudged_arrival_leaves_the_paired_stair_armed
    if (kind == og::mission::TransferKind::Stair)
    {
        latch_stair_arrival();
        return;
    }

    // A fall: one more level fallen. On air the fall goes on after the cooldown; on anything else
    // it settles here, and charges its damage once for the whole drop.
    ++fall_stories_;
    const std::int32_t cx = (xpos() + sizex() / 2) / GRID_SIZE;
    const std::int32_t cy = (ypos() + sizey() / 2) / GRID_SIZE;
    // rule: Each level fallen adds one to the fall; the fall settles (resolve_fall_landing: the first
    //   level free, 15% of full health per further level, capped at 50%, at least 1 hp) when the
    //   walker lands on anything but air; on air it goes on, with no damage yet. Air of a level
    //   with no stack link is plain ground (exit_at), and the fall settles on it.
    // tests: MissionExits.a_fall_of_one_level_is_free
    // tests: MissionExits.a_fall_of_two_levels_costs_fifteen_percent_in_the_level_it_lands_in
    // tests: MissionExits.a_fall_of_five_levels_is_capped_at_half
    // tests: MissionExits.a_fall_onto_the_air_of_a_level_with_no_stack_link_lands_there
    if (!og::mission::falls(og::mission::exit_at(*current_game->world, cx, cy)))
        resolve_fall_landing();
}
