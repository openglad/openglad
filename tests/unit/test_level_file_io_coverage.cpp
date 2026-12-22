/* Deterministic error-path coverage for the production scenario reader and
 * writer.  Every physical artifact is restored after each scope so these
 * tests remain order-independent under repeated shuffled runs. */
#include "../test_game_world_fixture.h"
#include "../test_save_state_guard.h"

#include <openglad/core/constants.h>
#include <openglad/core/order.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/statistics.h>
#include <openglad/gameplay/walker.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/og_file.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <list>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(__linux__)
#include <sys/resource.h>
#include <unistd.h>
#endif

bool write_pixie_png(const char* filepath, const PixieData& data);

namespace {

namespace fs = std::filesystem;

using og::data::LevelFileIoError;
using og::data::LevelFileMetadata;

template <typename T>
void append_native(std::vector<std::uint8_t>& out, T value)
{
    static_assert(std::is_trivially_copyable_v<T>);
    const std::size_t old_size = out.size();
    out.resize(old_size + sizeof(value));
    std::memcpy(out.data() + old_size, &value, sizeof(value));
}

void append_fixed(std::vector<std::uint8_t>& out, std::string_view value,
                  std::size_t width)
{
    const std::size_t old_size = out.size();
    out.resize(old_size + width, 0);
    const std::size_t copied = std::min(width, value.size());
    std::memcpy(out.data() + old_size, value.data(), copied);
}

std::vector<std::uint8_t> level_body(std::uint8_t version,
                                     std::string_view grid,
                                     std::uint8_t floor_count = 1,
                                     bool include_object = false)
{
    std::vector<std::uint8_t> bytes;
    append_fixed(bytes, grid, 8);
    append_fixed(bytes, "Object failure", 30);
    append_native(bytes, std::uint8_t{0}); // scenario type
    append_native(bytes, std::int16_t{7}); // par
    append_native(bytes, std::int16_t{321}); // time limit
    append_native(bytes, static_cast<std::int16_t>(include_object ? 1 : 0));

    if (include_object)
    {
        append_native(bytes, static_cast<std::uint8_t>(Order::Living));
        append_native(bytes, std::uint8_t{0}); // family
        append_native(bytes, std::int16_t{64});
        append_native(bytes, std::int16_t{96});
        append_native(bytes, std::uint8_t{1}); // team
        append_native(bytes, std::uint8_t{0}); // facing
        append_native(bytes, std::uint8_t{0}); // command
        append_native(bytes, std::int16_t{2}); // level
        append_fixed(bytes, "unbuildable", 12);
        bytes.resize(bytes.size() + 10, 0); // reserved
    }

    append_native(bytes, std::uint8_t{0}); // description line count
    if (version >= 10)
        append_native(bytes, floor_count);
    return bytes;
}

std::vector<std::uint8_t> full_level(std::uint8_t version,
                                     std::string_view grid,
                                     bool include_object)
{
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', version};
    std::vector<std::uint8_t> body =
        level_body(version, grid, 1, include_object);
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}

std::vector<std::uint8_t> tower_v10_header()
{
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', 10};
    // grid 8 + title 30 + type 1 + par 2 + time limit 2
    bytes.resize(bytes.size() + 43, 0);
    return bytes;
}

bool write_bytes(const fs::path& path,
                 const std::vector<std::uint8_t>& bytes)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    if (!bytes.empty())
    {
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    return static_cast<bool>(out);
}

std::vector<std::uint8_t> read_bytes(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
}

#if defined(__linux__)
class ScopedFileSizeLimit
{
public:
    explicit ScopedFileSizeLimit(rlim_t limit)
    {
        if (::getrlimit(RLIMIT_FSIZE, &old_limit_) != 0 ||
            old_limit_.rlim_max < limit)
        {
            return;
        }

        old_handler_ = std::signal(SIGXFSZ, SIG_IGN);
        if (old_handler_ == SIG_ERR)
            return;
        handler_changed_ = true;

        struct rlimit limited = old_limit_;
        limited.rlim_cur = limit;
        if (::setrlimit(RLIMIT_FSIZE, &limited) != 0)
            return;
        ready_ = true;
    }

    ~ScopedFileSizeLimit()
    {
        if (ready_ && ::setrlimit(RLIMIT_FSIZE, &old_limit_) != 0)
            ADD_FAILURE() << "failed to restore RLIMIT_FSIZE";
        if (handler_changed_ && std::signal(SIGXFSZ, old_handler_) == SIG_ERR)
            ADD_FAILURE() << "failed to restore SIGXFSZ disposition";
    }

    ScopedFileSizeLimit(const ScopedFileSizeLimit&) = delete;
    ScopedFileSizeLimit& operator=(const ScopedFileSizeLimit&) = delete;

    [[nodiscard]] bool ready() const noexcept { return ready_; }

private:
    struct rlimit old_limit_{};
    using SignalHandler = void (*)(int);
    SignalHandler old_handler_ = SIG_DFL;
    bool handler_changed_ = false;
    bool ready_ = false;
};
#endif

bool file_nonempty(const fs::path& path)
{
    std::error_code ec;
    return fs::is_regular_file(path, ec) && !ec &&
           fs::file_size(path, ec) > 0 && !ec;
}

PixieData& allocate_decor_plane(GameWorld& world, unsigned char value)
{
    const PixieData& grid = world.grid;
    PixieData& decor = world.decor;
    decor.frames = 1;
    decor.w = grid.w;
    decor.h = grid.h;
    const std::size_t cells =
        static_cast<std::size_t>(grid.w) * static_cast<std::size_t>(grid.h);
    decor.data = std::make_unique<unsigned char[]>(cells);
    std::fill_n(decor.data.get(), cells, value);
    return decor;
}

// Snapshot the named files, then force them absent for the test scope.  This
// lets failure tests assert exactly which partial outputs were produced while
// preserving any pre-existing developer files byte-for-byte.
class ScopedFilesAbsent
{
public:
    ScopedFilesAbsent(std::initializer_list<fs::path> paths)
        : paths_(paths)
    {
        for (const fs::path& path : paths_)
        {
            guards_.push_back(
                std::make_unique<og::test::ScopedPhysicalFileState>(path));
            if (!guards_.back()->ready())
            {
                ADD_FAILURE() << "could not snapshot " << path << ": "
                              << guards_.back()->error().message();
                ready_ = false;
            }
        }

        if (!ready_)
            return;
        for (const fs::path& path : paths_)
        {
            std::error_code ec;
            (void)fs::remove(path, ec);
            if (ec)
            {
                ADD_FAILURE() << "could not clear " << path << ": "
                              << ec.message();
                ready_ = false;
            }
        }
    }

    [[nodiscard]] bool ready() const noexcept { return ready_; }

private:
    std::vector<fs::path> paths_;
    std::vector<std::unique_ptr<og::test::ScopedPhysicalFileState>> guards_;
    bool ready_ = true;
};

class LevelFileIoCoverage : public ::testing::Test
{
protected:
    void SetUp() override
    {
        user_ = fs::path(get_user_path());
        ASSERT_TRUE(og::resources::set_write_dir(user_.string()));
        // Already-mounted is harmless; this also repairs state if an earlier
        // test deliberately tore down PhysFS.
        (void)og::resources::mount(user_.string().c_str(), nullptr, 1);

        for (const char* relative : {"scen", "pix", "temp/scen", "temp/pix"})
        {
            std::error_code ec;
            fs::create_directories(user_ / relative, ec);
            ASSERT_FALSE(ec) << relative << ": " << ec.message();
        }
    }

