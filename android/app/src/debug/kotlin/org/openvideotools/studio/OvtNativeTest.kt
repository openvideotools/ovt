// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * Test-only JNI entry points (debug builds and their instrumentation tests only; #849). `ovt_jni.cpp` registers them
 * from JNI_OnLoad when this class is in the APK and skips them in release builds, which do not contain it.
 */
object OvtNativeTest {
    init {
        // Loads libovt_jni.so if OvtNative has not yet; its JNI_OnLoad registers this class too. No native call here:
        // JNI_OnLoad may initialise this class before the natives are registered.
        System.loadLibrary("ovt_jni")
    }

    /**
     * `ovt_jni_surface_stats` (WI-A.400): the native window bookkeeping as
     * `[held, acquired, released, inits, failures, resizes, width, height, visible, ready]` (see [SurfaceStats]).
     */
    @JvmStatic
    external fun surfaceStats(): LongArray?
}

/** The native window bookkeeping of WI-A.400 (`OvtNativeTest.surfaceStats`), for the instrumentation tests. */
data class SurfaceStats(
    val held: Long,
    val acquired: Long,
    val released: Long,
    val inits: Long,
    val failures: Long,
    val resizes: Long,
    val width: Long,
    val height: Long,
    val visible: Boolean,
    val ready: Boolean,
) {
    companion object {
        /** Reads `OvtNativeTest.surfaceStats()`; null when the native side could not allocate the array. */
        fun read(): SurfaceStats? {
            val v = OvtNativeTest.surfaceStats() ?: return null
            if (v.size < FIELDS) return null
            return SurfaceStats(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8] != 0L, v[9] != 0L)
        }

        private const val FIELDS = 10
    }
}
