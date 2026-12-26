#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Runs the instrumentation test classes of tools/android/instrumented_classes.txt on the connected emulator (issue
# #1464): installs the app and test APKs, runs `am instrument`, and fails when a test fails, when the app crashes,
# and when fewer tests ran than there are classes (a skipped or empty run is not a pass).
#
#   tools/android/instrumented.sh --apk <app.apk> --test-apk <androidTest.apk> --out <dir> [--classes <file>] [--sources <dir>]
set -euo pipefail

apk="" test_apk="" out="" classes="$(dirname "$0")/instrumented_classes.txt" excluded="$(dirname "$0")/instrumented_excluded.txt"
sources="$(dirname "$0")/../../android/app/src/androidTest"
while [ $# -gt 0 ]; do
  case "$1" in
    --apk) apk="$2"; shift 2 ;;
    --test-apk) test_apk="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    --classes) classes="$2"; shift 2 ;;
    --sources) sources="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if [ ! -f "$apk" ] || [ ! -f "$test_apk" ] || [ -z "$out" ]; then
  echo "usage: --apk A --test-apk T --out DIR [--classes FILE] [--sources DIR]" >&2
  exit 2
fi
mkdir -p "$out"

wanted="$(grep -Ev '^[[:space:]]*(#|$)' "$classes" | tr -d '\r' || true)"
count="$(printf '%s\n' "$wanted" | grep -c . || true)"
[ "$count" -gt 0 ] || { echo "::error::no test classes in $classes"; exit 1; }
class_arg="$(printf '%s\n' "$wanted" | paste -sd, -)"

# Every test class (a file with @RunWith) must be listed in the classes file or, with a reason, in the excluded one.
unlisted=0
class_re='^[[:space:]]*((public|internal|open|abstract|final)[[:space:]]+)*class[[:space:]]+([A-Za-z0-9_]+)'
while IFS= read -r f; do
  pkg="$(sed -n 's/^package \([A-Za-z0-9_.]*\).*/\1/p' "$f" | head -n 1 | tr -d '\r')"
  names="$(sed -nE "s/$class_re.*/\3/p" "$f" | tr -d '\r')"
  if [ -z "$names" ]; then
    echo "::error::$f has @RunWith but no top-level class name was found"
    unlisted=1
  fi
  for name in $names; do
    full="$pkg.$name"
    if ! grep -Fxq "$full" <<< "$wanted" && ! awk -v c="$full" '$1 == c { found = 1 } END { exit !found }' "$excluded"; then
      echo "::error::$full is in neither $(basename "$classes") nor $(basename "$excluded") (add it, with a reason if excluded)"
      unlisted=1
    fi
  done
done < <(grep -rl '@RunWith' "$sources" --include='*.kt' --include='*.java')
[ "$unlisted" = 0 ] || exit 1

adb wait-for-device
adb install -r -t "$apk" > /dev/null
adb install -r -t "$test_apk" > /dev/null
runner="$(adb shell pm list instrumentation | tr -d '\r' | sed -n 's/^instrumentation:\([^ ]*\) .*/\1/p' | head -n 1)"
[ -n "$runner" ] || { echo "::error::no instrumentation runner installed"; exit 1; }

echo "== instrumentation: $class_arg ($count classes) via $runner"
adb logcat -c
set +e
adb shell am instrument -w -e class "$class_arg" "$runner" 2>&1 | tr -d '\r' | tee "$out/instrumentation.txt"
set -e
adb logcat -d > "$out/instrumentation-logcat.txt" 2>&1 || true

# The order of events, pass or fail (StartupRecreationTest logs OVT_STARTUP_TEST lines; MainActivity the OVT: ones).
echo "---- event order (instrumentation logcat) ----"
grep -E 'OVT_STARTUP_TEST|OVT: (lifecycle|Qt started|finish|destroyed)|FATAL EXCEPTION' "$out/instrumentation-logcat.txt" |
  cut -c1-240 | tail -n 60 || true

if grep -Eq 'FAILURES!!!|Process crashed|INSTRUMENTATION_FAILED|shortMsg=' "$out/instrumentation.txt" ||
  grep -q 'FATAL EXCEPTION' "$out/instrumentation-logcat.txt"; then
  echo "::error::instrumentation tests failed or the app crashed"
  grep -E 'FATAL EXCEPTION|OVT: (lifecycle|destroyed)' "$out/instrumentation-logcat.txt" | tail -n 30 || true
  exit 1
fi
ran="$(sed -nE 's/^OK \(([0-9]+) tests?\)/\1/p' "$out/instrumentation.txt" | tail -n 1)"  # -E: BSD sed has no \?
if [ -z "$ran" ] || [ "$ran" -lt "$count" ]; then
  echo "::error::$count test classes were listed but '${ran:-no}' tests ran (a skipped or empty run is not a pass)"
  exit 1
fi
echo "instrumentation: $ran tests passed"
