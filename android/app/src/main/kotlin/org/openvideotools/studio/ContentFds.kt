// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.net.Uri
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.util.Log
import androidx.annotation.Keep
import androidx.annotation.WorkerThread
import java.io.FileNotFoundException

/**
 * Read descriptors for `content://` documents, for the Qt shell's file-open chain (WI-A.452b;
 * chapter 11 §11.5.6). The QML Project holds a document by its URI (§11.2.6 keeps `content://` URIs verbatim), and
 * `app/src/stream_session.cpp` opens it through [openReadFd] (JNI from its job thread) and `ovt_file_open_fd`, which
 * takes the descriptor over. The same path serves a URI the user picked, a recent entry, an `.ovtproj` and the URIs of a
 * restored GUI state (WI-A.455), so the Kotlin side does not have to hand native handles to Qt.
 *
 * The grant is the app's: a persisted one (picker, recents) or the temporary one of a VIEW/SEND intent, which lasts as
 * long as the process. [init] keeps the application context; nothing else is held.
 */
@Keep
object ContentFds {
    private const val TAG = "OVT"

    @Volatile
    private var context: Context? = null

    /** Called by MainActivity.onCreate. */
    fun init(context: Context) {
        this.context = context.applicationContext
    }

    /**
     * A detached read descriptor of [uri], or -1 when the document cannot be opened or is not a regular file (a pipe:
     * `GUI-AND-0001`, which the Kotlin picker reports and offers to copy). The caller owns (closes) the descriptor.
     */
    @JvmStatic
    @Keep
    @WorkerThread
    fun openReadFd(uri: String): Int {
        val resolver = context?.contentResolver ?: return -1
        val pfd =
            try {
                resolver.openFileDescriptor(Uri.parse(uri), "r")
            } catch (e: FileNotFoundException) {
                Log.e(TAG, "OVT: cannot open $uri for the shell: ${e.message}")
                null
            } catch (e: SecurityException) {
                Log.e(TAG, "OVT: no access to $uri for the shell: ${e.message}")
                null
            } catch (e: RuntimeException) {
                Log.e(TAG, "OVT: provider failed to open $uri for the shell: $e")
                null
            } ?: return -1
        val regular =
            try {
                OsConstants.S_ISREG(Os.fstat(pfd.fileDescriptor).st_mode)
            } catch (e: ErrnoException) {
                false
            }
        if (!regular) {
            pfd.close()
            Log.e(TAG, "OVT: ${FilePicker.GUI_AND_0001}: ${FilePicker.GUI_AND_0001_MESSAGE} ($uri)")
            return -1
        }
        return pfd.detachFd()
    }

    /**
     * A detached write descriptor of [uri], truncating it (the user may have picked an existing document), or -1 when
     * it cannot be opened (WI-A.452c, #1322). The mirror of [openReadFd] for File ▸ Export ▸ Container as JSON…: the
     * app's export job writes the core's bytes to it. Providers need not give a regular file, so the descriptor is not
     * checked for one. The caller owns (closes) the descriptor.
     */
    @JvmStatic
    @Keep
    @WorkerThread
    fun openWriteFd(uri: String): Int {
        val resolver = context?.contentResolver ?: return -1
        val parsed = Uri.parse(uri)
        return try {
            // "wt" truncates; a provider that does not know the "t" flag rejects it, and then a plain "w" is left.
            var truncated = true
            val pfd =
                try {
                    resolver.openFileDescriptor(parsed, "wt")
                } catch (e: FileNotFoundException) {
                    truncated = false
                    resolver.openFileDescriptor(parsed, "w")
                } catch (e: IllegalArgumentException) {
                    truncated = false
                    resolver.openFileDescriptor(parsed, "w")
                } ?: return -1
            if (!truncated) {
                // "w" has not reliably truncated since Android 10: a shorter export would leave old bytes at the end
                // and corrupt the JSON. A pipe or other non-seekable provider file refuses; that needs no truncation.
                try {
                    Os.ftruncate(pfd.fileDescriptor, 0)
                } catch (e: ErrnoException) {
                    Log.w(TAG, "OVT: cannot truncate $uri: ${e.message}")
                }
            }
            pfd.detachFd()
        } catch (e: FileNotFoundException) {
            Log.e(TAG, "OVT: cannot open $uri for writing: ${e.message}")
            -1
        } catch (e: SecurityException) {
            Log.e(TAG, "OVT: no write access to $uri: ${e.message}")
            -1
        } catch (e: RuntimeException) {
            Log.e(TAG, "OVT: provider failed to open $uri for writing: $e")
            -1
        }
    }
}
