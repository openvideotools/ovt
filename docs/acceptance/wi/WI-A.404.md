# WI-A.404 acceptance record

Spec: 1.0-rc147. WI-A.404 is the Kotlin side of the Android display capabilities and headroom (chapter 10 §10.4.3).

- What was already on main: the query (`DisplayCaps.query`: `Display.Mode.getSupportedHdrTypes()` on API 34+,
  `Display.getHdrCapabilities()` below, luminance from the latter), the push to native code (`nativeSetDisplayCaps`
  of WI-4.458), the display listener (`DisplayWatcher`, WI-0.054), and the guarded `hdrSdrRatio` listener
  (registered in `onStart`, unregistered in `onStop`, only when `isHdrSdrRatioAvailable`).
- What this WI adds: the headroom asked of the compositor follows the layout (§10.4.3, step 3). It is
  `setDesiredHdrHeadroom(8.0f)` while the picture fills the window (the §11.5.8 player layout, controls shown or
  hidden) and `2.0f` in the panel layout. Before this WI it was always 8.0, and only on HDR displays.
  SPEC-ASSUMPTION(#1998): that is what "full-screen picture mode" means, and the call is made on SDR displays too.
- Each change logs `OVT: desired HDR headroom <value> (picture fills window: <bool>)` under the tag `OVT`.

**WI-A.404 is not Done until the AT1 emulator row and the AT2 Pixel Tablet row below are filled in.**

## How to run (any device)

Build the debug APK and its test APK from the pull request head (`./gradlew :app:assembleFossDebug
:app:assembleFossDebugAndroidTest`) and connect adb. Then run:

```sh
printf 'org.openvideotools.studio.HdrHeadroomTest\n' > /tmp/headroom-classes.txt
tools/android/instrumented.sh --apk <app.apk> --test-apk <androidTest.apk> --out <record dir> --classes /tmp/headroom-classes.txt
adb logcat -d -s OVT_HEADROOM_AT:I OVT:I | grep -E 'OVT_HEADROOM_AT|desired HDR headroom'
```

`HdrHeadroomTest` logs one line per test: `AT<n> PASS|SKIPPED …`. A test the device can't run is SKIPPED, never PASS.
AT1 needs API 35+ and a window under 1200 dp. AT2 needs an SDR panel.

## AT1: API 35, the picture enters full-screen → `setDesiredHdrHeadroom(8.0f)`

- Test: `HdrHeadroomTest.at1FullWindowPictureAsksForHeadroom8`. It starts in the panel layout (2.0), switches to the
  player layout (8.0) and back (2.0). It reads the value HdrSurfaceView last gave the platform, because SurfaceView
  has no getter for it.
- The call is made on SDR displays too (#1998), so the SDR emulator can run this test.

| Device | Android / API | Build | Date | Result |
| --- | --- | --- | --- | --- |
| Mini emulator | owed | owed | owed | owed (run file `/mnt/project-files/patches/wi-A.404/run.md`) |
| Pixel Fold (HDR, optional) | owed | owed | owed | owed |

## AT2: Pixel Tablet → `hdrTypes` empty, the HDR toggle stays disabled

- Test: `HdrHeadroomTest.at2SdrPanelHasNoHdrTypesAndTheToggleStaysDisabled`. It checks that `DisplayCaps.query` has
  no HDR types, `hdrCapable` is false, and the shell's `hdrCapable` (which enables View ▸ HDR output) stays false
  for 1 s.
- The Pixel Tablet (D12, `pixel-tablet` in §16.5.3) is not in the device pool. The SDR emulator runs the same
  assertions as a stand-in, but **the Pixel Tablet record is owed**. The stand-in does not replace it.

| Device | Android / API | Build | Date | Result |
| --- | --- | --- | --- | --- |
| Mini emulator (stand-in, SDR) | owed | owed | owed | owed |
| Pixel Tablet | owed | owed | owed | **owed (no device)** |
