# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of issue #1255 (WI-A.452b): the Android app never reads or writes the QML root through
QtQuickView.setProperty/getProperty.

Qt 6.8's QtQuickView runs those on the calling thread, the Android UI thread, so the root's QML handlers ran
JavaScript there while the Qt thread used the same engine (SIGSEGV in QV4 on a Pixel Fold). The app's sources use
ShellBridge (android/app/src/main/kotlin/org/openvideotools/studio/ShellBridge.kt), which moves both to the Qt thread.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ROOT / "android" / "app" / "src" / "main"
# A call of the QtView/QtQuickView members, on any receiver; comments that name them are fine.
FORBIDDEN = re.compile(r"\.(setProperty|getProperty)\s*[<(]")


def _code_lines(path: Path) -> list[tuple[int, str]]:
    lines = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        code = line.split("//", 1)[0]
        if code.lstrip().startswith("*"):  # inside a KDoc / Javadoc block
            continue
        lines.append((number, code))
    return lines


def test_no_qtquickview_property_calls_in_the_app() -> None:
    sources = sorted([*SOURCES.rglob("*.kt"), *SOURCES.rglob("*.java")])
    assert sources, f"no Kotlin or Java sources under {SOURCES}"
    offenders = [
        f"{path.relative_to(ROOT)}:{number}: {code.strip()}"
        for path in sources
        for number, code in _code_lines(path)
        if FORBIDDEN.search(code)
    ]
    assert not offenders, (
        "QtQuickView.setProperty/getProperty run QML on the Android UI thread (#1255); use ShellBridge:\n"
        + "\n".join(offenders)
    )


def test_the_guard_sees_a_call() -> None:
    assert FORBIDDEN.search("qtView.setProperty(SHELL_DOCUMENT_PROPERTY, json)")
    assert FORBIDDEN.search("qtView.getProperty<String?>(SHELL_TITLE_PROPERTY)")
    assert not FORBIDDEN.search("shell.write(SHELL_DOCUMENT_PROPERTY, json)")
