# WI-4.470 acceptance record

Status: **pending (Mini record owed for the real-stream lines)**. Fast lane, over synthetic traces:
`ctest --preset linux-x64-debug -R "HrdModel:|BufferPanel"`.

## On the real streams (owed on the Mini; the corpus is not in the cloud container)

A skipped `[needs-corpus]` case is **not a pass**: run with `OVT_REQUIRE_CORPORA=1`, which turns a missing corpus clip
into a failure, and record the count of cases that ran (all four below must show as passed, none skipped).

| Acceptance line | Real-stream test |
|---|---|
| AT1 | `HrdModel: AT1/AT2 over the library on syn_h264_hrd_cbr (recipe 65)` |
| AT2 | `HrdModel: AT2 over the library on jctvc_HRD_A_Fujitsu_3: one point per access unit, no marker` |
| AT3 | `HrdModel: AT3 over the library on the Fujitsu clip with a halved bit rate: an underflow marker` |
| AT4 | `HrdModel: AT4 over the library on syn_h264_gop60_1080p (recipe 26, no HRD parameters)` |

The AT3 test makes its patched copy with `tools/hevc_halve_bit_rate.py` (needs `python3` or `$OVT_PYTHON`).

```sh
export OVT_REQUIRE_CORPORA=1
cmake --build --preset macos-arm64-debug --target ovt_tests_app_models ovt
ctest --preset macos-arm64-debug -R "HrdModel: A" -L gui --output-on-failure   # expect 4 + the fast cases passed, 0 skipped
```

Oracle, `ovt hrd --format json`:
```sh
build/macos-arm64-debug/cli/ovt hrd --format json "$OVT_CORPORA_DIR/syn_h264_hrd_cbr.264" | jq '.frames[100].fullness_bits, .cpb_size_bits'
python3 tools/hevc_halve_bit_rate.py "$OVT_CORPORA_DIR/jctvc_HRD_A_Fujitsu_3.bit" /tmp/fujitsu_half.bit
build/macos-arm64-debug/cli/ovt hrd --format json /tmp/fujitsu_half.bit | jq '[.frames[] | select(.underflow)] | first'
```

In `ovt-studio` (View > Buffer) select frame 100 of `syn_h264_hrd_cbr` and compare the footer with the first two `jq`
values; open `/tmp/fujitsu_half.bit` and compare the first red marker with the first access unit `ovt hrd` flags.

Date / machine / output: _to be filled in by the Mini run._
