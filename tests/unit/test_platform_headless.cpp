#include <openglad/core/constants.h>
#include <openglad/core/test_trace.h>
#include <openglad/gameplay/game_world.h>
#include <openglad/gameplay/families/belt.h>
#include <openglad/gameplay/families/family_descriptor.h>
#include <openglad/gameplay/families/family_registry.h>
#include <openglad/gameplay/gameplay_context.h>
#include <openglad/gameplay/guy.h>
#include <openglad/gameplay/script/pack_scripts.h>
#include <openglad/gameplay/walker.h>
#include <openglad/gameplay/input_state.h>
#include <openglad/interface/level_render.h>
#include <openglad/interface/level_runtime_data.h>
#include <openglad/interface/platform_bridge.h>
#include <openglad/interface/session_state.h>
#include <openglad/interface/ui/campaign_picker_session.h>
#include <openglad/interface/ui/cloud_save_client.h>
#include <openglad/interface/ui/picker.h>
#include <openglad/interface/ui/picker_common.h>
#include <openglad/interface/ui/terminal_menu_model.h>
#include <openglad/interface/ui/text_protocol.h>
#include <openglad/interface/walker_render.h>
#include <openglad/legacy/base.h>
#include <openglad/resources/campaign_metadata.h>
#include <openglad/resources/company.h>
#include <openglad/resources/filesystem.h>
#include <openglad/resources/gloader.h>
#include <openglad/resources/gparser.h>
#include <openglad/resources/io_common.h>
#include <openglad/resources/save_data.h>
#include <openglad/resources/level_data_hooks.h>
#include <openglad/resources/level_file_io.h>
#include <openglad/resources/og_file.h>
#include <openglad/gameplay/pixie_data.h>
#include <openglad/gameplay/mission.h>
#include <openglad/gameplay/obmap.h>

#include <gtest/gtest.h>

#include "test_settings_file.h"
#include "test_game_world_fixture.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <unistd.h>

// The headless hooks table members are file-local to
// src/server/headless_level_hooks.cpp now (the SDL platform keeps a
// wire_world_with_loader twin, so the names must not leak) — reach them
// through headless_level_data_hooks() / headless_entity_loader() only.
void clear_keyboard();
loader* headless_entity_loader();
bool yes_or_no_prompt(const char* title, const char* message, bool default_value);
int get_input_events();
walker* find_follow_leader();
int toInt(const std::string& s);
void input_state_from_sdl(InputState& out);
void emit_headless_unsupported_warnings_probe();
std::string get_asset_path();
bool load_settings();
void io_init(int argc, char* argv[]);
void io_exit();
void popup_dialog(const char* title, const char* message);
std::uint32_t random(std::uint32_t x);

namespace {

class EnvGuard {
public:
    explicit EnvGuard(const char* name)
        : name_(name)
    {
        if (const char* value = std::getenv(name)) {
            had_value_ = true;
            old_value_ = value;
        }
    }

    ~EnvGuard()
    {
        if (had_value_)
            setenv(name_, old_value_.c_str(), 1);
        else
            unsetenv(name_);
    }

private:
    const char* name_;
    bool had_value_ = false;
    std::string old_value_;
};

class StdinRedirect {
public:
    explicit StdinRedirect(const std::string& input)
        : input_(input)
        , old_(std::cin.rdbuf(input_.rdbuf()))
    {
    }

    ~StdinRedirect()
    {
        std::cin.rdbuf(old_);
    }

private:
    std::istringstream input_;
    std::streambuf* old_;
};

class CoutRedirect {
public:
    CoutRedirect()
        : old_(std::cout.rdbuf(output_.rdbuf()))
    {
    }

    ~CoutRedirect()
    {
        std::cout.rdbuf(old_);
    }

    std::string str() const { return output_.str(); }

private:
    std::ostringstream output_;
    std::streambuf* old_;
};

class StdoutSilencer {
public:
    StdoutSilencer()
        : saved_(dup(STDOUT_FILENO))
        , null_(std::fopen("/dev/null", "w"))
    {
        if (saved_ >= 0 && null_ != nullptr)
            dup2(fileno(null_), STDOUT_FILENO);
    }

    ~StdoutSilencer()
    {
        std::fflush(stdout);
        if (saved_ >= 0) {
            dup2(saved_, STDOUT_FILENO);
            close(saved_);
        }
        if (null_ != nullptr)
            std::fclose(null_);
    }

private:
    int saved_;
    FILE* null_;
};

// Captures fd-level stdout (std::printf) into a temp file; restore() puts
// the original stdout back and returns everything captured so far.
class StdoutCapture {
public:
    StdoutCapture()
        : saved_(dup(STDOUT_FILENO))
        , file_(std::tmpfile())
    {
        if (saved_ >= 0 && file_ != nullptr)
            dup2(fileno(file_), STDOUT_FILENO);
    }

    ~StdoutCapture()
    {
        (void)restore();
        if (file_ != nullptr)
            std::fclose(file_);
    }

    std::string restore()
    {
        std::fflush(stdout);
        if (saved_ >= 0) {
            dup2(saved_, STDOUT_FILENO);
            close(saved_);
            saved_ = -1;
        }
        if (file_ == nullptr)
            return {};
        std::string text;
        std::rewind(file_);
        char buffer[4096];
        std::size_t bytes = 0;
        while ((bytes = std::fread(buffer, 1, sizeof(buffer), file_)) > 0)
            text.append(buffer, bytes);
        return text;
    }

private:
    int saved_;
    std::FILE* file_;
};

PixieData make_pixie(unsigned char frames = 3, unsigned char w = 2, unsigned char h = 2)
{
    const std::size_t count = static_cast<std::size_t>(frames) * w * h;
    auto* data = new unsigned char[count];
    for (std::size_t i = 0; i < count; ++i)
        data[i] = static_cast<unsigned char>(i + 1);
    return PixieData(frames, w, h, data);
}

} // namespace

namespace og::ui {
int text_picker_testing_exercise_internal_paths();
int text_picker_testing_staged_view_scenario();
int text_picker_testing_launch_seed_matches_the_preview();
int text_picker_testing_launch_census_matches_the_preview();
int text_picker_testing_founding_is_reproducible_at_one_seed();
int text_picker_testing_hires_across_visits_draw_fresh_names();
int text_picker_testing_run_team_command(int command, const std::string& input,
                                         std::string& output,
                                         int& team_size_after);
int text_picker_testing_camp_level_row(bool cleared, short& scen_num,
                                       short& replay_level,
                                       short& replay_origin);
int text_picker_testing_run_game_resolves_replay_arm(int& level_after,
                                                     short& scen_after,
                                                     short& replay_level_after,
                                                     int& level_armed);
int text_picker_testing_campaign_select(const std::string& campaign,
                                        const std::string& input,
                                        std::string& output,
                                        std::string& returned,
                                        std::string& config_campaign_after,
                                        std::string& save_campaign_after,
                                        int& error_code);
std::string text_protocol_testing_format_event_text(std::string_view text);
std::string text_protocol_testing_json_mode(const GameWorld& world);
std::string text_protocol_testing_json_entity(const GameWorld& world,
                                              const walker& w, int index);
std::string text_protocol_testing_query(GameWorld& world, std::string_view line);
}

TEST(PlatformHeadless, production_platform_globals_preserve_headless_contracts)
{
    testing::internal::CaptureStderr();
    popup_dialog("Network", "Connection lost");
    EXPECT_EQ("[Network] Connection lost\n",
              testing::internal::GetCapturedStderr());

    EXPECT_EQ(0u, random(0)) << "the zero-bound guard answers 0";
    EXPECT_EQ(0u, random(1)) << "everything mod 1 is 0";

    // The bound alone is satisfied by a generator that never advances (a
    // state taken by value returns the same number forever), so pin the
    // progression too.
    std::set<std::uint32_t> distinct;
    for (int sample = 0; sample < 128; ++sample) {
        const std::uint32_t draw = random(17);
        EXPECT_LT(draw, 17u);
        distinct.insert(draw);
    }
    EXPECT_GT(distinct.size(), 1u)
        << "the legacy LCG must advance its static state across calls";
    // Two consecutive draws at a 1e6 bound out of a 2^32-period LCG cannot
    // coincide, so this is a stuck-state oracle, not a flake.
    EXPECT_NE(random(1000000u), random(1000000u))
        << "consecutive draws must differ: the state assignment is dropped";
}

TEST(PlatformHeadless, user_and_asset_paths_cover_normalization)
{
    EnvGuard config_guard("OPENGLAD_CONFIG_DIR");
    EnvGuard home_guard("HOME");

    setenv("OPENGLAD_CONFIG_DIR", "/tmp/openglad-headless///", 1);
    EXPECT_EQ("/tmp/openglad-headless/", get_user_path());

    // The trim loop stops at one character, so normalize_dir never sees an
    // empty path -- the reason there is no empty-path arm to cover.
    setenv("OPENGLAD_CONFIG_DIR", "///", 1);
    EXPECT_EQ("/", get_user_path());

    setenv("OPENGLAD_CONFIG_DIR", "", 1);
    setenv("HOME", "/tmp/openglad-home", 1);
    EXPECT_EQ("/tmp/openglad-home/.openglad/", get_user_path());

    unsetenv("OPENGLAD_CONFIG_DIR");
    unsetenv("HOME");
    EXPECT_EQ("./", get_user_path());

    const std::string asset_path = get_asset_path();
    ASSERT_FALSE(asset_path.empty());
    EXPECT_EQ('/', asset_path.back());
}

TEST(PlatformHeadless, hooks_and_entity_services_are_wired)
{
    const LevelDataHooks& hooks = headless_level_data_hooks();
    ASSERT_NE(nullptr, hooks.clear_stale_view_controls);
    ASSERT_NE(nullptr, hooks.draw);
    ASSERT_NE(nullptr, hooks.create_level_render);
    ASSERT_NE(nullptr, hooks.create_entity_factory);
    ASSERT_NE(nullptr, hooks.wire_world_entity_services);

    // Call each warn-stub twice through the table: the std::call_once-backed
    // warnings must emit AT MOST once per process, so a headless server does
    // not spam its log from a per-frame draw hook. "At most" (not "exactly")
    // because both once-flags are process-global and other cases in this
    // binary may already have spent them — a bare LogWarn regression still
    // prints twice here whatever the test order.
    hooks.clear_stale_view_controls(nullptr);
    hooks.clear_stale_view_controls(nullptr);
    clear_keyboard();

    const auto count_occurrences = [](const std::string& haystack,
                                      const std::string& needle) {
        std::size_t n = 0;
        for (std::size_t at = haystack.find(needle); at != std::string::npos;
             at = haystack.find(needle, at + needle.size()))
            ++n;
        return n;
    };

    testing::internal::CaptureStderr();
    hooks.draw(nullptr, nullptr);
    hooks.draw(nullptr, nullptr);
    const std::string draw_warnings = testing::internal::GetCapturedStderr();
    EXPECT_LE(count_occurrences(
                  draw_warnings,
                  "level_data_draw_impl: not supported in headless mode"),
              1u)
        << "call_once must not re-warn on every draw: " << draw_warnings;

    testing::internal::CaptureStderr();
    EXPECT_EQ(nullptr, hooks.create_level_render(nullptr));
    EXPECT_EQ(nullptr, hooks.create_level_render(nullptr));
    const std::string render_warnings = testing::internal::GetCapturedStderr();
    EXPECT_LE(count_occurrences(
                  render_warnings,
                  "create_level_render not supported in headless mode"),
              1u)
        << "call_once must not re-warn on every level render: "
        << render_warnings;

    EntityFactory factory = hooks.create_entity_factory();
    EXPECT_FALSE(static_cast<bool>(factory.attach_render));
    ASSERT_TRUE(static_cast<bool>(factory.report_error));
    factory.report_error("headless factory test error");

    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    GameWorld world(0);
    // A null world flows through the wiring guard untouched.
    hooks.wire_world_entity_services(nullptr, nullptr);
    hooks.wire_world_entity_services(&world, nullptr);
    ASSERT_TRUE(static_cast<bool>(world.entity_factory));
    ASSERT_TRUE(static_cast<bool>(world.entity_configurator));
    ASSERT_TRUE(static_cast<bool>(world.entity_derived_stats));

    std::unique_ptr<walker> entity =
        world.entity_factory(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, entity);
    EXPECT_FALSE(entity->has_render());
    EXPECT_NE(nullptr, world.entity_configurator(*entity, Order::Living, FAMILY_SOLDIER));
    world.entity_derived_stats(entity.get(), Order::Living, FAMILY_SOLDIER);
    world.entity_derived_stats(nullptr, Order::Living, FAMILY_SOLDIER);

    GameWorld world_two(0);
    hooks.wire_world_entity_services(&world_two, nullptr);
    EXPECT_TRUE(static_cast<bool>(world_two.entity_factory));

    LevelRender render;
    render.init_tiles(nullptr);
    render.reset_tiles(nullptr);
    render.draw_tile(0, 1, 2, nullptr);
    render.init_decor(nullptr);
    render.draw_decor(0, 1, 2, nullptr);
    og::runtime::VButtonDeleter{}(nullptr);
}

TEST(PlatformHeadless, io_init_installs_callable_headless_platform_bridge)
{
    EnvGuard config_guard("OPENGLAD_CONFIG_DIR");
    const std::filesystem::path config_dir =
        std::filesystem::temp_directory_path() / "openglad-headless-bridge";
    std::error_code ec;
    std::filesystem::remove_all(config_dir, ec);
    std::filesystem::create_directories(config_dir, ec);
    setenv("OPENGLAD_CONFIG_DIR", config_dir.string().c_str(), 1);

    char arg0[] = "og_unit_headless_platform";
    char* argv[] = {arg0, nullptr};
    io_init(1, argv);

    const PlatformBridge& bridge = platform_bridge();
    ASSERT_TRUE(static_cast<bool>(bridge.present_frame));
    ASSERT_TRUE(static_cast<bool>(bridge.play_sound));
    ASSERT_TRUE(static_cast<bool>(bridge.play_music));
    ASSERT_TRUE(static_cast<bool>(bridge.stop_music));
    ASSERT_TRUE(static_cast<bool>(bridge.create_surface));
    ASSERT_TRUE(static_cast<bool>(bridge.list_relay_rooms));

    bridge.present_frame();
    bridge.play_sound(7);
    bridge.play_music("theme.ogg");
    bridge.stop_music();
    EXPECT_EQ(nullptr, bridge.create_surface(320, 200));
    EXPECT_TRUE(bridge.list_relay_rooms("http://relay", "campaign").empty());

    (void)load_settings();

    std::filesystem::remove_all(config_dir, ec);
}

namespace {

// io_init runs its body only on a FRESH PhysFS: PHYSFS_init returns 0 when
// PhysFS is already up, and io_init bails out on that. The unit main
// initialises one filesystem for the whole binary, so a test that wants the
// real io_init path has to hand it a clean slate — and put the harness's
// filesystem, mounted-campaign bookkeeping and pack-script registry back
// exactly as they were, or every later test in the binary inherits the
// wreckage.
class FreshFilesystemForIoInit {
public:
    FreshFilesystemForIoInit()
        : user_path_(get_user_path())
        , campaign_(get_mounted_campaign())
        , scripts_(og::script::pack_scripts())
        , chunks_(og::script::pack_family_chunks())
        , modules_(og::script::pack_lib_modules())
    {
        (void)og::resources::deinit();
        set_mounted_campaign_for_testing("");
        // All three registries, because all three are what a mount fills:
        // core's behavior is families/ + lib/ and nothing under scripts/.
        og::script::clear_pack_scripts();
        og::script::clear_pack_family_chunks();
        og::script::clear_pack_lib_modules();
    }

    // Runs AFTER the caller's EnvGuard has restored OPENGLAD_CONFIG_DIR
    // (reverse declaration order), so get_user_path() is the harness path
    // again by the time the campaign is remounted.
    ~FreshFilesystemForIoInit()
    {
        (void)og::resources::deinit();
        set_mounted_campaign_for_testing("");
        (void)og::resources::init("og_unit_headless_platform");
        (void)og::resources::set_write_dir(user_path_);
        (void)og::resources::mount(user_path_.c_str(), nullptr, 1);
        if (!campaign_.empty())
            (void)mount_campaign_package_with_error(campaign_);
        og::script::clear_pack_scripts();
        for (const og::script::PackScript& script : scripts_)
            og::script::register_pack_script(script);
        og::script::clear_pack_family_chunks();
        for (const og::script::PackScript& chunk : chunks_)
            og::script::register_pack_family_chunk(chunk);
        og::script::clear_pack_lib_modules();
        for (const og::script::PackLibModule& module : modules_)
            og::script::register_pack_lib_module(module);
    }

private:
    std::string user_path_;
    std::string campaign_;
    std::vector<og::script::PackScript> scripts_;
    std::vector<og::script::PackScript> chunks_;
    std::vector<og::script::PackLibModule> modules_;
};

}  // namespace

// Headless clients run the same deterministic sim as the SDL client, so
// io_init must leave the process with the class-pack BEHAVIOR registered —
// not just the descriptor data. The moment a family's behavior lives only in
// pack Lua, openglad_text / openglad_server / openglad_curses would
// otherwise silently run with no behavior at all. In v3 that behavior
// reaches the VM through two registries: the families/*.lua chunks (which
// carry both the declaration and its hooks) and the lib/*.lua modules they
// og.use. Core ships nothing under scripts/ any more, so an empty script
// registry is no longer evidence of anything.
TEST(PlatformHeadless, io_init_registers_class_pack_scripts)
{
    FreshFilesystemForIoInit filesystem_guard;
    ASSERT_TRUE(og::script::pack_family_chunks().empty());

    EnvGuard config_guard("OPENGLAD_CONFIG_DIR");
    const std::filesystem::path config_dir =
        std::filesystem::temp_directory_path() / "openglad-headless-packs";
    std::error_code ec;
    std::filesystem::remove_all(config_dir, ec);
    std::filesystem::create_directories(config_dir, ec);
    setenv("OPENGLAD_CONFIG_DIR", config_dir.string().c_str(), 1);

    char arg0[] = "og_unit_headless_platform";
    char* argv[] = {arg0, nullptr};
    io_init(1, argv);

    const std::vector<og::script::PackScript>& chunks =
        og::script::pack_family_chunks();
    EXPECT_FALSE(chunks.empty())
        << "headless io_init must register the mounted packs' declarations";

    // The soldier's declaration and behavior are one file under families/,
    // and the shared behavior the other families reference is under lib/, so
    // the mount has to fill both registries to have filled either.
    bool has_core_pack = false;
    bool has_core_soldier = false;
    bool has_core_lib = false;
    for (const og::script::PackScript& chunk : chunks) {
        if (chunk.pack_id != "core")
            continue;
        has_core_pack = true;
        EXPECT_FALSE(chunk.source.empty())
            << "registered family chunk has no source: " << chunk.chunk_name;
        if (chunk.chunk_name == "packs/core/families/living-00-soldier.lua")
            has_core_soldier = true;
    }
    for (const og::script::PackLibModule& module :
         og::script::pack_lib_modules()) {
        if (module.pack_id != "core")
            continue;
        EXPECT_FALSE(module.source.empty())
            << "registered lib module has no source: " << module.chunk_name;
        if (module.name == "weapon_projectiles")
            has_core_lib = true;
    }
    EXPECT_TRUE(has_core_pack)
        << "the shipped core pack must be registered by headless io_init";
    EXPECT_TRUE(has_core_soldier)
        << "core pack declarations must be readable through the headless "
           "packs mount";
    EXPECT_TRUE(has_core_lib)
        << "the shared behavior a declaration og.uses must be mounted too";

    // refresh_pack_scripts also does what the old install_classpacks() call
    // did; the descriptor registries must still come out populated.
    const FamilyDescriptor* soldier = get_family_descriptor(FAMILY_SOLDIER);
    ASSERT_NE(nullptr, soldier);
    EXPECT_STREQ("SOLDIER", soldier->name)
        << "headless io_init must still install pack descriptor data";

    std::filesystem::remove_all(config_dir, ec);
}

// Headless io_init with an unusable user directory fails LOUDLY and stops
// before mounting anything: OPENGLAD_CONFIG_DIR names a regular file, so
// create_dir cannot make it a directory and PhysFS refuses it as the write
// dir. The error names the path, and no pack chunk is registered (nothing
// was mounted to register from). Paired positive control:
// io_init_registers_class_pack_scripts, where the same io_init with a real
// directory registers the core pack.
TEST(PlatformHeadless, io_init_with_a_file_for_the_user_dir_fails_loudly_and_mounts_nothing)
{
    FreshFilesystemForIoInit filesystem_guard;
    ASSERT_TRUE(og::script::pack_family_chunks().empty());

    EnvGuard config_guard("OPENGLAD_CONFIG_DIR");
    const std::filesystem::path not_a_dir =
        std::filesystem::temp_directory_path() / "openglad-headless-notadir";
    std::error_code ec;
    std::filesystem::remove_all(not_a_dir, ec);
    {
        std::ofstream file(not_a_dir);
        file << "a regular file where the user directory should be\n";
        ASSERT_TRUE(file.good());
    }
    setenv("OPENGLAD_CONFIG_DIR", not_a_dir.string().c_str(), 1);
    const std::string user_path = get_user_path();
    ASSERT_EQ(not_a_dir.string() + "/", user_path);

    char arg0[] = "og_unit_headless_platform";
    char* argv[] = {arg0, nullptr};
    testing::internal::CaptureStderr();
    io_init(1, argv);
    const std::string err = testing::internal::GetCapturedStderr();

    EXPECT_NE(std::string::npos,
              err.find("io_init(headless): Failed to set write dir: " +
                       user_path))
        << err;
    EXPECT_TRUE(og::script::pack_family_chunks().empty())
        << "io_init must stop at the write-dir failure: nothing mounted, "
           "nothing registered";
    EXPECT_EQ("", get_mounted_campaign())
        << "no default campaign is mounted after the early stop";
    EXPECT_TRUE(std::filesystem::is_regular_file(not_a_dir))
        << "the user's file is left alone";

    std::filesystem::remove_all(not_a_dir, ec);
}

TEST(PlatformHeadless, unsupported_platform_functions_return_documented_defaults)
{
    EXPECT_TRUE(yes_or_no_prompt("headless", "default true", true));
    EXPECT_FALSE(yes_or_no_prompt("headless", "default false", false));
    EXPECT_EQ(0, get_input_events());
    EXPECT_EQ(nullptr, find_follow_leader());

    EXPECT_EQ(NewFileIoError::OpenWriteFailed,
              create_new_map_pix_with_error("headless-map.png", 3, 4));
    EXPECT_EQ(NewFileIoError::OpenWriteFailed,
              create_new_pix_with_error("headless-pix.png", 3, 4, 7));
    EXPECT_EQ(NewFileIoError::OpenWriteFailed,
              create_new_campaign_descriptor_with_error("headless-campaign.yaml"));
    EXPECT_EQ(NewFileIoError::OpenWriteFailed,
              create_new_scen_file_with_error("headless-scen", "scen0001"));

    PixieData pixie = make_pixie(1, 1, 1);
    load_map_data(&pixie);

    EXPECT_EQ(42, toInt("42"));
    EXPECT_EQ(-7, toInt("-7"));
    EXPECT_EQ(0, toInt("not-a-number"));

    InputState input;
    input.timer_wait_request = 12;
    input_state_from_sdl(input);
    EXPECT_EQ(kNoTimerWaitRequest, input.timer_wait_request);

    emit_headless_unsupported_warnings_probe();
}

TEST(PlatformHeadless, walker_render_stubs_keep_sim_state_without_render_component)
{
    PixieData pixie = make_pixie();
    WalkerRender render(pixie);
    EXPECT_EQ(nullptr, render.bmp_data());
    render.set_frame(1);
    render.set_data(pixie);

    walker entity(pixie);
    EXPECT_FALSE(entity.has_render());
    EXPECT_EQ(2, entity.sizex());
    EXPECT_EQ(2, entity.sizey());
    EXPECT_EQ(nullptr, entity.bmp_data());
    EXPECT_EQ(1, entity.set_frame(2));
    EXPECT_EQ(2, entity.frame());
    EXPECT_EQ(0, entity.set_frame(-1));
    EXPECT_EQ(0, entity.set_frame(3));
    entity.set_direct_frame(5);
    EXPECT_EQ(5, entity.frame());

    PixieData replacement = make_pixie(2, 4, 5);
    entity.set_data(replacement);
    EXPECT_EQ(4, entity.sizex());
    EXPECT_EQ(5, entity.sizey());
    EXPECT_EQ(1, entity.set_frame(1));
    EXPECT_EQ(0, entity.set_frame(2));
}

TEST(PlatformHeadless, text_protocol_session_covers_commands_and_load_failure)
{
    // Order-independent: install the packages AND mount the one whose level 1
    // the session loads — the protocol session reads the mounted package and
    // does not mount anything itself.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    {
        StdinRedirect input(
            "path 0\n"       // missing entity diagnostic
            "path 1\n"       // known entity before AI selects a foe
            "tick 0\n"
            "tick -5\n"
            "events\n"
            "state\r\n"
            "path 1\n"       // same entity after AI selects a foe
            "grid 0 -1 -1 1 1\n" // clips negative cells from the query
            "obat 0 0 0\n"   // valid, empty collision-map cell
            "obat 0 24 58\n" // player start cell contains an entity
            "unknown\n"
            "quit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.level = 1;
        args.team_families = {FAMILY_SOLDIER, FAMILY_ELF};
        args.seed = 99;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos, text.find("\"status\":\"ready\""));
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"tick\",\"count\":1"));
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"events\""));
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"state\""));
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"path\",\"eid\":0,\"error\":"))
            << "path must report a missing entity as a protocol error";
        const std::size_t known_path =
            text.find("\"cmd\":\"path\",\"eid\":1,");
        ASSERT_NE(std::string::npos, known_path)
            << "path must inspect a known entity without mutating it";
        EXPECT_NE(std::string::npos, text.find("\"foe\":", known_path))
            << "a known entity path report must include its target state";
        EXPECT_NE(std::string::npos, text.find("\"foe\":null"))
            << "the diagnostic must represent an entity with no target";
        EXPECT_NE(std::string::npos, text.find("\"foe\":{\"eid\":"))
            << "the diagnostic must represent an entity's selected target";
        EXPECT_NE(std::string::npos, text.find("\"path_len\":"))
            << "a selected target must produce a pathfinding report";
        EXPECT_NE(std::string::npos,
                  text.find("\"dormant\":false,\"hidden\":false"))
            << "every entity line reports whether it is hidden, beside dormant";
        EXPECT_NE(std::string::npos,
                  text.find("\"dead\":false,\"timer\":\"\",\"timer_ticks\":0}"))
            << "every entity line ends with the seat's countdown, empty here";
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"grid\",\"level\":0,\"rows\":["));
        EXPECT_NE(std::string::npos, text.find("\"y\":0,\"cells\":[[0,"))
            << "negative grid bounds must be clipped";
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"obat\",\"level\":0,\"cx\":0,"
                            "\"cy\":0,\"entries\":[]"));
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"obat\",\"level\":0,\"cx\":24,"
                            "\"cy\":58,\"entries\":[{"))
            << "the deployed player must be registered in the collision map";
        EXPECT_NE(std::string::npos, text.find("unknown command: unknown"));
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"quit\",\"status\":\"ok\""));
    }

    {
        StdinRedirect input("quit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.level = 9999;
        EXPECT_EQ(1, og::ui::run_text_protocol_session(args));
    }

    {
        StdinRedirect input("quit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "missing-protocol-campaign";
        args.level = 1;
        EXPECT_EQ(1, og::ui::run_text_protocol_session(args))
            << "a missing campaign package must fail before level loading";
    }
}

// #500: a text-client crew member of a pack class from 128 up keeps its class
// in its hero's record (--team 200). The record kept a signed byte until #500,
// so class 200 read back as -56. No protocol output prints the record's class
// (census prints the body's), so the session's trace reports it. No pack
// claims class 200 here: only the class is asserted.
TEST(PlatformHeadless, a_protocol_crew_member_of_class_200_keeps_its_class)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    trace_clear();
    StdinRedirect input("quit\n");
    CoutRedirect output;
    og::ui::TextProtocolArgs args;
    args.level = 1;
    args.team_families = {FAMILY_SOLDIER, 200};
    args.team_level = 0;
    EXPECT_EQ(0, og::ui::run_text_protocol_session(args));
    EXPECT_TRUE(trace_contains("text_protocol", "crew 0 class=0 body=0"))
        << "control: a soldier crew member is class 0";
    EXPECT_TRUE(trace_contains("text_protocol", "crew 1 class=200 "))
        << "the class-200 crew member's record keeps its class";
}

TEST(PlatformHeadless, text_protocol_census_reports_teams_named_heroes_and_crew)
{
    // Westlands level 2 (The Forest Road) carries a PLACED named hero
    // ("The Bearer", the entity SAVE_ALL actually watches) plus hostile
    // delayed spawns, so one level exercises team_counts, dormant_counts,
    // named, and crew in a single census. --team-level=5 must show up as
    // the crew guys' level.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("westlands"));

    {
        StdinRedirect input("census\ntick 3\ncensus\nquit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "westlands";
        args.level = 2;
        args.team_families = {FAMILY_SOLDIER, FAMILY_ELF};
        args.seed = 7;
        args.team_level = 5;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"census\""));
        EXPECT_NE(std::string::npos, text.find("\"team_counts\":["));
        EXPECT_NE(std::string::npos, text.find("\"dormant_counts\":["));
        EXPECT_NE(std::string::npos, text.find("\"named\":["))
            << "census must list placed named heroes";
        EXPECT_NE(std::string::npos, text.find("\"name\":\"The Bearer\""))
            << "the placed SAVE_ALL hero must appear in the census";
        EXPECT_NE(std::string::npos, text.find("\"crew\":["));
        EXPECT_NE(std::string::npos, text.find("\"name\":\"Player1\""));
        EXPECT_NE(std::string::npos, text.find("\"level\":5"))
            << "--team-level must upgrade the spawned crew";
        EXPECT_NE(std::string::npos, text.find("\"dead\":false"));
    }

    {
        // team_level=0 keeps the legacy loader-default guy (level 1).
        StdinRedirect input("census\nquit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "westlands";
        args.level = 2;
        args.team_families = {FAMILY_SOLDIER};
        args.seed = 7;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos, text.find("\"name\":\"Player1\""));
        EXPECT_NE(std::string::npos, text.find("\"level\":1"));
        EXPECT_EQ(std::string::npos, text.find("\"level\":5"));
    }

    // Leave the default campaign mounted for order-independence.
    ASSERT_EQ(CampaignPackageIoError::None,
                  mount_campaign_package_with_error("gladiator"));
}

