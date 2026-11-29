# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/check_c_api.py (WI-1.511) on a miniature header set, and on the repository's own lists."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "check_c_api.py"
REPO = Path(__file__).resolve().parents[2]

HEADER = """#define OVT_API __attribute__((visibility("default")))
OVT_API ovt_status ovt_alpha(int a,
                             int b);
OVT_API const char* ovt_beta(void);
OVT_API uint64_t ovt_gamma(const ovt_File*);
"""
VERSION_H = "#define OVT_API_VERSION_MAJOR 1\n#define OVT_API_VERSION_MINOR 0\n#define OVT_API_VERSION_PATCH 0\n"


def _mini(root: Path) -> Path:
    inc = root / "core" / "include" / "ovt"
    inc.mkdir(parents=True)
    (inc / "thing.h").write_text(HEADER, encoding="utf-8")
    (inc / "version.h").write_text(VERSION_H, encoding="utf-8")
    (inc / "abi").mkdir()
    (inc / "abi" / "plugin_v1.h").write_text("OVT_API int ovt_not_a_library_symbol(void);\n", encoding="utf-8")
    return root


def _run(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, "-I", str(SCRIPT), *args], capture_output=True, text=True, check=False)


def test_write_then_check_round_trips(tmp_path: Path) -> None:
    root = _mini(tmp_path)
    assert _run("--source-dir", str(root), "--write").returncode == 0
    map_text = (root / "core" / "ovt_core.map").read_text(encoding="utf-8")
    assert "OVT_1.0 {" in map_text
    assert map_text.index("ovt_alpha;") < map_text.index("ovt_beta;") < map_text.index("ovt_gamma;")
    assert "ovt_not_a_library_symbol" not in map_text  # abi/ headers declare plugin entry points
    exports = (root / "core" / "ovt_core.exports").read_text(encoding="utf-8").splitlines()
    assert [line for line in exports if not line.startswith("#")] == ["_ovt_alpha", "_ovt_beta", "_ovt_gamma"]
    result = _run("--source-dir", str(root))
    assert result.returncode == 0, result.stdout
    assert "3 C API functions" in result.stdout


def test_missing_and_extra_symbols_are_named(tmp_path: Path) -> None:
    root = _mini(tmp_path)
    _run("--source-dir", str(root), "--write")
    header = root / "core" / "include" / "ovt" / "thing.h"
    header.write_text(HEADER + "OVT_API void ovt_delta(void);\n", encoding="utf-8")
    exports = root / "core" / "ovt_core.exports"
    exports.write_text(
        exports.read_text(encoding="utf-8").replace("_ovt_beta\n", "_ovt_beta\n_ovt_stale\n"), encoding="utf-8"
    )
    result = _run("--source-dir", str(root))
    assert result.returncode == 1
    assert "missing from ovt_core.map: ovt_delta" in result.stdout
    assert "missing from ovt_core.exports: ovt_delta" in result.stdout
    assert "in ovt_core.exports but declared in no header: ovt_stale" in result.stdout


def test_version_node_must_match_the_header(tmp_path: Path) -> None:
    root = _mini(tmp_path)
    _run("--source-dir", str(root), "--write")
    (root / "core" / "include" / "ovt" / "version.h").write_text(
        VERSION_H.replace("MINOR 0", "MINOR 1"), encoding="utf-8"
    )
    result = _run("--source-dir", str(root))
    assert result.returncode == 1
    assert "OVT_1.0 differs from OVT_API_VERSION (1, 1)" in result.stdout


def test_repository_lists_agree_with_the_headers() -> None:
    result = _run("--source-dir", str(REPO))
    assert result.returncode == 0, result.stdout + result.stderr
