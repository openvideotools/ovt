# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Derived container views of ``ovt.open(path)`` (chapter 08 §8.10, chapter 12 §12.4.2, WI-4.216a).

Inputs are the committed fixtures of core/tests/data/container_stream/ (OVT_TEST_DATA_DIR, set by CTest).
``edit_list`` and ``ts_timing`` are WI-4.216b (chapter 12 §12.4, #1304); their corpus-backed tests skip without
OVT_CORPORA_DIR (set by CTest) and the fetched entry.
"""

from __future__ import annotations

import json
import os
import pathlib
import shutil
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
    code = f"import ovt; print(len(ovt.open({str(path)!r}).samples(0).dts))"
    out = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=True)
    with ovt.open(path) as c:
        assert int(out.stdout) == c.tracks[0].sample_count > 0
        t = c.samples(0)
        assert t.count == len(t.dts) == len(t.size) == len(t.offset)
        assert isinstance(t.dts, np.ndarray) and not t.dts.flags.writeable  # a view, not a Python list


def test_sample_table_range_and_dataframe() -> None:
    with ovt.open(_fixture("h264.mp4")) as c:
        part = c.samples(0, first=1, count=2)
        assert len(part.dts) == 2
        pd = pytest.importorskip("pandas")
        df = c.samples(0).to_pandas()
        assert isinstance(df, pd.DataFrame) and len(df) == c.samples(0).count
        assert {"dts", "offset", "size"} <= set(df.columns)


def test_json_round_trip() -> None:
    with ovt.open(_fixture("h264.mp4")) as c:
        t = c.samples(0)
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
        h = c.hdr_metadata(0)
        assert h.track_id == c.tracks[0].track_id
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


def _corpus(entry: str) -> pathlib.Path:
    """The primary file of a fetched corpus entry (tools/fetch_corpora.py layout), or a skip."""
    root = os.environ.get("OVT_CORPORA_DIR", "")
    if not root:
        pytest.skip("OVT_CORPORA_DIR is not set")
    ok = pathlib.Path(root) / entry / ".ok"
    if not ok.is_file():
        pytest.skip(f"corpus entry {entry} not fetched")
    try:
        primary = json.loads(ok.read_text())["primary"]
    except (ValueError, KeyError, TypeError):
        files = [p for p in ok.parent.iterdir() if p.name != ".ok"]
        if len(files) != 1:
            pytest.skip(f"corpus entry {entry} has no primary file")
        return files[0]
    return ok.parent / primary


def _ts_oracle(path: pathlib.Path) -> tuple[list[tuple[int, int]], int]:
    """(PCR points, PES count) of a 188-byte transport stream, read straight from the packet headers: the PCR points
    are ``(packet_index, 27 MHz PCR)`` of every adaptation field with PCR_flag on the PMT's PCR_PID, the PES count the
    payload_unit_start packets of the PMT's elementary PIDs."""
    data = path.read_bytes()
    packets = [data[i : i + 188] for i in range(0, len(data) - 187, 188)]
    assert all(p[0] == 0x47 for p in packets)

    def payload(p: bytes) -> bytes:
        off = 4 + (1 + p[4] if p[3] & 0x20 else 0)
        return p[off + 1 + p[off] :]  # past the pointer field of a section start

    pmt_pids: set[int] = set()
    for p in packets:
        if ((p[1] & 0x1F) << 8 | p[2]) == 0 and p[1] & 0x40:
            sec = payload(p)
            length = (sec[1] & 0x0F) << 8 | sec[2]
            body = sec[8 : 3 + length - 4]
            pmt_pids |= {
                (body[j + 2] & 0x1F) << 8 | body[j + 3] for j in range(0, len(body), 4) if body[j : j + 2] != b"\0\0"
            }
    pcr_pid, es_pids = None, set()
    for p in packets:
        if ((p[1] & 0x1F) << 8 | p[2]) in pmt_pids and p[1] & 0x40 and pcr_pid is None:
            sec = payload(p)
            length = (sec[1] & 0x0F) << 8 | sec[2]
            pcr_pid = (sec[8] & 0x1F) << 8 | sec[9]
            info_len = (sec[10] & 0x0F) << 8 | sec[11]
            j, end = 12 + info_len, 3 + length - 4
            while j + 5 <= end:
                es_pids.add((sec[j + 1] & 0x1F) << 8 | sec[j + 2])
                j += 5 + ((sec[j + 3] & 0x0F) << 8 | sec[j + 4])
    pcrs = []
    for i, p in enumerate(packets):
        if ((p[1] & 0x1F) << 8 | p[2]) == pcr_pid and p[3] & 0x20 and p[4] > 0 and p[5] & 0x10:
            base = int.from_bytes(p[6:11], "big") >> 7  # 33-bit program_clock_reference_base
            ext = (p[10] & 0x01) << 8 | p[11]  # 9-bit extension
            pcrs.append((i, base * 300 + ext))
    pes = sum(1 for p in packets if ((p[1] & 0x1F) << 8 | p[2]) in es_pids and p[1] & 0x40)
    return pcrs, pes


def test_edit_list_of_the_fixture_and_the_implicit_segment() -> None:
    """WI-4.216b: ``edit_list`` is the resolved timeline (chapter 08 §8.4.2); the ffmpeg-muxed fixture removes the
    B-frame delay with one normal edit, a track without ``elst`` has the implicit segment of step 1 (#1304)."""
    with ovt.open(_fixture("h264.mp4")) as c:
        e = c.edit_list(0)
        assert e.track_id == c.tracks[0].track_id
        assert [s.kind for s in e.segments] == ["normal"]
        assert e.segments[0].media_time == e.implied_start_offset == 1024
        assert e.negative_cts_compensation is True
        assert json.loads(e.to_json())["segments"][0]["kind"] == "normal"
    with ovt.open(_fixture("h264_frag.mp4")) as c:
        e = c.edit_list(0)
        assert [s.kind for s in e.segments] == ["normal"]
        assert e.segments[0].media_time == 0 and e.implied_start_offset == 0


def test_ts_timing_is_unsupported_for_an_mp4_and_edit_list_for_a_ts() -> None:
    """WI-4.216b AT4 through Python: the OVT_E_UNSUPPORTED mapping of both views."""
    with ovt.open(_fixture("h264.mp4")) as c:
        with pytest.raises(ovt.Unsupported):
            c.ts_timing()
    with ovt.open(_fixture("h264.mpegts")) as c:
        with pytest.raises(ovt.Unsupported):
            c.edit_list(0)


def test_ts_timing_of_the_fixture_matches_the_packet_headers() -> None:
    """WI-4.216b AT3 with content: the ffmpeg-muxed fixture carries PCRs; count, packet positions and 27 MHz values
    equal an independent reading of the adaptation fields, the PES count the payload-unit starts."""
    path = _fixture("h264.mpegts")
    with ovt.open(path) as c:
        t = c.ts_timing()
        pcrs, pes = _ts_oracle(path)
        assert t.packet_size == 188
        assert len(t.pcr) == len(pcrs) > 0
        assert [(p.packet_index, p.pcr) for p in t.pcr] == pcrs  # every point: position and 27 MHz value
        assert len(t.pts_dts) == pes > 0
        assert t.pcr_pid > 0
        assert json.loads(t.to_json())["pcr_pid"] == t.pcr_pid


def test_wi4216b_at3_ts_h264_dvb_pcr_count() -> None:
    """WI-4.216b AT3: ``len(ovt.open('f.ts').container.ts_timing().pcr)`` printed by a fresh interpreter equals the
    PCR count of the PCR PID. The ruling names ``ffprobe -show_packets`` as the oracle, but ffprobe prints no PCR
    field, so the count comes from the packet headers (``_ts_oracle``); the PES count is also checked against
    ffprobe's packet count when ffprobe is installed. ``ts_h264_dvb`` (tsduck test-012) carries no PCR at all, so
    the PCR check there is 0 == 0 and the PES check (916 teletext PES) is the one with content."""
    path = _corpus("ts_h264_dvb")
    code = f"import ovt; print(len(ovt.open({str(path)!r}).ts_timing().pcr))"
    out = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=True)
    pcrs, pes = _ts_oracle(path)
    assert int(out.stdout) == len(pcrs)
    with ovt.open(path) as c:
        t = c.ts_timing()
        assert len(t.pcr) == len(pcrs)
        assert len(t.pts_dts) == pes == 916
    ffprobe = shutil.which("ffprobe")
    if ffprobe:
        probe = subprocess.run(
            [ffprobe, "-v", "error", "-show_entries", "packet=stream_index", "-of", "csv", str(path)],
            capture_output=True,
            text=True,
            check=True,
        )
        # Newer ffprobe builds print a side_data section and a blank line after each packet row: count the rows.
        assert sum(line.startswith("packet,") for line in probe.stdout.splitlines()) == pes


