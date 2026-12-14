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
set -- "$ROOT/src/fusion.xp" "$ROOT/src/font.xp" "$ROOT/src/core.xp" \
    "$ROOT/src/widgets.xp" "$ROOT/src/text.xp" "$ROOT/src/layout.xp" \
    "$ROOT/src/input.xp" "$ROOT/src/animation.xp" "$ROOT/src/render.xp"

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

echo "== counter demo + golden screenshot =="
(cd "$WORK" && "$BIN" build "$ROOT/examples/counter.xp" "$@")
"$WORK/a.out" "$WORK/out"

fail=0
for f in counter.ppm counter.png; do
    if cmp -s "$WORK/out/$f" "$ROOT/tests/golden/$f"; then
        echo "golden ok   $f"
    else
        echo "golden FAIL $f (regenerate deliberately, then update tests/golden/)"
        fail=1
    fi
done
[ "$fail" -eq 0 ] && echo "ALL PASS"
exit "$fail"
