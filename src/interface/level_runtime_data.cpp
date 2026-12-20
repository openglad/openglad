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

#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/base.h>
#include <openglad/core/test_trace.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/campaign_yaml.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/og_file.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/gloader.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/mission.h>
#include <openglad/core/constants.h>
#include <openglad/core/util.h>

#include <openglad/interface/level_render.h>
#include <openglad/resources/level_data_hooks.h>
#include <algorithm>
#include <cstring>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>


void LevelRuntimeData::set_sim_context(SaveData* save,
                                og::sim::SimEventLog* events,
                                cfg_store* config)
{
    sim_context_save_ = save;
    sim_context_events_ = events;
    sim_context_config_ = config;
    world().set_gameplay_context_bindings(save, events, config);
    // The other levels of the world's mission take the new bindings too: a
    // launch that took a staged level rewires it here, and its levels must
    // not keep the stage's save and event log.
    og::mission::rebind_levels(world());
}

static EntityFactory make_default_entity_factory()
{
    EntityFactory factory;
    factory.attach_render = [](walker& w, const PixieData& data) {
        w.attach_render(data);
    };
    factory.report_error = [](const std::string& message) {
        LogError("{}\n", message);
    };
    return factory;
}

static void wire_world_loader(GameWorld& world,
                              const std::shared_ptr<loader>& game_loader)
{
    world.entity_factory = [game_loader](Order order, std::int32_t family) -> std::unique_ptr<walker> {
        return game_loader->create_walker_owned(order, family);
    };

    world.entity_configurator = [game_loader](walker& entity, Order order, std::int32_t family) -> const PixieData* {
        game_loader->set_walker(&entity, order, family);
        return game_loader->graphics_for(entity.query_order(), entity.family());
    };

    world.entity_derived_stats = [game_loader](walker* entity, Order order, std::int32_t family) {
        game_loader->set_derived_stats(entity, order, family);
    };
}

static std::string join_description_lines(const std::list<std::string>& description)
{
    std::string result;
    for(auto e = description.begin(); e != description.end();)
    {
        result += *e;
        e++;
        if(e != description.end())
            result += '\n';
    }
    return result;
}

static og::data::CampaignYaml campaign_data_to_yaml(const CampaignData& campaign)
{
    og::data::CampaignYaml metadata;
    metadata.title = campaign.title;
    metadata.version = campaign.version;
    metadata.first_level = campaign.first_level;
    metadata.suggested_power = campaign.suggested_power;
    metadata.authors = campaign.authors;
    metadata.contributors = campaign.contributors;
    metadata.description = join_description_lines(campaign.description);
    // Both yaml identity axes survive the editor round-trip; the writer's
    // only-when-non-empty rule keeps mode-less/coop repacks byte-stable.
    metadata.mode = campaign.mode;
    metadata.matchup = campaign.matchup;
    return metadata;
}

static void apply_campaign_yaml(CampaignData& campaign, const og::data::CampaignYaml& metadata)
{
    if(metadata.saw_title)
        campaign.title = metadata.title;
    if(metadata.saw_version)
        campaign.version = metadata.version;
    if(metadata.saw_authors)
        campaign.authors = metadata.authors;
    if(metadata.saw_contributors)
        campaign.contributors = metadata.contributors;
    if(metadata.saw_description)
        campaign.description = explode(metadata.description, '\n');
    if(metadata.saw_suggested_power)
        campaign.suggested_power = metadata.suggested_power;
    if(metadata.saw_first_level)
        campaign.first_level = metadata.first_level;
    if(metadata.saw_mode)
        campaign.mode = metadata.mode;
    if(metadata.saw_matchup)
        campaign.matchup = metadata.matchup;
}

static void wire_world_entity_services(GameWorld* world,
                                       LevelRuntimeData* level,
                                       const LevelDataHooks* hooks)
{
    if (world == nullptr || level == nullptr)
        return;

    // Scenario titles are read by the resources layer, which gameplay may not
    // depend on; install the provider seam here (before the platform hook
    // branch, so every wiring path gets it) so sim-side code — notably the
    // exit pad's og.scenario_title binding — can reach it.
    world->scenario_title_provider = [](const char* filename) {
        return get_scenario_title(filename);
    };

    if (hooks != nullptr && hooks->wire_world_entity_services != nullptr)
    {
        hooks->wire_world_entity_services(world, level);
        return;
    }

    EntityFactory entity_factory = (hooks != nullptr && hooks->create_entity_factory != nullptr)
        ? hooks->create_entity_factory()
        : make_default_entity_factory();
    wire_world_loader(*world, std::make_shared<loader>(std::move(entity_factory)));
}

