# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# The emulator's adb link helpers (#1759), sourced by smoke.sh, relaunch_race.sh and screen_off_launch.sh. The caller
# defines adb_link_fail MESSAGE (print and exit non-zero), may set boot_id once the guest is up (a reboot is then
# caught) and may set adb_link_scope (the words after "lost to a dropped adb link", default "in this step"). Notes are
# prefixed with the script's name.
adb_link_name="$(basename "$0" .sh)"
adb_link_scope="in this step"

# adb_ready: waits up to 60 s for the device to answer. The emulator's link can drop out for a moment ("adb: device
# offline"), which `set -e` turned into an exit 1 with no message; a device that stays offline fails with its own
# message in the caller, not as a verdict on the app.
adb_ready() {
  for _ in $(seq 1 30); do
    if adb shell true > /dev/null 2>&1; then return 0; fi
    sleep 2
  done
  adb devices || true
  return 1
}

# adb_retry ARGS... (#1759): runs `adb ARGS`; when that fails, waits for the link with adb_ready and runs it once more.
# The emulator's link drops out now and then (8 of 238 runs from 12-25 to 12-27, always while logcat was being read),
# and `set -e` or an empty log file then turned the drop into a verdict on the app. It wraps only reads and commands
# whose repeat changes nothing (logcat -d / -c, setprop, force-stop), never `am start`: see lost_start. The guest's log
# buffer survives the drop, so a real failure fails again on the second run.
# The guest must not have rebooted (that would empty the log): a new boot_id fails with its own message. Notes go to
# fd 3 (the script's stdout), because callers often redirect the command's own output into a file.
exec 3>&1
lost_links=0
boot_id=""
adb_retry() {
  if adb "$@"; then return 0; fi
  if adb shell true > /dev/null 2>&1; then
    echo "$adb_link_name: 'adb $*' failed with the device answering; running it once more" >&3
  else
    lost_links=$((lost_links + 1))
    echo "$adb_link_name: the adb link dropped during 'adb $*'; waiting up to 60 s for it (#1759)" >&3
    if ! adb_ready >&3 2>&1; then
      { adb_link_fail "the emulator's adb went offline during 'adb $*' and stayed offline for 60 s (#1759; not an app result)"; } >&3 2>&1
    fi
  fi
  adb_boot_check "'adb $*' failed"
  adb "$@"
}

# adb_boot_check WHAT: with boot_id set, fails when the guest rebooted (its log is gone) or its boot_id can't be read
# after WHAT.
adb_boot_check() {
  [ -n "$boot_id" ] || return 0
  local now
  now="$(adb shell cat /proc/sys/kernel/random/boot_id 2> /dev/null | tr -d '\r')" || now=""
  if [ -z "$now" ]; then
    { adb_link_fail "the guest's boot_id could not be read after $1 (#1759; not an app result)"; } >&3 2>&1
  elif [ "$now" != "$boot_id" ]; then
    { adb_link_fail "the guest rebooted after $1 (#1759; its log is gone, so this is not an app result)"; } >&3 2>&1
  fi
}

# note_link: after an adb call that failed on its own (one that is never repeated, such as `am start`, or a poll),
# counts a lost link when the adb server no longer has the device online. `adb get-state` asks the host's server only.
# Its text decides, not its exit status: some adb versions print "offline" and exit 0.
note_link() {
  local state
  state="$(adb get-state 2> /dev/null)" || state=""
  if [ "$state" != device ]; then lost_links=$((lost_links + 1)); fi
}

