#pragma once

#include <openglad/gameplay/lobby_server.h>

class GameWorld;
class LevelRuntimeData;
class SaveData;

namespace og::sim {
class GameServer;
class SimEventLog;
}

namespace og::server {

void copy_headless_server_save_data(SaveData& destination,
                                    const SaveData& source);

// #207 replay-arm policy for apply_headless_lobby_game_start_config.
enum class LobbyStartReplayArm {
    // Adopt a completed landing: a same-campaign start onto a level this
    // save marks completed auto-arms a replay excursion. For sessions with
    // no way to read the hosting player's intent — the dedicated server
    // (no player UI) and networked joiners (who cannot see whether the
    // host pressed VISIT or REPLAY) — any completed landing protects the
    // machine's own campaign position.
    AdoptCompletedLanding,
    // Seeded intent (V5 Option A): the save was seeded from a PLAYER's
    // company save and already says what that player meant — armed =
    // REPLAY, unarmed + completed = VISIT. Keep an arm that covers the
    // negotiated level of the same campaign; clear anything else; never
    // auto-arm (the auto-arm would silently convert every hosted VISIT
    // into a replay).
    SeededIntent,
};

void apply_headless_lobby_game_start_config(
    SaveData& save,
    const og::sim::LobbySaveDataEquivalent& config_save,
    LobbyStartReplayArm arm_policy = LobbyStartReplayArm::AdoptCompletedLanding);
// The LOCAL (no-lobby) change-key equivalent: the save's own knobs + its
// FULL roster (benched members kept with their deploy flags — the local
// session's assembly filter is spawn-time, exactly like
// LobbyServer::build_save_data_equivalent's local branch). Feeds the
// lobby-less MatchStage owners (the curses local session; the text picker's
// local stage) so every launch shape runs the one staging pipeline.
[[nodiscard]] og::sim::LobbySaveDataEquivalent build_local_save_equivalent(
    const SaveData& save);
void sync_headless_server_save_data_from_world(SaveData& save,
                                               const GameWorld& world);
// Spawn the save's deployed roster into the world: one walker per deployed
// member (battle stats cleared), consuming that team's FAMILY_RESERVED_TEAM
// start marker (neutral-teleport fallback when exhausted — draws from the
// world RNG), recording the level-entry spawn point, then killing every
// leftover marker. Exported as THE roster-spawn rule so the staged lobby and
// every launch shape share one copy (the SDL and text clients' inline twins
// collapse onto this).
void spawn_team_from_save(GameWorld& world, const SaveData& save);
// The completed-level purge of a load (the VISIT walk-through of a level the
// save marks completed): everything dies except living members of team 0 or
// carrying a character, exits and teleporters, in every level of a mission.
void apply_completed_level_cleanup(GameWorld& world);
// `authoritative` marks a SERVER world load: it rolls the per-level weather
// after the level is prepared. Client mirror worlds (curses/text displays
// that reuse this loader) MUST pass false — they receive the weather kind
// through the world snapshot instead of rolling their own.
bool load_headless_level_from_save(LevelRuntimeData& level_data,
                                   SaveData& save,
                                   int difficulty_setting,
                                   og::sim::SimEventLog& events,
                                   bool authoritative);
bool complete_headless_level_and_load_next(LevelRuntimeData& level_data,
                                           SaveData& active_save,
                                           SaveData& checkpoint_save,
                                           int difficulty_setting,
                                           og::sim::SimEventLog& events,
                                           int next_level);
bool withdraw_headless_level(LevelRuntimeData& level_data,
                             SaveData& active_save,
                             SaveData& checkpoint_save,
                             int difficulty_setting,
                             og::sim::SimEventLog& events,
                             int destination_level);

// Install the authoritative dedicated-server persistence/transition hooks on
// a live GameServer. Kept here so the production server and headless runtime
// tests exercise the same callback closures.
void install_headless_server_callbacks(og::sim::GameServer& game_server,
                                       LevelRuntimeData& level_data,
                                       SaveData& active_save,
                                       SaveData& checkpoint_save,
                                       int difficulty_setting,
                                       og::sim::SimEventLog& events);

} // namespace og::server
