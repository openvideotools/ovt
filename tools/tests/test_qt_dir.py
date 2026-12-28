# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/qt_dir.sh: the per-runner Qt directory of setup-ovt on self-hosted Mac runners."""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "ci" / "qt_dir.sh"
KEY = "a" * 64
OLD = "b" * 64

pytestmark = pytest.mark.skipif(shutil.which("bash") is None, reason="needs bash")


def run(base: Path, fallback: Path, free_gb: int | None, key: str = KEY, need: str = "10") -> tuple[int, dict, str]:
    env = dict(os.environ)
    env.pop("OVT_QT_DIR_FREE_GB", None)
    if free_gb is not None:
        env["OVT_QT_DIR_FREE_GB"] = str(free_gb)
    r = subprocess.run(["bash", str(SCRIPT), str(base), key, need, str(fallback)], capture_output=True, text=True,
                       env=env, check=False)  # fmt: skip
    out = dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line)
    return r.returncode, out, r.stderr


def test_enough_space_gives_the_keyed_directory(tmp_path: Path) -> None:
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out == {"dest": str(tmp_path / ".ovt-qt" / KEY), "persistent": "true"}
    assert (tmp_path / ".ovt-qt" / KEY).is_dir()


def test_too_little_space_falls_back_to_the_cache_path(tmp_path: Path) -> None:
    rc, out, err = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 9)
    assert rc == 0  # the job goes on as before, it does not fail
    assert out == {"dest": str(tmp_path / "temp" / "Qt"), "persistent": "false"}
    assert not (tmp_path / ".ovt-qt" / KEY).exists()
    assert "::notice::" in err


def test_a_complete_kit_is_used_even_when_space_is_short(tmp_path: Path) -> None:
    kit = tmp_path / ".ovt-qt" / KEY / "6.8.3" / "macos"
    (kit / "mkspecs").mkdir(parents=True)
    (kit / "lib" / "QtCore.framework").mkdir(parents=True)
    (kit / ".ovt-install-complete").write_text("x")
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 0)
    assert rc == 0
    assert out == {"dest": str(tmp_path / ".ovt-qt" / KEY), "persistent": "true"}
    assert (kit / ".ovt-install-complete").is_file()


def test_an_empty_key_folder_still_needs_the_space(tmp_path: Path) -> None:
    (tmp_path / ".ovt-qt" / KEY / "6.8.3").mkdir(parents=True)
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 9)
    assert rc == 0
    assert out == {"dest": str(tmp_path / "temp" / "Qt"), "persistent": "false"}


def test_ten_gb_free_is_enough(tmp_path: Path) -> None:
    # Coordinator, #1793: the fallback uses the same disk, so 10 GB (setup-ovt's argument) is the line, not 25.
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 10)
    assert rc == 0
    assert out["persistent"] == "true"


def test_older_keys_are_removed_and_nothing_else(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    (base / OLD / "6.8.2").mkdir(parents=True)
    (base / "notes").mkdir()  # not a key: kept
    (base / "README").write_text("kept\n")
    outside = tmp_path / "other"
    outside.mkdir()
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out["persistent"] == "true"
    assert not (base / OLD).exists()
    assert (base / "notes").is_dir()
    assert (base / "README").is_file()
    assert outside.is_dir()


@pytest.mark.parametrize("key", ["", "abc", "A" * 64, "g" * 64, "a" * 63, "../" + "a" * 61])
def test_a_bad_key_is_an_error(tmp_path: Path, key: str) -> None:
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 40, key=key)
    assert rc == 2
    assert out == {}


def test_measured_free_space_is_used_without_the_override(tmp_path: Path) -> None:
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="0")
    assert rc == 0
    assert out["persistent"] == "true"


def fake_mac(tmp_path: Path, osascript_out: str) -> dict[str, str]:
    """A PATH whose uname says Darwin and whose osascript prints osascript_out."""
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    (bin_dir / "uname").write_text("#!/bin/sh\necho Darwin\n")
    (bin_dir / "osascript").write_text(f"#!/bin/sh\ncat > /dev/null\necho '{osascript_out}'\n")
    for f in bin_dir.iterdir():
        f.chmod(0o755)
    env = dict(os.environ)
    env.pop("OVT_QT_DIR_FREE_GB", None)
    env["PATH"] = f"{bin_dir}:{env['PATH']}"
    return env


