#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Double-precision reference of the metrics working-domain conversions (chapter 9 §9.2.5 (c)-(f), WI-3.303).

    domain_ref.py ictcp -o core/tests/metrics/golden/ictcp_domain_ref.json.gz
    domain_ref.py cl-pu21 -o core/tests/metrics/golden/pu21_cl_domain_ref.json
    domain_ref.py model_rgb -o core/tests/metrics/golden/model_rgb_domain_ref.json.gz
    domain_ref.py rgb24-ffmpeg [--ffmpeg PATH] -o core/tests/metrics/golden/model_rgb_bt709_rgb24_ffmpeg.json.gz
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

``model_rgb`` (WI-3.303c acceptance test 3; core/tests/metrics/test_metrics_model_rgb.cpp reads the file) draws
``COUNT`` 10-bit limited-range Y'CbCr triples (BT.2020 non-constant luminance, matrix 9, primaries 9) from splitmix64
seeded with ``MODEL_SEED`` (Y' = 64 + ⌊877·u⌋, Cb and Cr = 64 + ⌊897·u⌋) and writes their model_rgb values before
the 8-bit rounding, 255·E', once as PQ under the ``pq_1000`` display model and once as HLG under ``hlg_1000``
(§9.2.5 (g)): PQ-coded absolute light (HLG through the BT.2100 OOTF), the ITU-R BT.2390 §5.4.1 EETF from
[Lb, Lw] to [0, 100] cd/m² (KS = 1.5·maxLum − 0.5, E3 = E2 + minLum·(1 − E2)^4), the PQ EOTF, the BT.2020 → BT.709
matrix derived here from the ITU-R BT.709 and BT.2020 chromaticities, the clip to [0, 100] cd/m² and the inverse
BT.1886 EOTF with Lw = 100, Lb = 0, E' = (L/100)^(1/2.4).

``rgb24-ffmpeg`` (WI-3.303c acceptance test 1) pipes the 64×64 8-bit limited-range BT.709 4:4:4 fixture of
``rgb24_fixture`` through ``ffmpeg -vf scale=in_color_matrix=bt709:in_range=tv:flags=accurate_rnd,format=rgb24``
and stores the R, G, B codes with the FFmpeg version. The checked-in copy was made with the pinned FFmpeg n7.1.1 of
tests/oracles/ORACLE_VERSIONS.md (#1441; FFmpeg 6.1.1 gave the same codes). The test allows ±1 per code.

``anchors`` prints the values acceptance tests 1-3 assert (PQ 0.5081, HLG 0.75 at 1000 nits, the PU21 anchors).

Formulas are written out from the standards, independently of the C++ code: SMPTE ST 2084, ITU-R BT.2100-2
Tables 5 and 7, ITU-R BT.2390 §5.4.1, and the PU21 banding_glare curve of Mantiuk & Azimi (PCS 2021) with the outer max(·, 0) (#1313).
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


def splitmix_units(n: int, seed: int) -> np.ndarray:
    """n values u = (z >> 11)·2^-53 ∈ [0, 1) of splitmix64 seeded with `seed`."""
    state = seed
    out = np.empty(n, dtype=np.float64)
    for i in range(n):
        state = (state + 0x9E3779B97F4A7C15) & MASK
        z = state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        z ^= z >> 31
        out[i] = (z >> 11) * 2.0**-53
    return out


def random_triples(count: int = COUNT, seed: int = SEED) -> np.ndarray:
    return (10.0 ** (-3.0 + 7.0 * splitmix_units(count * 3, seed))).reshape(count, 3)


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


# WI-3.303c: the model_rgb domain (§9.2.5 (g)).
MODEL_SEED = 0x0D0A1305
PQ_1000 = {"preset": "pq_1000", "peak_nits": 1000.0, "black_nits": 0.005, "hlg_gamma": 1.2}
HLG_1000 = {"preset": "hlg_1000", "peak_nits": 1000.0, "black_nits": 0.0, "hlg_gamma": 1.2}
KR_709 = 0.2126
KB_709 = 0.0722
D65 = (0.3127, 0.3290)
PRIM_709 = ((0.640, 0.330), (0.300, 0.600), (0.150, 0.060))
PRIM_2020 = ((0.708, 0.292), (0.170, 0.797), (0.131, 0.046))


def rgb_to_xyz(prim: tuple, white: tuple = D65) -> np.ndarray:
    """The normalised primary matrix of SMPTE RP 177 from xy chromaticities."""
    xyz = np.array([[x / y, 1.0, (1 - x - y) / y] for x, y in prim]).T
    w = np.array([white[0] / white[1], 1.0, (1 - white[0] - white[1]) / white[1]])
    return xyz * np.linalg.solve(xyz, w)


M_2020_TO_709 = np.linalg.solve(rgb_to_xyz(PRIM_709), rgb_to_xyz(PRIM_2020))


def ycbcr_limited_to_rgb(codes: np.ndarray, kr: float, kb: float, bits: int = 10) -> np.ndarray:
    """(N, 3) limited-range Y'CbCr codes → (N, 3) R'G'B' clamped to [0, 1] (ITU-T H.273 equations)."""
    s = float(1 << (bits - 8))
    y = (codes[:, 0] - 16 * s) / (219 * s)
    cb = (codes[:, 1] - 128 * s) / (224 * s)
    cr = (codes[:, 2] - 128 * s) / (224 * s)
    r = y + 2 * (1 - kr) * cr
    b = y + 2 * (1 - kb) * cb
    g = (y - kr * r - kb * b) / (1 - kr - kb)
    return np.clip(np.stack([r, g, b], axis=1), 0.0, 1.0)


def hlg_inverse_oetf(e: np.ndarray) -> np.ndarray:
    return np.where(e <= 0.5, e * e / 3, (np.exp((e - HLG_C) / HLG_A) + HLG_B) / 12)


def bt2390_eetf(e: np.ndarray, src_black: float, src_peak: float, dst_black: float, dst_peak: float) -> np.ndarray:
    """ITU-R BT.2390 §5.4.1 on PQ code values, from [src_black, src_peak] to [dst_black, dst_peak] cd/m²."""
    lo = float(pq_inverse(np.float64(src_black)))
    span = float(pq_inverse(np.float64(src_peak))) - lo
    min_lum = (float(pq_inverse(np.float64(dst_black))) - lo) / span
    max_lum = (float(pq_inverse(np.float64(dst_peak))) - lo) / span
    ks = 1.5 * max_lum - 0.5
    e1 = np.clip((e - lo) / span, 0.0, 1.0)
    t = (e1 - ks) / (1 - ks)
    spline = (2 * t**3 - 3 * t**2 + 1) * ks + (t**3 - 2 * t**2 + t) * (1 - ks) + (-2 * t**3 + 3 * t**2) * max_lum
    e2 = np.where(e1 < ks, e1, spline)
    e3 = e2 + min_lum * (1 - e2) ** 4
    return e3 * span + lo


def model_rgb_hdr(rgb_prime: np.ndarray, transfer: str, model: dict) -> np.ndarray:
    """(N, 3) BT.2020 R'G'B' of a PQ or HLG signal → (N, 3) 255·E' of BT.709 R'G'B' (before rounding)."""
    if transfer == "pq":
        pq = rgb_prime
    else:
        e = hlg_inverse_oetf(rgb_prime)
        ys = e @ np.array([KR_2020, 1 - KR_2020 - KB_2020, KB_2020])
        lw, lb = model["peak_nits"], model["black_nits"]
        nits = (lw - lb) * np.power(ys, model["hlg_gamma"] - 1)[:, None] * e + lb
        pq = pq_inverse(nits)
    mapped = bt2390_eetf(pq, model["black_nits"], model["peak_nits"], 0.0, 100.0)
    lin = pq_eotf(mapped) @ M_2020_TO_709.T
    return 255.0 * np.power(np.clip(lin / 100.0, 0.0, 1.0), 1 / 2.4)


def model_rgb_codes(count: int = COUNT, seed: int = MODEL_SEED) -> np.ndarray:
    u = splitmix_units(count * 3, seed).reshape(count, 3)
    return np.floor(u * np.array([877.0, 897.0, 897.0])) + np.array([64.0, 64.0, 64.0])


def model_rgb_golden() -> dict:
    codes = model_rgb_codes()
    rgb = ycbcr_limited_to_rgb(codes, KR_2020, KB_2020)
    out = {"generator": "tests/oracles/domain_ref.py model_rgb", "seed": MODEL_SEED, "count": COUNT}
    for name, model in (("pq", PQ_1000), ("hlg", HLG_1000)):
        out[f"{name}_model"] = model
        out[name] = [[float(f"{v:.6f}") for v in row] for row in model_rgb_hdr(rgb, name, model)]
    return out


RGB24_W = 64
RGB24_H = 64


def rgb24_fixture() -> np.ndarray:
    """(H·W, 3) 8-bit limited-range Y'CbCr: Y' = 16 + 37·i mod 220, Cb = 16 + 101·i mod 225, Cr = 16 + 59·i mod 225."""
    i = np.arange(RGB24_W * RGB24_H)
    return np.stack([16 + (37 * i) % 220, 16 + (101 * i) % 225, 16 + (59 * i) % 225], axis=1).astype(np.uint8)


def rgb24_golden(ffmpeg: str) -> dict:
    import subprocess

    planar = np.ascontiguousarray(rgb24_fixture().T).tobytes()  # yuv444p: Y plane, then Cb, then Cr
    cmd = [ffmpeg, "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "yuv444p", "-s"]
    cmd += [f"{RGB24_W}x{RGB24_H}", "-i", "-", "-vf"]
    cmd += ["scale=in_color_matrix=bt709:in_range=tv:flags=accurate_rnd,format=rgb24", "-f", "rawvideo", "-"]
    rgb = subprocess.run(cmd, input=planar, capture_output=True, check=True).stdout
    version = subprocess.run([ffmpeg, "-hide_banner", "-version"], capture_output=True, check=True, text=True)
    return {
        "generator": "tests/oracles/domain_ref.py rgb24-ffmpeg",
        "ffmpeg_version": version.stdout.splitlines()[0],
        "width": RGB24_W,
        "height": RGB24_H,
        "rgb24": list(rgb),
    }


def write_gz(path: Path, doc: dict) -> None:
    text = json.dumps(doc, separators=(",", ":")) + "\n"
    with gzip.GzipFile(filename="", mode="wb", fileobj=path.open("wb"), mtime=0) as f:
        f.write(text.encode())


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("ictcp")
    g.add_argument("-o", "--output", type=Path, required=True)
    c = sub.add_parser("cl-pu21")
    c.add_argument("-o", "--output", type=Path, required=True)
    m = sub.add_parser("model_rgb")
    m.add_argument("-o", "--output", type=Path, required=True)
    f = sub.add_parser("rgb24-ffmpeg")
    f.add_argument("--ffmpeg", default="ffmpeg")
    f.add_argument("-o", "--output", type=Path, required=True)
    sub.add_parser("anchors")
    args = ap.parse_args(argv)
    if args.cmd == "model_rgb":
        write_gz(args.output, model_rgb_golden())
        return 0
    if args.cmd == "rgb24-ffmpeg":
        write_gz(args.output, rgb24_golden(args.ffmpeg))
        return 0
    if args.cmd == "cl-pu21":
        args.output.write_text(json.dumps(cl_golden(), separators=(",", ":")) + "\n")
        return 0
    if args.cmd == "ictcp":
        write_gz(args.output, golden())
        return 0
    print(f"pq_eotf(0.5081) = {float(pq_eotf(np.float64(0.5081))):.6f} cd/m2")
    print(f"hlg(0.75, Lw=1000) = {hlg_grey_nits(0.75, 1000.0):.6f} cd/m2")
    for y in (0.005, 100.0, 10000.0):
        print(f"pu21({y}) = {float(pu21(np.float64(y))):.6f}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
