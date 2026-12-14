# Fusion web demo (WebAssembly)

The declarative [`../widgets.xui`](../widgets.xui) screen and the
Fusion engine, compiled by XPhage itself to a `wasm32-wasi`
module and run in the browser. No JavaScript UI: the JS shell
only hosts the module (a minimal WASI shim over an in-memory
filesystem), displays the PNG frame the engine's software
rasteriser renders, and forwards pointer events to the exported
`web_pointer` pulse. Taps emit actions, absorb handlers mutate
flux, and the compiler's flux observer re-renders the bound
`Vision` nodes — the same pixels as the native screenshot.

## Build

```sh
# xphage with the LLVM backend + wasi-sdk + wasm32 runtime:
export XPHAGE=/path/to/xphage
export XPHAGE_WASI_SDK=/path/to/wasi-sdk
export XPHAGE_HOME=/path/to/xphage-tree   # or the wasm32-wasi archive
sh build.sh
python3 -m http.server 8000   # then open http://localhost:8000
```

`fusion_web.wasm` is a build artifact (not committed); serve
this directory over HTTP — browsers will not `fetch()` a `.wasm`
from `file://`.

## How it works

- `web_main.xp0` holds the engine state in a `flux app: Fusion`,
  builds the lowered screen in `main()`, renders `frame.png`,
  and exports `web_pointer(x, y, kind)` (move/down/up) which
  drains emit/absorb actions and re-renders.
- `--export=web_pointer --export=web_render` exports those
  pulses from the wasm module; XPhage `int` is i64, so JS calls
  them with `BigInt` arguments.
- `wasi_shim.js` implements the 12 WASI imports the module
  uses; `frame.png` lives in its in-memory filesystem and is
  shown via a Blob URL after every event.

Honest limits: this is the software rasteriser + PNG frames
(the GPU display-list path is the native shells' job), text
input has no browser IME yet, and each pointer event re-renders
a full frame. It proves the compiler, `.xui` lowering, flux
observer and engine all run unchanged in a phone browser.
