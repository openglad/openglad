/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <openglad/core/decordefs.h>
#include <openglad/core/tower_constants.h>
#include <openglad/core/weather.h>
#include <openglad/gameplay/mode/mode_state.h>
#include <openglad/gameplay/respawn/respawn_state.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/reach.h>
#include <openglad/gameplay/smooth.h>
#include <openglad/core/irandom.h>

// Forward-declare Order enum class (defined in base.h)
enum class Order : unsigned char;

class obmap;
class walker;
class SaveData;
class cfg_store;
struct GameplayContext;
namespace og::sim { class SimEventLog; }
namespace og::script { class WorldScripts; }
class GameWorld;
namespace og::mission {
class Mission;
Mission& make_root(GameWorld& world);
}

namespace og::sim {

// The override read is unconditional: unit groups link the production
// gameplay archive, so every SimRandom::next must use the same body and slot.
// Production pays one thread_local read and a null branch per sim draw.
// Test support installs the override through ScopedSimRandom; the parity
// runner points it at the gameplay override. The setter returns the previous
// reference so guards can nest.
IRandom* sim_random_override();
#ifdef TESTING
IRandom** set_sim_random_override(IRandom** rng_ref);
#endif

// Simple LCG random number generator.
// Given the same seed, produces the same deterministic sequence.
class SimRandom final : public IRandom {
public:
    explicit SimRandom(std::uint32_t seed = 0) : state_(seed) {}

    std::uint32_t next(std::uint32_t max_exclusive) override {
        // rule: The sim RNG is a glibc-constant LCG; asking for a draw with bound 0 answers 0 and
        //   does NOT advance the stream (so a guarded draw costs nothing); a test override, when
        //   installed, answers instead of the world stream.
        // tests: SimEntity.sim_random_lcg_arithmetic_is_pinned
        // tests: SimWorldHeadless.sim_random_override_steers_generator_death_scatter_in_a_unit_group
        // tests: SimWorldHeadless.sim_random_zero_max_returns_zero
        if (max_exclusive == 0) return 0;
        if (IRandom* override_rng = sim_random_override())
            return override_rng->next(max_exclusive);
        // LCG: same constants as glibc.
        state_ = state_ * 1103515245u + 12345u;
        return (state_ >> 16) % max_exclusive;
    }

    std::uint32_t state_;
};

// Test hook, unconditional for the same reason (0 = the production ceiling).
extern std::int32_t g_test_level_tick_limit_override;

} // namespace og::sim

// Phase 1a shell for gameplay-owned entity lists.
// LevelRuntimeData temporarily forwards to this object while loader/render data
// remains on LevelRuntimeData.
class GameWorld
{
public:
    class EntityList
    {
    public:
        using value_type = std::unique_ptr<walker>;
        using Storage = std::list<value_type>;
        using const_iterator = Storage::const_iterator;
        using const_reverse_iterator = Storage::const_reverse_iterator;
        using size_type = Storage::size_type;

        EntityList() = default;
        EntityList(GameWorld* owner, bool participates_in_id_index);
        EntityList(const EntityList&) = delete;
        EntityList& operator=(const EntityList&) = delete;
        EntityList(EntityList&&) = delete;
        EntityList& operator=(EntityList&&) = delete;

        const_iterator begin() const noexcept;
        const_iterator end() const noexcept;
        const_iterator cbegin() const noexcept;
        const_iterator cend() const noexcept;
        const_reverse_iterator rbegin() const noexcept;
        const_reverse_iterator rend() const noexcept;
        const_reverse_iterator crbegin() const noexcept;
        const_reverse_iterator crend() const noexcept;
        operator const Storage&() const noexcept;

        bool empty() const noexcept;
        size_type size() const noexcept;
        const value_type& front() const;
        const value_type& back() const;

        void push_back(value_type entity);
        void push_front(value_type entity);
        void pop_back();
        void pop_front();
        const_iterator erase(const_iterator position);
        void clear();
        void splice(const_iterator position, EntityList& other);
        void splice(const_iterator position, Storage& other);
        void splice_into(Storage& destination);

    private:
        friend class GameWorld;

        Storage& raw_mutable() noexcept;
        const Storage& raw() const noexcept;
        void prepare_insert(walker* entity);
        void prepare_remove(walker* entity);
        void prepare_insert(Storage& entities);
        void prepare_remove(Storage& entities);
        void invalidate_owner();

        GameWorld* owner_ = nullptr;
        bool participates_in_id_index_ = false;
        Storage entities_;
    };

    static constexpr char TYPE_CAN_EXIT_WHENEVER = 0x1;
    static constexpr char TYPE_MUST_DESTROY_GENERATORS = 0x2;
    static constexpr char TYPE_MUST_PROTECT_NAMED_NPCS = 0x4;
    // 0x8 was TYPE_CTF, retired with the CTF engine: a stray map carrying
    // it falls to classic completion rules (the tick fork has no CTF
    // branch). The bit stays reserved so old .fss bytes keep round-tripping.
    // Tower-authored level (SCEN_TYPE_TOWER in .fss files). Display-only in
    // v1 — the sole reader is floor_hud_label; never runtime-mutated.
    static constexpr char TYPE_TOWER = 0x10;
    // Scripted-mode level (SCEN_TYPE_SCRIPTED in .fss files): match rules
    // live in campaign-pack Lua level hooks; the tick fork dispatches
    // og::sim::mode_run_tick ahead of the classic branch. One bit for ALL
    // scripted modes — mode identity comes from the pack's per-level
    // og.register_level_hooks registration, not from type bits.
    static constexpr char TYPE_SCRIPTED = 0x20;
    // Interior level (SCEN_TYPE_INTERIOR in .fss files): part of whichever
    // mission reaches it, never listed or completed on its own. The one bit of
    // `type` that is the level's own; the bits above are the mission's rules,
    // which og::mission::Mission::add_level copies from the entry level.
    static constexpr char TYPE_INTERIOR = static_cast<char>(0x80);
    static constexpr char TYPE_MISSION_RULES = static_cast<char>(
        TYPE_CAN_EXIT_WHENEVER | TYPE_MUST_DESTROY_GENERATORS |
        TYPE_MUST_PROTECT_NAMED_NPCS | TYPE_TOWER | TYPE_SCRIPTED);

