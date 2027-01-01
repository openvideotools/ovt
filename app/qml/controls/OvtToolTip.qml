// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A ToolTip with the theme palette (#1885): popups take their palette from their window, not from the item they belong to
// (#1872), so every popup in app/qml is an Ovt* type that carries OvtStyle.popupPalette. A raw
// `ToolTip` is rejected by tools/tests/test_popup_palette_guard.py.

import QtQuick.Controls
import OvtStudio

ToolTip {
    palette: OvtStyle.popupPalette
}
