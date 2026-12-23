# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/inject_sv3d.py (§14.3.3 recipe 79) on a hand-built MP4 (no encoder needed)."""

from __future__ import annotations

import struct
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))

import inject_sv3d  # noqa: E402


def box(fourcc: bytes, payload: bytes) -> bytes:
    return inject_sv3d.box(fourcc, payload)


def build_mp4(mdat_payload: bytes = b"MEDIA") -> bytes:
    ftyp = box(b"ftyp", b"isom" + struct.pack(">I", 0) + b"isom")
    avc1 = box(b"avc1", bytes(78) + box(b"avcC", b"\1\x42\0\x1e\xff\xe0\0"))
    stsd = box(b"stsd", b"\0\0\0\0" + struct.pack(">I", 1) + avc1)

    def moov(offset: int) -> bytes:
        stco = box(b"stco", b"\0\0\0\0" + struct.pack(">II", 1, offset))
        hdlr = box(b"hdlr", b"\0\0\0\0" + bytes(4) + b"vide" + bytes(12) + b"\0")
        stbl = box(b"stbl", stsd + stco)
        return box(b"moov", box(b"trak", box(b"mdia", hdlr + box(b"minf", stbl))))

    mdat_offset = len(ftyp) + len(moov(0)) + 8
    return ftyp + moov(mdat_offset) + box(b"mdat", mdat_payload)


def find(data: bytes, fourcc: bytes) -> int:
    return data.index(fourcc) - 4


def test_adds_the_boxes_and_keeps_every_size_consistent() -> None:
    src = build_mp4()
    out = inject_sv3d.inject(src)
    extra = len(out) - len(src)
    assert extra == len(inject_sv3d.sv3d_boxes())
    for name in (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"stsd", b"avc1"):
        a = struct.unpack_from(">I", src, find(src, name))[0]
        b = struct.unpack_from(">I", out, find(out, name))[0]
        assert b == a + extra, name
    assert out.index(b"st3d") > out.index(b"avcC")
    assert out.index(b"sv3d") > out.index(b"st3d")
    for name in (b"svhd", b"proj", b"prhd", b"equi"):
        assert name in out


def test_chunk_offsets_behind_moov_move_with_the_insertion() -> None:
    src = build_mp4()
    out = inject_sv3d.inject(src)
    old = struct.unpack_from(">I", src, find(src, b"stco") + 16)[0]
    new = struct.unpack_from(">I", out, find(out, b"stco") + 16)[0]
    assert new == old + (len(out) - len(src))
    assert out[new : new + 5] == b"MEDIA"


def test_deterministic_and_rejects_double_injection() -> None:
    src = build_mp4()
    once = inject_sv3d.inject(src)
    assert once == inject_sv3d.inject(src)
    with pytest.raises(inject_sv3d.BadInput):
        inject_sv3d.inject(once)


def test_bad_input_exit_code(tmp_path: Path) -> None:
    bad = tmp_path / "bad.mp4"
    bad.write_bytes(b"\0\0\0\x10moov" + bytes(8))
    assert inject_sv3d.main([str(bad), str(tmp_path / "out.mp4")]) == 2
