# WI-A.404b acceptance record

Spec: 1.0-rc150. WI-A.404b is the content-derived half of the Android desired HDR headroom (FR-AND-003, chapter 10
§10.4.3, accepted `spec-question` #2000). WI-A.404 (#1999) delivered the layout cap: 8.0 in the player layout, 2.0 in
the panel layout.

- Step 1: PictureHost works out the shown picture's content light from its colour description. It counts as HDR when
  the transfer is PQ (16) or HLG (18). The peak is MaxCLL, else the ST 2086 mastering maximum, else unknown
  (`content_light_of`, app/src/native_surface_host.cpp). The value goes to the NativeSurfaceHost, which passes it on
  (`NativeWindowBackend::set_content_light`) only while it presents NATIVE. On Android that reaches
  `SiblingWindow.setContentLight` through JNI. An EMBEDDED picture is tone-mapped in Qt and counts as "no HDR content
  shown", so a host that leaves NATIVE sends "no HDR content" once.
- Step 2: `DisplayCaps.desiredHeadroom` = `min(peak / 203, cap)`, or the cap when the peak is unknown or no HDR content
  is shown. HdrSurfaceView gives the value to the SurfaceView and to the Activity's window on every change of the
  peak or the layout. The value is rounded to 0.01 and is never below 1.0, because the platform throws between 0 and
  1 (coordinator ruling, SPEC-ASSUMPTION(#2039)).
- Step 3: `hdr: types=[HDR10,HLG] ratio=<r> desiredHeadroom=<v>` (tag `OVT`) is logged at every change of the
  request and of the display's live `hdrSdrRatio`, so the ratio the display reports sits next to the request.

## How to run (any API 35+ device or emulator, window under 1200 dp)

Build `:app:assembleFossDebug` and `:app:assembleFossDebugAndroidTest`, install both, then:

```sh
adb logcat -c
adb shell am instrument -w -e class org.openvideotools.studio.HeadroomTest \
  org.openvideotools.studio.test/androidx.test.runner.AndroidJUnitRunner
adb logcat -d -s OVT_HEADROOM_B_AT:I OVT:I | grep -E 'OVT_HEADROOM_B_AT|hdr: types|desired HDR headroom'
```

`HeadroomTest` injects the peak through `SiblingWindow.setContentLight`, the setter the native host calls, so it runs
on the SDR emulator. Each test logs `AT<n> PASS|SKIPPED …` under `OVT_HEADROOM_B_AT`. The JVM test
`DesiredHeadroomTest` (formula, rounding, clamp, type names) and the Catch2 cases
`WI-A.404b step 1: …` in `ovt_tests_app_native_host` (peak rule, NATIVE-only forwarding) run in CI.

| AT | Test | Emulator `ovt-api36-arm64` (Android 16 / API 36) | Pixel Fold, unfolded (Android 17 / API 37) |
| --- | --- | --- | --- |
| 1. MaxCLL 1000, player → 4.93, `desiredHeadroom=4.93` | `HeadroomTest.at1at2…` (injected) | PASS | PASS `line="hdr: types=[HDR10,HLG,HDR10+] ratio=2.00 desiredHeadroom=4.93"`; by hand, below |
| 2. Same content, panels → 2.0 | `HeadroomTest.at1at2…` | PASS | PASS `peak=1000 panels=2.0 api=37`; by hand, below |
| 3. No MaxCLL, no mastering → the cap | `HeadroomTest.at3…`; Catch2 `content_light_of(18, 0, 0)` | PASS | PASS |
| 4. No HDR content → the cap at every layout change | `HeadroomTest.at4…` | PASS | PASS |

Runs on the Mac Mini, 2026-12-31, patch 0001 (local e0e37e8) on main 9d17477:

- Emulator: every AT1–AT4 PASS line printed in all 3 runs. `HdrHeadroomTest` and `PlayerLayoutTest` were OK. Runs 2
  and 3 failed only in teardown ("timed out waiting until the Activity finishes", 10 s) while the Mini's load was
  about 78. 486f4dd (patch 0003) gives the teardown 60 s; the assertions are unchanged. A rerun with 0003 followed (below).
- Pixel Fold: `HeadroomTest` OK (3 tests).
- Emulator rerun with 0001 + 0003 (load about 37): `HeadroomTest` OK (3 tests) in 3 of 3 runs, 27–31 s each, with
  `AT1 PASS peak=1000 player=4.93 line="hdr: types=[] ratio=1.00 desiredHeadroom=4.93"` and AT2–AT4 PASS;
  `HdrHeadroomTest` OK (2), `PlayerLayoutTest` OK (1). Full output: `/mnt/project-files/wi-A.404b-result.md`.
- That rerun's log showed the 1.0 of AT4's `peak=100` step asked with `picture fills window: false`. The test had
  written the player layout and injected the peak at once, so the request came before the layout change, and the
  layout change kept 1.0 (min under either cap). The final state was checked in the player layout, but the step did
  not show the request made there. The AT4 fix (patch 0004) waits for the player layout (8.0) first, then injects, and asserts
  `pictureFillsWindow`. The clamp itself is also covered by `DesiredHeadroomTest` (JVM).
- Emulator rerun with 0001 + 0003 + 0004 (test change; load about 19), 2026-12-31: `HeadroomTest` OK (3 tests),
  15.5 s. Request line `desired HDR headroom 1.0 (picture fills window: true, content hdr=true peak=100.0)`;
  `AT4 PASS none: panels=2.0 player=8.0 panels=2.0 player=8.0; peak=100 player=1.0`; AT1–AT3 unchanged, PASS. Full
  output: `/mnt/project-files/wi-A.404b-result-20261231T021111-915e.md`. No device run is owed apart from the photo below.

## FR-AND-003 by hand on the Fold (View ▸ HDR output on, NATIVE)

`syn_h265_main10_pq_hdr.mp4` (MaxCLL 1000; the clip from nightly 52725277094's syn-streams, hash as in the manifest),
player → panels, twice, the same both times:

| Layout | App log | Sibling / window / display (`dumpsys SurfaceFlinger`) |
| --- | --- | --- |
| Player | `desiredHeadroom=4.93`, `content hdr=true peak=1000.0` | 4.93 / 4.93 / 4.93 |
| Panels | `desiredHeadroom=2.00` | 2.0 / 2.0 / 2.0 |

**Does the Fold's display reach 8 (reviewer C, #1999)?** Yes, close to it. `pq_patches_1000.mp4` declares MaxCLL 10000,
so the app asks for the cap, 8.0. In the player layout the display reached 7.83 (the `hdr:` line's `ratio=`, which is
`Display.hdrSdrRatio`, and DisplayDeviceInfo agree). OVT_CAPS read `headroom=7.727`, the sibling layer's desired ratio
was 8, and the app window's layer was 5. The "5 / 5" pair in the #1999 record was the app window's own layer, not the
display: only the window layer is held at 5, as §10.4.3 says the platform does for 8-bit HDR windows
(`maxHdrHeadroomOn8bit`, #2022), and the sibling's request carries the display higher. (`mOverrideDisplayInfo`'s
7.065 in dumpsys is stale and is not used.)

The Fold meets the `android-hdr` conditions of §14.9.2 in its own line: HDR10 in `types=[HDR10,HLG,HDR10+]` and a
ratio above 1.

## `hw-test:AndroidPqHeadroom` (photographed)

**Owed (Karl; steps in `/mnt/project-files/patches/wi-A.404b/photo-steps.md`).** Device: the Pixel Fold, an
`android-hdr` stand-in (docs/hardware.md, coordinator ruling 2026-12-31). The record must show the Fold's own `hdr:`
line with HDR10 in the types and a ratio above 1, and name the model. Main photo: `syn_h265_main10_pq_hdr` in the player
layout, its brightest area next to white UI text, taken in the same session as its `desiredHeadroom=4.93` line. An
extra photo of `pq_patches_1000` is optional. Its MaxCLL is 10000, so the app asks for the cap (8.0) there.

| Date | Device | Build | `hdr:` line | Photos | What was seen |
| --- | --- | --- | --- | --- | --- |
| owed | Pixel Fold | owed | owed | owed | owed |
