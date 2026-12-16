#!/bin/sh
# Fusion UI Stage 1 test runner: unit assertions + golden screenshot.
# Needs an XPhage compiler binary: $XPHAGE, else the sibling checkout
# build used in development, else `xphage` on PATH.
set -eu
cd "$(dirname "$0")/.."
ROOT=$(pwd)

if [ -n "${XPHAGE:-}" ]; then
    BIN=$XPHAGE
elif [ -x "$HOME/workspace/xphage_analysis/X-Phage/build/xphage" ]; then
    BIN=$HOME/workspace/xphage_analysis/X-Phage/build/xphage
else
    BIN=xphage
fi
echo "compiler: $BIN"
"$BIN" --version | head -1

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/out"
# The compiler writes a.out into the cwd and uses $TMPDIR for cc temps.
export TMPDIR=$WORK

# Canonical engine file list (src/MODULES.md): entry first, then
# these in this order. Mirror any change in src/MODULES.md and
# tools/xui_compile.py in the same commit.
set -- "$ROOT/src/aeoncorex/fusion/fusion.xp" "$ROOT/src/aeoncorex/fusion/font/font.xp" "$ROOT/src/aeoncorex/fusion/core/core.xp" \
    "$ROOT/src/aeoncorex/fusion/widgets/widgets.xp" "$ROOT/src/aeoncorex/fusion/text/text.xp" "$ROOT/src/aeoncorex/fusion/layout/layout.xp" \
    "$ROOT/src/aeoncorex/fusion/input/input.xp" "$ROOT/src/aeoncorex/fusion/animation/animation.xp" "$ROOT/src/aeoncorex/fusion/render/render.xp" "$ROOT/src/aeoncorex/fusion/resource/resource.xp"

echo "== JNI text-bridge signature contract =="
# Regression guard (phone report 2026-12-15): the shell looked
# up renderRunAlpha with a 5-int JNI signature for a 6-int Java
# method; GetStaticMethodID failed silently and ALL shaped
# text (Bangla/CJK/emoji) painted transparent while filtering
# still worked. Derive each signature from the Java
# declaration and require the shell to declare exactly that.
python3 - "$ROOT" <<'PYEOF'
import pathlib, re, sys
root = pathlib.Path(sys.argv[1])
java = (root / "android/app/src/main/java/org/aeoncorex/fusionui/FusionActivity.java").read_text()
shell = (root / "android/app/src/main/cpp/shell.cpp.inc").read_text()
types = {"String": "Ljava/lang/String;", "float": "F", "int": "I",
         "boolean": "Z", "long": "J"}
rets = {"byte[]": "[B", "int[]": "[I", "boolean": "Z", "void": "V"}
fail = 0
for name in ("renderRunRgba", "measureRun"):
    m = re.search(r"public static (\S+) " + name + r"\((.*?)\) \{",
                  java, re.S)
    if not m:
        print(f"JNI FAIL {name}: Java declaration not found"); fail = 1; continue
    params = [p.strip() for p in m.group(2).split(",") if p.strip()]
    sig = "(" + "".join(types[p.split()[0]] for p in params) + ")" + rets[m.group(1)]
    if f'"{name}"' in shell and f'"{sig}"' in shell:
        print(f"jni ok    {name} {sig}")
    else:
        print(f"JNI FAIL {name}: shell must declare {sig}"); fail = 1
# Shell contract guards (v32 audit): a11y snapshot gen/hint
# parsing, stable virtual ids, SET_TEXT, atomic store, IME
# animation pan. Each marker is a behaviour the phone proof
# depends on; losing one silently regresses TalkBack /
# persistence / keyboard handling with no host test failure.
engine = (root / "src/aeoncorex/fusion/input/input.xp").read_text()
for marker, where in [
        ('gen={e.generation[id]}', engine),
        ('hint=\\"', engine),
        ("gen=(\\\\d+) hint=", java),
        ("virtualIds", java),
        ("ACTION_SET_TEXT", java),
        ("setHintText", java),
        ("setVisibleToUser(onScreen)", java),
        ("renameTo(target)", java),
        ("getFD().sync()", java),
        ("WindowInsetsAnimation.Callback", java)]:
    if marker in where:
        print(f"shell ok  {marker}")
    else:
        print(f"SHELL FAIL missing {marker}"); fail = 1
