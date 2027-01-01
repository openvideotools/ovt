// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Instrumentation
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import androidx.appcompat.app.AlertDialog
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONArray
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Instrumentation tests of WI-A.452 (chapter 11 §11.5.6): the Storage Access Framework flows over a test
 * `DocumentsProvider` ([TestDocumentsProvider], in the debug build, enabled only while a test runs). Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest` on the API 36 emulator.
 *
 * The test calls `FilePicker.open(uri, persist = true)`, what the picker's result callback does, with `content://`
 * URIs of that provider. Its own-UID provider offers no persistable grant; the real-picker restart check is manual
 * (`docs/acceptance/wi/WI-A.452.md`).
 */
@RunWith(AndroidJUnit4::class)
class SafFlowsTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val provider = ComponentName(context, TestDocumentsProvider::class.java)
    private val documents = File(context.cacheDir, TestDocumentsProvider.DIR_NAME)

    @Before
    fun setUp() {
        onMain {
            OvtSession.close()
            RecentFiles(context).clear()
        }
        documents.deleteRecursively()
        documents.mkdirs()
        CopyToAppStorage.destinationDir(context).deleteRecursively()
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED,
            PackageManager.DONT_KILL_APP,
        )
    }

    @After
    fun tearDown() {
        onMain {
            OvtSession.close()
            RecentFiles(context).clear()
        }
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT,
            PackageManager.DONT_KILL_APP,
        )
        documents.deleteRecursively()
        CopyToAppStorage.destinationDir(context).deleteRecursively()
    }

    // Acceptance test 1: a document URI opens through ovt_file_open_fd, the recent list shows its display name, and
    // the URI reopens from the list once the Activity (and with it everything but the stored list) is gone.
    @Test
    fun documentOpensShowsInRecentListAndReopens() {
        val uri = document("seekable.y4m")
        TestLaunch.scenario().use { scenario ->
            scenario.onActivity { it.filePicker.open(uri, persist = true) }
            waitUntil("the document is open") { OvtSession.current?.displayName == "seekable.y4m" }
            scenario.onActivity { activity ->
                val top = activity.recentFiles.entries.first()
                assertEquals(uri, top.uri)
                assertEquals("seekable.y4m", top.displayName)
                assertEquals("the codec field (SPEC-ASSUMPTION(#723))", "y4m", top.codec)
            }
            // The handle is a live ovt_File: the core reports the document's size through it.
            assertEquals(File(documents, "seekable.y4m").length(), OvtNative.fileSize(onMain { OvtSession.current!!.handle }))
            // Close only once Qt has started; MainActivity.finish defers until then anyway (the Mini's crash).
            val activity = activityOf(scenario)
            waitUntil("Qt has started") { activity.qtStarted }
        } // finishes the Activity, which closes the session

        onMain { assertEquals(null, OvtSession.current) }
        // A new list reads the stored entries, as the next process does.
        val stored = onMain { RecentFiles(context).entries }
        assertEquals(listOf("seekable.y4m"), stored.map { it.displayName })
        TestLaunch.scenario().use { scenario ->
            scenario.onActivity { it.filePicker.reopen(stored.first()) }
            waitUntil("the recent entry is open again") { OvtSession.current?.displayName == "seekable.y4m" }
        }
    }

    // A recent entry whose document is gone is dropped from the list when reopening fails.
    @Test
    fun recentEntryOfAGoneDocumentIsRemoved() {
        val uri = document("gone.y4m")
        TestLaunch.scenario().use { scenario ->
            scenario.onActivity { it.filePicker.open(uri, persist = true) }
            waitUntil("the document is open") { OvtSession.current?.displayName == "gone.y4m" }
            onMain { OvtSession.close() }
            assertTrue(File(documents, "gone.y4m").delete())
            val activity = activityOf(scenario)
            onMain { activity.filePicker.reopen(activity.recentFiles.entries.first()) }
            waitUntil("the entry is removed") { activity.recentFiles.entries.isEmpty() }
        }
    }

    // Acceptance test 2: a provider that hands out a pipe raises GUI-AND-0001 with the copy action; after the copy,
    // the local file opens and is what the recent list keeps.
    @Test
    fun nonSeekableDocumentRaisesGuiAnd0001AndOpensAfterCopy() {
        val uri = document(TestDocumentsProvider.PIPE_PREFIX + "stream.y4m")
        TestLaunch.scenario().use { scenario ->
            val opensBefore = onMain { OvtSession.openCount }
            val activity = activityOf(scenario)
            onMain { activity.filePicker.open(uri, persist = true) }
            waitUntil("GUI-AND-0001 is shown") { activity.copyPrompt.dialog?.isShowing == true }
            val prompt = onMain { activity.copyPrompt.dialog }
            onMain {
                assertEquals("nothing was opened from the pipe", opensBefore, OvtSession.openCount)
                val copy = prompt!!.getButton(AlertDialog.BUTTON_POSITIVE)
                assertEquals(CopyPrompt.COPY_LABEL, copy.text.toString())
                copy.performClick()
            }
            waitUntil("the copy is open") { OvtSession.current?.displayName == "pipe-stream.y4m" }
            val copied = File(CopyToAppStorage.destinationDir(context), "pipe-stream.y4m")
            assertTrue("no copy in ${copied.parent}", copied.isFile)
            assertEquals(File(documents, "pipe-stream.y4m").length(), copied.length())
            scenario.onActivity { activity ->
                val top = activity.recentFiles.entries.first()
                assertEquals(Uri.fromFile(copied), top.uri)
                assertEquals("pipe-stream.y4m", top.displayName)
            }
        }
    }

    // Seekability comes from fstat on the descriptor; the pipe is closed unread and nothing reaches the core.
    @Test
    fun fstatDecidesSeekability() {
        val pipe = document(TestDocumentsProvider.PIPE_PREFIX + "probe.y4m")
        val result = FilePicker.openDocument(context.contentResolver, pipe)
        assertTrue("$result", result is FilePicker.OpenResult.NotSeekable)
        assertEquals("pipe-probe.y4m", (result as FilePicker.OpenResult.NotSeekable).displayName)

        val seekable = FilePicker.openDocument(context.contentResolver, document("plain.y4m"))
        assertTrue("$seekable", seekable is FilePicker.OpenResult.Opened)
        OvtNative.close((seekable as FilePicker.OpenResult.Opened).file.session)
    }

    // Copies never replace an existing file and keep only safe file names.
    @Test
    fun copyNamesAreSafeAndUnique() {
        val uri = document(TestDocumentsProvider.PIPE_PREFIX + "twice.y4m")
        val copier = CopyToAppStorage(context)
        val first = copier.copy(uri, "../twice.y4m")
        val second = copier.copy(uri, "../twice.y4m")
        assertEquals("_twice.y4m", first.name)
        assertEquals("_twice (1).y4m", second.name)
        assertEquals(CopyToAppStorage.destinationDir(context), first.parentFile)
        assertEquals("a_b_c", CopyToAppStorage.safeFileName("a/b\\c"))
        assertEquals("document", CopyToAppStorage.safeFileName("..."))
    }

    // A cancelled copy leaves nothing behind.
    @Test
    fun cancelledCopyLeavesNoFile() {
        val uri = document(TestDocumentsProvider.PIPE_PREFIX + "cancel.y4m")
        val result = runCatching { CopyToAppStorage(context).copy(uri, "cancel.y4m", cancelled = { true }) }
        assertTrue(result.exceptionOrNull() is CopyToAppStorage.CancelledException)
        assertEquals(emptyList<String>(), CopyToAppStorage.destinationDir(context).list()?.toList() ?: emptyList<String>())
    }

    // Persisted grants are capped by the platform (128/512): the oldest go first, recent-list documents last.
    @Test
    fun grantEvictionIsOldestFirstAndKeepsRecentsLongest() {
        assertEquals(128, PersistedGrants.limit(28))
        assertEquals(512, PersistedGrants.limit(30))
        val a = Uri.parse("content://p/a")
        val b = Uri.parse("content://p/b")
        val c = Uri.parse("content://p/c")
        val d = Uri.parse("content://p/d")
        val held = listOf(a to 3L, b to 1L, c to 2L)
        assertEquals(emptyList<Uri>(), PersistedGrants.evictionOrder(held, d, emptySet(), limit = 4))
        assertEquals(listOf(b), PersistedGrants.evictionOrder(held, d, emptySet(), limit = 3))
        assertEquals(listOf(c), PersistedGrants.evictionOrder(held, d, setOf(b), limit = 3))
        assertEquals(listOf(c, a), PersistedGrants.evictionOrder(held, d, setOf(b), limit = 2))
        assertEquals("already held", emptyList<Uri>(), PersistedGrants.evictionOrder(held, a, emptySet(), limit = 3))
    }

    // The recent list keeps 20 entries, newest first, and re-opening moves an entry to the top.
    @Test
    fun recentListOrderAndCapacity() {
        onMain {
            val list = RecentFiles(context)
            (0 until RecentFiles.CAPACITY + 3).forEach { list.add(Uri.parse("content://p/$it"), "f$it", "", now = it.toLong()) }
            assertEquals(RecentFiles.CAPACITY, list.entries.size)
            assertEquals("f22", list.entries.first().displayName)
            list.add(Uri.parse("content://p/10"), "f10", "h264", now = 100L)
            assertEquals("f10", list.entries.first().displayName)
            assertEquals(1, list.entries.count { it.displayName == "f10" })
            assertEquals("h264", RecentFiles(context).entries.first().codec)
        }
    }

    // Export: ACTION_CREATE_DOCUMENT with the type and suggested name, and the writer's bytes land in the document.
    @Test
    fun exportCreatesAndWritesTheDocument() {
        val request = ExportDocument.Request("clip.info.json", "application/json") { it.write("{\"a\":1}".toByteArray()) }
        val intent = ExportDocument.CreateDocument().createIntent(context, request)
        assertEquals(Intent.ACTION_CREATE_DOCUMENT, intent.action)
        assertEquals("application/json", intent.type)
        assertEquals("clip.info.json", intent.getStringExtra(Intent.EXTRA_TITLE))
        assertTrue(intent.hasCategory(Intent.CATEGORY_OPENABLE))

        // What the system picker returns: a new document of the chosen provider.
        val target =
            DocumentsContract.createDocument(
                context.contentResolver,
                DocumentsContract.buildDocumentUri(authority(), TestDocumentsProvider.ROOT_DOCUMENT_ID),
                "application/json",
                "clip.info.json",
            )!!
        assertTrue(ExportDocument.write(context.contentResolver, target, request.writer))
        assertEquals("{\"a\":1}", File(documents, "clip.info.json").readText())
        // A writer that throws fails the export instead of crashing the worker.
        assertFalse(ExportDocument.write(context.contentResolver, target) { error("boom") })

        assertTrue(ExportDocument.needsSdrNotice("image/png", hdrContent = true))
        assertFalse(ExportDocument.needsSdrNotice("image/png", hdrContent = false))
        assertFalse(ExportDocument.needsSdrNotice("application/json", hdrContent = true))
    }

    // WI-A.452c: ContentFds.openWriteFd hands the native export job a descriptor of the picked document, truncated;
    // what the job writes there is the desktop's ContainerTree JSON (the bytes: app test "a content:// URI is written
    // through its write descriptor", ExportActions).
    @Test
    fun writeDescriptorTruncatesAndWritesTheDocument() {
        val target =
            DocumentsContract.createDocument(
                context.contentResolver,
                DocumentsContract.buildDocumentUri(authority(), TestDocumentsProvider.ROOT_DOCUMENT_ID),
                "application/json",
                "container.json",
            )!!
        File(documents, "container.json").writeText("a much longer previous content of the picked document")
        ContentFds.init(context)
        val bytes = "{\"root\":1}".toByteArray()
        repeat(2) {
            val fd = ContentFds.openWriteFd(target.toString())
            assertTrue("a write descriptor", fd >= 0)
            ParcelFileDescriptor.adoptFd(fd).use { pfd ->
                ParcelFileDescriptor.AutoCloseOutputStream(pfd).use { it.write(bytes) }
            }
            assertEquals("{\"root\":1}", File(documents, "container.json").readText())
        }
        assertEquals(-1, ContentFds.openWriteFd("content://${authority()}/document/does-not-exist"))
    }

    // WI-A.452c AT1 through the real path: a clip opened from the test provider, File ▸ Export ▸ Container as JSON…
    // (MainActivity → the shell → ExportActions → ContentFds.openWriteFd over JNI), the picker answered with a provider
    // document, and the bytes the provider holds afterwards. The expected tree is the one `ovt probe` writes for the
    // same clip (cli/tests/golden/cases/probe_h264_mp4_json.stdout, its `result`): same ContainerTree, compared as
    // JSON values because the CLI's envelope is compact and the export is pretty-printed (the byte identity with the
    // desktop export is the by-hand record in docs/acceptance/wi/WI-A.452c.md).
    @Test
    fun containerJsonExportWritesTheTreeThroughTheWriteDescriptor() {
        val assets = instrumentation.context.assets
        File(documents, "h264.mp4").outputStream().use { out -> assets.open("h264.mp4").use { it.copyTo(out) } }
        val clip = DocumentsContract.buildDocumentUri(authority(), "h264.mp4")
        val target =
            DocumentsContract.createDocument(
                context.contentResolver,
                DocumentsContract.buildDocumentUri(authority(), TestDocumentsProvider.ROOT_DOCUMENT_ID),
                "application/json",
                "h264_container.json",
            )!!
        val exported = File(documents, "h264_container.json")
        val create = ActionMonitor(Intent.ACTION_CREATE_DOCUMENT, Intent().setData(target)).also { instrumentation.addMonitor(it) }
        try {
            TestLaunch.scenario().use { scenario ->
                val activity = activityOf(scenario)
                waitUntil("the shell is ready") { activity.shellProperty(MainActivity.SHELL_DOCUMENT_PROPERTY) != null }
                onMain { activity.filePicker.open(clip, persist = true) }
                // The file is indexed in the background and the export entry stays disabled until its session is ready:
                // export once then, and read the document after the export has reported that it finished.
                waitUntil("Container as JSON… is enabled", EXPORT_TIMEOUT_NS) {
                    activity.shellValue("containerJsonReady") == true
                }
                onMain { activity.onExportRequested("h264_container.json") }
                waitUntil("the export finished", EXPORT_TIMEOUT_NS) {
                    activity.shellProperty("exportResult")?.isNotEmpty() == true
                }
                val result = JSONObject(activity.shellProperty("exportResult")!!)
                assertTrue("the export failed: ${result.optString("message")}", result.getBoolean("ok"))
                assertTrue("the picker was answered", create.started > 0)
            }
        } finally {
            instrumentation.removeMonitor(create)
        }
        val tree = JSONObject(exported.readText())
        val golden = JSONObject(assets.open("probe_h264_mp4_json.stdout").bufferedReader().use { it.readText() })
        val expected = golden.getJSONObject("result")
        // `ovt probe` without a view flag writes format, root and diagnostics; the export also carries the tracks view
        // of the same ContainerTree (CI run 53036322794: "/tracks not in ovt probe", nothing else differed). Check that
        // it is there, then compare the rest.
        assertTrue("the export has tracks", tree.getJSONArray("tracks").length() > 0)
        tree.remove("tracks")
        val difference = firstDifference("", expected, tree)
        assertEquals("the exported tree differs from ovt probe's: $difference", null, difference)
    }

    /** The path of the first difference between two JSON values, or null when they are equal (numbers by value). */
    private fun firstDifference(
        path: String,
        expected: Any?,
        actual: Any?,
    ): String? =
        when {
            expected is JSONObject && actual is JSONObject -> {
                val keys = expected.keys().asSequence().toSet() + actual.keys().asSequence().toSet()
                keys.sorted().firstNotNullOfOrNull { key ->
                    when {
                        !actual.has(key) -> "$path/$key missing in the export"
                        !expected.has(key) -> "$path/$key not in ovt probe"
                        else -> firstDifference("$path/$key", expected.get(key), actual.get(key))
                    }
                }
            }
            expected is JSONArray && actual is JSONArray ->
                if (expected.length() != actual.length()) {
                    "$path has ${actual.length()} entries, ovt probe ${expected.length()}"
                } else {
                    (0 until expected.length()).firstNotNullOfOrNull { firstDifference("$path[$it]", expected.get(it), actual.get(it)) }
                }
            expected is Number && actual is Number ->
                if (expected.toDouble() == actual.toDouble()) null else "$path: export $actual, ovt probe $expected"
            expected == actual -> null
            else -> "$path: export $actual, ovt probe $expected"
        }

    // WI-A.452b acceptance tests 1-3: the bridge between the Kotlin flows and the QML shell. The QML side (the Welcome
    // row, File ▸ Open…, the export action raising the root signals) is tst_android_shell.qml; here the Activity's
    // half: an opened document and the recent list reach the root properties, and the signals' handlers run the
    // picker, the recent reopen and ACTION_CREATE_DOCUMENT. The system pickers are stopped by activity monitors.
    @Test
    fun shellGetsDocumentsAndRecentsAndRunsTheFlows() {
        val uri = document("bridged.y4m")
        val picker = ActionMonitor(Intent.ACTION_OPEN_DOCUMENT).also { instrumentation.addMonitor(it) }
        val create = ActionMonitor(Intent.ACTION_CREATE_DOCUMENT).also { instrumentation.addMonitor(it) }
        try {
            TestLaunch.scenario().use { scenario ->
                val activity = activityOf(scenario)
                waitUntil("the shell is ready") { activity.shellProperty(MainActivity.SHELL_DOCUMENT_PROPERTY) != null }
                onMain { activity.filePicker.open(uri, persist = true) }
                waitUntil("the shell has the document") {
                    activity.shellProperty(MainActivity.SHELL_DOCUMENT_PROPERTY)?.contains("bridged.y4m") == true
                }
                // #1255: the root's handler ran on the Qt thread (MainActivity writes through ShellBridge, not
                // QtQuickView.setProperty, which ran it on this UI thread and crashed QV4 on the Fold).
                waitUntil("the document handler ran on the Qt thread") {
                    activity.shellValue("documentOnGuiThread") == true
                }
                val doc = JSONObject(activity.shellProperty(MainActivity.SHELL_DOCUMENT_PROPERTY)!!)
                assertEquals(uri.toString(), doc.getString("uri"))
                assertEquals("bridged.y4m", doc.getString("name"))
                // AT1: the recent list the Welcome page shows.
                waitUntil("the shell has the recent list") {
                    activity.shellProperty(MainActivity.SHELL_RECENT_PROPERTY)?.contains("bridged.y4m") == true
                }
                val recent = JSONArray(activity.shellProperty(MainActivity.SHELL_RECENT_PROPERTY)!!)
                assertEquals(uri.toString(), recent.getJSONObject(0).getString("uri"))
                assertEquals("bridged.y4m", recent.getJSONObject(0).getString("name"))
                // AT1: a tapped recent row (recentOpenRequested) reopens the entry.
                onMain { OvtSession.close() }
                onMain { activity.onRecentOpenRequested(uri.toString()) }
                waitUntil("the recent entry is open again") { OvtSession.current?.displayName == "bridged.y4m" }
                // AT2: openRequested runs the document picker.
                onMain { activity.onOpenRequested() }
                waitUntil("the document picker was started") { picker.started > 0 }
                // AT3: exportRequested runs ACTION_CREATE_DOCUMENT for the container JSON (WI-A.452c).
                onMain { activity.onExportRequested() }
                waitUntil("the export picker was started") { create.started > 0 }
                assertNotNull(OvtSession.current)
                waitUntil("Qt has started") { activity.qtStarted }
            }
        } finally {
            instrumentation.removeMonitor(picker)
            instrumentation.removeMonitor(create)
        }
    }

    /**
     * Stops the start of any activity for [action] and counts it. An IntentFilter monitor does not match the pickers'
     * intents, which carry a MIME type (seen on the Fold, Android 17), so this one matches by action only.
     */
    private class ActionMonitor(
        private val action: String,
        private val answer: Intent? = null,
    ) : Instrumentation.ActivityMonitor() {
        @Volatile var started = 0

        // Cancelled, or, with an [answer], the picker's "document chosen" result.
        override fun onStartActivity(intent: Intent): Instrumentation.ActivityResult? {
            if (intent.action != action) return null
            started += 1
            return if (answer == null) {
                Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null)
            } else {
                Instrumentation.ActivityResult(Activity.RESULT_OK, answer)
            }
        }
    }

    private fun activityOf(scenario: ActivityScenario<MainActivity>): MainActivity {
        var activity: MainActivity? = null
        scenario.onActivity { activity = it }
        return activity!!
    }

    private fun authority(): String = TestDocumentsProvider.authority(context.packageName)

    /** A one-frame 16×16 4:2:0 Y4M stream in the test provider, as a document URI. */
    private fun document(name: String): Uri {
        val header = "YUV4MPEG2 W16 H16 F25:1 Ip A1:1 C420jpeg\nFRAME\n".toByteArray(Charsets.US_ASCII)
        File(documents, name).writeBytes(header + ByteArray(16 * 16 * 3 / 2))
        return DocumentsContract.buildDocumentUri(authority(), name)
    }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        timeoutNs: Long = TIMEOUT_NS,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + timeoutNs
        while (!onMain(condition)) {
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_NS = 10_000_000_000L
        const val POLL_MS = 50L
        const val EXPORT_TIMEOUT_NS = 90_000_000_000L
    }
}
