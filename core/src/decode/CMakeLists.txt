# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The `decode` module of libovt-core (chapter 0 §0.3, chapter 07 §7.6.3): the playback host behind ovt/decode.h
# (WI-2.171c) and libovt-core's builtin copy of the ffmpeg plugin's playback decoder table, compiled from the plugin's
# own sources (plugins/ovt-plugin-ffmpeg/playback_sources.cmake, hardware path included) against the core FFmpeg
# flavour (tp::ffmpeg_core, linked by the demux module) as the hidden ovt_playback_decoder_v1_builtin (§7.6.3 "Where
# the decoders live"). The plugin flavour is never linked here. WI-4.106: the decoded picture hashes of H.265 D.3.19
# (picture_hash.cpp), shared with WI-4.543 and WI-4.109. WI-2.488b: ovt_picture_export_plane() of ovt/decode.h
# (picture_export.cpp), the PGM / one-frame Y4M writer over the io module's Y4M builder. WI-1.132: the raw path of
# §7.6.3 step 0 (raw_decoder.cpp), y4m / raw YUV pictures from the container module's raw_frames reader.

include("${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/playback_sources.cmake")
target_sources(ovt_core_objects PRIVATE picture_export.cpp picture_hash.cpp playback_host.cpp raw_decoder.cpp
                                        unsupported_tools.cpp ${OVT_FFMPEG_PLAYBACK_SOURCES})
set_source_files_properties(
  ${OVT_FFMPEG_PLAYBACK_SOURCES} TARGET_DIRECTORY ovt_core_objects
  PROPERTIES COMPILE_DEFINITIONS "OVT_PLAYBACK_BUILTIN=1;${OVT_FFMPEG_PLAYBACK_DEFINITIONS}"
             INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/plugins/ovt-plugin-ffmpeg/src")