static void clear_world_entity_services(GameWorld* world)
{
    world->entity_factory = {};
    world->entity_configurator = {};
    world->entity_derived_stats = {};
}

static void install_world_detach_callback(GameWorld* world, LevelRuntimeData* level)
{
    world->set_detach_callback([level, world] {
        if (&level->world() == world)
            level->attach_world(nullptr);
    });
}

class ScopedCurrentGameWorldBinding
{
public:
    ScopedCurrentGameWorldBinding()
        : context_(current_game)
        , original_world_(context_ ? context_->world : nullptr)
    {
    }

    void bind(GameWorld* world)
    {
        if (context_ != nullptr)
            context_->world = world;
    }

    void restore()
    {
        if (restored_ || context_ == nullptr)
            return;
        context_->world = original_world_;
        restored_ = true;
    }

    ~ScopedCurrentGameWorldBinding()
    {
        restore();
    }

private:
    GameplayContext* context_ = nullptr;
    GameWorld* original_world_ = nullptr;
    bool restored_ = false;
};

class ScopedLoadWorldRngOverride
{
public:
    explicit ScopedLoadWorldRngOverride(IRandom* rng)
        : rng_(rng)
    {
        if (rng_ == nullptr || gameplay_rng_override() != nullptr)
            return;

        set_gameplay_rng_override(&rng_);
        installed_ = true;
    }

    ~ScopedLoadWorldRngOverride()
    {
        if (installed_)
            set_gameplay_rng_override(nullptr);
    }

private:
    IRandom* rng_ = nullptr;
    bool installed_ = false;
};

void replace_loaded_world_state(LevelRuntimeData* level, GameWorld& loaded_world)
{
    GameWorld& dst = level->world();

    level->delete_objects();
    dst.delete_grid();

    dst.title = std::move(loaded_world.title);
    dst.type = loaded_world.type;
    dst.par_value = loaded_world.par_value;
    dst.time_bonus_limit = loaded_world.time_bonus_limit;
    dst.difficulty = loaded_world.difficulty;
    dst.below_link = loaded_world.below_link;
    dst.above_link = loaded_world.above_link;
    dst.level_done = loaded_world.level_done;
    dst.game_ended = loaded_world.game_ended;
    dst.completion_events_emitted = loaded_world.completion_events_emitted;
    dst.next_level = loaded_world.next_level;
    dst.ending = loaded_world.ending;
    dst.enemy_freeze = loaded_world.enemy_freeze;
    dst.timer_wait = loaded_world.timer_wait;
    dst.end = loaded_world.end;
    dst.retry = loaded_world.retry;
    dst.control_hp = loaded_world.control_hp;
    dst.withdraw_requested = loaded_world.withdraw_requested;
    dst.withdraw_level = loaded_world.withdraw_level;
    std::copy(std::begin(loaded_world.m_score), std::end(loaded_world.m_score),
              std::begin(dst.m_score));
    dst.my_team = loaded_world.my_team;
    dst.allied_mode = loaded_world.allied_mode;
    dst.ctf_requested_team_count = loaded_world.ctf_requested_team_count;
    dst.ctf_requested_capture_limit = loaded_world.ctf_requested_capture_limit;
    dst.ctf_requested_respawn_ticks = loaded_world.ctf_requested_respawn_ticks;
    dst.ctf_requested_strip_scenario_troops =
        loaded_world.ctf_requested_strip_scenario_troops;
    dst.ctf_requested_time_limit = loaded_world.ctf_requested_time_limit;
    dst.ctf_requested_fill = loaded_world.ctf_requested_fill;
    dst.ctf_requested_map_units = loaded_world.ctf_requested_map_units;
    dst.respawn_mode = loaded_world.respawn_mode;
    dst.generator_rate = loaded_world.generator_rate;
    // new_specials and gameplay_fixes are deliberately NOT copied: the level
    // file's scratch world is never authoritative for a session rule (it
    // would hand every loaded level the classic kits, or the classic bugs).
    // The post-load re-sync from the session save puts the session's values
    // back. (The scratch world is handed the session world's gameplay_fixes
    // for the load, LevelRuntimeData::load, never the other way round.)
    dst.respawn = std::move(loaded_world.respawn);
    dst.mode = loaded_world.mode;
    dst.current_scenario = loaded_world.current_scenario;
    dst.completed_levels = std::move(loaded_world.completed_levels);
    // Fresh worlds carry WeatherKind::None: every level load resets the
    // weather; only the authoritative side re-rolls it afterwards.
    dst.set_weather(loaded_world.weather());
    dst.move_entities_from(loaded_world);
    dst.living_count = loaded_world.living_count;
    dst.grid = std::move(loaded_world.grid);
    // Floor-0 decor plane rides along with its grid (extra-floor decor moves
    // inside extra_floors_ below). dst.decor was released by delete_grid().
    dst.decor = std::move(loaded_world.decor);
    dst.pixmaxx = loaded_world.pixmaxx;
    dst.pixmaxy = loaded_world.pixmaxy;
    dst.myobmap = std::move(loaded_world.myobmap);
    if (!dst.myobmap)
        dst.myobmap = std::make_unique<obmap>();
    // Z-axis: carry the loaded stacked floors across too.
    dst.extra_floors_ = std::move(loaded_world.extra_floors_);
    // Re-bind BOTH borrowed pointers of every smoother, floor 0 and stacked,
    // to dst. The span must follow the moved buffer, and the RNG must follow
    // the OWNER: set_floor_count bound the stacked smoothers to
    // loaded_world.rng_, and loaded_world is a stack local of
    // LevelRuntimeData::load that dies the moment this returns. Leaving that
    // binding in place strands every stacked floor on a destroyed world's
    // RNG, so the next grass/carpet stroke on floor >= 1 -- terrain brush,
    // "Resmooth terrain", any autotile branch that draws a variant -- reads
    // through a dangling pointer. Same borrowed-pointer bug as the stale grid
    // target in issue #12, one member over.
    dst.rebind_smoothers();
    // The other levels of the loaded world's mission come along last, once
    // dst holds its services, bindings and settings: each is handed them.
    og::mission::carry_mission(loaded_world, dst);
}


