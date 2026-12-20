/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <openglad/platform/curses/curses_renderer.h>

#include <openglad/platform/curses/glyph_map.h>

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/terrain_types.h>
#include <openglad/gameplay/families/belt.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/specials_view.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/timed_effects.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/input.h>
#include <openglad/interface/ui/picker_common.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace og::curses {

namespace {

// Number of HUD rows we draw at the top of the screen. The first line names the
// followed character; the second shows numeric stats. Both are dropped on very
// short terminals (see compute_layout).
constexpr int kHudRows = 2;

// Resolve the abstract glyph color through the renderer's color toggle and the
// terminal's own capability. When color is off everything is Color::Default.
Color resolve_color(Color fg, bool allow_color)
{
    return allow_color ? fg : Color::Default;
}

// Best display name for the followed walker: the character's name if it has one
// (myguy, then stats), else a family label (e.g. "SOLDIER"). Never returns empty.
std::string followed_name(const walker* w)
{
    const std::string_view name = entity_display_name(w);
    if (!name.empty())
        return std::string(name);
    return og::ui::family_display_name(w->family());
}

// The followed walker, found in any level of the session's mission (its
// object lists), and the level that holds it: the level the terminal draws
// (docs/multi-level-design.md section 11). With no followed walker, the
// session's world itself.
struct FollowedLevel
{
    const walker* followed = nullptr;
    const GameWorld* level = nullptr;
};

FollowedLevel find_followed(const GameWorld& world, std::uint32_t followed_id)
{
    const walker* const followed =
        (followed_id == 0)
            ? nullptr
            : og::mission::find_object(world, [followed_id](const walker& w) {
                  return w.entity_id() == followed_id;
              });
    // level_holding only reads: the level of a walker of the mission, else
    // the world itself.
    return {followed,
            &og::mission::level_holding(const_cast<GameWorld&>(world), followed)};
}

// True when this entity id sits in an active scripted-mode beacon slot
// (og.set_beacon): its glyph renders bold so the beacon target (the Mutant,
// the ball carrier) stands out in the terminal.
bool is_mode_beacon_entity(const GameWorld& world, std::uint32_t id)
{
    if (id == 0 || !(world.type & GameWorld::TYPE_SCRIPTED) ||
        !world.mode.active)
        return false;
    for (const og::sim::ModeBeacon& beacon : world.mode.beacons) {
        if (beacon.entity_id != 0 &&
            static_cast<std::uint32_t>(beacon.entity_id) == id)
            return true;
    }
    return false;
}

// Name of the walker's currently selected special ability, or "" if it has none
// (family with no specials, or the special slot is empty/"NONE"), as this
// session's New Specials setting shows the table. While the shift is held the
// alternate's name shows instead, when the slot has one in play.
std::string current_special_name(const walker* w, const GameWorld& world)
{
    const int sp = static_cast<int>(w->current_special());
    if (sp < 0 || sp >= FD_NUM_SPECIALS)
        return {};
    const FamilyDescriptor* fd = get_family_descriptor(w->family());
    if (!fd)
        return {};
    const char* name = og::sim::special_name(fd, sp, world.new_specials);
    if (!name || name[0] == '\0' || std::strcmp(name, "NONE") == 0)
        return {};
    const char* alternate = og::sim::alternate_name(fd, sp, world.new_specials);
    if (w->shifter_down() != 0 && alternate != nullptr &&
        alternate[0] != '\0' && std::strcmp(alternate, "NONE") != 0)
        return alternate;
    return name;
}

// New Ability Select's status: "1:TELEPORT 2:WARP SPACE 3:FREEZE TIME", the
// three SPEC keys of the layer `shift` picks ("S1:".."S3:" on the SHIFTER
// row), each name cut to 10 glyphs, "--" for an empty key; "" when the
// walker's family has nothing on any of the three keys.
std::string belt_status(const walker& w, const GameWorld& world, bool shift)
{
    namespace belt = og::sim::belt;
    const belt::Layout layout = belt::resolve(
        get_family_descriptor(w.family()), w.stats()->level(),
        world.new_specials, belt::bytes_for(w));
    constexpr std::size_t kNameChars = 10;
    std::string line;
    bool any = false;
    for (int key = 1; key <= 3; ++key) {
        const belt::Resolved& slot =
            layout[static_cast<std::size_t>(belt::slot_index(key, shift))];
        std::string name = "--";
        if (slot.state != belt::SlotState::Empty && slot.entry) {
            name = slot.name;
            if (name.size() > kNameChars)
                name.resize(kNameChars);
            while (!name.empty() && name.back() == ' ')
                name.pop_back();
            any = true;
        }
        if (!line.empty())
            line += ' ';
        line += og::ui::ability_key_label(belt::slot_index(key, shift));
        line += ':';
        line += name;
    }
    return any ? line : std::string();
}

} // namespace

