// Camera viewscreens (docs/camera-views-design.md §9, WP3): the interface
// view model + lifecycle + docked layout. The camera is a parallel member on
// screen — never an element of viewob[], never counted by numviews — so the
// pins here are the by-construction properties the design rules on: the
// constraint-7 HUD-density keys, the display-only materialization belt, the
// one compute_view_layout pipeline for docked geometry, the flip with no
// intermediate 5-pane layout, teardown re-materialization, the free-camera
// target-loss fallback, and the byte-identical OFF state.
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mode/mode_state.h>
#include <openglad/gameplay/walker.h>
#include <openglad/interface/guy_create.h>
#include <openglad/interface/render/radar.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/render/view_layout.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/session_state.h>
#include <openglad/core/test_trace.h>
#include <openglad/interface/base.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/render/video.h>
#include <openglad/platform/sai2x.h>
#include <openglad/platform/video_sdl.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/gparser.h>
#include <gtest/gtest.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// From glad.cpp (the shared HUD entry point the game loop uses).
short score_panel(screen* scr, short do_it);

namespace
{

// The seat-control shape test_glad_hud uses: a real guy-backed soldier so
// score_panel's user()-gated HUD block runs for the seat.
std::unique_ptr<walker> make_seat_hero(unsigned char team, signed char user)
{
    guy g(FAMILY_SOLDIER);
    g.teamnum = team;
    g.upgrade_to_level(3, true);
    auto w = guy_create_walker_owned(g, og::runtime::current_session->myscreen_);
    if (!w)
        return nullptr;
    w->set_team_num(team);
    w->set_dead(0);
    w->set_user(user);
    w->setxy(100, 100);
    return w;
}

struct SeatRect
{
    Sint32 xloc = 0;
    Sint32 yloc = 0;
    Sint32 xview = 0;
    Sint32 yview = 0;

    bool operator==(const SeatRect&) const = default;
};

SeatRect capture_rect(const viewscreen& v)
{
    return SeatRect{v.xloc, v.yloc, v.xview, v.yview};
}

// Adds a 20 x 30 level to `world`'s mission.
GameWorld* add_small_level(GameWorld& world, short id)
{
    auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(id));
    level->clear();
    constexpr int kW = 20;
    constexpr int kH = 30;
    auto* cells = new unsigned char[static_cast<std::size_t>(kW * kH)];
    std::fill(cells, cells + kW * kH, static_cast<unsigned char>(0));
    level->grid = PixieData(1, kW, kH, cells);
    level->pixmaxx = kW * GRID_SIZE;
    level->pixmaxy = kH * GRID_SIZE;
    level->mysmoother.set_target(level->grid);
    level->id = id;
    return og::mission::make_root(world).add_level(std::move(level));
}

class CameraView : public testing::Test
{
protected:
    screen* game_ = nullptr;
    short saved_numviews_ = 0;
    char saved_world_type_ = 0;
    bool saved_mode_active_ = false;
    og::sim::ModeCameraView saved_slot_{};

    void SetUp() override
    {
        game_ = og::runtime::current_session->myscreen_;
        ASSERT_NE(nullptr, game_);
        saved_numviews_ = game_->numviews;
        saved_world_type_ = game_->world().type;
        saved_mode_active_ = game_->world().mode.active;
        saved_slot_ = game_->world().mode.cameras[0];
        // A known grid for every case in this file: the one-seat camera
        // geometry mirrors the radar block, whose extents clamp to the live
        // grid — without this the rect would depend on what the previous
        // test in the binary left behind (--gtest_shuffle).
        game_->world().create_new_grid();
        // The geometry pins below were authored against the classic canvas.
        game_->set_world_canvas_pinned_classic(true);
        game_->relayout_views();
		ASSERT_NE(nullptr, E_Screen);
		E_Screen->discard_native_world_views_for_testing();
    }

    void TearDown() override
    {
        // Clear the declaration and run the destroy branch so no camera pane
        // (or docked pane count) leaks into the next test.
        game_->world().mode.cameras[0] = og::sim::ModeCameraView{};
        game_->sync_camera_views();
        EXPECT_EQ(nullptr, game_->camera_view_.get());
        EXPECT_FALSE(game_->camera_docked_);
        game_->world().type = saved_world_type_;
        game_->world().mode.active = saved_mode_active_;
        game_->world().mode.cameras[0] = saved_slot_;
        game_->world().delete_objects();
        game_->ready_for_battle(saved_numviews_);
        game_->set_world_canvas_pinned_classic(false);
        game_->relayout_views();
		if (E_Screen != nullptr)
			E_Screen->discard_native_world_views_for_testing();
    }

    // Seats at a known geometry baseline: FULL view mode, no per-view zoom.
    void arm_seats()
    {
        for (short i = 0; i < game_->numviews; ++i)
        {
            ASSERT_NE(nullptr, game_->viewob[i].get());
            game_->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
            game_->viewob[i]->view_zoom_step_ = 0;
        }
        game_->relayout_views();
    }

    // A camera target living in the display world; returns its entity id.
    std::int32_t spawn_target(Sint32 x = 120, Sint32 y = 100)
    {
        loader* const l = game_->myloader;
        if (l == nullptr)
            return 0;
        auto w = l->create_walker_owned(Order::Living, FAMILY_ELF);
        if (!w)
            return 0;
        w->set_team_num(2);
        w->set_dead(0);
        w->set_user(-1);
        w->setxy(x, y);
        walker* const raw = w.get();
        game_->world().oblist.push_back(std::move(w));
        return static_cast<std::int32_t>(raw->entity_id());
    }

    void declare_camera(std::int32_t entity_id,
                        std::uint8_t style = og::sim::kCameraStyleAuto)
    {
        game_->world().type =
            static_cast<char>(game_->world().type | GameWorld::TYPE_SCRIPTED);
        game_->world().mode.active = true;
        game_->world().mode.cameras[0].entity_id = entity_id;
        game_->world().mode.cameras[0].style = style;
    }

    // The docked camera quadrant (and each docked seat) comes from the one
    // compute_view_layout pipeline at pane count 4.
    SeatRect four_pane_rect(int pane) const
    {
        const int ui_w = game_->gameplay_ui_canvas_w();
        const int ui_h = game_->gameplay_ui_canvas_h();
        const og::view_layout::ViewLayout baseline =
            og::view_layout::compute_view_layout(
                4, pane, og::view_layout::kModeFull, ui_w, ui_h);
        const og::view_layout::ViewLayout r =
            og::view_layout::project_view_layout(
                baseline, ui_w, ui_h,
                game_->world_canvas_w(), game_->world_canvas_h());
        return SeatRect{r.x, r.y, r.w, r.h};
    }

    // A seat's UI pane — the rectangle its radar anchors to (the projection
    // ScopedGameplayUiViewLayout applies before the radar draws), through
    // the same compute_view_layout pipeline at the live pane count.
    og::view_layout::ViewLayout seat_ui_pane(int seat) const
    {
        const int ui_w = game_->gameplay_ui_canvas_w();
        const int ui_h = game_->gameplay_ui_canvas_h();
        const int mode = (game_->viewob[seat] != nullptr)
            ? static_cast<int>(game_->viewob[seat]->prefs[PREF_VIEW])
            : og::view_layout::kModeFull;
        return og::view_layout::compute_view_layout(
            game_->layout_pane_count(), seat, mode, ui_w, ui_h);
    }

