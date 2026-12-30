#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Screen off during a cold start (issue #1583). On a Pixel Fold, turning the screen off 0.3 s after `am start` and
# waking it 10 s later left the HDR test pattern and the native buttons on screen, with no Qt UI, for good: Qt's
# window is a child window, shown while Qt is Suspended; Qt never exposes it again, so it never renders and never asks
# for its surface (display_density.cpp reexposeChildWindow repairs that). For each delay this script force-stops the
# app, starts MainActivity, waits <delay> ms, sends KEYCODE_SLEEP, waits 8 s, sends KEYCODE_WAKEUP, dismisses the
# keyguard, then waits up to 40 s for the UI node "OVT Studio" and one `OVT: QML root ready` line, and checks that
#   1. logcat has no FATAL EXCEPTION and no native Fatal signal of the app;
#   2. exactly one `OVT: QML root ready` line was logged;
#   3. uiautomator finds the node "OVT Studio" (the Qt UI, not the bare HDR test pattern behind it).
# A second pass (--nofix-delays) starts the app with `--ez ovt_no_expose_fix true`, which switches the repair off in
# debuggable builds: it shows whether the emulator reproduces the bug at all. Its results are printed as information
# and never fail the script: a run counts as the bug only when no QtTextureView/QtSurface exists under Qt's window
# (dumpsys activity top); if none shows it, a warning says that this run proves nothing. The summary also says how
# often the repair fired in the runs with it on.
#
#   tools/android/screen_off_launch.sh --out <dir> [--delays "ms ..."] [--nofix-delays "ms ..."]
#
# Needs an emulator or device that `adb` sees with the debug APK already installed (smoke.sh does that).
set -euo pipefail

PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
APP_TEXT="OVT Studio"
delays="200 300 500 700 1000"
nofix_delays="1000 1500"
out=""

while [ $# -gt 0 ]; do
  case "$1" in
    --out) out="$2"; shift 2 ;;
    --delays) delays="$2"; shift 2 ;;
    --nofix-delays) nofix_delays="$2"; shift 2 ;;
    *) echo "screen_off_launch.sh: unknown argument $1" >&2; exit 2 ;;
  esac
done
[ -n "$out" ] || { echo "usage: screen_off_launch.sh --out <dir> [--delays \"ms ...\"] [--nofix-delays \"ms ...\"]" >&2; exit 2; }
mkdir -p "$out"

# The adb link helpers (#1759): adb_ready, adb_retry, note_link, lost_start, window_failed, redo_lost. A run during
# which the link dropped is "lost": neither ok nor failed, unless its log shows a crash. It is redone whole with the
# same delay, and more than 3 lost runs fail the script with the #1759 message.
# shellcheck source=tools/android/adb_link.sh
. "$(dirname "${BASH_SOURCE[0]}")/adb_link.sh"
adb_link_fail() { echo "FAIL: $* (screen off)" >&2; exit 1; }
adb_link_scope="in this script"
# The log checks ready_lines and activity_counts (shared with relaunch_race.sh).
# shellcheck source=tools/android/log_checks.sh
. "$(dirname "${BASH_SOURCE[0]}")/log_checks.sh"

failures=0
n=0
nofix_bugs=0
nofix_condition=0
nofix_runs=0
repairs=0
fix_runs=0

# The files in Qt's pipeline cache folder, one line, empty when there are none (the folder is not there when the cache is
# off). Only "no such folder" is tolerated, on the device side; a broken run-as or adb fails the caller.
pipeline_cache_files() {
  adb shell "run-as $PKG sh -c 'ls cache/qtpipelinecache-*/ 2>/dev/null || true'" | tr -d '\r' | tr '\n' ' '
}

# root_verdict <log>: the failures, as words for `bad`, of the roots and Activities in one run's log. Roots are counted
# per Activity (ready_lines, as in relaunch_race.sh): one root in each of two Activities is right only when the app
# recreated the first one itself, once, with #1652's recovery line (a stop before the first frame, here the screen
# going off; #1861). A second root in one Activity, a root of the old Activity after the new one was created, a second
# start, a second process or any other recreation fails. tools/tests/test_relaunch_race_checks.py runs it on saved logs.
root_verdict() {
  local log="$1" bad="" ready n p r u e
  ready="$(ready_lines < "$log")"
  if [ "$ready" != 1 ]; then bad="$bad qml-root-ready=$ready(want 1)"; fi
  read -r n p r u e <<< "$(activity_counts < "$log")"
  if [ "$n" -gt 1 ] || [ "$p" -gt 1 ]; then bad="$bad too-many-activities($n Activities started, $p processes; want 1 in 1)"; fi
  if [ "$r" -gt 1 ] || [ "$u" -gt 0 ]; then bad="$bad unexplained-recreation($r recreated, $u without the #1652 recovery line; want at most 1, with it)"; fi
  if [ "$e" -gt 0 ]; then bad="$bad unreadable-pid($e onCreate lines: logcat format changed?)"; fi
  echo "$bad"
}

