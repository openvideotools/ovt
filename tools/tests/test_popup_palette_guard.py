# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of issue #1872: every popup in the app takes OvtStyle's colours.

A Qt Quick Controls popup (Menu, Popup, Dialog, Drawer, ToolTip, a ComboBox's list) takes its palette from its window, not
from the item it belongs to, and Qt 6.8 never passes a later change of the window's palette on to a popup it has
already made. On Android the shell is an Item in a plain QQuickWindow with the platform's palette, so in the dark
theme Menu > View stayed white under OvtStyle's pale text (Pixel Fold, 2026-12-28). Each popup therefore binds
`palette: OvtStyle.popupPalette` (a ComboBox: `popup.palette: OvtStyle.popupPalette`) among its own properties.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KINDS = r"(?:\w+\.)?(?P<kind>Menu|Popup|Dialog|ToolTip|ComboBox|Drawer)"
# A line that opens a popup object of its own: `Menu {`, `T.Menu {`, `property Menu m: Menu {`, `delegate: Menu {`.
OPENING = re.compile(
    r"^(?P<indent>\s*)(?:(?:readonly\s+)?property\s+[\w.]+\s+\w+\s*:\s*|component\s+\w+\s*:\s*|\w+\s*:\s*)?"
    + KINDS
    + r"\s*\{(?P<rest>.*)$"
)
# Any mention of a popup type followed by a brace, to catch openings OPENING misses.
ANY = re.compile(r"(?<![\w.])" + KINDS + r"\s*\{")
WANTED = {"ComboBox": "popup.palette: OvtStyle.popupPalette"}
DEFAULT = "palette: OvtStyle.popupPalette"


def _code(line: str) -> str:
    """The line without a trailing // comment (QML string literals in these files hold no //)."""
    return line.split("//", 1)[0]


def _block_lines(lines: list[str], start: int, indent: int) -> list[str]:
    """The block's own property lines, one indent step in (not those of nested objects).

    The step is taken from the block's first line, so a file indented with 2 or 4 spaces both work.
    """
    own = []
    step = None
    for line in lines[start + 1 :]:
        stripped = line.strip()
        if not stripped or stripped.startswith("//"):
            continue
        depth = len(line) - len(line.lstrip())
        if depth <= indent and stripped.startswith("}"):
            break
        if step is None:
            step = depth - indent
            assert step > 0, f"line {start + 2}: a block body that is not indented"
        if depth == indent + step:
            own.append(stripped)
    return own


def test_every_popup_takes_the_theme_palette() -> None:
    sources = sorted((ROOT / "app" / "qml").rglob("*.qml"))
    assert sources, "no QML sources found"
    offenders = []
    popups = 0
    for path in sources:
        lines = path.read_text(encoding="utf-8").splitlines()
        for number, line in enumerate(lines):
            code = _code(line)
            if not ANY.search(code):
                continue
            where = f"{path.relative_to(ROOT)}:{number + 1}"
            match = OPENING.match(code)
            if not match:
                offenders.append(f"{where}: a popup this guard cannot read; open it on a line of its own")
                continue
            popups += 1
            kind = match.group("kind")
            wanted = WANTED.get(kind, DEFAULT)
            rest = match.group("rest").strip()
            if rest:  # a one-line object: `ComboBox { model: 3 }`
                if not re.search(r"(?<![\w.])" + re.escape(wanted), rest):
                    offenders.append(f"{where}: one-line {kind} without `{wanted}`")
            elif wanted not in _block_lines(lines, number, len(match.group("indent"))):
                offenders.append(f"{where}: {kind} without `{wanted}`")
    assert popups > 30, f"only {popups} popups found: has the pattern stopped matching?"
    assert not offenders, "popups without the theme's palette (#1872):\n" + "\n".join(offenders)