    fs::path user_;
};

TEST_F(LevelFileIoCoverage,
       unsafe_names_and_short_headers_fail_without_mutating_state)
{
    GameWorld world(17);
    world.create_new_grid();
    world.title = "preserve me";
    const unsigned char* const grid_data = world.grid.data.get();
    const int grid_width = world.grid.w;

    LevelFileMetadata metadata;
    metadata.grid_file = "unchanged";
    metadata.description = {"keep this"};
    LevelFileIoError err = LevelFileIoError::SerializeFailed;

    EXPECT_FALSE(og::data::load_level("../escape.fss", world, metadata, &err));
    EXPECT_EQ(LevelFileIoError::OpenReadFailed, err);
    EXPECT_EQ("preserve me", world.title);
    EXPECT_EQ(grid_data, world.grid.data.get());
    EXPECT_EQ(grid_width, world.grid.w);
    EXPECT_EQ("unchanged", metadata.grid_file);
    ASSERT_EQ(1u, metadata.description.size());
    EXPECT_EQ("keep this", metadata.description.front());

    err = LevelFileIoError::SerializeFailed;
    EXPECT_FALSE(og::data::save_level(world, "../escape.fss", metadata, &err));
    EXPECT_EQ(LevelFileIoError::OpenWriteFailed, err);

    const fs::path short_file = user_ / "scen/lfio_short_header.fss";
    ScopedFilesAbsent files({short_file});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(short_file, {'F', 'S'}));

    err = LevelFileIoError::None;
    EXPECT_FALSE(
        og::data::load_level("lfio_short_header.fss", world, metadata, &err));
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
    EXPECT_EQ("preserve me", world.title);
    EXPECT_EQ(grid_data, world.grid.data.get());
    EXPECT_EQ("unchanged", metadata.grid_file);
    ASSERT_EQ(1u, metadata.description.size());
    EXPECT_EQ("keep this", metadata.description.front());
}

TEST_F(LevelFileIoCoverage,
       compatibility_dispatch_rejects_nulls_and_preserves_failure_state)
{
    const fs::path body = user_ / "scen/lfio_dispatch_body.bin";
    const fs::path missing = user_ / "scen/lfio_compat_missing.fss";
    ScopedFilesAbsent files({body, missing});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(body, level_body(9, "unused")));

    GameWorld world(18);
    world.create_new_grid();
    world.title = "dispatch state";
    const unsigned char* const grid_data = world.grid.data.get();
    const int grid_width = world.grid.w;

    LevelFileMetadata metadata;
    metadata.grid_file = "metadata state";
    metadata.description = {"metadata description"};
    auto infile = og::io::og_open_read("scen/lfio_dispatch_body.bin");
    ASSERT_TRUE(infile);

    EXPECT_EQ(0, og::data::load_scenario_version(*infile, &world, nullptr, 9));
    EXPECT_EQ("dispatch state", world.title);
    EXPECT_EQ(grid_data, world.grid.data.get());
    EXPECT_EQ(grid_width, world.grid.w);

    EXPECT_EQ(
        0, og::data::load_scenario_version(*infile, nullptr, &metadata, 9));
    EXPECT_EQ("metadata state", metadata.grid_file);
    ASSERT_EQ(1u, metadata.description.size());
    EXPECT_EQ("metadata description", metadata.description.front());

    std::string grid_file = "compat grid";
    std::list<std::string> description = {"compat description"};
    int prepare_calls = 0;
    LevelFileIoError err = LevelFileIoError::SerializeFailed;
    EXPECT_FALSE(og::data::load_level(
        "lfio_compat_missing.fss", world, grid_file, description,
        [&] {
            ++prepare_calls;
            world.title = "prepared exactly once";
            world.type = 37;
        },
        &err));
    EXPECT_EQ(LevelFileIoError::OpenReadFailed, err);
    EXPECT_EQ(1, prepare_calls);
    EXPECT_EQ("prepared exactly once", world.title);
    EXPECT_EQ(37, world.type);
    EXPECT_EQ(grid_data, world.grid.data.get());
    EXPECT_EQ(grid_width, world.grid.w);
    EXPECT_EQ("compat grid", grid_file);
    ASSERT_EQ(1u, description.size());
    EXPECT_EQ("compat description", description.front());
}

TEST_F(LevelFileIoCoverage,
       title_reader_rejects_unsafe_name_and_two_byte_safe_fixture)
{
    std::string title = "caller value";
    EXPECT_EQ(LevelFileIoError::OpenReadFailed,
              og::data::load_scenario_title_with_error("../escape", title));
    EXPECT_EQ("none", title);
    EXPECT_EQ("none", og::data::load_scenario_title("../escape"));

    const fs::path short_title = user_ / "scen/lfio_title_short.fss";
    ScopedFilesAbsent files({short_title});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(short_title, {'F', 'S'}));

    title = "caller value";
    EXPECT_EQ(
        LevelFileIoError::ParseFailed,
        og::data::load_scenario_title_with_error("lfio_title_short", title));
    EXPECT_EQ("none", title);
    EXPECT_EQ("none", og::data::load_scenario_title("lfio_title_short"));
}

// The editor bridge (load_scenario_version) keeps a level whose grid is
// missing repairable: a legacy ".pix" grid name finds its ".png", a
// version-10 file of one floor whose grid is gone still loads, with no grid,
// and a version-10 file of two floors is refused like any other unreadable
// file, though its grid is there.
// Break: drop the refusal of a floor count above one in read_level_body (the
// two-floor file loads through the bridge).
TEST_F(LevelFileIoCoverage,
       legacy_pix_and_missing_grid_use_the_editor_bridge_contract)
{
    const fs::path legacy_body = user_ / "scen/lfio_legacy_body.bin";
    const fs::path legacy_png = user_ / "pix/lcy.png";
    const fs::path floors_body = user_ / "scen/lfio_floors_body.bin";
    const fs::path floors_png = user_ / "pix/lfbase.png";
    const fs::path missing_grid = user_ / "pix/lfgone.png";
    ScopedFilesAbsent files(
        {legacy_body, legacy_png, floors_body, floors_png, missing_grid});
    ASSERT_TRUE(files.ready());

    GameWorld world(23);
    world.create_new_grid();
    const int expected_w = world.grid.w;
    const int expected_h = world.grid.h;
    const unsigned char expected_first = world.grid.data[0];
    ASSERT_TRUE(write_pixie_png(legacy_png.string().c_str(), world.grid));
    ASSERT_TRUE(write_bytes(legacy_body, level_body(9, "lcy.pix")));

    LevelFileMetadata metadata;
    metadata.description = {"replaced"};
    {
        auto infile = og::io::og_open_read("scen/lfio_legacy_body.bin");
        ASSERT_TRUE(infile);
        ASSERT_EQ(1, og::data::load_scenario_version(*infile, &world,
                                                     &metadata, 9));
    }
    EXPECT_EQ("lcy.pix", metadata.grid_file);
    EXPECT_TRUE(metadata.description.empty());
    ASSERT_TRUE(world.grid.valid())
        << "the legacy .pix field must resolve the existing lcy.png";
    EXPECT_EQ(expected_w, world.grid.w);
    EXPECT_EQ(expected_h, world.grid.h);
    EXPECT_EQ(expected_first, world.grid.data[0]);

    ASSERT_TRUE(write_bytes(floors_body, level_body(10, "lfgone")));
    ASSERT_FALSE(fs::exists(missing_grid));
    {
        auto infile = og::io::og_open_read("scen/lfio_floors_body.bin");
        ASSERT_TRUE(infile);
        ASSERT_EQ(1, og::data::load_scenario_version(*infile, &world,
                                                     &metadata, 10));
    }
    EXPECT_EQ("lfgone", metadata.grid_file);
    EXPECT_FALSE(world.grid.valid())
        << "the editor bridge keeps a level whose grid is missing repairable";
    EXPECT_EQ(0, world.pixmaxx);
    EXPECT_EQ(nullptr, world.mission());

    GameWorld refused(24);
    refused.create_new_grid();
    ASSERT_TRUE(write_pixie_png(floors_png.string().c_str(), refused.grid));
    ASSERT_TRUE(write_bytes(floors_body, level_body(10, "lfbase", 2)));
    {
        auto infile = og::io::og_open_read("scen/lfio_floors_body.bin");
        ASSERT_TRUE(infile);
        EXPECT_EQ(0, og::data::load_scenario_version(*infile, &refused,
                                                     &metadata, 10));
    }
    EXPECT_EQ(nullptr, refused.mission());
}

