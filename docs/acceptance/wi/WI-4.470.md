# WI-4.470 acceptance record

Status: **pending (Mini record owed for the real-stream lines)**. The model and its jobs are tested in the fast lane over
HrdTrace FlatBuffers built in the test; the same checks over the library on the corpus clips are `[needs-corpus]`.

## Automated (fast lane, `app/tests/models/test_hrd_model.cpp`, `app/tests/qml/tst_buffer_panel.qml`)

| Acceptance line | Test |
|---|---|
| AT1: frame 100 selected, the cursor is at access unit 100, fullness in bits and percent of `CpbSize` (rounded to 0.1) are the trace's | `HrdModel: AT1 the cursor follows the selected frame with its fullness and percentage` |
| AT2: one point per access unit, no marker | `HrdModel: AT2 one point per access unit and no marker` |
| AT3: a red underflow marker at the first flagged access unit | `HrdModel: AT3 an underflow marker at the first flagged access unit, double-click seeks` |
| AT4: no HRD parameters shows "No HRD parameters in this stream" and no failed job | `HrdModel: AT4 a stream without HRD parameters shows the empty state and no failed job` |

```sh
ctest --preset linux-x64-debug -R "HrdModel:|BufferPanel" --output-on-failure
```

## On the real streams (owed on the Mini; the corpus is not in the cloud container)

A skipped `[needs-corpus]` case is **not a pass**: run with `OVT_REQUIRE_CORPORA=1`, which turns a missing corpus clip into a
failure, and record the count of cases that ran (all four below must show as passed, none skipped).

| Acceptance line | Real-stream test |
|---|---|
| AT1 | `HrdModel: AT1/AT2 over the library on syn_h264_hrd_cbr (recipe 65)` |
| AT2 | `HrdModel: AT2 over the library on jctvc_HRD_A_Fujitsu_3: one point per access unit, no marker` |
| AT3 | `HrdModel: AT3 over the library on the Fujitsu clip with a halved bit rate: an underflow marker` |
| AT4 | `HrdModel: AT4 over the library on syn_h264_gop60_1080p (recipe 26, no HRD parameters)` |

The AT3 patched copy is made by the test itself with `tools/hevc_halve_bit_rate.py in.bit out.bit` (halves every
`bit_rate_value_minus1` of the SPS VUI HRD; unit-tested in `tools/tests/test_hevc_halve_bit_rate.py`). The test needs
`python3` (or `$OVT_PYTHON`) on the machine.

```sh
export OVT_REQUIRE_CORPORA=1
cmake --build --preset macos-arm64-debug --target ovt_tests_app_models ovt
ctest --preset macos-arm64-debug -R "HrdModel: A" -L gui --output-on-failure   # expect 4 + the fast cases passed, 0 skipped
```

The oracle is `ovt hrd --format json`:

```sh
build/macos-arm64-debug/cli/ovt hrd --format json "$OVT_CORPORA_DIR/syn_h264_hrd_cbr.264" | jq '.frames[100].fullness_bits, .cpb_size_bits'
python3 tools/hevc_halve_bit_rate.py "$OVT_CORPORA_DIR/jctvc_HRD_A_Fujitsu_3.bit" /tmp/fujitsu_half.bit
build/macos-arm64-debug/cli/ovt hrd --format json /tmp/fujitsu_half.bit | jq '[.frames[] | select(.underflow)] | first'
```

Open `syn_h264_hrd_cbr` in `ovt-studio`, View > Buffer, select frame 100 in the Timeline and compare the footer (fullness
in bits and percent of CpbSize) with the two `jq` values of the first command. Open `/tmp/fujitsu_half.bit` and compare the
first red marker with the first access unit `ovt hrd` flags (`DEC-HRD-0011`).

Date / machine / output: _to be filled in by the Mini run._
