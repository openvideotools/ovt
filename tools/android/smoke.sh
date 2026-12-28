#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# Android emulator smoke test (chapter 13 §13.7.1 row android-emulator-smoke, WI-0.035). Runs against a booted
# emulator or device that `adb` can see; the CI job starts the emulator and calls this script.
#
#   tools/android/smoke.sh --apk <foss-x86_64.apk> --out <dir> [--cli <ovt>] [--sample <mini.mp4>] [--libdir <dir with libovt_core.so, libc++_shared.so, ...>] [--symbols <dir>[:<dir>...]]
#
# Checks, in order (any failure exits 1 after printing the logcat excerpt that explains it):
#   1. adb install of the APK and `am start` of MainActivity;
#   2. uiautomator dump contains a node with text "OVT Studio" (WI-0.050 acceptance test 2) and the process is alive;
#   3. the CLI is pushed to /data/local/tmp and `ovt --version` exits 0; `ovt info <sample>` exits 0 when this build
#      of the CLI has the `info` subcommand (see SPEC-ASSUMPTION below);
#   4. logcat has no `OVT-FATAL` line, no `FATAL EXCEPTION` and no native `Fatal signal` of the app;
#   5. the debug-only picture self-check of WI-A.403 (app/src/picture_selftest.cpp, setprop debug.ovt.picture_selftest)
#      runs acceptance tests AT1 and AT2 in the app and both print result=PASS. If the emulator cannot create the
#      Interop::None reference surface (libplacebo's Vulkan backend; SwiftShader may have none), the step prints a
#      warning that AT1/AT2 are NOT evidenced by this run and does not fail: that result is no acceptance evidence.
#      The same holds when its GLES cannot sample the 10-bit picture of AT1 (RND-0001, no EXT_texture_norm16), and
#      for AT2 on the SwiftShader software GLES, where it fails (#1830); AT1 on SwiftShader must pass (#1784).
#      The same step runs WI-A.408's AT4 (Spec rc126 (#1530)): with the overlays on, a shown frame prints
#      result=PASS, and the step's logcat has no RND-0002 and no RND-0080 except the fixed allow-list below: the
#      measurements (#1534, no compute on GLES), whose entry WI-A.409 removes. Each AT4 pass must also visibly draw
#      (fill_drawn, lines_drawn, misc_drawn, arrows_drawn, labels_drawn). There is no SwiftShader exemption for AT4.
#      OVT_SMOKE_PICTURE_SELFTEST=0 skips the step.
# The output directory receives logcat.txt, window.xml, screenshot.png (also on failure) and selftest.txt. When a
# check fails with the app still running (a hang) it also receives threads.txt, the native and Java stacks of every
# app thread. Crash and hang stacks
# are symbolised from unstripped copies of the app's libraries found under the --symbols directories (matched by name
# and GNU build ID; needs llvm-symbolizer from the NDK in android/local.properties, or on PATH). No secrets, no network.
#
# SPEC-ASSUMPTION(#486): chapter 13 §13.7.1 asks for `ovt info mini.mp4` to exit 0, but the CLI of this tree has no
# `info` subcommand yet (chapter 12 WI-1.5xx). Until it has one the script runs `ovt --version` and prints a notice;
# set OVT_SMOKE_REQUIRE_INFO=1 (done in ci.yml by the work item that adds `ovt info`) to make `info` mandatory.

set -euo pipefail

# The debug APK has applicationIdSuffix ".debug" (android/app/build.gradle.kts) while the Activity class stays in the
# namespace, so the component is <application id>/<namespace>.MainActivity. OVT_SMOKE_PACKAGE overrides the id.
PKG="${OVT_SMOKE_PACKAGE:-org.openvideotools.studio.debug}"
ACTIVITY="$PKG/org.openvideotools.studio.MainActivity"
REMOTE_DIR="/data/local/tmp/ovt-smoke"
APP_TEXT="OVT Studio"

apk="" out="" cli="" sample="" libdir="" symbols=""
while [ $# -gt 0 ]; do
  case "$1" in
    --apk) apk="$2"; shift ;;
    --out) out="$2"; shift ;;
    --cli) cli="$2"; shift ;;
    --sample) sample="$2"; shift ;;
    --libdir) libdir="$2"; shift ;;
    --symbols) symbols="$2"; shift ;;
    -h|--help) sed -n '6,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done
[ -f "$apk" ] || { echo "smoke: --apk <file> is required" >&2; exit 2; }
[ -n "$out" ] || { echo "smoke: --out <dir> is required" >&2; exit 2; }
mkdir -p "$out"