# run_one <delay ms> <label: fix|nofix> [extra am start args...]
run_one() {
  local d="$1" label="$2"
  shift 2
  n=$((n + 1))
  if [ "$label" = nofix ]; then nofix_runs=$((nofix_runs + 1)); else fix_runs=$((fix_runs + 1)); fi
  local tag="$n-$label-$d"
  local log="$out/screenoff-$tag.logcat.txt"
  echo "== screen off $d ms after the start ($label)"
  adb_ready || { echo "FAIL: adb stayed offline for 60 s (the emulator dropped out; not a result)" >&2; exit 1; }
  adb_retry shell input keyevent KEYCODE_WAKEUP
  adb_retry shell wm dismiss-keyguard || true
  adb_retry shell am force-stop "$PKG"
  adb_retry logcat -c
  # From here to the last read, a failed adb call is never repeated (the delays are what is under test): it counts a
  # lost link, which makes the run lost, or it fails as before when the device still answers.
  local mark="$lost_links" wmark="$window_lost"
  adb shell am start "$@" -n "$ACTIVITY" > /dev/null || window_failed "$mark" "am start"
  sleep "$(awk -v ms="$d" 'BEGIN { printf "%.3f", ms / 1000 }')"
  adb shell input keyevent KEYCODE_SLEEP || window_failed "$mark" "KEYCODE_SLEEP"
  sleep 8
  adb shell input keyevent KEYCODE_WAKEUP || window_failed "$mark" "KEYCODE_WAKEUP"
  adb shell wm dismiss-keyguard || note_link

  local found=0 ready=0 deadline=$((SECONDS + 40))
  while [ "$SECONDS" -lt "$deadline" ]; do
    sleep 1
    adb shell uiautomator dump /sdcard/screenoff.xml > /dev/null 2>&1 || note_link
    adb pull /sdcard/screenoff.xml "$out/screenoff-$tag.xml" > /dev/null 2>&1 || note_link
    if grep -Fq "text=\"$APP_TEXT\"" "$out/screenoff-$tag.xml" 2> /dev/null ||
       grep -Fq "content-desc=\"$APP_TEXT\"" "$out/screenoff-$tag.xml" 2> /dev/null; then
      found=1
    fi
    # Counted on the device, so the poll moves a number instead of the whole log once a second (#1759). grep -c exits
    # 1 with a count of 0, so the link is checked on any failure.
    ready="$(adb shell "logcat -d | grep -c 'OVT: QML root ready'" 2> /dev/null | tr -d '\r')" || note_link
    case "$ready" in '' | *[!0-9]*) ready=0 ;; esac
    if [ "$found" = 1 ] && [ "$ready" -ge 1 ]; then
      break
    fi
  done
  sleep 2
  adb_retry logcat -d > "$log" 2> /dev/null || adb_link_fail "logcat could not be read (#1759; not a result)"
  # Whether Qt's window ever got its surface view: the bug is a window without one (QtQuickView > QtWindow > QtEditText).
  # An unreadable dumpsys must not read as "no surface view".
  local textures top="$out/screenoff-$tag.top.txt"
  adb_retry shell dumpsys activity top > "$top" 2> /dev/null || adb_link_fail "dumpsys activity top could not be read (#1759; not a result)"
  textures="$(grep -c 'QtTextureView\|QtSurface' "$top" || true)"

  local bad=""
  if grep -qE 'FATAL EXCEPTION|OVT-FATAL' "$log"; then bad="$bad crash(FATAL EXCEPTION)"; fi
  if grep -Eq "Fatal signal .*$PKG" "$log"; then bad="$bad crash(native)"; fi
  bad="$bad$(root_verdict "$log")"
  if [ "$found" != 1 ]; then bad="$bad no-frame(no \"$APP_TEXT\" node in 40 s)"; fi
  # (the view count shows that a view exists, not that its surface is valid)
  # uiautomator finds the node through Qt's accessibility tree even when nothing is drawn (#1651), so the surface view
  # is the evidence that Qt draws: a run without one is the bug, whatever else it printed.
  if [ "$textures" = 0 ]; then bad="$bad no-qt-surface-view(QtTextureView/QtSurface missing under Qt's window)"; fi

  # Qt's automatic pipeline cache is off (#1386): it must create no lock or cache file. Debuggable builds only (run-as).
  local cache_files
  if ! cache_files="$(pipeline_cache_files)"; then
    cache_files=""
    note_link
    [ "$lost_links" != "$mark" ] || { echo "FAIL: run-as failed while listing Qt's cache folder (not a result)" >&2; exit 1; }
  fi
  if [ "$label" = fix ] && [ -n "$cache_files" ]; then
    bad="$bad pipeline-cache-files($cache_files; on a phone: clear the app's data first)"
  fi
  # A run that lost its link is redone only when nothing but what the drop can explain is wrong, never a crash, a
  # missing surface view or cache files. A drop in the polls can only hide the UI node; no root in the full log read
  # after the wait is waived only when the link was lost inside the timed window (window_failed).
  local rest="$bad"
  rest="${rest//" no-frame(no \"$APP_TEXT\" node in 40 s)"/}"
  if [ "$window_lost" != "$wmark" ]; then rest="${rest//" qml-root-ready=0(want 1)"/}"; fi
  if [ "$lost_links" != "$mark" ] && [ -z "$rest" ]; then
    lost_start "screen off ($label) after $d ms"
    if [ "$label" = nofix ]; then nofix_runs=$((nofix_runs - 1)); else fix_runs=$((fix_runs - 1)); fi
    run_lost=1
    return 0
  fi

  local stops reexposed would
  stops="$(grep -c 'OVT: diag onStop' "$log" || true)"
  reexposed="$(grep -c 'never exposed; hiding and showing it once' "$log" || true)"
  would="$(grep -c 'repair off, so it stays that way' "$log" || true)"
  echo "onStop lines=$stops, child window re-exposed=$reexposed, would have been repaired=$would, Qt surface views=$textures"
  if [ "$label" = nofix ] && [ "$would" -gt 0 ]; then nofix_condition=$((nofix_condition + 1)); fi
  if [ "$label" = fix ]; then repairs=$((repairs + reexposed)); fi

  if [ -n "$bad" ]; then
    adb exec-out screencap -p > "$out/screenoff-$tag.png" 2> /dev/null || true
    if [ "$label" = fix ]; then
      echo "FAIL ($label) after $d ms:$bad"
      failures=$((failures + 1))
      echo "---- missing: UI node found=$found, QML root ready lines=$ready ----"
      grep -E 'OVT: (diag|lifecycle|Qt started|QML root|a child window)|OVT_QT|QtView|QtWindow|createSurface' "$log" | cut -c1-230 | tail -n 60 || true
    elif [ "$textures" = 0 ]; then
      nofix_bugs=$((nofix_bugs + 1))
      echo "info: repair off, after $d ms:$bad, no Qt surface view (the bug; never fails the job)"
    else
      echo "info: repair off, after $d ms:$bad, but Qt has a surface view (not the bug; never fails the job)"
    fi
  else
    if grep -q 'recreating the Activity (#1652)' "$log"; then
      echo "ok ($label) after $d ms (UI found; the app recreated the Activity once with the #1652 recovery, one QML root each)"
    else
      echo "ok ($label) after $d ms (UI found, one QML root)"
    fi
  fi
}

