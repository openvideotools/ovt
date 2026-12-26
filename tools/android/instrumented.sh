#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Runs the instrumentation test classes of tools/android/instrumented_classes.txt on the connected emulator (issue
# #1464): installs the app and test APKs, runs `am instrument`, and fails when a test fails, when the app crashes,
# and when fewer tests ran than there are classes (a skipped or empty run is not a pass).
#
#   tools/android/instrumented.sh --apk <app.apk> --test-apk <androidTest.apk> --out <dir> [--classes <file>] [--sources <dir>]
#                                 [--stall-dumps] [--arg <key> <value>]...
#
# --classes FILE runs only that file's classes; the check that every test class is listed (in the classes file or
# instrumented_excluded.txt) applies only to the default classes file. --arg passes `-e <key> <value>` to
# `am instrument` (for example ovt.recreations 40).
#
# --stall-dumps (issue #1673): a test that logs "OVT: stall: holding" (the tests' -e ovt.stallHoldMs, passed here as
# 30 s) gets the native and Java stacks of every thread of the still-running app process, in stall-threads-<n>.txt.
# debuggerd needs root: adb root is asked once before the tests (a userdebug emulator grants it), and adb unroot
# once after them. The stacks are evidence only; the stalled test still fails.
set -euo pipefail

# `timeout S CMD...`, also on macOS, which has no timeout(1) (the Mac Mini runs this script too).
limited() {
  local seconds="$1"
  shift
  if command -v timeout > /dev/null 2>&1; then
    timeout "$seconds" "$@"
  else
    perl -e 'alarm shift; exec @ARGV or exit 127' "$seconds" "$@"
  fi
}

stall_dumps=0
classes_given=0
user_args=()
apk="" test_apk="" out="" classes="$(dirname "$0")/instrumented_classes.txt" excluded="$(dirname "$0")/instrumented_excluded.txt"
sources="$(dirname "$0")/../../android/app/src/androidTest"
while [ $# -gt 0 ]; do
  case "$1" in
    --apk) apk="$2"; shift 2 ;;
    --test-apk) test_apk="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    --classes) classes="$2"; classes_given=1; shift 2 ;;
    --sources) sources="$2"; shift 2 ;;
    --stall-dumps) stall_dumps=1; shift ;;
    --arg) user_args+=(-e "$2" "$3"); shift 3 ;;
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
# A --classes file is a chosen subset (a local or Mini run of one class), so the check is for the default file only.
unlisted=0
[ "$classes_given" = 1 ] && echo "instrumented.sh: --classes given, so the listing check is skipped"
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
done < <([ "$classes_given" = 1 ] || grep -rl '@RunWith' "$sources" --include='*.kt' --include='*.java')
[ "$unlisted" = 0 ] || exit 1

adb wait-for-device
adb install -r -t "$apk" > /dev/null
adb install -r -t "$test_apk" > /dev/null
runner="$(adb shell pm list instrumentation | tr -d '\r' | sed -n 's/^instrumentation:\([^ ]*\) .*/\1/p' | head -n 1)"
[ -n "$runner" ] || { echo "::error::no instrumentation runner installed"; exit 1; }

extra_args=()
watcher="" rooted=0
if [ "$stall_dumps" = 1 ]; then
  # Root first: adb root restarts adbd, which would cut a running `am instrument -w` off.
  if limited 60 adb root > /dev/null 2>&1 && limited 30 adb wait-for-device; then
    extra_args=(-e ovt.stallHoldMs 30000) rooted=1
  else
    echo "::warning::--stall-dumps: adb root failed, so no thread stacks (the tests run as usual)"
  fi
fi

echo "== instrumentation: $class_arg ($count classes) via $runner"
adb logcat -c
if [ "${#extra_args[@]}" -gt 0 ]; then
  # Every 2 s: a new "OVT: stall: holding" line gets one dump of the app's threads (the test holds for 30 s).
  (
    seen=0
    while sleep 2; do
      n="$(adb logcat -d 2> /dev/null | grep -c 'OVT: stall: holding' || true)"
      [ "$n" -gt "$seen" ] || continue
      seen="$n"
      pkg="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
      pkg_pid="$(adb shell pidof "$pkg" 2> /dev/null | tr -d '\r' | awk '{print $1}' || true)"
      [ -n "$pkg_pid" ] || continue
      {
        echo "== stall $n, pid $pkg_pid, $(date -u +%H:%M:%S)"
        limited 60 adb shell debuggerd -b "$pkg_pid" 2>&1 || true
        limited 60 adb shell debuggerd -j "$pkg_pid" 2>&1 || true
      } | tr -d '\r' > "$out/stall-threads-$n.txt"
      echo "instrumented.sh: stacks of stall $n in $out/stall-threads-$n.txt"
    done
  ) &
  watcher=$!
fi
set +e
adb shell am instrument -w ${extra_args[@]+"${extra_args[@]}"} ${user_args[@]+"${user_args[@]}"} -e class "$class_arg" "$runner" 2>&1 | tr -d '\r' |
  tee "$out/instrumentation.txt"
set -e
if [ -n "$watcher" ]; then kill "$watcher" 2> /dev/null || true; fi
adb logcat -d > "$out/instrumentation-logcat.txt" 2>&1 || true
if [ "$rooted" = 1 ]; then
  # Back to a shell adbd, so that the scripts after this one (screen_off_launch.sh, relaunch_race.sh) run as on main.
  { limited 60 adb unroot > /dev/null 2>&1 && limited 30 adb wait-for-device; } ||
    echo "::warning::--stall-dumps: adb unroot failed; later adb commands run as root"
fi

# The order of events, pass or fail (StartupRecreationTest logs OVT_STARTUP_TEST lines; MainActivity the OVT: ones).
echo "---- event order (instrumentation logcat) ----"
grep -E 'OVT_STARTUP_TEST|OVT: (lifecycle|Qt started|finish|destroyed)|FATAL EXCEPTION' "$out/instrumentation-logcat.txt" |
  cut -c1-240 | tail -n 60 || true

if grep -Eq 'FAILURES!!!|Process crashed|INSTRUMENTATION_FAILED|shortMsg=' "$out/instrumentation.txt" ||
  grep -q 'FATAL EXCEPTION' "$out/instrumentation-logcat.txt"; then
  echo "::error::instrumentation tests failed or the app crashed"
  grep -E 'FATAL EXCEPTION|OVT: (lifecycle|destroyed)' "$out/instrumentation-logcat.txt" | tail -n 30 || true
  # A native crash: its signal, thread and backtrace, so the job log names the cause without the artifact.
  grep -E 'Fatal signal|Abort message|F DEBUG|F libc' "$out/instrumentation-logcat.txt" | cut -c1-300 | head -n 60 || true
  exit 1
fi
ran="$(sed -nE 's/^OK \(([0-9]+) tests?\)/\1/p' "$out/instrumentation.txt" | tail -n 1)"  # -E: BSD sed has no \?
if [ -z "$ran" ] || [ "$ran" -lt "$count" ]; then
  echo "::error::$count test classes were listed but '${ran:-no}' tests ran (a skipped or empty run is not a pass)"
  exit 1
fi
echo "instrumentation: $ran tests passed"
