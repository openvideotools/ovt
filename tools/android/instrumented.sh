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
#
# Issue #1759: the run's logcat is also streamed to the host (instrumentation-logcat.stream.txt), so that a lost adb
# link still leaves the log up to the cut; it is appended to instrumentation-logcat.txt when the final `adb logcat -d`
# fails. When `am instrument` ends with no result line, the job log records why the link went (adb's view of the device,
# a reconnect, the guest's uptime and adbd's, logd's and system_server's ages against the run's length, load, memory,
# the crash and kernel logs). Evidence only: such a run still fails.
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
# #1759: the host-side stream, started after adb root (an adbd restart would end it). When the link goes, adb logcat
# ends; it is started again with -T from the last line it wrote, so the stream goes on once the link is back (the line
# at that time can come twice). The stall watcher reads this file, so it opens no adb session of its own until a stall.
stream="$out/instrumentation-logcat.stream.txt"
: > "$stream"
(
  since=""
  while :; do
    if [ -n "$since" ]; then
      {
        echo "--------- stream restarted from $since (#1759)"
        adb logcat -v threadtime -T "$since" || true
      } >> "$stream" 2>&1
    else
      adb logcat -v threadtime >> "$stream" 2>&1 || true
    fi
    # adb logcat has ended here, so nothing writes the file while it is read.
    since="$(grep -Eo '^[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3}' "$stream" | tail -n 1 || true)"
    sleep 1
  done
) &
streamer=$!
# Stops the stream: the loop first, so that it starts no new adb logcat, then the adb logcat it ran.
stop_stream() {
  local kids
  kids="$(pgrep -P "$streamer" 2> /dev/null || true)"
  kill "$streamer" 2> /dev/null || true
  # shellcheck disable=SC2086 # one pid per word
  [ -z "$kids" ] || kill $kids 2> /dev/null || true
}
# The adb server's pid and start time, to tell after a lost link whether the server was restarted during the run.
adb_server() {
  local pid
  pid="$(pgrep -f 'adb .*fork-server' 2> /dev/null | head -n 1 || true)"
  if [ -n "$pid" ]; then ps -o pid=,lstart= -p "$pid" 2> /dev/null || echo "$pid"; else echo "none"; fi
}
server_at_start="$(adb_server)"
run_started="$(date +%s)"
if [ "${#extra_args[@]}" -gt 0 ]; then
  # Every 2 s: a new "OVT: stall: holding" line in the stream gets one dump of the app's threads (the test holds for
  # 30 s). Distinct lines are counted, because a restarted stream can repeat one.
  (
    seen=0
    while sleep 2; do
      n="$(grep 'OVT: stall: holding' "$stream" | sort -u | wc -l | tr -d ' ' || true)"
      [ "$n" -gt "$seen" ] || continue
      pkg="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
      pkg_pid="$(adb shell pidof "$pkg" 2> /dev/null | tr -d '\r' | awk '{print $1}' || true)"
      # Counted as seen only once the device answered, so a stall read from the stream while the link is down is
      # dumped on the next poll that reaches the device.
      [ -n "$pkg_pid" ] || continue
      seen="$n"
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
if ! limited 60 adb logcat -d > "$out/instrumentation-logcat.txt" 2>&1; then
  echo "::warning::adb logcat -d failed; the host-side stream is appended to instrumentation-logcat.txt (#1759)"
  # Appended, not copied over: keep whatever the failed dump did write.
  {
    echo "--------- host-side stream (#1759)"
    cat "$stream"
  } >> "$out/instrumentation-logcat.txt" || true
fi
stop_stream
# #1759: no result line at all (no OK, FAILURES!!! or INSTRUMENTATION_ line) means the adb link went during the run.
if ! grep -Eq '^OK \(|FAILURES!!!|INSTRUMENTATION_' "$out/instrumentation.txt"; then
  echo "::warning::am instrument ended with no result line after $(($(date +%s) - run_started)) s; checking the adb link (#1759)"
  {
    echo "== host adb server (pid, start): at the run's start $server_at_start; now $(adb_server)"
    echo "== host memory"
    if command -v free > /dev/null 2>&1; then free -m || true; else vm_stat 2> /dev/null | head -n 6 || true; fi
    echo "== host kernel log, last 40 lines"
    sudo -n dmesg 2> /dev/null | tail -n 40 || echo "(no dmesg without a password)"
    echo "== adb devices -l"
    limited 20 adb devices -l || true
    echo "== adb get-state"
    limited 20 adb get-state || true
    limited 20 adb reconnect || true
    if limited 60 adb wait-for-device; then
      echo "== guest /proc/uptime (s since the guest booted; the run started $(($(date +%s) - run_started)) s ago)"
      limited 20 adb shell cat /proc/uptime || true
      echo "== sys.boot_completed: $(limited 20 adb shell getprop sys.boot_completed || true)"
      # How long adbd, logd and system_server have run: shorter than the run means that one restarted during it.
      echo "== process ages (ETIME)"
      limited 20 adb shell ps -A -o PID,ETIME,NAME 2>&1 | grep -E 'ETIME|adbd|logd|system_server|lmkd' || true
      echo "== /proc/loadavg and memory"
      limited 20 adb shell cat /proc/loadavg || true
      limited 20 adb shell head -n 3 /proc/meminfo || true
      echo "== crash buffer, last 30 lines"
      limited 30 adb logcat -b crash -d 2>&1 | tail -n 30 || true
      echo "== kernel log, last 60 lines"
      limited 30 adb logcat -b kernel -d 2>&1 | tail -n 60 || true
    else
      echo "== the device did not come back within 60 s"
    fi
  } 2>&1 | tr -d '\r' | cut -c1-240
fi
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