    // A seat's radar block, through the SHARED placement rule the radar
    // itself uses (radar_block_for_pane over the seat's UI pane and the live
    // grid's clamp) — so nothing here can drift from where the minimap
    // actually lands, and no rect literal is typed by hand.
    RadarBlock seat_radar_block(int seat = 0) const
    {
        const og::view_layout::ViewLayout pane = seat_ui_pane(seat);
        EXPECT_TRUE(pane.applies);
        const auto [block_w, block_h] = radar_block_extents(
            game_->world().grid.w, game_->world().grid.h);
        return radar_block_for_pane(pane.x + pane.w,
                                    pane.y + pane.h, block_w, block_h);
    }

    // The live-art camera rect for a seat: the radar's compact footprint,
    // mirrored above it by the radar's own pane margin.
    SeatRect second_minimap_rect(int seat = 0) const
    {
        const RadarBlock block = seat_radar_block(seat);
        return SeatRect{block.x, block.y - block.margin - block.h,
                        block.w, block.h};
    }

    static SeatRect to_seat_rect(const CameraPaneRect& r)
    {
        return SeatRect{r.x, r.y, r.w, r.h};
    }

    // Whether a rect covers the canvas point where a seat's camera holds
    // that seat's own hero — the centre of the seat's UI pane.
    bool covers_seat_centre(const SeatRect& r, int seat) const
    {
        const og::view_layout::ViewLayout pane = seat_ui_pane(seat);
        const int cx = pane.x + pane.w / 2;
        const int cy = pane.y + pane.h / 2;
        return cx >= r.xloc && cx < r.xloc + r.xview && cy >= r.yloc &&
               cy < r.yloc + r.yview;
    }

    // The centered GameplayUI inset the 4-seat layout keeps.
    SeatRect centered_inset_rect() const
    {
        const int ui_w = game_->gameplay_ui_canvas_w();
        const int ui_h = game_->gameplay_ui_canvas_h();
        const int w = ui_w * 3 / 10;
        const int h = ui_h * 3 / 10;
        return SeatRect{(ui_w - w) / 2, (ui_h - h) / 2, w, h};
    }

    // The non-docked camera geometry for the live seat count — the rect the
    // camera viewscreen itself rests on: seat 0's second minimap at 1 and 2
    // seats (the 2-seat second block is camera_pane_rects_[1]), the centered
    // inset at 4.
    SeatRect inset_rect() const
    {
        if (game_->numviews == 1 || game_->numviews == 2)
            return second_minimap_rect(0);
        return centered_inset_rect();
    }
};

// H1 (constraint-7 ON-state pin, written FIRST, before the docked path
// landed): a live docked camera must NOT change the numviews-keyed HUD
// density rules for the existing seats — the compact-panel rule
// (score_panel), the radar alpha rule (radar::draw) and the border rule
// (draw_panel_chrome) all stay keyed on numviews == 3 (humans), never on the
// 4-pane layout count. A future refactor that re-keys any of them onto
// layout_pane_count() turns exactly these traces.
TEST_F(CameraView, docked_camera_keeps_three_seat_hud_rules)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_TRUE(game_->camera_docked_);
    ASSERT_EQ(4, game_->layout_pane_count());
    ASSERT_EQ(3, game_->numviews) << "numviews stays a pure human seat count";

    // Border rule (screen.cpp draw_panel_chrome): at 3 seats a non-FULL view
    // still draws its bevel border — the numviews == 4 suppression must not
    // fire while a docked camera fills the fourth quadrant.
    for (short i = 0; i < 3; ++i)
        game_->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_PANELS;
    trace_clear();
    game_->draw_panel_chrome(3);
    for (int i = 0; i < 3; ++i)
        EXPECT_TRUE(trace_contains(
            "hud", std::format("panel_border view={}", i).c_str()))
            << "seat " << i
            << " lost its 3-view border: the border rule was re-keyed";
    for (short i = 0; i < 3; ++i)
        game_->viewob[i]->prefs[PREF_VIEW] = PREF_VIEW_FULL;

    // Radar alpha rule (radar.cpp): seat 0 keeps its opaque radar (the
    // numviews==3 exemption); seats 1-2 keep today's translucent 127.
    {
        LevelRuntimeData radar_level(1);
        radar_level.create_new_grid();
        const std::array<int, 3> expected_alpha = {255, 127, 127};
        for (short seat = 0; seat < 3; ++seat)
        {
            radar r(game_->viewob[seat].get(), game_, seat);
            r.start(&radar_level);
            trace_clear();
            ASSERT_EQ(1, r.draw(&radar_level));
            EXPECT_TRUE(trace_contains(
                "radar",
                std::format("alpha view={} a={}", seat,
                            expected_alpha[static_cast<std::size_t>(seat)])
                    .c_str()))
                << "seat " << seat << " radar alpha left the 3-view rule";
        }
    }

    // Compact-panel rule (score_panel.cpp): seat 0 keeps the full-density
    // panel (non-compact), seats 1-2 keep today's compact tier.
    std::array<std::unique_ptr<walker>, 3> heroes;
    for (short seat = 0; seat < 3; ++seat)
    {
        heroes[static_cast<std::size_t>(seat)] =
            make_seat_hero(0, static_cast<signed char>(seat));
        ASSERT_NE(nullptr, heroes[static_cast<std::size_t>(seat)]);
        game_->viewob[seat]->control =
            heroes[static_cast<std::size_t>(seat)].get();
    }
    trace_clear();
    score_panel(game_, 1);
    EXPECT_TRUE(trace_contains("hud", "panel_density view=0 compact=0"))
        << "seat 0 lost its full (non-compact) panel";
    EXPECT_TRUE(trace_contains("hud", "panel_density view=1 compact=1"));
    EXPECT_TRUE(trace_contains("hud", "panel_density view=2 compact=1"));
    for (short seat = 0; seat < 3; ++seat)
        game_->viewob[seat]->control = nullptr;
}

// H2: the display screen materializes the camera from the replicated
// declaration; a screen that is not the session's display screen — the
// authoritative server's shape — never does, and the 915-919 no-extra-views
// property holds on both.
TEST_F(CameraView, display_materializes_and_server_screen_stays_null)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);

    // Mirrors materialize only once the declaration lands: absent before.
    ASSERT_TRUE(game_->redraw());
    EXPECT_EQ(nullptr, game_->camera_view_.get())
        << "no declaration yet: nothing may materialize";

    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_TRUE(game_->camera_view_->camera_view_);
    EXPECT_EQ(-1, game_->camera_view_->mynum);
    EXPECT_EQ(-1, game_->camera_view_->global_player_index_);
    EXPECT_FALSE(game_->camera_view_->following_);
    EXPECT_EQ(game_->world().find_by_id(
                  static_cast<std::uint32_t>(target_id)),
              game_->camera_view_->control);
    // The camera lives outside viewob[]: the display's seat slots above the
    // human count stay null (the test_game_loop 915-919 property).
    for (int v = 3; v < MAX_VIEWS; ++v)
        EXPECT_EQ(nullptr, game_->viewob[v].get())
            << "camera leaked into viewob[" << v << "]";

    // A second screen over a camera-declaring world, not registered as the
    // session's display: the identity belt must refuse to materialize.
    {
        screen*& session_screen = og::runtime::current_session->myscreen_;
        screen* const display = session_screen;
        GameWorld server_world;
        server_world.type = GameWorld::TYPE_SCRIPTED;
        server_world.mode.active = true;
        server_world.mode.cameras[0].entity_id = target_id;
        screen server_screen(server_world,
                             std::make_unique<sdl_video>(false), 3, false);
        // The screen constructor stamps itself as myscreen_; restore the
        // display before exercising the belt.
        session_screen = display;
        server_screen.sync_camera_views();
        EXPECT_EQ(nullptr, server_screen.camera_view_.get())
            << "the authority materialized a camera";
        EXPECT_FALSE(server_screen.camera_docked_);
        EXPECT_EQ(3, server_screen.layout_pane_count());
        for (int v = 3; v < MAX_VIEWS; ++v)
            EXPECT_EQ(nullptr, server_screen.viewob[v].get());
        // The display's camera is untouched by the foreign screen's pass.
        EXPECT_NE(nullptr, display->camera_view_.get());
    }
}

