#!/usr/bin/env python3
"""Makes screens/800x1280 of screens/480x800: the same page with its pixels scaled - across by 800/480, down by 1280/800.

Fonts, radii, shadows and everything else that has no direction take the smaller factor; so do the rules of a square box (width equal
to height), so that icons stay round. Run it again after a change of the 480x800 page.
"""
import pathlib
import re
import shutil

ACROSS = 800 / 480
DOWN = 1280 / 800
ROOT = pathlib.Path(__file__).resolve().parent.parent / "screens"
PX = re.compile(r"(-?\d*\.?\d+)px")
HORIZONTAL = {"width", "min-width", "max-width", "left", "right", "margin-left", "margin-right", "padding-left", "padding-right"}
VERTICAL = {"height", "min-height", "max-height", "top", "bottom", "margin-top", "margin-bottom", "padding-top", "padding-bottom",
            "line-height"}
SHORTHAND = {"inset", "padding", "margin"}
MAX_FONT = 127                      # the largest font of the views of dmod


def scale(value, factor):
    return PX.sub(lambda m: "%gpx" % round(float(m.group(1)) * factor), value)


def declaration(name, value, square):
    if name in ("font-size", "font"):
        return PX.sub(lambda m: "%gpx" % min(round(float(m.group(1)) * DOWN), MAX_FONT), value)
    if square:
        return scale(value, DOWN)
    if name in HORIZONTAL:
        return scale(value, ACROSS)
    if name in VERTICAL:
        return scale(value, DOWN)
    if name in SHORTHAND:
        parts = value.split()
        axes = {1: [DOWN], 2: [DOWN, ACROSS], 3: [DOWN, ACROSS, DOWN], 4: [DOWN, ACROSS, DOWN, ACROSS]}[len(parts)]
        return " ".join(scale(part, factor) for part, factor in zip(parts, axes))
    return scale(value, DOWN)


def declarations(body):
    pairs = [item.split(":", 1) for item in body.split(";")]
    values = {p[0].strip(): p[1].strip() for p in pairs if len(p) == 2}
    square = "width" in values and values.get("width") == values.get("height") and values["width"].endswith("px")
    return ";".join(p[0] + ":" + declaration(p[0].strip(), p[1], square) if len(p) == 2 and "url(" not in p[1] else ":".join(p)
                    for p in pairs)


def stylesheet(css):
    return re.sub(r"\{([^{}]*)\}", lambda m: "{" + declarations(m.group(1)) + "}", css)


def replace(page, old, new):
    if old not in page:
        raise SystemExit("scale_page: not in the page any more: " + old)
    return page.replace(old, new)


def main():
    source = ROOT / "480x800"
    target = ROOT / "800x1280"
    target.mkdir(exist_ok=True)
    page = (source / "index.html").read_text()
    page = re.sub(r"(<style>)(.*?)(</style>)", lambda m: m.group(1) + stylesheet(m.group(2)) + m.group(3), page, flags=re.S)
    page = re.sub(r'style="([^"]*)"', lambda m: 'style="' + declarations(m.group(1)) + '"', page)
    # what the script and the contract with the program hold in pixels
    page = replace(page, "dmod.prop('app.y',42);dmod.prop('app.w',480);dmod.prop('app.h',700);dmod.prop('kbd.h',300)",
                   "dmod.prop('app.y',67);dmod.prop('app.w',800);dmod.prop('app.h',1120);dmod.prop('kbd.h',480)")
    page = replace(page, "const y=Math.floor(i/4)*106;", "const y=Math.floor(i/4)*170;")
    line = next(l for l in page.splitlines() if "const y=Math.floor(i/4)*170;" in l or "const x=" in l and "i%4" in l)
    for old in re.findall(r"const x=[^;]*;", page):
        page = page.replace(old, old[:-1].replace("const x=", "const x=Math.round((") + ")*5/3);")
    page = replace(page, "style=\"width:59px", "style=\"width:94px") if 'style="width:59px' in page else page
    page = page.replace("width:59px;height:59px;object-fit:none", "width:94px;height:94px;object-fit:none")
    (target / "index.html").write_text(page)
    for name in ("index.html.ini", "appicon.png"):
        shutil.copyfile(source / name, target / name)


if __name__ == "__main__":
    main()
