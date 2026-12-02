#!/usr/bin/env python3

# Regenerates the app icons from UI/Icons/logo.svg: the macOS iconset and Icon Composer marks, the window icons, the
# freedesktop icon and the about: pages' favicon. Needs rsvg-convert (Homebrew's librsvg) and optipng, which shrinks the
# PNGs as Meta/Linters/check_png_sizes.sh expects.
#
# The logo's outline is a light purple, so it sits on a dark violet tile, which keeps it legible in light and dark
# appearances alike. Small renderings thicken every stroke, as a hairline vanishes at 16 pixels.

import json
import re
import shutil
import subprocess
import sys
import tempfile

from pathlib import Path

SOURCE_DIR = Path(__file__).resolve().parent.parent
LOGO = SOURCE_DIR / "UI" / "Icons" / "logo.svg"

# The logo's drawing, including its strokes, spans about x 53..229 and y 31..219 of its 256 box. Center it on the
# 1024 canvas at about half the tile's width.
LOGO_CENTER = (141, 125)
LOGO_SCALE = 3.0

TILE = (100, 100, 824, 824, 185)

NORMAL_TILE = ("#2d2347", "#1e1832", "#120d1f")
PRIVATE_TILE = ("#1b1a20", "#0f0e12", "#050507")


def logo_content(stroke_factor=1.0, mono=False, id_prefix=""):
    svg = LOGO.read_text()
    match = re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S)
    if match is None:
        raise ValueError(f"{LOGO} holds no <svg> element")
    content = re.sub(r"<!--.*?-->", "", match.group(1), flags=re.S)

    def thicken(match):
        return f'stroke-width="{float(match.group(1)) * stroke_factor:g}"'

    content = re.sub(r'stroke-width="([0-9.]+)"', thicken, content)
    if mono:
        content = re.sub(r'stroke="(?:url\(#purple\)|#E01E1E)"', 'stroke="#ffffff"', content)
    if id_prefix:
        content = re.sub(r'id="([^"]+)"', rf'id="{id_prefix}\1"', content)
        content = re.sub(r"url\(#([^)]+)\)", rf"url(#{id_prefix}\1)", content)
    return content


def placed_logo(**kwargs):
    x = 512 - LOGO_CENTER[0] * LOGO_SCALE
    y = 512 - LOGO_CENTER[1] * LOGO_SCALE
    return f'<g transform="translate({x:g} {y:g}) scale({LOGO_SCALE:g})">{logo_content(**kwargs)}</g>'


def tile_svg(colors, stroke_factor=1.0, shadow=True):
    top, bottom, edge = colors
    x, y, w, h, r = TILE
    shadow_rects = ""
    if shadow:
        # A soft drop shadow, as layered translucent rectangles.
        for i in range(10):
            inset = 17.06 * i
            shadow_rects += (
                f'<rect x="{inset:.2f}" y="{-30 + 13 * i}" width="{1024 - 2 * inset:.2f}" '
                f'height="{1010 - 40.07 * i:.2f}" rx="{310 - 12 * i}"/>'
            )
        shadow_rects = f'<g fill="#000000" fill-opacity="0.02">{shadow_rects}</g>'
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">
  <defs>
    <linearGradient id="tile" gradientUnits="userSpaceOnUse" x1="0" y1="{y}" x2="0" y2="{y + h}">
      <stop offset="0" stop-color="{top}"/>
      <stop offset="1" stop-color="{bottom}"/>
    </linearGradient>
  </defs>
  {shadow_rects}
  <rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="url(#tile)"/>
  <rect x="{x + 2}" y="{y + 2}" width="{w - 4}" height="{h - 4}" rx="{r - 2}" fill="none" stroke="{edge}" stroke-width="4"/>
  {placed_logo(stroke_factor=stroke_factor, id_prefix="logo-")}
</svg>
"""


def mark_svg(mono=False):
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">
{placed_logo(mono=mono)}
</svg>
"""


def render(svg, size, output, scratch):
    source = scratch / "icon.svg"
    source.write_text(svg)
    subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), str(source), "-o", str(output)], check=True)
    subprocess.run(["optipng", "-quiet", "-strip", "all", str(output)], check=True)


def stroke_factor_for(size):
    if size <= 16:
        return 3.5
    if size <= 32:
        return 2.5
    if size <= 64:
        return 1.8
    return 1.0


def main():
    for tool, package in (("rsvg-convert", "librsvg"), ("optipng", "optipng")):
        if not shutil.which(tool):
            print(f"generate-app-icons.py needs {tool} (brew install {package})", file=sys.stderr)
            return 1

    icons = SOURCE_DIR / "UI" / "Icons"
    with tempfile.TemporaryDirectory() as scratch_name:
        scratch = Path(scratch_name)

        for size in (16, 32, 128, 256, 512):
            for scale in (1, 2):
                pixels = size * scale
                suffix = "@2x" if scale == 2 else ""
                svg = tile_svg(NORMAL_TILE, stroke_factor_for(pixels), shadow=pixels > 64)
                render(svg, pixels, icons / "macos" / "app_icon.iconset" / f"icon_{size}x{size}{suffix}.png", scratch)

        render(tile_svg(NORMAL_TILE), 256, icons / "ladybird.png", scratch)
        render(tile_svg(PRIVATE_TILE), 256, icons / "ladybird-private.png", scratch)
        render(
            tile_svg(NORMAL_TILE, stroke_factor_for(48), shadow=False),
            48,
            SOURCE_DIR / "Base" / "res" / "icons" / "48x48" / "app-browser.png",
            scratch,
        )

    (SOURCE_DIR / "Meta" / "CMake" / "freedesktop" / "io.github.wolfclostermann.UnofficialLadybirdWithExtensions.svg").write_text(tile_svg(NORMAL_TILE))

    assets = icons / "macos" / "AppIcon.icon" / "Assets"
    (assets / "mark.svg").write_text(mark_svg())
    (assets / "mark-dark.svg").write_text(mark_svg())
    (assets / "mark-mono.svg").write_text(mark_svg(mono=True))

    # Icon Composer draws the tile itself. It is dark in both appearances, for the logo's light outline.
    def srgb(color):
        channels = [int(color[i : i + 2], 16) / 255 for i in (1, 3, 5)]
        return "srgb:" + ",".join(f"{channel:.5f}" for channel in channels) + ",1.00000"

    icon_json_path = icons / "macos" / "AppIcon.icon" / "icon.json"
    icon_json = json.loads(icon_json_path.read_text())
    gradient = {"linear-gradient": [srgb(NORMAL_TILE[0]), srgb(NORMAL_TILE[1])]}
    icon_json["fill"] = gradient
    icon_json["fill-specializations"] = [{"appearance": "dark", "value": gradient}]
    icon_json_path.write_text(json.dumps(icon_json, indent=2, separators=(",", " : ")) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
