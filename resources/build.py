# /// script
# requires-python = ">=3.10"
# dependencies = ["fonttools==4.60.1", "uharfbuzz==0.51.6", "resvg-py==0.2.3", "pyoxipng==9.1.1", "pillow==12.0.0"]
# ///
"""Builds the icon, logos and banners in this folder.

Usage: uv run resources/build.py       the SVGs and PNGs (downloads Rubik from a pinned commit; no font is stored here)
       uv run resources/build.py ico   app-icon.ico (only after a change to how the icon looks: see README.md)
"""

import io
import struct
import sys
import urllib.request
from pathlib import Path

import oxipng
import resvg_py
import uharfbuzz
from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont
from PIL import Image

HERE = Path(__file__).resolve().parent
FONT = "https://raw.githubusercontent.com/google/fonts/d50d12f162efc7bde4ce60f64b03949c56c9f317/ofl/rubik/Rubik%5Bwght%5D.ttf"
RED, WHITE, NAVY, SNOW, DARK = "#C62828", "#FFFFFF", "#172B4D", "#F5F8FC", "#0F1C33"
SOFT_NAVY, SOFT_SNOW = "#44546F", "#B6C2D6"
NAME = "windows-kill"
TAGLINE = ("Send signal to process by PID in Windows,", "like POSIX kill")  # the README's one-line description

# The icon, fitted by hand to whole pixels at each size:
# r corner radius, f height of the key's face, g gap above the lip, c how far the gap curves up at the sides,
# x/y/h/t prompt left, top, height, thickness; sx/s stop square left and size (it shares the prompt's bottom edge)
SPEC = {
    16: dict(r=3, f=12, g=1, c=0, x=2, y=3, h=7, t=2, sx=8, s=5),
    20: dict(r=4, f=15, g=1, c=0, x=3, y=3, h=8, t=3, sx=11, s=6),
    24: dict(r=5, f=18, g=1, c=0, x=2, y=4, h=10, t=4, sx=13, s=8),
    32: dict(r=6, f=24, g=2, c=0, x=3, y=5, h=14, t=5, sx=17, s=11),
    40: dict(r=8, f=30, g=2, c=0, x=4, y=6, h=18, t=6, sx=22, s=13),
    48: dict(r=9, f=36, g=3, c=0, x=5, y=8, h=20, t=8, sx=26, s=16),
    64: dict(r=12, f=48, g=4, c=4, x=6, y=10, h=28, t=10, sx=35, s=22),
}
SPEC[256] = {k: v * 4 for k, v in SPEC[64].items()}
# The wordmark stands on the stop square's bottom edge, and its x-height is the square's height.
BASELINE, X_HEIGHT = SPEC[256]["y"] + SPEC[256]["h"], SPEC[256]["s"]


def key_path(n):
    p = SPEC[n]
    r, f, c = p["r"], p["f"], p["c"]
    b = f + p["g"]
    q = r / 2
    face_edge, lip_edge = "H0", f"H{n}"
    if c:
        face_edge = f"Q{n - q:g} {f} {n - 2 * r} {f}H{2 * r}Q{q:g} {f} 0 {f - c}"
        lip_edge = f"Q{q:g} {b} {2 * r} {b}H{n - 2 * r}Q{n - q:g} {b} {n} {b - c}"
    face = f"M{r} 0H{n - r}A{r} {r} 0 0 1 {n} {r}V{f - c}{face_edge}V{r}A{r} {r} 0 0 1 {r} 0Z"
    ry = min(r, n - b)  # the lip's corners are elliptical when the lip is shorter than the corner radius
    return f"{face}M0 {b - c}{lip_edge}V{n - ry}A{r} {ry} 0 0 1 {n - r} {n}H{r}A{r} {ry} 0 0 1 0 {n - ry}Z"


def legend_path(n):
    p = SPEC[n]
    x, y, h, t, sx, s = (p[k] for k in ("x", "y", "h", "t", "sx", "s"))
    if n == 16:  # stepped, so the 2 px diagonal stays solid
        prompt = "".join(f"M{x + min(i, h - 1 - i)} {y + i}h{t}v1h-{t}z" for i in range(h))
    else:
        m = h / 2
        prompt = f"M{x} {y}h{t}l{m:g} {m:g}l-{m:g} {m:g}h-{t}l{m:g} -{m:g}z"
    r = 0 if n < 32 else n // 32
    e = s - 2 * r

    def corner(dx, dy):
        return f"a{r} {r} 0 0 1 {dx} {dy}" if r else ""

    square = f"h{e}{corner(r, r)}v{e}{corner(-r, r)}h-{e}{corner(-r, -r)}v-{e}{corner(r, -r)}z"
    return f"{prompt}M{sx + r} {y + h - s}{square}"


def path(d, color):
    return f'<path fill="{color}" d="{d}"/>'


def icon(n=256, color=RED):
    """Red has a white legend; any other color is a one-color icon with the legend cut out."""
    if color == RED:
        return path(key_path(n), RED) + path(legend_path(n), WHITE)
    return f'<path fill="{color}" fill-rule="evenodd" d="{key_path(n)}{legend_path(n)}"/>'


def place(x, y, scale, inner):
    return f'<g transform="translate({x:g} {y:g}) scale({scale:g})">{inner}</g>'


def svg(width, height, inner, label=NAME, shown_height=None):
    size = f'height="{shown_height}"' if shown_height else f'width="{width}" height="{height}"'
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" {size} role="img" '
        f'aria-label="{label}">{inner}</svg>\n'
    )


