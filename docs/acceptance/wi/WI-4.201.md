# WI-4.201 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, Clang 18.1.3, MKVToolNix 82.0 (`mkvinfo`, Ubuntu package).
Date: 2026-12-22. Spec version: see the PR body. Spec question: #1213.

## Test 1: `test1..test8.mkv` against `mkvinfo -v -v -z`

Automated: `corpus: Matroska test files test1, test3, test5 equal mkvinfo -v -v -z` (`[container][ebml][needs-corpus][needs-oracle:mkvinfo][fast]`),
the same for `test2, test6, test8` and for `test4` (`[slow]`). The test runs `mkvinfo -v -v -z`, takes every
`... at <offset> size <size> data size <n>` line that is not a `Frame` line and not an `EBML void` line, and compares the
`(offset, size)` set with the walker's (every node, every Cluster expanded). The walker's `Void` and `CRC-32` nodes and its
unknown-size elements are left out of the comparison (mkvinfo omits the CRC-32 elements, labels `Void` differently and
prints no size for unknown-size elements). Result on the files fetched from the manifest URLs (SHA-256 checked):

| file | elements (mkvinfo) | only in mkvinfo | only in walker |
|---|---|---|---|
| test1 | 2715 | 0 | 0 |
| test2 | 1957 | 0 | 0 |
| test3 | 1957 | 0 | 0 |
| test4 | 5968 | 0 | 0 (after the resync of #1213 point 4) |
| test5 | 2094 | 0 | 0 |
| test6 | 2665 | 0 | 0 |
| test8 | 1944 | 0 | 0 |

`test7.mkv` is the damaged file of the suite; mkvinfo's output for it contains its own junk heuristics ("Known element,
but invalid at this position", 391 570-byte `Interlaced`), so equality is not claimed. The test `corpus: test7 ... is
walked to the end` checks that the walk completes, finds the Clusters and reports the planted ids as `CNT-EBML-0005`.
Spec question #1213 point 5 proposes this reading of the acceptance test.

```console
$ mkvinfo -v -v -z test1.mkv | grep -c ' at [0-9]* size'
8450          # includes Frame lines; 2715 element lines
$ OVT_CORPORA_DIR=/tmp/corp OVT_REQUIRE_CORPORA=1 ./ovt_tests_container_ebml "[ebml]"
All tests passed (145 assertions in 19 test cases)
```

## Test 2: live-recorded WebM with unknown-size `Segment`/`Cluster`s

Automated, synthetic: `ebml walk: unknown-size Segment and Clusters are walked to the next sibling` (4 unknown-size
Clusters, Cues after them, a second EBML header after the Segment ends it). On the real file:
`corpus: test4 (live recording, unknown-size Segment and Clusters) finds every Cluster`: `test4.mkv` has an
unknown-size Segment and 36 unknown-size Clusters; the walker finds 36 Cluster nodes and mkvinfo prints 36.

## Test 3: `fuzz_ebml_tree` for 10 min under ASan/UBSan (`fuzz-nightly`)

The 10-minute run belongs to the nightly lane. Local run before the PR (clang 18, `-fsanitize=fuzzer,address,undefined`,
`-max_len=4096`, seeds = `core/tests/fuzz/corpus/ebml_tree/`): see the PR body for the final stats. The regression
replay `fuzz_ebml_tree_regress` runs the seeds on every compiler.
