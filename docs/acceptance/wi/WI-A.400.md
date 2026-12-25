# WI-A.400 acceptance record

Machines: cloud container (Ubuntu 24.04, Qt 6.4.2, GCC 13) for desktop and host, the Mac Mini emulator for Android.
Dates: 2026-11-29 to 2026-12-25. Spec: 1.0-rc120 (#849 folded in by amendment pass 33, 1.0-rc53).

## Test 1: while a splitter is dragged, the SurfaceView bounds equal the panel bounds within 1 px on every frame

Desktop, `app/tests/qml/tst_android_shell.qml`: `test_pictureSurfaceFollowsThePanel` (the report equals the picture
area's `mapToItem(null)` × DPR and follows a resize), `test_splitterDragMovesThePictureSurface` (a mouse drag on the
splitter narrows the area, the report follows each move), `test_popupOverThePictureHidesTheSibling` (visible 0 under
a popup, 1 after it closes). `ovt_tests_app_qml` on 2026-12-25: all three PASS, 288 passed, 0 failed, 13 skipped.

Emulator, `HdrSurfaceGeometryTest.surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: 40 moves, one per frame. A
Choreographer callback records each frame's reported area and laid-out `SurfaceView` bounds; every frame must match
(≤ 1 px) an area reported in the two frames before it (per #849, the QML renders on Qt's thread). Injected drags do
not move the SplitView on Android (#862), so the test then narrows the Qt view one step per frame (free-form
resizing, §11.5.3); Karl accepted that (project chat, 2026-12-25 19:04 UTC: "Yes shrink step-by-step is fine.").
Owed: one real divider drag on Karl's Lenovo Googlebook (HDR display).

## Test 2: after a rotation, the surface is reinitialised without leaking the previous ANativeWindow

Host, `android/app/src/test/cpp/test_surface_lifecycle.cpp` (`[wi-a.400]`): fake reference-counted windows through
create/resize/destroy, the same window again, rotation then recreation, a new window without a destroy, a failed
init and hide/show; after every step acquired − released == held ≤ 1, and zero at the end. `ovt_tests_android_hdr`:
all tests passed (112 assertions in 12 test cases).

Emulator (each test also runs the leak check below): `rotationKeepsExactlyOneWindowAndAReadySurface`
(`UiAutomation.setRotation`: held == 1, acquired − released == 1, ready, bounds equal the report; held == 0 after
finish) and `recreationReleasesThePreviousWindowAndInitialisesTheNewOne` (`ActivityScenario.recreate()`: old window
released, new one taken, inits up, native visible; balanced after finish). Guard: `SurfaceOwnershipTest` (#1464).

## Emulator runs

Command (Mac Mini; the CI emulator job runs the class too, `tools/android/instrumented_classes.txt`):

```console
cd android && ./gradlew :app:connectedFossDebugAndroidTest \
  -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrSurfaceGeometryTest
adb logcat -d -s OVT OVT_HDR | grep -E "hdr_surface|dataspace=|leak check"
```

Mac Mini, API 36 arm64 AVD, `-gpu host`, 2560x1600 at density 320 (an x86_64 image is not accelerated there):

- Runs 1 and 2 (ec45322, 10884fd): rotation failed (now `UiAutomation.setRotation`); injected drags did nothing (#862).
- Run 3 (ae3b3b3): all 3 PASS. The resize ran 1459 → 1455 → 1451 … with every frame matching; rotation
  1598x1110 → 902x1413. Files: `/mnt/project-files/wiA400-pr854-ae3b3b3-*`.
- Run 4 (1c1d87d, 2026-12-25; `/mnt/project-files/wi-a400-result.md`): all 3 PASS, every frame matching. Reset
  `enable_freeform_support` and `force_resizable_activities` (left on by `freeform_resize.sh`) first.

Leak check: owed. Runs 1 to 4 watched nothing, and `AppWatcher.manualInstall` failed at 41d1944 (LeakCanary's installer
and UI resources live only in the test APK). Now LeakCanary's `ObjectWatcher` alone watches each destroyed MainActivity
and its `HdrSurfaceView` in the app process; after a forced GC at least one of each must have been watched and none may
be reachable (on the JVM it gave retained=1 for a held object, 0 for a released one). At faa53e8 it found a real leak: N
recreations retain N+1 activities, held by Qt's `QtEmbeddedDelegate` and native global refs (#1646, fixed first); #854
disconnects its own `pictureSurfaceChanged` listener in `onDestroy`.