def test_encrypted_track_encryption_map() -> None:
    """The per-sample encryption map of a cenc corpus file (review note on WI-4.216a: no encrypted-track test)."""
    path = _corpus("mpegff_video_cenc_roll_frag1s")
    with ovt.open(path) as c:
        assert c.tracks[0].is_encrypted
        e = c.encryption(0)
        assert e.scheme_type == "cenc"
        assert len(e.default_kid) == 16
        assert len(e.samples) == c.tracks[0].sample_count > 0
        assert all(s.is_protected for s in e.samples)
        assert all(len(s.iv) in (8, 16) for s in e.samples)
        part = c.encryption(0, first=2, count=3)
        assert [s.sample_index for s in part.samples] == [2, 3, 4]
        with pytest.raises(ValueError):
            c.encryption(0, count=0)
        with pytest.raises(ValueError):
            c.samples(0, count=0)


def test_validate_levels() -> None:
    """WI-1.224h through Python: ``validate(level=...)`` maps onto ovt_container_validate_ex. Quick lists a subset of
    Standard, Standard is the default and an unknown level is a ValueError."""
    with ovt.open(_fixture("h264.mp4")) as c:
        standard = [(d.code, d.message) for d in c.validate()]
        assert [(d.code, d.message) for d in c.validate(level="standard")] == standard
        quick = [(d.code, d.message) for d in c.validate(level="quick")]
        assert set(quick) <= set(standard)
        assert all(code.startswith(("CNT-0", "CNT-1")) for code, _ in quick)
        deep = [(d.code, d.message) for d in c.validate(level="deep")]
        assert set(standard) <= set(deep)
        with pytest.raises(ValueError):
            c.validate(level="thorough")
