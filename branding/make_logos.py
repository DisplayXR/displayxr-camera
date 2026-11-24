#!/usr/bin/env python3
"""DisplayXR app-family logos: Media Player + Camera, three candidate directions.

Same technique as displayxr-demo-mediaplayer/scripts/make_pro_logo.py: every icon is a
stack of at most three layers drawn supersampled with PIL, back to front, and the 3D icon
(side-by-side, left|right) shifts each layer horizontally by its own disparity, so the
icon has real per-layer depth on a 3D display.

    layer      depth                     disparity (px at 512)
    backdrop   behind the screen plane   -3
    frame      on the screen plane        0
    glyph      in front of the screen    +6

Positive disparity = in front (crossed: the left view shifts right, the right view left).

Usage
    python make_logos.py candidates [--out DIR]      # all directions x apps + contact sheets
    python make_logos.py export A player [--out DIR] # full asset set for one chosen logo

Needs Pillow >= 10 and numpy.
"""
import argparse
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = Path(__file__).resolve().parent
SS = 4          # supersampling factor
N = 512         # output size of one view

# --------------------------------------------------------------------------------------
# Palette
# --------------------------------------------------------------------------------------
NAVY_TOP, NAVY_BOT, NAVY_GLOW = (24, 30, 46), (8, 10, 18), (18, 24, 44)   # Pro's backdrop
INK = (236, 240, 248)            # Pro's frame white
GLASS = (14, 17, 28)             # dark glass (card, lens interior)

APPS = {
    # accent gradient (light end, deep end); Pro is cyan (64,214,255) -> violet (150,92,255)
    "player": {"name": "Media Player", "glyph": "play",
               "accent": ((255, 138, 92), (238, 54, 112))},     # coral -> rose
    "camera": {"name": "Camera", "glyph": "lens",
               "accent": ((255, 214, 92), (255, 136, 32))},     # gold -> amber
}

DIRECTIONS = {
    "A": {"title": "A  Viewfinder",
          "blurb": "Pro's navy tile + white viewfinder corners; the glyph floats in front in the app accent."},
    "B": {"title": "B  Floating screen",
          "blurb": "Accent-coloured tile; a dark glass screen sits on the plane; a white glyph breaks out of it."},
    "C": {"title": "C  Stereo echo",
          "blurb": "Graphite tile; the glyph and its own echo, one on the plane and one in front, offset like a stereo pair."},
}

# disparity in OUTPUT pixels at N=512 (positive = in front of the screen)
DISPARITY = {"backdrop": -3.0, "frame": 0.0, "glyph": 6.0}


# --------------------------------------------------------------------------------------
# Geometry helpers. Every layer is drawn on a canvas of `C` px whose central `T` px square
# is the visible tile (T == C for the 512 icon; C = 1.5 T for an Android adaptive layer,
# whose 108 dp canvas shows only the central 72 dp).
# --------------------------------------------------------------------------------------
class Ctx:
    def __init__(self, tile_px, canvas_scale=1.0):
        self.T = tile_px
        self.C = int(round(tile_px * canvas_scale))
        self.o = (self.C - self.T) / 2.0

    def p(self, u):                 # unit tile coordinate -> canvas px
        return self.o + u * self.T

    def s(self, u):                 # unit length -> px
        return u * self.T

    def blank(self):
        return Image.new("RGBA", (self.C, self.C), (0, 0, 0, 0))

    def mask(self):
        return Image.new("L", (self.C, self.C), 0)

    def unit_grid(self):
        idx = (np.arange(self.C) + 0.5 - self.o) / self.T
        return np.meshgrid(idx, idx)     # X, Y in tile units


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(len(a)))


def gradient_fill(ctx, c0, c1, angle_deg=45.0, span=(0.25, 0.75)):
    """Linear gradient across the tile (unit coords), c0 at span[0] -> c1 at span[1]."""
    X, Y = ctx.unit_grid()
    a = math.radians(angle_deg)
    t = (X * math.cos(a) + Y * math.sin(a)) / (math.cos(a) + math.sin(a))
    t = np.clip((t - span[0]) / (span[1] - span[0]), 0, 1)[..., None]
    rgb = np.array(c0, float) * (1 - t) + np.array(c1, float) * t
    a8 = np.full(t.shape, 255.0)
    return Image.fromarray(np.concatenate([rgb, a8], -1).astype(np.uint8))


