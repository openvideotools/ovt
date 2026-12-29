// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

/**
 * #1628 (§15.6, WI-0.603): the APK carries the third-party notices, as assets under licenses/. The native libraries'
 * THIRD_PARTY_NOTICES.md comes from the CMake target ovt_notices, which the Android build runs; the Java and Kotlin
 * libraries' THIRD_PARTY_NOTICES_JVM.md from the Gradle task ovt<Variant>JvmNotices (the variant's runtime classpath,
 * the jk1 report through the licence gate, tools/gen_notices.py --gradle). Showing them in the app is the About view's work, not this test's. Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest`.
 */
@RunWith(AndroidJUnit4::class)
class ThirdPartyNoticesTest {
    private val assets = InstrumentationRegistry.getInstrumentation().targetContext.assets

    private fun asset(name: String): String {
        val listed = assets.list("licenses").orEmpty().toSet()
        assertTrue("licenses/$name is not in the APK (assets/licenses holds $listed)", name in listed)
        return assets.open("licenses/$name").bufferedReader().use { it.readText() }
    }

    @Test
    fun nativeNoticesAreInTheAppAssets() {
        val text = asset("THIRD_PARTY_NOTICES.md")
        assertTrue(text.lineSequence().first(), text.startsWith("# Third-party notices for Open Video Tools "))
        assertTrue("no (android) heading", text.lineSequence().first().endsWith("(android)"))
        assertTrue("no required statements", "## Required statements" in text)
        assertTrue("no licence texts", "## Licence texts" in text)
        // The components the APK is known to carry, by their summary rows, so an empty manifest cannot pass.
        val rows =
            text
                .lineSequence()
                .filter { it.startsWith("| ") }
                .map {
                    it
                        .removePrefix("| ")
                        .substringBefore(" |")
                        .trim()
                        .lowercase()
                }.toList()
        // A row keeps the manifest's spelling of the component (Qt6::Core, tp::ffmpeg_core_avcodec, tp::aom, ...).
        val known: Map<String, (String) -> Boolean> =
            mapOf(
                "ffmpeg" to { r -> "ffmpeg" in r },
                "libaom" to { r -> r == "libaom" || r.endsWith("::aom") || "::aom_" in r },
                "dav1d" to { r -> "dav1d" in r },
                "qt" to { r -> r == "qt" || Regex("^(qt6?|wrap[a-z0-9]*)::").containsMatchIn(r) },
                // The NDK's C++ runtime, libc++_shared.so (#1645).
                "libcxx" to { r -> r == "c++_shared" || r == "libcxx" },
            )
        for ((component, matches) in known) {
            assertTrue("no $component row in THIRD_PARTY_NOTICES.md (rows: $rows)", rows.any(matches))
        }
        assertTrue("no FFmpeg LGPL statement", "uses libraries from the FFmpeg project under the LGPLv2.1" in text)
    }

    @Test
    fun jvmNoticesAreInTheAppAssets() {
        val text = asset("THIRD_PARTY_NOTICES_JVM.md")
        assertTrue(text.lineSequence().first(), text.lineSequence().first().endsWith("(android, Java and Kotlin)"))
        // Every AndroidX and Kotlin library is Apache-2.0 (tools/license_policy.toml [gradle_license_names]).
        assertTrue("no Apache-2.0 text", "### Apache-2.0" in text && "Version 2.0, January 2004" in text)
        assertTrue("no kotlin-stdlib row", "kotlin-stdlib" in text)
        // Apache-2.0 §4(d): the NOTICE files of the jars and AARs, or the line saying there are none.
        assertTrue("no NOTICE files section", "## NOTICE files" in text)
    }
}
