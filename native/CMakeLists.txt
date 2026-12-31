cmake_minimum_required(VERSION 3.21)
project(DollyNative VERSION 0.5.3 LANGUAGES C CXX)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
endif()

# Native interpolation tests also build on Linux/macOS. The game bridge is an
# x64 Windows DLL and is deliberately absent from non-Windows targets.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(MSVC AND NOT CMAKE_C_COMPILER_LAUNCHER AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    add_compile_options(/MP)
endif()

add_library(dolly_path STATIC src/dolly_path.cpp src/dolly_effects.cpp src/dolly_attach.cpp
    src/dolly_visualization.cpp src/dolly_bone_picker.cpp src/dolly_hero_portrait.cpp
    src/dolly_object_picker.cpp src/dolly_viewport_pick.cpp src/dolly_cinema.cpp
    src/dolly_pov_smooth.cpp)
target_include_directories(dolly_path PUBLIC include)
if(WIN32)
    target_link_libraries(dolly_path PUBLIC windowscodecs ole32)
endif()
add_library(dolly_optical_sampler STATIC src/dolly_optical_sampler.cpp)
target_include_directories(dolly_optical_sampler PUBLIC include)
add_library(dolly_depth STATIC src/dolly_depth.cpp)
target_include_directories(dolly_depth PUBLIC include)
target_link_libraries(dolly_depth PUBLIC dolly_optical_sampler)

