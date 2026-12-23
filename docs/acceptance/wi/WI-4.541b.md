# WI-4.541b acceptance record (chapter 12 §12.4; part b of the §16.2.6 split of WI-4.541)

WI-4.541b has one acceptance test (AT1): `export_yuview.py` on the `fast` AV1 corpus produces a CSV that passes
`tools/yuview_csv_lint.py` (WI-2.584).

## AT1: OWED

AT1 is **owed**. It needs two things that do not exist yet:

1. `tools/yuview_csv_lint.py` from WI-2.584 (listed under Depends on; not on `main`).
2. A run of `python/examples/export_yuview.py` on the `fast` AV1 corpus. WI-4.545's `python-test` CI job (its AT1)
   runs the examples on the `fast` corpus; this record points to that run once it exists.

WI-4.541 is not Done until the line below is filled in.

| Date | Run or command | Linter | Result |
|---|---|---|---|
| _owed_ | _WI-4.545 `python-test` run URL_ | `tools/yuview_csv_lint.py` at _commit_ | _pending_ |

## Interim test (not AT1)

`python/tests/test_analysis.py::test_export_yuview_example` runs `export_yuview.py` in every CI build tree as CTest
`python_analysis_pytest`. It differs from AT1 in two ways:

- the input is the mock plane-emitting analysis plugin on `core/tests/data/container_stream/h264.264`, not the `fast`
  AV1 corpus;
- until the linter exists it applies two inline checks (every `%;type` declared before use, and the field count per
  row). `_lint()` switches to `tools/yuview_csv_lint.py` automatically once that file exists.

Byte-identity of `ovt.export_yuview_csv` with the golden `core/tests/golden/tiny16_hevc.csv` is covered by
`test_yuview_golden_parity`.
