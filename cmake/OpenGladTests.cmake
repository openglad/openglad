# --------------------------------------------------------------------------
# Test executables, groups and CTest registrations.
# Included from the if(BUILD_TESTING) block inside if(NOT EMSCRIPTEN) in the
# top-level CMakeLists.txt, so it runs at that scope and sees every component
# target.
# --------------------------------------------------------------------------

find_package(GTest REQUIRED)

# Unit groups use the production gameplay archive with test-only observers.
target_compile_definitions(og_gameplay PRIVATE OPENGLAD_TEST_SUPPORT)

add_library(og_test_support STATIC
    ${CMAKE_SOURCE_DIR}/tests/support/script_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/company_clock_observers.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/game_client_observers.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/game_context_observers.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/game_world_observers.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/sim_random_observers.cpp
    ${CMAKE_SOURCE_DIR}/tests/coverage_internal/walker_observers.cpp
)
configure_openglad_library(og_test_support)
target_compile_definitions(og_test_support PRIVATE TESTING)

set(ALL_INTEGRATION_TEST_SOURCES
    ${CMAKE_SOURCE_DIR}/tests/integration/test_trace_buffer.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_company_litter_guard.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_startup.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_combat_math.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_loader_and_walker.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_palette.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_util.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_game_loop.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_sem_traces.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_special_scenes.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_play.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_timed_effects_mirror.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_pause_menu.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_save_load.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_game_launch.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_progress.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_back_to_mainmenu.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_new_game.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_hire_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_train_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_save_load_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_player_hud_zoom.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_options_menu.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_capture.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_networking_menu.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_networking_uxshots.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_layout.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_help.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_load_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_mission_sdl.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_replay.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_snapshot_size_benchmark.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_difficulty.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_frame_wait.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_guy.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_go_no_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_fairy_death.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_overpowered_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_filesystem.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smoother.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_primitives.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_effects_prims.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_render_effects.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_decor_render.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stair_overlay.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_campaign_and_level_picker.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_campaign_sprite_uaf.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_intro_smoke.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_dirty_tracking_safety.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_sai2x_scaler.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_canvas_scale.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_helpers.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_chain_and_door.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_weapon_interactions.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_game_context.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_guy_calcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_network_client.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_local_transport_shadow_budget.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_frame_pacing_jitter.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_navigation.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_screen_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_living_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_guy_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_combat.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_specials.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_soldier.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_elf.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_druid.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_ghost_orc.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_cleric.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_thief.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gameplay_fixes_special_busy.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_commands.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_right_walk_direct_walk.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_hit_response_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_hit_response_teleport.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_draw.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_draw.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_living_combat.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gloader_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_screen_extended.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_resize.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_redraw.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_camera_view.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_data_ops.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_data_error_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_png_conversion.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_aseprite_round_trip.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smooth_ops.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smooth_more_branches.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smooth_matrix.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_radar_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_treasure_eat.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_weap_behavior.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_act.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_text_render.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_text_input_and_width.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_death.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_fade.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_extra.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gparser_funcs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_movement.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_yaml.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_physfs_zip.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_save_data_versions.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_company_io.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_editor_smoke.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_editor_issue12_wall_crash.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_zlib.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_libzip.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_lifecycle.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_accessible_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_input_smoke.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_timed_dialog.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_costs.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_buffers.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_pixel_ops.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_video_modes_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_editor_interactions.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_help_parsing.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_zip_unzip.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_new_file_fixture.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_glad_hud.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_editor_helpers.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_help_smoke.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_keybinds.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_direction_grace.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_latch.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_pathing.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_yaml_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_physfs_ops.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_zlib_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_input_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_input_prefs_and_redraw.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_menu_nav.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_yaml_document.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_yaml_api_builder.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_physfs_unicode.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_physfs_byteorder.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_joystick.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_zlib_api_edges.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_external_physfs_api_edges.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_uncovered.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_ownership_fixture.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_state_machine.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_editor_prompt_block.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_data_load_versions.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_more_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_core_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_more_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_text_input_ex_value.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_detail_menu_driven.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_view_team_list.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_effect_death_more.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_input_event_dispatch.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_results_screen_branches.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_results_screen_internal_helper.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_results_screen_full_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_picker_dialogs_real.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_data.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_behaviors.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_entity_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_io_platform_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_data_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_mass_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_model.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_runtime_coverage_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_sim_input_handler.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smooth_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_runner.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/state_dump.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/fact_predicate.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_bootstrap.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/scenario_runtime.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_test_main.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/golden_evaluation_helper.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/golden_compare.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_golden_compare.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_parity_scenarios.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_parity_coverage_gate.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_scenario_spawn_room.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_fact_predicate.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_state_dump_symbols.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/test_switch_guard_tripwire.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_ctf_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_campaign_zone_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_match_setup_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_lineup_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_mode_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_tower_run.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_pins.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_menu_engine.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_company_list.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_cloud_ui.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_uxshots_probe.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_seat_chip.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_fade_ownership.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_new_game_campaign.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_display_x11.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_belt_persistence.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_abilities_flow.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_changelog_flow.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_rgba_png.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_keymap_screen.cpp
)

# The ctest defaults every group entry starts from: the launcher cwd,
# the 180 s group budget, the group label and the sanitizer environment.
function(og_set_group_test_defaults TEST_NAME LABEL)
    set_tests_properties(${TEST_NAME} PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        TIMEOUT 180
        LABELS "${LABEL}"
    )
    if(OG_SANITIZER_TEST_ENVIRONMENT)
        set_tests_properties(${TEST_NAME} PROPERTIES ENVIRONMENT
            "${OG_SANITIZER_TEST_ENVIRONMENT}"
        )
    endif()
endfunction()

# NO_DEFAULT_TEST builds the binary but registers no ctest entry for it: the
# caller adds its own entries (og_test_display_x11 runs once per X topology;
# og_add_filtered_test slices one binary into several entries).
function(og_add_test_group NAME)
    cmake_parse_arguments(ARG "NO_DEFAULT_TEST" "" "FILES" ${ARGN})

    set(selected)
    foreach(src IN LISTS ALL_INTEGRATION_TEST_SOURCES)
        cmake_path(GET src FILENAME fname)
        if(fname IN_LIST ARG_FILES)
            list(APPEND selected "${src}")
        endif()
    endforeach()

    add_executable(${NAME}
        ${CMAKE_SOURCE_DIR}/tests/integration/integration_main.cpp
        ${selected}
    )
    configure_openglad_library(${NAME})
    configure_openglad_sdl_target(${NAME})
    target_compile_definitions(${NAME} PRIVATE TESTING)
    target_include_directories(${NAME} PRIVATE
        ${CMAKE_SOURCE_DIR}/tests
    )
    target_link_libraries(${NAME} PRIVATE og_test_support og_game_test GTest::gtest)
    configure_openglad_runtime_target(${NAME})
    add_runtime_assets_dependency(${NAME})

    if(ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${NAME} PRIVATE -O0)
        target_compile_definitions(${NAME} PRIVATE ENABLE_COVERAGE)
    endif()

    set_property(TARGET ${NAME} PROPERTY OG_TEST_GROUP_LABEL integration)
    if(ARG_NO_DEFAULT_TEST)
        return()
    endif()
    add_test(NAME ${NAME} COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tests/fixtures/run_isolated.py
        ${CMAKE_SOURCE_DIR} $<TARGET_FILE:${NAME}>)
    og_set_group_test_defaults(${NAME} integration)
endfunction()

function(og_add_unit_group NAME)
    cmake_parse_arguments(ARG "NO_DEFAULT_TEST" "" "FILES" ${ARGN})

    add_executable(${NAME}
        ${CMAKE_SOURCE_DIR}/tests/unit/unit_main.cpp
        # unit_main's registry census dumps every installed family around
        # every test, so the dump belongs to every unit group, not just
        # og_unit_data.
        ${CMAKE_SOURCE_DIR}/tests/unit/family_registry_dump.cpp
        ${ARG_FILES}
    )
    configure_openglad_library(${NAME})
    configure_openglad_sdl_target(${NAME})
    target_compile_definitions(${NAME} PRIVATE TESTING)
    target_include_directories(${NAME} PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(${NAME} PRIVATE og_test_support og_game GTest::gtest)
    configure_openglad_runtime_target(${NAME})
    add_runtime_assets_dependency(${NAME})

    if(ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${NAME} PRIVATE -O0)
        target_compile_definitions(${NAME} PRIVATE ENABLE_COVERAGE)
    endif()

    set_property(TARGET ${NAME} PROPERTY OG_TEST_GROUP_LABEL unit)
    if(ARG_NO_DEFAULT_TEST)
        return()
    endif()
    add_test(NAME ${NAME} COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tests/fixtures/run_isolated.py
        ${CMAKE_SOURCE_DIR} $<TARGET_FILE:${NAME}>)
    og_set_group_test_defaults(${NAME} unit)
endfunction()

# One gtest binary, several ctest entries, each running a --gtest_filter slice
# of it: no extra link, and a slice that runs alone gets its own budget and can
# be scheduled (and sharded) on its own. The binary is registered with
# NO_DEFAULT_TEST and every slice, the "rest" one included, goes through here,
# so the slices carry the defaults the group would have given the binary.
#
# A slice whose filter matches nothing would otherwise pass green having run
# nothing (gtest exits 0 on an empty selection; a renamed suite would do it
# silently), so "0 tests passed" is a failure.
#
# Lane properties (TIMEOUT, PROCESSORS, RUN_SERIAL, locks, DEPENDS) set later
# in this file must name the slices through their OG_*_TESTS list, never the
# binary's name alone, or the other slices stay on the 180 s group default.
function(og_add_filtered_test NAME BIN FILTER)
    get_target_property(label ${BIN} OG_TEST_GROUP_LABEL)
    if(NOT label)
        message(FATAL_ERROR
            "og_add_filtered_test(${NAME}): ${BIN} is not an og_add_*_group binary")
    endif()
    cmake_parse_arguments(ARG "DIRECT" "" "" ${ARGN})
    if(ARG_DIRECT)
        add_test(NAME ${NAME} COMMAND $<TARGET_FILE:${BIN}> "--gtest_filter=${FILTER}")
    else()
        add_test(NAME ${NAME} COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/tests/fixtures/run_isolated.py
            ${CMAKE_SOURCE_DIR} $<TARGET_FILE:${BIN}> "--gtest_filter=${FILTER}")
    endif()
    og_set_group_test_defaults(${NAME} ${label})
    set_tests_properties(${NAME} PROPERTIES
        FAIL_REGULAR_EXPRESSION "\\[  PASSED  \\] 0 tests"
    )
endfunction()

# GoogleTest partitions runnable cases by stable index. Keep one compiled
# binary and its original filter; every case belongs to exactly one entry.
# The base CTest ID remains slice zero. Deliberate cross-test cleanup pairs
# must be excluded here and registered together as an unsharded entry.
function(og_add_sharded_group_tests NAME BIN COUNT FILTER OUT_VAR)
    if(NOT COUNT MATCHES "^[1-9][0-9]*$" OR COUNT LESS 2)
        message(FATAL_ERROR "Invalid GoogleTest shard count for ${BIN}: ${COUNT}")
    endif()
    math(EXPR last "${COUNT} - 1")
    set(entries)
    foreach(index RANGE 0 ${last})
        if(index EQUAL 0)
            set(name ${NAME})
        else()
            set(name ${NAME}_part_${index})
        endif()
        og_add_filtered_test(${name} ${BIN} "${FILTER}" ${ARGN})
        set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT
            "GTEST_TOTAL_SHARDS=${COUNT}"
            "GTEST_SHARD_INDEX=${index}"
            "GTEST_FAIL_IF_NO_TEST_SELECTED=1")
        list(APPEND entries ${name})
    endforeach()
    set(${OUT_VAR} ${entries} PARENT_SCOPE)
endfunction()

# The integration build needs every game TU under TESTING, but it does not need
# them in one 100+ MiB archive.  Keep the same source union while exposing the
# real component boundaries to compile-cache workers.  The component archives
# deliberately have no dependencies on one another: a TU only needs headers to
# compile, and the aggregate link group resolves the game's historical static
# library cycles at the final executable link.
function(og_add_testing_component TARGET)
    add_library(${TARGET} STATIC ${ARGN})
    configure_openglad_library(${TARGET})
    configure_openglad_sdl_target(${TARGET})
    target_compile_definitions(${TARGET} PRIVATE TESTING)
    # Preserve the monolithic og_game_test compile environment.  In
    # particular, gameplay sources include vendored Lua headers, resource
    # sources include the IO package headers, and native transport sources
    # include IXWebSocket headers.
    target_link_libraries(${TARGET} PRIVATE ${OG_IO_EXTERNAL_LIBS} og_runtime_deps)
    if(NOT EMSCRIPTEN)
        target_link_libraries(${TARGET} PRIVATE og_ext_ixwebsocket)
    endif()
endfunction()

og_add_testing_component(og_core_test ${OG_CORE_SOURCES})
og_add_testing_component(og_gameplay_test ${OG_GAMEPLAY_COMPONENT_SOURCES})
og_add_testing_component(og_resources_test ${OG_RESOURCES_COMPONENT_SOURCES})
og_add_testing_component(og_interface_test ${OG_INTERFACE_COMPONENT_SOURCES})
if(OG_NETWORK_SOURCES)
    og_add_testing_component(og_platform_ws_transport_test ${OG_NETWORK_SOURCES})
endif()
og_add_testing_component(og_platform_test
    ${OG_PLATFORM_SDL_COMPONENT_SOURCES}
    ${OG_PLATFORM_EMSCRIPTEN_COMPONENT_SOURCES}
    ${SRC_DIR}/platform/sdl/glad.cpp
    ${CMAKE_SOURCE_DIR}/tests/support/test_trace.cpp
)

