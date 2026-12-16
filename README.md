# Fusion UI

XPhage's own cross-platform UI framework — no JVM, no Jetpack
Compose, no SwiftUI, no HTML. One `.xui` source, a retained scene
graph, and Fusion's own rendering engine on each platform's native
GPU API. This is its own repository, separate from the
[XPhage compiler](https://github.com/xphage-lang/XPhage), as the
compiler README planned.

**Status: Stage 0 spec + Stage 1 core + Stage 2 phone GPU proof +
Stage 3 widget set / `.xui` prototype + Stage 4 engine-on-GPU
Android. Internal development, not a release, no public claims.**
The Android app is now the XPhage engine itself
(`android/app_xp/main.xp` + `src/*.xp`, transpiled and
cross-compiled with the XPhage runtime): layout, widgets,
hit-testing and paint run in XPhage, paint emits a display list
(`fusion_render_dl`), and a thin GLES3 shell turns it into GPU
triangles (rounded-rect SDF shader, per-command clip, gradient
image command). The earlier native shell skeleton proof ran at
60 FPS on a real phone (user-verified); the engine-on-GPU build
user-verified on a real phone at 60 FPS. The `.xui`
prototype compiler (`tools/xui_compile.py`, vision-book + README
vocabulary) lowers declarative `.xui` to the builder API and renders;
compiler-native lowering is implemented (see [SPEC.md](SPEC.md) §4b/§4c).

## Showcase

Real-phone proof (user device, 60 FPS): the XPhage engine scene
rendered through the display-list GLES3 backend — counter, text
field, toggle, slider, procedural image and scroll list.

[![Fusion UI phone proof](docs/assets/fusion-ui-phone-proof.gif)](docs/assets/fusion-ui-phone-proof.mp4)

[Watch the full phone proof video (MP4)](docs/assets/fusion-ui-phone-proof.mp4)

## `.xui` example

The declarative UI layer lives in [examples/widgets.xui](examples/widgets.xui)
(Scaffold, Signal cards, Input/Toggle/Slider/Image, Mesh, `weave()`
styles, `flux` reactive state, `emit`/`absorb` events), with
[examples/counter.xui](examples/counter.xui) as the smaller
README-syntax reference:

```xui
flux count: int = 0

fusion Widgets {
    Scaffold {
        content: Orbit {
            Vision(f"Count: {count}")
            Trigger("+") { emit "increment" }
        }
    }
}

absorb "increment" { count = count + 1 }
```

Compile and render it today through the prototype compiler
(compiler-native `.xui` lowering implemented):

```sh
python3 tools/xui_compile.py examples/widgets.xui -o /tmp/widgets.xp --demo-clicks
$XPHAGE build /tmp/widgets.xp src/aeoncorex/fusion/fusion.xp src/aeoncorex/fusion/font/font.xp src/aeoncorex/fusion/core/core.xp src/aeoncorex/fusion/widgets/widgets.xp src/aeoncorex/fusion/text/text.xp src/aeoncorex/fusion/layout/layout.xp src/aeoncorex/fusion/input/input.xp src/aeoncorex/fusion/animation/animation.xp src/aeoncorex/fusion/render/render.xp src/aeoncorex/fusion/resource/resource.xp
./a.out out        # writes out/widgets.png (Count: 1 after the demo clicks)
```

## Decisions (SPEC.md has the full rationale)

- **GLES 3.0 first** for the mobile proof, **Vulkan second** behind
  the same rendering abstraction (display list → RHI → backend);
  **WebGPU** joined the same seam (P2, `backends/webgpu/`) and a
  Linux desktop shell (`backends/desktop/`) presents through
  Vulkan/X11; Metal / DirectX 12 join later.
- **Retained scene graph**, flat arena storage (node = integer id).
- **SDF font atlas** (Inter Regular/Medium/SemiBold proportional
  UI text + mono code face, ASCII; per-glyph advance + kerning),
  non-ASCII shaping via the platform text stack on device
  (Bangla/Chinese phone-verified), own run-based shaping later.
- **`.xui` syntax** is the README target API: `fusion`, `Vision`,
  `Trigger`, `Orbit`/`OrbitH`, `Signal`, `Mesh`, `Spacer`, `weave()`
  modifiers, `strand` animations, `flux` + `emit`/`absorb`, at a
  medium learning curve.
- The **software rasteriser is the golden oracle** every GPU backend
  must match pixel-for-pixel in screenshot tests.

## What is verified

Written in XPhage (engine modules under `src/`, see
`src/MODULES.md`, plus generated `src/aeoncorex/fusion/font/font.xp`),
headless and deterministic:

- Retained scene graph + builder API mirroring the `.xui` names
  (`fusion_orbit`, `fusion_vision`, `fusion_trigger`, `weave_*`).
- Flex/box layout: row/column, padding, gap, fixed size, `weight`,
  fill, align (incl. stretch), justify, plus a
  `fusion_measure` min/preferred/max constraint protocol.
- Damage/frame scheduling: scene-signature idle skip with cached
  display list, explicit damage rect, oracle partial repaint.
- Node lifecycle (audit P0-2): subtree disposal with free-list
  slot recycling + generation handles (`fusion_dispose`,
  `fusion_replace_root`, `fusion_dispose_detached` for probe
  branches, `fusion_handle_valid` stale check), keyed identity
  (`weave_key`) + `fusion_reconcile_children` (kept nodes retain
  scroll/caret/field text/focus), mount/dispose hooks. Repeated
  rebuild plateaus: acceptance 6.8 live/arena stay at one tree
  over 100 rebuilds (M1 baseline grew to 200); Capsid mobile
  glue disposes + sweeps per rebuild (host simulation: live 35,
  arena 123, unchanged over 100 nav + 50 palette cycles).
- Invalidation + batched mutation (P0-5): per-node layout/paint
  dirty flags via `fusion_touch` (setters/weaves/input wired),
  clean-subtree measure/arrange cache skips, whole-layout skip
  on paint-only frames, oracle damage-repaint subtree skip,
  DL-diff counter, `fusion_begin_batch`/`fusion_end_batch`
  coalescing. Measured: typing one char = 3 layout node-passes,
  3 changed DL commands of 341; toggle = 0 layout, 2 DL changed.
  Direct field writes bypassing setters are caught by layout/
  frame signatures and fall back to a safe full pass.
- Perf counters + budgets (P1-8 harness): live/arena/free node
  counts, DL count, dirty counts, last-frame layout/paint
  visited-vs-skipped and DL-changed counters, with budget
  assertions in the unit suite at ~3-4x measured baselines
  (10k-row list DL 321, budget 400).
- SDF atlas text: Inter proportional advances + kerning, real
  Medium/SemiBold weight faces, mono face for code surfaces
  (ASCII 32–126; non-ASCII via shaped shell path).
- Input: pointer hit-testing (deepest `Trigger`, drag-off cancels),
  hover/pressed/focus states, Tab/Enter/Space keyboard focus,
  action-id event queue (the Stage 1 spelling of `emit`/`absorb`).
  Touch slop: a press moving past 12 logical px becomes a
  scroll/drag -- tap activation cancels and the lazy list /
  `Scroll` container scrolls instead, so scrolling never fires
  the option under the finger; platform cancel never activates.
- `strand` tween animation (alpha/offset, linear/ease-out/
  ease-in-out) on an injected deterministic clock.
- Software rasteriser framebuffer: rounded rects, alpha blending,
  focus ring; PPM (P6) and PNG (stored-deflate, pure XPhage)
  screenshot output.
- Counter demo (`examples/counter.xp`, the runnable spelling of
  `examples/counter.xui`) driving simulated taps through real
  hit-testing: `+ + + −` → count 2, entrance strand, golden
  screenshot in `tests/golden/`.
- Widget set: `Input` text field (focus/placeholder/typing/caret/
  horizontal scroll), `Toggle`, `Slider` (click/drag/arrows), and
  `Image` (procedural seeded gradient, or a decoded PNG/JPEG/BMP
  asset), all focusable/hit-tested flex leaves.
- SDF drop shadows (`weave_shadow`: one display-list command, the
  software oracle and GLES shader share the smoothstep falloff on
  the rounded-rect signed distance) and a full transform stack
  (`weave_scale`/`weave_scale_xy`/`weave_rotate`/`weave_translate`
  about the node centre, whole-subtree paint, inverse-mapped
  hit-testing, strand/spring-animatable scale+rotate props).
- Pure-XPhage image decoding: PNG (inflate + all filters), baseline
  JPEG (Huffman, restart markers, chroma subsampling, float IDCT;
  progressive/arithmetic/12-bit/CMYK rejected loudly) and
  uncompressed BMP, sniffed by `fusion_image_decode`; decoded
  assets paint as a GPU texture quad (`FUSION_DL_IMAGE`).
- System IME + accessibility on Android: the one Java file
  (`FusionActivity`) bridges a real system-keyboard editor
  (composing preedit + whole-text sync into the engine field) and
  an `AccessibilityNodeProvider` over the engine semantic tree
  (roles/labels/bounds/checked/range + click/focus/increment/
  scroll actions into `fusion_a11y_action`). The engine-scene
  keyboard stays as fallback until the system IME is actually
  visible (window-insets confirmed) — never invisible typing.
  The Animation toggle drives a visible strand loop (chip swing
  + orb slide) and the Image hue slider recolours the procedural
  image smoothly per degree (`fusion_set_image_hue`).
- `flux` reactive state: bound `Vision(f"Count: {count}")` re-renders
  automatically on flux change through the generated update pulse
  (`examples/flux_counter.xp`, `examples/widgets.xui`); no
  compiler-level flux observer yet — the shell frame pulse is the
  honest mechanism until `.xui` lowering lands in the compiler.
- `.xui` declarative compile: `examples/widgets.xui` (Scaffold,
  Signal cards, Input/Toggle/Slider/Image, Mesh, weave styles,
  emit/absorb) compiles via `tools/xui_compile.py`, builds with the
  XPhage v0.2.0 compiler, and renders a verified screenshot.
- Professional UI set (Stage A, `examples/pro.xui`): navigation
  stack with deep links/query params and animated push, overlay
  layer (dialog/bottom sheet/menu/toast with scrim, focus trap,
  Escape/back dismiss), lazy virtualised list (10k rows, visible
  window only, pull-to-refresh, drag-reorder), checkbox/radio/
  progress (bar+ring)/chip/avatar/badge/divider/app bar/tabs/
  search field, theme tokens with light/dark switching, fractional
  typography (`.type(body, semibold)`), vector icon glyphs,
  gestures (long-press/swipe/pinch), text-field depth (selection,
  clipboard, keyboard types, password masking, validation,
  multiline), multiple decoded image assets with cache, async
  data states, date/time/colour pickers, lifecycle/safe-area/
  RTL/breakpoints, platform hooks (haptics/share/notify) and
  state save/restore. The `.xui` vocabulary is XPhage-style, not
  a Compose clone: `forge` components with props, `probe`/
  `diverge` conditionals, `repeat`, `BeamBar`, `NavOrbit`,
  `Stream`, `Veil`, `Rise`, `Fan`, `Tick`, `Choice`, `PulseBar`,
  `Tag`, `Halo`, `Beacon`, `Probe`, `Glyph` -- all lowered
  natively by the compiler. `xpm new --template=fusion` scaffolds
  a full `.xui` app and `xpm run` builds it end to end.
- Android engine-on-GPU APK (`android/`, debug-signed): the
  XPhage app scene (counter card with SDF shadow, rotated SDF
  chip, text field on the system IME, toggle, slider, procedural
  + decoded-JPEG images, scroll list, live FPS + DL command
  count) rendered through the display-list GLES3 backend — for
  real-phone testing.
- Audit Stage C (final P0/P1, unreleased): scroll physics
  (touch-history fling momentum, overscroll rubber-band + edge
  glow, nested-scroll handoff, transient scrollbar drag),
  multi-touch gesture recognisers (pinch zoom on image/editor,
  two-finger pan, recogniser cancellation), resizable split
  panels (draggable divider, min floors, ratio survives keyed
  rebuild + state save/restore; Capsid editor/problems split),
  resource module with LRU byte budget + shell multi-texture
  cache + context-loss rebuild, Capsid disk persistence
  (app-private store bridge: files/theme/backend/autosave/
  split/caret survive restart; in-memory fallback on host),
  TalkBack depth (live regions, adjustable slider/split,
  announce queue, icon labels, focus order), golden matrix
  (widgets dark/light + split-editor oracle screenshots,
  checksum-compared) and perf budget assertions.
- WebGPU backend (`backends/webgpu/`, P2): WGSL display-list
  shader (kinds 0–6), JS renderer with browser-shaped text
  atlas, selectable in the web demo (`?backend=webgpu|software`)
  with loud software fallback; headless Chromium exact-pixel
  verified on a synthetic all-kinds scene and on the real
  widgets DL (204 commands, colour count matching the desktop
  Vulkan render). Linux desktop shell (`backends/desktop/`):
  X11 window + Vulkan presentation of the same DL, mouse/wheel/
  keyboard input, offscreen runner; Xvfb window capture
  pixel-identical to offscreen (labelled blit-fallback on
  SwiftShader, which has no Xlib surface; real-GPU swapchain
  proof pending). Mac/Windows shells are future roadmap only.
- 654/654 unit + 57/57 flux assertions, `.xui` compile+run, and
  byte-exact golden PPM/PNG + golden-matrix comparison
  (`tests/run_tests.sh`).

## Run it

```sh
# with an XPhage compiler binary in $XPHAGE (or on PATH as xphage)
tests/run_tests.sh

# or by hand:
$XPHAGE build examples/counter.xp src/aeoncorex/fusion/fusion.xp src/aeoncorex/fusion/font/font.xp src/aeoncorex/fusion/core/core.xp src/aeoncorex/fusion/widgets/widgets.xp src/aeoncorex/fusion/text/text.xp src/aeoncorex/fusion/layout/layout.xp src/aeoncorex/fusion/input/input.xp src/aeoncorex/fusion/animation/animation.xp src/aeoncorex/fusion/render/render.xp src/aeoncorex/fusion/resource/resource.xp
./a.out out        # writes out/counter.ppm and out/counter.png
```

Note the file order: the entry file comes first, then the engine
modules in the canonical order from `src/MODULES.md` (the same
list `tests/run_tests.sh` and `tools/xui_compile.py` use). The engine uses
only `extern "C"` xprt primitives and no stdlib `~link` by
choice (zero-dependency engine); `~link` itself now resolves in
every file of a multi-file build.

## Honest limits

SPEC.md §5 in full. Short version: the software rasteriser is
the golden oracle; Android renders the same tree through the
display-list GLES3 backend by default, with a selectable
Vulkan swapchain backend (`backends/vulkan/`,
`FUSION_BACKEND=vulkan`, GLES3 loud fallback; host
offscreen exact-pixel verified, on-device swapchain proof
pending a phone run; WebGPU backend headless-verified,
Metal still roadmap).
Text: ASCII SDF glyphs (Inter proportional, kerning, real
weight faces, mono code face) with wrap/ellipsis/clip, plus
cluster-correct segmentation (Bangla conjuncts/vowel signs count
as one cluster, 2 cells wide) and bidi-lite visual order.
Non-ASCII clusters travel in the display list as FUSION_DL_TEXT
(DL v2, seed packs size/weight/family/font); the Android shell
measures them with the platform text stack (Paint = HarfBuzz
shaping + FreeType, system Noto Bengali) and returns advances
to the engine's LRU metrics cache, so caret/wrap/ellipsis/click
geometry agrees with the painted glyphs after the first frame
(script-aware fallback before metrics land, never squeezed).
Shaped bitmaps share one packed shelf atlas (premultiplied
RGBA, LRU + free-rect reuse) bound once per frame: monochrome
clusters tint with the text colour, colour emoji (skin-tone /
VS16 / keycap / flag / ZWJ sequences segmented whole) paint in
colour. Runtime asset fonts register via
`fusion_font_register` + `weave_font_id`; fallback is
registered font → system per-script font → tofu.
The rich-text editor core (`weave_editor`/`fusion_rich_editor`)
adds span painting, an XPhage syntax highlighter, line-number
gutter, virtualised visible-line rendering (1,000-line doc:
10 lines painted, DL 177 in host tests), long-press word
selection with drag handles, and an undo/redo stack; Capsid
mobile wires it with Copy/Cut/Paste (system clipboard bridge)
and Ctrl+S/P/F hardware chords. The software oracle has no font rasteriser
and still marks non-ASCII clusters as tofu boxes. Image decoding is
pure XPhage: PNG (inflate + all filters, colour types 0/2/3/4/6,
8/16-bit; interlaced rejected loudly), baseline JPEG (Huffman,
restart markers, subsampling to 4x, nearest upsampling;
progressive/arithmetic/12-bit/4-component rejected loudly) and
uncompressed BMP (24/32-bit + 8-bit palette). Decoded assets
live in the resource cache (LRU byte budget, 64MiB default;
evicted assets fall back to procedural paint, ids stay stable),
and the Android shell keeps a matching multi-texture GPU cache
rebuilt after surface/context loss. SDF shadows, the full transform stack
(rotate/scale/translate, subtree paint + hit-testing; layout
untransformed, rotated clip is the screen AABB) and spring
animation are in. IME composition (begin/update/commit/cancel +
preedit paint + whole-text sync) and the accessibility semantic
tree + actions are engine-side, and the Android bridges are
wired: system IME via a transparent editor view, TalkBack via
an AccessibilityNodeProvider over the tree snapshot — both
IME phone-verified (Gboard Bangla/English); TalkBack awaiting real-phone verification. `.xui` + `flux` lower
natively in the compiler; the Python prototype is a test oracle
for the original vocabulary only. Remaining honest limits:
Vulkan on-device swapchain proof, desktop swapchain proof
on a real GPU (Linux/X11 shell exists; Xvfb window verified
in labelled blit-fallback on SwiftShader), WebGPU
rebuilt-wasm browser proof, Metal/D3D12 backends, own
run-based text shaping
(non-ASCII still shapes in the platform shell — HarfBuzz in the
engine is P2, only when desktop/web needs it; measured metrics
+ packed atlas landed in Stage B, phone re-verification of the
new atlas/editor/clipboard paths pending the next APK),
TalkBack real-phone verification (provider + live regions +
adjustable actions are wired; no phone TalkBack proof claimed),
persistence/fling/pinch/split phone-feel verification on the
next APK, haptics/share/notify hook implementations (clipboard
+ font registration + store hooks are performed by the Android
shell), compiler keyed `probe`/`repeat` reconciliation emission
(`.key(...)` and `Split(...)` lower natively since the v32
audit round; Capsid's editor split is still wired in glue
because the panel is conditional), and `probe`/`repeat`
evaluate at
build time (bound Vision templates still re-render reactively;
keyed reconciliation is an engine/builder API -- the compiler
`.xui` lowering does not emit keys yet, and DL emission still
walks the tree each frame even though layout/damage work is
skipped for clean subtrees).

## Layout of this repo

- `SPEC.md` — Stage 0 decisions, architecture, stages, limits.
- `src/MODULES.md` — engine module map + canonical build list.
- `src/aeoncorex/fusion/fusion.xp` — engine index (no code; module map + build
  command, kept in every build so it cannot rot).
- `src/aeoncorex/fusion/core/core.xp` — `Fusion` forge, constants, colours, node arena + lifecycle/reconciliation/invalidation.
- `src/aeoncorex/fusion/widgets/widgets.xp` — builders + `weave_*` modifiers.
- `src/aeoncorex/fusion/text/text.xp` — text measure / wrap / paint text.
- `src/aeoncorex/fusion/layout/layout.xp` — flex/box layout.
- `src/aeoncorex/fusion/input/input.xp` — pointer/multi-touch gestures, scroll physics, keyboard focus, a11y, event queue.
- `src/aeoncorex/fusion/animation/animation.xp` — `strand` tweens on an injected clock.
- `src/aeoncorex/fusion/render/render.xp` — software rasteriser, paint, screenshots.
- `src/aeoncorex/fusion/resource/resource.xp` — decoded-asset LRU cache, byte budget, context-loss contract.
- `src/aeoncorex/fusion/font/font.xp` — generated SDF glyph atlas + metrics
  (`tools/gen_font.py`; Inter OFL + DejaVu mono, sources and
  licences in `assets/fonts/`).
- `examples/counter.xp` — runnable counter demo.
- `examples/flux_counter.xp` — flux reactive counter demo.
- [examples/widgets.xui](examples/widgets.xui) — declarative widget screen (compiles via
  `tools/xui_compile.py` to `examples/widgets.xp`).
- [examples/counter.xui](examples/counter.xui) — README target syntax reference.
- `android/` — engine-on-GPU APK build (`build-apk.sh`): XPhage app (`app_xp/main.xp`) + thin GLES3 shell (`app/src/main/cpp/shell.cpp.inc`); `main.c` is the retired Stage 2 skeleton proof.
- `tests/test_fusion.xp`, `tests/run_tests.sh`, `tests/golden/` —
  assertions + golden screenshot.

## Licence

AGPL-3.0 (see `LICENSE`), same as the compiler/XPM/xforge.