TEST(PlatformHeadless, text_protocol_serializes_shipped_mode_state)
{
    restore_default_campaigns();
    struct RestoreDefaultCampaignMount
    {
        ~RestoreDefaultCampaignMount()
        {
            (void)mount_campaign_package_with_error("gladiator");
        }
    } restore_default_campaign_mount;

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    // The --protocol CLI shape carries no match knobs on purpose: there is
    // no picker save behind it, so every FILL band sits at its stored NONE
    // (E1). Amendment 4's E3 then decides which shipped map this oracle can
    // use: a mode level whose SECOND team exists only when a host turns a
    // wheel can no longer activate from here at all. Onslaught is the one
    // that still can — it ships its own troops on both sides, so the mode
    // owns the level with no wheel in the picture. The arm below pins the
    // other half on the CTF map this test used to drive.
    {
        StdinRedirect input("tick 2\nstate\nquit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "modes";
        args.level = 801;
        args.team_families = {FAMILY_SOLDIER};
        args.seed = 7;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos,
                  text.find("\"status\":\"ready\",\"level\":801,"
                            "\"title\":\"Onslaught: TWIN SPIRES\""));
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"tick\",\"count\":2"));
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"state\""));

        // The shipped mode Lua activates on the first scripted tick and
        // names itself through og.set_mode_name; the mode block is the ONLY
        // match-state channel.
        EXPECT_NE(std::string::npos,
                  text.find("\"mode\":{\"active\":true,\"name\":\"ONSLAUGHT\","
                            "\"winner_team\":-1"))
            << "the shipped scen801 must activate its Lua mode";
        EXPECT_NE(std::string::npos, text.find("\"hud\":["))
            << "the mode block carries the HUD channel";
        EXPECT_EQ(std::string::npos, text.find("\"ctf\":"))
            << "the retired CTF JSON block must not be emitted";
        EXPECT_NE(std::string::npos,
                  text.find("\"cmd\":\"quit\",\"status\":\"ok\""));
    }

    // E3, on the knob-less surface: scen 500 authors no units of its own, so
    // a CLI crew (one family, all of it on team 0) is the only team standing
    // and no FAIR opponent is matched in on its behalf. The mode block is
    // still emitted — it just honestly reads inactive.
    {
        StdinRedirect input("tick 2\nstate\nquit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "modes";
        args.level = 500;
        args.team_families = {FAMILY_SOLDIER};
        args.seed = 7;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos,
                  text.find("\"status\":\"ready\",\"level\":500,"
                            "\"title\":\"CTF: FIRST BLOOD\""));
        EXPECT_NE(std::string::npos,
                  text.find("\"mode\":{\"active\":false,\"name\":\"\","
                            "\"winner_team\":-1"))
            << "with every wheel at NONE the CTF map has one team (E3)";
        EXPECT_EQ(std::string::npos, text.find("\"ctf\":"))
            << "the retired CTF JSON block must not be emitted";
    }

    EXPECT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// The text client's HUD is its "state" line: every living carries the
// seat's countdown from the shared model the SDL and curses HUDs read
// (og::sim::seat_timer), appended after "dead" so the dormant/hidden
// adjacency above stays put. A possessed body reads POSSESS and its ticks;
// a plain living and a non-living read empty; with the setting off the
// kit's possession is gone and a classic potion's clock still shows.
//
// RED (run by hand): the `timer.label != nullptr ? timer.label : ""` read
// replaced by "" -> the possessed line prints "timer":"".
TEST(PlatformHeadless, text_state_line_carries_the_seats_countdown)
{
    GameWorld world(996);
    world.entity_factory = [](Order, std::int32_t) {
        return std::make_unique<walker>();
    };
    world.new_specials = 1;
    walker* host = world.add_ob(Order::Living, FAMILY_ORC);
    walker* plain = world.add_ob(Order::Living, FAMILY_SOLDIER);
    walker* fx = world.add_ob(Order::FX, 1);
    ASSERT_TRUE(host && plain && fx);
    host->set_order(Order::Living);
    plain->set_order(Order::Living);
    fx->set_order(Order::FX);
    host->set_possess_link(4242u);
    host->set_possess_ticks(580);
    fx->set_speed_bonus_left(50);

    const std::string possessed =
        og::ui::text_protocol_testing_json_entity(world, *host, 0);
    EXPECT_NE(std::string::npos,
              possessed.find("\"dead\":false,\"timer\":\"POSSESS\","
                             "\"timer_ticks\":580}"))
        << possessed;
    const std::string bare =
        og::ui::text_protocol_testing_json_entity(world, *plain, 1);
    EXPECT_NE(std::string::npos,
              bare.find("\"timer\":\"\",\"timer_ticks\":0}"))
        << bare;
    const std::string effect =
        og::ui::text_protocol_testing_json_entity(world, *fx, 2);
    EXPECT_NE(std::string::npos,
              effect.find("\"timer\":\"\",\"timer_ticks\":0}"))
        << "only a living is asked for a countdown: " << effect;

    world.new_specials = 0;
    EXPECT_NE(std::string::npos,
              og::ui::text_protocol_testing_json_entity(world, *host, 0)
                  .find("\"timer\":\"\",\"timer_ticks\":0}"))
        << "a kit's possession is not shown with the setting off";

    // The classic timers show with the setting off: the invulnerability
    // potion's clock.
    // RED (run by hand): the classic offers dropped from seat_timer (the old
    // OFF return put back) -> the plain line prints "timer":"".
    plain->set_invulnerable_left(36);
    const std::string potion =
        og::ui::text_protocol_testing_json_entity(world, *plain, 1);
    EXPECT_NE(std::string::npos,
              potion.find("\"timer\":\"INVINCIBLE\",\"timer_ticks\":36}"))
        << "a classic timer shows with the setting off: " << potion;
}

// The text client's lines name the index of the level that holds a walker
// ("level"; a lone world is level 0) and never a floor; grid and obat take a
// level index, and an index the mission does not hold is an error; state
// lists every level's walkers, the indices running on across the levels;
// path solves in the walker's own level.
TEST(PlatformHeadless, text_queries_name_the_level_of_a_mission)
{
    TestGameWorld tw;
    GameWorld& world = tw.world();
    walker* const top = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, top);
    top->setxy(32, 32);

    // A lone world: level 0.
    const std::string lone = og::ui::text_protocol_testing_query(world, "state");
    EXPECT_NE(std::string::npos, lone.find("\"x\":32,\"y\":32,\"level\":0,\"hp\":")) << lone;
    EXPECT_EQ(std::string::npos, lone.find("\"floor\":")) << lone;
    const std::string lone_obat = og::ui::text_protocol_testing_query(world, "obat 0 2 2");
    EXPECT_EQ(0u, lone_obat.find("{\"cmd\":\"obat\",\"level\":0,\"cx\":2,\"cy\":2,\"entries\":[{"))
        << lone_obat;

    world.id = 1;
    auto made = std::make_unique<GameWorld>(5u);
    made->clear();
    made->create_new_grid();
    made->id = 2;
    GameWorld* const cellar = og::mission::make_root(world).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);
    cellar->grid.data[static_cast<std::size_t>(4 + cellar->grid.w * 3)] =
        static_cast<unsigned char>(PIX_WATER1);
    walker* deep = nullptr;
    walker* prey = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        deep = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
        prey = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, deep);
        ASSERT_NE(nullptr, prey);
        deep->setxy(64, 48);
        prey->setxy(160, 48);
        prey->set_team_num(1);
        deep->set_foe(prey);
    }
    const std::string deep_id = std::to_string(deep->entity_id());

    const std::string state = og::ui::text_protocol_testing_query(world, "state");
    EXPECT_NE(std::string::npos, state.find("\"x\":32,\"y\":32,\"level\":0,\"hp\":")) << state;
    EXPECT_NE(std::string::npos,
              state.find("{\"id\":1,\"eid\":" + deep_id + ","))
        << "the cellar's walkers follow the entry level's: " << state;
    EXPECT_NE(std::string::npos, state.find("\"x\":64,\"y\":48,\"level\":1,\"hp\":")) << state;
    EXPECT_EQ(std::string::npos, state.find("\"floor\":")) << state;

    const std::string grid = og::ui::text_protocol_testing_query(world, "grid 1 4 3 4 3");
    EXPECT_EQ("{\"cmd\":\"grid\",\"level\":1,\"rows\":[{\"y\":3,\"cells\":[[4,2,0,1]]}]}\n", grid)
        << "the cellar's water tile, closed, with its one walker";
    const std::string obat = og::ui::text_protocol_testing_query(world, "obat 1 4 3");
    EXPECT_EQ(0u, obat.find("{\"cmd\":\"obat\",\"level\":1,\"cx\":4,\"cy\":3,\"entries\":[{\"eid\":" +
                            deep_id + ","))
        << obat;
    EXPECT_NE(std::string::npos, obat.find("\"x\":64,\"y\":48,\"level\":1,\"dead\":false}"))
        << obat;
    EXPECT_EQ("{\"cmd\":\"obat\",\"level\":5,\"error\":\"no such level\"}\n",
              og::ui::text_protocol_testing_query(world, "obat 5 0 0"));
    EXPECT_EQ("{\"cmd\":\"grid\",\"level\":-1,\"error\":\"no such level\"}\n",
              og::ui::text_protocol_testing_query(world, "grid -1 0 0 1 1"));

    const std::string path = og::ui::text_protocol_testing_query(world, "path " + deep_id);
    EXPECT_EQ(0u, path.find("{\"cmd\":\"path\",\"eid\":" + deep_id +
                            ",\"x\":64,\"y\":48,\"level\":1,\"foe\":{\"eid\":" +
                            std::to_string(prey->entity_id()) +
                            ",\"x\":160,\"y\":48,\"level\":1},\"path_len\":"))
        << path;
    const std::size_t cells = path.find("\"path\":[[");
    ASSERT_NE(std::string::npos, cells) << path;
    EXPECT_NE(std::string::npos, path.find(",1]", cells)) << path;
    EXPECT_EQ(std::string::npos, path.find(",0]", cells))
        << "every cell names the cellar: " << path;
    EXPECT_EQ("", og::ui::text_protocol_testing_query(world, "quit"));
}

// The census counts and lists every level of a mission: the foes and the
// hero who stand in a member level are in the team counts, the named list
// and the crew, each record with the index of its level ("level_index": a
// crew record's "level" is its character's experience). A lone level prints
// exactly what it always printed, with no level field.
TEST(PlatformHeadless, text_census_counts_and_lists_every_level_of_a_mission)
{
    TestGameWorld tw;
    GameWorld& world = tw.world();
    walker* const homer = world.add_ob(Order::Living, FAMILY_SOLDIER);
    ASSERT_NE(nullptr, homer);
    homer->stats()->name = "Homer";
    homer->set_team_num(0);
    const auto hp_of = [](const walker* w) {
        std::ostringstream os;
        os << w->stats()->hitpoints();
        return os.str();
    };

    const std::string lone = og::ui::text_protocol_testing_query(world, "census");
    EXPECT_EQ("{\"cmd\":\"census\",\"tick\":" + std::to_string(world.tick_count_) +
                  ",\"team_counts\":[1,0,0,0,0,0,0,0],\"dormant_counts\":[0,0,0,0,0,0,0,0],"
                  "\"named\":[{\"name\":\"Homer\",\"team\":0,\"hp\":" + hp_of(homer) +
                  ",\"dead\":false}],\"crew\":[]}\n",
              lone)
        << "a lone level's census is what it always was";

    world.id = 1;
    auto made = std::make_unique<GameWorld>(5u);
    made->clear();
    made->create_new_grid();
    made->id = 2;
    GameWorld* const cellar = og::mission::make_root(world).add_level(std::move(made));
    ASSERT_NE(nullptr, cellar);
    walker* wanda = nullptr;
    {
        og::mission::MissionLevelScope in_cellar(*cellar);
        wanda = cellar->add_ob(Order::Living, FAMILY_SOLDIER);
        ASSERT_NE(nullptr, wanda);
        wanda->set_team_num(0);
        wanda->stats()->name = "Wanda";
        auto character = std::make_unique<guy>(FAMILY_SOLDIER);
        character->name = "Wanda";
        character->level = 4;
        wanda->set_owned_myguy(std::move(character));
        for (int i = 0; i < 3; ++i)
        {
            walker* const foe = cellar->add_ob(Order::Living, FAMILY_ORC);
            ASSERT_NE(nullptr, foe);
            foe->set_team_num(1);
            if (i == 2)
                foe->set_dormant(true);
        }
    }

    const std::string census = og::ui::text_protocol_testing_query(world, "census");
    EXPECT_NE(std::string::npos,
              census.find("\"team_counts\":[2,2,0,0,0,0,0,0],\"dormant_counts\":[0,1,0,0,0,0,0,0]"))
        << "the cellar's hero and foes are counted: " << census;
    EXPECT_NE(std::string::npos,
              census.find("\"named\":[{\"name\":\"Homer\",\"team\":0,\"hp\":" + hp_of(homer) +
                          ",\"dead\":false,\"level_index\":0},{\"name\":\"Wanda\",\"team\":0,"
                          "\"hp\":" + hp_of(wanda) + ",\"dead\":false,\"level_index\":1}]"))
        << census;
    EXPECT_NE(std::string::npos,
              census.find("\"crew\":[{\"name\":\"Wanda\",\"family\":" +
                          std::to_string(static_cast<int>(FAMILY_SOLDIER)) +
                          ",\"level\":4,\"hp\":" + hp_of(wanda) + ",\"max_hp\":"))
        << census;
    EXPECT_NE(std::string::npos, census.find(",\"dead\":false,\"level_index\":1}]}"))
        << "the crew record names the cellar: " << census;
}

// The ready line's num_entities counts the object list of every level of the
// mission, as state does: on Westlands 9 (The Lost Delve) the catacomb under
// the crypt holds objects of its own, and the ready line names as many
// entities as the state printed straight after it lists.
// Break: the ready line counting the entry level's object list alone.
TEST(PlatformHeadless, text_ready_line_counts_the_objects_of_every_level)
{
    restore_default_campaigns();
    struct RestoreDefaultCampaignMount
    {
        ~RestoreDefaultCampaignMount()
        {
            (void)mount_campaign_package_with_error("gladiator");
        }
    } restore_default_campaign_mount;
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("westlands"));

    StdinRedirect input("state\nquit\n");
    CoutRedirect output;
    og::ui::TextProtocolArgs args;
    args.campaign = "westlands";
    args.level = 9;
    args.team_families = {FAMILY_SOLDIER};
    args.seed = 7;
    ASSERT_EQ(0, og::ui::run_text_protocol_session(args));
    const std::string text = output.str();

    const std::string count_key = "\"num_entities\":";
    const std::size_t count_at = text.find(count_key);
    ASSERT_NE(std::string::npos, count_at) << text;
    const int num_entities = std::stoi(text.substr(count_at + count_key.size()));

    const std::string list_key = "\"cmd\":\"state\",\"entities\":[";
    const std::size_t list_at = text.find(list_key);
    ASSERT_NE(std::string::npos, list_at) << text;
    const std::size_t list_end = text.find("],\"weapons\":[", list_at);
    ASSERT_NE(std::string::npos, list_end) << text;
    const std::string entities = text.substr(list_at, list_end - list_at);
    int listed = 0;
    for (std::size_t at = entities.find("{\"id\":"); at != std::string::npos;
         at = entities.find("{\"id\":", at + 1))
        ++listed;

    EXPECT_NE(std::string::npos, entities.find(",\"level\":1,"))
        << "the catacomb holds objects of its own";
    EXPECT_EQ(listed, num_entities) << "every level's objects, as state lists them";
}

// The scripted-mode observability block, byte-pinned (the json_ctf literal
// pin's twin). The emitter reads only ModeState, so a hand-built world pins
// the exact JSON shape all headless harnesses will parse.
TEST(PlatformHeadless, text_protocol_json_mode_literal_shape)
{
    GameWorld world(997);
    world.type |= SCEN_TYPE_SCRIPTED;
    world.mode.active = true;
    std::strncpy(world.mode.name.data(), "CTF", world.mode.name.size() - 1);
    world.mode.vars[0] = 5;
    world.mode.vars[63] = -2;
    world.mode.hud[1].team = 0;
    std::strncpy(world.mode.hud[1].text.data(), "2H",
                 world.mode.hud[1].text.size() - 1);
    world.mode.beacons[2].entity_id = 123;
    world.mode.beacons[2].team = 2;

    std::string vars = "5";
    for (int i = 1; i < og::sim::kModeVarCount - 1; ++i)
        vars += ",0";
    vars += ",-2";
    const std::string expected =
        "{\"active\":true,\"name\":\"CTF\",\"winner_team\":-1,"
        "\"vars\":[" + vars + "],"
        "\"hud\":[{\"team\":0,\"text\":\"2H\"}],"
        "\"beacons\":[{\"id\":123,\"team\":2}],"
        "\"cameras\":[]}";
    EXPECT_EQ(expected, og::ui::text_protocol_testing_json_mode(world));

    // The pre-activation shape: everything default, empty hud/beacons/cameras.
    GameWorld blank(998);
    std::string zeros = "0";
    for (int i = 1; i < og::sim::kModeVarCount; ++i)
        zeros += ",0";
    EXPECT_EQ("{\"active\":false,\"name\":\"\",\"winner_team\":-1,"
              "\"vars\":[" + zeros + "],\"hud\":[],\"beacons\":[],"
              "\"cameras\":[]}",
              og::ui::text_protocol_testing_json_mode(blank));
}

// A declared camera view surfaces in the same block: occupied slots only,
// id plus style byte. This is the headless observability handle a real
// openglad_text session uses to prove the camera channel replicated.
TEST(PlatformHeadless, text_protocol_json_mode_camera_shape)
{
    std::string zeros = "0";
    for (int i = 1; i < og::sim::kModeVarCount; ++i)
        zeros += ",0";
    const std::string prefix =
        "{\"active\":true,\"name\":\"\",\"winner_team\":-1,"
        "\"vars\":[" + zeros + "],\"hud\":[],\"beacons\":[],";

    // style auto (0) — the default the Lua binding writes with no opts.
    GameWorld world(999);
    world.type |= SCEN_TYPE_SCRIPTED;
    world.mode.active = true;
    world.mode.cameras[0].entity_id = 77;
    world.mode.cameras[0].style = og::sim::kCameraStyleAuto;
    EXPECT_EQ(prefix + "\"cameras\":[{\"id\":77,\"style\":0}]}",
              og::ui::text_protocol_testing_json_mode(world));

    // style inset (1) — the byte is emitted as a number, not remapped.
    world.mode.cameras[0].style = og::sim::kCameraStyleInset;
    EXPECT_EQ(prefix + "\"cameras\":[{\"id\":77,\"style\":1}]}",
              og::ui::text_protocol_testing_json_mode(world));

    // A cleared slot drops out of the array entirely (the beacon rule): a
    // style byte left behind by a previous declaration is not observable.
    world.mode.cameras[0].entity_id = 0;
    EXPECT_EQ(prefix + "\"cameras\":[]}",
              og::ui::text_protocol_testing_json_mode(world));
}

// End-to-end: a level authored with SCEN_TYPE_SCRIPTED makes cmd_state emit
// the "mode" key (active:false without a registered on_mode_init — the
// activation itself is observable).
TEST(PlatformHeadless, text_protocol_emits_mode_block_for_scripted_levels)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path fss = fs::path(get_user_path()) / "scen" / "scen997.fss";
    const fs::path grid_png =
        fs::path(get_user_path()) / "pix" / "modep997.png";
    fs::remove(fss, ec);
    fs::remove(grid_png, ec);

    {
        // The tower user-dir pipeline writes the .fss + grid png exactly
        // where the og_file fallback chain loads them from.
        GameWorld world(997);
        world.create_new_grid();
        world.type = SCEN_TYPE_SCRIPTED;
        world.title = "MODE PROBE";
        og::data::LevelFileMetadata metadata;
        metadata.grid_file = "modep997";
        og::data::LevelFileIoError err = og::data::LevelFileIoError::None;
        ASSERT_TRUE(og::data::save_level_to_user_dir(world, 997, metadata,
                                                     &err))
            << "authoring the scripted probe level should succeed";
    }

    {
        StdinRedirect input("state\nquit\n");
        CoutRedirect output;

        og::ui::TextProtocolArgs args;
        args.campaign = "gladiator";
        args.level = 997;
        args.team_families = {FAMILY_SOLDIER};
        args.seed = 7;
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args));

        const std::string text = output.str();
        EXPECT_NE(std::string::npos, text.find("\"cmd\":\"state\""));
        EXPECT_NE(std::string::npos,
                  text.find("\"mode\":{\"active\":false,\"name\":\"\","
                            "\"winner_team\":-1"))
            << "scripted levels must carry the mode block";
        EXPECT_EQ(std::string::npos, text.find("\"ctf\":"))
            << "the retired CTF JSON block must not be emitted";
    }

    fs::remove(fss, ec);
    fs::remove(grid_png, ec);
}

TEST(PlatformHeadless, text_protocol_campaign_state_seed_validates_keys)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    {
        StdinRedirect input("quit\n");
        CoutRedirect output;
        og::ui::TextProtocolArgs args;
        args.level = 1;
        args.team_families = {FAMILY_SOLDIER};
        args.campaign_state = {{"delve_counted", 1}, {"watch_paid", 900}};
        EXPECT_EQ(0, og::ui::run_text_protocol_session(args))
            << "safe-charset keys must seed and start the session";
    }
    {
        StdinRedirect input("quit\n");
        CoutRedirect output;
        og::ui::TextProtocolArgs args;
        args.level = 1;
        args.team_families = {FAMILY_SOLDIER};
        args.campaign_state = {{"BadKey", 1}};
        EXPECT_EQ(1, og::ui::run_text_protocol_session(args))
            << "a key outside [a-z0-9_] must reject the session";
    }
}

TEST(PlatformHeadless, text_protocol_event_text_is_valid_json_escaped)
{
    const std::string encoded = og::ui::text_protocol_testing_format_event_text(
        "quote\" slash\\ backspace\b formfeed\f newline\n tab\t carriage\r ctrl\x01");

    EXPECT_NE(std::string::npos, encoded.find("\"tick\":7"));
    EXPECT_NE(std::string::npos, encoded.find("\"kind\":8"));
    // #230: the per-seat addressee is reported (the text driver runs one
    // world and never filters, so the key is informational).
    EXPECT_NE(std::string::npos, encoded.find("\"target\":3"));
    EXPECT_NE(std::string::npos,
              encoded.find("\"text\":\"quote\\\" slash\\\\ backspace\\b formfeed\\f newline\\n tab\\t carriage\\r ctrl\\u0001\""));
    EXPECT_EQ(std::string::npos, encoded.find('\n'))
        << "event JSON must not contain raw newlines inside strings";
    EXPECT_EQ(std::string::npos, encoded.find('\r'))
        << "event JSON must not contain raw carriage returns inside strings";
}

// The Game Settings page's New Specials prompt is the terminal twin of the
// Gameplay FX row: on/off writes the per-machine preference AND the
// session's setting (the text picker holds no networked lobby, so it always
// decides its own session); blank keeps both; anything else is refused. The
// session value is what the next visit's prompt states.
TEST(PlatformHeadless, text_picker_new_specials_prompt_writes_cfg_and_session)
{
    // The page saves the settings file now (#525); this test's file is put
    // back with the rest.
    og::test::ScopedSettingsFile settings_file;
    ASSERT_TRUE(settings_file.ready());
    const std::string saved_pref = cfg.get_setting("gameplay", "new_specials");
    struct RestorePref {
        std::string value;
        ~RestorePref() { cfg.apply_setting("gameplay", "new_specials", value); }
    } restore_pref{saved_pref};

    const auto drive = [](const std::string& input, int flag) {
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;
        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        config.new_specials = flag;
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        return stdout_capture.restore();
    };

    // Main is 8 items: 4=options, 6=quit. Options asks slot, seed, specials,
    // fixes and New Ability Select; every visit leaves the last two blank.
    cfg.apply_setting("gameplay", "new_specials", "on");
    std::string printed = drive(
        "4\n\n\noff\n\n\n"      // seeded on -> off
        "4\n\n\nmaybe\n\n\n"    // refused, stays off
        "4\n\n\n\n\n\n"          // blank: the prompt states the session value
        "6\n",
        -1);
    std::size_t at = printed.find("New specials: on. Change (on/off, blank keeps current): ");
    ASSERT_NE(std::string::npos, at) << "the cfg seed is on:\n" << printed;
    at = printed.find("New specials: off. ", at);
    ASSERT_NE(std::string::npos, at) << "the session followed the answer";
    EXPECT_NE(std::string::npos, printed.find("Invalid value; on or off.\n", at));
    EXPECT_NE(std::string::npos, printed.find("New specials: off. ", at + 1))
        << "the refused answer changed nothing";
    EXPECT_EQ("off", cfg.get_setting("gameplay", "new_specials"))
        << "the preference followed the answer";

    // The preference now seeds off; "on" turns both back on.
    printed = drive("4\n\n\non\n\n\n4\n\n\n\n\n\n6\n", -1);
    at = printed.find("New specials: off. ");
    ASSERT_NE(std::string::npos, at) << printed;
    EXPECT_NE(std::string::npos, printed.find("New specials: on. ", at));
    EXPECT_EQ("on", cfg.get_setting("gameplay", "new_specials"));

    // --new-specials 0 overrides the cfg seed for this run only.
    printed = drive("4\n\n\n\n\n\n6\n", 0);
    EXPECT_NE(std::string::npos, printed.find("New specials: off. ")) << printed;
    EXPECT_EQ("on", cfg.get_setting("gameplay", "new_specials"))
        << "a blank answer writes nothing";
}

// The Gameplay Fixes prompt is the fourth on the Game Settings page, the
// terminal twin of its Gameplay FX row, with the same contract as the New
// Specials prompt above: on/off writes the preference AND the session's
// setting; blank keeps both; anything else is refused.
TEST(PlatformHeadless, text_picker_gameplay_fixes_prompt_writes_cfg_and_session)
{
    og::test::ScopedSettingsFile settings_file; // the page saves (#525)
    ASSERT_TRUE(settings_file.ready());
    const std::string saved_specials = cfg.get_setting("gameplay", "new_specials");
    const std::string saved_pref = cfg.get_setting("gameplay", "gameplay_fixes");
    struct RestorePrefs {
        std::string specials;
        std::string fixes;
        ~RestorePrefs()
        {
            cfg.apply_setting("gameplay", "new_specials", specials);
            cfg.apply_setting("gameplay", "gameplay_fixes", fixes);
        }
    } restore_prefs{saved_specials, saved_pref};

    const auto drive = [](const std::string& input, int flag) {
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;
        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        config.gameplay_fixes = flag;
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        return stdout_capture.restore();
    };

    // Main is 8 items: 4=options, 6=quit. Options asks slot, seed, specials,
    // fixes and New Ability Select; the specials and New Ability Select
    // answers are blank every time.
    cfg.apply_setting("gameplay", "new_specials", "on");
    cfg.apply_setting("gameplay", "gameplay_fixes", "on");
    std::string printed = drive(
        "4\n\n\n\noff\n\n"      // seeded on -> off
        "4\n\n\n\nmaybe\n\n"    // refused, stays off
        "4\n\n\n\n\n\n"          // blank: the prompt states the session value
        "6\n",
        -1);
    std::size_t at = printed.find(
        "Gameplay fixes: on. Change (on/off, blank keeps current): ");
    ASSERT_NE(std::string::npos, at) << "the cfg seed is on:\n" << printed;
    at = printed.find("Gameplay fixes: off. ", at);
    ASSERT_NE(std::string::npos, at) << "the session followed the answer";
    EXPECT_NE(std::string::npos, printed.find("Invalid value; on or off.\n", at));
    EXPECT_NE(std::string::npos, printed.find("Gameplay fixes: off. ", at + 1))
        << "the refused answer changed nothing";
    EXPECT_EQ("off", cfg.get_setting("gameplay", "gameplay_fixes"))
        << "the preference followed the answer";
    EXPECT_EQ("on", cfg.get_setting("gameplay", "new_specials"))
        << "the New Specials preference is another setting";

    // The preference now seeds off; "on" turns both back on.
    printed = drive("4\n\n\n\non\n\n4\n\n\n\n\n\n6\n", -1);
    at = printed.find("Gameplay fixes: off. ");
    ASSERT_NE(std::string::npos, at) << printed;
    EXPECT_NE(std::string::npos, printed.find("Gameplay fixes: on. ", at));
    EXPECT_EQ("on", cfg.get_setting("gameplay", "gameplay_fixes"));

    // --gameplay-fixes 0 overrides the cfg seed for this run only.
    printed = drive("4\n\n\n\n\n\n6\n", 0);
    EXPECT_NE(std::string::npos, printed.find("Gameplay fixes: off. ")) << printed;
    EXPECT_EQ("on", cfg.get_setting("gameplay", "gameplay_fixes"))
        << "a blank answer writes nothing";
}

// The New Ability Select prompt is the fifth and last on the Game Settings
// page, the terminal twin of its UI FX row. The setting is per machine and
// never on the wire, so the prompt states and writes the cfg preference
// alone: on/off writes it, blank keeps it, anything else is refused.
// The text client keeps no copy of the setting, so the shared switch must
// leave the missing copy alone.
TEST(PlatformHeadless, text_picker_ability_select_prompt_writes_cfg_only)
{
    og::test::ScopedSettingsFile settings_file; // the page saves (#525)
    ASSERT_TRUE(settings_file.ready());
    const std::string saved_pref =
        cfg.get_setting("effects", "new_ability_select");
    struct RestorePref {
        std::string value;
        ~RestorePref()
        {
            cfg.apply_setting("effects", "new_ability_select", value);
        }
    } restore_pref{saved_pref};

    const auto drive = [](const std::string& input) {
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;
        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        return stdout_capture.restore();
    };

    // Main is 8 items: 4=options, 6=quit. Options asks slot, seed, specials,
    // fixes, then New Ability Select; the first four answers are blank.
    cfg.apply_setting("effects", "new_ability_select", "on");
    std::string printed = drive(
        "4\n\n\n\n\noff\n"      // seeded on -> off
        "4\n\n\n\n\nmaybe\n"    // refused, stays off
        "4\n\n\n\n\n\n"          // blank keeps it
        "6\n");
    std::size_t at = printed.find(
        "New ability select: on. Change (on/off, blank keeps current): ");
    ASSERT_NE(std::string::npos, at) << "the cfg seed is on:\n" << printed;
    at = printed.find("New ability select: off. ", at);
    ASSERT_NE(std::string::npos, at) << "the preference followed the answer";
    EXPECT_NE(std::string::npos, printed.find("Invalid value; on or off.\n", at));
    EXPECT_NE(std::string::npos, printed.find("New ability select: off. ", at + 1))
        << "the refused answer changed nothing";
    EXPECT_EQ("off", cfg.get_setting("effects", "new_ability_select"));

    // "on" turns it back on; the input then ends at the prompt, which
    // returns from the page and writes nothing.
    printed = drive("4\n\n\n\n\non\n4\n\n\n\n\n");
    at = printed.find("New ability select: off. ");
    ASSERT_NE(std::string::npos, at) << printed;
    EXPECT_NE(std::string::npos, printed.find("New ability select: on. ", at));
    EXPECT_EQ("on", cfg.get_setting("effects", "new_ability_select"));
}

