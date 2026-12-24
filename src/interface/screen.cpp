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
//screen.cpp

/* ChangeLog
	buffers: 7/31/02: *deleted some redundant headers.
			: *load_scenario now looks for all uppercase files in
			:  levels.001 if lowercase file fails
	buffers: 8/15/02: *load_scenario now checks for uppercase file names in
			   scen/ in case lowercase check fails
*/

#include <openglad/interface/game_context.h>
#include <openglad/interface/ability_icons.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/lobby_state.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/sound.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/resources/company.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/gparser.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/interface/render/walker_draw.h>
#include <openglad/interface/render/effects.h>
#include <openglad/interface/render/radar.h>
#include <openglad/interface/render/view.h>
#include <openglad/core/util.h>
#include <openglad/interface/input.h>
#include <openglad/interface/render/view_layout.h>
#include <openglad/core/scale_mode.h>
#include <openglad/core/test_trace.h>
#include <openglad/core/view_box.h>
#include <openglad/interface/ui/results_screen.h>
#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/sound_source.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/platform_bridge.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/progression.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <cstring>
#include <format>
#include <thread>

#ifdef TESTING
// The UX screenshot probes run their input driver on a second thread. These
// flags let that thread inspect one fully presented frame without racing the
// menu loop's next clear/redraw pass.
std::atomic_bool g_test_present_pause_requested{false};
std::atomic_bool g_test_present_paused{false};
#endif

// Used by statistics::do_command() COMMAND_FOLLOW to find a leader walker.
// The function is declared in stats.cpp; defined here in the SDL build.
walker* find_follow_leader()
{
    if (!og::runtime::current_session || og::runtime::current_session->myscreen_ == nullptr)
        return nullptr;
    if (og::runtime::current_session->myscreen_->numviews == 1)
        return og::runtime::current_session->myscreen_->viewob[0]->control;
    // Multi-view: pick whichever view's controller has yo_delay set
    if (og::runtime::current_session->myscreen_->viewob[0]->control && og::runtime::current_session->myscreen_->viewob[0]->control->yo_delay())
        return og::runtime::current_session->myscreen_->viewob[0]->control;
    if (og::runtime::current_session->myscreen_->viewob[1]->control && og::runtime::current_session->myscreen_->viewob[1]->control->yo_delay())
        return og::runtime::current_session->myscreen_->viewob[1]->control;
    return nullptr;
}

namespace
{
class ScopedGameplayTickActivation
{
public:
    explicit ScopedGameplayTickActivation(og::runtime::SessionState* session)
        : session_(session)
        , previous_(session_ ? session_->gameplay_active_ : false)
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = true;
    }

    ~ScopedGameplayTickActivation()
    {
        if (session_ != nullptr)
            session_->gameplay_active_ = previous_;
    }

    ScopedGameplayTickActivation(const ScopedGameplayTickActivation&) = delete;
    ScopedGameplayTickActivation& operator=(const ScopedGameplayTickActivation&) = delete;

private:
    og::runtime::SessionState* session_ = nullptr;
    bool previous_ = false;
};

const char* scenario_title_error_string(screen::ScenarioTitleError err)
{
    switch(err)
    {
        case screen::ScenarioTitleError::None:
            return "none";
        case screen::ScenarioTitleError::OpenReadFailed:
            return "open_read_failed";
        case screen::ScenarioTitleError::InvalidHeader:
            return "invalid_header";
        case screen::ScenarioTitleError::UnsupportedVersion:
            return "unsupported_version";
        case screen::ScenarioTitleError::ReadFailed:
            return "read_failed";
    }
    return "unknown";
}

screen::ScenarioTitleError map_level_file_error(og::data::LevelFileIoError err)
{
    switch (err)
    {
        case og::data::LevelFileIoError::None:
            return screen::ScenarioTitleError::None;
        case og::data::LevelFileIoError::OpenReadFailed:
            return screen::ScenarioTitleError::OpenReadFailed;
        case og::data::LevelFileIoError::InvalidHeader:
            return screen::ScenarioTitleError::InvalidHeader;
        case og::data::LevelFileIoError::UnsupportedVersion:
            return screen::ScenarioTitleError::UnsupportedVersion;
        case og::data::LevelFileIoError::ParseFailed:
        case og::data::LevelFileIoError::OpenWriteFailed:
        case og::data::LevelFileIoError::SerializeFailed:
            return screen::ScenarioTitleError::ReadFailed;
    }
    return screen::ScenarioTitleError::ReadFailed;
}

const char* save_data_io_error_string(SaveDataIoError err)
{
    switch (err)
    {
        case SaveDataIoError::None:
            return "none";
        case SaveDataIoError::OpenReadFailed:
            return "open_read_failed";
        case SaveDataIoError::OpenWriteFailed:
            return "open_write_failed";
        case SaveDataIoError::ReadFailed:
            return "read_failed";
        case SaveDataIoError::WriteFailed:
            return "write_failed";
        case SaveDataIoError::InvalidHeader:
            return "invalid_header";
        case SaveDataIoError::UnsupportedVersion:
            return "unsupported_version";
        case SaveDataIoError::CampaignLoadFailed:
            return "campaign_load_failed";
    }
    return "unknown";
}

} // namespace


// From picker.cpp
extern Sint32 calculate_level(Uint32 temp_exp);
bool yes_or_no_prompt(const char* title, const char* message, bool default_value);
void popup_dialog(const char* title, const char* message);

namespace
{

void cleanup_dead_view_controls(screen& self)
{
    // During an active classic respawn mode or an active scripted
    // (TYPE_SCRIPTED) mode, a dead player corpse with a pending revive
    // entry stays bound: the camera holds on the corpse until the revive.
    // Strictly gated on those modes so plain non-respawning behavior is
    // byte-identical.
    const GameWorld& world = self.world();
    const bool respawn_keepalive =
        og::sim::classic_respawn_active(world) ||
        og::sim::mode_scripted_active(world);
    for (int i = 0; i < self.numviews; i++)
    {
        walker* const control = self.viewob[i]->control;
        if (control == nullptr || !control->dead())
            continue;
        if (respawn_keepalive && control->myguy != nullptr &&
            og::sim::respawn_pending_player(world.respawn,
                                                control->entity_id()))
        {
            continue;
        }
        // The view keeps its camera on this frame instead of flashing the
        // map's corner before the seat moves to its next walker.
        self.viewob[i]->hold_camera_for_lost_control(world.tick_count_);
        self.viewob[i]->control = nullptr;
    }
}

screen::TickWorldBatches split_screen_event_batches(
    const og::sim::SimEventBatch& source)
{
    og::sim::SimEventBatch cosmetic_batch;
    og::sim::GameFlowEventBatch game_flow_batch;
    og::sim::split_event_batches(source, cosmetic_batch, game_flow_batch);

    return {std::move(cosmetic_batch), std::move(game_flow_batch)};
}

void dispatch_cosmetic_screen_events(screen& self,
                                     const std::vector<og::sim::Event>& events)
{
    cleanup_dead_view_controls(self);
    for (const auto& ev : events)
    {
        switch (ev.kind)
        {
            case og::sim::EventKind::PlaySound:
                {
                    // A targeted clang belongs to its line: it plays only if
                    // some view on this machine holds that global seat. The
                    // audio deck is one per machine, not one per view, so
                    // "any match" is the whole rule — a split-screen pair
                    // hears one clang, a machine with no such seat hears none.
                    if (ev.target_player >= 0)
                    {
                        bool addressed_here = false;
                        for (short vi = 0; vi < self.numviews; vi++)
                        {
                            if (static_cast<std::int32_t>(
                                    self.viewob[vi]->global_player_index_) ==
                                ev.target_player)
                            {
                                addressed_here = true;
                                break;
                            }
                        }
                        if (!addressed_here)
                            break;
                    }
                    // A placed sound plays only while some view on this
                    // machine shows its source: the old game's on-screen
                    // test, asked per machine (#468). Seat views only; the
                    // camera pane is not one. An unplaced cue (c == 0)
                    // plays everywhere. In a mission of several levels a
                    // view shows one level (docs/multi-level-design.md
                    // section 11): it shows the sounds placed in that one.
                    if (const auto source = og::sim::unpack_sound_source(ev.c))
                    {
                        const bool mission = og::mission::level_count(self.world()) > 1;
                        bool shown = false;
                        for (short vi = 0; vi < self.numviews && !shown; vi++)
                        {
                            const viewscreen& v = *self.viewob[vi];
                            if (mission &&
                                og::mission::index_of(v.shown_level(self.world())) !=
                                    static_cast<int>(ev.level))
                                continue;
                            shown = og::core::box_on_view(
                                source->x, source->y, source->span,
                                source->span, v.topx, v.topy, v.xview,
                                v.yview);
                        }
                        if (!shown)
                            break;
                    }
                    const PlatformBridge& bridge = platform_bridge();
                    if (bridge.play_sound)
                        bridge.play_sound(static_cast<int>(ev.a));
                }
                break;
            case og::sim::EventKind::Notification:
                if (!ev.text.empty())
                {
                    short duration = ev.a ? static_cast<short>(ev.a)
                                          : STANDARD_TEXT_TIME;
                    for (short vi = 0; vi < self.numviews; vi++)
                    {
                        // A targeted line belongs to one global player's own
                        // view. Spectator views (no seat, index -1) never
                        // match, so they see only broadcasts. Compare in the
                        // event's own width: narrowing the target to short
                        // first would alias an out-of-range value onto a real
                        // seat (65536 -> seat 0).
                        if (ev.target_player >= 0 &&
                            static_cast<std::int32_t>(
                                self.viewob[vi]->global_player_index_) !=
                                ev.target_player)
                            continue;
                        self.viewob[vi]->set_display_text(ev.text, duration);
                    }
                }
                break;
            case og::sim::EventKind::SetPalette:
                self.show_palette_id(
                    static_cast<std::uint8_t>(ev.a == 0 ? 0 : 1));
                break;
            case og::sim::EventKind::RequestRedraw:
                self.redrawme = 1;
                break;
            case og::sim::EventKind::LevelMove:
                {
                    // The move says what kind it was: the glide and the fall
                    // cue read it (effects.h), never the tiles around it.
                    const og::sim::LevelMovePayload move = og::sim::unpack_level_move(ev.b);
                    effects_note_level_move(ev.a, static_cast<og::mission::TransferKind>(move.kind),
                                            move.from, move.to);
                }
                break;
            case og::sim::EventKind::None:
            case og::sim::EventKind::EndGame:
            case og::sim::EventKind::SetEnd:
            case og::sim::EventKind::RequestExitConfirmation:
            case og::sim::EventKind::WithdrawToLevel:
            case og::sim::EventKind::ScoreChange:
            case og::sim::EventKind::DamageTile:
            // Floating numbers are applied to the mirror world by GameClient
            // (damage_number_event.cpp) and painted by walker_draw; the screen
            // dispatcher has nothing to do with them.
            case og::sim::EventKind::DamageNumber:
            default:
                break;
        }
    }
}

bool dispatch_game_flow_screen_events(screen& self,
                                      const std::vector<og::sim::Event>& events)
{
    cleanup_dead_view_controls(self);

    const og::sim::Event* first_exit_request = nullptr;
    const og::sim::Event* first_withdraw_request = nullptr;
    for (const auto& ev : events)
    {
        switch (ev.kind)
        {
            case og::sim::EventKind::EndGame:
                self.sync_save_data_from_world();
                // The server ended the level and says why (a level grown too
                // large to send): the players read it before the results.
                if (!ev.text.empty())
                    popup_dialog("Mission ended", ev.text.c_str());
                return self.endgame(static_cast<short>(ev.a),
                                    static_cast<short>(
                                        static_cast<std::int32_t>(ev.b)));
            case og::sim::EventKind::SetEnd:
                self.world().end = 1;
                break;
            case og::sim::EventKind::RequestExitConfirmation:
                if (first_exit_request == nullptr)
                    first_exit_request = &ev;
                break;
            case og::sim::EventKind::WithdrawToLevel:
                if (first_withdraw_request == nullptr)
                    first_withdraw_request = &ev;
                break;
            case og::sim::EventKind::ScoreChange:
                self.redrawme = 1;
                break;
            case og::sim::EventKind::DamageTile:
                // The tile is damaged in the level of the mission the event
                // happened in (docs/multi-level-design.md section 10), as the
                // server damages it; an index the mission lacks is dropped.
                if (GameWorld* const level =
                        og::mission::level_at(self.world(), static_cast<int>(ev.level)))
                {
                    level->damage_tile(static_cast<short>(ev.a),
                                       static_cast<short>(ev.b));
                }
                break;
            case og::sim::EventKind::None:
            case og::sim::EventKind::PlaySound:
            case og::sim::EventKind::Notification:
            case og::sim::EventKind::SetPalette:
            case og::sim::EventKind::RequestRedraw:
            case og::sim::EventKind::DamageNumber:
            case og::sim::EventKind::LevelMove:
            default:
                break;
        }
    }

    if (first_exit_request != nullptr)
    {
        const short destination_level =
            static_cast<short>(static_cast<std::int32_t>(first_exit_request->a));
        const bool is_withdraw_prompt = first_exit_request->b != 0;
        std::string prompt_text = first_exit_request->text;
        if (prompt_text.empty())
        {
            if (is_withdraw_prompt)
                prompt_text = std::format("Withdraw to Level {}?", destination_level);
            else
                prompt_text = std::format("Exit to Level {}?", destination_level);
        }

        const bool accepted = yes_or_no_prompt("Exit Field", prompt_text.c_str(), false);
        self.redrawme = 1;
        if (accepted)
        {
            if (is_withdraw_prompt)
            {
                short withdraw_level = destination_level;
                if (first_withdraw_request != nullptr)
                {
                    withdraw_level = static_cast<short>(
                        static_cast<std::int32_t>(first_withdraw_request->a));
                }

                const SaveDataIoError load_error = self.save_data.load_with_error(
                    og::data::active_company_slot());
                if (load_error != SaveDataIoError::None)
                {
                    LogError("withdraw_load_failed target_level={} error={}\n",
                             withdraw_level,
                             save_data_io_error_string(load_error));
                    self.sync_save_data_from_world();
                    self.world().withdraw_requested = false;
                    self.world().withdraw_level = -1;
                    return 1;
                }

                self.save_data.scen_num = withdraw_level;
                const SaveDataIoError save_error =
                    self.save_data.save_with_error(
                        og::data::active_company_slot());
                if (save_error != SaveDataIoError::None)
                {
                    LogError("withdraw_save_failed target_level={} error={}\n",
                             withdraw_level,
                             save_data_io_error_string(save_error));
                    self.sync_save_data_from_world();
                    self.world().withdraw_requested = false;
                    self.world().withdraw_level = -1;
                    return 1;
                }
                self.sync_world_from_save_data();
                return self.endgame(1, withdraw_level);
            }

            self.sync_save_data_from_world();
            self.world().withdraw_requested = false;
            self.world().withdraw_level = -1;
            return self.endgame(0, destination_level);
        }

        self.world().withdraw_requested = false;
        self.world().withdraw_level = -1;
    }
    else if (first_withdraw_request != nullptr)
    {
        self.world().withdraw_requested = false;
        self.world().withdraw_level = -1;
    }

    if (self.world().game_ended && !self.world().end)
    {
        self.sync_save_data_from_world();
        return self.endgame(self.world().ending, self.world().next_level);
    }

    if (self.world().end)
        return 1;

    return 1;
}

} // namespace
loader* sdl_entity_loader();

