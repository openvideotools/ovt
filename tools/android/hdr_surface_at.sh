#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-A.401b acceptance tests AT1-AT3 on one device (chapter 10 §10.4.3; chapter 14 §14.9.2): runs HdrSurfaceTest from
# the installed debug test APK, then prints one line per AT (PASS, FAIL or SKIPPED with the reason) and the logcat
# lines the ATs name, and writes the whole record to --out for docs/acceptance/wi/WI-A.401b.md. An AT that the
# device cannot run (AT1/AT3 on an SDR panel, AT2 on an HDR one) is SKIPPED, never PASS, so an SDR run cannot read
# as an HDR pass. AT1/AT3 pass only with a presented frame: where the GPU has no sampleable r16 (#1736) the frame is
# refused and they are SKIPPED "output path only", so an HDR display without EXT_texture_norm16 ends in FAIL (no AT
# passed) until the #1736 fallback lands.
#
#   tools/android/hdr_surface_at.sh [--serial <adb serial>] [--apk <app.apk> --test-apk <androidTest.apk>] [--out <dir>]
#
# Exit status: 0 when no AT failed and at least one passed; 1 otherwise; 2 on bad arguments.
set -euo pipefail

serial="" apk="" test_apk="" out="hdr-surface-at-$(date -u +%Y%m%dT%H%M%SZ)"
while [ $# -gt 0 ]; do
  case "$1" in
    --serial) serial="$2"; shift 2 ;;
    --apk) apk="$2"; shift 2 ;;
    --test-apk) test_apk="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if { [ -n "$apk" ] && [ -z "$test_apk" ]; } || { [ -z "$apk" ] && [ -n "$test_apk" ]; }; then
  echo "usage: give both --apk and --test-apk, or neither (the APKs are already installed)" >&2
  exit 2
fi
adb_() { if [ -n "$serial" ]; then adb -s "$serial" "$@"; else adb "$@"; fi; }
mkdir -p "$out"

adb_ wait-for-device
if [ -n "$apk" ]; then
  adb_ install -r -t "$apk" > /dev/null
  adb_ install -r -t "$test_apk" > /dev/null
fi
runner="$(adb_ shell pm list instrumentation | tr -d '\r' | sed -n 's/^instrumentation:\(org\.openvideotools\.[^ ]*\) .*/\1/p' | head -n 1)"
[ -n "$runner" ] || { echo "FAIL: the OVT debug test APK is not installed"; exit 1; }

{
  echo "date:    $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "device:  $(adb_ shell getprop ro.product.manufacturer | tr -d '\r') $(adb_ shell getprop ro.product.model | tr -d '\r')"
  echo "build:   $(adb_ shell getprop ro.build.fingerprint | tr -d '\r')"
  echo "abi:     $(adb_ shell getprop ro.product.cpu.abi | tr -d '\r')"
  echo "runner:  $runner"
} | tee "$out/device.txt"

# The log is streamed from before the first test to after the last: a `logcat -d` dump at the end is not enough,
# because each test clears the buffer in its @Before and logd may keep only a few KiB readable (the Mini's emulator
# kept about 23 KiB, run 1 of 12-27), so earlier AT lines would be gone by then.
adb_ logcat -c
adb_ logcat -v time > "$out/logcat.txt" 2>&1 &
logcat_pid=$!
trap 'kill "$logcat_pid" 2> /dev/null || true' EXIT
sleep 1
set +e
adb_ shell am instrument -w -e class org.openvideotools.studio.HdrSurfaceTest "$runner" 2>&1 | tr -d '\r' > "$out/instrumentation.txt"
set -e
sleep 2 # let the stream catch the last lines
kill "$logcat_pid" 2> /dev/null || true
wait "$logcat_pid" 2> /dev/null || true
trap - EXIT
tr -d '\r' < "$out/logcat.txt" > "$out/logcat.tmp" && mv "$out/logcat.tmp" "$out/logcat.txt"

# HdrSurfaceTest logs one `OVT_HDR_AT: AT<n> <PASS|FAIL|SKIPPED> <details>` line per AT (tag OVT_HDR_AT).
echo "---- result ----" | tee "$out/result.txt"
fails=0 passes=0
for at in AT1 AT2 AT3; do
  line="$({ grep -E "OVT_HDR_AT.*: $at (PASS|FAIL|SKIPPED)" "$out/logcat.txt" || true; } | tail -n 1 | sed -E 's/^.*OVT_HDR_AT[^:]*: //')"
  [ -n "$line" ] || line="$at FAIL missing: no OVT_HDR_AT result line in the streamed log (the test failed before it, or did not run; see instrumentation.txt)"
  case "$line" in
    "$at PASS"*) passes=$((passes + 1)) ;;
    "$at FAIL"*) fails=$((fails + 1)) ;;
  esac
  echo "$line" | tee -a "$out/result.txt"
done
if grep -Eq 'FAILURES!!!|Process crashed|INSTRUMENTATION_FAILED|shortMsg=' "$out/instrumentation.txt"; then
  fails=$((fails + 1))
  echo "instrumentation: FAILED (see $out/instrumentation.txt)" | tee -a "$out/result.txt"
fi
echo "---- logcat (OVT_HDR, RND-0050, NATIVE GL) ----" | tee -a "$out/result.txt"
grep -E 'OVT_HDR( |\()|RND-0050|NATIVE GL:|android_egl' "$out/logcat.txt" | tail -n 20 | tee -a "$out/result.txt" || true

if [ "$fails" -eq 0 ] && [ "$passes" -gt 0 ]; then
  echo "PASS ($passes passed, the rest skipped as listed; record in $out/)"
  exit 0
fi
if [ "$fails" -eq 0 ]; then
  echo "FAIL (no AT passed: every AT was skipped, see the reasons above; record in $out/)"
else
  echo "FAIL ($fails failed, $passes passed; record in $out/)"
fi
exit 1
