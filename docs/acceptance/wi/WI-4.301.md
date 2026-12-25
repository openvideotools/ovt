# WI-4.301 acceptance record (HDR domain metrics: PU21-PSNR/SSIM and ΔE-ITP)

Split at the 1 500-line cap (§16.2.6): part a = `pu21_psnr`, `pu21_ssim` (acceptance test 1, `run_pu21.m`); part b =
`de_itp` (acceptance tests 2 and 3, `de_itp_ref.py`). WI-4.301 is Done only when both have merged. Part b adds its
rows to this record.

Machine: cloud container, Ubuntu 24.04 x86_64 (4 vCPU Intel Xeon 2.1 GHz), GCC 13.3 debug build
(`linux-x64-debug`, system packages plus flatbuffers 25.2.10 and libvmaf 3.0.0 from source), GNU Octave 8.4.0 with
the image package (Ubuntu packages `octave`, `octave-image`). Date: 2026-12-25. Spec version: 1.0-rc118.
Spec question: #1542 (every assumption below).

| Acceptance test | Test or record |
|---|---|
| 1. `syn_metrics_pq_1080p_pair`: `pu21_psnr/y` within 1e-3 dB and `pu21_ssim` within 1e-4 of the Octave run | automated on a synthetic pair: `WI-4.301 AT1: pu21_psnr and pu21_ssim equal the Octave run of gfxdisp/pu21`; on the corpus pair: this record, below |
| 2. (part b) ref == dist: `de_itp.mean == 0` | `WI-4.301 AT2: de_itp of identical pictures is 0` |
| 3. (part b) BT.2020 PQ pair with a +1 luma code offset: `de_itp.mean` within 1e-3 of `de_itp_ref.py` | `WI-4.301 AT3: de_itp of a +1 luma code offset equals de_itp_ref.py` |
| Interface: `VQ-HDR-0001` when the transfer is unknown and no preset is given | `WI-4.301: a job without a display model for an untagged transfer fails with VQ-HDR-0001` (also: unselected channels pool to NaN) |
| #1542 point 1 (part b): primaries other than 1 and 9, or ref ≠ dist primaries, refuse with `VQ-HDR-0004` naming both | `pu21 metrics: identical pictures, defaults, options and inputs`, section "primaries without luminance weights …" |
| Review check (part b): a PSNR map block equals `pu21_psnr` of that window | `pu21 metrics: per-block maps of the y channel` |

All are in binary `ovt_tests_metrics` (`[hdr]`), and they pass. Against the double-precision reference, AT3
measured |Δ| = 2.4e-4 (mean), 1.7e-4 (p95) and 7.7e-3 (max) (#1542 point 9).

The libplacebo ICtCp cross-check (#1542 point 8) is not run: libplacebo has no CPU path, and `domain_ref.py` already
checks the ICtCp domain to 1e-4 in double precision. Dropping it replaces a planned test; the owner approved that on
2026-12-25. libplacebo's CPU `pl_color_repr_decode()` matches OVT's ICtCp matrix within 2.1e-6, and its RGB/LMS and PQ
constants agree with OVT's (#1564).

## AT1 on the corpus pair

`syn_metrics_*` pairs are not generated in CI (`nightly.yml` leaves them out), so this run is manual (#1542 point 7).
The pair was made with recipe 58 using this machine's tools (FFmpeg 6.1.1, x265 3.5). Those are not the oracle
image's pinned versions, so the files differ from the manifest's sha256:

```text
90ec531d45e1fb32c4ab205c92dfaab31f3f1f818a32b944ecc04f7ef7d0b6b6  syn_metrics_pq_1080p_ref.y4m
17f6561a4ad46ab154a1604bfebfc885a4390648629835801aa2fc35ce12ce89  syn_metrics_pq_1080p_dist.y4m
```

The test compares OVT with the oracle on the same bytes, so the tool versions do not affect it. The Y4M files have
no colour description, so the job assumes primaries 9, transfer 16 and matrix 9 and uses `pq_1000`.

```sh
# OVT: first 8 frames, pu21_psnr (y, r, g, b) and pu21_ssim; also dumps the linear-light planes it scored
OVT_PU21_REF=syn_metrics_pq_1080p_ref.y4m OVT_PU21_DIST=syn_metrics_pq_1080p_dist.y4m OVT_PU21_DUMP_DIR=/tmp/pu21dump \
  build/linux-x64-debug/core/tests/metrics/ovt_tests_metrics "[pu21-dump]"
# Oracle: gfxdisp/pu21 at 78340c0c4c20908c6bdcf0931dfde763c53a24ad on the same planes
octave --no-gui -q tests/oracles/run_pu21.m <pu21 checkout> files /tmp/pu21dump /tmp/pu21dump/octave.json
```

| frame | Octave y (dB) | OVT y (dB) | \|Δ y\| | worst \|Δ\| y/r/g/b | Octave SSIM y | OVT SSIM y | \|Δ\| |
|---|---|---|---|---|---|---|---|
| 0 | 38.656868 | 38.656868 | 6.6e-09 | 4.7e-07 | 0.988849 | 0.988833 | 1.5e-05 |
| 1 | 32.288985 | 32.288986 | 2.7e-07 | 2.8e-07 | 0.986491 | 0.986474 | 1.7e-05 |
| 2 | 30.797573 | 30.797572 | 1.7e-07 | 2.2e-07 | 0.984583 | 0.984567 | 1.6e-05 |
| 3 | 31.372242 | 31.372242 | 1.3e-07 | 2.8e-07 | 0.984937 | 0.984921 | 1.5e-05 |
| 4 | 29.763847 | 29.763847 | 1.7e-08 | 2.7e-07 | 0.981897 | 0.981882 | 1.5e-05 |
| 5 | 35.658260 | 35.658260 | 2.4e-08 | 1.6e-07 | 0.985970 | 0.985955 | 1.5e-05 |
| 6 | 28.855001 | 28.855001 | 1.9e-07 | 3.0e-07 | 0.979530 | 0.979516 | 1.4e-05 |
| 7 | 28.653431 | 28.653431 | 9.0e-09 | 3.4e-07 | 0.978763 | 0.978748 | 1.5e-05 |

Worst case over the 8 frames: PSNR 4.7e-7 dB (limit 1e-3), SSIM 1.7e-5 (limit 1e-4). OVT's SSIM is about 1.5e-5
lower, because it runs float32 window sums while Octave runs in double. **Pass.**

What this run covers, and what it does not:

- The oracle reads OVT's own linear-light planes (the dump), not the Y4M files. It checks the PU21 encoding, the
  luminance weighting, PSNR and SSIM. The PQ-to-linear step before it belongs to WI-3.303 and is tested there.
- Octave's image package has no `ssim()`, so `run_pu21.m` reimplements MATLAB's documented `ssim()` (11 × 11
  Gaussian window, σ 1.5, replicate padding, same-size output, C1 = (0.01 L)², C2 = (0.03 L)²). The SSIM half of the
  oracle is therefore an independent reimplementation, not the reference code itself; a MATLAB run, if one is ever
  available, would close that gap.
- The pair here is not the manifest's pinned bytes. These rows are to be repeated on the pinned corpus pair (oracle
  image, Mini or nightly Linux) once it is cached there, with the commands above.

Determinism: a second run gave a byte-identical `ovt.json` and identical dumped planes.
