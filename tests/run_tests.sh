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