# Vendored pure-C libdeflate (MIT) and OpenEXRCore (BSD-3-Clause) under third_party/
# for scene-linear HDR RGBA16F, multi-part AOV, ZIP16/PIZ, and tiled EXR output.
set(DOLLY_LIBDEFLATE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libdeflate")
set(DOLLY_OPENEXR_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/openexr_core")
add_library(dolly_libdeflate STATIC
    "${DOLLY_LIBDEFLATE_DIR}/lib/adler32.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/crc32.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/deflate_compress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/deflate_decompress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/gzip_compress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/gzip_decompress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/utils.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/zlib_compress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/zlib_decompress.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/x86/cpu_features.c"
    "${DOLLY_LIBDEFLATE_DIR}/lib/arm/cpu_features.c")
target_include_directories(dolly_libdeflate PUBLIC "${DOLLY_LIBDEFLATE_DIR}")
if(MSVC)
    target_compile_options(dolly_libdeflate PRIVATE /W0)
endif()

add_library(dolly_openexr_core STATIC
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_rle.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_zip.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_pxr24.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_b44.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_b44_table.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_piz.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_dwa.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_huf.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/attributes.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/string.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/string_vector.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/float_vector.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/channel_list.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/opaque.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/preview.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/base.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/context.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/memory.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/internal_structs.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/part.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/part_attr.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/std_attr.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/parse_header.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/write_header.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/chunk.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/coding.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/compression.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/decoding.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/encoding.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/pack.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/unpack.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/validation.c"
    "${DOLLY_OPENEXR_CORE_DIR}/src/debug.c")
target_include_directories(dolly_openexr_core PUBLIC
    "${DOLLY_OPENEXR_CORE_DIR}/src"
    "${DOLLY_OPENEXR_CORE_DIR}/config")
target_link_libraries(dolly_openexr_core PUBLIC dolly_libdeflate)
if(MSVC)
    target_compile_options(dolly_openexr_core PRIVATE /W0)
    target_compile_definitions(dolly_openexr_core PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_library(dolly_exr_writer STATIC src/dolly_exr_writer.cpp)
target_include_directories(dolly_exr_writer PUBLIC include)
target_link_libraries(dolly_exr_writer PUBLIC dolly_openexr_core)
target_link_libraries(dolly_depth PUBLIC dolly_exr_writer)
if(MSVC)
    target_compile_options(dolly_exr_writer PRIVATE /W4 /EHsc /permissive-)
endif()

add_library(dolly_map_grid STATIC src/dolly_map_grid.cpp)
target_include_directories(dolly_map_grid PUBLIC include)
if(WIN32)
    target_link_libraries(dolly_map_grid PUBLIC windowscodecs ole32)
endif()
if(MSVC)
    target_compile_options(dolly_map_grid PRIVATE /W4 /EHsc /permissive-)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(relief_cvar_tests tests/relief_cvar_tests.cpp)
    target_include_directories(relief_cvar_tests PRIVATE include)
    add_test(NAME native_relief_cvar_tests COMMAND relief_cvar_tests)
    add_executable(replay_events_tests tests/replay_events_tests.cpp)
    target_include_directories(replay_events_tests PRIVATE include)
    add_test(NAME native_replay_events_tests COMMAND replay_events_tests)
    add_executable(replay_stream_tests tests/replay_stream_tests.cpp src/dolly_replay_stream.cpp)
    target_include_directories(replay_stream_tests PRIVATE include)
    if(MSVC)
        target_compile_options(replay_stream_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_replay_stream_tests COMMAND replay_stream_tests)
    add_executable(replay_lift_tests tests/replay_lift_tests.cpp src/dolly_replay_lift.cpp)
    target_include_directories(replay_lift_tests PRIVATE include)
    target_link_libraries(replay_lift_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(replay_lift_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_replay_lift_tests COMMAND replay_lift_tests)
    add_executable(live_take_tests tests/live_take_tests.cpp src/dolly_live_take.cpp src/dolly_replay_lift.cpp)
    target_include_directories(live_take_tests PRIVATE include)
    target_link_libraries(live_take_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(live_take_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_live_take_tests COMMAND live_take_tests)
    add_executable(reviewed_contract_tests tests/reviewed_contract_tests.cpp)
    target_include_directories(reviewed_contract_tests PRIVATE include src)
    add_test(NAME native_reviewed_contract_tests COMMAND reviewed_contract_tests)
    add_executable(definitions_tests tests/definitions_tests.cpp)
    target_include_directories(definitions_tests PRIVATE src)
    add_test(NAME native_definitions_tests COMMAND definitions_tests)
    add_executable(capability_tests tests/capability_tests.cpp)
    target_include_directories(capability_tests PRIVATE include)
    add_test(NAME native_capability_tests COMMAND capability_tests)
    add_executable(follow_anchor_tests tests/follow_anchor_tests.cpp)
    target_include_directories(follow_anchor_tests PRIVATE include)
    add_test(NAME native_follow_anchor_tests COMMAND follow_anchor_tests)
    find_package(Threads REQUIRED)
    add_executable(player_producer_tests tests/player_producer_tests.cpp)
    target_include_directories(player_producer_tests PRIVATE include)
    target_link_libraries(player_producer_tests PRIVATE Threads::Threads)
    add_test(NAME native_player_producer_tests COMMAND player_producer_tests)
    add_executable(player_capture_lifecycle_tests tests/player_capture_lifecycle_tests.cpp)
    target_include_directories(player_capture_lifecycle_tests PRIVATE include)
    add_test(NAME native_player_capture_lifecycle_tests COMMAND player_capture_lifecycle_tests)
    add_executable(path_tests tests/path_tests.cpp)
    target_link_libraries(path_tests PRIVATE dolly_path)
    add_test(NAME native_path_tests COMMAND path_tests)
    add_executable(effect_tests tests/effect_tests.cpp)
    target_link_libraries(effect_tests PRIVATE dolly_path)
    add_test(NAME native_effect_tests COMMAND effect_tests)
    add_executable(flight_tests tests/flight_tests.cpp)
    target_link_libraries(flight_tests PRIVATE dolly_path)
    add_test(NAME native_flight_tests COMMAND flight_tests)
    add_executable(lite_policy_tests tests/lite_policy_tests.cpp)
    target_link_libraries(lite_policy_tests PRIVATE dolly_path)
    add_test(NAME native_lite_policy_tests COMMAND lite_policy_tests)
    add_executable(attach_tests tests/attach_tests.cpp)
    target_link_libraries(attach_tests PRIVATE dolly_path)
    target_compile_definitions(attach_tests PRIVATE
        DOLLY_ATTACH_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/attach-shot.bin")
    add_test(NAME native_attach_tests COMMAND attach_tests)
    add_executable(visualization_tests tests/visualization_tests.cpp)
    target_link_libraries(visualization_tests PRIVATE dolly_path)
    add_test(NAME native_visualization_tests COMMAND visualization_tests)
    add_executable(bone_picker_tests tests/bone_picker_tests.cpp)
    target_link_libraries(bone_picker_tests PRIVATE dolly_path)
    add_test(NAME native_bone_picker_tests COMMAND bone_picker_tests)
    add_executable(object_picker_tests tests/object_picker_tests.cpp)
    target_link_libraries(object_picker_tests PRIVATE dolly_path)
    add_test(NAME native_object_picker_tests COMMAND object_picker_tests)
    add_executable(scrub_math_tests tests/scrub_math_tests.cpp)
    target_link_libraries(scrub_math_tests PRIVATE dolly_path)
    add_test(NAME native_scrub_math_tests COMMAND scrub_math_tests)
    add_executable(hero_portrait_tests tests/hero_portrait_tests.cpp)
    target_link_libraries(hero_portrait_tests PRIVATE dolly_path)
    add_test(NAME native_hero_portrait_tests COMMAND hero_portrait_tests)
    add_executable(replay_clock_tests tests/replay_clock_tests.cpp)
    target_include_directories(replay_clock_tests PRIVATE include)
    add_test(NAME native_replay_clock_tests COMMAND replay_clock_tests)
    add_executable(panorama_clock_tests tests/panorama_clock_tests.cpp)
    target_include_directories(panorama_clock_tests PRIVATE include)
    add_test(NAME native_panorama_clock_tests COMMAND panorama_clock_tests)
    add_executable(team_colors_tests tests/team_colors_tests.cpp)
    target_include_directories(team_colors_tests PRIVATE include)
    add_test(NAME native_team_colors_tests COMMAND team_colors_tests)
    add_executable(video_math_tests tests/video_math_tests.cpp)
    target_include_directories(video_math_tests PRIVATE include)
    add_test(NAME native_video_math_tests COMMAND video_math_tests)
    add_executable(collab_wire_tests tests/collab_wire_tests.cpp)
    target_include_directories(collab_wire_tests PRIVATE include)
    add_test(NAME native_collab_wire_tests COMMAND collab_wire_tests)
    add_executable(fx_filter_tests tests/fx_filter_tests.cpp)
    target_include_directories(fx_filter_tests PRIVATE include)
    add_test(NAME native_fx_filter_tests COMMAND fx_filter_tests)
    add_executable(demo_workspace_wire_tests tests/demo_workspace_wire_tests.cpp)
    target_include_directories(demo_workspace_wire_tests PRIVATE include)
    add_test(NAME native_demo_workspace_wire_tests COMMAND demo_workspace_wire_tests)
    add_executable(capture_estimate_tests tests/capture_estimate_tests.cpp)
    target_include_directories(capture_estimate_tests PRIVATE include)
    add_test(NAME native_capture_estimate_tests COMMAND capture_estimate_tests)
    add_executable(depth_live_tests tests/depth_live_tests.cpp)
    target_include_directories(depth_live_tests PRIVATE include)
    add_test(NAME native_depth_live_tests COMMAND depth_live_tests)
    add_executable(depth_tests tests/depth_tests.cpp)
    target_link_libraries(depth_tests PRIVATE dolly_depth)
    add_test(NAME native_depth_tests COMMAND depth_tests)
    add_executable(exr_multichannel_tests tests/exr_multichannel_tests.cpp)
    target_link_libraries(exr_multichannel_tests PRIVATE dolly_exr_writer)
    if(MSVC)
        target_compile_options(exr_multichannel_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_exr_multichannel_tests COMMAND exr_multichannel_tests)
    add_executable(pattern_tests tests/pattern_tests.cpp)
    target_include_directories(pattern_tests PRIVATE include)
    add_test(NAME native_pattern_tests COMMAND pattern_tests)
    add_executable(compat_locator_tests tests/compat_locator_tests.cpp)
    target_include_directories(compat_locator_tests PRIVATE include src)
    add_test(NAME native_compat_locator_tests COMMAND compat_locator_tests)
    add_executable(sound_compat_tests tests/sound_compat_tests.cpp)
    target_include_directories(sound_compat_tests PRIVATE include src)
    add_test(NAME native_sound_compat_tests COMMAND sound_compat_tests)
    if(WIN32)
        # The output-file check links the real recorder (no hooks installed).
        target_link_libraries(sound_compat_tests PRIVATE dolly_overlay)
    endif()
endif()

if(WIN32)
    if(BUILD_TESTING)
        add_executable(player_scratch_tests tests/player_scratch_tests.cpp)
        target_include_directories(player_scratch_tests PRIVATE include)
        target_compile_definitions(player_scratch_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        add_test(NAME native_player_scratch_tests COMMAND player_scratch_tests)
        set_tests_properties(native_player_scratch_tests PROPERTIES TIMEOUT 15)
        # Instrument the creation boundary in a generated test-only header.
        # Never add a failure-injection API to the production writer.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/include/dolly_player_sequence_writer.hpp")
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/dolly_player_sequence_writer.hpp" writer_source)
        set(writer_start "worker = std::thread([this] { run(); });")
        string(REPLACE "${writer_start}" "" writer_without_start "${writer_source}")
        string(LENGTH "${writer_source}" writer_length)
        string(LENGTH "${writer_without_start}" writer_without_length)
        string(LENGTH "${writer_start}" writer_start_length)
        math(EXPR writer_removed "${writer_length} - ${writer_without_length}")
        if(NOT writer_removed EQUAL writer_start_length)
            message(FATAL_ERROR "Reconcile SequenceWriter start-failure instrumentation with its owner")
        endif()
        string(REPLACE "${writer_start}" "worker = writer_faults::start([this] { run(); });" writer_fault_source "${writer_source}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sequence_writer_fault.hpp" "${writer_fault_source}")
        add_executable(sequence_writer_start_tests tests/sequence_writer_start_tests.cpp)
        target_include_directories(sequence_writer_start_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_compile_definitions(sequence_writer_start_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        add_test(NAME native_sequence_writer_start_tests COMMAND sequence_writer_start_tests)
        set_tests_properties(native_sequence_writer_start_tests PROPERTIES TIMEOUT 15)
    endif()
    add_executable(DollyGameAudio src/dolly_game_audio.cpp)
    target_link_libraries(DollyGameAudio PRIVATE ole32 mmdevapi)
    set_target_properties(DollyGameAudio PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64")
    if(BUILD_TESTING)
        add_executable(player_matte_pass_tests tests/player_matte_pass_tests.cpp)
        target_include_directories(player_matte_pass_tests PRIVATE include)
        target_link_libraries(player_matte_pass_tests PRIVATE d3d11 d3dcompiler)
        add_test(NAME native_player_matte_pass_tests COMMAND player_matte_pass_tests)
        set_tests_properties(native_player_matte_pass_tests PROPERTIES TIMEOUT 30)
        add_executable(player_vertex_guard_tests tests/player_vertex_guard_tests.cpp)
        target_include_directories(player_vertex_guard_tests PRIVATE include)
        target_link_libraries(player_vertex_guard_tests PRIVATE d3d11 d3dcompiler)
        add_test(NAME native_player_vertex_guard_tests COMMAND player_vertex_guard_tests)
        set_tests_properties(native_player_vertex_guard_tests PROPERTIES TIMEOUT 30)
    endif()
    add_library(dolly_depth_readback STATIC src/dolly_depth_readback_win.cpp src/dolly_depth_sequence_win.cpp)
    target_link_libraries(dolly_depth_readback PUBLIC dolly_depth d3d11)
    if(BUILD_TESTING)
        add_executable(depth_readback_smoke tests/depth_readback_smoke.cpp)
        target_link_libraries(depth_readback_smoke PRIVATE dolly_depth_readback)
        add_test(NAME native_depth_readback_smoke COMMAND depth_readback_smoke)
        set_tests_properties(native_depth_readback_smoke PROPERTIES TIMEOUT 20)
        add_executable(depth_sequence_tests tests/depth_sequence_tests.cpp)
        target_link_libraries(depth_sequence_tests PRIVATE dolly_depth_readback)
        add_test(NAME native_depth_sequence_tests COMMAND depth_sequence_tests)
    endif()
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "DollyNative requires a Windows x64 toolchain")
    endif()

    add_library(minhook STATIC
        vendor/minhook/src/buffer.c
        vendor/minhook/src/hook.c
        vendor/minhook/src/trampoline.c
        vendor/minhook/src/hde/hde64.c)
    target_include_directories(minhook PUBLIC vendor/minhook/include)

    add_library(dolly_depth_scene STATIC src/dolly_depth_scene_win.cpp src/dolly_depth_hooks_win.cpp
        src/dolly_hdr_tap_win.cpp src/dolly_crypto_dx11.cpp src/dolly_render_class_win.cpp
        src/dolly_player_capture.cpp src/dolly_map_edit_runtime_win.cpp)
    target_link_libraries(dolly_depth_scene PUBLIC dolly_depth_readback dolly_exr_writer minhook dxguid d3dcompiler)

    # DX11 half of the Scene sandbox catalog: lazy WIC-decoded 96x96 PNGs in a
    # bounded LRU cache, released with the overlay device.
    add_library(dolly_sandbox_catalog_dx11 STATIC src/dolly_sandbox_catalog_win.cpp)
    target_link_libraries(dolly_sandbox_catalog_dx11 PUBLIC dolly_sandbox_catalog d3d11
        windowscodecs ole32)
    if(MSVC)
        target_compile_options(dolly_sandbox_catalog_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(player_draw_slots_tests tests/player_draw_slots_tests.cpp src/dolly_crypto_dx11.cpp src/dolly_map_edit_runtime_win.cpp)
        target_include_directories(player_draw_slots_tests PRIVATE include)
        target_link_libraries(player_draw_slots_tests PRIVATE minhook d3d11 d3dcompiler dxguid)
        add_test(NAME native_player_draw_slots_tests COMMAND player_draw_slots_tests)
        set_tests_properties(native_player_draw_slots_tests PROPERTIES TIMEOUT 30)
        add_executable(map_edit_runtime_tests tests/map_edit_runtime_tests.cpp src/dolly_map_edit_runtime_win.cpp)
        target_include_directories(map_edit_runtime_tests PRIVATE include)
        if(MSVC)
            target_compile_options(map_edit_runtime_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_map_edit_runtime_tests COMMAND map_edit_runtime_tests)
        set_tests_properties(native_map_edit_runtime_tests PROPERTIES TIMEOUT 30)
        add_executable(depth_scene_smoke tests/depth_scene_smoke.cpp)
        target_link_libraries(depth_scene_smoke PRIVATE dolly_depth_scene d3dcompiler)
        add_test(NAME native_depth_scene_smoke COMMAND depth_scene_smoke)
        set_tests_properties(native_depth_scene_smoke PROPERTIES TIMEOUT 30)
        add_executable(hdr_tap_warp_tests tests/hdr_tap_warp_tests.cpp)
        target_link_libraries(hdr_tap_warp_tests PRIVATE dolly_depth_scene d3dcompiler)
        if(MSVC)
            target_compile_options(hdr_tap_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_hdr_tap_warp_tests COMMAND hdr_tap_warp_tests)
        set_tests_properties(native_hdr_tap_warp_tests PROPERTIES TIMEOUT 30)
        add_executable(cryptomatte_warp_tests tests/cryptomatte_warp_tests.cpp)
        target_link_libraries(cryptomatte_warp_tests PRIVATE dolly_depth_scene d3dcompiler)
        if(MSVC)
            target_compile_options(cryptomatte_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_cryptomatte_warp_tests COMMAND cryptomatte_warp_tests)
        set_tests_properties(native_cryptomatte_warp_tests PROPERTIES TIMEOUT 30)
    endif()

    add_library(dolly_hero_relight_dx11 STATIC src/dolly_hero_relight_dx11.cpp)
    target_include_directories(dolly_hero_relight_dx11 PUBLIC include src)
    target_link_libraries(dolly_hero_relight_dx11 PUBLIC dolly_scene_sandbox dolly_depth_scene d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_hero_relight_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(hero_relight_warp_tests tests/hero_relight_warp_tests.cpp)
        target_link_libraries(hero_relight_warp_tests PRIVATE dolly_hero_relight_dx11)
        target_compile_definitions(hero_relight_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(hero_relight_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_hero_relight_warp_tests COMMAND hero_relight_warp_tests)
        set_tests_properties(native_hero_relight_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    add_library(dolly_custom_mesh_dx11 STATIC src/dolly_custom_mesh_dx11.cpp)
    target_include_directories(dolly_custom_mesh_dx11 PUBLIC include src)
    target_link_libraries(dolly_custom_mesh_dx11 PUBLIC dolly_scene_sandbox dolly_depth_scene dolly_env_dx11 d3d11 d3dcompiler windowscodecs ole32)
    if(MSVC)
        target_compile_options(dolly_custom_mesh_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(custom_mesh_warp_tests tests/custom_mesh_warp_tests.cpp)
        target_link_libraries(custom_mesh_warp_tests PRIVATE dolly_custom_mesh_dx11)
        target_compile_definitions(custom_mesh_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(custom_mesh_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_custom_mesh_warp_tests COMMAND custom_mesh_warp_tests)
        set_tests_properties(native_custom_mesh_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    add_library(dolly_actor_look_dx11 STATIC src/dolly_actor_look_dx11.cpp)
    target_include_directories(dolly_actor_look_dx11 PUBLIC include src)
    target_link_libraries(dolly_actor_look_dx11 PUBLIC dolly_depth_scene d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_actor_look_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(actor_look_warp_tests tests/actor_look_warp_tests.cpp)
        target_link_libraries(actor_look_warp_tests PRIVATE dolly_actor_look_dx11)
        target_compile_definitions(actor_look_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(actor_look_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_actor_look_warp_tests COMMAND actor_look_warp_tests)
        set_tests_properties(native_actor_look_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    add_library(dolly_dxr_sun_dx11 STATIC src/dolly_dxr_sun_dx11.cpp src/dolly_dxr_sun_dx12_win.cpp)
    target_include_directories(dolly_dxr_sun_dx11 PUBLIC include src)
    target_link_libraries(dolly_dxr_sun_dx11 PUBLIC dolly_depth_scene d3d11 dxgi d3dcompiler dxguid)
    if(MSVC)
        target_compile_options(dolly_dxr_sun_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(dxr_sun_warp_tests tests/dxr_sun_warp_tests.cpp)
        target_link_libraries(dxr_sun_warp_tests PRIVATE dolly_dxr_sun_dx11 windowscodecs ole32)
        target_compile_definitions(dxr_sun_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(dxr_sun_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_dxr_sun_warp_tests COMMAND dxr_sun_warp_tests)
        set_tests_properties(native_dxr_sun_warp_tests PROPERTIES TIMEOUT 90)
    endif()

    # Pinned, unmodified Dear ImGui core and official backends. No game assets,
    # online dependency fetches or third-party installer are needed to build.
    add_library(dolly_overlay STATIC
        src/dolly_overlay_win.cpp src/dolly_weather_runtime_win.cpp src/dolly_lens_rain_runtime_win.cpp
        src/dolly_post_fx_runtime_win.cpp
        src/dolly_rail_panel.cpp src/dolly_studio_panel.cpp src/dolly_rail_icons.cpp src/dolly_overlay_assets.cpp
        src/dolly_rail_kit.cpp src/dolly_rail_fields.cpp src/dolly_rail_drawers.cpp src/dolly_rail_transport.cpp
        src/dolly_rail_loop.cpp
        src/dolly_overlay_panel.cpp src/dolly_lite_panel.cpp src/dolly_curve_panel.cpp src/dolly_ui_layout.cpp src/dolly_ui_storage.cpp
        src/dolly_bone_picker_ui.cpp
        src/dolly_sandbox_scene_ui.cpp
        src/dolly_clip_popup.cpp
        src/dolly_collab_ui.cpp
        src/dolly_anim_panel.cpp
        src/dolly_cut_thumbs.cpp
        src/dolly_renderer_diagnostics_win.cpp
        src/dolly_video_win.cpp
        src/dolly_panorama_clock_win.cpp
        src/dolly_reshade_win.cpp
        src/dolly_media_win.cpp
        src/dolly_sound_capture_win.cpp
        src/dolly_visualization_runtime_win.cpp
        src/dolly_camera_pip_runtime_win.cpp
        src/dolly_camera_pip_ui.cpp
        vendor/imgui/imgui.cpp
        vendor/imgui/imgui_draw.cpp
        vendor/imgui/imgui_tables.cpp
        vendor/imgui/imgui_widgets.cpp
        vendor/imgui/backends/imgui_impl_win32.cpp
        vendor/imgui/backends/imgui_impl_dx11.cpp)
    target_include_directories(dolly_overlay PRIVATE include vendor/imgui vendor/imgui/backends)
    target_compile_definitions(dolly_overlay PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
        IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
    target_link_libraries(dolly_overlay PUBLIC dolly_path dolly_depth_scene minhook d3d11 dxgi d3dcompiler dwmapi gdi32 mfuuid ole32 shell32 bcrypt
        dolly_env_dx11 dolly_weather dolly_atmosphere_dx11 dolly_lens_rain_dx11 dolly_post_fx_dx11 dolly_shutter_dx11 dolly_linear_accum_dx11 dolly_optical_dof_dx11 dolly_hero_relight_dx11 dolly_custom_mesh_dx11 dolly_actor_look_dx11 dolly_dxr_sun_dx11 dolly_camera_pip_dx11 dolly_sandbox_catalog dolly_sandbox_catalog_dx11 dolly_scene_sandbox)

    add_library(DollyNative SHARED src/bridge_win.cpp src/dolly_editor_win.cpp
        src/dolly_confetti.cpp
        src/dolly_scene_sandbox_runtime_win.cpp src/dolly_stage_fx_runtime_win.cpp
        src/dolly_replay_stream.cpp src/dolly_replay_stream_win.cpp
        src/dolly_replay_lift.cpp src/dolly_live_take.cpp)
    set(DOLLY_ASSET_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../assets")
    set(DOLLY_NATIVE_ASSET_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    configure_file(src/dolly_overlay_assets.rc.in "${CMAKE_CURRENT_BINARY_DIR}/dolly_overlay_assets.rc" @ONLY)
    target_sources(DollyNative PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dolly_overlay_assets.rc")
    target_include_directories(DollyNative PRIVATE include)
    target_link_libraries(DollyNative PRIVATE dolly_path dolly_scene_sandbox dolly_clip_service dolly_vmdl_thumb dolly_pose_bake dolly_overlay minhook bcrypt shell32)
    if(MSVC)
        # The renderer lives in a static library; force its C ABI into the DLL.
        target_link_options(DollyNative PRIVATE
            "/INCLUDE:dolly_render_vmdl_thumbnail"
            "/INCLUDE:dolly_extract_vmdl_materials"
            "/INCLUDE:dolly_extract_vmat_color"
            "/INCLUDE:dolly_decode_vtex_mip"
            "/INCLUDE:dolly_render_vmdl_thumbnail_textured"
            "/INCLUDE:dolly_render_vtex_card"
            "/INCLUDE:dolly_resource_kv3_json"
            "/INCLUDE:dolly_bake_scene")
    endif()
    target_compile_definitions(DollyNative PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(DollyNative PROPERTIES
        PREFIX ""
        OUTPUT_NAME "DollyNative"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64"
        RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_CURRENT_SOURCE_DIR}/bin/win64")

    if(BUILD_TESTING)
        add_library(module_residency_fixture SHARED tests/module_residency_fixture.cpp)
        target_include_directories(module_residency_fixture PRIVATE include)
        add_executable(module_residency_tests tests/module_residency_tests.cpp)
        add_test(NAME native_module_residency_tests COMMAND module_residency_tests "$<TARGET_FILE:module_residency_fixture>")
        set_tests_properties(native_module_residency_tests PROPERTIES TIMEOUT 10)
        add_executable(bridge_smoke tests/bridge_smoke.cpp src/dolly_confetti.cpp
            src/dolly_scene_sandbox_runtime_win.cpp
            src/dolly_stage_fx_runtime_win.cpp src/dolly_replay_stream.cpp
            src/dolly_replay_stream_win.cpp src/dolly_replay_lift.cpp
            src/dolly_live_take.cpp)
        target_compile_definitions(bridge_smoke PRIVATE NOMINMAX)
        target_include_directories(bridge_smoke PRIVATE include)
        target_link_libraries(bridge_smoke PRIVATE dolly_path dolly_scene_sandbox dolly_clip_service dolly_overlay minhook bcrypt shell32)
        add_test(NAME native_bridge_callback_smoke COMMAND bridge_smoke)
        set_tests_properties(native_bridge_callback_smoke PROPERTIES TIMEOUT 30)
        add_executable(overlay_smoke tests/overlay_smoke.cpp)
        target_sources(overlay_smoke PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dolly_overlay_assets.rc")
        target_include_directories(overlay_smoke PRIVATE include vendor/imgui)
        target_link_libraries(overlay_smoke PRIVATE dolly_overlay minhook)
        add_executable(DollyOverlayPreview WIN32 tests/overlay_smoke.cpp)
        target_compile_definitions(DollyOverlayPreview PRIVATE DOLLY_PREVIEW_DEFAULT=1)
        target_sources(DollyOverlayPreview PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dolly_overlay_assets.rc")
        target_include_directories(DollyOverlayPreview PRIVATE include vendor/imgui)
        target_link_libraries(DollyOverlayPreview PRIVATE dolly_overlay minhook)
        if(MSVC)
            target_link_options(DollyOverlayPreview PRIVATE "/ENTRY:mainCRTStartup")
        endif()
        add_test(NAME native_dx11_overlay_smoke COMMAND overlay_smoke)
        add_test(NAME native_dx11_rail COMMAND overlay_smoke --rail-check)
        set_tests_properties(native_dx11_rail PROPERTIES TIMEOUT 30 RESOURCE_LOCK overlay_smoke COST 50)
        add_test(NAME native_dx11_rail_hook COMMAND overlay_smoke --rail-hook-check)
        add_test(NAME native_dx11_collab COMMAND overlay_smoke --collab-check)
        set_tests_properties(native_dx11_collab PROPERTIES TIMEOUT 30 RESOURCE_LOCK overlay_smoke)
        set_tests_properties(native_dx11_rail_hook PROPERTIES TIMEOUT 15 RESOURCE_LOCK overlay_smoke)
        set_tests_properties(native_dx11_overlay_smoke PROPERTIES TIMEOUT 45 RESOURCE_LOCK overlay_smoke COST 40)
        # CI runners lack the GPU/Media Foundation hardware to encode MP4s.
        # Skip this test in CI, but keep it registered for local development.
        # Quote the expansion: an undefined $ENV{CI} must stay a valid argument.
        if("$ENV{CI}" STREQUAL "true")
            message(STATUS "CI environment detected: Skipping native_video_encoder_smoke test registration.")
        else()
            add_executable(video_smoke tests/video_smoke.cpp)
            target_include_directories(video_smoke PRIVATE include)
            target_link_libraries(video_smoke PRIVATE dolly_overlay)
            add_test(NAME native_video_encoder_smoke COMMAND video_smoke)
            set_tests_properties(native_video_encoder_smoke PROPERTIES TIMEOUT 45)
            add_test(NAME native_video_cap_smoke COMMAND video_smoke --cap-only)
            add_test(NAME native_camera_only_smoke COMMAND video_smoke --camera-only)
            add_test(NAME native_camera_pairing_smoke COMMAND video_smoke --camera-pairing)
            add_test(NAME native_video_status_cache_smoke COMMAND video_smoke --status-cache)
            set_tests_properties(native_video_status_cache_smoke PROPERTIES TIMEOUT 60)
            set_tests_properties(native_camera_only_smoke PROPERTIES TIMEOUT 45)
            set_tests_properties(native_camera_pairing_smoke PROPERTIES TIMEOUT 45)
            set_tests_properties(native_video_cap_smoke PROPERTIES TIMEOUT 40)
            # Its own stand-in FFmpeg never reads stdin; cancel must still finish.
            add_executable(video_stalled_encoder_smoke tests/video_stalled_encoder_smoke.cpp)
            target_include_directories(video_stalled_encoder_smoke PRIVATE include)
            target_link_libraries(video_stalled_encoder_smoke PRIVATE dolly_overlay)
            add_test(NAME native_video_stalled_encoder_smoke COMMAND video_stalled_encoder_smoke)
            set_tests_properties(native_video_stalled_encoder_smoke PROPERTIES TIMEOUT 40)
            # A normal Finish ends the stalled write after the write stall limit.
            add_test(NAME native_video_stalled_finish_smoke
                COMMAND video_stalled_encoder_smoke --finish)
            set_tests_properties(native_video_stalled_finish_smoke PROPERTIES TIMEOUT 75)
            # A late capture fault after the encoder's stop decision: a generated
            # test copy calls a hook after each decide_cancel. Never add the hook
            # to the production recorder.
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                "${CMAKE_CURRENT_SOURCE_DIR}/src/dolly_video_win.cpp")
            file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/dolly_video_win.cpp" video_source)
            set(video_decision "const bool cancelled = decide_cancel(*s);")
            string(REPLACE "${video_decision}" "" video_without_decision "${video_source}")
            string(LENGTH "${video_source}" video_length)
            string(LENGTH "${video_without_decision}" video_without_length)
            string(LENGTH "${video_decision}" video_decision_length)
            math(EXPR video_decisions "(${video_length} - ${video_without_length}) / ${video_decision_length}")
            if(NOT video_decisions EQUAL 3)
                message(FATAL_ERROR "Reconcile late capture fault instrumentation with the recorder workers")
            endif()
            string(REPLACE "${video_decision}"
                "${video_decision} if (dolly_test_hooks::after_decision) dolly_test_hooks::after_decision();"
                video_fault_source "${video_source}")
            file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/dolly_video_late_fault.cpp"
                "namespace dolly_test_hooks { extern void (*after_decision)(); }\n${video_fault_source}")
            add_executable(video_late_fault_smoke tests/video_late_fault_smoke.cpp
                "${CMAKE_CURRENT_BINARY_DIR}/dolly_video_late_fault.cpp")
            target_include_directories(video_late_fault_smoke PRIVATE include src)
            target_compile_definitions(video_late_fault_smoke PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
            target_link_libraries(video_late_fault_smoke PRIVATE dolly_overlay)
            add_test(NAME native_video_late_fault_smoke COMMAND video_late_fault_smoke)
            set_tests_properties(native_video_late_fault_smoke PROPERTIES TIMEOUT 45)
            add_executable(dx11_resize_export_fault_tests tests/dx11_resize_export_fault_tests.cpp)
            target_include_directories(dx11_resize_export_fault_tests PRIVATE include src)
            target_compile_definitions(dx11_resize_export_fault_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
            target_link_libraries(dx11_resize_export_fault_tests PRIVATE dolly_overlay)
            if(MSVC)
                target_compile_options(dx11_resize_export_fault_tests PRIVATE /W4 /EHsc /permissive-)
            endif()
            add_test(NAME native_dx11_resize_export_fault_tests COMMAND dx11_resize_export_fault_tests)
            set_tests_properties(native_dx11_resize_export_fault_tests PROPERTIES TIMEOUT 60)
        endif()
endif()
    if(MSVC)
        target_compile_options(DollyNative PRIVATE /W4 /EHsc /permissive-)
        target_compile_options(dolly_path PRIVATE /W4 /EHsc /permissive-)
        if(BUILD_TESTING)
            target_compile_options(bridge_smoke PRIVATE /W4 /EHsc /permissive-)
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        # Retain Windows declaration/calling-convention extensions with clang.
        target_compile_options(DollyNative PRIVATE -fms-extensions)
        if(BUILD_TESTING)
            target_compile_options(bridge_smoke PRIVATE -fms-extensions)
        endif()
    endif()
endif()

if(WIN32 AND BUILD_TESTING)
    add_executable(media_disconnect_tests tests/media_disconnect_tests.cpp)
    target_include_directories(media_disconnect_tests PRIVATE include)
    target_link_libraries(media_disconnect_tests PRIVATE dolly_optical_sampler)
    add_test(NAME native_media_disconnect_tests COMMAND media_disconnect_tests)
    set_tests_properties(native_media_disconnect_tests PROPERTIES TIMEOUT 10)
    add_executable(replay_stream_chaos_tests tests/replay_stream_chaos_tests.cpp
        src/dolly_replay_stream.cpp src/dolly_replay_stream_win.cpp)
    target_include_directories(replay_stream_chaos_tests PRIVATE include)
    if(MSVC)
        target_compile_options(replay_stream_chaos_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_replay_stream_chaos_tests COMMAND replay_stream_chaos_tests)
    set_tests_properties(native_replay_stream_chaos_tests PROPERTIES TIMEOUT 30)
    add_executable(scene_sandbox_stress_tests tests/scene_sandbox_stress_tests.cpp)
    target_include_directories(scene_sandbox_stress_tests PRIVATE include src)
    target_link_libraries(scene_sandbox_stress_tests PRIVATE
        dolly_scene_sandbox dolly_clip_service dolly_hero_relight_dx11
        dolly_custom_mesh_dx11 dolly_weather minhook bcrypt)
    if(MSVC)
        target_compile_options(scene_sandbox_stress_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_scene_sandbox_stress_tests COMMAND scene_sandbox_stress_tests)
    set_tests_properties(native_scene_sandbox_stress_tests PROPERTIES TIMEOUT 45)
endif()

if(BUILD_TESTING)
    add_executable(dolly_map_grid_cli tests/map_grid_cli.cpp)
    target_link_libraries(dolly_map_grid_cli PRIVATE dolly_map_grid)
    if(MSVC)
        target_compile_options(dolly_map_grid_cli PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_map_grid_tests COMMAND dolly_map_grid_cli)
    set_tests_properties(native_map_grid_tests PROPERTIES TIMEOUT 60)
endif()

# Weather settings model; uses only the parameter structs, so it needs no D3D link.
add_library(dolly_weather STATIC src/dolly_weather_state.cpp)
target_include_directories(dolly_weather PUBLIC include)
if(MSVC)
    target_compile_options(dolly_weather PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(weather_state_tests tests/weather_state_tests.cpp)
    target_link_libraries(weather_state_tests PRIVATE dolly_weather)
    if(MSVC)
        target_compile_options(weather_state_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_weather_state_tests COMMAND weather_state_tests)
    set_tests_properties(native_weather_state_tests PROPERTIES TIMEOUT 10)
endif()

# Atmosphere: the fog layer and sky swap settings, their editor block and the sky
# images (procedural skies, Radiance .hdr, the stock sky cache). Engine-free.
add_library(dolly_atmosphere STATIC src/dolly_atmosphere.cpp)
target_include_directories(dolly_atmosphere PUBLIC include)
if(MSVC)
    target_compile_options(dolly_atmosphere PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(atmosphere_tests tests/atmosphere_tests.cpp)
    target_link_libraries(atmosphere_tests PRIVATE dolly_atmosphere dolly_weather)
    if(MSVC)
        target_compile_options(atmosphere_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_atmosphere_tests COMMAND atmosphere_tests)
    set_tests_properties(native_atmosphere_tests PROPERTIES TIMEOUT 30)
endif()

# Cinematography pack (Look-At, rack focus, shake, viewport guide flags); pure
# math compiled into dolly_path, tested on its own like the weather model.
if(BUILD_TESTING)
    add_executable(cinema_tests tests/cinema_tests.cpp)
    target_link_libraries(cinema_tests PRIVATE dolly_path)
    if(MSVC)
        target_compile_options(cinema_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_cinema_tests COMMAND cinema_tests)
    set_tests_properties(native_cinema_tests PROPERTIES TIMEOUT 10)
endif()

# Lens rain simulation and editor block; engine-free, so it builds and tests anywhere.
add_library(dolly_lens_rain STATIC src/dolly_lens_rain.cpp)
target_include_directories(dolly_lens_rain PUBLIC include)
if(MSVC)
    target_compile_options(dolly_lens_rain PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(lens_rain_tests tests/lens_rain_tests.cpp)
    target_link_libraries(lens_rain_tests PRIVATE dolly_lens_rain)
    if(MSVC)
        target_compile_options(lens_rain_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_lens_rain_tests COMMAND lens_rain_tests)
    set_tests_properties(native_lens_rain_tests PROPERTIES TIMEOUT 30)
endif()

# Post-FX (B-14) .cube parser, built-in LUT presets and the DLYPFX01 block;
# engine-free, so it builds and tests anywhere.
add_library(dolly_post_fx STATIC src/dolly_cube_lut.cpp)
target_include_directories(dolly_post_fx PUBLIC include src)
if(MSVC)
    target_compile_options(dolly_post_fx PRIVATE /W4 /EHsc /permissive-)
endif()

# Scene sandbox core: DLYSCN01 wire decode, model path normalization, transform
# and CLightObjectDesc math and the reconciler. Engine-free, so it builds and
# tests anywhere; the Windows runtime and the editor wire binding use it.
# The riggable-character FK solver, bone classifier and DLYRIG01 decode live in
# the same engine-free library.
# The Browse clips popup's badges, faceted filter and stick-figure projection
# are pure math over the same types, so they live here too.
# Hands, face and hero extras (the per-character auto-mapping and its pose
# layer) are pure math over the same types too, and so is the two-bone limb IK.
# Appearance (bodygroup labels, the curated hero extra props, attach points and
# the bone-parented prop transform) is pure math over the same types as well.
# The animation timeline (DLYANM01 decode, clip-strip crossfades, pose and move
# key interpolation, the dock's action payload rules) is pure math too, and so
# are the Stage FX cues (DLYFX001 decode and the spawn reconciler).
add_library(dolly_fog_volume STATIC src/dolly_fog_volume.cpp)
target_include_directories(dolly_fog_volume PUBLIC include)
if(MSVC)
    target_compile_options(dolly_fog_volume PRIVATE /W4 /EHsc /permissive-)
endif()

add_library(dolly_scene_sandbox STATIC src/dolly_scene_sandbox.cpp src/dolly_light_mount.cpp
    src/dolly_rig_pose.cpp
    src/dolly_clip_browse.cpp src/dolly_rig_expressions.cpp src/dolly_rig_face_pins.cpp
    src/dolly_rig_ik.cpp
    src/dolly_rig_appearance.cpp src/dolly_anim_timeline.cpp src/dolly_anim_layers.cpp
    src/dolly_dense_anim.cpp src/dolly_curve_sculpt.cpp src/dolly_stage_fx.cpp
    src/dolly_stage_constraints.cpp src/dolly_rig_morphs.cpp)
target_include_directories(dolly_scene_sandbox PUBLIC include)
target_link_libraries(dolly_scene_sandbox PUBLIC dolly_fog_volume)
if(MSVC)
    target_compile_options(dolly_scene_sandbox PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(scene_sandbox_tests tests/scene_sandbox_tests.cpp)
    target_link_libraries(scene_sandbox_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(scene_sandbox_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_scene_sandbox_tests COMMAND scene_sandbox_tests)
    set_tests_properties(native_scene_sandbox_tests PROPERTIES TIMEOUT 15)
    add_executable(light_mount_tests tests/light_mount_tests.cpp)
    target_link_libraries(light_mount_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(light_mount_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_light_mount_tests COMMAND light_mount_tests)
    set_tests_properties(native_light_mount_tests PROPERTIES TIMEOUT 15)
    add_executable(killfeed_wire_tests tests/killfeed_wire_tests.cpp)
    target_include_directories(killfeed_wire_tests PRIVATE include)
    if(MSVC)
        target_compile_options(killfeed_wire_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_killfeed_wire_tests COMMAND killfeed_wire_tests)
    set_tests_properties(native_killfeed_wire_tests PROPERTIES TIMEOUT 15)
    add_executable(render_queue_wire_tests tests/render_queue_wire_tests.cpp)
    target_include_directories(render_queue_wire_tests PRIVATE include)
    if(MSVC)
        target_compile_options(render_queue_wire_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_render_queue_wire_tests COMMAND render_queue_wire_tests)
    set_tests_properties(native_render_queue_wire_tests PROPERTIES TIMEOUT 15)
    add_executable(optical_sampler_tests tests/optical_sampler_tests.cpp)
    target_link_libraries(optical_sampler_tests PRIVATE dolly_optical_sampler dolly_depth)
    if(MSVC)
        target_compile_options(optical_sampler_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_optical_sampler_tests COMMAND optical_sampler_tests)
    set_tests_properties(native_optical_sampler_tests PROPERTIES TIMEOUT 15)
    add_executable(rig_pose_tests tests/rig_pose_tests.cpp)
    target_link_libraries(rig_pose_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(rig_pose_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_pose_tests COMMAND rig_pose_tests)
    set_tests_properties(native_rig_pose_tests PROPERTIES TIMEOUT 15)
    add_executable(stage_fx_tests tests/stage_fx_tests.cpp)
    target_link_libraries(stage_fx_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(stage_fx_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_stage_fx_tests COMMAND stage_fx_tests)
    set_tests_properties(native_stage_fx_tests PROPERTIES TIMEOUT 15)
    add_executable(stage_constraints_tests tests/stage_constraints_tests.cpp)
    target_link_libraries(stage_constraints_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(stage_constraints_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_stage_constraints_tests COMMAND stage_constraints_tests)
    set_tests_properties(native_stage_constraints_tests PROPERTIES TIMEOUT 15)
    # Drop 7A (C5-1..C5-4): Animation Layers (DLYLAY01), Dense Streams (DLYDNS01)
    # and S2FM Feathered SO(3) Curve Sculpting.
    add_executable(anim_layers_tests tests/anim_layers_tests.cpp)
    target_link_libraries(anim_layers_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(anim_layers_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_anim_layers_tests COMMAND anim_layers_tests)
    set_tests_properties(native_anim_layers_tests PROPERTIES TIMEOUT 15)
    add_executable(dense_anim_tests tests/dense_anim_tests.cpp)
    target_link_libraries(dense_anim_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(dense_anim_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_dense_anim_tests COMMAND dense_anim_tests)
    set_tests_properties(native_dense_anim_tests PROPERTIES TIMEOUT 15)
    add_executable(curve_sculpt_tests tests/curve_sculpt_tests.cpp)
    target_link_libraries(curve_sculpt_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(curve_sculpt_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_curve_sculpt_tests COMMAND curve_sculpt_tests)
    set_tests_properties(native_curve_sculpt_tests PROPERTIES TIMEOUT 15)
    # Multi-camera cut switcher: DLYCUT01 decode and the 195 / 196 payloads.
    add_executable(camera_cuts_tests tests/camera_cuts_tests.cpp)
    target_link_libraries(camera_cuts_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(camera_cuts_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_camera_cuts_tests COMMAND camera_cuts_tests)
    set_tests_properties(native_camera_cuts_tests PROPERTIES TIMEOUT 15)
    # Speed multiplier curve: the closed-form map, DLYSPD01, the 242 payloads
    # and the DLYTME01 decode.
    add_executable(speed_curve_tests tests/speed_curve_tests.cpp)
    target_link_libraries(speed_curve_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(speed_curve_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_speed_curve_tests COMMAND speed_curve_tests)
    set_tests_properties(native_speed_curve_tests PROPERTIES TIMEOUT 15)
    # 3D blocking overlays: motion trail sampler / projector and onion-skin ghosts.
    add_executable(blocking_overlay_tests tests/blocking_overlay_tests.cpp)
    target_link_libraries(blocking_overlay_tests PRIVATE dolly_scene_sandbox dolly_path)
    if(MSVC)
        target_compile_options(blocking_overlay_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_blocking_overlay_tests COMMAND blocking_overlay_tests)
    set_tests_properties(native_blocking_overlay_tests PROPERTIES TIMEOUT 15)
endif()

# AnimGraph2 `.vnmclip_c` clips: reader, quantized track decoder, sampler,
# per-hero clip index and LRU decode cache. Engine-free; the shared VPK and
# binary KV3 readers live in src/dolly_source2_kv3.hpp.
add_library(dolly_vnmclip STATIC src/dolly_vnmclip.cpp)
target_include_directories(dolly_vnmclip PUBLIC include PRIVATE src)
target_link_libraries(dolly_vnmclip PUBLIC dolly_scene_sandbox)
if(MSVC)
    target_compile_options(dolly_vnmclip PRIVATE /W4 /EHsc /permissive-)
endif()
# Stage FX size specs: which control point of a stock particle carries a
# numeric size, read from its compiled definition and children. Engine-free;
# its CTest checks hand-built definitions and, when the game is present, the
# stock effects in pak01_dir.vpk.
add_library(dolly_stage_fx_meta STATIC src/dolly_stage_fx_meta.cpp)
target_include_directories(dolly_stage_fx_meta PUBLIC include PRIVATE src)
target_link_libraries(dolly_stage_fx_meta PUBLIC dolly_scene_sandbox)
if(MSVC)
    target_compile_options(dolly_stage_fx_meta PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(stage_fx_meta_tests tests/stage_fx_meta_tests.cpp)
    target_include_directories(stage_fx_meta_tests PRIVATE src)
    target_link_libraries(stage_fx_meta_tests PRIVATE dolly_stage_fx_meta)
    if(MSVC)
        target_compile_options(stage_fx_meta_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_stage_fx_meta_tests COMMAND stage_fx_meta_tests)
    set_tests_properties(native_stage_fx_meta_tests PROPERTIES TIMEOUT 120)
endif()
# Authored bone constraints (a model's BoneConstraintList): KV3 text reader,
# binding by bone token, fallback twists and the five runtime constraint
# classes. Engine-free; its CTest checks every installed character when the
# game is present.
add_library(dolly_rig_constraints STATIC src/dolly_rig_constraints.cpp)
target_include_directories(dolly_rig_constraints PUBLIC include PRIVATE src)
target_link_libraries(dolly_rig_constraints PUBLIC dolly_scene_sandbox)
if(MSVC)
    target_compile_options(dolly_rig_constraints PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(rig_constraints_tests tests/rig_constraints_tests.cpp)
    target_include_directories(rig_constraints_tests PRIVATE src)
    target_link_libraries(rig_constraints_tests PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(rig_constraints_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_constraints_tests COMMAND rig_constraints_tests)
    set_tests_properties(native_rig_constraints_tests PROPERTIES TIMEOUT 120)
endif()
# Secondary motion (coat, hair and chain drape) after FK and the bone
# constraints: chain detection from a skeleton's names and the bounded damped
# spring solver. Engine-free; its CTest checks every installed character when
# the game is present.
add_library(dolly_rig_cloth STATIC src/dolly_rig_cloth.cpp)
target_include_directories(dolly_rig_cloth PUBLIC include PRIVATE src)
target_link_libraries(dolly_rig_cloth PUBLIC dolly_scene_sandbox)
if(MSVC)
    target_compile_options(dolly_rig_cloth PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(rig_cloth_tests tests/rig_cloth_tests.cpp)
    target_include_directories(rig_cloth_tests PRIVATE src)
    target_link_libraries(rig_cloth_tests PRIVATE dolly_rig_cloth dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(rig_cloth_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_cloth_tests COMMAND rig_cloth_tests)
    set_tests_properties(native_rig_cloth_tests PROPERTIES TIMEOUT 120)
endif()
# Engine-free offline scene/pose baker (C7-1): DLYSCN01/DLYRIG01/DLYANM01/DLYCON01 -> DLYBAK01.
add_library(dolly_pose_bake STATIC src/dolly_pose_bake.cpp)
target_include_directories(dolly_pose_bake PUBLIC include PRIVATE src)
target_link_libraries(dolly_pose_bake PUBLIC dolly_scene_sandbox dolly_vnmclip
                      dolly_rig_constraints dolly_rig_cloth)
if(MSVC)
    target_compile_options(dolly_pose_bake PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(pose_bake_tests tests/pose_bake_tests.cpp)
    target_include_directories(pose_bake_tests PRIVATE src)
    target_link_libraries(pose_bake_tests PRIVATE dolly_pose_bake)
    if(MSVC)
        target_compile_options(pose_bake_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_pose_bake_tests COMMAND pose_bake_tests)
    set_tests_properties(native_pose_bake_tests PROPERTIES TIMEOUT 60)
endif()
# Hands, face and hero extras: finger, face, wing, tail and rider mapping,
# palm-side curl on both hands, Look at camera and the DLYRIG01 detail rows.
# Its CTest maps every installed character when the game is present.
if(BUILD_TESTING)
    add_executable(rig_controls_tests tests/rig_controls_tests.cpp)
    target_include_directories(rig_controls_tests PRIVATE src)
    target_link_libraries(rig_controls_tests PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(rig_controls_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_controls_tests COMMAND rig_controls_tests)
    set_tests_properties(native_rig_controls_tests PROPERTIES TIMEOUT 120)
endif()
# Limb IK: two-bone reach, soft reach clamp, pole roll, foot-pinned crouch,
# zero-pop FK -> IK start, bake and the DLYRIG01 IK rows. Its CTest maps and
# solves every installed character when the game is present.
if(BUILD_TESTING)
    add_executable(rig_ik_tests tests/rig_ik_tests.cpp)
    target_include_directories(rig_ik_tests PRIVATE src)
    target_link_libraries(rig_ik_tests PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(rig_ik_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_ik_tests COMMAND rig_ik_tests)
    set_tests_properties(native_rig_ik_tests PROPERTIES TIMEOUT 120)

    add_executable(face_pins_tests tests/face_pins_tests.cpp)
    target_include_directories(face_pins_tests PRIVATE src)
    target_link_libraries(face_pins_tests PRIVATE dolly_rig_constraints)
    if(MSVC)
        target_compile_options(face_pins_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_face_pins_tests COMMAND face_pins_tests)
    set_tests_properties(native_face_pins_tests PROPERTIES TIMEOUT 60)

    add_executable(rig_ik_pole_space_tests tests/rig_ik_pole_space_tests.cpp)
    target_include_directories(rig_ik_pole_space_tests PRIVATE src)
    target_link_libraries(rig_ik_pole_space_tests PRIVATE dolly_rig_constraints)
    if(MSVC)
        target_compile_options(rig_ik_pole_space_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_ik_pole_space_tests COMMAND rig_ik_pole_space_tests)
    set_tests_properties(native_rig_ik_pole_space_tests PROPERTIES TIMEOUT 60)
endif()
# Appearance: bodygroup mask rows, the bone-parented prop rows and transform,
# the curated hero extra props. With the game installed it reads every bundled
# character's mesh groups and checks every curated prop path in pak01_dir.vpk.
if(BUILD_TESTING)
    add_executable(rig_appearance_tests tests/rig_appearance_tests.cpp)
    target_include_directories(rig_appearance_tests PRIVATE src)
    target_link_libraries(rig_appearance_tests PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(rig_appearance_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_appearance_tests COMMAND rig_appearance_tests)
    set_tests_properties(native_rig_appearance_tests PROPERTIES TIMEOUT 120)
endif()
# Face morphs: Billy's, Victor's and Rem's flex controller lists, the solved
# controller values of the face channels and presets, range clamping and the
# hybrid jaw (a jawOpen morph keeps the jaw bone from opening twice).
if(BUILD_TESTING)
    add_executable(rig_morphs_tests tests/rig_morphs_tests.cpp)
    target_link_libraries(rig_morphs_tests PRIVATE dolly_scene_sandbox)
    if(MSVC)
        target_compile_options(rig_morphs_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_rig_morphs_tests COMMAND rig_morphs_tests)
    set_tests_properties(native_rig_morphs_tests PROPERTIES TIMEOUT 15)
endif()
# Animation timeline: DLYANM01 round trip and rejection, easing, shortest-angle
# moves, light fades, whole-pose slerp and clip-strip crossfades. With the game
# installed it crossfades two of Abrams' stock clips on his own skeleton.
if(BUILD_TESTING)
    add_executable(anim_timeline_tests tests/anim_timeline_tests.cpp)
    target_include_directories(anim_timeline_tests PRIVATE src)
    target_link_libraries(anim_timeline_tests PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(anim_timeline_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_anim_timeline_tests COMMAND anim_timeline_tests)
    set_tests_properties(native_anim_timeline_tests PROPERTIES TIMEOUT 120)
endif()
# The Scene sandbox clip worker (catalogs, decode LRU, skeleton binding,
# per-model constraint lists): engine-free, so its CTest runs against the
# installed game when present.
add_library(dolly_clip_service STATIC src/dolly_clip_service.cpp)
target_include_directories(dolly_clip_service PUBLIC include PRIVATE src)
target_link_libraries(dolly_clip_service PUBLIC dolly_vnmclip dolly_rig_constraints dolly_rig_cloth
                      dolly_stage_fx_meta dolly_path)
if(MSVC)
    target_compile_options(dolly_clip_service PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(clip_service_tests tests/clip_service_tests.cpp)
    target_include_directories(clip_service_tests PRIVATE src)
    target_link_libraries(clip_service_tests PRIVATE dolly_clip_service)
    if(MSVC)
        target_compile_options(clip_service_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_clip_service_tests COMMAND clip_service_tests)
    set_tests_properties(native_clip_service_tests PROPERTIES TIMEOUT 120)
    add_executable(clip_browse_tests tests/clip_browse_tests.cpp)
    target_include_directories(clip_browse_tests PRIVATE src)
    target_link_libraries(clip_browse_tests PRIVATE dolly_clip_service)
    if(MSVC)
        target_compile_options(clip_browse_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_clip_browse_tests COMMAND clip_browse_tests)
    set_tests_properties(native_clip_browse_tests PROPERTIES TIMEOUT 180)
    add_executable(vnmclip_tests tests/vnmclip_tests.cpp)
    target_include_directories(vnmclip_tests PRIVATE src)
    target_link_libraries(vnmclip_tests PRIVATE dolly_vnmclip)
    if(MSVC)
        target_compile_options(vnmclip_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_vnmclip_tests COMMAND vnmclip_tests)
    set_tests_properties(native_vnmclip_tests PROPERTIES TIMEOUT 60)
    add_executable(vnmclip_repack_tests tests/vnmclip_repack_tests.cpp)
    target_include_directories(vnmclip_repack_tests PRIVATE src)
    target_link_libraries(vnmclip_repack_tests PRIVATE dolly_rig_cloth dolly_vnmclip)
    if(MSVC)
        target_compile_options(vnmclip_repack_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_vnmclip_repack_tests COMMAND vnmclip_repack_tests)
    set_tests_properties(native_vnmclip_repack_tests PROPERTIES TIMEOUT 60)
    # Offline helper for tools/rig_presets.py extract (not a test): the stand-idle
    # clip's first frame and the bind skeleton of each preset model, from pak01.
    add_executable(idle_preset_extract tests/idle_preset_extract.cpp)
    target_include_directories(idle_preset_extract PRIVATE src)
    target_link_libraries(idle_preset_extract PRIVATE dolly_rig_constraints dolly_vnmclip)
    if(MSVC)
        target_compile_options(idle_preset_extract PRIVATE /W4 /EHsc /permissive-)
    endif()
endif()

# Self-contained compiled-model thumbnail renderer: Source 2 resource blocks,
# binary KV3, LZ4, MeshOptimizer codecs and a shaded software rasterizer.
# Engine-free, so it builds and tests anywhere; DollyNative exports its C ABI.
add_library(dolly_vmdl_thumb STATIC src/dolly_vmdl_thumb.cpp src/dolly_vtex_decode.cpp)
target_include_directories(dolly_vmdl_thumb PUBLIC include)
if(MSVC)
    target_compile_options(dolly_vmdl_thumb PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(vmdl_thumb_tests tests/vmdl_thumb_tests.cpp)
    target_include_directories(vmdl_thumb_tests PRIVATE include)
    target_link_libraries(vmdl_thumb_tests PRIVATE dolly_vmdl_thumb)
    if(MSVC)
        target_compile_options(vmdl_thumb_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_vmdl_thumb_tests COMMAND vmdl_thumb_tests)
    set_tests_properties(native_vmdl_thumb_tests PROPERTIES TIMEOUT 60)
endif()

# Scene sandbox stock model catalog: pure parsing, multi-token search, category
# filters and the throttled reload cache. The DX11 thumbnail half is Windows-only
# and lives in dolly_sandbox_catalog_dx11 below.
add_library(dolly_sandbox_catalog STATIC src/dolly_sandbox_catalog.cpp)
target_include_directories(dolly_sandbox_catalog PUBLIC include)
# The Browse FX particle index checks each path with the Stage FX rules.
target_link_libraries(dolly_sandbox_catalog PUBLIC dolly_scene_sandbox)
if(MSVC)
    target_compile_options(dolly_sandbox_catalog PRIVATE /W4 /EHsc /permissive-)
endif()
if(BUILD_TESTING)
    add_executable(sandbox_catalog_tests tests/sandbox_catalog_tests.cpp)
    target_link_libraries(sandbox_catalog_tests PRIVATE dolly_sandbox_catalog)
    if(MSVC)
        target_compile_options(sandbox_catalog_tests PRIVATE /W4 /EHsc /permissive-)
    endif()
    add_test(NAME native_sandbox_catalog_tests COMMAND sandbox_catalog_tests)
    set_tests_properties(native_sandbox_catalog_tests PROPERTIES TIMEOUT 60)
    if(WIN32)
        target_link_libraries(sandbox_catalog_tests PRIVATE dolly_sandbox_catalog_dx11)
    endif()
endif()

if(WIN32)
    # Weather-stack shaders: native/shaders/*.hlsl are the single source. At build time
    # tools/compile_weather_shaders.py compiles every shipped entry point to stripped DXBC
    # (fxc.exe, or d3dcompiler_47.dll) and embeds it; the generated files stay in the build
    # tree. With embedding off only the sources are generated and every shader compiles at
    # run time through dolly_shader_cache (which keeps a disk cache).
    option(DOLLY_EMBED_WEATHER_SHADERS "Precompile weather HLSL shaders at build time" ON)
    find_package(Python3 3.8 COMPONENTS Interpreter REQUIRED)
    set(DOLLY_WEATHER_SHADER_GEN "${CMAKE_CURRENT_BINARY_DIR}/generated")
    set(DOLLY_WEATHER_SHADER_OBJ "${CMAKE_CURRENT_BINARY_DIR}/shader_obj" CACHE PATH
        "Cache directory for compiled weather shader .cso objects")
    set(DOLLY_WEATHER_HLSL
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_env_render.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_wind_fluid.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_precip.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_weather_view.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_atmosphere.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/dolly_lens_rain.hlsl")
    set(DOLLY_WEATHER_SHADER_TOOL "${CMAKE_CURRENT_SOURCE_DIR}/../tools/compile_weather_shaders.py")
    set(DOLLY_WEATHER_SHADER_ARGS)
    set(DOLLY_WEATHER_EMBED_STAMP "${DOLLY_WEATHER_SHADER_GEN}/embed_mode.stamp")
    if(NOT DOLLY_EMBED_WEATHER_SHADERS)
        list(APPEND DOLLY_WEATHER_SHADER_ARGS --no-embed)
    endif()
    file(GENERATE OUTPUT "${DOLLY_WEATHER_EMBED_STAMP}"
         CONTENT "embed=${DOLLY_EMBED_WEATHER_SHADERS}\n")
    add_custom_command(
        OUTPUT "${DOLLY_WEATHER_SHADER_GEN}/dolly_weather_hlsl_sources_generated.hpp"
               "${DOLLY_WEATHER_SHADER_GEN}/dolly_weather_dxbc_generated.hpp"
               "${DOLLY_WEATHER_SHADER_GEN}/dolly_weather_dxbc_generated.cpp"
        COMMAND "${Python3_EXECUTABLE}" "${DOLLY_WEATHER_SHADER_TOOL}"
                --shaders "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
                --out "${DOLLY_WEATHER_SHADER_GEN}"
                --obj "${DOLLY_WEATHER_SHADER_OBJ}"
                ${DOLLY_WEATHER_SHADER_ARGS}
        DEPENDS ${DOLLY_WEATHER_HLSL} "${DOLLY_WEATHER_SHADER_TOOL}" "${DOLLY_WEATHER_EMBED_STAMP}"
        COMMENT "Compiling the weather shaders"
        VERBATIM)
    add_library(dolly_weather_shaders STATIC
                "${DOLLY_WEATHER_SHADER_GEN}/dolly_weather_dxbc_generated.cpp")
    target_include_directories(dolly_weather_shaders PUBLIC include
                               PRIVATE "${DOLLY_WEATHER_SHADER_GEN}")
    add_library(dolly_shader_cache STATIC src/dolly_shader_cache_win.cpp)
    target_include_directories(dolly_shader_cache PUBLIC include PRIVATE src)
    target_link_libraries(dolly_shader_cache PUBLIC dolly_weather_shaders d3d11 d3dcompiler bcrypt)
    if(MSVC)
        target_compile_options(dolly_shader_cache PRIVATE /W4 /EHsc /permissive-)
    endif()

    add_library(dolly_env_dx11 STATIC src/dolly_wind_fluid_dx11.cpp src/dolly_env_render_dx11.cpp
                               src/dolly_precip_dx11.cpp src/dolly_weather_view_dx11.cpp)
    target_include_directories(dolly_env_dx11 PUBLIC include)
    target_link_libraries(dolly_env_dx11 PUBLIC dolly_fog_volume dolly_map_grid dolly_optical_sampler dolly_shader_cache d3d11 d3dcompiler
                          bcrypt)
    if(MSVC)
        target_compile_options(dolly_env_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(wind_fluid_warp_tests tests/wind_fluid_warp_tests.cpp)
        target_link_libraries(wind_fluid_warp_tests PRIVATE dolly_env_dx11 dolly_weather)
        if(MSVC)
            target_compile_options(wind_fluid_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_wind_fluid_warp_tests COMMAND wind_fluid_warp_tests)
        set_tests_properties(native_wind_fluid_warp_tests PROPERTIES TIMEOUT 300 COST 200)
        add_executable(fog_volume_tests tests/fog_volume_tests.cpp)
        target_link_libraries(fog_volume_tests PRIVATE dolly_env_dx11 dolly_scene_sandbox dolly_fog_volume)
        if(MSVC)
            target_compile_options(fog_volume_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_fog_volume_tests COMMAND fog_volume_tests)
        set_tests_properties(native_fog_volume_tests PROPERTIES TIMEOUT 120)
    endif()

    add_library(dolly_lens_rain_dx11 STATIC src/dolly_lens_rain_dx11.cpp)
    target_include_directories(dolly_lens_rain_dx11 PUBLIC include)
    target_link_libraries(dolly_lens_rain_dx11 PUBLIC dolly_lens_rain dolly_shader_cache d3d11
                          d3dcompiler bcrypt)
    if(MSVC)
        target_compile_options(dolly_lens_rain_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(lens_rain_warp_tests tests/lens_rain_warp_tests.cpp)
        target_link_libraries(lens_rain_warp_tests PRIVATE dolly_lens_rain_dx11)
        if(MSVC)
            target_compile_options(lens_rain_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_lens_rain_warp_tests COMMAND lens_rain_warp_tests)
        set_tests_properties(native_lens_rain_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    # Post-FX renderer; the test compiles and runs the real shaders on WARP.
    add_library(dolly_post_fx_dx11 STATIC src/dolly_post_fx_dx11.cpp)
    target_include_directories(dolly_post_fx_dx11 PUBLIC include src)
    target_link_libraries(dolly_post_fx_dx11 PUBLIC dolly_post_fx d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_post_fx_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(post_fx_tests tests/post_fx_tests.cpp)
        target_link_libraries(post_fx_tests PRIVATE dolly_post_fx_dx11 windowscodecs ole32)
        if(MSVC)
            target_compile_options(post_fx_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_post_fx_tests COMMAND post_fx_tests)
        set_tests_properties(native_post_fx_tests PROPERTIES TIMEOUT 120)

        add_executable(post_fx_lens_warp_tests tests/post_fx_lens_warp_tests.cpp)
        target_link_libraries(post_fx_lens_warp_tests PRIVATE dolly_post_fx_dx11)
        if(MSVC)
            target_compile_options(post_fx_lens_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_post_fx_lens_warp_tests COMMAND post_fx_lens_warp_tests)
        set_tests_properties(native_post_fx_lens_warp_tests PROPERTIES TIMEOUT 60)

        add_executable(dead_eyes_attach_tests tests/dead_eyes_attach_tests.cpp src/dolly_attach.cpp)
        target_include_directories(dead_eyes_attach_tests PRIVATE include src)
        target_link_libraries(dead_eyes_attach_tests PRIVATE dolly_path)
        if(MSVC)
            target_compile_options(dead_eyes_attach_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_dead_eyes_attach_tests COMMAND dead_eyes_attach_tests)
        set_tests_properties(native_dead_eyes_attach_tests PROPERTIES TIMEOUT 30)

        add_executable(viewport_pick_tests tests/viewport_pick_tests.cpp)
        target_include_directories(viewport_pick_tests PRIVATE include src)
        target_link_libraries(viewport_pick_tests PRIVATE dolly_path)
        if(MSVC)
            target_compile_options(viewport_pick_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_viewport_pick_tests COMMAND viewport_pick_tests)
        set_tests_properties(native_viewport_pick_tests PROPERTIES TIMEOUT 30)
    endif()

    # Motion-blur sub-frame accumulation (B-18); the test runs the real shaders on WARP.
    add_library(dolly_shutter_dx11 STATIC src/dolly_shutter_dx11.cpp)
    target_include_directories(dolly_shutter_dx11 PUBLIC include src)
    target_link_libraries(dolly_shutter_dx11 PUBLIC d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_shutter_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(motion_blur_tests tests/motion_blur_tests.cpp)
        target_link_libraries(motion_blur_tests PRIVATE dolly_shutter_dx11 dolly_post_fx_dx11)
        target_compile_definitions(motion_blur_tests PRIVATE NOMINMAX)
        if(MSVC)
            target_compile_options(motion_blur_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_motion_blur_tests COMMAND motion_blur_tests)
        set_tests_properties(native_motion_blur_tests PROPERTIES TIMEOUT 120)
    endif()

    # Scene-linear RGBA32F GPU shutter accumulator + ODT (W3-1).
    add_library(dolly_linear_accum_dx11 STATIC src/dolly_linear_accum_dx11.cpp)
    target_include_directories(dolly_linear_accum_dx11 PUBLIC include src)
    target_link_libraries(dolly_linear_accum_dx11 PUBLIC d3d11 d3dcompiler dolly_depth_scene)
    if(MSVC)
        target_compile_options(dolly_linear_accum_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(linear_accum_warp_tests tests/linear_accum_warp_tests.cpp)
        target_link_libraries(linear_accum_warp_tests PRIVATE dolly_linear_accum_dx11 dolly_shutter_dx11 dolly_post_fx_dx11)
        target_compile_definitions(linear_accum_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(linear_accum_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_linear_accum_warp_tests COMMAND linear_accum_warp_tests)
        set_tests_properties(native_linear_accum_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    # Unified Pre-Tonemap 5-Stage "True Lens Fill" Optical DOF (W3-2).
    add_library(dolly_optical_dof_dx11 STATIC src/dolly_optical_dof_dx11.cpp)
    target_include_directories(dolly_optical_dof_dx11 PUBLIC include src)
    target_link_libraries(dolly_optical_dof_dx11 PUBLIC d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_optical_dof_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(optical_dof_warp_tests tests/optical_dof_warp_tests.cpp)
        target_link_libraries(optical_dof_warp_tests PRIVATE dolly_optical_dof_dx11)
        target_compile_definitions(optical_dof_warp_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(optical_dof_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_optical_dof_warp_tests COMMAND optical_dof_warp_tests)
        set_tests_properties(native_optical_dof_warp_tests PROPERTIES TIMEOUT 60)
    endif()

    # Camera-preview PiP (B-16): the frozen-frame copy, restore and downsample
    # passes. pip_tests runs the engine-free core plus the real passes on WARP.
    add_library(dolly_camera_pip_dx11 STATIC src/dolly_camera_pip_dx11.cpp)
    target_include_directories(dolly_camera_pip_dx11 PUBLIC include src)
    target_link_libraries(dolly_camera_pip_dx11 PUBLIC d3d11 d3dcompiler)
    if(MSVC)
        target_compile_options(dolly_camera_pip_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(pip_tests tests/pip_tests.cpp src/dolly_camera_pip_runtime_win.cpp)
        target_link_libraries(pip_tests PRIVATE dolly_camera_pip_dx11 dolly_path)
        target_compile_definitions(pip_tests PRIVATE NOMINMAX)
        if(MSVC)
            target_compile_options(pip_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_pip_tests COMMAND pip_tests)
        set_tests_properties(native_pip_tests PROPERTIES TIMEOUT 120)
    endif()

    add_library(dolly_atmosphere_dx11 STATIC src/dolly_atmosphere_dx11.cpp)
    target_include_directories(dolly_atmosphere_dx11 PUBLIC include)
    target_link_libraries(dolly_atmosphere_dx11 PUBLIC dolly_atmosphere dolly_shader_cache d3d11
        d3dcompiler bcrypt windowscodecs ole32)
    if(MSVC)
        target_compile_options(dolly_atmosphere_dx11 PRIVATE /W4 /EHsc /permissive-)
    endif()
    if(BUILD_TESTING)
        add_executable(atmosphere_warp_tests tests/atmosphere_warp_tests.cpp)
        target_link_libraries(atmosphere_warp_tests PRIVATE dolly_atmosphere_dx11 dolly_env_dx11)
        if(MSVC)
            target_compile_options(atmosphere_warp_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_atmosphere_warp_tests COMMAND atmosphere_warp_tests)
        set_tests_properties(native_atmosphere_warp_tests PROPERTIES TIMEOUT 120)

        # Shader cache keys, embedded blobs, the disk cache, permutation selection, the noise
        # volume cache and the map grid's atomic save / parallel passes.
        add_executable(weather_shader_cache_tests tests/weather_shader_cache_tests.cpp)
        target_link_libraries(weather_shader_cache_tests PRIVATE dolly_env_dx11
                              dolly_atmosphere_dx11 dolly_lens_rain_dx11 dolly_map_grid
                              dolly_shader_cache d3d11)
        if(MSVC)
            target_compile_options(weather_shader_cache_tests PRIVATE /W4 /EHsc /permissive-)
        endif()
        add_test(NAME native_weather_shader_cache_tests COMMAND weather_shader_cache_tests)
        set_tests_properties(native_weather_shader_cache_tests PROPERTIES TIMEOUT 60)
    endif()
endif()
