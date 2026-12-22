/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
// The LevelMove events a mission pushes when it applies a queued move
// (og::sim::EventKind::LevelMove, docs/multi-level-design.md 6.2 and 10): the
// word that tells the display what kind of move a walker made.
#pragma once

#include <gtest/gtest.h>

#include <openglad/gameplay/event.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/sim_event_log.h>

#include <cstdint>
#include <vector>

namespace og::test {

// The LevelMove events of `events`, in the order they were pushed.
inline std::vector<og::sim::Event> level_moves(const og::sim::SimEventLog& events)
{
    std::vector<og::sim::Event> moves;
    for (const og::sim::Event& ev : events.events())
    {
        if (ev.kind == og::sim::EventKind::LevelMove)
            moves.push_back(ev);
    }
    return moves;
}

// `ev` tells the move of walker `id` by `kind` from level index `from` to
// level index `to`, on tick `tick`: the mover in a, the three parts in b and
// nothing past them, stamped with the level it came to, for every view.
inline void expect_told_move(const og::sim::Event& ev, std::uint32_t id,
                             og::mission::TransferKind kind, int from, int to,
                             std::uint32_t tick)
{
    EXPECT_EQ(og::sim::EventKind::LevelMove, ev.kind);
    EXPECT_EQ(id, ev.a) << "the mover";
    const og::sim::LevelMovePayload told = og::sim::unpack_level_move(ev.b);
    EXPECT_EQ(static_cast<int>(kind), static_cast<int>(told.kind)) << "the kind of move";
    EXPECT_EQ(from, static_cast<int>(told.from)) << "the level it left";
    EXPECT_EQ(to, static_cast<int>(told.to)) << "the level it came to";
    EXPECT_EQ(0u, ev.b >> 24) << "nothing past the three parts";
    EXPECT_EQ(0u, ev.c);
    EXPECT_EQ(to, static_cast<int>(ev.level)) << "stamped with the level it came to";
    EXPECT_EQ(-1, ev.target_player) << "for every view";
    EXPECT_EQ(tick, ev.tick);
}

// `events` holds exactly one LevelMove, and it tells that move.
inline void expect_one_told_move(const og::sim::SimEventLog& events, std::uint32_t id,
                                 og::mission::TransferKind kind, int from, int to,
                                 std::uint32_t tick)
{
    const std::vector<og::sim::Event> moves = level_moves(events);
    ASSERT_EQ(1u, moves.size()) << "one move, one word to the display";
    expect_told_move(moves.front(), id, kind, from, to, tick);
}

}  // namespace og::test