sys.exit(fail)
PYEOF

echo "== vulkan backend (shaders + host offscreen) =="
# SPIR-V embedded-header diff + exact-pixel offscreen render
# when a Vulkan ICD exists (VK-SKIP named otherwise). The
# full Android TU cross-compile is the standalone
# tests/vulkan/run_vulkan_host.sh (no skip env).
FUSION_VK_SKIP_ANDROID=1 sh "$ROOT/tests/vulkan/run_vulkan_host.sh"

echo "== webgpu backend (unit + headless) =="
# Node unit checks always; headless Chromium proof when a
# browser is present (WEBGPU-SKIP named otherwise).
# FUSION_SKIP_WEBGPU=1 skips both.
if [ "${FUSION_SKIP_WEBGPU:-0}" = "1" ]; then
    echo "webgpu skip  FUSION_SKIP_WEBGPU=1"
elif command -v node >/dev/null; then
    node "$ROOT/tests/webgpu/test_webgpu.mjs"
    if command -v python3 >/dev/null; then
        python3 "$ROOT/tests/webgpu/run_headless.py"
    fi
else
    echo "webgpu skip  node unavailable on this host"
fi

echo "== desktop shell (linux/x11 + vulkan) =="
# Vertex unit + shell build + offscreen/window proof
# (DESKTOP-SKIP named when X11/Vulkan are absent).
# FUSION_SKIP_DESKTOP=1 skips it (the build takes ~1 min).
if [ "${FUSION_SKIP_DESKTOP:-0}" = "1" ]; then
    echo "desktop skip  FUSION_SKIP_DESKTOP=1"
else
    sh "$ROOT/tests/desktop/run_desktop.sh"
fi

echo "== unit tests =="
(cd "$WORK" && "$BIN" build "$ROOT/tests/test_fusion.xp" "$@")
"$WORK/a.out" "$WORK/out"

echo "== flux reactive tests =="
(cd "$WORK" && "$BIN" build "$ROOT/tests/test_flux.xp" "$@")
"$WORK/a.out" "$WORK/out"

echo "== .xui declarative compile (widgets.xui) =="
python3 "$ROOT/tools/xui_compile.py" "$ROOT/examples/widgets.xui" -o "$WORK/widgets.xp" --demo-clicks
(cd "$WORK" && "$BIN" build "$WORK/widgets.xp" "$@")
"$WORK/a.out" "$WORK/out"
test -s "$WORK/out/widgets.png"

echo "== .xui professional screen (compiler-native lowering) =="
# Needs the unreleased compiler vocabulary (forge/BeamBar/...).
# On a released compiler without it, XP2100 means skip, not fail:
# CI tracks the latest release until the next one ships it.
if (cd "$WORK" && "$BIN" build "$ROOT/examples/pro.xui" "$@" >pro.log 2>&1); then
    (cd "$WORK" && ./a.out "$WORK/out")
    test -s "$WORK/out/pro.png"
elif grep -q "XP2100" "$WORK/pro.log"; then
    echo "skip: compiler lacks professional .xui vocabulary (unreleased)"
else
    cat "$WORK/pro.log"
    exit 1
fi

echo "== counter demo + golden screenshot =="
(cd "$WORK" && "$BIN" build "$ROOT/examples/counter.xp" "$@")
"$WORK/a.out" "$WORK/out"

fail=0
for f in counter.ppm counter.png golden-widgets-dark.ppm golden-widgets-light.ppm golden-split-editor.ppm; do
    if cmp -s "$WORK/out/$f" "$ROOT/tests/golden/$f"; then
        echo "golden ok   $f"
    else
        echo "golden FAIL $f (regenerate deliberately, then update tests/golden/)"
        fail=1
    fi
done
[ "$fail" -eq 0 ] && echo "ALL PASS"
exit "$fail"
