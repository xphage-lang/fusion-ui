#!/bin/sh
# Build the Fusion desktop shell (Linux/X11 + Vulkan).
#
#   sh backends/desktop/linux/build.sh [output-binary]
#
# Needs: XPhage compiler ($XPHAGE, else the sibling checkout
# build, else xphage on PATH), its xprt runtime source
# ($XPHAGE_REPO, default the sibling checkout), a C++17
# compiler, Xlib headers/lib, and Vulkan headers (system, or
# the Android NDK sysroot copy used headers-only like
# tests/vulkan/run_vulkan_host.sh). Vulkan itself is dlopen()ed
# at runtime -- no link-time libvulkan dependency.
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../../.." && pwd)
OUT="${1:-$ROOT/backends/desktop/linux/fusion-desktop}"
if [ -n "${XPHAGE:-}" ]; then
    BIN=$XPHAGE
elif [ -x "$HOME/workspace/xphage_analysis/X-Phage/build/xphage" ]; then
    BIN=$HOME/workspace/xphage_analysis/X-Phage/build/xphage
else
    BIN=xphage
fi
XPHAGE_REPO="${XPHAGE_REPO:-$HOME/workspace/xphage_analysis/X-Phage}"
# Installed-toolchain layout (setup-xphage CI): xprt.c ships in
# $XPHAGE_HOME when there is no sibling checkout.
if [ ! -e "$XPHAGE_REPO/xprt/xprt.c" ] && [ -n "${XPHAGE_HOME:-}" ] && \
   [ -e "$XPHAGE_HOME/xprt/xprt.c" ]; then
    XPHAGE_REPO="$XPHAGE_HOME"
fi
NDK="${ANDROID_NDK:-$HOME/workspace/tools/android/sdk/ndk/27.2.12479018}"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# Engine TU: widgets scene entry + canonical engine list
# (src/MODULES.md), generated main renamed, shell appended --
# the same TU shape as the Android shell build.
(cd "$WORK" && "$BIN" --emit=cpp \
    "$ROOT/examples/widgets.xp" \
    "$ROOT/src/aeoncorex/fusion/fusion.xp" \
    "$ROOT/src/aeoncorex/fusion/font/font.xp" \
    "$ROOT/src/aeoncorex/fusion/core/core.xp" \
    "$ROOT/src/aeoncorex/fusion/widgets/widgets.xp" \
    "$ROOT/src/aeoncorex/fusion/text/text.xp" \
    "$ROOT/src/aeoncorex/fusion/layout/layout.xp" \
    "$ROOT/src/aeoncorex/fusion/input/input.xp" \
    "$ROOT/src/aeoncorex/fusion/animation/animation.xp" \
    "$ROOT/src/aeoncorex/fusion/render/render.xp" \
    "$ROOT/src/aeoncorex/fusion/resource/resource.xp" >/dev/null)
sed 's/^int main(/int xp_unused_main(/' "$WORK/a.out_gen.cpp" \
    > "$WORK/fusion_desktop.cpp"
cat "$DIR/shell.cpp.inc" >> "$WORK/fusion_desktop.cpp"

VK_INC=""
if [ ! -e /usr/include/vulkan/vulkan.h ]; then
    SYSROOT="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
    if [ ! -e "$SYSROOT/usr/include/vulkan/vulkan.h" ]; then
        echo "desktop build: no Vulkan headers (system or NDK sysroot)" >&2
        exit 1
    fi
    mkdir -p "$WORK/vkinc"
    ln -s "$SYSROOT/usr/include/vulkan" "$WORK/vkinc/vulkan"
    ln -s "$SYSROOT/usr/include/vk_video" "$WORK/vkinc/vk_video"
    VK_INC="-I$WORK/vkinc"
fi

cc -O2 -c "$XPHAGE_REPO/xprt/xprt.c" -o "$WORK/xprt.o" 2>/dev/null
# shellcheck disable=SC2086
g++ -O2 -std=c++17 -Wall -Wextra $VK_INC -I"$ROOT" \
    "$WORK/fusion_desktop.cpp" "$WORK/xprt.o" \
    -o "$OUT" -lX11 -ldl -lm -lpthread
echo "built $OUT"
