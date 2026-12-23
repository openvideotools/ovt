# WI-A.452b acceptance record

Date: 2026-12-22. Machine: Mac Mini runner with a Pixel Fold over adb (unfolded, inner display 2208 × 1840 px,
420 dpi, Android 17, user build). Built from `776d1bc` (PR #1205) with JDK 17 and Qt 6.8.3, arm64 FOSS debug APK.
`<serial>` stands for the device serial.

## Instrumentation tests (acceptance tests 1-3, Kotlin half)

```console
$ export ANDROID_SERIAL=<serial>
$ ./gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:assembleFossDebug :app:assembleFossDebugAndroidTest
$ ./gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:connectedFossDebugAndroidTest \
    -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.SafFlowsTest
Starting 10 tests on <device>
Finished 10 tests on <device>
BUILD SUCCESSFUL in 1m 20s
```

JUnit XML: `tests=10 failures=0 errors=0 skipped=0 time=5.655`. This includes `shellGetsDocumentsAndRecentsAndRunsTheFlows`
(the opened document and the recent list reach the QML root; `recentOpenRequested` reopens the entry; `openRequested`
starts `ACTION_OPEN_DOCUMENT`; `exportRequested` starts `ACTION_CREATE_DOCUMENT`). The QML half is
`tst_android_shell.qml` (`test_documentsFromKotlinReachTheProject`, `test_recentListAndRequestsGoBackToKotlin`) in CI.

## Manual run on the device

1. Acceptance test 2: Ctrl+O on the Fold's keyboard opened the system document picker. After picking
   `syn_h265_gop60_1080p.mp4`, logcat showed `OVT: opened fd size=7653371` and `qml: OVT: shell opens
   syn_h265_gop60_1080p.mp4`. The status bar read `syn_h265_gop60_1080p.mp4  Track 0 · H.265 (hev1) · 1920×1080`,
   the picture decoded and the Timeline filled in. PASS.
2. Acceptance test 1: after a relaunch, the Welcome page's "Recent files" listed `syn_h265_gop60_1080p.mp4`. PASS
   for the list. Tapping the row on this build did nothing (fixed by #1219; see the next section).

## Taps on the device (acceptance tests 1 and 2), after the tap fix #1219

Date: 2026-12-22. Same machine and device, built from `feb2cb41fab0f87d1bfea66074b879698db8a4d5` (main with #1219
merged in), arm64 FOSS debug APK. Before #1219, `adb shell input tap` on any QML control did nothing on the Fold: Qt
6.8 mapped every touch about 26 dp above the finger while the Qt view sat below the status bar.

```console
$ ./gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:assembleFossDebug
$ adb install -r <apk>
$ adb logcat -c
$ adb shell input tap <x> <y>        # the "File" menu title: the File menu opens
$ adb shell input keyevent BACK
$ adb shell input tap <x> <y>        # Welcome "Open file… (Ctrl+O)": the system document picker opens
$ adb shell input keyevent BACK      # cancel the picker
$ adb shell input tap <x> <y>        # Welcome recent row "syn_h265_gop60_1080p.mp4"
$ adb logcat -d | grep -E "OVT"
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
D qml     : OVT: shell opens syn_h265_gop60_1080p.mp4
I OVT     : opened fd size=7653371
```

(`rootWidth` passes through 0 and 1152 while the window is laid out.) All three taps worked: the File menu opened, the
picker opened, and the recent row opened the clip into `Project`, after which the status bar showed its name and the
picture decoded. The debug overlay sits in the bottom-end corner above the status bar, clear of the menu bar and the
Welcome page. Acceptance test 1 (tap a recent entry → `Project`) and acceptance test 2 (`file.open` → `FilePicker.kt`)
PASS on the device.

Note: on two of the harness's attempts, the tap on the recent row right after `keyevent BACK` from the picker landed
on the launcher. The app has no Back handling of its own (an unhandled Back finishes the Activity, as on main), so this
is being checked as a harness timing artefact. It is not part of these acceptance tests.

## Final head: 26146f2, the shell's properties on the Qt thread (#1255)

Date: 2026-12-22. Pixel Fold, unfolded (inner display 2208 × 1840 px, density 2.625), Android 17 user build; arm64
FOSS debug APK built on the Mac Mini (JDK 17, Qt 6.8.3) from `26146f20723fb8e4c15e51f96c1e894a2976e4e5` with no
patches. The earlier runs above were made before MainActivity wrote the root's properties through ShellBridge, so this
run repeats them on the final head and adds a crash stress for #1255 (a SIGSEGV in QV4 once seen on a preview build).

Result:

- SafFlowsTest: 10/10, 0 skipped, in three of five runs. Runs 1 and 3 each failed two tests,
  `shellGetsDocumentsAndRecentsAndRunsTheFlows` ("timed out waiting until the shell is ready") and
  `documentOpensShowsInRecentListAndReopens` ("timed out waiting until Qt has started"). Their cause is the device, not
  the code: the logcat of run 3 shows the test activity starting while the display was dozing and locked (PowerManager
  "Waking up from Dozing" about 9 s into the test, window insets b=0), and then "OVT: Qt did not start within 2000 ms,
  finishing anyway". With the screen kept awake and unlocked (runs 2, 4 and 5; run 4 woke the screen and dismissed the
  keyguard every 5 s) all 10 passed. Making the test wake the screen itself is a follow-up (androidTest only).
- The steps: the three taps (File menu, Welcome "Open file…", the recent row) worked, and the document reached
  `Project` ("opened fd", then "shell opens", then decode). PASS.
- Crash stress: 20 of 20 opens (10 through the picker, 10 from the recent row), each from a fresh launch and some right
  after the Keyboard map dialog, the drawer or a Diagnostics tab: no crash, no ANR, no failed open. Repeated opens in
  one session were not part of this run.
- Three force-stop relaunches: insets t=110 b=84, layout `two` at 841 dp, the recent list kept. PASS.

Screenshots (not committed, they include the system bars): `fold-1205-26146f2-s1-start`, `-s4-file-menu`,
`-s5-picker`, `-s6-opened` and `-relaunch3` in the project files.

```console
## Build
$ ./android/gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:assembleFossDebug :app:assembleFossDebugAndroidTest
BUILD SUCCESSFUL

## SafFlowsTest (5 runs; the screen must stay awake and unlocked)
$ export ANDROID_SERIAL=<serial>
$ ./android/gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:connectedFossDebugAndroidTest \
    -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.SafFlowsTest
run 1: tests=10 failures=2 errors=0 skipped=0  (screen dozed/locked during the run; see note)
run 2: tests=10 failures=0 errors=0 skipped=0  time=5.924
run 3: tests=10 failures=2 errors=0 skipped=0  (screen dozed/locked during the run; see note)
run 4: tests=10 failures=0 errors=0 skipped=0  (wake + dismiss-keyguard every 5 s)
run 5: tests=10 failures=0 errors=0 skipped=0  time=5.889  "Starting 10 tests on <device>" / "Finished 10 tests on <device>" / BUILD SUCCESSFUL in 55s
Note: the two failures in runs 1 and 3 were shellGetsDocumentsAndRecentsAndRunsTheFlows ("timed out waiting until the shell is ready")
and documentOpensShowsInRecentListAndReopens ("timed out waiting until Qt has started"). Logcat for run 3 shows the test activity
starting while the display was dozing/locked (PowerManagerService "Waking up from Dozing" ~9 s into the test, window insets b=0),
then "OVT: Qt did not start within 2000 ms, finishing anyway". With the screen kept awake and unlocked (runs 2, 4, 5): 10/10.

## The 7 steps (connectedAndroidTest uninstalls the app, so reinstall first)
$ adb -s <serial> install -r android/app/build/outputs/apk/foss/debug/app-foss-arm64-v8a-debug.apk
Success
1. Build/install: PASS.
2. Launch, Ctrl+O ($ adb -s <serial> shell input keycombination 113 43), pick syn_h265_gop60_1080p.mp4, force-stop, relaunch:
   the Welcome "Recent files" lists syn_h265_gop60_1080p.mp4. PASS (s1-start).
3. $ adb -s <serial> logcat -c
4. $ adb -s <serial> shell input tap <x> <y>   # menu-bar "File": the File menu opens. PASS (s4-file-menu)
5. $ adb -s <serial> shell input tap <x> <y>   # Welcome "Open file… (Ctrl+O)": documentsui PickActivity opens. PASS (s5-picker)
   $ adb -s <serial> shell input keyevent KEYCODE_BACK   # back to MainActivity
6. $ adb -s <serial> shell input tap <x> <y>   # Welcome recent row: opens, status bar shows the file, picture decodes. PASS (s6-opened)
7. $ adb -s <serial> logcat -d | grep -E "OVT"
I OVT     : opened fd size=7653371
D qml     : OVT: shell opens syn_h265_gop60_1080p.mp4
   (launch lines, from a relaunch:)
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=0
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=1152
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841

## Crash stress: 10 picker opens + 10 recent-row opens, each from a fresh launch, some right after the Keyboard map dialog,
## the drawer or a Diagnostics tab
open 1 via=picker after=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 2 via=recent after=drawer picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 3 via=picker after=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 4 via=recent after=none picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 5 via=picker after=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 6 via=recent after=drawer picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 7 via=picker after=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 8 via=recent after=none picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 9 via=picker after=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 10 via=recent after=drawer picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 11 via=picker after=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 12 via=recent after=none picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 13 via=picker after=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 14 via=recent after=drawer picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 15 via=picker after=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 16 via=recent after=none picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 17 via=picker after=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 18 via=recent after=drawer picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 19 via=picker after=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
open 20 via=recent after=none picker=- focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0
Result: 20/20 opened (opened fd + shell opens), 0 crashes, 0 ANRs, the app stayed in front every time.

## Three force-stop relaunches
$ adb -s <serial> shell am force-stop org.openvideotools.studio.debug
$ adb -s <serial> shell am start -W -n org.openvideotools.studio.debug/org.openvideotools.studio.MainActivity
relaunch 1 focus=org.openvideotools.studio.MainActivity
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
I default : OVT: Platform read widthDp=841 ok=1 appState=4
D qml     : OVT: layout two widthDp=841 frame=-1
I qml     : OVT: Welcome page shown
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=0
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=1152
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
I OVT     : OVT: QML root status READY
I OVT     : OVT: configuration screenWidthDp=841 shellReady=true
I OVT     : OVT: restoring saved GUI state: 0 chars
D qml     : OVT: configuration widthDp=841
I OVT     : OVT: QML root ready, title 'OVT Studio'
relaunch 2 focus=org.openvideotools.studio.MainActivity
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
I default : OVT: Platform read widthDp=841 ok=1 appState=4
D qml     : OVT: layout two widthDp=841 frame=-1
I qml     : OVT: Welcome page shown
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=0
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=1152
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
I OVT     : OVT: QML root status READY
I OVT     : OVT: configuration screenWidthDp=841 shellReady=true
I OVT     : OVT: restoring saved GUI state: 0 chars
D qml     : OVT: configuration widthDp=841
I OVT     : OVT: QML root ready, title 'OVT Studio'
relaunch 3 focus=org.openvideotools.studio.MainActivity
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
I default : OVT: Platform read widthDp=841 ok=1 appState=4
D qml     : OVT: layout two widthDp=841 frame=-1
I qml     : OVT: Welcome page shown
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=0
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=1152
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
I OVT     : OVT: QML root status READY
I OVT     : OVT: configuration screenWidthDp=841 shellReady=true
I OVT     : OVT: restoring saved GUI state: 0 chars
D qml     : OVT: configuration widthDp=841
I OVT     : OVT: QML root ready, title 'OVT Studio'
```


## Head cb12642: the shell's calls queued with postEvent

Date: 2026-12-22 (Pacific). Same device and build setup as above, from `cb1264200f8d40760a738d66406aeb652b5bfe2d` with
no patches. cb12642 changed how ShellBridge queues a call (a posted `CallEvent` instead of `QMetaObject::invokeMethod`
with a functor, for clang-analyzer), so the run above was repeated on it, with opens inside one session added.

Result: PASS. No crash, no ANR, no failed open.

- SafFlowsTest: 10/10, 0 failed, 0 skipped, in both runs. The screen was kept awake and unlocked by a loop sending
  wake and dismiss-keyguard every 5 s (see the 26146f2 runs for why).
- The 7 steps: PASS, insets t=110 b=84, devicePixelRatio 2.625.
- Ten opens within one session, same pid throughout: 10 of 10 picker opens (Ctrl+O, pick, "Open as", Replace),
  some right after the Keyboard map dialog, the drawer or a Diagnostics tab. The five tries through the toolbar "Open"
  button did nothing (it is a placeholder) and are not counted. The recent row cannot be reached inside a session on
  this build (Welcome is gone once a file is open, Close File is disabled, and Open Recent closes the menu on touch,
  which WI-A.453c fixes).
- An open interrupted by Home, then return: PASS (same pid, the document opened).
- An open interrupted by Back (the Activity finishes, the process stays): the open completed, no crash. The relaunch
  that followed had a broken layout, which is not from this PR (below).

Finding, not from this PR: a relaunch after Back closes the Activity, while the process stays alive, lays the shell
out at rootWidth=2208 (the width in pixels taken as dp) instead of 841, so most of the shell is off screen. 26146f2
does the same; a force-stop and launch is normal. It is the same dp-versus-pixel problem as the density fix, so it is
tracked as a bug and fixed with WI-A.451's density PR. (The launch lines under step 7 also end at 2208, which
suggests that launch also ran in a live process; the log doesn't say which launch they came from.)

Screenshots (not committed): `fold-1205-cb12642-s1-start`, `-s4-file-menu`, `-s5-picker`, `-s6-opened`, `-openas`,
`-home-return`, `-session-end2` and `-relaunch-after-close` in the project files.

```console
# Device: Pixel Fold, unfolded, inner display 2208x1840 px, density 2.625, Android 17 user build. <serial> = device serial.
# Build: arm64 FOSS debug APK, JDK 17, Qt 6.8.3, on the Mac Mini.

## Build
$ ./android/gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:assembleFossDebug :app:assembleFossDebugAndroidTest
BUILD SUCCESSFUL

## SafFlowsTest (2 runs)
# Keeping the phone awake and unlocked: for the whole Gradle run a background loop sends
#   adb -s <serial> shell input keyevent KEYCODE_WAKEUP; adb -s <serial> shell wm dismiss-keyguard
# every 5 s. Stay-on and the 60 s screen timeout are left unchanged (burn-in policy).
$ export ANDROID_SERIAL=<serial>
$ ./android/gradlew -p android --no-daemon -Povt.abis=arm64-v8a :app:connectedFossDebugAndroidTest \
    -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.SafFlowsTest
run 1: tests=10 failures=0 errors=0 skipped=0 time=5.946  Starting 10 tests on <device> / Finished 10 tests on <device> / BUILD SUCCESSFUL in 2m 50s
run 2: tests=10 failures=0 errors=0 skipped=0 time=6.785  Starting 10 tests on <device> / Finished 10 tests on <device> / BUILD SUCCESSFUL in 2m 31s

## The 7 steps (connectedAndroidTest uninstalls the app, so reinstall first)
$ adb -s <serial> install -r android/app/build/outputs/apk/foss/debug/app-foss-arm64-v8a-debug.apk
Success
1. Build/install: PASS.
2. Launch; Ctrl+O ($ adb -s <serial> shell input keycombination 113 43); pick syn_h265_gop60_1080p.mp4; force-stop; relaunch:
   Welcome "Recent files" lists syn_h265_gop60_1080p.mp4. PASS (s1-start)
3. $ adb -s <serial> logcat -c
4. $ adb -s <serial> shell input tap <x> <y>   # menu-bar "File": File menu opens. PASS (s4-file-menu)
5. $ adb -s <serial> shell input tap <x> <y>   # Welcome "Open file… (Ctrl+O)": documentsui PickActivity opens. PASS (s5-picker)
   $ adb -s <serial> shell input keyevent KEYCODE_BACK   # back to MainActivity
6. $ adb -s <serial> shell input tap <x> <y>   # Welcome recent row: opens; status bar shows the file; picture decodes. PASS (s6-opened)
7. $ adb -s <serial> logcat -d | grep -E "OVT"
I OVT     : opened fd size=7653371
D qml     : OVT: shell opens syn_h265_gop60_1080p.mp4
   (launch lines:)
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=0
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=1152
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=2208

## Ten opens within one app session (no relaunch; same pid throughout)
# With a file open, each open is Ctrl+O -> pick -> "Open as" dialog -> Replace (openas.png).
# The recent row is not reachable inside a session on this build: the Welcome page is gone once a file is open,
# File > Close File is disabled, and tapping File > Open Recent closes the whole menu (the non-cascading submenu
# problem on Android, fixed separately in WI-A.453c). The toolbar "Open" button is a disabled placeholder, so
# opens 2/4/6/8/10 below did nothing (no picker); opens 11-15 replace them.
open 1 via=picker(Ctrl+O)+Replace between=none picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 2 via=picker(toolbar Open)+Replace between=keyboard-map picker=org.openvideotools.studio.MainActivity focus=org.openvideotools.studio.MainActivity fd=0 shell_opens=0 fatal=0 anr=0 same_pid=yes
open 3 via=picker(Ctrl+O)+Replace between=drawer picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 4 via=picker(toolbar Open)+Replace between=diagnostics-tab picker=org.openvideotools.studio.MainActivity focus=org.openvideotools.studio.MainActivity fd=0 shell_opens=0 fatal=0 anr=0 same_pid=yes
open 5 via=picker(Ctrl+O)+Replace between=none picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 6 via=picker(toolbar Open)+Replace between=keyboard-map picker=org.openvideotools.studio.MainActivity focus=org.openvideotools.studio.MainActivity fd=0 shell_opens=0 fatal=0 anr=0 same_pid=yes
open 7 via=picker(Ctrl+O)+Replace between=drawer picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 8 via=picker(toolbar Open)+Replace between=diagnostics-tab picker=org.openvideotools.studio.MainActivity focus=org.openvideotools.studio.MainActivity fd=0 shell_opens=0 fatal=0 anr=0 same_pid=yes
open 9 via=picker(Ctrl+O)+Replace between=none picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 10 via=picker(toolbar Open)+Replace between=keyboard-map picker=org.openvideotools.studio.MainActivity focus=org.openvideotools.studio.MainActivity fd=0 shell_opens=0 fatal=0 anr=0 same_pid=yes
open 11 via=picker(Ctrl+O)+Replace between=none picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 12 via=picker(Ctrl+O)+Replace between=keyboard-map picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 13 via=picker(Ctrl+O)+Replace between=drawer picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 14 via=picker(Ctrl+O)+Replace between=diagnostics-tab picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
open 15 via=picker(Ctrl+O)+Replace between=none picker=com.android.documentsui.picker.PickActivity focus=org.openvideotools.studio.MainActivity fd=1 shell_opens=1 fatal=0 anr=0 same_pid=yes
Result: 10 successful in-session opens (1,3,5,7,9,11,12,13,14,15), each with opened fd + shell opens, same pid,
0 crashes, 0 ANRs. The between-actions (Keyboard map dialog, drawer, Diagnostics tab) ran before opens 3,7,12,13,14
(and before the no-op opens 2,4,6,8,10).

## Open, then immediately Home and return / immediately close, then relaunch
# 4a: tap recent row, KEYCODE_HOME in the same command line, 3 s, am start (brings the task back)
# 4b: tap recent row, KEYCODE_BACK in the same command line (closes the Activity), 4 s, then am start -W (relaunch)
4a open(recent row)+immediate HOME: after-home=com.google.android.apps.nexuslauncher.NexusLauncherActivity after-return=org.openvideotools.studio.MainActivity same_pid=yes fd=1 shell_opens=1 fatal=0 anr=0
4b open(recent row)+immediate BACK (close): after-close=com.google.android.apps.nexuslauncher.NexusLauncherActivity pid_after=alive fd=1 shell_opens=1 fatal=0 anr=0
16:54:21.237 I OVT     : opened fd size=7653371
16:54:21.257 D qml     : OVT: shell opens syn_h265_gop60_1080p.mp4
4b relaunch: focus=org.openvideotools.studio.MainActivity fatal=0 anr=0
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
I qml     : OVT: Welcome page shown
I OVT     : OVT: restoring saved GUI state: 0 chars
I OVT     : OVT: QML root ready, title 'OVT Studio'

## Finding: relaunch after Back-close in the same process has a broken layout (pre-existing, also on 26146f2)
# Launch; KEYCODE_BACK (the Activity finishes, the process stays alive); wait 4 s; am start -W again.
# The relaunched shell lays out at rootWidth=2208 (pixel width taken as dp) instead of 841: only the lower part of
# the shell is visible (Timeline controls, status bar), the toolbar/menus/Welcome page are off screen
# (relaunch-after-close.png). No crash, no ANR. A force-stop + launch is normal (rootWidth ends at 841).
back-no-open:   process-after-back=alive scale rootWidth=0 1152 2208  insets t=110 b=84  fatal=0
open-then-back: process-after-back=alive scale rootWidth=0 1152 2208  insets t=110 b=84  fatal=0
open-wait-back: process-after-back=alive scale rootWidth=0 1152 2208  insets t=110 b=84  fatal=0
26146f2 (rebuilt for comparison) back-no-open: scale rootWidth=0 1152 2208 -> same
Normal cold launch for comparison: rootWidth=0 1152 841
```