# The emulator's adb transport can drop out for a moment ("adb: device offline"), seen once on main right after the
# deliberate hang of step 2c, which `set -e` turned into an exit 1 with no message. Waits up to 60 s for the device
# to answer; the check itself is unchanged, and a device that stays offline fails with its own message, not as a
# verdict on #1386.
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
    echo "smoke: 'adb $*' failed with the device answering; running it once more" >&3
  else
    lost_links=$((lost_links + 1))
    echo "smoke: the adb link dropped during 'adb $*'; waiting up to 60 s for it (#1759)" >&3
    if ! adb_ready >&3 2>&1; then
      { fail "the emulator's adb went offline during 'adb $*' and stayed offline for 60 s (#1759; not an app result)"; } >&3 2>&1
    fi
  fi
  if [ -n "$boot_id" ]; then
    local now
    now="$(adb shell cat /proc/sys/kernel/random/boot_id 2> /dev/null | tr -d '\r')" || now=""
    if [ -z "$now" ]; then
      { fail "the guest's boot_id could not be read after 'adb $*' failed (#1759; not an app result)"; } >&3 2>&1
    elif [ "$now" != "$boot_id" ]; then
      { fail "the guest rebooted during 'adb $*' (#1759; its log is gone, so this is not an app result)"; } >&3 2>&1
    fi
  fi
  adb "$@"
}

# note_link: after an adb call that failed on its own (one that is never repeated, such as `am start`, or a poll),
# counts a lost link when the adb server no longer has the device online. `adb get-state` asks the host's server only.
# Its text decides, not its exit status: some adb versions print "offline" and exit 0.
note_link() {
  local state
  state="$(adb get-state 2> /dev/null)" || state=""
  if [ "$state" != device ]; then lost_links=$((lost_links + 1)); fi
}

# A start during which the link dropped (any count in lost_links since its `am start`) proves nothing: its process may
# have died without a banner and the title may have come late. So it is neither ok nor stalled but "lost", unless its
# log shows a crash, which still fails. The caller then redoes the whole start (force-stop, logcat -c, start), so the
# full number of clean starts is judged. More than 3 lost starts in a step fail it with the #1759 message.
lost_starts=0
lost_start() { # $1: which start
  lost_starts=$((lost_starts + 1))
  echo "$1: lost (the adb link dropped during this start; neither ok nor stalled), redoing it (#1759)"
  [ "$lost_starts" -le 3 ] || fail "$lost_starts starts lost to a dropped adb link in this step (#1759; not an app result)"
}

fail() {
  echo "::error::smoke: $*"
  excerpt | tee "$out/excerpt.txt"
  # A failure with the app still running (a check that timed out, such as step 2 waiting for the title that the Qt
  # thread provides) also gets the stacks of every app thread, unless step 5 already took them.
  local alive
  alive="$(adb shell pidof "$PKG" 2> /dev/null | tr -d '\r' | awk '{print $1}')" || alive=""
  if [ -n "$alive" ] && [ ! -f "$out/threads.txt" ]; then dump_threads "$alive" | tee -a "$out/excerpt.txt"; fi
  exit 1
}

