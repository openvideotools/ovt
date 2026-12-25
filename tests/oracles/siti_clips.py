# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Synthetic luma clips and the case table of the SI/TI oracles (chapter 9 §9.4.9, WI-4.303).

The clips are defined by integer formulas so that the C++ test (core/tests/metrics/test_metrics_si_ti.cpp) and the
oracle runners build bit-identical pictures without any media file. ``CLIPS`` and ``CASES`` are mirrored there; the
goldens carry the case parameters and the test compares them with its own table, so a drift fails the test.

Picture size 64 x 48, 8 frames. 8-bit luma stays inside 16..234 so that a 10-bit version (``v8 << 2 | noise``) stays
inside the limited range 64..940.
"""

from __future__ import annotations

from pathlib import Path

import numpy as np

WIDTH = 64
HEIGHT = 48
FRAMES = 8


def _hash(a: int, b: int, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    """A 32-bit integer hash of (a, b, x, y); every operation wraps modulo 2**32 (the C++ mirror uses uint32_t)."""
    m = np.uint64(0xFFFFFFFF)
    h = np.full(x.shape, (a * 0x9E3779B1) & 0xFFFFFFFF, dtype=np.uint64)
    h ^= np.uint64((b * 0x85EBCA6B) & 0xFFFFFFFF)
    h ^= (x.astype(np.uint64) * np.uint64(0xC2B2AE35)) & m
    h ^= (y.astype(np.uint64) * np.uint64(0x27D4EB2F)) & m
    h ^= h >> np.uint64(15)
    h = (h * np.uint64(0x2C1B3C6D)) & m
    h ^= h >> np.uint64(12)
    h = (h * np.uint64(0x297A2D39)) & m
    h ^= h >> np.uint64(15)
    return h


def _grid() -> tuple[np.ndarray, np.ndarray]:
    y, x = np.mgrid[0:HEIGHT, 0:WIDTH]
    return x.astype(np.int64), y.astype(np.int64)


def luma8(clip: str, t: int) -> np.ndarray:
    """The 8-bit luma plane (HEIGHT x WIDTH, int64) of frame ``t`` of an 8-bit clip."""
    x, y = _grid()
    if clip == "ramp":
        v = 16 + ((x * 3 + y * 2 + t * 5) % 219)
    elif clip == "noise":
        v = 16 + (_hash(1, t, x, y).astype(np.int64) % 219)
    elif clip == "static_noise":
        v = 16 + (_hash(2, 0, x, y).astype(np.int64) % 219)
    elif clip == "box":
        inside = (x >= 4 * t + 8) & (x < 4 * t + 28) & (y >= 10) & (y < 34)
        v = 60 + (x >> 1) + np.where(inside, 100, 0)
    elif clip == "flicker":
        v = 16 + ((x * y + 7 * t * (x ^ y)) % 219)
    else:
        raise ValueError(clip)
    return v


def luma(clip: str, bits: int, t: int) -> np.ndarray:
    """The luma plane of frame ``t`` at ``bits`` (8 or 10). ``pq`` is a 10-bit-only clip spanning 64..940."""
    if clip == "pq":
        assert bits == 10
        x, y = _grid()
        return 64 + ((x * 13 + y * 7 + t * 29 + (_hash(4, t, x, y).astype(np.int64) & 15)) % 877)
    v8 = luma8(clip, t)
    if bits == 8:
        return v8
    x, y = _grid()
    return (v8 << 2) | (_hash(3, t, x, y).astype(np.int64) & 3)


# name -> (clip, bits, transfer, full_range, definition, domain). transfer is the H.273 code of the colour description:
# 1 BT.709 (SDR), 16 PQ, 18 HLG.
CASES: dict[str, tuple[str, int, int, bool, str, str]] = {}
for _clip in ("ramp", "noise", "static_noise", "box", "flicker"):
    CASES[f"{_clip}_8_2008"] = (_clip, 8, 1, False, "2008", "pq")
CASES["noise_10_2008"] = ("noise", 10, 1, False, "2008", "pq")
CASES["box_8full_2008"] = ("box", 8, 1, True, "2008", "pq")
for _clip in ("ramp", "noise", "static_noise", "box", "flicker"):
    CASES[f"{_clip}_sdr8_pq"] = (_clip, 8, 1, False, "2023", "pq")
    CASES[f"{_clip}_sdr8_pu21"] = (_clip, 8, 1, False, "2023", "pu21")
CASES["flicker_sdr10_pq"] = ("flicker", 10, 1, False, "2023", "pq")
CASES["box_sdr8full_pu21"] = ("box", 8, 1, True, "2023", "pu21")
CASES["pq_hdr10_pq"] = ("pq", 10, 16, False, "2023", "pq")
CASES["pq_hdr10_pu21"] = ("pq", 10, 16, False, "2023", "pu21")
CASES["ramp_hlg10_pq"] = ("ramp", 10, 18, False, "2023", "pq")
CASES["ramp_hlg10_pu21"] = ("ramp", 10, 18, False, "2023", "pu21")


def write_y4m(path: Path, clip: str, bits: int, shift_to_8: bool = False, full_range: bool = False) -> None:
    """Writes the clip as 4:2:0 Y4M; chroma is constant mid-grey. ``shift_to_8`` writes a 10-bit clip as ``>> 2``."""
    out_bits = 8 if shift_to_8 else bits
    chroma = (1 << (out_bits - 1)).to_bytes(2 if out_bits > 8 else 1, "little")
    pix = "420p10" if out_bits == 10 else "420"
    with path.open("wb") as f:
        f.write(
            f"YUV4MPEG2 W{WIDTH} H{HEIGHT} F25:1 Ip A1:1 C{pix}{' XCOLORRANGE=FULL' if full_range else ''}\n".encode()
        )
        for t in range(FRAMES):
            y = luma(clip, bits, t)
            if shift_to_8:
                y = y >> (bits - 8)
            f.write(b"FRAME\n")
            f.write(y.astype("<u2" if out_bits > 8 else "u1").tobytes())
            f.write(chroma * (WIDTH // 2 * (HEIGHT // 2) * 2))
