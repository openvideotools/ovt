# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/linux/check_runtime_deps.sh (WI-0.073, acceptance test 2).

Real ELF files stand in for a release binary: a tiny C program linked against libm only (baseline), and the same
program linked against libz (not on the baseline).
"""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "linux" / "check_runtime_deps.sh"

pytestmark = pytest.mark.skipif(sys.platform != "linux", reason="Linux packaging script")

CC = shutil.which("cc") or shutil.which("gcc")


def _run(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["sh", str(SCRIPT), *args], capture_output=True, text=True, check=False)


@pytest.fixture
def binaries(tmp_path: Path) -> tuple[Path, Path]:
    cc = CC
    if cc is None or shutil.which("objdump") is None:
        pytest.skip("needs a C compiler and objdump")
    assert cc is not None  # pytest.skip is untyped under the pre-commit mypy
    src = tmp_path / "a.c"
    src.write_text("#include <math.h>\nint main(void){return (int)sqrt(4.0);}\n")
    ok, bad = tmp_path / "ok", tmp_path / "bad"
    subprocess.run([cc, str(src), "-o", str(ok), "-lm"], check=True)
    # --no-as-needed: keep the NEEDED entry although nothing references libz.
    res = subprocess.run(
        [cc, str(src), "-o", str(bad), "-lm", "-Wl,--no-as-needed", "-lz"],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        pytest.skip("no libz to link against")
    return ok, bad


def test_baseline_binary_passes(binaries: tuple[Path, Path]) -> None:
    res = _run("--needed", str(binaries[0]))
    assert res.returncode == 0, res.stdout + res.stderr


def test_unlisted_needed_entry_fails_naming_it(binaries: tuple[Path, Path]) -> None:
    res = _run("--needed", str(binaries[1]))
    assert res.returncode == 1
    assert "not-on-baseline: libz.so.1" in res.stdout


def test_allow_adds_to_baseline(binaries: tuple[Path, Path]) -> None:
    assert _run("--needed", str(binaries[1]), "--allow", "libz.so.1").returncode == 0


def test_usage_errors() -> None:
    assert _run("--bogus").returncode == 2
    assert _run("/nonexistent/file").returncode == 2


def test_probe_lists_runtime_libraries() -> None:
    res = _run("--probe")
    assert res.returncode in (0, 1)
    assert "libvulkan.so.1" in res.stdout and "libxkbcommon.so.0" in res.stdout
