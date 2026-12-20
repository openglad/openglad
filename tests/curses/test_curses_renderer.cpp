/* Tests for CursesRenderer.
 *
 * Two flavors of world:
 *   - A hand-built GameWorld (custom entity_factory + a small painted grid) for
 *     exact-cell assertions on tiles, entity placement, camera centering, the
 *     HUD, and the message log. No level files, no SDL.
 *   - A real headless level 1 loaded via LevelRuntimeData for an integration
 *     smoke test that the renderer survives a realistic, populated world.
 */
#include <gtest/gtest.h>

#include <openglad/platform/curses/curses_renderer.h>
#include "headless_terminal.h"

#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/kit_state.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/save_data.h>

#include "test_ability_select_scope.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

using namespace og::curses;

namespace {

// A GameWorld we fully control: a custom entity_factory so add_ob() works
// without a level loader, plus a painted grid wired to the smoother. The
// helper owns the world; callers paint tiles and add walkers.
class HandWorld
{
public:
    HandWorld(int tiles_w, int tiles_h)
        : world_(std::make_unique<GameWorld>(0)), w_(tiles_w), h_(tiles_h)
    {
        // Headless walkers carry their own stats; that is all the renderer needs.
        world_->entity_factory = [](Order, std::int32_t) {
            return std::make_unique<walker>();
        };

        // Paint an all-grass grid and point the smoother at it.
        auto* cells = new unsigned char[static_cast<std::size_t>(w_ * h_)];
        for (int i = 0; i < w_ * h_; ++i)
            cells[i] = PIX_GRASS1;
        world_->grid = PixieData(1, static_cast<unsigned char>(w_),
                                 static_cast<unsigned char>(h_), cells);
        world_->mysmoother.set_target(world_->grid);

        world_->pixmaxx = w_ * GRID_SIZE;
        world_->pixmaxy = h_ * GRID_SIZE;
    }

    GameWorld& world() { return *world_; }

    // Set the terrain PIX value at a tile (smoother reflects it immediately).
    void paint(int tx, int ty, unsigned char pix)
    {
        if (tx >= 0 && tx < w_ && ty >= 0 && ty < h_)
            world_->grid.data[static_cast<std::size_t>(tx + ty * w_)] = pix;
    }

    // Set a decor id at a tile, allocating the floor-0 decor plane lazily
    // (same lazy-allocation shape as the editor brush).
    void paint_decor(int tx, int ty, unsigned char decor_id)
    {
        PixieData& dp = world_->decor;
        if (!dp.valid()) {
            auto* cells = new unsigned char[static_cast<std::size_t>(w_ * h_)]();
            dp = PixieData(1, static_cast<unsigned char>(w_),
                           static_cast<unsigned char>(h_), cells);
        }
        if (tx >= 0 && tx < w_ && ty >= 0 && ty < h_)
            dp.data[static_cast<std::size_t>(tx + ty * w_)] = decor_id;
    }

    // Add a living creature at a tile center, returning the walker.
    walker* add_creature(int tx, int ty, int family, unsigned char team)
    {
        return add_entity(Order::Living, family, tx, ty, team);
    }

    // Add an entity of any order (Living / Treasure / Generator) at a tile
    // center, stamping the order/family/position/team the production entity
    // factory would normally apply (the hand-built factory makes bare walkers).
    walker* add_entity(Order order, int family, int tx, int ty, unsigned char team)
    {
        walker* w = world_->add_ob(order, family);
        if (w) {
            w->set_order(order);
            w->set_family(static_cast<std::uint8_t>(family));
            w->setxy(static_cast<short>(tx * GRID_SIZE),
                     static_cast<short>(ty * GRID_SIZE));
            w->set_team_num(team);
        }
        return w;
    }

    // Add an effect (Order::FX) to the world's fxlist at a tile center — how
    // boomerangs / magic shields / explosions actually live in the world.
    walker* add_effect(int family, int tx, int ty)
    {
        walker* w = world_->add_fx_ob(Order::FX, family);
        if (w) {
            w->set_order(Order::FX);
            w->set_family(static_cast<std::uint8_t>(family));
            w->setxy(static_cast<short>(tx * GRID_SIZE),
                     static_cast<short>(ty * GRID_SIZE));
        }
        return w;
    }

private:
    std::unique_ptr<GameWorld> world_;
    int w_;
    int h_;
};

// Count occurrences of `ch` only inside the viewport region (excluding the HUD
// top rows and the log bottom rows), so HUD/log text (e.g. the 'o' in "Score")
// does not pollute entity-presence assertions. Matches the renderer's default
// layout: 2 HUD rows on top, max_log_lines (6) on the bottom.
int count_in_viewport(const HeadlessTerminal& term, char32_t ch,
                      int hud_rows = 2, int log_rows = 6)
{
    int n = 0;
    for (int r = hud_rows; r < term.rows() - log_rows; ++r)
        for (int c = 0; c < term.cols(); ++c)
            if (term.char_at(r, c) == ch)
                ++n;
    return n;
}

} // namespace

// --- Coordinate helper (kept from the original placeholder) --------------

TEST(CursesRenderer, world_to_tile_divides_by_grid_size)
{
    int tx = 0;
    int ty = 0;
    CursesRenderer::world_to_tile(0, 0, tx, ty);
    EXPECT_EQ(tx, 0);
    EXPECT_EQ(ty, 0);
    CursesRenderer::world_to_tile(GRID_SIZE * 3 + 7, GRID_SIZE * 5 + 2, tx, ty);
    EXPECT_EQ(tx, 3) << "nearest tile snaps via integer division by GRID_SIZE";
    EXPECT_EQ(ty, 5);
}

TEST(CursesRenderer, message_log_trims_to_capacity)
{
    CursesRenderer renderer(CursesRenderer::Options{true, true, /*max_log_lines=*/3});
    renderer.log_message("a");
    renderer.log_message("b");
    renderer.log_message("c");
    renderer.log_message("d");
    ASSERT_EQ(renderer.log().size(), 3u);
    EXPECT_EQ(renderer.log().front(), "b");
    EXPECT_EQ(renderer.log().back(), "d");

    renderer.clear_log();
    EXPECT_TRUE(renderer.log().empty());
}

// --- Frame plumbing ------------------------------------------------------

TEST(CursesRenderer, draw_clears_and_presents)
{
    HandWorld hw(8, 8);
    HeadlessTerminal term(24, 40);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), /*followed_id=*/0);
    EXPECT_EQ(term.present_count(), 1) << "draw() must flush exactly once";
}

// --- Arena boundary / HUD / exit visibility (reported gameplay issues) ----

