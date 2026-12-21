/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Walker rendering functions, extracted from entity code into the render layer.
// These were originally walker::draw(), walker::draw_tile(), etc.

#include <openglad/interface/render/walker_draw.h>
#include <openglad/core/runtime_trace.h>
#include <openglad/core/test_trace.h>
#include <openglad/interface/base.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/pathfinding_grid.h>
#include <openglad/interface/render/effects.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/screen.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/gparser.h>
#include <openglad/gameplay/smooth.h>
#include <algorithm>
#include <cstdint>
#include <span>
#include <cmath>

// ---- Helpers ----

namespace
{

bool damage_number_snapshot_matches(const DamageNumberRenderSnapshot& lhs,
                                    const DamageNumberRenderSnapshot& rhs)
{
    return lhs.x == rhs.x &&
           lhs.y == rhs.y &&
           lhs.t == rhs.t &&
           lhs.value == rhs.value &&
           lhs.created_tick == rhs.created_tick &&
           lhs.color == rhs.color;
}

DamageNumberRenderSnapshot damage_number_snapshot(
    const walker::DamageNumber& number)
{
    return {
        .x = number.x,
        .y = number.y,
        .t = number.t,
        .value = number.value,
        .created_tick = number.created_tick,
        .color = number.color,
    };
}

void snapshot_damage_number_state(DamageNumberRenderContext::Entry& state,
                                  const walker::DamageNumber& number)
{
    state.snapshot = damage_number_snapshot(number);
}

std::uint32_t damage_number_advance_steps(
    const DamageNumberRenderContext::Entry* state,
    const walker::DamageNumber& number,
    std::uint32_t current_tick)
{
    if (state == nullptr)
        return 1u;

    const std::uint32_t last_advance_tick = state->last_advance_tick;
    if (last_advance_tick == std::numeric_limits<std::uint32_t>::max())
    {
        if (number.created_tick > current_tick)
            return 1u;

        return current_tick - number.created_tick + 1u;
    }

    if (last_advance_tick > current_tick)
    {
        return 1u;
    }

    return current_tick - last_advance_tick;
}

} // namespace

DamageNumberRenderContext::Entry&
DamageNumberRenderContext::prepare_state(
    std::uint32_t owner_entity_id,
    std::size_t index,
    const DamageNumberRenderSnapshot& snapshot)
{
    auto& owner_state = state_by_owner_[owner_entity_id];
    if (owner_state.size() <= index)
        owner_state.resize(index + 1u);

    Entry& state = owner_state[index];
    if (!damage_number_snapshot_matches(state.snapshot, snapshot))
    {
        state.snapshot = snapshot;
        state.last_advance_tick = std::numeric_limits<std::uint32_t>::max();
    }
    return state;
}

void DamageNumberRenderContext::trim_owner(std::uint32_t owner_entity_id,
                                           std::size_t live_count)
{
    if (owner_entity_id == 0u)
        return;

    if (live_count == 0u)
    {
        state_by_owner_.erase(owner_entity_id);
        return;
    }

    const auto owner_it = state_by_owner_.find(owner_entity_id);
    if (owner_it == state_by_owner_.end())
        return;

    // live_count >= 1 here and a stored entry is never empty (prepare_state
    // grows it to index + 1; erase_index/prune drop whole owners), so the
    // trimmed entry stays non-empty.
    auto& owner_state = owner_it->second;
    if (owner_state.size() > live_count)
        owner_state.resize(live_count);
}

// The sole caller (draw_walker) erases only while it holds the render_state
// prepare_state just returned for this owner (owner id != 0), so the owner's
// entry exists.
void DamageNumberRenderContext::erase_index(std::uint32_t owner_entity_id,
                                            std::size_t index)
{
    const auto owner_it = state_by_owner_.find(owner_entity_id);
    auto& owner_state = owner_it->second;
    if (index < owner_state.size())
        owner_state.erase(owner_state.begin() + static_cast<std::ptrdiff_t>(index));

    if (owner_state.empty())
        state_by_owner_.erase(owner_it);
}

void DamageNumberRenderContext::prune_dead_owners(GameWorld& world)
{
    TRACE("damage_number_prune", "owners=%zu", state_by_owner_.size());
    for (auto owner_it = state_by_owner_.begin();
         owner_it != state_by_owner_.end();)
    {
        if (og::mission::find_by_id(world, owner_it->first) == nullptr)
            owner_it = state_by_owner_.erase(owner_it);
        else
            ++owner_it;
    }
}

#ifdef TESTING
#include "../../../tests/coverage_internal/damage_number_context_observers.inc"
#endif

static bool float_eq(float a, float b)
{
    // Avoid exact comparison problems caused by limited float precision.
    return (a == b || (a - 0.000001f < b && a + 0.000001f > b));
}

#ifdef TESTING
#include "../../../tests/coverage_internal/damage_number_screen_observers.inc"
#endif

static screen* active_game_screen()
{
    return og::runtime::current_session != nullptr
        ? og::runtime::current_session->myscreen_
        : nullptr;
}

// The level a drawn walker stands in: its terrain hides a forest walker. In a
// mission of several levels that is the level whose lists hold it; else the
// session's world (a lone world, the editor's).
static GameWorld& drawn_walker_level(const walker& w)
{
    return og::mission::level_holding(og::runtime::current_session->myscreen_->world(), &w);
}

static const og::sim::GameClient* display_game_client()
{
    screen* const game_screen = active_game_screen();
    return game_screen != nullptr
        ? game_screen->render_interpolation_client()
        : nullptr;
}

static float display_interpolation_speed_factor()
{
    screen* const game_screen = active_game_screen();
    return game_screen != nullptr
        ? game_screen->render_interpolation_speed_factor()
        : 1.0f;
}

