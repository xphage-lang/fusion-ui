#!/usr/bin/env python3
"""Generate src/aeoncorex/fusion/font/font.xp: SDF glyph atlas + metrics.

Faces (compile-time embedded resources, Slint bitmap-font lesson
applied in Fusion's own way -- architecture inspiration only, no
Slint code/assets):

  face 0  Inter Regular   (UI text, weight 400)
  face 1  Inter Medium    (weight 500)
  face 2  Inter SemiBold  (weight >= 600)
  face 3  DejaVu Sans Mono (code-editor surfaces only)

Inter is SIL OFL 1.1 (assets/fonts/Inter-LICENSE.txt); DejaVu is
freely redistributable (assets/fonts/DejaVu-LICENSE.txt). Source
TTFs live in assets/fonts/ so regeneration is reproducible; the
runtime embeds only the generated table below, never the TTFs.

Geometry contract (logical px at the 16px base size, i.e.
font_milli = 1000; everything scales by milli/1000):

  * line box height 16, baseline 12.8 below the line top
  * glyph quad (atlas cell) 20x24, its top-left at
    (pen_x - 2.5, line_top - 5); pen origin sits 2.5px into
    the cell, baseline 17.8px below the cell top
  * advance / bearing / kerning in 1/256 em units, so text
    width in px = sum(advance256) * milli / 16000
  * SDF texels: TWO per logical px of cell (40x48 texels for
    the 20x24 logical cell), signed distance in logical px
    clamped to [-1.5, +1.5], stored 4-bit (0..15, 7.5 = glyph
    edge, 5 texel-steps per logical px). Phone proof
    2026-12-15: one texel per logical px with a +-3px spread
    gave 0.4px distance steps; magnified 3x on a phone the
    thin Inter stems never reached full alpha and text looked
    grey/soft next to native apps, which rasterise at physical
    pixels. Finer spatial sampling + a tighter spread (only
    the near-edge field matters for AA) fixes the stem core.
    Rasterised at 8x and distance-transformed at that
    resolution, then sampled at texel centres.

Table layout in the Vec<int> built by fusion_font_build():
  [0, SDF_BYTES)            packed SDF: two 4-bit texels per
                            byte, face-major, then glyph
                            (ASCII 32..126), then row-major
                            40x48 texel cell
  [SDF_BYTES, +4*95*2)     per glyph: advance256, bearing256
  then kern pairs:          left_code, right_code, adjust256
                            (Inter Regular GPOS PairPos, ASCII
                            pairs with |adjust| >= 8/256 em;
                            applied to all Inter faces -- the
                            pair adjustments differ by <2/256em
                            between weights, measured)

The packed bytes are emitted as a base85 string (printable
ASCII, no quote/backslash) split into chunks and decoded by
fusion_font_build(); 22.8k decimal push statements would bloat
both the source and every backend's compile.

ASCII only in the atlas: non-ASCII clusters keep the shaped
shell path (FUSION_DL_TEXT, Android Paint/HarfBuzz), which is
also where Bangla/Chinese shaping lives. Honest limit, stated
in SPEC.md.

Usage: python3 tools/gen_font.py   (from the repo root)
Needs: Pillow, fontTools, scipy, numpy.
"""
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from fontTools.ttLib import TTFont
from scipy import ndimage

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FACES = [
    ("Inter Regular", "assets/fonts/Inter-Regular.ttf"),
    ("Inter Medium", "assets/fonts/Inter-Medium.ttf"),
    ("Inter SemiBold", "assets/fonts/Inter-SemiBold.ttf"),
    ("DejaVu Sans Mono", "assets/fonts/DejaVuSansMono.ttf"),
]
FIRST, LAST = 32, 126
GLYPHS = LAST - FIRST + 1
CELL_W, CELL_H = 20, 24          # logical px at base size
TEX_PER = 2                      # SDF texels per logical px
TEX_W, TEX_H = CELL_W * TEX_PER, CELL_H * TEX_PER
PEN_X, CELL_TOP = 2.5, 5.0       # pen offset in cell; cell top above line top
BASELINE = 12.8                  # below line top, logical px
SS = 8                           # raster supersample
EM_PX = 16 * SS                  # raster em size
SPREAD = 1.5                     # SDF clamp, logical px

# Base85 alphabet: printable ASCII minus quote and backslash.
ALPHABET = "".join(chr(c) for c in range(33, 127) if chr(c) not in '"\\')
assert len(ALPHABET) == 92
ALPHABET = ALPHABET[:85]


