/* Integration tests for the local single-player game runtime.
 *
 * These load real level 1 of the default campaign (the test main initializes the
 * headless filesystem + registries), build an in-process server+client session,
 * and drive the loop headlessly with a HeadlessTerminal + FakeClock. No SDL, no
 * TTY.
 */
#include "fake_clock.h"
#include <gtest/gtest.h>

#include <array>

#include <openglad/platform/curses/curses_game_runtime.h>
#include <openglad/platform/curses/curses_input.h>
#include <openglad/platform/curses/curses_picker_client.h>
#include <openglad/platform/curses/curses_renderer.h>
#include "headless_terminal.h"
#include <openglad/platform/curses/clock.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/tower_constants.h>
#include <openglad/gameplay/families/belt.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mapgen/builders.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/resources/game_mode.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/match_stage.h>

#include "curses_mount_restore.h"
#include "mission_play_files.h"
#include "test_ability_select_scope.h"
#include "test_match_seed.h"
#include "test_settings_file.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <optional>
#include <tuple>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace og::curses;

namespace og::curses {
bool curses_game_runtime_testing_inject_exit_prompt(
    CursesGameSession& session, std::string prompt,
    std::uint32_t synchronized_score);
const GameWorld* curses_game_runtime_testing_local_server_world(
    const CursesGameSession& session);
} // namespace og::curses

namespace {

// Fill `save` with a one-soldier team on level 1 of the default campaign.
// (SaveData is move-only, so callers pass a local by reference.)
void init_test_save(SaveData& save)
{
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.numplayers = 1;
    save.my_team = 0;
    og::ui::initialize_starting_team(save, {FAMILY_SOLDIER});
}

int held(InputAction a) { return static_cast<int>(a); }

// A minimal CursesGameSession that presents one exit prompt, so run_level_loop's
// prompt handling can be tested without reaching a real level exit.
class FakeExitSession : public CursesGameSession
{
public:
    GameWorld world_{0};
    bool pending_ = true;
    bool responded_ = false;
    bool last_response_ = false;
    bool ended_ = false;
    int ending_ = 0;
    int next_level_ = -1;
    std::uint32_t followed_id_ = 0;
    std::vector<std::string> messages_;

    void send_input(const InputState&) override {}
    void advance() override {}
    GameWorld& mirror_world() override { return world_; }
    std::uint32_t followed_entity_id() const override { return followed_id_; }
    std::uint32_t next_input_tick() const override { return 0; }
    bool ended() const override { return ended_; }
    int ending() const override { return ending_; }
    int next_level() const override { return next_level_; }
    void request_abort() override {}
    std::vector<std::string> drain_messages() override
    {
        return std::exchange(messages_, {});
    }

    bool exit_prompt_pending() const override { return pending_; }
    std::string exit_prompt_text() const override { return "Exit to Level 2?"; }
    void respond_to_exit_prompt(bool accept) override
    {
        responded_ = true;
        last_response_ = accept;
        pending_ = false;
    }
};

} // namespace

// Playtest bug C (curses sibling): the post-level verdict must be CTF-aware.
// A CTF match end always carries the classic WIN shape (ending==0), so
// ending alone must never decide "Victory!".
TEST(CursesGameRuntimeVerdict, mission_verdict_line_is_ctf_aware)
{
    GameRunResult classic_win;
    classic_win.ended = true;
    classic_win.ending = 0;
    EXPECT_EQ("Victory!", mission_verdict_line(classic_win));

    GameRunResult classic_loss = classic_win;
    classic_loss.ending = 1;
    EXPECT_EQ("Defeat.", mission_verdict_line(classic_loss));

    GameRunResult ctf_win = classic_win;
    ctf_win.mode_match = true;
    ctf_win.mode_winner_team = 0;
    ctf_win.local_team = 0;
    EXPECT_EQ("Victory!", mission_verdict_line(ctf_win));

    // The CTF loss still has ending==0 — the team comparison must decide.
    GameRunResult ctf_loss = ctf_win;
    ctf_loss.mode_winner_team = 1;
    EXPECT_EQ("Defeat.", mission_verdict_line(ctf_loss));

    // Unknown local team (spectator/unresolved avatar): neutral, never a
    // guessed victory.
    GameRunResult ctf_unknown = ctf_loss;
    ctf_unknown.local_team = -1;
    EXPECT_EQ("Match over.", mission_verdict_line(ctf_unknown));
}

// The mode loss/rematch shape (ending==0, next_level == this level) must be
// recognized so a loss never marks the campaign level completed; a real win
// (next level advances) and classic shapes are not rematches.
TEST(CursesGameRuntimeVerdict, is_mode_rematch_end_matches_loss_shape_only)
{
    GameWorld world(0);
    world.id = 500;
    world.type = GameWorld::TYPE_SCRIPTED;
    world.mode.active = true;
    world.mode.init_attempted = true;
    world.mode.win_latched = true;
    world.mode.winner_team = 1;

    EXPECT_TRUE(is_mode_rematch_end(world, /*ending=*/0, /*next_level=*/500));
    EXPECT_FALSE(is_mode_rematch_end(world, /*ending=*/0, /*next_level=*/501))
        << "an advancing win is not a rematch";
    EXPECT_FALSE(is_mode_rematch_end(world, /*ending=*/1, /*next_level=*/500))
        << "classic loss shape is handled by the existing loss path";

    world.mode.win_latched = false;
    EXPECT_FALSE(is_mode_rematch_end(world, 0, 500))
        << "an undecided match is never a rematch shape";

    world.mode.win_latched = true;
    world.mode.active = false;
    EXPECT_FALSE(is_mode_rematch_end(world, 0, 500));

    world.mode.active = true;
    world.type = 0;
    EXPECT_FALSE(is_mode_rematch_end(world, 0, 500))
        << "classic levels never take the mode rematch shape";
}

TEST(CursesGameRuntimeLocal, session_loads_level_and_populates_mirror)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, /*difficulty=*/1, &err);
    ASSERT_NE(session, nullptr) << "make_local_session failed: " << err;

    // After the initial keyframe exchange the mirror world has entities.
    GameWorld& world = session->mirror_world();
    EXPECT_GT(world.oblist.size(), 0u) << "mirror world should have entities";
    EXPECT_GT(world.grid.w, 0) << "mirror world should have a tile grid";

    EXPECT_LT(session->next_level(), 0)
        << "a fresh level has no requested transition";
    EXPECT_TRUE(session->exit_prompt_text().empty());
    session->respond_to_exit_prompt(false);
}

// #218: the solo picker's VIEW LEVEL stages the level locally on the session
// latch (config_.seed) and GO hands the SAME latch to make_local_session, so
// the world the preview showed IS the world the launch ticks. Before the fix
// the launch drew its own draw_match_seed(), so the previewed squads/weather
// were never the ones that played. Under the harness that draw returns
// kHarnessMatchSeed (#338, tests/test_match_seed.h), so the session seed must
// differ from it or the pre-fix launch would stage the same world by accident.
TEST(CursesGameRuntimeLocal, solo_launch_stages_the_previewed_seed)
{
    SaveData save;
    init_test_save(save);

    constexpr std::uint32_t kSessionSeed = 4242u;
    static_assert(kSessionSeed != kHarnessMatchSeed,
                  "the latch seed must not be the harness's draw");
    og::server::MatchStage preview({
        .networked = false,
        .arm_policy = og::server::LobbyStartReplayArm::SeededIntent,
        .host_company_save = &save,
    });
    og::server::MatchStageInputs inputs;
    inputs.equivalent = og::server::build_local_save_equivalent(save);
    inputs.difficulty = 1;
    inputs.match_seed = kSessionSeed;
    inputs.replay_level = save.replay_level;
    inputs.replay_origin = save.replay_origin;
    preview.observe_inputs(inputs, og::server::stage_clock_now_ms());
    ASSERT_EQ(og::server::StageStatus::Staged, preview.status());

    // (id, family, x, y, team) over the live staged entities — the census the
    // preview renders, reduced to comparable facts.
    using EntityFact = std::tuple<std::uint32_t, int, int, int, int>;
    auto facts = [](const GameWorld& world) {
        std::vector<EntityFact> out;
        for (const auto& entity : world.oblist) {
            const walker* const w = entity.get();
            if (w == nullptr || w->dead())
                continue;
            out.emplace_back(w->entity_id(), w->family(), w->xpos(), w->ypos(),
                             static_cast<int>(w->team_num()));
        }
        return out;
    };
    const std::uint32_t previewed_rng = preview.world()->rng_.state_;
    const std::vector<EntityFact> previewed = facts(*preview.world());
    ASSERT_FALSE(previewed.empty()) << "the staged preview should hold walkers";

    std::string err;
    auto session = make_local_session(save, /*difficulty=*/1, &err, kSessionSeed);
    ASSERT_NE(session, nullptr) << "make_local_session failed: " << err;
    const GameWorld* launched =
        og::curses::curses_game_runtime_testing_local_server_world(*session);
    ASSERT_NE(launched, nullptr);

    EXPECT_EQ(previewed_rng, launched->rng_.state_)
        << "the launch drew its own match seed instead of the previewed latch";
    EXPECT_EQ(previewed, facts(*launched))
        << "the launched world is not the world the preview showed";
}

