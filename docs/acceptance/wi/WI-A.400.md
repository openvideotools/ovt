# WI-A.400 acceptance record

Machines: desktop half in a cloud container (Linux x86_64, Ubuntu 24.04, Qt 6.4.2 from apt, GCC 13). Emulator half
on the Mac Mini (runs 1 to 3 below). Date: 2026-11-29, refreshed onto main on 2026-12-25. Spec version: 1.0-rc120;
spec question #849 was folded into the spec by amendment pass 33 (1.0-rc53).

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
PASS   : tst_main::AndroidShell::test_splitterDragMovesThePictureSurface()
Totals: 288 passed, 0 failed, 13 skipped, 0 blacklisted
```

Rerun after the merge of main on 2026-12-25 (cloud container, Qt 6.4.2; the 13 skips need Qt 6.7, Qt Graphs or
libovt-render). `ovt_tests_android_hdr`: 112 assertions in 12 test cases passed.

### Emulator half (Mac Mini runs below)

`HdrSurfaceGeometryTest.surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag` drags the splitter handle next to the
picture area: 40 moves, one per frame, through `UiAutomation.injectInputEvent`. A Choreographer callback records,
for every frame, the area reported so far and the `SurfaceView`'s laid-out bounds. On every frame the bounds must
equal (≤ 1 px) an area reported in the two frames before it, and the last frame must show the final area.
Per #849: the QML picture renders on Qt's thread, so one frame of latency is allowed.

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

### Emulator half

`HdrSurfaceGeometryTest` runs under LeakCanary's `DetectLeaksAfterTestSuccess` (an `androidTestImplementation`
dependency, Apache-2.0):

- `rotationKeepsExactlyOneWindowAndAReadySurface`: the requested orientation flips, and the Activity stays the same
  because the manifest handles the configChanges. After the surface is resized or recreated: held == 1,
  acquired − released == 1, ready, no failed init, and the bounds equal the reported area. After finish, held == 0.
- `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`: after `ActivityScenario.recreate()`, a new window is
  taken, the old one is released, held == 1, and inits went up. After finish, held == 0 and acquired == released.

Command for the Mini (x86_64 API 36 tablet emulator, `-gpu host`):

```console
cd android && ./gradlew :app:connectedFossDebugAndroidTest \
  -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrSurfaceGeometryTest
adb logcat -d -s OVT OVT_HDR | grep -E "hdr_surface|dataspace="
adb logcat -d -s LeakCanary
```

### Mac Mini runs 1 and 2 (2026-11-29, PR heads ec45322 and 10884fd)

API 36 arm64 phone AVD with `-gpu host`, overridden to 2560x1600 at density 320 (1280 dp, three-pane); an x86_64
image does not run accelerated on Apple silicon. Recreation passed in both. Rotation failed in run 1, because an app
that targets API 36 on a large screen ignores `requestedOrientation`; the test now rotates through
`UiAutomation.setRotation` and passed in run 2. The drag test failed in both: no injected drag (mouse or finger, at
both handle centres, inside the 13 px handle gap) moved the splitter, though the same QtTest drag moves it on the
desktop. Issue #862 tracks the Android input side. Since then, when no drag moves the splitter, the test narrows the
Qt view one step per frame (free-form window resizing, §11.5.3), so the per-frame check still runs.

The test APK's own process (not the app process the tests run in) crashes in LeakCanary's `LeakCanaryFileProvider`
with `NoClassDefFoundError: kotlin/jvm/internal/Intrinsics`: AGP leaves kotlin-stdlib out of the test APK because
the app APK has it. The test results do not depend on that process.

### Mac Mini run 3 (2026-11-29, PR head ae3b3b3)

Same AVD and override. All 3 tests PASS (BUILD SUCCESSFUL, 4 min 49 s):

- `surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: PASS. The injected drag again did not move the splitter
  (#862), so the per-frame Qt-view resize ran: `hdr_surface` resized 1459 → 1455 → 1451 … and every frame matched.
- `rotationKeepsExactlyOneWindowAndAReadySurface`: PASS (surface 1598x1110 → 902x1413).
- `recreationReleasesThePreviousWindowAndInitialisesTheNewOne`: PASS.

The LeakCanary `NoClassDefFoundError` in the test APK's own process appears again and does not affect the results.
Files: `/mnt/project-files/wiA400-pr854-ae3b3b3-*`.

### Leak evidence

`DetectLeaksAfterTestSuccess` fails a passing test when the heap analysis after it finds a retained object, so the
three PASS results of run 3 mean no leak was found. The run 3 files hold no `LeakCanary` lines to show it: the
`adb logcat -d -s LeakCanary` output of the next Mini run is owed here.

## Refresh onto main (2026-12-25)

- Karl accepted the step-by-step Qt view resize in place of a splitter drag for test 1 (project chat, 2026-12-25
  19:04 UTC: "Yes shrink step-by-step is fine."). #862 stays open for the injected drag.
- Owed: one real divider drag on Karl's Lenovo Googlebook (HDR display), with the picture following the panel.
- The callbacks follow main's #1464 `SurfaceOwnership` guard: only the owning view resizes, redraws, destroys or
  hides the native surface (`SurfaceOwnershipTest.aReplacedViewCannotHideTheOwnersPicture`).
- `HdrSurfaceGeometryTest` is Mini-only in `tools/android/instrumented_excluded.txt` until it passes in CI.
