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
