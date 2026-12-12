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


# --sources (WI-1.511b): rule 8 on the definitions under core/src/.
NX_HEADER = HEADER.replace(");\n", ") OVT_NOEXCEPT;\n")
SOURCES = """#include "api/last_error.hpp"
extern "C" {

// guarded: the first statement enters ovt::api::guarded()
OVT_API ovt_status ovt_alpha(int a, int b) noexcept {
  return ovt::api::guarded("thing", [&] { return thing::run(a, b); });
}

// trivial: a literal, no call
OVT_API const char* ovt_beta(void) noexcept { return "beta"; /* thing::not_a_call() */ }

// trivial: an argument-less accessor of the handle
OVT_API uint64_t ovt_gamma(const ovt_File* f) noexcept {
  return f == nullptr ? 0 : f->file->size();
}

}  // extern "C"
"""


def _mini_sources(root: Path, sources: str = SOURCES) -> Path:
    _mini(root)
    (root / "core" / "include" / "ovt" / "thing.h").write_text(NX_HEADER, encoding="utf-8")
    src = root / "core" / "src" / "api"
    src.mkdir(parents=True)
    (src / "thing_api.cpp").write_text(sources, encoding="utf-8")
    return root


def test_sources_pass_on_noexcept_guarded_and_trivial_definitions(tmp_path: Path) -> None:
    root = _mini_sources(tmp_path)
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 0, result.stdout
    assert "3 C API definitions" in result.stdout


def test_sources_name_a_definition_without_noexcept(tmp_path: Path) -> None:
    root = _mini_sources(tmp_path, SOURCES.replace("ovt_beta(void) noexcept", "ovt_beta(void)"))
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 1
    assert "core/src/api/thing_api.cpp:10: ovt_beta: definition is not noexcept" in result.stdout


def test_sources_name_an_unguarded_body(tmp_path: Path) -> None:
    unguarded = SOURCES.replace(
        '  return ovt::api::guarded("thing", [&] { return thing::run(a, b); });', "  return thing::run(a, b);"
    )
    root = _mini_sources(tmp_path, unguarded)
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 1
    assert "core/src/api/thing_api.cpp:5: ovt_alpha: neither trivial nor guarded" in result.stdout


def test_sources_clear_then_catch_is_guarded_but_clear_alone_is_not(tmp_path: Path) -> None:
    body = """  ovt::api::clear_last_error();
  if (a < 0) {
    return OVT_E_INVALID_ARG;
  }
  try {
    return thing::run(a, b);
  } catch (...) {
    return ovt::api::record_current_exception("thing");
  }"""
    guarded = SOURCES.replace('  return ovt::api::guarded("thing", [&] { return thing::run(a, b); });', body)
    root = _mini_sources(tmp_path / "ok", guarded)
    assert _run("--source-dir", str(root), "--sources").returncode == 0
    no_catch = guarded.replace("catch (...)", "catch (const std::bad_alloc&)")
    root = _mini_sources(tmp_path / "bad", no_catch)
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 1
    assert "ovt_alpha: neither trivial nor guarded" in result.stdout


def test_sources_accessor_with_arguments_or_allocation_is_not_trivial(tmp_path: Path) -> None:
    calls = SOURCES.replace("f->file->size()", "f->file->read_at(0)")
    root = _mini_sources(tmp_path / "call", calls)
    assert "ovt_gamma: neither trivial nor guarded" in _run("--source-dir", str(root), "--sources").stdout
    allocates = SOURCES.replace('{ return "beta";', '{ static auto* s = new int(1); return "beta";')
    root = _mini_sources(tmp_path / "new", allocates)
    assert "ovt_beta: neither trivial nor guarded" in _run("--source-dir", str(root), "--sources").stdout


def test_sources_status_returning_trivial_body_must_clear_the_last_error(tmp_path: Path) -> None:
    stub = '  return ovt::api::guarded("thing", [&] { return thing::run(a, b); });'
    root = _mini_sources(tmp_path / "bad", SOURCES.replace(stub, "  return a < b ? OVT_E_INVALID_ARG : OVT_OK;"))
    assert "ovt_alpha: neither trivial nor guarded" in _run("--source-dir", str(root), "--sources").stdout
    cleared = SOURCES.replace(stub, "  ovt::api::clear_last_error();\n  return a < b ? OVT_E_INVALID_ARG : OVT_OK;")
    root = _mini_sources(tmp_path / "ok", cleared)
    assert _run("--source-dir", str(root), "--sources").returncode == 0


def test_sources_name_a_header_declaration_without_ovt_noexcept(tmp_path: Path) -> None:
    root = _mini_sources(tmp_path)
    header = root / "core" / "include" / "ovt" / "thing.h"
    header.write_text(NX_HEADER.replace("ovt_beta(void) OVT_NOEXCEPT;", "ovt_beta(void);"), encoding="utf-8")
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 1
    assert "core/include/ovt/thing.h:4: ovt_beta: declaration does not end with OVT_NOEXCEPT" in result.stdout


def test_sources_name_a_declared_function_without_definition(tmp_path: Path) -> None:
    root = _mini_sources(tmp_path, SOURCES.replace("OVT_API uint64_t ovt_gamma", "static uint64_t not_gamma"))
    result = _run("--source-dir", str(root), "--sources")
    assert result.returncode == 1
    assert "ovt_gamma: declared but no definition found" in result.stdout


def test_repository_sources_follow_rule_8() -> None:
    result = _run("--source-dir", str(REPO), "--sources")
    assert result.returncode == 0, result.stdout + result.stderr
