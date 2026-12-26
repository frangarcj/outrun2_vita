#!/bin/bash
# Builds build/vita-launcher/or2-vita-launcher.vpk. Needs VitaSDK, git, cmake, ninja and python3.
set -euo pipefail
port="$(cd "$(dirname "$0")" && pwd)"
upstream="$port/third_party/outrun2-decomp"
revision=e1e1c592b802a6f3f7020a676abd3ba1be479e62
jobs="${JOBS:-4}"
export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"

if [ ! -e "$upstream/.vita-patches-applied" ]; then
    if [ -e "$upstream" ]; then
        echo "$upstream is incomplete: remove it and run this again" >&2
        exit 1
    fi
    git init -q "$upstream"
    git -C "$upstream" fetch -q --depth 1 https://github.com/r4dius/outrun2-decomp.git "$revision"
    git -C "$upstream" checkout -q --detach FETCH_HEAD
    for patch in "$port"/patches/r4dius/*.patch; do
        git -C "$upstream" apply "$patch"
    done
    touch "$upstream/.vita-patches-applied"
fi

make -C "$port/../vitaGL" -j"$jobs" HAVE_CUSTOM_HEAP=1 SAFE_UNIFORMS=1 NO_SPLASHSCREEN=1 HAVE_SHADER_CACHE=1 \
    NO_DMAC=1 SINGLE_THREADED_GC=1 HAVE_VERTEX_LAYOUT_CACHE=1

cmake -G Ninja -S "$upstream" -B "$port/build" \
    -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" -DVITASDK="$VITASDK" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXE_LINKER_FLAGS=-Wl,-z,nocopyreloc \
    -DOR2_PC_ASSET_ROOT= -DOR2_PC_EXECUTABLE= -DOR2_X87_FAST=ON \
    -DOR2_VITA_PORT_ROOT="$port/ports/vita" -DOR2_VITAGL_SOURCE_ROOT="$port/../vitaGL" \
    -DOR2_VITA_LAUNCH_NATIVE=ON -DOR2_VITA_RELEASE=ON -DOR2_VITA_VERSION="${VERSION:-self-built}" \
    -DOR2_VITA_GPU=ON -DOR2_VITA_GPU_INDEXED=ON -DOR2_VITA_GPU_UP=ON \
    -DOR2_VITA_RENDER_THREAD=ON -DOR2_VITA_WIDESCREEN=ON -DOR2_VITA_MAX_CLOCKS=ON \
    -DOR2_VITA_CORE_OPT_LEVEL=3 -DOR2_VITA_RACE_AREA_OPT_LEVEL=3 \
    -DOR2_VITA_REFERENCE_RENDER_OPT_LEVEL=3 -DOR2_VITA_TRANSLATED_OPT_LEVEL=2
ninja -C "$port/build" -j"$jobs" vita-launcher/or2-vita-launcher.vpk
echo "$port/build/vita-launcher/or2-vita-launcher.vpk"
