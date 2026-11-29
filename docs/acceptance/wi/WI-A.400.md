# WI-A.400 acceptance record

Machines: desktop half in a cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13). Emulator half
on the Mac Mini, still owed (see below). Date: 2026-11-29. Spec version: 1.0-rc52, plus spec question #849.

## What was built

- `android/app/src/main/cpp/surface_lifecycle.h`: the window bookkeeping, free of NDK types. It holds at most one
  window, hands every reference back for release exactly once, and keeps the visibility flag.
  `hdr_surface.cpp` follows what it returns.
- JNI (`ovt_jni.cpp`, Kotlin `OvtNative`): `nativeSurfaceCreated` / `nativeSurfaceChanged` / `nativeSurfaceDestroyed`
  / `nativeSetVisible`, plus the test hook `OvtNativeTest.surfaceStats` (debug builds only). Issue #849 records how these map onto the
  §13.4.4 block.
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

Result: owed.
