# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/i18n.py (WI-1.476): the pseudo-locale and the static catalogue check."""

from __future__ import annotations

import re
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(TOOLS))

import i18n  # noqa: E402  (the module is next to the tests)


def test_pseudo_keeps_placeholders_markup_and_entities() -> None:
    text = "%1 of %n <b>match</b>(es) &amp; &File"
    out = i18n.pseudo(text)
    for kept in ("%1", "%n", "<b>", "</b>", "&amp;", "&F"):
        assert kept in out
    assert out.startswith("[")
    assert out.endswith("]")


def test_pseudo_pads_and_is_deterministic() -> None:
    assert i18n.pseudo("Preferences") == i18n.pseudo("Preferences")
    assert len(i18n.pseudo("Preferences")) > len("Preferences") + 2
    assert i18n.pseudo("") == "[]"


def test_literal_sources_reads_plain_calls_only() -> None:
    found = i18n.literal_sources()
    assert "Preferences" in found
    assert all("qsTr" not in s for s in found)


def test_committed_catalogues_pass_the_static_check() -> None:
    assert i18n.check(None) == []


def test_committed_catalogues_have_no_unfinished_entry_and_no_locations() -> None:
    for locale in i18n.LOCALES:
        text = (i18n.I18N_DIR / f"ovt-studio_{locale}.ts").read_text(encoding="utf-8")
        assert "unfinished" not in text
        assert "<location" not in text
        assert re.search(r'sourcelanguage="en"', text)


def test_a_missing_entry_fails_and_names_the_update_command(tmp_path: Path, monkeypatch, capsys) -> None:
    qml = tmp_path / "app" / "qml"
    qml.mkdir(parents=True)
    (qml / "X.qml").write_text('import QtQuick\nText { text: qsTr("A string nobody catalogued") }\n')
    monkeypatch.setattr(i18n, "ROOT", tmp_path)  # the catalogues (I18N_DIR) stay the committed ones
    monkeypatch.setattr(sys, "argv", ["i18n.py", "check"])
    assert i18n.main() == 1
    err = capsys.readouterr().err
    assert "A string nobody catalogued" in err
    assert "python3 tools/i18n.py update" in err
