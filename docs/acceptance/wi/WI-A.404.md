# WI-A.404 acceptance record

Spec: 1.0-rc149. WI-A.404 is the Kotlin side of the Android display capabilities and headroom (chapter 10 §10.4.3).

- What was already on main: the query (`DisplayCaps.query`: `Display.Mode.getSupportedHdrTypes()` on API 34+,
  `Display.getHdrCapabilities()` below, luminance from the latter), the push to native code (`nativeSetDisplayCaps`
  of WI-4.458), the display listener (`DisplayWatcher`, WI-0.054), and the guarded `hdrSdrRatio` listener
  (registered in `onStart`, unregistered in `onStop`, only when `isHdrSdrRatioAvailable`).
- What this WI adds: the headroom asked of the compositor follows the layout (§10.4.3, step 3). It is
  `setDesiredHdrHeadroom(8.0f)` while the picture fills the window (the §11.5.8 player layout, controls shown or
  hidden) and `2.0f` in the panel layout. Before this WI it was always 8.0, and only on HDR displays.
  §10.4.3 (accepted `spec-question` #1998, spec 1.0-rc149): the player layout is the full-screen case, and the call
  is made on SDR displays too. Both values are ceilings; the content-derived request (#2000) is WI-A.404b.
- The Activity's window is asked for the same value (`Window.setDesiredHdrHeadroom`; §10.4.3,
  accepted `spec-question` #2022). The Fold run showed that the
  window (COLOR_MODE_HDR) otherwise asks for 5 by itself. The display follows the largest request of its layers, so in
  the panel layout it stayed at about 5 although the sibling asked for 2.
- Each change logs `OVT: desired HDR headroom <value> (picture fills window: <bool>)` under the tag `OVT`.

**WI-A.404 is not Done until the AT2 Pixel Tablet row below is filled in.**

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
| Mac Mini emulator `ovt-api36-arm64` (SwiftShader, 1080x2400, 411 dp) | Android 16 / 36 | patch of ca7ea24 on main 3ed3638 | 2026-12-30 | **PASS** 3/3: `AT1 PASS panels=2.0 player=8.0 panels=2.0 api=36`; PlayerLayoutTest OK, HdrSurfaceTest OK (9) |
| Pixel Fold (HDR10/HLG/HDR10+, unfolded) | Android 17 / 37 | same | 2026-12-30 | **PASS** `AT1 PASS panels=2.0 player=8.0 panels=2.0 api=37` |

The window request was added after this run (at the Fold's panel-layout finding below), and AT1 now also asserts
`window.attributes.desiredHdrHeadroom`. Rerun on 9122fba (local eb9a939 = 0001 + 0002), 2026-12-30: emulator
`AT1 PASS panels=2.0 player=8.0 panels=2.0 window=2.0 api=36`, `AT2 PASS hdrTypes=[] hdrCapable=false`; Pixel Fold
`AT1 PASS panels=2.0 player=8.0 panels=2.0 window=2.0 api=37`, AT2 SKIPPED (HDR panel).

**Fold, by hand (pq_patches_1000.mp4, HDR10, View ▸ HDR output on, NATIVE `dataspace=BT2020_PQ`), before the window
request:**

| Layout | App log | SurfaceFlinger | Display headroom |
| --- | --- | --- | --- |
| Player (controls shown) | `desired HDR headroom 8.0 (picture fills window: true)` | sibling `desiredHdrSdrRatio=8`, parent `maxDesiredHdrSdrRatio=8`; app window `desiredHdrSdrRatio=5` | ramps 5.346 → 7.755 within about 100 ms of NATIVE starting |
| Panels | `desired HDR headroom 2.0 (picture fills window: false)` | sibling `desiredHdrSdrRatio=2`, parent `maxDesiredHdrSdrRatio=2`; app window layer `desiredHdrSdrRatio=5` | 5.009 (held by the app window's own 5) |

**Cold start with the test's panels extra:** 2.0 (onCreate), then 8.0 for 27 ms, then 2.0. The extra is written to the
QML root only once it is READY (`MainActivity.applyLayoutForTest`), so for that moment the shell shows the default
player layout. With the user's `android.layout = panels` setting the root reads the setting before its first layout,
and no 8.0 is asked. Even in the test case, the request lasts 27 ms, and the display ramps over about 100 ms, so it
doesn't show.

## AT2: Pixel Tablet → `hdrTypes` empty, the HDR toggle stays disabled

- Test: `HdrHeadroomTest.at2SdrPanelHasNoHdrTypesAndTheToggleStaysDisabled`. It checks that `DisplayCaps.query` has
  no HDR types, `hdrCapable` is false, and the shell's `hdrCapable` (which enables View ▸ HDR output) stays false
  for 1 s.
- The Pixel Tablet (D12, `pixel-tablet` in §16.5.3) is not in the device pool. The SDR emulator runs the same
  assertions as a stand-in, but **the Pixel Tablet record is owed**. The stand-in does not replace it.

| Device | Android / API | Build | Date | Result |
| --- | --- | --- | --- | --- |
| Mac Mini emulator (stand-in, SDR) | Android 16 / 36 | patch of ca7ea24 | 2026-12-30 | **PASS** 3/3 `AT2 PASS hdrTypes=[] hdrCapable=false device=Google sdk_gphone64_arm64` |
| Pixel Fold | Android 17 / 37 | same | 2026-12-30 | SKIPPED (HDR panel, types [2, 3, 4]), as expected |
| Pixel Tablet | owed | owed | owed | **owed (no device)** |

## Fold, after the window request (9122fba, pq_patches_1000.mp4 NATIVE)

| Layout | Sibling `desiredHdrSdrRatio` | App window (VRI) `desiredHdrSdrRatio` | App window layer current / desired (dumpsys) | `Display.hdrSdrRatio` (OVT_CAPS) |
| --- | --- | --- | --- | --- |
| Player | 8 | 5 | 5 / 5 | 7.732 |
| Panels | 2 | 2 | 2 / 2 | ramps 7.29 → 2.096 over about 0.4 s |

The panel layout now comes down to 2. In the player layout the window's 5 is the platform's cap, not a lost call:
AT1 asserts `window.attributes.desiredHdrHeadroom == 8.0` on the device. `ViewRootImpl.updateColorModeIfNeeded`
lowers a requested ratio to HWUI's "automatic" one (`if (desiredRatio == 0 || desiredRatio > automaticRatio)
desiredRatio = automaticRatio`). For `COLOR_MODE_HDR`, which renders into 8-bit buffers, that is
`Properties::maxHdrHeadroomOn8bit` = 5 (`libs/hwui/renderthread/CanvasContext.cpp`, `libs/hwui/Properties.cpp`,
AOSP main, read 2026-12-30). The 8 that lifts the display comes from the sibling, a separate SurfaceFlinger layer, as
the `Display.hdrSdrRatio` of 7.73 shows. The "current / desired 5 / 5" in the dump is the app window layer's own
line, not the display's: the Mini's recheck (12-31, three samples 2 s apart) read the display at 7.83 (the `hdr:` line
and `DisplayDeviceInfo`; OVT_CAPS `headroom=7.727`) with the sibling layer at 8 and the window layer at 5.
`Display.hdrSdrRatio` is the value the renderer uses (§10.4.5).