def b85encode(data: bytes) -> str:
    out = []
    pad = (-len(data)) % 4
    data = data + b"\0" * pad
    for i in range(0, len(data), 4):
        v = int.from_bytes(data[i:i + 4], "big")
        chars = []
        for _ in range(5):
            chars.append(ALPHABET[v % 85])
            v //= 85
        out.append("".join(reversed(chars)))
    return "".join(out)


def glyph_sdf(font_path, ch):
    """40x48 SDF nibbles (0..15) for one glyph."""
    font = ImageFont.truetype(font_path, EM_PX)
    im = Image.new("L", (CELL_W * SS, CELL_H * SS), 0)
    # PIL anchors text at the ascender top by default; use the
    # baseline anchor ("ls": left-baseline) so placement is exact.
    ImageDraw.Draw(im).text(
        (PEN_X * SS, (CELL_TOP + BASELINE) * SS), ch,
        font=font, fill=255, anchor="ls")
    mask = np.asarray(im) > 127
    if not mask.any():
        return [0] * (TEX_W * TEX_H)
    # Signed distance in raster px, positive inside the glyph.
    dist_in = ndimage.distance_transform_edt(mask)
    dist_out = ndimage.distance_transform_edt(~mask)
    dist = (dist_in - dist_out) / SS  # logical px
    nibbles = []
    for ty in range(TEX_H):
        for tx in range(TEX_W):
            # Sample at the texel centre of the 8x field: texel
            # tx covers logical [tx/TEX_PER, (tx+1)/TEX_PER).
            d = dist[int((ty + 0.5) / TEX_PER * SS),
                     int((tx + 0.5) / TEX_PER * SS)]
            v = int(round((max(-SPREAD, min(SPREAD, d)) / SPREAD) * 7.5 + 7.5))
            nibbles.append(max(0, min(15, v)))
    return nibbles


def face_metrics(font_path):
    """[(advance256, bearing256)] for ASCII 32..126."""
    f = TTFont(font_path)
    upem = f["head"].unitsPerEm
    cmap = f.getBestCmap()
    hmtx = f["hmtx"]
    out = []
    for code in range(FIRST, LAST + 1):
        name = cmap.get(code)
        if name is None:
            out.append((128, 0))
            continue
        adv, lsb = hmtx[name]
        out.append((round(adv / upem * 256), round(lsb / upem * 256)))
    return out


def kern_pairs(font_path):
    """ASCII GPOS PairPos adjustments: {(left, right): adjust256}."""
    f = TTFont(font_path)
    upem = f["head"].unitsPerEm
    cmap = f.getBestCmap()
    name2code = {}
    for code in range(FIRST, LAST + 1):
        if code in cmap:
            name2code.setdefault(cmap[code], code)
    pairs = {}
    if "GPOS" not in f:
        return pairs
    for lookup in f["GPOS"].table.LookupList.Lookup:
        if lookup.LookupType not in (2, 9):
            continue
        for st in lookup.SubTable:
            if lookup.LookupType == 9:
                # Extension positioning: unwrap the real PairPos.
                st = st.ExtSubTable
            if st.Format == 1:
                for gi, glyph in enumerate(st.Coverage.glyphs):
                    if glyph not in name2code:
                        continue
                    for rec in st.PairSet[gi].PairValueRecord:
                        if rec.SecondGlyph not in name2code:
                            continue
                        if rec.Value1 is None:
                            continue
                        adj = round(rec.Value1.XAdvance / upem * 256)
                        if abs(adj) >= 8:
                            pairs[(name2code[glyph],
                                   name2code[rec.SecondGlyph])] = adj
            elif st.Format == 2:
                class1 = st.ClassDef1.classDefs
                class2 = st.ClassDef2.classDefs
                for g1, c1 in name2code.items():
                    cls1 = class1.get(g1, 0)
                    if cls1 >= len(st.Class1Record):
                        continue
                    row = st.Class1Record[cls1].Class2Record
                    for g2, c2 in name2code.items():
                        cls2 = class2.get(g2, 0)
                        if cls2 >= len(row):
                            continue
                        val = row[cls2].Value1
                        if val is None:
                            continue
                        adj = round(val.XAdvance / upem * 256)
                        if abs(adj) >= 8:
                            pairs[(c1, c2)] = adj
    return pairs


