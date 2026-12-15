# Fusion UI — Specification (Stage 0)

Status: **Stage 0 (this spec) + Stage 1 (core engine proof) —
internal development, not a release.** This document records the
decisions so later stages build on them instead of re-litigating
them. Later stages have since landed (GLES3 display-list backend
on a real phone, `.xui`/`flux` compiler lowering, widget set, SDF
shadows + transform stack, PNG/JPEG/BMP decoding, Android system
IME + accessibility bridges); README.md "What is verified" and
"Honest limits" are the current-state record, and §5 below stays
as the Stage 1 limit list it was written as.

Fusion UI is XPhage's own cross-platform UI framework: no JVM, no
Jetpack Compose, no SwiftUI, no HTML. One `.xui` source, the same
retained scene graph everywhere, rendered by Fusion's own engine on
each platform's native GPU API. It lives in its own repository (per
the XPhage README), separate from the compiler.

Design constraints inherited from XPhage itself, non-negotiable:

- **Medium learning curve** — must not become as hard as Rust (or as
  ceremony-heavy as Compose/SwiftUI). A counter app should be
  readable by a beginner in one sitting.
- **No compromise on performance or memory safety** — the engine is
  written in XPhage, arena-allocated, no per-frame allocation in the
  hot path by design.
- **Honest proof** — every stage states what is verified, on what,
  and what is still roadmap. Declared-only surface is labelled as
  such, never documented as working.

## 1. Decisions

| # | Decision | Choice | Why |
|---|----------|--------|-----|
| D1 | First GPU backend | **OpenGL ES 3.0 first** for the mobile proof; **Vulkan second**, behind the same rendering abstraction | GLES 3.0 runs on effectively every Android device in use and in emulators/CI without driver drama; it is the fastest path to a *real on-device proof*. Vulkan is the long-term Android/Linux backend (explicit control, lower CPU overhead) but its boilerplate would delay the first proof by weeks. Both sit behind one internal RHI (rendering hardware interface) so the scene graph, layout, text and input layers never see which backend is underneath. |
| D2 | Later backends | Metal (iOS/macOS), DirectX 12 (Windows), WebGPU (web), GLES/WebGL fallback | Same RHI. Order follows platform reach, not fashion. WebGPU now exists (P2, `backends/webgpu/`, headless-verified); Metal/D3D12 do not yet. |
| D3 | Scene model | **Retained scene graph** (a persistent node tree the engine owns), not immediate mode | Retained is what makes layout caching, hit-testing, focus, accessibility, animation state and dirty-region repaint tractable — and what Compose/SwiftUI/Flutter all converged on. Immediate mode (Dear ImGui style) is simpler to start and wrong for a declarative `.xui` language: the compiler lowers `fusion`/`Orbit`/`Vision` declarations into a retained tree once, then state changes mutate it. |
| D4 | Node storage | Flat arena: parallel arrays, node = integer id, children via first-child/next-sibling links | Cache-friendly, no pointer chasing, no reference cycles, trivially serialisable for golden tests and the future Capsid designer. (Also matches what XPhage compiles well today.) |
| D5 | Layout | Flexbox-style box model: `Orbit` = column, `OrbitH` = row, `Mesh` = grid; padding, gap, fixed size, `weight` (flex), fill, align, justify | One mental model, already familiar from the web/Compose, expressible in `weave()` modifiers. No constraint solver (Auto Layout style) — predictable, O(n), medium curve. |
| D6 | Text, first | **Bitmap font** (fixed-cell glyph atlas, integer scaling), ASCII first | Gets real text on screen and golden screenshots deterministic *now*, with zero shaping complexity. Honest limit: no kerning, no ligatures, no complex scripts. |
| D7 | Text, later | Own shaping pipeline: Unicode segmentation → bidi → shaping (HarfBuzz-class problem: Bangla/Arabic/Devanagari conjuncts, reordering) → glyph atlas (SDF/MSDF) | Shaping is the hardest part of a UI engine and must not be faked. It is its own stage, after the GPU proof. Until then Fusion does **not** claim correct Bangla/Arabic rendering — bitmap ASCII only. This matters: the project's home audience writes Bangla. |
| D8 | `.xui` syntax | The README target API is the spec: `fusion`, `Vision`, `Trigger`, `Orbit`/`OrbitH`, `Signal`, `Mesh`, `Spacer`, `weave()` modifiers, `strand` animations, `flux` state, `emit`/`absorb` events | The target was published in the XPhage README as roadmap illustration; Stage 0 adopts it as the design contract so docs, book and compiler work converge on one API. See §3. |
| D9 | Reference renderer | Software rasteriser (CPU framebuffer → PPM/PNG) is a permanent first-class backend | It is the golden oracle: every GPU backend must match its pixels (within stated tolerance) in screenshot tests, it runs headless in CI on every platform including BSDs, and it is the fallback where no GPU exists. "Identical pixels everywhere" is tested against it, not asserted. |
| D10 | Animation | `strand` tweens/springs on a deterministic clock: the engine takes `now_ms` as input, never reads the wall clock internally | Deterministic frames = reproducible golden screenshots mid-animation, and testable easing. Platform shells feed real vsync time. |
| D11 | Input | Pointer (down/up/move), keyboard focus (Tab/Enter/Space first), hit-testing against the retained tree, events out as action ids → `emit`/`absorb` | Touch and mouse unify as pointer. Gestures, IME/text input and accessibility are later stages, named honestly. |
| D12 | State | `flux` variables + `emit`/`absorb` (already real in the compiler); re-render = mutate retained tree, re-layout dirty subtree | No virtual-DOM diffing industry: the tree is the state. Fine-grained invalidation comes when profiling demands it. |

