// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/** Test-only JNI entry points (debug builds only, #849); `ovt_jni.cpp` registers them when this class is present. */
object OvtNativeTest {
    init {
        // Its JNI_OnLoad registers this class too; no native call here (it may run before registration).
        System.loadLibrary("ovt_jni")
    }

    /** `ovt_jni_surface_stats` (WI-A.400): the native window bookkeeping, in [SurfaceStats] field order. */
    @JvmStatic
    external fun surfaceStats(): LongArray?

    /** WI-A.401b: forces the display's HDR_TYPE_* values (null: the real ones again); main thread only. */
    @JvmStatic
    external fun forceHdrTypes(types: IntArray?)

    /**
     * WI-A.401b: faults in the renderer's real EGL backend. [dataspaceRc] non-zero answers every HDR dataspace set
     * (AT3); [failWindowSurface] makes every eglCreateWindowSurface fail (a complete NATIVE failure, C3).
     */
    @JvmStatic
    external fun failHdr(
        dataspaceRc: Int,
        failWindowSurface: Boolean,
    )

    /** WI-A.401b: clears the faults, forced types and the process's HDR-disabled flags (main thread). */
    @JvmStatic
    external fun resetHdr()

    /**
     * WI-4.458: what libovt-render's `display_probe()` answers now (the caps the app's DisplayCaps shows), as one line
     * of `key=value` fields with quoted strings; parsed by [ProbedDisplayCaps.read]. Null without libovt-render.
     */
    @JvmStatic
    external fun displayCaps(): String?

    /** WI-A.401b: `hdr_surface_test_state()`, parsed by [HdrSurfaceState.read]. */
    @JvmStatic
    external fun hdrSurfaceState(): String?

    /**
     * WI-A.454 (F1): the R16F plane fallback forced for the whole process (OVT_RENDER_FORCE_NO_R16=1), so that a 12-bit
     * picture is refused (RND-0001) on every GPU, norm16 or not. [resetHdr] clears it.
     */
    @JvmStatic
    external fun forceHalfPlanes(force: Boolean)

    /**
     * WI-A.454 part b1 (Reviewer D's conditions): while on, PictureHost keeps a NATIVE start that is SDR only for want
     * of a 10-bit window config on the sibling's window (the emulator's hand-over tests), instead of going EMBEDDED;
     * a refused dataspace (RND-0050) still goes EMBEDDED. Off by default; [resetHdr] clears it. A run with it on is
     * never AT1 evidence: every OVT_HDR_AT line then says allow_sdr_native=1.
     */
    @JvmStatic
    external fun allowSdrNativeForTest(allow: Boolean)

    /** Whether [allowSdrNativeForTest] is on, as libovt-render sees it. */
    @JvmStatic
    external fun sdrNativeAllowedForTest(): Boolean

    /**
     * #1968 (Reviewer D): while [xy] holds points (x, y pairs in window pixels from the top left), libovt-render reads
     * every NATIVE frame back at them before the swap, so that a test can tell a picture drawn wrong from one the
     * compositor showed wrong. Null or empty turns it off; [resetHdr] clears it.
     */
    @JvmStatic
    external fun nativeReadbackPointsForTest(xy: IntArray?)

    /** The last NATIVE frame read back: "frame=<n> picture=<0|1> size=<w>x<h> <x>,<y>=<r>,<g>,<b> ...", or "". */
    @JvmStatic
    external fun nativeReadbackForTest(): String?

    /** The line of the last frame=1 (the first NATIVE frame on a window), kept beside the last line; "" before one. */
    @JvmStatic
    external fun nativeFirstReadbackForTest(): String?

    /** The last NATIVE start's frame 1 composition time (EGL, CLOCK_MONOTONIC ns), 0 until it is known (#1968). */
    @JvmStatic
    external fun nativeFirstCompositionNsForTest(): Long

    /** The same frame 1's display present time (EGL, CLOCK_MONOTONIC ns), 0 until known or if unknowable (#1968). */
    @JvmStatic
    external fun nativeFirstPresentNsForTest(): Long

    /**
     * WI-A.411's device record (#1736): `hdr_time_upload_for_test()`, `frames` uploads of a 4K 10-bit 4:2:0 picture
     * through a VideoSurface of the hook's own, EMBEDDED on a GLES context of its own (WI-A.454 part b2: the sibling
     * has no VideoSurface any more), with the R16F fallback forced when [forceHalf]. Call on the main thread.
     */
    @JvmStatic
    external fun timeHdrUpload(
        forceHalf: Boolean,
        frames: Int,
    ): String?

    /**
     * WI-A.407 (#1089): `probe_codes_for_test()`, a 256x128 10-bit picture of distinct codes shown EMBEDDED on a GLES
     * context of the hook's own; every sample is picked and Pick.code[] compared with the CPU copy (the R16F fallback
     * forced when [forceHalf]). Call on the main thread.
     */
    @JvmStatic
    external fun probeCodes(forceHalf: Boolean): String?
}

/**
 * The HDR sibling's native state (`OvtNativeTest.hdrSurfaceState`): since WI-A.454 part b2 only the bookkeeping and
 * libovt-render's process-wide HDR state; nothing in it draws (PictureHost is the window's only producer).
 */
data class HdrSurfaceState(
    val fields: Map<String, String>,
    val hdrReason: String,
) {
    val nativeBuild get() = fields["native_build"] == "1"
    val hdrDisabled get() = fields["hdr_disabled"] == "1"
    val held get() = fields["held"]?.toIntOrNull() ?: 0
    val ready get() = fields["ready"] == "1"

    companion object {
        fun read(): HdrSurfaceState {
            val lines = (OvtNativeTest.hdrSurfaceState() ?: "").split('\n')
            val fields =
                lines
                    .firstOrNull()
                    .orEmpty()
                    .split(' ')
                    .mapNotNull {
                        val at = it.indexOf('=')
                        if (at > 0) it.substring(0, at) to it.substring(at + 1) else null
                    }.toMap()
            val reason = lines.firstOrNull { it.startsWith("hdr_reason=") }?.removePrefix("hdr_reason=").orEmpty()
            return HdrSurfaceState(fields, reason)
        }
    }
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

/** libovt-render's Android display probe (`OvtNativeTest.displayCaps`, WI-4.458). */
data class ProbedDisplayCaps(
    val fields: Map<String, String>,
) {
    val hdrCapable get() = fields["hdr_capable"] == "1"
    val supportsPq get() = fields["supports_pq"] == "1"
    val supportsHlg get() = fields["supports_hlg"] == "1"
    val maxNits get() = fields["max_nits"]?.toFloatOrNull() ?: 0f
    val source get() = fields["source"].orEmpty()
    val reason get() = fields["reason"].orEmpty()
    val detail get() = fields["detail"].orEmpty()

    override fun toString() = fields.toString()

    companion object {
        private val field = Regex("""(\w+)=("([^"]*)"|\S*)""")

        fun read(): ProbedDisplayCaps? {
            val line = OvtNativeTest.displayCaps() ?: return null
            return ProbedDisplayCaps(
                field.findAll(line).associate { m ->
                    m.groupValues[1] to (if (m.groupValues[2].startsWith('"')) m.groupValues[3] else m.groupValues[2])
                },
            )
        }
    }
}