TEST_F(LevelFileIoCoverage, object_factory_failure_is_an_exact_parse_failure)
{
    const fs::path scenario = user_ / "scen/lfio_object_failure.fss";
    ScopedFilesAbsent files({scenario});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(
        write_bytes(scenario, full_level(9, "badgrid", true)));

    // A plain GameWorld intentionally has no entity factory.  The file itself
    // contains a complete, structurally valid object record, so failure occurs
    // specifically when the loader asks the world to construct it.
    GameWorld world(31);
    world.create_new_grid();
    world.title = "cleared before parsing";
    LevelFileMetadata metadata;
    metadata.description = {"not reached"};
    LevelFileIoError err = LevelFileIoError::None;

    EXPECT_FALSE(og::data::load_level("lfio_object_failure.fss", world,
                                     metadata, &err));
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
    EXPECT_EQ("Object failure", world.title);
    EXPECT_EQ("badgrid", metadata.grid_file);
    EXPECT_TRUE(metadata.description.empty())
        << "a valid header commits the load and clears old descriptions";
    EXPECT_TRUE(world.oblist.empty());
    EXPECT_TRUE(world.fxlist.empty());
    EXPECT_TRUE(world.weaplist.empty());
    EXPECT_FALSE(world.grid.valid());
}

// An old file of two floors is refused at its floor count, though its grids
// are there and the world can make its object: nothing is made from it.
// Control: the same file of one floor loads, and its object is made.
// Break: drop the refusal of a floor count above one in read_level_body (the
// file loads, its object made).
TEST_F(LevelFileIoCoverage, an_old_file_of_two_floors_is_refused_before_its_object_is_made)
{
    const fs::path scenario = user_ / "scen/lfio_object_failure_floors.fss";
    const fs::path base = user_ / "pix/lfbad2.png";
    const fs::path upper = user_ / "pix/lfbad2_f1.png";
    ScopedFilesAbsent files({scenario, base, upper});
    ASSERT_TRUE(files.ready());
    TestGameWorld source(32);
    source.world().create_new_grid();
    ASSERT_TRUE(write_pixie_png(base.string().c_str(), source.world().grid));
    ASSERT_TRUE(write_pixie_png(upper.string().c_str(), source.world().grid));
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', 10};
    const std::vector<std::uint8_t> body = level_body(10, "lfbad2", 2, true);
    bytes.insert(bytes.end(), body.begin(), body.end());
    ASSERT_TRUE(write_bytes(scenario, bytes));

    TestGameWorld world(33);
    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::None;
    EXPECT_FALSE(og::data::load_level("lfio_object_failure_floors.fss", world.world(), metadata,
                                      &err));
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
    EXPECT_EQ(nullptr, world.world().mission());
    EXPECT_TRUE(world.world().oblist.empty()) << "nothing is made from the refused file";

    // Control: the same file of one floor loads, and its object is made.
    bytes.back() = 1;
    ASSERT_TRUE(write_bytes(scenario, bytes));
    TestGameWorld control(34);
    ASSERT_TRUE(og::data::load_level("lfio_object_failure_floors.fss", control.world(), metadata,
                                     &err));
    ASSERT_EQ(1u, control.world().oblist.size());
    EXPECT_EQ("unbuildable", control.world().oblist.front()->stats()->name);
}

TEST_F(LevelFileIoCoverage, tower_skim_rejects_every_torn_record_shape)
{
    int next_id = 9201;
    const auto expect_bytes = [&](std::vector<std::uint8_t> bytes,
                                  bool expected) {
        const int id = next_id++;
        SCOPED_TRACE("tower id " + std::to_string(id));
        const std::string stem = "scen" + std::to_string(id);
        const fs::path fss = user_ / "scen" / (stem + ".fss");
        const fs::path base = user_ / "pix" / (stem + ".png");
        ScopedFilesAbsent files({fss, base});
        ASSERT_TRUE(files.ready());
        ASSERT_TRUE(write_bytes(fss, bytes));
        ASSERT_TRUE(write_bytes(base, {0x89}));
        EXPECT_EQ(expected, og::data::tower_floor_files_exist(id));
    };

    expect_bytes({'B', 'A', 'D', 10}, false); // bad header
    expect_bytes({'F', 'S', 'S'}, false); // missing version
    expect_bytes({'F', 'S', 'S', 1}, false); // too old
    // A whole one-floor record, refused for its version alone: one past the
    // newest this build reads (12). The same record at version 10 is read.
    std::vector<std::uint8_t> too_new = tower_v10_header();
    append_native(too_new, std::int16_t{0}); // no objects
    too_new.push_back(0); // no description lines
    too_new.push_back(1); // one floor
    expect_bytes(too_new, true);
    too_new[3] = 13;
    expect_bytes(too_new, false); // too new
    expect_bytes({'F', 'S', 'S', 9}, true); // pre-v10 means one floor

    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', 10};
    bytes.resize(bytes.size() + 42, 0);
    expect_bytes(bytes, false); // truncated fixed header

    bytes = tower_v10_header();
    bytes.push_back(0);
    expect_bytes(bytes, false); // half of the object count

    bytes = tower_v10_header();
    append_native(bytes, std::int16_t{-1});
    expect_bytes(bytes, false); // negative object count

    bytes = tower_v10_header();
    append_native(bytes, std::int16_t{4097});
    expect_bytes(bytes, false); // oversized object count

    bytes = tower_v10_header();
    append_native(bytes, std::int16_t{1});
    bytes.resize(bytes.size() + 32, 0);
    expect_bytes(bytes, false); // truncated 33-byte object record

    bytes = tower_v10_header();
    append_native(bytes, std::int16_t{0});
    expect_bytes(bytes, false); // missing description count

    bytes.push_back(1);
    expect_bytes(bytes, false); // missing description width

    bytes.push_back(2);
    bytes.push_back('x');
    expect_bytes(bytes, false); // short description payload

    bytes = tower_v10_header();
    append_native(bytes, std::int16_t{0});
    bytes.push_back(0);
    expect_bytes(bytes, false); // missing floor count

    bytes.push_back(0);
    expect_bytes(bytes, true); // floor count zero clamps to one

    // A complete two-floor record is absent: the loader refuses it, so its
    // files are no floor, even with a plane for every floor it names.
    bytes.back() = 2;
    const int two_floor_id = next_id++;
    const std::string stem = "scen" + std::to_string(two_floor_id);
    const fs::path fss = user_ / "scen" / (stem + ".fss");
    const fs::path base = user_ / "pix" / (stem + ".png");
    const fs::path upper = user_ / "pix" / (stem + "_f1.png");
    ScopedFilesAbsent files({fss, base, upper});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(fss, bytes));
    ASSERT_TRUE(write_bytes(base, {0x89}));
    ASSERT_TRUE(write_bytes(upper, {0x89}));
    EXPECT_FALSE(og::data::tower_floor_files_exist(two_floor_id));
    bytes.back() = 1;
    ASSERT_TRUE(write_bytes(fss, bytes));
    EXPECT_TRUE(og::data::tower_floor_files_exist(two_floor_id))
        << "the same record of one floor is a floor";
}