// Tiles beyond the level grid render as a distinct border, not grass, so the
// player can see where the arena ends (the engine reports out-of-range tiles as
// grass, which previously made the whole screen look like an open field).
TEST(CursesRenderer, draws_a_border_outside_the_grid)
{
    HandWorld hw(4, 4); // a tiny 4x4 arena inside a much larger viewport
    HeadlessTerminal term(12, 24);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), /*followed_id=*/0);

    EXPECT_GT(term.count_char(U'▓'), 0)
        << "out-of-bounds tiles draw the border glyph\n" << term.dump();
    EXPECT_GT(count_in_viewport(term, U'.'), 0)
        << "in-bounds grass still renders";
}

// The HUD names the followed character and shows its current special, so the
// player knows who they are and what casting will do.
TEST(CursesRenderer, hud_shows_character_name_and_current_special)
{
    ScopedAbilitySelect off;  // the classic "Sp:" status
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    hero->set_user(0);
    hero->set_current_special(1); // soldier special index 1 == "CHARGE"
    auto g = std::make_unique<guy>(FAMILY_SOLDIER);
    g->name = "Maximus";
    hero->set_owned_myguy(std::move(g));

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());

    EXPECT_NE(term.text_row(0).find("Maximus"), std::string::npos)
        << "row 0 names the followed character; got: " << term.text_row(0);
    EXPECT_NE(term.text_row(1).find("CHARGE"), std::string::npos)
        << "row 1 shows the current special; got: " << term.text_row(1);
}

TEST(CursesRenderer, hud_omits_invalid_or_unregistered_specials)
{
    ScopedAbilitySelect off;  // the classic "Sp:" status
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(hero, nullptr);
    hero->set_user(0);
    hero->set_current_special(99);

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_EQ(term.text_row(1).find("Sp:"), std::string::npos);

    hero->set_current_special(0);
    hero->set_family(static_cast<std::uint8_t>(127));
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_EQ(term.text_row(1).find("Sp:"), std::string::npos);
}

// New Ability Select on: the status line names the three SPEC keys of the
// active layer in place of "Sp:", each name cut to 10 glyphs; holding
// SHIFTER (set_shift_layer) shows the S1..S3 row. A family with nothing on
// its keys (an unregistered byte) shows no key list at all.
//
// RED: belt_status reads slot_index(key, false) for both layers (the
// SHIFTER row never shows); the 10-glyph cut dropped.
TEST(CursesRenderer, hud_names_the_spec_keys_with_ability_select_on)
{
    ScopedAbilitySelect on(true);
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(hero, nullptr);
    hero->set_user(0);
    auto g = std::make_unique<guy>(FAMILY_SOLDIER);
    g->name = "Maximus";
    hero->set_owned_myguy(std::move(g));

    HeadlessTerminal term(24, 140);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());
    const std::string row = term.text_row(1);
    EXPECT_NE(row.find("1:CHARGE 2:BOOMERANG 3:WHIRLWIND"), std::string::npos)
        << "row 1 names the three SPEC keys; got: " << row;
    EXPECT_EQ(row.find("Sp:"), std::string::npos) << row;

    renderer.set_shift_layer(true);
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_NE(term.text_row(1).find("S1:DISARM S2:-- S3:--"), std::string::npos)
        << "the SHIFTER row; got: " << term.text_row(1);

    renderer.set_shift_layer(false);
    hero->set_family(static_cast<std::uint8_t>(FAMILY_MAGE));
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_NE(term.text_row(1).find("2:WARP SPACE 3:FREEZE TIM"), std::string::npos)
        << "a name past 10 glyphs is cut; got: " << term.text_row(1);
    EXPECT_EQ(term.text_row(1).find("FREEZE TIME"), std::string::npos)
        << "the 11-glyph name is not shown whole; got: " << term.text_row(1);

    hero->set_family(static_cast<std::uint8_t>(127));
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_EQ(term.text_row(1).find("1:"), std::string::npos)
        << "nothing on any key: no key list; got: " << term.text_row(1);
}

// A level exit (Order::Treasure / FAMILY_EXIT) renders as '>' so the player can
// see where to leave once one exists.
TEST(CursesRenderer, exit_object_renders_as_marker)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    hero->set_user(0);
    hw.add_entity(Order::Treasure, FAMILY_EXIT, 12, 10, 0); // exit two tiles east

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());

    EXPECT_GT(count_in_viewport(term, U'>'), 0)
        << "the level exit renders as '>'\n" << term.dump();
}

// Effects (Order::FX in fxlist) are drawn — the boomerang the user fired must be
// visible. The renderer previously skipped fxlist entirely.
TEST(CursesRenderer, effect_in_fxlist_renders)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    hero->set_user(0);
    hw.add_effect(FAMILY_BOOMERANG, 12, 10); // a boomerang two tiles east

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());

    EXPECT_GT(count_in_viewport(term, U'%'), 0)
        << "the boomerang ('%') in fxlist must render\n" << term.dump();
}

// --- Tiles ---------------------------------------------------------------

TEST(CursesRenderer, viewport_fills_with_tile_glyphs)
{
    HandWorld hw(8, 8);
    HeadlessTerminal term(20, 30);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), /*followed_id=*/0);

    // An all-grass 8x8 map centered in a wider viewport: grass '.' in the middle,
    // a border '▓' in the off-grid margins (the renderer no longer paints
    // out-of-range tiles as grass — that hid the arena edge).
    EXPECT_GT(count_in_viewport(term, U'.'), 0) << "grass tiles should render";
    EXPECT_GT(term.count_char(U'▓'), 0) << "off-grid margin draws the border";
    // The viewport center is the map middle (an in-grid grass tile); the far-left
    // column is off-grid and draws the border.
    EXPECT_EQ(term.char_at(8, 15), U'.') << "viewport center is in-grid grass";
    EXPECT_EQ(term.char_at(8, 0), U'▓') << "left margin is the off-grid border";
}

TEST(CursesRenderer, painted_water_and_wall_tiles_show_their_glyphs)
{
    // Center the followed avatar so we know where the camera sits, then paint
    // distinctive tiles next to it and read them back at the expected cells.
    HandWorld hw(20, 20);
    hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    walker* hero = hw.world().oblist.front().get();
    const std::uint32_t id = hero->entity_id();

    hw.paint(11, 10, PIX_WATER1); // one tile right of the hero
    hw.paint(10, 9, PIX_WALL2);   // one tile above the hero

    HeadlessTerminal term(21, 41);
    term.set_unicode(false); // assert the ASCII glyphs
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    // The hero's tile maps to the viewport center. Viewport spans rows 2..14
    // (HUD=2, log=6, height=21-8=13), cols 0..40.
    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'~') << "water to the right";
    EXPECT_EQ(term.char_at(center_row - 1, center_col), U'#') << "wall above";
}