def main():
    sdf_bytes = bytearray()
    metrics = []
    for name, rel in FACES:
        path = os.path.join(ROOT, rel)
        if not os.path.exists(path):
            sys.exit(f"missing font: {rel}")
        for code in range(FIRST, LAST + 1):
            nibbles = glyph_sdf(path, chr(code))
            for i in range(0, len(nibbles), 2):
                sdf_bytes.append((nibbles[i] << 4) | nibbles[i + 1])
        metrics.extend(face_metrics(path))
        print(f"face {name}: done")
    kern = kern_pairs(os.path.join(ROOT, FACES[0][1]))
    kern_list = sorted((l, r, a) for (l, r), a in kern.items())
    print(f"sdf bytes {len(sdf_bytes)}, metrics {len(metrics)}, "
          f"kern pairs {len(kern_list)}")
    encoded = b85encode(bytes(sdf_bytes))

    out = []
    out.append("// font.xp -- GENERATED by tools/gen_font.py, do not edit.")
    out.append("// SDF glyph atlas + proportional metrics: Inter Regular/")
    out.append("// Medium/SemiBold (UI) + DejaVu Sans Mono (code), ASCII")
    out.append("// 32..126. Inter is SIL OFL 1.1, DejaVu freely")
    out.append("// redistributable; licences in assets/fonts/. Geometry:")
    out.append("// 16px line box, baseline 12.8, glyph cell 20x24 logical")
    out.append("// px with pen at +2.5 and cell top 5 above the line top;")
    out.append("// SDF texels are 2 per logical px (40x48 per glyph).")
    out.append("// advances/bearings/kerning in 1/256 em. SDF texel =")
    out.append("// signed distance clamped to [-1.5,1.5] logical px, 4-bit")
    out.append("// (5 steps per logical px),")
    out.append("// 7.5 = glyph edge. Non-ASCII text uses the shaped shell")
    out.append("// path (FUSION_DL_TEXT), not this atlas.")
    out.append("")
    out.append("atom FUSION_FONT_W: int = 9")
    out.append("atom FUSION_FONT_H: int = 16")
    out.append("atom FUSION_FONT_CELL_W: int = 20")
    out.append("atom FUSION_FONT_CELL_H: int = 24")
    out.append("atom FUSION_FONT_TEX_W: int = 40")
    out.append("atom FUSION_FONT_TEX_H: int = 48")
    out.append("atom FUSION_FONT_FACES: int = 4")
    out.append("atom FUSION_FACE_REGULAR: int = 0")
    out.append("atom FUSION_FACE_MEDIUM: int = 1")
    out.append("atom FUSION_FACE_SEMIBOLD: int = 2")
    out.append("atom FUSION_FACE_MONO: int = 3")
    out.append(f"atom FUSION_FONT_SDF_BYTES: int = {len(sdf_bytes)}")
    out.append(f"atom FUSION_FONT_KERN_PAIRS: int = {len(kern_list)}")
    out.append("")
    out.append("// Face for a node: mono family wins; otherwise weight")
    out.append("// 400/500/600+ picks Regular/Medium/SemiBold (real")
    out.append("// masters, no double-strike fake bold).")
    out.append("pulse fusion_font_face(family: int, weight: int) -> int {")
    out.append("    if family == 1 { return FUSION_FACE_MONO }")
    out.append("    if weight >= 600 { return FUSION_FACE_SEMIBOLD }")
    out.append("    if weight >= 500 { return FUSION_FACE_MEDIUM }")
    out.append("    return FUSION_FACE_REGULAR")
    out.append("}")
    out.append("")
    out.append("// Advance in 1/256 em for an ASCII code on a face.")
    out.append("// Out-of-range codes measure as '?' (63).")
    out.append("pulse fusion_font_advance(table: ref Vec<int>, face: int, code: int) -> int {")
    out.append("    shadow c = code")
    out.append("    if c < 32 { c = 63 }")
    out.append("    if c > 126 { c = 63 }")
    out.append("    shadow f = face")
    out.append("    if f < 0 { f = 0 }")
    out.append("    if f >= FUSION_FONT_FACES { f = 0 }")
    out.append("    atom idx = FUSION_FONT_SDF_BYTES + (f * 95 + c - 32) * 2")
    out.append("    if idx >= table.len() { return 128 }")
    out.append("    return table[idx]")
    out.append("}")
    out.append("")
    out.append("// Left side bearing in 1/256 em (ink offset from pen).")
    out.append("pulse fusion_font_bearing(table: ref Vec<int>, face: int, code: int) -> int {")
    out.append("    shadow c = code")
    out.append("    if c < 32 { c = 63 }")
    out.append("    if c > 126 { c = 63 }")
    out.append("    shadow f = face")
    out.append("    if f < 0 { f = 0 }")
    out.append("    if f >= FUSION_FONT_FACES { f = 0 }")
    out.append("    atom idx = FUSION_FONT_SDF_BYTES + (f * 95 + c - 32) * 2 + 1")
    out.append("    if idx >= table.len() { return 0 }")
    out.append("    return table[idx]")
    out.append("}")
    out.append("")
    out.append("// Kerning adjustment in 1/256 em between two ASCII codes")
    out.append("// (Inter GPOS PairPos; 0 for mono / unknown pairs).")
    out.append("pulse fusion_font_kern(table: ref Vec<int>, face: int, left: int, right: int) -> int {")
    out.append("    if face == FUSION_FACE_MONO { return 0 }")
    out.append("    atom base = FUSION_FONT_SDF_BYTES + FUSION_FONT_FACES * 95 * 2")
    out.append("    atom want = left * 128 + right")
    out.append("    shadow lo = 0")
    out.append("    shadow hi = FUSION_FONT_KERN_PAIRS - 1")
    out.append("    while lo <= hi {")
    out.append("        atom mid = (lo + hi) / 2")
    out.append("        atom idx = base + mid * 3")
    out.append("        if idx + 2 >= table.len() { return 0 }")
    out.append("        atom key = table[idx] * 128 + table[idx + 1]")
    out.append("        if key == want { return table[idx + 2] }")
    out.append("        if key < want { lo = mid + 1 } else { hi = mid - 1 }")
    out.append("    }")
    out.append("    return 0")
    out.append("}")
    out.append("")
    out.append("// SDF texel 0..15 at texel (tx 0..39, ty 0..47) for a")
    out.append("// glyph; 7.5 is the glyph edge, higher is inside.")
    out.append("pulse fusion_font_sdf(table: ref Vec<int>, face: int, code: int, tx: int, ty: int) -> int {")
    out.append("    shadow c = code")
    out.append("    if c < 32 { c = 63 }")
    out.append("    if c > 126 { c = 63 }")
    out.append("    shadow f = face")
    out.append("    if f < 0 { f = 0 }")
    out.append("    if f >= FUSION_FONT_FACES { f = 0 }")
    out.append("    if tx < 0 { return 0 }")
    out.append("    if tx >= FUSION_FONT_TEX_W { return 0 }")
    out.append("    if ty < 0 { return 0 }")
    out.append("    if ty >= FUSION_FONT_TEX_H { return 0 }")
    out.append("    atom nib = ((f * 95 + c - 32) * FUSION_FONT_TEX_H + ty) * FUSION_FONT_TEX_W + tx")
    out.append("    atom idx = nib / 2")
    out.append("    if idx >= table.len() { return 0 }")
    out.append("    if nib % 2 == 0 { return table[idx] / 16 }")
    out.append("    return table[idx] % 16")
    out.append("}")
    out.append("")
    out.append("// Base85 digit value: alphabet is printable ASCII from")
    out.append("// '!' excluding quote/backslash, first 85 chars, so the")
    out.append("// digit is arithmetic (no table scan at startup).")
    out.append("pulse fusion_font_b85_digit(c: int) -> int {")
    out.append("    if c == 33 { return 0 }")
    out.append("    if c <= 91 { return c - 34 }")
    out.append("    return c - 35")
    out.append("}")
    out.append("")
    out.append("// Flat table: packed SDF bytes, then advance/bearing")
    out.append("// pairs, then kern triples (see tools/gen_font.py).")
    out.append("pulse fusion_font_build() -> Vec<int> {")
    out.append("    shadow t: Vec<int> = spawn Vec<int> { }")
    out.append('    shadow data = ""')
    for i in range(0, len(encoded), 1000):
        out.append(f'    data += "{encoded[i:i + 1000]}"')
    out.append("    shadow i = 0")
    out.append("    while t.len() < FUSION_FONT_SDF_BYTES {")
    out.append("        shadow v = 0")
    out.append("        shadow k = 0")
    out.append("        while k < 5 {")
    out.append("            v = v * 85 + fusion_font_b85_digit(cast(data.byte_at(i + k), int))")
    out.append("            k += 1")
    out.append("        }")
    out.append("        shadow shift = 24")
    out.append("        while shift >= 0 {")
    out.append("            if t.len() < FUSION_FONT_SDF_BYTES {")
    out.append("                t.push((v >> shift) & 255)")
    out.append("            }")
    out.append("            shift = shift - 8")
    out.append("        }")
    out.append("        i = i + 5")
    out.append("    }")
    for adv, lsb in metrics:
        out.append(f"    t.push({adv})")
        out.append(f"    t.push({lsb})")
    for left, right, adj in kern_list:
        out.append(f"    t.push({left})")
        out.append(f"    t.push({right})")
        out.append(f"    t.push({adj})")
    out.append("    return t")
    out.append("}")
    dest = os.path.join(ROOT, "src/aeoncorex/fusion/font/font.xp")
    with open(dest, "w") as fh:
        fh.write("\n".join(out) + "\n")
    print(f"wrote {dest} ({os.path.getsize(dest)} bytes)")


if __name__ == "__main__":
    main()
