#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Regenerates the coded metric pair of the MetricJob tests (core/tests/metrics/test_metric_job_run.cpp, WI-3.321):
# two H.264 encodes of the same 160x96, 30-frame lavfi testsrc2 source at QP 12 (reference) and QP 36 (distorted),
# tagged BT.709 (VUI), with B-frames so that decode and display order differ, and the FFmpeg `psnr` oracle of the pair
# (core/tests/metrics/golden/metrics_job_h264_pair.ffpsnr.json, tests/oracles/run_ffmpeg_psnr.py).
# Run from this directory with FFmpeg (libx264) on PATH; the committed files were made with the Ubuntu 24.04
# FFmpeg 6.1.1 packages (x264 0.164).
set -eu
ff() { ffmpeg -y -hide_banner -loglevel error "$@"; }
x264p="keyint=12:bframes=2:log-level=0:colorprim=bt709:transfer=bt709:colormatrix=bt709"
for side in ref:12 dist:36; do
  ff -f lavfi -i testsrc2=size=160x96:rate=25 -frames:v 30 -c:v libx264 -preset medium -qp "${side#*:}" \
    -x264-params "$x264p" -color_primaries bt709 -color_trc bt709 -colorspace bt709 -pix_fmt yuv420p "${side%%:*}_h264.mp4"
done
python3 ../../../../tests/oracles/run_ffmpeg_psnr.py --ref ref_h264.mp4 --dist dist_h264.mp4 \
  -o ../../metrics/golden/metrics_job_h264_pair.ffpsnr.json

# WI-3.321b alignment pairs, from a 96-frame Game of Life source (40x24 cells drawn 4x4, so that every frame's
# downscaled signature differs from its neighbours'; testsrc2 is too static for the offset search) at 160x96:
#  - long_ref_h264.mp4 (QP 20) and long_drop7_h264.mp4 (QP 30, the source without its first 7 frames: offset +7);
#  - long_dup3_h264.mp4 (QP 30): source frames 0..45, then 43..45 again, then 46..95, so distorted frame i >= 49
#    pairs with reference frame i - 3; the repeat sits late in the GOP [36, 48), so realign_per_gop keeps offset 0
#    there and finds the segment (48, -3) at the next reference RAP;
#  - lb_ref_h264.mp4 / lb_shift2_h264.mp4: 30 frames of a 160x64 testsrc2 letterboxed to 160x96 (16 black rows top
#    and bottom); the distorted one is moved right by 2 samples (2 black columns on the left), both QP 12 (clean black borders).
src="life=size=40x24:rate=25:seed=1321:ratio=0.35:mold=0:life_color=white:death_color=black,scale=160:96:flags=neighbor,format=yuv420p"
# scenecut=0 keeps the RAPs at multiples of 12 on the chaotic source.
enc() { out=$1; qp=$2; shift 2
  ff "$@" -c:v libx264 -preset medium -qp "$qp" -x264-params "$x264p:scenecut=0" -color_primaries bt709 -color_trc bt709 \
    -colorspace bt709 -pix_fmt yuv420p "$out"; }
enc long_ref_h264.mp4 20 -f lavfi -i "$src" -frames:v 96
enc long_drop7_h264.mp4 30 -f lavfi -i "$src" -vf "trim=start_frame=7,setpts=PTS-STARTPTS" -frames:v 89
enc long_dup3_h264.mp4 30 -f lavfi -i "$src" -frames:v 96 -filter_complex \
  "[0:v]split=3[a][b][c];[a]trim=end_frame=46[a1];[b]trim=start_frame=43:end_frame=46,setpts=PTS-STARTPTS[b1];\
[c]trim=start_frame=46:end_frame=96,setpts=PTS-STARTPTS[c1];[a1][b1][c1]concat=n=3:v=1,setpts=N/25/TB[v]" -map "[v]"
lb="testsrc2=size=160x64:rate=25,pad=160:96:0:16:black"
enc lb_ref_h264.mp4 12 -f lavfi -i "$lb" -frames:v 30
enc lb_shift2_h264.mp4 12 -f lavfi -i "$lb,pad=162:96:2:0:black,crop=160:96:0:0" -frames:v 30

# #1537: dist_h264.mp4's frames as an Annex B elementary stream without VUI timing (strip_vui_timing.py removes
# timing_info from the SPS), so the index times it in the 1/1 frame-count base (§6.2.6, SYN-GEN-0104).
ff -i dist_h264.mp4 -c:v copy -bsf:v h264_mp4toannexb -f h264 dist_h264_annexb.tmp.264
python3 -I strip_vui_timing.py dist_h264_annexb.tmp.264 dist_h264_notiming.264
rm dist_h264_annexb.tmp.264