namespace {

// One run of the text picker over `input`, printing captured.
std::string drive_text_picker(const std::string& input)
{
    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;
    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    return stdout_capture.restore();
}

// The three Game Settings answers, all on, in memory and in the file.
constexpr const char* kAllOnSettingsFile =
    "# kept by hand: a rewrite drops this line\n"
    "gameplay:\n"
    "  new_specials: on\n"
    "  gameplay_fixes: on\n"
    "effects:\n"
    "  new_ability_select: on\n";

void set_all_three_on()
{
    cfg.apply_setting("gameplay", "new_specials", "on");
    cfg.apply_setting("gameplay", "gameplay_fixes", "on");
    cfg.apply_setting("effects", "new_ability_select", "on");
}

} // namespace

// #525: the Game Settings page writes the settings file when it is left
// with an answer changed, as the SDL options screen writes it when it
// closes, so the answer is there at the next start. Each setting changes on
// a visit of its own, and after each visit the file is loaded fresh, into a
// store of its own, never read back from the running game's memory.
TEST(PlatformHeadless, text_picker_game_settings_answers_reach_the_settings_file)
{
    og::test::ScopedSettingsFile settings_file;
    ASSERT_TRUE(settings_file.ready());
    ASSERT_TRUE(settings_file.write(kAllOnSettingsFile));
    set_all_three_on();
    const auto saved = [](const char* category, const char* setting) {
        return og::test::ScopedSettingsFile::load_fresh().get_setting(
            category, setting);
    };
    ASSERT_EQ("on", saved("gameplay", "new_specials"))
        << "a fresh load reads the file this test wrote";

    // Main is 8 items: 4=options, 6=quit. Options asks slot, seed, New
    // Specials, Gameplay Fixes and New Ability Select.
    (void)drive_text_picker("4\n\n\noff\n\n\n6\n");
    EXPECT_EQ("off", saved("gameplay", "new_specials"));
    EXPECT_EQ("on", saved("gameplay", "gameplay_fixes"));
    EXPECT_EQ("on", saved("effects", "new_ability_select"));

    (void)drive_text_picker("4\n\n\n\noff\n\n6\n");
    EXPECT_EQ("off", saved("gameplay", "new_specials"));
    EXPECT_EQ("off", saved("gameplay", "gameplay_fixes"));
    EXPECT_EQ("on", saved("effects", "new_ability_select"));

    (void)drive_text_picker("4\n\n\n\n\noff\n6\n");
    EXPECT_EQ("off", saved("gameplay", "new_specials"));
    EXPECT_EQ("off", saved("gameplay", "gameplay_fixes"));
    EXPECT_EQ("off", saved("effects", "new_ability_select"));

    // The input ends inside the page, right after an answer: the page is
    // left there, and the answer is saved all the same.
    (void)drive_text_picker("4\n\n\non\n");
    EXPECT_EQ("on", saved("gameplay", "new_specials"));
    EXPECT_EQ("off", saved("gameplay", "gameplay_fixes"));
}

// #525: a visit that changes nothing leaves the settings file as it was,
// byte for byte (a rewrite would drop the file's comment line): blank
// answers, then answers that name the value each setting already has.
TEST(PlatformHeadless, text_picker_game_settings_visit_without_a_change_leaves_the_file)
{
    og::test::ScopedSettingsFile settings_file;
    ASSERT_TRUE(settings_file.ready());
    ASSERT_TRUE(settings_file.write(kAllOnSettingsFile));
    set_all_three_on();

    const std::string printed = drive_text_picker(
        "4\n\n\n\n\n\n"
        "4\n\n\non\non\non\n"
        "6\n");
    ASSERT_NE(std::string::npos,
              printed.find("New ability select: on. Change (on/off, blank "
                           "keeps current): "))
        << "the page was visited:\n" << printed;
    EXPECT_EQ(kAllOnSettingsFile, settings_file.bytes());
}

// #525: when the file cannot be written, the page says so in one plain line
// (the SDL game only logs it), and the answer still holds for this run. A
// value libyaml refuses to write (a Latin-1 sprite sheet name, see
// gparser_save_settings_reports_a_value_libyaml_cannot_emit) makes the
// write fail. A visit that changes nothing tries no write and says nothing.
TEST(PlatformHeadless, text_picker_game_settings_failed_save_says_so)
{
    og::test::ScopedSettingsFile settings_file;
    ASSERT_TRUE(settings_file.ready());
    ASSERT_TRUE(settings_file.write(kAllOnSettingsFile));
    set_all_three_on();
    cfg.apply_setting("graphics", "sprite_sheet", "caf\xE9");

    const std::string kLine =
        "Could not write the settings file; the answers last until you quit.\n";
    std::string printed = drive_text_picker("4\n\n\noff\n\n\n6\n");
    const std::size_t at = printed.find(
        "New ability select: on. Change (on/off, blank keeps current): ");
    ASSERT_NE(std::string::npos, at) << printed;
    EXPECT_NE(std::string::npos, printed.find(kLine, at)) << printed;
    EXPECT_EQ("off", cfg.get_setting("gameplay", "new_specials"))
        << "the answer holds for this run";

    printed = drive_text_picker("4\n\n\n\n\n\n6\n");
    EXPECT_EQ(std::string::npos, printed.find(kLine)) << printed;
}

TEST(PlatformHeadless, text_picker_drives_menu_options_team_and_campaign_paths)
{
    // Team Build is 12 items (§2.5 in-place substitution: 1=roster,
    // 4=deploy, 5=ready, 6=GO!; #206 inserted 7=camp before Back, shifting
    // 8=back, 9=networking, 10=Scenario; the flat CTF trio left for the
    // SETUP wizard's RULES step and 11=difficulty was appended in its
    // place — docs/camp-controls-design.md); the scenario-shaped commands
    // nest under the Scenario submenu (1=set_campaign, 2=set_level,
    // 3=view_scenario, 4=matchup, 5=progress, 6=replay level (#207),
    // 7=back — the missions door retired into the camp, and amendment B5
    // retired TROOPS, which is the one row this branch REMOVED rather than
    // appended: replay level and back each moved up one). Team
    // Build 11=difficulty opens the DIFFICULTY submenu, 12=lineup the
    // LINEUP page (§8 — appended below difficulty, so nothing above moved)
    // (1=difficulty, 2=respawns, 3=respawn delay, 4=permadeath,
    // 5=generators, 6=infinite gold, 7=back), and 13=setup the SETUP
    // wizard (#304, docs/match-setup-design.md §2.7 — appended below
    // lineup by the same rule, so every 1-based ordinal 1..12 above keeps
    // its meaning and this drive gains exactly one leg). Main is 8 items
    // now: 1=begin, 2=continue, 3=level edit, 4=options, 5=help, 6=quit,
    // 7=load company, 8=cloud.
    const std::string input =
        "bad\r\n"   // main: invalid choice; terminal CR is trimmed
        "3\n"       // main: level edit (unavailable)
        "4\n"       // main: options
        "newslot\n"
        "not-a-seed\n"
        "\n"        //   New Specials: blank keeps current
        "\n"        //   Gameplay Fixes: blank keeps current
        "\n"        //   New Ability Select: blank keeps current
        "4\n"       // main: options again
        "textslot\n"
        "123\n"
        "off\n"     //   New Specials: off
        "off\n"     //   Gameplay Fixes: off
        "\n"        //   New Ability Select: blank keeps current
        "2\n"       // main: continue -> team build (base camp)
        "1\n"       // base camp: roster (deploy flags + sub-prompt)
        "deploy 1\n" //   roster: bench display row 1
        "deploy 1\n" //   roster: re-deploy it
        "train 1\n"  //   roster: train row 1 directly
        "b\n"        //   train: back to the roster
        "\n"         //   roster: blank exits
        "2\n"       // base camp: train
        "n\n"
        "p\n"
        "1\n"
        "-1\n"
        "6\n"
        "a\n"
        "b\n"
        "3\n"       // base camp: hire
        "p\n"
        "n\n"
        "h\n"
        "b\n"
        "5\n"       // base camp: ready (guarded outside networked lobbies)
        "4\n"       // base camp: deploy prompt
        "2\n"       //   toggle display row 2
        "10\n"      // team build: Scenario submenu
        "5\n"       // scenario: progress
        "2\n"       // scenario: set level (invalid value)
        "0\n"
        "2\n"       // scenario: set level -> 2 (unearned: the gate refuses)
        "2\n"
        "1\n"       // scenario: set campaign (invalid selection)
        "999\n"
        "1\n"       // scenario: set campaign (blank keeps current)
        "\n"
        "7\n"       // scenario: back -> team build (B5: TROOPS retired, so
                    //   replay level is 6 and back is 7)
        "11\n"      // team build: difficulty -> DIFFICULTY submenu
        "1\n"       // difficulty: cycle difficulty
        "2\n"       // difficulty: cycle respawns
        "3\n"       // difficulty: cycle respawn delay
        "4\n"       // difficulty: toggle permadeath
        "5\n"       // difficulty: cycle generators
        "6\n"       // difficulty: toggle infinite gold
        "6\n"       // difficulty: toggle infinite gold back off
        "7\n"       // difficulty: back -> team build
        // LINEUP (docs/lineup-design.md §8) appended at 12, so every ordinal
        // above it is untouched. Host rows (amendment B1/B6): 1..8 the four
        // teams' FILL/MAP UNITS knobs, 9 Split even, 10 Split fair,
        // 11 Unite, 12 Back — FIGHTERS is gone.
        "12\n"      // team build: LINEUP
        "1\n"       // lineup: TEAM 1 FILL (classic: refused)
        "2\n"       // lineup: TEAM 1 MAP UNITS (classic: refused)
        "99\n"      // lineup: out of range -> refused, page reprints
        "12\n"      // lineup: back -> team build
        "9\n"       // team build: networking (unavailable)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    restore_default_campaigns(); // order-independent: install the packages

    // Order-independent for the same reason, and it has to be: the client's
    // difficulty is PROCESS-WIDE session state
    // (og::runtime::current_session->current_difficulty_), not save state.
    // Item 1 of the DIFFICULTY submenu below asserts the one cycle step
    // Battle -> Slaughter, so it reads whatever the last case in the binary
    // left behind — and the DIFFICULTY-submenu cases elsewhere in this file
    // write that same value. Pin the start and the STEP is the assertion;
    // leave it ambient and --gtest_shuffle decides.
    og::runtime::current_session->current_difficulty_ = 1;  // Battle

    // The options visits write the New Specials and Gameplay Fixes
    // preferences, and the page saves them to the settings file (#525); put
    // both back.
    og::test::ScopedSettingsFile settings_file;
    ASSERT_TRUE(settings_file.ready());
    const std::string saved_pref = cfg.get_setting("gameplay", "new_specials");
    struct RestorePref {
        std::string value;
        ~RestorePref() { cfg.apply_setting("gameplay", "new_specials", value); }
    } restore_pref{saved_pref};
    cfg.apply_setting("gameplay", "new_specials", "on");
    const std::string saved_fixes = cfg.get_setting("gameplay", "gameplay_fixes");
    struct RestoreFixes {
        std::string value;
        ~RestoreFixes() { cfg.apply_setting("gameplay", "gameplay_fixes", value); }
    } restore_fixes{saved_fixes};
    cfg.apply_setting("gameplay", "gameplay_fixes", "on");

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER, FAMILY_MAGE};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string printed = stdout_capture.restore();

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("textslot", config.save_name);
    // The first visit's blank kept the seeded "on"; the second's "off" took.
    const std::size_t first_prompt = printed.find("New specials: on. ");
    ASSERT_NE(std::string::npos, first_prompt) << "the first options visit";
    EXPECT_NE(std::string::npos, printed.find("New specials: on. ", first_prompt + 1))
        << "a blank answer keeps the session value";
    EXPECT_EQ("off", cfg.get_setting("gameplay", "new_specials"));
    // The same for the fourth prompt, Gameplay Fixes.
    const std::size_t first_fixes = printed.find("Gameplay fixes: on. ");
    ASSERT_NE(std::string::npos, first_fixes) << "the first options visit";
    EXPECT_NE(std::string::npos, printed.find("Gameplay fixes: on. ", first_fixes + 1))
        << "a blank answer keeps the session value";
    EXPECT_EQ("off", cfg.get_setting("gameplay", "gameplay_fixes"));
    EXPECT_EQ(1, config.level)
        << "the earned-roads gate must refuse the unearned forward jump";
    EXPECT_EQ(std::vector<int>({FAMILY_SOLDIER, FAMILY_MAGE, FAMILY_SOLDIER}),
              config.team_families)
        << "the two seeded families survive and the hire appended its family";

    // R2-D11: Team Build carries no SETUP row on any campaign, so nothing
    // in this whole classic drive can compose a wizard step.
    EXPECT_EQ(std::string::npos, printed.find("--- SETUP: "))
        << "the wizard has no Team Build door left to open";

    // The DIFFICULTY submenu is the only place this binary drives the text
    // client's six settings rows, so pin the ANSWER each ordinal prints, in
    // order: every row must perform the same SaveData write the SDL menu
    // does and report it through the shared picker_common formatter.
    std::size_t at = 0;
    const auto expect_in_order = [&](const std::string& needle) {
        const std::size_t found = printed.find(needle, at);
        EXPECT_NE(std::string::npos, found)
            << "DIFFICULTY answer '" << needle << "' missing after offset "
            << at;
        if (found != std::string::npos)
            at = found + needle.size();
    };
    // Each needle carries the "Choice: " prompt so it can only match the
    // ANSWER the row printed, never the submenu's own redrawn rows.
    expect_in_order("Choice: Difficulty set to Slaughter.\n");  // 1: Battle->Slaughter
    expect_in_order("Choice: Respawns: Heroes\n");              // 2: Off -> Heroes
    expect_in_order("Choice: Spawn Delay: Fast\n");             // 3: 0 -> 60 ticks
    expect_in_order("Choice: Permadeath: Off\n");               // 4: keep_fallen -> 1
    expect_in_order("Choice: Generators: Calm\n");              // 5: 0 -> 50
    expect_in_order("Choice: Infinite Gold: On\n");             // 6: off -> on
    expect_in_order("Choice: Infinite Gold: Off\n");            // 6 again: back off

    // ... and the submenu's own rows end up reading back the same writes.
    const std::size_t settled = printed.rfind("=== Difficulty ===");
    ASSERT_NE(std::string::npos, settled);
    const std::string final_page = printed.substr(settled);
    EXPECT_NE(std::string::npos, final_page.find("1. Difficulty: Slaughter"));
    EXPECT_NE(std::string::npos, final_page.find("2. Respawns: Heroes"));
    EXPECT_NE(std::string::npos, final_page.find("3. Spawn Delay: Fast"));
    EXPECT_NE(std::string::npos, final_page.find("4. Permadeath: Off"));
    EXPECT_NE(std::string::npos, final_page.find("5. Generators: Calm"));
    EXPECT_NE(std::string::npos, final_page.find("6. Infinite Gold: Off"));
}

// The raw Set Level prompt under the earned-roads gate: a fresh gladiator
// company's free-typed forward jump refuses in the campaign's voice and the
// cursor stays put. (The versus exemption on the same predicate is driven
// through the curses prompt and the terminal camp tests.)
TEST(PlatformHeadless, text_picker_set_level_prompt_rides_the_gate)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    {
        const std::string input =
            "2\n"    // main: continue -> team build
            "10\n"   // team build: Scenario submenu
            "2\n"    // scenario: set level -> 15 (unearned: refused)
            "15\n"
            "7\n"    // scenario: back -> team build (B5: TROOPS retired)
            "8\n"    // team build: back -> main
            "6\n";   // main: quit
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;

        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);

        const std::string out = stdout_capture.restore();
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        EXPECT_EQ(1, config.level)
            << "the free-typed forward jump must not move the cursor";
        EXPECT_NE(std::string::npos,
                  out.find(std::string(og::ui::kCampaignLevelClosedMessage)))
            << "the prompt refuses in the campaign's voice";
    }
}

TEST(PlatformHeadless, text_picker_drives_the_cloud_submenu)
{
    // #155: Main 8=cloud (last, after load_company); the submenu is
    // 1=passphrase, 2=upload, 3=download, 4=back.
    // The headless bridge installs no cloud HTTP callbacks, so upload and
    // download degrade with the D8 unavailable line.
    cfg.data.erase("cloud");
    const std::string input =
        "8\n"                      // main: cloud -> CLOUD submenu
        "1\n"                      // cloud: passphrase
        "\n"                       //   blank cancels (unchanged)
        "1\n"                      // cloud: passphrase
        "short12\n"                //   7 chars -> rejected by the length gate
        "1\n"                      // cloud: passphrase (valid this time)
        "correct horse battery\n"
        "2\n"                      // cloud: upload -> unavailable
        "3\n"                      // cloud: download -> unavailable
        "4\n"                      // cloud: back -> main
        "6\n";                     // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string output = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, output.find("Passphrase unchanged."));
    EXPECT_NE(std::string::npos, output.find("Passphrase set."));
    EXPECT_NE(std::string::npos,
              output.find("Cloud sync is not available"))
        << "the headless bridge has no HTTP: the flows must degrade (D8)";
    EXPECT_EQ("73270125791ba273", cfg.get_setting("cloud", "key"))
        << "the DERIVED key persists (D9), pinned to the D2 vector";
    EXPECT_EQ("0", cfg.get_setting("cloud", "revision"));
    cfg.data.erase("cloud");
}

namespace {

// Run one text-picker exerciser under the stdout silencer and hand its
// result back AFTER the silencer has let go of fd 1. Asserting inside that
// scope reports the failure into the very hole the exerciser's chatter goes
// down, which leaves a red test with no message at all — these exercisers
// answer the negated 1-based index of their first failed check, and that
// index is the only thing that says which check died.
int silenced(int (*exerciser)())
{
    StdoutSilencer stdout_silencer;
    return exerciser();
}

} // namespace

TEST(PlatformHeadless, text_picker_internal_help_and_error_paths)
{
    // Order-independent: install the packages and mount the default one the
    // internal paths read scenarios from.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    EXPECT_EQ(0, silenced(&og::ui::text_picker_testing_exercise_internal_paths))
        << "negated 1-based index of the first failed check";

    StdinRedirect empty_input("");
    og::ui::TextPickerConfig default_config;
    og::ui::run_text_picker(default_config, nullptr);
    ASSERT_EQ(1u, default_config.team_families.size());
    EXPECT_EQ(FAMILY_SOLDIER, default_config.team_families.front())
        << "an empty text-client team must receive the documented default";
}

