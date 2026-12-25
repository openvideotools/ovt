#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Free-form window resize without Activity recreation (WI-0.054 acceptance tests 1 and 3; chapter 13 §13.4.7).
# Starts the debug APK in a free-form window, resizes it, then checks logcat:
#   1. exactly one `OVT: lifecycle onCreate` line (no recreation), and it says count=1;
#   2. at least one `OVT: window resized to` line (MainActivity.onConfigurationChanged saw the resize);
#   3. no FATAL EXCEPTION and no native Fatal signal of the app.
#
#   tools/android/freeform_resize.sh --out <dir> [--manual <seconds>] [--serial <adb serial>]
#
# Emulator (acceptance test 3): start it with `-feature FreeformWindowManagement`; the script switches on
# enable_freeform_support, starts the app with `--windowingMode 5` and resizes the task twice with `am task resize`.
# A Googlebook or Chromebook (acceptance test 1), or an emulator whose `am` has no task resize: pass --manual 30 and
# drag a window corner a few times within those 30 seconds. The app must be installed (smoke.sh, or `adb install`).
# The output directory receives freeform-logcat.txt.

set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
out=""
manual=0

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --manual) manual="$2"; shift 2 ;;
    --serial) export ANDROID_SERIAL="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: $0 --out <dir> [--manual <seconds>] [--serial <serial>]" >&2; exit 2; }
mkdir -p "$out"

adb shell input keyevent KEYCODE_WAKEUP > /dev/null 2>&1 || true
adb shell wm dismiss-keyguard > /dev/null 2>&1 || true
if [ "$manual" -eq 0 ]; then
  adb shell settings put global enable_freeform_support 1
  adb shell settings put global force_resizable_activities 1
fi
adb shell am force-stop "$PKG"
adb logcat -c
adb shell am start -W --windowingMode 5 -n "$ACTIVITY" > /dev/null

# Wait for the QML root, up to 40 s.
for _ in $(seq 1 80); do
  if grep -q "OVT: QML root ready" <<< "$(adb logcat -d 2> /dev/null)"; then break; fi
  sleep 0.5
done

if [ "$manual" -gt 0 ]; then
  echo "Resize the OVT Studio window now (drag a corner a few times); waiting ${manual} s."
  sleep "$manual"
else
  task="$(adb shell am stack list 2> /dev/null | tr -d '\r' | sed -n "/$PKG/{s/.*taskId=\([0-9]*\).*/\1/p;q;}")"
  [ -n "$task" ] || task="$(adb shell dumpsys activity activities | tr -d '\r' | sed -n "/Task{.*$PKG/{s/.*#\([0-9]*\).*/\1/p;q;}")"
  [ -n "$task" ] || { echo "FAIL: no task of $PKG (is the app installed?)" >&2; exit 1; }
  for bounds in "100 100 1300 900" "200 150 1000 1100"; do
    # shellcheck disable=SC2086 # the bounds are four separate arguments
    reply="$(adb shell am task resize "$task" $bounds 2>&1 | tr -d '\r')"
    echo "am task resize $task $bounds: ${reply:-ok}" | tee -a "$out/resize.txt"
    if grep -qi "error\|unknown\|usage" <<< "$reply"; then
      echo "FAIL: 'am task resize' is not available here; rerun with --manual 30 and resize by hand" >&2
      exit 1
    fi
    sleep 2
  done
fi
sleep 1
adb logcat -d > "$out/freeform-logcat.txt" 2>&1 || true

fail=0
creates="$(grep -c 'OVT: lifecycle onCreate' "$out/freeform-logcat.txt" || true)"
resizes="$(grep -c 'OVT: window resized to' "$out/freeform-logcat.txt" || true)"
echo "onCreate lines: $creates (want 1); resize lines: $resizes (want >= 1)"
grep 'OVT: lifecycle onCreate' "$out/freeform-logcat.txt" | sed 's/config=.*//' || true
grep 'OVT: window resized to' "$out/freeform-logcat.txt" || true
[ "$creates" -eq 1 ] || { echo "FAIL: the Activity was recreated (or never started)" >&2; fail=1; }
grep -q 'OVT: lifecycle onCreate count=1 ' "$out/freeform-logcat.txt" || { echo "FAIL: onCreate count is not 1" >&2; fail=1; }
[ "$resizes" -ge 1 ] || { echo "FAIL: no resize reached onConfigurationChanged" >&2; fail=1; }
if grep -q "$PKG\|ovt" <<< "$(grep -A3 -E "FATAL EXCEPTION|Fatal signal" "$out/freeform-logcat.txt" || true)"; then
  echo "FAIL: the app crashed (see $out/freeform-logcat.txt)" >&2
  fail=1
fi
[ "$fail" -eq 0 ] && echo "PASS: resized without recreation"
exit "$fail"