# The part of logcat that explains a failure: the app's own lines (by pid and by tag) and every crash banner, without
# the uiautomator launcher chatter that each dump writes. Also the window dump and the focused window.
excerpt() {
  # Keep the last good log when the device is gone (the step-5 stream holds what it printed until then).
  if adb logcat -d > "$out/logcat.dump" 2>/dev/null; then mv "$out/logcat.dump" "$out/logcat.txt"; else rm -f "$out/logcat.dump"; fi
  adb exec-out screencap -p > "$out/screenshot.png" 2>/dev/null || true
  local pid
  pid="$(adb shell pidof "$PKG" 2>/dev/null | tr -d '\r' | awk '{print $1}')" || pid=""
  echo "---- logcat excerpt (app pid '${pid:-none}', OVT, Qt, crash banners) ----"
  { grep -E "OVT|Qt|FATAL|AndroidRuntime|Fatal signal|DEBUG  |org.openvideotools" "$out/logcat.txt" || true
    if [ -n "$pid" ]; then grep -E "^[0-9-]+ [0-9:.]+ +$pid " "$out/logcat.txt" || true; fi
  } | grep -vE 'RuntimeInit|Using default boot image|Leaving lock profiling|Calling main entry|Shutting down VM|AppsFilter' |
    sort -u | tail -n 80 || true
  # The tombstone in its own order (the excerpt above is sorted and cut), symbolised where the libraries allow.
  if grep -q ' F DEBUG  ' "$out/logcat.txt"; then
    echo "---- last native crash report (tombstone lines in order) ----"
    grep ' F DEBUG  ' "$out/logcat.txt" | sed 's/^.* F DEBUG   *: //' | tail -n 140 > "$out/tombstone.txt" || true
    grep -vE '^ +#[0-9]+ pc .*/apex/com\.android\.art/' "$out/tombstone.txt" || true
    symbolise < "$out/tombstone.txt"
  fi
  echo "---- window dump (text/content-desc/class of every node) ----"
  if [ -f "$out/window.xml" ]; then
    grep -oE '(class|text|content-desc)="[^"]*"' "$out/window.xml" | paste -sd' ' | fold -w 200 | head -n 20 || true
  else
    echo "(no window.xml)"
  fi
  # #1416: a FATAL EXCEPTION after a relaunch means the Activity was recreated by a configuration change. Show the
  # configuration the device had and every relaunch / configuration line, to learn which change fired.
  if grep -qE 'FATAL EXCEPTION|relaunch' "$out/logcat.txt"; then
    echo "---- configuration (crash or relaunch in the log) ----"
    grep -iE 'relaunch|configuration changed|OVT: configuration' "$out/logcat.txt" | tail -n 20 || true
    adb shell dumpsys activity activities 2>/dev/null | grep -E 'mLastReportedConfiguration|mOverrideConfiguration|Configuration:' | head -n 8 || true
    adb shell settings get system font_scale 2>/dev/null || true
    adb shell getprop persist.sys.locale 2>/dev/null || true
  fi
  # #1386 or #1583 (no Qt UI): whether Qt's window ever got its surface view (QtTextureView / QtSurface under QtWindow)
  # and whether the app's windows have a surface. A frozen Qt thread (the title read of "QML root ready" never
  # returns) with no surface view is #1386 or #1583; a surface view with nothing drawn is neither.
  echo "---- Qt view tree and window surfaces ----"
  adb shell dumpsys activity top 2>/dev/null | grep -E 'QtView|QtQuickView|QtWindow|QtTextureView|QtSurface|SurfaceView' | head -n 12 || true
  adb shell dumpsys window windows 2>/dev/null | grep -E "Window #|mHasSurface|isReadyForDisplay" | grep -A2 "$PKG" | head -n 12 || true
  echo "---- top activity ----"
  adb shell dumpsys activity activities 2>/dev/null | grep -E 'mResumedActivity|topResumedActivity' | head -n 3 || true
  echo "---- end of excerpt (full log: $out/logcat.txt) ----"
}

# llvm-symbolizer of the NDK named in android/local.properties, else the one on PATH, else nothing.
symbolizer() {
  local ndk=""
  if [ -f android/local.properties ]; then ndk="$(sed -n 's/^ndk.dir=//p' android/local.properties)"; fi
  if [ -n "$ndk" ] && [ -x "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer" ]; then
    echo "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer"
  else
    command -v llvm-symbolizer || true
  fi
}

# Reads backtrace lines ("#05 pc 00000000005cd8ae  /data/app/.../libQt6Quick_x86_64.so (BuildId: 0a31...)") on stdin
# and prints function and source line for each frame whose library has an unstripped copy with the same build ID
# under one of the --symbols directories.
symbolise() {
  local tool
  tool="$(symbolizer)"
  if [ -z "$symbols" ] || [ -z "$tool" ]; then
    echo "(not symbolised: no --symbols directories or no llvm-symbolizer)"
    cat > /dev/null
    return 0
  fi
  echo "---- symbolised frames (--symbols $symbols) ----"
  local line frame pc path id lib copy dir found stripped
  local -A copies=()
  while IFS= read -r line; do
    read -r frame _ pc path _ <<< "$line"
    case "$frame" in '#'[0-9]*) ;; *) continue ;; esac
    case "$path" in /data/app/*.so) ;; *) continue ;; esac
    lib="$(basename "$path")"
    id="$(sed -n 's/.*(BuildId: \([0-9a-f]*\)).*/\1/p' <<< "$line")"
    if [ -z "${copies[$lib]+set}" ]; then
      # A copy with a symbol table first (the APK's are stripped of it but keep the build ID and .dynsym).
      found="" stripped=""
      IFS=: read -ra dirs <<< "$symbols"
      for dir in "${dirs[@]}"; do
        [ -d "$dir" ] || continue
        while IFS= read -r copy; do
          if [ -n "$id" ] && ! readelf -n "$copy" 2> /dev/null | grep -qi "Build ID: $id"; then continue; fi
          if readelf -S "$copy" 2> /dev/null | grep -q '\.symtab'; then found="$copy"; break; fi
          [ -n "$stripped" ] || stripped="$copy"
        done < <(find "$dir" -name "$lib" -type f 2> /dev/null)
        if [ -n "$found" ]; then break; fi
      done
      copies[$lib]="${found:-$stripped}"
    fi
    copy="${copies[$lib]}"
    if [ -n "$copy" ]; then
      echo "$frame $lib+0x$pc: $("$tool" --obj="$copy" --demangle --inlining --relative-address "0x$pc" 2> /dev/null | paste -sd' ')"
    else
      echo "$frame $lib+0x$pc: (no copy with build ID $id)"
    fi
  done
}

