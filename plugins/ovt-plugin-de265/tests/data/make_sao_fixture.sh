#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Regenerates sao_chroma_slices.hevc (#1510, libde265 patch 0005): 2 pictures of lavfi testsrc2 at 256x128, 2 slices
# per picture, WPP, CTU 32, an MD5 decoded picture hash SEI, and x265's default of no loop filtering across slices.
# Run from this directory. The bytes depend on the encoder; the committed file was made with the Ubuntu 24.04 FFmpeg
# 6.1.1 package and x265 3.5+1-f0c1022b6, and two runs give the same bytes.
set -eu
ffmpeg -y -hide_banner -loglevel error -f lavfi -i testsrc2=size=256x128:rate=25 -frames:v 2 -pix_fmt yuv420p \
  -c:v libx265 -x265-params "log-level=0:hash=1:wpp=1:slices=2:ctu=32:keyint=4:bframes=0:repeat-headers=1" \
  -f hevc sao_chroma_slices.hevc