// Screen window boundaries now come from the world canvas dims via
// og::view_layout::compute_view_layout instead of the retired S_* / T_*
// absolute constants. Classic-pinned screens still resolve to 320x200.
inline constexpr int MAX_SPREAD = 10; // this controls find_near_foe

// load_version_* functions now live in level_runtime_data.cpp and take
// OgFile& + LevelRuntimeData*



Uint32 random(Uint32 x)
{
	if (x < 1)
		return 0;
	return static_cast<Uint32>( (static_cast<Uint32>(rand())) % x);
}

void screen::set_fullscreen(bool fullscreen)
{
    video_impl_->set_fullscreen(fullscreen);
}

void screen::clearbuffer()
{
    video_impl_->clearbuffer();
}

void screen::clearbuffer(int x, int y, int w, int h)
{
    video_impl_->clearbuffer(x, y, w, h);
}

void screen::clear_window()
{
    video_impl_->clear_window();
}

void screen::fastbox(Sint32 startx, Sint32 starty, Sint32 xsize, Sint32 ysize,
                     unsigned char color)
{
    video_impl_->fastbox(startx, starty, xsize, ysize, color);
}

void screen::fastbox(Sint32 startx, Sint32 starty, Sint32 xsize, Sint32 ysize,
                     unsigned char color, unsigned char flag)
{
    video_impl_->fastbox(startx, starty, xsize, ysize, color, flag);
}

void screen::fastbox_outline(Sint32 startx, Sint32 starty, Sint32 xsize,
                             Sint32 ysize, unsigned char color)
{
    video_impl_->fastbox_outline(startx, starty, xsize, ysize, color);
}

void screen::point(Sint32 x, Sint32 y, unsigned char color)
{
    video_impl_->point(x, y, color);
}

void screen::pointb(Sint32 x, Sint32 y, unsigned char color)
{
    video_impl_->pointb(x, y, color);
}

void screen::pointb(Sint32 x, Sint32 y, unsigned char color, unsigned char alpha)
{
    video_impl_->pointb(x, y, color, alpha);
}

void screen::pointb(int offset, unsigned char color)
{
    video_impl_->pointb(offset, color);
}

void screen::pointb(Sint32 x, Sint32 y, int r, int g, int b)
{
    video_impl_->pointb(x, y, r, g, b);
}

void screen::hor_line(Sint32 x, Sint32 y, Sint32 length, unsigned char color)
{
    video_impl_->hor_line(x, y, length, color);
}

void screen::ver_line(Sint32 x, Sint32 y, Sint32 length, unsigned char color)
{
    video_impl_->ver_line(x, y, length, color);
}

void screen::hor_line(Sint32 x, Sint32 y, Sint32 length, unsigned char color,
                      Sint32 tobuffer)
{
    video_impl_->hor_line(x, y, length, color, tobuffer);
}

void screen::hor_line_alpha(Sint32 x, Sint32 y, Sint32 length, unsigned char color,
                            Uint8 alpha)
{
    video_impl_->hor_line_alpha(x, y, length, color, alpha);
}

void screen::ver_line(Sint32 x, Sint32 y, Sint32 length, unsigned char color,
                      Sint32 tobuffer)
{
    video_impl_->ver_line(x, y, length, color, tobuffer);
}

void screen::draw_line(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                       unsigned char color)
{
    video_impl_->draw_line(x1, y1, x2, y2, color);
}

void screen::do_cycle(Sint32 curmode, Sint32 maxmode)
{
    video_impl_->do_cycle(curmode, maxmode);
}

// The palette the mission shows, by id (0 the level's own, 1 FREEZE TIME's
// blue), written once per change (#414): every snapshot re-sends the id, and
// a set_palette on every tick put the water and lava bands back to rotation 0
// before do_cycle could turn them, so they flickered between two steps
// instead of flowing. `force` always writes (the mission-end restores, #365:
// once the cycle really turns, curpal_ is rotated and must be set back).
void screen::show_palette_id(std::uint8_t id, bool force)
{
    const int want = id == 0 ? 0 : 1;
    world_.current_palette_id = static_cast<std::uint8_t>(want);
    if (!force && og::runtime::current_session->shown_palette_id_ == want)
        return;
    set_palette(want == 0 ? ourpalette : bluepalette); // marks the id unknown ...
    og::runtime::current_session->shown_palette_id_ = want; // ... this stamps it
    redrawme = 1;
}

void screen::putdata(Sint32 startx, Sint32 starty, Sint32 xsize, Sint32 ysize,
                     std::span<const unsigned char> sourcedata)
{
    video_impl_->putdata(startx, starty, xsize, ysize, sourcedata);
}

void screen::putdata_alpha(Sint32 startx, Sint32 starty, Sint32 xsize,
                           Sint32 ysize,
                           std::span<const unsigned char> sourcedata,
                           unsigned char alpha)
{
    video_impl_->putdata_alpha(startx, starty, xsize, ysize, sourcedata, alpha);
}

void screen::putdatatext(Sint32 startx, Sint32 starty, Sint32 xsize, Sint32 ysize,
                         std::span<const unsigned char> sourcedata,
                         unsigned char color)
{
    video_impl_->putdatatext(startx, starty, xsize, ysize, sourcedata, color);
}

void screen::putbuffer(Sint32 tilestartx, Sint32 tilestarty,
                       Sint32 tilewidth, Sint32 tileheight, Sint32 portstartx,
                       Sint32 portstarty, Sint32 portendx, Sint32 portendy,
                       std::span<const unsigned char> sourceptr)
{
    video_impl_->putbuffer(tilestartx, tilestarty, tilewidth, tileheight,
                           portstartx, portstarty, portendx, portendy, sourceptr);
}

void screen::putbuffer_alpha(Sint32 tilestartx, Sint32 tilestarty,
                             Sint32 tilewidth, Sint32 tileheight,
                             Sint32 portstartx, Sint32 portstarty,
                             Sint32 portendx, Sint32 portendy,
                             std::span<const unsigned char> sourceptr,
                             unsigned char alpha)
{
    video_impl_->putbuffer_alpha(tilestartx, tilestarty, tilewidth, tileheight,
                                 portstartx, portstarty, portendx, portendy,
                                 sourceptr, alpha);
}