# The native and Java stacks of every thread of a live app process, for a hang. debuggerd needs root, which the CI
# emulator's userdebug image grants (adb root); on a user build this prints why it could not. Each
# call is capped at 60 s so a hung dump cannot turn a clear failure into a job timeout.
dump_threads() {
  local pid="$1"
  echo "---- stacks of every thread of the app (pid $pid) ----"
  if ! timeout 60 adb root > /dev/null 2>&1 || ! timeout 30 adb wait-for-device; then
    echo "(adb root failed: no thread stacks)"
    return 0
  fi
  { timeout 60 adb shell debuggerd -b "$pid" 2>&1 || true; timeout 60 adb shell debuggerd -j "$pid" 2>&1 || true; } | tr -d '\r' > "$out/threads.txt"
  # The main (UI) thread and Qt's thread first: the two that can wait on each other.
  awk '/^"(main|qtMainLoopThread)"|^"[^"]*" .*(tid=|sysTid=)/ { keep = ($0 ~ /^"(main|qtMainLoopThread)"/) } keep' \
    "$out/threads.txt" | head -n 160 || true
  echo "(all threads: $out/threads.txt, $(grep -c '^"' "$out/threads.txt" || true) thread headers)"
  grep -E '^ +#[0-9]+ pc ' "$out/threads.txt" | symbolise | head -n 200 || true
  echo "---- state of every app thread (ART) ----"
  grep -E '^"[^"]+" .*prio=' "$out/threads.txt" | head -n 80 || true
  # Visibility (V/I/G), flags and bounds of every view: shows whether Qt's surface container (QtTextureView or
  # QtSurface) was laid out and visible while Qt's render thread waited for its surface (#1386).
  # `dumpsys activity top` lists the top activity of every visible task (the launcher's too): print only the app's.
  echo "---- view hierarchy of the app's activity ----"
  timeout 30 adb shell dumpsys activity top 2> /dev/null | tr -d '\r' |
    awk -v pkg="$PKG" '/^ *TASK / { mine = 0 } /^ *ACTIVITY / { mine = index($0, pkg) > 0 } mine' | head -n 80 || true
  echo "---- which activity is resumed and focused ----"
  timeout 30 adb shell dumpsys activity activities 2> /dev/null | tr -d '\r' |
    grep -E 'ResumedActivity|mFocusedApp|mCurrentFocus|state=' | grep -v -E '^ *$' | head -n 20 || true
}

