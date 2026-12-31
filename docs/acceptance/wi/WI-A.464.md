# WI-A.464 acceptance record

NATIVE HDR under the player chrome (chapter 11 §11.10 WI-A.464, §11.5.5 items 2–3, §11.5.8). Label
`needs-hardware:android-hdr`; the device is the Pixel Fold. Acceptance test 2 follows Reviewer D's accepted answer of
`spec-question` #2055: per channel within ±12 of 0.9·`#181D24` + 0.1·P (P the patch without the sheet; a patch that reads
≥ 250 without the sheet may be clipped, so only the lower bound applies to it), a span check (covered max − min ≥ half
of 0.1 × the uncovered max − min, per channel) and an order check (no decrease by more than 2). Each patch is read at
its centre column, only on rows where nothing but the sheet's fill lies over the picture (the sheet's texts, controls
and Rectangles are measured from their own rectangles).

**Run 3, the record:** the Mac Mini's Remote Control session, 2026-12-30 19:34–20:23 Pacific, on PR #2059 head
`1dddfcfe872594f4ac3d7bf88ecef48305108add` (arm64 FOSS debug, `assembleFossDebug` + `assembleFossDebugAndroidTest`,
installed with `install -r`). `SheetBlendTest` (JVM): 7 tests, 0 failures. Run file: `patches/wi-A.464/run.md`
(project files). Runs 1 and 2 (same day) found two faults in the test, not the app: a stale sheet rectangle, then
sample rows on the Layers sheet's chips. Both were fixed before run 3. In all three runs the SurfaceView stayed
`BT2020_PQ`/`DEVICE` in every state.

Device setup kept from runs 1–2: a watcher that sends BACK to the 16 KB App Compatibility dialog, a wake loop with
`input keyevent 0`, one sleep/wake after each `cmd device_state` change (SystemUI's fold overlay), and on the emulator
`immersive_mode_confirmations=confirmed` for the run (restored afterwards).

## Automated tests

| Acceptance line | Test |
|---|---|
| AT1, automated half: with NATIVE on, the controls, each sheet (Info, Info at full height, Layers, More) and the pinned cards keep the sibling VISIBLE and held, the renderer presenting, `nativeActive=true`, no NATIVE leave, `encoding=Pq10` on HDR hardware | `SiblingSurfaceTest#a464PlayerChromeKeepsNative` |
| AT2: each patch under a sheet is the sheet fill's blend over it, with the span and order checks | `SiblingSurfaceTest#a464PlayerChromeKeepsNative`, checked by `SheetBlend`; `SheetBlendTest#aSheetOverTheLivePictureBlends`, `#layersReadsOnlyTheFreeFillOverThePicture` |
| AT2 fails on a picture that is not live under the sheet | `SheetBlendTest#blackOrHiddenPictureUnderTheSheetFails`, `#aMissingOrClearSheetFails`, `#aColouredOrReorderedPictureFails`; device: `SiblingSurfaceTest#a464BrokenSheetIsCaught` (`-e a464Broken 1`) |

## Results

| Device / posture | `a464PlayerChromeKeepsNative` | `a464BrokenSheetIsCaught` |
|---|---|---|
| Pixel Fold, folded (outer display 1080 × 2092, 411 dp) | OK (68.7 s) | OK (12.3 s), both variants caught |
| Pixel Fold, unfolded (inner display 2208 × 1840, 841 dp) | OK (73.4 s) | OK (15.0 s), both variants caught |
| Emulator `ovt-api36-arm64`, 1080 × 2400 at 320 dpi (540 dp), run 1 | OK (18.6 s) | OK (14.8 s), both variants caught |
| Emulator, run 2 | OK (19.5 s) | not run |

The emulator ran on SwiftShader, so its picture results are not proven on a real GPU.

## AT1: SurfaceFlinger per held state (Pixel Fold)

`dumpsys SurfaceFlinger` during each state's 8 s hold. Both postures, every state (controls, info, infofull, layers,
more, cards) gave:

- SurfaceView(BLAST): `dataspace=BT2020_PQ`, `composition=DEVICE`
- MainActivity layer: `dataspace=0x188a0000`, `composition=DEVICE`
- display HDR event: `numHdrLayers(2)`, `desiredRatio(8.00)`

The automated half held in every state too: sibling shown and held, `nativeActive=true`, `encoding=Pq10`, no leave.

## AT2: Pixel Fold, folded (bottom sheets, the posture that counts)

