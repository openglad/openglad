/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// The shared level-win fold. Contract, ordering, and the idempotence /
// call-graph notes live in progression.h.

#include <openglad/resources/progression.h>

#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/save_data.h>

#include <cstddef>
#include <iterator>

namespace og::progression {

bool mode_rematch_shape(const GameWorld& world, short current_level,
                        short next_level)
{
    return (world.type & GameWorld::TYPE_SCRIPTED) && world.mode.active &&
        world.mode.win_latched && next_level == current_level;
}

bool mode_rematch_shape(const GameWorld& world, const SaveData& save,
                        short next_level)
{
    return mode_rematch_shape(world, save.scen_num, next_level);
}

void apply_win_fold(SaveData& save, const GameWorld& world,
                    const WinFoldContext& ctx)
{
    apply_win_fold(save, world, ctx, og::mode::current_progression());
}

void apply_win_fold(SaveData& save, const GameWorld& world,
                    const WinFoldContext& ctx,
                    og::mode::IProgression& progression)
{
    // The level this fold finalizes. Callers fill ctx.finished_level from the
    // pre-fold cursor; -1 derives it here (fine for any single first pass).
    // on_finished false means the cursor already advanced past the finished
    // level — i.e. this is a re-entrant SECOND pass on the same SaveData —
    // so the bonus/mark/advance steps are skipped (see the contract in
    // progression.h). On every first pass on_finished is trivially true.
    const short finished =
        ctx.finished_level >= 0 ? ctx.finished_level : save.scen_num;
    const bool on_finished = (save.scen_num == finished);

    // 1. Completed-before? Decides the time bonus (first real win only).
    const bool already_completed = save.is_level_completed(finished);

    // 2. Fold the level score into the running totals (cash pays 2x score).
    //    The added amount is recorded in the fold's OUT-params (§4.6 Edit 1)
    //    so the networked money split can size each machine's share without
    //    changing the additions themselves.
    // Update all the money!
    for (std::size_t team_index = 0; team_index < std::size(save.m_score);
         ++team_index)
    {
        save.m_totalscore[team_index] += save.m_score[team_index];
        save.m_totalcash[team_index] += save.m_score[team_index] * 2u;
        ctx.applied_score_delta[team_index] = save.m_score[team_index];
        ctx.applied_cash_delta[team_index] = save.m_score[team_index] * 2u;
    }

    // 3. Award the caller-computed time bonus on a first win, then zero the
    //    per-level score (a second fold pass therefore adds nothing).
    for (std::size_t team_index = 0; team_index < std::size(save.m_score);
         ++team_index)
    {
        if (!already_completed && on_finished)
        {
            save.m_totalcash[team_index] += ctx.time_bonus[team_index];
            ctx.applied_cash_delta[team_index] += ctx.time_bonus[team_index];
        }
        save.m_score[team_index] = 0;
    }

    // 4. Beat that level — except the CTF loss/rematch shape (a decided match
    //    whose next level IS this level): the map was not beaten, so keep
    //    level select honest and preserve the first-real-win time bonus.
    //    Modes that never mark completion (tower) skip this by policy.
    if (on_finished && progression.marks_level_completed() &&
        !ctx.rematch_shape)
    {
        save.add_level_completed(save.current_campaign, finished);
    }

    // 5. Advance the campaign cursor. The mode may redirect (or HOLD by
    //    returning save.scen_num, e.g. on a content-provisioning failure).
    if (on_finished && ctx.outcome.next_level >= 0)
    {
        const short next =
            progression.advance_cursor(save, world, ctx.outcome.next_level);
        save.scen_num = next;    // Fake jumping to next level ..
        save.current_levels[save.current_campaign] = next;
    }

    // 5b. Replay excursion (#207): a win on the ARMED level restores the
    //     cursor to the position the player left instead of following the
    //     walked exit — a replay is bounded, it never rewinds (or
    //     re-branches) the campaign; VISIT keeps the classic advance. The
    //     arm resolves with the level either way: a stale arm (the player
    //     re-pointed the cursor before launching) dies here too, so no
    //     later end can restore to an abandoned excursion's origin.
    if (on_finished)
    {
        if (save.replay_armed_for(finished))
        {
            save.scen_num = save.replay_origin;
            save.current_levels[save.current_campaign] = save.replay_origin;
        }
        save.clear_replay_arm();
    }

    // 6. Rebuild the roster from the finished level (dead heroes dropped
    //    unless keep_fallen_heroes). #213: a `matchup: versus` campaign is
    //    an arena, not an adventure — roster exp/level stay as the company
    //    file holds them (cash/score above still fold). The metadata read
    //    is memoized, and an unmounted/unknown campaign answers "" (never
    //    "versus"), so classic play takes the plain path untouched.
    // Grab our team out of the level
    const bool versus_no_xp =
        og::data::campaign_matchup(save.current_campaign) == "versus";
    // In a mission, the heroes of every level.
    save.update_guys(og::mission::heroes(world), versus_no_xp);
}

std::uint32_t calculate_win_time_bonus(const GameWorld& world,
                                       const SaveData& save, int player_index)
{
    // Transcribed from headless_server_runtime's calculate_headless_time_bonus
    // (the same math get_time_bonus applies on a live SDL session). Only the
    // primary team scores a bonus; frames beyond the par window score zero.
    if (player_index < 0 || player_index > 0)
        return 0;

    const std::uint32_t frames = world.level_tick_count();
    const std::uint32_t time_limit =
        world.time_bonus_limit > 0
            ? static_cast<std::uint32_t>(world.time_bonus_limit)
            : 0U;
    if (time_limit == 0 || frames >= time_limit)
        return 0;

    const float multiplier =
        (1.0f + static_cast<float>(world.par_value) / 10.0f) *
        (static_cast<float>(time_limit - frames) /
         static_cast<float>(time_limit));
    return static_cast<std::uint32_t>(
        static_cast<float>(save.m_score[static_cast<std::size_t>(player_index)]) *
        multiplier);
}

} // namespace og::progression
