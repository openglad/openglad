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

#include <openglad/interface/screen.h>
#include <openglad/interface/render/pal32.h>
#include <openglad/interface/render/pixien.h>
#include <openglad/interface/render/view.h>
#include <openglad/interface/render/radar.h>
#include <openglad/core/constants.h>
#include <openglad/core/decordefs.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/families/family_registries.h>
#include <openglad/gameplay/families/generator_family_descriptor.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/interface/render/walker_draw.h>
#include <openglad/interface/input.h>
#include <openglad/interface/native_input.h>
#include <openglad/core/util.h>
#include <openglad/resources/io_common.h>
#include <openglad/interface/render/text.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/level_selection.h>
#include <openglad/interface/ui/level_picker.h>
#include <span>
#include <openglad/interface/ui/campaign_picker.h>
#include <openglad/resources/gparser.h>
#include <openglad/interface/ui/level_editor_state.h>
#include <openglad/interface/ui/menu_screen_spec.h>
#include <openglad/interface/session_state.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>

static inline LevelEditorState& eds() { return *og::runtime::current_session->editor_; }

// scroll_amount is now a macro via input.h → current_session->scroll_amount_

void quit(Sint32 arg1);

/* Changelog
 * 	8/8/02: Zardus: added scrolling-by-minimap
 * 		Zardus: added scrolling-by-keyboard
 */

inline constexpr Sint32 OK = 4; //this function was successful, continue normal operation

#include <string>
#include <vector>
#include <cstdlib>
#define MINIMUM_TIME 0


inline constexpr Sint32 S_LEFT = 1;
inline constexpr Sint32 S_RIGHT = 245;
inline constexpr Sint32 S_UP = 1;
inline constexpr Sint32 S_DOWN = 188;

inline constexpr Sint32 SCROLLSIZE = 8;

#define NUM_BACKGROUNDS PIX_MAX

#define PIX_LEFT   (S_RIGHT+18)
#define PIX_TOP    (S_UP+79)
#define PIX_OVER   4
//#define PIX_DOWN   ((PIX_MAX/PIX_OVER)+1)
#define PIX_DOWN   4
#define PIX_RIGHT  (PIX_LEFT+(PIX_OVER*GRID_SIZE))
#define PIX_BOTTOM (PIX_TOP+(PIX_DOWN*GRID_SIZE))

#define L_D(x) ((S_UP+7)+8*x)
#define L_W(x) (x*8 + 9)
#define L_H(x) (x*8)


int toInt(const std::string& s);

bool yes_or_no_prompt(const char* title, const char* message, bool default_value);
void popup_dialog(const char* title, const char* message);
void timed_dialog(const char* message, float delay_seconds = 3.0f);

enum class Mode { Terrain, Object, Select };

void set_screen_pos(screen *scr, Sint32 x, Sint32 y);
walker * some_hit(Sint32 x, Sint32 y, walker  *ob, GameWorld& level);
Sint32 get_random_matching_tile(Sint32 whatback);

class EditorTerrainBrush;
class EditorObjectBrush;
void info_box(walker  *target, screen * scr);
void set_name(walker  *target, screen * scr);

// myscreen and theprefs are now macros defined in base.h / view.h
// Zardus: our prefs object from view.cpp

//buffers: PORT: changed start_time to start_time_s to avoid conflict with input.cpp
// eds().scenpalette, eds().redraw, eds().campaignchanged, eds().levelchanged, eds().cyclemode, start_time_s
// moved into LevelEditorState (per-session via eds())

class Rect
{
public:
    
    int x, y;
    unsigned int w, h;
    
	Rect();
	Rect(int x_, int y_, unsigned int w_, unsigned int h_);
	    
	bool contains(int px, int py) const;
};

Rect::Rect()
    : x(0), y(0), w(0), h(0)
{}

Rect::Rect(int x_, int y_, unsigned int w_, unsigned int h_)
    : x(x_), y(y_), w(w_), h(h_)
{}

bool Rect::contains(int px, int py) const
{
    return (this->x <= px && px < int(static_cast<unsigned int>(this->x) + w) && this->y <= py && py < int(static_cast<unsigned int>(this->y) + h));
}

class Rectf
{
public:
    
    float x, y;
    float w, h;
    
	Rectf();
	Rectf(float x_, float y_, float w_, float h_);
	    
	bool contains(float X, float Y) const;
};

Rectf::Rectf()
    : x(0), y(0), w(0), h(0)
{}

Rectf::Rectf(float x_, float y_, float w_, float h_)
    : x(x_), y(y_), w(w_), h(h_)
{}

bool Rectf::contains(float X, float Y) const
{
    if(w >= 0.0f && h >= 0.0f)
        return (x <= X && x + w >= X && y <= Y && y + h >= Y);
    if(w < 0.0f && h < 0.0f)
        return (x + w <= X && x >= X && y + h <= Y && y >= Y);
    if(w < 0.0f)
        return (x + w <= X && x >= X && y <= Y && y + h >= Y);
    // else h < 0.0f
    return (x <= X && x + w >= X && y + h <= Y && y >= Y);
}

static constexpr std::array<Sint32, 116> kDefaultBackgrounds = {
                         PIX_GRASS1, PIX_GRASS2, PIX_GRASS_DARK_1, PIX_GRASS_DARK_2,
                         //PIX_GRASS_DARK_B1, PIX_GRASS_DARK_BR, PIX_GRASS_DARK_R1, PIX_GRASS_DARK_R2,
                         PIX_BOULDER_1, PIX_GRASS_DARK_LL, PIX_GRASS_DARK_UR, PIX_GRASS_RUBBLE,

                         PIX_GRASS_LIGHT_LEFT_TOP, PIX_GRASS_LIGHT_1,
                         PIX_GRASS_LIGHT_RIGHT_TOP, PIX_WATER1,

                         PIX_WATERGRASS_U, PIX_WATERGRASS_D,
                         PIX_WATERGRASS_L, PIX_WATERGRASS_R,

                         PIX_DIRTGRASS_UR1, PIX_DIRT_1, PIX_DIRT_1, PIX_DIRTGRASS_LL1,
                         PIX_DIRTGRASS_LR1, PIX_DIRT_DARK_1, PIX_DIRT_DARK_1, PIX_DIRTGRASS_UL1,

                         PIX_DIRTGRASS_DARK_UR1, PIX_DIRTGRASS_DARK_LL1,
                         PIX_DIRTGRASS_DARK_LR1, PIX_DIRTGRASS_DARK_UL1,

                         PIX_JAGGED_GROUND_1, PIX_JAGGED_GROUND_2,
                         PIX_JAGGED_GROUND_3, PIX_JAGGED_GROUND_4,

                         PIX_PATH_1, PIX_PATH_2, PIX_PATH_3, PIX_PATH_4,
                         PIX_COBBLE_1, PIX_COBBLE_2, PIX_COBBLE_3, PIX_COBBLE_4,

                         //PIX_WALL2, PIX_WALL3, PIX_WALL4, PIX_WALL5,

                         PIX_WALL4, PIX_WALL_ARROW_GRASS,
                         PIX_WALL_ARROW_FLOOR, PIX_WALL_ARROW_GRASS_DARK,

                         PIX_WALL2, PIX_WALL3, PIX_H_WALL1, PIX_WALL_LL,

                         PIX_WALLSIDE_L, PIX_WALLSIDE_C, PIX_WALLSIDE_R, PIX_WALLSIDE1,

                         PIX_WALLSIDE_CRACK_C1, PIX_WALLSIDE_CRACK_C1,
                         PIX_TORCH1, PIX_VOID1,

                         //PIX_VOID1, PIX_FLOOR1, PIX_VOID1, PIX_VOID1,

                         PIX_CARPET_SMALL_TINY, PIX_CARPET_M2, PIX_PAVEMENT1, PIX_FLOOR1,

                         //PIX_PAVEMENT1, PIX_PAVEMENT2, PIX_PAVEMENT3, PIX_PAVEMENT3,
                         PIX_FLOOR_PAVEL, PIX_FLOOR_PAVEU, PIX_FLOOR_PAVED, PIX_FLOOR_PAVED,

                         PIX_WALL_LL,
                         PIX_WALLTOP_H,
                         PIX_PAVESTEPS1,
                         PIX_BRAZIER1,

                         PIX_PAVESTEPS2L, PIX_PAVESTEPS2, PIX_PAVESTEPS2R, PIX_PAVESTEPS1,
                         //PIX_TORCH1, PIX_TORCH2, PIX_TORCH3, PIX_TORCH3,

                         PIX_COLUMN1, PIX_COLUMN2, PIX_COLUMN2, PIX_COLUMN2,

                         PIX_TREE_T1, PIX_TREE_T1, PIX_TREE_T1, PIX_TREE_T1,
                         PIX_TREE_ML, PIX_TREE_M1, PIX_TREE_MT, PIX_TREE_MR,
                         PIX_TREE_B1, PIX_TREE_B1, PIX_TREE_B1, PIX_TREE_B1,

                         PIX_CLIFF_BACK_L, PIX_CLIFF_BACK_1, PIX_CLIFF_BACK_2, PIX_CLIFF_BACK_R,
                         PIX_CLIFF_LEFT, PIX_CLIFF_BOTTOM, PIX_CLIFF_TOP, PIX_CLIFF_RIGHT,
                         PIX_CLIFF_LEFT, PIX_CLIFF_TOP_L, PIX_CLIFF_TOP_R, PIX_CLIFF_RIGHT,

                         // Stack tiles: air, glass, drop blocks and stairs (paint on the edited level).
                         PIX_AIR, PIX_GLASS, PIX_DROPBLOCK_UP, PIX_DROPBLOCK_RIGHT,
                         PIX_DROPBLOCK_DOWN, PIX_DROPBLOCK_LEFT, PIX_ZSTAIR_UP, PIX_ZSTAIR_DOWN,

                         // Westlands terrain.
                         PIX_SNOW1, PIX_SNOW2, PIX_LAVA1, PIX_LAVA2,
                         PIX_MARSH1, PIX_MARSH2, PIX_ASH1, PIX_ASH2,
                     };
static inline auto& backgrounds()
{
    return eds().backgrounds;
}

// Short on-tile labels for the decor picker pane: the eraser entry (which
// has no art by definition) always shows its label; other entries draw the
// real cutout sprite over a PIX_GRASS1 base and fall back to the label only
// when the decor art is unavailable (headless-ish setups).
static const char* decor_short_label(Sint32 id)
{
    static constexpr std::array<const char*, DECOR_MAX> kLabels = {
        "DEL",                      // DECOR_NONE — the eraser
        "TR1", "TR2", "TR3",        // torches
        "BRZ",                      // brazier
        "BO1", "BO2", "BO3", "BO4", // boulders
        "PEB",                      // pebbles
        "CLB", "CLT",               // column bottom / top
        "SHR",                      // shrub
        "BON",                      // bones
    };
    if (id < 0 || id >= static_cast<Sint32>(kLabels.size()))
        return "?";
    return kLabels[static_cast<std::size_t>(id)];
}

static inline auto& object_pane()
{
    return eds().object_pane;
}

// eds().rowsdown and eds().maxrows moved into LevelEditorState (per-session via eds())

bool save_level_and_map(screen* ascreen);
bool does_campaign_exist(const std::string& campaign_id);
bool create_new_campaign(const std::string& campaign_id);

bool prompt_for_string_block(const std::string& message, std::list<std::string>& result);
bool prompt_for_string(const std::string& message, std::string& result);

#ifdef TESTING
void level_editor_testing_prompt_queue_clear();
void level_editor_testing_prompt_queue_push(const char* s);
void picker_testing_yes_or_no_queue_push(bool value);
#endif


class SimpleButton
{
public:
    Rect area;
    std::string label;
    bool remove_border;
    bool draw_top_separator;
    unsigned char base_color;
    unsigned char high_color;
    unsigned char shadow_color;
    unsigned char text_color;
    bool centered;
    
    SimpleButton(const std::string& label_, int x_, int y_, unsigned int w_, unsigned int h_, bool remove_border_ = false, bool draw_top_separator_ = false);
	    
    void draw(screen* s);
    bool contains(int x, int y) const;
    
    void set_colors_normal();
    void set_colors_enabled();
    void set_colors_disabled();
    void set_colors_active();
};


SimpleButton::SimpleButton(const std::string& label_, int x_, int y_, unsigned int w_, unsigned int h_, bool remove_border_, bool draw_top_separator_)
    : label(label_), remove_border(remove_border_), draw_top_separator(draw_top_separator_), centered(false)
{
    set_colors_normal();
	    
    area.x = x_;
    area.y = y_;
    area.w = w_;
    area.h = h_;
}

void SimpleButton::draw(screen* s)
{
    s->draw_button_colored(area.x, area.y, static_cast<Sint32>(static_cast<unsigned int>(area.x) + area.w - 1), static_cast<Sint32>(static_cast<unsigned int>(area.y) + area.h - 1), !remove_border, base_color, high_color, shadow_color);
    if(remove_border && draw_top_separator)
        s->hor_line(area.x, area.y, static_cast<Sint32>(area.w), shadow_color);
	    
    text& mytext = s->text_normal;
	    
    if(centered)
        mytext.write_xy(static_cast<Sint32>(static_cast<unsigned int>(area.x) + area.w/2 - static_cast<unsigned int>(3*static_cast<Sint32>(label.size()))), static_cast<Sint32>(static_cast<unsigned int>(area.y) + area.h/2 - 2), label.c_str(), static_cast<unsigned char>(text_color), 1);
    else
        mytext.write_xy(area.x + 2, static_cast<Sint32>(static_cast<unsigned int>(area.y) + area.h/2 - 2), label.c_str(), static_cast<unsigned char>(text_color), 1);
}

bool SimpleButton::contains(int x, int y) const
{
    const int max_x = area.x + static_cast<int>(area.w);
    const int max_y = area.y + static_cast<int>(area.h);
    return (area.x <= x && x < max_x
            && area.y <= y && y < max_y);
}

void SimpleButton::set_colors_normal()
{
    text_color = static_cast<unsigned char>(DARK_BLUE);
    base_color = 13;
    high_color = 14;
    shadow_color = 12;
}

void SimpleButton::set_colors_enabled()
{
    text_color = 80;
    base_color = 64;
    high_color = 72;
    shadow_color = 74;
}

void SimpleButton::set_colors_disabled()
{
    text_color = 3;
    base_color = 10;
    high_color = 12;
    shadow_color = 14;
}

void SimpleButton::set_colors_active()
{
    text_color = static_cast<unsigned char>(WHITE);
    base_color = static_cast<unsigned char>(ORANGE_START);
    high_color = static_cast<unsigned char>(ORANGE_START + 3);
    shadow_color = static_cast<unsigned char>(ORANGE_START + 5);
}







class EditorTerrainBrush
{
public:

    Sint32 terrain;
    // Decor id (core/decordefs.h) painted when eds().decor_mode is on.
    // DECOR_NONE is the eraser.
    Sint32 decor;
    bool use_smoothing;
    bool picking;

    EditorTerrainBrush()
        : terrain(PIX_GRASS1), decor(DECOR_TORCH1), use_smoothing(true), picking(false)
    {}
};

class EditorObjectBrush
{
public:
    
    bool snap_to_grid;
    Order order;
    Sint32 family;
    // Signed and wide enough to hold every team byte a walker can carry.
    // walker::team_num() is an unsigned char, so a `char` member turned any
    // value above 127 negative, and the team cycling below (`> 0` /
    // `< MAX_TEAM`) then walked the brush out of the legal range instead of
    // wrapping inside it. Editor-only state: the .fss record stores the team
    // as a single byte written from walker::team_num(), never from here.
    Sint32 team;
    Sint32 level;
    Sint32 spawn_delay;  // authored wave delay (sim ticks) for placed Livings/Generators
    bool picking;

    EditorObjectBrush()
        : snap_to_grid(true), order(Order::Living), family(0), team(1), level(1), spawn_delay(0), picking(false)
    {}
    
    void set(walker* target)
    {
        if(target == nullptr)
        {
            order = Order::Living;
            family = 0;
            team = 1;
            level = 1;
        }
        else
        {
            order = target->query_order();
            family = target->family();
            // 0..MAX_TEAM is the only range the editor can author or display,
            // and it is the same range the scenario loader enforces
            // (sanitize_loaded_team_num clamps a higher byte to team 0), so a
            // picked object outside it hands the brush team 0 rather than a
            // value the team buttons cannot cycle. Legal teams are unchanged.
            const Sint32 picked_team = static_cast<Sint32>(target->team_num());
            team = (picked_team > MAX_TEAM) ? 0 : picked_team;
            level = target->stats()->level();
        }
    }
};

class SelectionInfo
{
public:
    bool valid;
    std::string name;
    short x, y;
    unsigned short w, h;
    Order order;
    Sint32 family;
    Sint32 level;
    walker* target;


    SelectionInfo()
        : valid(false), x(0), y(0), w(GRID_SIZE), h(GRID_SIZE), order(Order::Living), family(FAMILY_SOLDIER), level(1), target(nullptr)
    {}
    SelectionInfo(walker* target_)
        : valid(false), x(0), y(0), w(GRID_SIZE), h(GRID_SIZE), order(Order::Living), family(FAMILY_SOLDIER), level(1), target(target_)
    {
        set(target_);
    }
    
    void clear()
    {
        valid = false;
        name.clear();
        x = 0;
        y = 0;
        w = GRID_SIZE;
        h = GRID_SIZE;
        order = Order::Living;
        family = FAMILY_SOLDIER;
        level = 1;
    }
    void set(walker* target_)
    {
        if(target_ == nullptr)
            clear();
        else
        {
            valid = true;
            name = target_->stats()->name;
            x = target_->xpos();
            y = target_->ypos();
            w = static_cast<unsigned short>(target_->sizex());
            h = static_cast<unsigned short>(target_->sizey());
            order = target_->query_order();
            family = target_->family();
            level = target_->stats()->level();
            this->target = target_;
        }
    }
    
    walker* get_object(GameWorld* edited)
    {
        if(!valid || target == nullptr)
            return nullptr;
        // `target` is a raw pointer and the walker may have been destroyed
        // since the selection was made (clear-objects, delete button, a
        // level taken out). Hand it out only while it is still a member of
        // the level's lists; otherwise invalidate the selection instead of
        // returning a dangling walker (ASan: heap-use-after-free in
        // display_panel via the AI/Delay info lines).
        if(edited != nullptr)
        {
            auto& lvl_world = *edited;
            auto alive = [&](const auto& list)
            {
                for(const auto& up : list)
                {
                    if(up.get() == target)
                        return true;
                }
                return false;
            };
            if(!alive(lvl_world.oblist) && !alive(lvl_world.fxlist) &&
               !alive(lvl_world.weaplist))
            {
                clear();
                target = nullptr;
                return nullptr;
            }
        }
        return target;
    }
};

std::string get_editor_family_label(Order order, Sint32 family, std::span<const std::string> livings, const char* treasures[], const char* weapons[]);
std::string get_editor_level_label(Order order, Sint32 family, Sint32 level);
const char* editor_ai_policy_label(char act_type, bool hold_post);
bool editor_order_supports_spawn_delay(Order order);
std::string format_editor_spawn_delay_label(int ticks);

// The view shows the level being edited for the scope (the editor's draw and
// its minimap refreshes): viewscreen::shown_level answers that level, whose
// stack the view draws, and the authoring view keeps play's effects out of
// the picture.
class EditedLevelView
{
public:
    EditedLevelView(viewscreen* view, int level_index) : view_(view)
    {
        if (view_ == nullptr)
            return;
        saved_level_ = view_->editor_level_;
        saved_authoring_ = view_->editor_authoring_view_;
        view_->editor_level_ = level_index;
        view_->editor_authoring_view_ = true;
    }
    ~EditedLevelView()
    {
        if (view_ == nullptr)
            return;
        view_->editor_level_ = saved_level_;
        view_->editor_authoring_view_ = saved_authoring_;
    }
    EditedLevelView(const EditedLevelView&) = delete;
    EditedLevelView& operator=(const EditedLevelView&) = delete;

private:
    viewscreen* view_;
    int saved_level_ = -1;
    bool saved_authoring_ = false;
};

class LevelEditorData
{
public:
    std::unique_ptr<CampaignData> campaign;
    std::unique_ptr<LevelRuntimeData> level;
    
	Mode mode;
    EditorTerrainBrush terrain_brush;
    EditorObjectBrush object_brush;
    std::vector<SelectionInfo> selection;
    bool rect_selecting;
    Rectf selection_rect;
    bool dragging;
    
	radar myradar;
	
	Uint16 menu_button_height;
	
	std::set<SimpleButton*> menu_buttons;
	// The active menu buttons
	std::list<std::pair<SimpleButton*, std::set<SimpleButton*> > > current_menu;
	// The mode-specific buttons
	std::set<SimpleButton*> mode_buttons;
	
	// Menu buttons
	
	// File menu
	SimpleButton fileButton, fileCampaignButton, fileLevelButton, fileQuitButton;
	
	// File > Campaign submenu
	SimpleButton fileCampaignNewButton, fileCampaignLoadButton, fileCampaignSaveButton, fileCampaignSaveAsButton;
	
	// File > Level submenu
	SimpleButton fileLevelNewButton, fileLevelLoadButton, fileLevelSaveButton, fileLevelSaveAsButton;
	
