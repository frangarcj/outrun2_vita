cmake_minimum_required(VERSION 3.20)
if(NOT TARGET outrun_native_runtime)
    message(FATAL_ERROR "Configure the upstream root with -DOR2_VITA_PORT_ROOT=<absolute ports/vita path>")
endif()
get_filename_component(PORT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
get_filename_component(OUTER "${PORT}/../.." ABSOLUTE)
include("${OUTER}/config/r4dius.lock.cmake")
find_package(Git REQUIRED)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" rev-parse HEAD
    RESULT_VARIABLE git_status OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT git_status EQUAL 0 OR NOT revision STREQUAL OR2_R4DIUS_REVISION)
    message(FATAL_ERROR "The Vita launcher requires the pinned r4dius revision")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/driving/pc_x87.cpp" x87_source)
if(NOT x87_source MATCHES "OR2_FORCE_PORTABLE_WIDE")
    message(FATAL_ERROR "Apply the recorded ARM32 x87 patch before configuring the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/runtime/game_host.cpp" host_source)
if(NOT host_source MATCHES "OR2_STRICT_PLATFORM_CALLBACKS")
    message(FATAL_ERROR "Apply patches/r4dius/0004-strict-host-callback-accounting.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/platform/pc_vertex_shader_setup.cpp" shader_source)
if(NOT shader_source MATCHES "PC renderer EXE data is not bound")
    message(FATAL_ERROR "Apply patches/r4dius/0005-unbound-renderer-data-check.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/platform/race_ghosts_runtime.cpp" ghost_source)
if(NOT ghost_source MATCHES "event_flag_snapshot")
    message(FATAL_ERROR "Apply patches/r4dius/0006-ghost-event-flag-bounds.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/platform/pc_sound.cpp" sound_source)
if(NOT sound_source MATCHES "negative pitch endpoint")
    message(FATAL_ERROR "Apply patches/r4dius/0007-defined-signed-pitch-scaling.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/platform/pc_soft_d3d9.cpp" clip_source)
if(NOT clip_source MATCHES "Most visible geometry already passes both depth planes")
    message(FATAL_ERROR "Apply patches/r4dius/0008-unclipped-triangle-fast-path.patch before building the launcher")
endif()
if(NOT clip_source MATCHES "A draw-local constant snapshot and a bounded reusable dense cache")
    message(FATAL_ERROR "Apply patches/r4dius/0009-bounded-vertex-cache.patch before building the launcher")
endif()
if(NOT clip_source MATCHES "Write decoded vertices straight into their retained cache slots")
    message(FATAL_ERROR "Apply patches/r4dius/0010-direct-vertex-cache-output.patch before building the launcher")
endif()
option(OR2_VITA_LAUNCH_NATIVE "Link the launcher for a physical PS Vita" OFF)
file(READ "${PROJECT_SOURCE_DIR}/src/runtime/frame_profile.hpp" profile_source)
if(NOT profile_source MATCHES "profile_collection_enabled" OR NOT host_source MATCHES "profile_collection_enabled")
    message(FATAL_ERROR "Apply patches/r4dius/0011-optional-runtime-profiling.patch before building the launcher")
endif()
if(NOT clip_source MATCHES "PcSoftD3D9Device::store_object")
    message(FATAL_ERROR "Apply patches/r4dius/0012-sparse-resource-ownership.patch before building the launcher")
endif()
if(NOT clip_source MATCHES "RasterStorage::Cpu")
    message(FATAL_ERROR "Apply patches/r4dius/0013-external-raster-storage.patch before building the launcher")
endif()
if(NOT clip_source MATCHES "PcSoftD3D9Device::ensure_surface_scratch")
    message(FATAL_ERROR "Apply patches/r4dius/0014-lazy-external-surface-scratch.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/system/perf.hpp" perf_source)
if(NOT perf_source MATCHES "pc_perf_clock")
    message(FATAL_ERROR "Apply patches/r4dius/0015-replaceable-perf-zone-clock.patch before building the launcher")
endif()
file(READ "${PROJECT_SOURCE_DIR}/src/platform/race_area.hpp" race_memory_header)
if(NOT race_memory_header MATCHES "std::array<Built,32>")
    message(FATAL_ERROR "Apply patches/r4dius/0016-race-memory-table-cache.patch before building the launcher")
