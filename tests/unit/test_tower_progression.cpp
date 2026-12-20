/* Headless unit tests for TowerProgression (WP-5, spec §5.5).
 *
 * Covers the lifecycle: policy knobs (clamp_respawn_mode == 0, retry
 * suppression, D9 marks_level_completed == false, D10 persist_after_win),
 * dispatch through the game-mode switch, the networked-session veto,
 * fresh-run seed + prune + prefetch at GO (D8) — the prune taking every
 * floor's upper stories, by number when the entry level is torn or gone —
 * resume heal of a torn set of levels (never keeping an earlier run's upper
 * story), the ensure_level_available picker hook, advance_cursor
 * best/files/HOLD semantics (the last floor holds) and its §2.4
 * idempotence, on_run_ended cursor-reset + the ONE
 * field-merge save0 write (best retained; Gate/foreign-campaign no-ops),
 * and the popup/summary formatters for every shape.
 *
 * Mount hygiene (spec §1.10): every test that writes save0 runs under the
 * fixture, whose teardown remounts gladiator — SaveData::load
 * mounts the SAVED campaign, the classic --gtest_shuffle trap.
 */
#include <gtest/gtest.h>

#include <openglad/core/tower_constants.h>
#include <openglad/core/irandom.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/resources/game_mode.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/mapgen/tower_floor_gen.h>
#include <openglad/resources/save_data.h>

#include "westlands_sim_fixture.h"
#include "../test_save_state_guard.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

using og::mode::IProgression;
using og::mode::LevelOutcome;
using og::mode::ModePopup;
using og::mode::ProgressionKind;

const std::string kTowerId{og::kTowerCampaignId};

class SeedSequence final : public IRandom
{
public:
    std::uint32_t next(std::uint32_t max_exclusive) override
    {
        bounds.push_back(max_exclusive);
        const std::uint32_t value = values[index++ % values.size()];
        return max_exclusive == 0 ? 0 : value % max_exclusive;
    }

    std::vector<std::uint32_t> bounds;
    std::array<std::uint32_t, 2> values{0x1234u, 0xABCDu};
    std::size_t index = 0;
};

class ScopedSessionRandom
{
public:
    explicit ScopedSessionRandom(IRandom* replacement)
        : slot_(current_game->session_rng_ref), previous_(*slot_)
    {
        *slot_ = replacement;
    }

    ~ScopedSessionRandom() { *slot_ = previous_; }

private:
    IRandom** slot_;
    IRandom* previous_;
};

// Every floor a test may leave, the levels of the upper stories included
// even when their floor's entry level is gone.
void prune_all_floors()
{
    for (int floor = 1; floor <= 60; ++floor)
    {
        (void)og::data::delete_tower_floor_files(og::kTowerGateLevel + floor);
        (void)og::tower::delete_upper_storey_files(floor);
    }
}

class TowerProgressionTest : public ::testing::Test
{
protected:
    // §1.10: SaveData::load mounts the saved campaign; heal the mount
    // for whatever test runs next in the shuffle.
    og::test::ScopedCampaignMountState mount_restore_;

    void SetUp() override
    {
        restore_default_campaigns();
        prune_all_floors();
        std::error_code ec;
        fs::remove(fs::path(get_user_path()) / "save" / "save0.gtl", ec);
        ASSERT_EQ(CampaignPackageIoError::None,
                  mount_campaign_package_with_error("gladiator"));
    }

    void TearDown() override
    {
        prune_all_floors();
        std::error_code ec;
        fs::remove(fs::path(get_user_path()) / "save" / "save0.gtl", ec);
    }

    static IProgression& tower() { return og::mode::tower_progression(); }

    // SaveData is non-copyable/non-movable (owning team_list) — initialize
    // the caller's instance in place.
    static void init_tower_save(SaveData& save, short scen_num,
                                std::uint32_t seed, short best = 0)
    {
        save.current_campaign = kTowerId;
        save.scen_num = scen_num;
        save.tower_run_seed = seed;
        save.tower_best_floor = best;
    }
};

// --- Policy knobs + dispatch. --------------------------------------------------

TEST_F(TowerProgressionTest, policy_knobs)
{
    IProgression& t = tower();
    EXPECT_EQ(ProgressionKind::Tower, t.kind());
    EXPECT_FALSE(t.marks_level_completed()) << "D9: tower never marks levels";
    EXPECT_TRUE(t.persist_after_win()) << "D10: checkpointed climb";
    EXPECT_TRUE(t.suppress_retry());
    for (short requested = 0; requested <= 2; ++requested)
        EXPECT_EQ(0, t.clamp_respawn_mode(requested))
            << "D3: respawns clamped OFF in tower";
}

TEST_F(TowerProgressionTest, dispatch_switch_returns_tower_instance)
{
    IProgression& via_switch =
        og::mode::progression_for_kind(ProgressionKind::Tower);
    EXPECT_EQ(&tower(), &via_switch);
    EXPECT_EQ(ProgressionKind::Tower, via_switch.kind());
    // Classic stays classic.
    EXPECT_EQ(&og::mode::classic_progression(),
              &og::mode::progression_for_kind(ProgressionKind::Classic));
}

