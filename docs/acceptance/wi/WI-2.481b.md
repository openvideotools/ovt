# WI-2.481b acceptance record: picture overlay plumbing

AT1 to AT3 are automated in `ovt_tests_app_models` (`test_picture_overlays.cpp`, fake `FrameAnalysisStore` and a
recording `VideoSurface`) and run wherever the Picture host is built (Qt 6.7 or later with libovt-render). The
end-to-end check that the overlays draw on a real RHI surface of OVT Studio is owed from the Mac Mini, because no CI
job runs the GUI on a display with a decoded stream.

**Status: recorded (Mini), automated part passed 6/6.** The manual Studio check was not run (no GUI control on the Mini session).

## Automated tests

| Given/When/Then | Test |
|---|---|
| AT1: analysed frame, F3, set carries `OverlayModes::config()` plus probe/selection | `picture_overlays: F3 on an analysed frame reaches the surface with the host's fields merged` |
| AT2: missing analysis, pending, one request, overlays on `arrived` | `picture_overlays: a missing FrameAnalysis shows nothing, asks once and fills in on arrival` |
| AT3: overlays shown, picture-only mode, empty set at once | `picture_overlays: a picture-only mode clears the overlays at once` |

AT3 uses mode 11 ("Plain picture"): the F1 of the WI text is "Coding flow / partitions" in the §11.4.2 table
(spec question #1102, `SPEC-ASSUMPTION(#1102)` in the test).

## Mac Mini run

`OVT_REQUIRE_CORPORA=1` makes a missing corpus a failure. A skipped test is not a pass: a run with a Skipped line is
not a record.

```sh
cmake --preset macos-arm64-release
cmake --build --preset macos-arm64-release --target ovt_tests_app_models ovt_tests_app_picture
OVT_REQUIRE_CORPORA=1 ctest --test-dir build/macos-arm64-release -R "picture_overlays|PictureHost" --output-on-failure
```

Then open `syn_h265_gop60_1080p` in OVT Studio, press `F3`, and confirm motion-vector arrows over the picture, the
"analysis pending" band before the analysis arrives, and a clean picture on `F11`. Record the commit, the date, a
description of the machine (model and OS, no hostname) and the output, with no local paths.

### Result

- Date: 2026-12-19. Commit: main `18cc7397` (#1080).
- Machine: Apple M4, macOS 15.8.2, `macos-arm64-debug` (GUI on), `OVT_REQUIRE_CORPORA=1`.
- Result: 6 of 6 passed, 0 skipped, exit 0, total 6.74 s.

```text
1/6 picture_overlays: F3 on an analysed frame reaches the surface with the host's fields merged ... Passed 0.09 s
2/6 a new picture is fitted and centred like PictureHost's zoom 0 ... Passed 0.03 s
3/6 picture_overlays: a picture-only mode clears the overlays at once ... Passed 0.09 s
4/6 OverlayModes: AT2 on syn_h265_gop60_1080p through the file-open chain (QP 0-51) ... Passed 1.14 s
5/6 picture_overlays: a missing FrameAnalysis shows nothing, asks once and fills in on arrival ... Passed 0.29 s
6/6 OverlayModes: AT2 on syn_av1_tiles_cdef_lr through the file-open chain (QP 0-255) ... Passed 0.58 s
100% tests passed, 0 tests failed out of 6
```

Manual check in OVT Studio (`F3` arrows, pending band, clean `F11` picture): not run; no GUI control was available.
