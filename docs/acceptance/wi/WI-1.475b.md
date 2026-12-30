# WI-1.475b acceptance record: pinned probe, decode frame n−1 on demand; probe block without analysis

Status: AT2 and the feed, host and QML halves of AT1 and AT3 are automated; the AT1 end-to-end comparison with
`ovt dump --pixel` is OWED (a GUI run on a machine with the corpus `syn_h264_gop60_1080p`).

| Given/When/Then | Test |
| --- | --- |
| AT1, feed half: probe pinned, back-step, seek, pin on the shown frame: frame n−1 is requested and delivered; the first frame asks nothing | `ovt_tests_app_models` "WI-1.475b AT1: back-step, seek and pin decode frame n-1" |
| AT1, host half: frame n−1 is taken only when it is the frame before the shown one in display or decode order; a late frame is dropped | `ovt_tests_app_picture` `pinned_probe_keeps_the_previous_frame` (the WI-1.475b block) |
| AT1, end to end: `syn_h264_gop60_1080p`, probe pinned at (100, 100) on frame 11, step back to 10, seek to 50: Previous and Δ equal `ovt dump --pixel 100,100` of n and n−1; also with the order toggle on Dec | OWED: run the app, read Selection Info after each move, compare with `ovt dump --pixel 100,100` of frames 9, 10, 49 and 50 (if neighbouring frames are flat there, use a point where they differ and say so; (320, 300) differs only at frame 11). A check that works at (320, 300): step back from frame 13 to 12, Previous reads frame 11's Y 199 U 21 V 131 and Δ Y −54 U +33 V −97. Record command, output, date, machine here. |
| Decode order (Dec): frame n−1 is decode index − 1 with B-frames; one job in flight per decoder (a request during the n−1 job waits) | `ovt_tests_app_models` "WI-1.475b: in decode order the frame requested is decode index - 1", "WI-1.475b: a request that arrives during the frame n-1 job waits for it" |
| AT2: probe unpinned, a frame changes: no second decode | `ovt_tests_app_models` "WI-1.475b AT2: no second decode while the probe is unpinned" (also: a frame the host already holds is not decoded again) |
| AT3: no analysis data, no selected block, probe pinned: pinned values, previous frame and Δ show | `ovt_tests_app_qml` `tst_selection_info.qml::test_probe_block_without_analysis`; the model's `probePinned` in `ovt_tests_app_models` (SelectionInfoModel probe test) |

While the decode runs the rows show the muted line "Previous frame: decoding…"; without a previous frame (the first
frame, or a failed decode) "Previous frame: not available". The decode is one extra seek per move while pinned.
