# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/check_glibc_floor.py: calls glibc only has after 2.28 fail, newer versions of old functions pass.

Builds two tiny shared objects with the host C compiler: one calls posix_spawn_file_actions_addchdir_np (glibc 2.29,
the call that broke main's manylinux_2_28 wheels in #1400), one calls pthread_create, which binds to GLIBC_2.34 on a
new glibc but exists in 2.28 under GLIBC_2.2.5.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "ci" / "check_glibc_floor.py"
sys.path.insert(0, str(SCRIPT.parent))

import check_glibc_floor as cgf  # noqa: E402

CC = shutil.which("cc") or shutil.which("gcc")
GLIBC = sys.platform == "linux" and any(Path(d, "libc.so.6").exists() for d in cgf.LIB_DIRS)
needs_toolchain = pytest.mark.skipif(not (CC and shutil.which("objdump") and GLIBC), reason="needs cc, objdump, glibc")

NEW_CALL = """
#include <spawn.h>
int f(posix_spawn_file_actions_t *fa) { return posix_spawn_file_actions_addchdir_np(fa, "/"); }
"""
OLD_CALL = """
#include <pthread.h>
static void *run(void *a) { return a; }
int f(void) { pthread_t t; return pthread_create(&t, 0, run, 0); }
"""


def build(tmp_path: Path, name: str, src: str) -> Path:
    assert CC is not None
    c = tmp_path / f"{name}.c"
    c.write_text(src)
    so = tmp_path / f"{name}.so"
    subprocess.run([CC, "-shared", "-fPIC", "-D_GNU_SOURCE", "-o", str(so), str(c), "-lpthread"], check=True)
    return so


def run(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, "-I", str(SCRIPT), *args], capture_output=True, text=True, check=False)


@needs_toolchain
def test_a_call_glibc_only_has_since_2_29_fails(tmp_path: Path) -> None:
    so = build(tmp_path, "new", NEW_CALL)
    r = run(str(so))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "posix_spawn_file_actions_addchdir_np@GLIBC_2.29" in r.stdout
    assert "manylinux_2_28" in r.stderr


@needs_toolchain
def test_a_newer_version_of_an_old_function_passes(tmp_path: Path) -> None:
    so = build(tmp_path, "old", OLD_CALL)
    r = run(str(so))
    assert r.returncode == 0, r.stdout + r.stderr


@needs_toolchain
def test_the_allow_list_accepts_a_reviewed_symbol(tmp_path: Path) -> None:
    so = build(tmp_path, "new", NEW_CALL)
    allow = tmp_path / "allow.txt"
    allow.write_text("# reviewed\nposix_spawn_file_actions_addchdir_np  # test only\n")
    assert run("--allow", str(allow), str(so)).returncode == 0


@needs_toolchain
def test_a_lower_floor_reports_more(tmp_path: Path) -> None:
    so = build(tmp_path, "new", NEW_CALL)
    assert run("--floor", "2.29", str(so)).returncode == 0
    assert run("--floor", "2.28", str(so)).returncode == 1


def test_a_missing_file_is_a_tool_error(tmp_path: Path) -> None:
    r = run(str(tmp_path / "missing.so"))
    assert r.returncode == 2


def test_findings_logic_with_fake_symbols(monkeypatch: pytest.MonkeyPatch) -> None:
    table = {
        Path("a.so"): [
            (True, (2, 34), "pthread_create"),  # old name, new version: fine
            (True, (2, 29), "posix_spawn_file_actions_addchdir_np"),  # new name: reported
            (True, (2, 38), "strlcpy"),  # new name: reported
            (True, (2, 2, 5), "malloc"),  # at or below the floor: fine
            (False, (2, 30), "defined_here"),  # defined, not imported: ignored
        ]
    }
    monkeypatch.setattr(cgf, "dynamic_symbols", lambda p: table[p])
    exports = {"pthread_create": (2, 2, 5), "posix_spawn_file_actions_addchdir_np": (2, 29), "malloc": (2, 2, 5)}
    out = cgf.findings([Path("a.so")], (2, 28), {"strlcpy_allowed"}, exports)
    assert [line.split(": ", 1)[1].split("@")[0] for line in out] == ["posix_spawn_file_actions_addchdir_np", "strlcpy"]
