# Specification changelog

Newest first. Format and versioning rules: chapter 16 §16.2.8.

## 1.0.0-rc105 — 2026-12-21

WI-2.438 close-out (its amendment under §16.2.8 rule 5, with the acceptance record).

- 14 §14.9.3 `bench_overlay_build_grid`: budget ≤ 15.5 ms on `m1-air-8gb` (median 12.275 ms of the Mac mini M4 run of 2026-12-21 at load about 25, plus 25 % rounded up to 0.5 ms), in place of "set from the idle run"; the owner accepted the loaded run (#1143). `tests/perf/budgets.json` carries the same value.

## 1.0.0-rc104 — 2026-12-21

Spec-amendment pass 78: two accepted `spec-question` answers folded (#1174 Reviewer D, #1189 Fable reviewer). No code change; the `IndexStreamIndex` envelope shape ships with PR #1176 and the `ovt_fb_structural_diff` entry point with WI-1.507b.

- `12-cli-and-api.md` §12.2.4 (#1174, Reviewer D comment 7918143865, accepted in full): `ovt index` `result` is the `StreamIndex` JSON image plus CLI-only members `summary` (with `--summary`; member list given, `frames` = every decoded frame incl. hidden AV1 frames, `shown` = shown ones), `gops[]` (`{start_decode_index, length, bytes, types: {<FrameType>: count}}`) and `refgraph[]` (`{decode_index, refs: [int]}`); `--summary` drops `units`/`frames`/`display_order`/`parameter_sets`/`sei`/`diagnostics`; `--with-headers` covers every `Unit` record (`units[]`, `parameter_sets[]`, `sei[]`); `CLI-0006` for `--summary`/`--gop`/`--refgraph` with `-f fb` and for `--summary` with `--with-units`/`--with-headers` (§12.1 row updated); cache scope = the FR-GEN-005 default track only (explicit `--track` builds without the cache), the CLI computes the §6.2.8 source hash and adds the `OVTI` identifier, `cache hit` Info log + `--time cache_hit`; the generated `IndexStreamIndex` envelope shape comes from `tools/fbs_to_jsonschema.py` (PR #1176), no FlatBuffers schema change. WI-1.505 AT2 compares against `ovt frames f --order decode -f csv | wc -l` − 1; WI-1.505 Notes record the ruling. `06-data-model.md` §6.7 `index.fb` line notes the default-track scope. Closes #1174.
- `12-cli-and-api.md` §12.2.6, §12.1, §12.3, WI-1.507 (#1189, Fable reviewer comment 7922082795, accepted with five adjustments): **WI-1.507 split per §16.2.6** — part a (recon dump path: `--container y4m|yuv`, `--bitdepth`, crop flags, `--plane`, `--frames`/`--seek`, `--md5`/`--md5-file` + sequence MD5, `DumpManifest`, `--time`, `decode` alias; ATs 1–2; touches no public header) and NEW `### WI-1.507b` (size **M**: `--diff` over a new C entry point, `--png`/`--png16`/`--range` linking `libovt-render` into the CLI, `--info`, `--pixel`, `--histogram`, `--no-film-grain`, `--order decode`; Depends WI-1.507, WI-0.085; FR-CLI-007, FR-DEC-008); part-b flags are unknown options (`CLI-0001`) until part b lands and are marked *WI-1.507b* in the flag table. **`ovt_fb_structural_diff`** (`ovt/syntax.h`, §12.3.8 + §12.3 header table; ships in WI-1.507b with a Fable reviewer): signature `(a, a_len, b, b_len, root_type, ovt_Buffer* out_json)`, compact JSON `{root_type, differences:[{path,a,b}]}`, `OVT_E_INVALID_ARG` for null/unknown root type/identifier mismatch, `OVT_E_CORRUPT` + `API-0003` for a buffer failing the verifier, verified binary buffers only, exported through `core/ovt_core.map` (additive). **Output routing**: `-o <file>` → pictures to file, manifest to stdout (`text`: md5 lines or `wrote <n> frames to <path>`); explicit `-o -` → pictures to stdout, manifest to stderr as one JSON line (`--format fb` with `-o -` = `CLI-0006`); no `-o` with `--md5` → nothing on disk, `DumpOutput.path`/`container` = `""`; neither → `CLI-0006` `options --md5 and -o: one is required` (added to the `CLI-0006` row); `--md5-file` default only for a file `-o`. **MD5 bytes**: per-frame MD5 over the bytes written for the frame (cropped planes at native depth by default = ffmpeg framemd5 layout), `sequence_md5` over all of them in output order. **Non-recon stages until WI-2.521**: full enum accepted, any value but `recon` exits 4 with one **Error** `CLI-0012` (`stage <s> is not available: non-recon stages arrive with WI-2.521`); the `CLI-0012` row gains the Error case (exit 4) next to #1128's Warning case; `--plugin` accepted and ignored for `recon`. **Y4M header**: FFmpeg `yuv4mpeg` chroma tags, `Ip`, `A0:0`, `XCOLORRANGE=`, `XCSITING=` when known, `F` from the first two pts else `25:1`, mixed depths at the luma depth, mid-stream format change → exit 4 + `CLI-0009` for Y4M (`yuv`/`--md5` continue). **`--frames`**: all §12.1.5 forms, `rap` = `ovt_stream_rap_before(d) == d`, seek to the first selected index, stop after the last bounded one, past-the-end = `CLI-0003`. `16-roadmap-and-work-items.md` §16.4: WI-1.507 row retitled (part a), NEW WI-1.507b row, WI-1.510 Depends lists WI-1.507b (its block's range `WI-1.502–WI-1.509` now covers it), counts 1 → 141, total 432. `04-requirements.md` §4.17: FR-CLI-007 and FR-DEC-008 claim rows list WI-1.507b. `14-testing.md` WI-1.574b Depends (and its §16.4 row) gain WI-1.507b (`--no-film-grain`); the `--info`/`--pixel`/`--histogram` `DumpManifest` members are recorded as a part-b schema change needing owner approval. Closes #1189.

PATCH-level: clarifications, a §16.2.6 split with a new follow-up work item and a public C entry point specified for that follow-up (additive, no `OVT_API_VERSION` bump); no schema or existing-interface change.

## 1.0.0-rc103 — 2026-12-21

Two accepted `spec-question` answers that add Android follow-up work items, and one fuzz-build note.

- #724 (11 WI-A.452 Notes; new `### WI-A.452b`; 16 §16.4 row; 04 FR-AND-005/006/017 claim rows): WI-A.452 ships the SAF flows in Kotlin with native Android UI (`GUI-AND-0001` prompt and copy progress as `AlertDialog`s of `MainActivity`, recent list and export entry in the WI-0.051 debug overlay); WI-A.452b pushes `RecentFiles.kt` entries into `AndroidShell.qml`, shows them on the Welcome page and sends the open, recent-open and export actions back to Kotlin as root-item signals through `QtQuickView`, so the opened document reaches `Project`.
- #1183 (11 new `### WI-A.453c`; 16 §16.4 row; 04 FR-AND-011 claim row): with `OvtStyle.touch` the menu bar, toolbar and status bar use the 48 dp hit sizes; below 1200 dp one "☰ Menu" button opens the eight menus and the toolbar keeps the working actions plus Play/Pause, Step, Fit, the plane and overlay-mode combo boxes and Jobs with the rest in a "⋯" overflow menu (fits 840 dp); `test_a11y.cpp` gains a shell-chrome case at 900 dp.
- 08 WI-4.208 Notes (coordinator ruling 2026-12-21, precedent #1000): `mpd::Options::max_segments` defaults to 1 000 000; the `fuzz_mpd` target lowers it to 100 000 in `FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION` builds.
- §16.4 counts: A → 33, total 431.

PATCH-level: two accepted `spec-question` answers adding two follow-up work-item rows (QML and Kotlin only) and one fuzz-build note; no requirement, public interface or schema change.

## 1.0.0-rc102 — 2026-12-21

Two accepted `spec-question` answers on the Python wheel, the WI-4.540 a/b/c split (three new work-item rows), one landed-hardening note and two reviewer corrections.

- #1132 (12 WI-4.540 acceptance test 1): cites the FR-API-008 wheel import/version line (`pip install ovt-*.whl && python -c "import ovt; print(ovt.__version__)"`) instead of FR-API-001; `python/tests/test_open.py::test_version_and_api` is the same check; the FR-API-001 claim row keeps WI-4.540 for the C-API-only rule.
- #1133 (12 §12.4.1 Binding technology and Bundled native code rows; 13 §13.2.1 `ovt_core` and `ovt_py` rows, `OVT_BUILD_PYTHON` option, §13.3 vcpkg port list, manifest listing and `python` feature): pybind11 comes from PyPI (pinned in `python/pyproject.toml` `build-system.requires` and `tools/requirements-test.txt`; no vcpkg port, whose `python3` dependency would build a CPython the extension must not match); `ovt_py` links the shared `ovt::core` through the C API, bundled in the wheel with an `$ORIGIN` / `@loader_path` RPATH; no `ovt_core_static` link.
- WI-4.540 split a/b/c (coordinator, 2026-12-20; definition from the implementing thread): 12 `### WI-4.540` Goal; new `### WI-4.540a` (skeleton and `ovt._core` bindings, PR #1135), `### WI-4.540b` (pure-Python object model), `### WI-4.540c` (`wheels.yml`, cibuildwheel, repair; its deviations from the §13.7.1 `python-wheels` row — build only, no trusted publishing or `id-token`, pull requests build Linux x86_64 only, `OVT_PATENT_CODECS_IN_CORE=OFF`, no plugins or UVQ — recorded in its Notes until the owner rules); 16 §16.4 rows; 04 FR-API-001/007/008/010/101/103/106 claim rows.
- 07 §7.6.4 heat map and WI-4.106b Notes: `coded_w`/`coded_h` of the mismatch map are bounded by the luma plane actually compared and by 16 896 samples per side (H.265 level 6.2 picture bound), because `FrameInfo.coded_size` is plugin or cache data (fuzz finding fixed in PR #1168; code-only hardening, no interface change).
- 14 §14.9.3 `bench_overlay_build_grid` (reviewer D): keeps the empty-`FrameAnalysis` baseline; only `bench_overlay_build` subtracts the `layers = 0` build of the same frame (1.0-rc101 had tied both to it).
- 11 WI-4.470a step 2 (reviewer D): `bit_rate_value_minus1` becomes `(v + 1) // 2 − 1` (halving the actual `BitRate`; 0 stays 0), as PR #1138 implements, not ⌊v/2⌋.
- §16.4 counts: 4 → 75, total 429.

PATCH-level: two accepted `spec-question` answers (test text and build-source wording), one split record with three new work-item rows, one hardening note and two wording corrections; no requirement, public interface or schema change.

## 1.0.0-rc101 — 2026-12-21

One accepted `spec-question` answer and one split record (two new work-item rows).

- #1164 (13 §13.3.1 libplacebo row, WI-0.015 Notes): `-Dopengl=enabled(Android, Linux)/disabled(macOS)`; on Linux the caller passes `eglGetProcAddress` so `gl-proc-addr` stays Android-only; the GL backend hosts `ovt_tests_placebo_gles` on Mesa surfaceless EGL (PR #1166) and backs the FR-LNX-001 GLES fallback; the Flatpak module keeps `-Dopengl=disabled` until a Linux GL row exists in chapter 10 §10.2.2.
- WI-4.470 split a/b (coordinator, 2026-12-21; the single PR was 1 901 lines): 11 `### WI-4.470` Goal and acceptance test 3; new `### WI-4.470a` (`tools/hevc_halve_bit_rate.py` and its pytest, PR #1138) and `### WI-4.470b` (`HrdModel`, `BufferPanel.qml`, tests and record); 16 §16.4 rows; 04 FR-GUI-032 claim row; 14 §14.11 phase 4 item 4 names the tool. WI-4.470 stays as the umbrella and is Done when both parts are.
- §16.4 counts: 4 → 72, total 426.
- 14 §14.9.3 `bench_overlay_build` / `bench_overlay_build_grid` baseline (coordinator, 2026-12-21): the subtracted baseline is the same frame built with `layers = 0` (selection rects excluded as well as the grid tree), not an empty `FrameAnalysis`; the 12 ms budget was set on those rects-excluded numbers.

PATCH-level: one build-option clarification already allowed by FR-LNX-001 and one split record with two new work-item rows; no requirement, interface or schema change.

## 1.0.0-rc100 — 2026-12-21

The owner raised the header-only index budgets to the measured M4 figures; the overlay build benchmark is split so that the grid tree has its own budget (#1143).

- Owner's decision (Karl, 2026-12-21): `bench_index_h264_1h_1080p` ≤ 3 000 ms (was 2 000), `bench_index_h265_10min_1080p` ≤ 1 300 ms and `bench_index_av1_10min_1080p` ≤ 1 000 ms (were 400) on `m1-air-8gb`, rounded up from the M4 run (2 903 / 1 260 / 939 ms); 14 §14.9.3 rows and `tests/perf/budgets.json` (checked by `tools/check_budgets.py`; `tools/tests/test_perf_tools.py` assertions follow); every sentence quoting the old figures: 00 §0.5 step 4, §0.7.4, D5; 04 NFR-001, FR-SYN-016; 05 §5.3 targets; 07 §7.4.5 budget (per-unit ≈ 12 µs), WI-1.125 Goal and acceptance test 1 (the hosted-CI 2.5 s aside replaced by the §14.9.4 smoke); 12 §12.2.4 purpose, WI-1.505 step 5; 14 §14.10.3 check 7, WI-1.573b acceptance test 1; 16 §16.3 check 4 and gate row 10. The `pixel-tablet` 10-minute rows stay at 1 200 ms for want of device data.
- #1143 (14 §14.9.3, 10 §10.5.8, §10.9 benchmark list, WI-2.438, 16 §16.3 render_bench row and check 6): `bench_overlay_build` (≤ 12 ms, raised from 8 ms by the owner on 2026-12-21) times the cell, heatmap and MV instance arrays only; `build_grid_tree` and `build_selection_rects` are timed by the new `bench_overlay_build_grid`, both reported with the `layers = 0` baseline of the same frame subtracted (selection rects excluded, clarified in 1.0-rc101) unless the owner adds an overhead counter; its budget is set from the idle M4 run plus 25 % when WI-2.438 records it (`tests/perf/budgets.json` row added with `null` budgets until then); §10.5.8 gains the two rows; if the idle figure exceeds 16 ms a follow-up work item makes the build lazy or viewport-limited instead of raising the budget.
- Owner's rulings (Karl, 2026-12-21 04:33Z): `bench_overlay_build` budget 8 → 12 ms (14 §14.9.3, `tests/perf/budgets.json`, WI-2.438 Notes, 16 §16.3 check 6); WI-1.125 index memory target 200 → 350 MB peak RSS (07 §7.4.5, WI-1.125 acceptance test 1); #1160 accepted (14 §14.4.15 Compare row, WI-1.575 Produces/step 5/acceptance tests 1–2/Notes): a render-parity reference is valid only on the Vulkan implementation recorded in `render-parity.json` `vulkan_device`; other devices compare against a same-device capture from the pinned oracle mpv or SKIP, never the lavapipe references with looser tolerances; `.github/workflows/goldens-render.yml` regenerates the references with `packages: read`.

MINOR-level: requirement numbers change (NFR-001, FR-SYN-016, D5 index budget) by the owner's own decision; the §14.9.3 budget table and `tests/perf/budgets.json` change together; no interface, CLI-grammar or schema change.

## 1.0.0-rc99 — 2026-12-20

WI-4.106 split a/b/c (coordinator ruling); its Produces line stops claiming files other WIs own.

- 07 `### WI-4.106` title, Goal, Produces, Notes; new `### WI-4.106b` and `### WI-4.106c` blocks; 16 §16.4 rows; 04 FR-DEC-012 claim row — coordinator split (2026-12-20): a = D.3.19 picture hashes and the `VerifyReport` schema fields (PR #607), b = comparator and report builder (PR #971), c = fuzz target, JSON test, moved `VER-0004` tests and acceptance record (PR #1152); the `--verify-with` flag is WI-2.521's, `ovt verify` WI-4.543's and the GUI "Verify" action chapter 11's, so WI-4.106 no longer lists `cli/src/cmd/analyze.cpp` or a GUI hook; acceptance tests 1–2 are recorded against the comparator harness until the driver exists; the `SPEC-ASSUMPTION(#606)` schema comments go in a follow-up PR after part c.
- §16.4 counts: 4 → 70, total 424.

PATCH-level: one split record with two new follow-up work items and a Produces correction; no requirement, interface or schema change.

## 1.0.0-rc98 — 2026-12-20

Four accepted `spec-question` answers, the WI-2.489 split and two landed-code notes; three new follow-up work items (WI-2.491, WI-2.486b, WI-2.489b).

- #1128 (12 §12.2.16, §12.1 `CLI-0012` row, §12.1.4, WI-4.544; `schemas/ovt-cli-1.schema.json` + `tools/fbs_to_jsonschema.py`): `ovt doctor` findings are `DEC-PLUGIN-0001` (missing H.264/H.265 plugin) and `CLI-0012` (capability not available: Info when absent, Warning when the probe failed); `--strict` row (exit 1 on any failed probe); `--decode-test` results as `hw_decoders` lines; `ovt_render_probe_json()` returns one `{gpu, displays}` document split by the CLI; the envelope `code` pattern becomes `^[A-Z][A-Z0-9]*(-[A-Z0-9]+)*-[0-9]{4}$` so qualified codes validate; WI-4.544 AT1 adds `displays_json`, AT3 added.
- #1125 (09 §9.3.4, §9.2.4 schema, FR-VQ-004 row, WI-3.301): rates differ when `max/min − 1 >= 0.001` (inclusive); `match_timestamps` tolerance is max(half the shorter frame duration, `epsilon_seconds`), ties to the earlier frame, one-to-one pairing; odd luma crop origins in subsampled chroma use `floor(x0/sub)`..`ceil((x0+w)/sub)`; Produces lists `bit_depth_hwy.cpp`.
- #1137 (11 §11.3.20, WI-4.470): chart on QtQuick.Shapes (Qt Graphs optional, not used); snake_case Produces; marker double-click seeks and publishes the trace diagnostics, Diagnostics row selection recorded as an open follow-up.
- #1121 (11 §11.3.2, §11.4.2, WI-2.486 Notes, WI-2.489, 04 FR-GUI-021 claim row, 16 §16.4): slot B with one file is the active file again, with two or more the first other file; B shares the `AnalysisHost` store for the same stream; `panel_state` round trip is new WI-2.491; `CompareController::setFileB` is new WI-2.486b.
- WI-2.489 split a/b (coordinator, 2026-12-20): part a = `DualViewController`, `StreamSession::releaseAnalysis`, controller/session/feed tests (PR #1122); new WI-2.489b = QML panes, `PictureDecodeFeed.fileId`, `test_dual_view.py`.
- 12 WI-1.512 Notes and the rc78 CHANGELOG line: the `ovt::jobs::run` last-error gap (#989) is done (PR #1130). 11 §11.3.3 and WI-2.481 step 4: WI-2.431b landed (PR #1123).
- §16.4 counts: 2 → 62, total 422.

PATCH-level: four accepted `spec-question` answers, one split and two landed-code notes; one additive JSON-schema pattern fix in `docs/spec/schemas/ovt-cli-1.schema.json` (generator `tools/fbs_to_jsonschema.py` changed identically); no FlatBuffers, C header or CLI-grammar change.

## 1.0.0-rc97 — 2026-12-20

MINOR-level (FlatBuffers schema, additive): WI-4.106 part a (PR #607) folds in the accepted answer of `spec-question` #606. No public C header, plugin ABI or CLI grammar change; the chapter 7 §7.6.4, chapter 12 §12.2.12 and WI-4.106 **Produces** prose follows in spec-amendment pass 17 (1.0-rc37), which closed #606.

- 6 §6.3 `VerifyFrame` — appended `diagnostics:[Diagnostic]` (the `VER-0001..VER-0004` Diagnostics of the frame, chapter 7 §7.6.4), `mismatch_map_blob:string` (Picture-store key of the mismatch heat map: U8, one byte per 4×4 luma cell, row-major, bit p set when plane p differs; empty when the frame matches) and `mismatch_cells_w:uint`, `mismatch_cells_h:uint` (⌈coded_w/4⌉ × ⌈coded_h/4⌉; 0 without a map); §6.3 had no slot for the Diagnostics chapter 7 and FR-CLI-014 require — WI-4.106 (#606 points 1, 3)
- 6 §6.3 `VerifyReport` — appended `diagnostics:[Diagnostic]` for Diagnostics of the run that belong to no single frame — WI-4.106 (#606 point 1)

## 1.0.0-rc96 — 2026-12-20

CC-BY-4.0 generated schema tables allowed in `core/` with attribution (#1126, owner OK 2026-12-20).

- #1126 (15 §15.3 matrix, 08 WI-4.200 Notes): the CC-BY-4.0 row no longer reads "docs only" for `core/`/`render/`: data tables generated from a specification's machine-readable schema (facts only, no prose) are allowed with the upstream credited in the generated file's SPDX header, `REUSE.toml` and `tools/derived_files.toml`, owner approval per source; first case the IETF CELLAR EBML/Matroska schemas behind `ebml_schema.gen.cpp` (WI-4.200, PR #626). CC-BY-SA-4.0 stays docs only. `tools/license_policy.toml` ids unchanged.

PATCH-level: one accepted `spec-question` answer carrying the owner's 2026-12-20 licence decision; no public interface or schema change, no licence id added.

## 1.0.0-rc95 — 2026-12-20

Seven accepted `spec-question` answers; two new follow-up work items (WI-1.236b, WI-4.214d).

- #1102 (11 WI-2.481b AT3): picture-only mode is `F11` Plain picture per §11.4.2 and FR-GUI-008, not `F1`.
- #1109 (08 WI-1.236 AT1): the 95 % coverage gate counts (box type, file) pairs exercised by the conformance corpus; the distinct-type figure is printed beside it and uncovered types are listed as the decoder backlog.
- #1119 (08 WI-1.236 step 3, new WI-1.236b, §16.4 row): the WI-0.555 normalisers read the flat name maps from `tools/oracle_maps/*.json`; goldens unchanged.
- #1116 (14 §14.4.15, WI-1.575 Interface): mpv `video`-mode screenshots ignore `--target-*`, so the SDR capture is sRGB/BT.709 at 203 nits like `SdrPng8`; capture adds `--hdr-compute-peak=no` (both modes), `--screenshot-high-bit-depth=no` (SDR), `--screenshot-format=png` (HDR pass-through); `imgdiff.py --sdr-transfer auto|srgb|bt1886`; lavapipe needs `--vulkan-device`; `nits_reference.py` is the WI-0.555 Y4M normaliser fed by `ffmpeg -f yuv4mpegpipe`.
- #1117 (14 §14.4.15 Golden file, WI-1.575 Produces/AT2/Notes): no Git LFS; references are ordinary files under the 2 MB cap, a capture that does not fit is stored as a fixed rectangle (`crop` in `render-parity.json`) and compared over that rectangle; the `syn_h265_main10_pq_hdr` frame-10 HDR reference keeps the 800×450 centre.
- #1104 (15 WI-0.606b Interface/Notes): what `tools/rename_dry_run.sh` counts and ignores; Kotlin sources, Android identifiers and the Flatpak id need a manual pass on a rename.
- #1114 (08 WI-4.214c AT1/Produces/Notes, WI-1.211 AT1, new WI-4.214d, §16.4 row): the oracles print no field values for the phase-4 boxes, so AT1 is the box-tree comparison on the `syn_*` fixtures; goldens for the fourccs absent from the corpus and the `cta_cmaf_video_cmfv` mp4box.js golden (after #517) move to WI-4.214d.
- §16.4 counts: 1 → 140, 4 → 68, total 419.

PATCH-level: seven accepted `spec-question` answers, two new follow-up work items and acceptance-test clarifications; no public interface or schema change.

## 1.0.0-rc94 — 2026-12-17

`ToneMap::Auto` resolved to the §10.3.4 default curve; badge names the applied curve (#1096).

FR-HDR-003 (chapter 4 and the chapter 10 mirror) and the glossary `ToneMap` entry: `Auto` selects the §10.3.4 default curve (libplacebo spline, scene-adaptive peak detection), not BT.2390, when the display peak is below content peak. FR-HDR-007: the badge is `Tone-mapped (<function>, 203 → <peak> nit)` naming the curve the renderer actually applies, so the default `Auto` reads `Spline` and `BT2390` reads `BT.2390`; source side is the 203 cd/m² BT.2408 reference white. FR-GUI-016 acceptance: status bar reads `SDR · tone-mapped Spline` under the default. WI-1.468 Goal, step 3 (function = applied curve; target peak = HDR panel override, `clip_nits` for `Clip`, else 100 nit) and acceptance test 3 updated; Notes record the ruling. §16.3 manual check 11 names the `Auto` roll-off instead of BT.2390. Closes #1096.

PATCH-level: one accepted `spec-question` answer (#1096) aligning FR-HDR-003, FR-HDR-007, FR-GUI-016, the glossary and WI-1.468 with the §10.3.4 tone-map table; no public interface or schema change.

## 1.0.0-rc93 — 2026-12-16

PATCH-level: documents one optional project-file key that WI-1.463b (PR #1085) introduced; additive JSON-schema change, no requirement or C-interface change.

- `11-gui.md` §11.2.1 and §11.2.6, `schemas/ovtproj.schema.json` (reviewer C on PR #1085): the `layout` object gains the optional `monitorWindow` array `[x, y, w, h]` (integers, screen pixels): the HDR monitor window geometry, written only once the window was placed, kept across layout presets, and left where it is by a layout that never placed it (WI-1.463b step 3).

## 1.0.0-rc92 — 2026-12-16

PATCH-level: four accepted `spec-question` answers with three new follow-up work items and one split; no public interface or schema changes.

- `11-gui.md` (#1079): NEW `### WI-1.468` Picture panel decode feed and `Tone-mapped` badge (phase 1 M1.4, S, depends on WI-1.456, WI-2.171, WI-1.463; claims FR-HDR-007, chapter 4 claim list updated): listener for the WI-1.456 `frameWanted` hook through the WI-2.171 playback decoder (HW first) to `PictureHost::set_picture()`, and the FR-HDR-007 badge. WI-1.456 step 1 names it; WI-1.463b Notes record the interim (synthetic frame for acceptance test 1, badge half of acceptance test 2 deferred in the manual record).
- `14-testing.md` (#1086): WI-1.574 split per §16.2.6: part a (PR #1087) is the two core tests over `ovt/decode.h`; NEW `### WI-1.574b` `ovt dump --md5` CLI test (phase 1 M1.3, S, depends on WI-1.574, WI-1.507); WI-1.574 is Done only when both parts are. §14.5.2: reference per manifest entry is `extract.md5_member`, else the committed per-frame list `tests/golden/md5/<id>.md5` (AOM lists verbatim), else the in-process FFmpeg `framemd5`; the AV1 row says the shipped `.md5` is a per-frame list and `aomdec --md5` one digest. §14.5.3: `test_decode_md5_corpus` covers the playback software path; plugin `Reconstruction` hashes stay with `test_xplugin_recon_equal` (WI-2.581–2.583).
- `07-bitstream-and-decoders.md` (#1081): §7.6.3 colour table: HDR10+ is presence only (the payload reaches the HDR panel through `HdrMetadata`; anything beyond presence waits for the WI-4.455 ruling); the container source of the merge is the track's `HdrMetadata` read once at `ovt_decoder_open()`, MP4 tracks only for now (Matroska/MPEG-TS gap); Dolby Vision precedence: container `dvcC`/`dvvC`, then `coded_side_data`, else frame side-data presence; `DEC-HDR-0001` once per decoder. WI-2.172 acceptance tests 2 and 3 run on the committed `core/tests/data/hdr/hdr_pq.{mp4,265}` fixture with in-memory `dvvC` and `colr` variants; corpus runs are an optional later record.
- `10-rendering-and-hdr.md` (#1089): §10.5.7 gains the GLES code-value rule (renderable copy read with `glReadPixels`, or a tiny pass into an `RGBA8`/`R32UI` target, mirroring the id-buffer 1×1 rule); NEW `### WI-A.407` GLES code-value probe path (Android) (phase A MA.2, S, depends on WI-A.403, WI-2.435; claims FR-PLN-002, chapter 4 claim list updated); WI-A.403 Notes record the Android gap until it lands.
- `16-roadmap-and-work-items.md` §16.4: rows WI-1.468, WI-1.574b, WI-A.407; WI-1.574 title gains the part-a marker; counts 1 → 139, A → 31, total 417.

## 1.0.0-rc91 — 2026-12-16

PATCH-level: one accepted `spec-question` answer with a new follow-up work item; no public interface or schema changes.

- `11-gui.md` §11.3.10 (#1082, coordinator ruling): new "Plane requests" paragraph: the GUI chooses `plane_stage_mask` for its `ovt_analysis_frame()` requests (`CoreFrameAnalyzer`, WI-2.480): all seven `PlaneStage` bits (intersected by the plugin with `ovt_AnalysisCaps.plane_stages`) only while the Block Samples panel is open, 0 otherwise; a frame analysed before the panel opened is re-analysed on demand by the panel's Analyse action; new requests carry 0 once it closes, but planes still standing in the plugin for the current decoder lifetime (§7.5.3) still arrive and are stored.
- NEW `### WI-2.483b` (phase 2 M2.3, S, depends on WI-2.483 and WI-2.480; §16.4 row, counts 2 → 59, total 414): `FrameAnalysisStore::setPlaneStageMask()`, panel open/closed binding, Analyse re-request, tests. WI-2.483 Notes point at it; WI-2.483 is complete at the panel-and-model scope (PR #1083).

## 1.0.0-rc90 — 2026-12-14

PATCH-level: follow-up wording after WI-1.123b (PR #1070) landed; no requirement, interface or schema changes.

- `07-bitstream-and-decoders.md` §7.3.9 Notes (#1066): the C.5.2 output model is now in the WI-1.123 DPB model (WI-1.123b, PR #1070); `DpbStepResult::discarded_by_no_output_of_prior_pics` lists the decode indices of the pictures emptied without output at the IRAP (a list rather than a flag: they precede the picture that carries the flag) and the builder clears `shown` for them, so `display_order` and `ovt_stream_frame_count` match conforming-decoder output; `PicLatencyCount` increments only for waiting pictures that follow the current one in output order (C.5.2.3).
- §7.3.10.2 and the WI-1.123b Produces line name the list; §7.6.3 Seeking and WI-2.171c acceptance test 1 drop the "until WI-1.123b lands" qualifier (the gap rule itself stays).

## 1.0.0-rc89 — 2026-12-14

PATCH-level: one accepted `spec-question` answer with a new follow-up work item, and one wording nit; no public interface or schema changes.

- `07-bitstream-and-decoders.md` (#1066, Fable reviewer ruling): §7.3.9 S6 `shown` rule gains `&& !discarded_by_no_output_of_prior_pics` and S9 excludes those pictures from `display_order`; new §7.3.9 Notes say the index over-counts them (and `ovt_stream_frame_count` with it) until WI-1.123b lands; §7.3.10.2 gains the sentence next to the RASL one (H.265 C.5.2.2: coded `no_output_of_prior_pics_flag` for IDR/BLA, inferred 1 for a CRA with `NoRaslOutputFlag = 1`; `shown = false`, `display_index = −1`, no Diagnostic); §7.6.3 Seeking records that the playback host returns exactly what the decoder outputs and a seek to a display index no picture carries positions on the next output picture; WI-2.171c acceptance test 1 compares in output order and tolerates such gaps.
- NEW `### WI-1.123b` (phase 1, S, depends on WI-1.123; §16.4 row, counts 1 → 137, total 413): H.265 C.5.2 output model in the WI-1.123 DPB model; acceptance tests over `jctvc_RAP_B_Bossen_2` (83 → 80 shown), `jctvc_NoOutPrior_A_Qualcomm_1` (43 → 40) and `core/tests/data/container_stream/hevc_eos_cra.hevc` (19 → 17), with the index goldens and `test_index_vs_ffprobe` expectations updated in the same PR.
- `12-cli-and-api.md` §12.3.9: `ovt_decoder_seek()` comment records the gap rule (the `ovt/decode.h` wording of WI-2.171c).
- `07-bitstream-and-decoders.md` WI-2.171e acceptance test 1: "identical across the four (access unit delimiters the TS muxer inserts set aside)".

## 1.0.0-rc88 — 2026-12-14

PATCH-level: two follow-up amendments to already accepted rulings; no requirement, interface or schema changes.

- `08-container.md` WI-1.233: Goal now names the extraction functions (`resolve_codec_private()`, `annexb_parameter_sets()`) and points the hand-over into the container-backed `AnalysisSession` at WI-4.215 step 4 (#1060); Notes record that WI-1.233 is Done at the extraction scope (PR #1038) and that the `create()` hand-over moved to WI-4.215 (phase 4 M4.2) with the rule that the `annexb` pre-push must not duplicate A3's parameter sets.
- `07-bitstream-and-decoders.md` WI-2.171e (after PR #1064): `UnitCursor` yields the unframed unit bytes at `file_span` (prefix excluded as `Unit.file_span` is); the host frames them in `push_units()` (WI-2.171c step 2: start codes for H.26x, `obu_size` inserted and `obu_has_size_field` set for AV1 Annex B); Produces adds `session.{hpp,cpp}` and the tiny synthetic MPEG-TS remux fixtures `core/tests/data/container_stream/{h264,hevc}.mpegts`; AT1 compares Annex B, ISOBMFF, Matroska and MPEG-TS (`CNT-0001`) fixtures of the same stream; Notes say `mkv_test3` is not a `CNT-0001` case (WI-1.126c locates its stripped prefix).

## 1.0.0-rc87 — 2026-12-13

PATCH-level: records one accepted `spec-question` answer and two wording corrections. No requirement, schema, CLI grammar or public C API changes.

- #1060 (chapter 8 WI-4.215): retitled "Container-backed analysis path: Role B (TS, Matroska) integration and `codec_private` hand-over"; Goal widened to every container-backed analysis path; new step 4 passes `resolve_codec_private(stream, track)` to the `AnalysisSession` options and pushes `parameter_sets` before the first slice for `annexb`; Produces gains the `analysis_api.cpp` session construction and `test_codec_private_create.cpp`; new acceptance test 3 (`syn_h265_main10_hev1.mp4` → `create()` receives the `hvcC` payload). WI-1.233 stays Done at its extraction scope. §16.4 row title updated.
- Chapter 7 §7.6.3: the table-shape paragraph now says Role B streams *that reported `CNT-0001`* go through WI-1.131's `UnitSource`, matching the feeding paragraph.
- Chapter 7 WI-2.171e: the MPEG-TS fixtures are tiny synthetic generated files under the 2 MB gzip cap, never corpus media (chapter 14 §14.2).

## 1.0.0-rc86 — 2026-12-13

PATCH-level: records one accepted `spec-question` answer confirmed by the Fable reviewer and two §16.2.6 split records. No requirement, schema, CLI grammar or public C API signature changes; `ovt/decode.h` gains two diagnostic codes in comments.

- #1055 (chapter 7 §7.6.3, §7.9.4, WI-2.171c): the playback host pushes one access unit per `FrameInfo` in decode order, read at the units' `file_span`s for elementary streams, Role A containers and contiguous Role B packets (start codes for H.26x; `obu_size` inserted and `obu_has_size_field` set for AV1 Annex B) and through WI-1.131's Role B `UnitSource` packet walk over the WI-1.230 `Demuxer` for streams that reported `CNT-0001`; `pts = dts = opaque = decode_index`; §7.5.3 A3 parameter sets first; RASL after CRA and enhancement layers not pushed; no libavformat demuxer of its own. Seek = `display_order → rap_before` + `reset()` + discard; `FrameId` exact from `opaque` (`show_existing_of` for AV1). New codes `DEC-PLAY-0001` Warning (rejected access unit; `OVT_E_CORRUPT` only when every unit since the last RAP was rejected) and `DEC-PLAY-0002` Error (no RAP before the seek target, `OVT_E_UNSUPPORTED`), module `decode`. WI-2.171c Depends, steps and Notes reworded.
- WI-2.171e (chapter 7, §16.4): new part of the WI-2.171 split — index-side `UnitCursor`/`PacketCursor`/`units_at_file_span`, the Session's `parameter_set_units_before` export, MPEG-TS fixtures and `test_unit_cursor` (S, M1.3; depends WI-2.171b, WI-1.131, WI-1.230), ordered before part c; WI-2.171c now depends on WI-2.171e and WI-1.121; every acceptance test stays in exactly one part. Counts 1 → 136.
- WI-2.481 (chapter 11, §16.4): size-cap split of PR #1036 (comment 7669815241) — new **WI-2.481c** render-side `cvd_palette` (palette/halo rebuild, WI-2.437 cache key, `config()` line; cache-key acceptance test) and new **WI-2.481d** `LegendPanel.qml` with its shell registration, CMake and 48 dp accessibility scan (scan acceptance test); WI-2.481 keeps presets, toggles, the Legend data model, acceptance tests 1 and 2, the corpus tests and the Mini record. WI-2.481b (#1052) is unchanged. Counts 2 → 58 (total 412).

## 1.0.0-rc85 — 2026-12-13

PATCH-level: records one accepted `spec-question` answer as a new follow-up work item, and two cosmetic corrections from the pass 58/59 reviews. No requirement, schema, CLI grammar or public C API changes.

- #1052 (chapter 11 §11.2, WI-2.481): new **WI-2.481b** — `PictureHost` takes `OverlayModes.config()` and `FrameAnalysisStore::get(frame)` for the frame on screen, builds the `OverlaySet` through `OverlayBuilder` (WI-2.437 cache), merges its draw-time fields after the build, calls `VideoSurface::set_overlays`, shows the §11.3.2 "analysis pending" band meanwhile (M, M2.2; depends WI-2.481, WI-2.480, WI-2.490, WI-1.405, WI-2.437). WI-2.481 keeps its scope; its Notes and the §11.2 "Data source" line record the hand-over as WI-2.481b. Chapter 4 FR-BLK-017 row and chapter 16 §16.4 row added; counts 2 → 56 (total 409).
- WI-2.482 (chapter 11): part a gets acceptance test 3 (every `HevcCu` field decoded through reflection with its schema name and value, `test_fb_reflection`); acceptance test 1 is wholly part b (WI-2.482b); split note updated.
- Front matter: the 1.0-rc84 history row gains the "Spec-amendment pass 59:" lead and the "see CHANGELOG.md" tail the other rows carry.

## 1.0.0-rc84 — 2026-12-12

PATCH-level: records four accepted `spec-question` answers and the work-item splits they imply. No requirement, schema, CLI grammar or public C API changes; the playback decoder table is OVT-private (#1040).

- #1043 (chapter 12 §12.1.2, §12.2.14, WI-2.520): `--plugin-dir` calls `ovt_plugins_add_search_path()` and removes `OVT_PLUGIN_PATH` from the CLI process environment; `--check` exits 6 only on Error-severity codes (`ANA-PLG-0002` Warning does not); `--decoders` is empty with Info `CLI-0012` until WI-2.171; entry points in `core/src/api/plugins_api.cpp`. WI-2.520 split per §16.2.6: part a (PR #1044) C API, host, fake plugin, library tests with a new acceptance test 1; new **WI-2.520b** `ovt plugins` subcommand (acceptance tests 2 and 3). `ANA-PLG-0004` recorded as an open follow-up.
- #1040 (chapter 7 §7.6.3, WI-2.171): the playback table is codec-only (`describe`, `supports`, `open`, `close`, `info`, `is_hardware`, `push`, `flush`, `reset`, `next`, `frame_release`; `struct_size` first); `playback.cpp`/`hwaccel_*.cpp` compile into the plugin as its third exported symbol and into `ovt_core_objects` as `ovt_playback_decoder_v1_builtin`, used first by `ovt_decoder_open`; hardware surfaces are handed over semi-planar and de-interleaved by the host `decode` module; the Seeking paragraph is the host algorithm in `playback_host.cpp`; the header may be edited within the WI until WI-2.171d merges. WI-2.171 split per §16.2.6: part a (PR #1045) header, resolution and contract test; new **WI-2.171b** (software path + fuzz target), **WI-2.171c** (host, acceptance tests 1 and 3), **WI-2.171d** (hardware paths, acceptance tests 2 and 4, Mini record). Chapter 4 §4.17 rows for FR-DEC-006/007/008/014, FR-AND-015, FR-MAC-004, FR-LNX-003, NFR-002/006 name the parts.
- Chapter 10 §10.11: new **WI-4.460** GPU-resident playback frames (`pl_map_avframe`, `CVPixelBufferRef`, DRM-PRIME), the deferred "where supported" clause of WI-2.171 step 3 (a deferral, not a narrowing).
- #1047 (chapter 13 §13.2.2): rows for `OVT_SHORT_NAME` (`OVT`), `OVT_ORG_DOMAIN` (`openvideotools.org`), `OVT_BUNDLE_ID_PREFIX` (empty = reversed domain) and the bundle-id derivation rule (`OVT Studio` → `org.openvideotools.studio`, `Foo` + `example.org` → `org.example.foo`); the Flatpak app id is not derived.
- #1046 (chapter 15 WI-0.606): split per §16.2.6 — part a (PR #1031) `TRADEMARKS.md`, checklist, `cmake/OvtBranding.cmake` with a new acceptance test 3; new **WI-0.606b** generation, string replacement, `tools/rename_dry_run.sh` and the `lint` step (acceptance tests 1 and 2). WI-0.609 and WI-A.456 depend on WI-0.606b.
- Chapter 16 §16.4: rows WI-2.520b, WI-2.171b/c/d, WI-4.460, WI-0.606b; WI-2.520, WI-2.171 and WI-0.606 rows marked part a; counts 0 → 91, 1 → 135, 2 → 55, 4 → 67 (total 408).

## 1.0.0-rc83 — 2026-12-12

PATCH-level: spec-amendment pass 58 folds the accepted answers of `spec-question` issues #1033, #1034, #1037 and #1032 and records the WI-2.482 a/b split (rulings 2026-12-12 under the Level-3 rule; all low risk, no public C header, schema, plugin ABI or CLI grammar change; `OverlayConfig` is the `render/include` C++ struct). No requirement text change.

- 13 §13.6.1 manifest block and Notes, `### WI-0.071` Notes — module paths are relative to the manifest (`modules/<dep>.json`); modules added for `pugixml`, `json-schema-validator`, `fast-float` and `vulkan-headers` (every `vcpkg.json` dependency the KDE 6.8 runtime lacks; `zstd`, `lcms2`, `curl` come from the runtime; `tools/gen_flatpak_sources.py` derives the set); the in-tree `sources:` entry is `type: dir` / `path: ..`, the Flathub copy swaps in `type: git` with tag and commit at release (WI-0.036) — WI-0.071 (#1033)
- 10 §10.2.5 `OverlayConfig`, `### WI-2.437` Notes, new `### WI-2.431b`, 11 §11.3.3, `### WI-2.481` step 4, 16 §16.4 row — `bool cvd_palette` (palette and halo textures from `kOverlayColorsCvd`/`kOverlayHaloCvd`, set by `K`, in the WI-2.437 cache key) and `uint8_t highlight_class = 0xFF` (hovered legend row, draw-time uniform, not in the key); the 20 % dimming of other classes in the fill passes is the new follow-up WI-2.431b (S, M2.2, depends WI-2.431, WI-2.436, WI-2.481), WI-2.481 keeps the hover app-side until then — WI-2.481, WI-2.431b (#1034)
- 14 `### WI-1.573` Produces/Interface/Steps/acceptance test 3/Notes, new `### WI-1.573b`, 16 §16.4 rows — the index is compared in-process with the committed oracle goldens (`test_index_golden.cpp` for the AV1 `inspect` parity; ffprobe, HM and JM parity in the existing index tests) and no `tests/golden/<codec>/<id>.ovt-index.json` is committed while `ovt index` (WI-1.505) does not exist; split per §16.2.6: part a PR #1039 (acceptance tests 1–2), part b WI-1.573b (S, M1.3, depends WI-1.573, WI-1.125): `bench_index_*` and acceptance test 3 with the M1 record; phase counts 1 → 132, 2 → 53, total 401 — WI-1.573, WI-1.573b (#1037)
- 07 `### WI-1.108` acceptance test 2 — wording: "for which A.2.2 forbids slice groups" (reviewer nit on PR #1030)
- 11 §11.3.9 Interactions, Cycle semantics, new Pixel probe row paragraph, `### WI-2.482` acceptance tests/Notes, new `### WI-2.482b`, 16 §16.4 rows, 04 §4.17 rows `FR-BLK-019`, `FR-GUI-009`, `FR-GUI-011`, `FR-GUI-102` — an ext row carries a `spec_ref` when its field has the `spec_ref` attribute in `ovt_model.bfbs` (none yet, so Explain stays disabled until a schema WI adds it); the cycle chain is the coding-tree path to the deepest block containing the position plus one entry per sibling kind under it in rank order (PU, then TU), same-kind nesting descending to the deepest, the position being the click, else the pinned probe, else the leaf origin; the Pixel probe row shows the renderer's `Pick` as the Picture host hands it over (read-out text until then) and computes nothing (FR-GUI-101); WI-2.482 split per §16.2.6: part a PR #1041 (reflection decode of `Block.ext`), part b WI-2.482b (M, M2.2: model, panel, chains, probe, Follow-MV, acceptance test 1 panel half and test 2); phase counts 2 → 54, total 402 — WI-2.482, WI-2.482b (#1032)

## 1.0.0-rc82 — 2026-12-12

PATCH-level: spec-amendment pass 57 folds the accepted answer of `spec-question` issue #1028 (ruling 2026-12-12 under the Level-3 rule; low risk, test-only consequence, no public interface change). No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 07 `### WI-1.108` acceptance test 2 — the FMO stream is `FM1_BT_B` (Baseline, FMO and ASO, 176×144, already in the manifest and the `h264-ps-golden` list): the test selects its PPS with `pic_parameter_set_id == 7` (the first of its eight PPSs has map type 0) and expects `num_slice_groups_minus1 == 6`, `slice_group_map_type == 6` and 99 `slice_group_id` entries equal to `PicSizeInMapUnits`; `CAPAMA3_Sand_F` is Main profile (A.2.2 forbids slice groups) and reports map type 0, so it was the wrong stream; test `h264_pps_corpus_fm1_bt_b_fmo6` replaces `h264_pps_corpus_capama3_fmo` — WI-1.108 (#1028)

## 1.0.0-rc81 — 2026-12-06

PATCH-level: spec-amendment pass 56 folds the accepted answer of `spec-question` issue #1017 (Reviewer C triage 2026-12-06; low risk, no public interface change). No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 14 §14.4.1 Tolerance, AV1 sentence — an OBU without `obu_size` (Annex B, or the last OBU of a sample) is compared as re-framed with `obu_has_size_field = 1` and the shortest `obu_size`, as the WI-1.572 driver's `reframe_annexb_obu` does, because the golden traces the FFmpeg IVF copy where every OBU carries `obu_size`; a sample is a unit's `sample_index` — WI-1.126d, WI-1.572 (#1017)

## 1.0.0-rc80 — 2026-12-06

PATCH-level: spec-amendment pass 55 records the §16.2.6 split of WI-1.221 (coordinator ruling 2026-12-06 on PRs #809 and #1003) and folds the accepted answer of `spec-question` issue #1000 (Reviewer D ruling 2026-12-06 on PR #1001); both low risk, no public interface change. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 08 `### WI-1.221` Notes, new `### WI-1.221b`, 16 §16.4 rows, 04 §4.17 `FR-CNT-008` row — part a (PR #809, merged) is the `moov` samples (`sinf`/`tenc` defaults, `stbl` `seig`, `saiz`/`saio`, constant IV for `cbcs`, `sample_clear_protected_ranges`, `Reader::encryption`, `ovt_container_encryption`, `moov` `pssh` list, one fuzz seed, `CNT-6002`/`6006`/`6007` (AVC)/`6008`/`6015`); acceptance test 1 runs on the 50 samples the corpus file holds, test 2 is the Mini record plus an in-memory `cbcs` test, test 3 on AVC; part b WI-1.221b (S, M1.3, PR #1003) is the fragment samples: `traf` `senc`/`saio`/`saiz`, fragment-local `seig`, `build_encryption_map` with a `FragmentTimeline*`, `CNT-6001`, `CNT-6014` IV-size inference, `CNT-6007` on HEVC (#812), two fragment fuzz seeds, corpus test `mpegff_video_cenc_roll_frag1s`; the WI-1.224 and WI-1.224c texts of rc79 now cite WI-1.221b; phase counts 1 → 131, total 399 — WI-1.221, WI-1.221b
- 07 §7.6.3 `create`, 14 §14.7.1 fuzz table — `ctx->max_pixels = 35 651 584 + 64 × 16 888` luma samples (H.264 Level 6.2 MaxFS = H.265 Level 6.2 MaxLumaPs, plus libavcodec stride-alignment slack over the tallest 16 888-row picture); a larger picture is rejected with `OVT_E_CORRUPT` and no frame; builds with `FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION` (`OVT_ENABLE_FUZZ`, OSS-Fuzz) use Level 3.1 MaxFS (921 600) and the `fuzz_plugin_push_ffmpeg` harness stops after a per-input budget of 16 pictures at that cap, keeping one input under the 10 s limit — WI-2.583 (#1000)

## 1.0.0-rc79 — 2026-12-06

PATCH-level: spec-amendment pass 54 folds the accepted answer of `spec-question` issue #1007 (Reviewer C ruling 2026-12-06 on PR #1008; low risk, no public interface change). No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 08 `### WI-1.224` acceptance test 1 — applies to the codes the ISOBMFF reader emits: every such code in `diag_codes.inc` (except `CNT-TS-*`/`CNT-EBML-*`) is emitted by an `isobmff-broken` file; the `CNT-IVF/ESB/OBU/Y4M/RAW` and DASH/HLS manifest families are covered by the emitting test of their own parser WI, named per family in the ledger `core/tests/container/diag_coverage_pending.txt`; a code is either emitted by a committed file or listed with its owner WI and test file, and a listed code a file now covers fails the test — WI-1.224 (#1007)
- 08 `### WI-1.224` Notes, new `### WI-1.224c`, 16 §16.4 rows — the split gains part b (PR #1008: `CNT-2016`/`2017`, the 18 registry rows without emitters as rows only, each on the ledger under its owner, the ledger test, first extra files) and part c (WI-1.224c: the remaining ISOBMFF numeric codes, M, M1.3); WI-1.224 is Done only when the ledger's ISOBMFF section is empty except for codes owned by another open WI (the WI-1.221 fragment part, PR #1003), which stay listed under that WI; phase counts 1 → 130, total 398 — WI-1.224, WI-1.224c (#1007)

## 1.0.0-rc78 — 2026-12-06

PATCH-level: spec-amendment pass 53 folds the accepted answer of `spec-question` issue #989 (Fable reviewer ruling 2026-12-05 under the owner's standing delegation; lint-rule wording that the merged WI-1.511b code and `tools/check_c_api.py --sources` already enforce) and records the WI-1.122b follow-up. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 12 `### WI-1.511b` steps 2–3 — "routed through `ovt::api::guarded()`" defined by shape: a definition is *trivial* (returns no `ovt_status`, no `new`, no throw, no `try`, calls only argument-less handle members and the last-error helpers; `delete` of a handle allowed) or *guarded* (first statement enters `guarded`/`guarded_or`/a wrapper, or `clear_last_error();` followed by a trivial rest or one exception-converting guard); a trivial-shaped function that returns `ovt_status` still clears on entry; the exempt kinds are listed in `ovt/status.h`, with close and free functions exempt only when they do nothing but delete the handle (PR #994 review) — WI-1.511b (#989)
- 12 §12.3.3 `ovt_last_error` comment — the last error is cleared on entry by every API call except the trivial ones that return no `ovt_status` — chapter 12 (#989)
- 12 `### WI-1.512` Notes — follow-up: an exception converted inside `ovt::jobs::run` yields a status without a last-error `Diagnostic` (the conversion may run on a pool thread); `jobs::run` should record it on the calling thread before returning — WI-1.512 (#989); done by PR #1130 (ac82c54, 2026-12-20)
- 07 `### WI-1.126c` Notes — the #992 item 1 rule covers every record unit the `*_mp4toannexb` filter copies from the sample entry, the `hvcC` SEI of types 39/40 included, not only parameter sets (`RECORD_UNITS` in `tools/trace_diff.py`; PR #1005 note) — WI-1.126c (#992)
- 07 `### WI-1.122` follow-up line, new `### WI-1.122b`, 16 §16.4 row — WI-1.122b (PR #777, merged dd6aa05) makes `h264::Dpb::step()` allocation-free in steady state (scratch members, insertion sort for ≤ 64 stores, `RefArena` for the per-frame record vectors of the three builders) so the §7.4.6 allocation audit of WI-1.125 holds; byte-identical output; recorded at Reviewer D's request; phase counts 1 → 129, total 397 — WI-1.122, WI-1.122b

## 1.0.0-rc77 — 2026-12-05

PATCH-level: spec-amendment pass 52 folds the accepted answers of `spec-question` issues #990 and #992 (WI-1.126c/d trace-level comparison and the WI-1.131 unit source; coordinator rulings 2026-12-05 under the owner's standing delegation). No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 14 §14.4.1 Tolerance — AV1 trace-level rules: OVT's unary runs (`increment_tile_{cols,rows}_log2`, `subexp_more_bits`), `lr_unit_shift` (+ extra shift, or + 1 with 128×128 superblocks) and `tx_mode_select` are compared in CBS's form; CBS `zero_bit`, OVT `trailing_zero_bits` and `tile_size_minus_1` are not compared; streams without temporal delimiters get one per sample and the test cuts at the golden's `temporal_units` — WI-1.126d, WI-1.572 (#990)
- 07 `### WI-1.126c` Notes — parameter sets of each run of non-VCL units are matched first (order inside one access-unit prefix not compared), every other unit in order by `nal_unit_type`; a golden parameter set that duplicates another golden unit may stay unmatched only if an identical golden unit is matched — WI-1.126c (#992 item 1)
- 14 §14.4.1 Tolerance — at trace level the opaque H.265 `extension_data` run is one collapsed element compared on start and length (an OVT node ending the unit may be longer); bit values and the stop-bit end stay with the value-level test; coverage-only nodes carry `SYN-H265-0004` and start at a golden element — WI-1.126c (#992 item 2)
- 07 `### WI-1.131` step 3 — when the whole packet is not found after `AVPacket::pos`, the packet minus its first k bytes (1 ≤ k ≤ NAL length size, ≥ 16 bytes left) is looked for and located at offset − k, so every unit's `file_span` is exact and only the first unit's `prefix_span` covers the stripped bytes (Matroska `ContentCompSettings`, `mkv_test3`); deeper header stripping stays unlocated with `CNT-0001` — WI-1.131 (#992 item 3)

## 1.0.0-rc76 — 2026-12-05

PATCH-level: spec-amendment pass 51 records a CI capacity decision and two wording nits from the pass-50 review. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 13 §13.7.1 `fuzz-nightly` row — 6 shards instead of 4 (target i in shard i mod 6); the per-PR `fuzz-smoke` keeps 4, so the two no longer share one shard split. Reason: about 15 targets per shard at 20 min plus the build overran the 350-minute job limit and the 12-03 to 12-05 nightlies ended cancelled (#987; the workflow change is PR #988) — chapter 13 (#987)
- 07 §7.2.4 — the Error `Diagnostic` of a failed unit sits in `Unit.diagnostics` and is mirrored, prefixed `unit N:`, in `StreamIndex.diagnostics` (Fable reviewer note on PR #984, matches `BuilderCore::unit_diagnostic`) — chapter 7
- 14 `### WI-1.572` Interface — `tools/corrupt.py --truncate <pct>|--flip <n>` replaced by the script's real modes (`--truncate-nal TYPE --keep-bytes N`, `--codec av1 --truncate-obu TYPE`, `--byte-xor OFFSET`, `--flip-slice-data`) — WI-1.572

## 1.0.0-rc75 — 2026-12-04

PATCH-level: spec-amendment pass 50 folds the accepted answer of `spec-question` issue #982 (Fable reviewer ruling 2026-12-04 under the owner's standing delegation; docs reconcile with the reviewed public header `core/include/ovt/index.h`) and one follow-up nit from the pass-49 review. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 07 §7.2.4 — a `ParseError` raised while indexing or re-parsing a unit becomes an Error `Diagnostic` on that unit's entry in the index; the unit keeps its partial tree, `ovt_stream_build_index` returns `OVT_OK` and continues with the next unit, and `ovt_stream_unit_syntax` returns the partial tree with `OVT_OK`; `OVT_E_CORRUPT` is the status only where a `ParseError` escapes a C function with no unit to attach it to (§12.3.1 rule 8 guard, `ovt_last_error()` carrying code and span), for example `ovt_syntax_trace` on raw bytes — chapter 7 (#982)
- 07 table 7.9 `SYN-H265-0003` — the unit keeps its partial tree instead of "becomes kind Bytes"; `parse_sps` re-raises a BitReader `BR-*` error with this code at the same bit offset — chapter 7 (#982)
- 14 `### WI-1.572` acceptance test 2 — reworded per codec with the real `tools/corrupt.py` edits (`--truncate-nal sps --keep-bytes <half>`, `--codec av1 --truncate-obu 1`) and both observation points (index: `OVT_OK` + Diagnostic with `SYN-H265-0003` for H.265, `BR-0001` for H.264 and AV1; guarded entry point: `OVT_E_CORRUPT` + `ovt_last_error()`); no new diagnostic codes — WI-1.572 (#982)
- 10 `### WI-2.433` Produces — `pass_labels.cpp`, `sdf_text.glsl` and `labels_zoom32.png` noted as part b's (WI-2.433b), Fable reviewer nit on PR #980 — WI-2.433

## 1.0.0-rc74 — 2026-12-04

PATCH-level: spec-amendment pass 49 records two §16.2.6 size splits already carried out in code and one build-dependency fix. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 10 `### WI-2.433` Split line, new `### WI-2.433b`, 16 §16.4 rows, 04 FR-PLN-003 mapping — WI-2.433 is an a/b split: part a (PR #653, merged 8638a95) delivered steps 1–2 (atlas generator, checked-in atlas, label strings); part b (WI-2.433b, PR #978) delivers steps 3–6 (`pass_labels.cpp`, `sdf_text.glsl`, auto-contrast, R-ZOOM-3 sample values) and the goldens `labels_qp_zoom8.png`, `labels_zoom32.png`, `labels_zoom48_yuv.png`, exercising all three acceptance tests plus a zoom-48 Y/U/V sample-value golden; a split, not a narrowing (coordinator and Reviewer C ruling on PR #978, 2026-12-04) — WI-2.433, WI-2.433b
- 11 `### WI-2.485` Split line, 16 §16.4 WI-2.485b row — part b landed as PR #970 (merged) — WI-2.485, WI-2.485b
- 13 §13.3.1 aqt module list, 15 Qt 6 LGPL row — `qtquick3d` added to the installed modules: the Qt 6 Graphs CMake package requires it; same licence as the other Qt modules (PR #970) — chapter 13, chapter 15
- 16 §16.4 preamble — phase counts refreshed: 2 → 52, total 396 rows — chapter 16

## 1.0.0-rc73 — 2026-12-04

PATCH-level: the accepted answers of `spec-question` issues #893 and #894 (WI-1.232b acceptance-test clarifications). No schema, public header signature, plugin ABI or CLI grammar change; the `DiagnosticList` table this work item uses landed in rc72 (#674, PR #691) and the public C function `ovt_container_demux_check` was declared in rc57 and is implemented by WI-1.232b under the Fable reviewer's approval.

- 08 `### WI-1.232b` steps and acceptance test 1 — `ovt_container_demux_check` runs `match_tracks`, hands every matched track its `SampleMap` and reads every packet of the matched streams once, so the `CNT-0904` rows of the signature are produced; acceptance test 1 compares against `match_tracks` followed by that pass — WI-1.232b (#893)
- 08 `### WI-1.232b` acceptance test 3 — the raw file is opened with `--raw-format` (§12.1.5; `--raw` is the `dump` output flag); the core half (`OVT_E_UNSUPPORTED` from `ovt_container_demux_check`) is tested at the C API and the CLI half (`CLI-0012` naming the format) once `--raw-format` reaches `ovt probe` — WI-1.232b (#894)

## 1.0.0-rc72 — 2026-12-03

MINOR-level: the accepted answer of `spec-question` issue #674 (found while adding the C entry points of #673 point 1). One additive FlatBuffers table in `ovt_model.fbs`; no field renumbering, no plugin ABI or CLI grammar change. Two new public C headers under `core/include/ovt/` (`validate.h`, `syntax.h`), reviewed on the implementing PR under the Fable reviewer's approval.

- 6 §6.1.1, §6.3 — `table DiagnosticList { diagnostics:[Diagnostic]; }` appended to the CLI/API report tables, a secondary root table with identifier `"OVTD"`, the out-buffer of `ovt_validate_*`, `ovt_container_validate` and `ovt_BdResult.diagnostics` (not size-prefixed across the C ABI) — WI-0.086, WI-1.509 (#674)
- 12 §12.3.8 `ovt/validate.h` comment — names the `DiagnosticList` table, its identifier and the no-size-prefix rule for the out-buffer; the Diagnostic form, the status semantics and the `ovt_fb_to_json` / `ovt_json_to_fb` lookup and status codes are pass 21's wording (rc41) — WI-0.086, WI-1.509 (#674)
- 12 §12.3.3 `API-0003` row — raised by `ovt_json_to_fb` / `ovt_fb_to_json` when the §6.8.1 helpers reject the input (`std::invalid_argument`, no parser code); no longer "nothing raises it yet" — WI-1.509 (#674)

## 1.0.0-rc70 — 2026-12-03

MINOR-level (FlatBuffers schema, additive): WI-1.235 (part b) folds in the accepted answer of `spec-question` #763. One additive table in `ovt_container.fbs`; no field renumbering, no public C header, plugin ABI or CLI grammar change (the signature of `ovt_container_list_diagnostics` is unchanged, it stops returning `OVT_E_UNSUPPORTED`).

- 6 §6.1.1, §6.4 — `table DiagnosticRegistry { family:string; entries:[Diagnostic]; }` before `ContainerRoot`: the `CNT-*` registry of chapter 08 §8.5, one `Diagnostic` per `diag_codes.inc` row in file order (message template as `message`, spec reference as `spec_ref`, `span` unset), finished without a file identifier and not size-prefixed across the C ABI; the §6.4 table list gains the name — WI-1.235 (part b) (#763)
- 8 WI-1.200 Interface, WI-1.235 AT2 — `ovt_container_list_diagnostics` returns that table; AT2 restated as "every code of `diag_codes.inc` exactly once, in file order, with severity, message template and spec reference, count equal to the registry size" (the earlier "≥ 150 codes" figure assumed the complete §8.5 table; completeness is WI-1.234 AT1, checked when the last container work item has merged) — WI-1.235 (part b) (#763)
- 12 §12.2.2 cross-reference, 16 §16.3.8 `ovt probe` row — `--list-diagnostics` is that C function; the row's "test 3" wording follows AT2 — WI-1.235 (part b) (#763)
PATCH-level: spec-amendment pass 48 records the owner's 2026-12-03 decisions on five held `spec-question` issues (acceptance-test and process clarifications) and fixes a stale count in chapter 16. No requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 08 WI-1.210 AT2 — split into two checks: (a) `sgpd(rap )`/`sbgp` of the real HEVC corpus files `mpegff_alst_hvc1` and `mpegff_subs_slice_hvc1` against the MP4Box `-diso` values, recorded on the Mac Mini; (b) `roll` on a synthetic `sgpd` v1 with `default_length`, since no public HEVC file carries `sgpd(roll)` and MP4Box prints no `sgpd` entry fields for it; a real-file `roll` check follows as its own WI once a corpus file carries one. PR #879 drops its `SPEC-ASSUMPTION(#878)` marker — WI-1.210 (#878)
- 08 WI-1.211 AT1, WI-4.214c Produces and Interface — no mp4box.js golden exists for `cta_cmaf_video_cmfv`; AT1 uses the self-consistency check (first sample starts where the `mdat` payload does) until WI-4.214c records `tests/golden/isobmff/cta_cmaf_video_cmfv.mp4boxjs.json`, which then replaces it — WI-1.211, WI-4.214c (#925)
- 16 §16.2 PR-size row — vendored third-party sources copied unmodified from a pinned upstream commit (`third_party/VERSIONS.md` row, README with the commit) are excluded from the 1 500-line cap like generated code; reviewers diff them against upstream; first case `third_party/lodepng/` (zlib) — chapter 16 (#638)
- 14 §14.4.1 Tolerance, 07 §7.3.5 row 8 — `trace_headers` handles the H.265 extensions §7.3.5 keeps opaque: CBS one-bit `extension_data` elements are expanded from OVT's opaque span and matched exactly; elements CBS parses by name inside the span (`pps_multilayer_extension()`, `pps_3d_extension()`, `sps_3d_extension()`, multilayer SPS) are compared for coverage only, the opaque node with `SYN-H265-0004` lining up with the golden; unblocks the `mpegff_hvc1_only` and `mpegff_hevc_dual_track` goldens, #665 and WI-1.126c — chapter 14 (#663)
- 08 §8.2.10 `BoxRegistryRow.description`, step 1 — MP4RA box descriptions are not copied into the registry; the box tree links an MP4RA-registered fourcc to its mp4ra.org entry and MP4RA-only rows keep the MP4RA short name as `spec_ref` — chapter 8 (#574)
- 16 §16.4 preamble — "380 rows" replaced by a pointer to the per-phase count line below it, which `tools/check_wi_refs.py --table` prints (Fable reviewer nit on PR #967) — chapter 16

## 1.0.0-rc68 — 2026-12-02

PATCH-level: spec-amendment pass 47 folds the accepted answers of two `spec-question` issues raised by the WI-4.214 part a and part b implementations, ruled by the spec thread on the owner's behalf. Acceptance-test clarifications and a §16.2.6 split; no requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 08 WI-4.214 AT3, WI-4.214b step 7 — the `ilst` item wrappers (each "a container of `data`" per the §8.3 iTunes row, named by the `ilst/*` wildcard decoder) and the 4-zero-byte `mp4a` placeholder inside `wave` leave both counts of the hand-decoder figure; a sample entry without `fields` stays counted as undecoded (a decoder gap, which is what AT3 measures) and the Mini record lists every leftover by fourcc and context; threshold and part a's 99.33 % unchanged — WI-4.214 (#964)
- 08 WI-4.214b Produces, step 4, AT1, AT2, notes; new WI-4.214c block; `text` sample-entry row note; 14 §14.3.3 recipe 80, derived-fixture row, §14.3.5 alias rows; 16 §16.4 row — the MP4Box/mp4ff goldens of the phase-4 decoders move to WI-4.214c (S, M4.2, depends on parts a and b, `[needs-oracle:MP4Box]`; scheduled once MP4Box is on the Mac Mini), so WI-4.214 is Done on parts a and b and the DoD golden rule applies through 4.214c (split, not a narrowing); `syn_3gp_asset` (3GPP asset boxes) and `syn_mov_text_chapters` (a `text` chapter track) are recipe 80, cited by WI-4.214b AT1 and AT2; FFmpeg writes the 3GPP `tx3g` layout under the QuickTime `text` fourcc, so `CNT-1007` Info is expected for that producer — WI-4.214b, WI-4.214c (#966)

## 1.0.0-rc67 — 2026-12-01

PATCH-level: spec-amendment pass 46 folds the accepted answers of five `spec-question` issues raised by the WI-4.214, WI-2.490, WI-1.131 and WI-2.523 implementations, ruled by the spec thread and the Fable reviewer on the owner's behalf. Clarifications of acceptance-test metrics and file paths; no requirement text, schema, public header signature, plugin ABI or CLI grammar change.

- 08 WI-4.214 AT3, WI-4.214b AT3 — the 99 % hand-decoder figure is counted over walked boxes of registry kind `Leaf` or `ContainerWithPrefix`; `Container` and `Opaque` boxes have no fields to decode and the zero-type `wave` terminator is a structural marker, so they leave both counts, while an unknown fourcc still counts as undecoded; the rc66 wording made the target unreachable (Mini interim 74.7 % of 6650 nodes); same threshold — WI-4.214 (#954)
- 11 WI-2.490 Produces, AT2 — "Open-as track list" was undefined (the §11.8 Open-as dialog has no track list); AT2 now checks `StreamSession::tracks()` (index, label, `video`, `eligible`, `chosen`), which the §11.3.7 Tracks tab reads when it lands; no dialog added — WI-2.490 (#955)
- 07 WI-1.131 Produces, steps 1, 3 and 4, AT1; WI-1.126c notes; 08 §8.1.1 rule 4, WI-1.233 Produces and step 3 — sample-entry parameter sets are fed once before the first sample and only when it carries none (never per IDR, never for `avc3`/`hev1`), AT1 counts them; Role B streams use the libavformat stream index, packet ordinals and exact spans within 64 bytes of `AVPacket::pos`, else `CNT-0001` counts the unlocated packets; `ebml` gets the empty-tree stub reader so Matroska opens before WI-4.202; `CNT-0001` is emitted by container-backed streams only; `unit_source_policy` lives in `core/src/container/unit_source.{h,cpp}` (WI-1.131 adds, WI-1.233 reuses); `StreamIndexBuilder::add_source_diagnostic` in the D22 helper header — WI-1.131, WI-1.233, WI-1.126c (#953)
- 12 WI-2.523 Produces — `core/src/analysis/c_api.cpp` was a stale name; the `ovt_analysis_range` entry point extends `core/src/api/analysis_api.cpp` per §12.3.1 rule 8, with the range/eviction tests and the mock plugin knob — WI-2.523 (#935, Fable reviewer ruling)
- 08 §8.3 `ccst` row, WI-4.214 AT2, WI-4.214b Produces, steps and new AT4; 14 §14.3.3 recipe 79, derived-fixture row, §14.3.5 alias row — no corpus file carries `sv3d`, so part a tests AT2 on hand-built `st3d`/`sv3d` trees and part b adds `syn_mp4_sv3d_equi` through a deterministic `tools/inject_sv3d.py` (no new dependency) with a Mini record (split of the line between the parts, not a narrowing); the `ccst` placeholder "23008-12 §6.5.x" becomes ISO/IEC 23008-12:2022 §7.2.3 "Coding Constraints box" (publisher's table of contents) — WI-4.214, WI-4.214b (#959)

## 1.0.0-rc66 — 2026-12-01

PATCH-level: spec-amendment pass 45 closes two ownership gaps the coordinator raised on 2026-12-01, ruled by the spec thread on the owner's behalf, folds in the accepted answer of `spec-question` issue #936 from WI-1.215, and records the coordinator-ruled WI-4.214 and WI-2.485 splits (with the #945 ruling). No requirement text changes; no schema, public header signature, plugin ABI or CLI grammar change.

- 07 new WI-1.131 block after WI-1.130, WI-1.121 Produces, WI-1.126c Depends; 12 §12.3.8 `ovt_stream_open` comment; 16 §16.4 rows (new WI-1.131; WI-1.126c gains the dependency); 04 FR-CNT-007 and FR-GEN-005 rows — no WI owned the sample-to-unit mapping behind `ovt_stream_open` for container files (`resolve()` returns `OVT_E_UNSUPPORTED`, `ovt syntax <container>` exits `CLI-0009`). WI-1.131 (M, phase 1, M1.3) adds a `UnitSource` over Role A's `SampleTable`/`FragmentTimeline` for ISOBMFF and the Role B packet path for Matroska and the rest, chosen by `unit_source_policy`, with `Unit.sample_index`, `CNT-0001`, `track_index` selection, tests and a fuzz target; unblocks WI-1.126c and WI-2.490 — (#942)
- 11 new WI-2.490 block after WI-2.489, WI-1.454 step 1, WI-2.480 notes; 16 §16.4 row; 04 FR-GUI-027 and FR-GEN-005 rows — no WI owned the app file-open chain after `Project::fileOpened(id)`. WI-2.490 (M, phase 2, M2.1) owns container open → track choice (FR-GEN-005) → index job through `JobsModel` → `indexReady` to the models → `ovt_Analysis` session and `AnalysisHost::attach()`, with reverse teardown on close, and drops `SPEC-ASSUMPTION(#243)` from `app/src/project.h`; WI-1.454 stays Done as written — (#941)
- 08 WI-1.215 AT1 — notes that recipe 70 sets `-metadata track=3/12` (edited with the fixture regeneration in PR #943, so `syn_m4a_itunes` carries a `trkn` item derived `3/12`; data fact) and that until the regenerated file is in the manifest the `trkn` half of AT1 holds on a hand-built `ilst` and on the corpus file whenever it carries a `trkn` — WI-1.215 (#936)
- 08 WI-4.214 Split line, AT3, notes; new WI-4.214b block; WI-1.210 Goal and steps; 16 §16.4 rows — part a (PR #947) delivers `dfLa`, `dac3/dec3`, `chnl`, `ccst`, `st3d/sv3d/proj`, `padb`/`stdp`/`stsh`, `grpl`, `ipro`, `xml /bxml` and the `trgr` descent; part b the 3GPP asset boxes, the QuickTime `text`/`tcmi`/`load`/`clip`/`matt`/`glbl` boxes and the Sony/Canon uuids; AT3's "box-coverage report (WI-1.224)" never existed, so the count is taken from `ovt probe --format json` over the Mini corpus and recorded as a manual record in `docs/acceptance/wi/WI-4.214.md`, same ≥ 99 % threshold, held by both parts; `padb`, `stdp` and `stsh` (phase-4 rows) belong to WI-4.214 part a, not WI-1.210, whose PR #879 drops its copies — WI-4.214, WI-1.210 (#945, coordinator ruling)
- 11 WI-2.485 Split line, AT2, notes; new WI-2.485b block; 16 §16.4 rows; 04 FR-GUI-031 row — part a (PR #948) delivers the aggregator, the Frame/Selection/Range scopes, the table and the CSV export; part b the Qt Graphs 2D charts behind `OVT_STUDIO_GRAPHS`; both test on in-memory `FrameAnalysis` buffers until WI-2.490 exists; AT2's chart half is part b's (split, not a narrowing) — WI-2.485 (PR #948, coordinator ruling)

## 1.0.0-rc65 — 2026-12-01

PATCH-level: spec-amendment pass 44 folds in the Fable reviewer's rulings on `spec-question` issue #930 items 2 to 5 from WI-4.213 (item 1 went in with pass 43). No requirement text changes; no schema, public header signature, plugin ABI or CLI grammar change (the `ovt_container_item_bytes` doc comment in `core/include/ovt/container.h` is WI-4.213's to update, covered by the ruling).

- 08 §8.4.5 MIAF brand row — the MIAF rows run when `ftyp` carries `miaf`, `MA1A`, `MA1B` or `avif`; an image item is a coded image (`hvc1`, `hev1`, `avc1`, `av01`, `vvc1`, `jpeg`, `j2k1`) or a derived image (`grid`, `iovl`, `iden`, `tmap`); findings sit on the `meta` box with the item id, at most 32 per code per file; `CNT-8014` exempts `dimg` tiles and auxiliary images (`auxl`/`auxC`) — WI-4.213 (#930 items 3 and 4)
- 08 WI-4.213 Interface — `ItemInfo.width/height` come from `ispe`, else from the `grid`/`iovl` payload's `output_width/height`; `iden` and coded items without `ispe` stay 0; the matching `ovt_container.fbs` and chapter 06 comment ("0 otherwise") waits for the next schema PR with the owner's OK — WI-4.213 (#930 item 2)
- 12 §12.3.7 `ovt_container_item_bytes` — statuses: `OVT_E_INVALID_ARG` (NULL arg, unknown item id), `OVT_E_UNSUPPORTED` (construction method 2, non-self-contained data reference, over 1 GiB), `OVT_E_CORRUPT` with last-error `CNT-8003` (extent outside the file or `idat`; the proposal's `OVT_E_UNSUPPORTED` for that case corrected), `OVT_E_IO` (read error inside a valid extent); a zero-length item is `OVT_OK` with an empty buffer — WI-4.213 (#930 item 5)

## 1.0.0-rc64 — 2026-12-01

PATCH-level: the answer of `spec-question` issue #936 from the WI-1.215 thread. No requirement text changes.

- 14 §14.2 recipe 70 — the `ffmpeg` command for `syn_m4a_itunes` adds `-metadata track=3/12`, so the file carries a `trkn` item and WI-1.215 AT1 can read "3/12" from the corpus file (the manifest `sha256` and `size_bytes` change with it) — WI-1.215 (#936)

## 1.0.0-rc63 — 2026-12-01

PATCH-level: spec-amendment pass 43 folds in the WI-A.453 split ruled by the coordinator on 2026-12-01 after the PR #931 review, the Reviewer C-accepted answers of `spec-question` issues #929 (WI-A.453) and #932 (WI-2.480), the spec-thread rulings on #927 (WI-2.153) and #930 item 1 (WI-4.213), and the Fable reviewer's editorial nit on PR #923. No requirement text changes; no schema, public header signature, plugin ABI or CLI grammar change.

- 11 WI-A.453 Split line, AT3, notes; new WI-A.453b block; 16 §16.4 rows; 04 FR-AND-011 mapping row — part a (PR #931) delivers `TouchHandlers.qml`, the Picture panel gestures and context menu and the Picture half of AT3; part b creates `app/tests/a11y/test_a11y.cpp` with the every-panel 48 dp scan and the remaining panels' touch gestures. AT3 belongs to both parts; WI-A.453 is Done only when every panel passes (split, not a narrowing) — WI-A.453 (#931 review, coordinator ruling)
- 11 §11.4.4 right-click row, §11.5.3 touch bullet, WI-A.453 notes — until the Picture panel can hit-test blocks (WI-2.436 overlays), right-click and two-finger tap open the context menu with "Details" disabled and long-press (600 ms) pins/unpins the pixel probe; afterwards long-press over a block opens the menu with "Details" enabled and long-press over empty area keeps pinning — WI-A.453 (#929)
- 11 WI-2.480 Interface — `FrameAnalysisStore.request(FrameId)` takes the frame only; the store is bound to its stream through its `FrameAnalyzer` at construction and WI-2.489 constructs one store per stream — WI-2.480 (#932)
- 07 WI-2.153 Overlap, 16 §16.4 row; 14 §14.6.2 ownership paragraph, WI-2.581/2.582/2.583/4.596 Goals — WI-2.153 delivers the parameterised cross-plugin driver and `test_xplugin_index_consistency`, the one row without an oracle; the five oracle rows are registered by the golden-suite WI that brings the oracle (aom → WI-2.581, de265 vs `hm_cu_dump` → WI-2.582 and vs `ovt-plugin-hm` → WI-4.596, ffmpeg vs JM → WI-2.583 and WI-4.595, `recon_equal` per plugin → WI-2.581/2.582/2.583, YUView → WI-2.584); no row is dropped — WI-2.153 (#927)
- 12 §12.3.7 `ovt_container_items` — the buffer is a `ContainerRoot` (identifier `OVTC`) carrying only `items:[ItemInfo]`, since no `ItemInfoList` table exists; `items` is empty for an ISOBMFF file without HEIF items and `OVT_E_UNSUPPORTED` for other formats; no schema change (the matching doc comment in `core/include/ovt/container.h` is WI-4.213's) — WI-4.213 (#930 item 1; items 2 to 5 stay open)
- 07 WI-1.126 Split line, WI-1.126c Goal — the container-carried set is 16 streams (88 `trace_headers` goldens minus 59 `jvt_*`/`jctvc_*`, 11 Annex B `syn_*` and the 2 `gop60_1080p` streams), and the Split line names the two `gop60_1080p` streams, not "pairs" — Fable reviewer on PR #923 (#921)

## 1.0.0-rc62 — 2026-11-30

PATCH-level: spec-amendment pass 42 folds in the coordinator-ruled answer of `spec-question` issue #921 from the WI-1.126 thread. No requirement text changes.

- 07 WI-1.126 Split line, WI-1.126b block, new WI-1.126c and WI-1.126d blocks; 16 §16.4 rows — neither dependency of the former WI-1.126b exists on main (`ovt syntax <container>` exits with `CLI-0009`; no AV1 `trace_headers` goldens), so the follow-up splits: b registers the 11 generated Annex B `syn_*` streams (no mapping needed, depends on part a only); c the 17 container-carried H.264/HEVC streams plus `syn_h264_gop60_1080p`/`syn_h265_gop60_1080p` (which file the oracle traced is recorded first), depending on container-to-unit mapping in `ovt syntax` and WI-1.572, with no Python demuxer in `tools/trace_diff.py`; d the AV1 streams, depending on the `gen_av1.py` oracle run (WI-1.572 part c). WI-1.126 is Done only when b, c and d are (split, not a narrowing) — WI-1.126 (#921)

## 1.0.0-rc61 — 2026-11-29

PATCH-level: spec-amendment pass 41 folds in the coordinator-ruled answers of `spec-question` issues #904, #905 and #911 from WI-1.214 and #916 from WI-1.467, and the §7.5.3 wording that PR #887 (WI-2.151 part b) made current. No requirement text changes.

- 08 §8.2.3, §8.5 `CNT-0004` row, WI-1.214 notes — a top-level `meta` with a `pitm` child is the content of a HEIF/AVIF still image, so no `CNT-0004` (Error, no `moov`/`moof`) is raised for it; files with neither a movie, a fragment nor a primary item keep the Error — WI-1.214 (#911)
- 08 WI-1.214 AT1 and notes; 14 §14.3 corpus row `heif_heic_grid` — the corpus id maps to Nokia `C007.heic` (`grid` item `1009` over four `hvc1` tiles); the manifest's `C001.heic` has one `hvc1` item and no `grid`/`dimg`, so AT1 could not pass on it (oracle file substitution, same source and licence) — WI-1.214 (#904)
- 08 WI-1.214 AT3 — WI-1.214 asserts the `meta` half (QuickTime `meta` detection, `CNT-1006`, `hdlr(mdta)`/`keys`/`ilst` walked as children) on a synthetic `meta` plus a corpus check when an iPhone `.mov` entry exists; the renaming of `ilst` children by key string is delivered and tested by WI-1.215 step 5 / AT1 — WI-1.214 (#905)
- 11 WI-1.467 AT2 — the popup shows `H.264 7.3.2.1.1`, the SPS syntax clause the parser sets as scope `spec_ref` (FR-SYN-007), not the semantics clause 7.4.2.1.1 — WI-1.467 (#916)
- 07 §7.5.3 A6 — `RefSlot.frame` is filled from the host's DPB model for all three codecs: AV1 from `frames[T−1].dpb_after[slot]` (WI-2.151), H.264/H.265 `L0[i]`/`L1[i]` from the index's `RefPicList0/1` of frame T (WI-2.151 part b, PR #887); the "waits for WI-1.121" wording is gone — Fable reviewer FYI (#253)
- `CHANGELOG.md` rc60 lead sentence punctuation — Fable reviewer on PR #915

## 1.0.0-rc60 — 2026-11-29

PATCH-level: spec-amendment pass 40 folds in the accepted answers of `spec-question` issues #899 from WI-2.152 (cache integration for `FrameAnalysis` and planes), #908 from WI-1.126 (PR #909, `trace_headers` golden tests) and #898 from WI-1.216 (PR #910, `uuid` and QuickTime hand decoders). No requirement text changes.

- 07 §7.5.5 `CacheKey`, `CacheHit`, `FrameCache::lookup_plane`, A1/A6 rows; 06 §6.6.3 planes row — `CacheKey` gains `ovt::fb::Codec codec` (the stream's codec, passed to `Cache::open_entry()` for I4; not part of the lookup identity; C++ helper header `frame_cache.hpp`, D22); `lookup_plane()` returns a non-owning view into the in-memory plane LRU valid until the next `lookup_plane()`/`store()` on that `FrameCache`; `CacheHit.stage_mask` on a disk hit is the set of stages whose every `PlaneRef` has a plane file (the stored mask is not persisted); "cache planes" is a compile-time default (on for desktop, off on Android) until the chapter 11 setting and a CLI flag exist, with no internal-drive check — WI-2.152 (#899)
- 07 WI-1.126 block (Split line, Produces, steps 2 and 5, AT3 note), new `### WI-1.126b` block; 14 §14.4.1 Tolerance row; 16 §16.4 rows — at trace level a CBS byte-per-element array is collapsed to one element (first byte's `bit_offset`, `bit_length = 8 × count`) and compared on (unit, base name, `bit_offset`, `bit_length`), its values staying with the §14.4.1 value-level test; step 5 cites §14.4.1 Tolerance instead of restating "exact on `name`"; the name-table unit test checks chapter 7 and Appendix C together with `0..5` and `l0`/`l1` expanded; WI-1.126 split per §16.2.6 into part a (PR #909, 59 Annex B goldens) and WI-1.126b (container-carried and AV1 streams after WI-1.572's mapping and `gen_av1.py` goldens), AT3 owned by both — WI-1.126 (#908, Fable reviewer; not a narrowing)
- 08 §8.2 step 10, §8.3.9 dispatch text, `tfxd`/`tfrf` and XMP rows, WI-1.216 AT2 — an unknown usertype under `uuid` is a described box ("unknown uuid") and raises no `CNT-1001`; `tfxd`/`tfrf` times use the track timescale when the `moov` precedes the fragment, else 10 MHz with the derived text saying the fallback is assumed; Google Motion Photo `MicroVideoOffset` counts bytes back from the end of the file, so the derived text is the XMP value verbatim plus `video starts at file offset <file_size − n>`, and AT2 verifies `file_size − n` against the fixture's layout (AT premise corrected, not narrowed) — WI-1.216 (#898)
- 00 front matter — rc59 history row punctuation — Fable reviewer on PR #907

## 1.0.0-rc59 — 2026-11-29

PATCH-level: spec-amendment pass 39 folds in editorial fixes raised on the pass-38 review (PR #891) retires two diagnostic codes whose last emitter was removed by WI-4.111b (PR #883), and folds in the accepted answers of `spec-question` issues #901 and #902 from WI-4.110 (PR #906). No requirement text changes.

- 11 WI-1.467 Produces — `action.help.spec_ref` is an action id following the §11.4.3 pattern with no default key (context-menu only), not a row of the §11.4.3 key table — Fable reviewer on PR #891
- 07 §7.9.3 rows `SYN-H264-0070`, `SYN-H264-0071`; §7.3.4 row 22; WI-1.109 steps and notes; WI-4.111b Interface — both Info codes are marked retired (numbers reserved, never reused): WI-4.111 (part a) and WI-4.111b parse the NAL 20/21 enhancement-layer slice headers and `seq_parameter_set_3davc_extension()`, so nothing raises them since PR #883; `corrupt_conditions.json` keeps its `not_in_table` reasons — WI-4.111b (Fable reviewer, 2026-11-29)
- 06 §6.2.4 item 2; 07 WI-4.110 step 3 and notes — MBAFF field MB pairs: grid cells are assigned by frame row (the table row of each MB owns its 16 cells, the interleave recoverable from `pair_parity`); `MotionVector.rect` of a field-MB partition stays within the cells its MB owns and is not stretched ×2, so V-015 holds; the WI note's "interleaved" wording is replaced — WI-4.110 (#901)
- 06 §6.2.4; 07 §7.6.3 mapping limits, WI-4.110 notes — `AvcMb.mb_field_decoding_flag` is 0/1 only in MBAFF frames and 255 in field pictures, PAFF frame pictures and progressive frames (the #395 interim ends); both fields of a complementary field pair carry the same `refs[]` slot table (n over both fields, `usage_cells` per field); the second field is paired by the §7.3.9 rule — WI-4.110 (#902)

## 1.0.0-rc58 — 2026-11-29

PATCH-level: spec-amendment pass 38 folds in the accepted answer of `spec-question` issue #886 from WI-1.457 part b (PR #867). No requirement text changes.

- 11 §11.3.4 Spec column, §11.3.9 *Explain* entry, §11.3.16 Interactions, WI-1.453 and WI-1.457 notes, new `### WI-1.467` block; 16 §16.4 row `WI-1.467` and milestone M1.4; 04 FR-GUI-026 mapping row — the "spec reference help" opened by the Syntax Spec column click, *Go to spec ref* and the Diagnostics spec-reference click is a small reusable popup (the Selection Info *Explain* entry of §11.3.9 calls it from WI-2.482, only when the ext-table row carries a `spec_ref`) (reference text, Copy, Open link to the standard's landing page where known, the URL table being code data in `app/src/spec_ref.cpp`; never the standards' text) built by the new milestone-1 work item WI-1.467 (S, after WI-1.466); WI-1.453 and WI-1.457 show `spec_ref` as text — WI-1.457 part b (#886)

## 1.0.0-rc57 — 2026-11-29

PATCH-level: spec-amendment pass 37 (seven accepted `spec-question` answers, raised by WI-1.212, WI-1.210, WI-4.111b and WI-1.238, Reviewer C's rulings on PR #867, and one coordinator ruling: a follow-up work item). Adds one public C function to the chapter 12 §12.3.7 / backbone §0.6.1 listing (`ovt_container_demux_check`, reviewed by the Fable reviewer under the 2026-11-09 ruling); no FlatBuffers schema, plugin ABI or CLI grammar change.

- 00 §0.6.1, 12 §12.3.7, 12 §12.2.2 `--demux-check` row, 08 FR table and WI-1.232 Produces, new `### WI-1.232b` block, 16 §16.4 row `WI-1.232b`, 04 FR-CNT-103 mapping row — `ovt probe --demux-check` still answers `CLI-0012` because no WI owned the C entry point for the WI-1.232 core function; WI-1.232b adds `ovt_status ovt_container_demux_check(ovt_Container*, ovt_Buffer* out /* DiagnosticList */)` and wires `probe` to it (depends on WI-1.232 and WI-1.503, S, M1.3, FR-CNT-103) — coordinator ruling
- 08 §8.2.10 inputs table and merge step 3, WI-1.212 notes — `sidx` (v0/v1), `ssix` (v0) and `emsg` (v0/v1) are MP4RA-only in the registry inputs and were generated as plain boxes; `ovt_extra_boxes.json` now also carries FullBox corrections (`is_fullbox`, `versions`, `flags`) for such boxes, so the walker reads `version`/`flags` and `CNT-1003`/`CNT-1004` apply — WI-1.212 (#869)
- 08 §8.3.4 `subs` row, WI-1.210 step 3 and notes — `codec_specific_parameters` is shown as a raw `u32` with no derived text, since its layout is defined only in the non-public ISO/IEC 14496-15; `flags.derived` names NAL units (AVC/HEVC/VVC) or OBUs (AV1) for `flags == 0` — WI-1.210 (#876)
- 08 §8.3.4 `saio` row, WI-1.210 notes — in `traf` the decoder's derived text is `absolute <n> (base: moof start)`, approximate for fragments that set `base_data_offset`; raw offsets unchanged; exact resolution stays with the `FragmentTimeline` builder (`saio_resolved`, §8.4.3 step 7) — WI-1.210 (#877)
- 08 WI-1.210 AT1 and notes; §8.3.4 `sbgp` row; §8.5 `CNT-2022` — no golden carries `sgpd` entry fields, so AT1 checks the `seig` KIDs, pattern and constant IV against the recipe 68 crypt XML inputs (a data fact; an mp4ff golden becomes optional once the normaliser maps `sgpd`); AT2 (`roll`/`rap `) stays as written, its oracle question is held for the owner because no corpus file carries those groups; `CNT-2022` is raised only when the `sbgp` total exceeds the sample count, since 14496-12 §8.9.2 allows fewer (Reviewer C) — WI-1.210 (#878)
- 07 WI-4.111b notes — two H.264 (08/2021) tables are read as corrected: J.7.3.3.4's weighted-prediction block closes after `pred_weight_table()` (the `else` belongs to the slice-header-prediction `if`, every slice carries `slice_qp_delta`), and `3dv_acquisition_element()` takes a `deltaFlag` second argument that its declaration lost — WI-4.111b (#873)
- 07 §7.3.9 layer pictures, WI-4.111b Interface and notes — NAL 21 slices are layer slices (layer = `view_idx` / VOIdx of `view_id`; layer 0 joins the base picture); texture and depth view components of one view form one layer picture, rules 1–9 compare only slices with the same `DepthFlag`; predicted slice headers (`pre_slice_header_src` 1..3) are never compared and take their Table J-1 picture fields from the Table J-2 source slice; `pre_*_src` recorded in `SliceHeader::avc_3d_ext` — WI-4.111b (#874)
- 08 §8.9.4 table and MUST sentence, WI-1.238 Produces and notes — the always-built `fuzz_isobmff_box_decoders` target (selector byte → one hand decoder) meets FR-CNT-106 for the hand decoders; the generated per-decoder `fuzz_box_<name>` targets (lower-cased fourcc, `_<parent>` suffix for duplicates) are built only with `OVT_FUZZ_PER_BOX=ON` (default OFF; 79 × 2 sanitizer executables ≈ 27 GB); seed corpora live under `core/tests/fuzz/corpus/<target>/`, not `seeds/`; `OVT_ENABLE_FUZZ=1` is a compile definition of `ovt_core_objects` — WI-1.238 (#880)
- 00 D2, 12 §12.3.1 rule 8, 12 §12.3.3 — new diagnostic family `API` for the codes the thread-local last error carries when an exception is converted at the C boundary; registry rows `API-0001` (other exception → `OVT_E_INTERNAL`), `API-0002` (`std::bad_alloc` → `OVT_E_NOMEM`), `API-0003` (reserved, corrupt input without parser code → `OVT_E_CORRUPT`), `API-0004` (typed library error carrying its own `ovt_status`); `ovt::ParseError` keeps its parser code and bit span — WI-1.511 (#881)
- 12 §12.3.1 rule 8, 12 §12.3.3, 12 WI-1.511 block, 14 §14.8.2, 16 §16.4 — `OVT_NOEXCEPT` (`noexcept` under `__cplusplus`, empty in C) on every `OVT_API` declaration; rule 8 is enforced by the lint `tools/check_c_api.py --sources` (every `OVT_API` definition under `core/src/` is `noexcept` and either trivial or routed through `ovt::api::guarded()`), not by the undefined clang-tidy check `ovt-c-api-noexcept`; WI-1.511 split into part a (export lists, symbol checker, last-error mechanism, `api_example.c`, `test_c_api_abi.cpp`) and new WI-1.511b (macro, guard sweep after PR #691, lint) with its §16.4 row — WI-1.511 (#882)
- 11 §11.3.4 Interactions, WI-1.459 Interface and notes — the Syntax filter swaps its keep flags in with one `invalidateFilter()` on the same proxy instead of a new proxy model; the *Search all units* button is added by WI-1.459 together with its job (WI-1.457 part b ships without it); WI-1.459 moves `cli/src/syntax_filter.{h,cpp}` to a place `app/` can link and switches the panel's own comparison parser to it — Reviewer C on PR #867 (WI-1.457 part b)

## 1.0.0-rc56 — 2026-11-29

PATCH-level: spec-amendment pass 36 (one accepted `spec-question` answer with three items, raised by WI-1.232, and one wording follow-up). Internal C++ demuxer interface only (`core/src/demux`); no public header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 08 §8.7.1 `Demuxer`, §8.7.5, WI-1.232 Interface and notes — `seek_to_sample(stream, i)` leaves the sync sample at or before `i` as the next packet and discards nothing; the caller reads forward to `i` (a decoder must start at that random access point) — WI-1.232 (#870 item 1)
- 08 §8.7.1 `Demuxer`, §8.7.3 steps 1–2, §8.7.5 — a `ContainerTree` carries no `SampleTable`, so the mapping source is a per-stream `SampleMap{offset[], dts[], timescale}` installed with `set_sample_map()`, built by `sample_map_from(SampleTable)` or by the caller from `StreamIndex` offsets for an elementary stream (no `dts`); `open()`'s `tree` stays a format/matching hint — WI-1.232 (#870 item 2)
- 08 §8.1.4, §8.7.1, WI-1.232 AT1 and notes — `match_tracks(std::vector<std::unique_ptr<TrackInfoT>>&, const Demuxer&)` is the one signature; AT1 names the §8.1.4 step 4 byte comparison for `avcC`/`hvcC`/`av1C` only; the `esds` DecoderSpecificInfo and `vpcC` derived-field comparisons are deferred (first audio-decoding WI, first VP9 WI); `CNT-0901..0904` added to `diag_codes.inc` — WI-1.232 (#870 items 3–4)
- 07 §7.4.8 Inputs — the layered-streams rule names H.265 (`nuh_layer_id > 0`, base-layer `TargetOlsIdx`) beside H.264 Annex C — review nit on PR #866

## 1.0.0-rc55 — 2026-11-29

PATCH-level: spec-amendment pass 35 (one accepted `spec-question` answer, raised by WI-4.112 part b, and one citation fix). No new code, no public header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 07 §7.4.8 Inputs, WI-4.112 notes — the HRD trace models the base layer only (H.264 Annex C): a frame whose VCL units are only NAL 20/21 is left out of the trace without a diagnostic; NAL 14/20/21 inside a base-layer access unit count towards `b(n)`; the SVC/MVC operating-point HRDs of Annex G/H are out of scope — WI-4.112 (#864)
- 07 §7.3.4 rows 1 and 22, §7.9.7 `SYN-H264-0071` — the 3D-AVC clauses (`nal_unit_header_3davc_extension()`, `seq_parameter_set_3davc_extension()`) are cited as Annex J of H.264 (08/2021); Annex I is MVCD — review nit on PR #863

## 1.0.0-rc54 — 2026-11-29

PATCH-level: spec-amendment pass 34 (five accepted `spec-question` answers, raised by WI-4.111 part a, WI-4.112 and WI-1.457, plus one #849 wording follow-up for WI-A.400). WI-1.459 grows from S to M and takes FR-SYN-015's cross-unit half (§16.2.5). One new diagnostic code (`ANA-0012`) and one new §16.4 row (`WI-4.111b`); no public header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 07 WI-4.111 Produces, step 4, AT1 — AT1 runs on `jvt_MVCNV_1` (`MVCDS1` is not in the corpus) with GStreamer `gst_h264_parser_parse_slice_hdr()` as the NAL 20 oracle, recorded once as `tests/golden/h264/jvt_MVCNV_1.gst-slices.txt.gz` (FFmpeg `trace_headers` does not decompose NAL 14/15/20) — WI-4.111 (#851)
- 07 §7.9.7 `ANA-0012`, §7.3.9 H.264 layer pictures, §7.3.4 rows 1 and 24, WI-4.111 step 3 — `ANA-0012` Info for an analysis target with `layer_id > 0` (`OVT_E_UNSUPPORTED`, never pushed to the plugin); SVC `dependency_id > 0` and MVC VOIdx > 0 slices start layer pictures compared within their own layer (`quality_id > 0` never compared, `dependency_id == 0` joins the base picture) with `shown = false`, their own POC chain and no base DPB run; a prefix NAL has `layer_id 0` and gives the following base slice its `temporal_id`; an unlisted `view_id` is kept; `disable_deblocking_filter_idc` is 0..6 in `slice_header_in_scalable_extension()` — WI-4.111 (#852)
- 07 WI-4.111 steps 1a/1b, notes, new `### WI-4.111b` block; 16 §16.4 row `WI-4.111b`; §7.9.7 `SYN-H264-0070`/`0071` rows — WI-4.111 is split per §16.2.6: part a SVC/MVC (AT1, AT2), part b 3D-AVC (`seq_parameter_set_3davc_extension()`, `slice_header_in_3davc_extension()`, J.7.3 of H.264 (08/2021)) with new AT3, a synthetic-writer round trip, since no stream or oracle exists — WI-4.111 (#853)
- 07 §7.4.8 Inputs and Output, §7.9.4 `DEC-HRD-0002` — an access unit inside a buffering period (or the first of a subsequent period) without a `pic_timing` SEI while `CpbDpbDelaysPresentFlag == 1` has no `cpb_removal_delay`: it is left out of the trace and reported once per run of consecutive such access units as `DEC-HRD-0002` with a second message template; later access units with a `pic_timing` continue from the period's `n_b`; `HrdTrace` has one `HrdPoint` per access unit that carries a `pic_timing` SEI — WI-4.112 (#858)
- 13 §13.4.4 JNI block — `ovt_jni_surface_stats` is compiled into the single `libovt_jni.so` the Qt Gradle plugin builds for both variants, declared on `OvtNativeTest` in the debug/androidTest source set and registered by `JNI_OnLoad` only when that class is present (release has no `OvtNativeTest`), replacing the "compiled only in debug" reading — WI-A.400 (#849 follow-up)
- 11 §11.3.4, §11.3.6, WI-1.457 AT3 and notes, WI-1.459 (Goal, Depends on, Produces, Interface, step 4, AT3, size M); 16 §16.4 row `WI-1.459`; 04 FR-SYN-015 acceptance line and §4 mapping row — the Syntax panel filter covers the shown unit (substring or `name op literal` per §12.2.3.2); the tooltip glossary sentence comes from an embedded `02-glossary.md` by exact/alias match or `_`-boundary prefix with a backticked name, first sentence only, none when no entry exists; the cross-unit search of FR-SYN-015 is WI-1.459's *Search all units* job over the WI-1.504 engine (Reviewer C's condition: the GUI half must have a named Phase 1 owner) — WI-1.457 (#848)

## 1.0.0-rc53 — 2026-11-29

PATCH-level: spec-amendment pass 33 (two accepted `spec-question` answers, raised by WI-A.400 and WI-3.311). Internal behaviour, Android app glue and test wording only: no public header, FlatBuffers schema, plugin ABI or CLI grammar change (the `ovt_jni_*` functions are not part of the C API, §13.4.4).

- 00 D31; 04 FR-VQ-021 and its acceptance line; 09 §9.8.2, WI-3.311 AT2, glossary line; 14 recipe 59 — scene detection follows `vf_scdet.c`'s plane rule: SAD over the **luma** plane only for planar YUV and 4:0:0 (`count = W · H`), all planes for planar RGB; the former "all planes" wording made the FFmpeg oracle unreachable (`netflix_src01_hrc00_576x324` frame 1: luma-only 3.98347 = `lavfi.scd.mafd=3.983`, all planes 2.85135). Data fact: `syn_scenes_5cuts` yields 7 cuts under FFmpeg n7.1.1 (the 5 designed plus frames 82 and 101) and `scenes_expected.json` records 7 — WI-3.311 (#850)

- 13 §13.4.4 JNI block; 10 WI-A.400 Interface, AT2 and notes; 11 §11.5.5 rules 1–3 — the WI-A.400 `nativeSurface*`/`nativeSetVisible` names are the Kotlin `external fun`s with `session` first, backed by `ovt_jni_surface_attach`, the new `ovt_jni_surface_resize`, `ovt_jni_surface_detach`, the new `ovt_jni_set_visible` and a test-only `ovt_jni_surface_stats`; §11.5.5 rule 2 now matches #436 (default z-order below the Qt UI, no `setZOrderMediaOverlay`); AT2 asserts one live window reference after a `configChanges` rotation and a leak-free `Activity.recreate()` (LeakCanary, `androidTestImplementation` only); the QML → Kotlin geometry crosses as one `pictureSurfaceChanged(string)` signal; window focus is ignored in the visibility rule (#702) — WI-A.400 (#849)

## 1.0.0-rc52 — 2026-11-29

PATCH-level: spec-amendment pass 32 (five accepted `spec-question` answers from the WI-1.504 reviews, Fable-triaged). No public header, FlatBuffers schema, plugin ABI or CLI grammar change; two new `CLI-0006` cases.

- 12 §12.2.3 `--type` and `--list` rows, Output paragraph, §12.1.3 `CLI-0006` row — `--type` accepts the parser's `type_name`, the number or a short alias (H.265 names without `_NUT`, `SEI_PREFIX`/`SEI_SUFFIX`, the H.264 Table 7-1 short names); repeats of one selector unite, different selectors intersect; `--frame` follows `display_index` (`decode_index` with `--order decode`); the bare `SyntaxNode` result needs exactly one `--unit` and nothing else; an explicit `--list` with a selector or shortcut is `CLI-0006` — WI-1.504 (#823)
- 12 §12.2.3 `--filter` row, new §12.2.3.2 — the `--filter` grammar and semantics (any-node match, absent name false, integer vs text literals, ordering operator with a text literal is a parse error, `CLI-0001` with column) live in §12.2.3.2; the "chapter 07 §7.4 defines the grammar" reference is replaced — WI-1.504 (#826)
- 12 WI-1.504 AT1 — `sps_video_parameter_set_id` is a descendant (grandchild) of `header`, per the WI-1.106 root rule — WI-1.504 (#825)
- 12 §12.2.3 `--hex` row, WI-1.504 AT2, WI-1.501 Produces — with `--hex` each JSON `Unit` and the single-`--unit` `SyntaxNode` result carry the CLI-only members `epb_positions` (always), `raw_hex` and `rbsp_hex` (base64); for AV1 `rbsp_hex` equals `raw_hex`; `--hex` with `csv` or `fb` is `CLI-0006`; the `syntax` result rule of `tools/fbs_to_jsonschema.py` admitting them is WI-1.504's, regenerated in the same PR — WI-1.504, WI-1.501 (#824)
- 12 §12.2.3 Alias sentence — the "`--format table` there means `--format text`" clause is deleted; `ovt units` takes the global `--format` values and `text` is the table — WI-1.504 (#845)
- 12 §12.2.3.1 — the `trace_headers` diff sentence names `tools/trace_diff.py` instead of the removed `sed` script — WI-1.126 (#842 follow-up)

## 1.0.0-rc51 — 2026-11-29

PATCH-level: spec-amendment pass 31 (one accepted `spec-question` answer, raised by the WI-1.504 part c thread, issue #842). No public header, schema, plugin ABI or CLI grammar change.

- 12 WI-1.504 Produces and steps, 07 WI-1.126 Produces, steps 4–5 and AT3 — the golden comparison of `ovt syntax --trace` against the committed `tests/golden/<codec>/<id>.trace_headers.json(.gz)` is WI-1.126 step 5 (registered with `ovt_add_golden_test`, §14.4.1 rules), not WI-1.504 step 6; `cli/tests/golden/syntax/*.trace` and `tools/normalize_ffmpeg_trace.sed` are no longer produced; WI-1.126's `regen_golden.py` and `ovt_add_trace_golden_test` leftovers removed per §16.3 — WI-1.504, WI-1.126 (#842)

## 1.0.0-rc50 — 2026-11-28

PATCH-level: spec-amendment pass 30 (two accepted `spec-question` answers from the WI-1.503 reviews, PRs #830 and #836).

- 12 §12.1.4 `csv` paragraph, §12.2.2 `--expand` and `--offset` rows — a container row (box, unit) carries its `file_span` in bits, absolute; a field row carries its `BitSpan` as the JSON does, relative to the owning box or unit; with `--offset` the selected box is depth 1 and `--expand N` counts from it, the driver expanding the ancestor chain first — WI-1.503 (#835)
- 12 §12.2.2 `--tracks` and `--fragments` rows — each `--tracks` CSV column is derived from `TrackInfo` (`crop_*` from `clap` else coded size, `fps` from count × timescale / duration, `chroma_format`/bit depths empty until a codec-config decoder fills them); the `--fragments` CSV column `earliest_pts` is renamed `earliest_dts` and holds the first `traf`'s `tfdt` or `computed_dts_start` — WI-1.503 (#837)

## 1.0.0-rc49 — 2026-11-28

PATCH-level: spec-amendment pass 29 folds in the accepted answer of `spec-question` issue #829 (WI-1.503, `ovt probe`). The generated CLI JSON schema (`docs/spec/schemas/ovt-cli-1.schema.json`, WI-1.501) changes for `probe` and was reviewed under the owner's 2026-11-09 rule (Fable approve); no FlatBuffers schema, plugin ABI, public C header or CLI grammar change; no new diagnostic code.

- 12 §12.2.0 `probe` row, §12.2.2 output rule, `--hdr` row, §12.1.4 `fb` identifiers — with any view flag `result` is the JSON image of the chapter 06 root table `ContainerRoot` (`tree` always present with `format`, `tree.root` only with `--boxes`, `tree.tracks` only with `--tracks`, derived-view vectors filled only for the flags given; `--hdr` conflicts are `hdr[].box_vs_bitstream_mismatch` plus `CNT-50xx` rows in `hdr[].diagnostics`, `HdrMetadata` has no `conflicts` field); `--bitrate` adds the CLI-only `bitrate` key; `--bytes` and `--list-diagnostics` are standalone results and a new `CLI-0006` case with view flags; `ContainerRoot` is the `OVTC` root — WI-1.503 (#829 item 1, Fable-reviewed)
- 12 §12.1 `CLI-0012` row, §12.2.2 `--expand`, `--list-diagnostics`, `--validate-level` rows, WI-1.503 AT1, AT3 and notes — `CLI-0012` covers any subcommand's unavailable view; `--expand N` counts a top-level box as depth 1, `none` lists the top level; the CLI prints `all_diagnostics()` until the `DiagnosticRegistry` table lands (#772) and filters `--validate-level` itself until the C API takes a level (owner item); AT1 runs on the concatenated `syn_mp4_frag` segment set; AT3 asserts the mismatch flag and a `CNT-50xx` code; the WI is split a/b/c per §16.2.6 — WI-1.503 (#829 items 2–7)

## 1.0.0-rc48 — 2026-11-28

PATCH-level: spec-amendment pass 28 folds in the accepted answers of `spec-question` issues #806 (WI-1.220, PR #799) and #812 (WI-1.221 part a). No FlatBuffers schema, plugin ABI, public C header or CLI grammar change; no new diagnostic code.

- 14 §14.3.3 wrapping rule and recipe 3 — a recipe may set `"mp4_muxer": "MP4Box"`; the wrap is then `MP4Box -for-test -add <es>:fps=30 -new <out>.mp4`, which writes `ctts` and the delay-removing `elst` (an ffmpeg remux of raw Annex B writes no `ctts`); only recipe 3 (`syn_h264_weightedpred_ltr`) uses it, its `.mp4` hash was regenerated on the Mac Mini — WI-1.220 (#806)
- 8 §8.4.4 step 5 — the `CNT-6007` clear-bytes threshold is `length_size + nal_header_size` (1 for `avcC`, 2 for `hvcC`, so a protected second HEVC header byte is now reported); entries without a NAL length size skip the check — WI-1.221 (#812)

## 1.0.0-rc47 — 2026-11-22

PATCH-level: spec-amendment pass 27 folds in the accepted answers of `spec-question` issues #783 (WI-1.502), #784, #785 and #788 (WI-1.218, PR #787), #790 (WI-1.223 part b), #791 and #798 (WI-1.219 part c, PR #792), #793 (WI-1.220, PR #799), #794 and #795 (WI-1.213), #797, #802, #803 and #804 (WI-1.222, PRs #800 and #805), #808 (WI-1.221). New diagnostic codes `CLI-0012` (Info), `CNT-6014` (Info) and `CNT-6015` (Warning); new §16.4 row WI-1.222b; no FlatBuffers schema, plugin ABI, public C header or CLI grammar change (`CLI-0012` is a stderr diagnostic, not grammar).

- 12 §12.2.1, §12.1 `CLI-*` registry, WI-1.502 step 4, AT1 and notes — while `ovt_container_hdr_metadata`/`ovt_stream_color` (WI-1.223 part b) and `ovt_stream_index_summary` (WI-1.125) return `OVT_E_UNSUPPORTED`, `ovt info` omits `tracks[].color` / `index_summary` and emits `CLI-0012` (Info, `{view} is not available: {reason}`), exit 0; `chroma_format`/`bit_depth_*` omitted until the index provides them; `input.source_hash` empty until a C API accessor exists; AT1 recorded by WI-1.223 part b — WI-1.502 (#783, coordinator ruling)
- 8 §8.4.1 interface, steps 1 and 5, `CNT-2031` row, fuzz table, WI-1.218 interface, AT4 and notes — `expand_sample_table(file, trak, cancel)` + `find_trak(top_level, ordinal)` replace `build_sample_table(ParsedMovie…)`; evidence bound: at most `file_size / sample_size` samples for a constant `stsz`, at most `file_size` fragment samples, larger claims `CNT-2031`; `CNT-2003` stops at the offending `stsc` entry; AT4 reaches `CNT-2030` through a `co64` offset of 2^64 − 150; WI-1.218 split a/b — WI-1.218 (#784, #785, #788)
- 8 §8.4.6 `HdrProbeOptions`, step 2 — `max_bytes` bounds the sample bytes read (stop before the sample that would exceed it; `probed_samples` = samples read); `allow_slow_scan` lifts only that bound — WI-1.223 (#790)
- 8 WI-1.219 AT1, WI-1.237 AT3/AT4 — DTS compared with ffprobe only for `moov` samples and `tfdt` fragments, continuity for `tfdt`-less fragments; the `cta_cmaf_video_cmfv` halves of WI-1.219 AT1 and WI-1.222 AT1 run in WI-1.237 once `cmaf_concat` (#517) exists — WI-1.219, WI-1.222, WI-1.237 (#791, #798, #802)
- 8 §8.4.2 interface, steps 2–4, `elst ↔ tfdt` rules 3–4, WI-1.220 interface and notes — `build_edit_list(file, top_level, trak_ordinal, SampleTableT, cancel)` + `check_elst_tfdt`; at most 2^20 `elst` entries; `rate` segments map no samples, `dwell` one; media end = composition end `max(CTS + duration)` (`mdhd.duration` only without samples); `CNT-3002` only for an excess ≥ one movie tick; `negative_cts_compensation` false when `implied_start_offset == 0`; `CNT-3010` only with an explicit `normal` `elst`, `CNT-3011` only without `elst`, `CNT-3012` for any `moof` file — WI-1.220 (#793)
- 8 §8.2.7 `BoxContext`, §8.2.9 contract, §8.3 `tenc`/`senc`/`pssh` rows, §8.5 `CNT-6014`, WI-1.213 interface, steps and AT3 — `enc_for_track` shared map (first `tenc` of a track wins; `senc` reads it by `track_id`, `senc` flag `0x1` fields win); inference tries 8, 16, then 0 (with subsamples) and notes `CNT-6014`; Widevine `WidevinePsshData` fields 6 `policy`, 7 `crypto_period_index`, 8 `grouped_license`, 9 `protection_scheme` (Shaka numbering), wire-type guard — WI-1.213 (#794, #795)
- 8 §8.4.4 interface, steps 3–5, §8.5 `CNT-6015`, WI-1.221 notes — `CNT-6015` for a missing or truncated per-sample record (sample reported unprotected); partial trailing block clear for `cbcs`/`cbc1`, protected inside a crypt run for `cenc`/`cens`; `senc` entries of `seig`-unprotected samples keep their layout; v2 `sgpd` defaults not applied to unmapped samples; entry point takes the walked tree — WI-1.221 (#808)
- 8 §8.4.5 preamble, `av01`, `cmfs`/`cmfl`, `msix` rows, `CNT-7009` row, WI-1.222 AT1/AT5 and notes, new WI-1.222b block, §8.9.3 broken-file list; 14 fixture table and recipe 78; 16 §16.4 row — finding nodes (box rows on the box, file rows on the first `ftyp`/`styp`), "`iso5`+" list, `CNT-7023`/`7024`/`7032` readings, lazy `moof`s skipped, `msdh` row codeless, HLS rows need `BrandOptions::hls_context`; `CNT-7009` fires for an unsized non-frame OBU with no frame-data OBU (types 3, 4, 6, 7) before it; WI-1.222b owns `CNT-7004`/`7008`/`7009` with AT5 and the three recipe-78 files — WI-1.222 (#797, #803, #804)

## 1.0.0-rc46 — 2026-11-21

PATCH-level: spec-amendment pass 26 folds in the accepted answer of `spec-question` issue #759 from WI-1.230 (PR #761), #769 and #770 from WI-1.223 (PR #771), #774 from WI-1.219 (part a), #768 from WI-1.217, #762 from WI-1.130, #766 from WI-1.224 (part a), and aligns WI-1.503 AT5 with the #763 ruling carried by WI-1.235 part b (PR #772). No FlatBuffers schema, plugin ABI, public C header or CLI grammar change; no new diagnostic code; `core/src/demux/demuxer.h` is internal.

- 8 §8.7.1 `Demuxer::open` comment, §8.7.2 rules 4 and 5, WI-1.230 notes — with hint `""` or `annexb`, `open` runs `av_probe_input_buffer2` itself and accepts only the rule 5 demuxers (`h264`/`hevc` for `annexb`); any other pick (AVI, FLV, `msf`/`vpk` console audio, playlists, image sequences) is `OVT_E_UNSUPPORTED`, which stops the nightly `fuzz_demuxer_open` hangs and SIGFPE inside foreign libavformat demuxers — WI-1.230 (#759)
- 8 WI-1.223 AT1 and notes, 14 §14.3 corpus row — AT1 runs on the ISOBMFF remux the corpus fetcher's `post` step makes with `MP4Box -add regular.mkv:dv-profile=8.1` (HDR10+ injected with `hdr10plus_tool inject` and recorded in the manifest if the asset has none; no assertion dropped); the WI is split per §16.2.6: part a (PR #771) box level with AT2/AT3, part b the probe, the `ParsedMovie` overload, the C API and AT1/AT4 — WI-1.223 (#769)
- 8 §8.4.6 interface, steps 3, 4 and new step 6, §8.5 `CNT-5022` row, 6 §6.4 implementer note — part a's `build_hdr_metadata(const fb::BoxNodeT& trak, …)` entry point; classification reads the step 5 triple (box `colr` wins); `CNT-5007` on every video track without `colr`, `CNT-5008` on transfer 2 / primaries 9 / 10-bit, `CNT-5022` on a DV-only sample entry with `dv_bl_signal_compatibility_id ≠ 0`; `HdrMetadata.diagnostics[].span` is an absolute file bit offset, length 0, `0` for track-level findings — WI-1.223 (#770)
- 8 §8.4.3 step 2.7, §8.5 `CNT-4020` row, WI-1.219 AT4 and notes — `saio_resolved[0]` is expected at the first IV (`senc.offset + header_length + 8`: box header, FullBox header, `sample_count`); "fragment k" in `CNT-4020` and AT4 is the 0-based `FragmentInfo.index`, the message also giving `mfhd.sequence_number`; the WI is split per §16.2.6 into parts a/b/c — WI-1.219 (#774)
- 8 §8.1.3 `codec_string`, `sample_count`, `bitrate_*` rows — WI-1.217 counts the `moov` tables only (WI-1.219 adds `trun`), derives `bitrate_avg_bps` without `btrt` only from a constant-size `stsz` and leaves `bitrate_max_bps` 0 until WI-1.218 owns the `SampleTable` and fills both; `<fourcc>.<PP>.<LL>` (ETSI TS 103 572) only for DV-only sample entries with `dvcC`/`dvvC`, cross-compatible `hvc1`/`avc1`/`av01` + `dvvC` keep the base string — WI-1.217 (#768)
- 7 WI-1.130 step 1 — RBSP is computed by `rbsp_from_nal` on each call and raw reads go through the container's `PageCache`; the "cached per unit for 64 units" wording is dropped (no second cache layer) — WI-1.130 (#762)
- 8 §8.5 `CNT-1011` row, WI-1.224 notes — `stts`/`stsc`/`stsz`/`stco` must exist in every `stbl`, including `cmfc` and fragmented movies, but an empty table is not a finding; the WI is split per §16.2.6 into part a (PR #766, driver and `CNT-10xx`/`CNT-20xx` checks) and part b (coverage test and `--list-diagnostics` once WI-1.220–1.222 land) — WI-1.224 (#766)
- 12 WI-1.503 AT5 — `ovt probe --list-diagnostics` prints one row per `DiagnosticRegistry` entry (every `diag_codes.inc` code once, in file order); coverage of every §8.5 code is WI-1.234 AT1 — WI-1.503 (#763)

## 1.0.0-rc45 — 2026-11-17

PATCH-level: spec-amendment pass 25 folds in the accepted answers of `spec-question` issues #732/#733 and #734 from WI-1.123/WI-1.124 (PR #738), #731 from WI-1.124 (PR #740), #742 from WI-1.129, #745 and #746 from WI-2.436 (PR #747), #736 from WI-1.122 (PR #741), and aligns the pass-21 WI-1.211 text with the merged code of PR #692 (#670, #671). No FlatBuffers schema, plugin ABI, public C header or CLI grammar change; one new diagnostic code (`SYN-H264-0107`, Info). Four acceptance-test rewordings (#734 input, #731 operating point, #736 AT2 streams and AT3 synthetic gap stream).

- 6 §6.9 V-031 — `declared_refs` entries are `>= 0`, `< frames.size()` and `!= i` (SCC's current picture in RefPicList0 is not a declared reference); `dpb_after` entries are `-1` (empty AV1 slot) or in `[0, i]`, the frame itself and AV1 duplicates allowed, no later frame — WI-1.123/WI-1.124 (#732, #733)
- 7 WI-1.123 AT3 — runs on `jctvc_RAP_B_Bossen_2` (the only RAP stream with an EOS NAL): first picture after EOS is an IRAP with `NoRaslOutputFlag = 1`, POC MSB 0, no earlier picture in `dpb_after`, RASL not shown; the stream-start CRA of `RAP_A_docomo_6` is checked the same way — WI-1.123 (#734)
- 7 WI-1.124 Interface, AT1 and notes — AT1 indexes `av1-1-b8-22-svc-L2T2` with operating point 3 (`0x101`; operating point 0 is `0x303` and includes every layer, #322), every `spatial_id == 1` or `temporal_id == 1` frame `shown = false` with `SYN-AV1-0002`; `BuilderOptions::av1_operating_point` (C++ helper header, default 0; no C API or CLI flag); the slot model steps for dropped frames; one `SYN-AV1-0002` per frame on its first unit — WI-1.124 (#731)
- 7 WI-1.129 Produces, 14 §14.7.2 — committed seed corpora are generated by `tools/fuzz_seed.py --make-streams` (30 `testsrc2` streams, 5 encoders, header-feature recipes); a committed seed is never cut from the ITU-T/AOM conformance vectors, which feed only the non-committed CI-cache corpus — WI-1.129 (#742)
- 10 §10.5.1 Deblock edges row, §10.5.2 rows 13/14, WI-2.436 step 1 — pass 7 is a cell pass over a per-cell `RG8UI` edge-class texture (R = left edge, G = top edge); row 14 "strong" = intra on either side or the codec's longest filter (H.264 bS 3–4, HEVC bS 2, AV1 filterSize 16), row 13 "weak" = every other non-zero value, 0/0xFF nothing — WI-2.436 (#745)
- 10 §10.2.5 `OverlayConfig`, WI-2.436 step 3 — `hovered_block` (row-16 hover outline, draw-time uniform outside the WI-2.437 key, set by the chapter 11 §11.3.2 hover wiring); `selected_mv` outlines `MotionVector.rect` with row 15 — WI-2.436 (#746)
- 7 §7.4.4 H.264 block, §7.9 registry, WI-1.122 steps and ATs — new Info `SYN-H264-0107` "slice reference lists differ from the first slice; declared_refs follow the first slice" (at most once per picture, on the first later slice whose list parameters differ); `SYN-H264-0104` is judged on the final list after modification (x264 `--weightp` short initial lists are complete); step 6 oracle is JM 19.0 with `tests/oracles/patches/jm-reflist-print.patch` and `tests/golden/h264/<id>.jm-reflist.txt.gz`; AT2 on `MR6_BT_B` and `MR9_BT_B` (MR7/MR8 are not in the corpus) with codes `0105`/`0106`; AT3 on a synthetic `frame_num` gap stream (`MR1_BT_A` has none) — WI-1.122 (#736)
- 8 §8.2.7 `BoxContext`, §8.3.5 `trex` row, WI-1.211 steps 1 and 4 — the shared map keeps the merged name `trex_for_track`; `check_fragment_children` raises `CNT-1011` when a `moof`'s first child is not `mfhd` or a `traf` has no `tfhd` — WI-1.211 (#670, #671, PR #692)

## 1.0.0-rc44 — 2026-11-17

PATCH-level: spec-amendment pass 24 folds in the accepted answer of `spec-question` issue #725 from WI-A.403 and completes the pass-20 WI-1.209 amendment (PR #681). No public interface, FlatBuffers schema, plugin ABI or CLI grammar change; no new diagnostic code.

- 10 §10.2.2 Android row, WI-A.403 steps 3 and 4 — `pl_opengl_create` runs on the shared context that the host makes current around every `VideoSurface` call and restores Qt's after; no make/release-current callbacks (they would need a `DisplayTarget` field; the NATIVE path of WI-A.401 keeps its own context, §10.4.3); `GlTexture` requires the share group, so the `EGL_KHR_fence_sync` cross-share-group branch is dropped and a host that cannot create the shared context falls back to `Interop::None` — WI-A.403 (#725)
- 8 WI-1.209 step-6 note — the walker hands a windowed decoder the whole box payload as `BoxContext::payload_pages` (a `PagedSpan*` valid only during the decoder call); the decoder reads it in windows of at most 1 MiB in 64 KiB pages, builds one `BitReader` per window and calls `FieldBuilder::rebind()`; a decoder run outside the walker has `payload_pages == nullptr`; the first window is read twice, so `lazy_test` bounds the open cost at `bytes_read < 2 MiB` — WI-1.209 (PR #681, pass-20 follow-up)

## 1.0.0-rc43 — 2026-11-17

PATCH-level: spec-amendment pass 23 folds in the accepted answers of `spec-question` issues #710 and #711 from WI-1.125 (PR #717, Fable reviewer rulings) and #704 from WI-1.458. One public C header addition (`ovt_IndexFlags`, `ovt_stream_set_index_flags` in `ovt/index.h`, already merged with PR #717 under the owner's 2026-11-09 rule that a Fable reviewer's approval suffices for public headers). No FlatBuffers schema, plugin ABI or CLI grammar change; no new diagnostic code.

- 12 §12.3.8, 0 §0.6.1 mirror, 7 §7.4.6, WI-1.125 Produces and AT3 — `typedef enum ovt_IndexFlags { OVT_INDEX_ALLOW_PARTIAL = 1 }` and `ovt_stream_set_index_flags(ovt_Stream*, uint32_t)` after `ovt_stream_codec`; the flag is a stream option, not a job option; a cancelled build with it returns `OVT_OK` with the complete frames and Warning `SYN-GEN-0103` (the §7.9 registry row wins over the former "Info"); the resumed build is byte-identical to an uninterrupted one — WI-1.125 (#710)
- 7 §7.4.5, WI-1.125 step 3 — no per-frame activation snapshots; `ovt_stream_unit_syntax` replays the units the index names, values only (H.26x: preceding parameter sets, first VCL unit of the previous frame in decode order, earlier units of the target's frame; AV1: sequence headers and every unit from the nearest coded key frame), then parses the target with recording on; chapter 6 unchanged — WI-1.125 (#711)
- 11 §11.3.5 Interactions, WI-1.457 Interface, WI-1.458 Interface, step 6 and notes — the per-unit flattened `[{path, BitSpan}]` list reaches the Hex panel through `HexModel::setFieldProvider`, fed from the Syntax panel's once-per-unit flattening; a single-byte click inside a field calls `Selection.setField` (the field's raw bytes become `byte_range`), a click outside any field or on an EPB byte and any drag call `Selection.setBytes`; inverse mapping `rbsp_byte = rel − count(epb_positions < rel)`; container-field reverse lookup deferred to WI-1.460 — WI-1.458 (#704)

## 1.0.0-rc42 — 2026-11-17

PATCH-level: spec-amendment pass 22 folds in the accepted answers of `spec-question` issues #690 from WI-1.465, #695 from WI-2.165, #706 from WI-2.437 and #702 from WI-1.463, and splits the HDR monitor window out of WI-1.463 as WI-1.463b (§16.2.6). No new diagnostic code. No FlatBuffers schema, plugin ABI, public C header or CLI grammar change.

- 11 WI-1.465 AT1, 14 WI-1.576 AT3 — the `gui` CI job runs `ctest -L gui`, the Catch2 `app/tests/testipc` tests and `app/tests/scripts/test_test_ipc.py` against the built `ovt-studio`; interaction scripts 2 and 5 against the real `ovt-studio` through the WI-1.465 test-IPC server move to WI-1.576 AT3 — WI-1.465 (#690)
- 7 §7.6 H.265 output process, S6 — RASL pictures of a CRA whose `NoRaslOutputFlag = 1` comes from the bitstream itself (`PocResult::rasl_skipped`) are `shown = false`, `display_index = −1` and raise no Diagnostic; other CRAs are output normally; `SYN-H265-0101` stays on the analysis path — WI-2.165 (#695)
- 10 §10.5.8 row, WI-2.437 title, Goal, steps and notes, 16 §16.4 row — overlay sets are cached per (`decode_index`, 64-bit frame fingerprint, masked `OverlayConfig` hash) in a per-surface LRU of 8 built sets of CPU arrays; `set_overlays()` uploads the GPU textures; draw-time uniforms are not part of the key — WI-2.437 (#706)
- 10 §10.4.1, WI-1.406 Produces — the app-side glue is `app/src/platform/mac_native_host.mm` (was `mac_layer.mm`) — WI-1.463 (#702)
- 11 WI-1.463 Overlap, Produces, steps and notes — desktop popup rule: where `Popup.Window` is unavailable only a popup intersecting the picture rect hides the NATIVE child window, focus loss keeps NATIVE (§11.5.5 item 3 stays Android-specific); `render/src/surface/video_surface_impl.cpp` added so that `retarget()` to NATIVE is accepted from the `MetalTexture` state — WI-1.463 (#702)
- 11 new WI-1.463b block, §11.2.3 View menu, 16 §16.4 row and M1.4 list, 4 FR-HDR-007 and FR-HDR-101 WI claims — HDR monitor window split from WI-1.463 step 4 (§16.2.6), size S, depends on WI-1.463 and WI-2.171, `View ▸ HDR monitor window` (checkable, desktop only) — WI-1.463b (#702)

## 1.0.0-rc41 — 2026-11-16

PATCH-level: spec-amendment pass 21 folds in the accepted answers of `spec-question` issues #673 from WI-1.509, #674 points 2 to 4 from the C-API follow-up of #673, #675 from WI-1.207, #676, #677 and #678 from WI-1.208, #682 from WI-1.462, #683 from WI-1.234, #670, #671 and #672 from WI-1.211 and #623 from WI-1.408/WI-1.410, and records the WI-1.501 schema regeneration of PR #668. No new diagnostic code. No FlatBuffers schema, plugin ABI or CLI grammar change in this pass; the `DiagnosticList` table of #674 point 1 lands with its implementing PR (schema and §6.3 block together), and the public headers `ovt/validate.h` and `ovt/syntax.h` of #673/#674 go through the Fable reviewer on that PR.

- 12 §12.2.13 `cache import` and `cache clear` rows, WI-1.509 Depends, step 4 — a `.json` import is the §12.2.0 envelope (hash from `input.source_hash`) or a bare root-table export; a bare `FrameAnalysis` takes the hash from the first `PlaneRef.blob_id`, else exit 2; every `clear` needs `--yes` or a TTY answer; `import` sits behind `cli/src/cmd/record_io.h` until the C entry points land — WI-1.509 (#673)
- 12 §12.3.8 `ovt/validate.h` and `ovt_json_to_fb` comments — validation findings are `MDL-VAL-0nnn` with message `"V-nnn: …"` plus ` (at <path>)`, `OVT_OK` whenever the arguments are valid; `root_type` with or without the `ovt.fb.` prefix, unknown → `OVT_E_INVALID_ARG`, rejected text → `OVT_E_CORRUPT`; `ovt/syntax.h` created with the two JSON functions only — C-API follow-up (#674)
- 8 WI-1.207 AT1 and AT3 — recipe 29 is a Baseline encode, so AT1 checks `profile_idc == 66` and the absence of `chroma_format`, with a second synthetic High-profile record; AT3 uses `syn_av1_pq_hdr_obu.mp4` (recipe 15a) with `seq_level_idx_0 == 8` derived `"4.0"` and metadata OBUs allowed beside the single sequence header in `configOBUs` — WI-1.207 (#675, #689)
- 8 WI-1.208 AT1, 14 §14.3.3 recipe 10 — the MP4 of recipe 10 must carry `colr`/`mdcv`/`clli` written explicitly from the SEI values (MP4Box, or FFmpeg 7.1.1 if the corpora thread verifies it); the `[needs-corpus]` test skips on the pre-#676 sha256 — WI-1.208 (#676)
- 8 WI-1.208 AT2 — no ISOBMFF Dolby Vision profile 8 corpus entry exists; AT2 decodes a synthetic `dvvC` (profile 8, compatibility id 1) and the real profile 5 `dvcC` of `gpac_dolby_vision_cenc` — WI-1.208 (#677)
- 8 §8.3.3 `clap` row — fields stay raw `u32`; the derived rectangle and `CNT-1023` read `horizOffN`/`vertOffN` as two's-complement `int32` — WI-1.208 (#678)
- 11 WI-1.462 acceptance tests — AT1 is tested against the `HdrMetadata` table the core will return, its real-file run and AT3 are deferred to the `Project` → `ovt_container_hdr_metadata` wiring (after WI-1.223) and the Measurements-tab binding (WI-4.452, after WI-3.532); `DisplayCaps.testPattern` — WI-1.462 (#682)
- 8 WI-1.234 title, Produces, steps 4 and 6, notes, 16 §16.4 row — `paged_span.h` removed (WI-1.209's); the internal `read_unit_bytes` path with the public `ovt_stream_unit_bytes` declared by WI-1.130; `ovt_container_stats_json` implemented; the `container.h` doc comment waits for the next PR that touches that header — WI-1.234 (#683)
- 8 §8.2.7 `BoxContext`, §8.3.5 `trex` row, WI-1.211 step 1 — `trex_for_track` becomes the shared `track_defaults` map keyed by `track_ID` (trex defaults plus `mdhd` timescale) — WI-1.211 (#670)
- 8 §8.3.5 `mfhd` row, WI-1.211 step 4 and AT3 — `check_fragment_children` raises `CNT-1011` for a missing `mfhd`/`tfhd` and sets the `moof` description; `CNT-4001` stays with the §8.4.3 builder — WI-1.211 (#671)
- 8 WI-1.211 step 3 and AT1 — each `sample_flags`-type value is a UInt leaf followed by a `<name>.bits` group with the bit-span children — WI-1.211 (#672)
- 10 §10.6.4 — plane modes apply to every compare slot; `raw_code_values` is ignored in the `Overlay` blend; `Difference` keeps `diff_plane` — WI-1.408/WI-1.410 (#623)
- 6 WI-0.088 notes, 12 WI-1.501 step 2 and notes — `tools/fbs_to_jsonschema.py` and `docs/spec/schemas/*.schema.json` follow §6.8.1/§12.1.4 since PR #668; nested fields are `anyOf` plus `if`/`then` on the sibling `*_type`, not `oneOf` — WI-1.501 (#668, #493)

## 1.0.0-rc40 — 2026-11-16

PATCH-level: spec-amendment pass 20 folds in the accepted answer of `spec-question` issue #662 from the WI-1.112 AUD/EOS/EOB/FD follow-up (PR #664), and records the WI-1.415 partial (PR #625), the WI-1.204 landing (PR #639) and the WI-1.209 `PagedSpan` reading (PR #681). One new diagnostic code is registered (D2: `SYN-H265-0033`, with its `tests/corpora/corrupt_conditions.json` `not_in_table` entry); no public C header under `core/include/`, FlatBuffers schema, plugin ABI or CLI grammar change.

- 7 §7.3.5 row 15, §7.9 — bytes after the NAL unit header of the empty H.265 `end_of_seq_rbsp()` / `end_of_bitstream_rbsp()` are kept as the opaque node `trailing_data` and reported with the new Info `SYN-H265-0033` (mirrors `SYN-H264-0033`, #551); the `filler_data_rbsp()` `ff_byte` run is one Bytes node `ff_byte` (`f(8)*<n>`, `ff_byte_count` derived) expanded per byte by the golden comparison — WI-1.112 follow-up (#662)
- 10 WI-1.415 notes, 16 §16.4 row — WI-1.415 landed as a partial in PR #625 with `gpu_time: null`; the per-pass GPU counters are its only open item and are tracked in issue #628, not in a second WI — WI-1.415
- 8 WI-1.204 Produces and notes, 16 §16.4 row — WI-1.204 landed in PR #639; the benchmark is `tests/perf/core/bench_container_open_moov_1h.cpp` (per-area layout of chapter 14 §14.2.1, D14) and the fuzz seeds live under `core/tests/fuzz/corpus/isobmff_tree/`; the `PagedSpan` windowed reads belong to WI-1.209 step 6 (#630) — WI-1.204
- 8 §8.2.3 reading strategy, WI-1.209 step 6 — a leaf larger than 1 MiB is walked through a `PagedSpan` with one `BitReader` per 1 MiB window, not one reader over a paged source, because the chapter 7 `BitReader` helper is a public header left untouched — WI-1.209 (PR #681)

## 1.0.0-rc39 — 2026-11-16

PATCH-level: spec-amendment pass 19 folds in the accepted answers of `spec-question` issues #637 and #638 from WI-1.412 (PR #643), #644 and #645 from WI-2.434 (PR #647), #650 from WI-1.456 (PR #651), #624 from WI-2.432 (PR #652), #648 from WI-2.433 (PR #653), and #641 and #642 from WI-1.121. No new diagnostic code; no FlatBuffers schema, plugin ABI or CLI grammar change. `core/include/ovt/index.h` (#642) declares the §12.3.8 block verbatim, so no declaration changes; the header itself lands with the WI-1.121 part c PR under the Fable reviewer's approval.

- 10 §10.8, WI-1.412 steps 2–4, AT2 and notes — `HdrPng16` of a PQ/HLG source also writes `mDCV` and `cLLi` when the source carries mastering metadata / MaxCLL, through lodepng's native `LodePNGInfo` fields (lodepng 20261102); `view_or_null == nullptr` = the last `render()`'s `ViewState`; `HdrPng16` forces 1:1, no dither, no tone mapping, `SdrPng8` keeps the view's tone/gamut mapping; `ViewPng8` is RGBA when any texel is translucent (`hide_picture` stays a later public-header change); AT2 is checked by the WI-1.575 parity suite, this WI ships the `SdrPng8` == on-screen and reproducibility tests — WI-1.412 (#637)
- 13 §13.3.1 decision table, 10 WI-1.412 notes — lodepng stays vendored under `third_party/lodepng/` (pinned, unmodified, zlib), the vcpkg port is not used; the PR-size question of #638 stays with the owner — WI-1.412 (#638)
- 10 §10.5.1 Intra directions row, WI-2.434 step 5 — one stroke per leaf block with a uniform `intra_mode_y`, else per 4×4 cell; 1-px line through the centre, 80 % of the shorter side, row 20 colour, no head, R-MV-1 visibility; H.264 Table 8-2 / H.265 Table 8-5 / AV1 `Mode_To_Angle` + `AngleDeltaY` angle mapping; non-directional modes draw nothing; drawn as the head-collapsed shaft quad — WI-2.434 (#644)
- 10 §10.5.1 MV arrows row and budget table, WI-2.434 AT1 — 9 vertices per arrow (`PL_PRIM_TRIANGLE_LIST`, 6 shaft + 3 head), 4.67 M vertices / 4.7 MB corner buffer at 4K; AT1 compares the central 1920×1080 of the 4K render with the §10.9.2 1080p golden and reports `arrow_pass_ms` as wall time (21-run median, with minus without arrows) until #304 lets `pl_timer` return values — WI-2.434 (#645)
- 11 WI-1.456 step 1 and notes, 10 WI-2.436 step 3, 16 §16.3 — until WI-2.436 lands the Picture panel draws the probe crosshair and selection rectangle as thin Qt Quick items (a temporary, narrow exception to FR-GUI-030; WI-2.436 removes them); `PictureController` emits `frameWanted(decode_index, display_index)` and WI-2.171 connects its decoder job to it, so WI-1.456 no longer depends on WI-2.171; read-out from the CPU copy until WI-2.435 — WI-1.456 (#650)
- 10 WI-2.432 AT1 — the CTU level emits `2 × (2·N + C + R)` vertices under the §10.5.3 left/top edge rule (8 348 for the 4K grid fixture's 2 040 CTUs), not 8160 × 8; the 8-vertices-per-rect figure of §10.5.1 is the pre-rule upper bound — WI-2.432 (#624)
- 10 §10.5.1 Labels row, §10.5.5, §10.6.2 R-ZOOM-3, WI-2.433 step 1 and AT2 — labels go on the leaf blocks until a later WI adds the cycle level to `OverlayConfig`; sample values are decimal until a public-header WI adds `OverlayConfig.hex_values`; the SDF atlas is 1024 px wide and as tall as the glyphs need (1024×368) — WI-2.433 (#648)
- 7 WI-1.121 and WI-1.130 Produces, 16 §16.3 — WI-1.121 part c creates `core/include/ovt/index.h` with the §12.3.8 `ovt_Stream` block verbatim and implements `ovt_stream_open` (`annexb`, `obu`, `ivf`), `ovt_stream_close`, `ovt_stream_codec`, `ovt_stream_build_index` (no cache access, job ignored until WI-1.125) and `ovt_stream_index`; the rest returns `OVT_E_UNSUPPORTED` / −1 until its owner lands; WI-1.130 extends the header — WI-1.121 (#642)
- 7 WI-1.121 Produces and notes, §7.9 `SYN-GEN-0102`, 6 §6.2.6 — split into parts a (builder, AV1, display order, fuzz; AT2), b (H.26x classification, `index_vs_ffprobe`; AT1) and c (`source_hash`, RAP map, C API; AT3); a never-output frame takes the next output frame's `pts` and `dts = decode_index × ticks_per_frame`; AV1 frame OBUs before the first sequence header raise `SYN-GEN-0102` once and belong to no frame; an unparsable unit keeps `frame.decode_index = −1`; `SYN-AV1-0101` is index-level with a `frame <n>: ` prefix — WI-1.121 (#641)

## 1.0.0-rc38 — 2026-11-16

PATCH-level: spec-amendment pass 18 folds in the accepted answers of `spec-question` issues #627 from WI-1.415 (PR #625) and #632, #633, #634 from WI-2.439 (PR #635), #629 from WI-4.210 and #630, #631 from WI-1.204 (PR #639), and records the WI-1.415 GPU-time partial and the WI-1.204 Produces line. No new diagnostic code; no public C header under `core/include/`, FlatBuffers schema, plugin ABI or CLI grammar change. The public render header `render/include/ovt/render/overlay_colors.h` gains one `LegendEntry` member and two arrays (#633), reviewed on the WI-2.439 PR.

- 14 §14.9.3 `bench_render_video_4k` / `bench_render_first_frame` rows, §14.3.3 fixture row, 10 §10.9.3 — the `real_*_hevc_frame.fb` fixtures are `FrameAnalysis` files without samples, so they supply the coded size only (`--fixture`) and the benchmarks render a deterministic synthetic 10-bit PQ BT.2020 4:2:0 picture — WI-1.415 (#627)
- 10 WI-1.415 steps 3 and notes, 16 §16.4 row — per-pass `pl_timer` GPU times are deferred to issue #628 (`gpu_time: null` on every device while #304 hides the Vulkan timestamp queries); CPU wall-clock p50/p95/p99 reported; cold/warm first-frame definition — WI-1.415 (#628)
- 10 §10.5.2 — colour-blind-safe bi colour is Okabe-Ito blue `#0072B2` (`#CC79A7` fails the protanopia ΔE2000 ≥ 15 check at 14.0); CVD row 20 takes the intra role colour — WI-2.439 (#632)
- 10 §10.5.2 header mirror, WI-2.439 steps and notes — `LegendEntry.shape` (`LegendShape`: Fill, Line, Arrow, Hatch, Gradient, Text; `kLegendNoColor`), `kOverlayHalo[]` / `kOverlayHaloCvd[]` as fixed palette properties instead of `OverlayConfig` defaults, one legend entry per colour of a multi-colour layer, no CVD switch in `OverlayConfig` until the overlay-pass or `K`-toggle GUI WI — WI-2.439 (#633)
- 10 WI-2.439 AT2 — until the WI-1.575 `render-ref` frames exist, the contrast test uses full-range and video-range black/white as the interim backgrounds, halos derived from the 16/235 pair; real frame averages are added when WI-1.575 lands — WI-2.439 (#634)
- 8 §8.6.7, WI-4.210 Interface and AT1, 12 §12.3.7 — `segment_index` 0 = init, 1… = media segments; `variant_selector` NULL/empty = first video Representation (HLS: highest-bandwidth non-I-frame variant), else a DASH Representation `id` or a zero-based index, otherwise `OVT_E_INVALID_ARG`; byte-range segments cache under `sha256(url + "\n" + offset + "-" + length)`; `ovt_container_segment_for_offset` returns the `"segment"` object (fields listed), `OVT_E_INVALID_ARG` past the end, `OVT_E_UNSUPPORTED` for other containers; ` [seg N]` on top-level nodes only — WI-4.210 (#629)
- 8 §8.2.2, §8.2.3 reading strategy, WI-1.204 steps 4–5 and AT1, WI-1.209 step 6 — `RandomAccessFile` has no `bytes_read()` (chapter 7 owns the class; tests count through a subclass, the user statistic is `ovt_container_stats_json`); `PagedSpan` windowed reads move to WI-1.209, decoders see at most the 1 MiB window until then — WI-1.204 (#630)
- 8 §8.2.4 rules 3–4 — an unexpanded top-level `moof` holds only its `mfhd` (none if the first child is not `mfhd`) plus `CNT-0007`, the sum-of-spans invariant applies to expanded boxes only, `expand` replaces the children and clears `CNT-0007`; `locate_mfra()` reads 24 bytes and returns a hint kept only when the top-level walk finds `mfra` there, no diagnostic — WI-1.204 (#631)
- 8 WI-1.204 Produces — `lazy.{h,cpp}` (`IsobmffReader`), `bench_container_open_moov_1h`, `fuzz_isobmff_tree` with seeds (PR #639) — WI-1.204

## 1.0.0-rc37 — 2026-11-16

PATCH-level: spec-amendment pass 17 folds in the accepted answers of `spec-question` issues #589 from WI-2.582 (PR #590), #591 from WI-4.109 (PR #594), #592 from WI-1.206 (PR #600), #593 from WI-4.207 (PR #595), #596 and #597 from WI-2.168, #603 from WI-1.572 (PR #604), #606 from WI-4.106 (PR #607), #605 from WI-2.165 (PR #608) and #612 from the corpora-cache fix (PR #613, issue #611). No new diagnostic code; no public C header, plugin ABI or CLI grammar change. The additive `VerifyFrame`/`VerifyReport` fields of #606 are appended to the §6.3 schema block by the WI-4.106 PR itself (the block must equal `core/schema/ovt_model.fbs`); this pass carries only the chapter 7 and chapter 12 prose that names them.

- 14 §14.12 WI-2.582 AT1, AT3 — the HM grid comparison covers what the `hm-grid` goldens hold (`cbf` bit 0 only until libde265 patch 0002, WI-2.165; `partition_id` and more `hm-cutree` goldens after the `hm_cu_dump` follow-up); the block tree is compared on the two existing `hm-cutree` goldens; `SLIST_A_Sony_5` excluded (#254); AT3 is a manual record blocked on WI-0.560 part b and the device run — the block-tree narrowing and the exclusion were accepted by the owner on 2026-11-16 — WI-2.582 (#589)
- 7 §7.8 WI-4.109 — AV1 MD5 side files: one digest per shown frame (first 32 hex digits of each line) over the cropped output planes as `aomdec --rawvideo` writes them; the MaxBR / MaxCpbSize checks split into WI-4.109 part b with their own `SYN-<codec>-006x` code (FR-SYN-020) — WI-4.109 (#591)
- 8 §8.3.2 `stsd`, `tx3g` — `CNT-1010` is raised by `check_stsd_entry_count()` after the children are walked, not by the prefix decoder; `tx3g` `displayFlags` bit names listed — WI-1.206 (#592)
- 8 §8.10 WI-4.207 steps 1–2 — timer checks 1.3/1.5/1.6/2.6 run on the file's PCR axis with their start and end points defined, one error per exceeded interval, not evaluated below two usable PCRs; whole-file `CNT-TS-1007`/`2007` keep the no-section-at-all cases; 2.3 counts PCR intervals with 2.3a, 2.3b or both; timer errors in the `TsReport` only — WI-4.207 (#593)
- 14 §14.3.3 recipe 26, 7 §7.8 WI-2.168 step 1 — `syn_h265_gop60_1080p_nowpp` (x265 `--no-wpp`) added for the thread sweep; the budgeted bench input stays `syn_h265_gop60_1080p` — WI-2.168 (#596)
- 7 §7.6.2 mitigation (4), WI-2.168 AT2 and notes — libde265 built with `OVT_DE265_OPT_FLAGS` (`-O3`, `-march=armv8-a` on Android arm64) for the preset's build type, no fast-math; non-WPP streams parse/reconstruct on one thread with deblocking and SAO on the workers; AT2 records in the de265 README and `docs/acceptance/wi/WI-2.168.md` — WI-2.168 (#597)
- 14 §14.4.1, §14.4.2, WI-1.572 — `trace_headers` names are mapped by `cbs_name_map.json` at compare time and compared as base names, byte arrays expanded from the Bytes node; the `gstparse` check is per member key (OVT-missing keys must be zero, derived values from OVT's parsed structs, test-side `gst_map.json`); `ovt_syntax_golden_run` stands in for `ovt syntax` until WI-1.504; split into parts a (H.264), b (HEVC), c (AV1, after `gen_av1.py` writes the two goldens) and d (hand tests, fuzz, AT2) — WI-1.572 (#603)
- 7 §7.6.4, WI-4.106 Produces, 12 §12.2.12 output — the `VER-0001..0004` Diagnostics of a frame live in `VerifyFrame.diagnostics`, run-level ones in `VerifyReport.diagnostics`; the mismatch heat map is the Picture-store blob `mismatch_map_blob` (U8, one byte per 4×4 luma cell, bit p = plane p differs) with `mismatch_cells_w`/`mismatch_cells_h`; planes of different geometry → one `VER-0001` at (0,0), grids of different dimensions → one `VER-0002`; fields appended by WI-4.106 (chapter 6 §6.1 P7) — WI-4.106 (#606)
- 7 §7.6.2 `cu_bits_x8` row, WI-2.165 step 5 and AT2 — the slice bit total sums the CTU `bits_x8` per slice segment and must equal the slice segment data bits × 8 exactly (CU bits are `coding_unit()` only and omit split, SAO and termination bits, so the former ±1 % CU sum could not hold); the `grid.bits_x8` remainder follows V-020; split into parts a (steps 1–4, AT3) and b (step 5, AT1–AT2) — WI-2.165 (#605)
- 13 §13.7.1 `corpora-cache`, §13.7.2 Corpora row, 14 §14.2.4 — the `corpora-cache` job (weekly, on a `main` push touching the manifest or fetcher, manual dispatch) refreshes the `fast` set under the key the PR jobs restore; the `all` set is saved by nightly's own `setup-ovt` step; cache key `corpora-<set>-<os>-<manifest hash>`; only `main` runs save, pull-request runs restore only — WI-0.552 part c (#612)
- 7 §7.3.4 rows 22–23, WI-1.109 notes, §7.9 `SYN-H264-0071`, WI-4.111 step 1 — WI-1.109 part d (PR #598) parses the SVC, MFC and MVCD subset-SPS extensions, the three VUI extensions and `prefix_nal_unit_svc()`; only `seq_parameter_set_3davc_extension()` (profile 139) stays as bytes with `SYN-H264-0071` and moves to WI-4.111 with `slice_header_in_3davc_extension()`; no part e — WI-1.109 part d (#552)
- 8 §8.2.10 inputs, steps 1, 6, 7, update procedure, WI-1.203 Produces — as merged (PR #579) no upstream snapshot is committed: `INPUTS.sha256` pins the FileFormatConformance and MP4RA commits and file hashes, the generator (and the CI `registry-check` step) clones them into the git-ignored `upstream/` and verifies every hash before reading; steps 1 and 6 point at the inputs paragraph; MP4RA descriptions stay off until the owner rules (`Refs #574`) — WI-1.203 (#574)

## 1.0.0-rc36 — 2026-11-16

PATCH-level: spec-amendment pass 16 folds in the accepted answers of `spec-question` issue #574 from WI-1.203 (PR #579): points 2–7 under the Level-3 triage, point 1 half-ruled: the owner accepted BSD-3-Clause-Clear for the FileFormatConformance snapshots on 2026-11-16; the unlicensed MP4RA CSVs stay uncommitted and unused until he rules, so the issue stays open. No new diagnostic code; no public C header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 8 §8.2.10 steps 2–4 and snippet — one `"*"` row per fourcc plus `*/<container>` rows for differing definitions (~600 rows); class containers expand to fourccs, `file` is the top-level token, bare classes leave `allowed_parents` empty; sample entries are `ContainerWithPrefix`; strict child-box heuristic; `0xFF` / `0xFFFFFF` unknown masks; `has_trailing_data_ok` list; `spec_ref` sources; extras with `spec_ref`, `kind` override and several entries per fourcc — WI-1.203 (#574 points 2–6)
- 8 §8.2.3 step 12 — a `ContainerWithPrefix` without a hand decoder stays a leaf; the children offset is relative to the reader start after version/flags; one mutable `BoxContext` per child list; a `"*"` decoder decorates every more specific row of its fourcc — WI-1.203, WI-1.204 (#574 point 7)
- 8 §8.2.10 inputs — the FileFormatConformance snapshots are committed under BSD-3-Clause-Clear (new `tools/license_policy.toml` row, test-input use only); the MP4RA CSVs (no stated licence) are not committed and contribute no descriptions until the owner rules — WI-1.203 (#574 point 1, FFC part owner 2026-11-16)

## 1.0.0-rc35 — 2026-11-15

PATCH-level: spec-amendment pass 15 folds in the accepted answers of `spec-question` issues #558 from WI-1.230 (PR #518), #567 from WI-1.205 (PR #571), #568 from WI-1.111 (PR #573), #569 from WI-4.206 (PR #572), #570 from WI-1.114 (PR #575) and #566 from WI-3.590 (PR #576). New diagnostic codes are registered (D2: `SYN-H265-0051`, `SYN-H265-0052`); no public C header, FlatBuffers schema, plugin ABI or CLI grammar change. The test-corpus manifest schema (`tests/corpora/manifest.schema.json`) gains the optional `expected.demux` object in PR #518.

- 8 §8.7 WI-1.230 AT1 — for a manifest entry carrying `expected.demux = {packets, error}` the parity sweep asserts exactly that packet count, `file_pos` parity for those packets and then a read error of that class (`mpegff_FX_VY_9436R_3_qhd`: 216 of 483 samples, libavformat CENC/seig limitation); an acceptance-test narrowing for one entry, listed for the owner's check-in — WI-1.230 (#558)
- 8 §8.3 field rules, builder note and §8.3.1 notation — derived text of a `String` (fourcc) field is a sibling `<field>.derived` (`kind = String`, empty `span`), `compatible_brands.derived` for the array; non-`String` kinds keep it in `svalue` (#415); the two sentences no longer disagree — WI-1.205, WI-1.203 (#567 point 2)
- 8 §8.3.1 `hdlr` — a QuickTime counted `name` is two fields, `name_length u8` then `name str_fixed(name_length)` — WI-1.205 (#567 point 3)
- 8 §8.10 WI-1.205 AT1 — `mvhd`/`tkhd`/`mdhd` on `mpegff_a1_foreman_qcif`, `elst.entries[0].media_time` on `mpegff_hvc1_only` (the former has no `edts`); an acceptance-test substitution listed for the owner's check-in — WI-1.205 (#567 point 1)
- 7 §7.3.9 rule 10 — a prefix NAL (14) does not start a picture; it belongs to the base-layer slice that follows — WI-1.111 (#568 point 1)
- 7 §7.3.9 field pairing — both fields of a complementary pair are reference or both non-reference (H.264 3.29/3.30) — WI-1.111 (#568 point 4)
- 7 §7.8 WI-1.111 AT2 and notes — AT2 uses `jvt_sp1_bt_a` (`MR9_BT_B` has no mmco 5; an acceptance-test substitution listed for the owner's check-in); JM 19.0 + FFmpeg `-debug pict` per-picture POC oracle in `jm_poc_expected.h`; an SPS changing inside a picture is held to the next picture without a diagnostic; identical repeated parameter sets keep their `generation` — WI-1.111 (#568 points 2, 3, 5, 6)
- 8 §8.6.7 and WI-4.206 notes — PES reassembly starts at the first `payload_unit_start_indicator` with a `00 00 01` payload on every non-PSI PID (PES before the PMT count, as ffprobe counts them); damaged PES keep their bytes with `complete = false`; file-based TR 101 290 2.3a/2.3b/2.4/2.5 semantics on carried values (`CNT-TS-2003`…`2006`); ffmpeg's 100 ms PCR interval makes `syn_ts_clean.ts` report `CNT-TS-2003` legitimately; `bitrate_per_pid` time axis and memory bound — WI-4.206 (#569)
- 7 §7.3.5 row 14, §7.9, WI-1.114 ATs — `CpbCnt = cpb_cnt_minus1[0] + 1` from the SPS named by `bp_seq_parameter_set_id` (as HM and `cbs_h265`); new `SYN-H265-0051` (SEI without its SPS/VPS, parsed as bytes) and `SYN-H265-0052` (trailing bytes); AT1 on `jctvc_VPSID_A_VIDYO_2` (+ `HRD_A` checksum), AT2 on `syn_h265_hdr10plus`, AT3 on `jctvc_HRD_A_Fujitsu_3` and `jctvc_CONFWIN_A_Sony_1` — three acceptance-test substitutions listed for the owner's check-in — WI-1.114 (#570)
- 14 §14.12 WI-3.590 AT3 — the 1e-9 conservation check runs on block SSEs over the map's block grid (plus each map value equal to its block PSNR to float32 precision); the read-back from the float32, `psnr_max`-clipped map values conserves within 1e-6 on content with no clipped block, since the map stores PSNR, not MSE (§9.4.7); an acceptance-test rewording whose read-back tolerance is relaxed, listed for the owner's check-in — WI-3.590 (#566)

## 1.0.0-rc34 — 2026-11-15

PATCH-level: spec-amendment pass 14 folds in the accepted answers of `spec-question` issues #550 from WI-0.035 (Android emulator smoke, PR #548), #551 and #552 from WI-1.109 part c (PR #554) and #553 from WI-4.105 part c1 (PR #543). New diagnostic codes are registered (D2: `SYN-H264-0033`, `SYN-H264-0071`); no public C header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 13 §13.4.4 item 9 — Qt Quick accessibility is not exposed through `QtQuickView` (Qt ≤ 6.10); `MainActivity` mirrors the QML root's `productName` onto the view's accessibility node so TalkBack and UI Automator see one labelled node — WI-0.035, WI-0.050 (#550, PR #548)
- 17 §17.1 — new risk R-23: screen readers cannot reach QML controls on Android under the `QtQuickView` embedding; mitigation and trigger listed — (#550)
- 7 §7.3.4 row 20, §7.9 — bytes after an `end_of_seq` / `end_of_stream` NAL header are kept as `trailing_data` and reported with the new Info `SYN-H264-0033`; `SYN-H264-0003` stays for reserved values — WI-1.109 (#551)
- 7 §7.3.4 rows 22–23, §7.9, WI-1.109 block — SVC / MVCD / 3D-AVC subset-SPS extensions, VUI extensions and `prefix_nal_unit_svc()` are kept as bytes with the new Info `SYN-H264-0071` until WI-1.109 part d (waits for the H.264 Annex G–J text); the WI block records the four-way split — WI-1.109 (#552)
- 7 §7.6.4 mapping and verify mode, WI-4.106 notes — the `hm` plugin reports empty `HevcRps` lists for BLA pictures (HM resets the slice-header RPS and no HM patch is allowed; every entry would be "no reference picture"); other plugins keep the signalled lists; verify mode does not compare `HevcRps` of BLA pictures — WI-4.105, WI-4.106 (#553)

## 1.0.0-rc33 — 2026-11-15

PATCH-level: spec-amendment pass 13 folds in the accepted answers of `spec-question` issues #546 from WI-1.118 part c (AV1 tile groups) and #547 from WI-0.035/WI-0.050 (Android native-library packaging, PR #548). No new diagnostic code; no public C header, FlatBuffers schema, plugin ABI or CLI grammar change. Also corrects the rc32 entry's count ("seventeen" → "eighteen").

- 7 §7.3.6 row 29 — a tile group with `tg_end ≥ NumTiles` or `tg_start > tg_end` is ParseError `SYN-GEN-0003`; the read values stay in the partial tree, no tile is visited, and the frame is reported truncated (`SYN-AV1-0101`) as after a `SYN-AV1-0020` overrun — WI-1.118 (#546)
- 13 §13.4.2, §13.4.5, §13.4.6 W^X paragraph, WI-0.050 notes — the app module uses `useLegacyPackaging = true` (libraries extracted at install) because Qt 6.8.3's `QtLoader` reads only `ApplicationInfo.nativeLibraryDir` (direct-from-APK loading arrives in Qt 6.9.0); no `android:extractNativeLibs` in the source manifest; user-plugin W^X rule unchanged; Play policy check before a `play` release (WI-0.056) — WI-0.050 (#547, PR #548)

## 1.0.0-rc32 — 2026-11-15

MINOR-level: spec-amendment pass 12 folds in the accepted answers of eighteen `spec-question` items on chapters 6, 7, 8, 9, 10, 13 and 14 (#159, #366 ranking wording, #406, #419 accumulation wording, #431, #433, #434, #449, #450, #470, #471, #477, #478, #480, #486, #490, #499, #510). #470, #471, #480, #486 and #499 were accepted by the owner on 2026-11-14 ("OK all"); the rest under the Level-3 spec-question triage. No public C header, FlatBuffers schema, plugin ABI or CLI grammar change; §7.5.3 adds a priming `pull()` to the host/plugin contract text and §10.2.2 pins field semantics of `ExternalTexture`/`VulkanDeviceInfo` without changing a declaration.

- 14 §14.3.3 recipe 45 — `syn_h265_multi_pps` clones differ in `num_extra_slice_header_bits` / `output_flag_present_flag`, not `init_qp_minus26` (decoding unchanged, formally non-conforming) — WI-0.553 (#159)
- 8 §8.6.6 step 4 — ranking prefers the larger picture (width × height); chroma and bit-depth tie-breaks at equal geometry — WI-1.229 (#366)
- 13 §13.2.2, §13.3.3 — `OVT_FFMPEG_CORE_STATIC` (fuzz-only static core FFmpeg for OSS-Fuzz) — WI-0.569 (#406)
- 14 §14.4.3, 7 §7.6.3 — phase-2 QP test rebuilds QP_Y from `trace_headers` + `mb_qp_delta` (the `jm-trace` `qp` key is unreliable, normaliser fix owed); I_PCM macroblocks report `qp = 0` in the public-API FFmpeg mapping, test accepts either — WI-2.583 (#431, #433)
- 8 §8.6.7, §8.10 rows, WI-4.205 — `PSIT` root for PSI/SI sections; `CNT-TS-1007`/`2007` whole-file forms until WI-4.207; `0x3F` extension descriptor (HEVC timing/HRD) decoded, `0x7F` DVB extension as hex — WI-4.205 (#434)
- 7 §7.5.3 — priming `pull()` with the stage mask after `create()`; a plugin treats any `pull()` mask as a standing request for later pictures — WI-2.166, WI-2.151 (#449)
- 6 §6.6.1, 7 §7.6.2 — `Residual = PreDeblock − Prediction` after clipping (so `Prediction + Residual == PreDeblock`), PCM/bypass convention and `bit_depth` recorded there; patch 0003 copy points in `decode_some()` and `run_postprocessing_filters_*` — WI-2.166 (#450)
- 10 §10.3.3, §10.4.1, §10.10 `RND-0040`, WI-1.406 AT2 — at libplacebo v7.349.0 the NATIVE EDR target uses `{R16G16B16A16_SFLOAT, BT2020_LINEAR_EXT}` via `pl_swapchain_colorspace_hint`; AT2 checks `DisplayTarget.hdr_capable` — WI-1.406 (#470)
- 10 §10.5.1 — `viridis` CC0; `cividis` from pnnl/cmaputil under `LicenseRef-Battelle-cmaputil` (owner decision), viridis fallback until the licence entry lands — WI-2.431 (#471)
- 10 §10.2.2, WI-1.404 — Metal export via a self-created `VkImage` + `vkExportMetalObjectsEXT`; host Vulkan device ≥ 1.2 with `timelineSemaphore`/`hostQueryReset`, `queue_index` must be 0, held layout `SHADER_READ_ONLY_OPTIMAL`; `handle2` carries the `GLsync` for `GlTexture` — WI-1.404 (#477)
- 10 §10.6.4, WI-1.410 AT1 — B converted inside `set_compare()`; RND-0010 behaviour per mode; SideBySide/Split geometry; difference/divider output on non-sRGB targets; overlay blend on linear intermediates; overlays in Single/Flicker-A only; `region_psnr` readback in `measure()`, finite values unclamped — WI-1.410 (#478)
- 7 §7.6.1, WI-2.159 — `OVT_AOM_SNAPSHOTS` from `INSPECTION_FRAME_SNAPSHOTS`; mvd in `MB_MODE_INFO` under `CONFIG_INSPECTION`; patch 0002 carries the three filter snapshots only (Prediction/Residual and hidden-frame recon to a follow-up part); AT1 every frame, AT2/AT3 on corpus `aom` vectors instead of Argon — WI-2.159 (#480)
- 13 §13.7.1, WI-0.035 — emulator smoke runs `ovt --version` now and `ovt info` once the CLI has it (`OVT_SMOKE_REQUIRE_INFO`) — WI-0.035 (#486)
- 10 §10.3.4, §10.7.5, §10.7.8 — out-of-gamut rule (0.2 % relative tolerance, container peak), band fractions counted per pixel, grey = PQ of CIE Y, §10.7.8 wins over §10.3.4, false colour wins over the gamut overlay, conformance window placed in the viewport, no dithering — WI-4.453 (#490)
- 14 §14.4.5, WI-2.581 — suite driven through `PluginRegistry` until `ovt analyze --plugin aom`; first accounting symbol re-added until the goldens come from the patched oracle; masked layers; IVF/Section 5 only; bench row via WI-0.560 part b — WI-2.581 (#499)
- 9 §9.4.4 step 3 — `ssim_x264` plane accumulation is `float` in x264's order (`ssim_end4` groups of four, `float` plane total, `double(total) / count`); only the per-window division is `double`; a `double` plane mean is not allowed (≈ 1.5e-6 off the unmodified oracle on the Netflix pair) — WI-3.308 (#419, PR #447)
- 10 WI-1.405 AT1 — frame 0 built from `sdr709_ramp.expected.json` through `PictureHost::set_picture()`, reference from a 1:1 `Interop::None` surface, until WI-2.171 — WI-1.405 (#510)

## 1.0.0-rc31 — 2026-11-14

PATCH-level: spec-amendment pass 11 folds in the accepted answers of `spec-question` issues #528 from WI-1.110 part a (H.264 SEI, PR #530), #533 from WI-1.118 part a (AV1 film grain, PR #535) and #529 from WI-1.109 part a (H.264 slice header). Three diagnostic codes are registered and two widened (D2, additive); `parse_slice_header()` takes a `ParameterSets` instead of the not-yet-existing `ActiveSets` (D22 semi-public C++ helper header); no public C header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 7 §7.3.4 rows 7 and 9, §7.9 table, WI-1.110 steps and AT2; `corrupt_conditions.json` — each SEI payload is parsed through a bounded view of the message's own `BitReader` (one reader per `sei_rbsp`, absolute node offsets) instead of a sub-BitReader; `SYN-H264-0031` Warning `"pic_timing SEI without an active SPS; parsed as bytes"` and `SYN-H264-0032` Info `"SEI payload has trailing bytes after its last element"` registered with `not_in_table` reasons; AT2 runs against `CVSE3_Sony_H` (committed golden) instead of `CVSEFDFT3_Sony_E` (`slow`, no golden), clock timestamps from `trace_headers` over crafted NAL units — WI-1.110 (#528)
- 7 §7.3.6 row 27, §7.9 table, WI-1.118 AT2; `corrupt_conditions.json` — the film grain conformance checks of AV1 §6.8.20 (`film_grain_params_ref_idx` not in `ref_frame_idx[]`, `num_y_points` > 14, `num_cb_points`/`num_cr_points` > 10, point values not increasing, 4:2:0 with exactly one chroma list empty) raise `SYN-AV1-0015` and parsing continues with the values as read (point arrays sized by the f(4) range); `load_grain_params` copies every saved element including `apply_grain` but keeps `update_grain` and `film_grain_params_ref_idx` as read; AT2's slot-copy case runs on hand-assembled frame headers (no public vector) — WI-1.118 (#533)
- 7 §7.3.7, §7.9 table, WI-1.109 interface and step 4; `corrupt_conditions.json` — `parse_slice_header(BitReader&, SyntaxBuilder&, const NalHeader&, const ParameterSets&)` with `ParameterSets {pps, sps, subset_sps, on_activate}` owned by WI-1.111's `ActiveSets` (mirrors the H.265 resolution of #391); `SYN-H264-0010` also covers a PPS whose SPS or subset SPS is missing; `slice_header_in_scalable_extension()` stays with WI-4.111, until then SVC/3D-AVC enhancement-layer slices are kept as bytes with Info `SYN-H264-0070` and `parse_slice_header()` throws `SYN-H264-0002` for them — WI-1.109 (#529)

## 1.0.0-rc30 — 2026-11-14

PATCH-level: spec-amendment pass 10 folds in the accepted answer of `spec-question` issue #418 from WI-1.115 (H.265 activation). Two diagnostic codes are registered (D2, additive); no public C header, FlatBuffers schema, plugin ABI or CLI grammar change.

- 7 §7.3.8 H.265 row, §7.9 table; `corrupt_conditions.json` — `SYN-H265-0021` Error `"%s %d changed within a picture"` (VPS/SPS/PPS; new content held back until the next picture, mirrors `SYN-H264-0021`) and `SYN-H265-0022` Warning `"SPS %d refers to missing VPS %d"` (once per SPS generation); `SYN-H265-0022` gets a bit-edit condition (`sps_video_parameter_set_id = 1`), `SYN-H265-0021` a `not_in_table` reason — WI-1.115 (#418)

## 1.0.0-rc29 — 2026-11-14

PATCH-level: spec-amendment pass 9 folds in the accepted answers of `spec-question` issues #495 and #498 from the HM plugin work (WI-4.105 part b, PR #496). No public C header, FlatBuffers schema (`predictor` is already a free string), plugin ABI or CLI grammar change.

- 6 §6.3.1 `MotionVector.predictor` HEVC row; 7 §7.6.4 HM mapping — the `:<source>` suffix is optional: a decoder that does not expose the merge/AMVP candidate's neighbour (HM) writes `merge[<idx>]` / `amvp[<flag>]` and says so in its README; consumers parse the prefix up to `:` — WI-4.105 (#495)
- 6 §6.2.3 — the ±32767 clamp with `MDL-GEN-0003` is exercised by the conformance stream `MVCLIP_A_qualcomm_3` (the sentence "conformance streams never need this" was wrong); rule unchanged — WI-4.105 (#498)

## 1.0.0-rc28 — 2026-11-14

MINOR-level: spec-amendment pass 8 folds in the accepted answers of `spec-question` issues #466 (owner OK 2026-11-14), #473 and #512 (internal to libovt-render), #513 (WI-1.117: new code `SYN-AV1-0015` registered, D2; an additive `parse_frame_header` overload in the semi-public C++ helper header, D22; AT2 oracle substitution listed for the owner's check-in) the #509 review nits, and the corpus placeholder answer #517 (follow-up of #507 and #160; ships with `tests/corpora/manifest.json`, `tests/golden/av1-index.json`, the regenerated `tests/corpora/LICENSES.md` and the one-condition demux sweep change, because `tools/check_fast_subset.py` ties the §14.3.2 names to manifest entries). No public C header, FlatBuffers schema, plugin ABI or CLI grammar change; the `MeasureConfig` setter of #512 item 5 is recorded as a later work item that waits for the owner.

- 10 WI-2.431 step 6 and AT2, WI-4.452 AT3 — the overlay-white 203-nit check reads the `ScRgbLinear16F` (1.0 ± 0.005) and `Pq10` (203 cd/m² ± 1 %) targets in WI-2.431; the literal `M` readout moves to WI-4.452 as its AT3, since `M` does not exist before that work item — WI-2.431, WI-4.452 (#466, owner OK 2026-11-14)
- 10 §10.7.1, §10.7.3, `RND-0070` row, WI-4.452 — `M` at full crop size (`s` only selects the histogram grid); histogram by compute atomics into a storage buffer, no float-blend fallback (`RND-0070` registered but never raised, no compute → no measurements); `RGBA32F (max, sum, min, 0)` reduction targets; HLG `M.hdr.max_luma` = source Lw, `min_luma` = inferred black; `Q.a` filled by WI-4.453 — WI-4.452, WI-4.453 (#473)
- 10 §10.7.6, §10.7.7, §10.7.8 export line, WI-4.454 — scopes are `Rgba16F` log-count textures (`log2(1 + count)`, no `R32F` in `OffscreenFormat`); waveform plots CIE Y in nits or the RGB parade, brightest row at the top, `floor` + clamp; edge clamp/drop rule and black-pixel skip; gamut tables defined (12 values per gamut via XYZ D65, PQ); export LUT `round(255·v/v_max)`; two texture sets per readback slot, synchronous export; CIE locus from colour-science 0.4.7 (BSD-3-Clause, attribution row); `MeasureConfig`/`set_measure_config` deferred to a later WI (public header) with defaults stated — WI-4.454, WI-1.412 (#512)
- 7 §7.3.6 rows 12, 14, 15, §7.3.7, §7.9, WI-1.117 AT2 and notes; `corrupt_conditions.json` — `SYN-AV1-0015` Error for frame size above the sequence maximum, `found_ref` into an empty slot and more than 64 tile columns/rows (parsing continues with the values as read); `parse_frame_header` overload taking `const ObuHeader&` for `buffer_removal_time`'s layer ids; AT2 uses `trace_headers` + §5.9.9 for `av1-1-b8-03-sizeup` (which never enters `frame_size_with_refs`) and hand-assembled bits for `frame_size_with_refs`, `syn_av1_superres_scaled_refs` to follow — WI-1.117 (#513)
- 14 §14.2.4, §14.3.1, §14.3.2; 8 WI-1.213 AT1, WI-4.212 AT1, WI-4.214 AT1 — a test that enumerates the manifest skips `unverified` and absent `manual_download` entries also under `OVT_REQUIRE_CORPORA=1` (a named fixture still fails); the nine entries with no upstream file are deleted (`aom_av1_1_b8_16_intra_only`, `aom_av1c_vs_00`…`03`, `bento4_cenc_subsample`, `bento4_playready`, `bento4_frag_cenc`, `gpac_eac3_atmos`) and their acceptance tests move to `mpegff_video_cenc_128iv` and test-built boxes over `syn_mp4_cenc_cbcs` (oracle substitutions for the owner's check-in); `hdr_hlg_bt2020` is nightly-only (`slow`, `needs-corpus`); the `cta`/`dashif` placeholders stay for the Mini to fill; `av1-1-b8-24-monochrome` exists after all — WI-0.552, WI-1.213, WI-4.212, WI-4.214 (#517)
- 6 §6.8.1, `CHANGELOG.md` rc27 header — `canonicalize()` learns the fixed-type palette rule in the #493 follow-up; issue count corrected to twenty-four — WI-0.088 (#509 review nits)

## 1.0.0-rc27 — 2026-11-14

MINOR-level: spec-amendment pass 7 folds in the accepted answers of twenty-four `spec-question` issues raised by work items in flight (#415, #416, #417, #419, #421, #425, #426, #429, #430, #432, #435, #436, #437, #442, #443, #444, #457, #460, #461 points 1–4, #465, #467, #469, #488, #493) and the WI-1.119 frame-count oracle change ruled in the #453 review. New diagnostic codes are registered (D2): `SYN-AV1-0103`, `CNT-HLS-0001`..`CNT-HLS-0010`. No public C header, FlatBuffers schema, plugin ABI or CLI grammar change (the `ovt_jni_*` lines are internal glue, §13.4.4; `docs/spec/schemas/ovtproj.schema.json` gains two optional keys). Acceptance-test wording changes listed for the owner's check-in (oracle substitutions, not narrowings): WI-3.308 AT1 (#419), WI-1.570 AT1 (#437), WI-1.119 step 4/AT1 (#453 review); WI-2.484 AT1 (#457) and the WI-4.211 corpus source (#429) were approved or are substance-preserving. WI-A.450 AT3 (#444) is a narrowing the owner approved on 2026-11-14 ("OK all four"), and the exemption of the HM plugin from the §0.6.2 never-crash rule (#442) was approved by the owner on 2026-11-14 ("OK HM exemption"); both are folded. Nothing is left waiting for the owner.

- 6 §6.9 V-032, WI-0.088, WI-0.094 — V-032 is a Warning on buffers written by a newer schema minor (vtables longer than the validator knows); `fuzz_json_import.cpp` and the `to_json` fuzz call move to WI-0.088; WI-0.094 step 2 asserts through the object-API rebuild, `canonicalize()` assertions guarded until WI-0.085 — WI-0.085, WI-0.086, WI-0.088, WI-0.094 (#435)
- 6 §6.8.1, WI-0.088; 12 §12.1.4; 14 §14.3 — JSON export is OVT's own reflection printer in the `GenerateText` layout over a verified buffer (not `GenerateText`); shortest round-trip decimals in ECMAScript layout, `nan`/`inf` tokens quoted with `strict_numbers` (the CLI always sets it), 64-bit integers beyond 2^53 as strings, odd `bool` bytes as integers, absent fields omitted and empty vectors `[]`; unexpandable nested buffers (unknown type stays bytes, failing verifier throws, fixed-type palettes throw); non-UTF-8 strings throw; importer uses `Parser::Deserialize`, returns the canonical buffer, writes the file identifier for root types only; goldens `tiny16_hevc.index.json`, `tiny_metrics.json`; fuzz targets `fuzz_json_import`/`fuzz_json_export`; `fbs_to_jsonschema.py` `<field>_decoded` follow-up noted — WI-0.088, WI-1.505, WI-2.521 (#493)
- 7 §7.3.10.4, §7.9.3 — `SYN-AV1-0103` Info "order hints disabled; poc = decode_index", once per frame; `corrupt_conditions.json` `not_in_table` reason — WI-1.119 (#426)
- 7 WI-1.119 step 4, AT1 — frame count vs FFmpeg `trace_headers` (`OBU_FRAME` + `OBU_FRAME_HEADER`) and shown frames vs `aomdec --summary` instead of libaom `inspect`, which misses `show_existing_frame` headers and needs `CONFIG_INSPECTION=1` that CI lacks; `inspect` optional manual oracle; expected counts 5/4 and 4/4 — WI-1.119 (#453 review ruling, #488)
- 8 §8.2.5, §8.2.8 — `Field` has no `derived` member: `svalue` carries derived/enum text for non-`String` kinds, array elements are children named `<name>[<index>]`, descriptors are not stored; no schema change — WI-1.202 (#415)
- 8 §8.5, WI-4.209, 17 OI-16 — `CNT-HLS-0001`..`0010` parse-level codes; HLS `Manifest` mapping (one period, adaptation set per media type, timescale 1 000 000, `start_time` running sum, `number` from `#EXT-X-MEDIA-SEQUENCE`, `#EXT-X-MAP` as `is_init`, `#EXT-X-KEY` as distinct keys) — WI-4.209 (#416)
- 8 §8.6.7, WI-4.211; 14 §14.3.3 — bmx is BSD-3-Clause; recipe 77 `syn_mxf_op1a_xdcam` (alias `op1a_xdcam.mxf`) replaces the sourceless corpus file in AT1 — WI-4.211, WI-0.553 (#429)
- 9 §9.4.4, §9.4.6, WI-3.308 — `sha256_match` defined by sample equality (no digest computed); `identity` outputs/options/`finish` without `frame`; `VQ-DIFF-0001` through the `DiagSink` hook; `ssim_x264` `count == 0` → `OVT_E_INVALID_ARG`, `planes` default `["y"]`, window-centre map attribution; AT1 oracle = synthetic 10-bit pairs of `run_x264_ssim.py synth` — WI-3.308, WI-3.311, WI-3.316 (#419)
- 10 §10.4.3, WI-A.400; 13 §13.4.4, WI-0.051, WI-0.052 — `SurfaceView` at default z-order below the Qt UI (chapter 4 wins; no `setZOrderMediaOverlay`); `RANGE_FULL` for the PQ dataspace; SDR surfaces `ADATASPACE_BT709`, log name `SRGB`; `setDesiredHdrHeadroom` is API 35, `hdrSdrRatio` forwarding API 34+; dataspace set before and after `eglCreateWindowSurface`; JNI lines `ovt_jni_set_display_caps`, `ovt_jni_file_size`, `ovt_jni_info_json`; WI-0.051 overlay JSON built from the C API until WI-1.500 — WI-0.051, WI-0.052, WI-A.400, WI-4.458 (#436, #417)
- 11 §11.3.17, `schemas/ovtproj.schema.json` — `N`/`Shift+N` in ascending `decode_index` wrapping; `decode_index` alone until WI-2.480; box anchors via `boxRequested(path)`; optional `bit_offset`/`bit_length` on field anchors — WI-2.487 (#421)
- 11 WI-2.484 AT1 — in-memory `StreamIndex` of `syn_h265_bpyramid`'s shape until the H.265 indexer and a GUI corpus loader exist — WI-2.484 (#457, owner OK 2026-11-14)
- 9, 10, 11, 14 Produces lines — Android Kotlin paths `org/ovt/` → `org/openvideotools/studio/` (backbone D5 wins) — WI-A.400, WI-A.401, WI-A.450, WI-A.452, WI-A.454, WI-A.455, WI-1.577, WI-3.318, WI-4.458 (#443)
- 13 §13.5.2 — `fix_rpaths.py --fix`, then `strip.sh`, then `fix_rpaths.py` verifying the final bytes; bundle notices for shipping targets only (`license_gate.py --only-targets`) — WI-0.060 (#425)
- 13 §13.7.1, WI-0.033 — `fuzz-smoke` gate over `fuzz-smoke-shard` × 4 with canary input; `fuzz-nightly` shards, `-merge=1`, staged artefact; separate `fuzz-corpus-pr` job with the write permissions and `tools/fuzz_corpus_pr.py` limits — WI-0.033, WI-0.557 (#430)
- 14 §14.4.0, WI-1.570 — `units` golden family (per FFmpeg packet, `ffprobe -show_packets` + `trace_headers` types, `gen_units.py`); AT1 per access unit plus per-NAL sizes against `ref_annexb.py`; `MP4Box -dnal` half moves to WI-1.571 — WI-1.570, WI-1.571 (#437)
- 11 WI-A.450 AT3 — same live native session handle and unchanged `OvtSession.openCount` after Activity recreation; the `source_hash` comparison moves to the WI that adds the index API — WI-A.450 (#444, owner OK 2026-11-14)
- 0 §0.6.2, 7 §7.6.4 — `ovt-plugin-hm` is exempt from the never-crash rule (oracle for conformant streams, never default, CLI/GUI warning, no fuzz target; out-of-process HM is a possible follow-up WI); HM's `printf` redirected to stderr by a forced-include compile flag, not a patch; `Pel` is a 32-bit `Int` with `RExt__HIGH_BIT_DEPTH_SUPPORT=1` — WI-4.104, WI-4.105 (#442, owner OK 2026-11-14)
- 7 §7.6.2 — de265 mapping: CU `level = 2` (tree depth, chapter 6 wins); tile scan and tile index from the new patch-0001 getters `de265_internals_get_CTB_addr_ts`/`_tile_id`, `Tile` partitions after the slice-segment partitions; `grid.cbf` bit 0 = `cbf_luma` and `rqt_root_cbf` 1/255 until patch 0002; `HevcFilterParams` per-slice-segment vectors only — WI-2.164, WI-2.165 (#461 points 1–4; point 5 waits for an oracle or the owner)
- 9 §9.5.3, WI-3.309 AT5 — libvmaf's integer VIF extractor is named `vif` (`integer_vif` is a provided-feature name only); `vif` outputs fixed to `integer_vif_scale0..3` (float values renamed on export); `cambi` NoReference only, `full_ref=true` → `OVT_E_UNSUPPORTED`; `vmaf_psnr` has no `finish` score (no APSNR getter), export takes `apsnr_*` from OVT `psnr`; feature ids need no chunk overlap — WI-3.309, WI-3.310 (#460)
- 10 §10.6.1, WI-1.408 — plane views: the plane is declared with three components mapped to R, G, B and the `PL_HOOK_RGB_INPUT` hook (texture input) replicates Y and normalises the bit depth itself; U/V always full range; `raw_code_values` turns dithering off; the U/V tint is deferred to a later work item (public header) — WI-1.408 (#465)
- 10 §10.9.2 items 4 and 6 — one comparison rule for every 8-bit render golden: a pixel differs when any channel is more than 2 codes off, at most 0.1 % differing pixels, tighter local assertions allowed; goldens in `tests/golden/render/<name>.png`, rewritten by `OVT_UPDATE_GOLDEN=1`, read and written by `render/tests/png_io.h` (stored-deflate PNG, no zlib until WI-1.412) — WI-1.408, WI-2.431, WI-2.432–WI-2.436 (#469, #465)
- 10 WI-2.431 notes — the overlay layer holds premultiplied colour (straight-alpha fragments blended "over" into a transparent layer), `overlay.repr.alpha = PL_ALPHA_PREMULTIPLIED`, §10.5 unchanged — WI-2.431 (#467)
- 14 §14.3.2, `tests/golden/av1-index.json` — the slow-moved list states the fast size after #507 (279.0 MB) and keeps `ytugc_clip02`'s figures with it; the `av1-index.json` skip entry of the deleted Annex B id goes — WI-0.552 (#508 review nits)
- 15 §15.4.2 — targets under a `tests`/`test` directory need no `[targets]` row (own licence and link graph still checked) — WI-0.032 (#432)

## 1.0.0-rc26 — 2026-11-14

PATCH-level corpus bookkeeping (#507, follow-up of #160): the five `tests/corpora/manifest.json` ITU entries that returned 404 at their origin are replaced by the real streams, the AV1 Annex B fixture that never existed is dropped, and the hashes of the three remaining `unverified` ITU entries are recorded. Nothing that passed before changes: none of the old ids was ever fetchable. Ships with the manifest, `tests/golden/h26x-index.json` and `tools/tests/test_manifest_add.py` in one PR, because `tools/check_fast_subset.py` ties the §14.3.2 names to manifest entries. No public interface change.

- 14 §14.3.2 — `jvt`: `src19td.IBP.264` and `CVFC1_SVA_C` leave the list (`CVFC1_Sony_C` takes the `h264-ps-golden` tag; `h264-slice-golden` is 38); `ALPHACONFORMANCEG` moves to `slow` (29 MB zip, over the `fast` budget); `jctvc`: `DBLK_A_SONY_4` → `DBLK_A_SONY_3`, `INITQP_B_Sony_1` → `INITQP_B_Main10_Sony_1`, `LTRPSPS_A_FJ_1` → `LTRPSPS_A_Qualcomm_1`; `aom`: `av1-1-b8-01-size-16x16-annexb` removed, `syn_av1_annexb` (recipe 18) is the Annex B fixture — WI-0.552, WI-1.108, WI-1.109, WI-2.164 (#507, #160)
- 4 FR lines 288 and 342, 7 WI-1.108 Produces — the same id renames — WI-1.108, WI-2.164 (#507)

## 1.0.0-rc25 — 2026-11-14

MINOR-level: spec-amendment pass 6 folds in the accepted answers of `spec-question` issues #394 (libvmaf host, ruled 2026-11-13), #407 (SSIM, Reviewer A), #408 (AV1 accounting, ruled 2026-11-14), #402 (timeline arrows, Reviewer A), two follow-up rulings on the closed #323 (box walker) and the acceptance-test changes of #391 point 4 and #395 point 6 that the owner approved on 2026-11-13. One new diagnostic code is registered (D2: `CNT-0111`). No public header, schema or CLI grammar change; the `finish` doc comment in `core/include/ovt/abi/metric_v1.h` ("optional sequence-level FrameScore") is unchanged and rides the next comment-only header batch (owner's check-in list). Acceptance-test wording changes listed for the owner's check-in: WI-2.157 AT2 (oracle = libaom `Accounting` records + inspect.c printing rule, #408; stricter, not narrower) and the test-stream swap to `av1-1-b8-22-svc-L1T2` (#408 point 4).

- 9 §9.2.2 rule 3 — a plugin whose score of frame `t` needs frame `t+1` emits it on the next `score` call and the last one from `finish`; a `finish` `FrameScore` with `frame` present is a late per-frame score, one without `frame` is the sequence-level score; libvmaf ids have no sequence-level score — WI-3.300, WI-3.309 (#394 point 2)
- 9 §9.2.3, §9.5.2, WI-3.309 step 6 — libvmaf chunk overlap is `lookbehind = 1`, `lookahead = 1` with both overlap scores discarded, never shifted (`integer_motion2(0) = 0` per context makes a one-frame lookbehind insufficient); `metrics_vmaf_chunking_identity` on 1/2/3/5/8 chunks — WI-3.309 (#394 point 1)
- 9 §9.5.2 — `VmafConfiguration.n_threads = 0` per context, parallelism from OVT's chunks; the `clamp(threads / chunks, 1, 8)` rule is dropped; short clips use fewer threads than requested and a missed §14.9.3 budget is fixed through the chunk formula; `n_subsample = spec.subsample` stays (1 until the job wires `subsample` through) — WI-3.309 (#394 point 3)
- 9 §9.5.3 — libvmaf ids are function tables internal to libovt-core registered through `PluginRegistry::register_builtin`, not exported `ovt_metric_vmaf_<id>()` symbols — WI-3.309 (#394)
- 9 §9.5.4 — the `VmafPicture` copy is clipped to libvmaf's `w >> 1` × `h >> 1` chroma planes, dropping the last chroma column/row of odd-sized pictures as the `vmaf` CLI does — WI-3.309 (#394)
- 9 §9.6.5 — UVQ's `finish` result is marked as the sequence-level `FrameScore` (`frame` absent) per the §9.2.2 rule 3 convention — WI-3.312 (#394)
- 9 §9.4.3, §9.4.7, WI-3.307 — `border = "libvmaf"` (default) is libvmaf's down-scale by `f = max(1, round(min(W,H)/256))` plus a valid 11-tap convolution with libvmaf's window table and `L = 255` constants; `"valid"` is full-resolution Wang; `descriptor.version = "ssim 1.0 border=libvmaf"`; `planes` default `["y"]` with NaN for planes not computed; no `finish` score; map blocks without a window centre hold NaN — WI-3.307 (#407)
- 6 §6.8.3, 7 §7.6.1, §7.7.5, WI-2.157 — `inspect` prints the context marker instead of the first record of each context (OVT writes every triple; comparison per `(x4,y4,id)` through inspect.c's rule); frame-level and out-of-grid accounting records are left out of `symbols[]` and counted in `Block[0].bits_x8` (V-024 holds); padding leaves `bits_x8 = 0`; the tile-group count decides `DEC-AV1-0002`, `Block.bits_x8` kept, `grid.bits_x8` cleared, no byte-count comparison; multi-tile-group vector `av1-1-b8-22-svc-L1T2`; WI-2.157 step 5 and AT2 reworded — WI-2.157, WI-2.161, WI-0.090 (#408)
- 11 §11.3.1 — timeline arrows from `declared_refs` are drawn as L0, solid, until the index carries list membership — WI-1.455 part c (#402)
- 8 §8.2.3, §8.5, §8.9.3 — the step 2.6 `size < 8` recovery excludes `uuid` (`CNT-0106`, break; `CNT-0107` for `8 ≤ size < header_length + 16`); node bound of 1 000 000 `BoxNode`s per walk with the new `CNT-0111` and trailing-bytes nodes; the bound test runs in memory — WI-1.201, WI-1.224 (#323 follow-ups)
- 7 WI-1.113 AT2 — RPS compared with the committed gstparse goldens (IDR + 5 pictures); the 8-picture HM comparison is WI-1.572's — WI-1.113 (#391 point 4, owner OK 2026-11-13)
- 7 WI-4.102 step 4, AT2 — slot-level `ref0` check (`L0[ref_idx_l0]` equals JM; POC check moves to #253's WI); JM comparison on the 17 streams with goldens — WI-4.102 (#395 point 6, owner OK 2026-11-13)

## 1.0.0-rc24 — 2026-11-13

MINOR-level: spec-amendment pass 5 folds in the accepted answers of five new `spec-question` issues (#385, #388, #389, #391 points 1–3, #395 points 1–5), the three public-header rulings pass 4 left open (#209 item 4 `ovt_log_write`, #366 item 3 `raw_format == NULL`, #318 no `Pool` export) and the WI-0.089 AT3 rewording. New diagnostic codes are registered (D2: `SYN-H265-0011`, `SYN-H265-0061`, `DEC-AV1-0001`, `DEC-AV1-0002`). Public-header text changes (listed for the owner's check-in): the additive `ovt_log_write` declaration in §12.3.4, the `raw_format` NULL semantics comment in §12.3.7, the `plane()` `*size` comment in `core/include/ovt/abi/analysis_decoder_v1.h`, and the `PpsTable` signature in §7.3.7 (`ovt/cxx`). No schema or CLI grammar change.

- 7 §7.3.4 rows 2–3 — `pic_width_in_mbs_minus1`, `pic_height_in_map_units_minus1` ≤ 65535 (arithmetic-safety bound, `uint64` derived values); `delta_scale` se −128..127; violations `SYN-H264-0002` — WI-1.108 (#388)
- 7 §7.3.7, §7.9.3 — H.265 `parse_slice_segment_header` takes `const PpsTable&` (declared in `ovt/cxx/syntax/h265/slice_segment_header.hpp`); `SYN-H265-0011` missing PPS; `SYN-H265-0061` dependent segment without a preceding independent one; `corrupt_conditions.json` `not_in_table` reasons — WI-1.113, WI-1.115 (#391 points 1–3; point 4 waits for the owner)
- 7 §7.6.1, §7.9.5, WI-2.158 — film-grain note is the Info `Diagnostic` `DEC-AV1-0001` "film grain present (not applied)" (§7.6.1/§6.6.1 rule 5 win over the stale step text); accounting note is `DEC-AV1-0002`; in-place libaom strides with `plane()` `*size = stride_bytes × (height − 1) + width × sample_bytes` (comment in `analysis_decoder_v1.h`) — WI-2.157, WI-2.158 (#389)
- 7 §7.6.3 — I_16x16 `tx_log2 = 2` (V-027 allows (2, 3, 255)); interim `mb_field_decoding_flag` 0/1 on interlaced frames until WI-4.110; `P_8x8ref0` reported as `P_8x8`; slice type inferred from MBs; per-picture ref slots until #253 — WI-4.102 (#395 points 1–5; point 6 waits for the owner)
- 8 §8.6.6, 12 §12.3.7 — `ovt_container_open_format(…, "raw", NULL, …)` runs the sidecar/heuristics `resolve()`; no `@<header_bytes>` suffix — WI-1.229, WI-1.511 (#366 item 3, ruling 2026-11-13)
- 9 §9.4.2, §9.4.7, WI-3.306 — fixed 8-entry `psnr` layout `[y, u, v, jvet, ffmpeg_avg, mse_y, mse_u, mse_v]` with NaN for absent/unselected planes, `finish` `[apsnr_y, apsnr_u, apsnr_v, apsnr_jvet]`; `min(…, psnr_max)` clipping on every frame incl. `ffmpeg_avg` (FFmpeg oracle may differ near-lossless); NaN → JSON `null` / empty CSV cell; `MapSink` seam until WI-3.316; `map_blob_id` names the first selected component — WI-3.306, WI-3.312, WI-3.316 (#385)
- 10 §10.10, WI-2.430, 12 §12.3.4 — additive `ovt_log_write(level, module, code, msg)` in `ovt/log.h` as the emit entry point for separate libraries and plugins (#209 item 4, ruling 2026-11-13); `ovt::jobs::Pool` stays unexported, `std::thread` chunks final (#318 closed) — WI-1.400, WI-1.512, WI-2.430
- 6 WI-0.089, `docs/acceptance/wi/WI-0.089.md` — AT3 reworded to the YUView 2.14 run on the Mac Mini (plain file arguments, `tiny16_16x16.yuv`, no exit code, screenshot); the manual record filled in — WI-0.089 (#233 item 5)

## 1.0.0-rc23 — 2026-11-13

MINOR-level: spec-amendment pass 4 folds in the accepted answers of 28 `spec-question` issues on chapters 8, 9, 10 and 11 (plus the chapter 0, 4, 6 and 14 sentences they touch). New diagnostic codes are registered (D2: `CNT-OBU-0003`, `CNT-OBU-0004`, `CNT-DASH-0001`…`0009`); D11 and §9.6/§14.4.14 move the UVQ reference to the pinned PyTorch google/uvq (`c204ecc0`, UVQ 1.5 default) with a `torch.onnx.export` path; no schema or CLI grammar change; the public-header questions of #209 item 4 (`ovt_log_write`), #318 (`ovt::jobs::Pool` export) and #366 item 3 (raw header offset in the C API) stay open for the owner.

- 8 §8.2.3, §8.2.5, §8.9.3, WI-1.201 — four-escape fourcc display form; a trailing-bytes node on every walk stop; box-relative spans on `BoxNode`, file-relative for tree-level findings, `CNT-0105` on the parent, `CNT-0003` on `moov`; 13 broken files committed under CC0, the truncation sweep in memory; registry stand-in until WI-1.203 — WI-1.201 (#323)
- 8 §8.2.4, §8.9.2, 14 WI-0.564 — `header_length` excludes FullBox bytes, the sample-entry fixed part and `uuid` `usertype`; mp4box.js `hdr_size` normalised (−4/−8/−16) by `mp4boxjs.py`; WI-0.564 AT1 runs over every fetchable `fast` ISOBMFF entry; oracle limits listed in `KNOWN_DIFFS.md` — WI-0.555, WI-0.564 (#134, #226)
- 8 §8.5, WI-1.200 — `diag_codes.inc` X-macro gains a fifth `spec_ref` column; `CNT-DASH-` family; `ovt_File` forward-declared and defined internally by WI-1.200; `ovt_container_list_diagnostics` unsupported until the `DiagnosticRegistry` table lands — WI-1.200 (#138, #349)
- 8 §8.6.1 — Annex B sniff returns a heuristic codec guess (`H264`/`H265`/`Ambiguous`), resolved by the stream reader — WI-1.200 (#138)
- 8 §8.6.2, WI-1.225 — `header_size < 32` ignored; partial frame header → `CNT-IVF-0003`; zero timebase → `timescale 0`; last-sample duration; `is_sync` by a minimal OBU/VP9/VP8 walk; AT1 `offset == pos + 12`; C entry points wait for WI-1.217 — WI-1.225 (#280)
- 8 §8.6.3 — empty NAL not emitted; `CNT-ESB-0004` for SPS/PPS/VPS/AUD only; `CNT-ESB-0002` counting rule; `CNT-ESB-0001` for garbage after a boundary — WI-1.226 (#278)
- 8 §8.5, §8.6.4 — `CNT-OBU-0003` (length overrun, clamped) and `CNT-OBU-0004` (malformed header/leb128/length, incl. `obu_length` 0) — WI-1.227 (#279)
- 8 §8.6.6, 4 FR-CNT-014, WI-1.229 — ranking prefers the larger frame size among `frame_count ≥ 2`; packed 4:2:2 names deferred; C API parses the explicit string only, `resolve()` carries sidecar/heuristics/overrides; small defaults (chroma_format, LE `p0xx`, H.273 2, `dts = i × fps_den`); header offset in the C API left to the owner — WI-1.229 (#366)
- 8 §8.6.7, WI-4.204 — MPEG-TS resync rule, 188/192/204 phase detection and the M2TS prefix, `MPTS`/`TSPK`/`ADPT` tree, continuity-counter rule, per-PID statistics internal until WI-4.207, 10 000-entry diagnostics cap — WI-4.204 (#337)
- 8 §8.7.1 — `ovt::demux::Status = ovt::Result<void>`; `read_packet()` returns `Result<std::optional<Packet>>`, `nullopt` = end of stream — WI-1.230 (#316)
- 8 §8.7.3, §8.7.4, WI-1.231 — `scratch` holds only the rewritten last OBU and `unit_bytes()` serves it; `temporal_delimiters_expected` parameter; LengthPrefixed edge cases → `CNT-9001`; `UnitSpan` defined in `demux/unit_split.h`; `tools/extract_samples.py` walks `stsz/stsc/stco/avcC/hvcC` itself (no MP4Box) — WI-1.231 (#338)
- 8 WI-4.208, 6 §6.4 — injected `SidxResolver` callback, `CNT-DASH-0003` without one; `ManifestPeriod.start/duration` in milliseconds; template `start_time` rule — WI-4.208 (#349)
- 6 §6.6.2 — each open stream owns its `PictureStore`; `blob_id`s of two streams never collide — WI-0.087, WI-2.151 (#157)
- 9 FR-VQ-009, FR-VQ-010 (and the chapter 4 copy), §9.6.1–§9.6.5, WI-3.314, 0 D11, 14 §14.4.14 — map/label outputs qualified to model versions that produce them; google/uvq pinned at `c204ecc0` (PyTorch, UVQ 1.5 default: ContentNet/DistortionNet/AggregationNet, `values = [mos]`, no maps or labels; 1.0 keeps the seven values, grid maps and YouTube-8M labels); `torch.onnx.export` opset 17 replaces tf2onnx; `uvq_inference.py --model_version` oracle; swscale bicubic resize (1.5 stretches to 1920×1080, 1.0 letterboxes 1280×720 then bilinear 496×496), `fps=…:round=up` sampling, `F = 1`/`F = 5`, black-frame padding; additive manifest keys; release upload is the owner's — WI-3.314, WI-3.315, WI-0.554, WI-0.565 (#47, #246)
- 9 §9.2.4 — resolved `NormalizationConfig` form: defaults/consts expanded, objects materialised, nullable → `null`, other default-less properties absent — WI-3.300 (#290)
- 9 WI-3.3xx AT2 — x264 reconstruction encoded with `--bframes 0` — (#306)
- 10 §10.1.3, §10.2.1, §10.2.5, §10.2.7, §10.4.5, §10.10, WI-1.400 — `render_api.h` with `OVT_RENDER_API`; `"ovt_model_generated.h"` include; `set_frame()` stays `void`, `RND-0001` via `last_error()`; `build(buf, size, …)` verifying overload; explicit heatmap ranges linear in natural units; log codes reach stderr/`last_error()` until an exported `ovt_log_write` exists (owner) — WI-1.400, WI-1.401, WI-2.430 (#209, #317)
- 10 §10.3.3, §10.10, WI-1.402 — `RND-0020` only for codes outside the tables, transfer 11/12 and ICtCp with a non-PQ/HLG transfer (→ PQ); codes 0/2 silent; notices returned by the pure functions — WI-1.402 (#237)
- 10 §10.5.1, WI-2.430 — only `Slice`/`Tile` rects are partition boundaries, shared edges once; 4 chunks on `std::thread` workers (`ovt::jobs::Pool` not exported; owner) — WI-2.430 (#317, #318)
- 11 §11.2.2, WI-1.451 — 17 panel ids; `Layout.leftSize/rightSize/bottomSize`; preset slash = stacked groups with fractions; `layouts.json` `{"layouts_version": 1, "current": …}`; View ▸ Reset Layout — WI-1.451 (#229)
- 11 §11.2.5, WI-1.450 — settings directory resolved from `GenericConfigLocation`/`GenericDataLocation`/`AppDataLocation` + `/ovt`, not `AppConfigLocation`; `recent_files.json` — WI-1.450, WI-1.454 (#117, #243)
- 11 §11.3.1, WI-1.455 — range = inclusive positions in the current x order; Δpts includes the last frame's presentation distance; hatch and GOP labels in part c, 55 % opacity in part b — WI-1.455 (#240, #257)
- 11 §11.4.3, WI-1.466 — action ids `action.<menu id>`; example `action.navigate.next` → `J`; whole-file, same-scope conflict rule — WI-1.466 (#222)
- 11 §11.7, §11.8, WI-1.454 — `GUI-RAW-0001` expected size rule; Open-as roles; Welcome sample streams (≤ 5 `fast` entries, `OVT_CORPORA_MANIFEST`, consent dialog, `sampleConsented`); core hookup via `fileOpened`; file chooser follow-up — WI-1.454, WI-1.464 (#243, #309)
- 11 WI-1.452 — `SelectionIndex` interface and app-side struct mirrors; sample span from the adapter; `setChainLength`; EPB test alternative until the golden exists — WI-1.452 (#219)
- 11 WI-1.453 — `DiagnosticsModel::NavigationSink`; `DiagnosticLocation`; jobs over the C `ovt_Job` API with an own `QThreadPool` — WI-1.453 (#137)

## 1.0.0-rc22 — 2026-11-13

MINOR-level: spec-amendment pass 3 folds in the accepted answers of 22 `spec-question` issues on chapters 6 and 12 (plus the chapter 0, 4, 7, 13 and 14 sentences they touch) and three review follow-ups. New diagnostic codes are registered (D2: `MDL-CSV-0001`…`0004`, `CLI-0010`, `CLI-0011`); the public-header text of §12.3.4 and §12.3.14 is aligned with the merged `ovt/log.h` and `ovt/cache.h`; no schema or CLI grammar change.

- 6 §6.3.3 — nested buffers are built with `ForceVectorAlignment(size, 1, nested.GetBufferMinAlignment())`; `ext_as` verifies with nested-relative alignment — WI-0.084, WI-0.085 (#98)
- 6 §6.6.2, §6.9 V-023 — plugins emit the plugin-local `decode-index/stage/plane` form; the host prefixes the source hash; V-023 applies to host-stored records; `tb-` ids have no leading zeros — WI-2.151, WI-2.155, WI-2.163 (#250, #98)
- 6 §6.6.3, WI-0.087 — `PlaneBlob`; pin per frame; evictions count frames; `OVT_E_NOMEM` only under the byte cap; 0.6 × cap trim; `hard_cap_bytes` default 2 GiB; `adopt` keeps the stride; `ovt/color.h` created by WI-0.087 — WI-0.087 (#157, #156)
- 6 §6.7.1, §6.7.3, §6.7.4, 12 §12.3.14 — `reports/<kind>.fb.zst`; I3 uses `ovt::model::kModelSchemaMajor`; `reports/` evicted after `maps/` — WI-0.091, WI-0.092 (#288, #80)
- 6 §6.7.3, §6.7.4, WI-0.092 — `Cache::open_entry(hash, codec, SelectedPlugin)` applies I1–I7, `Cache::entry()` and the C object API stay raw; every eviction step targets 0.9 × cap; `MDL-CCH-0002` once per `Cache`; cache state shared per root per process; AT3 arithmetic — WI-0.092 (#295, #296; PR #301 review)
- 6 §6.8.1, 12 §12.1.4, WI-1.501 — `[ubyte]` as arrays of numbers, hash-like fields (real `.fbs` names) as hex, the five nested fields replaced in place; schema generator rules; AT1 skip rule and permissive `result` for free-form commands — WI-0.088, WI-1.501 (#285, #286)
- 6 §6.8.2, §6.9.1, WI-0.089, 14 WI-2.584 — example QP row 33; `MDL-CSV-0001`…`0004`; importer size limits; exporter choices (a)–(e); own CC0 sample CSVs; AT3 and the manual YUView step recorded as pending; `v1.2` in chapter 14 — WI-0.089 (#233)
- 6 §6.8.3, WI-0.090 — luma TXBs only; `tileCols`/`tileRows` rounded up; `AomJsonOptions::ovt_version`; AT1 without accounting keys — WI-0.090 (#269)
- 6 §6.9 — V-001 requires `OVTA` (plain or size-prefixed); V-002 HEVC multiple of 8; V-011 grid leaf has no child of any listed kind; 64 violations per rule cap; V-032 canonical form = object API `Pack` layout — WI-0.085, WI-0.086 (#311, #175, #271)
- 6 §6.10, WI-0.093 — `edge_flags_v = [10]`, bin `128+33`, chroma QPs per Table 8-10, `data_bit_offset = 32` in the fixture; fixtures stored not size-prefixed; `Mv` is (row, col); inspect.json details; two-part delivery — WI-0.093 (#164)
- 6 WI-0.080, WI-0.083, 13 WI-0.003 — secondary roots verify with `Verifier::VerifyBuffer<T>(id)`; `schema_version.hpp` plain header in `ovt::model`, `bfbs_resources.cpp` committed with generated `.inc` includes; `--gen-name-strings` in every flatc flag list — WI-0.080, WI-0.083 (#35, #80, #98)
- 6 WI-0.084 — `BlobIdParts`, `mv_to_neutral_checked`, `mv_from_neutral` throws, `label_for` fields and golden key, `leaf_at` rule — WI-0.084 (#98)
- 6 WI-0.085 — no `CopyTable`; structural diff reports every difference in field-id order; AT2 wording — WI-0.085 (#271)
- 6 WI-0.086, 12 §12.2.4, §12.2.8, §12.3.8 — violations are `MDL-VAL-0nnn` with the message beginning `V-nnn`; hash-less overload; `validate_metrics_result` later — WI-0.086 (#311)
- 12 §12.1.2, §12.1.3, §12.2.15, 4 FR-CLI-003 — `--time` footer on stderr for `fb`; `CLI-0010`, `CLI-0011`; CLI-0001 coverage and did-you-mean; usage errors always one human line; `--version` formats; `completion` ignores the TTY default; alias pairs; log-level precedence and JSON log names; `--progress` step; CSV number rules; `--plugin-dir` replaces `OVT_PLUGIN_PATH`; `$schema` at `ovt.dev` — WI-1.500 (#100, #101)
- 12 §12.2.13, §12.3.14 — kinds of `cache list`/`clear --kind`; hits/misses are process-lifetime; `--source` unsupported until WI-1.121; `ovt_cache_enabled()`, `ovt_cache_max_bytes()`; `set_max_bytes(0)` keeps the stored cap — WI-0.091, WI-0.092, WI-1.509 (#297, #300; PR #294 review)
- 12 §12.3.1, §12.3.9, 0 §0.6.1 — by-value embedded structs are frozen; §12.3.9 layouts authoritative, backbone aligned; `ovt_picture_ref/release` to the first decoder WI — WI-0.087 (#156)
- 12 §12.3.4, 7 §7.1.6 — silent default logger; `Level::Fatal`/`Off`; `OVT_LOG_*` C macros; `OVT_LOG_CODE`; `format_line()`/`stderr_sink()` — WI-1.512 (#69)
- 12 WI-1.500 — cancel hook, `JsonWriter` result callback, `ProgressReporter`; wiring by WI-1.502/WI-1.505 — WI-1.500 (#100)
- 7 §7.3.2 — `set_enum` turns a `UInt` node into `Enum` — WI-1.106 (#97; PR #102 review)
- 7 §7.6.1 — libaom built with `-DCONFIG_SVT_AV1=0` (owner, 2026-11-08) — WI-2.154

## 1.0.0-rc21 — 2026-11-12

MINOR-level: spec-amendment pass 2 folds in the accepted answers of 32 `spec-question` issues on chapter 7 (plus the chapter 0, 4, 6 and 12 sentences they touch). New diagnostic codes are registered (D2); no public C header, schema or CLI grammar changes — the §0.6.2 comments are aligned with the merged ABI header.

- 7 §7.2.4 — `BR-0011` for `me(v)` codeNum outside Table 9-4; `BR-0006` also for `trailing_bits(0)` and `me(v)` with `chroma_array_type > 3`; `nb_bits > bits_left()` is `BR-0001` — WI-1.102, WI-1.103 (#67, #85)
- 7 §7.2.2 — `unread_bytes_after_trailing()` returns `bits_left() / 8` — WI-1.102 (#68)
- 7 §7.2.5, §7.9.3 — `SYN-GEN-0002` is raised by the unit parser from `epb_positions`; `rbsp_from_nal` throws `std::length_error` over 4 GiB — WI-1.104 (#76)
- 7 §7.3.11 — Dolby oriented code is `0x00000800` u(32); provider code read for every country with a table row; HDR10+ `application_version > 1` falls through; HDR Vivid oriented code `0x0005` (owner, 2026-11-05) — WI-1.120 (#89)
- 7 §7.7.1 — CBS AV1 positions count from the OBU header; `trace_diff.py` subtracts the header as §14.4.1 does — WI-1.126, WI-0.555 (#94)
- 7 §7.3.2, WI-1.106 — `ovt::syntax::Severity` declared in `syntax_builder.hpp`; `SyntaxNodeBuffer` defined in `core/src/syntax/common/`; root node `unit`, builder behaviour details — WI-1.106 (#96, #97)
- 7 §7.9.3, WI-1.107 — `SYN-GEN-0004` forbidden byte pattern; `SYN-GEN-0105` also for AV1 length overruns — WI-1.107 (#109)
- 7 §7.1.2, §7.1.3, 12 §12.3.6 — `open_fd` size sentinel 0 or `UINT64_MAX`; fd closed on failure with ownership; C wrapper `dup()`s; C opens use `Pread`; `IoError::code` returned; FIFOs/sockets rejected — WI-1.101 (#110)
- 0 §0.6.2, 7 §7.5.1, §7.6 — ABI header self-contained (`OVT_STATUS_TYPES_DEFINED`), `OVT_GRID_*` names, `OVT_PLUGIN_EXPORT`, `pull()` comment — WI-2.150 (#211)
- 7 §7.5.1, §7.9.5, 12 §12.3.11 — one plugin search order (add_search_path, `OVT_PLUGIN_PATH` replaces unless trailing `:`, platform defaults merged; macOS `Contents/PlugIns/ovt/` per FR-MAC-006); ownership check allows root; duplicate id detected by file name before `dlopen`; `default_for()` rule — WI-2.150 (#212)
- 7 WI-2.162 — AT2 checks AMP modes over all pictures (frame 0 is intra) — WI-2.162 (#215)
- 7 §7.6.2 — `deblk_bS_v` getter semantics and PB-edge gating of the bS mapping — WI-2.162, WI-2.164 (#216)
- 7 §7.5.3, §7.6, §7.9.4 — plugin diagnostics ride on the next `FrameAnalysis`; diagnostics-only `FrameAnalysis` on `OVT_E_UNSUPPORTED`; `DEC-H265-0002` for libde265 warnings — WI-2.151, WI-2.163 (#249)
- 7 §7.5.3, §7.9.5, WI-2.163 — `ANA-0011` for frames the decoder does not output; AT1 streams chosen accordingly — WI-2.151, WI-2.163 (#251)
- 7 §7.5.2, §7.5.3, §7.9.5 — Session takes `StreamIndex` bytes and the file; ActiveSets snapshot derived from `StreamIndex.parameter_sets`; `SessionCache` seam; `ANA-0002`…`ANA-0010` registered; A6 RefSlot fill AV1-only until WI-1.121 — WI-2.151 (#253)
- 4 FR-SYN-019, 7 §7.7.6 — not every HEVC_v1 stream carries a hash SEI; the nine without verify through `*_yuv.md5` — WI-2.163 (#255)
- 7 §7.6.3, §7.9.4, 12 §12.3.11, 0 §0.6.2 — `ovt_plugin_describe` defined; `DEC-H264-0001`; which frame carries a decode-error diagnostic — WI-2.169 (#261)
- 7 §7.6.3 — analysis decoder uses `FF_THREAD_SLICE` only (frame threading makes side data nondeterministic) — WI-2.170 (#302)
- 7 §7.6.3, §7.9.5, 6 V-018 — `ANA-H264-0002` registry text and trigger; field flag follows `AV_FRAME_FLAG_INTERLACED`, validator exempts the FFmpeg plugin — WI-2.170 (#303)
- 7 §7.3.4, §7.9.3 — `SYN-H264-0002` (range), `SYN-H264-0003` (reserved value); `SYN-H264-0020` only when the assumed count was used; MVC `layer_id` = `view_id` at parse time; SPS node nesting — WI-1.108 (#320)
- 7 §7.3.6, §7.9.3 — `SYN-AV1-0004`…`0006` for reserved values, unknown metadata and tile lists — WI-1.116 (#321)
- 7 WI-1.116 — AT3 uses operating point 3 of `av1-1-b8-22-svc-L2T2` — WI-1.116 (#322)
- 7 §7.3.5, §7.9.3 — `SYN-H265-0004` for extensions kept opaque in phase 1 — WI-1.112 (#327)
- 7 §7.6.3, WI-4.102, 4 FR-BLK-010 — WI-4.102 applies the FFmpeg patch series to the plugin flavour regardless of `OVT_FFMPEG_GPL` — WI-4.100, WI-4.102 (#331)
- 7 §7.6.3 — `AVH264MacroblockParams` arrays in luma4x4BlkIdx order, mvd in quarter samples, coded-picture origin, `AV_VIDEO_BLOCK_PARAMS_NONE` — WI-4.100 (#332)
- 7 §7.6.1, WI-2.155 — `create()` has no message channel until ABI v2; AT2 reworded — WI-2.155 (#335)
- 7 §7.6.3 — h264 patch internals at n7.1.1 (one `H264MBParams` table, recorded while parsing, export from `output_frame()`, `vblock_data_dump` FATE tests) — WI-4.101 (#351)
- 7 §7.6.1, 6 §6.2.2, §6.3.1, V-006 — aom plugin reads header values from `AV1_COMMON`; accounting forces one thread; `mi_rows/mi_cols` from `mi_params`; no `MotionVector` for IntraBC; CDEF index per 64×64 unit; `blocks[0]` exempt from V-006; frame Diagnostics replace `derived` — WI-2.156 (#360)
- 7 §7.5.1, WI-4.107, 12 §12.3.11 — H.265 fast path is `libovt_plugin_ffmpeg_hevc` (id `ffmpeg_hevc`), opt-in only — WI-4.107 (#370)
- 7 WI-4.107 — export in `hevc_frame_end()` with output waiting; per-PU vectors and per-CU params; libde265 internals oracle for AT1 — WI-4.107 (#371)

## 1.0.0-rc20 — 2026-11-12

Owner decision (Karl, 2026-11-12, answering chapter 17 Q3 after PR #132): the default build keeps the pool-covered FFmpeg decoders in the core flavour, so the official default download plays AVC/HEVC without the codec pack. By §16.2.8 rule 1 this is MAJOR-level (ADR-015 wording changes); because the specification is still a 1.0 release candidate awaiting the owner's acceptance, the rc counter advances and the major number stays. The runtime-loaded plugin mechanism, the codec pack (now the analysis decoders) and the patent-pool-free split build (`OVT_PATENT_CODECS_IN_CORE=OFF`) are unchanged. No WI is re-opened: WI-0.012 is merged and the implementation PR of this entry flips the default and its tests.

- 0 §0.2 ADR-015, 5 §5.10, 17 Q3 and R-14 — the default build keeps AVC/HEVC (and VVC, AAC, MPEG-4 Part 2, VC-1) playback decoders in the core; the analysis decoders stay runtime-loaded plugins; the split build stays supported; app-store, paid or commercial distribution of the default build needs the owner's legal check — WI-0.012
- 13 §13.2.2 — `OVT_PATENT_CODECS_IN_CORE` defaults to ON (was OFF); the licence-manifest example records `true` — WI-0.012
- 13 §13.3.3 — the core row lists the `--disable-decoder=`/`--disable-hwaccel=` lists under `OVT_PATENT_CODECS_IN_CORE=OFF` instead of as the default; rationale sentence updated (the plugin flavour is the instrumented *analysis* decoder) — WI-0.012
- 13 §13.4 items 3 and 4 — the Android default download carries the core's playback decoders, including `h264_mediacodec`/`hevc_mediacodec` hardware playback without the codec pack; the Play base module (split build) keeps MediaCodec-via-plugin as its path — WI-0.012
- 15 §15.5.2 POL-PAT-2, POL-PAT-3; 4 §4.15.8 NFR-033 (and its chapter 15 copy) — requirement sentences follow the new default; NFR-033 now binds the *analysis* decoder components, its acceptance line is unchanged — NFR-033, WI-0.602, WI-0.603
- 13 §13.4 item 3, §13.4.8 Play bullet, 15 §15.5.2 POL-PAT-2, 15 §15.8 Google Play and PyPI rows, 12 §12.4.1 Python wheel table, `docs/licensing.md` — coordinator decision on the owner's behalf (2026-11-12, for the weekly check-in): the Google Play base module and the PyPI wheel are split builds (`OVT_PATENT_CODECS_IN_CORE=OFF`) until the owner's legal check; the F-Droid/GitHub APK and the other official artefacts carry the default — WI-0.012
- 13 §13.6.2 AppImage paragraph, 13 §13.2.6 CPack components, 13 WI-0.012 Goal line, 90 appendix patent-risk note — wording follows the new default (the AppImage bundles the default core flavour; the `core` component excludes the analysis plugins; WI-0.012 is not re-opened) — WI-0.012
## 1.0.0-rc19 — 2026-11-12

MINOR-level: spec-amendment pass 1 folds in the accepted answers of 41 `spec-question` issues on chapters 13, 14 and 15 (plus the chapter 7, 9, 11 and glossary sentences they touch). Acceptance-line wording changes for WI-0.012, WI-0.019, WI-0.556, WI-0.557, WI-0.565 and WI-0.569 describe what their merged PRs already do, so no WI is re-opened. Issue numbers are cited in the text.

- 13 §13.7.1, 14 §14.8.2, 14 WI-0.559 — the `clang-tidy` job lives in `static-analysis.yml` and is listed by job name; header filter leaves `core/include/` out; `core/tests/.clang-tidy` relaxes six checks; `check_ovt_flags.py` detects `ovt::flags` through the `OVT_FLAGS_APPLIED=1` marker — WI-0.559 (#29)
- 15 §15.4.2 — gate reads non-SPDX `VERSIONS.md` cells through parenthesis stripping and `[versions_overrides]`/`[versions_skip]`; `--pip` reads pip-licenses JSON or requirements with `importlib.metadata`/`[pip_overrides]` (`W-PIP-UNRESOLVED`); `--require-all` semantics; `[allow.any]` ids in `permissiveness`; `E-TARGET` — WI-0.602 (#31)
- 13 WI-0.003 — Python/Kotlin FlatBuffers code is generated in every configuration; the options gate only the consumers — WI-0.003 (#32)
- 13 WI-0.018 — `install_qt.py` prints `QT_ROOT_DIR=<dest>/6.8.3` — WI-0.018 (#39)
- 14 §14.2.4 — `unverified: true` manifest field, fetcher and licence-gate behaviour, member storage by basename, `.ok` record — WI-0.551, WI-0.552 (#41)
- 14 §14.4.12, 9 §9.4.4 — x264 sanity check uses a lossy QP without B-frames against x264's own reconstruction; `x264_ssim` takes Y4M — WI-0.554, WI-0.565 (#49, #306)
- 13 §13.2.4, 14 §14.8.1 — `asan-env-macos` test preset (`detect_leaks=0:detect_container_overflow=0`) for the macOS ASan presets — WI-0.558 (#55)
- 15 §15.6, WI-0.603 — notices before `manifest.toml`: component set from gate inventory rows with targets, licence files staged by `ovt_notices`, output under `build/<preset>/`, `OVT_NOTICES_REQUIRED` — WI-0.603 (#57)
- 14 §14.3.5, §14.3.2 — CENC fixtures are `mpegff_video_cenc_128iv` and `mpegff_video_cenc_roll_frag1s`; `gpac`/`bento4` ids point at files that exist — WI-0.551, WI-1.213 (#59)
- 13 §13.2.1, 14 §14.2.1 — `ovt_core_objects` OBJECT library, how `ovt_core` and the module tests link it, third-party deps on the objects — WI-1.100 (#62)
- 15 §15.5.5, WI-0.607 — `Date:` and `Issue:` header lines, `invalid <field>` message, ageing rule details — WI-0.607 (#66)
- 13 §13.2.1, §13.4.3, WI-0.019 — Android library is `libovt_studio_<ABI>.so` — WI-0.019 (#71)
- 14 WI-0.557 — regressions directory is `regressions/<name>/` — WI-0.557 (#90)
- 14 §14.4.0, §14.4.3, §14.4.4 — per-stream `block-grid` shape (`frames[]` with `fields`, `mbs`, `slices`, `mvs`, `qp_blocks`, `symbols`), JM arrays in read order, `hm_cu_dump` prints raw getter values and `hm_grid.py` maps them (chroma DM mode resolved, CBF at TU depth) — WI-0.555, WI-0.563 (#93)
- 14 §14.4.5 — oracle image patches `inspect` so the first accounting symbol of each block is printed — WI-0.554, WI-0.566 (#103)
- 13 §13.2.2 — `OVT_SANITIZER` defaults to `fuzz` under `OVT_ENABLE_FUZZ`, else `asan-ubsan` — WI-0.035 (#106)
- 14 WI-0.556, 2 glossary — golden comparison direction (golden = lower bound), `to_canonical` over `StreamIndex`/`SyntaxNode`, `SyntaxTree` defined, a/b split recorded — WI-0.556 (#111)
- 13 §13.3.1 — `OVT_SYSTEM_DE265` semantics and the libde265 probe tests under `plugins/ovt-plugin-de265/tests/` — WI-0.014 (#114)
- 13 §13.3.3 — plugin flavour passes `--disable-decoders --enable-decoder=h264,hevc` and `--disable-hwaccels …` — WI-0.012 (#128)
- 13 WI-0.012 AT2 — symbol-leak test on a module linked like the plugin — WI-0.012, WI-2.169 (#129)
- 14 §14.4.13 — `bjontegaard` 1.3.0 does not raise for cubic on 6 points; refusal tested against OVT alone — WI-0.555 (#142)
- 13 §13.3.7 — dav1d pinned to the videolan release tarball with its hash (owner decision 2026-11-05); libplacebo stays on the GitLab archive — WI-0.011, WI-0.015 (#44)
- 13 §13.3.7 — one `VERSIONS.md` row per ONNX Runtime prebuilt archive; MoltenVK and ONNX Runtime hashes filled — WI-0.017 (#150)
- 13 §13.2.2 — `OVT_SYSTEM_LIBAOM` inspection probe builds and runs (`try_run`); not supported when cross-compiling — WI-0.013 (#152)
- 14 §14.4.2, WI-0.562 — `gst_parse_oracle` prints JSON Lines folded by the WI-0.567 normaliser; struct-of-arrays, union, entry points, interim acceptance inputs — WI-0.562, WI-0.567 (#153)
- 14 §14.3.1, §14.3.2 — fast-subset names absent upstream keep their ids with stand-ins or `unverified` entries; `post` steps not yet implemented; `ytugc` uses the 20 s H.264 re-encodes; per-corpus sizes are upper bounds; `h265-cu-golden` and `av1-grid-golden` member lists — WI-0.552 (#160, #161)
- 14 §14.3.3 — pattern fixtures are `pat_*.y4m` from `gen_hdr_patterns.py`; no `--kind pattern` — WI-0.553, WI-1.413 (#173)
- 14 §14.3.3 recipe 60 — `syn_raw_<ctag>` family = the 22 §8.6.5 tags with distinct layouts; siting-only tags `same_as` — WI-0.553 (#174)
- 14 §14.3.1, §14.3.2, §14.12, 9 §9.6 — `fast` budget kept; 19 named streams moved to `slow`; golden tags defined by tag membership; Givens on moved streams run nightly; UVQ fast clips are `ytugc_clip01` and `03` — WI-0.552 (#179)
- 14 §14.4.3a, WI-0.563 — `ffmpeg_mvs [--qp <qp.csv>] <in>`; MVs enabled through `export_side_data` — WI-0.563 (#181)
- 14 WI-0.569 — OSS-Fuzz local test uses the `projects/ovt` flow, not `--external` — WI-0.569 (#267)
- 13 §13.3.4 — libaom patches live in `plugins/ovt-plugin-aom/patches/` (`OVT_AOM_PATCH_DIR`) — WI-2.154 (#274)
- 7 §7.6.1, WI-2.154 — patch series applied with `tools/apply_patches.py --check`, not `git apply --3way` — WI-2.154 (#275)
- 7 §7.6.4, WI-4.104, 13 §13.3.7 — HM built from OVT's own CMake list without patches (TLibCommon, TLibDecoder, Utilities; no TLibVideoIO; `ENC_DEC_TRACE` untouched); HM row pins the commit, git rows verified through `_COMMIT`; BSD-3-Clause and the libmd5 note — WI-4.104 (#345)
- 14 §14.10.3, 11 WI-1.465 — test IPC wire format (Unix socket, request/response JSON shape, `click` argument forms, `wait-idle [timeout_ms]`) — WI-0.568, WI-1.465 (#353)
- 13 §13.4.1–§13.4.3, WI-0.050 — Qt Gradle plugin 1.2 is the only native build (no `externalNativeBuild`, no `ndk.abiFilters`); `src/main/cpp` holds only `ovt_jni`; `QtQuickView` loads `AndroidShell.qml` — WI-0.050 (#355, #356)
- 15 §15.2, 13 §13.3.7 — Qt Gradle plugin licence is `LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0` (build-only tool) — WI-0.050 (#357)
- 13 §13.6.2, WI-0.070 — the AppImage `AppRun` serves the CLI through `--ovt-cli` or an `ovt` symlink and appends the bundled plugin dir — WI-0.070 (#374)
- 14 §14.2.3, WI-0.565 — metric golden naming (pair ids, `.json.gz`), Produces list, Netflix reference value `76.6689`, picture caps, Daala 10-bit skip, UVQ goldens split into part b — WI-0.565 (#306)

## 1.0.0-rc18 — 2026-11-09

PATCH-level: WI-3.300 folds in the accepted answer of `spec-question` #156 and aligns chapter 9 with the backbone and chapter 13. No requirement sentence changes.

- 0 §0.6.3, 9 §9.2.2, 9 §9.2.4, 9 §9.5.4, 9 §9.10, 2 glossary — the multi-plane view a metric plugin scores is `ovt_MetricPlanes` (with `struct_size`, D4), not `ovt_PlaneView`, which `ovt/decode.h` (chapter 6, WI-1.237) defines as one plane with another layout; `ovt_MetricPlanes` is owned by chapter 9 and declared only in `metric_v1.h`; chapter 9's copy of `ovt_MetricApi` carries the backbone's `struct_size` — WI-3.300
- 9 WI-3.300 Produces and step 3 — the ABI header carries `ovt_MetricPlanes`; metric plugins are discovered in `OVT_PLUGIN_DIR` (chapter 13 §13.2.6, same rules as decoder plugins, chapter 12 §12.3.11) and `$OVT_METRIC_PATH`; there is no `share/ovt/metrics/` — WI-3.300

## 1.0.0-rc17 — 2026-11-09

PATCH-level: WI-0.060 implementation detail. No requirement sentence or acceptance line changes.

- 13 §13.5.2 — the bundle script installs into `Contents/` and then moves the install tree to the bundle layout (`GNUInstallDirs` names are configure-time cache variables), passes every plugin to `macdeployqt` as `-executable`, and runs `fix_rpaths.py --fix` before the verification — WI-0.060

## 1.0.0-rc16 — 2026-11-08

PATCH-level: owner decision (Karl, 2026-11-08) on the golden size cap. No requirement sentence or WI scope changes.

- 16 §16.2.7 and `CLAUDE.md` §5 — the cap on committed goldens is 2 MB gzip-compressed (the size of the file as committed), not 2 MB uncompressed, so the AV1 and HEVC grid goldens fit; golden runners read `.json.gz`

## 1.0.0-rc15 — 2026-11-07

PATCH-level: WI-0.605 records how branch protection is implemented now that the repository is public. No requirement sentence changes.

- 13 §13.7.3, 15 WI-0.605 — protection of `main` is a repository ruleset managed by `tools/github/apply_protection.sh`; required checks, code-owner review and signed tags follow in later PRs (accepted `asan-ubsan` failures and missing teams block them today); AT1 is pending until the teams exist — WI-0.605

## 1.0.0-rc14 — 2026-11-07

PATCH-level: two recipe commands made reproducible after the WI-0.553 c2 `--check` on the oracle image. No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 reproducibility rule 2 and recipes 68 `syn_mp4_cenc_widevine`, 69 `syn_mp4_piff` — Bento4 `mp4fragment`/`mp4encrypt` write the wall-clock time into `mvhd` (two runs differed in bytes 64 and 68), so both recipes end with the new `tools/mp4_pin_times.py`, which zeroes the `mvhd`/`tkhd`/`mdhd` creation and modification times; `generate.py` rejects (exit 4) a recipe whose last Bento4 step is not followed by it — WI-0.553

## 1.0.0-rc13 — 2026-11-07

Owner decision (follow-up to the PR #132 review, which noted the msmpeg4 decoders still in the core): the core FFmpeg flavour also leaves out the Microsoft pre-standard variants of MPEG-4 Part 2. MINOR-level change (configure flag list); no WI is re-opened.

- 13 §13.3.3, 15 §15.5.2 POL-PAT-2 — core flavour adds `msmpeg4v1`, `msmpeg4v2`, `msmpeg4v3`, `wmv1`, `wmv2` to `--disable-decoder=` (all five share FFmpeg's `msmpeg4dec` component, which then is not built; none has a hwaccel); the `h263` decoder and parser stay; `OVT_PATENT_CODECS_IN_CORE=ON` keeps them — WI-0.012

## 1.0.0-rc12 — 2026-11-06

PATCH-level: a recipe command fixed after the WI-0.553 c2 run on the oracle image. No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 recipe 21 `syn_mp4_frag_cmaf` — `MP4Box -dash 2000 -rap` on the 2 s `syn_h265_amp_sao_on` (IDRs at frames 0 and 30) wrote only `cmaf_1.m4s`, and the `cat` of three segments failed. The recipe now encodes its own HEVC from `src_720p_8bit.y4m` with an IDR every 20 frames and segments at 600 ms, which gives three 667 ms segments; the `cmfc`/`styp`/`moof` intent is unchanged — WI-0.553

## 1.0.0-rc11 — 2026-11-06

PATCH-level: a recipe command fixed after the WI-0.553 c2 run on the oracle image. No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 recipe 33 `syn_ts_cc_errors` — the clean TS loops the 60-frame source once (`-stream_loop 1`, 120 frames, 4 s). At 2 s, `ts_inject_errors.py --pcr-gap 1` (gap from first PCR + 1 s to + 2 s) found no PCR after the gap and stopped with "the stream is too short"; the 1 s gap and the 7 CC errors are unchanged — WI-0.553

## 1.0.0-rc10 — 2026-11-06

PATCH-level: recipe commands fixed after the WI-0.553 c2 run on the oracle image. No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 recipe 19 `syn_av1_superres_scaled_refs` — `--resize-denominator=12` → `9`: with `--superres-denominator=12` the combined scale was 2.25x, over AV1's 2x reference-scaling limit, and aomenc pass 2 failed ("Can't find at least one reference frame with valid size"); 9 × 12 gives 1.6875x and keeps `superres`, `reference_scaling` and `render_size`. The row states the R × S ≤ 128 rule, which generate.py now enforces — WI-0.553
- 14 §14.3.3 recipe 68 `syn_mp4_cenc_widevine` — the `mp4encrypt --pssh` system ID is written as 32 hex digits without dashes (`edef8ba979d64acea3c827dcd51d21ed:<file>`); Bento4 requires `arg[32] == ':'` and rejected the dashed UUID ("invalid argument syntax for --pssh") — WI-0.553
- 14 §14.3.3 reproducibility rule 6 (new) — a recipe whose `{corpus:ID}` input is a `manual_download` corpus missing from the cache (recipe 71 `syn_mkv_dv_p5` ← `hdr_dovi_p5`) is skipped with a logged reason and stays `unverified`, instead of failing the whole run — WI-0.553

## 1.0.0-rc9 — 2026-11-06

PATCH-level: an aomenc option name in two recipe commands, found by the WI-0.553 c2 run on the oracle image. No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 recipes 19 `syn_av1_superres_scaled_refs` and 62 (`syn_av1_tools_all` …) — aomenc 3.12.1 has no `--superres-denom`; the option is `--superres-denominator=12` (same value) — WI-0.553

## 1.0.0-rc8 — 2026-11-06

PATCH-level: a recipe command fixed after the WI-0.553 c2 run on the oracle image (an option name HM 18.0 does not know, and slice sizes that produced one slice per picture). No requirement sentence, acceptance line or WI scope changes.

- 14 §14.3.3 recipe 12 `syn_h265_multislice_wp` — HM 18.0 `TAppEncoder` has no `--DependentSliceMode`/`--DependentSliceArgument`; dependent slice segments are now `--SliceSegmentMode=1 --SliceSegmentArgument=40`, and slices shrink from 300 to 100 CTUs (`--SliceArgument=100`): a 1280x720 picture has 240 64x64 CTUs, so 300-CTU slices gave one slice per picture and the `multiple_slices` feature was never produced — WI-0.553

## 1.0.0-rc7 — 2026-11-06

Owner decision on PR #132 (WI-0.012): the core FFmpeg flavour leaves out every pool-covered decoder, not only AVC/HEVC. MINOR-level change (configure flag list); no WI is re-opened.

- 13 §13.3.3, 15 §15.5.2 POL-PAT-2, 02 glossary "VP9 / VVC / MPEG-2" — core flavour adds `vvc`, `aac`, `aac_fixed`, `aac_latm`, `aac_at`, `aac_mediacodec`, `mpeg4`, `mpeg4_mediacodec`, `vc1`, `vc1image`, `wmv3`, `wmv3image` to `--disable-decoder=` and `mpeg4_videotoolbox`, `mpeg4_vaapi`, `vc1_vaapi`, `wmv3_vaapi` to `--disable-hwaccel=`; `OVT_PATENT_CODECS_IN_CORE=ON` keeps them; POL-PAT-2 no longer says parsers and bitstream filters are disabled (§13.3.3 keeps them on) — WI-0.012

## 1.0.0-rc6 — 2026-11-06

Amendment from the pre-public audit, owner-approved wording change. Editorial except one MINOR-level item: the WI-2.483 Produces path follows the panel rename below (WI-2.483 is not started, so no WI is re-opened). No requirement sentence, acceptance line or interface changes.

- 00 §0.0 — the one-sentence goal names the feature areas OVT covers instead of saying it "reproduces the functionality of" two named commercial products — none
- 01 §1.2, §1.4 — commercial analyzers named only as examples of the tool class; per-product price figures and sub-product lists removed; trademark and non-affiliation note added; the live-monitoring non-goal no longer names a product — none
- 90 Appendix A — reduced to factual feature comparison with links to public pages: quoted vendor text, descriptions of vendors' panels, menus, key bindings and CLI flags, the UI-lineage claim and reseller price tables removed; trademark, non-affiliation and sourcing rules added; A.5 replaced by product-neutral usability lessons — none
- 11 design principles, §11 panel purposes — references to competitors' UI elements removed; no behaviour changes — none
- 03 — trademark and independence note; §3.1 and §3.2 describe feature areas only (UI skeleton, mode list, CLI flag and price rows removed; "reproduces both idioms" and the UI-lineage claim removed); §3.5 conventions stated as OVT's own with no competitor provenance, UX-2 justified on its own terms (one key per overlay mode, default order from §11.4.2, all rebindable). Coordinator ruling: no binding is tied to a competitor; the F-key assignments, FR-GUI-008 and its acceptance lines are unchanged — none
- 02 — "Binding mode" entry removed; "Primary benchmark" reworded — none
- 04 GUI rationale — no longer cites competitor users' expectations — none
- 01 §1.3 goal G1 — "Cover every feature area marked 'must' in chapter 3 §3.3" instead of "Replicate the must-have functionality of" two named products — none
- 02, 11 §11.3.10, 16, 01 — the per-stage block sample panel is renamed **Block Samples** (was a competitor's panel name); WI-2.483 Produces `app/qml/panels/BlockSamplesPanel.qml`; the glossary entries "Block Samples" and "Bar-chart-as-timeline" no longer name competitors — WI-2.483
- 10 FR-PLN-007 row, 03 rows 41 and B2, 11 §11.3.2 — compare modes described only with OVT's own `CompareMode` vocabulary; the informative mapping to other products' mode names is removed — none

## 1.0.0-rc5 — 2026-11-06

MINOR-level amendment (CI job behaviour) from the pre-public audit requested by the owner; no WI is re-opened.

- 13 §13.7.1 — `build-linux-x64` and `build-macos-arm64` upload their build artefacts only while the repository is private, because a public Actions artefact is a binary distribution and the CI bundles carry no third-party notices — WI-0.030

## 1.0.0-rc4 — 2026-11-06

MINOR-level amendment (new optional manifest fields) made by the implementation of WI-0.552; no WI is re-opened.

- 14 §14.2.4 — manifest entries may carry `upstream_path` (path at the origin) and `note` (pending steps, SPEC-ASSUMPTION remarks); a `vcs` entry carries `rev`, the pinned commit, and the fetcher resolves it to the Git LFS media URL (github.com origins only); an `unverified` entry may have no `url` when the file is still to be chosen or does not exist at its origin; `tools/manifest_add.py` fills hashes — WI-0.552

## 1.0.0-rc3 — 2026-11-06

Accepted answers of `spec-question` #119 and #123 (coordinator, under the owner's level-3 autonomy). MINOR-level changes (recipe commands of WI-0.553, licence-gate interface of WI-0.561); no WI is re-opened.

- 14 §14.3.3 — reproducibility adjustments of the synthetic recipes: pinned encoder thread counts, `MP4Box -for-test`, `mkvmerge --no-date --deterministic`, seeded lavfi sources, fixed Bento4 IV, `-strict -1` for 10-bit Y4M, `-framerate 30` for raw Annex B, tool paths and arguments of recipes 2, 16, 22, 27, 28, 31, 41, 56 and 68; `check_fast_subset.py` greps `docs/spec/` (#119) — WI-0.553
- 14 §14.3.4, WI-0.561 — `--corpora` is its own mode, `--manifest` names the corpora manifest there, rule-1 failures exit 4, the dependency check and the corpora check are separate steps of the `license-gate` job (#123) — WI-0.561

## 1.0.0-rc2 — 2026-11-04

Accepted answers of the `spec-question` issues raised by the M0.1 work items (owner decisions of 2026-11-04). MINOR-level changes (WI Produces/acceptance lines); no WI is re-opened, because every affected WI is merged and already implements the amended line.

- 00 front matter — licence of `docs/spec/` decided: CC-BY-4.0 (#20) — none
- 12 §12.3.2 — `ovt_version()`/`ovt_version_string()` return the product version (`VERSION`, 0.x) while `OVT_API_VERSION` stays 1.0.0; `ovt --version` prints both (#4) — WI-0.000, FR-GEN-010
- 13 §13.2.6, WI-0.008 — the CMake package version is the C API version, so `find_package(ovt 1)` matches a 0.x product (#13) — WI-0.008
- 13 §13.3.2, WI-0.002 — the manifest listing is the end state; WI-0.002 commits the nine Goal ports only, later WIs add theirs (#8) — WI-0.002
- 13 §13.3.7, WI-0.010 — MoltenVK archives live on the `v<version>-artifacts` tag; `versions.cmake` is generated into the build tree; `<dep>` id mapping for names with spaces (#15) — WI-0.010
- 13 §13.7.1, §13.7.3, WI-0.030 — Linux test step is the `linux-x64-release` test preset; `build-macos-arm64` runs on the self-hosted Mac Mini and uploads `ovt-macos-arm64`; lint steps skip with a notice until their tool lands; markdownlint scoped to touched files outside `docs/spec/`; no branch protection on a Free private repository (#27, #25) — WI-0.030, WI-0.604
- 13 WI-0.000 — `ci.yml` skeleton carries a placeholder `skeleton` job (#2); acceptance tests 2 and 3 run against a plain configure until the presets exist (#3); ADR table is §0.2 (#3) — WI-0.000
- 13 WI-0.001 — acceptance test 2 runs with the vcpkg toolchain overridden until WI-0.002 (#6) — WI-0.001
- 14 WI-0.550 — no `tests` job in `ci.yml`; the `tools/` pytest suite is the `tools_pytest` CTest test run by the `pr` step (#11) — WI-0.550, WI-0.030
- 14 WI-4.599 — `Depends on: none` (ordering by milestone M4.4), matching the §16.4 row (#17) — WI-4.599
- 15 §15.1, WI-0.600 — `docs/spec/` is CC-BY-4.0, `LICENSES/CC-BY-4.0.txt` added; placeholder plugin `CMakeLists.txt` stubs and `plugins/ovt-plugin-aom/PATENTS` keep every licence text used for REUSE (#20) — WI-0.600
- 15 §15.4.2 — `[directories]` gains `.github`, `plugins` and the repository root, all LGPL-2.1-or-later (#22) — WI-0.601, WI-0.602
- 15 §15.7.2, WI-0.604 — enforcement contact `conduct@ovt.dev`; `docs/dev/dco.md` linked from the hook, PR template and `CONTRIBUTING.md` instead of the DCO app's fixed message; required `DCO` check pending until branch protection exists (#25) — WI-0.604, WI-0.605
- 16 §16.3.3 — the WI-0.550 overlap row names the `tools_pytest` test instead of a `tests` job (#11) — WI-0.550

## 1.0.0-rc1 — 2026-11-04

- all chapters — initial release candidate for owner review, committed to `docs/spec/` — none
