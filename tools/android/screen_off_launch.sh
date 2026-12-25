#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Screen off during a cold start (issue #1561 follow-up). On a Pixel Fold, turning the screen off 0.3 s after
# `am start` and waking it 10 s later left the HDR test pattern and the native buttons on screen, with no Qt UI,
# for good: "QML root ready" is logged after the wake, but Qt's window never gets a surface or a first frame.
# For each delay this script force-stops the app, starts MainActivity, waits <delay> ms, sends KEYCODE_SLEEP,
# waits, sends KEYCODE_WAKEUP, dismisses the keyguard, then waits up to 40 s for the UI node "OVT Studio" and one
# `OVT: QML root ready` line. On a miss it prints the Qt view tree lines and the Qt window events.
#
#   tools/android/screen_off_launch.sh --out <dir> [--delays "ms ..."] [--strict]
#
# Without --strict (the default while the bug is open) a miss is printed as "info:" and never fails the script.
set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="200 300 500 1000"
out=""
strict=0

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --delays) delays="$2"; shift 2 ;;
    --strict) strict=1; shift ;;
    *) echo "screen_off_launch.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: screen_off_launch.sh --out <dir> [--delays \"ms ...\"] [--strict]" >&2; exit 2; }
mkdir -p "$out"

misses=0
n=0
for d in $delays; do
  n=$((n + 1))
  tag="$n-$d"
  echo "== screen off $d ms after the start"
  adb shell input keyevent KEYCODE_WAKEUP
  adb shell wm dismiss-keyguard || true
  adb shell am force-stop "$PKG"
  adb logcat -c
  adb shell am start -n "$ACTIVITY" > /dev/null
  sleep "$(awk -v ms="$d" 'BEGIN { printf "%.3f", ms / 1000 }')"
  adb shell input keyevent KEYCODE_SLEEP
  sleep 8
  adb shell input keyevent KEYCODE_WAKEUP
  adb shell wm dismiss-keyguard || true

  found=0
  ready=0
  deadline=$((SECONDS + 40))
  while [ "$SECONDS" -lt "$deadline" ]; do
    sleep 1
    adb shell uiautomator dump /sdcard/screenoff.xml > /dev/null 2>&1 || true
    adb pull /sdcard/screenoff.xml "$out/screenoff-$tag.xml" > /dev/null 2>&1 || true
    if grep -Fq "text=\"$APP_TEXT\"" "$out/screenoff-$tag.xml" 2> /dev/null ||
       grep -Fq "content-desc=\"$APP_TEXT\"" "$out/screenoff-$tag.xml" 2> /dev/null; then
      found=1
    fi
    ready="$(adb logcat -d 2> /dev/null | grep -c 'OVT: QML root ready' || true)"
    if [ "$found" = 1 ] && [ "$ready" -ge 1 ]; then
      break
    fi
  done
  adb logcat -d > "$out/screenoff-$tag.logcat.txt" 2>&1 || true
  activities="$(grep -c 'OVT: lifecycle onCreate' "$out/screenoff-$tag.logcat.txt" || true)"
  stops="$(grep -c 'OVT: diag onStop' "$out/screenoff-$tag.logcat.txt" || true)"

  if [ "$found" = 1 ] && [ "$ready" = 1 ]; then
    echo "ok after $d ms (UI found, one QML root; Activities=$activities, onStop lines=$stops)"
  else
    misses=$((misses + 1))
    adb exec-out screencap -p > "$out/screenoff-$tag.png" 2> /dev/null || true
    echo "info: no Qt UI after screen off at $d ms: UI node found=$found, QML root ready lines=$ready, Activities=$activities, onStop lines=$stops"
    grep -E 'OVT: (diag|lifecycle|Qt started|QML root)|OVT_QT|QtView|QtWindow|QtApp|createRootWindow|Surface|Texture' "$out/screenoff-$tag.logcat.txt" | cut -c1-260 | tail -n 60 || true
  fi
done

echo "screen off: $misses of $n runs showed no Qt UI"
if [ "$strict" = 1 ] && [ "$misses" != 0 ]; then
  exit 1
fi