class Face:
    def __init__(self, font, weight):
        tt = instantiateVariableFont(TTFont(io.BytesIO(font)), {"wght": weight})
        data = io.BytesIO()
        tt.save(data)
        self.shaper = uharfbuzz.Font(uharfbuzz.Face(data.getvalue()))
        self.glyphs, self.names, self.em = tt.getGlyphSet(), tt.getGlyphOrder(), tt["head"].unitsPerEm
        self.x_height = self.bounds("x")[3]

    def bounds(self, glyph):
        pen = BoundsPen(self.glyphs)
        self.glyphs[glyph].draw(pen)
        return pen.bounds

    def text(self, s, x, y, scale, spacing=0, pairs=None):
        """The text as path data, its first letter's ink starting at x and its baseline at y, and its right edge.

        spacing is added after every letter, and pairs after single ones, in 1/1000 em.
        """
        buffer = uharfbuzz.Buffer()
        buffer.add_str(s)
        buffer.guess_segment_properties()
        uharfbuzz.shape(self.shaper, buffer)
        pen = SVGPathPen(self.glyphs, lambda v: f"{v:.1f}".rstrip("0").rstrip("."))
        at, right = -self.bounds(self.names[buffer.glyph_infos[0].codepoint])[0], x
        for i, (info, position) in enumerate(zip(buffer.glyph_infos, buffer.glyph_positions, strict=True)):
            name = self.names[info.codepoint]
            box = self.bounds(name)
            if box:
                left = x + (at + position.x_offset) * scale
                self.glyphs[name].draw(TransformPen(pen, (scale, 0, 0, -scale, left, y)))
                right = left + box[2] * scale
            at += position.x_advance + (spacing + (pairs or {}).get(s[i : i + 2], 0)) * self.em / 1000
        return pen.getCommands(), right


def png(drawing):
    return oxipng.optimize_from_memory(bytes(resvg_py.svg_to_bytes(svg_string=drawing)), level=6)


def bitmap(n):
    """A 32-bit icon bitmap, and the 1-bit mask of its transparent pixels that old loaders need."""
    image = Image.open(io.BytesIO(png(svg(n, n, icon(n))))).convert("RGBA")
    mask = image.getchannel("A").point(lambda alpha: 0 if alpha else 255).convert("1", dither=Image.Dither.NONE)
    header = struct.pack("<IiiHHIIiiII", 40, n, n * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    return header + image.tobytes("raw", "BGRA", 0, -1) + mask.tobytes("raw", "1", (n + 31) // 32 * 4, -1)


def ico():
    images = [png(svg(n, n, icon(n))) if n == 256 else bitmap(n) for n in SPEC]  # PNG only at 256, as Windows expects
    header, offset = struct.pack("<HHH", 0, 1, len(SPEC)), 6 + 16 * len(SPEC)
    for n, image in zip(SPEC, images, strict=True):
        header += struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(image), offset)
        offset += len(image)
    return header + b"".join(images)


def write(name, data):
    (HERE / name).write_bytes(data if isinstance(data, bytes) else data.encode())
    print(f"{name}: {(HERE / name).stat().st_size} bytes")


def main():
    with urllib.request.urlopen(FONT, timeout=60) as response:
        font = response.read()
    bold, regular = Face(font, 650), Face(font, 420)

    def wordmark(x, y, x_height):
        return bold.text(NAME, x, y, x_height / bold.x_height, 5, {"ki": 25})

    def fit(s, width):
        """The scale at which the text is this wide."""
        return width / regular.text(s, 0, 0, 1)[1]

    write("icon.svg", svg(256, 256, icon()))
    write("icon.png", png(svg(256, 256, icon())))
    word, right = wordmark(320, BASELINE, X_HEIGHT)
    width = round(right)
    for name, key, ink in (("light", RED, NAVY), ("dark", RED, SNOW), ("navy", NAVY, NAVY), ("white", SNOW, SNOW)):
        write(f"logo-{name}.svg", svg(width, 256, icon(color=key) + path(word, ink), shown_height=64))
        if key != RED:
            write(f"icon-{name}.svg", svg(256, 256, icon(color=key)))
            write(f"icon-{name}-16.svg", svg(16, 16, icon(16, key)))
    write("logo.png", png(svg(width, 256, icon() + path(word, NAVY))))

    # README header: the tagline is as wide as the wordmark and stands on the bottom of the key.
    tagline = " ".join(TAGLINE)
    label = f"{NAME}: {tagline}"
    scale = 168 / 256
    x, y = (1200 - width * scale) / 2, (300 - 256 * scale) / 2
    text, _ = regular.text(tagline, 320, 250, fit(tagline, width - 320))
    for name, background, ink, soft in (("light", SNOW, NAVY, SOFT_NAVY), ("dark", DARK, SNOW, SOFT_SNOW)):
        inner = f'<rect width="1200" height="300" fill="{background}"/>'
        inner += place(x, y, scale, icon() + path(word, ink) + path(text, soft))
        write(f"header-{name}.svg", svg(1200, 300, inner, label))

    # Social preview: 100 px side margins, well inside the 40 px GitHub asks for.
    word, right = wordmark(100, 408, 80)
    size = fit(TAGLINE[0], right - 100)
    lines = [regular.text(s, 100, 488 + i * 1.35 * regular.em * size, size)[0] for i, s in enumerate(TAGLINE)]
    inner = place(100, 72, scale, icon()) + path(word, SNOW) + "".join(path(d, SOFT_SNOW) for d in lines)
    write("social-preview.png", png(svg(1280, 640, f'<rect width="1280" height="640" fill="{DARK}"/>{inner}', label)))


if __name__ == "__main__":
    if sys.argv[1:] == ["ico"]:
        write("app-icon.ico", ico())
    else:
        main()