# OVT_SMOKE_COLD_STARTS=N (#1386): N more cold starts of the app, each passing only when the QML root reports its
# title within 30 s. Prints the count of each outcome and fails if any start stalled; the first stall also gets the
# thread stacks and the view hierarchy. 0 (the default) skips it. Each start is set up like step 5's, where most
# stalls were seen (self-check property set, 16 MB log buffer); the stall comes before the self-check would run.
cold_starts() {
  local n="$1" i=0 ok=0 stalled=0 crashed=0 handed=0 pid mark
  lost_starts=0
  : > "$out/first-frame-ms.txt"
  echo "== 2b. $n cold starts (#1386)"
  adb_retry shell setprop debug.ovt.picture_selftest 1
  adb logcat -G 16M || true
  while [ "$i" -lt "$n" ]; do
    i=$((i + 1))
    adb_retry shell am force-stop "$PKG"
    adb_retry logcat -c
    mark="$lost_links"
    adb shell am start -W -n "$ACTIVITY" > /dev/null || note_link
    # The grep runs on the device, so the poll moves a status code instead of the whole log once a second (#1759).
    for _ in $(seq 1 30); do
      if adb shell "logcat -d | grep -q \"QML root ready, title '$APP_TEXT'\"" 2> /dev/null; then break; fi
      note_link
      sleep 1
    done
    # events: wm_on_*. A log that can't be read is no verdict on the start.
    adb_retry logcat -d -b main,system,crash,events > "$out/cold-start.txt" 2> /dev/null ||
      fail "2b: cold start $i: logcat could not be read (#1759; not a #1386 result)"
    if grep -Eq "FATAL EXCEPTION|>>> $PKG <<<" "$out/cold-start.txt"; then
      crashed=$((crashed + 1))
      echo "cold start $i: crashed"
      cp "$out/cold-start.txt" "$out/crash-logcat.txt"
    elif [ "$lost_links" != "$mark" ]; then
      lost_start "cold start $i"
      i=$((i - 1))
    elif grep -q "QML root ready, title '$APP_TEXT'" "$out/cold-start.txt"; then
      ok=$((ok + 1))
      # OvtQtSurface's timing: how long after its surface Qt drew, and whether the hand-over was needed.
      sed -n "s/.*OVT: first Qt frame \([0-9]*\) ms after Qt's surface.*/\1/p" "$out/cold-start.txt" |
        head -n 1 >> "$out/first-frame-ms.txt"
      if grep -q "handing the surface to Qt again" "$out/cold-start.txt"; then
        handed=$((handed + 1))
        echo "cold start $i: Qt drew only after the surface hand-over:"
        grep -E "OVT: (no Qt frame|first Qt frame)" "$out/cold-start.txt" || true
      fi
    else
      stalled=$((stalled + 1))
      echo "cold start $i: no title within 30 s"
      pid="$(adb shell pidof "$PKG" 2> /dev/null | tr -d '\r' | awk '{print $1}')" || pid=""
      if [ "$stalled" = 1 ]; then
        cp "$out/cold-start.txt" "$out/stall-logcat.txt"
        echo "---- this start's log: the app, Qt and the activity manager ----"
        grep -E "OVT|Qt|qt\.|AndroidRuntime|ActivityTaskManager|wm_on_|wm_set_resumed|surfaceview_|$PKG" "$out/stall-logcat.txt" |
          grep -v -E 'nativeloader|LauncherActivityCachingLogic' | tail -n 120 || true
        if [ -n "$pid" ]; then dump_threads "$pid"; fi
      fi
    fi
  done
  adb_retry shell setprop debug.ovt.picture_selftest 0
  echo "cold starts: $ok ok ($handed after the surface hand-over), $stalled stalled, $crashed crashed, of $n;" \
    "$lost_starts more lost to a dropped adb link and redone, $lost_links adb calls found the link down so far (#1759)"
  # The hand-over waits 2 s (OvtQtSurface.RECOVERY_DELAY_MS); this shows how far below that a normal start draws.
  sort -n "$out/first-frame-ms.txt" | awk '{ v[NR] = $1 } END {
    if (NR == 0) { print "first Qt frame after its surface: no samples"; exit }
    printf "first Qt frame after its surface, ms (%d starts): min %d, median %d, p95 %d, max %d\n",
      NR, v[1], v[int((NR + 1) / 2)], v[int(NR * 0.95 + 0.999)], v[NR] }'
  # Every drawn start must have its delay, and a delay longer than the 30 s wait is a clock bug (the first version
  # logged the uptime), not a slow start.
  samples="$(grep -c . "$out/first-frame-ms.txt" || true)"
  if [ "$samples" != "$ok" ]; then fail "2b: $ok starts drew but $samples logged a first-frame delay"; fi
  if awk '$1 < 0 || $1 > 30000 { bad = 1 } END { exit !bad }' "$out/first-frame-ms.txt"; then
    fail "2b: a first-frame delay outside 0..30000 ms: $(sort -n "$out/first-frame-ms.txt" | tr '\n' ' ')"
  fi
  if [ "$stalled" != 0 ] || [ "$crashed" != 0 ]; then
    fail "$stalled of $n cold starts stalled before the QML root's title and $crashed crashed (#1386)"
  fi
}

echo "== 1. install and launch"
adb wait-for-device
# shellcheck disable=SC2016  # the loop runs on the device
adb shell 'while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 2; done'
boot_id="$(adb shell cat /proc/sys/kernel/random/boot_id | tr -d '\r')"
adb shell input keyevent 82 || true # dismiss the keyguard
adb install -r -t "$apk" || fail "adb install failed"
adb logcat -c
adb shell am start -W -n "$ACTIVITY" || fail "am start failed"

echo "== 2. uiautomator assertion"
found=0
for _ in $(seq 1 30); do
  if ! adb shell pidof "$PKG" > /dev/null; then fail "the app process is gone (crash on start?)"; fi
  adb shell uiautomator dump /sdcard/window.xml > /dev/null 2>&1 || true
  adb pull /sdcard/window.xml "$out/window.xml" > /dev/null 2>&1 || true
  if grep -Fq "text=\"$APP_TEXT\"" "$out/window.xml" 2> /dev/null ||
     grep -Fq "content-desc=\"$APP_TEXT\"" "$out/window.xml" 2> /dev/null; then
    found=1
    break
  fi
  sleep 2
done
[ "$found" = 1 ] || fail "uiautomator found no node with text \"$APP_TEXT\" within 60 s"
echo "found \"$APP_TEXT\""

