/* The Company Fire (campaigns/westlands/packs/westlands.fire): the scripted
 * Base Camp of War of the Westlands. Covers the whole pack against the
 * SHIPPED builtin/westlands.glad:
 *   - the camp zone: the stanza band and its priority ladder, the docket
 *     leading with the level underfoot and then mirroring the authored exit
 *     graph level by level (and `escort` mirroring each level's SAVE_ALL
 *     bit), the hot one-shot offers at the
 *     fire, and the layout that always leaves the roster rows;
 *   - SPLIT THE PARTY: the swearing window, the freeze predicate matrix, the
 *     muster counts (waiters included), the lock table per (oath tag,
 *     tonight's road), the unsworn bypass, the wiped-front collapse, the
 *     one-front-done and early-summit states, the reunion gate and the loop;
 *   - the zone submenus: the QUARTERMASTER's windows/`done` retirement and
 *     THE LEDGER's line permutations, plus actions through both sessions over
 *     the real provider glue — debits, the delve grant, one-shot
 *     disappearance, cap refusals, and every defensive refusal arm via direct
 *     hook dispatch;
 *   - a prose-budget sweep over every camp state (38-char lines, 24-char
 *     labels, 20-char notes, three text lines, the row cap);
 *   - var == 0 byte-identity on every consequence level (census AND
 *     rng_.state_ pinned against a fire-pack-unregistered baseline);
 *   - taken-path sims: exact spawn names/teams/levels/tiles, the Sneak
 *     lvl-8-at-var0 / lvl-5-at-half-hp-at-var1 soften, provision drops
 *     per hard-road level, and spawn-tile footing on the shipped grids;
 *   - the sieges: The Frozen Wall wakes the levels the Wild stands in on
 *     its first tick, and Under the Mountain, The Wizard's Vale and The
 *     Tower of the Moon the levels whose generators press the company;
 *     those levels sleep without the pack.
 *
 * Copyright (C) 1995-2002  FSGames. Ported by Sean Ford and Yan Shosh
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#include "westlands_sim_fixture.h"

#include <openglad/gameplay/script/campaign_hooks.h>
#include <openglad/gameplay/script/family_hooks.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/script/script_host.h>
#include <openglad/interface/ui/campaign_picker_session.h>
#include <openglad/resources/campaign_state_providers.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace {

using og::ui::CampaignPickerSession;
using og::ui::CampaignZoneSession;
using westlands_fixture::LoadedWestlandsLevel;
using westlands_fixture::MountedCampaignTest;
namespace hooks = og::script::hooks;

constexpr const char* kFirePackId = "westlands.fire";
constexpr const char* kCampaign = "westlands";

// The prose budgets the camp composes to (docs/basecamp-zones-design.md and
// the generator's own self-check): three text lines of 38 glyphs, 24-glyph
// row labels, 20-glyph notes.
constexpr std::size_t kLineBudget = 38;
constexpr std::size_t kLabelBudget = 24;
constexpr std::size_t kNoteBudget = 20;
constexpr std::size_t kCampTextLines = 3;

// The Base Camp zone's action face, in glyphs: the 264-pixel row the panel
// draws a docket row into, at 6 pixels a glyph. A composed row (label, note
// and the engine's own [CURRENT]/[CLEARED] marker) has to reach it uncut.
constexpr std::size_t kZoneRowFaceChars = 42;

// The shipped act-3 roads and the summit that joins them.
constexpr int kWarRoad[] = {13, 14, 15, 16, 17};
constexpr int kBurdenRoad[] = {19, 20, 21, 22, 23};
constexpr int kFalls = 12;
constexpr int kSummit = 24;

// ---------------------------------------------------------------------------
// Camp-side fixture: the mounted shipped package, the REAL provider glue over
// a scripted SaveData, dispatch in the shared UI VM.
// ---------------------------------------------------------------------------

class WestlandsFireCamp : public MountedCampaignTest
{
protected:
    WestlandsFireCamp()
        : MountedCampaignTest(kCampaign)
    {
    }

    void SetUp() override
    {
        MountedCampaignTest::SetUp();
        previous_ = current_game;
        current_game = nullptr;  // dispatch resolves the shared UI VM
        hooks::clear_campaign_providers();
        save_.current_campaign = kCampaign;
        save_.my_team = 0;
        save_.scen_num = 1;
        hooks::install_campaign_providers(
            og::data::make_campaign_providers(save_));
    }

    void TearDown() override
    {
        hooks::clear_campaign_providers();
        current_game = previous_;
        MountedCampaignTest::TearDown();
    }

    // --- the company file -------------------------------------------------

    void set_cursor(int level)
    {
        save_.scen_num = static_cast<short>(level);
    }

    void clear_completions()
    {
        save_.completed_levels.clear();
    }

    void complete(std::initializer_list<int> levels)
    {
        for (const int level : levels)
            save_.add_level_completed(kCampaign, level);
    }

    void complete_road(const int (&road)[5])
    {
        for (const int level : road)
            save_.add_level_completed(kCampaign, level);
    }

    // Swear `war` swords to the war road and `burden` to the Bearer, and
    // leave `unsworn` blades unsworn — the roster the muster derivations
    // census through og.campaign_team().
    void muster_company(int war, int burden, int unsworn)
    {
        for (auto& slot : save_.team_list)
            slot.reset();
        int filled = 0;
        const auto enlist = [this, &filled](int tag) {
            save_.team_list[static_cast<std::size_t>(filled)] =
                std::make_unique<guy>(FAMILY_SOLDIER);
            guy& member =
                *save_.team_list[static_cast<std::size_t>(filled)];
            member.name = "Sword" + std::to_string(filled);
            member.teamnum = 0;
            member.campaign_tag = static_cast<std::uint8_t>(tag);
            filled++;
        };
        for (int i = 0; i < war; i++)
            enlist(1);
        for (int i = 0; i < burden; i++)
            enlist(2);
        for (int i = 0; i < unsworn; i++)
            enlist(0);
        save_.team_size = static_cast<unsigned char>(filled);
    }

    // Stand the whole company down — the state the oath ceremony itself
    // leaves behind (every assign cycle un-deploys the hero it swears).
    void bench_company()
    {
        for (auto& slot : save_.team_list)
        {
            if (slot)
                slot->deployed = false;
        }
    }

    // Which save slots are standing in tonight's sortie.
    std::vector<int> standing() const
    {
        std::vector<int> slots;
        for (std::size_t i = 0; i < save_.team_list.size(); i++)
        {
            if (save_.team_list[i] && save_.team_list[i]->deployed)
                slots.push_back(static_cast<int>(i));
        }
        return slots;
    }

    // --- the camp ---------------------------------------------------------

    // Fetch the camp. Every expectation below is written against a COMPOSED
    // fire, so a composition that fell back to the default zone fails here
    // instead of three assertions later as a missing row.
    void open_camp(CampaignZoneSession& zone)
    {
        zone.fetch();
        ASSERT_TRUE(zone.scripted()) << "the fire must compose the zone";
        ASSERT_EQ(1u, zone.texts().size()) << "one stanza band";
        ASSERT_EQ(1u, zone.actions().size()) << "one docket";
        ASSERT_NE(nullptr, zone.readout()) << "the purse heads the panel";
    }

    static const std::vector<std::string>& camp_text(
        const CampaignZoneSession& zone)
    {
        return zone.texts().at(0).lines;
    }

    static const std::vector<CampaignZoneSession::Row>& docket(
        const CampaignZoneSession& zone)
    {
        return zone.actions().at(0).rows;
    }

    static int row_named(const std::vector<CampaignZoneSession::Row>& rows,
                         const std::string& label)
    {
        for (std::size_t i = 0; i < rows.size(); i++)
            if (rows[i].label == label)
                return static_cast<int>(i);
        return -1;
    }

    static bool text_has(const CampaignZoneSession& zone,
                         const std::string& line)
    {
        const std::vector<std::string>& lines = camp_text(zone);
        return std::find(lines.begin(), lines.end(), line) != lines.end();
    }

    // The level ids the docket offers, in row order.
    static std::vector<int> docket_levels(const CampaignZoneSession& zone)
    {
        std::vector<int> levels;
        for (const CampaignZoneSession::Row& row : docket(zone))
            if (row.is_level())
                levels.push_back(row.level);
        return levels;
    }

    // --- the zone submenus ------------------------------------------------

    hooks::CampaignPage fetch(const std::string& page_id)
    {
        hooks::CampaignPage page;
        EXPECT_TRUE(hooks::campaign_picker_page(page_id, page))
            << "page '" << page_id << "' must answer";
        return page;
    }

    static int line_index(const hooks::CampaignPage& page,
                          const std::string& line)
    {
        for (std::size_t i = 0; i < page.lines.size(); i++)
            if (page.lines[i] == line)
                return static_cast<int>(i);
        return -1;
    }

    static int entry_named(const hooks::CampaignPage& page,
                           const std::string& label)
    {
        for (std::size_t i = 0; i < page.entries.size(); i++)
            if (page.entries[i].label == label)
                return static_cast<int>(i);
        return -1;
    }

    static int page_row_named(const CampaignPickerSession::DecoratedPage& page,
                              const std::string& label)
    {
        for (std::size_t i = 0; i < page.rows.size(); i++)
            if (page.rows[i].label == label)
                return static_cast<int>(i);
        return -1;
    }

    SaveData save_;
    GameplayContext* previous_ = nullptr;
};

// The sim-side fixture is the plain mounted-campaign one; each test builds
// its LoadedWestlandsLevel and injects world.campaign_vars directly (the
// authoritative sync twins are pinned by HeadlessServerRuntimeTest.
// authoritative_sync_replaces_campaign_vars_with_registered_names_only and
// ScreenExtended.sync_world_from_save_data_replaces_campaign_vars; the hook
// contract is the vars list on the world).
class WestlandsFireSim : public MountedCampaignTest
{
protected:
    WestlandsFireSim()
        : MountedCampaignTest(kCampaign)
    {
    }
};

// ---------------------------------------------------------------------------
// The open road: the stanza band, the docket, the layout
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, camp_opens_the_fire)
{
    save_.m_totalcash[0] = 250;
    CampaignZoneSession zone(save_);
    open_camp(zone);

    // The pack train heads the panel (hoisted out of the row grid). The purse
    // is NOT here: the GOLD cell is C++-owned on every surface, and a camp
    // that composed its own would print the same number twice.
    ASSERT_EQ(1u, zone.readout()->items.size());
    EXPECT_EQ("PACKS", zone.readout()->items[0].label);
    EXPECT_EQ("none", zone.readout()->items[0].value);
    EXPECT_TRUE(zone.readout()->in_header_band);

    ASSERT_EQ(1u, camp_text(zone).size());
    EXPECT_EQ("Cold camp. No fire past the ford.", camp_text(zone)[0]);

    // The fight at your feet and the two doors — a normal night is three
    // rows, which is the whole band the panel shows at once. No back row,
    // ever, and no road named before it opens.
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ("THE QUIET VALE", rows[0].label);
    EXPECT_TRUE(rows[0].note.empty())
        << "the [CURRENT] marker is this row's note; a second one cost the "
           "borrowed title its last glyphs on the 42-char panel face";
    EXPECT_TRUE(rows[0].is_level());
    EXPECT_EQ(1, rows[0].level);
    EXPECT_TRUE(rows[0].current) << "the row under the company reads CURRENT";
    EXPECT_EQ("QUARTERMASTER", rows[1].label);
    EXPECT_EQ(CampaignPickerSession::Kind::Page, rows[1].kind);
    EXPECT_EQ("stores", rows[1].id);
    EXPECT_EQ("packs and wages", rows[1].note);
    EXPECT_EQ("THE LEDGER", rows[2].label);
    EXPECT_EQ("ledger", rows[2].id);
    EXPECT_EQ("what the road cost", rows[2].note);

    // Full company capabilities, no oath column, no locks — and the roster
    // still keeps rows under the stanza and the docket.
    const CampaignZoneSession::RosterLayout& roster = zone.roster();
    EXPECT_TRUE(roster.can_deploy);
    EXPECT_TRUE(roster.can_train);
    EXPECT_TRUE(roster.can_reorder);
    EXPECT_TRUE(roster.can_team);
    EXPECT_TRUE(roster.can_hire);
    EXPECT_FALSE(roster.assign.active);
    EXPECT_TRUE(roster.locks.empty());
    EXPECT_EQ(3, roster.rows_per_page);

    // The road out is named the night the vale is won, and not before.
    complete({1});
    CampaignZoneSession won(save_);
    open_camp(won);
    ASSERT_EQ(4u, docket(won).size());
    EXPECT_EQ("THE FOREST ROAD", docket(won)[1].label);
    EXPECT_EQ("the road out", docket(won)[1].note);
    EXPECT_TRUE(docket(won)[1].is_level());
    EXPECT_EQ(2, docket(won)[1].level);
}

TEST_F(WestlandsFireCamp, camp_stanza_follows_the_cursor)
{
    const struct
    {
        int cursor;
        const char* line;
    } stanzas[] = {
        {1, "Cold camp. No fire past the ford."},
        {3, "Cold camp. No fire past the ford."},
        {4, "The Bearer sleeps. The watch is set."},
        {7, "The Bearer sleeps. The watch is set."},
        {8, "The fire is low. The road is long."},
        {12, "The fire is low. The road is long."},
        {13, "War-fires answer from the hills."},
        {17, "War-fires answer from the hills."},
        {19, "A guarded flame in the wet dark."},
        {23, "A guarded flame in the wet dark."},
        {24, "The last fire before the summit."},
        {26, "The last fire before the summit."},
        {99, "The fire is banked. The road waits."},
    };
    for (const auto& s : stanzas)
    {
        set_cursor(s.cursor);
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_FALSE(camp_text(zone).empty()) << "cursor " << s.cursor;
        EXPECT_EQ(s.line, camp_text(zone)[0]) << "cursor " << s.cursor;
    }
}

// The camp with no forward exit at all (18 is the campaign's act gap, 99 is
// nowhere): the empty docket says why, and the two doors stay.
TEST_F(WestlandsFireCamp, a_camp_off_the_map_says_the_road_is_dark)
{
    set_cursor(18);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_TRUE(text_has(zone, "The road is dark."));
    EXPECT_TRUE(docket_levels(zone).empty());
    ASSERT_EQ(2u, docket(zone).size());
    EXPECT_EQ("QUARTERMASTER", docket(zone)[0].label);
    EXPECT_EQ("THE LEDGER", docket(zone)[1].label);
}

TEST_F(WestlandsFireCamp, milestones_and_the_loop_line)
{
    // The ford, then the mountain gate: the later milestone wins.
    complete({3});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(text_has(zone, "The ford is held and crossed."));
    }
    complete({6});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(text_has(zone, "The mountain gate shut behind you."));
        EXPECT_FALSE(text_has(zone, "The ford is held and crossed."));
    }
    // The whole road walked: the summit milestone, and the loop line leads.
    complete({1, 2, 12, 24});
    complete_road(kWarRoad);
    complete_road(kBurdenRoad);
    complete({26});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_FALSE(camp_text(zone).empty());
        EXPECT_EQ("The vale again. The fire remembers.", camp_text(zone)[0]);
        EXPECT_TRUE(text_has(zone, "The mountain is behind you."));
        // With every road walked the front derivations yield nothing, so the
        // docket falls back to the graph: the vale underfoot, then replay
        // tourism, forward only.
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(4u, rows.size());
        EXPECT_EQ("THE QUIET VALE", rows[0].label);
        EXPECT_EQ(1, rows[0].level);
        EXPECT_TRUE(rows[0].current);
        EXPECT_TRUE(rows[0].cleared) << "the vale is walked too";
        EXPECT_EQ("THE FOREST ROAD", rows[1].label);
        EXPECT_EQ(2, rows[1].level);
        EXPECT_TRUE(rows[1].cleared) << "a walked road decorates CLEARED";
        EXPECT_FALSE(zone.roster().assign.active);
    }
}

// ---------------------------------------------------------------------------
// The docket vs the SHIPPED map, level by level
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, docket_mirrors_the_shipped_exit_graph)
{
    // Every level's forward rows against the level's own authored exits, in
    // BOTH directions: the camp may not offer a road the map does not carry,
    // and every shipped exit the camp does not offer must be the way back to
    // a camp that offers this one (back rows never render, so a backtrack
    // exit is legal only as the reverse of a forward edge).
    std::map<int, std::vector<int>> forward;
    std::map<int, std::set<int>> shipped;
    std::map<int, bool> escort;
    for (int id = 1; id <= 26; id++)
    {
        if (id == 18)
            continue;  // the campaign's deliberate act gap
        clear_completions();
        set_cursor(id);
        {
            // The unwon night: the fight underfoot heads the docket and NO
            // road is named yet.
            CampaignZoneSession zone(save_);
            open_camp(zone);
            const std::vector<int> levels = docket_levels(zone);
            ASSERT_EQ(std::vector<int>({id}), levels)
                << "scen" << id << ": only the fight at your feet, until it "
                                  "is won";
            // `escort` is authored beside the graph; the Bearer line is how a
            // player sees it, so that is what the mirror asserts.
            escort[id] = text_has(zone, "The Bearer walks with you.");
            for (const CampaignZoneSession::Row& row : docket(zone))
            {
                EXPECT_LE(row.label.size(), kLabelBudget) << row.label;
                EXPECT_LE(row.note.size(), kNoteBudget) << row.note;
            }
        }
        // The night after the win: the roads out compose, and the mirror
        // below is about exactly those.
        complete({id});
        CampaignZoneSession zone(save_);
        open_camp(zone);
        std::vector<int> levels = docket_levels(zone);
        ASSERT_FALSE(levels.empty()) << "scen" << id;
        if (id != kFalls)
        {
            ASSERT_EQ(id, levels.front())
                << "scen" << id << ": the fight at your feet heads the docket";
            levels.erase(levels.begin());
        }
        // At the Falls the third act's own rows replace the graph the moment
        // they are won: the two fronts ARE tonight's fight, so there is no
        // underfoot row to strip (pinned by the_falls_fork_opens_when_the_
        // falls_are_won).
        forward[id] = std::move(levels);
        for (const CampaignZoneSession::Row& row : docket(zone))
        {
            EXPECT_LE(row.label.size(), kLabelBudget) << row.label;
            EXPECT_LE(row.note.size(), kNoteBudget) << row.note;
        }
        LoadedWestlandsLevel lv(id);
        ASSERT_TRUE(lv.loaded) << "scen" << id;
        // The exits of every level of the mission (a mission of several
        // levels may keep its way out in an interior level).
        for (const GameWorld* level : og::mission::levels(lv.world()))
        {
            for (const auto& uptr : level->fxlist)
            {
                const walker* fx = uptr.get();
                if (fx != nullptr && fx->query_order() == Order::Treasure &&
                    fx->family() == FAMILY_EXIT)
                    shipped[id].insert(fx->stats()->level());
            }
        }
        const bool save_all =
            (lv.world().type & SCEN_TYPE_SAVE_ALL) != 0;
        EXPECT_EQ(save_all, escort[id])
            << "scen" << id << ": the Bearer line must mirror SAVE_ALL";
    }
    clear_completions();

    for (const auto& [id, rows] : forward)
    {
        std::set<int> offered;
        for (const int level : rows)
        {
            EXPECT_TRUE(offered.insert(level).second)
                << "scen" << id << " offers level " << level << " twice";
            EXPECT_EQ(1u, shipped[id].count(level))
                << "scen" << id << " offers level " << level
                << ", which the shipped map has no exit to";
        }
        for (const int exit : shipped[id])
        {
            if (offered.count(exit) != 0)
                continue;
            const auto back = forward.find(exit);
            ASSERT_NE(forward.end(), back)
                << "scen" << id << " exits to scen" << exit
                << ", which is not a level of this campaign";
            EXPECT_NE(back->second.end(),
                      std::find(back->second.begin(), back->second.end(), id))
                << "scen" << id << "'s exit to " << exit
                << " is neither offered nor the way back to a camp that "
                   "offers scen"
                << id;
        }
    }
    // The escort set is the Bearer's 16 SAVE_ALL levels, not a scattering.
    int escort_levels = 0;
    for (const auto& entry : escort)
        if (entry.second)
            escort_levels++;
    EXPECT_EQ(16, escort_levels) << "the Bearer walks 16 levels";
}

TEST_F(WestlandsFireCamp, forks_state_their_stake_on_the_row)
{
    // The fork rows follow the level underfoot on the night that fight is
    // won, so the stakes read from row 1 down.
    complete({4});
    set_cursor(4);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(5u, rows.size());
        EXPECT_EQ("THE HIDDEN REFUGE", rows[0].label);
        EXPECT_EQ(4, rows[0].level);
        EXPECT_EQ("THE HIGH PASS", rows[1].label);
        EXPECT_EQ("south, over snow", rows[1].note);
        EXPECT_EQ(5, rows[1].level);
        EXPECT_EQ("THE FROZEN WALL", rows[2].label);
        EXPECT_EQ("a plea, a pay chest", rows[2].note);
        EXPECT_EQ(7, rows[2].level);
    }
    complete({6});
    set_cursor(6);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        EXPECT_EQ("UNDER THE MOUNTAIN", rows[0].label);
        EXPECT_EQ(6, rows[0].level);
        EXPECT_EQ("THE BRIDGE", rows[1].label);
        EXPECT_EQ("the straight road", rows[1].note);
        EXPECT_EQ("THE LOST DELVE", rows[2].label);
        EXPECT_EQ("gold, and a price", rows[2].note);
    }
    complete({24});
    set_cursor(24);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        EXPECT_EQ("THE MOUNTAIN OF FIRE", rows[0].label);
        EXPECT_EQ(kSummit, rows[0].level);
        EXPECT_EQ("THE SCOURING", rows[1].label);
        EXPECT_EQ("home, and war", rows[1].note);
        EXPECT_EQ("THE GREY SHIPS", rows[2].label);
        EXPECT_EQ("the grey sea", rows[2].note);
    }
}

// A level row is the client's SetLevel outcome, not a save write — and the
// camp refetches CLEARED decoration from the same book.
TEST_F(WestlandsFireCamp, cleared_roads_stay_offered_and_decorated)
{
    complete({26});
    set_cursor(26);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const int vale = row_named(docket(zone), "THE VALE AGAIN");
    ASSERT_NE(-1, vale);
    EXPECT_EQ(1, docket(zone)[static_cast<std::size_t>(vale)].level);
    EXPECT_FALSE(docket(zone)[static_cast<std::size_t>(vale)].cleared)
        << "the vale itself is not cleared yet";
    EXPECT_EQ(CampaignZoneSession::OutcomeKind::None,
              zone.act(0, static_cast<int>(vale)).kind)
        << "a level row belongs to the client's set tail, not to act()";
    EXPECT_EQ(26, save_.scen_num);
}

// ---------------------------------------------------------------------------
// The fight at your feet: the level underfoot leads the docket
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_fight_at_your_feet_heads_a_fresh_docket)
{
    // A company that has won nothing is standing in the vale, and the vale
    // is the ONLY road the docket offers: the way out is named the night
    // the vale is won. Three rows is what the panel shows at once, so a
    // road nobody may walk yet would cost THE LEDGER its place.
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ("go1", rows[0].id);
    EXPECT_TRUE(rows[0].is_level());
    EXPECT_EQ(1, rows[0].level);
    EXPECT_EQ("THE QUIET VALE", rows[0].label);
    EXPECT_TRUE(rows[0].note.empty())
        << "the [CURRENT] marker is this row's note; a second one cost the "
           "borrowed title its last glyphs on the 42-char panel face";
    EXPECT_TRUE(rows[0].current);
    EXPECT_FALSE(rows[0].cleared);
    EXPECT_TRUE(rows[0].available);
    EXPECT_EQ(std::vector<int>({1}), docket_levels(zone))
        << "the fight at your feet, and no road behind it yet";
    EXPECT_EQ("stores", rows[1].id) << "the doors keep the rest of the band";
    EXPECT_EQ("ledger", rows[2].id);

    // Won: the one road out is named, still exactly as the graph authored
    // it — closing a road this company has not earned stays the ENGINE's
    // decoration, never a refusal written in the pack.
    complete({1});
    CampaignZoneSession won(save_);
    open_camp(won);
    ASSERT_EQ(4u, docket(won).size());
    EXPECT_EQ(std::vector<int>({1, 2}), docket_levels(won))
        << "the level underfoot is offered once, at the top";
    EXPECT_EQ(2, docket(won)[1].level) << "one road ahead, and only one";
    EXPECT_FALSE(docket(won)[1].current);
    EXPECT_TRUE(docket(won)[0].cleared);
}

TEST_F(WestlandsFireCamp, the_docket_names_the_level_underfoot_mid_road)
{
    // Mid-road, standing at the mountain gate with the gate still unfought:
    // the fight underfoot, and the two doors. The fork it opens is not
    // advertised the night before it can be taken.
    complete({1, 2, 3, 4, 5});
    set_cursor(6);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(3u, rows.size());
        EXPECT_EQ("UNDER THE MOUNTAIN", rows[0].label);
        EXPECT_EQ(6, rows[0].level);
        EXPECT_TRUE(rows[0].note.empty())
            << "the [CURRENT] marker is this row's note";
        EXPECT_TRUE(rows[0].current);
        EXPECT_FALSE(rows[0].cleared) << "the gate is not fought yet";
        EXPECT_EQ(std::vector<int>({6}), docket_levels(zone));
        EXPECT_EQ("stores", rows[1].id);
        EXPECT_EQ("ledger", rows[2].id);
    }
    // The same night after the fight: the row stays, now decorated as the
    // level the company has both won and is standing on — and the fork it
    // earned is named under it, each road keeping its authored stake.
    complete({6});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(5u, rows.size());
        EXPECT_EQ("UNDER THE MOUNTAIN", rows[0].label);
        EXPECT_TRUE(rows[0].current);
        EXPECT_TRUE(rows[0].cleared);
        EXPECT_EQ(std::vector<int>({6, 8, 9}), docket_levels(zone));
        EXPECT_EQ("THE BRIDGE", rows[1].label);
        EXPECT_EQ("the straight road", rows[1].note);
        EXPECT_EQ("THE LOST DELVE", rows[2].label);
        EXPECT_EQ("gold, and a price", rows[2].note);
    }
}

TEST_F(WestlandsFireCamp, the_falls_fork_opens_when_the_falls_are_won)
{
    // Standing AT the Falls with the Falls unfought: the fight underfoot and
    // the two doors. The roads part AFTER the waterfall is taken, and the
    // docket says exactly that much.
    complete({1, 2, 3, 4, 5, 6, 8, 10, 11});
    set_cursor(12);
    muster_company(0, 0, 3);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(3u, rows.size());
        EXPECT_EQ("THE FALLS", rows[0].label);
        EXPECT_TRUE(rows[0].note.empty())
            << "the [CURRENT] marker is this row's note";
        EXPECT_EQ(12, rows[0].level);
        EXPECT_TRUE(rows[0].current);
        EXPECT_EQ(std::vector<int>({12}), docket_levels(zone));
        EXPECT_EQ("stores", rows[1].id);
        EXPECT_EQ("ledger", rows[2].id);
        EXPECT_FALSE(zone.roster().assign.active)
            << "the oath waits for the fight at the Falls";
    }
    // The Falls won: the third act's own rows take over, and the fight
    // underfoot is not offered again — the two fronts ARE tonight's fight.
    complete({12});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        ASSERT_EQ(4u, rows.size());
        EXPECT_EQ(std::vector<int>({13, 19}), docket_levels(zone));
        EXPECT_EQ("RIDE WEST: THE PLAINS", rows[0].label);
        EXPECT_EQ("GO EAST: THE MARSHES", rows[1].label);
        EXPECT_TRUE(zone.roster().assign.active);
    }
}

TEST_F(WestlandsFireCamp, a_long_title_is_clipped_to_the_row_budget)
{
    // The borrowed title is the one label this pack does not author, so it
    // is the one that can overrun the row: the Plains of the Horse-lords is
    // 29 glyphs of shipped scenario title.
    set_cursor(13);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_EQ("THE PLAINS OF THE HORSE-", docket(zone)[0].label);
    EXPECT_EQ(kLabelBudget, docket(zone)[0].label.size());
}

// The panel row is 42 glyphs and the ENGINE writes the marker onto it, so a
// row's own words are budgeted against a marker it never sees. The row
// underfoot wears [CURRENT] every night of the campaign — it is the one row
// that always pays that toll — so the sweep walks every level the road can
// put the company on, unwon (the fight alone) and won (the fight and the
// roads it opens), and holds each composed row to a clip that changes
// nothing. A cut here reads as a bug on the panel ("THE FIGHT AT..") while
// the terminals, which have room, print the row whole.
TEST_F(WestlandsFireCamp, every_docket_row_composes_uncut_at_every_cursor)
{
    for (int id = 1; id <= 26; id++)
    {
        if (id == 18)
            continue;  // the campaign's deliberate act gap
        for (const bool won : {false, true})
        {
            clear_completions();
            set_cursor(id);
            if (won)
                complete({id});
            CampaignZoneSession zone(save_);
            open_camp(zone);
            const std::string where =
                "scen" + std::to_string(id) + (won ? " won" : " unwon");
            for (const CampaignZoneSession::Row& row : docket(zone))
            {
                const std::string panel =
                    og::ui::campaign_picker_row_text(row, kZoneRowFaceChars);
                EXPECT_EQ(panel,
                          og::ui::campaign_picker_row_text(
                              row, kZoneRowFaceChars * 4))
                    << where << ": the Base Camp face cuts this row: "
                    << panel;
                const std::string line = og::ui::campaign_picker_row_text(
                    row, og::ui::kCampaignPickerTerminalRowBudget, true);
                EXPECT_EQ(line,
                          og::ui::campaign_picker_row_text(
                              row, og::ui::kCampaignPickerTerminalRowBudget * 4,
                              true))
                    << where << ": the terminal camp cuts this row: " << line;
            }
        }
    }
}

TEST_F(WestlandsFireCamp, a_level_the_package_cannot_name_still_labels_its_row)
{
    // The title is borrowed from the package, so the fire needs an answer
    // for a package that hands back nothing: a blank face on a clickable
    // row is the one thing the docket may not compose.
    hooks::clear_campaign_providers();
    hooks::CampaignProviders providers =
        og::data::make_campaign_providers(save_);
    providers.scenario_title = [](int) { return std::string(); };
    hooks::install_campaign_providers(std::move(providers));

    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ("THE ROAD AT YOUR FEET", rows[0].label);
    EXPECT_TRUE(rows[0].note.empty())
        << "the [CURRENT] marker is this row's note; a second one cost the "
           "borrowed title its last glyphs on the 42-char panel face";
    EXPECT_EQ(1, rows[0].level);

    // The road the vale opens is authored in road.lua, so it keeps its own
    // words however the package answers.
    complete({1});
    CampaignZoneSession won(save_);
    open_camp(won);
    ASSERT_EQ(4u, docket(won).size());
    EXPECT_EQ("THE ROAD AT YOUR FEET", docket(won)[0].label);
    EXPECT_EQ("THE FOREST ROAD", docket(won)[1].label)
        << "the authored rows never borrow a title";
}

// ---------------------------------------------------------------------------
// The hot one-shot offers: at the fire, on the night they matter
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_delve_pair_burns_at_the_fire)
{
    complete({9});
    set_cursor(9);
    save_.m_totalcash[0] = 10;
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_TRUE(text_has(zone, "The hoard weighs on the wagons."));

    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    const int count = row_named(rows, "COUNT THE DELVE GOLD");
    const int sink = row_named(rows, "SINK IT IN THE RIVER");
    ASSERT_NE(-1, count);
    ASSERT_NE(-1, sink);
    EXPECT_EQ("+800g, and a debt",
              rows[static_cast<std::size_t>(count)].note);
    EXPECT_EQ("no gold, no debt", rows[static_cast<std::size_t>(sink)].note);
    EXPECT_LT(count, row_named(rows, "QUARTERMASTER"))
        << "the night's choice sits above the standing doors";

    // The quartermaster never repeats the fire's own offers: one door, one
    // one-shot re-check.
    const hooks::CampaignPage shelf = fetch("stores");
    EXPECT_EQ(-1, entry_named(shelf, "COUNT THE DELVE GOLD"));
    EXPECT_EQ(-1, entry_named(shelf, "SINK IT IN THE RIVER"));

    EXPECT_EQ(CampaignZoneSession::OutcomeKind::Acted,
              zone.act(0, count).kind);
    EXPECT_EQ(810u, save_.m_totalcash[0]) << "cost 0, grant 800";
    EXPECT_EQ(1, save_.campaign_state_get(kCampaign, "delve_counted"));
    EXPECT_EQ(0, save_.campaign_state_get(kCampaign, "delve_sunk"));
    EXPECT_EQ("Counted. Eight hundred, and a debt.", zone.take_message());
    EXPECT_EQ(-1, row_named(docket(zone), "COUNT THE DELVE GOLD"))
        << "the refetched docket drops both halves of the fork";
    EXPECT_EQ(-1, row_named(docket(zone), "SINK IT IN THE RIVER"));
    EXPECT_FALSE(text_has(zone, "The hoard weighs on the wagons."));
}

TEST_F(WestlandsFireCamp, sinking_the_delve_grants_nothing)
{
    complete({9});
    save_.m_totalcash[0] = 10;
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const int sink = row_named(docket(zone), "SINK IT IN THE RIVER");
    ASSERT_NE(-1, sink);
    EXPECT_EQ(CampaignZoneSession::OutcomeKind::Acted, zone.act(0, sink).kind);
    EXPECT_EQ(10u, save_.m_totalcash[0]) << "the river pays nobody";
    EXPECT_EQ(1, save_.campaign_state_get(kCampaign, "delve_sunk"));
    EXPECT_EQ(0, save_.campaign_state_get(kCampaign, "delve_counted"));
    EXPECT_EQ("The river takes it, and tells no one.", zone.take_message());
    EXPECT_EQ(-1, row_named(docket(zone), "COUNT THE DELVE GOLD"));
}

TEST_F(WestlandsFireCamp, the_delve_window_shuts_at_the_river)
{
    complete({9, 11});
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_EQ(-1, row_named(docket(zone), "COUNT THE DELVE GOLD"))
        << "counting after the river must be impossible";
    EXPECT_EQ(-1, row_named(docket(zone), "SINK IT IN THE RIVER"));
    EXPECT_FALSE(text_has(zone, "The hoard weighs on the wagons."));
}

TEST_F(WestlandsFireCamp, bread_for_sneak_costs_a_gesture)
{
    // The marsh nights: the window opens with 19 behind the company and
    // shuts at the Spider Pass.
    complete({12, 19});
    complete_road(kWarRoad);
    muster_company(0, 2, 0);
    set_cursor(20);
    save_.m_totalcash[0] = 60;
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const int bread = row_named(docket(zone), "BREAD FOR SNEAK");
    ASSERT_NE(-1, bread) << "the fire offers the bread on the marsh road";
    EXPECT_EQ("kindness remembered",
              docket(zone)[static_cast<std::size_t>(bread)].note);
    EXPECT_EQ(60, docket(zone)[static_cast<std::size_t>(bread)].cost);
    EXPECT_EQ(-1, entry_named(fetch("stores"), "BREAD FOR SNEAK"))
        << "the quartermaster does not repeat the fire's offer";

    EXPECT_EQ(CampaignZoneSession::OutcomeKind::Acted,
              zone.act(0, bread).kind);
    EXPECT_EQ(0u, save_.m_totalcash[0]);
    EXPECT_EQ(1, save_.campaign_state_get(kCampaign, "sneak_bread"));
    EXPECT_EQ("He eats in silence, and says nothing.", zone.take_message());
    EXPECT_EQ(-1, row_named(docket(zone), "BREAD FOR SNEAK"));
}

TEST_F(WestlandsFireCamp, the_bread_window_shuts_at_the_spider_pass)
{
    complete({12, 19, 21});
    muster_company(1, 1, 0);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_EQ(-1, row_named(docket(zone), "BREAD FOR SNEAK"));
}

// ---------------------------------------------------------------------------
// SPLIT THE PARTY: the swearing window
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_falls_open_the_oath_column)
{
    complete({12});
    set_cursor(12);
    muster_company(0, 0, 4);
    CampaignZoneSession zone(save_);
    open_camp(zone);

    const std::vector<std::string>& lines = camp_text(zone);
    ASSERT_EQ(3u, lines.size());
    EXPECT_EQ("The Falls. The company must divide.", lines[0]);
    EXPECT_EQ("Swear WAR or BURDEN. None turn back.", lines[1]);
    EXPECT_EQ("Unsworn blades wait at the Falls.", lines[2]);

    const CampaignZoneSession::RosterLayout& roster = zone.roster();
    EXPECT_TRUE(roster.assign.active);
    EXPECT_EQ("road", roster.assign.key);
    ASSERT_EQ(2u, roster.assign.labels.size());
    EXPECT_EQ("WAR", roster.assign.labels[0]);
    EXPECT_EQ("BURDEN", roster.assign.labels[1]);
    EXPECT_EQ("", roster.assign.frozen) << "nothing is sworn yet, so nothing "
                                           "is frozen";
    EXPECT_TRUE(roster.locks.empty());
    EXPECT_FALSE(roster.can_team) << "the oath column takes the chip cell";
    EXPECT_TRUE(roster.can_deploy);
    EXPECT_TRUE(roster.can_hire);

    // Both roads are live rows, and each states its own muster.
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(4u, rows.size());
    EXPECT_EQ("RIDE WEST: THE PLAINS", rows[0].label);
    EXPECT_EQ(13, rows[0].level);
    EXPECT_EQ("all ride", rows[0].note) << "a column nobody holds locks "
                                           "nobody out";
    EXPECT_EQ("GO EAST: THE MARSHES", rows[1].label);
    EXPECT_EQ(19, rows[1].level);
    EXPECT_EQ("all ride", rows[1].note);
}

TEST_F(WestlandsFireCamp, the_falls_warn_a_thin_column)
{
    complete({12});
    const struct
    {
        int war, burden, unsworn;
        const char* third;
    } cases[] = {
        {2, 2, 1, "Unsworn blades wait at the Falls."},
        {1, 3, 0, "One sword alone rides to war."},
        {3, 1, 0, "One sword alone guards the Bearer."},
        {2, 2, 0, nullptr},
    };
    for (const auto& c : cases)
    {
        muster_company(c.war, c.burden, c.unsworn);
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const std::vector<std::string>& lines = camp_text(zone);
        if (c.third == nullptr)
        {
            EXPECT_EQ(2u, lines.size())
                << c.war << "/" << c.burden << "/" << c.unsworn;
            continue;
        }
        ASSERT_EQ(3u, lines.size())
            << c.war << "/" << c.burden << "/" << c.unsworn;
        EXPECT_EQ(c.third, lines[2]);
    }
}

TEST_F(WestlandsFireCamp, march_notes_count_the_column_and_the_waiters)
{
    complete({12});
    muster_company(4, 4, 2);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_EQ("party 4, 2 wait", docket(zone)[0].note);
        EXPECT_EQ("escort 4, 2 wait", docket(zone)[1].note);
    }
    muster_company(4, 3, 0);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_EQ("party 4", docket(zone)[0].note);
        EXPECT_EQ("escort 3", docket(zone)[1].note);
    }
}

// ---------------------------------------------------------------------------
// The freeze: a pure derivation over (a road level behind us, both musters)
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_freeze_predicate_matrix)
{
    const struct
    {
        bool started;
        int war, burden;
        bool frozen;
        const char* why;
    } cases[] = {
        {false, 2, 2, false, "the roads have not marched yet"},
        {false, 0, 0, false, "nothing sworn, nothing marched"},
        {true, 2, 2, true, "both roads sworn and marching"},
        {true, 1, 1, true, "one sword each is a company"},
        {true, 0, 0, false, "the unsworn bypass keeps v1 semantics"},
        {true, 3, 0, false, "a wiped east front collapses the split"},
        {true, 0, 3, false, "a wiped west front collapses the split"},
    };
    for (const auto& c : cases)
    {
        clear_completions();
        complete({12});
        if (c.started)
            complete({13});
        muster_company(c.war, c.burden, 1);
        set_cursor(14);
        CampaignZoneSession zone(save_);
        open_camp(zone);
        const CampaignZoneSession::RosterLayout& roster = zone.roster();
        EXPECT_TRUE(roster.assign.active) << c.why;
        if (c.frozen)
        {
            EXPECT_EQ("The Falls parted the company.", roster.assign.frozen)
                << c.why;
            EXPECT_FALSE(roster.locks.empty()) << c.why;
            continue;
        }
        EXPECT_EQ("", roster.assign.frozen) << c.why;
        EXPECT_TRUE(roster.locks.empty()) << c.why;
    }
}

TEST_F(WestlandsFireCamp, locks_follow_tonights_road)
{
    complete({12, 13});
    muster_company(2, 2, 1);
    // Tonight is a war-road level: the Bearer's column and the unsworn are
    // out; the war column deploys.
    set_cursor(14);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_EQ(2u, zone.roster().locks.size());
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(2));
        EXPECT_EQ("WITH THE BEARER", zone.deploy_lock_for_tag(2)->reason);
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(0));
        EXPECT_EQ("WAITS AT THE FALLS", zone.deploy_lock_for_tag(0)->reason);
        EXPECT_EQ(nullptr, zone.deploy_lock_for_tag(1))
            << "the war column rides its own road";
    }
    // Tonight is a burden-road level: the mirror image.
    set_cursor(20);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(1));
        EXPECT_EQ("ON THE WAR ROAD", zone.deploy_lock_for_tag(1)->reason);
        EXPECT_EQ(nullptr, zone.deploy_lock_for_tag(2));
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(0));
        EXPECT_EQ("WAITS AT THE FALLS", zone.deploy_lock_for_tag(0)->reason);
    }
    // A level on neither road (the approach, the summit) carries no lock at
    // all: the whole company is free to fight it.
    set_cursor(kSummit);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(zone.roster().locks.empty());
        EXPECT_EQ(nullptr, zone.deploy_lock_for_tag(0));
    }
}

TEST_F(WestlandsFireCamp, a_walked_road_sends_its_column_to_the_mountain)
{
    complete({12});
    complete_road(kWarRoad);
    muster_company(2, 2, 0);
    set_cursor(20);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(1));
        EXPECT_EQ("WAITS AT THE MOUNTAIN",
                  zone.deploy_lock_for_tag(1)->reason)
            << "the war road is walked; its column is not on it any more";
    }
    // The mirror: the burden road walked, tonight on the war road.
    clear_completions();
    complete({12});
    complete_road(kBurdenRoad);
    set_cursor(14);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_NE(nullptr, zone.deploy_lock_for_tag(2));
        EXPECT_EQ("WAITS AT THE MOUNTAIN",
                  zone.deploy_lock_for_tag(2)->reason);
    }
}

TEST_F(WestlandsFireCamp, the_split_narrates_both_fronts)
{
    complete({12, 13, 19});
    muster_company(3, 3, 0);
    set_cursor(20);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<std::string>& lines = camp_text(zone);
    ASSERT_EQ(3u, lines.size());
    EXPECT_EQ("War camps at the Wizard's Vale.", lines[0]);
    EXPECT_EQ("The Bearer rests at the Crossroads.", lines[1]);
    EXPECT_EQ("The Bearer must live tomorrow.", lines[2])
        << "tonight is a burden level; the stake is on screen";

    // Both fronts, then the marsh night's own offer, then the doors: the
    // roads lead the docket and the hot offer rides above the standing trade.
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(5u, rows.size());
    EXPECT_EQ("WEST: THE WIZARD'S VALE", rows[0].label);
    EXPECT_EQ(14, rows[0].level);
    EXPECT_EQ("party 3", rows[0].note);
    EXPECT_EQ("EAST: THE CROSSROADS", rows[1].label);
    EXPECT_EQ(20, rows[1].level);
    EXPECT_TRUE(rows[1].note.empty())
        << "tonight's own front is the level underfoot: the engine's "
           "[CURRENT] is that row's note, and the muster rides on the other";
    EXPECT_EQ("BREAD FOR SNEAK", rows[2].label);
    EXPECT_EQ("QUARTERMASTER", rows[3].label);
    EXPECT_EQ("THE LEDGER", rows[4].label);
}

TEST_F(WestlandsFireCamp, the_unsworn_bypass_keeps_the_old_road)
{
    // A company that ignored the fire marches anyway: no freeze, no locks,
    // both roads live, and an honest nag instead of a trap.
    complete({12, 13});
    muster_company(0, 0, 3);
    set_cursor(14);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    ASSERT_FALSE(camp_text(zone).empty());
    EXPECT_EQ("No road is sworn. The fire waits.", camp_text(zone)[0]);
    EXPECT_TRUE(zone.roster().locks.empty());
    EXPECT_EQ(nullptr, zone.deploy_lock_for_tag(0));
    EXPECT_EQ("", zone.roster().assign.frozen)
        << "an unsworn company may still swear";
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(4u, rows.size());
    EXPECT_TRUE(rows[0].note.empty())
        << "the war road is tonight's level: [CURRENT] is its note";
    EXPECT_EQ("all ride", rows[1].note);
}

TEST_F(WestlandsFireCamp, a_wiped_front_collapses_the_split)
{
    complete({12, 13, 19});
    // The Bearer's column is gone (killed, or sold): the east fire is out.
    muster_company(3, 0, 0);
    set_cursor(14);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        ASSERT_FALSE(camp_text(zone).empty());
        EXPECT_EQ("The east fire is ashes. All ride.", camp_text(zone)[0]);
        EXPECT_TRUE(zone.roster().locks.empty()) << "all ride means all ride";
        EXPECT_EQ("", zone.roster().assign.frozen)
            << "the company may re-form the column";
        EXPECT_EQ(2u, docket_levels(zone).size())
            << "both roads stay offered";
        EXPECT_EQ("all ride", docket(zone)[1].note)
            << "the dead column's row must not contradict the line above it";
    }
    // The west twin.
    muster_company(0, 3, 0);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_EQ("The west fire is ashes. All ride.", camp_text(zone)[0]);
        EXPECT_TRUE(zone.roster().locks.empty());
    }
}

TEST_F(WestlandsFireCamp, one_front_done_offers_only_the_other)
{
    complete({12, 19});
    complete_road(kWarRoad);
    muster_company(2, 2, 0);
    set_cursor(20);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<std::string>& lines = camp_text(zone);
    ASSERT_EQ(3u, lines.size());
    EXPECT_EQ("The war is fought. The west waits.", lines[0]);
    EXPECT_EQ("The Bearer rests at the Crossroads.", lines[1]);
    EXPECT_EQ("The Bearer must live tomorrow.", lines[2]);
    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(4u, rows.size());
    EXPECT_EQ("EAST: THE CROSSROADS", rows[0].label);
    EXPECT_TRUE(rows[0].note.empty())
        << "the last live front is the level underfoot: [CURRENT] is its "
           "note";
    EXPECT_EQ("BREAD FOR SNEAK", rows[1].label);
    EXPECT_EQ("QUARTERMASTER", rows[2].label);
    EXPECT_EQ("THE LEDGER", rows[3].label);
    EXPECT_EQ(1u, docket_levels(zone).size())
        << "the walked road is not offered again";
}

TEST_F(WestlandsFireCamp, the_summit_early_refuses_to_celebrate)
{
    // 17's own exit carries a company to the mountain with the Bearer still
    // out east. The engine cannot block that; the fire refuses to pretend.
    complete({12, 19, kSummit});
    complete_road(kWarRoad);
    muster_company(2, 2, 0);
    set_cursor(kSummit);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    ASSERT_FALSE(camp_text(zone).empty());
    EXPECT_EQ("The Bearer is not yet come.", camp_text(zone)[0]);
    EXPECT_TRUE(text_has(zone, "The war is fought. The west waits."));
    const std::vector<int> levels = docket_levels(zone);
    ASSERT_EQ(1u, levels.size());
    EXPECT_EQ(20, levels[0]) << "only the burden road is offered";
}

TEST_F(WestlandsFireCamp, the_summit_warns_before_the_company_climbs)
{
    // The war-road-first company's ORDINARY state: 17 offers the mountain
    // and nothing else, so the cursor lands on 24 with the Bearer still out
    // east. The refusal has to be readable BEFORE GO, not after the fight.
    complete({12, 19});
    complete_road(kWarRoad);
    muster_company(2, 2, 0);
    set_cursor(kSummit);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    ASSERT_FALSE(camp_text(zone).empty());
    EXPECT_EQ("The Bearer is not yet come.", camp_text(zone)[0])
        << "the mountain is uncleared and the cursor rests on it";
    EXPECT_TRUE(text_has(zone, "The war is fought. The west waits."));
    EXPECT_TRUE(text_has(zone, "The Bearer rests at the Crossroads."));
    // The burden road is still the offer; the mountain is not a row, and GO
    // at 24 stays possible — knowingly.
    const std::vector<int> levels = docket_levels(zone);
    ASSERT_EQ(1u, levels.size());
    EXPECT_EQ(20, levels[0]);
}

TEST_F(WestlandsFireCamp, the_summit_still_refuses_once_the_climb_is_behind)
{
    // The other half of the same refusal: the mountain is already CLEARED
    // and the cursor has walked off it, so the "resting on 24" arm cannot
    // answer and the completed-summit arm has to carry the line alone. A
    // company that took the mountain early otherwise reads an ordinary
    // march night on the road back east, as if the climb had counted.
    complete({12, 19, kSummit});
    complete_road(kWarRoad);
    muster_company(2, 2, 0);
    set_cursor(20);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_TRUE(text_has(zone, "The Bearer is not yet come."))
        << "the summit is won with the Bearer's road still unwalked";
}

TEST_F(WestlandsFireCamp, the_summit_says_nothing_while_the_roads_still_run)
{
    // The warning is keyed to the mountain, not to the split: an ordinary
    // road night must not carry it.
    complete({12, 13, 19});
    muster_company(2, 2, 0);
    set_cursor(20);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_FALSE(text_has(zone, "The Bearer is not yet come."));
}

TEST_F(WestlandsFireCamp, the_fire_says_when_nobody_will_march)
{
    // Swearing stands a hero down, so "every road promises a party, nobody
    // is deployed" is the state the Falls hands back. The camp says so
    // instead of letting GO answer for it.
    const struct
    {
        const char* why;
        std::vector<int> completed;
        int war, burden, cursor;
    } states[] = {
        {"the open road", {}, 0, 0, 1},
        {"the falls", {12}, 2, 2, 12},
        {"the split", {12, 13, 19}, 2, 2, 20},
        {"the reunion", {12, 13, 14, 15, 16, 17, 19, 20, 21, 22, 23}, 2, 2,
         23},
    };
    for (const auto& state : states)
    {
        clear_completions();
        for (const int level : state.completed)
            save_.add_level_completed(kCampaign, level);
        muster_company(state.war, state.burden, state.war == 0 ? 2 : 0);
        set_cursor(state.cursor);
        {
            CampaignZoneSession zone(save_);
            open_camp(zone);
            EXPECT_FALSE(text_has(zone, "No sword is deployed. None march."))
                << state.why << ": a standing company is not nagged";
        }
        bench_company();
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(text_has(zone, "No sword is deployed. None march."))
            << state.why;
        EXPECT_LE(camp_text(zone).size(), kCampTextLines) << state.why;
    }
}

TEST_F(WestlandsFireCamp, an_empty_company_is_not_nagged_to_deploy)
{
    // No company at all is the fresh-file state, not a mistake to warn about.
    muster_company(0, 0, 0);
    set_cursor(1);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    EXPECT_FALSE(text_has(zone, "No sword is deployed. None march."));
}

TEST_F(WestlandsFireCamp, the_locks_stand_the_wrong_column_down)
{
    // The natural order: the company deploys at the Falls, THEN the freeze
    // lands. A lock that only refused the toggle would leave the whole
    // company marching east while the fire narrated a split.
    complete({12, 13, 19});
    muster_company(2, 2, 1);
    set_cursor(20);  // a burden night
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        // Slots 0,1 swore WAR; 2,3 swore BURDEN; 4 is unsworn.
        EXPECT_EQ(std::vector<int>({2, 3}), standing())
            << "only the Bearer's column walks the marsh road";
    }
    // The mirror: tonight is a war night, so the WAR column stands.
    set_cursor(14);
    for (auto& slot : save_.team_list)
    {
        if (slot)
            slot->deployed = true;
    }
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_EQ(std::vector<int>({0, 1}), standing());
    }
}

TEST_F(WestlandsFireCamp, an_unlocked_camp_never_stands_anyone_down)
{
    // The bypass, the collapse and every open-road night compose no lock,
    // and a camp without locks must never touch the player's sortie.
    const struct
    {
        const char* why;
        std::vector<int> completed;
        int war, burden, unsworn, cursor;
    } states[] = {
        {"the open road", {}, 0, 0, 4, 1},
        {"the falls", {12}, 2, 2, 0, 12},
        {"the bypass", {12, 13}, 0, 0, 4, 14},
        {"a collapsed front", {12, 13, 19}, 4, 0, 0, 14},
        {"the summit", {12, 13, 19}, 2, 2, 0, kSummit},
    };
    for (const auto& state : states)
    {
        clear_completions();
        for (const int level : state.completed)
            save_.add_level_completed(kCampaign, level);
        muster_company(state.war, state.burden, state.unsworn);
        set_cursor(state.cursor);
        const std::vector<int> before = standing();
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(zone.roster().locks.empty()) << state.why;
        EXPECT_EQ(before, standing()) << state.why;
    }
}

TEST_F(WestlandsFireCamp, the_frozen_split_closes_the_hiring_board)
{
    // A blade bought after the Falls could swear no road (the column is
    // frozen) and walk none (the unsworn are locked out of both), so the
    // camp refuses the sale instead of taking the gold for a bricked hero.
    complete({12, 13, 19});
    muster_company(2, 2, 0);
    set_cursor(20);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_FALSE(zone.roster().can_hire);
        const hooks::CampaignPage page = fetch("stores");
        EXPECT_NE(-1, line_index(page, "No new blades until the roads meet."))
            << "the trade door explains the closed board";
    }
    // Before the freeze the board is open, and it says nothing about it.
    clear_completions();
    complete({12});
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(zone.roster().can_hire);
        const hooks::CampaignPage page = fetch("stores");
        EXPECT_EQ(-1, line_index(page, "No new blades until the roads meet."));
    }
    // A wiped column lifts the freeze — and the board with it.
    complete({12, 13, 19});
    muster_company(4, 0, 0);
    set_cursor(14);
    {
        CampaignZoneSession zone(save_);
        open_camp(zone);
        EXPECT_TRUE(zone.roster().can_hire) << "all ride, so all may be hired";
        const hooks::CampaignPage page = fetch("stores");
        EXPECT_EQ(-1, line_index(page, "No new blades until the roads meet."));
    }
}

TEST_F(WestlandsFireCamp, the_reunion_gathers_the_company)
{
    complete({12});
    complete_road(kWarRoad);
    complete_road(kBurdenRoad);
    muster_company(2, 2, 1);
    set_cursor(23);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<std::string>& lines = camp_text(zone);
    ASSERT_EQ(2u, lines.size());
    EXPECT_EQ("The fronts meet under the mountain.", lines[0]);
    EXPECT_EQ("The company is whole again.", lines[1]);

    const CampaignZoneSession::RosterLayout& roster = zone.roster();
    EXPECT_FALSE(roster.assign.active) << "the oath is spent";
    EXPECT_TRUE(roster.locks.empty());
    EXPECT_TRUE(roster.can_team) << "the team chip comes back";

    const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ("THE MOUNTAIN OF FIRE", rows[0].label);
    EXPECT_EQ(kSummit, rows[0].level);
    EXPECT_EQ("all swords together", rows[0].note);
}

TEST_F(WestlandsFireCamp, the_last_fork_returns_after_the_summit)
{
    complete({12, kSummit});
    complete_road(kWarRoad);
    complete_road(kBurdenRoad);
    muster_company(2, 2, 0);
    set_cursor(kSummit);
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const std::vector<int> levels = docket_levels(zone);
    ASSERT_EQ(3u, levels.size());
    EXPECT_EQ(kSummit, levels[0]) << "the summit is the fight underfoot";
    EXPECT_EQ(25, levels[1]);
    EXPECT_EQ(26, levels[2]);
    EXPECT_FALSE(zone.roster().assign.active);
    EXPECT_TRUE(text_has(zone, "The mountain is behind you."));
}

// ---------------------------------------------------------------------------
// The prose budgets, over every camp state
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, every_camp_state_stays_in_budget)
{
    // One entry per composed state: the sweep is the promise that a camp
    // state cannot ship a line the panel would cut or a docket the ordinal
    // band cannot hold.
    struct State
    {
        const char* name;
        std::vector<int> completed;
        int war, burden, unsworn;
        int cursor;
        bool benched = false;
    };
    const std::vector<State> states = {
        {"fresh road", {}, 0, 0, 0, 1},
        {"a fork", {3}, 0, 0, 4, 4},
        {"the delve window", {9}, 0, 0, 4, 9},
        {"the falls", {12}, 0, 0, 4, 12},
        {"the falls, sworn", {12}, 3, 3, 0, 12},
        {"the split, frozen", {12, 13, 19}, 3, 3, 2, 20},
        {"the split, bread", {12, 13, 19}, 3, 3, 0, 21},
        {"the bypass", {12, 13}, 0, 0, 4, 14},
        {"a collapsed front", {12, 13, 19}, 4, 0, 0, 14},
        {"one front done",
         {12, 13, 14, 15, 16, 17, 19},
         2,
         2,
         1,
         20},
        {"the early summit",
         {12, 13, 14, 15, 16, 17, 19, 24},
         2,
         2,
         0,
         24},
        // The state BEFORE the early summit is fought: 17's only exit put
        // the cursor on the mountain with the Bearer still out east.
        {"standing at the summit",
         {12, 13, 14, 15, 16, 17, 19},
         2,
         2,
         0,
         24},
        {"the falls, nobody standing", {12}, 2, 2, 0, 12, true},
        {"the split, nobody standing", {12, 13, 19}, 2, 2, 0, 20, true},
        {"the reunion",
         {12, 13, 14, 15, 16, 17, 19, 20, 21, 22, 23},
         2,
         2,
         0,
         23},
        {"the last fork",
         {12, 13, 14, 15, 16, 17, 19, 20, 21, 22, 23, 24},
         2,
         2,
         0,
         24},
        {"the loop",
         {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 19, 20,
          21, 22, 23, 24, 25, 26},
         0,
         0,
         3,
         1},
        {"off the map", {}, 0, 0, 2, 18},
    };
    for (const State& state : states)
    {
        clear_completions();
        for (const int level : state.completed)
            save_.add_level_completed(kCampaign, level);
        muster_company(state.war, state.burden, state.unsworn);
        if (state.benched)
            bench_company();
        set_cursor(state.cursor);
        save_.m_totalcash[0] = 4321;
        CampaignZoneSession zone(save_);
        open_camp(zone);

        const std::vector<std::string>& lines = camp_text(zone);
        EXPECT_FALSE(lines.empty()) << state.name << ": the fire must speak";
        EXPECT_LE(lines.size(), kCampTextLines) << state.name;
        for (const std::string& line : lines)
            EXPECT_LE(line.size(), kLineBudget) << state.name << ": " << line;
        const std::vector<CampaignZoneSession::Row>& rows = docket(zone);
        EXPECT_LE(rows.size(),
                  static_cast<std::size_t>(hooks::kCampaignZoneMaxActionEntries))
            << state.name;
        ASSERT_GE(rows.size(), 2u) << state.name << ": the doors always stand";
        EXPECT_EQ("QUARTERMASTER", rows[rows.size() - 2].label) << state.name;
        EXPECT_EQ("THE LEDGER", rows[rows.size() - 1].label) << state.name;
        for (const CampaignZoneSession::Row& row : rows)
        {
            EXPECT_FALSE(row.label.empty()) << state.name;
            EXPECT_LE(row.label.size(), kLabelBudget)
                << state.name << ": " << row.label;
            EXPECT_LE(row.note.size(), kNoteBudget)
                << state.name << ": " << row.note;
            // ... and the row the two budgets COMPOSE, marker included,
            // still reaches the panel face uncut.
            const std::string panel =
                og::ui::campaign_picker_row_text(row, kZoneRowFaceChars);
            EXPECT_EQ(panel, og::ui::campaign_picker_row_text(
                                 row, kZoneRowFaceChars * 4))
                << state.name << ": the Base Camp face cuts this row: "
                << panel;
        }
        EXPECT_GE(zone.roster().rows_per_page,
                  CampaignZoneSession::kRosterMinRows)
            << state.name << ": the company must stay visible";
        const CampaignZoneSession::ReadoutLayout* readout = zone.readout();
        ASSERT_NE(nullptr, readout) << state.name;
        EXPECT_LE(readout->items.size(),
                  static_cast<std::size_t>(hooks::kCampaignZoneMaxReadoutItems))
            << state.name;
        for (const auto& item : readout->items)
        {
            EXPECT_FALSE(item.label.empty()) << state.name;
            EXPECT_FALSE(item.value.empty()) << state.name;
        }
    }
}

TEST_F(WestlandsFireCamp, the_readout_counts_the_packs)
{
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 2));
    CampaignZoneSession zone(save_);
    open_camp(zone);
    ASSERT_EQ(1u, zone.readout()->items.size());
    EXPECT_EQ("PACKS", zone.readout()->items[0].label);
    EXPECT_EQ("tier two", zone.readout()->items[0].value);
    // A hex-edited tier clamps to the last word the fire knows.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 9));
    zone.fetch();
    EXPECT_EQ("tier three", zone.readout()->items[0].value);
}

// ---------------------------------------------------------------------------
// QUARTERMASTER: the standing trade behind the camp's page row
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_quartermaster_opens_from_the_fire)
{
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const int door = row_named(docket(zone), "QUARTERMASTER");
    ASSERT_NE(-1, door);
    const CampaignZoneSession::Row& row =
        docket(zone)[static_cast<std::size_t>(door)];
    ASSERT_EQ(CampaignPickerSession::Kind::Page, row.kind);

    CampaignPickerSession shop(save_);
    ASSERT_TRUE(shop.open_at(row.id));
    EXPECT_EQ("QUARTERMASTER", shop.page().title);
    ASSERT_EQ(3u, shop.page().lines.size());
    EXPECT_EQ("He deals in wages, bread, and weight.", shop.page().lines[0]);
    EXPECT_EQ("What is paid is repaid, in kind.", shop.page().lines[1]);
    EXPECT_EQ("Packs put bread on the hard roads.", shop.page().lines[2]);
    ASSERT_EQ(1u, shop.page().rows.size());
    EXPECT_EQ("PROVISION PACKS", shop.page().rows[0].label);
    EXPECT_EQ("tier 1 of 3", shop.page().rows[0].note);
    EXPECT_EQ(300, shop.page().rows[0].cost);
    EXPECT_FALSE(shop.page().rows[0].done);
    EXPECT_FALSE(shop.back()) << "the shop's root is the camp's page row";
}

TEST_F(WestlandsFireCamp, provisions_stack_to_the_cap_and_retire)
{
    save_.m_totalcash[0] = 1000;
    CampaignPickerSession shop(save_);
    ASSERT_TRUE(shop.open_at("stores"));
    const char* toasts[] = {
        "Packs at tier one. Heavy, and glad.",
        "Packs at tier two. Heavy, and glad.",
        "Packs at tier three. Heavy, and glad.",
    };
    const char* notes[] = {"tier 1 of 3", "tier 2 of 3", "tier 3 of 3"};
    for (int buy = 0; buy < 3; buy++)
    {
        const int row = page_row_named(shop.page(), "PROVISION PACKS");
        ASSERT_NE(-1, row) << "purchase " << buy;
        EXPECT_EQ(notes[buy],
                  shop.page().rows[static_cast<std::size_t>(row)].note);
        EXPECT_FALSE(shop.page().rows[static_cast<std::size_t>(row)].done);
        ASSERT_EQ(CampaignPickerSession::OutcomeKind::Acted,
                  shop.choose(static_cast<std::size_t>(row)).kind);
        EXPECT_EQ(toasts[buy], shop.take_message());
    }
    EXPECT_EQ(100u, save_.m_totalcash[0]) << "three 300g tiers";
    EXPECT_EQ(3, save_.campaign_state_get(kCampaign, "provisions"));

    // The shelf REMEMBERS the full packs instead of hiding them: a spent row
    // quotes no price and refuses the click.
    const int spent = page_row_named(shop.page(), "PROVISION PACKS");
    ASSERT_NE(-1, spent);
    EXPECT_TRUE(shop.page().rows[static_cast<std::size_t>(spent)].done);
    EXPECT_EQ("tier 3 of 3",
              shop.page().rows[static_cast<std::size_t>(spent)].note);
    const CampaignPickerSession::Outcome refused =
        shop.choose(static_cast<std::size_t>(spent));
    EXPECT_EQ(CampaignPickerSession::OutcomeKind::Refused, refused.kind);
    EXPECT_EQ(100u, save_.m_totalcash[0]) << "a spent row must not charge";
}

TEST_F(WestlandsFireCamp, watch_pay_debits_and_then_reads_as_honored)
{
    complete({7});
    save_.m_totalcash[0] = 900;
    CampaignPickerSession shop(save_);
    ASSERT_TRUE(shop.open_at("stores"));
    const int pay = page_row_named(shop.page(), "THE WATCH'S PAY");
    ASSERT_NE(-1, pay);
    EXPECT_EQ("a debt honored",
              shop.page().rows[static_cast<std::size_t>(pay)].note);
    EXPECT_TRUE(shop.page().rows[static_cast<std::size_t>(pay)].affordable);
    EXPECT_EQ(CampaignPickerSession::OutcomeKind::Acted,
              shop.choose(static_cast<std::size_t>(pay)).kind);
    EXPECT_EQ(0u, save_.m_totalcash[0]) << "the 900g chest must leave";
    EXPECT_EQ(1, save_.campaign_state_get(kCampaign, "watch_paid"));
    EXPECT_EQ("The chest goes north. Paid in full.", shop.take_message());
    const int honored = page_row_named(shop.page(), "THE WATCH'S PAY");
    ASSERT_NE(-1, honored) << "the refetched shelf keeps the honored debt";
    EXPECT_TRUE(shop.page().rows[static_cast<std::size_t>(honored)].done);
}

TEST_F(WestlandsFireCamp, watch_pay_waits_for_the_wall_and_a_full_purse)
{
    // No chest before the Wall detour is cleared.
    EXPECT_EQ(-1, entry_named(fetch("stores"), "THE WATCH'S PAY"));
    complete({7});
    save_.m_totalcash[0] = 899;
    CampaignPickerSession shop(save_);
    ASSERT_TRUE(shop.open_at("stores"));
    const int pay = page_row_named(shop.page(), "THE WATCH'S PAY");
    ASSERT_NE(-1, pay);
    EXPECT_FALSE(shop.page().rows[static_cast<std::size_t>(pay)].affordable);
    const CampaignPickerSession::Outcome outcome =
        shop.choose(static_cast<std::size_t>(pay));
    EXPECT_EQ(CampaignPickerSession::OutcomeKind::Refused, outcome.kind);
    EXPECT_EQ(899u, save_.m_totalcash[0]) << "a refusal must not debit";
    EXPECT_EQ(0, save_.campaign_state_get(kCampaign, "watch_paid"));
}

// Direct hook dispatch (no row, no C++ debit): every action must re-check its
// own one-shot key, refuse with its own line, and mutate nothing — the
// defense against a dispatch no surface offered.
TEST_F(WestlandsFireCamp, actions_refuse_direct_dispatch_when_spent)
{
    save_.m_totalcash[0] = 500;
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "watch_paid", 1));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 3));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "sneak_bread", 1));
    complete({9, 11});  // the delve window is shut

    const struct
    {
        const char* entry;
        const char* message;
    } refusals[] = {
        {"provisions", "The packs are full."},
        {"watch_pay", "The chest is gone north already."},
        {"delve_count", "The counting is done with."},
        {"delve_sink", "The river is past."},
        {"sneak_bread", "He has eaten."},
    };
    for (const auto& r : refusals)
    {
        hooks::CampaignActionResult result;
        ASSERT_TRUE(hooks::campaign_picker_action(r.entry, result)) << r.entry;
        EXPECT_TRUE(result.ok) << r.entry;
        EXPECT_EQ(r.message, result.message) << r.entry;
    }
    EXPECT_EQ(500u, save_.m_totalcash[0]) << "no refusal may grant or debit";
    EXPECT_EQ(3, save_.campaign_state_get(kCampaign, "provisions"));
    EXPECT_EQ(0, save_.campaign_state_get(kCampaign, "delve_counted"));
    EXPECT_EQ(0, save_.campaign_state_get(kCampaign, "delve_sunk"));

    // An unknown entry id is a silent no-op; the retired book pages ("" and
    // the old road) answer "no page" — the camp is the road now.
    hooks::CampaignActionResult unknown;
    ASSERT_TRUE(hooks::campaign_picker_action("no_such_offer", unknown));
    EXPECT_TRUE(unknown.ok);
    EXPECT_TRUE(unknown.message.empty());
    hooks::CampaignPage page;
    EXPECT_FALSE(hooks::campaign_picker_page("no_such_page", page));
    EXPECT_FALSE(hooks::campaign_picker_page("", page))
        << "the book's root retired into the camp";
    EXPECT_FALSE(hooks::campaign_picker_page("road", page))
        << "the road page retired into the docket";
}

// ---------------------------------------------------------------------------
// THE LEDGER
// ---------------------------------------------------------------------------

TEST_F(WestlandsFireCamp, the_ledger_narrates_the_deeds_and_both_roads)
{
    // Blank company: the one blank line.
    hooks::CampaignPage ledger = fetch("ledger");
    ASSERT_EQ(1u, ledger.lines.size());
    EXPECT_EQ("The ledger lies open, and blank.", ledger.lines[0]);
    EXPECT_TRUE(ledger.entries.empty()) << "the ledger is lines-only";

    // Everything, with BOTH roads walked: the six-line full book, in order.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "watch_paid", 1));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "delve_counted", 1));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 2));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "sneak_bread", 1));
    complete({12, 13, 19});
    complete_road(kWarRoad);
    complete_road(kBurdenRoad);
    ledger = fetch("ledger");
    const std::vector<std::string> expected = {
        "The Watch drinks to your name.",
        "The delve gold rides with us.",
        "Packs at tier two. Heavy, and glad.",
        "Sneak ate at your fire.",
        "West, we rode to the horns of war.",
        "East, we walked the drowned road.",
    };
    EXPECT_EQ(expected, ledger.lines);

    // The sunk variant swaps the delve line — and turns the counted hoard
    // into the third kindness, so the ledger hints at what waits.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "delve_counted", 0));
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "delve_sunk", 1));
    ledger = fetch("ledger");
    ASSERT_EQ(6u, ledger.lines.size());
    EXPECT_EQ("The river keeps what you would not.", ledger.lines[1]);
    EXPECT_EQ("Grace follows the open hand.", ledger.lines[4]);
    EXPECT_EQ("West, we rode to the horns of war.", ledger.lines[5])
        << "the six-line budget drops the tail, never the hint";

    // Tier words: one, three, and the clamp on a hex-edited tier.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 1));
    ledger = fetch("ledger");
    EXPECT_EQ("Packs at tier one. Heavy, and glad.", ledger.lines[2]);
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "provisions", 7));
    ledger = fetch("ledger");
    EXPECT_EQ("Packs at tier three. Heavy, and glad.", ledger.lines[2]);
}

TEST_F(WestlandsFireCamp, the_ledger_never_foretells_at_the_swearing_window)
{
    // The Falls reached, nobody marched: the book holds no front positions
    // — the frozen-state stanzas must not read as prophecy (finale review).
    complete({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    muster_company(0, 0, 4);
    const hooks::CampaignPage ledger = fetch("ledger");
    for (const std::string& line : ledger.lines)
    {
        EXPECT_EQ(std::string::npos, line.find("Vale"))
            << "front positions before any march: " << line;
        EXPECT_EQ(std::string::npos, line.find("rides out"))
            << "front positions before any march: " << line;
    }
    bool unwritten = false;
    for (const std::string& line : ledger.lines)
    {
        if (line == "Nothing is written past the Falls.")
            unwritten = true;
    }
    EXPECT_TRUE(unwritten)
        << "the swearing window says the roads are unwritten";
}

TEST_F(WestlandsFireCamp, the_ledger_keeps_both_fronts_while_they_march)
{
    complete({12, 13, 19});
    muster_company(2, 2, 0);
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "watch_paid", 1));
    const hooks::CampaignPage ledger = fetch("ledger");
    ASSERT_EQ(3u, ledger.lines.size());
    EXPECT_EQ("The Watch drinks to your name.", ledger.lines[0]);
    EXPECT_EQ("War camps at the Wizard's Vale.", ledger.lines[1]);
    EXPECT_EQ("The Bearer rests at the Crossroads.", ledger.lines[2]);
}

TEST_F(WestlandsFireCamp, the_ledger_hints_at_grace_from_two_kindnesses)
{
    // One kindness is not a pattern.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "watch_paid", 1));
    hooks::CampaignPage ledger = fetch("ledger");
    EXPECT_EQ(-1, line_index(ledger, "Grace follows the open hand."))
        << "one kindness is not a pattern";
    // Two are.
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "sneak_bread", 1));
    ledger = fetch("ledger");
    ASSERT_EQ(3u, ledger.lines.size());
    EXPECT_EQ("Grace follows the open hand.", ledger.lines[2]);
}

TEST_F(WestlandsFireCamp, the_ledger_opens_from_the_fire)
{
    ASSERT_TRUE(save_.campaign_state_set(kCampaign, "sneak_bread", 1));
    CampaignZoneSession zone(save_);
    open_camp(zone);
    const int door = row_named(docket(zone), "THE LEDGER");
    ASSERT_NE(-1, door);
    CampaignPickerSession book(save_);
    ASSERT_TRUE(
        book.open_at(docket(zone)[static_cast<std::size_t>(door)].id));
    EXPECT_EQ("THE LEDGER", book.page().title);
    ASSERT_EQ(1u, book.page().lines.size());
    EXPECT_EQ("Sneak ate at your fire.", book.page().lines[0]);
    EXPECT_TRUE(book.page().rows.empty());
}

// ---------------------------------------------------------------------------
// var == 0 byte-identity: with every campaign var unset, the pack must be
// perfectly inert on its consequence levels — same census, same entity
// state, same rng_.state_ as a run with the fire pack unregistered, in every
// level of the mission.
// ---------------------------------------------------------------------------

struct EntitySnap
{
    int order = 0;
    int family = 0;
    int team = 0;
    int dead = 0;
    int level_id = 0;  // the level whose lists hold it
    int x = 0;
    int y = 0;
    int level = 0;
    float hp = 0.0f;
    std::string name;

    auto tie() const
    {
        return std::tie(order, family, team, dead, level_id, x, y, level, hp,
                        name);
    }
    bool operator==(const EntitySnap& other) const
    {
        return tie() == other.tie();
    }
};

struct WorldSnap
{
    std::vector<std::uint32_t> rng_states;  // one per level, in mission order
    std::vector<EntitySnap> entities;
};

EntitySnap snap_entity(const GameWorld& level, const walker* ob)
{
    EntitySnap snap;
    snap.order = static_cast<int>(ob->query_order());
    snap.family = ob->family();
    snap.team = ob->team_num();
    snap.dead = ob->dead() ? 1 : 0;
    snap.level_id = level.id;
    snap.x = ob->xpos();
    snap.y = ob->ypos();
    snap.level = ob->stats()->level();
    snap.hp = ob->stats()->hitpoints();
    snap.name = ob->stats()->name;
    return snap;
}

WorldSnap run_level(int id, std::uint32_t seed, int ticks)
{
    LoadedWestlandsLevel lv(id, seed);
    EXPECT_TRUE(lv.loaded) << "scen" << id;
    for (int t = 0; t < ticks; t++)
        lv.world().tick();
    WorldSnap snap;
    for (const GameWorld* level : og::mission::levels(lv.world()))
    {
        snap.rng_states.push_back(level->rng_.state_);
        for (const auto& uptr : level->oblist)
            if (uptr != nullptr)
                snap.entities.push_back(snap_entity(*level, uptr.get()));
        for (const auto& uptr : level->fxlist)
            if (uptr != nullptr)
                snap.entities.push_back(snap_entity(*level, uptr.get()));
    }
    return snap;
}

// One test per consequence level (11, 15, 21, 26), each its own CTest entry
// (og_unit_westlands_fire_identity_<id>): a level is run 300 ticks with the
// pack and 300 without, and under AddressSanitizer the four levels together
// took 150 s of the group's 180 s budget.
static void check_var_zero_identity(const int id)
{
    // The pack must actually be in play for the first run to mean anything.
    bool registered = false;
    for (const og::script::PackScript& ps : og::script::pack_scripts())
        if (ps.pack_id == kFirePackId)
            registered = true;
    ASSERT_TRUE(registered) << "westlands.fire must register on mount";

    const WorldSnap with_pack = run_level(id, 42, 300);

    og::script::unregister_pack_scripts(kFirePackId);
    og::script::unregister_pack_lib_modules(kFirePackId);
    for (const og::script::PackScript& ps : og::script::pack_scripts())
        ASSERT_NE(kFirePackId, ps.pack_id) << "baseline must be pack-less";

    const WorldSnap baseline = run_level(id, 42, 300);
    ASSERT_FALSE(baseline.rng_states.empty()) << "scen" << id;
    EXPECT_EQ(baseline.rng_states, with_pack.rng_states)
        << "scen" << id << ": the var==0 hook must not touch the RNG";
    ASSERT_EQ(baseline.entities.size(), with_pack.entities.size())
        << "scen" << id << ": census drift at var==0";
    for (std::size_t e = 0; e < baseline.entities.size(); e++)
        EXPECT_TRUE(baseline.entities[e] == with_pack.entities[e])
            << "scen" << id << " entity " << e << " ("
            << baseline.entities[e].name << ") drifted at var==0";
}

#define OG_VAR_ZERO_IDENTITY_TEST(id)                                          \
    TEST_F(WestlandsFireSim, var_zero_is_byte_identical_to_a_packless_run_scen##id) \
    {                                                                          \
        check_var_zero_identity(id);                                           \
    }
OG_VAR_ZERO_IDENTITY_TEST(11)
OG_VAR_ZERO_IDENTITY_TEST(15)
OG_VAR_ZERO_IDENTITY_TEST(21)
OG_VAR_ZERO_IDENTITY_TEST(26)
#undef OG_VAR_ZERO_IDENTITY_TEST

// ---------------------------------------------------------------------------
// Taken paths: exact spawns, softening, drops, footing
// ---------------------------------------------------------------------------

// The nth living of that name in the mission (its levels in order).
const walker* find_named(GameWorld& world, const std::string& name, int nth = 0)
{
    int seen = 0;
    return og::mission::find_object(world, [&](const walker& ob) {
        if (ob.query_order() != Order::Living || ob.stats()->name != name)
            return false;
        return seen++ == nth;
    });
}

int count_team_livings(GameWorld& world, int team)
{
    int count = 0;
    og::mission::for_each_object(world, [&count, team](walker& ob) {
        if (ob.query_order() == Order::Living && ob.team_num() == team &&
            !ob.dead())
            count++;
    });
    return count;
}

// The number of the level whose lists hold `ob` (0 when none does).
int level_id_of(const walker& ob)
{
    const GameWorld* level = og::mission::level_of(ob);
    return level != nullptr ? level->id : 0;
}

// Can `ob`'s own level take its body where it stands?
bool stands_on_its_ground(const walker* ob)
{
    GameWorld* level = og::mission::level_of(*ob);
    return level != nullptr &&
           level->query_grid_passable(static_cast<float>(ob->xpos()),
                                      static_cast<float>(ob->ypos()),
                                      const_cast<walker*>(ob));
}

bool notified(og::sim::SimEventLog& events, const std::string& needle)
{
    for (const og::sim::Event& ev : events.drain())
        if (ev.kind == og::sim::EventKind::Notification &&
            ev.text.find(needle) != std::string::npos)
            return true;
    return false;
}

void expect_no_script_errors(LoadedWestlandsLevel& lv)
{
    const auto& errors = lv.world().scripts().host().errors();
    EXPECT_TRUE(errors.empty())
        << (errors.empty() ? "" : errors.front().message);
}

TEST_F(WestlandsFireSim, watch_paid_musters_three_swords_at_the_gate)
{
    LoadedWestlandsLevel lv(15, 42);
    ASSERT_TRUE(lv.loaded);
    lv.world().campaign_vars.emplace_back("watch_paid", 1);
    const int before = count_team_livings(lv.world(), 0);
    lv.world().tick();
    EXPECT_EQ(before + 3, count_team_livings(lv.world(), 0));
    EXPECT_TRUE(notified(lv.events, "The Watch remembers its wages."));

    const walker* warden = find_named(lv.world(), "Wall-Warden");
    ASSERT_NE(nullptr, warden);
    EXPECT_EQ(0, warden->team_num());
    EXPECT_EQ(6, warden->stats()->level());
    EXPECT_EQ(15, level_id_of(*warden)) << "the Watch musters at the gate, "
                                           "in the mission's entry level";
    EXPECT_EQ(39 * GRID_SIZE, warden->xpos());
    EXPECT_EQ(9 * GRID_SIZE, warden->ypos());

    const struct
    {
        int x, y;
    } posts[] = {{34, 11}, {43, 11}};
    for (int i = 0; i < 2; i++)
    {
        const walker* watchman = find_named(lv.world(), "Watchman", i);
        ASSERT_NE(nullptr, watchman) << "Watchman " << i;
        EXPECT_EQ(0, watchman->team_num());
        EXPECT_EQ(5, watchman->stats()->level());
        EXPECT_EQ(15, level_id_of(*watchman)) << "Watchman " << i;
        EXPECT_EQ(posts[i].x * GRID_SIZE, watchman->xpos());
        EXPECT_EQ(posts[i].y * GRID_SIZE, watchman->ypos());
        // Footing: the fixed tile must carry the ally's full footprint.
        EXPECT_TRUE(stands_on_its_ground(watchman))
            << "Watchman " << i << " tile is not standable";
    }
    EXPECT_TRUE(stands_on_its_ground(warden));
    expect_no_script_errors(lv);
}

TEST_F(WestlandsFireSim, counted_gold_raises_wraiths_on_the_river)
{
    LoadedWestlandsLevel lv(11, 42);
    ASSERT_TRUE(lv.loaded);
    lv.world().campaign_vars.emplace_back("delve_counted", 1);
    const int before = count_team_livings(lv.world(), 2);
    lv.world().tick();
    EXPECT_EQ(before + 2, count_team_livings(lv.world(), 2));
    EXPECT_TRUE(notified(lv.events, "Something pale keeps pace on the water."));

    const struct
    {
        int x, y;
    } banks[] = {{40, 20}, {40, 28}};
    const walker* wraiths[2] = {};
    for (int i = 0; i < 2; i++)
    {
        const walker* wraith = find_named(lv.world(), "Gold-Wraith", i);
        ASSERT_NE(nullptr, wraith) << "wraith " << i;
        wraiths[i] = wraith;
        EXPECT_EQ(2, wraith->team_num());
        EXPECT_EQ(FAMILY_GHOST, wraith->family());
        EXPECT_EQ(6, wraith->stats()->level());
        EXPECT_EQ(banks[i].x * GRID_SIZE, wraith->xpos());
        EXPECT_EQ(banks[i].y * GRID_SIZE, wraith->ypos());
        EXPECT_FALSE(wraith->dead());
        EXPECT_EQ(11, level_id_of(*wraith)) << "wraith " << i;
        // Ghosts fly: the open-water tile must be standable FOR A FLYER.
        EXPECT_TRUE(stands_on_its_ground(wraith))
            << "wraith " << i << " tile refuses a flyer";
    }

    // Stationarity: the debt PURSUES. Over 300 ticks each wraith must
    // leave its spawn tile (or have died engaging) — a wraith parked on
    // its spawn forever means the tile is a trap.
    for (int t = 0; t < 300; t++)
        lv.world().tick();
    for (int i = 0; i < 2; i++)
    {
        const bool moved = wraiths[i]->xpos() != banks[i].x * GRID_SIZE ||
                           wraiths[i]->ypos() != banks[i].y * GRID_SIZE;
        EXPECT_TRUE(moved || wraiths[i]->dead())
            << "wraith " << i << " never left its spawn tile";
    }
    expect_no_script_errors(lv);
}

TEST_F(WestlandsFireSim, shared_bread_softens_the_knife)
{
    // The var==0 pin first: the placed Sneak is the authored lvl-8 thief
    // at full authored strength, and one ticked load leaves him at level 8
    // and exactly that hp (at max, the regen path never fires).
    float authored_hp = 0.0f;
    {
        LoadedWestlandsLevel lv(21, 42);
        ASSERT_TRUE(lv.loaded);
        const walker* sneak = find_named(lv.world(), "Sneak");
        ASSERT_NE(nullptr, sneak);
        authored_hp = sneak->stats()->hitpoints();
        ASSERT_GT(authored_hp, 0.0f);
        lv.world().tick();
        EXPECT_EQ(2, sneak->team_num());
        EXPECT_EQ(8, sneak->stats()->level())
            << "the lvl-8 pin must hold at var==0";
        EXPECT_EQ(authored_hp, sneak->stats()->hitpoints());
    }
    // Bread shared: same walker, lvl 5 at half the strength. The on_load
    // halve runs before the act phase; the loader seeds current_heal_delay
    // at the rollover threshold, so the now-sub-max Sneak collects
    // compute_regen_tick's +1 rollover pulse in that same first act
    // (heal_per_round itself is 0 for him).
    LoadedWestlandsLevel lv(21, 42);
    ASSERT_TRUE(lv.loaded);
    lv.world().campaign_vars.emplace_back("sneak_bread", 1);
    lv.world().tick();
    const walker* sneak = find_named(lv.world(), "Sneak");
    ASSERT_NE(nullptr, sneak);
    EXPECT_EQ(2, sneak->team_num()) << "the betrayal itself stands";
    EXPECT_EQ(5, sneak->stats()->level());
    EXPECT_EQ(authored_hp / 2.0f + 1.0f, sneak->stats()->hitpoints());
    EXPECT_TRUE(notified(lv.events, "For a breath, the knife hesitates."));
    expect_no_script_errors(lv);
}

// The defensive arm: a modded or future 21 without a placed "Sneak" must
// leave the hook a quiet no-op (found-nobody early return), not an error.
TEST_F(WestlandsFireSim, soften_survives_a_missing_sneak)
{
    LoadedWestlandsLevel lv(21, 42);
    ASSERT_TRUE(lv.loaded);
    walker* sneak = const_cast<walker*>(find_named(lv.world(), "Sneak"));
    ASSERT_NE(nullptr, sneak);
    sneak->stats()->name = "Nobody";
    lv.world().campaign_vars.emplace_back("sneak_bread", 1);
    lv.world().tick();
    EXPECT_EQ(8, sneak->stats()->level()) << "nobody to soften, nothing moves";
    EXPECT_FALSE(notified(lv.events, "the knife hesitates"));
    expect_no_script_errors(lv);
}

// The treasures of that family on tile (tx, ty) of level `level_id` of the
// mission.
int treasures_at(GameWorld& world, int family, int level_id, int tx, int ty)
{
    GameWorld* level = og::mission::level_by_id(world, level_id);
    EXPECT_NE(nullptr, level) << "no level " << level_id << " in the mission";
    if (level == nullptr)
        return 0;
    int count = 0;
    for (const auto& uptr : level->fxlist)
    {
        const walker* fx = uptr.get();
        if (fx != nullptr && fx->query_order() == Order::Treasure &&
            fx->family() == family && fx->xpos() == tx * GRID_SIZE &&
            fx->ypos() == ty * GRID_SIZE)
            count++;
    }
    return count;
}

// The first team-0 start marker of the mission's entry level, in list
// order: where the company's lead stands (og::team_start hands the entry
// level's markers out first, in that order). Null when it has none.
const walker* lead_start_marker(GameWorld& world)
{
    for (const auto& uptr : world.oblist)
    {
        const walker* ob = uptr.get();
        if (westlands_fixture::is_crew_start_marker(ob) && ob->team_num() == 0)
            return ob;
    }
    return nullptr;
}

TEST_F(WestlandsFireSim, provisions_drop_on_every_hard_road_level)
{
    // The fixed drop clusters (lib/spawns.lua), the level of the mission
    // each lands in, and the tier each mission is exercised at — every tier
    // arm (1, 2, 3, and the >3 clamp) runs. Every cluster lies in the
    // mission's entry level, beside its lead start marker.
    const struct
    {
        int id;
        int tier;
        int level_id;
        int tiles[4][2];
    } drops[] = {
        {13, 1, 13, {{76, 23}, {77, 23}, {76, 26}, {77, 26}}},
        {14, 2, 14, {{29, 44}, {30, 44}, {29, 45}, {30, 45}}},
        {15, 2, 15, {{35, 14}, {36, 14}, {35, 15}, {36, 15}}},
        {16, 3, 16, {{46, 24}, {47, 24}, {46, 25}, {47, 25}}},
        {17, 1, 17, {{43, 22}, {43, 23}, {43, 26}, {43, 27}}},
        {19, 5, 19, {{12, 7}, {13, 7}, {12, 8}, {13, 8}}},  // clamps to 3
        {20, 2, 20, {{16, 24}, {17, 24}, {16, 25}, {17, 25}}},
        {21, 2, 21, {{11, 20}, {12, 20}, {11, 21}, {12, 21}}},
        {22, 3, 22, {{27, 44}, {28, 44}, {31, 44}, {32, 44}}},
        {23, 2, 23, {{4, 23}, {5, 23}, {4, 24}, {5, 24}}},
    };
    for (const auto& d : drops)
    {
        LoadedWestlandsLevel lv(d.id, 42);
        ASSERT_TRUE(lv.loaded) << "scen" << d.id;
        // The pack-train delivers where the company stands from the first
        // tick: the entry level, within five tiles of the 2x2 footprint of
        // its lead start marker (the White City's lies by the Ranger-King,
        // five tiles east of the breach). A drop in a sleeping interior
        // level, or across the map, is a purchase the player never sees.
        EXPECT_EQ(d.id, d.level_id)
            << "scen" << d.id << ": the drop lies outside the entry level";
        const walker* lead = lead_start_marker(lv.world());
        ASSERT_NE(nullptr, lead) << "scen" << d.id << " has no lead marker";
        const int lead_x = lead->xpos() / GRID_SIZE;
        const int lead_y = lead->ypos() / GRID_SIZE;
        for (int i = 0; i < 4; i++)
        {
            const int dx = std::max({lead_x - d.tiles[i][0], 0,
                                     d.tiles[i][0] - (lead_x + 1)});
            const int dy = std::max({lead_y - d.tiles[i][1], 0,
                                     d.tiles[i][1] - (lead_y + 1)});
            EXPECT_LE(std::max(dx, dy), 5)
                << "scen" << d.id << " drop tile " << i << " ("
                << d.tiles[i][0] << ", " << d.tiles[i][1]
                << ") is not beside the lead marker at (" << lead_x << ", "
                << lead_y << ")";
        }
        lv.world().campaign_vars.emplace_back("provisions", d.tier);
        lv.world().tick();
        const int sticks = std::min(d.tier, 3);
        for (int i = 0; i < 3; i++)
        {
            const int expected = i < sticks ? 1 : 0;
            EXPECT_EQ(expected,
                      treasures_at(lv.world(), FAMILY_DRUMSTICK, d.level_id,
                                   d.tiles[i][0], d.tiles[i][1]))
                << "scen" << d.id << " drumstick slot " << i;
        }
        EXPECT_EQ(sticks >= 2 ? 1 : 0,
                  treasures_at(lv.world(), FAMILY_MAGIC_POTION, d.level_id,
                               d.tiles[3][0], d.tiles[3][1]))
            << "scen" << d.id << " potion slot";
        // Footing: every drop tile must be standable ground on the shipped
        // grid of its level — supplies in a wall feed nobody. Probe with a
        // ground walker spawned in that level at each tile.
        GameWorld* drop_level = og::mission::level_by_id(lv.world(), d.level_id);
        ASSERT_NE(nullptr, drop_level) << "scen" << d.id;
        og::mission::LevelScopeInMission in_drop_level(*drop_level);
        walker* probe = drop_level->add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, probe) << "scen" << d.id;
        probe->set_team_num(0);
        for (int i = 0; i < 4; i++)
            EXPECT_TRUE(drop_level->query_grid_passable(
                static_cast<float>(d.tiles[i][0] * GRID_SIZE),
                static_cast<float>(d.tiles[i][1] * GRID_SIZE), probe))
                << "scen" << d.id << " drop tile " << i << " is not standable";
        probe->set_dead(1);
        expect_no_script_errors(lv);
    }
}

TEST_F(WestlandsFireSim, the_pilgrim_waits_only_for_the_generous)
{
    // The true arm: wages paid, bread shared, hoard refused.
    {
        LoadedWestlandsLevel lv(26, 42);
        ASSERT_TRUE(lv.loaded);
        lv.world().campaign_vars.emplace_back("watch_paid", 1);
        lv.world().campaign_vars.emplace_back("sneak_bread", 1);
        const int before = count_team_livings(lv.world(), 0);
        lv.world().tick();
        EXPECT_EQ(before + 1, count_team_livings(lv.world(), 0));
        EXPECT_TRUE(notified(lv.events, "A grey figure waits upon the quay."));
        const walker* pilgrim = find_named(lv.world(), "The Pilgrim");
        ASSERT_NE(nullptr, pilgrim);
        EXPECT_EQ(0, pilgrim->team_num());
        EXPECT_EQ(FAMILY_ARCHMAGE, pilgrim->family());
        EXPECT_EQ(10, pilgrim->stats()->level());
        EXPECT_EQ(26, level_id_of(*pilgrim));
        EXPECT_EQ(10 * GRID_SIZE, pilgrim->xpos());
        EXPECT_EQ(17 * GRID_SIZE, pilgrim->ypos());
        EXPECT_TRUE(stands_on_its_ground(pilgrim))
            << "the quay tile is not standable";
        expect_no_script_errors(lv);
    }
    // Every false arm of the composite: no figure, no word.
    const struct
    {
        int watch, bread, delve;
    } denials[] = {
        {0, 1, 0},  // wages unpaid
        {1, 0, 0},  // bread unshared
        {1, 1, 1},  // the hoard counted
    };
    for (const auto& d : denials)
    {
        LoadedWestlandsLevel lv(26, 42);
        ASSERT_TRUE(lv.loaded);
        lv.world().campaign_vars.emplace_back("watch_paid", d.watch);
        lv.world().campaign_vars.emplace_back("sneak_bread", d.bread);
        lv.world().campaign_vars.emplace_back("delve_counted", d.delve);
        const int before = count_team_livings(lv.world(), 0);
        lv.world().tick();
        EXPECT_EQ(before, count_team_livings(lv.world(), 0))
            << d.watch << "/" << d.bread << "/" << d.delve;
        EXPECT_EQ(nullptr, find_named(lv.world(), "The Pilgrim"))
            << d.watch << "/" << d.bread << "/" << d.delve;
        EXPECT_FALSE(notified(lv.events, "A grey figure"))
            << d.watch << "/" << d.bread << "/" << d.delve;
        expect_no_script_errors(lv);
    }
}

// Every treasure of that family in level `level_id` of the mission.
int treasures_in(GameWorld& world, int family, int level_id)
{
    GameWorld* level = og::mission::level_by_id(world, level_id);
    EXPECT_NE(nullptr, level) << "no level " << level_id << " in the mission";
    if (level == nullptr)
        return 0;
    return static_cast<int>(std::count_if(
        level->fxlist.begin(), level->fxlist.end(), [family](const auto& uptr) {
            return uptr != nullptr && uptr->query_order() == Order::Treasure &&
                   uptr->family() == family;
        }));
}

// The merged scen15 hook runs both arms: allies AND drops together. It runs
// for the mission's entry level (the gate and courtyard, where the Watch
// musters and the company stands) and drops the provisions there too.
TEST_F(WestlandsFireSim, deeping_wall_merges_wages_and_provisions)
{
    LoadedWestlandsLevel lv(15, 42);
    ASSERT_TRUE(lv.loaded);
    lv.world().campaign_vars.emplace_back("watch_paid", 1);
    lv.world().campaign_vars.emplace_back("provisions", 2);
    const int before = count_team_livings(lv.world(), 0);
    const int rampart_sticks = treasures_in(lv.world(), FAMILY_DRUMSTICK, 1151);
    const int rampart_potions =
        treasures_in(lv.world(), FAMILY_MAGIC_POTION, 1151);
    lv.world().tick();
    EXPECT_EQ(before + 3, count_team_livings(lv.world(), 0));
    const walker* warden = find_named(lv.world(), "Wall-Warden");
    ASSERT_NE(nullptr, warden);
    EXPECT_EQ(15, level_id_of(*warden));
    EXPECT_EQ(1, treasures_at(lv.world(), FAMILY_DRUMSTICK, 15, 35, 14));
    EXPECT_EQ(1, treasures_at(lv.world(), FAMILY_DRUMSTICK, 15, 36, 14));
    EXPECT_EQ(0, treasures_at(lv.world(), FAMILY_DRUMSTICK, 15, 35, 15));
    EXPECT_EQ(1, treasures_at(lv.world(), FAMILY_MAGIC_POTION, 15, 36, 15));
    // Nothing of it lands on the rampart, the sleeping level above.
    EXPECT_EQ(rampart_sticks, treasures_in(lv.world(), FAMILY_DRUMSTICK, 1151));
    EXPECT_EQ(rampart_potions,
              treasures_in(lv.world(), FAMILY_MAGIC_POTION, 1151));
    expect_no_script_errors(lv);
}

// ---------------------------------------------------------------------------
// Sieges (lib/sieges.lua): a mission whose foes come to the company, by a
// siege or from generators that press it, wakes the levels they stand in
// from its entry level's on_load (scripts/sieges.lua; consequences.lua for
// 14 and 22, whose on_load drops provisions too).
// ---------------------------------------------------------------------------

// What the first two ticks of a mission did to one of its interior levels.
struct LevelStart
{
    bool found = false;           // the level is a level of the mission
    bool awake_at_load = true;
    bool awake = false;           // after the first tick
    std::uint32_t turns = 0;      // turns it took in the two ticks
    std::vector<int> foe_generators; // families of its live team-2 generators
    int foes = 0;                 // its live team-2 Livings at load
    int storey = -1;              // its place in the stack, from the bottom
    int entry_storey = -1;        // the entry level's place in that stack
};

// Loads `mission` on seed 42, as the game does (every campaign var unset),
// ticks it twice and reports on each of its interior levels, by number.
std::map<int, LevelStart> start_the_mission(int mission)
{
    std::map<int, LevelStart> start;
    LoadedWestlandsLevel lv(mission, 42);
    EXPECT_TRUE(lv.loaded) << "scen" << mission;
    std::map<int, int> storeys;  // level number -> its place in the stack
    const std::vector<og::mission::StackPlane> stack = og::mission::stack_of(lv.world());
    for (std::size_t i = 0; i < stack.size(); ++i)
        storeys[stack[i].level->id] = static_cast<int>(i);
    std::map<int, GameWorld*> levels;
    for (int i = 1; i < og::mission::level_count(lv.world()); ++i)
    {
        GameWorld* level = og::mission::level_at(lv.world(), i);
        levels[level->id] = level;
        LevelStart& at = start[level->id];
        at.found = true;
        at.awake_at_load = og::mission::is_awake(*level);
        at.storey = storeys.contains(level->id) ? storeys[level->id] : -1;
        at.entry_storey = storeys.contains(lv.world().id) ? storeys[lv.world().id] : -1;
        for (const auto& uptr : level->oblist)
        {
            const walker* ob = uptr.get();
            if (ob == nullptr || ob->dead() || ob->team_num() != 2)
                continue;
            if (ob->query_order() == Order::Generator)
                at.foe_generators.push_back(ob->family());
            else if (ob->query_order() == Order::Living)
                ++at.foes;
        }
    }
    lv.world().tick();
    for (const auto& [id, level] : levels)
        start[id].awake = og::mission::is_awake(*level);
    lv.world().tick();
    for (const auto& [id, level] : levels)
        start[id].turns = level->level_tick_count();
    expect_no_script_errors(lv);
    return start;
}

// The same, with the fire pack taken out first: the mission as the game
// loads it with no campaign pack at all.
std::map<int, LevelStart> start_the_mission_without_the_pack(int mission)
{
    og::script::unregister_pack_scripts(kFirePackId);
    og::script::unregister_pack_lib_modules(kFirePackId);
    return start_the_mission(mission);
}

// The interior levels of a started mission that hold a live team-2
// generator of `family`, by number.
std::set<int> levels_holding(const std::map<int, LevelStart>& start, int family)
{
    std::set<int> ids;
    for (const auto& [id, level] : start)
        if (std::ranges::count(level.foe_generators, family) > 0)
            ids.insert(id);
    return ids;
}

// The interior levels of a started mission that hold a live foe generator,
// of any family, by number.
std::set<int> levels_with_foe_generators(const std::map<int, LevelStart>& start)
{
    std::set<int> ids;
    for (const auto& [id, level] : start)
        if (!level.foe_generators.empty())
            ids.insert(id);
    return ids;
}

// The rule lib/sieges.lua keeps (docs/multi-level-design.md, section 13), read
// off the mission as it loaded rather than off the table's numbers: a mission
// wakes the levels that hold its attackers or its pacing generators
// (`sources`), and every level between them and its entry level, because a
// foe travels through awake levels only; every other interior level still
// sleeps after the first tick. A source left asleep (a generator moved to
// another storey, a storey added that renumbers the levels), a level on the
// way left asleep, or a level woken that is neither fails here.
void expect_awake_from_the_sources_to_the_entry(
    const std::map<int, LevelStart>& start, const std::set<int>& sources)
{
    ASSERT_FALSE(sources.empty());
    std::set<int> on_the_way;
    for (const int source : sources)
    {
        ASSERT_TRUE(start.contains(source)) << "level " << source;
        const LevelStart& from = start.at(source);
        ASSERT_GE(from.storey, 0) << "level " << source << " is in the stack";
        ASSERT_GE(from.entry_storey, 0) << "the entry level is in the stack";
        const int low = std::min(from.storey, from.entry_storey);
        const int high = std::max(from.storey, from.entry_storey);
        for (const auto& [id, level] : start)
            if (level.storey >= low && level.storey <= high)
                on_the_way.insert(id);
    }
    for (const auto& [id, level] : start)
        EXPECT_EQ(on_the_way.contains(id), level.awake)
            << "level " << id << " (storey " << level.storey << ", the entry level "
            << level.entry_storey << ") holds " << level.foe_generators.size()
            << " foe generator(s) and " << level.foes << " foe(s), and is "
            << (level.awake ? "awake" : "asleep") << " after the first tick";
}

// The Frozen Wall (7): "Hold the Wall through the night." The company stands
// on the wall top, the entry level; the Wild masses at the wall's foot (level
// 1071) and climbs through the galleries (1072) to it. The top's on_load
// wakes the foot and the galleries, so they wake at the end of the first tick
// and the Wild takes its first turn on the second. Without the pack the foot
// sleeps until one of the company goes down to it, and no foe there moves
// (the galleries wake on the first tick either way: two archers of the Watch
// stand in them). The Wild and its two generators stand at the foot, and the
// galleries lie between them and the top.
// Break: deleting sieges.lua's registration for 7, or a level number in the
// table that is no level of the mission (a script error, which is only
// logged).
TEST_F(WestlandsFireSim, the_frozen_wall_wakes_the_wild_at_the_walls_foot)
{
    auto with_pack = start_the_mission(7);
    ASSERT_TRUE(with_pack[1071].found && with_pack[1072].found);
    EXPECT_EQ(std::set<int>{1071}, levels_with_foe_generators(with_pack))
        << "the Wild's tent and bone pile stand at the wall's foot";
    std::set<int> attackers;
    for (const auto& [id, level] : with_pack)
        if (level.foes > 0)
            attackers.insert(id);
    EXPECT_EQ(std::set<int>{1071}, attackers) << "the Wild masses at the wall's foot";
    expect_awake_from_the_sources_to_the_entry(with_pack, attackers);
    EXPECT_FALSE(with_pack[1071].awake_at_load)
        << "the foot is an interior level, asleep until something wakes it";
    EXPECT_TRUE(with_pack[1071].awake) << "the top's on_load wakes the foot";
    EXPECT_TRUE(with_pack[1072].awake) << "and the galleries";
    EXPECT_EQ(1u, with_pack[1071].turns)
        << "the foot takes its first turn on the tick after its wake";

    auto bare = start_the_mission_without_the_pack(7);
    ASSERT_TRUE(bare[1071].found && bare[1072].found);
    EXPECT_FALSE(bare[1071].awake) << "nobody of the company stands at the foot";
    EXPECT_TRUE(bare[1072].awake) << "the Watch's archers wake the galleries";
    EXPECT_EQ(0u, bare[1071].turns) << "the Wild sleeps without the pack";
}

// Under the Mountain (6): the company enters the hall at the top of the
// descent; the deep den in the vault at the bottom (level 1061) sends its
// skeletons up the stairs for as long as it stands, and paces the descent.
// A foe travels through awake levels only, so the hall's on_load wakes the
// vault and the gallery between it and the hall (1062): both wake at the end
// of the first tick and take their first turn on the second. Without the
// pack the vault sleeps until the company reaches it.
// Break: deleting sieges.lua's registration for 6 (the vault stays asleep),
// leaving the gallery out of the table (the den's skeletons have no way up),
// or moving the den up into the gallery in the generator (the table wakes a
// vault with no generator).
TEST_F(WestlandsFireSim, under_the_mountain_wakes_the_deep_den)
{
    auto with_pack = start_the_mission(6);
    ASSERT_TRUE(with_pack[1061].found && with_pack[1062].found);
    ASSERT_EQ(2u, with_pack.size()) << "two interior levels: the gallery and the vault";
    EXPECT_EQ(std::set<int>{1061}, levels_holding(with_pack, FAMILY_BONES))
        << "the deep den stands in the vault";
    EXPECT_EQ(std::set<int>{1061}, levels_with_foe_generators(with_pack));
    expect_awake_from_the_sources_to_the_entry(with_pack, levels_with_foe_generators(with_pack));
    EXPECT_FALSE(with_pack[1061].awake_at_load)
        << "the vault is an interior level, asleep until something wakes it";
    EXPECT_TRUE(with_pack[1061].awake) << "the hall's on_load wakes the vault";
    EXPECT_EQ(1u, with_pack[1061].turns)
        << "the den takes its first turn on the tick after its wake";
    EXPECT_FALSE(with_pack[1062].awake_at_load);
    EXPECT_TRUE(with_pack[1062].awake)
        << "the gallery wakes with the vault: the den's way up to the hall";
    EXPECT_EQ(1u, with_pack[1062].turns);

    auto bare = start_the_mission_without_the_pack(6);
    ASSERT_TRUE(bare[1061].found && bare[1062].found);
    EXPECT_FALSE(bare[1061].awake) << "nobody of the company stands in the vault";
    EXPECT_EQ(0u, bare[1061].turns) << "the den sleeps without the pack";
    EXPECT_FALSE(bare[1062].awake);
    EXPECT_EQ(0u, bare[1062].turns);
}

// The Wizard's Vale (14): the company besieges the tower from the ring
// around it, the entry level; the tower musters mages on its first and
// second storeys (levels 1141 and 1142), and the answer thickens while the
// ring is broken. The ring's on_load wakes both storeys; the observatory on
// top (1143), where the traitor waits, sleeps until the company climbs to
// it. Without the pack both storeys sleep until the company climbs in.
// Break: registering provisions_drop alone for 14 in consequences.lua (the
// storeys stay asleep), listing the observatory in the table, or moving the
// second storey's generator to the first in the generator (the table wakes
// a storey with no generator).
TEST_F(WestlandsFireSim, the_wizards_vale_wakes_the_towers_mustering_storeys)
{
    auto with_pack = start_the_mission(14);
    ASSERT_TRUE(with_pack[1141].found && with_pack[1142].found &&
                with_pack[1143].found);
    EXPECT_EQ((std::set<int>{1141, 1142}),
              levels_holding(with_pack, FAMILY_TOWER))
        << "the tower's generators stand on its first and second storeys";
    expect_awake_from_the_sources_to_the_entry(with_pack,
                                               levels_with_foe_generators(with_pack));
    for (const int storey : {1141, 1142})
    {
        EXPECT_FALSE(with_pack[storey].awake_at_load) << "level " << storey;
        EXPECT_TRUE(with_pack[storey].awake)
            << "the ring's on_load wakes level " << storey;
        EXPECT_EQ(1u, with_pack[storey].turns) << "level " << storey;
    }
    EXPECT_FALSE(with_pack[1143].awake)
        << "the observatory waits for the climb: it musters nothing";

    auto bare = start_the_mission_without_the_pack(14);
    ASSERT_TRUE(bare[1141].found && bare[1142].found);
    for (const int storey : {1141, 1142})
    {
        EXPECT_FALSE(bare[storey].awake) << "level " << storey;
        EXPECT_EQ(0u, bare[storey].turns) << "level " << storey;
    }
}

// The Tower of the Moon (22): "The pale tower never sleeps." The squad stands
// on the road outside the court, the entry level; the tower's two alarms, on
// its first and second storeys (levels 1221 and 1222), muster mages while
// they stand and thicken the answer behind a slow squad. The court's on_load
// wakes both storeys; the moon-court on top (1223), where the Warden waits,
// sleeps until the squad climbs to it. Without the pack both alarms sleep
// until the squad climbs in.
// Break: registering provisions_drop alone for 22 in consequences.lua (the
// storeys stay asleep), or listing the moon-court in the table.
TEST_F(WestlandsFireSim, the_tower_of_the_moon_wakes_its_two_alarms)
{
    auto with_pack = start_the_mission(22);
    ASSERT_TRUE(with_pack[1221].found && with_pack[1222].found &&
                with_pack[1223].found);
    EXPECT_EQ((std::set<int>{1221, 1222}),
              levels_holding(with_pack, FAMILY_TOWER))
        << "the two alarms stand on the tower's first and second storeys";
    expect_awake_from_the_sources_to_the_entry(with_pack,
                                               levels_with_foe_generators(with_pack));
    for (const int storey : {1221, 1222})
    {
        EXPECT_FALSE(with_pack[storey].awake_at_load) << "level " << storey;
        EXPECT_TRUE(with_pack[storey].awake)
            << "the court's on_load wakes level " << storey;
        EXPECT_EQ(1u, with_pack[storey].turns) << "level " << storey;
    }
    EXPECT_FALSE(with_pack[1223].awake)
        << "the moon-court waits for the climb: it holds no alarm";

    auto bare = start_the_mission_without_the_pack(22);
    ASSERT_TRUE(bare[1221].found && bare[1222].found);
    for (const int storey : {1221, 1222})
    {
        EXPECT_FALSE(bare[storey].awake) << "level " << storey;
        EXPECT_EQ(0u, bare[storey].turns) << "level " << storey;
    }
}

}  // namespace