// Staged VIEW LEVEL (#218, C10): the text census is the locally staged
// world — exact staged lines, and byte-identical on a reopen with the same
// session seed (the exerciser returns the negated index of the first
// failed check; 0 = every check passed).
TEST(PlatformHeadless, text_picker_staged_view_scenario_census)
{
    restore_default_campaigns();
    EXPECT_EQ(0, silenced(&og::ui::text_picker_testing_staged_view_scenario))
        << "negated 1-based index of the first failed check";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// #218 §1.3: the text session owns ONE match seed — VIEW LEVEL stages the
// preview with it and the GO path runs the protocol session with it. The
// launch's ready line reports the seed it ran with, so a GO that started
// drawing its own would show a seed the preview never staged.
TEST(PlatformHeadless, text_picker_launch_seed_matches_the_preview)
{
    restore_default_campaigns();
    EXPECT_EQ(0,
              silenced(&og::ui::text_picker_testing_launch_seed_matches_the_preview))
        << "negated 1-based index of the first failed check";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// N7: the session seed governs the company the session founds. The text
// client latches one seed and VIEW LEVEL promises the same seed prints the
// same census, but the starting recruit's name was drawn from the ambient
// std::rand() stream — so two foundings in one process at one seed printed
// two different rosters ("Arthur - SOLDIER Lv 1" vs "Hector - SOLDIER Lv 1"
// on the shipped openglad_text at --seed 777).
TEST(PlatformHeadless, text_picker_founding_is_reproducible_at_one_seed)
{
    restore_default_campaigns();
    EXPECT_EQ(0,
              silenced(&og::ui::text_picker_testing_founding_is_reproducible_at_one_seed))
        << "negated 1-based index of the first failed check";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// N7 follow-up: seeding the recruit names must not turn every Hire Troops
// visit into a replay of the same short name window. Hiring nine soldiers
// across nine visits at one seed used to fill the roster with "Nestor2",
// "Nestor3", "Nestor4" while a third of the soldier pool had never been
// offered.
TEST(PlatformHeadless, text_picker_hires_across_visits_draw_fresh_names)
{
    restore_default_campaigns();
    EXPECT_EQ(0,
              silenced(&og::ui::text_picker_testing_hires_across_visits_draw_fresh_names))
        << "negated 1-based index of the first failed check";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// The unit-level half of the same rule, one layer down from the client: when
// ensure_team_populated is handed an rng, that rng names the recruit and the
// ambient stream is not consulted. Written green-first (it cannot compile
// before the parameter exists), so the red above is the proof, not this.
TEST(PlatformHeadless, ensure_team_populated_draws_from_the_supplied_rng_not_the_ambient_stream)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    const auto found_at = [](unsigned ambient_seed) {
        std::srand(ambient_seed);
        SaveData sd;
        sd.reset();
        SeededRandom rng(777u);
        og::ui::ensure_team_populated(sd, {FAMILY_SOLDIER}, 0, &rng);
        return sd.team_list[0] ? sd.team_list[0]->name : std::string();
    };

    // The perturbation is visible at all: the ambient arm still moves with
    // the process-global stream, which is what the default (nullptr) keeps.
    std::srand(1u);
    const std::string ambient_a = og::ui::get_random_name(FAMILY_SOLDIER);
    std::srand(2u);
    const std::string ambient_b = og::ui::get_random_name(FAMILY_SOLDIER);
    ASSERT_NE(ambient_a, ambient_b)
        << "an invisible perturbation would make the check below vacuous";

    const std::string seeded_a = found_at(1u);
    const std::string seeded_b = found_at(2u);
    ASSERT_FALSE(seeded_a.empty()) << "the fallback soldier must be named";
    EXPECT_EQ(seeded_a, seeded_b)
        << "the supplied rng names the recruit; the ambient stream must not";
}

// #247: the text picker's GO launches the world VIEW LEVEL promised. The
// launch used to build its own world from a fresh default save, so the match
// knobs never reached it: the preview showed matched squads and the launch
// fielded the legacy five-strong ones. Both halves now stage through the one
// pipeline on the one session seed. The levers are Amendment 2's FILL wheel
// and MAP UNITS box (they were TROOPS when this test was written).
TEST(PlatformHeadless, text_picker_launch_census_matches_the_preview)
{
    restore_default_campaigns();
    EXPECT_EQ(0,
              silenced(&og::ui::text_picker_testing_launch_census_matches_the_preview))
        << "negated 1-based index of the first failed check";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

TEST(PlatformHeadless, text_picker_reports_protocol_start_failure)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    StdinRedirect input(
        "2\n"  // main: continue -> team build
        "6\n"  // team build: GO! attempts the invalid level
        "8\n"  // failed session returns to team build: back
        "6\n"); // main: quit
    CoutRedirect output;
    StdoutSilencer stdout_silencer;

    og::ui::TextPickerConfig config;
    config.level = 9999;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    EXPECT_EQ(og::ui::TextPickerErrorCode::Unsupported, error.code);
    EXPECT_NE(std::string::npos,
              error.detail.find("protocol session failed with code 1"));
}

// Begin New Game must drop a previously selected campaign back to the
// default, in the session config AND in the mounted package. #490: it founds
// the company on the default campaign and goes straight to Team Build, with
// no campaign list on the way. The list is the Scenario submenu's Set
// Campaign item, which still opens it; its blank answer keeps "current",
// which after the reset has to be the default campaign, not the stale one.
TEST(PlatformHeadless, text_picker_new_game_skips_the_campaign_list_and_set_campaign_opens_it)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"))
        << "the modes package ships with the game and should mount";

    const std::string input =
        "1\n"       // main: begin new game -> §2.2 name entry
        "\n"        //   name entry: blank accepts the generated company name
        "10\n"      // team build: Scenario
        "1\n"       //   scenario: Set Campaign
        "\n"        //     campaign select: blank keeps current
        "7\n"       //   scenario: back -> team build
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.campaign = "modes"; // stale campaign from a prior session
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("gladiator", config.campaign)
        << "a new game must reset the session campaign to the default";
    EXPECT_EQ("gladiator", get_mounted_campaign())
        << "a new game must remount the default campaign package";

    const std::size_t found = out.find("=== Found Your Company ===");
    ASSERT_NE(std::string::npos, found) << out;
    const std::size_t team = out.find("=== Team Build ===", found);
    const std::string list = "--- Campaign Select ---";
    // Checked before anything that needs the scripted input to line up: a
    // campaign list on a new game puts every later answer one screen off, and
    // this is the message that says why. With no Team Build at all, the whole
    // rest of the output must hold no list either.
    EXPECT_EQ(std::string::npos,
              out.substr(found, team == std::string::npos
                                    ? std::string::npos
                                    : team - found).find(list))
        << "#490: a new game must not open the campaign list:\n" << out;
    ASSERT_NE(std::string::npos, team) << out;
    const std::size_t scenario = out.find("=== Scenario ===", team);
    ASSERT_NE(std::string::npos, scenario) << out;
    const std::size_t first = out.find(list);
    EXPECT_NE(std::string::npos, first)
        << "Set Campaign must still open the campaign list:\n" << out;
    EXPECT_GT(first, scenario)
        << "the one campaign list comes from Scenario > Set Campaign:\n"
        << out;
    EXPECT_EQ(std::string::npos, out.find(list, first + list.size()))
        << "the campaign list opens exactly once:\n" << out;

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// --- §2.3 Company List: text-client flow ----------------------------------

namespace {

// Sandboxes <user>/save so the company list is fully deterministic (renames
// it aside, restores in the dtor). Also re-asserts the canonical unit
// filesystem: the binary-shared PhysFS state can be redirected by earlier
// tests under --gtest_shuffle.
class HeadlessSaveDirSandbox
{
public:
    HeadlessSaveDirSandbox()
        : save_dir_(std::filesystem::path(get_user_path()) / "save")
        , stash_dir_(std::filesystem::path(get_user_path()) /
                     "save_sandbox_stash_hl")
    {
        if (og::resources::is_initialized()) {
            const std::string user_path = get_user_path();
            (void)og::resources::set_write_dir(user_path);
            (void)og::resources::mount(user_path.c_str(), nullptr, 1);
        }
        std::error_code ec;
        std::filesystem::remove_all(stash_dir_, ec);
        if (std::filesystem::exists(save_dir_, ec))
            std::filesystem::rename(save_dir_, stash_dir_, ec);
        std::filesystem::create_directories(save_dir_, ec);
    }

    ~HeadlessSaveDirSandbox()
    {
        std::error_code ec;
        std::filesystem::remove_all(save_dir_, ec);
        if (std::filesystem::exists(stash_dir_, ec))
            std::filesystem::rename(stash_dir_, save_dir_, ec);
        else
            std::filesystem::create_directories(save_dir_, ec);
    }

private:
    std::filesystem::path save_dir_;
    std::filesystem::path stash_dir_;
};

bool seed_headless_company(const std::string& slot, const std::string& name,
                           std::int64_t last_played)
{
    SaveData sd;
    sd.reset();
    sd.save_name = name;
    sd.current_campaign = "gladiator";
    sd.last_played_unix_s = last_played;
    return sd.save_with_error(slot) == SaveDataIoError::None;
}

} // namespace

// The main-menu LOAD door (position 8) presents the company list: open by
// row number ([SAVE-R2]: the terminal slot follows the load), the corrupt
// row refuses to switch, deleting the ACTIVE company refuses with
// switch-first, deleting another company needs the explicit "y" (NO-first),
// and the §2.4 backups chrome backs out of a company with no snapshots yet.
TEST(PlatformHeadless, text_picker_company_list_open_delete_and_guards)
{
    restore_default_campaigns(); // order-independent: install the packages
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_headless_company("wp3hlb", "BRAVO BAND", 6000));
    ASSERT_TRUE(seed_headless_company("wp3hla", "ALPHA BAND", 5000));
    {
        // Bad magic: lists as a CORRUPT row (sorts last, ts reads 0).
        std::ofstream corrupt(std::filesystem::path(get_user_path()) /
                              "save" / "wp3hlc.gtl");
        corrupt << "not a save file";
        ASSERT_TRUE(corrupt.good());
    }

    // Rows (most-recent-first): 1 = wp3hlb, 2 = wp3hla, 3 = wp3hlc (corrupt).
    const std::string input =
        "7\n"       // main: load company -> the company list
        "1\n"       //   list: open company...
        "3\n"       //     #3 = corrupt -> damaged message, never switches
        "1\n"       //   list: open company...
        "1\n"       //     #1 = wp3hlb -> loads, slot follows -> team build
        "8\n"       // team build: back -> main
        "7\n"       // main: load company again (active is now wp3hlb)
        "3\n"       //   list: delete company...
        "1\n"       //     #1 = wp3hlb = ACTIVE -> refused (switch first)
        "3\n"       //   list: delete company...
        "2\n"       //     #2 = wp3hla...
        "\n"        //     blank confirm = NO (NO-first) -> kept
        "3\n"       //   list: delete company...
        "2\n"       //     #2 = wp3hla...
        "y\n"       //     explicit yes -> deleted
        "2\n"       //   list: backups...
        "1\n"       //     #1 = wp3hlb: no snapshots yet -> backs out (§2.4)
        "4\n"       //   list: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutSilencer stdout_silencer;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("wp3hlb", config.save_name)
        << "[SAVE-R2] opening a company repoints the terminal slot";
    EXPECT_TRUE(user_file_exists("save/wp3hlb.gtl"))
        << "the active company must survive its refused delete";
    EXPECT_FALSE(user_file_exists("save/wp3hla.gtl"))
        << "the explicit yes must delete the other company";
    EXPECT_TRUE(user_file_exists("save/wp3hlc.gtl"))
        << "the corrupt company is never opened OR deleted here";
}

// #155 cloud saves, text projection: the DOWNLOAD flow all the way down.
// text_picker_drives_the_cloud_submenu stops at the D8 unavailable line
// (the headless bridge installs no HTTP), so this one hands the bridge a
// canned vault reply and walks the rest: the stdin y/N confirm over an
// existing company, install_company_bytes, and the §2.3 open that repoints
// the terminal slot ([SAVE-R2]).
TEST(PlatformHeadless, text_picker_cloud_download_confirms_installs_and_opens)
{
    restore_default_campaigns(); // order-independent: install the packages
    HeadlessSaveDirSandbox sandbox;
    cfg.data.erase("cloud");

    // The company the cloud holds: real writer bytes (so install accepts them
    // and the open path can load them), staged through a scratch slot.
    ASSERT_TRUE(seed_headless_company("hlcloudr", "CLOUD BAND", 7000));
    std::string remote_bytes;
    {
        std::ifstream in(std::filesystem::path(get_user_path()) / "save" /
                             "hlcloudr.gtl",
                         std::ios::binary);
        remote_bytes.assign((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    }
    ASSERT_FALSE(remote_bytes.empty());
    ASSERT_TRUE(remove_user_file("save/hlcloudr.gtl"));

    // ...and the DIFFERENT company already occupying the target slot, so the
    // NO-first confirm actually fires.
    ASSERT_TRUE(seed_headless_company("hlcloudl", "LOCAL BAND", 6000));

    const std::vector<std::uint8_t> remote_raw(remote_bytes.begin(),
                                               remote_bytes.end());
    const std::string get_body =
        std::string(
            R"({"revision":5,"uploaded_at":1754200000000,"slot":"hlcloudl",)"
            R"("save_name":"CLOUD BAND","scen_num":1,"last_played":7000,)"
            R"("data_hex":")") +
        og::ui::cloud::hex_encode(remote_raw) + R"("})";

    std::vector<std::string> get_urls;
    // Restore on every exit path: an ASSERT inside the flow must not leak the
    // faked HTTP into the rest of the binary.
    struct BridgeRestore {
        PlatformBridge saved;
        ~BridgeRestore() { set_platform_bridge(saved); }
    } bridge_restore{platform_bridge()};

    PlatformBridge faked = bridge_restore.saved;
    faked.cloud_http_get = [&](const std::string& url) {
        get_urls.push_back(url);
        og::ui::cloud::CloudHttpResult result;
        result.status = 200;
        result.body = get_body;
        return result;
    };
    faked.cloud_http_post = [](const std::string&, const std::string&) {
        // Present only so hooks_available() passes; this flow never posts.
        og::ui::cloud::CloudHttpResult result;
        result.status = 500;
        return result;
    };
    set_platform_bridge(faked);

    const std::string input =
        "8\n"                      // main: cloud -> CLOUD submenu
        "1\n"                      // cloud: passphrase
        "correct horse battery\n"
        "3\n"                      // cloud: download
        "y\n"                      //   NO-first overwrite confirm -> yes
        "4\n"                      // cloud: back -> main
        "6\n";                     // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string output = stdout_capture.restore();

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    ASSERT_EQ(1u, get_urls.size());
    EXPECT_NE(std::string::npos,
              get_urls[0].find("/api/save/73270125791ba273"))
        << "the GET addresses the derived-key route";
    EXPECT_NE(std::string::npos, output.find("OVERWRITE COMPANY?"));
    EXPECT_NE(std::string::npos, output.find("[y/N]"))
        << "the terminal confirm hook must have run (NO-first)";
    EXPECT_NE(std::string::npos, output.find("Loaded 'hlcloudl'"))
        << "the download runs the 2.3 open sequence on the installed company";
    EXPECT_NE(std::string::npos, output.find("Downloaded 'CLOUD BAND'."));
    EXPECT_EQ("hlcloudl", config.save_name)
        << "[SAVE-R2] the open repoints the terminal slot";
    EXPECT_EQ("CLOUD BAND", og::data::read_company_header("hlcloudl")
                                .value_or(og::data::CompanyInfo{})
                                .display_name)
        << "the slot holds the downloaded company";
    EXPECT_EQ("5", cfg.get_setting("cloud", "revision"))
        << "the server revision persists for the next optimistic upload";
    cfg.data.erase("cloud");
}

// The §2.4 Backups sub-view (text projection): snapshots list newest-first,
// a corrupt snapshot refuses restore up front, delete and restore are both
// NO-first ("y" only), and a successful restore rewinds the company,
// repoints the terminal slot ([SAVE-R2]), re-stamps last-played, and
// proceeds to team build (base camp).
TEST(PlatformHeadless, text_picker_backups_delete_and_restore_round_trip)
{
    restore_default_campaigns(); // order-independent: install the packages
    HeadlessSaveDirSandbox sandbox;
    // OLD (seq 1) and MID (seq 2) snapshots under a NEW current state, plus
    // a corrupt snapshot at seq 9 (bad magic, sorts first: seq desc).
    ASSERT_TRUE(seed_headless_company("wp3hlr", "OLD BAND", 5000));
    ASSERT_TRUE(og::data::backup_company_now("wp3hlr"));
    ASSERT_TRUE(seed_headless_company("wp3hlr", "MID BAND", 5500));
    ASSERT_TRUE(og::data::backup_company_now("wp3hlr"));
    ASSERT_TRUE(seed_headless_company("wp3hlr", "NEW BAND", 6000));
    {
        const std::filesystem::path backups_dir =
            std::filesystem::path(get_user_path()) / "save" / "backups";
        std::error_code ec;
        std::filesystem::create_directories(backups_dir, ec);
        std::ofstream corrupt(backups_dir / "wp3hlr.009.gtl",
                              std::ios::binary | std::ios::trunc);
        corrupt << "not a backup";
        ASSERT_TRUE(corrupt.good());
    }
    og::data::set_company_clock_for_tests(444444);

    // Snapshot rows (seq desc): 1 = seq 9 (corrupt), 2 = seq 2 (MID),
    // 3 = seq 1 (OLD).
    const std::string input =
        "7\n"       // main: load company -> the company list
        "2\n"       //   list: backups...
        "1\n"       //     #1 = wp3hlr (the only company)
        "1\n"       //     backups: restore...
        "1\n"       //       #1 = seq 9 corrupt -> damaged, no confirm
        "2\n"       //     backups: delete...
        "2\n"       //       #2 = seq 2 (MID)...
        "\n"        //       blank confirm = NO (NO-first) -> kept
        "2\n"       //     backups: delete...
        "2\n"       //       #2 = seq 2 again...
        "y\n"       //       explicit yes -> deleted
        "1\n"       //     backups: restore... (rows now: seq 9, seq 1)
        "2\n"       //       #2 = seq 1 (OLD)...
        "\n"        //       blank confirm = NO -> not restored
        "1\n"       //     backups: restore...
        "2\n"       //       #2 = seq 1 (OLD)...
        "y\n"       //       explicit yes -> rewound -> team build
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutSilencer stdout_silencer;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    og::data::set_company_clock_for_tests(std::nullopt);

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("wp3hlr", config.save_name)
        << "[SAVE-R2] a restore repoints the terminal slot";

    // The slot file holds the rewound OLD state, re-stamped by the pinned
    // clock (§3.7 step 4).
    const std::optional<og::data::CompanyInfo> header =
        og::data::read_company_header("wp3hlr");
    ASSERT_TRUE(header && header->valid);
    EXPECT_EQ("OLD BAND", header->display_name);
    EXPECT_EQ(444444, header->last_played_unix_s);

    // Snapshots after the round trip: the pre-restore NEW state became the
    // newest (seq max+1 = 10), the corrupt seq 9 survives untouched, MID
    // (seq 2) was explicitly deleted, OLD (seq 1) survives its own restore.
    const std::vector<og::data::CompanyBackupInfo> backups =
        og::data::list_company_backups("wp3hlr");
    ASSERT_EQ(3u, backups.size());
    EXPECT_EQ(10, backups[0].seq);
    EXPECT_EQ("NEW BAND", backups[0].header.display_name)
        << "the pre-restore state must be snapshotted first (§3.7 step 1)";
    EXPECT_EQ(9, backups[1].seq);
    EXPECT_FALSE(backups[1].header.valid);
    EXPECT_EQ(1, backups[2].seq);
}

// Packs a one-file .glad (campaign.yaml with the given title) into the user
// campaigns dir so label formatting can see a real package.
static bool install_titled_package(const std::string& id,
                                   const std::string& title)
{
    namespace fs = std::filesystem;
    const fs::path staging =
        fs::path(get_user_path()) / "dup_title_staging" / id;
    std::error_code ec;
    fs::create_directories(staging, ec);
    if (ec)
        return false;
    {
        std::ofstream out(staging / "campaign.yaml");
        out << "format_version: 1\ntitle: " << title << "\nversion: 1\n";
        if (!out)
            return false;
    }
    const fs::path archive =
        fs::path(get_user_path()) / "campaigns" / (id + ".glad");
    return zip_contents_with_error(staging.string(), archive.string()) ==
        ArchiveIoError::None;
}

// Two installed packages sharing a title must stay distinguishable in the
// campaign-select labels: duplicates carry the raw id as a suffix, unique
// titles stay clean.
TEST(PlatformHeadless, campaign_select_labels_disambiguate_duplicate_titles)
{
    restore_default_campaigns(); // order-independent: install the packages

    const std::string id_a = "test_dup_a";
    const std::string id_b = "test_dup_b";
    ASSERT_TRUE(install_titled_package(id_a, "Twin Peaks"));
    ASSERT_TRUE(install_titled_package(id_b, "Twin Peaks"));
    og::data::clear_campaign_metadata_cache(); // drop stale negative entries

    const std::vector<std::string> labels =
        og::ui::format_campaign_select_labels(
            {id_a, id_b, "gladiator"});
    ASSERT_EQ(3u, labels.size());
    EXPECT_EQ("Twin Peaks [test_dup_a]", labels[0]);
    EXPECT_EQ("Twin Peaks [test_dup_b]", labels[1]);
    EXPECT_EQ("Gladiator", labels[2]);

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::remove(fs::path(get_user_path()) / "campaigns" / (id_a + ".glad"), ec);
    fs::remove(fs::path(get_user_path()) / "campaigns" / (id_b + ".glad"), ec);
    fs::remove_all(fs::path(get_user_path()) / "dup_title_staging", ec);
    og::data::clear_campaign_metadata_cache();
}

// Selecting a campaign must mount its package: the text GO path loads levels
// straight from the mounted package, so a selection that only updated strings
// would silently keep playing the previously mounted campaign.
TEST(PlatformHeadless, text_picker_campaign_select_mounts_selection)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"))
        << "the modes package ships with the game and should mount";

    const std::string input =
        "2\n"       // main: continue -> team build
        "10\n"      // team build: Scenario submenu
        "1\n"       // scenario: set campaign
        "1\n"       //   entry 1 is always the default campaign
        "7\n"       // scenario: back -> team build (B5: TROOPS retired)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutSilencer stdout_silencer;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("gladiator", config.campaign);
    EXPECT_EQ("gladiator", get_mounted_campaign())
        << "campaign selection must re-point the mount, not just strings";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// EOF at Campaign Select keeps the CURRENT campaign. The configured campaign
// is deliberately NOT the first listed one (order_campaigns_for_select puts
// gladiator first), so "keep" and "fall back to the first entry" differ.
// The paired control is text_picker_campaign_select_mounts_selection, where
// an answered prompt switches the campaign.
TEST(PlatformHeadless, text_picker_campaign_select_eof_keeps_the_current_campaign)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    std::string output;
    std::string returned;
    std::string config_after;
    std::string save_after;
    int error_code = -1;
    ASSERT_EQ(0, og::ui::text_picker_testing_campaign_select(
                     "modes", "", output, returned, config_after, save_after,
                     error_code));

    EXPECT_NE(std::string::npos, output.find("--- Campaign Select ---"))
        << "the list was offered (entries exist): " << output;
    EXPECT_NE(std::string::npos, output.find("  1. Gladiator"))
        << "gladiator is listed first, so keep != first entry: " << output;
    EXPECT_EQ("modes", returned) << "EOF keeps the current campaign";
    EXPECT_EQ("modes", config_after);
    EXPECT_EQ("modes", save_after);
    EXPECT_EQ(static_cast<int>(og::ui::TextPickerErrorCode::None), error_code);
    EXPECT_EQ("modes", get_mounted_campaign());

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// With no campaign package visible at all, Campaign Select keeps the current
// campaign, SAYS so, and records CampaignIoError — and it answers the kept id
// (never empty: empty is a cancel), the campaign the save still stands on.
// The filesystem is a fresh PhysFS whose only mount is an empty directory
// (FreshFilesystemForIoInit restores the test filesystem afterwards).
TEST(PlatformHeadless, text_picker_campaign_select_with_no_campaigns_keeps_the_current_one)
{
    FreshFilesystemForIoInit filesystem_guard;
    const std::filesystem::path empty_root =
        std::filesystem::temp_directory_path() / "openglad-headless-nocampaigns";
    std::error_code ec;
    std::filesystem::remove_all(empty_root, ec);
    std::filesystem::create_directories(empty_root / "campaigns", ec);
    ASSERT_FALSE(ec);
    ASSERT_TRUE(og::resources::init("og_unit_headless_platform"));
    ASSERT_TRUE(og::resources::set_write_dir(empty_root.string()));
    ASSERT_TRUE(og::resources::mount(empty_root.string().c_str(), nullptr, 1));
    ASSERT_TRUE(list_campaigns().empty())
        << "the arranged filesystem must list no campaign package";

    std::string output;
    std::string returned;
    std::string config_after;
    std::string save_after;
    int error_code = -1;
    ASSERT_EQ(0, og::ui::text_picker_testing_campaign_select(
                     "gladiator", "1\n", output, returned, config_after,
                     save_after, error_code));

    EXPECT_EQ(std::format("No campaigns found; keeping '{}'.\n",
                          og::data::campaign_display_title("gladiator")),
              output)
        << "the kept campaign is named, and nothing else is printed";
    EXPECT_EQ("gladiator", returned)
        << "the kept id, never empty: empty means the player cancelled";
    EXPECT_EQ("gladiator", config_after);
    EXPECT_EQ(static_cast<int>(og::ui::TextPickerErrorCode::CampaignIoError),
              error_code);

    std::filesystem::remove_all(empty_root, ec);
}

// Users must see human titles, never raw campaign ids: "Gladiator" from the
// package's campaign.yaml and "1. SOUTH OF TALWOOD (BEGINNING)" from the
// scen1.fss header. The selection state keeps the raw id.
TEST(PlatformHeadless, text_picker_shows_display_titles_when_campaign_mounted)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    const std::string input =
        "2\n"       // main: continue -> team build
        "10\n"      // team build: Scenario submenu (labels print)
        "5\n"       // scenario: progress
        "2\n"       // scenario: set level (blank keeps current)
        "\n"
        "1\n"       // scenario: set campaign (blank keeps current)
        "\n"
        "7\n"       // scenario: back -> team build (B5: TROOPS retired)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ("gladiator", config.campaign)
        << "display titles must not leak into the selection state";
    EXPECT_EQ("gladiator", get_mounted_campaign());

    EXPECT_NE(std::string::npos, out.find("Set Campaign (Gladiator)"));
    EXPECT_NE(std::string::npos,
              out.find("Set Level (1. SOUTH OF TALWOOD (BEGINNING))"));
    EXPECT_NE(std::string::npos,
              out.find("Current campaign progress: campaign=Gladiator "
                       "level=1. SOUTH OF TALWOOD (BEGINNING).\n"));
    EXPECT_NE(std::string::npos,
              out.find("Set level (current 1. SOUTH OF TALWOOD (BEGINNING)): "));
    EXPECT_NE(std::string::npos, out.find("  1. Gladiator\n"))
        << "campaign select must list titles, default campaign first";
    EXPECT_NE(std::string::npos, out.find("Multiplayer Arenas"))
        << "campaign select must list every package by title";
    EXPECT_EQ(std::string::npos, out.find("org.openglad."))
        << "raw campaign ids must never reach the display";
}

// Scenario titles are read from the MOUNTED package; when the session
// campaign diverges from the mount the level must fall back to the bare
// number instead of showing a title from the wrong campaign.
TEST(PlatformHeadless, text_picker_level_display_falls_back_when_mount_differs)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"))
        << "the modes package ships with the game and should mount";

    const std::string input =
        "2\n"       // main: continue -> team build
        "10\n"      // team build: Scenario submenu (labels print)
        "5\n"       // scenario: progress
        "7\n"       // scenario: back -> team build (B5: TROOPS retired)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.campaign = "gladiator"; // diverges from the ctf mount
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("Set Level (1)\n"))
        << "an unmounted campaign's level must display as a bare number";
    EXPECT_NE(std::string::npos, out.find("Set Campaign (Gladiator)"))
        << "campaign titles resolve via a private mount even when unmounted";
    EXPECT_NE(std::string::npos,
              out.find("Current campaign progress: campaign=Gladiator level=1.\n"));
    EXPECT_EQ(std::string::npos, out.find("SOUTH OF TALWOOD"))
        << "titles must never be read from a package other than the mount";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// §2.5 per-row TRAIN (text shape): 'train 2' opens the train flow SEEDED on
// roster row 2 — the banner names the second member's family and the first
// member's train screen never appears.
TEST(PlatformHeadless, text_picker_roster_train_row_opens_seeded_member)
{
    restore_default_campaigns(); // order-independent: install the packages

    const std::string input =
        "2\n"        // main: continue -> team build (base camp)
        "1\n"        // base camp: roster
        "train 2\n"  //   roster: train row 2 directly (the mage)
        "1\n"        //   train: +1 STR on the SEEDED member
        "a\n"        //   train: accept (autosaves the active slot)
        "b\n"        //   train: back to the roster
        "\n"         //   roster: blank exits
        "8\n"        // base camp: back -> main
        "6\n";       // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER, FAMILY_MAGE};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("(MAGE) ---"))
        << "'train 2' must seed the session on roster row 2 (the mage)";
    EXPECT_EQ(std::string::npos, out.find("(SOLDIER) ---"))
        << "the train screen must never open on the first member";
    EXPECT_NE(std::string::npos, out.find("Training accepted."))
        << "the seeded member's +1 STR should be affordable and accepted";

    // Hygiene: the train accept autosaved the text client's slot; reap it so
    // company-listing tests stay order-independent.
    (void)remove_user_file("save/" + config.save_name + ".gtl");
    og::data::set_active_company_slot("save0");
}

// New Ability Select (docs/ability-select-design.md E.2): 'equip N' opens a
// roster row's abilities page, printed from the shared model; set / swap /
// clear / default edit a copy and a blank line commits it to the hero and
// autosaves. Every refusal is in words and changes nothing.
TEST(PlatformHeadless, text_picker_equip_sets_clears_and_defaults)
{
    restore_default_campaigns(); // order-independent: install the packages
    const std::string saved_pref =
        cfg.get_setting("effects", "new_ability_select");
    struct RestorePref {
        std::string value;
        ~RestorePref()
        {
            cfg.apply_setting("effects", "new_ability_select", value);
        }
    } restore_pref{saved_pref};
    cfg.apply_setting("effects", "new_ability_select", "on");

    const std::string input =
        "2\n"           // main: continue -> team build (base camp)
        "1\n"           // base camp: roster
        "equip 9\n"     //   roster: no such row
        "equip 2\n"     //   roster: the mage's abilities page
        "clear 1\n"     //     key 1 empty
        "default\n"     //     ... and the class default back
        "clear 3\n"     //     FREEZE TIME to the bench
        "set s1 1\n"    //     bench 1 (FREEZE TIME) onto SHIFTER+1
        "swap 1 2\n"    //     keys 1 and 2 trade places
        "set x 1\n"     //     refused: no key x
        "set 1 9\n"     //     refused: no bench item 9
        "swap 1 q\n"    //     refused: no key q
        "clear 7\n"     //     refused: no key 7
        "bogus\n"       //     refused: not a command
        "\n"            //     blank: commit and autosave
        "\n"            //   roster: blank exits
        "8\n"           // base camp: back -> main
        "6\n";          // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER, FAMILY_MAGE};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);

    EXPECT_NE(std::string::npos,
              out.find("'deploy N' | 'train N' | 'equip N' | blank line exits"))
        << "the roster names the command";
    EXPECT_NE(std::string::npos, out.find("Invalid roster row.\n"));
    const std::size_t page = out.find("--- ABILITIES: ");
    ASSERT_NE(std::string::npos, page) << out;
    EXPECT_NE(std::string::npos, out.find("(Mage, level ", page))
        << "the page's subtitle names the class";
    EXPECT_NE(std::string::npos, out.find(" 1 TELEPORT", page))
        << "the belt rows are the model's own text";
    EXPECT_NE(std::string::npos, out.find("S1 TELEPORT MARKER", page));
    EXPECT_NE(std::string::npos, out.find("Bench: (none)", page));
    EXPECT_NE(std::string::npos, out.find(" 1 --", page))
        << "'clear 1' empties key 1";
    EXPECT_NE(std::string::npos, out.find("Bench 1: FREEZE TIME", page))
        << "'clear 3' benches key 3's ability";
    EXPECT_NE(std::string::npos, out.find("Invalid belt slot.\n", page));
    EXPECT_NE(std::string::npos, out.find("Invalid bench item.\n", page));
    EXPECT_NE(std::string::npos, out.find("Unrecognized command.\n", page));
    EXPECT_NE(std::string::npos, out.find("Abilities saved.\n", page));

    // The committed layout, from the autosaved company file: the same edits
    // through the model, on the class default.
    const FamilyDescriptor* const fd = get_family_descriptor(FAMILY_MAGE);
    og::sim::belt::Bytes expected = og::sim::belt::default_bytes();
    og::ui::ability_clear(expected, 2);
    const og::ui::AbilityPage cleared =
        og::ui::ability_page("X", fd, 1, 1, expected);
    ASSERT_EQ(1u, cleared.bench.size());
    og::ui::ability_place(expected, fd, 1, 3, *cleared.bench[0].entry);
    og::ui::ability_swap(expected, fd, 1, 0, 1);
    SaveData reloaded;
    ASSERT_TRUE(reloaded.load(config.save_name)) << config.save_name;
    const guy* mage = nullptr;
    for (const auto& member : reloaded.team_list)
        if (member && member->family == FAMILY_MAGE)
            mage = member.get();
    ASSERT_NE(nullptr, mage);
    EXPECT_EQ(expected, mage->belt) << "the commit reached the saved hero";
    EXPECT_NE(og::sim::belt::default_bytes(), mage->belt);

    (void)remove_user_file("save/" + config.save_name + ".gtl");
    og::data::set_active_company_slot("save0");
}

// The page's two doors in words: New Ability Select off refuses, and a
// blank line with nothing changed writes nothing.
TEST(PlatformHeadless, text_picker_equip_refuses_with_the_setting_off)
{
    restore_default_campaigns();
    const std::string saved_pref =
        cfg.get_setting("effects", "new_ability_select");
    struct RestorePref {
        std::string value;
        ~RestorePref()
        {
            cfg.apply_setting("effects", "new_ability_select", value);
        }
    } restore_pref{saved_pref};

    const auto drive = [](const std::string& input) {
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;
        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER, FAMILY_MAGE};
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        (void)remove_user_file("save/" + config.save_name + ".gtl");
        og::data::set_active_company_slot("save0");
        return stdout_capture.restore();
    };

    cfg.apply_setting("effects", "new_ability_select", "off");
    std::string out = drive("2\n1\nequip 2\n\n8\n6\n");
    EXPECT_NE(std::string::npos,
              out.find("Abilities need New Ability Select (Game Settings).\n"))
        << out;
    EXPECT_EQ(std::string::npos, out.find("--- ABILITIES: "));

    cfg.apply_setting("effects", "new_ability_select", "on");
    out = drive("2\n1\nequip 2\n\n\n8\n6\n");
    EXPECT_NE(std::string::npos, out.find("--- ABILITIES: ")) << out;
    EXPECT_EQ(std::string::npos, out.find("Abilities saved."))
        << "nothing changed, nothing saved";
}

// #207: the SCENARIO submenu's Replay Level prompt on the text client —
// the invalid-id, earned-roads and cleared refusals, then the cleared arm:
// the cursor moves onto the level, the answer speaks in the replay voice,
// and PROGRESS confirms the moved cursor.
TEST(PlatformHeadless, text_picker_replay_level_prompt_gates_and_arms)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData seed;
        seed.reset();
        seed.save_name = "REPLAY BAND";
        seed.current_campaign = "gladiator";
        seed.scen_num = 3;
        seed.add_level_completed("gladiator", 1);
        seed.add_level_completed("gladiator", 2);
        seed.last_played_unix_s = 9000;
        ASSERT_EQ(SaveDataIoError::None, seed.save_with_error("replaytc"));
    }

    const std::string input =
        "7\n"       // main: load company -> the company list
        "1\n"       //   list: open company...
        "1\n"       //     row 1 = REPLAY BAND -> team build
        "10\n"      // team build: Scenario submenu
        "6\n"       // scenario: replay level (invalid value)
        "abc\n"
        "6\n"       // scenario: replay level (unearned forward id)
        "15\n"
        "6\n"       // scenario: replay level (in frontier but uncleared)
        "3\n"
        "6\n"       // scenario: replay level -> 1 (cleared: ARMS)
        "1\n"
        "5\n"       // scenario: progress (prints the moved cursor)
        "7\n"       // scenario: back -> team build (B5: TROOPS retired)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("Replay level (must be cleared): "));
    EXPECT_NE(std::string::npos, out.find("Invalid level.\n"));
    EXPECT_NE(std::string::npos, out.find("That road is not open yet.\n"));
    EXPECT_NE(std::string::npos, out.find("That level is not cleared yet.\n"));
    EXPECT_NE(std::string::npos,
              out.find("Replaying SOUTH OF TALWOOD (BEGINNING). "
                       "GO when ready.\n"))
        << "the cleared arm answers in the replay voice";
    EXPECT_NE(std::string::npos,
              out.find("Current campaign progress: campaign=Gladiator "
                       "level=1. SOUTH OF TALWOOD (BEGINNING).\n"))
        << "arming moved the cursor onto the level";
    EXPECT_EQ(1, config.level);

    (void)remove_user_file("save/replaytc.gtl");
    og::data::set_active_company_slot("save0");
}

// #207 arm lifecycle on the text client: a campaign SWITCH after Replay
// Level abandons the excursion (the shared rule is pinned behaviorally on
// the curses twin and at apply_campaign_selection; the text tail has its
// own clear because its select writes the save directly). This drives the
// text chain end-to-end — arm, then switch to a NON-default campaign — so
// the switch-side clear executes on this client, with the switch itself
// asserted through the selection and mount state.
TEST(PlatformHeadless, text_picker_campaign_switch_after_replay_arm)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData seed;
        seed.reset();
        seed.save_name = "SWITCH BAND";
        seed.current_campaign = "gladiator";
        seed.scen_num = 3;
        seed.add_level_completed("gladiator", 1);
        seed.add_level_completed("gladiator", 2);
        seed.last_played_unix_s = 9000;
        ASSERT_EQ(SaveDataIoError::None, seed.save_with_error("switchtc"));
    }

    const std::string input =
        "7\n"       // main: load company -> the company list
        "1\n"       //   list: open company...
        "1\n"       //     row 1 = SWITCH BAND -> team build
        "10\n"      // team build: Scenario submenu
        "6\n"       // scenario: replay level -> 1 (cleared: ARMS)
        "1\n"
        "1\n"       // scenario: set campaign
        "2\n"       //   entry 2 = the first NON-default campaign (SWITCH)
        "7\n"       // scenario: back -> team build (B5: TROOPS retired)
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("Replaying"))
        << "the excursion armed before the switch";
    EXPECT_NE("gladiator", config.campaign)
        << "entry 2 must be a real switch off the default campaign";
    EXPECT_EQ(config.campaign, get_mounted_campaign())
        << "the switch re-points the mount";

    (void)remove_user_file("save/switchtc.gtl");
    og::data::set_active_company_slot("save0");
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// §2.5 MATCHUP sub-prompt: the historical 'play N' spelling changes
// preferred-team metadata only, while 'move SLOT N' moves a roster slot
// across teams (the §3.8 move autosave rides the valid move). The former TEAMS
// screen previously had no test surface at all (WP7 coverage pass); the
// roster/deploy legs bundle their invalid-row rejections for the same reason.
TEST(PlatformHeadless, text_picker_matchup_screen_play_and_move_commands)
{
    restore_default_campaigns(); // order-independent: install the packages

    const std::string input =
        "2\n"           // main: continue -> team build (base camp)
        "1\n"           // base camp: roster
        "deploy 99\n"   //   roster: deploy row out of range
        "train 99\n"    //   roster: train row out of range
        "gibberish\n"   //   roster: unrecognized command
        "\n"            //   roster: blank exits
        "4\n"           // base camp: deploy prompt
        "abc\n"         //   non-numeric row rejected
        "10\n"          // base camp: Scenario submenu
        "4\n"           // scenario: matchup -> matchup sub-prompt
        "play 9\n"      //   team out of range
        "play 4\n"      //   in range but no heroes on team 4
        "play 1\n"      //   valid: preferred-team metadata only
        "play 2 1\n"    //   playable-seat form is explicitly unavailable
        "move 0 1\n"    //   slot out of range
        "move 1 9\n"    //   team out of range
        "move 1 2\n"    //   valid: slot 1 -> team 2 (§3.8 autosave)
        "move 1 1\n"    //   valid: back to team 1
        "gibberish\n"   //   unrecognized command
        "\n"            //   blank exits matchup
        "7\n"           // scenario: back -> team build (B5: TROOPS retired)
        "8\n"           // base camp: back -> main
        "6\n";          // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER, FAMILY_MAGE};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("--- Matchup ---\n"));
    EXPECT_EQ(std::string::npos, out.find("--- Teams ---\n"))
        << "the retired TEAMS title must not remain user-visible";
    EXPECT_EQ(std::string::npos, out.find("4 Player\n"))
        << "the terminal Main menu must not expose retired player-count rows";
    EXPECT_NE(std::string::npos,
              out.find("Matchup (simulation has no player controls):"))
        << "the Matchup prompt must not imply controllable seats";
    EXPECT_NE(std::string::npos, out.find("No heroes on team 9.\n"))
        << "an out-of-range 'play' team must be rejected";
    EXPECT_NE(std::string::npos, out.find("No heroes on team 4.\n"))
        << "'play' onto an unmanned team must be rejected";
    EXPECT_NE(std::string::npos,
              out.find("Preferred-team metadata is now RED; "
                       "the text simulator has no player controls.\n"))
        << "'play 1' must be labeled as metadata, not a controllable seat";
    EXPECT_NE(std::string::npos,
              out.find("Player-seat assignments are unavailable in "
                       "the text simulator.\n"))
        << "the removed exact-seat form must be rejected clearly";
    EXPECT_EQ(std::string::npos, out.find(" TEAM (P"))
        << "text Matchup rows must never claim P# seat ownership";
    EXPECT_NE(std::string::npos, out.find("Invalid slot or team.\n"))
        << "out-of-range 'move' inputs must be rejected";
    EXPECT_NE(std::string::npos, out.find("Moved slot 1 to "))
        << "a valid 'move' must land and report the target team";
    EXPECT_NE(std::string::npos, out.find("Invalid roster row.\n"))
        << "out-of-range roster deploy/train rows must be rejected";

    // Hygiene: the valid move autosaved the text client's slot; reap it so
    // company-listing tests stay order-independent.
    (void)remove_user_file("save/" + config.save_name + ".gtl");
    og::data::set_active_company_slot("save0");
}

