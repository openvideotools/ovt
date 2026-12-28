# WI-A.401b acceptance record

Spec: 1.0-rc132. Part 1 (#1730): the NATIVE GL path, the GPU rebuild on `retarget()` and the host GLES tests. Part 2:
`HdrSurfaceTest.kt`, the HDR sibling drawing through `VideoSurface` (hdr_surface.cpp), and the device runs below.
**WI-A.401b is not Done until the AT1 and AT3 device rows below (Lenovo Googlebook 15) are filled in**
(`[needs-android-hdr]` stays on AT1, AT3). AT2 is met by the Mac Mini emulator run below (Reviewer D, 12-27).

Since WI-A.454 part b1 these tests run on PictureHost's one `VideoSurface`, whose NATIVE target is the sibling's
window, each with the WI-0.052 pattern and with a decoded PQ clip. Reviewer D's old-to-new table is in
`docs/acceptance/wi/WI-A.454.md`. A refused dataspace (AT3), and an SDR NATIVE start, now go back to EMBEDDED `Srgb8`
(§10.4.3, the RND-0050 row; SPEC-ASSUMPTION(#1826)). The device rows below that predate it name the old tests.

## How to run (any device)

With the debug APK and its test APK installed (or passed with `--apk`/`--test-apk`) and adb connected:

```sh
tools/android/hdr_surface_at.sh --serial <adb serial> --out <record dir>
```

It runs `HdrSurfaceTest` and prints one line per AT: `PASS`, `FAIL` or `SKIPPED <reason>`. AT1 and AT3 pass only with an
error-free render and a presented frame. Since WI-A.411 a GPU without a sampleable r16 takes the 10-bit pattern frame
as R16F (#1736). Only where it has neither r16 nor r16hf is the frame refused, and then they are `SKIPPED output path
only, frame rejected: #1736`. An AT that the display
can't run (AT1/AT3 on SDR, AT2 on HDR) is SKIPPED, never PASS. It also prints the `OVT_HDR` / RND-0050 / `NATIVE GL:`
logcat lines and keeps device.txt, instrumentation.txt, logcat.txt and result.txt in the record dir.

## AT1: Lenovo Googlebook 15 (chromebook-hdr role, §14.9.2), PQ → `Pq10`, rc 0, `OVT_HDR dataspace=BT2020_PQ`

Test: `HdrSurfaceTest.at1HdrDisplayPresentsPqThroughPictureHost`. Host stand-in (part 1):
`render_android_native_gl: EMBEDDED -> NATIVE -> EMBEDDED on the GL path (Pq10 on a 10-bit surface)`.

Device record: _owed_ (device, ChromeOS/ARC build, date, the script's result lines).

## AT2: SDR panel or SDR-only emulator, NATIVE never requested, `Srgb8`, no RND-0050

Test: `HdrSurfaceTest.at2SdrDisplayNeverRequestsNative`. It asserts that the SDR pattern producer holds the window and
that no `VideoSurface` was made. On SDR the sibling keeps the WI-0.052 plain-GLES pattern (temporary, until WI-A.454),
and the Qt EMBEDDED picture covers it. The emulator is SDR, so CI runs this AT on every PR.

Record: **met** by the Mac Mini emulator run of 2026-12-27 ("Emulator runs" below: `AT2 PASS producer=sdr-pattern
active=SRGB no RND-0050, NATIVE not requested`). Chapter 14 §14.9.2 allows the Dell XPS Googlebook or an SDR-only
emulator for AT2; Reviewer D ruled that this run meets it (#1747, comment 8125810438). A Dell run is an optional
extra.

## AT3: Lenovo with the dataspace set refused (fault injection, rc −22) → `Srgb8`, RND-0050 once, `dataspace=SRGB`

Test: `HdrSurfaceTest.at3RefusedDataspaceGivesEmbeddedSrgb8WithOneRnd0050` (`OvtNativeTest.failHdr(-22, false)`). Host stand-in
(part 1): `render_android_native_gl: a refused dataspace is SRGB with RND-0050, and DisplayCaps tells why`.

Device record: _owed_.

## Deviation: the device ATs' frame is 4:4:4 GBR, YCbCr 4:2:0 is covered on the host

The sibling sends the WI-0.052 pattern as a 10-bit full-range 4:4:4 identity-matrix (GBR) BT.2020 PQ/HLG frame
(hdr_frame.h), not a P010/4:2:0 YCbCr one. The pattern's R'G'B' codes are already output-encoded, so the frame needs
no lossy matrix step. Reviewer D accepted this for the device ATs (12-27) on one condition, which is met: the shape
real HDR10 video has (10-bit 4:2:0 limited-range BT.2020 NCL PQ) is a host case on the NATIVE GLES path,
`render_android_native_gl: a 10-bit 4:2:0 limited-range BT.2020 PQ frame renders on the NATIVE GL path`. It runs
twice:

- On GLES 3.0, which is CI's override, without EXT_texture_norm16: it draws through WI-A.411's R16F fallback.
- On GLES 3.2, with the extension: it draws with R16 UNORM.

Issue #1736 (16-bit planes on GLES without EXT_texture_norm16): the Mini's emulator lacks the extension, and the Fold's
Mali-G710 has it. Since WI-A.411, 9- to 11-bit frames, the pattern frame included, go to R16F there, and 12-bit
frames are refused with RND-0001. The `NATIVE GL:` log line records `r16 yes|no|forced` (forced: R16 exists but
WI-A.411's test switch is on).

## Reviewer D's part 2 conditions (emulator, CI)

- C1 (one owner thread): `check_owner()` in hdr_surface.cpp asserts it in debug builds, and every entry point restores
  the context that was current before it.
- C2 (surfaceDestroyed): `HdrSurfaceGeometryTest.destroyingTheActivityWithANativeSurfaceReleasesEverything`.
- C3 (NATIVE fails completely): `HdrSurfaceTest.aCompleteNativeFailureStaysEmbeddedWithTheHoleNotCut`.
- C4 (SDR): AT2.
- C5 (frame and seams): `ovt_tests_android_hdr` `hdr_frame:` cases (host), and
  `tools/tests/test_android_test_hooks_guard.py` (CI runs it with `python -m pytest -q tools/tests`, ci.yml). The
  render-side fault flags are `std::atomic`, so `hdr_fail_for_test` needs no lock.
- Option 1, condition 1 (capability flip): `HdrSurfaceTest.aCapabilityFlipWhileAttachedHandsTheWindowOver`.
- Forced HDR on the emulator (the real pl_opengl swapchain): `HdrSurfaceTest.forcedHdrTypesDrawThroughTheGlSwapchain`.

## Emulator runs (Mac Mini, before the push)

Emulator ovt-api36-arm64 (`-gpu host`, 2560x1600 @320), `google/sdk_gphone64_arm64/emu64a:16/BE2A.250530.026.F3/13894323`,
GLES `Android Emulator OpenGL ES Translator (Apple M4), OpenGL ES 3.0 (4.1 Metal - 89.4)`, no GL_EXT_texture_norm16.
APK built with `-Povt.abis=arm64-v8a` (the Mini has no x86_64 AVD). Logs streamed with `adb logcat -v threadtime`.

| date (UTC) | patches | instrumentation | `hdr_surface_at.sh` |
|---|---|---|---|
| 2026-12-26 | frame + device half (first version) | 13 run, 1 failure (capability flip: window not handed back) | exit 1 |
| 2026-12-26 | + D's early-look fixes, 10-bit 4:2:0 host case | 11 run, 1 failure (same flip) | exit 1 |
| 2026-12-27 | + downgraded NATIVE hands the window back, NATIVE GL line in logcat | HdrSurfaceTest `OK (7 tests)` | exit 0: AT1 SKIPPED, AT2 PASS, AT3 SKIPPED |
| 2026-12-27 | + settled-window wait in the handover tests | HdrSurfaceTest 15 runs in a row, 15/15 OK | not rerun (test-only change) |

The last run's lines:

```text
OVT_HDR_AT: AT1 SKIPPED the display reports no HDR10, HDR10+ or HLG (types [])
OVT_HDR_AT: AT2 PASS producer=sdr-pattern active=SRGB no RND-0050, NATIVE not requested
OVT_HDR_AT: AT3 SKIPPED the display reports no HDR type; AT3 needs an HDR panel
NATIVE GL: GL_VERSION OpenGL ES 3.0 (4.1 Metal - 89.4), compute no, r16 no
```

0 `Fatal signal` and 0 `FATAL EXCEPTION` in every streamed log. On this emulator the forced-HDR case logs
`render_error='RND-0001 picture rejected: the GPU has no sampleable r16 format'` (#1736; the run predates
WI-A.411, which fixes it).
`compute no` is libplacebo on GLES (#1534).