endif()
option(OR2_LAUNCH_BRINGUP_FLAGS "Use explicit correctness-first optimization for the launcher checks" ON)
# Upstream's host decoder discovery is Linux-specific. Require the existing
# platform libraries for this launcher instead of reaching a silent music stall.
if(NOT OR2_HOST_VORBIS)
    if(OR2_VITA_LAUNCH_NATIVE)
        if(NOT DEFINED VITASDK)
            set(VITASDK "/usr/local/vitasdk" CACHE PATH "VitaSDK installation")
        endif()
        set(vorbis_prefix "${VITASDK}/arm-vita-eabi")
    elseif(APPLE)
        set(vorbis_prefix "/opt/homebrew")
    else()
        set(vorbis_prefix "/usr")
    endif()
    find_path(OR2_LAUNCH_VORBIS_INCLUDE vorbis/vorbisfile.h PATHS "${vorbis_prefix}/include" NO_DEFAULT_PATH REQUIRED)
    find_library(OR2_LAUNCH_VORBISFILE vorbisfile PATHS "${vorbis_prefix}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(OR2_LAUNCH_VORBIS vorbis PATHS "${vorbis_prefix}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(OR2_LAUNCH_OGG ogg PATHS "${vorbis_prefix}/lib" NO_DEFAULT_PATH REQUIRED)
    set_source_files_properties("${PROJECT_SOURCE_DIR}/src/platform/music_stream.cpp"
        DIRECTORY "${PROJECT_SOURCE_DIR}"
        PROPERTIES COMPILE_DEFINITIONS OR2_HAVE_VORBIS=1)
    # Vita's SDK include root is already implicit. Adding it with -I would
    # reorder libstdc++'s include_next search and hide the C library headers.
    if(NOT OR2_VITA_LAUNCH_NATIVE)
        set_source_files_properties("${PROJECT_SOURCE_DIR}/src/platform/music_stream.cpp"
            DIRECTORY "${PROJECT_SOURCE_DIR}"
            PROPERTIES INCLUDE_DIRECTORIES "${OR2_LAUNCH_VORBIS_INCLUDE}")
    endif()
    target_link_libraries(outrun_native_runtime PUBLIC "${OR2_LAUNCH_VORBISFILE}" "${OR2_LAUNCH_VORBIS}" "${OR2_LAUNCH_OGG}")
endif()
if(OR2_LAUNCH_BRINGUP_FLAGS)
    foreach(name pc_network_tr.cpp bulk_tr.cpp race_network_cars_tr.cpp)
        file(STRINGS "${PROJECT_SOURCE_DIR}/src/platform/${name}" preamble LIMIT_COUNT 5)
        if(NOT preamble MATCHES "OR2_EXTERNAL_OPTIMIZATION")
            message(FATAL_ERROR "Apply the recorded optimization-guard patch: ${name}")
        endif()
    endforeach()
    # Mechanical translations can have hundreds of thousands of statements.
    # Keep this bring-up policy explicit; tune it only after functional checks.
    set(OR2_VITA_TRANSLATED_OPT_LEVEL "0" CACHE STRING "Optimization level for large reconstructed Vita units")
    if(NOT OR2_VITA_TRANSLATED_OPT_LEVEL MATCHES "^[0-3]$")
        message(FATAL_ERROR "OR2_VITA_TRANSLATED_OPT_LEVEL must be 0, 1, 2 or 3")
    endif()
    file(GLOB large_translations "${PROJECT_SOURCE_DIR}/src/platform/*_tr.cpp")
    list(APPEND large_translations "${PROJECT_SOURCE_DIR}/src/platform/pc_network.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/bulk_fallback.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/race_translated.cpp")
    # Extra options for these units only (e.g. -fno-profile-arcs: cold and
    # very slow to compile instrumented).
    set(OR2_VITA_TRANSLATED_EXTRA_OPTIONS "" CACHE STRING "Additional compile options for large reconstructed Vita units")
    set_source_files_properties(${large_translations} DIRECTORY "${PROJECT_SOURCE_DIR}"
        PROPERTIES COMPILE_OPTIONS "-O${OR2_VITA_TRANSLATED_OPT_LEVEL};${OR2_VITA_TRANSLATED_EXTRA_OPTIONS}"
                   COMPILE_DEFINITIONS "OR2_EXTERNAL_OPTIMIZATION=1")
    # As slow to compile instrumented, but optimized with the native runtime.
    set_property(SOURCE "${PROJECT_SOURCE_DIR}/src/platform/race_end_runtime.cpp" DIRECTORY "${PROJECT_SOURCE_DIR}"
        APPEND PROPERTY COMPILE_OPTIONS "${OR2_VITA_TRANSLATED_EXTRA_OPTIONS}")
    set(OR2_VITA_CORE_OPT_LEVEL "0" CACHE STRING "Optimization level for the experimental native runtime")
    if(NOT OR2_VITA_CORE_OPT_LEVEL MATCHES "^[0-3]$")
        message(FATAL_ERROR "OR2_VITA_CORE_OPT_LEVEL must be 0, 1, 2 or 3")
    endif()
    target_compile_options(outrun_native_runtime PRIVATE "-O${OR2_VITA_CORE_OPT_LEVEL}" -ffp-contract=off -fno-fast-math)
    # The synthetic pixel/animation suites establish the reference path before
    # optimizing it. Keep the very large translated game units at their own level.
    set(OR2_VITA_REFERENCE_RENDER_OPT_LEVEL "2" CACHE STRING "Optimization level for the verified reference CPU renderer")
    if(NOT OR2_VITA_REFERENCE_RENDER_OPT_LEVEL MATCHES "^[0-3]$")
        message(FATAL_ERROR "OR2_VITA_REFERENCE_RENDER_OPT_LEVEL must be 0, 1, 2 or 3")
    endif()
    set_source_files_properties(
        "${PROJECT_SOURCE_DIR}/src/platform/pc_soft_d3d9.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_dds.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_shader_programs.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_shader_programs_generated.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_render_flush.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_render_queue.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_vertex_shader_setup.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/vehicle_model_draw.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/pc_pmt_loader.cpp"
        DIRECTORY "${PROJECT_SOURCE_DIR}"
        PROPERTIES COMPILE_OPTIONS "-O${OR2_VITA_REFERENCE_RENDER_OPT_LEVEL}")
    # Keep the experiment confined to one mapped-memory/race-area unit. The
    # portable x87 differential does not validate optimizing the whole engine.
    set(OR2_VITA_RACE_AREA_OPT_LEVEL "0" CACHE STRING "Optimization level for the separately checked race-area unit")
    if(NOT OR2_VITA_RACE_AREA_OPT_LEVEL MATCHES "^[0-3]$")
        message(FATAL_ERROR "OR2_VITA_RACE_AREA_OPT_LEVEL must be 0, 1, 2 or 3")
    endif()
    set_source_files_properties("${PROJECT_SOURCE_DIR}/src/platform/race_area.cpp"
        DIRECTORY "${PROJECT_SOURCE_DIR}"
        PROPERTIES COMPILE_OPTIONS "-O${OR2_VITA_RACE_AREA_OPT_LEVEL}")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(cg_vertex_header "${CMAKE_CURRENT_BINARY_DIR}/generated/pc_cg_vertices.hpp")
add_custom_command(OUTPUT "${cg_vertex_header}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_cg_vertices.py" "${PROJECT_SOURCE_DIR}" "${cg_vertex_header}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../tools/generate_cg_vertices.py" "${PROJECT_SOURCE_DIR}/switch/shaders/pc_vs_uber_vsh.glsl"
    VERBATIM)
add_library(or2_launch_platform STATIC
    "${PORT}/source/input.cpp" "${PORT}/source/audio_output.cpp"
    "${PORT}/source/runtime_clock.cpp" "${PORT}/source/frame_sink.cpp" "${PORT}/source/reference_scene_device.cpp"
    "${PORT}/source/scene_presenter.cpp" "${PORT}/source/loading_scene.cpp")
target_sources(or2_launch_platform PRIVATE "${PORT}/source/gpu_up_program.cpp" "${PORT}/source/gpu_vertex_program.cpp" "${cg_vertex_header}")
target_sources(or2_launch_platform PRIVATE "${PORT}/source/gpu_point_program.cpp")
target_include_directories(or2_launch_platform PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(or2_launch_platform PUBLIC "${PORT}/source")
target_compile_features(or2_launch_platform PUBLIC cxx_std_17)
target_compile_definitions(or2_launch_platform PUBLIC OR2_X87_FAST=1)
target_compile_options(or2_launch_platform PRIVATE -Wall -Wextra -ffp-contract=off -fno-fast-math)
target_link_libraries(or2_launch_platform PUBLIC outrun_native_runtime outrun_control m)
add_library(or2_launch_game STATIC "${PORT}/source/game_launch.cpp" "${PROJECT_SOURCE_DIR}/src/runtime/game_host.cpp")
target_compile_definitions(or2_launch_game PRIVATE OR2_STRICT_PLATFORM_CALLBACKS=1)
target_link_libraries(or2_launch_game PUBLIC or2_launch_platform)
target_compile_features(or2_launch_game PUBLIC cxx_std_17)
target_compile_options(or2_launch_game PRIVATE -Wall -Wextra -ffp-contract=off -fno-fast-math)
if(OR2_LAUNCH_BRINGUP_FLAGS)
    target_compile_options(or2_launch_game PRIVATE "-O${OR2_VITA_CORE_OPT_LEVEL}")
endif()
if(OR2_VITA_LAUNCH_NATIVE)
    if(NOT CMAKE_CROSSCOMPILING OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "Native launcher requires the 32-bit VitaSDK toolchain")
    endif()
    if(NOT DEFINED VITASDK)
        set(VITASDK "/usr/local/vitasdk" CACHE PATH "VitaSDK installation")
    endif()
    include("${VITASDK}/share/vita.cmake" REQUIRED)
    # Vita may relocate executable segments. Keep ARM/Thumb tail-call veneers
    # position independent; absolute veneer literals caused physical crash269.
    add_link_options(-Wl,--pic-veneer)
    target_sources(or2_launch_platform PRIVATE
        "${PORT}/source/input_vita.cpp" "${PORT}/source/audio_output_vita.cpp"
        "${PORT}/source/runtime_clock_vita.cpp" "${PORT}/source/frame_sink_vita.cpp"
        "${PORT}/source/startup_message_vita.cpp")
    # VitaSDK's own text screen, for messages before the renderer starts. Built as
    # C++: enabling C here would test the compiler with the final linker flags.
    set(debug_screen "${VITASDK}/share/gcc-arm-vita-eabi/samples/common")
    target_sources(or2_launch_platform PRIVATE "${debug_screen}/debugScreen.c")
    set_source_files_properties("${debug_screen}/debugScreen.c" PROPERTIES LANGUAGE CXX COMPILE_OPTIONS -w)
    set_source_files_properties("${PORT}/source/startup_message_vita.cpp" PROPERTIES INCLUDE_DIRECTORIES "${debug_screen}")
    # libstdc++ references several pthread entry points weakly, including its
    # pthread_cancel multithreading probe. A normal static link leaves these
    # unresolved and std::thread rejects startup (mutex/condition ops also fail).
    target_link_libraries(or2_launch_platform PUBLIC
        "-Wl,--whole-archive,-lpthread,--no-whole-archive" SceAudio_stub SceCtrl_stub
        SceDisplay_stub SceIofilemgr_stub SceSysmem_stub SceProcessmgr_stub
        SceLibKernel_stub SceKernelThreadMgr_stub)
    add_executable(or2_vita_launcher main_vita.cpp)
    set(OR2_VITA_VERSION "development" CACHE STRING "Version written in launcher.txt")
    target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_VERSION="${OR2_VITA_VERSION}")
    option(OR2_VITA_RELEASE "Public build: vitaGL without measurement code; refuses the measurement options" OFF)
    option(OR2_VITA_PROFILE "Collect development frame/renderer profiles in the native launcher" OFF)
    target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_PROFILE=$<BOOL:${OR2_VITA_PROFILE}>)
    target_compile_options(or2_vita_launcher PRIVATE -ffp-contract=off -fno-fast-math)
    foreach(strict_target outrun_control outrun_asset_views outrun_pc_pmt)
        target_compile_options(${strict_target} PRIVATE -ffp-contract=off -fno-fast-math)
    endforeach()
    # Keep the archive flags atomic: CMake can move a repeated pthread library
    # outside separate whole-archive flags when vitaGL adds cyclic dependencies.
    add_custom_command(TARGET or2_vita_launcher POST_BUILD
        COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DELF=$<TARGET_FILE:or2_vita_launcher>"
            -P "${PORT}/cmake/check_native_threads.cmake" VERBATIM)
    option(OR2_VITA_MAX_CLOCKS "Request 444/222/222/166 MHz ARM/bus/GPU/crossbar clocks at startup, logging each result" OFF)
    if(OR2_VITA_MAX_CLOCKS)
        target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_MAX_CLOCKS=1)
        target_link_libraries(or2_vita_launcher PRIVATE ScePower_stub)
    endif()
    # Measurement builds only: libperf PMU zones need libperf.skprx loaded
    # (LPRFLOAD0) and package the user module, which the app loads at start.
    option(OR2_VITA_LIBPERF "Count render-thread PMU cycles/events per renderer zone with libperf" OFF)
    set(OR2_LIBPERF_ROOT "${OUTER}/../libperf" CACHE PATH "libperf source tree with an existing build/ directory")
    set(or2_libperf_files)
    if(OR2_VITA_LIBPERF)
        set(libperf_user "${OR2_LIBPERF_ROOT}/build/user")
        foreach(required "${OR2_LIBPERF_ROOT}/include/libperf.h" "${libperf_user}/libperf.suprx" "${libperf_user}/user_stubs/libScePerf_stub_weak.a")
            if(NOT EXISTS "${required}")
                message(FATAL_ERROR "OR2_VITA_LIBPERF needs ${required}")
            endif()
        endforeach()
        target_sources(or2_launch_platform PRIVATE "${PORT}/source/perf_cycles.cpp")
        target_include_directories(or2_launch_platform PRIVATE "${OR2_LIBPERF_ROOT}/include")
        target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_LIBPERF=1)
        target_compile_definitions(or2_launch_game PRIVATE OR2_VITA_LIBPERF=1)
        target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_LIBPERF=1)
        set_source_files_properties(
            "${PROJECT_SOURCE_DIR}/src/platform/menu_audio.cpp"
            "${PROJECT_SOURCE_DIR}/src/platform/pc_sound.cpp"
            DIRECTORY "${PROJECT_SOURCE_DIR}"
            PROPERTIES COMPILE_DEFINITIONS OR2_VITA_LIBPERF=1)
        target_include_directories(or2_vita_launcher PRIVATE "${OR2_LIBPERF_ROOT}/include")
        target_link_libraries(or2_launch_platform PUBLIC "${libperf_user}/user_stubs/libScePerf_stub_weak.a" ScePower_stub)
        set(or2_libperf_files FILE "${libperf_user}/libperf.suprx" "libperf.suprx"
            FILE "${OR2_LIBPERF_ROOT}/LICENSE" "licenses/libperf-LICENSE.txt")
    endif()
    option(OR2_VITA_GPU_TIMING "Link the separately pinned vitaGL GPU timing/Razor measurement archive" OFF)
    option(OR2_VITA_GPU "Use GXM-accelerated rasterization and pixel shaders via vitaGL" OFF)
    if(OR2_VITA_RELEASE AND (OR2_VITA_LIBPERF OR OR2_VITA_GPU_TIMING OR OR2_VITA_UNCAPPED OR OR2_VITA_PROFILE
            OR OR2_VITA_GPU_DIAGNOSTICS OR OR2_VITA_CAPTURE_SCANOUT
            OR (OR2_VITA_PGO_DUMP_FRAME AND NOT OR2_VITA_VERSION STREQUAL "training")))
        message(FATAL_ERROR "OR2_VITA_RELEASE excludes every measurement and diagnostic option")
    endif()
    if(OR2_VITA_RELEASE)
        target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_RELEASE=1)
    endif()
    if(OR2_VITA_GPU)
        include("${PORT}/cmake/vitagl.cmake")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(cg_header "${CMAKE_CURRENT_BINARY_DIR}/generated/pc_cg_pixels.hpp")
        add_custom_command(OUTPUT "${cg_header}"
            COMMAND "${Python3_EXECUTABLE}" "${PORT}/tools/generate_cg_pixels.py" "${PROJECT_SOURCE_DIR}" "${cg_header}"
            DEPENDS "${PORT}/tools/generate_cg_pixels.py"
                "${PROJECT_SOURCE_DIR}/switch/shaders/pc_ps11_uber_fsh.glsl"
                "${PROJECT_SOURCE_DIR}/switch/shaders/pc_ps14_uber_fsh.glsl"
            VERBATIM)
        target_sources(or2_launch_platform PRIVATE "${PORT}/source/vitagl_device.cpp" "${PORT}/source/threaded_device.cpp" "${cg_header}")
        set(OR2_VITA_PGO_DUMP_FRAME "" CACHE STRING "Profile-generating builds: present number at which to write the gcov counters")
        if(OR2_VITA_PGO_DUMP_FRAME)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_PGO_DUMP_FRAME=${OR2_VITA_PGO_DUMP_FRAME})
            target_sources(or2_launch_platform PRIVATE "${PORT}/source/pgo_dump.cpp")
            target_link_libraries(or2_launch_platform PUBLIC gcov)
        endif()
        option(OR2_VITA_UNCAPPED "Measurement: present without waiting for vblank" OFF)
        if(OR2_VITA_UNCAPPED)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_UNCAPPED=1)
        endif()
        option(OR2_VITA_RENDER_THREAD "Replay the game's D3D9 calls on a separate vitaGL render thread" OFF)
        if(OR2_VITA_RENDER_THREAD)
            target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_RENDER_THREAD=1)
        endif()
        target_include_directories(or2_launch_platform PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
        target_compile_definitions(or2_launch_platform PUBLIC OR2_VITA_GPU=1)
        option(OR2_VITA_WIDESCREEN "Render natively at 960x544 16:9 Hor+ widescreen directly to the display framebuffer" ON)
        if(OR2_VITA_WIDESCREEN)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_WIDESCREEN=1)
            target_compile_definitions(or2_launch_game PRIVATE OR2_VITA_WIDESCREEN=1)
        endif()
        option(OR2_VITA_GPU_UP "Run immediate vertex layouts and programs on GPU" OFF)
        if(OR2_VITA_GPU_UP)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_GPU_UP=1)
            target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_GPU_UP=1)
        endif()
        option(OR2_VITA_GPU_INDEXED "Run recovered indexed vertex programs on GPU" OFF)
        if(OR2_VITA_GPU_INDEXED)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_GPU_INDEXED=1)
            target_compile_definitions(or2_vita_launcher PRIVATE OR2_VITA_GPU_INDEXED=1)
        endif()
        if(OR2_VITA_GPU_UP AND NOT OR2_VITA_GPU_INDEXED)
            message(FATAL_ERROR "OR2_VITA_GPU_UP requires OR2_VITA_GPU_INDEXED")
        endif()
        option(OR2_VITA_GPU_DIAGNOSTICS "Privately dump local texture inputs and sampled draw states" OFF)
        if(OR2_VITA_GPU_DIAGNOSTICS)
            target_compile_definitions(or2_launch_platform PRIVATE OR2_VITA_GPU_DIAGNOSTICS=1)
            target_sources(or2_launch_platform PRIVATE "${PORT}/source/gxm_draw_trace.cpp")
            target_link_options(or2_launch_platform PUBLIC
                "-Wl,--wrap=sceGxmShaderPatcherCreateFragmentProgram,--wrap=sceGxmSetFragmentProgram,--wrap=sceGxmSetFragmentDefaultUniformBuffer,--wrap=sceGxmSetFragmentTexture,--wrap=sceGxmDraw"
                "-Wl,--wrap=sceGxmShaderPatcherCreateVertexProgram,--wrap=sceGxmSetVertexProgram,--wrap=sceGxmSetVertexStream,--wrap=sceGxmSetViewport"
                "-Wl,--wrap=sceGxmBeginScene,--wrap=sceGxmEndScene")
        endif()
        or2_link_vitagl(or2_launch_platform)
        add_executable(or2_gpu_backend_probe "${PORT}/gpu-probe/backend.cpp")
        target_compile_options(or2_gpu_backend_probe PRIVATE -ffp-contract=off -fno-fast-math)
        target_include_directories(or2_gpu_backend_probe PRIVATE "${PORT}/tests")
        target_link_libraries(or2_gpu_backend_probe PRIVATE or2_launch_platform)
        if(OR2_VITA_GPU_UP)
            target_compile_definitions(or2_gpu_backend_probe PRIVATE OR2_VITA_GPU_UP=1)
        endif()
        vita_create_self(gpu_probe_eboot.bin or2_gpu_backend_probe UNSAFE)
        set(or2_gpu_notices
            FILE "${PORT}/licenses/NOTICES.md" "NOTICES.md"
            FILE "${PORT}/licenses/vitaGL-COPYING.txt" "licenses/vitaGL-COPYING.txt"
            FILE "${PORT}/licenses/vitaGL-COPYING.LESSER.txt" "licenses/vitaGL-COPYING.LESSER.txt"
            FILE "${PORT}/licenses/vitaShaRK-LICENSE.txt" "licenses/vitaShaRK-LICENSE.txt"
            FILE "${PORT}/licenses/mathneon-LICENSE.txt" "licenses/mathneon-LICENSE.txt")
        vita_create_vpk(or2-gpu-backend-probe.vpk OR2V00004 gpu_probe_eboot.bin VERSION 00.01 NAME "OR2 GPU Backend Probe" ${or2_gpu_notices})
    endif()
    target_link_libraries(or2_vita_launcher PRIVATE or2_launch_game)
    option(OR2_VITA_CAPTURE_SCANOUT "Capture submitted CPU framebuffers for emulator diagnostics" OFF)
    if(OR2_VITA_CAPTURE_SCANOUT)
        target_sources(or2_vita_launcher PRIVATE "${PORT}/tests/capture_scanout_vita.cpp")
        target_link_options(or2_vita_launcher PRIVATE "-Wl,--wrap=sceDisplaySetFrameBuf")
    endif()
    target_link_options(or2_vita_launcher PRIVATE "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/launcher.map")
    target_link_options(or2_vita_launcher PRIVATE "-Wl,--wrap=abort,--wrap=__assert_func,--wrap=_ZSt21__glibcxx_assert_failPKciS0_S0_")
    vita_create_self(launcher_eboot.bin or2_vita_launcher UNSAFE)
    # Request the extended application memory mode for the 160/256 MiB heap
    # and graphics pools. This metadata is not a physical allocation proof.
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
    vita_create_vpk(or2-vita-launcher.vpk OR2V00002 launcher_eboot.bin VERSION 00.10 NAME "OutRun 2006 (beta)"
        FILE "${PORT}/sce_sys/icon0.png" "sce_sys/icon0.png"
        FILE "${PORT}/sce_sys/livearea/contents/bg.png" "sce_sys/livearea/contents/bg.png"
        FILE "${PORT}/sce_sys/livearea/contents/startup.png" "sce_sys/livearea/contents/startup.png"
        FILE "${PORT}/sce_sys/livearea/contents/template.xml" "sce_sys/livearea/contents/template.xml"
        FILE "${PROJECT_SOURCE_DIR}/README.md" "r4dius-README.md"
        FILE "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "r4dius-NOTICES.md"
        FILE "${PORT}/licenses/vorbis-COPYING.txt" "licenses/vorbis-COPYING.txt"
        FILE "${PORT}/licenses/ogg-COPYING.txt" "licenses/ogg-COPYING.txt"
        ${or2_gpu_notices} ${or2_libperf_files})