// H3: 3 seats + auto -> docked. Every seat's live rect equals the real
// compute_view_layout(4, i, ...) projection and the camera fills quadrant 3
// — the one layout pipeline, no parallel geometry math.
TEST_F(CameraView, docked_geometry_comes_from_the_four_pane_pipeline)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_TRUE(game_->camera_docked_);

    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(four_pane_rect(i), capture_rect(*game_->viewob[i]))
            << "seat " << i << " is not in its 4-pane quadrant";
    EXPECT_EQ(four_pane_rect(3), capture_rect(*game_->camera_view_))
        << "camera is not in quadrant 3";
    // Direct geometry: slot == window, so the camera publishes no present
    // slice and the presentation partition never sees it.
    EXPECT_EQ(game_->camera_view_->xloc, game_->camera_view_->slot_x_);
    EXPECT_EQ(game_->camera_view_->yloc, game_->camera_view_->slot_y_);
    EXPECT_EQ(game_->camera_view_->xview, game_->camera_view_->slot_w_);
    EXPECT_EQ(game_->camera_view_->yview, game_->camera_view_->slot_h_);
}

// H4: 1 seat + auto -> inset. At one seat the inset is the SECOND MINIMAP
// (maintainer ruling): the seat camera already centres the hero on the
// canvas, so the pane mirrors the radar block above the radar instead of
// covering him. The seat's geometry is byte-identical to the no-camera run.
TEST_F(CameraView, single_seat_auto_resolves_to_inset)
{
    game_->ready_for_battle(1);
    arm_seats();
    const SeatRect seat_before = capture_rect(*game_->viewob[0]);
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(1, game_->layout_pane_count());
    EXPECT_EQ(seat_before, capture_rect(*game_->viewob[0]))
        << "an inset camera must not move the seat";
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_));
    // Exactly ONE block at one seat (the two-seat rule adds a second).
    ASSERT_EQ(1u, game_->camera_pane_rects_.size());
    EXPECT_EQ(inset_rect(), to_seat_rect(game_->camera_pane_rects_[0]));
    // Spelled out against the radar block itself, so the ruling — not just a
    // formula — is what has teeth here.
    {
        const RadarBlock block = seat_radar_block();
        const viewscreen& cam = *game_->camera_view_;
        EXPECT_EQ(block.w, cam.xview);
        EXPECT_EQ(block.h, cam.yview);
        EXPECT_EQ(block.x + block.w, cam.xloc + cam.xview)
            << "same right-edge alignment";
        EXPECT_EQ(block.y, cam.yloc + cam.yview + block.margin)
            << "the pane must sit one radar margin ABOVE the radar block";
        // And decidedly NOT on top of the hero at the canvas centre.
        EXPECT_NE(centered_inset_rect(), capture_rect(cam));
        const int ui_cx = game_->gameplay_ui_canvas_w() / 2;
        const int ui_cy = game_->gameplay_ui_canvas_h() / 2;
        EXPECT_FALSE(ui_cx >= cam.xloc && ui_cx < cam.xloc + cam.xview &&
                     ui_cy >= cam.yloc && ui_cy < cam.yloc + cam.yview)
            << "the one-seat pane covers the canvas centre — the hero";
    }
    // The WP4 draw stub must not perturb resolution or geometry either.
    game_->draw_camera_view_ui();
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_));
    EXPECT_EQ(seat_before, capture_rect(*game_->viewob[0]));

    // style = "inset" forces the inset even where auto would dock (H-item 4's
    // style arm, exercised at 3 seats in the flip test below via auto).
    game_->world().mode.cameras[0].style = og::sim::kCameraStyleInset;
    ASSERT_TRUE(game_->redraw());
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_));
}

// Two seats get a near-minimap EACH (maintainer ruling): the one-seat
// second-minimap block for both seats — each stacked directly above ITS OWN
// seat's radar block (radar_block_for_pane over that seat's side-by-side
// pane), the same compact footprint, the same full-scale view, the same target. One
// camera viewscreen (resting on seat 0's block), two draw rects; neither
// block covers either seat's canvas centre — the hero that seat's camera
// holds there. Forcing 2 seats back onto the old centered path reds this.
TEST_F(CameraView, two_seats_get_a_near_minimap_each)
{
    game_->ready_for_battle(2);
    arm_seats();
    std::array<SeatRect, 2> seats_before;
    for (int i = 0; i < 2; ++i)
        seats_before[static_cast<std::size_t>(i)] =
            capture_rect(*game_->viewob[i]);
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(2, game_->layout_pane_count())
        << "the blocks never join the seat layout";
    for (int i = 0; i < 2; ++i)
        EXPECT_EQ(seats_before[static_cast<std::size_t>(i)],
                  capture_rect(*game_->viewob[i]))
            << "seat " << i << " moved for the camera blocks";

    ASSERT_EQ(2u, game_->camera_pane_rects_.size())
        << "two seats must produce TWO camera blocks";
    for (int seat = 0; seat < 2; ++seat)
    {
        const SeatRect block_rect =
            to_seat_rect(game_->camera_pane_rects_[
                static_cast<std::size_t>(seat)]);
        EXPECT_EQ(second_minimap_rect(seat), block_rect)
            << "block " << seat << " is not seat " << seat
            << "'s second minimap";
        // Spelled out against that seat's radar block itself.
        const RadarBlock radar = seat_radar_block(seat);
        EXPECT_EQ(radar.w, block_rect.xview);
        EXPECT_EQ(radar.h, block_rect.yview);
        EXPECT_EQ(radar.x + radar.w, block_rect.xloc + block_rect.xview)
            << "block " << seat << ": same right-edge alignment";
        EXPECT_EQ(radar.y, block_rect.yloc + block_rect.yview + radar.margin)
            << "block " << seat
            << " must sit one radar margin ABOVE its own seat's radar";
        // Inside its own seat's pane, not the other's.
        const og::view_layout::ViewLayout pane = seat_ui_pane(seat);
        EXPECT_GE(block_rect.xloc, pane.x);
        EXPECT_LE(block_rect.xloc + block_rect.xview, pane.x + pane.w);
        // And on nobody's hero: neither seat's canvas centre.
        for (int other = 0; other < 2; ++other)
            EXPECT_FALSE(covers_seat_centre(block_rect, other))
                << "block " << seat << " covers seat " << other
                << "'s canvas centre — its hero";
    }
    // The two blocks are distinct rects with identical extents (the
    // symmetric split), which is what lets the draw render once.
    EXPECT_NE(game_->camera_pane_rects_[0], game_->camera_pane_rects_[1]);
    EXPECT_EQ(game_->camera_pane_rects_[0].w, game_->camera_pane_rects_[1].w);
    EXPECT_EQ(game_->camera_pane_rects_[0].h, game_->camera_pane_rects_[1].h);
    // The camera viewscreen itself rests on seat 0's block.
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_));
    EXPECT_NE(centered_inset_rect(), capture_rect(*game_->camera_view_))
        << "2 seats must not take the old centered inset";
    // The seam draw leaves the resting geometry where the pins read it.
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
    }
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_));
    ASSERT_EQ(2u, game_->camera_pane_rects_.size());
}

