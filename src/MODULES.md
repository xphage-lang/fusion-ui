# Fusion UI engine modules

The engine is plain XPhage split by responsibility. XPhage has no
include/import mechanism for a multi-file library yet, so every
build lists the engine files explicitly. **The list below is the
canonical one.** When a module is added, renamed, or removed,
update it here, in `tests/run_tests.sh`, in `tools/xui_compile.py`
(`ENGINE_FILES`, which stamps the build command into generated
`.xp` files), and in the example/README headers — together, in the
same change, never in one place only.

## Canonical build list

Entry file first, then the engine in this order:

```sh
$XPHAGE build <entry>.xp src/fusion.xp src/font.xp src/core.xp \
    src/widgets.xp src/text.xp src/layout.xp src/input.xp \
    src/animation.xp src/render.xp
```

Engine files only (what follows the entry):

```
src/fusion.xp src/font.xp src/core.xp src/widgets.xp src/text.xp src/layout.xp src/input.xp src/animation.xp src/render.xp
```

The order is dependency order for humans (font before core, which
builds the glyph table; render last, it paints everything). The
compiler resolves pulses across the files of one build, so the
order is a maintenance convention, not a linkage requirement — but
keep it anyway so every build command in the repo reads the same.
The entry file must come first: the compiler resolves stdlib
`~link` only for the entry file of a multi-file build (verified
against v0.2.0), which is also why the engine itself uses only
`extern "C"` xprt primitives and no `~link`.

## Modules

| File | Responsibility | Depends on |
| --- | --- | --- |
| `src/fusion.xp` | Index only, no code: module map + build command. Kept in the build list so it cannot rot. | — |
| `src/font.xp` | Generated anti-aliased glyph atlas (9×16 logical cell, 2x coverage), ASCII 32–126 (`tools/gen_font.py`; do not edit by hand). `FUSION_FONT_W/H/SS`, `fusion_font_build`, `fusion_font_cov`. | — |
| `src/core.xp` | `Fusion` forge (whole engine state), `FUSION_*` constants, packed colours, node-arena primitives, the two `extern "C"` xprt primitives. | font |
| `src/widgets.xp` | Builder API mirroring the `.xui` vocabulary: Orbit/OrbitH/Signal/Vision/Trigger/Spacer/Scroll, text field/toggle/slider/image + accessors, all `weave_*` modifiers. | core, input (caret re-clamp on programmatic text set) |
| `src/text.xp` | Text measurement, word-aware wrap line counting, glyph-run drawing, node text paint (wrap/ellipsis/clip). | core, font, render (`fusion_set_pixel` sink) |
| `src/layout.xp` | Deterministic integer flex/box layout, scroll offset clamping. | core, text, input (caret re-clamp after layout) |
| `src/input.xp` | Hit-testing (inverse-mapped through the transform stack), hover/pressed/focus, pointer + keyboard semantics per widget, action-id event queue, IME composition/sync, accessibility semantic tree + actions. | core, font, layout (scroll action) |
| `src/animation.xp` | `strand` tweens + springs (alpha/offset/scale/rotate, easings) on a deterministic injected clock. | core |
| `src/render.xp` | Software rasteriser + golden oracle: blending, SDF rounded rects/shadows, transform-aware paint, clip, widget/tree paint, display list, PPM/PNG screenshots, PNG/JPEG/BMP decoding. | core, text, layout, input (slider geometry) |

Each module file header repeats its responsibility, dependencies,
and public API. "Public" means app/shell-facing; pulses marked
shared-internal are used across modules but are not app API.
XPhage does not enforce any of this — it is one compilation unit —
so the headers and this table are the contract reviewers check.

Known mutual references (honest, not hidden): `text` paints through
render's `fusion_set_pixel` while `render` calls text paint;
`widgets`/`layout` call input's `fusion_text_field_ensure_caret`.
If strict layering is ever needed, the framebuffer pixel sink and
the caret-scroll clamp are the two seams to move into core first.

## Adding a module

1. Create `src/<name>.xp` with the standard header
   (responsibility / depends-on / public API).
2. Insert it into the canonical list above at its dependency
   position, and mirror the change in `tests/run_tests.sh`,
   `tools/xui_compile.py`, `src/fusion.xp`, README, and example
   headers.
3. `tests/run_tests.sh` must still pass with the golden screenshot
   byte-identical unless the change deliberately alters pixels.