    // "The level below me is N" / "the level above me is N" (docs/
    // multi-level-design.md 3.1): tile (x, y) of this level lies over tile
    // (x + dx, y + dy) of the level below and under tile (x + dx, y + dy) of
    // the level above. A level_id of 0 or less is no link.
    struct StackLink
    {
        short level_id = -1;
        short dx = 0;
        short dy = 0;
        [[nodiscard]] bool present() const noexcept { return level_id > 0; }
    };

    explicit GameWorld(std::uint32_t seed = 0);
    ~GameWorld();
    GameWorld(const GameWorld&) = delete;
    GameWorld& operator=(const GameWorld&) = delete;
    GameWorld(GameWorld&&) = delete;

    // Per-world scripting VM (class-pack hooks / level scripts). Lazily
    // created on first use; separate instances per world keep server and
    // mirror script state isolated (same rule as obmap).
    og::script::WorldScripts& scripts();
    // Staged-lobby adoption (#218): MOVE `source`'s scripting VM into this
    // world, replacing any VM this world had. The VM binds its world through
    // the thread-local gameplay context at dispatch time
    // (active_world_scripts), never a stored pointer, so it follows the
    // content transfer safely — and it MUST: dynamic registry state the
    // staged on_load created (og.set_entity_hooks tables keyed by the moved
    // entity ids, module-local state) exists nowhere else, and the adopted
    // world's claimed on_load latch correctly prevents re-registration. The
    // built-generation staleness check in scripts() still applies to the
    // moved VM afterwards.
    void adopt_scripts_from(GameWorld& source) noexcept;
    GameWorld& operator=(GameWorld&&) = delete;

    // Level metadata
    int id = 0;
    std::string title = "New Level";
    char type = 0;
    short par_value = 1;
    short time_bonus_limit = 4000;
    short difficulty = 100;
    StackLink below_link;
    StackLink above_link;

    // A mission of several levels (og::mission, docs/multi-level-design.md):
    // the entry level's world, the root, owns the other levels; each of them
    // knows its root. A lone world has neither, and is a mission of one.
    // Null for a world that is not the root of a mission.
    [[nodiscard]] og::mission::Mission* mission() const noexcept { return mission_.get(); }
    // The root of the mission this world is a level of; null for a root and
    // for a lone world.
    [[nodiscard]] GameWorld* mission_root() const noexcept { return mission_root_; }

    // og::reach (reach.h): the maps of what a bot can get at. Derived state only (a pure function of
    // the grids, the live doors and the kind of fighter that asks), built on first need; never in
    // a snapshot, a save, a replay or on the wire. Declared before the entity lists, which the
    // destructor empties first: a door's death in that teardown still finds its world's maps.
    og::reach::Maps reach_maps;

    int living_count = 0;
    EntityList oblist;
    // fx--explosions, etc.
    EntityList fxlist;
    EntityList weaplist;
    // Keep a list of dead guys so weapons can still have valid owners
    EntityList dead_list;

    // Spatial data. floors_[0] is represented by the legacy single
    // grid/mysmoother/myobmap members below (kept as-is so single-floor levels
    // run byte-identical code). Stacked floors 1..N live in extra_floors_;
    // per-floor access goes through grid_for_floor/smoother_for_floor/
    // obmap_for_floor. All floors share pixmaxx/pixmaxy (same footprint).
    // See docs/z-axis-design.md.
    std::unique_ptr<obmap> myobmap;
    PixieData grid;
    // Decor plane for floor 0: bytes are decor ids (core/decordefs.h), 0 =
    // none, same dims as the floor's grid. Invalid (unallocated) for levels
    // without decor — every consumer gates on validity, so a no-decor level
    // runs byte-identical sim and render. See docs (tile layering, .fss v11).
    PixieData decor;
    smoother mysmoother;
    std::int32_t pixmaxx = 0;
    std::int32_t pixmaxy = 0;

    // Additional stacked floors (index 1..N). Empty for single-floor levels.
    // Collision uses ONE floor-keyed obmap (myobmap) whose spatial-hash buckets
    // incorporate the entity's floor (see obmap.cpp), so floor 0's buckets stay
    // byte-identical and entities on different floors never collide. Only grid +
    // smoother are genuinely per-floor.
    struct ExtraFloor {
        PixieData grid;
        PixieData decor;
        smoother floor_smoother;
    };
    std::vector<ExtraFloor> extra_floors_;

    [[nodiscard]] int floor_count() const noexcept
    {
        return 1 + static_cast<int>(extra_floors_.size());
    }
    [[nodiscard]] bool is_multifloor() const noexcept
    {
        return !extra_floors_.empty();
    }

    // True when any walker on the level carries the npc_flags bit-2
    // "protected" mark (loaded from v10+ level files). Scopes the
    // SCEN_TYPE_SAVE_ALL death check: with any protected walker present,
    // ONLY flagged walkers are mission-critical; with none, the legacy
    // any-named-team-0 rule applies. Scans oblist + dead_list (a corpse
    // keeps its flag), so the answer is stable across the fatal tick. In a
    // mission (og::mission) every level is searched.
    [[nodiscard]] bool has_save_all_protected() const;
    // The same probe over this level's own lists only.
    [[nodiscard]] bool holds_save_all_protected() const;

