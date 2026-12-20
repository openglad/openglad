/* Tests for CursesNetwork (host/join lobby + networked sessions).
 *
 * Real WebSocket loopback in a single-process test is flaky, so the whole flow
 * is exercised over an InProcessTransport with no real sockets, exactly as the
 * production code allows (the lobby + sessions are transport-agnostic). One
 * in-process server hosts a LobbyServer (owned by the host lobby) plus two client
 * transports off it — one loopback for the host's own player-0 display, one for
 * the joiner (player 1). The handshake is driven to a start, then the host's
 * authoritative GameServer + co-located mirror GameClient and the joiner's mirror
 * GameClient are advanced together (server.step + both clients poll, swapping the
 * gameplay context per world like LocalCursesSession). Convergence is asserted by
 * comparing both mirror worlds' entity ids/positions against the authoritative
 * server world.
 *
 * These mirror the existing engine net tests (tests/test_network_fixture.h) but
 * route through the ncurses client's own session/lobby construction.
 */
#include "fake_clock.h"
#include <gtest/gtest.h>

#include <openglad/platform/curses/curses_network.h>
#include <openglad/platform/curses/curses_game_runtime.h>
#include <openglad/platform/curses/curses_input.h>
#include <openglad/platform/curses/curses_renderer.h>
#include "headless_terminal.h"
#include <openglad/platform/curses/clock.h>

#include <openglad/core/constants.h>
#include <openglad/gameplay/families/belt.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/lobby_server.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mode/mode_state.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/gameplay/sim_control_policy.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/platform/net_transport_websocket_client.h>
#include <openglad/resources/company.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>
#include <openglad/server/headless_tick_interval.h>

#include "curses_mount_restore.h"
#include "transcript_capture.h"
#include "test_match_seed.h"
#include "test_ability_select_scope.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef OPENGLAD_SERVER_TEST_EXECUTABLE
#define OPENGLAD_SERVER_TEST_EXECUTABLE "openglad_server"
#endif

using namespace og::curses;

// Test-only construction hooks exported from curses_network.cpp. They let a
// single-process test drive the full host+join flow over an injected
// InProcessTransport (no real sockets). Not part of the public header.
namespace og::curses {
std::unique_ptr<CursesLobby> make_host_lobby_over_transport_for_testing(
    SaveData& save, int difficulty,
    std::shared_ptr<og::sim::ITransport> combined_transport,
    std::shared_ptr<og::sim::InProcessTransport> host_client_transport,
    std::uint32_t pinned_match_seed = 0);
std::unique_ptr<CursesLobby> make_join_lobby_over_transport_for_testing(
    SaveData& save, int difficulty,
    std::shared_ptr<og::sim::ITransport> transport,
    og::sim::PeerId server_peer_id);
int curses_network_testing_exercise_internal_helpers();
short curses_network_testing_networked_win_cursor(short finished,
                                                  int next_level);
std::string curses_network_testing_session_build_failure(bool host,
                                                        const char* campaign,
                                                        bool* restored_out);
og::sim::LobbySaveDataEquivalent
curses_network_testing_build_join_save_equivalent(
    const og::sim::LobbyState& state);
int curses_network_testing_force_server_win(CursesGameSession& session,
                                            std::uint32_t pinned_team0_score);
int curses_network_testing_clear_server_team(CursesGameSession& session,
                                             short team);
GameWorld* curses_network_testing_server_world(CursesGameSession& session);
bool curses_network_testing_set_server_clock(
    CursesGameSession& session, std::function<std::uint64_t()> source);
const SaveData* curses_network_testing_host_server_save(
    CursesGameSession& session);
} // namespace og::curses

namespace {

using namespace std::chrono_literals;

class ExternalServerProcess
{
public:
    explicit ExternalServerProcess(const std::vector<std::string>& arguments)
    {
        std::string directory_pattern =
            (std::filesystem::temp_directory_path() /
             "openglad-server-process-XXXXXX").string();
        std::vector<char> writable(directory_pattern.begin(),
                                   directory_pattern.end());
        writable.push_back('\0');
        if (char* created = ::mkdtemp(writable.data()))
            config_directory_ = created;
        if (config_directory_.empty())
            return;

        int output_pipe[2]{};
        if (::pipe(output_pipe) != 0)
            return;
        const int flags = ::fcntl(output_pipe[0], F_GETFL, 0);
        if (flags >= 0)
            (void)::fcntl(output_pipe[0], F_SETFL, flags | O_NONBLOCK);
        (void)::fcntl(output_pipe[0], F_SETFD, FD_CLOEXEC);
        (void)::fcntl(output_pipe[1], F_SETFD, FD_CLOEXEC);

        const std::filesystem::path executable =
            OPENGLAD_SERVER_TEST_EXECUTABLE;
        std::vector<std::string> owned_argv;
        owned_argv.reserve(arguments.size() + 1);
        owned_argv.push_back(executable.string());
        owned_argv.insert(owned_argv.end(), arguments.begin(), arguments.end());
        std::vector<char*> child_argv;
        child_argv.reserve(owned_argv.size() + 1);
        for (std::string& argument : owned_argv)
            child_argv.push_back(argument.data());
        child_argv.push_back(nullptr);

        pid_ = ::fork();
        if (pid_ < 0) {
            pid_ = -1;
            (void)::close(output_pipe[0]);
            (void)::close(output_pipe[1]);
            return;
        }
        if (pid_ == 0) {
            (void)::close(output_pipe[0]);
            if (::dup2(output_pipe[1], STDOUT_FILENO) < 0 ||
                ::dup2(output_pipe[1], STDERR_FILENO) < 0) {
                _exit(126);
            }
            if (output_pipe[1] > STDERR_FILENO)
                (void)::close(output_pipe[1]);

            (void)::setenv("OPENGLAD_CONFIG_DIR",
                           config_directory_.c_str(), 1);
            if (!executable.parent_path().empty() &&
                ::chdir(executable.parent_path().c_str()) != 0)
                _exit(126);
            ::execv(executable.c_str(), child_argv.data());
            _exit(127);
        }

        (void)::close(output_pipe[1]);
        output_fd_ = output_pipe[0];
    }

    ~ExternalServerProcess()
    {
        if (pid_ > 0) {
            (void)::kill(pid_, SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
        if (output_fd_ >= 0)
            (void)::close(output_fd_);
        std::error_code ignored;
        if (!config_directory_.empty())
            std::filesystem::remove_all(config_directory_, ignored);
    }

    ExternalServerProcess(const ExternalServerProcess&) = delete;
    ExternalServerProcess& operator=(const ExternalServerProcess&) = delete;

    [[nodiscard]] bool launched() const { return pid_ > 0; }
    [[nodiscard]] const std::string& output() const { return output_; }

    bool wait_for_output(std::string_view expected,
                         std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            drain_output();
            if (output_.find(expected) != std::string::npos)
                return true;
            if (has_exited())
                break;
            pollfd readable{output_fd_, POLLIN, 0};
            (void)::poll(&readable, 1, 10);
        }
        drain_output();
        return output_.find(expected) != std::string::npos;
    }

    bool terminate_cleanly(std::chrono::milliseconds timeout = 10s)
    {
        if (pid_ <= 0)
            return exited_ && WIFEXITED(wait_status_) &&
                WEXITSTATUS(wait_status_) == 0;

        if (::kill(pid_, SIGTERM) != 0 && errno != ESRCH)
            return false;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            drain_output();
            if (has_exited())
                break;
            std::this_thread::sleep_for(5ms);
        }
        drain_output();
        return exited_ && WIFEXITED(wait_status_) &&
            WEXITSTATUS(wait_status_) == 0;
    }

private:
    void drain_output()
    {
        if (output_fd_ < 0)
            return;
        for (;;) {
            char buffer[4096];
            const ssize_t count = ::read(output_fd_, buffer, sizeof(buffer));
            if (count > 0) {
                output_.append(buffer, static_cast<std::size_t>(count));
                continue;
            }
            if (count < 0 && errno == EINTR)
                continue;
            break;
        }
    }

    bool has_exited()
    {
        if (pid_ <= 0)
            return exited_;
        const pid_t waited = ::waitpid(pid_, &wait_status_, WNOHANG);
        if (waited == pid_) {
            pid_ = -1;
            exited_ = true;
        }
        return exited_;
    }

    std::filesystem::path config_directory_;
    pid_t pid_ = -1;
    int output_fd_ = -1;
    int wait_status_ = -1;
    bool exited_ = false;
    std::string output_;
};

std::optional<int> external_server_free_tcp_port()
{
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return std::nullopt;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(0);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&address),
               sizeof(address)) != 0) {
        (void)::close(fd);
        return std::nullopt;
    }
    socklen_t length = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        (void)::close(fd);
        return std::nullopt;
    }
    const int port = ntohs(address.sin_port);
    (void)::close(fd);
    return port > 0 ? std::optional<int>(port) : std::nullopt;
}

template <typename Predicate>
bool poll_external_client_until(og::sim::WebSocketClientTransport& client,
                                Predicate&& predicate,
                                std::chrono::milliseconds timeout = 10s)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        const std::vector<og::sim::TypedReceivedMessage> messages =
            client.poll_typed();
        if (predicate(messages))
            return true;
        std::this_thread::sleep_for(5ms);
    }
    return predicate(client.poll_typed());
}

void init_team_save(SaveData& save, short team, char family, const char* name)
{
    save.current_campaign = "gladiator";
    save.scen_num = 1;
    save.numplayers = 1;
    save.my_team = team;
    save.allied_mode = 0; // distinct teams so both players keep their own side
    og::ui::initialize_starting_team(save, {family});
    for (auto& member : save.team_list) {
        if (member) {
            member->teamnum = team;
            if (name)
                member->name = name;
        }
    }
}

og::sim::LobbyCharacterSlot make_network_roster_slot(
    std::uint8_t slot_index,
    std::int32_t guy_id,
    std::string name,
    std::int16_t family)
{
    return og::sim::LobbyCharacterSlot{
        .slot_index = slot_index,
        .character = og::sim::LobbyCharacterData{
            .guy_id = guy_id,
            .name = std::move(name),
            .family = family,
        },
    };
}

og::sim::LobbyMessage make_network_join(
    std::string name,
    short team,
    std::vector<og::sim::LobbyCharacterSlot> slots)
{
    og::sim::LobbyMessage message;
    message.payload = og::sim::LobbyJoinMessage{
        .player = og::sim::LobbyPlayer{
            .name = std::move(name),
            .company = {},
            .team = team,
            .character_slots = std::move(slots),
        },
    };
    return message;
}

// Snapshot of a world's living/object entities keyed by id, for convergence.
std::map<std::uint32_t, std::pair<int, int>> entity_positions(const GameWorld& w)
{
    std::map<std::uint32_t, std::pair<int, int>> out;
    for (const auto& up : w.oblist) {
        const walker* e = up.get();
        if (e == nullptr)
            continue;
        out[e->entity_id()] = {e->xpos(), e->ypos()};
    }
    return out;
}

// §4.3 ready gate: the host's start is denied until every non-host machine is
// ready. Ready the joiner and drive both sides until the host's roster reflects
// it, so a subsequent host GO is accepted.
void ready_curses_joiner(CursesLobby& host_lobby, CursesLobby& join_lobby,
                         HeadlessTerminal& host_term, HeadlessTerminal& join_term,
                         FakeClock& clock)
{
    (void)join_lobby.set_ready(true);
    for (int i = 0; i < 200; ++i) {
        host_lobby.poll(host_term, clock);
        join_lobby.poll(join_term, clock);
        for (const og::sim::LobbyPlayer& player : host_lobby.players()) {
            if (!player.is_host && player.ready)
                return;
        }
    }
}

// Run the lobby handshake to a start over the shared in-process transport, then
// hand back the two started sessions. The HeadlessTerminal/FakeClock feed
// poll(); the host presses 's' to start.
struct StartedGame {
    std::unique_ptr<CursesLobby> host_lobby;
    std::unique_ptr<CursesLobby> join_lobby;
    std::unique_ptr<CursesGameSession> host_session;
    std::unique_ptr<CursesGameSession> join_session;
};

// Every started game this harness hands back is staged from ONE pinned match
// seed. Production draws that seed from std::random_device per round
// (og::server::draw_match_seed), which is right for a real match and wrong
// for a test: the seed drives the sim RNG the staged load spends (weather,
// walker construction) and — the sharp edge — walker::teleport, the scatter
// fallback spawn_team_from_save uses for any team the level ships no start
// marker for. A joiner on team 1 in gladiator/1 therefore landed on a fresh
// random cell every run, occasionally inside the map's team-0 guard pack,
// where it was dead well before the 30th frame any of these tests advance to.
// Pinned, the staged world is the same world on every run and on every runner.
// Since #338 every harness main pins this same seed process-wide
// (tests/test_match_seed.h); the explicit argument stays so these lobbies do
// not depend on what an earlier test left in the process-wide seam.
inline constexpr std::uint32_t kPinnedCursesMatchSeed = kHarnessMatchSeed;

StartedGame negotiate_and_start(SaveData& host_save, SaveData& join_save)
{
    // One in-process server hosts the LobbyServer; the host's own player and the
    // joiner each get a client transport off it.
    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    StartedGame game;
    game.host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, /*difficulty=*/1, server, host_client,
        kPinnedCursesMatchSeed);
    // The joiner addresses the in-process server via its own local peer id (the
    // InProcessTransport routes a client's local_peer_id back to the server).
    game.join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, /*difficulty=*/1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    // Converge the roster: both peers must appear before we start.
    bool rostered = false;
    for (int i = 0; i < 200 && !rostered; ++i) {
        game.host_lobby->poll(host_term, clock);
        game.join_lobby->poll(join_term, clock);
        rostered = game.host_lobby->status_lines().size() > 0 &&
                   // 2 players present in the host's view
                   [&] {
                       int player_lines = 0;
                       for (const std::string& s : game.host_lobby->status_lines())
                           if (s.rfind("Players: ", 0) == 0)
                               return s == "Players: 2";
                       (void)player_lines;
                       return false;
                   }();
    }

    // §4.3 ready gate: the joiner must be ready before the host may start.
    ready_curses_joiner(*game.host_lobby, *game.join_lobby, host_term, join_term,
                        clock);

    // Host requests start, then both poll until the start is negotiated and the
    // sessions are ready.
    game.host_lobby->request_start();
    bool host_ready = false;
    bool join_ready = false;
    for (int i = 0; i < 200 && !(host_ready && join_ready); ++i) {
        host_ready = game.host_lobby->poll(host_term, clock) || host_ready;
        join_ready = game.join_lobby->poll(join_term, clock) || join_ready;
    }

    if (host_ready)
        game.host_session = game.host_lobby->take_session();
    if (join_ready)
        game.join_session = game.join_lobby->take_session();
    return game;
}

// Advance the host server + both mirror clients in lockstep. The host session
// owns the authoritative GameServer (its advance() steps the server then polls
// the host's mirror); the join session only polls its client. Inputs are sent
// each frame so the server has something to tick.
void advance_all(CursesGameSession& host, CursesGameSession& join, int frames)
{
    for (int i = 0; i < frames; ++i) {
        InputState idle;
        host.send_input(idle);
        join.send_input(idle);
        host.advance(); // server.step() + host mirror poll
        join.advance(); // join mirror poll
    }
}

bool status_contains(const CursesLobby& lobby, std::string_view needle)
{
    for (const std::string& line : lobby.status_lines()) {
        if (line.find(needle) != std::string::npos)
            return true;
    }
    return false;
}

// Move this machine's FIRST seat to `team` — the single-seat shape of the
// exact-seat request the terminal lobby's 't' team cycler dispatches for the
// currently selected seat.
bool request_first_seat_team(CursesLobby& lobby, short team)
{
    const std::vector<std::uint8_t> local = lobby.local_player_indices();
    return !local.empty() &&
        lobby.request_seat_team_change(local.front(), team);
}

} // namespace

TEST(CursesNetwork, host_lobby_builds_over_inprocess_transport)
{
    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");
    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);
    EXPECT_TRUE(lobby->is_host());

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);

    // The host registered itself on its own LobbyServer: exactly one player,
    // flagged host, and the status band carries the roster it produced.
    ASSERT_EQ(1u, lobby->players().size())
        << "the host must register itself on its own LobbyServer";
    EXPECT_TRUE(lobby->players().front().is_host)
        << "the sole registered player is the host";
    EXPECT_TRUE(status_contains(*lobby, "Players: 1"))
        << "the status band reports the roster census";
    EXPECT_TRUE(status_contains(*lobby, "[host]"))
        << "the host's own row is marked [host]";
    EXPECT_TRUE(status_contains(*lobby, "[you]"))
        << "the host's own row is marked [you]";
    EXPECT_EQ(1, term.present_count())
        << "one poll composes and presents the lobby exactly once";
}

TEST(CursesNetwork, internal_helpers_cover_message_and_session_paths)
{
    EXPECT_EQ(0,
              curses_network_testing_exercise_internal_helpers());
}

// A networked win whose end event names no next level (-1) advances the
// campaign by one, like the local runtime; an explicit next level is taken
// as given (the control).
TEST(CursesNetwork, networked_win_without_a_next_level_advances_by_one)
{
    EXPECT_EQ(7, curses_network_testing_networked_win_cursor(3, 7))
        << "an explicit next level is the cursor's next stop";
    EXPECT_EQ(4, curses_network_testing_networked_win_cursor(3, -1))
        << "no next level: the level after the one just won";
}

TEST(CursesNetwork, roster_reflects_two_players)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    // §2.5 curses parity: company + deploy counts ride the status lines.
    host_save.save_name = "HOST CURSES CO";
    join_save.save_name = "JOIN CURSES CO";
    join_save.team_list[0]->deployed = false;

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        bool host_sees_two = false;
        for (const std::string& s : host_lobby->status_lines()) {
            if (s == "Players: 2")
                host_sees_two = true;
        }
        // Both views must converge before the company/deploy pins below.
        two_players = host_sees_two &&
            status_contains(*join_lobby, "Players: 2");
    }
    EXPECT_TRUE(two_players) << "the host roster should list both players";

    // §2.5 curses parity (stage mp-columns): each player line names its
    // machine's company (the wire's LobbyPlayer::company) and per-seat
    // deploy counts; the lobby-wide Deployed line sums the wire flags —
    // the joiner's benched member drops it to 1/2.
    EXPECT_TRUE(status_contains(*host_lobby, "<HOST CURSES CO>"));
    EXPECT_TRUE(status_contains(*host_lobby, "<JOIN CURSES CO>"))
        << "the host sees the joiner's company off the wire";
    EXPECT_TRUE(status_contains(*host_lobby, "DEP 1/1"));
    EXPECT_TRUE(status_contains(*host_lobby, "DEP 0/1"))
        << "the joiner's benched seat shows an empty deploy count";
    EXPECT_TRUE(status_contains(*host_lobby, "Deployed: 1/2"));
    EXPECT_TRUE(status_contains(*join_lobby, "<HOST CURSES CO>"))
        << "the joiner sees the host's company off the wire";
    EXPECT_TRUE(status_contains(*join_lobby, "Deployed: 1/2"));
    EXPECT_TRUE(status_contains(*host_lobby, "(RED)"));
    EXPECT_TRUE(status_contains(*host_lobby, "(GREEN)"));
    EXPECT_FALSE(status_contains(*host_lobby, "(team 0)"))
        << "the roster must identify teams with their player-facing colors";

    // §9.12 (G5) census parity: the terminal lobby carries the same
    // session-status line as the SDL base camp header — role plus the
    // players/machines census on BOTH sides (the curses lobby has no relay
    // room code, so the room half stays empty).
    EXPECT_TRUE(status_contains(*host_lobby,
                                "HOSTING: 2 PLAYERS / 2 MACHINES"));
    EXPECT_TRUE(status_contains(*join_lobby,
                                "JOINED: 2 PLAYERS / 2 MACHINES"));

    // The joiner should also observe the shared lobby (>=1 player visible).
    bool join_sees_lobby = false;
    for (const std::string& s : join_lobby->status_lines()) {
        if (s.rfind("Players: ", 0) == 0)
            join_sees_lobby = true;
    }
    EXPECT_TRUE(join_sees_lobby) << "the joiner should observe the lobby roster";
}

