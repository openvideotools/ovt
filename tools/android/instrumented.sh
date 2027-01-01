#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Runs the instrumentation test classes of tools/android/instrumented_classes.txt on the connected emulator (issue
# #1464): installs the app and test APKs, runs `am instrument`, and fails when a test fails, when the app crashes,
# and when fewer tests ran than there are classes (a skipped or empty run is not a pass).
#
#   tools/android/instrumented.sh --apk <app.apk> --test-apk <androidTest.apk> --out <dir> [--classes <file>] [--sources <dir>]
#                                 [--stall-dumps] [--arg <key> <value>]... [--timeout <s>]
#
# --arg values cannot contain spaces or shell characters (the detached run of #1759 sends one command string).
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
#
# Issue #1759: `am instrument -w` runs detached in the guest (setsid), writing to a file there, and the host polls that
# file, so a dropped adb transport or a restarted adb server no longer ends the run. The run fails, as before, when it
# ends with no result line, a crash, FAILURES or too few tests, and also when: the result files of an earlier run cannot
# be removed first; the guest rebooted (its boot_id changed); the guest process ended with no exit mark of this run
# (killed: an adbd restart takes it along despite setsid, as measured on the Mini's emulator, #1759); the device stays
# unreachable for 180 s; or the run is still going after --timeout seconds (default 1800), which prints the test running.
#
# Issue #1989: a line `<class>#<method>` in the classes file is one test that runs in an `am instrument` call (and so an
# app process) of its own, before the rest; the call with the other classes leaves it out (-e notClass). Its class must
# also be listed, so the class's other tests still run. Each such call has its own --out subdirectory (alone-<n>), must
# run at least one test, and fails the script as any run does, after the other call has run too.
set -euo pipefail
orig_args=("$@")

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
method="" # internal (#1989): the one <class>#<method> this call runs
user_args=()
run_cap=1800 unreachable_cap="${OVT_INSTR_UNREACHABLE_S:-180}" poll_s="${OVT_INSTR_POLL_S:-5}" pid_grace=30 run_error=0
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
    --timeout) run_cap="$2"; shift 2 ;;
    --method) method="$2"; classes_given=1; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
if [ ! -f "$apk" ] || [ ! -f "$test_apk" ] || [ -z "$out" ]; then
  echo "usage: --apk A --test-apk T --out DIR [--classes FILE] [--sources DIR]" >&2
  exit 2
fi
mkdir -p "$out"

wanted="$(grep -Ev '^[[:space:]]*(#|$)' "$classes" | tr -d '\r' || true)"
alone="$(printf '%s\n' "$wanted" | grep -F '#' || true)"
wanted="$(printf '%s\n' "$wanted" | grep -vF '#' || true)"
if [ -n "$method" ]; then
  wanted="$method" alone=""
fi
while IFS= read -r m; do
  [ -z "$m" ] || grep -Fxq "${m%%#*}" <<< "$wanted" ||
    { echo "::error::$m runs alone, but its class ${m%%#*} is not listed in $(basename "$classes")"; exit 1; }
done <<< "$alone"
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

# #1989: each <class>#<method> line first, in a call of its own; a failed one fails the script after the other call.
alone_failed=0 not_args=()
if [ -n "$alone" ]; then
  n=0
  while IFS= read -r m; do
    n=$((n + 1))
    echo "== #1989: $m alone, in its own instrumentation call (out: $out/alone-$n)"
    # < /dev/null: the inner call's adb shell would otherwise read the rest of this loop's lines, and the loop ended
    # after the first method (WI-A.464 added the second one).
    "$0" "${orig_args[@]}" --method "$m" --out "$out/alone-$n" < /dev/null || alone_failed=1
  done <<< "$alone"
  lines="$(printf '%s\n' "$alone" | grep -c . || true)"
  [ "$n" -eq "$lines" ] ||
    { echo "::error::#1989: $n of the $lines <class>#<method> lines ran in a call of their own"; exit 1; }
  not_args=(-e notClass "$(printf '%s\n' "$alone" | paste -sd, -)")
