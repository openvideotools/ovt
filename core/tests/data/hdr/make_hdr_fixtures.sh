#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates the HDR colour fixtures of WI-2.172 (core/tests/decode/test_decode_color.cpp,
# plugins/ovt-plugin-ffmpeg/tests/test_ffmpeg_color_description.cpp): three 64x48 Main 10 pictures with BT.2020 / PQ
# VUI and the mastering display and content light level SEI of chapter 07 WI-2.172 acceptance test 1 (the x265 vector
# of the syn_h265_main10_pq_hdr corpus recipe), as an ISOBMFF file whose `colr` (nclx 9/16/9) agrees with the VUI and
# as an Annex B elementary stream. The colr-mismatch and Dolby Vision 8.1 variants are derived from hdr_pq.mp4 in
# memory by the tests. hdr_hlg.mp4 (BT.2020 / HLG, no mastering SEI) and sdr_bt709.mp4 (BT.709 tagged) are the
# HLG and SDR files of the HDR panel's app test (app/tests/models/test_hdr_metadata_model.cpp, #1262).
# Run from this directory with FFmpeg (libx265) on PATH; the committed files were made with the
# Ubuntu 24.04 FFmpeg 6.1.1 packages (x265 3.5).
set -eu
ff() { ffmpeg -y -hide_banner -loglevel error "$@"; }
md='G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1)'
x265p="keyint=50:bframes=0:log-level=0:info=0:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc"
x265p="$x265p:master-display=$md:max-cll=1000,400"
ff -f lavfi -i testsrc2=size=64x48:rate=25 -frames:v 3 -c:v libx265 -preset fast -x265-params "$x265p" \
  -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -pix_fmt yuv420p10le -tag:v hvc1 \
  -movflags +write_colr hdr_pq.mp4
ff -i hdr_pq.mp4 -c copy -bsf:v hevc_mp4toannexb -f hevc hdr_pq.265
hlgp="keyint=50:bframes=0:log-level=0:info=0:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc"
ff -f lavfi -i testsrc2=size=64x48:rate=25 -frames:v 3 -c:v libx265 -preset fast -x265-params "$hlgp" \
  -color_primaries bt2020 -color_trc arib-std-b67 -colorspace bt2020nc -pix_fmt yuv420p10le -tag:v hvc1 \
  -movflags +write_colr hdr_hlg.mp4
sdrp="keyint=50:bframes=0:log-level=0:info=0:colorprim=bt709:transfer=bt709:colormatrix=bt709"
ff -f lavfi -i testsrc2=size=64x48:rate=25 -frames:v 3 -c:v libx265 -preset fast -x265-params "$sdrp" \
  -color_primaries bt709 -color_trc bt709 -colorspace bt709 -pix_fmt yuv420p -tag:v hvc1 \
  -movflags +write_colr sdr_bt709.mp4
# sdr_unspecified.265 (WI-1.472a acceptance test 0, FR-HDR-005; the fast-lane form of corpus recipe 42
# syn_h265_vui_unspecified): an Annex B stream whose VUI has no colour description (primaries, transfer and matrix
# unspecified, limited range), lossless, black (Y 16) on the left half and white (Y 235) on the right half.
unsp="keyint=50:bframes=0:log-level=0:info=0:lossless=1"
ff -f lavfi -i "color=c=black:s=64x48:r=25,drawbox=x=32:y=0:w=32:h=48:color=white:t=fill,format=yuv420p" \
  -frames:v 3 -c:v libx265 -preset fast -x265-params "$unsp" -f hevc sdr_unspecified.265
# sdr_bars.265 (WI-1.472a acceptance test 3): BT.709-tagged, lossless, four 16-pixel bars of saturated colour with
# uniform chroma, so that a BT.601 and a BT.709 conversion of the same codes differ by more than the test tolerance.
bars="keyint=50:bframes=0:log-level=0:info=0:lossless=1:colorprim=bt709:transfer=bt709:colormatrix=bt709"
ff -f lavfi -i "color=c=0xC04040:s=64x48:r=25,drawbox=x=16:y=0:w=16:h=48:color=0x40C040:t=fill,\
drawbox=x=32:y=0:w=16:h=48:color=0x4040C0:t=fill,drawbox=x=48:y=0:w=16:h=48:color=0xC0C040:t=fill,format=yuv420p" \
  -frames:v 3 -c:v libx265 -preset fast -x265-params "$bars" -color_primaries bt709 -color_trc bt709 \
  -colorspace bt709 -f hevc sdr_bars.265
# hdr_pq.mp4 with the same mastering display and light level values in `mdcv` and `clli` boxes too (WI-1.576 script 5).
python3 -I add_hdr_boxes.py hdr_pq.mp4 hdr10_boxes.mp4
