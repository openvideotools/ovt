# WI-2.481 acceptance record: overlay modes F1-F12, toggles, Legend panel

AT1 and the flag-driven half of AT2 are automated and run in CI (`ovt_tests_app_models`). The end-to-end AT2 on real
streams needs the corpus, Qt and the analysis plugins together, which no CI job has, so its record is owed from the
Mac Mini.

**Status: recorded 2026-12-19 (Mac Mini); both tests Passed, 0 skipped.**

## Tests that need the Mini

| Given/When/Then | Test |
|---|---|
| AT2 (HEVC): analysed frame, F5, legend shows QP 0-51 | `OverlayModes: AT2 on syn_h265_gop60_1080p through the file-open chain (QP 0-51)` |
| AT2 (AV1): analysed frame, F5, legend shows QP 0-255 | `OverlayModes: AT2 on syn_av1_tiles_cdef_lr through the file-open chain (QP 0-255)` |

`OVT_REQUIRE_CORPORA=1` makes a missing corpus a failure, so a skip cannot count as a pass. Both tests also SKIP
without an analysis plugin for the codec; a run with a Skipped line is not a record.

```console
$ cmake --preset macos-arm64-release
$ cmake --build --preset macos-arm64-release --target ovt_tests_app_models
$ OVT_CORPORA_DIR=~/wi2481/corpora OVT_REQUIRE_CORPORA=1 ctest --test-dir build/macos-arm64-release \
    -R "OverlayModes: AT2" --output-on-failure
```

Corpora: `syn_h265_gop60_1080p` and `syn_av1_tiles_cdef_lr`, fetched with `tools/fetch_corpora.py` into
`~/wi2481/corpora`. Expected: both tests Passed (not Skipped). Record below: date, machine, commit, the ctest output.

## Mac Mini run

- Date: 2026-12-19
- Machine: Mac Mini, Apple M4, macOS 15.8.2, Qt 6.8.3
- Commit: main 17477cd9
- Environment: `OVT_REQUIRE_CORPORA=1`; plugins aom, de265, ffmpeg and ffmpeg_hevc loaded.
- Load average during the run: 56 / 82 / 121.

**Deviation from the command above:** the Mini's `macos-arm64-release` build directory has the GUI off, so the run
used the debug preset, which has it on: `ctest --preset macos-arm64-debug -R "OverlayModes: AT2"`.

| Test | Result | Time | Assertions |
|---|---|---|---|
| `OverlayModes: AT2 on syn_av1_tiles_cdef_lr through the file-open chain (QP 0-255)` | Passed | 1.01 s | 11 |
| `OverlayModes: AT2 on syn_h265_gop60_1080p through the file-open chain (QP 0-51)` | Passed | 1.45 s | 11 |

0 tests skipped; ctest exit code 0.
