#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# TEMPORARY (#1427, reverted before review of #1432): does the Mini's ThinLTO link cache (#1259) explain the
# release-lane one-picture mismatches? Builds the release tree as CI does (cached links), keeps those binaries, relinks
# the same tree with OVT_THINLTO_CACHE_DIR unset, then:
#   1. stress loops with the uncached binaries, then with the cached ones (restored into the same paths);
#   2. a second uncached relink, to see whether the link is deterministic, and cmp of uncached vs cached.
# Stops when free disk drops below 10 GB. bash 3.2 (macOS /bin/bash): no wait -n, no associative arrays.
set -uo pipefail

B=build/macos-arm64-release
OUT=build/exp-1427
LOOP_SECONDS=${LOOP_SECONDS:-660}
TARGETS=(ovt_cli ovt_decode_md5_run ovt_plugin_ffmpeg_hevc_tests ovt_plugin_ffmpeg_hevc ovt_plugin_ffmpeg ovt_plugin_de265_grid_dump)
HEVC_TEST="ffmpeg_hevc plugin: MV and QP grids equal libde265 on HEVC_v1"
STREAMS="jctvc_AMP_D_Hisilicon_3 jctvc_TILES_B_Cisco_1"
mkdir -p "$OUT"
trap 'kill $(jobs -p) 2> /dev/null' EXIT

free_gb() { df -g . | awk 'NR==2 {print $4}'; }
check_disk() {
  local f
  f=$(free_gb)
  echo "[disk] free ${f} GB ($1)"
  if [ "$f" -lt 10 ]; then
    echo "::error::free disk ${f} GB is below 10 GB: stopping the #1427 experiment"
    exit 1
  fi
}
stamp() { echo "[$(date -u +%H:%M:%S)] $*"; }

# The built files of TARGETS (executables and plugin modules), relative to the tree.
binaries() {
  (cd "$B" && find . -type f -not -path '*/CMakeFiles/*' \( -name ovt -o -name ovt_decode_md5_run \
    -o -name ovt_plugin_ffmpeg_hevc_tests -o -name ovt_plugin_de265_grid_dump -o -name '*ovt_plugin_ffmpeg*.dylib' \
    -o -name '*ovt_plugin_ffmpeg*.so' \) | sort)
}
save() { # save <set>
  mkdir -p "$OUT/$1"
  binaries | while read -r f; do mkdir -p "$OUT/$1/$(dirname "$f")" && cp -p "$B/$f" "$OUT/$1/$f"; done
  stamp "saved set $1:"
  (cd "$OUT/$1" && find . -type f -exec shasum -a 256 {} \; | sort -k2)
}
restore() { # restore <set>
  (cd "$OUT/$1" && find . -type f) | while read -r f; do cp -p "$OUT/$1/$f" "$B/$f"; done
  stamp "restored set $1 into $B"
}
relink() { # relink <label>: delete the TARGETS' outputs and build them again with the current configuration
  binaries | while read -r f; do rm -f "$B/$f"; done
  local t0=$SECONDS
  cmake --build "$B" --target "${TARGETS[@]}" > "$OUT/build-$1.log" 2>&1 || { tail -40 "$OUT/build-$1.log"; exit 1; }
  stamp "relinked ($1) in $((SECONDS - t0)) s"
}

corpus_file() {
  python3 -c 'import sys; sys.path.insert(0, "cli/tests"); import test_dump_md5 as t; print(t.corpus_file(sys.argv[1]))' "$1"
}

