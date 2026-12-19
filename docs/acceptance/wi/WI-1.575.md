# WI-1.575 acceptance record

Spec 1.0-rc94; open spec questions #1116 and #1117 (code follows the proposed answers, `SPEC-ASSUMPTION` markers).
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

## Owed

- The nightly corpora-linux / corpora-macos results of AT1 and AT2 (lavapipe and MoltenVK) on the merged commit.
- A Mac Mini run of the whole `[parity]` set on MoltenVK with the generated `syn_h265_main10_pq_hdr`, recorded here
  (commands in the PR).