// Staged lobby #218 (C9): the curses joiner's preview mirror. The host lobby
// stages at construction and broadcasts the pair over the shared in-process
// transport; the joiner heals a headless mirror whose tick-0 keyframe
// re-serializes byte-identical to the host's staged world — the preview both
// terminals show is the SAME world, and neither side has ticked it.
TEST(CursesNetwork, join_preview_mirror_matches_the_host_stage)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());
    ASSERT_NE(nullptr, host_lobby);
    ASSERT_NE(nullptr, join_lobby);

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    // The host reads its own stage; the joiner heals its mirror from the
    // broadcast/catch-up pair.
    bool both_staged = false;
    for (int i = 0; i < 200 && !both_staged; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        both_staged = host_lobby->staged_world() != nullptr &&
            join_lobby->staged_world() != nullptr;
    }
    ASSERT_TRUE(both_staged)
        << "host stage + joiner mirror must both present a staged world";

    const GameWorld* const host_staged = host_lobby->staged_world();
    const GameWorld* const join_staged = join_lobby->staged_world();
    EXPECT_EQ(host_staged->id, join_staged->id);
    EXPECT_EQ(host_staged->title, join_staged->title);
    EXPECT_EQ(0u, host_staged->tick_count_) << "the staged world is dormant";
    EXPECT_EQ(0u, join_staged->tick_count_) << "mirrors never tick";
    EXPECT_NE(0u, host_lobby->stage_generation());
    EXPECT_NE(0u, join_lobby->stage_generation());
    EXPECT_EQ(std::string{}, host_lobby->stage_failure_line());
    EXPECT_EQ(std::string{}, join_lobby->stage_failure_line());

    // Byte identity (Peek is non-consuming): the joiner's preview IS the
    // host's staged world, not a local re-derivation.
    EXPECT_EQ(og::sim::serialize_snapshot(og::sim::peek_keyframe_snapshot(
                  *const_cast<GameWorld*>(host_staged))),
              og::sim::serialize_snapshot(og::sim::peek_keyframe_snapshot(
                  *const_cast<GameWorld*>(join_staged))));

    // C10: the lobby PRESENTS the staged world as a glyph band (rows 2..11
    // on a 24-row terminal: 10 band rows above the status lines, static
    // center camera). Both terminals render the same dormant world through
    // the same renderer at the same size, so the band must be CELL-IDENTICAL
    // — glyphs and team color pairs alike — the networked-exactness oracle
    // made visual.
    host_lobby->poll(host_term, clock);
    join_lobby->poll(join_term, clock);
    bool any_band_glyph = false;
    for (int row = 2; row < 12; ++row) {
        for (int col = 0; col < host_term.cols(); ++col) {
            const Cell& host_cell = host_term.cell_at(row, col);
            const Cell& join_cell = join_term.cell_at(row, col);
            EXPECT_EQ(host_cell.ch, join_cell.ch)
                << "band glyph diverged at (" << row << "," << col << ")";
            EXPECT_EQ(static_cast<int>(host_cell.fg),
                      static_cast<int>(join_cell.fg))
                << "band color diverged at (" << row << "," << col << ")";
            if (host_cell.ch != U' ')
                any_band_glyph = true;
        }
    }
    EXPECT_TRUE(any_band_glyph)
        << "the staged pitch must render terrain/entity glyphs in the band:\n"
        << host_term.dump();

    host_lobby->cancel();
    join_lobby->cancel();
}

// Staged lobby #218 at the 24-slot capacity boundary: 13 + 13 deployed
// slots exceed SaveData's wire equivalent, so the server's [NET-F2]
// convergence force-benches the overflow in seat/slot order — the combined
// deploy census reads 24/26, the stage still builds (the equivalent lands
// exactly AT the cap, never past it), and no STAGING FAILED line appears.
// The equivalent build's own 24-slot throw stays defense-in-depth behind
// this trim.
TEST(CursesNetwork, oversize_combined_roster_force_benches_to_the_cap)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    for (int slot = 1; slot < 13; ++slot) {
        auto host_member = std::make_unique<guy>(FAMILY_SOLDIER);
        host_member->name = std::format("Host{}", slot);
        host_member->teamnum = 0;
        host_save.team_list[static_cast<std::size_t>(slot)] =
            std::move(host_member);
        ++host_save.team_size;
        auto join_member = std::make_unique<guy>(FAMILY_ELF);
        join_member->name = std::format("Join{}", slot);
        join_member->teamnum = 1;
        join_save.team_list[static_cast<std::size_t>(slot)] =
            std::move(join_member);
        ++join_save.team_size;
    }

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    bool converged = false;
    for (int i = 0; i < 200 && !converged; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        converged = host_lobby->staged_world() != nullptr &&
            status_contains(*host_lobby, "Deployed: 24/26");
    }

    EXPECT_TRUE(converged)
        << "13 + 13 deployed slots must converge to the 24-slot cap with a "
           "staged world";
    EXPECT_EQ(std::string{}, host_lobby->stage_failure_line())
        << "the at-cap equivalent must stage clean, never STAGING FAILED";
    EXPECT_TRUE(status_contains(*join_lobby, "Deployed: 24/26"))
        << "the force-benched census must replicate to the joiner";

    host_lobby->cancel();
    join_lobby->cancel();
}

// C10: small-terminal degradation — a lobby on a terminal under 16 rows
// renders the plain text lobby (no glyph band), with the status lines
// starting immediately below the title.
TEST(CursesNetwork, lobby_preview_band_degrades_on_small_terminals)
{
    SaveData host_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    ASSERT_NE(nullptr, host_lobby);

    HeadlessTerminal small_term(12, 60);
    FakeClock clock;
    bool staged = false;
    for (int i = 0; i < 200 && !staged; ++i) {
        host_lobby->poll(small_term, clock);
        staged = host_lobby->staged_world() != nullptr;
    }
    ASSERT_TRUE(staged);
    host_lobby->poll(small_term, clock);

    // Row 0 = title, row 1 = blank, row 2 = the FIRST status line (the band
    // is skipped below 16 rows; a staged healthy lobby has no degradation
    // line either).
    EXPECT_EQ("Hosting Game",
              small_term.text_row(0).substr(0, 12));
    const std::vector<std::string> status = host_lobby->status_lines();
    ASSERT_FALSE(status.empty());
    EXPECT_EQ(status[0],
              small_term.text_row(2).substr(0, status[0].size()))
        << "under 16 rows the status lines start right below the title:\n"
        << small_term.dump();

    host_lobby->cancel();
}

// A joining terminal client must not claim readiness while a class-pack
// transfer is still in flight — the start gate would otherwise open on a
// machine missing the very Lua the deterministic sim runs (the same contract
// PickerNetworkClient.join_ready_is_refused_while_a_pack_transfer_is_pending
// pins for the SDL client). The server announces a pack this machine does
// not have and never serves a chunk, so the joiner requests it, surfaces the
// transfer's progress through its status log, and stays mid-transfer.
TEST(CursesNetwork, join_ready_refused_while_pack_transfer_pending)
{
    SaveData join_save;
    init_team_save(join_save, 1, FAMILY_ELF, "PackJoiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto join_client = server->create_client_transport();

    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());
    ASSERT_NE(nullptr, join_lobby);

    // Announce a pack this machine does not have, then never serve a single
    // chunk: the client requests it and stays mid-transfer.
    auto manifest = std::make_shared<og::sim::PackManifestMessage>();
    manifest->pack_index = 0;
    manifest->pack_count = 1;
    manifest->pack_id = "org.test.neverserved";
    manifest->version = "1";
    manifest->files.push_back(
        og::sim::PackManifestFileEntry{.path = "scripts/ghost.lua",
                                       .size_bytes = 64u,
                                       .hash64 = 0x0123456789abcdefull});
    server->send_pack_manifest(join_client->local_peer_id(), manifest);

    // One poll pumps the manifest into the transfer client (the in-process
    // pair delivers synchronously), which logs "Receiving pack ... (0%)".
    HeadlessTerminal term(24, 80);
    FakeClock clock;
    join_lobby->poll(term, clock);

    EXPECT_FALSE(join_lobby->set_ready(true))
        << "readiness must not be claimable while a pack is still arriving";
    EXPECT_FALSE(join_lobby->local_ready());
    EXPECT_TRUE(status_contains(*join_lobby, "Waiting for pack transfer"))
        << "the refused ready keeps the transfer status on screen";
}

TEST(CursesNetwork,
     join_game_start_assembly_matches_host_with_private_slot_and_id_collisions)
{
    auto transport = og::sim::InProcessTransport::create_server();
    transport->accept_connections();
    auto host_client = transport->create_client_transport();
    auto join_client = transport->create_client_transport();
    og::sim::LobbyServer authority(*transport);

    const auto send_join =
        [](const std::shared_ptr<og::sim::InProcessTransport>& client,
           og::sim::LobbyMessage message) {
            client->send_lobby_message(
                client->local_peer_id(),
                std::make_shared<og::sim::LobbyMessage>(std::move(message)));
        };

    // Both private companies use slots 0 and 3, and both independently gave
    // their first member guy id 6. The joiner's second id is invalid too.
    // Authority and curses joiner must derive one identical, dense match
    // roster while retaining the original owner/save coordinates.
    send_join(
        host_client,
        make_network_join(
            "Host",
            0,
            {make_network_roster_slot(
                 0, 6, "Host Zero", FAMILY_SOLDIER),
             make_network_roster_slot(
                 3, 1, "Host Three", FAMILY_ARCHER)}));
    send_join(
        join_client,
        make_network_join(
            "Joiner",
            1,
            {make_network_roster_slot(
                 0, 6, "Join Zero", FAMILY_MAGE),
             make_network_roster_slot(
                 3, -1, "Join Three", FAMILY_CLERIC)}));
    authority.poll_incoming_messages();

    ASSERT_EQ(2u, authority.state().players.size());
    const og::sim::LobbySaveDataEquivalent host_equivalent =
        authority.build_save_data_equivalent();
    const og::sim::LobbySaveDataEquivalent join_equivalent =
        curses_network_testing_build_join_save_equivalent(authority.state());
    EXPECT_EQ(host_equivalent, join_equivalent)
        << "host authority and curses joiner must seed the same world";

    ASSERT_EQ(4u, join_equivalent.team_list.size());
    const std::vector<std::string> expected_names{
        "Host Zero", "Join Zero", "Host Three", "Join Three"};
    const std::vector<std::int32_t> expected_ids{6, 0, 1, 2};
    const std::vector<std::uint8_t> expected_owners{0, 1, 0, 1};
    const std::vector<std::uint8_t> expected_private_slots{0, 0, 3, 3};
    for (std::size_t index = 0; index < join_equivalent.team_list.size();
         ++index)
    {
        const og::sim::LobbyCharacterSlot& slot =
            join_equivalent.team_list[index];
        EXPECT_EQ(index, slot.slot_index);
        EXPECT_EQ(expected_names[index], slot.character.name);
        EXPECT_EQ(expected_ids[index], slot.character.guy_id);
        EXPECT_EQ(expected_owners[index], slot.owner_player_index);
        EXPECT_EQ(expected_private_slots[index], slot.owner_save_slot);
    }
}

// §2.7 curses parity (stage ready-go-slot): the lobby is the curses MP
// surface — every peer's status lines carry the shared cross-control label,
// the host's 'c' key toggles it (a SETTINGS change the server answers by
// clearing every non-host machine's ready, §4.5), and a joiner's 'c' only
// surfaces the host-controls guard.
TEST(CursesNetwork, lobby_cross_control_key_host_toggles_and_clears_ready)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    host_save.cross_control = 0;

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*host_lobby, "CROSS CONTROL: OWN"));
    EXPECT_TRUE(status_contains(*join_lobby, "CROSS CONTROL: OWN"))
        << "every peer sees the mode that changes its own rights (§2.7)";

    ready_curses_joiner(*host_lobby, *join_lobby, host_term, join_term, clock);
    EXPECT_TRUE(status_contains(*host_lobby, "[ready]"));

    // Non-host 'c': guard message only, nothing toggles, ready survives.
    join_term.push_char(U'c');
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*join_lobby, "Host controls cross-control"));
    EXPECT_TRUE(status_contains(*join_lobby, "CROSS CONTROL: OWN"));
    EXPECT_TRUE(status_contains(*host_lobby, "[ready]"))
        << "a denied joiner toggle must not clear ready";

    // Host 'c': both peers converge on CROSS CONTROL: ALL and the
    // settings change clears the joiner's ready (§4.5).
    host_term.push_char(U'c');
    bool converged = false;
    for (int i = 0; i < 200 && !converged; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        converged = status_contains(*host_lobby, "CROSS CONTROL: ALL") &&
            status_contains(*join_lobby, "CROSS CONTROL: ALL") &&
            !status_contains(*host_lobby, "[ready]");
    }
    EXPECT_TRUE(status_contains(*host_lobby, "CROSS CONTROL: ALL"));
    EXPECT_TRUE(status_contains(*join_lobby, "CROSS CONTROL: ALL"))
        << "the toggle must replicate to the joiner's status";
    EXPECT_FALSE(status_contains(*host_lobby, "[ready]"))
        << "a settings change clears every non-host machine's ready (§4.5)";

    // Toggle back: sanitized {0,1} round trip.
    host_term.push_char(U'C');
    bool reverted = false;
    for (int i = 0; i < 200 && !reverted; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        reverted = status_contains(*join_lobby, "CROSS CONTROL: OWN");
    }
    EXPECT_TRUE(status_contains(*host_lobby, "CROSS CONTROL: OWN"));
    EXPECT_TRUE(reverted);
}

// §2.6 curses parity (the lobby is the curses MP surface): the 'r' key runs
// the client ready gate the SDL twin runs — a joiner with brought
// characters, none deployed, and cross-control OFF is denied with the
// DEPLOY AT LEAST ONE caption and never readies; once a character is
// deployed, 'r' readies and the flag replicates to the host.
TEST(CursesNetwork, lobby_ready_key_gates_on_zero_deployed)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    ASSERT_TRUE(join_save.team_list[0] != nullptr);
    join_save.team_list[0]->deployed = false;  // brought but benched
    host_save.cross_control = 0;

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }

    // Benched roster + cross-control OFF: 'r' is denied with the §2.6
    // caption; nothing is sent, so the host never sees [ready].
    join_term.push_char(U'r');
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_FALSE(join_lobby->local_ready())
        << "a gated 'r' must not set ready";
    EXPECT_TRUE(status_contains(*join_lobby, "DEPLOY AT LEAST ONE"))
        << "the denial must surface the §2.6 caption";
    EXPECT_FALSE(status_contains(*host_lobby, "[ready]"))
        << "a denied ready must not replicate";

    // Deploy the character: the gate opens and 'r' readies + replicates.
    join_save.team_list[0]->deployed = true;
    join_term.push_char(U'r');
    bool host_sees_ready = false;
    for (int i = 0; i < 200 && !host_sees_ready; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        host_sees_ready = status_contains(*host_lobby, "[ready]");
    }
    EXPECT_TRUE(join_lobby->local_ready());
    EXPECT_TRUE(host_sees_ready)
        << "the accepted ready must replicate to the host";
}

TEST(CursesNetwork, cancel_tears_down_cleanly)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);
    ASSERT_TRUE(status_contains(*lobby, "Players: 1"))
        << "the lobby must hold a roster BEFORE the cancel, or the teardown "
           "pins below prove nothing";

    // cancel() sets cancelled_ AND runs teardown(): the roster is dropped and
    // the band falls back to the pre-roster line.
    lobby->cancel();
    EXPECT_TRUE(lobby->cancelled()) << "cancel() marks the lobby cancelled";
    EXPECT_TRUE(lobby->players().empty())
        << "teardown drops the lobby state";
    EXPECT_FALSE(status_contains(*lobby, "Players:"))
        << "the torn-down lobby no longer reports a roster";
    EXPECT_TRUE(status_contains(*lobby, "Waiting for players..."))
        << "a torn-down host lobby falls back to the pre-roster band";
    EXPECT_FALSE(lobby->poll(term, clock))
        << "a cancelled lobby never negotiates a start";
    // No session can be taken after cancel.
    EXPECT_EQ(lobby->take_session(), nullptr);
}

TEST(CursesNetwork, esc_key_cancels_lobby)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);
    ASSERT_TRUE(status_contains(*lobby, "Players: 1"))
        << "the lobby must hold a roster before Esc, or the teardown pins "
           "below prove nothing";

    term.push_special(KeyCode::Escape);
    EXPECT_FALSE(lobby->poll(term, clock)) << "Esc cancels and returns false";
    // Escape is 'q''s twin in the key switch: cancel() -> cancelled_ + teardown().
    EXPECT_TRUE(lobby->cancelled()) << "Esc must cancel the lobby";
    EXPECT_EQ(lobby->take_session(), nullptr)
        << "no session can be taken from a cancelled lobby";
    EXPECT_TRUE(lobby->players().empty()) << "Esc tears the lobby state down";
    EXPECT_FALSE(status_contains(*lobby, "Players:"))
        << "the torn-down lobby no longer reports a roster";
    EXPECT_TRUE(status_contains(*lobby, "Waiting for players..."))
        << "a torn-down host lobby falls back to the pre-roster band";
}

TEST(CursesNetwork, run_curses_lobby_returns_default_result_when_cancelled)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    term.push_char(U'q');
    const GameRunResult result = run_curses_lobby(*lobby, term, clock);
    EXPECT_FALSE(result.ended);
    EXPECT_FALSE(result.withdrew);
    EXPECT_FALSE(result.quit_app);
    EXPECT_TRUE(lobby->cancelled());
}

// Key RELEASES take no part in the lobby: CursesLobbyImpl::poll skips every
// released key before any action arm is reached (src/platform/curses/
// curses_network.cpp, `if (key.is_release()) continue;`).
//
// Polling ONCE after the releases could never have proved the 's'/Enter arms
// dead: a start needs a server round trip, so a single poll answers "no start"
// whether or not releases are filtered. This drives the whole start machinery
// instead — a ready joiner and the same 200-poll budget the sibling press test
// uses — and then presses 's' on the SAME lobby as a positive control, so
// "nothing happened" cannot be blamed on a lobby that could never have started.
TEST(CursesNetwork, key_releases_do_not_start_or_cancel_lobby)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());
    ASSERT_NE(host_lobby, nullptr);
    ASSERT_NE(join_lobby, nullptr);

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ready_curses_joiner(*host_lobby, *join_lobby, host_term, join_term, clock);

    // The negative arm: every key that acts on a PRESS, delivered as a release.
    host_term.push_char_release(U's');
    host_term.push_char_release(U'q');
    host_term.push_special_release(KeyCode::Enter);
    host_term.push_char_release(U'd');
    host_term.push_special_release(KeyCode::Escape);

    bool started_on_releases = false;
    for (int i = 0; i < 200; ++i) {
        started_on_releases =
            host_lobby->poll(host_term, clock) || started_on_releases;
        join_lobby->poll(join_term, clock);
    }
    EXPECT_FALSE(started_on_releases)
        << "a released 's'/Enter must not negotiate a start";
    EXPECT_FALSE(host_lobby->cancelled())
        << "a released 'q'/Esc/'d' must not cancel the lobby";
    EXPECT_EQ(host_lobby->take_session(), nullptr)
        << "no session is handed out on key releases";
    EXPECT_EQ(join_lobby->take_session(), nullptr)
        << "the joiner sees no start either";

    // The paired positive control: the identical lobby, one PRESS of 's'.
    host_term.push_char(U's');
    bool host_started = false;
    bool join_started = false;
    for (int i = 0; i < 200 && !(host_started && join_started); ++i) {
        host_started = host_lobby->poll(host_term, clock) || host_started;
        join_started = join_lobby->poll(join_term, clock) || join_started;
    }
    EXPECT_TRUE(host_started)
        << "control: a PRESSED 's' on this very lobby does start the game, so "
           "the release arms above were pressing a live key";
    EXPECT_TRUE(join_started) << "control: the joiner observes the start";
    EXPECT_NE(host_lobby->take_session(), nullptr)
        << "control: the started host hands out its session";
}

