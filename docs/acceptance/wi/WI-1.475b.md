# WI-1.475b acceptance record: pinned probe, decode frame n−1 on demand; probe block without analysis

Status: AT2 and the feed, host and QML halves of AT1 and AT3 are automated; the AT1 end-to-end comparison with
`ovt dump --pixel` is OWED (a GUI run on a machine with the corpus `syn_h264_gop60_1080p`).

| Given/When/Then | Test |
| --- | --- |
| AT1, feed half: probe pinned, back-step, seek, pin on the shown frame: frame n−1 is requested and delivered; the first frame asks nothing | `ovt_tests_app_models` "WI-1.475b AT1: back-step, seek and pin decode frame n-1" |
| AT1, host half: frame n−1 is taken only when it is the frame before the shown one in display or decode order; a late frame is dropped | `ovt_tests_app_picture` `pinned_probe_keeps_the_previous_frame` (the WI-1.475b block) |
| AT1, end to end: `syn_h264_gop60_1080p`, probe pinned exactly on (1260, 780) (SPEC-ASSUMPTION(#1974): the spec says (100, 100), which is Y 81 U 90 V 240 on every frame, so Δ is 0 there and proves nothing), frame 11 → step back to 10 → seek to 50: Previous and Δ equal `ovt dump --pixel 1260,780` of n and n−1; also with the order toggle on Dec | OWED (the Mini's screen is locked): run the app, read Selection Info after each move. Expected, from the Mini's `ovt dump --pixel` on 2026-12-30: frame 10 Previous Y 141 U 169 V 62, Δ Y −65 U +13 V +11 (read on frame 10 after the back-step); frame 11 Previous Y 76 U 182 V 73, Δ Y +63 U −5 V −4; frame 50 Previous Y 146 U 187 V 65, Δ Y −59 U −6 V +4. At (320, 300) only frame 12 after a step back from 13 tells a decoded frame n−1 apart: Previous Y 199 U 21 V 131, Δ Y −54 U +33 V −97. Record command, output, date, machine here. |
| Decode order (Dec): frame n−1 is decode index − 1 with B-frames; one job in flight per decoder (a request during the n−1 job waits) | `ovt_tests_app_models` "WI-1.475b: in decode order the frame requested is decode index - 1", "WI-1.475b: a request that arrives during the frame n-1 job waits for it" |
| AT2: probe unpinned, a frame changes: no second decode | `ovt_tests_app_models` "WI-1.475b AT2: no second decode while the probe is unpinned" (also: a frame the host already holds is not decoded again) |
| AT3: no analysis data, no selected block, probe pinned: pinned values, previous frame and Δ show | `ovt_tests_app_qml` `tst_selection_info.qml::test_probe_block_without_analysis`; the model's `probePinned` in `ovt_tests_app_models` (SelectionInfoModel probe test) |

While the decode runs the rows show the muted line "Previous frame: decoding…"; without a previous frame (the first
frame, or a failed decode) "Previous frame: not available". The decode is one extra seek per move while pinned.

## Decode order (order toggle on Dec), probe on (1260, 780)

In decode order the previous frame is decode index − 1, which with B-frames is another frame than display index − 1.
Display → decode from the Mini's `ovt frames` (2026-12-30): 8→6, 9→10, 10→11, 11→9, 12→14, 13→13, 48→50, 49→49,
50→51, 51→48. Y/U/V at (1260, 780) per display frame are in the Mini's result file
(`/mnt/project-files/wi-1.475b-mini-result-20261230T113254-86a9.md`). Expected rows (shown frame: Previous = decode
index − 1, Δ = shown − previous), computed from that table:

| Shown (display / decode) | Previous (display / decode) | Previous Y U V | Δ Y U V |
| --- | --- | --- | --- |
| 10 / 11 | 9 / 10 | 141 169 62 | −65 +13 +11 |
| 9 / 10 | 11 / 9 | 139 177 69 | +2 −8 −7 |
| 12 / 14 | 13 / 13 | 147 165 60 | −37 +37 +29 |
| 49 / 49 | 51 / 48 | 133 176 63 | +13 +11 +2 |
| 50 / 51 | 48 / 50 | 68 176 71 | +19 +5 −2 |

The Mini's v3 run (2026-12-30) added the four frames the table above lacked (display of decode 8 = 7, decode 12 = 15,
decode 5 = 4, decode 47 = 46), which give these rows:

| Shown (display / decode) | Previous (display / decode) | Previous Y U V | Δ Y U V |
| --- | --- | --- | --- |
| 11 / 9 | 7 / 8 | 130 178 62 | +9 −1 +7 |
| 13 / 13 | 15 / 12 | 142 172 57 | +5 −7 +3 |
| 8 / 6 | 4 / 5 | 57 186 67 | +19 −13 0 |
| 51 / 48 | 46 / 47 | 45 175 65 | +88 +1 −2 |