def solid(ctx, c):
    return Image.new("RGBA", (ctx.C, ctx.C), tuple(c) + (255,))


def paint(ctx, fill_img, mask):
    out = ctx.blank()
    out.paste(fill_img, (0, 0), mask)
    return out


def shadow_of(ctx, mask, strength=0.5, blur=0.018, dy=0.012, colour=(0, 0, 0)):
    sh = Image.new("RGBA", (ctx.C, ctx.C), colour + (0,))
    sh.putalpha(mask.point(lambda v: int(v * strength)))
    sh = sh.filter(ImageFilter.GaussianBlur(ctx.s(blur)))
    out = ctx.blank()
    out.alpha_composite(sh, (0, int(ctx.s(dy))))
    return out


def glow_of(ctx, mask, colour, strength=0.4, blur=0.03):
    g = Image.new("RGBA", (ctx.C, ctx.C), colour + (0,))
    g.putalpha(mask.filter(ImageFilter.GaussianBlur(ctx.s(blur))).point(lambda v: int(v * strength)))
    return g


# --------------------------------------------------------------------------------------
# Glyph masks (unit coords; cx, cy = optical centre)
# --------------------------------------------------------------------------------------
def play_mask(ctx, cx=0.525, cy=0.5, h=0.40, round_=0.035, grow=0.0):
    """Rounded play triangle. `grow` dilates it (unit length) for knock-out gaps."""
    w = h * math.sqrt(3) / 2
    pts = [(cx - w / 2, cy - h / 2), (cx - w / 2, cy + h / 2), (cx + w / 2, cy)]
    gx, gy = sum(p[0] for p in pts) / 3, sum(p[1] for p in pts) / 3
    k = 1.0 - 0.14 * (round_ / 0.035) * (h / 0.42)
    inner = [(ctx.p(gx + (x - gx) * k), ctx.p(gy + (y - gy) * k)) for x, y in pts]
    rr = ctx.s(round_ + grow)
    m = ctx.mask()
    d = ImageDraw.Draw(m)
    d.polygon(inner, fill=255)
    d.line(inner + [inner[0]], fill=255, width=int(rr * 2), joint="curve")
    for x, y in inner:
        d.ellipse([x - rr, y - rr, x + rr, y + rr], fill=255)
    return m


def disc_mask(ctx, cx, cy, r):
    m = ctx.mask()
    ImageDraw.Draw(m).ellipse([ctx.p(cx - r), ctx.p(cy - r), ctx.p(cx + r), ctx.p(cy + r)], fill=255)
    return m


def ring_mask(ctx, cx, cy, r_out, r_in):
    m = disc_mask(ctx, cx, cy, r_out)
    ImageDraw.Draw(m).ellipse([ctx.p(cx - r_in), ctx.p(cy - r_in), ctx.p(cx + r_in), ctx.p(cy + r_in)], fill=0)
    return m


def sub(a, b):
    return Image.fromarray(np.clip(np.asarray(a, int) - np.asarray(b, int), 0, 255).astype(np.uint8))


def add(a, b):
    return Image.fromarray(np.clip(np.asarray(a, int) + np.asarray(b, int), 0, 255).astype(np.uint8))


def scale_mask(m, k):
    return m.point(lambda v: int(v * k))


# --------------------------------------------------------------------------------------
# Shared glyph drawings
# --------------------------------------------------------------------------------------
def arc_mask(ctx, cx, cy, r, width, a0, a1):
    """Thick arc with round caps (PIL angles: degrees clockwise from 3 o'clock)."""
    m = ctx.mask()
    d = ImageDraw.Draw(m)
    box = [ctx.p(cx - r), ctx.p(cy - r), ctx.p(cx + r), ctx.p(cy + r)]
    w = ctx.s(width)
    d.arc(box, a0, a1, fill=255, width=int(w))
    rr = ctx.s(r) - w / 2
    for a in (a0, a1):
        x = ctx.p(cx) + rr * math.cos(math.radians(a))
        y = ctx.p(cy) + rr * math.sin(math.radians(a))
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=255)
    return m


