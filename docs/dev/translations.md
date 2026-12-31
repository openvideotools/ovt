<!--
SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
SPDX-License-Identifier: CC-BY-SA-4.0
-->

# Translations

How the text of OVT Studio is translated (FR-GUI-023; chapter 11 §11.6 rule 8; WI-1.476).

- Every user-visible string in `app/qml/` is written `qsTr("...")`, in C++ `tr("...")`. Spec names
  (`SyntaxNode.name`) are never translated.
- The catalogues are `app/i18n/ovt-studio_en.ts` (English, the source text) and `app/i18n/ovt-studio_pseudo.ts` (the
  pseudo-locale: accented letters in brackets with about 30 % padding, so a hard-coded width or an untranslated string
  shows at once). They are generated, not edited by hand, and carry no line numbers.
- Settings ▸ General ▸ Language (`general.language`) selects one of them. `Translator` (`app/src/translator.cpp`)
  installs the embedded catalogue and retranslates the QML engine, without a restart. English installs nothing.

## When you add or change a string

The `check-i18n` pre-commit hook and the CTest entry `ovt_i18n_catalogues_fresh` (label `fast`) fail when a catalogue is
out of date. Update both files and commit them with your change:

```sh
python3 tools/i18n.py update        # needs Qt's lupdate on PATH, or --lupdate <path-to-lupdate>
```

On Ubuntu `lupdate` comes with `qt6-tools-dev-tools` (`/usr/lib/qt6/bin/lupdate`); the Qt kit of
`tools/install_qt.py` has it in `bin/`. `python3 tools/i18n.py check [--lupdate <path>]` runs the same check as CI.

When two pull requests both add strings, the second to merge regenerates after merging `main`: run the command again
and commit the result. The catalogues are rewritten from scratch each time, so there is no merge conflict to resolve by
hand.