CursesRenderer::CursesRenderer() = default;
CursesRenderer::CursesRenderer(Options opt) : opt_(opt) {}

void CursesRenderer::log_message(std::string line)
{
    log_.push_back(std::move(line));
    while (static_cast<int>(log_.size()) > opt_.max_log_lines)
        log_.pop_front();
}

void CursesRenderer::clear_log()
{
    log_.clear();
}

void CursesRenderer::world_to_tile(int xpos, int ypos, int& tile_x, int& tile_y)
{
    tile_x = xpos / GRID_SIZE;
    tile_y = ypos / GRID_SIZE;
}

void CursesRenderer::draw(ITerminal& term, const GameWorld& world,
                          std::uint32_t followed_id, bool following)
{
    term.clear();

    const int rows = term.rows();
    const int cols = term.cols();

    // --- Layout ---------------------------------------------------------
    // Top:    HUD (up to kHudRows lines, dropped on tiny terminals).
    // Bottom: message log (up to max_log_lines, clamped to leave the viewport).
    // Middle: the viewport, which takes whatever rows remain.
    int hud_rows = (rows >= kHudRows + 1) ? kHudRows : ((rows >= 2) ? 1 : 0);

    int log_rows = std::max(0, opt_.max_log_lines);
    // Always keep at least one viewport row between HUD and log.
    const int max_log = std::max(0, rows - hud_rows - 1);
    log_rows = std::min(log_rows, max_log);

    const int viewport_top = hud_rows;
    const int viewport_height = std::max(0, rows - hud_rows - log_rows);
    const int log_top = viewport_top + viewport_height;

    if (viewport_height > 0 && cols > 0)
        draw_viewport(term, world, followed_id, viewport_top, 0, viewport_height, cols);

    if (hud_rows > 0 && cols > 0)
        draw_hud(term, world, followed_id, following, 0, 0, cols);

    if (log_rows > 0 && cols > 0)
        draw_log(term, log_top, 0, log_rows, cols);

    term.present();
}

void CursesRenderer::draw_preview(ITerminal& term, const GameWorld& world,
                                  int top, int left, int height, int width)
{
    if (height <= 0 || width <= 0)
        return;
    draw_viewport(term, world, /*followed_id=*/0, top, left, height, width);
}

