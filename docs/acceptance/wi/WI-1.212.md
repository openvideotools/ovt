# WI-1.212 acceptance record

Spec version: 1.0-rc55. Date: 2026-11-29. Commit: 36980f50 (PR #875).

## Test 1: `dashif_sidx_m4s`, sidx references and moof offsets

Machine: Apple M4 (arm64) Mac mini, macOS 15.8.2, preset `macos-arm64-debug`, target `ovt_tests_container`.
Corpus: `dashif_sidx_m4s` (`DASH_vodvideo_Track4.m4v`, checksum verified by the fetch script).

The file is an OnDemand profile file: a top `sidx` whose references are type 1 and lead to child `sidx` boxes
(each followed by its `ssix`, `moof` and `mdat`). The test follows the hierarchy, collects the absolute offset
of every media reference in order and compares the list with the offsets of the `moof` boxes the walker found.
Every media reference must also end at a top-level box start or at the end of the file.

```console
$ OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 ovt_tests_container "dashif_sidx_m4s*"
Filters: "dashif_sidx_m4s*"
===============================================================================
All tests passed (1773 assertions in 2 test cases)
exit code: 0
```

The two cases are `dashif_sidx_m4s: every sidx reference matches its fragments` (WI-1.219 timeline) and
`dashif_sidx_m4s: sidx absolute offsets are the moof offsets the walker finds` (this WI).

Tests 2 and 3 are automated (`emsg version 1 with the ID3 scheme lists the frame ids`,
`an mfra at the end of the file: mfro.size equals the mfra size`) and run in every CI lane.