fi

# TEMPORARY (#1989 proof 2; reverted before the merge): AT1 alone 24 more times, each in a new process of the same
# boot, alternating the GL uniform cache: odd runs keep libplacebo's skip (control), even runs push every uniform (the
# fix). Each run's result, suspect count and diag line go to the job log; these runs never fail the job.
if [ -n "$alone" ]; then
  at1="$(printf '%s\n' "$alone" | grep -F 'SiblingSurfaceTest#at1' | head -n 1)"
  [ -n "$at1" ] || { echo "::error::#1989 repeat: no AT1 line"; exit 1; }
  for i in $(seq 1 24); do
    cache=$((i % 2))
    adb shell setprop debug.ovt.gl_uniform_cache "$cache" > /dev/null 2>&1 || true
    if "$0" "${orig_args[@]}" --method "$at1" --out "$out/repeat-$i" < /dev/null > "$out/repeat-$i.log" 2>&1; then
      result=pass
    else
      result=fail
    fi
    suspect="$(grep -c ' suspect ' "$out/repeat-$i/instrumentation-logcat.txt" 2> /dev/null || true)"
    echo "#1989 REPEAT $i cache=$cache $result suspect=${suspect:-0}"
    grep -o 'diag{.*' "$out/repeat-$i/instrumentation-logcat.txt" 2> /dev/null | sort -u | head -n 1 | cut -c1-2400 |
      sed "s/^/#1989 REPEAT $i /" || true
  done
  adb shell setprop debug.ovt.gl_uniform_cache 0 > /dev/null 2>&1 || true
fi

adb wait-for-device
adb install -r -t "$apk" > /dev/null
adb install -r -t "$test_apk" > /dev/null
runner="$(adb shell pm list instrumentation | tr -d '\r' | sed -n 's/^instrumentation:\([^ ]*\) .*/\1/p' | head -n 1)"
[ -n "$runner" ] || { echo "::error::no instrumentation runner installed"; exit 1; }