TEST(CursesNetwork, joiner_start_request_is_denied_as_not_host)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    ASSERT_TRUE(host_lobby->is_host());
    ASSERT_FALSE(join_lobby->is_host());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 100; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ASSERT_TRUE(status_contains(*host_lobby, "Players: 2"))
        << "liveness control: both machines really shared this lobby";

    // PR #292 P8, the contract this test exists for: the host rule has ONE
    // implementation, LobbyServer's start_allowed(). The terminal client no
    // longer gates the key, so a joiner's 's' really goes on the wire, the
    // server answers THAT peer with StartDenialReason::NotHost, and the band
    // says why. The press is the whole exercise -- no direct request_start()
    // call -- because the key gate is half of what P8 removed.
    join_term.push_char(U's');
    bool host_started = false;
    bool join_started = false;
    for (int i = 0; i < 50; ++i) {
        host_started = host_lobby->poll(host_term, clock) || host_started;
        join_started = join_lobby->poll(join_term, clock) || join_started;
    }
    EXPECT_TRUE(status_contains(*join_lobby, "Only the host can start"))
        << "the joiner's own press must be ANSWERED on the joiner's band, "
           "not silently dropped:\n"
        << join_term.dump();
    EXPECT_FALSE(status_contains(*host_lobby, "Only the host can start"))
        << "and the verdict for the joiner's request must not land on the "
           "host's band:\n"
        << host_term.dump();
    EXPECT_FALSE(host_started) << "a denied request starts nothing";
    EXPECT_FALSE(join_started);
    EXPECT_EQ(host_lobby->take_session(), nullptr);
    EXPECT_EQ(join_lobby->take_session(), nullptr);

    // The host's OWN request now draws a different verdict (the joiner is
    // unready), and the two bands must stay apart: the echo is scoped to its
    // requester, so neither machine ever renders the other's reason.
    //
    // Honest note on the teeth: after F1 the joiner's NotHost answer arrives
    // in the same poll that sent it, so the joiner's pending id is already
    // released when the host's denial goes out -- the mis-correlation this
    // test used to chase cannot be staged from here any more. The requester
    // SCOPING itself is pinned where it is decided:
    // LobbyServer.denial_echo_is_scoped_to_its_requester (tests/unit) on the
    // wire, and PickerNetworkClient.dedicated_server_guest_start_is_denied_
    // not_host_without_touching_the_hosts_echo over real sockets. What this
    // test pins is the CURSES end: the key reaches the wire, and the band
    // renders this machine's own verdict.
    host_lobby->request_start();  // request id 1, denied: the joiner is unready
    for (int i = 0; i < 100; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    // PR #292 P8 media: both bands at the moment the host's denial has
    // settled -- the frame the before/after transcripts compare. Inert unless
    // OG_FX_CAPTURE_DIR is set (tests/curses/transcript_capture.h), so this
    // adds nothing to a normal run and asserts nothing here.
    const std::string p8_phase = transcript_phase();
    capture_transcript(host_term, "p8-curses-host-" + p8_phase);
    capture_transcript(join_term, "p8-curses-join-" + p8_phase);

    EXPECT_TRUE(status_contains(*host_lobby, "Waiting for other machines"))
        << "control: the host's own denial is correlated to the host:\n"
        << host_term.dump();
    EXPECT_FALSE(status_contains(*join_lobby, "Waiting for other machines"))
        << "the host's denial must not be mis-correlated onto the joiner";
    EXPECT_TRUE(status_contains(*join_lobby, "Only the host can start"))
        << "and the joiner's band still carries its OWN verdict:\n"
        << join_term.dump();
    EXPECT_EQ(host_lobby->take_session(), nullptr);
    EXPECT_EQ(join_lobby->take_session(), nullptr);
}

// #331 case B (R-331): an accepted StartGame starts EVERY machine, whatever
// that machine's own pending request id is. The joiner presses GO once and is
// denied (its request counter moves on to 2); then the host's GO (id 1) is
// accepted and the lobby locks; then the joiner presses GO again (id 2), which
// meets the locked gate and is dropped with no reply. The id-correlated rule
// stranded that joiner on its old denial text forever.
TEST(CursesNetwork, denied_joiner_still_enters_when_the_host_starts)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());
    ASSERT_TRUE(host_lobby->is_host());
    ASSERT_FALSE(join_lobby->is_host());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 100; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ASSERT_TRUE(status_contains(*host_lobby, "Players: 2"))
        << "liveness control: both machines really shared this lobby";

    // (1) The joiner's own GO is denied (request id 1 on the joiner).
    join_term.push_char(U's');
    for (int i = 0; i < 200 && !status_contains(*join_lobby, "Only the host can start");
         ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ASSERT_TRUE(status_contains(*join_lobby, "Only the host can start"))
        << "control: the joiner's first press really was denied:\n"
        << join_term.dump();

    // (2) The joiner readies, so the host's GO is allowed.
    ready_curses_joiner(*host_lobby, *join_lobby, host_term, join_term, clock);
    bool joiner_ready_on_host = false;
    for (const og::sim::LobbyPlayer& player : host_lobby->players())
        joiner_ready_on_host = joiner_ready_on_host || (!player.is_host && player.ready);
    ASSERT_TRUE(joiner_ready_on_host) << "control: the host sees the joiner ready";

    // (3) The host's GO is accepted. Poll ONLY the host: StartGame{id=1} now
    // sits in the joiner's queue, and a joiner polled here would still hold no
    // pending request and start as a plain follower.
    host_lobby->request_start();
    bool host_started = false;
    for (int i = 0; i < 200 && !host_started; ++i)
        host_started = host_lobby->poll(host_term, clock);
    ASSERT_TRUE(host_started) << "control: the host's request was accepted";

    // (4) The joiner presses GO again (its request id 2). The locked lobby
    // drops it silently: no reply ever names id 2.
    join_lobby->request_start();

    // (5) Both machines enter the level.
    bool join_started = false;
    for (int i = 0; i < 400 && !join_started; ++i) {
        host_lobby->poll(host_term, clock);
        join_started = join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(join_started)
        << "an accepted StartGame starts every machine regardless of its own "
           "pending id (R-331):\n"
        << join_term.dump();
    EXPECT_NE(join_lobby->take_session(), nullptr);
    EXPECT_NE(host_lobby->take_session(), nullptr);
    EXPECT_FALSE(status_contains(*join_lobby, "Only the host can start"))
        << "the joiner's band must not stay on the old denial:\n"
        << join_term.dump();
    EXPECT_TRUE(status_contains(*join_lobby, "Host started the game"))
        << join_term.dump();
    EXPECT_FALSE(status_contains(*host_lobby, "Host started the game"))
        << "the host's own band is never told the host started:\n"
        << host_term.dump();
}

TEST(CursesNetwork, host_start_denial_is_correlated_before_retry)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();
    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }

    // Request 1 is denied because the joiner is not ready. The matching
    // request id releases the pending state and surfaces the real reason.
    host_lobby->request_start();
    for (int i = 0; i < 100; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(
        *host_lobby, "Waiting for other machines"));
    EXPECT_EQ(host_lobby->take_session(), nullptr);

    // Request 2 has a fresh id; after readiness it starts both peers.
    ready_curses_joiner(
        *host_lobby, *join_lobby, host_term, join_term, clock);
    host_lobby->request_start();
    bool host_started = false;
    bool join_started = false;
    for (int i = 0; i < 200 && !(host_started && join_started); ++i) {
        host_started = host_lobby->poll(host_term, clock) || host_started;
        join_started = join_lobby->poll(join_term, clock) || join_started;
    }
    EXPECT_TRUE(host_started);
    EXPECT_TRUE(join_started);
}

TEST(CursesNetwork, host_and_join_sessions_start_and_converge)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr) << "host session should start";
    ASSERT_NE(game.join_session, nullptr) << "join session should start";

    // Both mirror worlds load the level grid.
    EXPECT_GT(game.host_session->mirror_world().grid.w, 0);
    EXPECT_GT(game.join_session->mirror_world().grid.w, 0);

    // Advance the authoritative server + both mirror clients in lockstep so the
    // initial keyframe + a few ticks propagate to both mirrors.
    advance_all(*game.host_session, *game.join_session, 30);

    const GameWorld& host_mirror = game.host_session->mirror_world();
    const GameWorld& join_mirror = game.join_session->mirror_world();

    ASSERT_GT(host_mirror.oblist.size(), 0u)
        << "host mirror should be populated by the keyframe";
    ASSERT_GT(join_mirror.oblist.size(), 0u)
        << "join mirror should be populated by the keyframe";

    // Both mirrors converge to the same set of entity ids and positions.
    const auto host_pos = entity_positions(host_mirror);
    const auto join_pos = entity_positions(join_mirror);
    EXPECT_EQ(host_pos.size(), join_pos.size())
        << "both mirrors should hold the same number of entities";

    int matched = 0;
    for (const auto& [id, pos] : host_pos) {
        const auto it = join_pos.find(id);
        ASSERT_NE(it, join_pos.end())
            << "entity id " << id << " present on host mirror, missing on join mirror";
        EXPECT_EQ(pos, it->second)
            << "entity id " << id << " diverged between mirrors";
        ++matched;
    }
    EXPECT_GT(matched, 0) << "at least one entity should be mirrored on both sides";

    EXPECT_GT(game.host_session->next_input_tick(), 0u);
    EXPECT_GT(game.join_session->next_input_tick(), 0u);
    game.join_session->request_abort();
    game.host_session->request_abort();
    for (int i = 0; i < 30 && !game.host_session->ended(); ++i)
        advance_all(*game.host_session, *game.join_session, 1);
    EXPECT_TRUE(game.host_session->ended())
        << "either peer's abort request ends the shared mission";
}

// §4.4 install + snapshot v9 consumption on the curses stack: the host
// session derives the control policy from the negotiated cross-control
// setting at install time (owner-locked iff cross-control is OFF) and
// stamps the machine map (host machine 0 deployed, joiner machine 1
// deployed); BOTH mirrors render the scalars straight from the wire.
TEST(CursesNetwork, install_derives_control_policy_and_mirrors_consume_v9)
{
    {
        SaveData host_save;
        SaveData join_save;
        init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
        init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
        ASSERT_EQ(0, static_cast<int>(host_save.cross_control))
            << "cross-control defaults OFF: the install derives owner-locked";

        StartedGame game = negotiate_and_start(host_save, join_save);
        ASSERT_NE(game.host_session, nullptr);
        ASSERT_NE(game.join_session, nullptr);
        advance_all(*game.host_session, *game.join_session, 30);

        for (const GameWorld* mirror : {&game.host_session->mirror_world(),
                                        &game.join_session->mirror_world()})
        {
            EXPECT_EQ(og::sim::kControlPolicyOwnerLocked,
                      mirror->control_policy)
                << "cross-control OFF must reach the mirror as owner-locked";
            EXPECT_EQ(og::sim::encode_player_machine(0, true),
                      mirror->player_machine[0]);
            EXPECT_EQ(og::sim::encode_player_machine(1, true),
                      mirror->player_machine[1]);
            EXPECT_EQ(og::sim::kPlayerMachineNone, mirror->player_machine[2]);
        }
    }
    {
        // Cross-control ON twin: the identical staging derives the LEGACY
        // policy; the machine map is still stamped and replicated.
        SaveData host_save;
        SaveData join_save;
        init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
        init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
        host_save.cross_control = 1;

        StartedGame game = negotiate_and_start(host_save, join_save);
        ASSERT_NE(game.host_session, nullptr);
        ASSERT_NE(game.join_session, nullptr);
        advance_all(*game.host_session, *game.join_session, 30);

        for (const GameWorld* mirror : {&game.host_session->mirror_world(),
                                        &game.join_session->mirror_world()})
        {
            EXPECT_EQ(og::sim::kControlPolicyLegacy, mirror->control_policy)
                << "cross-control ON must reach the mirror as legacy";
            EXPECT_EQ(og::sim::encode_player_machine(0, true),
                      mirror->player_machine[0]);
            EXPECT_EQ(og::sim::encode_player_machine(1, true),
                      mirror->player_machine[1]);
        }
    }
}

// §4.2 deploy filter over the curses stack: a benched host member never
// enters the level — the host's build_save_data_equivalent and the joiner's
// build_join_save_equivalent apply the SAME filter, so both mirrors converge
// on a world without the benched character.
TEST(CursesNetwork, benched_member_never_enters_the_level)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    // Second host member, BENCHED: replicates in the lobby, filtered from
    // the match assembly.
    host_save.team_list[1] = std::make_unique<guy>(FAMILY_MAGE);
    host_save.team_list[1]->name = "Reserve";
    host_save.team_list[1]->teamnum = 0;
    host_save.team_list[1]->deployed = false;
    host_save.team_size = 2;
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    // The claim under test is who ENTERS the level, so gather the roster the
    // mirrors replicate across the WHOLE window instead of sampling the
    // survivors at the last frame. The level ships no team-1 start marker, so
    // the joiner arrives through the scatter fallback (walker::teleport) and
    // can land somewhere lethal; "died at frame 20" is a different fact from
    // "never entered", and only the second one is this test's subject.
    std::set<std::string> host_entrants;
    std::set<std::string> join_entrants;
    int host_peak = 0;
    int join_peak = 0;
    const auto collect = [](const GameWorld& world,
                            std::set<std::string>& entrants,
                            int& peak) {
        int present = 0;
        for (const auto& up : world.oblist) {
            const walker* e = up.get();
            if (e == nullptr || e->myguy == nullptr)
                continue;
            ++present;
            entrants.insert(e->myguy->name);
        }
        peak = std::max(peak, present);
    };
    for (int frame = 0; frame < 30; ++frame) {
        advance_all(*game.host_session, *game.join_session, 1);
        collect(game.host_session->mirror_world(), host_entrants, host_peak);
        collect(game.join_session->mirror_world(), join_entrants, join_peak);
    }

    const std::set<std::string> deployed_only{"Host", "Joiner"};
    EXPECT_EQ(deployed_only, host_entrants)
        << "only the two deployed heroes enter the level (host mirror)";
    EXPECT_EQ(deployed_only, join_entrants)
        << "only the two deployed heroes enter the level (join mirror)";
    EXPECT_EQ(2, host_peak) << "no third hero body is ever replicated (host)";
    EXPECT_EQ(2, join_peak) << "no third hero body is ever replicated (join)";

    // The benched member is still in the host's save, flag intact.
    ASSERT_NE(nullptr, host_save.team_list[1]);
    EXPECT_FALSE(host_save.team_list[1]->deployed);
    EXPECT_EQ("Reserve", host_save.team_list[1]->name);
}

// §4.6/§4.8 "curses share persists": a WON networked curses session banks
// baseline + this machine's deploy-ratio SHARE into the active-company slot
// on disk, through the exact production call (run_level_loop ends the level
// and invokes commit_result_to_save -> persist_curses_networked_win). This
// fixture explicitly puts BOTH machines' heroes on money team 0 (owners 0 and
// 1, one deployed character each), so the pot splits 2 ways with the remainder going
// to the lowest player index (the host) — and the two shares CONSERVE to
// exactly the whole pot on the (process-shared) save0 file.
TEST(CursesNetwork, networked_win_persists_deploy_share_to_company_save)
{
    ASSERT_EQ("save0", og::data::active_company_slot())
        << "the suite listener must have restored the default slot";

    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host Hero");
    init_team_save(join_save, 0, FAMILY_ELF, "Join Hero");
    // Together mode is a HOST setting (the lobby settings ride the host save).
    // It shares seat controls, but each fighter keeps its combat/team color.
    host_save.allied_mode = 1;
    // Distinct private save slots (host slot 0, joiner slot 1) so the two
    // machines' roster merges land side by side in the shared save0 file.
    join_save.team_list[1] = std::move(join_save.team_list[0]);

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr) << "allied host session should start";
    ASSERT_NE(game.join_session, nullptr) << "allied join session should start";
    advance_all(*game.host_session, *game.join_session, 30);

    // The company baseline this machine's shares are banked on top of. The
    // merge overlays each machine's own PRE-SESSION slots, so the disk roster
    // must (as in production) still hold the brought characters — seed stale
    // copies at the two private slots for the win merges to overwrite.
    SaveData base;
    base.reset();
    base.current_campaign = "gladiator";
    base.scen_num = 1;
    base.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    base.team_list[0]->name = "Stale Host";
    base.team_list[0]->teamnum = 0;
    base.team_list[1] = std::make_unique<guy>(FAMILY_ELF);
    base.team_list[1]->name = "Stale Join";
    base.team_list[1]->teamnum = 1;
    base.team_size = 2;
    for (std::size_t team = 0; team < std::size(base.m_totalcash); ++team) {
        base.m_totalcash[team] = 5000u + 100u * static_cast<std::uint32_t>(team);
        base.m_totalscore[team] = 7000u + 100u * static_cast<std::uint32_t>(team);
    }
    ASSERT_TRUE(base.save("save0"));

    // A mid-level commit is a NO-OP (the genuine-win gate): nothing banks
    // before the level actually ends with a win.
    game.host_session->commit_result_to_save();
    {
        SaveData untouched;
        ASSERT_EQ(SaveDataIoError::None, untouched.load_with_error("save0"));
        EXPECT_EQ(base.m_totalcash[0], untouched.m_totalcash[0])
            << "an unfinished level must not bank any share";
        EXPECT_EQ(1, static_cast<int>(untouched.scen_num));
    }

    // Force the deterministic win on the authoritative world: pin the pot
    // (m_score[0] = 123 -> score delta 123, cash delta 246 + time bonus) and
    // clear exits + foes, then pump until BOTH machines report the end.
    const int slain =
        curses_network_testing_force_server_win(*game.host_session, 123u);
    ASSERT_GT(slain, 0) << "level 1 should contain foes to clear";
    bool both_ended = false;
    for (int round = 0; round < 400 && !both_ended; ++round) {
        advance_all(*game.host_session, *game.join_session, 5);
        both_ended =
            game.host_session->ended() && game.join_session->ended();
    }
    ASSERT_TRUE(both_ended) << "the forced win must end both sessions";
    EXPECT_EQ(0, game.host_session->ending()) << "a genuine win, not an abort";
    EXPECT_EQ(0, game.join_session->ending());
    EXPECT_EQ(2, game.host_session->next_level());

    // HOST commit through the production loop tail: run_level_loop sees the
    // ended session, breaks, and calls commit_result_to_save (the §4.6 curses
    // share persist).
    HeadlessTerminal term(24, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    const GameRunResult host_result = run_level_loop(
        *game.host_session, term, clock, input, renderer,
        LevelLoopOptions{.max_frames = 20, .no_pacing = true, .render = false});
    ASSERT_TRUE(host_result.ended);
    ASSERT_EQ(0, host_result.ending);

    std::uint32_t host_cash_delta = 0;
    {
        SaveData after_host;
        ASSERT_EQ(SaveDataIoError::None, after_host.load_with_error("save0"));
        ASSERT_GE(after_host.m_totalcash[0], base.m_totalcash[0]);
        host_cash_delta = after_host.m_totalcash[0] - base.m_totalcash[0];
        // Two contributors, one each: score 123 splits 61/61 with the
        // remainder to the LOWEST player index — the host (player 0) banks 62.
        EXPECT_EQ(base.m_totalscore[0] + 62u, after_host.m_totalscore[0])
            << "host score share = floor(123/2) + remainder";
        for (std::size_t team = 1; team < std::size(after_host.m_totalcash);
             ++team) {
            EXPECT_EQ(base.m_totalcash[team], after_host.m_totalcash[team])
                << "teams without contributors stay at the disk baseline";
            EXPECT_EQ(base.m_totalscore[team], after_host.m_totalscore[team]);
        }
        EXPECT_EQ(2, static_cast<int>(after_host.scen_num))
            << "the machine's own campaign cursor advances";
        EXPECT_TRUE(after_host.is_level_completed(1))
            << "a deployed machine earns completion credit (§4.7)";
    }

    // JOINER commit through the same production loop tail: banks ITS share on
    // top of the (already host-credited) shared save0 file.
    const GameRunResult join_result = run_level_loop(
        *game.join_session, term, clock, input, renderer,
        LevelLoopOptions{.max_frames = 20, .no_pacing = true, .render = false});
    ASSERT_TRUE(join_result.ended);
    ASSERT_EQ(0, join_result.ending);

    {
        SaveData after_both;
        ASSERT_EQ(SaveDataIoError::None, after_both.load_with_error("save0"));
        const std::uint32_t total_cash_delta =
            after_both.m_totalcash[0] - base.m_totalcash[0];
        // §4.6 CONSERVATION: the two deploy-ratio shares sum to exactly the
        // whole pot — never the v7 duplicated-pot overlay (which would have
        // banked the full delta twice, or the session's absolute totals).
        EXPECT_EQ(base.m_totalscore[0] + 123u, after_both.m_totalscore[0])
            << "score shares conserve to the exact pinned pot";
        EXPECT_GE(total_cash_delta, 246u)
            << "cash pot = 2x score + first-win time bonus";
        EXPECT_EQ(total_cash_delta - total_cash_delta / 2u, host_cash_delta)
            << "host (lowest player index) banked the remainder half, the "
               "joiner the floor half — the split conserves ONLY if both "
               "machines sized the pot identically from the synced state";
        // Both machines merged their own hero at its own private slot.
        ASSERT_NE(nullptr, after_both.team_list[0]);
        EXPECT_EQ("Host Hero", after_both.team_list[0]->name);
        ASSERT_NE(nullptr, after_both.team_list[1]);
        EXPECT_EQ("Join Hero", after_both.team_list[1]->name);
        EXPECT_TRUE(after_both.is_level_completed(1));
        EXPECT_EQ(2, static_cast<int>(after_both.scen_num));
    }
}

