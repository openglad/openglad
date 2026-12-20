#include <openglad/interface/render/radar.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/game_context.h>
#include <openglad/interface/screen.h>
#include <openglad/interface/render/view.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/core/colors.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/family_presentation.h>
#include <openglad/core/irandom.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/families/effect_family_descriptor.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/families/generator_family_descriptor.h>
#include <openglad/gameplay/families/weapon_family_descriptor.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/families/treasure_family_descriptor.h>
#include <openglad/legacy/base.h>
#include <gtest/gtest.h>

#include "test_save_state_guard.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <utility>
#include <vector>

// myscreen is now a macro defined in base.h (via game_session.h)

namespace
{
struct GlobalContextGuard
{
    explicit GlobalContextGuard(GameContext* ctx) { push_test_context(ctx); }
    ~GlobalContextGuard() { pop_test_context(); }
    GlobalContextGuard(const GlobalContextGuard&) = delete;
    GlobalContextGuard& operator=(const GlobalContextGuard&) = delete;
};

static void set_tile(LevelRuntimeData& d, int x, int y, unsigned char t)
{
    if (x < 0 || y < 0 || x >= d.world().grid.w || y >= d.world().grid.h)
        return;
    d.world().grid.data[static_cast<std::size_t>(y * d.world().grid.w + x)] = t;
}

// Give floor f an own grid filled with `tile`, matching the base extents.
static void fill_floor_grid(GameWorld& world, int f, unsigned char tile)
{
    const int gw = world.grid.w;
    const int gh = world.grid.h;
    auto* buf = new unsigned char[static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh)];
    std::fill(buf, buf + static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh), tile);
    world.grid_for_floor(f) = PixieData(1, static_cast<unsigned char>(gw),
                                        static_cast<unsigned char>(gh), buf);
}

// Palette index the radar actually painted at a grid cell.
int blip_index_at(const radar& r, int grid_x, int grid_y)
{
    int index = 0;
    og::runtime::current_session->myscreen_->get_pixel(
        r.xloc + grid_x - r.radarx, r.yloc + grid_y - r.radary, &index);
    return index;
}

std::array<int, 3> blip_rgb_at(const radar& r, int grid_x, int grid_y)
{
    Uint8 red = 0;
    Uint8 green = 0;
    Uint8 blue = 0;
    og::runtime::current_session->myscreen_->get_pixel(
        r.xloc + grid_x - r.radarx, r.yloc + grid_y - r.radary,
        &red, &green, &blue);
    return {red, green, blue};
}

std::array<int, 3> palette_rgb(int index)
{
    int red = 0;
    int green = 0;
    int blue = 0;
    query_palette_reg(static_cast<unsigned char>(index), &red, &green, &blue);
    return {red * 4, green * 4, blue * 4};
}

// These radar pixel tests were authored against the historical 320x200
// viewport. Keep that exact geometry local to this suite so non-16:10 display
// aspects cannot move the probes, then restore the live canvas after each test.
class RadarMore : public testing::Test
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
} // namespace

// radar_block_for_pane is a pure function, so it gets a pure pin: the block
// is anchored BOTTOM-right inside the pane, one margin in from both the right
// and the bottom edge, and the y it returns is a function of pane_endy alone.
// PR #292 deleted the retired touch-build arm that anchored the editor's
// minimap to the pane TOP, and with it the two placement parameters only
// that arm ever read; the surviving placement is what this pins. Every
// other radar placement assertion in the suite (test_camera_view.cpp,
// test_game_loop.cpp) derives its expectation by calling this same
// function, so a change to the formula moves both sides there and only
// this test sees it.
TEST(RadarBlockGeometry, block_sits_one_margin_in_from_the_pane_bottom_right)
{
    // The radar margin is a fixed 4 px.
    const RadarBlock block = radar_block_for_pane(/*pane_endx=*/300,
                                                  /*pane_endy=*/180,
                                                  /*w=*/40, /*h=*/30);
    EXPECT_EQ(4, block.margin) << "the non-overscan pane margin is 4 px";
    EXPECT_EQ(40, block.w) << "w passes through unchanged";
    EXPECT_EQ(30, block.h) << "h passes through unchanged";
    EXPECT_EQ(300 - 40 - 4, block.x)
        << "x is one margin in from the pane's right edge";
    EXPECT_EQ(180 - 30 - 4, block.y)
        << "y is one margin UP from the pane's bottom edge -- not the top "
           "anchor the retired build arm used";
    EXPECT_EQ(block.y + block.h + block.margin, 180)
        << "the block's bottom edge plus its margin is exactly pane_endy";

    // A pane that starts lower and ends lower moves the block down by the
    // same amount: the placement reads pane_endy, never a pane top.
    const RadarBlock lower = radar_block_for_pane(/*pane_endx=*/300,
                                                  /*pane_endy=*/280,
                                                  /*w=*/40, /*h=*/30);
    EXPECT_EQ(block.x, lower.x) << "a taller pane does not move x";
    EXPECT_EQ(block.y + 100, lower.y)
        << "100 px more pane height pushes the block down exactly 100 px";
}

// The radar bake is a pinned tile -> palette table (radar.cpp:838-1015) and
// the blip pass paints each visible entity's team/descriptor colour at its
// grid cell. draw() returns the literal 1 on every path including the error
// path, so the return value alone pins nothing: every colour below is read
// back out of r.bmp (the bake) and off the painted canvas (the blips).
// The row-0 table carries ONE representative of each terrain FAMILY the bake
// distinguishes (grass/tree/pavement/floor/dirt/cliff/carpet/wall/water/
// shore/wallside/torch), not every case label of that switch — which is what
// the name says.
TEST_F(RadarMore, radar_bakes_representative_terrain_families_and_blips_each_order)
{
    FixedRandom fixed_rng(0); // rng(3) -> 0: the jittered ramps sit on base
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();

    // Cobble everywhere (bakes 17) as the reference "bare terrain" — it must
    // not be a white, or the white weapon blip below would be invisible
    // against it. Row 0 then carries one representative of every switch arm.
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_COBBLE_1);

    struct TileColor { unsigned char tile; int color; const char* what; };
    const std::vector<TileColor> row0 = {
        {PIX_GRASS1,             COLOR_GREEN + 3,  "grass 1"},
        {PIX_GRASS2,             COLOR_GREEN + 4,  "grass 2"},
        {PIX_GRASS3,             COLOR_GREEN + 5,  "grass 3"},
        {PIX_GRASS4,             COLOR_GREEN + 5,  "grass 4"},
        {PIX_GRASS_DARK_1,       COLOR_GREEN + 3,  "dark grass 1"},
        {PIX_GRASS_DARK_2,       COLOR_GREEN + 4,  "dark grass 2"},
        {PIX_GRASS_DARK_3,       COLOR_GREEN + 5,  "dark grass 3"},
        {PIX_GRASS_DARK_4,       COLOR_GREEN + 5,  "dark grass 4"},
        {PIX_GRASS_DARK_LL,      COLOR_GREEN + 3,  "dark grass LL (jittered)"},
        {PIX_GRASS_DARK_UR,      COLOR_GREEN + 3,  "dark grass UR (jittered)"},
        {PIX_GRASS_RUBBLE,       COLOR_GREEN + 3,  "grass rubble (jittered)"},
        {PIX_GRASS_LIGHT_1,      COLOR_GREEN + 3,  "light grass (jittered)"},
        {PIX_GRASS_LIGHT_TOP,    COLOR_GREEN + 3,  "light grass top"},
        {PIX_GRASS_LIGHT_RIGHT,  COLOR_GREEN + 3,  "light grass right"},
        {PIX_GRASS_LIGHT_BOTTOM, COLOR_GREEN + 3,  "light grass bottom"},
        {PIX_TREE_M1,            COLOR_TREES,      "tree middle (jittered)"},
        {PIX_TREE_T1,            COLOR_TREES,      "tree top (jittered)"},
        {PIX_TREE_B1,            COLOR_BROWN + 6,  "tree trunk"},
        {PIX_PAVEMENT1,          17,               "pavement"},
        {PIX_COBBLE_1,           17,               "cobble"},
        {PIX_FLOOR1,             COLOR_BROWN + 4,  "wood floor"},
        {PIX_DIRT_1,             COLOR_BROWN + 5,  "dirt path"},
        {PIX_DIRT_DARK_1,        COLOR_BROWN + 5,  "dark dirt path"},
        {PIX_CLIFF_TOP,          COLOR_BROWN + 6,  "cliff"},
        {PIX_CARPET_M,           COLOR_PURPLE + 4, "carpet"},
        {PIX_H_WALL1,            24,               "wall"},
        {PIX_WATER1,             COLOR_BLUE + 2,   "water"},
        {PIX_WATERGRASS_LL,      COLOR_BLUE + 2,   "water/grass shore"},
        {PIX_GRASSWATER_LL,      COLOR_BLUE + 2,   "grass/water shore"},
        {PIX_WALLSIDE1,          COLOR_WHITE - 1,  "wall side"},
        {PIX_TORCH1,             COLOR_FIRE,       "torch"},
    };
    ASSERT_LE(static_cast<int>(row0.size()), d.world().grid.w)
        << "the sample row must fit the grid";
    for (int x = 0; x < static_cast<int>(row0.size()); x++)
        set_tile(d, x, 0, row0[static_cast<std::size_t>(x)].tile);

    // Entities live in rows 2 and 4, clear of the baked sample row.
    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* friend_living = d.add_ob(Order::Living, FAMILY_ELF);
    walker* enemy_living = d.add_ob(Order::Living, FAMILY_ORC);
    walker* gen = d.add_ob(Order::Generator, FAMILY_TENT);
    walker* life_gem = d.add_fx_ob(Order::Treasure, FAMILY_LIFE_GEM);
    walker* exit_fx = d.add_fx_ob(Order::Treasure, FAMILY_EXIT);
    walker* gold_fx = d.add_fx_ob(Order::Treasure, FAMILY_GOLD_BAR);
    walker* weapon = d.add_weap_ob(Order::Weapon, FAMILY_ARROW);
    ASSERT_NE(nullptr, control);
    ASSERT_NE(nullptr, friend_living);
    ASSERT_NE(nullptr, enemy_living);
    ASSERT_NE(nullptr, gen);
    ASSERT_NE(nullptr, life_gem);
    ASSERT_NE(nullptr, exit_fx);
    ASSERT_NE(nullptr, gold_fx);
    ASSERT_NE(nullptr, weapon);

    constexpr int kControlX = 2, kFriendX = 3, kEnemyX = 4, kWeaponX = 5,
                  kGenX = 6, kRowLiving = 2;
    constexpr int kGemX = 2, kExitX = 3, kGoldX = 4, kRowTreasure = 4;

    control->setxy(GRID_SIZE * kControlX, GRID_SIZE * kRowLiving);
    control->set_team_num(1);
    control->set_view_all(5); // treasure sight: the can_see path
    friend_living->setxy(GRID_SIZE * kFriendX, GRID_SIZE * kRowLiving);
    friend_living->set_team_num(1);
    enemy_living->setxy(GRID_SIZE * kEnemyX, GRID_SIZE * kRowLiving);
    enemy_living->set_team_num(2);
    enemy_living->set_invisibility_left(0);
    weapon->setxy(GRID_SIZE * kWeaponX, GRID_SIZE * kRowLiving);
    weapon->set_team_num(2);
    gen->setxy(GRID_SIZE * kGenX, GRID_SIZE * kRowLiving);
    gen->set_team_num(2);
    life_gem->setxy(GRID_SIZE * kGemX, GRID_SIZE * kRowTreasure);
    life_gem->set_team_num(0);
    life_gem->set_dead(0);
    exit_fx->setxy(GRID_SIZE * kExitX, GRID_SIZE * kRowTreasure);
    exit_fx->stats()->set_level(2);
    exit_fx->set_dead(0);
    gold_fx->setxy(GRID_SIZE * kGoldX, GRID_SIZE * kRowTreasure);
    gold_fx->set_dead(0);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs) << "viewscreen exists";
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 0; // force the radar::start path on the first draw

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    // --- the bake: every switch arm lands its pinned palette index --------
    ASSERT_EQ(static_cast<std::size_t>(d.world().grid.w) *
                  static_cast<std::size_t>(d.world().grid.h),
              r.bmp.size())
        << "the bake must cover the whole grid";
    for (int x = 0; x < static_cast<int>(row0.size()); x++)
        EXPECT_EQ(row0[static_cast<std::size_t>(x)].color,
                  static_cast<int>(r.bmp[static_cast<std::size_t>(x)]))
            << "radar bake colour for " << row0[static_cast<std::size_t>(x)].what
            << " (tile id "
            << static_cast<int>(row0[static_cast<std::size_t>(x)].tile) << ")";
    EXPECT_EQ(17, static_cast<int>(r.bmp[static_cast<std::size_t>(
                  kRowLiving * d.world().grid.w)]))
        << "the untouched rows keep the cobble colour";

    // --- the blips: each order paints its own colour at its own cell ------
    ASSERT_EQ(1, r.draw(&d)) << "radar draw should succeed";
    ASSERT_EQ(0, r.radarx) << "the control clamps the radar window to origin";
    ASSERT_EQ(0, r.radary);

    // Blips are compared as PALETTE RGB, not index: the palette holds several
    // aliases of the same colour, so an index comparison against the canvas
    // is not the rule the radar implements.
    const std::array<int, 3> bare_terrain = blip_rgb_at(r, 20, 20);
    EXPECT_EQ(palette_rgb(17), bare_terrain)
        << "the cobble reference cell must reach the canvas unpainted";

    const std::array<int, 3> friend_color =
        palette_rgb(friend_living->query_team_color());
    const std::array<int, 3> enemy_color =
        palette_rgb(enemy_living->query_team_color());
    EXPECT_NE(friend_color, enemy_color)
        << "the two team colours must differ or the pins below are vacuous";
    EXPECT_NE(friend_color, bare_terrain) << "team 1 must show against cobble";
    EXPECT_NE(enemy_color, bare_terrain) << "team 2 must show against cobble";

    EXPECT_EQ(friend_color, blip_rgb_at(r, kFriendX, kRowLiving))
        << "a living blips in its own team colour";
    EXPECT_EQ(enemy_color, blip_rgb_at(r, kEnemyX, kRowLiving))
        << "an enemy living blips in ITS team colour";
    EXPECT_EQ(palette_rgb(COLOR_WHITE), blip_rgb_at(r, kWeaponX, kRowLiving))
        << "an in-flight weapon blips white — the catch-all arm of the "
           "per-order colour switch, not a team colour";
    EXPECT_EQ(palette_rgb(gen->query_team_color() + 1),
              blip_rgb_at(r, kGenX, kRowLiving))
        << "a generator blips one index above its team colour";

    EXPECT_EQ(palette_rgb(COLOR_YELLOW), blip_rgb_at(r, kGoldX, kRowTreasure))
        << "the gold bar blips at its descriptor colour (jitter roll 0)";
    EXPECT_EQ(palette_rgb(COLOR_CYAN), blip_rgb_at(r, kExitX, kRowTreasure))
        << "the exit blips at its descriptor colour (jitter roll 0)";
    EXPECT_EQ(bare_terrain, blip_rgb_at(r, kGemX, kRowTreasure))
        << "the colourless life gem leaves the baked terrain alone";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}


