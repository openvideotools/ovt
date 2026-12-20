// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.pm.PackageManager
import android.system.Os
import android.util.Log
import java.io.File
import java.io.IOException

/** A plugin-host diagnostic raised by [PluginStore] (chapter 07 §7.9, family `ANA-PLG`). */
internal data class PluginDiagnostic(
    val code: String,
    val message: String,
)

/** What [PluginStore.scan] found: the directories to add to the search path, in order, and the diagnostics. */
internal data class PluginScan(
    val dirs: List<String>,
    val diagnostics: List<PluginDiagnostic>,
)

/**
 * The parts of the Android framework that [PluginStore] needs, so that the search order, the signature rule and the
 * W^X copy are testable without a device (`PluginStoreTest`).
 */
internal interface PluginEnvironment {
    /** `applicationInfo.nativeLibraryDir` of the app. */
    val nativeLibraryDir: String

    /** `filesDir/plugins`: where the user puts `.so` files. */
    val userPluginsDir: File

    /** `codeCacheDir`: the copies of user plugins are loaded from `<codeCacheDir>/plugins`. */
    val codeCacheDir: File

    /** The "Allow user plugins" setting. */
    val allowUserPlugins: Boolean

    /** `nativeLibraryDir` of the installed package [packageName], or null when it is not installed. */
    fun nativeLibraryDirOf(packageName: String): String?

    /** `PackageManager.checkSignatures(app, packageName) == SIGNATURE_MATCH`. */
    fun signaturesMatch(packageName: String): Boolean

    /** True when [file] is owned by the app's uid. */
    fun isOwnedByApp(file: File): Boolean

    fun log(
        priority: Int,
        message: String,
    )
}

/**
 * Plugin `.so` discovery of the app (chapter 13 §13.4.6, §13.4.4 item 6). The allowed locations, in search order:
 *
 * 1. `applicationInfo.nativeLibraryDir` (the bundled plugins);
 * 2. the `nativeLibraryDir` of the codec pack package, only when it is signed with the app's certificate; a
 *    different certificate raises `ANA-PLG-0003` and nothing of that package is loaded;
 * 3. user plugins from `filesDir/plugins`, only while "Allow user plugins" is on: each file owned by the app is
 *    copied to `codeCacheDir/plugins` and made read-only (`0500`), and that copy is what gets `dlopen`ed, so the file
 *    is never writable while mapped (W^X, Android 10+ `untrusted_app` policy).
 */
