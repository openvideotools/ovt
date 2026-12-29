# WI-A.411 acceptance record

Spec: WI-A.411 is added by spec pass 96 (#1736, Reviewer D's ruling). On a GLES pl_gpu without a sampleable R16
UNORM (GLES 3.0 without EXT_texture_norm16: the Mini's Android emulator, CI's Mesa GLES 3.0 lane), 9- to 11-bit
planes are uploaded as R16F holding the half float of code / 65535 (render/src/pipeline/plane_format.h). 12-bit
planes are refused there with `RND-0001 picture rejected: 12-bit planes need a sampleable r16 format`.

## Automated (CI)

| AT | Test |
| --- | --- |
| 1. Under GLES 3.0 a 10-bit PQ luma ramp 0..1023 uploads as R16F and reads back exactly | `render_plane_format: a 10-bit PQ luma ramp 0..1023 uploads and samples exactly on GLES` (gles lane) |
| 2. 12-bit is refused with RND-0001 | `render_plane_format: 12-bit planes are refused on the R16F fallback` (both lanes) |
| 3. ES 3.2 stays R16 UNORM, failing if norm16 is missing | the same ramp case in `render [gles_r16] cases on GLES 3.2 with EXT_texture_norm16` (OVT_REQUIRE_R16) |
| 4. `ovt doctor` reports gpu.r16_unorm | `render_plane_format: ovt doctor's gpu probe reports r16_unorm` |
| 5. 4K 10-bit upload time on a device, fallback forced | `HdrSurfaceTest.uploadTimeOfA4k10BitPictureOnBothPlaneFormats`, record below |

Reviewer D's conditions (early look, 12-27): codes 1 to 3 are half subnormals at the code / 65535 scale, and a GPU may
flush them to 0 when it samples. `half_subnormals_sampled()` samples them on the NATIVE pl_gpu, and the `NATIVE GL:`
logcat line says `subnormals yes|no|n/a` on every device run. On the host: `render_plane_format: half subnormal codes
1-3 survive sampling on the test GPU`. It is fixed only if a real device logs `no`. D's optional check is
`render_plane_format: R16 and the forced R16F fallback render alike at zoom 1.5` (GLES 3.2 lane, within 1/1023 on a
BT.709 picture) and, D's addition, `render_android_native_gl: R16 and the forced R16F fallback agree on a PQ picture at
zoom 1.5 to Pq10` (PQ to a Pq10 window with the source's peak and primaries, ToneMap::None: within 1/1023, 2/1023 at
most).

Also: `render_plane_format: every 11-bit code survives code / 65535 as a half float` (each code 0..2047, and 1024 of
the 2048 12-bit codes above that merge), `the forced R16F fallback is exact where R16 exists too` (10 and 11 bits),
and WI-A.401b's `a 10-bit 4:2:0 limited-range BT.2020 PQ frame renders on the NATIVE GL path`, which now draws on
both lanes.

## AT5: device upload time (record)

```sh
adb shell am instrument -w -e class \
  org.openvideotools.studio.HdrSurfaceTest#uploadTimeOfA4k10BitPictureOnBothPlaneFormats <runner>
adb logcat -d | grep 'OVT_HDR_AT: A411-UPLOAD'
```

Each run logs two lines, `force_half=0` (the device's own format) and `force_half=1` (the fallback forced), with the
median and maximum `set_frame` time of 20 uploads of a 3840x2160 10-bit 4:2:0 picture. The time is the CPU
conversion plus the GL upload call, as the app's UI thread sees it, not GPU completion. The trailing `gl='…, r16
yes|no|forced, subnormals yes|no'` says which format `force_half=0` used and whether codes 1-3 survive.

| Date | Device | GL (from the line, incl. subnormals) | force_half=0 median / max ms | force_half=1 median / max ms |
| --- | --- | --- | --- | --- |
| 2026-12-27 | Pixel Fold (Mali-G710), unfolded, on the Mac Mini runner | OpenGL ES 3.2 v1.r54p3, compute no, r16 yes, subnormals yes | 3.19 / 24.28 (R16 UNORM) | 13.05 / 16.89 (R16F) |
| 2026-12-27 | Android emulator ovt-api36-arm64 on the Mac Mini (M4) | OpenGL ES 3.0 (4.1 Metal - 89.4), compute no, r16 no, subnormals yes | 17.26 / 19.89 (R16F: no R16) | 18.99 / 22.58 (R16F) |
| 2026-12-28 | Pixel Fold (Mali-G710), unfolded, on the Mac Mini runner; EMBEDDED context (the hook's own GLES context and `VideoSurface`, app idle) | OpenGL ES 3.2 v1.r54p3, compute no, r16 yes, subnormals yes | 3.12 / 22.06 (R16 UNORM) | 13.00 / 18.66 (R16F) |
| 2026-12-28 | Android emulator ovt-api36-arm64 on the Mac Mini (M4), load about 24 (CI running); EMBEDDED context | OpenGL ES 3.0 (4.1 Metal - 89.4), compute no, r16 no, subnormals yes | 14.26 / 43.73 (R16F: no R16) | 15.13 / 35.84 (R16F) |

The two 2026-12-27 rows ran on the sibling's own NATIVE `VideoSurface`, which WI-A.454 part b2 removes (PictureHost
is the sibling window's only producer, #1763). So since b2 the hook times the upload on a `VideoSurface` of its own,
EMBEDDED on a GLES context of its own, with the app idle (Reviewer D's three conditions). Its line names that
context's GL with the NATIVE line's own words, `EMBEDDED GL: GL_VERSION …, compute yes|no, r16 yes|no|forced,
subnormals yes|no|n/a` (libovt-render's `gl_caps_words`, taken before the fallback is forced), so that the R16F rows
compare with the 2026-12-27 ones, and the rows from then on say "EMBEDDED context". The `set_frame` work timed (CPU
conversion and the GL upload call) is the same on both targets.

The 2026-12-28 rows: `HdrSurfaceTest#uploadTimeOfA4k10BitPictureOnBothPlaneFormats` on the debug APK of main
b5c0615 with WI-A.454 part b1 and b2's first commit (the EMBEDDED-context hook), Mini result file
`wi-A.454-b2-run1-result.md`. The emulator ran while CI used the Mini, so its times are high; the 2026-12-27 rows
are the unloaded ones.

The 2026-12-27 runs: the debug APK of 0001+0002, whose native code is built RelWithDebInfo (`ovt.nativeBuildType` default,
android/app/build.gradle.kts), not -O0. Full log: the Mini's result file of 2026-12-27. The fallback's extra cost on
the Fold (about 10 ms per 4K picture) is the scalar CPU conversion; a SIMD conversion is follow-up #1741. Devices
with EXT_texture_norm16 (the Fold) never take the fallback outside this test. "compute no" on ES 3.2 is libplacebo's
own rule (GL_ARB_compute_shader or GL 4.3 only, never GLES), the known gap of #1534.

Budget check (AT5): the worst forced-fallback upload, 22.58 ms (max, emulator), is far inside the `pixel-tablet`
first-frame budgets of chapter 14 §14.9.3 (`bench_render_first_frame` ≤ 150 ms warm; `bench_first_frame_*` ≤ 1 500 ms
HW on Android), and no device logged `subnormals no`. So neither result calls for a `spec-question`. On Android the
switch is the debug JNI hook (adb can't set an app's environment); `OVT_RENDER_FORCE_NO_R16=1` is the host form
(spec-question #1748, ruled by Reviewer D: the hook satisfies AT5).
