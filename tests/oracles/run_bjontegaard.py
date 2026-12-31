#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""FAU-LMS ``bjontegaard`` oracle of the BD-rate maths (chapter 9 §9.8.4, WI-3.313 acceptance test 1).

    run_bjontegaard.py -o core/tests/metrics/golden/bd/bd_cases.json

Runs ``bjontegaard.bd_rate`` and ``bjontegaard.bd_psnr`` (``min_overlap=0``, ``require_matching_points=False``) for
the interpolators ``cubic``, ``pchip`` and ``akima`` over a fixed set of rate-distortion curve pairs and writes the
inputs with the oracle's values. The curves are generated here from a seeded formula (no data files, so the run is
repeatable): 12 four-point pairs in the shape of the AOM AWCY runs (4 quantisers, geometric bit rates, a quality that
is concave in log-rate, a test curve with a gain of 0 to 12 %), 6 pairs of 5 to 8 points, a 3-point and a 2-point
pair, and pairs of different lengths. The OVT code runs ``akima`` with fewer than five points as ``pchip`` (§9.8.4
step 1), so a set of fewer than five points records only the interpolators OVT runs as themselves (``cubic`` needs
four, ``pchip`` two).
"""

from __future__ import annotations

import argparse
import json
import math
import random
import sys
from pathlib import Path

import bjontegaard as bd
import numpy as np
import scipy

METHODS = ("cubic", "pchip", "akima")


def curve(
    rng: random.Random,
    n: int,
    base_kbps: float,
    q0: float,
    slope: float,
    bend: float,
    gain: float,
) -> list:
    """`n` points: bit rates grow geometrically from `base_kbps`, quality is concave in log10(rate)."""
    step = rng.uniform(1.6, 2.2)
    pts = []
    for i in range(n):
        rate = base_kbps * step**i * (1.0 - gain)
        lr = math.log10(rate / base_kbps)
        q = q0 + slope * lr - bend * lr * lr + rng.uniform(-0.04, 0.04)
        pts.append([round(rate, 3), round(q, 4)])
    return pts


def make_cases() -> list[dict]:
    rng = random.Random(20261226)
    cases = []
    for i in range(12):
        q0 = rng.uniform(30.0, 38.0)
        slope = rng.uniform(9.0, 14.0)
        bend = rng.uniform(0.5, 2.5)
        base = rng.uniform(150.0, 1500.0)
        gain = rng.uniform(0.0, 0.12)
        cases.append(
            {
                "id": f"awcy4_{i:02d}",
                "anchor": curve(rng, 4, base, q0, slope, bend, 0.0),
                "test": curve(
                    rng, 4, base, q0 + rng.uniform(-0.1, 0.1), slope, bend, gain
                ),
            }
        )
    for i, n in enumerate((5, 5, 6, 7, 8, 8)):
        q0 = rng.uniform(28.0, 36.0)
        slope = rng.uniform(8.0, 13.0)
        bend = rng.uniform(0.3, 2.0)
        base = rng.uniform(100.0, 800.0)
        cases.append(
            {
                "id": f"n{n}_{i:02d}",
                "anchor": curve(rng, n, base, q0, slope, bend, 0.0),
                "test": curve(rng, n, base, q0, slope, bend, rng.uniform(0.02, 0.2)),
            }
        )
    base = 400.0
    cases.append(
        {
            "id": "unequal_5_7",
            "anchor": curve(rng, 5, base, 33.0, 10.0, 1.0, 0.0),
            "test": curve(rng, 7, base * 0.9, 33.2, 10.4, 1.1, 0.05),
        }
    )
    cases.append(
        {
            "id": "unequal_4_6",
            "anchor": curve(rng, 4, base, 34.0, 11.0, 1.2, 0.0),
            "test": curve(rng, 6, base, 34.1, 11.0, 1.2, 0.08),
        }
    )
    cases.append(
        {
            "id": "three_points",
            "anchor": curve(rng, 3, base, 32.0, 9.0, 0.8, 0.0),
            "test": curve(rng, 3, base, 32.0, 9.0, 0.8, 0.1),
        }
    )
    cases.append(
        {
            "id": "two_points",
            "anchor": [[500.0, 33.0], [1000.0, 36.5]],
            "test": [[450.0, 33.2], [900.0, 36.6]],
        }
    )
    # A curve whose PCHIP end rule clamps (a flat top: quality saturates).
    cases.append(
        {
            "id": "flat_top_pchip",
            "anchor": [
                [300.0, 30.0],
                [600.0, 34.0],
                [1200.0, 36.0],
                [2400.0, 36.4],
                [4800.0, 36.5],
            ],
            "test": [
                [280.0, 30.5],
                [560.0, 34.2],
                [1100.0, 36.1],
                [2200.0, 36.5],
                [4400.0, 36.6],
            ],
        }
    )
    return cases


def run(case: dict) -> dict:
    ra, da = (np.array([p[i] for p in case["anchor"]]) for i in (0, 1))
    rt, dt = (np.array([p[i] for p in case["test"]]) for i in (0, 1))
    n_min = min(len(ra), len(rt))
    methods = {}
    for m in METHODS:
        if m == "cubic" and n_min < 4:
            continue
        if m == "akima" and n_min < 5:
            continue  # OVT runs akima with fewer than five points as pchip
        methods[m] = {
            "bd_rate_percent": float(
                bd.bd_rate(
                    ra, da, rt, dt, m, require_matching_points=False, min_overlap=0
                )
            ),
            "bd_quality": float(
                bd.bd_psnr(
                    ra, da, rt, dt, m, require_matching_points=False, min_overlap=0
                )
            ),
        }
    return {**case, "methods": methods}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()
    cases = [run(c) for c in make_cases()]
    doc = {
        "oracle": {
            "bjontegaard": getattr(bd, "__version__", "1.3.0"),
            "numpy": np.__version__,
            "scipy": scipy.__version__,
            "min_overlap": 0,
        },
        "cases": cases,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(doc, indent=1, sort_keys=True) + "\n")
    print(f"{args.output}: {len(cases)} cases", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
