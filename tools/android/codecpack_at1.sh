#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# WI-0.053 acceptance test 1 on a booted emulator or device that `adb` can see (record the output in
# docs/acceptance/wi/WI-0.053.md):
#
#   tools/android/codecpack_at1.sh --app <foss debug app apk> --pack <codecpackstub apk> --expect same|different --out <dir>
#
# --expect same:      the sibling package is signed with the app's key; logcat (tag OVT) must show a
#                     "plugin path added" line for the pack's library directory and no ANA-PLG-0003.
# --expect different: the sibling package is signed with another key; logcat must show ANA-PLG-0003 and no
#                     "plugin path added" line for the pack's directory.
# Exit 0 only when the expectation holds. The app and the pack are uninstalled first so the run starts clean.

set -euo pipefail

APP_PKG="org.openvideotools.studio.debug"
PACK_PKG="org.openvideotools.studio.debug.codecpack"
app="" pack="" expect="" out=""
while [ $# -gt 0 ]; do
  case "$1" in
    --app) app="$2"; shift 2 ;;
    --pack) pack="$2"; shift 2 ;;
    --expect) expect="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if [ -z "$app" ] || [ -z "$pack" ] || [ -z "$out" ] || { [ "$expect" != same ] && [ "$expect" != different ]; }; then
  echo "usage: $0 --app <apk> --pack <apk> --expect same|different --out <dir>" >&2
  exit 2
fi
mkdir -p "$out"

adb uninstall "$PACK_PKG" >/dev/null 2>&1 || true
adb uninstall "$APP_PKG" >/dev/null 2>&1 || true
adb install -r "$app"
adb install -r "$pack"
adb logcat -c
adb shell am start -W -n "$APP_PKG/org.openvideotools.studio.MainActivity" >/dev/null
sleep 10
adb logcat -d -s OVT >"$out/logcat-$expect.txt"
cat "$out/logcat-$expect.txt"

added="$(grep -c "plugin path added: .*codecpack" "$out/logcat-$expect.txt" || true)"
rejected="$(grep -c "ANA-PLG-0003" "$out/logcat-$expect.txt" || true)"
echo "pack directory added: $added line(s); ANA-PLG-0003: $rejected line(s)"
if [ "$expect" = same ]; then
  [ "$added" -ge 1 ] && [ "$rejected" -eq 0 ]
else
  [ "$added" -eq 0 ] && [ "$rejected" -ge 1 ]
fi
echo "AT1 ($expect key): PASS"