## 2. Architecture

```
.xui source ──(compiler, future stage)──▶ retained scene graph (arena)
                                              │  ▲
                              flux / emit / absorb (state + events)
                                              │
                        layout (flex/box) ────┤
                        animation clock ──────┤  strand tweens/springs
                        input / hit-test ─────┘
                                              │
                                   display list (rects, rounded
                                   rects, glyph quads, clips)
                                              │
                              ┌───────────────┴───────────────┐
                              │            RHI                │
                    ┌─────────┴──┐   ┌────────┴───┐   ┌────────┴────┐
                    │ GLES 3.0   │   │  Vulkan    │   │  software   │
                    │ (Stage 2)  │   │ (Stage 3)  │   │ rasteriser  │
                    │ Android/   │   │ Android/   │   │ (Stage 1,   │
                    │ Linux      │   │ Linux/Win  │   │  golden)    │
                    └────────────┘   └────────────┘   └─────────────┘
                         WebGPU joined the same RHI (P2); Metal / D3D12 later.
```

Layer rules:

- The scene graph, layout, text measurement, input and animation
  layers are **platform- and backend-free XPhage**. They must run
  headless (CI, BSDs, no GPU) against the software rasteriser.
- Backends consume a **display list**, never the scene graph
  directly. That is the seam that lets GLES come first and Vulkan
  slot in behind the identical abstraction (D1), and lets the
  software rasteriser be the pixel oracle for both.
- Platform shells (Android activity, iOS view, desktop window, web
  canvas) own: window/surface lifecycle, vsync clock, raw input,
  DPI. They are thin; everything interesting is shared.

## 3. The `.xui` language (target API)

Adopted from the XPhage README roadmap section. **This is the design
target; it does not compile yet.** Stage 1 proves the engine
underneath it through an equivalent builder API in plain `.xp`
(`fusion_orbit`, `fusion_vision`, `fusion_trigger`, `weave_*`
modifiers), so the semantics are real before the syntax is.

```xphage
// screen.xui — TARGET API (roadmap, not runnable today)
flux count:    int = 0
flux username: str = "Guest"

atom card = weave()
    .fill_width()
    .corner_radius(16)
    .elevation(3)
    .padding(20)
    .background("#1A1A2E")

fusion HomeScreen {
    Scaffold {
        top_bar: OrbitH(weave().background("#6C63FF").padding(16)) {
            Vision(f"Hello {username}")
            Spacer(weight: 1)
            Vision(f"Score: {count}")
        }
        content: Orbit(weave().padding(16)) {
            Signal(card) {
                Orbit {
                    Vision("Counter Demo")
                    Spacer(8)
                    OrbitH {
                        Trigger("-") { emit "decrement" }
                        Spacer(weight: 1)
                        Vision(f"{count}")
                        Spacer(weight: 1)
                        Trigger("+") { emit "increment" }
                    }
                }
            }
        }
        fab: Trigger("+", weave().corner_radius(28)) { emit "create_new" }
    }
}
```

