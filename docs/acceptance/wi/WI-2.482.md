# WI-2.482 acceptance record

Status: **pending (Mini record owed)**. Part a (reflection decode of `Block.ext`, PR #1041) is merged on green CI with
the hand-built tests; AT1 on the real input runs only where the GUI, the libde265 plugin and the corpus exist. The
nightly builds with `OVT_BUILD_GUI=OFF`, so it cannot run it. WI-2.482 is Done only when this record holds a pass and
part b (WI-2.482b: model, panel, cycle chains) is merged.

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

Machine / date / commit / output: _owed_.

## AT1 on the real file, panel half (part b, PR #1057)

Test: `SelectionInfo: AT1 on syn_h265_gop60_1080p through the file-open chain`
(`app/tests/models/test_selection_info_model.cpp`, `[needs-corpus]`): opens the clip through
`Project` -> `StreamSession` -> `AnalysisHost`, analyses frame 0 with the de265 plugin, selects a CU at level 1 and checks
that the Selection Info ext section lists every row part a decodes, in schema order.

```sh
OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 \
  ctest --preset macos-arm64-debug -R "SelectionInfo: AT1 on syn_h265_gop60_1080p" --output-on-failure
```

It must report `1 tests passed, 0 skipped` (a skip for a missing plugin is not a pass). Machine / date / commit /
output: _owed_ (run both commands on the Mini after #1057 merges).
