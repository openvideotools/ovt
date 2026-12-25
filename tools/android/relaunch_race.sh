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
#   tools/android/relaunch_race.sh --out <dir> [--delays "ms ..."] [--nofix-delays "ms ..."]
#
# Needs an emulator or device that `adb` sees with the debug APK already installed (smoke.sh does that).
# The output directory receives race-<n>-<delay>.logcat.txt and race-<n>-<delay>.xml per run (n counts the runs).
# The delays sweep 200 to 380 ms (the first Activity has not attached its Qt view yet) and 600 to 1400 ms (it has; the
# Pixel Fold relaunch of #1561 came 0.12 s after "Qt started, attaching"). Every run counts: the unfixed build failed only at 300 ms on the emulator (#1478), and SystemUI
# relaunched after about 280 ms on a Pixel Fold. For every run the script prints whether the fix's log lines
# ("not creating the Qt view", "destroyed before Qt started") appeared, i.e. whether the race really fired, and
# a count at the end. A run where it did not fire passes the checks but proves nothing; it does not fail the script.
# A second pass (--nofix-delays) starts the app with `--ez ovt_no_race_fix true`, which switches the fix off in
# debuggable builds, to show what it changes. Its results are printed but never fail the script.

set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="200 260 300 340 360 380 600 800 1000 1200 1400"
nofix_delays="300 360"
out=""

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --delays) delays="$2"; shift 2 ;;
    --nofix-delays) nofix_delays="$2"; shift 2 ;;
    *) echo "relaunch_race.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: relaunch_race.sh --out <dir> [--delays \"ms ms ...\"]" >&2; exit 2; }
mkdir -p "$out"

failures=0
n=0
fired=0

# run_race <delay ms> <label> <counts: 1|0> [extra am start args...]
run_race() {
  local d="$1" label="$2" counts="$3"
  shift 3
  n=$((n + 1))
  local tag="$n-$label-$d"
  echo "== relaunch race ($label), second start after $d ms"
  adb shell am force-stop "$PKG"
  adb logcat -c
  adb shell am start "$@" -n "$ACTIVITY" > /dev/null
  sleep "$(awk -v ms="$d" 'BEGIN { printf "%.3f", ms / 1000 }')"
  adb shell am start --activity-clear-task "$@" -n "$ACTIVITY" > /dev/null

  local found=0
  for _ in $(seq 1 25); do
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
  local log="$out/race-$tag.logcat.txt"
  adb logcat -d > "$log" 2>&1 || true

  local bad=""
  if [ "$found" != 1 ]; then
    # A picture and the window list, to tell a blank UI from a missing accessibility tree.
    adb exec-out screencap -p > "$out/race-$tag.png" 2> /dev/null || true
    adb shell dumpsys window windows > "$out/race-$tag.windows.txt" 2> /dev/null || true
    echo "---- windows of $PKG ----"
    grep -E "Window #|mHasSurface|isReadyForDisplay" "$out/race-$tag.windows.txt" | grep -A2 "$PKG" | head -n 12 || true
  fi
  local fix_lines
  fix_lines="$(grep -E 'OVT: (not creating the Qt view|destroyed before Qt started|pausing before Qt started|stopped while another MainActivity is resumed)' "$log" | sed 's/^[0-9: .-]* [VDIWEF] [^:]*: //' | tr '\n' ';' || true)"
  if [ -n "$fix_lines" ]; then
    echo "race fired in run $tag: $fix_lines"
    if [ "$counts" = 1 ]; then fired=$((fired + 1)); fi
  else
    echo "race did not fire in run $tag (neither fix log line)"
  fi
  if grep -qE 'FATAL EXCEPTION|OVT-FATAL' "$log"; then bad="$bad crash(FATAL EXCEPTION)"; fi
  if grep -Eq "Fatal signal .*$PKG" "$log"; then bad="$bad crash(native)"; fi
  local ready
  ready="$(grep -c 'OVT: QML root ready' "$log" || true)"
  if [ "$ready" != 1 ]; then bad="$bad qml-root-ready=$ready(want 1)"; fi
  if [ "$found" != 1 ]; then bad="$bad no-frame(no \"$APP_TEXT\" node in 25 s)"; fi

  if [ -n "$bad" ]; then
    echo "FAIL ($label) after $d ms:$bad"
    # The mechanism lines (#1464): lifecycle and Qt state per Activity, status callbacks with their receiver.
    grep -E 'OVT: (diag|lifecycle|Qt started|QML root|QtView|not creating|destroyed before|pausing before|finish)|OVT: .*(Welcome page|layout )|OVT_QT|ActivityTaskManager: START|FATAL|NullPointer|no frame drawn' "$log" |
      cut -c1-230 | tail -n 90 || true
    if [ "$counts" = 1 ]; then failures=$((failures + 1)); fi
  else
    echo "ok ($label) after $d ms (one QML root, UI found)"
  fi
}

for d in $delays; do run_race "$d" fix 1; done
for d in $nofix_delays; do run_race "$d" nofix 0 --ez ovt_no_race_fix true; done

echo "relaunch race: the race fired in $fired of $((n)) runs (counting the fix runs only)"
[ "$failures" = 0 ] || { echo "relaunch race: $failures delay(s) failed" >&2; exit 1; }
echo "relaunch race: all delays ok"