void CursesRenderer::draw_viewport(ITerminal& term, const GameWorld& world,
                                   std::uint32_t followed_id,
                                   int top, int left, int height, int width)
{
    const bool allow_unicode = opt_.allow_unicode && term.supports_unicode();
    const bool allow_color = opt_.allow_color && term.supports_color();

    // --- Camera: center the viewport on the followed walker's tile ------
    int center_tx = 0;
    int center_ty = 0;
    // The level drawn: the followed walker's (any level of the mission).
    const FollowedLevel found = find_followed(world, followed_id);
    const walker* const followed = found.followed;
    const GameWorld& level = *found.level;
    if (followed) {
        world_to_tile(followed->xpos(), followed->ypos(), center_tx, center_ty);
    } else {
        // No followed entity: center on the map middle (or origin if unknown).
        world_to_tile(world.pixmaxx / 2, world.pixmaxy / 2, center_tx, center_ty);
    }

    // Multi-floor: render the followed walker's floor (terrain + entities).
    const int cam_floor = followed ? static_cast<int>(followed->floor()) : 0;

    // Top-left tile of the viewport, so the camera tile lands in the middle.
    const int cam_x = center_tx - width / 2;
    const int cam_y = center_ty - height / 2;

    // --- Tiles ----------------------------------------------------------
    // query_genre_x_y() is total: out-of-range tiles report grass, which would
    // hide the arena edge. So when the grid size is known, tiles outside
    // [0,grid.w) x [0,grid.h) are drawn as a distinct border instead.
    smoother& sm = const_cast<GameWorld&>(level).smoother_for_floor(cam_floor);
    const PixieData& cam_grid = level.grid_for_floor(cam_floor);
    const int grid_w = cam_grid.w;
    const int grid_h = cam_grid.h;
    const bool have_bounds = grid_w > 0 && grid_h > 0;
    // Decor plane (tile layering): decor wins over the base tile when it
    // defines a glyph. Gated on validity + matching dims, so no-decor levels
    // render exactly as before.
    const PixieData& cam_decor = level.decor_for_floor(cam_floor);
    const bool have_decor = cam_decor.valid() && cam_decor.w == grid_w &&
                            cam_decor.h == grid_h;
    for (int row = 0; row < height; ++row) {
        const int ty = cam_y + row;
        for (int col = 0; col < width; ++col) {
            const int tx = cam_x + col;
            const bool outside =
                have_bounds && (tx < 0 || ty < 0 || tx >= grid_w || ty >= grid_h);
            Glyph g;
            if (outside) {
                g = border_glyph();
            } else {
                const int genre = sm.query_genre_x_y(tx, ty);
                // Z-stairs: the genre is direction-less, but the raw tile id
                // knows which way they go — show '<' (up) vs '>' (down).
                if (genre == TYPE_ZSTAIRS && cam_grid.valid() &&
                    tx >= 0 && ty >= 0 && tx < grid_w && ty < grid_h) {
                    const unsigned char pix =
                        cam_grid.data[static_cast<std::size_t>(tx + grid_w * ty)];
                    g = zstair_glyph(pix == PIX_ZSTAIR_UP);
                } else {
                    g = tile_glyph(genre);
                }
                // Decor override (in-bounds here: `outside` is false and
                // have_decor implies have_bounds via the dims match).
                if (have_decor) {
                    const unsigned char d = cam_decor.data[static_cast<std::size_t>(tx + grid_w * ty)];
                    if (d != DECOR_NONE) {
                        if (const auto dg = decor_glyph(d))
                            g = *dg;
                    }
                }
            }
            if (g.skip)
                continue;
            term.put(top + row, left + col, g.pick(allow_unicode),
                     resolve_color(g.fg, allow_color), Color::Default, g.bold);
        }
    }

    // --- Entities -------------------------------------------------------
    // Draw order (bottom to top): fxlist (effects: boomerang, magic shield,
    // explosions — the visible part of specials), then oblist (creatures), then
    // weaplist. Effects sit under creatures so the followed '@' is never hidden by
    // one; a projectile in weaplist sits on top so a shot in flight is always
    // visible.
    const auto draw_entities = [&](const GameWorld::EntityList& list) {
        for (const auto& up : list) {
            const walker* w = up.get();
            // dormant(): a delayed spawn not in the world yet (mirror worlds
            // never contain one — snapshots exclude them — but a locally
            // rendered authoritative world must hide them too).
            if (!w || w->dead() || w->dormant())
                continue;

            const bool is_followed = (followed_id != 0 && w->entity_id() == followed_id);

            const bool my_team =
                w->team_num() == static_cast<unsigned char>(world.my_team);

            // A ghost riding a possessed body shows to nobody: its cell is
            // the host's, which alternates with the ghost's glyph below.
            if (w->hidden() && w->possess_link() != 0)
                continue;
            // A hidden walker (dug in, or riding a host) shows only to its
            // own team.
            if (w->hidden() && !is_followed && !my_team)
                continue;

            // Invisible dudes vanish from the map, except the player's own
            // followed avatar (you always see yourself). An invisible
            // non-living thing of our own (a mine we laid) still shows; an
            // invisible creature, ours or not, stays hidden as before.
            if (w->invisibility_left() > 0 && !is_followed &&
                !(w->query_order() != Order::Living && my_team))
                continue;

            // Multi-floor: only entities on the followed walker's floor show.
            if (level.floor_count() > 1 && !is_followed &&
                static_cast<int>(w->floor()) != cam_floor)
                continue;

            int tx = 0;
            int ty = 0;
            world_to_tile(w->xpos(), w->ypos(), tx, ty);
            const int col = tx - cam_x;
            const int row = ty - cam_y;
            if (row < 0 || row >= height || col < 0 || col >= width)
                continue;

            Glyph g = entity_glyph(w->query_order(), w->family(), w->team_num(),
                                   is_followed,
                                   static_cast<unsigned char>(world.my_team));
            if (g.skip)
                continue;
            // A possessed body twinkles: every other three-tick window its
            // cell shows the rider's glyph (the ghost's g), bold, in the
            // colours of the side the body now fights for. A terminal cell
            // cannot wear the SDL ring, so the glyph itself is the twinkle.
            if (w->possess_link() != 0 && !w->hidden() &&
                w->query_order() == Order::Living &&
                world.tick_count_ % 6 >= 3) {
                const walker* rider = level.find_by_id(w->possess_link());
                if (rider != nullptr) {
                    const Glyph rg = entity_glyph(
                        rider->query_order(), rider->family(), w->team_num(),
                        is_followed, static_cast<unsigned char>(world.my_team));
                    if (!rg.skip) {
                        g = rg;
                        g.bold = true;
                    }
                }
            }
            // Scripted-mode beacon targets render bold (glyph_map already
            // team-tints; boldness is the terminal's beacon highlight).
            const bool beacon_bold =
                is_mode_beacon_entity(world, w->entity_id());
            term.put(top + row, left + col, g.pick(allow_unicode),
                     resolve_color(g.fg, allow_color), Color::Default,
                     g.bold || beacon_bold);
        }
    };
    // Only the drawn level's entities.
    draw_entities(level.fxlist);
    draw_entities(level.oblist);
    draw_entities(level.weaplist);
}