# run-as must work (debuggable build), or an empty cache listing would mean nothing.
adb_ready || { echo "FAIL: adb stayed offline for 60 s (the emulator dropped out; not a result)" >&2; exit 1; }
boot_id="$(adb shell cat /proc/sys/kernel/random/boot_id | tr -d '\r')"
adb shell "run-as $PKG true" > /dev/null 2>&1 || { echo "FAIL: run-as $PKG does not work (not a debuggable build?)" >&2; exit 1; }
# Start from empty app data on an emulator: cache files left by an older build on a reused emulator must not fail the
# cache check. Never on a real phone (its app data is not ours to wipe): there a leftover file fails with a hint.
# API 31+ emulator images set ro.boot.qemu, older ones ro.kernel.qemu.
qemu="$(adb shell getprop ro.boot.qemu | tr -d '\r')"
[ "$qemu" = 1 ] || qemu="$(adb shell getprop ro.kernel.qemu | tr -d '\r')"
if [ "$qemu" = 1 ]; then
  adb shell pm clear "$PKG" > /dev/null
  echo "app data cleared (emulator)"
else
  echo "app data kept (not an emulator): a leftover Qt cache file will fail the run"
fi

for d in $delays; do redo_lost run_one "$d" fix; done
for d in $nofix_delays; do redo_lost run_one "$d" nofix --ez ovt_no_expose_fix true; done
echo "screen off: $lost_starts run(s) lost to a dropped adb link and redone, $lost_links adb calls found the link down (#1759)"

echo "screen off: the repair fired $repairs times in $fix_runs runs with it on"
echo "screen off: with the repair off, the bug's condition (a child window never exposed) occurred in $nofix_condition of $nofix_runs runs, and no Qt surface view showed in $nofix_bugs"
if [ "$nofix_condition" = 0 ]; then
  echo "::warning::screen_off_launch.sh: the bug's condition did not occur with the repair off, so this run says nothing about the repair (the emulator may not reproduce it)"
fi
[ "$failures" = 0 ] || { echo "screen off: $failures run(s) with the repair on failed" >&2; exit 1; }
echo "screen off: all runs with the repair on ok"