    // Per-floor accessors. An out-of-range floor falls back to floor 0; this
    // doubles as the untrusted-floor clamp for snapshot/save-supplied indices.
    [[nodiscard]] bool valid_floor(int floor) const noexcept
    {
        return floor > 0 && floor <= static_cast<int>(extra_floors_.size());
    }
    [[nodiscard]] PixieData& grid_for_floor(int floor) noexcept
    {
        // rule: Every per-floor lookup with a floor index outside 1..extra floors (including
        //   negative or too-large indices from a hostile snapshot/save) falls back to floor 0's
        //   grid, decor and smoother, so an untrusted floor can never index out of bounds.
        // tests: MapgenBuilders.stair_pair_paints_aligned_up_down
        // tests: DecorFormatTest.v11_round_trip_multifloor_planes_and_presence_flags
        // tests: SemWorld.a_floor_index_outside_the_stacked_floors_reads_floor_zero
        return valid_floor(floor)
                   ? extra_floors_[static_cast<std::size_t>(floor - 1)].grid
                   : grid;
    }
    [[nodiscard]] const PixieData& grid_for_floor(int floor) const noexcept
    {
        // rule: Every per-floor lookup with a floor index outside 1..extra floors (including
        //   negative or too-large indices from a hostile snapshot/save) falls back to floor 0's
        //   grid, decor and smoother, so an untrusted floor can never index out of bounds.
        // tests: MapgenBuilders.stair_pair_paints_aligned_up_down
        // tests: DecorFormatTest.v11_round_trip_multifloor_planes_and_presence_flags
        // tests: SemWorld.a_floor_index_outside_the_stacked_floors_reads_floor_zero
        return valid_floor(floor)
                   ? extra_floors_[static_cast<std::size_t>(floor - 1)].grid
                   : grid;
    }
    [[nodiscard]] PixieData& decor_for_floor(int floor) noexcept
    {
        // rule: Every per-floor lookup with a floor index outside 1..extra floors (including
        //   negative or too-large indices from a hostile snapshot/save) falls back to floor 0's
        //   grid, decor and smoother, so an untrusted floor can never index out of bounds.
        // tests: MapgenBuilders.stair_pair_paints_aligned_up_down
        // tests: DecorFormatTest.v11_round_trip_multifloor_planes_and_presence_flags
        // tests: SemWorld.a_floor_index_outside_the_stacked_floors_reads_floor_zero
        return valid_floor(floor)
                   ? extra_floors_[static_cast<std::size_t>(floor - 1)].decor
                   : decor;
    }
    [[nodiscard]] const PixieData& decor_for_floor(int floor) const noexcept
    {
        // rule: Every per-floor lookup with a floor index outside 1..extra floors (including
        //   negative or too-large indices from a hostile snapshot/save) falls back to floor 0's
        //   grid, decor and smoother, so an untrusted floor can never index out of bounds.
        // tests: MapgenBuilders.stair_pair_paints_aligned_up_down
        // tests: DecorFormatTest.v11_round_trip_multifloor_planes_and_presence_flags
        // tests: SemWorld.a_floor_index_outside_the_stacked_floors_reads_floor_zero
        return valid_floor(floor)
                   ? extra_floors_[static_cast<std::size_t>(floor - 1)].decor
                   : decor;
    }
    // True when the decor plane for `floor` is valid and the cell (grid
    // coords) carries a concealing decor id (registry `conceals`; SHRUB only
    // in v1). Shared by the four TYPE_TREES concealment consumers (living
    // forestwalk, weapon lineofsight decay, and the two draw-suppression
    // sites). Gated on plane validity + bounds: zero cost and zero RNG on
    // no-decor levels.
    [[nodiscard]] bool decor_conceals_at(int floor, std::int32_t grid_x,
                                         std::int32_t grid_y) const noexcept
    {
        const PixieData& dec = decor_for_floor(floor);
        // rule: A walker is concealed by decor only on a cell whose decor id is registered as
        //   concealing (shrub); a level without a decor plane, an off-map cell or a non-concealing
        //   decor (bones, boulder) never conceals.
        // tests: Decor.shrub_conceals_for_living_and_weapon_but_bones_does_not
        // tests: SemWorld.a_decor_id_past_the_registry_never_conceals
        if (!dec.valid())
            return false;
        if (grid_x < 0 || grid_y < 0 || grid_x >= dec.w || grid_y >= dec.h)
            return false;
        const unsigned char d =
            dec.data[static_cast<std::size_t>(grid_x + dec.w * grid_y)];
        return d < DECOR_MAX && kDecorRegistry[d].conceals;
    }
    [[nodiscard]] smoother& smoother_for_floor(int floor) noexcept
    {
        // rule: Every per-floor lookup with a floor index outside 1..extra floors (including
        //   negative or too-large indices from a hostile snapshot/save) falls back to floor 0's
        //   grid, decor and smoother, so an untrusted floor can never index out of bounds.
        // tests: MapgenBuilders.stair_pair_paints_aligned_up_down
        // tests: DecorFormatTest.v11_round_trip_multifloor_planes_and_presence_flags
        // tests: SemWorld.a_floor_index_outside_the_stacked_floors_reads_floor_zero
        return valid_floor(floor)
                   ? extra_floors_[static_cast<std::size_t>(floor - 1)].floor_smoother
                   : mysmoother;
    }
    // The grid/smoother sync invariant, in one place (issue #12). Every
    // smoother holds a NON-OWNING view of its floor's grid buffer, so each
    // site that frees or replaces a grid -- delete_grid, create_new_grid,
    // resize_grid, the .fss reader, the world handoff in LevelRuntimeData,
    // the mapgen builders and the editor's add_level_above -- must re-target that
    // floor's smoother, or reset it when the grid is gone. A stranded
    // smoother reads AND writes freed memory the next time a terrain-brush
    // stroke smooths; that is the 2013 editor crash the reporter of issue #12
    // hit after resizing a new level to 30x30 and painting a wall. Nothing in
    // the type system enforces this, so tests assert it here.
    //
    // A smoother borrows TWO pointers and both are checked here: the grid view
    // above, and the RNG its autotile variants are drawn from, which must be
    // this world's own rng_. Floors moved in from another GameWorld -- the
    // stack-local one LevelRuntimeData::load builds a level in -- keep the
    // lender's RNG unless whoever moves them rebinds it.
    [[nodiscard]] bool smoothers_in_sync() const noexcept
    {
        // plumbing: smoothers_in_sync: invariant oracle (every floor's smoother targets its own
        //   grid and the world's RNG); no game rule, read by tests
        //   (test_level_editor_issue12_wall_crash.cpp asserts true after create/resize/load).
        if (grid.valid() ? !mysmoother.targets(grid) : mysmoother.has_target())
            return false;
        if (!mysmoother.uses_rng(&rng_))
            return false;
        for (const ExtraFloor& floor : extra_floors_)
        {
            // plumbing: smoothers_in_sync: invariant oracle (every floor's smoother targets its own
            //   grid and the world's RNG); no game rule, read by tests
            //   (test_level_editor_issue12_wall_crash.cpp asserts true after create/resize/load).
            if (floor.grid.valid() ? !floor.floor_smoother.targets(floor.grid)
                                   : floor.floor_smoother.has_target())
                return false;
            // plumbing: smoothers_in_sync: invariant oracle (every floor's smoother targets its own
            //   grid and the world's RNG); no game rule, read by tests
            //   (test_level_editor_issue12_wall_crash.cpp asserts true after create/resize/load).
            if (!floor.floor_smoother.uses_rng(&rng_))
                return false;
        }
        return true;
    }
    // The restore side of that invariant, in ONE place: point every smoother
    // -- floor 0 and each stacked floor -- back at this world's own grid
    // buffers and RNG. Any caller that moves grids or floors INTO a GameWorld
    // calls this afterwards; smoothers_in_sync() above is its oracle.
    void rebind_smoothers() noexcept
    {
        // The grids moved in are new terrain to og::reach's maps.
        reach_maps.note_terrain();
        mysmoother.set_rng(&rng_);
        // plumbing: rebind_smoothers: re-targets each floor's smoother at its grid (or resets it
        //   when the grid is gone) and the world RNG after a world handoff
        //   (level_runtime_data.cpp,625); oracle smoothers_in_sync, asserted in
        //   TEST(Issue12EditorWallCrash,
        //   level_smoothers_follow_their_own_world_rng_across_a_mission_load).
        if (grid.valid())
            mysmoother.set_target(grid);
        else
            mysmoother.reset();
        for (ExtraFloor& floor : extra_floors_)
        {
            floor.floor_smoother.set_rng(&rng_);
            // plumbing: rebind_smoothers: re-targets each floor's smoother at its grid (or resets
            //   it when the grid is gone) and the world RNG after a world handoff
            //   (level_runtime_data.cpp,625); oracle smoothers_in_sync, asserted in
            //   TEST(Issue12EditorWallCrash,
            //   level_smoothers_follow_their_own_world_rng_across_a_mission_load).
            if (floor.grid.valid())
                floor.floor_smoother.set_target(floor.grid);
            else
                floor.floor_smoother.reset();
        }
    }
    // Single floor-keyed obmap (the floor arg is accepted for symmetry but the
    // one obmap buckets all floors via ob->floor()).
    [[nodiscard]] obmap* obmap_for_floor(int /*floor*/) noexcept
    {
        return myobmap.get();
    }

