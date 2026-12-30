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
# #1190: FFmpeg's default HEVC sample entry is hev1; libx265's global header leaves the parameter sets only in hvcC.
ff -f lavfi -i "$src" -frames:v 12 -c:v libx265 -preset fast -x265-params bframes=2:keyint=50:log-level=0 \
  -pix_fmt yuv420p10le hevc_hev1.mp4
ff -f lavfi -i "$src" -frames:v 8 -c:v libaom-av1 -cpu-used 8 -g 50 -pix_fmt yuv420p av1.mp4
ff -f lavfi -i anullsrc=r=8000:cl=mono -t 0.48 -c:a aac -b:a 8k aud.m4a
ff -i aud.m4a -i h264.mp4 -i hevc.mp4 -map 0:a -map 1:v -map 2:v -c copy -tag:v:1 hvc1 three_tracks.mp4
rm aud.m4a
ff -i h264.mp4 -c copy -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 100000 h264_frag.mp4
ff -i h264.mp4 -c copy h264.mkv
ff -i h264.mp4 -c copy -bsf:v h264_mp4toannexb h264.264
# WI-1.469: four closed GOPs (an IDR each, 48 frames) for the Navigate RAP moves: the clip above four times in a row.
cat h264.264 h264.264 h264.264 h264.264 > h264_4gop.264
ff -i hevc.mp4 -c copy -bsf:v hevc_mp4toannexb hevc.265
ff -i av1.mp4 -c copy av1.ivf
# WI-2.171e (#1055): MPEG-TS twins whose PES payloads span several 188-byte packets (units not at their file_span).
ff -i h264.mp4 -c copy -f mpegts h264.mpegts
ff -i hevc.mp4 -c copy -f mpegts hevc.mpegts
# WI-2.171c: pictures still waiting for output at an end of sequence, then a CRA with a RASL picture: every decoder
# discards the former (NoOutputOfPriorPicsFlag inferred 1, H.265 C.5.2.2) and skips the latter.
x265p=keyint=12:min-keyint=12:open-gop=1:bframes=4:b-adapt=0:aud=1:log-level=0
ff -f lavfi -i "$src" -frames:v 8 -c:v libx265 -x265-params "$x265p" -pix_fmt yuv420p -f hevc eos_a.265
ff -f lavfi -i mandelbrot=size=64x48:rate=25 -frames:v 30 -c:v libx265 -x265-params "$x265p" -pix_fmt yuv420p eos_b.mp4
ff -ss 0.44 -i eos_b.mp4 -frames:v 12 -c copy -bsf:v hevc_mp4toannexb -f hevc eos_b.265
{ cat eos_a.265; printf '\000\000\001\110\001'; cat eos_b.265; } > hevc_eos_cra.hevc # EOS_NUT between the two
rm eos_a.265 eos_b.mp4 eos_b.265
# #1521: H.264 streams without a VUI bitstream_restriction whose pictures arrive out of order (written by
# gen_h264_reorder.py, independent of any encoder version): a pyramid needing a reorder depth of 2, and a PAFF IDR
# field pair shown after the two B field pairs that follow it in decode order.
python3 gen_h264_reorder.py h264_reorder2_novui.264 \
  "If:0:fn=0:idr,Pf:16:fn=1,Pf:8:fn=2,Bf:4:fn=3:ref=0,Bf:12:fn=3:ref=0,Pf:32:fn=3,Pf:24:fn=4,Bf:20:fn=5:ref=0,Bf:28:fn=5:ref=0"
python3 gen_h264_reorder.py h264_paff_idr_leading.264 \
  "It:8:fn=0:idr,Pb:9:fn=0,Bt:0:fn=1:ref=0,Bb:1:fn=1:ref=0,Bt:4:fn=1:ref=0,Bb:5:fn=1:ref=0,Pt:20:fn=1,Pb:21:fn=1"
# #1538: FMO (two interleaved slice groups, Extended profile). In h264_fmo.264 the second picture refers to the FMO
# PPS; in h264_fmo_unused.264 the FMO PPS is present but no slice refers to it.
python3 gen_h264_reorder.py --fmo-pps h264_fmo.264 "If:0:fn=0:idr,Pf:2:fn=1:fmo"
python3 gen_h264_reorder.py --fmo-pps h264_fmo_unused.264 "If:0:fn=0:idr,Pf:2:fn=1"
# #1538: the same FMO stream with its parameter sets only out of band, in avcC and in Matroska CodecPrivate.
for ext in mp4 mkv; do
  ff -fflags +genpts+bitexact -r 25 -i h264_fmo.264 -c copy -bsf:v "filter_units=remove_types=7|8" -fflags +bitexact \
    "h264_fmo_out_of_band.$ext"
done
# WI-1.240c (#1554): an MPEG-TS with a video and an audio PID (0x100 HEVC, 0x101 AAC) for the per-PID TrackInfo.
ff -i three_tracks.mp4 -map 0:v:1 -map 0:a -c copy -f mpegts syn_ts_video_audio.mpegts