	// Campaign menu
	SimpleButton campaignButton, campaignInfoButton, campaignProfileButton, campaignDetailsButton, campaignValidateButton;
	
	// Campaign > Profile submenu
	SimpleButton campaignProfileTitleButton, campaignProfileDescriptionButton, campaignProfileIconButton, campaignProfileAuthorsButton, campaignProfileContributorsButton;
	
	// Campaign > Details submenu
	SimpleButton campaignDetailsVersionButton, campaignDetailsSuggestedPowerButton, campaignDetailsFirstLevelButton;
	
	// Level menu
	SimpleButton levelButton, levelInfoButton, levelProfileButton, levelDetailsButton, levelGoalsButton, levelResmoothButton, levelDeleteTerrainButton, levelDeleteObjectsButton;
	
	// Level > Profile submenu
	SimpleButton levelProfileTitleButton, levelProfileDescriptionButton;
	
	// Level > Details submenu
	SimpleButton levelDetailsMapSizeButton, levelDetailsParValueButton, levelDetailsTimeLimitButton;
	
	// Level > Goals submenu
	SimpleButton levelGoalsEnemiesButton, levelGoalsGeneratorsButton, levelGoalsNPCsButton;
	
	// Edit menu
	SimpleButton modeButton, modeTerrainButton, modeObjectButton, modeSelectButton;
	
	// On-screen buttons
	SimpleButton pickerButton;
	SimpleButton gridSnapButton;
	SimpleButton terrainSmoothButton;
	SimpleButton decorButton;
	
	SimpleButton setNameButton;
	SimpleButton prevTeamButton, nextTeamButton;
	SimpleButton prevLevelButton, nextLevelButton;
	SimpleButton prevClassButton, nextClassButton;
	SimpleButton facingButton;
	SimpleButton aiButton;
	SimpleButton delayButton;

	SimpleButton deleteButton;
    
    
    LevelEditorData();
    ~LevelEditorData();

    // Self-referential: menu_buttons et al. store raw pointers to SimpleButton
    // members of this same object, so copying/moving would dangle them.
    LevelEditorData(const LevelEditorData&) = delete;
    LevelEditorData& operator=(const LevelEditorData&) = delete;
    LevelEditorData(LevelEditorData&&) = delete;
    LevelEditorData& operator=(LevelEditorData&&) = delete;

    bool loadCampaign(const std::string& id);
    bool reloadCampaign();
    
    // Opens level `id` and its mission with the lenient loader: a broken
    // link is dropped and the user told which. The entry level is edited.
    bool loadLevel(int id);
    bool reloadLevel();
    void warn_if_generated();

    // The file metadata of every level of the mission but the entry (whose
    // metadata is the LevelRuntimeData's own): level i's at [i - 1].
    std::vector<og::data::LevelFileMetadata> member_metadata;
    // The levels taken out of the mission since it was opened or last saved,
    // by number and grid name: the next save deletes their files.
    std::vector<std::pair<int, std::string>> removed_levels;
    // The level opened is an interior level, and the links of its stack to
    // levels outside what it reaches (its own entry level) were dropped:
    // saving it cuts them in its files, so Save asks first.
    bool saving_cuts_links = false;
    // The campaign package the mission was opened from or last saved into.
    // File > Campaign > Load without its first level keeps the mission open
    // in another campaign: Save then copies it in, as Save As does.
    std::string mission_package;

    // The level being edited (eds().current_level, its mission index), the
    // entry level when that index names none.
    GameWorld& edited_level();
    // The description the edited level is saved with.
    std::list<std::string>& edited_description();
    // Edit `target`, a level of the mission (PageUp / PageDown).
    void go_to_level(GameWorld& target);
    // Ctrl+PageUp on the top level: a new interior level above it, the same
    // size, all air, numbered free_interior_level_number, linked both ways
    // with offset 0. False (and a message) when the mission is full or no
    // number is free.
    bool add_level_above();
    // Ctrl+PageDown: takes the top level of the edited level's stack out of
    // the mission, its objects with it; its files go at the next save. False
    // when the top is the entry level (it stays).
    bool remove_top_level();
    // Every level number in use: the package's (interior levels included),
    // the mission's, and those of the levels taken out and not yet deleted.
    std::set<int> taken_level_numbers();
    // Gives each level of the mission named in `numbers` its new number and
    // rewrites the stack links and exit pads of the mission that name it.
    void renumber_levels(const std::map<int, int>& numbers);
    // Deletes the files of the levels taken out from the unpacked package,
    // then writes every level of the mission into it under the grid name of
    // its number.
    bool write_mission();

    // Latch for warn_if_generated: the (campaign id, level id) already
    // warned about this editor visit (-1 = none). One popup per generated
    // level per campaign per visit; level_editor() resets it on entry.
    int generated_warned_level = -1;
    std::string generated_warned_campaign;

    bool saveCampaignAs(const std::string& id);
    bool saveCampaign();
    
    bool saveLevelAs(int id);
    bool saveLevel();
    // Both level saves: write the level into the mounted campaign's package
    // (mutate_packaged_campaign), then remount it.
    bool save_into_mounted_campaign();
    // The minimap's terrain, baked again for the level being edited (start:
    // its size and place too).
    void refresh_minimap();
    void restart_minimap();
    
    void draw(screen* s);
    Sint32 display_panel(screen* s);
    
    bool mouse_on_menus(int mx, int my);
    void update_menu_buttons();
    void reset_mode_buttons();
    void activate_mode_button(SimpleButton* button);
    
    void clear_terrain();
    void resmooth_terrain();
    void mouse_down(int mx, int my);
    void mouse_motion(int mx, int my, int dx, int dy);
    void mouse_up(int mx, int my, int old_mx, int old_my, bool& done);
    void pick_by_mouse(int mx, int my);
    
    bool is_in_grid(int x, int y);
    unsigned char get_terrain(int x, int y);
    void set_terrain(int x, int y, unsigned char terrain);
    unsigned char get_decor(int x, int y);
    bool set_decor(int x, int y, unsigned char decor_id);
    void drop_mismatched_decor_planes();
    walker* get_object(int x, int y);
};

bool are_objects_outside_area(const GameWorld& level, int x, int y, int w, int h);
std::optional<int> free_interior_level_number(int entry, const std::set<int>& taken);
enum class EventType;
EventType handle_basic_editor_event(const void* native_event);

#ifdef TESTING
// The editor's LevelEditorData is a function-local static with its own
// LevelRuntimeData (and therefore its own GameWorld), so a test driving the
// real event loop has no other handle on the level it just edited. Published
// only under TESTING, and only safe to read after level_editor() returns.
static LevelEditorData* g_level_editor_testing_data = nullptr;
#endif

#define DEFAULT_EDITOR_MENU_BUTTON_HEIGHT 20

#define OVERSCAN_PADDING 0

LevelEditorData::LevelEditorData()
    : campaign(std::make_unique<CampaignData>("gladiator")), level(std::make_unique<LevelRuntimeData>(1, false, &sdl_level_data_hooks())), mode(Mode::Terrain), rect_selecting(false), dragging(false), myradar(og::runtime::current_session->myscreen_->viewob[0].get(), og::runtime::current_session->myscreen_, 0)
    , menu_button_height(DEFAULT_EDITOR_MENU_BUTTON_HEIGHT)
    
	, fileButton("File", OVERSCAN_PADDING, 0, 30, menu_button_height)
	, fileCampaignButton("Campaign >", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(fileButton.area.y) + fileButton.area.h), 65, menu_button_height, true)
	, fileLevelButton("Level >", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(fileCampaignButton.area.y) + fileCampaignButton.area.h), 65, menu_button_height, true, true)
	, fileQuitButton("Exit", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(fileLevelButton.area.y) + fileLevelButton.area.h), 65, menu_button_height, true, true)
	
	//, fileCampaignNewButton("New", fileCampaignImportButton.area.x, fileCampaignShareButton.area.y + fileCampaignShareButton.area.h, 65, menu_button_height, true, true)
	, fileCampaignNewButton("New", static_cast<int>(static_cast<unsigned int>(fileCampaignButton.area.x) + fileCampaignButton.area.w), fileCampaignButton.area.y, 65, menu_button_height, true)
	, fileCampaignLoadButton("Load...", fileCampaignNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileCampaignNewButton.area.y) + fileCampaignNewButton.area.h), 65, menu_button_height, true, true)
	, fileCampaignSaveButton("Save", fileCampaignNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileCampaignLoadButton.area.y) + fileCampaignLoadButton.area.h), 65, menu_button_height, true, true)
	, fileCampaignSaveAsButton("Save As...", fileCampaignNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileCampaignSaveButton.area.y) + fileCampaignSaveButton.area.h), 65, menu_button_height, true, true)
	
	, fileLevelNewButton("New", static_cast<int>(static_cast<unsigned int>(fileLevelButton.area.x) + fileLevelButton.area.w), fileLevelButton.area.y, 65, menu_button_height, true)
	, fileLevelLoadButton("Load...", fileLevelNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileLevelNewButton.area.y) + fileLevelNewButton.area.h), 65, menu_button_height, true, true)
	, fileLevelSaveButton("Save", fileLevelNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileLevelLoadButton.area.y) + fileLevelLoadButton.area.h), 65, menu_button_height, true, true)
	, fileLevelSaveAsButton("Save As...", fileLevelNewButton.area.x, static_cast<int>(static_cast<unsigned int>(fileLevelSaveButton.area.y) + fileLevelSaveButton.area.h), 65, menu_button_height, true, true)
	
	, campaignButton("Campaign", static_cast<int>(static_cast<unsigned int>(fileButton.area.x) + fileButton.area.w), 0, 55, menu_button_height)
	, campaignInfoButton("Info...", campaignButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignButton.area.y) + campaignButton.area.h), 59, menu_button_height, true)
	, campaignProfileButton("Profile >", campaignButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignInfoButton.area.y) + campaignInfoButton.area.h), 59, menu_button_height, true, true)
	, campaignDetailsButton("Details >", campaignButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignProfileButton.area.y) + campaignProfileButton.area.h), 59, menu_button_height, true, true)
	, campaignValidateButton("Validate", campaignButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignDetailsButton.area.y) + campaignDetailsButton.area.h), 59, menu_button_height, true, true)
	
	, campaignProfileTitleButton("Title...", static_cast<int>(static_cast<unsigned int>(campaignProfileButton.area.x) + campaignProfileButton.area.w), campaignProfileButton.area.y, 95, menu_button_height, true)
	, campaignProfileDescriptionButton("Description...", campaignProfileTitleButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignProfileTitleButton.area.y) + campaignProfileTitleButton.area.h), 95, menu_button_height, true, true)
	, campaignProfileIconButton("Icon...", campaignProfileTitleButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignProfileDescriptionButton.area.y) + campaignProfileDescriptionButton.area.h), 95, menu_button_height, true, true)
	//, campaignProfileAuthorsButton("Authors...", campaignProfileTitleButton.area.x, campaignProfileIconButton.area.y + campaignProfileIconButton.area.h, 95, menu_button_height, true, true)
	, campaignProfileAuthorsButton("Authors...", campaignProfileTitleButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignProfileDescriptionButton.area.y) + campaignProfileDescriptionButton.area.h), 95, menu_button_height, true, true)
	, campaignProfileContributorsButton("Contributors...", campaignProfileTitleButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignProfileAuthorsButton.area.y) + campaignProfileAuthorsButton.area.h), 95, menu_button_height, true, true)
	
	, campaignDetailsVersionButton("Version...", static_cast<int>(static_cast<unsigned int>(campaignDetailsButton.area.x) + campaignDetailsButton.area.w), campaignDetailsButton.area.y, 113, menu_button_height, true)
	, campaignDetailsSuggestedPowerButton("Suggested power...", campaignDetailsVersionButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignDetailsVersionButton.area.y) + campaignDetailsVersionButton.area.h), 113, menu_button_height, true, true)
	, campaignDetailsFirstLevelButton("First level...", campaignDetailsVersionButton.area.x, static_cast<int>(static_cast<unsigned int>(campaignDetailsSuggestedPowerButton.area.y) + campaignDetailsSuggestedPowerButton.area.h), 113, menu_button_height, true, true)
	
	, levelButton("Level", static_cast<int>(static_cast<unsigned int>(campaignButton.area.x) + campaignButton.area.w), 0, 40, menu_button_height)
	, levelInfoButton("Info...", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelButton.area.y) + levelButton.area.h), 110, menu_button_height, true)
	, levelProfileButton("Profile >", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelInfoButton.area.y) + levelInfoButton.area.h), 110, menu_button_height, true, true)
	, levelDetailsButton("Details >", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelProfileButton.area.y) + levelProfileButton.area.h), 110, menu_button_height, true, true)
	, levelGoalsButton("Goals >", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelDetailsButton.area.y) + levelDetailsButton.area.h), 110, menu_button_height, true, true)
	, levelResmoothButton("Resmooth terrain", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelGoalsButton.area.y) + levelGoalsButton.area.h), 110, menu_button_height, true, true)
	, levelDeleteTerrainButton("Clear all terrain", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelResmoothButton.area.y) + levelResmoothButton.area.h), 110, menu_button_height, true, true)
	, levelDeleteObjectsButton("Clear all objects", levelButton.area.x, static_cast<int>(static_cast<unsigned int>(levelDeleteTerrainButton.area.y) + levelDeleteTerrainButton.area.h), 110, menu_button_height, true, true)
	
	, levelProfileTitleButton("Title...", static_cast<int>(static_cast<unsigned int>(levelProfileButton.area.x) + levelProfileButton.area.w), levelProfileButton.area.y, 95, menu_button_height, true)
	, levelProfileDescriptionButton("Description...", levelProfileTitleButton.area.x, static_cast<int>(static_cast<unsigned int>(levelProfileTitleButton.area.y) + levelProfileTitleButton.area.h), 95, menu_button_height, true, true)
	
	, levelDetailsMapSizeButton("Map size...", static_cast<int>(static_cast<unsigned int>(levelDetailsButton.area.x) + levelDetailsButton.area.w), levelDetailsButton.area.y, 95, menu_button_height, true)
	, levelDetailsParValueButton("Par value...", levelDetailsMapSizeButton.area.x, static_cast<int>(static_cast<unsigned int>(levelDetailsMapSizeButton.area.y) + levelDetailsMapSizeButton.area.h), 95, menu_button_height, true, true)
	, levelDetailsTimeLimitButton("Time limit...", levelDetailsParValueButton.area.x, static_cast<int>(static_cast<unsigned int>(levelDetailsParValueButton.area.y) + levelDetailsParValueButton.area.h), 95, menu_button_height, true, true)
	
	, levelGoalsEnemiesButton("Defeat enemies: On", static_cast<int>(static_cast<unsigned int>(levelGoalsButton.area.x) + levelGoalsButton.area.w - 2*OVERSCAN_PADDING), levelGoalsButton.area.y, 125, menu_button_height, true)
	, levelGoalsGeneratorsButton("Beat generators: Off", levelGoalsEnemiesButton.area.x, static_cast<int>(static_cast<unsigned int>(levelGoalsEnemiesButton.area.y) + levelGoalsEnemiesButton.area.h), 125, menu_button_height, true, true)
	, levelGoalsNPCsButton("Protect NPCs: Off", levelGoalsEnemiesButton.area.x, static_cast<int>(static_cast<unsigned int>(levelGoalsGeneratorsButton.area.y) + levelGoalsGeneratorsButton.area.h), 125, menu_button_height, true, true)
	
	, modeButton("Edit (Terrain)", static_cast<int>(static_cast<unsigned int>(levelButton.area.x) + levelButton.area.w), 0, 90, menu_button_height)
	, modeTerrainButton("Terrain Mode", modeButton.area.x, static_cast<int>(static_cast<unsigned int>(modeButton.area.y) + modeButton.area.h), 75, menu_button_height, true)
	, modeObjectButton("Object Mode", modeButton.area.x, static_cast<int>(static_cast<unsigned int>(modeTerrainButton.area.y) + modeTerrainButton.area.h), 75, menu_button_height, true, true)
	, modeSelectButton("Select Mode", modeButton.area.x, static_cast<int>(static_cast<unsigned int>(modeObjectButton.area.y) + modeObjectButton.area.h), 75, menu_button_height, true, true)
    
    , pickerButton("Pick", OVERSCAN_PADDING, 20, 27, 15)
    , gridSnapButton("Snap", static_cast<int>(static_cast<unsigned int>(pickerButton.area.x)+pickerButton.area.w+2), 20, 27, 15)
    , terrainSmoothButton("Smooth", static_cast<int>(static_cast<unsigned int>(pickerButton.area.x)+pickerButton.area.w+2), 20, 39, 15)  // Same place as gridSnapButton
    , decorButton("Decor", static_cast<int>(static_cast<unsigned int>(terrainSmoothButton.area.x)+terrainSmoothButton.area.w+2), 20, 35, 15)  // Terrain mode: toggle base/decor painting
    , setNameButton("Set Name", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(10+gridSnapButton.area.y)+gridSnapButton.area.h), 52, 15)
    , prevTeamButton("< Team", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(setNameButton.area.y)+setNameButton.area.h), 40, 15)
    , nextTeamButton("Team >", static_cast<int>(static_cast<unsigned int>(prevTeamButton.area.x) + prevTeamButton.area.w), prevTeamButton.area.y, 40, 15)
    , prevLevelButton("< Lvl", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(prevTeamButton.area.y)+prevTeamButton.area.h), 40, 15)
    , nextLevelButton("Lvl >", static_cast<int>(static_cast<unsigned int>(prevLevelButton.area.x) + prevLevelButton.area.w), prevLevelButton.area.y, 40, 15)
    , prevClassButton("< Class", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(prevLevelButton.area.y)+prevLevelButton.area.h), 48, 15)
    , nextClassButton("Class >", static_cast<int>(static_cast<unsigned int>(prevClassButton.area.x) + prevClassButton.area.w), prevClassButton.area.y, 48, 15)
    , facingButton("Facing >", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(prevClassButton.area.y)+prevClassButton.area.h), 52, 15)
    , aiButton("AI >", static_cast<int>(static_cast<unsigned int>(facingButton.area.x)+facingButton.area.w), facingButton.area.y, 30, 15)
    // Sits to the RIGHT of "AI >" on the same row so no existing button moves
    // (the select-panel rows below are addressed by fixed coordinates in the
    // editor interaction tests).
    , delayButton("Delay", static_cast<int>(static_cast<unsigned int>(aiButton.area.x)+aiButton.area.w), aiButton.area.y, 46, 15)
    , deleteButton("Delete", OVERSCAN_PADDING, static_cast<int>(static_cast<unsigned int>(10+facingButton.area.y)+facingButton.area.h), 40, 15)
{
	// Top menu
	menu_buttons.insert(&fileButton);
	menu_buttons.insert(&campaignButton);
	menu_buttons.insert(&levelButton);
	menu_buttons.insert(&modeButton);
	
    gridSnapButton.set_colors_enabled();
    terrainSmoothButton.set_colors_enabled();
    
}

LevelEditorData::~LevelEditorData()
{
}

bool LevelEditorData::loadCampaign(const std::string& id)
{
    // Load into a fresh object and adopt it only on success: a failed load
    // (no package, no campaign.yaml, or a YAML that parsed only part-way)
    // must not rename or half-overwrite the campaign the editor has open.
    auto loaded = std::make_unique<CampaignData>(id);
    if (!loaded->load())
        return false;
    campaign = std::move(loaded);
    return true;
}

bool LevelEditorData::reloadCampaign()
{
    return campaign->load();
}


// One warning per editor visit per (campaign, level): a scen carrying the
// SCEN_TYPE_GENERATED provenance mark is campaign-generator output, so
// hand edits are doomed to be overwritten on the next regeneration. Warn
// on open (warning only — saving stays allowed; the CI drift check is the
// enforcement).
void LevelEditorData::warn_if_generated()
{
    if (!level->generated || (generated_warned_level == level->world().id &&
                              generated_warned_campaign == campaign->id))
        return;
    generated_warned_level = level->world().id;
    generated_warned_campaign = campaign->id;
    popup_dialog("Generated Scenario",
                 "Generated scenario - edits will be overwritten by the "
                 "campaign generator. Port changes into the generator "
                 "(see the campaign's README.md).");
}

