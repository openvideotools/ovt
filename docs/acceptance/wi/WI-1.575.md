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
`export_png()`; `OVT_PARITY_OUT=<dir>` keeps the exports as `<golden>.ovt.png` for `tools/imgdiff.py`.

## Local run (2026-12-19, cloud container, Ubuntu 24.04, 4 cores, no GPU)

Mesa lavapipe `llvmpipe (LLVM 20.1.2, 256 bits)`, libplacebo v7.349.0 (pin + patch 0001), mpv v0.39.0 built against
it. `syn_h265_main10_pq_hdr` was made with the recipe-10 commands (FFmpeg n7.1.1, x265 4.1): the `.265` matches the
manifest hash `6d82a7e7…`; the `.mp4` (Ubuntu MP4Box 2.2.1) differs in hash only, frames identical.

```text
$ python3 -I tools/goldens/gen_render.py --corpora-dir /tmp/corpora      # twice: byte-identical outputs
$ OVT_CORPORA_DIR=/tmp/corpora OVT_PARITY_OUT=/tmp/parity \
    build/linux-x64-debug/render/tests/ovt_tests_render "[parity]"
All tests passed (133 assertions in 5 test cases)
$ python3 -I tools/imgdiff.py --mode hdr-parity /tmp/parity/<name>.ovt.png tests/golden/render/<name>
syn_pat_pq_patches_1000_f0_sdr   mean dE_ITP 0.0000  p99 0.0000  max 0.0000: PASS
syn_pat_pq_patches_1000_f0_hdr   mean dE_ITP 0.0000  p99 0.0000  max 0.0000: PASS
syn_h265_main10_pq_hdr_f10_sdr   mean dE_ITP 0.0036  p99 0.0000  max 2.8946: PASS
syn_h265_main10_pq_hdr_f10_hdr   (800x450 centre, #1117) bit-identical: mean, p99, max 0.0000
```

`measure()` of pq_patches_1000 f0 against `nits_reference.py` (MaxCLL 10000.0, FALL 2553.92 nits): within 1 %.

Without `--hdr-compute-peak=no` (#1116) the syn SDR capture differs by p99 39 ΔE_ITP (mpv tone-maps from the detected
peak, OVT from static metadata).

## Mac Mini run (2026-12-20, PR head 80062f2)

Machine: Mac Mini, Apple M4, MoltenVK 1.2.11, `macos-arm64-debug`, `OVT_REQUIRE_CORPORA=1`,
`syn_h265_main10_pq_hdr` freshly generated (hashes match the manifest).

| Case | mean | p99 | max | Result |
|---|---|---|---|---|
| SdrPng8 pq_patches_1000 f0 (WI-1.412 AT2) | 0 | 0 | 0 | PASS |
| HdrPng16 pq_patches_1000 f0 | 1.8e-5 | – | – | PASS |
| AT3 measure(): MaxCLL 9992 / FALL 2551.97 vs 10000 / 2553.92 | | | | PASS (< 1 %) |
| AT1 syn f10 SDR vs the lavapipe reference | 0.149 | 1.190 | 6.41 | FAIL (p99 ≤ 1.0) |
| AT2 syn f10 HDR vs the lavapipe reference | 0.294 | 1.141 | 1.88 | FAIL (p99 ≤ 0.5) |

`MVK_CONFIG_FAST_MATH_ENABLED=0` leaves the results unchanged (HDR p99 1.14083; SDR p99 1.19196, max 6.41).

Lavapipe control: with `pl_render_params.disable_builtin_scalers = true` (the same bilinear chroma upsampling done in
a shader instead of by the texture unit; scratch build) OVT on lavapipe gives SDR mean 0.064 / p99 0.85 and HDR mean
0.107 / p99 0.56 against the same references. The drift is texture-filter precision, which differs between Vulkan
implementations, not an OVT defect: a spatially varying reference only gates on the device that captured it
(spec question #1160).

## Owed

- The nightly corpora-linux results of AT1 and AT2 (lavapipe) on the merged commit. On corpora-macos (MoltenVK) AT1
  and AT2 fail against the lavapipe references until the #1160 device rule lands.
- AT1 and AT2 on MoltenVK against an mpv capture made on the Mini (`tests/oracles/mpv_capture.py`); needs mpv with
  libplacebo major 7 on the Mini. WI-1.575 is not Done until that record exists.
