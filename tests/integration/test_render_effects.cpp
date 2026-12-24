// Render-pass tests for the FX pre-pass: ground shadows under living units /
// weapons-in-flight and glass reflections on the camera's level
// (draw_walker_shadow / draw_walker_reflection wired into
// draw_floor_entities). Effects OFF must render byte-identically, so every test
// compares an off-run against an on-run of the same scene. The levels of a
// mission's stack are drawn as planes; the tests that need several build one
// over the session world (stack_stories).
#include <openglad/interface/render/walker_draw.h>
#include <openglad/interface/render/radar.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/platform/sai2x.h>
#include <openglad/interface/render/draw_planes.h>
#include <openglad/interface/render/effects.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/families/family_string_ids.h>
#include <openglad/gameplay/kit_marker_role.h>
#include <openglad/gameplay/pathfinding_grid.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/world_snapshot.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/screen.h>
#include <openglad/resources/gparser.h>
#include <openglad/core/colors.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/pixdefs.h>
#include <openglad/core/terrain_types.h>
#include <openglad/core/runtime_trace.h>
#include <openglad/core/test_trace.h>
#include <openglad/interface/input.h>
#include <openglad/interface/game_context.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/game_loop_state.h>
#include <openglad/gameplay/game_client.h>
#include <openglad/gameplay/game_server.h>
#include <openglad/gameplay/net_constants.h>
#include <openglad/gameplay/net_transport.h>
#include <openglad/gameplay/net_transport_inprocess.h>
#include <openglad/platform/game_loop.h>
#include <openglad/platform/game_session.h>
#include <openglad/platform/local_transport_shadow.h>
#include <gtest/gtest.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_game_world_fixture.h"
#include "test_live_game.h"

extern cfg_store cfg;

// The GRAPHICS FX click handler (button.cpp), driven directly for the live
// cyclemode pin.
Sint32 toggle_color_cycling();

// Level-start settings apply (glad_gameplay.cpp), driven directly: glad_init
// calls exactly this to derive screen::cyclemode from cfg.
void apply_level_start_global_settings(screen& game_screen);

short new_score_panel(screen* scr, short do_it);

namespace
{

screen* scr()
{
    return og::runtime::current_session->myscreen_;
}

viewscreen* view0()
{
    return scr()->viewob[0].get();
}

// Save/restore the effect keys this pass reads, plus the ones whose defaults
// (now on) would otherwise leak into the scene under test. Missing keys
// restore to their production defaults (gparser load_settings).
class EffectsCfgGuard
{
public:
    EffectsCfgGuard()
    {
        for (const auto& [key, fallback] : kKeys)
        {
            (void)fallback;
            saved_.emplace_back(key, cfg.get_setting("effects", key));
        }
    }
    ~EffectsCfgGuard()
    {
        for (size_t i = 0; i < saved_.size(); i++)
            cfg.apply_setting("effects", saved_[i].first,
                              saved_[i].second.empty() ? kKeys[i].second
                                                       : saved_[i].second);
    }
    EffectsCfgGuard(const EffectsCfgGuard&) = delete;
    EffectsCfgGuard& operator=(const EffectsCfgGuard&) = delete;

private:
    static constexpr std::pair<const char*, const char*> kKeys[] = {
        {"shadows", "on"},        {"reflections", "on"}, {"weather", "on"},
        {"attack_lunge", "on"},   {"hit_recoil", "off"}, {"ripples", "on"},
        {"trails", "on"},         {"dust", "on"},        {"fire_glow", "on"},
        {"depth_fx", "fog"},      {"screen_shake", "on"},
        {"floor_glide", "on"},
        {"mini_hp_bar", "on"},    {"hit_flash", "on"},
        {"hit_anim", "on"},       {"damage_numbers", "off"},
        {"heal_numbers", "on"},
        // The one key whose identity state is ON (palette cycling has run
        // since the screen constructor) — see the color-cycling pins.
        {"color_cycling", "on"},
    };
    std::vector<std::pair<std::string, std::string>> saved_;
};

void prepare_world()
{
    GameWorld& world = scr()->world();
    world.create_new_grid();
    world.delete_objects();
    world.mysmoother.set_target(world.grid);
}

// The session world's own id while a test stack stands (stack_stories).
std::optional<int> g_story_saved_id;

void restore_world(viewscreen* vs)
{
    vs->control = nullptr;
    // Dropping the objects drops the mission, and with it a test stack's
    // levels; the session world takes its own id and links back.
    scr()->world().delete_objects();
    if (g_story_saved_id.has_value())
    {
        scr()->world().id = *g_story_saved_id;
        scr()->world().above_link = GameWorld::StackLink{};
        g_story_saved_id.reset();
    }
    // The screen-owned damage-number cache outlives the world it was drawn
    // from; against an empty world the product's own prune drops every
    // owner, so the next scene's id-1 walker inherits nothing.
    scr()->damage_number_render_context().prune_dead_owners(scr()->world());
    scr()->world().set_weather(WeatherKind::None);
}

class RenderSceneGuard
{
public:
    explicit RenderSceneGuard(viewscreen* view)
        : view_(view)
        , saved_tick_(scr()->world().tick_count_)
    {
    }

    ~RenderSceneGuard()
    {
        restore_world(view_);
        scr()->world().tick_count_ = saved_tick_;
    }

    RenderSceneGuard(const RenderSceneGuard&) = delete;
    RenderSceneGuard& operator=(const RenderSceneGuard&) = delete;

private:
    viewscreen* view_ = nullptr;
    std::uint32_t saved_tick_ = 0u;
};

bool do_redraw(viewscreen* vs)
{
    return vs->redraw(&scr()->level_runtime_data(), false);
}

int canonical_palette_index(unsigned char color)
{
    int red = 0;
    int green = 0;
    int blue = 0;
    query_palette_reg(color, &red, &green, &blue);
    for (int index = 0; index < 256; ++index)
    {
        int candidate_red = 0;
        int candidate_green = 0;
        int candidate_blue = 0;
        query_palette_reg(static_cast<unsigned char>(index),
                          &candidate_red, &candidate_green, &candidate_blue);
        if (candidate_red == red && candidate_green == green &&
            candidate_blue == blue)
        {
            return index;
        }
    }
    return static_cast<int>(color);
}

struct RGB
{
    Uint8 r = 0, g = 0, b = 0;
};

RGB px(int x, int y)
{
    RGB c;
    scr()->get_pixel(x, y, &c.r, &c.g, &c.b);
    return c;
}

bool same(const RGB& a, const RGB& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

// The blend of PURE_BLACK never raises a channel and strictly lowers any
// channel large enough to lose >= 1 from `c - c*alpha/256`.
bool darkened(const RGB& on, const RGB& off)
{
    return on.r <= off.r && on.g <= off.g && on.b <= off.b &&
        (on.r + on.g + on.b) < (off.r + off.g + off.b);
}

// Ground-plane screen anchor of a walker (no interpolation client active in
// these tests, so worldx/worldy are authoritative): where its shadow anchors.
void ground_anchor(const walker& w, const viewscreen* vs,
                   Sint32& sx, Sint32& sy)
{
    sx = static_cast<Sint32>(w.worldx() - static_cast<float>(vs->topx) +
                             static_cast<float>(vs->xloc));
    sy = static_cast<Sint32>(w.worldy() - static_cast<float>(vs->topy) +
                             static_cast<float>(vs->yloc));
}

// Pick a screen pixel guaranteed to hold shadow, not sprite: target row
// sy+h-t samples source row h-1-2t (nudged +2px x); rows the sprite overlaps
// (t >= 1) qualify only where the sprite pixel on top is transparent.
bool find_shadow_probe(const unsigned char* bmp, int w, int h,
                       int& out_col, int& out_t)
{
    for (int t = 0; t < (h + 1) / 2; t++)
        for (int c = 0; c < w; c++)
        {
            if (!bmp[(h - 1 - 2 * t) * w + c])
                continue;
            if (t > 0)
            {
                const int sprite_col = c + 2; // shadow is nudged +2px
                if (sprite_col < w && bmp[(h - t) * w + sprite_col])
                    continue;
            }
            out_col = c;
            out_t = t;
            return true;
        }
    return false;
}

std::vector<RGB> grab_rect(int x0, int y0, int w, int h)
{
    std::vector<RGB> out;
    out.reserve(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            out.push_back(px(x0 + i, y0 + j));
    return out;
}

bool rects_equal(const std::vector<RGB>& a, const std::vector<RGB>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); i++)
        if (!same(a[i], b[i]))
            return false;
    return true;
}

// ---- Test stacks ----
// A stack over the session world: the session world is its bottom story
// (story 0) and keeps its own grid; story f is a level of the session world's
// mission, the size of the session world's grid, linked over story f - 1 at
// offset 0. A pane of any story draws the stack's levels as planes, the
// camera's plane being its story. restore_world takes the stack down.

// The ids the stories take while a stack stands: the session world is
// kStoryLevelId, story f is kStoryLevelId + f.
inline constexpr short kStoryLevelId = 900;

// Story f of the session world's stack (0 is the session world).
GameWorld& story(int f)
{
    GameWorld& world = scr()->world();
    if (f == 0)
        return world;
    GameWorld* const level = og::mission::level_by_id(world, kStoryLevelId + f);
    EXPECT_NE(nullptr, level) << "story " << f << " stands";
    return level != nullptr ? *level : world;
}

// Stacks stories 1..count-1 over the session world, each filled with `tile`.
void stack_stories(int count, unsigned char tile)
{
    GameWorld& world = scr()->world();
    if (!g_story_saved_id.has_value())
        g_story_saved_id = world.id;
    world.id = kStoryLevelId;
    GameWorld* below = &world;
    for (int f = 1; f < count; ++f)
    {
        auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(f));
        level->clear();
        level->create_new_grid();
        level->id = static_cast<short>(kStoryLevelId + f);
        GameWorld* const added = og::mission::make_root(world).add_level(std::move(level));
        ASSERT_NE(nullptr, added);
        const std::size_t cells = static_cast<std::size_t>(added->grid.w) * added->grid.h;
        std::fill(added->grid.data.get(), added->grid.data.get() + cells, tile);
        added->mysmoother.set_target(added->grid);
        added->below_link = GameWorld::StackLink{static_cast<short>(below->id), 0, 0};
        below->above_link = GameWorld::StackLink{static_cast<short>(added->id), 0, 0};
        below = added;
    }
}

// Fills every cell of story f's grid with `tile`.
void fill_story(int f, unsigned char tile)
{
    PixieData& grid = story(f).grid;
    std::fill(grid.data.get(),
              grid.data.get() + static_cast<std::size_t>(grid.w) * grid.h, tile);
}

// A walker added to story f at (x, y).
walker* add_to_story(int f, Order order, int family, int x, int y)
{
    GameWorld& level = story(f);
    og::mission::LevelScopeInMission in_level(level);
    walker* const w = level.add_ob(order, static_cast<unsigned char>(family));
    if (w != nullptr)
        w->setxy(static_cast<short>(x), static_cast<short>(y));
    return w;
}

// `w` steps to (x, y) in the story that holds it (its own level's
// collision map follows it).
void place_in_story(walker* w, int x, int y)
{
    og::mission::LevelScopeInMission in_level(
        og::mission::level_holding(scr()->world(), w));
    w->setxy(static_cast<short>(x), static_cast<short>(y));
}

// `w` (in an object list) moves to story f, landing on (x, y), and nothing
// tells the display what kind of move it was (take_to_story tells);
// within its own story, a step.
void move_to_story(walker* w, int f, int x, int y)
{
    GameWorld& to = story(f);
    if (&og::mission::level_holding(scr()->world(), w) == &to)
    {
        place_in_story(w, x, y);
        return;
    }
    EXPECT_TRUE(og::mission::move_now(*w, to, static_cast<std::int16_t>(x),
                                      static_cast<std::int16_t>(y)));
}

// `w` moves straight up or down to story f, over or under its spot.
void move_to_story(walker* w, int f)
{
    move_to_story(w, f, w->xpos(), w->ypos());
}

using og::mission::TransferKind;

// The mission's word of a move it applied, its LevelMove event, handed to
// the screen as a tick's events are: `w` took a move of `kind` from the
// mission's level `from_index` to its level `to_index`.
void tell_move(const walker* w, og::mission::TransferKind kind, int from_index, int to_index)
{
    og::sim::Event ev;
    ev.kind = og::sim::EventKind::LevelMove;
    ev.a = w->entity_id();
    ev.b = og::sim::pack_level_move({static_cast<std::uint8_t>(kind),
                                     static_cast<std::uint8_t>(from_index),
                                     static_cast<std::uint8_t>(to_index)});
    ev.level = static_cast<std::uint8_t>(to_index);
    og::sim::SimEventBatch batch;
    batch.events.push_back(ev);
    scr()->dispatch_cosmetic_events(batch);
}

// `w` takes a move of `kind` to story f, landing on (x, y), and the mission
// tells of it, as it does of every move it applies; within its own story,
// a step, and nothing to tell.
void take_to_story(walker* w, og::mission::TransferKind kind, int f, int x, int y)
{
    GameWorld& from = og::mission::level_holding(scr()->world(), w);
    move_to_story(w, f, x, y);
    if (&from != &story(f))
        tell_move(w, kind, og::mission::index_of(from), og::mission::index_of(story(f)));
}

// `w` takes a move of `kind` straight up or down to story f.
void take_to_story(walker* w, og::mission::TransferKind kind, int f)
{
    take_to_story(w, kind, f, w->xpos(), w->ypos());
}

// `w` falls straight down to story f, a level a move, each told as the
// mission tells a fall: a walker falls one level at a time.
void fall_to_story(walker* w, int f)
{
    const int from = og::mission::level_holding(scr()->world(), w).id - kStoryLevelId;
    move_to_story(w, f);
    for (int at = from; at > f; --at)
        tell_move(w, TransferKind::Fall, og::mission::index_of(story(at)),
                  og::mission::index_of(story(at - 1)));
}

struct KeyBindingGuard
{
    int player;
    int key_enum;
    int old_key;

    KeyBindingGuard(int player_, int key_enum_, int new_key)
        : player(player_)
        , key_enum(key_enum_)
        , old_key(og::runtime::current_session->player_keys_[player_][key_enum_])
    {
        og::runtime::current_session->player_keys_[player][key_enum] = new_key;
    }

    ~KeyBindingGuard()
    {
        og::runtime::current_session->player_keys_[player][key_enum] = old_key;
    }
};

// These pixel-level effect tests pin the historical 320x200 layout they were
// authored against. The fixture restores the live aspect-derived canvas after
// every test so no classic geometry leaks onward on non-16:10 displays.
class RenderEffects : public testing::Test
{
protected:
    void SetUp() override
    {
        scr()->set_world_canvas_pinned_classic(true);
        scr()->relayout_views();
        scr()->set_active_canvas(CanvasTarget::World);
    }

    void TearDown() override
    {
        scr()->set_active_canvas(CanvasTarget::UI);
        scr()->set_world_canvas_pinned_classic(false);
        scr()->relayout_views();
    }
};

} // namespace

TEST_F(RenderEffects, shadow_draws_darker_pixel_below_feet)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");

    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_NE(nullptr, w->bmp_data());

    int probe_col = 0, probe_t = 0;
    ASSERT_TRUE(find_shadow_probe(w->bmp_data(), w->sizex(), w->sizey(),
                                  probe_col, probe_t))
        << "soldier sprite must have an opaque shadow-source pixel";

    // OFF: no trace, remember the untouched ground pixel below the feet.
    cfg.apply_setting("effects", "shadows", "off");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "shadows"))
        << "shadows off must not trace";
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int probe_x = sx + 2 + probe_col;
    const int probe_y = sy + w->sizey() - probe_t;
    const RGB off = px(probe_x, probe_y);

    // ON: one shadow drawn, that pixel darkens (black blended over ground).
    cfg.apply_setting("effects", "shadows", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "shadows floor=0 n=1"))
        << "one shadow expected on the camera floor";
    ASSERT_FALSE(trace_contains("effects", "reflections"))
        << "reflections stay off";
    const RGB on = px(probe_x, probe_y);
    ASSERT_TRUE(darkened(on, off))
        << "shadow pixel below the feet must darken (" << int(on.r) << ","
        << int(on.g) << "," << int(on.b) << ") vs (" << int(off.r) << ","
        << int(off.g) << "," << int(off.b) << ")";

    restore_world(vs);
}

TEST_F(RenderEffects, weapon_shadow_stays_at_ground_when_raised_by_worldz)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");

    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;

    // A knife in flight, arcing 12px above its ground spot.
    walker* knife = scr()->world().add_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    knife->setxy(200, 120);
    knife->set_worldz(12.0f);
    ASSERT_NE(nullptr, knife->bmp_data());

    int probe_col = 0, probe_t = 0;
    ASSERT_TRUE(find_shadow_probe(knife->bmp_data(), knife->sizex(),
                                  knife->sizey(), probe_col, probe_t))
        << "knife sprite must have an opaque shadow-source pixel";

    cfg.apply_setting("effects", "shadows", "off");
    ASSERT_TRUE(do_redraw(vs));
    Sint32 kx = 0, ky = 0;
    ground_anchor(*knife, vs, kx, ky);
    // Probe on the GROUND plane: the raised sprite occupies rows above
    // ky + sizey - 1 - worldz, so its shadow row is not the sprite.
    const int probe_x = kx + 2 + probe_col;
    const int probe_y = ky + knife->sizey() - probe_t;
    const RGB off = px(probe_x, probe_y);

    cfg.apply_setting("effects", "shadows", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "shadows floor=0 n=2"))
        << "soldier + knife both cast shadows";
    const RGB on = px(probe_x, probe_y);
    ASSERT_TRUE(darkened(on, off))
        << "airborne weapon's shadow must stay on the ground plane";

    restore_world(vs);
}

TEST_F(RenderEffects, reflection_draws_on_the_camera_level_s_glass)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");

    // A stack of two: grass below, an all-glass camera level above it.
    stack_stories(2, static_cast<unsigned char>(PIX_GLASS));

    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    // A weapon in flight reflects too (the pass scans both entity lists).
    walker* knife = add_to_story(1, Order::Weapon, FAMILY_KNIFE, 200, 120);
    ASSERT_NE(nullptr, knife);

    // OFF: capture the reflection rect (mirrored sprite area below the feet).
    cfg.apply_setting("effects", "reflections", "off");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "reflections"))
        << "reflections off must not trace";
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int rect_y = sy + w->sizey();
    const std::vector<RGB> off_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());

    // ON: the trace fires for the camera's plane and the glass rect changes.
    cfg.apply_setting("effects", "reflections", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "reflections floor=1 n=2"))
        << "soldier + knife both reflect on the camera's level";
    const std::vector<RGB> on_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());
    ASSERT_FALSE(rects_equal(off_rect, on_rect))
        << "reflection must alter pixels in the glass below the walker";

    restore_world(vs);
}

TEST_F(RenderEffects, reflection_absent_without_glass)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");

    // Same stack of two, but the camera's level holds no glass at all: the
    // cheap grid pre-check must skip the blit, so nothing traces or changes.
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));

    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    cfg.apply_setting("effects", "reflections", "off");
    ASSERT_TRUE(do_redraw(vs));
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int rect_y = sy + w->sizey();
    const std::vector<RGB> off_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());

    cfg.apply_setting("effects", "reflections", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "reflections"))
        << "no glass under the walker: no reflection may draw";
    const std::vector<RGB> on_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());
    ASSERT_TRUE(rects_equal(off_rect, on_rect))
        << "reflections on over no glass must render byte-identically";

    restore_world(vs);
}

TEST_F(RenderEffects, invisible_and_phantom_walkers_cast_neither)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "on");
    cfg.apply_setting("effects", "reflections", "on");
    cfg.apply_setting("effects", "weather", "off");

    // All-glass single floor so every eligible walker would reflect.
    GameWorld& world = scr()->world();
    const std::size_t cells =
        static_cast<std::size_t>(world.grid.w) * world.grid.h;
    std::fill(world.grid.data.get(), world.grid.data.get() + cells,
              static_cast<unsigned char>(PIX_GLASS));

    walker* visible = world.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* hidden = world.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* phantom = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, visible);
    ASSERT_NE(nullptr, hidden);
    ASSERT_NE(nullptr, phantom);
    visible->setxy(160, 120);
    hidden->setxy(200, 120);
    hidden->set_invisibility_left(50);
    phantom->setxy(120, 120);
    phantom->stats()->set_bit_flags(BIT_PHANTOM, 1);
    vs->control = visible;

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "shadows floor=0 n=1"))
        << "only the visible walker casts a shadow";
    ASSERT_TRUE(trace_contains("effects", "reflections floor=0 n=1"))
        << "only the visible walker reflects";

    restore_world(vs);
}

// The ground-plane anchor (walker_draw.cpp ground_plane_anchor) must apply the
// SAME lunge/recoil screen offsets draw_walker applies to the sprite, each
// behind its own effects gate, so shadows/reflections/ripples track the drawn
// body instead of staying nailed to the walker's world position. With
// lunge = 1 at angle 0 that is +ATTACK_LUNGE_SIZE (5) px of x and with
// recoil = 1 at angle 0 another +HIT_RECOIL_SIZE (3): +8 together, 0 in y.
TEST_F(RenderEffects, shadow_anchor_follows_lunge_and_recoil_offsets)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "shadows", "on");
    cfg.apply_setting("effects", "attack_lunge", "on");
    cfg.apply_setting("effects", "hit_recoil", "on");

    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_NE(nullptr, w->bmp_data());
    ASSERT_TRUE(do_redraw(vs)); // establish camera geometry

    // (1) The anchor arithmetic, gate by gate.
    w->set_attack_lunge(0.0f);
    w->set_hit_recoil(0.0f);
    Sint32 rest_x = 0, rest_y = 0;
    ground_plane_anchor(*w, vs, rest_x, rest_y);
    Sint32 model_x = 0, model_y = 0;
    ground_anchor(*w, vs, model_x, model_y);
    ASSERT_EQ(model_x, rest_x)
        << "with no offsets the anchor is the plain camera-relative position";
    ASSERT_EQ(model_y, rest_y);

    w->set_attack_lunge(1.0f);
    w->set_attack_lunge_angle(0.0f);
    w->set_hit_recoil(1.0f);
    w->set_hit_recoil_angle(0.0f);
    Sint32 both_x = 0, both_y = 0;
    ground_plane_anchor(*w, vs, both_x, both_y);
    EXPECT_EQ(rest_x + 8, both_x)
        << "lunge (+5) and recoil (+3) both shift the ground anchor";
    EXPECT_EQ(rest_y, both_y) << "angle 0 is a pure +x shift";

    cfg.apply_setting("effects", "attack_lunge", "off");
    Sint32 recoil_only_x = 0, recoil_only_y = 0;
    ground_plane_anchor(*w, vs, recoil_only_x, recoil_only_y);
    EXPECT_EQ(rest_x + 3, recoil_only_x)
        << "effects/attack_lunge off leaves only the recoil offset";
    EXPECT_EQ(rest_y, recoil_only_y);

    cfg.apply_setting("effects", "hit_recoil", "off");
    Sint32 gated_x = 0, gated_y = 0;
    ground_plane_anchor(*w, vs, gated_x, gated_y);
    EXPECT_EQ(rest_x, gated_x)
        << "both gates off: the anchor is back at the plain position";
    EXPECT_EQ(rest_y, gated_y);

    // (2) draw_walker_shadow really consumes that anchor: the same shadow,
    // drawn twice over the same flat ground, lands exactly 8 px to the right
    // once the offsets are live.
    cfg.apply_setting("effects", "attack_lunge", "on");
    cfg.apply_setting("effects", "hit_recoil", "on");
    constexpr unsigned char kGround = 7;
    const int box_x = rest_x - 2;
    const int box_y = rest_y - 2;
    const int box_w = w->sizex() + 16;
    const int box_h = w->sizey() + 4;
    std::vector<RGB> at_rest;
    std::vector<RGB> shifted;
    std::vector<RGB> resting_spot_after_shift;
    {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->fastbox(box_x, box_y, box_w, box_h, kGround);
        w->set_attack_lunge(0.0f);
        w->set_hit_recoil(0.0f);
        ASSERT_TRUE(draw_walker_shadow(*w, vs))
            << "a resting walker casts a shadow";
        at_rest = grab_rect(rest_x, rest_y, w->sizex(), w->sizey());

        scr()->fastbox(box_x, box_y, box_w, box_h, kGround);
        w->set_attack_lunge(1.0f);
        w->set_attack_lunge_angle(0.0f);
        w->set_hit_recoil(1.0f);
        w->set_hit_recoil_angle(0.0f);
        ASSERT_TRUE(draw_walker_shadow(*w, vs))
            << "a lunging/recoiling walker still casts a shadow";
        shifted = grab_rect(rest_x + 8, rest_y, w->sizex(), w->sizey());
        resting_spot_after_shift =
            grab_rect(rest_x, rest_y, w->sizex(), w->sizey());
    }
    w->set_attack_lunge(0.0f);
    w->set_hit_recoil(0.0f);

    EXPECT_TRUE(rects_equal(at_rest, shifted))
        << "the drawn shadow moves with the anchor: exactly +8 px in x";
    EXPECT_FALSE(rects_equal(at_rest, resting_spot_after_shift))
        << "and it left its resting position, so a shadow is really drawn";

    restore_world(vs);
}

TEST_F(RenderEffects, walker_sprite_applies_lunge_and_recoil_as_render_offsets)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "attack_lunge", "on");
    cfg.apply_setting("effects", "hit_recoil", "on");
    cfg.apply_setting("effects", "mini_hp_bar", "off");

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));

    Sint32 sx = 0;
    Sint32 sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const float original_worldx = w->worldx();
    const float original_worldy = w->worldy();

    std::vector<RGB> stationary;
    {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->clearbuffer();
        w->set_attack_lunge(0.0f);
        w->set_hit_recoil(0.0f);
        ASSERT_TRUE(draw_walker(*w, vs, 254u, false));
        stationary = grab_rect(sx - 1, sy - 1, w->sizex() + 12, w->sizey() + 2);
    }

    std::vector<RGB> offset;
    {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->clearbuffer();
        w->set_attack_lunge(1.0f);
        w->set_attack_lunge_angle(0.0f);
        w->set_hit_recoil(1.0f);
        w->set_hit_recoil_angle(0.0f);
        ASSERT_TRUE(draw_walker(*w, vs, 254u, false));
        offset = grab_rect(sx - 1, sy - 1, w->sizex() + 12, w->sizey() + 2);
    }

    EXPECT_FALSE(rects_equal(stationary, offset));
    EXPECT_FLOAT_EQ(original_worldx, w->worldx());
    EXPECT_FLOAT_EQ(original_worldy, w->worldy());

    w->set_attack_lunge(0.0f);
    w->set_hit_recoil(0.0f);
}

TEST_F(RenderEffects, mini_health_bar_uses_threshold_colors_and_hides_at_full)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "on");

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    w->stats()->set_max_hitpoints(100.0f);
    w->set_last_hitpoints(80.0f);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));

    const float world_x = w->worldx() - static_cast<float>(vs->topx) +
        static_cast<float>(vs->xloc);
    const float world_bottom = w->worldy() - static_cast<float>(vs->topy) +
        static_cast<float>(vs->yloc + w->sizey());
    const auto [bar_x, walker_bottom] =
        vs->project_world_point_to_gameplay_ui(world_x, world_bottom);
    const Sint32 bar_y = walker_bottom + 1;

    const auto render_bar_color = [&](float hitpoints) {
        w->stats()->set_hitpoints(hitpoints);
        ScopedGameplayUiCanvas gameplay_ui(*scr());
        scr()->clearbuffer();
        int background_index = -1;
        scr()->get_pixel(bar_x + 1, bar_y, &background_index);
        draw_small_health_bar(w, vs);
        int color_index = -1;
        scr()->get_pixel(bar_x + 1, bar_y, &color_index);
        return std::pair{background_index, color_index};
    };

    const auto low = render_bar_color(25.0f);
    const auto middle = render_bar_color(50.0f);
    const auto high = render_bar_color(75.0f);
    const auto full = render_bar_color(100.0f);
    EXPECT_EQ(canonical_palette_index(LOW_HP_COLOR), low.second);
    EXPECT_EQ(canonical_palette_index(MID_HP_COLOR), middle.second);
    EXPECT_EQ(canonical_palette_index(LIGHT_GREEN), high.second);
    EXPECT_EQ(full.first, full.second);
    EXPECT_FLOAT_EQ(100.0f, w->stats()->hitpoints());
    EXPECT_FLOAT_EQ(100.0f, w->stats()->max_hitpoints());
}

// Issue #149 identity pin. The bar's footprint is now projected from the world
// pane into the gameplay-UI pane. At zoom 1.0 those two rectangles are the same
// rectangle, so the projection must be the exact identity and the bar must keep
// its historical width to the pixel.
TEST_F(RenderEffects, mini_health_bar_width_matches_sprite_at_zoom_one)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "on");

    ASSERT_EQ(scr()->world_canvas_w(), scr()->gameplay_ui_canvas_w())
        << "this pin assumes the default zoom-1.0 canvas";

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    w->stats()->set_max_hitpoints(100.0f);
    w->stats()->set_hitpoints(94.0f);
    w->set_last_hitpoints(94.0f);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));

    const Sint32 sprite_w = w->sizex();
    const float world_x = w->worldx() - static_cast<float>(vs->topx) +
        static_cast<float>(vs->xloc);
    const float world_bottom = w->worldy() - static_cast<float>(vs->topy) +
        static_cast<float>(vs->yloc + w->sizey());
    const auto [bar_x, walker_bottom] =
        vs->project_world_point_to_gameplay_ui(world_x, world_bottom);
    const Sint32 bar_y = walker_bottom + 1;
    ASSERT_LT(bar_x + sprite_w + 8, vs->endx)
        << "the sampled columns must stay inside the pane";

    ScopedGameplayUiCanvas gameplay_ui(*scr());
    scr()->clearbuffer();
    int background_index = -1;
    scr()->get_pixel(bar_x + sprite_w + 8, bar_y, &background_index);
    draw_small_health_bar(w, vs);

    int hp_index = -1;
    scr()->get_pixel(bar_x, bar_y, &hp_index);
    ASSERT_NE(background_index, hp_index) << "the bar must have been drawn";

    int run = 0;
    while (bar_x + run < vs->endx)
    {
        int sample = -1;
        scr()->get_pixel(bar_x + run, bar_y, &sample);
        if (sample != hp_index)
            break;
        ++run;
    }

    // Same expression the renderer uses: (Sint32)((float)bar_w * ratio).
    const Sint32 expected_cur_w =
        static_cast<Sint32>(static_cast<float>(sprite_w) * (94.0f / 100.0f));
    EXPECT_EQ(expected_cur_w + 1, run)
        << "at zoom 1.0 the filled HP run must stay at the raw sprite scale";

    int outline_index = -1;
    scr()->get_pixel(bar_x - 1, bar_y, &outline_index);
    ASSERT_NE(background_index, outline_index) << "the outline must be drawn";
    int right_edge = -1;
    scr()->get_pixel(bar_x + sprite_w + 1, bar_y, &right_edge);
    EXPECT_EQ(outline_index, right_edge)
        << "the outline's right edge must land at bar_x + sizex + 1";
}

// Issue #244 zoom-1.0 identity pin. The bar's fill height is now scaled by the
// vertical pane ratio, which must be the exact identity at zoom 1.0: the
// classic block stays 2 fill rows + a 1-px outline above and below, 4
// scanlines total, to the pixel.
TEST_F(RenderEffects, mini_health_bar_height_matches_classic_at_zoom_one)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "on");

    ASSERT_EQ(scr()->world_canvas_w(), scr()->gameplay_ui_canvas_w())
        << "this pin assumes the default zoom-1.0 canvas";

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    w->stats()->set_max_hitpoints(100.0f);
    w->stats()->set_hitpoints(94.0f);
    w->set_last_hitpoints(94.0f);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));

    const Sint32 sprite_w = w->sizex();
    const float world_x = w->worldx() - static_cast<float>(vs->topx) +
        static_cast<float>(vs->xloc);
    const float world_bottom = w->worldy() - static_cast<float>(vs->topy) +
        static_cast<float>(vs->yloc + w->sizey());
    const auto [bar_x, walker_bottom] =
        vs->project_world_point_to_gameplay_ui(world_x, world_bottom);
    const Sint32 bar_y = walker_bottom + 1;
    ASSERT_LT(bar_x + sprite_w + 8, vs->endx)
        << "the sampled columns must stay inside the pane";

    ScopedGameplayUiCanvas gameplay_ui(*scr());
    scr()->clearbuffer();
    int background_index = -1;
    scr()->get_pixel(bar_x + sprite_w + 8, bar_y, &background_index);
    draw_small_health_bar(w, vs);

    int hp_index = -1;
    scr()->get_pixel(bar_x, bar_y, &hp_index);
    ASSERT_NE(background_index, hp_index) << "the bar must have been drawn";

    int vrun = 0;
    while (bar_y + vrun < vs->endy)
    {
        int sample = -1;
        scr()->get_pixel(bar_x, bar_y + vrun, &sample);
        if (sample != hp_index)
            break;
        ++vrun;
    }
    EXPECT_EQ(2, vrun)
        << "at zoom 1.0 the classic fill must stay exactly 2 rows tall";

    int outline_index = -1;
    scr()->get_pixel(bar_x - 1, bar_y, &outline_index);
    ASSERT_NE(background_index, outline_index) << "the outline must be drawn";
    int top_row = -1;
    scr()->get_pixel(bar_x, bar_y - 1, &top_row);
    EXPECT_EQ(outline_index, top_row)
        << "the outline's top row must sit directly above the fill";
    int bottom_row = -1;
    scr()->get_pixel(bar_x, bar_y + 2, &bottom_row);
    EXPECT_EQ(outline_index, bottom_row)
        << "the outline's bottom row must close the classic 4-scanline block";
    int below_block = -1;
    scr()->get_pixel(bar_x, bar_y + 3, &below_block);
    EXPECT_EQ(background_index, below_block)
        << "nothing may be drawn below the classic block";
}

TEST_F(RenderEffects, damage_number_visibility_and_expiration_preserve_cache)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    // Entity ids restart at 1 with every fresh world, and the damage-number
    // render context lives on the screen, not the world: a previous scene's
    // owner-1 entries would be adopted by this test's walker (also id 1) and
    // read back below as this scene's own cache.
    ASSERT_EQ(0u, damage_number_render_state_count(scr()))
        << "precondition: no render state survives a previous scene";
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "off");
    cfg.apply_setting("effects", "attack_lunge", "off");
    cfg.apply_setting("effects", "hit_recoil", "off");
    cfg.apply_setting("effects", "damage_numbers", "off");
    cfg.apply_setting("effects", "heal_numbers", "on");

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    scr()->world().tick_count_ = 80u;
    w->damage_numbers.emplace_back(
        w->worldx(), w->worldy(), 12.0f, RED, scr()->world().tick_count_);

    const float hidden_t = w->damage_numbers.front().t;
    const float hidden_y = w->damage_numbers.front().y;
    ASSERT_TRUE(draw_walker(*w, vs));
    ASSERT_EQ(1u, w->damage_numbers.size());
    EXPECT_FLOAT_EQ(hidden_t, w->damage_numbers.front().t);
    EXPECT_FLOAT_EQ(hidden_y, w->damage_numbers.front().y);
    EXPECT_EQ(0u, damage_number_render_state_count(scr()));

    cfg.apply_setting("effects", "damage_numbers", "on");
    w->damage_numbers.front().t = 0.01f;
    ASSERT_TRUE(draw_walker(*w, vs));
    EXPECT_TRUE(w->damage_numbers.empty());
    EXPECT_EQ(0u, damage_number_render_state_count(scr()));
}

TEST_F(RenderEffects, dead_walkers_are_rejected_by_world_and_tile_draws)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    w->set_dead(1);

    EXPECT_FALSE(draw_walker(*w, vs));
    EXPECT_FALSE(draw_walker_tile(*w, vs));
}

// A dormant (delayed-spawn) walker has not entered the world: it casts no
// shadow. Paired control: the same walker, woken, casts one.
TEST_F(RenderEffects, dormant_walker_casts_no_shadow_until_it_wakes)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "shadows", "on");

    walker* const control = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    walker* const sleeper = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, control);
    ASSERT_NE(nullptr, sleeper);
    control->setxy(160, 120);
    sleeper->setxy(200, 120);
    vs->control = control;
    sleeper->set_dormant(true);
    ASSERT_TRUE(do_redraw(vs)); // settle the camera

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "shadows floor=0 n=1"))
        << "only the awake walker casts a shadow";
    EXPECT_FALSE(draw_walker_shadow(*sleeper, vs))
        << "a dormant walker casts no shadow";

    sleeper->set_dormant(false);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "shadows floor=0 n=2"))
        << "once awake, the delayed spawn casts its shadow too";
}

// --- Hidden walkers and invisible things, per viewer ---------------------
//
// New Specials hides a walker (a dug-in skeleton, a ghost riding its host)
// and lays invisible things (the thief's mine). Each is drawn only to its
// own team. These tests draw one scene three times: from a viewer on the
// thing's team, from a viewer on another team, and from a spectator camera
// (no control), and compare the pixels where the thing stands.
namespace
{

enum class Viewer
{
    OwnTeam,
    OtherTeam,
    Spectator,
};

struct ViewerScene
{
    viewscreen* vs = nullptr;
    walker* own = nullptr;   // team 0 viewer
    walker* other = nullptr; // team 1 viewer, standing on the same spot
    Sint32 topx = 0;
    Sint32 topy = 0;
};

// Two viewers on one spot (so every camera frames the same pixels) and the
// effects that could paint near the target switched off.
ViewerScene make_viewer_scene(viewscreen* vs)
{
    ViewerScene scene;
    scene.vs = vs;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "screen_shake", "off");
    cfg.apply_setting("effects", "fire_glow", "off");
    cfg.apply_setting("effects", "trails", "off");
    cfg.apply_setting("effects", "dust", "off");
    scene.own = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    scene.other = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    if (scene.own == nullptr || scene.other == nullptr)
        return scene;
    scene.own->setxy(160, 120);
    scene.own->set_team_num(0);
    scene.other->setxy(160, 120);
    scene.other->set_team_num(1);
    vs->control = scene.own;
    do_redraw(vs); // settle the camera on the shared spot
    scene.topx = vs->topx;
    scene.topy = vs->topy;
    return scene;
}

// Redraw from one viewer and grab the pixels around `at`'s world spot (a
// 4-pixel border so an outline or a stray pixel is caught too).
std::vector<RGB> view_rect(ViewerScene& scene, Viewer viewer,
                           const walker& at)
{
    viewscreen* const vs = scene.vs;
    switch (viewer)
    {
    case Viewer::OwnTeam:
        vs->control = scene.own;
        break;
    case Viewer::OtherTeam:
        vs->control = scene.other;
        break;
    case Viewer::Spectator:
        vs->control = nullptr;
        scr()->level_runtime_data().level_visuals().topx = scene.topx;
        scr()->level_runtime_data().level_visuals().topy = scene.topy;
        break;
    }
    EXPECT_TRUE(do_redraw(vs));
    EXPECT_EQ(scene.topx, vs->topx) << "every viewer frames the same spot";
    EXPECT_EQ(scene.topy, vs->topy);
    Sint32 sx = 0, sy = 0;
    ground_anchor(at, vs, sx, sy);
    return grab_rect(sx - 4, sy - 4, at.sizex() + 8, at.sizey() + 8);
}

} // namespace

TEST_F(RenderEffects, hidden_walker_draws_only_for_its_team)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    ViewerScene scene = make_viewer_scene(vs);
    ASSERT_NE(nullptr, scene.own);
    ASSERT_NE(nullptr, scene.other);

    walker* const digger = scr()->world().add_ob(Order::Living,
                                                 FAMILY_SKELETON);
    ASSERT_NE(nullptr, digger);
    digger->setxy(200, 120);
    digger->set_team_num(0);
    ASSERT_NE(nullptr, digger->bmp_data());

    // The walker in plain sight, and the spot with nothing on it (a dead
    // walker is never painted).
    const std::vector<RGB> plain = view_rect(scene, Viewer::OwnTeam, *digger);
    digger->set_dead(1);
    const std::vector<RGB> empty = view_rect(scene, Viewer::OwnTeam, *digger);
    digger->set_dead(0);
    ASSERT_FALSE(rects_equal(empty, plain)) << "the skeleton must paint";

    digger->set_hidden(true);
    const std::vector<RGB> own = view_rect(scene, Viewer::OwnTeam, *digger);
    const std::vector<RGB> other =
        view_rect(scene, Viewer::OtherTeam, *digger);
    const std::vector<RGB> spectator =
        view_rect(scene, Viewer::Spectator, *digger);

    EXPECT_FALSE(rects_equal(own, empty))
        << "its own team still sees where it is";
    EXPECT_FALSE(rects_equal(own, plain))
        << "its own team sees a dither, not the plain sprite";
    EXPECT_TRUE(rects_equal(other, empty))
        << "another team sees bare ground";
    EXPECT_TRUE(rects_equal(spectator, empty))
        << "a spectator camera sees bare ground";
}

// A ghost riding a possessed body (hidden, linked to its host) is drawn to
// nobody, its own team included: the seat is in the host. A dug-in
// skeleton (hidden, no link) keeps its own-team dither, pinned above.
//
// RED (run by hand): the `w.hidden() && w.possess_link() != 0` skip removed
// from draw_walker -> its own team sees the hidden-walker dither.
TEST_F(RenderEffects, possessing_rider_is_drawn_to_nobody)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    ViewerScene scene = make_viewer_scene(vs);
    ASSERT_NE(nullptr, scene.own);
    ASSERT_NE(nullptr, scene.other);

    walker* const rider = scr()->world().add_ob(Order::Living, FAMILY_GHOST);
    walker* const host = scr()->world().add_ob(Order::Living, FAMILY_ORC);
    ASSERT_TRUE(rider != nullptr && host != nullptr);
    rider->setxy(200, 120);
    rider->set_team_num(0);
    host->setxy(100, 200);
    host->set_team_num(0);
    ASSERT_NE(nullptr, rider->bmp_data());

    rider->set_dead(1);
    const std::vector<RGB> empty = view_rect(scene, Viewer::OwnTeam, *rider);
    rider->set_dead(0);

    rider->set_hidden(true);
    const std::vector<RGB> dug_in = view_rect(scene, Viewer::OwnTeam, *rider);
    ASSERT_FALSE(rects_equal(dug_in, empty))
        << "a hidden walker with no link is still drawn for its team";

    rider->set_possess_link(host->entity_id());
    EXPECT_TRUE(rects_equal(view_rect(scene, Viewer::OwnTeam, *rider), empty))
        << "the rider's own team sees no ghost";
    EXPECT_TRUE(rects_equal(view_rect(scene, Viewer::OtherTeam, *rider), empty));
    EXPECT_TRUE(rects_equal(view_rect(scene, Viewer::Spectator, *rider), empty));
    rider->set_possess_link(0u);
}

// A possessed body is drawn whole with a one-pixel ring that twinkles
// between WHITE and its team colour every three game ticks
// (screen::framecount), for its own team, the other team and a spectator,
// and still in the trees, where an elf would otherwise fade from sight.
//
// RED (run by hand): `framecount / 3` replaced by `0 / 3` -> the frame 0 and
// frame 3 views are the same picture. Second RED: the possessed branch
// moved below the FORESTWALK branch -> the host in the trees reads the same
// faded picture with and without the link, in both frames.
TEST_F(RenderEffects, possessed_host_twinkles_for_everyone)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "off");
    ViewerScene scene = make_viewer_scene(vs);
    ASSERT_NE(nullptr, scene.own);
    ASSERT_NE(nullptr, scene.other);

    walker* const host = scr()->world().add_ob(Order::Living, FAMILY_ELF);
    walker* const rider = scr()->world().add_ob(Order::Living, FAMILY_GHOST);
    ASSERT_TRUE(host != nullptr && rider != nullptr);
    host->setxy(200, 120);
    host->set_team_num(0);
    rider->setxy(200, 120);
    rider->set_team_num(0);
    rider->set_hidden(true);
    rider->set_possess_link(host->entity_id());
    ASSERT_NE(nullptr, host->bmp_data());

    struct FramecountGuard
    {
        Uint32 saved = scr()->framecount;
        ~FramecountGuard() { scr()->framecount = saved; }
    } framecount_guard;

    const auto at_frame = [&](Uint32 frame, Viewer viewer) {
        scr()->framecount = frame;
        return view_rect(scene, viewer, *host);
    };

    for (const Viewer viewer :
         {Viewer::OwnTeam, Viewer::OtherTeam, Viewer::Spectator})
    {
        host->set_possess_link(0u);
        const std::vector<RGB> plain = at_frame(0, viewer);
        host->set_possess_link(rider->entity_id());
        host->set_possess_ticks(300);
        const std::vector<RGB> white = at_frame(0, viewer);
        const std::vector<RGB> team = at_frame(3, viewer);
        const std::vector<RGB> white_again = at_frame(6, viewer);
        const int v = static_cast<int>(viewer);
        EXPECT_FALSE(rects_equal(white, plain)) << "viewer " << v << ": a ring";
        EXPECT_FALSE(rects_equal(team, plain)) << "viewer " << v;
        EXPECT_FALSE(rects_equal(white, team))
            << "viewer " << v << ": the ring changes colour on tick 3";
        EXPECT_TRUE(rects_equal(white, white_again))
            << "viewer " << v << ": and back on tick 6";
    }

    // The host in the trees: an elf there fades to a forest dither for
    // every viewer, but a possessed one keeps its twinkling ring.
    host->stats()->set_bit_flags(BIT_FORESTWALK, 1);
    GameWorld& world = scr()->world();
    for (int cy = 120 / GRID_SIZE; cy <= (120 + host->sizey()) / GRID_SIZE; ++cy)
        for (int cx = 200 / GRID_SIZE; cx <= (200 + host->sizex()) / GRID_SIZE; ++cx)
            world.grid.data[static_cast<std::size_t>(cy * world.grid.w + cx)] =
                PIX_TREE_M1;
    ASSERT_EQ(TYPE_TREES, world.mysmoother.query_genre_x_y(200 / GRID_SIZE,
                                                            120 / GRID_SIZE));
    host->set_possess_link(0u);
    const std::vector<RGB> faded = at_frame(0, Viewer::OtherTeam);
    host->set_possess_link(rider->entity_id());
    const std::vector<RGB> trees_white = at_frame(0, Viewer::OtherTeam);
    const std::vector<RGB> trees_team = at_frame(3, Viewer::OtherTeam);
    EXPECT_FALSE(rects_equal(trees_white, faded))
        << "a possessed elf in the trees is drawn, not faded";
    EXPECT_FALSE(rects_equal(trees_white, trees_team))
        << "and its ring still twinkles";
}

TEST_F(RenderEffects, hidden_walker_casts_no_shadow_or_reflection)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "on");
    cfg.apply_setting("effects", "reflections", "on");
    cfg.apply_setting("effects", "weather", "off");

    // All-glass floor so every eligible walker would reflect.
    GameWorld& world = scr()->world();
    const std::size_t cells =
        static_cast<std::size_t>(world.grid.w) * world.grid.h;
    std::fill(world.grid.data.get(), world.grid.data.get() + cells,
              static_cast<unsigned char>(PIX_GLASS));

    walker* const control = world.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* const digger = world.add_ob(Order::Living, FAMILY_SKELETON);
    ASSERT_NE(nullptr, control);
    ASSERT_NE(nullptr, digger);
    control->setxy(160, 120);
    digger->setxy(200, 120);
    digger->set_team_num(control->team_num()); // its own team looks on
    vs->control = control;
    ASSERT_TRUE(do_redraw(vs)); // settle the camera

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "shadows floor=0 n=2"))
        << "both walkers cast a shadow while the skeleton is up";
    EXPECT_TRUE(trace_contains("effects", "reflections floor=0 n=2"));

    digger->set_hidden(true);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "shadows floor=0 n=1"))
        << "a hidden walker casts no shadow, even for its own team";
    EXPECT_TRUE(trace_contains("effects", "reflections floor=0 n=1"))
        << "and no reflection";
    EXPECT_FALSE(draw_walker_shadow(*digger, vs));
    EXPECT_FALSE(draw_walker_reflection(*digger, vs, world.grid));
}

TEST_F(RenderEffects,
       invisible_fx_draws_only_for_its_team_and_the_cloak_is_unchanged)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    ViewerScene scene = make_viewer_scene(vs);
    ASSERT_NE(nullptr, scene.own);
    ASSERT_NE(nullptr, scene.other);

    // The thief's mine (core:mine, effect wire id 13), laid by team 0 with
    // the small fixed invisibility its cast gives it (mine_shimmer, 20).
    const int mine_family =
        og::families::resolve_family_string_id(Order::FX, "core:mine");
    ASSERT_EQ(13, mine_family) << "core:mine is effect wire id 13";
    walker* const mine = scr()->world().add_ob(Order::FX, mine_family);
    ASSERT_NE(nullptr, mine);
    ASSERT_EQ(Order::FX, mine->query_order());
    ASSERT_EQ(mine_family, mine->family());
    mine->setxy(200, 120);
    mine->set_team_num(0);
    ASSERT_NE(nullptr, mine->bmp_data());

    const std::vector<RGB> plain = view_rect(scene, Viewer::OtherTeam, *mine);
    mine->set_dead(1); // off the draw lists' paint path: the bare ground
    const std::vector<RGB> empty = view_rect(scene, Viewer::OtherTeam, *mine);
    mine->set_dead(0);
    ASSERT_FALSE(rects_equal(empty, plain)) << "the mine must paint";

    mine->set_invisibility_left(20);
    const std::vector<RGB> own = view_rect(scene, Viewer::OwnTeam, *mine);
    const std::vector<RGB> other = view_rect(scene, Viewer::OtherTeam, *mine);
    const std::vector<RGB> spectator =
        view_rect(scene, Viewer::Spectator, *mine);
    EXPECT_FALSE(rects_equal(own, empty)) << "its own team sees a shimmer";
    EXPECT_FALSE(rects_equal(own, plain)) << "a shimmer, not the full sprite";
    EXPECT_TRUE(rects_equal(other, empty))
        << "another team sees bare ground where the mine lies";
    EXPECT_TRUE(rects_equal(spectator, empty))
        << "so does a spectator camera";

    // The thief's cloak is a living's invisibility and keeps its old look:
    // the other team draws the full sprite, a spectator camera still draws
    // it (outlined), its own team a dither. This thief is on team 1, so the
    // team-0 viewer is its foe.
    mine->set_dead(1);
    walker* const thief = scr()->world().add_ob(Order::Living, FAMILY_THIEF);
    ASSERT_NE(nullptr, thief);
    thief->setxy(200, 120);
    thief->set_team_num(1);
    const std::vector<RGB> foe_plain =
        view_rect(scene, Viewer::OwnTeam, *thief);
    const std::vector<RGB> ally_plain =
        view_rect(scene, Viewer::OtherTeam, *thief);
    thief->set_dead(1);
    const std::vector<RGB> thief_ground =
        view_rect(scene, Viewer::Spectator, *thief);
    thief->set_dead(0);
    thief->set_invisibility_left(50);
    EXPECT_TRUE(rects_equal(view_rect(scene, Viewer::OwnTeam, *thief),
                            foe_plain))
        << "a cloaked thief still draws in full for the other team";
    EXPECT_FALSE(rects_equal(view_rect(scene, Viewer::Spectator, *thief),
                             thief_ground))
        << "a spectator camera still sees a cloaked thief";
    EXPECT_FALSE(rects_equal(view_rect(scene, Viewer::OtherTeam, *thief),
                             ally_plain))
        << "its own team sees the cloak's dither";
}

namespace
{

// Pixels of `rect` whose colour the bare ground under it does not have at
// all: what a sprite, an outline or a dither adds. A heat-haze copy of the
// ground adds none.
int foreign_pixels(const std::vector<RGB>& rect,
                   const std::vector<RGB>& ground)
{
    int n = 0;
    for (const RGB& c : rect)
    {
        const bool on_ground =
            std::any_of(ground.begin(), ground.end(),
                        [&](const RGB& g) { return same(c, g); });
        if (!on_ground)
            ++n;
    }
    return n;
}

} // namespace

// PHASE: a phased ghost (BIT_PHANTOM on a living, set by the ghost's PHASE
// special) is drawn as a light dither with its team's outline for every
// viewer -- its own team, the other team and a spectator camera -- so a
// player can see where the untouchable ghost went. The classic heat-haze
// copy of the background stays for the classic things that carry the bit
// (the wave weapons, the circle of protection, the magic shield): on the
// ground it adds no colour of its own. Clearing the bit gives the plain
// sprite back.
//
// Perturbation (the old draw: every BIT_PHANTOM walker in PHANTOM_MODE with
// SHIFT_RANDOM): RED -- the phased ghost adds 0 pixels of its own colour in
// all three viewports.
TEST_F(RenderEffects, phased_ghost_shows_a_spectral_look_to_every_viewer)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "off");
    ViewerScene scene = make_viewer_scene(vs);
    ASSERT_NE(nullptr, scene.own);
    ASSERT_NE(nullptr, scene.other);

    walker* const ghost = scr()->world().add_ob(Order::Living, FAMILY_GHOST);
    ASSERT_NE(nullptr, ghost);
    ghost->setxy(200, 120);
    ghost->set_team_num(0);
    ASSERT_NE(nullptr, ghost->bmp_data());
    ASSERT_FALSE(ghost->stats()->query_bit_flags(BIT_PHANTOM));

    constexpr Viewer kViewers[] = {Viewer::OwnTeam, Viewer::OtherTeam,
                                   Viewer::Spectator};
    const char* const kNames[] = {"own team", "other team", "spectator"};

    ghost->set_dead(1);
    const std::vector<RGB> ground = view_rect(scene, Viewer::OwnTeam, *ghost);
    ghost->set_dead(0);
    std::vector<std::vector<RGB>> plain;
    for (Viewer v : kViewers)
        plain.push_back(view_rect(scene, v, *ghost));
    for (std::size_t i = 0; i < plain.size(); ++i)
        ASSERT_GT(foreign_pixels(plain[i], ground), 0)
            << kNames[i] << ": the ghost must paint";

    ghost->stats()->set_bit_flags(BIT_PHANTOM, 1);
    for (std::size_t i = 0; i < std::size(kViewers); ++i)
    {
        const std::vector<RGB> phased = view_rect(scene, kViewers[i], *ghost);
        EXPECT_GT(foreign_pixels(phased, ground), 0)
            << kNames[i] << ": the phased ghost is still seen";
        EXPECT_FALSE(rects_equal(phased, plain[i]))
            << kNames[i] << ": as a spectral dither, not the plain sprite";
    }

    ghost->stats()->set_bit_flags(BIT_PHANTOM, 0);
    for (std::size_t i = 0; i < std::size(kViewers); ++i)
        EXPECT_TRUE(rects_equal(view_rect(scene, kViewers[i], *ghost),
                                plain[i]))
            << kNames[i] << ": unphased, the ghost draws as it always did";

    // The classic phantom: a wave carries the bit from its family and keeps
    // the heat-haze copy of the ground.
    ghost->set_dead(1);
    walker* const wave = scr()->world().add_ob(Order::Weapon, FAMILY_WAVE);
    ASSERT_NE(nullptr, wave);
    wave->setxy(200, 120);
    wave->set_team_num(0);
    ASSERT_NE(nullptr, wave->bmp_data());
    ASSERT_TRUE(wave->stats()->query_bit_flags(BIT_PHANTOM))
        << "the wave is a classic phantom";
    for (std::size_t i = 0; i < std::size(kViewers); ++i)
        EXPECT_EQ(0, foreign_pixels(view_rect(scene, kViewers[i], *wave),
                                    ground))
            << kNames[i] << ": the wave is a haze over the ground";
    wave->stats()->set_bit_flags(BIT_PHANTOM, 0);
    EXPECT_GT(foreign_pixels(view_rect(scene, Viewer::OwnTeam, *wave), ground),
              0)
        << "without the bit the wave paints its sprite (the haze check bites)";
}

// effects "hit_anim" off hides the hit-spark FX in the tile draw: the call
// still reports handled but paints nothing. Paired control: with hit_anim on
// the same spark paints its sprite.
TEST_F(RenderEffects, hit_anim_off_hides_the_hit_spark_tile)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;

    walker* const spark = scr()->world().add_ob(Order::FX, FAMILY_HIT);
    ASSERT_NE(nullptr, spark);
    ASSERT_EQ(FAMILY_HIT, spark->family());
    spark->setxy(160, 120);
    ASSERT_NE(nullptr, spark->bmp_data());
    vs->topx = 0;
    vs->topy = 0;
    const int x0 = 160 + vs->xloc;
    const int y0 = 120 + vs->yloc;

    ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
    scr()->clearbuffer();
    const std::vector<RGB> blank = grab_rect(x0, y0, GRID_SIZE, GRID_SIZE);

    cfg.apply_setting("effects", "hit_anim", "on");
    ASSERT_TRUE(draw_walker_tile(*spark, vs));
    EXPECT_FALSE(rects_equal(blank, grab_rect(x0, y0, GRID_SIZE, GRID_SIZE)))
        << "with hit_anim on the spark paints";

    scr()->clearbuffer();
    cfg.apply_setting("effects", "hit_anim", "off");
    EXPECT_TRUE(draw_walker_tile(*spark, vs));
    EXPECT_TRUE(rects_equal(blank, grab_rect(x0, y0, GRID_SIZE, GRID_SIZE)))
        << "with hit_anim off the spark tile paints nothing";
}

TEST_F(RenderEffects, debug_path_toggle_adds_overlay_without_mutating_path)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "mini_hp_bar", "off");
    cfg.apply_setting("effects", "damage_numbers", "off");
    cfg.apply_setting("effects", "heal_numbers", "off");

    walker* const w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));

    const auto make_path_state = [](int x, int y) {
        const intptr_t encoded =
            static_cast<intptr_t>(y / GRID_SIZE) * MAP_WIDTH + x / GRID_SIZE;
        return reinterpret_cast<PathState>(encoded);
    };
    w->path_to_foe = {
        make_path_state(112, 96),
        make_path_state(208, 96),
    };
    const std::vector<PathState> expected_path = w->path_to_foe;
    const bool previous_debug_paths =
        og::runtime::current_session->debug_draw_paths_;

    std::vector<RGB> without_path;
    {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->clearbuffer();
        og::runtime::current_session->debug_draw_paths_ = false;
        const bool drew_without_path = draw_walker(*w, vs);
        EXPECT_TRUE(drew_without_path);
        without_path = grab_rect(vs->xloc, vs->yloc, vs->xview, vs->yview);
    }

    std::vector<RGB> with_path;
    {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->clearbuffer();
        og::runtime::current_session->debug_draw_paths_ = true;
        const bool drew_with_path = draw_walker(*w, vs);
        EXPECT_TRUE(drew_with_path);
        with_path = grab_rect(vs->xloc, vs->yloc, vs->xview, vs->yview);
    }
    og::runtime::current_session->debug_draw_paths_ = previous_debug_paths;

    EXPECT_FALSE(rects_equal(without_path, with_path));
    EXPECT_EQ(expected_path, w->path_to_foe);
}

namespace
{

// Walker-free scene of a stack of `stories` levels (1: the session world
// alone), the pane showing story `shown` (no control walker, so nothing
// animates between redraws: consecutive redraws of the same scene are
// byte-identical unless clouds change them).
void fill_camera_grid(unsigned char tile);
void all_effects_off();

void setup_cloud_scene(viewscreen* vs, int stories, int shown)
{
    prepare_world();
    if (stories > 1)
        stack_stories(stories, static_cast<unsigned char>(PIX_GRASS1));
    vs->control = nullptr;
    vs->editor_level_ = og::mission::index_of(story(shown));
}

void teardown_cloud_scene(viewscreen* vs)
{
    vs->editor_level_ = -1;
    restore_world(vs);
}

std::vector<RGB> grab_viewport(const viewscreen* vs)
{
    return grab_rect(static_cast<int>(vs->xloc), static_cast<int>(vs->yloc),
                     static_cast<int>(vs->xview), static_cast<int>(vs->yview));
}

} // namespace

TEST_F(RenderEffects, clouds_draw_on_top_floor_and_gate_off_byte_identically)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Clouds);

    // cfg OFF (the client display opt-out): no trace, and two redraws render
    // byte-identically even though the WORLD kind says Clouds (the overlay
    // leaves no residual state behind).
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "clouds"))
        << "weather off must not trace";
    const std::vector<RGB> off_a = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off_b = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off_a, off_b))
        << "weather off must render byte-identically frame to frame";

    // ON: the trace fires for the top level and some pixels lighten.
    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "clouds floor=1"))
        << "cloud overlay must trace on the top level";
    const std::vector<RGB> on = grab_viewport(vs);
    ASSERT_FALSE(rects_equal(off_a, on))
        << "cloud banks must alter viewport pixels";

    teardown_cloud_scene(vs);
}

// A WeatherKind::None level draws NOTHING even with the display key on: the
// world's synced kind is the authoritative gate, cfg only opts a client out.
TEST_F(RenderEffects, weather_none_with_cfg_on_renders_byte_identically)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level (gates open)
    scr()->world().set_weather(WeatherKind::None);

    // Tick 0 would flash lightning if a Rain kind leaked through.
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "clouds"))
        << "kind None must not draw banks";
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "kind None must not rain";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "kind None must not flash";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "kind None + cfg on must render byte-identically to cfg off";

    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, clouds_absent_below_the_top_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 0); // camera UNDER the top level
    scr()->world().set_weather(WeatherKind::Clouds);

    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "clouds"))
        << "no clouds may draw while a level sits overhead";
    const std::vector<RGB> on = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off, on))
        << "clouds on a lower level must render byte-identically";

    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, clouds_absent_on_single_floor_indoor_levels)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 1, 0); // a lone level: it IS the top
    scr()->world().set_weather(WeatherKind::Clouds);
    // Carpet is a TYPE_CARPET (indoor) genre: the outdoor heuristic must
    // keep a dungeon dry no matter the world kind or cfg toggle.
    fill_camera_grid(static_cast<unsigned char>(PIX_CARPET_M));

    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "clouds floor"))
        << "indoor single-floor levels have no cloud layer";
    ASSERT_TRUE(trace_contains("effects", "verdict=0"))
        << "the terrain heuristic must vote indoor for a carpet dungeon";
    const std::vector<RGB> on = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off, on))
        << "clouds on an indoor single-floor level must render byte-identically";

    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, clouds_appear_on_single_floor_outdoor_levels)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 1, 0);
    scr()->world().set_weather(WeatherKind::Clouds);
    // An all-grass field is unambiguously open sky.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));

    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "clouds floor=0"))
        << "an outdoor single-floor level must get the cloud layer";
    ASSERT_TRUE(trace_contains("effects", "verdict=1"))
        << "the terrain heuristic must vote outdoor for a grass field";
    ASSERT_FALSE(rects_equal(off, grab_viewport(vs)))
        << "clouds over a grass field must change pixels";

    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, outdoor_heuristic_threshold_and_per_tick_memo)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 1, 0);
    scr()->world().set_weather(WeatherKind::Clouds);

    GameWorld& world = scr()->world();
    const int total = static_cast<int>(world.grid.w) * world.grid.h;
    const auto fill_first_n_grass = [&](int n) {
        fill_camera_grid(static_cast<unsigned char>(PIX_CARPET_M));
        std::fill(world.grid.data.get(), world.grid.data.get() + n,
                  static_cast<unsigned char>(PIX_GRASS1));
    };

    // Exactly half outdoor meets the threshold (outdoor * 2 >= total)...
    fill_first_n_grass((total + 1) / 2);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "verdict=1"))
        << "half-outdoor terrain must meet the threshold";

    // ...one tile fewer does not.
    fill_first_n_grass((total + 1) / 2 - 1);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "verdict=0"))
        << "just-under-half outdoor terrain must stay indoor";

    // The verdict is memoized per frame tick: a second redraw on the same
    // tick reuses it (one heuristic trace), the next tick recomputes and
    // sees an in-place grid edit.
    fill_first_n_grass(total);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "verdict=1"))
        << "the same tick must reuse the memoized indoor verdict";
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "verdict=1"))
        << "the next tick must recompute and see the repainted grass";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// Weather blends must NOT requantize into the color-cycled palette bands
// (water 208-223 / orange 224-231): blend_pixel's 8-bpp path maps the
// blended RGB back to a palette index, and a hit inside a cycled band
// twinkles as do_cycle rotates it — pale-blue "rain-like" pixels inside
// the banks, worst over water tiles whose blues neighbor the band. Both
// kinds are checked (the kinds are exclusive, so one at a time).
TEST_F(RenderEffects, weather_blends_survive_palette_cycling)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 1, 0);
    // Grass field with a water block: water is outdoor genre (heuristic
    // stays open-sky) and its blues sit right next to the cycled band -
    // the worst case for blend requantization. The Rain pass adds the blue
    // streak blends, whose pale-blue results are the likeliest band hits.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    GameWorld& world = scr()->world();
    for (int j = 4; j < 12; j++)
        for (int i = 4; i < 16; i++)
            world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                static_cast<unsigned char>(PIX_WATER1);

    for (const WeatherKind kind :
         {WeatherKind::Clouds, WeatherKind::Rain, WeatherKind::Snow})
    {
        world.set_weather(kind);
        effects_reset_for_testing();
        effects_advance_frame();
        effects_advance_frame(); // tick 2: past the lightning flash
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        const char* expected_trace = kind == WeatherKind::Clouds
            ? "clouds floor=0"
            : (kind == WeatherKind::Rain ? "rain floor=0" : "snow floor=0");
        ASSERT_TRUE(trace_contains("effects", expected_trace))
            << "the overlay must draw for this scene to prove anything";
        const std::vector<RGB> before = grab_viewport(vs);

        // Rotate the cycled bands and repaint at the SAME tick. The water
        // TILES legitimately animate with the cycle; only pixels the
        // overlay blended must hold still, so compare the rows BELOW the
        // water block: pure grass + weather blends.
        for (int i = 0; i < 3; i++)
            scr()->do_cycle(0, 1);
        ASSERT_TRUE(do_redraw(vs));
        const std::vector<RGB> after = grab_viewport(vs);
        size_t grass_diffs = 0;
        const int vw = vs->endx - vs->xloc;
        for (size_t i = 0; i < before.size(); i++)
        {
            const int y = static_cast<int>(i) / vw;
            if (y >= 13 * GRID_SIZE && !same(before[i], after[i]))
                grass_diffs++;
        }
        EXPECT_EQ(0u, grass_diffs)
            << "weather blends over grass must not land in cycled palette "
               "bands (kind " << static_cast<int>(kind) << ")";

        // 16 total rotations restore both bands.
        for (int i = 0; i < 13; i++)
            scr()->do_cycle(0, 1);
    }
    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, clouds_drift_when_the_tick_advances)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 2, 1);
    scr()->world().set_weather(WeatherKind::Clouds);

    // Same tick: the overlay is a pure function of (world anchor, tick).
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> frame_a = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> frame_b = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(frame_a, frame_b))
        << "same tick must reproduce the same cloud banks";

    // Advancing the tick (screen::redraw does this once per frame) moves
    // the wind drift, so the banks shift.
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> frame_c = grab_viewport(vs);
    ASSERT_FALSE(rects_equal(frame_a, frame_c))
        << "advancing the render tick must drift the clouds";

    teardown_cloud_scene(vs);
}

// ---- Batch 2: water reflections (shared `reflections` key) + ripples ----

namespace
{

// Fill the base floor's (floor 0) grid with one tile id.
void fill_camera_grid(unsigned char tile)
{
    GameWorld& world = scr()->world();
    const std::size_t cells =
        static_cast<std::size_t>(world.grid.w) * world.grid.h;
    std::fill(world.grid.data.get(), world.grid.data.get() + cells, tile);
}

} // namespace

TEST_F(RenderEffects, water_reflection_draws_on_camera_floor_water)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "off");

    // Single floor of pure water: floor 0 IS the camera floor.
    fill_camera_grid(static_cast<unsigned char>(PIX_WATER1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;

    // OFF: no trace, and the scene is stable frame to frame (baseline).
    cfg.apply_setting("effects", "reflections", "off");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "reflections"))
        << "reflections off must not trace";
    const std::vector<RGB> off_a = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off_b = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off_a, off_b))
        << "reflections off must render byte-identically frame to frame";
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int rect_y = sy + w->sizey();
    const std::vector<RGB> off_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());

    // ON: water mirrors exactly like glass (shared reflective-tile LUT).
    cfg.apply_setting("effects", "reflections", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "reflections floor=0 n=1"))
        << "the soldier must reflect in the water";
    const std::vector<RGB> on_rect =
        grab_rect(sx, rect_y, w->sizex(), w->sizey());
    ASSERT_FALSE(rects_equal(off_rect, on_rect))
        << "water reflection must alter pixels below the walker";

    restore_world(vs);
}

TEST_F(RenderEffects, water_reflection_absent_on_watergrass_edge_tiles)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "off");

    // Edge tiles are part grass: the per-tile LUT must exclude them, so the
    // pre-check skips the blit entirely.
    fill_camera_grid(static_cast<unsigned char>(PIX_WATERGRASS_U));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;

    cfg.apply_setting("effects", "reflections", "off");
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "reflections", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "reflections"))
        << "watergrass edge tiles must not mirror";
    const std::vector<RGB> on = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off, on))
        << "reflections on over edge tiles must render byte-identically";

    restore_world(vs);
}

// Westlands reflective tiles: molten lava and marsh pools mirror entities
// through the same LUT/blit path as water and glass.
TEST_F(RenderEffects, reflection_draws_on_lava_and_marsh)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "off");

    for (const int pix_id : {PIX_LAVA1, PIX_MARSH2})
    {
        prepare_world();
        fill_camera_grid(static_cast<unsigned char>(pix_id));
        walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, w);
        // Flyer: nothing stands ON lava, but a flyer crossing it must still
        // mirror (reflections key on the tile, not on passability).
        w->stats()->set_bit_flags(BIT_FLYING, 1);
        w->setxy(160, 120);
        vs->control = w;

        cfg.apply_setting("effects", "reflections", "off");
        ASSERT_TRUE(do_redraw(vs));
        Sint32 sx = 0, sy = 0;
        ground_anchor(*w, vs, sx, sy);
        const int rect_y = sy + w->sizey();
        const std::vector<RGB> off_rect =
            grab_rect(sx, rect_y, w->sizex(), w->sizey());

        cfg.apply_setting("effects", "reflections", "on");
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_TRUE(trace_contains("effects", "reflections floor=0 n=1"))
            << "the walker must reflect over tile id " << pix_id;
        ASSERT_FALSE(rects_equal(off_rect,
                                 grab_rect(sx, rect_y, w->sizex(), w->sizey())))
            << "reflection must alter pixels below the walker on tile id "
            << pix_id;
        restore_world(vs);
    }
}

// Snow and ash are dry ground: no reflection may draw there.
TEST_F(RenderEffects, reflection_absent_on_snow_and_ash)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "off");

    for (const int pix_id : {PIX_SNOW1, PIX_ASH2})
    {
        prepare_world();
        fill_camera_grid(static_cast<unsigned char>(pix_id));
        walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, w);
        w->setxy(160, 120);
        vs->control = w;

        cfg.apply_setting("effects", "reflections", "off");
        ASSERT_TRUE(do_redraw(vs));
        const std::vector<RGB> off = grab_viewport(vs);

        cfg.apply_setting("effects", "reflections", "on");
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_FALSE(trace_contains("effects", "reflections"))
            << "tile id " << pix_id << " must not mirror";
        ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
            << "reflections on over tile id " << pix_id
            << " must render byte-identically";
        restore_world(vs);
    }
}

// Marsh is thick bog: only a MOVING wader makes ripple rings (playtest bug
// #14 — a standing unit ringed forever); lava makes none (nothing stands on
// it — a flyer hovering over it fails the feet-tile check).
TEST_F(RenderEffects, ripples_draw_on_marsh_only_while_wading_never_on_lava)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "on");

    for (const int pix_id : {PIX_MARSH1, PIX_MARSH2})
    {
        fill_camera_grid(static_cast<unsigned char>(pix_id));
        walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, w);
        w->setxy(160, 120);
        vs->control = w;
        effects_reset_for_testing();
        // Frame 0 primes the motion history; frame 1 still standing: the
        // bog stays quiet.
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_FALSE(trace_contains("effects", "ripples"))
            << "standing on marsh tile id " << pix_id << " must not ripple";
        // Wading (2px per frame) makes rings.
        w->setxy(static_cast<short>(w->xpos() + 2), w->ypos());
        effects_advance_frame();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_TRUE(trace_contains("effects", "ripples floor=0 n=1"))
            << "the moving wader must ripple on marsh tile id " << pix_id;
        // Stopping again silences the bog on the next frame.
        effects_advance_frame();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_FALSE(trace_contains("effects", "ripples"))
            << "a wader that stopped on marsh tile id " << pix_id
            << " must stop rippling";
        scr()->world().delete_objects();
        vs->control = nullptr;
    }

    // Lava: a flyer hovers over it, but the feet tile is not in the ripple
    // set — no rings betray it.
    fill_camera_grid(static_cast<unsigned char>(PIX_LAVA1));
    walker* flyer = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, flyer);
    flyer->stats()->set_bit_flags(BIT_FLYING, 1);
    flyer->setxy(160, 120);
    vs->control = flyer;
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "no ripple rings may draw over lava";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, ripples_draw_rings_under_walker_on_water)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");

    fill_camera_grid(static_cast<unsigned char>(PIX_WATER2));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;

    // OFF: no trace, and the scene is stable frame to frame (baseline).
    cfg.apply_setting("effects", "ripples", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "ripples off must not trace";
    const std::vector<RGB> off_a = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off_b = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(off_a, off_b))
        << "ripples off must render byte-identically frame to frame";
    // Rings center on the ground line below the feet and stay within the
    // largest ellipse (rx 8, ry 4).
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int cx = sx + w->sizex() / 2;
    const int cy = sy + w->sizey();
    const std::vector<RGB> off_box = grab_rect(cx - 9, cy - 5, 19, 11);
    const RGB off_left = px(cx - 12, cy);
    const RGB off_right = px(cx + 12, cy);
    const RGB off_below = px(cx, cy + 6);

    // ON: the trace fires and ring pixels appear inside the feet box only.
    cfg.apply_setting("effects", "ripples", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "ripples floor=0 n=1"))
        << "one walker ripples on the camera floor";
    const std::vector<RGB> on_box = grab_rect(cx - 9, cy - 5, 19, 11);
    ASSERT_FALSE(rects_equal(off_box, on_box))
        << "ripple rings must alter water pixels around the feet";
    ASSERT_TRUE(same(off_left, px(cx - 12, cy)))
        << "no ring pixel may land beyond rx=8 (left)";
    ASSERT_TRUE(same(off_right, px(cx + 12, cy)))
        << "no ring pixel may land beyond rx=8 (right)";
    ASSERT_TRUE(same(off_below, px(cx, cy + 6)))
        << "no ring pixel may land beyond ry=4 (below)";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, ripples_absent_on_grass_and_for_ineligible_walkers)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "on");

    // Dry land: nothing ripples even with the key on, byte-identically.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    effects_reset_for_testing();
    cfg.apply_setting("effects", "ripples", "off");
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    cfg.apply_setting("effects", "ripples", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "feet on grass must not ripple";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "ripples on over grass must render byte-identically";

    // Water floor, but an airborne Living and a Weapon make no rings.
    fill_camera_grid(static_cast<unsigned char>(PIX_WATER1));
    w->set_worldz(8.0f);
    walker* knife = scr()->world().add_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    knife->setxy(200, 120);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "airborne units and weapons must not ripple";

    // Feet back in the water: the soldier ripples, the knife still not.
    w->set_worldz(0.0f);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "ripples floor=0 n=1"))
        << "only the wading soldier ripples";

    // Invisible units must not give themselves away.
    w->set_invisibility_left(50);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "invisible units must not ripple";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, ripples_absent_on_the_levels_under_the_camera)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "on");

    // Water on the bottom level, a grass camera level above it: the wader
    // below the camera must not ripple (its plane never runs the camera
    // pass).
    fill_camera_grid(static_cast<unsigned char>(PIX_WATER1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));

    walker* wader = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, wader);
    walker* watcher = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, watcher);
    vs->control = watcher;

    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "ripples"))
        << "wading below the camera's level must not ripple";

    // Cross-check the negative: camera down on the bottom level -> the
    // wader ripples.
    vs->control = wader;
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "ripples floor=0 n=1"))
        << "the same wader ripples once its level is the camera's";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, ripples_deterministic_and_drift_with_tick)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "off");
    cfg.apply_setting("effects", "ripples", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_WATER3));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs)); // establish camera geometry
    Sint32 sx = 0, sy = 0;
    ground_anchor(*w, vs, sx, sy);
    const int cx = sx + w->sizex() / 2;
    const int cy = sy + w->sizey();

    // 5 ticks always change at least one ring radius (7 radii over a
    // 32-tick period: floor((p+5)*7/32) != floor(p*7/32) for every phase).
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> a0 = grab_rect(cx - 9, cy - 5, 19, 11);
    for (int i = 0; i < 5; i++)
        effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> a5 = grab_rect(cx - 9, cy - 5, 19, 11);
    ASSERT_FALSE(rects_equal(a0, a5))
        << "advancing the render tick must expand the rings";

    // Reset + replay reproduces both frames exactly.
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> b0 = grab_rect(cx - 9, cy - 5, 19, 11);
    ASSERT_TRUE(rects_equal(a0, b0))
        << "tick 0 must replay identically after a reset";
    for (int i = 0; i < 5; i++)
        effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> b5 = grab_rect(cx - 9, cy - 5, 19, 11);
    ASSERT_TRUE(rects_equal(a5, b5))
        << "tick 5 must replay identically after a reset";

    effects_reset_for_testing();
    restore_world(vs);
}

// ---- Batch 2: weather — cloud ground-shadows + rain + lightning ----

namespace
{

// Channel-wise "never lower, strictly brighter in sum": the blend of a
// white-ish source over any pixel with channel headroom.
bool lightened(const RGB& on, const RGB& off)
{
    return on.r >= off.r && on.g >= off.g && on.b >= off.b &&
        (on.r + on.g + on.b) > (off.r + off.g + off.b);
}

size_t count_changed(const std::vector<RGB>& off, const std::vector<RGB>& on)
{
    size_t n = 0;
    for (size_t i = 0; i < off.size(); i++)
        if (!same(off[i], on[i]))
            n++;
    return n;
}

size_t count_lightened(const std::vector<RGB>& off, const std::vector<RGB>& on)
{
    size_t n = 0;
    for (size_t i = 0; i < off.size(); i++)
        if (lightened(on[i], off[i]))
            n++;
    return n;
}

} // namespace

TEST_F(RenderEffects, cloud_ground_shadows_darken_pixels_displaced_from_banks)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Clouds);

    // OFF baseline: the ground shadows ride the Clouds kind.
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "clouds"))
        << "weather off must not trace";
    const std::vector<RGB> off = grab_viewport(vs);

    // ON: banks brighten their own pixels while their ground shadows — the
    // field sampled at the fixed sun offset — darken pixels where no bank
    // floats overhead. The palette tops out at 228, so the white bank blend
    // can never lower a channel: every darkened pixel proves a shadow.
    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "clouds floor=1"))
        << "cloud overlay must trace on the top floor";
    const std::vector<RGB> on = grab_viewport(vs);
    size_t darker = 0, lighter = 0;
    for (size_t i = 0; i < off.size(); i++)
    {
        if (darkened(on[i], off[i]))
            darker++;
        if (lightened(on[i], off[i]))
            lighter++;
    }
    ASSERT_GT(darker, 0u)
        << "ground shadows must darken pixels displaced from the banks";
    ASSERT_GT(lighter, 0u) << "the banks themselves keep brightening pixels";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, rain_streaks_fall_sparsely_full_screen)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Rain);

    // cfg OFF baseline at tick 2 (outside the lightning schedule): no
    // trace, stable frame to frame.
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "weather off must not trace";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "no lightning with the display key off";
    const std::vector<RGB> off = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "weather off must render byte-identically frame to frame";

    // ON at the same tick: streaks over the WHOLE viewport (the wet-mask
    // coupling to the cloud field is gone), still sparse by occupancy.
    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "rain floor=1"))
        << "rain must trace when streaks drew";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "tick 2 sits outside the flash schedule";
    const std::vector<RGB> on = grab_viewport(vs);
    const size_t changed = count_changed(off, on);
    ASSERT_GT(changed, 0u) << "some streak pixels must draw";
    ASSERT_LT(changed, off.size() / 20)
        << "rain must stay sparse (under 5% of the viewport)";
    ASSERT_GT(count_lightened(off, on), 0u)
        << "white streak heads must read as lighter pixels";
    bool blue_shift = false;
    for (size_t i = 0; i < off.size() && !blue_shift; i++)
        blue_shift = !same(off[i], on[i]) && on[i].b > off[i].b;
    ASSERT_TRUE(blue_shift)
        << "streak pixels must shift toward pale blue-white";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// Rain must read as FALLING, not twinkling: the streak is longer than the
// per-tick fall, so most streak pixels are still lit one tick later (the
// streak slides through them). The original 3px/5px-per-tick rain had ZERO
// same-position overlap between frames and read as random glitch pixels.
// Rain falls at a slight ANGLE: the streak field is sheared 1px right per
// 4px down, and the fall translates along that slant. Shifting tick-T's
// rain mask by the slant vector must reproduce tick-T+4's mask far better
// than a straight-down shift does.
TEST_F(RenderEffects, rain_falls_at_a_slant)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level

    const int vw = vs->endx - vs->xloc;
    const auto rain_mask_at_tick = [&](int tick) {
        scr()->world().set_weather(WeatherKind::None);
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> off = grab_viewport(vs);
        scr()->world().set_weather(WeatherKind::Rain);
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> on = grab_viewport(vs);
        std::vector<bool> rain(on.size(), false);
        for (size_t i = 0; i < on.size(); i++)
            rain[i] = !same(off[i], on[i]);
        return rain;
    };

    // Ticks 2 and 6 (both outside the lightning flash window).
    const std::vector<bool> a = rain_mask_at_tick(2);
    const std::vector<bool> b = rain_mask_at_tick(6);
    // 4 ticks at fall speed 3 = 12px down; the 1-in-4 shear adds 3px right.
    const auto shifted_match = [&](int dx, int dy) {
        size_t lit = 0, hit = 0;
        for (size_t i = 0; i < a.size(); i++)
        {
            if (!a[i])
                continue;
            const int x = static_cast<int>(i) % vw + dx;
            const int y = static_cast<int>(i) / vw + dy;
            if (x < 0 || x >= vw || y < 0 ||
                y >= static_cast<int>(a.size()) / vw)
                continue;
            lit++;
            if (b[static_cast<size_t>(y) * static_cast<size_t>(vw) +
                  static_cast<size_t>(x)])
                hit++;
        }
        return lit == 0 ? 0.0 : static_cast<double>(hit) /
                                    static_cast<double>(lit);
    };
    const double along_slant = shifted_match(3, 12);
    const double straight_down = shifted_match(0, 12);
    fprintf(stderr, "  [rain slant] along=%.2f down=%.2f\n", along_slant,
            straight_down);
    EXPECT_GE(along_slant, 0.8)
        << "the rain pattern must translate along the slant vector";
    EXPECT_LT(straight_down, along_slant - 0.3)
        << "a straight-down shift must NOT reproduce the pattern (rain is "
           "angled now)";

    scr()->world().set_weather(WeatherKind::None);
    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, rain_streaks_overlap_frame_to_frame)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Rain);

    // Rain-only pixel sets at ticks 2 and 3 (outside the lightning
    // schedule), each isolated against a weather-off baseline at the same
    // tick.
    const auto rain_pixels_at_tick = [&](int tick) {
        cfg.apply_setting("effects", "weather", "off");
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> off = grab_viewport(vs);
        cfg.apply_setting("effects", "weather", "on");
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> on = grab_viewport(vs);
        std::vector<bool> rain(on.size(), false);
        for (size_t i = 0; i < on.size(); i++)
            rain[i] = !same(off[i], on[i]);
        return rain;
    };

    const std::vector<bool> a = rain_pixels_at_tick(2);
    const std::vector<bool> b = rain_pixels_at_tick(3);
    size_t lit = 0, still_lit = 0;
    for (size_t i = 0; i < a.size(); i++)
        if (a[i])
        {
            lit++;
            if (b[i])
                still_lit++;
        }
    ASSERT_GT(lit, 0u) << "tick 2 must have rain pixels to measure";
    const double overlap =
        static_cast<double>(still_lit) / static_cast<double>(lit);
    fprintf(stderr, "  [rain overlap] %zu/%zu = %.2f\n", still_lit, lit,
            overlap);
    EXPECT_GE(overlap, 0.4)
        << "consecutive frames must relight most streak pixels (falling "
           "motion, not teleporting sparkle)";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, rain_absent_below_top_floor_and_on_single_floor)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");

    // A floor overhead: no rain in the covered space. Tick 0 would flash
    // lightning, so byte-identity here proves the whole weather block gates.
    setup_cloud_scene(vs, 2, 0);
    scr()->world().set_weather(WeatherKind::Rain);
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> covered_off = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "no rain may fall under a floor overhead";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "no lightning under a floor overhead";
    ASSERT_TRUE(rects_equal(covered_off, grab_viewport(vs)))
        << "a Rain kind on a lower floor must render byte-identically";
    teardown_cloud_scene(vs);

    // Indoor single-floor levels have no weather layer at all.
    setup_cloud_scene(vs, 1, 0);
    scr()->world().set_weather(WeatherKind::Rain);
    fill_camera_grid(static_cast<unsigned char>(PIX_CARPET_M));
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> single_off = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "indoor single-floor levels never rain";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "indoor single-floor levels never flash";
    ASSERT_TRUE(rects_equal(single_off, grab_viewport(vs)))
        << "rain on an indoor single-floor level must render byte-identically";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, lightning_flashes_on_schedule_while_raining)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Rain);

    // The schedule flashes ticks 0 (strike) and 1 (afterglow) of each
    // period: both frames trace and brighten (nearly) the whole viewport —
    // the only exceptions are pixels also hit by a blue streak tail.
    for (int tick = 0; tick < 2; tick++)
    {
        cfg.apply_setting("effects", "weather", "off");
        effects_reset_for_testing();
        for (int i = 0; i < tick; i++)
            effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
        const std::vector<RGB> off = grab_viewport(vs);

        cfg.apply_setting("effects", "weather", "on");
        effects_reset_for_testing();
        for (int i = 0; i < tick; i++)
            effects_advance_frame();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_TRUE(trace_contains("effects", "lightning floor=1"))
            << "flash frame " << tick << " must trace";
        const std::vector<RGB> on = grab_viewport(vs);
        ASSERT_GT(count_lightened(off, on), off.size() * 9 / 10)
            << "flash frame " << tick << " must brighten the viewport";
    }

    // Two ticks in the flash is over: rain still falls, no lightning.
    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "tick 2 sits outside the flash schedule";
    ASSERT_TRUE(trace_contains("effects", "rain floor=1"))
        << "rain keeps falling between flashes";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, weather_deterministic_and_rain_falls_with_tick)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    cfg.apply_setting("effects", "shadows", "off");
    cfg.apply_setting("effects", "reflections", "off");
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Rain);

    // Rain only (ticks 2/3 dodge the flash): the streak space scrolls down
    // between ticks, so consecutive ticks differ while one tick repeats.
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> a2 = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(a2, grab_viewport(vs)))
        << "the same tick must reproduce the same streaks";
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> a3 = grab_viewport(vs);
    ASSERT_FALSE(rects_equal(a2, a3))
        << "advancing the render tick must move the rain";

    // The Clouds kind (banks + ground shadows): reset + replay reproduces
    // both frames exactly too (the kinds are exclusive, so swap the world).
    scr()->world().set_weather(WeatherKind::Clouds);
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> b2 = grab_viewport(vs);
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> b3 = grab_viewport(vs);
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(b2, grab_viewport(vs)))
        << "tick 2 must replay identically after a reset";
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(b3, grab_viewport(vs)))
        << "tick 3 must replay identically after a reset";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}


// Kinds are mutually exclusive by design: a Clouds sky never rains or
// flashes (even on the lightning schedule's tick 0), and a Rain sky draws
// no banks or ground shadows. The kind traces are authoritative: Clouds
// traces whenever its branch runs, rain/lightning trace whenever they draw.
TEST_F(RenderEffects, weather_kinds_are_mutually_exclusive)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 2, 1); // top level: gates open

    // Clouds at tick 0 — the tick the Rain schedule would flash lightning.
    scr()->world().set_weather(WeatherKind::Clouds);
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> base0 = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "clouds floor=1"));
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "a Clouds sky must not rain";
    ASSERT_FALSE(trace_contains("effects", "lightning"))
        << "a Clouds sky must not flash even on the schedule tick";
    ASSERT_LT(count_lightened(base0, grab_viewport(vs)), base0.size() * 9 / 10)
        << "no full-viewport lightning blend may fire for Clouds";

    // Rain at tick 2 (outside the flash): streaks but no banks/shadows.
    scr()->world().set_weather(WeatherKind::Rain);
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> base2 = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "rain floor=1"));
    ASSERT_FALSE(trace_contains("effects", "clouds"))
        << "a Rain sky must not draw cloud banks";
    ASSERT_LT(count_changed(base2, grab_viewport(vs)), base2.size() / 20)
        << "bank + shadow blends would change far more than sparse streaks";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// Full-screen rain: the retired build masked streaks to "wet" cloud-field
// regions; a Rain level now rains over the whole open sky. Every viewport
// quadrant must see streak pixels at one tick — a wet mask left dry zones.
TEST_F(RenderEffects, rain_falls_across_the_full_viewport_not_a_wet_mask)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Rain);

    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame(); // tick 2: outside the lightning schedule
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> on = grab_viewport(vs);

    const int vw = static_cast<int>(vs->xview);
    const int vh = static_cast<int>(vs->yview);
    std::array<size_t, 4> quadrant_hits = {};
    for (size_t i = 0; i < off.size(); i++)
    {
        if (same(off[i], on[i]))
            continue;
        const int x = static_cast<int>(i) % vw;
        const int y = static_cast<int>(i) / vw;
        const size_t q = (x >= vw / 2 ? 1u : 0u) + (y >= vh / 2 ? 2u : 0u);
        quadrant_hits[q]++;
    }
    for (size_t q = 0; q < quadrant_hits.size(); q++)
        EXPECT_GT(quadrant_hits[q], 0u)
            << "quadrant " << q << " must see rain (no dry wet-mask zones)";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// ---------------------------------------------------------------------------
// Snow (WeatherKind::Snow): the gentle sibling of rain — 4px streaks at
// 1px/tick, half slant alternating per 32px world-column band, occupancy 3/8,
// no lightning. The rain pins above must keep passing untouched (the shared
// streak path computes bit-identical rain).
// ---------------------------------------------------------------------------

// The engine's streak hash, replicated for the slant-band sign (the test
// derives each 32px column band's lean direction exactly as the shader does).
std::uint32_t test_hash_u32(std::uint32_t v)
{
    v ^= v >> 16;
    v *= 0x7FEB352Du;
    v ^= v >> 15;
    v *= 0x846CA68Bu;
    v ^= v >> 16;
    return v;
}

TEST_F(RenderEffects, snow_streaks_fall_sparsely)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Snow);

    // cfg OFF baseline: no trace, byte-identical frame to frame.
    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "snow"))
        << "weather off must not trace";
    const std::vector<RGB> off = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "weather off must render byte-identically frame to frame";

    // ON: pale streaks over the whole sky, softer than rain (occupancy 3/8
    // x streak 4/64 = ~2.3% lit).
    cfg.apply_setting("effects", "weather", "on");
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "snow floor=1"))
        << "snow must trace when flakes drew";
    ASSERT_FALSE(trace_contains("effects", "rain"))
        << "a Snow sky must not trace rain";
    const std::vector<RGB> on = grab_viewport(vs);
    const size_t changed = count_changed(off, on);
    ASSERT_GT(changed, off.size() / 200)
        << "snow density must exceed 0.5% of the viewport";
    ASSERT_LT(changed, off.size() * 35 / 1000)
        << "snow must stay a soft fall (under 3.5% of the viewport)";
    ASSERT_GT(count_lightened(off, on), 0u)
        << "white flake heads must read as lighter pixels";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

TEST_F(RenderEffects, snow_absent_below_top_floor)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 0); // a level overhead
    scr()->world().set_weather(WeatherKind::Snow);

    cfg.apply_setting("effects", "weather", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> covered_off = grab_viewport(vs);
    cfg.apply_setting("effects", "weather", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "snow"))
        << "no snow may fall under a floor overhead";
    ASSERT_TRUE(rects_equal(covered_off, grab_viewport(vs)))
        << "a Snow kind on a lower floor must render byte-identically";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// Snow must read as FALLING: a 4px streak at 1px/tick relights 3 of its 4
// pixels on the next tick (75% theoretical overlap; rain pins 70%).
TEST_F(RenderEffects, snow_streaks_overlap_frame_to_frame)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Snow);

    const auto snow_pixels_at_tick = [&](int tick) {
        cfg.apply_setting("effects", "weather", "off");
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> off = grab_viewport(vs);
        cfg.apply_setting("effects", "weather", "on");
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> on = grab_viewport(vs);
        std::vector<bool> snow(on.size(), false);
        for (size_t i = 0; i < on.size(); i++)
            snow[i] = !same(off[i], on[i]);
        return snow;
    };

    const std::vector<bool> a = snow_pixels_at_tick(2);
    const std::vector<bool> b = snow_pixels_at_tick(3);
    size_t lit = 0, still_lit = 0;
    for (size_t i = 0; i < a.size(); i++)
        if (a[i])
        {
            lit++;
            if (b[i])
                still_lit++;
        }
    ASSERT_GT(lit, 0u) << "tick 2 must have snow pixels to measure";
    const double overlap =
        static_cast<double>(still_lit) / static_cast<double>(lit);
    fprintf(stderr, "  [snow overlap] %zu/%zu = %.2f\n", still_lit, lit,
            overlap);
    EXPECT_GE(overlap, 0.6)
        << "consecutive frames must relight most flake pixels (drifting "
           "motes, not twinkle)";

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// Snow leans HALF as hard as rain (1px per 8px down) and each 32px
// world-column band alternates lean direction by hash: shifting tick-T's
// mask by each band's own (s, 8) vector must reproduce tick-T+8's mask,
// while a global straight-down shift must not.
TEST_F(RenderEffects, snow_falls_at_a_gentle_slant)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level

    const int vw = vs->endx - vs->xloc;
    const auto snow_mask_at_tick = [&](int tick) {
        scr()->world().set_weather(WeatherKind::None);
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> off = grab_viewport(vs);
        scr()->world().set_weather(WeatherKind::Snow);
        effects_reset_for_testing();
        for (int t = 0; t < tick; t++)
            effects_advance_frame();
        do_redraw(vs);
        const std::vector<RGB> on = grab_viewport(vs);
        std::vector<bool> snow(on.size(), false);
        for (size_t i = 0; i < on.size(); i++)
            snow[i] = !same(off[i], on[i]);
        return snow;
    };

    const std::vector<bool> a = snow_mask_at_tick(2);
    const std::vector<bool> b = snow_mask_at_tick(10); // T + 8
    // 8 ticks at fall speed 1 = 8px down; each band adds its sign's 1px lean.
    const int vh = static_cast<int>(a.size()) / vw;
    const auto match_fraction = [&](bool per_band, int fixed_dx) {
        size_t lit = 0, hit = 0;
        for (size_t i = 0; i < a.size(); i++)
        {
            if (!a[i])
                continue;
            const int x = static_cast<int>(i) % vw;
            const int y = static_cast<int>(i) / vw;
            const int wx = x + static_cast<int>(vs->topx);
            const int s =
                (test_hash_u32(static_cast<std::uint32_t>(wx >> 5)) & 1u)
                    ? 1 : -1;
            const int dx = per_band ? s : fixed_dx;
            const int tx = x + dx;
            const int ty = y + 8;
            if (tx < 0 || tx >= vw || ty < 0 || ty >= vh)
                continue;
            lit++;
            if (b[static_cast<size_t>(ty) * static_cast<size_t>(vw) +
                  static_cast<size_t>(tx)])
                hit++;
        }
        return lit == 0 ? 0.0 : static_cast<double>(hit) /
                                    static_cast<double>(lit);
    };
    const double along_bands = match_fraction(true, 0);
    const double straight_down = match_fraction(false, 0);
    fprintf(stderr, "  [snow slant] bands=%.2f down=%.2f\n", along_bands,
            straight_down);
    EXPECT_GE(along_bands, 0.75)
        << "the snow pattern must translate along each band's slant vector";
    EXPECT_LT(straight_down, along_bands - 0.3)
        << "a straight-down shift must NOT reproduce the pattern (snow "
           "drifts at a gentle slant)";

    scr()->world().set_weather(WeatherKind::None);
    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// No lightning under snow: ticks 0/1 are the Rain flash window; a Snow sky
// crossing the same schedule boundary must neither trace nor flash.
TEST_F(RenderEffects, snow_has_no_lightning)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    setup_cloud_scene(vs, 2, 1); // camera on the TOP level
    scr()->world().set_weather(WeatherKind::Snow);

    for (int tick = 0; tick < 2; tick++)
    {
        cfg.apply_setting("effects", "weather", "off");
        effects_reset_for_testing();
        for (int i = 0; i < tick; i++)
            effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
        const std::vector<RGB> off = grab_viewport(vs);

        cfg.apply_setting("effects", "weather", "on");
        effects_reset_for_testing();
        for (int i = 0; i < tick; i++)
            effects_advance_frame();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_FALSE(trace_contains("effects", "lightning"))
            << "snow must never flash (schedule tick " << tick << ")";
        ASSERT_TRUE(trace_contains("effects", "snow floor=1"))
            << "flakes still fall on the flash-window ticks";
        ASSERT_LT(count_lightened(off, grab_viewport(vs)), off.size() * 9 / 10)
            << "no full-viewport flash blend may fire under snow";
    }

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// All four Westlands terrains are open country: a single-floor map of each
// must vote outdoor so weather reaches it (otherwise the blizzard override
// would never show its own snowfall).
TEST_F(RenderEffects, westlands_terrains_vote_outdoor)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    setup_cloud_scene(vs, 1, 0);
    scr()->world().set_weather(WeatherKind::Clouds);

    for (const int pix_id : {PIX_SNOW1, PIX_LAVA1, PIX_MARSH1, PIX_ASH1,
                             PIX_SNOW2, PIX_LAVA2, PIX_MARSH2, PIX_ASH2})
    {
        fill_camera_grid(static_cast<unsigned char>(pix_id));
        effects_reset_for_testing();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_TRUE(trace_contains("effects", "verdict=1"))
            << "tile id " << pix_id << " must vote outdoor";
        ASSERT_TRUE(trace_contains("effects", "clouds floor=0"))
            << "weather must reach a single-floor map of tile id " << pix_id;
    }

    effects_reset_for_testing();
    teardown_cloud_scene(vs);
}

// The authoritative roll helper: traces kind + seed and reproduces the same
// kind for the same level id under the default-0 test nonce (level-id kinds
// pinned in tests/unit/test_weather.cpp).
TEST_F(RenderEffects, weather_roll_traces_and_is_deterministic_per_level)
{
    GameWorld& world = scr()->world();
    const int saved_id = world.id;

    world.id = 7;
    og::set_weather_roll_sequence(0u);
    trace_clear();
    world.roll_weather();
    ASSERT_TRUE(trace_contains("game", "weather roll=2 seed=7 seq=0"))
        << "the roll site must trace the rolled kind, seed and sequence";
    ASSERT_EQ(WeatherKind::Rain, world.weather());
    og::set_weather_roll_sequence(0u);
    world.roll_weather();
    ASSERT_EQ(WeatherKind::Rain, world.weather())
        << "same (id, nonce, sequence) must reproduce the same kind";

    world.id = 2;
    og::set_weather_roll_sequence(0u);
    world.roll_weather();
    ASSERT_EQ(WeatherKind::Clouds, world.weather());

    world.id = saved_id;
    world.set_weather(WeatherKind::None);
}

// ---- Batch 2: per-entity render store, trails, dust, fire glow ----

namespace
{

// Intent isolation: turn every effects key this pass reads off, then each
// test re-enables only the key under scrutiny.
void all_effects_off()
{
    for (const char* key : {"shadows", "reflections", "weather",
                            "ripples", "trails", "dust", "fire_glow",
                            "depth_fx", "screen_shake", "floor_glide"})
        cfg.apply_setting("effects", key, "off");
}

int world_to_screen_x(const viewscreen* vs, int wx)
{
    return wx - vs->topx + vs->xloc;
}

int world_to_screen_y(const viewscreen* vs, int wy)
{
    return wy - vs->topy + vs->yloc;
}

// The blend of the stable fire orange (palette 234 = 230,109,0 — the
// non-cycled copy of the fire ramp) can only push a pixel toward warm:
// red never drops, blue never rises, and their gap strictly widens.
bool warm_shifted(const RGB& on, const RGB& off)
{
    return on.r >= off.r && on.b <= off.b &&
        (static_cast<int>(on.r) - static_cast<int>(on.b)) >
            (static_cast<int>(off.r) - static_cast<int>(off.b));
}

} // namespace

TEST_F(RenderEffects, render_store_pushes_once_per_tick_prunes_and_resets)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "trails", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* knife = scr()->world().add_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    knife->setxy(200, 120);
    const std::uint32_t id = knife->entity_id();
    ASSERT_NE(0u, id);

    // Only the weapon is tracked (the soldier is no dust candidate on a
    // single-floor level), and a frame tick accepts exactly one push.
    effects_reset_for_testing();
    ASSERT_EQ(0u, effects_store_size());
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(1u, effects_store_size()) << "only the weapon may be tracked";
    ASSERT_EQ(1u, effects_store_depth(id));
    ASSERT_TRUE(do_redraw(vs)); // a second viewport in the same frame
    ASSERT_EQ(1u, effects_store_depth(id))
        << "a second draw in the same tick must not re-push";
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(2u, effects_store_depth(id));

    // Depth caps at the store's ring size (6).
    for (int i = 0; i < 8; i++)
    {
        effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
    }
    ASSERT_EQ(6u, effects_store_depth(id));

    // Prune boundary: an entity idle for exactly 120 ticks survives, one
    // more tick and effects_advance_frame drops it.
    for (int i = 0; i < 120; i++)
        effects_advance_frame();
    ASSERT_EQ(1u, effects_store_size())
        << "120 idle ticks must not prune yet";
    effects_advance_frame();
    ASSERT_EQ(0u, effects_store_size()) << "121 idle ticks must prune";

    // Re-tracked from scratch on the next draw; reset clears everything.
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(1u, effects_store_depth(id))
        << "pruning must have discarded the old history";
    effects_reset_for_testing();
    ASSERT_EQ(0u, effects_store_size());

    restore_world(vs);
}

TEST_F(RenderEffects, trails_draw_fading_dots_behind_moving_weapons)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    // A plain knife (white trail) and a fireball (fire-colored trail), both
    // flying 24px right between the two frames — far enough that the dot at
    // the old position is clear of the sprite at the new one.
    walker* knife = scr()->world().add_ob(Order::Weapon, FAMILY_KNIFE);
    walker* fireball = scr()->world().add_ob(Order::Weapon, FAMILY_FIREBALL);
    ASSERT_NE(nullptr, knife);
    ASSERT_NE(nullptr, fireball);
    ASSERT_NE(nullptr, knife->bmp_data());
    ASSERT_NE(nullptr, fireball->bmp_data());

    // OFF run: fly the weapons, no trace, capture the final frame.
    cfg.apply_setting("effects", "trails", "off");
    effects_reset_for_testing();
    knife->setxy(200, 90);
    fireball->setxy(200, 150);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    knife->setxy(224, 90);
    fireball->setxy(224, 150);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "trails"))
        << "trails off must not trace";
    // Dot anchors: the OLD position centers, in screen coords.
    const int kdot_x = world_to_screen_x(vs, 200 + knife->sizex() / 2);
    const int kdot_y = world_to_screen_y(vs, 90 + knife->sizey() / 2);
    const int fdot_x = world_to_screen_x(vs, 200 + fireball->sizex() / 2);
    const int fdot_y = world_to_screen_y(vs, 150 + fireball->sizey() / 2);
    const RGB off_kdot = px(kdot_x, kdot_y);
    const RGB off_fdot = px(fdot_x, fdot_y);

    // ON run: identical flight, dots appear at the old positions.
    cfg.apply_setting("effects", "trails", "on");
    effects_reset_for_testing();
    knife->setxy(200, 90);
    fireball->setxy(200, 150);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "trails"))
        << "the first frame has no history to trail";
    effects_advance_frame();
    knife->setxy(224, 90);
    fireball->setxy(224, 150);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "trails floor=0 n=2"))
        << "both weapons must leave a dot";
    ASSERT_TRUE(lightened(px(kdot_x, kdot_y), off_kdot))
        << "the knife's white dot must lighten its old position";
    ASSERT_TRUE(warm_shifted(px(fdot_x, fdot_y), off_fdot))
        << "the fireball's dot must burn in fire colors";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, trails_absent_without_motion_and_off_the_camera_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "trails", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* knife = scr()->world().add_ob(Order::Weapon, FAMILY_KNIFE);
    ASSERT_NE(nullptr, knife);
    knife->setxy(200, 120);

    // Stationary weapon: history accumulates but every segment sits closer
    // than 1px to its successor, so no dot may draw.
    cfg.apply_setting("effects", "trails", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    cfg.apply_setting("effects", "trails", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "trails"))
        << "a resting weapon must not trail";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "trails on with a resting weapon must render byte-identically";

    // A weapon on a level below the camera's is never tracked: the pre-pass
    // only pushes and draws on the camera plane's pass.
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    move_to_story(w, 1);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    knife->setxy(224, 120);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "trails"))
        << "a weapon on a lower level must not trail";
    ASSERT_EQ(0u, effects_store_size())
        << "weapons off the camera's level must not enter the store";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, dust_specks_fall_under_movers_on_the_level_above)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // Camera on the bottom level, a mover on the level overhead (invisible:
    // no look-up hold), so the ONLY on-vs-off delta can be its falling dust.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 0, 0);
    ASSERT_NE(nullptr, mover);

    // OFF run: the mover walks 6px right across two frames.
    cfg.apply_setting("effects", "dust", "off");
    effects_reset_for_testing();
    place_in_story(mover, 200, 120);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    place_in_story(mover, 206, 120);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "dust"))
        << "dust off must not trace";
    const std::vector<RGB> off = grab_viewport(vs);

    // ON run: identical walk; the second frame sheds specks.
    cfg.apply_setting("effects", "dust", "on");
    effects_reset_for_testing();
    place_in_story(mover, 200, 120);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "dust"))
        << "the first frame has no motion history yet";
    effects_advance_frame();
    place_in_story(mover, 206, 120);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "dust floor=0 n=1"))
        << "one mover overhead must shed dust";
    const std::vector<RGB> on = grab_viewport(vs);

    // Geometry: every changed pixel sits in the speck column under the
    // mover — center x +/- (6px jitter + 2px speck), y from 10px above its
    // top edge through the 12-step fall.
    const int cx = world_to_screen_x(vs, 206 + mover->sizex() / 2);
    const int top = world_to_screen_y(vs, 120) - 10;
    size_t changed = 0;
    for (size_t i = 0; i < off.size(); i++)
    {
        if (same(off[i], on[i]))
            continue;
        changed++;
        const int x = static_cast<int>(vs->xloc) +
            static_cast<int>(i % static_cast<size_t>(vs->xview));
        const int y = static_cast<int>(vs->yloc) +
            static_cast<int>(i / static_cast<size_t>(vs->xview));
        ASSERT_GE(x, cx - 6) << "speck left of the jitter range at y=" << y;
        ASSERT_LE(x, cx + 7) << "speck right of the jitter range at y=" << y;
        ASSERT_GE(y, top) << "speck above the drop start at x=" << x;
        ASSERT_LE(y, top + 13) << "speck below the fall length at x=" << x;
    }
    ASSERT_GT(changed, 0u) << "at least one speck pixel must draw";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, dust_absent_when_still_on_the_top_level_or_a_lone_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, mover);

    // Standing still overhead: tracked, but no dust shakes loose — and the
    // frames stay byte-identical to dust-off.
    cfg.apply_setting("effects", "dust", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    cfg.apply_setting("effects", "dust", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "dust"))
        << "a motionless walker overhead must not shed dust";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "dust on with a still mover must render byte-identically";
    ASSERT_EQ(1u, effects_store_size())
        << "the still mover is tracked for motion detection";

    // Camera on the TOP level: nothing exists overhead, so a mover on the
    // camera's level sheds nothing.
    move_to_story(w, 1);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    place_in_story(mover, 206, 120);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "dust"))
        << "no dust may fall on the top level";

    // A lone level has nobody overhead by construction.
    restore_world(vs);
    prepare_world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    mover = add_to_story(0, Order::Living, FAMILY_SOLDIER, 206, 120);
    ASSERT_NE(nullptr, mover);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    mover->setxy(212, 120);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "dust"))
        << "a lone level never sheds dust";

    effects_reset_for_testing();
    restore_world(vs);
}

// ---- Falling cue: render-only air-fall transition (shares the dust key) ----

TEST_F(RenderEffects, fall_cue_plays_smear_then_puff_after_an_air_fall)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // Camera on the bottom level, a faller on the level overhead. The sim's
    // air fall is an instant move to the level below (same x/y); the
    // render-only cue must play a short smear + landing puff at the landing
    // spot.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* faller = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, faller);
    const std::uint32_t id = faller->entity_id();
    ASSERT_NE(0u, id);

    // OFF run: the identical fall with the dust key off — no trace, no cue
    // state, capture the landed frame as the byte-identity baseline.
    cfg.apply_setting("effects", "dust", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    take_to_story(faller, TransferKind::Fall, 0); // the instant fall, straight down
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fall_cue"))
        << "dust off must not track or draw falling cues";
    ASSERT_EQ(0u, effects_fall_cue_frames_left(id));
    const std::vector<RGB> off = grab_viewport(vs);

    // ON run: same fall. The landing frame starts an 8-frame cue.
    cfg.apply_setting("effects", "dust", "on");
    effects_reset_for_testing();
    move_to_story(faller, 1);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fall_cue"))
        << "no cue before the drop";
    effects_advance_frame();
    take_to_story(faller, TransferKind::Fall, 0);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fall_cue start id="))
        << "the drop to the level below must start a cue";
    ASSERT_TRUE(trace_contains("effects", "fall_cue floor=0"))
        << "the cue must draw on the landing level";
    ASSERT_EQ(8u, effects_fall_cue_frames_left(id));
    const std::vector<RGB> on = grab_viewport(vs);

    // Geometry: every changed pixel belongs to the smear column above the
    // faller (2px wide around its center x, from kFallCueDropPx + streak
    // above the feet down to the feet). The puff hasn't started yet.
    const int cx = world_to_screen_x(vs, 200 + faller->sizex() / 2);
    const int feet = world_to_screen_y(vs, 120 + faller->sizey());
    size_t changed = 0;
    for (size_t i = 0; i < off.size(); i++)
    {
        if (same(off[i], on[i]))
            continue;
        changed++;
        const int x = static_cast<int>(vs->xloc) +
            static_cast<int>(i % static_cast<size_t>(vs->xview));
        const int y = static_cast<int>(vs->yloc) +
            static_cast<int>(i / static_cast<size_t>(vs->xview));
        ASSERT_GE(x, cx - 2) << "smear pixel left of the column at y=" << y;
        ASSERT_LE(x, cx + 2) << "smear pixel right of the column at y=" << y;
        ASSERT_GE(y, feet - 24 - 10) << "smear pixel above the drop at x=" << x;
        ASSERT_LE(y, feet) << "smear pixel below the feet at x=" << x;
    }
    ASSERT_GT(changed, 0u) << "the landing frame must draw smear pixels";

    // The last three cue frames add the landing puff: pixels appear beside
    // the smear column (the expanding ring reaches rx=8 around the feet).
    for (int i = 0; i < 6; i++)
        effects_advance_frame();
    ASSERT_EQ(2u, effects_fall_cue_frames_left(id));
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fall_cue floor=0"));
    const std::vector<RGB> puff = grab_viewport(vs);
    bool puff_ring_pixel = false;
    for (size_t i = 0; i < off.size(); i++)
    {
        if (same(off[i], puff[i]))
            continue;
        const int x = static_cast<int>(vs->xloc) +
            static_cast<int>(i % static_cast<size_t>(vs->xview));
        if (x < cx - 3 || x > cx + 3)
            puff_ring_pixel = true;
    }
    ASSERT_TRUE(puff_ring_pixel)
        << "the landing puff must spread wider than the smear column";

    // Played out: the cue expires, draws nothing, and is pruned.
    for (int i = 0; i < 2; i++)
        effects_advance_frame();
    ASSERT_EQ(0u, effects_fall_cue_frames_left(id));
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fall_cue"))
        << "an expired cue must not draw";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "after the cue expires the scene must match the dust-off baseline";

    effects_reset_for_testing();
    restore_world(vs);
}

namespace
{
// A viewport narrower than the world canvas, so "past its right edge" is
// real canvas: x 8..98, y 8..128. A marker band just right of the edge
// (x 98..114) proves an effect never paints outside its own viewport.
constexpr short kClipX = 8, kClipY = 8, kClipW = 90, kClipH = 120;
constexpr unsigned char kClipMarker = 200;

struct ClipViewport
{
    viewscreen* vs;
    explicit ClipViewport(viewscreen* v) : vs(v)
    {
        vs->resize(kClipX, kClipY, kClipW, kClipH);
        vs->topx = 0;
        vs->topy = 0;
    }
    ~ClipViewport() { scr()->relayout_views(); }
    ClipViewport(const ClipViewport&) = delete;
    ClipViewport& operator=(const ClipViewport&) = delete;

    void paint_band() const
    {
        scr()->fastbox(vs->endx, vs->yloc, 16, vs->yview, kClipMarker);
    }
    // Pixels of the band that no longer read back as the marker.
    int band_changed() const
    {
        int changed = 0;
        const int want = canonical_palette_index(kClipMarker);
        for (int y = vs->yloc; y < vs->endy; ++y)
            for (int x = vs->endx; x < vs->endx + 16; ++x)
            {
                int actual = -1;
                scr()->get_pixel(x, y, &actual);
                if (actual != want)
                    ++changed;
            }
        return changed;
    }
};
} // namespace

// Z-stair chevrons are clipped to their viewport: a stair tile straddling
// the right edge paints its inside half and nothing past the edge.
TEST_F(RenderEffects, stair_chevrons_never_paint_past_the_viewport_edge)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
    ClipViewport clip(vs);
    ASSERT_EQ(98, vs->endx);

    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    // Tile column 5 spans screen x 88..103: it straddles endx = 98.
    for (int gy = 1; gy < 6; ++gy)
        world.grid.data[static_cast<std::size_t>(5 + world.grid.w * gy)] =
            static_cast<unsigned char>(PIX_ZSTAIR_UP);

    scr()->clearbuffer();
    clip.paint_band();
    EXPECT_TRUE(draw_stair_overlays(vs, world.grid))
        << "the inside half of the straddling stairs still paints";
    EXPECT_EQ(0, clip.band_changed())
        << "no chevron pixel may land past the viewport edge";
}

// Falling dust is clipped to its viewport: a mover overhead whose speck
// column straddles the right edge sheds specks inside only.
TEST_F(RenderEffects, falling_dust_never_paints_past_the_viewport_edge)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
    ClipViewport clip(vs);

    walker* mover = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, mover);
    // Speck column centre (x + sizex/2 on screen) one pixel inside endx:
    // the +/-6px jitter puts specks on both sides of the edge.
    const int x_end = vs->endx - 1 - vs->xloc - mover->sizex() / 2;
    effects_reset_for_testing();
    mover->setxy(static_cast<short>(x_end - 6), static_cast<short>(60));
    EXPECT_FALSE(draw_walker_dust(*mover, vs)) << "no motion history yet";
    effects_advance_frame();
    mover->setxy(static_cast<short>(x_end), static_cast<short>(60));

    scr()->clearbuffer();
    clip.paint_band();
    bool drew = false;
    // Every stagger phase over one fall period, so both sides of the edge
    // see specks.
    for (std::uint32_t f = 0; f < 36; ++f)
    {
        drew = draw_walker_dust(*mover, vs) || drew;
        effects_advance_frame();
        mover->setxy(static_cast<short>(x_end + (f % 2 == 0 ? 6 : 0)), static_cast<short>(60));
    }
    EXPECT_TRUE(drew) << "the mover sheds dust inside the viewport";
    EXPECT_EQ(0, clip.band_changed())
        << "no dust speck may land past the viewport edge";
    effects_reset_for_testing();
}

// The fall cue's smear is clipped to its viewport: a landing whose smear
// column sits on the right edge paints its inside pixel column only.
TEST_F(RenderEffects, fall_cue_smear_never_paints_past_the_viewport_edge)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene_guard(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");

    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* faller = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, faller);
    const std::uint32_t id = faller->entity_id();

    // Start the cue exactly as fall_cue_plays_smear_then_puff_after_an_air_fall.
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    take_to_story(faller, TransferKind::Fall, 0);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(8u, effects_fall_cue_frames_left(id)) << "setup: the cue runs";

    ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
    ClipViewport clip(vs);
    // The smear is 2px wide at x = head_wx - 1 - topx + xloc; put its left
    // pixel on the last inside column.
    const int head_wx = 200 + faller->sizex() / 2;
    vs->topx = static_cast<Sint32>(head_wx - 1 + vs->xloc - (vs->endx - 1));
    vs->topy = 0;
    scr()->clearbuffer();
    clip.paint_band();
    EXPECT_TRUE(draw_fall_cues(vs, world)) << "the inside smear column paints";
    EXPECT_EQ(0, clip.band_changed())
        << "no smear pixel may land past the viewport edge";
    effects_reset_for_testing();
}

TEST_F(RenderEffects, fall_cue_absent_for_stair_descents_teleports_and_dust_off)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, mover);
    const std::uint32_t id = mover->entity_id();

    // Each move drops the mover straight down to the spot under it, where a
    // fall lands: what the mission tells of the move, not where it lands,
    // decides. A stair step down, a pad and a script's move start no cue.
    const std::pair<const char*, TransferKind> told[] = {
        {"a stair step down", TransferKind::Stair},
        {"a pad", TransferKind::Pad},
        {"a script's move", TransferKind::Script},
    };
    for (const auto& [name, kind] : told)
    {
        SCOPED_TRACE(name);
        move_to_story(mover, 1, 200, 120);
        effects_reset_for_testing();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        effects_advance_frame();
        take_to_story(mover, kind, 0);
        ASSERT_TRUE(do_redraw(vs));
        EXPECT_FALSE(trace_contains("effects", "fall_cue"))
            << "only a fall plays the cue";
        EXPECT_EQ(0u, effects_fall_cue_frames_left(id));
    }

    // A move nothing tells of waits for word while the mission's clock
    // stands still, and is no fall once the clock moves on without it.
    GameWorld& world = scr()->world();
    const std::uint32_t saved_tick = world.tick_count_;
    move_to_story(mover, 1, 200, 120);
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    move_to_story(mover, 0);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(effects_level_move_waiting(id)) << "the change waits for word";
    effects_advance_frame();
    ++world.tick_count_;
    ASSERT_TRUE(do_redraw(vs));
    world.tick_count_ = saved_tick;
    EXPECT_FALSE(effects_level_move_waiting(id)) << "the clock moved on without word";
    EXPECT_FALSE(trace_contains("effects", "fall_cue"))
        << "a move nothing told of is no fall";
    EXPECT_EQ(0u, effects_fall_cue_frames_left(id));

    // Dust off: the whole pass is gated — the identical fall scene renders
    // byte-identically to a baseline with no fall machinery at all.
    move_to_story(mover, 1, 200, 120);
    cfg.apply_setting("effects", "dust", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    take_to_story(mover, TransferKind::Fall, 0);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    // Replay with dust on but WITHOUT a change of level: no cue, identical
    // too.
    cfg.apply_setting("effects", "dust", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fall_cue"))
        << "no change of level: no cue";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "dust on without a fall must render byte-identically";

    effects_reset_for_testing();
    restore_world(vs);
}

// ---------------------------------------------------------------------------
// Upper-floor shadow pass (the DEFAULT multifloor look): solid tiles of
// floors above the camera cast flat SE-offset footprint shadows and entities
// up there cast blob shadows; holding KEY_LOOKUP ADDS the floors above as
// faint ghosts (the only way to see them). Floors BELOW the camera always
// render depth-faded, held or not; single-floor stays byte-identical.
// ---------------------------------------------------------------------------

TEST_F(RenderEffects, overhang_shadow_darkens_the_camera_level_under_solid_tiles_above)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_AIR));

    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    // All-air level above: no shadow pass output, remember the clean frame.
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("render", "overhang_shadow"))
        << "an all-air level above must cast nothing";
    const std::vector<RGB> air = grab_viewport(vs);

    // Solidify a 2x2 tile block on the level above, to the right of the
    // camera center.
    PixieData& upper = story(1).grid;
    const Sint32 gi = (vs->topx + vs->xview / 2 + 48) / GRID_SIZE;
    const Sint32 gj = (vs->topy + vs->yview / 2) / GRID_SIZE;
    ASSERT_GE(gi, 0);
    ASSERT_GE(gj, 0);
    ASSERT_LT(gi + 1, static_cast<Sint32>(upper.w));
    ASSERT_LT(gj + 1, static_cast<Sint32>(upper.h));
    for (Sint32 j = gj; j <= gj + 1; j++)
        for (Sint32 i = gi; i <= gi + 1; i++)
            upper.data[static_cast<std::size_t>(i + static_cast<Sint32>(upper.w) * j)] =
                static_cast<unsigned char>(PIX_GRASS1);

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("render", "overhang_shadow floor=1"))
        << "solid tiles above must cast the overhang shadow";
    ASSERT_FALSE(trace_contains("render", "blob_shadow"))
        << "no entities live on the level above";
    const std::vector<RGB> on = grab_viewport(vs);

    auto rect_index = [&](int wx, int wy) -> size_t
    {
        const int sx = world_to_screen_x(vs, wx) - static_cast<int>(vs->xloc);
        const int sy = world_to_screen_y(vs, wy) - static_cast<int>(vs->yloc);
        EXPECT_GE(sx, 0);
        EXPECT_LT(sx, static_cast<int>(vs->xview));
        EXPECT_GE(sy, 0);
        EXPECT_LT(sy, static_cast<int>(vs->yview));
        return static_cast<size_t>(sy) * static_cast<size_t>(vs->xview) +
            static_cast<size_t>(sx);
    };

    // Interior of the footprint (block center + the 1-story SE offset of
    // 2px): a flat darkened blend, never dithered away (14px from any rim).
    const size_t inside =
        rect_index(gi * GRID_SIZE + GRID_SIZE + 2, gj * GRID_SIZE + GRID_SIZE + 2);
    ASSERT_TRUE(darkened(on[inside], air[inside]))
        << "the footprint interior must darken under a solid tile above";
    // Well away from the block the level above is still air: untouched.
    const size_t outside =
        rect_index((gi - 4) * GRID_SIZE + 8, gj * GRID_SIZE + 8);
    ASSERT_TRUE(same(on[outside], air[outside]))
        << "pixels under AIR above must not darken";

    restore_world(vs);
}

TEST_F(RenderEffects, overhang_coverage_mask_is_pixel_identical_to_legacy_queries)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();

    // A stack of three with nobody in it: tile footprints only, no blobs.
    GameWorld& world = scr()->world();
    stack_stories(3, static_cast<unsigned char>(PIX_AIR));
    vs->control = nullptr;
    vs->current_floor_ = 0;
    scr()->set_active_canvas(CanvasTarget::World);

    // Irregular, different silhouettes on both levels above exercise joined
    // interiors, holes, checkerboard rims and the twice-darkened 4px band.
    for (Sint32 f = 1; f <= 2; ++f)
    {
        PixieData& grid = story(static_cast<int>(f)).grid;
        for (Sint32 gj = 0; gj < static_cast<Sint32>(grid.h); ++gj)
            for (Sint32 gi = 0; gi < static_cast<Sint32>(grid.w); ++gi)
                if (((gi * 7 + gj * 11 + f * 3) % 7) < 4)
                    grid.data[static_cast<std::size_t>(gi + static_cast<Sint32>(grid.w) * gj)] =
                        static_cast<unsigned char>(PIX_GRASS1);
    }

    const Sint32 saved_topx = vs->topx;
    const Sint32 saved_topy = vs->topy;
    const Sint32 view_width = vs->endx - vs->xloc;
    const Sint32 view_height = vs->endy - vs->yloc;
    const Sint32 world_width = static_cast<Sint32>(story(1).grid.w) * GRID_SIZE;
    const Sint32 world_height = static_cast<Sint32>(story(1).grid.h) * GRID_SIZE;
    const std::array<std::pair<Sint32, Sint32>, 4> camera_origins = {{
        {-7, -5},
        {3, 11},
        {GRID_SIZE - 4, GRID_SIZE + 1},
        {world_width - view_width + 3, world_height - view_height + 2},
    }};

    auto seed_canvas = [&]()
    {
        for (Sint32 vy = 0; vy < view_height; ++vy)
            for (Sint32 vx = 0; vx < view_width; ++vx)
                scr()->pointb(vs->xloc + vx, vs->yloc + vy,
                              static_cast<unsigned char>(
                                  16 + ((vx * 13 + vy * 29) % 200)));
    };

    for (const auto& [topx, topy] : camera_origins)
    {
        SCOPED_TRACE(testing::Message() << "camera=" << topx << "," << topy);
        vs->topx = topx;
        vs->topy = topy;

        seed_canvas();
        EXPECT_TRUE(draw_upper_floor_shadows(vs, DrawPlanes(world)));
        const std::vector<RGB> masked = grab_viewport(vs);
        const UpperFloorShadowMaskStats stats =
            upper_floor_shadow_mask_stats_for_testing();

        // Repaint the exact same target, then run the removed implementation's
        // coverage lambda and draw order verbatim as a reference renderer.
        seed_canvas();
        for (Sint32 f = 1; f <= 2; ++f)
        {
            const Sint32 offset = f * 2;
            const PixieData& grid = story(static_cast<int>(f)).grid;
            const Sint32 gw = static_cast<Sint32>(grid.w);
            const Sint32 gh = static_cast<Sint32>(grid.h);
            auto legacy_covered = [&](Sint32 wx, Sint32 wy)
            {
                const Sint32 sx = wx - offset;
                const Sint32 sy = wy - offset;
                if (sx < 0 || sy < 0)
                    return false;
                const Sint32 gi = sx / GRID_SIZE;
                const Sint32 gj = sy / GRID_SIZE;
                if (gi >= gw || gj >= gh)
                    return false;
                return grid.data[static_cast<std::size_t>(gi + gw * gj)] !=
                    static_cast<unsigned char>(PIX_AIR);
            };

            for (Sint32 y = vs->yloc; y < vs->endy; ++y)
            {
                const Sint32 wy = y - vs->yloc + vs->topy;
                for (Sint32 x = vs->xloc; x < vs->endx; ++x)
                {
                    const Sint32 wx = x - vs->xloc + vs->topx;
                    if (!legacy_covered(wx, wy))
                        continue;
                    const bool rim = !legacy_covered(wx - 1, wy) ||
                        !legacy_covered(wx + 1, wy) ||
                        !legacy_covered(wx, wy - 1) ||
                        !legacy_covered(wx, wy + 1);
                    if (rim && (((x + y) & 1) != 0))
                        continue;
                    scr()->pointb(x, y, PURE_BLACK, 70);
                    const bool band = !legacy_covered(wx - 4, wy) ||
                        !legacy_covered(wx + 4, wy) ||
                        !legacy_covered(wx, wy - 4) ||
                        !legacy_covered(wx, wy + 4);
                    if (band)
                        scr()->pointb(x, y, PURE_BLACK, 50);
                }
            }
        }
        const std::vector<RGB> legacy = grab_viewport(vs);
        EXPECT_TRUE(rects_equal(masked, legacy))
            << "expanded mask must preserve every legacy blend and dither";

        EXPECT_EQ(static_cast<std::size_t>(2) *
                      static_cast<std::size_t>(view_width + 8) *
                      static_cast<std::size_t>(view_height + 8),
                  stats.expanded_mask_pixels);
        EXPECT_GT(stats.shadowed_pixels, 0u);
        EXPECT_GT(stats.source_tile_probes, 0u);
        EXPECT_GT(stats.replaced_coverage_queries,
                  stats.source_tile_probes * 100u)
            << "the mask must replace hundreds of repeated per-pixel grid "
               "coverage evaluations per source-tile probe";
    }

    vs->topx = saved_topx;
    vs->topy = saved_topy;
    restore_world(vs);
}

TEST_F(RenderEffects, blob_shadow_marks_a_walker_above_on_the_camera_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // An all-AIR level above isolates the blob: no overhang footprints, and
    // without the look-up hold the sprite above itself is never drawn.
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_AIR));

    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("render", "blob_shadow"))
        << "nobody is upstairs yet";
    const std::vector<RGB> before = grab_viewport(vs);

    walker* upper = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, upper);

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("render", "blob_shadow floor=1 n=1"))
        << "the upstairs walker must cast one blob shadow";
    const std::vector<RGB> after = grab_viewport(vs);

    // Every changed pixel is a darkened blob pixel inside the squashed
    // footprint: anchor + the 1-story SE offset (2px), height <= 1/3 of the
    // sprite rising from one row below the feet, 2px trimmed off each side.
    const Sint32 spritew = upper->sizex();
    const Sint32 spriteh = upper->sizey();
    const int bx0 = world_to_screen_x(vs, 200) + 2 + 2;
    const int bx1 = world_to_screen_x(vs, 200) + 2 + static_cast<int>(spritew) - 2;
    const int feet = world_to_screen_y(vs, 120) + 2 + static_cast<int>(spriteh);
    const int by0 = feet - (static_cast<int>(spriteh) + 2) / 3;
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); i++)
    {
        if (same(before[i], after[i]))
            continue;
        changed++;
        const int x = static_cast<int>(vs->xloc) +
            static_cast<int>(i % static_cast<size_t>(vs->xview));
        const int y = static_cast<int>(vs->yloc) +
            static_cast<int>(i / static_cast<size_t>(vs->xview));
        ASSERT_GE(x, bx0) << "blob pixel left of the trimmed footprint, y=" << y;
        ASSERT_LT(x, bx1) << "blob pixel right of the trimmed footprint, y=" << y;
        ASSERT_GE(y, by0) << "blob pixel above the squashed height, x=" << x;
        ASSERT_LE(y, feet) << "blob pixel below the feet row, x=" << x;
        ASSERT_TRUE(darkened(after[i], before[i]))
            << "a blob pixel must darken, (" << x << "," << y << ")";
    }
    ASSERT_GT(changed, 0u) << "the blob shadow must touch at least one pixel";

    restore_world(vs);
}

TEST_F(RenderEffects, look_up_hold_swaps_shadow_frame_for_ghost_frame)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // Camera on the middle level of three so BOTH ghost effects exist: the
    // faded level below and the ghost level above (with an air hole).
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(3, static_cast<unsigned char>(PIX_GRASS1));
    fill_story(1, static_cast<unsigned char>(PIX_COBBLE_1));
    PixieData& top = story(2).grid;
    top.data[static_cast<std::size_t>(5 + static_cast<Sint32>(top.w) * 5)] =
        static_cast<unsigned char>(PIX_AIR);

    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* below = add_to_story(0, Order::Living, FAMILY_SOLDIER, 140, 100);
    ASSERT_NE(nullptr, below);
    walker* above = add_to_story(2, Order::Living, FAMILY_SOLDIER, 190, 130);
    ASSERT_NE(nullptr, above);

    // Default (no hold): the standing presentation — levels BELOW the camera
    // already faded (the fade never needs the hold), the level above absent,
    // its solid tiles shadow-cast instead.
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("render", "overhang_shadow floor=2"));
    EXPECT_FALSE(vs->ghost_hold_override_);
    EXPECT_EQ(255, vs->floor_render_alpha(1)) << "camera plane opaque";
    EXPECT_EQ(255 - static_cast<int>(viewscreen::kFloorBelowAlphaStep),
              static_cast<int>(vs->floor_render_alpha(0)))
        << "the level below fades even with the look-up key released";
    const std::vector<RGB> shadow_frame = grab_viewport(vs);

    // HOLD the look-up key: ADDS the level above as a ghost.
    KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
    SessionKeyStateGuard keystates;
    keystates.set(SDLK_V, true);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("render", "overhang_shadow"))
        << "the held frame draws the ghost above, not the shadow pass";
    EXPECT_TRUE(vs->ghost_hold_override_)
        << "redraw must latch the hold for the floor_top extension";
    // Pin the held rendering: camera plane opaque, the level below one fade
    // step down (identical to the released frame), the level above at the
    // ghost alpha.
    EXPECT_EQ(255, vs->floor_render_alpha(1));
    EXPECT_EQ(255 - static_cast<int>(viewscreen::kFloorBelowAlphaStep),
              static_cast<int>(vs->floor_render_alpha(0)));
    EXPECT_EQ(static_cast<int>(viewscreen::kFloorGhostAlpha),
              static_cast<int>(vs->floor_render_alpha(2)));
    const std::vector<RGB> ghost_frame = grab_viewport(vs);
    ASSERT_FALSE(rects_equal(ghost_frame, shadow_frame))
        << "ghost and shadow presentations must render differently";

    // Held frames replay byte-identically (the pinned ghost rendering).
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(ghost_frame, grab_viewport(vs)))
        << "a second held frame must equal the first byte for byte";

    // Release: straight back to the shadow look, byte for byte (the fade
    // below is in BOTH frames — only the ghost above comes and goes).
    keystates.set(SDLK_V, false);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_FALSE(vs->ghost_hold_override_);
    ASSERT_TRUE(rects_equal(shadow_frame, grab_viewport(vs)))
        << "releasing the key must restore the default shadow frame";

    restore_world(vs);
}

TEST_F(RenderEffects, single_floor_renders_byte_identical_in_all_floor_view_modes)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("render", "overhang_shadow"))
        << "single-floor worlds short-circuit the shadow pass";
    const std::vector<RGB> baseline = grab_viewport(vs);

    KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
    SessionKeyStateGuard keystates;
    keystates.set(SDLK_V, true);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(baseline, grab_viewport(vs)))
        << "single-floor: the look-up hold must change nothing";

    restore_world(vs);
}

TEST_F(RenderEffects, fire_glow_warms_pixels_around_fire_entities)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* fireball = scr()->world().add_ob(Order::Weapon, FAMILY_FIREBALL);
    ASSERT_NE(nullptr, fireball);
    fireball->setxy(220, 120);
    ASSERT_NE(nullptr, fireball->bmp_data());
    // Probe geometry below assumes the glow kernel (radius 12) reaches past
    // the sprite: the probes sit 2px outside the sprite but inside the rim.
    ASSERT_LE(fireball->sizex(), 18);
    ASSERT_LE(fireball->sizey(), 18);
    // An explosion FX glows through the same post-pass (fxlist coverage).
    walker* boom = scr()->world().add_ob(Order::FX, FAMILY_EXPLOSION);
    ASSERT_NE(nullptr, boom);
    boom->setxy(80, 60);

    // OFF: no trace, stable frames; remember the pixel below the fireball.
    cfg.apply_setting("effects", "fire_glow", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fire_glow"))
        << "fire glow off must not trace";
    // Map AFTER the first redraw: it pans the camera onto the control, and
    // world_to_screen reads the settled topx/topy.
    const int cx = world_to_screen_x(vs, 220 + fireball->sizex() / 2);
    const int cy = world_to_screen_y(vs, 120 + fireball->sizey() / 2);
    const std::vector<RGB> off_a = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(off_a, grab_viewport(vs)))
        << "fire glow off must render byte-identically frame to frame";
    const RGB off_below = px(cx, cy + 10);

    // ON: both fire entities glow; grass below the fireball warms.
    cfg.apply_setting("effects", "fire_glow", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fire_glow floor=0 n=2"))
        << "the fireball and the explosion must both glow";
    ASSERT_TRUE(warm_shifted(px(cx, cy + 10), off_below))
        << "the glow must warm the ground below the fireball";

    // The glow follows the worldz raise: lifted 20px, it reaches beside the
    // airborne sprite and no longer touches the ground ring.
    fireball->set_worldz(20.0f);
    const int side_x = cx + fireball->sizex() / 2 + 2;
    cfg.apply_setting("effects", "fire_glow", "off");
    ASSERT_TRUE(do_redraw(vs));
    const RGB off_side = px(side_x, cy - 20);
    const RGB off_ground = px(cx, cy + 10);
    cfg.apply_setting("effects", "fire_glow", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fire_glow floor=0 n=2"));
    ASSERT_TRUE(warm_shifted(px(side_x, cy - 20), off_side))
        << "the raised glow must reach beside the airborne fireball";
    ASSERT_TRUE(same(off_ground, px(cx, cy + 10)))
        << "the raised glow must leave the ground ring untouched";
    fireball->set_worldz(0.0f);

    effects_reset_for_testing();
    restore_world(vs);
}

// Pins the REFINED flicker: the glow breathes (slow triangle + per-cycle
// jitter) instead of re-rolling at frame rate. Old behavior jumped up to
// 30% of the kernel between frames and fails the per-frame bound here.
TEST_F(RenderEffects, fire_glow_breathes_smoothly_instead_of_strobing)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "fire_glow", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* fireball = scr()->world().add_ob(Order::Weapon, FAMILY_FIREBALL);
    ASSERT_NE(nullptr, fireball);
    fireball->setxy(220, 120);
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs)); // settle the camera before mapping
    const int cx = world_to_screen_x(vs, 220 + fireball->sizex() / 2);
    const int cy = world_to_screen_y(vs, 120 + fireball->sizey() / 2);

    // Sum the red channel over a 13px row through the glow's lower ring
    // (outside the sprite): amplifies the flicker signal ~13x over one
    // pixel while the static grass background cancels frame to frame.
    const auto row_sum_r = [&]() {
        int sum = 0;
        for (int dx = -6; dx <= 6; dx++)
            sum += px(cx + dx, cy + 10).r;
        return sum;
    };

    int prev = row_sum_r();
    int max_step = 0;
    int lo = prev, hi = prev;
    // 96 ticks covers two full fast-pulse cycles (48 ticks each), so the
    // full pulse amplitude lands in the window regardless of the entity's
    // phase offset, plus most of one slow swell.
    for (int t = 1; t <= 96; t++)
    {
        effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
        const int cur = row_sum_r();
        max_step = std::max(max_step, std::abs(cur - prev));
        lo = std::min(lo, cur);
        hi = std::max(hi, cur);
        prev = cur;
    }
    fprintf(stderr, "  [glow pulse] max_step=%d swing=%d\n", max_step, hi - lo);
    EXPECT_LE(max_step, 30)
        << "per-frame glow change must stay gentle (strobe regression)";
    // Pins PERCEPTIBILITY, not just presence: the retired ±5%/1.8s single
    // wave read as static in-game; the dual-triangle pulse must swing far
    // enough to be plainly visible. (Threshold calibrated empirically —
    // see the printed swing.)
    EXPECT_GE(hi - lo, 60)
        << "the glow's pulse must be clearly visible across the window";

    effects_reset_for_testing();
    restore_world(vs);
}

// The glow (and fire trail dots) must paint with the STATIC fire ramp copy
// (palette 234), not COLOR_FIRE=224: 224 is ORANGE_START, the first index of
// the band do_cycle rotates every cycle tick in-game, and a glow painted
// with it strobes at the cycle rate regardless of how smooth the alpha is.
TEST_F(RenderEffects, fire_glow_color_survives_palette_cycling)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "fire_glow", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* fireball = scr()->world().add_ob(Order::Weapon, FAMILY_FIREBALL);
    ASSERT_NE(nullptr, fireball);
    fireball->setxy(220, 120);
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs)); // settle the camera before mapping
    const int cx = world_to_screen_x(vs, 220 + fireball->sizex() / 2);
    const int cy = world_to_screen_y(vs, 120 + fireball->sizey() / 2);

    // The glow ring row below the sprite (the sprite itself legitimately
    // uses the cycled fire band — its shimmer is the game's fire animation,
    // so only probe OUTSIDE the sprite where pure glow lands on grass).
    const auto ring_row = [&]() {
        std::vector<RGB> row;
        for (int dx = -6; dx <= 6; dx++)
            row.push_back(px(cx + dx, cy + 10));
        return row;
    };

    const std::vector<RGB> before = ring_row();
    // Rotate the cycled palette bands (orange 8-wide, water 16-wide) a few
    // steps, redraw at the SAME tick, and the glow must not change color.
    for (int i = 0; i < 3; i++)
        scr()->do_cycle(0, 1);
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> after = ring_row();
    bool equal = before.size() == after.size();
    for (size_t i = 0; equal && i < before.size(); i++)
        equal = same(before[i], after[i]);
    EXPECT_TRUE(equal)
        << "the glow ring must not shift color when the palette bands cycle";

    // 16 total rotations return both bands to identity (16 is a multiple of
    // the orange band's 8 and equals the water band's 16).
    for (int i = 0; i < 13; i++)
        scr()->do_cycle(0, 1);

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, fire_glow_deterministic_flicker_and_camera_level_gate)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "fire_glow", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* fireball = scr()->world().add_ob(Order::Weapon, FAMILY_FIREBALL);
    ASSERT_NE(nullptr, fireball);
    fireball->setxy(220, 120);
    ASSERT_TRUE(do_redraw(vs)); // establish camera geometry
    const int cx = world_to_screen_x(vs, 220 + fireball->sizex() / 2);
    const int cy = world_to_screen_y(vs, 120 + fireball->sizey() / 2);

    // Deterministic: the same tick reproduces the glow box exactly, and a
    // reset + replay reproduces it again.
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> a2 = grab_rect(cx - 14, cy - 14, 29, 29);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(a2, grab_rect(cx - 14, cy - 14, 29, 29)))
        << "the same tick must reproduce the same flicker";
    effects_reset_for_testing();
    effects_advance_frame();
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(a2, grab_rect(cx - 14, cy - 14, 29, 29)))
        << "tick 2 must replay identically after a reset";

    // The flicker drifts with the tick: within a handful of frames the glow
    // box must change at least once.
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> t0 = grab_rect(cx - 14, cy - 14, 29, 29);
    bool flickered = false;
    for (int t = 1; t <= 16 && !flickered; t++)
    {
        effects_advance_frame();
        ASSERT_TRUE(do_redraw(vs));
        flickered = !rects_equal(t0, grab_rect(cx - 14, cy - 14, 29, 29));
    }
    ASSERT_TRUE(flickered) << "the glow must flicker as the tick advances";

    // Camera-level gate: with the camera a level above, the fireball's
    // plane never runs the post-pass — no trace, byte-identical on-vs-off.
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    move_to_story(w, 1);
    cfg.apply_setting("effects", "fire_glow", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);
    cfg.apply_setting("effects", "fire_glow", "on");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "fire_glow"))
        << "a fire entity below the camera's level must not glow";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "fire glow below the camera's level must render byte-identically";

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, depth_fx_tint_cools_the_pixels_of_the_level_below)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    // No look-up hold anywhere in this test: the fade-below plane layer that
    // carries the tint renders unconditionally, so depth tint is visible in
    // NORMAL play whenever an air hole exposes a lower level.

    // A stack of two; the camera's level has one air hole at grid (5,5) —
    // world px 80..95 — revealing the faded bottom level's composite
    // beneath it.
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    PixieData& top = story(1).grid;
    top.data[static_cast<std::size_t>(5 + top.w * 5)] = static_cast<unsigned char>(PIX_AIR);
    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    // OFF: no trace; capture the content below through the hole.
    cfg.apply_setting("effects", "depth_fx", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "depth_fx"))
        << "depth_fx off must not trace";
    const int hx = world_to_screen_x(vs, 88);
    const int hy = world_to_screen_y(vs, 88);
    const RGB off = px(hx, hy);
    ASSERT_TRUE(off.r > 0 || off.g > 0)
        << "the air hole must reveal visible content of the level below";

    // ON: the below composite blends toward the cold blue-grey target —
    // this must be a PERCEPTIBLE hue shift, not just a dimming. On pure
    // grass (b == 0) the blue channel must actually RISE (the retired
    // multiplicative mod could never do that, which made the "tint"
    // invisible on green terrain).
    cfg.apply_setting("effects", "depth_fx", "tint");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "depth_fx mode=1 floor=0"))
        << "the level below's composite must be tinted";
    const RGB on = px(hx, hy);
    ASSERT_LT(on.g, off.g) << "green must fall toward the cold target";
    ASSERT_GT(static_cast<int>(on.b), static_cast<int>(off.b) + 10)
        << "blue must visibly rise toward the cold target (perceptible hue)";
    const int off_blue_share = static_cast<int>(off.b) * 100 /
        std::max(1, off.r + off.g + off.b);
    const int on_blue_share = static_cast<int>(on.b) * 100 /
        std::max(1, on.r + on.g + on.b);
    ASSERT_GT(on_blue_share, off_blue_share + 5)
        << "the pixel of the level below must read COLDER (larger blue share)";

    // CHARACTERS on the level below tint too: they are drawn INTO the same
    // composited layer as the tiles, so the cold cast covers everything on
    // that level — pin it on a sprite pixel (the soldier's red armor).
    walker* below_guy = add_to_story(0, Order::Living, FAMILY_SOLDIER, 80, 80);
    ASSERT_NE(nullptr, below_guy);
    cfg.apply_setting("effects", "depth_fx", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    // Find a strong red sprite pixel through the hole.
    int sx = -1, sy = -1;
    int best_redness = 0;
    RGB sprite_off;
    for (int dy = -10; dy <= 10; dy++)
        for (int dx = -10; dx <= 10; dx++)
        {
            const RGB c = px(hx + dx, hy + dy);
            const int redness = static_cast<int>(c.r) - static_cast<int>(c.b);
            if (c.r > 80 && redness > best_redness)
            {
                sx = hx + dx;
                sy = hy + dy;
                sprite_off = c;
                best_redness = redness;
            }
        }
    ASSERT_GE(sx, 0) << "the soldier below must be visible in the hole";
    cfg.apply_setting("effects", "depth_fx", "tint");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const RGB sprite_on = px(sx, sy);
    ASSERT_LT(sprite_on.r, sprite_off.r)
        << "the sprite below's red must fall toward the cold target";
    ASSERT_GT(static_cast<int>(sprite_on.b), static_cast<int>(sprite_off.b) + 10)
        << "the sprite below must gain blue: characters tint too";

    // Deterministic: a reset + replay reproduces the tinted probe box.
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> box = grab_rect(hx - 4, hy - 4, 9, 9);
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(box, grab_rect(hx - 4, hy - 4, 9, 9)))
        << "the tinted composite must replay identically";

    restore_world(vs);
}

// REGRESSION PIN: lower levels seen through PIX_AIR holes must render
// depth-faded (and depth-tintable) in NORMAL play — no look-up hold anywhere
// in this test. Latching the fade-below layer behind the hold once made
// lower planes render opaque and full-brightness through air holes.
TEST_F(RenderEffects, lower_level_fades_and_tints_without_look_up)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // Lone-level baseline: the same grass field the hole will expose,
    // rendered opaque at full brightness (camera on it).
    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs)); // settle the camera before world_to_screen
    ASSERT_TRUE(do_redraw(vs));
    // Probe box centered on world (88,88): grid cell (5,5), world px 80..95.
    const int hx = world_to_screen_x(vs, 88);
    const int hy = world_to_screen_y(vs, 88);
    const std::vector<RGB> flat = grab_rect(hx - 4, hy - 4, 9, 9);

    // A stack of 3, camera on TOP: one air hole in the camera's level
    // exposes level 1 one story down (uniform grass, so the parallax
    // shift/scale of the composite below still samples grass in the probe
    // box).
    stack_stories(3, static_cast<unsigned char>(PIX_GRASS1));
    PixieData& top = story(2).grid;
    top.data[static_cast<std::size_t>(5 + top.w * 5)] = static_cast<unsigned char>(PIX_AIR);
    move_to_story(w, 2);

    cfg.apply_setting("effects", "depth_fx", "off");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_FALSE(vs->ghost_hold_override_) << "nothing holds the look-up key";
    const std::vector<RGB> faded = grab_rect(hx - 4, hy - 4, 9, 9);
    auto sums = [](const std::vector<RGB>& v, long& r, long& g, long& b)
    {
        r = g = b = 0;
        for (const RGB& c : v)
        {
            r += c.r;
            g += c.g;
            b += c.b;
        }
    };
    long fr = 0, fg = 0, fb = 0, dr = 0, dg = 0, db = 0;
    sums(flat, fr, fg, fb);
    sums(faded, dr, dg, db);
    ASSERT_GT(dr + dg + db, 0L)
        << "the air hole must reveal visible (not black) content below";
    ASSERT_LT(dr + dg + db, (fr + fg + fb) * 9 / 10)
        << "the lower level must render DARKER than the same grass rendered "
           "as a lone level: the depth fade must not need the look-up hold";

    // Depth tint on: the same released frame goes cold (green falls, blue
    // share rises) — the tint rides the always-on fade layer.
    cfg.apply_setting("effects", "depth_fx", "tint");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "depth_fx mode=1 floor=1"))
        << "the exposed level below must composite tinted without any hold";
    const std::vector<RGB> tinted = grab_rect(hx - 4, hy - 4, 9, 9);
    long tr = 0, tg = 0, tb = 0;
    sums(tinted, tr, tg, tb);
    ASSERT_LT(tg, dg) << "green must fall toward the cold target";
    const long off_blue_share = db * 100 / std::max(1L, dr + dg + db);
    const long on_blue_share = tb * 100 / std::max(1L, tr + tg + tb);
    ASSERT_GT(on_blue_share, off_blue_share + 5)
        << "the exposed lower level must read COLDER under depth_fx tint";

    restore_world(vs);
}

TEST_F(RenderEffects, plane_layer_failure_fades_tiles_and_walkers_in_direct_fallback)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "depth_fx", "off");

    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* camera = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, camera);
    camera->setxy(160, 120);
    vs->control = camera;
    ASSERT_TRUE(do_redraw(vs)); // settle camera/viewport
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> opaque_terrain = grab_viewport(vs);
    const int frame_w = static_cast<int>(vs->xview);

    // Expose the bottom level through an all-air camera level, then force
    // the source allocation seam to fail. The lower terrain must remain
    // visible but use its depth alpha; the failed layer must never be
    // treated as active.
    stack_stories(2, static_cast<unsigned char>(PIX_AIR));
    move_to_story(camera, 1);
    const int first_fallbacks =
        scr()->floor_layer_fallback_count_for_testing();
    scr()->fail_next_floor_layer_allocation_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(first_fallbacks + 1,
              scr()->floor_layer_fallback_count_for_testing());
    EXPECT_TRUE(trace_contains(
        "render", "floor_layer_fallback reason=allocation"));
    EXPECT_FALSE(scr()->floor_layer_redirect_active_for_testing());
    const std::vector<RGB> faded_terrain = grab_viewport(vs);

    bool found_dim_terrain = false;
    for (int y = 32; y < 64 && !found_dim_terrain; ++y)
        for (int x = 32; x < 64 && !found_dim_terrain; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame_w) + static_cast<std::size_t>(x);
            found_dim_terrain = darkened(faded_terrain[index],
                                         opaque_terrain[index]);
        }
    ASSERT_TRUE(found_dim_terrain)
        << "direct fallback terrain must stay visible and depth-faded";

    // Add an actor to that lower level and force the same fallback again.
    // Capture a final lone-level frame as its opaque reference (the camera
    // back down, the level above unlinked), then find one sprite pixel
    // proving the fallback actor is visible but not opaque.
    walker* below = add_to_story(0, Order::Living, FAMILY_SOLDIER, 80, 80);
    ASSERT_NE(nullptr, below);
    scr()->fail_next_floor_layer_allocation_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> faded_with_walker = grab_viewport(vs);
    EXPECT_FALSE(scr()->floor_layer_redirect_active_for_testing());

    move_to_story(camera, 0);
    world.above_link = GameWorld::StackLink{};
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> opaque_with_walker = grab_viewport(vs);

    Sint32 sx = 0, sy = 0;
    ground_anchor(*below, vs, sx, sy);
    bool found_faded_walker = false;
    for (int y = 0; y < below->sizey() && !found_faded_walker; ++y)
        for (int x = 0; x < below->sizex() && !found_faded_walker; ++x)
        {
            const int px_x = static_cast<int>(sx) + x - static_cast<int>(vs->xloc);
            const int px_y = static_cast<int>(sy) + y - static_cast<int>(vs->yloc);
            if (px_x < 0 || px_y < 0 || px_x >= frame_w ||
                px_y >= static_cast<int>(vs->yview))
                continue;
            const std::size_t index =
                static_cast<std::size_t>(px_y) * static_cast<std::size_t>(frame_w) + static_cast<std::size_t>(px_x);
            found_faded_walker =
                !same(opaque_with_walker[index], opaque_terrain[index]) &&
                !same(faded_with_walker[index], faded_terrain[index]) &&
                !same(faded_with_walker[index], opaque_with_walker[index]);
        }
    ASSERT_TRUE(found_faded_walker)
        << "fallback walker must draw with its plane's alpha: visible, never opaque";

    restore_world(vs);
}

TEST_F(RenderEffects, depth_fx_leaves_ghost_levels_above_untinted)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    // Ghost levels above exist only under the look-up hold now: hold
    // KEY_LOOKUP for the whole scene.
    KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
    SessionKeyStateGuard keystates;
    keystates.set(SDLK_V, true);

    // Camera on level 1 of a stack of 3: level 0 composites tinted, level 2
    // ghosts above through the SAME cached layer surface right after it.
    // The hole-free opaque camera level fully occludes the tinted level 0,
    // so the frame may differ from the untinted run ONLY if floor_layer_end
    // leaked the color mod into the ghost composite.
    stack_stories(3, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;

    cfg.apply_setting("effects", "depth_fx", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> off = grab_viewport(vs);

    cfg.apply_setting("effects", "depth_fx", "tint");
    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "depth_fx mode=1 floor=0"))
        << "the occluded level below still composites tinted";
    ASSERT_FALSE(trace_contains("effects", "depth_fx mode=1 floor=2"))
        << "ghost levels above the camera must never tint";
    ASSERT_TRUE(rects_equal(off, grab_viewport(vs)))
        << "a leaked color mod would tint the ghost level above";

    restore_world(vs);
}

namespace
{

// The shared depth-fx scene: camera on the top of a stack of 3, an air hole
// at grid (5,5) punched through BOTH upper levels, so the probe box reads
// the bottom level two stories down (the strongest treatment). The MIDDLE
// level's hole is widened to 3x3 cells: its rim (which composites at a
// different fade alpha and parallax scale) stays well clear of the probe
// box, so every probed pixel belongs to the bottom level's composite over
// the black-cleared base. Returns the hole-centre screen coords in hx/hy.
void setup_depth_fx_scene(viewscreen* vs, int& hx, int& hy)
{
    stack_stories(3, static_cast<unsigned char>(PIX_GRASS1));
    PixieData& mid = story(1).grid;
    for (int j = 4; j <= 6; j++)
        for (int i = 4; i <= 6; i++)
            mid.data[static_cast<std::size_t>(i + mid.w * j)] = static_cast<unsigned char>(PIX_AIR);
    PixieData& top = story(2).grid;
    top.data[static_cast<std::size_t>(5 + top.w * 5)] = static_cast<unsigned char>(PIX_AIR);
    walker* w = add_to_story(2, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs)); // settle the camera before world_to_screen
    hx = world_to_screen_x(vs, 88);
    hy = world_to_screen_y(vs, 88);
}

// One deterministic frame of the scene at effects tick `tick` under depth
// mode `mode` ("" = leave the key ABSENT), returning the hole probe box.
std::vector<RGB> depth_fx_frame(viewscreen* vs, const char* mode,
                                std::uint32_t tick, int hx, int hy)
{
    if (*mode)
        cfg.apply_setting("effects", "depth_fx", mode);
    else
        cfg.data["effects"].erase("depth_fx");
    effects_reset_for_testing();
    for (std::uint32_t t = 0; t < tick; t++)
        effects_advance_frame();
    do_redraw(vs);
    return grab_rect(hx - 6, hy - 6, 13, 13);
}

} // namespace

// The headline animation pin: fog is the only depth mode whose pixels move
// with the effects frame tick — tint/haze/mist render the same bytes at
// tick 0 and tick 8, fog does not.
TEST_F(RenderEffects, depth_fx_fog_animates_while_the_other_modes_hold_still)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    int hx = 0, hy = 0;
    setup_depth_fx_scene(vs, hx, hy);

    for (const char* mode : {"tint", "haze", "mist"})
    {
        const std::vector<RGB> t0 = depth_fx_frame(vs, mode, 0, hx, hy);
        const std::vector<RGB> t8 = depth_fx_frame(vs, mode, 8, hx, hy);
        ASSERT_TRUE(rects_equal(t0, t8))
            << "mode '" << mode << "' must be static across the frame tick";
    }

    trace_clear();
    const std::vector<RGB> f0 = depth_fx_frame(vs, "fog", 0, hx, hy);
    ASSERT_TRUE(trace_contains("effects", "depth_fx mode=4 floor=0"))
        << "fog must treat the bottom floor's composite";
    ASSERT_TRUE(trace_contains("effects", "depth_fx mode=4 floor=1"))
        << "fog must treat the middle floor's composite";
    const std::vector<RGB> f8 = depth_fx_frame(vs, "fog", 8, hx, hy);
    ASSERT_FALSE(rects_equal(f0, f8))
        << "fog must DRIFT: 8 ticks later the patches have moved";
    // Deterministic: replaying tick 0 reproduces frame 0 exactly.
    ASSERT_TRUE(rects_equal(f0, depth_fx_frame(vs, "fog", 0, hx, hy)))
        << "the fog frame must replay byte-identically at the same tick";

    restore_world(vs);
}

// An ABSENT effects/depth_fx key must render exactly the default, fog —
// the runtime mirror of the cfg loader's default/migration.
TEST_F(RenderEffects, depth_fx_absent_key_renders_as_fog)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    int hx = 0, hy = 0;
    setup_depth_fx_scene(vs, hx, hy);

    const std::vector<RGB> fog = depth_fx_frame(vs, "fog", 4, hx, hy);
    const std::vector<RGB> absent = depth_fx_frame(vs, "", 4, hx, hy);
    ASSERT_TRUE(rects_equal(fog, absent))
        << "a missing depth_fx key must render byte-identical to fog";
    // ...and a junk value falls back to the default too, instead of
    // rendering as some accidental mode.
    const std::vector<RGB> junk = depth_fx_frame(vs, "purple", 4, hx, hy);
    ASSERT_TRUE(rects_equal(fog, junk))
        << "an unrecognized depth_fx value must read as the default (fog)";

    restore_world(vs);
}

// Scene-level mist pin: through the air hole, every pixel of the mist frame
// is either the untouched off-frame pixel or ONE exact mist color — no
// alpha-blended in-betweens anywhere, and the checkerboard density lands
// near its nominal share.
TEST_F(RenderEffects, depth_fx_mist_scene_has_no_blended_in_between_colors)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    int hx = 0, hy = 0;
    setup_depth_fx_scene(vs, hx, hy);

    const std::vector<RGB> off = depth_fx_frame(vs, "off", 0, hx, hy);
    const std::vector<RGB> mist = depth_fx_frame(vs, "mist", 0, hx, hy);
    ASSERT_EQ(off.size(), mist.size());
    int changed = 0;
    RGB mist_color{};
    for (std::size_t i = 0; i < mist.size(); i++)
    {
        if (same(mist[i], off[i]))
            continue;
        if (changed == 0)
            mist_color = mist[i];
        else
            ASSERT_TRUE(same(mist[i], mist_color))
                << "every misted pixel must be the SAME exact color (index "
                << i << "): the dither never blends";
        changed++;
    }
    // Two stories down = the (x+y)&1 checkerboard: about half the box.
    // (The box is 169 px; the composite's parallax scale can slide a couple
    // of border pixels in or out, so pin a loose band around 50%.)
    ASSERT_GT(changed, static_cast<int>(mist.size()) * 3 / 10)
        << "the 2-story checkerboard must mist roughly half the hole";
    ASSERT_LT(changed, static_cast<int>(mist.size()) * 7 / 10)
        << "mist must never flood the hole solid";

    restore_world(vs);
}

// Single-floor levels must render byte-identically in EVERY depth mode: the
// below-floor layer path never runs, so the selector cannot touch a classic
// level no matter its value.
TEST_F(RenderEffects, depth_fx_single_floor_byte_identity_in_every_mode)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    GameWorld& world = scr()->world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    walker* w = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs)); // settle the camera

    cfg.apply_setting("effects", "depth_fx", "off");
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> base = grab_viewport(vs);

    for (const char* mode : {"tint", "haze", "mist", "fog"})
    {
        cfg.apply_setting("effects", "depth_fx", mode);
        effects_reset_for_testing();
        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_FALSE(trace_contains("effects", "depth_fx"))
            << "mode '" << mode << "' must never trace on a single floor";
        ASSERT_TRUE(rects_equal(base, grab_viewport(vs)))
            << "mode '" << mode
            << "' must render a single-floor level byte-identically";
    }

    restore_world(vs);
}

TEST_F(RenderEffects, screen_shake_jolts_the_frame_and_restores_the_camera)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();

    // The default random-grass grid gives the frame texture, so any 1-2px
    // camera jolt must change pixels.
    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* boom = scr()->world().add_ob(Order::FX, FAMILY_EXPLOSION);
    ASSERT_NE(nullptr, boom);
    boom->setxy(200, 100);

    // Find a tick whose jitter is nonzero (the hash may land on (0,0)).
    effects_reset_for_testing();
    int dx = 0, dy = 0;
    for (int t = 0; t < 32 && dx == 0 && dy == 0; t++)
    {
        effects_screen_shake_offset(1, dx, dy);
        if (dx == 0 && dy == 0)
            effects_advance_frame();
    }
    ASSERT_TRUE(dx != 0 || dy != 0) << "no jolting tick within 32 frames";

    // OFF at that tick: no trace; baseline frame + camera.
    cfg.apply_setting("effects", "screen_shake", "off");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "screen_shake"))
        << "screen shake off must not trace";
    const std::vector<RGB> off = grab_viewport(vs);
    const Sint32 topx_off = vs->topx;
    const Sint32 topy_off = vs->topy;

    // ON at the same tick with the identical world: the frame jolts, and
    // topx/topy come back restored after the draw.
    cfg.apply_setting("effects", "screen_shake", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "screen_shake s=1"))
        << "one detonation shakes at strength 1";
    ASSERT_FALSE(rects_equal(off, grab_viewport(vs)))
        << "the jolted frame must differ from the unshaken frame";
    ASSERT_EQ(topx_off, vs->topx) << "topx must be restored after the draw";
    ASSERT_EQ(topy_off, vs->topy) << "topy must be restored after the draw";

    // The published render sample reports the UNSHAKEN camera even while
    // the frame jolts (net render sampling must not see the shake).
    og::runtime::reset_runtime_trace_capture_state();
    const bool saved_active = og::runtime::current_session->gameplay_active_;
    og::runtime::current_session->gameplay_active_ = true;
    cfg.apply_setting("effects", "screen_shake", "off");
    ASSERT_TRUE(do_redraw(vs));
    const auto plain = og::runtime::latest_runtime_render_sample();
    cfg.apply_setting("effects", "screen_shake", "on");
    ASSERT_TRUE(do_redraw(vs));
    const auto shook = og::runtime::latest_runtime_render_sample();
    og::runtime::current_session->gameplay_active_ = saved_active;
    ASSERT_TRUE(plain.has_value());
    ASSERT_TRUE(shook.has_value());
    ASSERT_EQ(plain->camera_topx, shook->camera_topx);
    ASSERT_EQ(plain->camera_topy, shook->camera_topy);
    ASSERT_EQ(plain->camera_topx_float, shook->camera_topx_float);
    ASSERT_EQ(plain->camera_topy_float, shook->camera_topy_float);

    // Determinism: the same tick reproduces the jolted frame exactly, and
    // the offset sequence replays after a reset, bounded by the strength.
    const std::vector<RGB> shaken = grab_viewport(vs);
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(shaken, grab_viewport(vs)))
        << "the same tick must reproduce the same jolt";
    std::vector<std::pair<int, int>> seq;
    effects_reset_for_testing();
    for (int t = 0; t < 16; t++)
    {
        effects_screen_shake_offset(2, dx, dy);
        ASSERT_GE(dx, -2);
        ASSERT_LE(dx, 2);
        ASSERT_GE(dy, -2);
        ASSERT_LE(dy, 2);
        seq.emplace_back(dx, dy);
        effects_advance_frame();
    }
    bool varied = false;
    for (const auto& p : seq)
        varied = varied || p != seq[0];
    ASSERT_TRUE(varied) << "the jitter must vary across 16 ticks";
    effects_reset_for_testing();
    for (int t = 0; t < 16; t++)
    {
        effects_screen_shake_offset(2, dx, dy);
        ASSERT_EQ(seq[static_cast<size_t>(t)].first, dx);
        ASSERT_EQ(seq[static_cast<size_t>(t)].second, dy);
        effects_advance_frame();
    }
    effects_screen_shake_offset(0, dx, dy);
    ASSERT_EQ(0, dx);
    ASSERT_EQ(0, dy);

    effects_reset_for_testing();
    restore_world(vs);
}

TEST_F(RenderEffects, screen_shake_gates_editor_other_levels_and_off_screen)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "screen_shake", "on");

    walker* w = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* boom = scr()->world().add_ob(Order::FX, FAMILY_EXPLOSION);
    ASSERT_NE(nullptr, boom);
    boom->setxy(200, 100);

    // Park the tick on a nonzero jitter so a missing gate WOULD move pixels.
    effects_reset_for_testing();
    int dx = 0, dy = 0;
    for (int t = 0; t < 32 && dx == 0 && dy == 0; t++)
    {
        effects_screen_shake_offset(1, dx, dy);
        if (dx == 0 && dy == 0)
            effects_advance_frame();
    }
    ASSERT_TRUE(dx != 0 || dy != 0) << "no jolting tick within 32 frames";

    // The level editor's authoring view: never shakes.
    vs->editor_authoring_view_ = true;
    cfg.apply_setting("effects", "screen_shake", "off");
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> authoring_frame = grab_viewport(vs);
    cfg.apply_setting("effects", "screen_shake", "on");
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    vs->editor_authoring_view_ = false;
    ASSERT_FALSE(trace_contains("effects", "screen_shake"))
        << "the level editor's authoring view must not shake";
    ASSERT_TRUE(rects_equal(authoring_frame, grab_viewport(vs)))
        << "the authoring view must render byte-identically with shake on";

    // A detonation in another level of the stack does not reach the camera.
    GameWorld& world = scr()->world();
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    move_to_story(w, 1); // camera on the level above; the boom stays below
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "screen_shake"))
        << "a detonation below the camera's level must not shake";

    // Nor does one outside the viewport, in the camera's own level.
    walker* far_boom = add_to_story(1, Order::FX, FAMILY_EXPLOSION, 600, 700);
    ASSERT_NE(nullptr, far_boom); // far off the ~(16..336, 36..236) view rect
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("effects", "screen_shake"))
        << "an off-screen detonation must not shake";

    // An ARMED thief bomb (FAMILY_BOMB, fuse burning) must NOT add shake:
    // one explosion + one armed bomb on-screen jolt at strength 1, not 2.
    // (The bomb's detonation spawns a FAMILY_EXPLOSION child that shakes.)
    // Back in the lone bottom level with the first boom.
    move_to_story(w, 0);
    world.above_link = GameWorld::StackLink{};
    walker* armed_bomb = world.add_ob(Order::FX, FAMILY_BOMB);
    ASSERT_NE(nullptr, armed_bomb);
    armed_bomb->setxy(170, 90);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "screen_shake s=1"))
        << "an armed bomb must not shake — only its explosion child does";

    // Three on-screen explosions cap the strength at 2.
    walker* boom2 = world.add_ob(Order::FX, FAMILY_EXPLOSION);
    walker* boom3 = world.add_ob(Order::FX, FAMILY_EXPLOSION);
    ASSERT_NE(nullptr, boom2);
    ASSERT_NE(nullptr, boom3);
    boom2->setxy(190, 140);
    boom3->setxy(210, 130);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "screen_shake s=2"))
        << "multiple explosions cap the shake at strength 2";

    effects_reset_for_testing();
    restore_world(vs);
}

// ---------------------------------------------------------------------------
// The glide: the continuous-Z camera dolly across classified moves between
// the levels of a stack (docs/floor-glide-design.md). cfg "effects"
// floor_glide, default ON.
//
// Trigger recipe used throughout: the classifier baselines an entity's level
// once per effects_frame_tick, so a glide needs (1) a settled redraw that
// baselines the tracker, (2) one frame-clock advance, (3) an in-place move
// to the level above or below + redraw — that redraw is the trigger frame
// (frames_left == N-1, camera feedback at render frame i = 1). Later redraws
// at a frozen tick advance the glide one render frame each (the S8
// staleness rung tolerates a tick diff <= 2, and 0 always passes). No wall
// clock anywhere.
// ---------------------------------------------------------------------------

namespace
{

// A grass stack of `stories` levels (1: the session world alone) and the
// control walker standing still at (160,120) on story `control_story`.
walker* setup_glide_world(viewscreen* vs, int stories, int control_story)
{
    prepare_world();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    if (stories > 1)
        stack_stories(stories, static_cast<unsigned char>(PIX_GRASS1));
    walker* control =
        add_to_story(control_story, Order::Living, FAMILY_SOLDIER, 160, 120);
    if (control == nullptr)
        return nullptr;
    vs->control = control;
    return control;
}

// Stamp `pix` on story `f`'s grid at the walker's center cell: the stair it
// takes, drawn where it stands. The glide reads the kind of move from what
// the mission tells (take_to_story), never from this tile.
void put_tile_under(const walker* w, int f, unsigned char pix)
{
    PixieData& g = story(f).grid;
    const Sint32 cx =
        (static_cast<Sint32>(w->xpos()) + w->sizex() / 2) / GRID_SIZE;
    const Sint32 cy =
        (static_cast<Sint32>(w->ypos()) + w->sizey() / 2) / GRID_SIZE;
    g.data[static_cast<std::size_t>(cx + static_cast<Sint32>(g.w) * cy)] = pix;
}

// One redraw snaps whatever glide state the viewscreen carried over (S8's
// unsigned staleness wraps after effects_reset_for_testing), settles the
// camera, and first-sights the fall tracker; the second redraw re-baselines
// on a steady frame; the final advance leaves the NEXT in-place move between
// levels exactly 1 tick fresh — classifiable — when the caller redraws.
void settle_glide_baseline(viewscreen* vs)
{
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
}

// The render sample publishes only for viewport 0 during active gameplay.
struct GameplayActiveGuard
{
    bool prev;
    GameplayActiveGuard()
        : prev(og::runtime::current_session->gameplay_active_)
    {
        og::runtime::current_session->gameplay_active_ = true;
    }
    ~GameplayActiveGuard()
    {
        og::runtime::current_session->gameplay_active_ = prev;
    }
    GameplayActiveGuard(const GameplayActiveGuard&) = delete;
    GameplayActiveGuard& operator=(const GameplayActiveGuard&) = delete;
};

} // namespace

// 10.2-1: the headline OFF byte-identity pair. (a) two identical cfg-off
// stair crossings render byte-identically frame for frame; (b) the cfg-on
// run diverges on at least one mid-glide frame while OFF never activates.
TEST_F(RenderEffects, glide_off_is_byte_identical_and_on_diverges)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    // One stair-up crossing, replayed identically: grab the trigger frame
    // and the 7 frames after it (mid-glide when ON: N = 16).
    const auto run = [&](const char* mode, std::vector<std::vector<RGB>>* out,
                         bool expect_active) {
        cfg.apply_setting("effects", "floor_glide", mode);
        move_to_story(control, 0, 160, 120);
        settle_glide_baseline(vs);
        take_to_story(control, TransferKind::Stair, 1); // the in-place Z-stair step
        out->clear();
        for (int f = 0; f < 8; f++)
        {
            ASSERT_TRUE(do_redraw(vs));
            if (!expect_active)
            {
                ASSERT_EQ(0, vs->floor_glide_frames_left())
                    << mode << " run must never activate, frame " << f;
            }
            out->push_back(grab_viewport(vs));
        }
        if (expect_active)
        {
            ASSERT_GT(vs->floor_glide_frames_left(), 0)
                << "the ON run must still be mid-glide at frame 8 of 16";
        }
    };

    std::vector<std::vector<RGB>> off_a, off_b, on;
    run("off", &off_a, false);
    run("off", &off_b, false);
    ASSERT_EQ(off_a.size(), off_b.size());
    for (size_t f = 0; f < off_a.size(); f++)
        ASSERT_TRUE(rects_equal(off_a[f], off_b[f]))
            << "cfg-off replays must be byte-identical, frame " << f;

    run("on", &on, true);
    bool diverged = false;
    for (size_t f = 0; f < on.size(); f++)
        diverged = diverged || !rects_equal(off_a[f], on[f]);
    ASSERT_TRUE(diverged)
        << "the ON run must differ from OFF on some mid-glide frame";

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-2: lone-level structural gate (S2). cfg ON renders byte-identically
// to cfg OFF on a level that is one plane.
TEST_F(RenderEffects, glide_lone_level_structural_gate)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();

    GameWorld& world = scr()->world();
    walker* control = setup_glide_world(vs, 1, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    const auto run = [&](const char* mode,
                         std::vector<std::vector<RGB>>* out) {
        cfg.apply_setting("effects", "floor_glide", mode);
        control->setxy(120, 120);
        settle_glide_baseline(vs);
        out->clear();
        for (int f = 0; f < 4; f++)
        {
            // Stride across the stair tile: the only would-be trigger a
            // lone level can offer.
            control->setxy(static_cast<std::int32_t>(120 + f * 8),
                           std::int32_t{120});
            effects_advance_frame();
            ASSERT_TRUE(do_redraw(vs));
            ASSERT_EQ(0, vs->floor_glide_frames_left())
                << mode << " run frame " << f;
            out->push_back(grab_viewport(vs));
        }
    };
    std::vector<std::vector<RGB>> off, on;
    run("off", &off);
    run("on", &on);
    ASSERT_EQ(off.size(), on.size());
    for (size_t f = 0; f < off.size(); f++)
        ASSERT_TRUE(rects_equal(off[f], on[f]))
            << "lone-level ON must equal OFF byte for byte, frame " << f;

    // Driven through the trigger helper directly with cfg ON: one plane
    // snaps, its camera plane 0.
    cfg.apply_setting("effects", "floor_glide", "on");
    settle_glide_baseline(vs);
    vs->update_floor_glide(world, control);
    EXPECT_EQ(0, vs->floor_glide_frames_left());
    EXPECT_EQ(0, vs->current_floor_) << "S2 snaps current_floor_ to the one plane";
    EXPECT_EQ(0, vs->floor_glide_cause());

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-3: endpoint exactness — the no-pop pin. Frame N of a stair glide is
// byte-identical to the snap-constructed steady state (the final frame takes
// the untouched integer path, structurally). The penultimate frame is
// deliberately NOT pinned byte-wise (<= 1-quantum residual by design).
TEST_F(RenderEffects, glide_endpoint_frame_matches_snapped_steady_state)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    settle_glide_baseline(vs);
    take_to_story(control, TransferKind::Stair, 1);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs)); // trigger: render frame i = 1
    ASSERT_EQ(15, vs->floor_glide_frames_left());
    ASSERT_EQ(1, vs->floor_glide_cause()) << "cause Stairs";
    ASSERT_TRUE(trace_contains("effects", "floor_glide start cause=1"));
    for (int f = 0; f < 15; f++)
        ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(0, vs->floor_glide_frames_left())
        << "redraw 16 of 16 must render the untouched integer path";
    const std::vector<RGB> end_frame = grab_viewport(vs);

    // Snap-construct the identical steady state: cfg OFF renders the
    // pre-glide integer path over the same scene at the same frame_tick.
    cfg.apply_setting("effects", "floor_glide", "off");
    ASSERT_TRUE(do_redraw(vs));
    const std::vector<RGB> steady = grab_viewport(vs);
    ASSERT_TRUE(rects_equal(end_frame, steady))
        << "the final glide frame must equal steady state byte for byte";

    // Twin-drift pin (R1): the no-arg gameplay overload drives the same
    // trigger through the shared helper.
    cfg.apply_setting("effects", "floor_glide", "on");
    move_to_story(control, 0);
    effects_reset_for_testing();
    ASSERT_TRUE(vs->redraw());
    effects_advance_frame();
    ASSERT_TRUE(vs->redraw());
    effects_advance_frame();
    take_to_story(control, TransferKind::Stair, 1);
    ASSERT_TRUE(vs->redraw());
    ASSERT_EQ(15, vs->floor_glide_frames_left())
        << "the no-arg redraw overload must start the same glide";

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-4: cause/duration matrix via introspection. A stair step = 16 frames
// both directions; a fall scales 9/12/14 with the levels it drops (clamped
// at 3), told a level a move as the mission tells it; a pad, a script's
// move, a fall told rising, a stair step told across two levels and two
// stair steps seen in one frame never animate. What the mission tells
// decides, never where the walker lands: a fall landing far off glides.
TEST_F(RenderEffects, glide_cause_and_duration_matrix)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    struct Case
    {
        const char* name;
        int stories;
        int from;
        int to;
        TransferKind kind;    // what the mission tells of the move
        bool level_by_level;  // told a level a move, else as one move
        bool far;             // lands 6 cells off the spot under it
        Sint32 want_left;     // frames_left on the trigger frame (N - 1)
        Sint32 want_cause;    // 0 None / 1 Stairs / 2 Fall
    };
    const Case cases[] = {
        {"stair_up", 2, 0, 1, TransferKind::Stair, true, false, 15, 1},
        {"stair_down", 2, 1, 0, TransferKind::Stair, true, false, 15, 1},
        {"fall_1_story", 2, 1, 0, TransferKind::Fall, true, false, 8, 2},
        {"fall_2_stories", 3, 2, 0, TransferKind::Fall, true, false, 11, 2},
        {"fall_3_stories_clamps_n", 4, 3, 0, TransferKind::Fall, true, false, 13, 2},
        {"fall_4_stories_still_clamped", 5, 4, 0, TransferKind::Fall, true, false, 13, 2},
        {"fall_landing_far_off", 2, 1, 0, TransferKind::Fall, true, true, 8, 2},
        {"pad_down", 2, 1, 0, TransferKind::Pad, true, false, 0, 0},
        {"script_up", 2, 0, 1, TransferKind::Script, true, false, 0, 0},
        {"fall_told_rising", 2, 0, 1, TransferKind::Fall, true, false, 0, 0},
        {"stair_told_across_two_levels", 3, 0, 2, TransferKind::Stair, false, false, 0, 0},
        {"two_stair_steps_in_one_frame", 3, 0, 2, TransferKind::Stair, true, false, 0, 0},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        walker* control = setup_glide_world(vs, c.stories, c.from);
        ASSERT_NE(nullptr, control);
        settle_glide_baseline(vs);
        move_to_story(control, c.to, c.far ? 160 + 6 * GRID_SIZE : 160, 120);
        const int step = c.to > c.from ? 1 : -1;
        if (c.level_by_level)
        {
            for (int at = c.from; at != c.to; at += step)
                tell_move(control, c.kind, og::mission::index_of(story(at)),
                          og::mission::index_of(story(at + step)));
        }
        else
        {
            tell_move(control, c.kind, og::mission::index_of(story(c.from)),
                      og::mission::index_of(story(c.to)));
        }
        ASSERT_TRUE(do_redraw(vs));
        EXPECT_EQ(c.want_left, vs->floor_glide_frames_left());
        EXPECT_EQ(c.want_cause, vs->floor_glide_cause());
        EXPECT_EQ(c.to, vs->current_floor_)
            << "integer current_floor_ snaps to the destination at frame 0";
        effects_reset_for_testing();
        restore_world(vs);
    }
}

// 10.2-5: table-driven suppression ladder. Every rung snaps (frames_left 0,
// cause None, current_floor_ assigned exactly as the pre-glide code did);
// the unsuppressed control row proves the shared attempt is glide-worthy.
TEST_F(RenderEffects, glide_suppression_ladder_snaps)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    GameWorld& world = scr()->world();

    enum class Rung
    {
        None,        // control row: the attempt must actually glide
        CfgOff,      // S1 (S2 is covered by the structural-gate test)
        Authoring,   // S4
        ControlNull, // S5
        ControlSwap, // S6
        WorldKey,    // S7 identity
        WorldTick,   // S7 tick monotonicity
        Stale,       // S8
        NoRecord,    // S10 classification absent
    };
    struct Row
    {
        const char* name;
        Rung rung;
    };
    const Row rows[] = {
        {"control_row_glides", Rung::None},
        {"s1_cfg_off", Rung::CfgOff},
        {"s4_authoring_view", Rung::Authoring},
        {"s5_control_null", Rung::ControlNull},
        {"s6_control_id_swap", Rung::ControlSwap},
        {"s7_world_key_swap", Rung::WorldKey},
        {"s7_world_tick_reset", Rung::WorldTick},
        {"s8_staleness", Rung::Stale},
        {"s10_classification_absent", Rung::NoRecord},
    };
    for (const Row& row : rows)
    {
        SCOPED_TRACE(row.name);
        cfg.apply_setting("effects", "floor_glide", "on");
        walker* control = setup_glide_world(vs, 2, 0);
        ASSERT_NE(nullptr, control);
        put_tile_under(control, 0,
                       static_cast<unsigned char>(PIX_ZSTAIR_UP));
        if (row.rung == Rung::WorldTick)
            world.tick_count_ = 100; // baselined during settle
        settle_glide_baseline(vs);

        Sint32 want_floor = 1;
        switch (row.rung)
        {
        case Rung::None:
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::CfgOff:
            cfg.apply_setting("effects", "floor_glide", "off");
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::Authoring:
            vs->editor_authoring_view_ = true;
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::ControlNull:
            take_to_story(control, TransferKind::Stair, 1);
            vs->control = nullptr;
            want_floor = 0; // no control walker => the bottom plane
            break;
        case Rung::ControlSwap:
        {
            walker* other = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, other);
            vs->control = other; // possession/handoff: id mismatch
            break;
        }
        case Rung::WorldKey:
            vs->glide_world_key_ = nullptr; // level-load identity change
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::WorldTick:
            world.tick_count_ = 50; // ran backwards: restart/reset
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::Stale:
            effects_advance_frame(); // settle left diff 1; push it to 3
            effects_advance_frame();
            take_to_story(control, TransferKind::Stair, 1);
            break;
        case Rung::NoRecord:
            // Burn this draw's tracker run BEFORE the hop, then draw the pane
            // again with no effects advance between: the once-per-draw guard
            // skips the tracker => no record => S10. (The game advances the
            // effects before every draw, so it reaches S10 only for a walker
            // the tracker has lost sight of, never this way.)
            ASSERT_TRUE(do_redraw(vs));
            take_to_story(control, TransferKind::Stair, 1);
            break;
        }

        trace_clear();
        ASSERT_TRUE(do_redraw(vs));
        if (row.rung == Rung::None)
        {
            EXPECT_EQ(15, vs->floor_glide_frames_left());
            EXPECT_EQ(1, vs->floor_glide_cause());
            EXPECT_TRUE(trace_contains("effects", "floor_glide start"));
        }
        else
        {
            EXPECT_EQ(0, vs->floor_glide_frames_left());
            EXPECT_EQ(0, vs->floor_glide_cause());
            EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
        }
        EXPECT_EQ(want_floor, vs->current_floor_);

        // Undo the rung's world/view mutations.
        vs->editor_authoring_view_ = false;
        world.tick_count_ = 0;
        effects_reset_for_testing();
        restore_world(vs);
    }
}

namespace
{

// The frame rate set to Uncapped: the effects tick moves on the wall clock
// (one tick each 14 ms), so several draws share a tick. Back to one tick a
// call, with every effect store empty, when the test ends.
struct WallClockCadenceGuard
{
    WallClockCadenceGuard() { effects_set_wall_clock_cadence(true); }
    ~WallClockCadenceGuard() { effects_reset_for_testing(); }
    WallClockCadenceGuard(const WallClockCadenceGuard&) = delete;
    WallClockCadenceGuard& operator=(const WallClockCadenceGuard&) = delete;
};

} // namespace

// With the frame rate Uncapped, the game draws several times in one effects
// tick and can move a walker between two of those draws. A stair step and a
// fall made there glide on the draw that first shows them, as at a capped
// rate, and the fall plays its cue: the tracker looks at every draw.
// Break: the tracker looking once an effects tick (the draw after the move
// finds nothing recorded and cuts; the next tick's look sees the change after
// the cut, too late for the glide).
TEST_F(RenderEffects, uncapped_a_move_between_two_draws_of_one_effects_tick_glides)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    cfg.apply_setting("effects", "dust", "on");

    struct Case
    {
        const char* name;
        int from;
        int to;
        TransferKind kind;
        const char* start;
    };
    const Case cases[] = {
        {"a stair step up", 0, 1, TransferKind::Stair, "floor_glide start cause=1 from=0 to=1"},
        {"a fall", 1, 0, TransferKind::Fall, "floor_glide start cause=2 from=1 to=0"},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        walker* control = setup_glide_world(vs, 2, c.from);
        ASSERT_NE(nullptr, control);
        settle_glide_baseline(vs);
        ASSERT_EQ(c.from, vs->current_floor_);
        WallClockCadenceGuard uncapped;
        // One draw of the screen: the effects advance, then the pane.
        const auto draw_at = [vs](std::uint32_t now_ms) {
            effects_advance_frame_at(now_ms);
            return do_redraw(vs);
        };
        ASSERT_TRUE(draw_at(100000)); // arms the 14 ms cadence
        ASSERT_TRUE(draw_at(100014)); // a new effects tick, looked at
        const std::uint32_t tick = effects_frame_tick();

        take_to_story(control, c.kind, c.to);
        trace_clear();
        ASSERT_TRUE(draw_at(100018));
        ASSERT_EQ(tick, effects_frame_tick()) << "the move shows on a draw of the same tick";
        EXPECT_TRUE(trace_contains("effects", c.start));
        EXPECT_FALSE(trace_contains("effects", "floor_glide snap"));
        EXPECT_EQ(c.to, vs->current_floor_);
        EXPECT_GT(vs->floor_glide_frames_left(), 0);
        EXPECT_EQ(c.kind == TransferKind::Fall ? 8u : 0u,
                  effects_fall_cue_frames_left(control->entity_id()));
        restore_world(vs);
    }
}

// 10.2-6: newest-event-wins retarget. A fall triggered mid-stair-glide
// switches the cause and duration and continues from the live fractional
// camera height — never a snap-back to an integer.
TEST_F(RenderEffects, glide_retarget_switches_cause_and_stays_continuous)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    settle_glide_baseline(vs);
    take_to_story(control, TransferKind::Stair, 1);
    ASSERT_TRUE(do_redraw(vs)); // stair-up trigger, i = 1 of 16
    ASSERT_EQ(15, vs->floor_glide_frames_left());
    ASSERT_EQ(1, vs->floor_glide_cause());

    // Advance to mid-glide, checking the per-frame step stays bounded.
    float prev_z = vs->floor_glide_camera_z();
    for (int f = 0; f < 4; f++)
    {
        ASSERT_TRUE(do_redraw(vs));
        const float z = vs->floor_glide_camera_z();
        ASSERT_LE(std::fabs(z - prev_z), 0.35f)
            << "stair easing must move in bounded per-frame steps";
        prev_z = z;
    }
    ASSERT_EQ(11, vs->floor_glide_frames_left());
    const float z_before = vs->floor_glide_camera_z();
    ASSERT_GT(z_before, 0.0f);
    ASSERT_LT(z_before, 1.0f);

    // Retarget: an in-place fall back to the bottom level (grass departure
    // cell on the level above, zero XY nudge). Newest event wins uniformly.
    effects_advance_frame();
    take_to_story(control, TransferKind::Fall, 0);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(2, vs->floor_glide_cause()) << "cause switches to Fall";
    EXPECT_EQ(8, vs->floor_glide_frames_left())
        << "duration resets to the fall N (9) at trigger";
    EXPECT_EQ(0, vs->current_floor_);
    const float z_after = vs->floor_glide_camera_z();
    EXPECT_LE(std::fabs(z_after - z_before), 0.35f)
        << "retarget continues from the live fractional height";
    EXPECT_GT(z_after, 0.0f) << "never snaps back to an integer";
    EXPECT_LT(z_after, 1.0f);

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-7: ghost-hold invariant. While the look-up hold is active, every
// drawn plane above the camera keeps alpha >= kFloorGhostAlpha through the
// whole glide, and the final frame equals the settled steady hold frame.
TEST_F(RenderEffects, glide_ghost_hold_keeps_the_alpha_of_the_level_above)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
    SessionKeyStateGuard keystates;
    keystates.set(SDLK_V, true);

    settle_glide_baseline(vs);
    take_to_story(control, TransferKind::Stair, 1);
    ASSERT_TRUE(do_redraw(vs)); // stair-up trigger under the hold
    ASSERT_EQ(15, vs->floor_glide_frames_left());
    ASSERT_TRUE(vs->ghost_hold_override_);

    // Every glide frame: the destination plane is above the fractional
    // camera (dz > 0) until the sweep completes; base-anchored curves keep
    // its drawn alpha at or above the steady ghost value.
    while (vs->floor_glide_frames_left() > 0)
    {
        const viewscreen::FloorPassParams fp = vs->compute_floor_pass(1, 2, true);
        if (!fp.skip)
        {
            EXPECT_GE(static_cast<int>(fp.falpha),
                      static_cast<int>(viewscreen::kFloorGhostAlpha))
                << "hold-active alpha above fell below the ghost alpha";
        }
        EXPECT_TRUE(fp.entities)
            << "the hold keeps the full entity pass, exactly as steady holds";
        ASSERT_TRUE(do_redraw(vs));
    }
    const std::vector<RGB> end_frame = grab_viewport(vs);

    // The settled steady hold frame, snap-constructed with cfg OFF at the
    // same frame_tick, must match byte for byte.
    cfg.apply_setting("effects", "floor_glide", "off");
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(rects_equal(end_frame, grab_viewport(vs)))
        << "glide end under the hold must equal the steady hold frame";

    effects_reset_for_testing();
    restore_world(vs);
}

// Parallax depth scale: a plane d levels below the camera renders at
// 1 + d*0.10, but never below half scale (kMinBelowFloorScale) — planes six
// or more below stop shrinking. pf = d*0.05 recovers d, so 1 + 2*pf is the
// unclamped scale the pass would have used. Steady (no glide) pass.
TEST_F(RenderEffects, deep_levels_stop_shrinking_at_half_scale_when_steady)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 8, 6);
    ASSERT_NE(nullptr, control);
    settle_glide_baseline(vs);
    ASSERT_EQ(0, vs->floor_glide_frames_left());
    ASSERT_EQ(6, vs->current_floor_) << "setup: the camera's plane is story 6 of 8";

    // Camera on story 6: story 0 is 6 below (0.4 unclamped).
    const viewscreen::FloorPassParams deep = vs->compute_floor_pass(0, 8, false);
    EXPECT_FLOAT_EQ(0.4f, 1.0f + 2.0f * deep.pf) << "setup: 6 levels below";
    EXPECT_FLOAT_EQ(0.5f, deep.fscale)
        << "a level 6 below the camera clamps to half scale";
    const viewscreen::FloorPassParams shallow = vs->compute_floor_pass(2, 8, false);
    EXPECT_FLOAT_EQ(0.6f, shallow.fscale)
        << "a level 4 below keeps its linear scale";

    effects_reset_for_testing();
    restore_world(vs);
}

// The same half-scale floor holds mid-glide, where the depth is the
// continuous dz = f - camera_z.
TEST_F(RenderEffects, deep_levels_stop_shrinking_at_half_scale_mid_glide)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 8, 6);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 6,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));
    settle_glide_baseline(vs);

    // Climb to story 7 over the stair, then read a mid-glide frame.
    take_to_story(control, TransferKind::Stair, 7);
    ASSERT_TRUE(do_redraw(vs)); // stair-up trigger
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_GT(vs->floor_glide_frames_left(), 0) << "setup: the glide runs";
    const viewscreen::FloorPassParams glide_deep = vs->compute_floor_pass(0, 8, false);
    EXPECT_LT(1.0f + 2.0f * glide_deep.pf, 0.5f)
        << "setup: story 0 sits more than 5 levels below the moving camera";
    EXPECT_FLOAT_EQ(0.5f, glide_deep.fscale)
        << "mid-glide, a level far below still clamps to half scale";
    const viewscreen::FloorPassParams glide_near = vs->compute_floor_pass(3, 8, false);
    EXPECT_NEAR(1.0f + 2.0f * glide_near.pf, glide_near.fscale, 1e-5f)
        << "mid-glide, a nearer level keeps its continuous scale";
    EXPECT_LT(0.5f, glide_near.fscale);

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-8a: the departing level renders terrain-only during a no-hold
// down-glide — a monster on it contributes ZERO pixels from the trigger
// frame on (the frame-1 entity vanish, deliberate and fx-review-gated).
TEST_F(RenderEffects, glide_departing_pass_is_terrain_only)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    // Two runs of the same stairs-down descent (story 1 -> 0), with and
    // without a monster on the departure level; grab the steady frame plus
    // the trigger + 4 mid-glide frames.
    Sint32 spritew = 0, spriteh = 0;
    const auto run = [&](bool with_monster, std::vector<RGB>* steady,
                         std::vector<std::vector<RGB>>* glide_frames) {
        walker* control = setup_glide_world(vs, 2, 1);
        ASSERT_NE(nullptr, control);
        put_tile_under(control, 1,
                       static_cast<unsigned char>(PIX_ZSTAIR_DOWN));
        if (with_monster)
        {
            walker* monster = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
            ASSERT_NE(nullptr, monster);
            spritew = monster->sizex();
            spriteh = monster->sizey();
        }
        settle_glide_baseline(vs);
        ASSERT_TRUE(do_redraw(vs));
        *steady = grab_viewport(vs);
        effects_advance_frame(); // the extra steady redraw burned tick 2
        take_to_story(control, TransferKind::Stair, 0); // the in-place stair descent
        trace_clear();
        glide_frames->clear();
        for (int f = 0; f < 5; f++)
        {
            ASSERT_TRUE(do_redraw(vs));
            ASSERT_GT(vs->floor_glide_frames_left(), 0)
                << "frame " << f << " of 5 must be mid-glide (N = 16)";
            glide_frames->push_back(grab_viewport(vs));
        }
        ASSERT_TRUE(trace_contains("effects", "floor_glide start cause=1"));
        effects_reset_for_testing();
        restore_world(vs);
    };

    std::vector<RGB> steady_with, steady_without;
    std::vector<std::vector<RGB>> glide_with, glide_without;
    run(true, &steady_with, &glide_with);
    run(false, &steady_without, &glide_without);

    ASSERT_FALSE(rects_equal(steady_with, steady_without))
        << "the probe is meaningless unless the monster shows up steady";
    ASSERT_EQ(glide_with.size(), glide_without.size());

    // Mid-glide the monster may contribute exactly ONE thing: its blob
    // shadow (the deliberate <=16-frame double representation — the shadow
    // pass keys off the already-snapped integer plane and draws post-loop at
    // unscaled screen coords). Its SPRITE must contribute nothing: every
    // with/without difference must sit inside the squashed shadow footprint
    // at the monster's feet, never in the body rows above it.
    viewscreen* vsp = view0();
    ASSERT_GT(spritew, 0);
    ASSERT_GT(spriteh, 0);
    const int mx = world_to_screen_x(vsp, 200);
    const int my = world_to_screen_y(vsp, 120);
    const int feet = my + 2 + static_cast<int>(spriteh); // 1-story SE nudge
    const int shadow_top = feet - (static_cast<int>(spriteh) + 2) / 3 - 2;
    const int sx0 = mx;
    const int sx1 = mx + 2 + static_cast<int>(spritew) + 2;
    for (size_t f = 0; f < glide_with.size(); f++)
    {
        size_t changed = 0;
        for (size_t i = 0; i < glide_with[f].size(); i++)
        {
            if (same(glide_with[f][i], glide_without[f][i]))
                continue;
            changed++;
            const int x = static_cast<int>(vsp->xloc) +
                static_cast<int>(i % static_cast<size_t>(vsp->xview));
            const int y = static_cast<int>(vsp->yloc) +
                static_cast<int>(i / static_cast<size_t>(vsp->xview));
            ASSERT_GE(y, shadow_top)
                << "sprite pixel above the shadow band leaked into glide "
                << "frame " << f << " at (" << x << "," << y
                << ") — the departing pass must be terrain-only";
            ASSERT_LE(y, feet + 1) << "stray pixel below the feet, frame " << f;
            ASSERT_GE(x, sx0) << "stray pixel left of the footprint, frame " << f;
            ASSERT_LE(x, sx1) << "stray pixel right of the footprint, frame " << f;
        }
        ASSERT_GT(changed, 0u)
            << "the blob shadow (deliberate double representation) must "
            << "still anchor the monster, frame " << f;
    }
}

// 10.2-8b: rng-invariance companion, pinned on the invariant the design
// actually guarantees: the glide's EXTRA passes (the terrain-only departing
// level) add ZERO rng draws. An INVISIBLE-mode entity consumes one ctx rng
// draw per opaque pixel when drawn on the direct camera-plane path, so we
// park one on the DEPARTING level: cfg-off frames never draw that level
// after the snap, and glide frames render it terrain-only — both must
// consume exactly zero rng.
//
// (Deliberately narrower than a strict ON-vs-OFF cursor-equality pin: an
// entity on the DESTINATION level mid-glide takes the pre-existing
// faded-plane layer path — plain sprite, no INVISIBLE_MODE, no rng — so
// cursor equality against the cfg-off camera-plane frame does NOT hold
// there. That mode switch is the shipped below-plane grammar, not a new
// entity pass; recorded as an accepted exposure in
// docs/floor-glide-design.md §2.4 / R2.)
TEST_F(RenderEffects, glide_adds_zero_render_rng_draws)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();

    struct CountingRandom : public IRandom
    {
        std::uint64_t calls = 0;
        std::uint32_t next(std::uint32_t) override
        {
            ++calls;
            return 0; // deterministic: every invisible pixel draws
        }
    };
    // RAII: a fatal ASSERT anywhere below must not leave the global rng
    // dangling at a dead stack object and poison every later test.
    struct RngSwapGuard
    {
        IRandom* saved;
        explicit RngSwapGuard(IRandom* replacement) : saved(ctx().rng)
        {
            ctx().rng = replacement;
        }
        ~RngSwapGuard() { ctx().rng = saved; }
    };
    CountingRandom counter;
    RngSwapGuard rng_swap(&counter);

    // Sanity for the counter itself: an invisible ally on the CAMERA level
    // takes the direct INVISIBLE_MODE path and consumes rng draws.
    {
        cfg.apply_setting("effects", "floor_glide", "on");
        walker* control = setup_glide_world(vs, 2, 0);
        ASSERT_NE(nullptr, control);
        walker* ghost = add_to_story(0, Order::Living, FAMILY_SOLDIER, 120, 120);
        ASSERT_NE(nullptr, ghost);
        ghost->set_invisibility_left(100);
        settle_glide_baseline(vs);
        const std::uint64_t before = counter.calls;
        ASSERT_TRUE(do_redraw(vs));
        ASSERT_GT(counter.calls, before)
            << "the probe entity must consume rng on the camera's level";
        effects_reset_for_testing();
        restore_world(vs);
    }

    const auto run = [&](const char* mode, std::vector<std::uint64_t>* out,
                         bool expect_active) {
        cfg.apply_setting("effects", "floor_glide", mode);
        walker* control = setup_glide_world(vs, 2, 1);
        ASSERT_NE(nullptr, control);
        put_tile_under(control, 1,
                       static_cast<unsigned char>(PIX_ZSTAIR_DOWN));
        // On the DEPARTING level after the descent below.
        walker* ghost = add_to_story(1, Order::Living, FAMILY_SOLDIER, 120, 120);
        ASSERT_NE(nullptr, ghost);
        ghost->set_invisibility_left(100);
        settle_glide_baseline(vs);
        take_to_story(control, TransferKind::Stair, 0); // the in-place stair descent
        out->clear();
        for (int f = 0; f < 5; f++)
        {
            const std::uint64_t before = counter.calls;
            ASSERT_TRUE(do_redraw(vs));
            out->push_back(counter.calls - before);
            if (expect_active)
            {
                ASSERT_GT(vs->floor_glide_frames_left(), 0)
                    << "the ON run must be mid-glide at frame " << f;
            }
            else
            {
                ASSERT_EQ(0, vs->floor_glide_frames_left());
            }
        }
        effects_reset_for_testing();
        restore_world(vs);
    };

    std::vector<std::uint64_t> off_calls, on_calls;
    run("off", &off_calls, false);
    run("on", &on_calls, true);

    ASSERT_EQ(off_calls.size(), on_calls.size());
    for (size_t f = 0; f < off_calls.size(); f++)
    {
        EXPECT_EQ(0u, off_calls[f])
            << "cfg-off must not draw the vacated level, frame " << f;
        EXPECT_EQ(0u, on_calls[f])
            << "the terrain-only departing pass added rng draws, frame " << f;
    }
}

// 10.2-9: multi-story fall = one continuous sweep. Delta 2 runs 12 frames,
// the camera height crosses the intermediate level mid-sweep and overshoots
// past the destination (the landing squash) before settling.
TEST_F(RenderEffects, glide_multistory_fall_sweeps_through_and_overshoots)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 3, 2);
    ASSERT_NE(nullptr, control);

    settle_glide_baseline(vs);
    fall_to_story(control, 0); // two-story in-place air fall
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(11, vs->floor_glide_frames_left()) << "N = 12 for 2 stories";
    ASSERT_EQ(2, vs->floor_glide_cause());

    std::vector<float> zs;
    zs.push_back(vs->floor_glide_camera_z());
    int extra = 0;
    while (vs->floor_glide_frames_left() > 0 && extra < 32)
    {
        ASSERT_TRUE(do_redraw(vs));
        zs.push_back(vs->floor_glide_camera_z());
        extra++;
    }
    ASSERT_EQ(11, extra) << "total glide = 12 render frames";
    EXPECT_GT(zs.front(), 1.8f) << "the sweep starts just below story 2";
    bool crossed_intermediate = false;
    float min_z = 99.0f;
    for (size_t k = 0; k + 1 < zs.size(); k++)
        if (zs[k] >= 1.0f && zs[k + 1] <= 1.0f)
            crossed_intermediate = true;
    for (const float z : zs)
        min_z = std::min(min_z, z);
    EXPECT_TRUE(crossed_intermediate)
        << "one continuous sweep must pass the intermediate level's height";
    EXPECT_LE(min_z, -0.2f)
        << "the fall must overshoot 0.25 levels past the destination";
    EXPECT_EQ(0.0f, vs->floor_glide_camera_z())
        << "inactive accessor reports the integer plane";

    effects_reset_for_testing();
    restore_world(vs);
}

// 10.2-10: camera and render-sample pins. Every glide frame restores
// topx/topy to the unshifted camera (the per-plane parallax shift never
// leaks out of the plane loop) and publishes exactly one primary render
// sample per redraw.
TEST_F(RenderEffects, glide_restores_camera_and_publishes_one_sample)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    put_tile_under(control, 0,
                   static_cast<unsigned char>(PIX_ZSTAIR_UP));

    GameplayActiveGuard active;
    og::runtime::reset_runtime_trace_capture_state();

    settle_glide_baseline(vs);
    const Sint32 steady_topx = vs->topx;
    const Sint32 steady_topy = vs->topy;
    ASSERT_TRUE(do_redraw(vs)); // sample-seq baseline (burns tick 2's tracker)
    const auto base = og::runtime::latest_runtime_render_sample();
    ASSERT_TRUE(base.has_value());
    std::uint64_t prev_seq = base->render_sample_seq;

    effects_advance_frame(); // fresh tick so the hop classifies
    take_to_story(control, TransferKind::Stair, 1);
    for (int f = 0; f < 6; f++)
    {
        ASSERT_TRUE(do_redraw(vs));
        if (f == 0)
        {
            ASSERT_EQ(15, vs->floor_glide_frames_left());
        }
        EXPECT_EQ(steady_topx, vs->topx)
            << "glide frame " << f << " leaked a shifted topx";
        EXPECT_EQ(steady_topy, vs->topy)
            << "glide frame " << f << " leaked a shifted topy";
        const auto sample = og::runtime::latest_runtime_render_sample();
        ASSERT_TRUE(sample.has_value());
        EXPECT_EQ(prev_seq + 1u, sample->render_sample_seq)
            << "exactly one render sample per redraw, frame " << f;
        EXPECT_EQ(steady_topx, sample->camera_topx);
        EXPECT_EQ(steady_topy, sample->camera_topy);
        prev_seq = sample->render_sample_seq;
    }

    effects_reset_for_testing();
    restore_world(vs);
}

// ---------------------------------------------------------------------------
// FX-capture: effect close-up scenes for the visual review site
// (scripts/fx_review). Skipped unless OG_FX_CAPTURE_DIR is set, so it costs
// nothing in normal ctest runs. Each scene renders through the real
// renderer with live palette cycling and dumps P6 PPM frames to
// $OG_FX_CAPTURE_DIR/<scene>/NNN.ppm; encode with scripts/fx_review/make_site.py.
// Run standalone with OG_FX_CAPTURE_DIR=<dir>:
//   ./build/ci-test/og_test_rendering --gtest_filter='RenderEffects.zz_capture_effect_scenes'
// ---------------------------------------------------------------------------

namespace fx_capture
{

void dump_frame(viewscreen* vs, const char* scene, int frame)
{
    const char* base = getenv("OG_FX_CAPTURE_DIR");
    ASSERT_NE(nullptr, base);
    const int vw = vs->endx - vs->xloc;
    const int vh = vs->endy - vs->yloc;
    const std::vector<RGB> shot = grab_viewport(vs);
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/%s", base, scene);
    std::filesystem::create_directories(dir);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/%03d.ppm", base, scene, frame);
    FILE* fp = fopen(path, "wb");
    ASSERT_NE(nullptr, fp);
    fprintf(fp, "P6\n%d %d\n255\n", vw, vh);
    for (const RGB& p : shot)
    {
        fputc(p.r, fp);
        fputc(p.g, fp);
        fputc(p.b, fp);
    }
    fclose(fp);
}

} // namespace fx_capture

TEST_F(RenderEffects, zz_capture_effect_scenes)
{
    if (!getenv("OG_FX_CAPTURE_DIR"))
        GTEST_SKIP() << "set OG_FX_CAPTURE_DIR to record";

    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    GameWorld& world = scr()->world();
    EffectsCfgGuard guard;
    Sint32 cyc = 0;

    const auto run_scene = [&](const char* name, int frames,
                               const std::function<void()>& setup,
                               const std::function<void(int)>& per_frame) {
        prepare_world();
        all_effects_off();
        world.set_weather(WeatherKind::None);
        fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
        walker* control = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, control);
        control->setxy(static_cast<short>(160), static_cast<short>(120));
        vs->control = control;
        setup();
        effects_reset_for_testing();
        ASSERT_TRUE(do_redraw(vs)); // settle the camera
        for (int wu = 0; wu < 8; wu++) // warmup: converge alpha surfaces
        {
            effects_advance_frame();
            ASSERT_TRUE(do_redraw(vs));
            scr()->do_cycle(cyc++, 3);
        }
        for (int f = 0; f < frames; f++)
        {
            per_frame(f);
            effects_advance_frame();
            ASSERT_TRUE(do_redraw(vs));
            scr()->do_cycle(cyc++, 3); // real-loop palette cycling
            fx_capture::dump_frame(vs, name, f);
        }
        restore_world(vs);
        effects_reset_for_testing();
    };

    walker* mover = nullptr;
    walker* arc = nullptr;
    walker* extra = nullptr;
    // Fire sprites spawn on a grey frame; advance them onto the flame art.
    const auto fire_frame = [&](walker* w) { if (w) w->set_frame(1); };

    run_scene("shadows", 72,
        [&] {
            cfg.apply_setting("effects", "shadows", "on");
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(90), static_cast<short>(90));
            arc = world.add_ob(Order::Weapon, FAMILY_KNIFE);
            arc->setxy(static_cast<short>(110), static_cast<short>(150));
        },
        [&](int f) {
            mover->setxy(static_cast<short>(90 + f * 2), static_cast<short>(90));
            arc->setxy(static_cast<short>(110 + f * 2), static_cast<short>(150));
            arc->set_worldz(24.0f * std::abs(std::sin(static_cast<float>(f) * 0.13f)));
        });

    run_scene("glass_reflections", 72,
        [&] {
            cfg.apply_setting("effects", "reflections", "on");
            for (int j = 5; j < 11; j++)
                for (int i = 5; i < 15; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_GLASS);
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(70), static_cast<short>(100));
        },
        [&](int f) { mover->setxy(static_cast<short>(70 + f * 2), static_cast<short>(100)); });

    run_scene("water_reflections", 72,
        [&] {
            cfg.apply_setting("effects", "reflections", "on");
            for (int j = 8; j < 13; j++)
                for (int i = 2; i < 22; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_WATER1);
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(70), static_cast<short>(118));
        },
        [&](int f) { mover->setxy(static_cast<short>(70 + f * 2), static_cast<short>(118)); });

    run_scene("ripples", 96,
        [&] {
            cfg.apply_setting("effects", "ripples", "on");
            for (int j = 5; j < 13; j++)
                for (int i = 3; i < 19; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_WATER1);
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(70), static_cast<short>(140));
            extra = world.add_ob(Order::Living, FAMILY_SOLDIER);
            extra->setxy(static_cast<short>(200), static_cast<short>(120));
        },
        [&](int f) { mover->setxy(static_cast<short>(70 + f), static_cast<short>(140)); });

    // Marsh (bugs #13/#14): static pale glints under live palette cycling
    // (nothing may blink) and rings ONLY under the wading mover — the
    // standing unit's bog stays quiet.
    run_scene("marsh_ripples", 36,
        [&] {
            cfg.apply_setting("effects", "ripples", "on");
            fill_camera_grid(static_cast<unsigned char>(PIX_MARSH1));
            for (int j = 0; j < static_cast<int>(world.grid.h); j++)
                for (int i = 0; i < static_cast<int>(world.grid.w); i++)
                    if ((i + j) % 2)
                        world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                            static_cast<unsigned char>(PIX_MARSH2);
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(70), static_cast<short>(140));
            extra = world.add_ob(Order::Living, FAMILY_SOLDIER);
            extra->setxy(static_cast<short>(200), static_cast<short>(120));
        },
        [&](int f) { mover->setxy(static_cast<short>(70 + f * 2), static_cast<short>(140)); });

    run_scene("clouds", 144,
        [&] {
            cfg.apply_setting("effects", "weather", "on");
            for (int j = 9; j < 14; j++)
                for (int i = 12; i < 21; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_WATER1);
            world.set_weather(WeatherKind::Clouds);
        },
        [&](int) {});

    run_scene("rain", 128,
        [&] {
            cfg.apply_setting("effects", "weather", "on");
            for (int j = 9; j < 14; j++)
                for (int i = 12; i < 21; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_WATER1);
            world.set_weather(WeatherKind::Rain);
            // Wind the deterministic weather clock so the scheduled
            // lightning flash lands early in the recorded loop.
            for (int t = 0; t < 592; t++)
                effects_advance_frame();
        },
        [&](int) {});

    run_scene("fire_glow", 160,
        [&] {
            cfg.apply_setting("effects", "fire_glow", "on");
            mover = world.add_ob(Order::Living, FAMILY_FIREELEMENTAL);
            mover->setxy(static_cast<short>(110), static_cast<short>(90));
            arc = world.add_ob(Order::Weapon, FAMILY_FIREBALL);
            arc->setxy(static_cast<short>(210), static_cast<short>(130));
            fire_frame(arc);
        },
        [&](int) {});

    run_scene("trails", 72,
        [&] {
            cfg.apply_setting("effects", "trails", "on");
            arc = world.add_ob(Order::Weapon, FAMILY_FIREBALL);
            arc->setxy(static_cast<short>(60), static_cast<short>(80));
            fire_frame(arc);
            extra = world.add_ob(Order::Weapon, FAMILY_KNIFE);
            extra->setxy(static_cast<short>(260), static_cast<short>(150));
        },
        [&](int f) {
            arc->setxy(static_cast<short>(60 + f * 3), static_cast<short>(80 + f));
            extra->setxy(static_cast<short>(260 - f * 3), static_cast<short>(150));
        });

    run_scene("dust", 96,
        [&] {
            cfg.apply_setting("effects", "dust", "on");
            stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
            mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 140, 110);
        },
        [&](int f) {
            place_in_story(mover, 140 + ((f % 40) < 20 ? f % 20 : 20 - f % 20) * 2, 110);
        });

    // Falling cue: a walker strides along a solid platform on the level
    // above (its overhang shadow + dust read overhead), walks off its edge
    // onto air at frame 16 (the sim's instant drop to the level below,
    // replicated here), and the render-only cue smears its descent + puffs
    // the landing. A second lap repeats the fall so the loop reads on the
    // review site.
    run_scene("fall_cue", 64,
        [&] {
            cfg.apply_setting("effects", "dust", "on");
            stack_stories(2, static_cast<unsigned char>(PIX_AIR));
            PixieData& platform = story(1).grid;
            for (int j = 5; j < 8; j++)
                for (int i = 5; i < 12; i++)
                    platform.data[static_cast<std::size_t>(i + platform.w * j)] =
                        static_cast<unsigned char>(PIX_GRASS1);
            mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 88, 100);
        },
        [&](int f) {
            const int lap = f % 32;
            if (lap == 0) // back up for the next lap: a pad, no cue
                take_to_story(mover, TransferKind::Pad, 1, 88, 100);
            else if (lap < 16)
                place_in_story(mover, 88 + lap * 6, 100);
            else if (lap == 16) // walked off the platform edge: the fall
                take_to_story(mover, TransferKind::Fall, 0);
        });

    // Glide close-ups (docs/floor-glide-design.md §10.3), split so each
    // review question gets its own loop: the stairs read (with the departing
    // level's entity vanish to judge) and the fall read (with the squash
    // strength to judge at pane sizes).
    {
        KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
        SessionKeyStateGuard keystates;
        run_scene("floor_glide_stairs", 96,
            [&] {
                cfg.apply_setting("effects", "floor_glide", "on");
                stack_stories(3, static_cast<unsigned char>(PIX_AIR));
                PixieData& mid = story(1).grid;
                for (int j = 4; j < 11; j++)
                    for (int i = 4; i < 16; i++)
                        mid.data[static_cast<std::size_t>(i + mid.w * j)] =
                            static_cast<unsigned char>(PIX_GRASS1);
                // Stair pair at the hero's destination cell: UP on story 0,
                // DOWN directly above it on story 1.
                vs->control->setxy(static_cast<short>(168),
                                   static_cast<short>(120));
                put_tile_under(vs->control, 0,
                               static_cast<unsigned char>(PIX_ZSTAIR_UP));
                put_tile_under(vs->control, 1,
                               static_cast<unsigned char>(PIX_ZSTAIR_DOWN));
                vs->control->setxy(static_cast<short>(120),
                                   static_cast<short>(120));
                // Pacing monsters on story 1 — the departure level of the
                // down-stair leg: they vanish at glide frame 1 while their
                // terrain fades (the fx-review question).
                mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 130);
                extra = add_to_story(1, Order::Living, FAMILY_ELF, 130, 90);
            },
            [&](int f) {
                const int pace = (f % 32) < 16 ? (f % 16) : 16 - (f % 16);
                place_in_story(mover, 200 + pace * 2, 130);
                place_in_story(extra, 130 + pace * 2, 90);
                if (f < 8) // approach the stair
                    place_in_story(vs->control, 120 + f * 6, 120);
                else if (f == 8)
                    place_in_story(vs->control, 168, 120);
                else if (f == 10)
                    take_to_story(vs->control, TransferKind::Stair, 1); // the up-glide (16 frames)
                // A short look-up-hold blip mid-up-glide: the alpha of the
                // level above re-bases to the ghost curve instantly, no cancel.
                keystates.set(SDLK_V, f >= 13 && f < 21);
                if (f == 55)
                    take_to_story(vs->control, TransferKind::Stair, 0); // the down-glide: entity vanish
            });
    }

    run_scene("floor_glide_fall", 56,
        [&] {
            cfg.apply_setting("effects", "floor_glide", "on");
            cfg.apply_setting("effects", "dust", "on"); // landing smear rides dust
            stack_stories(3, static_cast<unsigned char>(PIX_AIR));
            // Offset platforms: the top platform's east edge hangs over air
            // on BOTH levels below, so the two-story drop reads clean.
            PixieData& mid = story(1).grid;
            for (int j = 4; j < 9; j++)
                for (int i = 3; i < 9; i++)
                    mid.data[static_cast<std::size_t>(i + mid.w * j)] =
                        static_cast<unsigned char>(PIX_GRASS1);
            PixieData& top = story(2).grid;
            for (int j = 5; j < 8; j++)
                for (int i = 4; i < 9; i++)
                    top.data[static_cast<std::size_t>(i + top.w * j)] =
                        static_cast<unsigned char>(PIX_GRASS1);
            move_to_story(vs->control, 2, 80, 96);
        },
        [&](int f) {
            const int lap = f % 28;
            if (lap == 0)
            {
                // Reset for the second lap: a pad's two-story rise is a
                // Teleport — it snaps by design (discontinuity is the message).
                take_to_story(vs->control, TransferKind::Pad, 2, 80, 96);
            }
            else if (lap < 10)
                place_in_story(vs->control, 80 + lap * 7, 96);
            else if (lap == 10)
                fall_to_story(vs->control, 0); // off the edge: two stories down
        });

    // The depth close-ups read through the fade-below plane layers, which
    // render unconditionally (no look-up hold): this is the normal-play view
    // straight down through the air holes. One scene per depth_fx mode, all
    // from the same vantage atop a stack of 3; fog (the default) is the hero
    // and runs longer so its drift reads on the review site.
    const auto depth_scene = [&](const char* scene, const char* mode,
                                 int frames) {
        run_scene(scene, frames,
            [&] {
                cfg.apply_setting("effects", "depth_fx", mode);
                cfg.apply_setting("effects", "shadows", "on");
                stack_stories(3, static_cast<unsigned char>(PIX_GRASS1));
                for (int fl = 1; fl < 3; fl++)
                {
                    PixieData& g = story(fl).grid;
                    for (int j = 4; j < 10; j++)
                        for (int i = 5; i < 13; i++)
                            g.data[static_cast<std::size_t>(i + g.w * j)] =
                                static_cast<unsigned char>(PIX_AIR);
                }
                move_to_story(vs->control, 2);
                // Characters on the exposed lower levels: one pacing one
                // level down, one two levels down — both must read
                // progressively deeper.
                mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 90, 90);
                extra = add_to_story(0, Order::Living, FAMILY_SOLDIER, 150, 110);
            },
            [&](int f) {
                place_in_story(mover, 90 + ((f % 48) < 24 ? f % 24 : 24 - f % 24) * 2, 90);
                place_in_story(vs->control, 150 + f / 4, 120);
            });
    };
    depth_scene("depth_fog", "fog", 60);
    depth_scene("depth_haze", "haze", 30);
    depth_scene("depth_mist", "mist", 30);
    depth_scene("depth_tint", "tint", 30);

    run_scene("screen_shake", 48,
        [&] {
            cfg.apply_setting("effects", "screen_shake", "on");
            extra = world.add_ob(Order::FX, FAMILY_EXPLOSION);
            extra->setxy(static_cast<short>(170), static_cast<short>(110));
        },
        [&](int) {});

    run_scene("all_together", 144,
        [&] {
            for (const char* key : {"shadows", "reflections", "weather",
                                    "ripples", "trails", "fire_glow",
                                    "screen_shake"})
                cfg.apply_setting("effects", key, "on");
            for (int j = 9; j < 14; j++)
                for (int i = 2; i < 22; i++)
                    world.grid.data[static_cast<std::size_t>(i + world.grid.w * j)] =
                        static_cast<unsigned char>(PIX_WATER1);
            world.set_weather(WeatherKind::Clouds);
            mover = world.add_ob(Order::Living, FAMILY_SOLDIER);
            mover->setxy(static_cast<short>(70), static_cast<short>(130));
            arc = world.add_ob(Order::Weapon, FAMILY_FIREBALL);
            arc->setxy(static_cast<short>(40), static_cast<short>(60));
            fire_frame(arc);
            extra = world.add_ob(Order::FX, FAMILY_EXPLOSION);
            extra->setxy(static_cast<short>(250), static_cast<short>(90));
        },
        [&](int f) {
            mover->setxy(static_cast<short>(70 + f), static_cast<short>(130));
            arc->setxy(static_cast<short>(40 + f * 2), static_cast<short>(60 + f / 2));
            arc->set_worldz(18.0f * std::abs(std::sin(static_cast<float>(f) * 0.1f)));
        });
}


// ---------------------------------------------------------------------------
// PR #292 / P1 render scene: the floating damage and heal numbers, which are
// the ONLY production consumers of the alpha text path
// (draw_damage_number -> text::write_xy_center_alpha -> write_char_xy_alpha ->
// screen::walkputbuffertext_alpha). The scene draws five numbers over flat
// backing strips and pins, per number:
//   * the exact glyph stencil of the shipped small font -- every inked font
//     pixel is painted and every un-inked pixel of the padded box still shows
//     the backing colour (a blit that paints nothing, paints the wrong pitch
//     or smears the whole box all read differently);
//   * every painted pixel is one of the eight shades of the number's own
//     colour band [colour, colour+7] -- true both for today's flat
//     `teamcolor` plot and for a `curcolor` ramp (colour+0..colour+4 for the
//     small font's 251..255 source bytes), and false the moment a number is
//     painted out of its band;
//   * alpha is honoured: the t=0.5 row is, pixel for pixel, the SAME band
//     shade as its opaque twin drawn at alpha 127, never the opaque plot.
// The legal colours are not hardcoded: each is probed off the live palette
// through draw_rect_filled, which is the very same pointb(colour, alpha)
// primitive walkputbuffertext_alpha plots with, so the pins hold whatever
// surface format and palette the run has.
// It doubles as the capture seam for the PR's before/after stills: with
// OG_FX_CAPTURE_DIR set it dumps damage_numbers_alpha/000.ppm through the
// same fx_capture::dump_frame the effect scenes use (no GTEST_SKIP -- the
// oracle runs on every ordinary ctest run).
// ---------------------------------------------------------------------------

namespace p1_damage_numbers
{

// Backing colour for the strips the numbers are drawn over: a flat, known
// colour makes "this pixel was painted" an exact inequality instead of a
// guess about the terrain underneath.
inline constexpr unsigned char kBacking = PURE_BLACK;

// draw_walker advances a freshly pushed number by exactly one sim tick before
// drawing it (walker_draw.cpp damage_number_advance_steps: last_advance_tick
// is max on first sight, so the step count is current - created + 1 == 1),
// which costs t 0.05 and moves it 1.5px up. The scene therefore pushes
// t + 0.05 and reads the glyph box 1.5px above where it pushed.
inline constexpr float kAdvanceT = 0.05f;
inline constexpr float kAdvanceY = 1.5f;

// The production damage-number colours the sim pushes (walker_combat.cpp
// do_heal_effects / do_hit_effects): green 56 for heals -- the render gate
// keys the heal_numbers setting off that exact value -- orange 235 for the
// attacker's own copy of a hit, RED for the target's.
inline constexpr unsigned char kHealColor = 56;
inline constexpr unsigned char kAttackerColor = 235;

// draw_damage_number's alpha for a number at t = 0.5:
// static_cast<Uint8>(0.5f * 255.0f) == 127. Anything at t >= 1.0f is plotted
// at 255 -- and the gap is a real trap: 1.05f - 0.05f rounds to 0.99999994,
// one ulp BELOW 1.0f, which would quietly plot at 254. The opaque rows are
// therefore pushed a comfortable 0.1 clear of the boundary and the pin below
// is on `t >= 1.0f`, the predicate the product actually reads.
inline constexpr Uint8 kHalfAlphaValue = 127;

// A colour band as the live palette and surface actually paint it: shades
// 0..7 are the legal ones, shade 8 is the first one outside the band and is
// only ever used to prove the band pin can fail.
inline constexpr std::size_t kBandSize = 8;
inline constexpr std::size_t kProbeSize = kBandSize + 1;

struct BandProbe
{
    std::array<RGB, kProbeSize> opaque{};
    std::array<RGB, kProbeSize> half{};
};

struct NumberSpec
{
    const char* glyphs;      // what "%.0f" prints for `value`
    float value;
    unsigned char color;
    float push_t;            // t BEFORE draw_walker's one-tick advance
    bool opaque;             // does it reach draw_damage_number at t >= 1?
};

} // namespace p1_damage_numbers

TEST_F(RenderEffects, damage_number_glyphs_paint_in_the_requested_band)
{
    using namespace p1_damage_numbers;

    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);

    // EffectsCfgGuard's contract: a key it found set comes back verbatim, a
    // key that had no value comes back at its production default (off for
    // damage numbers, on for heal numbers).
    const std::string entry_damage = cfg.get_setting("effects", "damage_numbers");
    const std::string entry_heal = cfg.get_setting("effects", "heal_numbers");
    const std::string expect_damage = entry_damage.empty() ? "off" : entry_damage;
    const std::string expect_heal = entry_heal.empty() ? "on" : entry_heal;

    {
        EffectsCfgGuard guard;
        prepare_world();
        all_effects_off();
        scr()->world().set_weather(WeatherKind::None);
        fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
        cfg.apply_setting("effects", "mini_hp_bar", "off");
        cfg.apply_setting("effects", "hit_flash", "off");
        cfg.apply_setting("effects", "damage_numbers", "on");
        cfg.apply_setting("effects", "heal_numbers", "on");

        GameWorld& world = scr()->world();
        world.tick_count_ = 60u;
        walker* w = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, w);
        w->setxy(static_cast<short>(160), static_cast<short>(120));
        vs->control = w;

        effects_reset_for_testing();
        ASSERT_TRUE(do_redraw(vs)) << "setup: the scene must render once";
        ASSERT_TRUE(w->damage_numbers.empty())
            << "setup: the settling redraw must not invent numbers";

        // ---- what the live palette paints, through the plot primitive ----
        // draw_rect_filled -> hor_line_alpha -> pointb(colour, alpha) is the
        // exact call walkputbuffertext_alpha makes per source pixel, so a
        // 1x1 probe over the backing colour answers "what does shade N of
        // this band look like on this surface" without assuming a format.
        const RGB backing_rgb = [&] {
            scr()->draw_rect_filled(vs->xloc, vs->yloc, 1, 1, kBacking, 255);
            return px(vs->xloc, vs->yloc);
        }();
        const auto probe_band = [&](unsigned char color) {
            BandProbe probe;
            for (std::size_t k = 0; k < kProbeSize; k++)
            {
                const unsigned char shade =
                    static_cast<unsigned char>(color + k);
                for (int pass = 0; pass < 2; pass++)
                {
                    const Uint8 a = pass == 0 ? Uint8{255} : kHalfAlphaValue;
                    scr()->draw_rect_filled(vs->xloc, vs->yloc, 1, 1,
                                            kBacking, 255);
                    EXPECT_TRUE(same(backing_rgb, px(vs->xloc, vs->yloc)))
                        << "probe: the backing must clear between shades";
                    scr()->draw_rect_filled(vs->xloc, vs->yloc, 1, 1, shade, a);
                    (pass == 0 ? probe.opaque : probe.half)[k] =
                        px(vs->xloc, vs->yloc);
                }
            }
            return probe;
        };

        text& font = scr()->text_normal_ref();
        (void)font.query_width("99"); // sync_geometry: the lazy font pixie
        const int gw = font.sizex;
        const int gh = font.sizey;
        const int advance = gw + 1;
        ASSERT_LT(0, gw) << "setup: the small font must be loaded";
        ASSERT_LT(0, gh) << "setup: the small font must be loaded";
        ASSERT_NE(nullptr, font.letters) << "setup: font pixie data";
        ASSERT_TRUE(font.letters->valid()) << "setup: font pixie data";

        // The five numbers: the three production colours at full alpha, then
        // the same "99" twice in heal green, opaque and at half alpha, so the
        // blended row has an exact same-stencil reference.
        const NumberSpec specs[] = {
            {"12", 12.0f, kHealColor, 1.1f, true},
            {"34", 34.0f, kAttackerColor, 1.1f, true},
            {"7", 7.0f, RED, 1.1f, true},
            {"99", 99.0f, kHealColor, 1.1f, true},
            {"99", 99.0f, kHealColor, 0.55f, false},
        };
        constexpr std::size_t kCount = sizeof(specs) / sizeof(specs[0]);
        constexpr std::size_t kOpaqueRef = 3; // the alpha row's twin
        constexpr std::size_t kHalfAlpha = 4;

        std::vector<BandProbe> bands;
        for (std::size_t i = 0; i < kCount; i++)
        {
            bands.push_back(probe_band(specs[i].color));
            const BandProbe& probe = bands.back();
            for (std::size_t k = 0; k < kProbeSize; k++)
                ASSERT_FALSE(same(backing_rgb, probe.opaque[k]))
                    << "setup: colour " << int(specs[i].color) << " shade +"
                    << k << " must differ from the backing, or a painted "
                       "pixel is indistinguishable from an unpainted one";
            for (std::size_t k = 0; k < kBandSize; k++)
            {
                ASSERT_FALSE(same(probe.opaque[kBandSize], probe.opaque[k]))
                    << "setup: colour " << int(specs[i].color)
                    << " + 8 must look different from shade +" << k
                    << ", or an out-of-band plot is unobservable";
                ASSERT_FALSE(same(probe.half[k], probe.opaque[k]))
                    << "setup: colour " << int(specs[i].color) << " shade +"
                    << k << " at alpha " << int(kHalfAlphaValue)
                    << " must look different from the opaque plot, or an "
                       "ignored alpha is unobservable";
            }
        }

        // Screen layout: one row of numbers along the top of the viewport,
        // clear of the soldier in the middle. Positions are chosen on screen
        // and pushed back through the camera, so the boxes cannot drift with
        // the viewport geometry.
        const int row_y = vs->yloc + 12;
        std::vector<int> box_x(kCount, 0);
        std::vector<int> box_y(kCount, 0);
        std::vector<int> box_w(kCount, 0);

        for (std::size_t i = 0; i < kCount; i++)
        {
            const int len =
                static_cast<int>(std::string(specs[i].glyphs).size());
            const int center_x =
                vs->xloc + static_cast<int>(vs->xview) *
                               static_cast<int>(i + 1) /
                               static_cast<int>(kCount + 1);
            // Undo the camera and the one-tick advance so the number LANDS on
            // (center_x, row_y).
            const float push_x = static_cast<float>(center_x + vs->topx - vs->xloc);
            const float push_y =
                static_cast<float>(row_y + vs->topy - vs->yloc) + kAdvanceY;

            auto& dn = w->damage_numbers.emplace_back(
                push_x, push_y, specs[i].value, specs[i].color,
                world.tick_count_);
            dn.t = specs[i].push_t;

            const auto [sx, sy] = vs->project_world_point_to_gameplay_ui(
                push_x - static_cast<float>(vs->topx) + static_cast<float>(vs->xloc),
                push_y - kAdvanceY - static_cast<float>(vs->topy) +
                    static_cast<float>(vs->yloc));
            ASSERT_EQ(center_x, sx)
                << "setup: number " << i << " must land on the chosen column";
            ASSERT_EQ(row_y, sy)
                << "setup: number " << i << " must land on the chosen row";

            box_w[i] = len * advance;
            box_x[i] = sx - box_w[i] / 2; // text::write_formatted's centering
            box_y[i] = sy;
        }
        ASSERT_EQ(kCount, w->damage_numbers.size())
            << "setup: every number must be queued";

        // Wipe the probe pixel: the dumped frame must show the scene, not
        // the measurement.
        ASSERT_TRUE(do_redraw(vs)) << "setup: the probe wipe must render";
        ASSERT_EQ(kCount, w->damage_numbers.size())
            << "setup: the wipe redraw must not draw or expire the numbers";

        // Flat backing strip under each box, padded by 2px.
        constexpr int kPad = 2;
        for (std::size_t i = 0; i < kCount; i++)
        {
            ASSERT_LE(static_cast<int>(vs->xloc), box_x[i] - kPad)
                << "setup: box " << i << " must sit inside the viewport";
            ASSERT_GE(static_cast<int>(vs->endx), box_x[i] + box_w[i] + kPad)
                << "setup: box " << i << " must sit inside the viewport";
            ASSERT_LE(static_cast<int>(vs->yloc), box_y[i] - kPad)
                << "setup: box " << i << " must sit inside the viewport";
            ASSERT_GE(static_cast<int>(vs->endy), box_y[i] + gh + kPad)
                << "setup: box " << i << " must sit inside the viewport";
            scr()->draw_rect_filled(box_x[i] - kPad, box_y[i] - kPad,
                                    static_cast<Uint32>(box_w[i] + 2 * kPad),
                                    static_cast<Uint32>(gh + 2 * kPad),
                                    kBacking, 255);
        }
        for (std::size_t i = 0; i < kCount; i++)
            for (int j = -kPad; j < gh + kPad; j++)
                for (int k = -kPad; k < box_w[i] + kPad; k++)
                    ASSERT_TRUE(same(backing_rgb,
                                     px(box_x[i] + k, box_y[i] + j)))
                        << "setup: the backing strip under box " << i
                        << " must be flat at (" << k << "," << j << ")";

        // The single render pass under test.
        ASSERT_TRUE(draw_walker(*w, vs)) << "the control walker must draw";
        ASSERT_EQ(kCount, w->damage_numbers.size())
            << "no number may expire on its first frame";
        {
            std::size_t i = 0;
            for (const auto& dn : w->damage_numbers)
            {
                EXPECT_FLOAT_EQ(specs[i].push_t - kAdvanceT, dn.t)
                    << "number " << i << " must have advanced exactly one tick";
                if (specs[i].opaque)
                    EXPECT_LE(1.0f, dn.t)
                        << "number " << i
                        << " must reach the plot at full alpha";
                else
                    EXPECT_FLOAT_EQ(0.5f, dn.t)
                        << "number " << i
                        << " must reach the plot at the half-alpha t";
                i++;
            }
        }

        // ---- oracle 1: the exact stencil, inside the exact colour band ----
        std::vector<std::vector<std::pair<int, int>>> ink(kCount);
        std::vector<std::vector<std::size_t>> ink_shade(kCount);
        for (std::size_t i = 0; i < kCount; i++)
        {
            const BandProbe& probe = bands[i];
            const int len =
                static_cast<int>(std::string(specs[i].glyphs).size());
            const int stride = box_w[i] + 2 * kPad;
            std::vector<unsigned char> stencil(
                static_cast<std::size_t>(stride) *
                    static_cast<std::size_t>(gh + 2 * kPad),
                0u);
            int inked = 0;
            for (int c = 0; c < len; c++)
            {
                const std::size_t glyph_size =
                    static_cast<std::size_t>(gw) * static_cast<std::size_t>(gh);
                const std::size_t off =
                    static_cast<std::size_t>(
                        static_cast<unsigned char>(specs[i].glyphs[c])) *
                    glyph_size;
                const unsigned char* glyph = font.letters->data.get() + off;
                for (int gy = 0; gy < gh; gy++)
                    for (int gx = 0; gx < gw; gx++)
                    {
                        if (!glyph[static_cast<std::size_t>(gy * gw + gx)])
                            continue;
                        const int sx = c * advance + gx + kPad;
                        const int sy = gy + kPad;
                        stencil[static_cast<std::size_t>(sy * stride + sx)] = 1u;
                        inked++;
                    }
            }
            ASSERT_LE(8, inked)
                << "setup: the shipped font must ink at least 8 pixels for \""
                << specs[i].glyphs << "\"";

            int painted = 0;
            for (int j = 0; j < gh + 2 * kPad; j++)
                for (int k = 0; k < stride; k++)
                {
                    const RGB got = px(box_x[i] - kPad + k, box_y[i] - kPad + j);
                    if (!stencil[static_cast<std::size_t>(j * stride + k)])
                    {
                        ASSERT_TRUE(same(backing_rgb, got))
                            << "number " << i << " (\"" << specs[i].glyphs
                            << "\"): un-inked pixel (" << k << "," << j
                            << ") must keep the backing colour, got ("
                            << int(got.r) << "," << int(got.g) << ","
                            << int(got.b) << ")";
                        continue;
                    }
                    const bool half = (i == kHalfAlpha);
                    const std::array<RGB, kProbeSize>& table =
                        half ? probe.half : probe.opaque;
                    std::size_t shade = kProbeSize;
                    for (std::size_t q = 0; q < kBandSize; q++)
                        if (same(table[q], got))
                        {
                            shade = q;
                            break;
                        }
                    ASSERT_GT(kBandSize, shade)
                        << "number " << i << " (\"" << specs[i].glyphs
                        << "\"): pixel (" << k << "," << j << ") painted ("
                        << int(got.r) << "," << int(got.g) << "," << int(got.b)
                        << "), which is no shade of colour "
                        << int(specs[i].color) << "'s band "
                        << int(specs[i].color) << ".."
                        << int(specs[i].color) + 7 << " plotted at alpha "
                        << (half ? int(kHalfAlphaValue) : 255);
                    ink[i].emplace_back(k, j);
                    ink_shade[i].push_back(shade);
                    painted++;
                }
            ASSERT_EQ(inked, painted)
                << "number " << i << " must paint its whole glyph stencil";
        }

        // ---- oracle 2: alpha is honoured, shade for shade ----
        // Same glyphs, same colour, two alphas: every pixel of the t=0.5 row
        // must be its opaque twin's shade drawn at alpha 127, which the setup
        // pins is a different colour from the opaque plot of that shade.
        ASSERT_EQ(ink[kOpaqueRef].size(), ink[kHalfAlpha].size())
            << "the alpha row must ink the same stencil as its opaque twin";
        for (std::size_t p = 0; p < ink[kOpaqueRef].size(); p++)
        {
            ASSERT_EQ(ink[kOpaqueRef][p], ink[kHalfAlpha][p])
                << "the two rows must ink the same offsets";
            EXPECT_EQ(ink_shade[kOpaqueRef][p], ink_shade[kHalfAlpha][p])
                << "pixel " << p << " of the half-alpha number must be the "
                   "same band shade as its opaque twin, blended";
        }

        // Capture seam for the PR's before/after stills
        // (scripts/media/capture_pr292.sh). The oracle above ran either way.
        if (getenv("OG_FX_CAPTURE_DIR"))
            fx_capture::dump_frame(vs, "damage_numbers_alpha", 0);

        w->damage_numbers.clear();
        effects_reset_for_testing();
        restore_world(vs);
    }

    EXPECT_EQ(expect_damage, cfg.get_setting("effects", "damage_numbers"))
        << "the scene must leave effects/damage_numbers as it found it";
    EXPECT_EQ(expect_heal, cfg.get_setting("effects", "heal_numbers"))
        << "the scene must leave effects/heal_numbers as it found it";
}

// Issue #268: a refused special must travel through the same player-input /
// event-dispatch path as a live game.  Calling walker::special() here would
// prove only the scripted hook; it would skip the seat-targeted SimEventLog
// notification and the screen HUD consumer that the player actually sees.
TEST_F(RenderEffects, special_failure_reason_reaches_player_hud)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    GameWorld& world = scr()->world();
    EffectsCfgGuard guard;
    prepare_world();
    all_effects_off();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    world.set_weather(WeatherKind::None);

    struct HudSceneGuard
    {
        screen* screen_ptr;
        viewscreen* view_ptr;
        bool saved_gameplay_active;
        short saved_mynum;
        short saved_global_player_index;
        short saved_my_team;

        HudSceneGuard(screen* s, viewscreen* v)
            : screen_ptr(s)
            , view_ptr(v)
            , saved_gameplay_active(
                  og::runtime::current_session->gameplay_active_)
            , saved_mynum(v->mynum)
            , saved_global_player_index(v->global_player_index_)
            , saved_my_team(v->my_team)
        {
            og::runtime::current_session->gameplay_active_ = false;
        }

        ~HudSceneGuard()
        {
            view_ptr->control = nullptr;
            screen_ptr->world().delete_objects();
            ctx().sim_events->clear();
            view_ptr->clear_text();
            view_ptr->mynum = saved_mynum;
            view_ptr->global_player_index_ = saved_global_player_index;
            view_ptr->my_team = saved_my_team;
            og::runtime::current_session->gameplay_active_ =
                saved_gameplay_active;
        }
    } scene_guard(scr(), vs);

    og::runtime::current_session->gameplay_active_ = false;
    vs->mynum = 0;
    vs->global_player_index_ = 0;
    vs->my_team = 0;

    const auto run_refusal = [&](unsigned char family, char special,
                                 Sint32 x, Sint32 y, signed char direction,
                                 const char* expected, int capture_frame) {
        vs->control = nullptr;
        world.delete_objects();
        ctx().sim_events->clear();
        vs->clear_text();
        reset_viewscreen_input_debounce();

        walker* hero = world.add_ob(Order::Living, family);
        ASSERT_NE(nullptr, hero);
        hero->setxy(x, y);
        hero->set_curdir(direction);
        hero->set_enddir(direction);
        hero->set_lastx(hero->stepsize() *
                        (direction == FACE_LEFT ? -1 : 1));
        hero->set_lasty(0);
        hero->set_user(0);
        hero->set_act_type(ACT_CONTROL);
        hero->stats()->set_magicpoints(500.0f);
        hero->set_current_special(special);
        vs->control = hero;

        // Establish the real terrain/hero frame before the cue.
        ASSERT_TRUE(do_redraw(vs));
        const int hud_width = vs->endx - vs->xloc;
        constexpr int kHudTextY = 24;
        constexpr int kHudTextHeight = 20;
        ASSERT_LE(vs->yloc + kHudTextY + kHudTextHeight, vs->endy);
        const std::vector<RGB> before =
            grab_rect(vs->xloc, vs->yloc + kHudTextY, hud_width,
                      kHudTextHeight);

        InputState input{};
        input.players[0].pressed[static_cast<int>(InputAction::Special)] = true;
        input.players[0].held[static_cast<int>(InputAction::Special)] = true;
        vs->process_input(input); // real sim_process_player_input path

        og::sim::SimEventBatch batch;
        batch.events = ctx().sim_events->drain();
        ASSERT_EQ(2u, batch.events.size())
            << "a refused player cast emits its targeted clang and notification";
        ASSERT_EQ(og::sim::EventKind::Notification, batch.events.back().kind);
        ASSERT_EQ(std::string(expected), batch.events.back().text);
        ASSERT_EQ(0, batch.events.back().target_player);

        scr()->dispatch_cosmetic_events(batch);
        ASSERT_EQ(std::string(expected), vs->textlist[0])
            << "the seat-targeted sim event must enter this player's HUD feed";
        ASSERT_TRUE(do_redraw(vs));
        const std::vector<RGB> after =
            grab_rect(vs->xloc, vs->yloc + kHudTextY, hud_width,
                      kHudTextHeight);
        ASSERT_FALSE(rects_equal(before, after))
            << "the refusal reason must change pixels in the HUD text band";

        if (getenv("OG_FX_CAPTURE_DIR"))
            fx_capture::dump_frame(vs, "special_failure_reasons", capture_frame);
    };

    // Soldier charge at the left map edge, facing out of the map.
    run_refusal(FAMILY_SOLDIER, 1, 0, 128, FACE_LEFT, "PATH BLOCKED", 0);
    // Cleric resurrection with no bloodstain in the world.
    run_refusal(FAMILY_CLERIC, 4, 160, 128, FACE_RIGHT, "NO CORPSE NEARBY", 1);

    restore_world(vs);
}

// Pin the TESTING capture hook in screen::buffer_to_screen: with OG_DUMP_DIR
// set, every 3rd presented frame lands as a P6 PPM. scripts/fx_review's menu
// tours depend on this (blocking menu loops never return to a test loop).
#include <fstream>

TEST_F(RenderEffects, capture_dump_hook_writes_ppm_frames)
{
    const std::string dir =
        std::string(::testing::TempDir()) + "og_dump_hook_pin";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    setenv("OG_DUMP_DIR", dir.c_str(), 1);
    for (int i = 0; i < 3; i++)
        scr()->buffer_to_screen(0, 0, 320, 200);
    unsetenv("OG_DUMP_DIR");

    // 3 presents guarantee at least one dump regardless of the every-3rd
    // counter's phase.
    int frames = 0;
    std::string first;
    for (const auto& e : std::filesystem::directory_iterator(dir))
        if (e.path().extension() == ".ppm")
        {
            frames++;
            if (first.empty() || e.path().string() < first)
                first = e.path().string();
        }
    ASSERT_GE(frames, 1) << "hook should write every 3rd presented frame";
    std::ifstream f(first, std::ios::binary);
    char header[2] = {0, 0};
    f.read(header, 2);
    ASSERT_EQ('P', header[0]);
    ASSERT_EQ('6', header[1]);
    std::filesystem::remove_all(dir);
}

// Plane-presentation v2 gate regressions: capture/spectator cameras (which
// show a level with no control walker, through editor_level_) MUST render the
// overhang shadows — only the level editor's authoring view suppresses them.
TEST_F(RenderEffects, overhang_shadows_render_for_a_capture_camera_showing_a_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    EffectsCfgGuard guard;
    prepare_world();
    all_effects_off();
    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_AIR));
    PixieData& up = story(1).grid;
    for (int j = 4; j < 8; j++)
        for (int i = 4; i < 10; i++)
            up.data[static_cast<std::size_t>(i + up.w * j)] = static_cast<unsigned char>(PIX_GRASS1);
    walker* control = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, control);
    vs->control = nullptr;
    vs->editor_level_ = 0; // spectator/capture camera on the bottom level
    vs->editor_authoring_view_ = false;
    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("render", "overhang_shadow"))
        << "a capture camera's draw of a level must include the shadow pass";

    // The editor's authoring view suppresses it.
    vs->editor_authoring_view_ = true;
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_FALSE(trace_contains("render", "overhang_shadow"))
        << "the editor authoring view must stay clean";

    vs->editor_level_ = -1;
    vs->editor_authoring_view_ = false;
    effects_reset_for_testing();
    restore_world(vs);
}

// Render-cost benchmark for large world canvases (the "fullscreen at small
// sprite scale is 1fps" report). Env-gated: set OG_BENCH=1; prints ms/frame
// per effect configuration to stderr so a profiler run can be focused.
TEST_F(RenderEffects, zz_bench_large_canvas_redraw)
{
    if (getenv("OG_BENCH") == nullptr)
        GTEST_SKIP() << "set OG_BENCH=1 to run the large-canvas benchmark";

    scr()->set_world_canvas_pinned_classic(false);
    EffectsCfgGuard cfg_guard;
    // A REAL level (objects, terrain variety) rather than the empty fixture
    // grid: weather/depth effects gate on outdoor terrain, and tile/sprite
    // draw costs only show against real content.
    scr()->save_data.scen_num = 1;
    ASSERT_TRUE(scr()->load_level());
    scr()->world().mysmoother.set_target(scr()->world().grid);
    viewscreen* vs = view0();

    E_Screen->set_world_canvas_size(1920, 1200);
    scr()->set_active_canvas(CanvasTarget::World);
    scr()->relayout_views();
    ASSERT_TRUE(do_redraw(vs)); // settle camera on the new canvas

    struct Config { const char* name; WeatherKind weather; const char* depth; };
    const Config configs[] = {
        {"bare",          WeatherKind::None,   "off"},
        {"depth_fog",     WeatherKind::None,   "fog"},
        {"clouds",        WeatherKind::Clouds, "off"},
        {"rain",          WeatherKind::Rain,   "off"},
        {"snow",          WeatherKind::Snow,   "off"},
        {"clouds_fog",    WeatherKind::Clouds, "fog"},
    };
    for (const Config& c : configs)
    {
        scr()->world().set_weather(c.weather);
        cfg.apply_setting("effects", "depth_fx", c.depth);
        ASSERT_TRUE(do_redraw(vs)); // warm
        const Uint64 t0 = SDL_GetTicks();
        constexpr int kFrames = 40;
        for (int i = 0; i < kFrames; ++i)
        {
            ASSERT_TRUE(do_redraw(vs));
            scr()->buffer_to_screen(0, 0, scr()->canvas_w(), scr()->canvas_h());
        }
        const Uint64 elapsed = SDL_GetTicks() - t0;
        fprintf(stderr, "[bench 1920x1200] %-12s %6.2f ms/frame\n", c.name,
                static_cast<double>(elapsed) / kFrames);
    }

    // Deepest zoom exercises the actual 3200x2000 raw upload that replaced
    // the old fullscreen-relative small-sprite path.
    scr()->world().set_weather(WeatherKind::None);
    cfg.apply_setting("effects", "depth_fx", "off");
	E_Screen->set_world_zoom(1, og::WorldScaleMode::Integer);
	scr()->relayout_views();
	ASSERT_TRUE(do_redraw(vs));
	{
		const Uint64 t0 = SDL_GetTicks();
		constexpr int kFrames = 10;
		for (int i = 0; i < kFrames; ++i)
		{
			ASSERT_TRUE(do_redraw(vs));
			scr()->buffer_to_screen(0, 0, scr()->canvas_w(), scr()->canvas_h());
		}
		const Uint64 elapsed = SDL_GetTicks() - t0;
		fprintf(stderr, "[bench 3200x2000] zoom_0.1_raw %6.2f ms/frame\n",
		        static_cast<double>(elapsed) / kFrames);
	}

	// Measure the live world-only smart-filter path at zoom 0.5, whose
	// 1280x800 doubled scratch is within the production pixel budget.
	struct SmartConfig { const char* name; og::WorldScaleMode mode; };
	for (const SmartConfig& smart : {
	         SmartConfig{"world_sai", og::WorldScaleMode::Sai},
	         SmartConfig{"world_eagle", og::WorldScaleMode::Eagle}})
    {
		E_Screen->set_world_zoom(5, smart.mode);
		scr()->relayout_views();
		E_Screen->begin_gameplay_frame();
		ASSERT_TRUE(E_Screen->gameplay_ui_overlay_active());
        ASSERT_TRUE(do_redraw(vs));
        scr()->buffer_to_screen(0, 0, scr()->canvas_w(), scr()->canvas_h()); // warm render2
		ASSERT_TRUE(E_Screen->last_world_present_used_smart_surface());
        const Uint64 t0 = SDL_GetTicks();
        constexpr int kFrames = 10;
        for (int i = 0; i < kFrames; ++i)
        {
			E_Screen->begin_gameplay_frame();
			ASSERT_TRUE(E_Screen->gameplay_ui_overlay_active());
            ASSERT_TRUE(do_redraw(vs));
            scr()->buffer_to_screen(0, 0, scr()->canvas_w(), scr()->canvas_h());
        }
        const Uint64 elapsed = SDL_GetTicks() - t0;
		fprintf(stderr, "[bench 640x400] %-12s %6.2f ms/frame\n", smart.name,
                static_cast<double>(elapsed) / kFrames);
    }

	E_Screen->set_world_zoom(og::kZoomStepsMax, og::WorldScaleMode::Integer);
    scr()->set_active_canvas(CanvasTarget::UI);
    scr()->relayout_views();
    restore_world(vs);
}

// ---------------------------------------------------------------------------
// The two global settings that moved out of the retired in-game options menu
// and into GRAPHICS FX / DISPLAY (docs/pause-menu-design.md §7.3).
//
// COLOR CYCLING inverts this suite's usual convention. Every other effects/*
// key is "off => no extra work => byte-identical"; palette cycling has been
// ON since the screen constructor, so ON is the identity state and OFF is
// the change. The pins below are written that way round on purpose.

namespace
{
// An independent oracle for adjust_palette's transform: each component is
// scaled by (100 + 10 * steps)% and offset by `steps`, then clamped to the
// 6-bit VGA range.
unsigned char gamma_component(unsigned char value, int steps)
{
    int scaled = (static_cast<int>(value) * (100 + steps * 10)) / 100 + steps;
    return static_cast<unsigned char>(std::clamp(scaled, 0, 63));
}

std::array<unsigned char, 768> gamma_expected(
    const std::array<unsigned char, 768>& source, int steps)
{
    std::array<unsigned char, 768> out{};
    for (std::size_t i = 0; i < out.size(); ++i)
        out[i] = gamma_component(source[i], steps);
    return out;
}

// The SetPalette sim event the server emits on every keyframe (and on the
// cheat palette flip): screen.cpp turns it into a raw set_palette, which is
// exactly what used to wipe the player's brightness.
void dispatch_set_palette_event(int palette_id)
{
    og::sim::SimEventBatch batch;
    og::sim::Event event;
    event.kind = og::sim::EventKind::SetPalette;
    event.a = static_cast<std::uint32_t>(palette_id);
    event.b = 0u;
    batch.events.push_back(std::move(event));
    scr()->dispatch_cosmetic_events(batch);
}

class BrightnessGuard
{
public:
    BrightnessGuard()
        : saved_cfg_(cfg.get_setting("graphics", "brightness"))
        , saved_steps_(display_brightness_steps())
    {}
    ~BrightnessGuard()
    {
        cfg.apply_setting("graphics", "brightness",
                          saved_cfg_.empty() ? "0" : saved_cfg_);
        set_display_brightness_steps(saved_steps_);
        set_palette(scr()->ourpalette);
    }
    BrightnessGuard(const BrightnessGuard&) = delete;
    BrightnessGuard& operator=(const BrightnessGuard&) = delete;

private:
    std::string saved_cfg_;
    Sint32 saved_steps_;
};
} // namespace

// BRIGHTNESS: the applied gamma now lives in session state and set_palette
// re-applies it, so the palette swaps that used to silently reset it (the
// keyframe SetPalette event, the cheat palette, level start) no longer can.
TEST_F(RenderEffects, brightness_survives_every_palette_set)
{
    BrightnessGuard guard;
    const std::array<unsigned char, 768> base = scr()->ourpalette;
    const std::array<unsigned char, 768> blue = scr()->bluepalette;

    set_display_brightness_steps(2);
    set_palette(scr()->ourpalette);
    const std::array<unsigned char, 768> lit = gamma_expected(base, 2);
    EXPECT_TRUE(std::equal(lit.begin(), lit.end(),
                           og::runtime::current_session->curpal_.begin()))
        << "set_palette must hand the display the gamma-corrected palette";
    EXPECT_FALSE(std::equal(base.begin(), base.end(),
                            og::runtime::current_session->curpal_.begin()))
        << "a +2 brightness must actually change the displayed colors";

    // The regression: a keyframe palette sync re-sets the base palette.
    dispatch_set_palette_event(0);
    EXPECT_TRUE(std::equal(lit.begin(), lit.end(),
                           og::runtime::current_session->curpal_.begin()))
        << "the keyframe SetPalette event must not wipe brightness";

    // The cheat/blue palette takes the same correction.
    dispatch_set_palette_event(1);
    const std::array<unsigned char, 768> lit_blue = gamma_expected(blue, 2);
    EXPECT_TRUE(std::equal(lit_blue.begin(), lit_blue.end(),
                           og::runtime::current_session->curpal_.begin()))
        << "the blue palette must be corrected too, not reset to raw";

    // Darkening is the same path with the opposite sign.
    set_display_brightness_steps(-3);
    dispatch_set_palette_event(0);
    const std::array<unsigned char, 768> dark = gamma_expected(base, -3);
    EXPECT_TRUE(std::equal(dark.begin(), dark.end(),
                           og::runtime::current_session->curpal_.begin()));

    // Identity: at the shipped default the palette reaches the display
    // byte-for-byte, exactly as before this hook existed.
    set_display_brightness_steps(0);
    dispatch_set_palette_event(0);
    EXPECT_TRUE(std::equal(base.begin(), base.end(),
                           og::runtime::current_session->curpal_.begin()))
        << "brightness 0 must be byte-identical to the un-hooked path";
}

// FREEZE TIME (#365): the time stop switches the display to bluepalette, and
// that palette must actually be blue. It is our.pal with red and green halved
// from entry 32 on (the mirror of the red-shifted palette); the two grey
// ramps below 32 stay as they are. The pixel half proves the switch reaches
// the screen and that switching back restores the normal colours.
TEST_F(RenderEffects, freeze_time_palette_is_blue_shifted)
{
    BrightnessGuard guard;
    set_display_brightness_steps(0);
    const std::array<unsigned char, 768>& our = scr()->ourpalette;
    const std::array<unsigned char, 768>& blue = scr()->bluepalette;

    for (std::size_t i = 0; i < 32; ++i)
    {
        for (std::size_t c = 0; c < 3; ++c)
            ASSERT_EQ(our[i * 3 + c], blue[i * 3 + c])
                << "entry " << i << " component " << c
                << ": the grey ramps below 32 keep their colour";
    }
    for (std::size_t i = 32; i < 256; ++i)
    {
        ASSERT_EQ(our[i * 3 + 0] / 2, blue[i * 3 + 0])
            << "entry " << i << ": red is halved";
        ASSERT_EQ(our[i * 3 + 1] / 2, blue[i * 3 + 1])
            << "entry " << i << ": green is halved";
        ASSERT_EQ(our[i * 3 + 2], blue[i * 3 + 2])
            << "entry " << i << ": blue is kept";
    }
    // One entry by its numbers, so the loop above cannot just restate the
    // code: entry 100 is (45,24,45) in our.pal.
    ASSERT_EQ(45, our[300]);
    ASSERT_EQ(24, our[301]);
    ASSERT_EQ(45, our[302]);
    EXPECT_EQ(22, blue[300]);
    EXPECT_EQ(12, blue[301]);
    EXPECT_EQ(45, blue[302]);

    constexpr unsigned char kSpot = 100;
    constexpr int kX = 40;
    constexpr int kY = 40;
    const auto paint_and_read = [&] {
        ScopedCanvasTarget world_canvas(*scr(), CanvasTarget::World);
        scr()->fastbox(kX, kY, 4, 4, kSpot);
        return px(kX + 1, kY + 1);
    };

    dispatch_set_palette_event(1);
    EXPECT_EQ(1, static_cast<int>(scr()->world().current_palette_id));
    const RGB frozen = paint_and_read();
    EXPECT_EQ(88, frozen.r) << "the time stop draws colour 100 blue";
    EXPECT_EQ(48, frozen.g);
    EXPECT_EQ(180, frozen.b);

    dispatch_set_palette_event(0);
    EXPECT_EQ(0, static_cast<int>(scr()->world().current_palette_id));
    const RGB thawed = paint_and_read();
    EXPECT_EQ(180, thawed.r) << "the thaw draws colour 100 in its own colour";
    EXPECT_EQ(96, thawed.g);
    EXPECT_EQ(180, thawed.b);
}

// The boot seed: the applied gamma comes from cfg, which is what the old
// prefs[PREF_GAMMA] never did (viewscreen::gamma was constructed at 0 and
// the stored pref was never read back).
TEST_F(RenderEffects, brightness_seeds_and_reloads_from_cfg)
{
    BrightnessGuard guard;

    cfg.apply_setting("graphics", "brightness", "-2");
    reload_display_brightness_from_cfg();
    EXPECT_EQ(-2, display_brightness_steps());
    set_palette(scr()->ourpalette);
    const std::array<unsigned char, 768> dark =
        gamma_expected(scr()->ourpalette, -2);
    EXPECT_TRUE(std::equal(dark.begin(), dark.end(),
                           og::runtime::current_session->curpal_.begin()));

    // Out-of-range and unparseable stored values never reach the palette.
    cfg.apply_setting("graphics", "brightness", "99");
    reload_display_brightness_from_cfg();
    EXPECT_EQ(og::ui::kBrightnessStepMax, display_brightness_steps());
    cfg.apply_setting("graphics", "brightness", "bright");
    reload_display_brightness_from_cfg();
    EXPECT_EQ(0, display_brightness_steps());
}

// COLOR CYCLING: ON is today's behavior. The palette bands rotate exactly as
// they always have; OFF is the new state, and it is the one that changes
// what the player sees.
TEST_F(RenderEffects, color_cycling_on_is_the_classic_rotation)
{
    EffectsCfgGuard guard;
    const short saved_mode = scr()->cyclemode;

    cfg.apply_setting("effects", "color_cycling", "on");
    scr()->cyclemode = cfg.is_on("effects", "color_cycling") ? 1 : 0;
    ASSERT_EQ(1, scr()->cyclemode) << "ON must drive the live cycle flag";

    set_palette(scr()->ourpalette);
    const std::array<unsigned char, 768> before =
        og::runtime::current_session->curpal_;

    // What the game loop does once per sim tick (game_loop.cpp: if
    // (s.cyclemode) s.do_cycle(...)).
    if (scr()->cyclemode)
        scr()->do_cycle(0, 1);
    const std::array<unsigned char, 768> after =
        og::runtime::current_session->curpal_;

    // One rotation step: each orange index takes the color of the index
    // below it, and the band's first index takes the old last one.
    for (int index = ORANGE_END; index > ORANGE_START; --index)
    {
        const std::size_t dst = static_cast<std::size_t>(index) * 3;
        const std::size_t src = static_cast<std::size_t>(index - 1) * 3;
        for (std::size_t c = 0; c < 3; ++c)
            EXPECT_EQ(before[src + c], after[dst + c])
                << "orange index " << index << " component " << c;
    }
    for (std::size_t c = 0; c < 3; ++c)
        EXPECT_EQ(before[static_cast<std::size_t>(ORANGE_END) * 3 + c],
                  after[static_cast<std::size_t>(ORANGE_START) * 3 + c]);
    // The water band rotates on the same tick.
    for (int index = WATER_END; index > WATER_START; --index)
    {
        const std::size_t dst = static_cast<std::size_t>(index) * 3;
        const std::size_t src = static_cast<std::size_t>(index - 1) * 3;
        for (std::size_t c = 0; c < 3; ++c)
            EXPECT_EQ(before[src + c], after[dst + c])
                << "water index " << index << " component " << c;
    }
    // Nothing outside the two cycling bands moves.
    for (std::size_t i = 0; i < before.size(); ++i)
    {
        const std::size_t index = i / 3;
        if (index >= WATER_START && index <= ORANGE_END)
            continue;
        EXPECT_EQ(before[i], after[i]) << "palette byte " << i;
    }

    scr()->cyclemode = saved_mode;
    set_palette(scr()->ourpalette);
}

namespace
{
// A ClientOnly local-transport shadow, the minimum game_frame_with_result()
// needs to run real frames on the gameplay screen (the authoritative server
// step is skipped in this mode, so an empty world cannot end the level
// mid-test). Torn down on every exit path so nothing leaks into the rest of
// the binary.
class ScopedClientOnlyShadow
{
public:
    ScopedClientOnlyShadow(og::runtime::GameSession& session,
                           screen& gameplay_screen)
        : session_(&session)
    {
        server_transport_ = og::sim::InProcessTransport::create_server();
        server_transport_->accept_connections();
        client_transport_ = server_transport_->create_client_transport();
        og::runtime::reset_network_client_transport_shadow(
            session,
            gameplay_screen,
            std::static_pointer_cast<og::sim::ITransport>(client_transport_),
            client_transport_->local_peer_id(),
            static_cast<std::size_t>(0u));
    }
    ~ScopedClientOnlyShadow()
    {
        og::runtime::clear_local_transport_shadow(*session_);
    }
    ScopedClientOnlyShadow(const ScopedClientOnlyShadow&) = delete;
    ScopedClientOnlyShadow& operator=(const ScopedClientOnlyShadow&) = delete;

private:
    og::runtime::GameSession* session_;
    std::shared_ptr<og::sim::InProcessTransport> server_transport_;
    std::shared_ptr<og::sim::InProcessTransport> client_transport_;
};

og::runtime::GameSession* gameplay_session()
{
    if (og::runtime::current_game_session != nullptr)
        return og::runtime::current_game_session;
    return dynamic_cast<og::runtime::GameSession*>(og::runtime::current_session);
}
} // namespace

// OFF freezes the bands. The rule lives in the FRAME, not in this test: once
// per sim tick game_loop.cpp runs `if (s.cyclemode) s.do_cycle(...)`, and
// cyclemode itself is derived from cfg by apply_level_start_global_settings.
// So the guard is driven through a real game_frame_with_result() loop and the
// flag through the real level-start seeding -- a local `if (cyclemode)` around
// do_cycle would make "frozen" true by construction. The ON leg runs the same
// harness so the frozen oracle cannot be a dead-path artifact.
TEST_F(RenderEffects, color_cycling_off_freezes_the_bands)
{
    EffectsCfgGuard guard;
    screen* const game_screen = scr();
    const short saved_mode = game_screen->cyclemode;
    const signed char saved_timer_wait = game_screen->world().timer_wait;

    og::runtime::GameSession* const session = gameplay_session();
    ASSERT_NE(nullptr, session) << "the frame loop needs a GameSession";

    prepare_world();
    game_screen->world().end = 0;
    ScopedClientOnlyShadow shadow(*session, *game_screen);
    ASSERT_TRUE(og::runtime::local_transport_active(*session))
        << "game_frame_with_result bails out without a local transport";

    cfg.apply_setting("effects", "color_cycling", "off");
    apply_level_start_global_settings(*game_screen);
    ASSERT_EQ(0, game_screen->cyclemode)
        << "OFF must reach the live flag through the level-start seeding";

    set_palette(game_screen->ourpalette);
    const std::array<unsigned char, 768> before =
        og::runtime::current_session->curpal_;

    constexpr std::uint32_t kTickMs =
        static_cast<std::uint32_t>(og::sim::DEFAULT_SIM_TICK_MS);
    std::uint32_t fake_now = 100000u;
    int ticks = 0;
    GameLoopFrameState st;
    st.sim_pacer.configure(kTickMs, fake_now);
    st.render_pacer.configure(kTickMs, fake_now);
    GameLoopDeps deps;
    deps.enable_render = false;
    deps.enable_event_poll = false;
    deps.fixed_tick_ms = kTickMs;
    deps.now_ms = [&fake_now]() { return fake_now; };
    deps.sleep_ms = [](std::uint32_t) {};
    deps.after_act = [&ticks](screen&) { ++ticks; };

    const auto run_frames = [&](int count) {
        for (int i = 0; i < count; ++i)
        {
            fake_now += kTickMs;
            ASSERT_EQ(GameFrameResult::Continue,
                      game_frame_with_result(*game_screen, st, deps))
                << "the frame loop must keep running";
        }
    };

    run_frames(3);
    ASSERT_EQ(3, ticks)
        << "three sim ticks ran, so the frame's cycle guard was reached "
           "three times";
    EXPECT_TRUE(std::equal(before.begin(), before.end(),
                           og::runtime::current_session->curpal_.begin()))
        << "with cycling off no palette index may move";

    cfg.apply_setting("effects", "color_cycling", "on");
    apply_level_start_global_settings(*game_screen);
    ASSERT_EQ(1, game_screen->cyclemode)
        << "ON must reach the live flag through the same seeding";
    ticks = 0;
    run_frames(1);
    ASSERT_EQ(1, ticks);
    EXPECT_FALSE(std::equal(before.begin(), before.end(),
                            og::runtime::current_session->curpal_.begin()))
        << "the same frame rotates the bands when cycling is on";

    game_screen->cyclemode = saved_mode;
    game_screen->world().timer_wait = saved_timer_wait;
    set_palette(game_screen->ourpalette);
    restore_world(view0());
}

// The live toggle: clicking the GRAPHICS FX row flips cfg AND the live
// cyclemode, so the change is visible without leaving the menu.
TEST_F(RenderEffects, color_cycling_toggle_flips_cfg_and_the_live_flag)
{
    EffectsCfgGuard guard;
    const short saved_mode = scr()->cyclemode;

    cfg.apply_setting("effects", "color_cycling", "on");
    scr()->cyclemode = 1;

    toggle_color_cycling();
    EXPECT_FALSE(cfg.is_on("effects", "color_cycling"));
    EXPECT_EQ(0, scr()->cyclemode) << "the click must reach the live flag";

    toggle_color_cycling();
    EXPECT_TRUE(cfg.is_on("effects", "color_cycling"));
    EXPECT_EQ(1, scr()->cyclemode);

    scr()->cyclemode = saved_mode;
}

// Uncapped render paths advance the effects frame tick on the wall clock (one
// advance per 14 ms, the classic 72 fps cadence) instead of once per call, so
// machine-rate presenting cannot speed up weather/ripple/trail animation. The
// gate is exercised through the injected-clock entry point; the default
// per-call behavior every other test relies on is pinned at the end.
TEST(EffectsCadence, wall_clock_gates_frame_advancement)
{
	effects_reset_for_testing();
	ASSERT_EQ(0u, effects_frame_tick());

	effects_set_wall_clock_cadence(true);
	// First call configures the pacer: deadline lands one interval out, so
	// no advance yet.
	effects_advance_frame_at(100000);
	ASSERT_EQ(0u, effects_frame_tick())
	    << "first gated call must only arm the 14 ms deadline";
	effects_advance_frame_at(100014);
	ASSERT_EQ(1u, effects_frame_tick()) << "deadline reached: one advance";
	effects_advance_frame_at(100020);
	ASSERT_EQ(1u, effects_frame_tick())
	    << "mid-interval call must not advance";
	effects_advance_frame_at(100028);
	ASSERT_EQ(2u, effects_frame_tick()) << "next deadline: one advance";
	// A machine-rate burst inside one interval still yields zero advances.
	for (std::uint32_t now = 100029; now < 100042; ++now)
		effects_advance_frame_at(now);
	ASSERT_EQ(2u, effects_frame_tick())
	    << "13 calls inside one interval must not advance the tick";

	effects_set_wall_clock_cadence(false);
	effects_advance_frame();
	ASSERT_EQ(3u, effects_frame_tick())
	    << "with the cadence off every call advances, as all capped paths "
	       "and tests rely on";

	effects_reset_for_testing();
}

// ---- Per-order gates of the render store (trails, dust, fall cue) ----

// Rule: a fall cue plays only in the view of the floor it LANDS on. The
// camera sits on floor 1 while a second walker drops 1 -> 0: the cue is
// recorded (8 frames) but the floor-1 pass must not draw it. The TRACE is
// the oracle (it fires only when a cue pixel was painted), so no pixel
// occlusion question arises. Positive control: the same cue, same frame,
// seen from the landing floor 0, paints.
TEST_F(RenderEffects, fall_cue_draws_only_in_the_view_of_its_landing_level)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* faller = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, faller);
    const std::uint32_t id = faller->entity_id();
    ASSERT_NE(0u, id);

    effects_reset_for_testing();
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    effects_advance_frame();
    take_to_story(faller, TransferKind::Fall, 0); // the instant air fall, straight down
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fall_cue start id="))
        << "the drop seen from the level above must still record a cue";
    ASSERT_EQ(8u, effects_fall_cue_frames_left(id));
    ASSERT_FALSE(trace_contains("effects", "fall_cue floor=1"))
        << "a cue landing on the bottom level must not paint in the view above";

    // Control: same frame tick, camera moved to the landing level.
    move_to_story(w, 0);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_TRUE(trace_contains("effects", "fall_cue floor=0"))
        << "the landing level's view must paint the cue";
    ASSERT_EQ(8u, effects_fall_cue_frames_left(id));

    effects_reset_for_testing();
    restore_world(vs);
}

// Rule: trails track WEAPONS only. The weapon list also parks effects: a
// broken door hands its spot to the core:door_open FX through
// og.add_weap_ob('fx', ...) (packs/core/lib/weapon_door.lua), and that FX
// must never enter the trail store, while an arrow beside it does.
TEST_F(RenderEffects, trails_skip_effects_parked_in_the_weapon_list)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "trails", "on");

    const int door_open = og::families::resolve_family_string_id(
        Order::FX, "core:door_open");
    ASSERT_GE(door_open, 0) << "core:door_open must be registered";

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    GameWorld& world = scr()->world();
    walker* w = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, w);
    w->setxy(160, 120);
    vs->control = w;
    walker* opened = world.add_weap_ob(Order::FX, door_open);
    ASSERT_NE(nullptr, opened);
    ASSERT_EQ(Order::FX, opened->query_order());
    opened->setxy(192, 96);
    walker* arrow = world.add_ob(Order::Weapon, FAMILY_ARROW);
    ASSERT_NE(nullptr, arrow);
    arrow->setxy(200, 140);
    const std::uint32_t fx_id = opened->entity_id();
    const std::uint32_t arrow_id = arrow->entity_id();
    ASSERT_NE(0u, fx_id);
    ASSERT_NE(0u, arrow_id);

    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(1u, effects_store_depth(arrow_id))
        << "control: the arrow in the weapon list is tracked";
    ASSERT_EQ(0u, effects_store_depth(fx_id))
        << "the door-open FX parked in the weapon list must not be tracked";
    ASSERT_EQ(1u, effects_store_size());

    effects_reset_for_testing();
    restore_world(vs);
}

// Rule: dust shakes loose only from LIVING movers on the level above. A
// life gem lying on the level above sits in the object list next to a
// living; with every other store writer (shadows/reflections/ripples/trails)
// off, only the living may enter the dust store.
TEST_F(RenderEffects, dust_tracks_only_living_movers_on_the_level_above)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");

    fill_camera_grid(static_cast<unsigned char>(PIX_GRASS1));
    stack_stories(2, static_cast<unsigned char>(PIX_GRASS1));
    walker* w = add_to_story(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    walker* mover = add_to_story(1, Order::Living, FAMILY_SOLDIER, 200, 120);
    ASSERT_NE(nullptr, mover);
    walker* gem = add_to_story(1, Order::Treasure, FAMILY_LIFE_GEM, 120, 80);
    ASSERT_NE(nullptr, gem);
    ASSERT_EQ(Order::Treasure, gem->query_order());
    const std::uint32_t mover_id = mover->entity_id();
    const std::uint32_t gem_id = gem->entity_id();
    ASSERT_NE(0u, gem_id);

    effects_reset_for_testing();
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(1u, effects_store_depth(mover_id))
        << "control: the living overhead is tracked for dust";
    ASSERT_EQ(0u, effects_store_depth(gem_id))
        << "a life gem overhead must never enter the dust store";
    ASSERT_EQ(1u, effects_store_size());

    effects_reset_for_testing();
    restore_world(vs);
}

// ---------------------------------------------------------------------------
// Mission stacks (docs/multi-level-design.md section 11). The levels of a
// stack are the planes a pane draws. Each scripted scene below builds a
// mission whose root, the session world, is the bottom story (the same tile
// everywhere; every offset 0 unless the scene gives one), runs its frames
// and asserts on their pixels, effect traces and glide. Each names the
// single-scene tests above it runs beside.

namespace
{

// The offset of every link of a scripted stack: story f's tile (x, y) lies
// over tile (x + dx, y + dy) of story f - 1.
struct StoryBuild
{
    int dx = 0;
    int dy = 0;
};

// The stories of one scripted scene: level f of a mission whose root, the
// session world, is the bottom story. A script places things in the bottom
// story's tiles and pixels; on a stack with offsets each story takes them in
// its own.
class Stories
{
public:
    Stories(StoryBuild build, int count, unsigned char tile)
        : build_(build)
        , saved_id_(scr()->world().id)
    {
        GameWorld& world = scr()->world();
        world.id = kStoryLevelId;
        fill_camera_grid(tile);
        world.mysmoother.set_target(world.grid);
        levels_.push_back(&world);
        for (int f = 1; f < count; ++f)
        {
            auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(f));
            level->clear();
            level->create_new_grid();
            level->id = static_cast<short>(kStoryLevelId + f);
            GameWorld* const added =
                og::mission::make_root(world).add_level(std::move(level));
            EXPECT_NE(nullptr, added);
            const std::size_t cells =
                static_cast<std::size_t>(added->grid.w) * added->grid.h;
            std::fill(added->grid.data.get(), added->grid.data.get() + cells, tile);
            added->mysmoother.set_target(added->grid);
            levels_.push_back(added);
        }
        for (std::size_t f = 1; f < levels_.size(); ++f)
        {
            levels_[f]->below_link =
                GameWorld::StackLink{static_cast<short>(levels_[f - 1]->id),
                                     static_cast<short>(build.dx),
                                     static_cast<short>(build.dy)};
            levels_[f - 1]->above_link =
                GameWorld::StackLink{static_cast<short>(levels_[f]->id),
                                     static_cast<short>(-build.dx),
                                     static_cast<short>(-build.dy)};
        }
    }

    ~Stories()
    {
        scr()->world().above_link = GameWorld::StackLink{};
        scr()->world().id = saved_id_;
        scr()->world().decor.free();
    }

    Stories(const Stories&) = delete;
    Stories& operator=(const Stories&) = delete;

    [[nodiscard]] GameWorld& level(int f) { return *levels_[static_cast<std::size_t>(f)]; }

    PixieData& grid(int f) { return level(f).grid; }

    void fill(int f, unsigned char tile)
    {
        PixieData& g = grid(f);
        std::fill(g.data.get(),
                  g.data.get() + static_cast<std::size_t>(g.w) * g.h, tile);
    }

    void set_tile(int f, int cx, int cy, unsigned char tile)
    {
        PixieData& g = grid(f);
        const int x = cx - f * build_.dx;
        const int y = cy - f * build_.dy;
        g.data[static_cast<std::size_t>(x + static_cast<int>(g.w) * y)] = tile;
    }

    PixieData& decor(int f) { return level(f).decor; }

    // Gives story f a decor plane the size of its grid, all DECOR_NONE.
    void give_decor(int f)
    {
        const PixieData& g = grid(f);
        auto* cells = new unsigned char[static_cast<std::size_t>(g.w) * g.h]();
        decor(f) = PixieData(1, g.w, g.h, cells);
    }

    void set_decor(int f, int cx, int cy, unsigned char id)
    {
        PixieData& d = decor(f);
        const int x = cx - f * build_.dx;
        const int y = cy - f * build_.dy;
        d.data[static_cast<std::size_t>(x + static_cast<int>(d.w) * y)] = id;
    }

    walker* add(int f, Order order, int family, int x, int y)
    {
        GameWorld& story = level(f);
        og::mission::LevelScopeInMission in_level(story);
        walker* const w = story.add_ob(order, family);
        if (w == nullptr)
            return nullptr;
        w->setxy(static_cast<short>(own_x(f, x)), static_cast<short>(own_y(f, y)));
        return w;
    }

    // A step within the walker's story.
    void place(walker* w, int x, int y)
    {
        const int f = story_of(w);
        og::mission::LevelScopeInMission in_level(level(f));
        w->setxy(static_cast<short>(own_x(f, x)), static_cast<short>(own_y(f, y)));
    }

    // A change of story, landing on (x, y), that the mission tells nothing
    // of (as a hero's respawn at home).
    void move(walker* w, int to, int x, int y)
    {
        EXPECT_TRUE(og::mission::move_now(*w, level(to),
                                          static_cast<std::int16_t>(own_x(to, x)),
                                          static_cast<std::int16_t>(own_y(to, y))));
    }

    // Straight up or down, to the spot over or under the walker.
    void move(walker* w, int to)
    {
        const int f = story_of(w);
        move(w, to, w->xpos() + f * build_.dx * GRID_SIZE,
             w->ypos() + f * build_.dy * GRID_SIZE);
    }

    // A move of `kind` to story `to`, landing on (x, y), and the mission's
    // word of it: a stair step, a fall, a pad, a script's move.
    void take(walker* w, og::mission::TransferKind kind, int to, int x, int y)
    {
        const int from = story_of(w);
        move(w, to, x, y);
        tell_move(w, kind, og::mission::index_of(level(from)), og::mission::index_of(level(to)));
    }

    // A move of `kind` straight up or down.
    void take(walker* w, og::mission::TransferKind kind, int to)
    {
        const int f = story_of(w);
        take(w, kind, to, w->xpos() + f * build_.dx * GRID_SIZE,
             w->ypos() + f * build_.dy * GRID_SIZE);
    }

    // A fall down to story `to`, landing on (x, y), told a level a move as
    // the mission tells it: a walker falls one level at a time.
    void fall(walker* w, int to, int x, int y)
    {
        const int from = story_of(w);
        move(w, to, x, y);
        for (int f = from; f > to; --f)
            tell_move(w, TransferKind::Fall, og::mission::index_of(level(f)),
                      og::mission::index_of(level(f - 1)));
    }

    // A fall straight down.
    void fall(walker* w, int to)
    {
        const int f = story_of(w);
        fall(w, to, w->xpos() + f * build_.dx * GRID_SIZE, w->ypos() + f * build_.dy * GRID_SIZE);
    }

private:
    int own_x(int f, int x) const { return x - f * build_.dx * GRID_SIZE; }
    int own_y(int f, int y) const { return y - f * build_.dy * GRID_SIZE; }

    int story_of(const walker* w)
    {
        GameWorld& holder = og::mission::level_holding(scr()->world(), w);
        for (std::size_t f = 0; f < levels_.size(); ++f)
            if (levels_[f] == &holder)
                return static_cast<int>(f);
        ADD_FAILURE() << "the walker is in no story";
        return 0;
    }

    StoryBuild build_;
    int saved_id_;
    std::vector<GameWorld*> levels_;
};

struct StoryFrame
{
    std::vector<RGB> pixels;
    std::vector<std::string> traces;
    Sint32 camera_floor = 0;
    Sint32 glide_left = 0;
    Sint32 glide_cause = 0;
    float camera_z = 0.0f;
};

StoryFrame story_frame(viewscreen* vs)
{
    trace_clear();
    StoryFrame frame;
    EXPECT_TRUE(do_redraw(vs));
    frame.pixels = grab_viewport(vs);
    {
        std::lock_guard<std::mutex> lock(g_trace_mutex);
        for (const TraceEntry& entry : g_trace_buffer)
        {
            if (entry.category == "effects" || entry.category == "render")
                frame.traces.push_back(entry.category + ": " + entry.message);
        }
    }
    frame.camera_floor = vs->current_floor_;
    frame.glide_left = vs->floor_glide_frames_left();
    frame.glide_cause = vs->floor_glide_cause();
    frame.camera_z = vs->floor_glide_camera_z();
    return frame;
}

using StoryScript =
    std::function<void(Stories&, viewscreen*, std::vector<StoryFrame>&)>;

std::vector<StoryFrame> run_stories(StoryBuild build, int count, unsigned char tile,
                                    const StoryScript& script)
{
    viewscreen* const vs = view0();
    prepare_world();
    RenderSceneGuard scene(vs);
    effects_reset_for_testing();
    // Both runs start from the same pane: no glide carried over, no camera
    // held, the bottom plane.
    vs->current_floor_ = 0;
    vs->shown_level_ = 0;
    vs->camera_hold_ = false;
    vs->glide_camera_z_ = 0.0f;
    vs->glide_from_z_ = 0.0f;
    vs->glide_to_floor_ = 0;
    vs->glide_frames_left_ = 0;
    vs->glide_total_ = 0;
    vs->glide_cause_ = viewscreen::FloorGlideCause::None;
    vs->glide_prev_control_id_ = 0;
    vs->glide_last_seen_frame_ = 0;
    vs->glide_world_key_ = nullptr;
    vs->glide_world_tick_ = 0;
    std::vector<StoryFrame> frames;
    {
        Stories stories(build, count, tile);
        script(stories, vs, frames);
        vs->control = nullptr;
    }
    effects_reset_for_testing();
    return frames;
}

// The frames of `b` are, one by one, the frames of `a`: the same pixels, the
// same effect traces and the same glide. Returns b's frames.
std::vector<StoryFrame> expect_same_frames(StoryBuild a, StoryBuild b, int count,
                                           unsigned char tile, const StoryScript& script)
{
    const std::vector<StoryFrame> first = run_stories(a, count, tile, script);
    std::vector<StoryFrame> second = run_stories(b, count, tile, script);
    EXPECT_FALSE(first.empty());
    EXPECT_EQ(first.size(), second.size());
    for (std::size_t i = 0; i < std::min(first.size(), second.size()); ++i)
    {
        SCOPED_TRACE(testing::Message() << "frame " << i);
        EXPECT_EQ(first[i].traces, second[i].traces);
        EXPECT_EQ(first[i].camera_floor, second[i].camera_floor);
        EXPECT_EQ(first[i].glide_left, second[i].glide_left);
        EXPECT_EQ(first[i].glide_cause, second[i].glide_cause);
        EXPECT_EQ(first[i].camera_z, second[i].camera_z);
        std::size_t differing = 0;
        for (std::size_t p = 0; p < first[i].pixels.size() && p < second[i].pixels.size(); ++p)
        {
            if (!same(first[i].pixels[p], second[i].pixels[p]))
                ++differing;
        }
        EXPECT_EQ(first[i].pixels.size(), second[i].pixels.size());
        EXPECT_EQ(0u, differing) << "pixels where the frames differ";
    }
    return second;
}

// The frames of a stack of `count` levels at offset 0 running `script`.
std::vector<StoryFrame> stack_frames(int count, unsigned char tile,
                                     const StoryScript& script)
{
    std::vector<StoryFrame> frames = run_stories(StoryBuild{}, count, tile, script);
    EXPECT_FALSE(frames.empty());
    return frames;
}

// Adds a level of `w` x `h` tiles filled with `tile` to the session world's
// mission, linked to nothing: a stack of one.
GameWorld* add_member_level(int id, unsigned char tile, int w = 40, int h = 60)
{
    auto level = std::make_unique<GameWorld>(static_cast<std::uint32_t>(id));
    level->clear();
    auto* buf = new unsigned char[static_cast<std::size_t>(w) * static_cast<std::size_t>(h)];
    std::fill(buf, buf + static_cast<std::size_t>(w) * static_cast<std::size_t>(h), tile);
    level->grid = PixieData(1, static_cast<unsigned char>(w), static_cast<unsigned char>(h), buf);
    level->pixmaxx = static_cast<Sint32>(w * GRID_SIZE);
    level->pixmaxy = static_cast<Sint32>(h * GRID_SIZE);
    level->mysmoother.set_target(level->grid);
    level->id = static_cast<short>(id);
    return og::mission::make_root(scr()->world()).add_level(std::move(level));
}

walker* add_walker_to(GameWorld& level, int family, int x, int y)
{
    og::mission::LevelScopeInMission in_level(level);
    walker* const w = level.add_ob(Order::Living, static_cast<unsigned char>(family));
    if (w != nullptr)
        w->setxy(static_cast<short>(x), static_cast<short>(y));
    return w;
}

// Splits the display into `views` panes for one test.
class ScopedPanes
{
public:
    explicit ScopedPanes(short views)
        : saved_(scr()->numviews)
    {
        scr()->ready_for_battle(views);
    }
    ~ScopedPanes()
    {
        for (short v = 0; v < scr()->numviews; ++v)
            scr()->viewob[v]->control = nullptr;
        scr()->ready_for_battle(saved_);
        scr()->relayout_views();
    }
    ScopedPanes(const ScopedPanes&) = delete;
    ScopedPanes& operator=(const ScopedPanes&) = delete;

private:
    short saved_;
};

bool any_trace(const std::vector<StoryFrame>& frames, const std::string& line)
{
    for (const StoryFrame& frame : frames)
        for (const std::string& trace : frame.traces)
            if (trace.find(line) != std::string::npos)
                return true;
    return false;
}

constexpr unsigned char tile(int pix)
{
    return static_cast<unsigned char>(pix);
}

} // namespace

// Beside lower_level_fades_and_tints_without_look_up,
// depth_fx_tint_cools_the_pixels_of_the_level_below,
// depth_fx_fog_animates_while_the_other_modes_hold_still and
// depth_fx_mist_scene_has_no_blended_in_between_colors: the levels below the
// camera's show through its air, faded, in every depth treatment. The probe
// is tile (7, 9): first the camera's level draws cobble there itself, at full
// strength, in the cobble's own colours; then the tile opens to air over the
// cobble of the level below. Drawn at full strength, wherever the parallax
// puts it, that cobble would show those same colours; faded, and treated,
// it shows colours of its own.
TEST_F(RenderEffects, stack_lower_levels_fade_through_air_in_every_depth_mode)
{
    EffectsCfgGuard guard;
    all_effects_off();
    // The pixels of `box` whose colour is one of `colours`.
    const auto kept = [](const std::vector<RGB>& box, const std::vector<RGB>& colours) {
        int n = 0;
        for (const RGB& c : box)
            if (std::any_of(colours.begin(), colours.end(),
                            [&c](const RGB& p) { return same(c, p); }))
                ++n;
        return n;
    };
    for (const char* mode : {"off", "tint", "haze", "mist", "fog"})
    {
        SCOPED_TRACE(mode);
        cfg.apply_setting("effects", "depth_fx", mode);
        std::vector<RGB> unfaded;
        std::vector<RGB> through_air;
        const std::vector<StoryFrame> stack = stack_frames(
            3, tile(PIX_GRASS1),
            [&unfaded, &through_air](Stories& s, viewscreen* vs,
                                     std::vector<StoryFrame>& frames) {
                s.fill(1, tile(PIX_COBBLE_1));
                s.set_tile(2, 5, 5, tile(PIX_AIR));
                s.set_tile(2, 12, 4, tile(PIX_AIR));
                s.set_tile(1, 12, 4, tile(PIX_AIR));
                walker* const w = s.add(2, Order::Living, FAMILY_SOLDIER, 160, 120);
                ASSERT_NE(nullptr, w);
                ASSERT_NE(nullptr, s.add(1, Order::Living, FAMILY_SOLDIER, 76, 76));
                ASSERT_NE(nullptr, s.add(0, Order::Living, FAMILY_SOLDIER, 190, 60));
                vs->control = w;
                s.set_tile(2, 7, 9, tile(PIX_COBBLE_1));
                frames.push_back(story_frame(vs));
                const int px0 = world_to_screen_x(vs, 7 * GRID_SIZE);
                const int py0 = world_to_screen_y(vs, 9 * GRID_SIZE);
                unfaded = grab_rect(px0, py0, GRID_SIZE, GRID_SIZE);
                s.set_tile(2, 7, 9, tile(PIX_AIR));
                effects_advance_frame();
                frames.push_back(story_frame(vs));
                through_air = grab_rect(px0, py0, GRID_SIZE, GRID_SIZE);
                effects_advance_frame();
                frames.push_back(story_frame(vs));
                effects_advance_frame();
                frames.push_back(story_frame(vs));
            });
        if (std::string_view(mode) != "off")
        {
            EXPECT_TRUE(any_trace(stack, "depth_fx mode=")) << "the treatment ran";
        }
        ASSERT_FALSE(stack.empty());
        EXPECT_EQ(2, stack.back().camera_floor) << "the camera's level is the top of three";
        ASSERT_EQ(static_cast<std::size_t>(GRID_SIZE * GRID_SIZE), unfaded.size());
        ASSERT_EQ(unfaded.size(), through_air.size());
        const int unchanged = kept(through_air, unfaded);
        EXPECT_LT(unchanged * 4, GRID_SIZE * GRID_SIZE)
            << "the cobble of the level below must come through the air faded, "
            << "not as the camera's level draws it: " << unchanged << " of "
            << GRID_SIZE * GRID_SIZE << " pixels keep the unfaded cobble's colours";
    }
}

// Beside look_up_hold_swaps_shadow_frame_for_ghost_frame and
// depth_fx_leaves_ghost_levels_above_untinted: released, the level above
// casts its shadow; held, it is drawn as a ghost; released again, the
// shadow frame comes back.
TEST_F(RenderEffects, stack_look_up_hold_ghosts_the_level_above)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "depth_fx", "tint");
    const std::vector<StoryFrame> stack = stack_frames(
        3, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.fill(1, tile(PIX_COBBLE_1));
            s.set_tile(2, 5, 5, tile(PIX_AIR));
            walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            ASSERT_NE(nullptr, s.add(0, Order::Living, FAMILY_SOLDIER, 140, 100));
            ASSERT_NE(nullptr, s.add(2, Order::Living, FAMILY_SOLDIER, 190, 130));
            vs->control = w;
            frames.push_back(story_frame(vs));
            KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
            SessionKeyStateGuard keystates;
            keystates.set(SDLK_V, true);
            frames.push_back(story_frame(vs));
            frames.push_back(story_frame(vs));
            keystates.set(SDLK_V, false);
            frames.push_back(story_frame(vs));
        });
    ASSERT_EQ(4u, stack.size());
    EXPECT_TRUE(any_trace({stack[0]}, "overhang_shadow floor=2"));
    EXPECT_FALSE(any_trace({stack[1]}, "overhang_shadow")) << "the held frame ghosts the level";
    EXPECT_FALSE(rects_equal(stack[0].pixels, stack[1].pixels));
    EXPECT_TRUE(rects_equal(stack[0].pixels, stack[3].pixels));
}

// Beside overhang_shadow_darkens_the_camera_level_under_solid_tiles_above,
// overhang_coverage_mask_is_pixel_identical_to_legacy_queries and
// blob_shadow_marks_a_walker_above_on_the_camera_level: the solid tiles of
// every level above shadow the camera's, and their walkers cast blobs,
// wherever the camera stands.
TEST_F(RenderEffects, stack_levels_above_cast_overhang_and_blob_shadows)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> stack = stack_frames(
        3, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.fill(1, tile(PIX_AIR));
            s.fill(2, tile(PIX_AIR));
            for (int j = 6; j <= 7; ++j)
                for (int i = 13; i <= 14; ++i)
                    s.set_tile(1, i, j, tile(PIX_GRASS1));
            s.set_tile(2, 6, 4, tile(PIX_COBBLE_1));
            s.set_tile(2, 7, 4, tile(PIX_COBBLE_1));
            walker* const w = s.add(0, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            ASSERT_NE(nullptr, s.add(1, Order::Living, FAMILY_SOLDIER, 200, 120));
            ASSERT_NE(nullptr, s.add(2, Order::Living, FAMILY_SOLDIER, 120, 90));
            ASSERT_NE(nullptr, s.add(2, Order::Weapon, FAMILY_KNIFE, 230, 150));
            vs->control = w;
            for (const auto& [x, y] : {std::pair{160, 120}, std::pair{171, 133},
                                       std::pair{97, 61}, std::pair{260, 200}})
            {
                s.place(w, x, y);
                frames.push_back(story_frame(vs));
            }
        });
    EXPECT_TRUE(any_trace(stack, "overhang_shadow floor=1"));
    EXPECT_TRUE(any_trace(stack, "overhang_shadow floor=2"));
    EXPECT_TRUE(any_trace(stack, "blob_shadow floor=1 n=1"));
    EXPECT_TRUE(any_trace(stack, "blob_shadow floor=2 n=2"));
}

// Beside reflection_draws_on_the_camera_level_s_glass,
// water_reflection_draws_on_camera_floor_water,
// ripples_absent_on_the_levels_under_the_camera,
// trails_absent_without_motion_and_off_the_camera_level and
// fire_glow_deterministic_flicker_and_camera_level_gate: the camera level's
// own effects, and none from the level below it.
TEST_F(RenderEffects, stack_camera_level_effects_stay_on_the_camera_level)
{
    EffectsCfgGuard guard;
    all_effects_off();
    for (const char* key : {"shadows", "reflections", "ripples", "trails", "fire_glow"})
        cfg.apply_setting("effects", key, "on");
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_WATER1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.fill(1, tile(PIX_GRASS1));
            for (int j = 6; j <= 9; ++j)
                for (int i = 8; i <= 12; ++i)
                    s.set_tile(1, i, j, tile(PIX_GLASS));
            for (int j = 3; j <= 5; ++j)
                for (int i = 13; i <= 16; ++i)
                    s.set_tile(1, i, j, tile(PIX_WATER1));
            walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            walker* const wader = s.add(1, Order::Living, FAMILY_SOLDIER, 220, 60);
            ASSERT_NE(nullptr, wader);
            walker* const swimmer = s.add(0, Order::Living, FAMILY_SOLDIER, 200, 100);
            ASSERT_NE(nullptr, swimmer);
            walker* const ball = s.add(1, Order::Weapon, FAMILY_FIREBALL, 120, 140);
            ASSERT_NE(nullptr, ball);
            walker* const ball_below = s.add(0, Order::Weapon, FAMILY_FIREBALL, 100, 80);
            ASSERT_NE(nullptr, ball_below);
            vs->control = w;
            for (int step = 0; step < 4; ++step)
            {
                s.place(wader, 220 + 3 * step, 60);
                s.place(swimmer, 200 + 3 * step, 100);
                s.place(ball, 120 + 6 * step, 140);
                s.place(ball_below, 100 + 6 * step, 80);
                frames.push_back(story_frame(vs));
                effects_advance_frame();
            }
        });
    EXPECT_TRUE(any_trace(stack, "reflections floor=1"));
    EXPECT_TRUE(any_trace(stack, "ripples floor=1"));
    EXPECT_TRUE(any_trace(stack, "trails floor=1"));
    EXPECT_TRUE(any_trace(stack, "fire_glow floor=1"));
    // The swimmer in the water below and the fireball flying there would
    // draw all four on their own level; seen from the level above, none.
    EXPECT_FALSE(any_trace(stack, "reflections floor=0"));
    EXPECT_FALSE(any_trace(stack, "ripples floor=0"));
    EXPECT_FALSE(any_trace(stack, "trails floor=0"));
    EXPECT_FALSE(any_trace(stack, "fire_glow floor=0"));
}

// Beside clouds_draw_on_top_floor_and_gate_off_byte_identically,
// clouds_absent_below_the_top_level, rain_absent_below_top_floor_and_on_single_floor
// and snow_absent_below_top_floor: the mission's weather falls on the top
// level of the stack only.
TEST_F(RenderEffects, stack_weather_falls_on_the_top_level_only)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    for (const WeatherKind kind : {WeatherKind::Clouds, WeatherKind::Rain, WeatherKind::Snow})
        for (const int camera : {1, 0})
        {
            SCOPED_TRACE(testing::Message() << "kind " << static_cast<int>(kind)
                                            << " camera on " << camera);
            const std::vector<StoryFrame> stack = stack_frames(
                2, tile(PIX_GRASS1),
                [kind, camera](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                    scr()->world().set_weather(kind);
                    walker* const w =
                        s.add(camera, Order::Living, FAMILY_SOLDIER, 160, 120);
                    ASSERT_NE(nullptr, w);
                    vs->control = w;
                    for (int step = 0; step < 3; ++step)
                    {
                        frames.push_back(story_frame(vs));
                        effects_advance_frame();
                    }
                });
            ASSERT_EQ(3u, stack.size());
            if (kind == WeatherKind::Clouds)
            {
                EXPECT_EQ(camera == 1, any_trace(stack, "clouds floor=1"));
            }
            if (camera == 0)
            {
                EXPECT_TRUE(rects_equal(stack[0].pixels, stack[2].pixels))
                    << "no weather moves below the top level";
            }
        }
}

// Beside dust_specks_fall_under_movers_on_the_level_above,
// dust_absent_when_still_on_the_top_level_or_a_lone_level and
// dust_tracks_only_living_movers_on_the_level_above: the living who move on
// the level above shake dust down onto the camera's.
TEST_F(RenderEffects, stack_movers_on_the_level_above_shake_dust_down)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    for (const int camera : {0, 1})
    {
        SCOPED_TRACE(testing::Message() << "camera on " << camera);
        const std::vector<StoryFrame> stack = stack_frames(
            2, tile(PIX_GRASS1),
            [camera](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                walker* const w = s.add(camera, Order::Living, FAMILY_SOLDIER, 160, 120);
                ASSERT_NE(nullptr, w);
                walker* const mover = s.add(1, Order::Living, FAMILY_SOLDIER, 200, 120);
                ASSERT_NE(nullptr, mover);
                ASSERT_NE(nullptr, s.add(1, Order::Treasure, FAMILY_LIFE_GEM, 120, 80));
                vs->control = w;
                for (int step = 0; step < 5; ++step)
                {
                    s.place(mover, 200 + 4 * step, 120 - 2 * step);
                    frames.push_back(story_frame(vs));
                    effects_advance_frame();
                }
            });
        EXPECT_EQ(camera == 0, any_trace(stack, "dust floor=0"));
    }
}

// Beside fall_cue_plays_smear_then_puff_after_an_air_fall,
// fall_cue_draws_only_in_the_view_of_its_landing_level,
// glide_multistory_fall_sweeps_through_and_overshoots and
// glide_endpoint_frame_matches_snapped_steady_state: a fall through
// the air of two levels glides the camera down, and a walker falling beside
// it plays its cue on the level it lands on.
TEST_F(RenderEffects, stack_a_fall_through_air_glides_and_plays_its_cue)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    cfg.apply_setting("effects", "floor_glide", "on");
    const std::vector<StoryFrame> stack = stack_frames(
        3, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            walker* const w = s.add(2, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            walker* const faller = s.add(1, Order::Living, FAMILY_SOLDIER, 200, 110);
            ASSERT_NE(nullptr, faller);
            vs->control = w;
            frames.push_back(story_frame(vs));
            effects_advance_frame();
            frames.push_back(story_frame(vs));
            effects_advance_frame();
            s.fall(w, 0, 160 + GRID_SIZE, 120);
            s.fall(faller, 0, 200 + 2 * GRID_SIZE, 110);
            for (int step = 0; step < 16; ++step)
            {
                frames.push_back(story_frame(vs));
                effects_advance_frame();
            }
        });
    EXPECT_TRUE(any_trace(stack, "floor_glide start cause=2 from=2 to=0"));
    EXPECT_TRUE(any_trace(stack, "fall_cue floor=0"));
    ASSERT_EQ(18u, stack.size());
    EXPECT_EQ(2, stack[2].glide_cause) << "a fall glides";
    // One continuous sweep: 12 frames for two levels, through the middle
    // level's height, overshooting the landing before it settles.
    EXPECT_EQ(11, stack[2].glide_left) << "N = 12 for two levels";
    EXPECT_GT(stack[2].camera_z, 1.8f) << "the sweep starts just below the top level";
    bool crossed_middle = false;
    float lowest = 99.0f;
    std::size_t last = 2;
    for (std::size_t k = 2; k < stack.size() && stack[k].glide_left > 0; ++k)
    {
        if (k > 2 && stack[k - 1].camera_z >= 1.0f && stack[k].camera_z <= 1.0f)
            crossed_middle = true;
        lowest = std::min(lowest, stack[k].camera_z);
        last = k;
    }
    EXPECT_EQ(12u, last) << "the glide's last moving frame is its 11th after the trigger";
    EXPECT_TRUE(crossed_middle) << "one sweep passes the middle level's height";
    EXPECT_LE(lowest, -0.2f) << "the fall overshoots a quarter level past the landing";
    EXPECT_EQ(0, stack[13].glide_left);
    EXPECT_EQ(0.0f, stack[13].camera_z) << "settled on the bottom level";
}

// Beside glide_cause_and_duration_matrix and
// fall_cue_absent_for_stair_descents_teleports_and_dust_off: a stair step
// the mission tells of glides as Stairs, a fall it tells of (a level a move)
// as a Fall of its height and plays a cue; a pad, a script's move and two
// stair steps seen in one frame cut, with no cue. A move it tells nothing of
// waits the frame the mission's clock stands still, then cuts.
TEST_F(RenderEffects, stack_glide_cause_and_duration_matrix)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    cfg.apply_setting("effects", "dust", "on");
    struct Case
    {
        const char* name;
        int stories;
        int from;
        int to;
        std::optional<TransferKind> told; // each level of the way a move
        Sint32 want_left;
        Sint32 want_cause;
    };
    const Case cases[] = {
        {"stair_up", 2, 0, 1, TransferKind::Stair, 15, 1},
        {"stair_down", 2, 1, 0, TransferKind::Stair, 15, 1},
        {"fall_1_story", 2, 1, 0, TransferKind::Fall, 8, 2},
        {"fall_2_stories", 3, 2, 0, TransferKind::Fall, 11, 2},
        {"fall_3_stories_clamps_n", 4, 3, 0, TransferKind::Fall, 13, 2},
        {"fall_4_stories_still_clamped", 5, 4, 0, TransferKind::Fall, 13, 2},
        {"pad_down", 2, 1, 0, TransferKind::Pad, 0, 0},
        {"script_up", 2, 0, 1, TransferKind::Script, 0, 0},
        {"two_stair_steps_up", 3, 0, 2, TransferKind::Stair, 0, 0},
        {"untold_rise", 2, 0, 1, std::nullopt, 0, 0},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        const std::vector<StoryFrame> stack = stack_frames(
            c.stories, tile(PIX_GRASS1),
            [&c](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                walker* const w = s.add(c.from, Order::Living, FAMILY_SOLDIER, 160, 120);
                ASSERT_NE(nullptr, w);
                vs->control = w;
                GameWorld& root = s.level(0);
                const std::uint32_t saved_tick = root.tick_count_;
                frames.push_back(story_frame(vs));
                effects_advance_frame();
                frames.push_back(story_frame(vs));
                effects_advance_frame();
                s.move(w, c.to);
                const int step = c.to > c.from ? 1 : -1;
                for (int at = c.from; c.told.has_value() && at != c.to; at += step)
                    tell_move(w, *c.told, og::mission::index_of(s.level(at)),
                              og::mission::index_of(s.level(at + step)));
                for (int f = 0; f < 17; ++f)
                {
                    frames.push_back(story_frame(vs));
                    effects_advance_frame();
                    ++root.tick_count_; // the mission's next tick
                }
                root.tick_count_ = saved_tick;
            });
        ASSERT_EQ(19u, stack.size());
        EXPECT_EQ(c.want_left, stack[2].glide_left);
        EXPECT_EQ(c.want_cause, stack[2].glide_cause);
        if (c.told.has_value())
        {
            EXPECT_EQ(c.to, stack[2].camera_floor);
            EXPECT_FALSE(any_trace(stack, "floor_glide wait")) << "told: no wait";
        }
        else
        {
            EXPECT_EQ(c.from, stack[2].camera_floor) << "the camera holds its level";
            EXPECT_TRUE(any_trace({stack[2]}, "floor_glide wait from=0 to=1"));
            EXPECT_EQ(c.to, stack[3].camera_floor) << "the clock moved on: a cut";
            EXPECT_EQ(0, stack[3].glide_left);
            EXPECT_TRUE(any_trace({stack[3]}, "floor_glide snap kind=2"));
        }
        EXPECT_EQ(c.want_cause == 2, any_trace(stack, "fall_cue start"))
            << "a cue plays for a fall and for nothing else";
    }
}

// Beside deep_levels_stop_shrinking_at_half_scale_when_steady and
// deep_levels_stop_shrinking_at_half_scale_mid_glide: six levels under the
// camera's, seen down a shaft of air, steady and mid-fall. The bottom level
// would shrink below half scale; it stops there, while a nearer level keeps
// its own scale.
TEST_F(RenderEffects, stack_deep_levels_stop_shrinking_at_half_scale)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    viewscreen::FloorPassParams steady_bottom{};
    viewscreen::FloorPassParams steady_near{};
    viewscreen::FloorPassParams falling_bottom{};
    viewscreen::FloorPassParams falling_near{};
    const std::vector<StoryFrame> stack = stack_frames(
        7, tile(PIX_GRASS1),
        [&](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            for (int f = 1; f < 7; ++f)
                for (int j = 4; j <= 9; ++j)
                    for (int i = 6; i <= 13; ++i)
                        s.set_tile(f, i, j, tile(PIX_AIR));
            for (int f = 0; f < 7; ++f)
                ASSERT_NE(nullptr, s.add(f, Order::Living, FAMILY_SOLDIER, 130, 90));
            walker* const w = s.add(6, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            vs->control = w;
            frames.push_back(story_frame(vs));
            effects_advance_frame();
            frames.push_back(story_frame(vs));
            steady_bottom = vs->compute_floor_pass(0, 7, false);
            steady_near = vs->compute_floor_pass(2, 7, false);
            effects_advance_frame();
            s.fall(w, 3);
            for (int step = 0; step < 6; ++step)
            {
                frames.push_back(story_frame(vs));
                if (step == 0)
                {
                    falling_bottom = vs->compute_floor_pass(0, 7, false);
                    falling_near = vs->compute_floor_pass(4, 7, false);
                }
                effects_advance_frame();
            }
        });
    ASSERT_EQ(8u, stack.size());
    EXPECT_EQ(6, stack[0].camera_floor);
    EXPECT_EQ(3, stack.back().camera_floor);
    // Steady on level 6: level 0 is six below (0.4 unclamped), level 2 four.
    EXPECT_FLOAT_EQ(0.4f, 1.0f + 2.0f * steady_bottom.pf) << "setup: six levels below";
    EXPECT_FLOAT_EQ(0.5f, steady_bottom.fscale)
        << "a level six below the camera's stops at half scale";
    EXPECT_FLOAT_EQ(0.6f, steady_near.fscale) << "a level four below keeps its scale";
    // The first frame of the fall to level 3: the camera is still just
    // under level 6.
    EXPECT_GT(stack[2].glide_left, 0) << "setup: the fall glides";
    EXPECT_LT(1.0f + 2.0f * falling_bottom.pf, 0.5f)
        << "setup: level 0 is more than five below the falling camera";
    EXPECT_FLOAT_EQ(0.5f, falling_bottom.fscale)
        << "mid-fall, a level far below still stops at half scale";
    EXPECT_NEAR(1.0f + 2.0f * falling_near.pf, falling_near.fscale, 1e-5f)
        << "mid-fall, a nearer level keeps its continuous scale";
    EXPECT_LT(0.5f, falling_near.fscale);
}

// Beside StairOverlay.overlay_follows_the_camera_level
// (test_stair_overlay.cpp) and
// stair_chevrons_never_paint_past_the_viewport_edge: the stairs of the
// camera's level pulse, those of the levels below do not.
TEST_F(RenderEffects, stack_stair_chevrons_follow_the_camera_level)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.set_tile(0, 11, 8, tile(PIX_ZSTAIR_UP));
            s.set_tile(0, 3, 3, tile(PIX_ZSTAIR_UP));
            s.set_tile(1, 11, 8, tile(PIX_ZSTAIR_DOWN));
            s.set_tile(1, 14, 5, tile(PIX_ZSTAIR_DOWN));
            walker* const w = s.add(0, Order::Living, FAMILY_SOLDIER, 120, 110);
            ASSERT_NE(nullptr, w);
            vs->control = w;
            frames.push_back(story_frame(vs));
            effects_advance_frame();
            frames.push_back(story_frame(vs));
            s.move(w, 1);
            effects_advance_frame();
            frames.push_back(story_frame(vs));
            effects_advance_frame();
            frames.push_back(story_frame(vs));
        });
    EXPECT_TRUE(any_trace({stack[0]}, "stair_overlay floor=0"));
    EXPECT_TRUE(any_trace({stack[3]}, "stair_overlay floor=1"));
}

// Beside screen_shake_gates_editor_other_levels_and_off_screen: a
// detonation shakes the camera only on the camera's own level.
TEST_F(RenderEffects, stack_a_detonation_on_another_level_does_not_shake)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "screen_shake", "on");
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            ASSERT_NE(nullptr, s.add(0, Order::FX, FAMILY_EXPLOSION, 200, 100));
            vs->control = w;
            int dx = 0, dy = 0;
            for (int t = 0; t < 32 && dx == 0 && dy == 0; t++)
            {
                effects_screen_shake_offset(1, dx, dy);
                if (dx == 0 && dy == 0)
                    effects_advance_frame();
            }
            ASSERT_TRUE(dx != 0 || dy != 0) << "no jolting tick within 32 frames";
            frames.push_back(story_frame(vs));
            ASSERT_NE(nullptr, s.add(1, Order::FX, FAMILY_EXPLOSION, 200, 100));
            frames.push_back(story_frame(vs));
        });
    ASSERT_EQ(2u, stack.size());
    EXPECT_FALSE(any_trace({stack[0]}, "screen_shake"));
    EXPECT_TRUE(any_trace({stack[1]}, "screen_shake"));
}

namespace
{

// The frames of a stair step from story 0 up to story 1 (a Z-stair under the
// walker), the single-scene tests' setup_glide_world + settle_glide_baseline: two
// settled frames, the frame clock left one tick fresh for the step.
walker* settle_on_a_stair(Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames,
                          int story, unsigned char stair)
{
    walker* const w = s.add(story, Order::Living, FAMILY_SOLDIER, 160, 120);
    if (w == nullptr)
        return nullptr;
    s.set_tile(story, (160 + w->sizex() / 2) / GRID_SIZE, (120 + w->sizey() / 2) / GRID_SIZE,
               stair);
    vs->control = w;
    frames.push_back(story_frame(vs));
    effects_advance_frame();
    frames.push_back(story_frame(vs));
    effects_advance_frame();
    return w;
}

// ctx().rng replaced for one test.
class ScopedRandom
{
public:
    explicit ScopedRandom(IRandom* replacement)
        : saved_(ctx().rng)
    {
        ctx().rng = replacement;
    }
    ~ScopedRandom() { ctx().rng = saved_; }
    ScopedRandom(const ScopedRandom&) = delete;
    ScopedRandom& operator=(const ScopedRandom&) = delete;

private:
    IRandom* saved_;
};

std::size_t differing_pixels(const std::vector<RGB>& a, const std::vector<RGB>& b)
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i)
        if (!same(a[i], b[i]))
            ++n;
    return n;
}

} // namespace

// Beside glide_suppression_ladder_snaps: every rung snaps, the control
// row glides.
TEST_F(RenderEffects, stack_glide_suppression_ladder_snaps)
{
    EffectsCfgGuard guard;
    all_effects_off();
    enum class Rung
    {
        None,
        CfgOff,
        Authoring,
        ControlNull,
        ControlSwap,
        WorldKey,
        WorldTick,
        Stale,
        NoRecord,
    };
    const std::pair<const char*, Rung> rows[] = {
        {"control_row_glides", Rung::None},
        {"s1_cfg_off", Rung::CfgOff},
        {"s4_authoring_view", Rung::Authoring},
        {"s5_control_null", Rung::ControlNull},
        {"s6_control_id_swap", Rung::ControlSwap},
        {"s7_world_key_swap", Rung::WorldKey},
        {"s7_world_tick_reset", Rung::WorldTick},
        {"s8_staleness", Rung::Stale},
        {"s10_classification_absent", Rung::NoRecord},
    };
    for (const auto& [name, rung] : rows)
    {
        SCOPED_TRACE(name);
        const std::vector<StoryFrame> stack = stack_frames(
            2, tile(PIX_GRASS1),
            [rung](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                cfg.apply_setting("effects", "floor_glide", "on");
                if (rung == Rung::WorldTick)
                    scr()->world().tick_count_ = 100;
                walker* const w = settle_on_a_stair(s, vs, frames, 0, tile(PIX_ZSTAIR_UP));
                ASSERT_NE(nullptr, w);
                switch (rung)
                {
                case Rung::None:
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::CfgOff:
                    cfg.apply_setting("effects", "floor_glide", "off");
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::Authoring:
                    vs->editor_authoring_view_ = true;
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::ControlNull:
                    s.take(w, TransferKind::Stair, 1);
                    vs->control = nullptr;
                    break;
                case Rung::ControlSwap:
                {
                    walker* const other = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
                    ASSERT_NE(nullptr, other);
                    vs->control = other;
                    break;
                }
                case Rung::WorldKey:
                    vs->glide_world_key_ = nullptr;
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::WorldTick:
                    scr()->world().tick_count_ = 50;
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::Stale:
                    effects_advance_frame();
                    effects_advance_frame();
                    s.take(w, TransferKind::Stair, 1);
                    break;
                case Rung::NoRecord:
                    frames.push_back(story_frame(vs));
                    s.take(w, TransferKind::Stair, 1);
                    break;
                }
                frames.push_back(story_frame(vs));
                vs->editor_authoring_view_ = false;
            });
        ASSERT_FALSE(stack.empty());
        const StoryFrame& trigger = stack.back();
        if (rung == Rung::None)
        {
            EXPECT_EQ(15, trigger.glide_left);
            EXPECT_EQ(1, trigger.glide_cause);
            EXPECT_TRUE(any_trace({trigger}, "floor_glide start"));
        }
        else
        {
            EXPECT_EQ(0, trigger.glide_left);
            EXPECT_EQ(0, trigger.glide_cause);
            EXPECT_FALSE(any_trace({trigger}, "floor_glide start"));
        }
        EXPECT_EQ(rung == Rung::ControlNull ? 0 : 1, trigger.camera_floor);
    }
}

// Beside glide_retarget_switches_cause_and_stays_continuous: a fall
// back down in the middle of a stair glide switches to a fall's glide from
// the camera's height of the moment.
TEST_F(RenderEffects, stack_glide_retarget_switches_cause_and_stays_continuous)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            walker* const w = settle_on_a_stair(s, vs, frames, 0, tile(PIX_ZSTAIR_UP));
            ASSERT_NE(nullptr, w);
            s.take(w, TransferKind::Stair, 1);
            for (int f = 0; f < 5; ++f)
                frames.push_back(story_frame(vs));
            effects_advance_frame();
            s.take(w, TransferKind::Fall, 0);
            frames.push_back(story_frame(vs));
        });
    ASSERT_EQ(8u, stack.size());
    EXPECT_EQ(15, stack[2].glide_left);
    EXPECT_EQ(1, stack[2].glide_cause);
    for (std::size_t k = 3; k <= 6; ++k)
        EXPECT_LE(std::fabs(stack[k].camera_z - stack[k - 1].camera_z), 0.35f);
    EXPECT_EQ(11, stack[6].glide_left);
    const float before = stack[6].camera_z;
    EXPECT_GT(before, 0.0f);
    EXPECT_LT(before, 1.0f);
    EXPECT_EQ(2, stack[7].glide_cause) << "the cause switches to a fall";
    EXPECT_EQ(8, stack[7].glide_left);
    EXPECT_EQ(0, stack[7].camera_floor);
    EXPECT_LE(std::fabs(stack[7].camera_z - before), 0.35f);
    EXPECT_GT(stack[7].camera_z, 0.0f);
    EXPECT_LT(stack[7].camera_z, 1.0f);
}

// Beside glide_departing_pass_is_terrain_only: going down a stair,
// the level left behind is drawn without its walkers while the camera
// glides. The same descent runs with a monster on the level left and
// without one: mid-glide the two differ only where the monster's blob
// shadow falls at its feet, never in its body.
TEST_F(RenderEffects, stack_glide_departing_level_is_drawn_terrain_only)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    std::vector<StoryFrame> runs[2];
    int sprite_w = 0;
    int sprite_h = 0;
    int monster_sx = 0;
    int monster_sy = 0;
    for (const bool with_monster : {true, false})
    {
        SCOPED_TRACE(with_monster ? "a monster on the level left" : "no monster");
        const std::vector<StoryFrame> stack = stack_frames(
            2, tile(PIX_GRASS1),
            [&, with_monster](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                walker* monster = nullptr;
                if (with_monster)
                {
                    monster = s.add(1, Order::Living, FAMILY_SOLDIER, 200, 120);
                    ASSERT_NE(nullptr, monster);
                    sprite_w = monster->sizex();
                    sprite_h = monster->sizey();
                }
                walker* const w =
                    settle_on_a_stair(s, vs, frames, 1, tile(PIX_ZSTAIR_DOWN));
                ASSERT_NE(nullptr, w);
                frames.push_back(story_frame(vs));
                effects_advance_frame();
                s.take(w, TransferKind::Stair, 0);
                for (int f = 0; f < 5; ++f)
                    frames.push_back(story_frame(vs));
                if (monster != nullptr)
                {
                    monster_sx = world_to_screen_x(vs, 200);
                    monster_sy = world_to_screen_y(vs, 120);
                }
            });
        ASSERT_EQ(8u, stack.size());
        EXPECT_TRUE(any_trace(stack, "floor_glide start cause=1"));
        for (std::size_t k = 3; k < 8; ++k)
            EXPECT_GT(stack[k].glide_left, 0) << "frame " << k << " glides";
        runs[with_monster ? 0 : 1] = stack;
    }
    const std::vector<StoryFrame>& with = runs[0];
    const std::vector<StoryFrame>& without = runs[1];
    ASSERT_GT(sprite_w, 0);
    ASSERT_GT(sprite_h, 0);
    ASSERT_FALSE(rects_equal(with[2].pixels, without[2].pixels))
        << "setup: the monster shows on the level before the descent";
    // The blob shadow of a walker one level above: squashed under its feet,
    // nudged two pixels down and right (glide_departing_pass_is_terrain_only).
    const viewscreen* const vs = view0();
    const int feet = monster_sy + 2 + sprite_h;
    const int shadow_top = feet - (sprite_h + 2) / 3 - 2;
    const int left = monster_sx;
    const int right = monster_sx + 2 + sprite_w + 2;
    for (std::size_t k = 3; k < 8; ++k)
    {
        SCOPED_TRACE(testing::Message() << "glide frame " << k);
        ASSERT_EQ(with[k].pixels.size(), without[k].pixels.size());
        std::size_t changed = 0;
        for (std::size_t i = 0; i < with[k].pixels.size(); ++i)
        {
            if (same(with[k].pixels[i], without[k].pixels[i]))
                continue;
            ++changed;
            const int x = static_cast<int>(vs->xloc) +
                static_cast<int>(i % static_cast<std::size_t>(vs->xview));
            const int y = static_cast<int>(vs->yloc) +
                static_cast<int>(i / static_cast<std::size_t>(vs->xview));
            ASSERT_GE(y, shadow_top) << "a pixel of the monster's body at (" << x << ","
                                     << y << "): the level left must be terrain only";
            ASSERT_LE(y, feet + 1) << "a stray pixel under the feet at (" << x << "," << y << ")";
            ASSERT_GE(x, left) << "a stray pixel left of the shadow at (" << x << "," << y << ")";
            ASSERT_LE(x, right) << "a stray pixel right of the shadow at (" << x << "," << y << ")";
        }
        EXPECT_GT(changed, 0u) << "the monster's blob shadow still marks where it stands";
    }
}

// Beside glide_ghost_hold_keeps_the_alpha_of_the_level_above: under the look-up
// hold the level above keeps at least the ghost's alpha through the glide,
// and the glide ends on the steady held frame.
TEST_F(RenderEffects, stack_glide_under_the_look_up_hold_keeps_the_ghost)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            // On again for the second run: the first ends with it off.
            cfg.apply_setting("effects", "floor_glide", "on");
            KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
            SessionKeyStateGuard keystates;
            keystates.set(SDLK_V, true);
            walker* const w = settle_on_a_stair(s, vs, frames, 0, tile(PIX_ZSTAIR_UP));
            ASSERT_NE(nullptr, w);
            s.take(w, TransferKind::Stair, 1);
            frames.push_back(story_frame(vs));
            EXPECT_TRUE(vs->ghost_hold_override_);
            int guard_frames = 0;
            while (vs->floor_glide_frames_left() > 0 && guard_frames++ < 32)
            {
                const viewscreen::FloorPassParams fp = vs->compute_floor_pass(1, 2, true);
                if (!fp.skip)
                {
                    EXPECT_GE(static_cast<int>(fp.falpha),
                              static_cast<int>(viewscreen::kFloorGhostAlpha));
                }
                EXPECT_TRUE(fp.entities);
                frames.push_back(story_frame(vs));
            }
            cfg.apply_setting("effects", "floor_glide", "off");
            frames.push_back(story_frame(vs));
        });
    ASSERT_GE(stack.size(), 5u);
    EXPECT_EQ(15, stack[2].glide_left);
    EXPECT_EQ(0, stack[stack.size() - 2].glide_left);
    EXPECT_TRUE(rects_equal(stack[stack.size() - 2].pixels, stack.back().pixels))
        << "the glide ends on the steady held frame";
}

// Beside glide_adds_zero_render_rng_draws: an invisible walker left on
// the level the camera glides away from draws no random numbers, glide or
// not; on the camera's level it does.
TEST_F(RenderEffects, stack_glide_adds_no_render_rng_draws)
{
    EffectsCfgGuard guard;
    all_effects_off();
    struct CountingRandom : public IRandom
    {
        std::uint64_t calls = 0;
        std::uint32_t next(std::uint32_t) override
        {
            ++calls;
            return 0;
        }
    };
    CountingRandom counter;
    ScopedRandom rng_swap(&counter);
    for (const char* mode : {"off", "on"})
    {
        SCOPED_TRACE(mode);
        cfg.apply_setting("effects", "floor_glide", mode);
        const bool on = std::string_view(mode) == "on";
        stack_frames(
            2, tile(PIX_GRASS1),
            [&counter, on](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
                walker* const ghost = s.add(1, Order::Living, FAMILY_SOLDIER, 120, 120);
                ASSERT_NE(nullptr, ghost);
                ghost->set_invisibility_left(100);
                walker* const w =
                    settle_on_a_stair(s, vs, frames, 1, tile(PIX_ZSTAIR_DOWN));
                ASSERT_NE(nullptr, w);
                const std::uint64_t on_its_level = counter.calls;
                frames.push_back(story_frame(vs));
                EXPECT_GT(counter.calls, on_its_level)
                    << "on the camera's level the invisible walker draws numbers";
                effects_advance_frame();
                s.take(w, TransferKind::Stair, 0);
                for (int f = 0; f < 5; ++f)
                {
                    const std::uint64_t before = counter.calls;
                    frames.push_back(story_frame(vs));
                    EXPECT_EQ(0u, counter.calls - before) << "frame " << f;
                    if (on)
                    {
                        EXPECT_GT(vs->floor_glide_frames_left(), 0);
                    }
                    else
                    {
                        EXPECT_EQ(0, vs->floor_glide_frames_left());
                    }
                }
            });
    }
}

// Beside glide_off_is_byte_identical_and_on_diverges: with the glide
// off a stair step snaps, the same way twice; with it on the frames differ.
TEST_F(RenderEffects, stack_glide_off_snaps_and_on_glides)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            walker* w = nullptr;
            for (const char* mode : {"off", "off", "on"})
            {
                cfg.apply_setting("effects", "floor_glide", mode);
                effects_reset_for_testing();
                if (w == nullptr)
                {
                    w = settle_on_a_stair(s, vs, frames, 0, tile(PIX_ZSTAIR_UP));
                    ASSERT_NE(nullptr, w);
                }
                else
                {
                    s.move(w, 0, 160, 120);
                    frames.push_back(story_frame(vs));
                    effects_advance_frame();
                    frames.push_back(story_frame(vs));
                    effects_advance_frame();
                }
                s.take(w, TransferKind::Stair, 1);
                for (int f = 0; f < 8; ++f)
                    frames.push_back(story_frame(vs));
            }
        });
    ASSERT_EQ(30u, stack.size());
    bool diverged = false;
    for (std::size_t f = 2; f < 10; ++f)
    {
        EXPECT_EQ(0, stack[f].glide_left) << "off never glides, frame " << f;
        EXPECT_EQ(0, stack[10 + f].glide_left);
        EXPECT_TRUE(rects_equal(stack[f].pixels, stack[10 + f].pixels))
            << "off replays the same, frame " << f;
        diverged = diverged || !rects_equal(stack[f].pixels, stack[20 + f].pixels);
    }
    EXPECT_GT(stack[29].glide_left, 0) << "on is still gliding at frame 8 of 16";
    EXPECT_TRUE(diverged) << "on differs from off on some frame of the glide";
}

// Beside plane_layer_failure_fades_tiles_and_walkers_in_direct_fallback:
// when the layer for the level below cannot be made, the level is drawn
// straight onto the pane, faded, with its walkers.
TEST_F(RenderEffects, stack_a_failed_level_layer_draws_the_level_faded_directly)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.fill(1, tile(PIX_AIR));
            walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            vs->control = w;
            frames.push_back(story_frame(vs));
            const int fallbacks = scr()->floor_layer_fallback_count_for_testing();
            scr()->fail_next_floor_layer_allocation_for_testing();
            frames.push_back(story_frame(vs));
            EXPECT_EQ(fallbacks + 1, scr()->floor_layer_fallback_count_for_testing());
            EXPECT_FALSE(scr()->floor_layer_redirect_active_for_testing());
            ASSERT_NE(nullptr, s.add(0, Order::Living, FAMILY_SOLDIER, 80, 80));
            scr()->fail_next_floor_layer_allocation_for_testing();
            frames.push_back(story_frame(vs));
            EXPECT_FALSE(scr()->floor_layer_redirect_active_for_testing());
            frames.push_back(story_frame(vs));
        });
    ASSERT_EQ(4u, stack.size());
    EXPECT_TRUE(any_trace({stack[1]}, "floor_layer_fallback reason=allocation"));
    EXPECT_TRUE(any_trace({stack[2]}, "floor_layer_fallback reason=allocation"));
    EXPECT_FALSE(rects_equal(stack[1].pixels, stack[2].pixels))
        << "the walker below is drawn in the fallback";
}

// Beside DecorRender.the_decor_of_the_level_above_ghosts_under_look_up_hold
// (test_decor_render.cpp): held, the decor of the level above is drawn in
// its ghost; released, the level above is not drawn at all.
TEST_F(RenderEffects, stack_the_decor_of_the_level_above_ghosts_under_look_up)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            s.fill(1, tile(PIX_AIR));
            walker* const w = s.add(0, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            vs->control = w;
            frames.push_back(story_frame(vs));
            const int gx = (vs->topx + vs->xview / 2) / GRID_SIZE + 3;
            const int gy = (vs->topy + vs->yview / 2) / GRID_SIZE - 2;
            s.set_tile(1, gx, gy, tile(PIX_FLOOR1));
            KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
            SessionKeyStateGuard keystates;
            keystates.set(SDLK_V, true);
            frames.push_back(story_frame(vs));
            s.give_decor(1);
            s.set_decor(1, gx, gy, DECOR_BOULDER_1);
            frames.push_back(story_frame(vs));
            keystates.set(SDLK_V, false);
            frames.push_back(story_frame(vs));
        });
    ASSERT_EQ(4u, stack.size());
    EXPECT_FALSE(rects_equal(stack[1].pixels, stack[2].pixels))
        << "the decor of the level above shows in its ghost";
    EXPECT_FALSE(rects_equal(stack[2].pixels, stack[3].pixels))
        << "released, the level above is not drawn";
}

// Beside DecorRender.a_forestwalker_upstairs_is_hidden_only_by_its_own_level_s_trees
// (test_decor_render.cpp): a forest walker on the upper level is hidden by
// the trees and shrubs of its own level only, in the pane's draw and in the
// editor's tile draw.
TEST_F(RenderEffects, stack_a_forest_walker_hides_only_in_its_own_level_s_trees)
{
    EffectsCfgGuard guard;
    all_effects_off();
    constexpr int elf_x = 160 + 3 * GRID_SIZE;
    constexpr int gx = elf_x / GRID_SIZE;
    constexpr int gy = 120 / GRID_SIZE;
    // A hidden walker's outline dithers with random numbers: both runs draw
    // the same ones.
    SeededRandom random(1);
    ScopedRandom rng_swap(&random);
    const std::vector<StoryFrame> stack = stack_frames(
        2, tile(PIX_GRASS1),
        [&random](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
            random.seed(1);
            walker* const anchor = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, anchor);
            walker* const elf = s.add(1, Order::Living, FAMILY_ELF, elf_x, 120);
            ASSERT_NE(nullptr, elf);
            elf->stats()->set_bit_flags(BIT_FORESTWALK, 1);
            vs->control = anchor;
            s.give_decor(0);
            s.give_decor(1);
            const auto paint = [&s](int f, unsigned char t, unsigned char d) {
                for (int dy = 0; dy <= 1; ++dy)
                    for (int dx = 0; dx <= 1; ++dx)
                    {
                        s.set_tile(f, gx + dx, gy + dy, t);
                        s.set_decor(f, gx + dx, gy + dy, d);
                    }
            };
            // The pane's frame, the editor's tile draw of the elf over it,
            // and the pane's frame with the elf away, out of the pane.
            const auto three = [&]() {
                frames.push_back(story_frame(vs));
                StoryFrame tiled = frames.back();
                EXPECT_TRUE(draw_walker_tile(*elf, vs));
                tiled.pixels = grab_viewport(vs);
                frames.push_back(tiled);
                s.place(elf, 600, 880);
                frames.push_back(story_frame(vs));
                s.place(elf, elf_x, 120);
            };
            three();                                                 // 0-2 grass
            paint(0, tile(PIX_TREE_M1), DECOR_NONE);
            three();                                                 // 3-5 trees below
            paint(0, tile(PIX_GRASS1), DECOR_SHRUB);
            three();                                                 // 6-8 shrubs below
            paint(0, tile(PIX_GRASS1), DECOR_NONE);
            paint(1, tile(PIX_TREE_M1), DECOR_NONE);
            three();                                                 // 9-11 its own trees
            paint(1, tile(PIX_GRASS1), DECOR_SHRUB);
            three();                                                 // 12-14 its own shrubs
        });
    ASSERT_EQ(15u, stack.size());
    for (const std::size_t below : {3u, 6u})
    {
        EXPECT_TRUE(rects_equal(stack[0].pixels, stack[below].pixels))
            << "the level below does not hide it, frame " << below;
        EXPECT_TRUE(rects_equal(stack[1].pixels, stack[below + 1].pixels))
            << "nor in the editor's draw, frame " << below + 1;
    }
    const std::size_t shown = differing_pixels(stack[0].pixels, stack[2].pixels);
    EXPECT_GT(shown, 0u) << "on grass the elf is drawn";
    for (const std::size_t own : {9u, 12u})
    {
        EXPECT_LT(differing_pixels(stack[own].pixels, stack[own + 2].pixels), shown)
            << "its own level's cover hides it, frame " << own;
        EXPECT_LT(differing_pixels(stack[own + 1].pixels, stack[own + 2].pixels), shown)
            << "in the editor's draw too, frame " << own + 1;
    }
}

// A level's offset over the level below moves where the pane draws it, and
// nothing else: a stack whose links carry an offset draws, frame by frame,
// what a stack with none draws when each level's content sits shifted by
// that many tiles. The look down through air, the shadows from above, the
// dust, the look-up ghost, a fall and its cue all follow the offset.
TEST_F(RenderEffects, a_level_s_offset_moves_where_the_pane_draws_it)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    cfg.apply_setting("effects", "floor_glide", "on");
    cfg.apply_setting("effects", "shadows", "on");
    const StoryScript script = [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& frames) {
        // The top: air but for a roof; the bottom: grass round a cobbled yard.
        s.fill(1, tile(PIX_AIR));
        for (int j = 26; j <= 27; ++j)
            for (int i = 27; i <= 28; ++i)
                s.set_tile(1, i, j, tile(PIX_GRASS1));
        for (int j = 22; j <= 24; ++j)
            for (int i = 21; i <= 23; ++i)
                s.set_tile(0, i, j, tile(PIX_COBBLE_1));
        walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 400, 400);
        ASSERT_NE(nullptr, w);
        ASSERT_NE(nullptr, s.add(0, Order::Living, FAMILY_SOLDIER, 360, 380));
        walker* const faller = s.add(1, Order::Living, FAMILY_SOLDIER, 440, 420);
        ASSERT_NE(nullptr, faller);
        vs->control = w;
        // Looking down from the top.
        frames.push_back(story_frame(vs));
        effects_advance_frame();
        frames.push_back(story_frame(vs));
        effects_advance_frame();
        // The fall to the bottom glides.
        s.fall(w, 0);
        for (int step = 0; step < 3; ++step)
        {
            frames.push_back(story_frame(vs));
            effects_advance_frame();
        }
        // From the bottom: the roof's shadow, the faller's blob and dust.
        s.place(faller, 444, 420);
        frames.push_back(story_frame(vs));
        effects_advance_frame();
        s.place(faller, 448, 422);
        frames.push_back(story_frame(vs));
        effects_advance_frame();
        {
            KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
            SessionKeyStateGuard keystates;
            keystates.set(SDLK_V, true);
            frames.push_back(story_frame(vs));
            keystates.set(SDLK_V, false);
            frames.push_back(story_frame(vs));
        }
        effects_advance_frame();
        // The faller drops through the air.
        s.fall(faller, 0);
        frames.push_back(story_frame(vs));
        effects_advance_frame();
        frames.push_back(story_frame(vs));
    };
    const std::vector<StoryFrame> shifted =
        expect_same_frames(StoryBuild{0, 0},
                           StoryBuild{2, 1}, 2, tile(PIX_GRASS1), script);
    ASSERT_EQ(11u, shifted.size());
    EXPECT_EQ(1, shifted[0].camera_floor);
    EXPECT_TRUE(any_trace(shifted, "floor_glide start cause=2 from=1 to=0"));
    EXPECT_TRUE(any_trace(shifted, "overhang_shadow floor=1"));
    EXPECT_TRUE(any_trace(shifted, "blob_shadow floor=1"));
    EXPECT_TRUE(any_trace(shifted, "dust floor=0"));
    EXPECT_TRUE(any_trace(shifted, "fall_cue start"));
    EXPECT_FALSE(rects_equal(shifted[7].pixels, shifted[8].pixels))
        << "the held frame shows the top level as a ghost";
}

// A move to a neighbour in the stack glides; a pad to a level of another
// stack cuts, even to the same place in it.
TEST_F(RenderEffects, a_stair_step_in_the_stack_glides_and_a_pad_to_another_stack_cuts)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    int other_top = -1;
    const std::vector<StoryFrame> frames = run_stories(
        StoryBuild{}, 2, tile(PIX_GRASS1),
        [&other_top](Stories& s, viewscreen* vs, std::vector<StoryFrame>& out) {
            GameWorld* const low = add_member_level(kStoryLevelId + 10, tile(PIX_COBBLE_1));
            GameWorld* const high = add_member_level(kStoryLevelId + 11, tile(PIX_COBBLE_1));
            ASSERT_NE(nullptr, low);
            ASSERT_NE(nullptr, high);
            low->above_link = GameWorld::StackLink{static_cast<short>(high->id), 0, 0};
            high->below_link = GameWorld::StackLink{static_cast<short>(low->id), 0, 0};
            other_top = og::mission::index_of(*high);
            walker* const w = s.add(0, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            s.set_tile(0, (160 + w->sizex() / 2) / GRID_SIZE, (120 + w->sizey() / 2) / GRID_SIZE,
                       tile(PIX_ZSTAIR_UP));
            vs->control = w;
            out.push_back(story_frame(vs));
            effects_advance_frame();
            out.push_back(story_frame(vs));
            effects_advance_frame();
            s.take(w, TransferKind::Stair, 1);
            out.push_back(story_frame(vs));
            effects_advance_frame();
            out.push_back(story_frame(vs));
            effects_advance_frame();
            EXPECT_EQ(1, vs->shown_level_);
            ASSERT_TRUE(og::mission::move_now(*w, *high, 160, 120));
            tell_move(w, TransferKind::Pad, og::mission::index_of(s.level(1)), other_top);
            out.push_back(story_frame(vs));
            effects_advance_frame();
            out.push_back(story_frame(vs));
            EXPECT_EQ(other_top, vs->shown_level_);
        });
    ASSERT_EQ(6u, frames.size());
    EXPECT_EQ(3, other_top);
    EXPECT_EQ(1, frames[2].glide_cause) << "the stair step glides";
    EXPECT_EQ(15, frames[2].glide_left);
    EXPECT_EQ(14, frames[3].glide_left);
    EXPECT_EQ(0, frames[4].glide_left) << "the pad cuts the glide short";
    EXPECT_EQ(0, frames[4].glide_cause);
    EXPECT_EQ(1, frames[4].camera_floor) << "the top of the other stack";
    EXPECT_FALSE(any_trace({frames[4], frames[5]}, "floor_glide start"));
}

// A player's hero steps onto a stair and takes it in the same tick, so no
// frame shows it on the stair: last seen beside the stair, it arrives on the
// paired stair, or by it when the landing search nudged it. The mission
// tells a stair step, and the pane glides as up or down a stair wherever
// the hero arrives, even further than the landing search reaches.
TEST_F(RenderEffects, a_stair_step_glides_wherever_the_hero_arrives)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    struct Case
    {
        const char* name;
        int from;
        unsigned char stair;
        int land_dx; // the landing cell, from the cell the hero was seen on
        int land_dy;
    };
    const Case cases[] = {
        {"up onto the paired stair", 0, tile(PIX_ZSTAIR_UP), 1, 0},
        {"down, nudged off the paired stair", 1, tile(PIX_ZSTAIR_DOWN), 0, -1},
        {"up, beyond the landing search", 0, tile(PIX_ZSTAIR_UP), 5, 0},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        const std::vector<StoryFrame> frames = run_stories(
            StoryBuild{2, 1}, 2, tile(PIX_GRASS1),
            [&c](Stories& s, viewscreen* vs, std::vector<StoryFrame>& out) {
                walker* const w = s.add(c.from, Order::Living, FAMILY_SOLDIER, 160, 120);
                ASSERT_NE(nullptr, w);
                // The stair is the next cell to the east; the hero is not on it.
                s.set_tile(c.from, (160 + w->sizex() / 2) / GRID_SIZE + 1,
                           (120 + w->sizey() / 2) / GRID_SIZE, c.stair);
                vs->control = w;
                out.push_back(story_frame(vs));
                effects_advance_frame();
                out.push_back(story_frame(vs));
                effects_advance_frame();
                s.take(w, TransferKind::Stair, 1 - c.from, 160 + c.land_dx * GRID_SIZE,
                       120 + c.land_dy * GRID_SIZE);
                out.push_back(story_frame(vs));
            });
        ASSERT_EQ(3u, frames.size());
        EXPECT_EQ(c.from, frames[1].camera_floor);
        EXPECT_EQ(1 - c.from, frames[2].camera_floor);
        EXPECT_EQ(1, frames[2].glide_cause);
        EXPECT_EQ(15, frames[2].glide_left);
        const std::string start = "floor_glide start cause=1 from=" + std::to_string(c.from) +
                                  " to=" + std::to_string(1 - c.from);
        EXPECT_TRUE(any_trace({frames[2]}, start));
    }
}

// On a walkway's edge a down stair and open air can both lie beside one cell
// (Westlands 4's upper level: the stair south of the walkway, air to its
// east). What the mission tells of the move decides, never the tiles around
// where the hero was last seen nor where it lands: a fall glides as a fall
// and leaves its cue, whether it lands under the air or, nudged by the
// landing search, under the stair; a stair step glides as one with no cue,
// whether it lands under the stair or, nudged, under the air.
// Break: the kind read from a stair or air beside the cell last seen (the
// nudged rows swap stair and fall).
TEST_F(RenderEffects, on_an_edge_beside_a_stair_the_move_told_decides_stair_or_fall)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    cfg.apply_setting("effects", "floor_glide", "on");
    struct Case
    {
        const char* name;
        int seen_dx; // the cell it was last seen on, from the edge's walkway cell
        int land_dx; // the cell it lands under, from the walkway cell
        int land_dy;
        TransferKind told;
        int cause;   // 1: a stair step, 2: a fall
    };
    const Case cases[] = {
        {"a hero walks east off the edge", 0, 1, 0, TransferKind::Fall, 2},
        {"a walker seen on the air drops", 1, 1, 0, TransferKind::Fall, 2},
        {"a hero steps south onto the stair", 0, 0, 1, TransferKind::Stair, 1},
        {"a fall nudged under the stair", 0, 0, 1, TransferKind::Fall, 2},
        {"a stair step nudged under the air", 0, 1, 0, TransferKind::Stair, 1},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        const std::vector<StoryFrame> frames = run_stories(
            StoryBuild{2, 1}, 2, tile(PIX_GRASS1),
            [&c](Stories& s, viewscreen* vs, std::vector<StoryFrame>& out) {
                walker* const w =
                    s.add(1, Order::Living, FAMILY_SOLDIER, 160 + c.seen_dx * GRID_SIZE, 120);
                ASSERT_NE(nullptr, w);
                const int cx = (160 + w->sizex() / 2) / GRID_SIZE;
                const int cy = (120 + w->sizey() / 2) / GRID_SIZE;
                s.set_tile(1, cx, cy + 1, tile(PIX_ZSTAIR_DOWN));
                s.set_tile(1, cx + 1, cy, tile(PIX_AIR));
                vs->control = w;
                out.push_back(story_frame(vs));
                effects_advance_frame();
                out.push_back(story_frame(vs));
                effects_advance_frame();
                s.take(w, c.told, 0, 160 + c.land_dx * GRID_SIZE, 120 + c.land_dy * GRID_SIZE);
                out.push_back(story_frame(vs));
            });
        ASSERT_EQ(3u, frames.size());
        EXPECT_EQ(1, frames[1].camera_floor);
        EXPECT_EQ(0, frames[2].camera_floor);
        EXPECT_EQ(c.cause, frames[2].glide_cause);
        const std::string start =
            "floor_glide start cause=" + std::to_string(c.cause) + " from=1 to=0";
        EXPECT_TRUE(any_trace({frames[2]}, start));
        EXPECT_EQ(c.cause == 2, any_trace({frames[2]}, "fall_cue start"));
    }
}

// What the mission tells of a move is read at the mover's next sighting and
// dropped there, used or not. Told of a stair step up and one back down
// between two frames, the display sees the walker where it was; a later move
// up that nothing tells of is not taken for that old stair step: the camera
// holds its level for word, and cuts when the mission's clock moves on
// without it.
// Break: a told move kept past the mover's next sighting (the later move
// glides as a stair step).
TEST_F(RenderEffects, a_move_told_before_the_last_sighting_does_not_classify_a_later_one)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    GameWorld& world = scr()->world();

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    settle_glide_baseline(vs);
    take_to_story(control, TransferKind::Stair, 1);
    take_to_story(control, TransferKind::Stair, 0);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(0, vs->current_floor_);
    EXPECT_FALSE(trace_contains("effects", "floor_glide"));
    EXPECT_EQ(0u, effects_noted_moves_size()) << "read at the sighting and dropped";

    effects_advance_frame();
    move_to_story(control, 1);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=0 to=1"));
    EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
    EXPECT_EQ(0, vs->current_floor_) << "the camera holds its level";

    effects_advance_frame();
    ++world.tick_count_;
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide snap kind=2"));
    EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
    EXPECT_EQ(1, vs->current_floor_);
    EXPECT_EQ(0, vs->floor_glide_frames_left());
    effects_reset_for_testing();
}

// The tracker looks at the mission only while a pane shows a stack of more
// than one level, so a walker in a stack can move while it looks at nothing:
// a bot that falls a level and climbs back by the stair while the only pane
// shows a level of its own, until the seat switches to it. What the mission
// told of those moves is dropped at the walker's first sighting: a later
// change of level that nothing tells of is not taken for the old fall. The
// camera holds its level for word and cuts when the mission's clock moves on
// without it, and no fall cue starts.
// Break: the moves told before the first sighting kept (the later change
// glides as a fall and plays a fall cue).
TEST_F(RenderEffects, a_move_told_before_the_first_sighting_does_not_classify_a_later_one)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    cfg.apply_setting("effects", "floor_glide", "on");
    GameWorld& world = scr()->world();

    walker* control = setup_glide_world(vs, 2, 1);
    ASSERT_NE(nullptr, control);
    const std::uint32_t id = control->entity_id();
    effects_reset_for_testing();
    take_to_story(control, TransferKind::Fall, 0);
    take_to_story(control, TransferKind::Stair, 1);
    ASSERT_EQ(2u, effects_noted_moves_size()) << "told while nothing tracked moves";

    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(1, vs->current_floor_) << "first seen back on the level it fell from";
    EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
    EXPECT_EQ(0u, effects_noted_moves_size()) << "dropped at the first sighting";

    effects_advance_frame();
    move_to_story(control, 0);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=1 to=0"));
    EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
    EXPECT_FALSE(trace_contains("effects", "fall_cue start"));
    EXPECT_EQ(1, vs->current_floor_) << "the camera holds its level";

    effects_advance_frame();
    ++world.tick_count_;
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide snap kind=2"));
    EXPECT_FALSE(trace_contains("effects", "floor_glide start"));
    EXPECT_FALSE(trace_contains("effects", "fall_cue start"));
    EXPECT_EQ(0, vs->current_floor_);
    EXPECT_EQ(0, vs->floor_glide_frames_left());
    EXPECT_EQ(0u, effects_fall_cue_frames_left(id)) << "no fall cue plays";
    effects_reset_for_testing();
}

// A move told of a walker the tracker never sights (one that died as it
// arrived, or while nothing that tracks moves is on) is dropped once it is
// as old as anything the render store keeps.
// Break: told moves never dropped (the store grows without bound).
TEST_F(RenderEffects, a_move_told_of_a_walker_never_sighted_is_dropped_in_time)
{
    effects_reset_for_testing();
    effects_note_level_move(0xFFFFFF00u, TransferKind::Fall, 1, 0);
    ASSERT_EQ(1u, effects_noted_moves_size());
    for (int f = 0; f < 120; ++f)
        effects_advance_frame();
    EXPECT_EQ(1u, effects_noted_moves_size()) << "kept for 120 frames";
    effects_advance_frame();
    EXPECT_EQ(0u, effects_noted_moves_size()) << "dropped on the 121st";
    effects_reset_for_testing();
}

// A change of level that waits for the mission's word follows the walker: a
// hero seen a level down, then, the mission's clock on, a level further down,
// waits afresh for the word of the tick that took it there, holding the level
// the camera shows; told then of both falls, it glides as one fall of two
// levels.
// Break: a further change waiting on the clock of the first (the camera cuts
// as the clock moves on, before the word of the second fall comes).
TEST_F(RenderEffects, a_change_waiting_for_word_waits_afresh_when_the_walker_moves_on)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    GameWorld& world = scr()->world();

    walker* control = setup_glide_world(vs, 3, 2);
    ASSERT_NE(nullptr, control);
    settle_glide_baseline(vs);
    ASSERT_EQ(2, vs->current_floor_);

    move_to_story(control, 1);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=2 to=1"));
    EXPECT_EQ(2, vs->current_floor_);

    effects_advance_frame();
    ++world.tick_count_;
    move_to_story(control, 0);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=2 to=0"))
        << "the second fall's word has yet to come";
    EXPECT_FALSE(trace_contains("effects", "floor_glide snap"));
    EXPECT_EQ(2, vs->current_floor_) << "the camera holds its level";

    effects_advance_frame();
    tell_move(control, TransferKind::Fall, og::mission::index_of(story(2)),
              og::mission::index_of(story(1)));
    tell_move(control, TransferKind::Fall, og::mission::index_of(story(1)),
              og::mission::index_of(story(0)));
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide start cause=2 from=2 to=0"));
    EXPECT_FALSE(trace_contains("effects", "floor_glide snap"));
    EXPECT_GT(vs->floor_glide_frames_left(), 0);
    effects_reset_for_testing();
}

// A walker seen in another level, then back on the level it left before any
// word of either move came, made no change: nothing waits, nothing is
// recorded, and the camera neither glides nor cuts when the clock moves on.
// Break: a change back to the level it left read as a move (a teleport of no
// levels is recorded for it).
TEST_F(RenderEffects, a_walker_back_on_the_level_it_left_before_any_word_made_no_change)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    GameWorld& world = scr()->world();

    walker* control = setup_glide_world(vs, 2, 0);
    ASSERT_NE(nullptr, control);
    settle_glide_baseline(vs);
    const std::uint32_t id = control->entity_id();

    move_to_story(control, 1);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_TRUE(trace_contains("effects", "floor_glide wait from=0 to=1"));
    EXPECT_TRUE(effects_level_move_waiting(id));

    effects_advance_frame();
    move_to_story(control, 0);
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_FALSE(effects_level_move_waiting(id));
    EXPECT_FALSE(trace_contains("effects", "floor_glide"));

    effects_advance_frame();
    ++world.tick_count_;
    trace_clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_FALSE(trace_contains("effects", "floor_glide"));
    EXPECT_FALSE(effects_last_floor_change(id, nullptr)) << "no change was recorded";
    EXPECT_EQ(0, vs->current_floor_);
    effects_reset_for_testing();
}

namespace
{

// One side of a networked mission for the remote pane: a world that is the
// root of a mission of two levels, the second stacked over the first (the
// server's world, or a client's mirror built as the same mission).
class NetStack
{
public:
    NetStack()
    {
        root().id = kStoryLevelId;
        root().my_team = 0;
        auto level = std::make_unique<GameWorld>(977u);
        level->clear();
        level->create_new_grid();
        level->id = static_cast<short>(kStoryLevelId + 1);
        GameWorld* const upper = og::mission::make_root(root()).add_level(std::move(level));
        EXPECT_NE(nullptr, upper);
        if (upper != nullptr)
        {
            root().above_link = GameWorld::StackLink{static_cast<short>(upper->id), 0, 0};
            upper->below_link = GameWorld::StackLink{kStoryLevelId, 0, 0};
        }
    }

    GameWorld& root() { return tw_.world(); }
    GameWorld& level(int index) { return *og::mission::level_at(root(), index); }
    og::sim::SimEventLog& events() { return tw_.events; }

    // Runs fn with this side's gameplay context installed.
    template <typename Fn>
    decltype(auto) run(Fn&& fn)
    {
        ScopedGameplayContext context(tw_.level, tw_.save, tw_.events, cfg);
        return fn();
    }

private:
    TestGameWorld tw_{kStoryLevelId};
};

// What a pane drew of one frame of the remote game.
struct RemoteFrame
{
    int hero_level = -1; // the mission index of the mirror's level holding the hero
    Sint32 camera_floor = 0;
    Sint32 glide_left = 0;
    Sint32 glide_cause = 0;
    float camera_z = 0.0f;
    std::vector<std::string> traces;
};

// A remote player's pane over one move of its hero between the two levels:
// a server over the host's mission and a client over its mirror, linked in
// process with every message round-tripped through the wire. Each frame the
// server ticks and broadcasts (the tick's snapshot, then its events, two
// messages), the client takes what came, and the pane draws the mirror's
// hero. The hero stands on level `from` until the third frame, whose tick
// moves it to level `to` by a move of `kind`; with `split`, the client takes
// only one message that frame (the snapshot), and the events the next.
std::vector<RemoteFrame> remote_glide(bool split, int from, int to, TransferKind kind)
{
    viewscreen* const vs = view0();
    vs->current_floor_ = 0;
    vs->glide_frames_left_ = 0;
    vs->glide_total_ = 0;
    vs->glide_cause_ = viewscreen::FloorGlideCause::None;
    vs->glide_prev_control_id_ = 0;
    vs->glide_last_seen_frame_ = 0;
    vs->glide_world_key_ = nullptr;
    vs->glide_world_tick_ = 0;
    effects_reset_for_testing();

    NetStack host;
    NetStack mirror;
    walker* const hero = host.run([&] {
        GameWorld& in = host.level(from);
        og::mission::MissionLevelScope in_level(in);
        walker* const w = in.add_ob(Order::Living, FAMILY_SOLDIER);
        EXPECT_NE(nullptr, w);
        if (w != nullptr)
        {
            w->set_team_num(0);
            w->set_act_type(ACT_CONTROL);
            w->setxy(160, 120);
        }
        return w;
    });
    EXPECT_NE(nullptr, hero);
    if (hero == nullptr)
        return {};

    og::sim::InProcessTransport::Options options;
    options.validate_serialization = true;
    const auto server_transport = og::sim::InProcessTransport::create_server(options);
    server_transport->accept_connections();
    const auto client_transport = server_transport->create_client_transport();
    const og::sim::PeerId peer = client_transport->local_peer_id();
    og::sim::GameServer server(host.root(), host.events(), *server_transport);
    og::sim::GameClient client(*client_transport, peer, &mirror.root());
    client.set_sim_event_batch_callback(
        [](const og::sim::SimEventBatch& batch) { scr()->dispatch_sim_event_batch(batch); });
    host.run([&] {
        server.connect_client(peer);
        server.bind_player(peer, 0u, 0, hero);
    });
    for (int i = 0; i < 4; ++i)
    {
        host.run([&] { server.step(); });
        mirror.run([&] { client.poll_messages(1.0f, og::sim::MAX_INBOUND_MESSAGES_PER_TICK); });
    }
    EXPECT_TRUE(client.baseline().has_value()) << "the client holds the server's world";

    std::vector<RemoteFrame> frames;
    for (int f = 0; f < 8; ++f)
    {
        if (f == 2)
        {
            host.run([&] {
                EXPECT_TRUE(og::mission::request_transfer(*hero, host.level(to), hero->xpos(),
                                                          hero->ypos(), kind));
            });
        }
        host.run([&] { server.step(); });
        trace_clear();
        RemoteFrame frame;
        mirror.run([&] {
            client.poll_messages(1.0f, split && f == 2 ? 1 : og::sim::MAX_INBOUND_MESSAGES_PER_TICK);
            effects_advance_frame();
            walker* const shown = og::mission::find_by_id(mirror.root(), hero->entity_id());
            EXPECT_NE(nullptr, shown);
            if (shown == nullptr)
                return;
            GameWorld& holder = og::mission::level_holding(mirror.root(), shown);
            frame.hero_level = og::mission::index_of(holder);
            vs->update_floor_glide(holder, shown);
        });
        frame.camera_floor = vs->current_floor_;
        frame.glide_left = vs->floor_glide_frames_left();
        frame.glide_cause = vs->floor_glide_cause();
        frame.camera_z = vs->floor_glide_camera_z();
        {
            std::lock_guard<std::mutex> lock(g_trace_mutex);
            for (const TraceEntry& entry : g_trace_buffer)
            {
                if (entry.category == "effects" && entry.message.rfind("floor_glide", 0) == 0)
                    frame.traces.push_back(entry.message);
            }
        }
        frames.push_back(frame);
    }
    EXPECT_EQ(&host.level(to), &og::mission::level_holding(host.root(), hero));
    effects_reset_for_testing();
    vs->current_floor_ = 0;
    vs->glide_frames_left_ = 0;
    vs->glide_total_ = 0;
    vs->glide_cause_ = viewscreen::FloorGlideCause::None;
    vs->glide_world_key_ = nullptr;
    return frames;
}

bool any_remote_trace(const RemoteFrame& frame, std::string_view text)
{
    return std::any_of(frame.traces.begin(), frame.traces.end(), [text](const std::string& t) {
        return t.find(text) != std::string::npos;
    });
}

} // namespace

// A remote player sees the glide the local game shows. The server sends a
// tick's snapshot and then its events, as two messages: a client that takes
// both in one frame, as the local game does, glides on the frame the move
// shows; one that takes only the snapshot that frame holds the pane's level
// a frame for the events, then glides exactly the same way, a stair step as
// a stair step and a fall as a fall.
// Break: the display not waiting for the move's events (the client that
// takes the snapshot alone cuts).
TEST_F(RenderEffects, a_remote_client_glides_as_the_local_game_does_when_the_events_come_a_frame_late)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "floor_glide", "on");
    struct Case
    {
        const char* name;
        int from;
        int to;
        TransferKind kind;
        const char* start;
    };
    const Case cases[] = {
        {"a stair step up", 0, 1, TransferKind::Stair, "floor_glide start cause=1 from=0 to=1 n=16"},
        {"a fall", 1, 0, TransferKind::Fall, "floor_glide start cause=2 from=1 to=0 n=9"},
    };
    for (const Case& c : cases)
    {
        SCOPED_TRACE(c.name);
        const std::vector<RemoteFrame> local = remote_glide(false, c.from, c.to, c.kind);
        const std::vector<RemoteFrame> late = remote_glide(true, c.from, c.to, c.kind);
        ASSERT_EQ(8u, local.size());
        ASSERT_EQ(8u, late.size());
        // Frame 2 shows the move.
        EXPECT_EQ(c.from, local[1].hero_level);
        EXPECT_EQ(c.to, local[2].hero_level);
        EXPECT_EQ(c.to, late[2].hero_level) << "the snapshot came: the mirror's hero moved";
        EXPECT_EQ(c.from, local[1].camera_floor);
        EXPECT_TRUE(any_remote_trace(local[2], c.start)) << "both messages in one frame";
        EXPECT_EQ(c.to, local[2].camera_floor);
        EXPECT_EQ(c.from, late[2].camera_floor) << "the snapshot alone: the pane holds";
        EXPECT_TRUE(any_remote_trace(late[2], "floor_glide wait"));
        EXPECT_FALSE(any_remote_trace(late[2], "floor_glide snap"));
        EXPECT_TRUE(any_remote_trace(late[3], c.start)) << "the events a frame late";
        for (std::size_t f = 2; f + 1 < late.size(); ++f)
        {
            SCOPED_TRACE(testing::Message() << "glide frame " << f - 2);
            EXPECT_EQ(local[f].camera_floor, late[f + 1].camera_floor);
            EXPECT_EQ(local[f].glide_left, late[f + 1].glide_left);
            EXPECT_EQ(local[f].glide_cause, late[f + 1].glide_cause);
            EXPECT_EQ(local[f].camera_z, late[f + 1].camera_z);
        }
    }
}

// The look-up key is read and its hold traced for every pane, on a level
// that is a stack of one in a mission too; with nothing above it, the held
// frame is the released one.
TEST_F(RenderEffects, look_up_hold_is_traced_on_a_level_that_is_a_stack_of_one)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    fill_camera_grid(tile(PIX_GRASS1));
    GameWorld* const level = add_member_level(kStoryLevelId + 1, tile(PIX_COBBLE_1));
    ASSERT_NE(nullptr, level);
    ASSERT_EQ(1u, og::mission::stack_of(*level).size());
    walker* const w = add_walker_to(*level, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(1, vs->shown_level_);
    const std::vector<RGB> released = grab_viewport(vs);

    const bool was_enabled = og::runtime::runtime_trace_enabled();
    og::runtime::set_runtime_trace_enabled(true);
    og::runtime::clear_runtime_trace();
    {
        KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
        SessionKeyStateGuard keystates;
        keystates.set(SDLK_V, true);
        ASSERT_TRUE(do_redraw(vs));
        EXPECT_TRUE(vs->ghost_hold_override_);
        EXPECT_TRUE(rects_equal(released, grab_viewport(vs)));
        keystates.set(SDLK_V, false);
        ASSERT_TRUE(do_redraw(vs));
    }
    std::vector<std::string> holds;
    for (const og::runtime::RuntimeTraceRecord& record : og::runtime::drain_runtime_trace())
    {
        if (record.category == "input")
            holds.push_back(record.event);
    }
    og::runtime::set_runtime_trace_enabled(was_enabled);
    EXPECT_EQ((std::vector<std::string>{"look_up_hold P1 on", "look_up_hold P1 off"}), holds);
}

// A pane may show a level that sleeps: it is drawn as it stands. Drawing
// wakes nothing and moves nothing, and frame after frame it looks the same.
TEST_F(RenderEffects, a_sleeping_level_is_drawn_as_it_stands)
{
    EffectsCfgGuard guard;
    all_effects_off();
    const std::vector<StoryFrame> frames = run_stories(
        StoryBuild{}, 2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& out) {
            s.fill(1, tile(PIX_COBBLE_1));
            walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, w);
            walker* const guard_post = s.add(1, Order::Living, FAMILY_ARCHER, 200, 100);
            ASSERT_NE(nullptr, guard_post);
            guard_post->set_team_num(1);
            vs->control = w;
            ASSERT_FALSE(og::mission::is_awake(s.level(1)));
            for (int step = 0; step < 3; ++step)
            {
                out.push_back(story_frame(vs));
                effects_advance_frame();
            }
            EXPECT_FALSE(og::mission::is_awake(s.level(1))) << "drawing wakes nothing";
            EXPECT_EQ(200, guard_post->xpos());
            EXPECT_EQ(100, guard_post->ypos());
            s.place(guard_post, 230, 100);
            out.push_back(story_frame(vs));
        });
    ASSERT_EQ(4u, frames.size());
    EXPECT_EQ(1, frames[0].camera_floor);
    EXPECT_TRUE(rects_equal(frames[0].pixels, frames[1].pixels));
    EXPECT_TRUE(rects_equal(frames[0].pixels, frames[2].pixels));
    EXPECT_FALSE(rects_equal(frames[2].pixels, frames[3].pixels))
        << "the sleeping level's walkers are drawn where they stand";
}

// Two panes on two levels each draw their own: the view, and the minimap,
// baked from and sized to the pane's level, baked again when its character
// moves to another level.
TEST_F(RenderEffects, two_panes_on_two_levels_each_draw_their_own_level_and_minimap)
{
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    // The panes first: they make new views, and the scene guard must hold
    // one of those (it is let go of before the panes put the old count back).
    ScopedPanes panes(2);
    RenderSceneGuard scene(view0());
    viewscreen* const left = scr()->viewob[0].get();
    viewscreen* const right = scr()->viewob[1].get();
    ASSERT_NE(nullptr, left);
    ASSERT_NE(nullptr, right);
    GameWorld& world = scr()->world();
    fill_camera_grid(tile(PIX_SNOW1));
    GameWorld* const pool = add_member_level(kStoryLevelId + 1, tile(PIX_WATER1), 20, 30);
    ASSERT_NE(nullptr, pool);
    walker* const home = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, home);
    home->setxy(160, 120);
    walker* const away = add_walker_to(*pool, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, away);
    left->control = home;
    right->control = away;

    LevelRuntimeData& data = scr()->level_runtime_data();
    ASSERT_TRUE(left->redraw(&data, false));
    ASSERT_TRUE(right->redraw(&data, false));
    EXPECT_EQ(0, left->shown_level_);
    EXPECT_EQ(1, right->shown_level_);
    const std::vector<RGB> right_on_pool = grab_viewport(right);
    right->control = home;
    ASSERT_TRUE(right->redraw(&data, false));
    EXPECT_EQ(0, right->shown_level_);
    EXPECT_FALSE(rects_equal(right_on_pool, grab_viewport(right)))
        << "the right pane drew the pool, not the snow field";
    right->control = away;

    const short saved_left_start = left->radarstart;
    const short saved_right_start = right->radarstart;
    left->radarstart = 1;
    right->radarstart = 1;
    {
        radar left_map(left, scr(), 0);
        radar right_map(right, scr(), 1);
        left_map.start(&data);
        right_map.start(&data);
        EXPECT_EQ(&world, left_map.bmp_level_);
        EXPECT_EQ(pool, right_map.bmp_level_);
        EXPECT_EQ(40, left_map.sizex);
        EXPECT_EQ(60, left_map.sizey);
        EXPECT_EQ(20, right_map.sizex);
        EXPECT_EQ(30, right_map.sizey);
        ASSERT_FALSE(left_map.bmp.empty());
        ASSERT_FALSE(right_map.bmp.empty());
        EXPECT_EQ(COLOR_WHITE, static_cast<int>(left_map.bmp[0]));
        EXPECT_EQ(COLOR_BLUE + 2, static_cast<int>(right_map.bmp[0]));

        // The left pane's character goes to the pool: its next draw bakes it.
        ASSERT_TRUE(og::mission::move_now(*home, *pool, 100, 100));
        ASSERT_EQ(1, left_map.draw(&data));
        EXPECT_EQ(pool, left_map.bmp_level_);
        EXPECT_EQ(20, left_map.sizex);
        EXPECT_EQ(30, left_map.sizey);
        EXPECT_EQ(COLOR_BLUE + 2, static_cast<int>(left_map.bmp[0]));
    }
    left->radarstart = saved_left_start;
    right->radarstart = saved_right_start;
}

// A damage number stays with its owner wherever in the mission the owner
// stands; an owner in no level loses its numbers.
TEST_F(RenderEffects, damage_numbers_keep_an_owner_who_stands_in_another_level)
{
    prepare_world();
    RenderSceneGuard scene(view0());
    GameWorld& world = scr()->world();
    GameWorld* const member = add_member_level(kStoryLevelId + 1, tile(PIX_GRASS1));
    ASSERT_NE(nullptr, member);
    walker* const home = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, home);
    walker* const away = add_walker_to(*member, FAMILY_SOLDIER, 64, 64);
    ASSERT_NE(nullptr, away);
    DamageNumberRenderContext context;
    context.prepare_state(home->entity_id(), 0u, DamageNumberRenderSnapshot{.value = 1.0f});
    context.prepare_state(away->entity_id(), 0u, DamageNumberRenderSnapshot{.value = 2.0f});
    context.prepare_state(away->entity_id() + 100u, 0u, DamageNumberRenderSnapshot{.value = 3.0f});
    ASSERT_EQ(3u, context.state_count());
    context.prune_dead_owners(world);
    EXPECT_EQ(2u, context.state_count());
}

// Floating numbers drop the render state of an owner gone from the mission
// once a frame, for the whole screen, before any pane draws: not once for
// each character a pane draws. Two panes over four characters, each with a
// number floating: the frame prunes once, when only the gone owner had any
// state, and ends with each character's number held and the gone one's
// dropped.
// Break: draw_walker pruning for every character it draws again (eight
// prunes for the frame).
TEST_F(RenderEffects, damage_numbers_are_pruned_once_a_frame_for_the_whole_screen)
{
    prepare_world();
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "damage_numbers", "on");
    // The panes first: they make new views, and the scene guard must hold
    // one of those (it is let go of before the panes put the old count back).
    ScopedPanes panes(2);
    RenderSceneGuard scene(view0());
    GameWorld& world = scr()->world();
    world.tick_count_ = 40u;
    std::vector<walker*> fighters;
    for (int i = 0; i < 4; ++i)
    {
        walker* const w = world.add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, w);
        w->setxy(100 + 32 * i, 120);
        w->damage_numbers.emplace_back(w->worldx(), w->worldy(), 12.0f, RED,
                                       world.tick_count_);
        fighters.push_back(w);
    }
    scr()->viewob[0]->control = fighters[0];
    scr()->viewob[1]->control = fighters[3];
    DamageNumberRenderContext& context = scr()->damage_number_render_context();
    const std::uint32_t gone = fighters.back()->entity_id() + 100u;
    context.prepare_state(gone, 0u, DamageNumberRenderSnapshot{.value = 5.0f});
    ASSERT_EQ(1u, context.state_count());

    trace_clear();
    scr()->redraw();
    EXPECT_EQ(1, trace_count("damage_number_prune"))
        << "one prune for the frame, whatever the panes draw";
    EXPECT_TRUE(trace_contains("damage_number_prune", "owners=1"))
        << "it ran before any pane drew: only the gone owner had state";
    EXPECT_EQ(4u, context.state_count())
        << "each character's number has its state, the gone owner's is dropped";
}

// The team list names the characters of the pane's level first, then those
// of the mission's other levels in their order.
TEST_F(RenderEffects, the_team_list_names_the_pane_s_level_first)
{
    viewscreen* vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene(vs);
    GameWorld& world = scr()->world();
    GameWorld* const member = add_member_level(kStoryLevelId + 1, tile(PIX_GRASS1));
    ASSERT_NE(nullptr, member);
    walker* const home = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, home);
    walker* const away = add_walker_to(*member, FAMILY_SOLDIER, 64, 64);
    ASSERT_NE(nullptr, away);
    home->set_team_num(0);
    away->set_team_num(0);
    home->stats()->name = "Homer";
    away->stats()->name = "Wanda";
    const short saved_team = vs->my_team;
    vs->my_team = 0;

    vs->control = away;
    trace_clear();
    vs->view_team(nullptr);
    EXPECT_TRUE(trace_contains("view_team", "row 0 Wanda"));
    EXPECT_TRUE(trace_contains("view_team", "row 1 Homer"));

    vs->control = home;
    trace_clear();
    vs->view_team(nullptr);
    EXPECT_TRUE(trace_contains("view_team", "row 0 Homer"));
    EXPECT_TRUE(trace_contains("view_team", "row 1 Wanda"));
    vs->my_team = saved_team;
}

// The label by the counters counts the levels of the pane's stack from the
// bottom.
TEST_F(RenderEffects, the_counter_label_counts_the_levels_of_the_pane_s_stack)
{
    run_stories(StoryBuild{}, 3, tile(PIX_GRASS1),
                [](Stories& s, viewscreen* vs, std::vector<StoryFrame>&) {
                    walker* const w = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
                    ASSERT_NE(nullptr, w);
                    w->set_user(0);
                    vs->control = w;
                    const char saved_foes = vs->prefs[PREF_FOES];
                    const char saved_overlay = vs->prefs[PREF_OVERLAY];
                    const char saved_score = vs->prefs[PREF_SCORE];
                    vs->prefs[PREF_FOES] = PREF_FOES_ON;
                    vs->prefs[PREF_OVERLAY] = PREF_OVERLAY_ON;
                    vs->prefs[PREF_SCORE] = PREF_SCORE_OFF;
                    trace_clear();
                    new_score_panel(scr(), 1);
                    EXPECT_TRUE(trace_contains("hud", "floor FLR: 2/3"));
                    s.move(w, 2);
                    trace_clear();
                    new_score_panel(scr(), 1);
                    EXPECT_TRUE(trace_contains("hud", "floor FLR: 3/3"));
                    vs->prefs[PREF_FOES] = saved_foes;
                    vs->prefs[PREF_OVERLAY] = saved_overlay;
                    vs->prefs[PREF_SCORE] = saved_score;
                });
}

// The planes a pane draws: a lone level is one; a mission's stack is its
// levels, each at its offset; a level of a stack of one is one.
TEST_F(RenderEffects, draw_planes_are_the_levels_of_a_stack)
{
    prepare_world();
    RenderSceneGuard scene(view0());
    GameWorld& world = scr()->world();
    {
        const DrawPlanes lone(world);
        EXPECT_EQ(1, lone.count());
        EXPECT_EQ(&world, lone.at(0).world);
        EXPECT_EQ(0, lone.own());
        EXPECT_EQ(&world, &lone.level());
    }
    const int saved_id = world.id;
    world.id = kStoryLevelId;
    GameWorld* const middle = add_member_level(kStoryLevelId + 1, tile(PIX_GRASS1));
    GameWorld* const top = add_member_level(kStoryLevelId + 2, tile(PIX_GRASS1));
    GameWorld* const apart = add_member_level(kStoryLevelId + 3, tile(PIX_GRASS1));
    ASSERT_NE(nullptr, middle);
    ASSERT_NE(nullptr, top);
    ASSERT_NE(nullptr, apart);
    world.above_link = GameWorld::StackLink{static_cast<short>(middle->id), -1, 0};
    middle->below_link = GameWorld::StackLink{static_cast<short>(world.id), 1, 0};
    middle->above_link = GameWorld::StackLink{static_cast<short>(top->id), 0, -2};
    top->below_link = GameWorld::StackLink{static_cast<short>(middle->id), 0, 2};
    {
        const DrawPlanes stack(*middle);
        EXPECT_EQ(3, stack.count());
        EXPECT_EQ(1, stack.own());
        EXPECT_EQ(middle, &stack.level());
        const DrawPlane bottom = stack.at(0);
        EXPECT_EQ(&world, bottom.world);
        EXPECT_EQ(1, bottom.dx);
        EXPECT_EQ(0, bottom.dy);
        const DrawPlane upper = stack.at(2);
        EXPECT_EQ(top, upper.world);
        EXPECT_EQ(0, upper.dx);
        EXPECT_EQ(-2, upper.dy);
        const DrawPlanes single(*apart);
        EXPECT_EQ(1, single.count());
        EXPECT_EQ(apart, single.at(0).world);
    }
    world.above_link = GameWorld::StackLink{};
    world.id = saved_id;
}

namespace
{

// Classic hero respawns on and nothing queued, for one test.
class ClassicRespawnGuard
{
public:
    ClassicRespawnGuard()
        : saved_mode_(scr()->world().respawn_mode)
        , saved_type_(scr()->world().type)
        , saved_respawn_(scr()->world().respawn)
    {
        GameWorld& world = scr()->world();
        world.respawn_mode = og::sim::kRespawnModeHeroes;
        world.type = 0;
        world.respawn = {};
    }
    ~ClassicRespawnGuard()
    {
        GameWorld& world = scr()->world();
        world.respawn = saved_respawn_;
        world.respawn_mode = saved_mode_;
        world.type = saved_type_;
    }
    ClassicRespawnGuard(const ClassicRespawnGuard&) = delete;
    ClassicRespawnGuard& operator=(const ClassicRespawnGuard&) = delete;

private:
    short saved_mode_;
    char saved_type_;
    og::sim::RespawnState saved_respawn_;
};

// The hero's one pending respawn: the spot it will stand up at and the
// index of the level its body lies in.
void queue_respawn(const walker* hero, int x, int y, int level)
{
    og::sim::RespawnEntry entry;
    entry.kind = 0;
    entry.ticks_left = 60;
    entry.walker_entity_id = hero->entity_id();
    entry.x = static_cast<std::int16_t>(x);
    entry.y = static_cast<std::int16_t>(y);
    entry.level_index = static_cast<std::uint8_t>(level);
    scr()->world().respawn.respawn_queue.clear();
    scr()->world().respawn.respawn_queue.push_back(entry);
}

// What a pane with no character, holding its camera at (topx, topy) on the
// level with mission index `level`, draws.
std::vector<RGB> held_frame(viewscreen* vs, int level, float topx, float topy)
{
    walker* const saved_control = vs->control;
    vs->control = nullptr;
    vs->camera_hold_ = true;
    vs->camera_hold_tick_ = 0;
    vs->camera_last_topx_float_ = topx;
    vs->camera_last_topy_float_ = topy;
    vs->shown_level_ = level;
    EXPECT_TRUE(do_redraw(vs));
    EXPECT_EQ(level, vs->shown_level_);
    vs->camera_hold_ = false;
    vs->control = saved_control;
    return grab_viewport(vs);
}

} // namespace

// A dead hero waiting to stand up again is shown the level of the spot it
// will stand up at: the level of its spawn point when it has one, else the
// level its body lies in. An entry naming no level of the mission focuses
// nothing: the pane follows the body.
TEST_F(RenderEffects, a_dead_hero_s_pane_shows_the_level_it_will_stand_up_in)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    ClassicRespawnGuard respawns;
    fill_camera_grid(tile(PIX_GRASS1));
    GameWorld* const home = add_member_level(kStoryLevelId + 1, tile(PIX_COBBLE_1));
    ASSERT_NE(nullptr, home);
    ASSERT_EQ(1, og::mission::index_of(*home));

    // The body lies in level 0; the spawn point is in level 1.
    walker* const hero = scr()->world().add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, hero);
    hero->setxy(300, 300);
    hero->set_spawn_point(160, 176, 1);
    hero->set_dead(1);
    queue_respawn(hero, 160, 176, 0);
    vs->control = hero;
    ASSERT_TRUE(do_redraw(vs));
    const float spawn_topx = 160.0f - static_cast<float>(vs->xview - hero->sizex()) / 2.0f;
    const float spawn_topy = 176.0f - static_cast<float>(vs->yview - hero->sizey()) / 2.0f;
    EXPECT_EQ(1, vs->shown_level_) << "the level of the spawn point";
    EXPECT_EQ(static_cast<Sint32>(spawn_topx), vs->topx);
    EXPECT_EQ(static_cast<Sint32>(spawn_topy), vs->topy);
    const std::vector<RGB> waiting = grab_viewport(vs);
    const std::vector<RGB> home_there = held_frame(vs, 1, spawn_topx, spawn_topy);
    const std::vector<RGB> body_level_there = held_frame(vs, 0, spawn_topx, spawn_topy);
    EXPECT_FALSE(rects_equal(home_there, body_level_there))
        << "setup: the two levels look different at the spot";
    EXPECT_TRUE(rects_equal(home_there, waiting))
        << "the pane draws the home level's terrain at the spawn spot";

    // No spawn point: the entry holds the body's spot and level, here 1.
    walker* const fallen = add_walker_to(*home, FAMILY_SOLDIER, 300, 320);
    ASSERT_NE(nullptr, fallen);
    fallen->set_dead(1);
    queue_respawn(fallen, 300, 320, 1);
    vs->control = fallen;
    ASSERT_TRUE(do_redraw(vs));
    const float body_topx = 300.0f - static_cast<float>(vs->xview - fallen->sizex()) / 2.0f;
    const float body_topy = 320.0f - static_cast<float>(vs->yview - fallen->sizey()) / 2.0f;
    EXPECT_EQ(1, vs->shown_level_) << "the level the body lies in";
    EXPECT_EQ(static_cast<Sint32>(body_topx), vs->topx);
    EXPECT_EQ(static_cast<Sint32>(body_topy), vs->topy);
    const std::vector<RGB> waiting_by_body = grab_viewport(vs);
    EXPECT_TRUE(rects_equal(held_frame(vs, 1, body_topx, body_topy), waiting_by_body))
        << "the pane draws the body's level at the body's spot";

    // An entry naming a level the mission does not have focuses nothing.
    queue_respawn(fallen, 160, 176, 7);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(1, vs->shown_level_) << "the level that holds the body";
    const Sint32 unfocused_topx = vs->topx;
    const Sint32 unfocused_topy = vs->topy;
    const std::vector<RGB> unfocused = grab_viewport(vs);
    EXPECT_NE(static_cast<Sint32>(spawn_topx), unfocused_topx)
        << "the camera does not go to the entry's spot";
    scr()->world().respawn.respawn_queue.clear();
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(vs->topx, unfocused_topx);
    EXPECT_EQ(vs->topy, unfocused_topy);
    EXPECT_TRUE(rects_equal(unfocused, grab_viewport(vs)))
        << "the pane draws what it draws with no respawn pending";
}

// A pane that lost its character holds its camera on the level it showed
// last; when the mission no longer has that level, it shows the session
// world.
TEST_F(RenderEffects, a_held_camera_keeps_the_level_it_showed_last)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene(vs);
    EffectsCfgGuard guard;
    all_effects_off();
    fill_camera_grid(tile(PIX_GRASS1));
    GameWorld* const cellar = add_member_level(kStoryLevelId + 1, tile(PIX_COBBLE_1));
    ASSERT_NE(nullptr, cellar);
    walker* const w = add_walker_to(*cellar, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, w);
    vs->control = w;
    vs->camera_hold_ = false;
    ASSERT_TRUE(do_redraw(vs));
    ASSERT_EQ(1, vs->shown_level_);
    const Sint32 topx = vs->topx;
    const Sint32 topy = vs->topy;
    const float camera_x = vs->camera_last_topx_float_;
    const float camera_y = vs->camera_last_topy_float_;
    const std::vector<RGB> following = grab_viewport(vs);

    // The character is let go of: the next frame holds.
    vs->hold_camera_for_lost_control(scr()->world().tick_count_);
    vs->control = nullptr;
    ASSERT_TRUE(vs->camera_hold_);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(1, vs->shown_level_) << "the held camera keeps the cellar";
    EXPECT_EQ(topx, vs->topx);
    EXPECT_EQ(topy, vs->topy);
    EXPECT_TRUE(rects_equal(following, grab_viewport(vs)))
        << "the held frame is the cellar where the camera was";

    // The mission is gone, and the cellar with it: the session world.
    scr()->world().delete_objects();
    ASSERT_EQ(1, og::mission::level_count(scr()->world()));
    ASSERT_TRUE(vs->camera_hold_);
    ASSERT_TRUE(do_redraw(vs));
    EXPECT_EQ(0, vs->shown_level_);
    const std::vector<RGB> fallen_back = grab_viewport(vs);
    EXPECT_FALSE(rects_equal(following, fallen_back));
    EXPECT_TRUE(rects_equal(held_frame(vs, 0, camera_x, camera_y), fallen_back))
        << "the session world where the camera was";
}

// Two panes on two levels of one stack: the fall tracker runs once a frame
// for the whole mission, in whichever pane draws first, so a walker falling
// from one level to the other starts one cue, and only the pane of the level
// it lands in draws it (fall_cue_draws_only_in_the_view_of_its_landing_level,
// with a pane on each level).
TEST_F(RenderEffects, two_panes_on_a_stack_track_falls_once_a_frame_and_draw_the_cue_where_it_lands)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "dust", "on");
    prepare_world();
    ScopedPanes panes(2);
    RenderSceneGuard scene(view0());
    effects_reset_for_testing();
    viewscreen* const low = scr()->viewob[0].get();
    viewscreen* const high = scr()->viewob[1].get();
    ASSERT_NE(nullptr, low);
    ASSERT_NE(nullptr, high);
    Stories s(StoryBuild{}, 2, tile(PIX_GRASS1));
    walker* const below = s.add(0, Order::Living, FAMILY_SOLDIER, 160, 120);
    walker* const above = s.add(1, Order::Living, FAMILY_SOLDIER, 160, 120);
    walker* const faller = s.add(1, Order::Living, FAMILY_SOLDIER, 200, 110);
    ASSERT_NE(nullptr, below);
    ASSERT_NE(nullptr, above);
    ASSERT_NE(nullptr, faller);
    low->control = below;
    high->control = above;

    struct PaneDraw
    {
        int runs = 0;
        bool cue_started = false;
        bool cue_drawn_low = false;
        bool cue_drawn_high = false;
    };
    LevelRuntimeData& data = scr()->level_runtime_data();
    const auto draw = [&data](viewscreen* vs) {
        trace_clear();
        EXPECT_TRUE(vs->redraw(&data, false));
        return PaneDraw{trace_count("fall_track"), trace_contains("effects", "fall_cue start"),
                        trace_contains("effects", "fall_cue floor=0"),
                        trace_contains("effects", "fall_cue floor=1")};
    };
    for (int frame = 0; frame < 2; ++frame)
    {
        SCOPED_TRACE(testing::Message() << "settled frame " << frame);
        EXPECT_EQ(1, draw(high).runs) << "the first pane drawn tracks the mission";
        EXPECT_EQ(0, draw(low).runs) << "the second pane drawn in the frame does not";
        effects_advance_frame();
    }
    s.fall(faller, 0);
    const PaneDraw from_above = draw(high);
    const PaneDraw landing = draw(low);
    EXPECT_EQ(1, from_above.runs);
    EXPECT_EQ(0, landing.runs);
    EXPECT_TRUE(from_above.cue_started)
        << "the fall is seen by the pane on the level it left";
    EXPECT_FALSE(landing.cue_started) << "one cue";
    EXPECT_FALSE(from_above.cue_drawn_high) << "the level it left does not draw it";
    EXPECT_TRUE(landing.cue_drawn_low) << "the level it lands in does";
}

// Two panes on two lone levels in one frame: the outdoor verdict for weather
// is each level's own. The grass field under clouds gets them; the carpeted
// hall drawn right after it on the same frame stays dry.
TEST_F(RenderEffects, two_panes_on_two_levels_each_ask_whether_their_level_is_outdoors)
{
    EffectsCfgGuard guard;
    all_effects_off();
    cfg.apply_setting("effects", "weather", "on");
    prepare_world();
    ScopedPanes panes(2);
    RenderSceneGuard scene(view0());
    effects_reset_for_testing();
    viewscreen* const field_pane = scr()->viewob[0].get();
    viewscreen* const hall_pane = scr()->viewob[1].get();
    ASSERT_NE(nullptr, field_pane);
    ASSERT_NE(nullptr, hall_pane);
    GameWorld& world = scr()->world();
    fill_camera_grid(tile(PIX_GRASS1));
    world.set_weather(WeatherKind::Clouds);
    GameWorld* const hall = add_member_level(kStoryLevelId + 1, tile(PIX_CARPET_M));
    ASSERT_NE(nullptr, hall);
    walker* const outside = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, outside);
    outside->setxy(160, 120);
    walker* const inside = add_walker_to(*hall, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, inside);
    field_pane->control = outside;
    hall_pane->control = inside;

    LevelRuntimeData& data = scr()->level_runtime_data();
    trace_clear();
    ASSERT_TRUE(field_pane->redraw(&data, false));
    EXPECT_TRUE(trace_contains("effects", "verdict=1"));
    EXPECT_TRUE(trace_contains("effects", "clouds floor=0"));
    trace_clear();
    ASSERT_TRUE(hall_pane->redraw(&data, false));
    EXPECT_TRUE(trace_contains("effects", "verdict=0"))
        << "the hall's verdict is its own, on the same frame";
    EXPECT_FALSE(trace_contains("effects", "clouds floor="))
        << "no clouds over the carpet";
    trace_clear();
    ASSERT_TRUE(hall_pane->redraw(&data, false));
    EXPECT_FALSE(trace_contains("effects", "verdict="))
        << "the same level on the same frame keeps its verdict";
}

// The seat's own countdown is read in the level that holds its character: a
// kit marker running in the cellar shows for the hero standing there.
TEST_F(RenderEffects, the_seat_timer_reads_the_level_that_holds_the_seat)
{
    viewscreen* const vs = view0();
    ASSERT_NE(nullptr, vs);
    prepare_world();
    RenderSceneGuard scene(vs);
    GameWorld& world = scr()->world();
    struct SettingRestore
    {
        GameWorld& world;
        short saved;
        ~SettingRestore() { world.new_specials = saved; }
    } restore{world, world.new_specials};
    world.new_specials = 1;
    const int marker_family =
        og::families::resolve_family_string_id(Order::FX, "core:kit_marker");
    ASSERT_GT(marker_family, 0);
    GameWorld* const cellar = add_member_level(kStoryLevelId + 1, tile(PIX_GRASS1));
    ASSERT_NE(nullptr, cellar);
    ASSERT_EQ(1, cellar->new_specials) << "a level takes the mission's settings";
    walker* const hero = add_walker_to(*cellar, FAMILY_SOLDIER, 160, 120);
    ASSERT_NE(nullptr, hero);
    hero->set_user(0);
    walker* marker = nullptr;
    {
        og::mission::LevelScopeInMission in_cellar(*cellar);
        marker = cellar->add_ob(Order::FX, static_cast<unsigned char>(marker_family));
    }
    ASSERT_NE(nullptr, marker);
    marker->set_owner(hero);
    marker->set_team_num(hero->team_num());
    marker->set_ani_type(static_cast<char>(MARKER_BURROW));
    marker->set_lifetime(120);
    marker->set_ignore(1);
    vs->control = hero;

    const char saved_foes = vs->prefs[PREF_FOES];
    const char saved_overlay = vs->prefs[PREF_OVERLAY];
    const char saved_score = vs->prefs[PREF_SCORE];
    vs->prefs[PREF_FOES] = PREF_FOES_OFF;
    vs->prefs[PREF_OVERLAY] = PREF_OVERLAY_OFF;
    vs->prefs[PREF_SCORE] = PREF_SCORE_OFF;
    trace_clear();
    new_score_panel(scr(), 1);
    EXPECT_TRUE(trace_contains("hud", "label=DIG IN ticks=120"))
        << "the cellar's marker is the hero's countdown";
    marker->set_lifetime(0);
    trace_clear();
    new_score_panel(scr(), 1);
    EXPECT_FALSE(trace_contains("hud", "label=DIG IN")) << "a spent marker shows nothing";
    vs->prefs[PREF_FOES] = saved_foes;
    vs->prefs[PREF_OVERLAY] = saved_overlay;
    vs->prefs[PREF_SCORE] = saved_score;
}

// A level nobody has entered shows frozen in the stack (ruling 4), seen from
// a level that runs. The pane's hero stands in the entry level and holds the
// look-up key; a foe stands in the level above, which sleeps. The mission
// runs 30 ticks between frames: the level above takes no turn, its foe does
// not move and frame after frame looks the same. The control is the same
// scene with that level woken (a wake asked for, applied at the end of the
// next tick): its foe walks, and the frames differ. Moving the sleeping
// foe by hand also changes the frame, so the frames do show it.
// Break: viewscreen::redraw asking for the wake of each level it draws (the
// level above wakes at the end of the first tick after a frame); a sleeping
// level's walkers taking their turn when the mission runs.
TEST_F(RenderEffects, a_sleeping_level_seen_from_a_level_that_runs_stays_as_it_stands)
{
    EffectsCfgGuard guard;
    all_effects_off();
    constexpr int kTicksBetweenFrames = 30;
    const std::vector<StoryFrame> frames = run_stories(
        StoryBuild{}, 2, tile(PIX_GRASS1),
        [](Stories& s, viewscreen* vs, std::vector<StoryFrame>& out) {
            s.fill(1, tile(PIX_COBBLE_1));
            walker* const hero = s.add(0, Order::Living, FAMILY_SOLDIER, 160, 120);
            ASSERT_NE(nullptr, hero);
            hero->set_team_num(0);
            hero->set_act_type(ACT_CONTROL);
            walker* const foe = s.add(1, Order::Living, FAMILY_SOLDIER, 200, 100);
            ASSERT_NE(nullptr, foe);
            foe->set_team_num(1);
            foe->set_act_type(ACT_RANDOM);
            vs->control = hero;
            GameWorld& entry = s.level(0);
            GameWorld& above = s.level(1);
            const auto run = [&entry](int ticks) {
                for (int i = 0; i < ticks; ++i)
                    entry.tick();
            };
            KeyBindingGuard bind(0, KEY_LOOKUP, KEYCODE_v);
            SessionKeyStateGuard keystates;
            keystates.set(SDLK_V, true);

            run(1);
            ASSERT_FALSE(og::mission::is_awake(above)) << "nobody has entered the level above";
            for (int step = 0; step < 3; ++step)
            {
                out.push_back(story_frame(vs));
                run(kTicksBetweenFrames);
            }
            EXPECT_FALSE(og::mission::is_awake(above)) << "drawing and running wake nothing";
            EXPECT_EQ(0u, above.level_tick_count()) << "the level above took no turn";
            EXPECT_EQ(200, foe->xpos()) << "its foe stands where it was put";
            EXPECT_EQ(100, foe->ypos());

            s.place(foe, 240, 140);
            out.push_back(story_frame(vs));
            s.place(foe, 200, 100);

            og::mission::request_wake(above);
            run(1);
            ASSERT_TRUE(og::mission::is_awake(above)) << "the control: the level above woken";
            for (int step = 0; step < 3; ++step)
            {
                out.push_back(story_frame(vs));
                run(kTicksBetweenFrames);
            }
            EXPECT_EQ(static_cast<std::uint32_t>(3 * kTicksBetweenFrames), above.level_tick_count())
                << "awake, the level runs with the mission";
            EXPECT_FALSE(foe->xpos() == 200 && foe->ypos() == 100) << "its foe walks";
        });
    ASSERT_EQ(7u, frames.size());
    EXPECT_EQ(0, frames[0].camera_floor);
    EXPECT_TRUE(rects_equal(frames[0].pixels, frames[1].pixels))
        << "30 ticks later the sleeping level looks the same";
    EXPECT_TRUE(rects_equal(frames[0].pixels, frames[2].pixels));
    EXPECT_FALSE(rects_equal(frames[2].pixels, frames[3].pixels))
        << "the frames show the sleeping level's foe";
    EXPECT_TRUE(rects_equal(frames[0].pixels, frames[4].pixels))
        << "woken, the level is drawn as it stood until it runs";
    EXPECT_FALSE(rects_equal(frames[4].pixels, frames[6].pixels))
        << "the woken level's foe walks between the frames";
}
