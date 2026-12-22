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
