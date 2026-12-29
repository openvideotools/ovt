#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Relaunch race on a cold start (issue #1464). `adb install -r` makes SystemUI relaunch the app with a CLEAR_TASK
# intent a few hundred ms after our own start, so MainActivity is finished and recreated in the same process while
# Qt is still starting. This script reproduces that: for each delay it force-stops the app, starts MainActivity,
# waits <delay> ms, starts it again with --activity-clear-task, and then checks (within a 40 s wait for the UI node and
# the app's "QML root ready" line; a slow emulator is not a failure) that
#   1. logcat has no FATAL EXCEPTION and no native Fatal signal of the app;
#   2. every Activity made at most one QML root, the last one exactly one (see ready_lines: one root in each of two
#      Activities is correct when the first came before the last Activity was created, a second root in any Activity
#      fails), and the last Activity's window drew a first frame (`OVT: first Qt frame`);
#   3. a frame was drawn after the last start: uiautomator finds the node "OVT Studio" (the Qt UI, not the bare
#      HDR test pattern behind it).
# When the wait runs out it prints what was missing and the last OVT lines.
#
#   tools/android/relaunch_race.sh --out <dir> [--delays "ms ..."] [--nofix-delays "ms ..."]
#
# Needs an emulator or device that `adb` sees with the debug APK already installed (smoke.sh does that).
# The output directory receives race-<n>-<label>-<delay>.logcat.txt and .xml per run (n counts the runs).
# The delays sweep 200 to 380 ms (the first Activity has not attached its Qt view yet) and 600 to 1400 ms (it has: the
# Pixel Fold relaunch of #1561 came 0.12 s after "Qt started, attaching"; fixed by #1647/#1650, so any failure in the
# late runs is a regression). The unfixed build failed at 300 ms on the emulator (#1478) and SystemUI relaunched
# after about 280 ms on a Pixel Fold. For every run the script prints whether the second start made a second
# Activity (if not: "no race", the run is no evidence either way) and whether the fix's log lines appeared (the fix
# window was reached). The end line gives how many fix runs reached it, with a warning, not a failure, when it is 0.
# A second pass (--nofix-delays) starts the app with `--ez ovt_no_race_fix true`, which switches the fix off in
# debuggable builds, to show what it changes. Its results are printed as information and never fail the script.

set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="200 260 300 340 360 380 600 800 1000 1200 1400"
nofix_delays="300 360"
out=""

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --delays) delays="$2"; shift 2 ;;
    --nofix-delays) nofix_delays="$2"; shift 2 ;;
    *) echo "relaunch_race.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: relaunch_race.sh --out <dir> [--delays \"ms ms ...\"]" >&2; exit 2; }
mkdir -p "$out"

# The adb link helpers (#1759): adb_ready, adb_retry, note_link, lost_start. A run during which the link dropped is
# "lost": neither ok nor failed, unless its log shows a crash. It is redone whole with the same delay, and more than 3
# lost runs fail the script with the #1759 message.
# shellcheck source=tools/android/adb_link.sh
. "$(dirname "${BASH_SOURCE[0]}")/adb_link.sh"
adb_link_fail() { echo "FAIL: $* (relaunch race)" >&2; exit 1; }
adb_link_scope="in this script"