bool is_primary_control_walker(const walker& candidate)
{
    screen* const game_screen = active_game_screen();
    if (og::runtime::current_session == nullptr ||
        !og::runtime::current_session->gameplay_active_ ||
        game_screen == nullptr || game_screen->viewob[0] == nullptr)
    {
        return false;
    }

    return game_screen->viewob[0]->control == &candidate;
}

static WalkerRenderPosition current_position(const walker& w)
{
    return {
        .worldx = w.worldx(),
        .worldy = w.worldy(),
        // Keep render-time anchors on the authoritative float position even
        // when no interpolation client is active. Mixing float world coords
        // for the sprite with snapped integer anchors for camera/UI makes slow
        // movement look like it buzzes against attached render elements.
        .xpos = w.worldx(),
        .ypos = w.worldy(),
    };
}

float query_render_interpolation_alpha()
{
    const og::sim::GameClient* const client = display_game_client();
    const float alpha = client != nullptr
        ? client->render_interpolation_alpha(
            display_interpolation_speed_factor())
        : 1.0f;
    og::runtime::RuntimeTraceRecord trace =
        og::runtime::make_runtime_trace_record(
            "render", "query_interpolation_alpha");
    trace.interpolation_alpha = alpha;
    og::runtime::emit_runtime_trace(std::move(trace));
    return alpha;
}

WalkerRenderPosition resolve_walker_render_position(const walker& w,
                                                    float alpha)
{
    const og::sim::GameClient* const client = display_game_client();
    if (client == nullptr || w.entity_id() == 0u)
    {
        const WalkerRenderPosition position = current_position(w);
        if (is_primary_control_walker(w))
        {
            og::runtime::RuntimeTraceRecord trace =
                og::runtime::make_runtime_trace_record(
                    "render", "resolve_control_render_position_local");
            trace.interpolation_alpha = alpha;
            trace.control_worldx = position.worldx;
            trace.control_worldy = position.worldy;
            trace.control_render_x = position.xpos;
            trace.control_render_y = position.ypos;
            og::runtime::emit_runtime_trace(std::move(trace));
        }
        return position;
    }

    const auto position = client->render_position(w.entity_id(), alpha);
    if (!position.has_value())
    {
        const WalkerRenderPosition local = current_position(w);
        if (is_primary_control_walker(w))
        {
            og::runtime::RuntimeTraceRecord trace =
                og::runtime::make_runtime_trace_record(
                    "render", "resolve_control_render_position_fallback");
            trace.interpolation_alpha = alpha;
            trace.control_worldx = local.worldx;
            trace.control_worldy = local.worldy;
            trace.control_render_x = local.xpos;
            trace.control_render_y = local.ypos;
            og::runtime::emit_runtime_trace(std::move(trace));
        }
        return local;
    }

    WalkerRenderPosition resolved = {
        .worldx = position->worldx,
        .worldy = position->worldy,
        .xpos = position->xpos,
        .ypos = position->ypos,
    };
    if (is_primary_control_walker(w))
    {
        og::runtime::RuntimeTraceRecord trace =
            og::runtime::make_runtime_trace_record(
                "render", "resolve_control_render_position_interpolated");
        trace.interpolation_alpha = alpha;
        trace.control_worldx = resolved.worldx;
        trace.control_worldy = resolved.worldy;
        trace.control_render_x = resolved.xpos;
        trace.control_render_y = resolved.ypos;
        og::runtime::emit_runtime_trace(std::move(trace));
    }
    return resolved;
}

static void draw_damage_number(walker::DamageNumber& dn, viewscreen* view_buf)
{
	ScopedGameplayUiCanvas gameplay_ui(
		*og::runtime::current_session->myscreen_);
	const float world_x = dn.x - static_cast<float>(view_buf->topx) +
		static_cast<float>(view_buf->xloc);
	const float world_y = dn.y - static_cast<float>(view_buf->topy) +
		static_cast<float>(view_buf->yloc);
	const auto [xscreen, yscreen] =
		view_buf->project_world_point_to_gameplay_ui(world_x, world_y);

	Uint8 alpha = 0;
	if (dn.t >= 1.0f)
		alpha = 255;
	else if (dn.t > 0.0f)
		alpha = static_cast<Uint8>(dn.t * 255.0f);
	og::runtime::current_session->myscreen_->text_normal.write_xy_center_alpha(xscreen, yscreen, dn.color, alpha, "%.0f", dn.value);
}

// ---- Public API ----