# device_grep PATTERN (#1759): greps the device's whole log for PATTERN (grep -q, basic regex) on the device, so only a
# status word crosses the link instead of the log. Returns 0 on a match and 1 on none; a grep error (status 2, such as
# a bad pattern) fails with the pattern named. An adb call that fails, or
# whose answer has no status word, is no "no match": it counts as a lost poll (lost_polls, and in lost_links, so the
# start it belongs to is lost, see lost_start) and returns 2. PATTERN must not hold a double quote.
lost_polls=0
device_grep() {
  local said
  said="$(adb shell "logcat -d | grep -q \"$1\"; echo ovt-grep=\$?" 2> /dev/null | tr -d '\r')" || said=""
  case "$said" in
    *ovt-grep=0*) return 0 ;;
    *ovt-grep=1*) return 1 ;;
    *ovt-grep=2*)
      { adb_link_fail "grep on the device failed (status 2) for the pattern \"$1\" (a test bug)"; } >&3 2>&1 ;;
  esac
  lost_polls=$((lost_polls + 1))
  lost_links=$((lost_links + 1))
  echo "$adb_link_name: a log poll got no answer from the device (lost poll $lost_polls; #1759)" >&3
  return 2
}

# adb_steady (#1759): before a lost start is redone, waits until the link has answered 5 times in a row, 1 s apart,
# within 90 s, asking the adb server to reconnect a device it holds offline. Drops come in bursts (job 164234029735:
# four, 8 s apart, while the guest was still busy after its boot), so a redo right after the link came back ran into
# the next drop. The guest must not have rebooted.
adb_steady() {
  local good=0
  for _ in $(seq 1 90); do
    if [ "$(adb get-state 2> /dev/null)" != device ]; then adb reconnect offline > /dev/null 2>&1 || true; fi
    if adb shell true > /dev/null 2>&1; then good=$((good + 1)); else good=0; fi
    if [ "$good" -ge 5 ]; then
      adb_boot_check "the link dropped"
      return 0
    fi
    sleep 1
  done
  adb devices >&3 2>&1 || true
  { adb_link_fail "the emulator's adb link did not stay up for 5 s within 90 s (#1759; not an app result)"; } >&3 2>&1
}

# redo_backoff (#1759): the pause before the redo of lost start n in this step (5, 15, then 30 s), after adb_steady.
# With at most 3 redos a step waits at most 50 s more, far inside the job's limit.
redo_backoff() {
  adb_steady
  local wait=30
  case "$lost_starts" in 1) wait=5 ;; 2) wait=15 ;; esac
  echo "$adb_link_name: the link is steady again; waiting $wait s before the redo (#1759)"
  sleep "$wait"
}

# A start during which the link dropped (any count in lost_links since its `am start`) proves nothing: its process may
# have died without a banner and the title may have come late. So it is neither ok nor stalled but "lost", unless its
# log shows a crash, which still fails. The caller then redoes the whole start (force-stop, logcat -c, start), so the
# full number of clean starts is judged. More than 3 lost starts (in adb_link_scope) fail with the #1759 message.
lost_starts=0
lost_start() { # $1: which start
  lost_starts=$((lost_starts + 1))
  echo "$1: lost (the adb link dropped during this start; neither ok nor stalled), redoing it (#1759)"
  [ "$lost_starts" -le 3 ] ||
    adb_link_fail "$lost_starts starts lost to a dropped adb link $adb_link_scope (#1759; not an app result)"
}

# window_failed <mark> <what>: a command inside a timed window (an `am start`, a key event) failed; never repeated,
# since a repeat would change the timing under test. With the link lost since <mark> (lost_links then) the try will
# count as lost; with the device answering it is a real failure, which `set -e` used to end with no message. A link
# lost here also raises window_lost: the app may never have been started (or put to sleep) as the test means, so even
# what the full log lacks proves nothing. A drop that hit only the polls leaves window_lost alone.
window_lost=0
window_failed() {
  local before="$lost_links"
  note_link
  if [ "$lost_links" != "$before" ]; then window_lost=$((window_lost + 1)); fi
  [ "$lost_links" != "$1" ] || adb_link_fail "$2 failed with the device answering"
}

# redo_lost CMD...: runs CMD until it leaves run_lost at 0. CMD sets run_lost=1 for a lost try (after lost_start) and
# returns 0. A flag, not a return status: a function called in a condition runs with `set -e` switched off.
run_lost=0
redo_lost() {
  while :; do
    run_lost=0
    "$@"
    [ "$run_lost" = 1 ] || return 0
  done
}
