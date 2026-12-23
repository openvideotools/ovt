#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Double-precision reference of the metrics working-domain conversions (chapter 9 §9.2.5 (c)-(f), WI-3.303).

    domain_ref.py ictcp -o core/tests/metrics/golden/ictcp_domain_ref.json.gz
    domain_ref.py anchors

``ictcp`` converts ``COUNT`` pseudo-random linear BT.2020 R,G,B triples (absolute cd/m²) to ICtCp and writes them
gzip-compressed (acceptance test 4; core/tests/metrics/test_metrics_domain.cpp reads the file). The triples come from
splitmix64 seeded with ``SEED``: each channel is ``10^(-3 + 7·u)`` cd/m², ``u = (z >> 11)·2^-53``, so the values
cover 0.001 … 10 000 cd/m² evenly in log space. The C++ test regenerates the same triples with the same generator.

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


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("ictcp")
    g.add_argument("-o", "--output", type=Path, required=True)
    sub.add_parser("anchors")
    args = ap.parse_args(argv)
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
