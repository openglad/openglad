/* Text protocol session implementation for openglad_text.
 *
 * Runs a headless JSON protocol mode for a single game session.
 */

#include <openglad/interface/ui/text_protocol.h>

#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/team_start.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/sim_emit.h>
#include <openglad/core/irandom.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/save_data.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/guy.h>
#include <openglad/core/constants.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/timed_effects.h>
#include <openglad/interface/game_context.h>
#include <openglad/server/match_stage.h>

#include <openglad/gameplay/pathfinding_grid.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/smooth.h>

#include <cstdio>
#include <format>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <openglad/resources/gparser.h> // cfg_store, ::cfg

namespace og::ui {
namespace {

// Where a walker stands, for the protocol's lines: in a mission of several
// levels the index of the level that holds it ("level"), else its floor
// ("floor"), as a lone world's lines always said.
static void json_place(std::ostream& os, const GameWorld& world,
                       const GameWorld& level, const walker& w)
{
    if (og::mission::level_count(world) > 1)
        os << ",\"level\":" << og::mission::index_of(level);
    else
        os << ",\"floor\":" << w.floor();
}

// `world` is the session's world (a mission's root); `level` the level whose
// lists hold `w` (the world itself on a lone world).
static void json_entity(std::ostream& os, const GameWorld& world,
                        const GameWorld& level, const walker* w, int index)
{
    // The seat's countdown (the text client's HUD is this state): the same
    // shared model the SDL and curses HUDs read, answered for every living.
    og::sim::SeatTimer timer{nullptr, 0};
    if (w->query_order() == Order::Living)
        timer = og::sim::seat_timer(level, *w);
    os << "{\"id\":" << index
       << ",\"eid\":" << w->entity_id()
       << ",\"order\":" << static_cast<int>(w->query_order())
       << ",\"family\":" << static_cast<int>(w->family())
       << ",\"team\":" << static_cast<int>(w->team_num())
       << ",\"x\":" << w->xpos()
       << ",\"y\":" << w->ypos();
    json_place(os, world, level, *w);
    os << ",\"hp\":" << (w->stats() ? w->stats()->hitpoints() : 0)
       << ",\"max_hp\":" << (w->stats() ? w->stats()->max_hitpoints() : 0)
       << ",\"act\":" << static_cast<int>(w->act_type())
       << ",\"ani\":" << static_cast<int>(w->ani_type())
       << ",\"busy\":" << static_cast<int>(w->busy())
       << ",\"frozen\":" << (w->stats() ? w->stats()->frozen_delay() : 0)
       << ",\"curdir\":" << static_cast<int>(w->curdir())
       << ",\"enddir\":" << static_cast<int>(w->enddir())
       << ",\"ncmd\":" << (w->stats() ? (w->stats()->has_commands() ? 1 : 0) : -1)
       << ",\"path_len\":" << w->path_to_foe.size()
       << ",\"dormant\":" << (w->dormant() ? "true" : "false")
       << ",\"hidden\":" << (w->hidden() ? "true" : "false")
       << ",\"foe\":" << (w->foe() != nullptr ? w->foe()->entity_id() : 0)
       << ",\"dead\":" << (w->dead() ? "true" : "false")
       << ",\"timer\":\"" << (timer.label != nullptr ? timer.label : "") << "\""
       << ",\"timer_ticks\":" << (timer.label != nullptr ? timer.ticks : 0)
       << "}";
}

static void json_string(std::ostream& os, std::string_view value)
{
    static constexpr std::string_view kHex = "0123456789abcdef";

    os << '"';
    for (char raw : value) { const unsigned char c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"':
            os << "\\\"";
            break;
        case '\\':
            os << "\\\\";
            break;
        case '\b':
            os << "\\b";
            break;
        case '\f':
            os << "\\f";
            break;
        case '\n':
            os << "\\n";
            break;
        case '\r':
            os << "\\r";
            break;
        case '\t':
            os << "\\t";
            break;
        default:
            if (c < 0x20) {
                os << "\\u00" << kHex[static_cast<std::size_t>(c >> 4)]
                   << kHex[static_cast<std::size_t>(c & 0x0f)];
            } else {
                os << static_cast<char>(c);
            }
            break;
        }
    }
    os << '"';
}

static void json_event(std::ostream& os, const og::sim::Event& ev)
{
    os << "{\"tick\":" << ev.tick
       << ",\"kind\":" << static_cast<int>(ev.kind)
       << ",\"a\":" << ev.a
       << ",\"b\":" << ev.b
       << ",\"target\":" << ev.target_player;
    if (!ev.text.empty()) {
        os << ",\"text\":";
        json_string(os, ev.text);
    }
    os << "}";
}

static void cmd_tick(GameWorld& world, int count)
{
    std::cout << "{\"cmd\":\"tick\",\"count\":" << count << ",\"results\":[";
    for (int i = 0; i < count; i++) {
        if (i > 0) std::cout << ",";
        world.tick();
        std::cout << "{\"tick\":" << world.tick_count_
                  << ",\"level_done\":" << world.level_done
                  << ",\"game_ended\":" << (world.game_ended ? "true" : "false")
                  << ",\"next_level\":" << world.next_level
                  << ",\"ending\":" << world.ending
                  << "}";
        if (world.game_ended) {
            world.end = 1;
            break;
        }
    }
    std::cout << "]}\n";
    std::cout.flush();
}

// Generic scripted-mode observability block (framework: clients render
// ModeState, never mode names in C++). Emitted under a "mode" key whenever
// the level authors TYPE_SCRIPTED — active:false before/without a
// successful on_mode_init, so harnesses can watch activation itself. The
// hud array carries only non-empty lines; beacons only occupied slots.
// The cameras array follows the same occupied-slots-only rule (a camera
// declaration is display-side observability: an entity id plus a style byte).
static void json_mode(std::ostream& os, const GameWorld& world)
{
    const og::sim::ModeState& mode = world.mode;
    os << "{\"active\":" << (mode.active ? "true" : "false")
       << ",\"name\":";
    json_string(os, mode.name.data());
    os << ",\"winner_team\":" << static_cast<int>(mode.winner_team)
       << ",\"vars\":[";
    for (int i = 0; i < og::sim::kModeVarCount; i++) {
        if (i > 0) os << ",";
        os << mode.vars[static_cast<std::size_t>(i)];
    }
    os << "],\"hud\":[";
    bool first = true;
    for (const og::sim::ModeHudLine& line : mode.hud) {
        if (line.text[0] == '\0')
            continue;
        if (!first) os << ",";
        first = false;
        os << "{\"team\":" << static_cast<int>(line.team)
           << ",\"text\":";
        json_string(os, line.text.data());
        os << "}";
    }
    os << "],\"beacons\":[";
    first = true;
    for (const og::sim::ModeBeacon& beacon : mode.beacons) {
        if (beacon.entity_id == 0)
            continue;
        if (!first) os << ",";
        first = false;
        os << "{\"id\":" << beacon.entity_id
           << ",\"team\":" << static_cast<int>(beacon.team)
           << "}";
    }
    os << "],\"cameras\":[";
    first = true;
    for (const og::sim::ModeCameraView& camera : mode.cameras) {
        if (camera.entity_id == 0)
            continue;
        if (!first) os << ",";
        first = false;
        os << "{\"id\":" << camera.entity_id
           << ",\"style\":" << static_cast<int>(camera.style)
           << "}";
    }
    os << "]}";
}

// Every level of the mission (a lone world is one), in index order: each
// list's entries run on across the levels.
static void cmd_state(const GameWorld& world)
{
    const std::vector<const GameWorld*> levels = og::mission::levels(world);
    std::ostringstream os;
    const auto list = [&](GameWorld::EntityList GameWorld::* which) {
        int idx = 0;
        for (const GameWorld* level : levels) {
            for (auto& uptr : level->*which) {
                if (idx > 0) os << ",";
                json_entity(os, world, *level, uptr.get(), idx++);
            }
        }
    };
    os << "{\"cmd\":\"state\",\"entities\":[";
    list(&GameWorld::oblist);
    os << "],\"weapons\":[";
    list(&GameWorld::weaplist);
    os << "],\"fx\":[";
    list(&GameWorld::fxlist);
    os << "],\"mode\":";
    json_mode(os, world);
    os << "}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// A census record's place: in a mission of several levels the index of the
// level that holds the walker (the key is not "level": a crew record's
// "level" is its character's experience level); nothing on a lone level.
static void json_census_place(std::ostream& os, int level_index)
{
    if (level_index >= 0)
        os << ",\"level_index\":" << level_index;
}

static void json_census_named(std::ostream& os, const walker* w,
                              int level_index, bool& first)
{
    if (w == nullptr || w->query_order() != Order::Living)
        return;
    if (w->stats() == nullptr || w->stats()->name.empty())
        return;
    if (!first) os << ",";
    first = false;
    os << "{\"name\":";
    json_string(os, w->stats()->name);
    os << ",\"team\":" << static_cast<int>(w->team_num())
       << ",\"hp\":" << w->stats()->hitpoints()
       << ",\"dead\":" << (w->dead() ? "true" : "false");
    json_census_place(os, level_index);
    os << "}";
}

// Balance-playtest snapshot: per-team alive/dormant Living counts, every
// named Living (placed heroes -- the legacy SAVE_ALL watch set; with
// npc_flags bit2 "protected" present, SAVE_ALL narrows to flagged walkers
// only, but the census still reports all named heroes -- including dead
// ones swept to dead_list), and the spawned crew (myguy-bearing walkers,
// whose corpses persist in oblist). Every level of the mission is counted
// and listed, in index order, each named and crew record with the index of
// its level; a lone level prints what it always printed.
static void cmd_census(GameWorld& world)
{
    const std::vector<const GameWorld*> levels = og::mission::levels(world);
    const bool mission = levels.size() > 1;
    int alive[8] = {};
    int dormant[8] = {};
    for (const GameWorld* level : levels) {
        for (const auto& uptr : level->oblist) {
            const walker* w = uptr.get();
            if (w == nullptr || w->dead() || w->query_order() != Order::Living)
                continue;
            const int team = w->team_num() & 7;
            if (w->dormant())
                dormant[team]++;
            else
                alive[team]++;
        }
    }

    std::ostringstream os;
    os << "{\"cmd\":\"census\",\"tick\":" << world.tick_count_
       << ",\"team_counts\":[";
    for (int team = 0; team < 8; team++) {
        if (team > 0) os << ",";
        os << alive[team];
    }
    os << "],\"dormant_counts\":[";
    for (int team = 0; team < 8; team++) {
        if (team > 0) os << ",";
        os << dormant[team];
    }
    os << "],\"named\":[";
    bool first = true;
    for (std::size_t index = 0; index < levels.size(); ++index) {
        const int place = mission ? static_cast<int>(index) : -1;
        for (const auto& uptr : levels[index]->oblist)
            json_census_named(os, uptr.get(), place, first);
        for (const auto& uptr : levels[index]->dead_list)
            json_census_named(os, uptr.get(), place, first);
    }
    os << "],\"crew\":[";
    first = true;
    for (std::size_t index = 0; index < levels.size(); ++index) {
        for (const auto& uptr : levels[index]->oblist) {
            const walker* w = uptr.get();
            if (w == nullptr || w->myguy == nullptr)
                continue;
            if (!first) os << ",";
            first = false;
            os << "{\"name\":";
            json_string(os, w->myguy->name);
            os << ",\"family\":" << static_cast<int>(w->family())
               << ",\"level\":" << static_cast<int>(w->myguy->level)
               << ",\"hp\":" << (w->stats() ? w->stats()->hitpoints() : 0)
               << ",\"max_hp\":" << (w->stats() ? w->stats()->max_hitpoints() : 0)
               << ",\"dead\":" << (w->dead() ? "true" : "false");
            json_census_place(os, mission ? static_cast<int>(index) : -1);
            os << "}";
        }
    }
    os << "]}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// Diagnostic: run the stair-aware A* for a walker (by entity id) toward its
// current foe WITHOUT mutating the walker (solves into a local vector), and
// dump the resulting path cells. Debug-harness-only introspection. In a
// mission the walker is looked for in every level; the path is solved in
// its own level, and the places printed are that level's index.
static void cmd_path(GameWorld& world, std::uint32_t eid)
{
    walker* const w = og::mission::find_object(
        world, [eid](const walker& candidate) { return candidate.entity_id() == eid; });
    std::ostringstream os;
    os << "{\"cmd\":\"path\",\"eid\":" << eid;
    if (w == nullptr || current_game == nullptr)
    {
        os << ",\"error\":\"no such entity or no game\"}";
        std::cout << os.str() << "\n";
        std::cout.flush();
        return;
    }
    GameWorld& level = og::mission::level_holding(world, w);
    const bool mission = og::mission::level_count(world) > 1;
    os << ",\"x\":" << w->xpos() << ",\"y\":" << w->ypos();
    json_place(os, world, level, *w);
    walker* foe = w->foe();
    if (foe == nullptr)
    {
        os << ",\"foe\":null}";
        std::cout << os.str() << "\n";
        std::cout.flush();
        return;
    }
    // A foe is always in its hunter's level (a move between levels clears
    // the link).
    os << ",\"foe\":{\"eid\":" << foe->entity_id()
       << ",\"x\":" << foe->xpos() << ",\"y\":" << foe->ypos();
    json_place(os, world, level, *foe);
    os << "}";

    og::mission::LevelScopeInMission in_level(level);
    GameplayPathfindingState* pathing = ensure_pathfinding_state(*current_game);
    std::vector<void*> path;
    float cost = 0.0f;
    const auto make_state = [](int x, int y, int f) {
        return reinterpret_cast<void*>(static_cast<intptr_t>(
            static_cast<intptr_t>(f) * FLOOR_STRIDE +
            (y / GRID_SIZE) * MAP_WIDTH + (x / GRID_SIZE)));
    };
    pathing->solve_for(w, make_state(w->xpos(), w->ypos(), w->floor()),
                       make_state(foe->xpos(), foe->ypos(), foe->floor()),
                       path, cost);
    os << ",\"path_len\":" << path.size() << ",\"cost\":" << cost
       << ",\"path\":[";
    for (size_t i = 0; i < path.size(); i++)
    {
        if (i > 0) os << ",";
        os << "[" << GET_STATE_X(path[i]) / GRID_SIZE << ","
           << GET_STATE_Y(path[i]) / GRID_SIZE << ","
           << (mission ? og::mission::index_of(level)
                       : static_cast<int>(GET_STATE_FLOOR(path[i])))
           << "]";
    }
    os << "]}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// The place the grid and obat commands name: a floor of a lone world, or in
// a mission of several levels the index of a level (on its one floor, 0).
// Opens the command's line with the place's key; null when the mission holds
// no level of that index, the line then closed with an error.
static GameWorld* place_named(std::ostream& os, GameWorld& world,
                              std::string_view cmd, int place, int& floor)
{
    const bool mission = og::mission::level_count(world) > 1;
    GameWorld* const level = mission ? og::mission::level_at(world, place) : &world;
    floor = mission ? 0 : place;
    os << "{\"cmd\":\"" << cmd << "\",\"" << (mission ? "level" : "floor")
       << "\":" << place;
    if (level == nullptr)
        os << ",\"error\":\"no such level\"}";
    return level;
}

// Diagnostic: dump grid tile ids, walker-blind grid passability, and obmap
// occupancy counts for a rect of cells on one floor (of one level).
static void cmd_grid(GameWorld& world, int place, int x0, int y0, int x1,
                     int y1)
{
    std::ostringstream os;
    int floor = 0;
    GameWorld* const level = place_named(os, world, "grid", place, floor);
    if (level == nullptr)
    {
        std::cout << os.str() << "\n";
        std::cout.flush();
        return;
    }
    const PixieData& g = level->grid_for_floor(static_cast<short>(floor));
    os << ",\"rows\":[";
    bool first_row = true;
    for (int y = y0; y <= y1 && y < g.h; y++)
    {
        if (y < 0) continue;
        if (!first_row) os << ",";
        first_row = false;
        os << "{\"y\":" << y << ",\"cells\":[";
        bool first_cell = true;
        for (int x = x0; x <= x1 && x < g.w; x++)
        {
            if (x < 0) continue;
            if (!first_cell) os << ",";
            first_cell = false;
            const int tile = g.data[static_cast<std::size_t>(x + y * g.w)];
            const bool pass = level->query_grid_passable(
                static_cast<float>(x * GRID_SIZE),
                static_cast<float>(y * GRID_SIZE), nullptr,
                static_cast<short>(floor));
            size_t occupancy = 0;
            const std::list<walker*>* pile = level->myobmap != nullptr
                ? level->myobmap->find_list(static_cast<short>(x * GRID_SIZE),
                                           static_cast<short>(y * GRID_SIZE),
                                           static_cast<short>(floor))
                : nullptr;
            if (pile != nullptr)
                occupancy = pile->size();
            os << "[" << x << "," << tile << "," << (pass ? 1 : 0) << ","
               << occupancy << "]";
        }
        os << "]}";
    }
    os << "]}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// Diagnostic: dump the identities registered in one obmap cell (of one
// level).
static void cmd_obat(GameWorld& world, int place, int cx, int cy)
{
    std::ostringstream os;
    int floor = 0;
    GameWorld* const level = place_named(os, world, "obat", place, floor);
    if (level == nullptr)
    {
        std::cout << os.str() << "\n";
        std::cout.flush();
        return;
    }
    os << ",\"cx\":" << cx
       << ",\"cy\":" << cy << ",\"entries\":[";
    const std::list<walker*>* list = level->myobmap != nullptr
        ? level->myobmap->find_list(static_cast<short>(cx * GRID_SIZE),
                                   static_cast<short>(cy * GRID_SIZE),
                                   static_cast<short>(floor))
        : nullptr;
    if (list != nullptr)
    {
        bool first = true;
        for (walker* e : *list)
        {
            if (!first) os << ",";
            first = false;
            if (e == nullptr)
            {
                os << "null";
                continue;
            }
            os << "{\"eid\":" << e->entity_id()
               << ",\"order\":" << static_cast<int>(e->query_order())
               << ",\"family\":" << static_cast<int>(e->family())
               << ",\"x\":" << e->xpos() << ",\"y\":" << e->ypos();
            json_place(os, world, *level, *e);
            os << ",\"dead\":" << (e->dead() ? "true" : "false") << "}";
        }
    }
    os << "]}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// The commands that read the world: state, census, path, grid and obat.
// False for any other command.
static bool run_query(GameWorld& world, const std::string& cmd, std::istream& iss)
{
    if (cmd == "state") {
        cmd_state(world);
    } else if (cmd == "census") {
        cmd_census(world);
    } else if (cmd == "path") {
        std::uint32_t eid = 0;
        iss >> eid;
        cmd_path(world, eid);
    } else if (cmd == "grid") {
        int floor = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        iss >> floor >> x0 >> y0 >> x1 >> y1;
        cmd_grid(world, floor, x0, y0, x1, y1);
    } else if (cmd == "obat") {
        int floor = 0, cx = 0, cy = 0;
        iss >> floor >> cx >> cy;
        cmd_obat(world, floor, cx, cy);
    } else {
        return false;
    }
    return true;
}

static void cmd_events(og::sim::SimEventLog& events)
{
    auto drained = events.drain();
    std::ostringstream os;
    os << "{\"cmd\":\"events\",\"events\":[";
    for (size_t i = 0; i < drained.size(); i++) {
        if (i > 0) os << ",";
        json_event(os, drained[i]);
    }
    os << "]}";
    std::cout << os.str() << "\n";
    std::cout.flush();
}

// The protocol session's whole observable surface, shared by both session
// shapes (#247): the ready line, then the JSON command loop over the world
// the caller built. Neither shape may grow its own dialect — a harness that
// can drive --protocol must drive the picker's GO the same way.
static void run_ready_line_and_command_loop(LevelRuntimeData& level,
                                            og::sim::SimEventLog& events,
                                            int level_id,
                                            std::uint32_t seed)
{
    GameWorld& world = level.world();

    // Output ready message
    std::cout << "{\"status\":\"ready\""
              << ",\"level\":" << level_id
              << ",\"title\":";
    json_string(std::cout, level.world().title);
    std::cout << ",\"num_entities\":" << level.world().oblist.size()
              << ",\"seed\":" << seed
              << "}\n";
    std::cout.flush();

    // Command loop
    std::string line;
    while (std::getline(std::cin, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (line.empty()) continue;

        std::istringstream iss(line);
        std::string cmd;
        iss >> cmd;

        if (cmd == "tick") {
            int count = 1;
            iss >> count;
            if (count < 1) count = 1;
            cmd_tick(world, count);
        } else if (run_query(world, cmd, iss)) {
        } else if (cmd == "events") {
            cmd_events(events);
        } else if (cmd == "quit") {
            std::cout << "{\"cmd\":\"quit\",\"status\":\"ok\"}\n";
            std::cout.flush();
            break;
        } else {
            std::cout << "{\"cmd\":\"error\",\"message\":";
            json_string(std::cout, std::string("unknown command: ") + cmd);
            std::cout << "}\n";
            std::cout.flush();
        }

        if (world.end) {
            std::cout << "{\"status\":\"game_over\"}\n";
            std::cout.flush();
        }
    }
}

} // namespace

#ifdef TESTING
#include "../../../tests/coverage_internal/text_protocol_observers.inc"
#endif

int run_text_protocol_session(const TextProtocolArgs& args)
{
    // Set up sim infrastructure
    og::sim::SimEventLog events;

    // Configure the active session context for this protocol run.
    GameContext& text_ctx = ctx();
    IRandom* prev_rng = text_ctx.rng;

    // Create level data and load (headless — no tile graphics)
    LevelRuntimeData level(args.level, true, &headless_level_data_hooks());
    GameWorld& world = level.world();
    world.rng_.state_ = args.seed;
    world.tick_count_ = 0;
    world.reset_level_progress();
    text_ctx.rng = &world.rng_;
    set_gameplay_rng_override(&text_ctx.rng);
    SaveData save;
    save.current_campaign = args.campaign;
    save.scen_num = static_cast<short>(args.level);
    save.numplayers = 1;
    // New Specials and Gameplay Fixes: this raw level path has no picker
    // save and runs no sync twin, so each session value lands in both the
    // save and the world here.
    save.new_specials = static_cast<short>(args.new_specials != 0 ? 1 : 0);
    world.new_specials = save.new_specials;
    save.gameplay_fixes = static_cast<short>(args.gameplay_fixes != 0 ? 1 : 0);
    world.gameplay_fixes = save.gameplay_fixes;
    for (const auto& [key, value] : args.campaign_state) {
        if (!save.campaign_state_set(args.campaign, key, value)) {
            std::fprintf(stderr, "Rejected --campaign-state key %s\n",
                key.c_str());
            text_ctx.rng = prev_rng;
            set_gameplay_rng_override(nullptr);
            return 1;
        }
    }

    // io_init mounts the default campaign; --campaign was only recorded in
    // the save, so non-default campaigns silently loaded the wrong package.
    if (get_mounted_campaign() != args.campaign &&
        mount_campaign_package_with_error(args.campaign) !=
            CampaignPackageIoError::None) {
        std::fprintf(stderr, "Failed to mount campaign %s\n",
            args.campaign.c_str());
        text_ctx.rng = prev_rng;
        set_gameplay_rng_override(nullptr);
        return 1;
    }

    // #162: the LevelRuntimeData above realized the headless loader BEFORE
    // the --campaign mount; refresh it so campaign-shipped entity art and
    // pack-family sprites resolve (level.load() re-checks too, via the
    // headless wire chokepoint — this keeps the session correct even if
    // that path changes).
    headless_entity_loader()->reload_graphics_if_stale();

    level.set_sim_context(&save, &events, &cfg);

    // Install the gameplay context BEFORE level.load(), not merely before the
    // crew spawns. walker::setxy registers a walker in the collision obmap
    // only while a gameplay context is active (walker_movement.cpp), so
    // loading without one leaves every placed walker OUT of the obmap.
    // Movers self-heal on their first step, but ACT_GUARD posts that never
    // move stayed collision-ghosts for the whole run: weapons flew through
    // them (fire_check ray and real projectiles alike) and other walkers
    // walked into them, forming the interpenetrating "frozen pair" mode.
    // This was the text-harness-only divergence from the production loaders
    // (game.cpp, server_main.cpp GameplayContextGuard-before-load, the curses
    // runtime's explicit "activate the server context for the level load")
    // and from the og_unit_sim fixtures — the same seed/level/crew simulated
    // macroscopically differently under openglad_text.
    GameplayContext text_game_ctx;
    text_game_ctx.world = &world;
    text_game_ctx.save = &save;
    text_game_ctx.sim_events = &events;
    text_game_ctx.config = &cfg;
    GameplayContext* prev_game = current_game;
    current_game = &text_game_ctx;

    if (!level.load()) {
        std::fprintf(stderr, "Failed to load level %d\n", args.level);
        current_game = prev_game;
        text_ctx.rng = prev_rng;
        set_gameplay_rng_override(nullptr);
        return 1;
    }

    // Mirror the production sync twins: campaign decision vars reach the
    // world only for names the mounted campaign's pack registered
    // (replace, never merge).
    world.campaign_vars.clear();
    for (const auto& name : og::script::hooks::campaign_registered_vars()) {
        std::int32_t value = save.campaign_state_get(args.campaign, name);
        if (value != 0)
            world.campaign_vars.emplace_back(name, value);
    }

    // Derive placed-walker stats from their authored levels, exactly like
    // the production loaders (game.cpp load_saved_game and
    // load_headless_level_from_save). Without this pass every placed Living
    // keeps base-family hitpoints while generator SPAWNS get fully leveled
    // stats via create_weapon — which silently skews balance playtests.
    // Runs before the crew spawns so crew walkers (leveled through
    // guy::update_derived_stats) are never touched; every level of a mission
    // takes the settings and has its walkers scaled once.
    og::mission::scale_placed_walkers(world);

    // Create team walkers and add to the level
    // Each member is made in the level of the start marker it will take (the
    // entry level of a mission when none is left), claimed here in the crew's
    // order: team-0 markers first, then any team's.
    og::team_start::TeamStart start(world);
    std::vector<std::pair<walker*, og::team_start::StartSpot>> crew;
    for (size_t i = 0; i < args.team_families.size(); i++) {
        int family = args.team_families[i];
        const og::team_start::StartSpot spot =
            start.claim(0, og::team_start::MarkerChoice::TeamZeroFirst);
        walker* w = start.make_in(spot, [family](GameWorld& member_level) {
            return member_level.add_ob(Order::Living, family);
        });
        if (w) {
            w->set_team_num(0);
            w->set_real_team_num(0);
            w->set_user(static_cast<signed char>(i < 4 ? i : static_cast<std::size_t>(-1)));

            // Playtest crews (--team-level > 0) use the family ctor so the
            // guy carries the family baseline attributes a hired character
            // gets; the legacy default-guy path is kept byte-identical.
            auto g = args.team_level > 0
                ? std::make_unique<guy>(family)
                : std::make_unique<guy>();
            g->family = static_cast<std::uint8_t>(family);
            g->name = std::format("Player{}", i + 1);
            w->set_owned_myguy(std::move(g));
            if (args.team_level > 0) {
                // Level the guy up and recompute the walker's derived
                // stats (same sequence as the headless server's
                // create_team_walker).
                w->myguy->upgrade_to_level(
                    static_cast<short>(args.team_level));
                if (w->stats() != nullptr)
                    w->stats()->set_level(w->myguy->level);
                w->myguy->update_derived_stats(w);
            }
            TRACE("text_protocol", "crew %zu class=%d body=%d", i,
                  static_cast<int>(w->myguy->family),
                  static_cast<int>(w->family()));
            crew.emplace_back(w, spot);
        }
    }

    // Deploy the crew onto the authored team start markers, the way the
    // production spawn path (og::server::spawn_team_from_save — since the
    // #218 collapse also the SDL display's one spawn path) does. This is
    // DELIBERATELY not that function: the text crew is a CLI family list,
    // not a save roster — default-guy legacy stats stay byte-identical
    // (spawn_team_from_save would re-derive them), crew members carry
    // users/real teams no roster spawn assigns, and the foreign-marker
    // fallback below is load-bearing for the pinned og_unit_sim baselines
    // (the roster spawn teleports instead). Falls back to a random teleport
    // when markers run out. Both share og::team_start for the markers.
    for (const auto& [w, spot] : crew)
        start.place(*w, spot);
    start.finish();

    // Wire up sim pointers on all entities
    world.enemy_freeze = 0;
    world.end = 0;

    run_ready_line_and_command_loop(level, events, args.level, args.seed);

    current_game = prev_game;
    text_ctx.rng = prev_rng;
    set_gameplay_rng_override(nullptr);
    return 0;
}

int run_text_staged_protocol_session(const TextStagedProtocolArgs& args)
{
    // The one caller (run_text_picker_protocol_session) enters this shape
    // only with a save; the save-less launch is run_text_protocol_session.
    const SaveData& session_save = *args.session_save;

    // MatchStage does NOT mount (it assumes its owner already did — the
    // preview guards on get_mounted_campaign()), so the mount and the sprite
    // refresh lead, exactly as they do for the CLI shape above.
    if (get_mounted_campaign() != args.campaign &&
        mount_campaign_package_with_error(args.campaign) !=
            CampaignPackageIoError::None) {
        std::fprintf(stderr, "Failed to mount campaign %s\n",
            args.campaign.c_str());
        return 1;
    }
    headless_entity_loader()->reload_graphics_if_stale();

    // --- The staged world (#218/#247), adopted by object handoff. A
    // lobby-less local session owns a one-shot MatchStage — the same
    // dedicated-server apply-config/load/spawn/on_load/mode-init pipeline
    // VIEW LEVEL previews with, on the same session-latched seed — and the
    // staged world object BECOMES this session's world. Everything the old
    // text launch hand-rolled (knob sync, campaign-var replication, the
    // placed-walker difficulty pass, the prepare) has exactly one home in
    // there, so none of it is re-implemented here. Copied in ordering from
    // LocalCursesSession::create: the context handoff order is load-bearing.
    og::server::MatchStage stage({
        .networked = false,
        .arm_policy = og::server::LobbyStartReplayArm::SeededIntent,
        .host_company_save = &session_save,
    });
    og::server::MatchStageInputs stage_inputs;
    stage_inputs.equivalent =
        og::server::build_local_save_equivalent(session_save);
    stage_inputs.difficulty = args.difficulty;
    stage_inputs.match_seed = args.seed;
    stage_inputs.replay_level = session_save.replay_level;
    stage_inputs.replay_origin = session_save.replay_origin;
    stage.observe_inputs(stage_inputs, og::server::stage_clock_now_ms());
    // The staged pipeline keeps the launch's first-level fallback, and a
    // stage that fell back must not masquerade as the requested level — the
    // preview applies the identical rule, so an unloadable level fails here
    // exactly as the old bare level.load() did.
    if (stage.status() != og::server::StageStatus::Staged ||
        stage.world()->id != session_save.scen_num) {
        std::fprintf(stderr, "Failed to load level %d%s%s\n",
            static_cast<int>(session_save.scen_num),
            stage.error().empty() ? "" : ": ",
            stage.error().c_str());
        return 1;
    }

    // SaveData is not movable — copy the staged save out BEFORE take().
    SaveData save;
    og::server::copy_headless_server_save_data(save, stage.staged_save());
    // The session's primary team is the player's (the wire equivalent
    // carries none, so the staged save holds the headless 0).
    save.my_team = session_save.my_team;

    og::sim::SimEventLog events;
    GameContext& text_ctx = ctx();
    IRandom* prev_rng = text_ctx.rng;

    og::server::MatchStage::TakenStage taken = stage.take();
    std::unique_ptr<LevelRuntimeData> level = std::move(taken.level);
    GameWorld& world = level->world();
    world.my_team = save.my_team;
    text_ctx.rng = &world.rng_;
    set_gameplay_rng_override(&text_ctx.rng);
    // Rewire the adopted level's sim context from the stage's private
    // save/events onto this session's. Every other level of a mission is
    // rebound with it and handed the root's settings, the team above
    // included (og::mission::rebind_levels).
    level->set_sim_context(&save, &events, &cfg);

    // The obmap/current_game discipline (see the long note in the CLI shape
    // above). The load already happened under the stage's own context, and
    // the obmap is the WORLD's, so the adopted walkers are registered — but
    // every later setxy still needs a context pointing at this world, or it
    // would re-bucket into whatever world the caller left installed.
    GameplayContext text_game_ctx;
    text_game_ctx.world = &world;
    text_game_ctx.save = &save;
    text_game_ctx.sim_events = &events;
    text_game_ctx.config = &cfg;
    GameplayContext* prev_game = current_game;
    current_game = &text_game_ctx;

    // The staged announcements (level on_load — tick-1 stamped) ride into
    // the live log, so the first `events` command delivers them once.
    events.append(std::move(taken.events));

    run_ready_line_and_command_loop(*level, events,
        static_cast<int>(save.scen_num), args.seed);

    current_game = prev_game;
    text_ctx.rng = prev_rng;
    set_gameplay_rng_override(nullptr);
    return 0;
}

} // namespace og::ui
