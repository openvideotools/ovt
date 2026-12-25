#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Double-precision reference of the de_itp metric (ΔE-ITP, ITU-R BT.2124; chapter 9 §9.4.10, WI-4.301).

    de_itp_ref.py offset -o core/tests/metrics/golden/de_itp_offset_ref.json

``offset`` builds the 10-bit limited-range BT.2020 (matrix 9, primaries 9) PQ 4:4:4 picture of ``pattern()`` and a
copy whose luma codes are one higher, and writes the per-frame ``mean``, ``p95`` and ``max`` of ΔE-ITP between them
(acceptance test 3; core/tests/metrics/test_metrics_hdr.cpp builds the same pair and reads the file). The display
model is ``pq_1000`` without clipping, so the PQ EOTF alone gives absolute light (§9.2.5 (c)).

The chain is written out from the standards, independently of the C++ code: the ITU-T H.273 limited-range equations
with Y' clamped to [0, 1] and Cb, Cr to [-0.5, 0.5] (§9.2.5 (a); the pattern's luma 940 + 1 = 941 exceeds the nominal
range), the BT.2020 non-constant-luminance matrix (Kr = 0.2627, Kb = 0.0593), R'G'B' clamped to [0, 1], the SMPTE ST 2084
EOTF, the ITU-R BT.2100-2 Table 7 LMS and ICtCp matrices with the inverse PQ EOTF, and BT.2124 Eq. 1,
ΔE = 720·sqrt(ΔI² + (0.5·ΔCt)² + ΔCp²). p95 is NumPy's default ``linear`` percentile (chapter 9 §9.8).
Needs numpy (tools/requirements-test.txt).
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

WIDTH, HEIGHT = 64, 32
M1, M2 = 2610 / 16384, 2523 / 4096 * 128
C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
KR, KB = 0.2627, 0.0593
RGB_TO_LMS = np.array([[1688, 2146, 262], [683, 2951, 462], [99, 309, 3688]], dtype=np.float64) / 4096
LMS_TO_ICTCP = np.array([[2048, 2048, 0], [6610, -13613, 7003], [17933, -17390, -543]], dtype=np.float64) / 4096


def pattern() -> np.ndarray:
    """(H, W, 3) Y', Cb, Cr codes: Y' = 64 + (29x + 53y) mod 877, Cb = 412 + (13x + 3y) mod 201,
    Cr = 412 + (5x + 11y) mod 201."""
    y, x = np.mgrid[0:HEIGHT, 0:WIDTH]
    luma = 64 + (29 * x + 53 * y) % 877
    cb = 412 + (13 * x + 3 * y) % 201
    cr = 412 + (5 * x + 11 * y) % 201
    return np.stack([luma, cb, cr], axis=2).astype(np.float64)


def pq_eotf(e: np.ndarray) -> np.ndarray:
    p = np.power(np.clip(e, 0.0, 1.0), 1 / M2)
    return 10000.0 * np.power(np.maximum(p - C1, 0.0) / (C2 - C3 * p), 1 / M1)


def pq_inverse(nits: np.ndarray) -> np.ndarray:
    y = np.power(np.maximum(nits, 0.0) / 10000.0, M1)
    return np.power((C1 + C2 * y) / (1 + C3 * y), M2)


def ictcp(codes: np.ndarray) -> np.ndarray:
    """(H, W, 3) 10-bit limited Y'CbCr codes → (H, W, 3) I, Ct, Cp."""
    yp = np.clip((codes[..., 0] - 64) / 876, 0.0, 1.0)
    cb = np.clip((codes[..., 1] - 512) / 896, -0.5, 0.5)
    cr = np.clip((codes[..., 2] - 512) / 896, -0.5, 0.5)
    r = yp + 2 * (1 - KR) * cr
    b = yp + 2 * (1 - KB) * cb
    g = (yp - KR * r - KB * b) / (1 - KR - KB)
    rgb = pq_eotf(np.clip(np.stack([r, g, b], axis=-1), 0.0, 1.0))
    lms = rgb @ RGB_TO_LMS.T
    return pq_inverse(lms) @ LMS_TO_ICTCP.T


def delta_e(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    d = a - b
    return 720.0 * np.sqrt(d[..., 0] ** 2 + (0.5 * d[..., 1]) ** 2 + d[..., 2] ** 2)


def offset_golden() -> dict:
    ref = pattern()
    dist = ref.copy()
    dist[..., 0] += 1
    de = delta_e(ictcp(ref), ictcp(dist)).ravel()
    return {
        "width": WIDTH,
        "height": HEIGHT,
        "mean": float(np.mean(de)),
        "p95": float(np.percentile(de, 95)),
        "max": float(np.max(de)),
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    o = sub.add_parser("offset")
    o.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args(argv)
    args.output.write_text(json.dumps(offset_golden(), indent=1, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