TEST(CursesRenderer, zstair_tiles_render_with_direction_glyphs)
{
    // B1: Z-stairs must read as '<' (up) / '>' (down) — the genre-only 'H'
    // hid which way the stairs went.
    HandWorld hw(20, 20);
    hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    walker* hero = hw.world().oblist.front().get();
    const std::uint32_t id = hero->entity_id();

    hw.paint(11, 10, PIX_ZSTAIR_UP);   // one tile right of the hero
    hw.paint(9, 10, PIX_ZSTAIR_DOWN);  // one tile left of the hero

    HeadlessTerminal term(21, 41);
    term.set_unicode(false); // assert the ASCII glyphs
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'<')
        << "up-stair to the right renders '<'";
    EXPECT_EQ(term.char_at(center_row, center_col - 1), U'>')
        << "down-stair to the left renders '>'";
}

// In a mission the client draws the level that holds the followed character:
// its tiles and its walkers, not the entry level's. The label counts the
// levels of its stack from the bottom; the title stays the mission's.
TEST(CursesRenderer, draws_the_level_of_the_followed_character_in_a_mission)
{
    HandWorld hw(20, 20);
    hw.world().title = "Keep";
    hw.world().id = 5;
    hw.add_creature(11, 10, FAMILY_ARCHER, /*team*/ 1);  // in the entry level

    auto made = std::make_unique<GameWorld>(1);
    auto* cells = new unsigned char[20 * 20];
    std::fill(cells, cells + 20 * 20, static_cast<unsigned char>(PIX_WATER1));
    made->grid = PixieData(1, 20, 20, cells);
    made->mysmoother.set_target(made->grid);
    made->pixmaxx = 20 * GRID_SIZE;
    made->pixmaxy = 20 * GRID_SIZE;
    made->id = 6;
    GameWorld* const cellar = og::mission::make_root(hw.world()).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);
    hw.world().below_link = GameWorld::StackLink{6, 0, 0};
    cellar->above_link = GameWorld::StackLink{5, 0, 0};
    walker* const hero = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, hero);
    hero->set_order(Order::Living);
    hero->set_family(static_cast<std::uint8_t>(FAMILY_SOLDIER));
    hero->setxy(10 * GRID_SIZE, 10 * GRID_SIZE);
    hero->set_team_num(0);

    HeadlessTerminal term(21, 60);
    term.set_unicode(false);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 60 / 2;
    EXPECT_EQ(U'@', term.char_at(center_row, center_col)) << "the followed character";
    EXPECT_EQ(U'~', term.char_at(center_row, center_col + 1))
        << "the cellar's water, not the entry level's archer on grass";
    EXPECT_NE(term.text_row(0).find("Keep"), std::string::npos) << term.text_row(0);
    EXPECT_NE(term.text_row(1).find("FLR: 1/2"), std::string::npos) << term.text_row(1);
}


// Tile layering: cells with a decor byte render the decor glyph over the base
// tile when the decor defines one (torch/boulder cells were genre-UNKNOWN
// blanks as legacy combined tiles); ground litter like pebbles inherits the
// base glyph so the ground still reads as ground.
TEST(CursesRenderer, decor_overrides_base_tile_glyphs)
{
    HandWorld hw(20, 20);
    hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    walker* hero = hw.world().oblist.front().get();
    const std::uint32_t id = hero->entity_id();

    hw.paint(11, 10, PIX_WALLSIDE_C);        // torch base: brick wallside
    hw.paint_decor(11, 10, DECOR_TORCH1);    // right of the hero: '!'
    hw.paint_decor(9, 10, DECOR_BOULDER_2);  // left of the hero: 'o' on grass
    hw.paint_decor(10, 9, DECOR_PEBBLES);    // above: inherits grass '.'

    HeadlessTerminal term(21, 41);
    term.set_unicode(false); // assert the ASCII glyphs
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'!')
        << "torch decor overrides the wallside base\n" << term.dump();
    EXPECT_EQ(term.char_at(center_row, center_col - 1), U'o')
        << "boulder decor overrides the grass base";
    EXPECT_EQ(term.char_at(center_row - 1, center_col), U'.')
        << "pebbles inherit the grass base glyph";
}

// A world with no decor plane renders exactly as before the tile-layering
// feature (the decor consult is gated on plane validity).
TEST(CursesRenderer, no_decor_plane_renders_identically)
{
    HandWorld with(20, 20), without(20, 20);
    with.add_creature(10, 10, FAMILY_SOLDIER, 0);
    without.add_creature(10, 10, FAMILY_SOLDIER, 0);
    const std::uint32_t id_with = with.world().oblist.front()->entity_id();
    const std::uint32_t id_without = without.world().oblist.front()->entity_id();

    // Allocate a plane on one world but leave it all-zero: still identical
    // (DECOR_NONE never overrides).
    with.paint_decor(0, 0, DECOR_NONE);
    ASSERT_TRUE(with.world().decor.valid());
    ASSERT_FALSE(without.world().decor.valid());

    HeadlessTerminal ta(21, 41), tb(21, 41);
    CursesRenderer ra, rb;
    ra.draw(ta, with.world(), id_with);
    rb.draw(tb, without.world(), id_without);
    EXPECT_EQ(ta.dump(), tb.dump())
        << "an all-zero decor plane must not change a single cell";
}

TEST(CursesRenderer, ascii_fallback_downgrades_unicode_tiles)
{
    HandWorld hw(12, 12);
    hw.add_creature(6, 6, FAMILY_SOLDIER, 0);
    walker* hero = hw.world().oblist.front().get();
    const std::uint32_t id = hero->entity_id();
    hw.paint(7, 6, PIX_WATER1);

    HeadlessTerminal term(20, 30);
    term.set_unicode(false); // terminal cannot render wide glyphs

    CursesRenderer renderer; // options default allow_unicode=true
    renderer.draw(term, hw.world(), id);

    // With unicode off, water must be the ASCII '~', never the Unicode '≈'.
    EXPECT_GT(term.count_char(U'~'), 0) << "ASCII water present";
    EXPECT_EQ(term.count_char(U'≈'), 0) << "no Unicode water when unsupported";
}

TEST(CursesRenderer, option_can_force_ascii_even_on_unicode_terminal)
{
    HandWorld hw(12, 12);
    hw.add_creature(6, 6, FAMILY_SOLDIER, 0);
    walker* hero = hw.world().oblist.front().get();
    const std::uint32_t id = hero->entity_id();
    hw.paint(7, 6, PIX_WATER1);

    HeadlessTerminal term(20, 30); // unicode-capable by default
    CursesRenderer renderer(CursesRenderer::Options{/*unicode=*/false, true, 6});
    renderer.draw(term, hw.world(), id);

    EXPECT_GT(term.count_char(U'~'), 0);
    EXPECT_EQ(term.count_char(U'≈'), 0);
}

// --- Entities ------------------------------------------------------------

