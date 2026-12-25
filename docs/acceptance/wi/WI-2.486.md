# WI-2.486 acceptance record: compare while playing (WI-2.486d, #1493, #1531)

The mechanism is covered by automated tests that run in CI (`ovt_tests_app_models "[compare]"`, `gui_compare_two_files_pytest`):
slot B holds B's own frame, B follows best effort while A plays and shows "B not in step (frame N)", the pair is exact
after the stop, a B that never returns does not change A's presented and dropped frames (AT4 on the fake clock), and a
B that is A's own file decodes on the session's second decoder. What no CI job can show is the budget on the real clock
with a long-GOP B, so that record (E1, owed by reviewer D's review of #1531) comes from the Mac Mini.

**Status: recorded 2026-12-25 (Mac Mini); all four runs passed.**

## E1: A plays 10 s with and without B

Reviewer D's condition: A at its native rate in Side by side and in Difference, with B (i) a long-GOP file and (ii)
A's own file; A's dropped count with B must not be higher than without B.

```console
OVT_COMPARE_A=<A> OVT_COMPARE_B=<B or self> OVT_COMPARE_SECONDS=10 OVT_COMPARE_MODE=<1|5> \
  build/macos-arm64-release/app/tests/ovt_tests_app_models "[.compare-playback-record]"
```

- Date: 2026-12-25, about 14:10 UTC
- Machine: Mac mini, Apple M4 (10 cores, 16 GB), macOS 15.8.2, Apple clang 17.0.0
- Commit: main 9a1e5f47c16de8932c8448895d3a7e6b3fc58f64 (WI-2.486d, #1531), `macos-arm64-release`
- Decoders: hardware in every run (`ffmpeg:h264_videotoolbox` for A, `ffmpeg:hevc_videotoolbox` for B in case i)
- Load: not idle. Three CI runner jobs ran before, during and after all four runs; the load average was about 40
  (1 minute), which makes the pass stronger, not weaker.
- A: a generated 12 s 1080p30 H.264 clip with B-frames (command below), because the only H.264 1080p corpus clip,
  `syn_h264_gop60_1080p`, is 9.93 s.
- B (i): corpus `syn_h265_gop60_1080p.mp4`, a long-GOP HEVC clip. B (ii): A's own file (the session's second decoder).

| Case | Mode | Without B | With B |
|---|---|---|---|
| (i) long-GOP HEVC B | 1 Side by side | 299 presented, 0 dropped | 299 presented, 0 dropped, B max lag 1 frame |
| (i) long-GOP HEVC B | 5 Difference | 299 presented, 0 dropped | 299 presented, 0 dropped, B max lag 2 frames |
| (ii) B = A's own file | 1 Side by side | 299 presented, 0 dropped | 299 presented, 0 dropped, B max lag 1 frame |
| (ii) B = A's own file | 5 Difference | 299 presented, 0 dropped | 299 presented, 0 dropped, B max lag 1 frame |

A was made with:

```console
ffmpeg -f lavfi -i "testsrc2=size=1920x1080:rate=30,format=yuv420p" -t 12 \
  -c:v libx264 -preset medium -crf 20 -bf 3 -g 60 -movflags +faststart a.mp4
```

In every run B held frame 299 at the stop (mean lag 1.0 frames) and the pair was exact after the stop. A's dropped
count with B (0) is not higher than without B (0): the criterion is met.

A first try with the corpus clip `syn_h265_10min_1080p.mp4` as A failed before playing (`GUI-PROJ-0003: cannot open …:
the StreamIndex does not verify`) and is not counted.