# loop <set>: for LOOP_SECONDS, keep one HEVC plugin test run and three dump workers busy, plus two CPU hogs.
loop() {
  local set=$1 dir="$OUT/loop-$1"
  mkdir -p "$dir"
  local ovt="$B/cli/ovt" md5run
  md5run=$(cd "$B" && find . -type f -name ovt_decode_md5_run -not -path '*/CMakeFiles/*' | head -n 1)
  md5run="$B/${md5run#./}"
  local hevc
  hevc=$(cd "$B" && find . -type f -name ovt_plugin_ffmpeg_hevc_tests -not -path '*/CMakeFiles/*' | head -n 1)
  hevc="$B/${hevc#./}"
  yes > /dev/null &
  local hog1=$!
  yes > /dev/null &
  local hog2=$!
  local end=$((SECONDS + LOOP_SECONDS)) round=0
  stamp "loop $set: start (ovt $ovt, md5 run $md5run, hevc test $hevc)"
  while [ $SECONDS -lt $end ]; do
    check_disk "loop $set round $round"
    round=$((round + 1))
    "$hevc" "$HEVC_TEST" > "$dir/hevc.$round.log" 2>&1 &
    local hpid=$!
    local w workers=""
    for w in 1 2 3; do
      (
        n=0
        while kill -0 $hpid 2> /dev/null; do
          n=$((n + 1))
          for id in $STREAMS; do
            f=$(cat "$OUT/path.$id")
            for fmt in text json; do
              "$ovt" dump "$f" --md5 --format $fmt 2> /dev/null > "$dir/$id.$fmt.$round.$w.$n" || echo "exit $?" >> "$dir/$id.$fmt.$round.$w.$n"
            done
            "$md5run" --corpus "$id" > "$dir/$id.lib.$round.$w.$n" 2>&1
            echo "exit $?" >> "$dir/$id.lib.$round.$w.$n"
          done
        done
      ) &
      workers="$workers $!"
    done
    wait $hpid
    echo "hevc test exit $?" >> "$dir/hevc.$round.log"
    # Only the workers: a bare wait would also wait for the CPU hogs, which never end.
    # shellcheck disable=SC2086
    wait $workers
  done
  kill $hog1 $hog2 2> /dev/null
  wait 2> /dev/null
  summarize "$set"
}

# A json run reduced to the text form (display,decode,md5 per picture, then sequence), so both formats compare.
normalize() {
  python3 - "$1" << 'PY'
import json, sys
p = sys.argv[1]
t = open(p, encoding="utf-8").read()
if p.split(".")[-4] == "json" and t.lstrip().startswith("{"):
    o = json.loads(t)["result"]["outputs"][0]
    lines = [f'{h["frame"].get("display_index", 0)},{h["frame"].get("decode_index", 0)},{h["md5"]}' for h in o["md5"]]
    t = "\n".join(lines + [f'sequence,{o["sequence_md5"]}']) + "\n"
sys.stdout.write(t)
PY
}

summarize() {
  local set=$1 dir="$OUT/loop-$1"
  echo "===== #1427 loop summary: set $set ====="
  local rounds fails
  rounds=$(find "$dir" -name 'hevc.*.log' | wc -l | tr -d ' ')
  fails=$(grep -L "hevc test exit 0" "$dir"/hevc.*.log 2> /dev/null | wc -l | tr -d ' ')
  echo "hevc plugin test: $rounds runs, $fails failed"
  grep -h -A6 "FAILED:" "$dir"/hevc.*.log 2> /dev/null | head -40
  local id
  for id in $STREAMS; do
    local runs bad
    runs=$(find "$dir" -name "$id.lib.*" | wc -l | tr -d ' ')
    bad=$(grep -L "exit 0" "$dir/$id".lib.* | wc -l | tr -d ' ')
    echo "$id ovt_decode_md5_run vs package MD5: $runs runs, $bad not equal"
    grep -L "exit 0" "$dir/$id".lib.* | head -3 | while read -r f; do echo "  $f:"; grep -E "DIFFERENT|reference|exit" "$f"; done
    for f in "$dir/$id".text.* "$dir/$id".json.*; do normalize "$f" | shasum | cut -c1-16; done | sort | uniq -c > "$dir/$id.uniq"
    echo "$id ovt dump (text + json): $(awk '{s += $1} END {print s}' "$dir/$id.uniq") runs, $(wc -l < "$dir/$id.uniq" | tr -d ' ') distinct outputs"
    cat "$dir/$id.uniq"
    if [ "$(wc -l < "$dir/$id.uniq")" -gt 1 ]; then
      # Show the picture lines where a minority output differs from the majority one.
      local major
      major=$(sort -rn "$dir/$id.uniq" | head -n 1 | awk '{print $2}')
      local ref="" f
      for f in "$dir/$id".text.* "$dir/$id".json.*; do
        h=$(normalize "$f" | shasum | cut -c1-16)
        if [ "$h" = "$major" ] && [ -z "$ref" ]; then ref=$f; fi
      done
      for f in "$dir/$id".text.* "$dir/$id".json.*; do
        h=$(normalize "$f" | shasum | cut -c1-16)
        if [ "$h" != "$major" ]; then
          echo "  differing run $f:"
          diff <(normalize "$ref") <(normalize "$f") | head -8
        fi
      done
    fi
  done
}

