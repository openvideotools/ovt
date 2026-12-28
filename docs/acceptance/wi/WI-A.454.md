# WI-A.454 acceptance record

Spec: chapter 11 §11.5.5 and §11.10 WI-A.454. The HDR sibling (`HdrSurfaceView`) is PictureHost's NATIVE target on
Android: the host claims the sibling's window, the renderer presents the decoded picture into it, and the Qt window
cuts an alpha-0 hole over it only after a frame was presented without an error.

**What this record proves, and what it does not.** WI-A.454 proves the hand-over: a real decoded 10-bit PQ HEVC
picture (`tests/corpora/patterns/pq_patches_1000.mp4`, libovt-core's built-in playback decoder) reaches the sibling
through PictureHost, popups take it back to EMBEDDED and return it, and a render error never leaves a black hole. It
does not prove HDR pixels on an HDR panel: the emulator has no 10-bit window config (the output falls back to SRGB),
and View ▸ HDR output is enabled only where WI-4.458's display probe reports an HDR display, so the device test forces
the app's display caps (SPEC-ASSUMPTION(#1769)). The Lenovo Googlebook 15 record, on a real HDR display, is owed.

## Automated

| AT | Test |
| --- | --- |
| 1. Given NATIVE HDR mode, a popup over the picture makes the sibling `GONE` and the embedded picture visible; closing it brings the sibling back | `SiblingSurfaceTest.at1PopupHidesTheSiblingAndClosingItBringsNativeBack` (emulator; pixel check of the PQ patches in NATIVE and after the popup) |
| 2. Rotation keeps `Selection.frame` and zoom and re-attaches the sibling | WI-A.454b |
| D's M1: a NATIVE render error never cuts the hole and goes back to EMBEDDED | `SiblingSurfaceTest.m1ARenderErrorNeverCutsTheHoleAndGoesBackToEmbedded` (12-bit picture, R16F fallback forced) |
| D's M2: one owner of the sibling with two Picture hosts | `WI-A.454 (D's M2): two hosts on the one sibling: …` (ovt_tests_app_native_host) |
| P3 / S1: the bounded surfaceDestroyed hand-over, a window at the same address after a withdraw is new | `ovt_tests_app_window_handover` (8 cases) |

## Device runs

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
