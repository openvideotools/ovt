# WI-4.110 acceptance record

Spec version: 1.0-rc58 (see `docs/spec/00-front-matter.md`).

The cloud container this was written in has no libavcodec, no vcpkg and no corpus (the ITU conformance site is not
reachable), so the tests that need FFmpeg or the corpus run in CI and, for the slow streams, on the Mac Mini. What ran
here is stated per line.

## Test 1: field reference lists equal JM's (CVFI1_Sony_D, CVPA1_TOSHIBA_B)

Already covered on `main` by WI-1.122 (`h264_reflist_vs_jm: fast JVT streams`,
`core/tests/index/test_index_h264_dpb.cpp`):
both streams are in its list, against `tests/golden/h264/<id>.jm-reflist.txt.gz`, field POCs entry by entry. WI-4.110
changes nothing in `core/src/index/h264_dpb.cpp`: the field alternation of §8.2.4.2.5, the pairing (`second_field_of`)
and the shared display slot (`display_order.cpp`) are in place. No new test, no record to produce.

## Test 2: MBAFF field macroblock pairs sit on the pair's rows (CAMA1_Sony_C)

Automated, in `plugins/ovt-plugin-ffmpeg/tests/test_ffmpeg_blockparams.cpp`:

- `ffmpeg plugin: h264_mbaff_pairs_vs_jm: field macroblock pairs sit on the pair's rows` (`[slow][needs-corpus]`):
  structure `Mbaff`, the 16x32 pair rect on both macroblocks of a field pair, `pair_parity` 0 / 1, `mb_addr = 2 *
  pair + bottom`.
- `ffmpeg plugin: ffmpeg_avcmb_vs_jm on the MBAFF streams` and `ffmpeg_mbparams_vs_jm on CAMA1_Sony_C`: every
  macroblock is placed by the `mb_addr` the plugin reports and compared with JM's trace at JM's own address (mb_type,
  intra modes by 6.4.12.2, field flag), so a wrong pair placement shows as a mismatch of the intra16x16 positions.

Run: `ctest --preset linux-x64-debug -R "ffmpeg plugin: (h264_mbaff_pairs_vs_jm|ffmpeg_avcmb_vs_jm)"` with
`OVT_CORPORA_DIR` set. **Not run in the cloud container** (no FFmpeg, no corpus); CI and the Mini run them.

## Unit tests that ran in the container

`plugins/ovt-plugin-ffmpeg/tests/test_ffmpeg_h264_fields.cpp` (12 cases, tag `[fast]`): the picture structure read from
SPS / PPS / slice headers (frame, MBAFF, top and bottom field, scaling lists, malformed units, memory bound), the
pairing
rules, the MBAFF pair rects and addresses, and the extraction of a field (cells, block ids, vectors, slices, slot
usage).
They compiled with g++ (`-std=c++20 -Wall -Wextra`) against a minimal stand-in for Catch2 (the real one is not
installed here) and all 12 passed; the header reader also ran 300 000 random units under ASan + UBSan without a finding.
