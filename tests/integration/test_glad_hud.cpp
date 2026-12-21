#include <openglad/gameplay/guy.h>
#include <openglad/interface/guy_create.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/og_file.h>
#include <openglad/interface/ability_icons.h>
#include <openglad/interface/belt_touch.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/families/classpack_data.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/resources/packs.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/render/radar.h>
#include <openglad/interface/game_context.h>
#include <openglad/core/irandom.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/kit_state.h>
#include <openglad/gameplay/timed_effects.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/legacy/base.h>
#include <openglad/core/test_trace.h>
#include <openglad/platform/game_loop.h>
#include <openglad/platform/video_sdl.h>
#include <openglad/interface/input.h>
#include <openglad/interface/input_hardware_state.h>
#include <openglad/platform/sai2x.h>
#include "test_ability_select_scope.h"
#include "test_physical_frame.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <system_error>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <utility>

// myscreen is now a macro defined in base.h (via game_session.h)

// From glad.cpp
short remaining_foes(screen* scr, walker* myguy);
short remaining_team(screen* scr, char myteam);
void draw_radar_gems(screen* scr);
void draw_gem(short x, short y, short color, screen* scr);
void new_draw_value_bar(Sint32 left, Sint32 top, walker* control, short mode, screen* scr);
void draw_percentage_bar(Sint32 left, Sint32 top, unsigned char somecolor, short somelength, screen* scr);
short score_panel(screen* scr);
short score_panel(screen* scr, short do_it);
short new_score_panel(screen* scr, short do_it);
// From score_panel.cpp (B5). pending = dormant delayed-spawn hostiles
// (alive, so subtractable from remaining_foes); pending_respawn = hostile
// classic-respawn queue entries (corpses, display-only); counts_down = there
// is a countdown (a waiting foe in a level that sleeps gives none).
void pending_hostile_wave_counts(const GameWorld& world, walker* viewer,
                                 short& pending, short& pending_respawn,
                                 std::uint32_t& next_wake_ticks,
                                 bool& counts_down);
// From score_panel.cpp: forced-flee (scared) countdown source.
int hud_scared_flee_ticks(walker* viewer);

static bool control_pointer_is_live(LevelRuntimeData& level_data, const walker* candidate)
{
    if (candidate == nullptr)
        return false;

    const auto in_list = [candidate](const std::list<std::unique_ptr<walker>>& list) {
        for (const auto& entry : list)
        {
            if (entry.get() == candidate)
                return true;
        }
        return false;
    };

    return in_list(level_data.world().oblist)
        || in_list(level_data.world().fxlist)
        || in_list(level_data.world().weaplist);
}

static std::unique_ptr<walker> make_player(unsigned char team)
{
    guy g(FAMILY_SOLDIER);
    g.teamnum = team;
    g.upgrade_to_level(3, true);
    auto w = guy_create_walker_owned(g, og::runtime::current_session->myscreen_);
    if (!w)
        return nullptr;
    w->set_team_num(team);
    w->set_dead(0);
    w->set_user(0);
    w->setxy(100, 100);
    return w;
}

static std::unique_ptr<walker> make_living(unsigned char family, unsigned char team)
{
    loader* l = og::runtime::current_session->myscreen_->myloader;
    if (!l)
        return nullptr;
    auto w = l->create_walker_owned(Order::Living, family);
    if (!w)
        return nullptr;
    w->set_team_num(team);
    w->set_dead(0);
    w->set_user(-1);
    w->setxy(120, 100);
    return w;
}

// get_pixel's index read-back returns the FIRST palette index matching the
// pixel's RGB, so any index whose RGB duplicates an earlier entry (the grey
// ramp does) reads back as that earlier alias. Canonicalize expectations the
// same way before comparing against captured frames.
static unsigned char canonical_palette_index(unsigned char color)
{
    int r = 0, g = 0, b = 0;
    query_palette_reg(color, &r, &g, &b);
    for (int i = 0; i < 256; ++i)
    {
        int tr = 0, tg = 0, tb = 0;
        query_palette_reg(static_cast<unsigned char>(i), &tr, &tg, &tb);
        if (r == tr && g == tg && b == tb)
            return static_cast<unsigned char>(i);
    }
    return color;
}

static std::array<unsigned char, 64000> capture_rendered_frame(screen& scr)
{
    std::array<unsigned char, 64000> frame{};
    for (int y = 0; y < 200; ++y)
    {
        for (int x = 0; x < 320; ++x)
        {
            int color_index = 0;
            scr.get_pixel(x, y, &color_index);
            frame[static_cast<std::size_t>(y * 320 + x)] =
                static_cast<unsigned char>(color_index);
        }
    }
    return frame;
}

// Optional visual still for review: a P6 PPM of the whole classic frame,
// written only when OG_FX_CAPTURE_DIR is set (scripts/media/capture_pr292.sh
// sets it; a normal ctest run pays nothing).  Model:
// tests/integration/test_stair_overlay.cpp dump_viewport_ppm.  Palette
// registers hold the VGA 0..63 range, so each channel takes the same *4 the
// renderer applies before handing SDL an RGB triple (video_sdl.cpp, every
// query_palette_reg -> map_surface_rgb_fast call site).
static void dump_frame_ppm(const std::array<unsigned char, 64000>& frame,
                           const char* scene)
{
    const char* base = getenv("OG_FX_CAPTURE_DIR");
    if (base == nullptr)
        return;
    const std::string dir = std::string(base) + "/" + scene;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    FILE* fp = fopen((dir + "/000.ppm").c_str(), "wb");
    if (fp == nullptr)
        return;
    fprintf(fp, "P6\n320 200\n255\n");
    for (unsigned char index : frame)
    {
        int r = 0, g = 0, b = 0;
        query_palette_reg(index, &r, &g, &b);
        fputc(std::min(255, r * 4), fp);
        fputc(std::min(255, g * 4), fp);
        fputc(std::min(255, b * 4), fp);
    }
    fclose(fp);
}

// The HUD probes below intentionally assert historical pixel positions and
// capture fixed 320x200 frames. Pin that canvas only for this suite; live
// layouts may expand one axis to match a non-16:10 display.
class GladHud : public testing::Test
{
protected:
    void SetUp() override
    {
        game_ = og::runtime::current_session->myscreen_;
        ASSERT_NE(nullptr, game_);
        saved_target_ = game_->active_canvas();
        game_->set_world_canvas_pinned_classic(true);
        game_->relayout_views();
        game_->set_active_canvas(CanvasTarget::World);
    }

    void TearDown() override
    {
        if (game_ == nullptr)
            return;
        game_->set_active_canvas(CanvasTarget::UI);
        game_->set_world_canvas_pinned_classic(false);
        game_->relayout_views();
        game_->set_active_canvas(saved_target_);
    }

private:
    screen* game_ = nullptr;
    CanvasTarget saved_target_ = CanvasTarget::UI;
};

TEST_F(GladHud, glad_remaining_counts)
{
    // Isolate the oblist so prior game state doesn't affect counts.
    struct ObListSwap {
        std::list<std::unique_ptr<walker>> saved;
        ObListSwap()
        {
            og::runtime::current_session->myscreen_->world().oblist.splice_into(saved);
        }
        ~ObListSwap()
        {
            og::runtime::current_session->myscreen_->world().oblist.splice(og::runtime::current_session->myscreen_->world().oblist.end(), saved);
        }
    } swap;

    auto control = make_player(0);
    auto ally = make_living(FAMILY_ELF, 0);
    auto foe1 = make_living(FAMILY_ORC, 1);
    auto foe2 = make_living(FAMILY_ORC, 2);
    ASSERT_TRUE(control && ally && foe1 && foe2) << "walkers should be created";

    walker* controlp = control.get();
    walker* foe2p = foe2.get();

    og::runtime::current_session->myscreen_->world().oblist.push_back(std::move(control));
    og::runtime::current_session->myscreen_->world().oblist.push_back(std::move(ally));
    og::runtime::current_session->myscreen_->world().oblist.push_back(std::move(foe1));
    og::runtime::current_session->myscreen_->world().oblist.push_back(std::move(foe2));

    ASSERT_EQ(2, (int)remaining_foes(og::runtime::current_session->myscreen_, controlp)) << "should count non-friendly living foes";
    ASSERT_EQ(2, (int)remaining_team(og::runtime::current_session->myscreen_, 0)) << "should count living on team 0 (including control)";

    foe2p->set_dead(1);
    ASSERT_EQ(1, (int)remaining_foes(og::runtime::current_session->myscreen_, controlp)) << "dead foes should not be counted";
    og::runtime::current_session->myscreen_->world().oblist.clear();
}

// The magic bar's colour is the readable signal for "how much mana is left":
// the MID band (a third to two thirds) and the HIGH band (two thirds to full)
// are separate ramps and separate lengths, and one bleeding into the other
// would misreport the pool at a glance. new_draw_value_bar is the live
// split-screen HUD bar; it paints through draw_percentage_bar, whose L-long
// bar is (L-4) + 3*(L-2) + (L-4) == 5L-14 coloured pixels.
TEST_F(GladHud, glad_mp_bar_paints_the_mid_and_high_bands_at_their_lengths)
{
    ASSERT_NE(canonical_palette_index(MID_MP_COLOR),
              canonical_palette_index(HIGH_MP_COLOR))
        << "the two bands must be distinguishable in the captured frame";

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    screen* const s = og::runtime::current_session->myscreen_;
    controlp->stats()->set_max_magicpoints(80);

    // The bar is 60 wide and 7 tall at (left, top); count only inside it.
    constexpr int kLeft = 10;
    constexpr int kTop = 20;
    const auto band_pixels = [](const std::array<unsigned char, 64000>& frame,
                                unsigned char color) {
        const unsigned char want = canonical_palette_index(color);
        int count = 0;
        for (int y = kTop; y < kTop + 7; ++y)
            for (int x = kLeft; x < kLeft + 60; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] == want)
                    ++count;
        return count;
    };

    // 40 of 80: past the LOW third, short of the HIGH two thirds.
    // ceil(40 * 60 / 80) == 30 columns -> 5*30-14 pixels.
    s->clearbuffer();
    controlp->stats()->set_magicpoints(40);
    new_draw_value_bar(kLeft, kTop, controlp, 1, s);
    const auto mid_frame = capture_rendered_frame(*s);
    EXPECT_EQ(5 * 30 - 14, band_pixels(mid_frame, MID_MP_COLOR));
    EXPECT_EQ(0, band_pixels(mid_frame, HIGH_MP_COLOR));

    // 70 of 80: past two thirds, still short of full.
    // ceil(70 * 60 / 80) == 53 columns -> 5*53-14 pixels.
    s->clearbuffer();
    controlp->stats()->set_magicpoints(70);
    new_draw_value_bar(kLeft, kTop, controlp, 1, s);
    const auto high_frame = capture_rendered_frame(*s);
    EXPECT_EQ(5 * 53 - 14, band_pixels(high_frame, HIGH_MP_COLOR));
    EXPECT_EQ(0, band_pixels(high_frame, MID_MP_COLOR));
}

// The radar gems are static chrome: they change only when the watched team
// does. Redrawing them every frame would be four gem blits of pure waste, so
// the draw is memoized on the team it last painted.
TEST_F(GladHud, glad_radar_gems_skip_the_redraw_for_an_unchanged_team)
{
    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    screen* const s = og::runtime::current_session->myscreen_;

    viewscreen* const v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);
    walker* const old_control = v->control;
    v->control = controlp;

    // The gem band: the four gems at (246,140), (311,140), (246,189) and
    // (311,189), each a 5x5 sprite drawn around its anchor.
    const auto gem_band = [](const std::array<unsigned char, 64000>& frame) {
        std::vector<unsigned char> band;
        for (int y = 138; y <= 194; ++y)
            for (int x = 244; x <= 314; ++x)
                band.push_back(frame[static_cast<std::size_t>(y * 320 + x)]);
        return band;
    };

    // Settle the memo on some other team first, so the draw below is a real
    // change no matter what ran before this test.
    controlp->set_team_num(1);
    draw_radar_gems(s);

    s->clearbuffer();
    const auto cleared_band = gem_band(capture_rendered_frame(*s));
    controlp->set_team_num(2);
    draw_radar_gems(s);
    const auto drawn_band = gem_band(capture_rendered_frame(*s));
    ASSERT_NE(cleared_band, drawn_band)
        << "a team change must paint the gems";

    // Same team again: nothing is painted, so the cleared band survives.
    s->clearbuffer();
    draw_radar_gems(s);
    EXPECT_EQ(cleared_band, gem_band(capture_rendered_frame(*s)))
        << "an unchanged team must not repaint the gems";

    // Leave the memo somewhere neutral for whatever runs next.
    controlp->set_team_num(1);
    draw_radar_gems(s);
    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
}

// The bars are the player's only read on "how much is left", and their two
// signals are COLOUR (which band) and LENGTH (how far it fills). The old body
// made ~20 draw calls into a buffer nobody read and checked only that the two
// over-max cases painted *some* ramp pixel, so a bar that used one colour for
// every band, or drew the wrong length, stayed green.
//
// Counting arithmetic: draw_percentage_bar (score_panel.cpp:1114), which
// new_draw_value_bar uses, paints (L-4) + 3*(L-2) + (L-4) == 5L-14 pixels
// for an L-long bar; L itself is ceil(points * 60 / max), capped at 60
// over max.
TEST_F(GladHud, glad_hp_bars_paint_their_band_colour_at_their_exact_length)
{
    auto control = make_player(0);
    ASSERT_NE(nullptr, control) << "control should be created";
    walker* const controlp = control.get();
    screen* const s = og::runtime::current_session->myscreen_;

    // The four HP bands must survive the get_pixel index read-back as four
    // distinct values, or none of the counts below mean anything.
    const unsigned char kMax = canonical_palette_index(MAX_HP_COLOR);
    const unsigned char kLow = canonical_palette_index(LOW_HP_COLOR);
    const unsigned char kMid = canonical_palette_index(MID_HP_COLOR);
    const unsigned char kHigh = canonical_palette_index(HIGH_HP_COLOR);
    ASSERT_NE(kMax, kLow);
    ASSERT_NE(kMax, kMid);
    ASSERT_NE(kMax, kHigh);
    ASSERT_NE(kLow, kMid);
    ASSERT_NE(kLow, kHigh);
    ASSERT_NE(kMid, kHigh);

    const auto count_in = [](const std::array<unsigned char, 64000>& frame,
                             int left, int top, int width, int height,
                             unsigned char color) {
        const unsigned char want = canonical_palette_index(color);
        int n = 0;
        for (int y = top; y < top + height; ++y)
            for (int x = left; x < left + width; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] == want)
                    ++n;
        return n;
    };

    constexpr int kLeft = 10;
    constexpr int kTop = 20;
    controlp->stats()->set_max_hitpoints(100);

    struct Band { float hp; unsigned char color; int pixels; const char* why; };
    // new_draw_value_bar goes through draw_percentage_bar, so each band
    // lands on the 5L-14 geometry.
    const Band pct_bands[] = {
        {20.0f, LOW_HP_COLOR, 5 * 12 - 14, "percentage bar, LOW band, 12 columns"},
        {60.0f, MID_HP_COLOR, 5 * 36 - 14, "percentage bar, MID band, 36 columns"},
        {80.0f, HIGH_HP_COLOR, 5 * 48 - 14, "percentage bar, HIGH band, 48 columns"},
        {100.0f, MAX_HP_COLOR, 5 * 60 - 14, "percentage bar, MAX band, full length"},
    };
    for (const Band& band : pct_bands)
    {
        SCOPED_TRACE(band.why);
        s->clearbuffer();
        controlp->stats()->set_hitpoints(band.hp);
        new_draw_value_bar(kLeft, kTop, controlp, 0, s);
        const auto frame = capture_rendered_frame(*s);
        EXPECT_EQ(band.pixels, count_in(frame, kLeft, kTop, 60, 7, band.color))
            << band.why;
        // ... and no other band bleeds in.
        for (unsigned char other : {MAX_HP_COLOR, LOW_HP_COLOR, MID_HP_COLOR, HIGH_HP_COLOR})
        {
            if (canonical_palette_index(other) == canonical_palette_index(band.color))
                continue;
            EXPECT_EQ(0, count_in(frame, kLeft, kTop, 60, 7, other))
                << "band " << (int)other << " must not appear at hp " << band.hp;
        }
    }

    // draw_percentage_bar on its own: a 30-wide bar is 5*30-14 coloured pixels
    // and paints nothing past its own right edge.
    {
        s->clearbuffer();
        draw_percentage_bar(kLeft, kTop, LOW_HP_COLOR, 30, s);
        const auto frame = capture_rendered_frame(*s);
        EXPECT_EQ(5 * 30 - 14, count_in(frame, kLeft, kTop, 60, 7, LOW_HP_COLOR))
            << "a 30-long percentage bar paints 5*30-14 pixels";
        EXPECT_EQ(0, count_in(frame, kLeft + 30, kTop, 30, 7, LOW_HP_COLOR))
            << "a 30-long percentage bar paints nothing past column 30";
    }

    // Temporary buffs can put either pool above its nominal maximum. The
    // modern bar caps its LENGTH at the full 60 columns and switches to the
    // animated ramp, rather than wrapping or drawing past the frame.
    {
        constexpr int kBuffLeft = 180;
        const auto ramp_pixels = [&](const std::array<unsigned char, 64000>& frame,
                                     int left, int top, int width,
                                     unsigned char ramp_start) {
            std::array<bool, 256> ramp{};
            for (int i = 0; i < 16; ++i)
                ramp[canonical_palette_index(
                    static_cast<unsigned char>(ramp_start + i))] = true;
            int n = 0;
            for (int y = top; y < top + 7; ++y)
                for (int x = left; x < left + width; ++x)
                    if (ramp[frame[static_cast<std::size_t>(y * 320 + x)]])
                        ++n;
            return n;
        };

        s->clearbuffer();
        controlp->stats()->set_hitpoints(125);
        new_draw_value_bar(kBuffLeft, 20, controlp, 0, s);
        controlp->stats()->set_max_magicpoints(80);
        controlp->stats()->set_magicpoints(100);
        new_draw_value_bar(kBuffLeft, 32, controlp, 1, s);
        const auto buffed = capture_rendered_frame(*s);

        EXPECT_EQ(5 * 60 - 14, ramp_pixels(buffed, kBuffLeft, 20, 60, ORANGE_START))
            << "over-max HP fills the capped 60 columns with the orange ramp";
        EXPECT_EQ(0, ramp_pixels(buffed, kBuffLeft + 60, 20, 40, ORANGE_START))
            << "the over-max bar stops at column 60 instead of running on";
        EXPECT_EQ(5 * 60 - 14, ramp_pixels(buffed, kBuffLeft, 32, 60, WATER_START))
            << "over-max MP fills the capped 60 columns with the water ramp";
        EXPECT_EQ(0, ramp_pixels(buffed, kBuffLeft + 60, 32, 40, WATER_START))
            << "the over-max bar stops at column 60 instead of running on";
    }
}


// draw_gem paints a fixed 12-pixel diamond out of four shades derived from the
// team colour: base, +2, +4, +6 (glad.cpp:624-643). Reading the pixels back is
// the only way to notice the shading or the diamond's shape changing.
TEST_F(GladHud, glad_draw_gem_paints_its_twelve_shaded_points)
{
    screen* const s = og::runtime::current_session->myscreen_;
    constexpr short kX = 10;
    constexpr short kY = 10;
    constexpr unsigned char kLight = 32;
    constexpr unsigned char kMed = kLight + 2;
    constexpr unsigned char kDarker = kMed + 2;
    constexpr unsigned char kDarkest = kDarker + 2;

    s->clearbuffer();
    draw_gem(kX, kY, kLight, s);
    const auto frame = capture_rendered_frame(*s);

    struct Point { int dx; int dy; unsigned char color; };
    const Point gem[] = {
        { 0, 0, kLight},
        {-1, 1, kLight}, { 0, 1, kMed},   { 1, 1, kDarker},
        {-2, 2, kLight}, {-1, 2, kMed},   { 0, 2, kMed},    { 1, 2, kMed}, { 2, 2, kDarkest},
        {-1, 3, kDarker},{ 0, 3, kMed},   { 1, 3, kDarkest},
        { 0, 4, kDarkest},
    };
    for (const Point& p : gem)
    {
        SCOPED_TRACE(testing::Message() << "gem point (" << p.dx << "," << p.dy << ")");
        EXPECT_EQ((int)canonical_palette_index(p.color),
                  (int)frame[static_cast<std::size_t>((kY + p.dy) * 320 + (kX + p.dx))])
            << "draw_gem must shade this point with " << (int)p.color;
    }
}


// new_score_panel unconditionally `return 1` (score_panel.cpp:1101), so
// ASSERT_EQ(1, new_score_panel(...)) was a literal against a literal; and the
// old life-mode probe flipped PREF_LIFE and the score in the SAME step, so a
// HUD that ignored the score entirely still showed a changed row.
//
// What the panel actually promises: the two wrappers are the same drawing as
// new_score_panel; the three PREF_LIFE readouts are three DIFFERENT readouts;
// and the team score reaches the SC row (via an animated count-up) without
// disturbing the life rows.
TEST_F(GladHud, score_panel_wrappers_life_modes_and_the_score_row_are_distinct)
{
    auto control = make_player(0);
    ASSERT_NE(nullptr, control) << "control should be created";
    walker* const controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_level(7);
    controlp->stats()->set_hitpoints(55);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(33);
    controlp->stats()->set_max_magicpoints(80);
    controlp->stats()->set_special_cost(static_cast<unsigned char>(controlp->current_special()), 10);

    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_NE(nullptr, v) << "view should exist";
    walker* const old_control = v->control;
    v->control = controlp;

    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
    v->prefs[PREF_SCORE] = PREF_SCORE_ON;
    v->prefs[PREF_FOES] = PREF_FOES_ON;

    Uint32& score = og::runtime::current_session->myscreen_->world_.m_score[0];
    struct ScoreRestore
    {
        Uint32& destination;
        Uint32 value;
        ~ScoreRestore() { destination = value; }
    } restore_score{score, score};

    // A settled score (the count-up clamps down to 0 and consumes no rng) makes
    // the panel a pure function of state, which every comparison below needs.
    score = 0;
    v->prefs[PREF_LIFE] = PREF_LIFE_BARS;
    s->clearbuffer();
    new_score_panel(s, 1);
    const auto settled = capture_rendered_frame(*s);
    s->clearbuffer();
    new_score_panel(s, 1);
    ASSERT_EQ(settled, capture_rendered_frame(*s))
        << "with the score settled the panel must redraw identically";

    // The wrappers ARE new_score_panel: same state in, same pixels out.
    s->clearbuffer();
    score_panel(s, 1);
    EXPECT_EQ(settled, capture_rendered_frame(*s))
        << "score_panel(s, do_it) must draw exactly what new_score_panel does";
    s->clearbuffer();
    score_panel(s);
    EXPECT_EQ(settled, capture_rendered_frame(*s))
        << "score_panel(s) must draw exactly what new_score_panel does";

    // The HP/MP readout block: bars at (lm+2, tm+10) and (lm+2, tm+18), text at
    // (lm+5, tm+12) / (lm+5, tm+20), inside the button box lm+1..lm+63.
    const auto life_rows = [&](const std::array<unsigned char, 64000>& frame) {
        std::vector<unsigned char> rows;
        for (int y = v->yloc + 10; y < v->yloc + 27; ++y)
            for (int x = v->xloc + 1; x < v->xloc + 64; ++x)
                rows.push_back(frame[static_cast<std::size_t>(y * 320 + x)]);
        return rows;
    };
    const auto capture_life = [&](char life_pref) {
        v->prefs[PREF_LIFE] = life_pref;
        s->clearbuffer();
        new_score_panel(s, 1);
        return life_rows(capture_rendered_frame(*s));
    };

    // Three modes, three different readouts -- with the score held fixed, so
    // the difference can only come from PREF_LIFE.
    const auto text_rows = capture_life(PREF_LIFE_TEXT);
    const auto bars_rows = capture_life(PREF_LIFE_BARS);
    const auto both_rows = capture_life(PREF_LIFE_BOTH);
    const auto off_rows = capture_life(PREF_LIFE_OFF);
    EXPECT_NE(text_rows, bars_rows) << "TEXT and BARS are different readouts";
    EXPECT_NE(text_rows, both_rows) << "TEXT and BOTH are different readouts";
    EXPECT_NE(bars_rows, both_rows) << "BARS and BOTH are different readouts";
    EXPECT_NE(off_rows, text_rows) << "OFF draws no readout at all";
    EXPECT_NE(off_rows, bars_rows) << "OFF draws no readout at all";

    // The shifter toggle swaps the special's name for its alternate, and a
    // drained pool recolours the line: both must reach the panel.
    v->prefs[PREF_LIFE] = PREF_LIFE_BARS;
    s->clearbuffer();
    new_score_panel(s, 1);
    const auto plain_special = capture_rendered_frame(*s);
    controlp->set_shifter_down(1);
    controlp->stats()->set_magicpoints(0);
    s->clearbuffer();
    new_score_panel(s, 1);
    EXPECT_NE(plain_special, capture_rendered_frame(*s))
        << "holding shifter with an empty pool must change what the panel shows";
    controlp->set_shifter_down(0);
    controlp->stats()->set_magicpoints(33);

    // Finally the score itself. Hold PREF_LIFE fixed and change ONLY the score:
    // the SC row must move and the life rows must NOT.
    v->prefs[PREF_LIFE] = PREF_LIFE_BARS;
    s->clearbuffer();
    new_score_panel(s, 1);
    const auto zero_score_frame = capture_rendered_frame(*s);

    score = 1'000'000u;
    s->clearbuffer();
    new_score_panel(s, 1);
    const auto counting_score_frame = capture_rendered_frame(*s);

    bool score_row_changed = false;
    for (int y = v->endy - 8; y < v->endy; ++y)
        for (int x = v->xloc; x < v->xloc + 70; ++x)
            score_row_changed = score_row_changed ||
                zero_score_frame[static_cast<std::size_t>(y * 320 + x)] !=
                    counting_score_frame[static_cast<std::size_t>(y * 320 + x)];
    EXPECT_TRUE(score_row_changed)
        << "raising the team score must advance the visible SC count";
    EXPECT_EQ(life_rows(zero_score_frame), life_rows(counting_score_frame))
        << "the score count-up must not disturb the HP/MP readout";

    // Settle the count-up back down for whatever runs next.
    score = 0;
    s->clearbuffer();
    new_score_panel(s, 1);

    v->control = control_pointer_is_live(og::runtime::current_session->myscreen_->level_runtime_data(), old_control) ? old_control : nullptr;
}

TEST_F(GladHud, quarter_screen_special_is_always_visible)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    screen* const s = og::runtime::current_session->myscreen_;

    struct ViewSetRestore
    {
        screen* scr;
        short numviews;
        std::array<std::unique_ptr<viewscreen>, MAX_VIEWS> views;

        explicit ViewSetRestore(screen* screen_ptr)
            : scr(screen_ptr), numviews(screen_ptr->numviews)
        {
            for (int i = 0; i < MAX_VIEWS; ++i)
                views[static_cast<std::size_t>(i)] = std::move(scr->viewob[i]);
        }

        ~ViewSetRestore()
        {
            for (int i = 0; i < MAX_VIEWS; ++i)
                scr->viewob[i].reset();
            for (int i = 0; i < MAX_VIEWS; ++i)
                scr->viewob[i] = std::move(views[static_cast<std::size_t>(i)]);
            scr->numviews = numviews;
            scr->relayout_views();
        }
    } restore_views{s};

    s->numviews = 4;
    s->initialize_views();

    std::array<std::unique_ptr<walker>, 4> controls;
    constexpr std::array<unsigned char, 4> kTeams = {0, 16, 17, 1};
    constexpr std::array<char, 4> kScorePrefs = {
        PREF_SCORE_OFF, PREF_SCORE_ON, PREF_SCORE_OFF, PREF_SCORE_ON};
    constexpr std::array<char, 4> kOverlayPrefs = {
        PREF_OVERLAY_ON, PREF_OVERLAY_ON, PREF_OVERLAY_OFF, PREF_OVERLAY_OFF};
    for (int i = 0; i < 4; ++i)
    {
        const std::size_t seat = static_cast<std::size_t>(i);
        controls[seat] = make_player(kTeams[seat]);
        ASSERT_NE(nullptr, controls[seat]);
        walker* const control = controls[seat].get();
        control->set_user(static_cast<signed char>(i));
        control->set_current_special(1); // Soldier CHARGE
        control->stats()->set_magicpoints(1000.0f);

        viewscreen* const view = s->viewob[i].get();
        ASSERT_NE(nullptr, view);
        view->control = control;
        view->prefs[PREF_OVERLAY] = kOverlayPrefs[seat];
        view->prefs[PREF_LIFE] = PREF_LIFE_OFF;
        view->prefs[PREF_SCORE] = kScorePrefs[seat];
        view->prefs[PREF_FOES] = PREF_FOES_OFF;
    }

    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto actual = capture_rendered_frame(*s);

    s->clearbuffer();
    for (int i = 0; i < 4; ++i)
    {
        const viewscreen* const view = s->viewob[i].get();
        if (kOverlayPrefs[static_cast<std::size_t>(i)] == PREF_OVERLAY_ON)
        {
            const int box_top =
                view->endy - (kScorePrefs[static_cast<std::size_t>(i)] == PREF_SCORE_ON
                                  ? 26
                                  : 10);
            s->draw_button(view->xloc + 1, box_top,
                           view->xloc + 98, view->endy - 2, 1, 1);
        }
        const unsigned char text_color =
            kOverlayPrefs[static_cast<std::size_t>(i)] == PREF_OVERLAY_ON
                ? static_cast<unsigned char>(DARK_BLUE)
                : static_cast<unsigned char>(YELLOW);
        s->text_normal.write_xy(view->xloc + 2, view->endy - 8,
                                "SPC: CHARGE",
                                text_color,
                                static_cast<short>(1));
    }
    const auto expected = capture_rendered_frame(*s);

    for (int i = 0; i < 4; ++i)
    {
        const viewscreen* const view = s->viewob[i].get();
        std::vector<unsigned char> actual_row;
        std::vector<unsigned char> expected_row;
        for (int y = view->endy - 28; y < view->endy; ++y)
        {
            for (int x = view->xloc; x < view->xloc + 100; ++x)
            {
                const std::size_t offset = static_cast<std::size_t>(y * 320 + x);
                actual_row.push_back(actual[offset]);
                expected_row.push_back(expected[offset]);
            }
        }
        EXPECT_EQ(expected_row, actual_row)
            << "seat " << i << " must show its exact current-special row"
            << " (team=" << static_cast<int>(kTeams[static_cast<std::size_t>(i)])
            << ", score_pref="
            << static_cast<int>(kScorePrefs[static_cast<std::size_t>(i)])
            << ", overlay_pref="
            << static_cast<int>(kOverlayPrefs[static_cast<std::size_t>(i)])
            << ")";
    }
}

