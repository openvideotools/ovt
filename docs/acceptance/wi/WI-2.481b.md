# WI-2.481b acceptance record: picture overlay plumbing

AT1 to AT3 are automated in `ovt_tests_app_models` (`test_picture_overlays.cpp`, fake `FrameAnalysisStore` and a
recording `VideoSurface`) and run wherever the Picture host is built (Qt 6.7 or later with libovt-render). The
end-to-end check that the overlays draw on a real RHI surface of OVT Studio is owed from the Mac Mini, because no CI
job runs the GUI on a display with a decoded stream.

**Status: manual record owed (Mini).** Nothing below has been run yet.

## Automated tests

| Given/When/Then | Test |
|---|---|
| AT1: analysed frame, F3, set carries `OverlayModes::config()` plus probe/selection | `picture_overlays: F3 on an analysed frame reaches the surface with the host's fields merged` |
| AT2: missing analysis, pending, one request, overlays on `arrived` | `picture_overlays: a missing FrameAnalysis shows nothing, asks once and fills in on arrival` |
| AT3: overlays shown, picture-only mode, empty set at once | `picture_overlays: a picture-only mode clears the overlays at once` |

AT3 uses mode 11 ("Plain picture"): the F1 of the WI text is "Coding flow / partitions" in the §11.4.2 table
(spec question #1102, `SPEC-ASSUMPTION(#1102)` in the test).

## Mac Mini run (owed)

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