# 2c (#1386). Qt 6.8 can drop the first surface of its window and then never draw; OvtQtSurface hands the surface over
# again. The debuggable APK's intent extras withhold the first surface on purpose: without the hand-over the start must
# hang, with it the UI must come up. Waits for log lines, never for a fixed time when it passes.
echo "== 2c. dropped first Qt surface (#1386)"
lost_starts=0
dropped_start() { # $1: extra --ez arguments; leaves this start's log in $out/dropped.txt
  adb_ready || fail "2c: the emulator's adb went offline and stayed offline for 60 s (not a #1386 result)"
  adb_retry shell am force-stop "$PKG"
  adb_retry logcat -c
  dropped_mark="$lost_links"
  # shellcheck disable=SC2086 # $1 is a fixed list of --ez options
  if ! adb shell am start -W -n "$ACTIVITY" --ez ovt_drop_first_qt_surface true $1 > /dev/null; then
    note_link
    [ "$lost_links" != "$dropped_mark" ] || fail "am start (2c) failed"
  fi
}
dropped_log() {
  adb_retry logcat -d > "$out/dropped.txt" 2> /dev/null || fail "2c: logcat could not be read (#1759; not a #1386 result)"
}
# True when this start lost its link (see lost_start) and logged no crash, so the caller redoes it.
dropped_lost() { # $1: which start
  [ "$lost_links" != "$dropped_mark" ] || return 1
  if grep -Eq "FATAL EXCEPTION|>>> $PKG <<<" "$out/dropped.txt"; then fail "2c: the app crashed ($1)"; fi
  lost_start "2c, $1"
}
while :; do
  dropped_start "--ez ovt_no_qt_surface_recovery true"
  seen=0
  for _ in $(seq 1 30); do
    dropped_log
    if grep -q "no Qt frame .* recovery off" "$out/dropped.txt"; then seen=1; break; fi
    sleep 1
  done
  if [ "$seen" = 1 ]; then
    sleep 5 # the hang must outlast the recovery delay by more than the normal time to a first frame
    dropped_log
  fi
  dropped_lost "start without the hand-over" || break
done
[ "$seen" = 1 ] || fail "2c: with the first surface withheld and no recovery, the watcher logged nothing in 30 s"
if grep -Eq "first Qt frame|QML root ready, title" "$out/dropped.txt"; then
  fail "2c: the start drew without the surface hand-over, so withholding it no longer reproduces #1386"
fi
echo "without the hand-over: no frame (the #1386 hang)"
while :; do
  dropped_start ""
  seen=0
  for _ in $(seq 1 30); do
    dropped_log
    if grep -q "QML root ready, title '$APP_TEXT'" "$out/dropped.txt"; then seen=1; break; fi
    sleep 1
  done
  dropped_lost "start with the hand-over" || break
done
grep -E "OVT: (test: withholding|no Qt frame|first Qt frame)" "$out/dropped.txt" || true
[ "$seen" = 1 ] || fail "2c: with the first surface withheld, the hand-over did not bring the UI up within 30 s"
grep -q "handing the surface to Qt again" "$out/dropped.txt" || fail "2c: the UI came up without the hand-over"
# The withheld surface counts from its delivery: about the 2 s delay plus the time to draw, never the uptime.
delays="$(sed -n "s/.*OVT: first Qt frame \([0-9]*\) ms after Qt's surface, \([0-9]*\) ms after handing.*/\1 \2/p" \
  "$out/dropped.txt" | head -n 1)"
read -r total after <<< "${delays:-x x}"
case "$total$after" in *[!0-9]*) fail "2c: no first-frame line with both delays after the hand-over" ;; esac
if [ "$total" -lt 2000 ] || [ "$total" -gt 30000 ] || [ "$after" -gt 10000 ]; then
  fail "2c: implausible delays: first frame $total ms after the surface, $after ms after the hand-over"
fi
echo "with the hand-over: the UI came up"

if [ "${OVT_SMOKE_COLD_STARTS:-0}" -gt 0 ]; then cold_starts "$OVT_SMOKE_COLD_STARTS"; fi
# Every pid the app had since step 2; a native crash line names the pid, not the (15-character) kernel comm.
app_pids="$(adb shell pidof "$PKG" | tr -d '\r')"

