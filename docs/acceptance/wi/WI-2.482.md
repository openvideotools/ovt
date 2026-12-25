# WI-2.482 acceptance record

Status: **pass** (Mini record 2026-12-19, below). Part a (reflection decode of `Block.ext`, PR #1041) and part b
(model, panel, cycle chains, PR #1057, follow-up #1062) are merged. AT1 on the real input runs only where the GUI, the
libde265 plugin and the corpus exist; the nightly builds with `OVT_BUILD_GUI=OFF`, so the Mac Mini ran it.

## AT1 on the real file, table half (part a)

Test: `fbr: every HevcCu field of a real de265 CU of syn_h265_gop60_1080p` (`app/tests/models/test_fb_reflection.cpp`,
`[needs-corpus]`). It opens `syn_h265_gop60_1080p` through `Project` -> `StreamSession` -> `AnalysisHost`, analyses
frame 0 with the de265 plugin, and checks that `decode_ext` returns every `HevcCu` schema field for up to 64 CUs.

Run on the Mac Mini (needs `OVT_BUILD_PLUGIN_DE265=ON`, the corpus, `OVT_REQUIRE_CORPORA=1` so a missing corpus fails
instead of skipping):

```sh
OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 \
  ctest --preset macos-arm64-debug -R "every HevcCu field of a real de265 CU" --output-on-failure
```

It must report `1 tests passed, 0 skipped`. The test also skips with "no analysis plugin for H.265 in this build" when
the plugin is absent; a skip is not a pass, so check the plugin is in `plugins/lib`.

Machine / date / commit: Apple M4 Mac Mini, macOS 15.8.2, 2026-12-19, main 17477cd9, `macos-arm64-debug` with GUI,
de265 plugin and tests, Qt 6.8.3, `OVT_REQUIRE_CORPORA=1` (host load 74/98/132 from busy CI runners).

Output: PASS, 0 skipped, 1.83 s, 2120 assertions; ctest exit 0.

## AT1 on the real file, panel half (part b, PR #1057)

Test: `SelectionInfo: AT1 on syn_h265_gop60_1080p through the file-open chain`
(`app/tests/models/test_selection_info_model.cpp`, `[needs-corpus]`): analyses frame 0 with the de265 plugin
through the file-open chain, selects a CU at level 1 and checks the ext section lists part a's rows in schema order.

```sh
OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 \
  ctest --preset macos-arm64-debug -R "SelectionInfo: AT1 on syn_h265_gop60_1080p" --output-on-failure
```

It must report `1 tests passed, 0 skipped` (a skip for a missing plugin is not a pass).

Machine / date / commit: same run as above (Apple M4, macOS 15.8.2, 2026-12-19, main 17477cd9, Qt 6.8.3).

Output: PASS, 0 skipped, 1.00 s, 41 assertions; ctest exit 0.
