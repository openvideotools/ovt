# WI-1.470 acceptance record

Status: **AT1 automated; AT2 (real time on the Mac Mini) owed.** Playback at 1× in OVT Studio. The roadmap block of
WI-1.470 lands with a later spec pass; the accepted definition is issue #1368 (SPEC-ASSUMPTION(#1368) in the code).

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
reopens the file on another track (`test_playback.cpp`). `CoreFrameDecoder` steps over a few pictures instead of seeking (`test_picture_decode_feed.cpp`).

## AT2: real time on the Mac Mini (owed)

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

Result: (owed)
