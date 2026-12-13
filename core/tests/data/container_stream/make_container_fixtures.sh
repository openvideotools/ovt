#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates the container fixtures of core/tests/index/container_stream_test.cpp (WI-1.131): 64x48 lavfi
# testsrc2 clips and their twins. Run from this directory with FFmpeg (libx264, libx265, libaom, aac) on PATH.
# The bytes depend on the encoder versions; the committed files were made with the Ubuntu 24.04 FFmpeg 6.1.1
# packages.
set -eu
ff() { ffmpeg -y -hide_banner -loglevel error "$@"; }
src=testsrc2=size=64x48:rate=25
ff -f lavfi -i "$src" -frames:v 12 -c:v libx264 -preset fast -profile:v main -bf 2 -g 50 -x264-params scenecut=0 \
  -pix_fmt yuv420p h264.mp4
ff -f lavfi -i "$src" -frames:v 12 -c:v libx265 -preset fast -x265-params bframes=2:keyint=50:log-level=0 -tag:v hvc1 \
  -pix_fmt yuv420p hevc.mp4
ff -f lavfi -i "$src" -frames:v 8 -c:v libaom-av1 -cpu-used 8 -g 50 -pix_fmt yuv420p av1.mp4
ff -f lavfi -i anullsrc=r=8000:cl=mono -t 0.48 -c:a aac -b:a 8k aud.m4a
ff -i aud.m4a -i h264.mp4 -i hevc.mp4 -map 0:a -map 1:v -map 2:v -c copy -tag:v:1 hvc1 three_tracks.mp4
rm aud.m4a
ff -i h264.mp4 -c copy -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 100000 h264_frag.mp4
ff -i h264.mp4 -c copy h264.mkv
ff -i h264.mp4 -c copy -bsf:v h264_mp4toannexb h264.264
ff -i hevc.mp4 -c copy -bsf:v hevc_mp4toannexb hevc.265
ff -i av1.mp4 -c copy av1.ivf
# WI-2.171e (#1055): MPEG-TS twins whose PES payloads span several 188-byte packets (units not at their file_span).
ff -i h264.mp4 -c copy -f mpegts h264.mpegts
ff -i hevc.mp4 -c copy -f mpegts hevc.mpegts
