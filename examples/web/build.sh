#!/bin/sh
# Build the Fusion web demo: declarative widgets.xui + engine +
# web_main.xp0 -> fusion_web.wasm, next to index.html.
# Needs: xphage with the LLVM backend ($XPHAGE), wasi-sdk
# ($XPHAGE_WASI_SDK) and the wasm32 runtime archive
# (make xprt-wasm in the compiler tree, or the wasm32-wasi
# release archive as $XPHAGE_HOME).
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
XPHAGE="${XPHAGE:-xphage}"
cd "$DIR"
"$XPHAGE" build --backend=llvm --target=wasm32-wasi \
    --export=web_pointer --export=web_render \
    "$ROOT/examples/widgets.xui" \
    "$DIR/web_main.xp0" \
    "$ROOT/src/fusion.xp" "$ROOT/src/font.xp" "$ROOT/src/core.xp" \
    "$ROOT/src/widgets.xp" "$ROOT/src/text.xp" "$ROOT/src/layout.xp" \
    "$ROOT/src/input.xp" "$ROOT/src/animation.xp" "$ROOT/src/render.xp" \
    -o fusion_web
echo "built $DIR/fusion_web.wasm"
echo "serve this directory over HTTP (file:// cannot fetch .wasm), e.g.:"
echo "  python3 -m http.server -d \"$DIR\" 8000"