// ---------------------------------------------------------------------------
// V5 Option A — the curses networked HOST plays under its own history. The
// authoritative session save is seeded from the host machine's active company
// save (completed set, campaign decision book, cursor, and the transient
// replay arm), so a hosting player means the same thing from every client:
// VISIT purges, REPLAY restores, campaign vars reach the hosted world, and
// completion in another campaign never bleeds through.
// ---------------------------------------------------------------------------

namespace {

int count_hostile_livings(const GameWorld& world)
{
    int hostiles = 0;
    for (const auto& up : world.oblist) {
        const walker* e = up.get();
        if (e != nullptr && !e->dead() && e->query_order() == Order::Living &&
            e->team_num() != 0 && e->myguy == nullptr)
            ++hostiles;
    }
    return hostiles;
}

const walker* find_living_named(const GameWorld& world, const std::string& name,
                                int nth = 0)
{
    int seen = 0;
    for (const auto& up : world.oblist) {
        const walker* e = up.get();
        if (e != nullptr && e->query_order() == Order::Living &&
            e->stats() != nullptr && e->stats()->name == name) {
            if (seen == nth)
                return e;
            ++seen;
        }
    }
    return nullptr;
}

} // namespace

// V5 consequence (a) + the point-3 trap's curses direction: a host whose
// company save marks the negotiated level completed, UNARMED, hosts the
// classic cleared walk-through — the purge fires on the authoritative world
// and the seeded save stays unarmed (VISIT means VISIT from a curses host;
// the dedicated server's auto-arm must not run for a player-seeded session).
TEST(CursesNetwork, host_history_completed_unarmed_landing_purges_for_the_table)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    // The host cleared level 1 and its cursor sits on it via a plain write —
    // the VISIT posture.
    host_save.add_level_completed("gladiator", 1);
    host_save.scen_num = 1;

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    const SaveData* const server_save =
        curses_network_testing_host_server_save(*game.host_session);
    ASSERT_NE(nullptr, server_save);
    EXPECT_TRUE(server_save->is_level_completed(1))
        << "the host's completed set must reach the authoritative session";
    EXPECT_EQ(0, static_cast<int>(server_save->replay_level))
        << "point-3 trap: a player-seeded session must NOT auto-arm — "
           "unarmed + completed is a VISIT";

    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    EXPECT_EQ(0, count_hostile_livings(*server_world))
        << "the completed-level purge fires for the whole table";

    advance_all(*game.host_session, *game.join_session, 30);
    EXPECT_EQ(0, count_hostile_livings(game.host_session->mirror_world()));
    EXPECT_EQ(0, count_hostile_livings(game.join_session->mirror_world()))
        << "the joiner sees the host's cleared walk-through";
}

// V5 consequence (b): the host's REPLAY arm reaches the authoritative load
// (restored census), the win fold restores the origin, and the networked
// persist writes the restored cursor to every machine's company file — the
// host's own write must already carry it (the joiner-side arm alone must not
// mask a host that follows the walked exit).
TEST(CursesNetwork, host_history_replay_restores_census_and_cursor_home)
{
    ASSERT_EQ("save0", og::data::active_company_slot());

    // The shared on-disk company: level 1 beaten, campaign position at 3.
    // The host machine persists into it AND the joiner seeds from it.
    SaveData base;
    base.reset();
    base.current_campaign = "gladiator";
    base.add_level_completed("gladiator", 1);
    base.scen_num = 3;
    base.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    base.team_list[0]->name = "Stale Host";
    base.team_list[0]->teamnum = 0;
    base.team_list[1] = std::make_unique<guy>(FAMILY_ELF);
    base.team_list[1]->name = "Stale Join";
    base.team_list[1]->teamnum = 0;
    base.team_size = 2;
    ASSERT_TRUE(base.save("save0"));

    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host Hero");
    init_team_save(join_save, 0, FAMILY_ELF, "Join Hero");
    host_save.allied_mode = 1;
    join_save.team_list[1] = std::move(join_save.team_list[0]);
    // The host's own history + the REPLAY press: cleared 1, cursor at 3,
    // arm moves the cursor onto the level with origin = 3.
    host_save.add_level_completed("gladiator", 1);
    host_save.scen_num = 3;
    host_save.arm_replay(1);
    ASSERT_EQ(1, static_cast<int>(host_save.scen_num));

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    // The arm reached the authoritative session and the census is restored.
    const SaveData* const server_save =
        curses_network_testing_host_server_save(*game.host_session);
    ASSERT_NE(nullptr, server_save);
    EXPECT_TRUE(server_save->replay_armed_for(1))
        << "the host's REPLAY intent must reach the authoritative load";
    EXPECT_EQ(3, static_cast<int>(server_save->replay_origin));
    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    EXPECT_EQ(12, count_hostile_livings(*server_world))
        << "an armed replay re-fights the restored level";

    advance_all(*game.host_session, *game.join_session, 30);

    // Win the excursion and commit each machine through the production tail.
    const int slain =
        curses_network_testing_force_server_win(*game.host_session, 123u);
    ASSERT_GT(slain, 0);
    bool both_ended = false;
    for (int round = 0; round < 400 && !both_ended; ++round) {
        advance_all(*game.host_session, *game.join_session, 5);
        both_ended =
            game.host_session->ended() && game.join_session->ended();
    }
    ASSERT_TRUE(both_ended);
    ASSERT_EQ(0, game.host_session->ending());

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    const GameRunResult host_result = run_level_loop(
        *game.host_session, term, clock, input, renderer,
        LevelLoopOptions{.max_frames = 20, .no_pacing = true, .render = false});
    ASSERT_TRUE(host_result.ended);
    {
        SaveData after_host;
        ASSERT_EQ(SaveDataIoError::None, after_host.load_with_error("save0"));
        EXPECT_EQ(3, static_cast<int>(after_host.scen_num))
            << "the HOST machine's persist must already carry the restored "
               "cursor — a replay never rewrites the campaign position";
        EXPECT_TRUE(after_host.is_level_completed(1));
    }

    const GameRunResult join_result = run_level_loop(
        *game.join_session, term, clock, input, renderer,
        LevelLoopOptions{.max_frames = 20, .no_pacing = true, .render = false});
    ASSERT_TRUE(join_result.ended);
    {
        SaveData after_both;
        ASSERT_EQ(SaveDataIoError::None, after_both.load_with_error("save0"));
        EXPECT_EQ(3, static_cast<int>(after_both.scen_num))
            << "the joiner's own lobby-config arm restores the same origin "
               "(cursor home on every machine)";
        EXPECT_TRUE(after_both.is_level_completed(1));
    }
}

// V5 consequence (c), the SDL-host-parity feature: the host company's
// campaign decision book reaches the hosted authoritative world — westlands
// watch_paid=900 spawns the Watch (Wall-Warden + two Watchmen, team 0)
// through the hosted path, and the ledger line reaches the host's display.
TEST(CursesNetwork, host_history_campaign_vars_reach_the_hosted_world)
{
    MountRestore mount_restore;

    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    host_save.current_campaign = "westlands";
    host_save.scen_num = 15;
    ASSERT_TRUE(host_save.campaign_state_set("westlands", "watch_paid", 900));
    join_save.current_campaign = "westlands";
    join_save.scen_num = 15;

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    const auto& vars = server_world->campaign_vars;
    EXPECT_NE(vars.end(),
              std::find(vars.begin(), vars.end(),
                        std::pair<std::string, std::int32_t>("watch_paid",
                                                             900)))
        << "the seeded decision book must reach the authoritative world";

    advance_all(*game.host_session, *game.join_session, 10);

    const walker* const warden = find_living_named(*server_world,
                                                   "Wall-Warden");
    ASSERT_NE(nullptr, warden)
        << "the paid Watch musters on the hosted authoritative sim";
    EXPECT_EQ(0, static_cast<int>(warden->team_num()));
    EXPECT_NE(nullptr, find_living_named(*server_world, "Watchman", 0));
    EXPECT_NE(nullptr, find_living_named(*server_world, "Watchman", 1));

    // The spawned Watch replicates to the table: every mirror holds the same
    // count of team-0 NPC livings (guy names do not ride snapshots, so pin
    // the census, not the names). The tick-1 notification TEXT arrives too
    // since the level-start launch gate (#239) — pinned separately by
    // tick_one_script_notifications_reach_the_hosted_table below.
    const auto count_team0_npcs = [](const GameWorld& world) {
        int count = 0;
        for (const auto& up : world.oblist) {
            const walker* e = up.get();
            if (e != nullptr && !e->dead() &&
                e->query_order() == Order::Living && e->team_num() == 0 &&
                e->myguy == nullptr)
                ++count;
        }
        return count;
    };
    const int authoritative_npcs = count_team0_npcs(*server_world);
    EXPECT_GE(authoritative_npcs, 3) << "the Watch itself is three swords";
    EXPECT_EQ(authoritative_npcs,
              count_team0_npcs(game.host_session->mirror_world()));
    EXPECT_EQ(authoritative_npcs,
              count_team0_npcs(game.join_session->mirror_world()))
        << "the joiner's table shows the host's consequence";
}

// #239 (the reporter's flagship): notifications fired by a level script on
// its first tick must reach every participant of a hosted table. The Deeping
// Wall with watch_paid=900 spawns the Watch AND prints the ledger line; the
// entities always rode the initial keyframe, but the tick-1 text was drained
// while every client was still mid-handshake and silently dropped. The
// level-start launch gate holds tick 1 (and the batch) until each seeded
// client confirms ready, so the line now reaches host and joiner alike.
TEST(CursesNetwork, tick_one_script_notifications_reach_the_hosted_table)
{
    MountRestore mount_restore;

    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    host_save.current_campaign = "westlands";
    host_save.scen_num = 15;
    ASSERT_TRUE(host_save.campaign_state_set("westlands", "watch_paid", 900));
    join_save.current_campaign = "westlands";
    join_save.scen_num = 15;

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    advance_all(*game.host_session, *game.join_session, 10);

    const std::string ledger_line = "The Watch remembers its wages.";
    const std::vector<std::string> host_messages =
        game.host_session->drain_messages();
    const std::vector<std::string> join_messages =
        game.join_session->drain_messages();
    EXPECT_NE(host_messages.end(),
              std::find(host_messages.begin(), host_messages.end(),
                        ledger_line))
        << "the host display must show the tick-1 ledger line";
    EXPECT_NE(join_messages.end(),
              std::find(join_messages.begin(), join_messages.end(),
                        ledger_line))
        << "the joiner must show the tick-1 ledger line";
}

// #239, the curses-local variant: a single machine with no network at all
// also dropped tick-1 script notifications — the constructor's first pumped
// step ticked, seeded the mirror during its broadcast (resetting the early
// client_ready), and drained the batch into nobody. With the pre-pump seed
// plus the launch gate, the mirror is confirmed before tick 1 drains.
TEST(CursesNetwork, tick_one_script_notifications_reach_the_local_session)
{
    MountRestore mount_restore;

    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Solo");
    save.current_campaign = "westlands";
    save.scen_num = 15;
    ASSERT_TRUE(save.campaign_state_set("westlands", "watch_paid", 900));

    std::string err;
    std::unique_ptr<CursesGameSession> session =
        make_local_session(save, /*difficulty=*/1, &err);
    ASSERT_NE(session, nullptr) << "make_local_session failed: " << err;

    for (int i = 0; i < 6; ++i)
        session->advance();

    const std::string ledger_line = "The Watch remembers its wages.";
    const std::vector<std::string> messages = session->drain_messages();
    EXPECT_NE(messages.end(),
              std::find(messages.begin(), messages.end(), ledger_line))
        << "the local mirror must show the tick-1 ledger line";
}

// V5 consequence (d): completed_levels is campaign-keyed — a level id
// completed in ANOTHER campaign never purges this one on the hosted path.
TEST(CursesNetwork, host_history_foreign_campaign_completion_never_purges)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    // Level id 1 cleared in the imaginations campaign; hosting GLADIATOR 1.
    host_save.add_level_completed("imaginations", 1);
    host_save.scen_num = 1;

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    const SaveData* const server_save =
        curses_network_testing_host_server_save(*game.host_session);
    ASSERT_NE(nullptr, server_save);
    EXPECT_FALSE(server_save->is_level_completed(1))
        << "completion is campaign-keyed";
    EXPECT_EQ(0, static_cast<int>(server_save->replay_level));
    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    EXPECT_EQ(12, count_hostile_livings(*server_world))
        << "a foreign campaign's completion must not purge this one";
}

TEST(CursesNetwork, both_players_follow_distinct_avatars)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    advance_all(*game.host_session, *game.join_session, 30);

    const std::uint32_t host_avatar = game.host_session->followed_entity_id();
    const std::uint32_t join_avatar = game.join_session->followed_entity_id();
    ASSERT_NE(host_avatar, 0u) << "host should follow its player avatar";
    ASSERT_NE(join_avatar, 0u) << "joiner should follow its player avatar";
    EXPECT_NE(host_avatar, join_avatar)
        << "the two players should control different avatars";

    // The avatars are present on both mirrors (server-authoritative).
    EXPECT_NE(game.join_session->mirror_world().find_by_id(host_avatar), nullptr);
    EXPECT_NE(game.host_session->mirror_world().find_by_id(join_avatar), nullptr);
}

// §4.5 curses follow parity: when the joiner's whole team dies while the
// host's stays alive, the joiner's seat goes null (the bound-team wipe
// suppression keeps the level running), the session auto-enters follow mode
// on the host's hero, the HUD renders "(following Host)", and the seat's
// SwitchChar binding cycles the watched target through the shared
// follow-target selectors. Camera-only: nothing here claims control.
TEST(CursesNetwork, joiner_follows_after_team_wipe_and_switch_char_cycles)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 30);

    // Before the wipe: the joiner follows its own avatar, no follow caption.
    EXPECT_FALSE(game.join_session->follow_engaged());
    const std::uint32_t own_avatar = game.join_session->followed_entity_id();
    ASSERT_NE(0u, own_avatar);

    // Wipe the joiner's ENTIRE team on the authoritative server (troops on
    // its team would otherwise be claimed by the shared-pool reacquire).
    ASSERT_GE(og::curses::curses_network_testing_clear_server_team(
                  *game.host_session, 1),
              1);

    bool engaged = false;
    for (int i = 0; i < 120 && !engaged; ++i) {
        advance_all(*game.host_session, *game.join_session, 1);
        engaged = game.join_session->follow_engaged();
    }
    ASSERT_TRUE(engaged) << "the joiner's null seat must auto-enter follow mode";
    EXPECT_FALSE(game.join_session->ended())
        << "the host's living team keeps the level running";
    EXPECT_FALSE(game.host_session->follow_engaged())
        << "the host still controls its own hero";

    // Default target: the lowest player index with a live controlled walker
    // — the host's hero, wearing its OWNER's replicated user tag.
    const std::uint32_t followed = game.join_session->followed_entity_id();
    ASSERT_NE(0u, followed);
    EXPECT_NE(own_avatar, followed);
    {
        const walker* w =
            game.join_session->mirror_world().find_by_id(followed);
        ASSERT_NE(nullptr, w);
        EXPECT_FALSE(w->dead());
        ASSERT_NE(nullptr, w->myguy);
        EXPECT_EQ("Host", w->myguy->name);
        EXPECT_NE(-1, static_cast<int>(w->user()));
    }

    // The HUD captions the watched target.
    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, game.join_session->mirror_world(),
                  game.join_session->followed_entity_id(),
                  game.join_session->follow_engaged());
    EXPECT_NE(term.text_row(0).find("(following Host)"), std::string::npos)
        << "row 0 must caption the watched target; got: " << term.text_row(0);

    // SwitchChar cycles the watched target (the any-living fallback reaches
    // the scenario troops once the host hero is the current target).
    InputState cycle;
    cycle.players[0].held[static_cast<int>(InputAction::SwitchChar)] = true;
    cycle.players[0].pressed[static_cast<int>(InputAction::SwitchChar)] = true;
    game.join_session->send_input(cycle);
    game.host_session->send_input(InputState{});
    game.host_session->advance();
    game.join_session->advance();

    const std::uint32_t cycled = game.join_session->followed_entity_id();
    ASSERT_NE(0u, cycled);
    EXPECT_NE(followed, cycled) << "SwitchChar must move the watched target";
    EXPECT_TRUE(game.join_session->follow_engaged());
    {
        const walker* w = game.join_session->mirror_world().find_by_id(cycled);
        ASSERT_NE(nullptr, w);
        EXPECT_FALSE(w->dead());
    }
}

// §4.5 curses follow: when the WATCHED target dies, the camera advances to
// the next follow target after the corpse (og::sim::next_follow_target_id),
// never resting on the corpse. A hero's corpse persists in the mirror (an
// anonymous troop is erased with its death, so only a hero can be watched
// while dead), which makes the retarget observable. The host plays team 2 so
// the scenario's awake team-0 troops outlive the kill: the next target is a
// live troop, which the legacy own-seat resolution (the joiner's wiped seat)
// can never name. Ids are held across ticks, never walker*. Paired control:
// joiner_follows_after_team_wipe_and_switch_char_cycles above, where the
// watched hero stays alive and the camera stays on it.
TEST(CursesNetwork, joiner_follow_advances_past_a_watched_hero_that_dies)
{
    SaveData host_save;
    SaveData join_save;
    constexpr short kHostTeam = 2;
    init_team_save(host_save, kHostTeam, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 30);

    ASSERT_GE(og::curses::curses_network_testing_clear_server_team(
                  *game.host_session, 1),
              1);
    bool engaged = false;
    for (int i = 0; i < 120 && !engaged; ++i) {
        advance_all(*game.host_session, *game.join_session, 1);
        engaged = game.join_session->follow_engaged();
    }
    ASSERT_TRUE(engaged);
    const std::uint32_t watched = game.join_session->followed_entity_id();
    ASSERT_NE(0u, watched);
    {
        const walker* w =
            game.join_session->mirror_world().find_by_id(watched);
        ASSERT_NE(nullptr, w);
        ASSERT_FALSE(w->dead());
        ASSERT_NE(nullptr, w->myguy);
        ASSERT_EQ("Host", w->myguy->name) << "the joiner watches the host's hero";
    }

    // Kill the watched hero's team on the authoritative server.
    ASSERT_GE(og::curses::curses_network_testing_clear_server_team(
                  *game.host_session, kHostTeam),
              1);
    bool watched_dead = false;
    std::uint32_t expected = 0;
    for (int i = 0; i < 120 && !watched_dead; ++i) {
        advance_all(*game.host_session, *game.join_session, 1);
        walker* const corpse =
            game.join_session->mirror_world().find_by_id(watched);
        ASSERT_NE(nullptr, corpse) << "a hero's corpse persists in the mirror";
        watched_dead = corpse->dead();
        if (watched_dead)
            expected = og::sim::next_follow_target_id(
                game.join_session->mirror_world(), corpse, false);
    }
    ASSERT_TRUE(watched_dead) << "the server kill must reach the mirror";
    ASSERT_NE(0u, expected) << "an awake scenario troop outlives the kill";
    ASSERT_NE(watched, expected);

    EXPECT_TRUE(game.join_session->follow_engaged());
    const std::uint32_t followed = game.join_session->followed_entity_id();
    EXPECT_EQ(expected, followed)
        << "a dead watched target advances to the next follow target";
    const walker* const now =
        game.join_session->mirror_world().find_by_id(followed);
    ASSERT_NE(nullptr, now);
    EXPECT_FALSE(now->dead()) << "the camera never rests on a corpse";
}