TEST(CursesGameRuntimeLocal,
     transport_exit_prompt_callback_latches_text_and_sends_responses)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    ASSERT_TRUE(curses_game_runtime_testing_inject_exit_prompt(
        *session, "Enter the next arena?", 314u));
    EXPECT_TRUE(session->exit_prompt_pending());
    EXPECT_EQ("Enter the next arena?", session->exit_prompt_text());
    EXPECT_EQ(std::vector<std::string>{"Runtime callback notification"},
              session->drain_messages());
    session->respond_to_exit_prompt(false);
    EXPECT_FALSE(session->exit_prompt_pending());
    EXPECT_TRUE(session->exit_prompt_text().empty());

    ASSERT_TRUE(curses_game_runtime_testing_inject_exit_prompt(
        *session, "", 271u));
    EXPECT_TRUE(session->exit_prompt_pending());
    EXPECT_EQ("Exit the level?", session->exit_prompt_text())
        << "an empty wire prompt uses the production fallback";
    session->respond_to_exit_prompt(true);
    EXPECT_FALSE(session->exit_prompt_pending());
}

TEST(CursesGameRuntimeLocal, invalid_campaign_reports_real_load_failure)
{
    // The campaign id does not exist, so the failed mount clears the process
    // mount state instead of replacing it: without this the next test starts
    // with nothing mounted.
    MountRestore mount_restore;

    SaveData save;
    init_test_save(save);
    save.current_campaign = "missing-curses-test";
    std::string err;

    auto session = make_local_session(save, 1, &err);

    EXPECT_EQ(session, nullptr);
    EXPECT_EQ(err, "failed to load level for local game");
}

TEST(CursesGameRuntimeLocal, followed_avatar_resolves_to_player)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    const std::uint32_t id = session->followed_entity_id();
    ASSERT_NE(id, 0u) << "the player's avatar id should resolve";

    const walker* avatar = session->mirror_world().find_by_id(id);
    ASSERT_NE(avatar, nullptr);
    EXPECT_EQ(0, avatar->user())
        << "the followed avatar is the walker the local seat (global player 0) "
           "controls";
}

// The local session's camera follows its seat's mapped avatar only while that
// walker is alive in the mirror -- the one follow rule the networked curses
// sessions use too. A death snapshot can leave the seat's controlled-entity id
// unchanged (a respawn mode keeps a dead control mapped for the whole revive
// countdown); the camera must then leave the corpse instead of resting on it.
// The local seat has no other walker tagged user 0, so nothing is followed.
TEST(CursesGameRuntimeLocal, followed_id_skips_a_dead_mapped_avatar)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    // Positive control: the live avatar is followed.
    const std::uint32_t id = session->followed_entity_id();
    ASSERT_NE(0u, id) << "the live avatar must be followed";
    walker* const avatar = session->mirror_world().find_by_id(id);
    ASSERT_NE(nullptr, avatar);
    ASSERT_FALSE(avatar->dead());
    ASSERT_EQ(0, avatar->user());
    std::size_t seat_walkers = 0;
    for (const auto& up : session->mirror_world().oblist)
        if (up && up->user() == 0)
            ++seat_walkers;
    ASSERT_EQ(1u, seat_walkers) << "only the avatar carries the seat's tag";

    // The mirror now holds the avatar as a corpse; the mapping is unchanged.
    avatar->set_dead(1);
    EXPECT_EQ(0u, session->followed_entity_id())
        << "a dead mapped avatar must not be followed (was the corpse id "
        << id << ")";
}

TEST(CursesGameRuntimeLocal, advancing_progresses_the_simulation)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    const std::uint32_t start_tick = session->next_input_tick();
    for (int i = 0; i < 10; ++i)
        session->advance();
    EXPECT_GT(session->next_input_tick(), start_tick) << "server tick should advance";
}

// A held direction reaches the in-process server and moves the followed avatar
// ALONG THAT AXIS in the mirror world -- and the avatar is still there under
// the same entity id afterwards (a vanished avatar used to read as "moved").
TEST(CursesGameRuntimeLocal, movement_input_moves_the_avatar_along_the_pressed_axis)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    const std::uint32_t id = session->followed_entity_id();
    ASSERT_NE(id, 0u);

    // Try each cardinal direction for a stretch of frames; the avatar should be
    // able to move somewhere (open ground exists around the spawn).
    const InputAction dirs[] = {InputAction::MoveRight, InputAction::MoveDown,
                                InputAction::MoveLeft, InputAction::MoveUp};
    bool moved = false;
    InputAction moved_dir = InputAction::MoveRight;
    std::pair<int, int> dir_start{0, 0};
    std::pair<int, int> after{0, 0};
    for (InputAction dir : dirs) {
        {
            const walker* w = session->mirror_world().find_by_id(id);
            ASSERT_NE(nullptr, w) << "the avatar left the mirror world";
            dir_start = {w->xpos(), w->ypos()};
        }
        for (int i = 0; i < 40 && !moved; ++i) {
            InputState st;
            st.players[0].held[held(dir)] = true;
            st.players[0].pressed[held(dir)] = (i == 0);
            session->send_input(st);
            session->advance();
            const walker* w = session->mirror_world().find_by_id(id);
            ASSERT_NE(nullptr, w)
                << "the avatar left the mirror world at frame " << i;
            const std::pair<int, int> now{w->xpos(), w->ypos()};
            if (now != dir_start) {
                moved = true;
                moved_dir = dir;
                after = now;
            }
        }
        if (moved)
            break;
    }
    ASSERT_TRUE(moved) << "movement input should change the avatar's position";

    // PlayerInput::move_x/move_y: Right is +x, Left is -x, Down is +y, Up is
    // -y. The orthogonal axis stays unpinned (terrain may slide the avatar).
    switch (moved_dir) {
    case InputAction::MoveRight:
        EXPECT_GT(after.first, dir_start.first) << "MoveRight must increase x";
        break;
    case InputAction::MoveLeft:
        EXPECT_LT(after.first, dir_start.first) << "MoveLeft must decrease x";
        break;
    case InputAction::MoveDown:
        EXPECT_GT(after.second, dir_start.second) << "MoveDown must increase y";
        break;
    case InputAction::MoveUp:
        EXPECT_LT(after.second, dir_start.second) << "MoveUp must decrease y";
        break;
    default:
        FAIL() << "unexpected direction";
    }
}

TEST(CursesGameRuntimeLocal, run_level_loop_renders_avatar_and_respects_frame_cap)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    LevelLoopOptions opt;
    opt.max_frames = 20;
    opt.no_pacing = true;
    opt.render = true;

    GameRunResult result = run_level_loop(*session, term, clock, input, renderer, opt);

    // The frame cap stopped us before the level naturally ended.
    EXPECT_FALSE(result.ended);
    // The player's avatar ('@') was drawn at least once.
    EXPECT_GT(term.count_char(U'@'), 0) << "the followed avatar should render as '@'";
    // CursesRenderer::draw ends in term.present(), so a rendered loop presents
    // exactly once per advanced frame and stops at opt.max_frames -- an
    // off-by-one cap (>= -> >) or a loop that stops drawing is red here.
    EXPECT_EQ(opt.max_frames, term.present_count())
        << "one present per rendered frame, capped at max_frames";

    // ...and opt.render = false draws nothing at all.
    HeadlessTerminal quiet_term(30, 80);
    LevelLoopOptions quiet = opt;
    quiet.render = false;
    run_level_loop(*session, quiet_term, clock, input, renderer, quiet);
    EXPECT_EQ(0, quiet_term.present_count())
        << "an unrendered loop must never touch the terminal";
    EXPECT_EQ(0, quiet_term.count_char(U'@'));
}

// Regression lock at the loop level: 'q' is a player key, NOT a quit/withdraw —
// only Esc withdraws. This is the bug the user hit (q was hardcoded to quit); 'q'
// must never short-circuit the mission again.
TEST(CursesGameRuntimeLocal, non_meta_key_does_not_withdraw)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    term.push_char(U'q'); // a player key, NOT a meta key

    LevelLoopOptions opt;
    opt.max_frames = 10;
    opt.no_pacing = true;
    opt.render = false;

    GameRunResult result = run_level_loop(*session, term, clock, input, renderer, opt);
    EXPECT_FALSE(result.withdrew) << "'q' is a player key, not a withdraw";
    EXPECT_FALSE(result.ended) << "the frame cap stopped us, not a level end";
}