    // Grow/shrink the floor stack to exactly `count` floors (>=1). Floor 0 is
    // the legacy members; extra floors get a fresh obmap + RNG-wired smoother.
    // Grids are sized/filled and smoothers re-targeted by the caller after.
    void set_floor_count(int count);

    walker* add_ob(Order order, std::int32_t family, bool atstart = false);
    walker* add_fx_ob(Order order, std::int32_t family);
    walker* add_weap_ob(Order order, std::int32_t family);
    short remove_ob(walker* ob);
    // Fire-path disposal of a corpse the dead sweep held in oblist while its
    // respawn entry was pending: unindex it and move it to dead_list (never a
    // hard erase — raw borrows and Lua walker handles stay valid).
    void retire_corpse(walker* ob);
    walker* find_by_id(std::uint32_t entity_id);
    const walker* find_by_id(std::uint32_t entity_id) const;
    std::uint32_t tracked_entity_id(const walker* entity) const;
    // True when `candidate` is an entity this world still owns (oblist,
    // fxlist, weaplist or dead_list); false for nullptr and for any pointer
    // the world has already freed or never held.
    bool tracks(const walker* candidate) const noexcept;
    std::uint32_t level_tick_count() const noexcept { return level_tick_count_; }
    // An explicit tick count always belongs to the current level, so align the
    // level-change latch too; otherwise the first tick after applying a
    // mid-level snapshot would zero the restored counter.
    void set_level_tick_count(std::uint32_t value) noexcept
    {
        level_tick_count_ = value;
        last_level_id_ = id;
    }
    const std::vector<std::uint32_t>& removed_entity_ids() const noexcept { return removed_entity_ids_; }
    std::vector<std::uint32_t> take_removed_entity_ids();
    void clear_removed_entity_ids() noexcept;
    const std::vector<std::pair<short, short>>& grid_dirty_tiles() const noexcept { return grid_dirty_tiles_; }
    std::vector<std::pair<short, short>> take_grid_dirty_tiles();
    void clear_grid_dirty_tiles() noexcept;
    void move_entities_from(GameWorld& source);
    const PixieData* configure_existing_entity(walker& entity, Order order, std::int32_t family);
    void set_entity_derived_stats(walker* entity, Order order, std::int32_t family);
    void set_detach_callback(std::function<void()> callback);
    void set_gameplay_context_bindings(SaveData* save,
                                       og::sim::SimEventLog* sim_events,
                                       cfg_store* config) noexcept;
    bool populate_gameplay_context(GameplayContext& context) const noexcept;
    char damage_tile(short xloc, short yloc);