echo "== 3. CLI"
if [ -n "$cli" ]; then
  adb shell "mkdir -p $REMOTE_DIR"
  adb push "$cli" "$REMOTE_DIR/ovt" > /dev/null
  adb shell "chmod 755 $REMOTE_DIR/ovt"
  if [ -n "$libdir" ]; then adb push "$libdir"/. "$REMOTE_DIR/" > /dev/null; fi
  # run_ovt interpolates its arguments into a shell on the device: only the fixed arguments of this script, never
  # untrusted input.
  run_ovt() { adb shell "cd $REMOTE_DIR && LD_LIBRARY_PATH=$REMOTE_DIR ./ovt $*; echo EXIT=\$?" | tr -d '\r'; }
  ver="$(run_ovt --version)"
  echo "$ver"
  printf '%s\n' "$ver" | grep -q '^EXIT=0$' || fail "ovt --version did not exit 0"
  help="$(run_ovt --help)"
  if printf '%s\n' "$help" | grep -Eq '^[[:space:]]+info([[:space:]]|$)'; then
    if [ ! -f "$sample" ]; then fail "ovt has an info subcommand but --sample <mini.mp4> is missing"; fi
    adb push "$sample" "$REMOTE_DIR/mini.mp4" > /dev/null
    info="$(run_ovt info mini.mp4)"
    echo "$info"
    printf '%s\n' "$info" | grep -q '^EXIT=0$' || fail "ovt info mini.mp4 did not exit 0"
  elif [ "${OVT_SMOKE_REQUIRE_INFO:-0}" = 1 ]; then
    fail "OVT_SMOKE_REQUIRE_INFO=1 but this ovt has no info subcommand"
  else
    echo "::notice::smoke: this ovt has no info subcommand yet (SPEC-ASSUMPTION #486); ran --version only"
  fi
else
  echo "no --cli given: skipped"
fi

# Self-test of the failure path (WI-0.035 acceptance test 2; CI input smoke_probe=abort): kill the app with SIGABRT, the
# way a native crash ends it, and let the checks below find it.
if [ "${OVT_SMOKE_PROBE:-}" = abort ]; then
  echo "== probe: SIGABRT to the app"
  probe_pid="$(adb shell pidof "$PKG" | tr -d '\r' | awk '{print $1}')"
  # The shell user may not signal an app uid; run-as works because the APK is a debug build.
  adb shell run-as "$PKG" kill -ABRT "$probe_pid" || fail "probe: could not send SIGABRT to pid '$probe_pid'"
  sleep 5
fi

echo "== 4. logcat check"
# A log that can't be read must fail here: the checks below would pass on an empty file (#1759, job 160407569276).
adb_retry logcat -d > "$out/logcat.txt" 2> /dev/null || fail "4: logcat could not be read (#1759)"
if grep -q 'OVT-FATAL' "$out/logcat.txt"; then fail "logcat contains OVT-FATAL"; fi
if grep -q 'FATAL EXCEPTION' "$out/logcat.txt"; then fail "logcat contains a FATAL EXCEPTION"; fi
# The debuggerd banner "Fatal signal 6 (SIGABRT), code -1, fault addr ... in tid T (comm), pid P (comm)" names the
# process by pid; its tombstone header ">>> <package> <<<" names it in full. The kernel comm is cut to 15 characters,
# so neither is matched by name.
now_pids="$(adb shell pidof "$PKG" | tr -d '\r' || true)" # pidof exits 1 once the app is gone
app_pids="$app_pids $now_pids"
for pid in $app_pids; do
  if grep -Eq "Fatal signal .* pid $pid " "$out/logcat.txt"; then fail "native crash of the app (pid $pid)"; fi
done
if grep -Fq ">>> $PKG <<<" "$out/logcat.txt"; then fail "logcat has a tombstone of $PKG"; fi

echo "== 5. picture self-check (WI-A.403 AT1, AT2)"
if [ "${OVT_SMOKE_PICTURE_SELFTEST:-1}" = 0 ]; then
  echo "OVT_SMOKE_PICTURE_SELFTEST=0: skipped"
