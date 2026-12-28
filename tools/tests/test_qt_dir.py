# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/qt_dir.sh: the Qt folder that setup-ovt shares between the runners of a self-hosted Mac."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "ci" / "qt_dir.sh"
KEY = "a" * 64
OLD = "b" * 64
DAY = 24 * 3600

pytestmark = pytest.mark.skipif(shutil.which("bash") is None, reason="needs bash")


@pytest.fixture(autouse=True)
def python_on_path(tmp_path_factory: pytest.TempPathFactory, monkeypatch: pytest.MonkeyPatch) -> None:
    """--publish calls `python` (setup-ovt's venv in CI); point it at this interpreter."""
    shim = tmp_path_factory.mktemp("shim")
    (shim / "python").symlink_to(sys.executable)
    monkeypatch.setenv("PATH", f"{shim}{os.pathsep}{os.environ['PATH']}")


def base_env() -> dict[str, str]:
    env = dict(os.environ)
    env.pop("OVT_QT_DIR_FREE_GB", None)
    return env


def parse(stdout: str) -> dict[str, str]:
    return dict(line.split("=", 1) for line in stdout.splitlines() if "=" in line)


def run(base: Path, fallback: Path, free_gb: int | None, key: str = KEY, need: str = "10",
        env: dict[str, str] | None = None) -> tuple[int, dict, str]:  # fmt: skip
    env = dict(env or base_env())
    if free_gb is not None:
        env["OVT_QT_DIR_FREE_GB"] = str(free_gb)
    r = subprocess.run(["bash", str(SCRIPT), str(base), key, need, str(fallback)], capture_output=True, text=True,
                       env=env, check=False)  # fmt: skip
    return r.returncode, parse(r.stdout), r.stderr


def publish(staging: Path | str, final: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["bash", str(SCRIPT), "--publish", str(staging), str(final)], capture_output=True,
                          text=True, env=base_env(), check=False)  # fmt: skip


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


def age(path: Path, seconds: float) -> None:
    t = time.time() - seconds
    os.utime(path, (t, t))


# --- choosing the folder ---------------------------------------------------------------------------------------


def test_a_complete_kit_is_used_even_with_no_free_space(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    kit = make_kit(base / KEY)
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 0)
    assert rc == 0
    assert out == {"dest": str(base / KEY), "final": "", "persistent": "true"}
    assert (kit / ".ovt-install-complete").is_file()
    assert (base / f"{KEY}.last-used").is_file()  # the use is stamped


def test_with_no_kit_and_enough_space_it_installs_into_a_staging_folder(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 10)
    assert rc == 0
    assert out["persistent"] == "true"
    assert out["final"] == str(base / KEY)
    staging = Path(out["dest"])
    assert staging.parent == base and staging.name.startswith(".staging.") and staging.is_dir()
    assert not (base / KEY).exists()  # nothing at the final place until --publish


def test_with_too_little_space_it_falls_back_to_the_cache_path(tmp_path: Path) -> None:
    rc, out, err = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 9)
    assert rc == 0  # the job goes on as before, it does not fail
    assert out == {"dest": str(tmp_path / "temp" / "Qt"), "final": "", "persistent": "false"}
    assert "::notice::" in err


@pytest.mark.parametrize(
    ("marker", "mkspecs", "core"),
    [(False, True, "lib/QtCore.framework"), (True, False, "lib/QtCore.framework"), (True, True, None)],
)
def test_an_incomplete_key_folder_is_never_used_and_is_removed(
    tmp_path: Path, marker: bool, mkspecs: bool, core: str | None
) -> None:
    base = tmp_path / ".ovt-qt"
    make_kit(base / KEY, marker, mkspecs, core)
    outside = make_kit(tmp_path / "elsewhere", marker=False)  # same shape outside base: never touched
    rc, out, err = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out["dest"] != str(base / KEY)
    assert not (base / KEY).exists()
    assert "not a complete kit" in err
    assert outside.is_dir()


def test_the_linux_layout_counts_as_complete(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    make_kit(base / KEY, core="lib/libQt6Core.so.6")
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 0)
    assert rc == 0
    assert out["dest"] == str(base / KEY)


def test_an_empty_key_folder_is_not_a_kit(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    (base / KEY / "6.8.3").mkdir(parents=True)
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 9)
    assert rc == 0
    assert out["persistent"] == "false"


