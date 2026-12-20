# WI-1.126 acceptance record

`tools/trace_diff.py`, its name tables and the `syntax_trace_golden_<id>` tests of `tests/golden/CMakeLists.txt`
(registered with `ovt_add_golden_test`; no `regen_golden.py`, #842).

| Acceptance test | Automated test |
|---|---|
| 1. identical traces, diffed, exit code 0 | `tools/tests/test_trace_diff.py::test_identical_traces_exit_0` |
| 2. one bit-position mismatch: exit 1, element and both positions named | `tools/tests/test_trace_diff.py::test_one_bit_position_mismatch_exits_1_and_names_element_and_both_positions` |
| 3. `ctest -R syntax_trace_golden` on the `fast` corpora | `golden_syntax_trace_golden_<id>`, 59 tests (19 H.264, 40 HEVC), skipped (exit 77) where the corpus file is not fetched, failing under `OVT_REQUIRE_CORPORA=1`; run in hosted CI after `fetch_corpora.py --tags fast` |

Step 2 (names): `test_every_mapped_name_exists_in_the_spec`, `test_byte_arrays_are_names_cbs_prints`; step 3 (report):
`test_report_is_limited_to_20_mismatches`. Step 4 (OVT normaliser): `test_ovt_trace_aligns_to_the_ffmpeg_golden_exactly`
(a committed one-picture stream), `test_av1_offsets_move_to_the_first_payload_bit`,
`test_pictures_cuts_before_the_prefix_of_picture_n_plus_1`.
Step 5: `ovt_golden_run` reads `.json.gz` goldens (`golden_isobmff_min_structural_gz`).

## Deviations / assumptions (#908)

- A byte array (printed as `--`) is compared as one collapsed element on name, first bit and total length (#908); the
  bytes stay with the WI-1.572 driver.
- Names compare as base names after `cbs_name_map.json` `rename` and `trace_headers_ignore.txt`, as WI-1.572 does
  (#603); a CBS read split in two (`general_reserved_zero_35bits`) matches OVT's single element.
- Part a registers the 59 Annex B goldens; part b so far adds the 11 generated Annex B streams (`syn_*.264/.265`, 70
  tests). Containers (no `ovt syntax` unit map yet; WI-1.126c) and AV1 (no golden yet; WI-1.126d) wait, #921.
- `--pictures N` cuts OVT's trace like `gen_h26x.py` (`h26x-index.json`); all slices of those pictures are compared,
  which is stricter than the WI text.
- `tools/trace_names_jm.json` is written from the WI-0.555 JM fixture; no JM `trace_dec.txt` was available here.

## Record: slow trace tests (CI skips them)

2026-11-29, macOS 15.8.2 on an Apple M4, `macos-arm64-debug`, PR head 4f59d3b, 38 JVT streams,
`OVT_REQUIRE_CORPORA=1 ctest -R golden_syntax_trace_golden_jvt_CA(MA1_Sony_C|PAMA3_Sand_F)`:
2 of 2 passed, 0 skipped (0.67 s and 0.71 s).

## Record: WI-1.126b generated streams (hosted CI has no `syn_*` corpus, so these skip there)

2026-11-30, macOS 15.8.2 on an Apple M4, `macos-arm64-debug`, PR head 71ee1b7, the 11 `syn_*` streams regenerated in the
oracle image (sha256 equal to the manifest), `OVT_REQUIRE_CORPORA=1 ctest -R syntax_trace_golden_syn_`: 11 of 11 passed,
0 skipped (WI-1.126b block, `docs/spec/07-bitstream-and-decoders.md`).

## Record: WI-1.126d AV1 streams

37 `syntax_trace_golden_<id>` tests, one per `trace_headers` golden of `tests/golden/av1-index.json` (21 `aom_*`
conformance streams, 16 `syn_av1_*`; the 9 `syn_av1_*` not tagged `fast` are `SLOW`), plus
`golden_syntax_trace_golden_all_registered` (WI-1.126d AT2: no `fast` stream with a golden is unregistered; the 18
container-carried H.264/HEVC streams are reported as pending WI-1.126c). AV1 rules (#990): `--pictures` counts temporal
units; a trace without temporal delimiters (Matroska) gets one per sample; unary runs, `lr_unit_shift` and
`tx_mode_select` are compared in CBS's form; `zero_bit`, `trailing_zero_bits` and `tile_size_minus_1` are not
compared (unit tests `test_av1_*` in `tools/tests/test_trace_diff.py`).

2026-12-05, Ubuntu 24.04 x86_64 cloud container, GCC 13.3, `linux-x64-debug` (system dependencies), base main 5d48dab,
`tools/fetch_corpora.py --sources aom --tags fast`, `ctest -R "syntax_trace_golden_(aom|syn_av1)|all_registered"`:
22 of 22 run passed (21 `aom_*`, the registration check), 16 `syn_av1_*` skipped (generated corpus not available here).
Output of `aom_av1_1_b8_05_mv` identical over two runs (sha256 `db7a687c…`).

2026-12-07, GitHub-hosted `ubuntu-22.04` runner (image 20261129.378.1), nightly run 47816803885, job `corpora-linux`,
main 745d657 (after #1018), `linux-x64-release`, generated `syn-streams` corpus, `OVT_REQUIRE_CORPORA=1`,
`ctest -L "needs_corpus|slow" -LE needs_corpus_demo`: all 16 `golden_syntax_trace_golden_syn_av1_*` passed, 0 skipped
(the 7 `fast` streams and the 9 `SLOW` ones, including `syn_av1_annexb`, `syn_av1_annexb_obu_split` and
`syn_av1_lowoverhead`). The 6 that failed in nightly run 47640836069 (MP4 sample layout, Annex B without
`obu_size`, ns() values) now pass. None of the job's 26 failures is a `syntax_trace_golden` test; all 26 also failed in
run 47640836069.

## WI-1.126c: container-carried H.264/HEVC streams

| Acceptance test | Automated test |
|---|---|
| 1. every `fast` container-carried H.264/HEVC stream with a `trace_headers` golden is green | `golden_syntax_trace_golden_<id>` × 16: `mkv_test3`, `mkv_test5`, `mpegff_hevc_dual_track`, `mpegff_hvc1_only`, `ytugc_clip01`, `ytugc_clip03`, `syn_h264_multislice_cavlc_mp4`, `syn_h265_hdr10plus`, `syn_h265_main10_hev1`, `syn_h265_main10_pq_hdr`, `syn_h265_pq_colr_only`, `syn_pat_{hlg_patches,p3_saturation,pq_patches_1000,sdr709_ramp,siting_checker}` (run with `--container`) |
| 2. the two `gop60_1080p` streams green against the file the oracle traced | `golden_syntax_trace_golden_syn_h264_gop60_1080p`, `golden_syntax_trace_golden_syn_h265_gop60_1080p` |
| 3. no `fast` H.264/HEVC stream with a golden is unregistered | `golden_syntax_trace_golden_all_registered` (WI-1.126d's check; nothing is pending any more); 88 H.264/HEVC `syntax_trace_golden_<id>` tests (59 + 11 + 18) |

Step 1: both `gop60_1080p` goldens were traced from the `.mp4`: `h26x-index.json` `input_sha256` is the manifest's
`.mp4` hash (`7293709b…` H.264, `16175b03…` HEVC), and the `.mp4` is the entry's primary file, which `@CORPUS@` resolves
to. The same holds for `syn_h265_hdr10plus` and `syn_h265_main10_pq_hdr`.

Unit matching (`tools/trace_diff.py --container`): `test_repeated_sample_entry_parameter_sets_match_the_single_ovt_copy`,
`test_hev1_sample_entry_copy_before_in_band_sets_is_a_repeat`, `test_avcc_sets_after_the_sei_of_the_first_sample_match_ovt_sets_before_it`,
`test_a_repeat_must_be_an_exact_copy_of_a_matched_unit`, `test_a_slice_is_never_a_repeat`; opaque H.265 extensions:
`test_vps_extension_bits_are_one_collapsed_element_that_may_end_with_the_trailing_bits`,
`test_a_coverage_only_extension_echoes_the_golden_elements_inside_it`, `test_a_coverage_only_extension_needs_syn_h265_0004`.
Header-stripped Matroska (`core/src/index/unit_source.cpp`, #992 item 3): `container stream: a header-stripped Matroska
corpus entry equals its Annex B twin (WI-1.126c, #992)`.

### Record: local run, 2026-12-05

Ubuntu 24.04 cloud container, GCC 13, `linux-x64-debug` with system packages, corpora from `tools/fetch_corpora.py
--ids mkv_test3,mkv_test5,mpegff_hevc_dual_track,mpegff_hvc1_only,ytugc_clip01,ytugc_clip03`:
`OVT_REQUIRE_CORPORA=1 ctest -R "syntax_trace_golden_(mkv|mpegff|ytugc)"`: 6 of 6 passed. The 12 `syn_*` streams need the
pinned encoders of the oracle image (not available here; hosted CI has no `syn_*` corpus either), so they run on the Mac
Mini with `OVT_REQUIRE_CORPORA=1`; that record follows below. As a check of the matching itself, local x264/x265 MP4s
(avc1, avc3, hvc1, hev1, and Matroska copies) with an IDR/IRAP every 3 pictures were traced the way `gen_h26x.py` does
(FFmpeg 6.1 `*_mp4toannexb` + `trace_headers`) and `trace_diff.py ovt --container` reproduced each golden exactly.