// The other side of the split, so it has teeth: 4 seats keep the CENTERED
// 1:1 inset — one block, the canvas centre is a pane boundary there.
TEST_F(CameraView, four_seats_keep_the_centered_inset)
{
    game_->ready_for_battle(4);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(4, game_->layout_pane_count());
    ASSERT_EQ(1u, game_->camera_pane_rects_.size())
        << "4 seats keep a single centered block";
    EXPECT_EQ(centered_inset_rect(),
              to_seat_rect(game_->camera_pane_rects_[0]));
    EXPECT_EQ(centered_inset_rect(), capture_rect(*game_->camera_view_));
    for (int seat = 0; seat < 4; ++seat)
        EXPECT_NE(second_minimap_rect(seat),
                  capture_rect(*game_->camera_view_))
            << "4 seats must not take the near-minimap placement";
}

// H5: seat add 3->4 flips docked->inset with no intermediate 5-pane layout
// observable (the relayout-top recompute ruling); seat remove flips back.
TEST_F(CameraView, seat_add_flips_docked_to_inset_without_five_pane_layout)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_TRUE(game_->camera_docked_);

    // Seat add, the shape seat surgery uses: construct the view, raise
    // numviews, then relayout (local_transport_shadow ends seat surgery in
    // relayout_views()).
    game_->viewob[3] = std::make_unique<viewscreen>(
        static_cast<short>(0), static_cast<short>(0), static_cast<short>(0),
        static_cast<short>(0), static_cast<short>(3));
    game_->viewob[3]->prefs[PREF_VIEW] = PREF_VIEW_FULL;
    game_->viewob[3]->view_zoom_step_ = 0;
    game_->numviews = 4;
    trace_clear();
    game_->relayout_views();
    EXPECT_FALSE(trace_contains("layout", "panes=5"))
        << "a seat resize consumed a stale docked flag: 5-pane layout";
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(4, game_->layout_pane_count());
    for (int i = 0; i < 4; ++i)
        EXPECT_EQ(four_pane_rect(i), capture_rect(*game_->viewob[i]));
    EXPECT_EQ(inset_rect(), capture_rect(*game_->camera_view_))
        << "the camera did not flip to the inset geometry";
    ASSERT_TRUE(game_->redraw());
    EXPECT_NE(nullptr, game_->camera_view_.get());

    // Seat remove: back to 3 humans -> the camera re-docks into quadrant 3.
    game_->viewob[3].reset();
    game_->numviews = 3;
    game_->relayout_views();
    EXPECT_TRUE(game_->camera_docked_);
    EXPECT_EQ(4, game_->layout_pane_count());
    EXPECT_EQ(four_pane_rect(3), capture_rect(*game_->camera_view_));
}

// H6: ready_for_battle teardown destroys the camera through the cleanup
// hook; the next redraw re-materializes it from the still-declared slot.
TEST_F(CameraView, teardown_then_redraw_rematerializes)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());

    game_->ready_for_battle(3);
    EXPECT_EQ(nullptr, game_->camera_view_.get())
        << "cleanup must destroy the camera";
    EXPECT_FALSE(game_->camera_docked_);

    arm_seats();
    ASSERT_TRUE(game_->redraw());
    EXPECT_NE(nullptr, game_->camera_view_.get())
        << "the still-replicated declaration must re-materialize";
    EXPECT_TRUE(game_->camera_docked_);
}

// H7: an unresolvable id keeps the pane alive and drawing with control ==
// nullptr (the LevelVisuals free-camera fallback), with no layout change.
TEST_F(CameraView, unresolvable_id_keeps_pane_on_free_camera)
{
    game_->ready_for_battle(3);
    arm_seats();
    declare_camera(424242);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_EQ(nullptr, game_->camera_view_->control)
        << "an unresolvable id must fall back to the free camera";
    EXPECT_TRUE(game_->camera_docked_);
    const SeatRect cam_rect = capture_rect(*game_->camera_view_);
    EXPECT_EQ(four_pane_rect(3), cam_rect);

    // Still alive and still degraded on the next frame — never destroyed,
    // never a layout change.
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_EQ(nullptr, game_->camera_view_->control);
    EXPECT_EQ(cam_rect, capture_rect(*game_->camera_view_));

    // A target appearing under that id later resolves (retarget every frame).
    const std::int32_t real_id = spawn_target();
    ASSERT_NE(0, real_id);
    game_->world().mode.cameras[0].entity_id = real_id;
    ASSERT_TRUE(game_->redraw());
    EXPECT_EQ(game_->world().find_by_id(static_cast<std::uint32_t>(real_id)),
              game_->camera_view_->control);
}

// H7b: the pane follows only a LIVE, awake target. A corpse or a dormant
// delayed spawn behind the declared id is treated like an unresolvable id:
// the pane stays alive on the free camera (control == nullptr), and the
// retarget-every-frame rule picks the target up again once it is awake.
TEST_F(CameraView, corpse_or_dormant_target_falls_back_to_free_camera)
{
    game_->ready_for_battle(3);
    arm_seats();
    const std::int32_t id = spawn_target();
    ASSERT_NE(0, id);
    walker* const target =
        game_->world().find_by_id(static_cast<std::uint32_t>(id));
    ASSERT_NE(nullptr, target);
    declare_camera(id);

    // Positive control: a live, awake target is followed.
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_EQ(target, game_->camera_view_->control)
        << "a live target is the camera's control";

    // A corpse is never followed.
    target->set_dead(1);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get())
        << "a dead target keeps the pane alive";
    EXPECT_EQ(nullptr, game_->camera_view_->control)
        << "a corpse must fall back to the free camera";

    // Back alive: followed again on the next frame.
    target->set_dead(0);
    ASSERT_TRUE(game_->redraw());
    EXPECT_EQ(target, game_->camera_view_->control);

    // A dormant (not yet woken) delayed spawn is never followed either.
    target->set_dormant(true);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_EQ(nullptr, game_->camera_view_->control)
        << "a dormant delayed spawn must fall back to the free camera";
    target->set_dormant(false);
    ASSERT_TRUE(game_->redraw());
    EXPECT_EQ(target, game_->camera_view_->control);
}

// The camera may follow a walker in any level of the mission: the declared
// id is looked up in every level, and the pane follows the walker there.
TEST_F(CameraView, a_target_in_another_level_of_the_mission_is_followed)
{
    game_->ready_for_battle(3);
    arm_seats();
    GameWorld& world = game_->world();
    GameWorld* const cellar = add_small_level(world, 61);
    ASSERT_NE(nullptr, cellar);
    walker* target = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        target = cellar->add_ob(Order::Living, FAMILY_ELF);
    }
    ASSERT_NE(nullptr, target);
    target->set_team_num(2);
    target->setxy(64, 64);
    ASSERT_EQ(nullptr, world.find_by_id(target->entity_id()))
        << "setup: the target is not in the session world's own lists";
    declare_camera(static_cast<std::int32_t>(target->entity_id()));

    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    EXPECT_EQ(target, game_->camera_view_->control)
        << "a target in another level of the mission is followed";
    EXPECT_EQ(1, game_->camera_view_->shown_level_)
        << "the camera pane shows the target's level";
}

