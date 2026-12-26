#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates hidden_altref_64x48.ivf: 48 shown 64x48 frames from libaom with alt-ref frames on, so the stream has
# hidden frames (show_frame = 0) that later frame headers show through show_existing_frame = 1. It is the small in-tree
# stand-in of the syn_av1_hidden_altref_showexisting corpus stream for the PR lane of WI-1.576 script 2
# (app/tests/scripts/test_timeline_scrub.py); core/tests/index/test_index_av1_index.cpp asserts what it contains
# (60 decoded frames, 12 hidden, 10 shown through show_existing_frame).
# Run from this directory with FFmpeg (libaom) on PATH. The committed file was made with the Ubuntu 24.04 packages
# FFmpeg 6.1.1 and libaom 3.8.2; with one thread and one tile the output is byte-identical between runs.
set -eu
ffmpeg -y -hide_banner -loglevel error -f lavfi -i testsrc2=size=64x48:rate=30 -frames:v 48 -c:v libaom-av1 \
  -cpu-used 6 -crf 40 -lag-in-frames 19 -auto-alt-ref 1 -g 60 -threads 1 -row-mt 0 -tiles 1x1 -f ivf \
  hidden_altref_64x48.ivf
