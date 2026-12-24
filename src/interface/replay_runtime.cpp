#include <openglad/interface/replay_runtime.h>

#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/replay.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/session_state.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/resources/io_common.h>

#include <algorithm>
#include <optional>

namespace
{
constexpr std::string_view kLatestReplayFilename = "last-replay.ogr";

class ScopedReplayGameplayLoadActivation
{
public:
    explicit ScopedReplayGameplayLoadActivation(og::runtime::SessionState* session)
        : session_(session)
        , previous_(session_ ? session_->gameplay_active_ : false)
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = true;
    }

    ~ScopedReplayGameplayLoadActivation()
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = previous_;
    }

    ScopedReplayGameplayLoadActivation(
        const ScopedReplayGameplayLoadActivation&) = delete;
    ScopedReplayGameplayLoadActivation& operator=(
        const ScopedReplayGameplayLoadActivation&) = delete;

private:
    og::runtime::SessionState* session_ = nullptr;
    bool previous_ = false;
};

std::optional<short> replay_team_for_user(
    const og::sim::WorldSnapshot& snapshot, short view_index)
{
    for (const og::sim::EntitySnapshot& entity : snapshot.oblist)
    {
        if (entity.order == Order::Living && entity.user == view_index)
        {
            return static_cast<short>(entity.team_num);
        }
    }

    return std::nullopt;
}

// The walker the recording bound to the seat, in whichever level of the
// mission the opening state put it.
walker* replay_find_bound_control(GameWorld& world, short view_index)
{
    return og::mission::find_object(world, [view_index](const walker& w) {
        return !w.dead() && w.query_order() == Order::Living && w.user() == view_index;
    });
}

void assign_replay_views(screen& game_screen,
                         const og::sim::WorldSnapshot& snapshot)
{
    const bool spectator = og::ui::is_spectator_mode(game_screen.save_data);
    short view_index = 0;
    const short numviews = std::min<short>(
        game_screen.numviews,
        static_cast<short>(std::size(game_screen.viewob)));

    for (auto& view : game_screen.viewob)
    {
        if (!view || view_index >= numviews)
            break;

        // The recorded user binding is authoritative. Inferring view teams
        // from roster order made an unseated foreign-color company member the
        // replay controller in mixed-team Ally games.
        view->control = replay_find_bound_control(game_screen.world(), view_index);
        const std::optional<short> recorded_team =
            replay_team_for_user(snapshot, view_index);
        view->my_team = view->control != nullptr
            ? static_cast<short>(view->control->team_num())
            : recorded_team.value_or(game_screen.world().my_team);
        if (view->control == nullptr)
            view->control = view->find_next_control();

        if (spectator)
        {
            if (view->control != nullptr && view_index == 0)
                game_screen.world().control_hp = view->control->stats()->hitpoints();
        }
        else if (view->control != nullptr)
        {
            if (view->control->user() == -1)
            {
                view->control->set_user(static_cast<signed char>(view_index));
                view->control->set_act_type(ACT_CONTROL);
                view->control->stats()->clear_command();
            }
            if (view_index == 0)
                game_screen.world().control_hp = view->control->stats()->hitpoints();
        }
        ++view_index;
    }
}

std::filesystem::path replay_output_path()
{
    const std::string replay_dir = get_user_path() + "replays/";
    (void)create_dir(replay_dir);
    return std::filesystem::path(replay_dir) / kLatestReplayFilename;
}

} // namespace

