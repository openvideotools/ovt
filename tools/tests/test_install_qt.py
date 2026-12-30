# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/install_qt.py (WI-0.018) with a fake `aqt` module and fake qmake; no network."""

from __future__ import annotations

import functools
import os
import subprocess
import sys
import textwrap
import time
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import install_qt  # noqa: E402

FAKE_AQT = textwrap.dedent(
    """
    import os, sys
    from pathlib import Path
    # argv: install-qt HOST TARGET VERSION ARCH -O DEST -m MODULES...
    _, host, target, version, arch = sys.argv[1:6]
    dest = Path(sys.argv[sys.argv.index("-O") + 1])
    mods = sys.argv[sys.argv.index("-m") + 1:]
    kit = {"clang_64": "macos", "linux_gcc_64": "gcc_64", "linux_gcc_arm64": "gcc_arm64"}.get(arch, arch)
    with open(os.environ["FAKE_AQT_LOG"], "a") as log:
        log.write(" ".join([host, target, version, arch, *mods]) + "\\n")
    if os.environ.get("FAKE_AQT_FAIL"):
        sys.exit(3)
    qmake = dest / version / kit / "bin" / "qmake"
    qmake.parent.mkdir(parents=True, exist_ok=True)
    qmake.write_text("#!/bin/sh\\necho " + os.environ.get("FAKE_QT_VERSION", version) + "\\n")
    qmake.chmod(0o755)
    if os.environ.get("FAKE_AQT_FAIL_AFTER"):
        sys.exit(4)  # stopped partway: qmake is there, the rest of the kit may not be
    """
)

HOST_IS_SUPPORTED = sys.platform in ("linux", "darwin")


@pytest.fixture
def fake(tmp_path, monkeypatch):
    mod = tmp_path / "fakeaqt" / "aqt"
    mod.mkdir(parents=True)
    (mod / "__init__.py").write_text("")
    (mod / "__main__.py").write_text(FAKE_AQT)
    log = tmp_path / "aqt.log"
    monkeypatch.setenv("PYTHONPATH", str(tmp_path / "fakeaqt"))
    monkeypatch.setenv("FAKE_AQT_LOG", str(log))
    return log


def run(*args: str, env: dict | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, "-I", str(TOOLS / "install_qt.py"), *args],
        capture_output=True, text=True, env={**os.environ, **(env or {})},
        check=False,
    )  # fmt: skip


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_plan_desktop_and_android():
    kits = install_qt.plan(["desktop", "android"])
    assert [k[1] for k in kits] == ["desktop", "android", "android"]
    assert [k[3] for k in kits][1:] == ["android_arm64_v8a", "android_x86_64"]
    assert len(install_qt.plan(["desktop"])) == 1


def test_aqt_command_passes_only_addon_modules(tmp_path):
    cmd = install_qt.aqt_command(tmp_path, "linux", "desktop", "linux_gcc_64")
    assert cmd[1:5] == ["-m", "aqt", "install-qt", "linux"]
    mods = cmd[cmd.index("-m", 3) + 1 :]
    assert mods == ["qtshadertools", "qtquick3d", "qtgraphs", "qtimageformats"]
    assert not {"qtbase", "qtdeclarative", "qtsvg"} & set(mods)


@pytest.mark.parametrize(
    "system,machine,expected",
    [
        ("Darwin", "arm64", ("mac", "clang_64", "macos")),
        ("Darwin", "x86_64", ("mac", "clang_64", "macos")),
        ("Linux", "x86_64", ("linux", "linux_gcc_64", "gcc_64")),
        ("Linux", "aarch64", ("linux_arm64", "linux_gcc_arm64", "gcc_arm64")),
    ],
)
def test_host_kit(monkeypatch, system, machine, expected):
    monkeypatch.setattr(install_qt.platform, "system", lambda: system)
    monkeypatch.setattr(install_qt.platform, "machine", lambda: machine)
    assert install_qt.host_kit() == expected


def test_unsupported_host(monkeypatch):
    monkeypatch.setattr(install_qt.platform, "system", lambda: "Windows")
    with pytest.raises(install_qt.UnsupportedHost):
        install_qt.host_kit()