TEST_F(RadarMore, radar_start_default_uses_myscreen_level_data)
{
    screen* const active_screen = og::runtime::current_session->myscreen_;
    viewscreen* vs = active_screen->viewob[0].get();
    ASSERT_TRUE(vs != nullptr) << "viewscreen exists";
    if (!vs)
        return;

    GameWorld& world = active_screen->world();
    const bool created_grid = !world.grid.valid();
    if (created_grid)
        world.create_new_grid();
    struct GridRestore
    {
        GameWorld& world;
        bool created;
        ~GridRestore()
        {
            if (created)
                world.delete_grid();
        }
    } grid_restore{world, created_grid};

    ASSERT_TRUE(world.grid.valid());
    ASSERT_NE(nullptr, world.grid.data.get());

    struct ByteRestore
    {
        unsigned char* value;
        unsigned char original;
        ~ByteRestore()
        {
            if (value != nullptr)
                *value = original;
        }
    };

    ByteRestore tile_restore{world.grid.data.get(), world.grid.data[0]};
    unsigned char* decor_cell = world.decor.valid()
        ? world.decor.data.get()
        : nullptr;
    ByteRestore decor_restore{
        decor_cell, decor_cell != nullptr ? *decor_cell : DECOR_NONE};

    world.grid.data[0] = PIX_GRASS1;
    if (decor_cell != nullptr)
        *decor_cell = DECOR_NONE;

    radar r(vs, active_screen, 0);
    r.start(); // wrapper path start(&myscreen->level_runtime_data())
    ASSERT_FALSE(r.bmp.empty());
    const unsigned char grass_color = r.bmp[0];
    EXPECT_EQ(COLOR_GREEN + 3, static_cast<int>(grass_color));

    world.grid.data[0] = PIX_WATER1;
    r.update(); // wrapper path update(&myscreen->level_runtime_data())
    ASSERT_FALSE(r.bmp.empty());
    EXPECT_NE(grass_color, r.bmp[0]);
    EXPECT_EQ(1, r.draw());
}

// Westlands terrain radar colors: snow reads white, lava a STATIC ember
// orange (233 — COLOR_FIRE 224 sits in the cycled ORANGE band 224-231 and
// made whole lava fields strobe on the minimap), marsh dark green (distinct
// from the trees ramp), ash a warm dark grey (distinct from pavement 17 and
// walls 24).
TEST_F(RadarMore, westlands_tiles_map_to_pinned_radar_colors)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();

    const std::vector<unsigned char> tiles = {
        PIX_SNOW1, PIX_SNOW2, PIX_LAVA1, PIX_LAVA2,
        PIX_MARSH1, PIX_MARSH2, PIX_ASH1, PIX_ASH2,
    };
    for (int i = 0; i < static_cast<int>(tiles.size()); i++)
        set_tile(d, i, 0, tiles[static_cast<size_t>(i)]);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_TRUE(vs != nullptr) << "viewscreen exists";
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    r.update(&d);
    ASSERT_GE(static_cast<int>(r.bmp.size()), 8)
        << "radar bmp must cover the painted row";

    const std::vector<unsigned char> expected = {
        COLOR_WHITE,    COLOR_WHITE,    // snow
        233,            233,            // lava: static, NEVER the cycled band
        COLOR_GREEN + 7, COLOR_GREEN + 7, // marsh
        249,            249,            // ash
    };
    for (int i = 0; i < 8; i++)
        EXPECT_EQ(static_cast<int>(expected[static_cast<size_t>(i)]),
                  static_cast<int>(r.bmp[static_cast<size_t>(i)]))
            << "radar color for tile id "
            << static_cast<int>(tiles[static_cast<size_t>(i)]);

    // B3 guard: the lava minimap color must sit OUTSIDE both cycled palette
    // bands (water 208-223, orange 224-231) — a cycled index strobes every
    // frame on big lava fields.
    EXPECT_TRUE(r.bmp[2] < WATER_START || r.bmp[2] > ORANGE_END)
        << "lava radar color must not blink with palette cycling";
}

TEST_F(RadarMore, every_water_dominant_shoreline_uses_the_water_color)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    constexpr std::array<unsigned char, 11> water_tiles = {
        PIX_WATER1,        PIX_WATER2,        PIX_WATER3,
        PIX_WATERGRASS_LL, PIX_WATERGRASS_LR, PIX_WATERGRASS_UL,
        PIX_WATERGRASS_UR, PIX_WATERGRASS_U,  PIX_WATERGRASS_L,
        PIX_WATERGRASS_R,  PIX_WATERGRASS_D,
    };
    for (std::size_t i = 0; i < water_tiles.size(); ++i)
        set_tile(d, static_cast<int>(i), 0, water_tiles[i]);

    viewscreen* const vs =
        og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    r.update(&d);
    ASSERT_GE(r.bmp.size(), water_tiles.size());
    for (std::size_t i = 0; i < water_tiles.size(); ++i)
    {
        EXPECT_EQ(COLOR_BLUE + 2, static_cast<int>(r.bmp[i]))
            << "radar color for water tile "
            << static_cast<int>(water_tiles[i]);
    }
}

// B2: on multifloor levels the minimap tracks the floor being played — the
// terrain bmp re-bakes from the control walker's floor (and blips filter to
// it); single-floor levels never leave floor 0, keeping the legacy radar
// pixel-identical.
TEST_F(RadarMore, radar_terrain_follows_the_control_floor)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();

    // Floor 0 reads snow (white); floor 1 reads ash (249).
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1);
    d.world().set_floor_count(2);
    fill_floor_grid(d.world(), 1, PIX_ASH1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_team_num(1);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = control;
    vs->radarstart = 1;
    vs->editor_floor_override_ = -1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_EQ(0, static_cast<int>(r.bmp_floor_)) << "starts on floor 0";
    ASSERT_EQ(COLOR_WHITE, static_cast<int>(r.bmp[0])) << "floor 0 snow baked";

    // Control walks up the stairs: the next draw re-bakes floor 1 terrain.
    control->set_floor(1);
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(1, static_cast<int>(r.bmp_floor_)) << "radar follows to floor 1";
    EXPECT_EQ(249, static_cast<int>(r.bmp[0])) << "floor 1 ash baked";

    // And back down.
    control->set_floor(0);
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(0, static_cast<int>(r.bmp_floor_)) << "radar returns to floor 0";
    EXPECT_EQ(COLOR_WHITE, static_cast<int>(r.bmp[0])) << "floor 0 snow again";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}

// B2 (editor): with no control walker, the editor's floor override picks the
// radar floor, so the minimap shows the floor being edited.
TEST_F(RadarMore, radar_terrain_follows_the_editor_floor_override)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1);
    d.world().set_floor_count(2);
    fill_floor_grid(d.world(), 1, PIX_ASH1);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    vs->editor_floor_override_ = 1;
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(1, static_cast<int>(r.bmp_floor_)) << "override picks floor 1";
    EXPECT_EQ(249, static_cast<int>(r.bmp[0])) << "edited floor's terrain";

    vs->editor_floor_override_ = -1;
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(0, static_cast<int>(r.bmp_floor_))
        << "no override and no control: back to floor 0";
    EXPECT_EQ(COLOR_WHITE, static_cast<int>(r.bmp[0]));

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}

