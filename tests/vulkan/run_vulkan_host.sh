#!/bin/sh
# Fusion Vulkan backend host checks:
#  1. shaders recompile + spirv-val + embedded header diff
#     (skipped loudly when glslc is unavailable);
#  2. host offscreen exact-pixel test (VK-SKIP, exit 0, when
#     this machine has no Vulkan ICD/device; --require makes
#     absence a failure for lavapipe/GPU CI);
#  3. Android cross-compile of the Vulkan shell TU for
#     arm64-v8a / armeabi-v7a / x86_64 (compile+link only;
#     swapchain presentation itself needs a real phone).
set -eu
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
REQUIRE=""
[ "${1:-}" = "--require" ] && REQUIRE="--require"
NDK="${ANDROID_NDK:-$HOME/workspace/tools/android/sdk/ndk/27.2.12479018}"
SYSROOT="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

echo "== vulkan shaders =="
if [ -x "$NDK/shader-tools/linux-x86_64/glslc" ] || command -v glslc >/dev/null; then
    sh backends/vulkan/build_shaders.sh "$WORK/fusion_dl_spirv.h" >/dev/null
    if cmp -s "$WORK/fusion_dl_spirv.h" backends/vulkan/fusion_dl_spirv.h; then
        echo "spirv ok    embedded header matches shaders (spirv-val clean)"
    else
        echo "spirv FAIL  embedded header stale: run backends/vulkan/build_shaders.sh"
        exit 1
    fi
else
    echo "spirv skip  glslc unavailable on this host"
fi

echo "== vulkan host offscreen =="
# Vulkan headers: system if present, else the NDK sysroot copy
# (headers only; the loader is dlopen()ed at runtime).
VK_INC=""
VK_HEADERS=1
if [ ! -e /usr/include/vulkan/vulkan.h ]; then
    if [ -e "$SYSROOT/usr/include/vulkan/vulkan.h" ]; then
        # Isolate just the Vulkan headers: adding the whole NDK
        # sysroot would shadow host libc headers with Android's.
        mkdir -p "$WORK/vkinc"
        ln -s "$SYSROOT/usr/include/vulkan" "$WORK/vkinc/vulkan"
        ln -s "$SYSROOT/usr/include/vk_video" "$WORK/vkinc/vk_video"
        VK_INC="-I$WORK/vkinc"
    else
        VK_HEADERS=0
    fi
fi
if [ "$VK_HEADERS" = "0" ]; then
    echo "VK-SKIP no Vulkan headers (system or NDK sysroot) on this host"
    [ -n "$REQUIRE" ] && exit 2
else
g++ -O2 -std=c++17 -Wall -Wextra $VK_INC \
    tests/vulkan/test_vulkan_host.cpp -o "$WORK/test_vulkan_host" -ldl