Vocabulary (one canonical name per thing):

- `fusion Name { ... }` — a screen/component declaration.
- `Vision(text)` — text leaf. `Trigger(label) { emit ... }` — button.
- `Orbit { }` column, `OrbitH { }` row, `Mesh(cols:, gap:)` grid,
  `Signal(weave)` card/surface, `Spacer(n | weight:)` empty space,
  `Scaffold { top_bar: content: fab: }` screen frame.
- `weave()` — modifier chain: `width/height`, `fill_width/fill_height`,
  `weight`, `padding`, `background`, `corner_radius`, `elevation`,
  `alpha`, `rotate/scale`, `clip`, `scrollable_v`, `clickable`.
- `strand name { tween(...) | spring(...) }` — animation:
  `tween(alpha: 0.0 -> 1.0, duration: 300, easing: ease_out)`,
  `spring(scale: 0.6 -> 1.0, stiffness: 400, damping: 28)`,
  presets `gentle | wobbly | stiff | snappy | slow`.
- `flux` state, `emit`/`absorb` events — already real in XPhage.

Medium-curve rules for the syntax stage: no generics in user-facing
UI code, no lifetime annotations, modifiers read left-to-right like
the README, and every compile error names the component and the
modifier at fault. If a beginner needs to know what a scene graph
is to write a counter, the syntax has failed.

## 4. Stages

- **Stage 0 — this spec.** Decisions D1–D12. ✅ (this document)
- **Stage 1 — core engine proof (this repo, now).** Retained scene
  graph (arena), flex/box layout, bitmap text, input hit-testing +
  focus, animation clock with `strand` tweens, software rasteriser
  framebuffer with PPM/PNG screenshot output, counter demo, golden
  screenshot test. All in XPhage, headless, deterministic.
- **Stage 2 — GLES 3.0 backend + Android shell.** Display list →
  GLES; first on-device mobile proof; screenshot parity vs the
  software oracle on device/emulator.
- **Stage 3 — Vulkan backend** behind the same RHI (Android/Linux),
  parity-tested the same way. Desktop window shell (Linux first).
  Status (P2): Android swapchain backend implemented and
  selectable (`backends/vulkan/`, `FUSION_BACKEND=vulkan`,
  GLES3 default + loud fallback, all DL kinds 0-6, embedded
  SPIR-V); host offscreen exact-pixel verified (SwiftShader)
  and Android TU compile/link-verified for 3 ABIs.
  On-device swapchain presentation is NOT yet proven; the
  desktop window shell now exists (Linux/X11 + Vulkan,
  `backends/desktop/`, offscreen + Xvfb window verified in
  labelled blit-fallback on SwiftShader, swapchain on a real
  GPU not yet proven) — see `backends/vulkan/README.md` and
  `backends/desktop/README.md` for exact proof levels.
- **Stage 4 — `.xui` compiler lowering** in the XPhage compiler:
  `fusion`/`Vision`/`Trigger`/`Orbit`/`weave`/`strand` parse and
  lower to the Stage 1 builder semantics; `flux` mutation re-renders.
  (Compiler work happens in the compiler repo; this repo owns the
  runtime it lowers to.)
- **Stage 5 — text shaping** (D7): segmentation, bidi, complex-script
  shaping incl. Bangla, SDF glyph atlas. Until this lands, no claim
  of correct non-ASCII rendering.
- **Stage 6 — Metal / D3D12 backends** (WebGPU landed early in P2:
  `backends/webgpu/`, WGSL DL shader kinds 0-6, selectable in the
  web demo with software fallback, headless Chromium exact-pixel
  verified incl. the real widgets DL; rebuilt-wasm browser proof
  pending a current LLVM compiler + wasi-sdk), Capsid designer
  integration, mobile build in Capsid (arrives together with a
  working Fusion, per project sequencing — no placeholder).

