// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Android project of OVT Studio (chapter 13 §13.4.1; WI-0.050). The codec pack module `:codecpack` (WI-0.053) joins
// when OVT_ANDROID_CODEC_PACK is ON: `-Povt.codecPack=true` or the environment variable OVT_ANDROID_CODEC_PACK=ON.

pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "ovt-android"
include(":app")

val codecPackEnabled =
    providers.gradleProperty("ovt.codecPack").orNull == "true" ||
        providers.environmentVariable("OVT_ANDROID_CODEC_PACK").orNull.equals("ON", ignoreCase = true)
if (codecPackEnabled) {
    include(":codecpack")
}

// WI-0.053b: the test-only sibling package `:codecpackstub` (a standalone APK that stands in for the foss codec pack
// APK of §13.4.2); included only with -Povt.codecPackStub=true.
if (providers.gradleProperty("ovt.codecPackStub").orNull == "true") {
    include(":codecpackstub")
}

// #1624 part b: the H.264/H.265 codec pack for the owner's own devices (NOT FOR DISTRIBUTION; android/codecpackfoss).
if (providers.gradleProperty("ovt.codecPackFoss").orNull == "true") {
    include(":codecpackfoss")
}
