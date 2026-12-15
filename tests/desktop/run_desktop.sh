#!/bin/sh
# Fusion desktop shell checks (Linux/X11 + Vulkan):
#  1. DL vertex builder unit test (shared expectations with
#     the WebGPU JS builder);
#  2. build the desktop shell (engine TU + X11/Vulkan shell);
#  3. offscreen render of the real widgets scene + pixel
#     checks (needs a Vulkan ICD; SwiftShader from a local
#     Chromium counts, named in the output; absence is a loud
#     DESKTOP-SKIP, --require makes it fail);
#  4. X11 window under Xvfb, 30 presented frames + capture,
#     capture must match the offscreen render pixel-for-pixel
#     at scale 1 (swapchain mode on a real GPU, labelled
#     blit-fallback when the ICD has no Xlib surface).
set -eu
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
REQUIRE=""
[ "${1:-}" = "--require" ] && REQUIRE="--require"
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

echo "== dl vertex builder =="
g++ -O2 -std=c++17 -Wall -Wextra \
    tests/desktop/test_dl_vertex.cpp -o "$WORK/test_dl_vertex"
"$WORK/test_dl_vertex"

if [ ! -e /usr/include/X11/Xlib.h ]; then
    echo "DESKTOP-SKIP no X11 headers on this host"
    [ -n "$REQUIRE" ] && exit 2
    exit 0
fi
NDK="${ANDROID_NDK:-$HOME/workspace/tools/android/sdk/ndk/27.2.12479018}"
if [ ! -e /usr/include/vulkan/vulkan.h ] && \
   [ ! -e "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include/vulkan/vulkan.h" ]; then
    echo "DESKTOP-SKIP no Vulkan headers (system or NDK sysroot) on this host"
    [ -n "$REQUIRE" ] && exit 2
    exit 0
fi

XPHAGE_REPO="${XPHAGE_REPO:-$HOME/workspace/xphage_analysis/X-Phage}"
if [ ! -e "$XPHAGE_REPO/xprt/xprt.c" ] && \
   { [ -z "${XPHAGE_HOME:-}" ] || [ ! -e "$XPHAGE_HOME/xprt/xprt.c" ]; }; then
    echo "DESKTOP-SKIP no xprt.c (sibling checkout or \$XPHAGE_HOME) on this host"
    [ -n "$REQUIRE" ] && exit 2
    exit 0
fi

echo "== desktop shell build =="
sh backends/desktop/linux/build.sh "$WORK/fusion-desktop" >/dev/null
echo "desktop build ok"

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

echo "== desktop offscreen =="
set +e
"$WORK/fusion-desktop" --offscreen "$WORK/offscreen.ppm"
rc=$?
set -e
if [ "$rc" -eq 3 ]; then
    echo "DESKTOP-SKIP no Vulkan device on this host"
    [ -n "$REQUIRE" ] && exit 2
    exit 0
fi
[ "$rc" -eq 0 ]

echo "== desktop window (Xvfb) =="
if command -v xvfb-run >/dev/null; then
    timeout 60 xvfb-run -a -s "-screen 0 800x900x24" \
        "$WORK/fusion-desktop" --frames 30 \
        --capture "$WORK/window.ppm"
else
    echo "window skip: xvfb-run unavailable"
fi

python3 - "$WORK" <<'PYEOF'
import pathlib, sys
work = pathlib.Path(sys.argv[1])
def read_ppm(name):
    data = (work / name).read_bytes()
    head, px = data.split(b"255\n", 1)
    dims = head.split()
    assert dims[0] == b"P6", (name, head)
    return int(dims[1]), int(dims[2]), px
w, h, px = read_ppm("offscreen.ppm")
assert (w, h) == (420, 760), (w, h)
colors = {}
for i in range(0, len(px), 3):
    c = tuple(px[i:i+3])
    colors[c] = colors.get(c, 0) + 1
print(f"offscreen {w}x{h} distinct={len(colors)} "
      f"corner={tuple(px[0:3])}")
assert tuple(px[0:3]) == (108, 99, 255), "app-bar primary corner"
assert len(colors) > 100, "rich scene colours"
win = work / "window.ppm"
if win.exists():
    ww, wh, wpx = read_ppm("window.ppm")
    assert (ww, wh) == (420, 760), (ww, wh)
    diff = sum(1 for i in range(0, len(px), 3)
               if wpx[i:i+3] != px[i:i+3])
    print(f"window capture {ww}x{wh} pixels differing from "
          f"offscreen: {diff}")
    assert diff == 0, "window capture must match offscreen at scale 1"
print("DESKTOP PIXELS OK")
PYEOF
echo "DESKTOP CHECKS DONE"
