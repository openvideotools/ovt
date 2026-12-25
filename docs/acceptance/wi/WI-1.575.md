# WI-1.575 acceptance record

Spec 1.0-rc95; spec questions #1116 and #1117 were settled by spec pass 70 (#1120).
Tests: `render/tests/test_render_parity.cpp` (`ovt_tests_render`); references `tests/golden/render/`, made by
`tools/goldens/gen_render.py` and re-checked in the oracle image by the `goldens-render` workflow.

| Acceptance test | Automated test | Lane |
|---|---|---|
| 1. `syn_h265_main10_pq_hdr` f10, SDR target, p99 ΔE_ITP ≤ 1.0 vs mpv | `render_test_parity: AT1 syn_h265_main10_pq_hdr f10 SDR target matches mpv` | `[needs-corpus]`: nightly corpora-linux (lavapipe) and corpora-macos (MoltenVK) |
| 2. same frame, HDR (PQ) target, p99 ΔE_ITP ≤ 0.5 vs mpv | `render_test_parity: AT2 syn_h265_main10_pq_hdr f10 HDR (PQ) target matches mpv` | as AT1 |
| 3. `syn_pat_pq_patches_1000` f0, `measure()` MaxCLL / FALL within 1 % of `nits_reference.py` | `render_test_parity: AT3 measure() of pq_patches_1000 f0 within 1 % of nits_reference.py` | `[fast]`, every PR |
| WI-1.412 AT2: `pq_patches_1000`, `SdrPng8` with BT.2390 vs mpv (p99 ≤ 1.0, mean ≤ 0.3) | `render_test_parity: SdrPng8 of pq_patches_1000 f0 matches mpv (WI-1.412 AT2)` | `[fast]`, every PR |
| (HDR twin of the above, p99 ≤ 0.5) | `render_test_parity: HdrPng16 of pq_patches_1000 f0 matches mpv` | `[fast]`, every PR |

Each case decodes the frame through the core software playback path, renders it offscreen and exports it with
`export_png()`; `OVT_PARITY_OUT=<dir>` keeps the exports as `<golden>.ovt.png` for `tools/imgdiff.py`. AT1 and AT2 use the
committed references only on the Vulkan device recorded in `render-parity.json`; on another device they compare with
mpv captures made there (`OVT_PARITY_MPV_DIR`, from `tests/oracles/mpv_capture.py`) or skip (#1160).

## Local run (2026-12-19, cloud container, lavapipe `llvmpipe (LLVM 20.1.2, 256 bits)`)

libplacebo v7.349.0 (pin + patch 0001), mpv v0.39.0; `syn_h265_main10_pq_hdr` from the recipe-10 commands (FFmpeg
n7.1.1, x265 4.1; `.265` matches the manifest, `.mp4` differs in hash only). `gen_render.py` run twice: byte-identical.
`ovt_tests_render "[parity]"`: all 5 cases pass. ΔE_ITP (mean / p99 / max): patches SDR and HDR 0 / 0 / 0; syn f10 SDR
0.0036 / 0 / 2.89; syn f10 HDR (800x450 centre) 0 / 0 / 0. `measure()` within 1 % of MaxCLL 10000.0, FALL 2553.92.
Without `--hdr-compute-peak=no` the syn SDR capture differs by p99 39 (mpv tone-maps from the detected peak).

## Mac Mini run (2026-12-20, head 80062f2, Apple M4, MoltenVK 1.2.11, debug, `OVT_REQUIRE_CORPORA=1`)

Patches SDR 0 / 0 / 0 and HDR mean 1.8e-5: PASS. AT3 MaxCLL 9992, FALL 2551.97: PASS. Against the lavapipe
references AT1 0.149 / 1.190 / 6.41 (FAIL, p99 ≤ 1.0) and AT2 0.294 / 1.141 / 1.88 (FAIL, p99 ≤ 0.5); unchanged with
`MVK_CONFIG_FAST_MATH_ENABLED=0`. Control: on lavapipe with `pl_render_params.disable_builtin_scalers = true` (the same
bilinear chroma upsampling in a shader instead of the texture unit) AT1 gives p99 0.85 and AT2 p99 0.56. The drift is
texture-filter precision, which differs between Vulkan implementations (#1160), not an OVT defect.

## Owed

- The nightly corpora-linux results of AT1 and AT2 (lavapipe) on the merged commit. On corpora-macos (MoltenVK) AT1
  and AT2 skip until that runner has mpv (#1160).
- AT1 on MoltenVK vs a Mini capture from the pinned mpv 0.39 / libplacebo 7.349 (AT2 vs mpv 0.42 on the Mini, 12-21:
  p99 0.0000, max 0.018; mpv 0.42 is no SDR oracle, p99 113 vs the references). WI-1.575 is not Done until then.
