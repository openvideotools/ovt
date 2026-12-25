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
#   tools/android/relaunch_race.sh --out <dir> [--delays "100 200 250 300 300 300 350"]
#
# Needs an emulator or device that `adb` sees with the debug APK already installed (smoke.sh does that).
# The output directory receives race-<n>-<delay>.logcat.txt and race-<n>-<delay>.xml per run (n counts the runs).
# The 300 ms delay is listed three times: the first failing run on the emulator (#1478) failed only at 300 ms,
# close to the 280 ms SystemUI used on a Pixel Fold.

set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="100 200 250 300 300 300 350"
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

[ "$failures" = 0 ] || { echo "relaunch race: $failures delay(s) failed" >&2; exit 1; }
echo "relaunch race: all delays ok"