// --- prepare_launch. -------------------------------------------------------------

TEST_F(TowerProgressionTest, networked_session_is_vetoed)
{
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 0);
    EXPECT_FALSE(tower().prepare_launch(save, /*networked_session=*/true))
        << "TOWER CLIMB is local-only (the prepare_launch backstop)";
}

TEST_F(TowerProgressionTest, fresh_run_draws_seed_prunes_and_prefetches)
{
    // Stale floors from a previous run: 1 and 2 on disk.
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(777u, 1).written);
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(777u, 2).written);
    ASSERT_TRUE(
        og::data::tower_floor_files_exist(og::kTowerFirstFloorLevel + 1));

    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 777u);
    SeedSequence seed_draws;
    ScopedSessionRandom scripted_seed(&seed_draws);
    ASSERT_TRUE(tower().prepare_launch(save, /*networked_session=*/false));

    // Floor 1 regenerated (prefetch — the Gate's exit prompt reads its
    // title), floor 2 pruned and NOT regenerated.
    EXPECT_TRUE(og::data::tower_floor_files_exist(og::kTowerFirstFloorLevel));
    EXPECT_FALSE(
        og::data::tower_floor_files_exist(og::kTowerFirstFloorLevel + 1));
    EXPECT_EQ(og::kTowerGateLevel, save.scen_num)
        << "prepare_launch never moves the cursor";
    EXPECT_EQ(0x1234ABCDu, save.tower_run_seed)
        << "the first session draw is the high half, then the low half";
    std::vector<std::uint32_t> seed_bounds;
    for (const std::uint32_t bound : seed_draws.bounds)
    {
        if (bound == 0x10000u)
            seed_bounds.push_back(bound);
    }
    EXPECT_EQ((std::vector<std::uint32_t>{0x10000u, 0x10000u}), seed_bounds)
        << "exactly the two run-seed halves use the 16-bit bound";
}

TEST_F(TowerProgressionTest, resume_heals_current_and_prefetches_next)
{
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel + 3, 555u);
    ASSERT_FALSE(og::data::tower_floor_files_exist(save.scen_num));

    ASSERT_TRUE(tower().prepare_launch(save, /*networked_session=*/false));
    EXPECT_TRUE(og::data::tower_floor_files_exist(og::kTowerGateLevel + 3));
    EXPECT_TRUE(og::data::tower_floor_files_exist(og::kTowerGateLevel + 4));
    EXPECT_EQ(555u, save.tower_run_seed) << "resume keeps the run seed";
    EXPECT_EQ(og::kTowerGateLevel + 3, save.scen_num);
}

TEST_F(TowerProgressionTest, heal_regenerates_byte_identical_floor)
{
    // The heal path must reproduce the exact bytes a fresh generation
    // yields — (seed, N) is the whole identity (§5.4).
    const int id = og::kTowerGateLevel + 3;
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(555u, 3).written);
    std::vector<char> direct;
    {
        std::ifstream in(fs::path(get_user_path()) / "scen" /
                             std::format("scen{}.fss", id),
                         std::ios::binary);
        direct.assign((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    }
    prune_all_floors();

    SaveData save;
    init_tower_save(save, static_cast<short>(id), 555u);
    tower().ensure_level_available(save);
    ASSERT_TRUE(og::data::tower_floor_files_exist(id));
    std::vector<char> healed;
    {
        std::ifstream in(fs::path(get_user_path()) / "scen" /
                             std::format("scen{}.fss", id),
                         std::ios::binary);
        healed.assign((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    }
    EXPECT_EQ(direct, healed);
    // The picker-preview hook heals ONLY the current floor.
    EXPECT_FALSE(og::data::tower_floor_files_exist(id + 1));
}

// At the Gate the picker-preview hook is a NO-OP: the Gate ships inside the
// mounted tower.glad, and a user-dir scen700.fss / scen0700*.png would
// shadow it and freeze the run (the D7 rule TowerPackage's member-list test
// guards from the package side). SetUp's prune starts at 701, so prune 700
// here too — the oracle must be the hook's own doing.
TEST_F(TowerProgressionTest, ensure_level_available_writes_nothing_at_the_gate)
{
    (void)og::data::delete_tower_floor_files(og::kTowerGateLevel);
    ASSERT_FALSE(og::data::tower_floor_files_exist(og::kTowerGateLevel));

    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 555u);
    tower().ensure_level_available(save); // the Gate ships in the .glad

    EXPECT_FALSE(og::data::tower_floor_files_exist(og::kTowerGateLevel))
        << "the Gate must never be shadowed by a generated floor 0";
    EXPECT_FALSE(fs::exists(fs::path(get_user_path()) / "scen" /
                            std::format("scen{}.fss", og::kTowerGateLevel)))
        << "no scen700.fss may appear in the user dir";
    EXPECT_FALSE(og::data::tower_floor_files_exist(og::kTowerFirstFloorLevel))
        << "and no floor 1 is provisioned by the preview hook either";

    (void)og::data::delete_tower_floor_files(og::kTowerGateLevel);
}

// --- Provisioning-failure surfacing (RC-4): failed writes veto the GO. ------

TEST_F(TowerProgressionTest, fresh_run_vetoes_go_when_floor1_provisioning_fails)
{
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 0u);

    // Force every floor write to fail: a regular FILE squats on the user
    // scen/ directory, so create_dir refuses (the advance-hold test's trick).
    const fs::path scen_dir = fs::path(get_user_path()) / "scen";
    std::error_code ec;
    fs::remove_all(scen_dir, ec);
    {
        std::ofstream blocker(scen_dir);
        blocker << "squatter";
    }

    EXPECT_FALSE(tower().prepare_launch(save, /*networked_session=*/false))
        << "a fresh run whose floor 1 cannot be written must veto the GO — "
           "otherwise the Gate win holds the cursor and the player replays "
           "the Gate believing it's Floor 1";
    EXPECT_EQ(og::kTowerGateLevel, save.scen_num);

    fs::remove(scen_dir, ec); // heal the squatter for the next test
}

TEST_F(TowerProgressionTest, resume_vetoes_go_when_current_floor_is_unhealable)
{
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel + 3, 555u);
    ASSERT_FALSE(og::data::tower_floor_files_exist(save.scen_num));

    const fs::path scen_dir = fs::path(get_user_path()) / "scen";
    std::error_code ec;
    fs::remove_all(scen_dir, ec);
    {
        std::ofstream blocker(scen_dir);
        blocker << "squatter";
    }

    EXPECT_FALSE(tower().prepare_launch(save, /*networked_session=*/false))
        << "an unhealable CURRENT floor leaves nothing to load: veto";

    fs::remove(scen_dir, ec);
}

