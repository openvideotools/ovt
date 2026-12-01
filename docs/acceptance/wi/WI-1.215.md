# WI-1.215 acceptance record

## Owed real-file runs

AT2 (Pixel camera `.mp4`) has a synthetic `©xyz` test that runs on every CI platform. Its real-file half is
`misc_pixel_motion_photo: ©xyz equals ffprobe's location tag to 4 decimals (AT2)` in
`core/tests/container/decoders_udta_test.cpp`, tagged `[needs-corpus][slow]`. The corpus entry is a `manual_download`
maintainer capture with no file in the manifest yet, so the test skips everywhere. Owed once the capture is placed in
the corpus cache: run `ovt_tests_container "misc_pixel_motion_photo*"` with `OVT_REQUIRE_CORPORA=1` and record the
command, output, date and machine here.

AT1 `trkn` "3/12" on `syn_m4a_itunes`: recipe 70 now sets `-metadata track=3/12` (#936), and the corpus test asserts it.
The derivation is also asserted on a hand-built `ilst` on every CI platform.

## Mini commands (manual, corpus lanes skip in hosted CI)

Generate the synthetic corpora in the pinned oracle image, then run the corpus tests:

```sh
python3 -I tests/corpora/synthetic/generate.py --only syn_m4a_itunes --out ~/wi1215/corp --check
python3 -I tests/corpora/synthetic/generate.py --only syn_mp4_nero_chapters --out ~/wi1215/corp --check
OVT_REQUIRE_CORPORA=1 OVT_CORPORA_DIR=~/wi1215/corp ctest --preset macos-arm64-debug \
  -R "syn_m4a_itunes|syn_mp4_nero_chapters" --output-on-failure
```

AT3 oracle named by the spec (`MP4Box -info`): the test compares with `ffprobe -show_chapters`, which reads the same
`chpl`. For the MP4Box record, on the Mini in the oracle image:

```sh
MP4Box -info ~/wi1215/corp/syn_mp4_nero_chapters/syn_mp4_nero_chapters.mp4 | grep -i -A8 chapter
ffprobe -v error -show_chapters -of csv=p=0 -show_entries chapter=start_time \
  ~/wi1215/corp/syn_mp4_nero_chapters/syn_mp4_nero_chapters.mp4
```

Both lists of chapter start times must agree with the `chapters/chapter[i]/start_time` fields (100 ns ticks / 1e7).

## Mini record (AT1 and AT3 on the generated corpora): PASS

- Date 2026-12-01 09:22 UTC, head 57df000 (PR #938), Mac Mini, Apple M4 (arm64), macOS 15.8.2, preset `macos-arm64-debug`.
  `generate.py`, `MP4Box` (GPAC 2.4) and `ffprobe` (n7.1.1) ran in the pinned oracle image.
- Corpora generated with `--check` (rc 0), SHA-256 equal to the manifest: `syn_m4a_itunes`
  `6d2969572447fface970681797301857abf9a6b7fe63d813d2fe6ebf2e048114`, `syn_mp4_nero_chapters`
  `5ab80ab883b7d9d4c697327cb263d2fdec9c353fdd2e2889ca2a22e9acf74a35`.
- ctest 2 of 2 passed: `syn_m4a_itunes: ©nam is Title with well_known_type 1 (AT1)` and
  `syn_mp4_nero_chapters: chpl start times match ffprobe's chapters (AT3)`.
- `MP4Box -info` and `ffprobe -show_chapters` agree on the chapter starts: Opening 0.000 s, Middle 1.000 s,
  Ending 1.600 s. Full log: `mini-938-wi1215-at-20261201T092242Z.txt` (project files).
  (That file had no `trkn`; it is the file before recipe 70 gained `track=3/12`, #936.)

## Mini record (regenerated `syn_m4a_itunes` with `trkn`, #936): PASS

- Generation, 2026-12-01 11:06 UTC, head 4a67f0be, Mac Mini, Apple M4 (arm64), macOS 15.8.2; `generate.py`, `MP4Box`
  (GPAC 2.4) and `ffprobe` (n7.1.1) ran in the pinned oracle image. Source:
  `mini-936-syn-m4a-itunes-20261201T110626Z.txt` (project files).
- `syn_m4a_itunes.m4a` sha256
  `b779db9e39ba48fa1a2dc5d31cd2846a6dd8aba133c0d74d4586344ec22ea052`,
  45354 bytes (32 more than the file above).
  `MP4Box -info` shows "tracknum: 3 / 12" and `ffprobe -show_format` shows "TAG:track=3/12".
- Test run, 2026-12-01 13:03 UTC, head ce2031cd (the later commit f087e16e only wraps a line in this file), same Mini,
  preset `macos-arm64-debug`, `OVT_REQUIRE_CORPORA=1`: `generate.py --check` rc 0 with the sha256 above equal to the
  manifest; ctest 1 of 1 passed. Source: `mini-943-syn-m4a-itunes-20261201T130354Z.txt` (project files).
- The one test case `syn_m4a_itunes: ©nam is Title with well_known_type 1 (AT1)` also holds the unconditional
  `REQUIRE(trkn != nullptr)` and `trkn` value "3/12" assertions (the end of the same `TEST_CASE`), so the pass covers
  them. The test name only mentions ©nam.