// Esc is the one meta key the loop intercepts: it opens the in-game PAUSED
// menu, and Q there withdraws from the mission (the old one-key withdraw is
// now Esc, Q).
TEST(CursesGameRuntimeLocal, escape_then_q_withdraws_from_the_mission)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    term.push_special(KeyCode::Escape); // open the PAUSED menu
    term.push_char(U'q');               // quit mission

    LevelLoopOptions opt;
    opt.max_frames = 50;
    opt.no_pacing = true;
    opt.render = false;

    GameRunResult result = run_level_loop(*session, term, clock, input, renderer, opt);
    EXPECT_TRUE(result.withdrew) << "Esc then Q should withdraw from the mission";
}

// The exit is NEVER auto-accepted: the loop asks the player, and 'n' declines so
// they stay in the level. (This is the user's complaint — they could not refuse.)
TEST(CursesGameRuntimeLocal, exit_prompt_can_be_declined)
{
    FakeExitSession session;
    HeadlessTerminal term(24, 60);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    term.push_char(U'n'); // decline

    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = false;

    run_level_loop(session, term, clock, input, renderer, opt);

    EXPECT_TRUE(session.responded_) << "the player must be asked, not auto-accepted";
    EXPECT_FALSE(session.last_response_) << "'n' declines the exit (stay in the level)";
}

// And 'y' accepts.
TEST(CursesGameRuntimeLocal, exit_prompt_accepts_on_y)
{
    FakeExitSession session;
    HeadlessTerminal term(24, 60);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    term.push_char(U'y'); // accept

    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = false;

    run_level_loop(session, term, clock, input, renderer, opt);

    EXPECT_TRUE(session.responded_);
    EXPECT_TRUE(session.last_response_) << "'y' accepts the exit";
}

TEST(CursesGameRuntimeLocal, exit_prompt_renders_and_ignores_non_press_events)
{
    FakeExitSession session;
    HeadlessTerminal term(24, 60);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    // The non-press events carry the OPPOSITE answer: only the genuine press
    // may answer the prompt, so dropping the press filter flips the result.
    term.push_char_release(U'n');
    term.push_key(Key::character(U'n', KeyEvent::Repeat));
    term.push_char(U'y');

    run_level_loop(session, term, clock, input, renderer,
                   LevelLoopOptions{.max_frames = 1,
                                    .no_pacing = true,
                                    .render = true});

    EXPECT_TRUE(session.responded_) << "the player must be asked";
    EXPECT_TRUE(session.last_response_)
        << "only the press answers; the release/repeat 'n' must be skipped";
    EXPECT_EQ(3, term.present_count())
        << "the world, overlaid prompt, and resumed frame are presented";
}

TEST(CursesGameRuntimeLocal, messages_are_logged_and_default_pacing_runs)
{
    FakeExitSession session;
    session.pending_ = false;
    session.messages_.push_back("A server notice");
    HeadlessTerminal term(24, 60);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;

    run_level_loop(session, term, clock, input, renderer,
                   LevelLoopOptions{.max_frames = 1,
                                    .no_pacing = false,
                                    .render = false});

    EXPECT_EQ(std::vector<std::string>{"A server notice"},
              std::vector<std::string>(renderer.log().begin(),
                                       renderer.log().end()));
    EXPECT_GT(clock.now_ms(), 0u);
}

TEST(CursesGameRuntimeLocal, ended_mode_session_reports_winner_and_local_team)
{
    FakeExitSession session;
    session.pending_ = false;
    session.ended_ = true;
    session.ending_ = 0;
    session.next_level_ = 44;
    session.world_.id = 44;
    session.world_.type = GameWorld::TYPE_SCRIPTED;
    session.world_.mode.active = true;
    session.world_.mode.init_attempted = true;
    session.world_.mode.win_latched = true;
    session.world_.mode.winner_team = 1;
    session.world_.entity_factory = [](Order, std::int32_t) {
        return std::make_unique<walker>();
    };
    walker* avatar = session.world_.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(avatar, nullptr);
    avatar->set_team_num(1);
    session.followed_id_ = avatar->entity_id();

    HeadlessTerminal term(24, 60);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    const GameRunResult result = run_level_loop(
        session, term, clock, input, renderer,
        LevelLoopOptions{.max_frames = 1, .no_pacing = true, .render = false});

    EXPECT_TRUE(result.mode_match);
    EXPECT_EQ(1, result.mode_winner_team);
    EXPECT_EQ(1, result.local_team);
    EXPECT_TRUE(result.mode_rematch);
}

// [BLOCKER lock-in] A real, server-forwarded level end must (a) terminate the
// client's end-detection AND (b) leave the caller's roster untouched on a non-win.
//
// We drive a genuine, server-authoritative loss: the mission-tick safety-net
// timeout. When GameWorld::tick() hits its level-tick limit it sets
// game_ended=true / ending=1 (a retreat) on the SERVER world; the broadcast layer
// then synthesizes and forwards the terminal SetEnd + EndGame game-flow events.
// The client's apply_game_flow_batch is what interprets those events into
// mirror.end / mirror.ending — exactly the path that previously never fired
// (the snapshot's end/ending alone did not carry the verdict). Because the
// outcome is a loss (ending != 0), commit_result_to_save() must be a no-op:
// persisting a defeat would wipe the team (update_guys drops everyone) or
// otherwise corrupt the roster the player entered the level with.
//
// (A user-initiated withdraw via request_abort() exercises the same
// forward-EndGame plumbing, but in return-to-lobby mode the server never sets its
// own world.end, so each following snapshot would re-clear the mirror's end; the
// withdraw is instead observed via GameRunResult::withdrew — see the 'q'/Esc
// tests. The timeout gives a durable server-side end that makes ended() stable
// and assertable here.)
TEST(CursesGameRuntimeLocal, server_forwarded_end_terminates_and_preserves_roster)
{
    SaveData save;
    init_test_save(save);
    const int team_before = static_cast<int>(save.team_size);
    ASSERT_EQ(team_before, 1) << "the test starts with a 1-soldier team";
    const std::string member_before = save.team_list[0]->name;

    std::string err;
    auto session = make_local_session(save, /*difficulty=*/1, &err);
    ASSERT_NE(session, nullptr) << err;
    ASSERT_FALSE(session->ended()) << "fresh session is mid-level";

    // Force the very next server tick to hit the mission-timeout safety net.
    og::sim::g_test_level_tick_limit_override = 1;
    struct OverrideGuard {
        ~OverrideGuard() { og::sim::g_test_level_tick_limit_override = 0; }
    } override_guard;

    for (int i = 0; i < 15; ++i) {
        InputState st; // input keeps the server world ticking each frame
        session->send_input(st);
        session->advance();
    }

    EXPECT_TRUE(session->ended())
        << "the server-forwarded EndGame must terminate end-detection (the bug "
           "that previously never fired)";
    EXPECT_NE(session->ending(), 0)
        << "a timed-out mission is a loss/retreat (ending != 0), never a win";

    // A non-win must not persist: the caller's team is unchanged.
    session->commit_result_to_save();
    EXPECT_EQ(static_cast<int>(save.team_size), team_before)
        << "a non-win must not wipe or grow the caller's roster";
    ASSERT_GE(static_cast<int>(save.team_size), 1);
    ASSERT_NE(save.team_list[0], nullptr);
    EXPECT_EQ(save.team_list[0]->name, member_before)
        << "the surviving member is exactly the one we entered with";
}

// A server-forwarded EndGame (here via request_abort -> party withdraw) must
// DURABLY end the session: the latched end state survives the delta snapshots
// that keep arriving afterward (which re-serialize the server world's end=0 in
// return-to-lobby mode). This is the snapshot-clobbering hazard that a
// world-stored end flag would hit; the session latches it instead.
TEST(CursesGameRuntimeLocal, server_forwarded_endgame_event_durably_ends_session)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    session->request_abort(); // party-wide withdraw -> server forwards EndGame(ending=1)

    bool ended_once = false;
    for (int i = 0; i < 25; ++i) {
        session->advance();
        if (session->ended())
            ended_once = true;
        // Once ended, it must stay ended despite further snapshots clobbering the
        // mirror world's end field back to 0.
        if (ended_once) {
            EXPECT_TRUE(session->ended()) << "end state must persist (frame " << i << ")";
        }
    }
    EXPECT_TRUE(ended_once) << "the forwarded EndGame event must end the session";
    EXPECT_NE(session->ending(), 0) << "a withdraw is reported as a non-win";
}