TEST_F(TowerProgressionTest, resume_survives_prefetch_failure_and_advance_holds)
{
    // Only the NEXT floor's fss is blocked (a directory squats on its path):
    // the current floor heals fine, so the GO proceeds — the prefetch
    // failure logs and advance_cursor retries (and holds) at the floor win.
    constexpr std::uint32_t kSeed = 555u;
    const int current_id = og::kTowerGateLevel + 3;
    const int next_id = current_id + 1;
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(kSeed, 3).written);

    const fs::path next_fss = fs::path(get_user_path()) / "scen" /
                              std::format("scen{}.fss", next_id);
    std::error_code ec;
    fs::create_directories(next_fss, ec); // fopen("wb") on a dir fails

    SaveData save;
    init_tower_save(save, static_cast<short>(current_id), kSeed, /*best=*/3);
    EXPECT_TRUE(tower().prepare_launch(save, /*networked_session=*/false))
        << "a failed NEXT-floor prefetch must not veto a playable resume";
    EXPECT_FALSE(og::data::tower_floor_files_exist(next_id));

    GameWorld world(0);
    world.id = current_id;
    EXPECT_EQ(save.scen_num,
              tower().advance_cursor(save, world,
                                     static_cast<short>(next_id)))
        << "advance retries the provisioning and HOLDS when it still fails";
    EXPECT_EQ(4, save.tower_best_floor) << "the floor was still REACHED";

    fs::remove(next_fss, ec);
}

// --- Torn-set integrity (RC-3): files_exist sees every level of the floor. ----