// A seat whose character stands in another level of the mission has that
// level's minimap: the camera block beside it takes that level's size.
TEST_F(CameraView, minimap_block_sizes_from_the_level_the_seat_shows)
{
    game_->ready_for_battle(1);
    arm_seats();
    GameWorld& world = game_->world();
    GameWorld* const cellar = add_small_level(world, 61);
    ASSERT_NE(nullptr, cellar);
    walker* hero = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        hero = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
    }
    ASSERT_NE(nullptr, hero);
    hero->setxy(64, 64);

    const int ui_w = game_->gameplay_ui_canvas_w();
    const int ui_h = game_->gameplay_ui_canvas_h();
    const og::view_layout::ViewLayout pane = seat_ui_pane(0);
    const auto block_for = [&pane](int grid_w, int grid_h) {
        const auto [block_w, block_h] = radar_block_extents(grid_w, grid_h);
        const RadarBlock block =
            radar_block_for_pane(pane.x + pane.w, pane.y + pane.h, block_w, block_h);
        return SeatRect{block.x, block.y - block.margin - block.h, block.w, block.h};
    };
    ASSERT_NE(block_for(world.grid.w, world.grid.h), block_for(20, 30))
        << "setup: the two levels' minimaps differ in size";

    game_->viewob[0]->control = nullptr;
    EXPECT_EQ(block_for(world.grid.w, world.grid.h),
              to_seat_rect(game_->camera_minimap_block_for_seat(0, ui_w, ui_h)))
        << "a seat with no character has the session world's minimap";
    game_->viewob[0]->control = hero;
    EXPECT_EQ(block_for(20, 30),
              to_seat_rect(game_->camera_minimap_block_for_seat(0, ui_w, ui_h)))
        << "the seat's minimap is the minimap of its character's level";
    game_->viewob[0]->control = nullptr;
}

// H8: OFF-state byte-identity — with no declaration, layout_pane_count() ==
// numviews, no camera exists, seat geometry does not move, and every seat
// window fills its slot (no present slice can exist for it).
TEST_F(CameraView, off_state_changes_nothing)
{
    game_->ready_for_battle(3);
    arm_seats();
    std::array<SeatRect, 3> before;
    for (int i = 0; i < 3; ++i)
        before[static_cast<std::size_t>(i)] = capture_rect(*game_->viewob[i]);

    ASSERT_TRUE(game_->redraw());
    EXPECT_EQ(nullptr, game_->camera_view_.get());
    EXPECT_FALSE(game_->camera_docked_);
    EXPECT_EQ(game_->numviews, game_->layout_pane_count());
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_EQ(before[static_cast<std::size_t>(i)],
                  capture_rect(*game_->viewob[i]))
            << "seat " << i << " moved with no camera declared";
        EXPECT_EQ(game_->viewob[i]->xloc, game_->viewob[i]->slot_x_);
        EXPECT_EQ(game_->viewob[i]->yloc, game_->viewob[i]->slot_y_);
        EXPECT_EQ(game_->viewob[i]->xview, game_->viewob[i]->slot_w_);
        EXPECT_EQ(game_->viewob[i]->yview, game_->viewob[i]->slot_h_);
    }
}

bool pixel_matches_index(screen* scr, int x, int y, unsigned char index);

// H9: a staged/preview draw of a camera-declaring world goes through the
// native-world plane on a borrowed view — never screen::redraw on the
// gameplay session — and must not materialize a camera or move geometry.
TEST_F(CameraView, staged_preview_never_materializes)
{
    game_->ready_for_battle(1);
    arm_seats();
    const SeatRect seat_before = capture_rect(*game_->viewob[0]);

    // A staged world (the picker VIEW LEVEL shape) whose mode declares a
    // camera slot; the session's own world stays camera-free.
    LevelRuntimeData staged(1);
    staged.create_new_grid();
    staged.world().type = GameWorld::TYPE_SCRIPTED;
    staged.world().mode.active = true;
    staged.world().mode.cameras[0].entity_id = 4242;

    viewscreen* const view = game_->viewob[0].get();
    ASSERT_NE(nullptr, view);
    // The picker's borrowed-view composition: null control (free camera),
    // camera identity (no chrome), then one physical-density UI destination.
    walker* const saved_control = view->control;
    const SeatRect saved_rect = capture_rect(*view);
    const bool saved_camera_view = view->camera_view_;
    view->control = nullptr;
    view->camera_view_ = true;
    {
        ScopedUiCanvas ui_canvas(*game_);
        const std::array<NativeWorldViewDestination, 1> destinations = {
            NativeWorldViewDestination{CanvasTarget::UI, 8, 8, 160, 100}};
        const NativeWorldViewSource source =
            game_->begin_native_world_view(destinations);
        ASSERT_TRUE(source);
        EXPECT_TRUE(game_->native_world_view_active());
        view->resize(0, 0, static_cast<short>(source.w),
                     static_cast<short>(source.h));
        (void)view->redraw(&staged, /*draw_radar=*/false);
        EXPECT_TRUE(game_->end_native_world_view());
    }
    EXPECT_EQ(nullptr, game_->camera_view_.get())
        << "a staged preview draw materialized a camera";
    EXPECT_EQ(game_->numviews, game_->layout_pane_count());
    view->control = saved_control;
    view->camera_view_ = saved_camera_view;
    view->resize(static_cast<short>(saved_rect.xloc),
                 static_cast<short>(saved_rect.yloc),
                 static_cast<short>(saved_rect.xview),
                 static_cast<short>(saved_rect.yview));
    view->resize(view->prefs[PREF_VIEW]);
    EXPECT_EQ(seat_before, capture_rect(*game_->viewob[0]));
    EXPECT_EQ(nullptr, game_->camera_view_.get());
}

// The global invariant has teeth at the world renderer itself: a future
// caller cannot accidentally aim a viewscreen at either fixed UI canvas.
TEST_F(CameraView, viewscreen_refuses_a_fixed_ui_raster_without_a_native_plane)
{
    game_->ready_for_battle(1);
    arm_seats();
    LevelRuntimeData staged(1);
    staged.create_new_grid();
    viewscreen* const view = game_->viewob[0].get();
    ASSERT_NE(nullptr, view);

    ScopedUiCanvas ui_canvas(*game_);
    game_->fastbox(0, 0, game_->canvas_w(), game_->canvas_h(), ORANGE_START);
    EXPECT_FALSE(view->redraw(&staged, /*draw_radar=*/false));
    for (int y = 0; y < game_->canvas_h(); y += 17)
        for (int x = 0; x < game_->canvas_w(); x += 19)
            EXPECT_TRUE(pixel_matches_index(game_, x, y, ORANGE_START));
    EXPECT_EQ(0u, E_Screen->native_world_view_ready_count_for_testing());
}

// WP4 pixel probes. All three tests read the GameplayUI canvas under the
// production canvas scope; on the classic-pinned fixture that target aliases
// the persistent World surface (begin_gameplay_frame arms the independent
// overlay only at non-classic dims), which is exactly why the stale-pixel
// rule below exists.
bool pixel_is_black(screen* scr, int x, int y)
{
    Uint8 r = 1, g = 1, b = 1;
    scr->get_pixel(x, y, &r, &g, &b);
    return r == 0 && g == 0 && b == 0;
}

bool pixel_matches_index(screen* scr, int x, int y, unsigned char index)
{
    Uint8 r = 0, g = 0, b = 0;
    scr->get_pixel(x, y, &r, &g, &b);
    int pr = 0, pg = 0, pb = 0;
    query_palette_reg(index, &pr, &pg, &pb);
    return r / 4 == pr && g / 4 == pg && b / 4 == pb;
}

