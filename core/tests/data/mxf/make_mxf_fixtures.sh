#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates the MXF placeholder fixture of core/tests/container/track_info_readers_test.cpp (#1668): an OP1a file
# with one MPEG-2 video track (two 64x48 lavfi testsrc2 frames) and one PCM audio track. OVT's own FFmpeg build has no
# MXF muxer, so the file is committed. Run from this directory with FFmpeg on PATH; the committed file was made with
# the Ubuntu 24.04 FFmpeg 6.1.1 packages.
set -eu
ffmpeg -y -hide_banner -loglevel error -f lavfi -i testsrc2=size=64x48:rate=25 -f lavfi -i sine=r=48000 \
  -frames:v 2 -t 0.08 -c:v mpeg2video -c:a pcm_s16le -fflags +bitexact -flags +bitexact -f mxf op1a_mpeg2_pcm.mxf
