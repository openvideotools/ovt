# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/goldens/compare_h26x.py (goldens-h26x.yml full compare, #1916)."""

from __future__ import annotations

import base64
import hashlib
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
    head = f"== h265/a.hm-grid.json.gz 1 {hashlib.sha256(b'z').hexdigest()}"
    assert lines[lines.index(head) + 1 : lines.index(head) + 3] == [base64.b64encode(b"z").decode(), "== end"]


def test_a_long_golden_is_printed_in_short_lines(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    data = bytes(range(256)) * 64
    com = tree(tmp_path / "c", {"a": ROW}, {"h265/a.trace_headers.json.gz": b"x"})
    gen = tree(tmp_path / "g", {"a": ROW}, {"h265/a.trace_headers.json.gz": data})
    assert cmp.main(["--committed", str(com), "--generated", str(gen), "--print"]) == 1
    lines = capsys.readouterr().out.splitlines()
    start = lines.index(f"== h265/a.trace_headers.json.gz {len(data)} {hashlib.sha256(data).hexdigest()}") + 1
    body = lines[start : lines.index("== end", start)]
    assert len(body) > 1 and all(len(line) <= cmp.CHUNK for line in body)
    assert base64.b64decode("".join(body)) == data


def test_a_row_only_in_the_committed_index_fails(tmp_path: Path) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(tmp_path / "c", {"a": ROW, "b": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    assert cmp.compare(com, gen) == (["b"], [], [], [])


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


def manifest(path: Path, tags: dict[str, list[str]]) -> Path:
    path.write_text(json.dumps({"entries": [{"id": i, "tags": t} for i, t in tags.items()]}), encoding="utf-8")
    return path


def test_ids_not_tagged_fast_are_left_out(tmp_path: Path) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(tmp_path / "c", {"a": ROW, "slow1": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    doc = json.loads((com / cmp.INDEX).read_text(encoding="utf-8"))
    doc["skipped_entries"] = {"slow2": "not generated in the goldens runner"}
    (com / cmp.INDEX).write_text(json.dumps(doc), encoding="utf-8")
    m = manifest(tmp_path / "m.json", {"a": ["fast"], "slow1": ["slow"], "slow2": ["slow"]})
    assert cmp.main(["--committed", str(com), "--generated", str(gen), "--manifest", str(m)]) == 0
    assert cmp.main(["--committed", str(com), "--generated", str(gen)]) == 1


def test_a_fast_skipped_entry_that_differs_still_fails(tmp_path: Path) -> None:
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(tmp_path / "c", {"a": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    doc = json.loads((gen / cmp.INDEX).read_text(encoding="utf-8"))
    doc["skipped_entries"] = {"a2": "new reason"}
    (gen / cmp.INDEX).write_text(json.dumps(doc), encoding="utf-8")
    m = manifest(tmp_path / "m.json", {"a": ["fast"], "a2": ["fast"]})
    assert cmp.compare(com, gen, cmp.fast_ids(m)) == (["(skipped_entries)"], [], [], [])


def test_the_epb_golden_is_compared_and_printed_once(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    row = {"goldens": {"trace_headers": {"file": cmp.EPB}}, "skipped": {}}
    com = tree(tmp_path / "c", {"e": row}, {cmp.EPB: b"{}"})
    gen = tree(tmp_path / "g", {"e": row}, {cmp.EPB: b"[]"})
    assert cmp.main(["--committed", str(com), "--generated", str(gen), "--print"]) == 1
    out, err = capsys.readouterr()
    assert f"1 goldens differ: {cmp.EPB}" in err
    assert sum(line.startswith(f"== {cmp.EPB} ") for line in out.splitlines()) == 1


def test_an_expected_id_may_differ_but_nothing_else(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(cmp, "EXPECTED", {"lazy": "#0: not committed yet"})
    lazy = {"goldens": {"trace_headers": {"file": "h264/lazy.trace_headers.json.gz"}}, "skipped": {}}
    com = tree(tmp_path / "c", {"a": ROW}, {"h265/a.trace_headers.json.gz": b"x"})
    gen = tree(
        tmp_path / "g",
        {"a": ROW, "lazy": lazy},
        {"h265/a.trace_headers.json.gz": b"x", "h264/lazy.trace_headers.json.gz": b"l"},
    )
    assert cmp.compare(com, gen) == ([], [], [], [])
    (gen / "h265/a.trace_headers.json.gz").write_bytes(b"y")
    assert cmp.compare(com, gen) == ([], ["h265/a.trace_headers.json.gz"], [], [])


def test_an_expected_id_that_matches_fails_so_it_is_removed(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
) -> None:
    monkeypatch.setattr(cmp, "EXPECTED", {"a": "#0: not committed yet"})
    files = {"h265/a.trace_headers.json.gz": b"x"}
    com = tree(tmp_path / "c", {"a": ROW}, files)
    gen = tree(tmp_path / "g", {"a": ROW}, files)
    assert cmp.main(["--committed", str(com), "--generated", str(gen)]) == 1
    assert "1 EXPECTED ids now match the generator (remove them from EXPECTED): a" in capsys.readouterr().err


def test_the_expected_ids_are_fast_manifest_ids_without_a_committed_row() -> None:
    root = Path(__file__).resolve().parents[2]
    fast = cmp.fast_ids(root / "tests" / "corpora" / "manifest.json")
    rows = json.loads((root / "tests" / "golden" / cmp.INDEX).read_text(encoding="utf-8"))["entries"]
    assert all(i in fast and i not in rows for i in cmp.EXPECTED)
