#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# WI-1.505 step 5 (chapter 12 §12.2.4, chapter 04 FR-CLI-006): `ovt index --summary` on the one-hour 1080p H.264
# stream. The first run builds the index into an empty cache and must take <= 3 s (the §0.7.4 budget, on the
# reference machine); the second run must read the cache (log line `cache hit`), be >= 5x faster (WI-1.505 AT1) and
# take <= 200 ms (FR-CLI-006). Recorded on the reference machine, not gating in CI (chapter 14 §14.9): run it from an
# optimised build and paste the output into docs/acceptance/wi/WI-1.505.md.
#
#   index_1h_1080p.sh <ovt executable> <corpora dir>
#
# OVT_CORPORA_DIR, when set and non-empty, replaces the corpora dir argument. The stream is the recipe-27 file
# `syn_h264_1h_1080p` (tools/make_long_stream.sh); FR-CLI-006 names it corpus/perf/1h_1080p_h264.mp4. Exit 77 (CTest
# skip) when it is not in the corpus cache, or 1 with OVT_REQUIRE_CORPORA=1; exit 1 when a limit is missed. The
# record names the stream by its corpus-relative path only.

set -eu

if [ $# -ne 2 ] || [ ! -x "$1" ]; then
  echo "usage: $0 <ovt executable> <corpora dir>" >&2
  exit 2
fi
ovt=$1
corpora=${OVT_CORPORA_DIR:-$2}
file=$(find "$corpora/syn_h264_1h_1080p" -maxdepth 1 -type f ! -name .ok 2>/dev/null | head -n 1 || true)
if [ -z "$file" ]; then
  if [ "${OVT_REQUIRE_CORPORA:-0}" = 1 ]; then
    echo "FAIL: OVT_REQUIRE_CORPORA=1 and syn_h264_1h_1080p is not in the corpus cache (tools/make_long_stream.sh)"
    exit 1
  fi
  echo "SKIP: syn_h264_1h_1080p is not in the corpus cache (tools/make_long_stream.sh)"
  exit 77
fi

cache=$(mktemp -d)
trap 'rm -rf "$cache"' EXIT INT TERM

# One run; prints the wall_ms of its `timing:` footer and keeps its stderr in $cache/err.
run() {
  "$ovt" index "$file" --summary --time --log-level info --cache-dir "$cache" -f text >"$cache/out" 2>"$cache/err"
  sed -n 's/^timing:.* wall_ms=\([0-9.]*\).*/\1/p' "$cache/err"
}

cold=$(run)
grep -q 'cache hit' "$cache/err" && { echo "FAIL: first run reported a cache hit"; exit 1; }
warm=$(run)
grep -q 'cache hit' "$cache/err" || { echo "FAIL: second run did not read the cache"; cat "$cache/err"; exit 1; }

echo "file:   syn_h264_1h_1080p/$(basename "$file")"
echo "host:   $(uname -srm)"
echo "date:   $(date -u +%Y-%m-%dT%H:%M:%SZ)"
sed 's/^/summary: /' "$cache/out"
echo "build:  ${cold} ms (budget 3000)"
echo "cached: ${warm} ms (budget 200)"
awk -v c="$cold" -v w="$warm" 'BEGIN {
  ratio = (w > 0) ? c / w : 0
  printf "speedup: %.1fx (needs >= 5)\n", ratio
  bad = 0
  if (c > 3000) { print "FAIL: build over 3 s"; bad = 1 }
  if (w > 200) { print "FAIL: cached run over 200 ms"; bad = 1 }
  if (ratio < 5) { print "FAIL: cached run not 5x faster"; bad = 1 }
  exit bad
}'