Engine module layout (Stage 1 code, split for long-term
maintenance; canonical build list and dependency table in
`src/MODULES.md`): `src/aeoncorex/fusion/fusion.xp` is a code-free index kept in
every build, `src/aeoncorex/fusion/font/font.xp` the generated glyphs, then
`src/aeoncorex/fusion/core/core.xp` (forge/constants/colours/arena), `src/aeoncorex/fusion/widgets/widgets.xp`
(builders + `weave_*`), `src/aeoncorex/fusion/text/text.xp` (measure/wrap/paint text),
`src/aeoncorex/fusion/layout/layout.xp`, `src/aeoncorex/fusion/input/input.xp`, `src/aeoncorex/fusion/animation/animation.xp`,
`src/aeoncorex/fusion/render/render.xp` (rasteriser/paint/screenshots), and
`src/aeoncorex/fusion/resource/resource.xp` (decoded-asset LRU cache, Stage C). Builds list the
entry file first, then the engine files in that order; there is no
include mechanism yet, and each module header states its
responsibility, dependencies, and public API.

## 4b. Professional UI stage (Stage A, unreleased)

Implemented and test-verified (500/500 unit + 57/57 flux,
counter golden byte-exact): navigation stack with deep links,
overlay layer (dialog/sheet/menu/toast), lazy virtualised
list, checkbox/radio/progress/chip/avatar/badge/divider/app
bar/tabs/search field, theme tokens + light/dark, fractional
typography, vector icon glyphs, gestures, text-field depth
(selection/clipboard/keyboard types/password/validation/
multiline), multi-asset image cache, async data states,
date/time/colour pickers, RTL/safe-area/breakpoints/
lifecycle/platform hooks/state save-restore. The `.xui`
vocabulary stays XPhage-style: `forge` components,
`probe`/`diverge`, `repeat`, `BeamBar`, `NavOrbit`, `Stream`,
`Veil`, `Rise`, `Fan`, `Tick`, `Choice`, `PulseBar`, `Tag`,
`Halo`, `Beacon`, `Probe`, `Glyph`, `.type()`/`.theme()`/
`.keyboard()` weave modifiers -- lowered natively by the
compiler, and `xpm run` builds a full `.xui` app end to end.

## 5. Honest limits of Stage 1

- Software rasteriser only. No GPU, no window, no Android/iOS.
- Bitmap ASCII text only (9×16 cell, integer scale). No shaping,
  kerning/shaping yet. Word wrap, ellipsis and box clip landed after the 60fps phone proof (title/FPS edge-overflow fix).
- Layout: flex row/column, padding, gap, weight, fill, fixed size,
  align/justify, vertical scroll node with clip + clamped offset. No grid (`Mesh`), elevation/shadow,
  rotation/scale transforms yet — those `weave` modifiers are spec,
  not code.
- Input: pointer + basic keyboard focus. No gestures, IME,
  accessibility tree, or text editing.
- Animation: tweens (linear/ease-out/ease-in-out) on alpha and
  offset. Springs are spec'd, not implemented.
- Single-threaded, one scene, no retained-tree diffing/rebuild API
  yet — the demo mutates node text directly, which is the Stage 4
  lowering target, not the final authoring model.

## 6. Licensing

AGPL-3.0, same as the compiler/XPM/xforge (see `LICENSE`). The
SDF glyph atlas in `src/aeoncorex/fusion/font/font.xp` is generated by
`tools/gen_font.py` from Inter (SIL OFL 1.1) and DejaVu Sans Mono
(freely redistributable); source fonts and licences live in
`assets/fonts/`, and the generated table is credited in the file
header. Architecture inspiration from Slint's published design
(SDF bitmap fonts, layout constraints, damage tracking) is
acknowledged in the study plan; no Slint code or assets are used
(Slint is GPL/royalty-free/commercial triple-licensed).

## 4c. Font / damage / layout stage (unreleased)

Slint-inspired, Fusion's own implementation (study plan:
`fusion-slint-study-plan.md` in the project notes; architecture
borrowing only, no Slint code/assets):

- **F1 font**: Inter Regular/Medium/SemiBold SDF atlas
  (40x48 distance texels per glyph -- 2 per logical px, spread
  +-1.5px -- per-glyph advance/bearing in 1/256 em, GPOS
  kerning pairs), mono face (DejaVu Sans Mono) reserved for
  code surfaces via `weave_font_family`. DL glyph seed carries
  the face (`face * 128 + code`); the GLES shader smoothsteps
  the distance field with one-physical-pixel fwidth AA and a
  half-texel-correct UV, the oracle samples the same field
  bilinearly. (First cut was 1 texel/logical px, +-3px spread:
  phone proof 2026-12-15 showed grey, soft stems at 3x scale
  next to native text; the denser field is the fix.) ASCII atlas only -- non-ASCII keeps
  the shaped shell path (F2 measured shaped metrics + packed
  dynamic atlas, F3 run-based shaping, still ahead).