// H10 prototype gate: the inset draw must queue world pixels outside the
// GameplayUI raster, frame their destination with the 1px GREY border, and
// keep direct logical geometry (slot == window).
TEST_F(CameraView, inset_draw_queues_native_world_pixels_and_border)
{
    game_->ready_for_battle(1);
    arm_seats();
    // A real grid to draw (the prepare_view_world pattern): grass tiles are
    // non-black, so the probe below measures actual world content.
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    const SeatRect r = inset_rect();
    ASSERT_EQ(r, capture_rect(*game_->camera_view_));

    // Scrub the rect + border ring first. The interior must remain black even
    // after drawing because live world pixels belong to the native plane.
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->clearbuffer(r.xloc - 1, r.yloc - 1, r.xview + 2, r.yview + 2);
        for (int y = r.yloc - 1; y <= r.yloc + r.yview; y += 3)
            for (int x = r.xloc - 1; x <= r.xloc + r.xview; x += 3)
                ASSERT_TRUE(pixel_is_black(game_, x, y))
                    << "scrub failed at " << x << "," << y;
    }

    // The game_loop seam idiom, verbatim.
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
    }

    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc; y < r.yloc + r.yview; y += 4)
            for (int x = r.xloc; x < r.xloc + r.xview; x += 4)
                EXPECT_TRUE(pixel_is_black(game_, x, y))
                    << "live world pixels leaked into GameplayUI at "
                    << x << "," << y;
        // The 1px GREY frame, all four corners (draw_box is inclusive).
        const int x2 = r.xloc + r.xview;
        const int y2 = r.yloc + r.yview;
        EXPECT_TRUE(pixel_matches_index(game_, r.xloc - 1, r.yloc - 1, GREY));
        EXPECT_TRUE(pixel_matches_index(game_, x2, r.yloc - 1, GREY));
        EXPECT_TRUE(pixel_matches_index(game_, r.xloc - 1, y2, GREY));
        EXPECT_TRUE(pixel_matches_index(game_, x2, y2, GREY));
    }
    ASSERT_EQ(1u, E_Screen->native_world_view_ready_count_for_testing());
    SDL_Surface* const source =
        E_Screen->native_world_view_surface_for_testing();
    ASSERT_NE(nullptr, source);
    EXPECT_GT(source->w, r.xview);
    EXPECT_GT(source->h, r.yview);

    // Direct geometry: no present slice can exist for the camera.
    EXPECT_EQ(game_->camera_view_->xloc, game_->camera_view_->slot_x_);
    EXPECT_EQ(game_->camera_view_->yloc, game_->camera_view_->slot_y_);
    EXPECT_EQ(game_->camera_view_->xview, game_->camera_view_->slot_w_);
    EXPECT_EQ(game_->camera_view_->yview, game_->camera_view_->slot_h_);
}

// H10: after a nil-clear the old inset rect on the GameplayUI canvas holds
// no stale camera pixels — the destroy branch scrubs rect + border ring and
// forces a repaint (redrawme), because on the classic alias path nothing
// else ever clears that canvas.
TEST_F(CameraView, nil_clear_scrubs_the_inset_rect)
{
    game_->ready_for_battle(1);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    const SeatRect r = inset_rect();
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
        // Sanity: the pane is visibly there before the nil-clear (the border
        // is the deterministic pixel — world content is asserted above).
        ASSERT_TRUE(pixel_matches_index(
            game_, r.xloc - 1, r.yloc - 1, GREY));
    }

    game_->world().mode.cameras[0] = og::sim::ModeCameraView{};
    game_->redrawme = 0;
    game_->sync_camera_views();
    ASSERT_EQ(nullptr, game_->camera_view_.get());
    EXPECT_EQ(1, game_->redrawme)
        << "the scrub must force a repaint underneath";
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc - 1; y <= r.yloc + r.yview; ++y)
            for (int x = r.xloc - 1; x <= r.xloc + r.xview; ++x)
                ASSERT_TRUE(pixel_is_black(game_, x, y))
                    << "stale camera pixel at " << x << "," << y
                    << " after the nil-clear";
    }
}

// Forces the per-walker overlay cfg keys ON for a test body (the shipped
// defaults, but earlier tests in the binary may have flipped them through
// their own guards); restores the saved values on exit.
class OverlayCfgOnGuard
{
public:
    OverlayCfgOnGuard()
    {
        for (const char* const key : kKeys)
        {
            saved_.emplace_back(key, cfg.get_setting("effects", key));
            cfg.apply_setting("effects", key, "on");
        }
    }
    ~OverlayCfgOnGuard()
    {
        for (const auto& [key, value] : saved_)
            cfg.apply_setting("effects", key,
                              value.empty() ? "on" : value);
    }
    OverlayCfgOnGuard(const OverlayCfgOnGuard&) = delete;
    OverlayCfgOnGuard& operator=(const OverlayCfgOnGuard&) = delete;

private:
    static constexpr std::array<const char*, 2> kKeys = {
        "mini_hp_bar", "heal_numbers"};
    std::vector<std::pair<std::string, std::string>> saved_;
};

// R1 (code-review finding): a camera pane draws NO per-walker UI overlays —
// no mini HP bars, no damage/heal numbers (the design's §6 suppression list,
// extended by the review ruling). Their GameplayUI projection is keyed on
// layout_pane_count() + mynum, which has no arm for the camera identity: at
// 1 seat the full-canvas layout would scale a bar for a walker in the
// second-minimap pane across the whole 320x200 UI canvas. Teeth: a damaged
// living (below
// the 95% bar threshold, plus a live heal number) inside the camera's world
// view but far OUTSIDE the seat's own view, so any overlay pixel can only
// have come from the camera pane; after a full-canvas scrub the inset seam
// draw must land pixels only inside the inset rect (+1px border), and the
// inset content must be pixel-identical between the damaged and the healed
// walker — total suppression, outside AND inside the pane.
TEST_F(CameraView, camera_pane_draws_no_per_walker_ui_overlays)
{
    OverlayCfgOnGuard overlay_cfg;
    game_->ready_for_battle(1);
    arm_seats();
    game_->world().create_new_grid();
    // (400,700): well outside the 1-seat view of the level origin.
    const std::int32_t target_id = spawn_target(400, 700);
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    // Both seams: screen::redraw (materialize + retarget, settles the seat),
    // then the game_loop inset seam idiom (settles the camera on its target
    // before any probe below).
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    const SeatRect r = inset_rect();
    ASSERT_EQ(r, capture_rect(*game_->camera_view_));
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
    }

    walker* const target =
        game_->world().find_by_id(static_cast<std::uint32_t>(target_id));
    ASSERT_NE(nullptr, target);
    ASSERT_EQ(target, game_->camera_view_->control)
        << "the damaged walker must be the one inside the camera view";
    const float max_hp = target->stats()->max_hitpoints();
    ASSERT_GT(max_hp, 0.0f);

    const auto scrub_canvas_and_seam_draw = [&]() {
        {
            ScopedGameplayUiCanvas gameplay_ui(*game_);
            game_->clearbuffer(0, 0, game_->canvas_w(), game_->canvas_h());
        }
        {
            ScopedGameplayUiCanvas gameplay_ui(*game_);
            game_->draw_camera_view_ui();
        }
    };
    const auto capture_inset = [&]() {
        std::vector<Uint32> pixels;
        pixels.reserve(static_cast<std::size_t>(r.xview * r.yview));
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc; y < r.yloc + r.yview; ++y)
            for (int x = r.xloc; x < r.xloc + r.xview; ++x)
            {
                Uint8 pr = 0, pg = 0, pb = 0;
                game_->get_pixel(x, y, &pr, &pg, &pb);
                pixels.push_back((static_cast<Uint32>(pr) << 16) |
                                 (static_cast<Uint32>(pg) << 8) |
                                 static_cast<Uint32>(pb));
            }
        return pixels;
    };

    // Damaged: below the bar threshold, with a last-hit segment and a live
    // heal number (the camera IS this walker's control, so pre-suppression
    // the number block would fire from the camera pane too).
    target->set_last_hitpoints(max_hp);
    target->stats()->set_hitpoints(max_hp * 0.5f);
    target->damage_numbers.emplace_back(
        static_cast<float>(target->xpos()), static_cast<float>(target->ypos()),
        25.0f, static_cast<unsigned char>(56), game_->world().tick_count_);
    scrub_canvas_and_seam_draw();
    {
        // Outside the inset rect and its 1px border ring the scrubbed canvas
        // must still be black: nothing from the camera pane may leak out.
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = 0; y < game_->canvas_h(); y += 2)
            for (int x = 0; x < game_->canvas_w(); x += 2)
            {
                if (x >= r.xloc - 1 && x <= r.xloc + r.xview &&
                    y >= r.yloc - 1 && y <= r.yloc + r.yview)
                    continue;
                ASSERT_TRUE(pixel_is_black(game_, x, y))
                    << "camera-pane overlay leaked outside the inset at "
                    << x << "," << y;
            }
    }
    const std::vector<Uint32> damaged = capture_inset();

    // Healed baseline: at full HP with no numbers, no overlay can
    // legitimately draw anywhere — any inside-inset difference below was a
    // per-walker UI overlay drawn by the camera pane.
    target->stats()->set_hitpoints(max_hp);
    target->set_last_hitpoints(max_hp);
    target->damage_numbers.clear();
    scrub_canvas_and_seam_draw();
    const std::vector<Uint32> healed = capture_inset();
    ASSERT_EQ(damaged.size(), healed.size());
    int diffs = 0;
    for (std::size_t i = 0; i < damaged.size(); ++i)
        if (damaged[i] != healed[i])
            ++diffs;
    EXPECT_EQ(0, diffs)
        << diffs << " inset pixels changed with the walker damaged: a "
        << "per-walker UI overlay was drawn inside the camera pane";
}

