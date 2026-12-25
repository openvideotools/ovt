// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

/**
 * Issue #1583 diagnostics, not for merge: asks the Qt thread to render again (step 1) or to hide and show the Qt
 * windows (step 2), to see which one brings the surface back after a screen off during a cold start. Registered by
 * libovt_studio's main() (qt_view_android.cpp).
 */
public final class OvtQtRetry {
    private OvtQtRetry() {}

    /** Step 1: requestUpdate on every QQuickWindow. Step 2: hide and show them. Runs on the Qt thread. */
    public static native void retry(int step);
}
