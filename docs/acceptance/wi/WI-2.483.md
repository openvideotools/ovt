# WI-2.483 acceptance record

Status: **pending (Mini record owed)**. AT1 and AT2 run in the fast lane on in-memory `FrameAnalysis` buffers and plane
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

## On a real file (owed on the Mini, the mask is wired by WI-2.483b)

Open `syn_h265_gop60_1080p`, analyse frame 0, select a 32×32 CU, choose Residual and check the grid
against the plane blob of the same frame at the rect

## WI-2.483b (plane_stage_mask wiring), automated in the fast lane

| Acceptance line | Test |
|---|---|
| Panel closed: the request carries 0 and the record has no planes | `FrameAnalysisStore: the plane mask follows the Block Samples panel (WI-2.483b)` |
| Panel open, Analyse: all seven bits, the record is replaced | same test |
| Panel closed again: the next request carries 0 | same test |
| Evicted plane (core LRU): one re-analysis, no loop | `BlockGrid: a listed plane the core evicted triggers one re-analysis, then the grid fills`, `BlockGrid: a plane that stays missing after the re-analysis is unavailable, with no loop` |

The stage tabs follow `ovt_AnalysisCaps.plane_stages` only on a real plugin: that half of AT2 runs in the Mini record
above (stage tabs enabled for what the de265 plugin exports).
