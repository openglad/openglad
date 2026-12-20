/* Tower Climb floor generator (og::tower) — tower-triple spec §5.4/§5.6.
 *
 * Builds "The Endless Tower" floors over the og::mapgen builder library:
 * band themes cycling every 30 floors, seven carve templates, a foe ramp
 * that outgrows the player curve, a treasure economy, and the full audit
 * set (footing, stair alignment + clearance, fall lines + depth <= 4,
 * A*-reachability, MAXOBS worst-case, title/briefing budgets). Audit-fail
 * rerolls salt the floor seed +1..+3 deterministically; the 4th attempt
 * carves template T0 (the walled arena, audit-clean by construction) — so
 * GENERATION can never fail a run; only the file WRITE can, and the
 * progression seam holds the cursor in that case.
 *
 * A floor of several storeys is a mission (docs/multi-level-design.md 3.5):
 * the first storey is the entry level kTowerGateLevel + N, each storey
 * above it an interior level of its own (storey_level below), the storeys
 * joined by stairs.
 *
 * Determinism contract (§5.4, pinned by the generate-twice byte-compare
 * test): (run_seed, N) -> byte-identical .fss + PNG bytes of every level of
 * the floor. All randomness is either og::mapgen::position_hash streams or
 * a local splitmix64 counter stream seeded from floor_seed; the genre
 * smoother runs on the first storey's own SimRandom (seeded from the attempt
 * seed), storey after storey. No libc rand(), no ctx().rng, no live-world
 * rng_ — this contract IS the future MP door.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <vector>

class GameWorld;

namespace og::tower {

// §5.4 seed policy: floor N of a run regenerates from this and nothing else.
// floor_seed(run_seed, N) = uint32(splitmix64(run_seed ^ (N * golden gamma))).
[[nodiscard]] std::uint32_t floor_seed(std::uint32_t run_seed,
                                       int floor_number);

// §5.6 ramp knobs, exposed pure for tests and calibration sweeps.
[[nodiscard]] int foe_level_for_floor(int floor_number);   // 1+(f-1)/3, cap 50
[[nodiscard]] int foe_count_for_floor(int floor_number);   // min(7+f, 30)
[[nodiscard]] int elite_slots_for_floor(int floor_number); // f/5 (+lap share)
[[nodiscard]] bool is_boss_floor(int floor_number);        // f % 5 == 0
[[nodiscard]] int band_index_for_floor(int floor_number);  // 0..5 in the cycle
[[nodiscard]] int lap_for_floor(int floor_number);         // (f-1)/30

// A floor has at most this many storeys above its first: storey_level below
// numbers two to a floor.
inline constexpr int kTowerUpperStoreys = 2;

// The storeys of a floor above its first are interior levels of the floor's
// mission (docs/multi-level-design.md 3.5): storey `storey` (1 or 2; the
// first storey, 0, is the entry level kTowerGateLevel + N) of floor N is
// level 10000 + 2 * N + (storey - 1).
[[nodiscard]] constexpr int storey_level(int floor_number, int storey) noexcept
{
    return 10000 + 2 * floor_number + (storey - 1);
}

// The last floor a run can climb to. Its entry level, kTowerGateLevel + 9299
// = 9999, is the last four-digit level number and lies below the first
// interior level number (storey_level(1, 1) = 10002), and the interior
// levels of every floor up to it lie below the band reserved for the
// interior levels of imported files (kImportedInteriorLevelFirst). A floor
// above it is never generated: generate_tower_floor_to_user_dir reports it
// not written, and the progression holds the cursor on the floor below.
inline constexpr int kTowerLastFloor = 9299;

// Removes from user_path the files of the levels numbered as floor N's upper
// storeys (storey_level), each with every level its stack links reach
// (og::data::delete_tower_floor_files). The floor's entry level names them
// through its links, but once that file is gone or torn they can be found
// only by number. True when anything was removed.
bool delete_upper_storey_files(int floor_number);

struct TowerFloorReport
{
    int floor_number = 0;
    std::uint32_t run_seed = 0;
    int attempts = 1;           // 1..4 (4 = the T0 fallback build)
    bool used_fallback = false; // 4th attempt: template T0
    bool written = false;       // every level saved by save_level_to_user_dir
    // The accepted build's audit failures. Empty for attempts 1-3 (those are
    // only accepted clean); the T0 fallback is accepted unconditionally and
    // reports whatever remains (expected: nothing).
    std::vector<std::string> audit_failures;
};

// One build of a floor: its mission, the entry level's briefing, and the
// audits' verdict on it.
struct TowerFloorBuild
{
    // The floor's first storey, the entry level kTowerGateLevel + N: a lone
    // level for a floor of one storey, else the root of a mission whose
    // other levels are the storeys above it (storey_level), each linked to
    // the storey under it at offset 0.
    std::unique_ptr<GameWorld> root;
    std::list<std::string> description;
    std::vector<std::string> audit_failures; // empty = clean
};

// Build floor N of the run keyed by `run_seed` WITHOUT writing files
// (test/audit entry). Every storey seeds its random stream from the attempt
// seed. attempt 0..2 = the salted tries; attempt 3 = the T0 arena fallback.
TowerFloorBuild build_tower_floor(std::uint32_t run_seed, int floor_number,
                                  int attempt);

// The production entry (D7/D8: prefetch at GO, direct user_path writes):
// reroll loop over build_tower_floor, then every level of the floor's mission
// saved by save_level_to_user_dir under its own number, the entry level
// (kTowerGateLevel + N) first. The files of the levels numbered as the
// floor's upper storeys are removed before the write
// (delete_upper_storey_files), so a write that fails part way leaves a set
// that reads absent, never the new entry level linked to a storey an earlier
// build left. A floor above kTowerLastFloor is not written.
TowerFloorReport generate_tower_floor_to_user_dir(std::uint32_t run_seed,
                                                  int floor_number);

} // namespace og::tower

// --- TowerProgression surface (defined in src/resources/tower_progression.cpp).
// Declared here because WP-5 owns no separate tower_progression.h: the
// dispatch switch in game_mode.cpp names tower_progression(), and the pure
// results formatters below back ending_popup / results_summary_lines and are
// headlessly unit-tested (the format_ctf_caps_segments coverage pattern).
namespace og::mode {

class IProgression;

// The static stateless Tower instance (spec §5.5).
IProgression& tower_progression();

// The results overview line: "Floor {N} conquered - best {best}" for a won
// floor, "Fell on Floor {N} - best {best}" for any other ending (the loss
// wording mirrors format_tower_loss below).
std::string format_tower_summary(int world_id, short best_floor, bool won);

// The run-over popup body: team-wipe/timeout shape carries the shareable
// seed; the withdraw/quit shape does not.
std::string format_tower_loss(int world_id, short best_floor,
                              std::uint32_t run_seed, bool withdrawn);

} // namespace og::mode
