/* Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/mission_exits.h>

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/core/pixdefs.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/obmap.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/sim_event_log.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>

#include <algorithm>
#include <bitset>
#include <cassert>
#include <cstddef>
#include <utility>
#include <vector>

namespace og::mission {

namespace {

// The mission `world` is in, or null for a lone world.
const Mission* mission_of(const GameWorld& world) noexcept
{
    const GameWorld* root = world.mission_root();
    // plumbing: a level of a mission asks its root; a root or a lone world asks itself
    return (root != nullptr) ? root->mission() : world.mission();
}

bool in_object_list(const GameWorld& level, const walker& w)
{
    return std::any_of(level.oblist.begin(), level.oblist.end(),
                       [&w](const auto& uptr) { return uptr.get() == &w; });
}

// Is `w` on a FOLLOW order (the one Yell gives) at the moment?
bool on_follow(const walker& w)
{
    const statistics* stats = w.stats();
    // rule: A follower that rejoins its leader follows again (design 7.3): a walker whose leader
    //   leaves its level is noted as following when its current order is FOLLOW.
    // tests: MissionBelongings.a_follower_that_rejoins_its_leader_in_a_level_with_no_foe_follows_and_answers_the_next_yell
    return stats != nullptr && !stats->commands.empty() &&
           stats->commands.front().commandtype == COMMAND_FOLLOW;
}

// Every link from a walker of `level` to `gone` (foe, leader, owner, collision
// partner, controller) is dropped; a leader or an owner lost this way is
// remembered by id.
void drop_links_to(GameWorld& level, const walker& gone)
{
    const auto drop = [&gone](walker* ob) {
        // plumbing: the walker that leaves drops its own links (drop_own_links)
        if (ob == nullptr || ob == &gone)
            return;
        // rule: After a move to another level no walker holds a pointer to a walker in another
        //   level: every walker, effect and weapon of the level the mover left drops its foe,
        //   leader, owner, collision partner and controller links to the mover, and remembers the
        //   leader and the owner it lost by id.
        // tests: Mission.a_move_drops_every_link_between_the_two_levels_and_remembers_leaders
        if (ob->foe() == &gone)
            ob->set_foe(nullptr);
        if (ob->leader() == &gone)
        {
            ob->set_remembered_leader_id(gone.entity_id());
            ob->set_remembered_follow(on_follow(*ob));
            ob->set_leader(nullptr);
        }
        if (ob->owner() == &gone)
        {
            ob->set_remembered_owner_id(gone.entity_id());
            ob->set_owner(nullptr);
        }
        if (ob->collide_ob() == &gone)
            ob->set_collide_ob(nullptr);
        if (statistics* stats = ob->stats(); stats != nullptr && stats->controller() == &gone)
            stats->set_controller(nullptr);
    };
    // plumbing: the three lists the stale-link sweep walks
    for (const auto& uptr : level.oblist)
        drop(uptr.get());
    // plumbing: the three lists the stale-link sweep walks
    for (const auto& uptr : level.fxlist)
        drop(uptr.get());
    // plumbing: the three lists the stale-link sweep walks
    for (const auto& uptr : level.weaplist)
        drop(uptr.get());
}

// The walker that leaves drops its foe, leader, owner, collision partner,
// controller (unless it controls itself) and path; it remembers the leader
// and the owner it lost by id.
void drop_own_links(walker& w)
{
    w.set_foe(nullptr);
    // rule: After a move to another level the mover holds no pointer into the level it left: its
    //   foe, leader, owner, collision partner and a controller other than itself are dropped, with
    //   its path; the leader and the owner it lost are remembered by id.
    // tests: Mission.a_move_drops_every_link_between_the_two_levels_and_remembers_leaders
    if (w.leader() != nullptr)
    {
        w.set_remembered_leader_id(w.leader()->entity_id());
        w.set_remembered_follow(on_follow(w));
        w.set_leader(nullptr);
    }
    if (w.owner() != nullptr)
    {
        w.set_remembered_owner_id(w.owner()->entity_id());
        w.set_owner(nullptr);
    }
    w.set_collide_ob(nullptr);
    if (statistics* stats = w.stats(); stats != nullptr && stats->controller() != &w)
        stats->set_controller(nullptr);
    w.path_to_foe.clear();
}

// The hidden rider a possessed host carries, when the host is the visible side
// of a possession and the rider is in the host's object list.
walker* hidden_rider(GameWorld& level, const walker& host)
{
    // rule: A possessed host that changes level carries its hidden rider with it, and the two keep
    //   their link; a hidden walker (a rider) carries nobody.
    // tests: Mission.a_possessed_host_carries_its_hidden_rider
    if (host.hidden() || host.possess_link() == 0)
        return nullptr;
    walker* rider = level.find_by_id(host.possess_link());
    // rule: (the same rule: the rider is the hidden walker linked back to the host)
    // tests: Mission.a_possessed_host_carries_its_hidden_rider
    if (rider == nullptr || !rider->hidden() || rider->possess_link() != host.entity_id() ||
        !in_object_list(level, *rider))
        return nullptr;
    return rider;
}

// Is `thing` a live thing of `owner`'s?
bool owned_by(const walker& thing, const walker& owner)
{
    return thing.dead() == 0 && thing.owner() == &owner && &thing != &owner;
}

// Every live thing of `level` that `owner` owns is asked once, in list order
// (the object, the effect, then the weapon list), with `level` the level being
// run, whether it goes along when its owner leaves (design 6.4). A thing that
// answers "take me" and is still his is added to `along`, with him.
void ask_belongings(GameWorld& level, walker& owner,
                    std::vector<std::pair<walker*, walker*>>& along)
{
    MissionLevelScope in_level(level);
    std::vector<walker*> owned;
    const auto collect = [&owner, &owned](const GameWorld::EntityList& list) {
        // plumbing: the three lists the stale-link sweep walks
        for (const auto& uptr : list)
            // plumbing: (the same scan: the live things of his)
            if (uptr != nullptr && owned_by(*uptr, owner))
                owned.push_back(uptr.get());
    };
    collect(level.oblist);
    collect(level.fxlist);
    collect(level.weaplist);
    // plumbing: each thing is asked once, in the order collected
    for (walker* thing : owned)
    {
        // rule: Before a walker's links are dropped on a move (the authoritative move, never a
        //   mirror's), every live thing it owns in the level it leaves is asked once, in list order,
        //   with that level being run, whether it goes along (its family's on_owner_leaves_level
        //   hook): one that answers true and is still his goes with him and is his again on
        //   arrival; an attack that rides or returns ends in its hook and settles what it owes; a
        //   thing with no hook stays where it stands, remembering him (design 6.4).
        // tests: MissionBelongings.a_druids_ring_and_a_magic_shield_go_up_a_stair_with_their_wearer_and_still_protect_there
        // tests: MissionBelongings.a_soldier_with_a_blade_out_takes_a_stair_and_can_throw_again
        // tests: MissionBelongings.a_meteor_rain_left_behind_runs_out_its_time_and_its_kills_are_credited
        if (owned_by(*thing, owner) &&
            og::script::hooks::on_owner_leaves_level(thing, &owner).value_or(false) &&
            owned_by(*thing, owner))
            along.emplace_back(thing, &owner);
    }
}

// `arrived` has just come into `level` by a move. What the move brings into
// one level takes each other up again at once (follow_memory), in list order
// (the object, the effect, then the weapon list): `arrived` a leader or an
// owner it remembers there, and every live thing of the level that remembers
// `arrived` as its leader or as the owner it was left by. The move runs at the
// end of a tick, so no seat's input and no turn of the next tick sees the two
// in one level and unlinked: an owner's first act there sees his standing
// things as his, and a caster back in the level of its marker owns it again
// before it can lay another (design 6.4). The effect list takes no turn, so
// for a thing there this is the only place its owner is taken up again. No
// shipped thing of that list is led or owned by a walker that changes level
// (a teleporter pad's leader is its partner pad, which never moves), but a
// pack's script can give one an owner (og.add_fx_ob, then set_owner), and
// drop_links_to remembers him by id when he leaves.
void take_up_on_arrival(GameWorld& level, walker& arrived)
{
    MissionLevelScope in_level(level);
    follow_memory(level, arrived);
    const auto take_up = [&level, &arrived](const GameWorld::EntityList& list) {
        // plumbing: the three lists, in list order
        for (const auto& uptr : list)
            // rule: A move takes up at once what it brings into one level: the mover a leader or
            //   an owner it remembers there, and every live thing of the arrival level's lists
            //   (objects, effects, weapons) that remembers the mover as its leader or as the owner
            //   it was left by (a follower, a wall, a banner, a mine, a marker, a summon, an effect
            //   a script gave him); a rider carried with its host the same. They are linked before
            //   any seat's input and before any turn of the next tick (design 6.2, 6.4).
            // tests: MissionBelongings.a_skeleton_that_leaves_and_returns_can_shatter_its_walls_and_they_count_toward_its_cap
            // tests: MissionBelongings.a_ghost_riding_a_host_into_its_leaders_level_follows_him_from_the_tick_it_lands
            // tests: MissionBelongings.a_ghost_riding_a_host_into_its_followers_level_leads_it_from_the_tick_it_lands
            // tests: MissionRoutes.a_leader_back_in_its_followers_level_is_taken_up_by_them_in_the_move
            // tests: MissionExits.a_seated_mage_back_in_a_level_lays_one_marker_there_on_its_first_tick
            // tests: MissionExits.a_seated_archmage_keeps_one_marker_in_each_level
            // tests: MissionScripts.an_effect_a_script_gave_a_hero_is_his_again_on_the_tick_he_comes_back
            if (uptr != nullptr && uptr->dead() == 0 &&
                (uptr->remembered_leader_id() == arrived.entity_id() ||
                 uptr->remembered_owner_id() == arrived.entity_id()))
                follow_memory(level, *uptr);
    };
    take_up(level.oblist);
    take_up(level.fxlist);
    take_up(level.weaplist);
}

// The level's collision map learns a walker that arrives at (x, y), unless it
// is ignored, dormant or hidden.
void place(GameWorld& level, walker& w, std::int16_t x, std::int16_t y)
{
    MissionLevelScope in_level(level);
    w.setxy(x, y);
    // rule: A walker that arrives in a level enters its collision map at the arrival spot, unless it
    //   is ignored, dormant or hidden (those stay out of every collision map).
    // tests: Mission.a_move_carries_the_walker_with_its_id_census_and_collision_entries
    // tests: Mission.an_ignored_dormant_or_hidden_walker_arrives_outside_the_collision_map
    if (level.myobmap != nullptr && !w.ignore() && !w.dormant() && !w.hidden())
        level.myobmap->add(&w, w.xpos(), w.ypos());
}

// The spot a move lands on in `target` (design 6.2): the arrival spot when it
// is clear, else the nearest clear cell; nothing when none is.
std::optional<std::pair<std::int32_t, std::int32_t>>
landing_spot(GameWorld& target, walker& mover, std::int16_t x, std::int16_t y,
             TransferKind kind)
{
    MissionLevelScope in_target(target);
    // rule: A move lands on its arrival spot when that is passable and free of bodies; otherwise
    //   on the nearest clear cell around it, ring by ring from the north-west: a stair searches 2
    //   rings and never lands on air, a fall 4 rings and may land on air, an exit pad or a script
    //   4 rings and never on air. With nothing clear the move is refused.
    // tests: Mission.an_arrival_on_a_clear_spot_lands_exactly_there
    // tests: Mission.a_blocked_arrival_takes_the_nearest_clear_cell_ring_by_ring
    // tests: Mission.a_stair_searches_two_rings_and_a_fall_four
    // tests: Mission.only_a_fall_lands_on_air
    // tests: Mission.an_arrival_with_nothing_clear_in_reach_is_refused
    const bool avoid_air = kind != TransferKind::Fall;
    const std::int32_t rings = (kind == TransferKind::Stair) ? GameWorld::kStairLandingRings
                                                              : GameWorld::kFallLandingRings;
    const std::int32_t cx = (x + mover.sizex() / 2) / GRID_SIZE;
    const std::int32_t cy = (y + mover.sizey() / 2) / GRID_SIZE;
    if (!(avoid_air && target.air_cell(cx, cy)) &&
        target.landing_clear(&mover, x, y))
        return std::make_pair(std::int32_t{x}, std::int32_t{y});
    return target.nearest_landing_cell(mover, cx, cy, rings, avoid_air);
}

// Tells the display a queued move landed: one LevelMove event, stamped with
// the level it came to.
void announce_move(og::sim::SimEventLog& events, const TransferRequest& request)
{
    const std::uint8_t stamp = events.current_level_;
    events.current_level_ = static_cast<std::uint8_t>(request.target_level);
    events.push(og::sim::EventKind::LevelMove, request.entity_id,
                og::sim::pack_level_move({static_cast<std::uint8_t>(request.kind),
                                          static_cast<std::uint8_t>(request.source_level),
                                          static_cast<std::uint8_t>(request.target_level)}));
    events.current_level_ = stamp;
}

}  // namespace

// --- Mission ----------------------------------------------------------------

Mission::Mission(GameWorld& root) noexcept : root_(&root), holder_(&root)
{
}

Mission::~Mission() = default;

GameWorld* Mission::add_level(std::unique_ptr<GameWorld> level)
{
    // rule: A mission holds at most kMaxLevels levels; past that, and for a missing level or a
    //   world that already is the root of a mission or a level of one, add_level refuses (null,
    //   nothing changes in the mission).
    // tests: Mission.a_mission_refuses_a_level_past_its_limit_and_a_level_of_another_mission
    if (level == nullptr || level->mission_ != nullptr || level->mission_root_ != nullptr ||
        level_count() >= kMaxLevels)
        return nullptr;
    // rule: A level joins a mission empty and its content is loaded after, so that every entity in
    //   it draws its id from the root's counter: a level that already holds an entity, alive or
    //   dead, in any list, is refused (its ids could be the root's).
    // tests: Mission.ids_are_unique_across_the_levels_of_a_mission
    if (!level->oblist.empty() || !level->fxlist.empty() || !level->weaplist.empty() ||
        !level->dead_list.empty())
        return nullptr;
    GameWorld& member = *level;
    bind_member(member);
    members_.push_back(std::move(level));
    return &member;
}

std::unique_ptr<GameWorld> Mission::remove_level(GameWorld& level)
{
    const int index = index_of(level);
    // rule: The entry level is never taken out of its mission, nor is a world that is no level of
    //   it: remove_level refuses (null, nothing changes).
    // tests: Mission.taking_a_level_out_moves_the_later_levels_down_with_their_flags_and_spots
    if (index <= 0)
        return nullptr;
    assert(holder_ == root_ && "a level is taken out of its mission outside every level's scope");
    const auto at = members_.begin() + (index - 1);
    std::unique_ptr<GameWorld> removed = std::move(*at);
    members_.erase(at);
    // The awake flags of the levels after it move down one bit (index + 1 may be 32).
    const std::uint64_t flags = awake_;
    awake_ = static_cast<std::uint32_t>((flags & ((std::uint64_t{1} << index) - 1u)) |
                                        ((flags >> (index + 1)) << index));
    // rule: The levels after a level taken out move down one index with their arrival spots; a
    //   level whose spot was never noted had none to take out.
    // tests: Mission.taking_a_level_out_moves_the_later_levels_down_with_their_flags_and_spots
    if (static_cast<std::size_t>(index) < arrival_spots_.size())
        arrival_spots_.erase(arrival_spots_.begin() + index);
    // The queued moves name levels by index, and the census and exits were made for the old list.
    transfers_.clear();
    routes_ = Routes{};
    removed->mission_root_ = nullptr;
    return removed;
}

void Mission::bind_member(GameWorld& member)
{
    member.mission_root_ = root_;
    member.entity_factory = root_->entity_factory;
    member.entity_configurator = root_->entity_configurator;
    member.entity_derived_stats = root_->entity_derived_stats;
    member.scenario_title_provider = root_->scenario_title_provider;
    member.gameplay_save_ = root_->gameplay_save_;
    member.gameplay_sim_events_ = root_->gameplay_sim_events_;
    member.gameplay_config_ = root_->gameplay_config_;
    hand_settings(*root_, member);
    // A level of a mission runs its scripts in the root's VM (GameWorld::scripts). A VM of its
    // own, built before it joined (a storey a generator built alone, whose Livings ran the level's
    // spawn hook as they were placed, then assemble_stack), would never be reached again: it is
    // dropped.
    member.scripts_.reset();
}

void Mission::adopt_level(std::unique_ptr<GameWorld> level)
{
    GameWorld& member = *level;
    bind_member(member);
    // A level of this mission now: its entities draw their new ids from the root's counter.
    member.renumber_entities();
    members_.push_back(std::move(level));
}

void Mission::rehome(GameWorld& from, GameWorld& to)
{
    // plumbing: a world carried into itself keeps its mission
    if (&from == &to)
        return;
    assert(from.mission_root_ == nullptr && to.mission_root_ == nullptr &&
           "a mission is carried between two worlds that are no level of another's");
    // rule: Carrying a loaded world's content into another world carries its mission too: the
    //   destination's old mission is dropped, and a source with no mission leaves the destination
    //   a lone world.
    // tests: MissionFiles.loading_a_mission_through_the_level_runtime_carries_it_into_its_world
    // tests: MissionFiles.attaching_another_world_carries_the_mission_and_leaves_the_old_world_lone
    if (from.mission_ == nullptr)
    {
        to.mission_.reset();
        return;
    }
    assert(from.mission_->holder_ == &from && "a mission is carried outside every level's scope");
    // The mission object itself changes hands, so every field it holds (its levels, which of them
    // are awake, the wakes a script asked for, the queued moves and their last outcomes, the arrival
    // spots) goes with it and none can be left behind. Only what names the root is set again, below.
    to.mission_ = std::move(from.mission_);
    Mission& carried = *to.mission_;
    carried.root_ = &to;
    carried.holder_ = &to;
    // rule: A carried mission's census and exits were made for the world it left: they are made
    //   afresh, for the new root, on the next question.
    // tests: Mission.a_carried_mission_is_the_same_object_with_every_field_it_held
    carried.routes_ = Routes{};
    // The levels drew their entity ids from the old root's counter.
    to.next_entity_id_ = std::max(to.next_entity_id_, from.next_entity_id_);
    // rule: Every level a carried mission holds is told its new root and given the new root's
    //   entity services, context bindings and settings (bind_member, the one list add_level and
    //   rebind_levels give too); the source is left a lone world.
    // tests: MissionFiles.loading_a_mission_through_the_level_runtime_carries_it_into_its_world
    // tests: MissionFiles.attaching_another_world_carries_the_mission_and_leaves_the_old_world_lone
    // tests: MissionFiles.adopting_a_staged_mission_carries_it_with_the_staged_settings
    for (auto& member : carried.members_)
        carried.bind_member(*member);
}

int Mission::level_count() const noexcept
{
    return 1 + static_cast<int>(members_.size());
}

GameWorld* Mission::level_at(int index) const noexcept
{
    // plumbing: index 0 is the root, 1.. the members in the order they were added; any other
    //   index names no level
    if (index == 0)
        return root_;
    if (index < 0 || index >= level_count())
        return nullptr;
    return members_[static_cast<std::size_t>(index - 1)].get();
}

int Mission::index_of(const GameWorld& level) const noexcept
{
    // plumbing: the root is index 0, a member its place in the list plus one, any other world -1
    if (&level == root_)
        return 0;
    const auto found = std::find_if(members_.begin(), members_.end(),
                                    [&level](const auto& m) { return m.get() == &level; });
    // plumbing: (the same as above)
    if (found == members_.end())
        return -1;
    return 1 + static_cast<int>(found - members_.begin());
}

bool Mission::live_exit_pad(const walker& ob)
{
    return GameWorld::live_exit_pad(ob);
}

const ArrivalSpot* Mission::arrival_spot(int index) const noexcept
{
    const auto at = static_cast<std::size_t>(index);
    // plumbing: a level whose spot was never noted (or noted as none) has none
    if (at >= arrival_spots_.size() || !arrival_spots_[at].has_value())
        return nullptr;
    return &*arrival_spots_[at];
}

void Mission::set_arrival_spots(std::vector<std::optional<ArrivalSpot>> spots)
{
    arrival_spots_ = std::move(spots);
}

bool Mission::awake(int index) const noexcept
{
    return index >= 0 && index < level_count() && ((awake_ >> index) & 1u) != 0;
}

void Mission::set_awake(int index, bool awake) noexcept
{
    assert(index > 0 && index < level_count() && "only a level other than the root sleeps");
    const std::uint32_t bit = 1u << static_cast<unsigned>(index);
    // rule: A mirror's level is awake exactly when the server's snapshot says it is, asleep
    //   included.
    // tests: MissionNet.a_level_waking_on_the_server_wakes_in_the_mirror_by_delta
    awake_ = awake ? (awake_ | bit) : (awake_ & ~bit);
}

const std::vector<TransferRequest>& Mission::transfers() const noexcept
{
    return transfers_;
}

TransferOutcome Mission::last_outcome(std::uint32_t entity_id) const noexcept
{
    const auto found = std::find_if(outcomes_.begin(), outcomes_.end(),
                                    [entity_id](const auto& o) { return o.first == entity_id; });
    // plumbing: a walker with no request applied on the last tick has no outcome
    if (found == outcomes_.end())
        return TransferOutcome::None;
    return found->second;
}

bool Mission::queue(const TransferRequest& request)
{
    // rule: A walker has at most one move to another level queued per tick: the first request wins
    //   and a later one is refused.
    // tests: Mission.a_walkers_first_request_of_a_tick_wins
    if (std::any_of(transfers_.begin(), transfers_.end(),
                    [&request](const auto& r) { return r.entity_id == request.entity_id; }))
        return false;
    transfers_.push_back(request);
    return true;
}

TransferOutcome Mission::apply(const TransferRequest& request, og::sim::SimEventLog& events)
{
    GameWorld& source = *level_at(request.source_level);
    GameWorld& target = *level_at(request.target_level);
    walker* mover = source.find_by_id(request.entity_id);
    // rule: A queued move is dropped, with no retry, when its walker is dead, ignored, hidden (a
    //   possession rider goes only with its host, a buried walker stays in the ground), or no
    //   longer in the object list of the level it was queued in.
    // tests: Mission.a_request_of_a_walker_that_dies_before_the_moves_are_applied_is_dropped
    // tests: Mission.a_request_of_a_walker_that_left_its_level_is_dropped
    // tests: MissionBelongingsGhost.a_ghost_that_queues_a_stair_move_and_possesses_in_the_same_tick_stays_with_its_host
    // tests: MissionBelongings.a_skeleton_digging_in_on_a_stair_is_never_left_buried_without_its_burrow
    if (mover == nullptr || mover->dead() || mover->ignore() || mover->hidden() ||
        !in_object_list(source, *mover))
        return TransferOutcome::Dropped;
    const auto spot = landing_spot(target, *mover, request.x, request.y, request.kind);
    // rule: A move with nothing clear within reach of its arrival spot is refused: the walker
    //   stays where it is.
    // tests: Mission.an_arrival_with_nothing_clear_in_reach_is_refused
    if (!spot)
        return TransferOutcome::Refused;
    move(source, target, *mover, static_cast<std::int16_t>(spot->first),
         static_cast<std::int16_t>(spot->second));
    // rule: A walker that came through an exit pad is latched to the pad it lands on
    //   (latch_arrival), so it does not go straight back.
    // tests: MissionRoutes.a_hero_on_a_pad_into_the_mission_moves_with_no_prompt_and_lands_latched_on_the_return_pad
    if (request.kind == TransferKind::Pad)
        latch_arrival(target, *mover);
    // rule: A queued move that landed is told to the display: one LevelMove event for the mover
    //   (its kind, the level it left, the level it came to), stamped with the level it came to.
    //   The rider and the things that went with it, a refused move, a dropped one and a move made
    //   at once (move_now, move_exactly: a respawn's move home, the mirror's) tell nothing.
    // tests: MissionExits.a_stair_up_tells_the_display_one_stair_move
    // tests: MissionExits.a_stair_down_tells_the_display_one_stair_move
    // tests: MissionExits.a_fall_tells_the_display_one_fall_move
    // tests: MissionRoutes.a_pad_into_the_mission_tells_the_display_one_pad_move
    // tests: MissionScripts.send_to_level_tells_the_display_one_script_move
    // tests: Mission.a_refused_or_dropped_move_tells_the_display_nothing
    // tests: MissionBelongings.a_hosts_rider_and_the_things_he_takes_along_tell_the_display_nothing
    // tests: MissionTeam.a_heros_respawn_at_home_tells_the_display_no_move
    announce_move(events, request);
    return TransferOutcome::Moved;
}

void Mission::apply_transfers(og::sim::SimEventLog& events)
{
    std::vector<TransferRequest> queued;
    queued.swap(transfers_);
    outcomes_.clear();
    // plumbing: the queue is applied in the order it was filled; an exit tile's move is finished
    //   at once (mission_exits.cpp)
    for (const TransferRequest& request : queued)
    {
        outcomes_.emplace_back(request.entity_id, apply(request, events));
        finish_exit(*root_, request, outcomes_.back().second);
    }
}

void Mission::carry(GameWorld& source, GameWorld& target, walker& w)
{
    drop_links_to(source, w);
    drop_own_links(w);
    // plumbing: a level with no collision map has nothing to forget
    if (source.myobmap != nullptr)
        source.myobmap->remove(&w);
    target.adopt(source.release(w));
}

void Mission::take_along(GameWorld& source, GameWorld& target, walker& thing, walker& owner)
{
    carry(source, target, thing);
    {
        MissionLevelScope in_target(target);
        thing.set_owner(&owner);
    }
    place(target, thing,
          static_cast<std::int16_t>(owner.xpos() + owner.sizex() / 2 - thing.sizex() / 2),
          static_cast<std::int16_t>(owner.ypos() + owner.sizey() / 2 - thing.sizey() / 2));
}

void Mission::move_alone(GameWorld& source, GameWorld& target, walker& w, std::int16_t x,
                         std::int16_t y)
{
    carry(source, target, w);
    place(target, w, x, y);
}

void Mission::move(GameWorld& source, GameWorld& target, walker& mover, std::int16_t x,
                   std::int16_t y)
{
    walker* const rider = hidden_rider(source, mover);
    std::vector<std::pair<walker*, walker*>> along;
    ask_belongings(source, mover, along);
    // rule: A possessed host that changes level carries its hidden rider with it, and the two keep
    //   their link; the rider's things are asked too, after the host's (its ring goes along, its
    //   scare ends).
    // tests: Mission.a_possessed_host_carries_its_hidden_rider
    // tests: MissionBelongings.a_ghost_riding_its_host_up_a_stair_takes_its_ring_and_ends_its_scare
    if (rider != nullptr)
        ask_belongings(source, *rider, along);
    move_alone(source, target, mover, x, y);
    // rule: A possessed host that changes level carries its hidden rider with it, and the two keep
    //   their link. The move takes up for the rider what it takes up for the host: the leader or
    //   owner it remembers there, and everything there that remembers it. A hidden rider takes no
    //   turn, so a leader it remembers would otherwise stay unlinked while it rides.
    // tests: Mission.a_possessed_host_carries_its_hidden_rider
    // tests: MissionBelongings.a_ghost_riding_a_host_into_its_leaders_level_follows_him_from_the_tick_it_lands
    // tests: MissionBelongings.a_ghost_riding_a_host_into_its_followers_level_leads_it_from_the_tick_it_lands
    if (rider != nullptr)
    {
        carry(source, target, *rider);
        MissionLevelScope in_target(target);
        rider->center_on(&mover);
        take_up_on_arrival(target, *rider);
    }
    // plumbing: the things that answered "take me" go along, in the order they were asked
    for (const auto& [thing, owner] : along)
        take_along(source, target, *thing, *owner);
    take_up_on_arrival(target, mover);
}

void Mission::seed_streams()
{
    // rule: Each level has its own random stream: on the mission's first tick each other level's
    //   stream is seeded with one draw from the entry level's, in index order.
    // tests: Mission.each_level_is_seeded_from_the_entry_levels_stream_on_the_first_tick
    for (auto& member : members_)
        member->rng_.state_ = root_->rng_.next(0xFFFFFFFFu);
}

void Mission::wake_levels()
{
    const std::bitset<256> players = players_colours(*root_);
    // plumbing: the root is awake from the start; every other level is asked in index order
    for (int index = 1; index < level_count(); ++index)
    {
        const GameWorld& level = *level_at(index);
        const std::uint32_t bit = 1u << static_cast<unsigned>(index);
        const bool wakes =
            (wake_requests_ & bit) != 0 ||
            std::any_of(level.oblist.begin(), level.oblist.end(), [&players](const auto& uptr) {
                const walker* ob = uptr.get();
                return ob != nullptr && !ob->dead() && !ob->dormant() && !ob->hidden() &&
                       ob->query_order() == Order::Living && on_players_side(*ob, players);
            });
        // rule: A sleeping level wakes at the end of the tick in which a live Living of the
        //   players' side stands in it, neither dormant nor hidden (on_players_side: friendly to
        //   the player's team or to the colour of a live walker a seat drives in any level, bots
        //   of that colour included), or a script asked it to wake (og.wake_level); it takes its
        //   first turn on the next tick. A foe never wakes a level, and a woken level stays awake
        //   until the mission ends.
        // tests: Mission.a_sleeping_level_takes_no_turn_until_a_hero_arrives
        // tests: Mission.a_dormant_or_hidden_friend_or_a_friendly_tent_does_not_wake_a_level
        // tests: Mission.a_foe_moved_into_a_sleeping_level_sleeps_with_it
        // tests: Mission.a_seat_of_another_colour_wakes_the_level_its_hero_takes_a_stair_into
        // tests: MissionRoutes.a_bot_of_a_seats_colour_heads_for_a_sleeping_level_and_wakes_it
        // tests: MissionScripts.wake_level_wakes_a_sleeping_level_at_the_end_of_the_tick
        // tests: MissionScripts.a_level_woken_by_the_entry_levels_on_load_sends_its_foes_up_the_stair
        if (wakes)
            awake_ |= bit;
    }
    wake_requests_ = 0;
}

short Mission::census() const
{
    bool exit_out = false;
    // plumbing: every level, asleep or awake, in index order
    for (int index = 0; index < level_count(); ++index)
    {
        const GameWorld& level = *level_at(index);
        const auto foe = [this](const auto& uptr) {
            const walker* ob = uptr.get();
            return ob != nullptr && !ob->dead() && root_->census_foe(*ob);
        };
        // rule: The mission's census, after every level's turn: level_done is 0 while any level,
        //   asleep or awake, holds a live foe (a hostile Living in its object or weapon list,
        //   dormant and hidden ones counted); 1 when none does and some level holds a live exit pad
        //   that leads out of the mission (its level is no level of the mission); else 2.
        // tests: Mission.a_foe_in_a_sleeping_level_holds_the_mission_open
        // tests: Mission.only_an_exit_pad_that_leads_out_of_the_mission_lets_it_wait_for_the_exit
        if (std::any_of(level.oblist.begin(), level.oblist.end(), foe) ||
            std::any_of(level.weaplist.begin(), level.weaplist.end(), foe))
            return 0;
        exit_out = exit_out ||
                   std::any_of(level.fxlist.begin(), level.fxlist.end(), [this](const auto& uptr) {
                       const walker* ob = uptr.get();
                       return ob != nullptr && GameWorld::live_exit_pad(*ob) &&
                              level_by_id(*root_, ob->stats()->level()) == nullptr;
                   });
    }
    // rule: (the census above: 1 with an exit pad out of the mission, else 2)
    // tests: Mission.only_an_exit_pad_that_leads_out_of_the_mission_lets_it_wait_for_the_exit
    return exit_out ? 1 : 2;
}

void Mission::tick(og::sim::SimEventLog& events)
{
    // rule: The mission ticks only while its root holds the mission's state, outside every level's
    //   scope: a tick from inside one is a programming error (asserted in a debug build) and does
    //   nothing.
    // tests: Mission.only_the_level_that_holds_the_missions_state_may_be_current
    if (holder_ != root_)
    {
        assert(holder_ == root_ && "the mission ticks while its root holds the mission's state");
        return;
    }

    // Step 1, the mission's head, on the root.
    root_->clear_end_flags();
    // rule: A mission nobody plays is lost past 36000 ticks of its entry level (tick_head): nothing
    //   acts that tick in any level.
    // tests: Mission.an_unattended_mission_times_out_on_its_entry_levels_clock
    if (!root_->tick_head(events))
        return;
    // rule: Each level has its own random stream, seeded on the mission's first tick (above).
    // tests: Mission.each_level_is_seeded_from_the_entry_levels_stream_on_the_first_tick
    if (root_->level_tick_count() == 1)
        seed_streams();
    // rule: FREEZE TIME counts down once per mission tick, on the entry level, before any level's
    //   turn; every level's turn reads the one count (hand_over).
    // tests: Mission.a_freeze_counts_down_once_a_tick_and_stops_foes_in_every_level
    root_->run_freeze_countdown(events);

    // Step 2: every awake level's turn, in index order, under its scope.
    // plumbing: every level in index order; the asleep are skipped below
    for (int index = 0; index < level_count(); ++index)
    {
        // rule: A sleeping level takes no turn: nothing in it acts, its tick count stays, its
        //   on-load does not run.
        // tests: Mission.a_sleeping_level_takes_no_turn_until_a_hero_arrives
        // tests: RenderEffects.a_sleeping_level_seen_from_a_level_that_runs_stays_as_it_stands
        if (!awake(index))
            continue;
        GameWorld& level = *level_at(index);
        bool finished = false;
        {
            MissionLevelScope in_level(level);
            // rule: The entry level counts its tick in the mission's head; every other level runs
            //   its on-load latch and counts its tick at the start of its own turn. Then the level
            //   tick hook and the turns; a level's turn never decides the mission's level_done.
            // tests: Mission.a_sleeping_level_takes_no_turn_until_a_hero_arrives
            // tests: Mission.scripts_read_the_census_of_the_last_tick_until_this_ticks
            if (index != 0)
                level.start_level_turn();
            og::script::hooks::level_tick(&level);
            finished = level.run_level_turn(false);
        }
        // rule: A withdraw raised in a level's turn stops that turn and the tick: the remaining
        //   levels take no turn, the queued moves are dropped and the census, the completion
        //   decision and the sweeps do not run.
        // tests: Mission.a_withdraw_in_one_level_stops_the_whole_tick
        if (!finished)
        {
            transfers_.clear();
            return;
        }
    }

    // Steps 3 to 5: the moves, the waking, the census and the completion decision.
    apply_transfers(events);
    wake_levels();
    root_->level_done = census();
    // rule: A tick that ended the mission skips the sweeps of every level.
    // tests: Mission.a_won_mission_names_the_level_after_its_entry_level
    if (root_->run_tick_tail())
        return;

    // Step 6: the stale-link sweep and the dead sweep of every awake level.
    // rule: At the end of a tick that did not end the mission every awake level, in index order and
    //   under its scope, drops its links to dead walkers and sweeps its dead (sweep_level).
    // tests: Mission.every_awake_level_is_swept_at_the_end_of_the_tick_and_a_sleeping_one_is_not
    for (int index = 0; index < level_count(); ++index)
    {
        // rule: Only an awake level is swept (a sleeping one has had no turn to leave anything).
        // tests: Mission.every_awake_level_is_swept_at_the_end_of_the_tick_and_a_sleeping_one_is_not
        if (!awake(index))
            continue;
        GameWorld& level = *level_at(index);
        MissionLevelScope in_level(level);
        level.sweep_level();
    }
}

// --- Free functions ---------------------------------------------------------

Mission& make_root(GameWorld& world)
{
    assert(world.mission_root_ == nullptr && "a level of a mission cannot own one");
    // plumbing: the first call gives the world its (empty) mission; later calls return it
    if (world.mission_ == nullptr)
        world.mission_ = std::make_unique<Mission>(world);
    return *world.mission_;
}

GameWorld& root_of(GameWorld& world) noexcept
{
    GameWorld* root = world.mission_root();
    // plumbing: a level of a mission answers its root; a root and a lone world answer themselves
    return (root != nullptr) ? *root : world;
}

int level_count(const GameWorld& world) noexcept
{
    const Mission* mission = mission_of(world);
    // plumbing: a lone world is a mission of one level
    return (mission != nullptr) ? mission->level_count() : 1;
}

GameWorld* level_at(GameWorld& world, int index) noexcept
{
    const Mission* mission = mission_of(world);
    // plumbing: a lone world is its own level 0 and has no other
    if (mission != nullptr)
        return mission->level_at(index);
    // plumbing: (the same as above)
    return (index == 0) ? &world : nullptr;
}

int index_of(const GameWorld& world) noexcept
{
    const Mission* mission = mission_of(world);
    // plumbing: a lone world is level 0
    return (mission != nullptr) ? mission->index_of(world) : 0;
}

GameWorld* level_by_id(GameWorld& world, int level_id) noexcept
{
    // plumbing: every level in index order
    for (int index = 0; index < level_count(world); ++index)
    {
        GameWorld* level = level_at(world, index);
        // plumbing: the first level with that number
        if (level->id == level_id)
            return level;
    }
    return nullptr;
}

bool is_awake(const GameWorld& world) noexcept
{
    const Mission* mission = mission_of(world);
    return (mission == nullptr) || mission->awake(mission->index_of(world));
}

int living_total(const GameWorld& world) noexcept
{
    const Mission* mission = mission_of(world);
    // rule: The head-count that throttles spawning is the mission's: the livings of every level,
    //   asleep or awake, so a generator or a slime in one level answers to the crowd of all of
    //   them, as when the levels were the floors of one map (until 2026-12-21). A lone world's is
    //   its own.
    // tests: MissionCrowd.a_generator_rolls_against_the_livings_of_every_level_of_its_mission
    // tests: MissionCrowd.a_sleeping_level_counts_in_the_crowd_a_generator_rolls_against
    // tests: MissionCrowd.a_lone_levels_generator_rolls_against_its_own_livings_as_before
    // tests: parity:generator_saturation_scen99
    if (mission == nullptr)
        return world.living_count;
    int total = 0;
    // plumbing: every level in index order, the sleeping ones too
    for (int index = 0; index < mission->level_count(); ++index)
        total += mission->level_at(index)->living_count;
    return total;
}

void request_wake(GameWorld& level) noexcept
{
    Mission* mission = root_of(level).mission();
    // rule: A script's wake asks nothing of a lone world (it is awake) and is kept for its level
    //   until the waking step of the mission's tick (Mission::wake_levels), the step a hero's
    //   arrival wakes a level in.
    // tests: MissionScripts.a_lone_world_is_a_mission_of_one_level
    // tests: MissionScripts.wake_level_wakes_a_sleeping_level_at_the_end_of_the_tick
    // tests: Mission.a_carried_mission_is_the_same_object_with_every_field_it_held
    if (mission == nullptr)
        return;
    mission->wake_requests_ |= 1u << static_cast<unsigned>(mission->index_of(level));
}

walker* find_by_id(GameWorld& world, std::uint32_t entity_id)
{
    const int count = level_count(world);
    // plumbing: a lone world keeps the path it had before missions, its own find_by_id (the probe
    //   below would answer the same, with the same rebuilds)
    if (count == 1)
        return world.find_by_id(entity_id);
    // rule: In a mission of several levels every level's index is asked first, in index order, and
    //   a level that does not hold the id costs one probe and no rebuild; the first level that
    //   holds it answers.
    // tests: Mission.a_lookup_across_a_mission_rebuilds_no_index_for_an_id_its_last_level_holds
    // tests: Mission.a_lookup_across_a_mission_takes_no_stale_entry_and_heals_it_as_before
    for (int index = 0; index < count; ++index)
    {
        walker* found = level_at(world, index)->find_in_index(entity_id);
        // rule: (the same rule: the first level that holds the id answers)
        // tests: Mission.a_lookup_across_a_mission_rebuilds_no_index_for_an_id_its_last_level_holds
        if (found != nullptr)
            return found;
    }
    // rule: Only when no level's index holds the id is every level asked through its self-healing
    //   find_by_id, in index order, as a lookup always was: an index that lost an entity it holds
    //   is rebuilt and finds it.
    // tests: Mission.a_lookup_across_a_mission_takes_no_stale_entry_and_heals_it_as_before
    for (int index = 0; index < count; ++index)
    {
        walker* found = level_at(world, index)->find_by_id(entity_id);
        // rule: (the same rule: the first level whose healed index holds the id answers)
        // tests: Mission.a_lookup_across_a_mission_takes_no_stale_entry_and_heals_it_as_before
        if (found != nullptr)
            return found;
    }
    return nullptr;
}

bool tracks(GameWorld& world, const walker* candidate) noexcept
{
    // plumbing: every level in index order
    for (int index = 0; index < level_count(world); ++index)
    {
        // plumbing: (the same as above)
        if (level_at(world, index)->tracks(candidate))
            return true;
    }
    return false;
}

GameWorld* level_of(const walker& w) noexcept
{
    GameWorld* owner = w.owning_world();
    // plumbing: the world that last held the walker, while its lists still do
    return (owner != nullptr && owner->tracks(&w)) ? owner : nullptr;
}

GameWorld& level_holding(GameWorld& world, const walker* w) noexcept
{
    // rule: In a mission of several levels, the work of a body runs in the level whose lists hold
    //   it: a seat's input, a spectator's Switch Character, a respawn. A lone world, a seat with no
    //   body and a walker in no level run in the world itself.
    // tests: MissionTeam.a_seat_whose_hero_stands_in_an_interior_level_moves_it
    // tests: MissionTeam.a_seat_with_no_body_reclaims_its_walker_in_another_level
    // tests: MissionTeam.a_spectator_follows_heroes_in_every_level
    // tests: MissionTeam.a_hero_who_dies_in_an_interior_level_respawns_at_home_when_the_spot_is_clear
    // tests: MissionTeam.a_bot_respawns_in_its_own_level
    // tests: SemControlPolicy.switch_character_with_nobody_else_keeps_the_visible_target_or_drops_it
    GameWorld* const level = (w != nullptr) ? level_of(*w) : nullptr;
    return (level != nullptr && level_count(world) > 1) ? *level : world;
}

GameWorld* level_below(GameWorld& world) noexcept
{
    // plumbing: no link, or a link to no other level of the mission, is no level
    if (!world.below_link.present())
        return nullptr;
    GameWorld* below = level_by_id(world, world.below_link.level_id);
    // plumbing: (the same as above)
    return (below == &world) ? nullptr : below;
}

GameWorld* level_above(GameWorld& world) noexcept
{
    // plumbing: no link, or a link to no other level of the mission, is no level
    if (!world.above_link.present())
        return nullptr;
    GameWorld* above = level_by_id(world, world.above_link.level_id);
    // plumbing: (the same as above)
    return (above == &world) ? nullptr : above;
}

bool has_stack_link(const GameWorld& world) noexcept
{
    return world.below_link.present() || world.above_link.present();
}

std::vector<StackPlane> stack_of(GameWorld& world)
{
    std::vector<StackPlane> planes{StackPlane{&world, 0, 0}};
    const auto seen = [&planes](const GameWorld* level) {
        return std::any_of(planes.begin(), planes.end(),
                           [level](const StackPlane& p) { return p.level == level; });
    };
    // rule: A stack is the chain of levels joined by below and above links, bottom to top, each
    //   with its tile offset from the asked level (the sum of the links' offsets on the way); a
    //   chain that comes back to a level it holds stops there.
    // tests: Mission.a_stack_lists_its_levels_bottom_to_top_with_their_offsets
    for (GameWorld* level = &world; GameWorld* below = level_below(*level);)
    {
        // plumbing: (the loop guard of the rule above)
        if (seen(below))
            break;
        planes.insert(planes.begin(),
                      StackPlane{below, planes.front().dx + level->below_link.dx,
                                 planes.front().dy + level->below_link.dy});
        level = below;
    }
    // rule: (the same rule, upwards)
    // tests: Mission.a_stack_lists_its_levels_bottom_to_top_with_their_offsets
    for (GameWorld* level = &world; GameWorld* above = level_above(*level);)
    {
        // plumbing: (the loop guard of the rule above)
        if (seen(above))
            break;
        planes.push_back(StackPlane{above, planes.back().dx + level->above_link.dx,
                                    planes.back().dy + level->above_link.dy});
        level = above;
    }
    return planes;
}

namespace {

// The settings the sim only reads (design 4.2), each passed to `pass` as
// (to's field, from's field). One list for both hand-overs below.
template <typename From, typename Pass>
void each_setting(From& from, GameWorld& to, Pass&& pass)
{
    pass(to.difficulty, from.difficulty);
    pass(to.timer_wait, from.timer_wait);
    pass(to.my_team, from.my_team);
    pass(to.allied_mode, from.allied_mode);
    pass(to.ctf_requested_team_count, from.ctf_requested_team_count);
    pass(to.ctf_requested_capture_limit, from.ctf_requested_capture_limit);
    pass(to.ctf_requested_respawn_ticks, from.ctf_requested_respawn_ticks);
    pass(to.ctf_requested_strip_scenario_troops, from.ctf_requested_strip_scenario_troops);
    pass(to.ctf_requested_time_limit, from.ctf_requested_time_limit);
    pass(to.ctf_requested_fill, from.ctf_requested_fill);
    pass(to.ctf_requested_map_units, from.ctf_requested_map_units);
    pass(to.respawn_mode, from.respawn_mode);
    pass(to.generator_rate, from.generator_rate);
    pass(to.keep_fallen_heroes, from.keep_fallen_heroes);
    pass(to.new_specials, from.new_specials);
    pass(to.gameplay_fixes, from.gameplay_fixes);
    pass(to.control_policy, from.control_policy);
    pass(to.player_machine, from.player_machine);
    pass(to.current_scenario, from.current_scenario);
    pass(to.completed_levels, from.completed_levels);
}

// Copies one setting (each_setting's pass for both hand-overs).
constexpr auto copy_setting = [](auto& into, const auto& out) { into = out; };

}  // namespace

void hand_over(GameWorld& from, GameWorld& to)
{
    // The settings are copied, not moved, so the level that hands them keeps
    // them too: the root while a level runs, and a level after its turn (a
    // member keeps the last settings it was handed, design 4.2).
    each_setting(from, to, copy_setting);
    // The state the sim writes.
    to.tick_count_ = from.tick_count_;
    to.level_done = from.level_done;
    to.game_ended = from.game_ended;
    to.completion_events_emitted = from.completion_events_emitted;
    to.next_level = from.next_level;
    to.ending = from.ending;
    to.enemy_freeze = from.enemy_freeze;
    to.end = from.end;
    to.retry = from.retry;
    to.control_hp = from.control_hp;
    to.withdraw_requested = from.withdraw_requested;
    to.withdraw_level = from.withdraw_level;
    to.level_unattended = from.level_unattended;
    std::copy(std::begin(from.m_score), std::end(from.m_score), std::begin(to.m_score));
    to.respawn = std::move(from.respawn);
    to.mode = std::move(from.mode);
    to.guy_id_counter = from.guy_id_counter;
    to.current_palette_id = from.current_palette_id;
    to.pending_exit_prompt = from.pending_exit_prompt;
    to.paused = from.paused;
    to.pause_player_index = from.pause_player_index;
    to.campaign_vars = std::move(from.campaign_vars);
    to.set_weather(from.weather());
}

void hand_settings(const GameWorld& root, GameWorld& member)
{
    each_setting(root, member, copy_setting);
    // rule: The mission's rule bits of type (free exit, generators, protected characters, tower,
    //   scripted) are the entry level's, stamped on every other level with the settings; INTERIOR
    //   is the level's own and is kept. The stamp is made again after a load clears the level.
    // tests: Mission.a_level_added_to_a_mission_takes_the_roots_services_bindings_and_settings
    // tests: Mission.handing_the_settings_again_after_a_load_restores_the_missions_rules
    member.type = static_cast<char>((member.type & GameWorld::TYPE_INTERIOR) |
                                    (root.type & GameWorld::TYPE_MISSION_RULES));
}

void carry_mission(GameWorld& from, GameWorld& to)
{
    Mission::rehome(from, to);
}

void share_settings(GameWorld& world)
{
    GameWorld& root = root_of(world);
    Mission* mission = root.mission();
    // rule: A step that writes the session's settings into the entry level once its mission is
    //   loaded (the SDL sync from the save, the load's difficulty pass, the control policy, the
    //   host's settings on an adopted staged world) hands them to every other level of the
    //   mission; a lone world has no other level.
    // tests: MissionPlay.after_the_server_load_every_level_holds_the_settings_and_every_foe_is_scaled_once
    // tests: MissionPlay.the_control_policy_reaches_every_level
    // tests: SdlMission.the_sync_from_the_save_hands_the_settings_to_every_level
    // tests: SdlMission.a_hosted_game_that_adopts_a_staged_mission_hands_the_hosts_settings_to_every_level
    if (mission == nullptr)
        return;
    assert(mission->holder_ == &root && "the settings are shared while the root holds them");
    for (auto& member : mission->members_)
        hand_settings(root, *member);
}

namespace {

// Scales every walker `level` placed to its own level and the difficulty the
// level holds (scale_placed_walkers runs it under the level's scope).
void scale_level_walkers(GameWorld& level)
{
    // plumbing: every placed walker of the level, in list order
    for (const auto& uptr : level.oblist)
    {
        // plumbing: an empty slot holds no walker
        if (uptr != nullptr)
            uptr->set_difficulty(static_cast<std::uint32_t>(uptr->stats()->level()));
    }
}

}  // namespace

void scale_placed_walkers(GameWorld& world)
{
    share_settings(world);
    // rule: A load scales the walkers its levels placed to their own levels and the difficulty
    //   once, every level of the mission under its scope (so each reads the mission's difficulty),
    //   before the team is placed.
    // tests: MissionPlay.after_the_server_load_every_level_holds_the_settings_and_every_foe_is_scaled_once
    // tests: SdlMission.the_saved_games_load_scales_the_foes_of_every_level_once
    for_each_level(world, scale_level_walkers);
}

void note_spawn_levels(GameWorld& world)
{
    // rule: Once a mission is loaded the spawn point of every walker its levels' files placed names
    //   the level it was placed in, by its index; the entry level's walkers keep the 0 their file
    //   gave them, and a lone level's every walker keeps it.
    // tests: MissionFiles.a_foe_placed_in_an_interior_level_respawns_in_that_level
    // tests: MissionTeam.a_foe_authored_below_that_dies_above_respawns_below
    for (int index = 1; index < level_count(world); ++index)
    {
        // plumbing: the level's object list, in order
        for (const auto& uptr : level_at(world, index)->oblist)
            uptr->set_spawn_point(uptr->spawn_x(), uptr->spawn_y(), static_cast<std::uint8_t>(index));
    }
}

void rebind_levels(GameWorld& root)
{
    Mission* mission = root.mission();
    // rule: A root given new context bindings once its mission is built (a launch that rewires the
    //   staged level it took to the session's save and event log) gives them to every other level
    //   of its mission too, with its entity services and settings; a lone world has no other level.
    // tests: MissionFiles.a_new_sim_context_reaches_every_level_of_the_mission
    if (mission == nullptr)
        return;
    assert(mission->holder_ == &root && "a mission's levels are rebound outside every level's scope");
    for (auto& member : mission->members_)
        mission->bind_member(*member);
}

int entry_storey(const std::vector<std::unique_ptr<GameWorld>>& storeys)
{
    int entry = 0;
    std::ptrdiff_t most = 0;
    // plumbing: every storey, bottom to top
    for (std::size_t k = 0; k < storeys.size(); ++k)
    {
        const GameWorld& storey = *storeys[k];
        const std::ptrdiff_t markers =
            std::count_if(storey.oblist.begin(), storey.oblist.end(), [](const auto& uptr) {
                return uptr->query_order() == Order::Special &&
                       uptr->family() == FAMILY_RESERVED_TEAM && uptr->team_num() == 0;
            });
        // rule: The entry level of a stack is the storey that holds the most team-0 start markers;
        //   on a tie the lowest of them; with none in any storey, the bottom one.
        // tests: MissionStack.the_entry_is_the_storey_with_the_most_start_markers_the_lowest_on_a_tie
        if (markers > most)
        {
            most = markers;
            entry = static_cast<int>(k);
        }
    }
    return entry;
}

std::unique_ptr<GameWorld> assemble_stack(std::vector<std::unique_ptr<GameWorld>> storeys,
                                          int entry_number,
                                          const std::function<int(int)>& interior_number)
{
    assert(!storeys.empty() && "a stack has at least one storey");
    const std::size_t count = storeys.size();
    const std::size_t entry = static_cast<std::size_t>(entry_storey(storeys));
    std::vector<short> numbers(count);
    int interiors = 0;
    // plumbing: every storey, bottom to top
    for (std::size_t k = 0; k < count; ++k)
    {
        GameWorld& storey = *storeys[k];
        // rule: The entry storey takes the stack's number and loses any INTERIOR mark; every other
        //   storey, in storey order, takes the interior number of its place (1, 2, ...) and is
        //   marked INTERIOR.
        // tests: MissionStack.a_stack_becomes_a_mission_entered_at_its_entry_storey
        // tests: MissionStack.a_stack_of_one_storey_comes_back_a_lone_level
        if (k == entry)
        {
            numbers[k] = static_cast<short>(entry_number);
            storey.type = static_cast<char>(storey.type & ~GameWorld::TYPE_INTERIOR);
        }
        else
        {
            numbers[k] = static_cast<short>(interior_number(++interiors));
            storey.type = static_cast<char>(storey.type | GameWorld::TYPE_INTERIOR);
        }
        storey.id = numbers[k];
    }
    // plumbing: every storey, bottom to top
    for (std::size_t k = 0; k < count; ++k)
    {
        GameWorld& storey = *storeys[k];
        storey.below_link = GameWorld::StackLink{};
        storey.above_link = GameWorld::StackLink{};
        // rule: Each storey of a stack is linked to the storey under it and to the storey over it,
        //   with offset 0: the bottom storey has no level below, the top one none above.
        // tests: MissionStack.a_stack_becomes_a_mission_entered_at_its_entry_storey
        if (k > 0)
            storey.below_link.level_id = numbers[k - 1];
        // rule: (the same rule: the storey over it)
        // tests: MissionStack.a_stack_becomes_a_mission_entered_at_its_entry_storey
        if (k + 1 < count)
            storey.above_link.level_id = numbers[k + 1];
    }

    // The order the mission loader finds the levels in (og::data::load_mission): breadth first
    // from the entry, through each level's below link, its above link, then the exit pads of its
    // effects list that lead to another storey.
    std::vector<std::size_t> order{entry};
    // plumbing: the walk over the levels found so far is the queue
    for (std::size_t at = 0; at < order.size(); ++at)
    {
        const GameWorld& level = *storeys[order[at]];
        std::vector<short> named{level.below_link.level_id, level.above_link.level_id};
        // plumbing: the effects list, in order
        for (const auto& uptr : level.fxlist)
        {
            // rule: An exit pad of a storey that leads to another storey brings that storey into
            //   the mission at its place in the loader's order, after the level's links.
            // tests: MissionStack.the_levels_join_in_the_order_the_mission_loader_finds_them
            if (uptr->query_order() == Order::Treasure && uptr->family() == FAMILY_EXIT)
                named.push_back(static_cast<short>(uptr->stats()->level()));
        }
        // plumbing: every level it names, in that order
        for (const short number : named)
        {
            const auto found = static_cast<std::size_t>(
                std::find(numbers.begin(), numbers.end(), number) - numbers.begin());
            // rule: A storey joins the mission once, the first time a level names it; a link that
            //   is none and a pad that leads out of the stack bring in nothing.
            // tests: MissionStack.the_levels_join_in_the_order_the_mission_loader_finds_them
            if (found < count && std::find(order.begin(), order.end(), found) == order.end())
                order.push_back(found);
        }
    }

    std::unique_ptr<GameWorld> root = std::move(storeys[entry]);
    // rule: A stack of one storey is a lone level: no mission, no links.
    // tests: MissionStack.a_stack_of_one_storey_comes_back_a_lone_level
    if (count == 1)
        return root;
    Mission& mission = make_root(*root);
    // plumbing: the other levels, in the order found
    for (std::size_t at = 1; at < order.size(); ++at)
        mission.adopt_level(std::move(storeys[order[at]]));
    note_arrival_spots(*root);
    return root;
}

void for_each_level(GameWorld& world, const std::function<void(GameWorld&)>& fn)
{
    // plumbing: a world with no mission is run as it is, without a scope
    if (mission_of(world) == nullptr)
    {
        fn(world);
        return;
    }
    // plumbing: every level in index order, each under its scope
    for (int index = 0; index < level_count(world); ++index)
    {
        GameWorld& level = *level_at(world, index);
        MissionLevelScope in_level(level);
        fn(level);
    }
}

std::vector<const GameWorld*> levels(const GameWorld& world)
{
    const Mission* mission = mission_of(world);
    // plumbing: a lone world is its own only level
    if (mission == nullptr)
        return {&world};
    std::vector<const GameWorld*> list;
    // plumbing: every level in index order
    for (int index = 0; index < mission->level_count(); ++index)
        list.push_back(mission->level_at(index));
    return list;
}

void for_each_object(const GameWorld& world, const std::function<void(walker&)>& fn)
{
    // plumbing: every level in index order
    for (const GameWorld* level : levels(world))
    {
        // plumbing: each object list in its order; an empty slot is skipped
        for (const auto& uptr : level->oblist)
        {
            // plumbing: (the same as above)
            if (uptr != nullptr)
                fn(*uptr);
        }
    }
}

walker* find_object(const GameWorld& world, const std::function<bool(const walker&)>& pred)
{
    // plumbing: every level in index order
    for (const GameWorld* level : levels(world))
    {
        // plumbing: each object list in its order; the first walker pred accepts answers
        for (const auto& uptr : level->oblist)
        {
            // plumbing: (the same as above)
            if (uptr != nullptr && pred(*uptr))
                return uptr.get();
        }
    }
    return nullptr;
}

std::vector<walker*> heroes(const GameWorld& world)
{
    std::vector<walker*> team;
    // rule: The team a mission's end folds into the save is every walker that carries a character,
    //   dead or alive, of every level, in level index order and list order.
    // tests: MissionTeam.the_win_fold_keeps_a_hero_who_ends_the_mission_in_an_interior_level
    for_each_object(world, [&team](walker& w) {
        if (w.myguy != nullptr)
            team.push_back(&w);
    });
    return team;
}

walker* search_from(GameWorld& world, const std::function<walker*(GameWorld& level)>& find)
{
    // rule: A search that starts in a level asks that level first and then every other level of the
    //   mission in index order; the first answer wins.
    // tests: MissionTeam.a_dead_heros_seat_takes_a_teammate_in_another_level
    // tests: MissionTeam.an_owner_locked_seat_takes_a_teammate_in_another_level
    if (walker* found = find(world))
        return found;
    // plumbing: every other level in index order
    for (int index = 0; index < level_count(world); ++index)
    {
        GameWorld* level = level_at(world, index);
        // plumbing: (the same as above; the level asked first is skipped)
        if (level == &world)
            continue;
        // plumbing: (the same as above)
        if (walker* found = find(*level))
            return found;
    }
    return nullptr;
}

bool request_transfer(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y,
                      TransferKind kind)
{
    GameWorld* source = level_of(mover);
    Mission* mission = root_of(target).mission();
    // rule: A move to another level is queued only for a walker that stands in another level of
    //   the target's mission; anything else is refused at once.
    // tests: Mission.a_request_needs_a_walker_in_another_level_of_the_same_mission
    if (source == nullptr || source == &target || mission == nullptr ||
        &root_of(*source) != &root_of(target))
        return false;
    return mission->queue(TransferRequest{mover.entity_id(), mission->index_of(*source), kind,
                                          mission->index_of(target), x, y});
}

namespace {

// The level an immediate move takes `mover` from (move_now, move_exactly):
// the level of the target's mission whose object list holds it, when that is
// not the target; null when there is none.
GameWorld* immediate_move_source(walker& mover, GameWorld& target)
{
    GameWorld* source = level_of(mover);
    // rule: An immediate move (no landing search) takes only a walker in the object list of
    //   another level of the target's mission; anything else moves nothing.
    // tests: Mission.move_now_moves_at_once_and_refuses_a_walker_outside_the_mission
    // tests: Mission.move_exactly_moves_that_walker_alone_and_refuses_one_outside_the_mission
    if (source == nullptr || source == &target || root_of(target).mission() == nullptr ||
        &root_of(*source) != &root_of(target) || !in_object_list(*source, mover))
        return nullptr;
    return source;
}

}  // namespace

bool move_now(walker& mover, GameWorld& target, std::int16_t x, std::int16_t y)
{
    GameWorld* source = immediate_move_source(mover, target);
    // plumbing: the guard is immediate_move_source's
    if (source == nullptr)
        return false;
    root_of(target).mission()->move(*source, target, mover, x, y);
    return true;
}

bool move_exactly(walker& w, GameWorld& target, std::int16_t x, std::int16_t y)
{
    GameWorld* source = immediate_move_source(w, target);
    // plumbing: the guard is immediate_move_source's
    if (source == nullptr)
        return false;
    // rule: A mirror's move puts the one walker its record names exactly where the record says,
    //   and nothing with it: a possessed host's hidden rider stays where its own record puts it.
    // tests: Mission.move_exactly_moves_that_walker_alone_and_refuses_one_outside_the_mission
    // tests: MissionNet.a_ride_that_ended_as_its_host_moved_leaves_the_rider_where_its_record_says
    Mission::move_alone(*source, target, w, x, y);
    return true;
}

LevelScopeInMission::LevelScopeInMission(GameWorld& level)
{
    // rule: Code that runs alike in a lone world and in a mission enters the level's scope only in
    //   a mission of several levels; a lone world runs with no scope at all.
    // tests: MissionTeam.a_seat_whose_hero_stands_in_an_interior_level_moves_it
    // tests: MissionTeam.a_bot_respawns_in_its_own_level
    if (level_count(level) > 1)
        scope_.emplace(level);
}

// --- MissionLevelScope --------------------------------------------------------

MissionLevelScope::MissionLevelScope(GameWorld& level)
{
    assert(current_game != nullptr && "a level scope needs the installed gameplay context");
    GameWorld* current = current_game->world;
    GameWorld& root = root_of(level);
    Mission* mission = root.mission();
    // rule: The mission records which level holds its state: the root outside every scope, the
    //   level a scope entered inside one; a lone world holds its own.
    // tests: Mission.a_scope_hands_the_missions_state_to_the_level_and_back
    // tests: Mission.only_the_level_that_holds_the_missions_state_may_be_current
    GameWorld* const holder = (mission != nullptr) ? mission->holder_ : &level;
    assert((current == nullptr || &root_of(*current) != &root || current == holder) &&
           "a level of the mission is current only while it holds the mission's state");
    // rule: Entering the level that is already "the world" does nothing.
    // tests: Mission.a_scope_hands_the_missions_state_to_the_level_and_back
    if (current == &level)
        return;
    mission_ = mission;
    holder_ = holder;
    entered_ = &level;
    previous_ = current;
    // rule: (the same rule: the state goes from the level that holds it to the level entered; the
    //   root entered from outside its mission already holds it; the settings are copied, so both
    //   keep them)
    // tests: Mission.a_scope_hands_the_missions_state_to_the_level_and_back
    // tests: Mission.a_scope_copies_the_settings_so_both_levels_keep_them
    // tests: MissionNet.a_snapshot_hands_the_sessions_settings_to_every_level_of_the_mirror
    if (holder_ != entered_)
        hand_over(*holder_, level);
    // rule: (the same rule: the level entered holds the state until the scope ends)
    // tests: Mission.only_the_level_that_holds_the_missions_state_may_be_current
    if (mission_ != nullptr)
        mission_->holder_ = &level;
    current_game->world = &level;
    log_ = current_game->sim_events;
    // plumbing: a context with no event log has nothing to stamp
    if (log_ != nullptr)
    {
        previous_stamp_ = log_->current_level_;
        log_->current_level_ = static_cast<std::uint8_t>(index_of(level));
    }
}

MissionLevelScope::~MissionLevelScope()
{
    // plumbing: a scope that entered nothing restores nothing
    if (entered_ == nullptr)
        return;
    // rule: (the scope's rule above: on exit the state goes back to the level that held it)
    // tests: Mission.a_scope_hands_the_missions_state_to_the_level_and_back
    if (holder_ != entered_)
        hand_over(*entered_, *holder_);
    // rule: (the same rule: the level that held the state holds it again)
    // tests: Mission.only_the_level_that_holds_the_missions_state_may_be_current
    if (mission_ != nullptr)
        mission_->holder_ = holder_;
    current_game->world = previous_;
    // plumbing: a context with no event log has nothing to stamp
    if (log_ != nullptr)
        log_->current_level_ = previous_stamp_;
}

}  // namespace og::mission
