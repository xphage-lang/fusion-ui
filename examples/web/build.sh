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
    --export=web_pointer --export=web_render --export=web_render_dl \
    "$ROOT/examples/widgets.xui" \
    "$DIR/web_main.xp0" \
    "$ROOT/src/aeoncorex/fusion/fusion.xp" "$ROOT/src/aeoncorex/fusion/font/font.xp" "$ROOT/src/aeoncorex/fusion/core/core.xp" \
    "$ROOT/src/aeoncorex/fusion/widgets/widgets.xp" "$ROOT/src/aeoncorex/fusion/text/text.xp" "$ROOT/src/aeoncorex/fusion/layout/layout.xp" \
    "$ROOT/src/aeoncorex/fusion/input/input.xp" "$ROOT/src/aeoncorex/fusion/animation/animation.xp" "$ROOT/src/aeoncorex/fusion/render/render.xp" "$ROOT/src/aeoncorex/fusion/resource/resource.xp" \
    -o fusion_web
# Keep the demo directory self-contained: the WebGPU renderer
# + WGSL live canonically in backends/webgpu/ and are copied
# here (tests/run_tests.sh diff-checks the copies).
cp "$ROOT/backends/webgpu/fusion_webgpu.js" "$ROOT/backends/webgpu/fusion_dl.wgsl" "$DIR/"
echo "built $DIR/fusion_web.wasm"
echo "serve this directory over HTTP (file:// cannot fetch .wasm), e.g.:"
echo "  python3 -m http.server -d \"$DIR\" 8000"
