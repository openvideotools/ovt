#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# WI-1.508 acceptance test 1 (chapter 12 §12.2.7): for a frame F of each committed encoder-made seed, the stream that
# `ovt extract --frames F` writes (the minimal decodable chain from the RAP before F) decodes with ffmpeg to pictures
# whose last one has the MD5 that `ovt dump --md5` reports for F in the full stream. F is the first frame in decode
# order whose display index is the largest decoded so far, so that it is the last picture the chain outputs.
#
#   extract_min_cvs_vs_ffmpeg.sh <ovt executable> <index_builder seeds dir>
#
# Exit 77 (CTest skip) when no `ffmpeg` executable is on PATH.

set -eu

if [ $# -ne 2 ] || [ ! -x "$1" ] || [ ! -d "$2" ]; then
  echo "usage: $0 <ovt executable> <seeds dir>" >&2
  exit 2
fi
ovt=$1
seeds=$2
command -v ffmpeg >/dev/null 2>&1 || {
  echo "skip: no ffmpeg on PATH" >&2
  exit 77
}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
checked=0
for name in h265_main_bframes h264_high_bpyramid h265_main10_hdr10 h265_open_gop_cra_eos av1_aom_420; do
  seed="$seeds/seed_s_$name.bin"
  [ -f "$seed" ] || {
    echo "FAIL: $seed is missing" >&2
    exit 1
  }
  case $name in
  av1*) in="$tmp/$name.ivf" out="$tmp/$name.chain.obu" ;;
  h264*) in="$tmp/$name.264" out="$tmp/$name.chain.264" ;;
  *) in="$tmp/$name.265" out="$tmp/$name.chain.265" ;;
  esac
  tail -c +2 "$seed" >"$in"
  # display,decode,md5 lines of the full stream; pick the target as described above.
  "$ovt" dump "$in" --md5 --format text --no-cache | grep -v '^sequence,' >"$tmp/full"
  target=$(sort -t, -k2,2n "$tmp/full" | awk -F, 'BEGIN { m = -1 } { if ($1 > m) m = $1; if ($2 >= 1 && $1 == m) { print $1 "," $3; exit } }')
  display=${target%%,*}
  want=${target#*,}
  if [ -z "$display" ] || [ -z "$want" ]; then
    echo "FAIL: no target frame in $name" >&2
    exit 1
  fi
  "$ovt" extract "$in" --frames "$display" -o "$out" --format json --no-cache >/dev/null
  got=$(ffmpeg -v error -i "$out" -f framemd5 - | grep -v '^#' | awk -F', *' '{ print $6 }' | tail -n 1)
  if [ "$got" != "$want" ]; then
    echo "FAIL: $name frame $display: ffmpeg decodes the chain to $got, ovt dump --md5 says $want" >&2
    exit 1
  fi
  checked=$((checked + 1))
done
echo "ok: $checked min-CVS chains decode to the target picture under ffmpeg"
