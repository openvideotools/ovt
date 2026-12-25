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
 * libraries' THIRD_PARTY_NOTICES_JVM.md from the Gradle task ovtJvmNotices (the jk1 report through the licence gate
 * and tools/gen_notices.py --gradle). Showing them in the app is the About view's work, not this test's. Run with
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