// A version-11 or -12 record for the tower's presence check: no objects, no
// description, `floors` floors. A version-12 record goes on with its decor
// flag and its stack links (tower_tail).
std::vector<std::uint8_t> tower_record(std::uint8_t version, std::uint8_t floors)
{
    std::vector<std::uint8_t> bytes = tower_v10_header();
    bytes[3] = version;
    append_native(bytes, std::int16_t{0}); // no objects
    bytes.push_back(0);                    // no description lines
    bytes.push_back(floors);
    return bytes;
}

// The tail of a version-12 record of one floor: its decor flag, then the
// links below and above (level, dx, dy each; level 0 is no link).
std::vector<std::uint8_t> tower_tail(std::vector<std::uint8_t> bytes,
                                     std::int16_t below, std::int16_t above)
{
    bytes.push_back(0); // no decor plane
    for (const std::int16_t value : {below, std::int16_t{0}, std::int16_t{0},
                                     above, std::int16_t{0}, std::int16_t{0}})
        append_native(bytes, value);
    return bytes;
}

// A tower floor's files are its mission: the presence check reads a version
// 11 or 12 tail whole (the decor flags, the stack links) and follows every
// link of every level it finds, each level once, so every level the links
// reach must have its whole file set too.
TEST_F(LevelFileIoCoverage, tower_presence_reads_the_tail_and_follows_every_stack_link)
{
    constexpr int kEntry = 9501;
    constexpr int kUpper = 9502;
    constexpr int kTop = 9503;
    const auto fss = [this](int id) {
        return user_ / "scen" / ("scen" + std::to_string(id) + ".fss");
    };
    const auto grid = [this](int id) {
        return user_ / "pix" / ("scen" + std::to_string(id) + ".png");
    };
    ScopedFilesAbsent files({fss(kEntry), grid(kEntry), fss(kUpper), grid(kUpper),
                             fss(kTop), grid(kTop)});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(grid(kEntry), {0x89}));
    const auto entry_reads = [&](const std::vector<std::uint8_t>& bytes) {
        EXPECT_TRUE(write_bytes(fss(kEntry), bytes));
        return og::data::tower_floor_files_exist(kEntry);
    };

    // Version 11: the one decor flag follows the floor count.
    std::vector<std::uint8_t> bytes = tower_record(11, 1);
    EXPECT_FALSE(entry_reads(bytes)) << "a version-11 record without its decor flag";
    bytes.push_back(0);
    EXPECT_TRUE(entry_reads(bytes));

    // Version 12: one floor, its decor flag, then six link fields.
    bytes = tower_record(12, 1);
    bytes.push_back(0);
    EXPECT_FALSE(entry_reads(bytes)) << "a version-12 record without its links";
    append_native(bytes, std::int16_t{0});
    append_native(bytes, std::int16_t{0});
    append_native(bytes, std::int16_t{0});
    EXPECT_FALSE(entry_reads(bytes)) << "a version-12 record with half its links";
    EXPECT_TRUE(entry_reads(tower_tail(tower_record(12, 1), 0, 0)));
    std::vector<std::uint8_t> two_floors = tower_record(12, 2);
    two_floors.push_back(0); // the second floor's decor flag
    EXPECT_FALSE(entry_reads(tower_tail(two_floors, 0, 0)))
        << "a version-12 file holds one floor, as the loader insists";

    // The link above names the upper story: absent until its files are.
    EXPECT_FALSE(entry_reads(tower_tail(tower_record(12, 1), 0, kUpper)))
        << "a level the entry level's link names has no file";
    ASSERT_TRUE(write_bytes(fss(kUpper), tower_tail(tower_record(12, 1), kEntry, 0)));
    EXPECT_FALSE(og::data::tower_floor_files_exist(kEntry)) << "nor a grid";
    ASSERT_TRUE(write_bytes(grid(kUpper), {}));
    EXPECT_FALSE(og::data::tower_floor_files_exist(kEntry)) << "a zero-byte grid";
    ASSERT_TRUE(write_bytes(grid(kUpper), {0x89}));
    EXPECT_TRUE(og::data::tower_floor_files_exist(kEntry))
        << "every level of the floor has its files; the link back is followed once";
    ASSERT_TRUE(write_bytes(fss(kUpper), tower_record(12, 1)));
    EXPECT_FALSE(og::data::tower_floor_files_exist(kEntry))
        << "the upper story's level file is torn";

    // The upper story's own link above is followed too.
    ASSERT_TRUE(write_bytes(fss(kUpper), tower_tail(tower_record(12, 1), kEntry, kTop)));
    EXPECT_FALSE(og::data::tower_floor_files_exist(kEntry))
        << "the top story the upper story's link names has no file";
    ASSERT_TRUE(write_bytes(fss(kTop), tower_tail(tower_record(12, 1), kUpper, 0)));
    ASSERT_TRUE(write_bytes(grid(kTop), {0x89}));
    EXPECT_TRUE(og::data::tower_floor_files_exist(kEntry));
}

// The delete reads the floor's levels before it removes anything and takes
// every one the stack links reach, with every grid and plane of each; a level
// no link reaches stays.
TEST_F(LevelFileIoCoverage, tower_delete_takes_every_level_the_stack_links_reach)
{
    constexpr int kEntry = 9511;
    constexpr int kUpper = 9512;
    constexpr int kTop = 9513;
    constexpr int kApart = 9514;
    const auto fss = [this](int id) {
        return user_ / "scen" / ("scen" + std::to_string(id) + ".fss");
    };
    const auto pix = [this](int id, std::string_view suffix) {
        return user_ / "pix" / ("scen" + std::to_string(id) + std::string(suffix) + ".png");
    };
    ScopedFilesAbsent files({fss(kEntry), pix(kEntry, ""), fss(kUpper), pix(kUpper, ""),
                             pix(kUpper, "_d0"), fss(kTop), pix(kTop, ""), fss(kApart),
                             pix(kApart, "")});
    ASSERT_TRUE(files.ready());
    ASSERT_TRUE(write_bytes(fss(kEntry), tower_tail(tower_record(12, 1), 0, kUpper)));
    ASSERT_TRUE(write_bytes(fss(kUpper), tower_tail(tower_record(12, 1), kEntry, kTop)));
    ASSERT_TRUE(write_bytes(fss(kTop), tower_tail(tower_record(12, 1), kUpper, 0)));
    ASSERT_TRUE(write_bytes(fss(kApart), tower_tail(tower_record(12, 1), 0, 0)));
    for (const fs::path& path : {pix(kEntry, ""), pix(kUpper, ""), pix(kUpper, "_d0"),
                                 pix(kTop, ""), pix(kApart, "")})
        ASSERT_TRUE(write_bytes(path, {0x89}));
    ASSERT_TRUE(og::data::tower_floor_files_exist(kEntry));

    EXPECT_TRUE(og::data::delete_tower_floor_files(kEntry));
    for (const fs::path& path : {fss(kEntry), pix(kEntry, ""), fss(kUpper), pix(kUpper, ""),
                                 pix(kUpper, "_d0"), fss(kTop), pix(kTop, "")})
        EXPECT_FALSE(fs::exists(path)) << path;
    EXPECT_TRUE(fs::exists(fss(kApart))) << "a level no link reaches stays";
    EXPECT_TRUE(fs::exists(pix(kApart, "")));
    EXPECT_FALSE(og::data::delete_tower_floor_files(kEntry))
        << "nothing of the floor is left to remove";
}