def lens_glyph(ctx, cx, cy, ring_fill, r=0.205, pupil_fill=None, hole=0.60):
    """A bold lens: thick barrel ring, graded dark glass, an optional concentric front
    element, and a curved reflection on the glass (a catch-light arc, never a dot: a dot
    turns the lens into an eye)."""
    out = ctx.blank()
    r_in = r * hole
    glass = disc_mask(ctx, cx, cy, r_in)
    gl = gradient_fill(ctx, (46, 56, 86), GLASS, 45, (cx - r_in * 0.8, cx + r_in * 0.6))
    out.alpha_composite(paint(ctx, gl, glass))
    if pupil_fill is not None:
        out.alpha_composite(paint(ctx, pupil_fill, disc_mask(ctx, cx, cy, r_in * 0.46)))
    out.alpha_composite(paint(ctx, ring_fill, ring_mask(ctx, cx, cy, r, r_in)))
    hl = arc_mask(ctx, cx, cy, r_in * 0.80, r_in * 0.20, 200, 255)
    out.alpha_composite(paint(ctx, solid(ctx, (255, 255, 255)), scale_mask(hl, 0.92)))
    # themed-icon (monochrome) silhouette: the barrel + the catch-light, not a solid disc
    ctx.mono = add(ring_mask(ctx, cx, cy, r, r_in), hl)
    return out, disc_mask(ctx, cx, cy, r)


# --------------------------------------------------------------------------------------
# Direction A — Viewfinder (closest kin to Pro)
# --------------------------------------------------------------------------------------
def a_backdrop(ctx, app):
    X, Y = ctx.unit_grid()
    t = np.clip(Y, 0, 1)[..., None]
    base = np.array(NAVY_TOP, float) * (1 - t) + np.array(NAVY_BOT, float) * t
    d = np.hypot(X - 0.5, Y - 0.44) / 0.75
    glow = (np.clip(1 - d, 0, 1) ** 2)[..., None]
    # a faint wash of the app accent in the glow so siblings differ even at a glance
    acc = np.array(APPS[app]["accent"][1], float)
    tint = np.array(NAVY_GLOW, float) * 0.75 + acc * 0.10
    rgb = np.clip(base + glow * tint, 0, 255)
    return Image.fromarray(np.concatenate([rgb, np.full(t.shape, 255.0)], -1).astype(np.uint8))


def a_frame(ctx, app):
    """Viewfinder corner brackets, thick enough to survive 48 px."""
    m = ctx.mask()
    d = ImageDraw.Draw(m)
    mg, L, t = 0.19, 0.13, 0.046
    w = int(ctx.s(t))
    r = w / 2
    for (cx, sx) in ((mg, 1), (1 - mg, -1)):
        for (cy, sy) in ((mg, 1), (1 - mg, -1)):
            pts = [(ctx.p(cx), ctx.p(cy + sy * L)), (ctx.p(cx), ctx.p(cy)), (ctx.p(cx + sx * L), ctx.p(cy))]
            d.line(pts, fill=255, width=w, joint="curve")
            for x, y in pts:
                d.ellipse([x - r, y - r, x + r, y + r], fill=255)
    return paint(ctx, solid(ctx, INK), m), m


def a_glyph(ctx, app):
    c0, c1 = APPS[app]["accent"]
    grad = gradient_fill(ctx, c0, c1, 45, (0.30, 0.72))
    out = ctx.blank()
    if APPS[app]["glyph"] == "play":
        m = play_mask(ctx, 0.53, 0.5, 0.40)
        out.alpha_composite(glow_of(ctx, m, c1, 0.45))
        out.alpha_composite(shadow_of(ctx, m, 0.55))
        out.alpha_composite(paint(ctx, grad, m))
        return out, m
    img, m = lens_glyph(ctx, 0.5, 0.5, grad, r=0.205)
    out.alpha_composite(glow_of(ctx, m, c1, 0.45))
    out.alpha_composite(shadow_of(ctx, m, 0.55))
    out.alpha_composite(img)
    return out, m


# --------------------------------------------------------------------------------------
# Direction B — Floating screen
# --------------------------------------------------------------------------------------
CARD = (0.16, 0.27, 0.68, 0.62, 0.055)   # x0, y0, x1, y1, corner radius: up-left of centre,
B_GLYPH_C = (0.575, 0.545)                # so the glyph breaks out over its lower-right edge


