// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// TEST-ONLY sibling package for the acceptance tests of WI-0.053 (chapter 13 §13.4.6 item (b)): a standalone APK with
// no code that carries libovt_plugin_stub.so, standing in for the `foss` codec pack APK (§13.4.2) until the real one
// exists. Included only with -Povt.codecPackStub=true (settings.gradle.kts) and never in a release.
//
//   ./gradlew -Povt.codecPackStub=true :codecpackstub:assembleDebug       same signing key as the app's debug build
//   ./gradlew -Povt.codecPackStub=true :codecpackstub:assembleOtherkey    a different key (generated, see below)
//
// The package name is org.openvideotools.studio.debug.codecpack, the one the debug build of the app looks for. The
// "other" key is generated into this module's build directory by keytool with the public password `android`: it
// protects nothing, exists only so the signature check has a certificate that differs from the app's, and is never
// committed.

plugins {
    alias(libs.plugins.android.application)
}

val otherKeystore = layout.buildDirectory.file("otherkey/otherkey.jks")

val generateOtherKeystore by tasks.registering {
    val store = otherKeystore
    outputs.file(store)
    doLast {
        val file = store.get().asFile
        file.parentFile.mkdirs()
        file.delete()
        val keytool = File(System.getProperty("java.home"), "bin/keytool").path
        val process =
            ProcessBuilder(
                keytool,
                "-genkeypair",
                "-keystore",
                file.path,
                "-storepass",
                "android",
                "-keypass",
                "android",
                "-alias",
                "otherkey",
                "-keyalg",
                "RSA",
                "-keysize",
                "2048",
                "-validity",
                "10000",
                "-dname",
                "CN=OVT test other key",
            ).redirectErrorStream(true).start()
        val output = process.inputStream.bufferedReader().readText()
        if (process.waitFor() != 0) throw GradleException("keytool failed: $output")
    }
}

android {
    namespace = "org.openvideotools.studio.codecpackstub"
    compileSdk =
        libs.versions.compileSdk
            .get()
            .toInt()
    ndkVersion = libs.versions.ndk.get()

    defaultConfig {
        applicationId = "org.openvideotools.studio.debug.codecpack"
        minSdk =
            libs.versions.minSdk
                .get()
                .toInt()
        targetSdk =
            libs.versions.compileSdk
                .get()
                .toInt()
        versionCode = 1
        versionName = "0.0.0-test"
        val abis =
            (
                providers
                    .gradleProperty(
                        "ovt.abis",
                    ).orNull ?: "arm64-v8a;x86_64"
            ).split(';').map { it.trim() }.filter { it.isNotEmpty() }
        ndk { abiFilters += abis }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=c++_shared", "-DANDROID_PLATFORM=android-28")
            }
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../codecpack/src/main/cpp/CMakeLists.txt")
            version = libs.versions.cmake.get()
        }
    }

    signingConfigs {
        create("otherkey") {
            storeFile = otherKeystore.get().asFile
            storePassword = "android"
            keyAlias = "otherkey"
            keyPassword = "android"
        }
    }

    buildTypes {
        create("otherkey") {
            initWith(getByName("debug"))
            signingConfig = signingConfigs.getByName("otherkey")
            matchingFallbacks += "debug"
        }
    }

    packaging {
        jniLibs {
            // Extracted at install, so the library is in nativeLibraryDir like the app's own plugins (§13.4.6).
            useLegacyPackaging = true
        }
    }
}

// Signing validation reads the keystore, so generate it first.
tasks.configureEach {
    if (name.startsWith("validateSigning") && name.contains("Otherkey")) dependsOn(generateOtherKeystore)
}

// Test-only: refuse a release build.
gradle.taskGraph.whenReady {
    if (allTasks.any {
            it.project == project &&
                it.name.contains("Release") &&
                (it.name.startsWith("assemble") || it.name.startsWith("bundle"))
        }
    ) {
        throw GradleException(":codecpackstub is test-only and must not be built as a release")
    }
}
