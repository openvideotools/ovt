# WI-1.475 acceptance record: pinned probe, previous-frame value and difference

Status: AT2 and the host and controller halves of AT1 are automated; the AT1 end-to-end comparison is OWED (needs a GUI
run on a machine with the corpus `syn_h264_gop60_1080p`).

| Given/When/Then | Test |
| --- | --- |
| AT1, model half: probe pinned, frame changes, previous values and signed Δ | `ovt_tests_app_models` "the pinned probe shows the previous frame's values and the signed difference"; `ovt_tests_app_picture` `pinned_probe_keeps_the_previous_frame` |
| AT1, end to end: `syn_h264_gop60_1080p`, probe (100, 100), frame 10 → 11, equal to `ovt dump --pixel` of both frames | OWED: run the app, pin (320, 300) on frame 10 (the Mini's `ovt dump --pixel` gives frame 10 Y 145 U 54 V 34 and frame 11 Y 199 U 21 V 131, so the rows must read Previous "Y 145 U 54 V 34" and Δ "Y +54 U -33 V +97"; (100, 100) is Δ 0 and proves little), step to 11, read the Previous frame and Δ rows of Selection Info; compare with `ovt dump --pixel 320,300` of frames 10 and 11. Record command, output, date, machine here. |
| AT2: a pan leaves the pinned position and values unchanged | same two tests (pan / zoom half) |

Reviewer D's ruling on #1947: a forward step shows the rows; after a back-step or a seek a muted hint "Previous frame:
step forward (→) to compare" shows instead (the on-demand decode is WI-1.475b). In decode order the previous picture
is decode index − 1; covered by `pinned_probe_keeps_the_previous_frame`.
