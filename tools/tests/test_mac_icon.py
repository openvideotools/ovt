# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""The committed macOS icon set (app/resources/mac/icon/, made by tools/mac/make_icon.py; WI-0.060): every size iconutil
expects is there, is square at its size, and has transparent corners and an opaque centre.

The PNGs are decoded here with the standard library only (8-bit RGBA, not interlaced, as Pillow writes them), so the
test needs no extra package."""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

import pytest

ICON_DIR = Path(__file__).resolve().parents[2] / "app" / "resources" / "mac" / "icon"
SIZES = (16, 32, 128, 256, 512)
NAMES = [f"icon_{s}x{s}.png" for s in SIZES] + [f"icon_{s}x{s}@2x.png" for s in SIZES]


def decode(path: Path) -> tuple[int, int, list[bytearray]]:
    """Width, height and the unfiltered RGBA rows of an 8-bit RGBA PNG."""
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, header = 8, b"", None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos : pos + 8])
        body = data[pos + 8 : pos + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    assert header is not None
    width, height, depth, color, _, _, interlace = header
    assert (depth, color, interlace) == (8, 6, 0), f"{path.name}: expected 8-bit RGBA, not interlaced"
    raw = zlib.decompress(idat)
    stride = width * 4
    rows: list[bytearray] = []
    prev = bytearray(stride)
    for y in range(height):
        ftype = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if ftype == 1:
                line[i] = (line[i] + a) & 255
            elif ftype == 2:
                line[i] = (line[i] + b) & 255
            elif ftype == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 255
        rows.append(line)
        prev = line
    return width, height, rows


def alpha(rows: list[bytearray], x: int, y: int) -> int:
    return rows[y][x * 4 + 3]


def test_the_icon_set_holds_every_size_iconutil_expects() -> None:
    assert sorted(p.name for p in ICON_DIR.glob("*.png")) == sorted(NAMES)


@pytest.mark.parametrize("name", NAMES)
def test_each_icon_is_square_with_transparent_corners_and_an_opaque_centre(name: str) -> None:
    size = int(name.split("_")[1].split("x")[0]) * (2 if "@2x" in name else 1)
    width, height, rows = decode(ICON_DIR / name)
    assert (width, height) == (size, size)
    for x, y in ((0, 0), (width - 1, 0), (0, height - 1), (width - 1, height - 1)):
        assert alpha(rows, x, y) == 0, f"{name}: corner ({x}, {y}) is not transparent"
    assert alpha(rows, width // 2, height // 2) == 255, f"{name}: the centre is not opaque"


def test_the_1024_px_master_is_the_512_at_2x_icon() -> None:
    assert decode(ICON_DIR / "icon_512x512@2x.png")[:2] == (1024, 1024)
