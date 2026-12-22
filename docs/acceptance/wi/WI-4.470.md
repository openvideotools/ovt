# WI-4.470 acceptance record

Status: **done for the four real-stream tests (Mini run 2026-12-22)**; oracle and Studio comparison not run.
Fast lane, over synthetic traces:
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

```sh
# oracle: ovt hrd --format json
build/macos-arm64-debug/cli/ovt hrd --format json "$OVT_CORPORA_DIR/syn_h264_hrd_cbr.264" | jq '.frames[100].fullness_bits, .cpb_size_bits'
python3 tools/hevc_halve_bit_rate.py "$OVT_CORPORA_DIR/jctvc_HRD_A_Fujitsu_3.bit" /tmp/fujitsu_half.bit
build/macos-arm64-debug/cli/ovt hrd --format json /tmp/fujitsu_half.bit | jq '[.frames[] | select(.underflow)] | first'
```

In `ovt-studio` (View > Buffer) select frame 100 of `syn_h264_hrd_cbr` and compare the footer with the first two `jq`
values; open `/tmp/fujitsu_half.bit` and compare the first red marker with the first access unit `ovt hrd` flags.

## Mini record

Date: 2026-12-22. Machine: Mac Mini, Apple M4, macOS 15.8.2, preset `macos-arm64-debug`. Code: PR #1172 head c51cf7d.
`OVT_CORPORA_DIR` was a directory of symlinks to the three cached entries; nothing was substituted and no markers were
edited. Corpus checks: `syn_h264_hrd_cbr` .264 sha256 3c2e708e…406b matches the manifest (by hand, generated corpus);
`jctvc_HRD_A_Fujitsu_3` passes `fetch_corpora.py --verify-only`; `syn_h264_gop60_1080p` .264 b8a21f7f…ecdb and .mp4
7293709b…6bd6 match the manifest (by hand).

```text
1/8 #2849 HrdModel: AT2 one point per access unit and no marker ........ Passed 0.14 sec
2/8 #2955 HrdModel: AT1 the cursor follows the selected frame ........... Passed 0.14 sec
3/8 #3017 HrdModel: AT3 an underflow marker at the first flagged AU ..... Passed 0.14 sec
4/8 #3095 HrdModel: AT2 over the library on jctvc_HRD_A_Fujitsu_3 ....... Passed 0.46 sec
5/8 #2903 HrdModel: AT3 over the library on the Fujitsu clip, halved .... Passed 0.68 sec
6/8 #3114 HrdModel: AT4 no HRD parameters shows the empty state ......... Passed 0.26 sec
7/8 #3080 HrdModel: AT1/AT2 over the library on syn_h264_hrd_cbr ....... Passed 0.77 sec
8/8 #3054 HrdModel: AT4 over the library on syn_h264_gop60_1080p ........ Passed 0.90 sec
100% tests passed out of 8, 0 skipped; exit 0.
```

Not run for that record: the `ovt hrd --format json | jq` oracle commands and the Studio footer comparison above.
`ovt hrd` does not exist yet (WI-4.543). The oracle is `ovt_index_hrd_trace`; `ovt hrd` (WI-4.543) wraps it.

## Oracle check (Mini run 2026-12-22 at 86e6baa, 8/8, 0 skipped)

The three real-stream cases that reach `ready` call a fresh `ovt_index_hrd_trace` (second file/container/stream chain,
the panel's own schedule and NAL/VCL choice, not the model's cached buffer) and assert that the model matches it: the
fullness bits of every access unit (frame 100 included), `cpb_size_bits`, `underflow_count` and the first underflow
frame. This compares the model with the library; it is not independent of the library. Same command as above.

Date: 2026-12-22. Machine: Mac Mini, Apple M4, preset `macos-arm64-debug`, `OVT_REQUIRE_CORPORA=1`, same corpora as the
record above. Code: PR #1229 head 86e6baa9ee1bfb607729dc2cc6e6d664e682b965. 8/8 passed, 0 skipped (4 needs_corpus,
4 fast), total 5.50 s, exit 0.

```text
1/8 #2871 AT2 over the library on jctvc_HRD_A_Fujitsu_3 ........................ Passed 0.96 sec
2/8 #2859 AT3 over the library on the Fujitsu clip with a halved bit rate ...... Passed 1.03 sec
3/8 #3119 AT4 a stream without HRD parameters ................................... Passed 0.23 sec
4/8 #2873 AT4 over the library on syn_h264_gop60_1080p .......................... Passed 1.25 sec
5/8 #3037 AT2 one point per access unit and no marker ........................... Passed 0.23 sec
6/8 #2927 AT3 an underflow marker at the first flagged access unit .............. Passed 0.21 sec
7/8 #3112 AT1 the cursor follows the selected frame ............................. Passed 0.21 sec
8/8 #3129 AT1/AT2 over the library on syn_h264_hrd_cbr .......................... Passed 1.60 sec
```