// R2 (code-review finding): when the fixed GameplayUI overlay is not active
// for the frame (allocation failure under a split graphics/zoom world
// canvas), the GameplayUI scope deliberately aliases the larger World
// surface, and the inset's fixed classic-density coords would land inside
// seat world pixels. draw_camera_view_ui must skip the inset draw and
// clear_camera_inset_rect must skip the scrub for that frame — the pane is
// simply absent in the degraded mode, like every other adapting HUD path
// (GameplayUiProjector, ScopedGameplayUiViewLayout, touch controls).
TEST_F(CameraView, overlay_allocation_failure_skips_inset_draw_and_scrub)
{
    ASSERT_TRUE(E_Screen);
    int win_w = 0, win_h = 0;
    SDL_GetWindowSize(E_Screen->window, &win_w, &win_h);

    game_->ready_for_battle(1);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    const SeatRect r = inset_rect();

    // The maintained degraded mode (test_canvas_scale's allocation-failure
    // pattern): a split 640x400 world canvas whose overlay allocation fails,
    // so GameplayUI aliases World while the fixed UI dims stay 320x200.
    game_->set_world_canvas_pinned_classic(false);
    E_Screen->set_world_zoom(5, og::WorldScaleMode::Integer, 320, 200);
    ASSERT_EQ(640, E_Screen->world_w());
    ASSERT_EQ(400, E_Screen->world_h());
    ASSERT_EQ(320, game_->gameplay_ui_canvas_w());
    ASSERT_EQ(200, game_->gameplay_ui_canvas_h());
    game_->relayout_views();
    ASSERT_EQ(r, capture_rect(*game_->camera_view_))
        << "the inset geometry stays in fixed UI coords";
    E_Screen->set_active_canvas(CanvasTarget::World);
    E_Screen->fail_next_gameplay_ui_allocation_for_testing();
    E_Screen->begin_gameplay_frame();
    ASSERT_FALSE(E_Screen->gameplay_ui_overlay_active());

    // Sentinel-fill the classic-coord rect (+ border and scrub ring) on the
    // aliased World surface: any inset draw or scrub would overwrite it.
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        ASSERT_EQ(640, game_->canvas_w())
            << "the GameplayUI scope must alias the split World canvas";
        game_->draw_box(r.xloc - 2, r.yloc - 2,
                        r.xloc + r.xview + 1, r.yloc + r.yview + 1,
                        ORANGE_START, 1, 1);
    }
    game_->redrawme = 0;
    game_->draw_camera_view_ui();
    game_->clear_camera_inset_rect(r.xloc, r.yloc, r.xview, r.yview);
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc - 2; y <= r.yloc + r.yview + 1; ++y)
            for (int x = r.xloc - 2; x <= r.xloc + r.xview + 1; ++x)
                ASSERT_TRUE(pixel_matches_index(game_, x, y, ORANGE_START))
                    << "pixel written at " << x << "," << y
                    << " on the aliased World canvas in the degraded mode";
    }
    EXPECT_EQ(0, game_->redrawme)
        << "a skipped scrub must not force a repaint";

    // Restore the classic fixture state (the failed-size latch clears on the
    // world-canvas change; the ClassicCanvasRestore recipe minus the window
    // resize this test never made).
    E_Screen->set_world_zoom(og::kZoomStepsMax, og::WorldScaleMode::Integer,
                             win_w, win_h);
    E_Screen->set_active_canvas(CanvasTarget::World);
    game_->set_world_canvas_pinned_classic(true);
    game_->relayout_views();
}

// H10 (flip arm): restyling inset -> docked goes through relayout_views,
// which must scrub the abandoned inset rect the same way.
TEST_F(CameraView, inset_to_docked_flip_scrubs_the_inset_rect)
{
    game_->ready_for_battle(3);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id, og::sim::kCameraStyleInset);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    const SeatRect r = inset_rect();
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
        ASSERT_TRUE(pixel_matches_index(
            game_, r.xloc - 1, r.yloc - 1, GREY));
    }

    // auto at 3 seats docks: the restyle relayout must scrub the old inset.
    game_->world().mode.cameras[0].style = og::sim::kCameraStyleAuto;
    game_->sync_camera_views();
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_TRUE(game_->camera_docked_);
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc - 1; y <= r.yloc + r.yview; y += 2)
            for (int x = r.xloc - 1; x <= r.xloc + r.xview; x += 2)
                ASSERT_TRUE(pixel_is_black(game_, x, y))
                    << "stale inset pixel at " << x << "," << y
                    << " after the dock flip";
    }
}

// ---------------------------------------------------------------------------
// Resolution-independent native-world rendering.
// ---------------------------------------------------------------------------

bool surface_has_colored_pixel(SDL_Surface* surface)
{
    if (surface == nullptr)
        return false;
    const SDL_PixelFormatDetails* const details =
        SDL_GetPixelFormatDetails(surface->format);
    for (int y = 0; y < surface->h; ++y)
    {
        const auto* const row = reinterpret_cast<const Uint32*>(
            static_cast<const Uint8*>(surface->pixels) + y * surface->pitch);
        for (int x = 0; x < surface->w; ++x)
        {
            Uint8 r = 0, g = 0, b = 0;
            SDL_GetRGB(row[x], details, nullptr, &r, &g, &b);
            if (r != 0 || g != 0 || b != 0)
                return true;
        }
    }
    return false;
}

// The logical second-minimap block stays compact, but its live world matches
// the physical output density and never touches the fixed GameplayUI raster.
TEST_F(CameraView, one_seat_minimap_uses_a_physical_density_world_plane)
{
    game_->ready_for_battle(1);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    const SeatRect r = inset_rect();
    ASSERT_EQ(r, capture_rect(*game_->camera_view_));

    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->clearbuffer(r.xloc, r.yloc, r.xview, r.yview);
        game_->draw_camera_view_ui();
        for (int y = r.yloc; y < r.yloc + r.yview; ++y)
            for (int x = r.xloc; x < r.xloc + r.xview; ++x)
                ASSERT_TRUE(pixel_is_black(game_, x, y))
                    << "live world pixels leaked into GameplayUI at "
                    << x << "," << y;
    }

    ASSERT_EQ(1u, E_Screen->native_world_view_ready_count_for_testing());
    SDL_Surface* const source =
        E_Screen->native_world_view_surface_for_testing();
    ASSERT_NE(nullptr, source);
    EXPECT_EQ(r.xview * 2, source->w);
    EXPECT_EQ(r.yview * 2, source->h);
    EXPECT_TRUE(surface_has_colored_pixel(source))
        << "the physical-density source did not render a live world";
    const auto destinations =
        E_Screen->native_world_view_destinations_for_testing();
    ASSERT_EQ(1u, destinations.size());
    EXPECT_EQ(CanvasTarget::GameplayUI, destinations[0].canvas);
    EXPECT_EQ(r.xloc, destinations[0].x);
    EXPECT_EQ(r.yloc, destinations[0].y);
    EXPECT_EQ(r.xview, destinations[0].w);
    EXPECT_EQ(r.yview, destinations[0].h);
    EXPECT_EQ(r, capture_rect(*game_->camera_view_))
        << "off-screen rendering must restore logical camera geometry";
}