CampaignData::CampaignData(const std::string& campaign_id)
    : id(campaign_id), title("New Campaign"), rating(0.0f), version("1.0"), suggested_power(0), first_level(1), num_levels(0)
{
    description.push_back("No description.");
}

CampaignData::~CampaignData()
{
	icondata.free();
}


bool CampaignData::load()
{
    last_io_error_ = IoError::None;
    std::string old_campaign = get_mounted_campaign();
    (void)unmount_campaign_package_with_error(old_campaign);

    // Load the campaign data from <user_data>/scen/<id>.glad
    if(mount_campaign_package_with_error(id) == CampaignPackageIoError::None)
    {
        og::data::CampaignYaml metadata;
        const auto read_result = og::data::read_campaign_yaml("campaign.yaml", metadata, true);
        if(read_result == og::data::CampaignYamlReadResult::OpenFailed)
        {
            last_io_error_ = IoError::OpenReadFailed;
            (void)unmount_campaign_package_with_error(id);
            (void)mount_campaign_package_with_error(old_campaign);
            return false;
        }

        apply_campaign_yaml(*this, metadata);
        if(read_result == og::data::CampaignYamlReadResult::ParseFailed)
            last_io_error_ = IoError::ParseFailed;

        // TODO: Get rating from website
        rating = 0.0f;

        icondata = read_pixie_file("icon.png");

        // Count the number of levels
        std::list<int> levels = list_levels();
        num_levels = static_cast<int>(levels.size());

        (void)unmount_campaign_package_with_error(id);
    }
    else
    {
        last_io_error_ = IoError::PackageMountFailed;
    }

    (void)mount_campaign_package_with_error(old_campaign);
    
    return (last_io_error_ == IoError::None);
}

