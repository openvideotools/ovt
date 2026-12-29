// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicInteger

/**
 * The QML root's properties, written and read on the Qt thread (WI-A.452b; issue #1255).
 *
 * Qt 6.8's QtQuickView.setProperty() and getProperty() run QMetaProperty::write/read on the calling thread
 * (qandroidquickviewembedding.cpp), which for [MainActivity] is the Android UI thread: the root's QML handlers and
 * bindings then ran JavaScript there while the Qt thread used the same engine, and the `openedDocument` handler
 * opened a file from the wrong thread (SIGSEGV in QV4 on a Pixel Fold). Every write here is queued to the Qt thread
 * in order (app/src/platform/shell_bridge.cpp); a read never blocks: its value comes back on the Qt thread.
 *
 * One instance per Activity. After [close] (onDestroy) nothing more is posted; writes already queued for a root that
 * is destroyed by then are dropped on the native side.
 */
internal class ShellBridge {
    @Volatile private var open = true

    /** The last value a [refresh] read for each property, for test hooks that poll. */
    private val lastRead = ConcurrentHashMap<String, Any>()

    private val writeCount = AtomicInteger()

    /** How many writes were handed to the Qt thread (a test hook: #1712 checks that a finishing Activity writes none). */
    val writes: Int
        get() = writeCount.get()

    /** `root.<name> = value` on the Qt thread; [value] is a String, Int, Double, Float or Boolean. */
    fun write(
        name: String,
        value: Any,
    ) {
        if (open) {
            writeCount.incrementAndGet()
            ShellBridgeNative.write(name, value)
        }
    }

    /** Reads `root.<name>` on the Qt thread and hands the value (null when there is none) to [onValue] there. */
    fun read(
        name: String,
        onValue: (Any?) -> Unit,
    ) {
        if (open) ShellBridgeNative.read(name, ShellValueReader { onValue(it) })
    }

    /** Test hooks: the value of the last read of [name] (null before one completed), and a new read started. */
    fun refresh(name: String): Any? {
        read(name) { value -> if (value == null) lastRead.remove(name) else lastRead[name] = value }
        return lastRead[name]
    }

    fun close() {
        open = false
    }
}

/** Called on the Qt thread with a property value (shell_bridge_android.cpp). */
fun interface ShellValueReader {
    fun onValue(value: Any?)
}

/** Registered from libovt_studio's main() (shell_bridge_android.cpp), before the QtQuickView loads its root. */
object ShellBridgeNative {
    @JvmStatic
    external fun write(
        name: String,
        value: Any,
    )

    @JvmStatic
    external fun read(
        name: String,
        reader: ShellValueReader,
    )

    /**
     * Posts a hide of the Qt window [windowRef] (a QWindow pointer, OvtQtResume.windowReferenceOf) to the Qt thread,
     * without waiting for it (issue #1650).
     */
    @JvmStatic
    external fun hideWindow(windowRef: Long)

    /** Issue #1652 test seam (debuggable builds only): MainActivity asks for the next shell window's exposes held. */
    @Volatile
    internal var holdExposesForTest = false

    /** Called by the native side once, for the shell window: whether to hold its exposes back (and forget the ask). */
    @JvmStatic
    fun takeHoldExposesForTest(): Boolean =
        holdExposesForTest.also {
            holdExposesForTest = false
        }

    /**
     * Issue #1652 test seam, UI thread, in onStop before super.onStop: the Qt thread queues the held expose (flagged
     * exposed, Qt still Inactive) and waits for [releaseHeldExposeForTest]. True once it waits; false when there was no
     * held window or the Qt thread did not take the task within 2 s.
     */
    @JvmStatic
    external fun armHeldExposeForTest(): Boolean

    /**
     * Issue #1652 test seam, UI thread, right after super.onStop: the Qt thread processes the expose. [qtSuspended] is
     * whether super.onStop did suspend Qt; when it did not, the outcome says so and the test fails.
     */
    @JvmStatic
    external fun releaseHeldExposeForTest(qtSuspended: Boolean)

    /** Issue #1652 test seam, UI thread, after [releaseHeldExposeForTest]: waits (2 s at most) until it is processed. */
    @JvmStatic
    external fun awaitHeldExposeProcessedForTest()

    /**
     * Issue #1652 test seam, UI thread, never waits: whether the held window is shown (the Qt thread's last answer;
     * each call asks it again). MainActivity's draw gate polls it.
     */
    @JvmStatic
    external fun heldWindowReadyForTest(): Boolean

    /** Issue #1652 test seam: what became of the held expose, one of the HELD_EXPOSE_* values. */
    @JvmStatic
    external fun heldExposeOutcomeForTest(): Int

    /**
     * Issue #1720 test seam, from a test's thread (never the UI thread): replays the held window's first expose while
     * Qt runs, holding Qt's deadlock protector until the scene graph error is reported or the window draws (3 s at
     * most), so the render thread gets no first surface with no Activity stopped. True when the error was reported.
     * Like every *ForTest native here, it is registered by name from C++ (RegisterNatives): once R8/minify is turned
     * on, ShellBridgeNative's natives need keep rules, or the registration fails.
     */
    @JvmStatic
    external fun replayHeldExposeWithoutSurfaceForTest(): Boolean

    /**
     * Issue #1869 test seam, from a test's thread (never the UI thread): on the Qt thread, clears Qt's focus window and
     * passes the key focus on as a deleted window's release does. 1: a window got it, 0: none did, -1: not run in 2 s.
     * Registered in debuggable APKs only: in a release APK the call throws UnsatisfiedLinkError.
     */
    @JvmStatic
    external fun passKeyFocusForTest(): Int

    /** The held expose was queued flagged exposed before onStop and processed after it, with Qt stopped. */
    const val HELD_EXPOSE_AFTER_STOP = 1

    /**
     * Issue #1652, called by platform.cpp on the Qt thread: the Qt window [windowRef] drew nothing and cannot create its
     * scene graph, and never will. True when its Activity rebuilds itself: it was stopped since it was created (the
     * launch race, #1652), or nothing stopped and the process has not rebuilt that way in the last 30 s (#1720); false
     * leaves the error fatal.
     */
    @JvmStatic
    fun sceneGraphLost(windowRef: Long): Boolean = MainActivity.sceneGraphLost(windowRef)

    /**
     * Issue #1742, called by platform.cpp on the Qt thread before it decides on a scene graph error: whether a live
     * (not yet destroyed) MainActivity owns the Qt window [windowRef]. A window that none owns belongs to an Activity
     * destroyed before Qt made the window, and is never shown.
     */
    @JvmStatic
    fun windowHasLiveOwner(windowRef: Long): Boolean = MainActivity.windowHasLiveOwner(windowRef)

    /** Issue #1742 test seam (debuggable builds; set by QtViewWindowRaceTest): the next shell window's scene graph fails. */
    @Volatile
    internal var failNextSceneGraphForTest = false

    /** Called by the native side once per shell window: whether to make its scene graph fail (and forget the ask). */
    @JvmStatic
    fun takeFailSceneGraphForTest(): Boolean =
        failNextSceneGraphForTest.also {
            failNextSceneGraphForTest = false
        }

    /** Issue #1742 test seam: how many forced scene graph errors the handler took without aborting. */
    @Volatile
    var forcedSceneGraphErrorsSurvived = 0
        private set

    /** Called by the native side (Qt thread) after a forced scene graph error that did not abort. */
    @JvmStatic
    fun forcedSceneGraphErrorSurvivedForTest() {
        forcedSceneGraphErrorsSurvived += 1
    }
}