// B2 (robustness): a floor whose grid was never authored falls back to the
// base grid (no crash, no garbage), and an out-of-range walker floor clamps
// to the top floor (above) or to the ground floor (below).
TEST_F(RadarMore, radar_survives_missing_floor_grid_and_clamps_floor)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1);
    d.world().set_floor_count(2); // floor 1 exists but has NO grid

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_team_num(1);
    control->set_floor(5); // beyond the top floor: must clamp, not overrun

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = control;
    vs->radarstart = 1;
    vs->editor_floor_override_ = -1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(1, static_cast<int>(r.bmp_floor_))
        << "floor 5 with 2 floors clamps to the top floor";
    EXPECT_EQ(COLOR_WHITE, static_cast<int>(r.bmp[0]))
        << "an unauthored floor grid falls back to the base terrain";

    // A negative floor (w:set_floor(-1) is unclamped from a level script)
    // clamps to the ground floor, and the radar re-bakes floor 0's snow.
    control->set_floor(-1);
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(0, static_cast<int>(r.bmp_floor_))
        << "floor -1 clamps to the ground floor";
    EXPECT_EQ(COLOR_WHITE, static_cast<int>(r.bmp[0]))
        << "the ground floor's snow is re-baked";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}

// B2 (blips): entities blip only on the floor the radar shows.
TEST_F(RadarMore, radar_blips_filter_to_the_shown_floor)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1);
    d.world().set_floor_count(2);
    fill_floor_grid(d.world(), 1, PIX_ASH1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* buddy = d.add_ob(Order::Living, FAMILY_ELF);
    ASSERT_NE(nullptr, control);
    ASSERT_NE(nullptr, buddy);
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_team_num(1);
    control->set_floor(1);
    buddy->setxy(GRID_SIZE * 6, GRID_SIZE * 6);
    buddy->set_team_num(1);
    buddy->set_floor(1);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = control;
    vs->radarstart = 1;
    vs->editor_floor_override_ = -1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    // Draw with the buddy on the radar floor, sample its blip pixel.
    ASSERT_EQ(1, r.draw(&d));
    ASSERT_EQ(1, static_cast<int>(r.bmp_floor_));
    const Sint32 blip_x = r.xloc + ((buddy->xpos() + 1) / GRID_SIZE - r.radarx);
    const Sint32 blip_y = r.yloc + ((buddy->ypos() + 1) / GRID_SIZE - r.radary);
    Uint8 on_r = 0, on_g = 0, on_b = 0;
    og::runtime::current_session->myscreen_->get_pixel(blip_x, blip_y,
                                                       &on_r, &on_g, &on_b);

    // Same scene with the buddy one floor down: the blip disappears (the
    // pixel re-blits to the baked terrain).
    buddy->set_floor(0);
    ASSERT_EQ(1, r.draw(&d));
    Uint8 off_r = 0, off_g = 0, off_b = 0;
    og::runtime::current_session->myscreen_->get_pixel(blip_x, blip_y,
                                                       &off_r, &off_g, &off_b);
    EXPECT_FALSE(on_r == off_r && on_g == off_g && on_b == off_b)
        << "a blip on another floor must not draw over this floor's radar";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}


// Feature B: Z-stair tiles bake two STATIC pinned radar colors — YELLOW (88,
// the climb objective pops even on snow) for PIX_ZSTAIR_UP and LIGHT_BLUE
// (120, the exit-idiom cyan) for PIX_ZSTAIR_DOWN. No pulse, never ctx().rng:
// a cycled or random index would strobe the bake. Tile bytes 140/141 are
// branch-new and absent from all legacy content, so single-floor radars stay
// byte-identical by tile absence.
TEST_F(RadarMore, zstair_tiles_bake_pinned_radar_colors)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();

    set_tile(d, 0, 0, PIX_ZSTAIR_UP);
    set_tile(d, 1, 0, PIX_ZSTAIR_DOWN);
    d.world().set_floor_count(2);
    fill_floor_grid(d.world(), 1, PIX_ZSTAIR_DOWN);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = nullptr;
    vs->radarstart = 1;
    vs->editor_floor_override_ = -1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_GE(static_cast<int>(r.bmp.size()), 2)
        << "radar bmp must cover the painted tiles";
    EXPECT_EQ(88, static_cast<int>(r.bmp[0]))
        << "PIX_ZSTAIR_UP bakes YELLOW (static, pinned)";
    EXPECT_EQ(120, static_cast<int>(r.bmp[1]))
        << "PIX_ZSTAIR_DOWN bakes LIGHT_BLUE (static, pinned)";

    // Forced re-bake onto floor 1 (editor override): the stair colors bake
    // identically on stacked floors.
    vs->editor_floor_override_ = 1;
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(1, static_cast<int>(r.bmp_floor_)) << "override picks floor 1";
    EXPECT_EQ(120, static_cast<int>(r.bmp[0]))
        << "floor 1's PIX_ZSTAIR_DOWN fill baked after the re-bake";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}


// --- descriptor-driven treasure blips -------------------------------------
//
// The radar's per-family colour switch is gone: every treasure blip reads
// og::RadarBlip off its family descriptor, so a class-pack treasure lights up
// the minimap with no engine change. Two invariants the switch also carried
// and these tests pin, because the radar draws from the GAME rng and its call
// count is part of that stream:
//   * a family with no colour draws nothing AND rolls nothing;
//   * jitter == 0 makes no rng call at all.

namespace
{
// Neutralises every draw (always 0) while counting how many were made.
class CountingRandom final : public IRandom
{
public:
    std::uint32_t next(std::uint32_t max_exclusive) override
    {
        calls++;
        last_max = max_exclusive;
        return 0;
    }
    int calls = 0;
    std::uint32_t last_max = 0;
};

class ScopedEffectDescriptorRestore final
{
public:
    ScopedEffectDescriptorRestore(int family,
                                  EffectFamilyDescriptor descriptor)
        : family_(family), descriptor_(std::move(descriptor))
    {
    }

    ~ScopedEffectDescriptorRestore()
    {
        EXPECT_TRUE(set_effect_family_descriptor(family_, descriptor_))
            << "failed to restore effect family " << family_;
    }

    ScopedEffectDescriptorRestore(const ScopedEffectDescriptorRestore&) =
        delete;
    ScopedEffectDescriptorRestore& operator=(
        const ScopedEffectDescriptorRestore&) = delete;

private:
    int family_;
    EffectFamilyDescriptor descriptor_;
};

} // namespace

