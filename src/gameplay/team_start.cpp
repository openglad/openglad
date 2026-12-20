// team_start.cpp — where a team enters a level or a mission (team_start.h).
#include <openglad/gameplay/team_start.h>

#include <openglad/core/constants.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/walker.h>

namespace og::team_start {

namespace {

[[nodiscard]] bool is_start_marker(const walker& w)
{
    return w.query_order() == Order::Special && w.family() == FAMILY_RESERVED_TEAM;
}

}  // namespace

TeamStart::TeamStart(GameWorld& world) : world_(world) {}

StartSpot TeamStart::claim(int team, MarkerChoice choice) const
{
    // The first live marker of `want` (any team for kAnyTeam) no member took.
    const auto first_free = [this](int want) {
        return og::mission::find_object(world_, [this, want](const walker& w) {
            return is_start_marker(w) && !w.dead() &&
                   (want == kAnyTeam || static_cast<int>(w.team_num()) == want) &&
                   !taken_.contains(&w);
        });
    };
    // rule: A member of a save's roster takes the first live start marker of its own team (its team
    //   number compared as a number: -1 takes any team's, a number no marker wears takes none); a
    //   test crew member takes a team-0 marker first, else one of any team. Every level of a
    //   mission is searched, in index order and list order, and a marker a member took is never
    //   handed out again.
    // tests: MissionTeam.start_markers_in_two_levels_place_the_team_in_both
    // tests: MissionTeam.a_crew_takes_team_zero_markers_of_every_level_before_any_other
    // tests: HeadlessServerRuntimeTest.exported_spawn_team_from_save_runs_standalone
    // tests: HeadlessServerRuntimeTest.a_roster_team_is_compared_with_the_markers_as_a_number
    // tests: HeadlessServerRuntimeTest.spawn_team_from_save_places_members_in_every_level_of_a_mission
    walker* marker = first_free((choice == MarkerChoice::OwnTeam) ? team : 0);
    // rule: (the rule above: a test crew falls back to a marker of any team)
    // tests: MissionTeam.a_crew_takes_team_zero_markers_of_every_level_before_any_other
    if (marker == nullptr && choice == MarkerChoice::TeamZeroFirst)
        marker = first_free(kAnyTeam);
    GameWorld* const level = (marker != nullptr) ? og::mission::level_of(*marker) : nullptr;
    // rule: A member is made and placed in the level of the marker it takes; with no marker left it
    //   is made in the entry level.
    // tests: MissionTeam.start_markers_in_two_levels_place_the_team_in_both
    // tests: MissionTeam.a_member_with_no_marker_left_is_scattered_in_the_entry_level
    return StartSpot{(level != nullptr) ? level : &world_, marker};
}

walker* TeamStart::make_in(const StartSpot& spot,
                           const std::function<walker*(GameWorld&)>& make)
{
    walker* made = nullptr;
    {
        og::mission::LevelScopeInMission in_level(*spot.level);
        made = make(*spot.level);
    }
    // rule: A member that is made takes its spot's marker; one that could not be made leaves the
    //   marker to the next member.
    // tests: MissionTeam.a_member_that_cannot_be_made_leaves_its_marker_to_the_next
    // tests: MissionTeam.start_markers_in_two_levels_place_the_team_in_both
    if (made != nullptr && spot.marker != nullptr)
        taken_.insert(spot.marker);
    return made;
}

void TeamStart::place(walker& member, const StartSpot& spot)
{
    og::mission::LevelScopeInMission in_level(*spot.level);
    // rule: A member stands on its marker's floor and corner and the marker dies; a member with no
    //   marker is scattered at random over the entry level (teleport).
    // tests: MissionTeam.start_markers_in_two_levels_place_the_team_in_both
    // tests: MissionTeam.a_member_with_no_marker_left_is_scattered_in_the_entry_level
    // tests: HeadlessServerRuntimeTest.exported_spawn_team_from_save_runs_standalone
    if (spot.marker != nullptr)
    {
        // set_floor MUST precede setxy (setxy re-buckets the floor-keyed
        // obmap). Single-floor safe: markers are floor 0.
        member.set_floor(spot.marker->floor());
        member.setxy(spot.marker->xpos(), spot.marker->ypos());
        spot.marker->set_dead(1);
        return;
    }
    member.teleport();
}

void TeamStart::finish()
{
    // rule: When the team stands, every start marker still alive dies, in every level of the
    //   mission.
    // tests: MissionTeam.leftover_start_markers_die_in_every_level
    // tests: HeadlessServerRuntimeTest.exported_spawn_team_from_save_runs_standalone
    og::mission::for_each_object(world_, [](walker& w) {
        if (is_start_marker(w) && !w.dead())
            w.set_dead(1);
    });
}

std::uint8_t spawn_floor_byte(const walker& member)
{
    const GameWorld* const level = og::mission::level_of(member);
    // rule: A spawn point's floor byte holds, in a mission, the index of the level the member
    //   stands in (every level has one floor); in a lone world, the floor it stands on.
    // tests: MissionTeam.start_markers_in_two_levels_place_the_team_in_both
    // tests: HeadlessServerRuntimeTest.exported_spawn_team_from_save_runs_standalone
    // tests: HeadlessServerRuntimeTest.spawn_team_from_save_places_members_in_every_level_of_a_mission
    return (level != nullptr && og::mission::level_count(*level) > 1)
               ? static_cast<std::uint8_t>(og::mission::index_of(*level))
               : static_cast<std::uint8_t>(member.floor());
}

}  // namespace og::team_start