TEST(CursesNetwork, host_input_propagates_to_joiner_mirror)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);

    // Settle the initial keyframe.
    advance_all(*game.host_session, *game.join_session, 10);

    const std::uint32_t host_avatar = game.host_session->followed_entity_id();
    ASSERT_NE(host_avatar, 0u);

    {
        const walker* w =
            game.join_session->mirror_world().find_by_id(host_avatar);
        ASSERT_NE(nullptr, w) << "the joiner must see the host's avatar";
    }

    // The host drives its avatar; try several directions until the joiner's
    // mirror reflects movement (open ground exists around the spawn). The
    // avatar must STILL BE THERE under the same id at every sample -- a
    // replication break that drops it used to read as "moved".
    const InputAction dirs[] = {InputAction::MoveRight, InputAction::MoveDown,
                                InputAction::MoveLeft, InputAction::MoveUp};
    bool moved = false;
    InputAction moved_dir = InputAction::MoveRight;
    std::pair<int, int> dir_start{0, 0};
    std::pair<int, int> after{0, 0};
    for (InputAction dir : dirs) {
        {
            const walker* w =
                game.join_session->mirror_world().find_by_id(host_avatar);
            ASSERT_NE(nullptr, w) << "the host avatar left the joiner's mirror";
            dir_start = {w->xpos(), w->ypos()};
        }
        for (int i = 0; i < 40 && !moved; ++i) {
            InputState host_in;
            host_in.players[0].held[static_cast<int>(dir)] = true;
            host_in.players[0].pressed[static_cast<int>(dir)] = (i == 0);
            InputState idle;
            game.host_session->send_input(host_in);
            game.join_session->send_input(idle);
            game.host_session->advance();
            game.join_session->advance();
            const walker* w =
                game.join_session->mirror_world().find_by_id(host_avatar);
            ASSERT_NE(nullptr, w)
                << "the host avatar left the joiner's mirror at frame " << i;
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
    ASSERT_TRUE(moved)
        << "the host's movement should propagate to the joiner's mirror world";

    // ...and it propagates along the PRESSED axis (PlayerInput::move_x/move_y:
    // Right +x, Left -x, Down +y, Up -y). The orthogonal axis stays unpinned.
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

TEST(CursesNetwork, take_session_is_idempotent)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);

    // The session was already taken inside negotiate_and_start; a second take on
    // the same lobby must not rebuild a duplicate session over the live transport.
    EXPECT_EQ(game.host_lobby->take_session(), nullptr)
        << "a session can only be taken once";
    EXPECT_EQ(game.join_lobby->take_session(), nullptr);
}

TEST(CursesNetwork, host_start_via_s_key)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    // Converge the roster.
    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }

    // §4.3: the joiner readies so the host's GO is accepted.
    ready_curses_joiner(*host_lobby, *join_lobby, host_term, join_term, clock);

    // Pressing 's' on the host terminal requests the start (no direct call).
    host_term.push_char(U's');
    bool host_started = false;
    bool join_started = false;
    for (int i = 0; i < 200 && !(host_started && join_started); ++i) {
        host_started = host_lobby->poll(host_term, clock) || host_started;
        join_started = join_lobby->poll(join_term, clock) || join_started;
    }
    EXPECT_TRUE(host_started) << "the 's' key should start the game on the host";
    EXPECT_TRUE(join_started) << "the joiner should observe the start";

    // The host status shows itself flagged as the local player.
    bool saw_you_marker = false;
    for (const std::string& s : host_lobby->status_lines()) {
        if (s.find("[you]") != std::string::npos)
            saw_you_marker = true;
    }
    EXPECT_TRUE(saw_you_marker) << "the host roster should flag the local player";
}

TEST(CursesNetwork, host_start_via_uppercase_s_and_enter)
{
    for (const Key key : {Key::character(U'S'), Key::special(KeyCode::Enter)}) {
        SaveData host_save;
        SaveData join_save;
        init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
        init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

        auto server = og::sim::InProcessTransport::create_server();
        server->accept_connections();
        auto host_client = server->create_client_transport();
        auto join_client = server->create_client_transport();

        auto host_lobby = make_host_lobby_over_transport_for_testing(
            host_save, 1, server, host_client);
        auto join_lobby = make_join_lobby_over_transport_for_testing(
            join_save, 1, join_client, join_client->local_peer_id());

        HeadlessTerminal host_term(24, 80);
        HeadlessTerminal join_term(24, 80);
        FakeClock clock;

        for (int i = 0; i < 200; ++i) {
            host_lobby->poll(host_term, clock);
            join_lobby->poll(join_term, clock);
        }

        // §4.3: the joiner readies so the host's GO is accepted.
        ready_curses_joiner(*host_lobby, *join_lobby, host_term, join_term, clock);

        host_term.push_key(key);
        bool host_started = false;
        bool join_started = false;
        for (int i = 0; i < 200 && !(host_started && join_started); ++i) {
            host_started = host_lobby->poll(host_term, clock) || host_started;
            join_started = join_lobby->poll(join_term, clock) || join_started;
        }
        EXPECT_TRUE(host_started);
        EXPECT_TRUE(join_started);
    }
}

TEST(CursesNetwork, host_lobby_status_uses_default_campaign_and_team_fallback)
{
    SaveData save;
    init_team_save(save, 2, FAMILY_ELF, "Fallback");
    save.current_campaign.clear();
    save.my_team = MAX_PLAYERS;

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);

    // The empty campaign id falls back to the default campaign, shown by its
    // human title (io_init installed the package, so the lookup succeeds).
    EXPECT_TRUE(status_contains(*lobby, "Campaign: Gladiator"));
    EXPECT_TRUE(status_contains(*lobby, "(BLUE)"));
    EXPECT_TRUE(status_contains(*lobby, "[host]"));
}

TEST(CursesNetwork, lobby_team_key_cycles_the_selected_owned_seat)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Keyboard");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 90);
    FakeClock clock;
    lobby->poll(term, clock);
    const std::vector<std::uint8_t> local = lobby->local_player_indices();
    ASSERT_EQ(1u, local.size());

    term.push_char(U't');
    lobby->poll(term, clock);
    const auto players = lobby->players();
    const auto mine = std::find_if(
        players.begin(), players.end(),
        [&local](const og::sim::LobbyPlayer& player) {
            return player.player_index == local.front();
        });
    ASSERT_NE(mine, players.end());
    EXPECT_EQ(1, mine->team);
    EXPECT_NE(term.text_row(term.rows() - 1).find("[</>] seat"),
              std::string::npos);

    term.push_char(U'<');
    lobby->poll(term, clock);
    EXPECT_TRUE(status_contains(*lobby, "Selected P1"));
    term.push_special(KeyCode::Right);
    lobby->poll(term, clock);
    EXPECT_TRUE(status_contains(*lobby, "Selected P1"));
}

// Amendment B8: no value the LINEUP band can hold deactivates a team, so
// nothing on it narrows the seat domain either — the 't' key walks the
// campaign's whole authored domain and wraps there. This test used to press
// BOTS: OFF onto two teams and pin the two-team wrap that produced; the OFF
// value is gone and the seat domain is the authored mask again, so the same
// keystrokes now have to walk all four.
TEST(CursesNetwork, lobby_team_key_walks_the_domain_no_band_can_narrow)
{
    MountRestore mount_restore;

    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "CTF Keyboard");
    // The shared-teams rule rides the wire since protocol v12, derived from
    // the campaign's matchup: versus yaml key — the shipped modes campaign
    // is the versus campaign.
    save.current_campaign = "modes";
    // The strongest thing the band can say about teams 3 and 4: no squad at
    // all, and none of the map's own units either. Neither is a seat rule.
    save.fill[2] = og::sim::kFillNone;
    save.fill[3] = og::sim::kFillNone;
    save.map_units[2] = og::sim::kMapUnitsOff;
    save.map_units[3] = og::sim::kMapUnitsOff;

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 90);
    FakeClock clock;
    lobby->poll(term, clock);
    const std::vector<std::uint8_t> local = lobby->local_player_indices();
    ASSERT_EQ(1u, local.size());

    const auto local_team = [&]() -> short {
        for (const og::sim::LobbyPlayer& player : lobby->players()) {
            if (player.player_index == local.front())
                return player.team;
        }
        return -1;
    };

    term.push_char(U't');
    lobby->poll(term, clock);
    EXPECT_EQ(1, local_team());
    term.push_char(U't');
    lobby->poll(term, clock);
    EXPECT_EQ(2, local_team())
        << "FILL: NONE is not a seat rule: team 3 is still sittable";
    term.push_char(U't');
    lobby->poll(term, clock);
    EXPECT_EQ(3, local_team());
    term.push_char(U't');
    lobby->poll(term, clock);
    EXPECT_EQ(0, local_team()) << "and the walk wraps at the end of it";
}

// Lobby team cycling on a JOINER: a second 't' while the first request is
// still unechoed cycles from the last REQUESTED team, not from the stale
// replicated one. Only the joiner is polled between the presses, so the host
// never processes the first request and the echo check in
// request_seat_team_change fails, leaving it pending. The band is read BEFORE
// the host is pumped (pumping first would echo the request and clear the
// pending state, and the stale-team path would be the one exercised). The
// paired control is the host's own echo-per-press walk,
// lobby_team_key_walks_the_domain_no_band_can_narrow.
TEST(CursesNetwork, joiner_second_team_press_cycles_from_the_pending_request)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();
    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());
    ASSERT_NE(host_lobby, nullptr);
    ASSERT_NE(join_lobby, nullptr);

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    bool converged = false;
    for (int i = 0; i < 200 && !converged; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        converged = host_lobby->players().size() == 2 &&
            join_lobby->players().size() == 2;
    }
    ASSERT_TRUE(converged);

    const std::vector<std::uint8_t> local = join_lobby->local_player_indices();
    ASSERT_EQ(1u, local.size());
    const auto team_of = [&local](const CursesLobby& lobby) -> short {
        for (const og::sim::LobbyPlayer& player : lobby.players()) {
            if (player.player_index == local.front())
                return static_cast<short>(player.team);
        }
        return -1;
    };
    ASSERT_EQ(1, team_of(*join_lobby));
    const std::string seat_label =
        std::format("Requested P{} -> ", local.front() + 1);

    join_term.push_char(U't');
    join_lobby->poll(join_term, clock);
    ASSERT_TRUE(status_contains(
        *join_lobby, seat_label + og::sim::team_color_name(2)))
        << "the first press requests one step on and stays pending";
    ASSERT_EQ(1, team_of(*join_lobby)) << "no echo: the host was not polled";

    join_term.push_char(U't');
    join_lobby->poll(join_term, clock);
    EXPECT_TRUE(status_contains(
        *join_lobby, seat_label + og::sim::team_color_name(3)))
        << "the second press must cycle from the pending request (team 2), "
           "not from the stale replicated team 1";
    EXPECT_FALSE(status_contains(
        *join_lobby, seat_label + og::sim::team_color_name(2)));

    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_EQ(3, team_of(*host_lobby))
        << "the authoritative roster lands on the second request";
    EXPECT_EQ(3, team_of(*join_lobby));
    EXPECT_FALSE(status_contains(*join_lobby, seat_label))
        << "the echo clears the pending band";

    host_lobby->cancel();
    join_lobby->cancel();
}

// The lobby "Level:" line reads scenario titles off the LOCAL mount, so when
// the mounted campaign differs from the lobby's campaign it must show the
// bare number — never the local campaign's title for a colliding level
// number (every campaign has a level 1).
TEST(CursesNetwork, lobby_level_title_requires_matching_mount)
{
    MountRestore mount_restore;

    SaveData save;
    init_team_save(save, 2, FAMILY_ELF, "Mismatch");
    save.current_campaign = "modes"; // not the mounted campaign
    save.scen_num = 1; // collides with gladiator's scen1

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();

    auto lobby = make_host_lobby_over_transport_for_testing(save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);

    EXPECT_TRUE(status_contains(*lobby, "Campaign: Multiplayer Arenas"));
    EXPECT_TRUE(status_contains(*lobby, "Level: 1"));
    // The guarded hazard: gladiator's scen1 title must never label a modes
    // lobby's level number.
    EXPECT_FALSE(status_contains(*lobby, "SOUTH OF TALWOOD"))
        << "another campaign's scen1 title must not serve a modes lobby";
    // Staged lobby (#218): hosting STAGES the negotiated campaign during the
    // first poll, which mounts it — the mount converges to the lobby's own
    // campaign, so the titled form resolves under the RIGHT campaign from
    // then on. modes has no scen 1, so the title is modes' own synthetic
    // fallback, not a foreign level's name.
    EXPECT_EQ("modes", get_mounted_campaign())
        << "staging converges the mount onto the lobby's campaign";
    EXPECT_TRUE(status_contains(*lobby, "Level: 1. Level 1"))
        << "the converged mount serves modes' own (synthetic) scen1 title";
}

TEST(CursesNetwork, malformed_join_url_reports_error)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Joiner");

    JoinOptions options;
    options.url = "";
    std::string error;
    std::unique_ptr<CursesLobby> lobby = make_join_lobby(save, options, &error);
    EXPECT_EQ(lobby, nullptr);
    EXPECT_FALSE(error.empty());
}

// Classic lobbies allow cooperative seat assignments: a joiner can choose the
// host's team and the authoritative roster replicates that shared assignment.
TEST(CursesNetwork, classic_lobby_allows_shared_team_request)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        two_players = host_lobby->players().size() == 2;
    }
    ASSERT_TRUE(two_players);

    (void)request_first_seat_team(*join_lobby, 0);
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }

    const auto players = host_lobby->players();
    ASSERT_EQ(2u, players.size());
    short host_team = -1;
    short join_team = -1;
    for (const og::sim::LobbyPlayer& player : players) {
        if (player.is_host)
            host_team = static_cast<short>(player.team);
        else
            join_team = static_cast<short>(player.team);
    }
    EXPECT_EQ(0, host_team);
    EXPECT_EQ(0, join_team) << "classic lobbies allow cooperative seats";

    host_lobby->cancel();
    join_lobby->cancel();
}

// A peer attached to the hosting lobby's transport that never took a lobby
// seat enters the level as a SPECTATOR: the host's GameServer admits it at GO
// and seeds it with the initial setup and a keyframe, while the host plays on
// its own seat. (The LobbyServer keeps an unjoined peer attached until GO:
// "connected but not joined" never blocks a start.)
TEST(CursesNetwork, unjoined_peer_on_the_host_transport_enters_as_a_spectator)
{
    SaveData host_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto watcher = server->create_client_transport();
    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, /*difficulty=*/1, server, host_client,
        kPinnedCursesMatchSeed);
    ASSERT_NE(host_lobby, nullptr);

    HeadlessTerminal host_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 20; ++i)
        host_lobby->poll(host_term, clock);
    ASSERT_EQ(1u, host_lobby->players().size())
        << "the watcher never joined, so the roster is the host alone";

    host_lobby->request_start();
    bool host_ready = false;
    for (int i = 0; i < 200 && !host_ready; ++i)
        host_ready = host_lobby->poll(host_term, clock);
    ASSERT_TRUE(host_ready);
    std::unique_ptr<CursesGameSession> host_session =
        host_lobby->take_session();
    ASSERT_NE(host_session, nullptr);

    bool saw_setup = false;
    bool saw_snapshot = false;
    for (int i = 0; i < 60 && !(saw_setup && saw_snapshot); ++i) {
        host_session->send_input(InputState{});
        host_session->advance();
        for (const og::sim::TypedReceivedMessage& message :
             watcher->poll_typed()) {
            if (message.kind ==
                    og::sim::TypedReceivedMessageKind::InitialSetup &&
                message.initial_setup) {
                saw_setup = true;
                EXPECT_EQ(1, message.initial_setup->current_scenario);
            }
            if (message.kind == og::sim::TypedReceivedMessageKind::Snapshot &&
                message.snapshot)
                saw_snapshot = true;
        }
    }
    EXPECT_TRUE(saw_setup)
        << "an unseated attached peer must be admitted as a spectator and "
           "seeded with the initial setup";
    EXPECT_TRUE(saw_snapshot) << "and a keyframe";
    EXPECT_NE(0u, host_session->followed_entity_id())
        << "the host still plays its own seat";
}

// The terminal lobby exposes the same exact-seat operation as SDL Base Camp:
// a client may target its current global P#, but a foreign P# is rejected
// locally and never turns into a first-seat fallback on the server.
TEST(CursesNetwork, exact_seat_team_request_rejects_foreign_player)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 200 && host_lobby->players().size() != 2; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ASSERT_EQ(2u, host_lobby->players().size());

    const std::vector<std::uint8_t> join_indices =
        join_lobby->local_player_indices();
    ASSERT_EQ(1u, join_indices.size());
    const std::uint8_t join_index = join_indices.front();
    const auto initial_players = host_lobby->players();
    const auto host_it = std::find_if(
        initial_players.begin(), initial_players.end(),
        [join_index](const og::sim::LobbyPlayer& player) {
            return player.player_index != join_index;
        });
    ASSERT_NE(host_it, initial_players.end());

    EXPECT_FALSE(join_lobby->request_seat_team_change(
        host_it->player_index, 2));
    for (int i = 0; i < 20; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    const auto after_foreign = host_lobby->players();
    ASSERT_EQ(initial_players.size(), after_foreign.size());
    for (std::size_t i = 0; i < initial_players.size(); ++i)
        EXPECT_EQ(initial_players[i].team, after_foreign[i].team);

    // A joiner's send is asynchronous, so the immediate bool may be false;
    // the authoritative state after both sides poll must move only its seat.
    (void)join_lobby->request_seat_team_change(join_index, 2);
    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    for (const og::sim::LobbyPlayer& player : host_lobby->players()) {
        if (player.player_index == join_index)
            EXPECT_EQ(2, player.team);
        else
            EXPECT_EQ(host_it->team, player.team);
    }

    host_lobby->cancel();
    join_lobby->cancel();
}

// P# is global, not capped at the four per-machine input slots. Five terminal
// clients prove that exact targeting still reaches P5 and leaves P1-P4 alone.
TEST(CursesNetwork, five_clients_can_change_global_player_five_exactly)
{
    constexpr int kClientCount = 5;
    std::vector<std::unique_ptr<SaveData>> saves;
    std::vector<std::shared_ptr<og::sim::InProcessTransport>> clients;
    std::vector<std::unique_ptr<CursesLobby>> lobbies;
    std::vector<std::unique_ptr<HeadlessTerminal>> terminals;
    saves.reserve(kClientCount);
    clients.reserve(kClientCount);
    lobbies.reserve(kClientCount);
    terminals.reserve(kClientCount);

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    for (int i = 0; i < kClientCount; ++i) {
        auto save = std::make_unique<SaveData>();
        const std::string name = "Client" + std::to_string(i + 1);
        init_team_save(
            *save, static_cast<short>(i % MAX_PLAYERS),
            static_cast<char>(FAMILY_SOLDIER + (i % 2)), name.c_str());
        saves.push_back(std::move(save));
        clients.push_back(server->create_client_transport());
        terminals.push_back(std::make_unique<HeadlessTerminal>(24, 80));
    }

    lobbies.push_back(make_host_lobby_over_transport_for_testing(
        *saves[0], 1, server, clients[0]));
    for (int i = 1; i < kClientCount; ++i) {
        lobbies.push_back(make_join_lobby_over_transport_for_testing(
            *saves[static_cast<std::size_t>(i)], 1,
            clients[static_cast<std::size_t>(i)],
            clients[static_cast<std::size_t>(i)]->local_peer_id()));
    }

    FakeClock clock;
    for (int attempt = 0;
         attempt < 500 &&
             lobbies.front()->players().size() != kClientCount;
         ++attempt)
    {
        for (int i = 0; i < kClientCount; ++i) {
            lobbies[static_cast<std::size_t>(i)]->poll(
                *terminals[static_cast<std::size_t>(i)], clock);
        }
    }
    ASSERT_EQ(kClientCount, lobbies.front()->players().size());

    const std::vector<std::uint8_t> fifth_indices =
        lobbies.back()->local_player_indices();
    ASSERT_EQ(1u, fifth_indices.size());
    ASSERT_GT(fifth_indices.front(), 3u);

    const auto before = lobbies.front()->players();
    const auto target_before = std::find_if(
        before.begin(), before.end(),
        [&fifth_indices](const og::sim::LobbyPlayer& player) {
            return player.player_index == fifth_indices.front();
        });
    ASSERT_NE(target_before, before.end());
    const short target_team =
        static_cast<short>((target_before->team + 1) % MAX_PLAYERS);

    (void)lobbies.back()->request_seat_team_change(
        fifth_indices.front(), target_team);
    for (int attempt = 0; attempt < 300; ++attempt) {
        for (int i = 0; i < kClientCount; ++i) {
            lobbies[static_cast<std::size_t>(i)]->poll(
                *terminals[static_cast<std::size_t>(i)], clock);
        }
    }

    const auto after = lobbies.front()->players();
    ASSERT_EQ(before.size(), after.size());
    for (const og::sim::LobbyPlayer& old_player : before) {
        const auto current = std::find_if(
            after.begin(), after.end(),
            [&old_player](const og::sim::LobbyPlayer& player) {
                return player.seat_id == old_player.seat_id;
            });
        ASSERT_NE(current, after.end());
        EXPECT_EQ(
            old_player.player_index == fifth_indices.front()
                ? target_team
                : old_player.team,
            current->team);
    }

    for (auto& lobby : lobbies)
        lobby->cancel();
}

