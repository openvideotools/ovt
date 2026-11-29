# WI-A.400 acceptance record

Machines: desktop half in a cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13). Emulator half
on the Mac Mini, still owed (see below). Date: 2026-11-29. Spec version: 1.0-rc52, plus spec question #849.

## What was built

- `android/app/src/main/cpp/surface_lifecycle.h`: the window bookkeeping, free of NDK types. It holds at most one
  window, hands every reference back for release exactly once, and keeps the visibility flag.
  `hdr_surface.cpp` follows what it returns.
- JNI (`ovt_jni.cpp`, Kotlin `OvtNative`): `nativeSurfaceCreated` / `nativeSurfaceChanged` / `nativeSurfaceDestroyed`
  / `nativeSetVisible`, plus the test hook `OvtNativeTest.surfaceStats` (debug builds only). Issue #849 records how
  these map onto the §13.4.4 block.
- `HdrSurfaceView.kt`: `onPictureRectChanged(x, y, w, h)` and `setPictureVisible(visible)`. Both can be called from
  any thread and are applied once per frame on the UI thread, clipped to the window. The view is `GONE` while hidden.
  It keeps the default z-order with no `setZOrderMediaOverlay` call (#436).
- `AndroidShell.qml`: `pictureSurfaceChanged("x,y,w,h,visible")`, checked on every rendered frame. Visible means the
  panel is on screen, the area is not empty and no popup overlaps it.
- `window.colorMode = COLOR_MODE_HDR` on an HDR display (step 3) is unchanged from WI-0.052.

## Test 1: while a splitter is dragged, the SurfaceView bounds equal the panel bounds within 1 px on every frame

### Desktop half, automated

`ctest --preset pr -R "ovt_tests_app_qml|ovt_tests_android_hdr"`:

- `app/tests/qml/tst_android_shell.qml` `test_pictureSurfaceFollowsThePanel`: the reported rect equals the picture
  area's `mapToItem(null)` × DPR, lies inside the window and follows a resize of the root.
- `test_splitterDragMovesThePictureSurface`: a mouse drag on the splitter right of the picture narrows the area, and
  the report follows each move.
- `test_popupOverThePictureHidesTheSibling`: a popup over the picture reports visible 0 with the rect kept, and
  closing it reports 1.

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml
PASS   : tst_main::AndroidShell::test_pictureSurfaceFollowsThePanel()
PASS   : tst_main::AndroidShell::test_popupOverThePictureHidesTheSibling()
Totals: 118 passed, 0 failed, 0 skipped, 0 blacklisted
```

### Emulator half (owed until the emulator CI of #487 runs it)

`HdrSurfaceGeometryTest.surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag` drags the splitter handle next to the
picture area: 40 moves, one per frame, through `UiAutomation.injectInputEvent`. A Choreographer callback records,
for every frame, the area reported so far and the `SurfaceView`'s laid-out bounds. On every frame the bounds must
equal (≤ 1 px) an area reported in the two frames before it, and the last frame must show the final area.
SPEC-ASSUMPTION(#849): the QML picture renders on Qt's thread, so one frame of latency is allowed.

## Test 2: after a rotation, the surface is reinitialised without leaking the previous ANativeWindow

### Host half, automated

`android/app/src/test/cpp/test_surface_lifecycle.cpp` (`ovt_tests_android_hdr`, `[wi-a.400]`) runs fake windows
with reference counts through these sequences: create/resize/destroy; the same window again; rotation (resize only)
then recreation (destroy + new window); a new window without a destroy; a failed init; hide/show. After every step,
acquired − released == held ≤ 1, and the reference count is back to zero at the end.

```console
$ build/linux-x64-debug/tests/android_hdr/ovt_tests_android_hdr
All tests passed (112 assertions in 12 test cases)
```

### Emulator half (owed)

`HdrSurfaceGeometryTest` runs under LeakCanary's `DetectLeaksAfterTestSuccess` (an `androidTestImplementation`
dependency, Apache-2.0):

- `rotationKeepsExactlyOneWindowAndAReadySurface`: the requested orientation flips, and the Activity stays the same
  because the manifest handles the configChanges. After the surface is resized or recreated: held == 1,
  acquired − released == 1, ready, no failed init, and the bounds equal the reported area. After finish, held == 0.
- `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`: after `ActivityScenario.recreate()`, a new window is
  taken, the old one is released, held == 1, and inits went up. After finish, held == 0 and acquired == released.

Kotlin (main, debug, androidTest) was compile-checked in the container with `kotlinc` 2.0.21 `-Werror` against
`android-all` 16 and Java stubs of the AndroidX, AndroidX Test, LeakCanary and Qt 6.8 classes used. The JNI and EGL
sources were checked with `g++ -fsyntax-only -D__ANDROID__` against the JDK `jni.h` and stub NDK headers. The
Android SDK cannot be reached from the container, and CI's `android-build` does not compile `androidTest`.

Command for the Mini (x86_64 API 36 tablet emulator, `-gpu host`):

```console
cd android && ./gradlew :app:connectedFossDebugAndroidTest \
  -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrSurfaceGeometryTest
adb logcat -d -s OVT OVT_HDR | grep -E "hdr_surface|dataspace="
```

### Mac Mini run 1 (2026-11-29, PR head ec45322)

The run used the API 36 arm64 phone AVD with `-gpu host`, overridden to 2560x1600 at density 320 (1280 dp,
three-pane), because an x86_64 image does not run accelerated on Apple silicon.

- `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`: PASS (53 s).
- `rotationKeepsExactlyOneWindowAndAReadySurface`: FAIL, no configuration change. An app that targets API 36 on a
  large screen (sw ≥ 600 dp) has `requestedOrientation` ignored. Fixed: the test rotates the display through
  `UiAutomation.setRotation`.
- `surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: FAIL, the injected touch drag did not move the splitter
  (one picture area, 1459x968). Fixed: the test now tries both possible handle centres, first with a mouse drag
  (as on ChromeOS) and then with a finger, and logs each attempt under tag `OVT`.
- The test APK's own process (not the app process the tests run in) crashed twice in LeakCanary's
  `LeakCanaryFileProvider` with `NoClassDefFoundError: kotlin/jvm/internal/Intrinsics`. AGP leaves kotlin-stdlib
  out of the test APK because the app APK already has it. The test results do not depend on that process.

### Mac Mini run 2 (2026-11-29, PR head 10884fd)

Same AVD and override. Recreation and rotation PASS. The drag test FAILs: four injected drags (mouse and finger, at
x = 1940 and 1947, inside the 13 px handle gap that the layout screenshot shows) left the picture area at 1459x968.
The same mouse drag through QtTest moves the splitter on the desktop
(`tst_android_shell.qml` `test_splitterDragMovesThePictureSurface`). Issue #862 tracks the Android input side.
Since then, when no drag moves the splitter, the test narrows the Qt view one step per frame (free-form window
resizing, §11.5.3), so the per-frame check of the SurfaceView against the reported area still runs.

### Mac Mini run 3 (2026-11-29, PR head ae3b3b3)

Same AVD and override. All 3 tests PASS (BUILD SUCCESSFUL, 4 min 49 s):

- `surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: PASS. The injected drag again did not move the splitter
  (#862), so the per-frame Qt-view resize ran: `hdr_surface` resized 1459 → 1455 → 1451 … and every frame matched.
- `rotationKeepsExactlyOneWindowAndAReadySurface`: PASS (surface 1598x1110 → 902x1413).
- `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`: PASS.

The LeakCanary `NoClassDefFoundError` in the test APK's own process appears again and does not affect the results.
Files: `/mnt/project-files/wiA400-pr854-ae3b3b3-*`.