TEST_F(TowerProgressionTest, torn_storey_set_reads_absent_and_heals)
{
    // The Bailey's boss floor (5) always has two stories: the upper one is
    // the interior level storey_level(5, 1), linked from the entry level.
    constexpr std::uint32_t kSeed = 4242u;
    constexpr int kFloor = 5;
    const int entry = og::kTowerGateLevel + kFloor;
    const int upper = og::tower::storey_level(kFloor, 1);
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(kSeed, kFloor).written);

    const fs::path user(get_user_path());
    const fs::path entry_fss = user / "scen" / std::format("scen{}.fss", entry);
    const fs::path upper_fss = user / "scen" / std::format("scen{}.fss", upper);
    const fs::path upper_grid =
        user / "pix" / (og::data::level_grid_name(upper) + ".png");
    const auto read_bytes = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<char>((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
    };
    const std::vector<char> entry_before = read_bytes(entry_fss);
    const std::vector<char> upper_before = read_bytes(upper_fss);
    const std::vector<char> grid_before = read_bytes(upper_grid);
    ASSERT_FALSE(entry_before.empty());
    ASSERT_FALSE(upper_before.empty()) << "the boss floor's upper story";
    ASSERT_FALSE(grid_before.empty());
    ASSERT_TRUE(og::data::tower_floor_files_exist(entry));

    SaveData save;
    init_tower_save(save, static_cast<short>(entry), kSeed);
    const auto heal = [&] {
        tower().ensure_level_available(save);
        ASSERT_TRUE(og::data::tower_floor_files_exist(entry));
        EXPECT_EQ(entry_before, read_bytes(entry_fss));
        EXPECT_EQ(upper_before, read_bytes(upper_fss));
        EXPECT_EQ(grid_before, read_bytes(upper_grid));
    };

    // The upper story's grid missing: absent, and the loader hard-fails
    // instead of shipping a void story.
    std::error_code ec;
    fs::remove(upper_grid, ec);
    EXPECT_FALSE(og::data::tower_floor_files_exist(entry))
        << "a level of the floor without its grid must read as a torn set";
    {
        westlands_fixture::LoadedWestlandsLevel torn(entry, kSeed);
        EXPECT_FALSE(torn.loaded)
            << "the loader must hard-fail on a level without its grid";
    }

    // Heal regenerates the exact bytes of every level from (seed, N).
    heal();
    {
        westlands_fixture::LoadedWestlandsLevel healed(entry, kSeed);
        ASSERT_TRUE(healed.loaded) << "the healed set must load again";
        EXPECT_EQ(2, og::mission::level_count(healed.world()));
    }

    // The upper story's level file missing: absent, then healed.
    fs::remove(upper_fss, ec);
    EXPECT_FALSE(og::data::tower_floor_files_exist(entry))
        << "a missing level of the floor must read as torn";
    heal();

    // Zero-byte upper grid (the interrupted-IDBFS shape): absent again.
    {
        std::ofstream truncate(upper_grid, std::ios::binary | std::ios::trunc);
    }
    EXPECT_FALSE(og::data::tower_floor_files_exist(entry))
        << "a zero-byte grid must read as torn";
    heal();

    // A truncated level file, the upper story's or the entry level's (its
    // links unreadable): absent, then healed.
    for (const auto& [path, before] :
         {std::pair{upper_fss, upper_before}, std::pair{entry_fss, entry_before}})
    {
        SCOPED_TRACE(path.filename().string());
        {
            std::ofstream truncate(path, std::ios::binary | std::ios::trunc);
            truncate.write(before.data(),
                           static_cast<std::streamsize>(before.size() / 2));
        }
        EXPECT_FALSE(og::data::tower_floor_files_exist(entry))
            << "a truncated level file must read as torn";
        heal();
    }
}

// A fresh run's prune takes each stale floor whole: the levels of its upper
// stories go with its entry level.
TEST_F(TowerProgressionTest, fresh_run_prune_takes_the_upper_stories_of_every_floor)
{
    // Floors 1-5 of a previous run; 5, the Bailey's boss floor, has two
    // stories.
    for (int f = 1; f <= 5; ++f)
        ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(777u, f).written);
    const int upper = og::tower::storey_level(5, 1);
    const fs::path user(get_user_path());
    const fs::path upper_fss = user / "scen" / std::format("scen{}.fss", upper);
    const fs::path upper_grid =
        user / "pix" / (og::data::level_grid_name(upper) + ".png");
    ASSERT_TRUE(fs::exists(upper_fss)) << "the boss floor's upper story";
    ASSERT_TRUE(fs::exists(upper_grid));

    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 777u);
    SeedSequence seed_draws;
    ScopedSessionRandom scripted_seed(&seed_draws);
    ASSERT_TRUE(tower().prepare_launch(save, /*networked_session=*/false));

    EXPECT_FALSE(fs::exists(upper_fss))
        << "the prune must take the upper story's level file with floor 5";
    EXPECT_FALSE(fs::exists(upper_grid));
    for (int f = 2; f <= 5; ++f)
        EXPECT_FALSE(og::data::tower_floor_files_exist(og::kTowerGateLevel + f))
            << "floor " << f;
}

