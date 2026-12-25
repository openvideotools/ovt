# WI-4.106 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, flatc 2.0.8 (system).
Date: 2026-11-16 (first record), re-run 2026-12-20 on the part c head. Spec version: 1.0-rc97.
Commits: part a PR #607 (7f90f1a), part b PR #971 (a483f53), part c (this record's pull request).

The container cannot fetch vcpkg or the third-party source archives (403 from the proxy), so the full
`cmake --preset linux-x64-debug` configure does not complete here. The new sources, tests and fuzz target were
compiled on their own against the system FlatBuffers/fmt/Catch2 with the `ovt::flags` warning set
(`-Wall -Wextra -Wshadow -Wconversion -Wsign-conversion -Wold-style-cast -Werror`), with a stub for
`ovt::model::to_json` (the JSON test file `test_analysis_verify_report_json.cpp` needs the embedded .bfbs and
runs in the hosted CI only). The hosted CI of the pull request is the authoritative run of every ctest.

## Acceptance test 3: one flipped sample names its coordinate (automated)

`ovt_tests_analysis`, test case `verify_mode: one flipped sample is a VER-0001 that names its coordinate (AT3)`
(core/tests/analysis/test_analysis_verify_mode.cpp): the oracle's luma sample (5,3) is xor-ed with 0x10;
`compare_frame` returns one Error `VER-0001 "reconstruction mismatch at (5,3) plane 0: a != b"`,
`first_mismatch_x/y = 5/3`, `plane_mismatch_mask = 1`, `max_abs_diff = 16`, and the 4x2 heat map has bit 0 set in
cell (1,0) only.

```console
$ ./tests   # ASan + UBSan build (-fsanitize=address,undefined), 2026-12-20, ovt_tests_analysis verify cases only
All tests passed (232 assertions in 7 test cases)
```

## Step 5: identical inputs give an empty report; a corrupted plane gives VER-0001 with positions

Test cases `verify_mode: identical inputs give an empty, passing result and report` and
`verify_mode: chroma mismatch, tolerance and the 100-position cap` (the second also checks the 100-position cap,
`--tolerance`, a missing plane, a geometry mismatch and 10-bit planes). Determinism (§0.7.5): the same
`ReportBuilder` finishes to identical bytes twice, and `report_json` returns the same text twice.

## D.3.19 hashes

`verify_mode: MD5 matches RFC 1321 test vectors` ("" , "abc", a 1027-byte message fed in uneven pieces);
`... D.3.19 MD5 packs 8-bit samples as one byte and wider samples little-endian`;
`... D.3.19 CRC is the augmented CRC-16/CCITT` (check value 0xE5CC of "123456789");
`... D.3.19 checksum sums the data bytes xor the (x, y) mask` (hand-computed 2x2, 10-bit and x >= 256 cases).

## Fuzz target (DoD item 3)

`core/tests/fuzz/fuzz_verify_mode.cpp`, seeds in `corpus/verify_mode/`, libFuzzer with ASan + UBSan:

```console
$ ./fuzz -max_total_time=60 -max_len=20000 work      # 2026-11-16, Clang 18 libFuzzer
...
Done 846772 runs in 61 second(s)
$ ./ovt_fuzz_verify_mode_regress regressions/verify_mode corpus/verify_mode   # 2026-12-20, GCC 13 ASan+UBSan
fuzz regress: 2 inputs replayed
```

No crash, timeout or leak. The replay test `fuzz_verify_mode_regress` replays the two seeds; the hosted
`fuzz-smoke` job runs the target for 60 s on every pull request.

**Finding 1 (2026-12-21, hosted fuzz-smoke shard 2, run 50727749099): out of memory.** `FrameInfo.coded_size`
sized the heat map, so a buffer claiming 65 535 × 65 535 over 64 × 64 planes allocated a 268 MB map per compare
(libFuzzer: peak RSS 3.7 GB over the 2 GB limit). Fix: the map geometry is bounded by the luma plane compared and
by 16 896 samples per side. Reproducer `regressions/verify_mode/oom_coded_size_65535_over_64x64_planes.bin`
(634 bytes, rebuilt from the analysis since the artifact could not be fetched); unit test "an oversized coded_size
does not size the heat map".

```console
$ ./ovt_fuzz_verify_mode_regress regressions/verify_mode   # before the fix, GCC 13 ASan+UBSan
fuzz regress: 1 inputs replayed                            # peak RSS 833 MB
$ ./ovt_fuzz_verify_mode_regress regressions/verify_mode corpus/verify_mode   # after the fix
fuzz regress: 3 inputs replayed                            # peak RSS under 1 MB
```

## Acceptance tests 1 and 2 (pending: hardware and corpus)

AT1 (HEVC_v1 `de265` vs `hm`, zero `VER-*` on all Main/Main10 streams) and AT2 (`PICSIZE_A_Bossen_1` MD5 and
x265 `--hash 2/3` CRC/checksum variants, `VER-0004` absent) need the HEVC conformance corpus, the `hm` plugin
build (`OVT_BUILD_PLUGIN_HM=ON`, WI-4.105) and a driver that decodes with two plugins and feeds the
comparator. The driver exists since WI-2.521d: `ovt analyze <stream> --plugin de265 --range 0-9 --verify-with hm
-f json` runs the comparator through the public `ovt_verify_*` handle (chapter 12 §12.3.10) and exits 8 on a
mismatch (`ovt verify`, WI-4.543, is still to come). The HEVC conformance corpus and the `hm` plugin are only on
the Mac Mini, so AT1 and AT2 are to be recorded there; this record is amended then.