// Regression: a network client renders a single local viewport (players == 0),
// but its controlled walker carries the server-global player slot in user()
// (set by GameServer::bind_player and shipped to the client in the snapshot).
// new_score_panel used to gate the HUD on `control->user() == players`, which
// only holds for local split-screen (where game.cpp claims view->control with
// set_user(view_idx)). For any non-host client (slot 1/2/3) that check was
// false, so the HUD silently vanished. The HUD must draw whenever the view's
// control is a live, human-claimed walker, regardless of its global slot.
TEST_F(GladHud, score_panel_draws_for_network_client_with_nonlocal_user_slot)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();
    // Simulate this client being server-assigned player slot 2 while it renders
    // its own walker in local viewport index 0 (numviews == 1 on a client).
    controlp->set_user(2);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);

    walker* old_control = v->control;
    v->control = controlp;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;  // draws the TEAM/FOES button box
    v->prefs[PREF_LIFE]    = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE]   = PREF_SCORE_OFF;   // score count-up uses rng(); keep off
    v->prefs[PREF_FOES]    = PREF_FOES_ON;

    // The TEAM/FOES counter box lives in the top-right corner: new_score_panel
    // draws it at x in [endx-57, endx-2], y in [tm+1, tm+16].
    const int rm = v->endx;
    const int kX0 = rm - 57;
    const int kX1 = rm - 2;
    constexpr int kY0 = 1;
    constexpr int kY1 = 16;
    auto box_has_pixels = [&](const std::array<unsigned char, 64000>& frame) {
        for (int y = kY0; y < kY1; ++y)
            for (int x = kX0; x < kX1; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };

    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(box_has_pixels(capture_rendered_frame(*s)))
        << "HUD must render for a client whose control->user() (server slot 2) "
           "differs from the local viewport index 0";

    // Negative control: a genuinely uncontrolled walker (user() == -1, e.g. a
    // spectator camera target) must still leave the HUD off.
    controlp->set_user(-1);
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(box_has_pixels(capture_rendered_frame(*s)))
        << "an uncontrolled (user() == -1) view must not paint the HUD";

    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
}

// §2.8 follow caption + §4.5 [NET-R6]: a follow-engaged view draws the
// bottom-center "FOLLOWING <name>" strip. Watching an AI target (user() ==
// -1) renders the caption ALONE — the HUD box stays dark, because the follow
// camera never stamps user tags and the HUD gates on them; a followed
// foreign hero keeps its owner's snapshot-synced HUD alongside the caption.
// With following_ off nothing new renders (both polarities pinned).
TEST_F(GladHud, follow_caption_draws_and_ai_target_keeps_hud_dark)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();
    controlp->set_user(-1); // AI-shaped follow target
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);

    walker* old_control = v->control;
    const bool old_following = v->following_;
    const std::string old_company = v->follow_company_;
    v->control = controlp;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;

    // The TEAM/FOES counter box (the HUD's most robust probe region).
    const int rm = v->endx;
    const int kBoxX0 = rm - 57;
    const int kBoxX1 = rm - 2;
    constexpr int kBoxY0 = 1;
    constexpr int kBoxY1 = 16;
    auto box_has_pixels = [&](const std::array<unsigned char, 64000>& frame) {
        for (int y = kBoxY0; y < kBoxY1; ++y)
            for (int x = kBoxX0; x < kBoxX1; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };
    // The caption strip band: score_panel draws the yellow FOLLOWING text at
    // cy = bm - 12 (strip cy-2..cy+8), bottom-center of the viewport.
    // bm == endy (score_panel's OVERSCAN_PADDING is 0).
    const int band_y0 = v->endy - 14;
    const int band_y1 = v->endy - 2;
    auto caption_has_pixels = [&](const std::array<unsigned char, 64000>& frame) {
        for (int y = band_y0; y < band_y1; ++y)
            for (int x = v->xloc; x < v->endx; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };

    // Not following: no caption band, no HUD (user() == -1).
    v->following_ = false;
    v->follow_company_.clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    {
        const auto frame = capture_rendered_frame(*s);
        EXPECT_FALSE(caption_has_pixels(frame))
            << "a non-following view must not paint the caption strip";
        EXPECT_FALSE(box_has_pixels(frame));
    }

    // Following an AI target: the caption alone; the HUD stays dark.
    v->following_ = true;
    v->follow_company_ = "Wolfpack";
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    {
        const auto frame = capture_rendered_frame(*s);
        EXPECT_TRUE(caption_has_pixels(frame))
            << "the FOLLOWING strip must render for an engaged view";
        EXPECT_FALSE(box_has_pixels(frame))
            << "[NET-R6] an AI follow target (user() == -1) must not paint "
               "the HUD";
    }

    // Following a foreign hero (its owner's snapshot-synced tag): the
    // caption AND the owner's HUD.
    controlp->set_user(2);
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    {
        const auto frame = capture_rendered_frame(*s);
        EXPECT_TRUE(caption_has_pixels(frame));
        EXPECT_TRUE(box_has_pixels(frame))
            << "a followed foreign hero shows its owner's HUD";
    }

    v->following_ = old_following;
    v->follow_company_ = old_company;
    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
}

TEST_F(GladHud, score_panel_sanitizes_mirrored_identity_and_special_metadata)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(80);
    controlp->stats()->set_max_magicpoints(80);

    walker* const old_control = v->control;
    const bool old_following = v->following_;
    const std::string old_company = v->follow_company_;
    const char old_overlay = v->prefs[PREF_OVERLAY];
    const char old_life = v->prefs[PREF_LIFE];
    const char old_score = v->prefs[PREF_SCORE];
    const char old_foes = v->prefs[PREF_FOES];
    struct ViewRestore
    {
        screen* scr;
        viewscreen* view;
        walker* control;
        bool following;
        std::string company;
        char overlay;
        char life;
        char score;
        char foes;
        ~ViewRestore()
        {
            view->following_ = following;
            view->follow_company_ = std::move(company);
            view->prefs[PREF_OVERLAY] = overlay;
            view->prefs[PREF_LIFE] = life;
            view->prefs[PREF_SCORE] = score;
            view->prefs[PREF_FOES] = foes;
            view->control = control_pointer_is_live(
                scr->level_runtime_data(), control) ? control : nullptr;
        }
    } restore{s, v, old_control, old_following, old_company,
              old_overlay, old_life, old_score, old_foes};

    v->control = controlp;
    v->following_ = true;
    v->follow_company_.clear();
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF;
    v->prefs[PREF_FOES] = PREF_FOES_OFF;

    // Network mirrors can have no guy object.  Prefer their replicated stats
    // name and cap it to the caption's documented 12-character field.
    ASSERT_NE(nullptr, controlp->myguy);
    controlp->myguy->name.clear();
    controlp->stats()->name = "TwelveChars-then-more";
    controlp->set_user(-1);
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto named_frame = capture_rendered_frame(*s);
    int caption_pixels = 0;
    int caption_min_x = 320;
    int caption_max_x = -1;
    const unsigned char yellow = canonical_palette_index(YELLOW);
    for (int y = v->endy - 14; y < v->endy - 2; ++y)
    {
        for (int x = v->xloc; x < v->endx; ++x)
        {
            if (named_frame[static_cast<std::size_t>(y * 320 + x)] != yellow)
                continue;
            ++caption_pixels;
            caption_min_x = std::min(caption_min_x, x);
            caption_max_x = std::max(caption_max_x, x);
        }
    }
    ASSERT_GT(caption_pixels, 0);
    EXPECT_LE(caption_max_x - caption_min_x + 1, 22 * 6)
        << "FOLLOWING plus a capped 12-character name must fit its field";

    // With neither guy nor stats name, fall back to the family label.  A raw
    // signed-byte family from a hostile snapshot has no registry descriptor
    // and reads the registry's unknown-family word; it never indexes a table.
    controlp->clear_myguy();
    controlp->stats()->name.clear();
    controlp->set_family(127);
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    EXPECT_NE(named_frame, capture_rendered_frame(*s));

    // The live HUD applies the same bounds policy to family and special, and
    // uses replicated stats for both name and level when no guy exists.
    controlp->stats()->name = "Mirror Hero";
    controlp->set_current_special(127);
    controlp->set_user(0);
    controlp->set_team_num(0);
    v->following_ = false;
    v->prefs[PREF_SCORE] = PREF_SCORE_ON;
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto mirrored_frame = capture_rendered_frame(*s);
    bool mirrored_name_visible = false;
    for (int y = v->yloc + 3; y < v->yloc + 12; ++y)
        for (int x = v->xloc + 2; x < v->xloc + 75; ++x)
            mirrored_name_visible = mirrored_name_visible ||
                mirrored_frame[static_cast<std::size_t>(y * 320 + x)] != 0;
    EXPECT_TRUE(mirrored_name_visible);

    // Invalid team bytes never index the fixed four-team score array; the HUD
    // renders the neutral SC: 0 fallback instead.
    controlp->set_team_num(255);
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto invalid_team_frame = capture_rendered_frame(*s);
    bool invalid_score_visible = false;
    for (int y = v->endy - 8; y < v->endy; ++y)
        for (int x = v->xloc; x < v->xloc + 45; ++x)
            invalid_score_visible = invalid_score_visible ||
                invalid_team_frame[static_cast<std::size_t>(y * 320 + x)] != 0;
    EXPECT_TRUE(invalid_score_visible);

    // Find a real alternate-special label and verify holding Shifter changes
    // the rendered special row through the normal HUD path.
    int alternate_family = -1;
    int alternate_special = -1;
    for (int family = 0; family < NUM_FAMILIES && alternate_family < 0; ++family)
    {
        const FamilyDescriptor* fd = get_family_descriptor(family);
        ASSERT_NE(nullptr, fd) << "core family " << family;
        for (int special = 0; special < NUM_SPECIALS; ++special)
        {
            if (std::string(fd->alternate_names[special]) != kSpecialNameNone &&
                std::string(fd->alternate_names[special]) !=
                    fd->special_names[special])
            {
                alternate_family = family;
                alternate_special = special;
                break;
            }
        }
    }
    ASSERT_GE(alternate_family, 0);
    controlp->set_family(static_cast<std::uint8_t>(alternate_family));
    controlp->set_current_special(static_cast<char>(alternate_special));
    controlp->set_team_num(0);
    controlp->set_shifter_down(0);
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto normal_special = capture_rendered_frame(*s);
    controlp->set_shifter_down(1);
    s->clearbuffer();
    ASSERT_EQ(1, new_score_panel(s, 1));
    const auto alternate_special_frame = capture_rendered_frame(*s);
    bool special_row_changed = false;
    for (int y = v->endy - 24; y < v->endy - 16; ++y)
        for (int x = v->xloc; x < v->xloc + 100; ++x)
            special_row_changed = special_row_changed ||
                normal_special[static_cast<std::size_t>(y * 320 + x)] !=
                    alternate_special_frame[static_cast<std::size_t>(y * 320 + x)];
    EXPECT_TRUE(special_row_changed);
}

TEST_F(GladHud, fps_overlay_draws_when_enabled)
{
    struct ShowFpsGuard {
        ~ShowFpsGuard() { og::runtime::current_session->show_fps_ = false; }
    } guard;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr) << "control should be created";
    walker* controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);

    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);
    walker* old_control = v->control;
    v->control = controlp;
    // Keep the base HUD off in the top-right strip the overlay scans.
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    v->prefs[PREF_LIFE]    = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE]   = PREF_SCORE_OFF;
    v->prefs[PREF_FOES]    = PREF_FOES_OFF;

    // The overlay now renders one row below the TEAM/FOES counter box
    // (which spans y in [1,16]), so scan the band just beneath it.
    constexpr int kY0 = 16;
    constexpr int kY1 = 30;
    constexpr int kX0 = 280;
    constexpr int kX1 = 320;

    auto scan_rect_nonzero = [](const std::array<unsigned char, 64000>& frame) {
        for (int y = kY0; y < kY1; ++y)
            for (int x = kX0; x < kX1; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };

    og::runtime::current_session->show_fps_ = true;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    auto frame_on = capture_rendered_frame(*s);
    ASSERT_TRUE(scan_rect_nonzero(frame_on))
        << "expected FPS overlay pixels in y[" << kY0 << "," << kY1
        << ") x[" << kX0 << "," << kX1 << ")";

    og::runtime::current_session->show_fps_ = false;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    auto frame_off = capture_rendered_frame(*s);
    ASSERT_FALSE(scan_rect_nonzero(frame_off))
        << "rectangle must be clean when show_fps_ is false";

    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
}

TEST_F(GladHud, fps_overlay_clears_foes_counter)
{
    // Regression: the FPS overlay used to render at y=2, flush right, directly
    // on top of the TEAM/FOES counter that new_score_panel draws in the
    // top-right corner (box spanning y in [1,16]). It must now render strictly
    // below that box. We diff a FOES-on frame with vs. without the overlay;
    // every pixel the overlay touches must lie below the counter box.
    struct ShowFpsGuard {
        ~ShowFpsGuard() { og::runtime::current_session->show_fps_ = false; }
    } guard;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr) << "control should be created";
    walker* controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);

    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);
    walker* old_control = v->control;
    v->control = controlp;
    // Draw the TEAM/FOES counter (and its button background) in the top-right.
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
    v->prefs[PREF_LIFE]    = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE]   = PREF_SCORE_OFF;  // score countup uses rng(); keep off for determinism
    v->prefs[PREF_FOES]    = PREF_FOES_ON;

    // The counter box bottom edge: new_score_panel draws it at tm+16 with
    // tm == yloc (0 for the top viewport) plus zero overscan in the default build.
    constexpr int kFoesBoxBottom = 16;

    og::runtime::current_session->show_fps_ = false;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    auto frame_without = capture_rendered_frame(*s);

    og::runtime::current_session->show_fps_ = true;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    auto frame_with = capture_rendered_frame(*s);

    bool overlay_drew = false;
    for (int y = 0; y < 200; ++y)
    {
        for (int x = 0; x < 320; ++x)
        {
            const std::size_t i = static_cast<std::size_t>(y * 320 + x);
            if (frame_with[i] == frame_without[i])
                continue;
            overlay_drew = true;
            ASSERT_GT(y, kFoesBoxBottom)
                << "FPS overlay pixel at (" << x << "," << y
                << ") overlaps the TEAM/FOES counter box (y in [1,"
                << kFoesBoxBottom << "])";
        }
    }
    ASSERT_TRUE(overlay_drew) << "FPS overlay should have rendered some pixels";

    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
}

TEST_F(GladHud, RedrawmeFlickerNoUnpaintedPresent)
{
    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);

    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);
    walker* old_control = v->control;
    v->control = controlp;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
    v->prefs[PREF_LIFE]    = PREF_LIFE_BARS;
    v->prefs[PREF_SCORE]   = PREF_SCORE_ON;
    v->prefs[PREF_FOES]    = PREF_FOES_ON;

    s->redrawme = 1;
    trace_clear();

    s->draw_panels(s->numviews);
    ASSERT_EQ(0, trace_count("present"))
        << "regression: draw_panels must not present; presenting before "
           "score_panel paints the HUD causes the overlay flicker";

    score_panel(s, 1);
    ASSERT_EQ(0, trace_count("present"))
        << "score_panel paints into the back buffer only; it must not present";

    s->buffer_to_screen(0, 0, 320, 200);
    ASSERT_EQ(1, trace_count("present"))
        << "exactly one full-screen present must follow score_panel in the "
           "redrawme path";

    v->control = control_pointer_is_live(s->level_runtime_data(), old_control)
        ? old_control : nullptr;
    s->redrawme = 0;
}

TEST_F(GladHud, render_pending_redraw_presents_hud_overlay_in_single_frame)
{
    class SpyScreen final : public screen
    {
    public:
        SpyScreen(GameWorld& world, std::unique_ptr<video> video_impl)
            : screen(world, std::move(video_impl), 1, false)
        {
        }

        void buffer_to_screen(Sint32 viewstartx,
                              Sint32 viewstarty,
                              Sint32 viewwidth,
                              Sint32 viewheight) override
        {
            ++buffer_to_screen_calls;
            last_viewstartx = viewstartx;
            last_viewstarty = viewstarty;
            last_viewwidth = viewwidth;
            last_viewheight = viewheight;
            presented_frame = capture_rendered_frame(*this);
            presented_frame_captured = true;
        }

        int buffer_to_screen_calls = 0;
        Sint32 last_viewstartx = -1;
        Sint32 last_viewstarty = -1;
        Sint32 last_viewwidth = -1;
        Sint32 last_viewheight = -1;
        bool presented_frame_captured = false;
        std::array<unsigned char, 64000> presented_frame{};
    };

    struct ScreenRestoreGuard
    {
        screen*& current_screen;
        screen* saved_screen;

        ~ScreenRestoreGuard()
        {
            current_screen = saved_screen;
        }
    };

    screen*& session_screen = og::runtime::current_session->myscreen_;
    ScreenRestoreGuard restore_guard{session_screen, session_screen};
    GameWorld world;
    {
        SpyScreen spy_screen(world, std::make_unique<sdl_video>(false));
        spy_screen.set_world_canvas_pinned_classic(true);
        spy_screen.relayout_views();
        spy_screen.set_active_canvas(CanvasTarget::World);
        viewscreen* const view = spy_screen.viewob[0].get();
        ASSERT_TRUE(view != nullptr);

        view->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
        view->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
        view->prefs[PREF_SCORE] = PREF_SCORE_OFF;
        view->prefs[PREF_FOES] = PREF_FOES_OFF;

        auto control = make_player(0);
        ASSERT_TRUE(control != nullptr);
        walker* const controlp = control.get();
        controlp->set_user(0);
        controlp->set_team_num(0);
        controlp->set_dead(0);
        controlp->stats()->set_level(7);
        controlp->stats()->set_hitpoints(55);
        controlp->stats()->set_max_hitpoints(100);
        controlp->stats()->set_magicpoints(33);
        controlp->stats()->set_max_magicpoints(80);
        view->control = controlp;
        spy_screen.world().oblist.push_back(std::move(control));

        ASSERT_EQ(0, spy_screen.buffer_to_screen_calls);

        spy_screen.draw_panels(1);
        const auto overlayless_frame = capture_rendered_frame(spy_screen);

        spy_screen.redrawme = 1;
        og::runtime::detail::render_pending_redraw(spy_screen, true);

        ASSERT_EQ(1, spy_screen.buffer_to_screen_calls);
        EXPECT_TRUE(spy_screen.presented_frame_captured);
        EXPECT_EQ(0, spy_screen.last_viewstartx);
        EXPECT_EQ(0, spy_screen.last_viewstarty);
        EXPECT_EQ(320, spy_screen.last_viewwidth);
        EXPECT_EQ(200, spy_screen.last_viewheight);
        EXPECT_EQ(0, spy_screen.redrawme);
        EXPECT_NE(overlayless_frame, spy_screen.presented_frame);

        spy_screen.draw_panels(1);
        score_panel(&spy_screen, 1);
        EXPECT_EQ(capture_rendered_frame(spy_screen), spy_screen.presented_frame);

        // A frame with nothing to repaint costs nothing: no HUD repaint and,
        // above all, no second present (the flicker this path exists to avoid
        // comes from presenting more than once around the overlay).
        const auto settled_frame = capture_rendered_frame(spy_screen);
        ASSERT_EQ(0, spy_screen.redrawme);
        og::runtime::detail::render_pending_redraw(spy_screen, true);
        EXPECT_EQ(1, spy_screen.buffer_to_screen_calls)
            << "a clean frame must not present";
        EXPECT_EQ(settled_frame, capture_rendered_frame(spy_screen))
            << "a clean frame must not repaint the HUD";
    }
}


// ---------------------------------------------------------------------------
// B5: pending-wave HUD (dormant delayed-spawn hostiles)
// ---------------------------------------------------------------------------

namespace {
// Isolate the oblist so prior game state doesn't affect counts.
struct HudObListSwap {
    std::list<std::unique_ptr<walker>> saved;
    HudObListSwap()
    {
        og::runtime::current_session->myscreen_->world().oblist.splice_into(saved);
    }
    ~HudObListSwap()
    {
        og::runtime::current_session->myscreen_->world().oblist.clear();
        og::runtime::current_session->myscreen_->world().oblist.splice(
            og::runtime::current_session->myscreen_->world().oblist.end(), saved);
    }
};

// A stack of `count` levels with the session world at the bottom, for the
// FLR row: the label counts the levels of the stack from the bottom. Going,
// it drops the mission (its levels and every walker in them) and gives the
// session world back its own id and no link above; the session world's own
// objects stay.
class HudStack
{
public:
    explicit HudStack(int count)
        : world_(og::runtime::current_session->myscreen_->world())
        , saved_id_(world_.id)
    {
        world_.id = 900;
        levels_.push_back(&world_);
        for (int i = 1; i < count; ++i)
        {
            auto made = std::make_unique<GameWorld>(1u);
            made->clear();
            made->create_new_grid();
            made->id = 900 + i;
            GameWorld* const added = og::mission::make_root(world_).add_level(std::move(made));
            EXPECT_NE(nullptr, added) << "level " << i << " of the stack";
            if (added == nullptr)
                return;
            GameWorld* const below = levels_.back();
            below->above_link = GameWorld::StackLink{static_cast<short>(added->id), 0, 0};
            added->below_link = GameWorld::StackLink{static_cast<short>(below->id), 0, 0};
            levels_.push_back(added);
        }
    }
    ~HudStack()
    {
        GameWorld lone(0);
        og::mission::carry_mission(lone, world_);
        world_.above_link = GameWorld::StackLink{};
        world_.id = saved_id_;
    }
    HudStack(const HudStack&) = delete;
    HudStack& operator=(const HudStack&) = delete;

    // Story `place` of the stack (0 is the bottom, the session world).
    GameWorld& level(int place) { return *levels_.at(static_cast<std::size_t>(place)); }

private:
    GameWorld& world_;
    int saved_id_;
    std::vector<GameWorld*> levels_;
};

// The frozen-time probes below drive shared display state (the world's freeze
// counter, one view's HUD prefs, the split-screen view count). Restore it from
// destructors so a failing ASSERT cannot leak any of it into the next test.
struct FreezeGuard
{
    GameWorld& world;
    std::int32_t saved;
    explicit FreezeGuard(GameWorld& w) : world(w), saved(w.enemy_freeze) {}
    ~FreezeGuard() { world.enemy_freeze = saved; }
};

struct ViewHudStateGuard
{
    viewscreen& view;
    walker* control;
    signed char score_pref;
    signed char view_pref;
    explicit ViewHudStateGuard(viewscreen& v)
        : view(v)
        , control(v.control)
        , score_pref(v.prefs[PREF_SCORE])
        , view_pref(v.prefs[PREF_VIEW])
    {
    }
    ~ViewHudStateGuard()
    {
        view.control = control;
        view.prefs[PREF_SCORE] = score_pref;
        view.prefs[PREF_VIEW] = view_pref;
        view.resize(static_cast<char>(view_pref));
    }
};

// ready_for_battle rebuilds the view objects, so this guard must outlive
// every reference to them.
struct ViewCountGuard
{
    screen& game;
    short saved;
    explicit ViewCountGuard(screen& s) : game(s), saved(s.numviews) {}
    ~ViewCountGuard()
    {
        if (game.numviews == saved)
            return;
        game.ready_for_battle(saved);
        game.relayout_views();
    }
};
} // namespace

TEST_F(GladHud, pending_hostile_wave_counts_splits_dormant_and_counts_down)
{
    HudObListSwap swap;
    GameWorld& world = og::runtime::current_session->myscreen_->world();
    const std::uint32_t saved_ltc = world.level_tick_count();

    auto control = make_player(0);
    auto ally = make_living(FAMILY_ELF, 0);
    auto awake_foe = make_living(FAMILY_ORC, 1);
    auto wave1 = make_living(FAMILY_ORC, 1);
    auto wave2 = make_living(FAMILY_SKELETON, 1);
    ASSERT_TRUE(control && ally && awake_foe && wave1 && wave2);

    // A dormant ALLY must not count as a pending hostile.
    ally->set_spawn_delay(200);
    ally->set_dormant(true);
    wave1->set_spawn_delay(100);
    wave1->set_dormant(true);
    wave2->set_spawn_delay(60);
    wave2->set_dormant(true);

    walker* const controlp = control.get();
    walker* const wave2p = wave2.get();
    world.oblist.push_back(std::move(control));
    world.oblist.push_back(std::move(ally));
    world.oblist.push_back(std::move(awake_foe));
    world.oblist.push_back(std::move(wave1));
    world.oblist.push_back(std::move(wave2));

    // Wake rule is level_tick_count > spawn_delay, i.e. wake tick is
    // spawn_delay + 1. At tick 12 the nearest wave (delay 60) is 49 away.
    world.set_level_tick_count(12);
    short pending = 0;
    short respawn = 0;
    std::uint32_t ticks = 0;
    bool counts_down = false;
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(2, static_cast<int>(pending));
    EXPECT_EQ(0, static_cast<int>(respawn));
    EXPECT_TRUE(counts_down) << "a lone level is awake: its clock runs";
    EXPECT_EQ(49u, ticks);

    // Dead dormant hostiles are not pending; the min moves to delay 100.
    wave2p->set_dead(1);
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(1, static_cast<int>(pending));
    EXPECT_EQ(89u, ticks);

    // Past the wake tick already: the countdown clamps to zero.
    world.set_level_tick_count(500);
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(1, static_cast<int>(pending));
    EXPECT_TRUE(counts_down) << "0 ticks is a countdown that has run out";
    EXPECT_EQ(0u, ticks);

    // Null viewer guard.
    pending_hostile_wave_counts(world, nullptr, pending, respawn, ticks, counts_down);
    EXPECT_EQ(0, static_cast<int>(pending));
    EXPECT_EQ(0, static_cast<int>(respawn));
    EXPECT_FALSE(counts_down);
    EXPECT_EQ(0u, ticks);

    world.set_level_tick_count(saved_ltc);
}

// End-of-scenario honesty for the difficulty respawn modes: a hostile foe
// merely awaiting its respawn timer blocks the extermination win
// (classic_respawn_pending_hostile_foe), so it must show up in the (+x) and
// the countdown instead of leaving "FOES: 0" over a map that refuses to end.
TEST_F(GladHud, pending_hostile_wave_counts_includes_classic_respawn_queue)
{
    HudObListSwap swap;
    GameWorld& world = og::runtime::current_session->myscreen_->world();
    const std::uint32_t saved_ltc = world.level_tick_count();
    const short saved_mode = world.respawn_mode;
    const short saved_allied = world.allied_mode;
    const auto saved_queue = world.respawn.respawn_queue;

    auto control = make_player(0);
    auto dormant_foe = make_living(FAMILY_ORC, 1);
    ASSERT_TRUE(control && dormant_foe);
    dormant_foe->set_spawn_delay(100);
    dormant_foe->set_dormant(true);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    world.oblist.push_back(std::move(dormant_foe));

    world.set_level_tick_count(12);
    world.respawn_mode = 2;
    world.allied_mode = 1;
    world.respawn.respawn_queue.clear();

    og::sim::RespawnEntry ai_foe; // mode-2 AI replacement: hostile
    ai_foe.kind = 1;
    ai_foe.team = 1;
    ai_foe.ticks_left = 30;
    og::sim::RespawnEntry same_team; // the viewer's own team: never hostile
    same_team.kind = 1;
    same_team.team = 0;
    same_team.ticks_left = 5;
    og::sim::RespawnEntry hero; // different-color company hero: hostile
    hero.kind = 0;
    hero.team = 2;
    hero.ticks_left = 3;
    world.respawn.respawn_queue.push_back(ai_foe);
    world.respawn.respawn_queue.push_back(same_team);
    world.respawn.respawn_queue.push_back(hero);

    short pending = 0;
    short respawn = 0;
    std::uint32_t ticks = 0;
    bool counts_down = false;
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(1, static_cast<int>(pending)) << "the dormant foe";
    EXPECT_EQ(2, static_cast<int>(respawn))
        << "both different-color entries are hostile";
    EXPECT_EQ(3u, ticks) << "the hostile hero has the shortest timer";

    // PVP seating mode cannot change the hostility result.
    world.allied_mode = 0;
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(2, static_cast<int>(respawn));
    EXPECT_EQ(3u, ticks);

    // Engine off: leftover queue entries are ignored entirely.
    world.respawn_mode = 0;
    pending_hostile_wave_counts(world, controlp, pending, respawn, ticks, counts_down);
    EXPECT_EQ(1, static_cast<int>(pending));
    EXPECT_EQ(0, static_cast<int>(respawn));
    EXPECT_EQ(89u, ticks);

    world.respawn.respawn_queue = saved_queue;
    world.respawn_mode = saved_mode;
    world.allied_mode = saved_allied;
    world.set_level_tick_count(saved_ltc);
}

TEST_F(GladHud, score_panel_shows_next_wave_countdown_for_dormant_hostiles)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    HudObListSwap swap;
    GameWorld& world = s->world();
    const std::uint32_t saved_ltc = world.level_tick_count();

    auto control = make_player(0);
    auto awake_foe = make_living(FAMILY_ORC, 1);
    auto wave = make_living(FAMILY_ORC, 1);
    ASSERT_TRUE(control && awake_foe && wave);
    wave->set_spawn_delay(60);
    wave->set_dormant(true);

    walker* const controlp = control.get();
    walker* const wavep = wave.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);
    world.oblist.push_back(std::move(control));
    world.oblist.push_back(std::move(awake_foe));
    world.oblist.push_back(std::move(wave));

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;

    world.set_level_tick_count(12);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "next_wave awake=1 pending=1 secs=4"))
        << "one awake foe, one pending wave, 49 ticks -> 4 s at 12 Hz "
           "(4.08 s, to the nearest second; rounding up read 5)";

    // Once the wave wakes there is nothing pending: classic FOES readout,
    // no WAVE line.
    wavep->set_dormant(false);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(trace_contains("hud", "next_wave"));

    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    world.set_level_tick_count(saved_ltc);
}

// The endgame moment in respawn mode 2: the last live foe is dead, an AI
// replacement sits in the queue. The panel must show it as a pending wave
// (with the countdown) rather than a bare "FOES: 0" that never ends.
TEST_F(GladHud, score_panel_counts_respawn_pending_foe_in_wave)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    HudObListSwap swap;
    GameWorld& world = s->world();
    const short saved_mode = world.respawn_mode;
    const auto saved_queue = world.respawn.respawn_queue;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);
    world.oblist.push_back(std::move(control));

    world.respawn_mode = 2;
    world.respawn.respawn_queue.clear();
    og::sim::RespawnEntry entry;
    entry.kind = 1;
    entry.team = 1;
    entry.ticks_left = 55; // 4.58 s at 12 Hz -> 5 s, to the nearest second
    world.respawn.respawn_queue.push_back(entry);

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "next_wave awake=0 pending=1 secs=5"))
        << "a foe awaiting its respawn timer is a pending wave, not FOES: 0";

    // The end-of-level flush clears the queue (every end shape does): the
    // classic FOES readout returns with no WAVE line.
    world.respawn.respawn_queue.clear();
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(trace_contains("hud", "next_wave"));

    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    world.respawn.respawn_queue = saved_queue;
    world.respawn_mode = saved_mode;
}

