# WI-2.483 acceptance record

Status: **pending (Mini record owed)**. AT1 and AT2 run in the fast lane on in-memory `FrameAnalysis` buffers and plane
blobs (`app/tests/models/test_block_grid_model.cpp`, a fake `FrameAnalyzer::read_plane`). The same tests on the real
plugin output need `plane_stage_mask` in the app's analysis requests, which no work item sets yet (spec question #1082),
so the run on a real file waits for that follow-up. WI-2.483 is Done when the follow-up has landed and this record holds
the pass.

## AT1 and AT2 (automated, fast lane)

| Acceptance line | Test |
|---|---|
| Given a 32×32 CU selected, When the Residual stage is chosen, Then the grid shows 1024 signed values equal to the plane blob at the rect | `BlockGrid: a 32x32 CU in the Residual stage shows the 1024 signed plane values at the rect` |
| Given that grid, When the hex toggle is set, Then values render as `0x…` | `BlockGrid: the hex toggle renders 0x values, with a sign for negatives` |

```sh
ctest --preset linux-x64-debug -R "BlockGrid:" --output-on-failure
```

## On a real file (owed on the Mini once #1082 is answered and the mask is wired)

Open `syn_h265_gop60_1080p`, analyse frame 0, select a 32×32 CU, choose Residual and check the grid against the plane blob of the same frame at the rect