    bool query_passable(float x, float y, walker* ob);
    bool query_object_passable(float x, float y, walker* ob);
    bool query_grid_passable(float x, float y, walker* ob);
    // Floor-explicit variants. The 3-arg forms above forward with ob->floor();
    // pathfinding uses these to probe a different target floor for stair edges.
    // quiet = true is a question that changes nothing: the same answer with no
    // draw and no side effect (obmap::query_list's quiet; the grid half skips
    // the arrow slit's shooter-distance roll and treats the slit as passable:
    // the loud answer for a weapon's pad one pixel outside a shooter up to
    // 38 px a side; a golem's or giant skeleton's can differ). 3-arg forms stay loud.
    // weapons_block (quiet only): an enemy weapon-order body on the box blocks,
    // the weapon-vs-weapon miss taken as lost (obmap::query_list; Gameplay Fixes AV).
    bool query_passable(float x, float y, walker* ob, int floor, bool quiet = false);
    bool query_object_passable(float x, float y, walker* ob, int floor, bool quiet = false, bool weapons_block = false);
    bool query_grid_passable(float x, float y, walker* ob, int floor, bool quiet = false);
    // og::reach: is a door that bars `w` (og::reach::door_bars) and is not w's own foe met by w's
    // box at (x, y) on `floor`? Asked through obmap::query_list's own loop in its doors-only mode
    // (obmap::DoorsOnly): nothing eaten, opened, collided or drawn. False with no body map or no
    // walker. Defined in reach.cpp.
    bool door_bars_at(short x, short y, walker* w, int floor);
    // The step test of the straight walk (to a foe and to a point) and of the shove: the terrain
    // refuses w's box at (x, y) on w's floor (the 3-arg query_grid_passable), or, with the Gameplay
    // Fixes setting on and w a bot, a door that bars w and is not its foe meets the box
    // (door_bars_at; Gameplay Fixes BI, a door a bot cannot open is a wall to it). Defined in
    // reach.cpp.
    bool step_refused(float x, float y, walker* w);
    // Side-effect-free landing probe for floor transitions (Z-stairs, air
    // falls, cross-floor teleports): true when ob's bbox at (x, y) on
    // target_floor is grid-passable AND overlaps no blocking entity there.
    // Unlike query_object_passable it never routes through ob_pass_check, so
    // probing cannot eat treasures or fire collide() side effects ("no-eat").
    bool floor_landing_clear(walker* ob, float x, float y, int target_floor);
    // The ring search of every blocked arrival (a stair or a fall to another
    // floor, a move to another level of a mission): the top-left pixel of the
    // nearest grid cell around cell (cx, cy) on `target_floor` where ob may
    // land (floor_landing_clear), searched ring by ring out to `rings`, each
    // ring row by row from the north-west, no RNG; `avoid_air` refuses air
    // cells. Nothing when no cell within reach is clear. Defined in walker.cpp.
    [[nodiscard]] std::optional<std::pair<std::int32_t, std::int32_t>>
    nearest_landing_cell(walker& ob, int target_floor, std::int32_t cx, std::int32_t cy,
                         std::int32_t rings, bool avoid_air);
    // How many rings the landing search looks out: a stair arrival 2, a fall 4 (and so does any
    // other move to another level of a mission).
    static constexpr std::int32_t kStairLandingRings = 2;
    static constexpr std::int32_t kFallLandingRings = 4;
    // True when grid cell (cx, cy) of `target_floor` is air; false off the grid. The landing
    // search's "never onto air" asks this. Defined in walker.cpp.
    [[nodiscard]] bool air_cell(int target_floor, std::int32_t cx, std::int32_t cy) const;
    // Delayed spawns are intangible (out of the obmap), so entity probes
    // cannot see them. True when any live dormant walker's footprint overlaps
    // probe's bbox on probe's floor — the check spawn placements use so a new
    // body is never stacked onto (and can never consume) a walker that has
    // not entered the world yet. Side-effect-free, RNG-free; only ever true
    // when a dormant walker exists, so stock levels are byte-identical.
    bool dormant_occupies_spot(const walker* probe) const;
    // Entity-only occupancy probe for the delayed-spawn wake decision: true
    // when a live blocking entity (living / generator / solid weapon-order
    // scenery) overlaps ob's bbox at its current spot and floor. Deliberately
    // no grid half: the authored spot's terrain is the author's business
    // (legacy wakes never re-validated it) — a wake relocates only to solve
    // ENTITY overlap, never to second-guess terrain.
    bool wake_spot_blocked(walker* ob);
    // Deterministic same-floor nudge for a delayed-spawn wake whose authored
    // spot is blocked by a live entity: ring-by-ring, row-major scan (the
    // land_on_nearest_clear_cell order, no RNG) for the nearest clear cell
    // within kWakeNudgeRadius rings. Moves ob and returns true, or leaves it
    // untouched and returns false (caller defers the wake to the next tick).
    bool relocate_to_nearest_wake_spot(walker* ob);

    // 2026-07-10 guard facing gate (docs/GAMEPLAY_FIXES_FROM_CLASSIC.md).
    // True when the straight cell ray between the two walkers' centers
    // crosses no sight-opaque tile (tree crowns/trunks and wall faces — the
    // grid bytes an unowned projectile can never pass). Water, lava,
    // boulders, columns and torches stay transparent (projectiles fly over
    // them), so ranged guards keep engaging across them. Deterministic and
    // RNG-free; cross-floor pairs are never in sight.
    bool clear_sight_line(const walker* from, const walker* to);

    // Search the obmap spiral for the first foe met; fall back to the
    // nearest-foe scan when it finds none or leaves the map. That scan is
    // floor-blind except for a flyer on a level with floors, who is answered
    // the nearest foe on its own floor when there is one (#512).
    walker* find_near_foe(walker* ob);
    // Scan all live, non-dormant foes and return the nearest by 2D distance;
    // floor-blind except for a flyer on a level with floors (#512).
    walker* find_nearest_foe(walker* ob);
    // The one test of a foe candidate that the quick foe search, the full scan, the range finder
    // (find_foes_in_range) and og::reach::shut_out ask: `w` is alive, awake (not dormant), visible
    // (not hidden), not friendly to `searcher`, and a Living or a Generator. No cloak roll (each
    // search makes its own), no draw. Defined at the end of game_world.cpp.
    [[nodiscard]] static bool foe_candidate(const walker& searcher, const walker& w);
    // foe_candidate's half that asks nothing of the searcher: `w` is alive, awake (not dormant),
    // visible (not hidden), and a Living or a Generator. The census of a mission's levels
    // (og::mission::Routes) asks it too. Defined at the end of game_world.cpp.
    [[nodiscard]] static bool foe_body(const walker& w);
    // The full foe scan's answer, kept in its one pass: the nearest foe on any
    // floor and, for a living that flies on a level with more than one floor,
    // the nearest on its own floor (#512). With Gameplay Fixes on a candidate
    // that would replace either pick and that only a locked door keeps the
    // searcher from (og::reach, asked of one Asker for the whole scan) is
    // passed over for both (fix BJ).
    struct NearestFoePick
    {
        walker* any = nullptr;
        std::int32_t any_distance = 10000;
        walker* own = nullptr;
        std::int32_t own_distance = 10000;
        int own_floor = -1;  // -1: the searcher does not fly, or the level has one floor
        std::optional<og::reach::Asker> asker;  // the searcher, for the door question
        void set_searcher(walker& ob, int floors);
        void offer(walker* foe, std::int32_t distance);
        [[nodiscard]] walker* answer() const;
    };
    // The nearest live stain on who's floor (squared centre distance under
    // 800), or nullptr; a stain on another floor is never answered (#456).
    walker* find_nearest_blood(walker* who);
    // Every stain find_nearest_blood would consider (live FAMILY_STAIN
    // treasure on who's floor, squared centre distance under 800), nearest
    // first; ties keep fxlist order. Draw-free; empty for a null who.
    std::vector<walker*> find_blood_in_reach(walker* who);
    walker* find_nearest_player(walker* ob);
    std::list<walker*> find_in_range(const std::list<std::unique_ptr<walker>>& somelist,
                                     std::int32_t range, std::int32_t* howmany, walker* ob);
    // The live, awake, visible, non-friendly Livings and Generators within range (foe_candidate);
    // no cloak roll. While a bot's cast rule is asked (cast_rule_for names it) a candidate only a
    // locked door keeps that bot from is left out of the list and the count (Gameplay Fixes BJ).
    std::list<walker*> find_foes_in_range(const std::list<std::unique_ptr<walker>>& somelist,
                                          std::int32_t range, std::int32_t* howmany, walker* ob);
    // Live hostile weapons in range; normal projectiles use weaplist, and
    // allegiance is walker::is_friendly's (each weapon's own colour with Gameplay
    // Fixes AZ, a rider's its walker's; the owner chain classic).
    std::list<walker*> find_foe_weapons_in_range(const std::list<std::unique_ptr<walker>>& somelist,
                                                 std::int32_t range, std::int32_t* howmany, walker* ob);
    // Other live friendly Living actors in range; excludes the searcher.
    std::list<walker*> find_friends_in_range(const std::list<std::unique_ptr<walker>>& somelist,
                                             std::int32_t range, std::int32_t* howmany, walker* ob);

