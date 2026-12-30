# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of the root check of tools/android/screen_off_launch.sh (issue #1861): root_verdict on saved logs.

A screen-off before the first frame can make the app recreate its Activity with the #1652 recovery: one root in each
of two Activities is then correct, and screen_off_launch.sh counted it as two roots. The check now counts roots per
Activity with the ready_lines and activity_counts of tools/android/log_checks.sh (shared with relaunch_race.sh), and
still fails every other second root, second Activity, second process or recreation.
"""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "android" / "screen_off_launch.sh"
CHECKS = ROOT / "tools" / "android" / "log_checks.sh"

pytestmark = pytest.mark.skipif(
    shutil.which("bash") is None or shutil.which("awk") is None,
    reason="needs bash and awk",
)

# The OVT lines of run 5 (screen off 1000 ms after the start, repair on) of CI run 52362059983, attempt 1 (PR #1857),
# config strings cut: the root went READY, the screen went off before the first frame, and on waking the app recreated
# the Activity with the #1652 recovery; the new Activity drew and made its own root.
RECOVERY_1857 = (
    "12-28 19:26:24.923  8491  8491 I OVT     : OVT: lifecycle onCreate count=1 recreated=false\n"
    "12-28 19:26:25.043  8491  8491 I OVT     : OVT: Qt lifecycle callback wrapped, owner 5802766\n"
    "12-28 19:26:25.152  8491  8491 I OVT     : OVT: diag Qt view created id=5802766 qtActivity=5802766 state=0 started=true nativeReady=false\n"
    "12-28 19:26:25.156  8491  8491 I OVT     : OVT: window insets l=0 t=24 r=0 b=24\n"
    "12-28 19:26:25.484  8491  8491 I OVT     : OVT: Qt started, attaching the QtQuickView id=5802766\n"
    "12-28 19:26:25.937  8491  8491 I OVT     : OVT: QML root status READY receiver=5802766 current=true destroyed=false\n"
    "12-28 19:26:25.937  8491  8491 I OVT     : OVT: configuration screenWidthDp=320 shellReady=true\n"
    "12-28 19:26:25.938  8491  8491 I OVT     : OVT: restoring saved GUI state: 0 chars\n"
    "12-28 19:26:26.005  8491  8491 I OVT     : OVT: QML root ready, title 'OVT Studio'\n"
    "12-28 19:26:33.848  8491  8491 I OVT     : OVT: the Qt window lost its scene graph before its first frame, recreating the Activity (#1652)\n"
    "12-28 19:26:33.888  8491  8491 I OVT     : OVT: pausing and going away, Qt window 7a76091659d0 hide posted finishing=false\n"
    "12-28 19:26:33.891  8491  8491 I OVT     : OVT: lifecycle onDestroy finishing=false\n"
    "12-28 19:26:33.893  8491  8491 I OVT     : OVT: onDestroy isFinishing=false changingConfigurations=true taskRoot=true\n"
    "12-28 19:26:33.896  8491  8491 I OVT     : OVT: released destroyed activity 5802766 steps=31 delegate=true qtActivity=5802766 state=0 started=true nativeReady=true\n"
    "12-28 19:26:33.922  8491  8491 I OVT     : OVT: lifecycle onCreate count=2 recreated=true\n"
    "12-28 19:26:33.929  8491  8491 I OVT     : OVT: Qt lifecycle callback wrapped, owner 3bbcfef\n"
    "12-28 19:26:33.930  8491  8491 I OVT     : OVT: diag Qt view created id=3bbcfef qtActivity=3bbcfef state=0 started=true nativeReady=true\n"
    "12-28 19:26:33.936  8491  8491 I OVT     : OVT: window insets l=0 t=24 r=0 b=24\n"
    "12-28 19:26:33.945  8491  8491 I OVT     : OVT: Qt started, attaching the QtQuickView id=3bbcfef\n"
    "12-28 19:26:34.228  8491  8491 I OVT     : OVT: QML root status READY receiver=3bbcfef current=true destroyed=false\n"
    "12-28 19:26:34.228  8491  8491 I OVT     : OVT: configuration screenWidthDp=320 shellReady=true\n"
    "12-28 19:26:34.228  8491  8491 I OVT     : OVT: restoring saved GUI state: 1267 chars\n"
    "12-28 19:26:34.645  8491  8491 I OVT     : OVT: first Qt frame 372 ms after Qt's surface\n"
    "12-28 19:26:34.645  8491  8491 I OVT     : OVT: QML root ready, title 'OVT Studio'\n"
    "12-28 19:26:34.645  8491  8491 I OVT     : OVT: GUI state restored 723 ms after onCreate\n"
)
RECOVERY_LINE = "OVT: the Qt window lost its scene graph before its first frame, recreating the Activity (#1652)"


def _function(name: str) -> str:
    text = SCRIPT.read_text(encoding="utf-8") + CHECKS.read_text(encoding="utf-8")
    match = re.search(rf"^{name}\(\) \{{\n.*?^\}}\n", text, re.MULTILINE | re.DOTALL)
    assert match, f"{name}() not found in {SCRIPT} or {CHECKS}"
    return match.group(0)


def _verdict(log: str) -> str:
    """The root failures run_one reports for a saved log (empty = the roots and Activities are right)."""
    functions = "\n".join(_function(n) for n in ("ready_lines", "activity_counts", "root_verdict"))
    done = subprocess.run(
        ["bash", "-c", f'{functions}\nf=$(mktemp); cat > "$f"; root_verdict "$f"; rm -f "$f"'],
        input=log,
        capture_output=True,
        text=True,
        check=True,
    )
    return done.stdout.strip()


def _lines_before(text: str) -> str:
    """RECOVERY_1857 up to (without) its first line that contains `text`."""
    lines = RECOVERY_1857.splitlines(keepends=True)
    return "".join(lines[: next(i for i, line in enumerate(lines) if text in line)])


def _first_activity_only() -> str:
    return _lines_before(RECOVERY_LINE)


def test_the_1857_recovery_passes() -> None:
    assert _verdict(RECOVERY_1857) == ""


def test_a_run_with_one_activity_and_one_root_passes() -> None:
    log = _first_activity_only()
    assert "QML root ready" in log
    assert _verdict(log) == ""


def test_a_recreation_without_the_1652_line_fails() -> None:
    log = "".join(line for line in RECOVERY_1857.splitlines(keepends=True) if RECOVERY_LINE not in line)
    assert "unexplained-recreation(1 recreated, 1 without" in _verdict(log)


def test_a_second_root_in_one_activity_fails() -> None:
    first = _first_activity_only()
    ready = next(line for line in first.splitlines(keepends=True) if "QML root status READY" in line)
    assert "qml-root-ready=2(want 1)" in _verdict(first + ready)


def test_a_root_of_the_old_activity_after_the_new_one_was_created_fails() -> None:
    late = "12-28 19:26:33.923  8491  8491 I OVT     : OVT: QML root status READY receiver=5802766 current=true destroyed=false\n"
    marker = "OVT: lifecycle onCreate count=2 recreated=true\n"
    log = RECOVERY_1857.replace(marker, marker + late)
    assert "qml-root-ready=2(want 1)" in _verdict(log)


def test_a_second_recreation_fails_even_with_its_line() -> None:
    second = RECOVERY_1857[len(_first_activity_only()) :]
    assert "recreated=true" in second
    log = RECOVERY_1857 + second
    assert "unexplained-recreation(2 recreated" in _verdict(log)


def test_a_second_process_or_a_second_start_fails() -> None:
    restarted = _first_activity_only().replace("  8491  8491 ", "  9001  9001 ")
    assert "too-many-activities(2 Activities started, 2 processes" in _verdict(_first_activity_only() + restarted)


def test_a_last_activity_without_a_root_fails() -> None:
    log = _lines_before("OVT: QML root status READY receiver=3bbcfef")
    assert "qml-root-ready=0(want 1)" in _verdict(log)


def test_the_script_uses_root_verdict() -> None:
    assert 'bad="$bad$(root_verdict "$log")"' in SCRIPT.read_text(encoding="utf-8")
