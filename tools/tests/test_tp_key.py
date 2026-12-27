# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/tp_key.py: the third_party prefix key ignores Qt-only and prose edits and changes on everything else.

A stale prefix would go unnoticed, so the tests check the key changes for every kind of build input, and that an
unparseable row, an unknown row and a missing input err on the side of a new key or an error.
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "ci" / "tp_key.py"
sys.path.insert(0, str(SCRIPT.parent))

import tp_key  # noqa: E402


@pytest.fixture
def tree(tmp_path: Path) -> Path:
    """A copy of the repository's key inputs."""
    root = tmp_path / "repo"
    paths = {ROOT / "third_party" / "VERSIONS.md", *tp_key.input_files(ROOT)}
    for p in paths:
        dst = root / p.relative_to(ROOT)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(p, dst)
    return root


def key(root: Path, env: dict[str, str] | None = None) -> str:
    r = subprocess.run(
        [sys.executable, "-I", str(SCRIPT), "--root", str(root)],
        capture_output=True, text=True, check=False, env={**os.environ, **(env or {})},
    )  # fmt: skip
    assert r.returncode == 0, r.stderr
    assert re.fullmatch(r"[0-9a-f]{64}\n", r.stdout)
    return r.stdout.strip()


def edit_row(root: Path, name: str, column: int, new: str) -> None:
    path = root / "third_party" / "VERSIONS.md"
    lines = path.read_text().splitlines(keepends=True)
    for i, line in enumerate(lines):
        c = tp_key.cells(line) if line.startswith("|") else []
        if c and c[0] == name:
            c[column] = new
            lines[i] = "| " + " | ".join(c) + " |\n"
            path.write_text("".join(lines))
            return
    raise AssertionError(f"no row {name}")


def test_deterministic(tree: Path) -> None:
    assert key(tree) == key(tree)


def test_real_table_excludes_only_the_qt_style_rows() -> None:
    rows = tp_key.hashed_rows((ROOT / "third_party" / "VERSIONS.md").read_text())
    names = {tp_key.cells(r)[0] for r in rows}
    assert "Qt" not in names
    # Every row whose Build column names a third_party script is hashed.
    for line in (ROOT / "third_party" / "VERSIONS.md").read_text().splitlines():
        c = tp_key.cells(line) if line.startswith("|") else []
        if len(c) == tp_key.COLUMNS and "third_party/" in c[tp_key.BUILD_COLUMN] and ".cmake" in c[tp_key.BUILD_COLUMN]:
            assert c[0] in names


@pytest.mark.parametrize(
    ("row", "column", "value"),
    [
        ("Qt", 1, "6.9.0"),  # a Qt pin bump (#1410, #1472 edited only this row)
        ("Qt", 7, "notes about Qt modules"),
        ("Gradle / AGP", 1, "9.9 / 9.9.9"),
        ("pybind11", 1, "9.9.9"),
    ],
)
def test_edits_of_rows_the_prefix_does_not_use_keep_the_key(tree: Path, row: str, column: int, value: str) -> None:
    before = key(tree)
    edit_row(tree, row, column, value)
    assert key(tree) == before


def test_prose_outside_the_table_keeps_the_key(tree: Path) -> None:
    before = key(tree)
    path = tree / "third_party" / "VERSIONS.md"
    path.write_text(path.read_text() + "\nA new paragraph of notes.\n")
    assert key(tree) == before


@pytest.mark.parametrize(
    ("row", "column", "value"),
    [
        ("FFmpeg", 1, "n7.1.2"),  # version bump
        ("libaom", 5, "0" * 64),  # hash
        ("dav1d", 4, "0001-x.patch"),  # patches column
        ("HM", 7, "changed notes"),  # notes of a built row
        ("vcpkg baseline", 1, "`" + "1" * 40 + "`"),
        ("Android NDK", 1, "r99"),
        ("Qt", 6, "third_party/qt.cmake"),  # a Qt row that starts to be built here
    ],
)
def test_edits_of_built_rows_change_the_key(tree: Path, row: str, column: int, value: str) -> None:
    before = key(tree)
    edit_row(tree, row, column, value)
    assert key(tree) != before