// An entry level that is torn or gone names no level above it, so the prune
// finds a floor's upper stories by their numbers too, and the floors past
// that one still go.
TEST_F(TowerProgressionTest,
       fresh_run_prune_takes_the_upper_stories_of_a_floor_whose_entry_level_is_torn_or_gone)
{
    const fs::path user(get_user_path());
    const auto fss_of = [&user](int level) {
        return user / "scen" / std::format("scen{}.fss", level);
    };
    const auto grid_of = [&user](int level) {
        return user / "pix" / (og::data::level_grid_name(level) + ".png");
    };
    const int entry = og::kTowerGateLevel + 5;
    const int upper = og::tower::storey_level(5, 1);
    const int past = og::kTowerGateLevel + 6;

    for (const bool entry_gone : {false, true})
    {
        SCOPED_TRACE(entry_gone ? "the entry level is gone"
                                : "the entry level is truncated");
        prune_all_floors();
        // Floors 1-6 of a previous run; 5, the Bailey's boss floor, has two
        // stories.
        for (int f = 1; f <= 6; ++f)
            ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(777u, f).written);
        ASSERT_TRUE(fs::exists(fss_of(upper))) << "the boss floor's upper story";
        ASSERT_TRUE(fs::exists(grid_of(upper)));
        ASSERT_TRUE(fs::exists(fss_of(past)));

        std::error_code ec;
        if (entry_gone)
        {
            // Every file of the entry level: its level file, its grid and
            // its decor plane.
            fs::remove(fss_of(entry), ec);
            const std::string grid = og::data::level_grid_name(entry);
            std::vector<fs::path> planes;
            for (const auto& file : fs::directory_iterator(user / "pix", ec))
                if (file.path().filename().string().rfind(grid, 0) == 0)
                    planes.push_back(file.path());
            ASSERT_FALSE(planes.empty());
            for (const fs::path& plane : planes)
                fs::remove(plane, ec);
        }
        else
        {
            std::ifstream in(fss_of(entry), std::ios::binary);
            const std::vector<char> whole((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
            in.close();
            std::ofstream truncate(fss_of(entry), std::ios::binary | std::ios::trunc);
            truncate.write(whole.data(),
                           static_cast<std::streamsize>(whole.size() / 2));
        }
        ASSERT_FALSE(og::data::tower_floor_files_exist(entry));

        SaveData save;
        init_tower_save(save, og::kTowerGateLevel, 777u);
        SeedSequence seed_draws;
        ScopedSessionRandom scripted_seed(&seed_draws);
        ASSERT_TRUE(tower().prepare_launch(save, /*networked_session=*/false));

        EXPECT_FALSE(fs::exists(fss_of(upper)))
            << "the prune must take the upper story's level file by its number";
        EXPECT_FALSE(fs::exists(grid_of(upper)));
        EXPECT_FALSE(fs::exists(fss_of(entry)));
        EXPECT_FALSE(fs::exists(grid_of(entry)));
        EXPECT_FALSE(fs::exists(fss_of(past)))
            << "the floor past the torn one is pruned too";
        EXPECT_FALSE(fs::exists(grid_of(past)));
    }
}

#if !defined(_WIN32)
// A floor is written only after the levels numbered as its upper stories are
// removed, so the new entry level never links to a story an earlier run left.
// Here an earlier run's floor 5 is on disk, its entry level torn and its
// upper story's level file not writable (it can still be removed). Without
// the removal the heal would write the new entry level, fail on the upper
// story and leave the new entry linked to the old story: a whole floor to the
// presence check, never generated again.
TEST_F(TowerProgressionTest, a_heal_never_keeps_an_upper_story_an_earlier_run_left)
{
    ASSERT_NE(0u, ::geteuid())
        << "run the tests as a non-root user (CI's ubuntu-latest is non-root)";
    constexpr int kFloor = 5;
    const int entry = og::kTowerGateLevel + kFloor;
    const int upper = og::tower::storey_level(kFloor, 1);
    const fs::path user(get_user_path());
    const fs::path entry_fss = user / "scen" / std::format("scen{}.fss", entry);
    const fs::path upper_fss = user / "scen" / std::format("scen{}.fss", upper);
    const auto read_bytes = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<char>((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
    };

    // Floor 5 as the new run (seed 999) builds it.
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(999u, kFloor).written);
    const std::vector<char> entry_new = read_bytes(entry_fss);
    const std::vector<char> upper_new = read_bytes(upper_fss);
    ASSERT_FALSE(upper_new.empty()) << "the boss floor's upper story";
    prune_all_floors();

    // Floor 5 as an earlier run (seed 4242) left it: entry level torn, upper
    // story read-only.
    ASSERT_TRUE(og::tower::generate_tower_floor_to_user_dir(4242u, kFloor).written);
    const std::vector<char> entry_old = read_bytes(entry_fss);
    ASSERT_NE(upper_new, read_bytes(upper_fss)) << "the two runs' stories differ";
    {
        std::ofstream truncate(entry_fss, std::ios::binary | std::ios::trunc);
        truncate.write(entry_old.data(),
                       static_cast<std::streamsize>(entry_old.size() / 2));
    }
    std::error_code ec;
    fs::permissions(upper_fss, fs::perms::owner_read, fs::perm_options::replace, ec);
    ASSERT_FALSE(ec) << ec.message();
    ASSERT_FALSE(og::data::tower_floor_files_exist(entry));

    SaveData save;
    init_tower_save(save, static_cast<short>(entry), 999u);
    tower().ensure_level_available(save);

    EXPECT_TRUE(og::data::tower_floor_files_exist(entry));
    EXPECT_EQ(entry_new, read_bytes(entry_fss));
    EXPECT_EQ(upper_new, read_bytes(upper_fss))
        << "the new run's floor 5 must not keep the earlier run's upper story";
}
#endif

// --- advance_cursor. ---------------------------------------------------------------

TEST_F(TowerProgressionTest, advance_records_best_provisions_and_is_idempotent)
{
    GameWorld world(0);
    world.id = og::kTowerGateLevel + 1;
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel + 1, 555u, /*best=*/1);

    const short next = static_cast<short>(og::kTowerGateLevel + 2);
    EXPECT_EQ(next, tower().advance_cursor(save, world, next));
    EXPECT_EQ(2, save.tower_best_floor)
        << "floors climbed = highest floor REACHED";
    EXPECT_TRUE(og::data::tower_floor_files_exist(next));

    // §2.4 idempotence: both local finalize sites fold the same SaveData.
    EXPECT_EQ(next, tower().advance_cursor(save, world, next));
    EXPECT_EQ(2, save.tower_best_floor);

    // A lifetime best from a deeper run is never lowered.
    save.tower_best_floor = 9;
    EXPECT_EQ(next, tower().advance_cursor(save, world, next));
    EXPECT_EQ(9, save.tower_best_floor);
}

