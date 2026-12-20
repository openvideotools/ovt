# WI-4.544 acceptance record

Spec version: see the PR body. Both Given/When/Then lines are automated (`cli/tests/test_doctor.cpp`, label `fast`).

| # | Line | Test |
|---|---|---|
| 1 | `ovt doctor --no-gpu -f json` exits 0 and `gpu_json == "{}"` | `ovt doctor --no-gpu -f json exits 0 with gpu_json == {}` |
| 2 | Without an HEVC plugin a Warning `DEC-PLUGIN-0001` names `h265` | `ovt doctor reports DEC-PLUGIN-0001 for a missing analysis plugin` |

The hardware decoder rows are `unavailable` on a Linux container without VA-API; `ok` rows (VideoToolbox, VA-API,
MediaCodec) need a device and are not asserted by the fast tests. The GPU probe runs in a re-executed `ovt doctor
--gpu-probe-child` process (posix_spawn, never a bare fork), so a crashing loader is a `fail` row; the fast test
`ovt doctor with the GPU probe exits 0` asserts `available == true` where `OVT_REQUIRE_VULKAN` is set (CI, lavapipe).

Manual rows for a machine with the hardware (Mac Mini, macOS, Apple silicon; run from a build of this PR's head):

```console
build/macos-arm64-debug/cli/ovt doctor --format json | jq '.result.hw_decoders, (.result.gpu_json | fromjson | {available, devices}), .diagnostics'
build/macos-arm64-debug/cli/ovt doctor --format text | sed -n '/^hardware decoders/,/^cpu/p'
build/macos-arm64-debug/cli/ovt doctor --strict --format json > /dev/null; echo "exit=$?"
```

Expected: `hw_decoders` rows `ok ffmpeg:h264_videotoolbox` and `ok ffmpeg:hevc_videotoolbox` (H.264 and HEVC at 1080p and 2160p; AV1 `ok` only on a chip with AV1 decode), `libplacebo/Vulkan: ok` with the MoltenVK Apple device in the text form, and `exit=0`.
To record: paste the three outputs, date and machine under this heading.

Local run, Linux x64 container (Ubuntu 24.04, GCC 13, llvmpipe), preset `linux-x64-debug`:

```console
$ ctest -R "ovt doctor"
100% tests passed, 0 tests failed out of 9
$ ovt doctor --text | sed -n '/^gpu/,/^cpu/p'
gpu
  libplacebo/Vulkan: ok
  device llvmpipe (LLVM 20.1.2, 256 bits) (software, Vulkan 1.4.318)
  display: hdr_capable=false max_nits=0 headroom=1 primaries=unknown source=none (not implemented: display probe ...)
$ ovt doctor --no-gpu --decode-test core/tests/data/container_stream/av1.ivf    # hw_decoders gains:
decode-test ffmpeg:av1: ok 8 frames, 5453.2 fps
decode-test dav1d: ok 8 frames, 6398.1 fps
```
