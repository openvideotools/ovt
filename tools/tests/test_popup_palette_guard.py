# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of issues #1872 and #1885: every popup in the app takes OvtStyle's colours.

A Qt Quick Controls popup (Menu, Popup, Dialog, Drawer, ToolTip, a ComboBox's list) takes its palette from its window,
not from the item it belongs to, and Qt 6.8 never passes a later change of the window's palette on to a popup it has
already made. On Android the shell is an Item in a plain QQuickWindow with the platform's palette, so in the dark
theme Menu > View stayed white under OvtStyle's pale text (Pixel Fold, 2026-12-28).

The binding therefore lives in one place per kind, a wrapper in app/qml/controls/ (OvtPopup, OvtDialog, OvtComboBox,
OvtToolTip, OvtDrawer, OvtContextMenu; OvtMenu is the menu bar's own). This guard checks two things:

1. No file under app/qml opens a raw `Popup {`, `Menu {`, `Dialog {`, `ToolTip {`, `ComboBox {` or `Drawer {`
   (with or without a module prefix such as `T.`): use the wrapper.
2. Each wrapper (and OvtMenu) is a block of the right base type that binds the palette among its own properties:
   `palette: OvtStyle.popupPalette`, or for a ComboBox `popup.palette: OvtStyle.popupPalette` (`palette:` alone would
   leave the drop-down list on the window's palette).

The one allowance is the attached ToolTip (`ToolTip.text: ...`), which Qt makes as one object per window and which no
file can open as a raw type: Main.qml and AndroidShell.qml each bind its palette with a `Binding` on
`root.ToolTip.toolTip`, and this guard requires both bindings.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
QML = ROOT / "app" / "qml"
KIND_NAMES = "Menu|Popup|Dialog|ToolTip|ComboBox|Drawer"
# Any mention of a popup base type followed by a brace, with or without a module prefix (`T.Menu {`).
RAW = re.compile(r"(?<![\w.])(?:\w+\.)*(?P<kind>" + KIND_NAMES + r")\s*\{")
# wrapper file -> (base type, the binding it must carry)
WRAPPERS = {
    "controls/OvtPopup.qml": ("Popup", "palette: OvtStyle.popupPalette"),
    "controls/OvtDialog.qml": ("Dialog", "palette: OvtStyle.popupPalette"),
    "controls/OvtComboBox.qml": ("ComboBox", "popup.palette: OvtStyle.popupPalette"),
    "controls/OvtToolTip.qml": ("ToolTip", "palette: OvtStyle.popupPalette"),
    "controls/OvtDrawer.qml": ("Drawer", "palette: OvtStyle.popupPalette"),
    "controls/OvtContextMenu.qml": ("Menu", "palette: OvtStyle.popupPalette"),
    "OvtMenu.qml": ("Menu", "palette: OvtStyle.popupPalette"),
}
# The attached ToolTip's palette Binding, in whatever layout: one line or a block, properties in any order.
TOOLTIP_BINDING = re.compile(
    r"Binding\s*\{(?=[^{}]*target:\s*root\.ToolTip\.toolTip\b)(?=[^{}]*property:\s*\"palette\")"
    r"(?=[^{}]*value:\s*OvtStyle\.popupPalette\b)[^{}]*\}"
)
# What a use of a wrapper must not set among its own properties: the palette the wrapper binds.
OVERRIDE = re.compile(r"^(?:palette\b|popup\s*\.\s*palette\b|popup\s*\{)")
OVERRIDE_ONE_LINE = re.compile(r"(?<![\w.])(?:palette\b|popup\s*\.\s*palette\b)")
TOOLTIP_FILES = ("Main.qml", "AndroidShell.qml")
WRAPPER_USE = re.compile(
    r"(?<![\w.])(?P<kind>Ovt(?:Popup|Dialog|ComboBox|ToolTip|Drawer|ContextMenu|Menu))\s*\{(?P<rest>.*)$"
)


def _code(line: str) -> str:
    """The line without a trailing // comment (QML string literals in these files hold no //)."""
    return line.split("//", 1)[0]


def _own_lines(lines: list[str], start: int, indent: int) -> list[str]:
    """The block's own property lines, one indent step in (not those of nested objects)."""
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


def raw_popups(text: str, name: str = "x.qml") -> list[str]:
    """Descriptions of the raw popup objects opened in `text`."""
    return [
        f"{name}:{number + 1}: raw {match.group('kind')}: use the Ovt wrapper from app/qml/controls"
        for number, line in enumerate(text.splitlines())
        if (match := RAW.search(_code(line)))
    ]


def wrapper_problems(text: str, name: str, base: str, wanted: str) -> list[str]:
    """What is wrong with a wrapper file: not a `<base> {` root, or the binding missing from the root's own lines."""
    lines = text.splitlines()
    for number, line in enumerate(lines):
        match = re.match(r"^" + base + r"\s*\{\s*$", _code(line))
        if match:
            if wanted not in _own_lines(lines, number, 0):
                return [f"{name}: {base} without `{wanted}`"]
            return []
    return [f"{name}: no `{base} {{` root block"]


def overrides(text: str, name: str = "x.qml") -> list[str]:
    """Uses of a wrapper that set the palette it binds (`OvtPopup { palette: x }`), which would undo the theme (#1872).

    A ComboBox's own palette is not the list's, so only `popup.palette` counts there.
    """
    lines = text.splitlines()
    found = []
    for number, line in enumerate(lines):
        match = WRAPPER_USE.search(_code(line))
        if not match:
            continue
        kind = match.group("kind")
        rest = match.group("rest")
        if rest.strip():  # a one-line object: `OvtPopup { palette: x }`
            own = [part.strip() for part in rest.rstrip("} ").split(";")]
            pattern = OVERRIDE_ONE_LINE
        else:
            own = _own_lines(lines, number, len(line) - len(line.lstrip()))
            pattern = OVERRIDE
        bad = [o for o in own if pattern.search(o)]
        if kind == "OvtComboBox":
            bad = [
                o for o in bad if o.startswith("popup") or "popup" in o.split(":")[0]
            ]
        if bad:
            found.append(
                f"{name}:{number + 1}: {kind} sets its own palette (`{bad[0]}`): the wrapper binds it"
            )
    return found


def test_no_raw_popup_in_the_app() -> None:
    sources = sorted(QML.rglob("*.qml"))
    assert sources, "no QML sources found"
    skip = {QML / key for key in WRAPPERS}
    offenders = []
    uses = 0
    for path in sources:
        if path in skip:
            continue
        text = path.read_text(encoding="utf-8")
        uses += sum(1 for line in text.splitlines() if WRAPPER_USE.search(_code(line)))
        offenders += raw_popups(text, str(path.relative_to(ROOT)))
        offenders += overrides(text, str(path.relative_to(ROOT)))
    assert uses > 30, f"only {uses} popups found: has the pattern stopped matching?"
    assert not offenders, (
        "raw or re-bound popups (#1885); use the Ovt wrapper as it is:\n"
        + "\n".join(offenders)
    )


def test_every_wrapper_binds_the_theme_palette() -> None:
    problems = []
    for key, (base, wanted) in WRAPPERS.items():
        path = QML / key
        assert path.is_file(), f"{key} is missing"
        problems += wrapper_problems(
            path.read_text(encoding="utf-8"), key, base, wanted
        )
    assert not problems, "wrappers without the theme's palette (#1872):\n" + "\n".join(
        problems
    )


def test_the_attached_tooltip_is_bound_in_both_shells() -> None:
    missing = [
        name
        for name in TOOLTIP_FILES
        if not TOOLTIP_BINDING.search((QML / name).read_text(encoding="utf-8"))
    ]
    assert not missing, (
        f"the attached ToolTip's palette is not bound in {missing} (#1872)"
    )


# The guard's own cases: what it must catch (each of these is a way #1872 came back).
def test_guard_rejects_a_raw_popup() -> None:
    for text in (
        "Item {\n    Popup {\n    }\n}",
        "Menu {",
        "property Dialog d: T.Dialog {",
        "ToolTip { text: 'x' }",
    ):
        assert raw_popups(text), text


def test_guard_accepts_the_wrappers_and_attached_use() -> None:
    assert not raw_popups(
        "OvtPopup {\n}\nOvtComboBox { model: 3 }\nButton { ToolTip.text: 'x'; property Menu m }"
    )
    assert not raw_popups("property Menu m: OvtContextMenu {\n}")


def test_guard_rejects_a_wrapper_without_its_binding() -> None:
    assert wrapper_problems(
        "Dialog {\n    title: 'x'\n}\n",
        "OvtDialog.qml",
        "Dialog",
        "palette: OvtStyle.popupPalette",
    )
    nested = "Dialog {\n    Item {\n        palette: OvtStyle.popupPalette\n    }\n}\n"
    assert wrapper_problems(
        nested, "OvtDialog.qml", "Dialog", "palette: OvtStyle.popupPalette"
    )


def test_guard_rejects_a_combobox_that_binds_only_palette() -> None:
    text = "ComboBox {\n    palette: OvtStyle.popupPalette\n}\n"
    assert wrapper_problems(
        text, "OvtComboBox.qml", "ComboBox", "popup.palette: OvtStyle.popupPalette"
    )
    ok = "ComboBox {\n    popup.palette: OvtStyle.popupPalette\n}\n"
    assert not wrapper_problems(
        ok, "OvtComboBox.qml", "ComboBox", "popup.palette: OvtStyle.popupPalette"
    )


def test_guard_rejects_a_wrapper_use_that_sets_its_own_palette() -> None:
    assert overrides("OvtDialog {\n    palette: x\n}\n")
    assert overrides(
        "Item {\n    OvtPopup {\n        id: p\n        palette.window: 'red'\n    }\n}\n"
    )
    assert overrides("OvtComboBox {\n    popup.palette: x\n}\n")
    assert overrides("OvtContextMenu { palette: x }")
    assert overrides("OvtComboBox { popup.palette: x }")


def test_guard_accepts_a_wrapper_use_that_leaves_the_palette_alone() -> None:
    assert not overrides("OvtDialog {\n    title: 'x'\n    Label { palette: y }\n}\n")
    assert not overrides(
        "OvtComboBox {\n    palette.buttonText: x\n}\n"
    )  # the box, not its list
    assert not overrides("OvtPopup { x: 3 }")


def test_the_tooltip_binding_is_matched_in_any_layout() -> None:
    one = 'Binding { target: root.ToolTip.toolTip; property: "palette"; value: OvtStyle.popupPalette }'
    block = 'Binding {\n  value: OvtStyle.popupPalette\n  property: "palette"\n  target: root.ToolTip.toolTip\n}'
    assert TOOLTIP_BINDING.search(one)
    assert TOOLTIP_BINDING.search(block)
    assert not TOOLTIP_BINDING.search(
        'Binding { target: root.ToolTip.toolTip; property: "text"; value: 1 }'
    )