- **Damage/frame scheduling**: scene signature over paint-read
  state; idle frames skip layout+paint and reuse the cached
  display list (shell still draws it per vsync -- swapchains
  cannot present a skipped frame); explicit damage rect via
  `fusion_invalidate`, oracle partial repaint preserving the
  rest of the framebuffer; rendered/skipped counters.
- **Layout constraints**: `fusion_measure` min/preferred/max
  protocol (text min = longest word), `weave_min_size` /
  `weave_max_size` bounds, overlay sizing and weight-shrink
  floors consume measured constraints.
- **Touch slop / scroll gesture**: a press that moves past
  `FUSION_TOUCH_SLOP` (12 logical px) from its down point is a
  scroll/drag, not a tap -- tap activation is cancelled, the
  pressed visual clears, and the scrollable node (lazy list, or
  the nearest `Scroll` ancestor / the `Scroll` container under
  an empty-space press) takes the gesture with content following
  the finger. Lazy rows select + activate only on a clean tap
  release (never on pointer-down), the search clear zone fires
  only on a tap that stayed inside it, sliders keep their drag,
  and platform cancel (`ACTION_CANCEL` ->
  `fusion_pointer_cancel`) ends a gesture with no activation.
  Phone report 2026-12-15: scrolling a list fired whatever
  option the finger started/ended on; this is the fix.


## 4d. Audit roadmap M1 (2026-12-15, Android focus)

M1 "scroll trust + truth + counters": touch-slop gesture
arbitration (phone re-test pending on v25+), doc truth pass,
display-list contract versioned (`FUSION_DL_VERSION` = 1,
`docs/dl-spec.md`, shell refuses unknown version/kind), and
counters + acceptance harness baselines in the unit suite
(454/454 + flux 57/57): 10,000-row lazy list renders 321 DL
commands (windowed); 100 rebuilds grow the arena to 200 nodes
— the P0-2 node-lifecycle baseline. Mac/Windows/iOS remain
future roadmap; Android is the current focus. Next: P0-2
lifecycle + P0-3 text-run contract.

## 4e. Audit Stage A: lifecycle + invalidation + perf gates (2026-12-15, unreleased)

P0-2 / P0-5 / P1-8 (harness) implemented, test-verified
(500/500 unit + 57/57 flux, counter golden byte-identical;
Capsid host simulation, no APK built in this stage):

- **Node lifecycle**: `fusion_dispose` frees a subtree (hooks,
  lazy rows, animations, focus/root/overlay/nav references),
  slots recycle through a free list with full field reset, and
  generation handles (`fusion_handle`/`fusion_handle_valid`)
  reject stale ids after reuse. `fusion_replace_root`,
  `fusion_dispose_detached` (probe/diverge branches the
  compiler builds but does not attach), nav-replace disposal
  and toast-expiry disposal keep rebuilds plateaued:
  acceptance 6.8 live/arena = 2/2 after 100 dispose-rebuilds
  (was 200 live at M1); Capsid glue dispose+sweep per rebuild
  holds live 35 / arena 123 over 100 nav + 50 palette cycles
  in host simulation (editor screen live 69, arena unchanged).
- **Keyed identity**: `weave_key` + `fusion_reconcile_children`
  match by key+kind (unkeyed by position among same-kind),
  update declarative props, preserve scroll/caret/field text/
  stateful values/focus on kept nodes, dispose unmatched old
  children and duplicate shells. Mount/dispose hooks are
  action ids on the normal event queue. Honest limit: the
  compiler `.xui` lowering does not emit keys yet, so
  probe/repeat/Stream use this through the builder/glue API
  until a `.key(...)` lowering lands in the compiler repo.
