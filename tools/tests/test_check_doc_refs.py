# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/check_doc_refs.py (WI-4.303 acceptance test 3), including docs/si_ti.md itself."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "check_doc_refs.py"
REPO = Path(__file__).resolve().parents[2]

GOOD = """# Doc

| Constant | Value | Reference |
| --- | --- | --- |
| gamma | 2.4 | `siti_tools/siti.py:97` |
| range | 16 to 235 | `siti_tools/siti.py:105-107` |

| Other | Table |
| --- | --- |
| no reference here | fine |
"""


def run(doc: Path, *extra: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(doc), *extra],
        capture_output=True,
        check=False,
        text=True,
    )


def test_every_constant_row_referenced(tmp_path: Path) -> None:
    doc = tmp_path / "d.md"
    doc.write_text(GOOD)
    r = run(doc)
    assert r.returncode == 0, r.stderr
    assert "2 constant rows" in r.stdout


def test_missing_reference_is_reported_with_its_line(tmp_path: Path) -> None:
    doc = tmp_path / "d.md"
    doc.write_text(
        GOOD.replace(
            "| gamma | 2.4 | `siti_tools/siti.py:97` |",
            "| gamma | 2.4 | see the paper |",
        )
    )
    r = run(doc)
    assert r.returncode == 1
    assert f"{doc}:5:" in r.stderr and "gamma" in r.stderr


def test_a_reference_to_another_tool_does_not_count(tmp_path: Path) -> None:
    doc = tmp_path / "d.md"
    doc.write_text(GOOD.replace("`siti_tools/siti.py:97`", "`other_tool/x.py:97`"))
    assert run(doc).returncode == 1


def test_pipe_inside_code_span_is_not_a_cell_break(tmp_path: Path) -> None:
    doc = tmp_path / "d.md"
    doc.write_text(GOOD.replace("| 2.4 |", "| `a | b` |"))
    assert run(doc).returncode == 0


def test_dangling_line_number_with_source_root(tmp_path: Path) -> None:
    src = tmp_path / "pkg" / "siti_tools"
    src.mkdir(parents=True)
    (src / "siti.py").write_text("\n".join(f"# {i}" for i in range(120)) + "\n")
    doc = tmp_path / "d.md"
    doc.write_text(GOOD)
    assert run(doc, "--source-root", str(tmp_path / "pkg")).returncode == 0
    doc.write_text(GOOD.replace("97", "297"))
    r = run(doc, "--source-root", str(tmp_path / "pkg"))
    assert r.returncode == 1 and "outside the file" in r.stderr
    doc.write_text(GOOD)
    (src / "siti.py").unlink()
    assert "file not found" in run(doc, "--source-root", str(tmp_path / "pkg")).stderr


def test_document_without_a_constant_table_is_a_usage_error(tmp_path: Path) -> None:
    doc = tmp_path / "d.md"
    doc.write_text("# nothing\n")
    assert run(doc).returncode == 2


def test_si_ti_page_has_a_siti_tools_reference_on_every_constant() -> None:
    r = run(REPO / "docs" / "si_ti.md")
    assert r.returncode == 0, r.stderr