// CTF-campaign lobbies use the same shared-team rule; the ready flag
// round-trips and shows up as a [ready] tag in the status lines.
TEST(CursesNetwork, ctf_lobby_team_change_and_ready_round_trip)
{
    MountRestore mount_restore;

    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");
    host_save.current_campaign = "ctf"; // shared-team lobby

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        two_players = host_lobby->players().size() == 2;
    }
    ASSERT_TRUE(two_players);

    // Joiner moves onto the host's team (asynchronous: poll both sides).
    (void)request_first_seat_team(*join_lobby, 0);
    bool shared = false;
    for (int i = 0; i < 200 && !shared; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        const auto players = host_lobby->players();
        shared = players.size() == 2 && players[0].team == 0 &&
            players[1].team == 0;
    }
    EXPECT_TRUE(shared) << "CTF lobbies allow two humans on one team";

    // The host's own request is synchronous over the loopback link.
    EXPECT_TRUE(request_first_seat_team(*host_lobby, 1));

    // Ready round trip + the [ready] status tag.
    EXPECT_FALSE(host_lobby->local_ready());
    EXPECT_TRUE(host_lobby->set_ready(true));
    EXPECT_TRUE(host_lobby->local_ready());

    (void)join_lobby->set_ready(true);
    bool join_ready_seen = false;
    for (int i = 0; i < 200 && !join_ready_seen; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        for (const og::sim::LobbyPlayer& player : host_lobby->players()) {
            if (!player.is_host && player.ready)
                join_ready_seen = true;
        }
    }
    EXPECT_TRUE(join_ready_seen) << "the joiner's ready flag should replicate";
    EXPECT_TRUE(status_contains(*host_lobby, "[ready]"));

    // Any exact team change clears every ready seat on that machine.
    EXPECT_TRUE(host_lobby->local_ready());
    EXPECT_TRUE(request_first_seat_team(*host_lobby, 0));
    EXPECT_FALSE(host_lobby->local_ready());

    host_lobby->cancel();
    join_lobby->cancel();
}

TEST(CursesNetworkProcess, dedicated_server_transitions_from_lobby_to_gameplay)
{
    const std::optional<int> port = external_server_free_tcp_port();
    ASSERT_TRUE(port.has_value());

    ExternalServerProcess server({
        "--host", "127.0.0.1",
        "--port", std::to_string(*port),
        "--lobby-poll-ms", "0",
        "--fps", "60",
    });
    ASSERT_TRUE(server.launched());
    ASSERT_TRUE(server.wait_for_output("headless_server_listening", 10s))
        << server.output();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport client(
        std::format("ws://127.0.0.1:{}", *port), client_options);
    client.accept_connections();

    ASSERT_TRUE(poll_external_client_until(
        client,
        [&client](const auto&) {
            return client.connected_peers() ==
                std::vector<og::sim::PeerId>{1u};
        })) << server.output();

    og::sim::LobbyCharacterSlot slot = make_network_roster_slot(
        0u, 7001, "Process Soldier", FAMILY_SOLDIER);
    slot.deployed = true;
    slot.character.strength = 12;
    slot.character.dexterity = 11;
    slot.character.constitution = 13;
    slot.character.intelligence = 10;
    slot.character.armor = 5;
    slot.character.level = 1;
    slot.character.teamnum = 0;

    constexpr std::uint32_t join_request_id = 41u;
    auto join = std::make_shared<og::sim::LobbyMessage>();
    join->payload = og::sim::LobbyJoinMessage{
        .player = og::sim::LobbyPlayer{
            .name = "Process Host",
            .company = "Process Company",
            .team = 0,
            .character_slots = {slot},
        },
        .request_id = join_request_id,
    };
    client.send_lobby_message(1u, join);

    std::optional<og::sim::LobbyState> joined_state;
    ASSERT_TRUE(poll_external_client_until(
        client,
        [&joined_state](const auto& messages) {
            for (const og::sim::TypedReceivedMessage& message : messages) {
                if (message.kind !=
                        og::sim::TypedReceivedMessageKind::LobbyState ||
                    !message.lobby_state ||
                    message.lobby_state->last_join_request_id !=
                        join_request_id) {
                    continue;
                }
                joined_state = *message.lobby_state;
                return true;
            }
            return false;
        })) << server.output();
    ASSERT_TRUE(joined_state.has_value());
    ASSERT_TRUE(joined_state->local_peer_is_host);
    ASSERT_EQ(1u, joined_state->players.size());
    EXPECT_TRUE(joined_state->players.front().is_host);
    EXPECT_EQ("Process Host", joined_state->players.front().name);
    ASSERT_EQ(1u, joined_state->players.front().character_slots.size());
    EXPECT_TRUE(joined_state->players.front().character_slots.front().deployed);

    constexpr std::uint32_t start_request_id = 42u;
    auto start = std::make_shared<og::sim::LobbyMessage>();
    start->payload = og::sim::LobbyStartGameMessage{
        .player_index = 0u,
        .request_id = start_request_id,
    };
    client.send_lobby_message(1u, start);

    ASSERT_TRUE(server.wait_for_output("headless_server_tick_interval_ms", 20s))
        << server.output();

    bool saw_start_confirmation = false;
    bool saw_initial_setup = false;
    bool saw_initial_snapshot = false;
    std::shared_ptr<og::sim::InitialSetupMessage> initial_setup;
    ASSERT_TRUE(poll_external_client_until(
        client,
        [&](const auto& messages) {
            for (const og::sim::TypedReceivedMessage& message : messages) {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::LobbyMessage &&
                    message.lobby_message &&
                    message.lobby_message->kind() ==
                        og::sim::LobbyMessageKind::StartGame) {
                    const auto& confirmation =
                        std::get<og::sim::LobbyStartGameMessage>(
                            message.lobby_message->payload);
                    if (confirmation.request_id == start_request_id)
                        saw_start_confirmation = true;
                }
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::InitialSetup &&
                    message.initial_setup) {
                    saw_initial_setup = true;
                    initial_setup = message.initial_setup;
                }
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::Snapshot &&
                    message.snapshot) {
                    saw_initial_snapshot = true;
                }
            }
            return saw_start_confirmation && saw_initial_setup &&
                saw_initial_snapshot;
        })) << server.output();

    ASSERT_TRUE(initial_setup);
    EXPECT_EQ(1, initial_setup->current_scenario);
    EXPECT_FALSE(initial_setup->level_title.empty());
    EXPECT_FALSE(initial_setup->guys.empty());

    EXPECT_TRUE(server.terminate_cleanly()) << server.output();
    EXPECT_NE(std::string::npos,
              server.output().find("headless_server_listening"));
    EXPECT_NE(std::string::npos,
              server.output().find("headless_server_tick_interval_ms"));
}

// Two dedicated-server rules in ONE process run (a process test costs
// seconds, so they share the launch):
// (a) a peer connected to the server's lobby that never takes a seat enters
//     the match as a SPECTATOR — admitted at GO and seeded with the initial
//     setup and a keyframe, not dropped;
// (b) the lobby host's speed request retimes the server's tick cadence: the
//     GameServer applies the host peer's timer_wait_request to the world and
//     the server loop re-derives its frame interval from it, logging the new
//     interval.
// The paired control for both is dedicated_server_transitions_from_lobby_to_gameplay
// (a seated host, no speed request: one interval line).
TEST(CursesNetworkProcess, dedicated_server_admits_an_unseated_spectator_and_retimes_on_the_host_speed_request)
{
    const std::optional<int> port = external_server_free_tcp_port();
    ASSERT_TRUE(port.has_value());

    ExternalServerProcess server({
        "--host", "127.0.0.1",
        "--port", std::to_string(*port),
        "--lobby-poll-ms", "0",
    });
    ASSERT_TRUE(server.launched());
    ASSERT_TRUE(server.wait_for_output("headless_server_listening", 10s))
        << server.output();

    og::sim::WebSocketClientTransport::Options client_options;
    client_options.remote_peer_id = 1u;
    client_options.automatic_reconnection = false;
    og::sim::WebSocketClientTransport host(
        std::format("ws://127.0.0.1:{}", *port), client_options);
    host.accept_connections();
    ASSERT_TRUE(poll_external_client_until(
        host,
        [&host](const auto&) {
            return host.connected_peers() ==
                std::vector<og::sim::PeerId>{1u};
        })) << server.output();

    og::sim::LobbyCharacterSlot slot = make_network_roster_slot(
        0u, 7101, "Process Soldier", FAMILY_SOLDIER);
    slot.deployed = true;
    slot.character.strength = 12;
    slot.character.dexterity = 11;
    slot.character.constitution = 13;
    slot.character.intelligence = 10;
    slot.character.armor = 5;
    slot.character.level = 1;
    slot.character.teamnum = 0;

    constexpr std::uint32_t join_request_id = 51u;
    auto join = std::make_shared<og::sim::LobbyMessage>();
    join->payload = og::sim::LobbyJoinMessage{
        .player = og::sim::LobbyPlayer{
            .name = "Process Host",
            .company = "Process Company",
            .team = 0,
            .character_slots = {slot},
        },
        .request_id = join_request_id,
    };
    host.send_lobby_message(1u, join);
    ASSERT_TRUE(poll_external_client_until(
        host,
        [](const auto& messages) {
            for (const og::sim::TypedReceivedMessage& message : messages) {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::LobbyState &&
                    message.lobby_state &&
                    message.lobby_state->last_join_request_id ==
                        join_request_id)
                    return true;
            }
            return false;
        })) << server.output();

    // The watcher connects AFTER the host joined and never sends a join.
    //
    // Its own side of the link is up as soon as the handshake answer
    // arrives. The server knows the peer only once its loop has taken the
    // connection off its queue, and the host's start travels on another
    // connection, so it can overtake that. A start that does launches the
    // match without the watcher, and a peer that is not in the lobby at the
    // start is never admitted as a spectator (#559; seen on the ASan lane: the
    // server ran and retimed, the watcher was never seeded). The lobby greets
    // every peer it takes with the lobby state (LobbyServer::connect_client),
    // so the host starts only after the watcher has that greeting. One wait
    // reads both the link and the greeting: the greeting can arrive in the
    // very poll that shows the link up, and a poll hands each message over
    // only once.
    og::sim::WebSocketClientTransport watcher(
        std::format("ws://127.0.0.1:{}", *port), client_options);
    watcher.accept_connections();
    bool watcher_greeted = false;
    ASSERT_TRUE(poll_external_client_until(
        watcher,
        [&watcher, &watcher_greeted](const auto& messages) {
            for (const og::sim::TypedReceivedMessage& message : messages) {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::LobbyState &&
                    message.lobby_state)
                    watcher_greeted = true;
            }
            return watcher_greeted &&
                watcher.connected_peers() ==
                    std::vector<og::sim::PeerId>{1u};
        })) << "the server greets a peer it has taken with the lobby state\n"
            << server.output();

    auto start = std::make_shared<og::sim::LobbyMessage>();
    start->payload = og::sim::LobbyStartGameMessage{
        .player_index = 0u,
        .request_id = 52u,
    };
    host.send_lobby_message(1u, start);

    const std::string default_interval = std::format(
        "headless_server_tick_interval_ms {}\n",
        og::server::compute_headless_tick_interval_ms(
            og::sim::DEFAULT_TIMER_WAIT));
    ASSERT_TRUE(server.wait_for_output(default_interval, 20s))
        << server.output();

    // (a) the spectator is seeded.
    bool watcher_setup = false;
    bool watcher_snapshot = false;
    EXPECT_TRUE(poll_external_client_until(
        watcher,
        [&](const auto& messages) {
            for (const og::sim::TypedReceivedMessage& message : messages) {
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::InitialSetup &&
                    message.initial_setup) {
                    watcher_setup = true;
                    EXPECT_EQ(1, message.initial_setup->current_scenario);
                }
                if (message.kind ==
                        og::sim::TypedReceivedMessageKind::Snapshot &&
                    message.snapshot)
                    watcher_snapshot = true;
            }
            return watcher_setup && watcher_snapshot;
        })) << "an unseated lobby peer must be admitted as a spectator and "
               "seeded with the initial setup and a keyframe\n"
            << server.output();

    // (b) the host's speed request retimes the server loop.
    constexpr std::int8_t kRequestedTimerWait = 12;
    const std::uint32_t requested_ms =
        og::server::compute_headless_tick_interval_ms(kRequestedTimerWait);
    ASSERT_NE(requested_ms,
              og::server::compute_headless_tick_interval_ms(
                  og::sim::DEFAULT_TIMER_WAIT))
        << "the request must map to a different cadence to be observable";
    const std::string requested_interval = std::format(
        "headless_server_tick_interval_ms {}\n", requested_ms);
    EXPECT_EQ(std::string::npos, server.output().find(requested_interval))
        << "nothing retimes the loop before the request";
    bool retimed = false;
    for (std::uint32_t tick = 1; tick <= 200 && !retimed; ++tick) {
        auto input = std::make_shared<InputState>();
        input->timer_wait_request = kRequestedTimerWait;
        host.send_input(1u, input, tick);
        (void)host.poll_typed();
        (void)watcher.poll_typed();
        retimed = server.wait_for_output(requested_interval, 50ms);
    }
    EXPECT_TRUE(retimed)
        << "the host's timer_wait_request must retime the server loop\n"
        << server.output();

    EXPECT_TRUE(server.terminate_cleanly()) << server.output();
}

// --- LINEUP §6: kick and disconnect from the curses lobby ---------------

// The host walks the seat cursor onto the joiner's seat and presses 'k'.
// The peer leaves the roster, and — this is the whole point of the courtesy
// notice — the kicked client can say WHY its link died instead of showing a
// frozen player list.
TEST(CursesNetwork, host_kick_key_removes_the_peer_and_tells_it_why)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();

    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;

    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        two_players = status_contains(*host_lobby, "Players: 2") &&
            status_contains(*join_lobby, "Players: 2");
    }
    ASSERT_TRUE(two_players) << "both peers must see the shared lobby first";

    // The joiner's own 'k' is refused in words — kicks are the host's.
    join_term.push_char(U'k');
    for (int i = 0; i < 20; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*join_lobby, "Host controls kicks"));
    EXPECT_TRUE(status_contains(*host_lobby, "Players: 2"))
        << "a joiner's kick key must not remove anyone";

    // The host's cursor starts on its own seat; pressing 'k' there refuses
    // rather than asking the server to kick this very machine.
    host_term.push_char(U'k');
    for (int i = 0; i < 20; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*host_lobby, "That is your own machine"));
    EXPECT_TRUE(status_contains(*host_lobby, "Players: 2"));

    // Right walks the cursor onto the foreign seat. The aim must SURVIVE
    // the state broadcasts that keep arriving in between — otherwise the
    // host's arrow and its key would point at two different machines.
    host_term.push_special(KeyCode::Right);
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*host_lobby, "Selected P2"));
    EXPECT_TRUE(status_contains(*host_lobby, "[selected]"))
        << "the foreign seat the cursor points at is marked";

    host_term.push_char(U'k'); // 'k' kicks the pointed seat's MACHINE
    bool kicked = false;
    for (int i = 0; i < 400 && !kicked; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
        kicked = status_contains(*host_lobby, "Players: 1") &&
            join_lobby->connection_alert().has_value();
    }
    EXPECT_TRUE(kicked) << "the kick must remove the peer and reach it";
    ASSERT_TRUE(join_lobby->connection_alert().has_value());
    EXPECT_EQ("KICKED BY HOST", *join_lobby->connection_alert());
    EXPECT_TRUE(status_contains(*join_lobby, "KICKED BY HOST"))
        << "the alert outranks the roster on the status band";
    EXPECT_FALSE(status_contains(*join_lobby, "Connecting..."))
        << "a kicked client is not connecting to anything";
    // 80 columns is the floor: the hint must not lose its tail now that it
    // carries two more keys. Read the RENDERED bottom row -- HeadlessTerminal
    // drops out-of-bounds cells, so a hint grown past column 79 loses its tail
    // here and nowhere else.
    const std::string hint_row = host_term.text_row(host_term.rows() - 1);
    EXPECT_NE(std::string::npos, hint_row.find("[s] start"))
        << "hint row: " << hint_row;
    EXPECT_NE(std::string::npos, hint_row.find("[k] kick"))
        << "hint row: " << hint_row;
    EXPECT_NE(std::string::npos, hint_row.find("[q] quit"))
        << "the hint's tail was clipped at 80 columns; hint row: " << hint_row;
    EXPECT_TRUE(status_contains(*host_lobby, "Kicked M"))
        << "the host names the machine it removed, in the shared row label";
    EXPECT_FALSE(host_lobby->connection_alert().has_value())
        << "the host's own link is healthy";
}

// R13: a Kicked notice tears the joiner's lobby down, and NOTHING after it
// in the same polled batch may apply. The LobbyServer sends the courtesy
// notice and then disconnects the peer, whose rebuild broadcasts a state;
// over a relay/WebSocket link that broadcast can already sit in the doomed
// peer's queue, and a joiner that has not polled in between drains both in
// ONE batch. Applying the trailing state resurrected a roster over the dead
// links. The test plays the server on a raw InProcessTransport so the batch
// order is exactly the one the product's server produces.
TEST(CursesNetwork, kicked_notice_stops_applying_the_rest_of_its_polled_batch)
{
    og::sim::LobbyState state;
    state.host_player_id = 0;
    state.players.push_back(og::sim::LobbyPlayer{
        .player_index = 0,
        .seat_id = 7,
        .machine_id = 3,
        .name = "Host",
        .company = "HOST CO",
        .team = 0,
        .character_slots = {},
        .ready = false,
        .is_host = true,
    });
    // A hand-built state must be one the wire can carry.
    const std::optional<og::sim::LobbyState> round_trip =
        og::sim::deserialize_lobby_state_message(
            og::sim::serialize_lobby_state_message(state));
    ASSERT_TRUE(round_trip.has_value());
    ASSERT_EQ(state, *round_trip);

    struct JoinRig {
        SaveData save;
        std::shared_ptr<og::sim::InProcessTransport> server;
        std::shared_ptr<og::sim::InProcessTransport> client;
        std::unique_ptr<CursesLobby> lobby;
        og::sim::PeerId joiner = 0;
    };
    HeadlessTerminal term(24, 80);
    FakeClock clock;
    // One join lobby on a raw server link, polled once so it sends its
    // settings+join; the server side drains those and learns the joiner's
    // peer id from them (the messages are otherwise ignored).
    const auto make_rig = [&](JoinRig& rig) {
        init_team_save(rig.save, 1, FAMILY_ELF, "Joiner");
        rig.server = og::sim::InProcessTransport::create_server();
        rig.server->accept_connections();
        rig.client = rig.server->create_client_transport();
        rig.lobby = make_join_lobby_over_transport_for_testing(
            rig.save, 1, rig.client, rig.client->local_peer_id());
        EXPECT_FALSE(rig.lobby->poll(term, clock));
        bool saw_join = false;
        for (const og::sim::TypedReceivedMessage& message :
             rig.server->poll_typed()) {
            rig.joiner = message.peer_id;
            saw_join = true;
        }
        ASSERT_TRUE(saw_join) << "the joiner's first poll sends its join";
    };

    // Positive control: the same state ALONE is applied -- the roster
    // appears and nothing is alerted.
    {
        JoinRig rig;
        make_rig(rig);
        ASSERT_NE(nullptr, rig.lobby);
        rig.server->send_lobby_state(
            rig.joiner, std::make_shared<og::sim::LobbyState>(state));
        rig.lobby->poll(term, clock);
        ASSERT_EQ(1u, rig.lobby->players().size())
            << "a lone lobby state must be applied";
        EXPECT_EQ("Host", rig.lobby->players()[0].name);
        EXPECT_FALSE(rig.lobby->connection_alert().has_value());
    }

    // The batch: Kicked, THEN the state, both queued before one poll.
    JoinRig rig;
    make_rig(rig);
    ASSERT_NE(nullptr, rig.lobby);
    rig.server->send_lobby_message(
        rig.joiner,
        std::make_shared<og::sim::LobbyMessage>(
            og::sim::LobbyMessage{.payload = og::sim::LobbyKickedMessage{}}));
    rig.server->send_lobby_state(
        rig.joiner, std::make_shared<og::sim::LobbyState>(state));
    EXPECT_FALSE(rig.lobby->poll(term, clock));

    ASSERT_TRUE(rig.lobby->connection_alert().has_value())
        << "the Kicked notice must land";
    EXPECT_EQ("KICKED BY HOST", *rig.lobby->connection_alert());
    EXPECT_EQ(0u, rig.lobby->players().size())
        << "a lobby state behind a Kicked notice in one batch must be "
           "ignored: the lobby is torn down";
    EXPECT_FALSE(rig.lobby->is_host());

    // The next poll neither spins nor re-arms anything.
    EXPECT_FALSE(rig.lobby->poll(term, clock));
    EXPECT_EQ(0u, rig.lobby->players().size());
    ASSERT_TRUE(rig.lobby->connection_alert().has_value());
    EXPECT_EQ("KICKED BY HOST", *rig.lobby->connection_alert());
}

