# WI-2.171 acceptance record (parts a–d; chapter 7 §7.6.3)

Automated: acceptance tests 1 and 3 (`ovt_tests_decode`, WI-2.171c), the part a contract test
(`ovt_tests_analysis "[plugins]"`), the part b framemd5 test (`ovt_plugin_ffmpeg_smoke_tests "ffmpeg playback*"`).
Acceptance test 4 is `ovt_tests_decode "ovt_decoder: AT4*"` and runs on every CI platform (a machine without hardware
AV1 takes the libdav1d fallback; one with it reports the hardware path). This file records acceptance test 2, which
needs VideoToolbox (`m1-air-8gb` class machine, chapter 14 §14.9.2): the Mac Mini runs it through Remote Control.

## Test 2: `prefer_hw = 1` on macOS opens VideoToolbox, first picture ≤ 500 ms (§0.7.4)

Command (from a configured `macos-arm64-debug` build with `OVT_ENABLE_HW_DECODE=ON`, the default):

```console
$ cmake --build --preset macos-arm64-debug --target ovt_tests_decode
$ build/macos-arm64-debug/core/tests/decode/ovt_tests_decode "ovt_decoder: prefer_hw = 1*" -s 2>&1 | grep -E "id :=|first.count|passed|failed"
```

Expected: `id := "ffmpeg:h264_videotoolbox"`, `first.count() := <n>` with n ≤ 500, `All tests passed`. The test
SKIPs (not passes) when VideoToolbox does not open; a skip here is a failed acceptance test.

Machine: _pending_ (Mac Mini, macOS version, chip).
Date: _pending_. Spec version: 1.0-rc88. Commit: _pending_ (the WI-2.171d pull request head).

```console
_output pending the Mini run_
```

Result: _pending_.

MediaCodec (`pixel-tablet`) and VA-API (`linux-x64-ref`) have no acceptance line of their own in WI-2.171; their
paths are exercised by the same test case where the device exists (reported id `ffmpeg:h264_mediacodec` /
`ffmpeg:h264_vaapi`) and fall back to software elsewhere.
