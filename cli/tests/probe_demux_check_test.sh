#!/bin/sh
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# WI-1.232b acceptance test 2 (chapter 08): `ovt probe --demux-check --format json` on a fragmented CMAF/MP4 corpus
# file exits 0 and its output holds no CLI-0012 row (the "not in this build" stub is gone; the findings, if any, are
# CNT-09xx rows of the root `diagnostics`).
#
#   probe_demux_check_test.sh <ovt executable> <corpora dir>
#
# OVT_CORPORA_DIR in the environment, when set and non-empty, replaces the corpora dir argument (the precedence of
# core/tests/test_support/corpus.cpp).
# The corpus file is `cta_cmaf_video_cmfv` (the spec's cmaf_video.cmfv); while that entry stays unverified (#517) the
# fragmented `mpegff_10_fragments` of the fast tag stands in, as WI-1.232 acceptance test 2 does. Exit 77 (CTest skip)
# when neither is in the corpus cache.

set -eu

if [ $# -ne 2 ] || [ ! -x "$1" ]; then
  echo "usage: $0 <ovt executable> <corpora dir>" >&2
  exit 2
fi
ovt=$1
corpora=${OVT_CORPORA_DIR:-$2}

# The primary file of a fetched corpus entry: the "primary" name of its .ok record, else its only file.
corpus_file() {
  dir="$corpora/$1"
  [ -f "$dir/.ok" ] || return 1
  primary=$(sed -n 's/.*"primary"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$dir/.ok" | head -n 1)
  if [ -n "$primary" ] && [ -f "$dir/$primary" ]; then
    echo "$dir/$primary"
    return 0
  fi
  found=$(find "$dir" -maxdepth 1 -type f ! -name .ok | head -n 1)
  [ -n "$found" ] && echo "$found"
}

file=$(corpus_file cta_cmaf_video_cmfv || corpus_file mpegff_10_fragments || true)
if [ -z "$file" ]; then
  echo "skip: neither cta_cmaf_video_cmfv nor mpegff_10_fragments is in $corpora" >&2
  exit 77
fi
echo "input: $file"

status=0
out=$("$ovt" probe --demux-check --format json "$file") || status=$?
if [ "$status" -ne 0 ]; then
  echo "FAIL: exit code $status" >&2
  printf '%s\n' "$out" >&2
  exit 1
fi
if printf '%s' "$out" | grep -q 'CLI-0012'; then
  echo "FAIL: the output carries a CLI-0012 row" >&2
  printf '%s\n' "$out" | grep 'CLI-0012' >&2
  exit 1
fi
# The result is the ContainerRoot image (§12.2.2): `tree.format` is filled.
if ! printf '%s' "$out" | grep -q '"format"'; then
  echo "FAIL: no tree.format in the result" >&2
  exit 1
fi
echo "ok: exit 0, no CLI-0012"
