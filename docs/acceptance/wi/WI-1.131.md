# WI-1.131 acceptance record

Real-corpus run of acceptance tests 1 and 2 (recipe 4 `syn_h264_multislice_cavlc` and recipe 29
`syn_h264_multislice_cavlc_mp4`), plus the acceptance-test-3 corpus case (`mkv_test5`). The automated tests are in
`core/tests/index/container_stream_test.cpp`. CI skips the corpus cases when the corpus isn't present, so this record
shows them running against the real files.

Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2. Preset `macos-arm64-debug`, target `ovt_tests_index_builder`.
Date: 2026-12-01 23:57 UTC. Commit: main at 578d1d7b9927e5f09d2a630940edd03f017dd9ef (PR #958). Spec version:
1.0-rc67. Nothing was installed.

## Corpus

- `mkv_test5`: fetched with `tools/fetch_corpora.py --ids mkv_test5` and verified against the manifest.
- `syn_h264_multislice_cavlc` and `syn_h264_multislice_cavlc_mp4` are synthetic, so `fetch_corpora.py` refuses
  them. They were regenerated in the pinned oracle image with `generate.py --only <id> --check` (rc=0). Both match
  the manifest:
  - `c6fe0640a2cb7d7561a40671b5e6334a9360602eeb267e86b4437361ca02e21d  syn_h264_multislice_cavlc`
  - `670a81ee31d36199d2d994e2d34a32789e71b7ca51330706d1b4ed4a997df72d  syn_h264_multislice_cavlc_mp4`

## Result: PASS

All 12 "container stream" cases passed and none were skipped. Setting `OVT_REQUIRE_CORPORA=1` makes a missing corpus
file fail instead of skip.

```text
$ OVT_CORPORA_DIR=<corpus dir> OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "container stream" --output-on-failure
 1/12 Test #1069: container stream: the unit count is the nal_count sum plus the sample-entry parameter sets .............   Passed    0.02 sec
 2/12 Test #1072: container stream: Matroska goes through libavformat and equals its twin (acceptance test 3, fixture) ...   Passed    0.04 sec
 3/12 Test #1078: container stream: track_index -1 picks the first H264/H265/AV1 video track (acceptance test 4) .........   Passed    0.05 sec
 4/12 Test #1084: container stream: avcC / hvcC / av1C records ...........................................................   Passed    0.01 sec
 5/12 Test #1088: container stream: a fragmented MP4 walks the fragment samples like the moov ones .......................   Passed    0.04 sec
 6/12 Test #1090: container stream: elementary streams keep their single track ...........................................   Passed    0.02 sec
 7/12 Test #1097: container stream: a NAL length that overruns its sample is CNT-9001 ....................................   Passed    0.03 sec
 8/12 Test #1098: container stream: avc1 MP4 equals its Annex B twin (acceptance test 2, fixture) ........................   Passed    0.06 sec
 9/12 Test #1111: container stream: hvc1 and av01 MP4s equal their twins (acceptance test 2, fixture) ....................   Passed    0.10 sec
10/12 Test #1068: container stream: syn_h264_multislice_cavlc_mp4 units match extract_samples (acceptance test 1) ........   Passed    0.39 sec
11/12 Test #1067: container stream: syn_h264_multislice_cavlc_mp4 equals its Annex B twin (acceptance test 2) ............   Passed    0.71 sec
12/12 Test #1083: container stream: a Matroska H.264 corpus entry equals its Annex B twin (acceptance test 3) ............   Passed    7.56 sec

100% tests passed out of 12

Label Time Summary:
container       =   9.04 sec*proc (12 tests)
fast            =   9.04 sec*proc (12 tests)
index           =   9.04 sec*proc (12 tests)
needs_corpus    =   8.66 sec*proc (3 tests)
unit            =   9.04 sec*proc (12 tests)

Total Test time (real) =  10.82 sec
```
