# WI-1.576 acceptance record

GUI model tests, screenshots and interaction scripts (phase 1 scope; chapter 14 §14.10, §14.12). The WI is split in
four parts (a: model tests, b: scripts 1, 2, 5, c: screenshot scenes, d: Container tree test and scene). This file
grows with each part.

Spec questions: #1535 (the §14.10.1 rows are met by the test that asserts them, Catch2 or Qt Quick; `qmltests` is
`ovt_tests_app_qml`; reference screenshots are ordinary files, no Git LFS). Bug found and filed: #1547.

## Part a: §14.10.1 model rows (AT1)

Machine: cloud container, Ubuntu 24.04 x86_64, GCC 13.3.0, Qt 6.8.3 (conda-forge), `QT_QPA_PLATFORM=offscreen`,
build `linux-x64-debug` with system dependencies. Date: 2026-12-25. Spec version: 1.0-rc118. Base: `d0e4bfd`.

Per #1535, a row of the §14.10.1 table is met by the test that asserts it. The Catch2 tests run in the `gui` label of
CTest with the Qt Quick tests; new Qt Quick files cover what only shows through QML.

| §14.10.1 row | Assertion | Test |
|---|---|---|
| `tst_SyntaxTreeModel` | names, descriptors, values | `ovt_tests_app_models` "SyntaxTreeModel: AT1 rows of a parsed High-profile SPS equal its nodes" |
| | `bitSpan` role (`bitOffset` / `bitLength`), paths, Selection | "SyntaxTreeModel: columns, hex values, paths and Selection.setField" |
| | diagnostics role | same test (`SeverityRole`, `DiagnosticTextRole`) |
| | `findByBitOffset(off)` → deepest node | "Hex reverse lookup: byte → unit and the deepest field" (`test_hex_model.cpp`) |
| `tst_HexViewModel` | windowed byte access, 2 GiB mock file | **new** `tst_HexViewModel.qml` `test_rowsCoverTheFileAndTheViewStaysWindowed`, `test_aSelectionFarIntoTheFileScrollsTheTableToIt`; model paging: "HexModel pages the file in and never needs all of it" |
| | `highlight(ByteSpan, BitSpan)` → row/column ranges | "Hex acceptance 1: a field over bits 17..54 with an EPB at raw offset 3 highlights the oracle bytes"; **new** `test_aFieldThatStartsInsideAByteHighlightsPartialCells` (partial cells reach the delegates) |
| | EPB positions rendered as inserted bytes | same Catch2 test (`EpbRole`); **new** `test_anEpbIsDrawnAsAnInsertedByte` (the delegate is struck through, also when the index arrives after the bytes) |
| `tst_TimelineModel` | frame sizes, types, RAP flags | `test_stream_index_model.cpp` "the adapter answers the five SelectionIndex lookups from a StreamIndex", "series: qp, temporal id, bits and metrics with gaps"; `test_timeline_viewport.cpp` "frame type colours follow section 11.4.5" |
| | display ↔ decode order mapping | "display order re-sorts the bars and keeps the selection on the same frame", "declared references and the display index come from the index"; **new** `tst_TimelineModel.qml` `test_aClickAtTheTailReportsTheFrameInBothOrders` (100 000 frames, reordered pairs) |
| | `visibleRange` with 100 000 frames stays O(visible) | **new** `test_aFittedViewShowsEveryFrame`, `test_zoomedAtTheEndOnlyVisibleFramesGetItems` (GOP labels = RAPs in view, not the 1 667 of the stream) |
| `tst_HdrMetadataModel` | box-level vs SEI-level values side by side, mismatch flag | "HDR metadata rows carry value, provenance and the core's CNT-5001"; `tst_HdrMetadataModel.qml` `test_mismatchShowsWarningRow` |
| `tst_Shortcuts` | every documented shortcut triggers its action exactly once | `tst_Shortcuts.qml` `test_everyRowFiresOnce`; the table itself: `test_keymap.cpp` "Keymap: the defaults are the §11.4.3 table and do not conflict" |
| `tst_ContainerTreeModel` | rows, roles, lazy expansion, selected span | part d |
| `tst_FrameAnalysisModel`, `tst_MetricsModel` | — | phase 2 / 3 (WI-2.584, WI-3.594) |

Bugs the new Hex test found:

- A model reset (switching files) while the panel was scrolled a few million rows deep never returned: Qt 6.8's
  TableView walks row by row from its old top-left cell. Fixed: `HexPanel.qml` scrolls to the top on
  `modelAboutToBeReset`. Without the fix `tst_HexViewModel.qml` hangs in
  `test_switchingFilesWhileScrolledDeepStartsTheNewFileAtTheTop`.
- Bands and EPB marks did not reach bytes already on screen when the index arrived after the bytes (the normal order
  when a file opens). Fixed: `HexModel::apply_index` emits `dataChanged` for `BandRole` and `EpbRole`. Without the fix
  `test_anEpbIsDrawnAsAnInsertedByte` fails.
- Past about 1.9 GB (row y above 2^31 px) the TableView cannot position or scroll without walking every row, so a
  selection there freezes the app. This needs a panel redesign and is filed as #1547. Until it is fixed the test
  selects at 1.5 GiB.

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml -input app/tests/qml/tst_HexViewModel.qml
Totals: 7 passed, 0 failed, 0 skipped, 0 blacklisted, 834ms
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml -input app/tests/qml/tst_TimelineModel.qml
Totals: 5 passed, 0 failed, 0 skipped, 0 blacklisted, 2485ms
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml
Totals: 282 passed, 0 failed, 7 skipped, 0 blacklisted, 28303ms
$ build/linux-x64-debug/app/tests/ovt_tests_app_models "[hex]"
All tests passed (231 assertions in 18 test cases)
```

The two new files add about 3.3 s to `ovt_tests_app_qml` on this machine (debug build), which runs on Linux and in
the macOS PR lane.
