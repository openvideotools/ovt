# WI-A.400 acceptance record

Machines: cloud container (Qt 6.4.2, GCC 13) for desktop and host, Mac Mini emulator for Android. 2026-11-29 to 12-25.
Spec: 1.0-rc126 (#849 folded in by pass 33, 1.0-rc53).

## Test 1: while a splitter is dragged, the SurfaceView bounds equal the panel bounds within 1 px on every frame

Desktop, `app/tests/qml/tst_android_shell.qml`: `test_pictureSurfaceFollowsThePanel` (report = `mapToItem(null)` ×
DPR, follows a resize), `test_splitterDragMovesThePictureSurface` (follows each drag move),
`test_popupOverThePictureHidesTheSibling` (0 under a popup, 1 after). 2026-12-25: all PASS (288 passed, 0 failed).

Emulator, `HdrSurfaceGeometryTest.surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag`: 40 moves, one per frame. A
Choreographer callback records each frame's reported area and laid-out `SurfaceView` bounds; every frame must match (≤ 1
px) an area reported in the two frames before it (per #849, the QML renders on Qt's thread). Injected drags do not move
the SplitView on Android (#862), so the test then narrows the Qt view one step per frame (free-form resizing, §11.5.3);
Karl accepted that (project chat, 2026-12-25 19:04 UTC: "Yes shrink step-by-step is fine."). Owed: one real divider drag
on Karl's Lenovo Googlebook (HDR display).

## Test 2: after a rotation, the surface is reinitialised without leaking the previous ANativeWindow

Host, `android/app/src/test/cpp/test_surface_lifecycle.cpp` (`[wi-a.400]`): fake refcounted windows through create,
resize, destroy, rotation, recreation, a failed init and hide/show; after every step acquired − released == held ≤ 1,
zero at the end. `ovt_tests_android_hdr`: all passed (112 assertions in 12 test cases).

Emulator (each test also runs the leak check below): `rotationKeepsExactlyOneWindowAndAReadySurface`
(`UiAutomation.setRotation`: held == 1, acquired − released == 1, ready, bounds equal the report; held == 0 after
finish) and `recreationReleasesThePreviousWindowAndInitialisesTheNewOne` (`ActivityScenario.recreate()`: old window
released, new one taken, inits up, native visible; balanced after finish). Guard: `SurfaceOwnershipTest` (#1464);
`reattachingTheSiblingKeepsItsPictureArea` (#1626 re-attach, after run 5).

## Emulator runs

Command (Mac Mini; CI runs it via `tools/android/instrumented_classes.txt`):

```console
cd android && ./gradlew :app:connectedFossDebugAndroidTest \
  -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrSurfaceGeometryTest
adb logcat -d -s OVT OVT_HDR | grep -E "hdr_surface|dataspace=|leak check"
```

Mac Mini, API 36 arm64 AVD, `-gpu host`, 2560x1600 at density 320 (x86_64 is not accelerated there):

- Runs 1 and 2 (ec45322, 10884fd): rotation failed (now `UiAutomation.setRotation`); injected drags did nothing (#862).
- Run 3 (ae3b3b3, `/mnt/project-files/wiA400-pr854-ae3b3b3-*`): all 3 PASS; resize 1459 → 1455 → 1451 … every frame
  matching. Run 4 (1c1d87d, `/mnt/project-files/wi-a400-result.md`): all 3 PASS, after resetting the freeform settings.
- Run 5 (2026-12-25, main e3630e3 + the #1652 relaunch fix + #854; `/mnt/project-files/wi-A.400-drag-rerun-result.md`,
  load ~45): the drag test alone twice, OK each; then ActivityReleaseTest, RelaunchScaleTest and HdrSurfaceGeometryTest
  in one process, 6 of 6 OK. Leak check lines: `activities=1 views=1 retained=0` (drag runs); `activities=2 views=2
  retained=0`, `activities=1 views=1 retained=0` twice (CI order). An earlier run on d543614 alone failed the drag test:
  a relaunch laid the root out 2560 wide before Qt fitted it (#1272 again; the fix is under #1652).

Leak check: clean in run 5 (runs 1 to 4 watched nothing; `AppWatcher.manualInstall` failed at 41d1944). LeakCanary's
`ObjectWatcher` watches each destroyed MainActivity and its `HdrSurfaceView`; after each test a new MainActivity reaches
a ready QML root (Qt frees the last closed one only then, #1646), and after a forced GC at least one of each was watched
and none is reachable (checked on a desktop JVM first: a still-referenced object counted as retained, a released one did
not). At faa53e8 it found N recreations retaining N+1 activities, fixed by #1647.

One Activity per process is exempt, accepted as bounded (#1622, #1647): Qt 6.8.3 builds its `QtClipboardManager` once,
at the platform plugin's start, from the first Activity (`QtAndroidPrivate::context()`). Its primary-clip listener keeps
that Activity for the life of the process, and there is no ordinary way to hand it the application context. The
androidTest helper `FirstQtActivity` (added by #1647) opens that first MainActivity, waits for a ready QML root, checks
that it is the Activity Qt started with, and closes it before anything is watched. Every later destroyed MainActivity
must be collected, and at most that one plus the current Activity may be alive. Re-check on the Qt 6.10 move.