// [win persistence] Unit-test advance_save_after_win directly. We feed it a world
// holding one surviving team-0 Living walker with a myguy so update_guys keeps the
// roster, then assert the campaign/gold/score/completion mutations.
//
// Critical ordering detail: advance_save_after_win first calls
// sync_headless_server_save_data_from_world(), which OVERWRITES save.m_score[] and
// save.completed_levels[] from the world and sets save.scen_num from
// world.current_scenario. So the score that becomes gold, and the level that gets
// marked completed, both come from the WORLD, not from pre-set save fields.
TEST(CursesGameRuntimeWin, advance_save_after_win_advances_campaign_and_persists_team)
{
    SaveData save;
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.numplayers = 1;
    save.my_team = 0;
    og::ui::initialize_starting_team(save, {FAMILY_SOLDIER});
    const std::uint32_t cash_before = save.m_totalcash[0];

    // A world we control: a custom factory so add_ob() yields bare walkers.
    GameWorld world(0);
    world.entity_factory = [](Order, std::int32_t) { return std::make_unique<walker>(); };
    world.my_team = 0;
    world.current_scenario = 1;   // sync -> save.scen_num = 1 (the level we just won)
    world.m_score[0] = 100;       // sync -> save.m_score[0] = 100; gold gain = 2*100

    // One surviving, controlled team-0 hero carrying a guy, so update_guys keeps it.
    walker* hero = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(hero, nullptr);
    hero->set_order(Order::Living);
    hero->set_family(static_cast<std::uint8_t>(FAMILY_SOLDIER));
    hero->set_team_num(0);
    hero->set_user(0);
    {
        auto g = std::make_unique<guy>(FAMILY_SOLDIER);
        g->name = "Veteran";
        g->exp = 0;
        hero->set_owned_myguy(std::move(g));
    }

    advance_save_after_win(save, world, /*next_level=*/2);

    EXPECT_EQ(static_cast<int>(save.scen_num), 2) << "scen_num advances to next_level";
    EXPECT_TRUE(save.is_level_completed(1))
        << "the just-finished level (world.current_scenario) is marked completed";
    EXPECT_EQ(save.m_totalcash[0], cash_before + 2u * 100u)
        << "gold awarded is 2x the team score from the world";
    EXPECT_EQ(save.m_score[0], 0u) << "the per-level score is consumed";
    EXPECT_EQ(static_cast<int>(save.team_size), 1)
        << "update_guys persisted the surviving controlled hero";
    ASSERT_NE(save.team_list[0], nullptr);
    EXPECT_EQ(save.team_list[0]->name, "Veteran")
        << "the persisted member is the one that survived";
}

// next_level < 0 means "advance to the next sequential level": scen_num becomes
// old+1. Empty world is fine here — update_guys on an empty oblist just clears the
// team, which is irrelevant to the campaign-cursor assertion.
TEST(CursesGameRuntimeWin, advance_save_after_win_negative_next_level_advances_by_one)
{
    SaveData save;
    save.current_campaign = "gladiator";
    save.scen_num = 4;
    save.my_team = 0;
    og::ui::initialize_starting_team(save, {FAMILY_SOLDIER});

    GameWorld world(0);
    world.entity_factory = [](Order, std::int32_t) { return std::make_unique<walker>(); };
    world.my_team = 0;
    world.current_scenario = 4; // sync -> save.scen_num = 4 before the +1 advance

    advance_save_after_win(save, world, /*next_level=*/-1);

    EXPECT_EQ(static_cast<int>(save.scen_num), 5)
        << "a negative next_level advances scen_num to old+1";
    EXPECT_TRUE(save.is_level_completed(4))
        << "the finished level is still marked completed";
    // update_guys ran on an empty oblist, so the team is now empty (no survivors).
    EXPECT_EQ(static_cast<int>(save.team_size), 0)
        << "an empty finished world leaves no surviving team members";
}

// [difficulty affects sim] Loading the same level at a harder difficulty scales
// enemy stats. The spawn COUNT is unchanged (difficulty only re-scales the
// already-spawned enemies, never their number), so the observable signal is total
// enemy HP: difficulty 2 (200%) gives enemies far more max-HP than difficulty 0
// (50%). We read it straight from the mirror world the renderer sees.
TEST(CursesGameRuntimeLocal, harder_difficulty_scales_enemy_hp_in_the_mirror)
{
    // Sum max-HP of every non-player-team (team != 0) Living enemy in the mirror.
    auto enemy_hp_and_count = [](CursesGameSession& session) {
        float total_hp = 0.0f;
        int count = 0;
        for (const auto& up : session.mirror_world().oblist) {
            const walker* w = up.get();
            if (w && !w->dead() && w->query_order() == Order::Living &&
                w->team_num() != 0 && w->stats()) {
                total_hp += w->stats()->max_hitpoints();
                ++count;
            }
        }
        return std::pair<float, int>{total_hp, count};
    };

    SaveData easy_save;
    init_test_save(easy_save);
    std::string err;
    auto easy = make_local_session(easy_save, /*difficulty=*/0, &err);
    ASSERT_NE(easy, nullptr) << err;

    SaveData hard_save;
    init_test_save(hard_save);
    auto hard = make_local_session(hard_save, /*difficulty=*/2, &err);
    ASSERT_NE(hard, nullptr) << err;

    const auto [easy_hp, easy_count] = enemy_hp_and_count(*easy);
    const auto [hard_hp, hard_count] = enemy_hp_and_count(*hard);

    ASSERT_GT(easy_count, 0) << "level 1 should spawn enemies";
    // Difficulty rescales existing enemies, so the headcount is identical.
    EXPECT_EQ(easy_count, hard_count)
        << "difficulty changes enemy stats, not the number of enemies";
    EXPECT_GT(hard_hp, easy_hp)
        << "difficulty 2 (200%) enemies have more max-HP than easy difficulty 0 (50%); "
           "easy=" << easy_hp << " hard=" << hard_hp;
}

// [run-end routing, curses site] commit_result_to_save's loss branch is one of
// the five on_run_ended routing sites (docs/game-modes.md). Under the tower
// mount a mid-run loss must reset the ON-DISK cursor to the Gate while
// retaining best/seed — driven end-to-end through a REAL generated floor, a
// real in-process server loss (mission-timeout safety net), and the real
// commit path. A curses runtime that dropped the hook would leave the death
// floor resumable (infinite retries) with every fold-layer unit test green.
TEST(CursesGameRuntimeLocal, tower_loss_resets_disk_cursor_via_run_end_hook)
{
    // Mount/floor hygiene (tower spec §1.10): prune the generated floors and
    // put the campaign mount back on every exit path. The save0 company file
    // this test writes is NOT this test's business: the harness reaps every
    // company artifact between tests ([SAVE-R9],
    // tests/curses/curses_test_main.cpp, pinned by
    // tests/curses/test_curses_company_litter_guard.cpp).
    const std::string mounted_before = get_mounted_campaign();
    struct Restore
    {
        std::string remount;
        ~Restore()
        {
            for (int id = og::kTowerFirstFloorLevel; id <= 760; ++id)
                (void)og::data::delete_tower_floor_files(id);
            (void)unmount_campaign_package_with_error(get_mounted_campaign());
            (void)mount_campaign_package_with_error(
                remount.empty() ? "gladiator" : remount);
        }
    } restore{mounted_before};

    (void)unmount_campaign_package_with_error(mounted_before);
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error(
                  std::string(og::kTowerCampaignId)));
    ASSERT_EQ(og::mode::ProgressionKind::Tower,
              og::mode::current_progression().kind());

    // Mid-run save on floor 1 with a real generated floor and a disk
    // checkpoint carrying best/seed.
    SaveData save;
    save.current_campaign = std::string(og::kTowerCampaignId);
    save.scen_num = static_cast<short>(og::kTowerFirstFloorLevel);
    save.numplayers = 1;
    save.my_team = 0;
    save.tower_run_seed = 99u;
    save.tower_best_floor = 1;
    og::ui::initialize_starting_team(save, {FAMILY_SOLDIER});
    og::mode::current_progression().ensure_level_available(save);
    ASSERT_TRUE(og::data::tower_floor_files_exist(og::kTowerFirstFloorLevel));
    ASSERT_TRUE(save.save("save0"));

    std::string err;
    auto session = make_local_session(save, /*difficulty=*/1, &err);
    ASSERT_NE(session, nullptr) << "tower floor must load headlessly: " << err;

    // A genuine server-authoritative loss: the mission-tick safety net.
    og::sim::g_test_level_tick_limit_override = 1;
    struct OverrideGuard {
        ~OverrideGuard() { og::sim::g_test_level_tick_limit_override = 0; }
    } override_guard;
    for (int i = 0; i < 15; ++i) {
        InputState st;
        session->send_input(st);
        session->advance();
    }
    ASSERT_TRUE(session->ended());
    ASSERT_NE(session->ending(), 0) << "the timeout is a loss, never a win";

    session->commit_result_to_save();

    // The loss branch routed on_run_ended on the server save: disk cursor
    // reset to the Gate, best/seed retained (the field-merge D10 write).
    SaveData disk;
    ASSERT_TRUE(disk.load("save0"));
    EXPECT_EQ(static_cast<short>(og::kTowerGateLevel), disk.scen_num)
        << "a relaunch must not resume the death floor";
    EXPECT_EQ(1, disk.tower_best_floor) << "best survives the loss";
    EXPECT_EQ(99u, disk.tower_run_seed) << "seed survives (shareable)";
    EXPECT_EQ(static_cast<short>(og::kTowerFirstFloorLevel), save.scen_num)
        << "the caller's save is otherwise untouched on a loss";
    EXPECT_EQ(static_cast<int>(save.team_size), 1)
        << "losses persist nothing else: the roster the player entered with";
}

