# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of issue #1863: the app's visible text uses no character that Android's fonts lack.

On the Pixel Fold the tree arrows "▸" (U+25B8) and "▾" (U+25BE), like the "☰" (U+2630) of the Menu button before
them, showed as missing-glyph boxes. The app draws those shapes instead (app/qml/controls/TreeArrow.qml and
CompactLayout's MenuIcon). Comments may still name them; text the user sees may not.
"""

from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# Characters seen as a missing-glyph box on Android (Pixel Fold, Android 17). Escaped forms count too.
MISSING_ON_ANDROID = {
    "\u25b8": "U+25B8 ▸",
    "\u25be": "U+25BE ▾",
    "\u2630": "U+2630 ☰",
}
ESCAPES = {f"\\u{ord(c):04X}": name for c, name in MISSING_ON_ANDROID.items()} | {
    f"\\u{ord(c):04x}": name for c, name in MISSING_ON_ANDROID.items()
}


def _code(line: str) -> str:
    """The line without its // comment (a // inside a string literal is rare enough here to be ignored)."""
    code = line.split("//", 1)[0]
    return "" if code.lstrip().startswith("*") else code


def test_no_missing_glyphs_in_app_text() -> None:
    sources = sorted([*(ROOT / "app" / "qml").rglob("*.qml"), *(ROOT / "app" / "src").rglob("*.cpp")])
    assert sources, "no app sources found"
    offenders = []
    for path in sources:
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
            code = _code(line)
            found = [name for c, name in MISSING_ON_ANDROID.items() if c in code]
            found += [name for esc, name in ESCAPES.items() if esc in code]
            if found:
                offenders.append(f"{path.relative_to(ROOT)}:{number}: {', '.join(found)}: {code.strip()}")
    assert not offenders, "characters Android cannot draw (#1863); draw the shape instead:\n" + "\n".join(offenders)
