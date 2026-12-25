# WI-1.470 acceptance record

Status: **AT1 automated; AT2 passed on the Mac Mini (2026-12-24, main 9177472).** Playback at 1× in OVT Studio. The
roadmap block of WI-1.470 lands with a later spec pass; the accepted definition is issue #1368 (SPEC-ASSUMPTION(#1368) in
the code).

## AT1: pacing with a fake clock (CI)

`WI-1.470 AT1: a fake clock presents every frame at its due tick with 0 drops` in `app/tests/models/test_playback.cpp`
(binary `ovt_tests_app_models`, `ovt_tests_app_models "[playback]"`): a `PlaybackController` over a real opened file
(`core/tests/data/container_stream/h264.mp4`) with a fake `PlaybackClock`. One nanosecond before a frame's due time
nothing moves; at it the Selection is that frame (origin `playback`), in display order; the last frame stops playback;
`droppedFrames` is 0. The same chain with the Picture feed behind it (`WI-1.470: the Picture feed behind playback shows
every frame, and the GUI thread never waits`) shows every frame with one decode job in flight. The software path of
`syn_h264_gop60_1080p` is the decoder of AT2 below; the pacing logic does not depend on the codec.

Also automated: late ticks skip frames and count them, a step / a jump / closing the file pauses, play from the last
frame starts over (`test_playback.cpp`); Space, the toolbar button and the menu action (`app/tests/qml/tst_playback.qml`);
Space (#1419): a tap plays or pauses on release, Space held while dragging pans, auto-repeat and a focused text field
are ignored, and a rebound key fires on press (`tst_playback.qml`, `test_playback.cpp` `SpaceTap`); the script
`test_playback.py` has its own CTest entry `gui_playback_pytest` that fails on any skip; playback stops when a project
reopens the file on another track (`test_playback.cpp`). `CoreFrameDecoder` steps over a few pictures instead of
seeking (`test_picture_decode_feed.cpp`).

## AT2: real time on the Mac Mini

Build with the test IPC (`-DOVT_ENABLE_TEST_IPC=ON`). The app opens the playback decoder with hardware first, so the
hardware run is an H.264 or H.265 corpus clip (`syn_h264_gop60_1080p.mp4`, VideoToolbox); the software path is a clip
VideoToolbox declines on that machine (an AV1 corpus clip such as `syn_av1_*` on an M1/M2; if every clip decodes in
hardware, record only the hardware run and say so). `<clip>` is the path of the file.

```sh
# Hardware path: 0 drops expected.
OVT_PLAYBACK_FILE=<hw clip> OVT_PLAYBACK_SECONDS=10 OVT_PLAYBACK_MAX_DROPS=0 \
QT_QPA_PLATFORM=offscreen python3 -m pytest app/tests/scripts/test_playback.py -v -s -rs \
  --ovt-studio "<build>/app/OVT Studio.app/Contents/MacOS/OVT Studio"

# Software path: report only; note the drop count it prints.
OVT_PLAYBACK_FILE=<sw clip> OVT_PLAYBACK_SECONDS=10 \
QT_QPA_PLATFORM=offscreen python3 -m pytest app/tests/scripts/test_playback.py -v -s -rs \
  --ovt-studio "<build>/app/OVT Studio.app/Contents/MacOS/OVT Studio"
```

The script prints `playback: <clip> <fps> fps, <s> s, frames a -> b, presented N, dropped D`. Record date, machine,
commit, the printed lines and, from the log, the `OVT: playback stopped (...)` line. On a real display (not
offscreen) also watch the Timeline cursor and the picture for a few seconds.

Result: **PASS**, three runs, each on the first attempt, with `OVT_PLAYBACK_SECONDS=10` and `OVT_PLAYBACK_MAX_DROPS=0`.

Machine Mac16,10 (Mac mini M4), date 2026-12-24, commit `9177472a59536384561a1e0a165a3ccab6d22d40` of main (clean tree,
no patches), `macos-arm64-release` with `OVT_ENABLE_TEST_IPC=ON`. The command is the one above; `--ovt-studio` pointed
at a wrapper that only execs the release binary and logs its stderr. Two CI jobs ran on the machine throughout (the
load stayed at 11 to 14, memory pressure 1).

1. H.264 offscreen (`syn_h264_gop60_1080p.mp4`, decoder `ffmpeg:h264_videotoolbox`):

   ```text
   playback: syn_h264_gop60_1080p.mp4 25.00 fps, 10.02 s, frames -1 -> 250, presented 250, dropped 0, ended at the end of the stream: False
   OVT: playback stopped (paused): 250 of 299 scheduled frames reached the Picture panel, 0 dropped, 10019 ms; a selection took 2.4 ms on average, 18.6 ms at most; 0 frames skipped by late ticks; a picture reached the panel 14.0 ms after its selection on average, 45.2 ms at most, 1 later than one frame period
   ```

2. AV1 offscreen (`syn_av1_tools_all.ivf`, decoder `dav1d`: VideoToolbox declined AV1, so this is the software path):

   ```text
   playback: syn_av1_tools_all.ivf 30.00 fps, 10.00 s, frames -1 -> 59, presented 59, dropped 0, ended at the end of the stream: True
   OVT: playback stopped (end of stream): 58 of 59 scheduled frames reached the Picture panel, 0 dropped, 1971 ms; a selection took 2.4 ms on average, 8.7 ms at most; 0 frames skipped by late ticks; a picture reached the panel 3.0 ms after its selection on average, 14.3 ms at most, 0 later than one frame period
   ```

3. H.264 in a frontmost cocoa window (console unlocked):

   ```text
   playback: syn_h264_gop60_1080p.mp4 25.00 fps, 10.01 s, frames -1 -> 250, presented 250, dropped 0, ended at the end of the stream: False
   OVT: playback stopped (paused): 250 of 299 scheduled frames reached the Picture panel, 0 dropped, 10011 ms; a selection took 2.0 ms on average, 5.9 ms at most; 0 frames skipped by late ticks; a picture reached the panel 6.2 ms after its selection on average, 14.4 ms at most, 0 later than one frame period
   ```

Notes:

- Run 2 shows 59 presented in the script's line and 58 of 59 in the application's line. At the end of the stream
  playback stops right after it selects the last frame (the log line is written then), and that frame's picture reaches
  the panel a few milliseconds later; the script reads `Playback.presentedFrames` after the stop, so it includes it. In
  the paused runs the two agree (250).
- Run 1's slowest picture (45.2 ms after its selection) was longer than one frame period but was still presented.
- Not observed: nobody watched the Timeline cursor and the picture by eye, and no screenshots were taken.
- History: the first Mini run (35554e7) failed (199 of 250 presented, 49 dropped): the end of a decode job reached the
  GUI thread only at the next 50 ms tick of `JobsModel` (#1474 fixed it).
