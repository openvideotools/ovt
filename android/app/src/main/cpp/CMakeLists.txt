# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# JNI glue of the Android app (chapter 13 §13.4.4; WI-0.050): libovt_jni.so, loaded by OvtNative.kt and registered
# with RegisterNatives. Built inside the repository's own CMake project, from app/CMakeLists.txt when ANDROID, because
# the Qt Gradle plugin configures the repository root (SPEC-ASSUMPTION(#355): §13.4.1 describes this file
# as a top-level project that adds the repository as a subdirectory, which the root's CMAKE_SOURCE_DIR uses forbid).
# app/CMakeLists.txt also lists the library in QT_ANDROID_EXTRA_LIBS so that androiddeployqt packages it.

add_library(ovt_jni SHARED ovt_jni.cpp hdr_surface.cpp hdr_pattern.cpp hdr_frame.cpp embedded_upload_timing.cpp)
# The C API only (ovt/version.h); the NDK's liblog (__android_log_print), libandroid (ANativeWindow_fromSurface),
# libnativewindow (ANativeWindow_release), EGL and GLESv3 for the debug-only WI-A.411 upload timing hook on a context of
# its own (embedded_upload_timing.cpp). hdr_pattern.cpp and hdr_frame.cpp (the WI-0.052 pattern, a debug Picture
# source of PictureHost since WI-A.454) are also built on the host by android/app/src/test/cpp for their unit tests.
# ovt_schemas (build tree only): ovt_model_generated.h, which ovt_jni_analysis_probe reads FrameAnalysis with.
target_link_libraries(ovt_jni PRIVATE ovt::core "$<BUILD_INTERFACE:ovt_schemas>" ovt::flags log android nativewindow
                                      EGL GLESv3)
ovt_set_license(ovt_jni "GPL-3.0-or-later")
# libovt-render's Android test switches and HDR-disabled state (internal headers, render/src/platform), and the
# VideoSurface of the upload timing hook. PictureHost (libovt_studio) is the sibling window's only producer (WI-A.454).
if(TARGET ovt::render)
  target_link_libraries(ovt_jni PRIVATE ovt::render)
  target_include_directories(ovt_jni PRIVATE "${PROJECT_SOURCE_DIR}/render/src")
  target_compile_definitions(ovt_jni PRIVATE OVT_HDR_SURFACE_NATIVE=1)
else()
  target_compile_definitions(ovt_jni PRIVATE OVT_HDR_SURFACE_NATIVE=0)
endif()

# #1624: the bundled AV1 analysis plugin (chapter 13 §13.4.6 item 1a). Nothing links a plugin (the registry
# dlopens it from the nativeLibraryDir that PluginStore.kt passes to ovt_plugins_add_search_path), so androiddeployqt
# would leave it out: list it like the JNI library and build it before the AAR. plugins/ is configured before app/
# (root CMakeLists.txt), so the target exists here when OVT_BUILD_PLUGIN_AOM is on (android/app/build.gradle.kts).
# The FFmpeg and libde265 analysis plugins never go here: they are codec-pack only (§13.4.6 item 3).
#
# libaom's licence and patent texts travel with it (BSD-2-Clause and the x86inc ISC text require the notice in a binary
# distribution's documentation; the AOM PATENTS file stays with the code): the LICENSE_FILES that
# third_party/libaom.cmake declares are copied to ${CMAKE_BINARY_DIR}/android_assets/licenses/libaom/, which
# android/app/build.gradle.kts adds to the app's assets (assets/licenses/libaom/ in the APK). Relative names are in the
# pinned archive, absolute ones in this repository (as cmake/OvtNotices.cmake stages them). The full notices file is
# THIRD_PARTY_NOTICES.md (#1628, below); the About screen that shows it is WI-0.056.
if(TARGET ovt_plugin_aom)
  set_property(TARGET ovt_studio APPEND PROPERTY QT_ANDROID_EXTRA_LIBS "$<TARGET_FILE:ovt_plugin_aom>")
  add_dependencies(ovt_studio ovt_plugin_aom)

  get_property(_ovt_aom_licence_files GLOBAL PROPERTY OVT_TP_LICENSE_FILES_tp_libaom)
  if(NOT TARGET tp_libaom OR NOT _ovt_aom_licence_files)
    message(FATAL_ERROR "android/app/src/main/cpp: ovt_plugin_aom without the libaom licence files of "
                        "third_party/libaom.cmake; the APK must not carry libaom without them (#1624).")
  endif()
  externalproject_get_property(tp_libaom SOURCE_DIR)
  set(_ovt_aom_licence_dir "${CMAKE_BINARY_DIR}/android_assets/licenses/libaom")
  set(_ovt_aom_licence_copy "")
  foreach(_f IN LISTS _ovt_aom_licence_files)
    if(IS_ABSOLUTE "${_f}")
      set(_src "${_f}")
    else()
      set(_src "${SOURCE_DIR}/${_f}")
    endif()
    get_filename_component(_name "${_f}" NAME)
    list(APPEND _ovt_aom_licence_copy COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_src}"
         "${_ovt_aom_licence_dir}/${_name}")
  endforeach()
  add_custom_target(
    ovt_android_aom_notices COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ovt_aom_licence_dir}"
                                    ${_ovt_aom_licence_copy}
    COMMENT "Copying libaom's licence and patent texts into the Android assets" VERBATIM)
  add_dependencies(ovt_android_aom_notices tp_libaom)
  add_dependencies(ovt_studio ovt_android_aom_notices)
  unset(_ovt_aom_licence_files)
  unset(_ovt_aom_licence_dir)
  unset(_ovt_aom_licence_copy)
  unset(_src)
  unset(_name)