TEST(CursesRenderer, creature_renders_family_glyph_at_relative_cell)
{
    // Hero at tile (10,10) is the camera center. A thief two tiles right and one
    // tile down should land at center+(2 cols, 1 row) with the 't' glyph.
    HandWorld hw(24, 24);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();
    hw.add_creature(12, 11, FAMILY_THIEF, /*team*/ 1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row + 1, center_col + 2), U't')
        << "thief glyph at the expected offset from the hero";
    // Enemy team 1 -> green; not bold (only my_team==0 creatures are bold).
    const Cell& c = term.cell_at(center_row + 1, center_col + 2);
    EXPECT_EQ(c.fg, Color::Green);
    EXPECT_FALSE(c.bold);
}

TEST(CursesRenderer, followed_avatar_renders_as_at_sign_bold)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_MAGE, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    const Cell& c = term.cell_at(center_row, center_col);
    EXPECT_EQ(c.ch, U'@') << "followed avatar is '@' regardless of family";
    EXPECT_TRUE(c.bold);
    EXPECT_EQ(c.fg, Color::Red) << "team 0 is red";
    EXPECT_EQ(term.count_char(U'@'), 1) << "exactly one avatar";
    EXPECT_EQ(term.count_char(U'm'), 0) << "the mage glyph is replaced by '@'";
}

TEST(CursesRenderer, entities_overwrite_tiles)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    // Paint water under a second creature; the creature glyph must win.
    hw.paint(9, 8, PIX_WATER1);
    hw.add_creature(9, 8, FAMILY_ORC, /*team*/ 1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'o')
        << "entity overlay beats the terrain tile beneath it";
}

TEST(CursesRenderer, dead_entities_are_skipped)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    walker* corpse = hw.add_creature(10, 8, FAMILY_ORC, 1);
    corpse->set_dead(1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    EXPECT_EQ(count_in_viewport(term, U'o'), 0) << "dead orc must not be drawn";
}

TEST(CursesRenderer, invisible_entities_are_skipped_but_avatar_is_not)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    hero->set_invisibility_left(50); // invisible, but it's us

    walker* ghost = hw.add_creature(10, 8, FAMILY_GHOST, 1);
    ghost->set_invisibility_left(50);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    EXPECT_EQ(term.count_char(U'@'), 1)
        << "the followed avatar is always visible, even when invisible";
    EXPECT_EQ(term.count_char(U'g'), 0)
        << "an invisible enemy is hidden";
}

// A hidden walker (a dug-in skeleton, a ghost riding its host) shows only to
// its own team: my team is world.my_team (0 here).
TEST(CursesRenderer, hidden_entities_are_glyphed_only_for_my_team)
{
    HandWorld hw(16, 16);
    hw.world().my_team = 0;
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    walker* mine = hw.add_creature(10, 8, FAMILY_SKELETON, 0);
    walker* theirs = hw.add_creature(6, 8, FAMILY_ORC, 1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);
    ASSERT_EQ(count_in_viewport(term, U'k'), 1) << term.dump();
    ASSERT_EQ(count_in_viewport(term, U'o'), 1) << term.dump();

    // The flag only (these hand-built walkers are in no collision map).
    mine->set_kit_state(KIT_HIDDEN);
    theirs->set_kit_state(KIT_HIDDEN);
    renderer.draw(term, hw.world(), id);
    EXPECT_EQ(count_in_viewport(term, U'k'), 1)
        << "my team's hidden skeleton still shows\n" << term.dump();
    EXPECT_EQ(count_in_viewport(term, U'o'), 0)
        << "the other team's hidden orc does not\n" << term.dump();

    // The followed walker always shows, hidden or not, whatever its team.
    renderer.draw(term, hw.world(), theirs->entity_id());
    EXPECT_EQ(term.count_char(U'@'), 1)
        << "a followed hidden walker is still '@'\n" << term.dump();
}

// An invisible non-living thing of my own team (a mine I laid) keeps its
// glyph; one of another team stays hidden; an invisible creature stays
// hidden even on my team (the thief's cloak is unchanged).
TEST(CursesRenderer, own_team_invisible_fx_show_a_glyph)
{
    HandWorld hw(20, 20);
    hw.world().my_team = 0;
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    walker* ours = hw.add_effect(FAMILY_BOOMERANG, 12, 10);
    walker* theirs = hw.add_effect(FAMILY_BOOMERANG, 8, 10);
    walker* cloaked_ally = hw.add_creature(10, 12, FAMILY_THIEF, 0);
    ASSERT_NE(ours, nullptr);
    ASSERT_NE(theirs, nullptr);
    ASSERT_NE(cloaked_ally, nullptr);
    ours->set_team_num(0);
    theirs->set_team_num(1);

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);
    ASSERT_EQ(count_in_viewport(term, U'%'), 2) << term.dump();
    const int thieves = count_in_viewport(term, U't');
    ASSERT_EQ(thieves, 1) << term.dump();

    ours->set_invisibility_left(20);
    theirs->set_invisibility_left(20);
    cloaked_ally->set_invisibility_left(50);
    renderer.draw(term, hw.world(), id);
    EXPECT_EQ(count_in_viewport(term, U'%'), 1)
        << "my own invisible effect shows, the other team's does not\n"
        << term.dump();
    EXPECT_EQ(count_in_viewport(term, U't'), 0)
        << "a cloaked thief vanishes even for its own team, as before\n"
        << term.dump();
}

TEST(CursesRenderer, entities_outside_the_viewport_are_clipped)
{
    HandWorld hw(60, 60);
    walker* hero = hw.add_creature(30, 30, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    // Far away, well outside any reasonable viewport around the hero.
    hw.add_creature(58, 58, FAMILY_ORC, 1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    EXPECT_EQ(count_in_viewport(term, U'o'), 0) << "off-screen creature is not drawn";
    EXPECT_EQ(term.count_char(U'@'), 1) << "but the centered hero is";
}

TEST(CursesRenderer, weapons_are_drawn_over_oblist)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();

    // A flying rock one tile to the right. The hand-built factory makes bare
    // walkers, so stamp the order/family the production factory would apply.
    walker* rock = hw.world().add_weap_ob(Order::Weapon, FAMILY_ROCK);
    ASSERT_NE(rock, nullptr);
    rock->set_order(Order::Weapon);
    rock->set_family(static_cast<std::uint8_t>(FAMILY_ROCK));
    rock->setxy(static_cast<short>(9 * GRID_SIZE), static_cast<short>(8 * GRID_SIZE));

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'*') << "rock weapon glyph";
}