    void create_new_grid();
    void resize_grid(int width, int height);
    void delete_grid();
    // Drops every object of this world, the other levels of the mission it
    // is the root of with them (a load, a clear), and restarts the ids.
    void delete_objects();
    // Drops every object of this level only: the mission it belongs to keeps
    // every level, and the ids already given stay taken (the level editor's
    // Level > Clear all objects).
    void delete_level_objects();
    void clear();
    // Live Livings not friendly to myguy, in every level of the mission.
    short remaining_foes(walker* myguy) const;

    // Reset per-level run counters when starting a fresh mission attempt.
    // Without this, same-level retries can inherit timeout progress.
    void reset_level_progress();

    // Per-level weather: GAMEPLAY-INERT render hint (see core/weather.h).
    // Defaults to None and resets on every level load; only the authoritative
    // side rolls (roll_weather), clients receive the kind via WorldSnapshot.
    // The sim must never branch on it.
    [[nodiscard]] WeatherKind weather() const noexcept { return weather_; }
    void set_weather(WeatherKind kind) noexcept { weather_ = kind; }
    // Authoritative-only roll from (level id, process-wide nonce). Never
    // called on client mirror worlds and never consumes the sim RNG.
    void roll_weather();

    // Run one simulation tick. A lone world (and a root whose mission holds no
    // other level) runs its own tick; a mission's root runs the mission's tick
    // (og::mission::Mission::tick), which turns every awake level. A level of
    // a mission is never ticked on its own: that is a programming error
    // (asserted; a release build does nothing).
    void tick();

    // The level on_load dispatch, factored out of tick() so a staged lobby
    // world can run it before the first tick (spawns land in the preview,
    // announcements queue in the staged event log). Latch-guarded on
    // last_level_id_ — tick() calls the same method, so on_load exists
    // exactly once per (world, level) whichever site reaches it first.
    void run_pending_level_on_load();

    // Mark the level on_load dispatch as already delivered WITHOUT running
    // it: the authoritative adopter of a staged world transfers the latch
    // truthfully (the staged world ran on_load and the adopted state IS that
    // world's state). Mirrors keep the latch armed instead (apply_snapshot's
    // tick-0 branch, PR #195) — they never tick, so it stays inert there.
    void claim_level_load_latch() noexcept { last_level_id_ = id; }

    // True while the level on_load dispatch is still owed for the current
    // world id (the latch is armed). Adoption tests pin the truthful-claim
    // contract through this read.
    [[nodiscard]] bool owes_level_on_load() const noexcept
    {
        return last_level_id_ != id;
    }

    // The MODE-LESS stage step (docs/lineup-design.md C2), the twin of
    // og::sim::mode_stage_init for the levels no mode owns: dispatches the
    // on_lineup_stage hook a pack registered (packs/core, wildcard level
    // -1), which applies the per-team map-unit strip and the FILL squads.
    // Returns true iff a hook actually ran. A mode-owned world already had
    // its stage step and is skipped; with no hook registered the call
    // writes nothing and draws no RNG, so a classic world is byte-identical
    // either way.
    bool run_lineup_stage_step();

    // The stage->adoption handoff for that step, keyed on the level id: the
    // stager ran the step on the staged world, and the adopted world IS
    // that world's state, so its first tick must not run it again. Level-
    // keyed rather than a bare flag so an unconsumed claim (an adopted
    // level abandoned before its first tick) cannot suppress the NEXT
    // level's step. Never serialized — mirrors do not tick, which is the
    // same reason the on_load latch stays armed on them.
    void claim_staged_lineup_stage() noexcept
    {
        staged_lineup_stage_level_ = id;
    }
    [[nodiscard]] bool consume_staged_lineup_stage_claim() noexcept
    {
        const bool claimed = (staged_lineup_stage_level_ == id);
        staged_lineup_stage_level_ = -1;
        return claimed;
    }

    std::uint32_t tick_count_ = 0;
    og::sim::SimRandom rng_;
    // While walker::line_check_flight flies its test weapon (Gameplay Fixes BD) this names that
    // weapon, and one answer differs for it: query_grid_passable takes an arrow slit as open and
    // draws nothing, as it does for a quiet question (fix BD). (A live enemy door stops it without
    // the clash roll as it stops every weapon with the setting on, Gameplay Fixes BM, so no mark
    // is needed for that.) Null at every other time; never saved, never sent. The old game's field
    // has the same name.
    const walker* slit_open_for = nullptr;
    // While living::check_special asks a bot's cast rule (its family's check_special_ai, through
    // living::cast_rule) this names that bot, and find_foes_in_range, asked by it, leaves out of its
    // list and its count every candidate that only a locked door keeps the bot from (Gameplay Fixes
    // BJ; og::reach::door_shut). Null at every other time, and for a walker og::reach::asks does not
    // name; never saved, never sent. Set and cleared by CastRuleScope alone.
    const walker* cast_rule_for = nullptr;
    // Names `bot` in cast_rule_for for its lifetime and puts the old value back on every way out.
    class CastRuleScope
    {
    public:
        CastRuleScope(GameWorld& world, const walker* bot) : world_(world), before_(world.cast_rule_for)
        {
            world_.cast_rule_for = bot;
        }
        ~CastRuleScope() { world_.cast_rule_for = before_; }
        CastRuleScope(const CastRuleScope&) = delete;
        CastRuleScope& operator=(const CastRuleScope&) = delete;