// --- #206 CAMP: the scripted Base Camp zone, text projection ---------------

namespace {

// Registers a throwaway scripted campaign for one test and restores the
// pack-script registry (and the gameplay context campaign dispatch resolves)
// afterwards — the test_campaign_picker_session fixture approach. The chunk
// name deliberately does NOT start with `packs/`: that prefix declares the
// bytes to the pack-Lua coverage inventory, and this throwaway chunk exists
// nowhere in the repository (the test_classpack_lua_decl discipline).
class ScopedSyntheticCampaignPicker
{
public:
    // `replace_all` drops the installed packs for the lifetime of the guard
    // instead of registering on top of them — the only way to reach a VM
    // where NOTHING is registered now that packs/core ships a default
    // lineup pricing (docs/lineup-design.md C5).
    explicit ScopedSyntheticCampaignPicker(const std::string& source,
                                           bool replace_all = false)
        : previous_game_(current_game)
        , scripts_(og::script::pack_scripts())
    {
        current_game = nullptr;  // dispatch resolves the shared UI VM
        if (replace_all)
            og::script::clear_pack_scripts();
        og::script::register_pack_script(
            {"test.textcamp", "textcamp/scripts/c.lua", source});
    }

    ~ScopedSyntheticCampaignPicker()
    {
        og::script::clear_pack_scripts();
        for (const og::script::PackScript& script : scripts_)
            og::script::register_pack_script(script);
        current_game = previous_game_;
    }

private:
    GameplayContext* previous_game_;
    std::vector<og::script::PackScript> scripts_;
};

} // namespace

// The Team Build CAMP row (ordinal 7) opens the scripted Base Camp zone: the
// composition renders through the shared driver (byte-identical with curses)
// — the hoisted readout as the panel heading, a text widget CLIPPED to its
// declared band, the docket in the shared row vocabulary, and the roster
// block with the deploy padlock and its reason inline. og.campaign_gold
// proves the providers point at THIS picker's live save; an action
// debits/toasts/autosaves, a page row opens the book rooted at that page, a
// level row runs the text set-level tail, and the oath row cycles a hero's
// campaign_tag with the full-word toast. 0 at the camp closes it.
TEST(PlatformHeadless, text_picker_camp_drive_runs_the_scripted_zone)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    // The earned-roads gate closes unearned docket rows, so the company this
    // drive opens has already cleared THE PIT (level 9) — the level row
    // under test is a REPLAY, the state the camp's set-level tail serves.
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "CAMP BAND";
        sd.current_campaign = "gladiator";
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "Arthur";
        sd.team_list[0]->teamnum = 0;
        sd.team_list[0]->deployed = true;
        sd.team_size = 1;
        sd.scen_num = 1;
        sd.add_level_completed("gladiator", 9);
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("campgate"));
    }
    ScopedSyntheticCampaignPicker picker(R"LUA(og.register_campaign_hooks({
  base_camp = function()
    return {
      widgets = {
        { kind = "readout", items = {
            { label = "PURSE", value = og.campaign_gold() .. "g" },
            { label = "ROAD", value = "OPEN" },
          } },
        { kind = "text", weight = 1, lines = {
            "The company waits at the fire.",
            "CLIPPED: a one-unit band holds one line.",
          } },
        { kind = "actions", entries = {
            { id = "300", label = "THE CIRCLE", kind = "level", level = 300, note = "4 teams" },
            { id = "9", label = "THE PIT", kind = "level", level = 9 },
            { id = "kit", label = "FIELD KIT", kind = "action", cost = 100 },
            { id = "stores", label = "KETTLE'S STORES", kind = "page" },
            { id = "gone", kind = "level", level = 4242 },
          } },
        { kind = "roster",
          locks = { { unset = true, reason = "Swear first." } },
          assign = { key = "muster", labels = { "WAR", "BURDEN" } } },
      },
    }
  end,
  picker_menu = function(page_id)
    return {
      title = "KETTLE'S STORES",
      lines = { "Purse " .. og.campaign_gold() .. "g." },
      entries = {
        { id = "bread", label = "BREAD", kind = "action", cost = 10 },
      },
    }
  end,
  picker_action = function(entry_id)
    og.campaign_state_set("kit", 1)
    return { message = "Stowed for the road." }
  end,
}))LUA");

    const std::string input =
        "7\n"          // main: load company -> the company list
        "1\n"          //   list: open company...
        "1\n"          //     #1 = campgate (the cleared-9 band) -> team build
        "1\n"          // base camp: roster
        "deploy 1\n"   //   bench the soldier: benching is never refused
        "deploy 1\n"   //   deploying him back is: the camp's lock binds the
                       //   client's OWN roster row, not just the camp screen
        "\n"           //   roster: blank exits
        "7\n"          // team build: camp -> the scripted zone
        "99\n"         //   camp: out-of-range row -> invalid notice
        "1\n"          //   camp: a LABELLED road this campaign does not
                       //   carry -> refused (never "Level set to")
        "5\n"          //   camp: an unlabelled missing road -> refused too
        "3\n"          //   camp: FIELD KIT -> debit + toast + autosave
        "4\n"          //   camp: KETTLE'S STORES -> the book rooted at the page
        "1\n"          //     page: BREAD -> debit + toast
        "0\n"          //     page: back at the door's root -> the camp
        "6\n"          //   camp: SWEAR MUSTER -> the swear prompt
        "9\n"          //     swear: out-of-range roster row -> invalid notice
        "1\n"          //     swear: cycle row 1 (unset -> WAR)
        "1\n"          //     swear: cycle row 1 again (WAR -> BURDEN)
        "0\n"          //     swear: done -> the camp
        "2\n"          //   camp: THE PIT (level 9) -> the text set-level tail
        "2\n"          //   camp: THE PIT again -> the cursor is already
                       //   there, so the click is refused in the same words
                       //   the SDL camp uses (never a second confirmation)
        "0\n"          //   camp: back -> team build
        "8\n"          // team build: back -> main
        "6\n";         // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ(9, config.level)
        << "a camp level row must run the text set-level tail";

    EXPECT_NE(std::string::npos, out.find("--- Camp ---"));
    // The readout is ONE line of label/value cells, hoisted to the top
    // because the roster does not lead the composition.
    EXPECT_NE(std::string::npos, out.find("PURSE 5000g | ROAD OPEN\n"))
        << "og.campaign_gold must read the picker client's live save";
    EXPECT_NE(std::string::npos, out.find("The company waits at the fire.\n"));
    EXPECT_EQ(std::string::npos, out.find("CLIPPED:"))
        << "a widget weighed smaller than its lines CLIPS on the terminal "
           "exactly as it does on the panel";
    // The docket composes through the shared campaign_picker_row_text helper:
    // page rows wear the door marker, costed rows quote their price, and a
    // road the campaign does not carry reads CLOSED before the click —
    // whether the BOOK named the row (row 1) or the engine had to (row 5).
    EXPECT_NE(std::string::npos,
              out.find("   1. THE CIRCLE - 4 teams  [CLOSED]\n"))
        << "a labelled row must still declare a road the campaign lacks";
    EXPECT_NE(std::string::npos, out.find("   3. FIELD KIT  100g\n"));
    EXPECT_NE(std::string::npos, out.find("   4. KETTLE'S STORES  >\n"));
    EXPECT_NE(std::string::npos, out.find("   5. SCEN 4242  [CLOSED]\n"));
    EXPECT_NE(std::string::npos, out.find("Camp # [1-6] (0 = back): "));
    EXPECT_NE(std::string::npos, out.find("Invalid camp row."));
    EXPECT_EQ(std::string::npos, out.find("Level set to THE CIRCLE."))
        << "a CLOSED road must never answer with a confirmation";
    EXPECT_EQ(std::string::npos, out.find("scen4242"))
        << "the loader's own diagnostics never reach the campaign's voice";
    EXPECT_NE(std::string::npos,
              out.find(std::string(og::ui::kCampaignLevelClosedMessage)))
        << "a CLOSED road refuses in the campaign's voice, not the loader's";
    // The action debited the acting wallet (visible in the refetched
    // readout) and its toast printed.
    EXPECT_NE(std::string::npos, out.find("PURSE 4900g | ROAD OPEN\n"))
        << "the 100g action debit must land before the zone refetch";
    EXPECT_NE(std::string::npos, out.find("Stowed for the road."));
    // The page row opened the BOOK rooted at that page, and its own action
    // debited the same wallet; closing it refetched the camp.
    EXPECT_NE(std::string::npos, out.find("--- KETTLE'S STORES ---"));
    EXPECT_NE(std::string::npos, out.find("Camp # [1-1] (0 = back): "))
        << "the book page asks for a camp row: the word 'mission' is retired";
    EXPECT_EQ(std::string::npos, out.find("Mission #"))
        << "no player-visible terminal surface keeps the v1 noun";
    EXPECT_NE(std::string::npos, out.find("PURSE 4890g | ROAD OPEN\n"))
        << "the camp refetches when a page door closes";
    // The C++-owned header strip: the purse is on the camp screen AND on
    // the shop page that quotes prices, never only on Team Build. The oath
    // heading is padded out to sit OVER the oath cell (column 49), not
    // parked beside the summary facts.
    EXPECT_NE(std::string::npos,
              out.find("COMPANY  DEP 0/1  GOLD 5000"
                       "                       MUSTER\n"))
        << "the camp header carries the purse and heads the oath column";
    EXPECT_NE(std::string::npos, out.find("COMPANY  DEP 0/1  GOLD 4900\n"))
        << "the book page carries the same strip while it quotes prices";
    // The roster block: the shared camp row composer, the padlock in the
    // deploy cell and the lock's reason inline (a terminal cannot draw a
    // glyph in a cell nobody clicks).
    EXPECT_NE(std::string::npos, out.find("      [L] "))
        << "an unsworn hero wears the deploy padlock";
    EXPECT_NE(std::string::npos, out.find("  Swear first.\n"))
        << "the lock's reason reads inline, before any refusal";
    EXPECT_EQ(std::string::npos, out.find("- - Swear first."))
        << "the unsworn oath cell must not stutter into the reason";
    // The lock is not decoration: the Team Build roster's own 'deploy N'
    // asks the camp first and prints the campaign's reason (the SDL panel
    // refuses the same toggle with the same words).
    EXPECT_NE(std::string::npos, out.find("blank line exits: Swear first.\n"))
        << "a locked deploy must be refused on the client's own roster row, "
           "answering that row's prompt in the campaign's words";
    EXPECT_EQ(std::string::npos, out.find(" deployed.\n"))
        << "the refused toggle must never report a deploy";
    // The oath door and its prompt.
    EXPECT_NE(std::string::npos, out.find("   6. SWEAR MUSTER  >\n"));
    EXPECT_NE(std::string::npos, out.find("Swear # [1-1] (0 = done): "));
    EXPECT_NE(std::string::npos, out.find("Invalid roster row."));
    EXPECT_NE(std::string::npos, out.find("Sworn to WAR."));
    EXPECT_NE(std::string::npos, out.find("Sworn to BURDEN."))
        << "the cycle runs unset -> WAR -> BURDEN, never back to unset";
    EXPECT_NE(std::string::npos, out.find("   1. [ ] "))
        << "the sworn hero's row lost the padlock (the unset lock stopped "
           "matching) and the swear prompt numbers the roster";
    // The set-level tail re-derives the CURRENT marker on the refetch, and
    // the row that now reads [CURRENT] answers the next click with the
    // refusal instead of confirming a move that never happens.
    EXPECT_NE(std::string::npos, out.find("Level set to THE PIT."));
    EXPECT_NE(std::string::npos, out.find("   2. THE PIT  [CURRENT]\n"));
    EXPECT_NE(std::string::npos,
              out.find(std::string(og::ui::kCampaignLevelUnchangedMessage)))
        << "a click on the row the cursor is parked on must be refused, in "
           "the words the SDL camp uses for the same click";

    // Hygiene: the Acted arm autosaved the text client's slot; reap it so
    // company-listing tests stay order-independent.
    (void)remove_user_file("save/" + config.save_name + ".gtl");
    og::data::set_active_company_slot("save0");
}

// G4 (docs/lineup-design.md Amendment 5), the text half of the install-site
// table: TextPickerClient's constructor installs og.campaign_my_team over
// og::ui::first_local_seat_team(save_data_), so the camp is told THIS
// client's own first fielded seat — not the save's my_team, and not team 0.
// The SDL twin (CampaignZoneUi.camp_my_team_answers_the_sdl_seat_provider)
// pins the lobby-derived answer; the curses twin is
// CursesPickerClient.camp_page_reads_my_team_from_the_clients_own_seats.
//
// The seats are read LIVE, once per composition: benching the TEAM 2 hero
// moves the first seat to the TEAM 1 hero and the camp says so on the next
// visit. The company's my_team is 0 after the load (it is not a saved
// field), so the shipped fallback — og::data::campaign_my_team_fallback,
// which answers my_team verbatim — would say 0 on every line below; that
// is the answer this drive must never print.
//
// This also carries the intent of ModesBookTest.
// macros_answer_to_the_local_seats_team, deleted with the modes book's
// MATCH SETUP macros (the only in-tree Lua reader of og.campaign_my_team):
// "mine" is the seat's team, never team 0.
TEST(PlatformHeadless, text_picker_camp_reads_my_team_from_its_own_seats)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "SEAT BAND";
        sd.current_campaign = "gladiator";
        // Slot 0 fields TEAM 2 — neither the default 0 nor the neighbour 1,
        // so an answer of 2 can only have come from the derivation.
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "Arthur";
        sd.team_list[0]->teamnum = 2;
        sd.team_list[0]->deployed = true;
        sd.team_list[1] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[1]->name = "Bors";
        sd.team_list[1]->teamnum = 1;
        sd.team_list[1]->deployed = true;
        sd.team_size = 2;
        sd.scen_num = 1;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("seatband"));
    }
    ScopedSyntheticCampaignPicker picker(R"LUA(og.register_campaign_hooks({
  base_camp = function()
    return {
      widgets = {
        { kind = "text", lines = { "MY SEAT TEAM " .. og.campaign_my_team() } },
        { kind = "roster" },
      },
    }
  end,
}))LUA");

    const std::string input =
        "7\n"          // main: load company -> the company list
        "1\n"          //   list: open company...
        "1\n"          //     #1 = seatband -> team build
        "7\n"          // team build: camp -> "MY SEAT TEAM 2"
        "0\n"          //   camp: back
        "1\n"          // team build: roster
        "deploy 1\n"   //   bench Arthur (TEAM 2): the first seat moves
        "\n"           //   roster: blank exits
        "7\n"          // team build: camp -> "MY SEAT TEAM 1"
        "0\n"          //   camp: back
        "8\n"          // team build: back -> main
        "6\n";         // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);

    const std::size_t first = out.find("MY SEAT TEAM 2");
    const std::size_t second = out.find("MY SEAT TEAM 1");
    EXPECT_NE(std::string::npos, first)
        << "the camp must answer the client's OWN first fielded seat:\n"
        << out;
    EXPECT_NE(std::string::npos, second)
        << "benching the TEAM 2 hero moves the first seat to TEAM 1, and "
           "the next composition must read it LIVE:\n"
        << out;
    EXPECT_LT(first, second)
        << "the TEAM 2 answer comes from the first camp visit, the TEAM 1 "
           "answer from the visit after the bench";
    EXPECT_EQ(std::string::npos, out.find("MY SEAT TEAM 0"))
        << "0 is what the shipped fallback (my_team) and a provider-less "
           "install would both answer: the text client installs neither";
    EXPECT_EQ(std::string::npos, out.find("MY SEAT TEAM 3"));
    // The bench really happened (the second answer is not the first one
    // repeated): the client's own roster reports it.
    EXPECT_NE(std::string::npos, out.find("Arthur benched.\n"))
        << "the drive's premise is a bench the roster accepted:\n" << out;

    // Hygiene: the bench autosaved the text client's slot; reap it so
    // company-listing tests stay order-independent.
    (void)remove_user_file("save/" + config.save_name + ".gtl");
    og::data::set_active_company_slot("save0");
}
// --- LINEUP, the text twin (docs/lineup-design.md §8) -------------------

namespace {

// A company with two seated teams: three fighters on team 0 (my_team, so
// the derivation seats it) and one on team 1. Levels descend by slot so the
// power-less SPLIT FAIR order (level desc, tie slot) is fully determined.
bool seed_lineup_company(const std::string& slot)
{
    SaveData sd;
    sd.reset();
    sd.save_name = "LINEUP BAND";
    // A versus campaign, kept deliberately after C5 made the knobs live
    // everywhere: this drive is the modes half of the pair, and its classic
    // twin below now asserts the SAME answers on gladiator.
    sd.current_campaign = "modes";
    sd.my_team = 0;
    for (int i = 0; i < 4; ++i) {
        sd.team_list[static_cast<std::size_t>(i)] =
            std::make_unique<guy>(FAMILY_SOLDIER);
        guy& member = *sd.team_list[static_cast<std::size_t>(i)];
        member.name = std::string("F") + static_cast<char>('1' + i);
        member.teamnum = i == 3 ? 1 : 0;
        member.deployed = true;
        member.level = static_cast<short>(4 - i);
    }
    sd.team_size = 4;
    sd.scen_num = 1;
    return sd.save_with_error(slot) == SaveDataIoError::None;
}

} // namespace

// The host drive: the bands print through the shared formatters, the FILL
// wheel and the MAP UNITS box both LAND IN THE SAVE (the .gtl round-trip is
// the proof — a label that changed without a write would be a lie the next
// launch tells), and SPLIT FAIR snake-drafts the company across the seated
// teams.
TEST(PlatformHeadless, text_picker_lineup_cycles_a_knob_and_splits_fair)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_lineup_company("lineupd"));

    const std::string input =
        "7\n"        // main: load company -> the company list
        "1\n"        //   list: open company...
        "1\n"        //     #1 = lineupd -> team build
        "12\n"       // team build: LINEUP
        // B8: no value on either control is refused on any team, so one
        // press is one step of the shared wheel and nothing toasts.
        "1\n"        //   lineup: TEAM 1 FILL -> NONE steps to WEAK
        "2\n"        //   lineup: TEAM 1 MAP UNITS -> ON flips to OFF
        "10\n"       //   lineup: SPLIT FAIR (B6: FIGHTERS is gone, so the
                     //     strip starts right after the eight knob rows)
        "99\n"       //   lineup: out of range -> refused, page reprints
        "12\n"       //   lineup: back -> team build
        "8\n"        // team build: back -> main
        "6\n";       // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);

    // The bands: header (colour + POWER + seats) over the knob/census line.
    EXPECT_NE(std::string::npos, out.find("--- Lineup ---"))
        << out;
    EXPECT_NE(std::string::npos, out.find("TEAM 1 RED  POWER "))
        << "the band names the colour, the price and the seats:\n" << out;
    EXPECT_NE(std::string::npos,
              out.find("[FILL: NONE] [MAP UNITS: ON]  3 FIGHTERS"))
        << "the shared census formatter spells the fighter count:\n" << out;
    EXPECT_NE(std::string::npos, out.find("TEAM 3 BLUE  POWER --   NO SEAT"))
        << "an unoccupied team is honestly unpriced, and still says NO SEAT:\n"
        << out;
    EXPECT_NE(std::string::npos,
              out.find("[FILL: NONE] [MAP UNITS: ON]  NO FIGHTERS"))
        << out;
    EXPECT_EQ(std::string::npos, out.find("NO MAP UNITS"))
        << "B4: nothing censused the staged world here, and an absent census "
           "is not an empty map:\n" << out;
    // E1: there is no resolution left to disagree about. Every band renders
    // the STORED code, the stored code of a fresh company is 0, and 0 is
    // NONE — so this modes drive and the classic twin below now read the
    // same word on all four bands at rest. (Before amendment 4 this arm
    // read FAIR because a company naming "modes" over a mounted gladiator
    // could not stage a world to resolve against.)
    EXPECT_NE(std::string::npos, out.find("TEAM 2  FILL: NONE"))
        << "an untouched band's knob row reads the stored 0 as NONE:\n" << out;
    // Both presses answer with the SAME formatter the row label uses.
    EXPECT_NE(std::string::npos, out.find("FILL: WEAK"))
        << "E1: one click off the stored NONE reaches the wheel's next "
           "slot, WEAK:\n" << out;
    EXPECT_NE(std::string::npos, out.find("MAP UNITS: OFF"))
        << "B4: the box is a flip, and the label is the answer:\n" << out;
    EXPECT_EQ(std::string::npos, out.find("HAS PLAYERS"))
        << "B8: no wheel value is refused on any team any more:\n" << out;
    // B6: FIGHTERS is deleted, not hidden — MATCHUP moves a colour and the
    // DEPLOY row benches, so the page never offers a second door to them.
    EXPECT_EQ(std::string::npos, out.find("--- Fighters ---")) << out;
    EXPECT_NE(std::string::npos, out.find("Invalid selection."))
        << "the page refuses an out-of-range row and reprints:\n" << out;

    // M3 + §5: a text client is a ONE-SEAT machine (a company file always
    // loads with numplayers 1), and its seat picture is the launch's own —
    // so there is one seated team and split_company's single-seat rule makes
    // SPLIT FAIR an ALL TO 1. Only F4, parked on GREEN, moves.
    EXPECT_NE(std::string::npos, out.find("Moved 1 fighter.")) << out;

    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("lineupd"));
    EXPECT_EQ(og::sim::kFillWeak, reloaded.fill[0])
        << "the FILL cycle must reach the company file (NONE -> WEAK)";
    EXPECT_EQ(og::sim::kMapUnitsOff, reloaded.map_units[0])
        << "the MAP UNITS flip must reach the company file (ON -> OFF)";
    EXPECT_EQ(og::sim::kFillNone, reloaded.fill[1])
        << "only the cycled team moved";
    ASSERT_TRUE(reloaded.team_list[0] && reloaded.team_list[1] &&
                reloaded.team_list[2] && reloaded.team_list[3]);
    for (int slot = 0; slot < 4; ++slot) {
        EXPECT_EQ(0, reloaded.team_list[static_cast<std::size_t>(slot)]->teamnum)
            << "slot " << slot;
    }

    (void)remove_user_file("save/lineupd.gtl");
    og::data::set_active_company_slot("save0");
    // The company this drive loads names "modes", so the picker mounted that
    // campaign on the way in -- pinned here because it is the reason the
    // restore below exists.
    EXPECT_EQ(std::string("modes"), get_mounted_campaign())
        << "loading a modes company should have mounted modes";
    // Put the mount back the way this test found it, or every later test in
    // the binary inherits the wreckage -- the same rule
    // FreshFilesystemForIoInit states above. Still inside the
    // HeadlessSaveDirSandbox, which swaps <user>/save and not the campaigns
    // directory, so the remount here is safe.
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// The same two rows on a CLASSIC campaign. Amendment 3 C5 moved the match
// machinery into packs/core and gave a mode-less level its own stage step, so
// gladiator's levels no longer "decide the bots" on their own: the write
// lands in the company file here exactly as it does on modes, the row carries
// no mark, and nothing refuses. This test asserted the opposite until C5.
TEST(PlatformHeadless, text_picker_lineup_knob_cycles_on_a_classic_campaign)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "CLASSIC BAND";
        sd.current_campaign = "gladiator";
        sd.my_team = 0;
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "F1";
        sd.team_list[0]->teamnum = 0;
        sd.team_list[0]->deployed = true;
        sd.team_size = 1;
        sd.scen_num = 1;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("classicd"));
    }

    const std::string input =
        "7\n"   // main: load company -> the company list
        "1\n"   //   list: open company...
        "1\n"   //     #1 = classicd -> team build
        "12\n"  // team build: LINEUP
        "1\n"   //   lineup: TEAM 1 FILL -> NONE steps to WEAK
        "2\n"   //   lineup: TEAM 1 MAP UNITS -> ON flips to OFF
        "12\n"  //   lineup: back -> team build
        "8\n"   // team build: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_EQ(std::string::npos, out.find("MAP RULES"))
        << "C5: nothing on this page speaks for a classic exception:\n" << out;
    EXPECT_NE(std::string::npos, out.find("TEAM 1  FILL: NONE"))
        << "the row is the bare shared label now:\n" << out;
    // E1/E2: the per-team resolver is gone, so what a band authors no
    // longer changes the word at rest. Gladiator scen 1 ships elves onto
    // team 2 and nothing onto teams 3 and 4; all four read the stored 0,
    // and 0 is NONE. (Before amendment 4 team 2 read FAIR here off the
    // presence resolver while its unauthored neighbours read NONE.)
    EXPECT_NE(std::string::npos, out.find("TEAM 2  FILL: NONE"))
        << "an authored team no longer resolves itself a squad:\n" << out;
    EXPECT_NE(std::string::npos, out.find("TEAM 3  FILL: NONE"))
        << "and neither does an unauthored one:\n" << out;
    EXPECT_NE(std::string::npos, out.find("TEAM 4  FILL: NONE"))
        << "...nor its twin:\n" << out;
    EXPECT_NE(std::string::npos, out.find("FILL: WEAK"))
        << "the wheel steps on gladiator:\n" << out;
    EXPECT_NE(std::string::npos, out.find("MAP UNITS: OFF"))
        << "and so does the box:\n" << out;

    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("classicd"));
    EXPECT_EQ(og::sim::kFillWeak, reloaded.fill[0])
        << "the classic write reaches the .gtl like any other";
    EXPECT_EQ(og::sim::kMapUnitsOff, reloaded.map_units[0]);
    EXPECT_EQ(og::sim::kFillNone, reloaded.fill[1])
        << "only the cycled team moved";

    (void)remove_user_file("save/classicd.gtl");
    og::data::set_active_company_slot("save0");
}

// B4/F3: the text page censuses the map's own units off the world it stages
// (the same walk the SDL box state gates on), so a team the map ships no
// units for says NO MAP UNITS beside its census and REFUSES the toggle with
// that hint — the SDL box's dim and click belt, in the band's words. Before
// this the terminals fed no count at all: the hint was dead and the toggle
// wrote freely where the SDL screen refuses. Gladiator scen 1 ships elves
// onto team 2 and nothing onto team 4, so one drive covers both arms.
TEST(PlatformHeadless, text_picker_lineup_map_units_refuses_where_the_map_ships_none)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "CLASSIC BOX";
        sd.current_campaign = "gladiator";
        sd.my_team = 0;
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "F1";
        sd.team_list[0]->teamnum = 0;
        sd.team_list[0]->deployed = true;
        sd.team_size = 1;
        sd.scen_num = 1;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("classicb"));
    }

    const std::string input =
        "7\n"   // main: load company -> the company list
        "1\n"   //   list: open company...
        "1\n"   //     #1 = classicb -> team build
        "12\n"  // team build: LINEUP
        "8\n"   //   lineup: TEAM 4 MAP UNITS -> refused, NO MAP UNITS
        "4\n"   //   lineup: TEAM 2 MAP UNITS -> ON flips to OFF (the elves)
        "12\n"  //   lineup: back -> team build
        "8\n"   // team build: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    // The hint rides beside the census on the unauthored band. §3.8.4 moved
    // that census column onto format_match_preview, so the cell is now the
    // STAGED picture: a band the staged world fields nobody on reads EMPTY
    // where it used to read the band's own NO FIGHTERS. The hint's rule is
    // unchanged -- it still rides BESIDE the census, never instead of it.
    EXPECT_NE(std::string::npos,
              out.find("TEAM 4 YELLOW  POWER --   NO SEAT\n"
                       "  [FILL: NONE] [MAP UNITS: ON]  EMPTY  "
                       "NO MAP UNITS"))
        << "B4: a censused page says NO MAP UNITS where the map ships "
           "none:\n" << out;
    // ...and never on the elves' band, whose census is now the map's own
    // twelve -- the number the launch would field, not a fighter count the
    // page derived for itself.
    EXPECT_NE(std::string::npos,
              out.find("TEAM 2 GREEN  POWER --   NO SEAT\n"
                       "  [FILL: NONE] [MAP UNITS: ON]  12 MAP UNITS\n"))
        << "the authored team keeps a live box and a staged census:\n"
        << out;
    // ...and the census FOLLOWS the box: switching the elves off empties
    // the band in the preview, which is the whole point of reading the
    // staged report instead of the save.
    EXPECT_NE(std::string::npos,
              out.find("TEAM 2 GREEN  POWER --   NO SEAT\n"
                       "  [FILL: NONE] [MAP UNITS: OFF]  EMPTY  "
                       "NO MAP UNITS"))
        << "the preview must restage behind the knob:\n" << out;
    EXPECT_NE(std::string::npos, out.find("MAP UNITS: OFF"))
        << "the elves' box flips:\n" << out;

    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("classicb"));
    EXPECT_EQ(og::sim::kMapUnitsOn, reloaded.map_units[3])
        << "the refused toggle must not reach the company file";
    EXPECT_EQ(og::sim::kMapUnitsOff, reloaded.map_units[1])
        << "the authored team's toggle lands like any other";

    (void)remove_user_file("save/classicb.gtl");
    og::data::set_active_company_slot("save0");
}