namespace {

const char* dropped_link_kind(og::data::MissionLinkKind kind)
{
    switch (kind)
    {
    case og::data::MissionLinkKind::Below:
        return "link below";
    case og::data::MissionLinkKind::Above:
        return "link above";
    default:
        return "pad";
    }
}

const char* dropped_link_reason(og::data::MissionLoadError why)
{
    switch (why)
    {
    case og::data::MissionLoadError::MissingLevel:
        return "missing level";
    case og::data::MissionLoadError::NotInterior:
        return "not an interior level";
    case og::data::MissionLoadError::LinkEndsDisagree:
        return "its ends disagree";
    default:
        return "the mission would hold more than 32 levels";
    }
}

// Why Save As cannot write the mission whose entry level is `root` under the
// number `id`, or nothing when it can: the number would not be the level's
// once written, or the copy would replace a level a mission needs.
std::string save_as_refusal(GameWorld& root, int id)
{
    // The band holds the levels made in memory from an old file: no file
    // has such a number, and a link to one is written as none.
    if (id >= kImportedInteriorLevelFirst && id <= kImportedInteriorLevelLast)
        return std::format("Level numbers {} to {} are kept for the levels of old files.",
                           kImportedInteriorLevelFirst, kImportedInteriorLevelLast);
    // The links of the other levels would name the copy's entry level, and a
    // link cannot hold a number above 32767.
    if (id > kMaxLinkedLevelNumber && og::mission::level_count(root) > 1)
        return std::format("A level joined to other levels needs a number from 1 to {}.",
                           kMaxLinkedLevelNumber);
    // The copy is written over the mission's own levels before they are
    // saved (the ones not yet on disk too).
    if (og::mission::level_by_id(root, id) != nullptr)
        return std::format("Level {} is a level of this mission.", id);
    // An interior level is the inside of whichever mission reaches it; the
    // copy would replace it with an entry level, and that mission would not
    // load any more.
    if (og::data::level_is_interior(id))
        return std::format("Level {} is an interior level of a mission.", id);
    return {};
}

} // namespace

bool LevelEditorData::loadLevel(int id)
{
    const int held = level->world().id;
    level->world().id = id;
    og::data::MissionLoadReport report;
    const bool result = level->load(og::data::MissionLoadMode::Lenient, &report);
    eds().current_level = 0; // edit the entry level after a load
    if (!result)
    {
        // A load that fails leaves the mission the editor holds as it was,
        // and under its own number: a save then writes that mission (and
        // deletes the levels taken out of it) where it came from.
        level->world().id = held;
    }
    else
    {
        member_metadata = std::move(report.member_metadata);
        removed_levels.clear();
        mission_package = get_mounted_campaign();
        // An interior level opened on its own: the links that lead back
        // into its mission name a level that is not interior.
        const bool opened_inside =
            (level->world().type & GameWorld::TYPE_INTERIOR) != 0;
        saving_cuts_links = false;
        std::string dropped;
        for (const og::data::DroppedMissionLink& link : report.dropped)
        {
            saving_cuts_links = saving_cuts_links ||
                (opened_inside && link.why == og::data::MissionLoadError::NotInterior);
            dropped += std::format("Level {}: {} to level {} dropped ({}).\n",
                                   link.level_id, dropped_link_kind(link.kind),
                                   link.target_id, dropped_link_reason(link.why));
        }
        if (!dropped.empty())
            popup_dialog("Links dropped", dropped.c_str());
        warn_if_generated();
    }
    update_menu_buttons();
    return result;
}

bool LevelEditorData::reloadLevel()
{
    return loadLevel(level->world().id);
}

GameWorld& LevelEditorData::edited_level()
{
    GameWorld* edited = og::mission::level_at(level->world(), eds().current_level);
    return (edited != nullptr) ? *edited : level->world();
}

std::list<std::string>& LevelEditorData::edited_description()
{
    const int index = og::mission::index_of(edited_level());
    return (index > 0) ? member_metadata[static_cast<std::size_t>(index - 1)].description
                       : level->description;
}

void LevelEditorData::go_to_level(GameWorld& target)
{
    eds().current_level = og::mission::index_of(target);
    TRACE("editor", "edit_level %d", eds().current_level);
    // A selection holds the objects of the level it was made in.
    selection.clear();
    rect_selecting = false;
    dragging = false;
    reset_mode_buttons();
    // The minimap shows the level now edited, at its size. Its own draw
    // bakes again only while the mission holds more than one level, and the
    // level it baked may be the one just taken out.
    restart_minimap();
    eds().redraw = 1;
}

std::optional<int> free_interior_level_number(int entry, const std::set<int>& taken)
{
    // A link holds the number in a short, and 32000-32015 are the band of
    // levels imported from old multi-floor files.
    const auto free = [&taken](int number) {
        return number > 0 && number < kImportedInteriorLevelFirst && !taken.contains(number);
    };
    // The shipped style first: 1000 + 10 * entry + k.
    for (int k = 1; k <= 9; ++k)
    {
        if (free(1000 + 10 * entry + k))
            return 1000 + 10 * entry + k;
    }
    for (int number = 1000; number < kImportedInteriorLevelFirst; ++number)
    {
        if (free(number))
            return number;
    }
    return std::nullopt;
}

std::set<int> LevelEditorData::taken_level_numbers()
{
    const std::vector<int> in_package = list_all_level_numbers();
    std::set<int> taken(in_package.begin(), in_package.end());
    for (const GameWorld* member : og::mission::levels(level->world()))
        taken.insert(member->id);
    for (const auto& removed : removed_levels)
        taken.insert(removed.first);
    return taken;
}

bool LevelEditorData::add_level_above()
{
    GameWorld& root = level->world();
    if (og::mission::level_count(root) >= og::mission::kMaxLevels)
    {
        popup_dialog("Add Level", "A mission holds at most 32 levels.");
        return false;
    }
    GameWorld& top = edited_level();
    // The level under the new one is named by the new one's link. A link
    // cannot hold a number above 32767, and an entry level numbered in the
    // import band could not keep its number once linked (the writer writes a
    // link to that band as no link).
    if (top.id > kMaxLinkedLevelNumber ||
        (&top == &root && top.id >= kImportedInteriorLevelFirst &&
         top.id <= kImportedInteriorLevelLast))
    {
        const std::string why = std::format(
            "Level {} cannot have a level above it: give it a number from 1 to {} "
            "outside {} to {} first (Save As).",
            top.id, kMaxLinkedLevelNumber, kImportedInteriorLevelFirst,
            kImportedInteriorLevelLast);
        popup_dialog("Add Level", why.c_str());
        return false;
    }
    const std::optional<int> number = free_interior_level_number(root.id, taken_level_numbers());
    if (!number)
    {
        popup_dialog("Add Level", "No level number is free.");
        return false;
    }
    auto fresh = std::make_unique<GameWorld>(static_cast<std::uint32_t>(*number));
    fresh->clear();
    const std::size_t cells =
        static_cast<std::size_t>(top.grid.w) * static_cast<std::size_t>(top.grid.h);
    auto* air = new unsigned char[cells];
    std::fill_n(air, cells, static_cast<unsigned char>(PIX_AIR));
    fresh->grid = PixieData(1, top.grid.w, top.grid.h, air);
    fresh->pixmaxx = top.grid.w * GRID_SIZE;
    fresh->pixmaxy = top.grid.h * GRID_SIZE;
    fresh->rebind_smoothers();
    fresh->id = *number;
    fresh->type = GameWorld::TYPE_INTERIOR;
    GameWorld* added = og::mission::make_root(root).add_level(std::move(fresh));
    top.above_link = GameWorld::StackLink{static_cast<short>(added->id), 0, 0};
    added->below_link = GameWorld::StackLink{static_cast<short>(top.id), 0, 0};
    og::data::LevelFileMetadata metadata;
    metadata.grid_file = og::data::level_grid_name(added->id);
    member_metadata.push_back(std::move(metadata));
    go_to_level(*added);
    eds().levelchanged = 1;
    return true;
}

bool LevelEditorData::remove_top_level()
{
    GameWorld& root = level->world();
    const std::vector<og::mission::StackPlane> stack = og::mission::stack_of(edited_level());
    GameWorld& top = *stack.back().level;
    // The entry level stays (a stack of one is the entry level alone): the
    // key does nothing there.
    if (stack.size() == 1 || &top == &root)
        return false;
    GameWorld& under = *stack[stack.size() - 2].level;
    GameWorld& keep = (&top == &edited_level()) ? under : edited_level();
    const std::size_t at = static_cast<std::size_t>(og::mission::index_of(top) - 1);
    removed_levels.emplace_back(top.id, member_metadata[at].grid_file);
    member_metadata.erase(member_metadata.begin() + static_cast<std::ptrdiff_t>(at));
    under.above_link = GameWorld::StackLink{};
    // The level and its objects go now.
    (void)root.mission()->remove_level(top);
    go_to_level(keep);
    eds().levelchanged = 1;
    return true;
}

void LevelEditorData::renumber_levels(const std::map<int, int>& numbers)
{
    const auto renumbered = [&numbers](int number) {
        const auto found = numbers.find(number);
        return (found != numbers.end()) ? found->second : number;
    };
    for (int index = 0; index < og::mission::level_count(level->world()); ++index)
    {
        GameWorld& member = *og::mission::level_at(level->world(), index);
        if (member.below_link.present())
            member.below_link.level_id = static_cast<short>(renumbered(member.below_link.level_id));
        if (member.above_link.present())
            member.above_link.level_id = static_cast<short>(renumbered(member.above_link.level_id));
        // A loaded pad sits in the effects list, one placed in the editor in
        // the object list.
        for (auto* list : {&member.oblist, &member.fxlist})
        {
            for (auto& uptr : *list)
            {
                walker* pad = uptr.get();
                if (pad->query_order() == Order::Treasure && pad->family() == FAMILY_EXIT)
                    pad->stats()->set_level(renumbered(pad->stats()->level()));
            }
        }
    }
    for (int index = 0; index < og::mission::level_count(level->world()); ++index)
    {
        GameWorld& member = *og::mission::level_at(level->world(), index);
        member.id = renumbered(member.id);
    }
}

bool LevelEditorData::write_mission()
{
    const auto in_import_band = [](int number) {
        return number >= kImportedInteriorLevelFirst && number <= kImportedInteriorLevelLast;
    };
    for (const auto& [number, grid] : removed_levels)
    {
        // A level numbered in the import band was made in memory from an old
        // file: it never had a file, and a file of that number is another
        // level's.
        if (!in_import_band(number))
            remove_unpacked_level_files(number, grid);
    }
    // An interior level numbered in the import band takes a real number
    // first. The entry level keeps its own: a lone level is written as it
    // is (no link names it), and saveLevel refuses an entry level of the
    // band that has other levels.
    std::set<int> taken = taken_level_numbers();
    std::map<int, int> numbers;
    for (int index = 1; index < og::mission::level_count(level->world()); ++index)
    {
        const GameWorld* member = og::mission::level_at(level->world(), index);
        if (!in_import_band(member->id))
            continue;
        const std::optional<int> number = free_interior_level_number(level->world().id, taken);
        if (!number)
            return false;
        numbers[member->id] = *number;
        taken.insert(*number);
    }
    renumber_levels(numbers);
    for (int index = 1; index < og::mission::level_count(level->world()); ++index)
    {
        GameWorld& member = *og::mission::level_at(level->world(), index);
        og::data::LevelFileMetadata& metadata =
            member_metadata[static_cast<std::size_t>(index - 1)];
        metadata.grid_file = og::data::level_grid_name(member.id);
        if (!og::data::save_level(member, std::format("scen{}.fss", member.id), metadata))
            return false;
    }
    level->grid_file = og::data::level_grid_name(level->world().id);
    return level->save();
}

bool LevelEditorData::saveCampaignAs(const std::string& id)
{
    bool result = campaign->save_as(id);
    
    // Remount for consistency in PhysFS
    if(remount_campaign_package_with_error() != CampaignPackageIoError::None)
    {
        Log("Failed to remount campaign after saving it.\n");
        return false;
    }

    return result;
}

bool LevelEditorData::saveCampaign()
{
    bool result = campaign->save();

    // Remount for consistency in PhysFS
    if(remount_campaign_package_with_error() != CampaignPackageIoError::None)
    {
        Log("Failed to remount campaign after saving it.\n");
        return false;
    }
    
    return result;
}


bool LevelEditorData::save_into_mounted_campaign()
{
    const std::string mounted = get_mounted_campaign();
    const bool result =
        mutate_packaged_campaign(mounted, mounted, [this] {
            return write_mission();
        }) == CampaignMutationError::None;
    // The files of the levels taken out went with this save, and so did the
    // links an interior level opened on its own had to its mission. The
    // mission's files are in this package now.
    if (result)
    {
        removed_levels.clear();
        saving_cuts_links = false;
        mission_package = mounted;
    }

    // Remount for consistency in PhysFS
    (void)remount_campaign_package_with_error();

    return result;
}

bool LevelEditorData::saveLevelAs(int id)
{
    // A copy of the mission: the entry level takes `id`, every interior
    // level a fresh number, and the source files stay as they are (the
    // files of levels taken out from it included).
    std::set<int> taken = taken_level_numbers();
    taken.insert(id);
    std::map<int, int> numbers{{level->world().id, id}};
    for (int index = 1; index < og::mission::level_count(level->world()); ++index)
    {
        const std::optional<int> number = free_interior_level_number(id, taken);
        if (!number)
            return false;
        numbers[og::mission::level_at(level->world(), index)->id] = *number;
        taken.insert(*number);
    }
    renumber_levels(numbers);
    removed_levels.clear();
    saving_cuts_links = false;

    return save_into_mounted_campaign();
}

void LevelEditorData::refresh_minimap()
{
    EditedLevelView shown(myradar.viewscreenp, eds().current_level);
    myradar.update(level.get());
}

void LevelEditorData::restart_minimap()
{
    EditedLevelView shown(myradar.viewscreenp, eds().current_level);
    myradar.start(level.get());
}

bool button_showing(const std::list<std::pair<SimpleButton*, std::set<SimpleButton*> > >& ls, SimpleButton* elem)
{
    for(const auto& e : ls)
    {
        const std::set<SimpleButton*>& s = e.second;
        if(s.find(elem) != s.end())
            return true;
    }
    return false;
}

// Wouldn't spatial partitioning be nice?  Too bad!
bool LevelEditorData::mouse_on_menus(int mx, int my)
{
    for(const SimpleButton* e : menu_buttons)
    {
        if(e->contains(mx, my))
            return true;
    }

    for(const SimpleButton* e : mode_buttons)
    {
        if(e->contains(mx, my))
            return true;
    }
    
    for(const auto& e : current_menu)
    {
        const std::set<SimpleButton*>& s = e.second;
        for(const SimpleButton* f : s)
        {
            if(f->contains(mx, my))
                return true;
        }
    }
    
    return false;
}

void LevelEditorData::update_menu_buttons()
{
    levelGoalsEnemiesButton.label = "Defeat enemies: ";
    levelGoalsEnemiesButton.label += (level->world().type & GameWorld::TYPE_CAN_EXIT_WHENEVER? "Off" : "On");
    
    levelGoalsGeneratorsButton.label = "Beat generators: ";
    levelGoalsGeneratorsButton.label += (level->world().type & GameWorld::TYPE_MUST_DESTROY_GENERATORS? "On" : "Off");
    
    levelGoalsNPCsButton.label = "Protect NPCs: ";
    levelGoalsNPCsButton.label += (level->world().type & GameWorld::TYPE_MUST_PROTECT_NAMED_NPCS? "On" : "Off");
}

void LevelEditorData::reset_mode_buttons()
{
    mode_buttons.clear();
    switch(mode)
    {
        case Mode::Terrain:
        mode_buttons.insert(&pickerButton);
        mode_buttons.insert(&terrainSmoothButton);
        mode_buttons.insert(&decorButton);
        if(terrain_brush.picking)
            pickerButton.set_colors_active();
        else
            pickerButton.set_colors_normal();
        if(eds().decor_mode)
            decorButton.set_colors_active();
        else
            decorButton.set_colors_normal();
        break;
        case Mode::Object:
        mode_buttons.insert(&pickerButton);
        mode_buttons.insert(&gridSnapButton);
        mode_buttons.insert(&prevTeamButton);
        mode_buttons.insert(&nextTeamButton);
        // Preset a wave delay on the brush so a whole group can be placed
        // already delayed.
        if(editor_order_supports_spawn_delay(object_brush.order))
            mode_buttons.insert(&delayButton);
        if(object_brush.picking)
            pickerButton.set_colors_active();
        else
            pickerButton.set_colors_normal();
        break;
        case Mode::Select:
        mode_buttons.insert(&gridSnapButton);
        if(selection.size() == 1 && selection.front().order == Order::Living)
        {
            mode_buttons.insert(&setNameButton);
        }
        if(selection.size() > 0)
        {
            mode_buttons.insert(&prevTeamButton);
            mode_buttons.insert(&nextTeamButton);
            mode_buttons.insert(&prevLevelButton);
            mode_buttons.insert(&nextLevelButton);
            mode_buttons.insert(&prevClassButton);
            mode_buttons.insert(&nextClassButton);
            mode_buttons.insert(&facingButton);
            mode_buttons.insert(&aiButton);
            // Only offered when something in the selection can actually hold
            // a delay (see editor_order_supports_spawn_delay).
            for(const auto& sel : selection)
            {
                if(editor_order_supports_spawn_delay(sel.order))
                {
                    mode_buttons.insert(&delayButton);
                    break;
                }
            }
            mode_buttons.insert(&deleteButton);
        }
        break;
    }
}

void LevelEditorData::activate_mode_button(SimpleButton* button)
{
    if(button == &pickerButton)
    {
        if(mode == Mode::Terrain)
        {
            terrain_brush.picking = !terrain_brush.picking;
            if(terrain_brush.picking)
                pickerButton.set_colors_active();
            else
                pickerButton.set_colors_normal();
        }
        else if(mode == Mode::Object)
        {
            object_brush.picking = !object_brush.picking;
            if(object_brush.picking)
                pickerButton.set_colors_active();
            else
                pickerButton.set_colors_normal();
        }
    }
    else if(button == &gridSnapButton)
    {
        object_brush.snap_to_grid = !object_brush.snap_to_grid;
        if(object_brush.snap_to_grid)
            gridSnapButton.set_colors_enabled();
        else
            gridSnapButton.set_colors_normal();
    }
    else if(button == &terrainSmoothButton)
    {
        terrain_brush.use_smoothing = !terrain_brush.use_smoothing;
        if(terrain_brush.use_smoothing)
            terrainSmoothButton.set_colors_enabled();
        else
            terrainSmoothButton.set_colors_normal();
    }
    else if(button == &decorButton)
    {
        // Tile layering: flip the terrain brush between the base grid and the
        // edited level's decor plane (Terrain mode only).
        if(mode == Mode::Terrain)
        {
            eds().decor_mode = !eds().decor_mode;
            if(eds().decor_mode)
                decorButton.set_colors_active();
            else
                decorButton.set_colors_normal();
        }
    }
    else if(button == &setNameButton)
    {
        if(selection.size() == 1 && selection.front().order == Order::Living)
        {
            walker* obj = selection.front().get_object(&edited_level());
            if(obj != nullptr)
            {
                std::string name = obj->stats()->name;
                if(prompt_for_string("Rename", name))
                {
                    obj->stats()->name = name;
                    selection.front().name = obj->stats()->name;
                    eds().levelchanged = 1;
                }
            }
        }
    }
    else if(button == &prevTeamButton)
    {
        if(mode == Mode::Select)
        {
            for(auto& sel : selection)
            {
                walker* obj = sel.get_object(&edited_level());
                if(obj != nullptr)
                {
                    if(obj->team_num() > 0)
                        obj->set_team_num(obj->team_num() - 1);
                    else
                        obj->set_team_num(MAX_TEAM);
                    eds().levelchanged = 1;
                }
            }
        }
        else if(mode == Mode::Object)
        {
            if(object_brush.team > 0)
                object_brush.team--;
            else
                object_brush.team = MAX_TEAM;
        }
    }
    else if(button == &nextTeamButton)
    {
        if(mode == Mode::Select)
        {
            for(auto& sel : selection)
            {
                walker* obj = sel.get_object(&edited_level());
                if(obj != nullptr)
                {
                    if(obj->team_num() < MAX_TEAM)
                        obj->set_team_num(obj->team_num() + 1);
                    else
                        obj->set_team_num(0);
                    eds().levelchanged = 1;
                }
            }
        }
        else if(mode == Mode::Object)
        {
            if(object_brush.team < MAX_TEAM)
                object_brush.team++;
            else
                object_brush.team = 0;
        }
    }
    else if(button == &prevLevelButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr)
            {
                if(obj->stats()->level() > 1)
                {
                    obj->stats()->set_level(obj->stats()->level() - 1);
                    sel.level = obj->stats()->level();
                    eds().levelchanged = 1;
                }
            }
        }
    }
    else if(button == &nextLevelButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr)
            {
                obj->stats()->set_level(obj->stats()->level() + 1);
                sel.level = obj->stats()->level();
                eds().levelchanged = 1;
            }
        }
    }
    else if(button == &prevClassButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr && obj->query_order() == Order::Living)
            {
                if(sel.family > 0)
                    sel.family--;
                else
                    sel.family = NUM_FAMILIES-1;
                og::runtime::current_session->myscreen_->myloader->set_walker(obj, sel.order, sel.family);
                obj->set_ani_type(ANI_WALK);
                obj->transform_to(sel.order, sel.family);
                obj->set_frame(obj->ani[obj->curdir()][0]);
                obj->setxy(sel.x, sel.y);
                sel.set(obj);

                eds().levelchanged = 1;
            }
        }
    }
    else if(button == &nextClassButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr && obj->query_order() == Order::Living)
            {
                if(sel.family+1 < NUM_FAMILIES)
                    sel.family++;
                else
                    sel.family = 0;
                og::runtime::current_session->myscreen_->myloader->set_walker(obj, sel.order, sel.family);
                obj->set_ani_type(ANI_WALK);
                obj->transform_to(sel.order, sel.family);
                obj->set_frame(obj->ani[obj->curdir()][0]);
                obj->setxy(sel.x, sel.y);
                sel.set(obj);

                eds().levelchanged = 1;
            }
        }
    }
    else if(button == &facingButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr)
            {
                if(obj->curdir() < FACE_UP_LEFT)
                    obj->set_curdir(obj->curdir() + 1);
                else
                    obj->set_curdir(FACE_UP);
				obj->set_frame(obj->ani[obj->curdir()][0]);
                eds().levelchanged = 1;
            }
        }
    }
    else if(button == &aiButton)
    {
        // Cycle the AI policy of every selected Living. ROAM wanders and
        // pursues (ACT_RANDOM), GUARD stands until its first clear-LOS foe
        // contact and then pursues (ACT_GUARD), HOLD is the classic
        // stationary sentry (ACT_GUARD + guard_hold_post). The target state
        // is one step past the first selected Living's current state.
        int next_ai = -1;  // 0=ROAM, 1=GUARD, 2=HOLD
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj == nullptr || obj->query_order() != Order::Living)
                continue;
            if(obj->act_type() != ACT_GUARD)
                next_ai = 1;
            else if(!obj->guard_hold_post())
                next_ai = 2;
            else
                next_ai = 0;
            break;
        }
        if(next_ai >= 0)
        {
            for(auto& sel : selection)
            {
                walker* obj = sel.get_object(&edited_level());
                if(obj == nullptr || obj->query_order() != Order::Living)
                    continue;
                // set_act_type_state authors the placed state without
                // stamping old_act_type (set_act_type is the runtime
                // conversion path).
                obj->set_act_type_state(static_cast<char>(next_ai == 0 ? ACT_RANDOM : ACT_GUARD));
                obj->set_guard_hold_post(next_ai == 2);
                eds().levelchanged = 1;
                TRACE("editor", "ai_cycle to=%s act=%d hold=%d",
                      editor_ai_policy_label(obj->act_type(), obj->guard_hold_post()),
                      static_cast<int>(obj->act_type()),
                      obj->guard_hold_post() ? 1 : 0);
            }
        }
    }
    else if(button == &delayButton)
    {
        // Wave authoring: how many sim ticks past level start this object
        // stays asleep. The sim runs 12 ticks/second, matching the "WAVE:
        // Ns" HUD countdown. Ticks (not seconds) are the unit here so a
        // mapgen-authored value round-trips exactly through a re-save.
        //
        // In Object mode the prompt edits the brush (every object placed
        // afterwards inherits it); in Select mode it edits the selection.
        int current = object_brush.spawn_delay;
        if(mode == Mode::Select)
        {
            current = 0;
            for(auto& sel : selection)
            {
                walker* obj = sel.get_object(&edited_level());
                if(obj == nullptr || !editor_order_supports_spawn_delay(obj->query_order()))
                    continue;
                current = obj->spawn_delay();
                break;
            }
        }

        std::string delay_text = std::format("{}", current);
        if(prompt_for_string("Spawn Delay ticks (12/sec)", delay_text))
        {
            // Unlike the par-value prompt, 0 is meaningful: it clears the
            // delay so the object spawns with the level again.
            int v = toInt(delay_text);
            if(v < 0)
                v = 0;
            if(v > 65535)
                v = 65535;

            if(mode == Mode::Object)
            {
                object_brush.spawn_delay = v;
                TRACE("editor", "spawn_delay brush=%d order=%d", v,
                      static_cast<int>(object_brush.order));
            }
            else
            {
                for(auto& sel : selection)
                {
                    walker* obj = sel.get_object(&edited_level());
                    if(obj == nullptr || !editor_order_supports_spawn_delay(obj->query_order()))
                        continue;
                    // Never set_dormant() here. Dormancy is load/runtime
                    // state — a dormant walker is skipped by the obmap
                    // update, so it has to stay a normal visible, draggable
                    // object while authoring. The loader puts it to sleep
                    // when the level is played.
                    obj->set_spawn_delay(static_cast<std::uint16_t>(v));
                    eds().levelchanged = 1;
                    TRACE("editor", "spawn_delay set=%d order=%d dormant=%d",
                          static_cast<int>(obj->spawn_delay()),
                          static_cast<int>(obj->query_order()),
                          obj->dormant() ? 1 : 0);
                }
            }
        }
    }
    else if(button == &deleteButton)
    {
        for(auto& sel : selection)
        {
            walker* obj = sel.get_object(&edited_level());
            if(obj != nullptr)
            {
                edited_level().remove_ob(obj);
                eds().levelchanged = 1;
            }
        }
        selection.clear();
    }
}