void screen::putbuffer_surface(Sint32 tilestartx, Sint32 tilestarty,
                               Sint32 tilewidth, Sint32 tileheight,
                               Sint32 portstartx, Sint32 portstarty,
                               Sint32 portendx, Sint32 portendy,
                               void* sourceptr)
{
    video_impl_->putbuffer_surface(tilestartx, tilestarty, tilewidth, tileheight,
                                   portstartx, portstarty, portendx, portendy,
                                   sourceptr);
}

void* screen::create_accel_surface(std::span<const unsigned char> indexed_pixels,
                                   Sint32 width, Sint32 height)
{
    return video_impl_->create_accel_surface(indexed_pixels, width, height);
}

void screen::destroy_accel_surface(void* surface)
{
    video_impl_->destroy_accel_surface(surface);
}

NativeWorldViewSource screen::begin_native_world_view(
    std::span<const NativeWorldViewDestination> destinations)
{
    return video_impl_->begin_native_world_view(destinations);
}

bool screen::end_native_world_view()
{
    return video_impl_->end_native_world_view();
}

void screen::cancel_native_world_view()
{
    video_impl_->cancel_native_world_view();
}

bool screen::draw_rgba_scaled(const og::io::RgbaImage& image, Sint32 x,
                              Sint32 y, Sint32 w, Sint32 h)
{
    return video_impl_->draw_rgba_scaled(image, x, y, w, h);
}

bool screen::begin_native_hud_sprite(
    const NativeWorldViewDestination& destination, int src_w, int src_h)
{
    return video_impl_->begin_native_hud_sprite(destination, src_w, src_h);
}

bool screen::end_native_hud_sprite()
{
    return video_impl_->end_native_hud_sprite();
}

void screen::cancel_native_hud_sprite()
{
    video_impl_->cancel_native_hud_sprite();
}

bool screen::floor_layer_begin(Sint32 x, Sint32 y, Sint32 w, Sint32 h)
{
    return video_impl_->floor_layer_begin(x, y, w, h);
}

void screen::floor_layer_end(Sint32 x, Sint32 y, Sint32 w, Sint32 h,
                             float scale, Sint32 cx, Sint32 cy,
                             unsigned char alpha,
                             DepthFxParams fx,
                             Sint32 pad_x, Sint32 pad_y)
{
    video_impl_->floor_layer_end(x, y, w, h, scale, cx, cy, alpha, fx,
                                 pad_x, pad_y);
}

void screen::fail_next_floor_layer_allocation_for_testing()
{
    video_impl_->fail_next_floor_layer_allocation_for_testing();
}

int screen::floor_layer_fallback_count_for_testing() const
{
    return video_impl_->floor_layer_fallback_count_for_testing();
}

std::int64_t screen::floor_layer_source_pixels_for_testing() const
{
    return video_impl_->floor_layer_source_pixels_for_testing();
}

std::int64_t screen::floor_layer_scaled_pixels_for_testing() const
{
    return video_impl_->floor_layer_scaled_pixels_for_testing();
}

bool screen::floor_layer_redirect_active_for_testing() const
{
    return video_impl_->floor_layer_redirect_active_for_testing();
}

void screen::walkputbuffer(Sint32 walkerstartx, Sint32 walkerstarty,
                           Sint32 walkerwidth, Sint32 walkerheight,
                           Sint32 portstartx, Sint32 portstarty,
                           Sint32 portendx, Sint32 portendy,
                           std::span<const unsigned char> sourceptr,
                           unsigned char teamcolor)
{
    video_impl_->walkputbuffer(walkerstartx, walkerstarty, walkerwidth,
                               walkerheight, portstartx, portstarty, portendx,
                               portendy, sourceptr, teamcolor);
}

void screen::walkputbuffer_flash(Sint32 walkerstartx, Sint32 walkerstarty,
                                 Sint32 walkerwidth, Sint32 walkerheight,
                                 Sint32 portstartx, Sint32 portstarty,
                                 Sint32 portendx, Sint32 portendy,
                                 std::span<const unsigned char> sourceptr,
                                 unsigned char teamcolor)
{
    video_impl_->walkputbuffer_flash(walkerstartx, walkerstarty, walkerwidth,
                                     walkerheight, portstartx, portstarty,
                                     portendx, portendy, sourceptr, teamcolor);
}

void screen::walkputbuffertext(Sint32 walkerstartx, Sint32 walkerstarty,
                               Sint32 walkerwidth, Sint32 walkerheight,
                               Sint32 portstartx, Sint32 portstarty,
                               Sint32 portendx, Sint32 portendy,
                               std::span<const unsigned char> sourceptr,
                               unsigned char teamcolor)
{
    video_impl_->walkputbuffertext(walkerstartx, walkerstarty, walkerwidth,
                                   walkerheight, portstartx, portstarty,
                                   portendx, portendy, sourceptr, teamcolor);
}

void screen::walkputbuffertext_alpha(Sint32 walkerstartx, Sint32 walkerstarty,
                                     Sint32 walkerwidth, Sint32 walkerheight,
                                     Sint32 portstartx, Sint32 portstarty,
                                     Sint32 portendx, Sint32 portendy,
                                     std::span<const unsigned char> sourceptr,
                                     unsigned char teamcolor, Uint8 alpha)
{
    video_impl_->walkputbuffertext_alpha(walkerstartx, walkerstarty, walkerwidth,
                                         walkerheight, portstartx, portstarty,
                                         portendx, portendy, sourceptr,
                                         teamcolor, alpha);
}

void screen::walkputbuffer_alpha(Sint32 walkerstartx, Sint32 walkerstarty,
                                 Sint32 walkerwidth, Sint32 walkerheight,
                                 Sint32 portstartx, Sint32 portstarty,
                                 Sint32 portendx, Sint32 portendy,
                                 std::span<const unsigned char> sourceptr,
                                 unsigned char teamcolor, Uint8 alpha)
{
    video_impl_->walkputbuffer_alpha(walkerstartx, walkerstarty, walkerwidth,
                                     walkerheight, portstartx, portstarty,
                                     portendx, portendy, sourceptr,
                                     teamcolor, alpha);
}

void screen::walkputbuffer_shadow(Sint32 walkerstartx, Sint32 walkerstarty,
                                  Sint32 walkerwidth, Sint32 walkerheight,
                                  Sint32 portstartx, Sint32 portstarty,
                                  Sint32 portendx, Sint32 portendy,
                                  std::span<const unsigned char> sourceptr,
                                  Uint8 alpha, Sint32 height_divisor,
                                  Sint32 inset)
{
    video_impl_->walkputbuffer_shadow(walkerstartx, walkerstarty, walkerwidth,
                                      walkerheight, portstartx, portstarty,
                                      portendx, portendy, sourceptr, alpha,
                                      height_divisor, inset);
}

void screen::walkputbuffer_reflect(Sint32 walkerstartx, Sint32 walkerstarty,
                                   Sint32 walkerwidth, Sint32 walkerheight,
                                   Sint32 portstartx, Sint32 portstarty,
                                   Sint32 portendx, Sint32 portendy,
                                   std::span<const unsigned char> sourceptr,
                                   unsigned char teamcolor, Uint8 alpha,
                                   std::span<const unsigned char> grid,
                                   Sint32 gridw, Sint32 gridh,
                                   Sint32 world_offset_x, Sint32 world_offset_y,
                                   std::span<const bool, 256> reflect_mask)
{
    video_impl_->walkputbuffer_reflect(walkerstartx, walkerstarty, walkerwidth,
                                       walkerheight, portstartx, portstarty,
                                       portendx, portendy, sourceptr,
                                       teamcolor, alpha, grid, gridw, gridh,
                                       world_offset_x, world_offset_y,
                                       reflect_mask);
}

void screen::walkputbuffer_reflect(Sint32 walkerstartx, Sint32 walkerstarty,
                                   Sint32 walkerwidth, Sint32 walkerheight,
                                   Sint32 portstartx, Sint32 portstarty,
                                   Sint32 portendx, Sint32 portendy,
                                   std::span<const unsigned char> sourceptr,
                                   unsigned char teamcolor, Uint8 alpha,
                                   std::span<const unsigned char> grid,
                                   Sint32 gridw, Sint32 gridh,
                                   Sint32 world_offset_x, Sint32 world_offset_y)
{
    walkputbuffer_reflect(walkerstartx, walkerstarty, walkerwidth,
                          walkerheight, portstartx, portstarty,
                          portendx, portendy, sourceptr,
                          teamcolor, alpha, grid, gridw, gridh,
                          world_offset_x, world_offset_y, reflective_tiles());
}

void screen::walkputbuffer(Sint32 walkerstartx, Sint32 walkerstarty,
                           Sint32 walkerwidth, Sint32 walkerheight,
                           Sint32 portstartx, Sint32 portstarty,
                           Sint32 portendx, Sint32 portendy,
                           std::span<const unsigned char> sourceptr,
                           unsigned char teamcolor, unsigned char mode,
                           Sint32 invisibility, unsigned char outline,
                           unsigned char shifttype)
{
    video_impl_->walkputbuffer(walkerstartx, walkerstarty, walkerwidth,
                               walkerheight, portstartx, portstarty, portendx,
                               portendy, sourceptr, teamcolor, mode,
                               invisibility, outline, shifttype);
}

void screen::buffer_to_screen(Sint32 viewstartx, Sint32 viewstarty,
                              Sint32 viewwidth, Sint32 viewheight)
{
    TRACE("present", "buffer_to_screen %d %d %d %d",
          viewstartx, viewstarty, viewwidth, viewheight);
    video_impl_->buffer_to_screen(viewstartx, viewstarty, viewwidth, viewheight);
#ifdef TESTING
    // FX-capture hook (scripts/fx_review): with OG_DUMP_DIR set, every 3rd
    // presented frame is written as a P6 PPM so blocking menu flows — which
    // never return control to a test loop — can be filmed live.
    if (const char* dump_dir = getenv("OG_DUMP_DIR"))
    {
        static int dump_counter = 0;
        if (dump_counter++ % 3 == 0)
        {
            static int dump_frame = 0;
            char path[512];
            snprintf(path, sizeof(path), "%s/%03d.ppm", dump_dir, dump_frame++);
            FILE* fp = fopen(path, "wb");
            if (fp)
            {
                fprintf(fp, "P6\n320 200\n255\n");
                for (int j = 0; j < 200; j++)
                    for (int i = 0; i < 320; i++)
                    {
                        Uint8 r, g, b;
                        get_pixel(i, j, &r, &g, &b);
                        fputc(r, fp);
                        fputc(g, fp);
                        fputc(b, fp);
                    }
                fclose(fp);
            }
        }
    }

    if (g_test_present_pause_requested.load(std::memory_order_acquire))
    {
        g_test_present_paused.store(true, std::memory_order_release);
        const auto deadline = std::chrono::steady_clock::now()
                            + std::chrono::seconds(30);
        while (g_test_present_pause_requested.load(std::memory_order_acquire))
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                fprintf(stderr,
                        "test frame capture held the presenter for more than "
                        "30000 ms\n");
                fflush(stderr);
                abort();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        g_test_present_paused.store(false, std::memory_order_release);
    }
#endif
}

