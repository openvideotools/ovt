# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/goldens/compare_h26x.py (goldens-h26x.yml full compare, #1916)."""

from __future__ import annotations

import base64
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "goldens"))

import compare_h26x as cmp  # noqa: E402


def tree(root: Path, entries: dict, files: dict[str, bytes]) -> Path:
    root.mkdir(parents=True)
    (root / cmp.INDEX).write_text(json.dumps({"entries": entries, "skipped_entries": {}}), encoding="utf-8")
    for name, data in files.items():
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_bytes(data)
    return root


ROW = {"goldens": {"trace_headers": {"file": "h265/a.trace_headers.json.gz"}}, "skipped": {}}


def test_identical_trees_pass(tmp_path: Path) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x", cmp.EPB: b"{}"}
    com = tree(tmp_path / "c", {"a": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    assert cmp.main(["--committed", str(com), "--generated", str(gen)]) == 0


def test_a_changed_golden_a_new_golden_and_a_changed_row_fail_and_are_printed(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    new_row = {"goldens": {**ROW["goldens"], "hm": {"file": "h265/a.hm-grid.json.gz"}}, "skipped": {}}
    com = tree(tmp_path / "c", {"a": {**ROW, "skipped": {"hm": "too big"}}}, {"h265/a.trace_headers.json.gz": b"x"})
    gen = tree(tmp_path / "g", {"a": new_row}, {"h265/a.trace_headers.json.gz": b"y", "h265/a.hm-grid.json.gz": b"z"})
    assert cmp.main(["--committed", str(com), "--generated", str(gen), "--print"]) == 1
    out, err = capsys.readouterr()
    assert "1 index rows differ: a" in err
    assert "1 goldens differ: h265/a.trace_headers.json.gz" in err
    assert "1 goldens are new: h265/a.hm-grid.json.gz" in err
    lines = out.splitlines()
    assert lines[lines.index("== h265/a.hm-grid.json.gz") + 1] == base64.b64encode(b"z").decode()


def test_a_row_only_in_the_committed_index_fails(tmp_path: Path) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(tmp_path / "c", {"a": ROW, "b": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    assert cmp.compare(com, gen) == (["b"], [], [])


def test_a_committed_golden_no_row_names_fails(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(
        tmp_path / "c", {"a": ROW}, {**files, "h265/old.hm-grid.json.gz": b"o", "h265/a.hm-cutree.json.gz": b"c"}
    )
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    assert cmp.main(["--committed", str(com), "--generated", str(gen)]) == 1
    assert "1 committed goldens no index row names: h265/old.hm-grid.json.gz" in capsys.readouterr().err


def test_the_committed_tree_has_no_unnamed_golden() -> None:
    golden = Path(__file__).resolve().parents[2] / "tests" / "golden"
    assert cmp.orphans(golden, json.loads((golden / cmp.INDEX).read_text(encoding="utf-8"))) == []