- **Invalidation + batching**: per-node layout/paint dirty
  flags (`fusion_touch`, wired through setters/weaves/input/
  animation/theme), ancestor marking, measure/arrange caches
  keyed by dirty sequence (clean subtrees skip; measure never
  disturbs arranged geometry), whole-layout skip on
  paint-only frames, oracle damage-repaint subtree skip, and
  nestable mutation batches coalesced into one frame.
  Measured on a 23-node scene: toggle = 0 layout node-passes,
  2/347 DL commands changed; typing = 3 layout node-passes,
  3/341 DL changed; damage repaint paints 4, skips 19.
  Direct field writes bypassing setters change the layout/
  frame signatures and force a safe full pass instead of
  trusting stale clean flags. DL emission still walks the
  tree (shell needs a complete list); the DL-diff counter is
  the locality proof, layout/damage skips are the saved work.
- **Perf gates**: counters for live/arena/free nodes, DL,
  dirty layout/paint, last-frame layout/paint visited vs
  skipped (node-passes) and DL-changed; budget assertions at
  ~3-4x measured baselines (10k list DL 321 <= 400, typing DL
  diff 3 <= 12, typing layout 3 <= 10, damage paint 4 <= 10).
  No golden-matrix or device perf gate yet (P1-8 remainder).

## 4f. Audit Stage B: text-run + editor + clipboard/keyboard + fonts (2026-12-15, unreleased)

P0-3 / P0-4 / P1-4 / P1-6 (Android-feasible subset) implemented,
test-verified (563/563 unit + 57/57 flux, counter golden
byte-identical; Capsid host simulation + oracle screenshot;
Java compile-checked, shell C++ compile-checked against the
NDK — no APK built or pushed in this stage, Fusion release
hold stands):

- **Text-run contract (P0-3)**: shell-measured shaped advances
  returned to the engine in one batched drain per frame,
  cached LRU (1024) keyed (cluster, milli, weight, family,
  font_id); measure/wrap/ellipsis/caret/click share the
  measured advance once it lands (`tm_version` re-runs layout),
  script-aware fallback before that. `setTextScaleX` squeeze
  removed; Paint measures/rasterises at natural size. DL
  bumped to v2 (DL_TEXT seed packs size/weight/family/font,
  docs/dl-spec.md). Android shell: one packed 2048x1024 shelf
  atlas (free-rect reuse, LRU eviction, 1024-entry budget)
  bound once per frame for all shaped text, replacing
  texture-per-cluster; frame log carries shaped commands /
  atlas binds / entries / metrics cache+pending. Host proof:
  Bangla/Chinese/mixed measured widths + caret prefix + click
  caret + wrap agree; DL_TEXT rects carry the measured advance.
  Phone proof of the new atlas pending the next APK.
- **Rich-text editor core (P0-4)**: `weave_editor` mode on a
  text-field node (IME/a11y contracts unchanged): span model
  (byte range → colour/weight/kind), per-visible-line XPhage
  syntax highlighter (Capsid is XPhage-only), line-number
  gutter, virtualised line rendering (1,000-line document:
  1,001 lines total, 10 painted, DL 177; scrolled to line 500:
  DL 234, same painted bound), line-aware caret placement,
  drag scroll, long-press word selection + drag handles,
  multiline selection paint, undo/redo snapshot stack (typing/
  delete coalescing, paste/symbol groups, 50-entry cap).
  Capsid editor wired (syntax + gutter + Copy/Cut/Paste/
  Select-all row); host simulation: palette, long-press select
  "main", copy hook, paste, Ctrl+Z, 20 nav cycles live 77 /
  arena 131 plateau. Honest limits: per-line lexing (no block
  comments/multiline strings across lines), undo history is
  per editor node (screen rebuild resets it; Capsid snapshot
  fallback covers Format), Gboard whole-text sync does not
  record engine undo (shell editor owns that history).
- **Clipboard + hardware keyboard (P1-4)**: engine copy/cut
  hooks + sequence, shell sync without echo, paste-request
  hook; Android ClipboardManager bridge (copy/cut write,
  Ctrl+V + Paste button read-then-paste). Hardware chords in
  `dispatchKeyEvent` → `fusion_key`: app shortcuts
  (`fusion_shortcut_bind`, Capsid Ctrl+S save, Ctrl+P/F
  palette) win over widget handling; editor Ctrl+A/C/X/V/Z/Y,
  arrows/Home/End (line-aware), PageUp/Down, Shift+arrows/
  Home/End selection, Ctrl+arrows word jump, Ctrl+Home/End.
  Cluster-aware caret/backspace/delete (Bangla conjunct = one
  step). Host-tested engine side; Java compile-checked.
