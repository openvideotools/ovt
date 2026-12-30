#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Pinned Qt 6.8.3 installer built on aqtinstall (chapter 13 §13.3.1 and §13.10, WI-0.018).

    install_qt.py --target desktop|android [--target ...] [--dest DIR]

  --target desktop   the host kit: `macos` (macOS), `gcc_64` (Linux x86-64) or `gcc_arm64` (Linux arm64).
  --target android   `android_arm64_v8a` and `android_x86_64`, plus the host kit (Qt needs it as QT_HOST_PATH).
  --dest DIR         install root; default ~/Qt/ovt.

One `aqt install-qt` runs per kit, with `-m qtshadertools qtquick3d qtgraphs qtimageformats` (add-on modules only:
qtbase, qtdeclarative and qtsvg are implicit and aqt rejects them). A kit whose
`<dest>/6.8.3/<kit>/bin/qmake -query QT_VERSION` already prints 6.8.3 and that holds the completion marker
`<kit>/.ovt-install-complete` is skipped, so a re-run is fast. The marker is written last, only after aqt returned 0
and qmake answered, so a kit left by an install that stopped partway is installed again rather than taken as complete.
The last stdout line is `QT_ROOT_DIR=<dest>/6.8.3`; CMakePresets.json appends `/<kit>` to it.
Everything else goes to stderr. Run with `python -I`; needs aqtinstall (tools/requirements.txt).
"""

from __future__ import annotations

import argparse
import os
import platform
import signal
import subprocess
import sys
import time
from pathlib import Path

# SPEC-ASSUMPTION(#39): QT_ROOT_DIR is <dest>/6.8.3 (aqt layout), not --dest.
QT_VERSION = "6.8.3"
MODULES = (
    "qtshadertools",
    "qtquick3d",  # Qt6Graphs' CMake package needs Qt6Quick3D; without it find_package(Qt6 Graphs) fails (WI-2.485b)
    "qtgraphs",
    "qtimageformats",
)  # add-on modules only (§13.3.1)
ANDROID_KITS = ("android_arm64_v8a", "android_x86_64")
DEFAULT_DEST = Path.home() / "Qt" / "ovt"
MARKER = ".ovt-install-complete"
# How long aqt's process group gets to end after SIGTERM before SIGKILL. Well inside the about 10 s that a GitHub
# runner allows a cancelled step after SIGINT: aqt runs in its own session, so if this script were killed first, no
# SIGKILL would reach a worker that is still there (review of #1835).
GRACE_S = 5.0
# How long to wait, after the rest of the group has ended, for multiprocessing's resource tracker to unlink the
# pool's named semaphores and exit. It is never signalled (see kill_group), so this only bounds the wait; the tracker
# finishes on its own if it is still there.
TRACKER_GRACE_S = 2.0
# The command line multiprocessing gives its resource tracker (multiprocessing/resource_tracker.py, Python 3.8-3.13).
TRACKER_MARK = "from multiprocessing.resource_tracker import main"
SEMAPHORES_NEEDED = 16  # aqt's spawn pool of 4 creates about 6 named semaphores; leave room
SEMAPHORES_LOW = 1000  # fewer free than this: warn on every run, long before aqt fails (#1834); probing takes ~50 ms


def group_alive(pgid: int) -> bool:
    """True while process group pgid has a member that is not a zombie (a zombie has ended; only its reaper is late)."""
    proc_dir = Path("/proc")
    if proc_dir.is_dir():  # Linux: a container's init may never reap orphans, so look past zombies
        for stat in proc_dir.glob("[0-9]*/stat"):
            try:
                fields = stat.read_text().rsplit(")", 1)[1].split()
            except (OSError, IndexError):
                continue
            if int(fields[2]) == pgid and fields[0] != "Z":
                return True
        return False
    try:  # macOS: launchd reaps orphans at once
        os.killpg(pgid, 0)
    except (ProcessLookupError, PermissionError):
        return False
    return True


def group_members(pgid: int) -> list[tuple[int, bool]] | None:
    """(pid, is the resource tracker) for each member of process group pgid that is not a zombie; None when the
    process table cannot be read (then kill_group signals the whole group, as before #1951)."""
    members: list[tuple[int, bool]] = []
    proc_dir = Path("/proc")
    if proc_dir.is_dir():
        for stat in proc_dir.glob("[0-9]*/stat"):
            try:
                fields = stat.read_text().rsplit(")", 1)[1].split()
                if int(fields[2]) != pgid or fields[0] == "Z":
                    continue
                cmdline = (stat.parent / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace")
            except (OSError, IndexError, ValueError):
                continue
            members.append((int(stat.parent.name), TRACKER_MARK in cmdline))
        return members
    try:  # macOS: -ww so that no command line is cut to a terminal width
        out = subprocess.run(
            ["ps", "-A", "-ww", "-o", "pid=,pgid=,stat=,command="], capture_output=True, text=True, check=True
        ).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    for line in out.splitlines():
        parts = line.split(None, 3)
        if len(parts) < 3 or not parts[0].isdigit() or not parts[1].isdigit():
            continue
        if int(parts[1]) == pgid and not parts[2].startswith("Z"):
            members.append((int(parts[0]), TRACKER_MARK in (parts[3] if len(parts) > 3 else "")))
    return members


def run_aqt(cmd: list[str]) -> int:
    """Run one aqt command and leave none of its processes behind.

    aqt installs through a multiprocessing pool of 4 spawned workers (aqtinstall 3.1, Settings.concurrency). The
    workers ignore SIGINT, and the pool starts a replacement as soon as one dies, so when aqt itself is killed (a
    cancelled CI job), the workers can outlive it: the Mac Mini runners had 12 such orphans on 2026-12-24, 4 per
    runner, the oldest 33 hours old. On POSIX, aqt runs in its own process group, and the whole group is ended at
    once (no replacement can start) when this script gets SIGINT, SIGTERM or SIGHUP, and again after aqt exits, for
    any worker it left: SIGTERM, then SIGKILL for what is still there after GRACE_S (see kill_group).
    """
    if os.name != "posix":
        return subprocess.run(cmd, stdout=sys.stderr, check=False).returncode
    proc = subprocess.Popen(cmd, stdout=sys.stderr, start_new_session=True)

    tracker_waited = False

    def reap_aqt() -> None:
        if proc.returncode is None:
            try:  # reap aqt itself (Popen.poll may be blocked by the interrupted wait), so it is no zombie
                if os.waitpid(proc.pid, os.WNOHANG)[0] == proc.pid:
                    proc.returncode = -signal.SIGTERM
            except ChildProcessError:
                proc.returncode = -signal.SIGTERM

    def signal_all_but_the_tracker(sig: int) -> bool:
        """Send sig to every member of aqt's group except multiprocessing's resource tracker. False when none is
        left. Without a readable process table, the whole group gets it."""
        members = group_members(proc.pid)
        if members is None:
            try:
                os.killpg(proc.pid, sig)
            except (ProcessLookupError, PermissionError):
                return False
            return True
        others = [pid for pid, tracker in members if not tracker]
        for pid in others:
            try:
                os.kill(pid, sig)
            except (ProcessLookupError, PermissionError):
                pass
        return bool(others)

    def kill_group() -> None:
        # SIGTERM first, SIGKILL only for what is left after GRACE_S. multiprocessing's resource tracker, in the same
        # group, unlinks the pool's named semaphores once aqt and its workers are gone; killed with them, it leaked
        # about 6 per install. macOS keeps a leaked semaphore until a reboot and allows 10 000 in all: on 2026-12-28
        # the Mini's ran out, and every aqt install there failed with ENOSPC in SemLock (#1834). The tracker ignores
        # SIGTERM only once it has started up, so a signal sent to the whole group during its first moments, or the
        # SIGKILL after GRACE_S, still killed it (#1951): it is never signalled, and it exits by itself once every
        # process that could register a semaphore has ended.
        nonlocal tracker_waited
        deadline = time.monotonic() + GRACE_S
        sig = signal.SIGTERM
        while signal_all_but_the_tracker(sig):
            reap_aqt()
            if time.monotonic() >= deadline:
                if sig == signal.SIGKILL:
                    break
                sig = signal.SIGKILL
                continue
            time.sleep(0.05)
        reap_aqt()
        if tracker_waited:
            return
        tracker_waited = True
        deadline = time.monotonic() + TRACKER_GRACE_S
        while group_alive(proc.pid) and time.monotonic() < deadline:
            time.sleep(0.05)

    def on_signal(signum: int, _frame: object) -> None:
        kill_group()
        raise SystemExit(128 + signum)

    previous = {s: signal.signal(s, on_signal) for s in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
    try:
        return proc.wait()
    finally:
        kill_group()
        proc.wait()
        for s, handler in previous.items():
            signal.signal(s, handler)


class UnsupportedHost(Exception):
    pass


def host_kit() -> tuple[str, str, str]:
    """(aqt host, aqt desktop arch, kit directory name) for the machine running the script."""
    system, machine = platform.system(), platform.machine().lower()
    if system == "Darwin":
        return "mac", "clang_64", "macos"
    if system == "Linux":
        if machine in ("x86_64", "amd64"):
            return "linux", "linux_gcc_64", "gcc_64"
        if machine in ("aarch64", "arm64"):
            return "linux_arm64", "linux_gcc_arm64", "gcc_arm64"
    raise UnsupportedHost(f"unsupported host {system}/{machine}: Qt kits exist for macOS and Linux only")


def plan(targets: list[str]) -> list[tuple[str, str, str, str]]:
    """Kits to install as (aqt host, aqt target, aqt arch, kit directory), host kit first, no duplicates."""
    host, desktop_arch, desktop_dir = host_kit()
    kits = [(host, "desktop", desktop_arch, desktop_dir)]
    if "android" in targets:
        kits += [(host, "android", k, k) for k in ANDROID_KITS]
    return kits


def marker_text() -> str:
    # What the kit was installed with; a kit whose marker says anything else is installed again.
    return f"qt {QT_VERSION}\nmodules {' '.join(MODULES)}\n"


def marker_ok(qt_root: Path, kit_dir: str) -> bool:
    try:
        return (qt_root / kit_dir / MARKER).read_text() == marker_text()
    except OSError:
        return False


def write_marker(qt_root: Path, kit_dir: str) -> None:
    # Written to a temporary name and renamed, so a stop in the middle leaves no marker rather than half of one.
    path = qt_root / kit_dir / MARKER
    tmp = path.with_name(MARKER + ".tmp")
    tmp.write_text(marker_text())
    os.replace(tmp, path)


def qmake_ok(qt_root: Path, kit_dir: str) -> bool:
    qmake = qt_root / kit_dir / "bin" / "qmake"
    if not qmake.exists():
        return False
    try:
        out = subprocess.run(
            [str(qmake), "-query", "QT_VERSION"],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
    except (OSError, subprocess.TimeoutExpired):
        return False
    return out.returncode == 0 and out.stdout.strip() == QT_VERSION


def installed(qt_root: Path, kit_dir: str) -> bool:
    return marker_ok(qt_root, kit_dir) and qmake_ok(qt_root, kit_dir)


def _probe_names(limit: int) -> list[str]:
    """The fixed probe names of this machine user and runner: at most 30 characters (macOS PSEMNAMLEN 31, with the NUL)."""
    import hashlib

    who = f"{os.getuid()}:{os.environ.get('RUNNER_NAME', '')}"
    tag = hashlib.sha256(who.encode()).hexdigest()[:8]
    return [f"/ovtp-{tag}-{n}" for n in range(limit)]


def _create_named(name: str) -> None:
    """Create the named semaphore `name` and close it at once: the name stays, and so does its place in the table."""
    import _multiprocessing  # type: ignore[import-not-found]  # CPython's own, no stub

    _multiprocessing.SemLock(1, 1, 1, name, False)  # kind 1 = semaphore; dropping the object only closes it


def _unlink_named(name: str) -> bool:
    import _multiprocessing  # type: ignore[import-not-found]

    try:
        _multiprocessing.sem_unlink(name)
    except FileNotFoundError:
        return False
    return True


def free_semaphores(limit: int) -> int:
    """How many POSIX named semaphores can still be created on this machine, counting up to `limit` (macOS:
    kern.posix.sem.max, one table for the whole machine).

    aqt's spawn pool needs about 6. A name leaks when a pool is killed together with multiprocessing's resource tracker,
    and macOS keeps it until a reboot and cannot list it: on 2026-12-28 the Mini's table was full and aqt failed with
    "[Errno 28] No space left on device" (#1834).

    What counts on macOS is names, not open semaphores. In xnu's bsd/kern/posix_sem.c (main, f6217f8), sem_open
    adds a name through psem_cache_add():
        if (posix_sem_num >= posix_sem_max) { return ENOSPC; }
        posix_sem_num++;
    and sem_unlink removes it through psem_cache_delete(), even while the semaphore is still open:
        LIST_REMOVE(pcp, psem_hash); ... posix_sem_num--;
    so a held but unlinked semaphore no longer counts, and the table can't be measured with those. posix_sem_num has
    no sysctl. sem_open also takes a file descriptor, and names are at most 30 characters (PSEMNAMLEN 31). So the probe creates real names, from a fixed set per machine user and runner
    (`/ovtp-<tag>-<n>`), closes each at once (no file descriptor is held) and unlinks the whole set before and after.
    A kill during the probe leaves at most that one set, which the next run on the same runner removes. A runner's
    own leftover set never counts against it, and the others' can't trip the warning alone: with 3 runners, 2 sets
    are 2,000 of the default 10,000. When fewer
    than `limit` are free, the probe briefly takes all of them, so another runner's job could get ENOSPC for that
    moment. Another error than ENOSPC counts as plenty (the install then reports it).
    """
    import errno

    names = _probe_names(limit)
    for name in names:  # what a killed probe left behind
        _unlink_named(name)
    count = 0
    try:
        for name in names:
            _create_named(name)
            count += 1
    except OSError as e:
        if e.errno != errno.ENOSPC:
            count = limit
    finally:
        for name in names[: min(count + 1, limit)]:
            _unlink_named(name)
    return count


def semaphores_full() -> bool:
    """True when fewer named semaphores are free than aqt's pool needs (SEMAPHORES_NEEDED)."""
    return free_semaphores(SEMAPHORES_NEEDED) < SEMAPHORES_NEEDED


def aqt_command(dest: Path, host: str, target: str, arch: str) -> list[str]:
    return [
        sys.executable, "-m", "aqt", "install-qt", host, target, QT_VERSION, arch,
        "-O", str(dest), "-m", *MODULES,
    ]  # fmt: skip


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--target", action="append", choices=("desktop", "android"), required=True)
    ap.add_argument("--dest", type=Path, default=None)
    ap.add_argument("--check-only", action="store_true",
                    help="never download: exit 1 unless every kit is already installed (a folder others build from)")  # fmt: skip
    args = ap.parse_args(argv)

    dest = (args.dest or DEFAULT_DEST).expanduser().resolve()
    qt_root = dest / QT_VERSION
    try:
        kits = plan(args.target)
    except UnsupportedHost as e:
        print(f"install_qt: {e}", file=sys.stderr)
        return 2

    free = free_semaphores(SEMAPHORES_LOW)  # also on reuse, so a slow leak shows up while kits are still installed
    if free < SEMAPHORES_LOW:
        prefix = "::warning::" if os.environ.get("GITHUB_ACTIONS") == "true" else ""
        print(
            f"{prefix}install_qt: only {free} POSIX named semaphores can be created on this machine (fewer than"
            f" {SEMAPHORES_LOW}): leaked names fill the system-wide table and stay until a reboot. Restart the machine"
            " or raise the limit (macOS: sudo sysctl -w kern.posix.sem.max=<n>) before aqt fails (#1834).",
            file=sys.stderr,
        )

    for host, target, arch, kit_dir in kits:
        if installed(qt_root, kit_dir):
            print(
                f"install_qt: {kit_dir} already at {QT_VERSION}, skipped",
                file=sys.stderr,
            )
            continue
        if args.check_only:
            print(f"install_qt: {qt_root / kit_dir} is not a complete {QT_VERSION} kit (--check-only: not installing)",
                  file=sys.stderr)  # fmt: skip
            return 1
        if free < SEMAPHORES_NEEDED:
            print(
                f"install_qt: fewer than {SEMAPHORES_NEEDED} POSIX named semaphores can be created on this machine"
                f" ({free}; the system-wide table is full, on macOS kern.posix.sem.max), so aqt's worker pool cannot"
                " start. Names leaked by killed Python pools stay until a reboot: restart the machine or raise the limit"
                " (#1834).",
                file=sys.stderr,
            )
            return 3
        if (qt_root / kit_dir).exists():
            print(
                f"install_qt: {qt_root / kit_dir} has no completion marker ({MARKER}) for this Qt and module set,"
                " because an earlier install stopped partway or predates the marker; installing it again (download)",
                file=sys.stderr,
            )
        cmd = aqt_command(dest, host, target, arch)
        print("install_qt: " + " ".join(cmd), file=sys.stderr)
        sys.stderr.flush()
        rc = run_aqt(cmd)
        if rc != 0:
            print(f"install_qt: aqt failed for {kit_dir} (exit {rc}); is aqtinstall installed (tools/bootstrap.sh)?",
                  file=sys.stderr)  # fmt: skip
            return rc
        if not qmake_ok(qt_root, kit_dir):
            print(
                f"install_qt: {kit_dir}: qmake -query QT_VERSION did not print {QT_VERSION}",
                file=sys.stderr,
            )
            return 1
        write_marker(qt_root, kit_dir)
    print(f"QT_ROOT_DIR={qt_root}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
