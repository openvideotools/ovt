#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""FFmpeg ``siti`` oracle of the 2008 definition (chapter 9 §9.4.9, WI-4.303 acceptance test 1).

    run_ffmpeg_siti.py [--ffmpeg PATH] -o core/tests/metrics/golden/si_ti_ffmpeg.json

Builds every ``*_2008`` case of siti_clips.py as Y4M and runs ``-vf siti=print_summary=1,metadata=print`` on it.
FFmpeg prints the per-frame SI/TI with 2 decimals and the sequence average / maximum / minimum with 6; the file keeps
both. FFmpeg reports TI = 0 for frame 0 and includes it in the TI average (OVT reports NaN there and averages frames
1..N-1), and it computes on the native sample values of a 10-bit clip, 4 times the 8-bit SI. The 10-bit case is
therefore fed to FFmpeg as the same picture shifted to 8 bits, which is what §9.4.9 defines for the 2008 definition.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import siti_clips as sc


def run_case(
    ffmpeg: str, tmp: Path, name: str, clip: str, bits: int
) -> dict[str, object]:
    y4m = tmp / f"{name}.y4m"
    sc.write_y4m(y4m, clip, bits, shift_to_8=True)
    proc = subprocess.run(
        [ffmpeg, "-nostdin", "-hide_banner", "-i", str(y4m), "-vf", "siti=print_summary=1,metadata=print:file=-",
         "-f", "null", "-"],
        check=True, capture_output=True, text=True,
    )  # fmt: skip
    si = [
        float(v)
        for v in re.findall(r"lavfi\.siti\.si=([-0-9.eE+naninf]+)", proc.stdout)
    ]
    ti = [
        float(v)
        for v in re.findall(r"lavfi\.siti\.ti=([-0-9.eE+naninf]+)", proc.stdout)
    ]
    # The filter prints a summary for every graph it flushes; the last one is the run's ("Total frames: 8").
    nums = [float(v) for v in re.findall(r"(?:Average|Max|Min): (\S+)", proc.stderr)][
        -6:
    ]
    if len(si) != sc.FRAMES or len(ti) != sc.FRAMES or len(nums) != 6:
        raise RuntimeError(f"{name}: unexpected FFmpeg output")
    return {
        "frames": [{"si": a, "ti": b} for a, b in zip(si, ti)],
        "summary": dict(
            zip(("si_avg", "si_max", "si_min", "ti_avg", "ti_max", "ti_min"), nums)
        ),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()
    version = subprocess.run(
        [args.ffmpeg, "-version"], check=True, capture_output=True, text=True
    ).stdout.splitlines()[0]
    cases: dict[str, object] = {}
    with tempfile.TemporaryDirectory() as tmp:
        for name, (clip, bits, transfer, full, definition, domain) in sc.CASES.items():
            if definition != "2008":
                continue
            result = run_case(args.ffmpeg, Path(tmp), name, clip, bits)
            cases[name] = {
                "clip": clip,
                "bits": bits,
                "definition": definition,
                **result,
            }
    args.output.write_text(
        json.dumps(
            {
                "ffmpeg_version": version,
                "width": sc.WIDTH,
                "height": sc.HEIGHT,
                "frames": sc.FRAMES,
                "cases": cases,
            },
            indent=1,
        )
        + "\n"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
