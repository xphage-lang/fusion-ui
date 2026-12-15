# Fusion Display List Specification

Version: **1** (`FUSION_DL_VERSION` in
`src/aeoncorex/fusion/core/core.xp`). Android GLES3 is the
reference shell; the software rasteriser is the golden oracle.
Mac/Windows/iOS shells are future roadmap — Android is the
current focus.

## Contract

Paint emits parallel arrays on the `Fusion` forge: kind, rect,
radius, colour/colour2, alpha, seed, text, clip rect, and an
affine matrix, captured at emit time. A shell implementing
version N must refuse any other version loudly
(`fusion_dl_check_version`) instead of guessing at kind numbers.
Any kind, seed, or semantics change bumps the version.

## Kinds (v1)

| Kind | Name | Seed / text semantics |
|---|---|---|
| 0 | FUSION_DL_RECT | rounded rect, radius in logical px |
| 1 | FUSION_DL_GRADIENT | colour → colour2 vertical gradient |
| 2 | FUSION_DL_GLYPH | seed = face*128+code, SDF atlas sample |
| 3 | FUSION_DL_FADE | seed 0 fades down, 1 fades up (scroll edge) |
| 4 | FUSION_DL_SHADOW | seed = blur radius logical px, SDF falloff |
| 5 | FUSION_DL_IMAGE | seed -2 = decoded asset texture quad |
| 6 | FUSION_DL_TEXT | dl_text = shaped cluster UTF-8, shell rasterises |

## Capabilities

`fusion_dl_capabilities()` bitmask: shaped text (1), image (2),
shadow (4), transform (8). A shell that cannot honour a set bit
must fail loudly, not silently drop commands.

## Counters (acceptance harness)

`fusion_node_count`, `fusion_dl_count`, `frames_rendered`,
`frames_skipped` — measured in `tests/test_fusion.xp`
(acceptance 6.2 10k-row list DL windowing; 6.8 rebuild growth
baseline, expected to grow until node lifecycle P0-2 lands).
