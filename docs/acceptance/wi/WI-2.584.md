# WI-2.584 acceptance record

Overlay performance and GUI tests (phase 2 scope). Spec assumptions: #2033.

Status: code complete in the PR; the rows below that name the Mac Mini are owed (run file
`/mnt/project-files/patches/wi-2.584/mini-run.md`). WI-2.584 is not Done until they are filled.

| AT | Automated test or record | State |
|---|---|---|
| 1. `bench_overlay_4k_mv_arrows` budgets on `m1-air-8gb` (`fa_4k_dense.bin`) and `pixel-tablet` (`fa_1080p_dense.bin`) | Mini run, Test 1 below; the benchmark and its rows of `tests/perf/budgets.json` come from WI-2.438 and run in the nightly `perf-nightly.yml` | owed (Mini); pixel-tablet row owed (label `needs-hardware:pixel-tablet`) |
| 2. Script 3, block click vs `ovt analyze` | moved out of this PR: the desktop Picture panel has no click-to-select-block yet (FR-GUI-009, §11.3.9), so the script cannot pass; the finished script with the review fixes is the patch `/mnt/project-files/patches/wi-2.584/script3/script3-with-D-fixes.patch`; lands in follow-up WI-2.584b (script 3 from the patch plus the Mini Test 2; depends on #2046, the desktop block click-select) | owed (WI-2.584b) |
| 3. YUView export, lint, import back | `core/tests/model/test_yuview_csv_roundtrip.cpp` (three golden fixtures, runs `tools/yuview_csv_lint.py`); `syn_h265_amp_sao_on.265` lint on the Mini, Test 3 | fixtures automated; corpus stream recorded below (Test 3) |
| 4. Undeclared type id, linter exits 1 naming the line | `tools/tests/test_yuview_csv_lint.py::test_undeclared_type_names_the_line` | automated |
| QML tests of `SelectionInfoModel` and the overlay toggles | `app/tests/qml/tst_FrameAnalysisModel.qml` | automated |
| Screenshots `picture_overlay_partitions_h265`, `picture_overlay_mv_av1` | harness scenes with a picture-only layout (side and bottom panels hidden; the Hex view scrolls twice to a revealed row, #2070, so its pixels differ between runners); the motion scene shows decode frame 52 of `hidden_altref_64x48.ivf` (5 vectors of 3 to 4 samples) and the harness fails a frame with fewer than 3 vectors of 2 samples or more; references in `app/tests/screenshots/linux/` taken from the CI artifact after both jobs (gui, build-linux-x64) matched | four references committed from the gui renders of ci run 52922074077; the build-linux-x64 renders of the same run differ by at most 2 of 255 in 33 to 119 scattered pixels per image (antialiasing noise, well inside the scene tolerance) |

## Test 1: overlay budgets

Owed.

## Test 2: script 3 on `syn_h265_amp_sao_on.265`

Owed, WI-2.584b: needs the desktop block click-select (#2046) first, then the patch above.

## Test 3: YUView export of `syn_h265_amp_sao_on.265`

Mini, on 0f92d6bea05522c0fdded9ca9e3dcb19ed99d772 (reported by the coordinator, 2026-12-31): PASS.
`OVT_PLUGIN_PATH=<build>/plugins/lib ovt analyze syn_h265_amp_sao_on.265 --all --format yuview` exits 0 and
`tools/yuview_csv_lint.py` exits 0 on the output (12,547,292 lines). Two runs are byte-identical (sha256 starts
9cacf56a). The corpus file's sha256 (f8a8a7fc...) matches the manifest. Without `OVT_PLUGIN_PATH` the export fails
with DEC-PLUGIN-0001. The import-back comparison is the golden-fixture test (spec-question #2033, point 6).
