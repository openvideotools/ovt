# WI-A.404b acceptance record

Spec: 1.0-rc150. WI-A.404b is the content-derived half of the Android desired HDR headroom (FR-AND-003, chapter 10
§10.4.3, accepted `spec-question` #2000). WI-A.404 (#1999) delivered the layout cap: 8.0 in the player layout, 2.0 in
the panel layout.

- Step 1: PictureHost works out the shown picture's content light from its colour description. It counts as HDR when
  the transfer is PQ (16) or HLG (18). The peak is MaxCLL, else the ST 2086 mastering maximum, else unknown
  (`content_light_of`, app/src/native_surface_host.cpp). This native hop is outside the WI's "Android Kotlin only"
  note (accepted `spec-question` #2057, SPEC-ASSUMPTION(#2057)). The value goes to the NativeSurfaceHost, which
  passes it on (`NativeWindowBackend::set_content_light`) only while it presents NATIVE. On Android that reaches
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

The Fold's own `hdr:` lines, exactly as logged. They are copied from the Mini's file
`/mnt/project-files/wi-A.404b-fold-hdr-lines.txt`, filtered to `OVT` lines with `hdr: types` or `desired HDR
headroom`, and `logcat -v monotonic`. Build: main 9d17477 plus patch 0001 (local e794ed03e on the Mini; FOSS debug
arm64). Pixel Fold, unfolded, inner display, Android 17 (API 37), 2026-12-31 about 01:45 UTC.
`syn_h265_main10_pq_hdr.mp4`, player layout, View ▸ HDR output on (NATIVE, BT2020_PQ).

Player step 1 (after Ctrl+H turned HDR output on):

```text
854475.500 16547 16547 I OVT     : OVT: desired HDR headroom 4.93 (picture fills window: true, content hdr=true peak=1000.0)
854475.501 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=5.00 desiredHeadroom=4.93
854475.546 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.93 desiredHeadroom=4.93
```

Player step 2 (back from panels):

```text
854517.597 16547 16547 I OVT     : OVT: desired HDR headroom 8.0 (picture fills window: true, content hdr=false peak=0.0)
854517.597 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.00 desiredHeadroom=8.00
854517.631 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.03 desiredHeadroom=8.00
854517.639 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.08 desiredHeadroom=8.00
854517.647 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.14 desiredHeadroom=8.00
854517.655 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.20 desiredHeadroom=8.00
854517.664 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.26 desiredHeadroom=8.00
854517.672 16547 16547 I OVT     : OVT: desired HDR headroom 4.93 (picture fills window: true, content hdr=true peak=1000.0)
854517.673 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.26 desiredHeadroom=4.93
854517.681 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.39 desiredHeadroom=4.93
854517.689 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.46 desiredHeadroom=4.93
854517.698 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.53 desiredHeadroom=4.93
854517.705 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.60 desiredHeadroom=4.93
854517.715 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.68 desiredHeadroom=4.93
854517.725 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.76 desiredHeadroom=4.93
854517.733 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.84 desiredHeadroom=4.93
854517.742 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=2.92 desiredHeadroom=4.93
854517.750 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.01 desiredHeadroom=4.93
854517.758 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.09 desiredHeadroom=4.93
854517.767 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.19 desiredHeadroom=4.93
854517.775 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.28 desiredHeadroom=4.93
854517.793 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.48 desiredHeadroom=4.93
854517.794 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.58 desiredHeadroom=4.93
854517.808 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.69 desiredHeadroom=4.93
854517.816 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.80 desiredHeadroom=4.93
854517.824 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=3.92 desiredHeadroom=4.93
854517.833 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.04 desiredHeadroom=4.93
854517.841 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.16 desiredHeadroom=4.93
854517.849 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.29 desiredHeadroom=4.93
854517.858 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.42 desiredHeadroom=4.93
854517.865 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.56 desiredHeadroom=4.93
854517.874 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.70 desiredHeadroom=4.93
854517.882 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.84 desiredHeadroom=4.93
854517.890 16547 16547 I OVT     : hdr: types=[HDR10,HLG,HDR10+] ratio=4.93 desiredHeadroom=4.93
```

These lines meet FR-AND-003's line, and they show the Fold meeting the `android-hdr` conditions: HDR10 in the types,
ratio above 1. The `ratio=` value is the display's live `hdrSdrRatio` as it ramps to the request.

In step 2 the sibling is re-created. For 75 ms the app asks for 8.0 (`content hdr=false`), because no HDR picture is
presented yet, and then 4.93. That is the spec's "no HDR content shown" case (accepted by reviewer D). The display was
still ramping up from the panel layout's 2.0 during those 75 ms, from 2.00 to 2.26, and never passed 4.93, so
the brief 8.0 only steepened the start of a ramp that was happening anyway. Follow-up #2058 measures it on the Fold and
closes if it isn't visible.

## `hw-test:AndroidPqHeadroom` (photographed)

**Owed (Karl; steps in `/mnt/project-files/patches/wi-A.404b/photo-steps.md`).** Device: the Pixel Fold, an
`android-hdr` stand-in (docs/hardware.md, coordinator ruling 2026-12-31). The record must show the Fold's own `hdr:`
line with HDR10 in the types and a ratio above 1, and name the model. Main photo: `syn_h265_main10_pq_hdr` in the player
layout, its brightest area next to white UI text, taken in the same session as its `desiredHeadroom=4.93` line. An
extra photo of `pq_patches_1000` is optional. Its MaxCLL is 10000, so the app asks for the cap (8.0) there.

| Date | Device | Build | `hdr:` line | Photos | What was seen |
| --- | --- | --- | --- | --- | --- |
| owed | Pixel Fold | owed | owed | owed | owed |