bool CampaignData::save()
{
    last_io_error_ = IoError::None;

    // Unmount campaign while it is changed
    //unmount_campaign_package(ascreen->current_campaign);

    const CampaignMutationError error = mutate_packaged_campaign(id, id, [this] {
        if (!og::data::write_campaign_yaml("temp/campaign.yaml", campaign_data_to_yaml(*this)))
        {
            LogError("Couldn't write YAML descriptor for temp/campaign.yaml.\n");
            return false;
        }
        return true;
    });
    if (error == CampaignMutationError::UnpackFailed)
    {
        LogError("campaign_save_failed id={} reason=unpack_failed\n", id);
        last_io_error_ = IoError::PackageUnpackFailed;
        return false;
    }
    if (error == CampaignMutationError::MutationFailed)
    {
        last_io_error_ = IoError::OpenWriteFailed;
        return false;
    }
    if (error == CampaignMutationError::RepackFailed)
    {
        LogError("campaign_save_failed id={} reason=repack_failed\n", id);
        last_io_error_ = IoError::PackageRepackFailed;
        return false;
    }
    Log("Campaign saved.\n");
    last_io_error_ = IoError::None;
    og::data::clear_campaign_metadata_cache();
    return true;
}

bool CampaignData::save_as(const std::string& new_id)
{
    last_io_error_ = IoError::None;

    // Unpack the campaign
    // Repack the campaign
    // (mutate_packaged_campaign does both: unpack `id`, repack as `new_id`.)
    const CampaignMutationError error = mutate_packaged_campaign(id, new_id, [this] {
        // Save the descriptor file
        if (!og::data::write_campaign_yaml("temp/campaign.yaml", campaign_data_to_yaml(*this)))
        {
            LogError("Couldn't write YAML descriptor for temp/campaign.yaml.\n");
            return false;
        }
        return true;
    });
    if (error == CampaignMutationError::UnpackFailed)
    {
        LogError("campaign_save_as_failed src_id={} dst_id={} reason=unpack_failed\n", id, new_id);
        last_io_error_ = IoError::PackageUnpackFailed;
        return false;
    }
    if (error == CampaignMutationError::MutationFailed)
    {
        last_io_error_ = IoError::OpenWriteFailed;
        return false;
    }
    if (error == CampaignMutationError::RepackFailed)
    {
        LogError("campaign_save_as_failed src_id={} dst_id={} reason=repack_failed\n", id, new_id);
        last_io_error_ = IoError::PackageRepackFailed;
        return false;
    }
    // Success!
    id = new_id;
    Log("Campaign saved.\n");
    last_io_error_ = IoError::None;
    og::data::clear_campaign_metadata_cache();
    return true;
}

CampaignData::IoError CampaignData::load_with_error()
{
    load();
    return last_io_error_;
}

CampaignData::IoError CampaignData::save_with_error()
{
    save();
    return last_io_error_;
}

CampaignData::IoError CampaignData::save_as_with_error(const std::string& new_id)
{
    save_as(new_id);
    return last_io_error_;
}

std::string CampaignData::getDescriptionLine(int i)
{
    return get_description_line(i);
}

std::string CampaignData::get_description_line(int i)
{
    if(i < 0 || i >= int(description.size()))
        return "";

    std::list<std::string>::iterator e = description.begin();
    while(i > 0)
    {
        e++;
        i--;
    }

    return *e;
}





LevelRuntimeData::LevelRuntimeData(int level_id)
    : LevelRuntimeData(level_id, false, nullptr, nullptr)
{
}

LevelRuntimeData::LevelRuntimeData(int level_id, const LevelDataHooks* hooks)
    : LevelRuntimeData(level_id, false, hooks, nullptr)
{
}

LevelRuntimeData::LevelRuntimeData(int level_id, bool headless)
    : LevelRuntimeData(level_id, headless, nullptr, nullptr)
{
}

LevelRuntimeData::LevelRuntimeData(int level_id, bool headless, const LevelDataHooks* hooks)
    : LevelRuntimeData(level_id, headless, hooks, nullptr)
{
}

LevelRuntimeData::LevelRuntimeData(int level_id, bool headless,
                                   const LevelDataHooks* hooks,
                                   og::gameplay::ILevelVisuals* visuals)
    : level_done(this)
    , numobs(this)
    , world_(&owned_world_)
    , level_visuals_(visuals ? visuals : &owned_level_visuals_)
{
    hooks_ = hooks;
    headless_ = headless;
    world_->id = level_id;

	world_->myobmap = std::make_unique<obmap>();
    wire_world_entity_services(world_, this, hooks_);

    if (!headless)
    {
        // Load map data from a pixie format
        load_map_data(level_visuals().pixdata);
        load_decor_data(level_visuals().decor_pixdata);
        if (hooks_ && hooks_->create_level_render)
            level_visuals().renderer_ = hooks_->create_level_render(level_visuals().pixdata);
        if (level_visuals().renderer_)
            level_visuals().renderer_->init_decor(level_visuals().decor_pixdata);
    }
}

