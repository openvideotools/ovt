// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FR-GUI-023 (WI-1.476, part 1: the plumbing): choosing the pseudo-locale in Settings swaps the catalogue and every
// qsTr() text that is already marked shows the pseudo-localised form, without a restart; choosing English brings the
// source text back. The expected texts are the ones tools/i18n.py writes into app/i18n/ovt-studio_pseudo.ts.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "I18n"
    when: windowShown
    width: 800
    height: 600

    Actions {
        id: actions
    }

    Dialogs {
        id: dialogs

        actions: actions
        overlayParent: testCase
    }

    function init() {
        // The test settings directory is a temporary one (tst_main.cpp), so this never touches the user's file.
        Settings.setValue("general", "language", "en")
        compare(Translator.language, "en")
    }

    function cleanup() {
        Settings.setValue("general", "language", "en")
    }

    function pseudoAvailable() {
        if (!Translator.setLanguage("pseudo"))
            return false
        Translator.setLanguage("en")
        return true
    }

    function test_englishIsTheSourceText() {
        compare(dialogs.preferences.title, "Preferences")
    }

    function test_pseudoLocaleAppliesWithoutRestart() {
        if (!pseudoAvailable())
            skip("the catalogues are not built (Qt LinguistTools missing)")
        compare(dialogs.preferences.title, "Preferences")
        verify(Settings.setValue("general", "language", "pseudo"))
        tryCompare(Translator, "language", "pseudo")
        compare(dialogs.preferences.title, "[Préféréñçéš ~~~~]")
        verify(dialogs.preferences.groups.some(g => g.label === "[Géñéràl ~~~]"))
        // The same dialog object: nothing was re-created.
        verify(Settings.setValue("general", "language", "en"))
        tryCompare(Translator, "language", "en")
        compare(dialogs.preferences.title, "Preferences")
    }

    function test_theLanguageRowIsTranslatedToo() {
        if (!pseudoAvailable())
            skip("the catalogues are not built (Qt LinguistTools missing)")
        const row = () => dialogs.preferences.rows.find(r => r.key === "language")
        compare(row().label, "Language")
        Settings.setValue("general", "language", "pseudo")
        tryCompare(Translator, "language", "pseudo")
        compare(row().label, "[Làñgüàgé ~~~]")
    }

    function test_aLanguageWithoutCatalogueIsRejected() {
        verify(!Translator.setLanguage("xx"))
        compare(Translator.language, "en")
        compare(Translator.languages(), ["en", "pseudo"])
    }
}
