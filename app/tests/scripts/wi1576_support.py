# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fixtures, a launcher and independent expected values of the WI-1.576 interaction scripts 1, 2 and 5 (chapter 14 section 14.10.3).

Each script runs twice: on a small in-tree file, always present, so the PR lane never skips; and on the corpus file
the spec names, which is skipped (naming the file) where the corpus is not fetched. Both runs make the same assertions,
and the expected values of both come from the file itself through the small readers below, not from OVT:

- ``h265_sps_field_span``: the bit span of an H.265 SPS field up to ``pic_width_in_luma_samples`` (ITU-T H.265
  7.3.2.2.1 and 7.3.3), counted from bit 0 of the NAL unit header after removing emulation-prevention bytes, as the
  Syntax tree and the trace_headers goldens count.
- ``av1_frames``: for each frame header of an AV1 IVF file in decode order, whether it is shown, and whether through
  show_existing_frame (AV1 5.9.2); the display index of a frame is the number of shown frames before it.
"""

from __future__ import annotations

import gzip
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path

import pytest
from conftest import REPO, IpcError, Studio, launch_studio

DATA = REPO / "core" / "tests" / "data"


POLL_S = 0.05


def wait_for(studio: Studio, prop: str, pred: Callable[[object], bool], timeout_s: float = 10.0) -> object:
    """Poll ``get prop`` until ``pred(value)`` holds and return that value; fail after ``timeout_s`` with the last value.

    ``wait_idle`` alone can return before an open's index job is registered, or before a 50 ms view timer fires, on a
    busy runner. A property that does not exist yet (its panel still loading) counts as not ready."""
    deadline = time.monotonic() + timeout_s
    value: object = None
    while True:
        try:
            value = studio.get(prop)
            if pred(value):
                return value
        except IpcError as exc:
            value = exc
        if time.monotonic() >= deadline:
            pytest.fail(f"{prop} not ready after {timeout_s} s: last {value!r}")
        time.sleep(POLL_S)


def retry_ipc(action: Callable[[], object], what: str, timeout_s: float = 10.0) -> object:
    """Repeat an IPC command that fails until the model is ready (e.g. a syntax node before the tree is built)."""
    deadline = time.monotonic() + timeout_s
    while True:
        try:
            return action()
        except IpcError as exc:
            if time.monotonic() >= deadline:
                pytest.fail(f"{what} still failing after {timeout_s} s: {exc}")
        time.sleep(POLL_S)


def corpora_dir() -> Path:
    """The corpus cache as tools/fetch_corpora.py and core/tests/test_support/corpus.cpp resolve it."""
    env = os.environ.get("OVT_CORPORA_DIR")
    if env:
        return Path(env)
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Caches" / "org.openvideotools.ovt" / "corpora"
    xdg = os.environ.get("XDG_CACHE_HOME")
    return (Path(xdg) if xdg else Path.home() / ".cache") / "ovt" / "corpora"


def corpus_file(corpus_id: str) -> Path | None:
    """The primary file of a fetched corpus entry (the rule of test_support/corpus.cpp), or None."""
    entry = corpora_dir() / corpus_id
    ok = entry / ".ok"
    if not ok.is_file():
        return None
    try:
        primary = json.loads(ok.read_text(encoding="utf-8")).get("primary")
    except (json.JSONDecodeError, AttributeError):
        primary = None
    if isinstance(primary, str) and primary and Path(primary).name == primary:
        return entry / primary if (entry / primary).is_file() else None
    files = [p for p in entry.iterdir() if p.is_file() and p.name != ".ok"]
    return files[0] if len(files) == 1 else None


def fixture_or_skip(in_tree: Path, corpus_id: str, which: str) -> Path:
    """`in_tree` for the "in-tree" run; the corpus file for the "corpus" run, or a skip that names it."""
    if which == "in-tree":
        assert in_tree.is_file(), f"{in_tree} is missing from the source tree"
        return in_tree
    found = corpus_file(corpus_id)
    if found is None:
        pytest.skip(
            f"corpus file {corpus_id} not fetched in {corpora_dir()} (tools/fetch_corpora.py; chapter 14 14.2.4)"
        )
    return found


def layout(groups: list[dict]) -> dict:
    """A layouts.json (section 11.2.2) with these panel groups, so the panels exist from the start (the IPC has no
    command for View > Panels). A layout without a centre group is not taken: the default layout is used instead."""
    assert any(g["area"] == "center" for g in groups), "a layout needs a centre group"
    return {
        "layouts_version": 1,
        "current": {
            "preset": "Analyze",
            "leftVisible": any(g["area"] == "left" for g in groups),
            "rightVisible": any(g["area"] == "right" for g in groups),
            "bottomVisible": any(g["area"] == "bottom" for g in groups),
            "leftSize": 0.25,
            "rightSize": 0.35,
            "bottomSize": 0.3,
            "groups": groups,
        },
    }


@contextmanager
def studio_with(exe: str, groups: list[dict]) -> Iterator[Studio]:
    """ovt-studio over the test IPC with the given panels docked; stopped afterwards."""
    workdir = Path(tempfile.mkdtemp(prefix="ovt-ipc-"))
    (workdir / "config").mkdir()
    (workdir / "config" / "layouts.json").write_text(json.dumps(layout(groups)), encoding="utf-8")
    try:
        process, client = launch_studio(exe, workdir)
    except IpcError as err:
        shutil.rmtree(workdir, ignore_errors=True)
        pytest.fail(f"ovt-studio did not serve the test IPC: {err}")
    try:
        yield Studio(client)
    finally:
        client.close()
        process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        shutil.rmtree(workdir, ignore_errors=True)


# ---- H.265 ----------------------------------------------------------------------------------------------------------


def annexb_nal_units(data: bytes) -> list[bytes]:
    """The NAL units of an Annex B stream (start codes removed, emulation-prevention bytes kept)."""
    return [nal for _, nal in annexb_nal_units_at(data)]


def annexb_nal_units_at(data: bytes) -> list[tuple[int, bytes]]:
    """(file offset, bytes) of each NAL unit of an Annex B stream."""
    starts = []
    i = 0
    while True:
        i = data.find(b"\x00\x00\x01", i)
        if i < 0:
            break
        starts.append(i + 3)
        i += 3
    out = []
    for n, s in enumerate(starts):
        end = starts[n + 1] - 3 if n + 1 < len(starts) else len(data)
        nal = data[s:end]
        while nal.endswith(b"\x00") and n + 1 < len(starts):  # the zero_byte of the next start code
            nal = nal[:-1]
        out.append((s, nal))
    return out


def raw_byte_of_bit(nal: bytes, bit: int) -> int:
    """The byte of `nal` (emulation-prevention bytes kept) that holds RBSP bit `bit` (bits counted after removal)."""
    want = bit // 8
    rbsp = 0
    zeros = 0
    for i, b in enumerate(nal):
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        if rbsp == want:
            return i
        rbsp += 1
        zeros = zeros + 1 if b == 0 else 0
    raise ValueError("bit past the end of the NAL unit")


def h265_field_file_bytes(path: Path, span: FieldSpan) -> tuple[int, int]:
    """The file offsets of the first and last byte that hold the bits of `span`."""
    offset, nal = annexb_nal_units_at(path.read_bytes())[span.unit]
    last_bit = span.bit_offset + span.bit_length - 1
    return offset + raw_byte_of_bit(nal, span.bit_offset), offset + raw_byte_of_bit(nal, last_bit)


def remove_epb(nal: bytes) -> bytes:
    out = bytearray()
    zeros = 0
    for b in nal:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


class Bits:
    def __init__(self, data: bytes) -> None:
        self.data = data
        self.pos = 0

    def u(self, n: int) -> int:
        v = 0
        for _ in range(n):
            v = (v << 1) | ((self.data[self.pos >> 3] >> (7 - (self.pos & 7))) & 1)
            self.pos += 1
        return v

    def ue(self) -> int:
        zeros = 0
        while self.u(1) == 0:
            zeros += 1
        return (1 << zeros) - 1 + self.u(zeros)


@dataclass(frozen=True)
class FieldSpan:
    unit: int
    bit_offset: int
    bit_length: int
    value: int


def h265_sps_field_span(path: Path, field: str = "pic_width_in_luma_samples") -> FieldSpan:
    """The span of `field` in the first SPS of an Annex B H.265 stream (fields up to pic_width_in_luma_samples)."""
    for unit, nal in enumerate(annexb_nal_units(path.read_bytes())):
        if (nal[0] >> 1) & 0x3F != 33:  # SPS_NUT
            continue
        r = Bits(remove_epb(nal))
        r.u(16)  # nal_unit_header
        r.u(4)  # sps_video_parameter_set_id
        max_sub_layers_minus1 = r.u(3)
        r.u(1)  # sps_temporal_id_nesting_flag
        r.u(2 + 1 + 5 + 32 + 4 + 43 + 1 + 8)  # general profile_tier_level, general_level_idc (7.3.3)
        present = [(r.u(1), r.u(1)) for _ in range(max_sub_layers_minus1)]
        if max_sub_layers_minus1 > 0:
            r.u(2 * (8 - max_sub_layers_minus1))  # reserved_zero_2bits
        for profile_present, level_present in present:
            r.u(88 if profile_present else 0)
            r.u(8 if level_present else 0)
        spans = {}
        for name in ("sps_seq_parameter_set_id", "chroma_format_idc"):
            start = r.pos
            value = r.ue()
            spans[name] = FieldSpan(unit, start, r.pos - start, value)
        if spans["chroma_format_idc"].value == 3:
            r.u(1)  # separate_colour_plane_flag
        start = r.pos
        value = r.ue()
        spans["pic_width_in_luma_samples"] = FieldSpan(unit, start, r.pos - start, value)
        return spans[field]
    raise ValueError(f"{path} has no SPS")


def golden_field_span(golden: Path, field: str, unit: int) -> FieldSpan:
    """The span of a field in a trace_headers golden (tests/golden/h265/<id>.trace_headers.json.gz)."""
    for row in json.loads(gzip.decompress(golden.read_bytes())):
        if row["name"] == field and row["unit"] == unit:
            return FieldSpan(unit, row["bit_offset"], row["bit_length"], row["value"])
    raise ValueError(f"{golden} has no {field} in unit {unit}")


# ---- AV1 ------------------------------------------------------------------------------------------------------------


def leb128(data: bytes, pos: int) -> tuple[int, int]:
    value = 0
    for i in range(8):
        b = data[pos + i]
        value |= (b & 0x7F) << (7 * i)
        if not b & 0x80:
            return value, pos + i + 1
    raise ValueError("leb128 longer than 8 bytes")


@dataclass(frozen=True)
class Av1Frame:
    decode_index: int
    shown: bool
    show_existing: bool
    display_index: int  # -1 when not shown


def av1_frames(path: Path) -> list[Av1Frame]:
    """Every frame header of an AV1 IVF file in decode order (OBU_FRAME and OBU_FRAME_HEADER; no redundant copies)."""
    data = path.read_bytes()
    if data[:4] != b"DKIF":
        raise ValueError(f"{path} is not IVF")
    pos = struct.unpack_from("<H", data, 6)[0]
    flags: list[tuple[bool, bool]] = []
    while pos + 12 <= len(data):
        size = struct.unpack_from("<I", data, pos)[0]
        tu = data[pos + 12 : pos + 12 + size]
        pos += 12 + size
        p = 0
        while p < len(tu):
            header = tu[p]
            obu_type = (header >> 3) & 0x0F
            ext = (header >> 2) & 1
            if not (header >> 1) & 1:
                raise ValueError("an OBU without obu_size")
            size, payload = leb128(tu, p + 1 + ext)
            if obu_type == 1:  # OBU_SEQUENCE_HEADER: seq_profile(3) still_picture(1) reduced_still_picture_header(1)
                if (tu[payload] >> 3) & 1:
                    raise ValueError("reduced_still_picture_header streams are not supported by this reader")
            elif obu_type in (3, 6):  # OBU_FRAME_HEADER, OBU_FRAME
                r = Bits(tu[payload : payload + size])
                if r.u(1):  # show_existing_frame
                    flags.append((True, True))
                else:
                    r.u(2)  # frame_type
                    flags.append((bool(r.u(1)), False))  # show_frame
            p = payload + size
    frames = []
    shown_so_far = 0
    for i, (shown, existing) in enumerate(flags):
        frames.append(Av1Frame(i, shown, existing, shown_so_far if shown else -1))
        shown_so_far += 1 if shown else 0
    return frames
