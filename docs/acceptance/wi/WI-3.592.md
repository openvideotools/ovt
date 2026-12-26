# WI-3.592 acceptance record

Machine: cloud container, Ubuntu 24.04 x86_64 (4 vCPU), GCC 13.3 debug build, FFmpeg 6.1.1 (libzimg 3.0.5, libx264 164),
system packages plus flatbuffers 25.2.10 and libvmaf 3.0.0 built from source. Date: 2026-12-25.
Spec edits: not in this PR; carried as a patch for the spec pass (`SPEC-ASSUMPTION(#1536)`).
Rulings: spec question #1536 (Reviewer D, comments 8057794883, 8057938702, `SPEC-ASSUMPTION(#1536)` in the tests);
bug #1537 (coded source timing) is open and not fixed here.

## Acceptance tests

| AT | Test | Result here |
|---|---|---|
| 1 | `WI-3.592 AT1: a 10-bit PQ frame normalised to LinearLight is within 1e-5 of exact PQ math, zscale within 1e-4` | max abs delta vs exact double-precision math 3.4e-6 (limit 1e-5, 1.0 = 10 000 cd/m2); vs zscale below 1e-4 |
| 1 | `WI-3.592 AT1: the PQ EOTF stays within its float32 bound for all 1024 10-bit codes` | worst error / bound 0.40 |
| 2 | `WI-3.592 AT2: syn_align_drop7 aligns to +7, and to -7 with the streams swapped` (`[needs-corpus]`) | +7 and -7, confidence 0.856, status ok, `VQ-ALIGN-0004`, no `VQ-ALIGN-0001` |
| 2 | `WI-3.592 AT2: two frames duplicated mid-stream ...` (`[needs-corpus]`) | global offset 0, segment (RAP, -2) found, `VQ-ALIGN-0004` |
| 2 | `WI-3.592 AT2 regression: low-motion content ...` | +7, `low_confidence`, confidence < 0.05, `VQ-ALIGN-0001` (the old fixture's behaviour) |
| 3 | `WI-3.592 AT3: syn_metrics_scale_range_pair ...` (`[needs-corpus]`) | dither none: within 0.001 dB of the oracle; default dither: within 0.05 dB (0.044 to 0.049 dB lower) |

The `[needs-corpus]` tests were run here on corpus entries generated locally with the recipes (first 6 of 12 frames for
the 1080p pair; the 60-frame `syn_align_drop7` pair of the new recipe 24). They run in the nightly `corpora-*` jobs.

## What the tests found (see the issues)

- zimg's own PQ EOTF is off by up to 4.4e-5 relative from exact math (ours 1.6e-5 on the fixture), so zscale cannot
  carry a 1e-5 limit: #1536.
- On `testsrc2` content (recipe 24 before this PR) S(7) = 0.999998 and the next best offset scored 0.998493, so the
  confidence was 0.0015 and the status `low_confidence`. Recipe 24 now blends fixed-seed per-frame block noise into
  the reference: neighbour-frame signature NCC 0.144, confidence 0.856 (S(7) = 0.999988). #1536.
- The coded source read `syn_align_drop7.264` as 1 fps, so only 2 pairs were scored (#1537, fixed by #1540). With the
  fix the AT2 tests assert 53 scored pairs in both directions. `VQ-ALIGN-0003` is correctly absent: its condition is
  ref_frames != dist_frames + offset and 60 = 53 + 7. A fixture where it fires is a follow-up.
- FR-VQ-002's FFmpeg command (`scale=...:flags=bicubic,scale=in_range=full:out_range=limited`) converts the range
  twice (Y-PSNR 29.2 dB) and swscale's bicubic differs from zimg's default by about 0.4 dB on this pair
  (single-pass range-aware ffmpeg: 37.52 dB on frame 0 against OVT 37.06 dB). AT3 therefore uses an independent
  double-precision oracle in the test (`matched_range_psnr_y`): Mitchell B = C = 1/3, centre-aligned, full to
  limited range, rounding to 8 bits.

## Goldens and fixtures

- `core/tests/metrics/golden/pq10_linear_zscale.json.gz` (40 KB): made by
  `python3 -I tests/oracles/zscale_ref.py pq-linear -o core/tests/metrics/golden/pq10_linear_zscale.json.gz` with the
  container FFmpeg 6.1.1 and libzimg 3.0.5 (both recorded in the file as `ffmpeg_version`, `zimg_version`). The pinned
  oracle FFmpeg is built without libzimg, so the golden is a cross-check only (1e-4).
- Recipe 24 (`tests/corpora/synthetic/recipes.json`, spec §14.3.3 row 24) is new; the manifest hashes of
  `syn_align_drop7` are rebuilt in the oracle image (generate.py run twice, same hash), see the PR.

## Bench rows

`bench_metrics_normalize_1080p_pq` (counter `fps`, budget 120 fps on M1) and `bench_metrics_align` (real time,
500 ms on M1) are in `tests/perf/metrics/bench_metrics.cpp` and run; the budgets are measured on the Mini. Debug
build here: `bench_metrics_align` 9.4 ms; the normalisation row is not meaningful in a debug build. Each uses the WI's
input (`syn_h265_main10_pq_hdr.mp4`, `syn_align_drop7`) when the corpus cache has it and a synthetic stand-in
otherwise; the benchmark label says which ran. Here `bench_metrics_align` ran on `syn_align_drop7` (4.3 ms, debug
build) and the normalisation row on the stand-in.

## WI-3.304

AT1 and AT5 of WI-3.304 (`syn_align_drop7` aligns to +7, and swapped to -7) are closed by AT2 above once the nightly
runs it on the rebuilt fixture.