def test_a_new_or_unknown_or_unparseable_row_changes_the_key(tree: Path) -> None:
    path = tree / "third_party" / "VERSIONS.md"
    text = path.read_text()
    anchor = next(line for line in text.splitlines(keepends=True) if line.startswith("| Qt |"))
    seen = {key(tree)}
    for extra in (
        "| newdep | 1.0 | MIT | https://example.org/newdep-1.0.tar.gz | | <sha> | somewhere else | |\n",
        "| Qt | 6.8.3 | GPL | tools/install_qt.py |\n",  # 4 cells: cannot be classified
    ):
        path.write_text(text.replace(anchor, anchor + extra))
        seen.add(key(tree))
    assert len(seen) == 3


@pytest.mark.parametrize(
    "rel",
    [
        "third_party/ffmpeg/configure_flags.cmake",
        "third_party/hm/CMakeLists.txt",
        "third_party/libaom/nasm3_check.cmake",
        "third_party/meson/cross_template.ini.in",
        "third_party/dav1d.cmake",
        "cmake/OvtThirdParty.cmake",
        "cmake/OvtThirdPartyCommon.cmake",
        "cmake/OvtMeson.cmake",
        "CMakePresets.json",
        # Review of the tp-key PR (Reviewer C): inputs today's key misses as well.
        "tools/apply_patches.py",
        "tools/versions_to_cmake.py",
        "cmake/OvtOptions.cmake",
        "vcpkg.json",
        "third_party/vcpkg-overlays/cli11/portfile.cmake",
        "third_party/vcpkg-triplets/arm64-linux-ovt.cmake",
    ],
)
def test_a_change_to_a_build_input_changes_the_key(tree: Path, rel: str) -> None:
    before = key(tree)
    with (tree / rel).open("a") as f:
        f.write("\n")
    assert key(tree) != before


@pytest.mark.parametrize("rel", ["third_party/ffmpeg/0099-new.patch", "plugins/ovt-plugin-aom/patches/0099-new.patch",
                                 "third_party/patches/libplacebo/0099-new.patch", "third_party/hm/extra.cmake",
                                 "third_party/vcpkg-overlays/newport/portfile.cmake",
                                 "third_party/vcpkg-triplets/riscv64-linux-ovt.cmake"])  # fmt: skip
def test_a_new_file_in_an_input_tree_changes_the_key(tree: Path, rel: str) -> None:
    before = key(tree)
    (tree / rel).parent.mkdir(parents=True, exist_ok=True)
    (tree / rel).write_text("x\n")
    assert key(tree) != before


def test_a_file_outside_the_inputs_keeps_the_key(tree: Path) -> None:
    before = key(tree)
    (tree / "third_party" / "README.md").write_text("docs\n")
    (tree / "tools").mkdir(exist_ok=True)
    (tree / "tools" / "install_qt.py").write_text("print()\n")
    assert key(tree) == before


def test_the_compiler_is_in_the_key(tree: Path, tmp_path: Path) -> None:
    fake = tmp_path / "bin" / "fakecc"
    fake.parent.mkdir()
    keys = set()
    for version in ("fakecc 13.3.0", "fakecc 13.4.0"):
        fake.write_text(f"#!/bin/sh\necho '{version}'\n")
        fake.chmod(0o755)
        keys.add(key(tree, env={"CC": str(fake)}))
    assert len(keys) == 2
    assert key(tree, env={"CC": str(fake)}) != key(tree)


def test_an_empty_table_is_an_error(tree: Path) -> None:
    (tree / "third_party" / "VERSIONS.md").write_text("# Third-party dependency pins\n\nNo table.\n")
    r = subprocess.run([sys.executable, "-I", str(SCRIPT), "--root", str(tree)], capture_output=True, text=True,
                       check=False)  # fmt: skip
    assert r.returncode == 2 and r.stdout == "" and "no table rows" in r.stderr


def test_a_missing_input_tree_is_an_error(tree: Path) -> None:
    shutil.rmtree(tree / "third_party" / "meson")
    r = subprocess.run([sys.executable, "-I", str(SCRIPT), "--root", str(tree)], capture_output=True, text=True,
                       check=False)  # fmt: skip
    assert r.returncode == 2 and r.stdout == "" and "third_party/meson/**" in r.stderr
