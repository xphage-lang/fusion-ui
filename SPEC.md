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
| D2 | Later backends | Metal (iOS/macOS), DirectX 12 (Windows), WebGPU (web), GLES/WebGL fallback | Same RHI. Order follows platform reach, not fashion. None of these exist yet. |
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
                         Metal / D3D12 / WebGPU join the same RHI later.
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
- **Stage 4 — `.xui` compiler lowering** in the XPhage compiler:
  `fusion`/`Vision`/`Trigger`/`Orbit`/`weave`/`strand` parse and
  lower to the Stage 1 builder semantics; `flux` mutation re-renders.
  (Compiler work happens in the compiler repo; this repo owns the
  runtime it lowers to.)
- **Stage 5 — text shaping** (D7): segmentation, bidi, complex-script
  shaping incl. Bangla, SDF glyph atlas. Until this lands, no claim
  of correct non-ASCII rendering.
- **Stage 6 — Metal / D3D12 / WebGPU backends**, Capsid designer
  integration, mobile build in Capsid (arrives together with a
  working Fusion, per project sequencing — no placeholder).

Engine module layout (Stage 1 code, split for long-term
maintenance; canonical build list and dependency table in
`src/MODULES.md`): `src/aeoncorex/fusion/fusion.xp` is a code-free index kept in
every build, `src/aeoncorex/fusion/font/font.xp` the generated glyphs, then
`src/aeoncorex/fusion/core/core.xp` (forge/constants/colours/arena), `src/aeoncorex/fusion/widgets/widgets.xp`
(builders + `weave_*`), `src/aeoncorex/fusion/text/text.xp` (measure/wrap/paint text),
`src/aeoncorex/fusion/layout/layout.xp`, `src/aeoncorex/fusion/input/input.xp`, `src/aeoncorex/fusion/animation/animation.xp`, and
`src/aeoncorex/fusion/render/render.xp` (rasteriser/paint/screenshots). Builds list the
entry file first, then the engine files in that order; there is no
include mechanism yet, and each module header states its
responsibility, dependencies, and public API.

## 4b. Professional UI stage (Stage A, unreleased)

Implemented and test-verified (454/454 unit + 57/57 flux,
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
