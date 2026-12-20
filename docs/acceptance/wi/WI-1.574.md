# WI-1.574 acceptance record (chapter 14 §14.5, §14.12)

Automated: acceptance test 1 is the CTest family `decode_md5_<id>` (`ctest -R decode_md5`), one test per corpus
manifest entry whose `tests` list `md5` (204 entries; the 84 `fast` ones run in the PR lane once
`tools/fetch_corpora.py --tags fast` has filled the cache, the others nightly). Each test decodes the stream with the
playback software path and compares the cropped output with the stream's reference: the JCT-VC whole-YUV MD5 when the
manifest extracts it, AOM's per-frame list (`tests/golden/md5/<id>.md5`), else the FFmpeg decode (#1086). The helpers
are tested by `ovt_tests_decode "md5_support*"` and `"lsb_justify*"`.

This file records acceptance test 2, which needs a hardware decoder: VideoToolbox on the Mac Mini (`m1-air-8gb` class
machine, chapter 14 §14.9.2) through Remote Control. The PR does not wait for it.

## Test 2: hardware vs software, luma PSNR ≥ 50 dB (8-bit) / 56 dB (10-bit), bit-exactness recorded

Command (from a configured `macos-arm64-debug` build with `OVT_ENABLE_HW_DECODE=ON`, the default, and the fast corpora
fetched so that the three conformance streams join the five seeds):

```sh
export OVT_CORPORA_DIR="$PWD/build/corpora"  # the fetcher and the tests read the same cache
python3 tools/fetch_corpora.py --ids jvt_BA1_Sony_D,jctvc_AMP_A_Samsung_7,jctvc_WPP_A_ericsson_MAIN10_2
cmake --build --preset macos-arm64-debug --target ovt_tests_decode
build/macos-arm64-debug/core/tests/decode/ovt_tests_decode "decode_hw_vs_sw*" 2>&1 | grep -E "hw_vs_sw|FAILED|passed|failed|skipped"
```

Expected: one `hw_vs_sw <stream>: <n> pictures, ffmpeg:<codec>_videotoolbox, min luma PSNR <x> dB, bit-exact yes|no`
line per stream (eight streams; `seed_s_h265_main10_hdr10.bin` and `jctvc_WPP_A_ericsson_MAIN10_2` are the 10-bit
ones), no `FAILED`, and `All tests passed`. A skip (`no hardware playback path opened on this machine`) is a failed
acceptance test.

Machine: _pending_ (Mac Mini, macOS version, chip).
Date: _pending_. Spec version: 1.0-rc90. Commit: _pending_ (the WI-1.574 pull request head).

```text
output pending the Mini run
```

Result: _pending_.

MediaCodec (`pixel-tablet`, `[needs-android]`) and VA-API (`linux-x64-ref`) run the same test case where the device
exists; elsewhere every stream prints `no hardware path on this machine` and the test case skips.
