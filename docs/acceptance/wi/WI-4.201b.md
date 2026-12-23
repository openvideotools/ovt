# WI-4.201b acceptance record (fuzz_ebml_tree; AT3 of WI-4.201)

Machine: cloud container, Ubuntu 24.04 x86_64, clang 18 (libFuzzer, ASan, UBSan). Date: 2026-12-22.

## Test 1: 60 s run on the seed corpus (DoD rule 3)

```console
$ fuzz_ebml_tree -max_total_time=60 -max_len=4096 core/tests/fuzz/corpus/ebml_tree
Done 163293 runs in 61 second(s)
```

No crash, leak or sanitizer report. CI repeats this in `fuzz-smoke` and replays `corpus/ebml_tree/` and
`regressions/ebml_tree/` as the ctest `fuzz_ebml_tree_regress`.

## Test 2: nightly run (acceptance test 1 of the WI)

`nightly` run 51293799222 on main 542d086 (includes c817549), job `fuzz-nightly (5)`, 2026-12-23. The target ran from
the 10 seeds for 1 201 s under ASan/UBSan:

```console
Done 518831 runs in 1201 second(s)
stat::peak_rss_mb:              754
```

No crash, leak, timeout or sanitizer report; peak RSS 754 MB against the 2 048 MB limit, so `kMaxNodes` stays as is.
<https://github.com/openvideotools/ovt/actions/runs/51293799222/job/158451402262>

## Seeds

All 10 seeds are synthetic. A seed trimmed from a real Matroska test file is not added: `tests/corpora/LICENSES.md`
lists `mkv_test1..8` as "treated as not redistributable".
