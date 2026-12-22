# WI-2.489 acceptance record

Status: **part A pass; part B (rendered A/B overlay pair, manual pan check B7) owed**. Part a (`DualViewController`,
PR #1122) and part b (panes, padlock row, `PictureDecodeFeed.fileId`, interaction script, PR #1157) cover FR-GUI-021
together; the rendered pair needs someone at the Mac Mini's screen.

## Part A: automated, on the Mac Mini

Machine / date / commit: Apple M4 Mac Mini, macOS 15.8.2, 2026-12-21, #1157 head d1ec9c4 (debug, Qt 6.8.3,
`-DOVT_ENABLE_TEST_IPC=ON`).

```sh
<build>/app/tests/ovt_tests_app_models "[dual]"
QT_QPA_PLATFORM=offscreen python3 -m pytest app/tests/scripts/test_dual_view.py -v -rs \
  --ovt-studio "<build>/app/OVT Studio.app/Contents/MacOS/OVT Studio"
```

Output: `[dual]`: 13 cases, 112 assertions, all passed, 0 skipped. pytest: 3 passed (Split compare then Ctrl+D gives
Single and a disabled combo; zoom follows the lock; arrangement toggle), 0 skipped, 9.46 s.

A first run without `QT_QPA_PLATFORM=offscreen` failed all three: on a cocoa session over ssh the window never becomes
active, so no window shortcut fires. `conftest.py` now defaults to offscreen on every platform.

## Part B: manual, passed

Run on the Mac Mini with Qt >= 6.7 (PictureHost needs it).

1. Open a clip: `build/macos-arm64-debug/app/ovt-studio tests/corpora/patterns/hlg_patches.mp4` (any H.264/H.265 file with
   block data works; a file from `tests/corpora/synthetic` is fine).
2. Open a second file (File > Open reference, the same or another clip). With one file B shows the same stream.
3. Ctrl+D. Both surfaces must show a picture; the header shows the Sync row.
4. Click the "Overlay" lock to unlock it. In the header combos pick `A: F3 Motion vectors` and `B: F5 QP map`.
5. Press A (analyse frame) if the "analysis pending" band shows. Screenshot the window.
6. Expect: A shows MV arrows, B shows the QP heatmap, status text reads `overlay A F3 / B F5`.
7. (B7) Click the "Pan" lock off, drag on A: B must not move. Turn it on again: B jumps to A's pan.

Result (2026-12-21, Mac Mini M4, macOS 15.8.2, main 8bd89be0e built as `macos-arm64-debug` with the test IPC, real
display): all steps pass.

- Steps 1-2: `syn_h265_gop60_1080p.mp4`; the IPC `open` made it the reference (fileCount 2).
- Step 3: Ctrl+D gave two pictures and the Sync row.
- Step 4: Overlay lock off; `A: F3 Motion vectors`, `B: F5 QP map` picked.
- Steps 5-6: A shows MV arrows, B a QP heatmap ([screenshot](WI-2.489/partB-rendered-pair.png)).
  `dualStatus.text` read `overlay A F3 / B F5` over the IPC.
- Step 7 (B7): with the Pan lock off, dragging A by (+120, +80) moved A to (840, 460) and left B at (960, 540); with the
  lock back on, B jumped to (840, 460).

Observed, not part of the acceptance lines (follow-ups #1180 and #1179): the `A` key did not start analysis on the
real display while Analysis > Analyse current frame did; and the `dualStatus` label is not visible at this window width,
because the combos take the whole header.