bool activate_sub_menu_button(int mx, int my, std::list<std::pair<SimpleButton*, std::set<SimpleButton*> > >& current_menu, SimpleButton& button, bool is_in_top_menu = false)
{
    // Make sure it is showing
    if(!button.contains(mx, my) || (!is_in_top_menu && !button_showing(current_menu, &button)))
        return false;
    
    MouseState& mymouse = query_mouse_no_poll();
    while (mymouse.left)
    {
        og::input_native::sleep_ms(1);
        get_input_events(POLL);
    }

    if(current_menu.size() > 0)
    {
        // Close menu if already open
        if(current_menu.back().first == &button)
        {
            current_menu.pop_back();
            return false;
        }
        
        // Remove all menus up to the parent
        while(current_menu.size() > 0)
        {
            std::set<SimpleButton*>& s = current_menu.back().second;
            if(s.find(&button) == s.end())
                current_menu.pop_back();
            else
                return true; // Open this menu
        }
    }
    
    // No parent!
    return is_in_top_menu;
}

bool activate_menu_choice(int mx, int my, LevelEditorData& data, SimpleButton& button, bool is_in_top_menu = false)
{
    // Make sure it is showing
    if(!button.contains(mx, my) || (!is_in_top_menu && !button_showing(data.current_menu, &button)))
        return false;
    
    MouseState& mymouse = query_mouse_no_poll();
    while (mymouse.left)
    {
        og::input_native::sleep_ms(1);
        get_input_events(POLL);
    }

    // Close menu
    data.current_menu.clear();
    data.draw(og::runtime::current_session->myscreen_);
    og::runtime::current_session->myscreen_->refresh();
    return true;
}

bool activate_menu_toggle_choice(int mx, int my, LevelEditorData& data, SimpleButton& button, bool is_in_top_menu = false)
{
    // Make sure it is showing
    if(!button.contains(mx, my) || (!is_in_top_menu && !button_showing(data.current_menu, &button)))
        return false;
    
    MouseState& mymouse = query_mouse_no_poll();
    while (mymouse.left)
    {
        og::input_native::sleep_ms(1);
        get_input_events(POLL);
    }

    // Close menu
    data.draw(og::runtime::current_session->myscreen_);
    og::runtime::current_session->myscreen_->refresh();
    return true;
}

// Recursively get the connected levels
void get_connected_level_exits(int current_level, const std::list<int>& levels, std::set<int>& connected, std::list<std::string>& problems)
{
    // Stopping condition
    if(connected.find(current_level) != connected.end())
        return;
    
    connected.insert(current_level);
    
    // Load level (and its mission, as play loads it)
    LevelRuntimeData d(current_level);
    if(!d.load())
    {
        problems.push_back(std::format("Level {} failed to load.", current_level));
        return;
    }
    
    // Get the exits: the pads of any level of the mission that lead out of it
    const std::vector<int> mission_exits = og::data::mission_exits(d.world());
    std::set<int> exits(mission_exits.begin(), mission_exits.end());
    
    // With no exits, we'll progress directly to the next sequential level
    if(exits.size() == 0)
    {
        // Does the next sequential level exist?
        bool has_next = false;
        for(auto lvl : levels)
        {
            if(current_level+1 == lvl)
            {
                has_next = true;
                break;
            }
        }
        
        if(has_next)
        {
            exits.insert(current_level+1);
        }
        else
        {
            problems.push_back(std::format("Level {} has no exits.", current_level));
            return;
        }
    }
    
    // Recursively call on exits
    for(auto exit_level : exits)
    {
        get_connected_level_exits(exit_level, levels, connected, problems);
    }
}

bool LevelEditorData::saveLevel()
{
    // An entry level numbered in the import band keeps that number only as a
    // lone level: in a mission of several levels the band holds the levels
    // made in memory from an old file, and the writer writes a link to one
    // as no link. Such an entry level has other levels when an exit pad of
    // it names an interior level, which joins that level on the next load.
    // The user gives it a number with Save As; the save does not pick one
    // without a word.
    const GameWorld& root = level->world();
    if (root.id >= kImportedInteriorLevelFirst && root.id <= kImportedInteriorLevelLast &&
        og::mission::level_count(root) > 1)
    {
        const std::string why = std::format(
            "Level {} is joined to other levels, and numbers {} to {} are kept for the "
            "levels of old files: give it another number with Save As.",
            root.id, kImportedInteriorLevelFirst, kImportedInteriorLevelLast);
        popup_dialog("Save Level", why.c_str());
        return false;
    }
    // A mission brought over from another campaign is copied in under the
    // same entry number: its interior levels take numbers free here (one
    // of this campaign's own may hold theirs), and the levels taken out of
    // it, and the links it cut, are in the campaign it came from.
    if (mission_package != get_mounted_campaign())
        return saveLevelAs(level->world().id);
    if (saving_cuts_links &&
        !yes_or_no_prompt("Save Level",
                          "This interior level was opened on its own. Saving it "
                          "cuts its links to the rest of its mission. Save anyway?",
                          false))
        return false;

    return save_into_mounted_campaign();
}

void LevelEditorData::draw(screen* s)
{
    // The editor shares the gameplay renderer: its map belongs to World, but
    // its fixed-coordinate chrome, picker panes, minimap and authoring guides
    // must remain crisp when SAI/Eagle is selected. Prepare the same one-shot
    // gameplay-UI overlay used by normal play before drawing either layer.
    s->begin_gameplay_frame();
    s->clearbuffer();
    // The editor has no control walker: the view shows the level being
    // edited, with its stack (and stops when the draw is done, so menus and
    // play are unaffected).
    EditedLevelView shown(s->viewob[0].get(), eds().current_level);
    level->draw(s);

    {
        ScopedGameplayUiCanvas editor_ui(*s);
        if(rect_selecting)
        {
            Rectf r(selection_rect.x - static_cast<float>(level->level_visuals().topx) + static_cast<float>(s->viewob[0]->xloc),
                    selection_rect.y - static_cast<float>(level->level_visuals().topy) + static_cast<float>(s->viewob[0]->yloc),
                    selection_rect.w, selection_rect.h);
            if(r.w < 0.0f)
            {
                r.x += r.w;
                r.w = -r.w;
            }
            if(r.h < 0.0f)
            {
                r.y += r.h;
                r.h = -r.h;
            }
            const Sint32 x1 = static_cast<Sint32>(r.x);
            const Sint32 y1 = static_cast<Sint32>(r.y);
            const Sint32 x2 = static_cast<Sint32>(r.x + r.w);
            const Sint32 y2 = static_cast<Sint32>(r.y + r.h);
            s->draw_box(x1, y1, x2, y2, ORANGE_START, 0, 1);
            eds().redraw = 1;
        }

        // Everything in display_panel is authoring UI, including the minimap,
        // selection/brush guides and tile/object picker previews.
        display_panel(s);
    }
}

Sint32 LevelEditorData::display_panel(screen* s)
{
    text& scentext = s->text_normal;
    // Draw selection indicators
    if(mode == Mode::Select && selection.size() > 0)
    {
        for(auto& sel : selection)
        {
            // Draw cursor
            int mx, my;
            mx = sel.x - level->level_visuals().topx;
            my = sel.y - level->level_visuals().topy;

            {
                // Draw target tile
                int worldx = mx + level->level_visuals().topx;
                int worldy = my + level->level_visuals().topy;
                int screenx = worldx - level->level_visuals().topx;
                int screeny = worldy - level->level_visuals().topy;
                s->draw_box(screenx, screeny, screenx + sel.w, screeny + sel.h, dragging? ORANGE_START : YELLOW, 0, 1);
            }
        }
    }
    
    // Draw minimap (of the level being edited)
    {
        EditedLevelView shown(myradar.viewscreenp, eds().current_level);
        myradar.draw(level.get());
    }

    // Which level of its stack is being edited, counted from the bottom
    // (PageUp/PageDown to move, Ctrl+PageUp on the top level to add one).
    {
        GameWorld& edited = edited_level();
        const std::vector<og::mission::StackPlane> stack = og::mission::stack_of(edited);
        if (stack.size() > 1)
        {
            const auto here = std::find_if(stack.begin(), stack.end(),
                [&edited](const og::mission::StackPlane& plane) { return plane.level == &edited; });
            const std::string label = std::format("Level {}/{}", (here - stack.begin()) + 1,
                                                  stack.size());
            scentext.write_xy(4, 190, label.c_str(), DARK_BLUE, 1);
        }
    }

    // Draw mode-specific buttons
    for(auto* btn : mode_buttons)
    {
        btn->draw(s);
    }

	std::string message;
	Sint32 i, j; // for loops
	//   static Sint32 family=-1, hitpoints=-1, score=-1, act=-1;
	Sint32 numobs = s->world().living_count;
	Sint32 lm = 245;
	Sint32 curline = 0;
	Sint32 whichback;
	
	const char* blood_string;
	if(cfg.is_on("effects", "gore"))
	{
        blood_string = "BLOOD";
	}
    else
	{
        blood_string = "REMAINS";
	}
    
	const char* treasures[NUM_FAMILIES] =
	    { blood_string, "DRUMSTICK", "GOLD", "SILVER",
	      "MAGIC", "INVIS", "INVULN", "FLIGHT",
	      "EXIT", "TELEPORTER", "LIFE GEM", "KEY", "SPEED",
	    };
	const char* weapons[NUM_FAMILIES] =
	    { "KNIFE", "ROCK", "ARROW", "FIREBALL",
	      "TREE", "METEOR", "SPRINKLE", "BONE",
	      blood_string, "BLOB", "FIRE ARROW", "LIGHTNING",
	      "GLOW", "WAVE 1", "WAVE 2", "WAVE 3",
	      "PROTECTION", "HAMMER", "DOOR",
	    };

	static std::array<std::string, NUM_FAMILIES> livings;
	static bool livings_init = false;
	if (!livings_init) {
	    for (int family_index = 0; family_index < NUM_FAMILIES; family_index++) {
	        const auto* fd = get_family_descriptor(family_index);
	        livings[static_cast<std::size_t>(family_index)] = (fd && fd->name) ? fd->name : "BEAST";
	    }
	    livings_init = true;
	}

    // Info box for select mode
    if(mode == Mode::Select && selection.size() > 0)
    {
        // Draw the info box background
        s->draw_button(lm-4, L_D(-1)+4, 315, L_D(7)-2, 1, 1);
        
        if(selection.size() > 1)
            scentext.write_xy(lm, L_D(curline++), "Selected:", RED, 1);
        int sel_index = 0;
        for(auto& sel : selection)
        {
            bool showing_name = false;

            // Too many names to show?
            if(sel_index+1 == 6 && selection.size() > 6)
            {
                std::string buf = std::format("+{} more", int(selection.size()) - 5);
                scentext.write_xy(lm, L_D(curline++), buf.c_str(), DARK_BLUE, 1);
                break;  // No more
            }
            // Show name
            else if(sel.name.size() > 0 && sel.order == Order::Living)
            {
                scentext.write_xy(lm, L_D(curline++), ("\"" + sel.name + "\"").c_str(), DARK_BLUE, 1);
                showing_name = true;
            }
            else if(selection.size() == 1 && sel.order == Order::Living && sel.name.empty())
                curline++;  // Skip name line for guy with no name

            if(selection.size() == 1 || !showing_name)
            {
                // Show family name
                message = get_editor_family_label(sel.order, sel.family, livings, treasures, weapons);
                scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);
            }

            sel_index++;

            // Only show extended info for a single selection
            if(selection.size() > 1)
                continue;

            // More info for a single selection
            // Level display
            message = get_editor_level_label(sel.order, sel.family, sel.level);

            if(!message.empty())
                scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);

            // AI policy for placed Livings — mirrors the "AI >" cycle button.
            if(sel.order == Order::Living)
            {
                walker* sel_obj = sel.get_object(&edited_level());
                if(sel_obj != nullptr)
                {
                    message = std::string("AI: ") + editor_ai_policy_label(sel_obj->act_type(), sel_obj->guard_hold_post());
                    scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);
                }
            }

            // Authored wave delay in sim ticks (the "Delay" button). Only
            // shown when set, so undelayed objects keep the box short.
            if(editor_order_supports_spawn_delay(sel.order))
            {
                walker* sel_obj = sel.get_object(&edited_level());
                if(sel_obj != nullptr && sel_obj->spawn_delay() > 0)
                {
                    message = format_editor_spawn_delay_label(sel_obj->spawn_delay());
                    scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);
                }
            }
        }
        
    }
    
    if(mode == Mode::Object)
    {
        // Draw the bounding box
        s->draw_button(lm-4, L_D(-1)+4, 315, L_D(7)-2, 1, 1);
        
        // Get team number ..
        message = get_editor_family_label(object_brush.order, object_brush.family, livings, treasures, weapons);
        scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);

        // Level display
        message = get_editor_level_label(object_brush.order, object_brush.family, object_brush.level);

        if(!message.empty())
            scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);

        // Wave delay the brush stamps onto the objects it places.
        if(object_brush.spawn_delay != 0 && editor_order_supports_spawn_delay(object_brush.order))
        {
            message = format_editor_spawn_delay_label(object_brush.spawn_delay);
            scentext.write_xy(lm, L_D(curline++), message.c_str(), DARK_BLUE, 1);
        }

        numobs = s->world().living_count;
        //myscreen->fastbox(lm,L_D(curline),55,7,27, 1);
        message = std::format("OB: {}", numobs);
        scentext.write_xy(lm,L_D(curline++),message.c_str(), DARK_BLUE, 1);
    }
    
    if(mode == Mode::Terrain)
    {
        // Show the current brush
        {
            // Defensive: never index pixdata[] (size PIX_MAX) out of bounds.
            if(terrain_brush.terrain < 0 || terrain_brush.terrain >= PIX_MAX)
                terrain_brush.terrain = PIX_GRASS1;
            if(terrain_brush.decor < 0 || terrain_brush.decor >= DECOR_MAX)
                terrain_brush.decor = DECOR_NONE;
            // Decor mode: the brush is a decor id — preview its cutout sprite
            // over a grass base cell (cutouts always sit on some base).
            const Sint32 brush_tile = eds().decor_mode ? PIX_GRASS1
                                                       : terrain_brush.terrain;
            auto& pix = s->level_visuals_.pixdata[brush_tile];
            s->putbuffer(lm+25, PIX_TOP-16-1, GRID_SIZE, GRID_SIZE,
                                0, 0, 320, 200, {pix.data.get(), static_cast<size_t>(pix.w * pix.h * pix.frames)});
            if(eds().decor_mode)
            {
                LevelRender* renderer = s->level_visuals_.renderer_.get();
                const bool has_art = terrain_brush.decor > 0 &&
                    s->level_visuals_.decor_pixdata[terrain_brush.decor].valid();
                if(has_art && renderer != nullptr)
                    renderer->draw_decor(terrain_brush.decor,
                        lm+25 + level->level_visuals().topx,
                        PIX_TOP-16-1 + level->level_visuals().topy,
                        s->viewob[0].get());
                else
                    scentext.write_xy(lm+25+1, PIX_TOP-16-1+6,
                                      decor_short_label(terrain_brush.decor),
                                      static_cast<unsigned char>(terrain_brush.decor == DECOR_NONE ? RED : WHITE), 1);
            }
        }
        // Border
        s->draw_box(lm+25, PIX_TOP-16-1, lm+25+GRID_SIZE, PIX_TOP-16-1+GRID_SIZE, RED, 0, 1);

        // Show the picker pane: the base-tile palette, or (decor mode) the
        // decor registry with entry 0 as the eraser.
        if(eds().decor_mode)
        {
            auto& grass = s->level_visuals_.pixdata[PIX_GRASS1];
            LevelRender* renderer = s->level_visuals_.renderer_.get();
            for (i=0; i < PIX_OVER; i++)
            {
                for (j=0; j < 4; j++)
                {
                    const Sint32 which = (i + (j + eds().rowsdown) * PIX_OVER)
                        % static_cast<Sint32>(DECOR_MAX);
                    s->putbuffer(S_RIGHT+i*GRID_SIZE, PIX_TOP+j*GRID_SIZE,
                                        GRID_SIZE, GRID_SIZE,
                                        0, 0, 320, 200,
                                        {grass.data.get(), static_cast<size_t>(grass.w * grass.h * grass.frames)});
                    // Real cutout sprite over the base so the transparency is
                    // visible; label fallback for the eraser / missing art.
                    const bool has_art = which > 0 &&
                        s->level_visuals_.decor_pixdata[which].valid();
                    if(has_art && renderer != nullptr)
                        renderer->draw_decor(which,
                            S_RIGHT+i*GRID_SIZE + level->level_visuals().topx,
                            PIX_TOP+j*GRID_SIZE + level->level_visuals().topy,
                            s->viewob[0].get());
                    else
                        scentext.write_xy(S_RIGHT+i*GRID_SIZE+1, PIX_TOP+j*GRID_SIZE+6,
                                          decor_short_label(which),
                                          static_cast<unsigned char>(which == DECOR_NONE ? RED : WHITE), 1);
                }
            }
        }
        else
        // Show the background grid
        for (i=0; i < PIX_OVER; i++)
        {
            for (j=0; j < 4; j++)
            {
                whichback = (i + (j + eds().rowsdown) * 4)
                    % static_cast<Sint32>(backgrounds().size());
                {
                    auto& pix = s->level_visuals_.pixdata[ backgrounds()[static_cast<std::size_t>(whichback)] ];
                    s->putbuffer(S_RIGHT+i*GRID_SIZE, PIX_TOP+j*GRID_SIZE,
                                        GRID_SIZE, GRID_SIZE,
                                        0, 0, 320, 200,
                                        {pix.data.get(), static_cast<size_t>(pix.w * pix.h * pix.frames)});
                }
            }
        }
        s->draw_box(S_RIGHT, PIX_TOP,
                           S_RIGHT+4*GRID_SIZE, PIX_TOP+4*GRID_SIZE, 0, 0, 1);
        
        
        // Draw cursor
        int mx, my;
        MouseState& mymouse = query_mouse_no_poll();
        mx = static_cast<int>(mymouse.x);
        my = static_cast<int>(mymouse.y);
        bool over_radar = (mx > s->viewob[0]->endx - myradar.xview - 4
                        && my > s->viewob[0]->endy - myradar.yview - 4
                        && mx < s->viewob[0]->endx - 4 && my < s->viewob[0]->endy - 4);
        if(!over_radar && !Rect(S_RIGHT, PIX_TOP, 4*GRID_SIZE, 4*GRID_SIZE).contains(mx, my) && !mouse_on_menus(mx, my))
        {
            // Draw target tile
            int worldx = mx + level->level_visuals().topx;
            int worldy = my + level->level_visuals().topy;
            int gridx = worldx - (worldx)%GRID_SIZE;
            int gridy = worldy - (worldy)%GRID_SIZE;
            int screenx = gridx - level->level_visuals().topx;
            int screeny = gridy - level->level_visuals().topy;
            s->draw_box(screenx, screeny, screenx + GRID_SIZE, screeny + GRID_SIZE, YELLOW, 0, 1);
        }
    }
    else if(mode == Mode::Object)
    {
        // Draw current brush
        // Background
        s->draw_box(lm+25, PIX_TOP-16-1, lm+25+GRID_SIZE, PIX_TOP-16-1+GRID_SIZE, PURE_BLACK, 1, 1);
        // Guy
        GameWorld& edited = edited_level();
        walker* newob = edited.add_ob(Order::Living, FAMILY_ELF);
        newob->setxy(lm+25 + level->level_visuals().topx, PIX_TOP-16-1 + level->level_visuals().topy);
        newob->set_data(s->myloader->graphics[static_cast<std::size_t>(PIX(object_brush.order, object_brush.family))]);
        s->myloader->set_walker(newob, object_brush.order, object_brush.family);
        newob->set_team_num(static_cast<unsigned char>(object_brush.team));
        draw_walker_tile(*newob, s->viewob[0].get());
        // Border
        s->draw_box(lm+25, PIX_TOP-16-1, lm+25+GRID_SIZE, PIX_TOP-16-1+GRID_SIZE, RED, 0, 1);
        
        s->draw_box(S_RIGHT, PIX_TOP,
                           S_RIGHT+4*GRID_SIZE, PIX_TOP+4*GRID_SIZE, PURE_BLACK, 1, 1);
        s->draw_box(S_RIGHT, PIX_TOP,
                           S_RIGHT+4*GRID_SIZE, PIX_TOP+4*GRID_SIZE, WHITE, 0, 1);
        
        for (i=0; i < PIX_OVER; i++)
        {
            for (j=0; j < 4; j++)
            {
                const int pane_size = static_cast<int>(object_pane().size());
                int index = 0;
                if(pane_size > 0)
                {
                    index = (i + ((j+eds().rowsdown) * PIX_OVER)) % pane_size;
                    newob->setxy(S_RIGHT+i*GRID_SIZE + level->level_visuals().topx, PIX_TOP+j*GRID_SIZE + level->level_visuals().topy);
                    newob->set_data(s->myloader->graphics[static_cast<std::size_t>(PIX(object_pane()[static_cast<std::size_t>(index)].order, object_pane()[static_cast<std::size_t>(index)].family))]);
                    s->myloader->set_walker(newob, object_pane()[static_cast<std::size_t>(index)].order, object_pane()[static_cast<std::size_t>(index)].family);
                    newob->set_team_num(static_cast<unsigned char>(object_brush.team));
                    draw_walker_tile(*newob, s->viewob[0].get());
                }
            }
        }

        
        // Draw cursor
        int mx, my;
        MouseState& mymouse = query_mouse_no_poll();
        mx = static_cast<int>(mymouse.x);
        my = static_cast<int>(mymouse.y);
        bool over_radar = (mx > s->viewob[0]->endx - myradar.xview - 4
                        && my > s->viewob[0]->endy - myradar.yview - 4
                        && mx < s->viewob[0]->endx - 4 && my < s->viewob[0]->endy - 4);
        bool over_info = Rect(lm-4, L_D(-1)+4, static_cast<unsigned int>(315 - (lm-4)), L_D(7)-2 - L_D(-1)).contains(mx, my);
        if(!over_radar && !over_info && !Rect(S_RIGHT, PIX_TOP, 4*GRID_SIZE, 4*GRID_SIZE).contains(mx, my) && !mouse_on_menus(mx, my))
        {
            // Prepare object sprite
            newob->setxy(mx + level->level_visuals().topx, my + level->level_visuals().topy);
            newob->set_data(s->myloader->graphics[static_cast<std::size_t>(PIX(object_brush.order, object_brush.family))]);
            s->myloader->set_walker(newob, object_brush.order, object_brush.family);
            newob->set_team_num(static_cast<unsigned char>(object_brush.team));
            
            // Get size rounded up to nearest GRID_SIZE
            int w = newob->sizex();
            int h = newob->sizey();
            w += GRID_SIZE - (w%GRID_SIZE == 0? GRID_SIZE : w%GRID_SIZE);
            h += GRID_SIZE - (h%GRID_SIZE == 0? GRID_SIZE : h%GRID_SIZE);
            
            // Draw target tile
            if(object_brush.snap_to_grid)
            {
                int worldx = mx + level->level_visuals().topx;
                int worldy = my + level->level_visuals().topy;
                int gridx = worldx - (worldx)%GRID_SIZE;
                int gridy = worldy - (worldy)%GRID_SIZE;
                int screenx = gridx - level->level_visuals().topx;
                int screeny = gridy - level->level_visuals().topy;
                s->draw_box(screenx, screeny, screenx + w, screeny + h, YELLOW, 0, 1);
            }
            
            // Draw current brush near cursor
            draw_walker(*newob, s->viewob[0].get());
        }
        
        edited.remove_ob(newob);
    }
    
    
    
    // Draw top menu
    for(auto* btn : menu_buttons)
        btn->draw(s);

    // Draw submenus
    for(auto& [btn, btnSet] : current_menu)
    {
        for(auto* sub_btn : btnSet)
            sub_btn->draw(s);
    }
	return 1;
}