Reference without the chrome: `[(11,11,11), (148,148,148), (184,184,184), (234,234,234), (251,251,251), (255,255,255)]`.

| Sheet | Patches judged | Unclipped | Free rows per patch | Verdict |
|---|---|---|---|---|
| Info (274 dp peek) | 0 | – | 0 (overlap −8 dp: the peek stays below the picture) | not judged |
| Info at full height | 6 | 4 | 166, 292, 260, 292, 292, 292 | blend OK |
| Layers | 6 | 4 | 13, 13, 73, 73, 73, 135 | blend OK |
| More | 6 | 4 | 106, 82, 106, 135, 135, 135 | blend OK |

Measured covered values against the formula's, unclipped patches 1 to 4. Patches 5 and 6 are clipped, so only the
lower bound applies to them.

| Sheet | P1 | P2 | P3 | P4 |
|---|---|---|---|---|
| Info at full height | (23,27,34) vs (23,27,34) | (38,40,47) vs (36,41,47) | (41,45,52) vs (40,45,51) | (54,56,64) vs (45,50,56), **+9/+6/+8** |
| Layers | (23,27,34) vs (23,27,34) | (38,40,47) vs (37,41,47) | (42,44,52) vs (40,45,51) | (52,56,63) vs (45,50,56), **+7/+6/+7** |
| More | (23,27,34) vs (23,27,34) | (38,40,47) vs (36,41,47) | (41,45,52) vs (40,45,51) | (53,56,63) vs (45,50,56), **+8/+6/+7** |

Patches 5 and 6 under the sheets read (63–66, 67–68, 74–76) and (73–76, 76–78, 83–85), above their lower bounds of
about (35, 39, 46). Patch 4 (1000 cd/m²) sits +6 to +9 above the code-value formula in every sheet, within ±12. That
fits the Fold compositing the PQ layer a little brighter than the formula predicts in its upper mid-tones. Reviewer D
asked for these values to be kept, so that a later pass can tighten the bound.

Broken variants, folded (Info at full height):

- **Black PQ picture:** under the sheet `[(22,26,33) ×4, (24,28,35), (22,26,33)]`, so it fails with "patch 2 R is 22 under
  the sheet, not 36 ± 12".
- **Hidden sibling:** the NATIVE check fails ("the sibling is not shown and held … hostHolds=false visible=false"), and
  the blend fails too ("patch 2 R is 23 under the sheet, not 36 ± 12").

## AT2: Pixel Fold, unfolded (side sheets)

Reference: `[(11,11,11), (154,154,154), (192,192,192), (241,241,241), (251,251,251), (255,255,255)]`. Each side sheet
covers only patches 5 and 6, both clipped, so this posture checks the lower bound only.

| Sheet | Patches judged | Unclipped | Under it | Verdict |
|---|---|---|---|---|
| Info, Info at full height | 5, 6 | 0 | (71,73,80), (82,86,93) | blend OK |
| Layers | 5, 6 | 0 | (71,73,80), (82,86,93) | blend OK |
| More | 5, 6 | 0 | (71,73,80), (82,86,93) | blend OK |

Broken variants, unfolded:

- **Black picture:** reads (24,28,35) and (22,26,33), so it fails with "patch 1 R is 24 under the sheet, not 47 ± 12".
- **Hidden sibling:** the NATIVE check fails, and the blend fails with "patch 1 R is 28 …".

## AT2: emulator (540 dp)

Reference: `[(35,35,35), (140,140,140), (165,165,165), (211,211,211), (240,240,240), (255,255,255)]`.

- **Info at full height:** 6 patches judged, 5 unclipped. It reads `[(25,29,35), (36,40,46), (38,42,48), (43,47,53),
  (46,50,56), (47,51,57)]` against the formula's `[(25,30,36), (36,40,46), (38,43,49), (43,47,53), (46,50,56),
  (47,52,58)]`, all within 1: blend OK.
- **Info peek, Layers and More:** these lie below the picture on this screen (overlap −174 and −54 dp), so they are
  logged and not judged. Off the emulator, a bottom sheet must judge.
- **Broken variants:** caught. Black fails "patch 3 R is 22 …, not 38 ± 12", and the hidden sibling fails the NATIVE
  check and the blend.

## AT3 (owner, by eye)

**Owed.** Karl was not at the Fold during the runs. Still to record: one sentence on whether the part of the picture
outside an open sheet keeps its HDR brightness.