# ---- 0. the release tree as CI builds it: cached links ----------------------------------------------------------
check_disk start
echo "OVT_THINLTO_CACHE_DIR=${OVT_THINLTO_CACHE_DIR:-<unset>}"
[ -n "${OVT_THINLTO_CACHE_DIR:-}" ] && echo "ThinLTO cache: $(du -sh "$OVT_THINLTO_CACHE_DIR" | cut -f1), $(find "$OVT_THINLTO_CACHE_DIR" -type f | wc -l | tr -d ' ') files"
t0=$SECONDS
cmake --preset macos-arm64-release > "$OUT/configure-cached.log" 2>&1 || { tail -40 "$OUT/configure-cached.log"; exit 1; }
known=$(ninja -C "$B" -t targets all | sed 's/:.*//')
kept=()
for t in "${TARGETS[@]}"; do
  if grep -qx "$t" <<< "$known"; then kept+=("$t"); else echo "target $t not in this build: skipped"; fi
done
[ ${#kept[@]} -gt 0 ] || { echo "::error::none of the targets is in $B"; exit 1; }
TARGETS=("${kept[@]}")
cmake --build "$B" --target "${TARGETS[@]}" > "$OUT/build-cached.log" 2>&1 || { tail -40 "$OUT/build-cached.log"; exit 1; }
stamp "cached configure + build in $((SECONDS - t0)) s"
grep -c "cache_path_lto" "$B/build.ninja" | sed 's/^/build.ninja lines with -cache_path_lto (cached): /'
save cached
for id in $STREAMS; do corpus_file "$id" > "$OUT/path.$id"; echo "$id: $(cat "$OUT/path.$id")"; done
check_disk "after cached build"

# ---- 1. the same tree relinked without the ThinLTO cache --------------------------------------------------------
cache_dir=${OVT_THINLTO_CACHE_DIR:-}
unset OVT_THINLTO_CACHE_DIR
cmake --preset macos-arm64-release > "$OUT/configure-uncached.log" 2>&1 || { tail -40 "$OUT/configure-uncached.log"; exit 1; }
grep -c "cache_path_lto" "$B/build.ninja" | sed 's/^/build.ninja lines with -cache_path_lto (uncached): /'
relink uncached
save uncached
check_disk "after uncached relink"

# ---- 2. stress: uncached first, then cached -----------------------------------------------------------------------
loop uncached
restore cached
loop cached

# ---- 3. determinism and the cache's effect ------------------------------------------------------------------------
relink uncached2
save uncached2
echo "===== #1427 binary comparison ====="
(cd "$OUT/uncached" && find . -type f) | sort | while read -r f; do
  d1=same
  d2=same
  cmp -s "$OUT/uncached/$f" "$OUT/uncached2/$f" || d1="DIFFER ($(cmp -l "$OUT/uncached/$f" "$OUT/uncached2/$f" | wc -l | tr -d ' ') bytes)"
  cmp -s "$OUT/uncached/$f" "$OUT/cached/$f" || d2="DIFFER ($(cmp -l "$OUT/uncached/$f" "$OUT/cached/$f" | wc -l | tr -d ' ') bytes)"
  echo "$f: uncached vs uncached2 $d1; uncached vs cached $d2"
  if [ "$d1" = same ] && [ "$d2" != same ]; then
    # Which sections differ (Mach-O): size per section, then the __TEXT,__text contents.
    diff <(size -m "$OUT/uncached/$f") <(size -m "$OUT/cached/$f") | head -20
    for s in __text __const __cstring; do
      a=$(otool -s __TEXT "$s" "$OUT/uncached/$f" 2> /dev/null | shasum | cut -c1-16)
      c=$(otool -s __TEXT "$s" "$OUT/cached/$f" 2> /dev/null | shasum | cut -c1-16)
      echo "  __TEXT,$s: uncached $a cached $c"
    done
  fi
done
[ -n "$cache_dir" ] && echo "ThinLTO cache after: $(du -sh "$cache_dir" | cut -f1)"
restore cached
check_disk end
