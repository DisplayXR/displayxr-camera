#!/usr/bin/env python3
"""Build the UI's static Inter fonts from the vendored variable font.

Input : third_party/inter/InterVariable.ttf (Inter 4.1, SIL OFL 1.1)
Output: third_party/inter/ui/Inter-<wght>-<opsz>.ttf

Each output is one (weight, optical size) instance, subset to the characters
the UI can show, with two OpenType features baked in so that a plain TrueType
rasterizer (stb_truetype, which reads no GSUB and only the legacy 'kern'
table) renders it the way a browser renders `font-feature-settings: 'tnum'`:

  * tnum is frozen: the cmap maps every character straight to its tabular
    glyph, so figures never jitter as values change; the proportional
    originals stay reachable at private-use code points (see pua_for), for
    text a browser would shape without 'tnum' (inside <button>);
  * GPOS pair kerning (the 'kern' feature) is flattened into a private
    'dxKp' table for every pair of base glyphs, with a 'dxKb' table linking
    each accented letter to its base (see the comment in build()).

GSUB, GPOS and GDEF are then dropped. Optical size follows CSS
`font-optical-sizing: auto` (opsz = font size in px, clamped to 14..32), so
each UI text size gets the cut a browser would pick.

Needs fontTools (pip install fonttools). Run from anywhere:
  python3 tools/ui/build_fonts.py
"""
import os
import struct
import sys
import unicodedata

from fontTools.ttLib import TTFont, newTable
from fontTools.ttLib.tables._k_e_r_n import KernTable_format_0
from fontTools.varLib import instancer
from fontTools import subset

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(REPO, "third_party", "inter", "InterVariable.ttf")
OUT = os.path.join(REPO, "third_party", "inter", "ui")

# (weight, opsz) pairs the UI uses: docs/UI.md sizes 11..17 px at weights
# 400..700. Sizes <= 14 share the opsz-14 cut.
INSTANCES = [
    (400, 14), (500, 14), (600, 14), (700, 14),
    (500, 15), (600, 15), (700, 15),
    (600, 17),
]

UNICODES = (
    list(range(0x20, 0x7F))
    + list(range(0xA0, 0x100))
    + list(range(0x100, 0x250))    # Latin Extended-A and -B
    + list(range(0x370, 0x400))    # Greek and Coptic
    + list(range(0x400, 0x530))    # Cyrillic + Supplement
    + list(range(0x1E00, 0x1F00))  # Latin Extended Additional (Vietnamese)
    + [0x2212, 0x221E, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D,
       0x2026, 0x2022, 0x2009, 0x202F, 0x2190, 0x2192]
)


# Letters with no canonical decomposition that still kern like a base letter.
EXTRA_BASE = {0x0141: 0x4C, 0x0142: 0x6C, 0x0110: 0x44, 0x0111: 0x64, 0x00D8: 0x4F, 0x00F8: 0x6F,
              0x0126: 0x48, 0x0127: 0x68, 0x0166: 0x54, 0x0167: 0x74, 0x0131: 0x69}


def base_of(cp):
    """The letter `cp` is built on (canonical decomposition, recursively)."""
    seen = 0
    while seen < 4:
        seen += 1
        if cp in EXTRA_BASE:
            return EXTRA_BASE[cp]
        d = unicodedata.decomposition(chr(cp))
        if not d or d.startswith("<"):
            return cp
        cp = int(d.split()[0], 16)
    return cp


def lookups_for_feature(table, tag):
    idx = set()
    for fr in table.FeatureList.FeatureRecord:
        if fr.FeatureTag == tag:
            idx.update(fr.Feature.LookupListIndex)
    return [table.LookupList.Lookup[i] for i in sorted(idx)]


def unwrap(lookup):
    for st in lookup.SubTable:
        if lookup.LookupType in (7, 9):  # extension
            yield st.ExtSubTable
        else:
            yield st


def pua_for(cp):
    """Private-use code point that keeps a character's proportional glyph
    once its default (cmap) mapping is the tabular one: U+E000+cp for Latin,
    U+F000+(cp-0x2000) for the 0x2000 block. The UI shapes text that a
    browser would render without 'tnum' (button labels) through these."""
    if cp < 0x1000:
        return 0xE000 + cp
    if 0x2000 <= cp < 0x2F00:
        return 0xF000 + (cp - 0x2000)
    return None


def freeze_tnum(font):
    if "GSUB" not in font:
        return 0
    gsub = font["GSUB"].table
    mapping = {}
    for lk in lookups_for_feature(gsub, "tnum"):
        for st in unwrap(lk):
            if hasattr(st, "mapping"):
                for k, v in st.mapping.items():
                    mapping.setdefault(k, v)
    n = 0
    for t in font["cmap"].tables:
        for cp, g in list(t.cmap.items()):
            if g in mapping:
                t.cmap[cp] = mapping[g]
                pua = pua_for(cp)
                if pua is not None:
                    t.cmap[pua] = g  # the proportional original
                n += 1
    return n