void draw_small_health_bar(walker* w, viewscreen* view_buf)
{
    // Camera panes draw NO per-walker UI overlays (docs/camera-views-design.md
    // §6, review finding R1): the GameplayUI projection below is keyed on
    // layout_pane_count() + mynum, which has no arm for the camera identity
    // (mynum -1) — a 1-seat inset would scale the bar across the full UI
    // canvas and 4 seats would stamp it into seat 3's quadrant. Same explicit
    // flag as the chrome-scope skip; never the mynum==-1 clamp coincidence.
    if(view_buf->camera_view_)
    {
        return;
    }

    if(w->query_order() != Order::Living && w->query_order() != Order::Generator)
    {
        return;
    }

    if(!cfg.is_on("effects", "mini_hp_bar"))
    {
        return;
    }

    // The bar is a FRACTION, so it needs a max-HP denominator. Generators are
    // the entity class that can arrive without one: walker::set_difficulty's
    // Order::Generator branch writes hitpoints (100 * level, difficulty-scaled)
    // and never max_hitpoints, so a family whose gloader row carries 0 base HP
    // (tower, bones, treehouse) reaches render with hp > 0 and max_hp == 0.
    // That used to divide by zero here and produce inf/NaN ratios which fell
    // out of the `ratio < 0.95f` bar test by accident — a silent "generators
    // never show damage".
    //
    // Documented choice for the max_hp == 0 arm: draw NOTHING. The remaining
    // fraction is genuinely unknowable from render-readable state
    // (last_hitpoints is only the pre-hit HP and decays with every hit), and a
    // full-bar fallback would actively lie about a generator being chewed
    // down. Once the sim hands generators a real max_hitpoints, the ordinary
    // living rules below take over unchanged and a damaged generator gets its
    // bar. Livings are unaffected: they always carry a positive max.
    const float max_points = w->stats()->max_hitpoints();
    if (!(max_points > 0.0f))
    {
        TRACE("hp_bar", "skip_no_max order=%d family=%d hp=%d",
              static_cast<int>(w->query_order()), static_cast<int>(w->family()),
              static_cast<int>(w->stats()->hitpoints()));
        return;
    }

	ScopedGameplayUiCanvas gameplay_ui(
		*og::runtime::current_session->myscreen_);

    const WalkerRenderPosition draw_pos =
        resolve_walker_render_position(*w, view_buf->interpolation_alpha);

	const float world_x = draw_pos.xpos - static_cast<float>(view_buf->topx) +
		static_cast<float>(view_buf->xloc);
	const float world_y = draw_pos.ypos - static_cast<float>(view_buf->topy) +
		static_cast<float>(view_buf->yloc);
	// Captured BEFORE the layout scope: inside it xloc/xview already hold
	// UI-pane values and both the projection and the pane-ratio scaling
	// would degenerate to the identity.
	const GameplayUiProjector proj(*view_buf);
	const auto [walkerstartx, walkerstarty] = proj.project(world_x, world_y);
	const auto [unused_x, walkerbottom] =
		proj.project(world_x, world_y + static_cast<float>(w->sizey()));
	(void)unused_x;
	ScopedGameplayUiViewLayout gameplay_ui_layout(
		*view_buf, *og::runtime::current_session->myscreen_);
	const Sint32 portstartx = view_buf->xloc;
	const Sint32 portstarty = view_buf->yloc;
	const Sint32 portendx = view_buf->endx;
	const Sint32 portendy = view_buf->endy;

    const Sint32 bar_x = walkerstartx;
	const Sint32 bar_y = walkerbottom + 1;
    // The gameplay-UI overlay stays at zoom-1.0 density while the world canvas
    // grows by 1/zoom, so a bar sized in raw sprite pixels is drawn 1/zoom times
    // too wide. Project the sprite footprint with the same pane ratio the anchor
    // projection uses: exactly identity at zoom 1.0 (the UI pane and the world
    // pane are the same rectangle), and identity again on the overlay-allocation
    // fallback and the classic-pinned editor canvas, where the layout scope is a
    // no-op. GameplayUiProjector's integer math keeps len*n/n == len bit-exact.
    const Sint32 bar_w = proj.scale_w(w->sizex(), 1);
	// draw_box corners are INCLUSIVE, so bar_y..bar_y+bar_h paints bar_h+1
	// rows: the classic fill is 2 rows tall. Scale that 2-row fill by the
	// vertical pane ratio (issue #244: the unscaled fill towered 2x over the
	// shrunken sprite at zoom 0.5), floored at one row — the overlay renders
	// at fixed zoom-1.0 density, so one UI row is the thinnest drawable bar.
	// The +1 sprite gap and the 1-px outline stay unscaled: they are already
	// at the 1-UI-pixel floor, and a gap scaled to 0 would overdraw the
	// sprite's bottom row with the outline.
	const Sint32 bar_h = proj.scale_h(2, 1) - 1;
    if(bar_x < portstartx || bar_x > portendx || bar_y < portstarty || bar_y > portendy)
        return;

    // Last hit's effect
    float last_points = w->last_hitpoints();
    float last_ratio = float(last_points)/max_points;

    // Current HP
    float points = w->stats()->hitpoints();
    // Clamped so an entity carrying more HP than its recorded max (a
    // drumstick overheal, or a generator whose difficulty-scaled HP outgrew
    // its family's base max) reads as "full" instead of overflowing the bar.
    // Byte-identical for every hp <= max case, and the hp > max case drew no
    // bar before the clamp and still draws none after it (ratio == 1.0f fails
    // the `< 0.95f` test), so no shipped frame changes.
    float ratio = std::min(1.0f, float(points)/max_points);

    unsigned char whatcolor;

    if (float_eq(points, w->stats()->max_hitpoints()))
        whatcolor = MAX_HP_COLOR;
    else if ( (points * 3) < w->stats()->max_hitpoints())
        whatcolor = LOW_HP_COLOR;
    else if ( (points * 3 / 2) < w->stats()->max_hitpoints())
        whatcolor = MID_HP_COLOR;
    else if (points < w->stats()->max_hitpoints())
        whatcolor = LIGHT_GREEN;//HIGH_HP_COLOR;
    else
        whatcolor = ORANGE_START;

    if(ratio >= 0.0f)
    {
        if(ratio < 0.95f)
        {
            const Sint32 max_w = bar_w;
            const float width_f = static_cast<float>(bar_w);

            if(w->last_hitpoints() > w->stats()->hitpoints() && last_ratio <= 1.0f)
            {
                const Sint32 last_w = static_cast<Sint32>(width_f * last_ratio);
                og::runtime::current_session->myscreen_->draw_box(bar_x, bar_y, bar_x + last_w, bar_y + bar_h, static_cast<unsigned char>(53), 1);
            }

            const Sint32 cur_w = static_cast<Sint32>(width_f * ratio);
            og::runtime::current_session->myscreen_->draw_box(bar_x, bar_y, bar_x + cur_w, bar_y + bar_h, whatcolor, 1);
            og::runtime::current_session->myscreen_->draw_box(bar_x - 1, bar_y - 1, bar_x + max_w + 1, bar_y + bar_h + 1, BLACK, 0);
            TRACE("hp_bar", "draw order=%d family=%d x=%d y=%d w=%d of=%d",
                  static_cast<int>(w->query_order()),
                  static_cast<int>(w->family()), static_cast<int>(bar_x),
                  static_cast<int>(bar_y), static_cast<int>(cur_w),
                  static_cast<int>(max_w));
        }
    }
}