LevelRuntimeData::~LevelRuntimeData()
{
    delete_objects();
    delete_grid();

    if (world_ != nullptr)
    {
        world_->set_detach_callback({});
        clear_world_entity_services(world_);
        world_ = nullptr;
    }

    level_visuals().renderer_.reset();
    for (int i = 0; i < PIX_MAX; i++)
        level_visuals().pixdata[i].free();
    for (int i = 0; i < DECOR_MAX; i++)
        level_visuals().decor_pixdata[i].free();
}

void LevelRuntimeData::clear()
{
    world().clear();
    level_visuals().topx = 0;
    level_visuals().topy = 0;
}

void LevelRuntimeData::attach_world(GameWorld* world)
{
    GameWorld* old_world = world_;
    GameWorld* next_world = world ? world : &owned_world_;
    // Re-attaching the attached world is a no-op; no caller does it (the
    // screen attaches its world once, the detach callback only ever swaps an
    // external world back to the owned one).
    if (next_world == old_world)
        return;

    if (old_world != nullptr)
    {
        next_world->id = old_world->id;
        next_world->title = old_world->title;
        next_world->type = old_world->type;
        next_world->par_value = old_world->par_value;
        next_world->time_bonus_limit = old_world->time_bonus_limit;
        next_world->difficulty = old_world->difficulty;
        next_world->below_link = old_world->below_link;
        next_world->above_link = old_world->above_link;
        next_world->level_done = old_world->level_done;
        next_world->game_ended = old_world->game_ended;
        next_world->completion_events_emitted = old_world->completion_events_emitted;
        next_world->next_level = old_world->next_level;
        next_world->ending = old_world->ending;
        next_world->enemy_freeze = old_world->enemy_freeze;
        next_world->timer_wait = old_world->timer_wait;
        next_world->end = old_world->end;
        next_world->retry = old_world->retry;
        next_world->control_hp = old_world->control_hp;
        next_world->withdraw_requested = old_world->withdraw_requested;
        next_world->withdraw_level = old_world->withdraw_level;
        std::copy(std::begin(old_world->m_score), std::end(old_world->m_score),
                  std::begin(next_world->m_score));
        next_world->my_team = old_world->my_team;
        next_world->allied_mode = old_world->allied_mode;
        next_world->ctf_requested_team_count = old_world->ctf_requested_team_count;
        next_world->ctf_requested_capture_limit = old_world->ctf_requested_capture_limit;
        next_world->ctf_requested_respawn_ticks = old_world->ctf_requested_respawn_ticks;
        next_world->ctf_requested_strip_scenario_troops =
            old_world->ctf_requested_strip_scenario_troops;
        next_world->ctf_requested_time_limit =
            old_world->ctf_requested_time_limit;
        next_world->ctf_requested_fill =
            old_world->ctf_requested_fill;
        next_world->ctf_requested_map_units =
            old_world->ctf_requested_map_units;
        next_world->respawn_mode = old_world->respawn_mode;
        next_world->generator_rate = old_world->generator_rate;
        next_world->new_specials = old_world->new_specials;
        next_world->gameplay_fixes = old_world->gameplay_fixes;
        next_world->respawn = std::move(old_world->respawn);
        next_world->mode = old_world->mode;
        next_world->current_scenario = old_world->current_scenario;
        next_world->completed_levels = old_world->completed_levels;
        next_world->move_entities_from(*old_world);
        next_world->living_count = old_world->living_count;
        next_world->grid = std::move(old_world->grid);
        next_world->pixmaxx = old_world->pixmaxx;
        next_world->pixmaxy = old_world->pixmaxy;
        next_world->myobmap = std::move(old_world->myobmap);
        // Same one implementation of the rebind as the level-load handoff
        // above: next_world's smoothers borrow next_world's buffers and RNG.
        next_world->rebind_smoothers();

        old_world->living_count = 0;
        old_world->pixmaxx = 0;
        old_world->pixmaxy = 0;
        old_world->withdraw_requested = false;
        old_world->withdraw_level = -1;
        old_world->respawn = og::sim::RespawnState{};
        old_world->mode = og::sim::ModeState{};
        old_world->mysmoother.reset();
        if (!old_world->myobmap)
            old_world->myobmap = std::make_unique<obmap>();
        old_world->set_detach_callback({});
        clear_world_entity_services(old_world);
        old_world->set_gameplay_context_bindings(nullptr, nullptr, nullptr);
    }

    world_ = next_world;
    wire_world_entity_services(world_, this, hooks_);
    world_->set_gameplay_context_bindings(
        sim_context_save_, sim_context_events_, sim_context_config_);
    if (world_ != &owned_world_)
        install_world_detach_callback(world_, this);
    else
        world_->set_detach_callback({});
    // The old world's mission comes along with its content, once the new
    // world holds its services, bindings and settings. (A world is always
    // attached: the constructor attaches the owned one.)
    og::mission::carry_mission(*old_world, *world_);
}