// A floor an earlier version wrote holds its storeys in one version-11 file
// with a "{grid}_fN" grid and a "{grid}_dN" decor plane per extra floor. Such
// a file is no floor now (the loader refuses it), and the delete of the prune
// at the start of a fresh run takes every one of those planes with the file.
// Break: remove_level_files removing only the grid and its "_d" planes (the
// "_f1" plane stays).
TEST_F(LevelFileIoCoverage, tower_delete_takes_every_plane_of_an_old_floor_of_several_storeys)
{
    constexpr int kOld = 9515;
    const fs::path fss = user_ / "scen" / ("scen" + std::to_string(kOld) + ".fss");
    const auto pix = [this](std::string_view suffix) {
        return user_ / "pix" / ("scen" + std::to_string(kOld) + std::string(suffix) + ".png");
    };
    ScopedFilesAbsent files({fss, pix(""), pix("_f1"), pix("_d1")});
    ASSERT_TRUE(files.ready());
    std::vector<std::uint8_t> bytes = tower_record(11, 2);
    bytes.push_back(0); // no decor on the first floor
    bytes.push_back(1); // decor on the second
    ASSERT_TRUE(write_bytes(fss, bytes));
    for (const fs::path& path : {pix(""), pix("_f1"), pix("_d1")})
        ASSERT_TRUE(write_bytes(path, {0x89}));
    EXPECT_FALSE(og::data::tower_floor_files_exist(kOld))
        << "an old floor of several storeys is no floor, every plane there";

    EXPECT_TRUE(og::data::delete_tower_floor_files(kOld));
    for (const fs::path& path : {fss, pix(""), pix("_f1"), pix("_d1")})
        EXPECT_FALSE(fs::exists(path)) << path;
}

// The play loader refuses an old file of two floors whether its upper
// floor's "{grid}_f1" plane is there or not: it reads one level per file.
// Paired control: the same file of one floor loads.
// Break: drop the refusal of a floor count above one in read_level_body (the
// file loads as one floor from its grid).
TEST_F(LevelFileIoCoverage, the_play_loader_refuses_an_old_file_of_two_floors_with_or_without_its_planes)
{
    const fs::path scenario = user_ / "scen/lfio_floors_strict.fss";
    const fs::path base = user_ / "pix/lfstrict.png";
    const fs::path upper = user_ / "pix/lfstrict_f1.png";
    ScopedFilesAbsent files({scenario, base, upper});
    ASSERT_TRUE(files.ready());

    GameWorld source(29);
    source.create_new_grid();
    ASSERT_TRUE(write_pixie_png(base.string().c_str(), source.grid));
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', 10};
    const std::vector<std::uint8_t> body = level_body(10, "lfstrict", 2);
    bytes.insert(bytes.end(), body.begin(), body.end());
    ASSERT_TRUE(write_bytes(scenario, bytes));

    GameWorld world(30);
    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::None;
    EXPECT_FALSE(og::data::load_level("lfio_floors_strict.fss", world, metadata, &err))
        << "without its upper plane";
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);

    ASSERT_TRUE(write_pixie_png(upper.string().c_str(), source.grid));
    err = LevelFileIoError::None;
    EXPECT_FALSE(og::data::load_level("lfio_floors_strict.fss", world, metadata, &err))
        << "with its upper plane";
    EXPECT_EQ(LevelFileIoError::ParseFailed, err);
    EXPECT_EQ(nullptr, world.mission());

    bytes.back() = 1;
    ASSERT_TRUE(write_bytes(scenario, bytes));
    err = LevelFileIoError::ParseFailed;
    EXPECT_TRUE(og::data::load_level("lfio_floors_strict.fss", world, metadata, &err));
    EXPECT_EQ(LevelFileIoError::None, err);
    EXPECT_TRUE(world.grid.valid());
}

// The old writer's own files of several floors (tests/fixtures/old_floors:
// scen9661 of two floors at version 10, scen9662 of three at version 11) are
// no tower floor, though each lies in the user dir with a grid under the
// floor's grid name: the presence check refuses them as the loader does, and
// the caller makes the floor again.
// Break: the skim reading a floor count above one as one floor (both files
// read as a whole floor).
TEST_F(LevelFileIoCoverage, tower_presence_refuses_the_old_writers_files_of_several_floors)
{
    for (const int id : {9661, 9662})
    {
        SCOPED_TRACE(id);
        const std::string stem = "scen" + std::to_string(id);
        const fs::path fss = user_ / "scen" / (stem + ".fss");
        const fs::path grid = user_ / "pix" / (stem + ".png");
        ScopedFilesAbsent files({fss, grid});
        ASSERT_TRUE(files.ready());
        const std::vector<std::uint8_t> old =
            read_bytes(fs::path(OG_OLD_FLOORS_DIR) / (stem + ".fss"));
        ASSERT_GT(old.size(), 4u);
        ASSERT_TRUE(write_bytes(fss, old));
        ASSERT_TRUE(write_bytes(grid, {0x89}));
        EXPECT_FALSE(og::data::tower_floor_files_exist(id));

        // Control: the same file saying one floor is a floor.
        std::vector<std::uint8_t> one_floor = old;
        const std::size_t floor_count_at = old.size() - (old[3] == 11 ? 1 + 3 : 1);
        ASSERT_GT(one_floor[floor_count_at], 1);
        one_floor[floor_count_at] = 1;
        one_floor.resize(floor_count_at + (old[3] == 11 ? 2 : 1));
        ASSERT_TRUE(write_bytes(fss, one_floor));
        EXPECT_TRUE(og::data::tower_floor_files_exist(id));
    }
}