inline constexpr int ATTACK_LUNGE_SIZE = 5;
inline constexpr int HIT_RECOIL_SIZE = 3;

// In genuine networked play, same-team peers' characters get a team-color
// outline so you can tell which are human-controlled. Local split-screen does
// NOT (each co-player has their own pane) — and since `outline` is a render-only
// value the net layer rewrites every sim tick, leaving it on there flickered
// each player's own character. See walker::compute_outline.
static bool mark_player_controls_outline()
{
    return og::runtime::current_session != nullptr &&
        og::runtime::current_session->networked_session_;
}

bool draw_walker(walker& w, viewscreen* view_buf, unsigned char alpha,
                 bool layer_active)
{
    // Every "effects" gate below is read at the point of use, behind the
    // cheap entity test that decides whether the effect can apply at all:
    // cfg.is_on walks two string maps, and draw_walker runs once per drawn
    // entity per viewport per frame.
    const WalkerRenderPosition draw_pos =
        resolve_walker_render_position(w, view_buf->interpolation_alpha);
    const short draw_x = static_cast<short>(draw_pos.worldx);
    const short draw_y = static_cast<short>(draw_pos.worldy);

	Sint32 xscreen, yscreen;

	if (w.dead())
	{
		Log("drawing a dead guy!\n");
		return 0;
	}

	// Delayed spawns: a dormant walker has not entered the world yet, so
	// gameplay never draws it. The level editor still renders it for authoring
	// (its authoring view).
	if (w.dormant() && !view_buf->editor_authoring_view_)
		return false;
	// A hidden walker (a dug-in skeleton, a ghost riding its host) is drawn
	// only to its own team, as a dither below; foes and spectator cameras
	// see nothing.
	if (w.hidden() && (view_buf->control == nullptr ||
	                   w.team_num() != view_buf->control->team_num()))
		return false;
	// A ghost riding a possessed body is drawn to nobody, its own seat
	// included: the seat is in the host, which wears the twinkling ring
	// below. (A host is never hidden while possessed, so the hidden walker
	// with a possession link is always the rider.)
	if (w.hidden() && w.possess_link() != 0)
		return false;
	// An invisible effect, weapon or treasure (a mine) is drawn only to its
	// own team. An invisible living (the thief's cloak) keeps its old look
	// and is handled by the fill-mode choice below.
	if (w.invisibility_left() && w.query_order() != Order::Living &&
	    (view_buf->control == nullptr ||
	     w.team_num() != view_buf->control->team_num()))
		return false;
	// drawcycle is advanced by the authoritative sim (effect::act / living::act),
	// NOT here — render must not write sim-read entity state (it freezes in the
	// headless server). Enforced by scripts/check_render_no_sim_writes.sh.

    if (w.query_order() == Order::FX && w.family() == FAMILY_HIT &&
        !cfg.is_on("effects", "hit_anim"))
    {
        return true;
    }

	xscreen = static_cast<Sint32>(
        draw_pos.worldx - static_cast<float>(view_buf->topx) +
        static_cast<float>(view_buf->xloc));
	yscreen = static_cast<Sint32>(
        draw_pos.worldy - static_cast<float>(view_buf->topy) +
        static_cast<float>(view_buf->yloc));
	// Z-axis: draw the entity raised by its height above the floor plane (a
	// thrown rock arcing, a fireball drifting). worldz==0 leaves output unchanged.
	yscreen -= static_cast<Sint32>(w.worldz());

		if(w.attack_lunge() > 0.0f && cfg.is_on("effects", "attack_lunge"))
	    {
	        const float dx = w.attack_lunge() * ATTACK_LUNGE_SIZE * cosf(w.attack_lunge_angle());
	        const float dy = w.attack_lunge() * ATTACK_LUNGE_SIZE * sinf(w.attack_lunge_angle());
	        xscreen += static_cast<Sint32>(dx);
	        yscreen += static_cast<Sint32>(dy);
	    }

		if(w.hit_recoil() > 0.0f && cfg.is_on("effects", "hit_recoil"))
	    {
	        const float dx = w.hit_recoil() * HIT_RECOIL_SIZE * cosf(w.hit_recoil_angle());
	        const float dy = w.hit_recoil() * HIT_RECOIL_SIZE * sinf(w.hit_recoil_angle());
	        xscreen += static_cast<Sint32>(dx);
	        yscreen += static_cast<Sint32>(dy);
	    }

	// Faded (lower) / ghosted (upper) non-camera floor: draw just the sprite,
	// skipping flash/outline/mode and the HP bar / damage numbers. The caller has
	// normally redirects blits to the off-screen floor layer, which composites
	// the whole floor smoothly scaled + faded — draw opaque in that case. If the
	// layer was rejected by its memory budget or allocation failed, blend the
	// sprite directly instead; drawing it opaque would turn lower-floor actors
	// full-brightness through air holes. The camera floor takes the full path.
	if (alpha < 255)
	{
		const unsigned char* bmp = w.bmp_data();
		if (bmp)
		{
			const std::span<const unsigned char> pixels{
			    bmp, static_cast<size_t>(w.sizex() * w.sizey())};
			if (layer_active)
				og::runtime::current_session->myscreen_->walkputbuffer(
				    xscreen, yscreen, w.sizex(), w.sizey(),
				    view_buf->xloc, view_buf->yloc, view_buf->endx, view_buf->endy,
				    pixels, w.query_team_color());
			else
				og::runtime::current_session->myscreen_->walkputbuffer_alpha(
				    xscreen, yscreen, w.sizex(), w.sizey(),
				    view_buf->xloc, view_buf->yloc, view_buf->endx, view_buf->endy,
				    pixels, w.query_team_color(), alpha);
		}
		return true;
	}

	w.compute_outline(view_buf->control, mark_player_controls_outline());

	bool should_draw_hp = true;
    int fill_mode = 0;
    int outline_style = 0;
    int invisibility_amount = 0;
    int phantom_mode = 0;

	// A possessed body: drawn whole, with a one-pixel ring that twinkles
	// between the ghost's white and the side the body now fights for, every
	// three game ticks, for every viewer. It comes first because being
	// possessed is the fact the viewer needs: an elf host in the trees or a
	// cloaked thief host would otherwise fade into the branches below.
	// framecount is the screen's tick counter, not sim state.
	if (w.possess_link() != 0 && !w.hidden() &&
	    w.query_order() == Order::Living)
	{
		fill_mode = OUTLINE_MODE;
		outline_style =
		    (((og::runtime::current_session->myscreen_->framecount / 3) & 1) == 0)
		        ? WHITE
		        : w.query_team_color();
	}
	else if (w.stats()->query_bit_flags(BIT_PHANTOM)) //WE ARE A PHANTOM
    {
        if (w.query_order() == Order::Living)
        {
            // A phased living (the ghost's PHASE) is spectral, not gone: a
            // light dither with its team's outline, for every viewer, so a
            // player can follow the untouchable ghost. The classic phantoms
            // (the wave weapons, the circle of protection, the magic
            // shield) are not livings and keep the heat haze below.
            fill_mode = INVISIBLE_MODE;
            invisibility_amount = 20;
            outline_style = w.query_team_color();
        }
        else
        {
            fill_mode = PHANTOM_MODE;
            phantom_mode = SHIFT_RANDOM;
        }
        should_draw_hp = false;
    }
	else if ((w.invisibility_left() || w.hidden()) && view_buf->control != nullptr)  //WE ARE INVISIBLE
	{
		if (w.team_num() == view_buf->control->team_num())
        {
            fill_mode = INVISIBLE_MODE;
            // A hidden walker with no invisibility of its own gets a fixed
            // light dither and its team's outline.
            invisibility_amount = w.invisibility_left()
                ? (w.invisibility_left() + 10) : 20;
	            outline_style = w.invisibility_left()
	                ? w.outline() : w.query_team_color();
            should_draw_hp = false;
        }
	}
	else if (w.stats()->query_bit_flags(BIT_FORESTWALK) &&
	         (drawn_walker_level(w).mysmoother.query_genre_x_y(draw_x / GRID_SIZE, draw_y / GRID_SIZE) == TYPE_TREES
	          // Concealing decor (SHRUB): same cell probe; both in the walker's
	          // own level. Gated on plane validity, so no-decor levels take the
	          // legacy TREES check byte-identically; keeps the draw suppression
	          // in lockstep with the sim's forestwalk hide (living.cpp).
	          || drawn_walker_level(w).decor_conceals_at(0, draw_x / GRID_SIZE, draw_y / GRID_SIZE))
	         && !w.stats()->query_bit_flags(BIT_FLYING)
	         && (w.flight_left() < 1) )
    {
        fill_mode = INVISIBLE_MODE;
        invisibility_amount = 1000;
        outline_style = 1;
        should_draw_hp = false;
    }
	else if (w.outline())    // WE HAVE SOME OUTLINE
	{
	    fill_mode = OUTLINE_MODE;
	    outline_style = w.outline();
	}

	// Draw me
		if(w.hurt_flash() && cfg.is_on("effects", "hit_flash"))
	    {
        auto bmp_span = std::span<const unsigned char>{w.bmp_data(), static_cast<size_t>(w.sizex() * w.sizey())};
        og::runtime::current_session->myscreen_->walkputbuffer_flash(xscreen, yscreen, w.sizex(), w.sizey(),
                                   view_buf->xloc, view_buf->yloc,
                                   view_buf->endx, view_buf->endy,
                                   bmp_span, w.query_team_color());
    }
    else
    {
        auto bmp_span = std::span<const unsigned char>{w.bmp_data(), static_cast<size_t>(w.sizex() * w.sizey())};
        if(fill_mode == 0 && outline_style == 0)
        {
            og::runtime::current_session->myscreen_->walkputbuffer(xscreen, yscreen, w.sizex(), w.sizey(),
                                   view_buf->xloc, view_buf->yloc,
                                   view_buf->endx, view_buf->endy,
                                   bmp_span, w.query_team_color());
        }
        else
        {
	            og::runtime::current_session->myscreen_->walkputbuffer( xscreen, yscreen, w.sizex(), w.sizey(),
	                                    view_buf->xloc, view_buf->yloc,
	                                    view_buf->endx, view_buf->endy,
	                                    bmp_span, w.query_team_color(),
	                                    static_cast<unsigned char>(fill_mode), //mode
	                                    invisibility_amount, //invisibility
	                                    static_cast<unsigned char>(outline_style), //outline
	                                    static_cast<unsigned char>(phantom_mode)); //type of phantom
	        }
	    }

    if(should_draw_hp)
        draw_small_health_bar(&w, view_buf);

    screen* const game_screen = active_game_screen();
    DamageNumberRenderContext* render_context = nullptr;
    std::uint32_t owner_entity_id = 0u;
    if (game_screen != nullptr)
    {
        // Owners gone from the mission were pruned once for this frame
        // (screen::redraw), not here for every character drawn.
        render_context = &game_screen->damage_number_render_context();
        owner_entity_id = w.entity_id();
        render_context->trim_owner(owner_entity_id, w.damage_numbers.size());
    }

    // The gates are only worth reading when the block below can do
    // something: with no numbers to advance its entire effect is the
    // null-screen early return.
    const bool damage_numbers_matter =
        !w.damage_numbers.empty() || game_screen == nullptr;
    const bool show_damage_numbers =
        damage_numbers_matter && cfg.is_on("effects", "damage_numbers");
    const bool show_heal_numbers =
        damage_numbers_matter && cfg.is_on("effects", "heal_numbers");
    // Camera panes draw NO per-walker UI overlays (docs/camera-views-design.md
    // §6, review finding R1): same mis-projection hazard as the mini HP bar
    // above — draw_damage_number projects through the mynum-keyed GameplayUI
    // layout, which has no camera arm. Skipping the whole block also skips the
    // UI-only advance/expire bookkeeping, exactly the treatment a walker on no
    // screen at all already gets; a seat pane drawing the walker advances it.
    if (!view_buf->camera_view_ && (show_damage_numbers || show_heal_numbers))
    {
        if (game_screen == nullptr)
            return 1;

        const std::uint32_t current_tick = game_screen->world().tick_count_;
        const bool use_render_context =
            render_context != nullptr && owner_entity_id != 0u;
        std::size_t damage_number_index = 0u;
        for (auto e = w.damage_numbers.begin(); e != w.damage_numbers.end();)
        {
            const bool is_heal = (e->color == 56);
            const bool should_render =
                is_heal ? show_heal_numbers : show_damage_numbers;
            if (!should_render)
            {
                ++e;
                ++damage_number_index;
                continue;
            }

            // UI-only damage/heal numbers should advance once per simulation
            // tick. Repeated redraws in the same tick should not re-advance,
            // and delayed redraws must catch up for every elapsed sim tick.
            DamageNumberRenderContext::Entry* render_state = nullptr;
            if (use_render_context)
                render_state =
                    &render_context->prepare_state(owner_entity_id,
                                                   damage_number_index,
                                                   damage_number_snapshot(*e));

            const std::uint32_t advance_steps =
                damage_number_advance_steps(render_state, *e, current_tick);
            if (advance_steps > 0u)
            {
                const float advance_amount =
                    static_cast<float>(advance_steps);
                e->t -= 0.05f * advance_amount;
                e->y -= 1.5f * advance_amount;
                if (render_state != nullptr)
                {
                    render_state->last_advance_tick = current_tick;
                    snapshot_damage_number_state(*render_state, *e);
                }
            }

            if (e->t < 0)
            {
                if (render_state != nullptr)
                {
                    render_context->erase_index(owner_entity_id,
                                                damage_number_index);
                }
                e = w.damage_numbers.erase(e);
                continue;
            }

            if (view_buf->control == &w)
            {
                TRACE("damage_numbers", "draw owner=%u value=%.0f color=%u",
                      w.entity_id(), static_cast<double>(e->value),
                      static_cast<unsigned>(e->color));
                draw_damage_number(*e, view_buf);
            }
            if (render_state != nullptr)
                snapshot_damage_number_state(*render_state, *e);
            ++e;
            ++damage_number_index;
        }
    }

	if(og::runtime::current_session->debug_draw_paths_)
        draw_walker_path(w, view_buf);
	return 1;
}