// ---------------------------------------------------------------------------
// Disabled-special signifier: specials_disabled greys the SPC line
// ---------------------------------------------------------------------------

TEST_F(GladHud, score_panel_greys_special_line_when_specials_disabled)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    // MP well above the special cost: without the disabled flag this line
    // would draw in the normal text color, never RED, never GREY.
    controlp->stats()->set_magicpoints(80);
    controlp->stats()->set_max_magicpoints(80);
    controlp->stats()->set_special_cost(
        static_cast<int>(controlp->current_special()), 10);

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    v->control = controlp;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF; // no button box pixels
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_ON;      // keep the legacy SC/XP rows on
    v->prefs[PREF_FOES] = PREF_FOES_OFF;

    // The SPC line draws at (lm+2, bm-24) = (2, 176) for the full pane.
    const int spc_y = v->endy - 24;
    auto count_color_in_spc_row = [&](const std::array<unsigned char, 64000>& frame,
                                      unsigned char color) {
        int n = 0;
        for (int y = spc_y; y < spc_y + 8; ++y)
            for (int x = 2; x < 100; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] == color)
                    ++n;
        return n;
    };

    const unsigned char grey = canonical_palette_index(GREY);
    const unsigned char yellow = canonical_palette_index(YELLOW);

    // Baseline: specials enabled, plenty of MP -> normal color, no grey.
    controlp->set_specials_disabled(false);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(trace_contains("hud", "spc_disabled"));
    const auto enabled_frame = capture_rendered_frame(*s);
    EXPECT_EQ(0, count_color_in_spc_row(enabled_frame, grey))
        << "an enabled special must not draw grey";
    EXPECT_GT(count_color_in_spc_row(enabled_frame, yellow), 0)
        << "an enabled, affordable special draws in the normal text color";

    // Disabled: the same line renders GREY regardless of the full MP pool.
    controlp->set_specials_disabled(true);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "spc_disabled"))
        << "the grey path must be taken for a specials-disabled walker";
    const auto disabled_frame = capture_rendered_frame(*s);
    EXPECT_GT(count_color_in_spc_row(disabled_frame, grey), 0)
        << "the SPC line must render in GREY";
    EXPECT_EQ(0, count_color_in_spc_row(disabled_frame, yellow))
        << "no normal-color SPC pixels may remain when disabled";

    controlp->set_specials_disabled(false);
    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    v->prefs[PREF_OVERLAY] = old_pref_overlay;
}

// ---------------------------------------------------------------------------
// SCARED countdown: a forced flee (front COMMAND_WALK) shows its seconds left
// ---------------------------------------------------------------------------

TEST_F(GladHud, hud_scared_flee_ticks_reads_front_walk_command_only)
{
    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();

    // Calm walker: no commands, no countdown.
    controlp->stats()->clear_command();
    EXPECT_EQ(0, hud_scared_flee_ticks(controlp));

    // A forced walk (the ghost-scare / yell-for-help shape) is the state.
    controlp->stats()->force_command(COMMAND_WALK, 25, 1, 0);
    EXPECT_EQ(25, hud_scared_flee_ticks(controlp));
    controlp->stats()->clear_command();

    // A non-walk front command is not fear.
    controlp->stats()->force_command(COMMAND_FIRE, 10, 0, 0);
    EXPECT_EQ(0, hud_scared_flee_ticks(controlp));
    controlp->stats()->clear_command();

    // Dead and null viewers are calm.
    controlp->stats()->force_command(COMMAND_WALK, 25, 1, 0);
    controlp->set_dead(1);
    EXPECT_EQ(0, hud_scared_flee_ticks(controlp));
    controlp->set_dead(0);
    controlp->stats()->clear_command();
    EXPECT_EQ(0, hud_scared_flee_ticks(nullptr));
}

TEST_F(GladHud, score_panel_shows_scared_countdown_while_fleeing)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* controlp = control.get();
    controlp->set_user(0);
    controlp->set_team_num(0);
    controlp->set_dead(0);
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    v->control = controlp;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_OFF;

    // The countdown draws at (lm+2, tm+28), just below the HP/MP rows.
    const unsigned char red = canonical_palette_index(RED);
    auto count_red_in_row = [&](const std::array<unsigned char, 64000>& frame) {
        int n = 0;
        for (int y = 28; y < 36; ++y)
            for (int x = 2; x < 90; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] == red)
                    ++n;
        return n;
    };

    // Scared: a ghost-scare-shaped forced walk with 25 sim ticks left is
    // 2.08 s at the 12 Hz sim rate, which rounds to the nearest second, 2
    // (rounding up read 3).
    controlp->stats()->force_command(COMMAND_WALK, 25, 1, 0);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "scared ticks=25 secs=2"))
        << "25 forced-walk ticks -> 2 s at 12 Hz, to the nearest second";
    EXPECT_GT(count_red_in_row(capture_rendered_frame(*s)), 0)
        << "the SCARED line must paint red pixels below the status rows";

    // Calm again: the line disappears with the drained command queue.
    controlp->stats()->clear_command();
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(trace_contains("hud", "scared"))
        << "no countdown once the flee command is gone";
    EXPECT_EQ(0, count_red_in_row(capture_rendered_frame(*s)))
        << "the SCARED row must be clean when calm";

    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    v->prefs[PREF_OVERLAY] = old_pref_overlay;
}

// ---------------------------------------------------------------------------
// B4: one-shot "the way is clear" notice on level_done 0 -> 1
// ---------------------------------------------------------------------------

TEST_F(GladHud, way_clear_notice_fires_once_per_level_and_rearms_on_new_level)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    GameWorld& world = s->world();
    const int saved_id = world.id;
    const std::uint32_t saved_tick = world.tick_count_;
    const short saved_done = world.level_done;

    for (short i = 0; i < s->numviews; i++)
        s->viewob[i]->clear_text();
    trace_clear();

    static const char* const kWayClearText = "The way is clear -- you may exit";
    const auto view_has_way_clear_text = [&]() {
        for (int slot = 0; slot < MAX_MESSAGES; ++slot)
            if (v->textlist[slot] == kWayClearText)
                return true;
        return false;
    };

    // Mid-level: hostiles alive (level_done == 0). No announcement.
    world.id = 4242;
    world.tick_count_ = 10;
    world.level_done = 0;
    ASSERT_TRUE(s->redraw());
    EXPECT_FALSE(trace_contains("hud", "way_clear"));
    EXPECT_FALSE(view_has_way_clear_text());

    // Foes cleared with a live exit: the sim flips level_done to 1.
    world.level_done = 1;
    world.tick_count_ = 11;
    ASSERT_TRUE(s->redraw());
    EXPECT_TRUE(trace_contains("hud", "way_clear"));
    EXPECT_TRUE(view_has_way_clear_text())
        << "the one-shot notice must be queued on the view";

    // One-shot: another 0 -> 1 swing on the SAME level must not re-fire.
    trace_clear();
    world.level_done = 0;
    world.tick_count_ = 12;
    ASSERT_TRUE(s->redraw());
    world.level_done = 1;
    world.tick_count_ = 13;
    ASSERT_TRUE(s->redraw());
    EXPECT_FALSE(trace_contains("hud", "way_clear"));

    // A new level id re-arms the latch.
    trace_clear();
    world.id = 4243;
    world.tick_count_ = 5;
    world.level_done = 0;
    ASSERT_TRUE(s->redraw());
    world.level_done = 1;
    world.tick_count_ = 6;
    ASSERT_TRUE(s->redraw());
    EXPECT_TRUE(trace_contains("hud", "way_clear"));

    for (short i = 0; i < s->numviews; i++)
        s->viewob[i]->clear_text();
    world.id = saved_id;
    world.tick_count_ = saved_tick;
    world.level_done = saved_done;
}

// ---------------------------------------------------------------------------
// floor_hud_label (feature B): the pure shared formatter (D5). Every HUD
// surface (SDL FOES-box row, curses status line) draws exactly this string,
// so the format pins live here once.

TEST(FloorHudLabel, empty_on_single_floor)
{
    GameWorld w(0);
    EXPECT_EQ("", floor_hud_label(w));
}

TEST(FloorHudLabel, tower_single_story_shows_absolute_floor)
{
    GameWorld w(0);
    w.type = SCEN_TYPE_TOWER;
    w.id = 723; // Tower floor 23 (id = kTowerGateLevel + N)
    EXPECT_EQ("FLR: 23", floor_hud_label(w));
}

TEST(FloorHudLabel, tower_gate_is_unlabeled)
{
    // The Gate (id == kTowerGateLevel) is floor 0 of the climb, not a
    // numbered floor: it falls through to the non-tower branch.
    GameWorld w(0);
    w.type = SCEN_TYPE_TOWER;
    w.id = og::kTowerGateLevel;
    EXPECT_EQ("", floor_hud_label(w));
}

// ---------------------------------------------------------------------------
// The FLR row in the PREF_FOES box (feature B, SDL surface).

TEST_F(GladHud, score_panel_shows_floor_indicator_in_a_stack)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    HudObListSwap swap;
    HudStack stack(3);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);
    stack.level(1).oblist.push_back(std::move(control)); // the middle story

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "FLR: 2/3"))
        << "the shared label for the middle level of 3 reaches the panel";

    // The box grows one row (bottom edge 16 -> 24) and the FLR text renders
    // in the new last row: pixels must appear in the extension band.
    const auto frame = capture_rendered_frame(*s);
    // Zero overscan in the default build: tm == yloc == 0, rm == 320.
    const int tm = 0;
    const int rm = 320;
    bool extension_has_pixels = false;
    for (int y = tm + 17; y <= tm + 24 && !extension_has_pixels; ++y)
        for (int x = rm - 57; x <= rm - 2; ++x)
            if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
            {
                extension_has_pixels = true;
                break;
            }
    EXPECT_TRUE(extension_has_pixels)
        << "FLR row (box extension y[" << tm + 17 << "," << tm + 24
        << "]) should have drawn";

    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    v->prefs[PREF_OVERLAY] = old_pref_overlay;
}

TEST_F(GladHud, score_panel_floor_row_absent_single_floor)
{
    // Byte-identity witness: on a level outside a stack the label is empty, the
    // box keeps its classic 16px height, and the extension band stays clean.
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    HudObListSwap swap;
    GameWorld& world = s->world();
    ASSERT_EQ("", floor_hud_label(world)) << "fixture must be a lone level";

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);
    world.oblist.push_back(std::move(control));

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(trace_contains("hud", "floor "))
        << "no FLR row trace on a level outside a stack";

    const auto frame = capture_rendered_frame(*s);
    // Zero overscan in the default build: tm == yloc == 0, rm == 320.
    const int tm = 0;
    const int rm = 320;
    for (int y = tm + 17; y <= tm + 24; ++y)
        for (int x = rm - 57; x <= rm - 2; ++x)
            ASSERT_EQ(0, static_cast<int>(
                          frame[static_cast<std::size_t>(y * 320 + x)]))
                << "pixel at (" << x << "," << y
                << ") must stay clean: a lone level's frames are byte-identical";

    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    v->prefs[PREF_OVERLAY] = old_pref_overlay;
}

// The TEAM/FOES counter box is anchored to the TOP of its pane: TEAM at
// (rm-55, tm+2), FOES at (rm-55, tm+10), inside the box tm+1..tm+16. The
// 2013 touch build drew both rows 52 px lower (`tm+2 + 44 + 8`) behind a
// retired touch-build `#ifndef` fork that no configured build ever selected;
// the fork is gone (PR #292), so the surviving arm is the only geometry and
// the band 52 px below it must stay empty.
TEST_F(GladHud, team_row_sits_at_the_pane_top)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "the pane geometry below assumes the single-view layout";

    HudObListSwap swap;
    GameWorld& world = s->world();
    ASSERT_EQ("", floor_hud_label(world)) << "no FLR row: the box keeps its 16px height";

    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    auto foe = make_living(FAMILY_ORC, 1);
    ASSERT_NE(nullptr, foe);
    world.oblist.push_back(std::move(foe));

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    struct PrefRestore {
        viewscreen* view; walker* control;
        char life, score, foes, overlay;
        ~PrefRestore()
        {
            view->control = control;
            view->prefs[PREF_LIFE] = life;
            view->prefs[PREF_SCORE] = score;
            view->prefs[PREF_FOES] = foes;
            view->prefs[PREF_OVERLAY] = overlay;
        }
    } restore{v, old_control, old_pref_life, old_pref_score, old_pref_foes,
              old_pref_overlay};

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // the count-up consumes rng()
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    // Zero overscan in the default build, so these are the viewport's own
    // edges -- the same lm/tm/rm/bm score_panel computes.
    const int tm = v->yloc;
    const int rm = v->endx;
    // PREF_OVERLAY_ON draws the box, and the box colour is what picks the
    // text colour (score_panel.cpp: draw_button ? DARK_BLUE : YELLOW).
    const unsigned char text_color = static_cast<unsigned char>(DARK_BLUE);

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    ASSERT_FALSE(trace_contains("hud", "next_wave"))
        << "no pending wave: the box must keep its two-row height";
    const auto actual = capture_rendered_frame(*s);

    // Redraw the counter box by hand at the surviving arm's coordinates and
    // demand the pixels match exactly: position, colour and text all pinned.
    const std::string team_text =
        "TEAM: " + std::to_string(
            static_cast<int>(remaining_team(s, static_cast<char>(0))));
    const std::string foes_text =
        "FOES: " + std::to_string(
            static_cast<int>(remaining_foes(s, controlp)));
    ASSERT_EQ("TEAM: 1", team_text) << "one living team-0 walker: the control";
    ASSERT_EQ("FOES: 1", foes_text) << "one living hostile walker";

    s->clearbuffer();
    s->draw_button(rm - 57, tm + 1, rm - 2, tm + 16, 1, 1);
    s->text_normal.write_xy(rm - 55, tm + 2, team_text.c_str(), text_color,
                            static_cast<short>(1));
    s->text_normal.write_xy(rm - 55, tm + 10, foes_text.c_str(), text_color,
                            static_cast<short>(1));
    const auto expected = capture_rendered_frame(*s);

    std::vector<unsigned char> actual_box;
    std::vector<unsigned char> expected_box;
    for (int y = tm + 1; y <= tm + 16; ++y)
        for (int x = rm - 57; x <= rm - 2; ++x)
        {
            const std::size_t offset = static_cast<std::size_t>(y * 320 + x);
            actual_box.push_back(actual[offset]);
            expected_box.push_back(expected[offset]);
        }
    EXPECT_EQ(expected_box, actual_box)
        << "the counter box must render TEAM at (" << rm - 55 << ","
        << tm + 2 << ") and FOES at (" << rm - 55 << "," << tm + 10 << ")";

    // The retired touch arm's rows: TEAM at tm+2+44+8 spans y in [tm+54,
    // tm+60). Nothing draws there now, so any ink is the dead geometry
    // coming back.
    for (int y = tm + 54; y < tm + 60; ++y)
        for (int x = rm - 55; x < rm - 2; ++x)
            ASSERT_EQ(0, static_cast<int>(
                          actual[static_cast<std::size_t>(y * 320 + x)]))
                << "pixel at (" << x << "," << y << ") must stay clean: the"
                << " counter rows belong at the pane top, not 52px down";
}

// FFA reseats every fighter onto its own band byte, kFfaTeamBase + c
// (16..31, core/constants.h), which is above MAX_TEAM. The HUD's TEAM row
// clamps junk mirror bytes (> MAX_TEAM) to team 0, but a scoring identity
// is not junk: an FFA fighter's TEAM counts its own band, never team 0's
// roster. Positive control in the same world: a team-0 control counts all
// three team-0 walkers. (Team 255 -> 0 stays pinned by
// score_panel_sanitizes_mirrored_identity_and_special_metadata.)
TEST_F(GladHud, ffa_band_team_row_counts_the_fighter_band_not_team_zero)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "the pane geometry below assumes the single-view layout";

    HudObListSwap swap;
    GameWorld& world = s->world();
    ASSERT_EQ("", floor_hud_label(world)) << "no FLR row: the box keeps its 16px height";

    constexpr unsigned char kBandTeam =
        static_cast<unsigned char>(kFfaTeamBase + 1);
    static_assert(kBandTeam > MAX_TEAM, "the band byte must exceed MAX_TEAM");
    auto control = make_player(kBandTeam);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    for (int i = 0; i < 2; ++i)
    {
        auto ally = make_living(FAMILY_SOLDIER, 0);
        ASSERT_NE(nullptr, ally);
        world.oblist.push_back(std::move(ally));
    }
    auto foe = make_living(FAMILY_ORC, 1);
    ASSERT_NE(nullptr, foe);
    world.oblist.push_back(std::move(foe));

    struct PrefRestore {
        viewscreen* view; walker* control;
        char life, score, foes, overlay;
        ~PrefRestore()
        {
            view->control = control;
            view->prefs[PREF_LIFE] = life;
            view->prefs[PREF_SCORE] = score;
            view->prefs[PREF_FOES] = foes;
            view->prefs[PREF_OVERLAY] = overlay;
        }
    } restore{v, v->control, v->prefs[PREF_LIFE], v->prefs[PREF_SCORE],
              v->prefs[PREF_FOES], v->prefs[PREF_OVERLAY]};

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // the count-up consumes rng()
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    const int tm = v->yloc;
    const int rm = v->endx;
    const unsigned char text_color = static_cast<unsigned char>(DARK_BLUE);

    // Draw the HUD, then redraw the counter box by hand with the expected
    // rows and demand the box pixels match exactly.
    const auto box_matches = [&](const std::string& team_text) {
        const std::string foes_text =
            "FOES: " + std::to_string(
                static_cast<int>(remaining_foes(s, controlp)));
        trace_clear();
        s->clearbuffer();
        EXPECT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
        const auto actual = capture_rendered_frame(*s);
        s->clearbuffer();
        s->draw_button(rm - 57, tm + 1, rm - 2, tm + 16, 1, 1);
        s->text_normal.write_xy(rm - 55, tm + 2, team_text.c_str(),
                                text_color, static_cast<short>(1));
        s->text_normal.write_xy(rm - 55, tm + 10, foes_text.c_str(),
                                text_color, static_cast<short>(1));
        const auto expected = capture_rendered_frame(*s);
        for (int y = tm + 1; y <= tm + 16; ++y)
            for (int x = rm - 57; x <= rm - 2; ++x)
            {
                const std::size_t offset = static_cast<std::size_t>(y * 320 + x);
                if (actual[offset] != expected[offset])
                    return false;
            }
        return true;
    };

    ASSERT_EQ(1, static_cast<int>(remaining_team(s, static_cast<char>(kBandTeam))))
        << "the band holds exactly the control";
    ASSERT_EQ(3, static_cast<int>(remaining_foes(s, controlp)))
        << "an FFA fighter's foes: both team-0 soldiers and the orc";
    EXPECT_TRUE(box_matches("TEAM: 1"))
        << "an FFA fighter (team byte " << static_cast<int>(kBandTeam)
        << ") must count its own band, not team 0's two soldiers";

    controlp->set_team_num(0);
    ASSERT_EQ(1, static_cast<int>(remaining_foes(s, controlp)))
        << "a team-0 control's foes: the orc";
    EXPECT_TRUE(box_matches("TEAM: 3"))
        << "a team-0 control counts itself and both team-0 soldiers";
}


TEST_F(GladHud, fps_overlay_clears_extended_foes_counter)
{
    // Clone of fps_overlay_clears_foes_counter on a stack of two levels: the
    // FLR row grows the counter box to tm+24, and the dynamically-placed FPS
    // overlay must move strictly below the taller box.
    struct ShowFpsGuard {
        ~ShowFpsGuard() { og::runtime::current_session->show_fps_ = false; }
    } guard;

    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    HudObListSwap swap;
    HudStack stack(2);
    GameWorld& world = s->world();

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(30);
    controlp->stats()->set_max_magicpoints(80);
    world.oblist.push_back(std::move(control));

    walker* const old_control = v->control;
    const char old_pref_life = v->prefs[PREF_LIFE];
    const char old_pref_score = v->prefs[PREF_SCORE];
    const char old_pref_foes = v->prefs[PREF_FOES];
    const char old_pref_overlay = v->prefs[PREF_OVERLAY];
    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // score count-up uses rng(); keep off
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    // Extended box bottom: 16 (classic) + 8 (FLR row) with no wave pending.
    const int kExtendedBoxBottom = 24; // zero overscan in the default build

    og::runtime::current_session->show_fps_ = false;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    const auto frame_without = capture_rendered_frame(*s);

    og::runtime::current_session->show_fps_ = true;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    const auto frame_with = capture_rendered_frame(*s);

    bool overlay_drew = false;
    for (int y = 0; y < 200; ++y)
    {
        for (int x = 0; x < 320; ++x)
        {
            const std::size_t i = static_cast<std::size_t>(y * 320 + x);
            if (frame_with[i] == frame_without[i])
                continue;
            overlay_drew = true;
            ASSERT_GT(y, kExtendedBoxBottom)
                << "FPS overlay pixel at (" << x << "," << y
                << ") overlaps the extended counter box (bottom "
                << kExtendedBoxBottom << ")";
        }
    }
    ASSERT_TRUE(overlay_drew) << "FPS overlay should have rendered some pixels";

    og::runtime::current_session->show_fps_ = false;
    v->control = old_control;
    v->prefs[PREF_LIFE] = old_pref_life;
    v->prefs[PREF_SCORE] = old_pref_score;
    v->prefs[PREF_FOES] = old_pref_foes;
    v->prefs[PREF_OVERLAY] = old_pref_overlay;
}


// #232: the frozen-time countdown is HUD state read off world.enemy_freeze
// every frame, not a notification pushed into the message feed (where it
// used to evict every other line for the whole freeze). The cell is
// left-anchored at lm+4 on the bm-34 row — the band the classic HUD's
// top-left column and its bottom-left score box both leave free.
TEST_F(GladHud, freeze_countdown_cell_draws_from_enemy_freeze)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    HudObListSwap swap;
    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    GameWorld& world = s->world();
    FreezeGuard freeze_guard(world);
    ViewHudStateGuard view_guard(*v);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    v->control = controlp;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // the score count-up uses rng()

    // "TIME LEFT: 3s" (30 ticks, 2.5 s, to the nearest second) at 6px per
    // glyph, 13 glyphs, on the 6px-tall text row at bm-34.
    const int cell_x0 = v->xloc + 2; // the classic HUD block's left column
    const int cell_x1 = cell_x0 + 13 * 6;
    const int cell_y0 = v->endy - 34;
    const int cell_y1 = cell_y0 + 6;
    const auto cell_has_pixels = [&](const std::array<unsigned char, 64000>& frame) {
        for (int y = cell_y0; y < cell_y1; ++y)
            for (int x = cell_x0; x < cell_x1; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };

    world.enemy_freeze = 0;
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(cell_has_pixels(capture_rendered_frame(*s)))
        << "no countdown cell without an active freeze";

    world.enemy_freeze = 30;
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(cell_has_pixels(capture_rendered_frame(*s)))
        << "an active freeze must draw the countdown cell";
    const std::string freeze_drawn = "freeze_countdown left=30 secs=3 row=" +
                                     std::to_string(cell_y0) +
                                     " text=TIME LEFT: 3s";
    EXPECT_TRUE(trace_contains("hud", freeze_drawn.c_str()))
        << "the cell shows the freeze in seconds, not ticks";

    // A view with no HUD of its own (a spectator camera watching an AI body)
    // draws no cell either: it belongs to the classic HUD block.
    controlp->set_user(-1);
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_FALSE(cell_has_pixels(capture_rendered_frame(*s)))
        << "the cell rides the classic HUD gate, not the bare viewport";
    controlp->set_user(0);
}

// The cell may never land on the notification banner, which owns
// viewport-local rows 30..59 in EVERY pane however short the pane is. The
// legacy PREF_VIEW inset modes are the short ones (1p mode 4 leaves 80
// scanlines, 2p/3p mode 4 leaves 72), and a quadrant pane is narrow enough
// for the string to reach the radar block in the bottom-right corner.
TEST_F(GladHud, freeze_countdown_cell_never_lands_on_the_notification_feed)
{
    HudObListSwap swap;
    screen* const s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s->viewob[0] != nullptr);

    GameWorld& world = s->world();
    FreezeGuard freeze_guard(world);
    ViewCountGuard view_count_guard(*s);

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));

    // Counts every pixel the freeze adds to the frame and pins each of them
    // outside the feed band and the radar block of every live pane.
    int freeze_pixels = 0;
    const auto probe_freeze_pixels = [&](const char* what,
                                        std::int32_t freeze_left = 30) {
        freeze_pixels = 0;
        for (int i = 0; i < s->numviews; ++i)
        {
            ASSERT_TRUE(s->viewob[i] != nullptr) << what;
            s->viewob[i]->control = controlp;
            s->viewob[i]->prefs[PREF_SCORE] = PREF_SCORE_OFF;
        }

        world.enemy_freeze = 0;
        s->clearbuffer();
        ASSERT_EQ(1, (int)new_score_panel(s, 1)) << what;
        const auto without = capture_rendered_frame(*s);

        world.enemy_freeze = freeze_left;
        s->clearbuffer();
        ASSERT_EQ(1, (int)new_score_panel(s, 1)) << what;
        const auto with = capture_rendered_frame(*s);

        for (int y = 0; y < 200; ++y)
        {
            for (int x = 0; x < 320; ++x)
            {
                const std::size_t i = static_cast<std::size_t>(y * 320 + x);
                if (with[i] == without[i])
                    continue;
                ++freeze_pixels;
                for (int view = 0; view < s->numviews; ++view)
                {
                    const viewscreen& pane = *s->viewob[view];
                    const bool in_pane = x >= pane.xloc && x <= pane.endx &&
                                         y >= pane.yloc && y <= pane.endy;
                    if (!in_pane)
                        continue;
                    ASSERT_FALSE(y >= pane.yloc + 30 &&
                                 y < pane.yloc + 30 + MAX_MESSAGES * 6)
                        << what << ": freeze pixel at (" << x << "," << y
                        << ") is inside view " << view
                        << "'s notification feed band";
                    ASSERT_FALSE(x > pane.endx - 64 && y > pane.endy - 48)
                        << what << ": freeze pixel at (" << x << "," << y
                        << ") is inside view " << view << "'s radar block";
                }
            }
        }
    };

    // The HUD lays itself out from prefs[PREF_VIEW] (ScopedGameplayUiViewLayout),
    // so the pref and the view geometry have to be moved together.
    const auto set_view_mode = [](viewscreen& view, signed char mode) {
        view.prefs[PREF_VIEW] = mode;
        view.resize(static_cast<char>(mode));
    };

    {
        ViewHudStateGuard view_guard(*s->viewob[0]);

        // Full screen: the cell draws, clear of both.
        set_view_mode(*s->viewob[0], PREF_VIEW_FULL);
        probe_freeze_pixels("1p full");
        EXPECT_GT(freeze_pixels, 0)
            << "a full-screen pane has room for the cell";

        // 1p PREF_VIEW mode 4: an 80-scanline pane, where the old fixed bm-34
        // row (y=46) sat squarely on the feed. Nothing may be drawn at all.
        set_view_mode(*s->viewob[0], PREF_VIEW_3);
        probe_freeze_pixels("1p view3");
        EXPECT_EQ(0, freeze_pixels)
            << "a pane with no clear row between feed and score box draws "
               "nothing";
    }

    // Three-way split in PREF_VIEW mode 1: 100px-wide columns, where the full
    // string would run straight into the radar block. The cell shortens
    // instead of overlapping it. ready_for_battle rebuilds the views, so
    // nothing may hold a reference to the old ones from here on.
    s->ready_for_battle(3);
    ASSERT_EQ(3, static_cast<int>(s->numviews));
    for (int i = 0; i < s->numviews; ++i)
    {
        ASSERT_TRUE(s->viewob[i] != nullptr);
        set_view_mode(*s->viewob[i], PREF_VIEW_PANELS);
    }
    probe_freeze_pixels("3p panels");
    EXPECT_GT(freeze_pixels, 0)
        << "a narrow column still gets the short-form cell";

    // The same column cannot hold a two-digit countdown even shortened
    // (300 ticks is "T: 25s", 36px against 32px of room; 30 ticks above is
    // "T: 3s", 30px), and overlapping the radar is not an option: it draws
    // nothing until the counter comes back down.
    probe_freeze_pixels("3p panels, three digits", 300);
    EXPECT_EQ(0, freeze_pixels)
        << "a column with no room for the short form draws nothing";

    // Four-way split: 159x99 quadrants, each with its own feed band and its
    // own radar block in the bottom-right corner.
    s->ready_for_battle(4);
    ASSERT_EQ(4, static_cast<int>(s->numviews));
    for (int i = 0; i < s->numviews; ++i)
    {
        ASSERT_TRUE(s->viewob[i] != nullptr);
        set_view_mode(*s->viewob[i], PREF_VIEW_FULL);
    }
    probe_freeze_pixels("4p quadrants");
    EXPECT_GT(freeze_pixels, 0)
        << "a quadrant pane still has room for the cell";
}

// ---------------------------------------------------------------------------
// The seat's own countdown (the kits' POSSESS, PHASE, DIG IN, REASSEMBLE,
// IMMOLATE, LEGION and the classic timers), drawn in the frozen-time cell's manner:
// the same left column and row rules, in seconds, read off the mirror
// through og::sim::seat_timer.

namespace {

// The setting, restored from a destructor like FreezeGuard.
struct NewSpecialsGuard
{
    GameWorld& world;
    short saved;
    explicit NewSpecialsGuard(GameWorld& w) : world(w), saved(w.new_specials) {}
    ~NewSpecialsGuard() { world.new_specials = saved; }
};

// A possessed body's clock on `w` without a rider: the model reads the
// host's link and ticks, which is all the HUD needs.
void stage_possession(walker& w, std::int16_t ticks)
{
    w.set_possess_link(0xBEEFu);
    w.set_possess_ticks(ticks);
}

} // namespace

