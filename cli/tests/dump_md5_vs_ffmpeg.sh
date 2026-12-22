#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# WI-1.507 acceptance test 1 (chapter 12 §12.2.6): `ovt dump --md5` on hevc_main10.mp4 (corpus entry
# syn_h265_main10_pq_hdr, recipe 10) lists the same per-frame MD5s, in the same order, as `ffmpeg -i f -f framemd5 -`.
#
#   dump_md5_vs_ffmpeg.sh <ovt executable> <corpora dir>
#
# OVT_CORPORA_DIR, when set and non-empty, replaces the corpora dir argument. Exit 77 (CTest skip) when the corpus file
# or an `ffmpeg` executable is missing, exit 1 instead under OVT_REQUIRE_CORPORA=1.
#
# Any ffmpeg version will do, not only the third_party/VERSIONS.md pin: HEVC decoding is bit-exact by the standard, so
# framemd5 does not depend on the libavcodec version (docs/acceptance/wi/WI-1.507.md).

set -eu

if [ $# -ne 2 ] || [ ! -x "$1" ]; then
  echo "usage: $0 <ovt executable> <corpora dir>" >&2
  exit 2
fi
ovt=$1
corpora=${OVT_CORPORA_DIR:-$2}
file="$corpora/syn_h265_main10_pq_hdr/syn_h265_main10_pq_hdr.mp4"

skip() {
  echo "skip: $1" >&2
  [ "${OVT_REQUIRE_CORPORA:-0}" = 1 ] && exit 1
  exit 77
}
[ -f "$file" ] || skip "syn_h265_main10_pq_hdr.mp4 is not in $corpora"
command -v ffmpeg >/dev/null 2>&1 || skip "no ffmpeg on PATH"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$ovt" dump "$file" --md5 --format text | grep -v '^sequence,' | cut -d, -f3 >"$tmp/ovt"
ffmpeg -v error -i "$file" -map 0:v:0 -f framemd5 - | grep -v '^#' | awk -F', *' '{print $6}' >"$tmp/ffmpeg"
frames=$(wc -l <"$tmp/ffmpeg" | tr -d ' ')
if [ "$frames" -eq 0 ] || ! cmp -s "$tmp/ovt" "$tmp/ffmpeg"; then
  echo "FAIL: ovt dump --md5 differs from ffmpeg -f framemd5 ($frames ffmpeg frames)" >&2
  diff "$tmp/ovt" "$tmp/ffmpeg" | head -n 10 >&2 || true
  exit 1
fi
echo "ok: $frames frame MD5s equal ffmpeg -f framemd5"
