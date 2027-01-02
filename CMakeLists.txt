cmake_minimum_required(VERSION 3.24)
project(MW34Recomp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build configuration" FORCE)
endif()

option(MW34_WARNINGS_AS_ERRORS "Treat project compiler warnings as errors" ON)
option(MW34_ENABLE_CLANG_TIDY "Run clang-tidy while compiling" OFF)
if(MW34_ENABLE_CLANG_TIDY)
    if(NOT CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
        message(FATAL_ERROR "MW34_ENABLE_CLANG_TIDY requires a Ninja or Makefiles generator")
    endif()
    find_program(MW34_CLANG_TIDY clang-tidy REQUIRED)
    set(CMAKE_CXX_CLANG_TIDY "${MW34_CLANG_TIDY}")
endif()

include(cmake/Warnings.cmake)
add_subdirectory(runtime)
mw34_warnings(mw34_runtime)

include(CTest)
if(BUILD_TESTING)
    add_executable(mw34_retained_texture_cache_tests tests/retained_texture_cache_tests.cpp)
    target_link_libraries(mw34_retained_texture_cache_tests PRIVATE mw34_runtime)
    mw34_warnings(mw34_retained_texture_cache_tests)
    add_test(NAME retained_texture_cache COMMAND mw34_retained_texture_cache_tests)

    add_executable(mw34_runtime_tests tests/runtime_tests.cpp)
    target_link_libraries(mw34_runtime_tests PRIVATE mw34_runtime)
    mw34_warnings(mw34_runtime_tests)
    add_test(NAME runtime COMMAND mw34_runtime_tests)

    add_executable(mw34_mfc_receiver_tests tests/mfc_receiver_tests.cpp)
    target_link_libraries(mw34_mfc_receiver_tests PRIVATE mw34_runtime)
    mw34_warnings(mw34_mfc_receiver_tests)
    add_test(NAME mfc_receiver_lifecycle COMMAND mw34_mfc_receiver_tests)

    add_executable(mw34_joystick_selection_tests tools/remaster-launcher/test_joystick_selection.cpp)
    target_include_directories(mw34_joystick_selection_tests PRIVATE "${PROJECT_SOURCE_DIR}/tools/remaster-launcher")
    mw34_warnings(mw34_joystick_selection_tests)
    add_test(NAME joystick_selection COMMAND mw34_joystick_selection_tests)

    add_executable(mw34_heap_partition_tests tools/remaster-launcher/test_heap_partitions.cpp)
    target_compile_definitions(mw34_heap_partition_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    mw34_warnings(mw34_heap_partition_tests)
    add_test(NAME heap_partitions COMMAND mw34_heap_partition_tests)

    find_package(Threads REQUIRED)
    add_executable(mw34_render_queue_tests tools/remaster-launcher/test_render_queue.cpp)
    target_link_libraries(mw34_render_queue_tests PRIVATE Threads::Threads)
    mw34_warnings(mw34_render_queue_tests)
    add_test(NAME render_queue COMMAND mw34_render_queue_tests)

    add_executable(mw34_owned_arm_damage_tests tests/owned_arm_damage_tests.cpp)
    mw34_warnings(mw34_owned_arm_damage_tests)
    add_test(NAME owned_arm_damage COMMAND mw34_owned_arm_damage_tests)

    add_executable(mw34_weapon_visuals_tests tests/weapon_visuals_tests.cpp)
    mw34_warnings(mw34_weapon_visuals_tests)
    add_test(NAME weapon_visuals COMMAND mw34_weapon_visuals_tests)
    add_executable(mw34_donor_retarget_tests tools/remaster-launcher/test_donor_retarget.cpp)
    mw34_warnings(mw34_donor_retarget_tests)
    add_test(NAME donor_retarget COMMAND mw34_donor_retarget_tests)

    add_executable(mw34_material_normal_tests tools/remaster-launcher/test_material_normals.cpp)
    target_include_directories(mw34_material_normal_tests PRIVATE "${PROJECT_SOURCE_DIR}/runtime/graphics")
    target_compile_definitions(mw34_material_normal_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    mw34_warnings(mw34_material_normal_tests)
    add_test(NAME material_normals COMMAND mw34_material_normal_tests)
    add_test(NAME material_normals_disabled COMMAND mw34_material_normal_tests --maps-off)
    add_test(NAME world_normal_pages COMMAND mw34_material_normal_tests --world-pages)
    add_test(NAME world_normal_pages_disabled COMMAND mw34_material_normal_tests --world-pages-off)

    add_executable(mw34_surface_material_tests tools/remaster-launcher/test_surface_materials.cpp)
    target_include_directories(mw34_surface_material_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/tools/m4-crt-heap-carry/host"
        "${PROJECT_SOURCE_DIR}/runtime/graphics")
    target_compile_definitions(mw34_surface_material_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    mw34_warnings(mw34_surface_material_tests)
    add_test(NAME surface_materials COMMAND mw34_surface_material_tests)

    add_library(mw34_normal_hash SHARED tools/remaster-launcher/normal_hash.cpp)
    target_include_directories(mw34_normal_hash PRIVATE "${PROJECT_SOURCE_DIR}/runtime/graphics")
    target_compile_definitions(mw34_normal_hash PRIVATE _CRT_SECURE_NO_WARNINGS)
    mw34_warnings(mw34_normal_hash)

    add_executable(mw34_menu_wave_tests tools/remaster-launcher/test_menu_wave.cpp)
    target_include_directories(mw34_menu_wave_tests PRIVATE "${PROJECT_SOURCE_DIR}/runtime/graphics")
    mw34_warnings(mw34_menu_wave_tests)
    add_test(NAME menu_wave COMMAND mw34_menu_wave_tests)

    add_executable(mw34_surface_access_history_tests
        tools/remaster-launcher/test_surface_access_history.cpp)
    target_compile_definitions(mw34_surface_access_history_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    mw34_warnings(mw34_surface_access_history_tests)
    add_test(NAME surface_access_history COMMAND mw34_surface_access_history_tests)

    add_executable(mw34_deferred_source_tests tools/remaster-launcher/test_deferred_source.cpp)
    mw34_warnings(mw34_deferred_source_tests)
    add_test(NAME deferred_source_provenance COMMAND mw34_deferred_source_tests)

    add_executable(mw34_owned_emission_tests tools/remaster-launcher/test_owned_emission.cpp)
    # effect_lighting.hpp stable-sorts 16-byte-aligned lights. MSVC before 14.51 (the CI
    # runner has 14.44) rejects that unless the correct extended alignment is confirmed;
    # see tools/m4-crt-heap-carry/HOST_BUILD.md.
    target_compile_definitions(mw34_owned_emission_tests PRIVATE _CRT_SECURE_NO_WARNINGS
                                                                 _ENABLE_EXTENDED_ALIGNED_STORAGE)
    mw34_warnings(mw34_owned_emission_tests)
    add_test(NAME owned_emission_contract COMMAND mw34_owned_emission_tests)

    if(WIN32)
        add_executable(mw34_native_stage_fixture tests/native_stage_fixture.cpp)
        target_link_libraries(mw34_native_stage_fixture PRIVATE mw34_normal_hash)
        mw34_warnings(mw34_native_stage_fixture)

        add_executable(mw34_local_cd_audio_tests tests/local_cd_audio_tests.cpp)
        target_include_directories(mw34_local_cd_audio_tests PRIVATE "${PROJECT_SOURCE_DIR}/runtime")
        target_compile_definitions(mw34_local_cd_audio_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(mw34_local_cd_audio_tests PRIVATE winmm user32)
        mw34_warnings(mw34_local_cd_audio_tests)
        add_test(NAME local_cd_audio_failures COMMAND mw34_local_cd_audio_tests)

        add_executable(mw34_directinput_caps_tests tests/directinput_caps_tests.cpp)
        target_include_directories(mw34_directinput_caps_tests PRIVATE "${PROJECT_SOURCE_DIR}/runtime")
        mw34_warnings(mw34_directinput_caps_tests)
        add_test(NAME directinput_force_feedback_hidden COMMAND mw34_directinput_caps_tests)
    endif()

    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    add_test(NAME firepoint_studio
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/muzzle-marker-studio/tests -p test_firepoint_pack.py -v)
    set_tests_properties(firepoint_studio PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME mech_emission_studio
        COMMAND "${Python3_EXECUTABLE}" -B
            "${PROJECT_SOURCE_DIR}/games/mw3/mod-tools/tests/test_mech_emission.py")
    add_test(NAME installed_runtime_preparation
        COMMAND "${Python3_EXECUTABLE}" -B
            "${PROJECT_SOURCE_DIR}/tools/remaster-launcher/test_installed_runtime.py")
    add_test(NAME surface_access_host_wiring
        COMMAND "${Python3_EXECUTABLE}" -B
            "${PROJECT_SOURCE_DIR}/tools/remaster-launcher/test_surface_access_history.py")
    add_test(NAME native_host_build_metadata
        COMMAND "${Python3_EXECUTABLE}" -B
            "${PROJECT_SOURCE_DIR}/tools/m4-crt-heap-carry/test_host_build.py")
    add_test(NAME surface_materials_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/remaster-launcher -p test_surface_materials.py -v)
    set_tests_properties(surface_materials_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME generate_surface_heights_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/remaster-launcher -p test_generate_surface_heights.py -v)
    set_tests_properties(generate_surface_heights_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME mw3_re_launch_plan_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/remaster-launcher -p test_mw3_re_launch.py -v)
    set_tests_properties(mw3_re_launch_plan_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME arena_benchmark_launcher_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/benchmark -p test_run.py)
    set_tests_properties(arena_benchmark_launcher_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME arena_benchmark_tools_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/benchmark/tests -v)
    set_tests_properties(arena_benchmark_tools_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME owned_visuals_python
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tools/remaster-launcher -p "test_owned*.py" -v)
    set_tests_properties(owned_visuals_python PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME binary_tools
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_binary_tools.py -v)
    set_tests_properties(binary_tools PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME release_and_mod_tools
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_release_tools.py -v)
    set_tests_properties(release_and_mod_tools PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    # Always exercise dedicated-builder refusal without original assets. The
    # positive native matrix additionally runs when its explicit stock/runtime
    # environment inputs are supplied by a qualified local test run.
    add_test(NAME complete_mech_source_builder
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p test_complete_mech_builder.py -v)
    set_tests_properties(complete_mech_source_builder PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME mech_model_tools
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p "test_mech_*.py" -v)
    set_tests_properties(mech_model_tools PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME skin_builder
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p test_skin_builder.py -v)
    set_tests_properties(skin_builder PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME studio_bridge
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p "test_studio_bridge*.py" -v)
    set_tests_properties(studio_bridge PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME welded_terrain_export
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p test_welded_terrain.py -v)
    set_tests_properties(welded_terrain_export PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME map_pack_world
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p "test_map_pack_*.py" -v)
    set_tests_properties(map_pack_world PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME pack_builder
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p test_pack_builder.py -v)
    set_tests_properties(pack_builder PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    # Without test_config_paths, which needs an installed game.
    add_test(NAME studio_packager
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -t games/mw3/mod-tools/tests -p test_packager.py
            -k test_package_studio -k test_extracted -k test_programs -v)
    set_tests_properties(studio_packager PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/games/mw3/mod-tools")
    add_test(NAME terrain_detail_carving
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
            -s games/mw3/mod-tools/tests -p test_terrain_detail.py -v)
    set_tests_properties(terrain_detail_carving PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME pirates_moon_target_isolation
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_pirates_moon.py -v)
    set_tests_properties(pirates_moon_target_isolation PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME asset_tools
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p "test_asset*.py" -v)
    set_tests_properties(asset_tools PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME style_tools
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_style_tools.py -v)
    set_tests_properties(style_tools PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME function_table
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_function_table.py -v)
    set_tests_properties(function_table PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME in_game_hook_evidence
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_in_game_hook.py -v)
    set_tests_properties(in_game_hook_evidence PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME pr_conventions
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_pr_conventions.py -v)
    set_tests_properties(pr_conventions PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME board_check
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_board_check.py -v)
    set_tests_properties(board_check PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

    add_test(NAME openai_automation
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p "test_openai_automation*.py" -v)
    set_tests_properties(openai_automation PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME api_pr_review
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_api_pr_review.py -v)
    set_tests_properties(api_pr_review PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME game_monitor
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_game_monitor.py -v)
    set_tests_properties(game_monitor PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME game_monitor_invalid_handle
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_monitor_invalid_handle.py -v)
    set_tests_properties(game_monitor_invalid_handle PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME mw3_comparison_controls
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_mw3_comparison.py -v)
    set_tests_properties(mw3_comparison_controls PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME host_adapter_controls
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests -p test_host_adapter.py -v)
    set_tests_properties(host_adapter_controls PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME agent_files
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_agent_files.py -v)
    set_tests_properties(agent_files PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    add_test(NAME check_command
        COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover -s tests -p test_check_command.py -v)
    set_tests_properties(check_command PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
endif()

find_program(MW34_CLANG_FORMAT clang-format)
if(MW34_CLANG_FORMAT)
    file(GLOB_RECURSE MW34_FORMAT_FILES CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/runtime/*.hpp" "${PROJECT_SOURCE_DIR}/runtime/*.cpp"
        "${PROJECT_SOURCE_DIR}/tests/*.cpp")
    list(FILTER MW34_FORMAT_FILES EXCLUDE REGEX "/runtime/mw3-re/")
    add_custom_target(format
        COMMAND "${MW34_CLANG_FORMAT}" -i ${MW34_FORMAT_FILES}
        VERBATIM)
    add_custom_target(format-check
        COMMAND "${MW34_CLANG_FORMAT}" --dry-run --Werror ${MW34_FORMAT_FILES}
        VERBATIM)
endif()