# How many roots this log shows, from a logcat dump on stdin. Every Activity logs `QML root status READY receiver=<id>
# current=true destroyed=false` once for its root and, after an async read, one `QML root ready` line. A relaunch after
# the first Activity was already ready (the late delays) makes one root in each of two Activities, which is correct, but
# ONLY when the first root came before the last Activity's `lifecycle onCreate`: a first root that appears after that line
# means the relaunch raced the first Activity, as #1478 did. (The boundary is the last onCreate and not a marker logged
# by the script: `adb shell log` runs some tens of ms before the second Activity exists, and on the Fold a first root
# turned READY in that gap in 11 of 60 tries, each with one root per Activity.) Exception (#1712): a first root that
# comes after that line is not late when the app ignored it: the very next status line of the same receiver is `QML root
# status READY ignored, receiver=<same id> is finishing (#1712)`. It still counts as a root of its Activity.
# Prints 0 when the last Activity (the id of the last `diag Qt view created` or `Qt started, attaching` line) has no root yet or no title line was
# logged, 1 when it has exactly one and nothing is wrong, and more than 1 when ANY Activity made a second root, an
# earlier Activity's root came after the last onCreate, or there are more title lines than roots. Grouped by the
# receiver id, not by position.
ready_lines() {
  awk '
    /(diag Qt view created|Qt started, attaching the QtQuickView) id=/ { match($0, /id=[0-9a-f]+/); last = substr($0, RSTART + 3, RLENGTH - 3) }
    /OVT: lifecycle onCreate/ { delete before; for (i in roots) before[i] = 1 }
    # A READY the app ignores (#1712) is not a late root: the very next status line of the same receiver is its
    # "READY ignored, receiver=<id> is finishing (#1712)" line. It still counts as a root of that Activity below.
    pending != "" && /receiver=/ {
      match($0, /receiver=[0-9a-f]+/); next_id = substr($0, RSTART + 9, RLENGTH - 9)
      if (next_id == pending && $0 ~ /READY ignored, receiver=[0-9a-f]+ is finishing \(#1712\)/) ignored[pending] = 1
      if (next_id == pending) pending = ""
    }
    /QML root status READY receiver=/ && /current=true destroyed=false/ {
      match($0, /receiver=[0-9a-f]+/); pending = substr($0, RSTART + 9, RLENGTH - 9); roots[pending]++
    }
    /OVT: QML root ready/ { titles++ }
    END {
      max = 0; ids = 0; late = 0
      for (i in roots) {
        ids++; if (roots[i] > max) max = roots[i]
        if (i != last && !(i in before) && !(i in ignored)) late = 1
      }
      if (max > 1) print max
      else if (late) print 2
      else if (titles > ids) print titles
      else if (titles == 0) print 0
      else print roots[last] + 0
    }'
}

# "<n> <p> <r> <u> <e>" from a logcat dump on stdin:
#   n = the Activities started by the script's two `am start`s (the `lifecycle onCreate recreated=false` lines),
#   p = how many processes logged an onCreate,
#   r = the Activities the app recreated itself (`recreated=true`),
#   u = how many of those had no #1652 line (`recreating the Activity`) since the onCreate before them,
#   e = onCreate lines whose process id could not be read (another logcat format), which must fail, never pass.
# A relaunch makes two Activities in one process. The caller fails on n > 2, p > 1, r > 1, u > 0 or e > 0: a third
# Activity or a second process (a silent restart) could otherwise pass behind the last-onCreate boundary of ready_lines.
# One recreation by #1652's recovery from a lost scene graph is allowed, and only with its own log line.
activity_counts() {
  awk '
    /OVT: the Qt window lost its scene graph before its first frame, recreating the Activity/ { recreating = 1 }
    /OVT: lifecycle onCreate/ {
      pid = ""
      for (i = 1; i <= NF; i++) if ($i ~ /^[0-9][0-9]:[0-9][0-9]:[0-9][0-9]\.[0-9]+$/) { pid = $(i + 1); break }
      if (pid ~ /^[0-9]+$/) pids[pid] = 1; else e++
      if ($0 ~ /recreated=true/) { r++; if (!recreating) u++ } else n++
      recreating = 0
    }
    END { p = 0; for (i in pids) p++; print n + 0, p, r + 0, u + 0, e + 0 }'
}

# The `OVT: first Qt frame` lines (logged by OvtQtSurface when Qt's window swaps its first frame on the surface it
# received) since the last Activity was created: 0 means the last Activity's root never drew, whatever else it logged.
frame_lines() {
  awk '/OVT: lifecycle onCreate/ { n = 0 } /OVT: first Qt frame/ { n++ } END { print n + 0 }'
}

# Android shows "Android App Compatibility" (a system dialog, package android) over a debuggable app whose native libraries are
# not 16 KB aligned, which is the case on a 16 KB-page phone such as the Pixel Fold; uiautomator then sees only that dialog and
# never the app's node. Presses its OK button (not "Don't Show Again", which would change the phone's settings), from the
# dump already taken. It changes nothing in the checks: the "OVT Studio" node and the ready lines are still required.
dismiss_compat_dialog() { # <window dump> <the run's lost_links mark>
  local xml="$1" mark="$2" bounds
  grep -Fq 'text="Android App Compatibility"' "$xml" 2> /dev/null || return 0
  bounds="$(grep -o 'text="OK"[^>]*bounds="\[[0-9]*,[0-9]*\]\[[0-9]*,[0-9]*\]"' "$xml" | grep -o '\[[0-9]*,[0-9]*\]\[[0-9]*,[0-9]*\]' | head -n 1 || true)"
  [ -n "$bounds" ] || return 0
  local x1 y1 x2 y2
  read -r x1 y1 x2 y2 <<< "$(echo "$bounds" | tr -c '0-9' ' ')"
  adb shell input tap $(((x1 + x2) / 2)) $(((y1 + y2) / 2)) || window_failed "$mark" "the tap on the compatibility dialog's OK"
  echo "pressed OK on the Android App Compatibility dialog"
}

# The failures of one run, as words for `bad` (empty = ok), from the run's log file and whether the UI node was found.
# Everything that can fail a run is here so that tools/tests/test_relaunch_race_checks.py runs the script's own verdict on
# saved logs: main's four checks (FATAL EXCEPTION, native crash, QML root ready != 1, no "OVT Studio" node) and the ones
# added for the late relaunch (no first Qt frame, too many Activities or processes, an unexplained recreation, an
# unreadable pid).
verdict() {
  local log="$1" found="$2" bad="" ready drawn n p r u e
  if grep -qE 'FATAL EXCEPTION|OVT-FATAL' "$log"; then bad="$bad crash(FATAL EXCEPTION)"; fi
  if grep -Eq "Fatal signal .*$PKG" "$log"; then bad="$bad crash(native)"; fi
  ready="$(ready_lines < "$log")"
  if [ "$ready" != 1 ]; then bad="$bad qml-root-ready=$ready(want 1)"; fi
  drawn="$(frame_lines < "$log")"
  if [ "$drawn" -lt 1 ]; then bad="$bad no-qt-frame(the last Activity logged no \"first Qt frame\")"; fi
  if [ "$found" != 1 ]; then bad="$bad no-frame(no \"$APP_TEXT\" node in 40 s)"; fi
  read -r n p r u e <<< "$(activity_counts < "$log")"
  if [ "$n" -gt 2 ] || [ "$p" -gt 1 ]; then bad="$bad too-many-activities($n Activities started, $p processes; want at most 2 in 1)"; fi
  if [ "$r" -gt 1 ] || [ "$u" -gt 0 ]; then bad="$bad unexplained-recreation($r recreated, $u without the #1652 recovery line; want at most 1, with it)"; fi
  if [ "$e" -gt 0 ]; then bad="$bad unreadable-pid($e onCreate lines: logcat format changed?)"; fi
  echo "$bad"
}

failures=0
n=0
fix_runs=0
fired=0

# poll_only <bad> <window: 0|1>: true when <bad> (verdict's words) holds nothing but what a dropped link can explain.
# A drop in the polls can only hide the UI node; the root and frame counts come from the full log read after the
# wait, so their absence is waived only when the link was lost inside the timed window (<window> = 1).
poll_only() {
  local rest="$1"
  rest="${rest//" no-frame(no \"$APP_TEXT\" node in 40 s)"/}"
  if [ "$2" = 1 ]; then
    rest="${rest//" qml-root-ready=0(want 1)"/}"
    rest="${rest//" no-qt-frame(the last Activity logged no \"first Qt frame\")"/}"
  fi
  [ -z "$rest" ]
}

# run_race <delay ms> <label: fix|nofix> [extra am start args...]
# A "fix" run counts: any failure fails the script. A "nofix" run (the fix switched off, debuggable builds) only
# prints what happened, as information. A lost run (see above) sets run_lost=1, and the caller redoes it.
run_race() {
  local d="$1" label="$2"
  shift 2
  n=$((n + 1))
  if [ "$label" = fix ]; then fix_runs=$((fix_runs + 1)); fi
  local tag="$n-$label-$d"
  local log="$out/race-$tag.logcat.txt"
  echo "== relaunch race ($label), second start after $d ms"
  adb_ready || { echo "FAIL: adb stayed offline for 60 s (the emulator dropped out; not a race result)" >&2; exit 1; }
  if [ -z "$boot_id" ]; then boot_id="$(adb shell cat /proc/sys/kernel/random/boot_id | tr -d '\r')"; fi
  adb_retry shell input keyevent KEYCODE_WAKEUP
  adb_retry shell wm dismiss-keyguard || true
  adb_retry shell am force-stop "$PKG"
  adb_retry logcat -c
  # From here to the last log read, a failed adb call is never repeated: it counts a lost link, which makes the run
  # lost, or it fails the run as before when the device still answers. The delay between the starts is unchanged.
  local mark="$lost_links" wmark="$window_lost"
  adb shell am start "$@" -n "$ACTIVITY" > /dev/null || window_failed "$mark" "the first am start"
  sleep "$(awk -v ms="$d" 'BEGIN { printf "%.3f", ms / 1000 }')"
  adb shell am start --activity-clear-task "$@" -n "$ACTIVITY" > /dev/null || window_failed "$mark" "the second am start"

  # Wait up to 40 s for the UI node AND the app's "QML root ready" line (logged after an async read, so it can come
  # after the UI is visible, most of all on a slow emulator): reading the log once was a false alarm (#1525).
  local found=0 ready=0 drawn=0 dump deadline=$((SECONDS + 40))
  while [ "$SECONDS" -lt "$deadline" ]; do
    sleep 1
    adb shell uiautomator dump /sdcard/race.xml > /dev/null 2>&1 || note_link
    adb pull /sdcard/race.xml "$out/race-$tag.xml" > /dev/null 2>&1 || note_link
    dismiss_compat_dialog "$out/race-$tag.xml" "$mark"
    if grep -Fq "text=\"$APP_TEXT\"" "$out/race-$tag.xml" 2> /dev/null ||
       grep -Fq "content-desc=\"$APP_TEXT\"" "$out/race-$tag.xml" 2> /dev/null; then
      found=1
    fi
    dump="$(adb logcat -d 2> /dev/null)" || { dump=""; note_link; }
    ready="$(ready_lines <<< "$dump")"
    drawn="$(frame_lines <<< "$dump")"
    if [ "$found" = 1 ] && [ "$ready" -ge 1 ] && [ "$drawn" -ge 1 ]; then
      break
    fi
  done
  sleep 3 # a second root, if there is one, announces itself in this time
  adb_retry logcat -d > "$log" 2> /dev/null || { echo "FAIL: logcat could not be read (#1759; not a race result)" >&2; exit 1; }

  local bad
  bad="$(verdict "$log" "$found")"
  # A run that lost its link is redone only when nothing but what the drop can explain is wrong (see poll_only): never
  # a crash, a second root, extra Activities or a recreation.
  local in_window=0
  if [ "$window_lost" != "$wmark" ]; then in_window=1; fi
  if [ "$lost_links" != "$mark" ] && poll_only "$bad" "$in_window"; then
    lost_start "relaunch race ($label) after $d ms"
    if [ "$label" = fix ]; then fix_runs=$((fix_runs - 1)); fi
    run_lost=1
    return 0
  fi
  ready="$(ready_lines < "$log")"
  local counts_r
  read -r _ _ counts_r _ _ <<< "$(activity_counts < "$log")"
  if [ "$counts_r" -ge 1 ]; then echo "recovery in run $tag: the app recreated the Activity $counts_r time(s) after a lost scene graph (#1652); the recreated Activity still needed its own root and frame"; fi

  # Did the second start make a second Activity, and did the fix's code run?
  local activities fix_lines
  activities="$(grep -c 'OVT: lifecycle onCreate' "$log" || true)"
  fix_lines="$(grep -E 'OVT: (not creating the Qt view|destroyed before Qt started|(pausing|stopping) before Qt started|stopped while another MainActivity is resumed)' "$log" | sed 's/^[0-9: .-]* [VDIWEF] [^:]*: //' | tr '\n' ';' || true)"
  if [ "$activities" -lt 2 ]; then
    echo "no race in run $tag: only $activities Activity was created (the second start merged into the first)"
  elif [ -n "$fix_lines" ]; then
    echo "fix window reached in run $tag: $fix_lines"
    if [ "$label" = fix ]; then fired=$((fired + 1)); fi
  else
    echo "fix window not reached in run $tag (two Activities, none of the fix log lines)"
  fi

  if [ -n "$bad" ]; then
    if [ "$found" != 1 ]; then
      # A picture and the window list, to tell a blank UI from a missing accessibility tree.
      adb exec-out screencap -p > "$out/race-$tag.png" 2> /dev/null || true
      adb shell dumpsys window windows > "$out/race-$tag.windows.txt" 2> /dev/null || true
      echo "---- windows of $PKG ----"
      grep -E "Window #|mHasSurface|isReadyForDisplay" "$out/race-$tag.windows.txt" | grep -A2 "$PKG" | head -n 12 || true
    fi
    if [ "$label" = fix ]; then
      echo "FAIL ($label) after $d ms:$bad"
      failures=$((failures + 1))
    else
      echo "info: fix off, after $d ms:$bad (expected on a build without the fix; never fails the job)"
    fi
    # What was missing and the last app lines: tells a slow emulator from a hang (#1525). Lifecycle and Qt state per
    # Activity, status callbacks with their receiver.
    echo "---- missing: UI node found=$found, QML root ready lines=$ready, Activities created=$activities ----"
    grep -E 'OVT: (diag|lifecycle|Qt started|QML root|not creating|destroyed before|(pausing|stopping) before|finish)|OVT_QT|ActivityTaskManager: START|FATAL|NullPointer|no frame drawn' "$log" |
      cut -c1-230 | tail -n 90 || true
  else
    echo "ok ($label) after $d ms (one QML root, UI found)"
  fi
}

for d in $delays; do redo_lost run_race "$d" fix; done
for d in $nofix_delays; do redo_lost run_race "$d" nofix --ez ovt_no_race_fix true; done

echo "relaunch race: $lost_starts run(s) lost to a dropped adb link and redone, $lost_links adb calls found the link down (#1759)"
echo "relaunch race: the fix window was reached in $fired of $fix_runs fix runs (a run that did not reach it passes the checks but proves nothing about the race)"
if [ "$fired" = 0 ]; then
  echo "::warning::relaunch_race.sh: no fix run reached the fix window, so this run says nothing about the relaunch race (slow runner or no second Activity)"
fi
[ "$failures" = 0 ] || { echo "relaunch race: $failures fix run(s) failed" >&2; exit 1; }
echo "relaunch race: all fix runs ok"
