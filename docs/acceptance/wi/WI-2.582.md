# WI-2.582 acceptance record

Machine: Linux x86_64 cloud container (4 vCPU), GCC 13, `linux-x64-debug` with the bundled patched libde265 1.0.15
(`OVT_SYSTEM_DE265=OFF`, `OVT_BUILD_PLUGIN_DE265=ON`) and the system FFmpeg 6.1 libraries, date 2026-11-16. The JCT-VC
conformance corpora are not reachable from cloud containers (itu.int is blocked), so the corpus tests below ran on four
stand-in x265 streams only (8-bit, 10-bit, WPP, a conformance window); the 30-stream runs are CI's job
(`tools/fetch_corpora.py --tags fast`). Spec version: 1.0-rc35. Questions and assumptions: issue #589.

## Test 1: grid fields and block tree equal HM

`ctest -R "h265_mv_vs_hm|h265_cu_tree_vs_hm|SAO per CTB"` in `ovt_plugin_de265_map_tests` (`test_de265_map.cpp`). The
grid test now runs every `jctvc` fast stream that has an `hm-grid` golden (30 streams; was 7), less
`SLIST_A_Sony_5` (libde265 mis-decodes it, #254) and `MVCLIP_A_qualcomm_3` (nightly tier, as before). Per 4x4 cell:
`pred, qp, intra_mode_y/c, mv0/1_x/y (after the ±32767 clamp), ref0/1, tx_log2_w, tx_log2_h (new), cbf` bit 0. The CU
tree (AMP_A) and the SAO parameters (SAO_A) compare against the two `hm-cutree` goldens as before.
Found on CI's first run (listed in #589): with no worker threads a conformance window makes the plugin report the
cropped picture (a documented libde265 limit), so `CONFWIN_A` runs with one thread. RPS_C and CONFWIN_A gave
Diagnostics with an empty code (V-029); the plugin now uses `DEC-H265-0002` for libde265 warnings (chapter 07 §7.9.4)
and `DEC-H265-0003` / `DEC-H265-0004` for its own block-mapping warning and snapshot note (SPEC-ASSUMPTION #973), and
the validator check is strict on every stream (owner decision on #590, 2026-12-03). Not compared, issue #589: `cbf`
Cb/Cr (patch 0002), `partition_id` and the block tree on the other streams (no HM data).
Local run: skipped (no corpus); compiled and linked clean under `-Werror`.

## Test 2: reconstruction equals the FFmpeg hevc software decode

`ctest -R de265_recon_vs_ffmpeg` (`ovt_plugin_de265_recon_tests`, `test_de265_recon_vs_ffmpeg.cpp`): the plugin's
`PlaneStage::Reconstruction` planes against libavcodec's `hevc` decoder (one thread, `apply_cropping = 0`), picture by
picture in output order, one MD5 per plane, plus 1 thread against 4 threads. Same stream list as test 1 plus AMP_A.
Every stream, NoOutPrior_A and RAP_B included, must give the same sequence (owner decision on #590, 2026-12-03:
the checks stay strict). libde265 1.0.15 output 10 surplus pictures on NoOutPrior_A (#619) because it flushes, instead
of discarding, the pictures waiting for output at an IRAP whose NoOutputOfPriorPicsFlag is 1 (H.265 C.5.2.2); patch
0004 (`plugins/ovt-plugin-de265/patches/0004-de265-no-output-of-prior-pics.patch`, compiled with DE265_INTERNALS only,
so `ovt_plugin_de265_internals_abi` still finds the OFF library identical to upstream) fixes that in the decoder. CI's
listing also showed the test driver skipped two-byte NAL units, so the end-of-sequence units of NoOutPrior_A and RAP_B
never reached libde265 and their CRAs were decoded as mid-stream CRAs (RASL pictures output); the driver now pushes
them. On a
size mismatch the test prints both output orders (plugin POC and decode index, luma MD5 prefix).

```text
OVT_CORPORA_DIR=<stand-ins> ovt_plugin_de265_recon_tests
test cases: 2 | 0 passed | 2 skipped (MVCLIP_A, no stand-in)  -- the generator case passed: assertions: 3620 | 3620
passed
```

(4 stand-in streams: 208x120, 416x240 B-pyramid, 10-bit WPP 192x144, 200x110 with a conformance window.)

## Test 3: `bench_analysis_de265_gop60_1080p`

Not done in this PR. The budget row exists in `tests/perf/budgets.json`, but the benchmark harness (WI-0.560b) is not on
`main` and `m1-air-8gb` is a manual run. See #589 item 5.

## Fuzz target

`fuzz_plugin_push_de265` (`plugins/ovt-plugin-de265/tests/fuzz/`), seeds in `core/tests/fuzz/corpus/plugin_push_de265/`:
`ctest -R fuzz_plugin_push_de265_regress` passes; 600 randomly mutated seeds replayed without a crash or contract
violation. The 60 s libFuzzer run belongs to CI (`OVT_ENABLE_FUZZ`).
