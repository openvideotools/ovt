# WI-1.126 acceptance record

`tools/trace_diff.py`, `tools/trace_names.json`, `tools/trace_names_jm.json` and the `syntax_trace_golden_<id>`
tests of `tests/golden/CMakeLists.txt` (registered with `ovt_add_golden_test`; no `regen_golden.py`, #842).

| Acceptance test | Automated test |
|---|---|
| 1. identical traces, diffed, exit code 0 | `tools/tests/test_trace_diff.py::test_identical_traces_exit_0` |
| 2. one bit-position mismatch: exit 1, element and both positions named | `tools/tests/test_trace_diff.py::test_one_bit_position_mismatch_exits_1_and_names_element_and_both_positions` |
| 3. `ctest -R syntax_trace_golden` on the `fast` corpora | `golden_syntax_trace_golden_<id>`, 59 tests (19 H.264, 40 HEVC), skipped (exit 77) where the corpus file is not fetched, failing under `OVT_REQUIRE_CORPORA=1`; run in hosted CI after `fetch_corpora.py --tags fast` |

Step 2 (names): `test_every_mapped_name_exists_in_the_spec`, `test_byte_arrays_are_names_cbs_prints`.
Step 3 (report: first 20 mismatches with both bit positions): `test_report_is_limited_to_20_mismatches`.
Step 4 (OVT normaliser into the `syntax-elements` family): `test_ovt_trace_aligns_to_the_ffmpeg_golden_exactly`
(a committed one-picture stream: FFmpeg `trace_headers` and `ovt syntax --trace` of the same file),
`test_av1_offsets_move_to_the_first_payload_bit`, `test_pictures_cuts_before_the_prefix_of_picture_n_plus_1`.
Step 5 glue: `ovt_golden_run` reads `.json.gz` goldens (`golden_isobmff_min_structural_gz`).

## Deviations / assumptions (#908)

- The tests compare every element except the byte arrays of `tools/trace_names.json`: `ovt syntax --trace` prints them
  as `--` with no per-byte data (chapter 12 §12.2.3.1). The WI-1.572 driver compares them from the RBSP.
- Names are compared as base names (subscripts removed) after `cbs_name_map.json` `rename` and
  `trace_headers_ignore.txt`, as WI-1.572 does (#603). A CBS read split in two (`general_reserved_zero_35bits`) matches
  OVT's single element.
- The tests are registered for the 59 Annex B goldens only. The other 29 goldens (MP4, Matroska, generated streams) were
  traced from a bitstream filter's output, and there is no AV1 `trace_headers` golden. The tool already converts AV1
  traces (OBU-header offsets move to the first payload bit).
- Every golden covers the first N pictures (`h26x-index.json`); `--pictures N` cuts OVT's trace where `gen_h26x.py`
  cut the stream. All slices of those pictures are compared, not only the first VCL unit of each frame, which is
  stricter than the WI text.
- `tools/trace_names_jm.json` is written from the WI-0.555 JM fixture; no JM `trace_dec.txt` was available here.