// #267: descriptor landmarks can be acting Order::FX entities in oblist,
// not treasures in fxlist. Render that path in the declared colour while a
// quiet FX family remains invisible. Sixteen consecutive frames prove both
// pulse sizes and every brightness phase without depending on the
// process-global phase at which this test begins.
TEST_F(RadarMore, landmark_fx_in_oblist_use_their_descriptor_ping)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    const int soccer_family =
        og::families::resolve_family_string_id(Order::FX, "modes:ball");
    const int basketball_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bball");
    const int shadow_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bshadow");
    ASSERT_GE(soccer_family, 0);
    ASSERT_GE(basketball_family, 0);
    ASSERT_GE(shadow_family, 0);

    const EffectFamilyDescriptor* soccer_d =
        get_effect_family_descriptor(soccer_family);
    const EffectFamilyDescriptor* basketball_d =
        get_effect_family_descriptor(basketball_family);
    const EffectFamilyDescriptor* shadow_d =
        get_effect_family_descriptor(shadow_family);
    ASSERT_NE(nullptr, soccer_d);
    ASSERT_NE(nullptr, basketball_d);
    ASSERT_NE(nullptr, shadow_d);
    EXPECT_EQ(COLOR_WHITE, soccer_d->radar.color);
    EXPECT_EQ(0, soccer_d->radar.jitter);
    EXPECT_TRUE(soccer_d->radar.landmark);
    EXPECT_TRUE(soccer_d->radar.ping);
    EXPECT_EQ(og::kRadarColorNone, basketball_d->radar.color);
    EXPECT_EQ(0, basketball_d->radar.jitter);
    EXPECT_FALSE(basketball_d->radar.landmark);
    EXPECT_FALSE(basketball_d->radar.ping);
    EXPECT_EQ(COLOR_YELLOW, shadow_d->radar.color);
    EXPECT_EQ(0, shadow_d->radar.jitter);
    EXPECT_TRUE(shadow_d->radar.landmark);
    EXPECT_TRUE(shadow_d->radar.ping);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    struct PlacedFx
    {
        walker* ob;
        int family;
        int gx;
        int gy;
        int base;
    };
    auto place = [&d](int family, int gx, int gy, int base) {
        walker* ob = d.add_ob(Order::FX, family);
        EXPECT_NE(nullptr, ob) << "family " << family;
        if (ob != nullptr)
        {
            ob->setxy(static_cast<short>(GRID_SIZE * gx),
                      static_cast<short>(GRID_SIZE * gy));
            ob->set_dead(0);
        }
        return PlacedFx{ob, family, gx, gy, base};
    };
    const PlacedFx soccer =
        place(soccer_family, 8, 8, soccer_d->radar.color);
    const PlacedFx shadow =
        place(shadow_family, 16, 8, shadow_d->radar.color);
    const PlacedFx basketball = place(basketball_family, 24, 8, 0);
    ASSERT_NE(nullptr, soccer.ob);
    ASSERT_NE(nullptr, basketball.ob);
    ASSERT_NE(nullptr, shadow.ob);

    auto pointer_count = [](const GameWorld::EntityList& list,
                            const walker* needle) {
        return std::count_if(list.begin(), list.end(),
                             [needle](const auto& entry) {
                                 return entry.get() == needle;
                             });
    };
    for (const PlacedFx* placed : {&soccer, &basketball, &shadow})
    {
        EXPECT_EQ(Order::FX, placed->ob->query_order());
        EXPECT_EQ(1, pointer_count(d.world().oblist, placed->ob));
        EXPECT_EQ(0, pointer_count(d.world().fxlist, placed->ob));
    }

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    std::array<int, 2> five_pixel_frames{};
    std::array<int, 2> nine_pixel_frames{};
    std::array<std::array<int, 4>, 2> color_frames{};
    const std::array<const PlacedFx*, 2> landmarks = {&soccer, &shadow};
    std::array<std::array<std::array<int, 3>, 4>, 2> expected_colors{};
    for (std::size_t i = 0; i < landmarks.size(); ++i)
        for (std::size_t phase = 0; phase < expected_colors[i].size(); ++phase)
            expected_colors[i][phase] =
                palette_rgb(landmarks[i]->base + static_cast<int>(phase));

    counter.calls = 0;
    for (int frame = 0; frame < 16; ++frame)
    {
        ASSERT_EQ(1, r.draw(&d));
        const std::array<int, 3> background = blip_rgb_at(r, 30, 20);
        for (std::size_t i = 0; i < landmarks.size(); ++i)
        {
            const PlacedFx& landmark = *landmarks[i];
            const std::array<int, 3> center =
                blip_rgb_at(r, landmark.gx, landmark.gy);
            const auto phase = std::find(expected_colors[i].begin(),
                                         expected_colors[i].end(), center);
            ASSERT_NE(expected_colors[i].end(), phase)
                << "frame " << frame << " landmark " << i;
            color_frames[i][static_cast<std::size_t>(
                std::distance(expected_colors[i].begin(), phase))]++;

            int painted = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const std::array<int, 3> pixel =
                        blip_rgb_at(r, landmark.gx + dx, landmark.gy + dy);
                    if (pixel != background)
                    {
                        painted++;
                        EXPECT_EQ(center, pixel)
                            << "frame " << frame << " landmark " << i;
                    }
                }
            if (painted == 5)
                five_pixel_frames[i]++;
            else if (painted == 9)
                nine_pixel_frames[i]++;
            else
                ADD_FAILURE() << "frame " << frame << " landmark " << i
                              << " painted " << painted << " pixels";
        }
        EXPECT_EQ(background, blip_rgb_at(r, basketball.gx, basketball.gy))
            << "quiet FX furniture must stay off the radar";
    }

    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";
    for (std::size_t i = 0; i < landmarks.size(); ++i)
    {
        EXPECT_EQ(8, five_pixel_frames[i]);
        EXPECT_EQ(8, nine_pixel_frames[i]);
        for (int count : color_frames[i])
            EXPECT_EQ(4, count);
    }

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// A landmark created with og.add_fx_ob has no acting-object or beacon proxy.
// It still uses the same public descriptor presentation as an oblist FX.
// Same-family controls on another floor and just outside the radar prove the
// direct fxlist path keeps both existing clipping gates.
TEST_F(RadarMore, landmark_fx_in_fxlist_draw_without_a_beacon)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    const int shadow_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bshadow");
    ASSERT_GE(shadow_family, 0);
    const EffectFamilyDescriptor* shadow_d =
        get_effect_family_descriptor(shadow_family);
    ASSERT_NE(nullptr, shadow_d);
    ASSERT_TRUE(shadow_d->radar.landmark);
    ASSERT_TRUE(shadow_d->radar.ping);
    ASSERT_EQ(COLOR_YELLOW, shadow_d->radar.color);
    ASSERT_EQ(0, shadow_d->radar.jitter);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);
    d.world().set_floor_count(2);
    fill_floor_grid(d.world(), 1, PIX_COBBLE_1);

    constexpr int landmark_gx = 8;
    constexpr int landmark_gy = 8;
    constexpr int other_floor_gx = 16;
    walker* landmark = d.add_fx_ob(Order::FX, shadow_family);
    walker* other_floor = d.add_fx_ob(Order::FX, shadow_family);
    ASSERT_NE(nullptr, landmark);
    ASSERT_NE(nullptr, other_floor);
    landmark->setxy(GRID_SIZE * landmark_gx, GRID_SIZE * landmark_gy);
    landmark->set_floor(0);
    landmark->set_team_num(1);
    landmark->set_invisibility_left(120);
    other_floor->setxy(GRID_SIZE * other_floor_gx,
                       GRID_SIZE * landmark_gy);
    other_floor->set_floor(1);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    const Sint32 saved_override = vs->editor_floor_override_;
    vs->control = nullptr; // radar team 0 opposes the invisible landmark
    vs->radarstart = 1;
    vs->editor_floor_override_ = 0;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_GT(r.xview, 1);
    ASSERT_GT(r.yview, landmark_gy + 1);
    ASSERT_LT(r.xloc + r.xview,
              og::runtime::current_session->myscreen_->canvas_w());
    const int outside_gx = r.radarx - 1;
    walker* outside = d.add_fx_ob(Order::FX, shadow_family);
    ASSERT_NE(nullptr, outside);
    // The renderer maps `(xpos + 1) / GRID_SIZE`; -9, not -8, is grid -1
    // under C++ truncation toward zero.
    outside->setxy(GRID_SIZE * outside_gx - 1, GRID_SIZE * landmark_gy);
    outside->set_floor(0);

    EXPECT_EQ(3u, d.world().fxlist.size());
    EXPECT_EQ(0u, d.world().oblist.size());
    for (const og::sim::ModeBeacon& beacon : d.world().mode.beacons)
        EXPECT_EQ(0, beacon.entity_id);

    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    const std::array<int, 3> background = blip_rgb_at(r, 30, 20);
    const std::array<int, 3> center =
        blip_rgb_at(r, landmark_gx, landmark_gy);
    std::array<std::array<int, 3>, 4> expected_colors{};
    for (std::size_t phase = 0; phase < expected_colors.size(); ++phase)
        expected_colors[phase] =
            palette_rgb(shadow_d->radar.color + static_cast<int>(phase));
    const auto phase =
        std::find(expected_colors.begin(), expected_colors.end(), center);
    ASSERT_NE(expected_colors.end(), phase);

    int painted = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const std::array<int, 3> pixel =
                blip_rgb_at(r, landmark_gx + dx, landmark_gy + dy);
            if (pixel != background)
            {
                painted++;
                EXPECT_EQ(center, pixel);
            }
        }
    const int expected_painted =
        std::distance(expected_colors.begin(), phase) < 2 ? 5 : 9;
    EXPECT_EQ(expected_painted, painted);
    EXPECT_EQ(background, blip_rgb_at(r, other_floor_gx, landmark_gy));
    EXPECT_EQ(background, blip_rgb_at(r, outside_gx + 1, landmark_gy));
    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";

    // Jitter is also resolved by the direct descriptor path. Move the
    // off-screen control to the filtered floor so exactly one eligible FX
    // consumes exactly one draw.
    outside->set_floor(1);
    const EffectFamilyDescriptor saved_shadow = *shadow_d;
    {
        ScopedEffectDescriptorRestore restore(shadow_family, saved_shadow);
        EffectFamilyDescriptor jittered_shadow = saved_shadow;
        jittered_shadow.radar.jitter = 1;
        ASSERT_TRUE(
            set_effect_family_descriptor(shadow_family, jittered_shadow));
        counter.calls = 0;
        counter.last_max = 0;
        ASSERT_EQ(1, r.draw(&d));
        EXPECT_EQ(1, counter.calls);
        EXPECT_EQ(1u, counter.last_max);
    }

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
    vs->editor_floor_override_ = saved_override;
}

// An FX landmark may declare its radar colour as the team sentinel
// (kRadarColorTeam): it still counts as a landmark and pulses in the
// entity's own team colour. Paired control: the same family with the
// "none" colour is quiet furniture and paints nothing.
TEST_F(RadarMore, team_coloured_fx_landmark_pulses_in_its_team_colour)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    const int shadow_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bshadow");
    ASSERT_GE(shadow_family, 0);
    const EffectFamilyDescriptor* shadow_d =
        get_effect_family_descriptor(shadow_family);
    ASSERT_NE(nullptr, shadow_d);
    ASSERT_TRUE(shadow_d->radar.landmark);
    ASSERT_TRUE(shadow_d->radar.ping);
    ASSERT_EQ(0, shadow_d->radar.jitter);
    const EffectFamilyDescriptor saved_shadow = *shadow_d;
    ScopedEffectDescriptorRestore restore(shadow_family, saved_shadow);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);
    constexpr int gx = 8;
    constexpr int gy = 8;
    walker* landmark = d.add_fx_ob(Order::FX, shadow_family);
    ASSERT_NE(nullptr, landmark);
    landmark->setxy(GRID_SIZE * gx, GRID_SIZE * gy);
    landmark->set_team_num(2);
    const int team_color = landmark->query_team_color();
    ASSERT_NE(COLOR_YELLOW, team_color) << "setup: team colour != declared";

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    std::array<std::array<int, 3>, 4> team_band{};
    for (std::size_t k = 0; k < team_band.size(); ++k)
        team_band[k] = palette_rgb(team_color + static_cast<int>(k));

    EffectFamilyDescriptor team_shadow = saved_shadow;
    team_shadow.radar.color = og::kRadarColorTeam;
    ASSERT_TRUE(set_effect_family_descriptor(shadow_family, team_shadow));
    for (int frame = 0; frame < 16; ++frame)
    {
        ASSERT_EQ(1, r.draw(&d));
        const std::array<int, 3> center = blip_rgb_at(r, gx, gy);
        EXPECT_NE(team_band.end(),
                  std::find(team_band.begin(), team_band.end(), center))
            << "frame " << frame
            << ": a team-sentinel landmark pulses in its team colour";
    }

    EffectFamilyDescriptor quiet_shadow = saved_shadow;
    quiet_shadow.radar.color = og::kRadarColorNone;
    ASSERT_TRUE(set_effect_family_descriptor(shadow_family, quiet_shadow));
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(palette_rgb(17), blip_rgb_at(r, gx, gy))
        << "a colourless landmark paints nothing over the cobble";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

namespace
{
// Restores one living/weapon/treasure/generator descriptor on scope exit.
template <typename Descriptor>
class ScopedDescriptorRestore final
{
public:
    using Setter = bool (*)(int, const Descriptor&);
    ScopedDescriptorRestore(int family, const Descriptor& saved, Setter set)
        : family_(family), saved_(saved), set_(set)
    {
    }
    ~ScopedDescriptorRestore()
    {
        EXPECT_TRUE(set_(family_, saved_))
            << "failed to restore family " << family_;
    }
    ScopedDescriptorRestore(const ScopedDescriptorRestore&) = delete;
    ScopedDescriptorRestore& operator=(const ScopedDescriptorRestore&) =
        delete;

private:
    int family_;
    Descriptor saved_;
    Setter set_;
};
} // namespace

