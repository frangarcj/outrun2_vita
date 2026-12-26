cmake_minimum_required(VERSION 3.20)
set(VITASDK "/usr/local/vitasdk" CACHE PATH "VitaSDK installation")
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${VITASDK}/share/vita.toolchain.cmake" CACHE FILEPATH "Vita toolchain")
endif()
project(or2_vita_gpu_probe LANGUAGES C CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/vitagl.cmake")
add_executable(or2_gpu_probe main.c)
set_target_properties(or2_gpu_probe PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(or2_gpu_probe PRIVATE "-Wl,--whole-archive,-lpthread,--no-whole-archive")
add_custom_command(TARGET or2_gpu_probe POST_BUILD
    COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DELF=$<TARGET_FILE:or2_gpu_probe>"
        -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/check_native_threads.cmake" VERBATIM)
target_compile_options(or2_gpu_probe PRIVATE -Wall -Wextra -Werror -O2 -fno-fast-math)
option(OR2_GPU_PROBE_VISUAL_ONLY "Validate through emulator screenshots; omit unsupported emulated GPU-to-RAM readback" OFF)
if(OR2_GPU_PROBE_VISUAL_ONLY)
    target_compile_definitions(or2_gpu_probe PRIVATE OR2_GPU_PROBE_VISUAL_ONLY=1)
endif()
or2_link_vitagl(or2_gpu_probe)
vita_create_self(eboot.bin or2_gpu_probe UNSAFE)
vita_create_vpk(or2-gpu-probe.vpk OR2V00003 eboot.bin VERSION 00.01 NAME "OR2 GPU Probe"
    FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/vitaGL-COPYING.txt" "licenses/vitaGL-COPYING.txt"
    FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/vitaGL-COPYING.LESSER.txt" "licenses/vitaGL-COPYING.LESSER.txt"
    FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/vitaShaRK-LICENSE.txt" "licenses/vitaShaRK-LICENSE.txt"
    FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/mathneon-LICENSE.txt" "licenses/mathneon-LICENSE.txt")
