# WI-4.201a acceptance record (reader core and AT1, AT2; AT3 is WI-4.201b)

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0 (ASan, UBSan), MKVToolNix 82.0. Date: 2026-12-22.
Spec question: #1213 (Reviewer D's ruling).

**A skip is not a pass.** The corpus cases skip when the corpus file is missing; with `OVT_REQUIRE_CORPORA=1` a missing file
fails instead. Only a run with that variable set and no skipped case counts.

## Test 1: `test1..test8.mkv` against the mkvinfo goldens

Goldens: `tests/golden/ebml/mkv_test<N>.mkvinfo-spans.txt`, `E`/`U`/`X` lines from `mkvinfo -v -v -z` (format in the
script header). Regenerate or verify (needs `mkvinfo` v82.0 and the corpus; not part of the fast lane):

```console
$ python3 -I tools/gen_ebml_goldens.py --corpora "$OVT_CORPORA_DIR"
$ python3 -I tools/gen_ebml_goldens.py --check --corpora "$OVT_CORPORA_DIR"; echo $?
0
```

Run (the corpus fetched by `tools/fetch_corpora.py`; locally the test sources were compiled by hand with GCC and linked
with the module objects, CI builds `ovt_tests_container`):

```console
$ OVT_CORPORA_DIR=/tmp/corp OVT_REQUIRE_CORPORA=1 ovt_tests_container "[ebml]"
All tests passed (172 assertions in 19 test cases)
```

The walker's `(offset, size)` set equals the golden for test1, 2, 3, 4, 5, 6, 8 with no exclusion (the test asserts
that those goldens have no `X` line and that no node carries `CNT-EBML-0003`). test7 (damaged) is compared without the
106 `X` entries (mkvinfo's "Unknown element" / "invalid at this position" and what is printed under them) and without the
one node at offset 451451 that runs past its parent (`CNT-EBML-0003`; the test asserts there is exactly that one).
The Void and CRC-32 nodes and unknown-size elements are left out of every comparison (mkvinfo omits, relabels or does not
size them). test7 needs the owner's confirmation (#1213 point 5).

## Test 2: unknown-size `Segment` and `Cluster`s

Synthetic: `ebml walk: unknown-size Segment and Clusters are walked to the next sibling`. Real file: `test4.mkv` has an
unknown-size Segment, junk before the first level-1 element (resynchronised, `CNT-EBML-0001`) and 36 unknown-size
Clusters; the walker finds all 36.
