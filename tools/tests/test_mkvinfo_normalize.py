# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tests/oracles/normalize/mkvinfo.py and its goldens (WI-4.203)."""

from __future__ import annotations

import importlib.util
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("mkvinfo_norm", REPO / "tests/oracles/normalize/mkvinfo.py")
assert _spec is not None
assert _spec.loader is not None
norm = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(norm)

LACED = """\
| + Simple block: key, track number 1, 2 frame(s), timestamp 00:00:00.080000000 at 195 size 820 data size 817
|  + Frame at 207 size 300
|  + Frame at 507 size 164
| + Block group at 5312 size 81744 data size 81740
|  + Block: track number 2, 1 frame(s), timestamp 00:01:02.000000007 at 5316 size 81736 data size 81732
|   + Frame at 5324 size 81728
|  + Block duration: 00:00:00.045800000 at 87052 size 4 data size 2
"""


def test_blocks_and_frames_in_file_order() -> None:
    assert norm.normalise(LACED) == [
        "B 1 198 80000000 2",
        "F 207 300",
        "F 507 164",
        "B 2 5320 62000000007 1",
        "F 5324 81728",
    ]


def test_other_lines_are_ignored() -> None:
    assert (
        norm.normalise("|+ Cluster at 803 size 144811 data size 144804\n| + Cluster timestamp: 00:00:00 at 810\n") == []
    )


def test_frames_goldens_are_well_formed() -> None:
    for path in sorted((REPO / "tests/golden/ebml").glob("mkv_test*.mkvinfo-frames.txt")):
        lines = path.read_text().splitlines()
        assert lines[0].startswith("# oracle: mkvinfo v82.0"), path
        left = 0
        for line in lines[1:]:
            kind, *rest = line.split()
            if kind == "B":
                assert left == 0, f"{path}: block with missing frames"
                left = int(rest[3])
                assert int(rest[2]) >= 0
            else:
                assert kind == "F" and left > 0, f"{path}: stray frame"
                left -= 1
        assert left == 0, path
