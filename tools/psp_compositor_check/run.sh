#!/bin/sh
# Compare the PSP renderer's software compositor with the desktop OpenGL3 renderer.
#
# Needs a Linux desktop build environment for OpenOMF (see BUILD.md) and a working OpenGL 3.3 driver.
# Without a display, it starts Xvfb (Mesa's software OpenGL works there).
#
# Usage: sh tools/psp_compositor_check/run.sh [build-dir]
set -eu

SRC_DIR=$(cd "$(dirname "$0")/../.." && pwd)
BUILD_DIR=${1:-"$SRC_DIR/build/compositor-check"}

cmake -S "$SRC_DIR" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DUSE_MINIUPNPC=OFF -DUSE_NATPMP=OFF -DUSE_CONFUSE=OFF -DUSE_ZIP=OFF \
    -DENABLE_MODMANAGER=OFF -DBUILD_LANGUAGES=OFF -DOMF_VIDEO_RENDERERS=opengl3
cmake --build "$BUILD_DIR" --target openomf_core

OBJECTS=$(find "$BUILD_DIR/CMakeFiles/openomf_core.dir" -name '*.o')
# shellcheck disable=SC2086
cc -O2 -std=gnu11 -DUSE_EXTENDED_PALETTE -I"$SRC_DIR/src" -I"$BUILD_DIR/src" \
    $(pkg-config --cflags sdl2) \
    "$SRC_DIR/tools/psp_compositor_check/compositor_check.c" \
    "$SRC_DIR/src/video/renderers/psp/soft_compositor.c" \
    $OBJECTS -o "$BUILD_DIR/compositor_check" \
    $(pkg-config --libs sdl2 SDL2_mixer epoxy libxmp libenet opusfile libpng) -lm

export OPENOMF_RESOURCE_PATH="$SRC_DIR"
if [ -z "${DISPLAY:-}" ]; then
    Xvfb :97 -screen 0 640x480x24 >/dev/null 2>&1 &
    XVFB_PID=$!
    trap 'kill $XVFB_PID' EXIT
    sleep 1
    export DISPLAY=:97
fi
"$BUILD_DIR/compositor_check"
