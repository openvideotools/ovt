# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/disk-guard.sh and tools/ci/runner-tmpdir.sh: the self-hosted runner disk checks in setup-ovt."""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
GUARD = ROOT / "tools" / "ci" / "disk-guard.sh"
TMPDIR_SCRIPT = ROOT / "tools" / "ci" / "runner-tmpdir.sh"

pytestmark = pytest.mark.skipif(shutil.which("bash") is None, reason="needs bash")


SELF = 999  # the guard's pid as the fake ps shows it (OVT_DISK_GUARD_SELF_PID)


def fake_tools(bin_dir: Path, free_gb: list[int], workers: dict[int, str], own: int | None) -> None:
    """A df that reports free_gb[i] GB free on its i-th call (the last one after that) and a ps that lists the
    `workers` (pid: elapsed time) as Runner.Worker processes, with the guard a child of worker `own`."""
    bin_dir.mkdir(parents=True)
    calls = bin_dir / "df-calls"
    calls.write_text("0")
    kb = " ".join(str(g * 1024 * 1024) for g in free_gb)
    (bin_dir / "df").write_text(
        "#!/bin/sh\n"
        f'n=$(cat "{calls}"); echo $((n + 1)) > "{calls}"\n'
        f"set -- {kb}; i=0; v=$1\n"
        'for x in "$@"; do [ "$i" -le "$n" ] && v=$x; i=$((i + 1)); done\n'
        "echo 'Filesystem 1024-blocks Used Available Capacity Mounted on'\n"
        'echo "/dev/disk3 999999999 1 $v 1% /Data"\n'
    )
    lines = [
        f"{pid} 1 {etime} /Users/ovt-build/actions-runner-{pid}/bin/Runner.Worker" for pid, etime in workers.items()
    ]
    lines += [f"{SELF} {own or 1} 00:01 /bin/bash", "1 0 99-00:00:00 /sbin/launchd"]
    (bin_dir / "ps").write_text("#!/bin/sh\ncat <<'EOT'\n" + "\n".join(lines) + "\nEOT\n")
    for tool in ("df", "ps"):
        (bin_dir / tool).chmod(0o755)


