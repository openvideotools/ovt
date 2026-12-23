# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Derived container views of ``ovt.open(path)`` (chapter 08 §8.10, chapter 12 §12.4.2, WI-4.216a).

Inputs are the committed fixtures of core/tests/data/container_stream/ (OVT_TEST_DATA_DIR, set by CTest).
``edit_list`` and ``ts_timing`` are WI-4.216b (they need new C entry points, spec question #1304).
"""

from __future__ import annotations

import json
import os
import pathlib
import subprocess
import sys

import numpy as np
import ovt
import pytest

DATA = pathlib.Path(os.environ.get("OVT_TEST_DATA_DIR", pathlib.Path(__file__).parents[2] / "core/tests/data"))
FIX = DATA / "container_stream"


def _fixture(name: str) -> pathlib.Path:
    p = FIX / name
    if not p.is_file():
        pytest.skip(f"fixture {p} not present")
    return p


def test_sample_table_length_is_the_sample_count() -> None:
    """Acceptance test 1: the DTS column has one entry per sample."""
    path = _fixture("h264.mp4")
    code = f"import ovt; print(len(ovt.open({str(path)!r}).sample_table(0).dts))"
    out = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=True)
    with ovt.open(path) as c:
        assert int(out.stdout) == c.tracks[0].sample_count > 0
        t = c.sample_table(0)
        assert t.count == len(t.dts) == len(t.size) == len(t.offset)
        assert isinstance(t.dts, np.ndarray) and not t.dts.flags.writeable  # a view, not a Python list
        assert c.samples(0).count == t.count  # the earlier name stays


def test_sample_table_range_and_dataframe() -> None:
    with ovt.open(_fixture("h264.mp4")) as c:
        part = c.sample_table(0, first=1, count=2)
        assert len(part.dts) == 2
        pd = pytest.importorskip("pandas")
        df = c.sample_table(0).to_pandas()
        assert isinstance(df, pd.DataFrame) and len(df) == c.sample_table(0).count
        assert {"dts", "offset", "size"} <= set(df.columns)


def test_json_round_trip() -> None:
    with ovt.open(_fixture("h264.mp4")) as c:
        t = c.sample_table(0)
        doc = json.loads(t.to_json())
        assert doc["count"] == t.count
        assert doc["dts"] == t.dts.tolist()
        assert doc["size"] == t.size.tolist()


def test_fragments_hdr_and_encryption() -> None:
    with ovt.open(_fixture("h264_frag.mp4")) as c:
        f = c.fragments(0)
        assert len(f.fragments) >= 1
        assert json.loads(f.to_json())["fragments"][0]["sequence_number"] == f.fragments[0].sequence_number
    with ovt.open(_fixture("hevc.mp4")) as c:
        h = c.hdr(0)
        assert h.track_id == c.tracks[0].track_id
        assert c.hdr_metadata(0).kind == h.kind
        assert json.loads(h.to_json())["kind"] == h.kind
    with ovt.open(_fixture("h264.mp4")) as c:
        try:
            e = c.encryption(0)
        except ovt.Unsupported:
            pytest.skip("ovt_container_encryption is not available for this track")
        assert len(e.samples) == 0  # a clear track: no per-sample map


def test_bytes() -> None:
    path = _fixture("h264.mp4")
    with ovt.open(path) as c:
        assert c.bytes(4, 4) == b"ftyp"
        assert c.bytes(0, 16) == path.read_bytes()[:16]
        assert len(c.bytes(0, 1 << 20)) == min(1 << 20, c.size)  # at most 1 MiB per call


def test_no_edit_list_yet() -> None:
    """Part a leaves the edit list out completely (WI-4.216b, #1304)."""
    with ovt.open(_fixture("h264.mp4")) as c:
        assert not hasattr(c, "edit_list") and not hasattr(c, "ts_timing")
