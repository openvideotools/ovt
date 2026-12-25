#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Free-form window resize without Activity recreation (WI-0.054 acceptance tests 1 and 3; chapter 13 §13.4.7).
# Starts the debug APK in a free-form window, resizes it, then checks logcat:
#   1. exactly one `OVT: lifecycle onCreate` line (no recreation), and it says count=1;
#   2. automatic mode: a new `OVT: window resized to` line after each of the two resizes, with two different sizes
#      (MainActivity.onConfigurationChanged saw both); manual mode: at least one such line;
#   3. no FATAL EXCEPTION and no native Fatal signal of the app.
#
#   tools/android/freeform_resize.sh --out <dir> [--manual <seconds>] [--serial <adb serial>]
#
# Emulator (acceptance test 3): start it with `-feature FreeformWindowManagement`; the script switches on
# enable_freeform_support, starts the app with `--windowingMode 5` and resizes the task twice with `am task resize`, to
# two sizes above the manifest minimum (800x600 dp) at the device's density. If the display is too small for both, it
# overrides the display size with `wm size` before the app starts. On exit, also after a failure, it resets the display
# size and puts both settings back to their earlier values.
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
# Last "<w>x<h>" of `wm size` / `wm density` output (the override line comes after the physical one).
wm_value() { adb shell wm "$1" | tr -d '\r' | sed -n 's/.*: *//p' | tail -n 1; }

min_w_dp=800 # android:minWidth / minHeight of the activity layout in AndroidManifest.xml
min_h_dp=600
step_dp=80
size_override=0
saved_freeform=""
saved_resizable=""
# Puts back what this script changed on the device, also after a failure: other tests on the same emulator (the
# WI-A.400 divider drag) fail with free-form windows or forced resizability left on.
# shellcheck disable=SC2317,SC2329 # called by cleanup
restore_setting() {
  if [ "$2" = "null" ] || [ -z "$2" ]; then
    adb shell settings delete global "$1" > /dev/null 2>&1 || true
  else
    adb shell settings put global "$1" "$2" || true
  fi
}
# shellcheck disable=SC2317,SC2329 # called by the EXIT trap
cleanup() {
  if [ "$size_override" -eq 1 ]; then adb shell wm size reset || true; fi
  if [ -n "$saved_freeform" ]; then restore_setting enable_freeform_support "$saved_freeform"; fi
  if [ -n "$saved_resizable" ]; then restore_setting force_resizable_activities "$saved_resizable"; fi
}
trap cleanup EXIT
if [ "$manual" -eq 0 ]; then
  saved_freeform="$(adb shell settings get global enable_freeform_support | tr -d '\r')"
  saved_resizable="$(adb shell settings get global force_resizable_activities | tr -d '\r')"
  adb shell settings put global enable_freeform_support 1
  adb shell settings put global force_resizable_activities 1
  density="$(wm_value density)"
  screen="$(wm_value size)"
  screen_w="${screen%x*}"
  screen_h="${screen#*x}"
  px() { echo $(((($1) * density + 159) / 160)); }
  min_w="$(px "$min_w_dp")"
  min_h="$(px "$min_h_dp")"
  step="$(px "$step_dp")"
  margin="$(px 40)"
  # Two sizes, each above the minimum, the second one step larger in both directions.
  size_a="$((min_w + step)) $((min_h + step))"
  size_b="$((min_w + 2 * step)) $((min_h + 2 * step))"
  need_w="$((min_w + 2 * step + 2 * margin))"
  need_h="$((min_h + 2 * step + 2 * margin))"
  echo "density $density, display ${screen_w}x${screen_h} px, minimum ${min_w}x${min_h} px" | tee "$out/resize.txt"
  if [ "$screen_w" -lt "$need_w" ] || [ "$screen_h" -lt "$need_h" ]; then
    big_w=$((screen_w > need_w ? screen_w : need_w))
    big_h=$((screen_h > need_h ? screen_h : need_h))
    echo "display too small for two sizes above the minimum: wm size ${big_w}x${big_h}" | tee -a "$out/resize.txt"
    adb shell wm size "${big_w}x${big_h}"
    size_override=1
    sleep 2
  fi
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
  seen="$(adb logcat -d 2> /dev/null | grep -c 'OVT: window resized to' || true)"
  for size in "$size_a" "$size_b"; do
    read -r w h <<< "$size"
    bounds="$margin $margin $((margin + w)) $((margin + h))"
    # shellcheck disable=SC2086 # the bounds are four separate arguments
    reply="$(adb shell am task resize "$task" $bounds 2>&1 | tr -d '\r')"
    echo "am task resize $task $bounds: ${reply:-ok}" | tee -a "$out/resize.txt"
    if grep -qi "error\|unknown\|usage" <<< "$reply"; then
      echo "FAIL: 'am task resize' is not available here; rerun with --manual 30 and resize by hand" >&2
      exit 1
    fi
    now="$seen"
    for _ in $(seq 1 20); do
      now="$(adb logcat -d 2> /dev/null | grep -c 'OVT: window resized to' || true)"
      [ "$now" -gt "$seen" ] && break
      sleep 0.5
    done
    if [ "$now" -le "$seen" ]; then
      echo "FAIL: no 'window resized' line after resizing to ${w}x${h} px" >&2
      exit 1
    fi
    seen="$now"
  done
fi
sleep 1
adb logcat -d > "$out/freeform-logcat.txt" 2>&1 || true

fail=0
creates="$(grep -c 'OVT: lifecycle onCreate' "$out/freeform-logcat.txt" || true)"
resizes="$(grep -c 'OVT: window resized to' "$out/freeform-logcat.txt" || true)"
sizes="$(sed -n 's/.*OVT: window resized to \([0-9]*x[0-9]*\) dp.*/\1/p' "$out/freeform-logcat.txt" | sort -u | wc -l | tr -d ' ')"
want=1
[ "$manual" -gt 0 ] || want=2
echo "onCreate lines: $creates (want 1); resize lines: $resizes, distinct sizes: $sizes (want >= $want)"
grep 'OVT: lifecycle onCreate' "$out/freeform-logcat.txt" | sed 's/config=.*//' || true
grep 'OVT: window resized to' "$out/freeform-logcat.txt" || true
[ "$creates" -eq 1 ] || { echo "FAIL: the Activity was recreated (or never started)" >&2; fail=1; }
grep -q 'OVT: lifecycle onCreate count=1 ' "$out/freeform-logcat.txt" || { echo "FAIL: onCreate count is not 1" >&2; fail=1; }
if [ "$resizes" -lt "$want" ] || [ "$sizes" -lt "$want" ]; then
  echo "FAIL: fewer than $want different window sizes reached onConfigurationChanged" >&2
  fail=1
fi
if grep -q "$PKG\|ovt" <<< "$(grep -A3 -E "FATAL EXCEPTION|Fatal signal" "$out/freeform-logcat.txt" || true)"; then
  echo "FAIL: the app crashed (see $out/freeform-logcat.txt)" >&2
  fail=1
fi
[ "$fail" -eq 0 ] && echo "PASS: resized without recreation"
exit "$fail"