// ---- Multifloor FX: ground shadows + glass reflections (render-only) ----

// Consistent light from the upper-left: shadows nudge +2px right. Soft blends
// so the terrain reads through both effects.
inline constexpr Sint32 SHADOW_NUDGE_X = 2;
inline constexpr Uint8 SHADOW_ALPHA = 90;
inline constexpr Uint8 REFLECTION_ALPHA = 80;

// Alive Living/Weapon walkers cast shadows and reflections; phantoms,
// invisible and hidden units cast neither (their FX must not give them away). Every
// caller's entity loop already skips dead walkers.
static bool casts_ground_effects(const walker& w)
{
    const Order order = w.query_order();
    if (order != Order::Living && order != Order::Weapon)
        return false;
    if (w.dormant()) // delayed spawn: not in the world yet
        return false;
    if (w.hidden()) // dug in, or riding a host: not on the ground
        return false;
    if (w.stats()->query_bit_flags(BIT_PHANTOM))
        return false;
    if (w.invisibility_left() > 0)
        return false;
    return w.bmp_data() != nullptr && w.sizex() > 0 && w.sizey() > 0;
}

// draw_walker's screen anchor INCLUDING the lunge/recoil offsets but
// EXCLUDING the worldz raise: the ground-plane effects (shadows, reflections,
// water ripples) anchor to the entity's spot on the floor plane while the
// sprite itself may arc above it.
void ground_plane_anchor(walker& w, viewscreen* view_buf,
                         Sint32& xscreen, Sint32& yscreen)
{
    const WalkerRenderPosition draw_pos =
        resolve_walker_render_position(w, view_buf->interpolation_alpha);
    xscreen = static_cast<Sint32>(
        draw_pos.worldx - static_cast<float>(view_buf->topx) +
        static_cast<float>(view_buf->xloc));
    yscreen = static_cast<Sint32>(
        draw_pos.worldy - static_cast<float>(view_buf->topy) +
        static_cast<float>(view_buf->yloc));

    if(w.attack_lunge() > 0.0f && cfg.is_on("effects", "attack_lunge"))
    {
        const float dx = w.attack_lunge() * ATTACK_LUNGE_SIZE * cosf(w.attack_lunge_angle());
        const float dy = w.attack_lunge() * ATTACK_LUNGE_SIZE * sinf(w.attack_lunge_angle());
        xscreen += static_cast<Sint32>(dx);
        yscreen += static_cast<Sint32>(dy);
    }

    if(w.hit_recoil() > 0.0f && cfg.is_on("effects", "hit_recoil"))
    {
        const float dx = w.hit_recoil() * HIT_RECOIL_SIZE * cosf(w.hit_recoil_angle());
        const float dy = w.hit_recoil() * HIT_RECOIL_SIZE * sinf(w.hit_recoil_angle());
        xscreen += static_cast<Sint32>(dx);
        yscreen += static_cast<Sint32>(dy);
    }
}