// A tower floor whose .fss is present and non-empty but cannot be opened
// (no read permission) reads as ABSENT, so ensure_floor_files regenerates
// it instead of trusting a floor count it could not read. Paired control:
// the same bytes, readable, read as a complete one-floor set.
TEST_F(LevelFileIoCoverage, tower_skim_treats_an_unreadable_fss_as_absent)
{
    ASSERT_NE(0u, ::geteuid())
        << "run the tests as a non-root user (CI's ubuntu-latest is non-root)";
    const int id = 9290;
    const std::string stem = "scen" + std::to_string(id);
    const fs::path fss = user_ / "scen" / (stem + ".fss");
    const fs::path base = user_ / "pix" / (stem + ".png");
    ScopedFilesAbsent files({fss, base});
    ASSERT_TRUE(files.ready());

    std::vector<std::uint8_t> bytes = tower_v10_header();
    append_native(bytes, std::int16_t{0}); // no objects
    bytes.push_back(0);                    // no description lines
    bytes.push_back(1);                    // one floor
    ASSERT_TRUE(write_bytes(fss, bytes));
    ASSERT_TRUE(write_bytes(base, {0x89}));
    EXPECT_TRUE(og::data::tower_floor_files_exist(id)) << "readable control";

    std::error_code ec;
    fs::permissions(fss, fs::perms::none, fs::perm_options::replace, ec);
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_FALSE(og::data::tower_floor_files_exist(id))
        << "an unopenable .fss must read as absent";
    fs::permissions(fss, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
}

TEST_F(LevelFileIoCoverage, writer_failures_report_the_exact_partial_file_set)
{
    {
        constexpr int id = 9401;
        const fs::path fss = user_ / "scen/scen9401.fss";
        const fs::path png = user_ / "pix/scen9401.png";
        ScopedFilesAbsent files({fss, png});
        ASSERT_TRUE(files.ready());

        GameWorld invalid_grid(41);
        LevelFileMetadata metadata; // empty grid name selects scen9401
        LevelFileIoError err = LevelFileIoError::None;
        EXPECT_FALSE(og::data::save_level_to_user_dir(
            invalid_grid, id, metadata, &err));
        EXPECT_EQ(LevelFileIoError::OpenWriteFailed, err);
        EXPECT_TRUE(file_nonempty(fss));
        EXPECT_FALSE(fs::exists(png));
    }

}

// A level is one floor: neither writer writes a "{grid}_f1" plane, even for
// a level read from a version-10 file, whose format once held more floors.
TEST_F(LevelFileIoCoverage, writers_write_no_upper_floor_plane_for_a_level_read_from_version_10)
{
    const fs::path old_fss = user_ / "scen/lfio_two_floors.fss";
    const fs::path old_base = user_ / "pix/lftwo.png";
    ScopedFilesAbsent old_files({old_fss, old_base});
    ASSERT_TRUE(old_files.ready());
    GameWorld source(42);
    source.create_new_grid();
    ASSERT_TRUE(write_pixie_png(old_base.string().c_str(), source.grid));
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', 10};
    const std::vector<std::uint8_t> body = level_body(10, "lftwo");
    bytes.insert(bytes.end(), body.begin(), body.end());
    ASSERT_TRUE(write_bytes(old_fss, bytes));

    GameWorld world(43);
    LevelFileMetadata loaded;
    ASSERT_TRUE(og::data::load_level("lfio_two_floors.fss", world, loaded));
    ASSERT_TRUE(world.grid.valid());

    {
        constexpr int id = 9402;
        const fs::path fss = user_ / "scen/scen9402.fss";
        const fs::path base = user_ / "pix/scen9402.png";
        const fs::path upper = user_ / "pix/scen9402_f1.png";
        ScopedFilesAbsent files({fss, base, upper});
        ASSERT_TRUE(files.ready());

        LevelFileMetadata metadata;
        LevelFileIoError err = LevelFileIoError::SerializeFailed;
        EXPECT_TRUE(og::data::save_level_to_user_dir(world, id, metadata, &err));
        EXPECT_EQ(LevelFileIoError::None, err);
        EXPECT_TRUE(file_nonempty(fss));
        EXPECT_TRUE(file_nonempty(base));
        EXPECT_FALSE(fs::exists(upper));
    }

    {
        const fs::path fss = user_ / "temp/scen/lfio_missing_floor.fss";
        const fs::path base = user_ / "temp/pix/lfiotmp.png";
        const fs::path upper = user_ / "temp/pix/lfiotmp_f1.png";
        ScopedFilesAbsent files({fss, base, upper});
        ASSERT_TRUE(files.ready());

        LevelFileMetadata metadata;
        metadata.grid_file = "lfiotmp";
        LevelFileIoError err = LevelFileIoError::SerializeFailed;
        EXPECT_TRUE(og::data::save_level(world, "lfio_missing_floor.fss", metadata, &err));
        EXPECT_EQ(LevelFileIoError::None, err);
        EXPECT_TRUE(file_nonempty(fss));
        EXPECT_TRUE(file_nonempty(base));
        EXPECT_FALSE(fs::exists(upper));
    }
}

TEST_F(LevelFileIoCoverage,
       user_dir_save_treats_allocated_zero_decor_as_absent)
{
    constexpr int id = 9403;
    const fs::path fss = user_ / "scen/scen9403.fss";
    const fs::path base = user_ / "pix/scen9403.png";
    const fs::path decor = user_ / "pix/scen9403_d0.png";
    ScopedFilesAbsent files({fss, base, decor});
    ASSERT_TRUE(files.ready());

    GameWorld world(44);
    world.create_new_grid();
    PixieData& zero_decor = allocate_decor_plane(world, 0);
    ASSERT_TRUE(zero_decor.valid());

    LevelFileMetadata metadata;
    LevelFileIoError err = LevelFileIoError::SerializeFailed;
    EXPECT_TRUE(
        og::data::save_level_to_user_dir(world, id, metadata, &err));
    EXPECT_EQ(LevelFileIoError::None, err);
    EXPECT_TRUE(file_nonempty(fss));
    EXPECT_TRUE(file_nonempty(base));
    EXPECT_FALSE(fs::exists(decor))
        << "an allocated all-zero plane must not emit a decor artifact";
}

TEST_F(LevelFileIoCoverage,
       nonempty_decor_reports_blocked_user_and_temp_outputs_exactly)
{
    {
        constexpr int id = 9404;
        const fs::path fss = user_ / "scen/scen9404.fss";
        const fs::path base = user_ / "pix/scen9404.png";
        const fs::path decor = user_ / "pix/scen9404_d0.png";
        ScopedFilesAbsent files({fss, base, decor});
        ASSERT_TRUE(files.ready());
        std::error_code ec;
        ASSERT_TRUE(fs::create_directory(decor, ec)) << ec.message();

        GameWorld world(45);
        world.create_new_grid();
        PixieData& nonempty_decor = allocate_decor_plane(world, 0);
        ASSERT_GT(nonempty_decor.w, 0);
        ASSERT_GT(nonempty_decor.h, 0);
        nonempty_decor.data[0] = 1;

        LevelFileMetadata metadata;
        LevelFileIoError err = LevelFileIoError::None;
        EXPECT_FALSE(
            og::data::save_level_to_user_dir(world, id, metadata, &err));
        EXPECT_EQ(LevelFileIoError::OpenWriteFailed, err);
        EXPECT_TRUE(file_nonempty(fss));
        EXPECT_TRUE(file_nonempty(base));
        EXPECT_TRUE(fs::is_directory(decor));
    }

    {
        const fs::path fss = user_ / "temp/scen/lfio_decor_blocked.fss";
        const fs::path base = user_ / "temp/pix/lfiodecor.png";
        const fs::path decor = user_ / "temp/pix/lfiodecor_d0.png";
        // A relative write PhysFS refuses no longer falls back to the
        // working directory (#332), so the user-dir blocker alone makes
        // the decor open fail.
        ScopedFilesAbsent files({fss, base, decor});
        ASSERT_TRUE(files.ready());
        std::error_code ec;
        ASSERT_TRUE(fs::create_directory(decor, ec)) << ec.message();

        GameWorld world(46);
        world.create_new_grid();
        PixieData& nonempty_decor = allocate_decor_plane(world, 1);
        ASSERT_TRUE(nonempty_decor.valid());
        ASSERT_EQ(1, nonempty_decor.data[0]);

        LevelFileMetadata metadata;
        metadata.grid_file = "lfiodecor";
        LevelFileIoError err = LevelFileIoError::None;
        EXPECT_FALSE(og::data::save_level(
            world, "lfio_decor_blocked.fss", metadata, &err));
        EXPECT_EQ(LevelFileIoError::OpenWriteFailed, err);
        EXPECT_TRUE(file_nonempty(fss));
        EXPECT_TRUE(file_nonempty(base));
        EXPECT_TRUE(fs::is_directory(decor));
    }
}

#if defined(__linux__)
TEST_F(LevelFileIoCoverage,
       scenario_writer_reports_each_quota_boundary_with_exact_prefix)
{
    enum class PayloadShape
    {
        Plain,
        Object,
        Description,
        NpcExtras,
        Decor,
        StackLink,
    };
    struct FailurePoint
    {
        rlim_t byte_limit;
        PayloadShape shape;
        const char* field;
    };

    // These offsets are the boundaries immediately before each field in the
    // production FSS layout. A real kernel file-size quota makes the next
    // fwrite fail while preserving every preceding byte.
    const FailurePoint cases[] = {
        {4, PayloadShape::Plain, "grid name"},
        {12, PayloadShape::Plain, "title"},
        {42, PayloadShape::Plain, "scenario type"},
        {43, PayloadShape::Plain, "par value"},
        {45, PayloadShape::Plain, "time limit"},
        {47, PayloadShape::Plain, "object count"},
        {49, PayloadShape::Object, "first object"},
        {49, PayloadShape::Plain, "description count"},
        {50, PayloadShape::Description, "description width"},
        {51, PayloadShape::Description, "description bytes"},
        {83, PayloadShape::NpcExtras, "floor count"},
        {51, PayloadShape::Decor, "decor-present byte"},
        // A level with a stack link is version 12: its two links follow
        // the floor count and the decor-present byte.
        {52, PayloadShape::StackLink, "stack links"},
    };

    for (std::size_t i = 0; i < std::size(cases); ++i)
    {
        const FailurePoint& row = cases[i];
        SCOPED_TRACE(row.field);

        GameWorld world(static_cast<std::uint32_t>(static_cast<int>(70 + i)));
        world.create_new_grid();
        world.title = "quota-boundary";
        LevelFileMetadata metadata;
        metadata.grid_file = "quota";

        switch (row.shape)
        {
            case PayloadShape::Plain:
                break;
            case PayloadShape::Object:
                world.oblist.push_back(std::make_unique<walker>());
                break;
            case PayloadShape::Description:
                metadata.description = {"abc"};
                break;
            case PayloadShape::NpcExtras:
                // A placed walker's extras make the file version 10, the
                // first with a floor count (after one object and the
                // description count).
                world.oblist.push_back(std::make_unique<walker>());
                world.oblist.back()->set_guard_hold_post(true);
                break;
            case PayloadShape::Decor:
                (void)allocate_decor_plane(world, 1);
                break;
            case PayloadShape::StackLink:
                world.above_link = GameWorld::StackLink{2, 0, 0};
                break;
        }

        const std::string suffix =
            std::to_string(::getpid()) + "_" + std::to_string(i) + ".fss";
        const fs::path canonical_path =
            fs::temp_directory_path() / ("openglad_lfio_full_" + suffix);
        const fs::path limited_path =
            fs::temp_directory_path() / ("openglad_lfio_limited_" + suffix);
        ScopedFilesAbsent files({canonical_path, limited_path});
        ASSERT_TRUE(files.ready());

        LevelFileIoError error = LevelFileIoError::SerializeFailed;
        ASSERT_TRUE(og::data::save_level_scenario_file(
            world, canonical_path.string(), metadata, &error));
        ASSERT_EQ(LevelFileIoError::None, error);
        const std::vector<std::uint8_t> canonical =
            read_bytes(canonical_path);
        ASSERT_GT(canonical.size(),
                  static_cast<std::size_t>(row.byte_limit));

        bool saved = true;
        {
            ScopedFileSizeLimit limit(row.byte_limit);
            ASSERT_TRUE(limit.ready())
                << "the host must support a reversible RLIMIT_FSIZE";
            error = LevelFileIoError::None;
            saved = og::data::save_level_scenario_file(
                world, limited_path.string(), metadata, &error);
        }

        EXPECT_FALSE(saved);
        EXPECT_EQ(LevelFileIoError::SerializeFailed, error);
        const std::vector<std::uint8_t> partial = read_bytes(limited_path);
        ASSERT_EQ(static_cast<std::size_t>(row.byte_limit), partial.size());
        EXPECT_TRUE(std::equal(partial.begin(), partial.end(),
                               canonical.begin()))
            << "a failed field may not corrupt any committed prefix byte";
    }
}
#endif

// The SCEN_TYPE_GENERATED provenance mark: metadata-side only. The writer
// ORs it into the on-disk type byte (offset 42: 'FSS' + version + 8-byte
// grid name + 30-byte title), the loader strips it back into
// LevelFileMetadata::generated, and GameWorld::type never carries it — so
// snapshots, parity dumps and the wire are untouched. A classic byte (no
// mark) defaults to generated == false.
TEST_F(LevelFileIoCoverage,
       generated_mark_round_trips_and_classic_type_bytes_default_clear)
{
    constexpr std::size_t kTypeByteOffset = 42;

    constexpr int marked_id = 9405;
    const fs::path marked_fss = user_ / "scen/scen9405.fss";
    const fs::path marked_pix = user_ / "pix/scen9405.png";
    constexpr int classic_id = 9406;
    const fs::path classic_fss = user_ / "scen/scen9406.fss";
    const fs::path classic_pix = user_ / "pix/scen9406.png";
    ScopedFilesAbsent files(
        {marked_fss, marked_pix, classic_fss, classic_pix});
    ASSERT_TRUE(files.ready());

    GameWorld world(47);
    world.create_new_grid();
    world.type = SCEN_TYPE_CAN_EXIT;

    LevelFileMetadata metadata;
    metadata.generated = true;
    LevelFileIoError err = LevelFileIoError::SerializeFailed;
    ASSERT_TRUE(
        og::data::save_level_to_user_dir(world, marked_id, metadata, &err));
    EXPECT_EQ(LevelFileIoError::None, err);

    const std::vector<std::uint8_t> marked_bytes = read_bytes(marked_fss);
    ASSERT_GT(marked_bytes.size(), kTypeByteOffset);
    EXPECT_EQ(static_cast<unsigned char>(SCEN_TYPE_CAN_EXIT) |
                  static_cast<unsigned char>(SCEN_TYPE_GENERATED),
              marked_bytes[kTypeByteOffset]);

    GameWorld reloaded(47);
    LevelFileMetadata reloaded_metadata;
    err = LevelFileIoError::SerializeFailed;
    ASSERT_TRUE(og::data::load_level("scen9405.fss", reloaded,
                                     reloaded_metadata, &err));
    EXPECT_TRUE(reloaded_metadata.generated)
        << "the loader must surface the provenance mark in metadata";
    EXPECT_EQ(SCEN_TYPE_CAN_EXIT, reloaded.type)
        << "the sim-side type must never carry the provenance bit";

    // Round-trip through an unmarking save (metadata cleared): the byte
    // reverts to the classic value and the loader answers false — hand
    // campaigns stay byte-identical.
    metadata.generated = false;
    err = LevelFileIoError::SerializeFailed;
    ASSERT_TRUE(
        og::data::save_level_to_user_dir(world, classic_id, metadata, &err));
    const std::vector<std::uint8_t> classic_bytes = read_bytes(classic_fss);
    ASSERT_GT(classic_bytes.size(), kTypeByteOffset);
    EXPECT_EQ(static_cast<unsigned char>(SCEN_TYPE_CAN_EXIT),
              classic_bytes[kTypeByteOffset]);

    GameWorld classic(47);
    LevelFileMetadata classic_metadata;
    classic_metadata.generated = true; // stale caller value must be reset
    err = LevelFileIoError::SerializeFailed;
    ASSERT_TRUE(og::data::load_level("scen9406.fss", classic,
                                     classic_metadata, &err));
    EXPECT_FALSE(classic_metadata.generated)
        << "a classic type byte must load as generated == false";
    EXPECT_EQ(SCEN_TYPE_CAN_EXIT, classic.type);
}

// One placed object of a hand-built level file.
struct PlacedObject
{
    Order order;
    int family;
    std::int16_t x;
    std::int16_t y;
};

// A whole level file in any format the loader reads (2 to 11), laid out field
// by field as read_level_body consumes it. The game writes version 9 and
// later only, so an older file can only be built by hand.
std::vector<std::uint8_t> level_in_format(
    std::uint8_t version, std::string_view grid,
    const std::vector<PlacedObject>& objects)
{
    std::vector<std::uint8_t> bytes = {'F', 'S', 'S', version};
    append_fixed(bytes, grid, 8);
    if (version >= 6)
        append_fixed(bytes, "Resave", 30);
    if (version >= 5)
        append_native(bytes, std::uint8_t{0}); // scenario type
    if (version >= 8)
        append_native(bytes, std::int16_t{7}); // par
    if (version >= 9)
        append_native(bytes, std::int16_t{321}); // time limit
    append_native(bytes, static_cast<std::int16_t>(objects.size()));
    for (const PlacedObject& object : objects)
    {
        append_native(bytes, static_cast<std::uint8_t>(object.order));
        append_native(bytes, static_cast<std::uint8_t>(object.family));
        append_native(bytes, object.x);
        append_native(bytes, object.y);
        append_native(bytes, std::uint8_t{1}); // team
        append_native(bytes, std::uint8_t{0}); // facing
        append_native(bytes, std::uint8_t{0}); // command
        if (version >= 7)
            append_native(bytes, std::int16_t{2}); // level
        else if (version >= 3)
            append_native(bytes, std::uint8_t{2}); // level
        if (version >= 4)
            append_fixed(bytes, "", 12); // name
        bytes.resize(bytes.size() + (version == 2 ? 11u : 10u), 0); // reserved
    }
    if (version >= 3)
        append_native(bytes, std::uint8_t{0}); // description line count
    if (version >= 10)
        append_native(bytes, std::uint8_t{1}); // floor count
    if (version >= 11)
        append_native(bytes, std::uint8_t{0}); // floor 0 carries no decor
    return bytes;
}

// A level the loader accepts reaches its saved form in ONE save: load it,
// save it, load that, save again, and the two saves are the same bytes. This
// is the level-file fuzzer's property (tests/fuzz/fuzz_scenario.cpp), held
// here for every format the loader reads. The nightly fuzzer found it false
// for version 3 (six nights from 2026-12-05): that loader alone filed a
// treasure at the front of the object list, the saved file (always version 9
// or later) reloads it into the effects list, and the writer emits the lists
// in a fixed order, so the second save moved every treasure behind the other
// objects.
TEST_F(LevelFileIoCoverage,
       a_level_in_any_format_reaches_its_saved_form_in_one_save)
{
    const fs::path grid_png = user_ / "pix/lfioresv.png";
    const fs::path source_fss = user_ / "scen/lfio_resave_source.fss";
    const fs::path first_fss = user_ / "scen/lfio_resave_first.fss";
    const fs::path second_fss = user_ / "scen/lfio_resave_second.fss";
    ScopedFilesAbsent files({grid_png, source_fss, first_fss, second_fss});
    ASSERT_TRUE(files.ready());

    {
        TestGameWorld grid_owner;
        ASSERT_TRUE(write_pixie_png(grid_png.string().c_str(),
                                    grid_owner.world().grid));
    }

    // The file interleaves the three lists the loader files objects into.
    const std::vector<PlacedObject> placed = {
        {Order::Living, FAMILY_SOLDIER, 64, 64},
        {Order::Treasure, FAMILY_GOLD_BAR, 96, 64},
        {Order::Weapon, FAMILY_DOOR, 128, 64},
        {Order::Living, FAMILY_ARCHER, 160, 64},
    };
    // What the writer makes of them: object list, effects list, weapon list.
    const std::vector<std::uint8_t> saved_orders = {
        static_cast<std::uint8_t>(Order::Living),
        static_cast<std::uint8_t>(Order::Living),
        static_cast<std::uint8_t>(Order::Treasure),
        static_cast<std::uint8_t>(Order::Weapon),
    };
    // A version 9 file: 'FSS' + version + grid 8 + title 30 + type 1 + par 2
    // + time limit 2 + object count 2, then 33 bytes an object, then the
    // description line count.
    constexpr std::size_t kHeaderBytes = 49;
    constexpr std::size_t kObjectBytes = 33;

    for (std::uint8_t version = 2; version <= 11; ++version)
    {
        SCOPED_TRACE("level format version " + std::to_string(version));
        ASSERT_TRUE(write_bytes(
            source_fss, level_in_format(version, "lfioresv", placed)));

        TestGameWorld loaded;
        LevelFileMetadata metadata;
        LevelFileIoError err = LevelFileIoError::SerializeFailed;
        ASSERT_TRUE(og::data::load_level("lfio_resave_source.fss",
                                         loaded.world(), metadata, &err));
        ASSERT_EQ(LevelFileIoError::None, err);
        EXPECT_EQ(2u, loaded.world().oblist.size());
        EXPECT_EQ(1u, loaded.world().fxlist.size())
            << "a treasure belongs to the effects list in every format";
        EXPECT_EQ(1u, loaded.world().weaplist.size());

        err = LevelFileIoError::SerializeFailed;
        ASSERT_TRUE(og::data::save_level_scenario_file(
            loaded.world(), "scen/lfio_resave_first.fss", metadata, &err));
        ASSERT_EQ(LevelFileIoError::None, err);
        const std::vector<std::uint8_t> first = read_bytes(first_fss);
        ASSERT_EQ(kHeaderBytes + placed.size() * kObjectBytes + 1,
                  first.size());
        EXPECT_EQ(9, first[3]) << "a plain level saves as version 9";
        std::vector<std::uint8_t> first_orders;
        for (std::size_t i = 0; i < placed.size(); ++i)
            first_orders.push_back(first[kHeaderBytes + i * kObjectBytes]);
        EXPECT_EQ(saved_orders, first_orders);

        TestGameWorld reloaded;
        LevelFileMetadata reloaded_metadata;
        err = LevelFileIoError::SerializeFailed;
        ASSERT_TRUE(og::data::load_level("lfio_resave_first.fss",
                                         reloaded.world(), reloaded_metadata,
                                         &err));
        ASSERT_EQ(LevelFileIoError::None, err);
        err = LevelFileIoError::SerializeFailed;
        ASSERT_TRUE(og::data::save_level_scenario_file(
            reloaded.world(), "scen/lfio_resave_second.fss",
            reloaded_metadata, &err));
        ASSERT_EQ(LevelFileIoError::None, err);
        EXPECT_EQ(first, read_bytes(second_fss))
            << "saving a loaded level a second time must not move a byte";
    }
}

} // namespace