walker* LevelRuntimeData::add_ob(Order order, std::int32_t family, bool atstart)
{
    return world().add_ob(order, family, atstart);
}

walker* LevelRuntimeData::add_fx_ob(Order order, std::int32_t family)
{
    return world().add_fx_ob(order, family);
}

walker* LevelRuntimeData::add_weap_ob(Order order, std::int32_t family)
{
    return world().add_weap_ob(order, family);
}

short LevelRuntimeData::remove_ob(walker  *ob)
{
    return world().remove_ob(ob);
}

void LevelRuntimeData::delete_grid()
{
    world().delete_grid();
}

void LevelRuntimeData::create_new_grid()
{
    world().create_new_grid();
}

void LevelRuntimeData::resize_grid(int width, int height)
{
    world().resize_grid(width, height);
}

void LevelRuntimeData::delete_objects()
{
    world().delete_objects();

    // If this is the active screen level, clear any stale control pointers
    // that may reference walkers just deleted above.
    if (hooks_ && hooks_->clear_stale_view_controls)
        hooks_->clear_stale_view_controls(this);

	    // Clear the obmap references
	    // Since the walker destructor removes itself from the obmap, this should be empty already.
	    if(world().myobmap->walker_to_pos.size() > 0)
	    {
	        Log("obmap::walker_to_pos has {} elements left.\n", world().myobmap->walker_to_pos.size());

	        // FIXME: Freeing them here does naughty things!
	        // obmap only indexes walkers; it doesn't own them. If we see leftovers here it usually
	        // means something mutated the obmap out-of-order, or walkers are being kept alive
	        // outside LevelRuntimeData's owning lists. We clear the index defensively below; do not
	        // attempt to delete walkers from the obmap to "fix" this (double-frees / UAF risk).
	    }
    // pos_to_walker will have a bunch of 0-size lists in it
	world().myobmap->pos_to_walker.clear();
	world().myobmap->walker_to_pos.clear();
}


namespace {

LevelRuntimeData::IoError map_level_file_error(og::data::LevelFileIoError err)
{
    switch (err)
    {
        case og::data::LevelFileIoError::None:
            return LevelRuntimeData::IoError::None;
        case og::data::LevelFileIoError::OpenReadFailed:
            return LevelRuntimeData::IoError::OpenReadFailed;
        case og::data::LevelFileIoError::OpenWriteFailed:
            return LevelRuntimeData::IoError::OpenWriteFailed;
        case og::data::LevelFileIoError::InvalidHeader:
            return LevelRuntimeData::IoError::InvalidHeader;
        case og::data::LevelFileIoError::UnsupportedVersion:
            return LevelRuntimeData::IoError::UnsupportedVersion;
        case og::data::LevelFileIoError::SerializeFailed:
            return LevelRuntimeData::IoError::SerializeFailed;
        case og::data::LevelFileIoError::ParseFailed:
        default:
            return LevelRuntimeData::IoError::ParseFailed;
    }
}

short load_version_bridge(og::io::OgFile& infile, LevelRuntimeData* data,
                          short version)
{
    if (data == nullptr)
        return 0;

    og::data::LevelFileMetadata metadata;
    metadata.grid_file = data->grid_file;
    metadata.description = data->description;

    const short result = og::data::load_scenario_version(
        infile, &data->world(), &metadata, version);

    data->grid_file = std::move(metadata.grid_file);
    data->description = std::move(metadata.description);
    return result;
}

} // namespace

short load_version_2(og::io::OgFile& infile, LevelRuntimeData* data)
{
    return load_version_bridge(infile, data, 2);
}

short load_version_3(og::io::OgFile& infile, LevelRuntimeData* data)
{
    return load_version_bridge(infile, data, 3);
}

