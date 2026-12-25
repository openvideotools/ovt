# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The playback decoder sources (WI-2.171, chapter 7 §7.6.3; the colour table of WI-2.172), compiled twice: into ovt_plugin_ffmpeg (this directory's
# CMakeLists.txt) and into libovt-core's builtin copy (core/src/decode/CMakeLists.txt). Both include this file and get
# OVT_FFMPEG_PLAYBACK_SOURCES (absolute paths) and OVT_FFMPEG_PLAYBACK_DEFINITIONS. The hardware path of the platform
# (WI-2.171d) comes along when OVT_ENABLE_HW_DECODE is on: VideoToolbox on macOS, MediaCodec on Android, VA-API on
# Linux; OVT_PLAYBACK_HAVE_HW tells playback.cpp that hw_paths() is defined elsewhere.
set(_ovt_playback_dir "${CMAKE_CURRENT_LIST_DIR}/src")
set(OVT_FFMPEG_PLAYBACK_SOURCES "${_ovt_playback_dir}/playback.cpp" "${_ovt_playback_dir}/color_description.cpp")
set(OVT_FFMPEG_PLAYBACK_DEFINITIONS "")
if(OVT_ENABLE_HW_DECODE)
  if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "Android")
    list(APPEND OVT_FFMPEG_PLAYBACK_SOURCES "${_ovt_playback_dir}/hwaccel_mediacodec.cpp")
  elseif(APPLE)
    list(APPEND OVT_FFMPEG_PLAYBACK_SOURCES "${_ovt_playback_dir}/hwaccel_videotoolbox.cpp")
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND OVT_FFMPEG_PLAYBACK_SOURCES "${_ovt_playback_dir}/hwaccel_vaapi.cpp")
  endif()
  list(LENGTH OVT_FFMPEG_PLAYBACK_SOURCES _ovt_playback_n)
  if(_ovt_playback_n GREATER 1)
    list(APPEND OVT_FFMPEG_PLAYBACK_DEFINITIONS OVT_PLAYBACK_HAVE_HW=1)
  endif()
  unset(_ovt_playback_n)
endif()
unset(_ovt_playback_dir)
