# WI-4.544 acceptance record

Spec version: see the PR body. Both Given/When/Then lines are automated (`cli/tests/test_doctor.cpp`, label `fast`).

| # | Line | Test |
|---|---|---|
| 1 | `ovt doctor --no-gpu -f json` exits 0 and `gpu_json == "{}"` | `ovt doctor --no-gpu -f json exits 0 with gpu_json == {}` |
| 2 | Without an HEVC plugin a Warning `DEC-PLUGIN-0001` names `h265` | `ovt doctor reports DEC-PLUGIN-0001 for a missing analysis plugin` |

The hardware decoder rows are `unavailable` on a Linux container without VA-API; `ok` rows (VideoToolbox, VA-API,
MediaCodec) need a device and are not asserted by the fast tests. Optional manual rows, to be recorded on a machine with
the hardware:

```console
$ ovt doctor --no-gpu --format json | jq '.result.hw_decoders'
$ ovt doctor --format text          # on a desktop session: GPU devices and display HDR capability
$ ovt doctor --decode-test <file.mp4>
```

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