void screen::draw_box(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                      unsigned char color, Sint32 filled)
{
    video_impl_->draw_box(x1, y1, x2, y2, color, filled);
}

void screen::draw_box(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                      unsigned char color, Sint32 filled, Sint32 tobuffer)
{
    video_impl_->draw_box(x1, y1, x2, y2, color, filled, tobuffer);
}

void screen::draw_rect_filled(Sint32 x, Sint32 y, Uint32 w, Uint32 h,
                              unsigned char color, Uint8 alpha)
{
    video_impl_->draw_rect_filled(x, y, w, h, color, alpha);
}

void screen::draw_button_inverted(Sint32 x, Sint32 y, Uint32 w, Uint32 h)
{
    video_impl_->draw_button_inverted(x, y, w, h);
}

void screen::draw_button(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2, Sint32 border)
{
    video_impl_->draw_button(x1, y1, x2, y2, border);
}

void screen::draw_button(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                         Sint32 border, Sint32 tobuffer)
{
    video_impl_->draw_button(x1, y1, x2, y2, border, tobuffer);
}

void screen::draw_button_colored(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                                 bool use_border, int base_color, int high_color,
                                 int shadow_color)
{
    video_impl_->draw_button_colored(x1, y1, x2, y2, use_border, base_color,
                                     high_color, shadow_color);
}

Sint32 screen::draw_dialog(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2,
                           const char* header)
{
    return video_impl_->draw_dialog(x1, y1, x2, y2, header);
}

void screen::draw_text_bar(Sint32 x1, Sint32 y1, Sint32 x2, Sint32 y2)
{
    video_impl_->draw_text_bar(x1, y1, x2, y2);
}

void screen::darken_screen()
{
    video_impl_->darken_screen();
}

//buffers: like buffer_to_screen but automaticaly swaps the entire screen
void screen::swap()
{
    // Presents only through the platform bridge: every platform root installs
    // one before a screen exists (game_session.cpp make_sdl_platform_bridge,
    // platform_headless.cpp), and Screen::swap in sai2x.cpp is the single
    // present site. No fallback: a second present path is exactly what the
    // fade-ownership rule (sai2x.h window_is_black) forbids.
    const PlatformBridge& bridge = platform_bridge();
    if (bridge.present_frame)
    {
        bridge.present_frame();
    }
}

void screen::get_pixel(int x, int y, Uint8* r, Uint8* g, Uint8* b)
{
    video_impl_->get_pixel(x, y, r, g, b);
}

int screen::get_pixel(int x, int y, int* index)
{
    return video_impl_->get_pixel(x, y, index);
}

int screen::get_pixel(int offset)
{
    return video_impl_->get_pixel(offset);
}

bool screen::save_screenshot()
{
    return video_impl_->save_screenshot();
}

void screen::fade_between24(void* surface, const Uint8* from, const Uint8* to,
                            int amount)
{
    video_impl_->fade_between24(surface, from, to, amount);
}

void screen::set_render_interpolation_client(
    const og::sim::GameClient* client) noexcept
{
    render_interpolation_client_ = client;
}

void screen::set_render_interpolation_speed_factor(float speed_factor) noexcept
{
    render_interpolation_speed_factor_ = std::max(speed_factor, 0.0f);
}

int screen::fade_between(void* old_surface, void* new_surface, void* dest_surface)
{
    return video_impl_->fade_between(old_surface, new_surface, dest_surface);
}

int screen::fadeblack(bool fade_in)
{
    return video_impl_->fadeblack(fade_in);
}

bool screen::window_is_black()
{
    // A headless session has no window; nothing is ever shown.
    return video_impl_ == nullptr || video_impl_->window_is_black();
}

#ifdef TESTING
#include "../../tests/coverage_internal/screen_observers.inc"
#endif

// ************************************************************
//  SCREEN -- graphics routines
//
//  This object is the video graphics object.  All display
//  must pass through this object, and all on-screen objects
//  are found in this object.
// ************************************************************


// Common initialization logic shared by both constructors.
void screen::init_common(short howmany, bool has_display)
{
    // Register this screen as the current session's myscreen_ so the myscreen
    // macro resolves during the rest of construction (text rendering, etc.).
    if (og::runtime::current_session)
        og::runtime::current_session->myscreen_ = this;
    myloader = sdl_entity_loader();
    level_runtime_data_.attach_world(&world_);

    TRACE("init", "screen constructor: numviews=%d display=%d", howmany, has_display);

	grab_timer();

	timerstart = static_cast<Uint32>(query_timer_control());
	framecount = 0;
    render_interpolation_client_ = nullptr;
    render_interpolation_speed_factor_ = 1.0f;

	world_.control_hp = 0;

	// Load the palette ..
	load_and_set_palette("our.pal", newpalette);

	// Loading-screen text references (only used when has_display is true).
	text& load_text = text_normal;
	constexpr Sint32 load_left = 66;

	if (has_display) {
		draw_button(60, 50, 260, 110, 2, 1);
		draw_text_bar(64, 54, 256, 62);
		load_text.write_y(56, "Loading Gladiator..Please Wait", RED, 1);
		draw_text_bar(64, 64, 256, 106);
		load_text.write_xy(load_left, 70, "Loading Graphics...", DARK_BLUE, 1);
		buffer_to_screen(0, 0, canvas_w(), canvas_h());
		load_text.write_xy(load_left, 70, "Loading Graphics...Done", DARK_BLUE, 1);
		load_text.write_xy(load_left, 78, "Loading Gameplay Info...", DARK_BLUE, 1);
		buffer_to_screen(0, 0, canvas_w(), canvas_h());
	}

	update_overscan_setting();

	palmode = 0;
	world_.end = 0;
	world_.timer_wait = 6;
	redrawme = 1;
	cyclemode = 1;
	world_.enemy_freeze = 0;
	world_.level_done = 0;
	world_.retry = false;

	numviews = howmany;
    for (auto& view : viewob)
        view.reset();
    initialize_views();

	if (has_display) {
		load_text.write_xy(load_left, 78, "Loading Gameplay Info...Done", DARK_BLUE, 1);
		load_text.write_xy(load_left, 86, "Initializing Display...Done", DARK_BLUE, 1);
		load_text.write_xy(load_left, 94, "Initializing Sound...", DARK_BLUE, 1);
		buffer_to_screen(0, 0, canvas_w(), canvas_h());
	}

    // Init the sound data
    soundp = create_soundob(false);
    if (!cfg.is_on("sound", "sound")) {
        soundp->set_sound(1);
    }

	if (has_display) {
		load_text.write_xy(load_left, 94, "Initializing Sound...Done", DARK_BLUE, 1);
		buffer_to_screen(0, 0, canvas_w(), canvas_h());
	}

	init_all_registries();

	sync_world_from_save_data();
}

screen::screen(GameWorld& world, std::unique_ptr<video> video_impl, short howmany,
               bool has_display)
    : video()
    , video_impl_(std::move(video_impl))
    , ourpalette(video_impl_->ourpalette_ref())
    , redpalette(video_impl_->redpalette_ref())
    , bluepalette(video_impl_->bluepalette_ref())
    , dospalette(video_impl_->dospalette_ref())
    , cyclemode(video_impl_->cyclemode_ref())
    , text_normal(video_impl_->text_normal_ref())
    , text_big(video_impl_->text_big_ref())
    , world_(world)
    , myloader(nullptr)
    , level_runtime_data_(1, false, &sdl_level_data_hooks(), &level_visuals_)
    , damage_number_render_context_(
          std::make_unique<DamageNumberRenderContext>())
    , ability_icons_(std::make_unique<og::ui::AbilityIcons>())
{
    init_common(howmany, has_display);
}

screen::~screen()
{
	release_timer();
	soundp.reset();
	cleanup(1); //make sure we've cleaned up
}

DamageNumberRenderContext& screen::damage_number_render_context() noexcept
{
    return *damage_number_render_context_;
}

const DamageNumberRenderContext& screen::damage_number_render_context() const
    noexcept
{
    return *damage_number_render_context_;
}

og::ui::AbilityIcons& screen::ability_icons() noexcept
{
    return *ability_icons_;
}

void screen::initialize_views()
{
    // Debounce state is shared across view instances, so fresh gameplay/replay
    // startup must clear it before creating a new view set.
    reset_viewscreen_input_debounce();

    // The constructor rects are computed from the world canvas dims (FULL
    // layout); they are then immediately overridden by the constructor's own
    // resize(prefs[PREF_VIEW]) call, which re-derives the geometry from the
    // same canvas dims plus the player's saved view mode.
    // Even though it looks okay here, these positions and sizes are overridden by viewscreen::resize() later.
	if (numviews >= 1 && numviews <= MAX_VIEWS)
	{
		for (Sint32 i = 0; i < numviews; i++)
		{
			const og::view_layout::ViewLayout r =
			    og::view_layout::compute_view_layout(
			        numviews, static_cast<int>(i), og::view_layout::kModeFull,
			        world_canvas_w(), world_canvas_h());
			viewob[i] = std::make_unique<viewscreen>(
			    static_cast<short>(r.x), static_cast<short>(r.y),
			    static_cast<short>(r.w), static_cast<short>(r.h),
			    static_cast<short>(i));
		}
	}
	else
    {
        LogError("screen_init_views_failed numviews={}\n", numviews);
        numviews = 0; // no views created for an unsupported count; keep per-frame loops in-bounds
    }
	// §7.1: each constructor-time resize ran against a provisional view set;
	// with every view live, fold the deepest per-view zoom into the canvas
	// and publish the presentation partition. All views at GAME recompute the
	// identical geometry with no canvas change and an empty partition.
	relayout_views();
}

int screen::min_view_zoom_scale_num() const
{
	int n_min = og::kViewScaleNumMax;
	for (Sint32 i = 0; i < numviews && i < MAX_VIEWS; i++)
	{
		if (viewob[i])
			n_min = std::min(
			    n_min, static_cast<int>(viewob[i]->view_scale_num()));
	}
	return n_min;
}

