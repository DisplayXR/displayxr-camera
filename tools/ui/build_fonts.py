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
  * GPOS pair kerning (the 'kern' feature) is flattened into a format-0
    'kern' table for every pair of glyphs in the subset.

GSUB and GPOS are then dropped. Optical size follows CSS
`font-optical-sizing: auto` (opsz = font size in px, clamped to 14..32), so
each UI text size gets the cut a browser would pick.

Needs fontTools (pip install fonttools). Run from anywhere:
  python3 tools/ui/build_fonts.py
"""
import os
import sys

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
    + [0x2212, 0x221E, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D,
       0x2026, 0x2022, 0x2009, 0x202F, 0x2190, 0x2192]
)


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
    cmap_glyphs = sorted(set(font.getBestCmap().values()))
    pairs = flatten_kerning(font, cmap_glyphs)

    kern = newTable("kern")
    kern.version = 0
    st = KernTable_format_0()
    st.version = 0
    st.coverage = 1
    st.format = 0
    st.kernTable = pairs
    kern.kernTables = [st]
    if len(pairs) > 10920:
        raise SystemExit(f"too many kern pairs for one subtable: {len(pairs)}")
    font["kern"] = kern
    for tag in ("GSUB", "GPOS", "GDEF"):
        if tag in font:
            del font[tag]

    # Re-subset to the glyphs the cmap now reaches (drops the unused
    # proportional figures the frozen cmap no longer points at).
    sub2 = subset.Subsetter(opts)
    sub2.populate(unicodes=sorted(font.getBestCmap().keys()))
    sub2.subset(font)

    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, f"Inter-{wght}-{opsz}.ttf")
    font.save(path)
    hhea = font["hhea"]
    print(f"{os.path.relpath(path, REPO)}: {os.path.getsize(path)} B, "
          f"{len(font.getGlyphOrder())} glyphs, {frozen} cmap->tnum, "
          f"{len(pairs)} kern pairs, upm {font['head'].unitsPerEm}, "
          f"hhea {hhea.ascent}/{hhea.descent}/{hhea.lineGap}")


def main():
    for w, o in INSTANCES:
        build(w, o)
    return 0


if __name__ == "__main__":
    sys.exit(main())