// #209: a pack may declare `ping` on a family of any order. A pinged blip
// keeps the colour the plain per-order path would have used: Living = its
// team colour, Generator = team colour + 1, an oblist Treasure (life gem) =
// COLOR_FIRE, anything else that is not a landmark (a weapon) = COLOR_WHITE.
// Sixteen consecutive frames walk every pulse brightness phase.
TEST_F(RadarMore, pinged_families_of_every_order_keep_their_plain_blip_colour)
{
    const FamilyDescriptor* living_d = get_family_descriptor(FAMILY_ELF);
    const GeneratorFamilyDescriptor* gen_d =
        get_generator_family_descriptor(FAMILY_TENT);
    const TreasureFamilyDescriptor* gem_d =
        get_treasure_family_descriptor(FAMILY_LIFE_GEM);
    const WeaponFamilyDescriptor* arrow_d =
        get_weapon_family_descriptor(FAMILY_ARROW);
    ASSERT_NE(nullptr, living_d);
    ASSERT_NE(nullptr, gen_d);
    ASSERT_NE(nullptr, gem_d);
    ASSERT_NE(nullptr, arrow_d);
    ScopedDescriptorRestore<FamilyDescriptor> living_restore(
        FAMILY_ELF, *living_d, &set_family_descriptor);
    ScopedDescriptorRestore<GeneratorFamilyDescriptor> gen_restore(
        FAMILY_TENT, *gen_d, &set_generator_family_descriptor);
    ScopedDescriptorRestore<TreasureFamilyDescriptor> gem_restore(
        FAMILY_LIFE_GEM, *gem_d, &set_treasure_family_descriptor);
    ScopedDescriptorRestore<WeaponFamilyDescriptor> arrow_restore(
        FAMILY_ARROW, *arrow_d, &set_weapon_family_descriptor);
    {
        FamilyDescriptor pinged = *living_d;
        pinged.radar.ping = true;
        ASSERT_TRUE(set_family_descriptor(FAMILY_ELF, pinged));
    }
    {
        GeneratorFamilyDescriptor pinged = *gen_d;
        pinged.radar.ping = true;
        ASSERT_TRUE(set_generator_family_descriptor(FAMILY_TENT, pinged));
    }
    {
        TreasureFamilyDescriptor pinged = *gem_d;
        pinged.radar.ping = true;
        ASSERT_TRUE(set_treasure_family_descriptor(FAMILY_LIFE_GEM, pinged));
    }
    {
        WeaponFamilyDescriptor pinged = *arrow_d;
        pinged.radar.ping = true;
        ASSERT_TRUE(set_weapon_family_descriptor(FAMILY_ARROW, pinged));
    }

    FixedRandom fixed_rng(0);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* elf = d.add_ob(Order::Living, FAMILY_ELF);
    walker* tent = d.add_ob(Order::Generator, FAMILY_TENT);
    walker* gem = d.add_ob(Order::Treasure, FAMILY_LIFE_GEM);
    walker* arrow = d.add_weap_ob(Order::Weapon, FAMILY_ARROW);
    ASSERT_NE(nullptr, control);
    ASSERT_NE(nullptr, elf);
    ASSERT_NE(nullptr, tent);
    ASSERT_NE(nullptr, gem);
    ASSERT_NE(nullptr, arrow);
    constexpr int kRow = 6;
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_team_num(1);
    control->set_view_all(5); // generators need sight
    elf->setxy(GRID_SIZE * 4, GRID_SIZE * kRow);
    elf->set_team_num(1);
    tent->setxy(GRID_SIZE * 8, GRID_SIZE * kRow);
    tent->set_team_num(2);
    gem->setxy(GRID_SIZE * 12, GRID_SIZE * kRow);
    gem->set_dead(0);
    arrow->setxy(GRID_SIZE * 16, GRID_SIZE * kRow);
    arrow->set_team_num(2);

    struct Pinged
    {
        const char* what;
        int gx;
        int base;
    };
    const std::array<Pinged, 4> pinged = {{
        {"living (team colour)", 4, elf->query_team_color()},
        {"generator (team colour + 1)", 8, tent->query_team_color() + 1},
        {"life gem (COLOR_FIRE)", 12, COLOR_FIRE},
        {"weapon (COLOR_WHITE)", 16, COLOR_WHITE},
    }};

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 1;
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    for (int frame = 0; frame < 16; ++frame)
    {
        ASSERT_EQ(1, r.draw(&d));
        ASSERT_EQ(0, r.radarx);
        ASSERT_EQ(0, r.radary);
        for (const Pinged& p : pinged)
        {
            std::array<std::array<int, 3>, 4> band{};
            for (std::size_t k = 0; k < band.size(); ++k)
                band[k] = palette_rgb(p.base + static_cast<int>(k));
            const std::array<int, 3> center = blip_rgb_at(r, p.gx, kRow);
            EXPECT_NE(band.end(), std::find(band.begin(), band.end(), center))
                << "frame " << frame << ": " << p.what;
        }
    }

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

namespace
{
// A scripted-mode world whose beacon slots name the given targets: FAMILY_HIT
// FX with no radar colour of their own, so only the beacon pass paints them
// (legacy team-coloured centre dot; team 255 = the target's own colour).
struct BeaconWorld
{
    LevelRuntimeData d{1};
    explicit BeaconWorld(int floors)
    {
        d.create_new_grid();
        for (int y = 0; y < d.world().grid.h; ++y)
            for (int x = 0; x < d.world().grid.w; ++x)
                set_tile(d, x, y, PIX_COBBLE_1);
        if (floors > 1)
        {
            d.world().set_floor_count(floors);
            for (int f = 1; f < floors; ++f)
                fill_floor_grid(d.world(), f, PIX_COBBLE_1);
        }
        d.world().type |= GameWorld::TYPE_SCRIPTED;
        d.world().mode.active = true;
    }
    walker* beacon_target(std::size_t slot, int gx, int gy, int floor)
    {
        walker* t = d.add_ob(Order::FX, FAMILY_HIT);
        EXPECT_NE(nullptr, t);
        if (t == nullptr)
            return nullptr;
        t->setxy(static_cast<short>(GRID_SIZE * gx),
                 static_cast<short>(GRID_SIZE * gy));
        t->set_floor(static_cast<short>(floor));
        t->set_team_num(1);
        t->set_dead(0);
        d.world().mode.beacons[slot].entity_id =
            static_cast<std::int32_t>(t->entity_id());
        d.world().mode.beacons[slot].team = 255;
        return t;
    }
};

// Saves/restores the view fields the radar reads.
struct RadarViewGuard
{
    viewscreen* vs;
    walker* control;
    short radarstart;
    Sint32 floor_override;
    explicit RadarViewGuard(viewscreen* v)
        : vs(v), control(v->control), radarstart(v->radarstart),
          floor_override(v->editor_floor_override_)
    {
        vs->control = nullptr;
        vs->radarstart = 1;
        vs->editor_floor_override_ = 0;
    }
    ~RadarViewGuard()
    {
        vs->control = control;
        vs->radarstart = radarstart;
        vs->editor_floor_override_ = floor_override;
    }
    RadarViewGuard(const RadarViewGuard&) = delete;
    RadarViewGuard& operator=(const RadarViewGuard&) = delete;
};
} // namespace

// Scripted-mode beacons: a beacon whose target stands on another floor than
// the one the radar shows is not drawn. Paired control: the same-floor
// beacon paints its target's centre dot.
TEST_F(RadarMore, mode_beacons_on_another_floor_are_not_drawn)
{
    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    BeaconWorld world(2);
    walker* same_floor = world.beacon_target(0, 8, 20, 0);
    walker* other_floor = world.beacon_target(1, 16, 20, 1);
    ASSERT_NE(nullptr, same_floor);
    ASSERT_NE(nullptr, other_floor);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    RadarViewGuard view_guard(vs);
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&world.d);
    ASSERT_EQ(1, r.draw(&world.d));

    const std::array<int, 3> beacon_color =
        palette_rgb(same_floor->query_team_color());
    ASSERT_NE(palette_rgb(17), beacon_color) << "setup: beacon shows on cobble";
    EXPECT_EQ(beacon_color, blip_rgb_at(r, 8, 20))
        << "a same-floor beacon paints its target's centre";
    EXPECT_EQ(palette_rgb(17), blip_rgb_at(r, 16, 20))
        << "a beacon on another floor is not drawn";
}

// In a mission of several levels the minimap shows the level its pane shows
// (docs/multi-level-design.md section 11): the blips of that level's
// walkers and the beacons whose targets stand in it, nothing from the
// mission's other levels.
TEST_F(RadarMore, the_minimap_blips_and_beacons_only_the_level_its_pane_shows)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    BeaconWorld world(1);
    LevelRuntimeData& d = world.d;
    d.world().id = 1;
    auto made = std::make_unique<GameWorld>(5u);
    made->clear();
    made->create_new_grid();
    std::fill(made->grid.data.get(),
              made->grid.data.get() + static_cast<std::size_t>(made->grid.w) * made->grid.h,
              static_cast<unsigned char>(PIX_COBBLE_1));
    made->mysmoother.set_target(made->grid);
    made->id = 2;
    GameWorld* const cellar = og::mission::make_root(d.world()).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);

    // The pane's hero and a foe in the cellar; a foe above, in the root.
    walker* hero = nullptr;
    walker* below = nullptr;
    walker* below_beacon = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        hero = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
        below = cellar->add_ob(Order::Living, FAMILY_ELF);
        below_beacon = cellar->add_ob(Order::FX, FAMILY_HIT);
    }
    ASSERT_NE(nullptr, hero);
    ASSERT_NE(nullptr, below);
    ASSERT_NE(nullptr, below_beacon);
    hero->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    below->setxy(GRID_SIZE * 8, GRID_SIZE * 10);
    below->set_team_num(1);
    below_beacon->setxy(GRID_SIZE * 8, GRID_SIZE * 20);
    below_beacon->set_team_num(1);
    below_beacon->set_dead(0);
    d.world().mode.beacons[0].entity_id = static_cast<std::int32_t>(below_beacon->entity_id());
    d.world().mode.beacons[0].team = 255;
    walker* const above = d.add_ob(Order::Living, FAMILY_ELF);
    ASSERT_NE(nullptr, above);
    above->setxy(GRID_SIZE * 12, GRID_SIZE * 10);
    above->set_team_num(1);
    walker* const above_beacon = world.beacon_target(1, 16, 20, 0);
    ASSERT_NE(nullptr, above_beacon);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    RadarViewGuard view_guard(vs);
    vs->editor_floor_override_ = -1;
    vs->control = hero;
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    trace_clear();
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(cellar, r.bmp_level_);
    ASSERT_EQ(0, r.radarx);
    ASSERT_EQ(0, r.radary);

    const std::array<int, 3> cobble = palette_rgb(17);
    const std::array<int, 3> foe_color = palette_rgb(below->query_team_color());
    ASSERT_NE(cobble, foe_color) << "setup: a foe's blip shows on cobble";
    EXPECT_EQ(foe_color, blip_rgb_at(r, 8, 10)) << "the cellar's foe blips";
    EXPECT_EQ(cobble, blip_rgb_at(r, 12, 10)) << "the foe in the level above does not";
    EXPECT_EQ(foe_color, blip_rgb_at(r, 8, 20)) << "the cellar's beacon is drawn";
    EXPECT_EQ(cobble, blip_rgb_at(r, 16, 20)) << "the beacon in the level above is not";
    EXPECT_TRUE(trace_contains(
        "radar", std::format("beacon_blip id={} x=", below_beacon->entity_id()).c_str()));
    EXPECT_FALSE(trace_contains(
        "radar", std::format("beacon_blip id={} x=", above_beacon->entity_id()).c_str()));
}

