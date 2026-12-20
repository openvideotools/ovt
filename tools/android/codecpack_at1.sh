#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.053 acceptance test 1 on a booted emulator or device that `adb` can see (record the output in
# docs/acceptance/wi/WI-0.053.md):
#
#   tools/android/codecpack_at1.sh --app <foss debug app apk> --test <app androidTest apk> --pack <codecpackstub apk> \
#       --expect same|different --out <dir>
#
# It installs the app, its instrumentation APK and the sibling package, then runs CodecPackSiblingInstrumentedTest
# (android/app/src/androidTest), which asserts on ovt_plugins_list and ANA-PLG-0003 inside the app process:
# --expect same:      the sibling package is signed with the app's key; the stub is listed, no diagnostic.
# --expect different: signed with another key; ANA-PLG-0003, the pack's directory not on the search path, the stub
#                     not listed.
# Exit 0 only when the test passed AND printed its "OVT_AT1 <expect> PASS" logcat line (a skipped test is not a pass).
# The app and the pack are uninstalled first so the run starts clean.

set -euo pipefail

APP_PKG="org.openvideotools.studio.debug"
PACK_PKG="org.openvideotools.studio.debug.codecpack"
app="" test_apk="" pack="" expect="" out=""
while [ $# -gt 0 ]; do
  case "$1" in
    --app) app="$2"; shift 2 ;;
    --test) test_apk="$2"; shift 2 ;;
    --pack) pack="$2"; shift 2 ;;
    --expect) expect="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if [ -z "$app" ] || [ -z "$test_apk" ] || [ -z "$pack" ] || [ -z "$out" ] || { [ "$expect" != same ] && [ "$expect" != different ]; }; then
  echo "usage: $0 --app <apk> --test <androidTest apk> --pack <apk> --expect same|different --out <dir>" >&2
  exit 2
fi
mkdir -p "$out"

adb uninstall "$PACK_PKG" >/dev/null 2>&1 || true
adb uninstall "$APP_PKG.test" >/dev/null 2>&1 || true
adb uninstall "$APP_PKG" >/dev/null 2>&1 || true
adb install -r "$app"
adb install -r "$test_apk"
adb install -r "$pack"
adb logcat -c
adb shell am instrument -w -e class org.openvideotools.studio.CodecPackSiblingInstrumentedTest -e ovt.expect "$expect" \
  "$APP_PKG.test/androidx.test.runner.AndroidJUnitRunner" | tee "$out/instrument-$expect.txt"
adb logcat -d -s OVT OVT_AT1 >"$out/logcat-$expect.txt"
cat "$out/logcat-$expect.txt"

grep -q "^OK (1 test)" "$out/instrument-$expect.txt"
grep -q "OVT_AT1.*$expect PASS" "$out/logcat-$expect.txt"
echo "AT1 ($expect key): PASS"