def b_backdrop(ctx, app):
    c0, c1 = APPS[app]["accent"]
    img = gradient_fill(ctx, c0, c1, 60, (0.0, 1.0))
    # soft top light, same lighting as A/Pro (light from the top)
    X, Y = ctx.unit_grid()
    hl = (np.clip(1 - np.hypot(X - 0.5, Y - 0.05) / 0.9, 0, 1) ** 2 * 40)[..., None]
    arr = np.asarray(img, float)
    arr[..., :3] = np.clip(arr[..., :3] + hl, 0, 255)
    return Image.fromarray(arr.astype(np.uint8))


def b_frame(ctx, app):
    x0, y0, x1, y1, r = CARD
    m = ctx.mask()
    ImageDraw.Draw(m).rounded_rectangle([ctx.p(x0), ctx.p(y0), ctx.p(x1), ctx.p(y1)], radius=ctx.s(r), fill=255)
    out = ctx.blank()
    out.alpha_composite(shadow_of(ctx, m, 0.35, 0.02, 0.012))
    face = gradient_fill(ctx, (34, 40, 60), GLASS, 90, (0.31, 0.69))
    out.alpha_composite(paint(ctx, face, m))
    # a 1-step lighter rim along the top edge: catches the same top light
    rim = sub(m, m.transform(m.size, Image.AFFINE, (1, 0, 0, 0, 1, -ctx.s(0.008))))
    out.alpha_composite(paint(ctx, solid(ctx, (90, 100, 130)), scale_mask(rim, 0.8)))
    return out, m


def b_glyph(ctx, app):
    c0, c1 = APPS[app]["accent"]
    white = gradient_fill(ctx, (255, 255, 255), (232, 236, 246), 90, (0.3, 0.7))
    out = ctx.blank()
    if APPS[app]["glyph"] == "play":
        m = play_mask(ctx, B_GLYPH_C[0], B_GLYPH_C[1], 0.44, 0.04)
        out.alpha_composite(shadow_of(ctx, m, 0.6, 0.02, 0.016))
        out.alpha_composite(paint(ctx, white, m))
        return out, m
    img, m = lens_glyph(ctx, B_GLYPH_C[0], B_GLYPH_C[1], white, r=0.205,
                        pupil_fill=gradient_fill(ctx, c0, c1, 45, (0.45, 0.58)))
    out.alpha_composite(shadow_of(ctx, m, 0.6, 0.02, 0.016))
    out.alpha_composite(img)
    return out, m


# --------------------------------------------------------------------------------------
# Direction C — Stereo echo
# --------------------------------------------------------------------------------------
ECHO = (-0.11, -0.085)   # echo offset from the front glyph (unit tile): up-left, so it never
                         # reads as a "skip" bar or a "fast-forward" double triangle
C_CENTRE = (0.475, 0.48)  # pair centre, nudged up-left: the front glyph carries the weight
GRAPHITE_TOP, GRAPHITE_BOT = (44, 46, 56), (16, 17, 22)


def c_backdrop(ctx, app):
    X, Y = ctx.unit_grid()
    t = np.clip(Y, 0, 1)[..., None]
    base = np.array(GRAPHITE_TOP, float) * (1 - t) + np.array(GRAPHITE_BOT, float) * t
    acc = np.array(APPS[app]["accent"][1], float)
    d = np.hypot(X - 0.5, Y - 0.5) / 0.7
    glow = (np.clip(1 - d, 0, 1) ** 2.2)[..., None]
    rgb = np.clip(base + glow * acc * 0.30, 0, 255)
    return Image.fromarray(np.concatenate([rgb, np.full(t.shape, 255.0)], -1).astype(np.uint8))


def _c_shapes(ctx, app, k, grow=0.0, solid_=False):
    """k = -0.5 for the echo, +0.5 for the front glyph (positions split the offset)."""
    dx, dy = -ECHO[0] * k, -ECHO[1] * k
    if APPS[app]["glyph"] == "play":
        return play_mask(ctx, C_CENTRE[0] + 0.035 + dx, C_CENTRE[1] + dy, 0.40, 0.035, grow)
    r = 0.195 + grow
    if solid_:
        return disc_mask(ctx, C_CENTRE[0] + dx, C_CENTRE[1] + dy, r)
    return ring_mask(ctx, C_CENTRE[0] + dx, C_CENTRE[1] + dy, r, 0.195 * 0.52)


def c_frame(ctx, app):
    """The echo: the same glyph, deep accent, on the screen plane."""
    c0, c1 = APPS[app]["accent"]
    deep = tuple(int(v * 0.62 + 20) for v in c1)
    m = _c_shapes(ctx, app, -0.5)
    return paint(ctx, solid(ctx, deep), m), m