void LevelEditorData::clear_terrain()
{
    PixieData& g = edited_level().grid;
    int w = g.w;
    int h = g.h;

    std::fill_n(g.data.get(), w*h, static_cast<unsigned char>(1));
    // Tile layering: terrain wipe also wipes this level's decor. The plane
    // stays allocated but all-zero, which the writer treats as "no decor"
    // (version cascade downgrades below v11 again).
    PixieData& dp = edited_level().decor;
    if (dp.valid())
        std::fill_n(dp.data.get(),
                    static_cast<std::size_t>(dp.w) * static_cast<std::size_t>(dp.h),
                    static_cast<unsigned char>(DECOR_NONE));
    resmooth_terrain();
}

void LevelEditorData::resmooth_terrain()
{
    edited_level().mysmoother.smooth();
    refresh_minimap();
}

// eds().mouse_up_button moved into LevelEditorState (per-session via eds())

void LevelEditorData::mouse_down(int mx, int my)
{
    (void)mx;
    (void)my;
    dragging = false;
}

// eds().mouse_motion_x/y, eds().mouse_last_x/y moved into LevelEditorState (per-session via eds())

void LevelEditorData::mouse_motion(int mx, int my, int dx, int dy)
{
    MouseState& mymouse = query_mouse_no_poll();
    if(mymouse.left)
    {
        if(mode == Mode::Select && !mouse_on_menus(eds().mouse_last_x, eds().mouse_last_y))
        {
            Sint32 worldx = mx + level->level_visuals().topx - og::runtime::current_session->myscreen_->viewob[0]->xloc; // - S_LEFT
            Sint32 worldy = my + level->level_visuals().topy - og::runtime::current_session->myscreen_->viewob[0]->yloc; // - S_UP
            
            walker* under_cursor = nullptr;
            if(!dragging && !rect_selecting)
            {
                // Did we start dragging a selected object?
                under_cursor = get_object(worldx, worldy);
                
                walker* got_one = nullptr;
                for(auto& sel : selection)
                {
                    if(sel.target == under_cursor)
                    {
                        got_one = under_cursor;
                        break;
                    }
                }
                under_cursor = got_one;
            }
            
            if((dragging || under_cursor != nullptr) && selection.size() > 0)
            {
                // Drag the selected objects
                dragging = true;
                for(auto& sel : selection)
                {
                    walker* w = sel.get_object(&edited_level());
                    if(w != nullptr)
                    {
                        w->setxy(w->xpos() + dx, w->ypos() + dy);

                        // Update selection position
                        sel.x = w->xpos();
                        sel.y = w->ypos();
                    }
                }
            }
            
            if(!dragging)
            {
                // Select with a rectangle
                const float worldx_f = static_cast<float>(mx + level->level_visuals().topx - og::runtime::current_session->myscreen_->viewob[0]->xloc);
                const float worldy_f = static_cast<float>(my + level->level_visuals().topy - og::runtime::current_session->myscreen_->viewob[0]->yloc);
                if(!rect_selecting)
                {
                    selection_rect.x = worldx_f;
                    selection_rect.y = worldy_f;
                    selection_rect.w = 1;
                    selection_rect.h = 1;
                    rect_selecting = true;
                }
                
                selection_rect.w = worldx_f - selection_rect.x;
                selection_rect.h = worldy_f - selection_rect.y;
                
            }
        }
    }
}

bool is_in_selection(walker* w, const std::vector<SelectionInfo>& selection)
{
    for(const SelectionInfo& e : selection)
    {
        if(e.target == w)
            return true;
    }
    return false;
}

// Make sure to use reset_mode_buttons() after this
void add_contained_objects_to_selection(GameWorld& level, const Rectf& area, std::vector<SelectionInfo>& selection)
{
    for(auto& uptr : level.oblist)
	{
	    walker* w = uptr.get();
		if(w && area.contains(w->xpos() + w->sizex()/2, w->ypos() + w->sizey()/2))
		{
		    if(!is_in_selection(w, selection))
                selection.push_back(SelectionInfo(w));
		}
	}

    for(auto& uptr : level.fxlist)
	{
	    walker* w = uptr.get();
		if(w && area.contains(w->xpos() + w->sizex()/2, w->ypos() + w->sizey()/2))
		{
		    if(!is_in_selection(w, selection))
                selection.push_back(SelectionInfo(w));
		}
	}

    for(auto& uptr : level.weaplist)
	{
	    walker* w = uptr.get();
		if(w && area.contains(w->xpos() + w->sizex()/2, w->ypos() + w->sizey()/2))
		{
		    if(!is_in_selection(w, selection))
                selection.push_back(SelectionInfo(w));
		}
	}
}


