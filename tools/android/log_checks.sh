# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Log checks shared by relaunch_race.sh and screen_off_launch.sh, moved unchanged from relaunch_race.sh (#1861).
# Each reads a logcat dump on stdin; tools/tests/test_relaunch_race_checks.py tests them on saved excerpts.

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