TEST_F(CameraView, native_plane_allocation_failure_never_falls_back_to_ui)
{
    game_->ready_for_battle(1);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    const SeatRect r = inset_rect();

    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->fastbox(r.xloc - 1, r.yloc - 1, r.xview + 2, r.yview + 2,
                       ORANGE_START);
    }
    E_Screen->fail_next_native_world_view_allocation_for_testing();
    game_->draw_camera_view_ui();
    EXPECT_EQ(0u, E_Screen->native_world_view_ready_count_for_testing());
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (int y = r.yloc - 1; y <= r.yloc + r.yview; ++y)
            for (int x = r.xloc - 1; x <= r.xloc + r.xview; ++x)
                ASSERT_TRUE(pixel_matches_index(game_, x, y, ORANGE_START))
                    << "allocation failure rasterized the world into UI at "
                    << x << "," << y;
    }

    // The injected failure LATCHES this plane's failed size
    // (ensure_native_world_view_plane refuses the same size again so a
    // redraw loop cannot storm the allocator), and the latch is only
    // forgotten by the next allocation that completes. Perform one here at
    // another size: otherwise every later test in this binary that asks for
    // the inset's size is refused by a latch this test armed — which is
    // exactly what made CameraView.inset_draw_queues_native_world_pixels_
    // and_border fail under --gtest_shuffle --gtest_random_seed=6.
    const std::array<NativeWorldViewDestination, 1> unlatch = {{
        {.canvas = CanvasTarget::UI, .x = 0, .y = 0, .w = 7, .h = 5}}};
    ASSERT_TRUE(game_->begin_native_world_view(unlatch));
    game_->cancel_native_world_view();
    E_Screen->discard_native_world_views_for_testing();
}

// ---------------------------------------------------------------------------
// Two-seat near-minimap ×2: one native source, two destinations, and scrub.
// ---------------------------------------------------------------------------

TEST_F(CameraView, two_seat_minimap_blocks_render_the_same_final_raster)
{
    game_->ready_for_battle(2);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_FALSE(game_->camera_docked_);
    ASSERT_EQ(2u, game_->camera_pane_rects_.size());
    const SeatRect r0 = to_seat_rect(game_->camera_pane_rects_[0]);
    const SeatRect r1 = to_seat_rect(game_->camera_pane_rects_[1]);
    ASSERT_EQ(second_minimap_rect(0), r0);
    ASSERT_EQ(second_minimap_rect(1), r1);
    ASSERT_EQ(r0.xview, r1.xview);
    ASSERT_EQ(r0.yview, r1.yview);

    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->clearbuffer(r0.xloc - 1, r0.yloc - 1, r0.xview + 2,
                           r0.yview + 2);
        game_->clearbuffer(r1.xloc - 1, r1.yloc - 1, r1.xview + 2,
                           r1.yview + 2);
        game_->draw_camera_view_ui();
    }
    ASSERT_EQ(1u, E_Screen->native_world_view_ready_count_for_testing());
    SDL_Surface* const source =
        E_Screen->native_world_view_surface_for_testing();
    ASSERT_NE(nullptr, source);
    EXPECT_EQ(r0.xview * 2, source->w);
    EXPECT_EQ(r0.yview * 2, source->h);
    EXPECT_TRUE(surface_has_colored_pixel(source));
    const auto destinations =
        E_Screen->native_world_view_destinations_for_testing();
    ASSERT_EQ(2u, destinations.size());
    for (std::size_t i = 0; i < destinations.size(); ++i)
    {
        const SeatRect expected = i == 0 ? r0 : r1;
        EXPECT_EQ(CanvasTarget::GameplayUI, destinations[i].canvas);
        EXPECT_EQ(expected.xloc, destinations[i].x);
        EXPECT_EQ(expected.yloc, destinations[i].y);
        EXPECT_EQ(expected.xview, destinations[i].w);
        EXPECT_EQ(expected.yview, destinations[i].h);
    }
    // Both borders, all four corners each. The interiors remain black in the
    // fixed UI surface because their shared scene exists only in the native
    // plane until physical presentation.
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (const SeatRect& r : {r0, r1})
        {
            const int x2 = r.xloc + r.xview;
            const int y2 = r.yloc + r.yview;
            EXPECT_TRUE(pixel_matches_index(game_, r.xloc - 1, r.yloc - 1,
                                            GREY));
            EXPECT_TRUE(pixel_matches_index(game_, x2, r.yloc - 1, GREY));
            EXPECT_TRUE(pixel_matches_index(game_, r.xloc - 1, y2, GREY));
            EXPECT_TRUE(pixel_matches_index(game_, x2, y2, GREY));
            EXPECT_TRUE(pixel_is_black(game_, r.xloc + r.xview / 2,
                                       r.yloc + r.yview / 2));
        }
    }
}

// After a nil-clear at 2 seats BOTH blocks (rect + border ring) are scrubbed
// and a repaint is forced — the destroy branch walks the whole rect list.
TEST_F(CameraView, two_seat_nil_clear_scrubs_both_blocks)
{
    game_->ready_for_battle(2);
    arm_seats();
    game_->world().create_new_grid();
    const std::int32_t target_id = spawn_target();
    ASSERT_NE(0, target_id);
    declare_camera(target_id);
    ASSERT_TRUE(game_->redraw());
    ASSERT_NE(nullptr, game_->camera_view_.get());
    ASSERT_EQ(2u, game_->camera_pane_rects_.size());
    const SeatRect r0 = to_seat_rect(game_->camera_pane_rects_[0]);
    const SeatRect r1 = to_seat_rect(game_->camera_pane_rects_[1]);
    ASSERT_EQ(second_minimap_rect(1), r1);
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        game_->draw_camera_view_ui();
        // Both panes visibly there before the nil-clear.
        ASSERT_TRUE(pixel_matches_index(game_, r0.xloc - 1, r0.yloc - 1,
                                        GREY));
        ASSERT_TRUE(pixel_matches_index(game_, r1.xloc - 1, r1.yloc - 1,
                                        GREY));
    }

    game_->world().mode.cameras[0] = og::sim::ModeCameraView{};
    game_->redrawme = 0;
    game_->sync_camera_views();
    ASSERT_EQ(nullptr, game_->camera_view_.get());
    EXPECT_TRUE(game_->camera_pane_rects_.empty());
    EXPECT_EQ(1, game_->redrawme)
        << "the scrub must force a repaint underneath";
    {
        ScopedGameplayUiCanvas gameplay_ui(*game_);
        for (const SeatRect& r : {r0, r1})
            for (int y = r.yloc - 1; y <= r.yloc + r.yview; ++y)
                for (int x = r.xloc - 1; x <= r.xloc + r.xview; ++x)
                    ASSERT_TRUE(pixel_is_black(game_, x, y))
                        << "stale camera pixel at " << x << "," << y
                        << " after the nil-clear (block at " << r.xloc
                        << "," << r.yloc << ")";
    }
}

} // namespace