// D1/D4: the wheel gets a FULL-CYCLE label pin on an AUTHORED band and on an
// UNAUTHORED one, through the real text picker, on the campaign the maintainer
// played. The two sequences are the same five words in the same order and
// differ only in where they START — which is the whole of D1: a band showing
// the DEFAULT enters the wheel at the slot of the word it is showing, so the
// first click moves the face by exactly one step. Gladiator scen 1 authors
// twelve elves onto team 2 (resolved FAIR) and nothing onto team 3 (resolved
// NONE), so one drive covers both bands.
//
// Six presses per band: five to walk the whole wheel back to where it started
// and a sixth to prove the wrap is a step and not a stop.
TEST(PlatformHeadless, text_picker_lineup_wheel_cycles_both_bands_fully)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "WHEEL BAND";
        sd.current_campaign = "gladiator";
        sd.my_team = 0;
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "F1";
        sd.team_list[0]->teamnum = 0;
        sd.team_list[0]->deployed = true;
        sd.team_size = 1;
        sd.scen_num = 1;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("wheeld"));
    }

    const std::string input =
        "7\n"   // main: load company -> the company list
        "1\n"   //   list: open company...
        "1\n"   //     #1 = wheeld -> team build
        "12\n"  // team build: LINEUP
        // Row 1 = TEAM 1 FILL. Team 0 carries the deployed fighter and the
        // map's own units; since E1 that buys it nothing at rest — it reads
        // the stored 0 like every other band and the wheel leaves from
        // NONE's slot.
        "1\n" "1\n" "1\n" "1\n" "1\n" "1\n"
        // Row 5 = TEAM 3 FILL. Gladiator authors nothing onto that team,
        // which is now the SAME starting slot: one wheel, one entry point.
        "5\n" "5\n" "5\n" "5\n" "5\n" "5\n"
        "12\n"  //   lineup: back -> team build
        "8\n"   // team build: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);

    // The client echoes the label it just wrote directly after the page
    // prompt (which carries no newline of its own), so the press-by-press
    // sequence is readable off the transcript exactly where the prompt ends.
    // The band lines ("  [FILL: ...]") and the row labels
    // ("  1. TEAM 1  FILL: ...") never follow that prompt text.
    static constexpr std::string_view kEcho = "(blank exits): FILL: ";
    std::vector<std::string> echoed;
    for (std::size_t at = out.find(kEcho); at != std::string::npos;
         at = out.find(kEcho, at + 1)) {
        const std::size_t start = at + kEcho.size() - std::strlen("FILL: ");
        const std::size_t end = out.find('\n', start);
        echoed.push_back(out.substr(
            start, end == std::string::npos ? std::string::npos : end - start));
    }

    const std::vector<std::string> expected = {
        // TEAM 1, entering at NONE (the word its band was showing).
        "FILL: WEAK", "FILL: FAIR", "FILL: STRONG", "FILL: BRUTAL",
        "FILL: NONE", "FILL: WEAK",
        // TEAM 3, entering at NONE too — E1 left one entry point, so the
        // two bands walk the identical five words in the identical order.
        "FILL: WEAK", "FILL: FAIR", "FILL: STRONG", "FILL: BRUTAL",
        "FILL: NONE", "FILL: WEAK",
    };
    EXPECT_EQ(expected, echoed)
        << "the wheel must walk NONE -> WEAK -> FAIR -> STRONG -> BRUTAL and "
           "wrap, from the slot the face reads:\n" << out;

    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("wheeld"));
    EXPECT_EQ(og::sim::kFillWeak, reloaded.fill[0])
        << "six steps from NONE's slot land on WEAK";
    EXPECT_EQ(og::sim::kFillWeak, reloaded.fill[2])
        << "six steps from NONE's slot land on WEAK";
    EXPECT_EQ(og::sim::kFillNone, reloaded.fill[1])
        << "the untouched bands keep the stored default";
    EXPECT_EQ(og::sim::kFillNone, reloaded.fill[3])
        << "the untouched bands keep the stored default";

    (void)remove_user_file("save/wheeld.gtl");
    og::data::set_active_company_slot("save0");
}

// The joiner projection of the same page: §2.3 hides the eight host knobs
// (they are the host's, and a joiner writing them would be a silent
// divergence) while the bands and every roster action stay.
TEST(PlatformHeadless, lineup_terminal_model_hides_the_knobs_from_a_joiner)
{
    using og::ui::TerminalLineupItem;

    // The classic half needs a real mount: since C5 the POWER cell is priced
    // by packs/core's default, so what is installed decides what the header
    // line says.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    SaveData save;
    save.reset();
    save.my_team = 0;
    save.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    save.team_list[0]->teamnum = 0;
    save.team_list[0]->deployed = true;
    save.team_size = 1;

    const std::vector<og::sim::LobbyPlayer> seats =
        og::ui::synthesize_local_lobby_players(save);

    og::ui::TerminalLineupInputs inputs;
    inputs.save = &save;
    inputs.players = seats;

    inputs.is_host = true;
    const og::ui::TerminalLineupModel host =
        og::ui::build_terminal_lineup_model(inputs);
    inputs.is_host = false;
    const og::ui::TerminalLineupModel joiner =
        og::ui::build_terminal_lineup_model(inputs);

    EXPECT_EQ(8u, host.lines.size())
        << "four bands of two lines each, whether or not a team is on";
    EXPECT_EQ(joiner.lines, host.lines)
        << "a joiner sees exactly the census the host sees";
    EXPECT_EQ(12u, host.items.size())
        << "eight knobs + the three SPLIT rows + Back (B6: no FIGHTERS)";
    EXPECT_EQ(4u, joiner.items.size())
        << "the eight host-only knob rows are gone, nothing else is";
    for (const TerminalLineupItem& item : joiner.items) {
        EXPECT_NE(TerminalLineupItem::Kind::Fill, item.kind);
        EXPECT_NE(TerminalLineupItem::Kind::MapUnits, item.kind);
    }
    // B6: the strip is BACK | SPLIT EVEN | SPLIT FAIR | UNITE and nothing
    // else — a FIGHTERS row here would be a second door to the two writes
    // MATCHUP and DEPLOY already own on every terminal client.
    EXPECT_EQ(TerminalLineupItem::Kind::SplitEven, joiner.items[0].kind);
    // §5 over one seated team is UNITE by arithmetic, and a terminal client
    // is single-seat by construction — so the two SPLIT rows keep their
    // ordinals and say what they will actually do.
    EXPECT_EQ("Split even  (one seat: same as Unite)", joiner.items[0].label);
    EXPECT_EQ("Split fair  (one seat: same as Unite)", joiner.items[1].label);
    EXPECT_EQ("Unite", joiner.items[2].label);
    EXPECT_EQ(TerminalLineupItem::Kind::Back, joiner.items.back().kind);
    EXPECT_EQ("Back", joiner.items.back().label);
    // The knob rows quote the shared label VERBATIM behind the team ordinal.
    // This save names no campaign, so it is CLASSIC — and since amendment 3
    // C5 that changes NOTHING about the row: the match machinery is the core
    // pack's now and runs on a mode-less level, so the label carries no mark
    // and the band censuses the fighters exactly as a versus campaign does.
    EXPECT_EQ("TEAM 1  FILL: NONE", host.items[0].label);
    EXPECT_EQ("TEAM 1  MAP UNITS: ON", host.items[1].label);
    EXPECT_EQ(std::string::npos, host.lines[1].find("MAP RULES"))
        << "C5 retired the classic census: " << host.lines[1];
    EXPECT_NE(std::string::npos, host.lines[1].find("FIGHTER"))
        << "a classic band counts its fighters like any other: "
        << host.lines[1];
    // Every stored FILL code reads as its word, and a value no wheel can
    // produce (a crafted joiner, a legacy .gtl) reads as NONE rather than
    // as a number — one shared formatter, one fallback, and since E1 that
    // fallback is the storage default itself.
    save.fill[0] = og::sim::kFillBrutal;
    save.fill[1] = 99;
    save.map_units[1] = og::sim::kMapUnitsOff;
    inputs.is_host = true;
    const og::ui::TerminalLineupModel named =
        og::ui::build_terminal_lineup_model(inputs);
    EXPECT_EQ("TEAM 1  FILL: BRUTAL", named.items[0].label);
    EXPECT_EQ("TEAM 2  FILL: NONE", named.items[2].label);
    EXPECT_EQ("TEAM 2  MAP UNITS: OFF", named.items[3].label);

    // ...and a VERSUS campaign reads the same, which is the whole point of
    // C5: one page, one meaning, whatever the campaign.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    save.current_campaign = "modes";
    save.fill[0] = og::sim::kFillNone;
    save.fill[1] = og::sim::kFillNone;
    save.map_units[1] = og::sim::kMapUnitsOn;
    const og::ui::TerminalLineupModel versus =
        og::ui::build_terminal_lineup_model(inputs);
    EXPECT_EQ(host.items[0].label, versus.items[0].label);
    EXPECT_EQ(host.items[1].label, versus.items[1].label);
    // EVERY line is identical word for word now, header included: the modes
    // book prices with the core lib's stat_power and gladiator prices with
    // packs/core's default, which IS that same function — so the last
    // campaign-shaped difference on this page closed with C5's engine half.
    EXPECT_EQ(host.lines, versus.lines);
    EXPECT_TRUE(versus.bands[0].power.has_value())
        << "a registered pricing book puts a number on the band: "
        << versus.lines[0];
    EXPECT_TRUE(host.bands[0].power.has_value())
        << "...and so does the shipped default, on a classic campaign: "
        << host.lines[0];
    EXPECT_EQ(host.bands[0].power, versus.bands[0].power)
        << "one metric, one currency (C5)";
    (void)unmount_campaign_package_with_error("modes");
    (void)mount_campaign_package_with_error("gladiator");
}

// C5: POWER is priced by a registered `lineup.power`, and the terminal band
// asks for it on EVERY campaign — there was never a versus gate in the
// pricing path, and after C5 there is none anywhere on the page. Three arms,
// which are the three answers the seam can give a classic save: the SHIPPED
// DEFAULT (packs/core's own registration, so gladiator prices itself now), a
// campaign book that OVERRIDES it, and — reachable only with the packs
// dropped — nothing at all, which honestly carries `--`.
TEST(PlatformHeadless, lineup_terminal_band_prices_a_classic_campaign)
{
    // The default lives in packs/core, so this test needs a real mount
    // rather than whatever the previous test left installed.
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    SaveData save;
    save.reset();
    save.my_team = 0;
    save.current_campaign = "gladiator";  // classic, and priced all the same
    save.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    save.team_list[0]->name = "F1";
    save.team_list[0]->teamnum = 0;
    save.team_list[0]->deployed = true;
    save.team_list[0]->level = 3;
    save.team_size = 1;

    const std::vector<og::sim::LobbyPlayer> seats =
        og::ui::synthesize_local_lobby_players(save);
    og::ui::TerminalLineupInputs inputs;
    inputs.save = &save;
    inputs.players = seats;

    // The shipped default alone — no campaign book anywhere: gladiator's
    // band carries a number, which is the whole of C5. The PRICE is the core
    // lib's stat_power over this fighter's derived stats and moves with the
    // family's balance, so what is pinned is that a number is there at all.
    {
        ScopedSyntheticCampaignPicker zone(
            R"LUA(og.log("a campaign with no lineup"))LUA");
        og::ui::lineup_power_cache_clear();
        const og::ui::TerminalLineupModel defaulted =
            og::ui::build_terminal_lineup_model(inputs);
        ASSERT_TRUE(defaulted.bands[0].power.has_value())
            << "packs/core prices a classic campaign: " << defaulted.lines[0];
        EXPECT_GT(*defaulted.bands[0].power, 0);
        EXPECT_EQ(std::string::npos, defaulted.lines[0].find("POWER --"))
            << defaulted.lines[0];
    }

    // Nothing registered anywhere — the packs dropped, not merely book-less.
    // This is the only shape that still reads `--`, and it is the shape a
    // pack-less install has.
    {
        ScopedSyntheticCampaignPicker zone(
            R"LUA(og.log("a campaign with no lineup"))LUA", true);
        og::ui::lineup_power_cache_clear();
        const og::ui::TerminalLineupModel unpriced =
            og::ui::build_terminal_lineup_model(inputs);
        EXPECT_FALSE(unpriced.bands[0].power.has_value())
            << "no pricing anywhere invents none: " << unpriced.lines[0];
        EXPECT_NE(std::string::npos, unpriced.lines[0].find("POWER --"))
            << unpriced.lines[0];
    }

    // A book: it OVERRIDES the shipped default, and the same classic band
    // carries the book's number, summed over the team's deployed fighters.
    {
        ScopedSyntheticCampaignPicker zone(R"LUA(
og.register_campaign_hooks({
  lineup = { power = function(row) return row.level * 100 end },
})
)LUA");
        og::ui::lineup_power_cache_clear();
        const og::ui::TerminalLineupModel priced =
            og::ui::build_terminal_lineup_model(inputs);
        ASSERT_TRUE(priced.bands[0].power.has_value())
            << "a classic campaign's roster is priced like any other";
        EXPECT_EQ(300, *priced.bands[0].power);
        EXPECT_NE(std::string::npos, priced.lines[0].find("POWER 300"))
            << priced.lines[0];
        EXPECT_FALSE(priced.bands[1].power.has_value())
            << "an empty team has nothing to sum";
    }
    og::ui::lineup_power_cache_clear();
}

// B4: the MAP UNITS hint speaks for a census that HAPPENED. An empty
// map_unit_counts span means nobody censused the staged world, which is a
// different fact from "the map ships no units on this team" — a terminal
// that printed NO MAP UNITS off the default zeros would tell all four teams
// the map is empty. Supply the census and the hint appears, per team,
// beside the fighter count rather than instead of it.
TEST(PlatformHeadless, lineup_terminal_map_units_hint_needs_a_real_census)
{
    SaveData save;
    save.reset();
    save.my_team = 0;
    save.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    save.team_list[0]->teamnum = 0;
    save.team_list[0]->deployed = true;
    save.team_size = 1;

    const std::vector<og::sim::LobbyPlayer> seats =
        og::ui::synthesize_local_lobby_players(save);
    og::ui::TerminalLineupInputs inputs;
    inputs.save = &save;
    inputs.players = seats;

    const og::ui::TerminalLineupModel uncensused =
        og::ui::build_terminal_lineup_model(inputs);
    for (const std::string& line : uncensused.lines) {
        EXPECT_EQ(std::string::npos, line.find("NO MAP UNITS"))
            << "no census, no claim: " << line;
    }
    for (const og::ui::LineupTeamBand& band : uncensused.bands)
        EXPECT_EQ(0, band.map_unit_count);

    const std::array<int, 4> counts = {7, 0, 0, 3};
    inputs.map_unit_counts = counts;
    const og::ui::TerminalLineupModel censused =
        og::ui::build_terminal_lineup_model(inputs);
    EXPECT_EQ(7, censused.bands[0].map_unit_count)
        << "the span reaches build_lineup_bands unchanged";
    EXPECT_EQ(3, censused.bands[3].map_unit_count);
    EXPECT_EQ(std::string::npos, censused.lines[1].find("NO MAP UNITS"))
        << "team 1 is shipped seven: " << censused.lines[1];
    EXPECT_NE(std::string::npos, censused.lines[3].find("NO MAP UNITS"))
        << "team 2 is shipped none: " << censused.lines[3];
    // Whatever is in the census cell, the hint rides BESIDE it — that is why
    // format_lineup_map_units_census is its own formatter and not a new Diag
    // inside format_lineup_census. Team 2 has no fighters and no map units,
    // so both halves are spoken.
    EXPECT_NE(std::string::npos, censused.lines[3].find("NO FIGHTERS"))
        << "the hint rides BESIDE the census, never instead of it: "
        << censused.lines[3];
    EXPECT_EQ(std::string::npos, censused.lines[7].find("NO MAP UNITS"))
        << "team 4 is shipped three: " << censused.lines[7];
}

// M3: a seat picture has ONE derivation. The SDL screens and the launch both
// read derive_local_gameplay_seat_teams (through synthesize_local_lobby_
// players): my_team first, then the deployed teams, PADDED and truncated to
// numplayers. The terminal bands and their SPLIT used the unpadded
// derive_local_seat_teams instead, so on this two-player company — every
// character on team 0, which is what a fresh save looks like — the terminals
// saw ONE seat where the SDL sees two, painted NO SEAT on TEAM 2, and turned
// every SPLIT into ALL TO 1 while the SDL dealt the company across the pair.
TEST(PlatformHeadless, terminal_seat_picture_matches_the_sdl_derivation)
{
    SaveData save;
    save.reset();
    save.save_name = "ONE SEAT";
    save.my_team = 0;
    save.numplayers = 2;
    save.allied_mode = 0;
    for (int i = 0; i < 4; ++i) {
        auto member = std::make_unique<guy>(FAMILY_SOLDIER);
        member->name = std::string("F") + static_cast<char>('1' + i);
        member->deployed = true;
        member->teamnum = 0;  // the fresh-save shape: everyone on one colour
        save.team_list[static_cast<std::size_t>(i)] = std::move(member);
    }
    save.team_size = 4;

    // The picture the SDL screens read.
    const std::vector<og::sim::LobbyPlayer> seats =
        og::ui::synthesize_local_lobby_players(save);
    ASSERT_EQ(2u, seats.size()) << "numplayers=2 means two seats";
    EXPECT_EQ(0, seats[0].team);
    EXPECT_EQ(1, seats[1].team) << "the second seat is padded onto a free team";

    og::ui::TerminalLineupInputs inputs;
    inputs.save = &save;
    inputs.players = seats;
    const og::ui::TerminalLineupModel model =
        og::ui::build_terminal_lineup_model(inputs);
    ASSERT_EQ(8u, model.lines.size());
    // The POWER cell is whatever pricing is installed — since C5 packs/core
    // ships a default, so a classic company is priced and the figure moves
    // with the mounted campaign. This test is about the SEAT picture, so it
    // pins the halves that FRAME the cell: the colour ahead of it and the
    // seat run behind it (NO SEAT would replace the latter).
    EXPECT_TRUE(model.lines[0].starts_with("TEAM 1 RED  POWER "))
        << model.lines[0];
    EXPECT_TRUE(model.lines[0].ends_with("   P1 ONE")) << model.lines[0];
    EXPECT_TRUE(model.lines[2].starts_with("TEAM 2 GREEN  POWER "))
        << model.lines[2];
    EXPECT_TRUE(model.lines[2].ends_with("   P2 ONE"))
        << "the padded seat must not read NO SEAT: " << model.lines[2];

    // ...and the SPLIT plans over the same pair, not over one team. These are
    // the exact moves LineupUi.split_even_and_unite_direct pins on the SDL
    // screen for the same roster: one derivation, one answer.
    std::vector<std::string> report;
    EXPECT_EQ(2, og::ui::terminal_apply_lineup_split(
                     save, og::ui::LineupSplit::Even, report));
    EXPECT_EQ(0, save.team_list[0]->teamnum);
    EXPECT_EQ(1, save.team_list[1]->teamnum);
    EXPECT_EQ(0, save.team_list[2]->teamnum);
    EXPECT_EQ(1, save.team_list[3]->teamnum);
}

// §5 + §2.2: a SPLIT is a bulk team assignment, so it obeys the campaign's
// own can_team rule — the same rule that gates one fighter row at a time.
// The terminal clients used to hardcode zone_can_team=true, which made the
// three SPLIT rows a way around a composition that had taken the team chip
// away. Both terminals now run this one helper.
TEST(PlatformHeadless, terminal_split_obeys_the_campaign_can_team_rule)
{
    const auto seed = [](SaveData& save) {
        save.reset();
        save.my_team = 0;
        save.numplayers = 2;
        save.allied_mode = 0;
        for (int i = 0; i < 4; ++i) {
            auto member = std::make_unique<guy>(FAMILY_SOLDIER);
            member->name = "S" + std::to_string(i);
            member->deployed = true;
            // Seats derive from the deployed teams: {0, 1}.
            member->teamnum = static_cast<short>(i < 2 ? 0 : 1);
            save.team_list[static_cast<std::size_t>(i)] = std::move(member);
        }
        save.team_size = 4;
    };

    // A composition that ALLOWS team changes: the split lands.
    {
        ScopedSyntheticCampaignPicker zone(R"LUA(
og.register_campaign_hooks({
  base_camp = function()
    return { widgets = { { kind = "roster", can_team = true } } }
  end,
})
)LUA");
        SaveData save;
        seed(save);
        std::vector<std::string> report;
        const int moved = og::ui::terminal_apply_lineup_split(
            save, og::ui::LineupSplit::AllToFirst, report);
        EXPECT_EQ(2, moved) << "the two team-1 fighters march to team 0";
        EXPECT_EQ("Moved 2 fighters.", report.front());
        for (int i = 0; i < 4; ++i) {
            EXPECT_EQ(0, save.team_list[static_cast<std::size_t>(i)]->teamnum)
                << "slot " << i;
        }
    }

    // The same company under a composition that CLEARS can_team: every slot
    // is locked, nothing moves, and the refusal is in words.
    {
        ScopedSyntheticCampaignPicker zone(R"LUA(
og.register_campaign_hooks({
  base_camp = function()
    return { widgets = { { kind = "roster", can_team = false } } }
  end,
})
)LUA");
        SaveData save;
        seed(save);
        const std::array<short, 4> before = {
            save.team_list[0]->teamnum, save.team_list[1]->teamnum,
            save.team_list[2]->teamnum, save.team_list[3]->teamnum};

        for (const og::ui::LineupSplit mode :
             {og::ui::LineupSplit::Even, og::ui::LineupSplit::Fair,
              og::ui::LineupSplit::AllToFirst}) {
            std::vector<std::string> report;
            const int moved =
                og::ui::terminal_apply_lineup_split(save, mode, report);
            EXPECT_EQ(0, moved) << "no bulk write past a cleared can_team";
            ASSERT_EQ(2u, report.size());
            EXPECT_EQ("Moved 0 fighters.", report[0]);
            EXPECT_EQ("4 fighters are locked and stayed put.", report[1]);
            for (int i = 0; i < 4; ++i) {
                EXPECT_EQ(before[static_cast<std::size_t>(i)],
                          save.team_list[static_cast<std::size_t>(i)]->teamnum)
                    << "slot " << i;
            }
        }
    }
}

// With no og.register_campaign_hooks anywhere the camp door refuses with the
// shared guard line — pinned verbatim here, exactly once. The DEFAULT
// composition is a full-capability roster, and both terminals already carry
// that on their own Team Build rows, so the door says so instead of opening
// a second copy of the roster.
TEST(PlatformHeadless, text_picker_camp_without_a_zone_prints_the_guard)
{
    restore_default_campaigns(); // order-independent: install the packages
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));

    const std::string input =
        "2\n"       // main: continue -> team build
        "7\n"       // team build: camp -> guard line, straight back
        "8\n"       // team build: back -> main
        "6\n";      // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);

    const std::string out = stdout_capture.restore();
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos,
              out.find("This campaign keeps no camp.\n"))
        << "a campaign that composed no camp must print the guard line";
    EXPECT_EQ(std::string::npos, out.find("Camp # "))
        << "the guard path must never open the camp prompt";
}

// ---------------------------------------------------------------------------
// #276 (docs/lineup-design.md Amendment 7): the text picker's GO on an
// arena at rest launches a MATCH. The company is a solo fighter on a versus
// campaign scenario with every knob at its stored default; the picker's
// team-build loop deals FILL: FAIR to the teams the map authors, and the
// staged launch (the one pipeline VIEW LEVEL previews with, #247) fields
// them. One scenario per mode family the probe found broken — CTF, TDM,
// Soccer, Basketball — because each map's other teams were start markers
// and nothing else, so the mode refused for want of a second team and the
// classic rules scored the empty field a win on its second tick.

namespace {

bool seed_arena_company(const std::string& slot, short scen_num)
{
    SaveData sd;
    sd.reset();
    sd.save_name = "ARENA SOLO";
    sd.current_campaign = "modes";
    sd.current_levels.clear();
    sd.current_levels["modes"] = scen_num;
    sd.scen_num = scen_num;
    sd.my_team = 0;
    sd.numplayers = 1;
    sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
    sd.team_list[0]->name = "Solo";
    sd.team_list[0]->teamnum = 0;
    sd.team_list[0]->deployed = true;
    sd.team_list[0]->upgrade_to_level(3, true);
    sd.team_size = 1;
    sd.fill = {};
    sd.map_units = {};
    return sd.save_with_error(slot) == SaveDataIoError::None;
}

// The live Living entities on one team in a protocol `state` line.
int state_livings_on_team(const std::string& state_line, int team)
{
    const std::size_t begin = state_line.find("\"entities\":[");
    if (begin == std::string::npos)
        return -1;
    const std::size_t end = state_line.find(']', begin);
    if (end == std::string::npos)
        return -1;
    const std::string entities = state_line.substr(begin, end - begin);
    const std::string team_key = "\"team\":" + std::to_string(team) + ",";
    int count = 0;
    std::size_t pos = 0;
    while ((pos = entities.find('{', pos)) != std::string::npos) {
        const std::size_t close = entities.find('}', pos);
        if (close == std::string::npos)
            break;
        const std::string entity = entities.substr(pos, close - pos);
        if (entity.find("\"order\":0,") != std::string::npos &&
            entity.find(team_key) != std::string::npos &&
            entity.find("\"dead\":false") != std::string::npos)
        {
            ++count;
        }
        pos = close + 1;
    }
    return count;
}

} // namespace

TEST(PlatformHeadless, text_picker_go_on_an_arena_at_rest_fields_the_match)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;

    struct Arena
    {
        short scen;
        int opponents;  // live opponents on GREEN at tick 3, pinned exactly
    };
    // The D34 headcount rule sizes a solo roster's opponent squad to the
    // roster headcount: one fighter, one opponent. The ball games are the
    // exception (#305): their match_knobs deals STRONG, not FAIR, and the
    // ball-game FILL wheel buys a BODY above FAIR -- so a solo game on THE
    // PITCH fields two bots with no knob touched, which is the whole point
    // of the shipped default.
    const Arena arenas[] = {
        {500, 1},  // CTF       -- dealt FAIR
        {300, 1},  // TDM       -- dealt FAIR
        {820, 2},  // Soccer    -- dealt STRONG: FAIR's body plus one
        {824, 2},  // Basketball-- dealt STRONG: FAIR's body plus one
    };
    for (const Arena& arena : arenas) {
        ASSERT_TRUE(seed_arena_company("arenad", arena.scen));
        std::string text;
        og::ui::TextPickerError error;
        {
            // The redirects live only around the drive: gtest's own failure
            // output goes to stdout too, and a silencer still standing at
            // the assertions below would eat it.
            StdinRedirect input(
                "7\n"       // main: load company -> the company list
                "1\n"       //   list: open company...
                "1\n"       //     #1 = arenad -> team build
                "6\n"       // team build: GO! -> the staged protocol session
                "tick 3\n"
                "state\n"
                "quit\n"
                "8\n"       // team build: back -> main
                "6\n");     // main: quit
            CoutRedirect json;
            StdoutSilencer menus;

            og::ui::TextPickerConfig config;
            config.campaign = "modes";
            config.team_families = {FAMILY_SOLDIER};
            config.seed = 42;
            og::ui::run_text_picker(config, &error);
            text = json.str();
        }
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code)
            << "scen " << arena.scen << ": " << error.detail;

        EXPECT_NE(std::string::npos,
                  text.find(std::format("\"status\":\"ready\",\"level\":{},",
                                        arena.scen)))
            << "scen " << arena.scen << " should launch";
        // The whole window runs: nothing latched a win on tick 2.
        EXPECT_NE(std::string::npos,
                  text.find("{\"tick\":3,\"level_done\":0,"
                            "\"game_ended\":false,"))
            << "scen " << arena.scen
            << ": an arena at rest must still be a live match on tick 3: "
            << text.substr(0, 400);
        std::string state_line;
        {
            std::size_t pos = text.find("\"cmd\":\"state\"");
            if (pos != std::string::npos) {
                const std::size_t start = text.rfind('\n', pos);
                const std::size_t stop = text.find('\n', pos);
                state_line = text.substr(
                    start == std::string::npos ? 0 : start + 1,
                    stop == std::string::npos ? std::string::npos
                                              : stop - start - 1);
            }
        }
        ASSERT_FALSE(state_line.empty())
            << "scen " << arena.scen << ": no state line";
        EXPECT_NE(std::string::npos,
                  state_line.find("\"mode\":{\"active\":true,"))
            << "scen " << arena.scen
            << ": the mode must activate -- two defined teams stand: "
            << state_line.substr(0, 300);
        EXPECT_EQ(1, state_livings_on_team(state_line, 0))
            << "scen " << arena.scen << ": the solo fighter on RED";
        EXPECT_EQ(arena.opponents, state_livings_on_team(state_line, 1))
            << "scen " << arena.scen
            << ": GREEN's dealt squad stands on the arena floor";
    }

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// --- #304: the SETUP wizard through the real text client -----------------
//
// The shared driver's every Outcome arm is reachable from a terminal, and
// this drive walks them in one sitting: the five steps and their banners,
// Next/Prev/Back, a level row's Unchanged AND Applied arms, a cycler
// forward and the same cycler's `N-` backward, the two pointer notices,
// GO's pointer notice and an unparsable row. The wizard is reached the one
// way a player can reach it — Team Build's Camp row (7), then the docket's
// SETUP row (1) — so this file's positional ledger lost its item-13 leg
// and gained the camp's.
TEST(PlatformHeadless, text_picker_setup_wizard_walks_every_step)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("setupw", 820));

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n"    // main: load company -> the company list
            "1\n"    //   list: open company...
            "1\n"    //     #1 = setupw -> team build
            "7\n"    // team build: Camp -> the one-row docket
            "1\n"    //   camp: the SETUP row -> "--- SETUP: GAME ---"
            // GAME is the games index: 7 game rows, then the RANDOM roll,
            // then Next, then Back. NEXT on GAME means "keep the arena that
            // is set" and lands on TEAMS (§2.2), so the ARENA step is
            // reached by PREV from there — exactly the pair this leg proves.
            "9\n"    // GAME: Next: TEAMS
            "4\n"    // TEAMS: Prev: ARENA
            "1\n"    // ARENA: THE PITCH is [CURRENT] -> Unchanged, NO advance
            "2\n"    // ARENA: THE MUDBOWL -> Applied -> advance to TEAMS
            "3\n"    // TEAMS: Next: RULES
            "2\n"    // RULES: TIME LIMIT forward
            "2-\n"   // RULES: `N-` is not an answer any more -- the wheels
                     //   are forward-only, so the driver's parse fails and
                     //   the invalid-row notice is all it gets
            "3\n"    // RULES: Next: MATCH
            "2\n"    // MATCH: GO -> the terminal pointer notice
            "1\n"    // MATCH: VIEW LEVEL -> the terminal pointer notice
            "99\n"   // MATCH: out of range -> the invalid-row notice
            "3\n"    // MATCH: Prev: RULES
            "1\n"    // RULES: SCORE (MAP -> 1) -- the LAST mutation of the
                     //   drive, so the company on disk below can only have
                     //   been written by this turn's autosave
            "0\n"    // wizard: back out -> the camp prompt
            "0\n"    // camp: back out -> team build
            "8\n"    // team build: back -> main
            "6\n");  // main: quit
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;

    // Every banner and every answer, IN ORDER: a set of substrings would
    // pass on a wizard that printed the right words in the wrong places.
    std::size_t at = 0;
    const auto expect_in_order = [&](const std::string& needle) {
        const std::size_t found = printed.find(needle, at);
        EXPECT_NE(std::string::npos, found)
            << "SETUP answer '" << needle << "' missing after offset " << at;
        if (found != std::string::npos)
            at = found + needle.size();
    };
    expect_in_order("--- SETUP: GAME ---");
    expect_in_order("SOCCER - 4 arenas");
    expect_in_order("RANDOM - any game, any arena");
    expect_in_order("Next: TEAMS");
    expect_in_order("--- SETUP: TEAMS ---");
    // The deal already ran at the top of this prompt, so the step reads the
    // campaign's word and the census that follows from it (#305). The team
    // LINES come first and the rows after them, which is the order asserted
    // here: a set of substrings would pass on a page that printed them the
    // other way round.
    // The seat cell names the seat's CONTROLLER wherever the client HAS
    // one (the curses wizard prints "P1 WASD", like SDL). This client
    // builds no InputHardwareState and says so itself — "Player-seat
    // assignments are unavailable in the text simulator" — so the shared
    // answer is empty here and the cell keeps the company abbreviation.
    // Reading bindings that do not exist was a null dereference, not a
    // label: this line is also the crash pin.
    expect_in_order("TEAM 1 RED  P1 ARE");
    expect_in_order("TEAM 2 GREEN  2 BOTS");
    expect_in_order("FILL: STRONG - weak to brutal");
    expect_in_order("Prev: ARENA");
    expect_in_order("--- SETUP: ARENA ---");
    expect_in_order("THE PITCH - 2 sides, 3 goals  [CURRENT]");
    expect_in_order(std::string(og::ui::kCampaignLevelUnchangedMessage));
    // ...and the refusal did NOT advance: the ARENA banner prints again.
    expect_in_order("--- SETUP: ARENA ---");
    expect_in_order("Level set to THE MUDBOWL.");
    expect_in_order("--- SETUP: TEAMS ---");
    expect_in_order("--- SETUP: RULES ---");
    // R2-3: RULES is the two match knobs and a pointer at the rest. The
    // said-lines went with the toasts (R2-1), so a turn's only answer is
    // the face the row redraws.
    expect_in_order("Respawns and the rest: the Base Camp DIFFICULTY.");
    expect_in_order("TIME LIMIT: MAP - map, 5 to 20 min");
    expect_in_order("TIME LIMIT: 5 MIN - map, 5 to 20 min");
    // ...and `2-` bought nothing but the invalid-row notice: the prompt
    // takes a plain number and the clock stays where the forward turn
    // left it.
    expect_in_order(std::string(og::ui::kSetupInvalidRowNotice));
    expect_in_order("TIME LIMIT: 5 MIN - map, 5 to 20 min");
    expect_in_order("--- SETUP: MATCH ---");
    expect_in_order("SOCCER: THE MUDBOWL");
    expect_in_order("ACTIVE - MATCHED BOTS (2) STRONG");
    // The MATCH page states the match and nothing else: under the team
    // lines, the one rules line with the RULES step's own two knobs, the
    // clock as the forward turn left it. The Base Camp DIFFICULTY door's
    // knobs, the Game Settings and CROSS CONTROL have no line here.
    expect_in_order("SCORE: MAP  TIME LIMIT: 5 MIN");
    {
        const std::size_t match_at = printed.find("--- SETUP: MATCH ---");
        ASSERT_NE(std::string::npos, match_at);
        const std::size_t after = printed.find("--- SETUP: RULES ---", match_at);
        ASSERT_NE(std::string::npos, after);
        const std::string match_page = printed.substr(match_at, after - match_at);
        for (const char* gone : {"DIFFICULTY:", "RESPAWNS", "PERMADEATH",
                                 "GENERATORS", "INFINITE GOLD", "NEW SPECIALS",
                                 "GAMEPLAY FIXES", "CROSS CONTROL"}) {
            EXPECT_EQ(std::string::npos, match_page.find(gone))
                << gone << " on the MATCH page:\n" << match_page;
        }
    }
    expect_in_order(std::string(og::ui::kSetupTerminalGoNotice));
    expect_in_order(std::string(og::ui::kSetupTerminalViewLevelNotice));
    expect_in_order(std::string(og::ui::kSetupInvalidRowNotice));
    expect_in_order("--- SETUP: RULES ---");
    // A turn carries no said-line, so the row's own redrawn face IS the
    // acknowledgement -- read back off the save, upper-cased by the session
    // (§2.5), never remembered from the press.
    expect_in_order("SCORE: 1 - map, 1, 3, 5, 10");

    // The ARENA row wrote through the client's own level tail, not a bare
    // scen_num poke: the session config moved with the save.
    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("setupw"));
    EXPECT_EQ(821, static_cast<int>(reloaded.scen_num))
        << "the ARENA row's Applied arm ran apply_level_tail";
    EXPECT_EQ(3600, static_cast<int>(reloaded.time_limit))
        << "`2-` is not an answer: the one FORWARD turn is the only thing "
           "that moved the clock, and a reverse grammar would have put it "
           "back on MAP";
    EXPECT_EQ(1, static_cast<int>(reloaded.ctf_capture_limit))
        << "the Turned arm's autosave tail put the last knob on disk";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// Round 4 (2026-09-22, PR #307): the wizard pages with a ROW, not with a