bool draw_walker_shadow(walker& w, viewscreen* view_buf)
{
    if (!casts_ground_effects(w))
        return false;

    Sint32 xscreen, yscreen;
    ground_plane_anchor(w, view_buf, xscreen, yscreen);

    og::runtime::current_session->myscreen_->walkputbuffer_shadow(
        xscreen + SHADOW_NUDGE_X, yscreen, w.sizex(), w.sizey(),
        view_buf->xloc, view_buf->yloc, view_buf->endx, view_buf->endy,
        {w.bmp_data(), static_cast<size_t>(w.sizex() * w.sizey())},
        SHADOW_ALPHA);
    return true;
}

// Upper-floor blob shadow parameters: the SE displacement per story of
// height (matches the overhang tile shadows' NW sun), and the per-story
// squash/trim/fade — one story squashes the silhouette to a third of the
// sprite height, two (the cap) to a quarter, each trimming 2px more off the
// sides and fading further below the ground shadow's SHADOW_ALPHA (90).
inline constexpr Sint32 BLOB_SHADOW_OFFSET_PER_STORY = 2;
inline constexpr Sint32 BLOB_SHADOW_STORY_CAP = 2;
inline constexpr Uint8 BLOB_SHADOW_ALPHA[BLOB_SHADOW_STORY_CAP] = {84, 63};

