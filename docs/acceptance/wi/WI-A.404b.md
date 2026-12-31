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

| AT | Test | Emulator | Pixel Fold |
| --- | --- | --- | --- |
| 1. MaxCLL 1000, player → 4.93, `desiredHeadroom=4.93` | `HeadroomTest.at1at2…` (injected) | owed (Mini run) | owed: by hand with `syn_h265_main10_pq_hdr`, below |
| 2. Same content, panels → 2.0 | `HeadroomTest.at1at2…` | owed | owed: by hand, below |
| 3. No MaxCLL, no mastering → the cap | `HeadroomTest.at3…`; Catch2 `content_light_of(18, 0, 0)` | owed | — |
| 4. No HDR content → the cap at every layout change | `HeadroomTest.at4…` | owed | — |

## FR-AND-003 by hand on the Fold (`syn_h265_main10_pq_hdr`, View ▸ HDR output on)

Owed (Mini run file `patches/wi-A.404b/run.md`). For each layout, record the `hdr:` line, the `dumpsys SurfaceFlinger`
values (sibling, window, display current/desired) and the OVT_CAPS headroom. This also settles reviewer C's question
from #1999: in the player layout dumpsys reported 5 although 8 was requested, while an earlier run's
`Display.hdrSdrRatio` read 7.73.

## `hw-test:AndroidPqHeadroom` (photographed)

**Owed (Karl; steps in `/mnt/project-files/patches/wi-A.404b/photo-steps.md`).** Device: the Pixel Fold, an
`android-hdr` stand-in (docs/hardware.md, coordinator ruling 2026-12-31). The record must show the Fold's own `hdr:`
line with HDR10 in the types and a ratio above 1, and name the model. Main photo: `syn_h265_main10_pq_hdr` in the player
layout, its brightest area next to white UI text, taken in the same session as its `desiredHeadroom=4.93` line. An
extra photo of `pq_patches_1000` is optional. Its MaxCLL is 10000, so the app asks for the cap (8.0) there.

| Date | Device | Build | `hdr:` line | Photos | What was seen |
| --- | --- | --- | --- | --- | --- |
| owed | Pixel Fold | owed | owed | owed | owed |