def test_requires_target():
    assert run().returncode == 2


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_install_then_skip(tmp_path, fake):
    # AT1: every requested kit gets qmake 6.8.3; AT2: the re-run skips and is fast.
    dest = tmp_path / "Qt"
    args = ["--target", "desktop", "--target", "android", "--dest", str(dest)]
    r = run(*args)
    assert r.returncode == 0, r.stderr
    root = dest / "6.8.3"
    assert r.stdout.strip().splitlines()[-1] == f"QT_ROOT_DIR={root}"
    kits = [install_qt.host_kit()[2], "android_arm64_v8a", "android_x86_64"]
    for kit in kits:
        q = subprocess.run(
            [str(root / kit / "bin" / "qmake"), "-query", "QT_VERSION"],
            check=False,
            capture_output=True,
            text=True,
        )
        assert q.stdout.strip() == "6.8.3"
    lines = fake.read_text().splitlines()
    assert len(lines) == 3
    assert lines[0].endswith("qtshadertools qtquick3d qtgraphs qtimageformats")

    t0 = time.monotonic()
    r2 = run(*args)
    assert r2.returncode == 0 and "skipped" in r2.stderr
    assert time.monotonic() - t0 < 5
    assert len(fake.read_text().splitlines()) == 3  # aqt not called again
    assert r2.stdout == r.stdout  # deterministic output


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_wrong_version_is_rejected(tmp_path, fake):
    r = run(
        "--target",
        "desktop",
        "--dest",
        str(tmp_path / "Qt"),
        env={"FAKE_QT_VERSION": "6.7.0"},
    )
    assert r.returncode == 1 and "did not print 6.8.3" in r.stderr
    assert "QT_ROOT_DIR" not in r.stdout


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_aqt_failure_propagates(tmp_path, fake):
    r = run(
        "--target",
        "desktop",
        "--dest",
        str(tmp_path / "Qt"),
        env={"FAKE_AQT_FAIL": "1"},
    )
    assert r.returncode == 3 and "aqt failed" in r.stderr


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_a_kit_from_a_stopped_install_is_installed_again(tmp_path, fake):
    # The install stops after qmake exists: no marker, so the next run installs the kit again instead of skipping it.
    dest = tmp_path / "Qt"
    args = ["--target", "desktop", "--dest", str(dest)]
    kit = dest / "6.8.3" / install_qt.host_kit()[2]
    r = run(*args, env={"FAKE_AQT_FAIL_AFTER": "1"})
    assert r.returncode == 4 and "aqt failed" in r.stderr
    assert (kit / "bin" / "qmake").exists()
    assert not (kit / install_qt.MARKER).exists()

    r2 = run(*args)
    assert r2.returncode == 0, r2.stderr
    assert "skipped" not in r2.stderr
    assert "has no completion marker" in r2.stderr and "installing it again" in r2.stderr
    assert len(fake.read_text().splitlines()) == 2  # aqt ran again
    assert (kit / install_qt.MARKER).read_text() == install_qt.marker_text()

    r3 = run(*args)
    assert r3.returncode == 0 and "skipped" in r3.stderr
    assert len(fake.read_text().splitlines()) == 2


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_no_marker_when_qmake_disagrees_or_marker_is_stale(tmp_path, fake):
    dest = tmp_path / "Qt"
    args = ["--target", "desktop", "--dest", str(dest)]
    kit = dest / "6.8.3" / install_qt.host_kit()[2]
    r = run(*args, env={"FAKE_QT_VERSION": "6.7.0"})
    assert r.returncode == 1 and not (kit / install_qt.MARKER).exists()

    assert run(*args).returncode == 0
    (kit / install_qt.MARKER).write_text("qt 6.8.3\nmodules qtshadertools\n")  # another module set
    r2 = run(*args)
    assert r2.returncode == 0 and "installing it again" in r2.stderr
    assert (kit / install_qt.MARKER).read_text() == install_qt.marker_text()