// "POSSESS: 60s" at the frozen-time cell's spot (lm+2, bm-34), YELLOW, for a
// seat whose body is possessed; nothing with the setting off, nothing for a
// view with no HUD of its own, nothing when no clock runs.
//
// RED (run by hand): the row rule in draw_seat_timer replaced by a constant
// `bm - 60` -> the cell probe at bm-34 finds no pixels and the trace reads
// row=<bm-60>.
TEST_F(GladHud, seat_timer_cell_draws_in_the_freeze_cells_manner)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    HudObListSwap swap;
    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_TRUE(v != nullptr);

    GameWorld& world = s->world();
    FreezeGuard freeze_guard(world);
    NewSpecialsGuard specials_guard(world);
    ViewHudStateGuard view_guard(*v);
    world.enemy_freeze = 0;
    world.new_specials = 1;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    v->control = controlp;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // the score count-up uses rng()

    // "POSSESS: 60s" at 6px per glyph, on the 6px-tall text row at bm-34.
    const int cell_x0 = v->xloc + 2;
    const int cell_x1 = cell_x0 + 12 * 6;
    const int cell_y0 = v->endy - 34;
    const int cell_y1 = cell_y0 + 6;
    const auto cell_has_pixels = [&](const std::array<unsigned char, 64000>& frame) {
        for (int y = cell_y0; y < cell_y1; ++y)
            for (int x = cell_x0; x < cell_x1; ++x)
                if (frame[static_cast<std::size_t>(y * 320 + x)] != 0)
                    return true;
        return false;
    };
    const auto draw = [&]() {
        s->clearbuffer();
        EXPECT_EQ(1, (int)new_score_panel(s, 1));
        return capture_rendered_frame(*s);
    };

    trace_clear();
    EXPECT_FALSE(cell_has_pixels(draw())) << "no cell with no clock running";
    EXPECT_FALSE(trace_contains("hud", "seat_timer"));

    stage_possession(*controlp, 720);
    trace_clear();
    const auto frame = draw();
    EXPECT_TRUE(cell_has_pixels(frame)) << "a possessed seat's clock draws";
    const std::string drawn = "seat_timer label=POSSESS ticks=720 secs=60 row=" +
                              std::to_string(cell_y0) + " text=POSSESS: 60s";
    EXPECT_TRUE(trace_contains("hud", drawn.c_str()))
        << "the cell says POSSESS: 60s on the frozen-time row";
    bool yellow = false;
    for (int y = cell_y0; y < cell_y1; ++y)
        for (int x = cell_x0; x < cell_x1; ++x)
            yellow = yellow || frame[static_cast<std::size_t>(y * 320 + x)] ==
                                   canonical_palette_index(YELLOW);
    EXPECT_TRUE(yellow) << "in the frozen-time cell's YELLOW";

    world.new_specials = 0;
    EXPECT_FALSE(cell_has_pixels(draw()))
        << "with the setting off a kit's possession is not shown";

    // With the setting off the classic timers still draw: an invisible seat
    // (the thief's cloak, the potion) sees its clock.
    // RED (run by hand): the classic offers dropped from seat_timer (the old
    // OFF return put back) -> no pixels and no trace here.
    controlp->set_possess_link(0u);
    controlp->set_possess_ticks(0);
    controlp->set_invisibility_left(240);
    trace_clear();
    EXPECT_TRUE(cell_has_pixels(draw()))
        << "a classic timer draws with the setting off";
    const std::string unseen = "seat_timer label=INVISIBLE ticks=240 secs=20 row=" +
                               std::to_string(cell_y0);
    EXPECT_TRUE(trace_contains("hud", unseen.c_str()))
        << "the cell says INVISIBLE: 20s on the frozen-time row";
    controlp->set_invisibility_left(0);
    stage_possession(*controlp, 720);
    world.new_specials = 1;

    controlp->set_user(-1);
    EXPECT_FALSE(cell_has_pixels(draw()))
        << "the cell rides the classic HUD gate, like the frozen-time cell";
    controlp->set_user(0);
}

// A running time freeze keeps its row (the world's clock, the classic one)
// and the seat's cell takes the row above it when the pane has one; a
// quadrant pane has none, so there the seat's cell yields to the freeze.
//
// RED (run by hand): `row -= 6` made `row -= 0` -> the seat's cell draws on
// the freeze's own row and the trace reads row=<bm-34> for the seat.
TEST_F(GladHud, seat_timer_cell_steps_above_a_running_freeze)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    HudObListSwap swap;
    screen* const s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s->viewob[0] != nullptr);

    GameWorld& world = s->world();
    FreezeGuard freeze_guard(world);
    NewSpecialsGuard specials_guard(world);
    ViewCountGuard view_count_guard(*s);
    world.new_specials = 1;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    stage_possession(*controlp, 300);

    {
        viewscreen* const v = s->viewob[0].get();
        ViewHudStateGuard view_guard(*v);
        v->control = controlp;
        v->prefs[PREF_SCORE] = PREF_SCORE_OFF;

        world.enemy_freeze = 30;
        trace_clear();
        s->clearbuffer();
        ASSERT_EQ(1, (int)new_score_panel(s, 1));
        const std::string freeze_row =
            "freeze_countdown left=30 secs=3 row=" +
            std::to_string(v->endy - 34);
        const std::string seat_row = "seat_timer label=POSSESS ticks=300 secs=25 row=" +
                                     std::to_string(v->endy - 40);
        EXPECT_TRUE(trace_contains("hud", freeze_row.c_str()))
            << "the freeze keeps its row";
        EXPECT_TRUE(trace_contains("hud", seat_row.c_str()))
            << "the seat's cell sits one row above it";
        const auto frame = capture_rendered_frame(*s);
        int seat_ink = 0;
        for (int y = v->endy - 40; y < v->endy - 34; ++y)
            for (int x = v->xloc + 2; x < v->xloc + 2 + 12 * 6; ++x)
                seat_ink += frame[static_cast<std::size_t>(y * 320 + x)] != 0;
        EXPECT_GT(seat_ink, 0) << "and paints there";
    }

    // Four quadrants: the freeze's row is the only clear one.
    s->ready_for_battle(4);
    ASSERT_EQ(4, static_cast<int>(s->numviews));
    for (int i = 0; i < s->numviews; ++i)
    {
        ASSERT_TRUE(s->viewob[i] != nullptr);
        s->viewob[i]->control = controlp;
        s->viewob[i]->prefs[PREF_SCORE] = PREF_SCORE_OFF;
        s->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
        s->viewob[i]->resize(static_cast<char>(PREF_VIEW_FULL));
    }
    world.enemy_freeze = 30; // ready_for_battle starts a fresh battle
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "freeze_countdown left=30"));
    EXPECT_TRUE(trace_contains("hud", "seat_timer_suppressed label=POSSESS row="))
        << "a quadrant has no row above the freeze: the seat's cell yields";
    EXPECT_FALSE(trace_contains("hud", "seat_timer label=POSSESS"));

    world.enemy_freeze = 0;
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, (int)new_score_panel(s, 1));
    EXPECT_TRUE(trace_contains("hud", "seat_timer label=POSSESS ticks=300"))
        << "with no freeze the quadrant has room for the seat's cell";
    for (int i = 0; i < s->numviews; ++i)
        s->viewob[i]->control = nullptr;
}

// The seat's cell is held to the frozen-time cell's limits: never on the
// notification feed, never on the radar block, the label dropped in a
// narrow column and the whole cell dropped when even the seconds do not
// fit.
//
// RED (run by hand): the `row + 6 > bm - 26` suppression removed -> the
// 1p view3 probe paints on the feed band (the band assertion fires).
TEST_F(GladHud, seat_timer_cell_never_lands_on_the_notification_feed)
{
    HudObListSwap swap;
    screen* const s = og::runtime::current_session->myscreen_;
    ASSERT_TRUE(s->viewob[0] != nullptr);

    GameWorld& world = s->world();
    FreezeGuard freeze_guard(world);
    NewSpecialsGuard specials_guard(world);
    ViewCountGuard view_count_guard(*s);
    world.enemy_freeze = 0;

    auto control = make_player(0);
    ASSERT_TRUE(control != nullptr);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    stage_possession(*controlp, 720);

    // Counts the pixels the running clock adds (the seat's cell is the only
    // thing it adds here) and pins each outside the feed band and radar
    // block. The "without" frame zeroes the clocks this test stages (the
    // possession and the speed bonus) and the "with" frame puts them back.
    int seat_pixels = 0;
    world.new_specials = 1;
    const auto probe = [&](const char* what) {
        seat_pixels = 0;
        for (int i = 0; i < s->numviews; ++i)
        {
            ASSERT_TRUE(s->viewob[i] != nullptr) << what;
            s->viewob[i]->control = controlp;
            s->viewob[i]->prefs[PREF_SCORE] = PREF_SCORE_OFF;
        }
        const std::uint32_t link = controlp->possess_link();
        const auto ticks = controlp->possess_ticks();
        const auto speed = controlp->speed_bonus_left();
        controlp->set_possess_link(0u);
        controlp->set_possess_ticks(0);
        controlp->set_speed_bonus_left(0);
        s->clearbuffer();
        ASSERT_EQ(1, (int)new_score_panel(s, 1)) << what;
        const auto without = capture_rendered_frame(*s);
        controlp->set_possess_link(link);
        controlp->set_possess_ticks(ticks);
        controlp->set_speed_bonus_left(speed);
        s->clearbuffer();
        ASSERT_EQ(1, (int)new_score_panel(s, 1)) << what;
        const auto with = capture_rendered_frame(*s);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 320; ++x)
            {
                const std::size_t i = static_cast<std::size_t>(y * 320 + x);
                if (with[i] == without[i])
                    continue;
                ++seat_pixels;
                for (int view = 0; view < s->numviews; ++view)
                {
                    const viewscreen& pane = *s->viewob[view];
                    if (x < pane.xloc || x > pane.endx || y < pane.yloc ||
                        y > pane.endy)
                        continue;
                    ASSERT_FALSE(y >= pane.yloc + 30 &&
                                 y < pane.yloc + 30 + MAX_MESSAGES * 6)
                        << what << ": seat pixel at (" << x << "," << y
                        << ") is inside view " << view << "'s feed band";
                    ASSERT_FALSE(x > pane.endx - 64 && y > pane.endy - 48)
                        << what << ": seat pixel at (" << x << "," << y
                        << ") is inside view " << view << "'s radar block";
                }
            }
    };
    const auto set_view_mode = [](viewscreen& view, signed char mode) {
        view.prefs[PREF_VIEW] = mode;
        view.resize(static_cast<char>(mode));
    };

    {
        ViewHudStateGuard view_guard(*s->viewob[0]);
        set_view_mode(*s->viewob[0], PREF_VIEW_FULL);
        probe("1p full");
        EXPECT_GT(seat_pixels, 0) << "a full-screen pane has room";

        set_view_mode(*s->viewob[0], PREF_VIEW_3);
        trace_clear();
        probe("1p view3");
        EXPECT_EQ(0, seat_pixels)
            << "no clear row between feed and score box: nothing drawn";
        EXPECT_TRUE(trace_contains("hud", "seat_timer_suppressed label=POSSESS row="));
    }

    // 100px columns: "POSSESS: 60s" would reach the radar; "60s" fits.
    s->ready_for_battle(3);
    ASSERT_EQ(3, static_cast<int>(s->numviews));
    for (int i = 0; i < s->numviews; ++i)
    {
        ASSERT_TRUE(s->viewob[i] != nullptr);
        set_view_mode(*s->viewob[i], PREF_VIEW_PANELS);
    }
    trace_clear();
    probe("3p panels");
    EXPECT_GT(seat_pixels, 0) << "a narrow column gets the seconds alone";
    EXPECT_TRUE(trace_contains("hud", "secs=60 row="));
    EXPECT_TRUE(trace_contains("hud", " text=60s"))
        << "the label is dropped before the cell is";

    // A clock too long even for its seconds (a stack of speed potions read
    // as 10000 s, 119999 ticks to the nearest second: 36px against 32px of
    // room) draws nothing.
    controlp->set_possess_link(0u);
    controlp->set_possess_ticks(0);
    controlp->set_speed_bonus_left(119999);
    EXPECT_EQ(119999, og::sim::seat_timer(world, *controlp).ticks);
    EXPECT_EQ(10000, og::sim::timer_seconds(119999));
    trace_clear();
    probe("3p panels, five-digit seconds");
    EXPECT_EQ(0, seat_pixels) << "no room even for the seconds: nothing";
    EXPECT_TRUE(trace_contains("hud", "seat_timer_suppressed label=HASTE x="));

    controlp->set_speed_bonus_left(0);
    stage_possession(*controlp, 720);
    s->ready_for_battle(4);
    ASSERT_EQ(4, static_cast<int>(s->numviews));
    for (int i = 0; i < s->numviews; ++i)
    {
        ASSERT_TRUE(s->viewob[i] != nullptr);
        set_view_mode(*s->viewob[i], PREF_VIEW_FULL);
    }
    probe("4p quadrants");
    EXPECT_GT(seat_pixels, 0) << "a quadrant pane has room for the cell";
    for (int i = 0; i < s->numviews; ++i)
        s->viewob[i]->control = nullptr;
}

// The possessing ghost (hidden, linked to its host) never blips on the
// radar, not even for its own team: the host's blip is the seat's. A
// hidden walker with no link (a dug-in skeleton) still blips for its team.
//
// RED (run by hand): the `ob->possess_link() != 0 ||` clause removed from
// radar.cpp -> the linked rider blips in its team colour.
TEST_F(GladHud, a_possessing_ghost_does_not_blip_on_the_radar)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    push_test_context(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            d.world().grid.data[static_cast<std::size_t>(y * d.world().grid.w + x)] =
                PIX_COBBLE_1;

    walker* const own = d.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* const rider = d.add_ob(Order::Living, FAMILY_GHOST);
    ASSERT_TRUE(own != nullptr && rider != nullptr);
    own->setxy(GRID_SIZE * 4, GRID_SIZE * 4);
    own->set_team_num(0);
    rider->setxy(GRID_SIZE * 12, GRID_SIZE * 8);
    rider->set_team_num(0);
    // The flag only (this hand-built level is not the gameplay world).
    rider->set_kit_state(KIT_HIDDEN);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = own;
    vs->radarstart = 1;

    const auto rgb_at = [&](const radar& r, int gx, int gy) {
        Uint8 red = 0, green = 0, blue = 0;
        og::runtime::current_session->myscreen_->get_pixel(
            r.xloc + gx - r.radarx, r.yloc + gy - r.radary, &red, &green, &blue);
        return std::array<int, 3>{red, green, blue};
    };

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    const std::array<int, 3> terrain = rgb_at(r, 20, 20);
    const std::array<int, 3> dug_in = rgb_at(r, 12, 8);
    EXPECT_NE(terrain, dug_in) << "a hidden walker with no link blips for its team";

    rider->set_possess_link(4242u);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(terrain, rgb_at(r, 12, 8))
        << "a possessing ghost leaves the terrain colour alone";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    pop_test_context();
}

// ---------------------------------------------------------------------------
// Q2: the counter box fits the rows it holds.
//
// The 2026 wave rows print unbounded numbers, and the base tree right-aligns
// them to rm-2 with max(lm, rm - 2 - 6*len): "FOES: 12 (+34)" and
// "NEXT WAVE: 120s" start 29 and 35 px LEFT of the 55-px box and hang over
// the world in DARK_BLUE.  The rule these three cases pin is the one the fix
// implements: the box's WIDTH is derived from its widest row exactly as its
// HEIGHT is already derived from its row count.  Every row is left-aligned at
// one shared text column left+2 (the classic rm-55 column), with
//
//     left  = min(rm - 57, rm - 4 - 6 * widest_glyphs)
//     floor = min(lm + 66, rm - 57)      (never left of the caption column)
//
// and a row that does not fit the capacity (rm - 4 - floor) / 6 drops its
// label ("FOES: 1+2" -> "1+2") rather than hanging off the box.  Rows of <= 8
// glyphs reproduce the classic box byte for byte, which is why
// team_row_sits_at_the_pane_top and the two FLR band scans above stay green
// unchanged.
//
// All three are RED BY DESIGN on the phase-3 base tree (ae396461 + the commit
// that adds them): they assert the geometry the defect withholds.  That
// refusal cut is also the "before" half of the PR's proof media --
// scripts/media/capture_pr292.sh runs the first one as the `q2` scene with
// SCENE_ALLOW_FAIL=1 and keeps the PPM it dumps.

namespace {

// Restores everything the Q2 cases touch on the shared viewscreen, from a
// destructor, so a failing ASSERT cannot leak a pref into the next test
// (the PrefRestore idiom of team_row_sits_at_the_pane_top).
struct HudPrefRestore
{
    viewscreen* view;
    walker* control;
    char life, score, foes, overlay;
    explicit HudPrefRestore(viewscreen* v)
        : view(v)
        , control(v->control)
        , life(v->prefs[PREF_LIFE])
        , score(v->prefs[PREF_SCORE])
        , foes(v->prefs[PREF_FOES])
        , overlay(v->prefs[PREF_OVERLAY])
    {
    }
    ~HudPrefRestore()
    {
        view->control = control;
        view->prefs[PREF_LIFE] = life;
        view->prefs[PREF_SCORE] = score;
        view->prefs[PREF_FOES] = foes;
        view->prefs[PREF_OVERLAY] = overlay;
    }
};

struct LevelTickGuard
{
    GameWorld& world;
    std::uint32_t saved;
    explicit LevelTickGuard(GameWorld& w)
        : world(w), saved(w.level_tick_count())
    {
    }
    ~LevelTickGuard() { world.set_level_tick_count(saved); }
};

// One viewport mode, undone from a destructor (the ViewResize idiom of
// tests/integration/test_view_resize.cpp).  The pref and the pane geometry
// move TOGETHER: score_panel draws inside a ScopedGameplayUiViewLayout, which
// recomputes the pane from prefs[PREF_VIEW], so a resize() the pref does not
// agree with is thrown away before a single lm/rm is read.  The GladHud
// fixture's TearDown relayout_views() runs after this.
struct ViewModeGuard
{
    viewscreen* view;
    char saved;
    ViewModeGuard(viewscreen* v, char mode)
        : view(v), saved(v->prefs[PREF_VIEW])
    {
        view->prefs[PREF_VIEW] = mode;
        view->resize(mode);
    }
    ~ViewModeGuard()
    {
        view->prefs[PREF_VIEW] = saved;
        view->resize(saved);
    }
};

struct HudRefRow
{
    int x;
    int y;
    std::string text;
};

// Redraw the counter box by hand at the coordinates the fit rule prescribes
// and demand the captured frame match it pixel for pixel over the whole box
// rectangle: position, size, colour and text are all pinned at once.  This
// clobbers the buffer, so `actual` must already be captured.
static void expect_counter_box_pixels(
    screen* s, const std::array<unsigned char, 64000>& actual,
    int left, int top, int right, int bottom,
    const std::vector<HudRefRow>& rows, const char* what)
{
    s->clearbuffer();
    s->draw_button(left, top, right, bottom, 1, 1);
    for (const HudRefRow& row : rows)
        s->text_normal.write_xy(row.x, row.y, row.text.c_str(),
                                static_cast<unsigned char>(DARK_BLUE),
                                static_cast<short>(1));
    const auto expected = capture_rendered_frame(*s);

    std::vector<unsigned char> actual_box;
    std::vector<unsigned char> expected_box;
    for (int y = top; y <= bottom; ++y)
        for (int x = left; x <= right; ++x)
        {
            const std::size_t offset = static_cast<std::size_t>(y * 320 + x);
            actual_box.push_back(actual[offset]);
            expected_box.push_back(expected[offset]);
        }
    EXPECT_EQ(expected_box, actual_box)
        << what << ": the box must span x[" << left << "," << right << "] y["
        << top << "," << bottom << "] with its rows at the shared text column "
        << left + 2;
}

// Nothing may be drawn in the band the rows used to hang into.
static void expect_band_clean(const std::array<unsigned char, 64000>& frame,
                              int x0, int x1, int y0, int y1, const char* what)
{
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            ASSERT_EQ(0, static_cast<int>(
                          frame[static_cast<std::size_t>(y * 320 + x)]))
                << what << ": pixel at (" << x << "," << y << ") must stay "
                << "clean -- no counter row may hang off the box";
}

} // namespace

TEST_F(GladHud, zz_capture_pending_wave_counter_box)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "the pane geometry below assumes the single-view layout";

    ASSERT_EQ(0, static_cast<int>(v->mynum)) << "pane 0 of the layout";

    HudObListSwap swap;
    GameWorld& world = s->world();
    ASSERT_EQ("", floor_hud_label(world)) << "no FLR row in this scene";
    LevelTickGuard tick_guard(world);
    HudPrefRestore restore(v);
    ViewModeGuard view_mode(v, static_cast<char>(PREF_VIEW_FULL));

    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    ASSERT_NE(nullptr, controlp->myguy);
    ASSERT_EQ("SOLDIER", controlp->myguy->name)
        << "the caption is 7 glyphs wide (lm+3 .. lm+44), clear of the band "
           "scanned below";
    world.oblist.push_back(std::move(control));

    // 12 awake hostiles and a 34-strong wave that wakes at tick 1440
    // (the wake rule is level_tick_count > spawn_delay).
    for (int i = 0; i < 12; ++i)
    {
        auto foe = make_living(FAMILY_ORC, 1);
        ASSERT_NE(nullptr, foe);
        world.oblist.push_back(std::move(foe));
    }
    for (int i = 0; i < 34; ++i)
    {
        auto foe = make_living(FAMILY_ORC, 1);
        ASSERT_NE(nullptr, foe);
        foe->set_spawn_delay(1439);
        foe->set_dormant(true);
        world.oblist.push_back(std::move(foe));
    }
    world.set_level_tick_count(0);

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;    // no HP box in the scanned band
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF;  // the count-up consumes rng()
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    // Zero overscan in the default build, so these are the same lm/tm/rm
    // score_panel computes from this pane.
    const int tm = v->yloc;
    const int lm = v->xloc;
    const int rm = v->endx;
    ASSERT_EQ(0, tm);
    ASSERT_EQ(0, lm);
    ASSERT_EQ(320, rm) << "the full classic pane";

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    const auto actual = capture_rendered_frame(*s);
    dump_frame_ppm(actual, "pending_wave_counter_box");

    EXPECT_TRUE(trace_contains("hud", "next_wave awake=12 pending=34 secs=120"))
        << "46 living hostiles, 34 of them dormant -> 12 awake; the wave wakes "
           "at tick 1440, i.e. (1440 + 11) / 12 = 120 s at the 12 Hz sim rate";

    // Rows: "TEAM: 1" (7), "FOES: 12+34" (11), "WAVE: 120s" (10).  The floor
    // is min(lm + 66, rm - 57) = 66, capacity (rm - 4 - 66) / 6 = 41, so every
    // row is drawn whole.  Widest 11 glyphs -> left = rm - 4 - 6*11 = rm - 70,
    // text column left + 2 = rm - 68, rows at tm+2 / tm+10 / tm+18 inside a
    // box tm+1 .. tm+24 (the wave row's height, unchanged by this rule).
    const int box_left = rm - 70;
    const int text_x = rm - 68;
    expect_counter_box_pixels(
        s, actual, box_left, tm + 1, rm - 2, tm + 24,
        {{text_x, tm + 2, "TEAM: 1"},
         {text_x, tm + 10, "FOES: 12+34"},
         {text_x, tm + 18, "WAVE: 120s"}},
        "pending-wave counter box");

    // Left of the box, right of the caption column: the band the base tree's
    // right-aligned rows hang into (FOES at rm-86, NEXT WAVE at rm-92).
    expect_band_clean(actual, lm + 64, box_left - 1, tm + 1, tm + 24,
                      "pending-wave counter box");
}

TEST_F(GladHud, counter_box_drops_labels_in_the_108px_pane)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "PREF_VIEW_3's 1p geometry assumes the single-view layout";

    ASSERT_EQ(0, static_cast<int>(v->mynum)) << "pane 0 of the layout";

    HudObListSwap swap;
    GameWorld& world = s->world();
    ASSERT_EQ("", floor_hud_label(world)) << "no FLR row in this scene";
    LevelTickGuard tick_guard(world);
    HudPrefRestore restore(v);
    ViewModeGuard view_mode(v, static_cast<char>(PREF_VIEW_3));

    // The 1p VIEW_3 inset pane (test_view_resize.cpp 1p_view3).
    ASSERT_EQ(106, static_cast<int>(v->xloc));
    ASSERT_EQ(214, static_cast<int>(v->endx));
    ASSERT_EQ(60, static_cast<int>(v->yloc));
    const int tm = v->yloc;
    const int lm = v->xloc;
    const int rm = v->endx;

    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    auto awake = make_living(FAMILY_ORC, 1);
    ASSERT_NE(nullptr, awake);
    world.oblist.push_back(std::move(awake));
    for (int i = 0; i < 2; ++i)
    {
        auto foe = make_living(FAMILY_ORC, 1);
        ASSERT_NE(nullptr, foe);
        foe->set_spawn_delay(143); // wakes at 144 -> 144 / 12 = 12 s
        foe->set_dormant(true);
        world.oblist.push_back(std::move(foe));
    }
    world.set_level_tick_count(0);

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF;
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    const auto actual = capture_rendered_frame(*s);

    EXPECT_TRUE(trace_contains("hud", "next_wave awake=1 pending=2 secs=12"))
        << "one awake hostile, a two-strong wave 144 ticks out";

    // The floor is min(lm + 66, rm - 57) = rm - 57 = 157: classic already
    // crosses the caption column in this 108-px pane, so the box may not grow
    // past it.  Capacity (rm - 4 - 157) / 6 = 8, so "FOES: 1+2" (9) and
    // "WAVE: 12s" (9) drop their labels to "1+2" / "12s" and "TEAM: 1" (7)
    // stays whole -- widest 7 -> left = min(rm - 57, rm - 4 - 42) = rm - 57,
    // the classic box, with its classic rm-55 text column.
    expect_counter_box_pixels(
        s, actual, rm - 57, tm + 1, rm - 2, tm + 24,
        {{rm - 55, tm + 2, "TEAM: 1"},
         {rm - 55, tm + 10, "1+2"},
         {rm - 55, tm + 18, "12s"}},
        "108-px pane counter box");

    // PREF_LIFE_OFF draws no HP box, the name box ends at tm+9 and the SPC
    // row sits at bm-24, so everything left of the box on the FOES/WAVE rows
    // is world.  The base tree paints "FOES: 1 (+2)" from lm+34 here.
    expect_band_clean(actual, lm, rm - 58, tm + 10, tm + 24,
                      "108-px pane counter box");
}

TEST_F(GladHud, counter_box_widens_for_a_two_digit_floor_label)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "the pane geometry below assumes the single-view layout";

    ASSERT_EQ(0, static_cast<int>(v->mynum)) << "pane 0 of the layout";

    HudObListSwap swap;
    HudStack stack(12);
    HudPrefRestore restore(v);
    ViewModeGuard view_mode(v, static_cast<char>(PREF_VIEW_FULL));

    // The control stands in story 9 of 12, which reads as floor 10 of 12
    // (players count from one), with one foe beside it.
    GameWorld& level = stack.level(9);
    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    level.oblist.push_back(std::move(control));
    auto foe = make_living(FAMILY_ORC, 1);
    ASSERT_NE(nullptr, foe);
    level.oblist.push_back(std::move(foe));

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF;
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    const int tm = v->yloc;
    const int lm = v->xloc;
    const int rm = v->endx;
    ASSERT_EQ(0, tm);
    ASSERT_EQ(0, lm);
    ASSERT_EQ(320, rm) << "the full classic pane";

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    const auto actual = capture_rendered_frame(*s);

    EXPECT_TRUE(trace_contains("hud", "floor FLR: 10/12"))
        << "the shared floor_hud_label for story 9 of 12";
    EXPECT_FALSE(trace_contains("hud", "next_wave"))
        << "no pending wave: the FLR row is the third row, at tm+18";

    // Rows: "TEAM: 1" (7), "FOES: 1" (7), "FLR: 10/12" (10).  The FLR row
    // goes through the identical fit path, so it -- not the classic pair --
    // sets the width: left = rm - 4 - 6*10 = rm - 64, text column rm - 62,
    // box tm+1 .. tm+24 (16 classic + 8 for the floor row).
    const int box_left = rm - 64;
    const int text_x = rm - 62;
    expect_counter_box_pixels(
        s, actual, box_left, tm + 1, rm - 2, tm + 24,
        {{text_x, tm + 2, "TEAM: 1"},
         {text_x, tm + 10, "FOES: 1"},
         {text_x, tm + 18, "FLR: 10/12"}},
        "two-digit floor counter box");

    // The base tree right-aligns FLR from rm-62 while leaving the box at
    // rm-57; nothing may sit left of the widened box on the floor row.
    expect_band_clean(actual, lm + 64, box_left - 1, tm + 17, tm + 24,
                      "two-digit floor counter box");
}

// A foe waiting in a level nobody of the players' side has entered: that
// level's clock does not run, so the panel keeps the foe in the "+1" of FOES
// and draws no WAVE row (a figure that never moves would hide the countdown
// of the level being played). Once the level is awake its countdown shows.
// The FOES text and the WAVE row are chosen by two separate conditions, so
// both are read off the drawn box, pixel for pixel, not off a trace.
// Break: the WAVE row keyed on the waiting count again (it reads "WAVE: 0s"
// while the level sleeps), or the FOES row keyed on the countdown (it reads
// "FOES: 1" and the waiting foe is not shown at all).
TEST_F(GladHud, score_panel_leaves_the_wave_row_out_for_a_foe_waiting_in_a_sleeping_level)
{
    screen* s = og::runtime::current_session->myscreen_;
    viewscreen* v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    ASSERT_EQ(1, static_cast<int>(s->numviews))
        << "the pane geometry below assumes the single-view layout";

    ASSERT_EQ(0, static_cast<int>(v->mynum)) << "pane 0 of the layout";

    HudObListSwap swap;
    HudStack stack(2);
    HudPrefRestore restore(v);
    ViewModeGuard view_mode(v, static_cast<char>(PREF_VIEW_FULL));
    GameWorld& world = s->world();
    GameWorld& upstairs = stack.level(1);
    ASSERT_FALSE(og::mission::is_awake(upstairs)) << "a level added to a mission sleeps";

    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    world.oblist.push_back(std::move(control));
    auto wave = make_living(FAMILY_ORC, 1);
    ASSERT_NE(nullptr, wave);
    wave->set_spawn_delay(60);
    wave->set_dormant(true);
    upstairs.oblist.push_back(std::move(wave));

    v->control = controlp;
    v->prefs[PREF_LIFE] = PREF_LIFE_OFF;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF; // the count-up consumes rng()
    v->prefs[PREF_FOES] = PREF_FOES_ON;
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;

    const int tm = v->yloc;
    const int rm = v->endx;
    ASSERT_EQ(0, tm);
    ASSERT_EQ(320, rm) << "the full classic pane";

    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    const auto asleep = capture_rendered_frame(*s);
    EXPECT_TRUE(trace_contains("hud", "pending_foes awake=0 pending=1"))
        << "the waiting foe upstairs is in the FOES row's +1";
    EXPECT_FALSE(trace_contains("hud", "next_wave"))
        << "a sleeping level's foe gives no countdown";
    EXPECT_TRUE(trace_contains("hud", "floor FLR: 1/2"))
        << "the crew stands in the bottom level of two";

    // Rows: "TEAM: 1" (7), "FOES: 0+1" (9), "FLR: 1/2" (8). Widest 9 ->
    // left = rm - 4 - 6*9 = rm - 58, text column rm - 56. With no WAVE row
    // the FLR row is the third, at tm+18, and the box ends at tm+24.
    expect_counter_box_pixels(
        s, asleep, rm - 58, tm + 1, rm - 2, tm + 24,
        {{rm - 56, tm + 2, "TEAM: 1"},
         {rm - 56, tm + 10, "FOES: 0+1"},
         {rm - 56, tm + 18, "FLR: 1/2"}},
        "a foe waiting in a sleeping level");

    // The level wakes (a mirror writes the flag its snapshot carries) and
    // has run 12 ticks: the foe wakes in 49, 4 s at 12 Hz.
    og::mission::make_root(world).set_awake(1, true);
    upstairs.set_level_tick_count(12);
    trace_clear();
    s->clearbuffer();
    ASSERT_EQ(1, static_cast<int>(new_score_panel(s, 1)));
    const auto awake = capture_rendered_frame(*s);
    EXPECT_TRUE(trace_contains("hud", "next_wave awake=0 pending=1 secs=4"))
        << "an awake level's waiting foe counts down on its clock";

    // "WAVE: 4s" joins as the third row, the FLR row moves down to tm+26 and
    // the box ends at tm+32.
    expect_counter_box_pixels(
        s, awake, rm - 58, tm + 1, rm - 2, tm + 32,
        {{rm - 56, tm + 2, "TEAM: 1"},
         {rm - 56, tm + 10, "FOES: 0+1"},
         {rm - 56, tm + 18, "WAVE: 4s"},
         {rm - 56, tm + 26, "FLR: 1/2"}},
        "a foe waiting in an awake level");
}