TEST_F(TowerProgressionTest, advance_passes_through_non_floor_destinations)
{
    GameWorld world(0);
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel, 555u);
    EXPECT_EQ(5, tower().advance_cursor(save, world, 5));
    EXPECT_EQ(0, save.tower_best_floor);
}

TEST_F(TowerProgressionTest, advance_holds_cursor_when_write_fails)
{
    GameWorld world(0);
    SaveData save;
    init_tower_save(save, og::kTowerGateLevel + 4, 555u);

    // Force every floor write to fail: a regular FILE squats on the user
    // scen/ directory, so create_dir refuses.
    const fs::path scen_dir = fs::path(get_user_path()) / "scen";
    std::error_code ec;
    fs::remove_all(scen_dir, ec);
    {
        std::ofstream blocker(scen_dir);
        blocker << "squatter";
    }

    const short next = static_cast<short>(og::kTowerGateLevel + 5);
    EXPECT_EQ(save.scen_num, tower().advance_cursor(save, world, next))
        << "HOLD: replay the floor instead of wrapping the campaign";
    EXPECT_EQ(5, save.tower_best_floor)
        << "the floor was REACHED even though provisioning failed (§5.5)";

    fs::remove(scen_dir, ec); // heal the squatter for the next test
}

// The tower ends at its last floor: the floor above it is never written (its
// level numbers would run into the interior levels' and then into the band
// reserved for imported levels), so the win on the last floor holds the
// cursor there.
TEST_F(TowerProgressionTest, the_win_on_the_last_floor_holds_the_cursor)
{
    constexpr int kLast = og::tower::kTowerLastFloor;
    const short last_id = static_cast<short>(og::kTowerGateLevel + kLast);
    const short above_id = static_cast<short>(last_id + 1);
    const fs::path user(get_user_path());
    const auto files_of = [&user](int floor) {
        std::vector<fs::path> paths;
        for (const int level : {og::kTowerGateLevel + floor,
                                og::tower::storey_level(floor, 1),
                                og::tower::storey_level(floor, 2)})
        {
            paths.push_back(user / "scen" / std::format("scen{}.fss", level));
            paths.push_back(user / "pix" / (og::data::level_grid_name(level) + ".png"));
        }
        return paths;
    };

    GameWorld world(0);
    world.id = last_id;
    SaveData save;
    init_tower_save(save, last_id, 555u, /*best=*/static_cast<short>(kLast));
    EXPECT_EQ(last_id, tower().advance_cursor(save, world, above_id))
        << "nothing lies above the last floor: replay it";
    for (const fs::path& path : files_of(kLast + 1))
        EXPECT_FALSE(fs::exists(path)) << path;

    // The paired control: the last floor itself is written and the cursor
    // moves onto it.
    world.id = last_id - 1;
    init_tower_save(save, static_cast<short>(last_id - 1), 555u,
                    /*best=*/static_cast<short>(kLast - 1));
    EXPECT_EQ(last_id, tower().advance_cursor(save, world, last_id));
    EXPECT_TRUE(og::data::tower_floor_files_exist(last_id));
    EXPECT_TRUE(fs::exists(user / "scen" / "scen9999.fss"));

    // The fixture's prune stops at floor 60.
    (void)og::data::delete_tower_floor_files(last_id);
    (void)og::tower::delete_upper_storey_files(kLast);
}

// --- on_run_ended (D10). --------------------------------------------------------------

TEST_F(TowerProgressionTest, run_end_resets_cursor_with_one_field_merge_write)
{
    // Disk checkpoint: the last floor-win autosave, mid-run at floor 5.
    {
        SaveData disk;
        init_tower_save(disk, og::kTowerGateLevel + 5, 999u, /*best=*/5);
        ASSERT_TRUE(disk.save("save0"));
    }
    // Live session died on floor 7 (a deeper climb than the disk best).
    SaveData live;
    init_tower_save(live, og::kTowerGateLevel + 7, 999u, /*best=*/7);
    GameWorld world(0);
    world.id = og::kTowerGateLevel + 7;
    LevelOutcome outcome;
    outcome.ending = 1;
    outcome.next_level = -1;

    tower().on_run_ended(live, world, outcome);

    EXPECT_EQ(og::kTowerGateLevel, live.scen_num);
    EXPECT_EQ(7, live.tower_best_floor);

    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    EXPECT_EQ(og::kTowerGateLevel, reloaded.scen_num)
        << "relaunch must NOT resume the death floor";
    EXPECT_EQ(og::kTowerGateLevel,
              reloaded.current_levels[kTowerId]);
    EXPECT_EQ(7, reloaded.tower_best_floor) << "best retained (max of both)";
    EXPECT_EQ(999u, reloaded.tower_run_seed) << "seed kept (shareable)";
}