internal class PluginStore(
    private val env: PluginEnvironment,
    private val codecPackPackages: List<String>,
    private val registered: MutableSet<String> = processRegistered,
) {
    /** Collects the allowed directories and stages the user plugins; adds nothing to the host. */
    fun scan(): PluginScan {
        val dirs = ArrayList<String>()
        val diagnostics = ArrayList<PluginDiagnostic>()
        dirs += env.nativeLibraryDir

        for (pack in codecPackPackages) {
            val packDir = env.nativeLibraryDirOf(pack) ?: continue // not installed: nothing to report
            if (env.signaturesMatch(pack)) {
                if (packDir !in dirs) dirs += packDir
            } else {
                val diagnostic =
                    PluginDiagnostic("ANA-PLG-0003", "codec pack $pack rejected: signing certificate differs from the app's")
                diagnostics += diagnostic
                env.log(Log.ERROR, "${diagnostic.code}: ${diagnostic.message}")
            }
        }

        val staging = stagingDir()
        // Always clear the staging directory first: a plugin the user removed, or switched off, must not stay loadable.
        clearStaging(staging)
        if (env.allowUserPlugins) {
            if (stageUserPlugins(staging) > 0) dirs += staging.path
        }
        return PluginScan(dirs, diagnostics)
    }

    /**
     * [scan] and hand every directory to [addPath] (`OvtNative.addPluginPath`), in order. A directory already handed
     * over in this process is not added again, so an Activity recreation (rotation) does not grow the host's search
     * path.
     */
    fun scanAndRegister(addPath: (String) -> Unit): PluginScan {
        val result = scan()
        synchronized(registered) {
            result.dirs.filter { registered.add(it) }.forEach(addPath)
        }
        return result
    }

    private fun stagingDir() = File(env.codeCacheDir, STAGING_NAME)

    private fun clearStaging(staging: File) {
        staging.listFiles()?.forEach { it.delete() }
    }

    /** Copies the `.so` files of the user directory into [staging] read-only; returns how many were staged. */
    private fun stageUserPlugins(staging: File): Int {
        val sources =
            env.userPluginsDir
                .listFiles { f -> f.isFile && f.name.endsWith(".so") }
                ?.sortedBy { it.name }
                .orEmpty()
        if (sources.isEmpty()) return 0
        if (!staging.isDirectory && !staging.mkdirs()) {
            env.log(Log.WARN, "cannot create $staging")
            return 0
        }
        var staged = 0
        for (source in sources) {
            if (!env.isOwnedByApp(source)) {
                env.log(Log.WARN, "user plugin ${source.name} skipped: not owned by the app")
                continue
            }
            val target = File(staging, source.name)
            try {
                source.copyTo(target, overwrite = true)
                makeReadOnlyExecutable(target)
                staged++
            } catch (e: IOException) {
                target.delete()
                env.log(Log.WARN, "user plugin ${source.name} not staged: ${e.message}")
            }
        }
        return staged
    }

    /** chmod 0500 (owner read and execute, nothing else) with the java.io.File calls, which need no Os import. */
    private fun makeReadOnlyExecutable(file: File) {
        file.setWritable(false, false)
        file.setReadable(false, false)
        file.setExecutable(false, false)
        file.setReadable(true, true)
        file.setExecutable(true, true)
    }

    companion object {
        /** Directory below `codeCacheDir` that holds the loadable copies of user plugins. */
        const val STAGING_NAME = "plugins"

        /** Directories already added to the host in this process. */
        private val processRegistered = HashSet<String>()

        /** Package of the codec pack APK of the `foss` flavour (§13.4.2), same signing key as the app. */
        const val CODEC_PACK_SUFFIX = ".codecpack"

        private const val PREFS = "ovt_settings"
        private const val KEY_ALLOW_USER_PLUGINS = "allow_user_plugins"

        /** The store for this app. The codec pack package is `<applicationId>.codecpack` (debug builds included). */
        fun forContext(context: Context): PluginStore =
            PluginStore(
                AndroidPluginEnvironment(context),
                listOf(
                    context.packageName + CODEC_PACK_SUFFIX,
                ),
            )

        /** Sets the "Allow user plugins" toggle; takes effect at the next [scan]. */
        fun setAllowUserPlugins(
            context: Context,
            allow: Boolean,
        ) {
            context
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .edit()
                .putBoolean(KEY_ALLOW_USER_PLUGINS, allow)
                .apply()
        }

        internal fun allowUserPlugins(context: Context): Boolean =
            context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getBoolean(KEY_ALLOW_USER_PLUGINS, false)
    }
}

/** [PluginEnvironment] over a real [Context]. */
internal class AndroidPluginEnvironment(
    private val context: Context,
) : PluginEnvironment {
    override val nativeLibraryDir: String get() = context.applicationInfo.nativeLibraryDir
    override val userPluginsDir: File get() = File(context.filesDir, "plugins")
    override val codeCacheDir: File get() = context.codeCacheDir
    override val allowUserPlugins: Boolean get() = PluginStore.allowUserPlugins(context)

    override fun nativeLibraryDirOf(packageName: String): String? =
        try {
            context.packageManager.getApplicationInfo(packageName, 0).nativeLibraryDir
        } catch (_: PackageManager.NameNotFoundException) {
            null
        }

    // checkSignatures(String, String) is the call available from minSdk 28.
    @Suppress("DEPRECATION")
    override fun signaturesMatch(packageName: String): Boolean =
        context.packageManager.checkSignatures(context.packageName, packageName) == PackageManager.SIGNATURE_MATCH

    override fun isOwnedByApp(file: File): Boolean =
        try {
            Os.stat(file.path).st_uid == Os.getuid()
        } catch (_: Exception) {
            false
        }

    override fun log(
        priority: Int,
        message: String,
    ) {
        Log.println(priority, "OVT", message)
    }
}
