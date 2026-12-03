# WI-1.572 acceptance record

Part a (PR #604): the 10 `syn_h264_*` golden tests use generated corpora (tests/corpora/synthetic/recipes.json).
Hosted CI does not generate them, so those tests exit 77 (skipped) there. The record below is the Mac Mini run of
the container-path stream, the first time `h264_container_to_annexb` ran against the real file. The run of the full
10-test set is added when the PAFF stream's generation finishes.

## syn_h264_multislice_cavlc_mp4 (trace_headers and gstparse)

```console
WI-1.572a (PR #604 @ 00a6009) — syn_h264_multislice_cavlc_mp4 golden test on the Mac Mini, 2026-11-16 13:17 UTC
Machine: Mac16,10 Apple M4, macOS 15.8.2; preset macos-arm64-debug
Corpus: python3 -I tests/corpora/synthetic/generate.py --only syn_h264_multislice_cavlc_mp4 --out <dir> --check, in the ovt-oracles image (pinned encoders); hashes:
c6fe0640a2cb7d7561a40671b5e6334a9360602eeb267e86b4437361ca02e21d  syn_h264_multislice_cavlc
670a81ee31d36199d2d994e2d34a32789e71b7ca51330706d1b4ed4a997df72d  syn_h264_multislice_cavlc_mp4

$ OVT_CORPORA_DIR=<dir> OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "syntax_golden_h264_.*syn_h264_multislice_cavlc_mp4" --output-on-failure
Test project /Users/ovt-build/mxf-main/build/macos-arm64-debug
    Start 111: syntax_golden_h264_trace_headers_syn_h264_multislice_cavlc_mp4
    Start 137: syntax_golden_h264_gstparse_syn_h264_multislice_cavlc_mp4
1/2 Test #137: syntax_golden_h264_gstparse_syn_h264_multislice_cavlc_mp4 ........   Passed    0.22 sec
2/2 Test #111: syntax_golden_h264_trace_headers_syn_h264_multislice_cavlc_mp4 ...   Passed    0.22 sec

100% tests passed out of 2

Label Time Summary:
fast             =   0.44 sec*proc (2 tests)
golden           =   0.44 sec*proc (2 tests)
needs_corpus     =   0.44 sec*proc (2 tests)
syntax_golden    =   0.44 sec*proc (2 tests)

Total Test time (real) =   0.34 sec
rc=0
```

## Part c (PR #952): the 16 `syn_av1_*` streams (trace_headers and gstparse)

The `syn_av1_*` streams are generated corpora, so their 32 tests skip (exit 77) on hosted CI. The first Mini run at
51f85ac passed 31 of 32; `syntax_golden_av1_gstparse_syn_av1_tiles_cdef_lr` failed on `tg_end` and
`increment_tile_rows_log2`, which 2dfaf5e derives. The run below is at 2dfaf5e. The 21 `aom_av1_*` streams run on
hosted CI.

```console
WI-1.572c syn_av1 goldens rerun, PR #952 at 2dfaf5e11c10618b4ab00684638f7c451557d765 (2dfaf5e1 WI-1.572c: derive gstparse tg_end and increment_tile_rows_log2), 2026-12-01 19:36 UTC.
Mac Mini, Apple M4 (arm64), macOS 15.8.2. macos-arm64-debug, ovt_syntax_golden_run rebuilt. Local only.
Corpora: the same 16 syn_av1 streams in ~/wi1572/corp952 (generated with --check at 51f85ac, all rc=0; tests/corpora unchanged since then).

RESULT: 100% tests passed out of 32

$ OVT_CORPORA_DIR=~/wi1572/corp952 OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "syntax_golden_av1_.*syn_av1" --output-on-failure
Test project /Users/ovt-build/src/ovt/build/macos-arm64-debug
      Start 1678: syntax_golden_av1_gstparse_syn_av1_tiles_cdef_lr
      Start 1601: syntax_golden_av1_trace_headers_syn_av1_444_422_profile2
      Start 1603: syntax_golden_av1_trace_headers_syn_av1_annexb_obu_split
      Start 1604: syntax_golden_av1_trace_headers_syn_av1_deltaq
 1/32 Test #1601: syntax_golden_av1_trace_headers_syn_av1_444_422_profile2 .............   Passed    0.30 sec
      Start 1602: syntax_golden_av1_trace_headers_syn_av1_annexb
 2/32 Test #1603: syntax_golden_av1_trace_headers_syn_av1_annexb_obu_split .............   Passed    0.30 sec
      Start 1671: syntax_golden_av1_gstparse_syn_av1_hidden_altref_showexisting
 3/32 Test #1678: syntax_golden_av1_gstparse_syn_av1_tiles_cdef_lr .....................   Passed    0.31 sec
      Start 1665: syntax_golden_av1_gstparse_syn_av1_annexb
 4/32 Test #1604: syntax_golden_av1_trace_headers_syn_av1_deltaq .......................   Passed    0.31 sec
      Start 1666: syntax_golden_av1_gstparse_syn_av1_annexb_obu_split
 5/32 Test #1602: syntax_golden_av1_trace_headers_syn_av1_annexb .......................   Passed    0.06 sec
      Start 1667: syntax_golden_av1_gstparse_syn_av1_deltaq
 6/32 Test #1665: syntax_golden_av1_gstparse_syn_av1_annexb ............................   Passed    0.06 sec
      Start 1664: syntax_golden_av1_gstparse_syn_av1_444_422_profile2
 7/32 Test #1671: syntax_golden_av1_gstparse_syn_av1_hidden_altref_showexisting ........   Passed    0.06 sec
      Start 1672: syntax_golden_av1_gstparse_syn_av1_hlg_metadata
 8/32 Test #1666: syntax_golden_av1_gstparse_syn_av1_annexb_obu_split ..................   Passed    0.07 sec
      Start 1670: syntax_golden_av1_gstparse_syn_av1_gop60_1080p
 9/32 Test #1667: syntax_golden_av1_gstparse_syn_av1_deltaq ............................   Passed    0.06 sec
      Start 1676: syntax_golden_av1_gstparse_syn_av1_pq_hdr_obu
10/32 Test #1664: syntax_golden_av1_gstparse_syn_av1_444_422_profile2 ..................   Passed    0.08 sec
      Start 1613: syntax_golden_av1_trace_headers_syn_av1_pq_hdr_obu
11/32 Test #1672: syntax_golden_av1_gstparse_syn_av1_hlg_metadata ......................   Passed    0.08 sec
      Start 1668: syntax_golden_av1_gstparse_syn_av1_filmgrain_10bit
12/32 Test #1670: syntax_golden_av1_gstparse_syn_av1_gop60_1080p .......................   Passed    0.10 sec
      Start 1669: syntax_golden_av1_gstparse_syn_av1_globalmotion
13/32 Test #1676: syntax_golden_av1_gstparse_syn_av1_pq_hdr_obu ........................   Passed    0.09 sec
      Start 1679: syntax_golden_av1_gstparse_syn_av1_tools_all
14/32 Test #1613: syntax_golden_av1_trace_headers_syn_av1_pq_hdr_obu ...................   Passed    0.07 sec
      Start 1673: syntax_golden_av1_gstparse_syn_av1_intra_only_sframe_svc
15/32 Test #1669: syntax_golden_av1_gstparse_syn_av1_globalmotion ......................   Passed    0.05 sec
      Start 1677: syntax_golden_av1_gstparse_syn_av1_superres_scaled_refs
16/32 Test #1668: syntax_golden_av1_gstparse_syn_av1_filmgrain_10bit ...................   Passed    0.10 sec
      Start 1674: syntax_golden_av1_gstparse_syn_av1_lowoverhead
17/32 Test #1673: syntax_golden_av1_gstparse_syn_av1_intra_only_sframe_svc .............   Passed    0.06 sec
      Start 1675: syntax_golden_av1_gstparse_syn_av1_palette
18/32 Test #1679: syntax_golden_av1_gstparse_syn_av1_tools_all .........................   Passed    0.08 sec
      Start 1611: syntax_golden_av1_trace_headers_syn_av1_lowoverhead
19/32 Test #1677: syntax_golden_av1_gstparse_syn_av1_superres_scaled_refs ..............   Passed    0.07 sec
      Start 1610: syntax_golden_av1_trace_headers_syn_av1_intra_only_sframe_svc
20/32 Test #1674: syntax_golden_av1_gstparse_syn_av1_lowoverhead .......................   Passed    0.07 sec
      Start 1605: syntax_golden_av1_trace_headers_syn_av1_filmgrain_10bit
21/32 Test #1675: syntax_golden_av1_gstparse_syn_av1_palette ...........................   Passed    0.07 sec
      Start 1615: syntax_golden_av1_trace_headers_syn_av1_tiles_cdef_lr
22/32 Test #1611: syntax_golden_av1_trace_headers_syn_av1_lowoverhead ..................   Passed    0.07 sec
      Start 1609: syntax_golden_av1_trace_headers_syn_av1_hlg_metadata
23/32 Test #1610: syntax_golden_av1_trace_headers_syn_av1_intra_only_sframe_svc ........   Passed    0.06 sec
      Start 1614: syntax_golden_av1_trace_headers_syn_av1_superres_scaled_refs
24/32 Test #1605: syntax_golden_av1_trace_headers_syn_av1_filmgrain_10bit ..............   Passed    0.07 sec
      Start 1612: syntax_golden_av1_trace_headers_syn_av1_palette
25/32 Test #1615: syntax_golden_av1_trace_headers_syn_av1_tiles_cdef_lr ................   Passed    0.06 sec
      Start 1616: syntax_golden_av1_trace_headers_syn_av1_tools_all
26/32 Test #1609: syntax_golden_av1_trace_headers_syn_av1_hlg_metadata .................   Passed    0.06 sec
      Start 1607: syntax_golden_av1_trace_headers_syn_av1_gop60_1080p
27/32 Test #1614: syntax_golden_av1_trace_headers_syn_av1_superres_scaled_refs .........   Passed    0.06 sec
      Start 1608: syntax_golden_av1_trace_headers_syn_av1_hidden_altref_showexisting
28/32 Test #1612: syntax_golden_av1_trace_headers_syn_av1_palette ......................   Passed    0.05 sec
      Start 1606: syntax_golden_av1_trace_headers_syn_av1_globalmotion
29/32 Test #1616: syntax_golden_av1_trace_headers_syn_av1_tools_all ....................   Passed    0.07 sec
30/32 Test #1606: syntax_golden_av1_trace_headers_syn_av1_globalmotion .................   Passed    0.04 sec
31/32 Test #1608: syntax_golden_av1_trace_headers_syn_av1_hidden_altref_showexisting ...   Passed    0.06 sec
32/32 Test #1607: syntax_golden_av1_trace_headers_syn_av1_gop60_1080p ..................   Passed    0.08 sec

100% tests passed out of 32

Label Time Summary:
fast             =   3.14 sec*proc (32 tests)
golden           =   3.14 sec*proc (32 tests)
needs_corpus     =   3.14 sec*proc (32 tests)
syntax_golden    =   3.14 sec*proc (32 tests)

Total Test time (real) =   3.38 sec
```
