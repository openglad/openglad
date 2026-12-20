/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/mission.h>
#include <openglad/interface/guy_create.h>
#include <openglad/gameplay/walker.h>
#include <openglad/legacy/base.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/core/util.h>
#include <openglad/interface/ui/campaign_picker.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/interface/render/view.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/io_common.h>
#include <openglad/server/headless_server_runtime.h>
#include <openglad/interface/session_state.h>
#include <openglad/interface/screen.h>
#include <algorithm>
#include <vector>
#include <format>
#include <iterator>

void popup_dialog(const char* title, const char* message);

namespace
{
class ScopedGameplayLoadActivation
{
public:
    explicit ScopedGameplayLoadActivation(og::runtime::SessionState* session)
        : session_(session)
        , previous_(session_ ? session_->gameplay_active_ : false)
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = true;
    }

    ~ScopedGameplayLoadActivation()
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = previous_;
    }

    ScopedGameplayLoadActivation(const ScopedGameplayLoadActivation&) = delete;
    ScopedGameplayLoadActivation& operator=(const ScopedGameplayLoadActivation&) = delete;

private:
    og::runtime::SessionState* session_ = nullptr;
    bool previous_ = false;
};
} // namespace

LoadSavedGameError load_saved_game_with_error(const char *filename, screen *screenp)
{
	if(screenp == nullptr)
	{
		LogError("load_saved_game_failed file={} reason=missing_screen\n", filename ? filename : "(null)");
		return LoadSavedGameError::MissingScreen;
	}

    if (filename != nullptr && filename[0] != '\0')
    {
        // #207: the replay arm is transient session state, so the disk
        // round-trip below drops it (SaveData::load clears the pair). Carry
        // it across when the loaded save still points at the armed level —
        // the launch and the retry loop both reload the slot the picker
        // just saved, and the excursion must survive that reload or the
        // purge below empties the replayed level. A load that lands
        // anywhere else keeps the cleared arm (a different company, a
        // fallback level).
        const short armed_level = screenp->save_data.replay_level;
        const short armed_origin = screenp->save_data.replay_origin;

        // First load the team list ..
        const SaveDataIoError load_error =
            screenp->save_data.load_with_error(filename);
        if (load_error != SaveDataIoError::None)
        {
            LogError("load_saved_game_failed file={} reason=save_data_load_failed io_error={}\n",
                     filename,
                     static_cast<int>(load_error));
            return LoadSavedGameError::SaveDataLoadFailed;
        }
        if (armed_level != 0 && screenp->save_data.scen_num == armed_level)
        {
            screenp->save_data.replay_level = armed_level;
            screenp->save_data.replay_origin = armed_origin;
        }
    }

	TRACE("game", "load_saved_game file=%s scen=%d", filename, screenp->save_data.scen_num);
	Order         myord{};
	short         myfam;
	bool used_fallback_level = false;
    ScopedGameplayLoadActivation gameplay_load_active(og::runtime::current_session);

	// Spectator mode (numplayers==0) still needs 1 viewscreen for the camera
	screenp->numviews = og::ui::spectator_view_count(screenp->save_data);

	screenp->cleanup(screenp->numviews);
	screenp->initialize_views();
	screenp->sync_world_from_save_data();

	// #162 safety net: every path into gameplay funnels through here after
	// the save's campaign is mounted — including the networked joiner's
	// lobby sync, which deliberately never reloads mid-menu-frame. The old
	// world was just torn down and nothing draws until load_level() rebuilds
	// it, so freeing loader buffers is safe; a same-campaign level advance
	// is a generation-check no-op.
	screenp->myloader->reload_graphics_if_stale();

	// And load the scenario ..
	screenp->world().id = screenp->save_data.scen_num;
	if(!screenp->load_level())
	{
	    short old_scen = screenp->save_data.scen_num;
	    // Failed? Try the campaign's first level. Campaigns may not start at
	    // 1 (CTF starts at 500, arenas at 300), so a cursor that ran past the
	    // last level wraps to the lowest scenario the mounted campaign ships.
	    short fallback_level = 1;
	    const std::vector<int> levels = list_levels_v();
	    if (!levels.empty())
	        fallback_level = static_cast<short>(levels.front());
	    LogError("load_saved_game_level_load_failed file={} scen={} action=fallback_to_{}\n",
	        filename ? filename : "(null)", old_scen, fallback_level);
		screenp->save_data.scen_num = fallback_level;
		screenp->sync_world_from_save_data();
        screenp->world().id = fallback_level;
        used_fallback_level = true;
        if(!screenp->load_level())
        {
				LogError("load_saved_game_failed file={} scen={} fallback={} reason=fallback_level_load_failed\n",
					filename ? filename : "(null)", old_scen, fallback_level);
				return LoadSavedGameError::FallbackLevelLoadFailed;
        }
	}

	// LevelRuntimeData::load() clears GameWorld transient/persistent gameplay fields.
	// Reapply SaveData-owned state before simulation begins.
	screenp->sync_world_from_save_data();
    screenp->world().difficulty =
        static_cast<short>(og::ui::difficulty_percent(og::runtime::current_session->current_difficulty_));

	TRACE("game", "level loaded: scen%d", screenp->world().id);
	// Every level of the mission takes the settings and the difficulty, and
	// every walker its levels placed is scaled once.
	og::mission::scale_placed_walkers(screenp->world());

	// Spawn the deployed roster through the ONE production spawn path
	// (#218 spawn-triplet collapse): benched members skipped, battle stats
	// cleared, team-owned start markers consumed (never a foreign marker —
	// exhausted teams take the neutral teleport fallback), spawn points
	// recorded, leftover markers destroyed. The display world's spawn is
	// non-authoritative under staging (the staged keyframe overwrites it at
	// install), and the legacy display-seed paths (replay playback, direct
	// shadows) get exactly the walkers the headless server would field.
	og::server::spawn_team_from_save(screenp->world(), screenp->save_data);

	// Use the same deployed-only seat plan validated by the picker. This keeps
	// the pre-intro control assignment in lockstep with the transport install:
	// benched-only colors never create empty views, and Together repeats Player
	// 1's chosen team instead of assigning Player 2 by roster order.
	const std::vector<short> view_teams =
		og::ui::derive_local_gameplay_seat_teams(screenp->save_data);

	// Have we already done this scenario? The purge exemption is CAMPAIGN
	// policy, not the level's TYPE_SCRIPTED bit (that bit only means "level
	// carries scripts"): a `matchup: versus` campaign is an arena, so its
	// rematches always replay the full map (mode objectives and bot squads
	// stay). So does an armed replay of exactly this level (#207): REPLAY
	// loads the authored census; the purge is VISIT's classic empty
	// walk-through.
	if (og::runtime::current_session->myscreen_->save_data.is_level_completed(og::runtime::current_session->myscreen_->save_data.scen_num) &&
	    og::data::campaign_matchup(og::runtime::current_session->myscreen_->save_data.current_campaign) != "versus" &&
	    !og::runtime::current_session->myscreen_->save_data.replay_armed_for(og::runtime::current_session->myscreen_->save_data.scen_num))
	{
		//                Log("already done level\n");
		// A completed mission is purged in every level.
		GameWorld& purged = og::runtime::current_session->myscreen_->world();
		for (int index = 0; index < og::mission::level_count(purged); ++index)
		for(auto& uptr : og::mission::level_at(purged, index)->oblist)
		{
		    walker* w = uptr.get();
			if (w)
			{
			    // Kill everything except for our team, exits, and teleporters
				myfam = w->family();
				myord = w->query_order();
				if ( ( (w->team_num() ==0 || w->myguy) && myord==Order::Living) || //living team member
				        (myord==Order::Treasure && myfam==FAMILY_EXIT) || // exit
				        (myord==Order::Treasure && myfam==FAMILY_TELEPORTER)  // teleporters
				   )
				{
					// do nothing); legal guy
				}
				else
					w->set_dead(1);
			}
		}

			for (int index = 0; index < og::mission::level_count(screenp->world()); ++index)
			for(auto& uptr : og::mission::level_at(screenp->world(), index)->weaplist)
			{
			    walker* w = uptr.get();
			if (w)
			{
				myfam = w->family();
				myord = w->query_order();
				if ( (w->team_num() ==0 && myord==Order::Living) || //living team member
				        (myord==Order::Treasure && myfam==FAMILY_EXIT) || // exit
				        (myord==Order::Treasure && myfam==FAMILY_TELEPORTER)  // teleporters

				   )
				{
					// do nothing); legal guy
				}
				else
					w->set_dead(1);
			}
		}

			for (int index = 0; index < og::mission::level_count(screenp->world()); ++index)
			for(auto& uptr : og::mission::level_at(screenp->world(), index)->fxlist)
			{
			    walker* w = uptr.get();
			if (w)
			{
				myfam = w->family();
				myord = w->query_order();
				if ( (w->team_num() ==0 && myord==Order::Living) || //living team member
				        (myord==Order::Treasure && myfam==FAMILY_EXIT) || // exit
				        (myord==Order::Treasure && myfam==FAMILY_TELEPORTER)  // teleporters

				   )
				{
					// do nothing); legal guy
				}
				else
					w->set_dead(1);
			}
		}
	}

    // Apply the validated Together/Split seat plan. Then pre-assign controls
    // so the first redraw
    // (shown before/under scenario intro text) is centered on the player.
    const bool spectator = og::ui::is_spectator_mode(screenp->save_data);
    short view_idx = 0;
    const short numviews = std::min<short>(screenp->numviews, static_cast<short>(std::size(screenp->viewob)));
    for (auto& view : screenp->viewob)
    {
        if (!view || view_idx >= numviews)
            break;

        if (view_idx < static_cast<short>(view_teams.size()))
            view->my_team = view_teams[static_cast<std::size_t>(view_idx)];
        else
            view->my_team = 0;
        view->control = view->find_next_control();
        if (spectator)
        {
            // Spectator mode: set a camera target but don't claim player control
            if (view->control && view_idx == 0)
                screenp->world().control_hp = view->control->stats()->hitpoints();
        }
        else if (view->control && view->control->user() == -1)
        {
            view->control->set_user(static_cast<signed char>(view_idx));
            view->control->set_act_type(ACT_CONTROL);
            view->control->stats()->clear_command();
            if (view_idx == 0)
                screenp->world().control_hp = view->control->stats()->hitpoints();
        }
        ++view_idx;
    }

	return used_fallback_level ? LoadSavedGameError::UsedFallbackLevel : LoadSavedGameError::None;
}

short load_saved_game(const char *filename, screen  *screenp)
{
	const LoadSavedGameError err = load_saved_game_with_error(filename, screenp);
	if(err == LoadSavedGameError::SaveDataLoadFailed)
	{
		std::string buf = "Could not load the saved game.\nPlease report this problem to the developer!\n";
		popup_dialog("ERROR", buf.c_str());
		return 0;
	}
	if(err == LoadSavedGameError::FallbackLevelLoadFailed)
	{
		std::string buf = "Fallback loading failed.\nCould not load scenario.\nPlease report this problem to the developer!\n";
		popup_dialog("ERROR", buf.c_str());
		return 0;
	}
	return (err == LoadSavedGameError::MissingScreen) ? 0 : 1;
}
