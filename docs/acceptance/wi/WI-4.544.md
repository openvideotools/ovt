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

Expected: `hw_decoders` rows `ok ffmpeg:h264_videotoolbox` and `ok ffmpeg:hevc_videotoolbox` (H.264 and HEVC at 1080p
and 2160p; AV1 `ok` only on a chip with AV1 decode), `libplacebo/Vulkan: ok` with the MoltenVK Apple device in the
text form, and `exit=0`.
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

## Mac Mini record

Date: 2026-12-20. Head: 389d530 (later heads only change the GPU-probe child exit path and one macOS
warning fix; the probe results are unaffected). Machine: Mac Mini, Apple M4 (arm64), macOS 15.8.2.
Preset: `macos-arm64-debug`, bare build-tree binary.

```console
build/macos-arm64-debug/cli/ovt doctor --format json | jq '.result.hw_decoders, (.result.gpu_json | fromjson | {available, devices}), .diagnostics'
["h264 1080p: ok ffmpeg:h264_videotoolbox","h264 2160p: ok ffmpeg:h264_videotoolbox","h265 1080p: ok ffmpeg:hevc_videotoolbox","h265 2160p: ok ffmpeg:hevc_videotoolbox","av1 1080p: unavailable (no hardware decoder for this codec)","av1 2160p: unavailable (no hardware decoder for this codec)"]
{"available": true, "devices": [{"api_version":"1.2.296","device_id":252183049,"driver_version":10211,"name":"Apple M4","type":"integrated","vendor_id":4203}]}
[{"severity":"Info","code":"CLI-0012","message":"HDR display is not available: display has no EDR headroom"},{"severity":"Warning","code":"DEC-PLUGIN-0001","message":"decoder plugin not installed (h264)"},{"severity":"Warning","code":"DEC-PLUGIN-0001","message":"decoder plugin not installed (h265)"}]
build/macos-arm64-debug/cli/ovt doctor --format text | sed -n '/^hardware decoders/,/^cpu/p'
hardware decoders
  h264 1080p: ok ffmpeg:h264_videotoolbox
  h264 2160p: ok ffmpeg:h264_videotoolbox
  h265 1080p: ok ffmpeg:hevc_videotoolbox
  h265 2160p: ok ffmpeg:hevc_videotoolbox
  av1 1080p: unavailable (no hardware decoder for this codec)
  av1 2160p: unavailable (no hardware decoder for this codec)
gpu
  libplacebo/Vulkan: ok
  device Apple M4 (integrated, Vulkan 1.2.296)
  display: hdr_capable=false max_nits=0 headroom=1 primaries=unknown source=NSScreen (display has no EDR headroom)
cpu features: NEON_BF16, NEON, NEON_WITHOUT_AES, EMU128
build/macos-arm64-debug/cli/ovt doctor --strict --format json > /dev/null; echo "exit=$?"
exit=0
```

`DEC-PLUGIN-0001` appears because the bare build-tree binary runs without `OVT_PLUGIN_PATH` (the plugins are built in
`plugins/lib`). The headless, non-EDR display explains the `CLI-0012` Info. The probe ran in the re-executed child
process (`libplacebo/Vulkan: ok` on Metal through MoltenVK), which is what the macOS fork trap would have broken.