// ---------------------------------------------------------------------------
// R6: the HUD names a class-pack family past slot 21 from the family registry
// ---------------------------------------------------------------------------
namespace {

// The five registries are process-global: the pack family this suite installs
// must be gone on EVERY exit path, or a later test in a shuffled order meets
// a living family 21 it never declared. The harness mounts only gladiator, so
// the mod span starts empty; it is freed on the way in and on the way out.
struct HudPackFamilyGuard
{
    HudPackFamilyGuard() { reset_all_registry_mod_slots(); }
    ~HudPackFamilyGuard() { reset_all_registry_mod_slots(); }
    HudPackFamilyGuard(const HudPackFamilyGuard&) = delete;
    HudPackFamilyGuard& operator=(const HudPackFamilyGuard&) = delete;
};

// One living family, declared the way a class pack's C++ harvest arrives:
// a 13-character name unlike any core word, and a slot-2 special with an
// alternate. The installer takes `slot` as given (the Lua parser is what
// derives it from list order), so it is spelled out.
int install_hexknight_pack()
{
    og::data::ClasspackData data;
    data.pack = "hudtest";
    og::data::ClasspackLivingEntry e;
    e.id = "test:hexknight";
    e.wire_id = "auto";
    e.name = "HEXKNIGHT-XII";
    og::data::ClasspackCostsBlock costs;
    costs.hire = 250;
    e.costs = costs;
    e.default_weapon = "core:knife";
    og::data::ClasspackSpecialEntry fire;
    fire.id = "hexfire";
    fire.name = "HEXFIRE";
    fire.mp_cost = 20;
    fire.alternate_name = "HEXWARD";
    fire.slot = 2;
    e.specials = std::vector<og::data::ClasspackSpecialEntry>{fire};
    data.living.push_back(std::move(e));
    return og::resources::install_classpack_data(std::move(data));
}

} // namespace

// The HUD caption's family word (new_score_panel, lm+3 on the tm+4 row) and
// the FOLLOWING banner's fallback name are the registry display name of the
// control's OWN family for any registered family — a pack hero at family id
// >= NUM_FAMILIES used to be clamped to family 0 and read "SOLDIER". The
// oracle needs no text decoding: the same walker drawn once through the
// family-word fallback (no guy, no stats name) and once with the registry's
// name as its stats name (the known-good path) must render IDENTICAL frames.
// Paired controls: core families whose word did not move (SOLDIER,
// ORC CAPTAIN, and — ruling R14 — GOLEM, GIANT SKEL and TOWER for ids 18-20)
// render equal the same way, and the pack frame differs from a frame
// captioned "SOLDIER" (so equality is never two blank captions).
TEST_F(GladHud, hud_family_word_is_the_registry_name_for_a_pack_family_past_slot_21)
{
    HudPackFamilyGuard pack_guard;
    ASSERT_EQ(1, install_hexknight_pack());
    ASSERT_EQ(NUM_FAMILIES, og::families::resolve_family_string_id(
                                Order::Living, "test:hexknight"))
        << "the first living mod slot is the one past the 21 core families";
    const FamilyDescriptor* hex = get_family_descriptor(NUM_FAMILIES);
    ASSERT_NE(nullptr, hex);
    ASSERT_STREQ("HEXKNIGHT-XII", hex->name);

    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    controlp->stats()->set_hitpoints(50);
    controlp->stats()->set_max_hitpoints(100);
    controlp->stats()->set_magicpoints(80);
    controlp->stats()->set_max_magicpoints(80);
    // The loader has no art for a pack id, so add_ob would hand back a
    // SOLDIER; the family byte is set on a live walker instead (the mirror
    // path the existing set_family(127) test takes).
    controlp->clear_myguy();

    struct ViewRestore
    {
        screen* scr;
        viewscreen* view;
        walker* control;
        bool following;
        std::string company;
        char overlay, life, score, foes;
        ~ViewRestore()
        {
            view->following_ = following;
            view->follow_company_ = std::move(company);
            view->prefs[PREF_OVERLAY] = overlay;
            view->prefs[PREF_LIFE] = life;
            view->prefs[PREF_SCORE] = score;
            view->prefs[PREF_FOES] = foes;
            view->control = control_pointer_is_live(
                scr->level_runtime_data(), control) ? control : nullptr;
        }
    } restore{s, v, v->control, v->following_, v->follow_company_,
              v->prefs[PREF_OVERLAY], v->prefs[PREF_LIFE],
              v->prefs[PREF_SCORE], v->prefs[PREF_FOES]};
    v->control = controlp;
    v->follow_company_.clear();
    v->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    v->prefs[PREF_LIFE] = PREF_LIFE_TEXT;
    v->prefs[PREF_SCORE] = PREF_SCORE_OFF;
    v->prefs[PREF_FOES] = PREF_FOES_OFF;

    // following == false: the live HUD (caption at lm+3/tm+4);
    // following == true with user -1: the FOLLOWING banner alone.
    const auto render = [&](int family, const char* stats_name, bool following) {
        controlp->set_family(static_cast<std::uint8_t>(family));
        controlp->set_current_special(1);
        controlp->set_shifter_down(0);
        controlp->stats()->name = stats_name;
        controlp->set_user(following ? -1 : 0);
        controlp->set_team_num(0);
        v->following_ = following;
        s->clearbuffer();
        EXPECT_EQ(1, new_score_panel(s, 1));
        return capture_rendered_frame(*s);
    };

    for (const bool following : {false, true})
    {
        SCOPED_TRACE(following ? "FOLLOWING banner" : "HUD caption");
        const auto pack_word = render(NUM_FAMILIES, "", following);
        dump_frame_ppm(pack_word, following ? "hud_pack_family_follow"
                                            : "hud_pack_family_caption");
        EXPECT_EQ(render(NUM_FAMILIES, "HEXKNIGHT-XII", following), pack_word)
            << "a pack family past slot 21 must read its registry name, "
               "HEXKNIGHT-XII, not the family-0 word";
        EXPECT_NE(render(NUM_FAMILIES, "SOLDIER", following), pack_word)
            << "control: the pack frame is not the SOLDIER-captioned frame";

        // Positive controls: the core words are unchanged by the rule.
        EXPECT_EQ(render(FAMILY_SOLDIER, "SOLDIER", following),
                  render(FAMILY_SOLDIER, "", following))
            << "a core SOLDIER still reads SOLDIER";
        EXPECT_EQ(render(FAMILY_BIG_ORC, "ORC CAPTAIN", following),
                  render(FAMILY_BIG_ORC, "", following))
            << "a core ORC CAPTAIN still reads ORC CAPTAIN";
        // R14: the three core families the registry once called BEAST keep
        // the words the HUD always showed for them.
        EXPECT_EQ(render(FAMILY_GOLEM, "GOLEM", following),
                  render(FAMILY_GOLEM, "", following))
            << "core family 18 reads GOLEM";
        EXPECT_EQ(render(FAMILY_GIANT_SKELETON, "GIANT SKEL", following),
                  render(FAMILY_GIANT_SKELETON, "", following))
            << "core family 19 reads GIANT SKEL";
        EXPECT_EQ(render(FAMILY_TOWER1, "TOWER", following),
                  render(FAMILY_TOWER1, "", following))
            << "core family 20 reads TOWER";

        // An unregistered family byte (a hostile mirror's 127) has no
        // descriptor: it takes the display-name rule's own fallback, BEAST.
        EXPECT_EQ(render(127, "BEAST", following), render(127, "", following))
            << "an unregistered family reads the registry fallback BEAST";
    }
}

// The SPC row names the CURRENT special of the control's OWN family, read
// from its registry descriptor, for any registered family: the pack hero's
// slot 2 reads "SPC: HEXFIRE" (and its alternate "SPC: HEXWARD" under the
// shifter), where the family-0 clamp used to show a SOLDIER special. The
// "spc_row" trace carries the exact string the row draws. Positive control:
// a core MAGE at slot 2 reads its descriptor's name, which is exactly what
// the screen's copy of that table held before. An unregistered family reads
// SPC: NONE.
TEST_F(GladHud, hud_special_row_names_the_pack_familys_own_special)
{
    // The classic HUD (SPC row, cells at bm-34); the New Ability Select
    // twins are the belt_rows_* tests at the end of this file.
    ScopedAbilitySelect off;
    HudPackFamilyGuard pack_guard;
    ASSERT_EQ(1, install_hexknight_pack());
    ASSERT_EQ(NUM_FAMILIES, og::families::resolve_family_string_id(
                                Order::Living, "test:hexknight"));

    screen* const s = og::runtime::current_session->myscreen_;
    viewscreen* const v = s->viewob[0].get();
    ASSERT_NE(nullptr, v);
    auto control = make_player(0);
    ASSERT_NE(nullptr, control);
    walker* const controlp = control.get();
    controlp->clear_myguy();
    controlp->stats()->name = "Hex";
    controlp->stats()->set_magicpoints(80);
    controlp->stats()->set_max_magicpoints(80);

    walker* const old_control = v->control;
    const bool old_following = v->following_;
    struct Restore
    {
        screen* scr;
        viewscreen* view;
        walker* control;
        bool following;
        ~Restore()
        {
            view->following_ = following;
            view->control = control_pointer_is_live(
                scr->level_runtime_data(), control) ? control : nullptr;
        }
    } restore{s, v, old_control, old_following};
    v->control = controlp;
    v->following_ = false;
    controlp->set_user(0);
    controlp->set_team_num(0);

    const auto spc_row_for = [&](int family, int special, short shifter) {
        controlp->set_family(static_cast<std::uint8_t>(family));
        controlp->set_current_special(static_cast<char>(special));
        controlp->set_shifter_down(shifter);
        trace_clear();
        s->clearbuffer();
        EXPECT_EQ(1, new_score_panel(s, 1));
    };

    spc_row_for(NUM_FAMILIES, 2, 0);
    EXPECT_TRUE(trace_contains("hud", "spc_row fam=21 text=SPC: HEXFIRE"))
        << "the pack family's slot-2 special is HEXFIRE";
    EXPECT_FALSE(trace_contains("hud", "spc_row fam=0 "))
        << "the pack family is never read as family 0";
    spc_row_for(NUM_FAMILIES, 2, 1);
    EXPECT_TRUE(trace_contains("hud", "spc_row fam=21 text=SPC: HEXWARD"))
        << "the shifter shows the pack special's alternate name";
    spc_row_for(NUM_FAMILIES, 1, 1);
    EXPECT_TRUE(trace_contains("hud", "spc_row fam=21 text=SPC: NONE"))
        << "an undeclared pack slot reads NONE even under the shifter";

    // Positive control: core MAGE slot 2, the string the row always showed.
    const FamilyDescriptor* mage = get_family_descriptor(FAMILY_MAGE);
    ASSERT_NE(nullptr, mage);
    spc_row_for(FAMILY_MAGE, 2, 0);
    const std::string mage_expected =
        std::string("spc_row fam=3 text=SPC: ") + mage->special_names[2];
    EXPECT_TRUE(trace_contains("hud", mage_expected.c_str()))
        << "expected '" << mage_expected << "'";
    EXPECT_STREQ("WARP SPACE", mage->special_names[2]);

    // An unregistered family byte has no descriptor and no specials.
    spc_row_for(127, 2, 0);
    EXPECT_TRUE(trace_contains("hud", "spc_row fam=127 text=SPC: NONE"))
        << "an unregistered family names no special";
}

// ---------------------------------------------------------------------------
// New Ability Select's hotbar (score_panel.cpp plan_belt_strip): with the
// setting on, the HUD shows the three SPEC keys of the layer the seat's
// physical SHIFTER picks as three 18px slots, each the ability's 16x16 icon
// on a dark fill (palette 18) in a 1px frame (16 black; 40 red while the MP
// cannot pay; 31 white while the key is held), the key lettered under it
// ("1", "S1", or "L7" for a locked slot). No ability name is drawn. The
// "belt_cell" trace carries each slot's entry, declared icon, state and
// place; "belt_label" each label's text and ink. Where the strip does not
// fit (the 100px columns, an 80-scanline pane) the text rows take over and
// keep their "belt_row" traces. The classic SPC row's pins above run with
// the setting off (ScopedAbilitySelect); these run with it on.

namespace {

// SHIFTER held for `seat` through the touch seam isPlayerHoldingKey ORs in
// (the web overlay's): no SDL key state needed. KeyHeld holds any key.
struct KeyHeld
{
    int seat;
    int key;
    bool saved;
    KeyHeld(int s, int k, bool held = true)
        : seat(s), key(k), saved(input_hardware_state().touch_keystate[s][k])
    {
        input_hardware_state().touch_keystate[seat][key] = held;
    }
    ~KeyHeld() { input_hardware_state().touch_keystate[seat][key] = saved; }
    KeyHeld(const KeyHeld&) = delete;
    KeyHeld& operator=(const KeyHeld&) = delete;
};

struct ShifterHeld : KeyHeld
{
    explicit ShifterHeld(int s, bool held = true) : KeyHeld(s, KEY_SHIFTER, held) {}
};

// A guy-owned hero of `family` at `level` with MP to spare, claimed by the
// seat `user`.
std::unique_ptr<walker> make_belt_hero(unsigned char family, short level,
                                       signed char user = 0)
{
    guy g(family);
    g.teamnum = 0;
    g.upgrade_to_level(level, true);
    auto w = guy_create_walker_owned(g, og::runtime::current_session->myscreen_);
    if (!w)
        return nullptr;
    w->set_team_num(0);
    w->set_dead(0);
    w->set_user(user);
    w->setxy(100, 100);
    w->stats()->set_max_magicpoints(1000.0f);
    w->stats()->set_magicpoints(1000.0f);
    return w;
}

// score_panel.cpp's dim inks for a key that cannot cast: dark grey in the
// box, light grey over a black shadow with no box.
constexpr unsigned char kBeltDimInkBox = 17;
constexpr unsigned char kBeltDimInkPlain = 27;

// The hotbar's geometry and paint, the design's numbers (score_panel.cpp
// kBelt*): cells 18px, 19px apart from lm+2; the full panel's cells at
// bm-44, the compact panel's at bm-26; labels one blank row under them.
constexpr int kCellSize = 18;
constexpr int kCellPitch = 19;
constexpr int kFullCellTop = 44;
constexpr int kCompactCellTop = 26;
constexpr unsigned char kCellFill = 18;
constexpr unsigned char kFrameInk = 16;
constexpr unsigned char kFrameShortInk = 40;
constexpr unsigned char kFramePressedInk = 31;

std::string belt_row_trace(int key, bool shift, const std::string& text,
                           unsigned char ink)
{
    return std::format("belt_row key={} shift={} text={} ink={}", key,
                       shift ? 1 : 0, text, static_cast<int>(ink));
}

// The belt_cell trace up to the state: key, layer, entry, declared icon.
std::string belt_cell_trace(int key, bool shift, int slot, bool alt,
                            const char* icon, const char* state)
{
    return std::format("belt_cell key={} shift={} slot={} alt={} icon={} "
                       "state={}",
                       key, shift ? 1 : 0, slot, alt ? 1 : 0, icon, state);
}

std::string belt_label_trace(int key, const std::string& text,
                             unsigned char ink, bool shadow)
{
    return std::format("belt_label key={} text={} ink={} shadow={}", key, text,
                       static_cast<int>(ink), shadow ? 1 : 0);
}

// Non-black pixels of the frame in [x0, x1) x [y0, y1).
int frame_ink(const std::array<unsigned char, 64000>& frame, int x0, int y0,
              int x1, int y1)
{
    int ink = 0;
    for (int y = std::max(0, y0); y < std::min(200, y1); ++y)
        for (int x = std::max(0, x0); x < std::min(320, x1); ++x)
            ink += frame[static_cast<std::size_t>(y * 320 + x)] != 0;
    return ink;
}

// A cell's key label on the box look, read back from the pixels: the
// first and last scanline in [y0, y1) where a pixel under the cell's
// columns differs from the box's ground on that same scanline, read at
// `ground_x` (the one-column gap between keys 1 and 2, lm+20, which no
// one-glyph label reaches). The font's lower rows are literal palette
// indices, not the label's ink, so the read is "not the ground", not
// "the ink". {-1, -1} when nothing is lettered there.
std::pair<int, int> label_rows(const std::array<unsigned char, 64000>& frame,
                               int cell_x, int ground_x, int y0, int y1)
{
    std::pair<int, int> rows{-1, -1};
    for (int y = std::max(0, y0); y < std::min(200, y1); ++y)
    {
        const auto at = [&](int x)
        { return frame[static_cast<std::size_t>(y * 320 + x)]; };
        for (int x = cell_x; x < cell_x + kCellSize; ++x)
            if (at(x) != at(ground_x))
            {
                if (rows.first < 0)
                    rows.first = y;
                rows.second = y;
                break;
            }
    }
    return rows;
}

// A cell's top-left (its frame's corner) for SPEC `key` in a view's pane.
struct CellAt
{
    int x = 0;
    int y = 0;
};

CellAt cell_at(const viewscreen& v, int key, bool compact = false)
{
    return {v.xloc + 2 + kCellPitch * (key - 1),
            v.endy - (compact ? kCompactCellTop : kFullCellTop)};
}

// The file itself, read the way the icon set reads it: the test's oracle
// for a cell's pixels.
PixieData icon_file(const char* path)
{
    PixieData file = read_pixie_file(path);
    EXPECT_TRUE(file.valid() && file.w == 16 && file.h == 16) << path;
    return file;
}

// --- The see-through slot, read as colour -----------------------------------
//
// score_panel.cpp writes each cell pixel once at its element's alpha: the
// fill (18) where the picture is transparent at 112, the picture and the
// black frame at 192, the red and white state frames and the labels solid.
// On the shipped classic canvas (XRGB, the fixture's pinned world) that is
// blend_pixel's RGB-only arm, read back as RGB; in a split-screen pane it is
// a HUD sprite plane holding straight alpha.
constexpr unsigned char kFillAlpha = 112;
constexpr unsigned char kIconAlpha = 192;
constexpr int kHalfPlaneW = 58;
constexpr int kHalfPlaneH = 26;
constexpr int kHalfFullTop = 32;
constexpr int kHalfCompactTop = 16;

using Rgb = std::array<Uint8, 3>;
using Rgba = std::array<Uint8, 4>;

Rgb palette_rgb(unsigned char index)
{
    int r = 0, g = 0, b = 0;
    query_palette_reg(index, &r, &g, &b);
    return {static_cast<Uint8>(r * 4), static_cast<Uint8>(g * 4),
            static_cast<Uint8>(b * 4)};
}

// blend_pixel's RGB-only arm on an XRGB8888 surface, bit for bit: each
// masked channel dst + ((src - dst) * alpha >> 8) in unsigned arithmetic.
Rgb rgb_arm(Rgb dst, Rgb src, unsigned alpha)
{
    if (alpha == 255)
        return src;
    Rgb out{};
    for (int c = 0; c < 3; ++c)
    {
        const Uint32 shift = static_cast<Uint32>(16 - 8 * c);
        const Uint32 mask = 0xFFu << shift;
        const Uint32 src_v = static_cast<Uint32>(src[static_cast<std::size_t>(c)]) << shift;
        const Uint32 dst_v = static_cast<Uint32>(dst[static_cast<std::size_t>(c)]) << shift;
        const Uint32 v = (dst_v + (((src_v - dst_v) * alpha) >> 8)) & mask;
        out[static_cast<std::size_t>(c)] = static_cast<Uint8>(v >> shift);
    }
    return out;
}

// The colour a cell pixel must read on the classic canvas, given what is
// under it (`ground`) and what the cell writes there: the ring (index
// `frame_ink`, black at the picture's alpha, a state colour solid) or the
// inside (`picture` through `lut`, the fill where it is 0).
Rgb expected_cell_pixel(Rgb ground, int x, int y, const PixieData* picture,
                        unsigned char frame_ink,
                        const std::array<unsigned char, 256>* lut = nullptr)
{
    if (y == 0 || y == kCellSize - 1 || x == 0 || x == kCellSize - 1)
        return rgb_arm(ground, palette_rgb(frame_ink),
                       frame_ink == kFrameInk ? kIconAlpha : 255u);
    unsigned char p = picture != nullptr
        ? picture->data[static_cast<std::size_t>((y - 1) * 16 + (x - 1))]
        : 0;
    if (lut != nullptr)
        p = (*lut)[p];
    return p == 0 ? rgb_arm(ground, palette_rgb(kCellFill), kFillAlpha)
                  : rgb_arm(ground, palette_rgb(p), kIconAlpha);
}

// Pixels of the 18x18 cell at `cell` whose colour is not the one-write
// blend of its element over the ground, the ground read on the same row at
// `ground_x` (the column between keys 1 and 2, lm+20, which no cell
// covers). `ring_only` checks the frame alone.
int cell_rgb_misses(const RenderRgb& frame, CellAt cell, int ground_x,
                    const PixieData* picture, unsigned char frame_ink,
                    const std::array<unsigned char, 256>* lut = nullptr,
                    bool ring_only = false)
{
    int misses = 0;
    for (int y = 0; y < kCellSize; ++y)
        for (int x = 0; x < kCellSize; ++x)
        {
            const bool ring =
                y == 0 || y == kCellSize - 1 || x == 0 || x == kCellSize - 1;
            if (ring_only && !ring)
                continue;
            const Rgb want = expected_cell_pixel(
                frame.at(ground_x, cell.y + y), x, y, picture, frame_ink, lut);
            misses += frame.at(cell.x + x, cell.y + y) != want;
        }
    return misses;
}

// The picture a slot shows for `path`: the file when the tree ships it,
// else the generic tile (icons/_missing.png).
PixieData drawn_icon(const char* path)
{
    const std::string file = std::string("pix/") + path;
    return icon_file(std::filesystem::exists(file) ? path
                                                   : "icons/_missing.png");
}

// A HUD sprite plane pixel (straight ARGB).
Rgba plane_px(SDL_Surface* plane, int x, int y)
{
    Rgba c{};
    if (plane == nullptr || x < 0 || y < 0 || x >= plane->w || y >= plane->h)
        return c;
    const auto* const row = reinterpret_cast<const Uint32*>(
        static_cast<const Uint8*>(plane->pixels) +
        static_cast<std::ptrdiff_t>(y) * plane->pitch);
    SDL_GetRGBA(row[x], SDL_GetPixelFormatDetails(plane->format),
                SDL_GetSurfacePalette(plane), &c[0], &c[1], &c[2], &c[3]);
    return c;
}

Rgba rgba(Rgb c, Uint8 a) { return {c[0], c[1], c[2], a}; }

// The plane bytes a cell of the half strip must hold at plane (x, y) of its
// 18x18 (x, y relative to the cell): straight colour with its element's
// alpha.
Rgba expected_plane_pixel(int x, int y, const PixieData* picture,
                          unsigned char frame_ink,
                          const std::array<unsigned char, 256>* lut = nullptr)
{
    if (y == 0 || y == kCellSize - 1 || x == 0 || x == kCellSize - 1)
        return rgba(palette_rgb(frame_ink),
                    frame_ink == kFrameInk ? kIconAlpha : 255);
    unsigned char p = picture != nullptr
        ? picture->data[static_cast<std::size_t>((y - 1) * 16 + (x - 1))]
        : 0;
    if (lut != nullptr)
        p = (*lut)[p];
    return p == 0 ? rgba(palette_rgb(kCellFill), kFillAlpha)
                  : rgba(palette_rgb(p), kIconAlpha);
}

// Pixels of key `key`'s cell in `plane` that are not their exact bytes.
int plane_cell_misses(SDL_Surface* plane, int key, const PixieData* picture,
                      unsigned char frame_ink,
                      const std::array<unsigned char, 256>* lut = nullptr)
{
    const int x0 = 1 + kCellPitch * (key - 1);
    int misses = 0;
    for (int y = 0; y < kCellSize; ++y)
        for (int x = 0; x < kCellSize; ++x)
            misses += plane_px(plane, x0 + x, y) !=
                      expected_plane_pixel(x, y, picture, frame_ink, lut);
    return misses;
}

// The `belt_strip` trace of `view`: whether its strip is half size and
// where its top-left lands on the canvas.
struct BeltStripAt
{
    bool found = false;
    int half = -1;
    int dst_x = 0;
    int dst_y = 0;
    float scale = 0.0f;
};

BeltStripAt belt_strip_for_view(int view)
{
    BeltStripAt at;
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category != "hud" ||
            entry.message.rfind("belt_strip half=", 0) != 0)
            continue;
        BeltStripAt line;
        int v = -1;
        if (std::sscanf(entry.message.c_str(),
                        "belt_strip half=%d dst_x=%d dst_y=%d scale=%f view=%d",
                        &line.half, &line.dst_x, &line.dst_y, &line.scale,
                        &v) == 5 &&
            v == view)
        {
            line.found = true;
            at = line;
        }
    }
    return at;
}

// The window size for a test, put back after (the classic-canvas restore
// in tests/integration/test_canvas_scale.cpp, without its zoom reset: the
// GladHud fixture pins the classic world).
struct HudWindowSize
{
    int win_w = 0;
    int win_h = 0;
    float old_window_w;
    float old_window_h;
    HudWindowSize(int w, int h)
        : old_window_w(og::runtime::current_session->window_w_),
          old_window_h(og::runtime::current_session->window_h_)
    {
        SDL_GetWindowSize(E_Screen->window, &win_w, &win_h);
        apply(w, h, static_cast<float>(w), static_cast<float>(h));
    }
    ~HudWindowSize() { apply(win_w, win_h, old_window_w, old_window_h); }
    HudWindowSize(const HudWindowSize&) = delete;
    HudWindowSize& operator=(const HudWindowSize&) = delete;

    static void apply(int w, int h, float session_w, float session_h)
    {
        (void)SDL_SetWindowSize(E_Screen->window, w, h);
        (void)SDL_SyncWindow(E_Screen->window);
        og::runtime::current_session->window_w_ = session_w;
        og::runtime::current_session->window_h_ = session_h;
        update_overscan_setting();
    }
};

// The scene the belt tests share: `seats` views (ready_for_battle), each
// watching its own hero, HUD prefs pinned. Destructors restore the world
// and the view set.
struct BeltHudScene
{
    screen* s;
    HudObListSwap swap;
    FreezeGuard freeze_guard;
    NewSpecialsGuard specials_guard;
    ViewCountGuard view_count_guard;
    std::vector<walker*> heroes;

    BeltHudScene(int seats, unsigned char family, short level)
        : s(og::runtime::current_session->myscreen_),
          freeze_guard(s->world()),
          specials_guard(s->world()),
          view_count_guard(*s)
    {
        s->ready_for_battle(static_cast<short>(seats));
        s->world().enemy_freeze = 0;
        s->world().new_specials = 1;
        for (int i = 0; i < s->numviews; ++i)
        {
            auto hero = make_belt_hero(family, level,
                                       static_cast<signed char>(i));
            heroes.push_back(hero.get());
            s->world().oblist.push_back(std::move(hero));
            viewscreen& view = *s->viewob[i];
            view.control = heroes.back();
            view.prefs[PREF_VIEW] = PREF_VIEW_FULL;
            view.resize(static_cast<char>(PREF_VIEW_FULL));
            view.prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
            view.prefs[PREF_LIFE] = PREF_LIFE_OFF;
            view.prefs[PREF_SCORE] = PREF_SCORE_OFF;
            view.prefs[PREF_FOES] = PREF_FOES_OFF;
        }
    }

    ~BeltHudScene()
    {
        for (int i = 0; i < s->numviews; ++i)
            if (s->viewob[i] != nullptr)
                s->viewob[i]->control = nullptr;
    }

    // One HUD frame over the cleared canvas. The HUD sprite planes the last
    // one queued are dropped first, as a gameplay frame's start does
    // (Screen::begin_gameplay_frame): plane i is the i-th half strip drawn.
    std::array<unsigned char, 64000> draw()
    {
        trace_clear();
        E_Screen->discard_hud_sprites_for_testing();
        s->clearbuffer();
        EXPECT_EQ(1, (int)new_score_panel(s, 1));
        return capture_rendered_frame(*s);
    }

    // The same frame, read as colour.
    RenderRgb draw_rgb()
    {
        (void)draw();
        return capture_render_rgb();
    }

    // Presents the frame drawn last (the HUD sprite planes composite here)
    // and reads the window back.
    PhysicalFrame present(const char* name = "belt_hud")
    {
        PhysicalFrame frame;
        frame.name = name;
        s->buffer_to_screen(0, 0, s->canvas_w(), s->canvas_h());
        EXPECT_TRUE(read_physical_frame_here(frame));
        return frame;
    }
};

} // namespace