- **Font loading + fallback (P1-6 subset)**: `fusion_font_
  register(name, asset)` + `weave_font_id`; shell loads the
  asset with `Typeface.createFromAsset`, shaped runs carry the
  id in the DL seed + metrics key. Fallback chain formalised:
  registered font → system per-script font (Paint) → tofu.
  Emoji via system fallback; colour emoji landed in Stage D
  (RGBA atlas, below). No HarfBuzz embedded (P2).

## 4g. Audit Stage C: scroll physics + gestures + split + resources + persistence + a11y (2026-12-15, unreleased)

P0-1 remainder / P1-1 / P1-2 / P1-3 / P1-5 / P1-7 / P1-8
remainder / P1-9 implemented, test-verified (654/654 unit +
57/57 flux, counter golden byte-identical, golden matrix
byte-exact; Capsid APK 0.1.12-capsid-mobile versionCode 28
built, signed and badging-verified; Fusion release hold
stands, no release/tag):

- **Scroll physics (P1-2)**: touch-history fling velocity
  (120ms window, stale-hold guard) with exponential
  deceleration on the injected clock; measured host fling
  release scroll 90 -> settled 907 of max 4600, velocity
  settles to 0 and position is stable. Overscroll rubber-band
  (damped 1/2, capped 72px, scroll offset stays clamped)
  with primary edge glow and spring-back. Nested scroll:
  innermost consumes to its edge, remainder hands to the
  parent (host-verified inner 850/850, outer +60). Transient
  scrollbar (visible only while scrolling/flinging/dragging)
  with thumb geometry, track jump and thumb drag in the
  rightmost 16px. Touch-slop accidental-click regressions
  (lazy-row tap, scroll release, cancel) still pass.
- **Multi-touch recognisers (P1-3)**: pointer-id table,
  formal gesture states (none/possible/scroll/pinch/split/
  scrollbar). Second finger promotes to pinch and cancels
  tap/long-press/scroll; remaining-finger release never
  activates. Consumers: image pinch scale (host 2000 milli),
  rich-editor pinch font zoom (1000 -> 2000 milli, Capsid
  folds it into persisted font size), two-finger pan scroll
  (host +40px). Long-press returns 0 under scroll/pinch/
  split/scrollbar arbitration.
- **Split panels (P1-1)**: `fusion_split` vertical/horizontal,
  ratio per-mille, min-size floors (proportional when the
  container is too small), draggable divider with grab pill,
  keyboard/a11y adjust, ratio preserved across keyed rebuild
  and state save/restore. Capsid editor/problems split wired
  in glue (ratio persisted); compiler `.xui` Split lowering
  is future work, builder/glue is the honest current path.
- **Resource cache (P1-5)**: `resource` module, LRU byte
  budget (64MiB default), stable asset ids with pixel
  compaction on eviction, procedural fallback, hit/miss/
  eviction stats (host: 2 live / 8 bytes / 1 eviction under
  an 8-byte test budget). Shell multi-texture cache keyed by
  DL image seed with segmented draws in painter order;
  surface/context loss bumps the engine generation and the
  shell rebuilds textures from arena pixels on restore
  (host-simulated; phone surface-loss proof pending).
- **Persistence + lifecycle (P1-7)**: engine store hooks
  (`store:<key>` / `store-get:<key>`, engine never touches
  the filesystem); Android shell writes app-private files and
  provides the blob before first build; lifecycle bridge
  forwards resume/pause. Capsid serialises files (escaped
  name/content), tab, theme, backend, autosave, font, split
  ratio and editor caret/first-line; restore is clamped and
  versioned by key presence. Host/no-shell fallback stays
  in-memory. Disk restart proof is a phone test.
- **TalkBack depth (P1-9)**: live regions (polite/assertive)
  serialised in the a11y tree, toast/status announce queue
  with sequence, adjustable slider/split (RangeInfo +
  increment/decrement/set-value), checked/scrollable states,
  separator role, document focus order, Capsid icon labels
  (Previous/Next file, symbol keys, Editor font size, Code
  editor <file>). Android provider maps all of it; real
  TalkBack phone proof remains a user test, not claimed.