bool draw_walker_blob_shadow(walker& w, viewscreen* view_buf, Sint32 stories)
{
    if (stories < 1 || !casts_ground_effects(w))
        return false;

    Sint32 xscreen, yscreen;
    ground_plane_anchor(w, view_buf, xscreen, yscreen);

    // The SE offset tracks the TRUE height difference; the shrink/fade cap
    // keeps a very distant blob readable instead of vanishing.
    const Sint32 offset = stories * BLOB_SHADOW_OFFSET_PER_STORY;
    const Sint32 capped = stories > BLOB_SHADOW_STORY_CAP
        ? BLOB_SHADOW_STORY_CAP : stories;
    og::runtime::current_session->myscreen_->walkputbuffer_shadow(
        xscreen + offset, yscreen + offset, w.sizex(), w.sizey(),
        view_buf->xloc, view_buf->yloc, view_buf->endx, view_buf->endy,
        {w.bmp_data(), static_cast<size_t>(w.sizex() * w.sizey())},
        BLOB_SHADOW_ALPHA[capped - 1], 2 + capped, 2 * capped);
    return true;
}

bool draw_walker_reflection(walker& w, viewscreen* view_buf,
                            const PixieData& camera_grid)
{
    if (!casts_ground_effects(w) || !camera_grid.valid())
        return false;

    Sint32 xscreen, yscreen;
    ground_plane_anchor(w, view_buf, xscreen, yscreen);

    // Mirror across the ground plane: the flipped sprite's top-left lands one
    // row below the feet, pushed further down by the height above the floor.
    const Sint32 spritew = w.sizex();
    const Sint32 spriteh = w.sizey();
    const Sint32 refly = yscreen + spriteh + static_cast<Sint32>(w.worldz());

    // Cheap pre-check: skip the per-pixel blit unless the (port-clipped)
    // reflection rect covers at least one reflective camera-floor tile
    // (glass or pure water, per reflective_tiles()).
    const std::array<bool, 256>& mask = reflective_tiles();
    const Sint32 gridw = camera_grid.w;
    const Sint32 gridh = camera_grid.h;
    const Sint32 wox = view_buf->topx - view_buf->xloc;
    const Sint32 woy = view_buf->topy - view_buf->yloc;
    const Sint32 x0 = std::max(xscreen, view_buf->xloc);
    const Sint32 x1 = std::min(xscreen + spritew, view_buf->endx);
    const Sint32 y0 = std::max(refly, view_buf->yloc);
    const Sint32 y1 = std::min(refly + spriteh, view_buf->endy);
    if (x0 >= x1 || y0 >= y1)
        return false;
    const Sint32 gx0 = std::max((x0 + wox) / GRID_SIZE, 0);
    const Sint32 gx1 = std::min((x1 - 1 + wox) / GRID_SIZE, gridw - 1);
    const Sint32 gy0 = std::max((y0 + woy) / GRID_SIZE, 0);
    const Sint32 gy1 = std::min((y1 - 1 + woy) / GRID_SIZE, gridh - 1);
    bool has_reflective = false;
    for (Sint32 gy = gy0; gy <= gy1 && !has_reflective; gy++)
        for (Sint32 gx = gx0; gx <= gx1; gx++)
            if (mask[camera_grid.data[static_cast<std::size_t>(gx + gridw * gy)]])
            {
                has_reflective = true;
                break;
            }
    if (!has_reflective)
        return false;

    og::runtime::current_session->myscreen_->walkputbuffer_reflect(
        xscreen, refly, spritew, spriteh,
        view_buf->xloc, view_buf->yloc, view_buf->endx, view_buf->endy,
        {w.bmp_data(), static_cast<size_t>(spritew * spriteh)},
        w.query_team_color(), REFLECTION_ALPHA,
        {camera_grid.data.get(), static_cast<size_t>(gridw * gridh)},
        gridw, gridh, wox, woy, mask);
    return true;
}