def c_glyph(ctx, app):
    c0, c1 = APPS[app]["accent"]
    grad = gradient_fill(ctx, c0, c1, 45, (0.30, 0.72))
    m = _c_shapes(ctx, app, 0.5)
    lens = APPS[app]["glyph"] == "lens"
    # knock-out gap in the tile colour keeps the overlap crisp at 48 px; for the lens it
    # also fills the barrel with dark glass so the echo never shows through the hole
    gap = _c_shapes(ctx, app, 0.5, grow=0.016, solid_=lens)
    out = ctx.blank()
    out.alpha_composite(shadow_of(ctx, gap, 0.45, 0.02, 0.012))
    out.alpha_composite(paint(ctx, solid(ctx, (22, 23, 30)), gap))
    if lens:
        img, _ = lens_glyph(ctx, C_CENTRE[0] - ECHO[0] / 2, C_CENTRE[1] - ECHO[1] / 2, grad, r=0.195, hole=0.52)
        out.alpha_composite(img)
    else:
        out.alpha_composite(paint(ctx, grad, m))
    if not lens:
        ctx.mono = m
    return out, add(gap, m)


STYLE = {
    "A": (a_backdrop, a_frame, a_glyph, 1.0),     # last: frame weight in the monochrome layer
    "B": (b_backdrop, b_frame, b_glyph, 0.35),
    "C": (c_backdrop, c_frame, c_glyph, 0.45),
}


# --------------------------------------------------------------------------------------
# Rendering
# --------------------------------------------------------------------------------------
class Layers:
    """Draws the three layers once at a given output size / canvas scale."""

    def __init__(self, direction, app, out_px=N, canvas_scale=1.0):
        self.out_px = out_px
        self.ctx = Ctx(out_px * SS, canvas_scale)
        bd, fr, gl, self.mono_frame = STYLE[direction]
        self.backdrop = bd(self.ctx, app)
        self.frame, self.frame_mask = fr(self.ctx, app)
        self.glyph, self.glyph_mask = gl(self.ctx, app)

    def compose(self, eye=0, layers=("backdrop", "frame", "glyph"), opaque=True):
        """eye: 0 mono, -1 left view, +1 right view."""
        C = self.ctx.C
        out = Image.new("RGBA", (C, C), (0, 0, 0, 255 if opaque else 0))
        k = self.out_px / N
        for name in layers:
            img = getattr(self, name)
            shift = int(round(-eye * DISPARITY[name] * k * SS / 2))
            if name == "backdrop":
                if shift:       # full bleed: stretch a hair so the edges stay filled
                    big = img.resize((C + abs(shift) * 2, C), Image.LANCZOS)
                    img = big.crop((abs(shift) - shift, 0, abs(shift) - shift + C, C))
                out.alpha_composite(img)
            else:
                out.alpha_composite(img, (shift, 0))
        size = int(round(C / SS))
        return out.resize((size, size), Image.LANCZOS)

    def monochrome(self):
        glyph = np.asarray(getattr(self.ctx, "mono", self.glyph_mask), float)
        frame = np.asarray(self.frame_mask, float) * self.mono_frame
        # the glyph's full footprint (incl. any knock-out gap) cuts the frame, so the
        # glyph stays a separate shape when both are flattened to one tint
        frame = frame * (1 - np.asarray(self.glyph_mask, float) / 255)
        a = np.maximum(glyph, frame)
        m = Image.fromarray(a.astype(np.uint8))
        out = Image.new("RGBA", m.size, (255, 255, 255, 0))
        out.putalpha(m)
        size = int(round(self.ctx.C / SS))
        return out.resize((size, size), Image.LANCZOS)


def icon_2d(direction, app):
    return Layers(direction, app).compose(0).convert("RGB")


def icon_sbs(direction, app, lay=None):
    lay = lay or Layers(direction, app)
    sbs = Image.new("RGB", (N * 2, N))
    sbs.paste(lay.compose(-1).convert("RGB"), (0, 0))
    sbs.paste(lay.compose(1).convert("RGB"), (N, 0))
    return sbs