endif()
# #1628: the third-party notices of the native libraries in the APK. ovt_notices (cmake/OvtNotices.cmake, WI-0.603)
# runs the licence gate over this build's license_manifest.json and writes THIRD_PARTY_NOTICES.md, with every licence
# text, into android/app/src/main/assets/licenses/ (git-ignored), which Gradle packages as assets/licenses/. It fails
# the build with E-NOTICE-MISSING when a linked component has no text. The Java and Kotlin libraries are listed by the
# Gradle build (ovtJvmNotices in android/app/build.gradle.kts). ovt_notices is defined after app/ (root
# CMakeLists.txt); add_dependencies resolves it at generate time.
add_dependencies(ovt_studio ovt_notices)
# libavcodec_ovt.so carries dav1d inside it (FFmpeg's --enable-libdav1d against the static tp::dav1d), but the
# shared FFmpeg core target names only its own libraries, so the licence manifest would not list dav1d and the APK
# would ship it without its BSD-2-Clause notice (#1628: ThirdPartyNoticesTest found no dav1d row). Naming tp::dav1d on
# ovt_studio records it; the archive adds no code, because nothing in ovt_studio refers to its symbols.
if(TARGET tp::dav1d)
  target_link_libraries(ovt_studio PRIVATE tp::dav1d)
endif()
# The NDK's C++ runtime (#1645): ANDROID_STL=c++_shared puts libc++_shared.so in the APK, but the licence manifest skips
# the C++ runtime as a system library (cmake/OvtLicenseTags.cmake), which on Android it is not. Naming c++_shared
# (already on every link line) records it as Apache-2.0 WITH LLVM-exception, with LLVM's libcxx/LICENSE.TXT (as
# third_party/system-licenses/libcxx/; tools/gen_notices.py maps c++_shared to libcxx).
if(ANDROID_STL STREQUAL "c++_shared")
  target_link_libraries(ovt_studio PRIVATE c++_shared)
  ovt_set_dependency_license(c++_shared SOURCE system SPDX "Apache-2.0 WITH LLVM-exception" LINKAGE shared)
endif()

# #1624 part b: the H.264/H.265 codec pack for the owner's own devices (-Povt.codecPackFoss=true; NOT FOR
# DISTRIBUTION, see android/app/build.gradle.kts). The FFmpeg and libde265 analysis plugins are built with the app
# but never listed in QT_ANDROID_EXTRA_LIBS: they are copied to ${OVT_ANDROID_CODEC_PACK_DIR}/jniLibs/<abi>/, which
# android/codecpackfoss packages into the sibling APK <applicationId>.codecpack, with the notices of this build (the
# patent notice included, OVT_NOTICES_PATENT) under assets/licenses/. Each ABI build copies its own libraries.
if(OVT_ANDROID_CODEC_PACK_DIR)
  set(_ovt_pack_plugins ovt_plugin_ffmpeg ovt_plugin_ffmpeg_hevc ovt_plugin_de265)
  set(_ovt_pack_libs "${OVT_ANDROID_CODEC_PACK_DIR}/jniLibs/${ANDROID_ABI}")
  set(_ovt_pack_copy "")
  foreach(_p IN LISTS _ovt_pack_plugins)
    if(NOT TARGET ${_p})
      message(FATAL_ERROR "android/app/src/main/cpp: OVT_ANDROID_CODEC_PACK_DIR is set but ${_p} is not built "
                          "(OVT_BUILD_PLUGIN_FFMPEG and OVT_BUILD_PLUGIN_DE265 must be ON; #1624).")
    endif()
    list(APPEND _ovt_pack_copy COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${_p}>"
         "${_ovt_pack_libs}/")
  endforeach()
  set(_ovt_pack_assets "${OVT_ANDROID_CODEC_PACK_DIR}/assets/licenses")
  set(_ovt_app_licences "${CMAKE_SOURCE_DIR}/android/app/src/main/assets/licenses")
  add_custom_target(
    ovt_android_codec_pack
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ovt_pack_libs}" "${_ovt_pack_assets}" ${_ovt_pack_copy}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_ovt_app_licences}/THIRD_PARTY_NOTICES.md"
            "${_ovt_app_licences}/PATENT_NOTICE.md" "${_ovt_pack_assets}/"
    COMMENT "Copying the codec pack plugins and notices (${ANDROID_ABI}; not for distribution, #1624)"
    VERBATIM)
  add_dependencies(ovt_android_codec_pack ${_ovt_pack_plugins} ovt_notices)
  add_dependencies(ovt_studio ovt_android_codec_pack)
  unset(_ovt_pack_plugins)
  unset(_ovt_pack_libs)
  unset(_ovt_pack_copy)
  unset(_ovt_pack_assets)
  unset(_ovt_app_licences)
  unset(_p)
endif()
