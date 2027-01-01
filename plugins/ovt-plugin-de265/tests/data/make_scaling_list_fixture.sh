#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Regenerates scaling_list_inter32.hevc (#1600, libde265 patch 0006): 3 pictures (I, P, P) of lavfi testsrc2 at
# 256x128, CTU 64, QP 32, an MD5 decoded picture hash SEI, and explicit SPS scaling lists in which the inter 32x32
# luma list differs from the 8x8 intra Cb list (libde265 dequantised inter 32x32 luma blocks with the latter).
# Run from this directory. The bytes depend on the encoder; the committed file was made with the Ubuntu 24.04 FFmpeg
# 6.1.1 package and x265 3.5+1-f0c1022b6, and two runs give the same bytes.
set -eu
list=$(mktemp)
trap 'rm -f "$list"' EXIT
# x265 reads HM's scaling list file format: a name line, then the rows of the coded 4x4 or 8x8 matrix.
awk 'function m(name, n, base, step,   i, j, row) {
       print name " ="
       for (i = 0; i < n; i++) {
         row = ""
         for (j = 0; j < n; j++) row = row (j ? "," : "") (base + step * (i + j))
         print row
       }
     }
     BEGIN {
       split("LUMA CHROMAU CHROMAV", c, " ")
       for (p = 0; p < 2; p++) for (k = 1; k <= 3; k++) m((p ? "INTER" : "INTRA") "4X4_" c[k], 4, 16, 0)
       for (s = 0; s < 2; s++) for (p = 0; p < 2; p++) for (k = 1; k <= 3; k++) {
         name = (p ? "INTER" : "INTRA") (s ? "16X16_" : "8X8_") c[k]
         m(name, 8, 16, (p == 0 && k == 2) ? 0 : 2)
         if (s) print name "_DC =\n16"
       }
       m("INTRA32X32_LUMA", 8, 16, 2); print "INTRA32X32_LUMA_DC =\n16"
       m("INTER32X32_LUMA", 8, 8, 6); print "INTER32X32_LUMA_DC =\n8"
     }' > "$list"
ffmpeg -y -hide_banner -loglevel error -f lavfi -i testsrc2=size=256x128:rate=25 -frames:v 3 -pix_fmt yuv420p \
  -c:v libx265 -x265-params "log-level=0:hash=1:scaling-list=$list:ctu=64:qp=32:keyint=8:bframes=0:repeat-headers=1" \
  -f hevc scaling_list_inter32.hevc
