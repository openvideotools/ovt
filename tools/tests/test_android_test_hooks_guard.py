# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of the Android test hooks (WI-A.401b, Reviewer D's C5): the JNI test hooks (WI-A.400's surfaceStats and the
fault-injection and state hooks that HdrSurfaceTest adds) are reachable only from debug APKs.

libovt_jni.so is the same in debug and release APKs (one native build per ABI), and it exports no Java_* symbols:
JNI_OnLoad registers every entry with RegisterNatives. The test hooks are registered only on the class
org.openvideotools.studio.OvtNativeTest, which only the debug source set contains, so in a release APK FindClass
fails and nothing can call them. This test keeps it that way:
  1. OvtNativeTest is declared only under android/app/src/debug/.
  2. No entry of ovt_jni.cpp's test_methods table is also in its release table (methods).
  3. No Java_* symbol is defined in the JNI sources (an exported name would bypass the registration rule).
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "android" / "app" / "src"
JNI = SRC / "main" / "cpp" / "ovt_jni.cpp"


def _table(text: str, name: str) -> str:
    match = re.search(rf"{name}\{{\{{(.*?)\}}\}};", text, re.S)
    assert match, f"{JNI.relative_to(ROOT)}: no `{name}{{{{ ... }}}};` table"
    return match.group(1)


def test_ovtnativetest_is_debug_only() -> None:
    declared = [
        path.relative_to(SRC).parts[0]
        for path in SRC.rglob("*.kt")
        if re.search(r"^\s*object\s+OvtNativeTest\b", path.read_text(encoding="utf-8"), re.M)
    ]
    assert declared == ["debug"], f"OvtNativeTest must be declared only in the debug source set, found in {declared}"


def test_test_hooks_are_registered_only_on_the_test_class() -> None:
    text = JNI.read_text(encoding="utf-8")
    release = set(re.findall(r'\{"(\w+)"', _table(text, "methods")))
    test = set(re.findall(r'\{"(\w+)"', _table(text, "test_methods")))
    assert "surfaceStats" in test, "the WI-A.400 hook surfaceStats is missing from test_methods"
    both = sorted(release & test)
    assert not both, f"registered on OvtNative too, which release APKs have: {both}"


def test_no_exported_java_symbols() -> None:
    offenders = [
        f"{path.relative_to(ROOT)}: {name}"
        for path in sorted((SRC / "main" / "cpp").glob("*.cpp"))
        for name in re.findall(r"\bJava_[A-Za-z0-9_]+", path.read_text(encoding="utf-8"))
    ]
    assert not offenders, "JNI entries are registered, never exported: " + ", ".join(offenders)
