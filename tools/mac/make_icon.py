#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Draw the macOS icon set of OVT Studio from the geometry of app/resources/icons/ovt-studio.svg (WI-0.060).

The PNGs it writes are committed (app/resources/mac/icon/), so a bundle gets the same icon on every machine and
`tools/mac/bundle.sh` needs only macOS's own `iconutil`. Run this script, and commit the PNGs, only when the artwork
changes (the final artwork comes with the branding work items, chapter 15 §15.9):

    python3 -m pip install pillow
    python3 tools/mac/make_icon.py [OUT_DIR]        # default: app/resources/mac/icon

The artwork is the placeholder SVG redrawn with Pillow at 4096 px and reduced with premultiplied alpha, so
the corners stay transparent and the small sizes get no halo. If the SVG changes, change the shapes in `draw_master`
to match. tools/tests/test_mac_icon.py checks that the committed PNGs are the right size and have transparent corners.
"""

from __future__ import annotations

import sys
from pathlib import Path

from PIL import Image, ImageDraw  # type: ignore[import-not-found,unused-ignore]

SIZES = (16, 32, 128, 256, 512)  # each also at @2x: iconutil's names
MASTER = 4096
BG, FRAME, TRACE = "#1f2a44", "#e8edf5", "#4fc3a1"


def draw_master() -> Image.Image:
    """The SVG's 256 x 256 drawing at MASTER pixels, RGBA, transparent outside the rounded square."""
    k = MASTER / 256
    img = Image.new("RGBA", (MASTER, MASTER), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    def box(x0: float, y0: float, x1: float, y1: float) -> tuple[float, float, float, float]:
        return (x0 * k, y0 * k, x1 * k - 1, y1 * k - 1)

    d.rounded_rectangle(box(16, 16, 240, 240), radius=48 * k, fill=BG)
    # The frame: a 12-wide stroke centred on the rect (48,64)-(208,176), radius 12.
    d.rounded_rectangle(box(42, 58, 214, 182), radius=18 * k, fill=FRAME)
    d.rounded_rectangle(box(54, 70, 202, 170), radius=6 * k, fill=BG)
    points = [(64, 148), (92, 148), (108, 100), (128, 164), (148, 88), (164, 148), (192, 148)]
    scaled = [(x * k, y * k) for x, y in points]
    width = round(10 * k)
    d.line(scaled, fill=TRACE, width=width, joint="curve")
    for x, y in (scaled[0], scaled[-1]):  # round caps
        d.ellipse((x - width / 2, y - width / 2, x + width / 2, y + width / 2), fill=TRACE)
    d.rounded_rectangle(box(88, 192, 168, 204), radius=6 * k, fill=FRAME)
    return img


def reduce(master: Image.Image, size: int) -> Image.Image:
    """Resample with premultiplied alpha so transparent pixels do not bleed into the edge."""
    return master.convert("RGBa").resize((size, size), Image.Resampling.LANCZOS).convert("RGBA")


def main(argv: list[str]) -> int:
    out = Path(argv[1]) if len(argv) > 1 else Path(__file__).resolve().parents[2] / "app/resources/mac/icon"
    out.mkdir(parents=True, exist_ok=True)
    master = draw_master()
    for size in SIZES:
        reduce(master, size).save(out / f"icon_{size}x{size}.png", optimize=True)
        reduce(master, size * 2).save(out / f"icon_{size}x{size}@2x.png", optimize=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
