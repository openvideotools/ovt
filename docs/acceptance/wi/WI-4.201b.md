# WI-4.201b acceptance record (fuzz_ebml_tree; AT3 of WI-4.201)

Machine: cloud container, Ubuntu 24.04 x86_64, clang 18 (libFuzzer, ASan, UBSan). Date: 2026-12-22.

## Test 1: 60 s run on the seed corpus (DoD rule 3)

```console
$ fuzz_ebml_tree -max_total_time=60 -max_len=4096 core/tests/fuzz/corpus/ebml_tree
Done 163293 runs in 61 second(s)
```

No crash, leak or sanitizer report. CI repeats this in `fuzz-smoke` and replays `corpus/ebml_tree/` and
`regressions/ebml_tree/` as the ctest `fuzz_ebml_tree_regress`.

## Test 2: 10 min nightly run (acceptance test 1 of the WI)

Runs in the `fuzz-nightly` lane (chapter 13 §13.7.1) once this target is on main; not run locally. Earlier, on the
same target against the part-a walker, a 5 min local run was also clean. A finding there is fixed, never waived.
