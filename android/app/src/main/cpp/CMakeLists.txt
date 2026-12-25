# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# JNI glue of the Android app (chapter 13 §13.4.4; WI-0.050): libovt_jni.so, loaded by OvtNative.kt and registered
# with RegisterNatives. Built inside the repository's own CMake project, from app/CMakeLists.txt when ANDROID, because
# the Qt Gradle plugin configures the repository root (SPEC-ASSUMPTION(#355): §13.4.1 describes this file
# as a top-level project that adds the repository as a subdirectory, which the root's CMAKE_SOURCE_DIR uses forbid).
# app/CMakeLists.txt also lists the library in QT_ANDROID_EXTRA_LIBS so that androiddeployqt packages it.

add_library(ovt_jni SHARED ovt_jni.cpp hdr_surface.cpp hdr_pattern.cpp)
# The C API only (ovt/version.h); the NDK's liblog (__android_log_print), libandroid (ANativeWindow_fromSurface),
# libnativewindow (ANativeWindow_setBuffersDataSpace, API 28), EGL and GLESv3
# for HdrSurfaceView's PQ test pattern (WI-0.052). hdr_pattern.cpp is also built on the host by
# android/app/src/test/cpp for its unit test.
# ovt_schemas (build tree only): ovt_model_generated.h, which ovt_jni_analysis_probe reads FrameAnalysis with.
target_link_libraries(ovt_jni PRIVATE ovt::core "$<BUILD_INTERFACE:ovt_schemas>" ovt::flags log android nativewindow
                                      EGL GLESv3)
ovt_set_license(ovt_jni "GPL-3.0-or-later")

# #1624: the bundled AV1 analysis plugin (chapter 13 §13.4.6 item 1a). Nothing links a plugin (the registry
# dlopens it from the nativeLibraryDir that PluginStore.kt passes to ovt_plugins_add_search_path), so androiddeployqt
# would leave it out: list it like the JNI library and build it before the AAR. plugins/ is configured before app/
# (root CMakeLists.txt), so the target exists here when OVT_BUILD_PLUGIN_AOM is on (android/app/build.gradle.kts).
# The FFmpeg and libde265 analysis plugins never go here: they are codec-pack only (§13.4.6 item 3).
if(TARGET ovt_plugin_aom)
  set_property(TARGET ovt_studio APPEND PROPERTY QT_ANDROID_EXTRA_LIBS "$<TARGET_FILE:ovt_plugin_aom>")
  add_dependencies(ovt_studio ovt_plugin_aom)
endif()