def guard(
    tmp_path: Path,
    free_gb: int | list[int],
    workers: dict[int, str] | None = None,
    own: int | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    if workers is None:
        workers, own = {500: "10:00"}, 500
    fake_tools(tmp_path / "bin", free_gb if isinstance(free_gb, list) else [free_gb], workers, own)
    full = {k: v for k, v in os.environ.items() if not k.startswith("OVT_RUNNER_")}
    full.update(
        {"OVT_RUNNER_WAIT_S": "0", "OVT_DISK_GUARD_SELF_PID": str(SELF)},
        PATH=f"{tmp_path / 'bin'}{os.pathsep}{os.environ['PATH']}",
        RUNNER_NAME="Mini-2",
    )
    full.update(env or {})
    return subprocess.run(["bash", str(GUARD), str(tmp_path)], env=full, capture_output=True, text=True, check=False)


# Three jobs on one machine; 502 and 503 started in the same second, so the lower pid counts as the earlier one.
THREE = {501: "02:30", 502: "00:20", 503: "00:20"}


@pytest.mark.parametrize(
    ("own", "job_gb", "free_gb", "ok", "need", "before"),
    [
        (501, None, 20, True, 20, 0),  # first, with no own value: 5 + 15
        (501, "15", 19, False, 20, 0),  # coverage alone needs 20
        (501, "10", 15, True, 15, 0),  # a 10 GB job alone needs 15
        (502, "10", 27, True, 27, 1),  # a 10 GB job beside one earlier job: 5 + 10 + 12
        (502, "7", 24, True, 24, 1),  # build-macos-arm64 (7) beside coverage: 26 GB free on 2026-12-29 is enough
        (502, "10", 26, False, 27, 1),  # what failed on 2026-12-29 at 10 GB
        (503, "15", 44, True, 44, 2),  # the third counts both earlier jobs: 5 + 15 + 2 x 12
        (502, "15", 21, False, 32, 1),  # 2026-12-29: coverage beside macos-asan at 21 GB free now waits
    ],
)
def test_each_job_counts_its_own_need_and_the_jobs_that_started_before_it(
    tmp_path: Path, own: int, job_gb: str | None, free_gb: int, ok: bool, need: int, before: int
) -> None:
    r = guard(tmp_path, free_gb, THREE, own, env={"OVT_RUNNER_JOB_GB": job_gb} if job_gb else None)
    assert (r.returncode == 0) is ok, r.stdout + r.stderr
    assert f"found {free_gb} GB free" in r.stdout
    assert f"need {need} GB" in r.stdout or f"needed {need} GB" in r.stdout
    assert f"+ {job_gb or 15} GB for this job + 12 GB for each of {before} Runner.Worker process(es)" in r.stdout


def test_elapsed_days_and_hours_are_read(tmp_path: Path) -> None:
    week = {"OVT_RUNNER_FRESH_S": str(7 * 86400)}
    r = guard(tmp_path, 20, {501: "1-00:00:01", 502: "23:59:59"}, own=502, env=week)
    assert "needed 32 GB" in r.stdout, r.stdout
    r = guard(tmp_path / "b", 20, {501: "1-00:00:01", 502: "23:59:59"}, own=501, env=week)
    assert r.returncode == 0 and "need 20 GB" in r.stdout, r.stdout


@pytest.mark.parametrize(
    ("earlier", "counted"),
    [("29:59", 1), ("30:00", 0), ("02:00:00", 0)],
)
def test_only_jobs_started_in_the_last_30_minutes_are_charged(tmp_path: Path, earlier: str, counted: int) -> None:
    # A job running for 30 minutes or more has written most of its tree already, so df shows it.
    r = guard(tmp_path, 100, {501: earlier, 502: "00:10"}, own=502, env={"OVT_RUNNER_JOB_GB": "10"})
    assert r.returncode == 0, r.stdout + r.stderr
    assert f"need {15 + 12 * counted} GB" in r.stdout, r.stdout
    assert (
        f"each of {counted} Runner.Worker process(es) started before it on this machine in the last 1800 s" in r.stdout
    )


def test_outside_a_runner_every_worker_counts_as_earlier(tmp_path: Path) -> None:
    r = guard(tmp_path, 100, THREE, own=None)
    assert "need 56 GB" in r.stdout, r.stdout  # 5 + 15 + 3 x 12
    r = guard(tmp_path / "b", 100, {}, own=None)
    assert "need 20 GB" in r.stdout, r.stdout


def test_it_waits_for_space_before_failing(tmp_path: Path) -> None:
    r = guard(tmp_path, [10, 11, 20], env={"OVT_RUNNER_WAIT_S": "5", "OVT_RUNNER_POLL_S": "1"})
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.count("looking again in 1 s") == 2
    assert "found 20 GB free" in r.stdout


def test_it_fails_once_the_wait_is_over(tmp_path: Path) -> None:
    r = guard(tmp_path, [10], env={"OVT_RUNNER_WAIT_S": "2", "OVT_RUNNER_POLL_S": "1"})
    assert r.returncode == 1
    assert "runner disk full: found 10 GB free" in r.stdout
    assert "needed 20 GB" in r.stdout and "waited 2 s" in r.stdout


def test_an_explicit_minimum_wins_and_says_so(tmp_path: Path) -> None:
    r = guard(tmp_path, 15, THREE, 503, env={"OVT_RUNNER_MIN_FREE_GB": "10"})
    assert r.returncode == 0, r.stdout + r.stderr
    assert "need 10 GB (OVT_RUNNER_MIN_FREE_GB)" in r.stdout


@pytest.mark.parametrize(
    "bad", [{"OVT_RUNNER_MIN_FREE_GB": "ten"}, {"OVT_RUNNER_JOB_GB": "8.5"}, {"OVT_RUNNER_FRESH_S": "-1"}]
)
def test_a_setting_that_is_not_a_whole_number_fails(tmp_path: Path, bad: dict[str, str]) -> None:
    r = guard(tmp_path, 100, env=bad)
    assert r.returncode == 2
    assert "whole numbers" in r.stdout


def tmpdir_run(runner_temp: str | None, tmpdir: str) -> subprocess.CompletedProcess[str]:
    env = {k: v for k, v in os.environ.items() if k not in ("RUNNER_TEMP", "TMPDIR")}
    env["TMPDIR"] = tmpdir
    if runner_temp is not None:
        env["RUNNER_TEMP"] = runner_temp
    return subprocess.run(["bash", str(TMPDIR_SCRIPT)], env=env, capture_output=True, text=True, check=False)


def test_tmpdir_moves_to_a_runner_temp_that_is_not_longer(tmp_path: Path) -> None:
    runner_temp = tmp_path / "_temp"
    runner_temp.mkdir()
    old = str(tmp_path / ("T" * 20)) + "/"  # macOS's TMPDIR ends in a slash, which does not count
    r = tmpdir_run(str(runner_temp), old)
    assert r.returncode == 0, r.stderr
    assert r.stdout == f"TMPDIR={runner_temp}\n"


def test_tmpdir_stays_when_runner_temp_is_longer(tmp_path: Path) -> None:
    runner_temp = tmp_path / ("x" * 40)
    runner_temp.mkdir()
    r = tmpdir_run(str(runner_temp), str(tmp_path / "T"))
    assert r.returncode == 0
    assert r.stdout == ""
    assert "Unix socket paths do not grow" in r.stderr


def test_tmpdir_stays_without_runner_temp(tmp_path: Path) -> None:
    r = tmpdir_run(None, "/var/folders/ab/cdefgh/T/")
    assert r.returncode == 0
    assert r.stdout == ""
    assert "RUNNER_TEMP is not a folder" in r.stderr


DROP = ROOT / "tools" / "ci" / "drop-build-trees.sh"


def test_drop_build_trees_keeps_what_actions_cache_saves_later(tmp_path: Path) -> None:
    build = tmp_path / "build"
    for d in ("macos-arm64-debug/core", "coverage", "third_party/macos-arm64-debug", "vcpkg-archives", ".cmake"):
        (build / d).mkdir(parents=True)
        (build / d / "f").write_bytes(b"x" * 4096)
    (tmp_path / "src.cpp").write_text("kept")
    r = subprocess.run(["bash", str(DROP), str(tmp_path)], capture_output=True, text=True, check=False)
    assert r.returncode == 0, r.stdout + r.stderr
    assert sorted(p.name for p in build.iterdir()) == ["third_party", "vcpkg-archives"]
    assert (build / "third_party" / "macos-arm64-debug" / "f").exists()
    assert (tmp_path / "src.cpp").read_text() == "kept"
    assert "deleted build/macos-arm64-debug" in r.stdout and "deleted build/.cmake" in r.stdout


@pytest.mark.parametrize("layout", ["no-build", "no-workspace", "symlinked-build"])
def test_drop_build_trees_deletes_nothing_without_a_real_build_folder(tmp_path: Path, layout: str) -> None:
    outside = tmp_path / "outside"
    outside.mkdir()
    (outside / "keep").write_text("x")
    ws = tmp_path / "ws"
    if layout != "no-workspace":
        ws.mkdir()
    if layout == "symlinked-build":
        (ws / "build").symlink_to(outside)
    r = subprocess.run(["bash", str(DROP), str(ws)], capture_output=True, text=True, check=False)
    assert r.returncode == 0, r.stdout + r.stderr
    assert (outside / "keep").exists()


def test_drop_build_trees_warns_and_exits_0_when_a_deletion_fails(tmp_path: Path) -> None:
    # A fake rm that fails, as a permission or busy-file error would (the tests may run as root, which ignores modes).
    fake = tmp_path / "bin"
    fake.mkdir()
    (fake / "rm").write_text("#!/bin/sh\necho 'rm: build/macos-arm64-debug: Permission denied' >&2\nexit 1\n")
    (fake / "rm").chmod(0o755)
    ws = tmp_path / "ws"
    (ws / "build" / "macos-arm64-debug").mkdir(parents=True)
    env = {**os.environ, "PATH": f"{fake}{os.pathsep}{os.environ['PATH']}"}
    r = subprocess.run(["bash", str(DROP), str(ws)], env=env, capture_output=True, text=True, check=False)
    assert r.returncode == 0, r.stdout + r.stderr
    assert (
        "::warning::drop-build-trees: could not delete build/macos-arm64-debug: rm: build/macos-arm64-debug: Permission denied"
        in r.stdout
    )
    assert "(1 failed)" in r.stdout
