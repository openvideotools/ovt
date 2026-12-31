# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/yuview_csv_lint.py (WI-2.584 acceptance test 4 and the grammar of chapter 06 §6.8.2)."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "yuview_csv_lint.py"
REPO = Path(__file__).resolve().parents[2]
GOLDEN = REPO / "core" / "tests" / "golden" / "tiny16_hevc.csv"

HEADER = [
    "%;syntax-version;v1.2",
    "%;seq-specs;clip;0;16;16;25",
    "%;type;0;OVT_QP;range",
    "%;defaultRange;0;51;jet",
    "%;type;4;OVT_MV0;vector",
    "%;vectorColor;0;255;0;255",
    "%;scaleFactor;16",
    "%;scaleToBlockSize;0",
    "%;type;13;OVT_Skip;map",
    "%;mapColor;0;0;0;0;0",
    "%;mapColor;1;0;255;0;128",
]


def lint(tmp_path: Path, lines: list[str]) -> subprocess.CompletedProcess[str]:
    path = tmp_path / "a.csv"
    path.write_text("\n".join(lines) + "\n", encoding="ascii")
    return subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(path)],
        capture_output=True,
        text=True,
        check=False,
    )


def test_golden_file_is_valid() -> None:
    result = subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(GOLDEN)],
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode == 0, result.stderr


def test_valid_file_with_every_kind(tmp_path: Path) -> None:
    result = lint(tmp_path, [*HEADER, "0;0;0;8;8;0;30", "0;0;0;8;8;4;-12;7", "0;8;0;8;8;13;1"])
    assert result.returncode == 0, result.stderr


def test_empty_sequence_name_is_valid(tmp_path: Path) -> None:
    # The exporter's default basename is empty (the Python example writes it so).
    lines = [HEADER[0], "%;seq-specs;;0;16;16;25", *HEADER[2:], "0;0;0;8;8;0;30"]
    result = lint(tmp_path, lines)
    assert result.returncode == 0, result.stderr


def test_header_only_file_is_valid(tmp_path: Path) -> None:
    """The exporter writes only the two header lines for a range whose analysis has no statistics."""
    result = lint(tmp_path, ["%;syntax-version;v1.2", "%;seq-specs;;0;64;48;0"])
    assert result.returncode == 0, result.stderr


def test_undeclared_type_names_the_line(tmp_path: Path) -> None:
    result = lint(tmp_path, [*HEADER, "0;0;0;8;8;0;30", "0;8;0;8;8;9;1"])
    assert result.returncode == 1
    assert f":{len(HEADER) + 2}:" in result.stderr
    assert "type id 9 was never declared" in result.stderr


@pytest.mark.parametrize(
    ("row", "message"),
    [
        ("0;0;0;8;8;0", "7 or 8 fields"),
        ("0;0;0;8;8;0;30;5", "range row has 7 fields"),
        ("0;0;0;8;8;4;3", "vector row has 8 fields"),
        ("0;0;0;8;8;0;x", "not an integer"),
        ("0;0;0;0;8;0;1", "positive"),
    ],
)
def test_row_field_counts_and_values(tmp_path: Path, row: str, message: str) -> None:
    result = lint(tmp_path, [*HEADER, row])
    assert result.returncode == 1
    assert message in result.stderr
    assert f":{len(HEADER) + 1}:" in result.stderr


@pytest.mark.parametrize(
    ("index", "line", "message"),
    [
        (0, "%;syntax-version;v1.1", "first line"),
        (1, "%;seq-specs;clip;0;16;16", "seq-specs needs"),
        (3, "%;defaultRange;0;51;nosuchmap", "unknown colormap"),
        (3, "%;mapColor;0;1;2;3", "mapColor in a range type"),
        (5, "%;vectorColor;0;256;0;255", "colour component"),
        (6, "%;frobnicate;1", "unknown header keyword"),
        (4, "%;type;0;OVT_Dup;map", "declared twice"),
        (2, "%;type;0;OVT_QP;scalar", "unknown type kind"),
    ],
)
def test_header_violations_name_the_line(tmp_path: Path, index: int, line: str, message: str) -> None:
    lines = list(HEADER)
    if message == "declared twice":
        lines.insert(index, line)
    else:
        lines[index] = line
    result = lint(tmp_path, lines)
    assert result.returncode == 1
    assert message in result.stderr
    assert f":{index + 1}:" in result.stderr


def test_header_after_data_is_rejected(tmp_path: Path) -> None:
    result = lint(tmp_path, [*HEADER, "0;0;0;8;8;0;30", "%;type;99;OVT_Late;map"])
    assert result.returncode == 1
    assert "after the first data row" in result.stderr


def test_unreadable_file_is_usage_error(tmp_path: Path) -> None:
    result = subprocess.run(
        [sys.executable, "-I", str(SCRIPT), str(tmp_path / "missing.csv")],
        capture_output=True,
        text=True,
        check=False,
    )
    assert result.returncode == 2
