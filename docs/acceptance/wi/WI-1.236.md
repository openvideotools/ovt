# WI-1.236 acceptance record

Machine: cloud container, Linux x86_64, Python 3.11, no C++ build needed. Date: 2026-12-19.
Corpus: MPEG FileFormatConformance at 767a5bcb9fa4841d1b3bb0ca112a6e7d4c6bf067 (the pin of
`tools/registry_inputs/INPUTS.sha256`), the 230 `*_gpac.json` dumps under `data/file_features/` (plain JSON, no Git LFS).

| Given/When/Then | Test |
|---|---|
| AT1: `tools/golden.py coverage` prints hand-decoder coverage ≥ 95 % of the boxes the corpus exercises | `tools/tests/test_golden.py` (synthetic dumps: counting, gate, metric, A9 fourccs); real corpus: `OVT_FFC_FEATURES=<dir> pytest tools/tests/test_golden.py::test_real_corpus_meets_95_percent` and the manual run below |
| AT2: every name of the field maps is a field some hand decoder emits | `test_field_map_values_are_emitted_by_decoders`; `python3 -I tools/golden.py check-maps` → `0 unknown field names` |

Command and output (twice, byte-identical):

```text
$ python3 -I tools/golden.py coverage --features <FileFormatConformance>/data/file_features
files read: 230
distinct box types exercised: 238, decoded: 177 (74.4 %)
(box type, file) pairs exercised: 6309, decoded: 6023 (95.5 %)
hand-decoder coverage (files): 95.5 % (minimum 95.0 %)
```

AT1 reading: "≥ 95 % of boxes exercised" is taken as (box type, file) pairs; by distinct box type the figure is
74.4 % (`--metric types`). The 61 uncovered types (hint tracks, `mebx` keys, `vvcC`/`vvnC`, `ienc`/`iaux`, `lhvC`,
`mvcC`, `svcC`, `iods`, ...) are listed by `--list-uncovered`. Ruled in spec issue #1109 (amendment pass 70, rc95); the
assumption marker is gone.