    private:
        GameWorld& world_;
        const walker* before_;
    };
    // Game state flags written in-place by tick().
    short level_done = 0;
    bool game_ended = false;
    bool completion_events_emitted = false;
    short next_level = -1;
    short ending = 0;
    // stops enemies from acting
    std::int32_t enemy_freeze = 0;
    // 'moderate' speed setting
    signed char timer_wait = 6;
    char end = 0;
    bool retry = false;
    float control_hp = 0.0f;
    bool withdraw_requested = false;
    short withdraw_level = -1;
    // True while no seat plays this level: no connected client holds a seat
    // and no dropped player is still in its disconnect grace window (a
    // spectator room, autoplay, a room every player has left). Only such a
    // level times out (36000 ticks, see tick()); a played level never does,
    // as in the old game. A server-only transient: GameServer::step stamps
    // it before every tick, it is not in the snapshot or the hash, and
    // clear() leaves it alone. Worlds ticked without a server (the parity
    // runner, the text protocol, unit worlds) keep false: no limit.
    bool level_unattended = false;

    // Gameplay-relevant values that will migrate off SaveData/session.
    std::uint32_t m_score[4] = {};
    short my_team = 0;
    short allied_mode = 0;
    short ctf_requested_team_count = 0;
    short ctf_requested_capture_limit = 0;
    short ctf_requested_respawn_ticks = 0;
    // RETIRED (amendment B5): snapped to 0 by both
    // sync_world_from_save_data twins and by apply_mode_state, so
    // og.match_setting("strip_troops") always answers 0.
    short ctf_requested_strip_scenario_troops = 0;
    // Lobby-requested match time limit in SIM TICKS; 0 = the map's own value
    // (#241). Scripted modes read it as og.match_setting("time_limit") and
    // resolve it against their manifest row through match.resolve_limit.
    // NOT the .glad level field of the same name — that one is the par/time
    // BONUS clock and lives in time_bonus_limit (level_file_io.cpp:238).
    // Independent of the 36000-tick timeout of a level nobody plays
    // (level_unattended), which ends that level as a LOSS.
    short ctf_requested_time_limit = 0;
    // Lobby-requested per-team FILL wheel and MAP UNITS box (amendment
    // B1-B4). Index is the team (0..3); 0 is the default on both.
    // fill: 0 = NONE (amendment 4 E1), 1 = WEAK, 2 = FAIR, 3 = STRONG,
    // 4 = BRUTAL.
    // map_units: 0 = the map's own authored units on this team are fielded,
    // 1 = they are not. Scripted modes read them as
    // og.match_setting("fill_1") .. ("map_units_4").
    std::array<short, 4> ctf_requested_fill = {};
    std::array<short, 4> ctf_requested_map_units = {};
    // Classic (non-CTF) respawn mode: 0 = off (legacy), 1 = heroes respawn,
    // 2 = heroes + level-authored AI livings respawn ("endless battle"),
    // 3 = only Team 1 heroes respawn (player-facing Team 1 = internal team 0).
    short respawn_mode = 0;
    // Generator spawn-rate percent: 0 = default (100). Scales the level-side
    // Bernoulli bound in walker::act_generate; 100 is an exact integer
    // identity, keeping the default RNG stream byte-identical.
    short generator_rate = 0;
    // Session permadeath mirror (SaveData::keep_fallen_heroes, synced by both
    // sync_world_from_save_data twins). 0 = permadeath on win (legacy): a
    // fallen hero is lost, so the life gem carries full salvage value.
    // Nonzero = fallen heroes return, so death() drops the gem at HALF value
    // (the hero's growth already survives — full salvage would double-dip).
    // Default 0 keeps parity scenarios and legacy content byte-identical.
    short keep_fallen_heroes = 0;
    // The New Specials setting as this session plays it (SaveData::
    // new_specials, synced by both sync_world_from_save_data twins, by
    // InitialSetup and by the snapshot). 0 = classic kits. Parity,
    // hand-built and load-time scratch worlds stay classic with no code
    // running; both sync twins, InitialSetup and the snapshot stamp 1 when
    // the session has it on. Deliberately NOT reset in clear(): every
    // install path re-stamps it, like respawn_mode and generator_rate.
    short new_specials = 0;
    // The Gameplay Fixes setting as this session plays it (SaveData::
    // gameplay_fixes, synced the same way as new_specials above). 0 = the
    // classic game, bugs included; 1 = the fixed branches of the classic
    // specials are in play. Parity rows, hand-built and load-time scratch
    // worlds stay classic with no code running, which is what keeps every
    // classic golden byte-identical. Deliberately NOT reset in clear(): every
    // install path re-stamps it, like new_specials.
    short gameplay_fixes = 0;
    // Networked control policy (protocol v8 / snapshot v9, company-basecamp
    // design §4.1/§4.4): 0 = legacy (any seat may claim any walker — every
    // local/solo session and cross-control-ON lobbies), 1 = owner-locked
    // (claims restricted to the owning machine's characters). Set only by
    // the networked host installs; the defaults keep local play and the
    // parity goldens byte-identical.
    std::uint8_t control_policy = 0;
    // Per-global-player machine map, indexed by global player index (16 ==
    // kMaxGlobalPlayers, net_transport.h). Low 7 bits = machine id (the
    // owning peer's lowest bound global player index); bit7 = "this player's
    // machine deployed >= 1 character this level"; 0xff = no player bound.
    std::array<std::uint8_t, 16> player_machine = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    // The respawn engine's state (queue, timers, rotation serial, team
    // anchor arrays). Classic and scripted modes read/write this SAME
    // storage, and the snapshot carries it as its own block.
    og::sim::RespawnState respawn;
    // Scripted-mode (TYPE_SCRIPTED) match state. Reset at level load beside
    // `ctf`; carried across the LevelRuntimeData world handoff. Not yet in
    // WorldSnapshot (the coordinated bump lands with the CTF retirement).
    og::sim::ModeState mode;
    short current_scenario = 0;
    int guy_id_counter = 0;
    std::uint8_t current_palette_id = 0;
    bool pending_exit_prompt = false;
    bool paused = false;
    std::uint8_t pause_player_index = 0xff;
    std::set<int> completed_levels;
    // Campaign decision values (og.campaign_var, read-only from the sim).
    // The authoritative level-load sync sites clear-then-copy the campaign's
    // registered var names from the save — replace, never merge — so
    // GameWorld::clear() needs no edit and stale values cannot leak across
    // levels or campaigns. Deliberately NOT in WorldSnapshot: mirrors never
    // run Lua (docs/campaign-scripting-design.md).
    std::vector<std::pair<std::string, std::int32_t>> campaign_vars;
    std::function<std::unique_ptr<walker>(Order, std::int32_t)> entity_factory;
    std::function<const PixieData*(walker&, Order, std::int32_t)> entity_configurator;
    std::function<void(walker*, Order, std::int32_t)> entity_derived_stats;
    // Scenario-title lookup seam. The reader lives in the resources component
    // (og::data::load_scenario_title) and gameplay may not depend on resources
    // (docs/ARCHITECTURE.md), so the owning layer installs the provider
    // when it wires the world's entity services — same injection pattern as
    // entity_factory above. Unset means "no title reader available": callers
    // get the same "none" a failed read returns.
    std::function<std::string(const char*)> scenario_title_provider;
    bool applying_snapshot_ = false;

private:
    friend class og::mission::Mission;
    friend og::mission::Mission& og::mission::make_root(GameWorld& world);