// Two seats: each pane is a full panel, and split screen draws the strip at
// half size into a HUD sprite plane: 58x26 plane pixels (the strip, a
// shadow column on the left, a shadow row below) composited onto the canvas
// rectangle (lm+1, bm-32, 29, 13), three rows clear of XP (bm-16). The
// box's top grows to bm-34 (down to bm-2 with the score shown, to bm-19
// without it), and the frozen-time and seat-timer cells ride 8 above it at
// bm-42 (the seat's clock at bm-48 while the freeze runs). Inside the plane
// each cell pixel is written once: the picture at (its colour, 192), the
// fill where the picture is transparent at (72,72,72, 112), the black frame
// at 192, the labels solid, nothing between the cells. The strip is not on
// the canvas, and at the 640x400 test window (2 screen pixels per canvas
// pixel) the plane is 1:1 on the screen.
//
// RED (planted): blend_pixel keyed on the old overlay gate (the plane's
// pixels keep alpha 0: every fill and picture probe fails); the fill drawn
// under the picture (a picture pixel's alpha reads ~220, not 192);
// kBeltHalfFullCellTop 32 -> 30 (the dst_y trace and the physical probe
// move); kBeltHudHalfFullBoxTop 34 -> 36 (the box top and the freeze row).
TEST_F(GladHud, belt_half_strip_two_seats_plane_at_bm_32_box_bm_34_timer_bm_42)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 7);
    screen* const s = scene.s;
    ASSERT_EQ(2, static_cast<int>(s->numviews));
    ASSERT_FLOAT_EQ(2.0f, s->hud_sprite_scale()) << "the 640x400 test window";
    s->viewob[0]->prefs[PREF_SCORE] = PREF_SCORE_ON;

    const auto frame = scene.draw();
    EXPECT_FALSE(trace_contains("hud", "spc_row"))
        << "the classic SPC row is the setting-off HUD";
    EXPECT_FALSE(trace_contains("hud", "belt_row"))
        << "no ability name is written in play";
    ASSERT_EQ(2u, E_Screen->hud_sprite_ready_count_for_testing())
        << "one plane per seat";
    const char* const icons[3] = {"icons/teleport.png", "icons/warp_space.png",
                                  "icons/freeze_time.png"};
    const PixieData teleport = icon_file("icons/teleport.png");
    ASSERT_TRUE(teleport.valid());
    for (int i = 0; i < 2; ++i)
    {
        SCOPED_TRACE(std::format("seat {}", i));
        const viewscreen& v = *s->viewob[i];
        const int lm = v.xloc;
        const int bm = v.endy;
        ASSERT_GE(v.endy - v.yloc, 150) << "a two-seat pane is a tall one";
        const BeltStripAt at = belt_strip_for_view(i);
        ASSERT_TRUE(at.found);
        EXPECT_EQ(1, at.half);
        EXPECT_EQ(lm + 1, at.dst_x);
        EXPECT_EQ(bm - kHalfFullTop, at.dst_y);
        const NativeWorldViewDestination d =
            E_Screen->hud_sprite_destination_for_testing(
                static_cast<std::size_t>(i));
        EXPECT_EQ(CanvasTarget::GameplayUI, d.canvas);
        EXPECT_EQ(lm + 1, d.x);
        EXPECT_EQ(bm - kHalfFullTop, d.y);
        EXPECT_EQ(29, d.w);
        EXPECT_EQ(13, d.h);
        SDL_Surface* const plane =
            E_Screen->hud_sprite_surface_for_testing(static_cast<std::size_t>(i));
        ASSERT_NE(nullptr, plane);
        ASSERT_EQ(kHalfPlaneW, plane->w);
        ASSERT_EQ(kHalfPlaneH, plane->h);
        for (int k = 1; k <= 3; ++k)
            EXPECT_TRUE(trace_contains(
                "hud", (belt_cell_trace(k, false, k, false, icons[k - 1],
                                        "castable") +
                        std::format(" x={} y=0 view={}", 1 + 19 * (k - 1), i))
                           .c_str()))
                << "key " << k << ": the cell's place in its plane";
        // Key 1: TELEPORT's own pixels, every one exact.
        EXPECT_EQ(0, plane_cell_misses(plane, 1, &teleport, kFrameInk));
        // A picture pixel, a fill pixel, the gap between cells, explicitly.
        int picture_px = -1;
        int fill_px = -1;
        for (int p = 0; p < 256 && (picture_px < 0 || fill_px < 0); ++p)
            (teleport.data[static_cast<std::size_t>(p)] != 0 ? picture_px
                                                             : fill_px) = p;
        ASSERT_GE(picture_px, 0);
        ASSERT_GE(fill_px, 0);
        const unsigned char index =
            teleport.data[static_cast<std::size_t>(picture_px)];
        EXPECT_EQ(rgba(palette_rgb(index), 192),
                  plane_px(plane, 2 + picture_px % 16, 1 + picture_px / 16))
            << "a picture pixel is its colour at 192, written once";
        EXPECT_EQ((Rgba{72, 72, 72, 112}),
                  plane_px(plane, 2 + fill_px % 16, 1 + fill_px / 16))
            << "the fill at 112 where the picture is transparent";
        EXPECT_EQ((Rgba{0, 0, 0, 0}), plane_px(plane, 19, 8))
            << "nothing between the cells";
        // The labels: rows 19-23 of the plane, solid ink, never half.
        int label_ink = 0;
        int label_half = 0;
        for (int y = 19; y < kHalfPlaneH; ++y)
            for (int x = 0; x < kHalfPlaneW; ++x)
            {
                const Uint8 a = plane_px(plane, x, y)[3];
                label_ink += a == 255;
                label_half += a != 0 && a != 255;
            }
        EXPECT_GT(label_ink, 10) << "the keys are lettered in the plane";
        EXPECT_EQ(0, label_half) << "the labels are solid";
        EXPECT_TRUE(trace_contains(
            "hud", belt_label_trace(1, "1", DARK_BLUE, false).c_str()));
        // The box's top bevel is the bm-34 scanline, nothing above it.
        EXPECT_NE(0, frame[static_cast<std::size_t>((bm - 34) * 320 + lm + 70)])
            << "the box top is bm-34";
        EXPECT_EQ(0, frame[static_cast<std::size_t>((bm - 35) * 320 + lm + 70)])
            << "nothing above the box";
        // The strip is not on the canvas: under its rectangle the box's
        // face (13), nothing else.
        int strip_on_canvas = 0;
        for (int y = bm - kHalfFullTop; y < bm - kHalfFullTop + 13; ++y)
            for (int x = lm + 2; x < lm + 30; ++x)
                strip_on_canvas += frame[static_cast<std::size_t>(y * 320 + x)] !=
                                   canonical_palette_index(13);
        EXPECT_EQ(0, strip_on_canvas);
    }
    // Seat 0 shows its score: the box runs on down to bm-2 around SC/XP.
    {
        const viewscreen& v = *s->viewob[0];
        EXPECT_NE(0, frame[static_cast<std::size_t>((v.endy - 2) * 320 +
                                                    v.xloc + 50)]);
        EXPECT_GT(frame_ink(frame, v.xloc + 2, v.endy - 8, v.xloc + 20,
                            v.endy - 2),
                  0)
            << "SC keeps its bm-8 row";
    }
    // Seat 1 hides it: the box ends at the plane's bottom (bm-19).
    {
        const viewscreen& v = *s->viewob[1];
        EXPECT_NE(0, frame[static_cast<std::size_t>((v.endy - 19) * 320 +
                                                    v.xloc + 50)]);
        EXPECT_EQ(0, frame[static_cast<std::size_t>((v.endy - 18) * 320 +
                                                    v.xloc + 50)]);
    }

    // The screen: at f = 2 the plane is 1:1, each probe the plane pixel
    // blended over the canvas under it (the box's face, doubled), within
    // one per channel.
    const RenderRgb canvas = capture_render_rgb();
    const PhysicalFrame shown = scene.present();
    ASSERT_EQ(640, shown.w);
    ASSERT_EQ(400, shown.h);
    {
        const viewscreen& v = *s->viewob[0];
        SDL_Surface* const plane = E_Screen->hud_sprite_surface_for_testing(0);
        const int ox = 2 * (v.xloc + 1);
        const int oy = 2 * (v.endy - kHalfFullTop);
        int probed = 0;
        int off = 0;
        for (int py = 0; py < kHalfPlaneH; ++py)
            for (int px = 0; px < kHalfPlaneW; ++px)
            {
                const Rgba src = plane_px(plane, px, py);
                const Rgb under = canvas.at(v.xloc + 1 + px / 2,
                                            v.endy - kHalfFullTop + py / 2);
                const Rgb got = shown.at(ox + px, oy + py);
                for (int c = 0; c < 3; ++c)
                {
                    const int want =
                        (src[static_cast<std::size_t>(c)] * src[3] +
                         under[static_cast<std::size_t>(c)] * (255 - src[3]) +
                         127) / 255;
                    off += std::abs(want - got[static_cast<std::size_t>(c)]) > 1;
                }
                ++probed;
            }
        EXPECT_EQ(kHalfPlaneW * kHalfPlaneH, probed);
        EXPECT_EQ(0, off) << "the plane lands 1:1 at (2*(lm+1), 2*(bm-32))";
        EXPECT_NE(shown.at(ox + 4, oy + 4), shown.at(ox - 2, oy + 4))
            << "a fill pixel differs from the box beside the strip";
    }

    // The cells: the freeze at bm-42, the seat's clock one row above it,
    // and at bm-42 itself with no freeze running.
    const int bm = s->viewob[0]->endy;
    s->world().enemy_freeze = 30;
    stage_possession(*scene.heroes[0], 300);
    scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", ("freeze_countdown left=30 secs=3 row=" +
                std::to_string(bm - 42)).c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", ("seat_timer label=POSSESS ticks=300 secs=25 row=" +
                std::to_string(bm - 48)).c_str()));
    s->world().enemy_freeze = 0;
    scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", ("seat_timer label=POSSESS ticks=300 secs=25 row=" +
                std::to_string(bm - 42)).c_str()));
}

// Four seats: compact panels, the half strip's plane at (lm+1, bm-16, 29,
// 13), its labels' shadow row ending at bm-3, clear of the box's bottom
// bevel at bm-2; the box from bm-18 to bm-2 ends at lm+31 (the strip's last
// column lm+29 plus its bevel). The frozen-time cell rides 8 above it at
// bm-26, and the seat's clock at bm-32, which a 99-row quadrant now holds
// (the full-size strip's bm-42 row was suppressed there). SHIFTER swaps the
// Archmage's slots to TELEPORT MARKER, CHAIN LIGHTNING and SUMMON
// ELEMENTAL, lettered S1 S2 S3, in the plane.
//
// RED (planted): kBeltHudHalfCompactBoxTop 18 -> 20 (the box top and the
// freeze row move); kBeltHudHalfCompactBoxRight 31 -> 59 (the box runs on
// past lm+31); kBeltHalfCompactCellTop 16 -> 26 (dst_y).
TEST_F(GladHud, belt_half_strip_four_seats_plane_at_bm_16_box_bm_18_right_lm_31)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(4, FAMILY_ARCHMAGE, 12);
    screen* const s = scene.s;
    ASSERT_EQ(4, static_cast<int>(s->numviews));

    auto frame = scene.draw();
    ASSERT_EQ(4u, E_Screen->hud_sprite_ready_count_for_testing());
    const char* const plain[3] = {"icons/teleport.png", "icons/heartburst.png",
                                  "icons/summon_image.png"};
    for (int i = 0; i < 4; ++i)
    {
        SCOPED_TRACE(std::format("seat {}", i));
        const viewscreen& v = *s->viewob[i];
        const int lm = v.xloc;
        const int bm = v.endy;
        ASSERT_LT(v.endy - v.yloc, 120) << "a quadrant";
        const BeltStripAt at = belt_strip_for_view(i);
        ASSERT_TRUE(at.found);
        EXPECT_EQ(1, at.half);
        EXPECT_EQ(lm + 1, at.dst_x);
        EXPECT_EQ(bm - kHalfCompactTop, at.dst_y);
        SDL_Surface* const plane =
            E_Screen->hud_sprite_surface_for_testing(static_cast<std::size_t>(i));
        for (int k = 1; k <= 3; ++k)
        {
            EXPECT_TRUE(trace_contains(
                "hud", (belt_cell_trace(k, false, k, false, plain[k - 1],
                                        "castable") +
                        std::format(" x={} y=0 view={}", 1 + 19 * (k - 1), i))
                           .c_str()))
                << "key " << k;
            const PixieData icon = drawn_icon(plain[k - 1]);
            EXPECT_EQ(0, plane_cell_misses(plane, k, &icon, kFrameInk))
                << "key " << k;
        }
        EXPECT_NE(0, frame[static_cast<std::size_t>((bm - 18) * 320 + lm + 20)])
            << "the box top is bm-18";
        EXPECT_EQ(0, frame[static_cast<std::size_t>((bm - 19) * 320 + lm + 20)])
            << "nothing above it";
        EXPECT_NE(0, frame[static_cast<std::size_t>((bm - 12) * 320 + lm + 31)])
            << "the box's right bevel is lm+31";
        EXPECT_EQ(0, frame[static_cast<std::size_t>((bm - 12) * 320 + lm + 32)])
            << "and nothing past it";
    }
    EXPECT_FALSE(trace_contains("hud", "belt_row"));

    ShifterHeld shift(2);
    frame = scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, true, 1, true, "icons/teleport_marker.png",
                               "castable")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(2, true, 2, true, "icons/chain_lightning.png",
                               "castable")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(3, true, 3, true,
                               "icons/summon_elemental.png", "castable")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(3, "S3", DARK_BLUE, false).c_str()));
    {
        const PixieData marker = drawn_icon("icons/teleport_marker.png");
        EXPECT_EQ(0, plane_cell_misses(E_Screen->hud_sprite_surface_for_testing(2),
                                       1, &marker, kFrameInk))
            << "seat 2's plane shows the SHIFTER row";
    }

    const int bm = s->viewob[0]->endy;
    s->world().enemy_freeze = 30;
    stage_possession(*scene.heroes[0], 300);
    scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", ("freeze_countdown left=30 secs=3 row=" +
                std::to_string(bm - 26)).c_str()))
        << "the compact half box top is bm-18, so the cell rides at bm-26";
    EXPECT_TRUE(trace_contains(
        "hud", ("seat_timer label=POSSESS ticks=300 secs=25 row=" +
                std::to_string(bm - 32)).c_str()))
        << "and the seat's clock fits above it in a quadrant";
    s->world().enemy_freeze = 0;
}

// Three seats, every pane: in the FULL layout P1 is a tall full panel (its
// half strip at bm-32) and P2/P3 are compact quadrants (bm-16); in the
// PANELS layout all three 100px columns, too narrow for the full-size strip
// (lm+57 is not left of rm-66 = lm+34), carry the half strip (its last
// column lm+29), P1's full panel and P2/P3's compact ones, and no text rows.
//
// RED (planted): belt_half keyed on numviews > 2 (two seats lose it: the
// two-seat test); keyed on compact_score_panel (P1 of three draws full
// size); place_belt_strip's half right edge lm+57 (the columns yield).
TEST_F(GladHud, belt_half_strip_three_seats_every_pane)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(3, FAMILY_MAGE, 13);
    screen* const s = scene.s;
    ASSERT_EQ(3, static_cast<int>(s->numviews));
    for (const signed char mode : {static_cast<signed char>(PREF_VIEW_FULL),
                                   static_cast<signed char>(PREF_VIEW_PANELS)})
    {
        SCOPED_TRACE(std::format("PREF_VIEW {}", static_cast<int>(mode)));
        for (int i = 0; i < 3; ++i)
        {
            s->viewob[i]->prefs[PREF_VIEW] = mode;
            s->viewob[i]->resize(static_cast<char>(mode));
        }
        (void)scene.draw();
        EXPECT_FALSE(trace_contains("hud", "belt_row"));
        EXPECT_FALSE(trace_contains("hud", "belt_strip_yields"));
        ASSERT_EQ(3u, E_Screen->hud_sprite_ready_count_for_testing());
        for (int i = 0; i < 3; ++i)
        {
            const viewscreen& v = *s->viewob[i];
            const BeltStripAt at = belt_strip_for_view(i);
            ASSERT_TRUE(at.found) << "seat " << i;
            EXPECT_EQ(1, at.half) << "seat " << i;
            const int top = i == 0 ? kHalfFullTop : kHalfCompactTop;
            EXPECT_EQ(v.endy - top, at.dst_y)
                << "seat " << i << ": P1 is a full panel, P2/P3 compact";
            EXPECT_TRUE(trace_contains(
                "hud", std::format("x=39 y=0 view={}", i).c_str()))
                << "seat " << i << ": all three cells in the plane";
            if (mode == PREF_VIEW_PANELS)
            {
                EXPECT_LE(v.endx - v.xloc, 110) << "a narrow column";
                EXPECT_LT(at.dst_x + 28, v.endx - 66)
                    << "seat " << i << ": the strip ends left of the radar";
            }
        }
    }
    for (int i = 0; i < 3; ++i)
    {
        s->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
        s->viewob[i]->resize(static_cast<char>(PREF_VIEW_FULL));
    }
}

// The state frames stay solid in the plane: the short slot's red ring is
// (palette 40, 255), the held slot's white ring (palette 31, 255), the
// picture inside them still at 192.
//
// RED (planted): the ring always at the picture's alpha (the red reads 192);
// BeltAlpha.frame 255 -> 128.
TEST_F(GladHud, belt_half_strip_short_and_pressed_frames_are_solid)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 13);
    scene.heroes[0]->stats()->set_magicpoints(0.0f);
    KeyHeld spec2(1, KEY_SPEC2);
    (void)scene.draw();
    EXPECT_TRUE(trace_contains("hud", "state=short"));
    EXPECT_TRUE(trace_contains("hud", "pressed=1 frame=31"));
    SDL_Surface* const short_plane = E_Screen->hud_sprite_surface_for_testing(0);
    SDL_Surface* const held_plane = E_Screen->hud_sprite_surface_for_testing(1);
    const PixieData teleport = icon_file("icons/teleport.png");
    const PixieData warp = drawn_icon("icons/warp_space.png");
    EXPECT_EQ(0, plane_cell_misses(short_plane, 1, &teleport, kFrameShortInk))
        << "seat 0 cannot pay: a solid red ring round the picture at 192";
    EXPECT_EQ(rgba(palette_rgb(kFrameShortInk), 255), plane_px(short_plane, 1, 0));
    EXPECT_EQ(0, plane_cell_misses(held_plane, 2, &warp, kFramePressedInk))
        << "seat 1 holds SPEC 2: a solid white ring";
    EXPECT_EQ(rgba(palette_rgb(kFramePressedInk), 255),
              plane_px(held_plane, 20, 0));
    EXPECT_EQ(0, plane_cell_misses(held_plane, 1, &teleport, kFrameInk))
        << "its other slots keep the black ring at 192";
}

// The shipped mode itself: a 16:10 window at zoom 1.0 with smoothing off
// shares one 320x200 surface between the world and the HUD, with no
// gameplay overlay (the fixture pins it so). The plane is available there
// (2 screen pixels per canvas pixel at 640x400) and the half strip draws.
//
// RED (planted): hud_sprite_scale() answering 0 without an overlay (no
// half=1 trace, the strip full size at bm-44).
TEST_F(GladHud, belt_half_strip_draws_in_the_shipped_classic_mode)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 13);
    scene.s->begin_gameplay_frame();
    EXPECT_FALSE(E_Screen->gameplay_ui_overlay_active())
        << "the shipped classic mode has no overlay";
    EXPECT_FLOAT_EQ(2.0f, scene.s->hud_sprite_scale());
    (void)scene.draw();
    EXPECT_TRUE(trace_contains("hud", "belt_strip half=1"));
    EXPECT_FALSE(trace_contains("hud", "belt_strip half=0"));
    EXPECT_FALSE(trace_contains("hud", "belt_half_fallback"));
}

// Below two screen pixels per canvas pixel (a 480x300 window: 1.5) the half
// strip would have fewer screen pixels than the icon has, so split screen
// keeps today's full-size strip: cells at bm-44, the box at bm-46. And at
// 1280x800 (4 per canvas pixel) the plane's 58x26 pixels cover 116x52
// screen pixels, each a 2x2 block.
//
// RED (planted): kBeltHalfMinScale 2.0 -> 1.0 (the 480x300 window draws the
// half strip); the plane texture sampled linearly (the 2x2 blocks blur).
TEST_F(GladHud, belt_half_strip_falls_back_to_full_size_below_2x)
{
    ScopedAbilitySelect on(true);
    {
        HudWindowSize small(480, 300);
        BeltHudScene scene(2, FAMILY_MAGE, 13);
        EXPECT_FLOAT_EQ(1.5f, scene.s->hud_sprite_scale());
        const auto frame = scene.draw();
        EXPECT_FALSE(trace_contains("hud", "belt_strip half=1"));
        EXPECT_EQ(0u, E_Screen->hud_sprite_ready_count_for_testing());
        for (int i = 0; i < 2; ++i)
        {
            const viewscreen& v = *scene.s->viewob[i];
            const BeltStripAt at = belt_strip_for_view(i);
            ASSERT_TRUE(at.found);
            EXPECT_EQ(0, at.half);
            EXPECT_EQ(v.endy - kFullCellTop, at.dst_y);
            EXPECT_TRUE(trace_contains(
                "hud", std::format("x={} y={} view={}", v.xloc + 2,
                                   v.endy - kFullCellTop, i)
                           .c_str()));
            EXPECT_NE(0, frame[static_cast<std::size_t>((v.endy - 46) * 320 +
                                                        v.xloc + 70)])
                << "seat " << i << ": the full-size box top is bm-46";
        }
    }
    {
        HudWindowSize big(1280, 800);
        BeltHudScene scene(2, FAMILY_MAGE, 13);
        EXPECT_FLOAT_EQ(4.0f, scene.s->hud_sprite_scale());
        (void)scene.draw();
        ASSERT_EQ(2u, E_Screen->hud_sprite_ready_count_for_testing());
        SDL_Surface* const plane = E_Screen->hud_sprite_surface_for_testing(0);
        const viewscreen& v = *scene.s->viewob[0];
        const PhysicalFrame shown = scene.present("belt_hud_1280");
        ASSERT_EQ(1280, shown.w);
        ASSERT_EQ(800, shown.h);
        const int ox = 4 * (v.xloc + 1);
        const int oy = 4 * (v.endy - kHalfFullTop);
        int uneven = 0;
        int lit = 0;
        for (int py = 0; py < kHalfPlaneH; ++py)
            for (int px = 0; px < kHalfPlaneW; ++px)
            {
                const Rgb c = shown.at(ox + 2 * px, oy + 2 * py);
                uneven += shown.at(ox + 2 * px + 1, oy + 2 * py) != c ||
                          shown.at(ox + 2 * px, oy + 2 * py + 1) != c ||
                          shown.at(ox + 2 * px + 1, oy + 2 * py + 1) != c;
                lit += plane_px(plane, px, py)[3] != 0;
            }
        EXPECT_EQ(0, uneven) << "every plane pixel a sharp 2x2 block";
        EXPECT_GT(lit, 900) << "the strip is in the plane";
        // Just past the footprint the box's face, not the strip.
        EXPECT_EQ(shown.at(ox + 116, oy + 8), shown.at(ox + 120, oy + 8));
    }
}

// One local view keeps today's full-size strip (no plane; a network client,
// one view on its own machine, is this case), and a plane that will not
// open falls back to the full-size strip, never a blank HUD.
//
// RED (planted): belt_half keyed on numviews >= 1 (one seat draws a plane);
// the fallback's draw dropped (no belt_cell after belt_half_fallback).
TEST_F(GladHud, belt_half_strip_is_absent_for_one_view_and_a_network_client)
{
    ScopedAbilitySelect on(true);
    {
        BeltHudScene scene(1, FAMILY_MAGE, 13);
        (void)scene.draw();
        EXPECT_EQ(0u, E_Screen->hud_sprite_ready_count_for_testing());
        EXPECT_TRUE(trace_contains("hud", "belt_strip half=0"));
        const viewscreen& v = *scene.s->viewob[0];
        EXPECT_TRUE(trace_contains(
            "hud", std::format("x={} y={} view=0", v.xloc + 2,
                               v.endy - kFullCellTop)
                       .c_str()));
        // Its labels on the canvas, between the cells' frame (bm-27) and
        // the box's bottom bevel (bm-19): the glyphs' rows bm-25..bm-21.
        const auto frame = scene.draw();
        for (int k = 1; k <= 3; ++k)
            EXPECT_EQ(std::make_pair(v.endy - 25, v.endy - 21),
                      label_rows(frame, cell_at(v, k).x, v.xloc + 20,
                                 v.endy - 26, v.endy - 19))
                << "key " << k << " is lettered at bm-25";
    }
    {
        BeltHudScene scene(2, FAMILY_MAGE, 13);
        E_Screen->fail_next_hud_sprite_allocation_for_testing();
        (void)scene.draw();
        EXPECT_TRUE(trace_contains("hud", "belt_half_fallback reason=no_plane view=0"));
        const viewscreen& v = *scene.s->viewob[0];
        EXPECT_TRUE(trace_contains(
            "hud", std::format("x={} y={} view=0", v.xloc + 2,
                               v.endy - kFullCellTop)
                       .c_str()))
            << "seat 0 drew its strip full size on the canvas";
        EXPECT_EQ(1u, E_Screen->hud_sprite_ready_count_for_testing())
            << "seat 1's plane opened";
    }
}

// The pause menu's backdrop and an F-key screenshot are composed from the
// world frame (Screen::compose_gameplay_ui_for_capture). In the shipped
// classic mode there is no overlay, no presentation slice and no camera
// plane, so without the HUD sprite planes in that composition the backdrop
// would show the panes with no hotbar. With them it carries the slots, at
// the canvas's own size (nearest).
//
// RED (planted): the composition's early-out without the HUD sprite term
// (nullptr); composite_hud_sprites_for_capture skipped (the slot is black).
TEST_F(GladHud, belt_half_strip_in_the_pause_backdrop_and_screenshot)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 13);
    for (int i = 0; i < 2; ++i)
        scene.s->viewob[i]->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    (void)scene.draw();
    ASSERT_EQ(2u, E_Screen->hud_sprite_ready_count_for_testing());
    ASSERT_FALSE(E_Screen->gameplay_ui_overlay_active());
    SDL_Surface* const composed =
        E_Screen->compose_gameplay_ui_for_capture(E_Screen->render);
    ASSERT_NE(nullptr, composed) << "the HUD sprites make a composition";
    const viewscreen& v = *scene.s->viewob[1];
    const auto px = [composed](int x, int y) {
        const auto* const row = reinterpret_cast<const Uint32*>(
            static_cast<const Uint8*>(composed->pixels) +
            static_cast<std::ptrdiff_t>(y) * composed->pitch);
        Rgb c{};
        SDL_GetRGB(row[x], SDL_GetPixelFormatDetails(composed->format), nullptr,
                   &c[0], &c[1], &c[2]);
        return c;
    };
    // Inside key 1's fill (plane rows 4-5, columns 4-5: TELEPORT's empty
    // corner), over the cleared black scene: 72 at 112/255.
    int slot = 0;
    for (int y = v.endy - kHalfFullTop; y < v.endy - kHalfFullTop + 9; ++y)
        for (int x = v.xloc + 1; x < v.xloc + 10; ++x)
            slot += px(x, y) != Rgb{0, 0, 0};
    EXPECT_GT(slot, 40) << "key 1's slot is in the backdrop";
    // The fill's own colour, 72 at 112/255 over black, where the slot's
    // inside is transparent picture.
    const auto fill_like = [](Rgb c) {
        return std::abs(c[0] - 31) <= 2 && c[0] == c[1] && c[1] == c[2];
    };
    int fill = 0;
    for (int y = v.endy - kHalfFullTop; y < v.endy - kHalfFullTop + 9; ++y)
        for (int x = v.xloc + 1; x < v.xloc + 10; ++x)
            fill += fill_like(px(x, y));
    EXPECT_GT(fill, 10) << "the see-through fill is in the backdrop";
    SDL_DestroySurface(composed);

    // The pause menu's own path seeds its canvas from that composition.
    scene.s->prepare_ui_canvas_from_world();
    scene.s->set_active_canvas(CanvasTarget::UI);
    const RenderRgb backdrop = capture_render_rgb();
    scene.s->set_active_canvas(CanvasTarget::World);
    int backdrop_fill = 0;
    for (int y = v.endy - kHalfFullTop; y < v.endy - kHalfFullTop + 9; ++y)
        for (int x = v.xloc + 1; x < v.xloc + 10; ++x)
            backdrop_fill += fill_like(backdrop.at(x, y));
    EXPECT_GT(backdrop_fill, 10) << "the PAUSED backdrop shows the slot";
}

// The cell shows the icon's own pixels: inside the frame the file's
// indices where the icon is opaque and the fill (18) where it is not, in
// both looks (the slot is filled 18 on the box too: one ground), each pixel
// written once and see-through: the fill at 112, the picture and the black
// frame at 192, blended into what is under the slot (the box's face, or
// the cleared black scene with no box). A slot whose ability names a file
// the tree does not ship yet draws the generic tile, icons/_missing.png.
//
// RED (planted): the picture loop dropped (the window is all fill); the
// fill drawn under the picture too (a picture pixel blends twice); the
// cell drawn solid (alpha 255: every inside pixel misses).
TEST_F(GladHud, belt_cell_shows_the_icons_own_pixels_on_the_fill)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 13);
    const viewscreen& v = *scene.s->viewob[0];
    const PixieData teleport = icon_file("icons/teleport.png");
    const PixieData missing = icon_file("icons/_missing.png");
    ASSERT_TRUE(teleport.valid() && missing.valid());

    for (const bool boxed : {true, false})
    {
        SCOPED_TRACE(boxed ? "box look" : "no-box look");
        scene.s->viewob[0]->prefs[PREF_OVERLAY] =
            boxed ? PREF_OVERLAY_ON : PREF_OVERLAY_OFF;
        const RenderRgb frame = scene.draw_rgb();
        EXPECT_EQ((boxed ? palette_rgb(13) : Rgb{0, 0, 0}),
                  frame.at(v.xloc + 20, cell_at(v, 1).y + 8))
            << "the ground under the strip";
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20,
                                     &teleport, kFrameInk))
            << "key 1 is TELEPORT's own pixels on the see-through fill";
        EXPECT_TRUE(trace_contains(
            "hud", "belt_cell key=1 shift=0 slot=1 alt=0 icon=icons/teleport.png"));
        EXPECT_TRUE(trace_contains("hud", "drawn=icons/teleport.png"));
        // Only while WARP SPACE's file is not in the tree: once its art
        // lands this arm goes quiet. The generic tile stays pinned without
        // a condition by belt_cell_draws_the_generic_tile_for_a_family_without_icons.
        if (!std::filesystem::exists("pix/icons/warp_space.png"))
        {
            EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 2), v.xloc + 20,
                                         &missing, kFrameInk))
                << "an icon the tree does not ship yet draws the generic tile";
            EXPECT_TRUE(trace_contains("hud", "drawn=icons/_missing.png"));
        }
        // Over the cleared scene the arithmetic is plain: the fill is 72 at
        // 112/256 = 31 grey.
        if (!boxed)
        {
            int fill = 0;
            for (int y = 1; y < 17; ++y)
                for (int x = 1; x < 17; ++x)
                    fill += frame.at(cell_at(v, 1).x + x, cell_at(v, 1).y + y) ==
                            Rgb{31, 31, 31};
            EXPECT_GT(fill, 100) << "the icon sits on the see-through fill";
        }
    }
}