// Re-derives every live viewscreen's geometry from the current world canvas
// dimensions. Called after graphics/zoom changes the logical size, a
// per-view zoom cycles, seats change, or the level editor pins/restores the
// classic canvas. §7.1 composition order: (1) fold the deepest per-view zoom
// into the canvas dims (no-op at n_min == 10 / pinned classic / unchanged
// dims), (2) re-derive every window + slot, (3) publish the presentation
// partition (empty when every window fills its slot — the byte-identical
// single-blit path). Render/geometry only: the sim and transports are never
// touched here.
void screen::relayout_views()
{
	// Stale-pixel rule (§6): remember a live inset rect BEFORE the dock
	// recompute below, so a flip to docked (or a geometry change) can scrub
	// the GameplayUI pixels the old inset leaves behind (see
	// clear_camera_inset_rect — the classic path aliases the persistent
	// World surface).
	// Every inset rect, not just the camera viewscreen's own: at 2 seats
	// there are two blocks (one above each seat's radar) and a transition
	// must scrub both. The list is empty while docked or without a camera.
	const std::vector<CameraPaneRect> old_inset_rects = camera_pane_rects_;
	// Camera dock resolution (docs/camera-views-design.md §4.5): recompute at
	// the TOP, before the seat resize loop consumes layout_pane_count(), so a
	// seat-count change never lets seats resize against a stale docked flag
	// (4 seats against a stale docked=true would consume a 5-pane count).
	// Per-machine and off-wire: local seat count never rides the declaration.
	camera_docked_ = (camera_view_ != nullptr) &&
	    (camera_style_ == og::sim::kCameraStyleAuto) && (numviews == 3);
	const int old_w = world_canvas_w();
	const int old_h = world_canvas_h();
	video_impl_->set_world_view_scale(min_view_zoom_scale_num());
	if (world_canvas_w() != old_w || world_canvas_h() != old_h)
	{
		// A live canvas replacement leaves the new surface unpainted; clear
		// once so seams and chrome insets composite over stable black until
		// the next full redraw. Never reached while every view is at GAME.
		ScopedCanvasTarget world_target(*video_impl_, CanvasTarget::World);
		video_impl_->clearbuffer();
	}
	for (Sint32 i = 0; i < numviews && i < MAX_VIEWS; i++)
	{
		if (viewob[i])
			viewob[i]->resize(viewob[i]->prefs[PREF_VIEW]);
	}
	std::vector<WorldPresentSlice> slices;
	for (Sint32 i = 0; i < numviews && i < MAX_VIEWS; i++)
	{
		const viewscreen* const v = viewob[i].get();
		if (v->xloc == v->slot_x_ && v->yloc == v->slot_y_ &&
		    v->xview == v->slot_w_ && v->yview == v->slot_h_)
			continue; // window fills the slot: the plain present covers it
		slices.push_back(WorldPresentSlice{
		    static_cast<int>(v->xloc), static_cast<int>(v->yloc),
		    static_cast<int>(v->xview), static_cast<int>(v->yview),
		    static_cast<int>(v->slot_x_), static_cast<int>(v->slot_y_),
		    static_cast<int>(v->slot_w_), static_cast<int>(v->slot_h_)});
	}
	video_impl_->set_world_present_slices(slices);
	// Camera geometry at the tail, re-derived from the flag recomputed above:
	// direct-geometry resize (slot == window), so the camera publishes no
	// present slice and never perturbs the presentation partition.
	relayout_camera_view();
	// Scrub a stale inset: the camera flipped to docked, or its rect moved.
	// (Or its rect LIST changed — a seat add/remove between 1, 2 and 4 seats
	// moves, adds or drops blocks; every previous block is scrubbed.)
	if (!old_inset_rects.empty() && camera_view_ != nullptr &&
	    (camera_docked_ || old_inset_rects != camera_pane_rects_))
		clear_camera_pane_rects(old_inset_rects);
	redrawme = 1;
}

// Derived camera geometry (docs/camera-views-design.md §6): docked = the
// fourth quadrant through the SAME pure pipeline the seats use
// (compute_view_layout + project_view_layout — no parallel layout math);
// inset = a live-art pane above each radar at 1/2 seats, or the centered
// GameplayUI-canvas rect (fixed classic density, immune to world-canvas zoom
// recomposition) at 4 seats. Always derived, never accumulated.
void screen::relayout_camera_view()
{
	camera_pane_rects_.clear();
	if (camera_view_ == nullptr)
		return;
	if (camera_docked_)
	{
		const int ui_w = gameplay_ui_canvas_w();
		const int ui_h = gameplay_ui_canvas_h();
		const og::view_layout::ViewLayout baseline =
		    og::view_layout::compute_view_layout(
		        layout_pane_count(), 3, og::view_layout::kModeFull,
		        ui_w, ui_h);
		const og::view_layout::ViewLayout r =
		    og::view_layout::project_view_layout(
		        baseline, ui_w, ui_h, world_canvas_w(), world_canvas_h());
		if (r.applies)
			camera_view_->resize(
			    static_cast<short>(r.x), static_cast<short>(r.y),
			    static_cast<short>(r.w), static_cast<short>(r.h));
		return;
	}
	const int ui_w = gameplay_ui_canvas_w();
	const int ui_h = gameplay_ui_canvas_h();
	// The inset style rule, resolved ONCE here from the local seat count
	// (docs/camera-views-design.md §6): 1 seat -> one second-minimap block,
	// 2 seats -> one such block per seat, otherwise (4 seats) the centered
	// inset. Nothing else derives it.
	switch (numviews)
	{
	case 1:
	case 2:
	{
		// One seat, the SECOND MINIMAP (maintainer ruling, §6): the lone seat
		// camera keeps its own hero at the canvas centre, so a centered inset
		// would sit exactly on top of him. The pane becomes a second minimap
		// instead — the radar's compact footprint mirrored directly above it
		// with the radar's own pane margin. Derived
		// from the COMPUTED radar position (radar_block_for_pane, the one
		// placement rule), so
		// PREF_RADAR off anchors it identically.
		// Two seats (maintainer ruling): EACH seat gets that block, stacked
		// above its own radar inside its own side-by-side pane, both showing
		// the same target at the same zoom — the loop below is the one rule
		// applied per seat, never a second copy of it.
		for (int seat = 0; seat < numviews; ++seat)
			camera_pane_rects_.push_back(
			    camera_minimap_block_for_seat(seat, ui_w, ui_h));
		break;
	}
	default:
	{
		// Inset at 4 seats (pinned geometry): w = ui_w*3/10, h = ui_h*3/10,
		// centered — the canvas centre is a pane boundary there, and
		// the bottom-right corner belongs to another seat's radar. The
		// GameplayUI canvas is never below kMinWorldCanvasW x kMinWorldCanvasH
		// (320x200, compute_gameplay_ui_canvas_dims), so the inset is always
		// at least 96x60.
		// GameplayUI coordinates; the World canvas and the seat layout
		// never see it, so layout_pane_count() stays == numviews.
		const int w = ui_w * 3 / 10;
		const int h = ui_h * 3 / 10;
		camera_pane_rects_.push_back(
		    CameraPaneRect{(ui_w - w) / 2, (ui_h - h) / 2, w, h});
		break;
	}
	}
	// The camera viewscreen rests on the first logical rect; the inset draw
	// temporarily gives it native source geometry and restores this home.
	const CameraPaneRect& home = camera_pane_rects_.front();
	camera_view_->resize(
	    static_cast<short>(home.x), static_cast<short>(home.y),
	    static_cast<short>(home.w), static_cast<short>(home.h));
}

// The near-minimap block for one seat (docs/camera-views-design.md §6): the
// seat's UI pane through compute_view_layout — the rectangle the radar
// anchors to, the same projection ScopedGameplayUiViewLayout applies before
// it draws — then the radar block on it through the shared placement rule.
// The camera shares the radar's right edge and sits one radar margin above
// it. Shared by the one-seat and the two-seat arms of relayout_camera_view.
CameraPaneRect screen::camera_minimap_block_for_seat(int seat, int ui_w,
                                                     int ui_h) const
{
	const viewscreen* const seat_view =
	    (seat >= 0 && seat < MAX_VIEWS) ? viewob[seat].get() : nullptr;
	const int mode = (seat_view != nullptr)
	    ? static_cast<int>(seat_view->prefs[PREF_VIEW])
	    : og::view_layout::kModeFull;
	// The seat's UI pane — the rectangle the radar anchors to, the same
	// projection ScopedGameplayUiViewLayout applies before it draws.
	const og::view_layout::ViewLayout pane =
	    og::view_layout::compute_view_layout(
	        layout_pane_count(), seat, mode, ui_w, ui_h);
	// The seat's radar shows the level its character stands in (a level of
	// the session's mission, read only here); the camera sits on that block.
	GameWorld& world = const_cast<GameWorld&>(level_runtime_data_.world());
	const GameWorld& seat_level =
	    (seat_view != nullptr) ? seat_view->shown_level(world) : world;
	const auto [radar_w, radar_h] = radar_block_extents(
	    seat_level.grid.w, seat_level.grid.h);
	const RadarBlock block = radar_block_for_pane(
	    pane.x + pane.w, pane.y + pane.h, radar_w, radar_h);
	return CameraPaneRect{block.x, block.y - block.margin - block.h,
	                      block.w, block.h};
}

