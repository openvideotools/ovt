#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Scene-detection oracle runner (chapter 9 §9.8.2, WI-3.311): the per-frame ``lavfi.scd.mafd`` and
``lavfi.scd.score`` values and the cut list of FFmpeg's ``scdet`` filter on the decoded frames of one clip.

    run_ffmpeg_scdet.py INPUT [--corpus ID] [--frames N] [--pix-fmt FMT] [--threshold T] [--ffmpeg PATH] -o OUT.json

The clip is decoded once to a temporary Y4M file (``ffmpeg -i INPUT [-frames:v N] -pix_fmt FMT -strict -1 -f
yuv4mpegpipe``; FMT defaults to the decoder's own format) and ``scdet=threshold=T`` (default 10, scdet's default)
runs on that Y4M with ``metadata=mode=print``, as §9.8.2 prescribes. The OVT test
(core/tests/metrics/test_metrics_scene_cut.cpp) decodes the same clip with the same command and feeds the frames to
core/src/metrics/pool/scene_cut.cpp.

OUT.json (the golden core/tests/metrics/golden/scdet/<ID>.json)::

    {"oracle": "ffmpeg n7.1.1 scdet", "threshold": 10.0,
     "input": {"corpus": ID, "file": NAME, "frames": N, "pix_fmt": FMT, "width": W, "height": H},
     "frames": [{"i": 0, "mafd": 0.0, "score": 0.0}, ...],   # FFmpeg prints both with %0.3f
     "cuts": [i, ...]}                                       # frames with lavfi.scd.time (score >= threshold)

Exit status: 0 done, 1 an ffmpeg step failed or its output did not parse.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def ffmpeg_version(ffmpeg: str) -> str:
    first = subprocess.run([ffmpeg, "-hide_banner", "-version"], check=True, capture_output=True, text=True).stdout
    m = re.match(r"ffmpeg version (\S+)", first)
    return m.group(1) if m else first.splitlines()[0]


def y4m_size(path: Path) -> tuple[int, int]:
    with path.open("rb") as fh:
        toks = fh.readline().decode("ascii").split()[1:]
    dims = {t[0]: int(t[1:]) for t in toks if t[0] in "WH"}
    return dims["W"], dims["H"]


def decoded_pix_fmt(ffmpeg: str, src: Path) -> str:
    probe = str(Path(ffmpeg).with_name("ffprobe")) if "/" in ffmpeg else "ffprobe"
    cmd = [probe, *"-v error -select_streams v:0 -show_entries stream=pix_fmt -of csv=p=0".split(), str(src)]
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout.split()[0]


def parse_metadata(text: str) -> list[dict[str, object]]:
    frames: list[dict[str, object]] = []
    cur: dict[str, object] | None = None
    for line in text.splitlines():
        if line.startswith("frame:"):
            cur = {"i": int(line.split()[0].split(":", 1)[1]), "cut": False}
            frames.append(cur)
        elif cur is not None and line.startswith("lavfi.scd.mafd="):
            cur["mafd"] = float(line.split("=", 1)[1])
        elif cur is not None and line.startswith("lavfi.scd.score="):
            cur["score"] = float(line.split("=", 1)[1])
        elif cur is not None and line.startswith("lavfi.scd.time="):
            cur["cut"] = True
    for k, f in enumerate(frames):
        if f["i"] != k or "mafd" not in f or "score" not in f:
            raise ValueError(f"unexpected scdet metadata at frame {k}: {f}")
    return frames


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("input", type=Path)
    ap.add_argument("--corpus", help="corpus id recorded in the output (default: the input's directory name)")
    ap.add_argument("--frames", type=int, help="decode only the first N frames")
    ap.add_argument("--pix-fmt", help="pixel format of the Y4M dump (default: the decoder's)")
    ap.add_argument("--threshold", type=float, default=10.0)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args()

    try:
        pix_fmt = args.pix_fmt or decoded_pix_fmt(args.ffmpeg, args.input)
        with tempfile.TemporaryDirectory() as tmp:
            y4m = Path(tmp) / "dump.y4m"
            meta = Path(tmp) / "scdet.txt"
            cmd = [args.ffmpeg, *"-hide_banner -nostdin -v error -y -i".split(), str(args.input)]
            if args.frames:
                cmd += ["-frames:v", str(args.frames)]
            subprocess.run([*cmd, "-pix_fmt", pix_fmt, *"-strict -1 -f yuv4mpegpipe".split(), str(y4m)], check=True)
            width, height = y4m_size(y4m)
            vf = f"scdet=threshold={args.threshold:g},metadata=mode=print:file={meta}"
            cmd = [args.ffmpeg, *"-hide_banner -nostdin -v error -i".split(), str(y4m), "-vf", vf, "-f", "null", "-"]
            subprocess.run(cmd, check=True)
            frames = parse_metadata(meta.read_text())
    except (subprocess.CalledProcessError, OSError, ValueError, IndexError, KeyError) as exc:
        print(f"run_ffmpeg_scdet: {exc}", file=sys.stderr)
        return 1

    out = {
        "oracle": f"ffmpeg {ffmpeg_version(args.ffmpeg)} scdet",
        "threshold": args.threshold,
        "input": {
            "corpus": args.corpus or args.input.parent.name,
            "file": args.input.name,
            "frames": len(frames),
            "pix_fmt": pix_fmt,
            "width": width,
            "height": height,
        },
        "frames": [{"i": f["i"], "mafd": f["mafd"], "score": f["score"]} for f in frames],
        "cuts": [f["i"] for f in frames if f["cut"]],
    }
    args.output.write_text(json.dumps(out, indent=1, sort_keys=True) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
