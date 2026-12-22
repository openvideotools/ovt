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
   for the list. Tapping the row is **not yet verified**: see the open issue below.

## Open issue (not a pass)

- `adb shell input tap` on the Welcome page's "Open file…" button, and on the File, Edit and View menu titles, has no
  effect. A 120 ms press on the menus does nothing either. Keyboard shortcuts work. The cause is not known yet. A
  diagnostic run that logs where touch events land is queued. Until it is fixed, the tap halves of acceptance tests 1
  and 2 (tap a recent row, tap File ▸ Open…) stand on the QML tests and the instrumentation test above, not on the
  device.
