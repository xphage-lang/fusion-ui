# Fusion web demo (WebAssembly)

The declarative [`../widgets.xui`](../widgets.xui) screen and the
Fusion engine, compiled by XPhage itself to a `wasm32-wasi`
module and run in the browser. No JavaScript UI: the JS shell
only hosts the module (a minimal WASI shim over an in-memory
filesystem), presents the frame, and forwards pointer events to
the exported `web_pointer` pulse. Taps emit actions, absorb
handlers mutate flux, and the compiler's flux observer
re-renders the bound `Vision` nodes.

Two presentation backends, selectable in the page:

- **WebGPU display list** (default attempt,
  `?backend=webgpu`): the engine writes its DL v2 display list
  (`frame.dl` + `atlas.bin` + image assets) and
  [`fusion_webgpu.js`](../../backends/webgpu/README.md) draws
  it on a canvas — same DL, vertices and shader semantics as
  the Android/desktop GPU shells, shaped text via the browser
  text stack.
- **Software rasteriser** (`?backend=software`): the engine's
  own PNG frame (`frame.png`), shown via a Blob URL — the
  golden-oracle pixels, and the loud fallback whenever WebGPU
  is unavailable (no adapter, shader error, or a `.wasm` built
  before the `web_render_dl` export existed; the status line
  names the reason).

## Build

```sh
# xphage with the LLVM backend + wasi-sdk + wasm32 runtime:
export XPHAGE=/path/to/xphage
export XPHAGE_WASI_SDK=/path/to/wasi-sdk
export XPHAGE_HOME=/path/to/xphage-tree   # or the wasm32-wasi archive
sh build.sh
python3 -m http.server 8000   # then open http://localhost:8000
```

`build.sh` also refreshes the `fusion_webgpu.js` /
`fusion_dl.wgsl` copies in this directory from the canonical
`backends/webgpu/` files (diff-checked in tests), so the demo
directory stays self-contained. Serve over HTTP — browsers
will not `fetch()` a `.wasm` from `file://`.

## How it works

- `web_main.xp0` holds the engine state in a `flux app: Fusion`,
  builds the lowered screen in `main()`, renders `frame.png`
  (software), `frame.dl`/`atlas.bin`/`images.txt` (WebGPU),
  and exports `web_pointer(x, y, kind)` (move/down/up) which
  drains emit/absorb actions and re-renders both frame forms.
- `--export=web_pointer --export=web_render
  --export=web_render_dl` exports those pulses from the wasm
  module; XPhage `int` is i64, so JS calls them with `BigInt`
  arguments.
- `wasi_shim.js` implements the 12 WASI imports the module
  uses; the frame files live in its in-memory filesystem.

Honest limits: text input has no browser IME yet, each pointer
event re-renders a full frame, browser text-metrics feedback
into the engine is not wired yet, and the committed
`fusion_web.wasm` predates `web_render_dl` until rebuilt with
a current LLVM-backend compiler + wasi-sdk (the page detects
that and falls back loudly; the DL export itself is verified
natively and the WebGPU renderer headlessly — see
`backends/webgpu/README.md` for exact proof levels).
