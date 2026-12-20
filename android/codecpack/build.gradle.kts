// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The codec pack (chapter 13 §13.4.2 and §13.4.6; WI-0.053): an on-demand Play Feature Delivery module that will carry
// libovt_plugin_ffmpeg.so and libovt_plugin_de265.so. This is the skeleton: no real codec library is built here.
// The only native code is the TEST-ONLY stub plugin libovt_plugin_stub.so, built when -Povt.codecPackStub=true is
// given (the emulator tests do), never in a release build: the guard at the end fails the build if both meet.
// The module exists only when settings.gradle.kts included it (OVT_ANDROID_CODEC_PACK=ON).

plugins {
    alias(libs.plugins.android.dynamic.feature)
}

val stubPlugin = providers.gradleProperty("ovt.codecPackStub").orNull == "true"

android {
    namespace = "org.openvideotools.studio.codecpack"
    compileSdk =
        libs.versions.compileSdk
            .get()
            .toInt()

    defaultConfig {
        minSdk =
            libs.versions.minSdk
                .get()
                .toInt()
        if (stubPlugin) {
            externalNativeBuild {
                cmake {
                    arguments += listOf("-DANDROID_STL=c++_shared", "-DANDROID_PLATFORM=android-28")
                }
            }
            ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        }
    }

    // Same flavours as :app (a dynamic feature must match the base module's product flavours).
    flavorDimensions += "distribution"
    productFlavors {
        create("foss") { dimension = "distribution" }
        create("play") { dimension = "distribution" }
    }

    if (stubPlugin) {
        ndkVersion = libs.versions.ndk.get()
        externalNativeBuild {
            cmake {
                path = file("src/main/cpp/CMakeLists.txt")
                version = libs.versions.cmake.get()
            }
        }
    }

    packaging {
        jniLibs {
            // Extracted at install like the app's own libraries (§13.4.6 item 1), so nativeLibraryDir holds them.
            useLegacyPackaging = true
        }
    }
}

dependencies {
    implementation(project(":app"))
}

// The stub is for tests only (§16.4 WI-0.053: "not shipped").
gradle.taskGraph.whenReady {
    val shipping =
        allTasks.any { task ->
            task.project == project && task.name.contains("Release") && (task.name.startsWith("assemble") || task.name.startsWith("bundle"))
        }
    if (stubPlugin && shipping) {
        throw GradleException("-Povt.codecPackStub=true builds the test-only stub plugin; it must not go into a release build")
    }
}
