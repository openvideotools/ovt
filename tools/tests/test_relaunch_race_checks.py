# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of the log checks of tools/android/relaunch_race.sh (issue #1561): ready_lines, frame_lines, activity_counts.

The script runs on an emulator in CI, so its pass condition is tested here on logcat excerpts: a clean relaunch after
the first Activity was ready passes, and every real fault still fails (a second root in either Activity, a first root
that only appears after the second Activity was created, a root that never draws).
"""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "android" / "relaunch_race.sh"
# ready_lines, frame_lines and activity_counts live here, shared with screen_off_launch.sh (#1861).
CHECKS = ROOT / "tools" / "android" / "log_checks.sh"

pytestmark = pytest.mark.skipif(
    shutil.which("bash") is None or shutil.which("awk") is None,
    reason="needs bash and awk",
)


def _function(name: str) -> str:
    text = SCRIPT.read_text(encoding="utf-8") + CHECKS.read_text(encoding="utf-8")
    match = re.search(rf"^{name}\(\) \{{\n.*?^\}}\n", text, re.MULTILINE | re.DOTALL)
    assert match, f"{name}() not found in {SCRIPT} or {CHECKS}"
    return match.group(0)


def _run(function: str, log: str) -> int:
    done = subprocess.run(
        ["bash", "-c", f"{_function(function)}\n{function}"],
        input=log,
        capture_output=True,
        text=True,
        check=True,
    )
    return int(done.stdout.strip())


def _roots(log: str) -> int:
    return _run("ready_lines", log)


def _frames(log: str) -> int:
    return _run("frame_lines", log)


def _counts(log: str) -> tuple[int, int, int, int, int]:
    """(Activities started by the script, processes, recreated Activities, recreations without #1652's line, unreadable pids).

    The script fails on n > 2, p > 1, r > 1, u > 0 or e > 0.
    """
    values = subprocess.run(
        ["bash", "-c", f"{_function('activity_counts')}\nactivity_counts"],
        input=log,
        capture_output=True,
        text=True,
        check=True,
    ).stdout.split()
    n, p, r, u, e = (int(v) for v in values)
    return n, p, r, u, e


CREATE = "OVT: lifecycle onCreate count={n} recreated=false"
ATTACH = "OVT: Qt started, attaching the QtQuickView id={id}"
READY = "OVT: QML root status READY receiver={id} current=true destroyed=false"
TITLE = "OVT: QML root ready, title 'OVT Studio'"
FRAME = "OVT: first Qt frame 54 ms after Qt's surface"


def _log(*lines: str) -> str:
    return "".join(
        f"07:28:{17 + i // 10:02d}.{i % 10 * 100:03d} 17093 17093 I OVT     : {line}\n" for i, line in enumerate(lines)
    )


# The Pixel Fold, main aab48a5, 1000 ms, try 1 of the closing run: the first Activity's root turned READY 22 ms after the
# script's marker and 76 ms before the second Activity was created; one root in each Activity, both drew.
FOLD_TRY_1 = """\
07:28:16.802 17093 17093 I OVT     : OVT: lifecycle onCreate count=1 recreated=false
07:28:17.091 17093 17093 I OVT     : OVT: Qt started, attaching the QtQuickView id=c07ed3d
07:28:17.723 17093 17093 I OVT     : OVT: QML root status READY receiver=c07ed3d current=true destroyed=false
07:28:17.792 17093 17093 I OVT     : OVT: pausing and going away, Qt window hide posted finishing=true
07:28:17.796 17093 17093 I OVT     : OVT: first Qt frame 54 ms after Qt's surface
07:28:17.800 17093 17093 I OVT     : OVT: lifecycle onCreate count=2 recreated=false
07:28:17.885 17093 17093 I OVT     : OVT: QML root ready, title 'OVT Studio'
07:28:17.885 17093 17093 I OVT     : OVT: Qt started, attaching the QtQuickView id=d157d1a
07:28:18.301 17093 17093 I OVT     : OVT: lifecycle onDestroy finishing=true
07:28:18.340 17093 17093 I OVT     : OVT: QML root status READY receiver=d157d1a current=true destroyed=false
07:28:18.429 17093 17093 I OVT     : OVT: first Qt frame 64 ms after Qt's surface
07:28:18.513 17093 17093 I OVT     : OVT: QML root ready, title 'OVT Studio'
"""


def test_a_late_relaunch_with_one_root_in_each_activity_passes() -> None:
    assert _roots(FOLD_TRY_1) == 1
    assert _frames(FOLD_TRY_1) == 1


def test_a_single_activity_start_passes() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        FRAME,
    )
    assert (_roots(log), _frames(log)) == (1, 1)


def test_the_early_race_where_the_first_activity_never_gets_a_root_passes() -> None:
    log = _log(
        CREATE.format(n=1),
        CREATE.format(n=2),
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
        FRAME,
    )
    assert (_roots(log), _frames(log)) == (1, 1)


def test_a_first_root_that_comes_after_the_second_activity_was_created_fails() -> None:
    # The relaunch raced the first Activity (the look of #1478): two roots, the first only after the second onCreate.
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        CREATE.format(n=2),
        READY.format(id="aa1"),
        TITLE,
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
        FRAME,
    )
    assert _roots(log) > 1


def test_a_second_root_in_the_last_activity_fails() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        FRAME,
    )
    assert _roots(log) > 1


def test_a_second_root_in_the_first_activity_fails() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        CREATE.format(n=2),
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
        FRAME,
    )
    assert _roots(log) > 1


def test_more_title_lines_than_roots_fails() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        TITLE,
        FRAME,
    )
    assert _roots(log) > 1


def test_a_last_activity_without_a_root_yet_is_zero() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        CREATE.format(n=2),
        ATTACH.format(id="bb2"),
    )
    assert _roots(log) == 0


def test_a_root_that_never_draws_fails_the_frame_check() -> None:
    # Both roots are fine (one each, the first before the second onCreate) but the last Activity logged no first frame;
    # the first Activity's frame line comes before the last onCreate and does not count for it.
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        FRAME,
        CREATE.format(n=2),
        TITLE,
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
    )
    assert _roots(log) == 1
    assert _frames(log) == 0


def test_nothing_logged_is_zero() -> None:
    assert (_roots(""), _frames("")) == (0, 0)


def _with_pid(pid: int, *lines: str) -> str:
    return "".join(f"12-26 07:28:17.{i:03d} {pid} {pid} I OVT     : {line}\n" for i, line in enumerate(lines))


def test_a_relaunch_is_two_activities_in_one_process() -> None:
    assert _counts(FOLD_TRY_1) == (2, 1, 0, 0, 0)


def test_a_third_activity_is_counted_and_fails_the_script() -> None:
    # The second root is ready before the third onCreate, so ready_lines alone would pass it; the count catches it.
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        CREATE.format(n=2),
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
        CREATE.format(n=3),
        ATTACH.format(id="cc3"),
        READY.format(id="cc3"),
        TITLE,
        FRAME,
    )
    assert _roots(log) == 1
    assert _counts(log) == (3, 1, 0, 0, 0)


def test_a_silent_restart_in_a_second_process_is_counted() -> None:
    # One Activity in each of two processes (the app died and was started again): no crash line in this excerpt.
    log = _with_pid(100, CREATE.format(n=1), ATTACH.format(id="aa1"), READY.format(id="aa1"), TITLE) + _with_pid(
        200, CREATE.format(n=1), ATTACH.format(id="bb2"), READY.format(id="bb2"), TITLE, FRAME
    )
    assert _roots(log) == 1
    assert _counts(log) == (2, 2, 0, 0, 0)


RECOVERY = "OVT: the Qt window lost its scene graph before its first frame, recreating the Activity (#1652)"
RECREATED = "OVT: lifecycle onCreate count={n} recreated=true"


def _two_activities() -> list[str]:
    return [
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        READY.format(id="aa1"),
        TITLE,
        CREATE.format(n=2),
        ATTACH.format(id="bb2"),
    ]


def test_one_recreation_with_the_1652_recovery_line_passes() -> None:
    # The #1652 recovery recreates the Activity after a lost scene graph; it must still make its own root and frame.
    log = _log(
        *_two_activities(),
        RECOVERY,
        RECREATED.format(n=3),
        ATTACH.format(id="cc3"),
        READY.format(id="cc3"),
        TITLE,
        FRAME,
    )
    assert _counts(log) == (2, 1, 1, 0, 0)
    assert (_roots(log), _frames(log)) == (1, 1)


def test_two_recreations_fail() -> None:
    log = _log(
        *_two_activities(),
        RECOVERY,
        RECREATED.format(n=3),
        RECOVERY,
        RECREATED.format(n=4),
        ATTACH.format(id="dd4"),
        READY.format(id="dd4"),
        TITLE,
        FRAME,
    )
    assert _counts(log)[2] == 2


def test_a_recreation_without_the_1652_recovery_line_fails() -> None:
    log = _log(*_two_activities(), RECREATED.format(n=3), ATTACH.format(id="cc3"), READY.format(id="cc3"), TITLE, FRAME)
    assert _counts(log) == (2, 1, 1, 1, 0)


def test_a_recovery_line_before_an_earlier_onCreate_does_not_explain_a_later_recreation() -> None:
    # The recovery line must come after the onCreate before the recreation, not before it.
    log = _log(
        CREATE.format(n=1),
        RECOVERY,
        CREATE.format(n=2),
        RECREATED.format(n=3),
        ATTACH.format(id="cc3"),
        READY.format(id="cc3"),
        TITLE,
        FRAME,
    )
    assert _counts(log)[3] == 1


def test_an_unreadable_pid_fails_instead_of_passing() -> None:
    # A logcat format without the time and pid fields must not turn the process check off.
    log = "OVT: lifecycle onCreate count=1 recreated=false\nOVT: lifecycle onCreate count=2 recreated=false\n"
    assert _counts(log) == (2, 0, 0, 0, 2)


def _verdict(log: str, found: int = 1) -> str:
    """The failures run_race reports for a saved log: the script's own verdict() (empty = the run passes)."""
    text = SCRIPT.read_text(encoding="utf-8")
    variables = "\n".join(re.findall(r"^(?:PKG|APP_TEXT)=.*$", text, re.MULTILINE))
    functions = "\n".join(_function(n) for n in ("ready_lines", "frame_lines", "activity_counts", "verdict"))
    with_file = subprocess.run(
        ["bash", "-c", f'{variables}\n{functions}\nf=$(mktemp); cat > "$f"; verdict "$f" {found}; rm -f "$f"'],
        input=log,
        capture_output=True,
        text=True,
        check=True,
    )
    return with_file.stdout.strip()


def _good_log() -> str:
    return _log(CREATE.format(n=1), ATTACH.format(id="aa1"), READY.format(id="aa1"), TITLE, FRAME)


def test_the_verdict_of_a_good_run_is_empty() -> None:
    assert _verdict(FOLD_TRY_1) == ""
    assert _verdict(_good_log()) == ""


def test_the_verdict_fails_a_run_whose_ui_node_never_appeared() -> None:
    # main's own no-frame check: no "OVT Studio" node in 40 s fails even when the log looks good.
    assert "no-frame(" in _verdict(_good_log(), found=0)


def test_the_verdict_fails_a_run_whose_last_activity_logged_no_first_qt_frame() -> None:
    log = _log(CREATE.format(n=1), ATTACH.format(id="aa1"), READY.format(id="aa1"), TITLE)
    assert "no-qt-frame(" in _verdict(log)


def test_the_verdict_fails_crashes_and_a_missing_root() -> None:
    assert "crash(FATAL EXCEPTION)" in _verdict(_good_log() + "E AndroidRuntime: FATAL EXCEPTION: main\n")
    assert "crash(native)" in _verdict(
        _good_log() + "F libc    : Fatal signal 6 (SIGABRT) in org.openvideotools.studio.debug\n"
    )
    assert "qml-root-ready=0(want 1)" in _verdict(_log(CREATE.format(n=1), FRAME))


def test_the_verdict_fails_a_third_activity_a_bad_recreation_and_an_unreadable_pid() -> None:
    assert "too-many-activities(" in _verdict(
        _log(*(CREATE.format(n=i) for i in (1, 2, 3)), ATTACH.format(id="c"), READY.format(id="c"), TITLE, FRAME)
    )
    assert "unexplained-recreation(" in _verdict(
        _log(CREATE.format(n=1), RECREATED.format(n=2), ATTACH.format(id="c"), READY.format(id="c"), TITLE, FRAME)
    )
    assert "unreadable-pid(" in _verdict("OVT: lifecycle onCreate count=1 recreated=false\n")


def test_every_failure_the_script_can_report_is_in_the_verdict() -> None:
    # A guard for the slip of 4e5616c, which deleted two checks from run_race: the words must stay in verdict().
    text = _function("verdict")
    for word in (
        "crash(FATAL EXCEPTION)",
        "crash(native)",
        "qml-root-ready=",
        "no-qt-frame(",
        "no-frame(",
        "too-many-activities(",
        "unexplained-recreation(",
        "unreadable-pid(",
    ):
        assert word in text, word
    assert 'bad="$(verdict "$log" "$found")"' in SCRIPT.read_text(encoding="utf-8")


IGNORED = "OVT: QML root status READY ignored, receiver={id} is finishing (#1712)"


def _late_first_root(*after_ready: str) -> str:
    """The Fold's try 1 of the 20-try run: the finishing first Activity's root turns READY after the second onCreate."""
    return _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        CREATE.format(n=2),
        READY.format(id="aa1"),
        *after_ready,
        ATTACH.format(id="bb2"),
        READY.format(id="bb2"),
        TITLE,
        FRAME,
    )


def test_a_late_first_root_that_the_app_ignored_is_not_late() -> None:
    log = _late_first_root(IGNORED.format(id="aa1"))
    assert _roots(log) == 1
    assert _verdict(log) == ""


def test_a_late_first_root_that_the_app_did_not_ignore_still_fails() -> None:
    log = _late_first_root()
    assert _roots(log) == 2
    assert "qml-root-ready=2" in _verdict(log)


def test_an_ignored_line_that_names_a_different_receiver_does_not_excuse_a_late_root() -> None:
    log = _late_first_root(IGNORED.format(id="bb2"))
    assert _roots(log) == 2


def test_an_ignored_root_still_counts_toward_a_second_root_in_the_same_activity() -> None:
    log = _late_first_root(IGNORED.format(id="aa1"), READY.format(id="aa1"), IGNORED.format(id="aa1"))
    assert _roots(log) == 2


def test_the_last_activity_still_needs_its_own_root_when_the_first_was_ignored() -> None:
    log = _log(
        CREATE.format(n=1),
        ATTACH.format(id="aa1"),
        CREATE.format(n=2),
        READY.format(id="aa1"),
        IGNORED.format(id="aa1"),
        ATTACH.format(id="bb2"),
    )
    assert _roots(log) == 0