# A stand-in for aqt's installer: a spawn pool of 4 workers that ignore SIGINT, as aqtinstall 3.1 starts. Each worker
# appends its pid to $FAKE_POOL_PIDS as it starts (the pool starts all four at once), and the installer either sleeps
# (to be killed) or exits at once and leaves a sleeping child behind. (Until 2026-12-28 the pids came from the tasks
# a worker ran, which on a slow start can be fewer than 4 workers.)
FAKE_POOL = textwrap.dedent(
    """
    import multiprocessing, os, signal, subprocess, sys, time

    import multiprocessing.synchronize as mps

    _init = mps.SemLock.__init__

    def _record(self, *a, **k):  # every named semaphore this process creates, for the leak check
        _init(self, *a, **k)
        name = getattr(self._semlock, "name", None)
        if name:
            with open(os.environ["FAKE_POOL_SEMS"], "a") as f:
                f.write(name + "\\n")

    mps.SemLock.__init__ = _record

    def start_worker(out):
        signal.signal(signal.SIGINT, signal.SIG_IGN)
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o644)
        os.write(fd, f"{os.getpid()}\\n".encode())  # one short O_APPEND write: never half a line
        os.close(fd)

    if __name__ == "__main__":
        out = os.environ["FAKE_POOL_PIDS"]
        if sys.argv[1] == "fake-tracker":  # a resource tracker that is still starting up: SIGTERM would kill it
            code = (
                "from multiprocessing.resource_tracker import main; import os, sys, time; "
                "open(sys.argv[1], 'w').write(str(os.getpid())); time.sleep(1.0); open(sys.argv[2], 'w').write('done')"
            )
            subprocess.Popen([sys.executable, "-c", code, out, out + ".cleaned"])
            time.sleep(60)
        if sys.argv[1] == "leave-child":
            child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
            open(out, "w").write(f"{child.pid}\\n")
            sys.exit(0)
        pool = multiprocessing.get_context("spawn").Pool(4, start_worker, (out,))
        time.sleep(60)
    """
)


def _alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    stat = Path(f"/proc/{pid}/stat")
    try:
        return stat.read_text().rsplit(")", 1)[1].split()[0] != "Z"  # a zombie has ended; only its reaper is late
    except OSError:
        return True  # no /proc (macOS): launchd reaps orphans, so a pid that answers is running


def _wait_until(cond, timeout: float = 20.0) -> bool:
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if cond():
            return True
        time.sleep(0.1)
    return cond()


def _run_aqt_driver(tmp_path: Path, mode: str) -> tuple[subprocess.Popen[bytes], Path]:
    fake = tmp_path / "fake_pool.py"
    fake.write_text(FAKE_POOL)
    pids = tmp_path / "pids.txt"
    driver = (
        f"import sys; sys.path.insert(0, {str(TOOLS)!r}); import install_qt; "
        f"sys.exit(install_qt.run_aqt([sys.executable, {str(fake)!r}, {mode!r}]))"
    )
    env = dict(os.environ, FAKE_POOL_PIDS=str(pids), FAKE_POOL_SEMS=str(tmp_path / "sems.txt"))
    return subprocess.Popen([sys.executable, "-c", driver], env=env, stderr=subprocess.DEVNULL), pids


@functools.cache
def _libc():
    import ctypes
    import ctypes.util

    libc = ctypes.CDLL(ctypes.util.find_library("c") or None, use_errno=True)
    libc.sem_open.restype = ctypes.c_void_p
    libc.sem_open.argtypes = [ctypes.c_char_p, ctypes.c_int]
    return libc


def _semaphore_exists(name: str) -> bool:
    """sem_open(name, 0) through libc: True while the named semaphore exists. Opening it changes nothing."""
    import ctypes

    libc = _libc()
    sem = libc.sem_open(name.encode(), 0)
    if sem in (None, ctypes.c_void_p(-1).value):  # SEM_FAILED
        return False
    libc.sem_close(ctypes.c_void_p(sem))
    return True