// LINEUP §6 on the DEDICATED shape: a standalone LobbyServer with two JOIN
// lobbies on it. The first-connected peer is the ELECTED host — the same
// machine a host migration would promote — so 'k' has to key on "is host
// now", not on the LobbyRole this client was built with. Keyed on the role,
// the one machine entitled to kick was told "Host controls kicks".
TEST(CursesNetwork, elected_host_kick_key_works_on_a_dedicated_lobby)
{
    SaveData elected_save;
    SaveData guest_save;
    init_team_save(elected_save, 0, FAMILY_SOLDIER, "Elected");
    init_team_save(guest_save, 1, FAMILY_ELF, "Guest");

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto elected_client = server_transport->create_client_transport();
    auto guest_client = server_transport->create_client_transport();
    // Nobody's lobby owns the server here: this is server_main's shape.
    og::sim::LobbyServer server(*server_transport);

    auto elected_lobby = make_join_lobby_over_transport_for_testing(
        elected_save, 1, elected_client, elected_client->local_peer_id());
    HeadlessTerminal elected_term(24, 80);
    FakeClock clock;

    // The elected host must connect FIRST: election is first-connected.
    for (int i = 0; i < 100; ++i) {
        server.poll_incoming_messages();
        elected_lobby->poll(elected_term, clock);
    }
    ASSERT_EQ(1u, server.state().players.size());
    ASSERT_TRUE(server.state().players[0].is_host)
        << "the first-connected peer is the elected host";

    auto guest_lobby = make_join_lobby_over_transport_for_testing(
        guest_save, 1, guest_client, guest_client->local_peer_id());
    HeadlessTerminal guest_term(24, 80);

    const auto pump = [&](int rounds) {
        for (int i = 0; i < rounds; ++i) {
            server.poll_incoming_messages();
            elected_lobby->poll(elected_term, clock);
            guest_lobby->poll(guest_term, clock);
        }
    };
    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        pump(1);
        two_players = status_contains(*elected_lobby, "Players: 2") &&
            status_contains(*guest_lobby, "Players: 2");
    }
    ASSERT_TRUE(two_players) << "both peers must see the shared lobby first";

    // The guest is not the host: its 'k' is refused in words.
    guest_term.push_char(U'k');
    pump(20);
    EXPECT_TRUE(status_contains(*guest_lobby, "Host controls kicks"));
    EXPECT_TRUE(status_contains(*elected_lobby, "Players: 2"));

    // The elected host walks onto the foreign seat and kicks it.
    elected_term.push_special(KeyCode::Right);
    pump(50);
    EXPECT_TRUE(status_contains(*elected_lobby, "Selected P2"));

    elected_term.push_char(U'k');
    bool kicked = false;
    for (int i = 0; i < 400 && !kicked; ++i) {
        pump(1);
        kicked = status_contains(*elected_lobby, "Players: 1") &&
            guest_lobby->connection_alert().has_value();
    }
    EXPECT_TRUE(kicked)
        << "the elected host's kick must remove the peer and reach it";
    ASSERT_TRUE(guest_lobby->connection_alert().has_value());
    EXPECT_EQ("KICKED BY HOST", *guest_lobby->connection_alert());
    EXPECT_TRUE(status_contains(*elected_lobby, "Kicked M"));
}

// The same "is host now" rule for the START key. Keyed on LobbyRole, the
// elected host of a dedicated lobby could kick but could never press GO:
// request_start() bailed on role_ != Host, and its message would have gone
// out over a null in-process link even if it had not. The server's own gate
// is the host PEER, which is exactly this machine.
TEST(CursesNetwork, elected_host_start_key_works_on_a_dedicated_lobby)
{
    SaveData elected_save;
    SaveData guest_save;
    init_team_save(elected_save, 0, FAMILY_SOLDIER, "Elected");
    init_team_save(guest_save, 1, FAMILY_ELF, "Guest");

    auto server_transport = og::sim::InProcessTransport::create_server();
    server_transport->accept_connections();
    auto elected_client = server_transport->create_client_transport();
    auto guest_client = server_transport->create_client_transport();
    // Nobody's lobby owns the server: server_main's shape again.
    og::sim::LobbyServer server(*server_transport);

    auto elected_lobby = make_join_lobby_over_transport_for_testing(
        elected_save, 1, elected_client, elected_client->local_peer_id());
    HeadlessTerminal elected_term(24, 80);
    FakeClock clock;

    // First connected is the elected host.
    for (int i = 0; i < 100; ++i) {
        server.poll_incoming_messages();
        elected_lobby->poll(elected_term, clock);
    }
    ASSERT_EQ(1u, server.state().players.size());
    ASSERT_TRUE(server.state().players[0].is_host);

    auto guest_lobby = make_join_lobby_over_transport_for_testing(
        guest_save, 1, guest_client, guest_client->local_peer_id());
    HeadlessTerminal guest_term(24, 80);

    bool elected_started = false;
    bool guest_started = false;
    const auto pump = [&](int rounds) {
        for (int i = 0; i < rounds; ++i) {
            server.poll_incoming_messages();
            elected_started =
                elected_lobby->poll(elected_term, clock) || elected_started;
            guest_started =
                guest_lobby->poll(guest_term, clock) || guest_started;
        }
    };
    bool two_players = false;
    for (int i = 0; i < 200 && !two_players; ++i) {
        pump(1);
        two_players = status_contains(*elected_lobby, "Players: 2") &&
            status_contains(*guest_lobby, "Players: 2");
    }
    ASSERT_TRUE(two_players) << "both peers must see the shared lobby first";

    // The elected host advertises the key it owns.
    EXPECT_NE(elected_term.dump().find("[s] start"), std::string::npos)
        << "the hint must offer the start to the machine that has it:\n"
        << elected_term.dump();

    // §4.3: the guest readies so the gate has nothing left to refuse.
    (void)guest_lobby->set_ready(true);
    for (int i = 0; i < 200; ++i) {
        pump(1);
        bool guest_ready = false;
        for (const og::sim::LobbyPlayer& player : elected_lobby->players()) {
            if (!player.is_host && player.ready)
                guest_ready = true;
        }
        if (guest_ready)
            break;
    }

    // The guest's own 's' is not a start: the server answers that peer with
    // NotHost (PR #292 P8 -- it used to drop the request silently), so the
    // match stays unstarted and the guest is TOLD why on its own band.
    guest_term.push_char(U's');
    pump(30);
    EXPECT_FALSE(elected_started) << "a guest cannot start the match";
    EXPECT_FALSE(guest_started);
    EXPECT_TRUE(status_contains(*guest_lobby, "Only the host can start"))
        << "the dedicated lobby's guest must get the reason, not silence:\n"
        << guest_term.dump();
    EXPECT_FALSE(status_contains(*elected_lobby, "Only the host can start"))
        << "and the elected host must not render the guest's verdict";

    elected_term.push_char(U's');
    for (int i = 0; i < 400 && !(elected_started && guest_started); ++i)
        pump(1);
    EXPECT_TRUE(elected_started)
        << "the elected host's 's' must start the match";
    EXPECT_TRUE(guest_started) << "and the guest must observe the start";
}

// DISCONNECT is a two-press key: the first press puts the question on the
// status band, the second answers it. Any other key in between is "no".
TEST(CursesNetwork, lobby_disconnect_key_confirms_before_leaving)
{
    SaveData host_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);

    term.push_char(U'd');
    lobby->poll(term, clock);
    EXPECT_TRUE(status_contains(*lobby, "Stop hosting? press d again"));
    EXPECT_FALSE(lobby->cancelled()) << "one press only asks";

    // A different key answers "no": the arm dies and 'd' has to ask again.
    term.push_char(U'r');
    term.push_char(U'd');
    lobby->poll(term, clock);
    EXPECT_FALSE(lobby->cancelled())
        << "a key between the two presses must disarm the confirm";
    EXPECT_TRUE(status_contains(*lobby, "Stop hosting? press d again"));

    term.push_char(U'd');
    EXPECT_FALSE(lobby->poll(term, clock))
        << "disconnect leaves the lobby without negotiating a start";
    EXPECT_TRUE(lobby->cancelled());
}

// ...and only PRESSES count. A terminal that reports auto-repeat (the Kitty
// protocol does) would otherwise let a held 'd' arm the question and answer
// it in the same breath, tearing the lobby down on one keystroke — the
// held-key rule Menu::show_text already follows for its dismissals.
TEST(CursesNetwork, lobby_disconnect_confirm_ignores_key_repeats)
{
    SaveData host_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    lobby->poll(term, clock);

    term.push_char(U'd');
    lobby->poll(term, clock);
    ASSERT_TRUE(status_contains(*lobby, "Stop hosting? press d again"));

    term.push_key(Key::character(U'd', KeyEvent::Repeat));
    lobby->poll(term, clock);
    EXPECT_FALSE(lobby->cancelled())
        << "a held 'd' must not answer its own question";
    EXPECT_TRUE(status_contains(*lobby, "Stop hosting? press d again"))
        << "and it must not disarm the question either";

    // A repeat of some OTHER key is not the answer "no" either — only a
    // press is. (It repaints the status band, so the surviving arm is read
    // back below rather than off the band.)
    term.push_key(Key::special(KeyCode::Right, KeyEvent::Repeat));
    lobby->poll(term, clock);
    EXPECT_FALSE(lobby->cancelled());

    // The genuine second press still answers — which is only possible if the
    // arm survived both repeats.
    term.push_char(U'd');
    lobby->poll(term, clock);
    EXPECT_TRUE(lobby->cancelled());
}

// A machine whose campaign package is not installed must refuse to build the
// session and name the failure, instead of handing the level loop a half-built
// world — and it must leave the caller's GameplayContext exactly as it found
// it, or the picker it returns to renders against a freed world. The mounted
// arm is the control: the same builder, the same roster, a real package.
TEST(CursesNetwork, session_build_refuses_a_missing_campaign_and_restores_context)
{
    const std::string mounted_before = get_mounted_campaign();
    bool host_restored = false;
    EXPECT_EQ("failed to load level for host game",
              curses_network_testing_session_build_failure(
                  /*host=*/true, /*campaign=*/"wp9nosuchcampaign", &host_restored));
    EXPECT_TRUE(host_restored)
        << "a refused host build must put current_game back";

    bool join_restored = false;
    EXPECT_EQ("failed to load mirror level for join game",
              curses_network_testing_session_build_failure(
                  /*host=*/false, /*campaign=*/"wp9nosuchcampaign", &join_restored));
    EXPECT_TRUE(join_restored)
        << "a refused join build must put current_game back";

    EXPECT_EQ("", curses_network_testing_session_build_failure(
                      /*host=*/true, /*campaign=*/"gladiator", nullptr));
    EXPECT_EQ("", curses_network_testing_session_build_failure(
                      /*host=*/false, /*campaign=*/"gladiator", nullptr));
    EXPECT_EQ(mounted_before, get_mounted_campaign())
        << "the probe must restore the mount it borrowed";
}

namespace {

// A terminal that types nothing until the lobby has painted `silent_frames`
// frames, then types 'q'. Lets a test watch what run_curses_lobby does
// BETWEEN two idle lobby frames.
class QuietThenQuitTerminal final : public ITerminal
{
public:
    explicit QuietThenQuitTerminal(int silent_frames)
        : silent_frames_(silent_frames)
    {
    }

    int rows() const override { return 24; }
    int cols() const override { return 80; }
    bool supports_unicode() const override { return false; }
    bool supports_color() const override { return false; }
    void clear() override {}
    void put(int, int, char32_t, Color, Color, bool) override {}
    void put_str(int, int, std::string_view, Color, Color, bool) override {}
    void present() override { ++frames_; }
    Key poll_key(bool) override
    {
        return frames_ >= silent_frames_ ? Key::character(U'q') : Key::none();
    }
    void set_cursor_visible(bool) override {}
    void beep() override {}

    int frames() const { return frames_; }

private:
    int silent_frames_ = 0;
    int frames_ = 0;
};

} // namespace

// A lobby waiting for peers must not spin the CPU: every idle frame costs the
// clock exactly one 30 ms yield. The immediate-quit arm is the control — a
// lobby that never idles never pays it, so the 30 is the yield and not some
// other clock consumer inside poll().
TEST(CursesNetwork, run_curses_lobby_yields_thirty_ms_per_idle_frame)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client);
    ASSERT_NE(lobby, nullptr);

    QuietThenQuitTerminal idle_term(/*silent_frames=*/2);
    FakeClock idle_clock;
    const GameRunResult idled = run_curses_lobby(*lobby, idle_term, idle_clock);
    EXPECT_FALSE(idled.ended);
    EXPECT_EQ(2, idle_term.frames())
        << "one idle frame, then the frame that read 'q'";
    EXPECT_EQ(30u, idle_clock.now_ms())
        << "exactly one 30 ms yield between the two frames";

    SaveData quick_save;
    init_team_save(quick_save, 0, FAMILY_SOLDIER, "Host");
    auto quick_server = og::sim::InProcessTransport::create_server();
    quick_server->accept_connections();
    auto quick_client = quick_server->create_client_transport();
    auto quick_lobby = make_host_lobby_over_transport_for_testing(
        quick_save, 1, quick_server, quick_client);
    QuietThenQuitTerminal quit_term(/*silent_frames=*/0);
    FakeClock quit_clock;
    const GameRunResult quit = run_curses_lobby(*quick_lobby, quit_term, quit_clock);
    EXPECT_FALSE(quit.ended);
    EXPECT_EQ(1, quit_term.frames());
    EXPECT_EQ(0u, quit_clock.now_ms())
        << "a lobby that quits on its first frame never yields";
}

// The lobby cursor walks EVERY seat in the room, so the three seat commands
// have to say no to somebody else's seat rather than quietly retarget one of
// this machine's own: 't' on a foreign seat, an exact-seat team request for a
// seat this machine does not own, a kick from a machine that is not the host,
// and the host kicking itself. Each refusal sits beside the accepted twin.
TEST(CursesNetwork, lobby_refuses_foreign_seat_commands_and_self_kicks)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_ELF, "Joiner");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto join_client = server->create_client_transport();
    auto host_lobby = make_host_lobby_over_transport_for_testing(
        host_save, 1, server, host_client);
    auto join_lobby = make_join_lobby_over_transport_for_testing(
        join_save, 1, join_client, join_client->local_peer_id());

    HeadlessTerminal host_term(24, 80);
    HeadlessTerminal join_term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 200; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    ASSERT_EQ(2u, host_lobby->players().size());

    // Identify the two seats from the host's replicated roster.
    const std::vector<og::sim::LobbyPlayer> roster = host_lobby->players();
    const og::sim::LobbyPlayer* host_seat = nullptr;
    const og::sim::LobbyPlayer* join_seat = nullptr;
    for (const og::sim::LobbyPlayer& player : roster) {
        if (player.is_host)
            host_seat = &player;
        else
            join_seat = &player;
    }
    ASSERT_NE(host_seat, nullptr);
    ASSERT_NE(join_seat, nullptr);
    ASSERT_EQ(1, join_seat->team);

    // (1) An exact-seat team request for the joiner's seat is refused by the
    // host's own lobby: the seat is not on this machine.
    EXPECT_FALSE(host_lobby->request_seat_team_change(
        join_seat->player_index, join_seat->seat_id, /*team=*/2))
        << "a machine may only move its OWN seats";
    // The paired control: the host's own seat moves.
    EXPECT_TRUE(host_lobby->request_seat_team_change(
        host_seat->player_index, host_seat->seat_id, /*team=*/2));
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    for (const og::sim::LobbyPlayer& player : host_lobby->players()) {
        if (player.is_host) {
            EXPECT_EQ(2, player.team);
        } else {
            EXPECT_EQ(1, player.team) << "the foreign seat never moved";
        }
    }

    // (2) 't' with the cursor parked on the joiner's seat refuses in words.
    host_term.push_char(U']');
    host_term.push_char(U't');
    for (int i = 0; i < 20; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_TRUE(status_contains(*host_lobby, "That seat is not yours"));
    for (const og::sim::LobbyPlayer& player : host_lobby->players()) {
        if (!player.is_host) {
            EXPECT_EQ(1, player.team)
                << "a refused 't' must not move the pointed-at seat";
        }
    }

    // (3) Only the host kicks, and never itself.
    EXPECT_FALSE(join_lobby->kick_machine(host_seat->machine_id))
        << "a joiner has no kick";
    EXPECT_FALSE(host_lobby->kick_machine(host_seat->machine_id))
        << "the host may not kick its own machine";
    for (int i = 0; i < 50; ++i) {
        host_lobby->poll(host_term, clock);
        join_lobby->poll(join_term, clock);
    }
    EXPECT_EQ(2u, host_lobby->players().size())
        << "no refused kick may remove anyone";
    EXPECT_FALSE(join_lobby->connection_alert().has_value());

    // The paired control: the host's kick of the JOINER is accepted.
    EXPECT_TRUE(host_lobby->kick_machine(join_seat->machine_id));
}

// §2.5 curses parity: the roster's company column is clipped to the SDL
// COMPANY budget (16 chars), so a long company name can never push the seat's
// team/deploy columns off an 80-column terminal.
TEST(CursesNetwork, lobby_roster_clips_a_long_company_to_sixteen_chars)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");
    save.save_name = "AVERYLONGCOMPANYNAME";  // 20 chars

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 100; ++i)
        lobby->poll(term, clock);

    EXPECT_TRUE(status_contains(*lobby, "<AVERYLONGCOMPANY>"))
        << "the company rides the roster row clipped to 16";
    EXPECT_FALSE(status_contains(*lobby, "AVERYLONGCOMPANYNAME"))
        << "the untrimmed name must never reach the row";
}

// A host who benched the whole company and pressed GO gets told what is
// wrong, in the lobby's own words. The deployed arm is the control: the same
// GO on the same lobby starts the moment one character is deployed.
TEST(CursesNetwork, host_start_denial_names_an_empty_muster)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");
    ASSERT_NE(save.team_list[0], nullptr);
    for (auto& member : save.team_list) {
        if (member)
            member->deployed = false;
    }

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client, kPinnedCursesMatchSeed);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 200; ++i)
        lobby->poll(term, clock);

    lobby->request_start();
    bool started = false;
    for (int i = 0; i < 100; ++i)
        started = lobby->poll(term, clock) || started;
    EXPECT_FALSE(started);
    EXPECT_TRUE(status_contains(*lobby, "No one is deployed"));
    EXPECT_EQ(lobby->take_session(), nullptr);
}