void LevelEditorData::mouse_up(int mx, int my, int old_mx, int old_my, bool& done)
{
    if(dragging)
    {
        dragging = false;
        return;
    }
    
    bool mouse_on_menu = mouse_on_menus(mx, my);
    bool old_mouse_on_menu = mouse_on_menus(old_mx, old_my);
    bool on_menu = mouse_on_menu && old_mouse_on_menu;
    bool off_menu = !mouse_on_menu && !old_mouse_on_menu;
    
    // Clicking on menu items
    if(on_menu)
    {
        // FILE
        if(activate_sub_menu_button(mx, my, current_menu, fileButton, true))
        {
            std::set<SimpleButton*> s;
            s.insert(&fileCampaignButton);
            s.insert(&fileLevelButton);
            s.insert(&fileQuitButton);
            current_menu.push_back(std::make_pair(&fileButton, s));
        }
        // Campaign >
        else if(activate_sub_menu_button(mx, my, current_menu, fileCampaignButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&fileCampaignNewButton);
            s.insert(&fileCampaignLoadButton);
            s.insert(&fileCampaignSaveButton);
            s.insert(&fileCampaignSaveAsButton);
            current_menu.push_back(std::make_pair(&fileCampaignButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, fileCampaignNewButton))
        {
            // Confirm if unsaved
            bool cancel = false;
            if (eds().levelchanged || eds().campaignchanged)
            {
                cancel = !yes_or_no_prompt("New Campaign", "Discard unsaved changes?", false);
            }
            
            
            if(!cancel)
            {
                // Ask for campaign ID
                std::string campaign_id = "com.example.new_campaign";
                if(prompt_for_string("New Campaign", campaign_id))
                {
                    // TODO: Check if campaign already exists and prompt the user to overwrite
                    if(does_campaign_exist(campaign_id) && !yes_or_no_prompt("Overwrite?", "Overwrite existing campaign with that ID?", false))
                    {
                        cancel = true;
                    }
                    
                    if(!cancel)
                    {
                        if(create_new_campaign(campaign_id))
                        {
                            
                            // Load campaign data for the editor
                            if(loadCampaign(campaign_id))
                            {
                                // Mount new campaign
                                (void)unmount_campaign_package_with_error(get_mounted_campaign());
                                (void)mount_campaign_package_with_error(campaign_id);

                                // Load first scenario
                                std::list<int> levels = list_levels();
                                
                                if(levels.size() > 0)
                                {
                                    // #162: no reload here — LevelRuntimeData::load()
                                    // wires entity services on entry, and the SDL
                                    // wiring chokepoint reloads a stale loader. The
                                    // no-levels branch keeps the OLD level's walkers
                                    // alive and deliberately leaves the loader stale.
                                    loadLevel(levels.front());
                                    // Update minimap
                                    restart_minimap();
                                    timed_dialog("Campaign created.");
                                    eds().campaignchanged = 0;
                                    eds().levelchanged = 0;
                                }
                                else
                                {
                                    timed_dialog("Campaign has no scenarios!");
                                    eds().redraw = 1;
                                }
                            }
                            else
                            {
                                timed_dialog("Failed to load new campaign.");
                                eds().redraw = 1;
                            }
                        }
                        else
                        {
                            timed_dialog("Failed to create new campaign.");
                            eds().redraw = 1;
                        }
                    }
                }
                
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileCampaignLoadButton))
        {
            // Pick a campaign, then load it and load the first level
            eds().redraw = 1;
            bool cancel = false;
            if(eds().campaignchanged)
            {
                cancel = !yes_or_no_prompt("Load Campaign", "Discard unsaved changes?", false);
            }
            
            if(!cancel)
            {
                CampaignResult result = pick_campaign(nullptr, true);
                if(result.id.size() > 0)
                {
                    if(loadCampaign(result.id))
                    {
                        (void)unmount_campaign_package_with_error(get_mounted_campaign());
                        (void)mount_campaign_package_with_error(result.id);
                        eds().campaignchanged = 0;
                    }
                    else
                    {
                        timed_dialog("Failed to load campaign.");
                        cancel = true;
                    }
                    
                    if(!cancel)
                    {
                        og::runtime::current_session->myscreen_->clearbuffer();
                        // Prompt to load starting level.  If we don't, then the user can transfer levels between campaigns here.
                        bool load_first_level = yes_or_no_prompt("Load Campaign", "Load first level?", false);
                        if(load_first_level && eds().levelchanged)
                        {
                            load_first_level = yes_or_no_prompt("Load Level", "Discard unsaved changes?", false);
                        }
                        
                        if(load_first_level)
                        {
                            // #162: no reload here — LevelRuntimeData::load()
                            // wires entity services on entry and the SDL wiring
                            // chokepoint reloads a stale loader, so the rebuild
                            // gets fresh sprites either way. Declining the prompt
                            // keeps the OLD campaign's level open (cross-campaign
                            // level transfer) with live walkers still borrowing
                            // the loader's pixel buffers, so the loader
                            // deliberately stays stale until a load or re-entry.
                            // Load first scenario
                            if(loadLevel(result.first_level))
                            {
                                // Update minimap
                                restart_minimap();
                                timed_dialog("Campaign loaded.");
                                eds().levelchanged = 0;
                            }
                            else
                            {
                                timed_dialog("Failed to load first level.");
                            }
                        }
                        else
                            timed_dialog("Campaign loaded.");
                    }
                }
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileCampaignSaveButton))
        {
            if(saveCampaign())
            {
                timed_dialog("Campaign saved.");
                eds().campaignchanged = 0;
                eds().redraw = 1;
            }
            else
            {
                timed_dialog("Failed to save campaign.");
                eds().redraw = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileCampaignSaveAsButton))
        {
            CampaignResult result = pick_campaign(nullptr, true);
            if(result.id.size() > 0)
            {
                std::list<std::string> campaigns = list_campaigns();
                if(std::find(campaigns.begin(), campaigns.end(), result.id) == campaigns.end()
                    || yes_or_no_prompt("Overwrite", "Overwrite existing campaign?", false))
                {
                    if(saveCampaignAs(result.id))
                    {
                        timed_dialog("Campaign saved.");
                        eds().campaignchanged = 0;
                        eds().redraw = 1;
                    }
                    else
                    {
                        timed_dialog("Failed to save campaign.");
                        eds().redraw = 1;
                    }
                }
            }
        }
        // Level >
        else if(activate_sub_menu_button(mx, my, current_menu, fileLevelButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&fileLevelNewButton);
            s.insert(&fileLevelLoadButton);
            s.insert(&fileLevelSaveButton);
            s.insert(&fileLevelSaveAsButton);
            current_menu.push_back(std::make_pair(&fileLevelButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, fileLevelNewButton))
        {
            // Confirm if unsaved
            bool cancel = false;
            if (eds().levelchanged)
            {
                cancel = !yes_or_no_prompt("Load Level", "Discard unsaved changes?", false);
            }
            
            if(!cancel)
            {
                // New level (a lone one: clearing the entry level drops its
                // mission). It takes the entry level's number, so the next
                // save deletes the files of the interior levels as it does
                // those of levels taken out: no mission would reach them.
                // A mission opened from inside another holds that one's
                // levels; they stay, and saving over the opened number still
                // cuts its links, so the save still asks.
                if (!saving_cuts_links)
                {
                    for (int index = 1; index < og::mission::level_count(level->world()); ++index)
                        removed_levels.emplace_back(
                            og::mission::level_at(level->world(), index)->id,
                            member_metadata[static_cast<std::size_t>(index - 1)].grid_file);
                }
                level->clear();
                level->create_new_grid();
                eds().current_level = 0;
                member_metadata.clear();
                selection.clear();
                restart_minimap();
                eds().levelchanged = 1;
                eds().redraw = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileLevelLoadButton))
        {
            // Confirm if unsaved
            bool cancel = false;
            if (eds().levelchanged)
            {
                cancel = !yes_or_no_prompt("Load Level", "Discard unsaved changes?", false);
            }
            
            if(!cancel)
            {
                // Browse for the level to load
                int id = pick_level(og::runtime::current_session->myscreen_, level->world().id, true);
                // Don't bother loading the level if it is the same, unchanged level
                if(id >= 0 && (eds().levelchanged || id != level->world().id))
                {
                    if(loadLevel(id))
                    {
                        timed_dialog("Level loaded.");
                        eds().levelchanged = 0;
                        eds().redraw = 1;
                    }
                    else
                    {
                        timed_dialog("Failed to load level.");
                        eds().redraw = 1;
                    }
                    
                    restart_minimap();
                    eds().redraw = 1;
                }
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileLevelSaveButton))
        {
            if(saveLevel())
            {
                timed_dialog("Level saved.");
                eds().redraw = 1;
                eds().levelchanged = 0;
            }
            else
            {
                timed_dialog("Save failed.");
                eds().redraw = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileLevelSaveAsButton))
        {
            int id = pick_level(og::runtime::current_session->myscreen_, level->world().id, true);
            
            const std::string refusal =
                (id >= 0 && id != level->world().id) ? save_as_refusal(level->world(), id)
                                                     : std::string();
            if(!refusal.empty())
            {
                const std::string message = refusal + " Choose another number.";
                popup_dialog("Save As", message.c_str());
                eds().redraw = 1;
            }
            else if(id >= 0 && id != level->world().id)
            {
                // Every level file counts, interior levels included.
                const std::vector<int> levels = list_all_level_numbers();
                if(std::find(levels.begin(), levels.end(), id) == levels.end()
                    || yes_or_no_prompt("Overwrite", "Overwrite existing level?", false))
                {
                    if(saveLevelAs(id))
                    {
                        timed_dialog("Level saved.");
                        eds().redraw = 1;
                        eds().levelchanged = 0;
                    }
                    else
                    {
                        timed_dialog("Save failed.");
                        eds().redraw = 1;
                    }
                }
            }
        }
        else if(activate_menu_choice(mx, my, *this, fileQuitButton))
        {
            if((!eds().levelchanged && !eds().campaignchanged)
                || yes_or_no_prompt("Exit", "Quit without saving?", false))
            {
                done = true;
            }
        }
        // CAMPAIGN
        else if(activate_sub_menu_button(mx, my, current_menu, campaignButton, true))
        {
            std::set<SimpleButton*> s;
            s.insert(&campaignInfoButton);
            s.insert(&campaignProfileButton);
            s.insert(&campaignDetailsButton);
            s.insert(&campaignValidateButton);
            current_menu.push_back(std::make_pair(&campaignButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, campaignInfoButton))
        {
            std::string buf = std::format("{}\nID: {}\nTitle: {}\nVersion: {}\nAuthors: {}\nContributors: {}\nSugg. Power: {}\nFirst level: {}",
                        (eds().campaignchanged? "(unsaved)" : ""), campaign->id, campaign->title, campaign->version, campaign->authors, campaign->contributors, campaign->suggested_power, campaign->first_level);
            popup_dialog("Campaign Info", buf.c_str());
        }
        // Profile >
        else if(activate_sub_menu_button(mx, my, current_menu, campaignProfileButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&campaignProfileTitleButton);
            s.insert(&campaignProfileDescriptionButton);
            //s.insert(&campaignProfileIconButton);
            s.insert(&campaignProfileAuthorsButton);
            s.insert(&campaignProfileContributorsButton);
            current_menu.push_back(std::make_pair(&campaignProfileButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, campaignProfileTitleButton))
        {
            std::string title = campaign->title;
            if(prompt_for_string("Campaign Title", title))
            {
                campaign->title = title;
                eds().campaignchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, campaignProfileDescriptionButton))
        {
            std::list<std::string> desc = campaign->description;
            if(prompt_for_string_block("Campaign Description", desc))
            {
                campaign->description = desc;
                eds().campaignchanged = 1;
            }
            eds().redraw = 1;
        }
        else if(activate_menu_choice(mx, my, *this, campaignProfileIconButton))
        {
            popup_dialog("Edit Icon", "Not yet implemented.");
        }
        else if(activate_menu_choice(mx, my, *this, campaignProfileAuthorsButton))
        {
            std::string authors = campaign->authors;
            if(prompt_for_string("Campaign Authors", authors))
            {
                campaign->authors = authors;
                eds().campaignchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, campaignProfileContributorsButton))
        {
            std::string contributors = campaign->contributors;
            if(prompt_for_string("Campaign Contributors", contributors))
            {
                campaign->contributors = contributors;
                eds().campaignchanged = 1;
            }
        }
        // Details >
        else if(activate_sub_menu_button(mx, my, current_menu, campaignDetailsButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&campaignDetailsVersionButton);
            s.insert(&campaignDetailsSuggestedPowerButton);
            s.insert(&campaignDetailsFirstLevelButton);
            current_menu.push_back(std::make_pair(&campaignDetailsButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, campaignDetailsVersionButton))
        {
            std::string version = campaign->version;
            if(prompt_for_string("Campaign Version", version))
            {
                campaign->version = version;
                eds().campaignchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, campaignDetailsSuggestedPowerButton))
        {
            std::string power = std::format("{}", campaign->suggested_power);
            if(prompt_for_string("Suggested Power", power))
            {
                campaign->suggested_power = toInt(power);
                eds().campaignchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, campaignDetailsFirstLevelButton))
        {
            std::string level_str = std::format("{}", campaign->first_level);
            if(prompt_for_string("First Level", level_str))
            {
                campaign->first_level = toInt(level_str);
                eds().campaignchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, campaignValidateButton))
        {
            std::list<int> levels = list_levels();
            std::set<int> connected;
            std::list<std::string> problems;
            
            // Are the levels all connected to the first level?
            int current_level = campaign->first_level;
            get_connected_level_exits(current_level, levels, connected, problems);
            
            for(auto lvl : levels)
            {
                if(connected.find(lvl) == connected.end())
                {
                    problems.push_back(std::format("Level {} is not connected.", lvl));
                }
            }
            
            // Get ready to show the user the problems
            std::string buf;
            if(problems.size() == 0)
            {
                buf = "No problems!";
            }
            else
            {
                // Only show the first 6 problems and "More problems..."
                if(problems.size() > 6)
                {
                    int num_over = static_cast<int>(problems.size()) - 6;
                    while(problems.size() > 6)
                        problems.pop_back();
                    problems.push_back(std::format("{} more problems...", num_over));
                }

                // Put all the problems together for the printer
                for(auto& prob : problems)
                {
                    buf += prob;
                    buf += "\n";
                }
            }

            // Show user the problems
            popup_dialog("Validate Campaign", buf.c_str());
        }
        // LEVEL
        else if(activate_sub_menu_button(mx, my, current_menu, levelButton, true))
        {
            std::set<SimpleButton*> s;
            s.insert(&levelInfoButton);
            s.insert(&levelProfileButton);
            s.insert(&levelDetailsButton);
            s.insert(&levelGoalsButton);
            s.insert(&levelResmoothButton);
            s.insert(&levelDeleteTerrainButton);
            s.insert(&levelDeleteObjectsButton);
            current_menu.push_back(std::make_pair(&levelButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, levelInfoButton))
        {
            const GameWorld& edited = edited_level();
            std::string buf = std::format("{}\nID number: {}\nTitle: {}\nSize: {}x{}",
                     (eds().levelchanged? "(unsaved)" : ""), edited.id, edited.title, edited.grid.w, edited.grid.h);
            popup_dialog("Level Info", buf.c_str());
        }
        // Profile >
        else if(activate_sub_menu_button(mx, my, current_menu, levelProfileButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&levelProfileTitleButton);
            s.insert(&levelProfileDescriptionButton);
            current_menu.push_back(std::make_pair(&levelProfileButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, levelProfileTitleButton))
        {
            std::string title = edited_level().title;
            if(prompt_for_string("Level Title", title))
            {
                edited_level().title = title;
                eds().levelchanged = 1;
            }
        }
        else if(activate_menu_choice(mx, my, *this, levelProfileDescriptionButton))
        {
            std::list<std::string> desc = edited_description();
            if(prompt_for_string_block("Level Description", desc))
            {
                edited_description() = desc;
                eds().levelchanged = 1;
            }
            eds().redraw = 1;
        }
        // Details >
        else if(activate_sub_menu_button(mx, my, current_menu, levelDetailsButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&levelDetailsMapSizeButton);
            s.insert(&levelDetailsParValueButton);
            s.insert(&levelDetailsTimeLimitButton);
            current_menu.push_back(std::make_pair(&levelDetailsButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, levelDetailsMapSizeButton))
        {
            // Using two prompts sequentially
            
            std::string width = std::format("{}", edited_level().grid.w);
            std::string height = std::format("{}", edited_level().grid.h);
            
            if(prompt_for_string("Map Width", width))
            {
                int w = toInt(width);
                int h;
                
                if(prompt_for_string( "Map Height", height))
                {
                    h = toInt(height);
                    
                    // Validate here so we can tell the user
                    // Size is limited to one byte in the file format
                    if(w < 3 || h < 3 || w > 255 || h > 255)
                    {
                        std::string errmsg = std::string("Can't resize grid to ") + std::to_string(w) + "x" + std::to_string(h) + "\n";
                        if(w < 3)
                            errmsg += "Width is too small.\n";
                        if(h < 3)
                            errmsg += "Height is too small.\n";
                        if(w > 255)
                            errmsg += "Width is too big (max 255).\n";
                        if(h > 255)
                            errmsg += "Height is too big (max 255).\n";

                        popup_dialog("Resize Map", errmsg.c_str());
                    }
                    else
                    {
                        if((w >= edited_level().grid.w && h >= edited_level().grid.h)
                            || !are_objects_outside_area(edited_level(), 0, 0, w, h)
                            || yes_or_no_prompt("Resize Map", "Delete objects outside of map?", false))
                        {
                            // Now change it
                            edited_level().resize_grid(w, h);
                            // Decor planes don't survive a resize (see
                            // drop_mismatched_decor_planes).
                            drop_mismatched_decor_planes();

                            // Reset the minimap
                            restart_minimap();
                            
                            draw(og::runtime::current_session->myscreen_);
                            og::runtime::current_session->myscreen_->refresh();
                            
                            std::string resize_msg = std::format("Resized map to {}x{}", edited_level().grid.w, edited_level().grid.h);
                            timed_dialog(resize_msg.c_str());
                            eds().redraw = 1;
                            eds().levelchanged = 1;
                        }
                        else
                        {
                            timed_dialog("Resize canceled.");
                            eds().redraw = 1;
                        }
                    }
                }
                else
                {
                    timed_dialog("Resize canceled.");
                    eds().redraw = 1;
                }
            }
            else
            {
                timed_dialog("Resize canceled.");
                eds().redraw = 1;
            }
        }
        // Goals >
        else if(activate_sub_menu_button(mx, my, current_menu, levelGoalsButton))
        {
            std::set<SimpleButton*> s;
            s.insert(&levelGoalsEnemiesButton);
            s.insert(&levelGoalsGeneratorsButton);
            s.insert(&levelGoalsNPCsButton);
            current_menu.push_back(std::make_pair(&levelGoalsButton, s));
        }
        else if(activate_menu_toggle_choice(mx, my, *this, levelGoalsEnemiesButton))
        {
            level->world().type ^= GameWorld::TYPE_CAN_EXIT_WHENEVER;
            update_menu_buttons();
        }
        else if(activate_menu_toggle_choice(mx, my, *this, levelGoalsGeneratorsButton))
        {
            level->world().type ^= GameWorld::TYPE_MUST_DESTROY_GENERATORS;
            update_menu_buttons();
        }
        else if(activate_menu_toggle_choice(mx, my, *this, levelGoalsNPCsButton))
        {
            level->world().type ^= GameWorld::TYPE_MUST_PROTECT_NAMED_NPCS;
            update_menu_buttons();
        }
        else if(activate_menu_choice(mx, my, *this, levelDetailsParValueButton))
        {
            std::string par = std::format("{}", level->world().par_value);
            if(prompt_for_string("Par Value (num)", par))
            {
                int v = toInt(par);
                if(v > 0)
                {
                    level->world().par_value = static_cast<short>(v);
                    eds().levelchanged = 1;
                }
            }
        }
        else if(activate_menu_choice(mx, my, *this, levelDetailsTimeLimitButton))
        {
            std::string par = std::format("{}", level->world().time_bonus_limit);
            if(prompt_for_string("Time Bonus Limit (num)", par))
            {
                int v = toInt(par);
                if(v > 0)
                {
                    level->world().time_bonus_limit = static_cast<short>(v);
                    eds().levelchanged = 1;
                }
            }
        }
        else if(activate_menu_choice(mx, my, *this, levelResmoothButton))
        {
            resmooth_terrain();
            eds().levelchanged = 1;
            eds().redraw = 1;
        }
        else if(activate_menu_choice(mx, my, *this, levelDeleteTerrainButton))
        {
            if(yes_or_no_prompt("Clear Terrain", "Delete all terrain?", false))
            {
                clear_terrain();
                refresh_minimap();
                eds().levelchanged = 1;
            }
            eds().redraw = 1;
        }
        else if(activate_menu_choice(mx, my, *this, levelDeleteObjectsButton))
        {
            if(yes_or_no_prompt("Clear Objects", "Delete all objects?", false))
            {
                // The objects of the level edited; the mission keeps its
                // other levels and theirs.
                edited_level().delete_level_objects();
                selection.clear();
                refresh_minimap();
                eds().levelchanged = 1;
            }
            eds().redraw = 1;
        }
        // MODE
        else if(activate_sub_menu_button(mx, my, current_menu, modeButton, true))
        {
            std::set<SimpleButton*> s;
            s.insert(&modeTerrainButton);
            s.insert(&modeObjectButton);
            s.insert(&modeSelectButton);
            current_menu.push_back(std::make_pair(&modeButton, s));
        }
        else if(activate_menu_choice(mx, my, *this, modeTerrainButton))
        {
            mode = Mode::Terrain;
            modeButton.label = "Edit (Terrain)";
            reset_mode_buttons();
        }
        else if(activate_menu_choice(mx, my, *this, modeObjectButton))
        {
            mode = Mode::Object;
            modeButton.label = "Edit (Objects)";
            reset_mode_buttons();
        }
        else if(activate_menu_choice(mx, my, *this, modeSelectButton))
        {
            mode = Mode::Select;
            modeButton.label = "Edit (Select)";
            reset_mode_buttons();
        }
        else
        {
            // Check mode-specific buttons
            for(auto* btn : mode_buttons)
            {
                if(btn->contains(mx, my))
                {
                    activate_mode_button(btn);
                    eds().redraw = 1;
                    break;
                }
            }
            
        }
    }
    else
    {
        // Either press or release was off of the menus
        // Close open menus
        if(current_menu.size() > 0)
        {
            current_menu.clear();
        }
    }
    
    if(off_menu)
    {
        // Clicked and released off the menu
        
        // Zardus: ADD: can move map by clicking on minimap
        if ((mode != Mode::Select || (!rect_selecting && !dragging)) && mx > og::runtime::current_session->myscreen_->viewob[0]->endx - myradar.xview - 4
                && my > og::runtime::current_session->myscreen_->viewob[0]->endy - myradar.yview - 4
                && mx < og::runtime::current_session->myscreen_->viewob[0]->endx - 4 && my < og::runtime::current_session->myscreen_->viewob[0]->endy - 4)
        {
            // Radar clicking is done by holding (in the level_editor function
        }
        else  // in the main window
        {
            Sint32 windowx = mx + level->level_visuals().topx - og::runtime::current_session->myscreen_->viewob[0]->xloc; // - S_LEFT
            Sint32 windowy = my + level->level_visuals().topy - og::runtime::current_session->myscreen_->viewob[0]->yloc; // - S_UP
            if (object_brush.snap_to_grid)
            {
                windowx -= (windowx%GRID_SIZE);
                windowy -= (windowy%GRID_SIZE);
            }

            if (mode == Mode::Select)
            {
                walker* newob = nullptr;
                
                if(rect_selecting && (fabs(selection_rect.w) > 15 || fabs(selection_rect.h) > 15))
                {
                    rect_selecting = false;
                    
                    // Select guys in the rectangle
                    if(!og::runtime::current_session->keystates_[KEYSTATE_LCTRL] && !og::runtime::current_session->keystates_[KEYSTATE_RCTRL])
                        selection.clear();
                    add_contained_objects_to_selection(edited_level(), selection_rect, selection);
                    reset_mode_buttons();
                }
                else if (og::runtime::current_session->keystates_[KEYSTATE_r]) // (re)name the current object
                {
                    newob = edited_level().add_ob(Order::Living, FAMILY_ELF);
                    newob->setxy(windowx, windowy);
                    if (some_hit(windowx, windowy, newob, edited_level()))
                    {
                        std::string name = newob->collide_ob()->stats()->name;
                        if(prompt_for_string("Rename", name))
                        {
                            newob->collide_ob()->stats()->name = name;
                            eds().levelchanged = 1;
                        }
                    }
                    edited_level().remove_ob(newob);
                }
                else // select this object
                {
                    rect_selecting = false;
                    if(mx < 245-4 || my > L_D(7)-2)
                    {
                        newob = edited_level().add_ob(Order::Living, FAMILY_ELF);
                        newob->setxy(windowx, windowy);
                        if (some_hit(windowx, windowy, newob, edited_level()))
                        {
                            // Clicked on a guy
                            walker* w = newob->collide_ob();
                            if(og::runtime::current_session->keystates_[KEYSTATE_LCTRL] || og::runtime::current_session->keystates_[KEYSTATE_RCTRL])
                            {
                                // Select/deselect another guy
                                bool deselected = false;
                                for(std::vector<SelectionInfo>::iterator e = selection.begin(); e != selection.end(); e++)
                                {
                                    // Identify the guy.  Not the best way...
                                    if(e->x == w->xpos() && e->y == w->ypos() && e->w == w->sizex() && e->h == w->sizey())
                                    {
                                        deselected = true;
                                        selection.erase(e);
                                        break;
                                    }
                                }
                                if(!deselected)
                                    selection.push_back(SelectionInfo(w));
                            }
                            else
                            {
                                // Choose a single guy
                                selection.clear();
                                selection.push_back(SelectionInfo(w));
                            }
                        }
                        else if(!(og::runtime::current_session->keystates_[KEYSTATE_LCTRL] || og::runtime::current_session->keystates_[KEYSTATE_RCTRL]))
                            selection.clear();  // Deselect if not trying to grab more
                        
                        edited_level().remove_ob(newob);

                        reset_mode_buttons();
                    }
                }  // end of info mode
            }
            else if (mode == Mode::Object)
            {
                if (mx >= S_RIGHT && my >= PIX_TOP && my <= PIX_BOTTOM)
                {
                    //windowx = (mx - PIX_LEFT) / GRID_SIZE;
                    windowx = (mx-S_RIGHT) / GRID_SIZE;
                    windowy = (my - PIX_TOP) / GRID_SIZE;
                    const int pane_size = static_cast<int>(object_pane().size());
                    if(pane_size > 0)
                    {
                        const int index = (windowx + ((windowy+eds().rowsdown) * PIX_OVER)) % pane_size;
                        object_brush.order = object_pane()[static_cast<std::size_t>(index)].order;
                        object_brush.family = object_pane()[static_cast<std::size_t>(index)].family;
                        // The brush order decides whether "Delay" is offered.
                        reset_mode_buttons();
                    }
                } // end of background grid window
                else if(mx < 245-4 || my > L_D(7)-2)
                {
                    walker* newob = nullptr;
                    if(!object_brush.picking)
                    {
                        // Create new object here (apply brush)
                        eds().levelchanged = 1;
                        newob = edited_level().add_ob(object_brush.order, object_brush.family);
                        newob->setxy(windowx, windowy);
                        newob->set_team_num(static_cast<unsigned char>(object_brush.team));
                        newob->stats()->set_level(object_brush.level);
                        // Stamp the brush's wave delay so a whole group is
                        // placed already delayed. Weapons/treasures never
                        // carry one (see editor_order_supports_spawn_delay).
                        if(editor_order_supports_spawn_delay(object_brush.order))
                            newob->set_spawn_delay(static_cast<std::uint16_t>(object_brush.spawn_delay));
                        newob->set_dead(0); // just in case
                        newob->set_collide_ob(nullptr);
                        // Is there already something there?
                        if ( object_brush.snap_to_grid && some_hit(windowx, windowy, newob, edited_level()))
                        {
                            if (newob)
                            {
                                edited_level().remove_ob(newob);
                                newob = nullptr;
                            }
                        }  // end of failure to put guy
                        else if(!object_brush.snap_to_grid)
                        {
                            // Preserve the editor's one-shot scenery/UI
                            // transaction. A bare World present here would
                            // make all crisp chrome disappear during the
                            // mouse-release wait below.
                            draw(og::runtime::current_session->myscreen_);
                            og::runtime::current_session->myscreen_->refresh();
                            eds().start_time_s = query_timer();
                            MouseState& mymouse = query_mouse_no_poll();
                            while ( mymouse.left && (query_timer()-eds().start_time_s) < 36 )
                            {
                                og::input_native::sleep_ms(1);
                                mymouse = query_mouse();
                            }
                            eds().levelchanged = 1;
                        }
                    }
                    else
                    {
                        pick_by_mouse(mx, my);
                        object_brush.picking = false;
                        pickerButton.set_colors_normal();
                        // Picking can change the brush order, which decides
                        // whether "Delay" is offered.
                        reset_mode_buttons();
                    }
                }
            }  // end of putting a guy
            if (mode == Mode::Terrain)
            {
                if (mx >= S_RIGHT && my >= PIX_TOP && my <= PIX_BOTTOM)
                {
                    //windowx = (mx - PIX_LEFT) / GRID_SIZE;
                    windowx = (mx-S_RIGHT) / GRID_SIZE;
                    windowy = (my - PIX_TOP) / GRID_SIZE;
                    if(eds().decor_mode)
                    {
                        // Decor pane: same cell layout, indexed into the decor
                        // registry (entry 0 = eraser). Mirrors display_panel.
                        terrain_brush.decor =
                            (windowx + ((windowy + eds().rowsdown) * PIX_OVER))
                            % static_cast<Sint32>(DECOR_MAX);
                    }
                    else
                    {
                        terrain_brush.terrain = backgrounds()[
                            static_cast<std::size_t>((windowx + ((windowy + eds().rowsdown) * PIX_OVER))
                            % static_cast<Sint32>(backgrounds().size()))];
                        terrain_brush.terrain %= NUM_BACKGROUNDS;
                    }
                } // end of background grid window
                else
                {
                    windowx /= GRID_SIZE;  // get the map position ..
                    windowy /= GRID_SIZE;
                    
                    // Terrain painting is done by holding in level_editor()
                    
                    if(terrain_brush.picking)
                    {
                        // Set brush to the grid tile
                        pick_by_mouse(mx, my);
                        terrain_brush.picking = false;
                        pickerButton.set_colors_normal();
                    }
                }
            }  // end of setting grid square
        } // end of main window
    }
}

void LevelEditorData::pick_by_mouse(int mx, int my)
{
    Sint32 windowx = mx + level->level_visuals().topx - og::runtime::current_session->myscreen_->viewob[0]->xloc; // - S_LEFT
    Sint32 windowy = my + level->level_visuals().topy - og::runtime::current_session->myscreen_->viewob[0]->yloc; // - S_UP
    
    // Set brush to the grid tile
    if(mode == Mode::Terrain)
    {
        // Snap to grid
        windowx -= (windowx%GRID_SIZE);
        windowy -= (windowy%GRID_SIZE);
        
        // Reduce to array dims
        windowx /= GRID_SIZE;
        windowy /= GRID_SIZE;

        // Get tile from grid array
        if(is_in_grid(windowx, windowy))
        {
            if(eds().decor_mode)
                terrain_brush.decor = get_decor(windowx, windowy);
            else
                terrain_brush.terrain = get_terrain(windowx, windowy);
        }
    }
    else if(mode == Mode::Object)
    {
        // Snap to grid
        if (object_brush.snap_to_grid)
        {
            windowx -= (windowx%GRID_SIZE);
            windowy -= (windowy%GRID_SIZE);
        }
        
        // Get object from level
        walker* w = get_object(windowx, windowy);
        if(w != nullptr)
        {
            object_brush.set(w);
        }
    }
}


bool LevelEditorData::is_in_grid(int x, int y)
{
    const PixieData& g = edited_level().grid;
    return (x >= 0 && y >= 0 && x < g.w && y < g.h);
}

unsigned char LevelEditorData::get_terrain(int x, int y)
{
    if(!is_in_grid(x, y))
        return 0;

    // Grid bytes come from untrusted scenario files and are not clamped on load
    // (the renderer guards tile_index < PIX_MAX, so out-of-range tiles survive).
    // Clamp here so a poisoned tile can never become an out-of-bounds pixdata[] index.
    const PixieData& g = edited_level().grid;
    unsigned char t = g.data[static_cast<std::size_t>(y*g.w + x)];
    return (t < PIX_MAX) ? t : static_cast<unsigned char>(PIX_GRASS1);
}

void LevelEditorData::set_terrain(int x, int y, unsigned char terrain)
{
    if(!is_in_grid(x, y))
        return;

    PixieData& g = edited_level().grid;
    g.data[static_cast<std::size_t>(y*g.w + x)] = terrain;
}

// Decor byte at a cell of the edited level's decor plane (0 when the plane
// is unallocated / out of range). Out-of-registry bytes clamp to 0 — same
// hostile-file hardening posture as get_terrain's PIX_MAX clamp.
unsigned char LevelEditorData::get_decor(int x, int y)
{
    if(!is_in_grid(x, y))
        return DECOR_NONE;

    const PixieData& dp = edited_level().decor;
    if(!dp.valid())
        return DECOR_NONE;
    const PixieData& g = edited_level().grid;
    if(dp.w != g.w || dp.h != g.h)
        return DECOR_NONE; // stale plane (e.g. after a resize) — treat as empty
    const unsigned char d = dp.data[static_cast<std::size_t>(y*dp.w + x)];
    return (d < DECOR_MAX) ? d : static_cast<unsigned char>(DECOR_NONE);
}

// Paint a decor id (DECOR_NONE = erase) onto the edited level's decor plane.
// The plane is allocated lazily on the first real paint (an erase on a level
// with no plane stays a no-op so decor-free levels keep re-saving
// byte-identical). Decor is refused on TYPE_AIR / Z-stair base cells — decor
// floating over a hole is nonsense, and neither migration nor the generators
// ever produce it. Returns true when a byte was written (callers key
// levelchanged / radar refresh off this).
bool LevelEditorData::set_decor(int x, int y, unsigned char decor_id)
{
    if(!is_in_grid(x, y))
        return false;
    if(decor_id >= DECOR_MAX)
        return false;

    GameWorld& w = edited_level();
    const PixieData& g = w.grid;
    const unsigned char base = g.data[static_cast<std::size_t>(y*g.w + x)];
    if(decor_id != DECOR_NONE &&
       (base == PIX_AIR || base == PIX_ZSTAIR_UP || base == PIX_ZSTAIR_DOWN))
        return false;

    PixieData& dp = w.decor;
    if(dp.valid() && (dp.w != g.w || dp.h != g.h))
        dp.free(); // stale plane from a grid resize — drop it (loader posture)
    if(!dp.valid())
    {
        if(decor_id == DECOR_NONE)
            return false; // nothing to erase; don't allocate a plane
        const std::size_t cells =
            static_cast<std::size_t>(g.w) * static_cast<std::size_t>(g.h);
        auto* buf = new unsigned char[cells];
        std::fill_n(buf, cells, static_cast<unsigned char>(DECOR_NONE));
        dp = PixieData(1, g.w, g.h, buf);
    }
    dp.data[static_cast<std::size_t>(y*dp.w + x)] = decor_id;
    return true;
}

// After a grid resize the decor plane keeps its old dimensions; drop it when
// it no longer matches the edited level's grid (same rule the loader applies
// to dim-mismatched "_dN" files). Cropping would be nicer, but a resize is a
// destructive layout edit already and stale-stride writes are worse.
void LevelEditorData::drop_mismatched_decor_planes()
{
    GameWorld& w = edited_level();
    if (w.decor.valid() && (w.decor.w != w.grid.w || w.decor.h != w.grid.h))
        w.decor.free();
}

walker* LevelEditorData::get_object(int x, int y)
{
    walker* result = nullptr;
    GameWorld& edited = edited_level();
    walker* newob = edited.add_ob(Order::Living, FAMILY_ELF);
    newob->setxy(x, y);
    if (some_hit(x, y, newob, edited))
    {
        result = newob->collide_ob();
    }
    edited.remove_ob(newob);
    return result;
}

#ifdef TESTING
#include "../../../tests/coverage_internal/level_editor_internal.inc"
#endif

std::string get_editor_family_label(Order order, Sint32 family, std::span<const std::string> livings, const char* treasures[], const char* weapons[])
{
    // NUM_FAMILIES bound: `livings` (and the treasure/weapon caption arrays
    // the caller passes) are NUM_FAMILIES-long, so a pack family at a higher
    // id has no slot to read. Widening this is a change to the editor's
    // palette arrays, not to the label lookup, and belongs with the editor's
    // own mod-palette work.
    if(family < 0 || family >= NUM_FAMILIES)
        return "UNKNOWN";

    if (order == Order::Living)
        return livings[static_cast<std::size_t>(family)];
    if (order == Order::Generator)
    {
        // The palette caption rides on the descriptor (editor_label), so a
        // class pack's generator names itself. An unregistered generator gets
        // the struct's default, which is the old `default:` branch.
        const GeneratorFamilyDescriptor* gd =
            get_generator_family_descriptor(family);
        return gd ? gd->editor_label : GeneratorFamilyDescriptor{}.editor_label;
    }
    if (order == Order::Special)
        return "START TILE";
    if (order == Order::Treasure)
        return treasures[family] ? treasures[family] : "UNKNOWN";
    if (order == Order::Weapon)
        return weapons[family] ? weapons[family] : "UNKNOWN";
    return "UNKNOWN";
}

std::string get_editor_level_label(Order order, Sint32 family, Sint32 level)
{
    switch (order)
    {
        case Order::Living:
        case Order::Generator:
            return std::format("LEVEL: {}", level);
        case Order::Treasure:
            if (family == FAMILY_GOLD_BAR || family == FAMILY_SILVER_BAR)
                return std::format("VALUE: {}", level);
            if (family == FAMILY_KEY)
                return std::format("DOOR ID: {}", level);
            if (family == FAMILY_TELEPORTER)
                return std::format("GROUP: {}", level);
            if (family == FAMILY_EXIT)
                return std::format("EXIT TO: {}", level);
            if (family != FAMILY_STAIN)
                return std::format("POWER: {}", level);
            return "";
        case Order::Weapon:
            if (family == FAMILY_DOOR)
                return std::format("DOOR ID: {}", level);
            return std::format("POWER: {}", level);
        default:
            return "";
    }
}

// The three authorable AI policies for a placed Living, as cycled by the
// select-panel "AI >" button: ROAM (ACT_RANDOM), GUARD (ACT_GUARD that wakes
// to pursuit on first clear-LOS foe contact), HOLD (ACT_GUARD +
// guard_hold_post, the classic stationary sentry).
const char* editor_ai_policy_label(char act_type, bool hold_post)
{
    if(act_type != ACT_GUARD) return "ROAM";
    return hold_post ? "HOLD" : "GUARD";
}

// Which placed objects can carry a spawn delay. The level loader only puts
// oblist members to sleep (level_file_io.cpp: weapons and treasures are loaded
// awake whatever their reserved bytes say), but the writer's v9/v10 version
// cascade counts a nonzero spawn_delay anywhere — so authoring a delay on a
// treasure would upgrade the saved file for a field nothing ever reads.
// Order::Special is excluded too: start markers are consumed at level load.
bool editor_order_supports_spawn_delay(Order order)
{
    return order == Order::Living || order == Order::Generator;
}

// Select/object panel line for an authored spawn delay. Kept to 11 characters
// at the widest (65535 ticks) so it fits the 245..315 info box at 6 px/char.
std::string format_editor_spawn_delay_label(int ticks)
{
    return std::format("Delay:{}", ticks);
}

enum class EventType { Handled, Text, Scroll, MouseMotion, MouseDown, MouseUp, KeyDown };

EventType handle_basic_editor_event(const void* native_event)
{
    og::input_native::EventData event{};
    if (!og::input_native::decode_event(native_event, event))
        return EventType::Handled;

    switch (event.type)
    {
    case og::input_native::EventType::Window:
        handle_window_event(native_event);
        return EventType::Handled;
    case og::input_native::EventType::TextInput:
        handle_text_event(native_event);
        return EventType::Text;
    case og::input_native::EventType::MouseWheel:
        handle_mouse_event(native_event);
        return EventType::Scroll;
    case og::input_native::EventType::FingerMotion:
    {
        handle_mouse_event(native_event);
        // Finger deltas are normalized to the complete window. Convert the
        // physical delta through the same aspect-fitted rectangle as the
        // absolute pointer position so bars do not slow one axis.
        const og::CanvasViewport viewport = active_canvas_viewport();
        eds().mouse_motion_x = static_cast<int>(
            event.finger_dx * og::runtime::current_session->window_w_ *
            static_cast<float>(og::runtime::current_session->myscreen_->canvas_w()) /
            static_cast<float>(std::max(1, viewport.w)));
        eds().mouse_motion_y = static_cast<int>(
            event.finger_dy * og::runtime::current_session->window_h_ *
            static_cast<float>(og::runtime::current_session->myscreen_->canvas_h()) /
            static_cast<float>(std::max(1, viewport.h)));
        return EventType::MouseMotion;
    }
    case og::input_native::EventType::FingerUp:
        // handle_mouse_event() ignores finger events, so a finger lift never
        // changes the mouse buttons and names no released button.
        handle_mouse_event(native_event);
        eds().mouse_up_button = 0;
        return EventType::MouseUp;
    case og::input_native::EventType::FingerDown:
        handle_mouse_event(native_event);
        return EventType::MouseDown;
    case og::input_native::EventType::KeyDown:
        handle_key_event(native_event);
        return EventType::KeyDown;
    case og::input_native::EventType::KeyUp:
        handle_key_event(native_event);
        return EventType::Handled;
    case og::input_native::EventType::MouseMotion:
    {
        handle_mouse_event(native_event);
        // Use the same aspect-fitted viewport as position mapping.
        const og::CanvasViewport viewport = active_canvas_viewport();
        eds().mouse_motion_x = static_cast<int>(
            static_cast<float>(event.motion_dx) *
            static_cast<float>(og::runtime::current_session->myscreen_->canvas_w()) /
            static_cast<float>(std::max(1, viewport.w)));
        eds().mouse_motion_y = static_cast<int>(
            static_cast<float>(event.motion_dy) *
            static_cast<float>(og::runtime::current_session->myscreen_->canvas_h()) /
            static_cast<float>(std::max(1, viewport.h)));
        return EventType::MouseMotion;
    }
    case og::input_native::EventType::MouseButtonUp:
        {
            MouseState& mymouse = query_mouse_no_poll();
            int left_state = mymouse.left;
            int right_state = mymouse.right;
            handle_mouse_event(native_event);
            if(left_state != mymouse.left)
                eds().mouse_up_button = MOUSE_LEFT;
            else if(right_state != mymouse.right)
                eds().mouse_up_button = MOUSE_RIGHT;
            else
                eds().mouse_up_button = 0;
        }
        return EventType::MouseUp;
    case og::input_native::EventType::MouseButtonDown:
        handle_mouse_event(native_event);
        return EventType::MouseDown;
    case og::input_native::EventType::JoyAxisMotion:
        handle_joy_event(native_event);
        return EventType::Handled;
    case og::input_native::EventType::JoyButtonDown:
        handle_joy_event(native_event);
        return EventType::Handled;
    case og::input_native::EventType::JoyButtonUp:
        handle_joy_event(native_event);
        return EventType::Handled;
    case og::input_native::EventType::Quit:
        quit(0);
        return EventType::Handled;
    default:
        return EventType::Handled;
    }
}

#define PAN_LIMIT_UP -60
#define PAN_LIMIT_DOWN (GRID_SIZE*data.edited_level().grid.h - 200 + 80)
#define PAN_LIMIT_LEFT -60
#define PAN_LIMIT_RIGHT (GRID_SIZE*data.edited_level().grid.w - 320 + 80)

// eds().pan_left/right/up/down moved into LevelEditorState (per-session via eds())

Sint32 level_editor()
{
    // #237 ownership: the editor is a full-screen entry outside the runner.
    // Its door (run_nested_menu_door, ButtonAction::DoLevelEdit) noted Fade;
    // this scope consumes the note — so it cannot reach the editor's own SET
    // CAMPAIGN browser, a subscreen the rule wants instant — fades the still-
    // open main menu out NOW (before the canvas pin below switches away from
    // the surface that menu is on), fades the editor's first composed frame
    // in at the loop's first present, and fades the editor out at
    // entry_fade.end() after the loop.
    og::ui::LegacyMenuFade entry_fade("level editor");

    static LevelEditorData data;
#ifdef TESTING
    g_level_editor_testing_data = &data;
#endif
    // Refresh radar pointers in case the session's viewscreen was rebuilt
    // since this static was first constructed (avoids a dangling viewscreen*).
    data.myradar.viewscreenp = og::runtime::current_session->myscreen_->viewob[0].get();
    data.myradar.screenp = og::runtime::current_session->myscreen_;
    // The generated-scenario warning is once per level per VISIT: the latch
    // lives in this process-static object, so forget the last visit's.
    data.generated_warned_level = -1;
    data.generated_warned_campaign.clear();

    // The editor is gameplay-view + chrome: it renders the map through the
    // standard viewscreen machinery, so it lives on the WORLD canvas (shared
    // with the UI canvas whenever both are 320x200). Its panel chrome and
    // mouse mapping still use absolute 320x200-era coordinates (local
    // S_RIGHT=245 etc.), so we PIN it to the classic dims for the editor
    // session and restore the zoom-derived dims on exit (follow-up:
    // right-anchor the chrome from canvas_w and drop the pin). The held pin
    // also blocks resize events from growing the canvas mid-editor. Restore
    // the UI canvas for the picker on exit.
    struct EditorCanvasScope final {
        screen* scr_;
        bool pinned_ = false;
        explicit EditorCanvasScope(screen* scr) : scr_(scr)
        {
            const int old_w = scr_->world_canvas_w();
            const int old_h = scr_->world_canvas_h();
            // Hold the pin even when entry already happens to be 320x200.
            // A resize/fullscreen event may arrive while the editor is open;
            // the held pin keeps its absolute-coordinate chrome safe while
            // remembering the new aspect-relative canvas for exit.
            scr_->set_world_canvas_pinned_classic(true);
            pinned_ = true;
            if (scr_->world_canvas_w() != old_w ||
                scr_->world_canvas_h() != old_h)
                scr_->relayout_views();
            TRACE("canvas", "editor_pin_classic %dx%d",
                  scr_->world_canvas_w(), scr_->world_canvas_h());
            scr_->set_active_canvas(CanvasTarget::World);
        }
        ~EditorCanvasScope()
        {
            scr_->set_active_canvas(CanvasTarget::UI);
            if (pinned_)
            {
                const int old_w = scr_->world_canvas_w();
                const int old_h = scr_->world_canvas_h();
                scr_->set_world_canvas_pinned_classic(false);
                if (scr_->world_canvas_w() != old_w ||
                    scr_->world_canvas_h() != old_h)
                    scr_->relayout_views();
                TRACE("canvas", "editor_unpin %dx%d",
                      scr_->world_canvas_w(), scr_->world_canvas_h());
            }
        }
    } editor_canvas_scope(og::runtime::current_session->myscreen_);
    EditorTerrainBrush& terrain_brush = data.terrain_brush;
    EditorObjectBrush& object_brush = data.object_brush;
    
    Mode& mode = data.mode;
    radar& myradar = data.myradar;
    
	Sint32 i,j;
	Sint32 windowx, windowy;
	Sint32 mx, my;
    
    // Initialize palette for cycling
    load_and_set_palette("our.pal", eds().scenpalette);
    backgrounds().assign(kDefaultBackgrounds.begin(), kDefaultBackgrounds.end());
    eds().maxrows = static_cast<std::int32_t>(backgrounds().size() / 4);
    eds().current_level = 0;
    eds().decor_mode = false; // always enter the editor painting base tiles
    
    if(data.reloadCampaign())
        Log("Loaded campaign data successfully.\n");
    else
        Log("Failed to load campaign data.\n");
    
    std::string old_campaign = get_mounted_campaign();
    if(old_campaign.size() > 0)
        (void)unmount_campaign_package_with_error(old_campaign);
    (void)mount_campaign_package_with_error(data.campaign->id);
    // #162: pick up campaign-shipped entity art before any editor level
    // objects or pane previews are built from the loader (the editor's
    // SimpleButtons are text+rects and hold no loader pixies).
    og::runtime::current_session->myscreen_->myloader->reload_graphics_if_stale();


    std::list<int> levels = list_levels();
    if(levels.size() > 0)
    {
        if(data.loadLevel(levels.front()))
        {
            Log("Loaded level data successfully.\n");
        }
        else
            Log("Failed to load level data.\n");
    }
    else
    {
        Log("Campaign has no valid levels!\n");
    }

	eds().redraw = 1;  // Redraw right away
	
	object_pane().clear();
	for(int family_idx = 0; family_idx < NUM_FAMILIES; family_idx++)
    {
        object_pane().push_back(LevelEditorObjectType{
            .order = Order::Living,
            .family = static_cast<unsigned char>(family_idx),
        });
    }
	for(int treasure_idx = 0; treasure_idx < MAX_TREASURE+1; treasure_idx++)
    {
        object_pane().push_back(LevelEditorObjectType{
            .order = Order::Treasure,
            .family = static_cast<unsigned char>(treasure_idx),
        });
    }
	for(int gen_idx = 0; gen_idx < 4; gen_idx++)
    {
        object_pane().push_back(LevelEditorObjectType{
            .order = Order::Generator,
            .family = static_cast<unsigned char>(gen_idx),
        });
    }
    
    object_pane().push_back(LevelEditorObjectType{
        .order = Order::Weapon,
        .family = FAMILY_DOOR,
    });
    object_pane().push_back(LevelEditorObjectType{
        .order = Order::Special,
        .family = FAMILY_RESERVED_TEAM,
    });
	
	// Minimap
		data.restart_minimap();
	
	// GUI
	using std::set;
	using std::pair;
	using std::list;
	
	data.reset_mode_buttons();
	
    MouseState& mymouse = query_mouse_no_poll();
    
    eds().mouse_last_x = static_cast<int>(mymouse.x);
    eds().mouse_last_y = static_cast<int>(mymouse.y);
    
    float cycletimer = 0.0f;
	grab_mouse();
	std::uint32_t last_ticks = og::input_native::ticks_ms();
	std::uint32_t start_ticks = last_ticks;

	// One composer for the editor's frame, called once COLD below and then by
	// the loop's redraw branch. LevelEditorData::draw prepares one
	// smart-smoothed scenery + crisp UI transaction; present only after every
	// layer (including the controller cursor) is complete, because the
	// gameplay overlay is single-use. The first call fades in (#237): the
	// editor's canvas is pinned classic (a shared surface), so it fades the
	// real first frame, not a stale UI image. Later calls present plainly.
	// `data` is function-static, so it is named directly rather than
	// captured (a lambda cannot capture non-automatic storage).
	const auto compose_and_present = [&entry_fade]() {
	    eds().redraw = 0;
	    data.draw(og::runtime::current_session->myscreen_);

	    entry_fade.present_first(*og::runtime::current_session->myscreen_);
	};

	// #237 ownership: whoever fades IN composes first. The loop below polls
	// input before it ever reaches its redraw branch, and a button face
	// presents itself when it is pressed — so on a stretched first iteration
	// a click already in the queue puts a frame on screen BETWEEN the door's
	// fade-out and this fade-in, which the video layer reports as a fade-in
	// without a fade-out. Compose and present the cold frame here, ahead of
	// the first poll; from then on the loop only refreshes a screen the fade
	// already owns.
	compose_and_present();
    TRACE("editor", "input_ready");

	//
	// This is the main program loop
	//
	bool done = false;
	while(!done)
	{
		// Reset the timer count to zero ...
		reset_timer();

		if (og::runtime::current_session->myscreen_->world().end)
		{
		    done = true;
			break;
		}
		
        const void* native_event = nullptr;
        while((native_event = og::input_native::poll_event()) != nullptr)
        {
            og::input_native::EventData event_data{};
            // decode_event only fails on a null pointer (native_input.cpp
            // 177-178) and this loop's condition already excludes that, so
            // there is nothing here to guard against. The null arm stays
            // exercised through handle_basic_editor_event(nullptr).
            (void)og::input_native::decode_event(native_event, event_data);

            switch(handle_basic_editor_event(native_event))
            {
            case EventType::MouseMotion:
                data.mouse_motion(static_cast<int>(mymouse.x), static_cast<int>(mymouse.y), eds().mouse_motion_x, eds().mouse_motion_y);
                break;
            case EventType::MouseDown:
                if(mymouse.left)
                {
                    eds().mouse_last_x = static_cast<int>(mymouse.x);
                    eds().mouse_last_y = static_cast<int>(mymouse.y);
                    
                    data.mouse_down(static_cast<int>(mymouse.x), static_cast<int>(mymouse.y));
                }
                break;
            case EventType::MouseUp:
                
                if(eds().mouse_up_button == MOUSE_LEFT)
                {
                    data.mouse_up(static_cast<int>(mymouse.x), static_cast<int>(mymouse.y), eds().mouse_last_x, eds().mouse_last_y, done);
                    eds().redraw = 1;
                }
                else if(eds().mouse_up_button == MOUSE_RIGHT)
                {
                    // Picking with right mouse button
                    data.pick_by_mouse(static_cast<int>(mymouse.x), static_cast<int>(mymouse.y));
                    eds().redraw = 1;
                }
                break;
            case EventType::KeyDown:
                eds().redraw = 1;
                if(event_data.key_sym == KEYCODE_ESCAPE)
                {
                    if((!eds().levelchanged && !eds().campaignchanged)
                        || yes_or_no_prompt("Exit", "Quit without saving?", false))
                    {
                        done = true;
                        break;
                    }
                }
                
                // Change teams ..
                else if(event_data.key_sym == KEYCODE_0)
                    object_brush.team = 0;
                else if(event_data.key_sym == KEYCODE_1)
                    object_brush.team = 1;
                else if(event_data.key_sym == KEYCODE_2)
                    object_brush.team = 2;
                else if(event_data.key_sym == KEYCODE_3)
                    object_brush.team = 3;
                else if(event_data.key_sym == KEYCODE_4)
                    object_brush.team = 4;
                else if(event_data.key_sym == KEYCODE_5)
                    object_brush.team = 5;
                else if(event_data.key_sym == KEYCODE_6)
                    object_brush.team = 6;
                else if(event_data.key_sym == KEYCODE_7)
                    object_brush.team = 7;
                // Toggle grid alignment
                else if(event_data.key_sym == KEYCODE_g)
                {
                    if(mode == Mode::Object || mode == Mode::Select)
                        data.activate_mode_button(&data.gridSnapButton);
                }
                // Toggle base/decor terrain painting (tile layering)
                else if(event_data.key_sym == KEYCODE_b)
                {
                    if(mode == Mode::Terrain)
                        data.activate_mode_button(&data.decorButton);
                }
                // Save scenario
                else if(event_data.key_sym == KEYCODE_s && (event_data.key_mod & KEYMOD_CTRL))
                {
                    bool saved = false;
                    if(eds().levelchanged)
                    {
                        if(data.saveLevel())
                        {
                            eds().levelchanged = 0;
                            saved = true;
                        }
                        else
                            timed_dialog("Failed to save level.");
                    }
                    if(eds().campaignchanged)
                    {
                        if(data.saveCampaign())
                        {
                            eds().campaignchanged = 0;
                            saved = true;
                        }
                        else
                            timed_dialog("Failed to save campaign.");
                    }
                    
                    if(saved)
                        timed_dialog("Saved.");
                    else if(!eds().levelchanged && !eds().campaignchanged)
                        timed_dialog("No changes to save.");
                }  // end of saving routines

                // Change level of current guy being placed ..
                else if(event_data.key_sym == KEYCODE_RIGHTBRACKET)
                {
                    if(mode == Mode::Object)
                        object_brush.level++;
                }
                else if(event_data.key_sym == KEYCODE_LEFTBRACKET)
                {
                    if(mode == Mode::Object && object_brush.level > 1)
                        object_brush.level--;
                }
                else if(event_data.key_sym == KEYCODE_DELETE)
                {
                    if(mode == Mode::Select)
                        data.activate_mode_button(&data.deleteButton);
                }
                else if(event_data.key_sym == KEYCODE_o)
                {
                    if(mode == Mode::Object)
                    {
                        mode = Mode::Select;
                        data.modeButton.label = "Edit (Select)";
                    }
                    else
                    {
                        mode = Mode::Object;
                        data.modeButton.label = "Edit (Objects)";
                    }
                    data.reset_mode_buttons();
                }
                else if(event_data.key_sym == KEYCODE_t)
                {
                    if(mode == Mode::Terrain)
                    {
                        mode = Mode::Select;
                        data.modeButton.label = "Edit (Select)";
                    }
                    else
                    {
                        mode = Mode::Terrain;
                        data.modeButton.label = "Edit (Terrain)";
                    }
                    data.reset_mode_buttons();
                }
                // Smooth current map, F5
                else if(event_data.key_sym == KEYCODE_F5)
                {
                    data.resmooth_terrain();
                    eds().levelchanged = 1;
                }
                // Change to new palette ..
                else if(event_data.key_sym == KEYCODE_F9)
                {
                    load_and_set_palette("our.pal", eds().scenpalette);
                }
                // PageUp/PageDown step to the level above/below the edited one
                // in its stack; Ctrl+PageUp on the top level adds a level above.
                else if(event_data.key_sym == KEYCODE_PAGEUP)
                {
                    if(GameWorld* above = og::mission::level_above(data.edited_level()))
                        data.go_to_level(*above);
                    else if(event_data.key_mod & KEYMOD_CTRL)
                        data.add_level_above();
                }
                else if(event_data.key_sym == KEYCODE_PAGEDOWN)
                {
                    // Ctrl+PageDown takes the top level of the stack out (LIFO
                    // with Ctrl+PageUp); plain PageDown steps down a level.
                    if(event_data.key_mod & KEYMOD_CTRL)
                        data.remove_top_level();
                    else if(GameWorld* below = og::mission::level_below(data.edited_level()))
                        data.go_to_level(*below);
                }
                break;
            default:
                break;
            }
            // Observe completion after the handler (including modal work),
            // not merely removal from SDL's event queue.
            TRACE("editor", "input_processed kind=%d", static_cast<int>(event_data.type));
        }

		// Pointer handoff (docs/menu-engine.md): the editor pumps its own
		// events and reads the pointer via query_mouse_no_poll(), so it must
		// acknowledge the presses it saw once per frame — or every click made
		// here mints a coordinate-less collapsed-tap pending click that the
		// next surface (the main menu after File -> Exit) would spend at
		// wherever the pointer has moved to (the phantom-activation bug).
		acknowledge_mouse_presses();

		short scroll_delta = get_and_reset_scroll_amount();
		// Slide tile selector down ..
		if (og::runtime::current_session->keystates_[KEYSTATE_DOWN] || scroll_delta < 0)
		{
			eds().rowsdown++;
			if (eds().rowsdown >= eds().maxrows)
				eds().rowsdown -= eds().maxrows;
            
            eds().redraw = 1;
            
			while (og::runtime::current_session->keystates_[KEYSTATE_DOWN])
			{
				og::input_native::sleep_ms(1);
				get_input_events(POLL);
			}
		}

		// Slide tile selector up ..
		if (og::runtime::current_session->keystates_[KEYSTATE_UP] || scroll_delta > 0)
		{
			eds().rowsdown--;
			if (eds().rowsdown < 0)
				eds().rowsdown += eds().maxrows;
            
            eds().redraw = 1;
            
			while (og::runtime::current_session->keystates_[KEYSTATE_UP])
			{
				og::input_native::sleep_ms(1);
				get_input_events(POLL);
			}
		}


		// Scroll the screen (panning)
		// Zardus: ADD: added scrolling by keyboard
		eds().pan_left = (og::runtime::current_session->keystates_[KEYSTATE_KP_4] || og::runtime::current_session->keystates_[KEYSTATE_KP_7] || og::runtime::current_session->keystates_[KEYSTATE_KP_1] || og::runtime::current_session->keystates_[KEYSTATE_a]);
		eds().pan_right = (og::runtime::current_session->keystates_[KEYSTATE_KP_6] || og::runtime::current_session->keystates_[KEYSTATE_KP_3] || og::runtime::current_session->keystates_[KEYSTATE_KP_9] || og::runtime::current_session->keystates_[KEYSTATE_d]);
		eds().pan_up = (og::runtime::current_session->keystates_[KEYSTATE_KP_8] || og::runtime::current_session->keystates_[KEYSTATE_KP_7] || og::runtime::current_session->keystates_[KEYSTATE_KP_9] || og::runtime::current_session->keystates_[KEYSTATE_w]);
		eds().pan_down = (og::runtime::current_session->keystates_[KEYSTATE_KP_2] || og::runtime::current_session->keystates_[KEYSTATE_KP_1] || og::runtime::current_session->keystates_[KEYSTATE_KP_3] || og::runtime::current_session->keystates_[KEYSTATE_s]);
		if (eds().pan_up && data.level->level_visuals().topy >= PAN_LIMIT_UP) // top of the screen
        {
            eds().redraw = 1;
			data.level->add_draw_pos(0, -SCROLLSIZE);
        }
		if (eds().pan_down && data.level->level_visuals().topy <= PAN_LIMIT_DOWN) // scroll down
        {
            eds().redraw = 1;
			data.level->add_draw_pos(0, SCROLLSIZE);
        }
		if (eds().pan_left && data.level->level_visuals().topx >= PAN_LIMIT_LEFT) // scroll left
        {
            eds().redraw = 1;
			data.level->add_draw_pos(-SCROLLSIZE, 0);
        }
		if (eds().pan_right && data.level->level_visuals().topx <= PAN_LIMIT_RIGHT) // scroll right
        {
            eds().redraw = 1;
			data.level->add_draw_pos(SCROLLSIZE, 0);
        }


		// Mouse stuff ..
		mymouse = query_mouse_no_poll();
		
			if (mymouse.left)       // put or remove the current guy
			{
				eds().redraw = 1;
				mx = static_cast<Sint32>(mymouse.x);
				my = static_cast<Sint32>(mymouse.y);
            
            // Holding on menu items
            bool mouse_on_menu = data.mouse_on_menus(mx, my);
            bool old_mouse_on_menu = data.mouse_on_menus(eds().mouse_last_x, eds().mouse_last_y);
            bool off_menu = !mouse_on_menu && !old_mouse_on_menu;

            if(off_menu)
            {
                // Zardus: ADD: can move map by clicking on minimap
                if ((mode != Mode::Select || (!data.rect_selecting && !data.dragging)) && mx > og::runtime::current_session->myscreen_->viewob[0]->endx - myradar.xview - 4
                        && my > og::runtime::current_session->myscreen_->viewob[0]->endy - myradar.yview - 4
                        && mx < og::runtime::current_session->myscreen_->viewob[0]->endx - 4 && my < og::runtime::current_session->myscreen_->viewob[0]->endy - 4)
                {
                    mx -= og::runtime::current_session->myscreen_->viewob[0]->endx - myradar.xview - 4;
                    my -= og::runtime::current_session->myscreen_->viewob[0]->endy - myradar.yview - 4;

                    // Zardus: above set_screen_pos doesn't take into account that minimap scrolls too. This one does.
                    data.level->set_draw_pos(myradar.radarx * GRID_SIZE + mx * GRID_SIZE - 160,
                                    myradar.radary * GRID_SIZE + my * GRID_SIZE - 100);
                }
                else  // in the main window
                {
                    windowx = static_cast<Sint32>(mymouse.x) + data.level->level_visuals().topx - og::runtime::current_session->myscreen_->viewob[0]->xloc; // - S_LEFT
                    windowx -= (windowx%GRID_SIZE);
                    windowy = static_cast<Sint32>(mymouse.y) + data.level->level_visuals().topy - og::runtime::current_session->myscreen_->viewob[0]->yloc; // - S_UP
                    windowy -= (windowy%GRID_SIZE);

                    if (mode == Mode::Terrain)
                    {
                        if (mx >= S_RIGHT && my >= PIX_TOP && my <= PIX_BOTTOM)
                        {
                            // Picking the tile is done in LevelEditorData::mouse_up()
                        } // end of background grid window
                        else
                        {
                            windowx /= GRID_SIZE;  // get the map position ..
                            windowy /= GRID_SIZE;
                            
                            if(!terrain_brush.picking)
                            {
                                if(eds().decor_mode)
                                {
                                    // Decor brush: write the edited level's
                                    // decor plane (no smoothing — the smoother
                                    // never sees the decor plane). Refusals
                                    // (air/Z-stair base) are silent no-ops.
                                    if(data.set_decor(windowx, windowy,
                                            static_cast<unsigned char>(terrain_brush.decor)))
                                    {
                                        eds().levelchanged = 1;
                                        data.refresh_minimap();
                                    }
                                }
                                else
                                {
                                // Set to our current selection (apply brush)
                                data.set_terrain(windowx, windowy, static_cast<unsigned char>(get_random_matching_tile(terrain_brush.terrain)));
                                eds().levelchanged = 1;
                                if (terrain_brush.use_smoothing) // smooth a few squares, if not control
                                {
                                    GameWorld& edited = data.edited_level();
                                    for (i=windowx-1; i <= windowx+1; i++)
                                        for (j=windowy-1; j <=windowy+1; j++)
                                            if (i >= 0 && i < edited.grid.w &&
                                                    j >= 0 && j < edited.grid.h)
                                                edited.mysmoother.smooth(i, j);
                                }

                                data.refresh_minimap();
                                }
                            }
                        }
                    }  // end of setting grid square
                } // end of main window
            }

		}      // end of left mouse button

		// Now perform color cycling if selected
			if (eds().cyclemode)
			{
			    cycletimer -= static_cast<float>(start_ticks - last_ticks) / 1000.0f;
			    if(cycletimer <= 0)
	            {
	                cycletimer = 0.5f;
	                cycle_palette(eds().scenpalette, WATER_START, WATER_END, 1);
                cycle_palette(eds().scenpalette, ORANGE_START, ORANGE_END, 1);
            }
			eds().redraw = 1;
		}
		
		// Redraw screen
		if (eds().redraw)
			compose_and_present();

        og::input_native::sleep_ms(10);

	    last_ticks = start_ticks;
	    start_ticks = og::input_native::ticks_ms();

	}

	// The editor's last presented frame fades out HERE (#237 ownership):
	// the pinned classic canvas that holds it is still active, and the
	// reset draw + clear below have not touched the buffer yet.
	entry_fade.end();

	// Reset the screen position so it doesn't ruin the main menu
    data.level->set_draw_pos(0, 0);
    // Update the screen's position
    data.level->draw(og::runtime::current_session->myscreen_);
    // Clear the background
    og::runtime::current_session->myscreen_->clearbuffer();
    
    (void)unmount_campaign_package_with_error(data.campaign->id);
    (void)mount_campaign_package_with_error(old_campaign);
    
	return OK;
}


Sint32 get_random_matching_tile(Sint32 whatback)
{
	Sint32 i;

	i = static_cast<Sint32>(random(4));  // max # of types of any particular ..

	switch (whatback)
	{
		case PIX_GRASS1:
			switch (i)
			{
				case 0:
					return PIX_GRASS1;
				case 1:
					return PIX_GRASS2;
				case 2:
					return PIX_GRASS3;
				case 3:
					return PIX_GRASS4;
				default:
					return PIX_GRASS1;
			}
			//break;
		case PIX_GRASS_DARK_1:
			switch (i)
			{
				case 0:
					return PIX_GRASS_DARK_1;
				case 1:
					return PIX_GRASS_DARK_2;
				case 2:
					return PIX_GRASS_DARK_3;
				case 3:
					return PIX_GRASS_DARK_4;
				default:
					return PIX_GRASS_DARK_1;
			}
			//break;
		case PIX_GRASS_DARK_B1:
		case PIX_GRASS_DARK_B2:
			switch (i)
			{
				case 0:
				case 1:
					return PIX_GRASS_DARK_B1;
				case 2:
				case 3:
				default:
					return PIX_GRASS_DARK_B2;
			}
			//break;
		case PIX_GRASS_DARK_R1:
		case PIX_GRASS_DARK_R2:
			switch (i)
			{
				case 0:
				case 1:
					return PIX_GRASS_DARK_R1;
				case 2:
				case 3:
				default:
					return PIX_GRASS_DARK_R2;
			}
			//break;
		case PIX_WATER1:
			switch (i)
			{
				case 0:
					return PIX_WATER1;
				case 1:
					return PIX_WATER2;
				case 2:
					return PIX_WATER3;
				default:
					return PIX_WATER1;
			}
			//break;
		case PIX_PAVEMENT1:
			switch (random(12))
			{
				case 0:
					return PIX_PAVEMENT1;
				case 1:
					return PIX_PAVEMENT2;
				case 2:
					return PIX_PAVEMENT3;
				default:
					return PIX_PAVEMENT1;
			}
			//break;
		case PIX_COBBLE_1:
			switch (i)
			{
				case 0:
					return PIX_COBBLE_1;
				case 1:
					return PIX_COBBLE_2;
				case 2:
					return PIX_COBBLE_3;
				case 3:
					return PIX_COBBLE_4;
				default:
					return PIX_COBBLE_1;
			}
			//break;
		case PIX_BOULDER_1:
			switch (i)
			{
				case 0:
					return PIX_BOULDER_1;
				case 1:
					return PIX_BOULDER_2;
				case 2:
					return PIX_BOULDER_3;
				case 3:
					return PIX_BOULDER_4;
				default:
					return PIX_BOULDER_1;
			}
			//break;
		case PIX_JAGGED_GROUND_1:
			switch (i)
			{
				case 0:
					return PIX_JAGGED_GROUND_1;
				case 1:
					return PIX_JAGGED_GROUND_2;
				case 2:
					return PIX_JAGGED_GROUND_3;
				case 3:
					return PIX_JAGGED_GROUND_4;
				default:
					return PIX_JAGGED_GROUND_1;
			}
			default:
				return whatback;
		}
	}

// Copy of collide from obmap; used manually .. :(
Sint32 check_collide(Sint32 x,  Sint32 y,  Sint32 xsize,  Sint32 ysize,
                   Sint32 x2, Sint32 y2, Sint32 xsize2, Sint32 ysize2)
{
	if (x < x2)
	{
		if (y < y2)
		{
			if (x2 - x < xsize &&
			        y2 - y < ysize)
				return 1;
		}
		else // y >= y2
		{
			if (x2 - x < xsize &&
			        y - y2 < ysize2)
				return 1;
		}
	}
	else // x >= x2
	{
		if (y < y2)
		{
			if (x - x2 < xsize2 &&
			        y2 - y < ysize)
				return 1;
		}
		else // y >= y2
		{
			if (x - x2 < xsize2 &&
			        y - y2 < ysize2)
				return 1;
		}
	}
	return 0;
}

// The old-fashioned hit check ..
walker * some_hit(Sint32 x, Sint32 y, walker  *ob, GameWorld& level)
{
    for(auto& uptr : level.oblist)
	{
	    walker* w = uptr.get();
		if (w && w != ob
            && check_collide(x, y, ob->sizex(), ob->sizey(),
			                  w->xpos(), w->ypos(),
			                  w->sizex(), w->sizey()) )
        {
            ob->set_collide_ob(w);
            return w;
        }
	}

    // Also check the fx list ..
    for(auto& uptr : level.fxlist)
	{
	    walker* w = uptr.get();
		if (w && w != ob
            && check_collide(x, y, ob->sizex(), ob->sizey(),
			                  w->xpos(), w->ypos(),
			                  w->sizex(), w->sizey()) )
        {
            ob->set_collide_ob(w);
            return w;
        }
	}

    // Also check the weapons list ..
    for(auto& uptr : level.weaplist)
	{
	    walker* w = uptr.get();
		if (w && w != ob
            && check_collide(x, y, ob->sizex(), ob->sizey(),
			                  w->xpos(), w->ypos(),
			                  w->sizex(), w->sizey()) )
        {
            ob->set_collide_ob(w);
            return w;
        }
	}

	ob->set_collide_ob(nullptr);
	return nullptr;
}
