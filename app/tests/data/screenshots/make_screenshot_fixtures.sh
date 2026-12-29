#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates the fixture of the timeline_1000_frames screenshot scene (chapter 14 §14.10.2, WI-1.576 part c):
# 1000 frames of 64x48 testsrc2 as an H.264 Annex B stream, a GOP of 50 with B-frames, so the Timeline shows
# a regular pattern of I, P and B bars. Made with FFmpeg 6.1.1 and libx264 164 (Ubuntu 24.04 packages); one
# thread and -bitexact make the output byte-identical between runs on the same versions.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
ffmpeg -v error -y -f lavfi -i testsrc2=size=64x48:rate=25 -frames:v 1000 \
  -c:v libx264 -preset veryslow -crf 45 -g 50 -bf 2 -threads 1 -x264-params threads=1:sliced-threads=0 \
  -bitexact -f h264 "$here/timeline_1000_64x48.264"
