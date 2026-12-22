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
