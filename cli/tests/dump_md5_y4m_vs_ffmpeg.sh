#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# WI-1.132 acceptance test 1, CLI half (chapter 07 §7.6.3 step 0): `ovt dump --md5` of the synthetic 64x36 C420p10
# Y4M of WI-3.322 AT1 (written here by python3) gives the sequence MD5 of `ffmpeg -i f.y4m -f rawvideo -f md5 -` and,
# per frame, the MD5s of `ffmpeg -f framemd5`.
#
#   dump_md5_y4m_vs_ffmpeg.sh <ovt executable>
#
# Exit 77 (CTest skip) when `ffmpeg` or `python3` is missing. Any ffmpeg version will do: rawvideo output of a Y4M
# input is the frame payloads unchanged.

set -eu

if [ $# -ne 1 ] || [ ! -x "$1" ]; then
  echo "usage: $0 <ovt executable>" >&2
  exit 2
fi
ovt=$1
command -v ffmpeg >/dev/null 2>&1 || { echo "skip: no ffmpeg on PATH" >&2; exit 77; }
command -v python3 >/dev/null 2>&1 || { echo "skip: no python3 on PATH" >&2; exit 77; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 -I - "$tmp/clip.y4m" <<'PY'
import sys
w, h, frames = 64, 36, 30
n = (w * h + 2 * (w // 2) * (h // 2)) * 2
with open(sys.argv[1], "wb") as out:
    out.write(b"YUV4MPEG2 W64 H36 F30000:1001 Ip A1:1 C420p10 XCOLORRANGE=FULL\n")
    for f in range(frames):
        out.write(b"FRAME\n")
        b = bytearray((f * 37 + i * 11 + (i >> 8) * 5) & 0xFF for i in range(n))
        for i in range(1, n, 2):
            b[i] &= 0x03
        out.write(bytes(b))
PY

"$ovt" dump "$tmp/clip.y4m" --md5 --format text >"$tmp/ovt.txt"
grep '^sequence,' "$tmp/ovt.txt" | cut -d, -f2 >"$tmp/ovt.seq"
grep -v '^sequence,' "$tmp/ovt.txt" | cut -d, -f3 >"$tmp/ovt.frames"
ffmpeg -v error -i "$tmp/clip.y4m" -f rawvideo -f md5 - | sed 's/^MD5=//' >"$tmp/ffmpeg.seq"
ffmpeg -v error -i "$tmp/clip.y4m" -f framemd5 - | grep -v '^#' | awk -F', *' '{print $6}' >"$tmp/ffmpeg.frames"

frames=$(wc -l <"$tmp/ffmpeg.frames" | tr -d ' ')
if [ "$frames" -ne 30 ] || ! cmp -s "$tmp/ovt.seq" "$tmp/ffmpeg.seq" || ! cmp -s "$tmp/ovt.frames" "$tmp/ffmpeg.frames"; then
  echo "FAIL: ovt dump --md5 of a Y4M differs from ffmpeg ($frames ffmpeg frames)" >&2
  echo "ovt sequence $(cat "$tmp/ovt.seq"), ffmpeg $(cat "$tmp/ffmpeg.seq")" >&2
  diff "$tmp/ovt.frames" "$tmp/ffmpeg.frames" | head -n 10 >&2 || true
  exit 1
fi
echo "ok: sequence MD5 and $frames frame MD5s equal ffmpeg"