// Camera-view lifecycle (docs/camera-views-design.md §5). One idempotent,
// diff-based pass, run as the FIRST statement of redraw(): that seam covers
// the main loop, render_pending_redraw (draw_panels -> redraw), the demo/
// capture path (demo.cpp calls draw_panels/redraw directly and never runs
// game_frame) and every direct redraw() call in tests — while the
// authoritative server never calls redraw() at all.
void screen::sync_camera_views()
{
	// Display-screen identity belt (design-review ruling): exact screen
	// identity, never a transport-mode predicate — a stray direct call on the
	// authority's screen must not materialize a camera there.
	if (og::runtime::current_session != nullptr &&
	    this != og::runtime::current_session->myscreen_)
		return;

	const bool declared = (world_.type & GameWorld::TYPE_SCRIPTED) &&
	    world_.mode.active && world_.mode.cameras[0].entity_id != 0;
	if (!declared)
	{
		// The destroy branch still runs when the gate fails while a pane is
		// live — a cleared slot must not strand a stale camera pane.
		if (camera_view_ != nullptr)
		{
			const bool was_docked = camera_docked_;
			// Stale-pixel rule (§6): an inset leaves its pixels on the
			// GameplayUI canvas, which persists across frames on the classic
			// alias path — scrub the rect before dropping the pane.
			// (Every block: two of them at 2 seats.)
			if (!was_docked)
				clear_camera_pane_rects(camera_pane_rects_);
			camera_pane_rects_.clear();
			camera_view_.reset();
			camera_entity_id_ = 0;
			camera_style_ = og::sim::kCameraStyleAuto;
			camera_docked_ = false;
			TRACE("camera", "destroy docked=%d", was_docked ? 1 : 0);
			if (was_docked)
				relayout_views(); // seats fall back to the 3-view layout
			redrawme = 1;
		}
		return;
	}

	// Consumer-side belt over the deserializer's identity clamp: a crafted
	// style byte can never select an invalid geometry path.
	const std::uint8_t style =
	    world_.mode.cameras[0].style <= og::sim::kCameraStyleMax
	        ? world_.mode.cameras[0].style
	        : og::sim::kCameraStyleAuto;
	if (camera_view_ == nullptr)
	{
		// Materialize: construct only on change, never per frame.
		camera_view_ = viewscreen::make_camera(this);
		camera_style_ = style;
		const bool docked =
		    (style == og::sim::kCameraStyleAuto) && (numviews == 3);
		TRACE("camera", "materialize docked=%d style=%d",
		      docked ? 1 : 0, static_cast<int>(style));
		if (docked)
			relayout_views(); // seats re-arm into quadrants; tail sizes the camera
		else
		{
			camera_docked_ = false;
			relayout_camera_view();
		}
		redrawme = 1;
	}
	else if (camera_style_ != style)
	{
		// Restyle: re-resolve docked-vs-inset. A dock flip re-lays the
		// seats; a same-mode restyle only re-derives the camera rect.
		camera_style_ = style;
		const bool docked_now =
		    (style == og::sim::kCameraStyleAuto) && (numviews == 3);
		TRACE("camera", "restyle docked=%d style=%d",
		      docked_now ? 1 : 0, static_cast<int>(style));
		if (docked_now != camera_docked_)
			relayout_views();
		else
			relayout_camera_view();
		redrawme = 1;
	}
	camera_entity_id_ = world_.mode.cameras[0].entity_id;

	// Retarget every frame — the demo-Boss re-aim shape with the standard
	// triple guard. Target loss keeps the pane AND keeps drawing with
	// control = nullptr: viewscreen::redraw falls back to the LevelVisuals
	// free camera (a wide static shot, never a stale/black quadrant).
	// The target may stand in any level of the mission: the pane then shows
	// that level, its place in its stack taken by update_floor_glide like
	// any pane's.
	walker* target = og::mission::find_by_id(
	    world_, static_cast<std::uint32_t>(camera_entity_id_));
	if (target != nullptr &&
	    (target->dead() || target->dormant() || target->hidden()))
		target = nullptr;
	camera_view_->control = target;
}

// Docked camera pane (docs/camera-views-design.md §6): the camera's world
// pixels through the normal viewscreen redraw (radar/HUD silenced by
// global_player_index_ = -1; the chrome scope skipped by the camera_view_
// flag; the text feed empty because do_notify cannot reach it), then a
// minimal bevel drawn by this hook itself on the GameplayUI canvas —
// draw_panel_chrome is untouched, so the numviews-keyed border rule never
// re-keys (constraint 7). No-op unless a docked camera is live; the inset
// draw is draw_camera_view_ui at the game_loop seams (WP4).
void screen::draw_camera_view_world()
{
	if (camera_view_ == nullptr || !camera_docked_)
		return;
	camera_view_->redraw();
	ScopedGameplayUiCanvas gameplay_ui(*this);
	const og::view_layout::ViewLayout r =
	    og::view_layout::compute_view_layout(
	        layout_pane_count(), 3, og::view_layout::kModeFull,
	        gameplay_ui_canvas_w(), gameplay_ui_canvas_h());
	// Minimal bevel, drawn INSIDE the pane so a corner quadrant never clips:
	// a light frame with the seat chrome's dark inner outline.
	draw_box(r.x, r.y, r.x + r.w - 1, r.y + r.h - 1, GREY, 0, 1);
	draw_box(r.x + 1, r.y + 1, r.x + r.w - 2, r.y + r.h - 2, 0, 0, 1);
}

// Inset camera draw (docs/camera-views-design.md §6): renders one expanded
// world raster into the backend's resolution-independent native-world plane,
// then queues that raster for every logical GameplayUI destination. No live
// world pixel ever enters the fixed UI surface. The single final composite is
// also the single scale operation, so tiles, sprites, and effects cannot use
// disagreeing projection rules.
void screen::draw_camera_view_ui()
{
	if (camera_view_ == nullptr || camera_docked_ || camera_pane_rects_.empty())
		return;
	ScopedGameplayUiCanvas gameplay_ui(*this);
	// Overlay-allocation fallback (review finding R2): when the fixed
	// GameplayUI overlay is not active for the frame, this scope aliases the
	// differently-sized split World surface, and the inset's fixed
	// classic-density coords would land inside seat world pixels. Detect it
	// exactly the way GameplayUiProjector does — live canvas dims vs the
	// fixed UI dims — and skip the inset for the frame (the pane is simply
	// absent in the degraded mode, like every other adapting HUD path).
	if (canvas_w() != gameplay_ui_canvas_w() ||
	    canvas_h() != gameplay_ui_canvas_h())
		return;
	const CameraPaneRect& home = camera_pane_rects_.front();
	std::vector<NativeWorldViewDestination> destinations;
	destinations.reserve(camera_pane_rects_.size());
	for (const CameraPaneRect& r : camera_pane_rects_)
		destinations.push_back(NativeWorldViewDestination{
		    CanvasTarget::GameplayUI, r.x, r.y, r.w, r.h});
	const NativeWorldViewSource source =
		begin_native_world_view(destinations);
	if (!source)
		return;

	// Source placement is draw-scoped geometry, not a relayout; leave
	// redrawme as the frame found it and restore the pinned logical pane after
	// the off-screen draw.
	const short saved_redrawme = redrawme;
	camera_view_->resize(0, 0, static_cast<short>(source.w),
	                     static_cast<short>(source.h));
	const bool rendered =
		camera_view_->redraw(&level_runtime_data_, /*draw_radar=*/false);
	camera_view_->resize(
	    static_cast<short>(home.x), static_cast<short>(home.y),
	    static_cast<short>(home.w), static_cast<short>(home.h));
	redrawme = saved_redrawme;
	if (!rendered)
	{
		cancel_native_world_view();
		return;
	}

	if (!end_native_world_view())
		return;
	// 1px border framing the world content (corners inclusive).
	// (One per block.)
	for (const CameraPaneRect& r : camera_pane_rects_)
		draw_box(r.x - 1, r.y - 1, r.x + r.w, r.y + r.h, GREY, 0, 1);
}

// Stale-pixel rule (docs/camera-views-design.md §6, open question resolved at
// WP4 time): the GameplayUI canvas is cleared every frame ONLY when the
// independent overlay is active (begin_gameplay_frame); on the exact classic
// path (and the allocation fallback) GameplayUI aliases the persistent World
// surface, which is never cleared per frame. So every structural camera
// transition that abandons an inset rect (destroy, inset->docked flip,
// geometry change) must scrub the old rect — plus its 1px border ring — and
// force a repaint underneath via redrawme.
void screen::clear_camera_inset_rect(int x, int y, int w, int h)
{
	if (w <= 0 || h <= 0)
		return;
	ScopedGameplayUiCanvas gameplay_ui(*this);
	// Overlay-allocation fallback (review finding R2): with GameplayUI
	// aliasing the split World surface no inset was drawn at these coords
	// (draw_camera_view_ui skips), so scrubbing here would black a box of
	// seat world pixels instead. Skip the scrub in the degraded mode.
	if (canvas_w() != gameplay_ui_canvas_w() ||
	    canvas_h() != gameplay_ui_canvas_h())
		return;
	clearbuffer(x - 1, y - 1, w + 2, h + 2);
	redrawme = 1;
}

void screen::clear_camera_pane_rects(const std::vector<CameraPaneRect>& rects)
{
	for (const CameraPaneRect& r : rects)
		clear_camera_inset_rect(r.x, r.y, r.w, r.h);
}

void screen::cleanup(short howmany)
{
	Sint32 i;

    numviews = howmany; // # of viewscreens
    for (i=0; i < MAX_VIEWS; i++)
    {
        viewob[i].reset();
    }
    // Camera view (docs/camera-views-design.md §5): destroyed by named intent
    // with the seats; the next redraw() re-materializes it from the
    // still-replicated ModeState declaration.
    camera_view_.reset();
    camera_pane_rects_.clear();
    camera_docked_ = false;
    // §7.1: destroyed views leave no windows to present; a later World
    // present must not replay their canvas-space slices.
    video_impl_->set_world_present_slices({});
}

void screen::ready_for_battle(short howmany)
{
	// Set up the viewscreen poshorters
	numviews = howmany; // # of viewscreens

	// Clean stuff up
	cleanup(howmany);
    
	initialize_views();
	world_.reset_level_progress();

	world_.end = 0;
	
	world_.retry = false;

	redrawme = 1;

	timerstart = static_cast<Uint32>(query_timer_control());
	framecount = 0;
	world_.enemy_freeze = 0;

	world_.control_hp = 0;

	palmode = 0;

	redrawme = 1;

}

void screen::reset(short howmany)
{
	// Set up the viewscreen poshorters
	numviews = howmany; // # of viewscreens

	// Clean stuff up
	cleanup(howmany);

    // PvP reset: same canvas-derived FULL rects as initialize_views (also
    // immediately overridden by the constructor's resize(prefs[PREF_VIEW])),
    // but preserving the historical construction ORDER — viewob[1] before
    // viewob[0] — since per-player pref loading happens at construction.
	if (numviews >= 1 && numviews <= MAX_VIEWS)
	{
		static constexpr std::array<short, 4> kPvpConstructionOrder = {1, 0, 2, 3};
		for (Sint32 n = 0; n < numviews; n++)
		{
			// Hardening (docs/camera-views-design.md §4): the guard above
			// admits numviews up to MAX_VIEWS (5) but the order table is
			// 4-wide — bound the index explicitly; any extra view
			// constructs in natural order.
			const short i = (numviews == 1) ? static_cast<short>(0)
			                                : (n < 4 ? kPvpConstructionOrder[static_cast<size_t>(n)]
			                                         : static_cast<short>(n));
			const og::view_layout::ViewLayout r =
			    og::view_layout::compute_view_layout(
			        numviews, static_cast<int>(i), og::view_layout::kModeFull,
			        world_canvas_w(), world_canvas_h());
			viewob[i] = std::make_unique<viewscreen>(
			    static_cast<short>(r.x), static_cast<short>(r.y),
			    static_cast<short>(r.w), static_cast<short>(r.h), i);
		}
	}
	else
	{
		numviews = 0; // no views created for an unsupported count; keep per-frame loops in-bounds
	}
	relayout_views(); // §7.1: compose per-view zoom + partition (see initialize_views)

	world_.end = 0;

	redrawme = 1;

	save_data.reset();
	level_runtime_data_.clear();
	sync_world_from_save_data();

	timerstart = static_cast<Uint32>(query_timer_control());
	framecount = 0;
	world_.enemy_freeze = 0;

	world_.control_hp = 0;

	palmode = 0;

	world_.end = 0;

	redrawme = 1;

}