// column of side arrows, and the terminals project the SESSION's window —
// one window model for every surface, so the number a player types at a
// prompt names the row they are reading. CTF ships ten arenas plus the
// RANDOM ARENA row under one flavour line: eight slots, seven of them
// arenas and the eighth the pager row "MORE ARENAS - 1/2  >".
TEST(PlatformHeadless, text_picker_setup_wizard_pages_its_arenas_with_a_row)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("setuppage", 820));

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n"    // main: load company -> the company list
            "1\n"    //   list: open company...
            "1\n"    //     #1 = setuppage -> team build
            "7\n"    // team build: Camp -> the one-row docket
            "1\n"    //   camp: the SETUP row -> "--- SETUP: GAME ---"
            "2\n"    // GAME: CAPTURE THE FLAG -> its arena page, window 1
            "8\n"    // ARENA: the pager ROW -> window 2
            "5\n"    // ARENA: the pager ROW again -> wraps home to 1/2
            "0\n"    // wizard: back out -> the camp prompt
            "0\n"    // camp: back out -> team build
            "8\n"    // team build: back -> main
            "6\n");  // main: quit
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;

    std::size_t at = 0;
    const auto expect_in_order = [&](const std::string& needle) {
        const std::size_t found = printed.find(needle, at);
        EXPECT_NE(std::string::npos, found)
            << "SETUP answer '" << needle << "' missing after offset " << at;
        if (found != std::string::npos)
            at = found + needle.size();
    };
    // Window 1: seven arenas and then the pager row, numbered like any
    // other row, with the steppers after it.
    expect_in_order("--- SETUP: ARENA ---");
    expect_in_order("   8. MORE ARENAS - 1/2  >");
    expect_in_order("   9. Next: TEAMS");
    expect_in_order("  10. Prev: GAME");
    expect_in_order("  11. Back");
    // Window 2: the remaining three arenas, the roll, and the pager row
    // counting itself.
    expect_in_order("   4. RANDOM ARENA - any arena of this game");
    expect_in_order("   5. MORE ARENAS - 2/2  >");
    // ...and the row WRAPS: one more press comes home to window 1.
    expect_in_order("   8. MORE ARENAS - 1/2  >");

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// The Refused arm the happy path cannot reach: GO's row is DISABLED while
// a seat has nobody to drive, and the wizard answers with the row's own
// face -- the same words the strip GO pops (kDeployForEveryPlayerTitle).
// This is also the wizard's half of the M4 agreement.
TEST(PlatformHeadless, text_picker_setup_wizard_refuses_an_undeployed_go)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "BENCHED";
        sd.current_campaign = "modes";
        sd.current_levels.clear();
        sd.current_levels["modes"] = 820;
        sd.scen_num = 820;
        sd.my_team = 0;
        // The seat count is SESSION state -- the GTL file carries only the
        // legacy compatibility byte (save_data.cpp:357-361), so a text
        // company can never load two seats. The same predicate refuses the
        // other way round: one seat whose team has nobody DEPLOYED to
        // drive. available[team] is 0, so local_seats_deployed_for_go says
        // no exactly as it does for an unmanned second seat.
        sd.numplayers = 1;
        sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
        sd.team_list[0]->name = "Benched";
        sd.team_list[0]->teamnum = 0;
        sd.team_list[0]->deployed = false;
        sd.team_size = 1;
        sd.fill = {};
        sd.map_units = {};
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("gogate"));
    }

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
            "7\n" "1\n"  // team build: Camp -> the SETUP row -> GAME
            "9\n"    // GAME: Next: TEAMS
            "3\n"    // TEAMS: Next: RULES
            "3\n"    // RULES: Next: MATCH
            "2\n"    // MATCH: GO -> Disabled -> Refused
            "0\n" "0\n" "8\n" "6\n");
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;
    EXPECT_NE(std::string::npos,
              printed.find(std::string(og::ui::kSetupGoDeployFace)))
        << "the disabled GO row wears its refusal as its face";
    // The refusal is the WHOLE answer: the wizard never handed the pointer
    // notice out beside it.
    EXPECT_EQ(std::string::npos,
              printed.find(std::string(og::ui::kSetupTerminalGoNotice)))
        << "a refused GO must not also point at Team Build item 6";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// #305 end to end, through the wizard's own FILL wheel: the ball arenas
// deal STRONG, three forward presses lap the four-stop wheel round to FAIR
// and the match fields ONE bot, one press lands BRUTAL and the match fields
// THREE -- while the brawl arenas answer 1 at every word, because their
// FILL buys no body. The at-rest twin above pins the untouched default;
// this pins the knob, and the press counts are what a forward-only wheel
// costs.
TEST(PlatformHeadless, text_picker_go_on_an_arena_explicit_fill_walks_the_body_count)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;

    struct Walk
    {
        short scen;
        const char* wheel;    // the wizard rows that walk FILL off STRONG
        const char* word;     // the face the TEAMS row must then read
        int opponents;        // live opponents on GREEN at tick 3
    };
    // The deal is STRONG on 820/824 and FAIR on 300/500 (#305, SPEC
    // §3.8.7), so the same press count lands on different words per arena
    // -- the wheel is asserted by the FACE it writes, never by counting
    // presses. The wheel is WEAK -> FAIR -> STRONG -> BRUTAL and turns
    // forward only, so from STRONG three presses reach FAIR and one
    // reaches BRUTAL, and a four-press lap on 300/500 comes home to FAIR.
    // 300 and 500 author FOUR sides, so their TEAMS step leads with SIDES
    // and the FILL wheel is row 2 (a drive on row 1 would round-trip SIDES
    // and never touch FILL at all -- recon2/fill-bug.md §5).
    const Walk walks[] = {
        {820, "1\n1\n1\n",      "FILL: FAIR - weak to brutal",   1},
        {820, "1\n",            "FILL: BRUTAL - weak to brutal", 3},
        {824, "1\n1\n1\n",      "FILL: FAIR - weak to brutal",   1},
        {824, "1\n",            "FILL: BRUTAL - weak to brutal", 3},
        {300, "2\n2\n2\n2\n",   "FILL: FAIR - weak to brutal",   1},
        {500, "2\n2\n2\n2\n",   "FILL: FAIR - weak to brutal",   1},
    };
    for (const Walk& walk : walks) {
        ASSERT_TRUE(seed_arena_company("arenaw", walk.scen));
        std::string text;
        std::string menus;
        og::ui::TextPickerError error;
        {
            StdinRedirect input(
                std::string(
                    "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
                    "7\n" "1\n"  // team build: Camp -> the SETUP row -> GAME
                    "9\n")   // GAME: Next: TEAMS (keeps the arena that is set)
                + walk.wheel +   // TEAMS: the FILL wheel, one row, N / N-
                "0\n"    // wizard: back out -> the camp prompt
                "0\n"    // camp: back out -> team build
                "6\n"    // team build: GO! -> the staged protocol session
                "tick 3\n"
                "state\n"
                "quit\n"
                "8\n"    // team build: back -> main
                "6\n");  // main: quit
            CoutRedirect json;
            StdoutCapture capture;

            og::ui::TextPickerConfig config;
            config.campaign = "modes";
            config.team_families = {FAMILY_SOLDIER};
            config.seed = 42;
            og::ui::run_text_picker(config, &error);
            menus = capture.restore();
            text = json.str();
        }
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code)
            << "scen " << walk.scen << ": " << error.detail;
        EXPECT_NE(std::string::npos, menus.find(walk.word))
            << "scen " << walk.scen
            << ": the TEAMS row must read the word the wheel landed on";

        std::string state_line;
        {
            std::size_t pos = text.find("\"cmd\":\"state\"");
            if (pos != std::string::npos) {
                const std::size_t start = text.rfind('\n', pos);
                const std::size_t stop = text.find('\n', pos);
                state_line = text.substr(
                    start == std::string::npos ? 0 : start + 1,
                    stop == std::string::npos ? std::string::npos
                                              : stop - start - 1);
            }
        }
        ASSERT_FALSE(state_line.empty())
            << "scen " << walk.scen << ": no state line";
        EXPECT_EQ(1, state_livings_on_team(state_line, 0))
            << "scen " << walk.scen << ": the solo fighter on RED";
        EXPECT_EQ(walk.opponents, state_livings_on_team(state_line, 1))
            << "scen " << walk.scen << " at " << walk.word
            << ": the wheel the wizard turned is the squad on the floor";
    }

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// R2-2, the text half of the hole that let the FILL bug ship: ONE turn of
// the wizard's FILL wheel must move EVERY authored side of a four-side
// arena, and the NONE trap must close behind it.
//
// Leg 1 walks a fresh company onto FOURSQUARE (soccer, four sides) and
// turns FILL once: the dealt STRONG steps to BRUTAL on all four bands, and
// LINEUP -- which reads the stored codes, not the wizard's memory -- says
// so four times. Before fix B this walk left teams 3 and 4 stranded.
//
// Leg 2 is the trap: LINEUP wheels all four bands to NONE, so no opponent
// is ON and the wizard's SIDES face reads 1. One FILL turn there must
// light every AUTHORED opponent again (SIDES back to 4, the wheel entering
// at its head, WEAK) instead of the lowest one alone.
TEST(PlatformHeadless, text_picker_setup_fill_moves_every_side_on_a_four_side_arena)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("fourside", 820));

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
            // Leg 1: the camp's SETUP row, SOCCER, FOURSQUARE, one FILL turn
            "7\n" "1\n"  // team build: Camp -> the SETUP row -> GAME
            "5\n"         // GAME: SOCCER -> the ARENA page
            "3\n"         // ARENA: FOURSQUARE -> Applied -> TEAMS
            "2\n"         // TEAMS: FILL (row 2 -- SIDES is row 1 here)
            "0\n" "0\n"   // leave the wizard, leave the camp
            "12\n" "\n"   // LINEUP: read the four stored codes, blank exits
            // Leg 2: every band to NONE, then one FILL turn re-lights them
            "12\n"        // team build: LINEUP
            "1\n" "3\n" "5\n" "7\n"  //   the four FILL wheels: BRUTAL -> NONE
            "\n"          //   blank exits
            "7\n" "1\n"   // team build: Camp -> the SETUP row -> GAME
            "9\n"         // GAME: Next: TEAMS
            "2\n"         // TEAMS: one FILL turn
            "0\n" "0\n"
            "12\n" "\n"   // LINEUP: WEAK on all four
            "8\n" "6\n");
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;

    std::size_t at = 0;
    const auto expect_in_order = [&](const std::string& needle) {
        const std::size_t found = printed.find(needle, at);
        EXPECT_NE(std::string::npos, found)
            << "FILL answer '" << needle << "' missing after offset " << at
            << ":\n" << printed;
        if (found != std::string::npos)
            at = found + needle.size();
    };

    // Leg 1, before the turn: four authored sides, the arena's dealt word.
    expect_in_order("--- SETUP: TEAMS ---");
    expect_in_order("SIDES: 4 - 2, 3, 4");
    expect_in_order("FILL: STRONG - weak to brutal");
    // ...and after it, every band moved, bodies included.
    expect_in_order("--- SETUP: TEAMS ---");
    expect_in_order("TEAM 2 GREEN  3 BOTS");
    expect_in_order("TEAM 3 BLUE  3 BOTS");
    expect_in_order("TEAM 4 YELLOW  3 BOTS");
    expect_in_order("FILL: BRUTAL - weak to brutal");
    // LINEUP reads the STORED codes, which is where the bug was visible.
    expect_in_order("1. TEAM 1  FILL: BRUTAL");
    expect_in_order("3. TEAM 2  FILL: BRUTAL");
    expect_in_order("5. TEAM 3  FILL: BRUTAL");
    expect_in_order("7. TEAM 4  FILL: BRUTAL");

    // Leg 2: the NONE trap. No opponent on, so the arena reads one side.
    expect_in_order("--- SETUP: TEAMS ---");
    expect_in_order("SIDES: 1 - 2, 3, 4");
    expect_in_order("FILL: NONE - weak to brutal");
    // One turn lights every AUTHORED opponent again, at the wheel's head.
    expect_in_order("SIDES: 4 - 2, 3, 4");
    expect_in_order("FILL: WEAK - weak to brutal");
    expect_in_order("1. TEAM 1  FILL: WEAK");
    expect_in_order("3. TEAM 2  FILL: WEAK");
    expect_in_order("5. TEAM 3  FILL: WEAK");
    expect_in_order("7. TEAM 4  FILL: WEAK");

    // The disk is the last witness: the turn's autosave banked all four.
    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("fourside"));
    EXPECT_EQ((std::array<short, 4>{og::sim::kFillWeak, og::sim::kFillWeak,
                                    og::sim::kFillWeak, og::sim::kFillWeak}),
              reloaded.fill)
        << "one FILL turn on a four-side arena writes four bands";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// §3.8.4: the LINEUP page's census column is the SAME shared preview
// formatter the wizard's TEAMS line uses, over the SAME staged report from
// the SAME census call -- so a fresh ball arena reads the squad the deal
// bought (2 BOTS at STRONG) on both pages instead of a fighter count LINEUP
// derived for itself. Before this the column answered NO FIGHTERS there,
// which described no world anyone was about to play.
TEST(PlatformHeadless, text_picker_lineup_census_reads_the_staged_squad)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("lineupc", 820));

    std::string out;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
            "12\n"   // team build: LINEUP
            "\n"     //   lineup: blank exits
            "8\n" "6\n");
        CoutRedirect json;
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        out = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;
    EXPECT_NE(std::string::npos,
              out.find("  [FILL: STRONG] [MAP UNITS: ON]  2 BOTS"))
        << "the dealt squad is what the page previews (#305):\n" << out;
    EXPECT_EQ(std::string::npos, out.find("TEAM 2 GREEN  POWER --   NO SEAT\n"
                                          "  [FILL: STRONG] [MAP UNITS: ON]  "
                                          "NO FIGHTERS"))
        << "the retired self-derived census must not survive:\n" << out;

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// R2-3, the terminal half: the DIFFICULTY submenu is item 11 on EVERY
// campaign again. The seven rules the wizard's RULES step briefly held went
// back behind this one door, so on a versus campaign it opens instead of
// pointing anywhere.
TEST(PlatformHeadless, text_picker_difficulty_opens_on_a_versus_campaign)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("versusd", 820));

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
            "11\n"   // team build: DIFFICULTY on a versus campaign
            "8\n" "6\n");
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;
    EXPECT_NE(std::string::npos, printed.find("=== Difficulty ==="))
        << "item 11 must OPEN the DIFFICULTY submenu on a versus campaign";
    EXPECT_EQ(std::string::npos, printed.find("SETUP: RULES"))
        << "nothing points at the wizard for the rules any more";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// R2-D11, the whole terminal path to the wizard: the ONE door is the
// camp's SETUP row. Team Build carries no Setup item, so a player reaches
// the five steps exactly one way -- Camp (item 7), the docket's row 1 --
// and `0` walks back out onto the camp prompt, not past it. The GAME step's
// RANDOM row is the roll the retired docket row used to be: it answers a
// level through the shared Acted-level tail and advances like any other
// applied arena.
TEST(PlatformHeadless, text_picker_modes_camp_row_is_the_one_door)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(seed_arena_company("onedoor", 820));

    // The arenas this campaign ships, by the title the level tail speaks.
    std::vector<std::string> manifest;
    for (const int id : list_levels_v()) {
        manifest.push_back(og::data::load_scenario_title(
            ("scen" + std::to_string(id)).c_str()));
    }
    ASSERT_EQ(40u, manifest.size()) << "the campaign ships 40 arenas";

    std::string printed;
    og::ui::TextPickerError error;
    {
        StdinRedirect input(
            "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
            "7\n"    // team build: Camp -> the one-row docket
            "1\n"    //   camp: the SETUP row -> the wizard's GAME step
            "8\n"    // GAME: RANDOM - any game, any arena
            "0\n"    // wizard: back out -> the camp prompt again
            "0\n"    // camp: back out -> team build
            "8\n"    // team build: back -> main
            "6\n");  // main: quit
        StdoutCapture capture;

        og::ui::TextPickerConfig config;
        config.campaign = "modes";
        config.team_families = {FAMILY_SOLDIER};
        config.seed = 42;
        og::ui::run_text_picker(config, &error);
        printed = capture.restore();
    }
    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;

    std::size_t at = 0;
    const auto expect_in_order = [&](const std::string& needle) {
        const std::size_t found = printed.find(needle, at);
        EXPECT_NE(std::string::npos, found)
            << "one-door answer '" << needle << "' missing after offset "
            << at << ":\n" << printed;
        if (found != std::string::npos)
            at = found + needle.size();
    };
    // The camp is ONE docket row wide, and that row states the match.
    expect_in_order("   1. SETUP - ");
    expect_in_order("Camp # [1-1] (0 = back): ");
    expect_in_order("--- SETUP: GAME ---");
    expect_in_order("   8. RANDOM - any game, any arena");
    expect_in_order("Level set to ");
    std::string rolled;
    {
        const std::size_t stop = printed.find(".\n", at);
        ASSERT_NE(std::string::npos, stop);
        rolled = printed.substr(at, stop - at);
    }
    EXPECT_NE(manifest.end(),
              std::find(manifest.begin(), manifest.end(), rolled))
        << "the roll answered '" << rolled
        << "', which is no arena of this campaign";
    // ...and an applied level advances the wizard, roll or row alike.
    expect_in_order("--- SETUP: TEAMS ---");
    // `0` leaves the wizard onto the CAMP prompt, `0` again onto Team Build.
    expect_in_order("Camp # [1-1] (0 = back): ");
    expect_in_order("=== Team Build ===");

    // ...and never the pairing the camp was already set to: a roll that
    // deals the current arena is a button that changes nothing.
    EXPECT_NE(og::data::load_scenario_title("scen820"), rolled)
        << "the roll stepped past the arena the camp already carried";

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// R2-4, the SCENARIO door on a versus campaign: no progress vocabulary
// survives behind it. PROGRESS states the campaign and the arena and never
// a cleared count, and `Replay Level` refuses BEFORE its prompt -- through
// terminal_item_gate, the one gate both terminal clients consult, so no
// second predicate lives inside replay_level(). A classic campaign still
// prompts, which is the half that proves the gate is campaign-shaped and
// not a blanket retirement.
TEST(PlatformHeadless, text_picker_scenario_progress_and_replay_wear_no_cleared_on_versus)
{
    restore_default_campaigns();
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("modes"));

    std::string versus_printed;
    {
        HeadlessSaveDirSandbox sandbox;
        ASSERT_TRUE(seed_arena_company("noreplay", 821));
        {
            SaveData sd;
            ASSERT_EQ(SaveDataIoError::None, sd.load_with_error("noreplay"));
            sd.add_level_completed("modes", 821);
            ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("noreplay"));
        }
        og::ui::TextPickerError error;
        {
            StdinRedirect input(
                "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
                "10\n"  // team build: Scenario
                "5\n"   //   scenario: Progress
                "6\n"   //   scenario: Replay Level -> the gate refuses
                "7\n"   //   scenario: Back (read by the SUBMENU, which is
                         //     the proof the refusal consumed no prompt line)
                "8\n"   // team build: back -> main
                "6\n");
            StdoutCapture capture;
            og::ui::TextPickerConfig config;
            config.campaign = "modes";
            config.team_families = {FAMILY_SOLDIER};
            config.seed = 42;
            og::ui::run_text_picker(config, &error);
            versus_printed = capture.restore();
        }
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;
    }
    EXPECT_EQ(std::string::npos, versus_printed.find("CLEARED"))
        << "no progress vocabulary behind the versus SCENARIO door:\n"
        << versus_printed;
    EXPECT_EQ(std::string::npos, versus_printed.find("cleared of"))
        << versus_printed;
    EXPECT_NE(std::string::npos,
              versus_printed.find(
                  std::string(og::ui::kReplayVersusGuardMessage)))
        << "the replay row must refuse in words:\n" << versus_printed;
    EXPECT_EQ(std::string::npos,
              versus_printed.find("Replay level (must be cleared): "))
        << "...and refuse BEFORE the prompt:\n" << versus_printed;

    std::string classic_printed;
    {
        ASSERT_EQ(CampaignPackageIoError::None,
                  mount_campaign_package_with_error("gladiator"));
        HeadlessSaveDirSandbox sandbox;
        {
            SaveData sd;
            sd.reset();
            sd.save_name = "ROADS";
            sd.current_campaign = "gladiator";
            sd.team_list[0] = std::make_unique<guy>(FAMILY_SOLDIER);
            sd.team_list[0]->name = "Arthur";
            sd.team_list[0]->teamnum = 0;
            sd.team_list[0]->deployed = true;
            sd.team_size = 1;
            sd.scen_num = 1;
            ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("roads"));
        }
        og::ui::TextPickerError error;
        {
            StdinRedirect input(
                "7\n" "1\n" "1\n"  // main: load company -> #1 -> team build
                "10\n"  // team build: Scenario
                "6\n"   //   scenario: Replay Level -> the prompt
                "\n"    //   ...a blank line cancels it
                "7\n"   //   scenario: Back
                "8\n" "6\n");
            StdoutCapture capture;
            og::ui::TextPickerConfig config;
            config.team_families = {FAMILY_SOLDIER};
            og::ui::run_text_picker(config, &error);
            classic_printed = capture.restore();
        }
        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code) << error.detail;
    }
    EXPECT_NE(std::string::npos,
              classic_printed.find("Replay level (must be cleared): "))
        << "a classic campaign still replays its cleared roads:\n"
        << classic_printed;
    EXPECT_EQ(std::string::npos,
              classic_printed.find(
                  std::string(og::ui::kReplayVersusGuardMessage)))
        << classic_printed;

    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

namespace {

// Seeds a company slot with an explicit campaign id and display name. A
// company whose current_campaign names a package that is NOT installed saves
// fine and lists fine, but every load of it fails with CampaignLoadFailed —
// the shape a player hits after uninstalling a campaign they had a company in.
bool seed_headless_company_for_campaign(const std::string& slot,
                                        const std::string& name,
                                        const std::string& campaign,
                                        std::int64_t last_played)
{
    SaveData sd;
    sd.reset();
    sd.save_name = name;
    sd.current_campaign = campaign;
    sd.last_played_unix_s = last_played;
    return sd.save_with_error(slot) == SaveDataIoError::None;
}

// load_campaign UNMOUNTS before it discovers the package is missing, so any
// test that drives a failing load leaves the process with nothing mounted —
// which the next test would then blame on itself (and which lets a headless
// run rewrite the tracked cfg through the cwd fallback).
class RemountGladiatorGuard
{
public:
    ~RemountGladiatorGuard()
    {
        restore_default_campaigns();
        (void)mount_campaign_package_with_error("gladiator");
    }
};

// Opening a company repoints the process-wide active slot ([SAVE-R2]). The
// sandbox then deletes the file that slot names, so every test that drives an
// open puts the previous slot back before it leaves.
class ActiveCompanySlotGuard
{
public:
    ActiveCompanySlotGuard()
        : previous_(og::data::active_company_slot())
    {
    }

    ~ActiveCompanySlotGuard()
    {
        (void)og::data::set_active_company_slot(previous_);
    }

private:
    std::string previous_;
};

} // namespace

namespace {
// The base-camp "Team: ...\nGold: N" headers a text run printed, in order.
std::vector<std::string> text_base_camp_headers(const std::string& out)
{
    std::vector<std::string> headers;
    for (std::size_t at = out.find("\nTeam: "); at != std::string::npos;
         at = out.find("\nTeam: ", at + 1)) {
        const std::size_t gold = out.find("\nGold: ", at + 1);
        if (gold == std::string::npos)
            break;
        headers.push_back(
            out.substr(at + 1, out.find('\n', gold + 1) - at - 1));
    }
    return headers;
}

} // namespace

// Opening a company whose campaign package is gone must refuse in the file's
// own words and leave the terminal's slot authority where it was — a picker
// that kept the failed slot would autosave the NEXT base-camp mutation over a
// company it never loaded. The file itself is never touched by the refusal.
TEST(PlatformHeadless, text_picker_open_refuses_a_company_whose_campaign_is_gone)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    RemountGladiatorGuard remount;
    ActiveCompanySlotGuard slot_guard;
    // The unopenable company has a roster and a purse, so a half-open that
    // left it in memory would show on the base-camp header.
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "GHOST BAND";
        sd.current_campaign = "wp9nosuchcampaign";
        sd.last_played_unix_s = 7000;
        og::ui::ensure_team_populated(
            sd, std::vector<int>(4, FAMILY_SOLDIER), 0);
        ASSERT_EQ(4, sd.team_size);
        sd.m_totalcash[0] = 4321;
        sd.totalcash = 4321;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("wp9ghost"));
    }

    const std::string input =
        "2\n"   // main: continue -> base camp (the pre-open header)
        "8\n"   //   base camp: back -> main
        "7\n"   // main: load company -> the company list
        "1\n"   //   list: open company...
        "1\n"   //     #1 = wp9ghost -> load fails, the slot rolls back
        "4\n"   //   list: back -> main
        "2\n"   // main: continue -> base camp on the in-memory company
        "8\n"   //   base camp: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();

    EXPECT_EQ(og::ui::TextPickerErrorCode::LoadIoError, error.code);
    EXPECT_NE(std::string::npos,
              out.find("Load failed for 'wp9ghost' (campaign_load_failed).\n"))
        << out;
    EXPECT_EQ("text_quicksave", config.save_name)
        << "[SAVE-R2] a refused open must roll the slot authority back";
    EXPECT_EQ("text_quicksave", og::data::active_company_slot());
    EXPECT_TRUE(user_file_exists("save/wp9ghost.gtl"))
        << "a refused open must not delete the company it could not read";

    // The refused open must also leave the IN-MEMORY company alone:
    // load_with_error reads the whole GHOST BAND save before load_campaign
    // refuses it, so opening straight into the live save left GHOST BAND's
    // roster and purse under the text_quicksave slot, where CONTINUE showed
    // them and the next autosave would write them.
    const std::vector<std::string> headers = text_base_camp_headers(out);
    ASSERT_EQ(2u, headers.size())
        << "one base-camp header per CONTINUE:\n" << out;
    EXPECT_EQ(std::string::npos, headers[0].find("Gold: 4321"))
        << "the control: the pre-open company is not GHOST BAND";
    EXPECT_EQ(headers[0], headers[1])
        << "[SAVE-R2] a refused open must leave the in-memory company on "
           "the one that was open before";
}