@pytest.mark.parametrize("key", ["A" * 64, "a" * 63, "g" * 64, ""])
def test_a_bad_key_is_an_error(tmp_path: Path, key: str) -> None:
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", 40, key=key)
    assert rc == 2
    assert out == {}


# --- publishing ------------------------------------------------------------------------------------------------


def test_publish_renames_the_staging_folder_into_place(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    _, out, _ = run(base, tmp_path / "temp" / "Qt", 10)
    staging = Path(out["dest"])
    make_kit(staging)
    r = publish(staging, base / KEY)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == str(base / KEY)
    assert (base / KEY / "6.8.3" / "macos" / ".ovt-install-complete").is_file()
    assert not staging.exists()
    assert (base / f"{KEY}.last-used").is_file()
    _, out, _ = run(base, tmp_path / "temp" / "Qt", 0)  # the next job, on any runner
    assert out["dest"] == str(base / KEY)


def test_publish_refuses_an_unfinished_install(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    _, out, _ = run(base, tmp_path / "temp" / "Qt", 10)
    staging = Path(out["dest"])
    make_kit(staging, marker=False)  # install_qt.py stopped before its marker
    r = publish(staging, base / KEY)
    assert r.returncode == 1
    assert not (base / KEY).exists()


def test_when_another_runner_published_first_its_kit_is_kept(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    _, first, _ = run(base, tmp_path / "temp" / "Qt", 10)
    _, second, _ = run(base, tmp_path / "temp" / "Qt", 10)
    assert first["dest"] != second["dest"]  # two runners, two staging folders
    make_kit(Path(first["dest"]))
    make_kit(Path(second["dest"]))
    (Path(first["dest"]) / "6.8.3" / "macos" / "first").write_text("")
    assert publish(first["dest"], base / KEY).returncode == 0
    r = publish(second["dest"], base / KEY)
    assert r.returncode == 0, r.stderr
    assert "published" in r.stderr and "first" in r.stderr
    assert (base / KEY / "6.8.3" / "macos" / "first").is_file()  # the first kit stays, nothing nested inside it
    assert not (base / KEY / Path(second["dest"]).name).exists()
    assert not Path(second["dest"]).exists()


# --- cleanup ---------------------------------------------------------------------------------------------------


def test_an_older_key_is_kept_while_used_in_the_last_day(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    make_kit(base / OLD)
    (base / f"{OLD}.last-used").write_text("")
    age(base / f"{OLD}.last-used", DAY - 3600)
    rc, _, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert (base / OLD).is_dir()


def test_an_older_key_unused_for_a_day_is_removed_and_nothing_else(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    make_kit(base / OLD)
    (base / f"{OLD}.last-used").write_text("")
    age(base / f"{OLD}.last-used", DAY + 60)
    make_kit(base / ("c" * 64))  # no stamp at all: unused
    (base / "notes").mkdir()  # not a key: kept
    (base / ("b" * 63)).mkdir()  # 63 digits: kept
    (base / ("D" * 64)).mkdir()  # upper case: kept (not "B": macOS file systems ignore case, so that is OLD)
    rc, _, err = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert not (base / OLD).exists()
    assert not (base / f"{OLD}.last-used").exists()
    assert not (base / ("c" * 64)).exists()
    assert (base / "notes").is_dir()
    assert (base / ("b" * 63)).is_dir()
    assert (base / ("D" * 64)).is_dir()
    assert not list(base.glob(".trash.*"))
    assert "an older Qt key" in err


def test_stopped_installs_are_removed_only_after_the_job_limit(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    old = base / ".staging.old111"
    new = base / ".staging.new222"
    make_kit(old, marker=False)
    make_kit(new, marker=False)
    age(old, 7 * 3600)
    age(new, 3600)  # may be another runner's install in progress
    rc, _, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert not old.exists()
    assert new.is_dir()


def test_leftover_trash_is_removed(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    make_kit(base / ".trash.x1y2z3")
    rc, _, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert not list(base.glob(".trash.*"))


# --- symlinks are never followed -------------------------------------------------------------------------------


def test_a_symlinked_base_or_key_folder_is_an_error_and_its_target_survives(tmp_path: Path) -> None:
    victim = tmp_path / "victim"
    make_kit(victim, marker=False)  # would be removed if the link were followed
    base = tmp_path / ".ovt-qt"
    base.mkdir()
    (base / KEY).symlink_to(victim, target_is_directory=True)
    rc, out, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 2
    assert out == {}
    linked = tmp_path / "linked-base"
    linked.symlink_to(victim, target_is_directory=True)
    rc, out, _ = run(linked, tmp_path / "temp" / "Qt", 40)
    assert rc == 2
    assert (victim / "6.8.3" / "macos" / "bin").is_dir()


@pytest.mark.parametrize("link", ["version", "kit"])
def test_a_symlinked_version_or_kit_folder_is_not_a_kit_and_its_target_survives(tmp_path: Path, link: str) -> None:
    victim = tmp_path / "victim"
    target = make_kit(victim)  # a complete kit elsewhere
    base = tmp_path / ".ovt-qt"
    if link == "version":
        (base / KEY).mkdir(parents=True)
        (base / KEY / "6.8.3").symlink_to(victim / "6.8.3", target_is_directory=True)
    else:
        (base / KEY / "6.8.3").mkdir(parents=True)
        (base / KEY / "6.8.3" / "macos").symlink_to(target, target_is_directory=True)
    rc, out, err = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert out["dest"] != str(base / KEY)
    assert "a symlink" in err
    assert (target / ".ovt-install-complete").is_file()
    assert (target / "bin").is_dir()


# --- free space ------------------------------------------------------------------------------------------------


def test_measured_free_space_is_used_without_the_override(tmp_path: Path) -> None:
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="0")
    assert rc == 0
    assert out["persistent"] == "true"


def fake_mac(tmp_path: Path, osascript_out: str) -> dict[str, str]:
    """An environment whose uname says Darwin and whose osascript prints osascript_out."""
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    (bin_dir / "uname").write_text("#!/bin/sh\necho Darwin\n")
    (bin_dir / "osascript").write_text(f"#!/bin/sh\ncat > /dev/null\necho '{osascript_out}'\n")
    for f in bin_dir.iterdir():
        f.chmod(0o755)
    env = base_env()
    env["PATH"] = f"{bin_dir}:{env['PATH']}"
    return env


def test_macos_counts_the_important_usage_figure_when_it_is_larger(tmp_path: Path) -> None:
    # The Mini on 2026-12-27: df 12 GB, about 620 GB available for important usage (purgeable snapshots).
    env = fake_mac(tmp_path, str(620 * 1024**3))
    rc, out, _ = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="100000", env=env)
    assert rc == 0
    assert out["persistent"] == "false"  # 620 < 100000
    rc, out, err = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="600", env=env)
    assert rc == 0
    assert out["persistent"] == "true"
    assert "important usage 620 GB" in err


def test_macos_without_a_number_falls_back_to_df(tmp_path: Path) -> None:
    env = fake_mac(tmp_path, "error: no such key")
    rc, out, err = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="0", env=env)
    assert rc == 0
    assert out["persistent"] == "true"
    assert "using df" in err


def test_macos_zero_important_usage_keeps_the_df_figure(tmp_path: Path) -> None:
    # #1793's first CI run on Mini-2: "df 39 GB, available for important usage 0 GB" (no desktop login).
    env = fake_mac(tmp_path, "0")
    rc, out, err = run(tmp_path / ".ovt-qt", tmp_path / "temp" / "Qt", None, need="0", env=env)
    assert rc == 0
    assert out["persistent"] == "true"
    assert "available for important usage 0 GB" in err
    assert "GB free, df)" in err


def test_a_young_stamp_without_its_kit_is_kept(tmp_path: Path) -> None:
    # Review of #1835: another runner's --publish touches <key>.last-used before its rename; a cleanup in between must
    # not delete that stamp, or the new kit would sit unstamped and the next cleanup on another key would remove it.
    base = tmp_path / ".ovt-qt"
    base.mkdir()
    young = base / f"{OLD}.last-used"
    young.write_text("")
    old = base / f"{'c' * 64}.last-used"
    old.write_text("")
    age(old, 7 * 3600)
    rc, _, _ = run(base, tmp_path / "temp" / "Qt", 40)
    assert rc == 0
    assert young.exists()
    assert not old.exists()


def test_publish_leaves_a_fresh_stamp(tmp_path: Path) -> None:
    base = tmp_path / ".ovt-qt"
    _, out, _ = run(base, tmp_path / "temp" / "Qt", 10)
    make_kit(Path(out["dest"]))
    assert publish(out["dest"], base / KEY).returncode == 0
    stamp = base / f"{KEY}.last-used"
    assert time.time() - stamp.stat().st_mtime < 60