add_library(og_game_test INTERFACE)
set(OG_GAME_TEST_COMPONENTS og_platform_test)
if(TARGET og_platform_ws_transport_test)
    list(APPEND OG_GAME_TEST_COMPONENTS og_platform_ws_transport_test)
endif()
list(APPEND OG_GAME_TEST_COMPONENTS
    og_interface_test og_resources_test og_gameplay_test og_core_test)
if(CMAKE_LINK_GROUP_USING_RESCAN_SUPPORTED)
    list(JOIN OG_GAME_TEST_COMPONENTS "," OG_GAME_TEST_LINK_GROUP)
    target_link_libraries(og_game_test INTERFACE
        "$<LINK_GROUP:RESCAN,${OG_GAME_TEST_LINK_GROUP}>"
        ${OG_IO_EXTERNAL_LIBS}
        og_runtime_deps
    )
else()
    set(OG_GAME_TEST_COMPONENT_REPEATS og_platform_test)
    if(TARGET og_platform_ws_transport_test)
        list(APPEND OG_GAME_TEST_COMPONENT_REPEATS og_platform_ws_transport_test)
    endif()
    target_link_libraries(og_game_test INTERFACE
        ${OG_GAME_TEST_COMPONENTS}
        ${OG_GAME_TEST_COMPONENT_REPEATS}
        ${OG_IO_EXTERNAL_LIBS}
        og_runtime_deps
    )
endif()
if(NOT EMSCRIPTEN)
    target_link_libraries(og_game_test INTERFACE og_ext_ixwebsocket)
endif()
add_dependencies(og_game_test check_vendor_leaks check_injector_settles check_no_std_regex check_escape_tail_twins)

enable_testing()

# Isolated lifecycle regression for the canonical owning sdl_video()
# constructor. Unlike the integration runner, this process begins with
# no existing E_Screen and can verify both boot-mode reapplication and
# owning teardown without disturbing another test's SDL globals.
add_executable(og_test_sdl_video_lifecycle
    ${CMAKE_SOURCE_DIR}/tests/integration/sdl_video_default_lifecycle.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/production_game_frame.cpp
)
configure_openglad_library(og_test_sdl_video_lifecycle)
configure_openglad_sdl_target(og_test_sdl_video_lifecycle)
target_link_libraries(og_test_sdl_video_lifecycle PRIVATE og_game)
configure_openglad_runtime_target(og_test_sdl_video_lifecycle)
add_runtime_assets_dependency(og_test_sdl_video_lifecycle)
add_test(NAME og_test_sdl_video_lifecycle
    COMMAND og_test_sdl_video_lifecycle
)
set_tests_properties(og_test_sdl_video_lifecycle PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 60
)
if(OG_SANITIZER_TEST_ENVIRONMENT)
    set_tests_properties(og_test_sdl_video_lifecycle PROPERTIES
        ENVIRONMENT "${OG_SANITIZER_TEST_ENVIRONMENT}"
    )
endif()

# Issue #248: the startup renderer fallback quits and re-initializes the SDL
# video subsystem, which would pull the window out from under a shared
# integration runner. Its transitions get their own process (and, unlike
# og_test_sdl_video_lifecycle, the TESTING build, for the fault-injection
# seams in og::video_testing).
add_executable(og_test_sdl_renderer_fallback
    ${CMAKE_SOURCE_DIR}/tests/integration/sdl_renderer_fallback_lifecycle.cpp
)
configure_openglad_library(og_test_sdl_renderer_fallback)
configure_openglad_sdl_target(og_test_sdl_renderer_fallback)
target_compile_definitions(og_test_sdl_renderer_fallback PRIVATE
    TESTING
)
target_link_libraries(og_test_sdl_renderer_fallback PRIVATE og_game_test)
configure_openglad_runtime_target(og_test_sdl_renderer_fallback)
add_runtime_assets_dependency(og_test_sdl_renderer_fallback)
add_test(NAME og_test_sdl_renderer_fallback
    COMMAND og_test_sdl_renderer_fallback
)
set_tests_properties(og_test_sdl_renderer_fallback PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 60
)
if(OG_SANITIZER_TEST_ENVIRONMENT)
    set_tests_properties(og_test_sdl_renderer_fallback PROPERTIES
        ENVIRONMENT "${OG_SANITIZER_TEST_ENVIRONMENT}"
    )
endif()

# Run initialize -> owning session -> bootstrap exactly once in a
# dedicated process. This keeps process-global RNG, input, config, and
# SDL lifecycle mutations out of the shared integration-test runner.
add_executable(og_test_runtime_bootstrap_lifecycle
    ${CMAKE_SOURCE_DIR}/tests/integration/runtime_bootstrap_lifecycle.cpp
)
configure_openglad_library(og_test_runtime_bootstrap_lifecycle)
configure_openglad_sdl_target(og_test_runtime_bootstrap_lifecycle)
target_compile_definitions(og_test_runtime_bootstrap_lifecycle PRIVATE
    TESTING
)
target_link_libraries(og_test_runtime_bootstrap_lifecycle PRIVATE
    og_game_test
)
configure_openglad_runtime_target(og_test_runtime_bootstrap_lifecycle)
add_runtime_assets_dependency(og_test_runtime_bootstrap_lifecycle)
add_test(NAME og_test_runtime_bootstrap_lifecycle
    COMMAND og_test_runtime_bootstrap_lifecycle
)
set_tests_properties(og_test_runtime_bootstrap_lifecycle PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 60
)
if(OG_SANITIZER_TEST_ENVIRONMENT)
    set_tests_properties(og_test_runtime_bootstrap_lifecycle PROPERTIES
        ENVIRONMENT "${OG_SANITIZER_TEST_ENVIRONMENT}"
    )
endif()

og_add_test_group(og_test_walker_combat FILES
    test_walker_combat.cpp
    test_walker_death.cpp
)

og_add_test_group(og_test_walker_move FILES
    test_walker_movement.cpp
    test_walker_pathing.cpp
)

og_add_test_group(og_test_walker_core FILES
    test_walker_specials.cpp
    test_gameplay_fixes_soldier.cpp
    test_gameplay_fixes_elf.cpp
    test_gameplay_fixes_druid.cpp
    test_gameplay_fixes_ghost_orc.cpp
    test_gameplay_fixes_cleric.cpp
    test_gameplay_fixes_thief.cpp
    test_gameplay_fixes_special_busy.cpp
    test_walker_core_more.cpp
    test_walker_extended.cpp
    test_walker_more.cpp
)

og_add_test_group(og_test_families FILES
    test_family_behaviors.cpp
    test_family_data.cpp
)

og_add_test_group(og_test_effects FILES
    test_effect_act.cpp
    test_effect_chain_and_door.cpp
    test_effect_death_more.cpp
    test_effect_extended.cpp
    test_effect_helpers.cpp
    test_effect_more_paths.cpp
    test_effect_weapon_interactions.cpp
)

og_add_test_group(og_test_living FILES
    test_living_combat.cpp
    test_living_funcs.cpp
    test_weap_behavior.cpp
    test_treasure_eat.cpp
    test_entity_coverage.cpp
)

og_add_test_group(og_test_stats FILES
    test_stats.cpp
    test_stats_commands.cpp
    test_stats_extended.cpp
    test_stats_hit_response_more.cpp
    test_stats_hit_response_teleport.cpp
    test_stats_more_paths.cpp
    test_stats_navigation.cpp
    test_stats_right_walk_direct_walk.cpp
    test_stats_coverage.cpp
)

og_add_test_group(og_test_guy FILES
    test_guy.cpp
    test_guy_calcs.cpp
    test_guy_extended.cpp
)

og_add_test_group(og_test_game_core NO_DEFAULT_TEST FILES
    test_combat_math.cpp
    test_game_context.cpp
    test_startup.cpp
    test_trace_buffer.cpp
    test_palette.cpp
    test_loader_and_walker.cpp
    test_gloader_funcs.cpp
    test_campaign_sprite_uaf.cpp
    test_game_loop.cpp
    test_sem_traces.cpp
    test_timed_effects_mirror.cpp
    test_game_launch.cpp
    test_go_no_team.cpp
    test_fairy_death.cpp
    test_overpowered_team.cpp
    test_frame_pacing_jitter.cpp
    test_pause_menu.cpp
    test_belt_persistence.cpp
)
og_add_sharded_group_tests(og_test_game_core og_test_game_core 4 "*" OG_GAME_CORE_TESTS)