# Software ICD if the host has no GPU driver: SwiftShader
# bundled with a local Chromium counts (named in the output);
# otherwise the test prints VK-SKIP with the loader error.
if [ -z "${VK_ICD_FILENAMES:-}" ]; then
    for icd in "$HOME"/workspace/tools/browsers/*/*/chrome-linux64/vk_swiftshader_icd.json \
               /usr/share/vulkan/icd.d/*lvp*.json; do
        if [ -e "$icd" ]; then
            VK_ICD_FILENAMES="$icd"
            export VK_ICD_FILENAMES
            echo "vk icd: $icd"
            break
        fi
    done
fi
"$WORK/test_vulkan_host" $REQUIRE
fi

echo "== vulkan android cross-compile (full shell TU) =="
XPHAGE_BIN="${XPHAGE:-$HOME/workspace/xphage_analysis/X-Phage/build/xphage}"
XPHAGE_REPO="${XPHAGE_REPO:-$HOME/workspace/xphage_analysis/X-Phage}"
if [ "${FUSION_VK_SKIP_ANDROID:-0}" = "1" ]; then
    echo "android skip  FUSION_VK_SKIP_ANDROID=1"
elif [ -d "$NDK" ] && [ -x "$XPHAGE_BIN" ] && [ -e "$XPHAGE_REPO/xprt/xprt.c" ]; then
    # Same TU shape as build-apk.sh: generated engine C++ +
    # GLES shell, plus the Vulkan shell for the vulkan TU.
    mkdir -p "$WORK/gen"
    (cd "$WORK/gen" && "$XPHAGE_BIN" --emit=cpp \
        "$ROOT/android/app_xp/main.xp" \
        "$ROOT/src/aeoncorex/fusion/fusion.xp" "$ROOT/src/aeoncorex/fusion/font/font.xp" \
        "$ROOT/src/aeoncorex/fusion/core/core.xp" "$ROOT/src/aeoncorex/fusion/widgets/widgets.xp" \
        "$ROOT/src/aeoncorex/fusion/text/text.xp" "$ROOT/src/aeoncorex/fusion/layout/layout.xp" \
        "$ROOT/src/aeoncorex/fusion/input/input.xp" "$ROOT/src/aeoncorex/fusion/animation/animation.xp" \
        "$ROOT/src/aeoncorex/fusion/render/render.xp" "$ROOT/src/aeoncorex/fusion/resource/resource.xp" \
        >/dev/null 2>&1)
    sed 's/^int main(/int xp_unused_main(/' "$WORK/gen/a.out_gen.cpp" > "$WORK/fusion_gles.cpp"
    cat android/app/src/main/cpp/shell.cpp.inc >> "$WORK/fusion_gles.cpp"
    cp "$WORK/fusion_gles.cpp" "$WORK/fusion_vulkan.cpp"
    cat backends/vulkan/android_shell.cpp.inc >> "$WORK/fusion_vulkan.cpp"
    CLANG_DIR="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
    for target in aarch64-linux-android24 armv7a-linux-androideabi24 x86_64-linux-android24; do
        "$CLANG_DIR/$target-clang" -O2 -fPIC -c "$XPHAGE_REPO/xprt/xprt.c" \
            -o "$WORK/xprt-$target.o" 2>/dev/null
        "$CLANG_DIR/$target-clang++" -O2 -fPIC -shared -std=c++17 \
            -static-libstdc++ -I"$ROOT" "$WORK/fusion_vulkan.cpp" \
            "$WORK/xprt-$target.o" -o "$WORK/libfusion-vk-$target.so" \
            -lGLESv3 -llog -lm -ldl -landroid 2>"$WORK/err-$target.log" || {
            echo "android FAIL vulkan $target"; grep 'error:' "$WORK/err-$target.log" | head; exit 1; }
        echo "android ok  vulkan $target"
    done
    # Default GLES3 TU still builds and carries no Vulkan JNI.
    "$CLANG_DIR/aarch64-linux-android24-clang++" -O2 -fPIC -shared \
        -std=c++17 -static-libstdc++ -I"$ROOT" "$WORK/fusion_gles.cpp" \
        "$WORK/xprt-aarch64-linux-android24.o" \
        -o "$WORK/libfusion-gles.so" -lGLESv3 -llog -lm -ldl \
        2>"$WORK/err-gles.log" || {
        echo "android FAIL gles arm64"; grep 'error:' "$WORK/err-gles.log" | head; exit 1; }
    if "$CLANG_DIR/llvm-nm" -D "$WORK/libfusion-gles.so" | grep -qi vulkan; then
        echo "android FAIL default GLES TU exports Vulkan symbols"; exit 1
    fi
    echo "android ok  gles arm64 (default, no Vulkan symbols)"
    # Java bridge compiles against android.jar.
    JAVA_HOME_CAND="${JAVA_HOME:-$HOME/workspace/tools/android/jdk}"
    if [ -x "$JAVA_HOME_CAND/bin/javac" ]; then
        "$JAVA_HOME_CAND/bin/javac" \
            -cp "$HOME/workspace/tools/android/sdk/platforms/android-34/android.jar" \
            -d "$WORK/classes" \
            android/app/src/main/java/org/aeoncorex/fusionui/FusionActivity.java \
            2>/dev/null
        echo "android ok  javac FusionActivity"
    fi
else
    echo "android skip  NDK/compiler/xprt not all present"
fi
echo "VULKAN HOST CHECKS DONE"