def anaglyph(sbs):
    w = sbs.width // 2
    L = np.asarray(sbs.crop((0, 0, w, sbs.height)).convert("L"))
    R = np.asarray(sbs.crop((w, 0, 2 * w, sbs.height)).convert("L"))
    return Image.fromarray(np.stack([L, R, R], -1))


def check_depth(lay):
    """Measure each layer's horizontal offset between the views (glyph must be in front)."""
    res = {}
    for name in ("frame", "glyph"):
        L = np.asarray(lay.compose(-1, (name,), opaque=False).getchannel("A"), float)
        R = np.asarray(lay.compose(1, (name,), opaque=False).getchannel("A"), float)
        xs = np.arange(L.shape[1])
        cl = (L.sum(0) * xs).sum() / max(L.sum(), 1)
        cr = (R.sum(0) * xs).sum() / max(R.sum(), 1)
        res[name] = cl - cr            # >0 crossed = in front
    res["backdrop"] = DISPARITY["backdrop"]
    # glyph inside the central 66 % circle (fraction of glyph coverage outside it)
    X, Y = lay.ctx.unit_grid()
    g = np.asarray(lay.glyph_mask, float)
    outside = np.hypot(X - 0.5, Y - 0.5) > 0.33
    res["outside_safe"] = float(g[outside].sum() / max(g.sum(), 1))
    assert res["glyph"] > res["frame"] >= -0.5 > res["backdrop"], res
    assert max(abs(res[k]) for k in DISPARITY) <= 0.02 * N, res
    assert res["outside_safe"] < 0.005, res   # <= 2 % of width
    return res


# --------------------------------------------------------------------------------------
# Masks + contact sheets
# --------------------------------------------------------------------------------------
def shape_mask(size, shape):
    k = 4
    S = size * k
    if shape == "circle":
        m = Image.new("L", (S, S), 0)
        ImageDraw.Draw(m).ellipse([0, 0, S - 1, S - 1], fill=255)
    elif shape == "squircle":
        u = (np.arange(S) + 0.5) / S * 2 - 1
        X, Y = np.meshgrid(u, u)
        m = Image.fromarray(((np.abs(X) ** 5 + np.abs(Y) ** 5) <= 1).astype(np.uint8) * 255)
    else:
        m = Image.new("L", (S, S), 255)
    return m.resize((size, size), Image.LANCZOS)


def masked(img, size, shape):
    im = img.resize((size, size), Image.LANCZOS).convert("RGBA")
    im.putalpha(shape_mask(size, shape))
    return im