// Non-living entities (treasure, generators) render with their own glyphs at the
// correct camera-relative cells: an exit '>', a gold bar '$', and a tower
// generator 'T', each placed at a known offset from the followed hero.
TEST(CursesRenderer, treasure_and_generator_glyphs_render_in_viewport)
{
    HandWorld hw(24, 24);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();

    // Exit one tile right, gold bar two tiles right, tower one tile down.
    hw.add_entity(Order::Treasure, FAMILY_EXIT, 11, 10, /*team*/ 0);
    hw.add_entity(Order::Treasure, FAMILY_GOLD_BAR, 12, 10, /*team*/ 0);
    hw.add_entity(Order::Generator, FAMILY_TOWER, 10, 11, /*team*/ 1);

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    // Same camera math the creature test uses: HUD=2 top rows, log=6 bottom rows,
    // viewport centered on the hero's tile.
    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    EXPECT_EQ(term.char_at(center_row, center_col + 1), U'>')
        << "exit portal renders as '>'";
    EXPECT_EQ(term.char_at(center_row, center_col + 2), U'$')
        << "gold bar renders as '$'";
    EXPECT_EQ(term.char_at(center_row + 1, center_col), U'T')
        << "tower generator renders as 'T'";
}

// With color disabled at the terminal, every glyph is drawn with Color::Default
// (the terminal cannot color) while the characters themselves are unchanged.
TEST(CursesRenderer, no_color_terminal_renders_default_fg_but_keeps_glyphs)
{
    HandWorld hw(24, 24);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();
    hw.add_creature(12, 10, FAMILY_ORC, /*team*/ 1); // an enemy two tiles right

    HeadlessTerminal term(21, 41);
    term.set_color(false); // terminal has no color support
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    // The avatar cell: '@' glyph kept (bold preserved), but fg falls back to Default.
    const Cell& avatar = term.cell_at(center_row, center_col);
    EXPECT_EQ(avatar.ch, U'@') << "avatar glyph unchanged with color off";
    EXPECT_EQ(avatar.fg, Color::Default) << "no color -> Default fg on the avatar";

    // The enemy cell: 'o' glyph kept, fg Default (not the team-1 green).
    const Cell& enemy = term.cell_at(center_row, center_col + 2);
    EXPECT_EQ(enemy.ch, U'o') << "enemy glyph unchanged with color off";
    EXPECT_EQ(enemy.fg, Color::Default) << "no color -> Default fg on the enemy";
}

// Same expectation, but driven by the renderer option allow_color=false on an
// otherwise color-capable terminal (the other side of the color toggle).
TEST(CursesRenderer, option_can_force_no_color_even_on_color_terminal)
{
    HandWorld hw(24, 24);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();
    hw.add_creature(12, 10, FAMILY_ORC, /*team*/ 1);

    HeadlessTerminal term(21, 41); // color-capable by default
    CursesRenderer renderer(CursesRenderer::Options{/*unicode=*/true,
                                                    /*color=*/false, 6});
    renderer.draw(term, hw.world(), id);

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    const Cell& avatar = term.cell_at(center_row, center_col);
    EXPECT_EQ(avatar.ch, U'@');
    EXPECT_EQ(avatar.fg, Color::Default) << "allow_color=false -> Default fg";

    const Cell& enemy = term.cell_at(center_row, center_col + 2);
    EXPECT_EQ(enemy.ch, U'o');
    EXPECT_EQ(enemy.fg, Color::Default) << "allow_color=false -> Default fg";
}

// --- HUD -----------------------------------------------------------------

TEST(CursesRenderer, hud_shows_followed_name_hp_and_title)
{
    HandWorld hw(16, 16);
    hw.world().title = "Test Arena";
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();

    auto g = std::make_unique<guy>();
    g->name = "Conan";
    hero->set_owned_myguy(std::move(g));
    hero->stats()->set_hitpoints(42.0f);
    hero->stats()->set_max_hitpoints(80.0f);
    hero->stats()->set_level(3);

    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const std::string row0 = term.text_row(0);
    EXPECT_NE(row0.find("Conan"), std::string::npos) << "name on HUD line 0: " << row0;
    EXPECT_NE(row0.find("Test Arena"), std::string::npos)
        << "level title on HUD line 0: " << row0;

    const std::string row1 = term.text_row(1);
    EXPECT_NE(row1.find("HP 42/80"), std::string::npos) << "HP on HUD line 1: " << row1;
    EXPECT_NE(row1.find("Lv 3"), std::string::npos) << "level on HUD line 1: " << row1;
}

TEST(CursesRenderer, hud_uses_family_label_when_no_guy_name)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_ARCHER, 0);
    const std::uint32_t id = hero->entity_id();
    // No myguy: HUD should fall back to a family label.

    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const std::string row0 = term.text_row(0);
    EXPECT_NE(row0.find("ARCHER"), std::string::npos)
        << "family label when no guy name: " << row0;
}

TEST(CursesRenderer, hud_shows_team_score)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();
    hw.world().my_team = 0;
    hw.world().m_score[0] = 1234;

    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    const std::string row1 = term.text_row(1);
    EXPECT_NE(row1.find("1234"), std::string::npos)
        << "team score on HUD line 1: " << row1;
}

TEST(CursesRenderer, hud_shows_mp_only_when_present)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_MAGE, 0);
    const std::uint32_t id = hero->entity_id();
    hero->stats()->set_hitpoints(30.0f);
    hero->stats()->set_max_hitpoints(30.0f);
    hero->stats()->set_magicpoints(15.0f);
    hero->stats()->set_max_magicpoints(40.0f);

    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id);

    EXPECT_NE(term.text_row(1).find("MP 15/40"), std::string::npos)
        << "mage shows MP: " << term.text_row(1);
}

TEST(CursesRenderer, hud_with_no_followed_entity_says_spectating)
{
    HandWorld hw(16, 16);
    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), /*followed_id=*/0);

    EXPECT_NE(term.text_row(0).find("spectating"), std::string::npos)
        << "no avatar -> spectating banner: " << term.text_row(0);
}

// A NON-ZERO followed id whose entity has been removed (the player's avatar died
// and was reaped) must fall back to spectator mode: the HUD shows "(spectating)"
// and the camera recenters on the map middle. This is distinct from the
// followed_id==0 case above, which takes a special-cased early branch — here a
// real, plausible id simply no longer resolves in the oblist.
TEST(CursesRenderer, dead_or_removed_avatar_falls_back_to_spectator)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(2, 2, FAMILY_SOLDIER, /*team*/ 0);
    const std::uint32_t id = hero->entity_id();
    ASSERT_NE(id, 0u);
    // A bystander elsewhere so the world is not empty after the avatar is reaped.
    hw.add_creature(13, 13, FAMILY_ORC, /*team*/ 1);

    // Reap the avatar: remove_ob erases it from the oblist and the id index, so
    // the renderer's followed-id lookup now misses for a still-non-zero id.
    ASSERT_EQ(hw.world().remove_ob(hero), 1);
    ASSERT_EQ(hw.world().find_by_id(id), nullptr) << "the avatar id no longer resolves";

    HeadlessTerminal term(21, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), id); // non-zero, but absent

    EXPECT_NE(term.text_row(0).find("spectating"), std::string::npos)
        << "an unresolved avatar id -> spectating banner: " << term.text_row(0);
    EXPECT_EQ(term.count_char(U'@'), 0)
        << "no avatar glyph when the followed id does not resolve";

    // Camera recentered on the map middle (tile (8,8) of a 16x16 all-grass map):
    // the viewport-center cell is grass, not a clipped/blank edge.
    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 60 / 2;
    EXPECT_EQ(term.char_at(center_row, center_col), U'.')
        << "spectator camera centers on the (grass) map middle";
}

