// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The natives of org.openvideotools.studio.ShellBridge (Android only): MainActivity's reads and writes of the QML
// root's properties, carried out on the Qt thread. See shell_bridge_android.cpp.

#pragma once

namespace ovt::app {

// Registers ShellBridge's natives. Called from main() on the Qt thread, before the QML root loads; returns false (and
// logs) when the class or a method is missing.
bool register_shell_bridge();

}  // namespace ovt::app