// A beacon target outside the radar window is skipped instead of painting
// outside the minimap. Paired control: an in-window beacon paints.
TEST_F(RadarMore, mode_beacons_outside_the_radar_window_are_skipped)
{
    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    BeaconWorld world(1);
    // A camera far down the 40x60 grid scrolls the 44-row radar window to
    // rows 16..59; row 8 is above it.
    walker* inside = world.beacon_target(0, 8, 30, 0);
    walker* above_window = world.beacon_target(1, 24, 8, 0);
    ASSERT_NE(nullptr, inside);
    ASSERT_NE(nullptr, above_window);
    world.d.level_visuals().topy = GRID_SIZE * 60;

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    RadarViewGuard view_guard(vs);
    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&world.d);
    ASSERT_EQ(1, r.draw(&world.d));
    ASSERT_EQ(16, r.radary) << "setup: the window starts at grid row 16";
    ASSERT_GT(r.yloc, 8) << "setup: canvas room above the radar box";

    // The above-window target would land 8 rows above the box. Mark that
    // canvas pixel, redraw, and read it back.
    screen* const canvas = og::runtime::current_session->myscreen_;
    const int above_x = r.xloc + 24 - r.radarx;
    const int above_y = r.yloc + 8 - r.radary;
    canvas->pointb(above_x, above_y, COLOR_WHITE);
    Uint8 br = 0, bg = 0, bb = 0;
    canvas->get_pixel(above_x, above_y, &br, &bg, &bb);
    ASSERT_EQ(1, r.draw(&world.d));
    Uint8 ar = 0, ag = 0, ab = 0;
    canvas->get_pixel(above_x, above_y, &ar, &ag, &ab);
    const std::array<int, 3> above_before = {br, bg, bb};
    const std::array<int, 3> above_after = {ar, ag, ab};
    const std::array<int, 3> beacon_color =
        palette_rgb(inside->query_team_color());
    ASSERT_NE(above_before, beacon_color)
        << "setup: the marker differs from the beacon colour";

    EXPECT_EQ(beacon_color, blip_rgb_at(r, 8, 30))
        << "an in-window beacon paints its target's centre";
    EXPECT_EQ(above_before, above_after)
        << "a beacon outside the radar window must not paint outside it";
}

// A pulse centered on any radar edge still visits all eight neighboring
// offsets. The viewport's right/bottom endpoints are exclusive, just like
// radar::on_screen; none of those neighbors may bleed into the one-pixel
// perimeter outside the minimap. Four corner landmarks exercise all edges at
// once, and sixteen draws prove the clip under every pulse size/colour phase.
TEST_F(RadarMore, ping_landmarks_clip_to_all_four_radar_edges)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    const int soccer_family =
        og::families::resolve_family_string_id(Order::FX, "modes:ball");
    ASSERT_GE(soccer_family, 0);
    const EffectFamilyDescriptor* soccer_d =
        get_effect_family_descriptor(soccer_family);
    ASSERT_NE(nullptr, soccer_d);
    ASSERT_TRUE(soccer_d->radar.landmark);
    ASSERT_TRUE(soccer_d->radar.ping);
    ASSERT_EQ(COLOR_WHITE, soccer_d->radar.color);
    ASSERT_EQ(0, soccer_d->radar.jitter);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_GT(r.xview, 1);
    ASSERT_GT(r.yview, 1);
    ASSERT_GT(r.xloc, 0);
    ASSERT_GT(r.yloc, 0);
    ASSERT_LT(r.xloc + r.xview,
              og::runtime::current_session->myscreen_->canvas_w());
    ASSERT_LT(r.yloc + r.yview,
              og::runtime::current_session->myscreen_->canvas_h());

    const std::array<std::array<int, 2>, 4> corners = {{
        {0, 0},
        {r.xview - 1, 0},
        {0, r.yview - 1},
        {r.xview - 1, r.yview - 1},
    }};
    for (const auto& corner : corners)
    {
        walker* ball = d.add_ob(Order::FX, soccer_family);
        ASSERT_NE(nullptr, ball);
        ball->setxy(static_cast<short>(corner[0] * GRID_SIZE),
                    static_cast<short>(corner[1] * GRID_SIZE));
    }

    std::array<std::array<int, 3>, 4> expected_colors{};
    for (std::size_t phase = 0; phase < expected_colors.size(); ++phase)
        expected_colors[phase] =
            palette_rgb(soccer_d->radar.color + static_cast<int>(phase));
    const std::array<int, 3> black = palette_rgb(PURE_BLACK);
    std::array<int, 4> color_frames{};
    counter.calls = 0;
    for (int frame = 0; frame < 16; ++frame)
    {
        // Re-arm the complete outside ring. The terrain blit is clipped to
        // [0,xview) x [0,yview), so only an escaping pulse can alter it.
        for (int gx = -1; gx <= r.xview; ++gx)
        {
            og::runtime::current_session->myscreen_->pointb(
                r.xloc + gx, r.yloc - 1, PURE_BLACK);
            og::runtime::current_session->myscreen_->pointb(
                r.xloc + gx, r.yloc + r.yview, PURE_BLACK);
        }
        for (int gy = 0; gy < r.yview; ++gy)
        {
            og::runtime::current_session->myscreen_->pointb(
                r.xloc - 1, r.yloc + gy, PURE_BLACK);
            og::runtime::current_session->myscreen_->pointb(
                r.xloc + r.xview, r.yloc + gy, PURE_BLACK);
        }

        ASSERT_EQ(1, r.draw(&d));
        const std::array<int, 3> center =
            blip_rgb_at(r, corners[0][0], corners[0][1]);
        const auto phase =
            std::find(expected_colors.begin(), expected_colors.end(), center);
        ASSERT_NE(expected_colors.end(), phase) << "frame " << frame;
        color_frames[static_cast<std::size_t>(
            std::distance(expected_colors.begin(), phase))]++;
        for (const auto& corner : corners)
            EXPECT_EQ(center, blip_rgb_at(r, corner[0], corner[1]))
                << "frame " << frame << " corner (" << corner[0] << ", "
                << corner[1] << ")";

        for (int gx = -1; gx <= r.xview; ++gx)
        {
            EXPECT_EQ(black, blip_rgb_at(r, gx, -1))
                << "frame " << frame << " top outside x=" << gx;
            EXPECT_EQ(black, blip_rgb_at(r, gx, r.yview))
                << "frame " << frame << " bottom outside x=" << gx;
        }
        for (int gy = 0; gy < r.yview; ++gy)
        {
            EXPECT_EQ(black, blip_rgb_at(r, -1, gy))
                << "frame " << frame << " left outside y=" << gy;
            EXPECT_EQ(black, blip_rgb_at(r, r.xview, gy))
                << "frame " << frame << " right outside y=" << gy;
        }
    }

    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";
    for (int count : color_frames)
        EXPECT_EQ(4, count);

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// Soccer publishes the SAME acting ball through both presentation channels:
// an oblist FX landmark and scripted beacon 0. The landmark is public even
// while invisible to this opposing radar; the beacon must not overwrite its
// descriptor-coloured pulse with a second centre dot.
TEST_F(RadarMore, active_soccer_beacon_deduplicates_its_public_ball_landmark)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    const int soccer_family =
        og::families::resolve_family_string_id(Order::FX, "modes:ball");
    const int quiet_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bball");
    ASSERT_GE(soccer_family, 0);
    ASSERT_GE(quiet_family, 0);
    const EffectFamilyDescriptor* soccer_d =
        get_effect_family_descriptor(soccer_family);
    ASSERT_NE(nullptr, soccer_d);
    ASSERT_TRUE(soccer_d->radar.landmark);
    ASSERT_TRUE(soccer_d->radar.ping);
    ASSERT_EQ(COLOR_WHITE, soccer_d->radar.color);
    ASSERT_EQ(0, soccer_d->radar.jitter);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* ball = d.add_ob(Order::FX, soccer_family);
    walker* quiet = d.add_ob(Order::FX, quiet_family);
    ASSERT_NE(nullptr, ball);
    ASSERT_NE(nullptr, quiet);
    constexpr int ball_gx = 10;
    constexpr int ball_gy = 10;
    constexpr int quiet_gx = 20;
    constexpr int quiet_gy = 10;
    ball->setxy(GRID_SIZE * ball_gx, GRID_SIZE * ball_gy);
    ball->set_team_num(1);
    ball->set_invisibility_left(120);
    quiet->setxy(GRID_SIZE * quiet_gx, GRID_SIZE * quiet_gy);

    d.world().type |= GameWorld::TYPE_SCRIPTED;
    d.world().mode.active = true;
    d.world().mode.beacons[0].entity_id =
        static_cast<std::int32_t>(ball->entity_id());
    // Omitted Lua team argument: the legacy beacon path would use the
    // invisible ball's team colour and make the duplicate centre visible.
    d.world().mode.beacons[0].team = 255;

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr; // default radar team 0 opposes the invisible ball
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    const std::array<int, 3> background = blip_rgb_at(r, 30, 20);
    const std::array<int, 3> center = blip_rgb_at(r, ball_gx, ball_gy);
    std::array<std::array<int, 3>, 4> expected_colors{};
    for (std::size_t phase = 0; phase < expected_colors.size(); ++phase)
        expected_colors[phase] =
            palette_rgb(soccer_d->radar.color + static_cast<int>(phase));
    const auto phase =
        std::find(expected_colors.begin(), expected_colors.end(), center);
    ASSERT_NE(expected_colors.end(), phase);

    int painted = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const std::array<int, 3> pixel =
                blip_rgb_at(r, ball_gx + dx, ball_gy + dy);
            if (pixel != background)
            {
                painted++;
                EXPECT_EQ(center, pixel)
                    << "a duplicate beacon must not recolour the centre";
            }
        }
    const int expected_painted =
        std::distance(expected_colors.begin(), phase) < 2 ? 5 : 9;
    EXPECT_EQ(expected_painted, painted)
        << "one descriptor pulse must paint its exact phase shape";
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
            EXPECT_EQ(background,
                      blip_rgb_at(r, quiet_gx + dx, quiet_gy + dy));
    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";

    // Mutation tooth for the dedupe itself: two identical jitter-0 pulses
    // leave the same final pixels and consume no RNG, so that production
    // contract alone cannot distinguish one paint from two. Temporarily give
    // this descriptor a one-value jitter span. The oblist landmark must make
    // exactly one draw; removing beacon_target_drawn makes the matching beacon
    // draw again and raises this count to two. The scoped guard restores the
    // mounted registry even when an ASSERT aborts this block.
    const EffectFamilyDescriptor saved_soccer = *soccer_d;
    {
        ScopedEffectDescriptorRestore restore(soccer_family, saved_soccer);
        EffectFamilyDescriptor jittered_soccer = saved_soccer;
        jittered_soccer.radar.jitter = 1;
        ASSERT_TRUE(
            set_effect_family_descriptor(soccer_family, jittered_soccer));
        counter.calls = 0;
        counter.last_max = 0;
        ASSERT_EQ(1, r.draw(&d));
        EXPECT_EQ(1, counter.calls)
            << "the exact scripted beacon target must not repaint its "
               "oblist landmark";
        EXPECT_EQ(1u, counter.last_max);
    }
    const EffectFamilyDescriptor* restored_soccer =
        get_effect_family_descriptor(soccer_family);
    ASSERT_NE(nullptr, restored_soccer);
    EXPECT_EQ(saved_soccer.radar.jitter, restored_soccer->radar.jitter);
    EXPECT_EQ(saved_soccer.radar.color, restored_soccer->radar.color);
    EXPECT_EQ(saved_soccer.radar.landmark, restored_soccer->radar.landmark);
    EXPECT_EQ(saved_soccer.radar.ping, restored_soccer->radar.ping);

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// Basketball's drawn entity rises by fake z, while beacon 0 intentionally
// follows its fxlist shadow at the true ground spot. At a 40-pixel apex the
// radar must show exactly one yellow descriptor pulse at the shadow and
// leave the lifted, non-landmark ball position untouched.
TEST_F(RadarMore, active_basketball_beacon_pulses_only_at_the_ground_shadow)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    const int basketball_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bball");
    const int shadow_family =
        og::families::resolve_family_string_id(Order::FX, "modes:bshadow");
    ASSERT_GE(basketball_family, 0);
    ASSERT_GE(shadow_family, 0);
    const EffectFamilyDescriptor* basketball_d =
        get_effect_family_descriptor(basketball_family);
    const EffectFamilyDescriptor* shadow_d =
        get_effect_family_descriptor(shadow_family);
    ASSERT_NE(nullptr, basketball_d);
    ASSERT_NE(nullptr, shadow_d);
    ASSERT_FALSE(basketball_d->radar.landmark);
    ASSERT_FALSE(basketball_d->radar.ping);
    ASSERT_TRUE(shadow_d->radar.landmark);
    ASSERT_TRUE(shadow_d->radar.ping);
    ASSERT_EQ(COLOR_YELLOW, shadow_d->radar.color);
    ASSERT_EQ(0, shadow_d->radar.jitter);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* ball = d.add_ob(Order::FX, basketball_family);
    walker* shadow = d.add_fx_ob(Order::FX, shadow_family);
    ASSERT_NE(nullptr, ball);
    ASSERT_NE(nullptr, shadow);
    // These are the real sync_render offsets for ground center (214,214)
    // and z=40: both 12x12 sprites subtract their 6-pixel half-size.
    ball->setxy(208, 168);
    shadow->setxy(208, 208);
    const int lifted_gx = (ball->xpos() + 1) / GRID_SIZE;
    const int lifted_gy = (ball->ypos() + 1) / GRID_SIZE;
    const int ground_gx = (shadow->xpos() + 1) / GRID_SIZE;
    const int ground_gy = (shadow->ypos() + 1) / GRID_SIZE;
    ASSERT_GE(std::abs(ground_gy - lifted_gy), 3)
        << "the pulse neighborhoods must not overlap";

    d.world().type |= GameWorld::TYPE_SCRIPTED;
    d.world().mode.active = true;
    d.world().mode.beacons[0].entity_id =
        static_cast<std::int32_t>(shadow->entity_id());
    d.world().mode.beacons[0].team = 255;

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    const std::array<int, 3> background = blip_rgb_at(r, 30, 20);
    const std::array<int, 3> center = blip_rgb_at(r, ground_gx, ground_gy);
    std::array<std::array<int, 3>, 4> expected_colors{};
    for (std::size_t phase = 0; phase < expected_colors.size(); ++phase)
        expected_colors[phase] =
            palette_rgb(shadow_d->radar.color + static_cast<int>(phase));
    const auto phase =
        std::find(expected_colors.begin(), expected_colors.end(), center);
    ASSERT_NE(expected_colors.end(), phase);

    int painted = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const std::array<int, 3> pixel =
                blip_rgb_at(r, ground_gx + dx, ground_gy + dy);
            if (pixel != background)
            {
                painted++;
                EXPECT_EQ(center, pixel);
            }
        }
    const int expected_painted =
        std::distance(expected_colors.begin(), phase) < 2 ? 5 : 9;
    EXPECT_EQ(expected_painted, painted)
        << "the ground proxy must paint its exact phase shape";
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
            EXPECT_EQ(background,
                      blip_rgb_at(r, lifted_gx + dx, lifted_gy + dy))
                << "the fake-z ball itself is quiet on radar";
    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";

    // The shadow now publishes through both the fxlist descriptor and beacon
    // channels. A one-value jitter span makes duplicate painting observable:
    // the descriptor must roll once, then reserve its matching beacon slot.
    const EffectFamilyDescriptor saved_shadow = *shadow_d;
    {
        ScopedEffectDescriptorRestore restore(shadow_family, saved_shadow);
        EffectFamilyDescriptor jittered_shadow = saved_shadow;
        jittered_shadow.radar.jitter = 1;
        ASSERT_TRUE(
            set_effect_family_descriptor(shadow_family, jittered_shadow));
        counter.calls = 0;
        counter.last_max = 0;
        ASSERT_EQ(1, r.draw(&d));
        EXPECT_EQ(1, counter.calls)
            << "the beacon must not repaint its fxlist landmark";
        EXPECT_EQ(1u, counter.last_max);
    }

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