TEST_F(TowerProgressionTest, run_end_keeps_deeper_disk_best)
{
    {
        SaveData disk;
        init_tower_save(disk, og::kTowerGateLevel + 3, 999u, /*best=*/12);
        ASSERT_TRUE(disk.save("save0"));
    }
    SaveData live;
    init_tower_save(live, og::kTowerGateLevel + 3, 999u, /*best=*/3);
    GameWorld world(0);
    world.id = og::kTowerGateLevel + 3;
    LevelOutcome outcome;
    outcome.ending = 1;

    tower().on_run_ended(live, world, outcome);
    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    EXPECT_EQ(12, reloaded.tower_best_floor);
    EXPECT_EQ(12, live.tower_best_floor)
        << "the live save mirrors the merged best";
}

// A run-end loss with no readable checkpoint (SetUp removed save0) still
// writes the reset live save, so a relaunch starts at the Gate with the
// best floor kept. Paired control: the checkpoint-present shape is
// run_end_resets_cursor_with_one_field_merge_write above.
TEST_F(TowerProgressionTest, run_end_without_a_checkpoint_writes_the_reset_live_save)
{
    SaveData probe;
    ASSERT_FALSE(probe.load("save0")) << "precondition: no checkpoint on disk";

    SaveData live;
    init_tower_save(live, og::kTowerGateLevel + 4, 777u, /*best=*/4);
    GameWorld world(0);
    world.id = og::kTowerGateLevel + 4;
    LevelOutcome outcome;
    outcome.ending = 1;
    outcome.next_level = -1;

    tower().on_run_ended(live, world, outcome);

    EXPECT_EQ(og::kTowerGateLevel, live.scen_num);
    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"))
        << "the reset live save must be written when no checkpoint exists";
    EXPECT_EQ(og::kTowerGateLevel, reloaded.scen_num)
        << "relaunch must start at the Gate, not the death floor";
    EXPECT_EQ(og::kTowerGateLevel, reloaded.current_levels[kTowerId]);
    EXPECT_EQ(4, reloaded.tower_best_floor) << "best retained";
    EXPECT_EQ(777u, reloaded.tower_run_seed);
}

TEST_F(TowerProgressionTest, run_end_is_a_noop_at_the_gate_and_off_campaign)
{
    {
        SaveData disk;
        init_tower_save(disk, og::kTowerGateLevel + 5, 999u, /*best=*/5);
        ASSERT_TRUE(disk.save("save0"));
    }
    GameWorld world(0);
    world.id = og::kTowerGateLevel;
    LevelOutcome outcome;
    outcome.ending = 1;

    // Gate loss/withdraw: nothing ends.
    SaveData at_gate;
    init_tower_save(at_gate, og::kTowerGateLevel, 999u);
    tower().on_run_ended(at_gate, world, outcome);
    EXPECT_EQ(og::kTowerGateLevel, at_gate.scen_num);

    // Foreign campaign mounted mid-classic: nothing ends either.
    SaveData classic;
    classic.current_campaign = "gladiator";
    classic.scen_num = 705; // numerically a floor id, but not our campaign
    tower().on_run_ended(classic, world, outcome);
    EXPECT_EQ(705, classic.scen_num);

    SaveData reloaded;
    ASSERT_TRUE(reloaded.load("save0"));
    EXPECT_EQ(og::kTowerGateLevel + 5, reloaded.scen_num)
        << "no-op shapes must not touch the disk checkpoint";
}

// --- Popups, summaries, formatters (§5.5/§5.7). ---------------------------------

