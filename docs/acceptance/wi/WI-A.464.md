# WI-A.464 acceptance record

NATIVE HDR under the player chrome (chapter 11 §11.10 WI-A.464, §11.5.5 items 2–3, §11.5.8). Label
`needs-hardware:android-hdr`; the device at hand is the Pixel Fold. Acceptance test 2 follows Reviewer D's accepted
answer of `spec-question` #2055 (the sheet's own 90 % blend, a span check and an order check, not 40–60 %).

**Status: device run pending.** The Mac Mini session runs `patches/wi-A.464/run.md` (project files) and this record is
filled from its result before the PR merges.

## Automated tests

| Acceptance line | Test |
|---|---|
| AT1, automated half: with NATIVE on, the controls, each sheet (Info, Layers, More) and the pinned cards keep the sibling VISIBLE and held, the renderer presenting, `nativeActive=true`, no NATIVE leave, and `encoding=Pq10` on HDR hardware | `SiblingSurfaceTest#a464PlayerChromeKeepsNative` (instrumented; the CI emulator with `allowSdrNativeForTest`, the Fold below) |
| AT2: each patch under a sheet is the sheet fill's blend over the same patch without it (±12 per channel), the covered span is at least half of 0.1 × the uncovered span, the covered values don't decrease by more than 2 | `SiblingSurfaceTest#a464PlayerChromeKeepsNative` (the screenshots), checked by `SheetBlend`; `SheetBlendTest` (JVM, `testFossDebugUnitTest`) feeds it live and broken read-outs |
| AT2 fails on a picture that is not live under the sheet (coordinator and Reviewer D, #2055) | `SheetBlendTest#blackOrHiddenPictureUnderTheSheetFails`, `#aMissingOrClearSheetFails`, `#aColouredOrReorderedPictureFails`; on the device `SiblingSurfaceTest#a464BrokenSheetIsCaught` (`-e a464Broken 1`: a black PQ picture and a hidden sibling under the Layers sheet) |

## Pixel Fold

_To be filled from the run: commit, unfolded and folded results (AT2 on hardware needs the folded run: each of Info,
Layers and More judged ≥ 3 patches with ≥ 2 unclipped, Reviewer D; the unfolded side sheets cover only the two
clipped patches), the `OVT: A464 AT2` lines (measured covered values,
which Reviewer D asked to keep so a later pass can tighten the ±12), and per state the SurfaceView's `dataspace` and HWC
`composition` from `dumpsys SurfaceFlinger` during the hold._

## Emulator

_To be filled from the run (two runs, `allowSdrNativeForTest`) and from the CI emulator's log (the
`OVT: A464 AT2 <sheet> judged <n> patches, <m> unclipped` lines)._

## AT3 (owner, by eye)

_Karl: whether the uncovered picture keeps its HDR brightness while a sheet is open, if he is at the Fold during the
run; otherwise recorded as owed._
