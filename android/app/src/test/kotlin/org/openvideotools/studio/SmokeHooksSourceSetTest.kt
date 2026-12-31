// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * WI-1.577b acceptance test 3 (#2053): the smoke test's read-outs are absent from a release build, not only
 * unreachable. The Gradle tasks ovtCheck<Variant>DebugOnlyAssets (assemble<Variant>, bundle<Variant>) check the built
 * packages. This test checks the sources. The read-outs are in one QML file of the debug source set
 * (android/app/src/debug/assets/ovt/TestHooks.qml); nothing in the sources every variant builds (app/qml, app/src,
 * android/app/src/main) may name them. The unit tests run in the module directory, android/app.
 */
class SmokeHooksSourceSetTest {
    private val module = File(".").canonicalFile
    private val repository = module.parentFile!!.parentFile!!
    private val readOuts = listOf("containerBoxes", "hexHighlight", "selectFirstSps", "spsNode", "spsUnit")

    @Test
    fun theReadOutsAreInTheDebugSourceSetOnly() {
        val hooks = File(module, "src/debug/assets/ovt/TestHooks.qml")
        assertTrue("the hooks file is missing: $hooks", hooks.isFile)
        val text = hooks.readText()
        readOuts.forEach { assertTrue("$it is not in TestHooks.qml", it in text) }
        assertFalse("a copy of the hooks file in the main source set", File(module, "src/main/assets/ovt/TestHooks.qml").exists())
    }

    @Test
    fun noSourceOfAReleaseBuildNamesTheReadOuts() {
        val roots = listOf(File(repository, "app/qml"), File(repository, "app/src"), File(module, "src/main"))
        val offenders =
            roots
                .flatMap { root -> root.walkTopDown().filter { it.isFile && it.extension in SOURCES }.toList() }
                .flatMap { file ->
                    val text = file.readText()
                    readOuts.filter { it in text }.map { "${file.relativeTo(repository)}: $it" }
                }
        assertTrue("read-outs of the debug hooks in a release source: $offenders", offenders.isEmpty())
    }

    private companion object {
        val SOURCES = setOf("qml", "kt", "java", "cpp", "h", "js", "json")
    }
}
