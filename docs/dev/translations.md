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

When two pull requests both add strings, the second to merge has to regenerate after merging `main` if `main` gained a
string meanwhile: run the command again and commit the result. The catalogues are rewritten from scratch each time, in
a fixed order, with no line numbers. Checked locally (WI-1.476a, two branches off one commit, each regenerated):

| Two branches add | `git merge` | Freshness check afterwards |
|---|---|---|
| a string each in different QML files | merges cleanly | passes |
| a string each in the same file, at different places | merges cleanly | passes |
| a string each in new files that sort next to each other | conflict in both `.ts` files | fails until regenerated |

So most merges need nothing. After a conflict, never edit the markers: take either side of the `.ts` files,
run `python3 tools/i18n.py update`, and `git add app/i18n`. The check names a file that is not well-formed XML and
this command.

With CI set, a Qt without LinguistTools registers the failing test `i18n:linguist_tools_missing`.