// --- R8: a solo curses WIN through the public input path -----------------
//
// The classic level end needs no seam: a level with no hostile Living and an
// EXIT pad holds open (level_done == 1) until a player-controlled walker
// steps onto the pad, whose Lua rule (core:exit on_eat) raises the server's
// exit prompt; answering 'y' ends the level as a win (ending 0, next level =
// the exit's destination). The level is FIXTURE CONTENT authored with the
// product's own writers -- the mapgen builders' start marker and exit
// (og::mapgen::place_start / place_exit, the tower generator's calls) and
// og::data::save_level_to_user_dir, the tower floor writer -- and it loads
// through the ordinary user-path fall-through of the mounted campaign.
namespace {

// Removes an authored user-dir level on every exit path.
struct AuthoredUserLevel
{
    int id;
    ~AuthoredUserLevel() { (void)og::data::delete_tower_floor_files(id); }
};

constexpr int kAuthoredStartTileX = 6;
constexpr int kAuthoredStartTileY = 10;
constexpr int kAuthoredExitTileX = 10; // four tiles right of the start

// A foe-less grass level with one team-0 start marker and, optionally, an
// exit pad due right of it naming `exit_destination`.
bool author_foeless_user_level(int id, bool with_exit, int exit_destination,
                               const char* title)
{
    GameWorld authored(static_cast<std::uint32_t>(id));
    headless_level_data_hooks().wire_world_entity_services(&authored, nullptr);
    authored.create_new_grid();
    authored.title = title;
    og::mapgen::place_start(authored, 0, kAuthoredStartTileX,
                            kAuthoredStartTileY);
    if (with_exit)
        og::mapgen::place_exit(authored, 0, kAuthoredExitTileX,
                               kAuthoredStartTileY, exit_destination);
    og::data::LevelFileMetadata metadata; // grid defaults to scen{id:04}
    og::data::LevelFileIoError error = og::data::LevelFileIoError::None;
    const bool written =
        og::data::save_level_to_user_dir(authored, id, metadata, &error);
    authored.delete_objects();
    return written && error == og::data::LevelFileIoError::None;
}

} // namespace

// Rule: walking the avatar onto a clear level's exit and answering the
// prompt 'y' is a WIN that the local session folds into the caller's save:
// the level is marked completed and the cursor moves to the exit's
// destination. Keys go in through run_level_loop's public input (a held
// 'd', then 'y' once the server's prompt is up), one bounded frame
// per call.
TEST(CursesGameRuntimeLocal, solo_exit_win_through_public_keys_folds_into_save)
{
    constexpr int kLevel = 9999;
    constexpr int kDestination = 1;
    AuthoredUserLevel files{kLevel};
    ASSERT_TRUE(author_foeless_user_level(kLevel, /*with_exit=*/true,
                                          kDestination, "CURSES EXIT"));

    SaveData save;
    init_test_save(save);
    save.scen_num = static_cast<short>(kLevel);
    ASSERT_FALSE(save.is_level_completed(kLevel));

    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;
    ASSERT_EQ(kLevel, session->mirror_world().id)
        << "the authored user-dir level must load, not a fallback";

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    // Player 1's default MoveRight binding is 'd' (WASD, input_state.cpp);
    // a press holds until its release.
    term.push_char(U'd');

    const LevelLoopOptions one_frame{.max_frames = 1,
                                     .no_pacing = true,
                                     .render = false};
    GameRunResult result;
    std::string prompt;
    int frames = 0;
    for (; frames < 400 && !result.ended; ++frames) {
        if (prompt.empty() && session->exit_prompt_pending()) {
            prompt = session->exit_prompt_text();
            term.push_char(U'y'); // answered at the top of the next frame
        }
        result = run_level_loop(*session, term, clock, input, renderer,
                                one_frame);
    }

    EXPECT_EQ("Exit to SOUTH OF TALWOOD (BEGINNING)?", prompt)
        << "stepping onto the exit raises the server's exit prompt";
    ASSERT_TRUE(result.ended) << "no level end within " << frames << " frames";
    EXPECT_EQ(0, result.ending) << "an accepted exit is a win";
    EXPECT_EQ(kDestination, result.next_level);
    EXPECT_TRUE(save.is_level_completed(kLevel))
        << "the win must be folded into the caller's save";
    EXPECT_EQ(kDestination, static_cast<int>(save.scen_num))
        << "the campaign cursor follows the exit";
}

// R3: with the finished save/world pair supplied, the verdict carries the
// MOUNTED mode's results summary, space-joined -- the same line the SDL
// results screen centres under the scoreboard (results_screen.cpp's
// mode_summary_drawn). The tower's line names the floor the world IS
// (world.id - 700) and the post-fold best; Classic adds nothing; the Gate
// adds nothing; and a caller that passes no pair keeps the bare verdict.
TEST(CursesGameRuntimeVerdict, mission_verdict_line_appends_the_mounted_mode_summary)
{
    MountRestore mount_restore;
    GameRunResult win;
    win.ended = true;
    win.ending = 0;
    SaveData save;
    save.tower_best_floor = 2;
    GameWorld world(0);
    world.id = og::kTowerFirstFloorLevel;

    ASSERT_EQ(og::mode::ProgressionKind::Classic,
              og::mode::current_progression().kind())
        << "the harness default mount is a classic campaign";
    EXPECT_EQ("Victory!", mission_verdict_line(win, &save, &world))
        << "Classic has no results summary to append";

    (void)unmount_campaign_package_with_error(get_mounted_campaign());
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error(
                  std::string(og::kTowerCampaignId)));
    ASSERT_EQ(og::mode::ProgressionKind::Tower,
              og::mode::current_progression().kind());

    EXPECT_EQ("Victory! Floor 1 conquered - best 2",
              mission_verdict_line(win, &save, &world));

    // B29: a tower LOSS must not read like a win. The summary names the
    // floor the climb fell on (format_tower_loss's wording) -- the win line
    // above is the positive control that the win shape is unchanged.
    GameRunResult loss;
    loss.ended = true;
    loss.ending = 1;
    EXPECT_EQ("Defeat. Fell on Floor 1 - best 2",
              mission_verdict_line(loss, &save, &world))
        << "a tower loss summary must not claim the floor was conquered";
    EXPECT_EQ("Victory!", mission_verdict_line(win))
        << "no pair, no summary: legacy callers are unchanged";

    world.id = og::kTowerGateLevel;
    EXPECT_EQ("Victory!", mission_verdict_line(win, &save, &world))
        << "the Gate is not a floor; the tower adds nothing there";

    EXPECT_TRUE(mount_restore.restore());
}

namespace {

// Forwards to a real local session and keeps every InputState the level loop
// sends, so a test can read what the loop's sampler produced.
class RecordingSession : public CursesGameSession
{
public:
    explicit RecordingSession(std::unique_ptr<CursesGameSession> inner)
        : inner_(std::move(inner))
    {
    }
    std::vector<InputState> sent;