// --- Message log ---------------------------------------------------------

TEST(CursesRenderer, message_log_renders_recent_lines)
{
    HandWorld hw(16, 16);
    HeadlessTerminal term(21, 40);
    CursesRenderer renderer(CursesRenderer::Options{true, true, /*max_log_lines=*/4});
    renderer.log_message("first event");
    renderer.log_message("second event");
    renderer.draw(term, hw.world(), 0);

    // Log occupies the last 4 rows (17..20). The two messages appear there.
    bool found_first = false;
    bool found_second = false;
    for (int r = 0; r < term.rows(); ++r) {
        const std::string row = term.text_row(r);
        if (row.find("first event") != std::string::npos) found_first = true;
        if (row.find("second event") != std::string::npos) found_second = true;
    }
    EXPECT_TRUE(found_first) << "log line 'first event' should render";
    EXPECT_TRUE(found_second) << "log line 'second event' should render";
}

TEST(CursesRenderer, message_log_shows_only_the_newest_lines_that_fit)
{
    HandWorld hw(16, 16);
    // Log region capped to 2 rows even though more lines are buffered.
    HeadlessTerminal term(21, 40);
    CursesRenderer renderer(CursesRenderer::Options{true, true, /*max_log_lines=*/2});
    renderer.log_message("oldest");
    renderer.log_message("middle");
    renderer.log_message("newest");
    renderer.draw(term, hw.world(), 0);

    bool found_oldest = false;
    bool found_newest = false;
    for (int r = 0; r < term.rows(); ++r) {
        const std::string row = term.text_row(r);
        if (row.find("oldest") != std::string::npos) found_oldest = true;
        if (row.find("newest") != std::string::npos) found_newest = true;
    }
    EXPECT_FALSE(found_oldest) << "the oldest line is trimmed past capacity";
    EXPECT_TRUE(found_newest) << "the newest line is always shown";

    HeadlessTerminal narrow(10, 5);
    CursesRenderer clipped(
        CursesRenderer::Options{true, true, /*max_log_lines=*/1});
    clipped.log_message("123456789");
    clipped.draw(narrow, hw.world(), 0);
    EXPECT_EQ("12345", narrow.text_row(narrow.rows() - 1));
}

// --- Robustness ----------------------------------------------------------

TEST(CursesRenderer, tiny_terminal_does_not_crash_or_overflow)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();

    // A handful of degenerate sizes. The renderer must not divide by zero or
    // produce negative loop bounds; HeadlessTerminal::put() drops any stray
    // out-of-bounds write, so a clean present() confirms it stayed alive.
    for (auto dims : {std::pair<int, int>{1, 1}, {2, 3}, {3, 2}, {1, 40}, {40, 1}}) {
        HeadlessTerminal term(dims.first, dims.second);
        CursesRenderer renderer;
        renderer.draw(term, hw.world(), id); // must not crash
        EXPECT_EQ(term.present_count(), 1);
    }
}

TEST(CursesRenderer, zero_log_lines_gives_all_space_to_viewport)
{
    HandWorld hw(16, 16);
    walker* hero = hw.add_creature(8, 8, FAMILY_SOLDIER, 0);
    const std::uint32_t id = hero->entity_id();

    HeadlessTerminal term(10, 20);
    CursesRenderer renderer(CursesRenderer::Options{true, true, /*max_log_lines=*/0});
    renderer.draw(term, hw.world(), id);

    // 10x20 terminal: hud=2, log=0, so the viewport owns rows 2..9 (height 8,
    // width 20). Centering on tile (8,8) gives cam=(8-10, 8-4)=(-2,4), so the
    // avatar lands at row 2+(8-4)=6, col 8-(-2)=10, and the bottom row 9 is
    // viewport tile (8,11) — inside the 16x16 grass grid. With the option
    // ignored (log_rows=6, height=2) the avatar would sit at row 3 and row 9
    // would be blank log space.
    EXPECT_EQ(term.count_char(U'@'), 1);
    EXPECT_EQ(U'@', term.char_at(6, 10))
        << "the enlarged viewport recenters the followed walker; got:\n"
        << term.dump();
    EXPECT_EQ(U'.', term.char_at(term.rows() - 1, 10))
        << "the last row belongs to the viewport, not to a reserved log; got:\n"
        << term.dump();
}

// --- Integration smoke test: real level 1 -------------------------------

TEST(CursesRenderer, renders_real_level_one_without_crashing)
{
    og::sim::SimEventLog events;
    LevelRuntimeData level(1, /*headless=*/true, &headless_level_data_hooks());
    GameWorld& world = level.world();
    SaveData save;
    save.scen_num = 1;
    save.numplayers = 1;
    level.set_sim_context(&save, &events, &cfg);
    ASSERT_TRUE(level.load()) << "level 1 should load headlessly";

    // Spawn one player-controlled hero and follow it.
    walker* hero = level.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(hero, nullptr);
    hero->setxy(static_cast<short>(5 * GRID_SIZE), static_cast<short>(5 * GRID_SIZE));
    hero->set_team_num(0);
    hero->set_user(0);
    auto g = std::make_unique<guy>();
    g->name = "Hero";
    hero->set_owned_myguy(std::move(g));
    world.my_team = 0;

    HeadlessTerminal term(24, 80);
    CursesRenderer renderer;
    renderer.draw(term, world, hero->entity_id());

    EXPECT_EQ(term.present_count(), 1);
    EXPECT_EQ(term.count_char(U'@'), 1) << "the followed hero is on screen";
    EXPECT_NE(term.text_row(0).find("Hero"), std::string::npos)
        << "HUD names the hero: " << term.text_row(0);

    level.delete_objects();
}