def _leaked_semaphores(tmp_path: Path) -> list[str]:
    """The fake pool's named semaphores that still exist after waiting for the tracker. They are unlinked here, so a
    failing run leaves nothing behind either."""
    import _multiprocessing

    names = (tmp_path / "sems.txt").read_text().split() if (tmp_path / "sems.txt").exists() else []
    _wait_until(lambda: not any(_semaphore_exists(n) for n in names), timeout=10)
    leaked = [n for n in names if _semaphore_exists(n)]
    for name in leaked:
        _multiprocessing.sem_unlink(name)
    return leaked


def _pids(path: Path) -> list[int]:
    return [int(p) for p in path.read_text().split()] if path.exists() else []


@pytest.mark.skipif(os.name != "posix", reason="process groups are POSIX; Windows keeps subprocess.run")
@pytest.mark.parametrize("signum", ["SIGTERM", "SIGINT"])
def test_a_signal_kills_aqt_and_its_worker_pool(tmp_path: Path, signum: str) -> None:
    import signal

    proc, pids_file = _run_aqt_driver(tmp_path, "pool")
    assert _wait_until(lambda: len(_pids(pids_file)) >= 4, timeout=60), "the fake pool did not start"
    workers = _pids(pids_file)
    assert all(_alive(p) for p in workers)
    proc.send_signal(getattr(signal, signum))
    assert proc.wait(timeout=20) == 128 + getattr(signal, signum)
    assert _wait_until(lambda: not any(_alive(p) for p in workers)), f"workers left: {workers}"
    # The pool's named semaphores are gone too. SIGKILLed together with its workers, multiprocessing's resource
    # tracker never unlinked them; macOS keeps such a name until a reboot, and the Mini's table filled up (#1834).
    names = (tmp_path / "sems.txt").read_text().split()
    assert names, "the fake pool recorded no semaphores"
    assert _leaked_semaphores(tmp_path) == []


@pytest.mark.skipif(os.name != "posix", reason="process groups are POSIX; Windows keeps subprocess.run")
def test_the_resource_tracker_is_never_signalled_and_finishes_its_clean_up(tmp_path: Path) -> None:
    # #1951: the tracker ignores SIGTERM only once it has started up, so a signal to the whole group in its first
    # moments killed it and leaked the pool's semaphores. This one keeps the default SIGTERM action throughout.
    import signal

    proc, pids_file = _run_aqt_driver(tmp_path, "fake-tracker")
    assert _wait_until(lambda: len(_pids(pids_file)) >= 1, timeout=60), "the fake tracker did not start"
    tracker = _pids(pids_file)[0]
    proc.send_signal(signal.SIGTERM)
    assert proc.wait(timeout=20) == 128 + signal.SIGTERM
    assert _wait_until(lambda: (tmp_path / "pids.txt.cleaned").exists(), timeout=10), "the tracker was killed"
    assert _wait_until(lambda: not _alive(tracker)), "the tracker did not exit by itself"


@pytest.mark.skipif(os.name != "posix", reason="process groups are POSIX; Windows keeps subprocess.run")
def test_a_process_aqt_leaves_behind_is_killed_when_aqt_exits(tmp_path: Path) -> None:
    proc, pids_file = _run_aqt_driver(tmp_path, "leave-child")
    assert proc.wait(timeout=20) == 0
    left = _pids(pids_file)
    assert left
    assert _wait_until(lambda: not any(_alive(p) for p in left)), f"left behind: {left}"


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_check_only_never_installs(tmp_path, fake):
    dest = tmp_path / "Qt"
    r = run("--target", "desktop", "--dest", str(dest), "--check-only")
    assert r.returncode == 1
    assert "--check-only: not installing" in r.stderr
    assert not fake.exists()  # aqt never ran
    assert run("--target", "desktop", "--dest", str(dest)).returncode == 0
    r2 = run("--target", "desktop", "--dest", str(dest), "--check-only")
    assert r2.returncode == 0 and "skipped" in r2.stderr
    assert r2.stdout.strip() == f"QT_ROOT_DIR={dest / '6.8.3'}"
    assert len(fake.read_text().splitlines()) == 1


