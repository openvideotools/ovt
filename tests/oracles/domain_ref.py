#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Double-precision reference of the metrics working-domain conversions (chapter 9 §9.2.5 (c)-(f), WI-3.303).

    domain_ref.py ictcp -o core/tests/metrics/golden/ictcp_domain_ref.json.gz
    domain_ref.py cl-pu21 -o core/tests/metrics/golden/pu21_cl_domain_ref.json
    domain_ref.py anchors

``ictcp`` converts ``COUNT`` pseudo-random linear BT.2020 R,G,B triples (absolute cd/m²) to ICtCp and writes them
gzip-compressed (acceptance test 4; core/tests/metrics/test_metrics_domain.cpp reads the file). The triples come from
splitmix64 seeded with ``SEED``: each channel is ``10^(-3 + 7·u)`` cd/m², ``u = (z >> 11)·2^-53``, so the values
cover 0.001 … 10 000 cd/m² evenly in log space. The C++ test regenerates the same triples with the same generator.

``cl-pu21`` takes the fixed 10-bit limited-range Y'CbCr triples of ``CL_CODES`` as a matrix-10 (BT.2020 constant
luminance) picture with transfer 14 and primaries 9 and writes the PU21 planes the normaliser must deliver
(WI-3.303b acceptance test 2; core/tests/metrics/test_pipeline_domain.cpp reads the file). The chain mirrors the
documented behaviour of zimg 3.0 (src/zimg/colorspace): the constant-luminance decode of ITU-R BT.2020-2 Table 4
(E'B − E'Y and E'R − E'Y scaled by 2·N or 2·P, N = OETF(1 − K), P = 1 − OETF(K)) to scene-linear R, B and Y through
the inverse BT.709 OETF, G = (Y − Kr·R − Kb·B) / Kg, then the display-referred re-encode of the float R'G'B'
destination with the inverse BT.1886 EOTF x^(1/2.4) (negative values to 0). OVT then clamps R'G'B' to [0, 1],
applies the BT.1886 EOTF of the resolved ``bt1886_100`` display model (Lw = 100, Lb = 0.1 cd/m², §9.2.5 (c)) and
PU21 per channel.

``anchors`` prints the values acceptance tests 1-3 assert (PQ 0.5081, HLG 0.75 at 1000 nits, the PU21 anchors).