def font(sz):
    for f in ("/System/Library/Fonts/Helvetica.ttc", "/System/Library/Fonts/SFNS.ttf",
              "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(f, sz)
        except OSError:
            pass
    return ImageFont.load_default(sz)


DARK_BG, LIGHT_BG = (18, 18, 20), (240, 241, 244)


def launcher_panel(icons, bg):
    """icons: {app: 512 RGB}. Per app row: 512 squircle | 96 circle, 96 squircle | 48 circle, 48 squircle."""
    W, H = 1060, 1250
    p = Image.new("RGBA", (W, H), bg + (255,))
    d = ImageDraw.Draw(p)
    fg = (230, 230, 235) if bg == DARK_BG else (40, 40, 48)
    y = 30
    for app, img in icons.items():
        d.text((30, y), APPS[app]["name"], fill=fg, font=font(26))
        y += 40
        p.alpha_composite(masked(img, 512, "squircle"), (30, y))
        x = 580
        for size in (96, 48):
            for shape in ("circle", "squircle"):
                p.alpha_composite(masked(img, size, shape), (x, y + (0 if size == 96 else 150)))
                x += size + 30
            x = 580
        # a fake launcher row at real size: 48 px icons spaced like a home screen
        d.text((580, y + 230), "48 px, launcher spacing", fill=fg, font=font(18))
        for i, shape in enumerate(("circle", "squircle", "square")):
            p.alpha_composite(masked(img, 48, shape), (580 + i * 80, y + 262))
        p.alpha_composite(masked(img, 192, "circle"), (580, y + 330))
        p.alpha_composite(masked(img, 192, "squircle"), (800, y + 330))
        y += 512 + 40
    return p


def direction_sheet(direction, icons, sbs, anas, depth):
    dark = launcher_panel(icons, DARK_BG)
    light = launcher_panel(icons, LIGHT_BG)
    W = dark.width * 2
    stereo_h = 2 * (256 + 60) + 40
    sheet = Image.new("RGBA", (W, 110 + dark.height + stereo_h), (28, 28, 32, 255))
    d = ImageDraw.Draw(sheet)
    d.text((30, 22), DIRECTIONS[direction]["title"], fill=(255, 255, 255), font=font(40))
    d.text((30, 72), DIRECTIONS[direction]["blurb"], fill=(190, 190, 200), font=font(22))
    sheet.alpha_composite(dark, (0, 110))
    sheet.alpha_composite(light, (dark.width, 110))
    y = 110 + dark.height + 20
    for app in icons:
        dd = depth[app]
        d.text((30, y), f"{APPS[app]['name']} 3D icon (left | right) and red-cyan anaglyph.   "
                        f"Measured disparity @512: backdrop {dd['backdrop']:+.1f}, frame {dd['frame']:+.1f}, "
                        f"glyph {dd['glyph']:+.1f} px.  Glyph outside 66 % safe circle: {100 * dd['outside_safe']:.2f} %", fill=(200, 200, 210), font=font(20))
        sheet.alpha_composite(sbs[app].resize((512, 256), Image.LANCZOS).convert("RGBA"), (30, y + 40))
        sheet.alpha_composite(anas[app].resize((256, 256), Image.LANCZOS).convert("RGBA"), (580, y + 40))
        sheet.alpha_composite(anas[app].convert("RGBA").crop((128, 128, 384, 384)), (870, y + 40))
        y += 256 + 60
    return sheet.convert("RGB")


def overview_sheet(all_icons, pro_icon=None):
    cell = 300
    cols = list(all_icons)
    W = 60 + len(cols) * (2 * cell + 40) + (cell + 40 if pro_icon is not None else 0)
    H = 140 + 2 * (cell + 110)
    sheet = Image.new("RGBA", (W, H), (28, 28, 32, 255))
    d = ImageDraw.Draw(sheet)
    d.text((30, 20), "DisplayXR app logos: candidate directions", fill=(255, 255, 255), font=font(40))
    x = 30
    for direction in cols:
        d.text((x, 80), DIRECTIONS[direction]["title"], fill=(255, 255, 255), font=font(28))
        for row, bg in enumerate((DARK_BG, LIGHT_BG)):
            y = 130 + row * (cell + 110)
            d.rectangle([x - 10, y - 10, x + 2 * cell + 30, y + cell + 90], fill=bg)
            for i, app in enumerate(("player", "camera")):
                img = all_icons[direction][app]
                sheet.alpha_composite(masked(img, cell, "squircle"), (x + i * (cell + 20), y))
                sheet.alpha_composite(masked(img, 48, "circle"), (x + i * (cell + 20) + 60, y + cell + 20))
                sheet.alpha_composite(masked(img, 48, "squircle"), (x + i * (cell + 20) + 140, y + cell + 20))
        x += 2 * cell + 60
    if pro_icon is not None:
        d.text((x, 80), "ref: Pro (shipped)", fill=(200, 200, 210), font=font(28))
        for row, bg in enumerate((DARK_BG, LIGHT_BG)):
            y = 130 + row * (cell + 110)
            d.rectangle([x - 10, y - 10, x + cell + 10, y + cell + 90], fill=bg)
            sheet.alpha_composite(masked(pro_icon, cell, "squircle"), (x, y))
            sheet.alpha_composite(masked(pro_icon, 48, "circle"), (x + 60, y + cell + 20))
            sheet.alpha_composite(masked(pro_icon, 48, "squircle"), (x + 140, y + cell + 20))
    return sheet.convert("RGB")


# --------------------------------------------------------------------------------------
# Commands
# --------------------------------------------------------------------------------------
# The shipped Pro icon, shown on the overview for kinship (sibling checkout, optional).
PRO_ICON = next((p / "displayxr-demo-mediaplayer" / "displayxr" / "icon_pro.png" for p in HERE.parents
                 if (p / "displayxr-demo-mediaplayer" / "displayxr" / "icon_pro.png").exists()),
                Path("/nonexistent"))


def cmd_candidates(out):
    out = Path(out)
    all_icons = {}
    for direction in DIRECTIONS:
        dst = out / direction
        dst.mkdir(parents=True, exist_ok=True)
        icons, sbss, anas, depth = {}, {}, {}, {}
        for app in APPS:
            lay = Layers(direction, app)
            icons[app] = lay.compose(0).convert("RGB")
            sbss[app] = icon_sbs(direction, app, lay)
            anas[app] = anaglyph(sbss[app])
            depth[app] = check_depth(lay)
            icons[app].save(dst / f"{app}_icon.png")
            sbss[app].save(dst / f"{app}_icon_sbs.png")
            anas[app].save(dst / f"{app}_anaglyph.png")
            print(f"{direction} {app}: depth {depth[app]}")
        direction_sheet(direction, icons, sbss, anas, depth).save(out / f"sheet_{direction}.png")
        all_icons[direction] = icons
    pro = Image.open(PRO_ICON).convert("RGB") if PRO_ICON.exists() else None
    overview_sheet(all_icons, pro).save(out / "overview.png")
    print("wrote", out)


DENSITIES = {"mdpi": 1.0, "hdpi": 1.5, "xhdpi": 2.0, "xxhdpi": 3.0, "xxxhdpi": 4.0}

ADAPTIVE_XML = """<?xml version="1.0" encoding="utf-8"?>
<!--
    Copyright 2026, The DisplayXR Project and its contributors
    SPDX-License-Identifier: Apache-2.0
    Generated by branding/make_logos.py
-->
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background android:drawable="@drawable/ic_launcher_background" />
    <foreground android:drawable="@drawable/ic_launcher_foreground" />
    <monochrome android:drawable="@drawable/ic_launcher_monochrome" />
</adaptive-icon>
"""


def cmd_export(direction, app, out):
    """Full asset set for one logo, laid out like the app repos (displayxr/ + android res/).

    Writes only under `out`; copying into an app repo is a separate, reviewed step."""
    out = Path(out)
    dx = out / "displayxr"
    dx.mkdir(parents=True, exist_ok=True)
    lay = Layers(direction, app)
    mono = lay.compose(0).convert("RGB")
    mono.save(dx / "icon.png")
    icon_sbs(direction, app, lay).save(dx / "icon_sbs.png")
    mono.save(dx / "icon.ico", sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)])

    res = out / "android" / "src" / "main" / "res"
    for dens, k in DENSITIES.items():
        legacy = int(round(48 * k))
        adaptive = int(round(108 * k))
        mm = res / f"mipmap-{dens}"
        dr = res / f"drawable-{dens}"
        mm.mkdir(parents=True, exist_ok=True)
        dr.mkdir(parents=True, exist_ok=True)
        # legacy (pre-26) launcher icons: full square + round
        sq = mono.resize((legacy, legacy), Image.LANCZOS)
        sq.save(mm / "ic_launcher.webp", lossless=True)
        masked(mono, legacy, "circle").save(mm / "ic_launcher_round.webp", lossless=True)
        # adaptive layers: 108 dp canvas, the 512 tile maps to the visible 72 dp viewport
        tile = int(round(72 * k))
        al = Layers(direction, app, out_px=tile, canvas_scale=adaptive / tile)
        al.compose(0, ("backdrop",)).convert("RGB").resize((adaptive, adaptive), Image.LANCZOS) \
            .save(dr / "ic_launcher_background.webp", lossless=True)
        al.compose(0, ("frame", "glyph"), opaque=False).resize((adaptive, adaptive), Image.LANCZOS) \
            .save(dr / "ic_launcher_foreground.webp", lossless=True)
        al.monochrome().resize((adaptive, adaptive), Image.LANCZOS) \
            .save(dr / "ic_launcher_monochrome.webp", lossless=True)
    any_ = res / "mipmap-anydpi-v26"
    any_.mkdir(parents=True, exist_ok=True)
    for name in ("ic_launcher.xml", "ic_launcher_round.xml"):
        (any_ / name).write_text(ADAPTIVE_XML)
    print("exported", direction, app, "->", out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    c = sp.add_parser("candidates")
    c.add_argument("--out", default=str(HERE / "candidates"))
    e = sp.add_parser("export")
    e.add_argument("direction", choices=list(DIRECTIONS))
    e.add_argument("app", choices=list(APPS))
    e.add_argument("--out", default=None)
    a = ap.parse_args()
    if a.cmd == "candidates":
        cmd_candidates(a.out)
    else:
        cmd_export(a.direction, a.app, a.out or str(HERE / "export" / f"{a.direction}_{a.app}"))


if __name__ == "__main__":
    main()