// Feature B: the status line (row 1) appends the shared floor_hud_label after
// the Lv field — empty on single-floor levels (no "FLR" anywhere), "FLR: f/n"
// on multifloor. Tower relabeling flows through the same shared helper, so
// this surface needs no tower-specific test.
TEST(CursesRenderer, hud_line1_shows_floor_on_multifloor)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);

    // Single-floor: no floor field on the status line.
    {
        HeadlessTerminal term(24, 60);
        CursesRenderer renderer;
        renderer.draw(term, hw.world(), hero->entity_id());
        EXPECT_EQ(term.text_row(1).find("FLR"), std::string::npos)
            << "single-floor row1 must not carry a floor field; got: "
            << term.text_row(1);
    }

    // Three stacked stories, hero on the middle one: "FLR: 2/3".
    GameWorld& w = hw.world();
    w.set_floor_count(3);
    {
        // Give the hero's floor a real grid + smoother target so the tile
        // pass renders (the HUD is what we assert on).
        const int gw = w.grid.w;
        const int gh = w.grid.h;
        auto* cells = new unsigned char[static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh)];
        for (int i = 0; i < gw * gh; ++i)
            cells[i] = PIX_GRASS1;
        w.grid_for_floor(1) = PixieData(1, static_cast<unsigned char>(gw),
                                        static_cast<unsigned char>(gh), cells);
        w.smoother_for_floor(1).set_target(w.grid_for_floor(1));
    }
    hero->set_floor(1);
    walker* other_floor = hw.add_creature(10, 10, FAMILY_ORC, 1);
    ASSERT_NE(nullptr, other_floor);
    other_floor->set_floor(0);

    HeadlessTerminal term(24, 60);
    CursesRenderer renderer;
    renderer.draw(term, hw.world(), hero->entity_id());
    EXPECT_NE(term.text_row(1).find("FLR: 2/3"), std::string::npos)
        << "row 1 shows the shared floor label; got: " << term.text_row(1);
    EXPECT_EQ(0, count_in_viewport(term, U'o'))
        << "entities on a different floor stay out of the viewport";
}

// --- Scripted-mode (TYPE_SCRIPTED) HUD + beacons -------------------------

// The mode group on HUD row 1: mode name + every non-empty ModeState HUD
// line + the followed walker's respawn seconds, gated on the ACTIVE mode.
TEST(CursesRenderer, scripted_mode_hud_shows_name_lines_and_respawn)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);

    GameWorld& world = hw.world();
    world.type |= GameWorld::TYPE_SCRIPTED;
    world.mode.active = true;
    std::strncpy(world.mode.name.data(), "MUTANT",
                 world.mode.name.size() - 1);
    world.mode.hud[0].team = 1;
    std::strncpy(world.mode.hud[0].text.data(), "FRAGS 3:1",
                 world.mode.hud[0].text.size() - 1);

    og::sim::RespawnEntry entry;
    entry.kind = 0;
    // 5.42 s at 12 Hz: 5 to the nearest second (rounding up read 6).
    entry.ticks_left = 65;
    entry.walker_entity_id = hero->entity_id();
    world.respawn.respawn_queue.push_back(entry);

    HeadlessTerminal term(24, 80);
    CursesRenderer renderer;
    renderer.draw(term, world, hero->entity_id());
    const std::string row1 = term.text_row(1);
    EXPECT_NE(row1.find("MUTANT"), std::string::npos)
        << "row 1 shows the mode name; got: " << row1;
    EXPECT_NE(row1.find("FRAGS 3:1"), std::string::npos)
        << "row 1 shows the non-empty HUD line; got: " << row1;
    EXPECT_NE(row1.find("RESPAWN 5"), std::string::npos)
        << "row 1 shows the followed walker's respawn seconds; got: " << row1;

    // Empty HUD slots contribute nothing (no stray separators), and the
    // whole group is gated on mode.active.
    world.mode.active = false;
    renderer.draw(term, world, hero->entity_id());
    const std::string inactive_row1 = term.text_row(1);
    EXPECT_EQ(inactive_row1.find("MUTANT"), std::string::npos)
        << "an inactive mode draws no group; got: " << inactive_row1;
    EXPECT_EQ(inactive_row1.find("RESPAWN"), std::string::npos);
}

// Consistency with the condensed SDL mode row. Both clients put the whole
// ModeState HUD on ONE line, but the SDL row draws each slot in its team's
// color ramp and therefore drops the leading team color word as duplication.
// This row is monochrome, so that word is the only thing naming the team and
// must survive verbatim — including for a slot whose team byte is set.
TEST(CursesRenderer, scripted_mode_hud_keeps_team_words_on_its_one_line)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);

    GameWorld& world = hw.world();
    world.type |= GameWorld::TYPE_SCRIPTED;
    world.mode.active = true;
    world.mode.hud[0].team = 0;
    std::strncpy(world.mode.hud[0].text.data(), "RED 12",
                 world.mode.hud[0].text.size() - 1);
    world.mode.hud[1].team = 2;
    std::strncpy(world.mode.hud[1].text.data(), "BLUE 9",
                 world.mode.hud[1].text.size() - 1);

    HeadlessTerminal term(24, 80);
    CursesRenderer renderer;
    renderer.draw(term, world, hero->entity_id());

    const std::string row1 = term.text_row(1);
    EXPECT_NE(row1.find("RED 12"), std::string::npos)
        << "a monochrome row keeps the team word; got: " << row1;
    EXPECT_NE(row1.find("BLUE 9"), std::string::npos)
        << "for every teamed slot; got: " << row1;

    // Still one line: nothing from the mode group reaches row 2.
    const std::string row2 = term.text_row(2);
    EXPECT_EQ(row2.find("RED 12"), std::string::npos)
        << "the mode group stays on HUD row 1; got: " << row2;
    EXPECT_EQ(row2.find("BLUE 9"), std::string::npos);

    // Both slots on the same row, in slot-index order.
    const std::size_t red = row1.find("RED 12");
    const std::size_t blue = row1.find("BLUE 9");
    ASSERT_NE(red, std::string::npos);
    ASSERT_NE(blue, std::string::npos);
    EXPECT_LT(red, blue) << "slots join in index order; got: " << row1;
}

// A beacon entity's glyph renders bold (og.set_beacon -> terminal highlight);
// clearing the slot restores the plain glyph.
TEST(CursesRenderer, mode_beacon_entity_glyph_renders_bold)
{
    HandWorld hw(24, 24);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    walker* thief = hw.add_creature(12, 11, FAMILY_THIEF, 1);
    ASSERT_NE(nullptr, hero);
    ASSERT_NE(nullptr, thief);

    GameWorld& world = hw.world();
    world.type |= GameWorld::TYPE_SCRIPTED;
    world.mode.active = true;
    world.mode.beacons[0].entity_id =
        static_cast<std::int32_t>(thief->entity_id());
    world.mode.beacons[0].team = 1;

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    renderer.draw(term, world, hero->entity_id());

    const int vp_top = 2;
    const int vp_h = 21 - 2 - 6;
    const int center_row = vp_top + vp_h / 2;
    const int center_col = 41 / 2;

    {
        const Cell& c = term.cell_at(center_row + 1, center_col + 2);
        EXPECT_EQ(c.ch, U't') << "the beacon target keeps its family glyph";
        EXPECT_TRUE(c.bold) << "a beacon entity renders bold";
    }

    world.mode.beacons[0].entity_id = 0;
    renderer.draw(term, world, hero->entity_id());
    {
        const Cell& c = term.cell_at(center_row + 1, center_col + 2);
        EXPECT_EQ(c.ch, U't');
        EXPECT_FALSE(c.bold) << "clearing the slot restores the plain glyph";
    }
}