// Overlay mode (any zoom other than 1.0, a 16:9 window, SAI/Eagle): the
// HUD draws on the transparent gameplay overlay, which holds straight
// alpha, and the present blends it over the world. A one-seat strip lands
// there as (colour, alpha) pairs: the fill (72,72,72, 112) where the
// picture is transparent, the picture at (its colour, 192), the black frame
// (0,0,0, 192).
//
// RED (planted): blend_pixel's straight arm keyed on the HUD sprite plane
// alone (the overlay keeps alpha 0 under the slots).
TEST_F(GladHud, belt_one_seat_strip_is_straight_alpha_on_the_overlay)
{
    ScopedAbilitySelect on(true);
    screen* const s = og::runtime::current_session->myscreen_;
    s->set_world_canvas_pinned_classic(false);
    E_Screen->set_world_zoom(5, og::WorldScaleMode::Integer, 640, 400);
    s->relayout_views();
    s->set_active_canvas(CanvasTarget::World);
    struct Restore
    {
        screen* s;
        ~Restore()
        {
            E_Screen->set_world_zoom(og::kZoomStepsMax,
                                     og::WorldScaleMode::Integer, 640, 400);
            s->set_world_canvas_pinned_classic(true);
            s->relayout_views();
            s->set_active_canvas(CanvasTarget::World);
        }
    } restore{s};
    {
        BeltHudScene scene(1, FAMILY_MAGE, 13);
        s->viewob[0]->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
        s->begin_gameplay_frame();
        ASSERT_TRUE(E_Screen->gameplay_ui_overlay_active())
            << "a zoomed world draws its HUD on the overlay";
        trace_clear();
        EXPECT_EQ(1, (int)new_score_panel(s, 1));
        SDL_Surface* const overlay = E_Screen->gameplay_ui_overlay_surface();
        ASSERT_NE(nullptr, overlay);
        ASSERT_EQ(320, overlay->w);
        const BeltStripAt at = belt_strip_for_view(0);
        ASSERT_TRUE(at.found);
        EXPECT_EQ(0, at.half) << "one seat: full size";
        const int cx = at.dst_x + 1;  // key 1's frame: lm+2
        const int cy = at.dst_y;
        const PixieData teleport = icon_file("icons/teleport.png");
        ASSERT_TRUE(teleport.valid());
        int misses = 0;
        for (int y = 0; y < kCellSize; ++y)
            for (int x = 0; x < kCellSize; ++x)
                misses += plane_px(overlay, cx + x, cy + y) !=
                          expected_plane_pixel(x, y, &teleport, kFrameInk);
        EXPECT_EQ(0, misses) << "key 1 as straight-alpha pairs on the overlay";
        EXPECT_EQ((Rgba{0, 0, 0, 192}), plane_px(overlay, cx, cy));
        E_Screen->discard_gameplay_ui_frame();
    }
}

// A locked slot shows the grey copy (og::ui::locked_icon_lut: outlines stay
// black, every colour goes to 21..31) and is lettered with the level it
// opens at, in the dim ink; it never melts into the fill: its picture has
// at least 30 pixels that are not the fill. A locked slot never flashes,
// even with its key held. The grey copy is drawn at the picture's alpha.
//
// RED (planted): the locked arm draws icon->ready (the window is not the
// LUT copy); the "L<level>" label replaced by the key.
TEST_F(GladHud, belt_cell_locked_is_the_grey_copy_lettered_with_its_level)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 1);
    const viewscreen& v = *scene.s->viewob[0];
    walker& hero = *scene.heroes[0];
    const auto* const lut = &og::ui::locked_icon_lut();
    const auto stands_off = [&](const PixieData& picture, const char* what) {
        int not_fill = 0;
        for (int i = 0; i < 256; ++i)
            not_fill += (*lut)[picture.data[static_cast<std::size_t>(i)]] != 0;
        EXPECT_GE(not_fill, 30) << what << ": the picture stands off the fill";
    };

    KeyHeld spec3(0, KEY_SPEC3);
    auto frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(3, false, 3, false, "icons/freeze_time.png",
                               "locked")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(3, "L7", kBeltDimInkBox, false).c_str()))
        << "FREEZE TIME opens at level 7";
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(2, "L4", kBeltDimInkBox, false).c_str()));
    const PixieData freeze = drawn_icon("icons/freeze_time.png");
    stands_off(freeze, "key 3, locked");
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 3), v.xloc + 20, &freeze,
                                 kFrameInk, lut))
        << "the grey copy in a black frame: a locked slot never flashes, its "
           "key held or not";
    EXPECT_TRUE(trace_contains(
        "hud", (belt_cell_trace(3, false, 3, false, "icons/freeze_time.png",
                                "locked") +
                std::format(" x={} y={} view=0 pressed=0 frame=16",
                            cell_at(v, 3).x, cell_at(v, 3).y))
                   .c_str()))
        << "the held key does not press a locked slot";

    // A real picture, locked: the Mage's HEARTBURST on SHIFTER + 3 opens at
    // 13. The window is the file through the LUT, on the fill.
    hero.stats()->set_level(10);
    ShifterHeld shift(0);
    frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(3, true, 5, false, "icons/heartburst.png",
                               "locked")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(3, "L13", kBeltDimInkBox, false).c_str()));
    const PixieData heartburst = icon_file("icons/heartburst.png");
    ASSERT_TRUE(heartburst.valid());
    stands_off(heartburst, "S3, locked HEARTBURST");
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 3), v.xloc + 20,
                                 &heartburst, kFrameInk, lut));

    // And TELEPORT (the blue ring, the red band) greyed by the level's
    // switch: a disabled walker's slots wear the same grey copy.
    hero.set_specials_disabled(true);
    ShifterHeld up(0, false);
    frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, false, 1, false, "icons/teleport.png",
                               "disabled")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", kBeltDimInkBox, false).c_str()));
    const PixieData teleport = icon_file("icons/teleport.png");
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, &teleport,
                                 kFrameInk, lut))
        << "key 1, disabled: the grey copy";
    hero.set_specials_disabled(false);
}

// The frame says the state: red while the MP cannot pay (the label too),
// white while the seat holds the slot's SPEC key; held AND short is white
// with the red label (pressed wins over short); the white follows the
// physical key, so with SHIFTER held key 1 lights the S1 slot.
//
// The red and white frames are solid; the black one is drawn at the
// picture's alpha.
//
// RED (planted): the pressed check reads KEY_SPECIAL for every slot (key 2
// held lights slot 1); the short frame left black; the state frames drawn
// at the picture's alpha.
TEST_F(GladHud, belt_cell_frame_red_when_short_white_while_held)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 13);
    const viewscreen& v = *scene.s->viewob[0];
    walker& hero = *scene.heroes[0];

    hero.stats()->set_magicpoints(0.0f);
    auto frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, false, 1, false, "icons/teleport.png",
                               "short")
                   .c_str()));
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, nullptr, kFrameShortInk, nullptr, true))
        << "too little MP: a red frame";
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", RED, false).c_str()))
        << "and a red key";

    {
        KeyHeld spec1(0, KEY_SPECIAL);
        frame = scene.draw_rgb();
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, nullptr, kFramePressedInk, nullptr, true))
            << "held and short: white wins";
        EXPECT_TRUE(trace_contains(
            "hud", belt_label_trace(1, "1", RED, false).c_str()))
            << "the label keeps its red";
        EXPECT_TRUE(trace_contains("hud", "pressed=1 frame=31"));
    }

    hero.stats()->set_magicpoints(1000.0f);
    {
        KeyHeld spec2(0, KEY_SPEC2);
        frame = scene.draw_rgb();
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 2), v.xloc + 20, nullptr, kFramePressedInk, nullptr, true))
            << "SPEC 2 held: slot 2 white";
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, nullptr, kFrameInk, nullptr, true))
            << "slot 1 stays black";
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 3), v.xloc + 20, nullptr, kFrameInk, nullptr, true));
        EXPECT_TRUE(trace_contains(
            "hud", belt_label_trace(2, "2", DARK_BLUE, false).c_str()));
    }
    {
        ShifterHeld shift(0);
        KeyHeld spec1(0, KEY_SPECIAL);
        frame = scene.draw_rgb();
        EXPECT_TRUE(trace_contains(
            "hud", belt_cell_trace(1, true, 1, true,
                                   "icons/teleport_marker.png", "castable")
                       .c_str()));
        EXPECT_TRUE(trace_contains("hud", "pressed=1"));
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, nullptr, kFramePressedInk, nullptr, true))
            << "SHIFTER + 1 lights the S1 slot";
    }
    frame = scene.draw_rgb();
    for (int k = 1; k <= 3; ++k)
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, k), v.xloc + 20, nullptr, kFrameInk, nullptr, true))
            << "released: key " << k << " black again";
    EXPECT_FALSE(trace_contains("hud", "pressed=1"));
}

// An empty slot is the bare fill in a black frame, its key in the dim ink;
// a family byte with no descriptor (a junk mirror value) shows three of
// them.
//
// RED (planted): an empty cell given the generic tile (its window is not
// all fill).
TEST_F(GladHud, belt_cell_empty_is_the_bare_fill)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_SOLDIER, 13);
    const viewscreen& v = *scene.s->viewob[0];
    walker& hero = *scene.heroes[0];

    ShifterHeld shift(0);
    KeyHeld spec2(0, KEY_SPEC2);
    auto frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(2, true, 0, false, "none", "empty").c_str()))
        << "a soldier has nothing on SHIFTER + 2";
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(2, "S2", kBeltDimInkBox, false).c_str()));
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 2), v.xloc + 20, nullptr,
                                 kFrameInk))
        << "the see-through fill in a black frame: an empty slot never flashes";

    hero.set_family(static_cast<std::uint8_t>(127));
    frame = scene.draw_rgb();
    for (int k = 1; k <= 3; ++k)
    {
        EXPECT_TRUE(trace_contains(
            "hud", belt_cell_trace(k, true, 0, false, "none", "empty").c_str()))
            << "key " << k;
        EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, k), v.xloc + 20,
                                     nullptr, kFrameInk))
            << "key " << k;
    }
    hero.set_family(std::uint8_t{253});
    scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(3, true, 0, false, "none", "empty").c_str()));
}

// The layer is the seat's PHYSICAL SHIFTER, not the walker's mirrored
// shifter_down (which under the belt is the alternate bit of the last cast).
// Held, the same three slots show the SHIFTER row's icons, lettered S1 S2
// S3.
//
// RED (planted): plan_belt_strip reads control.shifter_down() for the layer
// (the mirrored bit flips the slots with no key held).
TEST_F(GladHud, shift_held_swaps_the_strip_to_the_shifter_row)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 13);
    walker& hero = *scene.heroes[0];
    const viewscreen& v = *scene.s->viewob[0];
    const PixieData teleport = icon_file("icons/teleport.png");
    const PixieData heartburst = icon_file("icons/heartburst.png");
    ASSERT_TRUE(teleport.valid() && heartburst.valid());

    hero.set_shifter_down(1);
    auto frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, false, 1, false, "icons/teleport.png",
                               "castable")
                   .c_str()))
        << "the mirrored shifter_down does not pick the layer";
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, &teleport,
                                 kFrameInk));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", DARK_BLUE, false).c_str()));

    ShifterHeld shift(0);
    hero.set_shifter_down(0);
    frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, true, 1, true, "icons/teleport_marker.png",
                               "castable")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(2, true, 4, false, "icons/energy_wave.png",
                               "castable")
                   .c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(3, true, 5, false, "icons/heartburst.png",
                               "castable")
                   .c_str()));
    EXPECT_FALSE(trace_contains("hud", "belt_cell key=1 shift=0"));
    for (int k = 1; k <= 3; ++k)
        EXPECT_TRUE(trace_contains(
            "hud", belt_label_trace(k, std::format("S{}", k), DARK_BLUE, false)
                       .c_str()))
            << "key " << k;
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 3), v.xloc + 20,
                                 &heartburst, kFrameInk))
        << "SHIFTER + 3 shows HEARTBURST";
}

namespace {

// 8-bit luminance of a palette index (registers hold 0..63; the renderer
// multiplies by 4).
int palette_luma(unsigned char index)
{
    int r = 0, g = 0, b = 0;
    query_palette_reg(index, &r, &g, &b);
    return (299 * r * 4 + 587 * g * 4 + 114 * b * 4) / 1000;
}

// Pixels in [x0, x1) x [y0, y1) whose luminance is at least `step` away from
// the `background` index's: the strokes a player can tell from what is
// behind them.
int contrast_pixels(const std::array<unsigned char, 64000>& frame,
                    unsigned char background, int x0, int y0, int x1, int y1,
                    int step = 48)
{
    const int bg = palette_luma(background);
    int count = 0;
    for (int y = std::max(0, y0); y < std::min(200, y1); ++y)
        for (int x = std::max(0, x0); x < std::min(320, x1); ++x)
            count += std::abs(palette_luma(frame[static_cast<std::size_t>(
                                  y * 320 + x)]) - bg) >= step;
    return count;
}

} // namespace

// The labels read in both looks. Boxed: the key in the panel's DARK_BLUE, a
// locked "L7" in the dark grey 17, no shadow. No box (the shipped look):
// every label over a 1-px black shadow down-left, the ready key in YELLOW,
// the locked one in the light grey 27, legible on a grey stone floor and on
// black ground; the slots keep their own dark fill on any floor.
//
// RED (planted): the no-box shadow dropped (the stone count falls under the
// bar: the light ramp's 180 stroke is only 24 from the floor's 156).
TEST_F(GladHud, belt_labels_are_legible_on_the_box_and_on_stone)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 1);
    screen* const s = scene.s;
    const viewscreen& v = *s->viewob[0];
    const int bm = v.endy;
    const int label_y = bm - 25;
    const CellAt c3 = cell_at(v, 3);

    auto frame = scene.draw();
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(3, "L7", kBeltDimInkBox, false).c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", DARK_BLUE, false).c_str()));
    const unsigned char box_fill =
        frame[static_cast<std::size_t>((label_y - 1) * 320 + c3.x)];
    ASSERT_NE(0, static_cast<int>(box_fill)) << "the box is behind the labels";
    const int boxed = contrast_pixels(frame, box_fill, c3.x, label_y,
                                      c3.x + kCellSize, label_y + 6);
    EXPECT_GE(boxed, 12) << "L7 stands off the box's grey (" << boxed << ")";

    s->viewob[0]->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    constexpr unsigned char kStone = 25;
    const auto draw_on = [&](unsigned char floor) {
        trace_clear();
        s->clearbuffer();
        s->draw_box(v.xloc, v.yloc, v.endx - 1, v.endy - 1, floor, 1, 1);
        EXPECT_EQ(1, (int)new_score_panel(s, 1));
        return capture_rendered_frame(*s);
    };
    frame = draw_on(kStone);
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(3, "L7", kBeltDimInkPlain, true).c_str()));
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", YELLOW, true).c_str()))
        << "a ready key keeps its yellow, over a shadow";
    ASSERT_EQ(static_cast<int>(kStone),
              static_cast<int>(frame[static_cast<std::size_t>(
                  (label_y - 4) * 320 + v.xloc + 200)]))
        << "the floor is under the strip";
    const int stone = contrast_pixels(frame, kStone, c3.x - 1, label_y,
                                      c3.x + kCellSize, label_y + 7);
    EXPECT_GE(stone, 18) << "L7 reads on a stone floor (" << stone << ")";
    {
        const RenderRgb stone_rgb = capture_render_rgb();
        EXPECT_EQ(0, cell_rgb_misses(stone_rgb, c3, v.xloc + 20, nullptr,
                                     kFrameInk, nullptr, true))
            << "the slot keeps its see-through frame on the floor";
    }

    frame = draw_on(0);
    EXPECT_GE(contrast_pixels(frame, 0, c3.x - 1, label_y, c3.x + kCellSize,
                              label_y + 7),
              6)
        << "and on black ground";
}

// A family that declares no icons (a pack hero, harvested with no `icon`
// key) draws the generic tile in every slot, and the slot still shows its
// key and state. With not even the generic tile (a tree without pix/icons,
// here a set whose generic path is missing) the cell is its frame, its fill
// and its label: never a crash, never a blank HUD.
//
// RED (planted): the generic answer ignored (a null icon for a family with
// no icon key: the window is all fill); drawn= left at the declared path.
TEST_F(GladHud, belt_cell_draws_the_generic_tile_for_a_family_without_icons)
{
    ScopedAbilitySelect on(true);
    HudPackFamilyGuard pack_guard;
    ASSERT_EQ(1, install_hexknight_pack());
    BeltHudScene scene(1, FAMILY_SOLDIER, 13);
    const viewscreen& v = *scene.s->viewob[0];
    walker& hero = *scene.heroes[0];
    hero.set_family(static_cast<std::uint8_t>(NUM_FAMILIES));
    const PixieData missing = icon_file("icons/_missing.png");
    ASSERT_TRUE(missing.valid());

    auto frame = scene.draw_rgb();
    EXPECT_TRUE(trace_contains(
        "hud", belt_cell_trace(1, false, 2, false, "none", "castable").c_str()))
        << "HEXFIRE, slot 2, declares no icon";
    EXPECT_TRUE(trace_contains("hud", "drawn=icons/_missing.png"));
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, &missing,
                                 kFrameInk));

    // No generic tile at all: swap in a set whose generic path is missing.
    // The set is the session's (screen::ability_icons), the one the
    // ABILITIES screen shares.
    og::ui::AbilityIcons saved = std::move(scene.s->ability_icons());
    scene.s->ability_icons() = og::ui::AbilityIcons("icons/no_such_generic.png");
    frame = scene.draw_rgb();
    const auto bare_traced = trace_contains("hud", "drawn=none");
    scene.s->ability_icons() = std::move(saved);
    EXPECT_TRUE(bare_traced) << "the cell says it has no picture";
    EXPECT_EQ(0, cell_rgb_misses(frame, cell_at(v, 1), v.xloc + 20, nullptr,
                                 kFrameInk))
        << "the frame and the see-through fill alone";
    EXPECT_TRUE(trace_contains(
        "hud", belt_label_trace(1, "1", DARK_BLUE, false).c_str()))
        << "the key is still lettered";
}

// PREF_VIEW_3: a one-seat pane 80 scanlines tall (and 108 wide), where the
// hotbar (bm-44) and every belt row (bm-40 and below) would sit on the
// notification feed. The strip yields to the text rows, and each row says
// it yielded too; nothing is drawn.
//
// RED: the banner test dropped from plan_belt_rows (rows draw on the feed
// band and the suppression traces vanish); the box's no-row arm
// (belt_top == 0 -> top = bm-26) dropped (the score box loses its top).
// (The strip also fails the radar rule here, 108px wide; the feed alone is
// pinned by belt_strip_in_a_wide_short_pane_yields_to_the_feed.)
TEST_F(GladHud, belt_rows_in_an_80_scanline_pane_yield_to_the_feed)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 13);
    viewscreen& v = *scene.s->viewob[0];
    v.prefs[PREF_VIEW] = PREF_VIEW_3;
    v.resize(static_cast<char>(PREF_VIEW_3));
    ASSERT_EQ(80, v.endy - v.yloc);

    const auto frame = scene.draw();
    EXPECT_TRUE(trace_contains("hud", "belt_strip_yields"))
        << "the strip does not fit under the feed";
    EXPECT_FALSE(trace_contains("hud", "belt_cell"));
    for (int k = 1; k <= 3; ++k)
        EXPECT_TRUE(trace_contains(
            "hud", std::format("belt_row_suppressed key={}", k).c_str()));
    EXPECT_FALSE(trace_contains("hud", "belt_row key="));
    EXPECT_EQ(0, frame_ink(frame, v.xloc, v.yloc + 30, v.endx,
                           v.yloc + 30 + MAX_MESSAGES * 6))
        << "nothing on the feed band";

    // No row drew, but the score shows: the box still stands at bm-26..bm-2
    // around SC/XP, with nothing at the full panel's bm-42. (Probed at
    // lm+20: in this 108-px pane the box stops at rm-66 = lm+42, clear of
    // the radar block.)
    v.prefs[PREF_SCORE] = PREF_SCORE_ON;
    const auto scored = scene.draw();
    v.prefs[PREF_SCORE] = PREF_SCORE_OFF;
    EXPECT_FALSE(trace_contains("hud", "belt_row key="));
    EXPECT_NE(0, scored[static_cast<std::size_t>((v.endy - 26) * 320 +
                                                 v.xloc + 20)])
        << "the score box's top is bm-26";
    EXPECT_EQ(0, scored[static_cast<std::size_t>((v.endy - 27) * 320 +
                                                 v.xloc + 20)])
        << "nothing above it";
    v.prefs[PREF_VIEW] = PREF_VIEW_FULL;
    v.resize(static_cast<char>(PREF_VIEW_FULL));
}

// Two seats at PREF_VIEW_3: 152px wide (room for the strip left of the
// radar reserve) but 72 scanlines tall, so the strip's top (bm-44 = tm+28)
// would sit on the feed. The feed alone makes it yield.
//
// RED (planted): place_belt_strip's feed-floor test dropped (the strip draws
// on the feed band; the yield trace vanishes).
TEST_F(GladHud, belt_strip_in_a_wide_short_pane_yields_to_the_feed)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 13);
    for (int i = 0; i < 2; ++i)
    {
        viewscreen& v = *scene.s->viewob[i];
        v.prefs[PREF_VIEW] = PREF_VIEW_3;
        v.resize(static_cast<char>(PREF_VIEW_3));
        ASSERT_GE(v.endx - v.xloc, 124) << "wide enough for the strip";
        ASSERT_LT(v.endy - v.yloc - 44, 60) << "too short under the feed";
    }
    const auto frame = scene.draw();
    EXPECT_TRUE(trace_contains("hud", "belt_strip_yields"));
    EXPECT_FALSE(trace_contains("hud", "belt_cell"));
    for (int i = 0; i < 2; ++i)
    {
        viewscreen& v = *scene.s->viewob[i];
        EXPECT_EQ(0, frame_ink(frame, v.xloc, v.yloc + 30, v.endx,
                               v.yloc + 30 + MAX_MESSAGES * 6))
            << "seat " << i << ": nothing on the feed band";
        v.prefs[PREF_VIEW] = PREF_VIEW_FULL;
        v.resize(static_cast<char>(PREF_VIEW_FULL));
    }
}

// Two seats at PREF_VIEW_2: 152x104. Full size (a window under 2 screen
// pixels per canvas pixel, 480x300), the cells' top (bm-44) is exactly the
// feed floor (tm+60) but the box look's top bevel (bm-46 = tm+58) would
// land on the feed's last two rows. The fit rule tests the box's top, so
// the strip yields to the text rows, whose box (bm-42 = tm+62) clears it.
// At half size (the 640x400 window) the same pane takes the half strip:
// its box's top bevel is bm-34 = tm+70.
//
// RED (planted): place_belt_strip testing strip.top (the cells) instead of
// the box's top against the feed (the full-size strip fits, the box's bevel
// paints tm+58..tm+59, the yield trace and the rows vanish).
TEST_F(GladHud, belt_strip_box_bevel_never_lands_on_the_feed)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 13);
    for (int i = 0; i < 2; ++i)
    {
        viewscreen& v = *scene.s->viewob[i];
        v.prefs[PREF_VIEW] = PREF_VIEW_2;
        v.resize(static_cast<char>(PREF_VIEW_2));
        ASSERT_EQ(104, v.endy - v.yloc);
        ASSERT_EQ(v.yloc + 30 + MAX_MESSAGES * 6, v.endy - 44)
            << "the cells' top is the feed floor";
        ASSERT_EQ(PREF_OVERLAY_ON, v.prefs[PREF_OVERLAY]) << "the box look";
    }
    {
        HudWindowSize small(480, 300);
        const auto frame = scene.draw();
        EXPECT_TRUE(trace_contains("hud", "belt_strip_yields"))
            << "the box's top bevel would sit on the feed";
        EXPECT_FALSE(trace_contains("hud", "belt_cell"));
        for (int k = 1; k <= 3; ++k)
            EXPECT_TRUE(trace_contains(
                "hud", std::format("belt_row key={} ", k).c_str()))
                << "key " << k << " takes a text row";
        for (int i = 0; i < 2; ++i)
        {
            viewscreen& v = *scene.s->viewob[i];
            EXPECT_EQ(0, frame_ink(frame, v.xloc, v.yloc + 30, v.endx,
                                   v.yloc + 30 + MAX_MESSAGES * 6))
                << "seat " << i << ": nothing on the feed band";
            EXPECT_NE(0, frame[static_cast<std::size_t>((v.endy - 42) * 320 +
                                                        v.xloc + 20)])
                << "seat " << i << ": the text rows' box top is bm-42";
        }
    }
    const auto frame = scene.draw();
    EXPECT_FALSE(trace_contains("hud", "belt_strip_yields"));
    EXPECT_FALSE(trace_contains("hud", "belt_row"));
    for (int i = 0; i < 2; ++i)
    {
        viewscreen& v = *scene.s->viewob[i];
        EXPECT_EQ(1, belt_strip_for_view(i).half) << "seat " << i;
        EXPECT_EQ(0, frame_ink(frame, v.xloc, v.yloc + 30, v.endx,
                               v.yloc + 30 + MAX_MESSAGES * 6))
            << "seat " << i << ": nothing on the feed band";
        EXPECT_NE(0, frame[static_cast<std::size_t>((v.endy - 34) * 320 +
                                                    v.xloc + 20)])
            << "seat " << i << ": the half strip's box top is bm-34";
        EXPECT_EQ(0, frame[static_cast<std::size_t>((v.endy - 35) * 320 +
                                                    v.xloc + 20)]);
        v.prefs[PREF_VIEW] = PREF_VIEW_FULL;
        v.resize(static_cast<char>(PREF_VIEW_FULL));
    }
}

// PREF_VIEW_PANELS with three seats: 100px columns. At half size (the
// 640x400 window) every column carries the half strip, its last column
// lm+29 left of rm-66 = lm+34, and no text row. Full size (a 480x300
// window) the columns are too narrow for the hotbar (its last column lm+57
// is not left of lm+34), so the text rows stand in. Left of the radar block (rm-64) there are five glyphs, too
// few for a name, so each row is its key label alone; no pixel lands in
// the radar block.
//
// RED: the radar limit dropped (right_limit = rm): names reach the block.
// RED (planted): place_belt_strip's radar test dropped (the full-size strip
// draws in the column; the row traces vanish); the half strip's right edge
// taken as lm+57 (the columns yield at 640x400).
TEST_F(GladHud, belt_half_strip_in_a_100px_column_and_rows_below_2x_clear_of_the_radar)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(3, FAMILY_MAGE, 13);
    screen* const s = scene.s;
    ASSERT_EQ(3, static_cast<int>(s->numviews));
    for (int i = 0; i < 3; ++i)
    {
        viewscreen& v = *s->viewob[i];
        v.prefs[PREF_VIEW] = PREF_VIEW_PANELS;
        v.resize(static_cast<char>(PREF_VIEW_PANELS));
        v.prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF; // no box: only text paints
    }

    (void)scene.draw();
    EXPECT_FALSE(trace_contains("hud", "belt_row"))
        << "a 100px column takes the half strip";
    for (int i = 0; i < 3; ++i)
    {
        const BeltStripAt at = belt_strip_for_view(i);
        EXPECT_EQ(1, at.half) << "seat " << i;
        EXPECT_LE(at.dst_x + 28, s->viewob[i]->endx - 66 - 1)
            << "seat " << i << ": the strip's last column leaves a blank "
               "column before the radar reserve";
    }

    HudWindowSize small(480, 300);
    const auto frame = scene.draw();
    EXPECT_FALSE(trace_contains("hud", "belt_cell"))
        << "full size, a 100px column takes the text rows";
    for (int k = 1; k <= 3; ++k)
        EXPECT_TRUE(trace_contains(
            "hud", belt_row_trace(k, false, std::to_string(k), YELLOW).c_str()))
            << "key " << k << " shows its label alone";
    EXPECT_FALSE(trace_contains("hud", "text=1 TELEPORT"));
    for (int i = 0; i < 3; ++i)
    {
        const viewscreen& v = *s->viewob[i];
        ASSERT_LE(v.endx - v.xloc, 110) << "a narrow column";
        EXPECT_EQ(0, frame_ink(frame, v.endx - 63, v.endy - 47, v.endx + 1,
                               v.endy - 1))
            << "seat " << i << ": nothing in the radar block";
    }
    for (int i = 0; i < 3; ++i)
    {
        s->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
        s->viewob[i]->resize(static_cast<char>(PREF_VIEW_FULL));
    }
}

namespace {

// The belt box one view drew, from its `belt_box` trace (inclusive corners).
struct BeltBoxRect
{
    bool drew = false;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

BeltBoxRect belt_box_for_view(int view)
{
    BeltBoxRect box;
    const std::string prefix = std::format("belt_box view={} ", view);
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category != "hud")
            continue;
        const std::string& line = entry.message;
        const std::size_t at = line.find(prefix);
        if (at == std::string::npos)
            continue;
        box.drew = std::sscanf(line.c_str() + at + prefix.size(),
                               "x1=%d y1=%d x2=%d y2=%d", &box.x1, &box.y1,
                               &box.x2, &box.y2) == 4;
    }
    return box;
}

// The hotbar cells one view drew, from its `belt_cell` traces: each cell's
// top-left corner and size on the canvas. A half strip's traces are in its
// plane's pixels: canvas = the plane's top-left + plane / 2.
struct CellRect
{
    int x = 0;
    int y = 0;
    int size = kCellSize;
};

std::vector<CellRect> belt_cells_for_view(int view)
{
    const BeltStripAt strip = belt_strip_for_view(view);
    std::vector<CellRect> cells;
    const std::string tag = std::format(" view={} ", view);
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    for (const TraceEntry& entry : g_trace_buffer)
    {
        if (entry.category != "hud")
            continue;
        const std::string& line = entry.message;
        const std::size_t xat = line.find(" x=");
        if (line.rfind("belt_cell ", 0) != 0 || xat == std::string::npos ||
            line.find(tag) == std::string::npos)
            continue;
        int x = 0, y = 0;
        if (std::sscanf(line.c_str() + xat, " x=%d y=%d", &x, &y) != 2)
            continue;
        if (strip.half == 1)
            cells.push_back({strip.dst_x + x / 2, strip.dst_y + y / 2,
                             kCellSize / 2});
        else
            cells.push_back({x, y, kCellSize});
    }
    return cells;
}

// The bottom-left box's paint (screen::draw_button with a one-pixel border:
// the four bevel colours and the face), the only colours its pixels take.
bool is_box_paint(unsigned char index)
{
    return index >= 11 && index <= 15;
}

// A real radar per seat over a small cobbled level (the radar test's
// recipe, a_possessing_ghost_does_not_blip_on_the_radar): each anchors to its
// own pane through radar_block_for_pane, as the game's does.
struct SeatRadars
{
    FixedRandom rng{1};
    GameContext context;
    LevelRuntimeData level{1};
    std::vector<std::unique_ptr<radar>> radars;
    std::vector<short> saved_start;
    screen* s;

