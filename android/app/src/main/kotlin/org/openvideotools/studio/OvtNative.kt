// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.view.Surface

/**
 * Kotlin side of the JNI glue `android/app/src/main/cpp/ovt_jni.cpp` (chapter 13 §13.4.4). The native functions
 * are registered with RegisterNatives from JNI_OnLoad of libovt_jni.so; they are internal to the app and not part
 * of the C API of chapter 12. WI-0.050 added `ovt_jni_version`, WI-0.051 the file entry points, WI-0.052 the
 * surface, headroom and display entry points, WI-0.053 the plugin entry points, #1624 the analysis probe and WI-A.400
 * the resize and visibility ones; the lifecycle entry points are not here yet.
 */
object OvtNative {
    init {
        System.loadLibrary("ovt_jni")
    }

    /**
     * `ovt_jni_version`: `{"version":"<ovt_version_string()>","build":<ovt_build_info_json()>}`, or null if the
     * native side could not allocate the string.
     */
    @JvmStatic
    external fun version(): String?

    /**
     * `ovt_jni_open_fd`: [fd] must come from `ParcelFileDescriptor.detachFd()`; the native side takes ownership at
     * the call and closes it on failure too, so the caller never closes it. [size] is
     * `ParcelFileDescriptor.getStatSize()` (a value <= 0 means unknown: the library asks fstat). Returns a session
     * handle, or 0 when the file or its container could not be opened (logged under tag `OVT`).
     */
    @JvmStatic
    external fun openFd(
        fd: Int,
        size: Long,
        displayName: String?,
    ): Long

    /** `ovt_jni_close`: closes the container, the file and its descriptor. 0 is a no-op. */
    @JvmStatic
    external fun close(session: Long)

    /** `ovt_jni_file_size`: `ovt_file_size()` of the session's file, 64-bit; 0 for no session. */
    @JvmStatic
    external fun fileSize(session: Long): Long

    /** `ovt_jni_info_json`: the debug overlay's JSON (file, container format, tracks), or null. */
    @JvmStatic
    external fun infoJson(session: Long): String?

    /**
     * `ovt_jni_surface_attach` (WI-A.400 `nativeSurfaceCreated`, per #849): tags [surface] with the
     * dataspace of the display's encoding, logs `OVT_HDR dataspace=<BT2020_PQ|BT2020_HLG|SRGB>` and draws into it while
     * the sibling is visible. The attached surface again only redraws it; a new surface releases the old window first.
     * False when the surface could not be initialised (the reason is in logcat, tag OVT).
     */
    @JvmStatic
    external fun nativeSurfaceCreated(
        session: Long,
        surface: Surface,
    ): Boolean

    /**
     * `ovt_jni_surface_resize` (WI-A.400 `nativeSurfaceChanged`): the surface's new buffer size. The EGL surface is kept
     * and redrawn at that size; false when nothing is attached, the sibling is hidden or the redraw failed.
     */
    @JvmStatic
    external fun nativeSurfaceChanged(
        session: Long,
        width: Int,
        height: Int,
    ): Boolean

    /** `ovt_jni_surface_detach` (WI-A.400 `nativeSurfaceDestroyed`): releases the window; call from `surfaceDestroyed`. */
    @JvmStatic
    external fun nativeSurfaceDestroyed(session: Long)

    /**
     * `ovt_jni_set_visible` (WI-A.400 `nativeSetVisible`): the sibling is shown (true) or hidden by the popup rule
     * (chapter 11 §11.5.5 item 3, R-ARCH-3). Nothing is drawn to the window while it is hidden.
     */
    @JvmStatic
    external fun nativeSetVisible(
        session: Long,
        visible: Boolean,
    )

    /** `ovt_jni_set_headroom`: the live `Display.hdrSdrRatio` (API 34+) for `DisplayTarget.headroom`. */
    @JvmStatic
    external fun setHeadroom(
        session: Long,
        hdrSdrRatio: Float,
    )

    /**
     * `ovt_jni_set_display_caps`: the display's HDR types and luminance (WI-4.458's `nativeSetDisplayCaps`
     * arguments), which pick the encoding of the next attach. See [DisplayCaps].
     */
    @JvmStatic
    external fun setDisplayCaps(
        session: Long,
        hdrTypes: IntArray,
        maxNits: Float,
        minNits: Float,
        maxFallNits: Float,
        hdrSdrRatio: Float,
        apiLevel: Int,
    )

    /**
     * `ovt_jni_add_plugin_path`: `ovt_plugins_add_search_path(dir)`. Called by [PluginStore] once per allowed
     * directory, in search order (chapter 13 §13.4.6). A refused directory is logged under tag `OVT`.
     */
    @JvmStatic
    external fun addPluginPath(dir: String)

    /**
     * `ovt_jni_plugins_list`: the `ovt_plugins_list` PluginList FlatBuffer (chapter 06 §6.3) as bytes, or null on
     * failure. Scans the search path first when no scan has run.
     */
    @JvmStatic
    external fun pluginsList(): ByteArray?

    /**
     * `ovt_jni_analysis_probe`: analyses decode index [decodeIndex] of track [trackIndex] of [session] with the
     * codec's default analysis plugin (the path of the app's analysis band) and returns
     * `{"plugin":"<id>","codec":<n>,"decode_index":<n>,"blocks":<n>,"leaf_blocks":<n>,"cells":<n>,"mvs":<n>}`, or
     * `{"error":"<step>: <status>","last_error":{...}}`. Null only when memory runs out. Used by AnalysisPluginTest.
     */
    @JvmStatic
    external fun analysisProbe(
        session: Long,
        trackIndex: Int,
        decodeIndex: Int,
    ): String?
}