void screen::sync_world_from_save_data()
{
    world_.my_team = save_data.my_team;
    world_.allied_mode = save_data.allied_mode;
    // The retired TEAMS knob (A3): inert on the way into the sim, in BOTH
    // sync_world_from_save_data twins, so a hand-edited save cannot field a
    // different team set than its mirrors. og.match_setting("team_count")
    // therefore always answers 0 = "every team the map authors".
    world_.ctf_requested_team_count = 0;
    world_.ctf_requested_capture_limit = save_data.ctf_capture_limit;
    world_.ctf_requested_respawn_ticks = save_data.ctf_respawn_ticks;
    // The retired TROOPS knob (B5): inert on the way into the sim, in BOTH
    // twins, so a hand-edited save cannot strip a cast its mirrors keep.
    // og.match_setting("strip_troops") therefore always answers 0.
    world_.ctf_requested_strip_scenario_troops = 0;
    // World-entry twin of the lobby sanitizer / provider clamp (#241): a
    // hand-edited save is the one route that reaches the sim unchecked, and
    // the mirror that snapshot-applies this world clamps the same field
    // (world_snapshot.cpp apply_mode_state) — so without this the server and
    // its mirrors hold different values and every snapshot hash check
    // mismatches. 0 stays 0 (the map's own value). Applied in BOTH
    // sync_world_from_save_data twins (see headless_server_runtime.cpp).
    world_.ctf_requested_time_limit =
        save_data.time_limit != 0
            ? std::clamp<std::int16_t>(
                  static_cast<std::int16_t>(save_data.time_limit), 720, 21600)
            : static_cast<std::int16_t>(0);
    // World-entry twin of the same shared clamp for the eight band knobs
    // (B1-B4): a hand-edited save is the one route that reaches the sim
    // unchecked, and the mirror that snapshot-applies this world clamps the
    // same fields (world_snapshot.cpp apply_mode_state) — so without this the
    // server and its mirrors hold different values and every snapshot hash
    // check mismatches. 0 stays 0 (FAIR, and MAP UNITS ON).
    for (std::size_t team = 0; team < world_.ctf_requested_fill.size();
         ++team)
    {
        world_.ctf_requested_fill[team] = static_cast<short>(
            og::sim::clamp_fill(save_data.fill[team]));
        world_.ctf_requested_map_units[team] = static_cast<short>(
            og::sim::clamp_map_units(save_data.map_units[team]));
    }
    // Modes may clamp world knobs (Classic: identity). Applied in BOTH
    // sync_world_from_save_data twins (see headless_server_runtime.cpp).
    world_.respawn_mode =
        og::mode::current_progression().clamp_respawn_mode(save_data.respawn_mode);
    world_.generator_rate = save_data.generator_rate;
    world_.keep_fallen_heroes = save_data.keep_fallen_heroes;
    // New Specials, clamped sim-side (a crafted save reaches it unchecked).
    world_.new_specials = save_data.new_specials != 0 ? 1 : 0;
    // Gameplay Fixes, clamped the same way.
    world_.gameplay_fixes = save_data.gameplay_fixes != 0 ? 1 : 0;
    world_.current_scenario = save_data.scen_num;
    for (int i = 0; i < 4; ++i)
        world_.m_score[i] = save_data.m_score[i];

    auto e = save_data.completed_levels.find(save_data.current_campaign);
    if (e != save_data.completed_levels.end())
        world_.completed_levels = e->second;
    else
        world_.completed_levels.clear();

    // Campaign scripting (issue #206): replace, never merge — copy the
    // current campaign's decision book filtered to the registered var
    // names, so stale values cannot leak across levels or campaigns.
    // Applied in BOTH sync_world_from_save_data twins (see
    // headless_server_runtime.cpp).
    world_.campaign_vars.clear();
    const auto state_it =
        save_data.campaign_state.find(save_data.current_campaign);
    if (state_it != save_data.campaign_state.end())
    {
        const std::vector<std::string> registered =
            og::script::hooks::campaign_registered_vars();
        for (const auto& entry : state_it->second)
        {
            if (std::find(registered.begin(), registered.end(),
                          entry.first) != registered.end())
                world_.campaign_vars.push_back(entry);
        }
    }

    world_.withdraw_requested = false;
    world_.withdraw_level = -1;
    // Every other level of a mission holds the session's settings too.
    og::mission::share_settings(world_);
}

void screen::sync_save_data_from_world()
{
    save_data.my_team = world_.my_team;
    save_data.allied_mode = world_.allied_mode;
    save_data.scen_num = world_.current_scenario;
    for (int i = 0; i < 4; ++i)
        save_data.m_score[i] = world_.m_score[i];

    save_data.completed_levels[save_data.current_campaign] = world_.completed_levels;
}

bool screen::load_level()
{
    return level_runtime_data_.load();
}

bool screen::save_level()
{
    return level_runtime_data_.save();
}

LevelRuntimeData::IoError screen::load_level_with_error()
{
    return level_runtime_data_.load_with_error();
}

LevelRuntimeData::IoError screen::save_level_with_error()
{
    return level_runtime_data_.save_with_error();
}

void screen::clear()
{
	//buffers: PORT:  for (i=0;i<64000;i++)
	//buffers: PORT:  {
	//buffers: PORT:         videobuffer[i] = 0;
	//buffers: PORT:  }
	clearbuffer();
}

// REDRAW -- This function moves through the data on the grid (map)
//           finding which grid squares are on screen.  For each on
//           screen, it pashorts the appropriate graphics pixie onto
//           the screen by calling the function DRAW in PIXIE.
bool screen::redraw()
{
	short i;
	// Camera view (docs/camera-views-design.md §5): materialize / retarget /
	// destroy from the replicated declaration before anything draws — the one
	// sync seam (the game loop, render_pending_redraw, the demo/capture path
	// and direct test calls all pass through here; the authoritative server
	// never calls redraw()).
	sync_camera_views();
	// A gameplay redraw is always world content. Make that routing explicit so
	// no caller can inherit a menu/UI target and rasterize scenery into it.
	set_active_canvas(CanvasTarget::World);
	// Reserve the stable classic-density gameplay-chrome layer before any view
	// draws. At exact classic dimensions with nearest rendering, and on an
	// allocation fallback, the HUD scopes safely alias World.
	begin_gameplay_frame();
	draw_panel_chrome(numviews);
	// Advance all render-only effect state (weather drift, ripple/trail/dust
	// phases, per-entity position history): exactly once per frame.
	effects_advance_frame();
	announce_way_clear_if_needed();
	// Floating damage numbers drop the render state of owners gone from the
	// mission once a frame, before any pane draws (nothing dies during a
	// draw); each drawn character then trims only its own.
	damage_number_render_context().prune_dead_owners(world_);
	for (i=0; i < numviews; i++)
		viewob[i]->redraw();
	// Docked camera pane: world pixels + its own bevel (no-op unless docked).
	draw_camera_view_world();

	return 1;
}

// B4: one-shot on-screen notice when the exit conditions become satisfied.
// The sim recomputes world.level_done every tick: 0 while live hostile
// livings (including dormant delayed spawns) remain, 1 once they are gone
// AND a live exit is present (the ==1 assignment is only reachable from the
// exit scan, so "with a live exit" is implied). Pure render-side read —
// networked-safe because level_done is part of the world snapshot mirrors
// receive; nothing is written back to the sim.
void screen::announce_way_clear_if_needed()
{
	// New level (id change) or level (re)start (tick counter rewound by
	// glad_init): re-arm the latch.
	if (world_.id != way_clear_level_id_ || world_.tick_count_ == 0)
	{
		way_clear_level_id_ = world_.id;
		way_clear_last_level_done_ = -1;
		way_clear_announced_ = false;
	}

	const short done = world_.level_done;
	if (!way_clear_announced_ && way_clear_last_level_done_ == 0 && done == 1)
	{
		way_clear_announced_ = true;
		do_notify("The way is clear -- you may exit", nullptr);
		TRACE("hud", "way_clear level=%d tick=%u",
		      world_.id, static_cast<unsigned>(world_.tick_count_));
	}
	way_clear_last_level_done_ = done;
}


// REFRESH -- refreshes the viewscreens
void screen::refresh()
{
	if (numviews <= 0)
		return;

	// Every view and the shared HUD have already drawn into the world canvas.
	// Present it once as a complete frame. Besides avoiding one full texture
	// upload/present per split-screen view, this gives SAI/Eagle a complete
	// source rectangle so pixels outside the individual viewports are never
	// left stale in the doubled scratch surface.
	buffer_to_screen(0, 0, canvas_w(), canvas_h());
}


// **************************
// Useful stuff again
// **************************

short screen::input(const void* native_event)
{
	// static text mytext;
	short i;
	if (native_event == nullptr)
		return 1;

	for (i=0; i < numviews; i++)
		viewob[i]->input(native_event);

	return 1;
}

short screen::continuous_input()
{
	// static text mytext;
	short i;

	for (i=0; i < numviews; i++)
		viewob[i]->continuous_input();

	return 1;
}

void screen::process_input(const InputState& input_state)
{
    ScopedGameplayTickActivation gameplay_input_active(og::runtime::current_session);
	for (short i = 0; i < numviews; i++)
		viewob[i]->process_input(input_state);
}

bool screen::dispatch_sim_event_batch(const og::sim::SimEventBatch& batch)
{
    const auto [cosmetic_batch, game_flow_batch] =
        split_screen_event_batches(batch);
    dispatch_cosmetic_events(cosmetic_batch);
    return dispatch_game_flow_events(game_flow_batch);
}

screen::TickWorldBatches screen::tick_world()
{
    if (current_game == nullptr || current_game->sim_events == nullptr)
        return {};

    ScopedGameplayTickActivation gameplay_tick_active(og::runtime::current_session);
    world_.tick();

    return split_screen_event_batches(
        og::sim::drain_sim_events(*current_game->sim_events));
}

void screen::dispatch_cosmetic_events(const og::sim::SimEventBatch& batch)
{
    dispatch_cosmetic_screen_events(*this, batch.events);
}

bool screen::dispatch_game_flow_events(
    const og::sim::GameFlowEventBatch& batch)
{
    return dispatch_game_flow_screen_events(*this, batch.events);
}

Uint32 get_time_bonus(int playernum);

short screen::endgame(short ending)
{
	return endgame(ending, -1);
}