// An empty save directory has no company list to show: the LOAD door says so
// in one line and backs straight out to the main menu, instead of printing an
// empty list header the player would then have to escape.
TEST(PlatformHeadless, text_picker_company_list_backs_out_of_an_empty_save_dir)
{
    restore_default_campaigns();
    const std::string previous_slot = og::data::active_company_slot();
    HeadlessSaveDirSandbox sandbox;
    ASSERT_TRUE(og::data::list_companies().empty());

    {
        const std::string input =
            "7\n"   // main: load company -> nothing to list
            "6\n";  // main: quit
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;

        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        const std::string out = stdout_capture.restore();

        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        EXPECT_NE(std::string::npos, out.find("No companies yet.\n")) << out;
        EXPECT_EQ(std::string::npos, out.find("--- Companies"))
            << "no list chrome may print above the empty-list line:\n" << out;
    }

    // The paired control: with one company seeded, the SAME door prints the
    // list chrome and the row instead.
    ASSERT_TRUE(seed_headless_company("wp9one", "SOLO BAND", 7100));
    {
        const std::string input =
            "7\n"   // main: load company -> one row
            "4\n"   //   list: back -> main
            "6\n";  // main: quit
        StdinRedirect stdin_redirect(input);
        CoutRedirect cout_redirect;
        StdoutCapture stdout_capture;

        og::ui::TextPickerConfig config;
        config.team_families = {FAMILY_SOLDIER};
        og::ui::TextPickerError error;
        og::ui::run_text_picker(config, &error);
        const std::string out = stdout_capture.restore();

        EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
        EXPECT_EQ(std::string::npos, out.find("No companies yet."));
        EXPECT_NE(std::string::npos, out.find("SOLO BAND")) << out;
    }
    (void)og::data::set_active_company_slot(previous_slot);
}

// §3.7 step 3 [SAVE-R3]: a rewind whose bytes will not reload must roll the
// slot file back to the state it replaced and say why. The player keeps the
// company they had, the pre-restore snapshot survives, and the terminal slot
// authority never follows a rewind that did not happen.
TEST(PlatformHeadless, text_picker_failed_backup_restore_rolls_back_and_keeps_the_slot)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    RemountGladiatorGuard remount;
    ActiveCompanySlotGuard slot_guard;
    // Snapshot seq 1 holds a company whose campaign package is missing: its
    // header reads fine (so the row is not marked damaged and the restore
    // runs), but step 3's reload cannot load the campaign.
    ASSERT_TRUE(seed_headless_company_for_campaign(
        "wp9res", "GHOST BAND", "wp9nosuchcampaign", 7200));
    ASSERT_TRUE(og::data::backup_company_now("wp9res"));
    // The live state is a good gladiator company with a roster and a purse.
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "GOOD BAND";
        sd.current_campaign = "gladiator";
        sd.last_played_unix_s = 7300;
        og::ui::ensure_team_populated(
            sd, std::vector<int>(4, FAMILY_SOLDIER), 0);
        ASSERT_EQ(4, sd.team_size);
        sd.m_totalcash[0] = 4321;
        sd.totalcash = 4321;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("wp9res"));
    }

    const std::string input =
        "2\n"   // main: continue -> base camp (the pre-restore header)
        "8\n"   //   base camp: back -> main
        "7\n"   // main: load company -> the company list
        "2\n"   //   list: backups...
        "1\n"   //     #1 = wp9res (the only company)
        "1\n"   //     backups: restore...
        "1\n"   //       #1 = seq 1 (the ghost snapshot)...
        "y\n"   //       explicit yes -> restore runs and fails at reload
        "3\n"   //     backups: back -> the company list
        "4\n"   //   list: back -> main
        "2\n"   // main: continue -> base camp on the in-memory company
        "8\n"   //   base camp: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();

    EXPECT_NE(std::string::npos, out.find("Restore failed (")) << out;
    EXPECT_EQ(std::string::npos, out.find("Restored backup 1"))
        << "a failed rewind must never claim it landed:\n" << out;
    EXPECT_EQ("text_quicksave", config.save_name)
        << "[SAVE-R2] the slot authority must not follow a failed rewind";

    const std::optional<og::data::CompanyInfo> header =
        og::data::read_company_header("wp9res");
    ASSERT_TRUE(header && header->valid);
    EXPECT_EQ("GOOD BAND", header->display_name)
        << "step 3 must roll the slot file back to the state it replaced";
    // Step 1's pre-restore snapshot of GOOD BAND joins the ghost snapshot.
    EXPECT_EQ(2u, og::data::list_company_backups("wp9res").size());

    // BUG-REST-MEM: step 3's rollback reloads GOOD BAND into the save it is
    // handed. CONTINUE enters base camp on the IN-MEMORY company, so the
    // header it prints after the failed rewind must be the one it printed
    // before (this client's own company), never GOOD BAND's roster and
    // purse under the text_quicksave slot.
    const std::vector<std::string> headers = text_base_camp_headers(out);
    ASSERT_EQ(2u, headers.size())
        << "one base-camp header per CONTINUE:\n" << out;
    EXPECT_EQ(std::string::npos, headers[0].find("Gold: 4321"))
        << "the control: the pre-restore company is not GOOD BAND";
    EXPECT_EQ(headers[0], headers[1])
        << "[SAVE-R2] a failed restore must leave the in-memory company on "
           "the one that was open before";
}

// BUG-CLOUD-MEM (text twin): a cloud DOWNLOAD whose company installs but
// cannot be OPENED (its campaign is not installed) keeps the terminal slot
// AND the in-memory company on the one that was open. load_with_error reads
// the whole save before load_campaign fails, so opening straight into the
// live save left the downloaded roster in memory under the previous slot,
// where CONTINUE then showed it. The paired control is
// text_picker_cloud_download_confirms_installs_and_opens, where the same
// DOWNLOAD opens the company and repoints the slot.
TEST(PlatformHeadless, text_picker_cloud_download_of_an_unopenable_company_keeps_the_company)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    RemountGladiatorGuard remount;
    ActiveCompanySlotGuard slot_guard;
    cfg.data.erase("cloud");

    // The company the cloud holds: a roster and a purse, on a campaign this
    // machine does not have. Real writer bytes, staged through a scratch
    // slot, so install_company_bytes accepts them.
    std::string remote_bytes;
    {
        SaveData sd;
        sd.reset();
        sd.save_name = "ORPHAN BAND";
        sd.current_campaign = "wp9nosuchcampaign";
        sd.last_played_unix_s = 9350;
        og::ui::ensure_team_populated(
            sd, std::vector<int>(4, FAMILY_SOLDIER), 0);
        ASSERT_EQ(4, sd.team_size);
        sd.m_totalcash[0] = 4321;
        sd.totalcash = 4321;
        ASSERT_EQ(SaveDataIoError::None, sd.save_with_error("hlorphst"));
        std::ifstream in(std::filesystem::path(get_user_path()) / "save" /
                             "hlorphst.gtl",
                         std::ios::binary);
        remote_bytes.assign((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    }
    ASSERT_FALSE(remote_bytes.empty());
    ASSERT_TRUE(remove_user_file("save/hlorphst.gtl"));
    ASSERT_FALSE(user_file_exists("save/hlorphan.gtl"));

    const std::vector<std::uint8_t> remote_raw(remote_bytes.begin(),
                                               remote_bytes.end());
    const std::string get_body =
        std::string(
            R"({"revision":7,"uploaded_at":1754200000000,"slot":"hlorphan",)"
            R"("save_name":"ORPHAN BAND","scen_num":1,"last_played":9350,)"
            R"("data_hex":")") +
        og::ui::cloud::hex_encode(remote_raw) + R"("})";

    struct BridgeRestore {
        PlatformBridge saved;
        ~BridgeRestore() { set_platform_bridge(saved); }
    } bridge_restore{platform_bridge()};
    PlatformBridge faked = bridge_restore.saved;
    faked.cloud_http_get = [&](const std::string&) {
        og::ui::cloud::CloudHttpResult result;
        result.status = 200;
        result.body = get_body;
        return result;
    };
    faked.cloud_http_post = [](const std::string&, const std::string&) {
        og::ui::cloud::CloudHttpResult result;
        result.status = 500;
        return result;
    };
    set_platform_bridge(faked);

    const std::string input =
        "2\n"                      // main: continue -> base camp (header 1)
        "8\n"                      //   base camp: back -> main
        "8\n"                      // main: cloud -> CLOUD submenu
        "1\n"                      // cloud: passphrase
        "correct horse battery\n"
        "3\n"                      // cloud: download (new slot: no confirm)
        "4\n"                      // cloud: back -> main
        "2\n"                      // main: continue -> base camp (header 2)
        "8\n"                      //   base camp: back -> main
        "6\n";                     // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();
    cfg.data.erase("cloud");

    EXPECT_NE(std::string::npos, out.find("Load failed for 'hlorphan'"))
        << "the open attempt was made on the downloaded slot:\n" << out;
    EXPECT_NE(std::string::npos, out.find("'wp9nosuchcampaign' is not"))
        << "D16: the notice names the campaign to install:\n" << out;
    EXPECT_TRUE(user_file_exists("save/hlorphan.gtl"))
        << "the install itself landed";
    EXPECT_EQ("text_quicksave", config.save_name)
        << "[SAVE-R2] an unopenable download must leave the slot alone";

    const std::vector<std::string> headers = text_base_camp_headers(out);
    ASSERT_EQ(2u, headers.size())
        << "one base-camp header per CONTINUE:\n" << out;
    EXPECT_EQ(std::string::npos, headers[0].find("Gold: 4321"))
        << "the control: the pre-download company is not ORPHAN BAND";
    EXPECT_EQ(headers[0], headers[1])
        << "[SAVE-R2] an unopenable download must leave the in-memory "
           "company on the one that was open before";
}

namespace {

// Seeds a company with `members` roster slots and an exact purse.
bool seed_headless_company_with_team(const std::string& slot,
                                     const std::string& name, int members,
                                     std::uint32_t cash, std::int64_t last_played)
{
    SaveData sd;
    sd.reset();
    sd.save_name = name;
    sd.current_campaign = "gladiator";
    sd.last_played_unix_s = last_played;
    og::ui::ensure_team_populated(
        sd, std::vector<int>(static_cast<std::size_t>(members), FAMILY_SOLDIER),
        0);
    if (sd.team_size != members)
        return false;
    sd.m_totalcash[0] = cash;
    sd.totalcash = cash;
    return sd.save_with_error(slot) == SaveDataIoError::None;
}

// The first "Cost: N  |  Gold: G" pair the hire screen printed.
bool first_hire_quote(const std::string& out, long& cost, long& gold)
{
    const std::size_t at = out.find("Cost: ");
    if (at == std::string::npos)
        return false;
    return std::sscanf(out.c_str() + at, "Cost: %ld  |  Gold: %ld", &cost,
                       &gold) == 2;
}

} // namespace

// The HIRE row has to refuse for the two reasons a player actually meets, in
// different words: a roster already at the 24-slot cap, and a purse that
// cannot cover the recruit. Between them sits the accepted hire that proves
// the row works at all — it lands, and it debits exactly the quoted cost once.
TEST(PlatformHeadless, text_picker_hire_refuses_a_full_team_and_an_empty_purse)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    RemountGladiatorGuard remount;
    ActiveCompanySlotGuard slot_guard;
    ASSERT_TRUE(seed_headless_company_with_team("wp9broke", "BROKE BAND", 1, 0u,
                                                7300));
    ASSERT_TRUE(seed_headless_company_with_team("wp9full", "FULL BAND", 23,
                                                100000u, 7400));

    // Rows (most-recent-first): 1 = wp9full, 2 = wp9broke.
    const std::string input =
        "7\n"   // main: load company -> the company list
        "1\n"   //   list: open company...
        "1\n"   //     #1 = wp9full (23 of 24) -> team build
        "3\n"   // base camp: hire
        "h\n"   //   hire the 24th -> "Team is now full." and the row returns
        "3\n"   // base camp: hire again -> refused at the cap
        "4\n"   // base camp: deploy prompt
        "\n"    //   a blank row number backs out, changing nothing
        "8\n"   // team build: back -> main
        "7\n"   // main: load company
        "1\n"   //   list: open company...
        "2\n"   //     #2 = wp9broke (1 member, 0 gold) -> team build
        "3\n"   // base camp: hire
        "h\n"   //   no gold: refused, the screen reprints
        "b\n"   //   back out of hire
        "8\n"   // team build: back -> main
        "6\n";  // main: quit

    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;

    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    const std::string out = stdout_capture.restore();

    EXPECT_EQ(og::ui::TextPickerErrorCode::None, error.code);
    EXPECT_NE(std::string::npos, out.find("Team is now full.\n")) << out;
    EXPECT_NE(std::string::npos,
              out.find("Team is already at max size (24).\n")) << out;
    EXPECT_NE(std::string::npos,
              out.find("Can't hire (not enough gold or team full).\n")) << out;

    // The accepted hire landed once and cost exactly what it quoted.
    long cost = 0;
    long gold = 0;
    ASSERT_TRUE(first_hire_quote(out, cost, gold)) << out;
    EXPECT_EQ(100000L, gold) << "the hire screen quotes the live purse";
    SaveData reloaded;
    ASSERT_EQ(SaveDataIoError::None, reloaded.load_with_error("wp9full"));
    EXPECT_EQ(24, reloaded.team_size);
    EXPECT_EQ(static_cast<std::uint32_t>(100000L - cost), reloaded.m_totalcash[0])
        << "\u00a73.8 autosave must persist exactly one debit of the quoted cost";
    // The blank deploy row is a back-out, not a toggle: every member of the
    // roster keeps the deploy flag it had.
    for (int i = 0; i < reloaded.team_size; ++i) {
        ASSERT_NE(reloaded.team_list[static_cast<std::size_t>(i)], nullptr);
        EXPECT_TRUE(reloaded.team_list[static_cast<std::size_t>(i)]->deployed)
            << "row " << i << " must not have been benched by a blank line";
    }

    // The broke company kept its single member and its empty purse.
    SaveData broke;
    ASSERT_EQ(SaveDataIoError::None, broke.load_with_error("wp9broke"));
    EXPECT_EQ(1, broke.team_size);
    EXPECT_EQ(0u, broke.m_totalcash[0]);
}

// --- cov97 WP-TERM: text-client refusals, cancels and tails ---------------

namespace {

// Captures fd-level stderr (std::fprintf(stderr, ...)) for one call.
class StderrCapture {
public:
    StderrCapture()
        : saved_(dup(STDERR_FILENO))
        , file_(std::tmpfile())
    {
        if (saved_ >= 0 && file_ != nullptr)
            dup2(fileno(file_), STDERR_FILENO);
    }

    ~StderrCapture()
    {
        (void)restore();
        if (file_ != nullptr)
            std::fclose(file_);
    }

    std::string restore()
    {
        std::fflush(stderr);
        if (saved_ >= 0) {
            dup2(saved_, STDERR_FILENO);
            close(saved_);
            saved_ = -1;
        }
        if (file_ == nullptr)
            return {};
        std::string text;
        std::rewind(file_);
        char buffer[4096];
        std::size_t bytes = 0;
        while ((bytes = std::fread(buffer, 1, sizeof(buffer), file_)) > 0)
            text.append(buffer, bytes);
        return text;
    }

private:
    int saved_;
    std::FILE* file_;
};

// The lineup company (F4 parked on team 1) through LINEUP row `row`, then
// back out; returns the reloaded company's four team numbers.
std::vector<short> text_lineup_row_teams(const std::string& slot,
                                         const std::string& row,
                                         std::string& out)
{
    const std::string input =
        "7\n"        // main: load company -> the company list
        "1\n"        //   list: open company...
        "1\n"        //     #1 = the lineup company -> team build
        "12\n"       // team build: LINEUP
        + row + "\n"  //   lineup: the row under test
        "12\n"       //   lineup: back -> team build
        "8\n"        // team build: back -> main
        "6\n";       // main: quit
    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;
    og::ui::TextPickerConfig config;
    config.team_families = {FAMILY_SOLDIER};
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    out = stdout_capture.restore();

    std::vector<short> teams;
    SaveData reloaded;
    if (reloaded.load_with_error(slot) != SaveDataIoError::None)
        return teams;
    for (int i = 0; i < 4; ++i) {
        const auto& member = reloaded.team_list[static_cast<std::size_t>(i)];
        teams.push_back(member ? member->teamnum : short{-1});
    }
    return teams;
}

} // namespace

// SPLIT EVEN and UNITE both land on the text client. A company file loads
// with ONE seat, so either row gathers the whole company onto that seat's
// team: F4, parked on team 1, is the one fighter that moves, and the move
// reaches the company file. (Even and Fair deal identically on one seat --
// split_company's single-seat rule -- so the row is pinned by its effect.)
TEST(PlatformHeadless, text_picker_lineup_split_even_and_unite_gather_the_seat)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    RemountGladiatorGuard remount;
    ActiveCompanySlotGuard slot_guard;

    const std::vector<short> parked = {0, 0, 0, 1};
    {
        ASSERT_TRUE(seed_lineup_company("lineupe"));
        std::string out;
        EXPECT_EQ(std::vector<short>({0, 0, 0, 0}),
                  text_lineup_row_teams("lineupe", "9", out))
            << "SPLIT EVEN (row 9) deals F4 onto the one seat:\n" << out;
        EXPECT_NE(std::string::npos, out.find("Moved 1 fighter.")) << out;
        (void)remove_user_file("save/lineupe.gtl");
    }
    {
        ASSERT_TRUE(seed_lineup_company("lineupu"));
        std::string out;
        EXPECT_EQ(std::vector<short>({0, 0, 0, 0}),
                  text_lineup_row_teams("lineupu", "11", out))
            << "UNITE (row 11) gathers F4 onto the first team:\n" << out;
        EXPECT_NE(std::string::npos, out.find("Moved 1 fighter.")) << out;
        (void)remove_user_file("save/lineupu.gtl");
    }
    {
        // Control: backing straight out moves nobody.
        ASSERT_TRUE(seed_lineup_company("lineupc"));
        std::string out;
        EXPECT_EQ(parked, text_lineup_row_teams("lineupc", "99", out))
            << "an out-of-range row is refused and moves nobody:\n" << out;
        (void)remove_user_file("save/lineupc.gtl");
    }
}

// A camp that retired training (can_train = false) or hiring
// (can_hire = false) refuses the text client's TRAIN and HIRE rows in the
// camp's own words, before any screen opens. Control: the same rows open
// their screens on a camp that says nothing.
TEST(PlatformHeadless, text_picker_train_and_hire_obey_the_camps_closed_doors)
{
    restore_default_campaigns();
    const int train = static_cast<int>(og::ui::PickerMenuCommand::TrainTeam);
    const int hire = static_cast<int>(og::ui::PickerMenuCommand::HireTroops);
    std::string out;
    int team_size = -1;

    ASSERT_EQ(0, og::ui::text_picker_testing_run_team_command(train, "b\n", out,
                                                              team_size));
    EXPECT_NE(std::string::npos, out.find("--- Train: ")) << out;
    ASSERT_EQ(0, og::ui::text_picker_testing_run_team_command(hire, "b\n", out,
                                                              team_size));
    EXPECT_NE(std::string::npos, out.find("--- Hire: ")) << out;

    ScopedSyntheticCampaignPicker picker(R"LUA(og.register_campaign_hooks({
  base_camp = function()
    return { widgets = { { kind = "roster",
      can_train = false, can_hire = false } } }
  end,
}))LUA");
    ASSERT_EQ(0, og::ui::text_picker_testing_run_team_command(train, "b\n", out,
                                                              team_size));
    EXPECT_EQ(std::string(og::ui::kCampaignRosterTrainClosedMessage) + "\n",
              out);
    ASSERT_EQ(0, og::ui::text_picker_testing_run_team_command(hire, "b\n", out,
                                                              team_size));
    EXPECT_EQ(std::string(og::ui::kCampaignRosterHireClosedMessage) + "\n",
              out);
    EXPECT_EQ(1, team_size) << "a refused hire hires nobody";
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
}

// The camp's replay row runs the text set-level tail with the replay arm:
// on a CLEARED level the tail arms the excursion (cursor onto the level,
// origin remembered) instead of the plain write.
TEST(PlatformHeadless, text_picker_camp_replay_row_arms_a_cleared_level)
{
    restore_default_campaigns();
    RemountGladiatorGuard remount;
    // Mount BEFORE registering the synthetic book: a mount that actually
    // changes the package rebuilds the pack-script registry and would drop
    // it (the helper's own mount is then a no-op), whatever ran before.
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    ScopedSyntheticCampaignPicker picker(R"LUA(og.register_campaign_hooks({
  base_camp = function()
    return { widgets = {
      { kind = "actions", entries = {
          { id = "1", label = "THE FIRST ROAD", kind = "level", level = 1, replay = true },
        } },
      { kind = "roster" },
    } }
  end,
}))LUA");
    short scen = 0;
    short replay_level = 0;
    short replay_origin = 0;
    ASSERT_EQ(0, og::ui::text_picker_testing_camp_level_row(
                     true, scen, replay_level, replay_origin));
    EXPECT_EQ(1, scen) << "the arm moves the cursor onto the level";
    EXPECT_EQ(1, replay_level) << "a cleared replay row ARMS";
    EXPECT_EQ(3, replay_origin) << "the arm remembers where the player left";
}

namespace {

// The cloud submenu driven over a faked bridge; returns the stdout.
std::string text_cloud_drive(const std::string& input,
                             og::ui::TextPickerConfig& config)
{
    StdinRedirect stdin_redirect(input);
    CoutRedirect cout_redirect;
    StdoutCapture stdout_capture;
    og::ui::TextPickerError error;
    og::ui::run_text_picker(config, &error);
    return stdout_capture.restore();
}

struct CloudBridgeRestore {
    PlatformBridge saved;
    ~CloudBridgeRestore() { set_platform_bridge(saved); }
};

// Stages the download fixture of text_picker_cloud_download_confirms_
// installs_and_opens: a cloud copy of CLOUD BAND for slot hlcloudl, and the
// different LOCAL BAND already in that slot. Returns the GET body.
std::string stage_cloud_download_fixture()
{
    if (!seed_headless_company("hlcloudr", "CLOUD BAND", 7000))
        return {};
    std::string remote_bytes;
    {
        std::ifstream in(std::filesystem::path(get_user_path()) / "save" /
                             "hlcloudr.gtl",
                         std::ios::binary);
        remote_bytes.assign((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    }
    if (remote_bytes.empty() || !remove_user_file("save/hlcloudr.gtl"))
        return {};
    if (!seed_headless_company("hlcloudl", "LOCAL BAND", 6000))
        return {};
    const std::vector<std::uint8_t> remote_raw(remote_bytes.begin(),
                                               remote_bytes.end());
    return std::string(
               R"({"revision":5,"uploaded_at":1754200000000,"slot":"hlcloudl",)"
               R"("save_name":"CLOUD BAND","scen_num":1,"last_played":7000,)"
               R"("data_hex":")") +
           og::ui::cloud::hex_encode(remote_raw) + R"("})";
}

} // namespace

// The download's NO-first overwrite confirm: an explicit 'n' and an input
// that ends at the confirm are both a No -- the local company survives and
// the terminal says the download was cancelled.
TEST(PlatformHeadless, text_picker_cloud_download_no_or_eof_cancels)
{
    restore_default_campaigns();
    for (const char* confirm : {"n\n", ""}) {
        HeadlessSaveDirSandbox sandbox;
        cfg.data.erase("cloud");
        const std::string get_body = stage_cloud_download_fixture();
        ASSERT_FALSE(get_body.empty());

        CloudBridgeRestore bridge_restore{platform_bridge()};
        PlatformBridge faked = bridge_restore.saved;
        faked.cloud_http_get = [&](const std::string&) {
            og::ui::cloud::CloudHttpResult result;
            result.status = 200;
            result.body = get_body;
            return result;
        };
        faked.cloud_http_post = [](const std::string&, const std::string&) {
            og::ui::cloud::CloudHttpResult result;
            result.status = 500;
            return result;
        };
        set_platform_bridge(faked);

        og::ui::TextPickerConfig config;
        const std::string out = text_cloud_drive(
            std::string("8\n"                      // main: cloud
                        "1\n"                      // cloud: passphrase
                        "correct horse battery\n"
                        "3\n") +                   // cloud: download
                confirm,
            config);

        EXPECT_NE(std::string::npos, out.find("OVERWRITE COMPANY?"))
            << "the confirm must have been asked:\n" << out;
        EXPECT_NE(std::string::npos, out.find("Download cancelled.\n"))
            << "confirm='" << confirm << "':\n" << out;
        EXPECT_EQ(std::string::npos, out.find("Downloaded 'CLOUD BAND'."))
            << out;
        EXPECT_EQ("LOCAL BAND", og::data::read_company_header("hlcloudl")
                                    .value_or(og::data::CompanyInfo{})
                                    .display_name)
            << "a cancelled download leaves the local company alone";
        cfg.data.erase("cloud");
    }
}

// The upload's NO-first overwrite confirm on a 409: 'n' posts nothing more
// and the terminal says the upload was cancelled (the flow's silent
// return, printed by the caller).
TEST(PlatformHeadless, text_picker_cloud_upload_no_cancels_after_a_conflict)
{
    restore_default_campaigns();
    HeadlessSaveDirSandbox sandbox;
    ActiveCompanySlotGuard slot_guard;
    cfg.data.erase("cloud");
    ASSERT_TRUE(seed_headless_company("hlcloudu", "UPLOAD BAND", 6000));

    int posts = 0;
    CloudBridgeRestore bridge_restore{platform_bridge()};
    PlatformBridge faked = bridge_restore.saved;
    faked.cloud_http_get = [](const std::string&) {
        og::ui::cloud::CloudHttpResult result;
        result.status = 500;
        return result;
    };
    faked.cloud_http_post = [&posts](const std::string&, const std::string&) {
        ++posts;
        og::ui::cloud::CloudHttpResult result;
        result.status = 409;
        result.body =
            R"({"revision":9,"uploaded_at":1754200000000,"slot":"hlcloudu",)"
            R"("save_name":"OTHER BAND","scen_num":2,"last_played":5000})";
        return result;
    };
    set_platform_bridge(faked);

    og::ui::TextPickerConfig config;
    const std::string out = text_cloud_drive(
        "7\n"                      // main: load company -> the company list
        "1\n"                      //   list: open company...
        "1\n"                      //     #1 = hlcloudu -> team build
        "8\n"                      // team build: back -> main
        "8\n"                      // main: cloud
        "1\n"                      // cloud: passphrase
        "correct horse battery\n"
        "2\n"                      // cloud: upload -> 409 -> confirm
        "n\n"                      //   NO
        "4\n"                      // cloud: back
        "6\n",                     // main: quit
        config);

    EXPECT_NE(std::string::npos, out.find("OVERWRITE CLOUD SAVE?")) << out;
    EXPECT_NE(std::string::npos, out.find("Upload cancelled.\n")) << out;
    EXPECT_EQ(1, posts) << "a declined overwrite sends no second post";
    cfg.data.erase("cloud");
}

// A staged text session that cannot mount its campaign refuses up front:
// exit 1 and the mount failure on stderr -- it never goes on to stage
// (and so never reports a level-load failure for a campaign it never had).
TEST(PlatformHeadless, text_staged_session_refuses_a_campaign_it_cannot_mount)
{
    restore_default_campaigns();
    RemountGladiatorGuard remount;
    SaveData save;
    save.reset();
    save.current_campaign = "org.example.no-such-campaign";
    save.scen_num = 1;
    og::ui::TextStagedProtocolArgs args;
    args.session_save = &save;
    args.campaign = "org.example.no-such-campaign";

    StderrCapture capture;
    const int rc = og::ui::run_text_staged_protocol_session(args);
    const std::string err = capture.restore();

    EXPECT_EQ(1, rc);
    EXPECT_NE(std::string::npos,
              err.find("Failed to mount campaign "
                       "org.example.no-such-campaign\n"))
        << err;
    EXPECT_EQ(std::string::npos, err.find("Failed to load level")) << err;
}

// #207: the text client's GO on an armed replay excursion resolves it when
// the game returns — the save's cursor goes back to the origin, the arm is
// cleared, and the session's level follows the cursor home. The arm comes
// from the camp's replay row on a cleared level (the product tail).
TEST(PlatformHeadless, text_picker_run_game_resolves_an_armed_replay)
{
    restore_default_campaigns();
    RemountGladiatorGuard remount;
    // Mount BEFORE registering the synthetic book: a mount that actually
    // changes the package rebuilds the pack-script registry and would drop
    // it (the helper's own mount is then a no-op), whatever ran before.
    ASSERT_EQ(CampaignPackageIoError::None,
              mount_campaign_package_with_error("gladiator"));
    ScopedSyntheticCampaignPicker picker(R"LUA(og.register_campaign_hooks({
  base_camp = function()
    return { widgets = {
      { kind = "actions", entries = {
          { id = "1", label = "THE FIRST ROAD", kind = "level", level = 1, replay = true },
        } },
      { kind = "roster" },
    } }
  end,
}))LUA");
    int level_after = 0;
    short scen_after = 0;
    short replay_level_after = 0;
    int level_armed = 0;
    ASSERT_EQ(0, og::ui::text_picker_testing_run_game_resolves_replay_arm(
                     level_after, scen_after, replay_level_after, level_armed));
    ASSERT_EQ(1, level_armed) << "the arm put the session on the replay level";
    EXPECT_EQ(3, scen_after) << "the cursor returns to the origin";
    EXPECT_EQ(0, replay_level_after) << "and the arm is cleared";
    EXPECT_EQ(3, level_after)
        << "the session level follows the restored cursor home";
}
