# Fusion Display List Specification

Version: **2** (`FUSION_DL_VERSION` in
`src/aeoncorex/fusion/core/core.xp`). Android GLES3 is the
reference shell; the Vulkan backend (`backends/vulkan/`,
selectable, GLES3 fallback), the WebGPU backend
(`backends/webgpu/`, selectable in the web demo, software
fallback) and the Linux desktop shell (`backends/desktop/`,
X11 + Vulkan, blit fallback) consume the identical list and
vertex layout (portable builder:
`backends/common/fusion_dl_vertex.hpp`, mirrored in JS);
the software rasteriser is the golden oracle.
Mac/Windows/iOS shells are future roadmap — Android is the
current focus. Proof levels per shell live in each backend
README; a shell that cannot honour a kind/capability must
say so loudly (desktop kind 6 currently logs and paints
nothing; WebGPU kind 6 shapes via the browser text stack).

## Contract

Paint emits parallel arrays on the `Fusion` forge: kind, rect,
radius, colour/colour2, alpha, seed, text, clip rect, and an
affine matrix, captured at emit time. A shell implementing
version N must refuse any other version loudly
(`fusion_dl_check_version`) instead of guessing at kind numbers.
Any kind, seed, or semantics change bumps the version.

## Kinds (v2)

| Kind | Name | Seed / text semantics |
|---|---|---|
| 0 | FUSION_DL_RECT | rounded rect, radius in logical px |
| 1 | FUSION_DL_GRADIENT | colour → colour2 vertical gradient |
| 2 | FUSION_DL_GLYPH | seed = face*128+code, SDF atlas sample |
| 3 | FUSION_DL_FADE | seed 0 fades down, 1 fades up (scroll edge) |
| 4 | FUSION_DL_SHADOW | seed = blur radius logical px, SDF falloff |
| 5 | FUSION_DL_IMAGE | seed -2 = single decoded image; seed 1000+asset = resource-cache asset texture quad (multi-asset scenes emit one command per asset; shell keeps a per-seed LRU texture cache, segmented draws preserve painter order) |
| 6 | FUSION_DL_TEXT | dl_text = shaped cluster UTF-8; seed packs style (below); rect w = engine advance |

### DL_TEXT seed (v2, changed from v1 seed 0)

`seed = milli + style * 10000`, where milli is the fractional
font size (1000 = 16px em) and
`style = weight_code + family * 4 + font_id * 8`
(weight_code 0=400, 1=500, 2=600, 3=700; family 0=UI, 1=mono;
font_id 0 = baked/system, >0 = `fusion_font_register` asset
font). The shell shapes/rasterises at natural size
(16 * milli/1000 logical px) and must never squeeze glyphs to
fit the rect: the rect width is the engine advance, which is
the shell-measured advance once metrics land (below) and the
script-aware fallback before that.

## Text-run metrics contract (P0-3)

Shells that shape text (Android Paint/HarfBuzz) answer batched
measure requests:

1. Engine paint of an unmeasured shaped cluster enqueues one
   deduped request keyed (cluster, milli, weight, family,
   font_id), capped at 256/frame; geometry uses the
   script-aware fallback that frame.
2. The shell drains the queue once per frame, measures with
   the platform shaper, and calls
   `fusion_text_metrics_provide` with advance/ascent/descent
   in logical milli-px.
3. Provide bumps `tm_version` (mixed into frame/layout
   signatures), so the next frame re-measures, re-wraps and
   re-paints with caret/wrap/ellipsis/click geometry agreeing
   with the painted glyphs. Cache is LRU-bounded (1024).

Shaped bitmaps live in ONE packed dynamic atlas per shell
(Android: 2048x1024 premultiplied RGBA8 since P2, shelf
packing, free-rect reuse, LRU eviction, 1024-entry budget),
bound once per frame regardless of shaped-command count; the
shell logs shaped commands / atlas binds / entries / metrics
cache+pending per frame-timing line. Fallback chain:
registered asset font → system per-script font (Paint
fallback: Bengali/CJK/Arabic/emoji) → .notdef; the oracle
renders tofu. Monochrome clusters rasterise white and the
shell tints them with the DL colour; colour emoji keep their
saturated RGB and paint in colour (saturation test in the
shader; grey/white emoji parts take the tint — stated
limit). Emoji sequences (skin tone, VS16, keycap, flag pair,
ZWJ) are segmented as ONE cluster by the engine so the
platform shaper receives the whole sequence.

Shaping itself is the platform shell's (Android Paint =
HarfBuzz/Minikin + FreeType). HarfBuzz is NOT embedded in the
engine; embedding it is the P2 item for desktop/web shells
that have no platform shaper to borrow, and is not claimed
until it is actually linked and verified.

JNI contract (Android): the shell resolves the Java
rasteriser by name + JNI signature; a signature mismatch
must fail loudly in the log, never silently drop shaped
text (2026-12-15 invisible-Bangla regression: 5-int signature
declared for a 6-int method). `tests/run_tests.sh` derives
the signatures from the Java declarations and compares.

## Capabilities

`fusion_dl_capabilities()` bitmask: shaped text (1), image (2),
shadow (4), transform (8), measured text (16), packed atlas
(32), colour shaped text / RGBA atlas (64, additive in P2 —
kind/seed semantics unchanged, version stays 2). A shell
that cannot honour a set bit must fail loudly, not silently
drop commands.

## Counters (acceptance harness)

`fusion_node_count`, `fusion_dl_count`, `fusion_dl_text_count`,
`fusion_text_metrics_count/pending/hits/misses`,
`frames_rendered`, `frames_skipped`, editor
`editor_lines_total/editor_lines_painted` — measured in
`tests/test_fusion.xp` (10k-row list DL windowing; rebuild
plateau; 1,000-line editor paints visible lines only).