    void send_input(const InputState& input) override
    {
        sent.push_back(input);
        inner_->send_input(input);
    }
    // Every advance() is counted and can be watched (on_advance runs first).
    int advances = 0;
    std::function<void()> on_advance;
    void advance() override
    {
        ++advances;
        if (on_advance)
            on_advance();
        inner_->advance();
    }
    GameWorld& mirror_world() override { return inner_->mirror_world(); }
    // Set: the loop sees control move to another body (a teammate after a
    // death) while the real session goes on as before.
    std::optional<std::uint32_t> followed_override;
    std::uint32_t followed_entity_id() const override
    {
        return followed_override.value_or(inner_->followed_entity_id());
    }
    bool follow_engaged() const override { return inner_->follow_engaged(); }
    std::uint32_t next_input_tick() const override
    {
        return inner_->next_input_tick();
    }
    bool ended() const override { return inner_->ended(); }
    int ending() const override { return inner_->ending(); }
    int next_level() const override { return inner_->next_level(); }
    void request_abort() override
    {
        ++aborts;
        inner_->request_abort();
    }
    std::vector<std::string> drain_messages() override
    {
        return inner_->drain_messages();
    }
    // The PAUSED menu's calls, in order ('P' request, 'R' response, 'B' a
    // belt change), forwarded to the real session.
    std::string pause_calls;
    int aborts = 0;
    std::vector<og::sim::belt::Bytes> belts_sent;
    void request_pause() override
    {
        pause_calls += 'P';
        inner_->request_pause();
    }
    void send_pause_response() override
    {
        pause_calls += 'R';
        inner_->send_pause_response();
    }
    void set_belt(const og::sim::belt::Bytes& belt) override
    {
        pause_calls += 'B';
        belts_sent.push_back(belt);
        inner_->set_belt(belt);
    }
    CursesGameSession& inner() { return *inner_; }

private:
    std::unique_ptr<CursesGameSession> inner_;
};

// The curses player-1 belt keys: SPEC 1/2/3 on 1/2/3, SHIFTER on LeftShift.
// CursesInput only borrows its key table (a std::span), so the table is a
// static that outlives every input built from it; a local array here would
// leave the returned input reading a dead stack frame.
CursesInput belt_keys_input()
{
    static const std::array<int, NUM_KEYS> keys = [] {
        std::array<int, NUM_KEYS> table{};
        table[KEY_SPECIAL] = KEYCODE_1;
        table[KEY_SPEC2] = KEYCODE_2;
        table[KEY_SPEC3] = KEYCODE_3;
        table[KEY_SHIFTER] = KEYCODE_LSHIFT;
        return table;
    }();
    return CursesInput(keys);
}

} // namespace

// New Ability Select through the curses level loop: the loop samples the SPEC
// keys against the followed walker's belt (followed_belt), so a SPEC 2 press
// sends the guy's slot-2 entry as the belt byte. Without the belt the setting-on
// fold treats SPEC 2 as inert and the byte stays 0.
TEST(CursesGameRuntimeLocal, spec2_press_in_the_level_loop_sends_the_belt_entry)
{
    ScopedAbilitySelect on(true);
    SaveData save;
    init_test_save(save);
    for (auto& member : save.team_list) {
        if (member) {
            member->upgrade_to_level(13);
            member->belt = {0x00, og::sim::belt::encode({3, false}),
                            og::sim::belt::kEmptyByte, 0x00, 0x0A, 0x05};
        }
    }
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input = belt_keys_input();
    CursesRenderer renderer;
    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = false;
    run_level_loop(session, term, clock, input, renderer, opt);
    ASSERT_NE(0u, session.followed_entity_id()) << "the soldier is followed";

    session.sent.clear();
    term.push_char(U'2');
    run_level_loop(session, term, clock, input, renderer, opt);
    ASSERT_FALSE(session.sent.empty());
    EXPECT_EQ(og::sim::belt::encode({3, false}), session.sent.front().players[0].belt_cast)
        << "SPEC 2 must send the belt's slot-2 entry (WHIRLWIND, slot 3)";
}

// Holding SHIFTER in the level loop shows the SHIFTER row of the key list
// (S1..S3) on the status line; released, the plain row (1..3).
TEST(CursesGameRuntimeLocal, held_shifter_in_the_level_loop_shows_the_shift_row)
{
    ScopedAbilitySelect on(true);
    SaveData save;
    init_test_save(save);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;

    HeadlessTerminal term(30, 140);
    FakeClock clock;
    CursesInput input = belt_keys_input();
    CursesRenderer renderer;
    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = true;
    run_level_loop(*session, term, clock, input, renderer, opt);
    EXPECT_NE(term.text_row(1).find("1:CHARGE"), std::string::npos)
        << "the plain row first; got: " << term.text_row(1);
    EXPECT_EQ(term.text_row(1).find("S1:"), std::string::npos) << term.text_row(1);

    term.push_special(KeyCode::LeftShift);
    run_level_loop(*session, term, clock, input, renderer, opt);
    EXPECT_NE(term.text_row(1).find("S1:"), std::string::npos)
        << "SHIFTER held shows the S1..S3 row; got: " << term.text_row(1);

    term.push_special_release(KeyCode::LeftShift);
    run_level_loop(*session, term, clock, input, renderer, opt);
    EXPECT_EQ(term.text_row(1).find("S1:"), std::string::npos)
        << "released, the plain row again; got: " << term.text_row(1);
}

// --- The in-game PAUSED menu (Esc; #376 ABILITIES, #388 KEYS) --------------

namespace {

// Runs a few frames with no keys so the mirror follows the soldier, then
// returns the opt the menu tests use.
LevelLoopOptions settle(CursesGameSession& session, HeadlessTerminal& term,
                        FakeClock& clock, CursesInput& input,
                        CursesRenderer& renderer)
{
    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = false;
    run_level_loop(session, term, clock, input, renderer, opt);
    return opt;
}

} // namespace

// Esc, then R: the menu asks for the pause once and answers it on the way
// out; the mission goes on.
TEST(CursesGameRuntimeLocal, escape_then_r_resumes_the_mission)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);

    term.push_special(KeyCode::Escape);
    term.push_char(U'r');
    opt.max_frames = 10;
    const GameRunResult result =
        run_level_loop(session, term, clock, input, renderer, opt);
    EXPECT_FALSE(result.withdrew) << "R resumes; it does not withdraw";
    EXPECT_FALSE(result.ended);
    EXPECT_EQ(0, session.aborts);
    EXPECT_EQ("PR", session.pause_calls)
        << "one pause request when the menu opens, one response when it closes";
    EXPECT_FALSE(session.mirror_world().paused)
        << "the world runs again after the menu";

    // Esc, then Q: the same pair, then the withdraw.
    session.pause_calls.clear();
    term.push_special(KeyCode::Escape);
    term.push_char(U'Q');
    const GameRunResult quit =
        run_level_loop(session, term, clock, input, renderer, opt);
    EXPECT_TRUE(quit.withdrew);
    EXPECT_EQ(1, session.aborts);
    EXPECT_EQ("PR", session.pause_calls);
}

// Esc, A: the ABILITIES page over the soldier the player drives; 'c' empties
// key 1, Esc leaves the page with the edit, R resumes. The in-process
// SERVER's guy takes the layout.
//
// RED (planted): the menu forgets to send the edited layout.
TEST(CursesGameRuntimeLocal, escape_then_a_edits_the_driven_heros_layout_on_the_server)
{
    ScopedAbilitySelect on(true);
    SaveData save;
    init_test_save(save);
    for (auto& member : save.team_list)
        if (member)
            member->upgrade_to_level(13);
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 100);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);
    const std::uint32_t followed = session.followed_entity_id();
    ASSERT_NE(0u, followed) << "the soldier is followed";
    const walker* const mirror_body =
        session.mirror_world().find_by_id(followed);
    ASSERT_NE(nullptr, mirror_body);
    ASSERT_NE(nullptr, mirror_body->myguy) << "the soldier has a guy";
    const GameWorld* const server =
        curses_game_runtime_testing_local_server_world(session.inner());
    ASSERT_NE(nullptr, server);
    const walker* const body = server->find_by_id(followed);
    ASSERT_NE(nullptr, body);
    ASSERT_NE(nullptr, body->myguy);
    const og::sim::belt::Bytes before = body->myguy->belt;
    ASSERT_NE(og::sim::belt::kEmptyByte, before[0]);

    term.push_special(KeyCode::Escape);
    term.push_char(U'a');
    term.push_char(U'c');                // empty key 1 (the cursor's row)
    term.push_special(KeyCode::Escape);  // done: back to the menu
    term.push_char(U'r');
    opt.max_frames = 3;
    const GameRunResult result =
        run_level_loop(session, term, clock, input, renderer, opt);
    EXPECT_FALSE(result.withdrew);
    EXPECT_EQ("PBR", session.pause_calls);
    ASSERT_EQ(1u, session.belts_sent.size());
    EXPECT_EQ(og::sim::belt::kEmptyByte, session.belts_sent.front()[0]);

    const walker* const after = server->find_by_id(followed);
    ASSERT_NE(nullptr, after);
    ASSERT_NE(nullptr, after->myguy);
    EXPECT_EQ(og::sim::belt::kEmptyByte, after->myguy->belt[0])
        << "the server's guy takes the layout";
    for (std::size_t slot = 1; slot < before.size(); ++slot)
        EXPECT_EQ(before[slot], after->myguy->belt[slot]) << "slot " << slot;
}