- **Golden matrix + perf budgets (P1-8 remainder)**:
  per-widget/theme oracle scenes (widgets dark, widgets
  light, split-editor) generated by the unit suite, visually
  verified, and byte-compared against `tests/golden/` with
  SHA256SUMS. Measured Stage C baselines: widgets DL 78,
  split-editor DL 48, budgets at ~5x; earlier budgets stand
  (10k list DL 321 <= 400, typing DL diff 3 <= 12).

### Audit roadmap P0/P1 status (2026-12-15)

| Item | Status |
| --- | --- |
| P0-1 touch/gesture arbitration | Done (slop, scroll/pinch/split/scrollbar cancellation) |
| P0-2 node lifecycle | Done (Stage A) |
| P0-3 text-run contract | Done (Stage B, DL v2) |
| P0-4 rich-text editor | Done (Stage B) |
| P0-5 invalidation/batching | Done (Stage A) |
| P1-1 split panels | Done (builder/glue; compiler lowering future) |
| P1-2 scroll physics | Done |
| P1-3 multi-touch recognisers | Done |
| P1-4 clipboard/hardware keyboard | Done (Stage B) |
| P1-5 multi-asset/resource cache | Done |
| P1-6 font loading/fallback | Done subset (Stage B; colour emoji Stage D) |
| P1-7 persistence/lifecycle | Done (phone restart proof pending) |
| P1-8 counters/golden/perf gates | Done |
| P1-9 TalkBack/a11y depth | Done (real TalkBack proof pending) |

## 4h. Audit Stage D: invisible-Bangla fix + colour emoji (2026-12-15, unreleased)

- **Root cause (phone report)**: Bangla typed into the Capsid
  palette search field filtered ("No matches") but the white
  field looked empty. Engine/glue proven correct on host
  (light theme: composing + committed Bangla emit DL_TEXT in
  dark `#171724` on white surface, inside the field clip).
  The shell resolved the Java rasteriser with a JNI
  signature declaring FIVE int params for a SIX-int method
  (`renderRunAlpha`); `GetStaticMethodID` failed, the
  exception was cleared, every shaped cluster returned no
  atlas entry and sampled UV (0,0) = transparent. ASCII SDF
  text, filtering and IME were unaffected — exactly the
  reported symptom. Fix: correct signature
  (`renderRunRgba`, `(Ljava/lang/String;FIIIIII)[B`), loud
  one-time log if the bridge is ever missing, and a
  `tests/run_tests.sh` contract check that derives both
  text-bridge JNI signatures from the Java declarations.
  Engine regression tests cover the light-theme search
  field composing/committed DL_TEXT colour + clip.
- **Colour emoji (P2 smallest real step)**: packed shaped
  atlas R8 → premultiplied RGBA8 (2048x1024, same shelf/LRU
  packing, bound once). Java rasterises at natural size;
  monochrome clusters are white and the shader tints them
  with the DL colour, saturated colour-emoji RGB is kept
  (saturation smoothstep; grey/white emoji parts take the
  tint — stated limit). Engine segmentation now keeps emoji
  sequences whole (skin-tone modifiers, VS16, keycap,
  regional-indicator flag pairs, ZWJ) so Paint/HarfBuzz
  forms the single colour glyph; `fusion_cluster_count`
  steps by `fusion_cluster_end` so count/caret/paint agree
  by construction. DL capability bit 64
  (`FUSION_DL_CAP_COLOR_TEXT`, additive; version stays 2).
- **HarfBuzz honesty**: shaping is still the platform
  shell's (Android Paint = HarfBuzz/Minikin + FreeType).
  HarfBuzz is NOT embedded in the engine and is not claimed;
  embedding is for desktop/web shells with no platform
  shaper to borrow. Phone proof of the fixed bridge + colour
  emoji pending the next APK (no APK/push/release in this
  stage; Fusion release hold stands).

Honest remaining (P2/P3/future): HarfBuzz shaping inside the
engine (platform shell shapes today; desktop kind-6
rasterisation not wired yet), Vulkan on-device swapchain
proof, desktop swapchain proof on a real GPU + Wayland,
WebGPU rebuilt-wasm/real-browser proof, Metal/D3D12/iOS
backends, compiler `.xui`
`.key`/Split lowering, and phone proof for TalkBack,
persistence restart, fling/pinch/split feel, keyboard header
pan, the packed atlas, the fixed shaped-text bridge and
colour emoji.
