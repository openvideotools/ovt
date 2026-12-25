# WI-2.485 acceptance record

Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2, Qt 6.8.3, `macos-arm64-debug` with `OVT_BUILD_PLUGIN_DE265=ON`.
Date: 2026-12-02 01:43 UTC. Commit: `a6fc8a75d888c45918841922462f233d32923424` (branch `claude/project-thread-3yuzrm`).
Corpus: `syn_h265_gop60_1080p`, manifest-verified. `OVT_PLUGIN_PATH` was not set in the shell.

The corpus case is `[needs-corpus]`, so hosted CI skips it; this record is its evidence.

## AT1 and AT2 on the real file (part a)

AT1: an analysed frame of the real file, "Pred kind by area" percentages equal per-cell counts over the total. AT2: a
Range over 10 frames analyses the missing ones and the table follows each arrival. Both run in one case, through
`Project` -> `StreamSession` -> `AnalysisHost` -> `StatisticsModel`, and the case ends with a CSV export.

```console
$ OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 ctest --preset macos-arm64-debug -R "syn_h265_gop60" --output-on-failure
    Start 2386: StatisticsModel: AT1 and AT2 on syn_h265_gop60_1080p through the file-open chain
1/1 Test #2386: StatisticsModel: AT1 and AT2 on syn_h265_gop60_1080p through the file-open chain ...   Passed   19.38 sec

100% tests passed out of 1
```

The verbose run shows the CTest environment `OVT_PLUGIN_PATH=path_list_append:<build>/plugins/lib` and Catch2 reports
`All tests passed (12 assertions in 1 test case)`.

Result: pass.

## Charts (part b)

The chart tests (`app/tests/qml/tst_statistics_charts.qml`, AT1 and AT2 of WI-2.485b) run in CI on Qt 6.8.3 with the
`qtgraphs` and `qtquick3d` modules, and skip where Qt Graphs is absent.