def run_env(tmp_path: Path, env: dict[str, str], need: str) -> tuple[int, dict, str]:
    r = subprocess.run(["bash", str(SCRIPT), str(tmp_path / ".ovt-qt"), KEY, need, str(tmp_path / "temp" / "Qt")],
                       capture_output=True, text=True, env=env, check=False)  # fmt: skip
    return r.returncode, dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line), r.stderr


def test_macos_uses_the_important_usage_figure_not_df(tmp_path: Path) -> None:
    # The Mini on 2026-12-27: df 12 GB, about 620 GB available for important usage (purgeable snapshots).
    env = fake_mac(tmp_path, str(620 * 1024**3))
    rc, out, err = run_env(tmp_path, env, need="100000")  # far above any df figure here
    assert rc == 0
    assert out["persistent"] == "false"  # 620 < 100000
    rc, out, err = run_env(tmp_path, env, need="600")
    assert rc == 0
    assert out["persistent"] == "true"
    assert "important usage 620 GB" in err


def test_macos_without_a_number_falls_back_to_df(tmp_path: Path) -> None:
    env = fake_mac(tmp_path, "error: no such key")
    rc, out, err = run_env(tmp_path, env, need="0")
    assert rc == 0
    assert out["persistent"] == "true"
    assert "using df" in err


def make_kit(root: Path, marker: bool = True, mkspecs: bool = True, core: str | None = "lib/QtCore.framework") -> Path:
    kit = root / "6.8.3" / "macos"
    (kit / "bin").mkdir(parents=True)
    if marker:
        (kit / ".ovt-install-complete").write_text("qt 6.8.3\n")
    if mkspecs:
        (kit / "mkspecs").mkdir()
    if core:
        (kit / core).parent.mkdir(parents=True, exist_ok=True)
        if core.endswith(".framework"):
            (kit / core).mkdir()
        else:
            (kit / core).write_text("")
    return kit


@pytest.mark.parametrize(
    ("marker", "mkspecs", "core", "kept"),
    [
        (True, True, "lib/QtCore.framework", True),
        (True, True, "lib/libQt6Core.so.6", True),  # the Linux layout
        (False, True, "lib/QtCore.framework", False),  # a stopped install: no marker
        (True, False, "lib/QtCore.framework", False),
        (True, True, None, False),
    ],
)
def test_a_kit_left_by_a_stopped_install_is_removed(
    tmp_path: Path, marker: bool, mkspecs: bool, core: str | None, kept: bool
) -> None:
    base = tmp_path / ".ovt-qt"
    kit = make_kit(base / KEY, marker, mkspecs, core)
    outside = make_kit(tmp_path / "elsewhere", marker=False)  # same shape outside the key: never touched
    rc, out, err = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out["persistent"] == "true"
    assert kit.is_dir() is kept
    assert (base / KEY / "6.8.3").is_dir()  # only the kit folder goes
    assert outside.is_dir()
    if not kept:
        assert "a stopped install" in err


def test_a_symlinked_key_folder_is_an_error_and_its_target_survives(tmp_path: Path) -> None:
    victim = tmp_path / "victim"
    make_kit(victim, marker=False)  # would be removed if the link were followed
    base = tmp_path / ".ovt-qt"
    base.mkdir()
    (base / KEY).symlink_to(victim, target_is_directory=True)
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 2
    assert out == {}
    assert (victim / "6.8.3" / "macos" / "bin").is_dir()


@pytest.mark.parametrize("link", ["version", "kit"])
def test_a_symlinked_version_or_kit_folder_is_skipped_and_its_target_survives(tmp_path: Path, link: str) -> None:
    victim = tmp_path / "victim"
    target = make_kit(victim, marker=False)  # victim/6.8.3/macos, no marker
    base = tmp_path / ".ovt-qt"
    if link == "version":
        (base / KEY).mkdir(parents=True)
        (base / KEY / "6.8.3").symlink_to(victim / "6.8.3", target_is_directory=True)
    else:
        (base / KEY / "6.8.3").mkdir(parents=True)
        (base / KEY / "6.8.3" / "macos").symlink_to(target, target_is_directory=True)
    rc, out, err = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out["persistent"] == "true"
    assert (target / "bin").is_dir()
    assert "a symlink" in err


def test_macos_zero_important_usage_keeps_the_df_figure(tmp_path: Path) -> None:
    # #1793's first CI run on Mini-2: "df 39 GB, available for important usage 0 GB" (no desktop login).
    env = fake_mac(tmp_path, "0")
    rc, out, err = run_env(tmp_path, env, need="0")
    assert rc == 0
    assert out["persistent"] == "true"
    assert "available for important usage 0 GB" in err
    assert "GB free, df)" in err