Formulas are written out from the standards, independently of the C++ code: SMPTE ST 2084, ITU-R BT.2100-2
Tables 5 and 7, and the PU21 banding_glare curve of Mantiuk & Azimi (PCS 2021) with the outer max(·, 0) (#1313).
Needs numpy (tools/requirements-test.txt).
"""

from __future__ import annotations

import argparse
import gzip
import json
import math
import sys
from pathlib import Path

import numpy as np

SEED = 0x0D0A1303
COUNT = 10000
MASK = (1 << 64) - 1

M1, M2 = 2610 / 16384, 2523 / 4096 * 128
C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
HLG_A = 0.17883277
HLG_B = 1 - 4 * HLG_A
HLG_C = 0.5 - HLG_A * math.log(4 * HLG_A)
PU21 = [0.353487901, 0.3734658629, 8.277049286e-05, 0.9062562627, 0.09150303166, 0.9099517204, 596.3148142]
RGB_TO_LMS = np.array([[1688, 2146, 262], [683, 2951, 462], [99, 309, 3688]], dtype=np.float64) / 4096
LMS_TO_ICTCP = np.array([[2048, 2048, 0], [6610, -13613, 7003], [17933, -17390, -543]], dtype=np.float64) / 4096


def pq_eotf(e: np.ndarray) -> np.ndarray:
    p = np.power(np.clip(e, 0.0, 1.0), 1 / M2)
    return 10000.0 * np.power(np.maximum(p - C1, 0.0) / (C2 - C3 * p), 1 / M1)


def pq_inverse(nits: np.ndarray) -> np.ndarray:
    y = np.power(np.maximum(nits, 0.0) / 10000.0, M1)
    return np.power((C1 + C2 * y) / (1 + C3 * y), M2)


def hlg_grey_nits(e: float, lw: float, lb: float = 0.0) -> float:
    """Displayed luminance of an achromatic HLG signal E' (inverse OETF, then the OOTF with Ys = E)."""
    s = e * e / 3 if e <= 0.5 else (math.exp((e - HLG_C) / HLG_A) + HLG_B) / 12
    gamma = 1.2 + 0.42 * math.log10(lw / 1000)
    return (lw - lb) * s**gamma + lb


def pu21(nits: np.ndarray) -> np.ndarray:
    p = PU21
    y = np.clip(nits, 0.005, 10000.0)
    v = p[6] * (np.power((p[0] + p[1] * y ** p[3]) / (1 + p[2] * y ** p[3]), p[4]) - p[5])
    return np.maximum(v, 0.0)


def ictcp(rgb: np.ndarray) -> np.ndarray:
    """rgb: (N, 3) linear BT.2020 cd/m² -> (N, 3) I, Ct, Cp."""
    lms = np.maximum(rgb, 0.0) @ RGB_TO_LMS.T
    return pq_inverse(lms) @ LMS_TO_ICTCP.T


def random_triples(count: int = COUNT, seed: int = SEED) -> np.ndarray:
    state = seed
    out = np.empty(count * 3, dtype=np.float64)
    for i in range(count * 3):
        state = (state + 0x9E3779B97F4A7C15) & MASK
        z = state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        z ^= z >> 31
        out[i] = 10.0 ** (-3.0 + 7.0 * ((z >> 11) * 2.0**-53))
    return out.reshape(count, 3)


def golden() -> dict:
    values = ictcp(random_triples())
    return {
        "generator": "tests/oracles/domain_ref.py ictcp",
        "seed": SEED,
        "count": COUNT,
        "ictcp": [[float(f"{v:.9g}") for v in row] for row in values],
    }


# WI-3.303b AT2: a matrix-10 (BT.2020 constant luminance) reference, 10-bit limited range, transfer 14.
CL_CODES = [
    (64, 512, 512),
    (940, 512, 512),
    (502, 512, 512),
    (300, 400, 600),
    (300, 600, 400),
    (700, 450, 450),
    (700, 580, 560),
    (200, 520, 700),
    (200, 700, 520),
    (800, 300, 512),
    (800, 512, 300),
    (450, 380, 380),
    (600, 650, 640),
    (350, 512, 900),
    (350, 900, 512),
    (880, 470, 530),
]
KR_2020 = 0.2627
KB_2020 = 0.0593
REC709_ALPHA = 1.09929682680944  # zimg's REC709_ALPHA / REC709_BETA (src/zimg/colorspace/gamma.cpp)
REC709_BETA = 0.018053968510807


def rec709_oetf(x: float) -> float:
    x = max(x, 0.0)
    return x * 4.5 if x < REC709_BETA else REC709_ALPHA * x**0.45 - (REC709_ALPHA - 1.0)


def rec709_inverse_oetf(x: float) -> float:
    x = max(x, 0.0)
    return x / 4.5 if x < 4.5 * REC709_BETA else ((x + (REC709_ALPHA - 1.0)) / REC709_ALPHA) ** (1.0 / 0.45)


def bt1886(e: float, lw: float = 100.0, lb: float = 0.1) -> float:
    a = (lw ** (1 / 2.4) - lb ** (1 / 2.4)) ** 2.4
    b = lb ** (1 / 2.4) / (lw ** (1 / 2.4) - lb ** (1 / 2.4))
    return a * max(e + b, 0.0) ** 2.4


def cl_rgb_prime(y_code: int, cb_code: int, cr_code: int) -> tuple[float, float, float]:
    y = (y_code - 64) / 876.0
    u = (cb_code - 512) / 896.0
    v = (cr_code - 512) / 896.0
    kg = 1.0 - KR_2020 - KB_2020
    nb, pb = rec709_oetf(1.0 - KB_2020), 1.0 - rec709_oetf(KB_2020)
    nr, pr = rec709_oetf(1.0 - KR_2020), 1.0 - rec709_oetf(KR_2020)
    b = rec709_inverse_oetf(y + u * 2.0 * (nb if u < 0 else pb))
    r = rec709_inverse_oetf(y + v * 2.0 * (nr if v < 0 else pr))
    lin_y = rec709_inverse_oetf(y)
    g = (lin_y - KR_2020 * r - KB_2020 * b) / kg
    enc = [0.0 if c < 0 else c ** (1.0 / 2.4) for c in (r, g, b)]
    return (enc[0], enc[1], enc[2])


def cl_golden() -> dict:
    rows = []
    for code in CL_CODES:
        rgb = cl_rgb_prime(*code)
        rows.append([float(f"{float(pu21(np.float64(bt1886(min(max(c, 0.0), 1.0))))):.9g}") for c in rgb])
    return {
        "generator": "tests/oracles/domain_ref.py cl-pu21",
        "codes": [list(c) for c in CL_CODES],
        "pu21": rows,
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("ictcp")
    g.add_argument("-o", "--output", type=Path, required=True)
    c = sub.add_parser("cl-pu21")
    c.add_argument("-o", "--output", type=Path, required=True)
    sub.add_parser("anchors")
    args = ap.parse_args(argv)
    if args.cmd == "cl-pu21":
        args.output.write_text(json.dumps(cl_golden(), separators=(",", ":")) + "\n")
        return 0
    if args.cmd == "ictcp":
        text = json.dumps(golden(), separators=(",", ":")) + "\n"
        with gzip.GzipFile(filename="", mode="wb", fileobj=args.output.open("wb"), mtime=0) as f:
            f.write(text.encode())
        return 0
    print(f"pq_eotf(0.5081) = {float(pq_eotf(np.float64(0.5081))):.6f} cd/m2")
    print(f"hlg(0.75, Lw=1000) = {hlg_grey_nits(0.75, 1000.0):.6f} cd/m2")
    for y in (0.005, 100.0, 10000.0):
        print(f"pu21({y}) = {float(pu21(np.float64(y))):.6f}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