    explicit SeatRadars(screen* scr) : s(scr)
    {
        context.rng = &rng;
        push_test_context(&context);
        level.create_new_grid();
        // Wider than the radar (the default grid is 40 wide): the block is
        // the full RADAR_X x RADAR_Y, its left edge at rm-64.
        level.world().resize_grid(RADAR_X + 20, RADAR_Y + 16);
        for (int y = 0; y < level.world().grid.h; ++y)
            for (int x = 0; x < level.world().grid.w; ++x)
                level.world().grid.data[static_cast<std::size_t>(
                    y * level.world().grid.w + x)] = PIX_COBBLE_1;
        for (int i = 0; i < s->numviews; ++i)
        {
            viewscreen* const v = s->viewob[i].get();
            saved_start.push_back(v->radarstart);
            v->radarstart = 1;
            radars.push_back(std::make_unique<radar>(v, s,
                                                     static_cast<short>(i)));
            radars.back()->start(&level);
        }
    }
    ~SeatRadars()
    {
        for (std::size_t i = 0; i < saved_start.size(); ++i)
            s->viewob[i]->radarstart = saved_start[i];
        pop_test_context();
    }
    // The radar drops a view's control that its level does not track (the
    // heroes live in the session's world), so each view keeps its own.
    void draw()
    {
        for (std::size_t i = 0; i < radars.size(); ++i)
        {
            viewscreen* const v = s->viewob[i].get();
            walker* const control = v->control;
            EXPECT_EQ(1, (int)radars[i]->draw(&level));
            v->control = control;
            const RadarBlock block =
                radar_block_for_pane(v->endx, v->endy, RADAR_X, RADAR_Y);
            EXPECT_EQ(block.x, radars[i]->xloc) << "a full-size radar block";
        }
    }
};

} // namespace

// W2-E's overlap: in a two-seat pane (159px) the belt box's right bevel sat
// at lm+98, three columns inside the radar block (rm-64 = lm+95), for the
// box's 40 rows. Every seat count, every PREF_VIEW size, score on and off,
// radar on and off: the box (its `belt_box` trace, checked against its own
// right bevel's pixels) and the radar's block (radar_block_for_pane at
// RADAR_X x RADAR_Y, plus the blip edge column the radar's own clip admits)
// share no pixel. With the radar off no box paint lands in the block; with
// it on a real radar draws first and the HUD on top never turns one of its
// pixels into box paint. The box does not move with the radar pref (the
// block is reserved either way).
//
// Not pinned here: the classic SC/XP text, which runs into the block in the
// 100- and 108-px panes with the setting on or off (it predates the belt;
// the setting-off HUD is byte-identical by rule).
//
// The box also keeps one blank column (rm-65) between its bevel and the
// block.
//
// RED: box_right back to the old lm+98 / lm+150 edge (no rm-66 clamp): the
// two- and four-seat panes and the 148/152/159-px insets overlap the block.
//
// The hotbar's cells (their `belt_cell` traces) keep the same blank column
// before the block in every pane they draw in.
// RED (planted): place_belt_strip's radar test dropped (the strip draws in
// the 100px columns, its third cell inside the block).
TEST_F(GladHud, belt_box_never_overlaps_the_radar_in_any_pane)
{
    ScopedAbilitySelect on(true);
    int strips_checked = 0;
    int half_cells = 0;
    int boxes_checked = 0;
    int scored_boxes = 0;
    int radar_pixels_checked = 0;
    for (int seats = 1; seats <= 4; ++seats)
    {
        for (signed char mode = PREF_VIEW_FULL; mode <= PREF_VIEW_3; ++mode)
        {
            for (const bool score : {true, false})
            {
                std::array<BeltBoxRect, 4> box_radar_off{};
                for (const bool radar_on : {false, true})
                {
                    BeltHudScene scene(seats, FAMILY_ARCHMAGE, 12);
                    screen* const s = scene.s;
                    ASSERT_EQ(seats, static_cast<int>(s->numviews));
                    for (int i = 0; i < seats; ++i)
                    {
                        viewscreen& v = *s->viewob[i];
                        v.prefs[PREF_VIEW] = mode;
                        v.resize(static_cast<char>(mode));
                        v.prefs[PREF_SCORE] =
                            score ? PREF_SCORE_ON : PREF_SCORE_OFF;
                        v.prefs[PREF_RADAR] =
                            radar_on ? PREF_RADAR_ON : PREF_RADAR_OFF;
                    }

                    s->clearbuffer();
                    if (radar_on)
                    {
                        SeatRadars radars(s);
                        radars.draw();
                    }
                    const auto radar_only = capture_rendered_frame(*s);
                    // Lit pixels by RGB: a faded (3-4 seat) radar blends to
                    // colours the palette index read maps to 0.
                    std::vector<unsigned char> radar_rgb(64000, 0);
                    for (int y = 0; y < 200; ++y)
                        for (int x = 0; x < 320; ++x)
                        {
                            Uint8 r = 0, g = 0, b = 0;
                            s->get_pixel(x, y, &r, &g, &b);
                            radar_rgb[static_cast<std::size_t>(y * 320 + x)] =
                                (r | g | b) != 0 ? 1 : 0;
                        }
                    trace_clear();
                    E_Screen->discard_hud_sprites_for_testing();
                    EXPECT_EQ(1, (int)new_score_panel(s, 1));
                    const auto frame = capture_rendered_frame(*s);

                    for (int i = 0; i < seats; ++i)
                    {
                        viewscreen& v = *s->viewob[i];
                        const std::string where = std::format(
                            "seats={} view={} mode={} score={} radar={} "
                            "pane=[{},{})x[{},{})",
                            seats, i, static_cast<int>(mode), score ? 1 : 0,
                            radar_on ? 1 : 0, v.xloc, v.endx, v.yloc, v.endy);
                        const RadarBlock block = radar_block_for_pane(
                            v.endx, v.endy, RADAR_X, RADAR_Y);
                        // Inclusive corners; the blip clip admits xloc+xview.
                        const int rx1 = block.x;
                        const int ry1 = block.y;
                        const int rx2 = block.x + block.w;
                        const int ry2 = block.y + block.h;
                        for (const CellRect& c : belt_cells_for_view(i))
                        {
                            ++strips_checked;
                            half_cells += c.size < kCellSize;
                            EXPECT_LE(c.x + c.size - 1, rx1 - 2)
                                << where << ": the cell at x=" << c.x
                                << " leaves a blank column before the radar";
                            EXPECT_GE(c.x, v.xloc) << where;
                            EXPECT_LE(c.y + c.size - 1, v.endy - 1) << where;
                        }
                        const BeltBoxRect box = belt_box_for_view(i);
                        if (box.drew)
                        {
                            ++boxes_checked;
                            scored_boxes += score ? 1 : 0;
                            // The trace is the drawn box: its right bevel
                            // (colour 12, drawn last, so it owns the top
                            // corner no text reaches) is at x2, nothing of
                            // it past x2.
                            EXPECT_EQ(12, frame[static_cast<std::size_t>(
                                              box.y1 * 320 + box.x2)])
                                << where << ": the right bevel is at x2";
                            if (!radar_on)
                            {
                                EXPECT_FALSE(is_box_paint(
                                    frame[static_cast<std::size_t>(
                                        box.y1 * 320 + box.x2 + 1)]))
                                    << where << ": the box ends at x2";
                            }
                            const bool disjoint = box.x2 < rx1 ||
                                                  rx2 < box.x1 ||
                                                  box.y2 < ry1 || ry2 < box.y1;
                            EXPECT_TRUE(disjoint)
                                << where << ": box [" << box.x1 << ","
                                << box.x2 << "]x[" << box.y1 << ","
                                << box.y2 << "] meets the radar [" << rx1
                                << "," << rx2 << "]x[" << ry1 << "," << ry2
                                << "]";
                            if (box.y2 >= ry1 && box.y1 <= ry2)
                            {
                                EXPECT_LE(box.x2, rx1 - 2)
                                    << where << ": a blank column before "
                                    << "the radar";
                            }
                        }
                        else
                        {
                            EXPECT_FALSE(score)
                                << where << ": the score always has a box";
                        }
                        int box_paint_in_block = 0;
                        int radar_ink = 0;
                        for (int y = ry1; y <= ry2; ++y)
                            for (int x = rx1; x <= rx2; ++x)
                            {
                                const std::size_t at =
                                    static_cast<std::size_t>(y * 320 + x);
                                radar_ink += radar_rgb[at];
                                if (frame[at] != radar_only[at] &&
                                    is_box_paint(frame[at]))
                                    ++box_paint_in_block;
                            }
                        EXPECT_EQ(0, box_paint_in_block)
                            << where << ": box paint in the radar block";
                        if (radar_on)
                        {
                            radar_pixels_checked += radar_ink;
                            EXPECT_GT(radar_ink, 0)
                                << where << ": the radar drew";
                            const BeltBoxRect& off =
                                box_radar_off[static_cast<std::size_t>(i)];
                            EXPECT_TRUE(off.drew == box.drew &&
                                        off.x1 == box.x1 && off.x2 == box.x2 &&
                                        off.y1 == box.y1 && off.y2 == box.y2)
                                << where << ": the radar pref moved the box";
                        }
                        else
                        {
                            EXPECT_EQ(0, radar_ink);
                            box_radar_off[static_cast<std::size_t>(i)] = box;
                        }
                    }
                    for (int i = 0; i < seats; ++i)
                    {
                        s->viewob[i]->prefs[PREF_RADAR] = PREF_RADAR_ON;
                        s->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
                        s->viewob[i]->resize(
                            static_cast<char>(PREF_VIEW_FULL));
                    }
                }
            }
        }
    }
    // 1+2+3+4 panes x 5 sizes x radar on/off with the score on, each with a
    // box, plus the score-off panes whose rows drew: a vacuous sweep (no
    // trace, no radar) is a broken test.
    EXPECT_EQ(100, scored_boxes);
    EXPECT_GT(strips_checked, 0) << "the sweep saw the hotbar";
    EXPECT_GT(half_cells, 0) << "and the split-screen half strip";
    EXPECT_GT(boxes_checked, scored_boxes);
    EXPECT_GT(radar_pixels_checked, 0);
}

// The live canvas as RGB (capture_render_rgb), for stills whose see-through
// slots blend to colours no palette index names. Written only under
// OG_FX_CAPTURE_DIR, as dump_frame_ppm.
static void dump_render_rgb_ppm(const char* scene)
{
    const char* base = getenv("OG_FX_CAPTURE_DIR");
    if (base == nullptr)
        return;
    const RenderRgb rgb = capture_render_rgb();
    const std::string dir = std::string(base) + "/" + scene;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    FILE* fp = fopen((dir + "/000.ppm").c_str(), "wb");
    if (fp == nullptr)
        return;
    fprintf(fp, "P6\n%d %d\n255\n", rgb.w, rgb.h);
    fwrite(rgb.rgb.data(), 1, rgb.rgb.size(), fp);
    fclose(fp);
}

// ---------------------------------------------------------------------------
// The web touch overlay (issue #384): while it is up its 1 / 2 / 3 buttons
// carry seat 0's slots, so seat 0's pane draws no hotbar (no strip, no belt
// rows, no SPC line; the setting-off box, so the frozen-time cell sits at
// bm-34), and new_score_panel hands seat 0's resolved slots to the touch
// observer once per HUD frame (og::ui::publish_belt_touch), empty slots
// when the hero is dead. Other seats (a tablet with pads) keep theirs.

namespace {

// Pins InputHardwareState::touch_overlay_active, restoring it after.
struct TouchOverlayOn
{
    bool saved;
    explicit TouchOverlayOn(bool on = true)
        : saved(og::input::touch_overlay_active())
    {
        og::input::set_touch_overlay_active(on);
    }
    ~TouchOverlayOn() { og::input::set_touch_overlay_active(saved); }
    TouchOverlayOn(const TouchOverlayOn&) = delete;
    TouchOverlayOn& operator=(const TouchOverlayOn&) = delete;
};

// Records every published touch state, the picture pointers included (they
// are valid for the frame), and unregisters itself.
struct BeltTouchRecorder
{
    struct Seen
    {
        og::ui::BeltTouchState state;
    };
    std::vector<Seen> seen;
    BeltTouchRecorder()
    {
        og::ui::set_belt_touch_observer(
            [this](const og::ui::BeltTouchState& state) {
                seen.push_back({state});
            });
    }
    ~BeltTouchRecorder() { og::ui::set_belt_touch_observer({}); }
    BeltTouchRecorder(const BeltTouchRecorder&) = delete;
    BeltTouchRecorder& operator=(const BeltTouchRecorder&) = delete;
};

} // namespace

// Presence only: seat 1's strip is drawn (a belt_cell trace for view 1), seat
// 0's is not (no belt_cell for view 0, no belt_row, no spc_row), and seat
// 0's frozen-time cell sits 8 above the setting-off box (bm-34). No x/y of
// seat 1's strip is pinned here: its geometry is the half-size hotbar's.
//
// RED (planted): hud_hidden always false (a view=0 belt_cell appears and
// the freeze row moves off bm-34); set_touch_overlay_active a no-op (the
// same).
TEST_F(GladHud, touch_overlay_hides_seat_zero_hotbar_and_keeps_the_others)
{
    EXPECT_FALSE(InputHardwareState{}.touch_overlay_active)
        << "native builds never have the overlay up";
    EXPECT_FALSE(og::input::touch_overlay_active());
    ScopedAbilitySelect on(true);
    BeltHudScene scene(2, FAMILY_MAGE, 7);
    screen* const s = scene.s;
    ASSERT_EQ(2, static_cast<int>(s->numviews));
    const int bm0 = s->viewob[0]->endy;

    // The control: overlay down, both seats draw their strips.
    scene.draw();
    ASSERT_TRUE(trace_contains("hud", " view=0 pressed="))
        << "seat 0 draws its hotbar with the overlay down";
    ASSERT_TRUE(trace_contains("hud", " view=1 pressed="));

    TouchOverlayOn overlay;
    EXPECT_TRUE(og::input::touch_overlay_active());
    s->world().enemy_freeze = 30;
    scene.draw();
    s->world().enemy_freeze = 0;
    EXPECT_FALSE(trace_contains("hud", " view=0 pressed="))
        << "seat 0's slots are on the touch buttons, not in its pane";
    EXPECT_TRUE(trace_contains("hud", " view=1 pressed="))
        << "seat 1 (a pad on a tablet) keeps its hotbar";
    EXPECT_FALSE(trace_contains("hud", "belt_row"));
    EXPECT_FALSE(trace_contains("hud", "spc_row"))
        << "no classic SPC line either";
    EXPECT_TRUE(trace_contains(
        "hud", ("freeze_countdown left=30 secs=3 row=" +
                std::to_string(bm0 - 34)).c_str()))
        << "seat 0's box is the setting-off box (bm-26)";
}

// The observer gets seat 0's slots as the hotbar resolves them: the drawn
// paths, the ready and the grey locked pictures, the SHIFTER row, the
// hidden flag (false with the overlay down, so the page hears the hotbar
// come back); belt_hud = false with the setting off; three empty slots (the
// bare keys) while the hero is dead; nothing at all with no observer (every
// native build).
//
// RED (planted): the publish call dropped (nothing recorded); the publish
// call moved inside the live-hero block (no state while dead, so the
// buttons would keep the last pictures).
TEST_F(GladHud, touch_publisher_hands_over_the_resolved_cells)
{
    ScopedAbilitySelect on(true);
    BeltHudScene scene(1, FAMILY_MAGE, 1);
    screen* const s = scene.s;
    EXPECT_FALSE(og::ui::belt_touch_observed());
    {
        TouchOverlayOn overlay;
        scene.draw();
        EXPECT_FALSE(trace_contains("hud", "belt_touch"))
            << "no observer: nothing is resolved for the page";
    }
    BeltTouchRecorder recorder;
    EXPECT_TRUE(og::ui::belt_touch_observed());

    scene.draw();
    ASSERT_EQ(1u, recorder.seen.size()) << "once per HUD frame";
    EXPECT_TRUE(recorder.seen.back().state.belt_hud);
    EXPECT_FALSE(recorder.seen.back().state.hud_hidden)
        << "the overlay is down: the pane draws its hotbar";
    EXPECT_STREQ("castable", recorder.seen.back().state.cells[0].state);

    TouchOverlayOn overlay;
    scene.draw();
    ASSERT_EQ(2u, recorder.seen.size()) << "once per HUD frame";
    {
        const og::ui::BeltTouchState& st = recorder.seen.back().state;
        EXPECT_TRUE(st.belt_hud);
        EXPECT_TRUE(st.hud_hidden) << "the engine's own hide decision";
        EXPECT_FALSE(st.shift);
        og::ui::AbilityIcons& icons = s->ability_icons();
        const og::ui::AbilityIcon* teleport =
            icons.icon_at("icons/teleport.png");
        const og::ui::AbilityIcon* warp = icons.icon_at("icons/warp_space.png");
        const og::ui::AbilityIcon* freeze =
            icons.icon_at("icons/freeze_time.png");
        ASSERT_NE(nullptr, teleport);
        ASSERT_NE(nullptr, warp);
        ASSERT_NE(nullptr, freeze);
        const auto& c = st.cells;
        EXPECT_EQ(1, c[0].key);
        EXPECT_STREQ("icons/teleport.png", c[0].drawn);
        EXPECT_STREQ("castable", c[0].state);
        EXPECT_EQ("1", c[0].label);
        EXPECT_FALSE(c[0].locked_copy);
        EXPECT_EQ(&teleport->ready, c[0].picture);
        EXPECT_STREQ("icons/warp_space.png", c[1].drawn);
        EXPECT_STREQ("locked", c[1].state);
        EXPECT_EQ("L4", c[1].label);
        EXPECT_TRUE(c[1].locked_copy);
        EXPECT_EQ(&warp->locked, c[1].picture);
        EXPECT_STREQ("locked", c[2].state);
        EXPECT_EQ("L7", c[2].label);
        EXPECT_EQ(&freeze->locked, c[2].picture);
        EXPECT_FALSE(c[0].pressed);
    }

    {
        KeyHeld spec1(0, KEY_SPECIAL);
        scene.draw();
        EXPECT_TRUE(recorder.seen.back().state.cells[0].pressed)
            << "the held SPEC key is in the state";
    }
    {
        ShifterHeld shifter(0);
        scene.draw();
        const og::ui::BeltTouchState& st = recorder.seen.back().state;
        EXPECT_TRUE(st.shift) << "ALT latched: the SHIFTER row";
        EXPECT_TRUE(st.cells[0].shift);
        EXPECT_STREQ("icons/teleport_marker.png", st.cells[0].drawn);
    }

    {
        ScopedAbilitySelect off(false);
        scene.draw();
        const og::ui::BeltTouchState& st = recorder.seen.back().state;
        EXPECT_FALSE(st.belt_hud) << "the page keeps SPC / SP+";
        EXPECT_FALSE(st.hud_hidden) << "the setting-off HUD is drawn";
        EXPECT_TRUE(trace_contains("hud", "spc_row"));
        for (const og::ui::BeltTouchCell& cell : st.cells)
            EXPECT_EQ(nullptr, cell.picture);
    }

    // Dead: the state still arrives, with three empty slots.
    const std::size_t before = recorder.seen.size();
    scene.heroes[0]->set_dead(1);
    scene.draw();
    scene.heroes[0]->set_dead(0);
    ASSERT_EQ(before + 1, recorder.seen.size())
        << "a dead seat 0 still clears the buttons";
    {
        const og::ui::BeltTouchState& st = recorder.seen.back().state;
        EXPECT_TRUE(st.belt_hud);
        EXPECT_TRUE(st.hud_hidden);
        for (int i = 0; i < 3; ++i)
        {
            const og::ui::BeltTouchCell& cell =
                st.cells[static_cast<std::size_t>(i)];
            EXPECT_EQ(i + 1, cell.key);
            EXPECT_STREQ("empty", cell.state);
            EXPECT_STREQ("none", cell.drawn);
            EXPECT_EQ(nullptr, cell.picture);
            EXPECT_EQ(std::to_string(i + 1), cell.label);
        }
    }
}

// Review stills for the PR (scripts/media/capture_ability_select_hud.sh
// sets OG_FX_CAPTURE_DIR; a normal run writes nothing): 1, 2 and 4 seats
// with the setting off, one seat with it on, a freeze and a seat clock running so the moved
// cells show.
TEST_F(GladHud, zz_capture_belt_hud)
{
    for (const bool ability_select : {true, false})
    {
        ScopedAbilitySelect setting(ability_select);
        for (const int seats : {1, 2, 4})
        {
            BeltHudScene scene(seats, FAMILY_ARCHMAGE, 12);
            for (int i = 0; i < scene.s->numviews; ++i)
            {
                viewscreen& v = *scene.s->viewob[i];
                v.prefs[PREF_LIFE] = PREF_LIFE_BOTH;
                v.prefs[PREF_SCORE] = PREF_SCORE_ON;
                v.prefs[PREF_FOES] = PREF_FOES_ON;
                scene.heroes[static_cast<std::size_t>(i)]->set_current_special(2);
            }
            scene.s->world().enemy_freeze = 90;
            stage_possession(*scene.heroes[0], 300);
            // With the setting on the slots are see-through, blended colours
            // no palette index names: those stills are the canvas's RGB.
            const auto still = [&](const std::string& name) {
                if (ability_select)
                    dump_render_rgb_ppm(name.c_str());
                else
                    dump_frame_ppm(capture_rendered_frame(*scene.s),
                                   name.c_str());
            };
            (void)scene.draw();
            // Split screen's half-size strip is composited at present time
            // and is not on this canvas: zz_capture_belt_hud_physical takes
            // those stills from the window.
            if (ability_select && seats > 1)
                continue;
            still(std::format("belt_hud_{}p_{}", seats,
                              ability_select ? "on" : "off"));
            if (ability_select)
            {
                ShifterHeld shift(0);
                (void)scene.draw();
                still(std::format("belt_hud_{}p_on_shift", seats));
            }
            if (seats == 1)
            {
                // The shipped look: the OVERLAY view pref is off by default,
                // so the rows draw straight on the world with no box.
                scene.s->viewob[0]->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
                const char* const state = ability_select ? "on" : "off";
                (void)scene.draw();
                still(std::format("belt_hud_1p_{}_plain", state));
                if (ability_select)
                {
                    ShifterHeld shift(0);
                    (void)scene.draw();
                    still("belt_hud_1p_on_shift_plain");
                }
            }
        }
    }
}

// Review stills of what the window shows (OG_FX_CAPTURE_DIR; a normal run
// writes nothing): the split-screen hotbar is a HUD sprite plane that only
// the present composites, so these are physical readbacks at the window's
// own size, not 320x200 canvas frames. Each pane stands on a real floor
// (the game's grass tiles, a cobble path), with the radar on, the shipped
// look (no OVERLAY box) unless named "-box"; 1, 2, 3 (FULL and the 100px
// PANELS columns) and 4 seats at 1280x800, the split layouts at 1920x1080
// (the classic canvas pillarboxed) and 640x400 (one screen pixel per plane
// pixel; two and four seats, SHIFTER held and the box look too), and two
// seats at 480x300, where the strip stays full size.
TEST_F(GladHud, zz_capture_belt_hud_physical)
{
    const char* const base = getenv("OG_FX_CAPTURE_DIR");
    const std::string dir = base == nullptr ? "" : std::string(base) + "/belt_hud_physical";
    ScopedAbilitySelect on(true);
    std::array<PixieData, 5> tiles = {
        read_pixie_file("16grass1.png"), read_pixie_file("16grass2.png"),
        read_pixie_file("16grass3.png"), read_pixie_file("16grass4.png"),
        read_pixie_file("16cob1.png")};
    for (const PixieData& tile : tiles)
        ASSERT_TRUE(tile.valid() && tile.w == 16 && tile.h == 16);

    struct Shot
    {
        int seats;
        signed char view;
        bool box;
        bool shift;
        int w;
        int h;
    };
    const Shot shots[] = {
        {1, PREF_VIEW_FULL, false, false, 1280, 800},
        {2, PREF_VIEW_FULL, false, false, 1280, 800},
        {2, PREF_VIEW_FULL, true, false, 1280, 800},
        {3, PREF_VIEW_FULL, false, false, 1280, 800},
        {3, PREF_VIEW_FULL, false, true, 1280, 800},
        {3, PREF_VIEW_PANELS, false, false, 1280, 800},
        {4, PREF_VIEW_FULL, false, false, 1280, 800},
        {4, PREF_VIEW_FULL, false, true, 1280, 800},
        {2, PREF_VIEW_FULL, false, false, 1920, 1080},
        {3, PREF_VIEW_FULL, false, false, 1920, 1080},
        {4, PREF_VIEW_FULL, false, false, 1920, 1080},
        {2, PREF_VIEW_FULL, false, false, 640, 400},
        {2, PREF_VIEW_FULL, false, true, 640, 400},
        {2, PREF_VIEW_FULL, true, false, 640, 400},
        {4, PREF_VIEW_FULL, false, false, 640, 400},
        {4, PREF_VIEW_FULL, false, true, 640, 400},
        {4, PREF_VIEW_FULL, true, false, 640, 400},
        {4, PREF_VIEW_FULL, true, true, 640, 400},
        {2, PREF_VIEW_FULL, false, false, 480, 300},
    };
    for (const Shot& shot : shots)
    {
        HudWindowSize window(shot.w, shot.h);
        BeltHudScene scene(shot.seats, FAMILY_ARCHMAGE, 12);
        screen* const s = scene.s;
        for (int i = 0; i < s->numviews; ++i)
        {
            viewscreen& v = *s->viewob[i];
            v.prefs[PREF_VIEW] = shot.view;
            v.resize(static_cast<char>(shot.view));
            v.prefs[PREF_LIFE] = PREF_LIFE_BOTH;
            v.prefs[PREF_SCORE] = PREF_SCORE_ON;
            v.prefs[PREF_FOES] = PREF_FOES_ON;
            v.prefs[PREF_RADAR] = PREF_RADAR_ON;
            v.prefs[PREF_OVERLAY] = shot.box ? PREF_OVERLAY_ON : PREF_OVERLAY_OFF;
        }
        // Seat 1 cannot pay and seat 2's key 2 is held: a red and a white
        // frame in the split layouts.
        if (s->numviews > 1)
            scene.heroes[1]->stats()->set_magicpoints(0.0f);
        KeyHeld spec2(2, KEY_SPEC2);
        ShifterHeld shift(0, shot.shift);
        E_Screen->discard_hud_sprites_for_testing();
        s->clearbuffer();
        for (int y = 0; y < 200; y += 16)
            for (int x = 0; x < 320; x += 16)
            {
                const bool path = (y / 16 == 9) || (x / 16 == 4);
                const PixieData& tile =
                    tiles[path ? 4u : static_cast<std::size_t>((x * 7 + y * 3) / 16 % 4)];
                s->putdata(x, y, 16, 16,
                           std::span<const unsigned char>(tile.data.get(), 256));
            }
        {
            SeatRadars radars(s);
            radars.draw();
        }
        trace_clear();
        EXPECT_EQ(1, (int)new_score_panel(s, 1));
        const std::string name = std::format(
            "hud-{}p{}-on{}{}-{}x{}", shot.seats,
            shot.view == PREF_VIEW_PANELS ? "-panels" : "",
            shot.shift ? "-shift" : "", shot.box ? "-box" : "", shot.w, shot.h);
        PhysicalFrame frame = scene.present(name.c_str());
        EXPECT_EQ(shot.w, frame.w) << name;
        EXPECT_EQ(shot.h, frame.h) << name;
        for (int seat = 0; seat < shot.seats; ++seat)
            EXPECT_EQ(3u, belt_cells_for_view(seat).size())
                << name << ": every seat presents its three ability cells";
        if (base != nullptr)
        {
            write_physical_frame(frame, dir.c_str());
            EXPECT_TRUE(frame.written) << name;
        }
        for (int i = 0; i < s->numviews; ++i)
        {
            s->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
            s->viewob[i]->resize(static_cast<char>(PREF_VIEW_FULL));
        }
    }
}

// Review stills of the hotbar's states (OG_FX_CAPTURE_DIR, as
// zz_capture_belt_hud_physical: read from the 640x400 window; a normal run
// writes nothing), two and four seats, in the box look and the shipped
// no-box look:
//   seat 0  a level-4 Mage with 40 MP holding SPEC 1: TELEPORT pressed
//           (white), WARP SPACE short (red frame, red key), FREEZE TIME
//           locked (grey, L7)
//   seat 1  a level-13 Soldier holding SHIFTER: DISARM on S1, S2 and S3
//           empty
//   seat 2  a level-1 Cleric: HEAL ready, RAISE UNDEAD L4, RAISE GHOST L7
//   seat 3  a level-12 Archmage with no MP holding SPEC 2: every slot
//           short, HEARTBURST pressed (white over the red key)
TEST_F(GladHud, zz_capture_belt_hud_states)
{
    ScopedAbilitySelect on(true);
    for (const int seats : {2, 4})
    {
        BeltHudScene scene(seats, FAMILY_MAGE, 4);
        screen* const s = scene.s;
        const unsigned char families[4] = {FAMILY_MAGE, FAMILY_SOLDIER,
                                           FAMILY_CLERIC, FAMILY_ARCHMAGE};
        const short levels[4] = {4, 13, 1, 12};
        for (int i = 0; i < s->numviews; ++i)
        {
            walker& hero = *scene.heroes[static_cast<std::size_t>(i)];
            if (i > 0)
            {
                // A fresh hero of the seat's class, in place of the Mage.
                auto other = make_belt_hero(families[i], levels[i],
                                            static_cast<signed char>(i));
                ASSERT_NE(nullptr, other);
                hero.set_dead(1);
                s->viewob[i]->control = other.get();
                scene.heroes[static_cast<std::size_t>(i)] = other.get();
                s->world().oblist.push_back(std::move(other));
            }
            viewscreen& v = *s->viewob[i];
            v.prefs[PREF_LIFE] = PREF_LIFE_BOTH;
            v.prefs[PREF_SCORE] = PREF_SCORE_ON;
            v.prefs[PREF_FOES] = PREF_FOES_ON;
        }
        scene.heroes[0]->stats()->set_magicpoints(40.0f);
        if (seats == 4)
            scene.heroes[3]->stats()->set_magicpoints(0.0f);
        KeyHeld spec1(0, KEY_SPECIAL);
        ShifterHeld shift1(1);
        KeyHeld spec2(3, KEY_SPEC2);
        for (const bool boxed : {true, false})
        {
            for (int i = 0; i < s->numviews; ++i)
                s->viewob[i]->prefs[PREF_OVERLAY] =
                    boxed ? PREF_OVERLAY_ON : PREF_OVERLAY_OFF;
            (void)scene.draw();
            EXPECT_TRUE(trace_contains("hud", "state=short"));
            EXPECT_TRUE(trace_contains("hud", "state=locked"));
            EXPECT_TRUE(trace_contains("hud", "state=empty"));
            EXPECT_TRUE(trace_contains("hud", "pressed=1"));
            // The half-size strip is on the window, not the canvas.
            if (const char* base = getenv("OG_FX_CAPTURE_DIR"))
            {
                PhysicalFrame shot = scene.present(
                    std::format("hud-{}p-on-states{}-640x400", seats,
                                boxed ? "" : "-plain")
                        .c_str());
                write_physical_frame(
                    shot, (std::string(base) + "/belt_hud_physical").c_str());
            }
        }
    }
}