# Explicit cinematic media tool; it shares the real-game harness but does
# not count as an automated test and is built only when requested.
og_add_test_group(og_capture_gameplay NO_DEFAULT_TEST FILES test_game_loop.cpp)
set_target_properties(og_capture_gameplay PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_compile_definitions(og_capture_gameplay PRIVATE OPENGLAD_CAPTURE_TOOL)

# The New Specials and Gameplay Fixes scenes (tests/integration/
# test_special_scenes.cpp): 43 scenes, 64 plays of the real game loop
# since each Gameplay Fixes scene plays twice. Its own binary because og_test_game_core under
# ASan+UBSan measured 312 s and 418 s on two runs of the same tree with the
# Gameplay Fixes scenes alone (fde713b8), and the New Specials scenes add
# to that (locally 0.58 of the Gameplay Fixes time on a plain build, 0.22
# under ASan+UBSan). The budgets are in the lane blocks below.
og_add_test_group(og_test_special_scenes NO_DEFAULT_TEST FILES
    test_special_scenes.cpp
)
og_add_sharded_group_tests(og_test_special_scenes og_test_special_scenes 4 "*" OG_SPECIAL_SCENES_TESTS)

# The bots of The Tryxian Chronicles' first level, played headlessly for 2400
# ticks on three seeds with a level-14 crew (tests/integration/
# test_level_play.cpp): they fire many different specials, only at somebody,
# and the gates and the casts agree. Pure compute, five plays of the level.
# Budget: 2.07 s under ctest locally (ci-test, Debug). Measured on the first
# CI run (2026-10-19, PR #364, 0f6b6ed7): 27 s on the standard lane, 28.5 s
# under coverage, both at the default 180 s; 167 s under ASan+UBSan, which
# the sanitizer block below lifts to 600 s.
og_add_test_group(og_test_level_play FILES
    test_level_play.cpp
)

og_add_test_group(og_test_snapshot_safety FILES
    test_dirty_tracking_safety.cpp
)

og_add_test_group(og_test_tower_run FILES
    test_tower_run.cpp
)

# A mission of several levels loaded from its level files through the saved
# game's load and played through the game loop and the local transport shadow.
og_add_test_group(og_test_mission FILES
    test_mission_sdl.cpp
)

og_add_test_group(og_test_screen FILES
    test_screen_extended.cpp
    test_screen_funcs.cpp
    test_runtime_coverage_paths.cpp
)

og_add_test_group(og_test_view NO_DEFAULT_TEST FILES
    test_view_draw.cpp
    test_view_redraw.cpp
    test_camera_view.cpp
    test_view_funcs.cpp
    test_view_lifecycle.cpp
    test_view_resize.cpp
    test_view_team_list.cpp
    test_radar_more.cpp
    test_glad_hud.cpp
    test_sai2x_scaler.cpp
    test_view_input_paths.cpp
    test_view_input_smoke.cpp
    test_view_input_prefs_and_redraw.cpp
    test_view_team.cpp
    test_player_hud_zoom.cpp
)
og_add_sharded_group_tests(og_test_view og_test_view 4 "*" OG_VIEW_TESTS)

og_add_test_group(og_test_rendering FILES
    test_canvas_scale.cpp
    test_video_buffers.cpp
    test_video_draw.cpp
    test_video_extended.cpp
    test_video_extra.cpp
    test_video_fade.cpp
    test_video_modes_more.cpp
    test_video_effects_prims.cpp
    test_render_effects.cpp
    test_decor_render.cpp
    test_stair_overlay.cpp
    test_video_pixel_ops.cpp
    test_video_primitives.cpp
    test_text_render.cpp
    test_text_input_and_width.cpp
    test_text_input_ex_value.cpp
)

# The real-display x11 lane (#329). SDL's x11 driver on Xvfb enumerates real
# video modes and performs real mode switches, which the offscreen driver every
# other Linux group runs on cannot (it enumerates no fullscreen mode and is not
# "x11", so the multi-display exclusive guard never engages). The tests need an
# X server with a prepared topology, which scripts/ci/run_x11_display_lane.sh
# provides (the x11-display job in .github/workflows/test.yml); run them through
# that script, not through a plain ctest. OFF by default: the group is neither
# built nor registered in any other configure, so no other lane runs it on
# offscreen and the coverage recorder population is unchanged.
#
# One binary, one ctest entry per topology. SDL_VIDEODRIVER=x11 wins over the
# harness's non-overwriting offscreen default (integration_main.cpp), and
# OG_X11_EXPECT_DISPLAYS is the display count each test asserts before doing
# anything, so a lane started on the wrong X server fails instead of skipping.
# Run A also runs the selector pin from test_video_modes_more.cpp, which skips
# on offscreen for want of any fullscreen mode; run B leaves it out, because
# on multi-display x11 the selector is empty by design.
option(OPENGLAD_X11_DISPLAY_TESTS
    "Build og_test_display_x11 and register the x11-one/x11-two ctest entries (needs an X server: scripts/ci/run_x11_display_lane.sh)"
    OFF)
if(OPENGLAD_X11_DISPLAY_TESTS)
    og_add_test_group(og_test_display_x11 NO_DEFAULT_TEST FILES
        test_display_x11.cpp
        test_video_modes_more.cpp
    )
    foreach(topology one two)
        if(topology STREQUAL "one")
            set(x11_displays 1)
            set(x11_filter "X11OneScreen.*:VideoModesMore.display_selector_reports_sdls_modes_the_desktop_and_the_usable_bounds")
        else()
            set(x11_displays 2)
            set(x11_filter "X11TwoScreens.*")
        endif()
        # Keep the lane about the real X11 window/mode path. Renderer
        # auto-probing can block inside an accelerated Xvfb backend before
        # the first display assertion and is covered by its own lifecycle
        # tests; software presentation still creates and maps the X11 window.
        set(x11_environment
            "SDL_VIDEODRIVER=x11" "SDL_RENDER_DRIVER=software"
            "OG_X11_EXPECT_DISPLAYS=${x11_displays}")
        if(OG_SANITIZER_TEST_ENVIRONMENT)
            list(APPEND x11_environment ${OG_SANITIZER_TEST_ENVIRONMENT})
        endif()
        add_test(NAME og_test_display_x11_${topology}
            COMMAND og_test_display_x11 --gtest_filter=${x11_filter})
        set_tests_properties(og_test_display_x11_${topology} PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            TIMEOUT 180
            LABELS "x11-${topology}"
            ENVIRONMENT "${x11_environment}"
        )
    endforeach()
endif()

og_add_test_group(og_test_picker FILES
    test_picker_accessible_levels.cpp
    test_picker_costs.cpp
    test_picker_detail_menu_driven.cpp
    test_picker_dialogs_real.cpp
    test_picker_funcs.cpp
    test_picker_menu_nav.cpp
    test_picker_ownership_fixture.cpp
    test_picker_state_machine.cpp
    test_picker_timed_dialog.cpp
    test_picker_uncovered.cpp
    test_menu_model.cpp
)

og_add_test_group(og_test_picker_network FILES
    test_picker_network_client.cpp
    test_local_transport_shadow_budget.cpp
)

og_add_test_group(og_test_menu_ui NO_DEFAULT_TEST FILES
    test_back_to_mainmenu.cpp
    test_menu_capture.cpp
    test_menu_frame_wait.cpp
    test_cloud_ui.cpp
    test_menu.cpp
    test_menu_layout.cpp
    test_new_game.cpp
    test_hire_team.cpp
    test_train_team.cpp
    test_save_load_team.cpp
    test_options_menu.cpp
    test_networking_menu.cpp
    test_difficulty.cpp
    test_help.cpp
    test_help_parsing.cpp
    test_help_smoke.cpp
    test_results_screen_branches.cpp
    test_results_screen_full_ui.cpp
    test_results_screen_internal_helper.cpp
    test_level_progress.cpp
)
og_add_sharded_group_tests(og_test_menu_ui og_test_menu_ui 4 "*" OG_MENU_UI_TESTS)

# Light menu group (split out of og_test_menu_ui per the coverage-lane
# rule: a group near its ceiling is SPLIT, never given more clock). The
# intro pages and the campaign/level browsers are blocking legacy loops
# driven by short, condition-waited injectors, so they are cheap on their
# own; hosting them here keeps new flows over those screens out of the
# heaviest binary.
og_add_test_group(og_test_menu_light FILES
    test_intro_smoke.cpp
    test_campaign_and_level_picker.cpp
)

# WP1 menu-engine group (design §1.9 G10): fast, engine-focused menu
# tests live here, NEVER in og_test_menu_ui (~130s vs the 180s
# timeout). Holds the G2 pin-then-migrate exact-table oracles and,
# as the engine lands, tests/integration/test_menu_engine.cpp.
og_add_test_group(og_test_menu_engine FILES
    test_menu_pins.cpp
    test_menu_engine.cpp
)

# Layer-F Company & Base Camp flow group (design G10): heavyweight
# picker_main injector flows for the §2.2-§2.5 feature screens live
# here, never in og_test_menu_ui (~130s vs the 180s timeout).
og_add_test_group(og_test_basecamp NO_DEFAULT_TEST FILES
    test_company_litter_guard.cpp
    test_company_list.cpp
    test_uxshots_probe.cpp
    test_networking_uxshots.cpp
    test_seat_chip.cpp
    test_fade_ownership.cpp
    test_new_game_campaign.cpp
)
og_add_sharded_group_tests(og_test_basecamp og_test_basecamp 4 "-CompanyLitter.*" OG_BASECAMP_TESTS)
og_add_filtered_test(og_test_basecamp_company_litter og_test_basecamp "CompanyLitter.*")
list(APPEND OG_BASECAMP_TESTS og_test_basecamp_company_litter)

og_add_test_group(og_test_input FILES
    test_input.cpp
    test_input_direction_grace.cpp
    test_input_event_dispatch.cpp
    test_input_latch.cpp
    test_input_joystick.cpp
    test_input_keybinds.cpp
    test_input_more.cpp
    test_sim_input_handler.cpp
)

og_add_test_group(og_test_level NO_DEFAULT_TEST FILES
    test_level_data_error_paths.cpp
    test_level_data_load_versions.cpp
    test_level_data_ops.cpp
    test_level_editor_helpers.cpp
    test_level_editor_interactions.cpp
    test_level_editor_prompt_block.cpp
    test_level_editor_smoke.cpp
    test_level_editor_issue12_wall_crash.cpp
    test_level_data_coverage.cpp
    test_png_conversion.cpp
    test_aseprite_round_trip.cpp
)
og_add_sharded_group_tests(og_test_level og_test_level 4 "*" OG_LEVEL_TESTS)

og_add_test_group(og_test_io FILES
    test_io_filesystem.cpp
    test_io_funcs.cpp
    test_io_new_file_fixture.cpp
    test_io_zip_unzip.cpp
    test_gparser_funcs.cpp
    test_util.cpp
    test_save_data_versions.cpp
    test_company_io.cpp
    test_save_load.cpp
    test_load_levels.cpp
    test_io_coverage.cpp
    test_io_platform_coverage.cpp
    test_rgba_png.cpp
)

og_add_test_group(og_test_snapshot_benchmark FILES
    test_replay.cpp
    test_snapshot_size_benchmark.cpp
)

og_add_test_group(og_test_smooth FILES
    test_smooth_matrix.cpp
    test_smooth_more_branches.cpp
    test_smooth_ops.cpp
    test_smoother.cpp
    test_smooth_coverage.cpp
)

og_add_test_group(og_test_external FILES
    test_external_libzip.cpp
    test_external_physfs_api_edges.cpp
    test_external_physfs_byteorder.cpp
    test_external_physfs_ops.cpp
    test_external_physfs_unicode.cpp
    test_external_physfs_zip.cpp
    test_external_yaml.cpp
    test_external_yaml_api_builder.cpp
    test_external_yaml_document.cpp
    test_external_yaml_more.cpp
    test_external_zlib.cpp
    test_external_zlib_api_edges.cpp
    test_external_zlib_more.cpp
)

og_add_test_group(og_test_mass_coverage FILES
    test_mass_coverage.cpp
)

# Gameplay parity harness (Phase 04 skeleton). The og_test_parity group
# captures a canonical schema-v1 state dump per scenario and compares
# against the committed master golden under tests/parity/golden/.
og_add_test_group(og_test_parity NO_DEFAULT_TEST FILES
    test_parity_scenarios.cpp
    test_parity_coverage_gate.cpp
    test_scenario_spawn_room.cpp
    test_fact_predicate.cpp
    test_state_dump_symbols.cpp
    test_switch_guard_tripwire.cpp
    test_golden_compare.cpp
    golden_compare.cpp
    parity_runner.cpp
    state_dump.cpp
    fact_predicate.cpp
    parity_bootstrap.cpp
    scenario_runtime.cpp
    parity_test_main.cpp
    golden_evaluation_helper.cpp
)

og_add_test_group(og_test_matchup NO_DEFAULT_TEST FILES
    test_ctf_ui.cpp
    test_mode_ui.cpp
    test_campaign_zone_ui.cpp
    test_match_setup_ui.cpp
)
og_add_sharded_group_tests(og_test_matchup og_test_matchup 4 "*" OG_MATCHUP_TESTS)

# The LINEUP flows live in their own binary. They are injector-driven
# picker_main runs whose click ladders wait on named edges but whose screen
# settles are still wall-clock (tests/integration/test_lineup_ui.cpp is on
# scripts/check_injector_settles.sh's not-yet-converted list), so their cost
# adds to the matchup group's rather than overlapping it: together the two
# suites ran ~213s standalone against a 420s budget, close enough that a
# loaded CI runner tipped a lane over. Split at the natural seam — the
# LineupUi suite alone is ~111s of that — so each binary keeps its own
# generous budget. Both carry the same lane properties below.
og_add_test_group(og_test_lineup NO_DEFAULT_TEST FILES
    test_lineup_ui.cpp
)
og_add_sharded_group_tests(og_test_lineup og_test_lineup 4 "*" OG_LINEUP_TESTS)

# New Ability Select (docs/ability-select-design.md G.5): the ABILITIES
# screen's layout pins and its picker_main injector flows. A group of its
# own from birth, never og_test_menu_ui (whose budget is not to grow).
og_add_test_group(og_test_abilities FILES
    test_abilities_flow.cpp
    test_changelog_flow.cpp
    test_keymap_screen.cpp
)
target_include_directories(og_test_parity PRIVATE
    ${CMAKE_SOURCE_DIR}/tests/parity
)
target_compile_definitions(og_test_parity PRIVATE
    OG_PARITY_WORKSPACE_ROOT="${CMAKE_SOURCE_DIR}"
)

# Phase 01 (semantic-parity): pre-build tool that emits the
# single source of truth consumed by scripts/parity/run_mutation_canary.sh
# (scenario enumeration) and scripts/parity/lint_scenario_facts.py.
# Runs automatically as a dependency of og_test_parity so the
# generated file is always up to date with scenario_table.h.
add_executable(scenario_facts_dump
    ${CMAKE_SOURCE_DIR}/tests/parity/scenario_facts_dump_main.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/fact_predicate.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/state_dump.cpp
)
target_include_directories(scenario_facts_dump PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
    ${CMAKE_SOURCE_DIR}/tests/parity
    ${CMAKE_SOURCE_DIR}/include
)
target_compile_features(scenario_facts_dump PRIVATE cxx_std_20)
target_link_libraries(scenario_facts_dump PRIVATE og_game_test project_warnings)
# Coverage builds: the og_*_test component archives are compiled with
# --coverage and leave undefined references to __gcov_init / __gcov_exit /
# __gcov_merge_add. Link against gcov via
# --coverage so the standalone executable resolves them. The ASan
# / TSan presets do NOT route through configure_openglad_library
# here because pulling in project_sanitizers transitively slows
# og_test_view's tick budget enough to time out at 180s on CI.
# Only the SANITIZERS are skipped: project_warnings is linked above,
# so this tool is audited like every other first-party target.
og_instrument_for_coverage(scenario_facts_dump)
add_custom_command(
    OUTPUT  ${CMAKE_SOURCE_DIR}/tests/parity/scenario_facts_generated.json
    COMMAND scenario_facts_dump
            --out ${CMAKE_SOURCE_DIR}/tests/parity/scenario_facts_generated.json
    DEPENDS scenario_facts_dump
            ${CMAKE_SOURCE_DIR}/tests/parity/scenario_table.h
    COMMENT "Regenerating scenario_facts_generated.json"
    VERBATIM
)
add_custom_target(scenario_facts_generated ALL
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/parity/scenario_facts_generated.json
)
add_dependencies(og_test_parity scenario_facts_generated)
# Building the parity harness also checks that every old-game commit the
# golden ledger names is pushed to origin/parity-companion (#349; only needs
# bash, so unconditional).
add_dependencies(og_test_parity check_parity_companion_refs)
# Building the parity harness also re-validates the canary pins, so
# pin rot surfaces on the next build rather than as a quietly
# toothless canary run weeks later. (Interpreter-gated like the
# og_gameplay lint dependency: a machine without Python 3 still
# builds the harness, and every Linux dev/CI build keeps
# validating the pins.)
if(Python3_Interpreter_FOUND)
    add_dependencies(og_test_parity check_mutation_pins)
    # And the table lint beside it, for the same reason: the mandatory-context
    # rule has two halves, and this is the one that asks whether an ambiguous
    # pin's context narrows its file to a single line at all. It had no target
    # and no workflow, so that half of the rule was documentation.
    add_dependencies(og_test_parity check_scenario_facts)
endif()

# Standalone smoke runner — Phase 02 verifier and the launcher
# extended in Phase 07 to enumerate scenarios via --list.
add_executable(parity_runner_smoke
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_runner_smoke_main.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_runner.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/state_dump.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/fact_predicate.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/parity_bootstrap.cpp
    ${CMAKE_SOURCE_DIR}/tests/parity/scenario_runtime.cpp
)
configure_openglad_library(parity_runner_smoke)
configure_openglad_sdl_target(parity_runner_smoke)
target_compile_definitions(parity_runner_smoke PRIVATE
    TESTING
    OG_PARITY_WORKSPACE_ROOT="${CMAKE_SOURCE_DIR}"
)
target_include_directories(parity_runner_smoke PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
    ${CMAKE_SOURCE_DIR}/tests/parity
)
target_link_libraries(parity_runner_smoke PRIVATE og_test_support og_game_test)
configure_openglad_runtime_target(parity_runner_smoke)
add_runtime_assets_dependency(parity_runner_smoke)

og_add_unit_group(og_unit_core FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_ids.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_coverage_counters.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_version.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_frame_rate_config.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_view_layout.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_hud_counter_box.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_scale_mode.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_display_state.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_frame_deadline_pacer.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sim_cadence.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_astar.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_combat_softcap.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_scroll_view_layout.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_text_wrap.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_web_back_key.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_web_control_defaults.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_device_seats.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_input_mappings.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_player_hud_settings.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_belt_input.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_keyboard_map_asset.cpp
)
# The keyboard picture's glyph atlas against its generator, wherever the
# renderer's test above is built, and on every integration build beside
# check_injector_settles.
add_dependencies(og_unit_core check_keyboard_glyphs)
add_dependencies(og_game_test check_keyboard_glyphs)

# Deterministic gameplay cases stay independent of live socket pacing.
og_add_unit_group(og_unit_sim NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_session_raii.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_loop_wrapper.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_damage_number_events.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_input_state_net.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_replay.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sim_event_log.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sim_world_headless.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sim_entity.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_own_team_blast_kills.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_new_tiles.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_new_tiles_legacy_ids.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_decor.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_decor_art.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_npc_scenario_flags.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_delayed_spawn_wake.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_guard_act_type.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_forest_pathing.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_melee_standoff.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_westlands_calibration.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_longseason_calibration.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_imaginations_calibration.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classic_campaigns_calibration.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_imaginations_twitchers.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_difficulty_scaling.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_world_entity_ids.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_weather.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_world_snapshot.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_world_snapshot_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_sim_world.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_sim_input_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sim_control_policy.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_seats.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_engine.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_quiet_probe.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_sem_reach.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_walk.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_charm.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_owner_chain_loop.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_living_act_flow_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_scenario_strip.cpp
)
# The campaign curve battles are the heaviest cases in the tree under
# instrumentation (one Westlands case alone ran 321 s under coverage on
# 2026-11-12). GoogleTest shards by runnable index, so in one mixed group
# every added sim test re-dealt them: an entry recorded at 110 s ran 394 s
# one commit later, and the planner packed two of them into one worker.
# They own their entries instead. The two filters are exact complements,
# so every case in the binary still belongs to exactly one entry.
set(OG_SIM_CURVE_FILTER
    "WestlandsCampaignTest.curve_levels_*:LongSeasonCalibration.curve_levels_*:ImaginationsCalibration.curve_levels_*")
og_add_sharded_group_tests(og_unit_sim_curves og_unit_sim 12
    "${OG_SIM_CURVE_FILTER}" OG_SIM_CURVE_TESTS)
og_add_sharded_group_tests(og_unit_sim og_unit_sim 4
    "*-${OG_SIM_CURVE_FILTER}" OG_SIM_REST_TESTS)
set(OG_SIM_TESTS ${OG_SIM_REST_TESTS} ${OG_SIM_CURVE_TESTS})

# Real transports, relay threads, lobby/server/client and pack handoffs.
# TSan selects this transport group; deterministic simulation stays separate.
og_add_unit_group(og_unit_network NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_lobby_server.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pack_transfer.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pack_transfer_errors.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_server_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_client_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_link_loss_window.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_inprocess.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_net.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_message_parts.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_large_state.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_multiplex.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_relay_ws.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_websocket_client.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_websocket_server.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_ctf_network.cpp
)
if(TARGET og_platform_ws_transport)
    target_link_libraries(og_unit_network PRIVATE og_platform_ws_transport)
endif()
# The two live-WebSocket suites wait on real sockets: 49 s and 43 s of this
# binary's 98 s on an uninstrumented build (2026-11-13), most of it the
# server suite's 200 teardown cycles and the client suite's reconnect and
# handshake timeouts. The group runs with a whole runner to itself
# (RUN_SERIAL below), so as one entry it was the longest thing its worker
# did in every lane: 175 s under coverage, 183 s under ASan+UBSan, 199 s
# under TSan. Each suite owns an entry instead and the planner can give them
# to different workers. The three filters are exact complements, so every
# case in the binary still belongs to exactly one entry.
set(OG_NETWORK_WS_SERVER_FILTER "NetTransportWebSocketServer.*")
set(OG_NETWORK_WS_CLIENT_FILTER "NetTransportWebSocketClient.*")
og_add_filtered_test(og_unit_network og_unit_network
    "*-${OG_NETWORK_WS_SERVER_FILTER}:${OG_NETWORK_WS_CLIENT_FILTER}")
og_add_filtered_test(og_unit_network_ws_server og_unit_network
    "${OG_NETWORK_WS_SERVER_FILTER}")
og_add_filtered_test(og_unit_network_ws_client og_unit_network
    "${OG_NETWORK_WS_CLIENT_FILTER}")
set(OG_NETWORK_TESTS
    og_unit_network og_unit_network_ws_server og_unit_network_ws_client)

og_add_unit_group(og_unit_emscripten_transport FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_net_transport_emscripten_ws.cpp
)
target_link_libraries(og_unit_emscripten_transport PRIVATE
    og_platform_emscripten_transport
)
target_include_directories(og_unit_emscripten_transport PRIVATE
    ${SRC_DIR}/platform/emscripten
)

og_add_unit_group(og_unit_families NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_family_registry.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_pack_lua_paths.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_cleric.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_druid.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_orc.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_family_thief.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_picker_common.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_lineup_common.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_menu_spec.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_cloud_save_client.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_lib.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_cleric_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_bot_gates_lib.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_bot_gates_fighters.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_bot_gates_casters.cpp
)
og_add_sharded_group_tests(og_unit_families og_unit_families 4 "*" OG_FAMILIES_TESTS)

# New Specials: the setting's view of the specials table, the engine seams
# the kits stand on, and one test file per kit.
og_add_unit_group(og_unit_kits NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_specials_view.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_possession.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_seams_hidden.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_seams_small.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_bots.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_thief_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_thief.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_ghost.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_faerie.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_captain.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_skeleton.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_elemental.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_kit_rests.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gameplay_fixes_bots.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_bot_gates_kits.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_timed_effects.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_belt.cpp
)
og_add_sharded_group_tests(og_unit_kits og_unit_kits 4 "*" OG_KITS_TESTS)

og_add_unit_group(og_unit_script NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_script_host.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_script_bindings_errors.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_script_bindings_math.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_script_bindings_props.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_script_hooks.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_level_scripts.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_scripts.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_hooks.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classpack_lua_bind.cpp
)
og_add_sharded_group_tests(og_unit_script og_unit_script 4 "*" OG_SCRIPT_TESTS)
# The P8-A tests forge REAL stripped Lua bytecode through the C API
# (string.dump is sandbox-stripped, so the attack artifact has to be
# generated in the test) and prove the engine and the report refuse
# it. og_lua is already in this binary's link closure via og_game;
# naming it here only propagates its include directory to the test
# sources. tests/ sits outside the src/ vendor-leak boundary
# (scripts/check_vendor_leaks.sh), so the include is legal there.
target_link_libraries(og_unit_script PRIVATE og_lua)
# CoverageReportGate drives the real scripts/coverage/coverage_report.py,
# which needs the executable-line oracle, and the fixture looks for it
# BESIDE the test binary. og_lua_lines is defined later, in
# cmake/OpenGladCoverage.cmake (CMake resolves target dependencies at
# generate time), so naming it here is what makes a targeted
# `--build --target og_unit_script` build it too.
add_dependencies(og_unit_script og_lua_lines)

og_add_unit_group(og_unit_entity FILES
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_movement_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_walker_specials_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_living_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_stats_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stats_fright.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_silliness_battery.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_smooth_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_coverage_misc.cpp
)

og_add_unit_group(og_unit_data NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classpack_install.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classpack_lua_decl.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classpack_lua_install.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_family_registry_golden.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_level_data_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_save_data_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_company.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_gparser_unit.cpp
    ${CMAKE_SOURCE_DIR}/tests/integration/test_zip_api.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_metadata.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_packs.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_sprite_reload.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_game_mode.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_progression.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_win_shares.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_state_providers.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_physfs_wrappers.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_web_persist_namespace.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_input_actions.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_spectator_mode.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_concept_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_westlands_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_longseason_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_longseason_ledger.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_book.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_match_setup_session.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_builtin_archives.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_decor_format.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_level_file_io_coverage.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_files.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_migrated_campaigns.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_gladiator_levels.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_special_art.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_ability_icons.cpp
)
# The icon PNGs test_ability_icons loads are their grids re-encoded, and every
# grid passes the structural gates (scripts/ability_icons/generate.py --check).
add_dependencies(og_unit_data check_ability_icons)

# test_builtin_archives byte-compares every staged-archive member
# against the committed campaign source trees (one root per
# campaign — packs/ subtrees included); test_modes_levels reads the
# modes pack sources for its manifest checks. test_mission_files and
# test_level_file_io_coverage read the old writer's level files of several
# floors and the scenario fuzzer's seed of two floors, which the loader
# refuses.
target_compile_definitions(og_unit_data PRIVATE
    OG_CAMPAIGNS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns"
    OG_OLD_FLOORS_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/old_floors"
    OG_FUZZ_SCENARIO_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/fuzz/corpus/scenario"
)

# The Company Fire pack (campaigns/westlands/packs/westlands.fire): the
# scripted-camp page gates, quartermaster actions and ledger over the
# shipped westlands.glad, plus the decision-consequence sims (var==0
# byte-identity against a pack-less baseline, taken-path spawns, footing).
# Its own group beside og_unit_data so the 300-tick identity runs keep
# their own time budget.
og_add_unit_group(og_unit_westlands_fire NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_westlands_fire.cpp
)

# The Imaginations dream-log campaign (campaigns/imaginations): its level
# sims and the dream-log book, in their own groups beside og_unit_data so
# those sims keep their own time budget under the instrumented lanes. Every
# test loads a world and parses the class-pack Lua, which ASan makes slow,
# so the campaign is split in two binaries of about equal weight:
# og_unit_imaginations holds the isle and the Castle of Gold (the castle
# gate, the ghost tent), og_unit_imaginations_asteroid holds the Asteroid
# Castle (its spikes and stairs, the Big One) and the dream-log book.
og_add_unit_group(og_unit_imaginations FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_imaginations_levels.cpp
)

og_add_unit_group(og_unit_imaginations_asteroid FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_imaginations_asteroid.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_imaginations_dream_log.cpp
)

og_add_unit_group(og_unit_respawn FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_respawn_engine.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_classic_respawn.cpp
)

# A mission of several levels (og::mission): the mission's tick, the
# hand-over of its state between levels, moves between levels and waking;
# the exit tiles (stairs and air) that move walkers along stack links;
# who goes where (the ways, the followers left behind, the exit pads);
# the team across the levels (seats, the team start, respawns, the roster);
# a stack of levels made into a mission; what a character owns when it
# changes level (it goes along, ends or stays, and credit follows him).
og_add_unit_group(og_unit_mission FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_exits.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_play.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_routes.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_team.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_stack.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mission_belongings.cpp
)

og_add_unit_group(og_unit_mode FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mode_bindings.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mode_snapshot.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mode_tick.cpp
)

# Staged-lobby suites (#218): every MatchStage case is a full dispose-and-
# rebuild stage (real level load + per-world Lua VM) and the staged
# rule/report suites run ~100 real world inits — the cost class that
# overran og_unit_modes' 180 s coverage ceiling, so they live in their own
# group, parallel with (not on top of) the mode suites. Absorbed the
# retired plan-phase group (og_unit_matchplan) when the plan phase died.
og_add_unit_group(og_unit_stage NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_match_stage.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_staged_report.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_staged_rules.cpp
)
target_compile_definitions(og_unit_stage PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

og_add_unit_group(og_unit_modes NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_ctf.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_tdm.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_strip.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_items.cpp
)
og_add_sharded_group_tests(og_unit_modes og_unit_modes 4 "*" OG_MODES_TESTS)
# The modes-pack fixture zips the CURRENT repo pack sources into its
# temp .glad so the tests always exercise the shipped bytes.
target_compile_definitions(og_unit_modes PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

# FFA and its Mutant variant (the shared fighter band) split out of
# og_unit_modes: the coverage lane's og_unit_modes run sat at 162 s of its
# 180 s ceiling on the 4-slot CI runner and timed out on a loaded first
# attempt, so the deathmatch suites run beside the ctf/tdm/strip/items half
# instead of on top of it.
og_add_unit_group(og_unit_ffa NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_ffa.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_mutant.cpp
)
og_add_sharded_group_tests(og_unit_ffa og_unit_ffa 4 "*" OG_FFA_TESTS)
target_compile_definitions(og_unit_ffa PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

og_add_unit_group(og_unit_basketball NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_basketball.cpp
)
target_compile_definitions(og_unit_basketball PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

# The real-field water stationarity suite runs 9,000 scripted world ticks.
# Keep its ASan cost parallel with basketball instead of stacking both suites
# into one CTest process whose honest runtime exceeds the 180 s hang ceiling.
og_add_unit_group(og_unit_modes_water NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_water_stationarity.cpp
)
target_compile_definitions(og_unit_modes_water PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

og_add_unit_group(og_unit_soccer NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_soccer.cpp
)
og_add_sharded_group_tests(og_unit_soccer og_unit_soccer 4 "*" OG_SOCCER_TESTS)
target_compile_definitions(og_unit_soccer PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

og_add_unit_group(og_unit_onslaught FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_modes_onslaught.cpp
)
target_compile_definitions(og_unit_onslaught PRIVATE
    OG_MODES_PACK_SOURCE_DIR="${CMAKE_SOURCE_DIR}/campaigns/modes/packs/modes.core"
)

og_add_unit_group(og_unit_mapgen FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_mapgen_builders.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_stack_files.cpp
)

og_add_unit_group(og_unit_tower_gen FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_tower_floor_gen.cpp
)

og_add_unit_group(og_unit_tower_progression FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_tower_progression.cpp
)

og_add_unit_group(og_unit_tower_calibration NO_DEFAULT_TEST FILES
    ${CMAKE_SOURCE_DIR}/tests/unit/test_tower_calibration.cpp
)
og_add_sharded_group_tests(og_unit_tower_calibration og_unit_tower_calibration 4 "*" OG_TOWER_CALIBRATION_TESTS)

add_executable(og_unit_server
    ${CMAKE_SOURCE_DIR}/tests/unit/headless_unit_main.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_headless_server_runtime.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_headless_server_tick_interval.cpp
    ${CMAKE_SOURCE_DIR}/tests/support/test_trace.cpp
    ${SRC_DIR}/platform/text/text_platform_globals.cpp
    ${HEADLESS_SERVER_RUNTIME_SOURCES}
)
configure_openglad_library(og_unit_server)
target_compile_definitions(og_unit_server PRIVATE TESTING)
target_include_directories(og_unit_server PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
)
target_link_libraries(og_unit_server PRIVATE
    og_test_support
    og_core
    og_gameplay
    og_resources
    GTest::gtest
    m
    pthread
)
configure_openglad_runtime_target(og_unit_server)
add_runtime_assets_dependency(og_unit_server)
add_test(NAME og_unit_server COMMAND og_unit_server)
set_tests_properties(og_unit_server PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 180
    LABELS "unit"
)
if(OG_SANITIZER_TEST_ENVIRONMENT)
    set_tests_properties(og_unit_server PROPERTIES ENVIRONMENT
        "${OG_SANITIZER_TEST_ENVIRONMENT}"
    )
endif()

add_executable(og_unit_headless_platform
    ${CMAKE_SOURCE_DIR}/tests/unit/headless_unit_main.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_platform_headless.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_text_campaign_sprites.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_picker_session.cpp
    ${CMAKE_SOURCE_DIR}/tests/unit/test_campaign_zone_session.cpp
    ${CMAKE_SOURCE_DIR}/tests/support/test_trace.cpp
    ${HEADLESS_TEST_SOURCES}
)
configure_openglad_library(og_unit_headless_platform)
target_compile_definitions(og_unit_headless_platform PRIVATE TESTING)
target_include_directories(og_unit_headless_platform PRIVATE
    ${CMAKE_SOURCE_DIR}/tests
)
target_link_libraries(og_unit_headless_platform PRIVATE
    og_test_support
    ${OG_IO_EXTERNAL_LIBS}
    GTest::gtest
    m
    pthread
)
configure_openglad_runtime_target(og_unit_headless_platform)
add_runtime_assets_dependency(og_unit_headless_platform)
set_property(TARGET og_unit_headless_platform PROPERTY OG_TEST_GROUP_LABEL unit)
og_add_sharded_group_tests(og_unit_headless_platform og_unit_headless_platform 4 "*" OG_HEADLESS_PLATFORM_TESTS DIRECT)
set_tests_properties(${OG_HEADLESS_PLATFORM_TESTS} PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 180
    LABELS "unit"
)

# --- og_test_curses (ncurses client test suite) ---
# All curses tests are SDL-free and TTY-free (HeadlessTerminal + FakeClock),
# so they run in CI like the headless unit binaries. Reuses the curses
# implementation TUs (minus main) plus its own test main and the
# production process globals.
if(OG_CURSES_FOUND AND TARGET og_platform_ws_transport)
    add_executable(og_test_curses
        ${CMAKE_SOURCE_DIR}/tests/curses/curses_test_main.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_glyph_map.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_headless_terminal.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_interface_defaults.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/headless_terminal.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_kitty_keys.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_app.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_input.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_renderer.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_picker_client.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_game_runtime.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_network.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_host_bind_conflict.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_hosted_pack_sync.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_ctf.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_mount_guard.cpp
        ${CMAKE_SOURCE_DIR}/tests/curses/test_curses_company_litter_guard.cpp
        ${CMAKE_SOURCE_DIR}/tests/support/test_trace.cpp
        ${SRC_DIR}/platform/curses/curses_platform_globals.cpp
        ${OG_CURSES_LIB_SOURCES}
        ${OG_CURSES_MENU_SOURCES}
        ${HEADLESS_SERVER_RUNTIME_SOURCES}
    )
    configure_openglad_library(og_test_curses)
    target_compile_definitions(og_test_curses PRIVATE
        TESTING
        OPENGLAD_CURSES_TEST_EXECUTABLE="$<TARGET_FILE:openglad_curses>"
        OPENGLAD_SERVER_TEST_EXECUTABLE="$<TARGET_FILE:openglad_server>"
        # The mount-guard tripwire reads the suite's own sources, and this
        # binary's ctest WORKING_DIRECTORY is the build tree, not the repo.
        OG_CURSES_TESTS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/tests/curses"
    )
    add_dependencies(og_test_curses openglad_curses openglad_server)
    target_include_directories(og_test_curses PRIVATE
        ${CMAKE_SOURCE_DIR}/tests
    )
    if(OG_CURSES_NCURSES_LINK)
        target_link_libraries(og_test_curses PRIVATE ${OG_CURSES_NCURSES_LINK})
    else()
        target_include_directories(og_test_curses PRIVATE ${CURSES_INCLUDE_DIRS})
        target_link_libraries(og_test_curses PRIVATE ${CURSES_LIBRARIES})
    endif()
    target_link_libraries(og_test_curses PRIVATE
    og_test_support
        og_core
        og_gameplay
        og_resources
        og_platform_ws_transport
        GTest::gtest
        m
        pthread
    )
    configure_openglad_runtime_target(og_test_curses)
    add_runtime_assets_dependency(og_test_curses)
    set_property(TARGET og_test_curses PROPERTY OG_TEST_GROUP_LABEL curses)
    og_add_sharded_group_tests(og_test_curses og_test_curses 4 "-CursesCompanyLitter.*" OG_CURSES_TESTS DIRECT)
    og_add_filtered_test(og_test_curses_company_litter og_test_curses "CursesCompanyLitter.*" DIRECT)
    list(APPEND OG_CURSES_TESTS og_test_curses_company_litter)
    set_tests_properties(${OG_CURSES_TESTS} PROPERTIES
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        TIMEOUT 240
        LABELS "curses"
    )

    # Enforce the zero-SDL invariant of the ncurses client in CI: the
    # binary must contain no SDL symbols and not link libSDL3.
    add_test(NAME openglad_curses_link_no_sdl
        COMMAND ${CMAKE_COMMAND} -E env bash
            ${CMAKE_SOURCE_DIR}/scripts/test_curses_no_sdl.sh
            $<TARGET_FILE:openglad_curses>
    )
    set_tests_properties(openglad_curses_link_no_sdl PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        TIMEOUT 60
        LABELS "curses"
    )

    # The build stamp (og_git_hash.h) is the independent oracle for the
    # exact --version line this build must print (#508).
    add_test(NAME openglad_curses_cli
        COMMAND ${CMAKE_COMMAND} -E env bash
            ${CMAKE_SOURCE_DIR}/scripts/test_curses_cli.sh
            $<TARGET_FILE:openglad_curses>
            ${CMAKE_BINARY_DIR}/og_git_hash.h
    )
    set_tests_properties(openglad_curses_cli PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        TIMEOUT 60
        LABELS "curses"
        RESOURCE_LOCK native_network_stack
    )
endif()

# Filtered and GoogleTest shards keep one compiled binary per test group.
# Under ASan+UBSan each of them ran into its budget on slow CI runners
# (2026-10-27: og_test_parity and og_unit_modes_water at 180 s in four of
# fifteen runs, og_unit_data at 420 s in two), and one entry is only as fast
# as the single process that runs it. The slices are the same in every lane.
#
# The parity census replays every scenario once in four bounded CTest jobs.
# The original gates merge the exact current-run observations afterwards.
# Fixture dependencies keep the census on one matrix worker and require all
# four jobs before the gates; no timeout or coverage requirement is relaxed.
#
# Scenario comparisons retain complementary a-m and remaining-name filters.
# Each filter is partitioned into four GoogleTest shards to bound the measured
# all-O0/atomic coverage cost. Every new case enters exactly one comparison
# shard. `ctest -R '^og_test_parity'` includes these shards, census workers and
# aggregate gates, with their fixture setup and cleanup.
set(OG_PARITY_GATES "Parity.coverage_gate:Parity.coverage_gate_*")
set(OG_PARITY_A_TO_M)
foreach(letter a b c d e f g h i j k l m)
    list(APPEND OG_PARITY_A_TO_M "Parity.${letter}*")
endforeach()
list(JOIN OG_PARITY_A_TO_M ":" OG_PARITY_A_TO_M)
og_add_filtered_test(og_test_parity_gates og_test_parity "${OG_PARITY_GATES}")
set(OG_PARITY_CENSUS_TESTS)
set(OG_PARITY_CENSUS_DIRECTORY "${CMAKE_BINARY_DIR}/parity-census")
foreach(part RANGE 0 3)
    set(name "og_test_parity_census_${part}")
    og_add_filtered_test(${name} og_test_parity
        "Parity.coverage_gate_every_scenario_loaded_its_level")
    set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT
        "OPENGLAD_PARITY_CENSUS_DIR=${OG_PARITY_CENSUS_DIRECTORY}"
        "OPENGLAD_PARITY_CENSUS_PART=${part}")
    list(APPEND OG_PARITY_CENSUS_TESTS ${name})
endforeach()
set_property(TEST og_test_parity_gates APPEND PROPERTY ENVIRONMENT
    "OPENGLAD_PARITY_CENSUS_DIR=${OG_PARITY_CENSUS_DIRECTORY}"
    "OPENGLAD_PARITY_CENSUS_PART=")
og_add_sharded_group_tests(og_test_parity_a_m og_test_parity 4 "${OG_PARITY_A_TO_M}-${OG_PARITY_GATES}" OG_PARITY_A_M_TESTS)
og_add_sharded_group_tests(og_test_parity og_test_parity 4 "-${OG_PARITY_GATES}:${OG_PARITY_A_TO_M}" OG_PARITY_OTHER_TESTS)
# og_unit_modes_water: each long stationarity replay has its own bounded entry.
# The full-water-band mutation takes about 106 s under ASan. On 2026-11-11 a
# loaded coverage runner stretched the shipped-field replay to 40 s, then the
# one-cell detector pushed their old shared entry into its 180 s ceiling.
set(OG_MODES_WATER_BAND
    "ModesWaterRealCampaign.stationarity_detector_catches_a_full_water_band_on_each_real_field")
set(OG_MODES_WATER_FIELDS
    "ModesWaterRealCampaign.shipped_water_fields_have_no_near_stationary_unproductive_window")
set(OG_MODES_WATER_DETECTOR
    "ModesWaterRealCampaign.stationarity_detector_catches_one_water_cell_near_goal_outside_contact")
og_add_filtered_test(og_unit_modes_water_band og_unit_modes_water
    "${OG_MODES_WATER_BAND}")
og_add_filtered_test(og_unit_modes_water_fields og_unit_modes_water
    "${OG_MODES_WATER_FIELDS}")
og_add_filtered_test(og_unit_modes_water_detector og_unit_modes_water
    "${OG_MODES_WATER_DETECTOR}")
og_add_filtered_test(og_unit_modes_water og_unit_modes_water
    "-${OG_MODES_WATER_BAND}:${OG_MODES_WATER_FIELDS}:${OG_MODES_WATER_DETECTOR}")
# og_unit_data: Westlands' campaign suite (about 195 s under ASan) alone, the
# other campaign suites together (about 150 s), everything else in a third.
# The five battle smokes are nearly all of that suite's cost (148 s of 165 s
# under coverage), so they own their entries, one battle each, and the rest
# of the suite shares two. The filters are exact complements.
set(OG_DATA_WESTLANDS_SMOKE_FILTER "WestlandsCampaignTest.battle_smokes_*")
og_add_sharded_group_tests(og_unit_data_westlands_smokes og_unit_data 5
    "${OG_DATA_WESTLANDS_SMOKE_FILTER}" OG_DATA_WESTLANDS_SMOKE_TESTS)
og_add_sharded_group_tests(og_unit_data_westlands og_unit_data 2
    "WestlandsCampaignTest.*-${OG_DATA_WESTLANDS_SMOKE_FILTER}" OG_DATA_WESTLANDS_REST_TESTS)
set(OG_DATA_WESTLANDS_TESTS ${OG_DATA_WESTLANDS_REST_TESTS} ${OG_DATA_WESTLANDS_SMOKE_TESTS})
og_add_sharded_group_tests(og_unit_data_campaigns og_unit_data 4 "*CampaignTest.*-WestlandsCampaignTest.*" OG_DATA_CAMPAIGNS_TESTS)
og_add_sharded_group_tests(og_unit_data og_unit_data 4 "-*CampaignTest.*:CompanySlot.*" OG_DATA_TESTS)
# The active-company A/B pair must share one process to detect fixture leaks.
og_add_filtered_test(og_unit_data_company_slot og_unit_data "CompanySlot.*")
list(APPEND OG_DATA_TESTS og_unit_data_company_slot)
# og_unit_stage and og_unit_basketball: on the coverage lane each ran
# 130-180 s against its 180 s budget (master too), passing only on a retry
# in most runs and on none of three on 2026-10-29. og_unit_stage: the five
# staged_world_matrix tests (about 70 s there) alone, the other StagedRules
# tests (about 43 s), and the rest (about 66 s). og_unit_basketball: tests
# starting a-f (about 48 s) and the rest (about 60 s). The six shipped-court
# games (ModesBasketballRealCampaign, one test per court) each get an entry
# of their own: a full game is 14400 ticks of Lua-driven bots, and under the
# coverage lane's Lua line hook the six together outran the rest entry's
# 180 s on 2026-11-05.
og_add_filtered_test(og_unit_stage_matrix og_unit_stage
    "StagedRules.staged_world_matrix_*")
og_add_filtered_test(og_unit_stage_rules og_unit_stage
    "StagedRules.*-StagedRules.staged_world_matrix_*")
og_add_filtered_test(og_unit_stage og_unit_stage "-StagedRules.*")
set(OG_BASKETBALL_A_TO_F
    "ModesBasketball.a*:ModesBasketball.b*:ModesBasketball.c*:ModesBasketball.d*:ModesBasketball.e*:ModesBasketball.f*")
og_add_filtered_test(og_unit_basketball_a_f og_unit_basketball
    "${OG_BASKETBALL_A_TO_F}")
og_add_filtered_test(og_unit_basketball og_unit_basketball
    "-${OG_BASKETBALL_A_TO_F}:ModesBasketballRealCampaign.*")
set(OG_BASKETBALL_COURT_TESTS)
foreach(court IN ITEMS 824 825 826 827 828 829)
    set(court_test og_unit_basketball_court_${court})
    og_add_filtered_test(${court_test} og_unit_basketball
        "ModesBasketballRealCampaign.scen${court}_*")
    list(APPEND OG_BASKETBALL_COURT_TESTS ${court_test})
endforeach()
# og_unit_westlands_fire: the var==0 byte-identity check (four Westlands
# levels, 300 ticks each, run with the pack and without) took 150 s of the
# group's 167 s under ASan and the group ran out of its 180 s on 2026-11-09.
# It is one test per level now, each its own entry; the other 58 tests keep
# the group's entry.
og_add_filtered_test(og_unit_westlands_fire og_unit_westlands_fire
    "-WestlandsFireSim.var_zero_is_byte_identical_to_a_packless_run_scen*")
foreach(lvl IN ITEMS 11 15 21 26)
    og_add_filtered_test(og_unit_westlands_fire_identity_${lvl} og_unit_westlands_fire
        "WestlandsFireSim.var_zero_is_byte_identical_to_a_packless_run_scen${lvl}")
endforeach()

# Every property set on one of these binaries below names its list, so all
# of its slices get it, never the binary's own entry alone.
set(OG_PARITY_TESTS ${OG_PARITY_OTHER_TESTS} ${OG_PARITY_A_M_TESTS} og_test_parity_gates
    ${OG_PARITY_CENSUS_TESTS})
set(OG_MODES_WATER_TESTS
    og_unit_modes_water
    og_unit_modes_water_band
    og_unit_modes_water_fields
    og_unit_modes_water_detector)
# The semantic test batches (docs/sim-semantics.md): one unit binary each,
# registered in their own files so the batches never edit this one.
foreach(og_sem_area walker ai world script families libs)
    include(${CMAKE_SOURCE_DIR}/cmake/semantics/${og_sem_area}.cmake)
endforeach()

set(OG_UNIT_DATA_TESTS ${OG_DATA_TESTS} ${OG_DATA_CAMPAIGNS_TESTS} ${OG_DATA_WESTLANDS_TESTS})

# Native transport processes share a lock; deterministic simulation does not.
set_tests_properties(
    og_test_picker ${OG_MENU_UI_TESTS} og_test_picker_network ${OG_NETWORK_TESTS}
    PROPERTIES RESOURCE_LOCK native_network_stack
)
if(TARGET og_test_curses)
    set_tests_properties(${OG_CURSES_TESTS} PROPERTIES RESOURCE_LOCK native_network_stack)
endif()
# Retain the measured live-socket isolation until concurrent transport proof
# warrants removing it. The deterministic sim group can run in parallel.
set_tests_properties(${OG_NETWORK_TESTS} PROPERTIES RUN_SERIAL TRUE TIMEOUT 600)
set_tests_properties(${OG_SIM_TESTS} PROPERTIES TIMEOUT 600)
# og_unit_data runs ~6s in ci-test but its campaign/battle/round-trip
# suites multiply under instrumentation: the sanitizer/validation lane
# needed 420s (block below), and the COVERAGE lane crossed the 180s
# default on 2026-07-11 when the sprite-footprint and guard-policy
# round-trip suites landed (og_unit_data (Timeout) on the Coverage CI
# job). Give it the 420s budget in every lane instead of chasing the
# threshold lane by lane — the standard lane finishes 70x under it,
# and a genuine hang still trips well before the job cap.
set_tests_properties(${OG_UNIT_DATA_TESTS} PROPERTIES TIMEOUT 420)
# The dedicated picker-network suite is tiny when it runs alone, but
# its live host/join transport handoff can stall on 4-core CI runners
# when CTest overlaps it with the other long-running integration
# binaries. Give it a dedicated budget and run it by itself in every
# lane instead of relying on incidental scheduler order.
set_tests_properties(og_test_picker_network PROPERTIES
    RUN_SERIAL TRUE
    TIMEOUT 420
)
# og_test_view runs ~49s alone but is sleep-dominated (<1s CPU: injector
# waits and menu-frame settles), so a contended parallel schedule
# stretches its wall clock several-fold; it crossed the 180s default on
# 2026-08-13 when the seat-chip suite landed in the same schedule.
# Same reasoning as og_unit_data above: one generous budget in every
# lane, and a genuine hang still trips well before the job cap.
set_tests_properties(${OG_VIEW_TESTS} PROPERTIES TIMEOUT 420)

# og_test_menu_ui is the slowest integration binary. The rationale that
# used to stand here — "its injector flows gate on fadeblack animations
# (~0.75-1s wall clock each)" — was never true of this build: under
# TESTING FadeBetween is a single SDL_BlitSurface (video_sdl.cpp) and
# menu_screen_runner.cpp says so too. What the flows actually gated on
# was a cargo-culted flat SDL_Delay(750) per settle, now replaced by
# wait_for_menu_frames() (tests/test_interact.h).
# The budget stays where it is regardless: in a full parallel ctest run
# this binary overlaps the other heavy integration binaries
# (og_test_view/og_test_game_core/og_test_level) with no serialization,
# and the standard pre-commit gate (ctest --preset ci-test) went
# intermittently red against the 180s group default. The coverage and
# sanitizer lanes already protect it below; give it the same dedicated
# budget in EVERY lane, mirroring og_test_picker_network above. Do NOT
# raise it further — the fix for a slow injector flow is to make its
# waits conditions, not to buy more clock.
set_tests_properties(${OG_MENU_UI_TESTS} PROPERTIES
    RUN_SERIAL TRUE
    TIMEOUT 420
)
# These picker-flow groups use private writable assets and no shared live ports.
# A three-process coverage run kept their isolated timings (2026-11-09:
# basecamp144s, matchup168s, lineup143s); abilities filled the next free slot.
# Keep each group's existing hang budget while allowing independent flows to
# overlap. The network groups above retain their named lock and timing rules.
set_tests_properties(
    ${OG_BASECAMP_TESTS} ${OG_MATCHUP_TESTS} ${OG_LINEUP_TESTS} og_test_abilities
    PROPERTIES TIMEOUT 420
)

add_test(NAME native_workspace_selftest
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/test_isolation.py)
set_tests_properties(native_workspace_selftest PROPERTIES
    TIMEOUT 60 ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")

# A selected parity slice requests its deterministic input directly. CTest
# brings setup/cleanup into filtered runs; no unrelated level test is needed.
add_test(NAME scenario99_setup
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/scenario99.py
        setup ${CMAKE_SOURCE_DIR})
add_test(NAME scenario99_cleanup
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/scenario99.py
        cleanup ${CMAKE_SOURCE_DIR})
set_tests_properties(scenario99_setup PROPERTIES FIXTURES_SETUP scenario99)
set_tests_properties(scenario99_cleanup PROPERTIES FIXTURES_CLEANUP scenario99)
set_tests_properties(scenario99_setup scenario99_cleanup ${OG_PARITY_TESTS}
    PROPERTIES RESOURCE_LOCK source_scenario_fixtures)
set_tests_properties(${OG_PARITY_TESTS} PROPERTIES FIXTURES_REQUIRED scenario99)
add_test(NAME parity_census_fixture_selftest
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/test_parity_census.py)
set_tests_properties(parity_census_fixture_selftest PROPERTIES
    TIMEOUT 30 ENVIRONMENT "PYTHONDONTWRITEBYTECODE=1")
add_test(NAME parity_census_setup
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/parity_census.py
        setup ${OG_PARITY_CENSUS_DIRECTORY})
add_test(NAME parity_census_cleanup
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/fixtures/parity_census.py
        cleanup ${OG_PARITY_CENSUS_DIRECTORY})
set_tests_properties(parity_census_setup PROPERTIES
    FIXTURES_SETUP parity_census TIMEOUT 30)
set_tests_properties(parity_census_cleanup PROPERTIES
    FIXTURES_CLEANUP parity_census TIMEOUT 30)
set_property(TEST ${OG_PARITY_CENSUS_TESTS} APPEND PROPERTY
    FIXTURES_REQUIRED parity_census)
set_property(TEST ${OG_PARITY_CENSUS_TESTS} APPEND PROPERTY
    FIXTURES_SETUP parity_census_collected)
set_property(TEST og_test_parity_gates APPEND PROPERTY
    FIXTURES_REQUIRED parity_census parity_census_collected)

if(ENABLE_COVERAGE AND NOT OG_COVERAGE_ONE_CPU_COUNTERS)
    # Locked counter updates (CMakeLists.txt, "Counter updates"): a test
    # process may spread over every core, and the reservations below keep the
    # heavy ones from starving each other on a 4-core runner.
    # Group binaries execute beside private copies of installed assets (see
    # run_isolated.py), so config-error tests need no global serialization.
    # Coverage-instrumented UI-heavy binaries can time out on 4-core CI
    # runners when CTest schedules them all at once.
    set_tests_properties(
        ${OG_GAME_CORE_TESTS}
        ${OG_LEVEL_TESTS}
        ${OG_VIEW_TESTS}
        og_test_picker
        og_test_picker_network
        ${OG_MENU_UI_TESTS}
        PROPERTIES PROCESSORS 3
    )
    # The game-core integration binary also needs isolation in the
    # coverage lane. Running it beside even one other process on GitHub's
    # 4-core runners can trigger flaky asset/campaign test failures.
    set_tests_properties(${OG_GAME_CORE_TESTS} PROPERTIES PROCESSORS 4)
    # og_test_special_scenes is pure compute (no sleeps, no threads) like
    # og_test_game_core, so it takes the whole 4-core runner the same way.
    # Measured 2026-10-17 on this lane: the 21 Gameplay Fixes scenes cost
    # og_test_game_core +72 s (77.5 s -> 149.0 s). Locally the 22 New
    # Specials scenes take 0.58 of the Gameplay Fixes time (5.2 s against
    # 8.9 s), so the binary is expected at about 115 s here (derived): 64 %
    # of the 180 s default, 27 % of 420.
    set_tests_properties(${OG_SPECIAL_SCENES_TESTS} PROPERTIES PROCESSORS 4)
    # The snapshot benchmark is also pure simulation compute. Its recorded
    # coverage time is 184 s, already beyond the inherited 180 s group
    # timeout, and a contended 4-core runner hit that ceiling while three
    # other tests were active. Reserve the runner as the sanitizer lane does
    # for the same binary, and retain the established 420 s hang ceiling.
    set_tests_properties(og_test_snapshot_benchmark PROPERTIES PROCESSORS 4)
    # These Lua-hooked deterministic simulations consume a full core budget
    # each. Coverage shard 3 overlapped court 826, the water stationarity
    # group and og_unit_sim on 2026-11-11; both 180-second entries timed out,
    # although the exact pair takes 48 seconds on an otherwise idle 4-core
    # coverage build. Reserve the runner without relaxing either hang ceiling.
    set_tests_properties(
        ${OG_MODES_WATER_TESTS} ${OG_BASKETBALL_COURT_TESTS}
        PROPERTIES PROCESSORS 4
    )
    # The coverage-instrumented network group includes live
    # WebSocket and relay transport tests. On GitHub's 4-core runners
    # it can exceed the coverage workflow timeout budget when CTest
    # schedules it beside other heavyweight binaries, so give it full
    # runner isolation in that lane.
    set_tests_properties(${OG_NETWORK_TESTS} PROPERTIES PROCESSORS 4)
endif()
if(ENABLE_COVERAGE)
    set_tests_properties(og_test_snapshot_benchmark PROPERTIES TIMEOUT 420)
    # Menu UI coverage still runs substantially slower on GitHub's
    # 4-core runners than it does locally, so match the dedicated
    # coverage workflow budget instead of leaving CTest at 300s here.
    set_tests_properties(${OG_GAME_CORE_TESTS} PROPERTIES TIMEOUT 420)
    set_tests_properties(${OG_SPECIAL_SCENES_TESTS} PROPERTIES TIMEOUT 420)
    set_tests_properties(${OG_LEVEL_TESTS} PROPERTIES TIMEOUT 420)
    set_tests_properties(${OG_VIEW_TESTS} PROPERTIES TIMEOUT 420)
    set_tests_properties(${OG_MENU_UI_TESTS} PROPERTIES TIMEOUT 420)
    set_tests_properties(og_test_picker PROPERTIES TIMEOUT 420)
    set_tests_properties(og_test_picker_network PROPERTIES TIMEOUT 420)
    set_tests_properties(${OG_SIM_TESTS} PROPERTIES TIMEOUT 600)
endif()

if(ENABLE_SANITIZERS OR VALIDATE_SERIALIZATION)
    # The gameplay suite now drives the full local transport path.
    # Validation mode round-trips every message and sanitizers magnify
    # the cost enough that the default 180s CTest budget is too tight.
    # Measured without the scene tests (2db210a0, 2026-10-17): 100 s on
    # the standard lane (24 % of 420), 203 s under ASan+UBSan (48 %), one
    # run each. The same tree varies by about 100 s between ASan+UBSan
    # runs (312 s and 418 s with the scenes in), so up to about 300 s
    # (72 %) is normal here and not a regression.
    set_tests_properties(${OG_GAME_CORE_TESTS} PROPERTIES TIMEOUT 420)
    # og_test_special_scenes: the New Specials and Gameplay Fixes scenes,
    # 43 scenes, 64 plays of the real game loop since each Gameplay Fixes
    # scene plays twice.
    # Measured 2026-10-17 locally: 14 s for the whole binary (New Specials
    # 5.2 s, Gameplay Fixes 8.9 s), 36 s under ASan+UBSan (6.5 s and
    # 28.9 s; a lower bound for CI: the nix shell compiles with -O2). On
    # CI the Gameplay Fixes scenes cost og_test_game_core +130 s on the
    # standard lane and +109 s and +215 s on two ASan+UBSan runs of the
    # same tree. Scaling the New Specials share by the local ratios
    # (0.58 plain, 0.22 under ASan+UBSan), the binary is expected at about
    # 205 s on the standard lane and 133-266 s under ASan+UBSan (derived).
    # Measured on the first CI run of the split (2026-10-17, PR #364):
    # 137 s on the standard lane, 311 s under ASan+UBSan and 72 s under
    # coverage, with og_test_game_core back at 98 s, 201 s and 79 s. 600
    # keeps the sanitizer run at about half the budget and gives the scenes
    # room to grow. 600 is the budget og_unit_sim already has below; a
    # genuine hang still trips well before the 60-minute job cap.
    set_tests_properties(${OG_SPECIAL_SCENES_TESTS} PROPERTIES TIMEOUT 600)
    # og_test_level_play: five headless plays of a 104-bot level, 2400
    # ticks each, every tick validated. Measured on its first CI run
    # (2026-10-19, PR #364, 0f6b6ed7): 167 s under ASan+UBSan, 93 % of the
    # default 180 s, against 27 s on the standard lane and 2 s locally. The
    # same budget as the scenes keeps that run under a third of it.
    set_tests_properties(og_test_level_play PROPERTIES TIMEOUT 600)
    # The network group includes the WebSocket, relay,
    # and multiplex transport suites. Serialization validation
    # round-trips every message there too, which can push CI's
    # generic 180s budget over the edge when CTest schedules it
    # beside the heavyweight integration binaries.
    #
    # Match the 600s budget the non-sanitizer (line ~2622) and coverage
    # (line ~2666) lanes already give this binary: the bundled at_12hz
    # loopback-websocket sync test is wall-clock-bound with a 90s
    # internal network_timeout, and under TSan's thread serialization a
    # stalled handshake waits that timeout out — 420s left no headroom
    # for even one stall on top of the sanitizer compute cost, so the
    # TSan lane timed out here while ci-test/coverage stayed green.
    set_tests_properties(${OG_NETWORK_TESTS} PROPERTIES
        PROCESSORS 2
        TIMEOUT 600
    )
    # og_unit_data bundles the campaign level suites, whose battle
    # smokes and calibration cases run many-tick headless sims. Under
    # ASan/UBSan plus serialization round-tripping (which re-serializes
    # every snapshot each tick) the group's cost multiplies ~30x, so it
    # ran ~6s in ci-test but overran the generic 180s CTest budget in
    # the sanitizer/validation lane. Give it headroom there (the
    # standard lane stays at the 180s default, where it is comfortable).
    # It reserved two cores as well while it was one entry of minutes; it
    # is sixteen entries now, the longest 10 s on the ASan lane at -O1
    # (GitHub run 43548613162, 2026-11-14), and each takes one core.
    set_tests_properties(${OG_UNIT_DATA_TESTS} PROPERTIES TIMEOUT 420)
endif()
if(ENABLE_SANITIZERS)
    # og_test_game_core, og_test_special_scenes and og_test_snapshot_benchmark
    # are pure compute on one thread. Each used to reserve the whole 4-core
    # runner (three cores for the benchmark), because at -O0 they ran for
    # minutes and timed out when CTest put them beside other heavy binaries.
    # The CI lane compiles at -O1 now (nix/native-ci.nix): their twelve
    # entries took 14 to 33 s each (GitHub run 43548613162, 2026-11-14),
    # a twelfth of their ceilings, and a reservation only left three cores
    # idle while one worked. They take the one core they use. The ceilings
    # stay where they were, so a build at -O0 is no worse off than it was.
    # The menu UI binary now spends enough time in redraw-heavy flows
    # that ASan/UBSan can push it past the generic 180s CTest budget
    # when GitHub's 4-core runners overlap it with the rest of the
    # integration batch. Run it alone in that lane and match the
    # timeout budget already used for the slower coverage variant.
    set_tests_properties(${OG_MENU_UI_TESTS} PROPERTIES
        PROCESSORS 4
        TIMEOUT 420
    )
    # The picker suite now exercises live WebSocket lobby setup and
    # end-to-end host/join handoff paths. Under ASan/UBSan it can hit
    # GitHub's generic 180-second budget when scheduled beside the
    # rest of the UI-heavy integration binaries.
    set_tests_properties(og_test_picker PROPERTIES
        PROCESSORS 3
        TIMEOUT 420
    )
    # The dedicated picker-network suite uses live WebSocket/relay
    # transports to cover the host/join lobby client paths. Under
    # ASan/UBSan it can stall only when CTest overlaps it with the
    # rest of the integration batch, so isolate it in that lane.
    set_tests_properties(og_test_picker_network PROPERTIES
        PROCESSORS 2
        TIMEOUT 420
        RUN_SERIAL TRUE
    )
    # The replay/benchmark binary now exercises honest end-to-end
    # client sync, which remains correct under ASan/UBSan but slows
    # down enough on GitHub's 4-core runners to trip the generic
    # 180-second test budget when scheduled alongside other heavy
    # integration binaries.
    set_tests_properties(og_test_snapshot_benchmark PROPERTIES TIMEOUT 420)
    # ASan/UBSan makes the view integration suite slow enough on
    # GitHub's shared runners to exceed CTest's generic 180s limit
    # when scheduled beside the other heavy integration binaries.
    set_tests_properties(${OG_VIEW_TESTS} PROPERTIES
        PROCESSORS 3
        TIMEOUT 420
    )
    # og_test_level hit the 180 s group default once in fifteen ASan+UBSan
    # runs (2026-10-27, a slow runner, median 143 s). It is not sliced like
    # og_test_parity: its editor flows remain in one group. Keep the existing
    # measured budget; scen99 now has an independent fixture producer.
    set_tests_properties(${OG_LEVEL_TESTS} PROPERTIES TIMEOUT 420)
endif()

set(OPENG_LAD_TEXT_SIM_EXEC_TIMEOUT 55)
set(OPENG_LAD_TEXT_SIM_CTEST_TIMEOUT 60)
if(ENABLE_SANITIZERS)
    # ASan/UBSan plus parallel load can push the headless text sim
    # past the normal 55s script timeout without indicating a hang.
    set(OPENG_LAD_TEXT_SIM_EXEC_TIMEOUT 120)
    set(OPENG_LAD_TEXT_SIM_CTEST_TIMEOUT 180)
endif()

add_test(NAME openglad_text_sim
    COMMAND ${CMAKE_COMMAND} -E env
        OPENGLAD_TEXT_TIMEOUT=${OPENG_LAD_TEXT_SIM_EXEC_TIMEOUT}
        ${CMAKE_SOURCE_DIR}/scripts/test_text_client.sh
        $<TARGET_FILE:openglad_text>
)
set_tests_properties(openglad_text_sim PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT ${OPENG_LAD_TEXT_SIM_CTEST_TIMEOUT}
)

# Free For All on the shipped modes campaign (scen850) through the same
# headless protocol harness (docs/ffa-design.md §12 integration paragraph).
add_test(NAME openglad_text_ffa
    COMMAND ${CMAKE_COMMAND} -E env
        OPENGLAD_TEXT_TIMEOUT=${OPENG_LAD_TEXT_SIM_EXEC_TIMEOUT}
        ${CMAKE_SOURCE_DIR}/scripts/test_text_client_ffa.sh
        $<TARGET_FILE:openglad_text>
)
set_tests_properties(openglad_text_ffa PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT ${OPENG_LAD_TEXT_SIM_CTEST_TIMEOUT}
)

# New Specials through the headless protocol: one level, crew and seed with
# the setting off and on; a faerie crew's census must differ, and each
# setting must repeat itself exactly. Driven by Python (a FATAL_ERROR
# requirement at configure), never a bare .sh COMMAND.
add_test(NAME openglad_text_new_specials
    COMMAND ${CMAKE_COMMAND} -E env
        OPENGLAD_TEXT_TIMEOUT=${OPENG_LAD_TEXT_SIM_EXEC_TIMEOUT}
        PYTHONDONTWRITEBYTECODE=1
        ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/scripts/test_text_client_new_specials.py
        $<TARGET_FILE:openglad_text>
)
set_tests_properties(openglad_text_new_specials PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT ${OPENG_LAD_TEXT_SIM_CTEST_TIMEOUT}
)

if(TARGET openglad_server)
    add_test(NAME openglad_server_cli
        COMMAND ${CMAKE_COMMAND} -E env
            bash
            ${CMAKE_SOURCE_DIR}/scripts/test_headless_server_cli.sh
            $<TARGET_FILE:openglad_server>
    )
    set_tests_properties(openglad_server_cli PROPERTIES
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        TIMEOUT 60
        RESOURCE_LOCK native_network_stack
    )

    if(CMAKE_GENERATOR MATCHES "Ninja")
        add_test(NAME openglad_server_link_no_sdl
            COMMAND ${CMAKE_COMMAND} -E env
                bash
                ${CMAKE_SOURCE_DIR}/scripts/test_headless_server_native_link.sh
                ${CMAKE_BINARY_DIR}
        )
        set_tests_properties(openglad_server_link_no_sdl PROPERTIES
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            TIMEOUT 60
        )
    endif()
endif()

add_test(NAME openglad_sdl_startup_error
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_sdl_startup_error.sh
        $<TARGET_FILE:openglad>
)
set_tests_properties(openglad_sdl_startup_error PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 60
)

# Issue #248: a boot that cannot create a renderer (SDL's Wayland backend has
# no software fallback) must fail loudly instead of running invisibly forever.
add_test(NAME openglad_sdl_renderer_failure
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_sdl_renderer_failure.sh
        $<TARGET_FILE:openglad>
)
set_tests_properties(openglad_sdl_renderer_failure PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 90
)

# openglad_demo is the only process that writes an openglad_demo Lua dump, and
# scripts/coverage/recorder_processes.txt names it. A ctest entry that is the
# sole producer of a manifest name may not be lane-gated: gate it and every
# lane that does not set the gate fails the population check instead of
# reporting coverage.
add_test(NAME openglad_demo_smoke
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_demo_smoke.sh
        $<TARGET_FILE:openglad_demo>
)
set_tests_properties(openglad_demo_smoke PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 120
)

# The knob contract (uncapped GPU overlay path, parse/clamp rules, the fatal
# vs non-fatal failure modes). Kept separate from openglad_demo_smoke so
# neither script's boot budget squeezes the other out of its TIMEOUT.
add_test(NAME openglad_demo_knobs
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_demo_knobs.sh
        $<TARGET_FILE:openglad_demo>
)
set_tests_properties(openglad_demo_knobs PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT 120
)

# #335: a scenario that ENDS inside openglad_demo must finish its session and
# restart the grid instead of blocking a worker on a modal nobody can click.
# Its own entry so the 720-tick match never squeezes the knobs budget; the
# TIMEOUT is sized from the coverage-lane measurement in the script header.
# Sanitizer builds run the sim several times slower (PR #345's ASan lane:
# 10.79 ticks/s, about 72 s for the full run); the script header records the
# measurement and the 2 x max sizing of both numbers.
if(ENABLE_SANITIZERS)
    set(OG_DEMO_RESTART_STANZA_TIMEOUT 150)
    set(OG_DEMO_RESTART_CTEST_TIMEOUT 300)
else()
    set(OG_DEMO_RESTART_STANZA_TIMEOUT 60)
    set(OG_DEMO_RESTART_CTEST_TIMEOUT 120)
endif()
add_test(NAME openglad_demo_restart
    COMMAND ${CMAKE_COMMAND} -E env
        OPENGLAD_DEMO_RESTART_TIMEOUT=${OG_DEMO_RESTART_STANZA_TIMEOUT}
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_demo_restart.sh
        $<TARGET_FILE:openglad_demo>
)
set_tests_properties(openglad_demo_restart PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    TIMEOUT ${OG_DEMO_RESTART_CTEST_TIMEOUT}
)

# parity_runner_smoke is the harness's only non-gtest binary: the goldens are
# captured through it and the mutation canary reads its exit code. Nothing
# else exercises its CLI, which is how it shipped happily writing stub dumps
# out of a bootstrap that had mounted no campaign.
add_test(NAME parity_runner_smoke_cli
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_parity_runner_smoke.sh
        $<TARGET_FILE:parity_runner_smoke>
)
set_tests_properties(parity_runner_smoke_cli PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 120
)

# The mutation canary's PLAN half: selection, pin grouping, the staged-packs
# precondition and the fixture preflight. Nothing here mutates a source file or
# builds anything — `--plan` is exactly "say what a run would do" — but it does
# briefly hide temp/scen/scen99.fss to prove the preflight names it, which is
# the same fixture the independent setup produces and parity consumes.
# Join the fixture lock so its temporary hide cannot race a replay.
add_test(NAME mutation_canary_plan_cli
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_mutation_canary_plan.sh
        $<TARGET_FILE:og_test_parity>
        $<TARGET_FILE:parity_runner_smoke>
)
set_tests_properties(mutation_canary_plan_cli PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    RESOURCE_LOCK source_scenario_fixtures
    FIXTURES_REQUIRED scenario99
    TIMEOUT 120
)

# The two build-gate scripts that scan whole directory roots
# (check_no_std_regex, check_vendor_leaks) are themselves only as good as the
# roots they find: GNU grep returns 2 for a missing root even when it printed a
# match, so an `if grep ...` verdict certified trees it never read. The self-test
# drives both gates over temp trees and pins all three exit codes — 0 clean,
# 1 violation (named), 2 cannot run. Unconditional: bash and the scripts are all
# it needs, and both gates are og_game_test dependencies (see :300), so a
# silently-blind gate is a silently-blind test build.
add_test(NAME check_script_roots_selftest
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_check_script_roots.sh
)
set_tests_properties(check_script_roots_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The build stamp's master rule (#508): only a master build (a commit on
# master's history, built from a tree with no uncommitted changes when git
# decides) shows the 2.<count> version. The script drives the real stamp
# generator (cmake -P cmake/GitHash.cmake) against throwaway repositories in
# every shape it must answer (on master, a commit on top, a branch, the
# workflows' ON/OFF, no origin/master, a shallow clone, no git, no commit,
# uncommitted changes on master) and checks that no call site outside
# src/core/version.cpp reads the bare number.
add_test(NAME og_version_stamp_selftest
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_version_stamp.sh
        ${CMAKE_COMMAND}
        ${CMAKE_SOURCE_DIR}
)
set_tests_properties(og_version_stamp_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# When a campaign archive is composed again (#625): a file deleted, added,
# renamed, changed, or put back with an older modification time composes it
# again, and a build with nothing changed composes nothing and re-runs
# nothing that reads the archive; a step that packs whole directories (the
# web build's preload link) runs again on the same changes. The script
# drives the real functions, og_add_glad_archive and og_add_input_list
# (cmake/OpenGladGladArchive.cmake), in a project of its own over a scratch
# tree in a temporary directory, with this build's cmake and generator, and
# lists the archive's members after every build.
# Unconditional: Python is a FATAL_ERROR requirement at configure.
add_test(NAME campaign_archive_rebuild
    COMMAND ${CMAKE_COMMAND} -E env
        PYTHONDONTWRITEBYTECODE=1
        ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/scripts/test_glad_archive_rebuild.py
        --cmake ${CMAKE_COMMAND}
        --generator ${CMAKE_GENERATOR}
        --make-program ${CMAKE_MAKE_PROGRAM}
        --source-root ${CMAKE_SOURCE_DIR}
)
set_tests_properties(campaign_archive_rebuild PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 120
)

# The heritage-comment audit (scripts/heritage_audit.py, run before every merge
# per the openglad-heritage-comments skill) reports which pre-2020 comment lines
# a branch deleted, and a silently degraded pass makes it under-report rather
# than fail: on PR #292 `git blame -C -C -C` alone found 19 of the 36 pre-2020
# lines, and the recipe that preceded this script filed every hunk of a DELETED
# file under the previous file. The self-test drives the whole pipeline over a
# synthetic four-commit repository with one row per failure class -- deleted
# file, a `|` inside the comment, a 2026 reflow that took the blame, a
# delete-and-restore that is in no pre-cutoff tree -- and pins the exact
# four-row ledger, so a pass that stops running is a red test and not a shorter
# report. Needs no history depth of its own (CI clones are shallow) and runs in
# about two seconds. Guarded on the interpreter like lint_scenario_facts_selftest
# below: the else branch fails naming the interpreter it could not find instead
# of vanishing quietly.
if(Python3_Interpreter_FOUND)
    add_test(NAME heritage_audit_selftest
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/heritage_audit.py
            --self-test
    )
else()
    add_test(NAME heritage_audit_selftest
        COMMAND ${CMAKE_COMMAND} -E echo
            "heritage_audit_selftest: this self-test needs a Python 3 interpreter and none was found at configure time. Install Python 3 and reconfigure."
    )
    set_tests_properties(heritage_audit_selftest PROPERTIES
        FAIL_REGULAR_EXPRESSION "needs a Python 3 interpreter"
    )
endif()
set_tests_properties(heritage_audit_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The parity table lint runs eleven rules, nine of them inline loops inside
# run_lint(), and its own OK line cannot tell you one of them stopped running:
# a rule dropped from the concatenation at the end of run_lint() leaves the
# lint saying OK on the real table just as loudly as before. `--self-test`
# drives every rule over synthetic tables in a temp repo root and pins the
# exact (rc, stdout, stderr) of each verdict, plus the 0/1/2 exit contract --
# exact, because an "at least one error" expectation stays green while a
# broken rule says nothing and a neighbour speaks for it. Guarded on the
# interpreter rather than registered unconditionally: the script is executable
# with a python3 shebang, so an empty ${Python3_EXECUTABLE} would silently
# fall back to whatever python3 is on PATH, and the else branch fails naming
# the interpreter it could not find instead of vanishing quietly.
if(Python3_Interpreter_FOUND)
    add_test(NAME lint_scenario_facts_selftest
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/parity/lint_scenario_facts.py
            --self-test
    )
else()
    add_test(NAME lint_scenario_facts_selftest
        COMMAND ${CMAKE_COMMAND} -E echo
            "lint_scenario_facts_selftest: this self-test needs a Python 3 interpreter and none was found at configure time. Install Python 3 and reconfigure."
    )
    set_tests_properties(lint_scenario_facts_selftest PROPERTIES
        FAIL_REGULAR_EXPRESSION "needs a Python 3 interpreter"
    )
endif()
set_tests_properties(lint_scenario_facts_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The campaign seed tables (scripts/calibration/seed_table.py) judge a
# level's change by the mean of its per-seed differences and their paired
# standard error. `--self-test` runs those formulas on fixed lists with
# hand-worked answers, the two-lists rule on lists that disagree, and the
# playtest reader on a three-line file, and fails on any mismatch. The
# same interpreter guard as the parity lint's self-test above: a bare
# script path as the command hangs the Windows lane, and an empty
# ${Python3_EXECUTABLE} fails naming the missing interpreter.
if(Python3_Interpreter_FOUND)
    add_test(NAME calibration_seed_table_selftest
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/calibration/seed_table.py
            --self-test
    )
else()
    add_test(NAME calibration_seed_table_selftest
        COMMAND ${CMAKE_COMMAND} -E echo
            "calibration_seed_table_selftest: this self-test needs a Python 3 interpreter and none was found at configure time. Install Python 3 and reconfigure."
    )
    set_tests_properties(calibration_seed_table_selftest PROPERTIES
        FAIL_REGULAR_EXPRESSION "needs a Python 3 interpreter"
    )
endif()
set_tests_properties(calibration_seed_table_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# Every branch point in src/gameplay and the class-pack Lua carries a
# semantics comment above it (docs/sim-semantics.md): a rule naming the tests
# that assert it, or a plumbing line saying why there is nothing to assert.
# The check fails on a branch line no comment covers, a line two comments
# cover, a comment that covers no branch, a cited TEST or parity row that does
# not exist or is disabled, a rule that names no test (and is neither
# deferred to an issue nor unreachable with a reason), and a comment that
# breaks the grammar. Its self-test builds small trees in a temp dir and pins
# every verdict and count exactly.
if(Python3_Interpreter_FOUND)
    add_test(NAME semantics_selftest
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/semantics/check_semantics.py
            --self-test
    )
    add_test(NAME semantics_check
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/semantics/check_semantics.py
            --repo ${CMAKE_SOURCE_DIR}
    )
else()
    foreach(_og_sem_test semantics_selftest semantics_check)
        add_test(NAME ${_og_sem_test}
            COMMAND ${CMAKE_COMMAND} -E echo
                "${_og_sem_test}: this check needs a Python 3 interpreter and none was found at configure time. Install Python 3 and reconfigure."
        )
        set_tests_properties(${_og_sem_test} PROPERTIES
            FAIL_REGULAR_EXPRESSION "needs a Python 3 interpreter"
        )
    endforeach()
endif()
set_tests_properties(semantics_selftest semantics_check PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The counter box's wave row was renamed in PR #292 (0464c673) and the prose
# that named it by the old label was left pointing at a row that no longer
# exists -- in campaign READMEs, mapgen comments and test comments, three of
# them with the label wrapped across a line break where no grep could see it.
# check_retired_hud_labels keeps the old label retired; its self-test drives
# the gate over temp trees and pins the wrap-aware match, the allowlist's
# count arms and all three exit codes (0 clean, 1 violation named by
# path:line, 2 cannot run). A ctest entry rather than a build dependency:
# READMEs and skills are not build inputs, so there is nothing to hang them
# off, and check_script_roots_selftest above is the precedent for a bash-only
# entry. Unconditional -- bash and the scripts are all either one needs.
add_test(NAME check_retired_hud_labels
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/check_retired_hud_labels.sh
)
set_tests_properties(check_retired_hud_labels PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

add_test(NAME check_retired_hud_labels_selftest
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_check_retired_hud_labels.sh
)
set_tests_properties(check_retired_hud_labels_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The other prose gate, and deliberately a second script rather than more rows
# in the one above: check_retired_hud_labels asks "is this retired NAME still
# spelled anywhere", while check_retired_phrases asks "does this sentence still
# state a fact PR #292 made false". The rules differ in what excuses a hit --
# the label gate carries a per-path count allowlist for historical mentions;
# this one accepts a hit only where the block also carries a dated
# `**Update (YYYY-MM-DD, PR #N):**`, `[SUPERSEDED` or `**Superseded (` note, so
# a dated design snapshot keeps its text and a living doc gets rewritten. Their
# tables are disjoint (scripts/retired_phrases.txt does not carry the wave-row
# label; that gate owns it), which is what keeps the two from being twins.
# A ctest entry, not an og_interface dependency: prose is not a build input,
# and a gate that rescans every campaign README on each configure of a library
# would be paid for on every build. .github/workflows/test.yml runs on
# pull_request with no paths filter, so a docs-only PR still runs both entries.
add_test(NAME check_retired_phrases
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/check_retired_phrases.sh
)
set_tests_properties(check_retired_phrases PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The self-test is what keeps the table honest: it plants every row's own
# sample in a temp tree and demands a hit for each, so a regex that rots (or
# that mawk cannot compile) reds here instead of leaving the gate quietly
# toothless on a clean tree.
add_test(NAME check_retired_phrases_selftest
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_check_retired_phrases.sh
)
set_tests_properties(check_retired_phrases_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# The old-game commit gate's teeth, on a temp repository: an unpushed port, an
# unlisted old-game src/ commit, a port beyond the pin, table drift, malformed
# cells, and the SKIPPED-locally / required-in-CI split for an absent ref and
# an unknown sha. See the script header.
add_test(NAME check_parity_companion_refs_selftest
    COMMAND ${CMAKE_COMMAND} -E env
        bash
        ${CMAKE_SOURCE_DIR}/scripts/test_check_parity_companion_refs.sh
)
set_tests_properties(check_parity_companion_refs_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# Same duty for the escape-tail gate, whose verdicts are a parse rather than a
# grep: the synthetic cases pin all three exit codes (0 clean, 1 twin
# named by path:line and the id it presses, 2 cannot run) and, just as
# importantly, pin the two shapes that must NOT be called twins -- a bounded
# wait with no press, and the clock-bounded click ladder that belongs to
# tests/test_click_ladder.h. A gate that flagged those would be reverted
# within a week and the rule would go unenforced again. Unconditional: Python
# is a FATAL_ERROR requirement at configure (CMakeLists.txt), and
# check_escape_tail_twins is an og_game_test dependency, so a gate gone blind
# is a test build gone blind.
add_test(NAME check_escape_tail_twins_selftest
    COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/scripts/check_escape_tail_twins.py --self-test
)
set_tests_properties(check_escape_tail_twins_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

add_test(NAME openglad_text_picker_interactive
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/test_text_picker_interactive.sh $<TARGET_FILE:openglad_text>
)
set_tests_properties(openglad_text_picker_interactive PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

add_test(NAME openglad_text_unsupported
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/test_text_client_unsupported.sh $<TARGET_FILE:openglad_text>
)
set_tests_properties(openglad_text_unsupported PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

add_test(NAME emscripten_build_test
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/test_emscripten_build.sh
)
set_tests_properties(emscripten_build_test PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    LABELS "emscripten;build"
    TIMEOUT 300
    SKIP_RETURN_CODE 77
)

# The ability icon generator's gates and grid refusals, each on a grid built to
# break it (an opaque block, an edge-hugging L, a cross on all four edges with
# and without its waiver, seventeen colours, one index per forbidden band, the
# first prototype's grey LUT that melted the teleport blue into the slot fill,
# and every malformed grid), plus the LUT values the design pins. Guarded on
# the interpreter like heritage_audit_selftest.
if(Python3_Interpreter_FOUND)
    add_test(NAME ability_icons_generator_selftest
        COMMAND ${CMAKE_COMMAND} -E env
            PYTHONDONTWRITEBYTECODE=1
            ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/ability_icons/generate.py
            --self-test
    )
else()
    add_test(NAME ability_icons_generator_selftest
        COMMAND ${CMAKE_COMMAND} -E echo
            "ability_icons_generator_selftest: this self-test needs a Python 3 interpreter and none was found at configure time. Install Python 3 and reconfigure."
    )
    set_tests_properties(ability_icons_generator_selftest PROPERTIES
        FAIL_REGULAR_EXPRESSION "needs a Python 3 interpreter"
    )
endif()
set_tests_properties(ability_icons_generator_selftest PROPERTIES
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    TIMEOUT 60
)

# Lock-free coverage counters confine every instrumented process to ONE CPU
# (CMakeLists.txt, "Counter updates"), children included, so an entry can
# never use more than one core however many it reserves: the PROCESSORS
# reservations above this point are for the lanes that are not confined.
# Here CTest hands each running entry a core of its own (PROCESSOR_AFFINITY
# takes it out of the pool until the entry ends), the confinement keeps the
# process on it, and four entries on a 4-core runner neither share a core
# nor leave one idle. RUN_SERIAL entries still run alone. This is the last
# statement of the file on purpose: it names every test declared above.
if(OG_COVERAGE_ONE_CPU_COUNTERS)
    get_property(og_every_test DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY TESTS)
    set_tests_properties(${og_every_test} PROPERTIES
        PROCESSORS 1
        PROCESSOR_AFFINITY ON
    )
endif()