TEST_F(RadarMore, treasure_blips_and_rng_draws_come_from_the_descriptor)
{
    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1); // bakes COLOR_WHITE everywhere

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_team_num(0);
    control->set_view_all(1); // treasure sight: loot blips are gated on this

    struct Placed { walker* ob; int gx; int gy; };
    auto place = [&](std::int32_t family, int gx, int gy) {
        walker* ob = d.add_fx_ob(Order::Treasure, family);
        EXPECT_NE(nullptr, ob) << "family " << family;
        if (ob != nullptr) {
            ob->setxy(GRID_SIZE * gx, GRID_SIZE * gy);
            ob->set_dead(0);
        }
        return Placed{ob, gx, gy};
    };
    const Placed gold = place(FAMILY_GOLD_BAR, 6, 6);
    const Placed exit_ob = place(FAMILY_EXIT, 8, 8);
    const Placed gem = place(FAMILY_LIFE_GEM, 10, 10);
    ASSERT_NE(nullptr, gold.ob);
    ASSERT_NE(nullptr, exit_ob.ob);
    ASSERT_NE(nullptr, gem.ob);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_EQ(0, r.radarx);
    ASSERT_EQ(0, r.radary);

    // --- with treasure sight ------------------------------------------
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(3, counter.calls)
        << "one flicker roll for the followed control, one for the gold bar "
           "(jitter 5), one for the exit (jitter 7) — the life gem has no "
           "colour and must roll nothing";
    EXPECT_EQ(COLOR_YELLOW, blip_index_at(r, gold.gx, gold.gy))
        << "gold bar blips at its descriptor colour";
    EXPECT_EQ(COLOR_CYAN, blip_index_at(r, exit_ob.gx, exit_ob.gy))
        << "exit blips at its descriptor colour";
    // The baked-terrain reference: an empty cell of the same snow fill. (The
    // palette holds several identical whites, so compare against what the
    // radar actually painted rather than the COLOR_WHITE index.)
    const int bare_terrain = blip_index_at(r, 20, 20);
    EXPECT_EQ(bare_terrain, blip_index_at(r, gem.gx, gem.gy))
        << "a colourless family leaves the baked terrain alone";

    // --- without treasure sight ---------------------------------------
    control->set_view_all(0);
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(2, counter.calls)
        << "the loot roll disappears with treasure sight; the exit still "
           "flickers because navigation markers ignore view_all";
    EXPECT_EQ(bare_terrain, blip_index_at(r, gold.gx, gold.gy))
        << "loot needs treasure sight";
    EXPECT_EQ(COLOR_CYAN, blip_index_at(r, exit_ob.gx, exit_ob.gy))
        << "the exit is a landmark every player sees";

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// Patch a descriptor the way a class-pack install does and the blip follows:
// the engine has no idea the speed potion "should" light up the minimap — the
// core pack simply ships it colourless.
TEST_F(RadarMore, a_pack_can_give_any_treasure_family_a_radar_blip)
{
    const TreasureFamilyDescriptor* original =
        get_treasure_family_descriptor(FAMILY_SPEED_POTION);
    ASSERT_NE(nullptr, original);
    const TreasureFamilyDescriptor saved = *original;
    ASSERT_EQ(og::kRadarColorNone, saved.radar.color)
        << "the core speed potion draws no blip";

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; y++)
        for (int x = 0; x < d.world().grid.w; x++)
            set_tile(d, x, y, PIX_SNOW1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->setxy(GRID_SIZE * 2, GRID_SIZE * 2);
    control->set_view_all(1);
    walker* potion = d.add_fx_ob(Order::Treasure, FAMILY_SPEED_POTION);
    ASSERT_NE(nullptr, potion);
    potion->setxy(GRID_SIZE * 7, GRID_SIZE * 7);
    potion->set_dead(0);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    const int unblipped = blip_index_at(r, 7, 7);
    const int bare_terrain = blip_index_at(r, 20, 20);
    const int calls_before = counter.calls;

    TreasureFamilyDescriptor patched = saved;
    patched.radar = og::RadarBlip{COLOR_PURPLE, 0}; // static: rolls nothing
    ASSERT_TRUE(set_treasure_family_descriptor(FAMILY_SPEED_POTION, patched));
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));
    const int blipped = blip_index_at(r, 7, 7);
    const int calls_after = counter.calls;
    ASSERT_TRUE(set_treasure_family_descriptor(FAMILY_SPEED_POTION, saved));

    vs->control = saved_control;
    vs->radarstart = saved_radarstart;

    EXPECT_EQ(bare_terrain, unblipped) << "core speed potion: no blip";
    EXPECT_EQ(COLOR_PURPLE, blipped) << "the pack's colour, straight through";
    EXPECT_EQ(calls_before, calls_after)
        << "jitter 0 must not add an rng draw";
}

