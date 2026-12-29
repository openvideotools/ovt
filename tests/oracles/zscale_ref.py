#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""FFmpeg ``zscale`` goldens of the metrics normalisation stage (chapter 14 §14.12, WI-3.592 acceptance test 1).

    zscale_ref.py pq-linear [--ffmpeg PATH] -o core/tests/metrics/golden/pq10_linear_zscale.json.gz

``pq-linear`` pipes a 64×36 10-bit limited-range BT.2020 non-constant-luminance 4:4:4 PQ picture (``fixture()``)
through ``ffmpeg -vf zscale=t=linear:npl=100,format=gbrpf32le`` and stores the input codes and the R, G, B planes
FFmpeg returns. 4:4:4 keeps the chroma resampler out of the comparison: the working-domain conversion of OVT
(§9.2.5 (c), own kernels) and zimg then differ only in matrix, EOTF and float rounding. ``npl=100`` makes 1.0 of the
FFmpeg output mean 100 cd/m²; OVT's ``LinearLight`` is in cd/m², so the test divides by 100.

The code values (Y' 64…703, Cb and Cr within ±64 of 512) keep the picture below about 2 600 cd/m². zscale is the
cross-check of acceptance test 1, at 1e-4 in normalised units (1.0 = 10 000 cd/m², §9.2.5): zimg's PQ EOTF is itself
off by up to 4.4e-5 relative from exact math (spec question #1536), so the 1e-5 limit is against exact double-precision
math, computed in the test. The golden records the FFmpeg version it was made with. The pinned oracle FFmpeg of
tests/oracles/ORACLE_VERSIONS.md is built without libzimg, so the checked-in copy was made with the Ubuntu 24.04
FFmpeg 6.1.1; the libzimg version (3.0.5) is read at generation time and stored in the file as ``zimg_version``.

Needs numpy (tools/requirements-test.txt).
"""

from __future__ import annotations

import argparse
import gzip
import json
import subprocess
import sys
from pathlib import Path

import numpy as np

WIDTH = 64
HEIGHT = 36
NPL = 100.0


def fixture() -> np.ndarray:
    """(3, H·W) 10-bit codes: Y' sweeps 64…703 in steps of 13 (mod 640); Cb and Cr wander within ±64 of 512."""
    i = np.arange(WIDTH * HEIGHT)
    y = 64 + (13 * i) % 640
    cb = 512 + ((101 * i) % 129) - 64
    cr = 512 + ((59 * i) % 129) - 64
    return np.stack([y, cb, cr]).astype(np.uint16)


def zscale_run(ffmpeg: str, vf: str, codes: np.ndarray) -> np.ndarray:
    cmd = [
        ffmpeg,
        "-hide_banner",
        "-loglevel",
        "error",
        "-f",
        "rawvideo",
        "-pix_fmt",
        "yuv444p10le",
    ]
    cmd += [
        "-colorspace",
        "bt2020nc",
        "-color_primaries",
        "bt2020",
        "-color_trc",
        "smpte2084",
        "-color_range",
        "tv",
    ]
    cmd += ["-s", f"{WIDTH}x{HEIGHT}", "-i", "-", "-vf", vf, "-f", "rawvideo", "-"]
    out = subprocess.run(cmd, input=codes.astype("<u2").tobytes(), capture_output=True, check=True).stdout
    return np.frombuffer(out, dtype="<f4").reshape(3, WIDTH * HEIGHT)  # gbrpf32le: planes G, B, R


def zimg_version() -> str:
    """The libzimg the FFmpeg zscale filter ran on: pkg-config, else dpkg; 'unknown' when neither knows."""
    for cmd in (["pkg-config", "--modversion", "zimg"], ["dpkg-query", "-W", "-f", "${Version}", "libzimg2"]):
        try:
            out = subprocess.run(cmd, capture_output=True, check=True, text=True).stdout.strip()
        except (OSError, subprocess.CalledProcessError):
            continue
        if out:
            return out
    return "unknown"


def pq_linear_golden(ffmpeg: str) -> dict:
    codes = fixture()
    planes = zscale_run(ffmpeg, f"zscale=t=linear:npl={NPL:g},format=gbrpf32le", codes)
    version = subprocess.run([ffmpeg, "-hide_banner", "-version"], capture_output=True, check=True, text=True)
    return {
        "generator": "tests/oracles/zscale_ref.py pq-linear",
        "ffmpeg_version": version.stdout.splitlines()[0],
        "zimg_version": zimg_version(),
        "filter": f"zscale=t=linear:npl={NPL:g},format=gbrpf32le",
        "npl": NPL,
        "width": WIDTH,
        "height": HEIGHT,
        "codes": [c.tolist() for c in codes],  # Y', Cb, Cr
        "r": [float(f"{v:.9g}") for v in planes[2]],
        "g": [float(f"{v:.9g}") for v in planes[0]],
        "b": [float(f"{v:.9g}") for v in planes[1]],
    }


def write_gz(path: Path, doc: dict) -> None:
    text = json.dumps(doc, separators=(",", ":")) + "\n"
    with (
        path.open("wb") as fh,
        gzip.GzipFile(filename="", mode="wb", fileobj=fh, mtime=0) as f,
    ):
        f.write(text.encode())


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pq-linear")
    p.add_argument("--ffmpeg", default="ffmpeg")
    p.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args(argv)
    write_gz(args.output, pq_linear_golden(args.ffmpeg))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