bool og::runtime::initialize_replay_screen(screen& game_screen,
                                           og::sim::ReplayPlayer& player)
{
    const og::sim::ReplayHeader& header = player.header();
    const og::sim::WorldSnapshot& initial_snapshot = player.initial_snapshot();

    if (!is_safe_campaign_id(header.campaign_id))
        return false;

    if (mount_campaign_package_with_error(header.campaign_id) !=
        CampaignPackageIoError::None)
    {
        return false;
    }

    // #162: the replay's campaign may ship its own entity art; the screen is
    // fully re-initialized below, so nothing still borrows loader pixels.
    game_screen.myloader->reload_graphics_if_stale();

    ScopedReplayGameplayLoadActivation gameplay_load_active(og::runtime::current_session);
    const short desired_views = (header.player_count == 0)
        ? 1
        : static_cast<short>(header.player_count);

    game_screen.save_data.reset();
    game_screen.save_data.current_campaign = header.campaign_id;
    game_screen.save_data.current_levels[header.campaign_id] =
        static_cast<short>(header.level_id);
    game_screen.save_data.scen_num = static_cast<short>(header.level_id);
    game_screen.save_data.numplayers = header.player_count;
    game_screen.save_data.my_team = header.my_team;
    game_screen.save_data.allied_mode = header.allied_mode;

    game_screen.numviews = desired_views;
    game_screen.cleanup(desired_views);
    game_screen.initialize_views();
    game_screen.sync_world_from_save_data();

    game_screen.world().id = header.level_id;
    game_screen.world().rng_.state_ = header.initial_rng_state;
    if (!game_screen.load_level())
        return false;

    game_screen.sync_world_from_save_data();
    game_screen.world().difficulty = header.difficulty;
    og::mission::scale_placed_walkers(game_screen.world());

    // An opening state that does not fit the levels loaded now (the mission's
    // files gained or lost a level, or a level changed size) cannot be
    // played back: nothing of the recording would be in the game.
    if (!og::sim::apply_snapshot(game_screen.world(), initial_snapshot))
        return false;
    game_screen.save_data.my_team = game_screen.world().my_team;
    game_screen.save_data.allied_mode = game_screen.world().allied_mode;
    assign_replay_views(game_screen, initial_snapshot);
    game_screen.world().timer_wait = header.timer_wait;
    // v15: the recorded campaign vars replace whatever the local save
    // synced (a replay save_data.reset() leaves none) BEFORE the first
    // tick, so decision-gated level hooks replay the recorded branch.
    game_screen.world().campaign_vars = header.campaign_vars;
    player.reset();
    og::runtime::current_session->replay_playback_active_ = true;
    return true;
}

void og::runtime::begin_replay_recording(screen& game_screen)
{
    if (og::runtime::current_session == nullptr)
        return;

    og::runtime::current_session->replay_recorder_.reset();
    og::runtime::current_session->replay_output_path_.clear();
    og::runtime::current_session->replay_playback_active_ = false;

    const std::string& campaign_id = game_screen.save_data.current_campaign;
    if (!is_safe_campaign_id(campaign_id))
        return;

    og::runtime::current_session->replay_output_path_ = replay_output_path();
    og::runtime::current_session->replay_recorder_.emplace(og::sim::ReplayHeader{
        .version = og::sim::kReplayFormatVersion,
        .initial_rng_state = game_screen.world().rng_.state_,
        .level_id = game_screen.world().id,
        .player_count = static_cast<std::uint8_t>(game_screen.save_data.numplayers),
        .timer_wait = game_screen.world().timer_wait,
        .my_team = game_screen.save_data.my_team,
        .allied_mode = game_screen.save_data.allied_mode,
        .difficulty = game_screen.world().difficulty,
        .campaign_id = campaign_id,
        // v15: the registered campaign vars at record start (the sync
        // sites already replaced-not-merged them from the save).
        .campaign_vars = game_screen.world().campaign_vars,
    });
    og::runtime::current_session->replay_recorder_->record_initial_world(
        game_screen.world());
}

void og::runtime::record_replay_input(screen& game_screen, const InputState& input)
{
    if (og::runtime::current_session == nullptr ||
        !og::runtime::current_session->replay_recorder_.has_value())
    {
        return;
    }

    og::runtime::current_session->replay_recorder_->record_input(
        game_screen.world().tick_count_ + 1u,
        input);
}

void og::runtime::finish_replay_recording()
{
    if (og::runtime::current_session == nullptr ||
        !og::runtime::current_session->replay_recorder_.has_value())
    {
        return;
    }

    og::sim::ReplayIoError io_error = og::sim::ReplayIoError::None;
    if (!og::runtime::current_session->replay_output_path_.empty() &&
        !og::runtime::current_session->replay_recorder_->write_file(
            og::runtime::current_session->replay_output_path_,
            &io_error))
    {
        LogError("replay_record_write_failed path={} error={}\n",
                 og::runtime::current_session->replay_output_path_.string(),
                 static_cast<int>(io_error));
    }

    og::runtime::current_session->replay_recorder_.reset();
}