else
  # The app reads the property once at start, so restart it with the property set. logcat is streamed to the output
  # file so that it keeps what the device printed even if the emulator drops off adb.
  adb shell setprop debug.ovt.picture_selftest 1
  adb shell am force-stop "$PKG"
  adb logcat -G 16M || true # the self-check logs libplacebo's debug messages
  adb logcat -c
  adb logcat -v threadtime > "$out/logcat.txt" 2>&1 &
  logcat_pid=$!
  stop_stream() { kill "$logcat_pid" 2> /dev/null || true; wait "$logcat_pid" 2> /dev/null || true; }
  adb shell am start -W -n "$ACTIVITY" || { stop_stream; fail "am start (self-check) failed"; }
  done_line=0 offline=0
  for _ in $(seq 1 90); do
    if grep -q 'OVT: picture-selftest done' "$out/logcat.txt"; then done_line=1; break; fi
    if [ "$(adb get-state 2> /dev/null || true)" != device ]; then offline=1; break; fi
    if ! adb shell pidof "$PKG" > /dev/null; then sleep 2; break; fi
    sleep 2
  done
  stop_stream
  if [ "$done_line" = 0 ] && [ "$offline" = 0 ]; then
    hung_pid="$(adb shell pidof "$PKG" 2> /dev/null | tr -d '\r' | awk '{print $1}')" || hung_pid=""
    if [ -n "$hung_pid" ]; then dump_threads "$hung_pid"; fi
  fi
  grep -o 'OVT: picture-selftest.*' "$out/logcat.txt" > "$out/selftest.txt" || true
  cat "$out/selftest.txt"
  echo "---- renderer messages (libplacebo via stderr) ----"
  # The debug lines before the first libplacebo error name the pass and the GL call that failed.
  grep -o 'OVT-stderr: .*' "$out/logcat.txt" > "$out/stderr.txt" || true
  first_err="$(awk '/libplacebo error/ { print NR; exit }' "$out/stderr.txt")" # no pipe: pipefail and SIGPIPE
  if [ -n "$first_err" ]; then
    sed -n "$((first_err > 120 ? first_err - 120 : 1)),$((first_err + 5))p" "$out/stderr.txt"
    echo "($(grep -c 'libplacebo error' "$out/stderr.txt") libplacebo error lines in all)"
  else
    tail -n 60 "$out/stderr.txt"
  fi
  if [ "$offline" = 1 ]; then
    echo "---- the emulator dropped off adb during the self-check; waiting up to 90 s for it ----"
    if timeout 90 adb wait-for-device; then
      adb shell 'cat /proc/uptime; getprop sys.boot_completed' || true
    fi
    echo "---- last 60 lines streamed before the drop ----"
    tail -n 60 "$out/logcat.txt"
    fail "the emulator went offline during the picture self-check (last self-check line: $(tail -n 1 "$out/selftest.txt"))"
  fi
  adb shell setprop debug.ovt.picture_selftest 0 || true
  if grep -q 'FATAL EXCEPTION' "$out/logcat.txt" || grep -Fq ">>> $PKG <<<" "$out/logcat.txt"; then
    fail "the app crashed during the picture self-check"
  fi
  [ "$done_line" = 1 ] || fail "no 'OVT: picture-selftest done' within 180 s"
  for at in 1 2; do
    line="$(grep -E "picture-selftest AT$at .*result=" "$out/selftest.txt" | tail -n 1 || true)"
    case "$line" in
      *result=PASS*) echo "AT$at: PASS" ;;
      *'reason="reference surface:'*)
        echo "::warning::smoke: AT$at NOT evidenced in CI: this emulator could not create the Interop::None reference surface; a real-GPU run is still required"
        ;;
      *'device="'*SwiftShader*'"'*)
        # AT2 fails on the CI emulator's SwiftShader GLES (150 of 300 frames, up to 20 px; cause not identified,
        # #1830); its evidence is the real-GPU record. AT1 has no exemption since #1784 (Qt's strips lost their second
        # triangle there; keep_strips_whole() fixed it). Crashes, a missing result line and a wrong interop still fail.
        [ "$at" != 1 ] || fail "picture self-check AT1 did not pass on the SwiftShader GLES (#1784): $line"
        case "$line" in
          *interop=gl-texture*) ;;
          *) fail "picture self-check AT$at did not use the gl-texture interop: $line" ;;
        esac
        echo "::warning::smoke: AT$at NOT evidenced in CI: result=FAIL on the SwiftShader software GLES; a real-GPU run is still required"
        ;;
      *'no sampleable r16 format'*)
        echo "::warning::smoke: AT$at NOT evidenced in CI: this emulator's GLES cannot sample 16-bit textures (no EXT_texture_norm16) for the 10-bit picture; a real-GPU run is still required"
        ;;
      *) fail "picture self-check AT$at did not pass: ${line:-no result line}" ;;
    esac
  done
  # WI-A.408 AT4. The allow-list is fixed: WI-A.409 removes its only entry, the measurements.
  line="$(grep -E 'picture-selftest AT4 .*result=' "$out/selftest.txt" | tail -n 1 || true)"
  case "$line" in
    *result=PASS*) echo "AT4: PASS ($line)" ;;
    *) fail "picture self-check AT4 did not pass: ${line:-no result line}" ;;
  esac
  if grep -q 'RND-0002' "$out/logcat.txt"; then
    grep 'RND-0002' "$out/logcat.txt" | head -n 5
    fail "AT4: the picture self-check raised RND-0002"
  fi
  allowed='RND-0080 measurements unavailable'
  if grep 'RND-0080' "$out/logcat.txt" | grep -Ev "$allowed" | grep -q .; then
    grep 'RND-0080' "$out/logcat.txt" | grep -Ev "$allowed" | head -n 5
    fail "AT4: RND-0080 for an overlay pass (only the measurements are allowed)"
  fi
  if grep -Eq "$allowed" "$out/logcat.txt"; then
    echo "AT4: allowed until WI-A.409 (measurements); no evidence for them:"
    grep -Eo "$allowed.*" "$out/logcat.txt" | sort -u
  fi
fi
excerpt > "$out/excerpt.txt"
echo "smoke: OK (screenshot: $out/screenshot.png)"