def _table_with_room(monkeypatch, room: int) -> None:
    """A fake machine table with `room` free places: install_qt creates and unlinks only fake names."""
    import errno

    made: set[str] = set()

    def create(name: str) -> None:
        if len(made) >= room:
            raise OSError(errno.ENOSPC, "No space left on device")
        made.add(name)

    def unlink(name: str) -> bool:
        if name in made:
            made.remove(name)
            return True
        return False

    monkeypatch.setattr(install_qt, "_create_named", create)
    monkeypatch.setattr(install_qt, "_unlink_named", unlink)


def test_this_runners_leftover_set_does_not_count_against_it(monkeypatch):
    # A killed probe left its whole set and filled the table: the next probe removes the set first, so it sees room.
    _table_with_room(monkeypatch, 1000)
    for name in install_qt._probe_names(1000):
        install_qt._create_named(name)
    assert install_qt.free_semaphores(1000) == 1000


def test_a_full_semaphore_table_is_named(tmp_path, monkeypatch, capsys):
    _table_with_room(monkeypatch, 0)
    assert install_qt.semaphores_full()
    if HOST_IS_SUPPORTED:
        assert install_qt.main(["--target", "desktop", "--dest", str(tmp_path / "Qt")]) == 3
        assert "fewer than 16 POSIX named semaphores can be created" in capsys.readouterr().err


def test_a_nearly_full_semaphore_table_counts_as_full(monkeypatch):
    # The Mini on 2026-12-28: one process could still create 3 Locks, and aqt's pool then failed (#1834).
    _table_with_room(monkeypatch, 3)
    assert install_qt.semaphores_full()


def test_free_semaphores_counts_up_to_the_limit(monkeypatch):
    _table_with_room(monkeypatch, 40)
    assert install_qt.free_semaphores(1000) == 40
    _table_with_room(monkeypatch, 5000)
    assert install_qt.free_semaphores(1000) == 1000


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_a_low_semaphore_table_warns_before_anything_else(tmp_path, monkeypatch, capsys):
    # Also with --check-only, the path a job takes when it reuses the Mini's shared kit: the warning comes every run.
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    _table_with_room(monkeypatch, 300)
    assert install_qt.main(["--target", "desktop", "--dest", str(tmp_path / "Qt"), "--check-only"]) == 1
    err = capsys.readouterr().err
    assert err.startswith("::warning::install_qt: only 300 POSIX named semaphores")
    assert "#1834" in err


@pytest.mark.skipif(not HOST_IS_SUPPORTED, reason="host kits exist for Linux and macOS only")
def test_plenty_of_semaphores_print_nothing(tmp_path, monkeypatch, capsys):
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    _table_with_room(monkeypatch, 1000)
    assert install_qt.main(["--target", "desktop", "--dest", str(tmp_path / "Qt"), "--check-only"]) == 1
    assert "POSIX named semaphores" not in capsys.readouterr().err  # (tmp_path holds the test name)


def test_the_probe_uses_real_names_and_leaves_none():
    # Names, not open semaphores, fill macOS's table (xnu psem_cache_add / psem_cache_delete), so the probe must
    # create real names and unlink them all again.
    names = install_qt._probe_names(1000)
    assert len(set(names)) == 1000 and all(len(n) <= 30 for n in names)
    assert install_qt.free_semaphores(1000) == 1000
    assert [n for n in names if _semaphore_exists(n)] == []


def test_a_killed_probe_leaves_one_set_and_the_next_run_removes_it():
    driver = textwrap.dedent(
        f"""
        import os, signal, sys
        sys.path.insert(0, {str(TOOLS)!r})
        import install_qt
        _create = install_qt._create_named
        made = []
        def create(name):
            _create(name)
            made.append(name)
            if len(made) == 50:
                os.kill(os.getpid(), signal.SIGKILL)
        install_qt._create_named = create
        install_qt.free_semaphores(1000)
        """
    )
    proc = subprocess.run([sys.executable, "-c", driver], check=False)
    assert proc.returncode == -9
    names = install_qt._probe_names(1000)
    assert sum(_semaphore_exists(n) for n in names) == 50  # the kill left its 50 names, all from the fixed set
    assert install_qt.free_semaphores(1000) == 1000
    assert [n for n in names if _semaphore_exists(n)] == []
