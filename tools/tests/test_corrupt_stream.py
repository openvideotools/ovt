# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/corrupt_stream.py (WI-2.153)."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "corrupt_stream.py"
SOURCE = bytes(range(256)) * 4


def _run(src: Path, out: Path, *extra: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(src), str(out), *extra],
        capture_output=True,
        text=True,
        check=False,
    )


def test_deterministic_and_damaged(tmp_path: Path) -> None:
    src = tmp_path / "s.264"
    src.write_bytes(SOURCE)
    a, b = tmp_path / "a", tmp_path / "b"
    ra = _run(src, a, "--count", "40", "--seed", "7")
    rb = _run(src, b, "--count", "40", "--seed", "7")
    assert ra.returncode == 0 and ra.stdout == rb.stdout
    assert len(json.loads(ra.stdout)) == 40
    files = sorted(a.iterdir())
    assert [f.name for f in files][:2] == ["s.0000.264", "s.0001.264"]
    assert all(f.read_bytes() == (b / f.name).read_bytes() for f in files)
    assert all(f.read_bytes() != SOURCE and len(f.read_bytes()) > 0 for f in files)


def test_seed_changes_output(tmp_path: Path) -> None:
    src = tmp_path / "s.bin"
    src.write_bytes(SOURCE)
    assert (
        _run(src, tmp_path / "a", "--count", "8", "--seed", "1").stdout
        != _run(src, tmp_path / "b", "--count", "8", "--seed", "2").stdout
    )


def test_keep_head_and_modes(tmp_path: Path) -> None:
    src = tmp_path / "s.bin"
    src.write_bytes(SOURCE)
    for mode in ("bitflip", "truncate", "mixed"):
        out = tmp_path / mode
        assert (
            _run(
                src, out, "--count", "30", "--mode", mode, "--keep-head", "16"
            ).returncode
            == 0
        )
        for f in out.iterdir():
            assert f.read_bytes()[:16] == SOURCE[:16]
    flips = [f.read_bytes() for f in (tmp_path / "bitflip").iterdir()]
    assert all(len(d) == len(SOURCE) for d in flips)
    cuts = [f.read_bytes() for f in (tmp_path / "truncate").iterdir()]
    assert all(len(d) <= len(SOURCE) for d in cuts) and any(
        len(d) < len(SOURCE) for d in cuts
    )


def test_bad_input(tmp_path: Path) -> None:
    empty = tmp_path / "e.bin"
    empty.write_bytes(b"")
    assert _run(empty, tmp_path / "o").returncode == 2
    assert _run(tmp_path / "missing.bin", tmp_path / "o").returncode == 2
