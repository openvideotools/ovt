# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `demux` module of libovt-core (chapter 0 §0.3, chapter 08 §8.7): the libavformat Demuxer over a custom
# AVIOContext (WI-1.230) the unit splitter (WI-1.231, unit_split.h) and track matching (WI-1.232). Sources go into ovt_core_objects, which
# ovt_core absorbs.

target_sources(ovt_core_objects PRIVATE demuxer.cpp avio_adapter.cpp match_tracks.cpp unit_split.cpp codec_private.cpp)
# The core FFmpeg flavour (chapter 13 §13.3.3; the shared libav*_ovt libraries, or the system FFmpeg with
# OVT_SYSTEM_FFMPEG=ON). PUBLIC because demux/demuxer.h includes libavformat headers, so the module tests and
# fuzz targets that link the objects need them too; inside BUILD_INTERFACE so it never reaches an export set
# (core-objects rule 1, #62). The plugin flavour (tp::ffmpeg_plugin) must never be linked next to it.
# ovt_schemas orders the build after flatc and puts ovt_model_generated.h (fb::DiagnosticT) on the include path.
target_link_libraries(ovt_core_objects PUBLIC "$<BUILD_INTERFACE:tp::ffmpeg_core>" PRIVATE ovt_schemas)
# libavcodec_ovt carries dav1d inside it (FFmpeg's --enable-libdav1d against the static tp::dav1d), but the shared core
# flavour names only FFmpeg's own libraries, so the licence manifest would not list dav1d unless a test target happened to
# link it, and a build without tests would ship dav1d without its BSD-2-Clause notice (the Android APK had this gap, #1628).
# Naming tp::dav1d here records it; the archive adds no code, because nothing in the core refers to its symbols.
if(TARGET tp::dav1d)
  target_link_libraries(ovt_core_objects PUBLIC "$<BUILD_INTERFACE:tp::dav1d>")
endif()