// The staged-preview band guard: a zero-area band draws nothing at all,
// while the same call with a real area fills its rows (the degenerate
// geometry a resizing terminal can hand the lobby preview).
TEST(CursesRenderer, draw_preview_refuses_zero_area_bands)
{
    HandWorld hw(8, 8);
    HeadlessTerminal term(20, 30);
    CursesRenderer renderer;

    renderer.draw_preview(term, hw.world(), 0, 0, /*height=*/0, /*width=*/30);
    renderer.draw_preview(term, hw.world(), 0, 0, /*height=*/10, /*width=*/0);
    EXPECT_EQ(0, term.count_char(U'.'))
        << "a zero-area band must not draw any tile glyphs";
    EXPECT_EQ(0, term.count_char(U'▓'))
        << "a zero-area band must not draw the off-grid border either";

    renderer.draw_preview(term, hw.world(), 0, 0, /*height=*/10,
                          /*width=*/30);
    EXPECT_GT(term.count_char(U'.'), 0)
        << "the same call with real geometry must fill the band";
}

// #232: the frozen-time countdown is HUD state on both clients. The terminal
// twin reads world.enemy_freeze straight off the mirror, so a frozen level
// says how long the freeze has left without spending a feed line on it,
// in seconds: 42 ticks round to the nearest second, "TIME 4s".
TEST(CursesRenderer, freeze_countdown_shows_on_hud_row_one)
{
    HandWorld hw(20, 20);
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);

    GameWorld& world = hw.world();
    HeadlessTerminal term(24, 80);
    CursesRenderer renderer;

    world.enemy_freeze = 0;
    renderer.draw(term, world, hero->entity_id());
    EXPECT_EQ(term.text_row(1).find("TIME "), std::string::npos)
        << "no countdown field without an active freeze; got: "
        << term.text_row(1);

    world.enemy_freeze = 42;
    renderer.draw(term, world, hero->entity_id());
    EXPECT_NE(term.text_row(1).find("TIME 4s"), std::string::npos)
        << "row 1 shows the frozen-time countdown in seconds; got: "
        << term.text_row(1);
}

// The seat's own timed effect rides row 1 after TIME, from the shared
// countdown model, in seconds: "POSSESS 48s" for a seat in a possessed body
// with 580 ticks left (48.3 s, to the nearest second). With the setting off the kit's are not shown and the
// classic ones (a potion, the cloak) are.
//
// RED (run by hand): the seat_timer field removed from draw_hud -> row 1
// has no "POSSESS 48s".
TEST(CursesRenderer, hud_shows_the_seats_own_countdown)
{
    HandWorld hw(20, 20);
    walker* host = hw.add_creature(10, 10, FAMILY_ORC, 0);
    ASSERT_NE(nullptr, host);
    host->set_user(0);
    host->set_possess_link(777u);
    host->set_possess_ticks(580);

    GameWorld& world = hw.world();
    world.new_specials = 1;
    world.enemy_freeze = 42;
    HeadlessTerminal term(24, 80);
    CursesRenderer renderer;
    renderer.draw(term, world, host->entity_id());
    const std::string row = term.text_row(1);
    EXPECT_NE(row.find("TIME 4s  POSSESS 48s"), std::string::npos)
        << "row 1 shows the possession's seconds after TIME; got: " << row;

    world.new_specials = 0;
    renderer.draw(term, world, host->entity_id());
    EXPECT_EQ(term.text_row(1).find("POSSESS"), std::string::npos)
        << "a kit's possession is not shown with the setting off; got: "
        << term.text_row(1);

    // The classic timers show with the setting off: an invisible seat with
    // 120 ticks left reads 10s.
    // RED (run by hand): the classic offers dropped from seat_timer (the old
    // OFF return put back) -> row 1 has no "INVISIBLE 10s".
    host->set_possess_link(0u);
    host->set_possess_ticks(0);
    host->set_invisibility_left(120);
    renderer.draw(term, world, host->entity_id());
    EXPECT_NE(term.text_row(1).find("INVISIBLE 10s"), std::string::npos)
        << "a classic timer shows with the setting off; got: "
        << term.text_row(1);
}

// A possessed body twinkles in a terminal the only way a cell can: every
// other three-tick window it shows the riding ghost's glyph, bold, in the
// body's colours. The riding ghost itself is drawn by nobody (its own team
// included), so the body's cell is the only one that says "ghost".
//
// RED (run by hand): `world.tick_count_ % 6 >= 3` replaced by `false` ->
// tick 3 still shows 'o'. Second RED: the rider skip removed -> the hidden,
// linked ghost shows its own 'g' to its team two columns left.
TEST(CursesRenderer, possessed_host_alternates_with_the_ghost_glyph)
{
    HandWorld hw(24, 24);
    hw.world().my_team = 0;
    walker* hero = hw.add_creature(10, 10, FAMILY_SOLDIER, 0);
    walker* host = hw.add_creature(12, 10, FAMILY_ORC, 0);
    walker* rider = hw.add_creature(8, 10, FAMILY_GHOST, 0);
    ASSERT_TRUE(hero && host && rider);
    rider->set_kit_state(KIT_HIDDEN); // the flag only (no collision map here)
    rider->set_possess_link(host->entity_id());
    host->set_possess_link(rider->entity_id());

    HeadlessTerminal term(21, 41);
    CursesRenderer renderer;
    const int center_row = 2 + (21 - 2 - 6) / 2;
    const int center_col = 41 / 2;

    const auto host_cell = [&](std::uint32_t tick) {
        hw.world().tick_count_ = tick;
        renderer.draw(term, hw.world(), hero->entity_id());
        return term.cell_at(center_row, center_col + 2);
    };

    EXPECT_EQ(U'o', host_cell(0).ch) << term.dump();
    EXPECT_EQ(0, count_in_viewport(term, U'g'))
        << "the riding ghost is drawn by nobody\n" << term.dump();
    EXPECT_EQ(U'o', host_cell(2).ch);
    const Cell ghost_window = host_cell(3);
    EXPECT_EQ(U'g', ghost_window.ch) << term.dump();
    EXPECT_TRUE(ghost_window.bold);
    EXPECT_EQ(Color::Red, ghost_window.fg) << "in the body's team colour";
    EXPECT_EQ(1, count_in_viewport(term, U'g'))
        << "one 'g', on the body's cell\n" << term.dump();
    EXPECT_EQ(U'g', host_cell(5).ch);
    EXPECT_EQ(U'o', host_cell(6).ch) << "and back";

    // A body whose rider is gone from the world shows its own glyph only.
    host->set_possess_link(999999u);
    EXPECT_EQ(U'o', host_cell(3).ch);
}