short load_version_4(og::io::OgFile& infile, LevelRuntimeData* data)
{
    return load_version_bridge(infile, data, 4);
}

short load_version_5(og::io::OgFile& infile, LevelRuntimeData* data)
{
    return load_version_bridge(infile, data, 5);
}

short load_version_6(og::io::OgFile& infile, LevelRuntimeData* data,
                     short version)
{
    return load_version_bridge(infile, data, version);
}

short load_scenario_version(og::io::OgFile& infile, LevelRuntimeData* data,
                            short version)
{
    return load_version_bridge(infile, data, version);
}

bool save_grid_file(const char* gridname, const PixieData& grid)
{
    return og::data::save_grid_file(gridname, grid);
}

bool LevelRuntimeData::load()
{
    return load(og::data::MissionLoadMode::Strict, nullptr);
}

bool LevelRuntimeData::load(og::data::MissionLoadMode mode,
                            og::data::MissionLoadReport* report)
{
	TRACE("game", "LevelRuntimeData::load id=%d headless=%d", world().id, headless_ ? 1 : 0);
    last_io_error_ = IoError::None;

    wire_world_entity_services(world_, this, hooks_);

    og::data::LevelFileMetadata loaded_metadata;
    loaded_metadata.grid_file = grid_file;
    loaded_metadata.description = description;

    ScopedCurrentGameWorldBinding world_binding;
    ScopedLoadWorldRngOverride load_rng_binding(&world().rng_);
    GameWorld loaded_world(world().rng_.state_);
    loaded_world.id = world().id;
    // The level's objects are created in this scratch world, and current_game->world points at
    // it while they are (world_binding below), so a rule read when a walker is created reads the
    // setting here: Gameplay Fixes BN gives a door 7,500 hit points with the setting on. The
    // scratch world takes the setting of the world it is loading for; replace_loaded_world_state
    // still never copies it back (the session's world keeps its own).
    loaded_world.gameplay_fixes = world().gameplay_fixes;
    wire_world_entity_services(&loaded_world, this, hooks_);
    world_binding.bind(&loaded_world);

    // The level (scen#.fss) and every other level of its mission; a level
    // with none loads alone, as before.
    og::data::MissionLoadReport local_report;
    og::data::MissionLoadReport& mission_report =
        (report != nullptr) ? *report : local_report;
    if (!og::data::load_mission(world().id, loaded_world, loaded_metadata, &mission_report,
                                mode))
    {
        // A broken mission (a stack link to a missing or non-interior level,
        // two ends that disagree, too many levels) is a level that will not
        // parse. (A file that did not load has said why already.)
        if (mission_report.error == og::data::MissionLoadError::LevelFile)
        {
            last_io_error_ = map_level_file_error(mission_report.file_error);
        }
        else
        {
            LogError("Mission of level {} did not load: error {} at level {}, link to {}\n",
                     world().id, static_cast<int>(mission_report.error),
                     mission_report.level_id, mission_report.target_id);
            last_io_error_ = IoError::ParseFailed;
        }
        return false;
    }

    // Restore active gameplay context before replacing world-owned state.
    world_binding.restore();

    replace_loaded_world_state(this, loaded_world);

    grid_file = std::move(loaded_metadata.grid_file);
    description = std::move(loaded_metadata.description);
    generated = loaded_metadata.generated;
    level_visuals().topx = 0;
    level_visuals().topy = 0;

    // Reload background tiles (only when rendering)
    if (!headless_)
    {
        level_visuals().renderer_.reset();
        // Delete old tiles
        for (int i = 0; i < PIX_MAX; i++)
            level_visuals().pixdata[i].free();
        for (int i = 0; i < DECOR_MAX; i++)
            level_visuals().decor_pixdata[i].free();

        load_map_data(level_visuals().pixdata);
        load_decor_data(level_visuals().decor_pixdata);
        if (hooks_ && hooks_->create_level_render)
            level_visuals().renderer_ = hooks_->create_level_render(level_visuals().pixdata);
        if (level_visuals().renderer_)
            level_visuals().renderer_->init_decor(level_visuals().decor_pixdata);
    }

	TRACE("game", "LevelRuntimeData::load complete");
    last_io_error_ = IoError::None;
	return true;
}