// Q1 (§4.3), the curses twin of the SDL go_menu verdict: a host whose
// MatchStage is FAILED and who presses GO is told so, on its own band, in the
// words every client shares (og::ui::describe_start_denial). This is the arm
// the band's old local switch swallowed through `default:` — team_status_ kept
// whatever the PREVIOUS action had written, so a refused GO either said
// nothing or read as the answer to an earlier press. Both halves are pinned
// here: the stale line must be gone AND the verdict must be there. The
// recovery arm is the control — when the stage restages clean, the very same
// GO starts the game.
TEST(CursesNetwork, host_start_on_a_failed_stage_names_the_stage)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");
    ASSERT_NE(save.team_list[0], nullptr);

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client, kPinnedCursesMatchSeed);

    HeadlessTerminal term(24, 80);
    FakeClock clock;
    for (int i = 0; i < 200; ++i)
        lobby->poll(term, clock);
    ASSERT_EQ(std::string{}, lobby->stage_failure_line())
        << "the lobby must stage cleanly before the ledger is inflated:\n"
        << term.dump();

    // The restage debounce (og::server::kStageDebounceMs) runs off the REAL
    // steady clock the stage owner reads, not this test's FakeClock, so
    // "poll until the stage has settled" is a bounded WALL-CLOCK wait that
    // returns the instant the predicate holds — never a fixed iteration
    // count (which the debounce would outrun) and never a flat sleep.
    const auto poll_until = [&](auto&& predicate) {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (std::chrono::steady_clock::now() < deadline) {
            lobby->poll(term, clock);
            if (predicate())
                return true;
        }
        return false;
    };

    // Inflate the host company's completed-levels ledger: the host-save
    // digest moves, the restaged InitialSetup overruns the wire message cap,
    // and the stage lands Failed. Same real-path lever the SDL side pulls in
    // PickerNetworkClient.host_stage_failure_reports_honest_preview_health —
    // no TESTING seam, no injected failure.
    std::set<int>& ledger = save.completed_levels[save.current_campaign];
    for (int level = 100'000; level < 117'000; ++level)
        ledger.insert(level);
    ASSERT_TRUE(poll_until([&] {
        return lobby->stage_failure_line() == "STAGING FAILED";
    })) << "the oversize restage never landed as Failed, so the GO below "
           "would prove nothing:\n"
        << term.dump();

    // Leave a stale message on the band: 'k' over this machine's own seat
    // writes one and changes nothing else. The denial has to REPLACE it.
    term.push_char(U'k');
    ASSERT_TRUE(poll_until([&] {
        return status_contains(*lobby, "That is your own machine");
    })) << "the kick refusal never reached the band:\n"
        << term.dump();

    lobby->request_start();
    bool started = false;
    for (int i = 0; i < 100; ++i)
        started = lobby->poll(term, clock) || started;
    EXPECT_FALSE(started) << "a stage that cannot be built must not launch";
    EXPECT_TRUE(status_contains(
        *lobby, "Staging failed: report to author or OpenGlad"))
        << "the StageFailed verdict must reach the band in the shared "
           "words:\n"
        << term.dump();
    EXPECT_FALSE(status_contains(*lobby, "That is your own machine"))
        << "and it must REPLACE the previous message — a denied GO answered "
           "with a stale line is the defect this arm exists for:\n"
        << term.dump();
    EXPECT_EQ(lobby->take_session(), nullptr)
        << "a denied start yields no session";

    // Control: the ledger shrinks, the digest moves back, the stage restages
    // clean — and the SAME GO on the SAME lobby is accepted.
    ledger.clear();
    ASSERT_TRUE(poll_until([&] {
        return lobby->stage_failure_line().empty();
    })) << "the stage never recovered after the ledger shrank:\n"
        << term.dump();
    lobby->request_start();
    bool restarted = false;
    for (int i = 0; i < 200 && !restarted; ++i)
        restarted = lobby->poll(term, clock) || restarted;
    EXPECT_TRUE(restarted)
        << "a recovered stage must accept the same GO the failed one denied:\n"
        << term.dump();
    EXPECT_NE(nullptr, lobby->take_session())
        << "and the accepted start must yield the session";
}

namespace {

// Types 's' (GO) on the lobby's first painted frame, then nothing until
// `escape_frame` frames have been painted, then Esc once. The level loop
// paints a frame per tick, so the Esc lands inside whichever loop is running
// at that point: in the level it is the withdraw key, in a lobby that has
// not started it would be cancel.
class GoThenWithdrawTerminal final : public ITerminal
{
public:
    explicit GoThenWithdrawTerminal(int escape_frame)
        : escape_frame_(escape_frame)
    {
    }

    int rows() const override { return 24; }
    int cols() const override { return 80; }
    bool supports_unicode() const override { return false; }
    bool supports_color() const override { return false; }
    void clear() override {}
    void put(int, int, char32_t, Color, Color, bool) override {}
    void put_str(int, int, std::string_view, Color, Color, bool) override {}
    void present() override { ++frames_; }
    Key poll_key(bool) override
    {
        if (!sent_go_ && frames_ >= 1) {
            sent_go_ = true;
            return Key::character(U's');
        }
        if (!sent_escape_ && frames_ >= escape_frame_) {
            sent_escape_ = true;
            return Key::special(KeyCode::Escape);
        }
        // Esc opens the PAUSED menu; Q there withdraws.
        if (sent_escape_ && !sent_quit_) {
            sent_quit_ = true;
            return Key::character(U'q');
        }
        return Key::none();
    }
    void set_cursor_visible(bool) override {}
    void beep() override {}

private:
    int escape_frame_ = 0;
    int frames_ = 0;
    bool sent_go_ = false;
    bool sent_escape_ = false;
    bool sent_quit_ = false;
};

} // namespace

// run_curses_lobby is the whole networked door: once a start is negotiated
// it takes the session and hands it to the level loop, returning the LEVEL's
// verdict — here the player's Esc, Q withdraw, which only the level loop can
// report (a lobby that backed out answers a default result with
// withdrew == false). Control: the lobby really did hand its session over.
TEST(CursesNetwork, run_curses_lobby_plays_the_negotiated_level)
{
    SaveData save;
    init_team_save(save, 0, FAMILY_SOLDIER, "Host");

    auto server = og::sim::InProcessTransport::create_server();
    server->accept_connections();
    auto host_client = server->create_client_transport();
    auto lobby = make_host_lobby_over_transport_for_testing(
        save, 1, server, host_client, kPinnedCursesMatchSeed);
    ASSERT_NE(lobby, nullptr);

    GoThenWithdrawTerminal term(/*escape_frame=*/60);
    FakeClock clock;
    const GameRunResult result = run_curses_lobby(*lobby, term, clock);
    EXPECT_TRUE(result.withdrew)
        << "the Esc withdraw is the level loop's verdict, passed back";
    EXPECT_FALSE(result.ended);
    EXPECT_FALSE(lobby->cancelled()) << "the lobby started instead of backing out";
    EXPECT_EQ(nullptr, lobby->take_session())
        << "the session was taken by run_curses_lobby itself";
}

// New Ability Select through the curses client: the joiner's belt rides its
// lobby character to the server (make_lobby_character_data), the server's
// mission guy and both mirrors carry it, followed_belt resolves it off the
// joiner's own mirror, and a SPEC 2 key press sampled against that belt casts
// the guy's slot-2 entry on the server.
TEST(CursesNetwork, joiners_belt_reaches_the_server_and_spec2_casts_its_entry)
{
    ScopedAbilitySelect on(true);
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    for (auto& member : join_save.team_list) {
        if (member) {
            member->upgrade_to_level(13);
            member->belt = {0x00, og::sim::belt::encode({3, false}),
                            og::sim::belt::kEmptyByte, 0x00, 0x0A, 0x05};
        }
    }

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);

    const std::uint32_t avatar = game.join_session->followed_entity_id();
    ASSERT_NE(avatar, 0u);
    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    const og::sim::belt::Bytes expected{0x00, 0x03, 0xFF, 0x00, 0x0A, 0x05};
    for (GameWorld* world : {server_world, &game.join_session->mirror_world(),
                             &game.host_session->mirror_world()}) {
        const walker* hero = world->find_by_id(avatar);
        ASSERT_NE(nullptr, hero);
        ASSERT_NE(nullptr, hero->myguy) << "the joiner's hero has no guy";
        EXPECT_EQ(expected, hero->myguy->belt)
            << "every copy of the joiner's guy must carry its belt";
    }

    const std::optional<og::sim::belt::Layout> belt =
        followed_belt(game.join_session->mirror_world(), avatar);
    ASSERT_TRUE(belt.has_value());
    ASSERT_TRUE((*belt)[1].entry.has_value());
    EXPECT_EQ((og::sim::belt::Entry{3, false}), *(*belt)[1].entry);

    int keys[NUM_KEYS] = {};
    keys[KEY_SPECIAL] = KEYCODE_1;
    keys[KEY_SPEC2] = KEYCODE_2;
    keys[KEY_SPEC3] = KEYCODE_3;
    keys[KEY_SHIFTER] = KEYCODE_LSHIFT;
    CursesInput input(keys);
    input.feed(Key::character(U'2'));
    const InputState pressed = input.sample(&*belt);
    ASSERT_EQ(0x03, pressed.players[0].belt_cast);
    input.feed(Key::character(U'2', KeyEvent::Release));

    walker* const server_hero = server_world->find_by_id(avatar);
    ASSERT_NE(nullptr, server_hero);
    ASSERT_EQ(1, server_hero->current_special());
    bool cast = false;
    for (int frame = 0; frame < 10 && !cast; ++frame) {
        InputState idle;
        game.host_session->send_input(idle);
        game.join_session->send_input(
            frame == 0 ? pressed : input.sample(&*belt));
        game.host_session->advance();
        game.join_session->advance();
        cast = server_hero->current_special() == 3;
    }
    EXPECT_TRUE(cast)
        << "the server must arm the joiner's slot-2 entry (WHIRLWIND, slot 3)";
}

namespace {

// Gives `root` another level numbered `id`, with the grid every copy of the
// test's mission draws alike (one seed): the server's world and each mirror
// then hold the same mission, as when each machine loads it from files.
GameWorld& add_test_level(GameWorld& root, int id)
{
    auto level = std::make_unique<GameWorld>(0x5eed1e7u);
    level->clear();
    level->create_new_grid();
    level->id = id;
    GameWorld* const added = og::mission::make_root(root).add_level(std::move(level));
    EXPECT_NE(nullptr, added);
    return *added;
}

} // namespace

// The joiner's hero changes level on the server of a two-level mission: the
// joiner's curses client still follows and drives it (its mirror finds it in
// the other level), and the SPEC keys still fold against its belt there.
// Break: resolve_followed_entity_id looking in the mirror's entry level only
// (and, for the belt, followed_belt doing the same).
TEST(CursesNetwork, a_joiner_follows_its_hero_into_another_level_of_the_mission)
{
    ScopedAbilitySelect on(true);
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);
    const std::uint32_t avatar = game.join_session->followed_entity_id();
    ASSERT_NE(avatar, 0u);
    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);

    GameWorld& server_level = add_test_level(*server_world, 9871);
    GameWorld& join_level = add_test_level(game.join_session->mirror_world(), 9871);
    add_test_level(game.host_session->mirror_world(), 9871);
    walker* const hero = server_world->find_by_id(avatar);
    ASSERT_NE(nullptr, hero);
    ASSERT_TRUE(og::mission::request_transfer(*hero, server_level, 320, 320,
                                              og::mission::TransferKind::Script));
    advance_all(*game.host_session, *game.join_session, 4);
    ASSERT_EQ(&server_level, og::mission::level_of(*hero)) << "the server moved the hero";

    const walker* const mirrored =
        og::mission::find_by_id(game.join_session->mirror_world(), avatar);
    ASSERT_NE(nullptr, mirrored);
    EXPECT_EQ(&join_level, og::mission::level_of(*mirrored))
        << "the joiner's mirror holds the hero in the level it went to";
    EXPECT_EQ(avatar, game.join_session->followed_entity_id())
        << "the joiner still follows its own hero";
    EXPECT_EQ(avatar, game.join_session->driven_entity_id())
        << "and drives it: the camera did not fall back to watching another walker";
    EXPECT_TRUE(followed_belt(game.join_session->mirror_world(), avatar).has_value())
        << "the SPEC keys fold against the hero's belt in any level";
}

// #500: a joiner's hero of a pack class from 128 up keeps its class on the
// server and on both mirrors. Both clients here talk to the lobby inside one
// program, so until #500 (the hero's record kept a signed byte) the joiner's
// class-200 hero reached the lobby as -56 and the lobby dropped it. No pack
// claims class 200 in this binary: only the class is asserted.
TEST(CursesNetwork, a_joiners_class_200_hero_keeps_its_class_on_the_server_and_both_mirrors)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    for (auto& member : join_save.team_list) {
        if (member)
            member->family = 200;
    }

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);

    const std::uint32_t avatar = game.join_session->followed_entity_id();
    ASSERT_NE(avatar, 0u) << "the joiner's hero never reached the level";
    GameWorld* const server_world =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server_world);
    for (GameWorld* world : {server_world, &game.join_session->mirror_world(),
                             &game.host_session->mirror_world()}) {
        const walker* hero = world->find_by_id(avatar);
        ASSERT_NE(nullptr, hero);
        ASSERT_NE(nullptr, hero->myguy) << "the joiner's hero has no guy";
        EXPECT_EQ(200, static_cast<int>(hero->myguy->family))
            << "every copy of the joiner's hero keeps its class";
    }
}

// --- The PAUSED menu in a networked mission (#376) -------------------------

namespace {

// Scripted keys, with a hook that sees each key just before the level loop
// gets it, so a test can look at the server while the menu waits.
class PauseProbeTerminal final : public ITerminal
{
public:
    std::deque<Key> keys;
    std::function<void(const Key&)> before_key;

    int rows() const override { return 30; }
    int cols() const override { return 100; }
    bool supports_unicode() const override { return false; }
    bool supports_color() const override { return false; }
    void clear() override {}
    void put(int, int, char32_t, Color, Color, bool) override {}
    void put_str(int, int, std::string_view, Color, Color, bool) override {}
    void present() override {}
    Key poll_key(bool) override
    {
        if (keys.empty())
            return Key::none();
        const Key key = keys.front();
        keys.pop_front();
        if (before_key)
            before_key(key);
        return key;
    }
    void set_cursor_visible(bool) override {}
    void beep() override {}
};

void level_up_team(SaveData& save)
{
    for (auto& member : save.team_list)
        if (member)
            member->upgrade_to_level(13);
}

} // namespace

// The networked HOST's Esc: the server world (which every player shares)
// stays paused while the menu is open; Esc, A, c, Esc, R empties key 1 on the
// server's guy; after the menu the world runs again. Then a quick open and
// close (the response sent before any reply to the pause came back) still
// leaves the world running.
//
// RED (planted): the host session keeps the do-nothing pause calls; the
// response is skipped while the mirror has not seen the pause yet.
TEST(CursesNetwork, host_paused_menu_pauses_the_server_and_edits_the_hero)
{
    ScopedAbilitySelect on(true);
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    level_up_team(host_save);

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);

    CursesGameSession& host = *game.host_session;
    const std::uint32_t avatar = host.followed_entity_id();
    ASSERT_NE(0u, avatar);
    ASSERT_FALSE(host.follow_engaged());
    GameWorld* const server = curses_network_testing_server_world(host);
    ASSERT_NE(nullptr, server);
    const walker* const body = server->find_by_id(avatar);
    ASSERT_NE(nullptr, body);
    ASSERT_NE(nullptr, body->myguy);
    const og::sim::belt::Bytes before = body->myguy->belt;
    ASSERT_NE(og::sim::belt::kEmptyByte, before[0]);
    ASSERT_FALSE(server->paused);

    PauseProbeTerminal term;
    term.keys = {Key::special(KeyCode::Escape), Key::character(U'a'),
                 Key::character(U'c'), Key::special(KeyCode::Escape),
                 Key::character(U'r')};
    std::string paused_seen;  // one letter per key polled inside the menu
    term.before_key = [&](const Key& key) {
        if (key.is_char(U'a') || key.is_char(U'r'))
            paused_seen += server->paused ? 'P' : '-';
    };
    FakeClock clock;
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt;
    opt.max_frames = 3;
    opt.no_pacing = true;
    opt.render = false;
    const GameRunResult result =
        run_level_loop(host, term, clock, input, renderer, opt);
    EXPECT_FALSE(result.withdrew);
    EXPECT_TRUE(term.keys.empty()) << "every scripted key was read";
    EXPECT_EQ("PP", paused_seen)
        << "the shared world is paused while the menu waits ('a', then 'r')";
    EXPECT_FALSE(server->paused) << "closing the menu resumes the world";

    const walker* const after = server->find_by_id(avatar);
    ASSERT_NE(nullptr, after);
    ASSERT_NE(nullptr, after->myguy);
    EXPECT_EQ(og::sim::belt::kEmptyByte, after->myguy->belt[0])
        << "the server's guy takes the layout";
    for (std::size_t slot = 1; slot < before.size(); ++slot)
        EXPECT_EQ(before[slot], after->myguy->belt[slot]) << "slot " << slot;

    // A quick Esc, R: the response goes out before the mirror ever saw the
    // pause, and must still be sent.
    host.request_pause();
    host.send_pause_response();
    advance_all(host, *game.join_session, 2);
    EXPECT_FALSE(server->paused)
        << "the response answers the pause even when it lands first";
}

// The networked JOINER: its pause request pauses the host's server, its
// layout change reaches the server's guy while paused, its response resumes.
TEST(CursesNetwork, joiner_pause_and_layout_change_reach_the_host_server)
{
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    level_up_team(join_save);

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);

    CursesGameSession& join = *game.join_session;
    const std::uint32_t avatar = join.followed_entity_id();
    ASSERT_NE(0u, avatar);
    ASSERT_FALSE(join.follow_engaged());
    GameWorld* const server =
        curses_network_testing_server_world(*game.host_session);
    ASSERT_NE(nullptr, server);
    const walker* const body = server->find_by_id(avatar);
    ASSERT_NE(nullptr, body);
    ASSERT_NE(nullptr, body->myguy);
    og::sim::belt::Bytes edited = body->myguy->belt;
    ASSERT_NE(og::sim::belt::kEmptyByte, edited[0]);
    edited[0] = og::sim::belt::kEmptyByte;

    join.request_pause();
    advance_all(*game.host_session, join, 2);
    EXPECT_TRUE(server->paused) << "the joiner's Esc pauses the shared world";
    EXPECT_TRUE(join.mirror_world().paused);

    join.set_belt(edited);
    advance_all(*game.host_session, join, 2);
    const walker* const after = server->find_by_id(avatar);
    ASSERT_NE(nullptr, after);
    ASSERT_NE(nullptr, after->myguy);
    EXPECT_EQ(edited, after->myguy->belt) << "the server's guy takes the layout";
    EXPECT_TRUE(server->paused) << "the edit does not resume the world";

    join.send_pause_response();
    advance_all(*game.host_session, join, 2);
    EXPECT_FALSE(server->paused) << "the joiner's response resumes the world";
}

// The networked JOINER inside its ABILITIES page: the page keeps advancing
// the session and keeps the pause alive. The host's server runs on the
// test's clock; 45 s into the page the joiner re-asks, so at 75 s (past the
// server's 60 s auto-resume counted from the first ask) the shared world is
// still paused. Leaving the page and the menu resumes it.
//
// RED (planted): the pages wait on a blocking poll with no idle tick, so
// the joiner goes quiet and the server lets the pause go at 60 s.
TEST(CursesNetwork, joiner_abilities_page_keeps_the_pause_alive_on_the_host_server)
{
    ScopedAbilitySelect on(true);
    SaveData host_save;
    SaveData join_save;
    init_team_save(host_save, 0, FAMILY_SOLDIER, "Host");
    init_team_save(join_save, 1, FAMILY_SOLDIER, "Joiner");
    level_up_team(join_save);

    StartedGame game = negotiate_and_start(host_save, join_save);
    ASSERT_NE(game.host_session, nullptr);
    ASSERT_NE(game.join_session, nullptr);
    advance_all(*game.host_session, *game.join_session, 10);

    CursesGameSession& host = *game.host_session;
    CursesGameSession& join = *game.join_session;
    ASSERT_NE(0u, join.followed_entity_id());
    GameWorld* const server = curses_network_testing_server_world(host);
    ASSERT_NE(nullptr, server);

    // One clock for the joiner's menu and the host's server, starting where
    // the server's own steady clock is, so nothing it stamped is "future".
    FakeClock clock(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count()));
    ASSERT_TRUE(curses_network_testing_set_server_clock(
        host, [&clock] { return clock.now_ms(); }));

    const auto step_host = [&host] {
        for (int i = 0; i < 3; ++i)
            host.advance();
    };
    PauseProbeTerminal term;
    term.keys = {Key::special(KeyCode::Escape), Key::character(U'a'),
                 Key::special(KeyCode::Down), Key::special(KeyCode::Down),
                 Key::special(KeyCode::Escape), Key::character(U'r')};
    std::string paused_seen;
    int downs = 0;
    term.before_key = [&](const Key& key) {
        if (key.is_char(U'a')) {
            step_host();  // the server takes the first ask
            paused_seen += server->paused ? 'P' : '-';
        }
        if (key.code == KeyCode::Down && ++downs == 1)
            clock.advance(45'000);  // the page sits open; re-ask is due
        if (key.code == KeyCode::Down && downs == 2) {
            step_host();             // the server takes the re-ask
            clock.advance(30'000);   // 75 s after the first ask
            step_host();
            paused_seen += server->paused ? 'P' : '-';
        }
    };
    CursesInput input;
    CursesRenderer renderer;
    LevelLoopOptions opt;
    opt.max_frames = 1;
    opt.no_pacing = true;
    opt.render = false;
    const GameRunResult result =
        run_level_loop(join, term, clock, input, renderer, opt);
    EXPECT_FALSE(result.withdrew);
    EXPECT_TRUE(term.keys.empty()) << "every scripted key was read";
    EXPECT_EQ("PP", paused_seen)
        << "paused at the first ask, and still paused 75 s on because the "
           "page re-asked at 45 s";
    step_host();
    EXPECT_FALSE(server->paused) << "closing the menu resumes the world";
}