TEST(TowerPopups, all_shapes)
{
    IProgression& t = og::mode::tower_progression();
    SaveData save;
    save.current_campaign = kTowerId;
    save.tower_best_floor = 9;
    save.tower_run_seed = 0xDEADBEEFu;
    GameWorld world(0);
    LevelOutcome outcome;

    // Floor win. The popup reads the POST-advance cursor (the win fold runs
    // advance_cursor before the results dispatch), so a normal win sees the
    // cursor one past the conquered floor.
    world.id = og::kTowerGateLevel + 23;
    save.scen_num = static_cast<short>(og::kTowerGateLevel + 24);
    outcome.ending = 0;
    auto popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("FLOOR CLEARED", popup->title);
    EXPECT_NE(std::string::npos, popup->body.find("Floor 23 conquered."));
    EXPECT_NE(std::string::npos, popup->body.find("Floor 24 awaits."));

    // Gate win.
    world.id = og::kTowerGateLevel;
    save.scen_num = static_cast<short>(og::kTowerFirstFloorLevel);
    popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("THE TOWER OPENS", popup->title);
    EXPECT_EQ("Floor 1 awaits.", popup->body);

    // Team wipe / timeout: the shareable-seed shape.
    world.id = og::kTowerGateLevel + 5;
    outcome.ending = 1;
    outcome.withdrawn = false;
    popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("THE TOWER CLAIMS YOU", popup->title);
    EXPECT_NE(std::string::npos, popup->body.find("You fell on Floor 5."));
    EXPECT_NE(std::string::npos, popup->body.find("Best climb: 9."));
    EXPECT_NE(std::string::npos, popup->body.find("Seed DEADBEEF"));

    // Withdraw / quit-mission mid-run.
    outcome.withdrawn = true;
    popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("THE CLIMB ABANDONED", popup->title);
    EXPECT_NE(std::string::npos,
              popup->body.find("You left the Tower on Floor 5."));
    EXPECT_EQ(std::string::npos, popup->body.find("Seed"))
        << "the abandon shape carries no seed line";

    // Gate loss: the generic popups suffice.
    world.id = og::kTowerGateLevel;
    outcome.withdrawn = false;
    EXPECT_FALSE(t.ending_popup(save, world, outcome).has_value());
}

TEST(TowerPopups, held_cursor_win_never_claims_the_next_floor)
{
    // RC-4: when advance_cursor HELD (destination provisioning failed), the
    // post-advance cursor still sits on the conquered floor — the popup must
    // say the floor stands again, never "Floor N awaits".
    IProgression& t = og::mode::tower_progression();
    SaveData save;
    save.current_campaign = kTowerId;
    GameWorld world(0);
    LevelOutcome outcome;
    outcome.ending = 0;

    // Held at a floor win.
    world.id = og::kTowerGateLevel + 5;
    save.scen_num = static_cast<short>(og::kTowerGateLevel + 5);
    auto popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("FLOOR CLEARED", popup->title);
    EXPECT_EQ(
        "Floor 5 conquered.\nThe stair could not be raised -\n"
        "Floor 5 stands again.",
        popup->body);

    // Held at the Gate win.
    world.id = og::kTowerGateLevel;
    save.scen_num = static_cast<short>(og::kTowerGateLevel);
    popup = t.ending_popup(save, world, outcome);
    ASSERT_TRUE(popup.has_value());
    EXPECT_EQ("THE TOWER OPENS", popup->title);
    EXPECT_EQ("The stair could not be raised.\nThe Gate stands again.",
              popup->body);
}

TEST(TowerPopups, summary_lines_word_a_win_and_a_loss_apart)
{
    IProgression& t = og::mode::tower_progression();
    SaveData save;
    save.tower_best_floor = 9;
    GameWorld world(0);

    world.id = og::kTowerGateLevel + 2;
    const std::vector<std::string> win =
        t.results_summary_lines(save, world, /*ending=*/0);
    ASSERT_EQ(1u, win.size());
    EXPECT_EQ("Floor 2 conquered - best 9", win[0])
        << "a won floor keeps the conquered wording";

    // B29: any non-win ending (team wipe 1, protect-fail 4) names the fall,
    // never "conquered".
    const std::vector<std::string> wipe =
        t.results_summary_lines(save, world, /*ending=*/1);
    ASSERT_EQ(1u, wipe.size());
    EXPECT_EQ("Fell on Floor 2 - best 9", wipe[0]);
    const std::vector<std::string> protect_fail =
        t.results_summary_lines(save, world, /*ending=*/4);
    ASSERT_EQ(1u, protect_fail.size());
    EXPECT_EQ("Fell on Floor 2 - best 9", protect_fail[0]);

    world.id = og::kTowerGateLevel;
    EXPECT_TRUE(t.results_summary_lines(save, world, 0).empty())
        << "the Gate adds no overview line on a win";
    EXPECT_TRUE(t.results_summary_lines(save, world, 1).empty())
        << "the Gate adds no overview line on a loss";
}

TEST(TowerFormatters, pure_helpers)
{
    EXPECT_EQ("Floor 42 conquered - best 42",
              og::mode::format_tower_summary(og::kTowerGateLevel + 42, 42,
                                             /*won=*/true));
    EXPECT_EQ("Fell on Floor 42 - best 42",
              og::mode::format_tower_summary(og::kTowerGateLevel + 42, 42,
                                             /*won=*/false));
    EXPECT_EQ("You fell on Floor 3.\nBest climb: 8.\nSeed 0000002A",
              og::mode::format_tower_loss(og::kTowerGateLevel + 3, 8, 42u,
                                          /*withdrawn=*/false));
    EXPECT_EQ("You left the Tower on Floor 3.\nBest climb: 8.",
              og::mode::format_tower_loss(og::kTowerGateLevel + 3, 8, 42u,
                                          /*withdrawn=*/true));
}

} // namespace
