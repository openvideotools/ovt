# WI-2.483 acceptance record

Status: **passed on the Mac Mini (2026-12-20)**; see "On a real file".
AT1 and AT2 run in the fast lane on in-memory `FrameAnalysis` buffers and plane
blobs (`app/tests/models/test_block_grid_model.cpp`, a fake `FrameAnalyzer::read_plane`). The same tests on the real
plugin output need `plane_stage_mask` in the app's analysis requests, which WI-2.483b sets (spec 1.0-rc91, #1082; the
store mask, the panel binding and the Analyse action landed with WI-2.483b). WI-2.483 is Done when this record holds
the run on a real file.

## AT1 and AT2 (automated, fast lane)

| Acceptance line | Test |
|---|---|
| Given a 32×32 CU selected, When the Residual stage is chosen, Then the grid shows 1024 signed values equal to the plane blob at the rect | `BlockGrid: a 32x32 CU in the Residual stage shows the 1024 signed plane values at the rect` |
| Given that grid, When the hex toggle is set, Then values render as `0x…` | `BlockGrid: the hex toggle renders 0x values, with a sign for negatives` |

```sh
ctest --preset linux-x64-debug -R "BlockGrid:" --output-on-failure
```

## On a real file (Mac Mini record)

Tests: `BlockGrid: AT1/AT2 on syn_h265_gop60_1080p (real de265 planes)` and
`BlockGrid: a real core plane eviction re-analyses once and the grid fills`
(`app/tests/models/test_block_grid_real.cpp`, `[needs-corpus]`). They open `syn_h265_gop60_1080p` through
`Project` -> `StreamSession` -> `AnalysisHost` with the plane mask on, select the first CU of at least 32x32 in frame 0
and check the Residual grid against the plane blob copied through the store, the hex toggle, the stage tabs and the
one-re-analysis rule after the core evicts the planes. Run on the Mac Mini (`OVT_BUILD_GUI=ON`,
`OVT_BUILD_PLUGIN_DE265=ON`, the corpus, `OVT_REQUIRE_CORPORA=1` so a missing corpus fails):

```sh
OVT_CORPORA_DIR=<corpora> OVT_REQUIRE_CORPORA=1 \
  ctest --preset macos-arm64-debug -R "BlockGrid: (AT1/AT2 on syn_h265_gop60_1080p|a real core plane eviction)" \
  --output-on-failure
```

Record, 2026-12-20, Mac Mini (Apple M4, macOS 15.8.2, macos-arm64-debug with GUI and the de265 plugin,
`OVT_REQUIRE_CORPORA=1`), tests at commit 6ff7d87f: both passed, 0 skipped, 100% of 2 tests passed.

- `BlockGrid: AT1/AT2 on syn_h265_gop60_1080p (real de265 planes)`: Passed, 2.89 s.
- `BlockGrid: a real core plane eviction re-analyses once and the grid fills`: Passed, 32.03 s.

Both tests also skip in the pull request `gui` job, which has no corpus, so this Mini run is their only evidence
until the nightly GUI coverage lands.

An earlier Mini run of the eviction test failed because a bound grid reads frame 0 on every arrival and keeps its planes
most recently used; the test now unbinds the grid while it analyses newer frames. The nightly builds with
`OVT_BUILD_GUI=OFF`, so these two tests run only on the Mini.

## WI-2.483b (plane_stage_mask wiring), automated in the fast lane

| Acceptance line | Test |
|---|---|
| Panel closed: the request carries 0 and the record has no planes | `FrameAnalysisStore: the plane mask follows the Block Samples panel (WI-2.483b)` |
| Panel open, Analyse: all seven bits, the record is replaced | same test |
| Panel closed again: the next request carries 0 | same test |
| Evicted plane (core LRU): one re-analysis, no loop | `BlockGrid: a listed plane the core evicted triggers one re-analysis, then the grid fills`, `BlockGrid: a plane that stays missing after the re-analysis is unavailable, with no loop` |

The stage tabs follow `ovt_AnalysisCaps.plane_stages` only on a real plugin: that half of AT2 runs in the Mini record
above (stage tabs enabled for what the de265 plugin exports).
