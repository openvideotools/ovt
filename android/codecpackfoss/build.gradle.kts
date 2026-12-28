// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1624 part b: the H.264/H.265 codec pack for the owner's own devices. NOT FOR DISTRIBUTION: H.264 and H.265 are
// patent-pool codecs, and the owner OK'd it only for the owner's devices (no store, no GitHub or F-Droid release,
// no public CI artefact). Included only with -Povt.codecPackFoss=true (settings.gradle.kts), debug only.
//
//   ./gradlew -Povt.codecPackFoss=true :app:assembleFossDebug :codecpackfoss:assembleDebug
//
// One run on one machine builds both, so both carry that machine's debug signing key and the app's PluginStore finds
// SIGNATURE_MATCH (§13.4.6 item b; otherwise ANA-PLG-0003 and no plugins). Install the app first, then this APK
// (android/README.md): by opening the two files in Files on the device, or with adb install.
//
// The package is the app's debug id + ".codecpack" (org.openvideotools.studio.debug.codecpack by default), the name the
// debug app looks for. The native libraries are those android/app/src/main/cpp/CMakeLists.txt copies out of the
// app's Qt build (libovt_plugin_ffmpeg.so, libovt_plugin_ffmpeg_hevc.so, libovt_plugin_de265.so per ABI) with the
// notices of that build, the patent notice included.

plugins {
    alias(libs.plugins.android.application)
}

val appProject = project(":app")
val packDir = appProject.layout.buildDirectory.dir("generated/ovt/codecpackfoss")
val applicationIdBase =
    (providers.gradleProperty("ovt.applicationId").orNull ?: "org.openvideotools.studio").trim()
val abis =
    (providers.gradleProperty("ovt.abis").orNull ?: "arm64-v8a;x86_64")
        .split(';')
        .map { it.trim() }
        .filter { it.isNotEmpty() }

android {
    namespace = "org.openvideotools.studio.codecpackfoss"
    compileSdk =
        libs.versions.compileSdk
            .get()
            .toInt()

    defaultConfig {
        applicationId = "$applicationIdBase.debug.codecpack"
        minSdk =
            libs.versions.minSdk
                .get()
                .toInt()
        targetSdk =
            libs.versions.compileSdk
                .get()
                .toInt()
        versionCode = 1
        versionName = "0.0.0-private"
        ndk { abiFilters += abis }
    }

    sourceSets {
        getByName("main") {
            jniLibs.srcDir(packDir.map { it.dir("jniLibs") })
            assets.srcDir(packDir.map { it.dir("assets") })
        }
    }

    packaging {
        jniLibs {
            // Extracted at install, so the plugins are in this package's nativeLibraryDir (§13.4.6).
            useLegacyPackaging = true
            keepDebugSymbols += "**/libovt_plugin_*.so"
        }
    }
}

// The plugins and notices come out of the app's native build.
tasks.named("preBuild") { dependsOn(":app:QtBuildTask") }

// Every plugin of every ABI, and the notices, must be there: a pack without them would install and load nothing.
val checkCodecPackInputs by tasks.registering {
    val dir = packDir
    val wanted = abis
    // No inputs or outputs: it runs on every build, and it is cheap.
    doLast {
        val root = dir.get().asFile
        val missing =
            wanted.flatMap { abi ->
                listOf("libovt_plugin_ffmpeg.so", "libovt_plugin_ffmpeg_hevc.so", "libovt_plugin_de265.so")
                    .map { "jniLibs/$abi/$it" }
            } + listOf("assets/licenses/THIRD_PARTY_NOTICES.md", "assets/licenses/PATENT_NOTICE.md")
        val absent = missing.filterNot { root.resolve(it).isFile }
        if (absent.isNotEmpty()) throw GradleException("codec pack: missing ${absent.joinToString()} under $root")
    }
}
tasks.matching { it.name.startsWith("merge") && it.name.contains("JniLibFolders") }.configureEach {
    dependsOn(checkCodecPackInputs)
}

// NOT FOR DISTRIBUTION (#1624): no release build of this module, ever. No release variant exists (review M1), and
// any task of this module whose name says Release fails the build.
androidComponents {
    beforeVariants(selector().withBuildType("release")) { variant -> variant.enable = false }
}
gradle.taskGraph.whenReady {
    if (allTasks.any { it.project == project && it.name.contains("Release") }) {
        throw GradleException(":codecpackfoss carries the H.264/H.265 plugins and is NOT FOR DISTRIBUTION (#1624)")
    }
}
