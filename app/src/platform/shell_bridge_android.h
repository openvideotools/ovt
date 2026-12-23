// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H
#define OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H

namespace ovt::app {

// Registers ShellBridgeNative.write/read (shell_bridge_android.cpp). Android only; call from main() before the
// QtQuickView loads its root.
bool registerShellBridgeNatives();

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_SHELL_BRIDGE_ANDROID_H
