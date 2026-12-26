cmake_minimum_required(VERSION 3.20)
option(OR2_BUILD_VITA "Build the r4dius source-port bring-up for Vita" OFF)
if(OR2_BUILD_VITA)
    if(NOT DEFINED VITASDK)
        if(DEFINED ENV{VITASDK} AND NOT "$ENV{VITASDK}" STREQUAL "")
            set(VITASDK "$ENV{VITASDK}" CACHE PATH "VitaSDK installation")
        else()
            set(VITASDK "/usr/local/vitasdk" CACHE PATH "VitaSDK installation")
        endif()
    endif()
    if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
        set(CMAKE_TOOLCHAIN_FILE "${VITASDK}/share/vita.toolchain.cmake" CACHE FILEPATH "Vita toolchain")
    endif()
endif()
project(outrun2_r4dius_vita LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include("${CMAKE_CURRENT_LIST_DIR}/../../config/r4dius.lock.cmake")
set(OR2_DECOMP_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../third_party/outrun2-decomp" CACHE PATH "Pinned r4dius source checkout")
get_filename_component(OR2_DECOMP_ROOT "${OR2_DECOMP_ROOT}" ABSOLUTE)
find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${OR2_DECOMP_ROOT}" rev-parse HEAD
    RESULT_VARIABLE revision_status OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT revision_status EQUAL 0 OR NOT revision STREQUAL OR2_R4DIUS_REVISION)
    message(FATAL_ERROR "Expected r4dius revision ${OR2_R4DIUS_REVISION}; follow ports/vita/README.md")
endif()
foreach(required src/control.cpp src/asset_views.cpp src/driving/pc_x87.cpp src/runtime/host_platform.hpp)
    if(NOT EXISTS "${OR2_DECOMP_ROOT}/${required}")
        message(FATAL_ERROR "Missing upstream source: ${required}")
    endif()
endforeach()
file(READ "${OR2_DECOMP_ROOT}/src/driving/pc_x87.cpp" x87_source)
if(NOT x87_source MATCHES "OR2_FORCE_PORTABLE_WIDE")
    message(FATAL_ERROR "Apply patches/r4dius/0001-arm32-x87-reduction.patch before building this target")
endif()
file(READ "${OR2_DECOMP_ROOT}/src/runtime/frame_profile.hpp" profile_source)
if(NOT profile_source MATCHES "profile_collection_enabled")
    message(FATAL_ERROR "Apply patches/r4dius/0011-optional-runtime-profiling.patch before building these checks")
endif()
option(OR2_SANITIZE "Instrument the portable host checks with ASan/UBSan" OFF)
if(OR2_SANITIZE)
    if(OR2_BUILD_VITA OR NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        message(FATAL_ERROR "Sanitizers require a supported host compiler")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()
# Compile original r4dius sources, never the legacy pcrecomp runtime.
add_library(or2_r4dius_core STATIC
    "${OR2_DECOMP_ROOT}/src/control.cpp"
    "${OR2_DECOMP_ROOT}/src/asset_views.cpp"
    "${OR2_DECOMP_ROOT}/src/driving/pc_x87.cpp")
target_include_directories(or2_r4dius_core PUBLIC "${OR2_DECOMP_ROOT}/src")
target_compile_definitions(or2_r4dius_core PUBLIC OR2_X87_FAST=1 OR2_FORCE_PORTABLE_WIDE=1)
target_compile_options(or2_r4dius_core PUBLIC -ffp-contract=off -fno-fast-math)
target_link_libraries(or2_r4dius_core PUBLIC m)
add_library(or2_vita_clock STATIC source/runtime_clock.cpp
    "${OR2_DECOMP_ROOT}/src/platform/runtime_platform.cpp")
target_include_directories(or2_vita_clock PUBLIC source "${OR2_DECOMP_ROOT}/src")
target_compile_options(or2_vita_clock PRIVATE -Wall -Wextra -Werror)
add_library(or2_vita_support STATIC source/input.cpp source/port_checks.cpp)
target_include_directories(or2_vita_support PUBLIC source)
target_link_libraries(or2_vita_support PUBLIC or2_r4dius_core)
target_compile_options(or2_vita_support PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_library(or2_vita_audio STATIC source/audio_output.cpp)
target_include_directories(or2_vita_audio PUBLIC source "${OR2_DECOMP_ROOT}/src")
target_compile_options(or2_vita_audio PRIVATE -Wall -Wextra -Wpedantic -Werror)
if(OR2_BUILD_VITA)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "The Vita target requires a 32-bit toolchain")
    endif()
    include("${VITASDK}/share/vita.cmake" REQUIRED)
    # Vita may relocate executable segments. Keep ARM/Thumb tail-call veneers
    # position independent; absolute veneer literals caused physical crash269.
    add_link_options(-Wl,--pic-veneer)
    target_sources(or2_vita_audio PRIVATE source/audio_output_vita.cpp)
    # libstdc++ uses weak pthread references; retain the static implementation,
    # including pthread_cancel (the std::thread probe) and condition variables.
    target_link_libraries(or2_vita_audio PUBLIC
        "-Wl,--whole-archive,-lpthread,--no-whole-archive"
        SceAudio_stub SceLibKernel_stub SceKernelThreadMgr_stub)
    target_sources(or2_vita_clock PRIVATE source/runtime_clock_vita.cpp)
    target_link_libraries(or2_vita_clock PUBLIC SceLibKernel_stub)
    target_sources(or2_vita_support PRIVATE source/input_vita.cpp)
    target_link_libraries(or2_vita_support PUBLIC SceCtrl_stub)
    # This upstream main explicitly returns a status on every path; renaming it
    # lets the same unchanged control regression run inside the Vita diagnostic.
    add_library(or2_upstream_control_test OBJECT "${OR2_DECOMP_ROOT}/tests/test_control.cpp")
    target_compile_definitions(or2_upstream_control_test PRIVATE main=or2_upstream_control_test)
    target_link_libraries(or2_upstream_control_test PRIVATE or2_r4dius_core)
    add_executable(or2_r4dius_bringup source/main_vita.cpp $<TARGET_OBJECTS:or2_upstream_control_test>)
    add_custom_command(TARGET or2_r4dius_bringup POST_BUILD
        COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DELF=$<TARGET_FILE:or2_r4dius_bringup>"
            -P "${CMAKE_CURRENT_LIST_DIR}/cmake/check_native_threads.cmake" VERBATIM)
    target_link_libraries(or2_r4dius_bringup PRIVATE or2_vita_support or2_vita_clock or2_vita_audio
        SceDisplay_stub SceIofilemgr_stub SceSysmem_stub SceProcessmgr_stub)
    vita_create_self(eboot.bin or2_r4dius_bringup UNSAFE)
    vita_create_vpk(or2-r4dius-bringup.vpk OR2V00001 eboot.bin VERSION 00.03 NAME "OR2 r4dius Bringup"
        FILE "${OR2_DECOMP_ROOT}/README.md" "r4dius-README.md"
        FILE "${OR2_DECOMP_ROOT}/THIRD_PARTY_NOTICES.md" "r4dius-NOTICES.md")
else()
    enable_testing()
    find_package(Threads REQUIRED)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(or2_event_flag_tests tests/test_event_flags.cpp)
    target_include_directories(or2_event_flag_tests PRIVATE "${OR2_DECOMP_ROOT}/src")
    add_test(NAME vita_event_flag_snapshot_bounds COMMAND or2_event_flag_tests)
    add_test(NAME vita_cg_expression_translation COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tests/test_cg_pixel_generation.py")
    target_link_libraries(or2_vita_audio PUBLIC Threads::Threads)
    add_executable(or2_vita_audio_tests tests/test_audio_output.cpp)
    target_link_libraries(or2_vita_audio_tests PRIVATE or2_vita_audio)
    add_test(NAME vita_queued_audio COMMAND or2_vita_audio_tests)
    set_tests_properties(vita_queued_audio PROPERTIES TIMEOUT 20)
    add_executable(or2_vita_port_checks tests/host_main.cpp)
    target_link_libraries(or2_vita_port_checks PRIVATE or2_vita_support)
    add_test(NAME vita_adapter_and_r4dius_arithmetic COMMAND or2_vita_port_checks)
    add_executable(or2_r4dius_control_tests "${OR2_DECOMP_ROOT}/tests/test_control.cpp")
    target_link_libraries(or2_r4dius_control_tests PRIVATE or2_r4dius_core)
    add_test(NAME r4dius_control_unchanged COMMAND or2_r4dius_control_tests)
    add_executable(or2_r4dius_asset_tests "${OR2_DECOMP_ROOT}/tests/test_assets.cpp")
    target_link_libraries(or2_r4dius_asset_tests PRIVATE or2_r4dius_core)
    add_test(NAME r4dius_assets_unchanged COMMAND or2_r4dius_asset_tests)
    add_executable(or2_x87_reduction_tests tests/test_x87_reduction.cpp)
    target_include_directories(or2_x87_reduction_tests PRIVATE "${OR2_DECOMP_ROOT}/src")
    target_compile_options(or2_x87_reduction_tests PRIVATE -ffp-contract=off -fno-fast-math)
    add_test(NAME arm32_x87_against_uint128_reference COMMAND or2_x87_reduction_tests)
    add_executable(or2_vita_clock_tests tests/test_runtime_clock.cpp)
    target_link_libraries(or2_vita_clock_tests PRIVATE or2_vita_clock)
    add_test(NAME vita_runtime_clock COMMAND or2_vita_clock_tests)
    # Exercise the actual reference rasterizer without linking the whole game.
    # This keeps the frame/START path covered by OR2_SANITIZE as well.
    set(cg_vertex_header "${CMAKE_CURRENT_BINARY_DIR}/generated/pc_cg_vertices.hpp")
    add_custom_command(OUTPUT "${cg_vertex_header}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/generate_cg_vertices.py" "${OR2_DECOMP_ROOT}" "${cg_vertex_header}"
        DEPENDS "${CMAKE_CURRENT_LIST_DIR}/tools/generate_cg_vertices.py" "${OR2_DECOMP_ROOT}/switch/shaders/pc_vs_uber_vsh.glsl"
        VERBATIM)
    add_test(NAME vita_cg_vertex_translation COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tests/test_cg_vertex_generation.py")
    add_executable(or2_gpu_vertex_tests tests/test_gpu_vertex_program.cpp source/gpu_vertex_program.cpp source/gpu_up_program.cpp "${cg_vertex_header}")
    target_include_directories(or2_gpu_vertex_tests PRIVATE source "${OR2_DECOMP_ROOT}/src" "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_test(NAME vita_gpu_vertex_program COMMAND or2_gpu_vertex_tests)
    add_executable(or2_gpu_uniform_tests tests/test_gpu_uniform_cache.cpp)
    target_include_directories(or2_gpu_uniform_tests PRIVATE source)
    add_test(NAME vita_gpu_uniform_cache COMMAND or2_gpu_uniform_tests)
    add_executable(or2_frame_profile_tests tests/test_frame_profile.cpp)
    target_include_directories(or2_frame_profile_tests PRIVATE "${OR2_DECOMP_ROOT}/src")
    add_test(NAME vita_frame_profile_policy COMMAND or2_frame_profile_tests)
    add_executable(or2_gpu_point_tests tests/test_gpu_point_program.cpp source/gpu_point_program.cpp)
    target_include_directories(or2_gpu_point_tests PRIVATE source "${OR2_DECOMP_ROOT}/src")
    add_test(NAME vita_gpu_point_input COMMAND or2_gpu_point_tests)
    add_executable(or2_gpu_index_range_tests tests/test_gpu_index_range_cache.cpp)
    target_include_directories(or2_gpu_index_range_tests PRIVATE source)
    target_compile_features(or2_gpu_index_range_tests PRIVATE cxx_std_17)
    add_test(NAME vita_gpu_index_ranges COMMAND or2_gpu_index_range_tests)
    add_executable(or2_gpu_clear_history_tests tests/test_gpu_clear_history.cpp)
    target_compile_features(or2_gpu_clear_history_tests PRIVATE cxx_std_17)
    target_include_directories(or2_gpu_clear_history_tests PRIVATE source)
    add_test(NAME vita_gpu_clear_history COMMAND or2_gpu_clear_history_tests)
    add_executable(or2_gpu_arena_banks_tests tests/test_gpu_arena_banks.cpp)
    target_compile_features(or2_gpu_arena_banks_tests PRIVATE cxx_std_17)
    target_include_directories(or2_gpu_arena_banks_tests PRIVATE source)
    add_test(NAME vita_gpu_arena_banks COMMAND or2_gpu_arena_banks_tests)
    find_package(ZLIB REQUIRED)
    add_executable(or2_vita_scene_tests tests/test_scene_presenter.cpp
        source/gpu_point_program.cpp
        source/frame_sink.cpp source/scene_presenter.cpp source/loading_scene.cpp source/reference_scene_device.cpp
        "${OR2_DECOMP_ROOT}/src/platform/pc_soft_d3d9.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/pc_dds.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/pc_shader_programs.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/pc_shader_programs_generated.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/pc_vertex_shader_setup.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/embedded_shader_data.cpp"
        "${OR2_DECOMP_ROOT}/src/driving/pc_driving.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/frontend_preview_pack.cpp"
        "${OR2_DECOMP_ROOT}/src/platform/game_ui_pack.cpp"
        "${OR2_DECOMP_ROOT}/src/system/exe_image.cpp"
        "${OR2_DECOMP_ROOT}/src/system/sha256.cpp"
        "${OR2_DECOMP_ROOT}/src/system/files.cpp"
        "${OR2_DECOMP_ROOT}/src/ports/pecompact_memory.cpp")
    target_sources(or2_vita_scene_tests PRIVATE source/gpu_vertex_program.cpp "${cg_vertex_header}")
    target_include_directories(or2_vita_scene_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_include_directories(or2_vita_scene_tests PRIVATE source "${OR2_DECOMP_ROOT}/src")
    target_link_libraries(or2_vita_scene_tests PRIVATE or2_r4dius_core ZLIB::ZLIB)
    add_test(NAME vita_scene_pipeline COMMAND or2_vita_scene_tests)
    add_test(NAME vita_gpu_synthetic_cpu_reference COMMAND or2_vita_scene_tests --gpu-reference "${CMAKE_CURRENT_BINARY_DIR}/gpu-fixture-reference.png")
    set_tests_properties(vita_scene_pipeline PROPERTIES TIMEOUT 30 ENVIRONMENT "OR2_EXE=;OR2_EXE_TRACE=")
endif()