    // The pieces of a tick, shared by a lone world's tick() and a mission's
    // (og::mission::Mission::tick), so each rule has one implementation.
    // Resets the end of the last tick: game_ended, next_level, ending.
    void clear_end_flags() noexcept;
    // The head: the clock advances, then this level's on-load latch and count
    // (start_level_turn), then the timeout of a level nobody plays. False when
    // that timeout ended the tick.
    bool tick_head(og::sim::SimEventLog& events);
    // A level's own start of turn: its on-load latch, then its tick count.
    void start_level_turn();
    // FREEZE TIME counts down one tick.
    void run_freeze_countdown(og::sim::SimEventLog& events);
    // The object and weapon turns. With fold_census on (a lone world) each turn
    // lowers level_done when the walker is a live foe; a mission counts its
    // foes in one census after every level's turn instead. False when a
    // withdraw raised during the turns ended the tick.
    bool run_level_turn(bool fold_census);
    // A lone world's exit scan: a live exit pad turns "no foes, no exit" (2)
    // into "cleared, walk to the exit" (1).
    void scan_exits();
    // The completion decision (the scripted mode's, or the classic one with
    // its first-tick strip and lineup step, the win, the end latch and the
    // respawn step). True when the tick ended the level or the mission.
    bool run_tick_tail();
    // The stale-link sweep, then the dead sweep.
    void sweep_level();
    // A foe in the census that holds a level open: a Living not friendly to
    // the player's team (my_team). Dormant and hidden ones count; the caller
    // checks that it is alive.
    [[nodiscard]] bool census_foe(const walker& ob) const;
    // A live exit pad (an exit treasure that is not dead).
    [[nodiscard]] static bool live_exit_pad(const walker& ob);
    // A walker that changes level leaves this level's object list (no removed
    // id logged, the living census follows) / joins it, keeping its id.
    std::unique_ptr<walker> release_from_oblist(walker& entity);
    void adopt_into_oblist(std::unique_ptr<walker> entity);

    // A new grid (made, resized or freed): the network delta's dirty tiles start over, and so do
    // og::reach's terrain maps.
    void grid_replaced() noexcept
    {
        clear_grid_dirty_tiles();
        reach_maps.note_terrain();
    }
    // find_foes_in_range's cast-rule filter (Gameplay Fixes BJ): `w` is left out when the walker
    // asking (`ob`) is the bot cast_rule_for names and only a locked door keeps it from `w`; the
    // range finder's one Asker of `ob` is made on the first candidate it asks about. Defined at the
    // end of game_world.cpp.
    bool cast_rule_leaves_out(walker& ob, const walker& w, std::optional<og::reach::Asker>& asker) const;
    walker* add_to_list(Order order, std::int32_t family,
                        EntityList& target_list,
                        bool count_living, bool atstart);
    void attach_entity_to_world(walker& entity);
    std::uint32_t assign_entity_id(walker& entity);
    void index_entity(walker& entity);
    void remove_from_id_index(const walker* entity);
    void invalidate_entity_tracking();
    void rebuild_id_index();
    // A level that joins a mission with its content already in it
    // (og::mission::Mission::adopt_level): every entity takes a new id from
    // the counter assign_entity_id draws from, the links an entity holds to
    // itself follow the new id, the id index is rebuilt and the removed-id
    // log emptied.
    void renumber_entities();

    std::uint32_t level_tick_count_ = 0;
    int last_level_id_ = -1;
    // The level id whose lineup stage step the stager already ran (-1 = none).
    int staged_lineup_stage_level_ = -1;
    WeatherKind weather_ = WeatherKind::None;
    std::function<void()> detach_callback_;
    std::uint32_t next_entity_id_ = 1;
    bool entity_tracking_dirty_ = false;
    std::vector<std::uint32_t> removed_entity_ids_;
    std::vector<std::pair<short, short>> grid_dirty_tiles_;
    // Main-thread only. Future networking I/O must queue work onto the game loop
    // thread before reading or mutating GameWorld state. The cache is derived
    // from the active entity lists and repaired internally by GameWorld.
    std::unordered_map<std::uint32_t, walker*> id_index_;
    SaveData* gameplay_save_ = nullptr;
    og::sim::SimEventLog* gameplay_sim_events_ = nullptr;
    cfg_store* gameplay_config_ = nullptr;
    std::unique_ptr<og::script::WorldScripts> scripts_;
    // See mission() and mission_root() above. Declared after scripts_ so a
    // root's levels go before its script VM.
    std::unique_ptr<og::mission::Mission> mission_;
    GameWorld* mission_root_ = nullptr;
};

// Floor-awareness HUD label. Empty => call sites draw NOTHING (single-floor
// frames stay byte-identical). Game modes re-label by editing ONLY this
// function; every surface (SDL FOES-box row, curses status line) updates
// automatically. Call sites key on non-empty, never on floor_count.
// walker_floor is clamped to [0, floor_count-1] (mirror int8 safety —
// attacker-controllable on a network mirror). Pure display: no RNG, no
// mutation, never on the tick path.
std::string floor_hud_label(const GameWorld& world, int walker_floor);
