# WI-A.451 acceptance record

Machines: desktop half in a cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt); emulator half on the Mac Mini.
Date: 2026-11-17. Spec version: see the PR body.

## Test 1: resizing 1300 → 900 → 700 dp switches three-pane → two-pane → vertical without losing `Selection.frame`

Desktop half, automated: `app/tests/qml/tst_breakpoints.qml` (`ctest --preset pr -R ovt_tests_app_qml`). `Platform.widthDp`
is writable, so the test stands in for the Android Configuration; the shell is created with `compactEnabled: true`.
It selects frame 42, sets the width to 1300, 900, 700, 500 and back, and checks the layout class, the orientation of
the dock's outer `SplitView`, the 60/40 split and 120 dp timeline of the two-pane layout, the picture / timeline /
tabs order and 96 dp strip of the vertical layout, the bottom navigation of the single pane, that
`Selection.frameDecodeIndex` stays 42 and that the Picture panel is the same item after the switches.

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml
PASS   : tst_main::Breakpoints::test_resizeSwitchesLayoutsKeepingSelection()
...
Totals: 99 passed, 0 failed, 0 skipped, 0 blacklisted
```

Emulator half, owed (the emulator CI of WI-0.035 / #487 is not merged):

```console
./gradlew -p android :app:assembleFossDebug :app:installFossDebug   # emulator running
python3 -m pytest app/tests/scripts/test_android_breakpoints.py -v
```

The script sets the window size with `adb shell wm size` at the device density (so `Configuration.screenWidthDp` is
1300, 900, 700), starts the app and waits for the `qml` log lines `OVT: layout three|two|vertical widthDp=<n>
frame=<decode index>` that `CompactLayout.qml` writes on every class change. It asserts the class sequence, that the
app read the width it was given, and that `frame` did not change. It skips without `adb`/an attached emulator.
Mac Mini runs (emulator `ovt-api36-arm64`, 1080x2400, 420 dpi):

- 7c4a50d, 36cbdfc, 69e862e: failed. Besides two test-script bugs (log level, a duplicate launch line) and a
  QML item width in device pixels (device pixel ratio 1, so an item width is no longer used on Android), the
  resize never reached the layout after start-up. The cause was the emulator, not the app: started with
  `-gpu auto` on the headless Mini, it picked SwiftShader, and under CI load Qt's GUI thread blocked in
  `QWindow::setVisible` waiting for the render thread (stuck in `glGetProgramBinary`), so neither timers nor
  posted calls ran. With `-gpu host` the 69e862e poll passes too.
- 07d68cc (`-gpu host`, Apple M4 host GLES): **PASS**. The width is pushed, not polled:
  `MainActivity.onConfigurationChanged` sets the QML root's `configurationWidthDp` (`QtQuickView.setProperty`) and
  `AndroidShell.qml` calls `Platform.refresh(widthDp)`. Log of the 2026-11-17 run, kept in the project files as
  `wa451-pr707-07d68cc-mini-20261117T022943Z.txt`:

  ```console
  $ python3 -m pytest app/tests/scripts/test_android_breakpoints.py   # no media
  ============================== 1 passed in 6.98s ===============================
  I default : OVT: Platform read widthDp=1300 ok=1 appState=2
  D qml     : OVT: layout three widthDp=1300 frame=-1
  I OVT     : OVT: configuration screenWidthDp=900 shellReady=true
  D qml     : OVT: configuration widthDp=900
  D qml     : OVT: layout two widthDp=900 frame=-1
  I OVT     : OVT: configuration screenWidthDp=700 shellReady=true
  D qml     : OVT: configuration widthDp=700
  D qml     : OVT: layout vertical widthDp=700 frame=-1
  ```

  Manual resizes 1300 → 900 → 700 → 1300 dp and 1300 → 900 → 700 → 600 → 500 dp (4 s per step) followed every
  step (three, two, vertical, three; vertical at 600, single at 500; 700 → 1300 grows to three) with no Activity
  recreation. A `layout <old class> widthDp=<new>` line can precede the new class in the same millisecond; the
  test keeps the last line of each run.
  Desktop coverage: Catch2 "Platform: a pushed width change switches the layout class" and
  `tst_android_shell.qml` `test_configurationWidthDrivesTheLayout`.
- Frame half **blocked**: a VIEW intent opens the fd natively (`OVT: opened fd size=...`) but the open file never
  reaches the QML `Project`/`Selection` (the debug app still shows the no-file page and `frame` stays -1). That is
  the gap between `OvtSession` and the Project model (WI-A.452 / WI-1.509b), not this item, so "frame is kept" is
  proved on the desktop only (`tst_breakpoints.qml`, frame 42) until that lands.

## Pixel Fold: display density and system bars (PR #1182)

Date: 2026-12-21. Machine: Mac Mini runner with a Pixel Fold over adb (unfolded, inner display 2208 × 1840 px,
420 dpi, Android 17, user build), arm64 FOSS debug APK built from `cfab0fce3`. `<fold>` stands for the device serial.

Before this change (main `dd24239c5`, same device) Qt 6.8's embedded `QtQuickView` kept `devicePixelRatio` at 1, so
every QML size was a device pixel (toolbar ≈ 11 dp, menu ≈ 9 dp), and the window was edge-to-edge with the status bar
over the menu bar.

Automated, on the device:

```console
$ OVT_ANDROID_SERIAL=<fold> python3 -m pytest app/tests/scripts/test_android_breakpoints.py -v -rs
test_resize_switches_layouts_keeping_the_frame PASSED      # acceptance test 1 (1300 → 900 → 700 dp)
test_ui_is_scaled_by_the_display_density PASSED
2 passed in 4.77s
```

`wm size` and `wm density` were reset afterwards.

logcat at launch:

```console
I OVT     : OVT: window insets l=0 t=110 r=0 b=84
I default : OVT: display density 2.625, devicePixelRatio was 1.000; rescaling
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
```

(`rootWidth` passes through 0, 12 and 1152 while the window is laid out, then settles at 841 dp, the display width.)

Screenshot check after launch: the status bar is its own band, and the menu bar and toolbar start right below it.
The navigation bar leaves the shell's status bar uncovered. The UI is drawn 2.625 × larger than before. Two
results are left for the follow-ups and are not part of this record. Buttons measure about 23 dp, below the 48 dp of
§11.5.4: WI-A.453c sizes the shell chrome. The right and bottom areas of the two-pane layout still show their panels
side by side, so the toolbar and the Syntax panel clip at the right edge: the A.451 tabbed-area fix (one Right tabbed
area and the Timeline strip below 1200 dp) handles that. The 16 KB page-size compatibility dialog still shows on a
fresh install (FFmpeg flag PR, then the Qt pin of spec question #1185).

## Tap fix (PR #1219): taps landed about 26 dp above the finger after #1182

Device: Pixel Fold, inner screen, 2208x1840, density 420, rotation 0. Date: 2026-12-22. Commit: 977af6b. Every
gradle command was run with `--no-daemon -Povt.abis=arm64-v8a` and `ANDROID_SERIAL=<serial>`.

Cause, confirmed with a diagnostic logging build (not committed): #1182 padded the host view by the system-bar insets,
which moved the Qt view 110 px down. Qt 6.8.3's `touchAdd` maps a touch with `QWindow::mapToGlobal(QPointF(x, y))`, so
a tap at pixel y=971 reached scene y=344.0 instead of 369.9 (971 / 2.625), and a tap at y=149 reached 30.8 instead
of 56.8: 25.9 dp too high both times, x exact. On main 8a9d46c, without the fix, the Analysis menu and banner Dismiss
taps below were both dead.

```console
$ ./gradlew -p android :app:assembleFossDebug :app:installFossDebug
Installed on 1 device.
BUILD SUCCESSFUL in 4m 24s