bool draw_walker_tile(walker& w, viewscreen* view_buf)
{
    if (w.query_order() == Order::FX && w.family() == FAMILY_HIT &&
        !cfg.is_on("effects", "hit_anim"))
    {
        return true;
    }

	Sint32 xscreen, yscreen;
    const WalkerRenderPosition draw_pos =
        resolve_walker_render_position(w, view_buf->interpolation_alpha);
    const short draw_x = static_cast<short>(draw_pos.worldx);
    const short draw_y = static_cast<short>(draw_pos.worldy);

	if (w.dead())
	{
		Log("drawing a dead guy!\n");
		return 0;
	}
	// drawcycle is advanced by the authoritative sim (effect::act / living::act),
	// NOT here — render must not write sim-read entity state (it freezes in the
	// headless server). Enforced by scripts/check_render_no_sim_writes.sh.

	xscreen = static_cast<Sint32>(draw_pos.worldx - static_cast<float>(view_buf->topx) + static_cast<float>(view_buf->xloc));
	yscreen = static_cast<Sint32>(draw_pos.worldy - static_cast<float>(view_buf->topy) + static_cast<float>(view_buf->yloc));

	w.compute_outline(view_buf->control, mark_player_controls_outline());

	auto bmp_span = std::span<const unsigned char>{w.bmp_data(), static_cast<size_t>(w.sizex() * w.sizey())};

	if (w.stats()->query_bit_flags(BIT_PHANTOM)) //WE ARE A PHANTOM
		og::runtime::current_session->myscreen_->walkputbuffer( xscreen, yscreen, w.sizex(), w.sizey(),
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp_span, w.query_team_color(),
		                        PHANTOM_MODE, //mode
		                        0, //invisibility
		                        0, //outline
		                        SHIFT_RANDOM); //type of phantom

	else if (w.invisibility_left() && view_buf->control != nullptr)  //WE ARE INVISIBLE
	{
		if (w.team_num() == view_buf->control->team_num())
			og::runtime::current_session->myscreen_->walkputbuffer( xscreen, yscreen, w.sizex(), w.sizey(),
			                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
			                        bmp_span, w.query_team_color(),
			                        INVISIBLE_MODE,  //mode
			                        (w.invisibility_left() + 10), //invisibility
				                        w.outline(),  //outline
			                        0 ); //type of phantom
	}
	else if (w.stats()->query_bit_flags(BIT_FORESTWALK) &&
	         (drawn_walker_level(w).mysmoother.query_genre_x_y(draw_x / GRID_SIZE, draw_y / GRID_SIZE) == TYPE_TREES
	          // Concealing decor (SHRUB): same cell probe; both in the walker's
	          // own level. Gated on plane validity, so no-decor levels take the
	          // legacy TREES check byte-identically; keeps the draw suppression
	          // in lockstep with the sim's forestwalk hide (living.cpp).
	          || drawn_walker_level(w).decor_conceals_at(0, draw_x / GRID_SIZE, draw_y / GRID_SIZE))
	         && !w.stats()->query_bit_flags(BIT_FLYING)
	         && (w.flight_left() < 1) )
		og::runtime::current_session->myscreen_->walkputbuffer( xscreen, yscreen, w.sizex(), w.sizey(),
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp_span, w.query_team_color(),
		                        INVISIBLE_MODE,  //mode
		                        1000, //invisibility
		                        1,  //outline
		                        0 ); //type of phantom

	else if (w.outline())    // WE HAVE SOME OUTLINE
	{
		og::runtime::current_session->myscreen_->walkputbuffer( xscreen, yscreen, w.sizex(), w.sizey(),
		                        view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                        bmp_span, w.query_team_color(),
		                        OUTLINE_MODE, //mode
		                        0, //invisibility
				                        w.outline(), //outline
		                        0 ); //type of phantom

        draw_small_health_bar(&w, view_buf);
	}
	else
	{
		og::runtime::current_session->myscreen_->walkputbuffer(xscreen, yscreen, w.sizex(), w.sizey(),
		                       view_buf->xloc, view_buf->yloc,
		                       xscreen+GRID_SIZE, yscreen+GRID_SIZE,
		                       bmp_span, w.query_team_color());

        draw_small_health_bar(&w, view_buf);
	}

	return 1;
}

void draw_walker_path(walker& w, viewscreen* view_buf)
{
    if (w.path_to_foe.size() == 0)
        return;

    const unsigned char mycolor = static_cast<unsigned char>(w.query_team_color() + static_cast<unsigned char>(reinterpret_cast<intptr_t>(&w) % 5));

    const Sint32 offsetx = view_buf->topx - view_buf->xloc - 8;
    const Sint32 offsety = view_buf->topy - view_buf->yloc - 8;

    std::vector<PathState>::iterator e = w.path_to_foe.begin();
    int px = GET_STATE_X(*e) - offsetx;
    int py = GET_STATE_Y(*e) - offsety;
    while (e != w.path_to_foe.end())
    {
        int x1 = GET_STATE_X(*e) - offsetx;
        int y1 = GET_STATE_Y(*e) - offsety;

        og::runtime::current_session->myscreen_->draw_line(px, py, x1, y1, mycolor);
        og::runtime::current_session->myscreen_->fastbox_outline(x1 - 1, y1 - 1, 2, 2, mycolor);
        e++;
        px = x1;
        py = y1;
    }
}
