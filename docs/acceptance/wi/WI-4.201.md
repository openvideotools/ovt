# WI-4.201 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, Clang 18.1.3, MKVToolNix 82.0 (`mkvinfo`). Date: 2026-12-22.
Spec question: #1213.

## Test 1: `test1..test8.mkv` against `mkvinfo -v -v -z`

Automated: the `corpus: Matroska test files ...` cases of `ebml_walk_test.cpp` (`[needs-oracle:mkvinfo]`) compare the
`(offset, size)` set of every `... at <offset> size <size> data size <n>` line (no `Frame`, no `EBML void`) with the
walker's nodes, every Cluster expanded; the walker's `Void`, `CRC-32` and unknown-size elements are left out (mkvinfo
omits or does not size them). Result on the manifest files: test1 2715, test2 1957, test3 1957, test4 5968, test5 2094,
test6 2665, test8 1944 elements, none only in mkvinfo, none only in the walker. `test7.mkv` (damaged) is compared on
every element mkvinfo reports as valid (#1213 point 5): mkvinfo's "Unknown element" and "invalid at this position"
entries and everything under them are left out, and so is the walker's one element that runs past its parent
(`CNT-EBML-0003`, at 451451), which mkvinfo skips a byte into; Clusters and `CNT-EBML-0005` are checked as well.

## Test 2: unknown-size `Segment` and `Cluster`s

Synthetic: `ebml walk: unknown-size Segment and Clusters are walked to the next sibling`. Real file: `test4.mkv` has an
unknown-size Segment and 36 unknown-size Clusters, junk before the first level-1 element (resynchronised, `CNT-EBML-0001`);
the walker finds 36 Cluster nodes, as mkvinfo does.

## Test 3: `fuzz_ebml_tree`

The 10 minutes belong to the nightly lane. Before the PR: clang 18, ASan and UBSan, 5 min and 100 s runs from the seeds in
`core/tests/fuzz/corpus/ebml_tree/`, no finding. `fuzz_ebml_tree_regress` replays the seeds on every compiler.