// The ABILITIES and KEYS pages are opened over a running mission: while
// either waits for a key the session keeps advancing (a networked host keeps
// serving its joiners, a joiner keeps its link) and the pause is asked for
// again every 20 s. The clock jumps 25 s inside the ABILITIES page: the
// keep-alive goes out from there.
//
// RED (planted): the pages wait on a blocking poll with no idle tick.
TEST(CursesGameRuntimeLocal, escape_pages_keep_the_session_advancing_and_the_pause_alive)
{
    ScopedAbilitySelect on(true);
    SaveData save;
    init_test_save(save);
    for (auto& member : save.team_list)
        if (member)
            member->upgrade_to_level(13);
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 100);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);
    ASSERT_NE(0u, session.followed_entity_id());

    // Seven keys. The menu line reads 'a' (6 left before it), 'k' (3) and
    // 'r' (1); the ABILITIES page reads 'c' (5) and its Esc (4); the KEYS
    // page reads 'x' (2).
    term.push_special(KeyCode::Escape);
    term.push_char(U'a');
    term.push_char(U'c');
    term.push_special(KeyCode::Escape);
    term.push_char(U'k');
    term.push_char(U'x');
    term.push_char(U'r');
    int abilities_page_advances = 0;
    int keys_page_advances = 0;
    bool jumped = false;
    session.on_advance = [&] {
        const std::size_t left = term.keys_left();
        if (left == 5 || left == 4)
            ++abilities_page_advances;
        if (left == 2)
            ++keys_page_advances;
        if (left == 5 && !jumped) {
            clock.advance(25'000);
            jumped = true;
        }
    };
    opt.max_frames = 1;
    run_level_loop(session, term, clock, input, renderer, opt);
    session.on_advance = nullptr;
    EXPECT_TRUE(term.input_exhausted());
    EXPECT_GT(abilities_page_advances, 0)
        << "the ABILITIES page advances the session while it waits";
    EXPECT_GT(keys_page_advances, 0)
        << "the KEYS page advances the session while it waits";
    EXPECT_EQ("PPBR", session.pause_calls)
        << "the pause, its keep-alive from inside the page 25 s on, the "
           "edit, the response";
}

// Esc, A: while the page is open control moves to another body (the
// session advanced; a teammate took over after a death). The layout was
// edited for the first body, so nothing is sent.
//
// RED (planted): the page's result is sent without asking whether the body
// it was edited for is still the one driven.
TEST(CursesGameRuntimeLocal, escape_then_a_sends_nothing_when_control_moves_to_another_body)
{
    ScopedAbilitySelect on(true);
    SaveData save;
    init_test_save(save);
    for (auto& member : save.team_list)
        if (member)
            member->upgrade_to_level(13);
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 100);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);
    const std::uint32_t followed = session.followed_entity_id();
    ASSERT_NE(0u, followed);

    term.push_special(KeyCode::Escape);
    term.push_char(U'a');
    term.push_char(U'c');                // empty key 1
    term.push_special(KeyCode::Escape);  // done
    term.push_char(U'r');
    session.on_advance = [&] {
        if (term.keys_left() == 2)  // inside the page, after the edit
            session.followed_override = followed + 1;
    };
    opt.max_frames = 1;
    run_level_loop(session, term, clock, input, renderer, opt);
    session.on_advance = nullptr;
    ASSERT_TRUE(session.followed_override.has_value())
        << "control moved while the page was open";
    EXPECT_TRUE(session.belts_sent.empty())
        << "the edit was for a body the player no longer drives";
    EXPECT_EQ("PR", session.pause_calls);
}

// Esc, A with the setting off: no page, a line in the message log; Esc, K:
// the KEYS page; any key leaves it.
TEST(CursesGameRuntimeLocal, escape_then_k_shows_the_keys_and_a_needs_the_setting)
{
    SaveData save;
    init_test_save(save);
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));

    HeadlessTerminal term(30, 100);
    FakeClock clock;
    CursesInput input = belt_keys_input();
    CursesRenderer renderer;
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);

    {
        ScopedAbilitySelect off(false);
        term.push_special(KeyCode::Escape);
        term.push_char(U'a');
        term.push_char(U'r');
        run_level_loop(session, term, clock, input, renderer, opt);
        EXPECT_EQ("PR", session.pause_calls) << "no page, nothing sent";
    }

    ScopedAbilitySelect on(true);
    session.pause_calls.clear();
    term.push_special(KeyCode::Escape);
    term.push_char(U'k');
    term.push_char(U'x');  // leaves the KEYS page
    // The page is the last thing drawn before the key that leaves it: stop
    // there by letting the menu run out of input (no_pacing resumes).
    run_level_loop(session, term, clock, input, renderer, opt);
    EXPECT_EQ("PR", session.pause_calls);
    bool saw_spec1 = false;
    for (int row = 0; row < term.rows(); ++row)
        if (term.text_row(row).find("SPEC 1: 1") != std::string::npos)
            saw_spec1 = true;
    EXPECT_TRUE(saw_spec1) << "the KEYS page lists SPEC 1 on the 1 key";
}

// --- The Game Settings answer and the next mission (#398) ------------------

namespace {

// The curses Game Settings page, answered as a player would: keep the save
// slot, the seed, New Specials and Gameplay Fixes, then type `value` over
// the prefilled New Ability Select answer.
void answer_ability_select_prompt(const std::string& value)
{
    HeadlessTerminal term(40, 100);
    FakeClock clock;
    og::ui::TextPickerConfig config;
    CursesPickerOptions options;
    {
        // The client lives in this block only: its destructor clears the
        // campaign providers that borrow its save, before a mission starts.
        CursesPickerClient client{term, clock, config, options};
        for (int i = 0; i < 4; ++i)  // keep slot, seed, specials, fixes
            term.push_special(KeyCode::Enter);
        const std::string prefilled =
            og::ui::ability_select_pref(cfg) ? "on" : "off";
        for (std::size_t i = 0; i < prefilled.size(); ++i)
            term.push_special(KeyCode::Backspace);
        term.push_string(value);
        term.push_special(KeyCode::Enter);
        client.show_options();
    }
    ASSERT_TRUE(term.input_exhausted()) << term.dump();
}

bool any_row_has(const HeadlessTerminal& term, std::string_view text)
{
    for (int row = 0; row < term.rows(); ++row)
        if (term.text_row(row).find(text) != std::string::npos)
            return true;
    return false;
}

// The mission after the answer, with one soldier at level 13 whose layout
// is key 1 = the class default (CHARGE), key 2 = WHIRLWIND (slot 3), key 3
// empty. With the setting `on`: the status line lists the three keys, KEYS
// shows the SPEC rows, ABILITIES opens and edits the layout, and key 2 casts
// WHIRLWIND. Off: the status line names the selected special, KEYS shows the
// classic rows, ABILITIES is refused, and key 2 switches the special.
void expect_next_mission_follows(bool on)
{
    namespace belt = og::sim::belt;
    SaveData save;
    init_test_save(save);
    for (auto& member : save.team_list) {
        if (member) {
            member->upgrade_to_level(13);
            member->belt = {0x00, belt::encode({3, false}), belt::kEmptyByte,
                            0x00, 0x0A, 0x05};
        }
    }
    std::string err;
    auto inner = make_local_session(save, 1, &err);
    ASSERT_NE(inner, nullptr) << err;
    RecordingSession session(std::move(inner));
    FakeClock clock;
    CursesInput input = belt_keys_input();
    CursesRenderer renderer;

    // 1. The copy the keys, the status line and the PAUSED menu read.
    EXPECT_EQ(on, og::input::ability_select_on());

    // 2. The status line.
    {
        HeadlessTerminal term(30, 140);
        LevelLoopOptions opt;
        opt.max_frames = 3;
        opt.no_pacing = true;
        opt.render = true;
        run_level_loop(session, term, clock, input, renderer, opt);
        ASSERT_NE(0u, session.followed_entity_id()) << "the soldier is followed";
        const std::string row = term.text_row(1);
        if (on) {
            EXPECT_NE(std::string::npos, row.find("1:CHARGE 2:WHIRLWIND 3:--"))
                << "the three keys of the layout; got: " << row;
            EXPECT_EQ(std::string::npos, row.find("Sp:")) << row;
        } else {
            EXPECT_NE(std::string::npos, row.find("Sp:CHARGE"))
                << "the selected special; got: " << row;
            EXPECT_EQ(std::string::npos, row.find("2:WHIRLWIND")) << row;
        }
    }

    // The PAUSED menu and the keys draw on a terminal of their own, with no
    // world frames on it, so the KEYS page is the only thing to read.
    HeadlessTerminal term(30, 100);
    LevelLoopOptions opt = settle(session, term, clock, input, renderer);

    // 3. Esc, K: the KEYS page.
    session.pause_calls.clear();
    session.belts_sent.clear();
    term.push_special(KeyCode::Escape);
    term.push_char(U'k');
    term.push_char(U'x');  // leaves the KEYS page
    run_level_loop(session, term, clock, input, renderer, opt);
    EXPECT_EQ("PR", session.pause_calls);
    if (on) {
        EXPECT_TRUE(any_row_has(term, "SPEC 1: 1")) << term.dump();
        EXPECT_TRUE(any_row_has(term, "SPEC 2: 2")) << term.dump();
        EXPECT_FALSE(any_row_has(term, "SPECIAL: 1")) << term.dump();
    } else {
        EXPECT_TRUE(any_row_has(term, "SPECIAL: 1")) << term.dump();
        EXPECT_TRUE(any_row_has(term, "SPEC SW: 2")) << term.dump();
        EXPECT_FALSE(any_row_has(term, "SPEC 1:")) << term.dump();
    }

    // 4. Esc, A: the ABILITIES page, or the refusal.
    session.pause_calls.clear();
    session.belts_sent.clear();
    const std::string refusal =
        "Abilities need New Ability Select (Game Settings).";
    term.push_special(KeyCode::Escape);
    term.push_char(U'a');
    if (on) {
        term.push_char(U'c');                // empty key 1
        term.push_special(KeyCode::Escape);  // done: back to the menu
        term.push_char(U'r');
    }
    // Off: the menu resumes when the input runs out (no_pacing).
    run_level_loop(session, term, clock, input, renderer, opt);
    const auto& messages = renderer.log();
    const bool refused = std::find(messages.begin(), messages.end(), refusal) !=
                         messages.end();
    if (on) {
        EXPECT_EQ("PBR", session.pause_calls);
        ASSERT_EQ(1u, session.belts_sent.size());
        EXPECT_EQ(belt::kEmptyByte, session.belts_sent[0][0]);
        EXPECT_EQ(belt::encode({3, false}), session.belts_sent[0][1])
            << "the edit leaves key 2 alone";
        EXPECT_FALSE(refused);
    } else {
        EXPECT_EQ("PR", session.pause_calls) << "no page, nothing sent";
        EXPECT_TRUE(session.belts_sent.empty());
        EXPECT_TRUE(refused) << "the log names the setting the page needs";
    }

    // 5. Key 2.
    session.pause_calls.clear();
    session.belts_sent.clear();
    session.sent.clear();
    term.push_char(U'2');
    run_level_loop(session, term, clock, input, renderer, opt);
    ASSERT_FALSE(session.sent.empty());
    const PlayerInput& p = session.sent.front().players[0];
    if (on) {
        EXPECT_EQ(belt::encode({3, false}), p.belt_cast)
            << "key 2 casts the layout's key-2 entry (WHIRLWIND, slot 3)";
    } else {
        EXPECT_TRUE(p.was_pressed(InputAction::SwitchSpecial))
            << "key 2 switches the special";
        EXPECT_FALSE(p.is_held(InputAction::Special));
        EXPECT_EQ(0, p.belt_cast);
    }
}

} // namespace

