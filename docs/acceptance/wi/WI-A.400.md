# WI-A.400 acceptance record

Machines: cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13) for the desktop and host halves;
the Mac Mini emulator for the Android half. Dates: 2026-11-29, refreshed onto main 2026-12-25. Spec: 1.0-rc120
(#849 folded in by amendment pass 33, 1.0-rc53).

## Test 1: while a splitter is dragged, the SurfaceView bounds equal the panel bounds within 1 px on every frame

Desktop, `app/tests/qml/tst_android_shell.qml`: `test_pictureSurfaceFollowsThePanel` (the report equals the picture
area's `mapToItem(null)` × DPR and follows a resize), `test_splitterDragMovesThePictureSurface` (a mouse drag on the
splitter narrows the area, the report follows each move), `test_popupOverThePictureHidesTheSibling` (visible 0 under
a popup, 1 after it closes). Rerun on 2026-12-25 after the merge of main (the skips need Qt 6.7, Qt Graphs or
libovt-render):

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml
PASS   : tst_main::AndroidShell::test_pictureSurfaceFollowsThePanel()
PASS   : tst_main::AndroidShell::test_popupOverThePictureHidesTheSibling()
PASS   : tst_main::AndroidShell::test_splitterDragMovesThePictureSurface()
Totals: 288 passed, 0 failed, 13 skipped, 0 blacklisted
```

Emulator, `HdrSurfaceGeometryTest.surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: 40 moves, one per frame. A
Choreographer callback records each frame's reported area and laid-out `SurfaceView` bounds; every frame must match
(≤ 1 px) an area reported in the two frames before it (per #849, the QML renders on Qt's thread). Injected drags do
not move the SplitView on Android (#862), so the test then narrows the Qt view one step per frame (free-form
resizing, §11.5.3). Karl accepted that in place of the drag (project chat, 2026-12-25 19:04 UTC: "Yes shrink
step-by-step is fine."). Owed: one real divider drag on Karl's Lenovo Googlebook (HDR display).

## Test 2: after a rotation, the surface is reinitialised without leaking the previous ANativeWindow

Host, `android/app/src/test/cpp/test_surface_lifecycle.cpp` (`[wi-a.400]`): fake reference-counted windows through
create/resize/destroy, the same window again, rotation then recreation, a new window without a destroy, a failed
init and hide/show; after every step acquired − released == held ≤ 1, and zero at the end.

```console
$ build/linux-x64-debug/tests/android_hdr/ovt_tests_android_hdr
All tests passed (112 assertions in 12 test cases)
```

Emulator, under LeakCanary `DetectLeaksAfterTestSuccess` (test-only, Apache-2.0):
`rotationKeepsExactlyOneWindowAndAReadySurface` (`UiAutomation.setRotation`: held == 1, acquired − released == 1,
ready, bounds equal the report; held == 0 after finish) and `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`
(`ActivityScenario.recreate()`: old window released, new one taken, inits up, native visible; balanced after finish).
`SurfaceOwnershipTest` covers the #1464 guard the callbacks follow, including a new owner pushing its visibility
after the replaced view hid the native surface.

## Emulator runs

Command (Mac Mini; the CI emulator job runs the class too, `tools/android/instrumented_classes.txt`):

```console
cd android && ./gradlew :app:connectedFossDebugAndroidTest \
  -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrSurfaceGeometryTest
adb logcat -d -s OVT OVT_HDR | grep -E "hdr_surface|dataspace="
adb logcat -d -s LeakCanary
```

Mac Mini, API 36 arm64 AVD, `-gpu host`, 2560x1600 at density 320 (an x86_64 image is not accelerated there):

- Runs 1 and 2 (ec45322, 10884fd): recreation passed. Rotation failed in run 1 (API 36 ignores
  `requestedOrientation` on large screens), fixed with `UiAutomation.setRotation`. No injected drag moved the
  splitter (#862), which led to the per-frame resize above.
- Run 3 (ae3b3b3): all 3 PASS. The resize ran 1459 → 1455 → 1451 … with every frame matching; rotation
  1598x1110 → 902x1413. Files: `/mnt/project-files/wiA400-pr854-ae3b3b3-*`.

The test APK's own process crashes in LeakCanary's file provider (`NoClassDefFoundError` for kotlin-stdlib, which AGP
leaves out of the test APK); the tests run in the app process and are unaffected. A retained object fails a passing
test under `DetectLeaksAfterTestSuccess`, so run 3 found no leak, but its files hold no `LeakCanary` lines: the
`adb logcat -d -s LeakCanary` output of the next run is owed here.