# Runs `am instrument -w` detached in the guest and waits for it (#1759); leaves its output in instrumentation.txt.
guest=/data/local/tmp/ovt-instrumentation
run_detached() {
  local word cmd started last_seen state boot code alive cleaned token
  # The command is sent as one string to the guest's shell, so every word must be plain (class names, keys, numbers).
  cmd="am instrument -w"
  for word in ${extra_args[@]+"${extra_args[@]}"} ${user_args[@]+"${user_args[@]}"} ${not_args[@]+"${not_args[@]}"} \
    -e class "$class_arg" "$runner"; do
    # '#' only inside a word (<class>#<method>): the guest's shell starts a comment only at a word's start.
    if ! [[ "$word" =~ ^[A-Za-z0-9_.,:=/+-][A-Za-z0-9_.,:=/+#-]*$ ]]; then
      echo "::error::instrumented.sh: '$word' cannot be passed to the detached run (#1759)"
      exit 1
    fi
    cmd="$cmd $word"
  done
  # #2061: SiblingSurfaceTest's embedded probe off before each call, so a call that died with it on (its finally and
  # @After never ran) cannot leave it on for the next one; debug.* properties last until the device reboots.
  limited 30 adb shell setprop debug.ovt.embedded_probe 0 > /dev/null 2>&1 || true
  limited 30 adb shell setprop debug.ovt.native_diag 0 > /dev/null 2>&1 || true  # #1989
  # A result file of an earlier run must not be read as this run's. The clean-up must answer "cleaned" with no file
  # left (once more after a wait if the link blipped); beyond that, every file carries this run's token.
  token="ovt-run-$(date +%s)-$$-$RANDOM"
  for _ in 1 2; do
    cleaned="$(limited 30 adb shell "rm -f $guest.txt $guest.done $guest.pid; ls $guest.txt $guest.done $guest.pid 2> /dev/null; echo cleaned" 2> /dev/null | tr -d '\r' || true)"
    [ "$cleaned" = cleaned ] && break
    limited 60 adb wait-for-device || true
  done
  if [ "$cleaned" != cleaned ]; then
    echo "::error::instrumented.sh: the result files of an earlier run could not be removed (answer: ${cleaned:-none}) (#1759)"
    exit 1
  fi
  boot="$(adb shell cat /proc/sys/kernel/random/boot_id | tr -d '\r')"
  adb shell "setsid sh -c 'echo $token \$\$ > $guest.pid; echo $token > $guest.txt; $cmd >> $guest.txt 2>&1; echo $token \$? > $guest.done' < /dev/null > /dev/null 2>&1 &"
  started="$(date +%s)" last_seen="$started"
  while :; do
    sleep "$poll_s"
    # One adb session per poll: boot id, whether the guest process is there (alive, gone, or nopid: no pid file of this
    # run yet), then the exit mark (or "running"). The process is checked BEFORE the mark is read, so a run that
    # writes its mark and exits between the two reads shows its mark; "gone" with no mark can only mean killed. An
    # exit mark or a pid without this run's token is not this run's.
    state="$(limited 30 adb shell "cat /proc/sys/kernel/random/boot_id; \
      p=\$(cat $guest.pid 2> /dev/null); case \"\$p\" in '$token '*) p=\${p#$token } ;; *) p= ;; esac; \
      if [ -z \"\$p\" ]; then echo nopid; elif [ -d /proc/\$p ]; then echo alive; else echo gone; fi; \
      d=\$(cat $guest.done 2> /dev/null); case \"\$d\" in '$token '*) echo \"\${d#$token }\" ;; *) echo running ;; esac" \
      2> /dev/null | tr -d '\r' || true)"
    if [ "$(printf '%s\n' "$state" | wc -l | tr -d ' ')" -lt 3 ]; then
      if [ $(($(date +%s) - last_seen)) -ge "$unreachable_cap" ]; then
        echo "::error::instrumented.sh: the device was unreachable for $unreachable_cap s during the instrumentation (#1759)"
        run_error=1
        break
      fi
      continue
    fi
    last_seen="$(date +%s)"
    alive="$(printf '%s\n' "$state" | sed -n 2p)" code="$(printf '%s\n' "$state" | sed -n 3p)"
    if [ "$(printf '%s\n' "$state" | sed -n 1p)" != "$boot" ]; then
      echo "::error::instrumented.sh: the guest rebooted during the instrumentation (its boot_id changed) (#1759)"
      run_error=1
      break
    fi
    if [ "$code" != running ]; then
      echo "instrumented.sh: am instrument ended in the guest with exit code $code after $(($(date +%s) - started)) s"
      break
    fi
    # No pid file of this run yet is allowed for the first $pid_grace s (a loaded emulator starts the shell late).
    if [ "$alive" = gone ] || { [ "$alive" = nopid ] && [ $(($(date +%s) - started)) -ge "$pid_grace" ]; }; then
      if [ "$alive" = gone ]; then
        echo "::error::instrumented.sh: am instrument's guest process is gone with no exit mark of this run (#1759)"
      else
        echo "::error::instrumented.sh: the guest run wrote no pid file of this run within $pid_grace s (#1759)"
      fi
      run_error=1
      break
    fi
    if [ $(($(date +%s) - started)) -ge "$run_cap" ]; then
      echo "::error::instrumented.sh: the instrumentation is still running after $run_cap s (--timeout); the test running:"
      grep 'TestRunner: started:' "$stream" | tail -n 1 | cut -c1-240 || echo "(no TestRunner line in the stream)"
      # The whole session that setsid started (its id is the shell's pid): the shell and am instrument under it.
      limited 30 adb shell "p=\$(cut -d' ' -f2 $guest.pid); pkill -s \$p || kill -- -\$p" > /dev/null 2>&1 || true
      run_error=1
      break
    fi
  done
  # Whatever the guest wrote, also after a failure above (then it has no result line, and the run fails below). Its
  # first line must be this run's token, which is then dropped.
  if ! limited 60 adb shell cat "$guest.txt" > "$out/instrumentation.raw.txt" 2> /dev/null; then
    limited 60 adb wait-for-device || true
    limited 60 adb shell cat "$guest.txt" > "$out/instrumentation.raw.txt" 2> /dev/null || true
  fi
  tr -d '\r' < "$out/instrumentation.raw.txt" > "$out/instrumentation.tok.txt"
  if [ "$(head -n 1 "$out/instrumentation.tok.txt")" = "$token" ]; then
    tail -n +2 "$out/instrumentation.tok.txt" > "$out/instrumentation.txt"
  else
    echo "::error::instrumented.sh: the guest's result file is missing or not this run's (#1759)"
    run_error=1
    : > "$out/instrumentation.txt"
  fi
  rm -f "$out/instrumentation.raw.txt" "$out/instrumentation.tok.txt"
  cat "$out/instrumentation.txt"
}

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
# Not a job of this shell: killing it at the end prints no "Terminated" line with the loop's source (which holds the
# words "stream restarted") into the job log.
disown "$streamer"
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
  disown "$watcher"
fi
# Also on an early exit (a stale result file, a word that cannot be passed): no stream or watcher is left running.
trap 'stop_stream; [ -z "$watcher" ] || kill "$watcher" 2> /dev/null || true' EXIT
run_detached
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
# #1968: the screenshots SiblingSurfaceTest took (sibling-<name>.png in the app's external files dir), pass or fail, so
# a failed pixel check can be seen; also SmokeTest's smoke-<name>.png (WI-1.577). Evidence only: a missing file or a failed pull changes nothing.
shots_dir="/sdcard/Android/data/${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}/files"
for shot in $(limited 30 adb shell "ls $shots_dir/sibling-*.png $shots_dir/smoke-*.png 2> /dev/null" 2> /dev/null | tr -d '\r'); do
  limited 30 adb pull "$shot" "$out/" > /dev/null 2>&1 || echo "::warning::could not pull $shot"
done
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

# #1989: the NATIVE diag's words (debug-only, AT1 sets debug.ovt.native_diag), pass or fail, so every run's job log
# has them without the artifact. One line per window surface; later readback lines repeat the same words.
grep -o 'diag{.*' "$out/instrumentation-logcat.txt" | sort -u | cut -c1-2400 | head -n 4 |
  sed 's/^/#1989 NATIVE /' || true

if grep -Eq 'FAILURES!!!|Process crashed|INSTRUMENTATION_FAILED|shortMsg=' "$out/instrumentation.txt" ||
  grep -q 'FATAL EXCEPTION' "$out/instrumentation-logcat.txt"; then
  echo "::error::instrumentation tests failed or the app crashed"
  grep -E 'FATAL EXCEPTION|OVT: (lifecycle|destroyed)' "$out/instrumentation-logcat.txt" | tail -n 30 || true
  # A native crash: its signal, thread and backtrace, so the job log names the cause without the artifact.
  grep -E 'Fatal signal|Abort message|F DEBUG|F libc' "$out/instrumentation-logcat.txt" | cut -c1-300 | head -n 60 || true
  exit 1
fi
# #1759: a failure the detached run found (cap, reboot, lost process, unreachable device) fails even with an OK line.
[ "$run_error" = 0 ] || exit 1
ran="$(sed -nE 's/^OK \(([0-9]+) tests?\)/\1/p' "$out/instrumentation.txt" | tail -n 1)"  # -E: BSD sed has no \?
if [ -z "$ran" ] || [ "$ran" -lt "$count" ]; then
  echo "::error::$count test classes were listed but '${ran:-no}' tests ran (a skipped or empty run is not a pass)"
  exit 1
fi
echo "instrumentation: $ran tests passed"
if [ "$alone_failed" = 1 ]; then
  echo "::error::a test that runs alone (#1989) failed: see the alone-<n> output above"
  exit 1
fi
