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
| | `findByBitOffset(off)` → deepest node | "Hex reverse lookup: byte → unit and the deepest field" (nested fields, EPB); **new** "Hex reverse lookup: several sub-byte fields in one byte resolve through its first bit" (`test_hex_model.cpp`). Rule: a byte resolves through its first bit (the MSB, bit = RBSP byte × 8) to the deepest field covering that bit, the one with the shortest span; a field that starts later in the same byte is reached through the Syntax tree |
| `tst_HexViewModel` | windowed byte access, 2 GiB mock file | **new** `tst_HexViewModel.qml` `test_rowsCoverTheFileAndTheViewStaysWindowed`, `test_aSelectionFarIntoTheFileScrollsTheTableToIt`, `test_theModelReadsPastTwoGiBAndTheLastShortPage` (the mock is the low byte of splitmix64(offset), so a read through an offset cut to 32 bits returns other bytes); model paging: "HexModel pages the file in and never needs all of it" |
| | #1547 guard (bytes past the view's scroll limit) | **new** `test_aSelectionPastTheScrollLimitSaysSoAndLeavesTheViewUsable` (a selection at 2 GiB does not position the view, the status line names #1547, the model still serves the byte), `test_scrollingStopsAtTheLimit` |
| | `highlight(ByteSpan, BitSpan)` → row/column ranges | "Hex acceptance 1: a field over bits 17..54 with an EPB at raw offset 3 highlights the oracle bytes"; **new** `test_aFieldThatStartsInsideAByteHighlightsPartialCells` (partial cells reach the delegates) |
| | EPB positions rendered as inserted bytes | same Catch2 test (`EpbRole`); **new** `test_anEpbIsDrawnAsAnInsertedByte` (the delegate is struck through, also when the index arrives after the bytes) |
| `tst_TimelineModel` | frame sizes, types, RAP flags | `test_stream_index_model.cpp` "the adapter answers the five SelectionIndex lookups from a StreamIndex", "series: qp, temporal id, bits and metrics with gaps"; `test_timeline_viewport.cpp` "frame type colours follow section 11.4.5"; **new** `test_atTheTailEachFrameShowsItsOwnSizeTypeAndRap` (at frame 99 700+, one GOP marker over each RAP in view and each frame's own type and size) |
| | display ↔ decode order mapping | "display order re-sorts the bars and keeps the selection on the same frame", "declared references and the display index come from the index"; **new** `tst_TimelineModel.qml` `test_aClickAtTheTailReportsTheFrameInBothOrders` (100 000 frames, reordered pairs) |
| | `visibleRange` with 100 000 frames stays O(visible) | **new** `test_aFittedViewShowsEveryFrame`, `test_zoomedAtTheEndOnlyVisibleFramesGetItems` (GOP labels = RAPs in view, not the 1 667 of the stream) |
| `tst_HdrMetadataModel` | box-level vs SEI-level values side by side, mismatch flag | "HDR metadata rows carry value, provenance and the core's CNT-5001"; `tst_HdrMetadataModel.qml` `test_mismatchShowsWarningRow` |
| `tst_Shortcuts` | every documented shortcut triggers its action exactly once | `tst_Shortcuts.qml` `test_everyRowFiresOnce`; the table itself: `test_keymap.cpp` "Keymap: the defaults are the §11.4.3 table and do not conflict" |
| `tst_ContainerTreeModel` | rows, roles, lazy expansion, selected span | `test_container_tree_model.cpp` "Container tree: the top-level boxes with offset, size and the FR-GUI-015 columns" (row counts, `PathRole`, `OffsetRole`), "a header-only moof expands lazily in a job and inserts its children" (`rowsInserted`, no reset), "bytes selected elsewhere mark the containing box; a click selects the box" (`currentOffset`/`currentSize` after `selectByPath`); **new** "rows per level tile their parent; select() sets the current span" (`SizeRole` at every level down to `stbl`, children tile the parent's payload, `select(index)` moves `currentOffset`/`currentSize`/`currentPath` with one `currentChanged`) |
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
  selection there froze the app. The redesign is filed as #1547. This part adds a guard: the panel neither
  positions nor scrolls past the limit (`maxContentY`) and a status line (`hexLimitStatus`) names #1547. The bytes
  there stay readable through the model, Find and Go to's text.

```console
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml -input app/tests/qml/tst_HexViewModel.qml
Totals: 10 passed, 0 failed, 0 skipped, 0 blacklisted, 1405ms
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml -input app/tests/qml/tst_TimelineModel.qml
Totals: 6 passed, 0 failed, 0 skipped, 0 blacklisted, 2703ms
$ QT_QPA_PLATFORM=offscreen build/linux-x64-debug/app/tests/ovt_tests_app_qml
Totals: 286 passed, 0 failed, 7 skipped, 0 blacklisted, 25982ms
$ build/linux-x64-debug/app/tests/ovt_tests_app_models "[hex]"
All tests passed (240 assertions in 19 test cases)
```

The 7 skipped tests predate this part and none is in a file it touches. Each prints its reason; all come from this
local build's options (render and plugins off, Qt without Qt Graphs):

| Test | Reason printed |
|---|---|
| `ColorOverride::test_backgroundSettingDrivesTheHost` | PictureHost needs Qt 6.7 and libovt-render |
| `ColorOverride::test_fileChangeAndSwapClearTheOverride` | PictureHost needs Qt 6.7 and libovt-render |
| `LegendPanel::test_click_toggles_the_layer` | this build has no libovt-render legend |
| `LegendPanel::test_hover_sets_and_clears_the_highlight_class` | this build has no libovt-render legend |
| `LegendPanel::test_rows_follow_the_model_in_order` | this build has no libovt-render legend |
| `StatisticsCharts::test_at1_bar_values_equal_the_aggregator_percentages` | Qt Graphs is not part of this Qt |
| `StatisticsCharts::test_at2_the_chart_updates_after_each_arrival` | Qt Graphs is not part of this Qt |

The two new files add about 4.1 s to `ovt_tests_app_qml` on this machine (debug build), which runs on Linux and in
the macOS PR lane.

## Part b: interaction scripts 1, 2 and 5 (AT3)

Each script runs twice, once on a small file in the tree and once on the corpus file §14.10.3 names. The in-tree
case is in the PR lane (`gui_<script>_pytest`, labels `fast;gui`) and fails if it skips while the test IPC is built
in. The corpus case (`gui_<script>_corpus_pytest`, labels `gui;needs-corpus`) shows as Skipped, naming the corpus id,
when the file is not in `OVT_CORPORA_DIR`. Both cases make the same assertions, and every expected value is read from
the file under test by a reader in `app/tests/scripts/wi1576_support.py`, not written into the script.

| Script | In-tree file | Corpus file (§14.10.3) | What is asserted |
|---|---|---|---|
| 1 `test_open_click_field_hex.py` | `core/tests/data/h265/hevc.265` | `jctvc_AMP_A_Samsung_7` (fast set, gui job) | the Hex panel's highlighted bit span of `units[1]/…/pic_width_in_luma_samples` equals the span read from the SPS (and, for the corpus file, the `trace_headers` golden span), and its bytes are in view |
| 2 `test_timeline_scrub.py` | `core/tests/data/av1/hidden_altref_64x48.ivf` | `syn_av1_hidden_altref_showexisting` (nightly oracle image only) | a click on the timeline at decode index 37 selects the decode and display index read from the frame headers; the hidden-frame count equals the file's |
| 5 `test_hdr_panel.py` | `core/tests/data/hdr/hdr10_boxes.mp4` | `syn_h265_main10_pq_hdr` (nightly oracle image only) | MaxCLL equals the file's; the mastering display from the `mdcv` box is shown and equals the one from SEI 137 |

What the small files cover and what they do not (deviation logged on #1535):

- `hevc.265` has `sps_max_sub_layers_minus1 = 0`, so the field sits at bit 124 and spans 3 bytes; the AMP_A
  stream has one more sub-layer and puts it at bit 140. Both go through the same lookup; only the corpus file
  checks against a recorded `trace_headers` golden.
- `hidden_altref_64x48.ivf` (libaom 3.8.2, recipe in `make_av1_fixtures.sh`) has 60 frame headers, 12 hidden
  alt-ref frames and 10 `show_existing_frame` headers; display 37 is decode 48. `test_index_av1_index.cpp` asserts
  this from the file. The test IPC clicks the timeline by decode index, so the script clicks decode 37 (display 30
  here, because 7 hidden frames come before it). The spec fixture's golden lists only 7 frames, so on that file the
  script clicks its last frame.
- `hdr10_boxes.mp4` is `hdr_pq.mp4` with `mdcv` and `clli` boxes added by `add_hdr_boxes.py`; it carries the SEI
  too, so the box/SEI comparison has both sides. It is 1 frame of 64x64; it does not exercise HDR10+ or a 10-bit
  picture.
- The spec fixtures for scripts 2 and 5 are made only by the nightly oracle image, and the nightly lane has no GUI
  build, so their run is owed on the Mac Mini (run file `/mnt/project-files/wi-1.576/partb-mini-run.md`). Part b
  is not Done until that record is added here. Recorded below under "Mac Mini runner: spec fixtures".

Local run (cloud container as in part a, debug build with `-DOVT_ENABLE_TEST_IPC=ON`, 2026-12-26, on this PR's tree
rebased on main 24b30a8, after the scripts were changed to poll until the app state is ready):

```console
$ python3 -m pytest -q -rs -s -p no:cacheprovider app/tests/scripts/test_open_click_field_hex.py \
    app/tests/scripts/test_timeline_scrub.py app/tests/scripts/test_hdr_panel.py \
    --ovt-studio build/linux-x64-debug/app/ovt-studio
hevc.265: units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples -> {'bitLength': 13, 'bitOffset': 124, 'firstByte': 50, 'lastByte': 52, 'unit': 1}; expected FieldSpan(unit=1, bit_offset=124, bit_length=13, value=64), bytes 50..52
hidden_altref_64x48.ivf: click 37 -> decode 37, display 30, hidden 12; expected Av1Frame(decode_index=37, shown=True, show_existing=False, display_index=30), hidden 12
hdr10_boxes.mp4: maxCll 1000; mdcv box 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'; SEI 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'
SKIPPED [1] app/tests/scripts/wi1576_support.py:106: corpus file jctvc_AMP_A_Samsung_7 not fetched in /root/.cache/ovt/corpora (tools/fetch_corpora.py; chapter 14 14.2.4)
SKIPPED [1] app/tests/scripts/wi1576_support.py:106: corpus file syn_av1_hidden_altref_showexisting not fetched in /root/.cache/ovt/corpora (tools/fetch_corpora.py; chapter 14 14.2.4)
SKIPPED [1] app/tests/scripts/wi1576_support.py:106: corpus file syn_h265_main10_pq_hdr not fetched in /root/.cache/ovt/corpora (tools/fetch_corpora.py; chapter 14 14.2.4)
3 passed, 3 skipped in 2.31s
```

The corpus cases skip here because itu.int is blocked in this container; in the gui job the fast set brings
`jctvc_AMP_A_Samsung_7`. Also run here: `ovt_tests_index_builder "index_av1_hidden_altref_64x48*"` (99 assertions
pass), `ovt_tests_app_models` "HdrMetadataModel: the mastering display of the mdcv box and of the SEI side by side
(WI-1.576)" and "SyntaxTreeModel*" (pass) and `ctest -R ovt_tests_app_qml` (Passed, 47.90 s).

### Mac Mini runner: spec fixtures (AT3, required for Done)

Mac Mini runner, 2026-12-29 (Pacific), commit `954daf6039fdcf404c5ad07161ffb4cae128ed45` (#1703), macOS 15.8.2 (arm64),
Qt 6.8.3. Release build (`cmake --preset macos-arm64-release -DOVT_ENABLE_TEST_IPC=ON`, targets `ovt_studio
ovt_studio_screenshots`), a throwaway Python 3.11 environment with pytest, numpy and scikit-image (deleted afterwards),
and the three corpus files from the runner's corpus cache, all present with `.ok`: `jctvc_AMP_A_Samsung_7`,
`syn_av1_hidden_altref_showexisting`, `syn_h265_main10_pq_hdr`. Result: **6 passed, 0 skipped** (no "skip" anywhere in
the verbose log).

```console
$ ctest --preset macos-arm64-release -R "gui_(open_click_field_hex|timeline_scrub|hdr_panel)(_corpus)?_pytest" -V
1/6 Test #745: gui_open_click_field_hex_pytest ..........   Passed    3.10 sec
2/6 Test #746: gui_open_click_field_hex_corpus_pytest ...   Passed    0.78 sec
3/6 Test #747: gui_timeline_scrub_pytest ................   Passed    0.74 sec
4/6 Test #748: gui_timeline_scrub_corpus_pytest .........   Passed    0.80 sec
5/6 Test #749: gui_hdr_panel_pytest .....................   Passed    0.92 sec
6/6 Test #750: gui_hdr_panel_corpus_pytest ..............   Passed    0.90 sec
100% tests passed out of 6
```

The lines the scripts print (committed fixture first, then the spec fixture):

```text
hevc.265: units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples -> {'bitLength': 13, 'bitOffset': 124, 'firstByte': 50, 'lastByte': 52, 'unit': 1}; expected FieldSpan(unit=1, bit_offset=124, bit_length=13, value=64), bytes 50..52
AMP_A_Samsung_7.bin: units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples -> {'bitLength': 23, 'bitOffset': 140, 'firstByte': 57, 'lastByte': 60, 'unit': 1}; expected FieldSpan(unit=1, bit_offset=140, bit_length=23, value=2560), bytes 57..60
hidden_altref_64x48.ivf: click 37 -> decode 37, display 30, hidden 12; expected Av1Frame(decode_index=37, shown=True, show_existing=False, display_index=30), hidden 12
syn_av1_hidden_altref_showexisting.ivf: click 37 -> decode 37, display 24, hidden 28; expected Av1Frame(decode_index=37, shown=True, show_existing=True, display_index=24), hidden 28
hdr10_boxes.mp4: maxCll 1000; mdcv box 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'; SEI 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'
syn_h265_main10_pq_hdr.mp4: maxCll 1000; mdcv box 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'; SEI 'R (0.6800, 0.3200) G (0.2650, 0.6900) B (0.1500, 0.0600) WP (0.3127, 0.3290) max 1000.0000 min 0.0001 cd/m²'
```

Against AT3: script 1's span on `jctvc_AMP_A_Samsung_7` is the `trace_headers` golden span the script asserts
(unit 1, bit 140, 23 bits, value 2560); script 2 on the spec AV1 file reaches a `show_existing_frame` frame (decode 37 →
display 24, 28 hidden frames), the check that only the spec file can exercise; script 5 shows the mdcv box and the SEI
side by side on the spec HDR file. Each value comes from that file's own index, and none of the spec-fixture cases
skipped.

## Part c: screenshot scenes (AT2)

Scenes of §14.10.2 in this part, each in the light and the dark theme: `syntax_tree_hex_selected` (`hevc.265`, the
`pic_width_in_luma_samples` field of script 1 selected, Syntax tree expanded to level 2, its bits in the Hex view),
`timeline_1000_frames` (`app/tests/data/screenshots/timeline_1000_64x48.264`, 1000 frames, GOP 50 with B-frames) and
`hdr_metadata_panel` (`hdr10_boxes.mp4`, the Metadata tab). `container_tree_selected` is part d's (below).

Automated: `gui_screenshot_<scene>_<theme>` in the `gui` job (labels `gui;screenshot`), which renders with
`ovt_studio_screenshots` on OpenGL (Mesa llvmpipe; #1959) under xvfb and compares with `app/tests/screenshots/linux/<scene>_<theme>.png`
through `imgdiff.py --mode ui`. A missing reference fails. The references are the renders of the `gui` runner
(artifact `screenshots-linux`), committed after they were looked at; this file records the run they came from.

Local check (cloud container, Qt 6.8.3, Mesa llvmpipe under xvfb, 2026-12-30): all six scenes render, every scene
matches a second render of itself under `imgdiff --mode ui` (exit 0), and a missing reference fails with the render
path named. The six local renders total 1.4 MB.

## Part e: the fifth scene, `planes_y_u_v` (AT2)

`planes_y_u_v` in the light and the dark theme: `core/tests/data/hdr/sdr_bars.265` (8-bit SDR colour bars), rendered by
libplacebo on OpenGL (Mesa llvmpipe, #1959) with dithering off, as §14.10.2 requires for the picture area. The window
shows the Y plane (key `2`); the strip under it holds the picture area after `3` (U) and `4` (V). The harness fails if
the picture is not decoded, if `OVT_RENDER_STUB=1` is set, or if a key does not change the plane. The pointer is moved
to the centre of the picture first, so the status bar shows a fixed sample (x 32, y 23). The reference is a composite
larger than the 1600×1000 grab of §14.10.2 (accepted `spec-question` #1973). Automated:
`gui_screenshot_planes_y_u_v_<theme>`, registered only in builds with the renderer (`OVT_BUILD_RENDER`).

Local check (cloud container, Qt 6.8.3, libplacebo 7.349.0, Mesa llvmpipe under xvfb, 2026-12-30): both themes render
(1828×1569, about 190 KB each), each matches a second render of itself under `imgdiff --mode ui`, and with
`OVT_RENDER_STUB=1` the scene fails with that reason.

## Part d: `tst_ContainerTreeModel` (AT1) and the sixth scene, `container_tree_selected` (AT2)

The `tst_ContainerTreeModel` row of §14.12 (#1535 G4) is met by the Catch2 cases in
`app/tests/models/test_container_tree_model.cpp` listed in the table above; part d adds the one that checks `SizeRole`
at every level and `select(index)`. Automated: `ovt_tests_app_models` (label `fast`).

`container_tree_selected` in the light and the dark theme: `core/tests/data/container_stream/h264.mp4` in the Container
panel (Boxes tab, beside the Picture panel; the Hex view is left out so the references stay under 2 MB), `moov` opened
with → and `mvhd` selected, its fields in the Field table. Automated: `gui_screenshot_container_tree_selected_<theme>`.

Part d also fixes the pointer for every scene (reviewer ask on #1972): the chrome scenes park it on the empty right end
of the menu bar, so their status bar no longer shows the x/y read-out of wherever xvfb left the pointer. The references
of `syntax_tree_hex_selected`, `timeline_1000_frames` and `hdr_metadata_panel` are made again for that, from the same CI
run as the new scene's.

Local check (cloud container, Qt 6.8.3, Mesa llvmpipe under xvfb, 2026-12-30): the new Catch2 case passes (80
assertions); every scene renders, and two runs of each differ by at most 3/255 on a few anti-aliased pixels, which
`imgdiff --mode ui` passes. With the old references, only the status-bar x/y read-out of `timeline_1000_frames` and
`hdr_metadata_panel` differs.

Mac Mini corpus record (the three [container] cases CI skips): CI has no generated `syn_*` streams in the `gui` job,
so these cases show as Skipped there (#2023). They ran on the Mac Mini on 2026-12-30 (Wed Dec 30 12:12:05 PST),
commit 0a21616fa92f7915e8ac32428b1c710670d27e95, macOS 15.8.2 (24H232), preset `macos-arm64-release`, after
`cmake --build build/macos-arm64-release -j4 --target ovt_tests_app_models`. The tests read the cache only through
`OVT_CORPORA_DIR`, and `OVT_REQUIRE_CORPORA=1` turns a missing file into a failure instead of a skip:

```sh
OVT_CORPORA_DIR=~/Library/Caches/org.openvideotools.ovt/corpora OVT_REQUIRE_CORPORA=1 \
  ctest --preset macos-arm64-release --output-on-failure \
  -R "Container acceptance (1: syn_mp4_frag_cmaf|d-1: syn_mp4_cenc|f-2: syn_mp4_broken_stco_beyond_eof)"
```

```text
1/3 Test #3725: Container acceptance d-1: syn_mp4_cenc's Encryption tab equals its schm, tenc and pssh .......   Passed    0.06 sec
2/3 Test #3852: Container acceptance 1: syn_mp4_frag_cmaf lists every moof with the right base decode time ...   Passed    0.06 sec
3/3 Test #3548: Container acceptance f-2: syn_mp4_broken_stco_beyond_eof validates to CNT-2007 ...............   Passed    0.06 sec
100% tests passed out of 3
```

The three files, each with sha256 equal to `tests/corpora/manifest.json` on 0a21616:

| id | source | sha256 |
|---|---|---|
| `syn_mp4_broken_stco_beyond_eof` | generated on the Mini (recipe 34): `PYTHONPATH=tools python3 tools/make_broken.py --stco-beyond-eof -o syn_mp4_broken_stco_beyond_eof.mp4`, 19 865 bytes | `e753223342d2854964bdf098e011728cda54896cfca05182f2aedc42bc7700c8` |
| `syn_mp4_frag_cmaf` | nightly run 52725277094, artifact `syn-streams` (recipe 21, oracle image), 535 654 bytes | `f54574dae10376b882f989017eb8219437a791a57757e4ff15edf62b108fe76a` |
| `syn_mp4_cenc` | same artifact (recipe 68), 870 397 bytes | `a05a3cceda575c3e57b92d86193033efc4a4de461a3dc490e0d324a0e35e6d75` |

The stco case also passed in the cloud container (Ubuntu, Qt 6.8.3, debug build of 0a21616, 2026-12-30) with a file
generated the same way (same sha256).
