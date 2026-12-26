#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""CTest driver of WI-3.312 acceptance test 1 (chapter 9 §9.9.1).

    check_export_csv.py TEST_EXECUTABLE OUT_DIR

Runs the "WI-3.312 AT1" test case of TEST_EXECUTABLE with OVT_TEST_FIXED_DIR=OUT_DIR, which leaves
OUT_DIR/out_frames.csv and OUT_DIR/out_summary.csv behind, then parses out_frames.csv with the standard `csv`
module, the check the acceptance line names: the header is the exact §9.9.1 row and every row has ten columns.
Exit 0 on success, 1 on failure.
"""

from __future__ import annotations

import csv
import os
import pathlib
import shutil
import subprocess
import sys

HEADER = [
    "decode_index",
    "display_index",
    "frame_type",
    "temporal_id",
    "pts_seconds",
    "scene",
    "metric",
    "component",
    "value",
    "map_blob_id",
]


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    exe, out_dir = argv[0], pathlib.Path(argv[1])
    shutil.rmtree(out_dir, ignore_errors=True)
    out_dir.mkdir(parents=True)
    env = dict(os.environ, OVT_TEST_FIXED_DIR=str(out_dir))
    run = subprocess.run(
        [
            exe,
            "WI-3.312 AT1: out_frames.csv has the §9.9.1 header and ten fields per row",
        ],
        capture_output=True,
        text=True,
        check=False,
        env=env,
    )
    if run.returncode != 0:
        print(run.stdout, run.stderr, file=sys.stderr)
        return 1
    path = out_dir / "out_frames.csv"
    with path.open("rb") as f:
        raw = f.read()
    if b"\r\n" not in raw or raw.startswith(b"\xef\xbb\xbf"):
        print(
            "out_frames.csv must use CRLF line ends and carry no BOM", file=sys.stderr
        )
        return 1
    with path.open(newline="", encoding="utf-8") as f:
        rows = list(csv.reader(f))
    if not rows or rows[0] != HEADER:
        print(f"header mismatch: {rows[:1]}", file=sys.stderr)
        return 1
    bad = [i for i, row in enumerate(rows) if len(row) != 10]
    if bad:
        print(f"rows without ten columns: {bad[:5]}", file=sys.stderr)
        return 1
    print(f"ok: {len(rows) - 1} rows, 10 columns each")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
