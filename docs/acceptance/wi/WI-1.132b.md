# WI-1.132b record: Y4M open to first picture (AT1 budget), Mac Mini

Machine: Mac Mini (Apple M4), macOS 15.8.2, Qt `offscreen` platform (no window). Date: 2026-12-30 22:50 Pacific.
Commit measured: 4923a849fd4edb9714edb6c37ef17e202576b0e9 (#2047's head, built before the merge; it was merged unchanged as 864ad79,
with main moved on by other work), plus `measure-open.patch` (one-frame Y4M, prints the time; applied, then reverted).
Build: `macos-arm64-release` with `-DOVT_BUILD_GUI=ON`. Load average 2.83 / 2.97 / 5.53; no CI job running. Full run notes:
`wi-1.132b-open-time.md` in the project files.

Command, five times:

```sh
QT_QPA_PLATFORM=offscreen build/macos-arm64-release/app/tests/ovt_tests_app_models \
  "StreamSession WI-1.132b AT1*" 2>&1 | grep -E "OVT_Y4M_OPEN_TO_FIRST_PICTURE_MS|passed|failed"
```

| Run | Open to first picture (ms) |
|---|---|
| 1 (cold caches) | 6.7 |
| 2 | 4.7 |
| 3 | 4.7 |
| 4 | 4.7 |
| 5 | 4.7 |

**Median 4.7 ms, worst 6.7 ms, against the 500 ms budget (NFR-002, `bench_gui_open_first_frame`): PASS.**

## What the number measures

- Starts: just before `Project::openFile` is called in the test, on a Y4M file already written to disk.
- Ends: when `PictureDecodeFeed` hands the decoded frame 0 to its sink, the first time the test's event loop sees it.
  It covers the session job (file open, container open as `y4m`, stream open, no index build), the decoder open
  (decoder id `raw`), the decode of frame 0 and the copy into a `PictureFrame`. The test's event-loop polling (about 1 ms
  steps) is included.
- Not included: drawing. The test replaces the Picture host with a sink, so there is no GPU upload, no render and no
  window. Process start-up and QML loading are not included either.
- The file is one 16x16 frame of 8-bit 4:2:0, so the time is tiny because the decode is tiny. It shows that the
  raw path adds no fixed delay (no index build, no plugin load); it says nothing about a 1080p Y4M file's decode or
  upload time. That first-frame time belongs to `bench_gui_open_first_frame` (WI-0.560, WI-2.171d), not to this item.

The budget AT1 asks for is therefore met for what the host test can observe. A drawn first frame on the device lane is
covered by `DecodePictureTest.y4mFileShowsItsFirstPicture` (colour bars on screen), which has no timing.