// The control blip is the only 2x2 blip on the minimap, and the three special
// arms exist so it stays INSIDE the radar box when the player walks into the
// map's right column or bottom row. If the wrong arm ran, the second pixel of
// the pair would be painted past the box border, over the HUD next to it.
//
// The exact bottom-right CORNER, where both of those arms apply at once, has
// its own case below (control_blip_stays_inside_the_box_at_the_bottom_right_corner).
TEST_F(RadarMore, control_blip_stays_inside_the_box_at_the_right_column_and_bottom_row)
{
    FixedRandom fixed_rng(200); // the control blip's rng(256) colour
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    ASSERT_EQ(40, d.world().grid.w);
    ASSERT_EQ(60, d.world().grid.h);
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->set_team_num(0);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_EQ(40, r.xview) << "the radar box is the whole map width here";
    ASSERT_EQ(44, r.yview);

    const std::array<int, 3> blip = palette_rgb(200);
    const std::array<int, 3> cleared = palette_rgb(0);

    // Right column: the map's last column, halfway down.
    control->setxy(GRID_SIZE * 39, GRID_SIZE * 30);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    ASSERT_EQ(0, r.radarx);
    const int right_gy = r.radary + 22;
    const std::array<int, 3> terrain = blip_rgb_at(r, 10, 10);
    ASSERT_NE(terrain, blip);
    ASSERT_NE(terrain, cleared) << "the baked terrain must be visible";
    EXPECT_EQ(blip, blip_rgb_at(r, 38, right_gy));
    EXPECT_EQ(blip, blip_rgb_at(r, 39, right_gy));
    EXPECT_EQ(blip, blip_rgb_at(r, 38, right_gy + 1));
    EXPECT_EQ(blip, blip_rgb_at(r, 39, right_gy + 1));
    EXPECT_EQ(terrain, blip_rgb_at(r, 37, right_gy))
        << "the pair must be exactly two cells wide";
    EXPECT_EQ(cleared, blip_rgb_at(r, 40, right_gy))
        << "nothing may be painted past the box's right border";
    EXPECT_EQ(cleared, blip_rgb_at(r, 40, right_gy + 1));

    // Bottom row: the map's last row, well inside the columns.
    control->setxy(GRID_SIZE * 20, GRID_SIZE * 59);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    ASSERT_EQ(16, r.radary) << "the radar is scrolled to the map's bottom";
    EXPECT_EQ(blip, blip_rgb_at(r, 20, 59));
    EXPECT_EQ(blip, blip_rgb_at(r, 21, 59));
    EXPECT_EQ(blip, blip_rgb_at(r, 20, 58));
    EXPECT_EQ(blip, blip_rgb_at(r, 21, 58));
    EXPECT_EQ(terrain, blip_rgb_at(r, 20, 57))
        << "the pair must be exactly two cells tall";
    EXPECT_EQ(cleared, blip_rgb_at(r, 20, 60))
        << "nothing may be painted past the box's bottom border";
    EXPECT_EQ(cleared, blip_rgb_at(r, 21, 60));

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// P2: the exact bottom-right CORNER — the one cell where the right-column arm
// and the bottom-row arm both apply. The pair must go up-and-left; a blip
// pixel on row yloc+yview is outside the box, on the HUD below it.
TEST_F(RadarMore, control_blip_stays_inside_the_box_at_the_bottom_right_corner)
{
    FixedRandom fixed_rng(200); // the control blip's rng(256) colour
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    ASSERT_EQ(40, d.world().grid.w);
    ASSERT_EQ(60, d.world().grid.h);
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* control = d.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    control->set_team_num(0);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = control;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    ASSERT_EQ(40, r.xview);
    ASSERT_EQ(44, r.yview);

    const std::array<int, 3> blip = palette_rgb(200);
    const std::array<int, 3> cleared = palette_rgb(0);

    control->setxy(GRID_SIZE * 39, GRID_SIZE * 59); // the map's last cell
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    ASSERT_EQ(0, r.radarx) << "scrolled hard right";
    ASSERT_EQ(16, r.radary) << "scrolled hard down";
    // Sampled inside the scrolled window (grid rows 16..59 are the visible
    // ones once the radar is scrolled hard down).
    const std::array<int, 3> terrain = blip_rgb_at(r, 10, 30);
    ASSERT_NE(terrain, blip);
    ASSERT_NE(terrain, cleared) << "the baked terrain must be visible";

    // The pair goes UP from the last row, and LEFT from the last column.
    EXPECT_EQ(blip, blip_rgb_at(r, 38, 58));
    EXPECT_EQ(blip, blip_rgb_at(r, 39, 58));
    EXPECT_EQ(blip, blip_rgb_at(r, 38, 59));
    EXPECT_EQ(blip, blip_rgb_at(r, 39, 59));
    // Nothing past the box's bottom border, and nothing past its right one.
    EXPECT_EQ(cleared, blip_rgb_at(r, 38, 60))
        << "the corner blip must not paint below the box";
    EXPECT_EQ(cleared, blip_rgb_at(r, 39, 60));
    EXPECT_EQ(cleared, blip_rgb_at(r, 40, 59));
    EXPECT_EQ(terrain, blip_rgb_at(r, 37, 59)) << "exactly two cells wide";
    EXPECT_EQ(terrain, blip_rgb_at(r, 38, 57)) << "exactly two cells tall";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// A viewscreen's control pointer outlives the level it came from (level
// transitions rebuild every list). Drawing the radar through a dangling
// control would read freed memory, so the radar drops a control that is no
// longer in THIS level's lists — and must not drop one that is, whichever
// list it lives in.
TEST_F(RadarMore, radar_drops_a_control_from_another_level_and_keeps_live_ones)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);
    walker* const live_ob = d.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* const live_fx = d.add_fx_ob(Order::FX, FAMILY_FLASH);
    walker* const live_weapon = d.add_weap_ob(Order::Weapon, FAMILY_ARROW);
    ASSERT_NE(nullptr, live_ob);
    ASSERT_NE(nullptr, live_fx);
    ASSERT_NE(nullptr, live_weapon);
    for (walker* w : {live_ob, live_fx, live_weapon})
        w->setxy(GRID_SIZE * 5, GRID_SIZE * 5);

    // A different level, with its own lists.
    LevelRuntimeData other(1);
    other.create_new_grid();
    walker* const stale = other.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, stale);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    vs->control = stale;
    EXPECT_EQ(1, r.draw(&d)) << "the radar still draws without a control";
    EXPECT_EQ(nullptr, vs->control)
        << "a control from another level must be dropped";

    // The positive arms: each of the three live lists keeps its control.
    vs->control = live_ob;
    EXPECT_EQ(1, r.draw(&d));
    EXPECT_EQ(live_ob, vs->control);
    vs->control = live_fx;
    EXPECT_EQ(1, r.draw(&d));
    EXPECT_EQ(live_fx, vs->control) << "an fxlist control is live";
    vs->control = live_weapon;
    EXPECT_EQ(1, r.draw(&d));
    EXPECT_EQ(live_weapon, vs->control) << "a weaplist control is live";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// Tiles this build has no radar colour for (a level authored against another
// tile set, or a corrupt grid byte) must bake BLACK, not whatever the previous
// bake left in that cell — otherwise an unknown tile reads as a wall, a tree,
// or water depending on what the player looked at last.
TEST_F(RadarMore, unknown_tile_ids_bake_black_beside_a_known_tile)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    // Known tile everywhere first, so the bake has a non-black value to
    // overwrite in the cells that go unknown.
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);
    // PIX ids stop at 150; 200..209 name tiles this build does not have.
    for (int i = 0; i < 10; ++i)
        set_tile(d, i, 0, static_cast<unsigned char>(200 + i));

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));

    const std::array<int, 3> known = blip_rgb_at(r, 20, 5);
    const std::array<int, 3> black = palette_rgb(0);
    ASSERT_NE(known, black) << "PIX_COBBLE_1 has a radar colour";
    for (int i = 0; i < 10; ++i)
        EXPECT_EQ(black, blip_rgb_at(r, i, 0))
            << "unknown tile id " << (200 + i) << " must bake black";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// A delayed spawn is not in the world yet. Blipping it would show the player
// exactly where an ambush is about to appear, seconds before it does.
TEST_F(RadarMore, dormant_walkers_do_not_blip_until_they_wake)
{
    FixedRandom fixed_rng(1);
    GameContext c;
    c.rng = &fixed_rng;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* const ambush = d.add_ob(Order::Living, FAMILY_ORC);
    ASSERT_NE(nullptr, ambush);
    ambush->setxy(GRID_SIZE * 12, GRID_SIZE * 8);
    ambush->set_team_num(2);
    ambush->set_dormant(true);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    const std::array<int, 3> terrain = blip_rgb_at(r, 20, 20);
    EXPECT_EQ(terrain, blip_rgb_at(r, 12, 8))
        << "a dormant walker must leave the terrain colour alone";

    ambush->set_dormant(false);
    og::runtime::current_session->myscreen_->clearbuffer();
    ASSERT_EQ(1, r.draw(&d));
    EXPECT_EQ(palette_rgb(ambush->query_team_color()), blip_rgb_at(r, 12, 8))
        << "the same walker blips in its team colour once awake";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}

// Two single-dot rules in the object-list pass that the fxlist tests above do
// not reach, because these entities live in the OBJECT list:
//   * the two treasure families levels park there (a life gem, a level exit)
//     blip a fixed COLOR_FIRE, not their descriptor colour — an "is this worth
//     a dot" rule with no colour to read;
//   * a declared landmark whose descriptor does NOT ask to pulse paints
//     exactly ONE cell, so a quiet objective marker cannot be mistaken for a
//     pinged one.
TEST_F(RadarMore, oblist_treasures_burn_and_a_quiet_landmark_paints_one_dot)
{
    og::test::ScopedCampaignMountState mount_restore;
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    const int ball_family =
        og::families::resolve_family_string_id(Order::FX, "modes:ball");
    ASSERT_GE(ball_family, 0);
    const EffectFamilyDescriptor* ball_d =
        get_effect_family_descriptor(ball_family);
    ASSERT_NE(nullptr, ball_d);
    ASSERT_TRUE(ball_d->radar.landmark);
    ASSERT_TRUE(ball_d->radar.ping) << "the shipped ball pulses";
    ASSERT_EQ(COLOR_WHITE, ball_d->radar.color);
    ASSERT_EQ(0, ball_d->radar.jitter);

    CountingRandom counter;
    GameContext c;
    c.rng = &counter;
    GlobalContextGuard guard(&c);

    LevelRuntimeData d(1);
    d.create_new_grid();
    for (int y = 0; y < d.world().grid.h; ++y)
        for (int x = 0; x < d.world().grid.w; ++x)
            set_tile(d, x, y, PIX_COBBLE_1);

    walker* const gem = d.add_ob(Order::Treasure, FAMILY_LIFE_GEM);
    walker* const exit_marker = d.add_ob(Order::Treasure, FAMILY_EXIT);
    ASSERT_NE(nullptr, gem);
    ASSERT_NE(nullptr, exit_marker);
    gem->setxy(GRID_SIZE * 6, GRID_SIZE * 6);
    exit_marker->setxy(GRID_SIZE * 10, GRID_SIZE * 6);

    viewscreen* vs = og::runtime::current_session->myscreen_->viewob[0].get();
    ASSERT_NE(nullptr, vs);
    walker* const saved_control = vs->control;
    const short saved_radarstart = vs->radarstart;
    vs->control = nullptr;
    vs->radarstart = 1;

    radar r(vs, og::runtime::current_session->myscreen_, 0);
    r.start(&d);

    // A ball placed in the object list, with its pulse turned off by the
    // pack author — the quiet-landmark shape.
    const EffectFamilyDescriptor saved_ball = *ball_d;
    ScopedEffectDescriptorRestore ball_restore(ball_family, saved_ball);
    EffectFamilyDescriptor quiet_ball = saved_ball;
    quiet_ball.radar.ping = false;
    ASSERT_TRUE(set_effect_family_descriptor(ball_family, quiet_ball));
    walker* const landmark = d.add_ob(Order::FX, ball_family);
    ASSERT_NE(nullptr, landmark);
    landmark->setxy(GRID_SIZE * 20, GRID_SIZE * 20);

    og::runtime::current_session->myscreen_->clearbuffer();
    counter.calls = 0;
    ASSERT_EQ(1, r.draw(&d));

    const std::array<int, 3> terrain = blip_rgb_at(r, 30, 30);
    const std::array<int, 3> fire = palette_rgb(COLOR_FIRE);
    ASSERT_NE(terrain, fire);
    EXPECT_EQ(fire, blip_rgb_at(r, 6, 6)) << "a life gem in the object list";
    EXPECT_EQ(fire, blip_rgb_at(r, 10, 6)) << "a level exit in the object list";
    EXPECT_EQ(terrain, blip_rgb_at(r, 7, 6))
        << "each treasure is a single cell";

    const std::array<int, 3> white = palette_rgb(COLOR_WHITE);
    ASSERT_NE(terrain, white);
    int painted = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            const std::array<int, 3> pixel = blip_rgb_at(r, 20 + dx, 20 + dy);
            if (pixel != terrain)
            {
                painted++;
                EXPECT_EQ(white, pixel);
            }
        }
    EXPECT_EQ(1, painted) << "a landmark that does not ping paints one dot";
    EXPECT_EQ(0, counter.calls) << "jitter 0 must not touch the game RNG";

    og::runtime::current_session->myscreen_->clearbuffer();
    vs->control = saved_control;
    vs->radarstart = saved_radarstart;
}
