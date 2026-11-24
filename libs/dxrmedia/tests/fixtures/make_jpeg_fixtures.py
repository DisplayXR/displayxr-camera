#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Regenerates the JPEG fixtures used by stills_test (needs Pillow; not run by ctest).

prog_rst_com_{l,r}.jpg: 96x64 progressive JPEGs with restart markers (DRI + RSTn in
every scan) and two COM segments whose payload contains FF D9: one between the first
and second scan, one just before EOI. A writer/reader that looks for EOI by searching
for the byte pair FF D9 cuts these files short; one that walks markers does not.
"""
import io, math, os, sys
from PIL import Image

def make(phase):
    w, h = 96, 64
    im = Image.new("RGB", (w, h))
    im.putdata([(int(128 + 60 * math.sin((x + phase) * 0.2 + y * 0.1)),
                 int(128 + 60 * math.sin((x + phase) * 0.13 - y * 0.07)),
                 ((x + phase) * 3 + y * 2) % 256) for y in range(h) for x in range(w)])
    b = io.BytesIO()
    im.save(b, "JPEG", quality=90, progressive=True, restart_marker_blocks=4)
    d = b.getvalue()
    com = b"\xff\xfe" + (2 + 8).to_bytes(2, "big") + b"x\xff\xd9y\xff\xd9z!"
    second_sos = d.index(b"\xff\xda", d.index(b"\xff\xda") + 2)
    d = d[:second_sos] + com + d[second_sos:]
    assert d.endswith(b"\xff\xd9")
    return d[:-2] + com + b"\xff\xd9"

out = os.path.dirname(os.path.abspath(__file__))
for name, phase in (("prog_rst_com_l.jpg", 0), ("prog_rst_com_r.jpg", 5)):
    data = make(phase)
    Image.open(io.BytesIO(data)).load()  # Pillow still decodes it
    open(os.path.join(out, name), "wb").write(data)
    print(name, len(data))
