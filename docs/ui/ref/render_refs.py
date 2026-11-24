#!/usr/bin/env python3
"""Render the approved UI mock-ups (docs/ui/*.dc.html) to reference PNGs.

The mock-ups are design-tool sources: they load a ./support.js that is not in
the repo and carry {{name}} placeholders the tool fills from the props in the
page's `data-props`. This script makes each one a plain static page:

  * every {{name}} is replaced by that prop's `default` (accent #F5C542,
    warn #FF9F0A, rec #FF453A);
  * the <x-dc>/<helmet> wrappers and every <script> are removed (the helmet's
    <style> is kept);
  * the Google Fonts link is replaced by an @font-face on the vendored
    third_party/inter/InterVariable.ttf, so rendering needs no network and uses
    the same font files as the native UI;

then screenshots it with headless Chrome at 1280x800 (and 2560x1600 with a
device scale factor of 2, for the crispness comparison).

Usage: python3 docs/ui/ref/render_refs.py [--chrome PATH]
Writes docs/ui/ref/<Name>.png, <Name>@2x.png, and bg/<Name>[@2x].png (the scene
alone, the native preview's background) plus bg/thumb.png.
Python stdlib only.
"""
import argparse
import html
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
UI_DIR = os.path.dirname(HERE)
REPO = os.path.dirname(os.path.dirname(UI_DIR))
FONT = os.path.join(REPO, "third_party", "inter", "InterVariable.ttf")
SCREENS = ["Main", "DepthHint", "Recording", "Pro", "Review"]
DEFAULT_CHROME = "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"


def make_static(src: str) -> str:
    m = re.search(r"data-props='([^']*)'", src)
    props = json.loads(html.unescape(m.group(1))) if m else {}
    for name, spec in props.items():
        if isinstance(spec, dict) and "default" in spec:
            src = src.replace("{{" + name + "}}", spec["default"])
    left = re.findall(r"\{\{[^}]*\}\}", src)
    if left:
        raise SystemExit(f"unfilled placeholders: {sorted(set(left))}")
    src = re.sub(r"<script\b[^>]*>.*?</script>", "", src, flags=re.S)
    src = re.sub(r"<script\b[^>]*/>", "", src)
    helmet = re.search(r"<helmet>(.*?)</helmet>", src, flags=re.S)
    head_extra = helmet.group(1) if helmet else ""
    src = re.sub(r"<helmet>.*?</helmet>", "", src, flags=re.S)
    src = src.replace("<x-dc>", "").replace("</x-dc>", "")
    head_extra = re.sub(r'<link[^>]*fonts\.googleapis[^>]*>', "", head_extra)
    font_face = (
        "<style>@font-face{font-family:Inter;font-style:normal;"
        "font-weight:100 900;src:url('file://%s') format('truetype');}</style>" % FONT
    )
    src = src.replace("</head>", font_face + head_extra + "</head>", 1)
    return src


# Scene only: every overlay (the children after the scene <svg>) hidden. The
# native preview draws its UI over this, so both sides share a background.
BG_ONLY = "<style>body > div > :not(svg:first-child){display:none !important}</style>"

# The last-capture thumbnail art from the mock-ups' rail, as a picture the
# preview can load into its thumbnail slot.
THUMB = ("<!doctype html><html><body style='margin:0'>"
         "<svg viewBox='0 0 60 60' width='240' height='240'>"
         "<rect width='60' height='60' fill='#6a6f93'/>"
         "<rect y='34' width='60' height='26' fill='#1c2233'/>"
         "<circle cx='40' cy='26' r='7' fill='#ffe2b0'/>"
         "<circle cx='20' cy='30' r='12' fill='#18202c'/></svg></body></html>")


def shoot(chrome, page, out, scale, size=(1280, 800)):
    cmd = [
        chrome, "--headless", "--disable-gpu", "--hide-scrollbars",
        "--allow-file-access-from-files", "--virtual-time-budget=2000",
        f"--force-device-scale-factor={scale}",
        f"--window-size={size[0]},{size[1]}", f"--screenshot={out}",
        "file://" + page,
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    print("wrote", os.path.relpath(out, REPO))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--chrome", default=DEFAULT_CHROME)
    args = ap.parse_args()
    bg_dir = os.path.join(HERE, "bg")
    os.makedirs(bg_dir, exist_ok=True)
    for name in SCREENS:
        with open(os.path.join(UI_DIR, f"{name}.dc.html"), encoding="utf-8") as f:
            static = make_static(f.read())
        page = os.path.join(HERE, f"{name}.html")
        with open(page, "w", encoding="utf-8") as f:
            f.write(static)
        bg_page = os.path.join(bg_dir, f"{name}.html")
        with open(bg_page, "w", encoding="utf-8") as f:
            f.write(static.replace("</head>", BG_ONLY + "</head>", 1))
        for suffix, scale in (("", 1), ("@2x", 2)):
            shoot(args.chrome, page, os.path.join(HERE, f"{name}{suffix}.png"), scale)
            shoot(args.chrome, bg_page, os.path.join(bg_dir, f"{name}{suffix}.png"), scale)
        os.remove(bg_page)
        os.remove(page)  # holds an absolute font path; regenerate, don't commit
    thumb_page = os.path.join(bg_dir, "thumb.html")
    with open(thumb_page, "w", encoding="utf-8") as f:
        f.write(THUMB)
    shoot(args.chrome, thumb_page, os.path.join(bg_dir, "thumb.png"), 1, (240, 240))
    os.remove(thumb_page)
    return 0


if __name__ == "__main__":
    sys.exit(main())
