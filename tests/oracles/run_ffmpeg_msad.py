#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""MSAD oracle runner (WI-3.318 acceptance test 2): per-frame mean absolute difference of a distorted/reference pair
from FFmpeg's ``msad`` filter.

    run_ffmpeg_msad.py --ref REF --dist DIST [--size WxH --pix-fmt yuv420p] [--ffmpeg PATH] -o OUT.json

REF and DIST are Y4M files, or raw YUV files when --size is given. OUT.json:
``{"ffmpeg_version": str, "frames": [{"i": n, "y": .., "u": .., "v": .., "avg": ..}]}``. The filter normalises by
the largest sample value, so the numbers are in [0, 1] and are what the example plugin ovt-metric-example returns
(it is written from that definition, not ported from FFmpeg). FFmpeg prints six decimals, far below the 1e-4
tolerance of the test. The output is core/tests/metrics/golden/msad_netflix_src01_576x324.json; the checked-in copy
was made with FFmpeg 6.1.1 on the ``netflix_src01_hrc00/01_576x324`` corpus pair.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def run_msad(
    ffmpeg: str, ref: Path, dist: Path, raw: list[str]
) -> tuple[str, list[dict[str, float]]]:
    with tempfile.TemporaryDirectory() as tmp:
        meta = Path(tmp) / "msad.txt"
        # input 0 = distorted ("main"), input 1 = reference.
        cmd = [
            ffmpeg,
            "-nostdin",
            "-v",
            "error",
            *raw,
            "-i",
            str(dist),
            *raw,
            "-i",
            str(ref),
        ]
        cmd += [
            "-lavfi",
            f"[0:v][1:v]msad,metadata=print:file={meta}",
            "-f",
            "null",
            "-",
        ]
        subprocess.run(cmd, check=True)
        version = subprocess.run(
            [ffmpeg, "-version"], check=True, capture_output=True, text=True
        ).stdout.splitlines()[0]
        frames: list[dict[str, float]] = []
        for line in meta.read_text().splitlines():
            m = re.fullmatch(r"lavfi\.msad\.msad(?:\.([YUV])|_avg)=(\S+)", line)
            if not m:
                continue
            key = (m.group(1) or "avg").lower()
            if key == "y":
                frames.append({})
            frames[-1][key] = float(m.group(2))
        return version, frames


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--ref", type=Path, required=True)
    ap.add_argument("--dist", type=Path, required=True)
    ap.add_argument("--size", help="WxH of raw YUV inputs")
    ap.add_argument("--pix-fmt", default="yuv420p")
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args()

    raw = (
        ["-f", "rawvideo", "-pix_fmt", args.pix_fmt, "-s", args.size]
        if args.size
        else []
    )
    version, frames = run_msad(args.ffmpeg, args.ref, args.dist, raw)
    out = {
        "ffmpeg_version": re.sub(r"\s+Copyright.*", "", version),
        "frames": [{"i": i, **f} for i, f in enumerate(frames)],
    }
    args.output.write_text(json.dumps(out, indent=1, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
