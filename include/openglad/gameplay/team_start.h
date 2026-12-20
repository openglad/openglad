// team_start.h — where a team enters a level or a mission.
//
// The team start markers (Order::Special, FAMILY_RESERVED_TEAM) of every
// level of a mission, in level index order and list order, are handed out to
// the members one by one; a member is made and placed in the level of the
// marker it takes, and a member with no marker left is scattered in the
// entry level. A lone world is a mission of one level: the same markers, the
// same order and the same random draws as it has always had.
#pragma once

#include <cstdint>
#include <functional>
#include <unordered_set>

class GameWorld;
class walker;

namespace og::team_start {

// The team number that takes a start marker of any team.
inline constexpr int kAnyTeam = -1;

// Which start markers a member may take.
enum class MarkerChoice : std::uint8_t
{
    OwnTeam,        // only a marker of the member's team (a save's roster)
    TeamZeroFirst,  // a team-0 marker first, else one of any team (a test crew)
};

// A member's start: the level it is made and placed in, and the marker it
// takes there (null when none is left: it is scattered in the entry level).
struct StartSpot
{
    GameWorld* level = nullptr;
    walker* marker = nullptr;
};

class TeamStart
{
public:
    // `world` is the entry level of a mission, or a lone world.
    explicit TeamStart(GameWorld& world);

    // The next member's spot: the first live marker `choice` allows for
    // `team` that no member made by make_in has taken. `team` is compared as
    // a number: kAnyTeam takes a marker of any team, and a number no marker
    // can wear (below 0 or above 255) takes none.
    [[nodiscard]] StartSpot claim(int team, MarkerChoice choice) const;

    // Runs `make` in the spot's level (under its scope, in a mission) and
    // returns the member it made; a member made takes the spot's marker, so
    // no later claim hands it out. A member that could not be made (null)
    // takes nothing.
    walker* make_in(const StartSpot& spot, const std::function<walker*(GameWorld&)>& make);

    // Puts `member` on its spot: on the marker's floor and corner, the marker
    // killed; with no marker, a random spot of the entry level (teleport).
    void place(walker& member, const StartSpot& spot);

    // Kills every start marker still alive, in every level.
    void finish();

private:
    GameWorld& world_;
    std::unordered_set<const walker*> taken_;
};

// The floor byte a spawn point at `member`'s spot carries: in a mission the
// index of the level the member stands in, else the floor it stands on.
[[nodiscard]] std::uint8_t spawn_floor_byte(const walker& member);

}  // namespace og::team_start
