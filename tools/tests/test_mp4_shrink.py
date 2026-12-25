# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/mp4_shrink.py (WI-1.571c) on hand-built boxes."""

from __future__ import annotations

import hashlib
import json
import struct
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import mp4_shrink  # noqa: E402


def box(btype: bytes, payload: bytes) -> bytes:
    return struct.pack(">I4s", 8 + len(payload), btype) + payload


FTYP = box(b"ftyp", b"isom" + bytes(4) + b"isom")
MOOV = box(b"moov", box(b"mvhd", bytes(100)))
MDAT = box(b"mdat", bytes(range(256)) * 4)


def test_mdat_payload_dropped_and_other_boxes_kept() -> None:
    out = mp4_shrink.shrink(FTYP + MDAT + MOOV)
    assert out == FTYP + box(b"mdat", b"") + MOOV


def test_keep_leaves_the_first_payload_bytes() -> None:
    out = mp4_shrink.shrink(FTYP + MDAT, keep=5)
    assert out == FTYP + box(b"mdat", bytes(range(5)))
    # keep larger than the payload: the box is unchanged
    assert mp4_shrink.shrink(MDAT, keep=10_000) == MDAT


def test_largesize_and_size_zero_keep_their_header_form() -> None:
    large = struct.pack(">I4sQ", 1, b"mdat", 16 + 32) + bytes(32)
    assert mp4_shrink.shrink(large + MOOV, keep=4) == struct.pack(">I4sQ", 1, b"mdat", 20) + bytes(4) + MOOV
    to_eof = struct.pack(">I4s", 0, b"mdat") + bytes(64)
    assert mp4_shrink.shrink(FTYP + to_eof) == FTYP + struct.pack(">I4s", 0, b"mdat")


@pytest.mark.parametrize(
    "tail",
    [
        bytes(5),  # stray trailing bytes
        struct.pack(">I4s", 7, b"free"),  # size below the header
        struct.pack(">I4s", 1000, b"mdat") + bytes(10),  # box past the end of the file
        struct.pack(">I4s", 1, b"mdat") + bytes(4),  # largesize header cut short
    ],
)
def test_unreadable_tail_is_copied_verbatim(tail: bytes) -> None:
    assert mp4_shrink.shrink(FTYP + MDAT + tail) == FTYP + box(b"mdat", b"") + tail


def test_max_bytes_cuts_at_a_box_boundary() -> None:
    free = box(b"free", bytes(100))
    out = mp4_shrink.shrink(FTYP + free + free, max_bytes=len(FTYP) + len(free) + 50)
    assert out == FTYP + free
    # the first box alone is too large: hard cut
    assert mp4_shrink.shrink(free, max_bytes=20) == free[:20]


def manifest(tmp_path: Path, entries: list[dict[str, object]] | None = None) -> str:
    path = tmp_path / "manifest.json"
    path.write_text(json.dumps({"entries": entries or []}), "utf-8")
    return str(path)


def test_cli_writes_dedups_and_is_deterministic(tmp_path: Path) -> None:
    src = tmp_path / "src"
    src.mkdir()
    (src / "a.mp4").write_bytes(FTYP + MDAT + MOOV)
    (src / "b.m4s").write_bytes(FTYP + box(b"mdat", b"other") + MOOV)  # same bytes once shrunk
    (src / "c.ismv").write_bytes(MOOV)
    out = tmp_path / "out"
    args = [
        str(src / "a.mp4"),
        str(src / "b.m4s"),
        str(src / "c.ismv"),
        "-o",
        str(out),
        "--manifest",
        manifest(tmp_path),
    ]
    assert mp4_shrink.main(args) == 0
    assert sorted(p.name for p in out.iterdir()) == ["a.mp4", "c.mp4"]
    first = (out / "a.mp4").read_bytes()
    assert mp4_shrink.main(args) == 0
    assert (out / "a.mp4").read_bytes() == first


def test_cli_refuses_two_different_inputs_with_one_name(tmp_path: Path) -> None:
    for d, body in (("x", MOOV), ("y", FTYP)):
        (tmp_path / d).mkdir()
        (tmp_path / d / "same.mp4").write_bytes(body)
    args = [str(tmp_path / "x" / "same.mp4"), str(tmp_path / "y" / "same.mp4"), "-o", str(tmp_path / "out")]
    assert mp4_shrink.main([*args, "--manifest", manifest(tmp_path)]) == 1


@pytest.mark.parametrize("by", ["entry_dir", "sha256", "sha256_post"])
def test_cli_refuses_non_redistributable_inputs(tmp_path: Path, by: str) -> None:
    """§14.7.2: a committed seed is never cut from a corpus entry that may not be redistributed."""
    body = FTYP + MDAT + MOOV
    digest = hashlib.sha256(body).hexdigest()
    entry: dict[str, object] = {"id": "vendor_clip", "redistributable": False}
    folder = tmp_path / ("vendor_clip" if by == "entry_dir" else "elsewhere")
    if by != "entry_dir":
        entry[by] = digest
    folder.mkdir()
    (folder / "clip.mp4").write_bytes(body)
    ok = tmp_path / "ok.mp4"
    ok.write_bytes(MOOV)
    out = tmp_path / "out"
    args = [str(ok), str(folder / "clip.mp4"), "-o", str(out), "--manifest", manifest(tmp_path, [entry])]
    assert mp4_shrink.main(args) == 1
    assert not out.exists()  # nothing is written when any input is refused
    assert mp4_shrink.main([*args, "--allow-non-redistributable"]) == 0
    assert sorted(p.name for p in out.iterdir()) == ["clip.mp4", "ok.mp4"]


def test_redistributable_entry_is_accepted(tmp_path: Path) -> None:
    body = FTYP + MOOV
    folder = tmp_path / "syn_clip"
    folder.mkdir()
    (folder / "clip.mp4").write_bytes(body)
    entry = {"id": "syn_clip", "redistributable": True, "sha256": hashlib.sha256(body).hexdigest()}
    args = [str(folder / "clip.mp4"), "-o", str(tmp_path / "out"), "--manifest", manifest(tmp_path, [entry])]
    assert mp4_shrink.main(args) == 0


def test_the_real_manifest_refuses_a_conformance_file_by_hash() -> None:
    ids, digests = mp4_shrink.non_redistributable(mp4_shrink.DEFAULT_MANIFEST)
    assert "mpegff_a1_foreman_qcif" in ids
    assert "cad789a5b38cd4fd6dbe9b8a24a1b4df06d9a5104f4ee48c1a08e587654b41eb" in digests


REPO = TOOLS.parent
SEEDS = REPO / "core" / "tests" / "fuzz" / "corpus" / "container_isobmff"
FIXTURES = REPO / "tests" / "corpora" / "synthetic" / "isobmff-broken"


def test_every_committed_seed_is_a_shrunk_ovt_fixture() -> None:
    """§14.7.2 (review C, #1482): each committed seed of fuzz_container_isobmff equals shrink(fixture, keep=256) of the
    OVT-generated isobmff-broken fixture with the same stem, so a seed cut from any other file fails here. The check
    runs seed -> fixture only: the coverage merge may leave fixtures without a seed."""
    seeds = sorted(SEEDS.iterdir())
    assert seeds
    for seed in seeds:
        fixture = FIXTURES / f"{seed.stem}.mp4"
        assert fixture.is_file(), f"{seed.name}: no isobmff-broken fixture of that name"
        assert seed.read_bytes() == mp4_shrink.shrink(
            fixture.read_bytes(), keep=256
        ), f"{seed.name}: not the shrunk fixture"