def class_of(classdef, glyph):
    if classdef is None:
        return 0
    return classdef.classDefs.get(glyph, 0)


def flatten_kerning(font, glyphs):
    gpos = font["GPOS"].table
    total = {}
    gset = set(glyphs)
    for lk in lookups_for_feature(gpos, "kern"):
        seen = set()  # first matching subtable wins within one lookup
        for st in unwrap(lk):
            if getattr(st, "Format", None) == 1 and hasattr(st, "PairSet"):
                cov = st.Coverage.glyphs
                for i, g1 in enumerate(cov):
                    if g1 not in gset:
                        continue
                    for rec in st.PairSet[i].PairValueRecord:
                        g2 = rec.SecondGlyph
                        if g2 not in gset or (g1, g2) in seen:
                            continue
                        seen.add((g1, g2))
                        v = getattr(rec.Value1, "XAdvance", 0) if rec.Value1 else 0
                        if v:
                            total[(g1, g2)] = total.get((g1, g2), 0) + v
            elif getattr(st, "Format", None) == 2 and hasattr(st, "Class1Record"):
                cov = set(st.Coverage.glyphs)
                for g1 in glyphs:
                    if g1 not in cov:
                        continue
                    c1 = class_of(st.ClassDef1, g1)
                    row = st.Class1Record[c1].Class2Record
                    for g2 in glyphs:
                        if (g1, g2) in seen:
                            continue
                        c2 = class_of(st.ClassDef2, g2)
                        seen.add((g1, g2))
                        vr = row[c2].Value1
                        v = getattr(vr, "XAdvance", 0) if vr else 0
                        if v:
                            total[(g1, g2)] = total.get((g1, g2), 0) + v
    return {k: v for k, v in total.items() if v}


def build(wght, opsz):
    font = TTFont(SRC)
    font = instancer.instantiateVariableFont(font, {"wght": wght, "opsz": opsz})
    opts = subset.Options()
    opts.layout_features = ["kern", "tnum"]
    opts.name_IDs = ["*"]
    opts.notdef_outline = True
    opts.hinting = False
    opts.glyph_names = True
    sub = subset.Subsetter(opts)
    sub.populate(unicodes=UNICODES)
    sub.subset(font)

    frozen = freeze_tnum(font)
    cmap = font.getBestCmap()

    # Kerning. Accented letters kern like their base letter (Inter's own
    # kerning classes group them that way), so pairs are flattened only among
    # base glyphs and every other glyph carries a pointer to its base. This
    # keeps the table small enough to include Latin Extended, Greek and
    # Cyrillic without dropping a single pair a browser would apply.
    base_cp = {}
    for cp in cmap:
        b_ = base_of(cp)
        if b_ != cp and b_ in cmap and cmap[b_] != cmap[cp]:
            base_cp[cp] = b_
    base_names = sorted({cmap[cp] for cp in cmap if cp not in base_cp})
    pairs = flatten_kerning(font, base_names)
    base_glyph = {cmap[cp]: cmap[b_] for cp, b_ in base_cp.items()}

    for tag in ("GSUB", "GPOS", "GDEF", "kern"):
        if tag in font:
            del font[tag]

    # Re-subset to the glyphs the cmap now reaches (drops the unused
    # proportional figures the frozen cmap no longer points at).
    sub2 = subset.Subsetter(opts)
    sub2.populate(unicodes=sorted(cmap.keys()))
    sub2.subset(font)

    # Private tables, read by src/ui/text.cpp (glyph ids after the subset):
    #   'dxKp': uint32 count, then count x (uint16 left, uint16 right, int16
    #           value in font units), sorted by (left, right)
    #   'dxKb': uint32 count, then count x (uint16 glyph, uint16 base glyph),
    #           sorted by glyph
    gid = font.getGlyphID
    names = set(font.getGlyphOrder())
    kp = sorted((gid(l), gid(r), v) for (l, r), v in pairs.items() if l in names and r in names)
    kb = sorted((gid(g), gid(b_)) for g, b_ in base_glyph.items() if g in names and b_ in names)
    t = newTable("dxKp")
    t.data = struct.pack(">I", len(kp)) + b"".join(struct.pack(">HHh", l, r, v) for l, r, v in kp)
    font["dxKp"] = t
    t = newTable("dxKb")
    t.data = struct.pack(">I", len(kb)) + b"".join(struct.pack(">HH", g, b_) for g, b_ in kb)
    font["dxKb"] = t

    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, f"Inter-{wght}-{opsz}.ttf")
    font.save(path)
    hhea = font["hhea"]
    print(f"{os.path.relpath(path, REPO)}: {os.path.getsize(path)} B, "
          f"{len(font.getGlyphOrder())} glyphs, {frozen} cmap->tnum, "
          f"{len(kp)} kern pairs + {len(kb)} base links, upm {font['head'].unitsPerEm}, "
          f"hhea {hhea.ascent}/{hhea.descent}/{hhea.lineGap}")


def main():
    for w, o in INSTANCES:
        build(w, o)
    return 0


if __name__ == "__main__":
    sys.exit(main())