else()
    find_package(Threads REQUIRED)
    target_link_libraries(or2_launch_platform PUBLIC Threads::Threads)
    # The render-thread recorder also runs over the CPU reference device:
    # host runs compare its frames with the direct device's.
    target_sources(or2_launch_platform PRIVATE "${PORT}/source/threaded_device.cpp")
    add_executable(or2_vita_launcher main_host.cpp)
    target_link_libraries(or2_vita_launcher PRIVATE or2_launch_game)
    add_executable(or2_vita_scene_tests "${PORT}/tests/test_scene_presenter.cpp")
    target_link_libraries(or2_vita_scene_tests PRIVATE or2_launch_platform)
    add_test(NAME vita_launch_frame_pipeline COMMAND or2_vita_scene_tests)
    add_test(NAME vita_launch_gpu_synthetic_cpu_reference COMMAND or2_vita_scene_tests --gpu-reference "${CMAKE_CURRENT_BINARY_DIR}/gpu-fixture-reference.png")
    set_tests_properties(vita_launch_frame_pipeline PROPERTIES ENVIRONMENT "OR2_EXE=;OR2_EXE_TRACE=" TIMEOUT 30)
    add_executable(or2_threaded_device_tests "${PORT}/tests/test_threaded_device.cpp")
    target_link_libraries(or2_threaded_device_tests PRIVATE or2_launch_platform)
    foreach(stages 1 2)
        add_test(NAME vita_launch_threaded_device_${stages} COMMAND or2_threaded_device_tests ${stages})
        set_tests_properties(vita_launch_threaded_device_${stages} PROPERTIES TIMEOUT 60)
    endforeach()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME vita_launch_cg_expression_translation COMMAND "${Python3_EXECUTABLE}" "${PORT}/tests/test_cg_pixel_generation.py")
    add_test(NAME vita_launch_cg_vertex_translation COMMAND "${Python3_EXECUTABLE}" "${PORT}/tests/test_cg_vertex_generation.py")
    add_executable(or2_gpu_vertex_tests "${PORT}/tests/test_gpu_vertex_program.cpp")
    target_link_libraries(or2_gpu_vertex_tests PRIVATE or2_launch_platform)
    add_test(NAME vita_launch_gpu_vertex_program COMMAND or2_gpu_vertex_tests)
    add_executable(or2_gpu_uniform_tests "${PORT}/tests/test_gpu_uniform_cache.cpp")
    target_include_directories(or2_gpu_uniform_tests PRIVATE "${PORT}/source")
    add_test(NAME vita_launch_gpu_uniform_cache COMMAND or2_gpu_uniform_tests)
    add_executable(or2_race_memory_tests "${PORT}/tests/test_race_memory.cpp")
    target_link_libraries(or2_race_memory_tests PRIVATE or2_launch_platform)
    add_test(NAME vita_launch_race_memory COMMAND or2_race_memory_tests)
    set_tests_properties(vita_launch_race_memory PROPERTIES ENVIRONMENT "OR2_MEMORY_BUILD_CHECK=1" TIMEOUT 30)
    add_executable(or2_f24_simd_tests "${PORT}/tests/test_f24_simd.cpp")
    target_include_directories(or2_f24_simd_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    target_compile_options(or2_f24_simd_tests PRIVATE -ffp-contract=off -fno-fast-math)
    add_test(NAME vita_launch_f24_simd COMMAND or2_f24_simd_tests)
    add_executable(or2_frame_profile_tests "${PORT}/tests/test_frame_profile.cpp")
    target_include_directories(or2_frame_profile_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    add_test(NAME vita_launch_frame_profile_policy COMMAND or2_frame_profile_tests)
    add_executable(or2_gpu_point_tests "${PORT}/tests/test_gpu_point_program.cpp")
    target_link_libraries(or2_gpu_point_tests PRIVATE or2_launch_platform)
    add_test(NAME vita_launch_gpu_point_input COMMAND or2_gpu_point_tests)
    add_executable(or2_gpu_index_range_tests "${PORT}/tests/test_gpu_index_range_cache.cpp")
    target_include_directories(or2_gpu_index_range_tests PRIVATE "${PORT}/source")
    target_compile_features(or2_gpu_index_range_tests PRIVATE cxx_std_17)
    add_test(NAME vita_launch_gpu_index_ranges COMMAND or2_gpu_index_range_tests)
    add_executable(or2_gpu_clear_history_tests "${PORT}/tests/test_gpu_clear_history.cpp")
    target_compile_features(or2_gpu_clear_history_tests PRIVATE cxx_std_17)
    target_include_directories(or2_gpu_clear_history_tests PRIVATE "${PORT}/source")
    add_test(NAME vita_launch_gpu_clear_history COMMAND or2_gpu_clear_history_tests)
    add_executable(or2_gpu_arena_banks_tests "${PORT}/tests/test_gpu_arena_banks.cpp")
    target_compile_features(or2_gpu_arena_banks_tests PRIVATE cxx_std_17)
    target_include_directories(or2_gpu_arena_banks_tests PRIVATE "${PORT}/source")
    add_test(NAME vita_launch_gpu_arena_banks COMMAND or2_gpu_arena_banks_tests)
    add_test(NAME vita_launch_rejects_invalid_data
        COMMAND "${Python3_EXECUTABLE}" "${PORT}/tests/test_launch_rejection.py" "$<TARGET_FILE:or2_vita_launcher>")
    set_tests_properties(vita_launch_rejects_invalid_data PROPERTIES ENVIRONMENT "OR2_EXE=;OR2_EXE_TRACE=" TIMEOUT 30)
endif()