// #398: the Game Settings answer reaches the keys, the status line and the
// PAUSED menu's ABILITIES and KEYS entries in the next mission, with no
// restart. Before the fix the answer only changed cfg, and they kept reading
// the copy taken at start.
TEST(CursesGameRuntimeLocal, game_settings_ability_select_off_reaches_the_next_mission_at_once)
{
    og::test::ScopedSettingsFile settings_file; // the page saves (#525)
    ASSERT_TRUE(settings_file.ready());
    ScopedAbilitySelect start(true);
    ASSERT_NO_FATAL_FAILURE(answer_ability_select_prompt("off"));
    EXPECT_EQ("off", cfg.get_setting("effects", "new_ability_select"));
    ASSERT_NO_FATAL_FAILURE(expect_next_mission_follows(false));
}

TEST(CursesGameRuntimeLocal, game_settings_ability_select_on_reaches_the_next_mission_at_once)
{
    og::test::ScopedSettingsFile settings_file; // the page saves (#525)
    ASSERT_TRUE(settings_file.ready());
    ScopedAbilitySelect start(false);
    ASSERT_NO_FATAL_FAILURE(answer_ability_select_prompt("on"));
    EXPECT_EQ("on", cfg.get_setting("effects", "new_ability_select"));
    ASSERT_NO_FATAL_FAILURE(expect_next_mission_follows(true));
}

// A local game of a mission follows its hero into an interior level. The
// player's input walks the hero onto the entry level's up stair; from then on
// the client draws the level above (its down stair where the hero arrived,
// the label of the top of the stack) and the player's input moves the hero
// there.
// Break: the renderer drawing the entry level's tiles whatever level holds
// the followed hero (the up stair is drawn where the down stair stands).
TEST(CursesGameRuntimeLocal, a_hero_up_the_stair_is_drawn_and_driven_in_the_level_above)
{
    using namespace og::test::mission_play;
    MountRestore mount_restore;
    ASSERT_EQ(CampaignPackageIoError::None, mount_campaign_package_with_error("gladiator"));
    ScopedPlayMount files;
    ASSERT_TRUE(files.mounted());
    ASSERT_TRUE(write_play_mission());

    SaveData save;
    init_test_save(save);
    save.scen_num = static_cast<short>(kEntry);
    save.current_levels["gladiator"] = static_cast<short>(kEntry);
    std::string err;
    auto session = make_local_session(save, 1, &err);
    ASSERT_NE(session, nullptr) << err;
    GameWorld& mirror = session->mirror_world();
    ASSERT_EQ(4, og::mission::level_count(mirror));
    GameWorld* const above = og::mission::level_by_id(mirror, kAbove);
    ASSERT_NE(nullptr, above);
    const std::uint32_t id = session->followed_entity_id();
    ASSERT_NE(0u, id);

    const auto centre_cell = [](const walker& w) {
        return std::pair<int, int>{(w.xpos() + w.sizex() / 2) / GRID_SIZE,
                                   (w.ypos() + w.sizey() / 2) / GRID_SIZE};
    };
    const auto step = [&session](InputAction dir, bool first) {
        InputState st;
        st.players[0].held[held(dir)] = true;
        st.players[0].pressed[held(dir)] = first;
        session->send_input(st);
        session->advance();
    };
    int frames = 0;
    InputAction last = InputAction::MoveUp;
    while (frames < 600)
    {
        const walker* const hero = og::mission::find_by_id(mirror, id);
        ASSERT_NE(nullptr, hero) << "the hero left the mirror at frame " << frames;
        if (og::mission::level_of(*hero) == above)
            break;
        const auto [cx, cy] = centre_cell(*hero);
        const InputAction dir = cy < kStairUpY ? InputAction::MoveDown : InputAction::MoveRight;
        ASSERT_LE(cx, kStairUpX) << "walked past the stair";
        step(dir, dir != last);
        last = dir;
        ++frames;
    }
    const walker* hero = og::mission::find_by_id(mirror, id);
    ASSERT_NE(nullptr, hero);
    ASSERT_EQ(above, og::mission::level_of(*hero)) << "after " << frames << " frames";
    EXPECT_EQ(id, session->followed_entity_id()) << "the client follows the hero up";

    // The player's input moves the hero in the level above, off the stair.
    const int arrived_x = hero->xpos();
    for (int i = 0; i < 60 && hero->xpos() < (kStairUpX + 2) * GRID_SIZE; ++i)
    {
        step(InputAction::MoveRight, i == 0);
        hero = og::mission::find_by_id(mirror, id);
        ASSERT_NE(nullptr, hero);
    }
    ASSERT_EQ(above, og::mission::level_of(*hero));
    ASSERT_GE(hero->xpos(), (kStairUpX + 2) * GRID_SIZE) << "from x " << arrived_x;

    HeadlessTerminal term(21, 60);
    term.set_unicode(false);
    CursesRenderer renderer;
    renderer.draw(term, mirror, session->followed_entity_id());
    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int stair_row = vp_top + vp_h / 2 + (kStairUpY - hero->ypos() / GRID_SIZE);
    const int stair_col = 60 / 2 + (kStairUpX - hero->xpos() / GRID_SIZE);
    EXPECT_EQ(U'@', term.char_at(vp_top + vp_h / 2, 60 / 2)) << term.dump();
    EXPECT_EQ(U'>', term.char_at(stair_row, stair_col))
        << "the level above's down stair, not the entry level's up stair\n" << term.dump();
    EXPECT_NE(term.text_row(1).find("FLR: 3/3"), std::string::npos) << term.text_row(1);
}
