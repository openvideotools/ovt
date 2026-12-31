# WI-2.584 acceptance record

Overlay performance and GUI tests (phase 2 scope). Spec assumptions: #2033.

Status: code complete in the PR; the rows below that name the Mac Mini are owed (run file
`/mnt/project-files/patches/wi-2.584/mini-run.md`). WI-2.584 is not Done until they are filled.

| AT | Automated test or record | State |
|---|---|---|
| 1. `bench_overlay_4k_mv_arrows` budgets on `m1-air-8gb` (`fa_4k_dense.bin`) and `pixel-tablet` (`fa_1080p_dense.bin`) | Mini run, Test 1 below; the benchmark and its rows of `tests/perf/budgets.json` come from WI-2.438 and run in the nightly `perf-nightly.yml` | owed (Mini); pixel-tablet row owed (label `needs-hardware:pixel-tablet`) |
| 2. Script 3, block click vs `ovt analyze` | `app/tests/scripts/test_block_click_selection_info.py` (in-tree `hevc.265` and corpus `syn_h265_amp_sao_on`); Mini run, Test 2 | in-tree run in CI; corpus run owed (Mini) |
| 3. YUView export, lint, import back | `core/tests/model/test_yuview_csv_roundtrip.cpp` (three golden fixtures, runs `tools/yuview_csv_lint.py`); `syn_h265_amp_sao_on.265` lint on the Mini, Test 3 | fixtures automated; corpus stream owed (Mini) |
| 4. Undeclared type id, linter exits 1 naming the line | `tools/tests/test_yuview_csv_lint.py::test_undeclared_type_names_the_line` | automated |
| QML tests of `SelectionInfoModel` and the overlay toggles | `app/tests/qml/tst_FrameAnalysisModel.qml` | automated |
| Screenshots `picture_overlay_partitions_h265`, `picture_overlay_mv_av1` | harness scenes plus references in `app/tests/screenshots/linux/` taken from the CI artifact | see PR |

## Test 1: overlay budgets

Owed.

## Test 2: script 3 on `syn_h265_amp_sao_on.265`

Owed.

## Test 3: YUView export of `syn_h265_amp_sao_on.265`

Owed.
