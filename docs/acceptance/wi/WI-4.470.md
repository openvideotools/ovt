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

The oracle is `ovt hrd --format json`. For `syn_h264_hrd_cbr` and `jctvc_HRD_A_Fujitsu_3`:

```sh
cmake --build --preset macos-arm64-debug --target ovt_tests_app_models ovt
ctest --preset macos-arm64-debug -R "HrdModel: AT" -L gui --output-on-failure   # runs the [needs-corpus] cases
build/macos-arm64-debug/cli/ovt hrd --format json "$OVT_CORPORA_DIR/syn_h264_hrd_cbr.264" | jq '.frames[100].fullness_bits, .cpb_size_bits'
```

Open the same clip in `ovt-studio`, View > Buffer, select frame 100 in the Timeline and compare the footer
(fullness in bits and percent) with the two `jq` values; for the Fujitsu clip with halved `bit_rate_value_minus1`
(chapter 14 §14.11 phase 4) compare the first red marker with the first access unit of `DEC-HRD-0011`.

Date / machine / output: _to be filled in by the Mini run._