bool LevelRuntimeData::save()
{
    last_io_error_ = IoError::None;

	// Zardus: PORT: no longer need to put in scen/ in this part
	std::string temp_filename = std::format("scen{}.fss", this->world().id);

    og::data::LevelFileMetadata metadata;
    metadata.grid_file = grid_file;
    metadata.description = description;
    metadata.generated = generated;

    og::data::LevelFileIoError io_error = og::data::LevelFileIoError::None;
    if (!og::data::save_level(world(), temp_filename, metadata, &io_error))
    {
        last_io_error_ = map_level_file_error(io_error);
        return false;
    }

    // Editor saves can rewrite the scenario title.
    og::data::clear_campaign_metadata_cache();

    last_io_error_ = IoError::None;
	return true;
}

LevelRuntimeData::IoError LevelRuntimeData::load_with_error()
{
    load();
    return last_io_error_;
}

LevelRuntimeData::IoError LevelRuntimeData::save_with_error()
{
    save();
    return last_io_error_;
}
void LevelRuntimeData::set_draw_pos(std::int32_t new_topx, std::int32_t new_topy)
{
    level_visuals().topx = new_topx;
    level_visuals().topy = new_topy;
}

void LevelRuntimeData::add_draw_pos(std::int32_t dx, std::int32_t dy)
{
    level_visuals().topx += dx;
    level_visuals().topy += dy;
}

void LevelRuntimeData::draw(screen* screenp)
{
    if (!screenp) return;
    if (hooks_ && hooks_->draw)
        hooks_->draw(this, screenp);
}

std::string LevelRuntimeData::get_description_line(int i) const
{
    // Guard the empty-list case explicitly: with a negative i the size check
    // below is bypassed and *begin() would dereference end() on an empty list.
    // A non-empty list with negative i still returns the first line (tested).
    if(description.empty() || i >= int(description.size()))
        return "";

    std::list<std::string>::const_iterator e = description.begin();
    while(i > 0 && e != description.end())
    {
        i--;
        e++;
    }
    return *e;
}

// ---- Scenario title reader (moved from screen for sim/render split) ----

std::string get_scenario_title(const char* filename)
{
    return og::data::load_scenario_title(filename);
}

// ---- remaining_foes (moved from glad_gameplay for sim/render split) ----

short remaining_foes(LevelRuntimeData& level, walker* myguy)
{
    return level.world().remaining_foes(myguy);
}

// ---- Collision / passability queries ----

bool LevelRuntimeData::query_grid_passable(float x, float y, walker  *ob)
{
    return world().query_grid_passable(x, y, ob);
}

bool LevelRuntimeData::query_object_passable(float x, float y, walker  *ob)
{
    return world().query_object_passable(x, y, ob);
}

bool LevelRuntimeData::query_passable(float x, float y, walker  *ob)
{
    return world().query_passable(x, y, ob);
}

// ---- Entity search ----

walker *LevelRuntimeData::find_near_foe(walker  *ob)
{
    return world().find_near_foe(ob);
}

walker  *LevelRuntimeData::find_nearest_foe(walker  *ob)
{
    return world().find_nearest_foe(ob);
}

walker  * LevelRuntimeData::find_nearest_blood(walker  *who)
{
    return world().find_nearest_blood(who);
}

walker* LevelRuntimeData::find_nearest_player(walker *ob)
{
    return world().find_nearest_player(ob);
}

std::list<walker*> LevelRuntimeData::find_in_range(const std::list<std::unique_ptr<walker>>& somelist, std::int32_t range, std::int32_t* howmany, walker* ob)
{
    return world().find_in_range(somelist, range, howmany, ob);
}

std::list<walker*> LevelRuntimeData::find_foes_in_range(const std::list<std::unique_ptr<walker>>& somelist, std::int32_t range, std::int32_t* howmany, walker* ob)
{
    return world().find_foes_in_range(somelist, range, howmany, ob);
}

std::list<walker*> LevelRuntimeData::find_foe_weapons_in_range(const std::list<std::unique_ptr<walker>>& somelist, std::int32_t range,
                                                               std::int32_t* howmany, walker* ob)
{
    return world().find_foe_weapons_in_range(somelist, range, howmany, ob);
}

std::list<walker*> LevelRuntimeData::find_friends_in_range(const std::list<std::unique_ptr<walker>>& somelist, std::int32_t range,
                                                           std::int32_t* howmany, walker* ob)
{
    return world().find_friends_in_range(somelist, range, howmany, ob);
}