short screen::endgame(short ending, short nextlevel)
{
	if (world_.end)
	{
		return 1;
	}

	sync_save_data_from_world();
	
	
	std::map<int, guy*> before;
	std::map<int, walker*> after;
	
	// Get guys from before battle
	for(int i = 0; i < save_data.team_size; i++)
    {
        if(save_data.team_list[static_cast<std::size_t>(i)] != nullptr)
            before.insert(std::make_pair(save_data.team_list[static_cast<std::size_t>(i)]->id, save_data.team_list[static_cast<std::size_t>(i)].get()));
    }
	
    // Get guys from the battle
    // (in a mission, the heroes of every level)
    for(walker* ob : og::mission::heroes(world_))
	{
		if (ob && ob->myguy)
			after.insert(std::make_pair(ob->myguy->id, ob));
	}
	
	const bool networked = og::runtime::current_session != nullptr &&
		og::runtime::current_session->networked_session_;
	const bool isolated_company =
		og::runtime::current_session != nullptr &&
		og::runtime::current_session->isolated_company_session_;

	// Non-win exits route the mode's run-end policy (Classic: no-op) BEFORE
	// the results screen, so mode popups/summaries read post-reset save
	// state (they derive the death floor from world.id, never the cursor).
	if (ending != 0)
	{
		og::mode::LevelOutcome run_outcome;
		run_outcome.ending = ending;
		run_outcome.next_level = nextlevel;
		run_outcome.networked = networked;
		run_outcome.withdrawn = (ending == 1 && nextlevel != -1);
		og::mode::current_progression().on_run_ended(
			save_data, world_, run_outcome);
	}

	// The results screen is part of the mission's end, so it is drawn in the
	// level's own colours (#365): a level won while time is frozen reaches
	// here with the frozen palette, because the level-end batch re-sends it.
	// The same forced write is restore_mission_palette() in
	// src/platform/sdl/game_loop.cpp, which runs after this frame returns.
	show_palette_id(0, /*force=*/true);
	TRACE("endgame", "results screen palette %d",
		static_cast<int>(world_.current_palette_id));

	// Let's show the results!
    world_.retry = results_screen(ending, nextlevel, before, after);
    
    if (world_.retry)
    {
        // Retry without updating the roster and saving the game
        world_.end = 1;
        sync_world_from_save_data();
        return 1;
    }
    
	if (ending == 1) // 1 = lose, for some reason
	{
		if (nextlevel == -1) // generic defeat
		{
			world_.end = 1;
		}
		else // we're withdrawing to another level
		{
			world_.end = 1;
		}
	}
	else if (ending == SCEN_TYPE_SAVE_ALL) // failed to save a guy
	{
		world_.end = 1;
	}
	else if (ending == 0) // we won
	{
		// The shared win fold (og::progression::apply_win_fold) tallies the
		// money, marks completion, and advances the cursor for all four
		// finalize sites. The time bonus is caller-computed from the LIVE
		// m_score BEFORE the fold zeroes it, and the CTF rematch shape is
		// evaluated before the cursor moves.
		og::progression::WinFoldContext fold_ctx;
		for (int i=0; i < 4; i++)
			fold_ctx.time_bonus[static_cast<std::size_t>(i)] = get_time_bonus(i);
		fold_ctx.rematch_shape =
			og::progression::mode_rematch_shape(world_, save_data, nextlevel);
		fold_ctx.finished_level = save_data.scen_num; // pre-advance cursor
		fold_ctx.outcome.ending = 0;
		fold_ctx.outcome.next_level = nextlevel;
		fold_ctx.outcome.networked = networked;

		// §4.6 money split: on a networked win latch the capture — the pre-fold
		// deploy roster (dead heroes still ride the oblist here) plus the fold's
		// applied per-team deltas — onto this screen so the client's
		// out-of-dispatch persist can size this machine's deploy-ratio share.
		og::progression::NetWinFoldCapture net_win_capture;
		if (networked)
			net_win_capture.deployed =
				og::progression::collect_deployed_contributors(world_);

		og::progression::apply_win_fold(save_data, world_, fold_ctx);

		if (networked)
		{
			net_win_capture.cash_delta = fold_ctx.applied_cash_delta;
			net_win_capture.score_delta = fold_ctx.applied_score_delta;
			pending_net_win_capture_ = std::move(net_win_capture);
		}

		// In a networked session this display screen holds the COMBINED roster
		// (every player's characters). Autosaving it here would clobber this
		// player's save0 with everyone's gladiators — the networked per-player
		// save path persists only this player's own characters (owner-filtered),
		// so the display must not touch save0. A local lobby's active-team
		// subset uses that same owner-aware merge; only legacy full-roster local
		// sessions autosave here (subject to the mode's persistence policy).
		// (The fold already ran update_guys; this is the save-only tail.)
		if (!networked && !isolated_company &&
		    og::mode::current_progression().persist_after_win())
		{
			// Autosave because we won: the §3.8 choke point stamps
			// last_played, atomic-writes the active company, and
			// (LevelWin) snapshots the freshly-saved file into
			// save/backups/ exactly once (§3.7 retention-pruned byte
			// copy). The netsession scratch can never reach here: the
			// networked branch is excluded above and the active slot
			// can never be "netsession", so the server economy never
			// leaves snapshots behind.
			(void)og::data::company_autosave(
			    save_data, og::data::CompanyAutosaveKind::LevelWin);
		}

		// Every win ends this display session. Single-player and local play
		// return to the team-build menu; networked play does too (the server
		// runs in return-to-lobby mode: it persists per-player progress + the
		// advanced cursor and tells every peer to end, then the menu starts the
		// next level fresh over the live connection). The networked save0 write
		// is still skipped above so the combined roster never clobbers a peer's
		// own save.
		world_.end = 1;
	}

	sync_world_from_save_data();
	return 1;
}

walker* screen::set_walker(walker *ob, Order order, Sint32 family)
{
    if (myloader == nullptr)
        return nullptr;
    return myloader->set_walker(ob, order, family);
}

screen::ScenarioTitleError screen::get_scen_title_with_error(const char *filename, std::string& out_title)
{
    out_title = "none";
    const og::data::LevelFileIoError io_err =
        og::data::load_scenario_title_with_error(filename, out_title);
    const ScenarioTitleError err = map_level_file_error(io_err);

    if(err != ScenarioTitleError::None)
    {
        LogError("scenario_title_load_failed filename={} error={}\n",
            filename ? filename : "(null)", scenario_title_error_string(err));
    }
    return err;
}

const char* screen::get_scen_title(const char *filename, screen *master)
{
    (void)master;
    static std::array<char, 31> buffer = {};
    std::string out_title;
    const ScenarioTitleError err = get_scen_title_with_error(filename, out_title);
    if(err != ScenarioTitleError::None)
        out_title = "none";
    std::snprintf(buffer.data(), buffer.size(), "%s", out_title.c_str());
    return buffer.data();

}


// Look for the first non-dead instance of a given walker ..
walker  * screen::first_of(Order whatorder, unsigned char whatfamily,
                           int team_num)
{
	for(auto& uptr : world_.oblist)
	{
	    walker* ob = uptr.get();
		if (ob && !ob->dead())
		{
			if (ob->query_order() == whatorder &&
			        ob->family() == whatfamily)
			{
				if (team_num == -1 || team_num == ob->team_num())
					return ob;
			}
		}
	}
	return nullptr;
}

void screen::draw_panels(short howmany)
{
	(void)howmany;
	// Force a memory clear ..
	clearbuffer();
	// This redraw covers scenery and frame-only gameplay chrome.
	redraw(); // repaint the screen area ..
}

void screen::draw_panel_chrome(short howmany)
{
	(void)howmany;
	short i;
	ScopedGameplayUiCanvas gameplay_ui(*this);
	for (i=0; i < numviews; i++)
	{
		ScopedGameplayUiViewLayout gameplay_ui_layout(*viewob[i], *this);
		if ( (viewob[i]->prefs[PREF_VIEW] == PREF_VIEW_FULL) ||
		        numviews == 4 )
			; // do nothing
		else
		{
			TRACE("hud", "panel_border view=%d", i);
			draw_button(viewob[i]->xloc-4, viewob[i]->yloc-3,
			            viewob[i]->endx+3, viewob[i]->endy+3, 3, 1);
			draw_box(viewob[i]->xloc-1, viewob[i]->yloc-1,
			             viewob[i]->endx, viewob[i]->endy, 0, 0,1);
		}
	}
}

// Uses pixel coordinates
char screen::damage_tile(short xloc, short yloc) // damage the specified tile
{
	return world_.damage_tile(xloc, yloc);
}

void screen::do_notify(std::string_view message, walker  *who)
{
	short i,sent=0;
	for(i=0;i<numviews;i++)
	{
		if (who && viewob[i]->control == who)
		{
			viewob[i]->set_display_text(message,STANDARD_TEXT_TIME);
			sent = 1;
		}

	}
	if (!sent)
		for (i=0; i < numviews; i++)
			viewob[i]->set_display_text(message,STANDARD_TEXT_TIME);

}

void screen::clear_all_view_text()
{
	const short safe_numviews =
	    std::min<short>(numviews, static_cast<short>(std::size(viewob)));
	for (short i = 0; i < safe_numviews; i++)
		if (viewob[i] != nullptr)
			viewob[i]->clear_text();
}

void screen::report_mem()
{
	meminfo Memory;
	Memory.FreeLinAddrSpace = 0;
	// Zardus: PORT: this is aparently an incomplete type:  union REGS regs;
	// Same here:  struct SREGS sregs;
	// Zardus: PORT: Undeclared because of problems above:  regs.x.eax = 0x00000500;
	// Same here:  memset( &sregs, 0, sizeof(sregs) );

	// See two lines up:  sregs.es = FP_SEG( &Memory );
	// See three lines up:  regs.x.edi = FP_OFF( &Memory );

	// See two lines up: (plus sounds like a dos thing):  int386x( DPMI_INT, &regs, &regs, &sregs );

	// Them:
	//sprintf(memreport, "Largest Block: %lu bytes",
	//  Memory.LargestBlockAvail);
	//viewob[0]->set_display_text(memreport, STANDARD_TEXT_TIME);
	std::string memreport = std::format("Free Linear address: {} pages",
	        Memory.FreeLinAddrSpace);
	//  Log(memreport);
	//  Log("\n");
	viewob[0]->set_display_text(memreport.c_str(), 25);
	/*
	       Log( "Largest available block (in bytes): %lu\n",
	               MemInfo.LargestBlockAvail );
	       Log( "Maximum unlocked page allocation: %lu\n",
	               MemInfo.MaxUnlockedPage );
	       Log( "Pages that can be allocated and locked: "
	               "%lu\n", MemInfo.LargestLockablePage );
	       Log( "Total linear address space including "
	               "allocated pages: %lu\n",
	               MemInfo.LinAddrSpace );
	       Log( "Number of free pages available: %lu\n",
	                MemInfo.NumFreePagesAvail );

	       Log( "Number of physical pages not in use: %lu\n",
	                MemInfo.NumPhysicalPagesFree );
	       Log( "Total physical pages managed by host: %lu\n",
	                MemInfo.TotalPhysicalPages );
	       Log( "Free linear address space (pages): %lu\n",
	                MemInfo.FreeLinAddrSpace );
	       Log( "Size of paging/file partition (pages): %lu\n",
	                MemInfo.SizeOfPageFile );
	 */
}
