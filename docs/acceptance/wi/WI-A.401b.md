# WI-A.401b acceptance record

Spec: 1.0-rc130. Part 1 (#1730): the NATIVE GL path, the GPU rebuild on `retarget()` and the host GLES tests. Part 2:
`HdrSurfaceTest.kt`, the HDR sibling drawing through `VideoSurface` (hdr_surface.cpp), and the device runs below.
**WI-A.401b is not Done until the AT1–AT3 device rows below are filled in** (`[needs-android-hdr]` stays on AT1, AT3).

## How to run (any device)

With the debug APK and its test APK installed (or passed with `--apk`/`--test-apk`) and adb connected:

```sh
tools/android/hdr_surface_at.sh --serial <adb serial> --out <record dir>
```

It runs `HdrSurfaceTest` and prints one line per AT: `PASS`, `FAIL` or `SKIPPED <reason>`. An AT that the display
can't run (AT1/AT3 on SDR, AT2 on HDR) is SKIPPED, never PASS. It also prints the `OVT_HDR` / RND-0050 / `NATIVE GL:`
logcat lines and keeps device.txt, instrumentation.txt, logcat.txt and result.txt in the record dir.

## AT1: Lenovo Googlebook 15 (chromebook-hdr role, §14.9.2), PQ → `Pq10`, rc 0, `OVT_HDR dataspace=BT2020_PQ`

Test: `HdrSurfaceTest.at1HdrDisplayPresentsThePatternInPq`. Host stand-in (part 1):
`render_android_native_gl: EMBEDDED -> NATIVE -> EMBEDDED on the GL path (Pq10 on a 10-bit surface)`.

Device record: _owed_ (device, ChromeOS/ARC build, date, the script's result lines).

## AT2: Dell XPS Googlebook (SDR panel), NATIVE never requested, `Srgb8`, no RND-0050

Test: `HdrSurfaceTest.at2SdrDisplayNeverRequestsNative`. It asserts that the SDR pattern producer holds the window and
that no `VideoSurface` was made. On SDR the sibling keeps the WI-0.052 plain-GLES pattern (temporary, until WI-A.454),
and the Qt EMBEDDED picture covers it. The emulator is SDR, so CI runs this AT on every PR.

Device record: _owed_.

## AT3: Lenovo with the dataspace set refused (fault injection, rc −22) → `Srgb8`, RND-0050 once, `dataspace=SRGB`

Test: `HdrSurfaceTest.at3RefusedDataspaceGivesSrgbWithOneRnd0050` (`OvtNativeTest.failHdr(-22, false)`). Host stand-in
(part 1): `render_android_native_gl: a refused dataspace is SRGB with RND-0050, and DisplayCaps tells why`.

Device record: _owed_.

## Reviewer D's part 2 conditions (emulator, CI)

- C1 (one owner thread): `check_owner()` in hdr_surface.cpp asserts it in debug builds, and every entry point restores
  the context that was current before it.
- C2 (surfaceDestroyed): `HdrSurfaceGeometryTest.destroyingTheActivityWithANativeSurfaceReleasesEverything`.
- C3 (NATIVE fails completely): `HdrSurfaceTest.aCompleteNativeFailureLeavesTheSiblingUndrawn`.
- C4 (SDR): AT2.
- C5 (frame and seams): `ovt_tests_android_hdr` `hdr_frame:` cases (host), and
  `tools/tests/test_android_test_hooks_guard.py`.
- Option 1, condition 1 (capability flip): `HdrSurfaceTest.aCapabilityFlipWhileAttachedHandsTheWindowOver`.
- Forced HDR on the emulator (the real pl_opengl swapchain): `HdrSurfaceTest.forcedHdrTypesDrawThroughTheGlSwapchain`.

Emulator runs: _owed_ (Mac Mini before the push, then CI).
