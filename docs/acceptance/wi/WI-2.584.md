# WI-2.584 acceptance record

Overlay performance and GUI tests (phase 2 scope). Spec assumptions: #2033.

Status: #2034 merged (code complete). Mini rows of AT1 recorded below (2026-12-30). AT2 recorded below (WI-2.584b, Mini,
2026-12-31). Still owed: the `pixel-tablet` row of AT1 (label `needs-hardware:pixel-tablet`). WI-2.584 is not Done until
that row is filled.

| AT | Automated test or record | State |
|---|---|---|
| 1. `bench_overlay_4k_mv_arrows` budgets on `m1-air-8gb` (`fa_4k_dense.bin`) and `pixel-tablet` (`fa_1080p_dense.bin`) | Mini run, Test 1 below; the benchmark and its rows of `tests/perf/budgets.json` come from WI-2.438 and run in the nightly `perf-nightly.yml` | `m1-air-8gb` rows PASS on the Mini (Test 1); `pixel-tablet` row owed (label `needs-hardware:pixel-tablet`) |
| 2. Script 3, block click vs `ovt analyze` | WI-2.584b (#2087): `app/tests/scripts/test_block_click_selection_info.py`, entries `in-tree` and `corpus`; Mini record, Test 2 below | PASS on the Mini, both entries, none skipped (Test 2); run with pytest directly, not ctest (reason in Test 2) |
| 3. YUView export, lint, import back | `core/tests/model/test_yuview_csv_roundtrip.cpp` (three golden fixtures, runs `tools/yuview_csv_lint.py`); `syn_h265_amp_sao_on.265` lint on the Mini, Test 3 | fixtures automated; corpus stream recorded below (Test 3) |
| 4. Undeclared type id, linter exits 1 naming the line | `tools/tests/test_yuview_csv_lint.py::test_undeclared_type_names_the_line` | automated |
| QML tests of `SelectionInfoModel` and the overlay toggles | `app/tests/qml/tst_FrameAnalysisModel.qml` | automated |
| Screenshots `picture_overlay_partitions_h265`, `picture_overlay_mv_av1` | harness scenes with a picture-only layout (side and bottom panels hidden; the Hex view scrolls twice to a revealed row, #2070, so its pixels differ between runners); the motion scene shows decode frame 52 of `hidden_altref_64x48.ivf` (5 vectors of 3 to 4 samples) and the harness fails a frame with fewer than 3 vectors of 2 samples or more; references in `app/tests/screenshots/linux/` taken from the CI artifact after both jobs (gui, build-linux-x64) matched | four references committed from the gui renders of ci run 52922074077; the build-linux-x64 renders of the same run differ by at most 2 of 255 in 33 to 119 scattered pixels per image (antialiasing noise, well inside the scene tolerance) |

## Test 1: overlay budgets

Mac Mini (Apple M4, macOS 15.8.2; stands in for `m1-air-8gb` per the coordinator's 2026-12-20 ruling), a
`macos-arm64-release` build with `-DOVT_ENABLE_TEST_IPC=ON`, at 15d638f6fbdb2fc20477246dfeca9a5dfddbea34 (later heads
change only the harness, scenes and comments). 2026-12-30 22:47 to 22:49 Pacific, no CI job running, 5-minute load
average about 3 (an idle emulator kept a few cores busy; the run file asks for under 2). Fixtures `fa_4k_dense.bin`
(sha256 9ea1544a...3a1f) and `fa_1080p_dense.bin` (619e3649...2d90), reused from the WI-2.438 record.

```sh
python3 -I tools/perf_run.py --build-dir build/macos-arm64-release --filter '^bench_overlay' \
  --bench-filter '^bench_overlay_(4k_mv_arrows|build|build_grid)/' --results-dir results
python3 -I tools/perf_compare.py results/unknown-mac16-10 --budgets tests/perf/budgets.json --budget-key m1-air-8gb
```

`perf_compare`: 3 benchmarks, 3 budget limits checked, 0 over budget, 0 regressions. Medians of 5 repetitions of 2 s:

| Row | Median | Budget (§14.9.3) | |
|---|---|---|---|
| `bench_overlay_4k_mv_arrows` p95 | 14.315 ms (mean 14.322, sd 1.309; p50 8.061, p99 27.479) | at most 16 ms | PASS |
| `bench_overlay_build` | 4.468 ms | at most 12 ms | PASS |
| `bench_overlay_build_grid` | 7.554 ms | at most 15.5 ms | PASS |

`bench_overlay_4k_mv_arrows` has `gpu_time=null` here (no `pl_timer`: timestamp queries are hidden, #304).
The hardware id is detected as `unknown-mac16-10`, so the `m1-air-8gb` limits were applied with `--budget-key`.

**Filtered out:** `bench_overlay_8k_culled` (R-8K-1, not an AT1 row). The plain `--filter '^bench_overlay'` run fails with
`bench_overlay: --fixture-8k: cannot open render/tests/fixtures/synthetic_8k_mv.fb`: that fixture comes from
`tools/gen_fixture_fb.py` (`generate.py --fixtures --local-only`), which needs numpy, and no Python on the Mini has it.
The row stays unmeasured until the fixture exists on a machine that has numpy.

**`pixel-tablet` row:** owed. A rough run of the 1080p fixture on the Mini gave p95 3.66 ms (the tablet budget is 33 ms),
which is not a tablet measurement.

## Test 2: script 3 (WI-2.584b)

Mac Mini (Apple M4, macOS 15.8.2), 2026-12-31, on head e02457f11be54c9fe913b6637d1cc348f6fa0a16 ("WI-2.584b: script 3
compares vector rows as the model shows them"). Build: `macos-arm64-release` with `-DOVT_ENABLE_TEST_IPC=ON` (GUI, CLI and
the HEVC plugin on). The tree was built at 1d91722, then moved to e02457f (script and `app/tests/CMakeLists.txt` only) and
rebuilt incrementally. Qt offscreen. Both entries PASS, none skipped:

```text
SCRIPT3 ran: hevc.265 frame 0 block 32 CU compared 31 fields
1 passed, 1 deselected in 2.37s
SCRIPT3 ran: syn_h265_amp_sao_on.265 frame 0 block 1456 CU compared 31 fields
1 passed, 1 deselected in 1.65s
```

- `in-tree`: `hevc.265`, frame 0, block 32 (CU), 31 fields compared.
- `corpus`: `syn_h265_amp_sao_on.265`, frame 0, block 1456 (CU), 31 fields compared. sha256 f8a8a7fc...ed165 matches the
  manifest; the file came from the corpus cache with `OVT_REQUIRE_CORPORA=1`.

**Why pytest directly, not ctest:** on the Mini, CMake does not register the `app/tests/scripts` entries. The build's
Python (3.15) has pytest but not numpy or scikit-image, and numpy's pin does not install on 3.15 (configure prints
"pytest, numpy or scikit-image not found ...: app/tests/scripts not registered"). Script 3 itself does not import numpy.
So the two ctest entries' own commands were run directly, with the environment those entries set:

```sh
OVT_PLUGIN_PATH=<build>/plugins/lib OVT=<build>/cli/ovt OVT_CORPORA_DIR=<corpus cache> OVT_REQUIRE_CORPORA=1 \
python3 -m pytest -q -rs -s -p no:cacheprovider -k "in-tree|corpus" \
  app/tests/scripts/test_block_click_selection_info.py --ovt-studio "<build>/app/OVT Studio.app/Contents/MacOS/OVT Studio"
```

The hand check of the click (open, click, click again, drag, Ctrl+click) is not part of AT2; the console was locked, so it
stays on the owner's list.

## Test 3: YUView export of `syn_h265_amp_sao_on.265`

Mini, on 0f92d6bea05522c0fdded9ca9e3dcb19ed99d772 (reported by the coordinator, 2026-12-31): PASS.
`OVT_PLUGIN_PATH=<build>/plugins/lib ovt analyze syn_h265_amp_sao_on.265 --all --format yuview` exits 0 and
`tools/yuview_csv_lint.py` exits 0 on the output (12,547,292 lines). Two runs are byte-identical (sha256 starts
9cacf56a). The corpus file's sha256 (f8a8a7fc...) matches the manifest. Without `OVT_PLUGIN_PATH` the export fails
with DEC-PLUGIN-0001. The import-back comparison is the golden-fixture test (spec-question #2033, point 6).
