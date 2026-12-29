# WI-A.454 acceptance record

Spec: chapter 11 §11.5.5 and §11.10 WI-A.454. The HDR sibling (`HdrSurfaceView`) is PictureHost's NATIVE target on
Android: the host claims the sibling's window, the renderer presents the decoded picture into it, and the Qt window
cuts an alpha-0 hole over it only after a frame was presented without an error.

**What this record proves, and what it does not.** WI-A.454 proves the hand-over: a real decoded 10-bit PQ HEVC
picture (`tests/corpora/patterns/pq_patches_1000.mp4`, libovt-core's built-in playback decoder) reaches the sibling
through PictureHost, popups take it back to EMBEDDED and return it, and a render error never leaves a black hole. It
does not prove HDR pixels on an HDR panel: the emulator has no 10-bit window config (the output falls back to SRGB),
and View ▸ HDR output is enabled only where WI-4.458's display probe reports an HDR display, so the device test forces
the app's display caps (§11.10 WI-A.454 notes). The Lenovo Googlebook 15 record, on a real HDR display, is owed.

## Automated

| AT | Test |
| --- | --- |
| 1. Given NATIVE HDR mode, a popup over the picture makes the sibling `GONE` and the embedded picture visible; closing it brings the sibling back | `SiblingSurfaceTest.at1PopupHidesTheSiblingAndClosingItBringsNativeBack` (emulator; pixel check of the PQ patches in NATIVE and after the popup) |
| 2. Given NATIVE HDR mode, a rotation keeps `Selection.frame` and zoom and the sibling re-attaches | `SiblingSurfaceTest.at2RotationKeepsFrameAndZoomAndTheSiblingReattaches` (frame 1 at 200 %, rotated and back; claim, present and hole again each time) |
| D's M1: a NATIVE render error never cuts the hole and goes back to EMBEDDED | `SiblingSurfaceTest.m1ARenderErrorNeverCutsTheHoleAndGoesBackToEmbedded` (12-bit picture, R16F fallback forced) |
| D's M2: one owner of the sibling with two Picture hosts | `WI-A.454 (D's M2): two hosts on the one sibling: …` (ovt_tests_app_native_host) |
| P3 / S1: the bounded surfaceDestroyed hand-over, a window at the same address after a withdraw is new | `ovt_tests_app_window_handover` (8 cases) |

## Part b1: the WI-A.401b tests on PictureHost (Reviewer D's P5 table)

`HdrSurfaceTest` now drives PictureHost's one `VideoSurface`, NATIVE on the sibling's window, as WI-A.454 makes it.
Each test that shows a picture runs twice (D's P6): with the WI-0.052 pattern as a decoded picture
(`PictureHost::showPatternPictureForTest`, the same `build_pattern_frame` bytes the sibling's producer drew) and with
the decoded clip `pq_patches_1000.mp4`. View ▸ HDR output is set through a debug shell property, so the tests need no
key injection. D's early look: `/mnt/project-files/reviews/wi-A.454-b1-p5-early-look.md`.

| Old test | New test | New assertion |
| --- | --- | --- |
| AT1 `at1HdrDisplayPresentsThePatternInPq` | `at1HdrDisplayPresentsPqThroughPictureHost` | real HDR display; claim, present, hole cut; active encoding `Pq10` (`Hlg10` on an HLG-only panel, D's A1); `dataspace=BT2020_PQ`, no RND-0050; PASS only with a presented frame (#1736 refusal SKIPPED) |
| AT2 `at2SdrDisplayNeverRequestsNative` | same | real SDR display; HDR output unavailable, no claim, EMBEDDED `Srgb8` (D's A2); until b2 also the sibling's SDR pattern, no sibling VideoSurface, `dataspace=SRGB`; no RND-0050, no `NATIVE GL:` line |
| AT3 `at3RefusedDataspaceGivesSrgbWithOneRnd0050` | `at3RefusedDataspaceGivesEmbeddedSrgb8WithOneRnd0050` | real HDR display, dataspace refused (−22): one RND-0050, `dataspace=SRGB`, then EMBEDDED `Srgb8` (§10.4.3, the RND-0050 row): the host lets the window go, hole not cut, item frames drawn (D's A3), HDR output unavailable in libovt-render's probe and in View ▸ HDR output, no new claim, one RND-0050 Diagnostics row and no badge (§10.8, #1844) |
| `forcedHdrTypesDrawThroughTheGlSwapchain` | same | forced HDR display (the app's caps and the sibling's host backend; no longer `forceHdrTypes`, which made the sibling's own producer start NATIVE first): claim; `NATIVE GL:` line; NATIVE `Pq10`, or an SDR start (no 10-bit window config) with the renderer's 10-bit reason (word for word; on a real HDR panel also the Display panel's) that goes EMBEDDED `Srgb8` (§10.4.3, #1826) with one RND-0051 Diagnostics row and no badge (§10.8, #1844; part b2) |
| `uploadTimeOfA4k10BitPictureOnBothPlaneFormats` | same, unchanged in b1 | the sibling's own NATIVE producer still holds the window when PictureHost does not; it moves to an EMBEDDED context of its own in b2, with D's three conditions |
| C3 `aCompleteNativeFailureLeavesTheSiblingUndrawn` | `aCompleteNativeFailureStaysEmbeddedWithTheHoleNotCut` | every window surface fails: claim then release, never presented, RND reason in the panel, hole never cut, item keeps drawing, no window reference left (the producer gave its own up at the claim) and shell up (D's A4), no retry per draw over a hide/show, balanced after close |
| `aDowngradedNativeProducerGivesTheWindowBackWhenTheDisplayTurnsSdr` | `aDowngradedNativeStaysEmbeddedWhenTheDisplayFlips` | refused dataspace: EMBEDDED as AT3; a flip to SDR and back brings no new claim, no second RND-0050, no new window reference, no reference held anywhere |
| D's condition 1 `aCapabilityFlipWhileAttachedHandsTheWindowOver` | same | NATIVE; SDR flip: the host lets go, the renderer leaves the window; HDR again: NATIVE again; same window, held once by the host and none by the sibling's lifecycle; never both the sibling's own surface and PictureHost's renderer (D's A5, until b2); nothing left after close |

PictureHost goes back to EMBEDDED `Srgb8` when a NATIVE start on an Android window ends in `Srgb8` (`picture_host.cpp`,
after the retarget and after each NATIVE frame, for a dataspace refused after the EGL surface exists).

**The SDR NATIVE test switch** (`OvtNativeTest.allowSdrNativeForTest`, Reviewer D's four conditions): the emulators
have no 10-bit window config, so without it no NATIVE start there would stay on the window, and the hand-over tests
(`SiblingSurfaceTest` AT1 and AT2, the capability flip) could run only on the Fold. While it is on, a NATIVE start that
is SDR only for want of a 10-bit config (`kHdrReason10Bit`) stays on the window; a refused dataspace (RND-0050) still
goes EMBEDDED. It is off by default, `resetHdr` clears it, libovt-render logs `test switch allow_sdr_native=<0|1>`
when it changes, every `OVT_HDR_AT` line logged with it on ends in `allow_sdr_native=1` (never AT1 evidence), and
AT1, AT3, C3, the downgrade test and the forced-HDR test assert that it is off. It is reachable only through the
debug-only `OvtNativeTest` class: libovt_jni.so is one build for debug and release APKs, and its test hooks are
registered only on that class, which `tools/tests/test_android_test_hooks_guard.py` checks.

After a NATIVE failure on Android the host retries only when HDR output is turned off and on again (or the item moves
to another window); a re-probe of DisplayCaps (the Picture panel re-probes after a fallback, Android only) never clears
it (`native_surface_host.cpp`, §10.4.3 and the RND-0002 row, with a host test case).

## Part b2: the sibling's own producers removed

Since part b2 PictureHost's `VideoSurface` is the only producer of the sibling's window (#1763 ruling): the WI-0.052
GLES pattern producer and the sibling's own NATIVE `VideoSurface` are gone from `hdr_surface.cpp`, which keeps only the
window's books, and the pattern stays a debug `Picture` source of PictureHost. Every check this changed is in Reviewer
D's list (`/mnt/project-files/patches/wi-A.454/b2/removed-checks.md`, D's answer of 2026-12-28); none was removed.

| Check before b2 | After b2 |
| --- | --- |
| AT2: the SDR pattern holds the window, `dataspace=SRGB` in logcat | the window is attached (`ready`, held once by the lifecycle), neither the host nor the renderer holds it; the `dataspace=SRGB` grep goes with WI-0.052 AT2's new text (chapter 13 §13.4.4, #1845: EMBEDDED `Srgb8`, never claimed, no `NATIVE GL:`, no RND-0050) |
| AT2: the sibling made no `VideoSurface` | `tools/tests/test_android_sibling_draws_nothing.py`: no `VideoSurface`, `eglCreateWindowSurface`, `create_android_gl_output`, `ANativeWindow_lock` or `pl_` symbol in `hdr_surface.*` or `HdrSurfaceView.kt` |
| D's A5 in the flip test: never both the sibling's own surface and the renderer | "never two holders" at the same three points: while the renderer holds the window the lifecycle holds none, and while the lifecycle holds it the host does not (the reference hand-off at the claim stays) |
| Flip test after close: no sibling EGL surface or `VideoSurface` left | no window held, references balanced, the renderer on no window, the host's claim gone |
| Upload record: the sibling's NATIVE producer holds the window | a `VideoSurface` of the hook's own, EMBEDDED on a GLES context of its own (`embedded_upload_timing.cpp`), with D's three conditions: the line names that context's GL (`EMBEDDED GL: …`), the app is idle (no stream, no claim, the renderer on no window), and `WI-A.411.md` has an "EMBEDDED context" row |
| `HdrSurfaceGeometryTest` C2: destroy while the sibling's NATIVE producer holds the window | `HdrSurfaceTest.destroyingTheActivityWhileNativeReleasesEverything`: the Activity is recreated while PictureHost presents the clip NATIVE; the host publishes EMBEDDED, the handover kept its 250 ms bound (no "did not end within" line; the renderer may still hold its own reference when surfaceDestroyed returns, §11.5.5 item 6), the renderer then lets go of the old window by itself, before HDR output goes off (`nativeRendererHoldsOnlyPublished`), and holds no window afterwards, no BufferQueue abandoned and no EGL error in logcat, references balanced, the new shell up; with the SDR-native switch only where the GPU has no 10-bit window config (the emulators), without it on the Fold |
| `HdrSurfaceGeometryTest`: `inits`, `failures`, `ready` | unchanged; an initialisation is now the attach of a window |
| `HdrSurfaceState` fields `producer`, `egl_surface`, `video`, `presented`, `native_error`, `render_error` | gone with their code; the state has `native_build`, `hdr_disabled`, `held`, `ready`, `wanted` and `hdr_reason` |

## Device runs

Mac Mini, 2026-12-28, part b1 (records `/mnt/project-files/wi-A.454-b1-run4-result.md` and `-run5-result.md`), each
patch applied with `git am` on main `b5c0615`; debug and androidTest APKs, arm64-v8a; the b1 commit below as it was at
each run:

| Part | Commit | Result |
| --- | --- | --- |
| macOS `ovt_tests_app_native_host` | e5cb61ddc (and b0652e519) | 14 test cases, 663 assertions, all pass |
| macOS `ovt_tests_app_picture` | e5cb61ddc | 17 test cases, 2,168 assertions, all pass |
| macOS QML `tst_picture`, `tst_color_override` | e5cb61ddc | 25 and 10 passed, 0 failed |
| Emulator, `HdrSurfaceTest` alone, ×3 | b0652e519 | OK (8 tests) each run; AT2 `hdrCapable=false`; C3 RND-0002 |
| Emulator, `instrumented.sh` | b0652e519 | 43 run, 1 failure: `DisplayCapsProbeTest.forcedHdrTypesReachTheProbeAndTheApp`, which fails on main too |
| Pixel Fold, `HdrSurfaceTest` alone | b0652e519 | OK (8 tests): AT1 `Pq10` `dataspace=BT2020_PQ` ×2, AT3 one RND-0050 row and no badge ×2 |
| Emulator, `SiblingSurfaceTest` alone, ×2 | 3e27d5fe5 | OK (3 tests) each run, AT2 included |
| Pixel Fold, `SiblingSurfaceTest` alone | 723da0333 | OK (3 tests): AT2 `frame=1 zoom=2 reclaims=0` at `Pq10` |

The final commit differs from b0652e519 only by comments and by the Android-only condition on the re-probe in
`PictureView.qml` (Android behaves the same), and from 723da0333 and 3e27d5fe5 by test code in `HdrSurfaceTest.kt` and
one product line in `native_surface_host.cpp`, which `ovt_tests_app_native_host` covers.

Mac Mini, 2026-12-27 (run 4b, `/mnt/project-files/wi-A.454-stack-result-4b.md`): this stack (the M1 race fix
included) on main `d93c224`, local commit `229858817842d9df6603fb26d0a08f639e52e003`, debug and androidTest APKs,
arm64-v8a. `SiblingSurfaceTest` alone passed 8 of 8 runs, both cases each time:

- Android emulator on the Mac Mini (GLES 3.0 over Metal, `r16 no`, SDR window): 5 of 5. AT1 logged
  `AT1 PASS … nativeActive=true` with six neutral PQ patches rising from dark to bright in the NATIVE and the
  after-popup screenshots. M1: the host claimed, the 12-bit picture failed about 50 ms later (`failed=1`) and the
  host let the window go.
- Pixel Fold (Mali-G710, GLES 3.2, `r16 forced`): 3 of 3, the decoded PQ clip shown through the hole in NATIVE.
  This is the first NATIVE hand-over on real hardware.

The full instrumented suite ran twice on the emulator: AT1 failed once at "HDR output is on" (Ctrl+H reached Qt only
after both key-ups, with no focused view). That lost key is open issue #1782; the test waits only for the window focus,
as the other key tests do. M1 now counts the claim from its transitions (`SiblingWindow.claimsForTest`).

Mac Mini, 2026-12-27 (run 4c, `/mnt/project-files/wi-A.454-stack-result-4c-20261227T202301-cda8.md`): the final
test (patch stack 12) on main `d93c224`. `SiblingSurfaceTest` alone passed 3 of 3 on the emulator and 1 of 1 on the
Fold: AT1 each time with `hdrOutput=true` and `nativeActive=true`, M1 with `claims=1` and the panel's RND-0001
("12-bit planes need a sampleable r16 format"). No Ctrl+H was lost.

Mac Mini, 2026-12-28 (`/mnt/project-files/wi-A.454-part3-result.md`): PR #1799's head
`13f25f1db1a930d28f9f869e907c6a66fe3d12d1` on main `7522d00f6` (part 2 merged), debug and androidTest APKs,
arm64-v8a. `SiblingSurfaceTest` passed 3 of 3 on the emulator (API 36, `-gpu host`, 2560x1600) and 1 of 1 on the
Pixel Fold (Android 17, API 37): AT1 with `nativeActive=true` and the rising PQ patches, M1 with `claims=1` and
RND-0001. `DisplayCapsProbeTest` (3 tests) and `HdrSurfaceTest` (8 tests) passed on both, with the merged JNI test
table; no crash on either device.

Mac Mini, 2026-12-27 (`/mnt/project-files/wi-A.454-backing-result.md`), the opaque picture backing (#1784): patch
stack 12 plus the backing commit on main `d93c224` (`062e1f696`), before D's two test and comment fixes to it.
`SiblingSurfaceTest` passed 2 of 2 on the emulator (`-gpu host`) and 1 of 1 on the Pixel Fold: AT1 with
`nativeActive=true` and the rising PQ patches, so the backing does not cover the hole, and M1 with `claims=1`. An SDR
launch with no file showed the Welcome page and no part of the WI-0.052 test pattern. The SwiftShader half picture
of #1784 does not occur on that emulator, so the run could not show the fix of it.

Pending: the Lenovo Googlebook 15 on a real HDR display.