void CursesRenderer::draw_hud(ITerminal& term, const GameWorld& world,
                              std::uint32_t followed_id, bool following,
                              int top, int left, int width)
{
    const bool allow_color = opt_.allow_color && term.supports_color();

    // The followed walker in any level of the mission; its own level gives
    // the floor label and its timers.
    const FollowedLevel found = find_followed(world, followed_id);
    const walker* const followed = found.followed;
    const GameWorld& level = *found.level;

    // Truncate a string to the HUD width so put_str never spills past the edge.
    const auto clip = [&](std::string s) {
        if (static_cast<int>(s.size()) > width)
            s.resize(static_cast<std::size_t>(std::max(0, width)));
        return s;
    };

    // --- Line 0: character name + team color, then the level title. -----
    // §4.5 follow camera: an engaged follow renders "(following NAME)" —
    // the watched walker is a camera subject, not the player's avatar.
    std::string line0;
    Color name_color = Color::Default;
    if (followed && following) {
        line0 = "(following " + followed_name(followed) + ")";
        name_color = resolve_color(team_color(followed->team_num()), allow_color);
    } else if (followed) {
        line0 = followed_name(followed);
        name_color = resolve_color(team_color(followed->team_num()), allow_color);
    } else {
        line0 = "(spectating)";
    }
    if (!world.title.empty()) {
        line0 += "  -  ";
        line0 += world.title;
    }
    term.put_str(top, left, clip(line0), name_color, Color::Default, true);

    // --- Line 1: HP / MP / level / CTF status / special / score. Only drawn
    // when the layout actually reserved a second HUD row (see compute_layout
    // in draw()); otherwise it would clobber the viewport on a 1-row-HUD
    // terminal. Fields are appended in priority order so an 80-column clip()
    // eats Score and Sp before the CTF caps/FLAG/RESPAWN status.
    if (term.rows() >= kHudRows + 1) {
        std::string line1;
        if (followed && followed->stats()) {
            const statistics* st = followed->stats();
            line1 += "HP " + std::to_string(static_cast<int>(st->hitpoints())) + "/" +
                     std::to_string(static_cast<int>(st->max_hitpoints()));
            if (st->max_magicpoints() > 0.0f) {
                line1 += "  MP " + std::to_string(static_cast<int>(st->magicpoints())) + "/" +
                         std::to_string(static_cast<int>(st->max_magicpoints()));
            }
            line1 += "  Lv " + std::to_string(static_cast<int>(st->level()));
            // Floor field (feature B): the shared HUD label — empty on
            // single-floor levels, "FLR: f/n" on multifloor, tower relabeling
            // flows automatically (D5). Placed before the CTF group so an
            // 80-column clip() eats Score/Sp first: floor is
            // navigation-critical.
            const std::string flr = floor_hud_label(
                level, static_cast<int>(followed->floor()));
            if (!flr.empty())
                line1 += "  " + flr;
        }
        // Frozen-time countdown (#232): the terminal twin of the SDL HUD's
        // TIME LEFT cell, read straight off the snapshot-mirrored counter,
        // in seconds like the seat countdown below.
        // Ahead of the mode group so an 80-column clip() eats Score/Sp first.
        if (world.enemy_freeze > 0)
            line1 += "  TIME " + std::to_string(og::sim::timer_seconds(
                static_cast<int>(world.enemy_freeze))) + "s";
        // The seat's own timed effect (a possession, a phase, a haste...):
        // the terminal twin of the SDL HUD's countdown cell, from the same
        // shared model, in seconds. The followed walker is the host while
        // a ghost possesses it.
        if (followed != nullptr) {
            const og::sim::SeatTimer timer = og::sim::seat_timer(level, *followed);
            if (timer.label != nullptr)
                line1 += std::string("  ") + timer.label + " " +
                         std::to_string(og::sim::timer_seconds(timer.ticks)) + "s";
        }
        // Scripted-mode (TYPE_SCRIPTED) group: the mode name + every
        // non-empty ModeState HUD line, then the followed walker's respawn
        // seconds — the terminal twin of the SDL mode panel.
        //
        // Already one line, so the SDL condensation changes nothing here but
        // one deliberate divergence: the SDL row strips each slot's leading
        // team color word because it draws that slot in the team's ramp, and
        // the word is then pure duplication. This row is monochrome
        // (Color::Default), so the word is the ONLY thing naming the team —
        // it stays. Same rule, opposite outcome.
        if ((world.type & GameWorld::TYPE_SCRIPTED) && world.mode.active) {
            if (world.mode.name[0] != '\0') {
                line1 += "  ";
                line1 += world.mode.name.data();
            }
            for (const og::sim::ModeHudLine& hud : world.mode.hud) {
                if (hud.text[0] == '\0')
                    continue;
                line1 += "  ";
                line1 += hud.text.data();
            }
            if (followed_id != 0) {
                for (const auto& entry : world.respawn.respawn_queue) {
                    if (entry.kind == 0 &&
                        entry.walker_entity_id == followed_id) {
                        line1 += "  RESPAWN " + std::to_string(
                            og::sim::timer_seconds(entry.ticks_left));
                        break;
                    }
                }
            }
        }
        // What the special keys cast, so the player can see what a press
        // will do. Setting off: the selected special, which the change-
        // special key (SPEC 2) cycles. New Ability Select on: the three SPEC
        // keys of the active layer (belt_status), after the score: the list
        // is long, and an 80-column clip() should eat it before the score.
        const bool belt_keys = og::input::ability_select_on();
        if (followed && !belt_keys) {
            const std::string special = current_special_name(followed, world);
            if (!special.empty())
                line1 += "  Sp:" + special;
        }
        const int team = std::clamp(static_cast<int>(world.my_team), 0, 3);
        line1 += "  Score " + std::to_string(world.m_score[team]);
        if (followed && belt_keys) {
            const std::string keys = belt_status(*followed, world, shift_layer_);
            if (!keys.empty())
                line1 += "  " + keys;
        }
        term.put_str(top + 1, left, clip(line1), Color::Default, Color::Default, false);
    }
}

void CursesRenderer::draw_log(ITerminal& term, int top, int left, int height, int width)
{
    // Show the most recent `height` lines, oldest at the top of the region.
    const int count = std::min(height, static_cast<int>(log_.size()));
    const int start = static_cast<int>(log_.size()) - count;
    for (int i = 0; i < count; ++i) {
        std::string line = log_[static_cast<std::size_t>(start + i)];
        if (static_cast<int>(line.size()) > width)
            line.resize(static_cast<std::size_t>(std::max(0, width)));
        term.put_str(top + i, left, line, Color::Default, Color::Default, false);
    }
}

} // namespace og::curses
