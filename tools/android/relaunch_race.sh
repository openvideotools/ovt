#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Relaunch race on a cold start (issue #1464). `adb install -r` makes SystemUI relaunch the app with a CLEAR_TASK
# intent a few hundred ms after our own start, so MainActivity is finished and recreated in the same process while
# Qt is still starting. This script reproduces that: for each delay it force-stops the app, starts MainActivity,
# waits <delay> ms, starts it again with --activity-clear-task, and then checks that
#   1. logcat has no FATAL EXCEPTION and no native Fatal signal of the app;
#   2. exactly one `OVT: QML root ready` line was logged;
#   3. a frame was drawn after the last start: uiautomator finds the node "OVT Studio" (the Qt UI, not the bare
#      HDR test pattern behind it) within 30 s.
#
#   tools/android/relaunch_race.sh --out <dir> [--delays "100 200 260 280 300 300 320 340 360 400"]
#
# Needs an emulator or device that `adb` sees with the debug APK already installed (smoke.sh does that).
# The output directory receives race-<n>-<delay>.logcat.txt and race-<n>-<delay>.xml per run (n counts the runs).
# The delays sweep around 300 ms: the unfixed build failed only at 300 ms on the emulator (#1478), and SystemUI
# relaunched after about 280 ms on a Pixel Fold. For every run the script prints whether the fix's log lines
# ("not creating the Qt view", "destroyed before Qt started") appeared, i.e. whether the race really fired, and
# a count at the end. A run where it did not fire passes the checks but proves nothing; it does not fail the script.

set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="100 200 260 280 300 300 320 340 360 400"
out=""

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --delays) delays="$2"; shift 2 ;;
    *) echo "relaunch_race.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: relaunch_race.sh --out <dir> [--delays \"ms ms ...\"]" >&2; exit 2; }
mkdir -p "$out"

failures=0
n=0
fired=0
for d in $delays; do
  n=$((n + 1))
  tag="$n-$d"
  echo "== relaunch race, second start after $d ms"
  adb shell am force-stop "$PKG"
  adb logcat -c
  adb shell am start -n "$ACTIVITY" > /dev/null
  sleep "$(awk -v ms="$d" 'BEGIN { printf "%.3f", ms / 1000 }')"
  adb shell am start --activity-clear-task -n "$ACTIVITY" > /dev/null

  found=0
  for _ in $(seq 1 30); do
    sleep 1
    adb shell uiautomator dump /sdcard/race.xml > /dev/null 2>&1 || true
    adb pull /sdcard/race.xml "$out/race-$tag.xml" > /dev/null 2>&1 || true
    if grep -Fq "text=\"$APP_TEXT\"" "$out/race-$tag.xml" 2> /dev/null ||
       grep -Fq "content-desc=\"$APP_TEXT\"" "$out/race-$tag.xml" 2> /dev/null; then
      found=1
      break
    fi
  done
  sleep 2
  adb logcat -d > "$out/race-$tag.logcat.txt" 2>&1 || true
  log="$out/race-$tag.logcat.txt"

  fix_lines="$(grep -E 'OVT: (not creating the Qt view|destroyed before Qt started)' "$log" | sed 's/^[0-9: .-]* [VDIWEF] [^:]*: //' | tr '\n' ';' || true)"
  if [ -n "$fix_lines" ]; then
    fired=$((fired + 1))
    echo "race fired in run $tag: $fix_lines"
  else
    echo "race did not fire in run $tag (neither fix log line)"
  fi
  bad=""
  if grep -qE 'FATAL EXCEPTION|OVT-FATAL' "$log"; then bad="$bad crash(FATAL EXCEPTION)"; fi
  if grep -Eq "Fatal signal .*$PKG" "$log"; then bad="$bad crash(native)"; fi
  ready="$(grep -c 'OVT: QML root ready' "$log" || true)"
  if [ "$ready" != 1 ]; then bad="$bad qml-root-ready=$ready(want 1)"; fi
  if [ "$found" != 1 ]; then bad="$bad no-frame(no \"$APP_TEXT\" node in 30 s)"; fi

  if [ -n "$bad" ]; then
    echo "FAIL after $d ms:$bad"
    grep -E 'OVT|FATAL|NullPointer|no frame drawn|ActivityTaskManager.*(START|finish)|Qt' "$log" | grep -v 'AndroidRuntime\|uiautomator' | tail -n 80 || true
    failures=$((failures + 1))
  else
    echo "ok after $d ms (one QML root, UI found)"
  fi
done

echo "relaunch race: the race fired in $fired of $n runs"
[ "$failures" = 0 ] || { echo "relaunch race: $failures delay(s) failed" >&2; exit 1; }
echo "relaunch race: all delays ok"