$ ./gradlew -p android :app:connectedFossDebugAndroidTest \
    -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.WindowInsetsTest
Starting 1 tests on <device>
Finished 1 tests on <device>
BUILD SUCCESSFUL in 1m 15s
# XML: tests=1 failures=0 errors=0 skipped=0, testcase qtViewIsFullWindowAndTheShellPadsByTheInsets

$ adb shell input tap 685 149     # Analysis menu: opens
$ adb shell input tap 2084 322    # privacy banner Dismiss: banner removed

$ OVT_ANDROID_SERIAL=<serial> python3 -m pytest app/tests/scripts/test_android_breakpoints.py -v -rs
test_resize_switches_layouts_keeping_the_frame PASSED      # acceptance test 1
test_ui_is_scaled_by_the_display_density PASSED
2 passed in 4.80s
```

Not checked in this run, and why:

- The File menu: on main the WI-0.051 debug overlay (debug builds only) still covers File, Edit and View, so the
  Analysis menu stands in for it. The overlay moves out of the menu bar with PR #1205.
- The Welcome "Open file…" button: on main it is not connected to the Android picker; WI-A.452b (PR #1205) connects it,
  and that PR's record covers the tap together with its recent-entry AT1.
- Toolbar "Zoom +" did not react, as expected: it is a disabled placeholder.

Screenshot check after launch (not committed: the capture includes the system status bar): the menu bar starts directly
below the status bar, the shell's status bar sits clear of the navigation bar, and no app content is drawn under
either bar.

## Late density, relaunch in a live process and the vertical round trip (#1272, #1365)

Device: Pixel Fold, inner screen, 2208 × 1840 px at density 2.625 (841 × 701 dp), Android 17, debug APK with the
density fixes as of Fold runs v3 to v11 (2026-12-23). This PR's final form (v13: the Qt 6.8.x pin and the
debuggable-APK fatal when the natives are not replaced) was compiled (Mac Mini assembleFossDebug) but not run on the
Fold. `<serial>` stands for the device serial. Each line is the
`OVT: scale devicePixelRatio=… rootWidth=…` sequence the shell logs, from `adb logcat -s OVT default qml`.

| Step | Before (run v2, without the #1272 fix) | With the fix (run v3, repeated in v6 and v7) |
|---|---|---|
| Cold start | `rootWidth=0 641 841` | `rootWidth=0 641 841` |
| Back, then relaunch in the same process (3 times) | `rootWidth=0 641 2208`: menus and Welcome page off screen | `rootWidth=0 641 2208 841`, no fatal log |
| File open, then Back and relaunch | `rootWidth=0 641 2208` | `rootWidth=0 641 2208 841` |
| Portrait, then landscape | `701`, then `841` | `701`, then `841`, Picture back in the two-pane layout (#1365) |
| Fold, then unfold | `411 841` | `411 841` |

The relaunch now logs the conversion (v11):

```console
I default : OVT: QtView root window 2208x1840 px at ratio 2.625 -> 841x701 dp
I default : OVT: embedded window 2208x1840 dp in a parent of 841x701 dp at ratio 2.625; fitting it
D qml     : OVT: scale devicePixelRatio=2.625 rootWidth=841
```

Automated (Linux, Qt 6.4.2 offscreen): `ovt_tests_app_display_density` (the late-density resize of the window, its
overlay and popups, the pixel-to-dp conversion and the child-window fit) and
`tst_breakpoints.qml::test_verticalBackToTwoKeepsThePicture` (#1365). The Android-only parts, the re-registered QtView
natives and their Qt 6.8.x pin (`app/src/platform/qt_android_pin.h`), compiled in the Mac Mini's `assembleFossDebug` of
the four Fold patches on 2026-12-23.

## WI-A.451b: the vertical layout fits the window (#1251)

Automated (acceptance test 1, merged in PR #1984): `tst_breakpoints.qml::test_verticalFitsTheWindow` (AndroidShell, panel
layout, indexed `h264.mp4`, 701×841 dp: Picture, Timeline strip, tabbed area, toolbar and status bar inside the window,
Picture topmost). It also passes on the QML of feb2cb4, so it guards the fit and does not prove a fix: #1251 is not
reproducible in an offscreen Qt 6.4 test.

Device record (acceptance test 2): Pixel Fold, Android 17, PR #1984 head 4682b18 (foss debug arm64), 2026-12-30, panel
layout through the debug extra `LAYOUT_FOR_TEST=panels`, syn_h265_gop60_1080p.mp4, run by the Mac Mini session. The Fold
had no display-size override; the 701 dp state was made with `adb shell wm size 1840x2208` (Karl's OK) and put back with
`wm size reset` (afterwards Physical 2208x1840, no override). Sources: `wi-A.451b-fold-result.md` and
`wi-A.451b-fold-result-20261230T180612-40c1.md` in the project files.

| State | Log | Result |
|---|---|---|
| Unfolded, landscape, 841 dp | `OVT: layout two widthDp=841 frame=0` | two columns; toolbar and status bar inside the screen |
| Folded, outer screen, 411 dp | `OVT: layout single widthDp=411 frame=0` | all panes inside the screen vertically; menu bar and toolbar cut off at the right edge (#1987, not this WI) |
| `wm size 1840x2208` (701 dp), app opened | `configuration screenWidthDp=701`, `OVT: layout vertical widthDp=701 frame=0` | **PASS:** toolbar, Picture, Timeline strip, Selection Info area and status bar all on screen (`wi-A.451b-fold-portrait-701dp.png`) |
| `wm size reset` (landscape), then `wm size 1840x2208` again | `layout vertical widthDp=841` → `layout two widthDp=841`; `layout two widthDp=701` → `layout vertical widthDp=701` | **PASS:** the same five parts on screen after the round trip (`wi-A.451b-fold-rotated-701dp.png`) |

Observation: on each size change the previous layout name is logged once more with the new width (`vertical 841`, `two 701`)
before the right one. A transient: the next line is the right class, and the screens show the right layout.

Conclusion: on the Fold at 701 dp the vertical layout fits the window on current main's QML, as the QML test also
finds, so no layout fix was needed and PR #1984 delivered the regression test only. WI-A.451b's **Produces** line in
chapter 11 (a "layout fix in `app/qml/dock/CompactLayout.qml`") therefore needs a spec amendment to say test and record
only (§16.2.8: a separate spec pass).
