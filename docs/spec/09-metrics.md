# 9. Video quality metrics

> **Status:** normative chapter of the OVT Requirements & Architecture Specification. Conforms to the backbone (`00-backbone.md`): ADR-011 (metrics plugin system), §0.5.7 (metrics schema), §0.6.3 (metric plugin ABI, reproduced verbatim in §9.2.2), §0.7.4 (performance budgets), ADR-001 (C++20, C ABI). Background facts: Appendix B.3 and F.7.
>
> **How to read this chapter.** §9.1 says what is built and when. §9.2–§9.3 define the pipeline that every metric shares (job lifecycle, normalisation, working domains, alignment). §9.4–§9.7 define the four engines (own kernels, libvmaf, UVQ via ONNX Runtime, sidecar). §9.8–§9.10 define pooling, BD-rate, exports and the GUI contract. §9.11 lists oracles and tolerances, §9.12 the work items, §9.13 glossary additions. Formulas are normative; where a third-party implementation is named as *oracle*, the OVT implementation MUST match it within the stated tolerance.

---

## 9.1 Scope, personas, starter set and tiers

### 9.1.1 Scope

The `metrics` module of `libovt-core` (`core/src/metrics/`, C API `core/include/ovt/metrics.h`, plugin ABI `core/include/ovt/abi/metric_v1.h`) computes objective video quality scores between a **distorted** video and, for full-reference metrics, a **reference** video; produces per-frame series, per-block maps, pooled summaries, BD-rate tables and exports; and exposes everything to the CLI (`ovt metrics`, `ovt bdrate`), the GUI metrics panel (Chapter 11) and the Python module (Chapter 12).

Out of scope for this chapter: rendering of heatmaps (Chapter 10), the metrics panel layout (Chapter 11), decoding (Chapter 7). This chapter *consumes* `ovt_Picture` from the playback path (§0.6.1) and `FrameInfo` from the `StreamIndex` (§0.5.3).

### 9.1.2 Personas

| Persona | Needs from this module |
|---|---|
| **Codec researcher** | PSNR (Y/U/V, JVET-weighted), SSIM, MS-SSIM, VMAF, VMAF-NEG, XPSNR, BD-rate with the exact JVET/AOM interpolators, bit-exact parity with `vmaf` CLI and encoder console output, per-frame-type grouping, per-block maps aligned to the CTU grid. |
| **Video quality team engineer** | Reproducible normalisation (declared and recorded), alignment that survives dropped leading frames, harmonic mean/percentile pooling, per-scene tables, CSV/JSON export, HDR metrics on PQ/HLG content. |
| **Video platform team (ladder decisions)** | VMAF 4K/phone models, UVQ on UGC uploads (no reference), RD curves, convex hull, encoding-ladder table, fast "quick look" with subsampling. |
| **QA / release engineer** | Identity/lossless check, CLI with stable exit codes and JSON, CI-friendly thresholds. |

### 9.1.3 Starter set and tiers

The owner's starter set is **PSNR, SSIM, VMAF, UVQ** (§0.0). Tiers below condense the metrics survey of Appendix B.3. "Phase" refers to §0.8.

| Tier | Metric (OVT `id`) | Engine | Licence of engine | Phase |
|---|---|---|---|---|
| **Baseline** | `psnr` (Y/U/V, JVET 6:1:1, FFmpeg MSE-avg, APSNR) | own kernels (§9.4.2) | project | 3 |
| | `ssim` (Wang 11×11 Gaussian), `ssim_x264` (4×4 fast) | own kernels (§9.4.3–4) | project | 3 |
| | `ms_ssim` | libvmaf `float_ms_ssim` | BSD-2-Clause-Patent | 3 |
| | `vmaf`, `vmaf_neg`, `vmaf_4k`, `vmaf_b` (bootstrapped CI), phone transform; newer bundled models when present | libvmaf ≥ 3.0.0 (3.x) | BSD-2-Clause-Patent | 3 |
| | `identity` (lossless check) | own | project | 3 |
| | `uvq` (no-reference UGC MOS, UVQ 1.5 and 1.0) | ONNX Runtime host; models exported from google/uvq | Apache-2.0 (models), MIT (ORT) | 3 |
| **Extended** | `psnr_hvs` (PSNR-HVS-M) | libvmaf `psnr_hvs` | BSD | 3 |
| | `xpsnr` | own port of FFmpeg 7.1 `vf_xpsnr.c` | LGPL-2.1+ source; **no patent grant** (§9.4.8) | 4 |
| | `ciede2000` (SDR BT.709) | libvmaf `ciede` | BSD | 3 |
| | `cambi` (banding, incl. heatmap) | libvmaf `cambi` | BSD-2-Clause-Patent | 3 (score) / 4 (heatmap) |
| | `vif` | libvmaf feature extractor `integer_vif` (default, fixed-point) or `float_vif` (option `"float": true`); there is no libvmaf extractor named `vif` | BSD-2-Clause-Patent | 3 |
| | `si_ti` (P.910 2008 and 2023) | own | project | 4 |
| | BD-rate / BD-PSNR (cubic, PCHIP, Akima) | own, validated against FAU-LMS `bjontegaard` | BSD-3 oracle | 3 |
| **HDR** | `psnr`/`ssim` on PQ/HLG code values (CTC default) | own kernels, 10/12-bit | project | 3 |
| | `wpsnr`, `psnr_l100`, `de100` (JVET HDR CTC) | own port from VTM/HDRTools | BSD-3 source | 4 |
| | `pu21_psnr`, `pu21_ssim` | own port of PU21 + display model | BSD-3-Clause (gfxdisp/pu21 repository `LICENSE`; constants taken as published data, cited in `pu21.cpp`; #1313) | 4 |
| | `de_itp` (ΔE-ITP, BT.2124) per pixel + maps | own | spec | 4 |
| | `cambi` with PQ EOTF | libvmaf (`eotf=pq`) | BSD-2-Clause-Patent | 4 |
| **Research** | `cvvdp` (ColorVideoVDP), `hdrvdp3` | Python sidecar (§9.7) | MIT / GPLv2 (sidecar only) | 4 |
| **Excluded** | VQMT (research-only licence), SSIMPLUS (closed), HDR-VMAF (not released), NTIA VQM (MATLAB, non-FOSS) | — | — | — |

### 9.1.4 Requirements realised by this chapter

Requirement ids are defined only in chapter 04 (§4.8 VQ, §4.7 HDR, §4.15 NFR). The rows below copy chapter 04's sentence and name the sections and work items of this chapter that realise it. Where this chapter's normative definition is more specific than the chapter 04 wording, the *Note* says so.

| Id | Chapter 04 requirement (verbatim) | Realised in | Note |
|---|---|---|---|
| **FR-VQ-001** | Every metric MUST be implemented behind `ovt_metric_v1` (`core/include/ovt/abi/metric_v1.h`) with a `MetricDescriptor` declaring `id`, `kind`, `domain`, `per_plane`, `higher_is_better`, `range_min/max`, `temporal_unit_frames`, `outputs`, `license` and `version`, and the core MUST discover metrics only through this ABI (built-in metrics included). | §9.2.2, §9.2.3, WI-3.300, WI-3.318 | Adding a metric requires no change to `core/src/metrics/host/*`: a new metric is a new shared library exporting `ovt_metric_v1` or a new sidecar package (§9.7). |
| **FR-VQ-002** | The normalisation stage MUST, before any `score()` call, (a) align frames temporally by index after an offset search, (b) crop both inputs by container crop and by user crop rectangles, (c) scale the distorted frame to the reference resolution with a declared kernel ∈ {`bicubic` (default), `lanczos`, `bilinear`, `spline36`} (chapter 9 §9.3.2), (d) convert matrix/primaries/transfer/range/chroma siting to the reference's `ovt_ColorDescription` via zimg, (e) promote bit depth to `max(ref, dist)` by left shift, and MUST record every step in `MetricsResult.normalization` as JSON. | §9.2.4, §9.3, WI-3.301–WI-3.305 | `scale.kernel` enum here is `bicubic`, `lanczos` (taps = 3 default), `area`; no `bilinear` for the luma scale (chroma only). |
| **FR-VQ-003** | Temporal alignment MUST search offsets in the range ±`K` frames (`K` default 30, user-settable) by maximising the mean normalised cross-correlation `S(o)` of downscaled luma signatures over the first `N` frames exactly as chapter 9 §9.3.1 specifies, MUST report `alignment_offset_frames` (sign convention D9: distorted frame *i* corresponds to reference frame *i + o*, so a distorted stream that drops 7 leading frames yields `+7`) and `alignment_confidence` (= `S(o*) − S(o₂)`, the margin between the best and second-best offset, range 0–2; below `min_confidence` = 0.05 the result is flagged `low_confidence` with `VQ-ALIGN-0001`), MUST allow a manual override (`--offset`), MUST emit `VQ-ALIGN-0004` (Warning) when a non-zero offset was applied and `VQ-ALIGN-0003` (Warning) when the two inputs have different frame counts after alignment (chapter 9 §9.3.1). | §9.3.1, §9.3.3, WI-3.304, WI-4.309 | Manual override is `--align N` (chapter 12 §12.2.9). Here `VQ-ALIGN-0001` = low confidence, `VQ-ALIGN-0004` = non-zero temporal offset applied and `VQ-ALIGN-0003` = frame-count mismatch (§9.11.4); `VQ-ALIGN-0002` is the spatial-shift code of §9.3.2 (#1210). |
| **FR-VQ-004** | When frame rates differ, the default policy MUST be to pair only frames whose timestamps match within ε = half the shorter frame duration, MUST report `frames_skipped`, and MUST NOT duplicate or interpolate frames; the user MAY select `--fps-policy refuse\|nearest`. | §9.3.4 | Policy is `frame_rate.policy` of the `NormalizationConfig` (passed through `--normalize`); ε = max(half the shorter frame duration, `frame_rate.epsilon_seconds` (default 0.5 ms)) (#1125); fields `skipped_ref_frames`/`skipped_dist_frames`. |
| **FR-VQ-005** | PSNR MUST be computed per plane as `10·log10(peak² / MSE)` with `peak = 2^bit_depth − 1` of the working depth, MUST report Y, U, V separately, MUST offer the named combinations `jvet_weighted` ((6·Y + U + V)/8 on PSNR), `ffmpeg_avg` (MSE weighted by sample count), and `y_only`, and MUST cap infinite values at `psnr_max` = 100 dB with a `lossless` flag. | §9.4.2, WI-3.306 | Output names here: `jvet`, `ffmpeg_avg`; MSE = 0 yields `psnr_max = 60 + 6·(b − 8)` dB (libvmaf convention) unless `psnr_max_db` is set; the lossless flag is the `identity` metric (§9.4.6). |
| **FR-VQ-006** | SSIM MUST be offered in two variants: `ssim` (Wang et al. 11×11 Gaussian window σ = 1.5, C1 = (0.01·L)², C2 = (0.03·L)², L = 2^bd − 1) and `ssim_x264` (8×8 blocks of 4×4 sums as in x264/libaom `ssim.c`), each per plane with a per-pixel/per-block map output. | §9.4.3, §9.4.4, §9.4.7, WI-3.307, WI-3.308 |  |
| **FR-VQ-007** | VMAF MUST be computed by calling libvmaf (≥ 3.0, fixed-point build) directly on the normalised planes with the bundled models addressed by the ids `vmaf` (= `vmaf_v0.6.1`), `vmaf_neg` (= `vmaf_v0.6.1neg`), `vmaf_4k` (= `vmaf_4k_v0.6.1`), `vmaf_b` (= `vmaf_b_v0.6.3`, bootstrap CI) and `vmaf_<name>` for any other model file shipped with libvmaf ≥ 3.0.0 (chapter 9 §9.6.2), and the per-frame and pooled scores MUST be bit-identical to the `vmaf` CLI on the Netflix test vectors. | §9.5, WI-3.309, WI-3.310, WI-3.591 (chapter 14) | Models: `vmaf_v0.6.1`, `vmaf_v0.6.1neg`, `vmaf_4k_v0.6.1`, `vmaf_b_v0.6.3`; newer bundled models when present (§9.5.3). |
| **FR-VQ-008** | The libvmaf host MUST also expose `ms_ssim`, `psnr_hvs`, `ciede2000`, `cambi` (with its heat-map output) and `vif` as metric ids through the same ABI, with results identical to the `vmaf --feature <name>` output. | §9.5.3, §9.5.5, WI-3.309, WI-4.307 |  |
| **FR-VQ-009** | UVQ MUST be implemented as a `NoReference` metric running the google/uvq 1.5 (default: ContentNet, DistortionNet, AggregationNet) and 1.0 (ContentNet, CompressionNet, DistortionNet, AggregationNet) models exported to ONNX (PyTorch checkpoints exported with `torch.onnx.export`, D11) through ONNX Runtime with the CoreML EP on macOS, the XNNPACK EP on Android (NNAPI is deprecated from API 35) and the CPU EP on Linux, with preprocessing (1 fps sampling default, resize to the model input geometry with the reference's swscale bicubic kernel, RGB float normalisation, per-frame scoring for 1.5 and 1-second chunks of 5 frames for 1.0) reproducing the reference CLI, and the aggregated MOS (`compression_content_distortion` for 1.0; the single AggregationNet output for 1.5) as the MOS score. | §9.6, WI-3.314, WI-3.315 | Android default EP is XNNPACK; NNAPI only on API < 35 when explicitly requested (§9.6.1). |
| **FR-VQ-010** | UVQ MUST also emit its per-chunk 4×4 compression-level map and 2×2 distortion-type labels as map outputs so that the GUI can overlay them when the selected model version produces them (UVQ 1.0; the default UVQ 1.5 has no CompressionNet and emits a single MOS value, §9.6.5), and model weights (≈ 100 MB) MUST be downloaded on first use into the user cache directory, never bundled in the Android APK. | §9.6.3, §9.6.5 |  |
| **FR-VQ-011** | Every full-reference metric that can be computed locally (PSNR, SSIM variants, ΔE-ITP in phase 4) MUST emit a per-block map at a user-selectable block size `N` ∈ {4, 8, 16, 32, 64} (default: the codec's largest block size when known, else 16) as a `map16` blob, which the GUI MUST render as a heat-map overlay with a selectable colour map including `viridis` and `cividis` and a legend. | §9.4.7, WI-3.306, WI-3.316 | Block sizes here are {8, 16, 32, 64} (4 is not offered: a 4K map at B = 4 is 518 400 cells per frame). |
| **FR-VQ-012** | Pooled statistics `pooled_mean`, `pooled_harmonic`, `pooled_min`, `pooled_p1`, `pooled_p5`, `pooled_std` MUST be computed per plane/output for every metric, and per-scene means MUST be available when a scene list is supplied (`--scenes file.json`) or detected (phase 4). | §9.8.1–§9.8.3, WI-3.311 | Scene detection is delivered in phase 3 here (WI-3.311). |
| **FR-VQ-014** | Metric results MUST be exportable as CSV in the layout of chapter 9 §9.9.1 (`<stem>.csv` with one row per frame and columns `frame,display_index,<metric>_<plane>…`, plus `<stem>_summary.csv` with the pooled values; `.` decimal separator, `,` field separator, UTF-8, LF line endings, regardless of system locale), as OVT JSON (`--format json`), as libvmaf-compatible JSON (`--format vmaf-json`: `frames[].metrics.{vmaf,psnr_y,…}`, `pooled_metrics`), and as OVT `MetricsResult` FlatBuffers (`--format fb`). | §9.9, WI-3.312, WI-3.310 | The normative CSV layout is §9.9.1 (long format, one row per frame × metric × component, RFC 4180 `\r\n`). |
| **FR-VQ-015** | PSNR + SSIM together MUST process ≥ 200 fps at 1080p 8-bit on 4 threads of the M1 reference, and VMAF (`vmaf_v0.6.1`) MUST process ≥ 60 fps at 1080p on 4 threads (chapter 0 §0.7.4). | §9.11.3, WI-3.317 | The gate values are owned by chapter 14 §14.9.3 (`tests/perf/budgets.json`, D19); this chapter repeats no numbers. |
| **FR-VQ-017** | OVT MUST compute BD-rate and BD-PSNR (Bjøntegaard) between two rate–distortion sets of ≥ 4 points with interpolators `cubic` (default, piecewise cubic as in JCTVC-L1100 / VCEG-M33), `pchip` and `akima`, for any metric id and the default pooling `mean` (`--pool` selects another), and results MUST match the FAU-LMS `bjontegaard` reference implementation. | §9.8.4, WI-3.313 | Default interpolator in `ovt bdrate` is `pchip` (chapter 12 §12.2.10); `cubic` is the VCEG-M33 least-squares cubic. |
| **FR-VQ-019** | OVT MUST implement the sidecar metric protocol: a child process started from a sidecar manifest (`<id>.ovt-sidecar.json` naming the executable and its `MetricDescriptor`; chapter 9 §9.7), speaking JSON Lines over stdin/stdout for control (`hello`, `configure`, `frame`, `finish`) and receiving frames through a shared-memory region (POSIX `shm_open`) or a Y4M pipe, running with a restricted environment (no inherited env except `PATH`, `HOME`, `TMPDIR`; working directory a temp dir; 2-minute inactivity timeout). | §9.7, WI-4.304–WI-4.306 | Manifest suffix here is `*.ovt-sidecar.json`; messages are the handshake line, `configure`, `score`, `finish`, `quit` (§9.7.2–§9.7.3); the inherited environment list is §9.7.1. |
| **FR-VQ-020** | The following metrics MUST be added through the plugin ABI without core changes: `xpsnr` (port of the FFmpeg ≥ 7.1 filter, with its patent note in `license`), `de_itp` (ΔE-ITP per BT.2124 on `ICtCp` domain with map output), `pu21_psnr`/`pu21_ssim` (PU21 encoding on `LinearLight` with display model), `wpsnr` (JVET HDR CTC), `si_ti` (ITU-T P.910 2008 and 2023 definitions, `Bitstream`-free, no-reference). | §9.4.8–§9.4.10, WI-4.300–WI-4.303 | SI/TI id here is `si_ti`. |
| **FR-VQ-021** | Scene-change detection MUST be available with the semantics of the FFmpeg `scdet` filter (SAD-based score, threshold default 10.0 on the 0–100 scale; chapter 9 §9.8.2), plus the libvmaf motion score when VMAF is computed, MUST produce a scene list JSON, and per-scene pooling MUST use it automatically when no `--scenes` file is given. | §9.8.2, WI-3.311 | Detector here is exactly the FFmpeg `scdet` algorithm over **all** planes (D31; §9.8.2), threshold 10.0, chosen so that FFmpeg is an exact oracle. |
| **FR-VQ-023** | A **lossless check** metric `identity` MUST report, per frame, whether all planes are bit-identical and the number of differing samples per plane, at ≥ 500 fps for 1080p 8-bit on the M1 reference. | §9.4.6, WI-3.308 |  |
| **FR-VQ-024** | The metric subsystem MUST process inputs in all combinations of {8, 10, 12}-bit and {4:2:0, 4:2:2, 4:4:4} where the reference and distorted may differ in bit depth, and MUST refuse with `VQ-NORM-0003` when chroma formats differ unless `--chroma-policy upsample444` is given. | §9.2.4, §9.5.6, WI-3.301, WI-3.302 | The opt-in is `chroma_upsample.enabled = "always"` in the `NormalizationConfig` (`--normalize '{"chroma_upsample":{"enabled":"always"}}'`). |
| **FR-HDR-009** | The metrics normalisation stage MUST support working domains `CodeValue`, `LinearLight`, `PU21`, `ICtCp` and `ModelRGB` (chapter 0 §0.5.7) and MUST convert via zimg with 32-bit float intermediates, honouring `ovt_ColorDescription` of the reference as the target, with display-model presets `pq_1000`, `pq_4000`, `pq_10000`, `hlg_1000`, `bt1886_100` (chapter 9 §9.4) for `LinearLight`/`PU21`. | §9.2.5, WI-3.303 | Preset spellings here: `pq_1000`, `pq_4000`, `pq_10000`, `hlg_1000`, `bt1886_100`. |
| **NFR-005** | PSNR + SSIM MUST run at ≥ 200 fps and VMAF at ≥ 60 fps for 1080p on 4 threads. | §9.11.3 | Gate values: chapter 14 §14.9.3 (D19). |
| **NFR-018** | Metric results MUST be reproducible to the last printed digit across runs and thread counts, and the engine version (`MetricsResult.engine`) MUST be recorded so that differences between library versions are attributable. | §9.2.3 (Determinism), §9.4.1; `engine` text precedents: UVQ §9.6.7, sidecars §9.7.2 step 3 (#1514) |  |

Chapter 04 requirements FR-VQ-013 (ROI rectangles) is not specified by this chapter (open item OI-07, chapter 17); FR-VQ-016, FR-VQ-018 and FR-VQ-022 are GUI requirements realised by chapter 11 §11.3.13 on top of the contract in §9.10.

---

## 9.2 Architecture

### 9.2.1 Module layout

```
core/src/metrics/
  host/        MetricJob, plugin loader (dlopen of ovt_metric_v1), scheduler, progress
  normalize/   NormalizationConfig parsing, pipeline steps, zimg wrapper, domain conversions
  align/       temporal + spatial alignment
  kernels/     own SIMD kernels (Highway): psnr, ssim, ssim_x264, identity, maps, si_ti, xpsnr, pu21, de_itp, wpsnr
  vmaf/        libvmaf host plugin (built into libovt-core, exposes ovt_metric_v1 for each libvmaf-backed id)
  uvq/         ONNX Runtime host plugin
  sidecar/     out-of-process protocol host
  pool/        pooling, scene segmentation, frame-type grouping
  bd/          BD-rate, RD curves, convex hull
  export/      CSV, JSON (OVT + libvmaf schema), FlatBuffers writer
core/include/ovt/metrics.h             C API (ovt_metrics_*)
core/include/ovt/abi/metric_v1.h       plugin ABI (BSD-2-Clause)
core/schema/ovt_metrics.fbs            MetricDescriptor, FrameScore, MetricsResult, RdPoint, BdRateResult (chapter 06 §6.5)
core/tests/metrics/                    Catch2 tests, golden files, oracle scripts (tests/oracles/*.py)
```

### 9.2.2 Plugin ABI (verbatim from backbone §0.6.3)

```c
typedef struct ovt_MetricApi {
  uint32_t struct_size;                       /* D4 */
  uint32_t abi_version;                       /* = 1 */
  ovt_Buffer (*descriptor)(void);             /* MetricDescriptor FlatBuffer */
  ovt_status (*create)(const char* options_json, ovt_Metric** out);
  void       (*destroy)(ovt_Metric*);
  /* Frames are delivered already normalised into descriptor.domain; ref == NULL for NoReference metrics. */
  ovt_status (*score)(ovt_Metric*, const ovt_MetricPlanes* ref /* nullable */, const ovt_MetricPlanes* dist, ovt_FrameId id, ovt_Buffer* out /* FrameScore */);
  ovt_status (*finish)(ovt_Metric*, ovt_Buffer* out /* optional sequence-level FrameScore */);
} ovt_MetricApi;
const ovt_MetricApi* ovt_metric_v1(void);
```

Rules (binding on all plugins, in-tree or third-party):

1. One `ovt_Metric` instance is used by exactly one thread. The host creates one instance per (job, metric, chunk).
2. `score` MUST be called once per frame pair, in increasing reference display index (the host's pair order, §9.3.3; for a NoReference job, the distorted display index) within an instance. `id` is the distorted picture's id: its `display_index` never decreases between calls (it repeats when the host duplicates a distorted frame under `resample_to_reference`, §9.3.4) and its `decode_index` follows no order. A plugin MAY keep state (motion features need the previous displayed frame). The contract text changed with #1394; signatures and layouts did not, so `OVT_METRIC_ABI_VERSION` stays 1.
3. `score` MAY return `out->data == NULL` (e.g. a chunked metric that emits one `FrameScore` every N frames, `temporal_unit_frames = N`); the host then expects the chunk's score on a later call or from `finish`. A plugin whose score of frame `t` needs frame `t+1` (libvmaf's `integer_motion2`, §9.5.2) emits the score of frame `t` on the `score` call of frame `t+1` and the score of its last frame from `finish`. A `FrameScore` returned by `finish` **with `frame` present** is such a late per-frame score and the host stores it exactly like a `score` result; a `FrameScore` returned by `finish` **without `frame`** is the sequence-level score (APSNR, UVQ sequence MOS, …). The host reads an absent `frame`, or one with both indices negative, as the sequence-level score and never stores such an entry in `frames[]`; kernels SHOULD omit `frame` (#1394, Reviewer D; `psnr_finish()` leaves it absent from WI-3.321 on). The libvmaf ids have no sequence-level score (OVT pools their per-frame values, §9.8). (#394)
4. The `FrameScore` returned is owned by the plugin until the next `score`/`finish`/`destroy` call on that instance; the host copies it immediately.
5. Plugins MUST NOT write to `ref`/`dist` buffers.
6. `options_json` is a JSON object; unknown keys MUST be rejected with `OVT_E_INVALID_ARG` (so typos are caught).
7. `OVT_METRIC_ABI_VERSION` changes only for layout or signature changes; behavioural contract changes (such as the rule 2 order of 2026-12-23, #1394) are listed as dated revisions in the header's rules block and in this section and never bump it, because a bump would refuse every plugin built against the earlier header (Fable reviewer, PR #1397).

Contract revisions (behaviour only; `OVT_METRIC_ABI_VERSION` changes only for layout or signature changes, and a behavioural change is listed here and in the header as a dated revision, never by a version bump): 2026-12-23 (#1394) — rule 2 changed from "increasing `id.decode_index` order" to "increasing reference display index"; a plugin built against the earlier text MUST NOT reject non-monotonic decode indices.

Supporting types (`ovt_FrameId` is owned by the Data Model chapter and reproduced here; `ovt_MetricPlanes` is owned by this chapter and lives only in `metric_v1.h` — if Chapter 6 differs on `ovt_FrameId`, Chapter 6 wins):

```c
typedef struct ovt_FrameId { int32_t decode_index; int32_t display_index; } ovt_FrameId;

typedef struct ovt_MetricPlanes {   /* the multi-plane view a metric scores; not ovt_PlaneView of ovt/decode.h, which is one plane (#156) */
  uint32_t struct_size;            /* D4: sizeof(ovt_MetricPlanes) as compiled into the host */
  const uint8_t* data[3];          /* Y, U, V (or R,G,B / I,Ct,Cp for RGB-like domains); data[1],data[2] NULL for 4:0:0 */
  int32_t  stride_bytes[3];
  uint32_t width[3], height[3];    /* per plane, in samples */
  uint8_t  planes;                 /* 1 or 3 */
  uint8_t  bit_depth;              /* 8..16 for integer samples; 32 for float */
  uint8_t  sample_bytes;           /* 1, 2 or 4 */
  uint8_t  sample_format;          /* 0 = unsigned integer, 1 = IEEE float32 */
  uint8_t  domain;                 /* ovt.fb.WorkingDomain */
  ovt_ColorDescription color;      /* §0.5.6; describes the samples as delivered; frozen, embedded by value */
  double   display_peak_nits;      /* display model peak used for linear/pu21/ictcp; 0 for code_value */
} ovt_MetricPlanes;
```

Sample layout per domain (normative):

| `domain` | planes | sample_format | meaning of samples |
|---|---|---|---|
| `CodeValue` | 1 or 3 | uint, `bit_depth` ∈ {8,10,12,16}, `sample_bytes` 1 or 2 (little-endian uint16) | Y'CbCr (or G'B'R' for RGB sources) code values, chroma at source subsampling unless `chroma_upsample` requested |
| `LinearLight` | 3 (R,G,B), 4:4:4 | float32 | absolute luminance in cd/m² per channel, display-model applied |
| `PU21` | 3 (R,G,B) or 1 (luminance Y) | float32 | PU21 `banding_glare` encoded values (≈ 0…595); the pipeline delivers R, G, B only, so `pu21_psnr`/`pu21_ssim` request `LinearLight` and encode Y, R, G, B themselves (§9.4.10, #1542) |
| `ICtCp` | 3 (I,Ct,Cp), 4:4:4 | float32 | BT.2100 ICtCp with PQ encoding, I ∈ [0,1], Ct,Cp ∈ [−0.5,0.5] |
| `ModelRGB` | 3 (R,G,B) interleaved-free planar, 4:4:4 | float32 | model-specific normalised input (UVQ: see §9.6.4); geometry is the model's |

### 9.2.3 `MetricJob` lifecycle

A `MetricJob` (`core/src/metrics/host/metric_job.h`) owns one comparison: one reference stream (nullable), one distorted stream, a list of metric ids with options, a `NormalizationConfig`, and the output `MetricsResult` per metric.

```cpp
namespace ovt::metrics {
enum class JobState : uint8_t { Created, Probing, Aligning, Scoring, Pooling, Done, Failed, Cancelled };

struct MetricRequest { std::string id; std::string options_json; /* "{}" default */ };

struct JobSpec {
  std::optional<std::string> ref_path;   // required for FullReference ids
  std::string dist_path;
  std::optional<std::string> ref_raw_format, dist_raw_format;   // chapter 08 §8.6.6 grammar for a raw/y4m input; absent = sidecar and heuristics (WI-3.322, #1389)
  int ref_track = 0, dist_track = 0;
  std::vector<MetricRequest> metrics;
  std::string normalization_json;        // NormalizationConfig, §9.2.4; "{}" = defaults
  int threads = 0;                       // 0 = hardware_concurrency()
  int subsample = 1;                     // score every Nth frame pair (1 = all)
  std::optional<int> frame_begin, frame_end;   // display indices [begin, end) on the reference
  std::string map_dir;                   // where spilled maps are written; empty = <cache_root>/metrics/<run_id>/maps/ (§9.9.4); no cache root resolvable = every map stays resident, no budget (#2032)
};

struct JobEvent { JobState state; uint32_t frames_done, frames_total; double eta_seconds; std::string message; };

class MetricJob {
 public:
  static std::unique_ptr<MetricJob> create(const JobSpec&, jobs::Pool&, std::function<void(const JobEvent&)> on_event);
  ovt_status run(ovt_Job* cancel);                       // blocking; call from a job thread
  const std::vector<flatbuffers::DetachedBuffer>& results() const;   // one MetricsResult per MetricRequest
  const AlignmentReport& alignment() const;
};
}
```

State machine (every transition emits a `JobEvent`):

```
Created ──run()──▶ Probing ──▶ Aligning ──▶ Scoring ──▶ Pooling ──▶ Done
                     │            │            │            │
                     └────────────┴────────────┴────────────┴──▶ Failed | Cancelled
```

| State | Work | Budget / rules |
|---|---|---|
| **Probing** | open both streams (Chapter 7 `ovt_decoder_open`, software decoder, `prefer_hw = 0` — hardware decoders are not bit-exact and MUST NOT feed metrics), read `ovt_ColorDescription`, dimensions, frame count, frame rate; load plugin descriptors; group metrics by `WorkingDomain`; validate: FullReference ids need `ref_path`, else `OVT_E_INVALID_ARG`. | ≤ 500 ms |
| **Aligning** | §9.3; skipped when `temporal.mode == "fixed"` and `spatial.mode == "none"`. | decodes ≤ 2·(60+2K) frames |
| **Scoring** | decode in display order; for each pair run the normalisation pipeline once per required domain; dispatch to plugins; collect `FrameScore`; write map blobs. Cancellation checked per frame (≥ every 50 ms per §0.7.2). | throughput per §0.7.4 |
| **Pooling** | §9.8: pooled vectors, scene segments, frame-type groups. | ≤ 100 ms per 10 000 frames |
| **Done** | `results()` valid. | |

**Parallelism.** The job splits the display-index range into `chunks = ceil(frames / 240)` contiguous chunks, a function of the frame count only; `threads` only caps how many chunks run at once, so every per-frame vector is independent of `threads` (#1394, Reviewer D; when the index is available an implementation MAY snap each boundary to the first IRAP at or after `240·k`, which is still independent of `threads`; the §0.7.4 throughput test decides). Each chunk has its own decoder pair, normaliser and plugin instances. Chunks overlap by `descriptor.temporal_unit_frames` plus the plugin's declared `lookbehind`/`lookahead` (from `options` of the descriptor; libvmaf needs `lookbehind = 1`, `lookahead = 1`, see §9.5.2); overlapped frames are scored and discarded, never shifted. Own kernels additionally parallelise inside a frame by row bands (Highway, §9.4.1). Decoders are never shared across threads (§0.7.2). **Sequence scores across chunks (#1394).** The host combines the sequence-level score of every in-tree id that has one from the per-frame values it holds: `psnr` APSNR from the mean of the per-frame `mse_*` with the kernel's `psnr_max` rule, `identity` by summing its frame counts, sequence XPSNR per §9.4 and UVQ's sequence MOS per §9.6, each with the formula written in its section. It always combines, even for a single chunk, in increasing display order with a fixed summation order, so one formula defines the value and `threads = 1` against `threads = 8` is identical by construction (the combined value equals the kernel's own `finish()` on a one-chunk run within 1e-12 relative). A third-party plugin's sequence score is kept only when the job runs one chunk; with several chunks it is dropped with `VQ-JOB-0004` (Warning: the user asked for that value and loses it; a descriptor flag such as "needs a single pass" would be a plugin-ABI change and goes to the Fable reviewer if anyone wants it).

**Fields the job fills (#1394, Reviewer D; WI-3.321).** `normalization` is the canonical sorted-key JSON of the resolved `NormalizationConfig` with the found offset written back (§9.3.1 step 6), plus `applied` (pipeline, including `subsample`), `display_model` (echo, #1314) and `alignment` (the `ovt_metrics_job_alignment()` object); the structured `normalization_config` describes the same configuration (the chapter 06 MUST, V-030) and is filled from the job's `NormalizationConfig` by WI-3.321d, not by the other parts. The job also fills `descriptor`; `alignment_offset_frames` and `alignment_confidence` from the `AlignmentReport`; `pooled_*`, `pooling` and `scenes` (WI-3.311, in Pooling); `schema_version = 1`; `diagnostics` (including the assumed-rate `CNT-Y4M-0001`/`CNT-RAW-0004` and the clamp count `CNT-RAW-0003` of WI-3.322); the two source hashes per their §6.5 definition (if hashing whole files is too costly in WI-3.321 part a, the PR marks it and states when); `sequence` and each `FrameScore.ref_frame` once WI-3.323 has added them; `maps` stays with WI-3.316. `frames_total` is the number of pairs planned *after* the range, the pairing and `subsample`, so `frames_scored < frames_total` means frames were really lost (decode errors, mismatched lengths), never that `subsample` was used (the schema comment is updated by WI-3.323's PR). `engine` is `"ovt-kernels 1.0"` for the in-tree kernels, `vmaf::engine()` (`"libvmaf 3.0.0"`) for the libvmaf ids, `"<id> <descriptor.version>"` for a loaded plugin, and the same rule for sidecars. Pairing with an assumed rate: when both inputs have no timebase (`rate_assumed`, WI-3.322) they pair by index; when only one does, the §9.3.4 comparison against a guessed 25 fps would invent a mismatch, so the job pairs by index with the offset only and emits the assumed-rate diagnostic. The §9.3.4 frame-rate policy never runs on an assumed rate.

**Determinism (§0.7.5).** The same inputs and `JobSpec` MUST produce a byte-identical `MetricsResult` regardless of `threads` and chunking. Float reductions MUST therefore use a fixed order: per-row partial sums in double, rows combined in ascending order; no `std::reduce` with unspecified order.

### 9.2.4 Normalisation stage

The normalisation stage converts a decoded `ovt_Picture` pair into `ovt_MetricPlanes` pairs in each requested `WorkingDomain`. It is a pipeline of **named steps** executed in this fixed order; each step is a no-op when its config says so.

```
crop → scale → chroma_upsample → bit_depth → range → colour(zimg) → domain → temporal(offset/pairing)
```

| # | Step | Input → output | Implementation |
|---|---|---|---|
| 1 | `crop` | apply container/`FrameInfo.crop`, then user rect | pointer arithmetic on planes (no copy) |
| 2 | `scale` | distorted to **reference** resolution (policy fixed: `target = "reference"`) | zimg resize (`bicubic`, `lanczos`) or own `area` box filter |
| 3 | `chroma_upsample` | 4:2:0/4:2:2 → 4:4:4 when a domain needs RGB or when `chroma_upsample.enabled` (`auto` up-samples nothing until WI-3.303 adds the domains, a subsampling mismatch stays `VQ-NORM-0003`; `always` brings both streams to 4:4:4, #1216) | zimg with explicit siting |
| 4 | `bit_depth` | promote lower depth to higher by left shift (`promote_lower`) or to a fixed depth; runs **before** the zimg graph when it raises the depth and after it when `fixed` lowers it (see "zimg usage", #1216) | own kernel |
| 5 | `range` | limited ↔ full to the reference's range | zimg (part of the colour graph) |
| 6 | `colour` | matrix / primaries / transfer to the reference's description | zimg (`zimg_filter_graph`) |
| 7 | `domain` | code_value → linear_light / pu21 / ictcp / model_rgb | own float kernels (§9.2.5) |
| 8 | `temporal` | pair frames by index after alignment; frame-rate policy | §9.3.4 |

**Rule:** the reference is never converted except in steps 3, 4 (when the distorted stream has the higher depth), 7 and when the user forces `colour.target = "explicit"`. The distorted stream is converted to match the reference. The *actually applied* configuration (defaults filled in, alignment results inserted) is serialised to JSON and stored verbatim in `MetricsResult.normalization` (§0.5.7).

**zimg usage** (WI-3.302, #1216). Steps 2, 3, 5 and 6 are **one zimg graph per stream**, built once and cached by (source format, destination format, parameters). The graph runs at the stream's **output** depth, `max(source depth, step-4 target depth)`, with source and destination depth equal inside the graph, so zimg never converts depth: when the stream is promoted (`promote_lower`, or `fixed` above the source depth) the step-4 left shift runs before the graph, and when `fixed` lowers the depth the graph runs at the source depth and step 4 runs after it. This keeps the left-shift rule exact and rounds and dithers the range/colour conversion at the reference's precision rather than at 8 bits for an 8-bit distorted stream against a 10-bit reference; for steps 2 and 3 it only means resampling at a higher precision. The chroma filter is `chroma_upsample.kernel` when the subsampling changes and `scale.chroma_kernel` otherwise.

#### `NormalizationConfig` JSON schema (normative, `core/schema/normalization_config.schema.json`)

```json
{
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "$id": "https://ovt.dev/schema/normalization_config.json",
  "type": "object",
  "additionalProperties": false,
  "properties": {
    "version": { "type": "integer", "const": 1 },
    "crop": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "honour_container_crop": { "type": "boolean", "default": true },
        "ref":  { "$ref": "#/$defs/rect", "description": "additional crop on the reference, in reference luma samples after container crop; null = none" },
        "dist": { "$ref": "#/$defs/rect", "description": "additional crop on the distorted, in distorted luma samples after container crop; null = none" },
        "auto_detect": { "type": "boolean", "default": false, "description": "letterbox/pillarbox detection, §9.3.2" },
        "auto_apply": { "type": "boolean", "default": false, "description": "apply the detected letterbox crop (requires auto_detect)" }
      }
    },
    "scale": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "target": { "type": "string", "enum": ["reference"], "default": "reference" },
        "kernel": { "type": "string", "enum": ["bicubic", "lanczos", "area"], "default": "bicubic" },
        "bicubic_b": { "type": "number", "default": 0.3333333333 },
        "bicubic_c": { "type": "number", "default": 0.3333333333 },
        "lanczos_taps": { "type": "integer", "minimum": 2, "maximum": 8, "default": 3 },
        "chroma_kernel": { "type": "string", "enum": ["same", "bilinear"], "default": "same" }
      }
    },
    "chroma_upsample": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "enabled": { "type": "string", "enum": ["auto", "always", "never"], "default": "auto", "description": "auto = only when the domain or a mismatch of subsampling requires 4:4:4" },
        "kernel": { "type": "string", "enum": ["bicubic", "bilinear", "lanczos", "point"], "default": "bicubic" },
        "siting": { "type": "string", "enum": ["from_stream", "left", "center", "top_left"], "default": "from_stream", "description": "from_stream reads ovt_ColorDescription.chroma_siting; unknown → left for H.264/HEVC 4:2:0, top_left for AV1 when chroma_sample_position=colocated" }
      }
    },
    "bit_depth": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "rule": { "type": "string", "enum": ["promote_lower", "fixed"], "default": "promote_lower", "description": "promote_lower: the stream with lower depth is left-shifted by (b_hi - b_lo); fixed: both converted to 'fixed_depth' (left shift up, right shift with rounding down)" },
        "fixed_depth": { "type": "integer", "enum": [8, 10, 12, 16], "default": 10 }
      }
    },
    "range": { "type": "string", "enum": ["reference", "limited", "full"], "default": "reference" },
    "colour": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "target": { "type": "string", "enum": ["reference", "explicit"], "default": "reference" },
        "primaries": { "type": "integer", "description": "H.273 code when target=explicit" },
        "transfer":  { "type": "integer" },
        "matrix":    { "type": "integer" },
        "dither": { "type": "string", "enum": ["none", "ordered", "random", "error_diffusion"], "default": "error_diffusion" },
        "assume_unknown_as": { "type": "object", "additionalProperties": false,
          "properties": { "primaries": {"type":"integer","default":1}, "transfer": {"type":"integer","default":1}, "matrix": {"type":"integer","default":1}, "full_range": {"type":"integer","default":0} },
          "description": "used when a stream signals 2 (unspecified); for >= 1280x720 BT.709 is the default, otherwise the caller MUST set these" }
      }
    },
    "display_model": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "preset": { "type": "string", "enum": ["auto", "pq_1000", "pq_4000", "pq_10000", "hlg_1000", "bt1886_100", "custom"], "default": "auto" },
        "peak_nits": { "type": "number", "exclusiveMinimum": 0 },
        "black_nits": { "type": "number", "minimum": 0 },
        "hlg_system_gamma": { "type": "number", "description": "if absent: 1.2 + 0.42*log10(peak_nits/1000)" },
        "clip_to_peak": { "type": "boolean", "default": false }
      }
    },
    "frame_rate": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "policy": { "type": "string", "enum": ["refuse", "resample_to_reference", "match_timestamps"], "default": "match_timestamps" },
        "epsilon_seconds": { "type": "number", "default": 0.0005, "description": "for match_timestamps: lower bound on the pairing tolerance; the tolerance is max(epsilon_seconds, half the shorter frame duration) (FR-VQ-004, #1125); |pts_dist - pts_ref| <= tolerance after offset" }
      }
    },
    "temporal": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "mode": { "type": "string", "enum": ["auto", "fixed"], "default": "auto" },
        "offset_frames": { "type": "integer", "default": 0, "description": "ref_index = dist_index + offset_frames (D9: distorted frame i corresponds to reference frame i + offset); written back by auto alignment" },
        "search_frames": { "type": "integer", "minimum": 0, "maximum": 600, "default": 30 },
        "probe_frames": { "type": "integer", "minimum": 8, "default": 60 },
        "drift_search": { "type": "boolean", "default": false },
        "min_confidence": { "type": "number", "default": 0.05 },
        "realign_per_gop": { "type": "boolean", "default": false }
      }
    },
    "spatial": {
      "type": "object", "additionalProperties": false,
      "properties": {
        "mode": { "type": "string", "enum": ["none", "search"], "default": "none" },
        "max_shift_px": { "type": "integer", "minimum": 0, "maximum": 8, "default": 2 },
        "shift_x": { "type": "integer", "default": 0 }, "shift_y": { "type": "integer", "default": 0 }
      }
    }
  },
  "$defs": { "rect": { "type": ["object", "null"], "additionalProperties": false, "required": ["x","y","w","h"],
    "properties": { "x": {"type":"integer","minimum":0}, "y": {"type":"integer","minimum":0}, "w": {"type":"integer","minimum":1}, "h": {"type":"integer","minimum":1} } } }
}
```

Two JSON documents are derived from this schema:

* **`MetricsResult.normalization`** (chapter 06 §6.5, rule V-030) is the canonical serialisation of the *resolved* `NormalizationConfig` — every property that has a `default` or `const` present with its resolved value (defaults expanded; `display_model.preset` resolved from `auto`; `temporal.offset_frames` and `spatial.shift_*` as found by alignment); an object-typed property is always materialised; a nullable property without a default resolves to `null` (`crop.ref`, `crop.dist`); any other property without a default stays absent (the `colour.*` integers and `display_model.*` numbers), so the resolved form of `{}` is exactly the schema's defaults — in chapter 06's canonical JSON form: **keys sorted lexicographically, no whitespace**, numbers in shortest round-trip form. It contains nothing but the schema's properties, so it is byte-deterministic (§0.7.5) and comparable across runs.
* **The export-level `normalization` object** of the OVT JSON (§9.9.2) is the same resolved configuration plus two read-only objects the parser ignores on input: `"applied": {"ref": {...stream description...}, "dist": {...}, "scale": {"kernel": "bicubic|lanczos|area", "note"?: "area requested, upscale → bicubic"}, "colour": {"dither": "<schema spelling>"}}` (the per-stream objects describe the stream **after** the plan: dimensions, chroma format, bit depth, range, matrix/primaries/transfer, fps, crop actually applied; `scale` and `colour` record the kernel and dither used, #1216) and `"alignment": {AlignmentReport}` (§9.3.1). It is pretty-printed in schema order for readability; `applied` and `alignment` are never written into `MetricsResult.normalization`.
* **Mapping onto the structured `MetricsResult.normalization_config` table (#1435, Fable reviewer; filled by WI-3.321d).** One resolved setting maps to one table value and the mapping inverts: `scale.kernel` → `scale_filter` records the kernel **applied** (`bicubic` → `Bicubic`, `lanczos` → `Lanczos`; `area` → `Area` only when the box filter ran, `Bicubic` when the upscale fallback below ran); `bit_depth.rule = promote_lower` → `PromoteToReference` when the reference depth ≥ the distorted depth (equal depths included), else `PromoteToDistorted`, with `bit_depth_out` = the higher depth; `bit_depth.rule = fixed` → `Fixed` for every `fixed_depth`, 16 included, with `bit_depth_out = fixed_depth` (`PromoteTo16` and `KeepIfEqualElseError` are never written by OVT); `temporal.mode = fixed` → `FixedOffset`, `auto` → `AutoPsnrSearch` (the content-similarity search of §9.3.3; the name is historical and `AutoHashSearch` stays reserved for an exact-hash search), a NoReference job → `NoAlignment`; `alignment_offset_frames` = the written-back offset, `alignment_search_range` = `search_frames` for `auto` else 0; `frame_range_start`/`frame_range_end` = the `[a, b)` range as `a` and `b − 1` (the end is inclusive), `frame_step = subsample`; `target_width`/`target_height` = 0 and `scale_which` = 0 (the target is always the reference); `crop_reference`/`crop_distorted` = the final luma windows in coded coordinates with the container crop, the user or auto crop and the spatial shift folded in (the table has no shift field; `normalization.spatial.shift_*` holds it); `chroma_format_out`, `bit_depth_out` and the `*_out` colour codes from `applied.ref` (`applied.chroma_upsample.to` for the RGB-like domains); `chroma_siting` `left`/`center`/`top_left` → 1/2/3, `from_stream` → the reference input's value; `peak_luminance_nits`, `hlg_system_gamma`, `sdr_white_nits` and `hlg_display_peak_nits` from the resolved display model for the RGB-like domains, schema defaults otherwise; `dither = false`; `pu21_variant = ""`; `zimg_version` = the zimg in use; `engine_options_json` = the metric's options canonicalised (sorted keys, no whitespace); `reference_color`/`distorted_color` = the 44-byte `ovt_ColorDescription` image of each input's first picture after the container crop. The values `Area` and `Fixed` are added to `ScaleFilter` and `BitDepthPolicy` (trailing, additive within `schema_version` 1) by WI-3.321d's own schema PR; until they exist the table is left **unset** when `area` was applied or `fixed` is 8, 10 or 12, because a near match would break the chapter 06 MUST that both forms describe the same configuration, while an absent optional table breaks nothing (`normalization` stays authoritative). A reader MUST treat an unknown `ScaleFilter`, `BitDepthPolicy` or `AlignmentMode` value as "other" and fall back to the `normalization` JSON for the exact setting; it MUST NOT reject the buffer.

#### Target resolution and kernels

* `scale.target` is fixed to `reference` in v1 (industry convention; research §4.2). The distorted picture is resized to the reference's **cropped** luma size; chroma follows the reference subsampling.
* `bicubic` → zimg `ZIMG_RESIZE_BICUBIC` with `filter_param_a = bicubic_b`, `filter_param_b = bicubic_c` (Mitchell parameters b=c=1/3 default, i.e. FFmpeg `bicubic` is *not* identical — FFmpeg swscale bicubic uses b=0,c=0.6; the report must state the kernel so numbers are comparable).
* `lanczos` → `ZIMG_RESIZE_LANCZOS`, `filter_param_a = lanczos_taps`.
* `area` → own `ovt::metrics::resample_area()` (box filter with fractional coverage weights, exact for integer ratios; downscale only; for upscale `area` falls back to `bicubic` and the applied config records `"kernel":"bicubic"` with `"note":"area requested, upscale → bicubic"`, and `scale_filter` records the kernel applied, #1435).

The scale kernel used MUST be recorded in `MetricsResult.normalization` (realises FR-VQ-002 (c)). *Acceptance test `metrics_norm_kernel_recorded`:* Given a 720p dist and 1080p ref, When scored with `ovt metrics -r ref.y4m -d dist.mp4 -m psnr --normalize '{"scale":{"kernel":"lanczos"}}' --format json -o out.json` (chapter 12 §12.2.9), Then `normalization.scale.kernel == "lanczos"` in `out.json` and in the decoded `MetricsResult.normalization` string.

### 9.2.5 Working-domain conversions (exact formulas)

All formulas operate on float32 planes (double accumulators for sums). Inputs are **code values** `C` with bit depth `b`.

**(a) Code value → normalised non-linear signal `E'` ∈ [0,1]**

Limited range (SDR and HDR, H.273): luma `E' = (C − 16·2^(b−8)) / (219·2^(b−8))`; chroma `E'c = (C − 128·2^(b−8)) / (224·2^(b−8))`. Full range (H.273 Eq. 8-14/8-15 inverted): `E' = C / (2^b − 1)`, chroma `E'c = (C − 2^(b−1)) / (2^b − 1)` (the achromatic code `2^(b−1)` maps exactly to 0). Results are clamped to [0,1] (luma/RGB) and [−0.5, 0.5] (chroma) **only** for `linear_light`/`pu21`/`ictcp`; `code_value` metrics never clamp.

**(b) Y'CbCr → R'G'B'** (non-constant luminance, H.273 Eq. 38–40)

```
R' = Y' + 2(1−Kr)·Cr
G' = Y' − (2Kb(1−Kb)/Kg)·Cb − (2Kr(1−Kr)/Kg)·Cr
B' = Y' + 2(1−Kb)·Cb
BT.709 (matrix=1):   Kr = 0.2126, Kg = 0.7152, Kb = 0.0722
BT.2020 NCL (matrix=9): Kr = 0.2627, Kg = 0.6780, Kb = 0.0593
```
Matrices other than 0, 1 and 9 (including 10 constant-luminance BT.2020 and 14 ICtCp) are converted by zimg directly to R′G′B′ float32 (`ZIMG_COLOR_RGB`) with the signalled transfer and primaries; OVT's kernels continue from (c). Transfers outside {1, 6, 13, 14, 15, 16, 18} are converted by zimg to transfer 1 (`allow_approximate_gamma = 0`) and decoded as BT.1886 with the display model. `ictcp` and `pu21` (luminance weights exist only for BT.709 and BT.2020) ask zimg for primaries 9 when the reference primaries are not 1 or 9; `linear_light` keeps the reference primaries (FR-HDR-009). OVT's own kernels implement only matrices 0, 1 and 9 (#1314).

**(c) EOTF → absolute linear light (cd/m²)**

*PQ (transfer=16, SMPTE ST 2084):*
```
m1 = 2610/16384 = 0.1593017578125      m2 = 2523/4096 · 128 = 78.84375
c1 = 3424/4096 = 0.8359375             c2 = 2413/4096 · 32 = 18.8515625      c3 = 2392/4096 · 32 = 18.6875
EOTF:   L = 10000 · ( max(E'^(1/m2) − c1, 0) / (c2 − c3·E'^(1/m2)) )^(1/m1)         [cd/m²]
inverse: E' = ( (c1 + c2·(L/10000)^m1) / (1 + c3·(L/10000)^m1) )^m2
```
Applied per channel to R',G',B' → R,G,B (display-referred, absolute). With `clip_to_peak` the result is `min(L, peak_nits)`.

*HLG (transfer=18, BT.2100-2 Table 5):* inverse OETF per channel then OOTF on the three channels together.
```
a = 0.17883277   b = 1 − 4a = 0.28466892   c = 0.5 − a·ln(4a) = 0.55991073
inverse OETF:  E = E'^2 / 3                     for 0 ≤ E' ≤ 1/2
               E = ( exp((E' − c)/a) + b ) / 12  for 1/2 < E' ≤ 1          (scene-linear, E ∈ [0,1])
Ys = 0.2627·Rs + 0.6780·Gs + 0.0593·Bs
γ  = 1.2 + 0.42·log10(Lw / 1000)                 (Lw = display_model.peak_nits; γ = 1.2 at 1000 nits)
OOTF:          R = α·Ys^(γ−1)·Rs + β,  likewise G, B;   α = Lw − Lb,  β = Lb  (Lb = display_model.black_nits, default 0)
```
*BT.1886 (transfer=1, 6, 14, 15; sRGB transfer=13 uses the IEC 61966-2-1 piecewise curve instead, exactly as chapter 10 §10.3.3 maps it to `PL_COLOR_TRC_SRGB`, scaled to `Lw`):*
```
γ = 2.4;   a = ( Lw^(1/γ) − Lb^(1/γ) )^γ;   b = Lb^(1/γ) / ( Lw^(1/γ) − Lb^(1/γ) )
L = a · max(E' + b, 0)^γ          (Lw = peak_nits default 100, Lb = black_nits default 0.1)
```

**(d) Primaries conversion (linear light, D65)**
```
BT.709 RGB → XYZ:  [0.4123908  0.3575843  0.1804808]      BT.2020 RGB → XYZ: [0.6369580  0.1446169  0.1688810]
                   [0.2126390  0.7151687  0.0721923]                         [0.2627002  0.6779981  0.0593017]
                   [0.0193308  0.1191948  0.9505322]                         [0.0000000  0.0280727  1.0609851]
BT.2020 → BT.709 RGB:  [ 1.6604910 −0.5876411 −0.0728499]
                       [−0.1245505  1.1328999 −0.0083494]
                       [−0.0181508 −0.1005789  1.1187297]
BT.709 → BT.2020 RGB:  [ 0.6274040  0.3292820  0.0433136]
                       [ 0.0690970  0.9195400  0.0113612]
                       [ 0.0163916  0.0880132  0.8955950]
```
Coefficients rounded for display; the kernels use full double precision derived per SMPTE RP 177 from the chromaticities (#1340, Reviewer D).
P3-D65 (primaries=12) is handled via zimg. Negative values after a gamut conversion are kept (not clipped) in `linear_light`; `pu21`/`ictcp` clamp to ≥ 0.

**(e) PU21 (`banding_glare` variant, Mantiuk & Azimi 2021; coefficients from `gfxdisp/pu21` `pu21_encoder.m`)**
```
p = [0.353487901, 0.3734658629, 8.277049286e-05, 0.9062562627, 0.09150303166, 0.9099517204, 596.3148142]
Yc = clamp(Y, 0.005, 10000)                                 (Y in cd/m²; applied per channel R,G,B or to luminance)
V  = max( p7 · ( ( (p1 + p2·Yc^p4) / (1 + p3·Yc^p4) )^p5 − p6 ), 0 )
```
Properties the implementation MUST assert in a unit test: `V(0.005) ∈ [−0.01, 0.01]`, `V(100) ∈ [256.0, 257.0]`, `V(10000) ∈ [595.0, 596.0]`. For PU21-PSNR/SSIM the **peak** is `P_pu = 256`, the literal of `pu21_metric.m` (`psnr(T, R, 256)`) at the pinned commit; `V(100) ≈ 256.38` is close to it, so SDR 100-nit content yields numbers comparable to 8-bit PSNR. The peak is recorded in `MetricDescriptor.version` (`"pu21_psnr 1.0 peak=256"`; `FrameScore` has no metadata field, #1542). Pinned reference: `gfxdisp/pu21` `78340c0c4c20908c6bdcf0931dfde763c53a24ad` (BSD-3-Clause, © 2021 Graphics and Displays group, University of Cambridge; `core/src/metrics/normalize/pu21.cpp` carries a comment above the constants citing Mantiuk & Azimi, PCS 2021, and `matlab/pu21_encoder.m` at that commit; nothing from the repository is vendored — a committed file from it would keep its header and need a `tools/license_policy.toml` `[directories]` row) (#1313).

**(f) ICtCp (BT.2100-2 Table 7; PQ variant; ΔE-ITP per BT.2124)**

Input: linear R,G,B in BT.2020 primaries, absolute cd/m² (HLG content is first converted to absolute light with the display model, then PQ-encoded — BT.2124 §2 requires PQ-based ICtCp for ΔE).
```
L = (1688·R + 2146·G +  262·B) / 4096
M = ( 683·R + 2951·G +  462·B) / 4096
S = (  99·R +  309·G + 3688·B) / 4096
L' = PQ_inverse(L), M' = PQ_inverse(M), S' = PQ_inverse(S)          (inverse EOTF from (c), input in cd/m²)
I  = ( 2048·L' +  2048·M'           ) / 4096
Ct = ( 6610·L' − 13613·M' +  7003·S') / 4096
Cp = (17933·L' − 17390·M' −   543·S') / 4096
ΔE_ITP = 720 · sqrt( ΔI² + 0.25·ΔCt² + ΔCp² )          (T = 0.5·Ct, P = Cp; BT.2124 Eq. 1)
```

**(g) `model_rgb`** — RGB float in the layout a learned model expects; defined per model (UVQ no longer uses it: §9.6.4 step 3 converts through libswscale, #2149). Conversion path: code_value → (a), (b) → R′G′B′ (#1340):
- **SDR, primaries 1:** R′G′B′ unchanged (no transfer change). For a tagged BT.709 source this is FFmpeg's `format=rgb24` with the stream's matrix, which is what the UVQ reference uses.
- **SDR, other primaries:** linearise with `L = E′^2.4` (BT.1886, Lb = 0), convert to BT.709 (d), clip to [0, 1], then `E′ = L^(1/2.4)`.
- **HDR (PQ or HLG):** (c) gives absolute BT.2020 linear light, with HLG through the resolved display model. PQ-encode each channel, then apply the BT.2390 EETF (ITU-R BT.2390 §5.4: Hermite knee, `KS = 1.5·maxLum − 0.5`) from the display model's `[black_nits, peak_nits]` to `[0, 100]` cd/m². PQ-decode, convert to BT.709 (d), clip to [0, 100], then `E′ = (L/100)^(1/2.4)`. The UI shows the caveat in §9.6.7.

All paths then compute `round_half_up(255·E′)`, stored as float32 in 0 to 255. Model normalisation follows per model (UVQ: §9.6.4 step 5). OVT's own kernel implements the EETF (WI-3.303c); libplacebo's CPU `pl_tone_map_sample(&pl_tone_map_bt2390)` is used only as a test oracle, because core does not link libplacebo (ADR-003).

#### Display-model presets

| `preset` | EOTF of the streams `auto` selects it for | `peak_nits` (Lw) | `black_nits` (Lb) | HLG γ | Selected by `auto` when |
|---|---|---|---|---|---|
| `pq_1000` | PQ | 1000 | 0.005 | — | transfer = 16 and (MDCV max ≤ 1000 or absent) |
| `pq_4000` | PQ | 4000 | 0.005 | — | transfer = 16 and 1000 < MDCV max ≤ 4000 |
| `pq_10000` | PQ | 10000 | 0.005 | — | transfer = 16 and MDCV max > 4000 |
| `hlg_1000` | HLG | 1000 | 0 | 1.2 | transfer = 18 |
| `bt1886_100` | BT.1886 | 100 | 0.1 | — | every other transfer |
| `custom` | from stream transfer | user | user | user, else formula of Lw | never auto |

**Resolution (#1314).** The working-domain conversion always decodes with the EOTF of the reference's transfer (§9.2.5 c, after `colour` and `assume_unknown_as`). A preset supplies only Lw, Lb and the HLG γ. Explicit `peak_nits`, `black_nits` and `hlg_system_gamma` override the values of every preset, `auto` included; for `custom` missing values take the values of the preset `auto` resolves to. The HLG γ is `hlg_system_gamma` when given, else `1.2 + 0.42·log10(Lw/1000)` of the resolved Lw (so `hlg_1000` with `peak_nits: 2000` gives γ ≈ 1.326; the table's 1.2 holds at 1000 nits). A named preset whose EOTF family (PQ, HLG, BT.1886) differs from the stream's raises `VQ-HDR-0003` once per job. `MetricsResult.normalization` echoes the resolved `preset`, `peak_nits`, `black_nits` and `hlg_system_gamma`, not only the preset name.

For PQ, `peak_nits` affects only `clip_to_peak`, the `normalize_to_peak` option of `linear_light` consumers, and the UI's nits scale; PQ itself is absolute.

#### zimg usage (`core/src/metrics/normalize/zimg_convert.cpp`)

zimg (≥ 3.0.5, vcpkg port `zimg`) performs steps 2, 3, 5, 6. One `zimg_filter_graph` is built per (job, chunk, step bundle) and reused for every frame.

```cpp
zimg_image_format src{}, dst{};
zimg_image_format_default(&src, ZIMG_API_VERSION); zimg_image_format_default(&dst, ZIMG_API_VERSION);
src.width = w_in;  src.height = h_in;  src.pixel_type = (bd <= 8) ? ZIMG_PIXEL_BYTE : ZIMG_PIXEL_WORD;  src.depth = bd;
src.subsample_w = log2(sub_w); src.subsample_h = log2(sub_h);
src.color_family = ZIMG_COLOR_YUV;                 // ZIMG_COLOR_RGB for RGB sources, ZIMG_COLOR_GREY for 4:0:0
src.matrix_coefficients = color.matrix;           // H.273 codes are used by zimg directly
src.transfer_characteristics = color.transfer;
src.color_primaries = color.primaries;
src.pixel_range = color.full_range ? ZIMG_RANGE_FULL : ZIMG_RANGE_LIMITED;
src.chroma_location = map_siting(color.chroma_siting);   // 1→ZIMG_CHROMA_LEFT, 2→ZIMG_CHROMA_CENTER, 3→ZIMG_CHROMA_TOP_LEFT
src.active_region = { crop.x, crop.y, crop.w, crop.h }; // step 1 for fractional/odd crops
// dst = reference's format (or the requested 4:4:4 / float RGB for RGB-like domains: pixel_type ZIMG_PIXEL_FLOAT, depth 32)
zimg_graph_builder_params p; zimg_graph_builder_params_default(&p, ZIMG_API_VERSION);
p.resample_filter = (kernel == "lanczos") ? ZIMG_RESIZE_LANCZOS : ZIMG_RESIZE_BICUBIC;
p.filter_param_a = (kernel == "lanczos") ? lanczos_taps : bicubic_b;
p.filter_param_b = (kernel == "lanczos") ? NAN : bicubic_c;
p.resample_filter_uv = chroma_kernel == "bilinear" ? ZIMG_RESIZE_BILINEAR : p.resample_filter; p.filter_param_a_uv = p.filter_param_a; p.filter_param_b_uv = p.filter_param_b;
p.dither_type = map_dither(cfg.colour.dither);   // ZIMG_DITHER_ERROR_DIFFUSION default; ZIMG_DITHER_NONE when dst is float
p.cpu_type = ZIMG_CPU_AUTO_64B;
p.nominal_peak_luminance = display_model.peak_nits;   // used by zimg for HLG OOTF / scene-referred handling
p.allow_approximate_gamma = 0;                          // exactness over speed
zimg_filter_graph* g = zimg_filter_graph_build(&src, &dst, &p);
size_t tmp; zimg_filter_graph_get_tmp_size(g, &tmp);   // allocate once per graph, 64-byte aligned
zimg_filter_graph_process(g, &src_buf, &dst_buf, tmp_ptr, nullptr, nullptr, nullptr, nullptr);
```
Rules: `allow_approximate_gamma = 0`; 32-bit float intermediates (zimg default); dithering only when the destination is integer; errors mapped via `zimg_get_last_error` to `OVT_E_INTERNAL` with the zimg message in the `Diagnostic`. Transfer conversions used for the `linear_light`/`pu21`/`ictcp` domains are done by OVT's own kernels (§9.2.5 c–f) so the constants are testable; zimg is used for them only as an oracle in tests (tolerance 1e-4 in normalised units). The precision reference for the PQ EOTF is exact double-precision ST 2084 math (WI-3.592 AT1: ≤ 1e-5 absolute in normalised units on the fixture, and over all 1024 10-bit codes within the per-code float32 bound b(c) = 1.5 · u · (κ_N + κ_E + 4/m1 + 1) derived there from the EOTF's condition numbers); zimg's own approximation is off by up to 4.4e-5 relative, so it is an oracle only, never the precision gate (#1536).

---

## 9.3 Alignment

### 9.3.1 Temporal alignment algorithm

Produces `offset_frames`, optional `drift`, and `confidence`. **Sign convention (D9, used by every chapter):** offset `o` means that distorted frame `i` corresponds to reference frame `i + o`, i.e. `ref_index = dist_index + offset_frames`. A distorted stream that lacks the first 7 reference frames therefore has `offset_frames = +7`; a distorted stream with 3 extra leading frames has `offset_frames = −3`.

1. **Probe decode.** Decode the first `P = temporal.probe_frames` (default 60) displayed frames of the reference and the first `P + 2K` (K = `search_frames`, default 30) displayed frames of the distorted stream, luma only, via the software decoder.
2. **Signature.** For each frame compute `sig[i]`: downscale the cropped luma plane to **32×18** with the `area` box filter (exactly: each output cell is the mean of the samples whose centres fall in the cell), convert to float, subtract the mean of the 576 values. If both streams are not 16:9, still use 32×18 (aspect does not matter for correlation).
3. **Score per candidate offset** `o ∈ [−K, +K]`: `S(o) = (1/N_o) Σ_i NCC(sig_dist[i], sig_ref[i+o])` over all `i` where both indices exist (`N_o ≥ 8`, else the candidate is skipped); `NCC(a,b) = Σ a·b / sqrt(Σ a² · Σ b²)` (returns 0 when either norm is 0, i.e. flat frames).
4. **Drift search** (only if `drift_search`): for each `o`, additionally evaluate `d ∈ {−2,−1,1,2}` frames per 1000 frames with `j = round(i·(1 + d/1000)) + o` as the reference index paired with distorted frame `i`; keep the best `(o, d)`. Drift ≠ 0 forces `frame_rate.policy = match_timestamps` semantics.
5. **Best and confidence.** `o* = argmax S(o)`; `confidence = S(o*) − S(o₂)` where `o₂` is the best offset with `|o₂ − o*| ≥ 1`. Range [0, 2]. `confidence = best_score − second_score`, except 0 when there is no second candidate: with `search_frames = 0`, or when every other candidate is skipped for having fewer than 8 pairs, `second_score = 0`, `confidence = 0` and the job reports `status = "low_confidence"` (`VQ-ALIGN-0001`) unless `min_confidence <= 0` — a lone candidate is no evidence that the match is unique (#1210). Step 6's "undetermined" rule takes precedence over this one.
6. **Decision.** If `confidence < min_confidence` (default 0.05) the job continues with `o*` but sets `AlignmentReport.status = "low_confidence"` and emits `Diagnostic{code:"VQ-ALIGN-0001", severity: Warning}`; the GUI MUST show the warning and offer the manual override. A non-zero `o*` applied in `auto` mode (status `ok` or `low_confidence`) emits `VQ-ALIGN-0004` (Warning), and so does each step-7 `segments` entry whose offset differs from the previous one; `fixed` mode and `undetermined` emit none (#1210). Static content (all-flat signatures) yields `S ≡ 0` and `status = "undetermined"`, offset 0.
7. **Per-GOP re-alignment** (`realign_per_gop`): repeat steps 1–5 at each reference RAP (from `StreamIndex.frames[].is_rap`) with `K = 3`, `P = min(GOP length, 60)`: the candidates are the running (previous segment's) offset ± 3, not the global offset ± 3, so an offset that changes more than once is followed; the score uses the reference frames `[rap, rap + P)` (the GOP length running to the next RAP or the end) paired with the distorted frames the candidate maps to, with minimum pair count `min(8, P)`; the step-5 confidence rule, single-candidate case included, is evaluated per GOP (#1210). `AlignmentReport.segments` holds `(0, offset_frames)` first, then one entry per reference RAP, in display order, at which the re-aligned offset differs from the previous segment's offset and the per-GOP confidence is ≥ `min_confidence`; a flat or low-confidence GOP keeps the previous offset and adds no entry. The offset of reference frame `r` is the last entry whose index is ≤ `r`. `segments` is empty when `realign_per_gop` is off, and `offset_frames` always stays the global (step 5) offset.
8. **Override flags** (chapter 12 §12.2.9 grammar). `--align N` sets `temporal.mode = fixed, offset_frames = N` (D9 sign: dist frame `i` ↔ ref frame `i + N`; positive N = the distorted stream is missing N leading reference frames); `--align none` sets `mode = fixed, offset 0`; `--align auto` (default) runs steps 1–7. `search_frames`, `drift_search` and `realign_per_gop` have no dedicated flags: they are set through `--normalize '{"temporal":{"search_frames":60,"drift_search":true}}'`. (Note for users of ffmpeg-quality-metrics: its `--dist-delay` has the opposite sign.)

```cpp
struct AlignmentReport {           // serialised into normalization.alignment
  std::string status;              // "ok" | "low_confidence" | "undetermined" | "fixed"
  int offset_frames; double drift_per_1000; double confidence; double best_score, second_score;   // confidence = best − second; second_score = 0 and confidence = 0 with a single candidate (#1210)
  int shift_x, shift_y;            // spatial (§9.3.2)
  Rect ref_crop_detected, dist_crop_detected;
  std::vector<std::pair<int,int>> segments;   // (ref_rap_display_index, offset) when realign_per_gop: (0, offset_frames) first, then one entry per RAP whose offset changed with confidence ≥ min_confidence; empty when off (#1210); JSON `[{"ref_frame", "offset_frames"}]` (#2141)
  uint32_t ref_frames, dist_frames, paired_frames, skipped_ref_frames, skipped_dist_frames;
};
```
`MetricsResult.alignment_offset_frames` and `alignment_confidence` (§0.5.7) are copies of `offset_frames` and `confidence`.

**Acceptance test `metrics_align_leading_drop`** (realises FR-VQ-003): Given a distorted stream equal to the reference with its first 7 frames removed (fixture `syn_align_drop7`, chapter 14 §14.3.3), When alignment runs with defaults, Then `offset_frames == +7`, `status == "ok"` and `confidence ≥ 0.5` (the two streams are identical after the shift, so `S(7) = 1` and every other candidate is far below; the normative flagging threshold remains `min_confidence = 0.05`).

### 9.3.2 Spatial alignment

Runs after temporal alignment on the 8 best-correlated frame pairs when `spatial.mode == "search"`:

1. For every integer `(dx, dy)` with `|dx|,|dy| ≤ max_shift_px` (default 2 → 25 candidates), compute luma MSE between the reference and the distorted frame shifted by `(dx, dy)` over the common area (borders excluded) over one window for every candidate, `[m, W−m) × [m, H−m)` in reference coordinates with `m = max_shift_px + 2`; the error is the exact integer sum of squared luma differences over the selected pairs. The pairs are the up to 8 frame pairs with the highest per-pair signature NCC at the chosen offset (§9.3.1), ties to the earlier index; with fewer than 8 pairs all are used, with none the result is `(0, 0)` and no diagnostic. Planes of different size or sample format, or an empty window (`W` or `H ≤ 2m`), are `OVT_E_INVALID_ARG` (#1341).
2. Pick the minimum. Ties go to the smaller `|dx|+|dy|`, then the smaller `dy`, then the smaller `dx`, so `(0, 0)` wins on flat content. `(shift_x, shift_y)` is the `(dx, dy)` for which `dist(x+dx, y+dy)` matches `ref(x, y)`, so a distorted picture moved right by one sample has `shift_x = +1`. (The temporal offset of §9.3.3 is the other way round: dist frame `i` ↔ ref frame `i + offset_frames`; the two conventions are fixed by AT1 of WI-3.305 and D9 and are not to be harmonised, #1341.) `shift_x, shift_y` are recorded; the normalisation `crop` step offsets the distorted picture by `(shift_x, shift_y)` and shrinks both to the common area (recorded in `applied.dist.crop`).
3. If the best shift is non-zero, emit `Diagnostic{code:"VQ-ALIGN-0002", Warning, "distorted stream is shifted by (dx,dy) samples"}`. The crop step applies the shift to luma; each stream's chroma window starts at `floor(luma origin / sub)` (the crop rule), so chroma follows to the nearest whole chroma sample. The common area is trimmed at its right and bottom edge to a multiple of the chroma subsampling of either stream (at most one sample per direction; zimg refuses an odd 4:2:0 width). Its chroma window is `ceil(w/sub)` × `ceil(h/sub)` samples starting at `floor(x0/sub)`, `floor(y0/sub)` on both sides, so the reference and distorted chroma planes always have equal size (the same window rule as every crop, WI-3.301 step 1, #1125 as amended by #1375). When `dx` is not a multiple of `sub_w`, or `dy` of `sub_h`, the chroma planes are compared at the nearest whole chroma sample without a resample (the distorted chroma is up to half a chroma sample, one luma sample, off), the residual siting mismatch is recorded as `applied.spatial.chroma_siting_mismatch = true` (#1341 addendum, comment 7987282165), and the `VQ-ALIGN-0002` message tells the user that chroma metric values are approximate (#1375, WI-3.305).

**Crop detection** (`crop.auto_detect`): on the first 16 reference frames compute per-row and per-column mean luma; rows/columns whose mean ≤ `16·2^(b−8) + 2·2^(b−8)` and whose standard deviation ≤ `2^(b−8)` are letterbox in every one of the first `min(16, N)` frames (both tests as exact integer comparisons on line sums: `sum ≤ limit·n` and `n·Σv² − (Σv)² ≤ sd²·n²`); the contiguous run of such lines from each edge, rounded down to a multiple of the chroma subsampling on that axis (`sub_h` top and bottom, `sub_w` left and right), is proposed as `ref_crop_detected` (same for dist); a dark line inside the picture does not count, and a picture that is letterbox throughout proposes no crop (#1341). The detection is *applied* only when `crop.auto_apply` is true (`--normalize '{"crop":{"auto_detect":true,"auto_apply":true}}'`); otherwise it is reported in `AlignmentReport.ref_crop_detected/dist_crop_detected` only. The two rectangles are detected independently and may differ in size (a 2-sample shift gives 160×64 against 158×64 on the lb fixture of PR #1443); when `crop.auto_detect` and `crop.auto_apply` are true, at least one detected rectangle was applied (a rectangle is applied only when the user gave none for that stream and it is not the whole picture, #1389) and the two scoring windows then differ in width or height (a stream's window is its crop rectangle, applied or user-given, if it has one, else its whole picture after the container crop), the §9.2.4 scale step rescales the distorted picture to the reference size as usual and the metrics host emits `VQ-ALIGN-0005` once per job, during Aligning right after crop detection (#1444). One applied rectangle can cause the same rescale as two (only one input letterboxed), hence "at least one"; detection without `auto_apply` never raises it. A user who wants matching windows gives `crop.ref`/`crop.dist` explicitly, which win over detection (#1389).

### 9.3.3 Frame pairing

After alignment, frames are paired **by display index**: dist frame `i` ↔ ref frame `i + offset_frames` (plus per-segment offsets). Pairing by PTS is forbidden except as the `match_timestamps` tie-breaker below. Frames with no partner (leading/trailing) are counted in `skipped_*_frames` and `Diagnostic VQ-ALIGN-0003` is emitted when `ref_frames ≠ dist_frames + offset`.

### 9.3.4 Frame-rate mismatch policy

Frame rate is taken from the stream index (median of pts deltas) for each stream; an assumed rate (`rate_assumed`, WI-3.322) never enters this comparison and such a pair is paired by index with the offset only (#1394). The rates differ when `max(duration) / min(duration) − 1 >= 0.001` (with 1e-9 slack for floating point), so 30000/1001 against 30 fps — exactly 0.1 % — counts as different (#1125). If they differ:

| `frame_rate.policy` | Behaviour |
|---|---|
| `refuse` | job fails with `OVT_E_UNSUPPORTED`, code `VQ-FPS-0001` |
| `resample_to_reference` | the distorted stream is duplicated/dropped to the reference's timestamps (FFmpeg `framesync`-like); frames duplicated are listed in `AlignmentReport`; **never the default** |
| `match_timestamps` (**default**) | after applying the offset as a *time* offset (`offset_frames / fps_ref`), pair ref frame `i` with the dist frame whose pts is within ε of ref pts, where ε = half the shorter frame duration (FR-VQ-004; chapter 4 wins) or `epsilon_seconds`, whichever is larger (so `epsilon_seconds` only matters above 1000 fps); an equal distance goes to the earlier frame; pairing is one-to-one — a reference frame whose nearest dist frame is already paired is skipped (#1125); unmatched reference frames are skipped and counted; the result records `skipped_ref_frames` and `MetricsResult.frames` contains only paired frames |

Because VMAF's `motion` feature depends on frame rate, `MetricsResult.normalization.applied.{ref,dist}.fps` is always recorded. Temporal interpolation is never performed.


---

## 9.4 Own kernels

### 9.4.1 Common rules

* **Language / SIMD.** C++20; SIMD via **Google Highway** (Apache-2.0, vcpkg port `highway`, pinned ≥ 1.2.0). Highway is chosen over `std::experimental::simd` because it ships runtime dispatch (`HWY_DYNAMIC_DISPATCH`) for SSE4/AVX2/AVX-512 on x86_64 and NEON on arm64 from one source, is header-plus-small-library, and is already used in production image codecs (libjxl). Every kernel has a scalar reference (`*_scalar.cpp`) and a Highway version (`*_hwy.cpp`); CI runs both and asserts bit-identical integer results and `|Δ| ≤ 1e-9` relative for float results on the same host (sums are accumulated in `double` in a fixed order, see §9.2.3 determinism). Across architectures (x86_64 AVX2 vs arm64 NEON) float kernels (`ssim`, `ms_ssim`, PU21/ICtCp paths) are compared at **1e-4 relative** (chapter 14 WI-3.590); integer kernels and libvmaf's fixed-point features must be bit-identical.
* **Tiling.** Planes are processed in row bands of 64 rows per task so a band of 1080p 8-bit luma (≈ 123 KB per plane pair) fits L2; bands are combined in ascending order.
* **Bit depth.** `peak = 2^b − 1` where `b` is the working bit depth after promotion (§9.2.4 step 4). All constants that depend on the peak are recomputed per job, never hard-coded for 8-bit.
* **Per-plane treatment.** Full-reference pixel metrics run on Y, U, V independently (`per_plane = true`) and return `values = [Y, U, V, <named combinations…>]`; the order of `values` is declared in `descriptor.outputs` (e.g. `["y","u","v","jvet","ffmpeg_avg","map16"]`). For 4:0:0 only Y is produced and combinations equal Y.
* **Maps.** §9.4.11.
* **Oracles and tolerances.** Each kernel names an oracle; `core/tests/metrics/oracle_*.cpp` compares against golden numbers produced by `tests/oracles/run_<oracle>.py` and stored under `core/tests/metrics/golden/`. Golden files carry the oracle version in their name.
* **Engine version.** The in-tree kernels record `MetricsResult.engine = "ovt-kernels <ver>"`. A change that alters any kernel's output MUST bump the `ovt-kernels` version string in the same PR (the reviewer checks it against the golden diff), because `run_id` (chapter 06 §6.7.1) is keyed by the engine strings; sidecars and plugins carry their own version. The `engines` array of `run_id` is the sorted, de-duplicated array of the `MetricsResult.engine` string the job would record for every metric in the spec, as known before the run (`"ovt-kernels <ver>"` for the in-tree kernels, `"libvmaf <ver>"` from the loaded library, `"<plugin id> <plugin version>"` for `ovt_MetricApi` plugins, and for sidecars the descriptor default `"<id> <descriptor.version>"` from the §9.7.1 descriptor cache, since the configure-time `engine` reply is not available before the sidecar runs), plus `"zimg <zimg_version>"` (the normaliser touches every score); the ovt core version is deliberately not in the array, so a rebuild without a kernel change keeps the key (accepted `spec-question` #2144).

### 9.4.2 `psnr`

Per plane `p` with `N_p` samples, `d_i = ref_i − dist_i` (integers in the working depth):

```
SSE_p  = Σ d_i²                         (uint64 accumulator; exact)
MSE_p  = SSE_p / N_p                    (double)
PSNR_p = min( 10·log10( peak² / MSE_p ), psnr_max )   (clipped on every frame, as libvmaf's psnr feature does; MSE_p == 0 gives psnr_max)
       with psnr_max = 60 + 6·(b − 8) dB (libvmaf psnr convention: 60 dB at 8-bit, 72 dB at 10-bit, 84 dB at 12-bit) unless `psnr_max_db` is set
```
Combinations (all reported as separate `values` entries):

| Name | Definition |
|---|---|
| `jvet` | `(6·PSNR_Y + PSNR_U + PSNR_V) / 8` (JVET CTC weighted PSNR, JVET-T2010) |
| `ffmpeg_avg` | `min(10·log10( peak² / MSE_avg ), psnr_max)`, `MSE_avg = (SSE_Y + SSE_U + SSE_V) / (N_Y + N_U + N_V)` (FFmpeg `psnr_avg`, MSE-weighted by sample count; clipped like the planes — FFmpeg itself does not clip, so its oracle can differ on near-lossless frames) |
| `mse_y`, `mse_u`, `mse_v` | raw MSE per plane (so users can re-pool) |

The per-frame `values` always have the fixed 8-entry layout `[y, u, v, jvet, ffmpeg_avg, mse_y, mse_u, mse_v]` (issue #385): entries for planes that do not exist (4:0:0) or are not selected by `planes` are NaN; `jvet` and `ffmpeg_avg` equal `y` for 4:0:0 and are NaN when `planes` leaves out an available plane. Exporters write NaN as JSON `null` and as an empty CSV cell (§9.9.1, §9.9.2; WI-3.312).

Sequence-level (emitted by `finish`): **APSNR** per plane `= 10·log10( peak² / mean_frames(MSE_p) )` — the AOM CTC "average PSNR from mean MSE" — in `values = [apsnr_y, apsnr_u, apsnr_v, apsnr_jvet]` with the same NaN rule as the per-frame layout. Note that `pooled_mean` of per-frame PSNR is *not* APSNR; both are reported.

Options JSON: `{"psnr_max_db": number|null, "planes": ["y","u","v"]}`.

**Oracles:** (1) libvmaf `psnr` feature (`psnr_y`, `psnr_cb`, `psnr_cr`), tolerance `1e-6 dB` (same formula, same clipping); (2) FFmpeg `psnr` filter stats file (`psnr_y`, `psnr_avg`), tolerance `1e-4 dB` (FFmpeg prints 2–4 decimals; compare at 2 decimals when parsing its text; MSE==0 is printed as `inf` by FFmpeg and compared as `psnr_max`).

### 9.4.3 `ssim` (Wang et al. 2004, Gaussian 11×11, σ = 1.5)

Window `w[k,l]`, `k,l ∈ [−5,5]`: `w = g(k)·g(l)`, `g(k) = exp(−k²/(2·1.5²)) / Σ_j exp(−j²/(2·1.5²))` (1-D normalised, separable). Constants: `C1 = (0.01·peak)²`, `C2 = (0.03·peak)²`, `K1 = 0.01`, `K2 = 0.03` fixed.

For each window position (valid region only: output size `(W−10)×(H−10)`, matching `filter2(..., 'valid')` of Wang's `ssim.m`):
```
μx = Σ w·x        μy = Σ w·y
σx² = Σ w·x² − μx²        σy² = Σ w·y² − μy²        σxy = Σ w·x·y − μx·μy
SSIM = ( (2·μx·μy + C1) · (2·σxy + C2) ) / ( (μx² + μy² + C1) · (σx² + σy² + C2) )
SSIM_plane = mean over all valid window positions
```
Computation in float32 with the five separable convolutions (x, y, x², y², xy) in float32 and the final reduction in double. Luma by default (`planes` default `["y"]`; option as for PSNR); `values = [y, u, v]` with NaN for planes not computed (the #385 rule). `finish` returns no score: the sequence mean is the pooling of §9.8 (WI-3.311). (#407)

Options JSON: `{"planes":["y"], "border":"libvmaf"|"valid"}`, default `"libvmaf"`. The two border policies (read from libvmaf 3.0.0 `feature/float_ssim.c`, `feature/iqa/ssim_tools.c`, `feature/iqa/decimate.c`; #407):
* `"valid"`: Wang's `ssim.m` on the whole plane at full resolution — the valid 11×11 convolution above with `C1`, `C2` from `peak = 2^bd − 1`.
* `"libvmaf"` (default, matches libvmaf's `float_ssim`): there is no padding; before the valid convolution both pictures are box-averaged down by `f = max(1, round(min(W, H) / 256))` (an f×f box sampled at `x·f`, `y·f` with a symmetric (mirror) border; result size `(W/f + (W&1)) × (H/f + (H&1))`), the 1-D window is libvmaf's six-decimal table (`ssim_tools.h`), the constants use `L = 255` for every bit depth (10/12/16-bit samples are divided by 4/16/256 first — mathematically the `peak`-based constants above), and the result is the mean over the valid positions of the down-scaled picture. Chroma planes (when requested) use the same kernel with `f` computed from that plane's size. Consequence: 1080p `ssim` with the default border is computed on a 480×270 picture; `docs/metrics_differences.md` documents it.

`descriptor.version` names the default policy (`"ssim 1.0 border=libvmaf"`); the descriptor takes no options, so the instance's policy is not described there (the job's resolved options record it).

**Oracle:** libvmaf `float_ssim` (feature score `float_ssim`), tolerance `1e-4` per frame with the matching border policy. Secondary cross-check (documented as *expected to differ*): FFmpeg `ssim` (8×8 blocks, no Gaussian) — recorded in `docs/metrics_differences.md`, no test tolerance.

### 9.4.4 `ssim_x264` (x264 4×4 fast variant)

This is the SSIM printed by x264 and x265 (`--ssim`). Definition = exactly x264 `common/pixel.c` (`ssim_4x4x2_core`, `ssim_end1`, `ssim_end4`, `x264_pixel_ssim_wxh`), transcribed here as the normative algorithm:

1. **4×4 sums.** The plane is first offset by 2 samples in x and y and reduced to `(W−2)×(H−2)` (`pix + 2 + 2*stride`, `width − 2`, `height − 2`, as `x264_pixel_ssim_wxh` is called by the encoder). For every 4×4 block `(bx, by)`, `0 ≤ bx < W'/4`, `0 ≤ by < H'/4` (`W' = W − 2`, `H' = H − 2`, integer division), compute the integer sums `s1 = Σx`, `s2 = Σy`, `ss = Σx² + Σy²`, `s12 = Σx·y`.
2. **8×8 windows stepping by 4.** For every window `(wx, wy)` with `0 ≤ wx < W'/4 − 1`, `0 ≤ wy < H'/4 − 1`, add the sums of the four blocks `(wx..wx+1, wy..wy+1)`: `fs1, fs2, fss, fs12` (64 samples per window).
3. **Constants and per-window SSIM** (`ssim_end1`; `peak = 2^b − 1`):
   ```
   b ≤ 9 (x264 `#else` branch, type = int):
     ssim_c1 = (int)( 0.01·0.01 · peak² · 64      + 0.5 )
     ssim_c2 = (int)( 0.03·0.03 · peak² · 64 · 63 + 0.5 )
   b > 9 (x264 `#if BIT_DEPTH > 9` branch, type = float; NO rounding):
     ssim_c1 = (float)( 0.01·0.01 · peak² · 64 )          (6697.7856 at 10-bit)
     ssim_c2 = (float)( 0.03·0.03 · peak² · 64 · 63 )     (3797644.4 at 10-bit)
     fs1, fs2, fss, fs12 converted to float before the products below
   vars  = fss·64 − fs1² − fs2²
   covar = fs12·64 − fs1·fs2
   ssim_win = ( (2·fs1·fs2 + ssim_c1) · (2·covar + ssim_c2) ) / ( (fs1² + fs2² + ssim_c1) · (vars + ssim_c2) )
   ```
   For b ≤ 9 `vars`, `covar` and the numerator/denominator factors are integers and only the final division is `float`; for b > 9 every term is `float`. `ssim_end4` sums four windows in `float`. OVT reproduces the branch selection and the integer/float types exactly, evaluates the per-window division in `double` (rounded to `float` on the way into the sums), and documents the resulting difference (≤ 1e-6) in `docs/metrics_differences.md`. **Accumulation is `float`, in x264's order** (#419, PR #447): windows are grouped as `ssim_end4` does — a group closes every fourth window (`wx & 3 == 3`) or at the last window of the row (`x264_pixel_ssim_wxh`: `x += 4` with `X264_MIN(4, width − x − 1)`) — each group is summed in `float`, the groups are added to a `float` plane total in raster order, and the plane score is `double(total) / count`. Summing the windows in `double` instead moves the plane value by up to about 1.5e-6 against the unmodified oracle on the Netflix pair and is **not** allowed; the oracle stays the unmodified kernel.
4. **Plane SSIM** = `Σ ssim_win / count` with `count = (W'/4 − 1)·(H'/4 − 1)` windows. A plane with `count == 0` (smaller than 8×8 after the 2-sample offset) makes `score` return `OVT_E_INVALID_ARG`, as `ssim` does for a plane smaller than its window; `planes` default `["y"]` (x264 prints luma only), `values = [y, u, v]` with NaN for planes not computed; map windows are attributed to the block that holds the window centre (`2 + 4·wx + 4`, `2 + 4·wy + 4`) (#419). Integer sums use `int64` for b > 8 (x264 high-bit-depth builds use `int`/`float` mixes; the integer sums are exact for 4×4 blocks up to 16-bit either way).
5. x264 additionally prints `ssim_db = −10·log10(1 − ssim)` (`x264_ssim()`), clamped: when `1 − ssim ≤ 1e-10` x264 returns exactly `100` dB; OVT applies the same clamp and reports it as `values[3] = ssim_db_y`.

`values = [y, u, v, ssim_db_y]`. Options: `{"planes":["y","u","v"]}` (x264 computes luma only; U/V use the same kernel on the chroma planes and are OVT additions).

**Oracle:** a **vendored, unmodified copy of x264's C kernel** (`ssim_4x4x2_core`, `ssim_end1`, `ssim_end4`, `x264_pixel_ssim_wxh` from `common/pixel.c` of the pinned x264 tag) in `tests/oracles/x264_ssim/pixel_ssim.c` (GPL-2.0-or-later; built only as the oracle executable `x264_ssim <ref>.y4m <dist>.y4m` — the Y4M header carries size and bit depth; one executable holds the 8-bit integer path and the 10-bit float path and picks by the header (chapter 14 §14.4.12, issue #306) — never linked into OVT) driven over the same raw planes; tolerance `1e-6` per plane (x264 float vs OVT double) for 8-bit and 10-bit inputs. Secondary cross-check: the `SSIM Mean Y` line of an x264 encode log (`x264 --ssim --psnr --qp 20 --bframes 0 ref.y4m -o out.264`; with B-frames x264 scores non-reference B pictures before deblocking, so the log would not match the decoded pictures, issue #306) is reproduced by running OVT on the source and the decoded x264 output, tolerance `1e-4` (the log prints 7 digits). libvpx's `tiny_ssim` is **not** an oracle for this id: it uses 8×8 windows stepping by 4 without the 2-sample offset, constants scaled by `64²` (`cc1 = 26634`, `cc2 = 239708` at 8-bit), and an "All" = `0.8·Y + 0.1·U + 0.1·V`; OVT does not ship that variant (`ssim_tiny` is reserved as an id, not implemented).

### 9.4.5 `ms_ssim`

Provided by libvmaf `float_ms_ssim` (§9.5); 5 scales with weights `[0.0448, 0.2856, 0.3001, 0.2363, 0.1333]` (Wang 2003), luma only. Not reimplemented in phase 3. The id is listed here so the GUI shows it in the same group as `ssim`.

### 9.4.6 `identity` (lossless check)

Per plane: `identical_fraction_p = (number of samples with ref_i == dist_i) / N_p`; `values = [y, u, v, all]` where `all` is sample-weighted; plus a sequence-level `finish` output `values = [frames_identical, frames_total, sha256_match]` where `sha256_match = 1.0` iff the SHA-256 over all paired planes (row by row, working depth, little-endian) would be equal for ref and dist, i.e. iff every sample pair of every frame is equal — the digests are not an output and implementations need not compute them (the kernel compares the samples it already reads; #419). A plane the input does not have is NaN. Descriptor `outputs = ["y", "u", "v", "all", "map"]`; options `{"map_block": B}` only; `finish` returns the three sequence values in a `FrameScore` without `frame` (§9.2.2 rule 3). `VQ-DIFF-0001` is reported once per instance (first differing sample; `plane` 0/1/2, `(x, y)` in that plane's samples) through the process-wide `DiagSink` hook (`core/src/metrics/kernels/diag_sink.h`, the `MapSink` shape of #385), because `ovt_MetricApi` has no diagnostics channel; the job turns sink entries into `MetricsResult.diagnostics` (WI-3.311/WI-3.316) (#419). `higher_is_better = true`, range [0,1]. Oracle: FFmpeg `identity` filter, exact equality of `identity_y/u/v`.

### 9.4.7 Per-block map generation

Every own full-reference kernel also produces a **per-block map** when the request's options contain `"map_block": B`, `B ∈ {8,16,32,64}`:

* The block grid origin is the top-left of the (cropped) reference picture. If the distorted stream has a `FrameAnalysis` available (Chapter 7) or a codec is known, the GUI passes `"map_block": "ctu"` which resolves to the codec's largest block (H.264: 16, HEVC: `CtbSizeY` from the SPS, AV1: superblock size 64 or 128 → stored as 64 with 4 blocks per 128-SB); the resolved number is written to `FrameScore.map_block_size`.
* PSNR map: value = PSNR of the block (`psnr_max` when MSE 0). SSIM maps: mean of the window values whose centre falls in the block; a block in which no window centre falls (an edge block narrower than 6 samples with the valid region, or any block outside the down-scaled `"libvmaf"` picture's valid region) holds NaN in the `.ovtmap` and the GUI draws it as "no data", not 0 (#407). Identity map: fraction identical. ΔE-ITP map: mean ΔE in the block. Edge blocks (partial) use only existing samples.
* Storage: one `MapBlob` per (frame, metric, component); the in-memory/plane-store representation is the chapter 06 §6.5 `MapBlob` descriptor (`sample_type` ∈ {`U8`, `U16`, `F32`}, `value_min/value_max` quantisation rule; OVT's own kernels write `F32`, libvmaf/CAMBI heatmaps may be stored as `U8`/`U16`). The **on-disk/export** form (`.ovtmap`) is always `float32` little-endian, row-major (U8/U16 blobs are dequantised on export), with this 32-byte header:

```c
struct ovt_MapBlobHeader {        /* little-endian, 32 bytes */
  char     magic[8];              /* "OVTMAP01" */
  uint32_t blocks_w, blocks_h;    /* ceil(W/B), ceil(H/B) */
  uint16_t block_size;            /* B in luma samples */
  uint8_t  component;             /* 0=Y 1=U 2=V 3=combined */
  uint8_t  value_kind;            /* 0 = higher is better, 1 = lower is better */
  float    value_min, value_max;  /* for colour-map scaling; NaN when unknown */
  uint32_t reserved;
};                                 /* followed by blocks_w*blocks_h float32 */
```
This header is the public `struct ovt_MapBlobHeader` of `ovt/metrics.h` (WI-3.316): exactly this layout, `_Static_assert(sizeof == 32)`, no `struct_size` (a chapter 12 §12.3.1 rule-7 exception: a file header versioned by its `magic`; a reader checks `magic`, a future layout gets `OVTMAP02`). A chapter 06 §6.5 `MapBlob` descriptor is filled from it: `blob_id` = the `FrameScore.map_blob_id` key below (never the §6.6.2 form), `frame` = the distorted picture (`FrameScore.frame`), `plane` = header `component` 0/1/2 → 0/1/2 and 3 → 255, `width/height` = `blocks_w/blocks_h`, `block_size` = B (`ceil(W/4)` for `grid4`, §9.6.7), `sample_type = F32`, `stride_bytes = blocks_w * 4`, `value_min/value_max` = the header's (NaN carried as NaN), `nominal_range_min/max` = the descriptor's `range_min/range_max` (accepted `spec-question` #2032).
* `FrameScore.map_blob_id = "<metric_id>/<component>/<pair_index:06>/<B>"`, e.g. `"psnr/y/000123/16"`, where `pair_index` is the pair's reference display index (`FrameScore.ref_frame.display_index`), or the distorted display index for a NoReference job (#1394, Reviewer D: a key on the distorted id collides when `resample_to_reference` repeats a distorted frame). A kernel only sees `id` (the distorted picture), so it builds a *local* key from `id.decode_index` in the `FrameScore` it returns and in its `MapSink::put` calls; the host, which knows the pair, rewrites both to the pair key when it copies the `FrameScore` and stores the blob (WI-3.321; no kernel or ABI change; Fable reviewer on PR #1397). `FrameScore` carries one `map_blob_id`, which names the first selected component; the other components' ids differ only in the `<component>` field. In memory the blob lives in the job's `MapStore` (`core/src/metrics/host/map_store.{h,cpp}`, WI-3.316; LRU, ≤ 256 MB, spilling least recently used maps to `map_dir` (§9.9.4) and reading them back on `ovt_metrics_map`); kernels write `.ovtmap` images to the per-thread `MapSink` (`core/src/metrics/kernels/map_sink.h`, thread-local since WI-3.321e, #1457), which the `MapStore` implements (issue #385, #2032); on disk at `<map_dir>/<metric_id>/<component>/f<pair_index:06>_b<B>.ovtmap`. Descriptors list `"map16"` (or `"map"` generally) in `outputs` when maps are supported.

### 9.4.8 `xpsnr` (phase 4; port of FFmpeg 7.1 `libavfilter/vf_xpsnr.c`, LGPL-2.1+)

**Patent caveat (MUST appear in `descriptor.license` and the About dialog):** Fraunhofer HHI's original plugin licence excludes patent rights; the FFmpeg version is LGPL but grants no patent licence either. OVT ships `xpsnr` as a separately built plugin (`plugins/ovt-metric-xpsnr/`, option `OVT_BUILD_METRIC_XPSNR`, default ON) so distributors can omit it.

Definition (Helmrich et al., ITU Journal 2020, as implemented by FFmpeg):
```
N  = 4·round( 32·sqrt( W·H / (3840·2160) ) )                  block size (64 at 1080p, 128 at 2160p)
for each N×N block k of plane Y (partial blocks allowed), frame t:
  SSE_k   = Σ (ref − dist)²
  a_s,k   = Σ |h_s(x,y)| / (block samples)        spatial activity, h_s = high-pass (FFmpeg: 12-tap 2-D kernel for N≥...; see source) on the reference
  a_t,k   = Σ |h_t(x,y)| / (block samples)        temporal activity, h_t = ref_t − ref_{t−1} (1st order), or the 2nd-order difference ref_t − 2·ref_{t−1} + ref_{t−2} when fps ≥ 32 (vf_xpsnr.c: `if (fps >= 32) diff2nd else diff1st`)
  a_k     = max( a_min, (a_s,k + 2·a_t,k) / ... )  — exact normalisation per vf_xpsnr.c
  w_k     = sqrt( a_pic / a_k )                   with a_pic = sqrt( 16 · 2^(2b−9) / sqrt( max( W·H / (3840·2160), 0.00001 ) ) )  (vf_xpsnr.c `init()`: `s->avg_act`)
wSSE_t   = Σ_k w_k·SSE_k ;  XPSNR_t = 10·log10( peak²·W·H / wSSE_t )
sequence: XPSNR = 10·log10( peak²·W·H·T / Σ_t wSSE_t )
chroma planes reuse the luma block weights w_k of the co-located luma block (vf_xpsnr.c computes the weights once from the luma plane and applies them to every plane; chroma blocks are N/sub_w × N/sub_h); the per-plane XPSNR triple is reported, no combined value
```
The high-pass kernel coefficients, the `a_min` floor, the temporal term's frame-rate switch and the exact `a_pic` normalisation MUST be transcribed from the pinned FFmpeg source (7.1.x, `vf_xpsnr.c` functions `get_avg_xpsnr`, `highds`, `diff1st`, `diff2nd`, `calc_squared_error_and_weight`) rather than from this summary; this chapter fixes the structure and the oracle. Output `values = [y, u, v]` per frame and sequence-level `[y, u, v]` from `finish`.

**Oracle:** FFmpeg 7.1 `xpsnr` filter `stats_file`, per-frame and sequence XPSNR, tolerance `1e-3 dB` (the stats file prints 4 decimals). The oracle run uses one clip at 30 fps (1st-order temporal term) and one at 60 fps (2nd-order term).

### 9.4.9 `si_ti` (ITU-T P.910 Spatial / Temporal Information; no-reference)

Both definitions are implemented; option `{"definition":"2008"|"2023"}`, default `2023`.

*P.910 (04/2008) §7.7, as FFmpeg `siti`:* on the luma plane `Y`, right-shifted to 8 bits, then expanded from limited to full range exactly as FFmpeg `convert_full_range` (`255·clamp(Y−16, 0, 219)/219`, integer) unless `color.full_range` is set (#1378; values for limited-range input are 1.1644× the literal P.910 formula, as with FFmpeg; a stream deeper than 8 bits is shifted first and the oracle is fed the same 8-bit picture, which deliberately differs from FFmpeg's native-depth result, listed in `docs/metrics_differences.md`):
```
Sobel: Gx = [−1 0 1; −2 0 2; −1 0 1] ⊛ Y,  Gy = Gxᵀ ⊛ Y,  G = sqrt(Gx² + Gy²)   (interior pixels only, 1-pixel border excluded)
SI_t = std_space(G),   TI_t = std_space(Y_t − Y_{t−1})   (population std; TI undefined for the first frame)
sequence: SI = max_t SI_t,  TI = max_t TI_t
```
*P.910 (10/2023) Annex, as `siti-tools` (Robitza):* convert `Y` to normalised `E'` (range per stream), apply the display model, PU21 variant and scaling of the pinned `siti-tools` (0.6.0: SDR BT.1886 as `(300 − 0.1)·V^2.4 + 0.1`, Lw = 300, Lb = 0.1; PQ input used as is, with no conversion, in both domains; PU21 `banding` mode with its own `p_min`/`p_max`; HLG with siti-tools' curve), as listed in `docs/si_ti.md`, to obtain the signal, re-encode it in the `pq` (default `"domain":"pq"`) or `pu21` (`"domain":"pu21"`) domain, and apply the same Sobel/std/max steps on the float result. The mode is selected from `color.transfer` (16 PQ, 18 HLG, else SDR) and `color.full_range`; for a PQ clip the `pu21` domain therefore gives the same numbers as `pq`, as in siti-tools. The exact scaling and the EOTF defaults MUST be matched to the pinned `siti-tools` version (`siti_tools/siti.py`) and recorded with file:line in `docs/si_ti.md` (#1378, Reviewer C).

`values = [si, ti]` per frame (ti = NaN for frame 0), `finish` → `[si_max, ti_max, si_mean, ti_mean]`. `kind = NoReference`.

**Oracles:** FFmpeg `siti` (2008) tolerance `1e-3`; `siti-tools` 0.6.0 (pinned) (2023) tolerance `1e-3`.

### 9.4.10 HDR kernels (phase 4)

**`de_itp`** — ΔE-ITP per pixel from the `ICtCp` domain (§9.2.5 f) for ref and dist; `values = [mean, p95, max]` per frame (lower is better, `range 0..1080`: the descriptor's `range_max` is the largest ΔE the ICtCp ranges allow, see below; typical < 10); map = block mean. Oracle: Python reference `tests/oracles/de_itp_ref.py` (NumPy, double precision, same formulas), tolerance `1e-3` on the mean, plus `max ≤ 2e-2` (the float32 PQ curves of `transfer_hwy.cpp` leave about 1e-5 in I, which ΔE multiplies by 720; measured on a +1 luma code offset: mean 2.4e-4, p95 1.7e-4, max 7.7e-3; the record keeps all three; a double-precision PQ for the ICtCp domain would be a separate WI). p95 is NumPy's linear interpolation between order statistics (§9.8.1); the map blob id is `de_itp/itp/<frame>/<B>` with component 3 (combined) and `value_kind` 1; `range_max = 720·√(1² + 0.5² + 1²) = 1080`, the largest ΔE the ICtCp ranges allow (I ∈ [0, 1], Ct, Cp ∈ [−0.5, 0.5], T = Ct/2) (#1542). The ICtCp conversion is cross-checked by `tests/oracles/domain_ref.py` (NumPy, double precision) to `1e-4` in I/Ct/Cp (WI-3.303 AT4); the former libplacebo `pl_color_space` cross-check is dropped because libplacebo has the conversion only as shader code with no CPU path (#1542 point 8, owner-approved substitution).

**`pu21_psnr`, `pu21_ssim`** — descriptor domain `LinearLight` (#1542: PU21(Y) cannot be recovered from the PU21 domain's R, G, B planes, so the metric applies the `normalize/pu21.cpp` encoding itself to Y, R, G and B; its r/g/b equal the `PU21` domain's planes); only primaries 1 (BT.709) and 9 (BT.2020) are accepted, ref and dist primaries must match, anything else fails with `OVT_E_UNSUPPORTED` and **`VQ-HDR-0004`** (Error, once per metric instance, naming both primaries; §9.11.4) (a P3 path is future work). Luminance channel: `Y = 0.2627R + 0.6780G + 0.0593B` (BT.2020) or `0.2126R + 0.7152G + 0.0722B` (BT.709) in linear light before PU21. `peak = P_pu = 256` (§9.2.5 e, #1313), recorded in `MetricDescriptor.version` (`"pu21_psnr 1.0 peak=256"`, as `ssim` records its border; no schema change). `pu21_psnr` option `psnr_max_db` (default 100 dB) caps the value at MSE 0 like `psnr`'s `psnr_max`; the cap is reported as the value, never `+inf`. `pu21_ssim` is MATLAB's documented `ssim(T, R, 'DynamicRange', 256)`, the oracle's call: exact 11-tap Gaussian window (σ 1.5, normalised), replicate padding, output the size of the input, the mean of the map, `C1 = (0.01·P_pu)², C2 = (0.03·P_pu)²`, built on the WI-3.307 float building blocks (`ssim`'s own borders are unchanged). Option `channels ⊆ {y, r, g, b}`, default `["y"]`; `values = [y, r, g, b]` with NaN for channels not selected (§9.8 null rule); maps cover y only (`.ovtmap` component 0). Oracle: `gfxdisp/pu21` run in Octave via `tests/oracles/run_pu21.m`, which calls the pinned `pu21_encoder` and reimplements MATLAB's documented ssim because Octave's image package has no `ssim()` (an independent reimplementation, not the reference code; a MATLAB run, if ever available, would close that gap, and the record says so); tolerance `1e-3 dB` / `1e-4` SSIM. The fast test compares OVT with a committed `run_pu21.m` run on a synthetic 96×64 linear-light pair; the `syn_metrics_pq_1080p_pair` run on 8 frames is a manual record (`docs/acceptance/wi/WI-4.301.md`) that feeds OVT's own linear-light planes to Octave, isolating this metric from the PQ → linear step that WI-3.303's oracle covers (listed under Deviations), repeated on the pinned corpus bytes when they are available.

**`wpsnr`** (JVET HDR CTC, port of VTM `Picture::createLumaLevelToWeightTable` and the `WEIGHTED_PSNR` path):
```
x = luma code value of the REFERENCE scaled to 10-bit: x = C_ref · 2^(10 − b)
y = clamp( 0.015·x − 7.5, −3, 6 )
w(x) = 2^( y / 3 )                                 (per-sample weight; precomputed as a 1024-entry table)
wSSE_p = Σ w(x_i)·d_i²  for each plane (chroma uses the co-located luma weight)
wPSNR_p = 10·log10( peak² · N_p / wSSE_p )
```
`values = [y, u, v]`. The exact weight function MUST be re-verified against the pinned VTM tag (`source/Lib/CommonLib/Picture.cpp`); oracle: the VTM **encoder** log (`EncoderApp -c encoder_randomaccess_vtm.cfg -c <HDR CTC cfg> --PrintWPSNR=1 --PrintHexPSNR=1`, which prints per-frame and summary wPSNR; `PrintWPSNR` is an encoder-only option — the decoder has none), comparing OVT's `wpsnr` between the VTM source and the VTM reconstruction (`--ReconFile`), tolerance `1e-3 dB`.

**`psnr_l100`, `de100`** (JVET HDR CTC via HDRTools, BSD-3): convert both pictures to linear-light RGB BT.2020 (PQ EOTF), clip to `[0, 100]` cd/m², normalise by 100. `psnr_l100 = 10·log10( 1 / MSE_RGB )` over all three channels jointly. `de100`: convert the normalised linear RGB to CIE XYZ (BT.2020 matrix, §9.2.5 d) with white point = (100 nits → Y = 1), then to CIELAB (D65), then CIEDE2000 (`ΔE00`, Sharma et al. 2005 formulation, k_L = k_C = k_H = 1) per pixel; `de100 = mean ΔE00`, `psnr_de100 = 10·log10( 10000 / mean(ΔE00²) )`. `values = [psnr_l100]` and `[de100, psnr_de100]`. Oracle: HDRTools `HDRMetrics` (`-p EnableTFPSNR=1 -p EnableDE100=1`) pinned tag, tolerance `1e-3 dB`. CIEDE2000 scalar function is shared with nothing else in OVT (libvmaf has its own); it is unit-tested against the 34 Sharma test pairs (exact to `1e-4`).

### 9.4.11 Kernel summary table

| id | domain | per_plane | outputs | oracle | tol |
|---|---|---|---|---|---|
| `psnr` | CodeValue | yes | y,u,v,jvet,ffmpeg_avg,mse_*,map | libvmaf psnr / FFmpeg psnr | 1e-6 / 1e-4 dB |
| `ssim` | CodeValue | yes | y,(u,v),map | libvmaf float_ssim | 1e-4 |
| `ssim_x264` | CodeValue | yes | y,u,v,ssim_db_y | vendored x264 `pixel_ssim.c` oracle | 1e-6 |
| `identity` | CodeValue | yes | y,u,v,all | FFmpeg identity | exact |
| `xpsnr` | CodeValue | yes | y,u,v | FFmpeg 7.1 xpsnr | 1e-3 dB |
| `si_ti` | CodeValue→(2023: linear) | no | si,ti | FFmpeg siti / siti-tools | 1e-3 |
| `de_itp` | ICtCp | no | mean,p95,max,map | NumPy ref (mean 1e-3, max 2e-2); ICtCp via `domain_ref.py` | 1e-3 / 1e-4 |
| `pu21_psnr`,`pu21_ssim` | LinearLight (PU21 applied by the metric) | yes | y,r,g,b (default y; NaN for unselected) | pu21 (Octave) | 1e-3 dB / 1e-4 |
| `wpsnr` | CodeValue | yes | y,u,v | VTM encoder log (`--PrintWPSNR=1`) | 1e-3 dB |
| `psnr_l100`,`de100` | LinearLight | no | see text | HDRTools | 1e-3 dB |

---

## 9.5 libvmaf host

### 9.5.1 Version and build

* **Pinned version:** libvmaf **≥ 3.0.0** (3.x; D5), models `vmaf_v0.6.1`, `vmaf_v0.6.1neg`, `vmaf_4k_v0.6.1`, `vmaf_b_v0.6.3`, plus newer bundled models when the pinned tag ships them; the exact tag is recorded in `third_party/VERSIONS.md` and `MetricsResult.engine = "libvmaf <tag>"` is filled from `vmaf_version()`.
* **Build** (`third_party/libvmaf.cmake`, ExternalProject, Meson ≥ 1.1 + Ninja): `meson setup build --buildtype release --default-library static -Denable_float=true -Dbuilt_in_models=true -Denable_avx512=true -Denable_nvtx=false -Denable_cuda=false -Denable_docs=false` (these are the options of libvmaf 3.x `libvmaf/meson_options.txt`; there is no `enable_zimg` option). Chapter 14 §14.4.11 builds the oracle `vmaf` CLI with the **same** option set. NASM is required on x86_64 (installed via vcpkg `nasm`). On arm64 the NEON paths (`vif_neon.c` and whatever else the pinned tag has) are compiled automatically; the CMake script fails if `meson introspect` does not list the NEON sources on an arm64 host. For Android a Meson cross-file is generated from the NDK toolchain (`third_party/meson/android-<abi>.ini`).
* `enable_float=true` is needed to compile `float_ssim`/`float_ms_ssim`; **the VMAF integer (fixed-point) VIF/ADM path remains the default** used for `vmaf*` ids, matching the `vmaf` CLI default build. The parity test (§9.5.7) runs the CLI built from the *same* tree with the *same* options.
* Licence: BSD-2-Clause-Patent; the notice is added to `THIRD_PARTY_NOTICES.md` and the About dialog shows the patent grant text.

### 9.5.2 Threading model

* One `VmafContext` per (job, chunk). `VmafConfiguration.n_threads = 0` (synchronous feature extraction: with a libvmaf thread pool a frame's features are only guaranteed after flush, and `finish` returns one `FrameScore`, so the frame-by-frame delivery of §9.2.2 rule 3 needs synchronous extraction; the per-frame values do not depend on this choice, only throughput does), `n_subsample = spec.subsample` (so that temporal features still see every frame, as the `vmaf` CLI does; WI-3.309 passes 1 until the job wires `subsample` through to the plugin), `log_level = VMAF_LOG_LEVEL_WARNING`, `cpumask = 0`. Parallelism comes from OVT's chunks (§9.2.3, one context per chunk); with `chunks = min(threads, ceil(frames / 240))` a clip shorter than `240 · threads` frames uses fewer threads than requested, and a missed §14.9.3 VMAF budget is fixed by the chunk formula (a `spec-question`), not by `n_threads`. (#394)
* For sequences longer than 240 frames and `threads > 1`, the job runs `chunks` contexts in parallel (§9.2.3). Each chunk is fed **one extra frame pair before and one after** its kept range (`lookbehind = 1`, `lookahead = 1`; the first chunk has no lookbehind frame, the last chunk no lookahead frame): libvmaf's `motion` feature of frame `t` is the SAD between the blurred reference frames `t−1` and `t` (0 for a frame without predecessor), and `integer_motion2(t) = min(motion(t), motion(t+1))` is appended by libvmaf when frame `t+1` arrives, with `motion2(0) = 0` for a context's first frame and `motion2(last) = motion(last)` written at flush, exactly as the CLI does for the first and last frame of a sequence. Recomputing frame `e` correctly therefore needs `e−1`, `e` and `e+1` in one context: **the scores of both overlap frames are discarded, never shifted**; a one-frame lookbehind alone cannot work because the following chunk sees the previous chunk's last frame as its index 0, where `motion2` is 0. With this overlap the per-frame scores are identical to a single-context run; CI asserts this (`metrics_vmaf_chunking_identity`, Netflix pair, 1/2/3/5/8 chunks). The costs are one extra decoded frame pair per chunk boundary. (#394)
* Pooling across chunks is done by OVT from the per-frame values (§9.8). For the bootstrapped model the CI (p95 lo/hi) is pooled by libvmaf only within a chunk; across chunks OVT pools the per-frame bagging scores and CIs by the same mean rule; the result records `"ci_pooling":"ovt_mean"`.
* `VmafContext` is never shared between threads; `vmaf_read_pictures` is called from the chunk's thread only.

### 9.5.3 Bundled models and OVT ids

All models are compiled in (`built_in_models=true`) and loaded with `vmaf_model_load(&model, &cfg, "<name>")`; the JSON files are also installed to `share/ovt/vmaf/*.json` for the parity test and for users who want to inspect them.

| OVT id | libvmaf model / feature | `VmafModelConfig.flags` | Notes |
|---|---|---|---|
| `vmaf` | `vmaf_v0.6.1` | 0 | default; also drives `vmaf_phone` when option `{"phone":true}` → `VMAF_MODEL_FLAG_ENABLE_TRANSFORM` |
| `vmaf_neg` | `vmaf_v0.6.1neg` | 0 | codec-evaluation variant |
| `vmaf_4k` | `vmaf_4k_v0.6.1` | 0 | |
| `vmaf_b` | `vmaf_b_v0.6.3` (model collection) | 0 | `vmaf_model_collection_load`; values `[bagging, ci_p95_lo, ci_p95_hi, stddev]` |
| `vmaf_<name>` | any further model JSON bundled by the pinned tag (`model/*.json` with `built_in_models`) | 0 | ids generated from the model file names found at build time by `tools/gen_vmaf_ids.py` (`vmaf_float_v0.6.1` → `vmaf_float`, …); the generated list is checked into `core/src/metrics/vmaf/vmaf_models.inc`; absence of a model is not an error |
| `ms_ssim` | feature `float_ms_ssim` | — | luma |
| `psnr_hvs` | feature `psnr_hvs` | — | values `[psnr_hvs, psnr_hvs_y, psnr_hvs_cb, psnr_hvs_cr]` |
| `ciede2000` | feature `ciede` (CLI `--feature ciede`; JSON key `ciede2000`) | — | value `[ciede2000]` |
| `cambi` | feature `cambi` | — | options map 1:1 to libvmaf's (`window_size, topk, tvi_threshold, max_log_contrast, enc_width, enc_height, enc_bitdepth, src_width, src_height, full_ref, eotf (bt1886\|pq), heatmaps_path`; `eotf` defaults from a named display-model preset (WI-4.311): only a named preset defaults `eotf`; with `auto` the default waits for WI-4.313, and a PQ or HLG reference scored without `eotf` gets `VQ-HDR-0005` (accepted `spec-question` #2145)); `kind = NoReference`, `outputs = [cambi]`; `full_ref` accepts only `false` (`true` → `OVT_E_UNSUPPORTED`; a full-reference variant would be its own FullReference id, e.g. `cambi_fr`, with `[cambi, cambi_source, cambi_full_reference]`); the host feeds libvmaf a copy of the distorted picture as the reference, which non-full-ref CAMBI ignores (#460). `heatmaps_path` in a job names the parent of a private `ovt-cambi-<random>` directory per instance (the system temp directory when the value is empty); the raw files are converted to `MapBlob`s at `finish` (§9.9.4) and then deleted; with no job the option behaves exactly as in libvmaf and the files are kept. Raw files are held on disk until the instance finishes, about 2.7 bytes per luma sample per frame, so peak use is the frames of the chunks running at once (accepted `spec-question` #2111; WI-4.307) |
| `vif` | extractor `vif` (libvmaf 3.0.0's **integer** VIF: `vmaf_fex_integer_vif.name == "vif"`, what `vmaf --feature vif` runs; `vmaf_use_feature(ctx, "integer_vif", …)` returns `-EINVAL`, `integer_vif` is only a provided-feature name) or extractor `float_vif` with option `{"float": true}` (requires `-Denable_float=true`, §9.5.1) (#460) | — | `descriptor.outputs = [integer_vif_scale0, integer_vif_scale1, integer_vif_scale2, integer_vif_scale3]` always (the descriptor takes no options); with `{"float": true}` the same four positions hold libvmaf's `vif_scale0..3` and the libvmaf-schema JSON export (§9.9.2) renames them (#460) |
| `vmaf_psnr` | feature `psnr` with `enable_chroma=true, enable_apsnr=true` | — | per-frame `values = [psnr_y, psnr_cb, psnr_cr]`; `finish` returns no sequence-level score, because libvmaf 3.0.0 keeps `apsnr_y/cb/cr` as collector aggregates with no public getter (only `vmaf_write_output`); `enable_apsnr=true` is still passed so the CLI parity run uses the same configuration, and the libvmaf-schema export takes `apsnr_*` from OVT's own `psnr` (§9.4.2) (#460); only used by the parity test and the libvmaf-schema JSON export; the GUI shows OVT's own `psnr` |

Feature ids (`ms_ssim`, `psnr_hvs`, `ciede2000`, `cambi`, `vif`, `vmaf_psnr`) read no neighbouring frame: they return frame `t`'s score from `score(t)` and need no chunk overlap (`lookbehind = lookahead = 0`); only the model ids need the §9.5.2 overlap and the late `finish` score. `vmaf_host.h` exposes the per-id overlap so the job can plan chunks (#460).

Each id is a separate `ovt_MetricApi` function table internal to `libovt-core`, registered as a built-in through `PluginRegistry::register_builtin` at start-up (FR-VQ-001); the ids are **not** exported C symbols (no `ovt_metric_vmaf_<id>()` in a public header). Third-party plugins use the same ABI through `ovt_metric_v1()`. (#394)

### 9.5.4 Filling `VmafPicture` from `ovt_MetricPlanes`

```cpp
VmafPixelFormat fmt = (pv.planes == 1) ? VMAF_PIX_FMT_YUV400P
                    : (sub_w == 2 && sub_h == 2) ? VMAF_PIX_FMT_YUV420P
                    : (sub_w == 2)               ? VMAF_PIX_FMT_YUV422P : VMAF_PIX_FMT_YUV444P;
VmafPicture pic; vmaf_picture_alloc(&pic, fmt, pv.bit_depth, pv.width[0], pv.height[0]);
for (int p = 0; p < pv.planes; ++p) {                    // libvmaf allocates chroma as (w >> 1) × (h >> 1), rounded down
  const uint32_t w = std::min<uint32_t>(pv.width[p], pic.w[p]), h = std::min<uint32_t>(pv.height[p], pic.h[p]);
  for (uint32_t y = 0; y < h; ++y)
    memcpy((uint8_t*)pic.data[p] + y * pic.stride[p], pv.data[p] + y * pv.stride_bytes[p], w * pv.sample_bytes);
}
vmaf_read_pictures(ctx, &ref_pic, &dist_pic, index);   // libvmaf takes ownership and unrefs both pictures
```
Rules: `index` is the 0-based position within the chunk (libvmaf requires consecutive indices starting at 0 per context; OVT keeps a `chunk_index → decode_index` table). Bit depth must be 8, 10, 12 or 16 and **equal for ref and dist** — the normalisation stage guarantees this (`promote_lower`). 8-bit samples are `uint8_t`, higher depths `uint16_t` host-endian (little-endian on all target platforms). A copy is unavoidable because libvmaf frees the picture. For an odd-sized picture libvmaf's subsampled chroma planes are one column/row smaller than OVT's (`w >> 1`, `h >> 1`), so the copy is clipped to `min(pv.width[p], pic.w[p])` × `min(pv.height[p], pic.h[p])` and the last chroma column/row is dropped exactly as the `vmaf` CLI does (#394). `vmaf_read_pictures(ctx, NULL, NULL, 0)` flushes at the end of the chunk.

### 9.5.5 Reading scores

* Per frame: `vmaf_score_at_index(ctx, model, &score, idx)` for model-based ids; `vmaf_feature_score_at_index(ctx, "float_ssim", &score, idx)` etc. for feature ids. Feature names are exactly those libvmaf writes in its JSON (`"vmaf"`, `"integer_motion2"`, `"float_ssim"`, `"psnr_y"`, …).
* Pooled: OVT computes mean/harmonic/min/percentiles itself (§9.8) but **also** calls `vmaf_score_pooled(ctx, model, method, &s, 0, n−1)` once per method — `method` is a single `enum VmafPoolingMethod` value, so three calls: `VMAF_POOL_METHOD_MEAN`, `VMAF_POOL_METHOD_HARMONIC_MEAN`, `VMAF_POOL_METHOD_MIN` (and `VMAF_POOL_METHOD_MAX` for the `max` key of the libvmaf JSON) — in the parity test and asserts `|Δ| ≤ 1e-9`, which pins OVT's pooling to libvmaf's.
* Every feature libvmaf computed for the model (e.g. `integer_adm2`, `integer_vif_scale0..3`, `integer_motion2`) is captured into `FrameScore.values` behind the main score, with names in `descriptor.outputs`, so the libvmaf-schema JSON export (§9.9.2) can be reproduced in full.

### 9.5.6 Bit-depth handling

libvmaf accepts 8–16 bit input and internally scales the VIF/ADM features so VMAF scores are comparable across depths. OVT does **not** convert 10-bit content to 8-bit before VMAF (unlike ffmpeg-quality-metrics' default). When ref and dist differ in depth the lower is promoted (shift), which is exactly what the `vmaf` CLI cannot do (it requires equal `-b`); the parity test therefore uses equal-depth inputs only. The applied depth is in `normalization.applied`.

### 9.5.7 Bit-exact parity test against the `vmaf` CLI

Test `metrics_vmaf_cli_parity` (`core/tests/metrics/vmaf_parity_test.cpp`, runs in CI on macOS arm64 and Linux x86_64):

1. Build the `vmaf` CLI from the same pinned tree with the same Meson options (`-Denable_float=true -Dbuilt_in_models=true`); the ExternalProject installs it as `third_party/install/bin/vmaf`.
2. Inputs: Netflix `python/test/resource/yuv/src01_hrc00_576x324.yuv` (reference) and `src01_hrc01_576x324.yuv` (distorted), 8-bit 4:2:0, 576×324, 48 frames; plus a 10-bit pair generated by `tests/oracles/make_10bit.py` (left shift by 2, lossless).
3. Run the CLI: `vmaf -r ref.yuv -d dist.yuv -w 576 -h 324 -p 420 -b 8 --model version=vmaf_v0.6.1 --model version=vmaf_v0.6.1neg:name=vmaf_neg --feature psnr --feature float_ssim --feature float_ms_ssim --feature psnr_hvs --feature ciede --feature cambi --json -o cli.json` and once more with `--subsample 3` and `--threads 4`. (For `.y4m` inputs `-w/-h/-p/-b` are omitted; the CLI reads them from the Y4M header.) Every non-default model or collection is given `name=<OVT id>` (`vmaf_neg`, `vmaf_4k`, `vmaf_b`), so the comparison in step 5 needs no key mapping; the committed `vmaf_b` goldens recorded unnamed (`vmaf_bagging`) are WI-3.310's and WI-3.591's to re-record or map (PR #2122).
4. Run OVT: `ovt metrics -r ref.yuv --reference-raw 576x324:yuv420p:8 -d dist.yuv --distorted-raw 576x324:yuv420p:8 -m vmaf,vmaf_neg,vmaf_psnr,ssim,ms_ssim,psnr_hvs,ciede2000,cambi --align none --threads 4 --format vmaf-json -o ovt.json` (chapter 12 §12.2.9 grammar, `--format vmaf-json` = the libvmaf-compatible layout of §9.5.8; and with `--subsample 3`). `--align none` and no scaling guarantee the same planes are fed; raw YUV has no colour metadata so no zimg conversion occurs.
5. Compare `cli.json` and `ovt.json`: for every frame and every metric key present in both, the numbers MUST be equal after formatting with libvmaf's own `%.6f`; `pooled_metrics.{mean,harmonic_mean,min,max}` likewise; `version` and `fps` keys are ignored. Any difference fails the test and prints the first differing frame/key.
6. Additionally assert OVT's own `psnr` equals the CLI's `psnr_y/cb/cr` within `1e-6` and OVT's own `ssim` (with the `libvmaf` border policy) equals `float_ssim` within `1e-4`.

### 9.5.8 libvmaf-compatible JSON export

`ovt metrics --format vmaf-json -o <file>` (chapter 12 §12.2.9; exporter `ovt_metrics_export_vmaf_json`, WI-3.310a) writes the exact schema `vmaf_write_output(..., VMAF_OUTPUT_FORMAT_JSON)` produces for libvmaf 3.x:

```json
{ "version": "<libvmaf tag>", "fps": 24.0,
  "frames": [ { "frameNum": 0, "metrics": { "integer_adm2": 0.96, "integer_motion2": 0.0, "integer_vif_scale0": 0.5, "...": 0, "psnr_y": 34.1, "float_ssim": 0.93, "vmaf": 76.1 } } ],
  "pooled_metrics": { "vmaf": { "min": 0, "max": 0, "mean": 0, "harmonic_mean": 0 }, "psnr_y": { "min": 0, "max": 0, "mean": 0, "harmonic_mean": 0 } },
  "aggregate_metrics": {} }
```
Metric keys are libvmaf's names; the default model keeps `vmaf`, and every other model or collection is loaded with `name=<OVT id>` so that libvmaf writes the OVT id as the key: `vmaf_neg`, `vmaf_4k`, and for the bootstrapped model `vmaf_b_bagging`, `vmaf_b_ci_p95_lo`, `vmaf_b_ci_p95_hi`, `vmaf_b_stddev` (Fable reviewer's ruling on PR #2122, WI-3.310a). Numbers are printed with `%.6f`; `fps` is the reference frame rate. OVT-only metrics never appear in this file; they go to the OVT JSON (§9.9.2).

**Exporter contract (Fable reviewer's ruling on `spec-question` #2107; deterministic per §0.7.5).** `ovt_metrics_export_vmaf_json(report_fb, report_size, out)` takes the bytes `ovt_metrics_job_results()` hands out, a size-prefixed `MetricsReport` with identifier `OVTR` (a plain buffer is accepted too), like `ovt_metrics_export_json`/`_csv`/`_fb`: `OVT_E_INVALID_ARG` for NULL `report_fb` or `out`; `report_size == 0` and every buffer the verifier rejects are `OVT_E_CORRUPT` with `ovt_last_error()` `API-0003`; `OVT_E_UNSUPPORTED` when the report holds no libvmaf result, `ovt_last_error()` "vmaf-json: the report has no libvmaf result" (no new registry row; the CLI refuses earlier, chapter 12 §12.1.3 `CLI-0006`). `report_fb` is borrowed for the call; the function reads only its arguments and may run concurrently. `*out` is zeroed on entry, filled only on `OVT_OK`, caller-owned, released with `ovt_buffer_free()`, NUL-terminated after `size` bytes (chapter 12 §12.3.1 rule 3a); one line, no trailing newline (the CLI adds the framing of chapter 12 §12.1.4). One report is one distorted stream (`MetricsReport.distorted_name`); the CLI calls once per `--distorted`. Content: every `MetricsResult` whose `engine` starts with `"libvmaf "` (the models and features of §9.5.3 under the names libvmaf's collector uses: `vmaf`, `vmaf_neg`, `integer_adm2`, `psnr_y`, `float_ssim`, `float_ms_ssim`, `cambi`, …) and nothing else: results of other engines never appear, not even under a libvmaf-looking name (OVT's own `ssim` kernel matches `float_ssim` only to 1e-4, §9.4.3, which would break the §9.5.7 rule). `frames[]` has one entry per distorted frame scored by a libvmaf result, ordered by `FrameScore.frame.display_index`; `frameNum` is that display index (a `--subsample 3` run emits 0, 3, 6, …); `metrics` is the union over the selected results of `descriptor.outputs[i]` → `values[i]`, models before features, each in `outputs[]` order, and a frame missing from one result omits that key. `pooled_metrics` has one object per key present in `frames[]` with `min` (`pooled_min`), `max` (computed over the scored frames; the schema has no `pooled_max`), `mean` (`pooled_mean`) and `harmonic_mean` (`pooled_harmonic`), over scored frames only; `aggregate_metrics` is `{}`. `version` is libvmaf's version from the engine string after `"libvmaf "`; `fps` is `normalization.applied.ref.fps` of the first selected result (§9.3.4), `null` when absent; the §9.5.7 comparison ignores both. Numbers are `%.6f`, NaN and the infinities `null`, keys in the order above (only values are compared).


---

## 9.6 UVQ host (no-reference, ONNX Runtime)

### 9.6.1 Source and pins

* **Source repository:** `google/uvq` (https://github.com/google/uvq), **Apache-2.0** (code and weights). Pinned to a commit hash recorded in `third_party/VERSIONS.md` (`UVQ_COMMIT`). The pinned commit is `c204ecc0` (2026-09-29, owner decision 2026-11-05, issue #47): the published models are **PyTorch** checkpoints run by `uvq_inference.py <video> --model_version 1.0|1.5` (`torch == 2.8.0` CPU; TensorFlow and `tf2onnx` are no longer involved, the last TensorFlow revision `d563abfa` is not used); two model generations are used: **UVQ 1.5** (default; sub-networks ContentNet, DistortionNet, AggregationNet, one score per sampled frame) and **UVQ 1.0** (the 2021 model; ContentNet, CompressionNet, DistortionNet, AggregationNet, research §4b). The exact directory and signature names MUST be read from the pinned commit and recorded in `docs/dev/uvq_preprocessing.md`.
* **ONNX Runtime:** pinned ≥ 1.20 (exact version in `VERSIONS.md`), MIT licence, consumed as the prebuilt C/C++ package per platform (vcpkg `onnxruntime` where available, else `third_party/onnxruntime.cmake` download with SHA-256). Execution providers: **CoreML EP** on macOS (`OrtSessionOptionsAppendExecutionProvider_CoreML`, flags `COREML_FLAG_USE_CPU_AND_GPU`), **XNNPACK EP** on Android (default; the NNAPI EP is deprecated by Android as of API 35 and is used only when the option `"ep":"nnapi"` is given on a device with API < 35, falling back to XNNPACK when NNAPI rejects the graph), **CPU EP** on Linux (and as the universal fallback). `OVT_UVQ_FORCE_CPU=1` forces the CPU EP everywhere (used by golden tests so scores are platform-independent).
* `MetricsResult.engine = "onnxruntime <OrtGetApiBase()->GetVersionString()> / uvq <1.5|1.0> <UVQ_COMMIT[:8]> / ep=<coreml|nnapi|xnnpack|cpu> / swscale <major.minor.micro>"`, the last from the runtime `swscale_version()`, not the header (accepted `spec-question` #2149); as every engine string, it enters `run_id` (§9.9.4, #2144), so a swscale change that could shift scores gives a new key.

### 9.6.2 Model export work item (deliverable spec)

The export is a Python tool `tools/uvq_export/export_uvq.py` (runs in a venv with the pinned `torch == 2.8.0` CPU and `torchvision`; **PyTorch is never a runtime dependency of OVT**):

1. Clone `google/uvq` at `UVQ_COMMIT`; download the official PyTorch weights through the repo's own instructions; verify their SHA-256 against `tools/uvq_export/weights.sha256`.
2. For each sub-network and each generation, export the PyTorch module with **`torch.onnx.export`** (opset 17, TorchScript exporter, fixed input shapes `[1, F, C, H, W]` freezing the batch and frame dimensions; the geometry is read from the pinned source, see §9.6.4). When the exporter rejects an op, re-implement the failing layer manually in the ONNX graph and document it in `report.json`. CompressionNet (1.0 only) takes the fixed frame stack; the aggregator takes the concatenated feature vector (size read from the source and recorded in the preprocessing table).
3. Produce **fp32 reference** models (`uvq15_{content,distortion,aggregation}.onnx` and `uvq10_{content,compression,distortion,aggregation}.onnx`) and **fp16 variants** (`onnxconverter_common.float16.convert_float_to_float16`, keep IO fp32) for Android/CoreML.
4. Run `onnxruntime` CPU on the fp32 models and compare with the reference CLI (`python uvq_inference.py <clip>.mp4 --model_version 1.5` and `--model_version 1.0` at the pinned commit; the exact flags are read from the pinned README) on the **20 YouTube-UGC clips** `ytugc_clip01` … `ytugc_clip20` (entries of the single manifest `tests/corpora/manifest.json`, chapter 14 §14.3.1; mixed resolutions and orientations): MOS `|Δ| ≤ 0.01` per clip; per-chunk labels identical in argmax. fp16: `|Δ| ≤ 0.02` MOS, documented in the export report.
5. Write `docs/dev/uvq_preprocessing.md` (§9.6.4) and `tools/uvq_export/report.json` (per-clip deltas, ORT version, opset, hashes).
6. Upload the `.onnx` files as release assets (`https://github.com/openvideotools/ovt/releases/download/uvq-models-<UVQ_COMMIT[:8]>/<file>`; the upload is a publishing step done by the owner, the manifest carries the hashes of the deterministic export); write `core/share/models/uvq/manifest.json` (installed to `${CMAKE_INSTALL_DATADIR}/ovt/models/uvq/manifest.json`, chapter 13 §13.2.6 install layout) with URL, size, SHA-256 and licence for each file.

### 9.6.3 Weight distribution

Models are **not** in the repository or the APK/DMG. `manifest.json` (schema below) is bundled; the GUI/CLI downloads on first use into `<cache_root>/models/uvq/`, where `<cache_root>` is the cache root of chapter 06 §6.7 (D32: `$XDG_CACHE_HOME/ovt/` on Linux, `~/Library/Caches/org.openvideotools.ovt/` on macOS, `Context.getCacheDir()/ovt/` on Android), verifies SHA-256, and refuses to load a file whose hash mismatches (`OVT_E_CORRUPT`, code `VQ-UVQ-0002`). `ovt models fetch uvq` does the same from the CLI.

**Download consent (accepted `spec-question` #2132).** The library never opens a network connection unless the request says so: the `uvq` options JSON (§9.6.5) carries `"download": false|true`, default `false`; with `false` and a missing model the metric fails at create with `VQ-UVQ-0001` and the job's other metrics still run. No default, environment variable or config file turns `download` on: the CLI sets it only from `--opt uvq.download=true` or `ovt models fetch uvq`, the GUI only after a confirm dialog the user accepts, and CI and tests never set it (they get models from the corpora/model cache fetch, the CI owner's explicit request). `download` does not change results, so it is left out of the canonical options hash (§9.9.4) and of anything that keys a cache; the JobSpec echo may show it. The request is one HTTPS GET of the manifest URL with TLS verification on, no cookies, a generic `ovt/<version>` User-Agent and no telemetry; it writes to a temporary file in the cache directory, checks the manifest SHA-256 and only then renames into place, so a partial or wrong file never becomes a cache entry; a redirect to another host is followed only if the final bytes match the pinned hash. The hash is checked again on each load (`VQ-UVQ-0002`). A public C entry point for "fetch models" (for the GUI) is left to the WI that adds the GUI dialog.

```json
{ "schema": 1, "model": "uvq", "version": "1.5", "versions": ["1.5", "1.0"], "opset": 17, "source": "https://github.com/google/uvq", "commit": "<UVQ_COMMIT>", "license": "Apache-2.0",
  "labels": "labels_yt8m.txt",
  "files": [ { "name": "uvq15_distortion_fp32.onnx", "url": "https://.../uvq15_distortion_fp32.onnx", "bytes": 0, "sha256": "<hex>", "precision": "fp32",
               "uvq_version": "1.5", "role": "distortion", "inputs": [{"name": "frames", "shape": [1, 1, 3, 1080, 1920]}], "outputs": [{"name": "features", "shape": [1, 0]}] } ] }
```
`version` is the default generation; `versions`, `opset`, `labels` and the per-file `uvq_version`, `role`, `inputs`, `outputs` keys are additive (a reader ignores keys it does not know).

**Runtime loading (accepted `spec-question` #2138).** ONNX Runtime is loaded on first use of `uvq`, from the directory of `libovt_core` (or the app bundle's `Frameworks`), never by a bare name; a failure is `VQ-UVQ-0004`. The load is tried once per process and its outcome is kept, failure included: a failed load is not retried for each instance, and installing the library takes effect after a restart.

### 9.6.4 Preprocessing specification

The host reproduces the reference CLI's preprocessing exactly. **The exact geometry, frames-per-chunk, channel order, mean/std normalisation and interpolation MUST be read from the pinned source (`uvq_main.py`, `uvq_utils.py`, the SavedModel signatures, and the FFmpeg command lines they issue) and written to `docs/dev/uvq_preprocessing.md`; implementers MUST NOT guess them from this chapter.** What this chapter fixes is the *structure*:

1. **Frame sampling.** Option `fps` (default `1`, CLI `--opt uvq.fps=<n>`, chapter 12 §12.2.9; `-1` = every frame). UVQ 1.5 samples with FFmpeg `fps=<fps>:start_time=0:round=up` semantics and scores every sampled frame on its own (`F = 1`); UVQ 1.0 is fixed at 5 fps (`-r 5`) in 1-second chunks of 5 frames. Both score `ceil(duration) × fps` frames and pad any shortfall with black frames that count in the mean. **Stream timing (accepted `spec-question` #2132).** The plugin ABI carries no timestamps, duration or rotation (`ovt_FrameId` has only the two indices), and it is not changed: `uvq` is a built-in metric (registered like `vmaf_host`), and the host passes it a C++-only stream context at create time (an internal header under `core/src/metrics/host/`): the presentation timestamps and time base of the distorted stream, the container duration (`ceil` per `docs/dev/uvq_preprocessing.md` §2) and `TrackInfo.rotation`; the plugin samples by timestamp with the fps filter's rounding, rotates, and pads at `finish`. Times are counted from the first displayed picture: the stream's smallest presentation time, after edit lists, is subtracted before `fps=<fps>:start_time=0:round=up` sampling, as FFmpeg does when it starts the input at 0 (accepted `spec-question` #2149). A third-party plugin that needs timing would need a v2 ABI. **Chunking.** `round=up` sampling and the `ceil(duration) × fps` end padding are properties of the whole stream, so the host either runs `uvq` unchunked (`temporal_unit` = the whole stream) or gives each instance its chunk's timestamp range and lets only the last chunk pad; either way the sampled frame set is independent of `threads` (§9.2.2), shown by a test that runs two thread counts and gets identical sampled indices and scores.
2. **Rotation.** Apply the container display matrix (`TrackInfo.rotation`, Chapter 8) so the frame is upright, as the reference does via `--transpose`/ffprobe rotation. Option `{"rotation":"auto"|0|90|180|270}`.
3. **Colour (accepted `spec-question` #2149).** `uvq` takes `CodeValue` planes (§9.6.5 `"domain": "CodeValue"`) and converts them itself through **libswscale**, as the reference does: one swscale context per stream geometry, Y′CbCr → `rgb24` at the model geometry, `SWS_BICUBIC` with default parameters; the input matrix and range come from the stream's tags through `sws_setColorspaceDetails`, and untagged input gets swscale's default (BT.601, limited). On clips 01–03 this reproduces the reference's bytes exactly with FFmpeg n7.1.1 on x86-64 and aarch64. `model_rgb` (§9.2.5 g) stays defined but is no longer used by UVQ. libswscale is in every FFmpeg flavour OVT builds and is already an `ovt_core` dependency (chapter 13 §13.1); the UVQ preprocessing, and with it the `libswscale` link, is built only when `OVT_HAVE_UVQ` is on, so the Android APK (UVQ off) packages no libswscale and its 16 KB alignment check is unchanged. `docs/dev/uvq_preprocessing.md` records the reference's behaviour (#1340).
4. **Resize** to the model input geometry inside the same swscale context as step 3 (scaling in Y′CbCr, `SWS_BICUBIC`, the RGB conversion and 8-bit rounding at the output), as `docs/dev/uvq_preprocessing.md` §2 records it: UVQ 1.5 stretches to 1920×1080 (no letterbox); UVQ 1.0 letterboxes to 1280×720 with `force_original_aspect_ratio` and a black pad, then a bilinear 496×496 pass for ContentNet. Rotation (step 2) is applied to the Y′CbCr planes before scaling, as FFmpeg's autorotate runs before `scale`. Contexts are per chunk and never shared between threads, so the #2132 rule (the sampled frame set and scores independent of `threads`) holds; `metrics_uvq_parity` runs in CI on linux-x64 and macos-arm64, and because swscale picks SIMD paths at run time, results across machines rely on the 0.01 tolerance of acceptance test 1, not on byte identity (chapter 00 §0.7.5 determinism is per machine). A different kernel or order is a spec change, not a silent swap: the PR states the measured deltas and amends this step and `docs/dev/uvq_preprocessing.md` in the same PR (chapter 14 §14.1.2 rule 5; accepted `spec-questions` #2132 and #2149).
5. **Normalisation** per model (`× 2/255 − 1` after 8-bit rounding, as in the source); **chunking** into 1-second windows of `F` frames (`F = 1` for 1.5, `F = 5` for 1.0); padding per step 1.
6. **Inference**: run the feature nets per chunk (two for 1.5, three for 1.0), concatenate, run AggregationNet; the official MOS is AggregationNet's single output (`tanh(x) × 2 + 3`) for 1.5 and `compression_content_distortion` for 1.0.

`docs/dev/uvq_preprocessing.md` MUST contain a table: `model version | input tensor name | shape | dtype | channel order | value range/normalisation | frames per chunk | resize filter | source file:line`.

### 9.6.5 Descriptor and outputs

```json
{ "id": "uvq", "display_name": "UVQ (YouTube UGC MOS)", "kind": "NoReference", "domain": "CodeValue", "per_plane": false,
  "higher_is_better": true, "range_min": 1.0, "range_max": 5.0, "temporal_unit_frames": 1,
  "outputs": ["mos"],   // UVQ 1.5; for `uvq.version = "1.0"`: ["mos", "compression", "content", "distortion", "compression_content", "compression_distortion", "content_distortion", "compression_map4"]
  "license": "Apache-2.0 (google/uvq models); MIT (ONNX Runtime)", "version": "uvq 1.5 <commit8>" }
```
* `temporal_unit_frames = 1` on the *sampled* frame sequence (the descriptor counts sampled frames, so the host neither buffers nor overlaps extra frames; the plugin itself accumulates `F` sampled frames per 1-second chunk and emits nothing until a chunk is complete). The plugin emits one `FrameScore` per chunk with `frame.decode_index` of the chunk's first sampled frame. **UVQ 1.5:** a chunk is one sampled frame and `values = [mos]` (no maps, no labels). **UVQ 1.0:** a chunk is 1 s (5 frames) and `values = [mos, compression, content, distortion, compression_content, compression_distortion, content_distortion]` (the seven combinations of the README; `mos` = `compression_content_distortion`). `finish` emits the sequence-level `FrameScore` (`frame` absent, §9.2.2 rule 3) with the same vector (mean over chunks including padded black frames, as the reference CLI prints). The GUI accepts a single-value UVQ result.
* **Maps (UVQ 1.0 only):** per chunk, the CompressionNet 4×4 grid of predicted compression levels and the DistortionNet 2×2 grid (upsampled to 4×4 by repetition) are written as `MapBlob`s with `blocks_w = blocks_h = 4`, `block_size = ceil(W/4)` (`value_kind = 1`, lower level = less compression), `map_blob_id = "uvq/compression/<pair_index>/grid4"` and `"uvq/distortion/<pair_index>/grid4"` (`pair_index` per §9.4.7; UVQ is NoReference, so it is the distorted display index). Content labels (UVQ 1.0 only; top-5 of 3 862 YouTube-8M classes with probabilities) are **not** stored in the FlatBuffer (`FrameScore` has no string field, chapter 06 §6.5); they are written as the side file `<map_dir>/uvq/labels.json` (`{"chunks":[{"decode_index":0,"labels":[["Music",0.42],…]}]}`) next to the maps, and the OVT JSON export (§9.9.2) embeds the same array under `results[].extra.uvq_labels`. Label names come from `share/ovt/models/uvq/labels_yt8m.txt` (exported from the repo).

Options JSON: `{"version":"1.5"|"1.0", "fps": 1, "rotation":"auto", "precision":"fp32"|"fp16", "ep":"auto"|"cpu", "download": false}` (`download` defaults to `false`, is never turned on by a default, environment variable or config file, and is left out of the canonical options hash because it does not change results; §9.6.3, #2132).

### 9.6.6 Performance budget

Benchmark `bench_metrics_uvq_chunk` (§9.11.3): one 1-second chunk of a 1080p clip at `fps=1`, CPU EP on `m1-air-8gb`, XNNPACK fp16 on `pixel-tablet`. The pass/fail values are those of chapter 14 §14.9.3 (D19); this chapter repeats no numbers.

### 9.6.7 Caveats text (shown by the GUI next to UVQ results and in `ovt metrics -m uvq` stderr once)

> UVQ predicts a mean opinion score (1–5) for user-generated content as learned from the YouTube-UGC dataset. It uses no reference and is **not** a codec-comparison metric: it will not resolve small bitrate or QP differences the way VMAF or PSNR do, and its values are not comparable to VMAF's 0–100 scale. Scores depend on the frame-sampling rate (default 1 frame per second). HDR inputs are scored as the reference scores them, without tone mapping; UVQ was not trained on HDR. Model: google/uvq v{version} ({commit}), Apache-2.0; runtime: ONNX Runtime {ort_version}, execution provider {ep}.

---

## 9.7 Sidecar protocol (phase 4)

Out-of-process metrics for Python research code (ColorVideoVDP, HDR-VDP-3 via Octave, vmaf-torch). Host: `core/src/metrics/sidecar/`. Not available on Android (no Python runtime); the descriptor loader skips sidecars there.

### 9.7.1 Discovery and launch

* A sidecar is described by a manifest `*.ovt-sidecar.json` in `share/ovt/sidecars/` or `$OVT_SIDECAR_PATH`:
  ```json
  { "schema": 1, "id": "cvvdp", "exec": ["python3", "-m", "ovt_sidecar.cvvdp"], "cwd": null, "env": {"PYTORCH_ENABLE_MPS_FALLBACK": "1"},
    "handshake_timeout_s": 120, "frame_timeout_s": 120, "shm": "posix" }
  ```
* **Discovery order and cap** (accepted `spec-question` #1586): the directories are visited in search-path order (the entries of `$OVT_SIDECAR_PATH` in their listed order, then `share/ovt/sidecars/`), and within one directory the `*.ovt-sidecar.json` files are taken **sorted by byte-wise comparison of the UTF-8 file name** (not locale collation, not `readdir` order, not case-folded). Before any manifest takes a slot, three kinds are rejected with their own `VQ-PLUG-0001` reason and **use no slot**: a manifest that fails to parse or validate; a manifest whose `id` an earlier manifest already registered (first path wins, mirroring `ANA-PLG-0002` of chapter 12 §12.3.11); a manifest whose `id` is a built-in or plugin metric id. The remaining manifests take slots 0, 1, 2 … in that order; **at most 64 sidecars are registered per process**, and the 65th and every later one is rejected with `VQ-PLUG-0001` at Warning (`sidecar {id} ({path}): more than 64 sidecars are installed; this one is not registered`), listed in `PluginRegistry::rejections()` like a bad plugin file. A bound slot is never rebound or freed for the life of the process; a rescan adds new valid manifests to the free slots in the same order, a manifest that disappears keeps its slot and its next use fails with its `VQ-SIDE` code, so for a given set of files at process start the rejected set is always the same. The per-slot `ovt_MetricApi` tables are a fixed pool, so raising the cap is a one-constant change and no ABI change.
* **Registration without starting** (accepted `spec-question` #1585): a discovered manifest is registered by its `id` alone; the sidecar is handshaken (§9.7.2) when a job names its id or a call needs its full descriptor, and every job handshakes it fresh, so a job never uses the cache below. `ovt_metrics_list_descriptors()` (§9.10) **never starts a sidecar**: it lists the cached descriptor when a valid cache entry exists, otherwise a **placeholder built only from the schema's fields**, `{"id":<id>,"display_name":<id>,"kind":"FullReference","domain":"LinearLight", …schema defaults…, "outputs":[],"license":"","version":""}`; **`outputs: []` is the documented marker** of a descriptor that has not been handshaken yet (a real descriptor never has empty outputs, and the handshake validation rejects one that does, `VQ-PLUG-0001`), and no key outside the FlatBuffers field set is added (`ovt/metrics.h` and `docs/spec/schemas/ovt-cli-1.schema.json` `MetricDescriptor` with `additionalProperties: false` stay true). `FullReference` is correct for every §9.7 sidecar; `LinearLight` is a placeholder only. A handshake that fails at use time fails the metric with its `VQ-SIDE` code and also records a `VQ-PLUG-0001` rejection naming the manifest.
* **Descriptor cache** (#1585; a listing hint only): every successful handshake writes `$XDG_CACHE_HOME/ovt/sidecars/<id>.json` (the platform cache directory on macOS) atomically (temporary file in the same directory, then rename; a failed write is logged at Debug and never fails the job; listing never writes). An entry is used only if it parses with the same strict descriptor parser as the handshake (no new parser of untrusted bytes; `fuzz_sidecar_messages` covers it), carries `"cache_version":1` and the `"manifest_sha256"` of the current manifest bytes, and its descriptor `id` equals the manifest `id`; anything else is a miss that yields the placeholder, logged at Debug without a warning. An upgraded sidecar whose descriptor changed while its manifest did not shows the old fields in `--list` until its next run and never produces wrong results. Because the list output depends on the cache, every test that lists descriptors, CLI goldens included, sets `XDG_CACHE_HOME` (and the macOS equivalent the code reads) to a fresh temporary directory and asserts the placeholder for a sidecar that has never run.
* Launch: `posix_spawn` with stdin/stdout pipes, stderr to the OVT log (level info), **restricted environment** (§0.7.8): only `PATH`, `HOME`, `LANG`, `TMPDIR`, `XDG_*`, `PYTHON*`, `CUDA_VISIBLE_DEVICES`, `OMP_NUM_THREADS` and the manifest's `env` are inherited; `OVT_SIDECAR_PROTOCOL=1` is set. The child is placed in its own process group so it can be killed with its descendants.
* Messages are **JSON Lines** (one UTF-8 JSON object per `\n`-terminated line, no embedded newlines, ≤ 1 MiB per line) in both directions. Anything on stdout that is not valid JSON is a protocol error (`VQ-SIDE-0003`).

### 9.7.2 Handshake

1. Child → host, first line within `handshake_timeout_s` (heartbeats `{"status":"loading","message":"..."}` allowed every ≤ 10 s while a model loads):
   `{"ovt_sidecar":1,"descriptor":{<MetricDescriptor as JSON, same field names as the FlatBuffer>},"capabilities":{"shm":["posix"],"domains":["linear_light","code_value"],"max_width":4096,"max_height":2304,"map":true}}`. The descriptor is validated with the strict parser; one with empty `outputs` is invalid and rejected (`VQ-PLUG-0001`), because `outputs: []` marks a not-yet-handshaken placeholder in §9.7.1 (#1585).
2. Host → child: `{"cmd":"configure","options":{...plugin options...},"display_model":{"preset":"pq_1000","peak_nits":1000,"black_nits":0.005,"eotf":"pq"},"geometry":{"width":1920,"height":1080,"planes":3,"sample_format":"float32","bit_depth":10,"chroma_format":1,"domain":"linear_light","fps":24.0,"color":{"primaries":9,"transfer":16,"matrix":9,"full_range":0}}}`. `bit_depth` is the coded depth after §9.2.4 step 4 and `chroma_format` uses the `ovt_ColorDescription.chroma_format` codes (0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4); `width`/`height` are the luma size of the normalised picture (after crop and scale) and chroma planes are `ceil(width / sub_w) × ceil(height / sub_h)`; sample size: `sample_format` 0 with `bit_depth ≤ 8` → 1 byte, 0 with 9..16 → little-endian uint16 with the value in the low bits, 1 → float32; `linear_light` sidecars (`planes` 3, float32 RGB) ignore `chroma_format` and receive 3 (#1351).
3. Child → host: `{"ok":true,"engine":"<optional, ≤ 1 KiB: the adapter's engine version and effective configuration, written verbatim to MetricsResult.engine; default \"<id> <descriptor.version>\">"}` or `{"error":{"code":"unsupported_geometry","message":"..."}}` → host fails the metric with `OVT_E_PLUGIN`. `engine` (#1514, Fable reviewer): first token the sidecar `id`, second the adapter library's version, then the effective-configuration text; deterministic (fixed number formatting, no timestamps or paths), one UTF-8 line; the host stores it when present as a non-empty string ≤ 1 KiB and `MetricJob::engine_of` returns it for the sidecar, otherwise `<id> <descriptor.version>`; unknown reply keys are ignored, so the key is additive and `"ovt_sidecar": 1` is unchanged (the version moves only when a party must act differently: a new required key, a new command, a changed shm header). Implemented by WI-4.304c. The reply is awaited for up to `handshake_timeout_s` (models load here); a timeout is `VQ-SIDE-0001` (#1351).

A `{"status":…,"message":…}` heartbeat line is accepted in any wait (handshake, configure, score, finish), logged at Debug, and never extends a deadline (#1351).

### 9.7.3 Frame delivery

* The host creates two POSIX shared-memory objects per sidecar (`shm_open`, names `/ovt-<pid>-<job>-ref-<slot>`, `/ovt-<pid>-<job>-dist-<slot>`, `slot ∈ {0,1}` double-buffering), each large enough for one frame in the configured geometry, with this header at offset 0:
  ```c
  struct ovt_ShmFrameHeader {   /* 64 bytes, little-endian */
    char magic[8];               /* "OVTSHM01" */
    uint32_t width, height, planes, sample_format /*0 uint,1 f32*/, bit_depth, domain;
    uint32_t plane_offset[3];    /* byte offsets from start of object */
    uint32_t plane_stride[3];    /* bytes */
    uint32_t frame_number;       /* same as the "frame" field of the score message */
    uint8_t  chroma_format;      /* ovt_ColorDescription codes (#1351); offset 60 */
    uint8_t  reserved[3];
  };
  ```
* Host → child: `{"cmd":"score","frame":123,"ref":"shm:///ovt-4242-7-ref-1","dist":"shm:///ovt-4242-7-dist-1","map":"shm:///ovt-4242-7-map-1","display_index":123}`; `"ref": null` for no-reference metrics; `"map": null` when `capabilities.map` is false. `"frame"` is the **reference** frame's `decode_index` and `"display_index"` its display index after temporal alignment (§9.3.3), i.e. the `FrameScore.frame` id the result records; `ovt_ShmFrameHeader.frame_number` equals `"frame"` in both the ref and the dist object; the child echoes `"frame"` in its reply, and a reply whose `frame` is not the outstanding one is `VQ-SIDE-0003` (#1351). The host MUST NOT overwrite a slot until the child's response for it has arrived.
* Child → host: `{"frame":123,"values":[7.81],"map":{"shm":"/ovt-4242-7-map-1","blocks_w":120,"blocks_h":68,"block_size":16} | null}` — the map object is created by the host at `configure` time when `capabilities.map` is true (size = max blocks at B = 16, float32) and filled by the child: both map slots `/ovt-<pid>-<job>-map-<slot>` are created at `configure`, the `score` command names the slot of its `ref`/`dist`, a map object has no header (`blocks_w × blocks_h` float32 values, row-major, allocated for `ceil(width/16) × ceil(height/16)`), and the reply's `map.shm` must name the object the command gave with `blocks_w × blocks_h` fitting the allocation, else `VQ-SIDE-0003` (`map object mismatch`) (#1351). Object names are at most 30 characters (7 pid and 10 job digits); the host refuses a name over 31 characters (`PSHMNAMLEN`) with `OVT_E_INVALID_ARG` before spawning.
* End: host `{"cmd":"finish"}` → child `{"values":[...sequence-level...]}` or `{"values":null}`; host `{"cmd":"quit"}` → child exits 0.

### 9.7.4 Timeouts, errors and kill rules

| Situation | Host action |
|---|---|
| No handshake within `handshake_timeout_s` | SIGTERM, wait 5 s, SIGKILL; metric fails `VQ-SIDE-0001` |
| No `configure` reply within `handshake_timeout_s` | as the handshake row, `VQ-SIDE-0001` (second message template, #1351) |
| Launch fails (`posix_spawnp`) | `VQ-SIDE-0004`, `status` 127, the `strerror` text of the spawn error in place of the stderr tail (#1351) |
| No response to `score` within `frame_timeout_s` | same; `VQ-SIDE-0002` (the job continues with the other metrics) |
| Child exits unexpectedly | `VQ-SIDE-0004` with the last 20 stderr lines in the diagnostic |
| `{"error":...}` for one frame | the frame's values are NaN, `VQ-SIDE-0005` Warning; the third **consecutive** error fails the metric with `VQ-SIDE-0006` (the job continues with the other metrics, #1351) |
| Job cancelled | `{"cmd":"quit"}`, wait 2 s, SIGTERM, 5 s, SIGKILL; unlink all shm objects |

The host always `shm_unlink`s its objects on exit, including abnormal exit (a scope guard plus a start-up sweep of stale `/ovt-<dead pid>-*` objects). While a host owns shared-memory objects it holds an exclusive `flock` on a ledger file `<pid>-<job>` in a private per-user directory (`$XDG_RUNTIME_DIR/ovt-shm/` on Linux, else `<tmp>/ovt-shm-<uid>/`; `confstr(_CS_DARWIN_USER_TEMP_DIR)/ovt-shm/` on macOS; mode 0700, owner-checked, entries created `O_EXCL|O_NOFOLLOW`), written before its first object. The start-up sweep removes only objects that a ledger entry names (`ref`/`dist`/`map` × slots 0/1) and whose lock it can take, then the entry; it does not scan `/dev/shm` for objects without an entry, because those can belong to a live host in another container, so such a leftover stays until reboot (#1350, coordinator amendment 2026-12-23; macOS cannot list shm objects, so the ledger is what makes the sweep work there).

### 9.7.5 Reference Python package layout

```
python/ovt_sidecar/                       (GPL-3.0-or-later, separate wheel "ovt-sidecar")
  ovt_sidecar/__init__.py                 protocol helpers: read_lines(), write(), open_shm_frame(), write_map(), FrameView (numpy); never spells mmap
  ovt_sidecar/_shm.py                     the only module that maps host shared-memory objects: _open(url, writable) over shm_open/fstat/mmap/close (FR-CNT-104 exemption, #1518)
  ovt_sidecar/base.py                     class SidecarMetric: descriptor() -> dict; configure(cfg) -> str | None  # engine text (#1514); score(ref: np.ndarray|None, dist) -> (values, map|None); finish()
  ovt_sidecar/cvvdp/__main__.py           ColorVideoVDP adapter: pip extra [cvvdp]; maps display_model → cvvdp display (#1514: photometry always from OVT's display model, `vvdp_display_photo_eotf(EOTF="linear")`, `Y_peak = peak_nits`, `contrast = peak / max(black_nits, 0.005)`; a named ColorVideoVDP display supplies only ambient light `E_ambient`/`k_refl` and viewing geometry: `pq_*` → `standard_hdr_pq`, `hlg_1000` → `standard_hdr_hlg`, `bt1886_100` → `standard_4k`, `custom` → chosen by its EOTF; the adapter option `display` changes only ambient light and geometry, never peak, black or EOTF; the report names the effective display with numbers in `MetricsResult.engine`, written by the adapter in its reply to `configure` (§9.7.2 step 3), e.g. `cvvdp 0.4.2 display=pq_1000 (peak 1000 cd/m², black 0.005 cd/m², contrast 200000:1, ambient+geometry from standard_hdr_pq)`, never just the ColorVideoVDP name; the UVQ precedent is §9.6.7 under NFR-018; the resolved `display_model` echoed in `MetricsResult.normalization` stays the numeric source of truth for peak, black and EOTF); per-frame value = that frame's JOD (channel and band pooling of one frame, no temporal pooling, `temporal_unit_frames = 1`), map = the frame's `raw` heat map (`1 − JOD/10`) averaged over 16 × 16 blocks; `finish` = the sequence JOD pooled as ColorVideoVDP pools a video (its frame loop one frame per `score`, as `predict_video_source` with one frame per block and `temp_padding = "replicate"`; a one-frame job is scored as an image)
  ovt_sidecar/hdrvdp3/__main__.py         HDR-VDP-3 adapter via oct2py (GPLv2 runtime dependency, optional extra [hdrvdp3]); Q score, P_det
  ovt_sidecar/vmaf_torch/__main__.py      optional, research cross-check only
  tests/test_protocol.py                  round-trip test with a fake host
share/ovt/sidecars/cvvdp.ovt-sidecar.json, hdrvdp3.ovt-sidecar.json
```
The adapters declare `domain = "linear_light"` and read absolute-luminance float32 RGB; ColorVideoVDP's own display model is set to "photometric input" so OVT's display model is the single source of truth.

---

## 9.8 Pooling and reporting

### 9.8.1 Pooled statistics

For each `values[k]` component over the paired frames (NaN excluded; count of excluded frames reported). **Null rule (#1542):** a NaN in `values` (for example a `pu21_*` channel that was not selected) is skipped by pooling and is written by every exporter as JSON `null` or an empty CSV cell, never as the text `nan`; the export WIs test this. The six fixed `MetricsResult.pooled_*` vectors below are **always** produced for every metric and component; any further method of the `ovt.fb.PoolingMethod` enum (chapter 06 §6.5: `Mean`, `HarmonicMean`, `GeometricMean`, `Min`, `Max`, `Median`, `Percentile`, `LogMean`, `MinkowskiP4`, `PerScene`) is produced on request (`--pool <method>[:percentile]`, GUI pooling combo) as a `PoolingResult` in `MetricsResult.pooling[]`; `LogMean` is the PSNR-appropriate `10·log10(mean 10^(x/10))`, `PerScene` carries `scene_index`:

| Field (§0.5.7) | Definition |
|---|---|
| `pooled_mean` | arithmetic mean |
| `pooled_harmonic` | `n / Σ (1 / (v_i + 1))  − 1` — libvmaf's harmonic mean definition (adds 1 to avoid division by zero, subtracts 1 after); verified against `vmaf_score_pooled(... HARMONIC_MEAN)` |
| `pooled_min` | minimum |
| `pooled_p1`, `pooled_p5` | 1st / 5th percentile, **linear interpolation between order statistics** (NumPy default `linear`, `h = (n−1)·p`) |
| `pooled_std` | population standard deviation (`/n`) |

For `higher_is_better = false` metrics (ΔE) the GUI labels p1/p5 as "1 %-worst" using the 99th/95th percentile; the stored fields keep their names and the exporter adds `p95`/`p99` as extra columns for such metrics.

### 9.8.2 Scene segmentation

Scenes are detected once per job on the **reference** (or the distorted stream for NR jobs) and stored in `MetricsResult`-adjacent `SceneTable {cuts:[display_index], scores:[double]}` (Chapter 6 schema addition). Detector = **FFmpeg `scdet`** (`libavfilter/vf_scdet.c`, FFmpeg ≥ 7.1), own implementation (`core/src/metrics/pool/scene_cut.cpp`) that MUST reproduce it exactly:
```
input: the planes P of the decoded frame at full resolution (no downscale), b = bit depth; P = {luma} for planar YUV and 4:0:0 (vf_scdet.c config_input(): is_yuv ⇒ nb_planes = 1), P = all planes for planar RGB (#850)
sad_t   = Σ_{p∈P} Σ |P_t,p − P_{t−1},p|                   (scdet get_scene_score(): s->sad() per plane, summed over nb_planes)
count   = Σ_{p∈P} W_p · H_p                               (sample count of the summed planes: W · H for YUV)
mafd_t  = sad_t · 100 / count / (1 << b)                  (scdet: (double)sad * 100.0 / count / (1ULL << bitdepth))
diff_t  = |mafd_t − mafd_{t−1}|
score_t = clip( min(mafd_t, diff_t), 0, 100 )
cut at t when score_t ≥ threshold                         (default threshold 10.0, as scdet's `threshold` default; option "scene.threshold")
frame 0 has no predecessor: no mafd is computed, mafd_{−1} := 0 for frame 1, score_0 = 0 (never a cut)
a frame whose dimensions differ from its predecessor gets score 0 and does not update mafd_{t−1} (scdet behaviour)
```
An all-planes SAD would give different `mafd` values on every stream with chroma (`netflix_src01_hrc00_576x324` frame 1: luma-only 3.98347 = FFmpeg's `lavfi.scd.mafd=3.983`, all planes 2.85135) and therefore different cuts; OVT MUST follow `vf_scdet.c`'s plane rule: luma only for YUV and 4:0:0, all planes for planar RGB (OVT: colour description with `MatrixCoefficients` 0) (D31, #850).
`scdet` is driven on the same decoded frames in the same pixel format (`-vf scdet=threshold=10` on the Y4M dump of the reference); the per-frame `lavfi.scd.score` and `lavfi.scd.mafd` metadata values are the oracle quantities.
Alternative source when VMAF ran: `"scene.source":"vmaf_motion"` uses `integer_motion2 ≥ threshold_motion` (default 15.0). Per-scene pooled rows (mean/min/harmonic per scene) are produced for every metric; the oracle for the detector is FFmpeg `scdet` with `threshold=10` on the Netflix test vectors and on 10 corpus clips: identical cut frame indices, and `|mafd − lavfi.scd.mafd| ≤ 1e-3` per frame (FFmpeg prints `%f`).

### 9.8.3 Frame-type grouping

When a `StreamIndex` exists for the distorted stream, each paired frame carries `FrameInfo.type` (`I/P/B/Key/Inter/IntraOnly/Switch`) and `temporal_id`; pooling produces one row per type (`group = "type:I"`) and per temporal layer (`group = "tid:2"`). `ovt metrics --group-by type,tid,scene` selects the groups in CSV/JSON (the JobSpec key `"group_by": ["type","tid","scene"]`, chapter 12 §12.3.13; #1621); the job computes the rows when it builds the report (`ovt_metrics_job_results`): `scene` rows always, `type`/`tid` rows only when the distorted input has a `StreamIndex`, otherwise those rows are omitted. Each row is a `MetricsReport.groups[]` entry (`PoolingGroup`, chapter 06 §6.5) with the same six pooled vectors as `MetricsResult.pooled_*`; a frame's scene is matched by its reference display index (`FrameScore.ref_frame`, #1394).

### 9.8.4 BD-rate and BD-PSNR

Data model (FlatBuffers, `ovt_metrics.fbs`, normative text in chapter 06 §6.5): `RdPoint { bitrate_kbps, quality, label, source_hash, metrics_result_index }` and `BdRateResult { metric_id, plane, pooling, anchor:[RdPoint], test:[RdPoint], interpolator:Interpolator, bd_rate_percent, bd_quality, overlap_low, overlap_high, overlap_fraction, log_base_bitrate, diagnostics, anchor_name, test_name, range_mode }`. An "RD curve" in this section is one `[RdPoint]` vector sorted by `bitrate_kbps` ascending (`BdRateResult.anchor` / `.test`); its name is `anchor_name` / `test_name`, its component is `plane` (255 = combined). In the algorithm below `R` = `bitrate_kbps`, `D` = `quality`, "BD-metric" = `bd_quality`, point counts = `anchor.length` / `test.length`, and warnings are `Diagnostic`s (`VQ-BD-0002` fewer points than the interpolator wants, `VQ-BD-0003` non-monotonic RD curve, `VQ-BD-0004` extrapolated range; registry §9.11.4) in `diagnostics`.
Algorithm (`core/src/metrics/bd/bjontegaard.cpp`), inputs anchor `A = {(R_i, D_i)}`, test `T`, with `R` in kbps and `D` the metric value (higher-is-better metrics; for lower-is-better metrics negate `D` first and record it):

1. Sort each set by `R`; require `n ≥ 4` for `cubic`, `n ≥ 2` for `pchip`/`akima` (Akima with fewer than five points uses the extrapolated end slopes (m₋₁ = 2m₀ − m₁ and so on, the FAU package's linear end-slope extension, with the 1e-9 relative cut-off) and adds `VQ-BD-0002`; n = 2 is the straight segment for all three interpolators; accepted `spec-question` #2030, FR-VQ-017 precedence). Reject non-monotonic `D` vs `R` with `OVT_E_INVALID_ARG` unless `"allow_non_monotonic": true` (then sort by `D` for the rate integral).
2. `lr_i = log10(R_i)` (base 10; the ratio is base-independent).
3. **BD-rate:** interpolate `lr = f(D)` for each set:
   * `cubic` — least-squares 3rd-order polynomial in `D` (VCEG-M33; exact interpolation for 4 points) evaluated analytically;
   * `pchip` — piecewise cubic Hermite with the derivative formula of the JCT-VC/JVET BD-rate Excel macro (reproduced by FAU-LMS `bjontegaard` `method='pchip'`), integrated piecewise analytically;
   * `akima` — Akima (1970) spline, integrated piecewise analytically.
   Overlap `[D_lo, D_hi] = [max(min D_A, min D_T), min(max D_A, max D_T)]`. If `D_hi ≤ D_lo` → error `VQ-BD-0001` ("no overlap"). `overlap_fraction = (D_hi − D_lo) / (max(max D_A, max D_T) − min(min D_A, min D_T))`; if `< overlap_min_fraction` (default 0.0 = off; AOM CTC uses the full overlap) add a warning.
   `avg_diff = ( ∫_{D_lo}^{D_hi} f_T(D) dD − ∫_{D_lo}^{D_hi} f_A(D) dD ) / (D_hi − D_lo)`; **`bd_rate_percent = (10^avg_diff − 1) · 100`**.
4. **BD-metric (BD-PSNR):** interpolate `D = g(lr)`, overlap in `lr`, `bd_metric = ( ∫ g_T − ∫ g_A ) / (lr_hi − lr_lo)`; if `lr_hi ≤ lr_lo`, `bd_quality` = NaN and `VQ-BD-0001` (Error) is added; the call does not fail when the BD-rate half is valid (#2030).
5. **Range policy** (`BdRateResult.range_mode`, CLI `--range overlap|anchor`, chapter 12 §12.2.10): `overlap` (default, integrate only over the overlap — JCT-VC/JVET and AOM behaviour) or `anchor` (integrate over the anchor's full range, extrapolating the test curve by the chosen interpolator's end pieces; **non-standard**, adds `VQ-BD-0004`).
6. Per-plane and per-metric: `ovt bdrate` runs the computation for every `(metric_id, component)` present in both result sets or selected with `--metric id[/component]`; JVET-weighted PSNR BD-rate uses the `jvet` component; the default report lists `psnr/y,u,v,jvet`, `ssim/y`, `ms_ssim`, `vmaf`, `vmaf_neg`, `psnr_hvs`, `ciede2000`, `apsnr_*` (the AOM CTC set); `uvq/mos` is computed only when named explicitly with `--metric uvq/mos` (research §4b caveat: UVQ is not a codec-comparison metric).

**Oracle:** FAU-LMS `bjontegaard` ≥ 1.2 (BSD-3), all three methods, on the test sets in `core/tests/metrics/golden/bd/*.json` (including the package's own example data and 12 four-point sets in the shape of AWCY runs, synthesised by `tests/oracles/run_bjontegaard.py` from a fixed seed until real AWCY exports are added, #2030): `|Δ bd_rate_percent| ≤ 1e-6` percentage points and `|Δ bd_metric| ≤ 1e-6`. The example of the package README is one of the golden cases, compared with the oracle's values (the README prints no results). Excel-sheet values are added as a case when someone supplies the sheet (#2030, amended point 2).

### 9.8.5 Convex hull and encoding ladder (optional)

`ovt bdrate --hull [--targets <kbps,…>]` (chapter 12 §12.2.10) and the GUI's RD panel accept several RD curves (`[RdPoint]` vectors, one per resolution) and compute the **upper convex hull** in the `(log10 rate, metric)` plane (Andrew's monotone chain over all points, keep the upper chain up to the point with the best metric (the lowest rate on a tie; for a lower-is-better metric "best" is the smallest value (the metric is negated first, as in §9.8.4)); points with more rate and a worse metric are not hull points, and collinear points on the chain are dropped, so only the ends of a straight run are hull points; accepted `spec-question` #2106); hull points carry their source curve name. Option `"hull.space": "log_rate"` (default) or `"linear_rate"` (libaom convexhull_framework behaviour). The **encoding ladder table** lists, for a user-supplied set of target bitrates, the hull point with the highest metric at `rate ≤ target` (resolution, label, rate, metric). Exported as CSV/JSON like any other table. Invalid input (#2106): a non-finite rate or metric, a rate ≤ 0 (no logarithm, so rejected in both spaces for one rule), or an empty input is `OVT_E_INVALID_ARG` with a message naming the curve and the point; a ladder target that is non-finite or ≤ 0 gets the same code.

---

## 9.9 Exports

### 9.9.1 CSV (RFC 4180, UTF-8 without BOM, `\r\n` line ends, `.` decimal separator, fields quoted only when they contain `,`, `"` or newlines)

`ovt_metrics_export_csv(report, base)` (the C API, used by the GUI and Python) writes the per-frame table to `<base>_frames.csv` and the pooled table to `<base>_summary.csv` next to it. `ovt metrics --format csv` writes the single-file table of chapter 12 §12.2.9 instead (`distorted,metric,model,display_index,plane,value`, every distorted in one file; accepted `spec-question` #2110).

`_frames.csv` header row (fixed, in this order):
```
decode_index,display_index,frame_type,temporal_id,pts_seconds,scene,metric,component,value,map_blob_id
```
One row per (frame, metric, component). Numbers: `%.6f` for values, `%.6f` for pts; NaN written as empty field; `map_blob_id` empty when no map.

`_summary.csv` header row:
```
group,metric,component,count,mean,harmonic_mean,min,p1,p5,std,apsnr_or_sequence_value
```
`group` ∈ `all`, `scene:<n>`, `type:<T>`, `tid:<n>`. The last column holds the sequence-level value from `finish` when the metric has one (APSNR for `psnr`, sequence XPSNR, UVQ sequence MOS), else empty.

Per-frame-type grouping and scene columns are populated only when the index/scene detection is available; otherwise `frame_type = Unknown`, `temporal_id = 0`, `scene = 0`. The exporter is a pure function of the report, so `frame_type`, `temporal_id` and `pts_seconds` come from `FrameScore.frame_type`, `FrameScore.temporal_id` and `FrameScore.pts_seconds` (#1621 addendum 5; WI-3.312c appends them to the schema and the job fills them from the distorted `StreamIndex` where it sets `ref_frame`; a source without an index leaves them at their defaults); an empty `pts_seconds` stands for NaN.

### 9.9.2 JSON

* `--format vmaf-json`: §9.5.8 (VMAF-family and libvmaf features only).
* `--format json` (alias `--json`, chapter 12 §12.1.2): OVT schema `core/schema/metrics_report.schema.json`; the document is the FlatBuffers → JSON reflection of `MetricsReport` (§9.9.3) wrapped with job metadata:
```json
{ "ovt_metrics": 1, "engine_versions": {"ovt":"0.3.0","libvmaf":"3.0.0","onnxruntime":"1.20.1","cvvdp":"0.4.2"},   /* free-form, additive: a sidecar that ran adds "<id>": "<its library version>" (#1514) */
  "spec": {<MetricsReport.spec_json re-parsed: the JobSpec exactly as given to ovt_metrics_job_create; omitted when the field is absent or empty>}, "normalization": {<results[0].normalization parsed: resolved NormalizationConfig incl. applied + alignment; omitted without results>},
  "results": [ { "descriptor": {...}, "frames": [ {"frame":{"decode_index":0,"display_index":0}, "values":[...], "map_blob_id":"", "map_block_size":0, "ref_frame":{"decode_index":0,"display_index":0}} ],
                 "pooled_mean":[...], "pooled_harmonic":[...], "pooled_min":[...], "pooled_p1":[...], "pooled_p5":[...], "pooled_std":[...],
                 "alignment_offset_frames":0, "alignment_confidence":1.0, "engine":"ovt-kernels 1.0",
                 "sequence":{"values":[...]},
                 "extra": {"uvq_labels": [...]} } ],
  "groups": [ {"key":"scene:0","result_index":0,"frame_count":120,"pooled_mean":[...], "pooled_harmonic":[...], "pooled_min":[...], "pooled_p1":[...], "pooled_p5":[...], "pooled_std":[...]} ],
  "scenes": {"cuts":[120, 311], "segments":[<results[0].scenes reflected>], "threshold":10.0, "source":"ovt_scdet"} }
```
**Wrapper rules** (accepted `spec-question` #1621, Fable reviewer): the exporter is a pure function of the report buffer (the §9.10 signature; Python callers), so everything the wrapper shows is in the `MetricsReport`: `spec` is `MetricsReport.spec_json` (the JobSpec text as given to `ovt_metrics_job_create`, set by the job in `ovt_metrics_job_results`/`ovt_metrics_finish`) re-parsed into an object, omitted when the field is absent or empty, never inserted by the CLI; `groups` sits at the top level, reflected from `MetricsReport.groups` (`key`, `result_index`, `frame_count`, the six pooled vectors; no `first`/`last`, no `results[].groups`); `engine_versions` has `"ovt"` from `MetricsReport.ovt_version` (the text after `"ovt "`) plus one key per distinct `MetricsResult.engine` string split at its first space (`"libvmaf 3.0.0"` → `"libvmaf":"3.0.0"`; a string without a space maps to `""`); `normalization` is the parsed `results[0].normalization` object, omitted when there are no results; `scenes` is `{"cuts": [first frame of every segment but the first], "segments": [results[0].scenes reflected]}` plus `"threshold"`/`"source"` when `spec_json` carries `scene.threshold`/`scene.source`, omitted when there are no scenes. Keys are emitted in schema order; numbers use the shortest round-trip representation (`std::to_chars`); NaN **and ±inf** print as `null` (JSON has no infinity and the schema types them as numbers; the CSV exporter keeps the `std::to_chars` text, so `inf` survives there). `results[].sequence` is the reflected `MetricsResult.sequence` (the `finish` score of §9.2.2 rule 3, without `frame`), omitted when the metric has none; each `frames[]` entry carries `ref_frame`, the reference picture of the pair, except in a NoReference job (#1394). `normalization` here is the export-level object of §9.2.4 (resolved config + `applied` + `alignment`); `results[].normalization` (inside each reflected `MetricsResult`) is the canonical sorted-key string of chapter 06. The `spec` object is the report's `spec_json` (chapter 06 §6.5, #1621) re-parsed; `groups` are the `MetricsReport.groups[]` rows at the top level of the document, not per result (the example's `results[].groups` is superseded).

### 9.9.3 FlatBuffers

`--format fb -o out.ovtm`: a `MetricsReport` root table (chapter 06 §6.5; scenes live in each `MetricsResult.scenes:[SceneSegment]`) `{ results:[MetricsResult]; bd_rates:[BdRateResult]; groups:[PoolingGroup]; reference_name; distorted_name; ovt_version; diagnostics; spec_json; schema_version:uint = 1; }` written size-prefixed with the file identifier **`"OVTR"`** (chapter 06 §6.5 assigns `"OVTR"` to `MetricsReport` and `"OVTM"` to a bare `MetricsResult` root; a `.ovtm` file always holds a `MetricsReport`, so its identifier is `OVTR`), optionally zstd-compressed (`.ovtm.zst`). This is the format the GUI caches and the Python module reads.

### 9.9.4 Map blob naming

In-memory id: `"<metric_id>/<component>/<pair_index:06>/<B|grid4>"` (`pair_index` = reference display index, or the distorted display index for a NoReference job, §9.4.7; the host rekeys the kernels' local ids, #1394). CAMBI heat maps (accepted `spec-question` #2111): components `heat0` to `heat4` (libvmaf writes five scales), `B = 2^s` because scale `s` is the picture decimated by `2^s`, so the key is `cambi/heat<s>/<pair_index:06>/<2^s>`; the §9.4.7 header has component 0, `value_kind` 1 (higher means more banding), `value_min` 0 and `value_max` = libvmaf's quantisation maximum (`max(contrast weight) · adjusted_window² / 4`), so the 16-bit files dequantise exactly; `FrameScore.map_blob_id` names `heat0` with `map_block_size` 1, and a frame whose map was not delivered has an empty `map_blob_id` and `map_block_size` 0. On disk: `<map_dir>/<metric_id>/<component>/f<pair_index:06>_b<B>.ovtmap` (§9.4.7 header). A job's `map_dir` defaults to `<cache_root>/metrics/<run_id>/maps/`, beside `metrics/<run_id>.fm.zst`. **`run_id`** (accepted `spec-question` #2144, Fable reviewer; the one name for what earlier text called `job_hash`) is defined in chapter 06 §6.7.1: SHA-256 over one canonical `{dist, engines, ref, spec}` document, 16 lowercase hex digits, where the two input files enter by their `source_hash` (so a moved file keeps its maps), `spec` is the JobSpec subset §6.7.1 lists and `engines` the engine strings of §9.4.1, so a score-changing engine change gives a new key (WI-4.312). `JobSpec.map_dir` set replaces that directory; when no cache root resolves (chapter 06 §6.7.1 rule) every map stays resident and no budget is enforced. Spilled maps stay after `ovt_metrics_job_release` (chapter 06 §6.6.3); eviction of `metrics/<run_id>/` directories is an open question for the cache WI (chapter 17 §17.2 Q18; accepted `spec-question` #2032).

---

## 9.10 GUI contract

What Chapter 11 (GUI) and Chapter 10 (rendering) MAY assume from this module, via the C API (`ovt/metrics.h`) and the FlatBuffers. The header declares exactly these functions (ABI rules of chapter 12 §12.3: `noexcept`, `ovt_status` return, caller frees every out-buffer with `ovt_buffer_free`); chapter 12 §12.3 lists them in the public C API index:

```c
/* core/include/ovt/metrics.h — metrics C API (WI-3.300 skeleton, WI-3.316 final) */
typedef struct ovt_MetricsJob ovt_MetricsJob;                /* opaque */
typedef struct ovt_MapView { uint32_t struct_size; /* D4 d: = sizeof(ovt_MapView) */ const struct ovt_MapBlobHeader* header; /* §9.4.7 layout, public */ const float* values; /* header->blocks_w * header->blocks_h values, row-major */ } ovt_MapView;
typedef struct ovt_PlanePair { uint32_t struct_size; /* D4 d, set by the library */ uint8_t planes; /* 3, or 1 only for 4:0:0 input in the code-value domain: every RGB-like float domain (LinearLight, PU21, ICtCp, ModelRGB) is three planes, also from 4:0:0 (#2065) */ uint8_t reserved[3]; ovt_PlaneView ref[3]; ovt_PlaneView dist[3]; } ovt_PlanePair;   /* WI-3.316b shape (#2032): ref[1..2]/dist[1..2] have NULL data when planes == 1 (4:0:0 input, code-value domain); per-plane layout is the domain's, as ovt_MetricPlanes documents it; everything lives in out_storage */
typedef void (*ovt_MetricsEventFn)(const char* event_json, void* user);   /* JobEvent as JSON, ≤ 10 Hz */

ovt_status ovt_metrics_list_descriptors(ovt_Buffer* out_descriptors_json);               /* JSON array of MetricDescriptor */
ovt_status ovt_metrics_job_create(const char* spec_json, ovt_MetricsEventFn on_event, void* user, ovt_MetricsJob** out_job);
ovt_status ovt_metrics_job_run(ovt_MetricsJob* job, ovt_Job* cancel);                     /* blocking; call from a worker thread */
ovt_status ovt_metrics_job_results(const ovt_MetricsJob* job, ovt_Buffer* out_report_fb); /* MetricsReport, size-prefixed "OVTR" */
ovt_status ovt_metrics_job_alignment(const ovt_MetricsJob* job, ovt_Buffer* out_alignment_json); /* valid after Aligning */
ovt_status ovt_metrics_job_set_alignment(ovt_MetricsJob* job, int offset_frames, int shift_x, int shift_y); /* in Created or after run() returned (Done, Failed, Cancelled): records the override and re-arms the job, the next run() uses temporal.mode = fixed from Probing; never while run() is in flight (rule 4); WI-4.309, #2141 */
ovt_status ovt_metrics_job_planes(ovt_MetricsJob* job, uint32_t display_index, uint32_t domain, ovt_PlanePair* out, ovt_Buffer* out_storage);
ovt_status ovt_metrics_map(const ovt_MetricsJob* job, const char* map_blob_id, ovt_MapView* out, ovt_Buffer* out_storage);
void       ovt_metrics_job_release(ovt_MetricsJob* job);
ovt_status ovt_metrics_export_csv(const void* report_fb, size_t report_size, const char* base_path);
ovt_status ovt_metrics_export_json(const void* report_fb, size_t report_size, int pretty, ovt_Buffer* out);
ovt_status ovt_metrics_export_vmaf_json(const void* report_fb, size_t report_size, ovt_Buffer* out); /* §9.5.8 layout; input and errors as the other exporters (OVT_E_CORRUPT API-0003 for size 0 or an unverifiable buffer); OVT_E_UNSUPPORTED when the report holds no libvmaf result; *out caller-owned, NUL-terminated (#2107) */
ovt_status ovt_metrics_export_fb(const void* report_fb, size_t report_size, int zstd_level, ovt_Buffer* out);
ovt_status ovt_metrics_bd(const char* curves_json, const char* options_json, ovt_Buffer* out_bd_results_fb);  /* [BdRateResult] + hull */
```


1. **Metric list** — `ovt_metrics_list_descriptors()` returns all `MetricDescriptor`s (built-in, plugin, sidecar) with `kind`, `domain`, `outputs`, `higher_is_better`, `range_*`, `license`; it never starts a sidecar: a sidecar that has not been handshaken in this installation is listed from the §9.7.1 descriptor cache or as the placeholder whose `outputs` is empty, and the GUI shows such an entry as a sidecar not yet run rather than hiding it (#1585); the GUI builds its checklist from this and never hard-codes metric names. NR metrics (`kind != FullReference`) disable the reference picker and the diff views.
2. **Job control** — `ovt_metrics_job_create(spec_json)`, `ovt_metrics_job_run(job, ovt_Job*)`, `ovt_metrics_job_results(job)`; progress via `JobEvent` (`state`, `frames_done/total`, `eta_seconds`) delivered on the job thread at ≤ 10 Hz; alignment result available after `Aligning` so the GUI can show offset/confidence before scoring finishes and offer the override: the GUI cancels through the `ovt_Job`, waits for `run()` to return `Cancelled`, calls `ovt_metrics_job_set_alignment` and runs the job again (#2141).
3. **Per-frame series** — `MetricsResult.frames[]` ordered by display index; `values[k]` named by `descriptor.outputs[k]`; the GUI plots any `k` and overlays `FrameInfo.size_bytes` from the index.
4. **Maps** — `ovt_metrics_map(job, map_blob_id, ovt_MapView*)` returns header (`ovt_MapBlobHeader`, §9.4.7 layout) + float32 pointer (`blocks_w * blocks_h` values, row-major); keyed by frame via `FrameScore.map_blob_id`; `value_min/max` give the colour-map range; `map_block_size` gives the grid. UVQ maps are 4×4 grids.
5. **A/B/diff** — the GUI obtains the *normalised* planes for the current frame pair through `ovt_metrics_job_planes(job, display_index, domain, &pair, &storage)` (WI-3.316b; re-runs the normaliser for one frame, ≤ 50 ms at 1080p), which fills an `ovt_PlanePair` with `planes` = 1 or 3 and one `ovt_PlaneView` per plane and side, so A/B and the difference view get every plane the kernels saw (#2032) so A/B and difference views show exactly what the metric saw, including scaling and colour conversion; the difference view is `|ref − dist|` amplified by a user gain, rendered by Chapter 10.
6. **Pooled tables** — `pooled_*` vectors plus `groups[]` (scenes, frame types, temporal ids); the GUI renders them without computing statistics itself.
7. **RD / BD** — `ovt_metrics_bd(curves_json, options_json)` returns `BdRateResult[]` and hull data.
8. **Caveats** — descriptors with non-empty `license` text or a `notes` key in their options schema (`xpsnr` patent note, `uvq` caveat §9.6.7) MUST be shown in an info tooltip.

---

## 9.11 Test oracles, corpora and performance tests

### 9.11.1 Corpora (entries of the single manifest `tests/corpora/manifest.json`, chapter 14 §14.3, fetched by `tools/fetch_corpora.py`, SHA-256 pinned)

| Corpus | Content | Used for |
|---|---|---|
| `netflix_src01_hrc00_576x324`, `netflix_src01_hrc01_576x324` (Netflix vmaf `python/test/resource/yuv/`) and the further `netflix` pairs of the pinned tree | 8-bit 4:2:0 576×324, 48 frames (wrapped to Y4M by the fetcher) | libvmaf parity, PSNR/SSIM oracles, pooling, scene detector |
| `ytugc_clip01` … `ytugc_clip20` (YouTube-UGC, https://media.withyoutube.com; `ytugc_clip01` and `ytugc_clip03` are `fast` (chapter 14 §14.3.2, issue #179); mixed 360p–1080p, landscape/portrait) | MP4 H.264 | UVQ parity |
| OVT synthetic `syn_metrics_*` (`syn_metrics_1080p_pair`, `syn_metrics_1080p_bitflip_f37`, `syn_metrics_10bit_8bit_pair`, `syn_metrics_444_420_pair`, `syn_metrics_fps_mismatch_pair`, `syn_metrics_scale_range_pair`, `syn_metrics_ladder_*`, `syn_metrics_pq_1080p_pair`), `syn_align_drop7`, `syn_scenes_5cuts` (chapter 14 §14.3.3 recipes 24, 25, 52–59); in-test frames from `tools/gen_metrics_synth.py` (gradient/noise/flat, 8/10-bit, 4:2:0/4:2:2/4:4:4, generated in memory by the unit tests, not corpus entries) | Y4M | kernel unit tests, HDR domain tests, alignment tests (frame drops, shifts, letterbox inserted programmatically) |
| AWCY sample RD data (`bd/*.json`) | numbers | BD-rate |
| HDR: `syn_metrics_pq_1080p_pair`, `syn_h265_main10_pq_hdr`, `syn_hlg_1080p` and the `patterns`-tagged ids (`syn_pat_pq_patches_1000`, …; chapter 14 §14.3.3 recipes 10, 38, 58, 73) | HEVC Main10 PQ/HLG | HDR domain, wPSNR, ΔE-ITP. Netflix "Sol Levante" is CC BY-NC-ND 4.0 (no derivatives, non-commercial) and therefore **not** used as a corpus. |

### 9.11.2 Oracle tools (`tests/oracles/`, built or installed in CI, never linked)

| Oracle | Source / version | Compared quantity | Tolerance |
|---|---|---|---|
| `vmaf` CLI | pinned libvmaf tree | all libvmaf features and models, pooled | bit-exact at `%.6f` |
| FFmpeg ≥ 7.1 `psnr`, `ssim`, `identity`, `siti`, `xpsnr`, `scdet` | distro/Homebrew FFmpeg, version logged | per-frame stats files / frame metadata | psnr 1e-4 dB on the printed value (FFmpeg prints `%0.2f`, so the comparison rounds OVT to 2 decimals first; identical frames: FFmpeg `inf` ↔ OVT `psnr_max`); identity exact; siti 1e-3; xpsnr 1e-3 dB; scdet exact cut list and mafd 1e-3; ssim documented-different (no test) |
| Daala tools `dump_psnrhvs`, `dump_ciede2000` | xiph/daala pinned | cross-check libvmaf `psnr_hvs`/`ciede` | 1e-3 (ports differ in rounding; failures are investigated not blocked) |
| x264 `pixel_ssim.c` kernel (vendored, GPL oracle executable) | pinned x264 tag | `ssim_x264` Y/U/V | 1e-6 |
| FAU-LMS `bjontegaard` | PyPI, exact version pinned in `tests/oracles/requirements.txt` (`pip index versions bjontegaard` at pin time; the version string in this chapter is not authoritative) | BD-rate/BD-metric, 3 methods | 1e-6 |
| google/uvq reference CLI | `UVQ_COMMIT`, CPU | MOS per clip, labels argmax | 0.01 MOS |
| `siti-tools` | PyPI pinned 0.6.0 (defaults `--l-max 300 --l-min 0.1` for the BT.1886 SDR EOTF, PQ used as is, PU21 `banding` are reproduced for the 2023 definition, #1378) | SI/TI 2023 | 1e-3 |
| gfxdisp/pu21 (Octave), VTM, HDRTools | pinned tags | PU21 metrics, wPSNR, PSNR-L100/DE100 | 1e-3 dB / 1e-4 |
| NumPy references (`*_ref.py`) | in-tree | ICtCp/ΔE-ITP, EOTFs, matrices, Gaussian window, PU21 curve | 1e-4 (float32 path) |

Golden numbers are regenerated by `tests/oracles/regen_golden.sh` and committed with the oracle version in the file name; a test failing after an oracle upgrade requires a reviewed golden update, never a tolerance change.

### 9.11.3 Performance tests (§0.7.4, reference machine M1 MacBook Air, release build, `tests/perf/` harness of chapter 14 §14.9)

Benchmarks live in `tests/perf/metrics/` and follow the `bench_*` naming and budget mechanism of chapter 14 §14.9.3. **Chapter 14 §14.9.3 and its machine form `tests/perf/budgets.json` are the single source of every input, thread count and threshold (D19); this chapter names the benchmarks only and repeats no numbers:** `bench_metrics_psnr_ssim_1080p`, `bench_metrics_psnr_1080p`, `bench_metrics_vmaf_1080p`, `bench_metrics_normalize_1080p_pq`, `bench_metrics_align`, `bench_metrics_maps`, `bench_metrics_uvq_chunk`, `bench_metrics_memory_4k` (all in `tests/perf/metrics/bench_metrics.cpp`, WI-3.317).

Budgets are enforced on the reference runners of chapter 14 §14.9.2 and only recorded elsewhere (chapter 14 §14.9.4 regression policy).

### 9.11.4 Diagnostic registry (`VQ-*`)

Every `VQ-*` code emitted by the metrics module is listed here and nowhere else (D2; format `VQ-<QUALIFIER>-<nnnn>`). Codes are carried in `Diagnostic` records (chapter 06 §6.4) attached to the `MetricsResult`, the `BdRateResult` or the job event stream, and are printed by `ovt metrics`/`ovt bdrate` on stderr.

| Code | Severity | Message template | When raised | Spec reference |
|---|---|---|---|---|
| `VQ-ALIGN-0001` | Warning | `alignment confidence {confidence:.3f} below {min_confidence}; using offset {offset}` | §9.3.1 step 6, `confidence < min_confidence` | §9.3.1; chapter 04 FR-VQ-003 |
| `VQ-ALIGN-0002` | Warning | `distorted stream is shifted by ({dx},{dy}) samples; crop adjusted`, and when the shift is off the chroma grid (`applied.spatial.chroma_siting_mismatch`) it appends `; chroma is compared at the nearest whole chroma sample, so chroma metric values are approximate (up to half a chroma sample off)` (#1375, Reviewer D) | §9.3.2 best spatial shift ≠ (0,0) | §9.3.2 |
| `VQ-ALIGN-0003` | Warning | `frame counts differ after alignment: ref {ref_frames}, dist {dist_frames}, offset {offset}; {skipped_ref}+{skipped_dist} frames skipped` | §9.3.3, `ref_frames ≠ dist_frames + offset` | §9.3.3 |
| `VQ-ALIGN-0004` | Warning | `distorted stream is offset by {offset} frames (dist frame i ↔ ref frame i + {offset})` | §9.3.1 applies `offset_frames ≠ 0` in `auto` mode (status `ok` or `low_confidence`), and once more for each `segments` entry whose offset differs from the previous one; not raised in `fixed` mode (`--align N`, the user chose the offset) or for `undetermined` (#1210) | §9.3.1; chapter 04 FR-VQ-003 |
| `VQ-ALIGN-0005` | Warning | `auto-applied crops differ in size: reference {rw}x{rh}, distorted {dw}x{dh}; the distorted picture is rescaled to the reference` | §9.3.2: `crop.auto_detect` and `crop.auto_apply` true, at least one detected rectangle applied, and the two scoring windows differ in width or height (`{rw}x{rh}`, `{dw}x{dh}` are the windows); once per job during Aligning, right after crop detection, by the metrics host (WI-3.321c, #1444) | §9.3.2 |
| `VQ-FPS-0001` | Error | `frame rates differ ({fps_ref} vs {fps_dist}) and frame_rate.policy = refuse` | §9.3.4 | §9.3.4 |
| `VQ-NORM-0001` | Warning | `{stream}: colour description unspecified; assuming primaries {p} transfer {t} matrix {m} range {r}` | §9.2.4 `colour.assume_unknown_as` applied | §9.2.4 |
| `VQ-NORM-0002` | Info | `scale kernel area requested for upscale; using bicubic` | §9.2.4 target resolution rules | §9.2.4 |
| `VQ-NORM-0003` | Error | `chroma formats differ ({ref_fmt} vs {dist_fmt}); set chroma_upsample.enabled = always to compare in 4:4:4` | §9.2.4 step 3 with `chroma_upsample.enabled = auto`/`never` and different subsampling | §9.2.4; chapter 04 FR-VQ-024 |
| `VQ-HDR-0001` | Error | `metric {id} needs a display model: stream transfer is unknown and no display_model preset is given` | §9.2.5 (c): the reference signals transfer 2 (unspecified), `display_model.preset = auto` without `peak_nits`, a `LinearLight`/`PU21`/`ICtCp` metric is requested, and the config does not set `colour.assume_unknown_as.transfer` explicitly (the schema default of 1 does not count, an explicit value does; #1314) | §9.2.5, WI-4.301 |
| `VQ-HDR-0002` | Warning | `measured {MaxCLL\|MaxFALL} {measured} cd/m² exceeds declared {declared} cd/m² by {pct:.1f} %` | `ovt hdr --measure --compare-declared` (chapter 12 §12.2.11) and the GUI HDR panel verdict row (chapter 11 §11.3.14): the CTA-861.3 sequence MaxCLL or MaxFALL measured from the decoded pictures exceeds the declared `ovt_ColorDescription.max_cll`/`max_fall` by more than 5 %; raised once per stream per quantity; never raised when no value is declared | CTA-861.3; chapter 10 §10.7.4 |
| `VQ-HDR-0003` | Warning | `display_model preset {preset} is a {preset_eotf} preset; stream transfer {t} is decoded with {stream_eotf}, the preset supplies peak/black/γ only` | a named `display_model` preset whose EOTF family differs from the reference's transfer (§9.2.5 Resolution); once per job (#1314) | §9.2.5 |
| `VQ-HDR-0004` | Error | `metric {id}: reference primaries {ref}, distorted primaries {dist}; PU21 needs both to be 1 (BT.709) or both 9 (BT.2020)` | `pu21_psnr`/`pu21_ssim` (§9.4.10): the reference or distorted primaries are not 1 or 9, or the two differ, so no PU21 luminance weighting exists; the metric returns `OVT_E_UNSUPPORTED`; once per metric instance (#1542 point 1, WI-4.301) | §9.4.10 |
| `VQ-HDR-0005` | Warning | `cambi: no eotf given; libvmaf's bt1886 is used on a {transfer} stream (set "eotf" or a named display_model preset)` | a `cambi` request whose effective options have no `eotf`, when the transfer the reference is decoded with (signalled, or `colour.assume_unknown_as` for an untagged stream) is PQ (16) or HLG (18); `{transfer}` is the H.273 name (`smpte2084` or `arib-std-b67`); once per job; reports only and changes neither the options, the `run_id` nor the scores (accepted `spec-question` #2145) | §9.5.3, WI-4.311 |
| `VQ-JOB-0001` | Error | `JobSpec field {path}: {reason}` | `parse_job_spec` validation failure (type, range, unknown key) | §9.2.3, WI-3.312 |
| `VQ-JOB-0002` | Error | `unknown metric id {id}; available: {ids}` | `MetricRequest.id` not in the registry | §9.2.3, WI-3.312 |
| `VQ-JOB-0003` | Error | `metric {id} is full-reference but no reference was given` | §9.2.3 Probing validation | §9.2.3 |
| `VQ-JOB-0004` | Warning | `sequence score of {id} dropped: the job ran {n} chunks and a plugin's sequence score cannot be combined` | §9.2.3 Parallelism, third-party plugin with several chunks (#1394) | §9.2.3, WI-3.321 |
| `VQ-PLUG-0001` | Warning | `metric plugin {path} rejected: {reason}` | `PluginRegistry` cannot load a `libovt_metric_*` (ABI version, missing symbol, descriptor invalid); a sidecar manifest that fails to parse or validate, repeats an `id` or shadows a built-in or plugin id, more than 64 sidecars (#1586), a sidecar descriptor with empty `outputs` or a use-time handshake failure (#1585), each with the manifest path as `{path}` | §9.2.2, §9.7.1, WI-3.300, WI-4.304c |
| `VQ-BD-0001` | Error | `RD curves do not overlap in {metric}/{component}` | §9.8.4 step 3, `D_hi ≤ D_lo` | §9.8.4 |
| `VQ-BD-0002` | Warning | `{curve}: {n} points; {interpolator} needs {needed}; using {fallback}` | §9.8.4 step 1 (Akima with < 5 points: `{fallback}` = `akima with extrapolated end slopes`, #2030; cubic with < 4 points is an error, `OVT_E_INVALID_ARG`) | §9.8.4 |
| `VQ-BD-0003` | Warning | `{curve}: quality is not monotonic in bitrate` | §9.8.4 step 1 with `allow_non_monotonic` | §9.8.4 |
| `VQ-BD-0004` | Warning | `range_mode = anchor: test curve extrapolated over [{lo},{hi}]` | §9.8.4 step 5 | §9.8.4 |
| `VQ-BD-0005` | Warning | `overlap fraction {f:.2f} below {min}` | §9.8.4 step 3 `overlap_min_fraction` | §9.8.4 |
| `VQ-UVQ-0001` | Error | `UVQ model files are not present; run 'ovt models fetch uvq' or pass --opt uvq.download=true` | §9.6.3 model missing and `download` is `false` (no consent; the GUI's confirm dialog sets it; #2132) | §9.6.3; chapter 12 §12.2.23 |
| `VQ-UVQ-0002` | Error | `UVQ model {file} failed SHA-256 verification` | §9.6.3 hash mismatch (`OVT_E_CORRUPT`) | §9.6.3 |
| `VQ-MODEL-0001` | Error | `model {model_id}: {download\|checksum} failed for {file}: {reason}` | `ovt models fetch\|verify` (chapter 12 §12.2.23) for any downloadable metric model when a download fails or a SHA-256 does not match the bundled `manifest.json` (`OVT_E_IO`, CLI exit 3); the load-time check of a UVQ file raises `VQ-UVQ-0002` instead (D20 rename of `MET-MODEL-0001`) | §9.6.3; chapter 12 §12.2.23 |
| `VQ-UVQ-0003` | Info | `UVQ caveat: {caveat_text}` | once per job that includes `uvq` | §9.6.7 |
| `VQ-UVQ-0004` | Error | `UVQ needs ONNX Runtime {version}: {reason}` | `create` of a `uvq` instance when ONNX Runtime cannot be used (accepted `spec-question` #2138): `{version}` is the pinned version OVT was built against; `{reason}` is `not found at {path}`, `could not be loaded: {loader message}` (the system loader's text, `dlerror()`, passed through as it is; it names only OVT's own install path) or `API version {n} not supported by {found_version}`; status `OVT_E_UNSUPPORTED`; reported once per job, not per chunk or frame, like any metric instance whose `create` fails, and the job's other metrics still run; nothing is added to exit codes or the CLI | §9.6.3 |
| `VQ-UVQ-0005` | Warning | `UVQ scored HDR input without tone mapping, as the reference does; UVQ was not trained on HDR and the score may not reflect perceived quality` | once per job when the distorted stream's transfer is PQ (16) or HLG (18); the job still runs (accepted `spec-question` #2149) | §9.6.4, §9.6.7 |
| `VQ-SIDE-0001` | Error | `sidecar {id}: no handshake within {timeout} s`; `sidecar {id}: no configure reply within {timeout} s` (two templates as `DEC-PLAY-0001`, #1351) | §9.7.4 | §9.7.2, §9.7.4 |
| `VQ-SIDE-0002` | Error | `sidecar {id}: no response for frame {frame} within {timeout} s` | §9.7.4 | §9.7.4 |
| `VQ-SIDE-0003` | Error | `sidecar {id}: protocol error: {detail}` | non-JSON stdout line, line > 1 MiB, unknown message | §9.7.1 |
| `VQ-SIDE-0004` | Error | `sidecar {id} exited with status {status}; last stderr: {tail}` | §9.7.4 unexpected exit | §9.7.4 |
| `VQ-SIDE-0005` | Warning | `sidecar {id}: frame {frame} scored NaN ({message})` | per-frame `{"error":…}` reply | §9.7.4 |
| `VQ-SIDE-0006` | Error | `sidecar {id}: {n} consecutive frame errors, metric abandoned (last: {message})` | §9.7.4 third consecutive `{"error":…}` (#1351) | §9.7.4 |
| `VQ-DIFF-0001` | Info | `first differing sample: frame {display_index}, plane {plane}, ({x},{y}): ref {a} dist {b}` | the `identity` metric finds the first mismatch (used by the GUI's first-mismatch finder, chapter 11 §11.3.13) | §9.4.6; chapter 04 FR-PLN-009 |

`VQ-HDR-0002` is the code chapters 11 and 12 use for the measured-vs-declared HDR verdict (D20, formerly `HDR-CLL-0001`).


---

## 9.12 Work items

All WIs below use the backbone template (§0.1.6). Phase-3 items are WI-3.300–WI-3.319 (3.320–3.349 reserved), phase-4 items WI-4.300–WI-4.310 (4.311–4.329 reserved). Unless stated, every WI produces Catch2 tests under `core/tests/metrics/` and is ≤ L. "Chapter 7 decoder" means the software playback decoder `ovt_decoder_*` from Chapter 7; "Chapter 6 schema" means `core/schema/ovt_metrics.fbs` as finalised by the Data Model chapter.

### WI-3.300 — Create the metrics schema, C API skeleton and plugin ABI header
**Goal:** land `ovt_metrics.fbs`, `metric_v1.h`, `metrics.h` and an empty `MetricJob` so every later WI compiles against fixed interfaces.
**Depends on:** WI-0.082 (`ovt_metrics.fbs`), WI-0.083 (generated headers), WI-1.512 (`jobs::Pool`).
**Produces:** `core/schema/ovt_metrics.fbs` (§0.5.7 tables + `RdPoint`, `BdRateResult`, `SceneSegment`, `MetricsReport` — names as in chapter 06 §6.5), `core/include/ovt/abi/metric_v1.h` (BSD-2-Clause, §9.2.2 verbatim + `ovt_MetricPlanes`, `ovt_FrameId`), `core/include/ovt/metrics.h`, `core/src/metrics/host/{metric_job.h,.cpp,plugin_registry.h,.cpp}`, `core/schema/normalization_config.schema.json`.
**Interface:** §9.2.2, §9.2.3, §9.2.4 schema.
**Steps:** 1. Write the `.fbs` and run `flatc --cpp --python --reflect-names`. 2. Write the ABI header; compile it as C11 and C++20 in a test. 3. Implement `PluginRegistry`: static registration of in-tree metrics + `dlopen` of `libovt_metric_*.{so,dylib}` from `OVT_PLUGIN_DIR` (chapter 13 §13.2.6, the same directories and `$OVT_PLUGIN_PATH` rule as decoder plugins, chapter 12 §12.3.11) and `$OVT_METRIC_PATH`, calling `ovt_metric_v1()`. 4. `MetricJob` state machine with events, no scoring yet. 5. JSON-Schema validator for `NormalizationConfig` (use `nlohmann/json-schema-validator`, MIT) with default expansion and deterministic key order.
**Acceptance tests:** 1. Given a `NormalizationConfig` of `{}`, When resolved, Then the output JSON equals `golden/norm_defaults.json` byte for byte. 2. Given `{"scale":{"kernel":"nearest"}}`, When parsed, Then `OVT_E_INVALID_ARG` with message naming `scale.kernel`. 3. Given a dummy plugin `libovt_metric_example`, When the registry loads, Then `ovt_metrics_list_descriptors()` contains id `example`.
**Size:** M.
**Notes / pitfalls:** `MetricsResult.normalization` uses chapter 06's canonical form (sorted keys, no whitespace — V-030); only the pretty export of §9.9.2 uses schema order. The ABI header must not include any C++ or FlatBuffers headers.

### WI-3.301 — Implement the normalisation pipeline (crop, bit depth, range, pairing) without zimg
**Goal:** produce `ovt_MetricPlanes` pairs in `CodeValue` for equal-geometry inputs.
**Depends on:** WI-3.300, WI-2.171 (playback decoder for frame access).
**Produces:** `core/src/metrics/normalize/{pipeline.h,.cpp,crop.cpp,bit_depth.cpp,bit_depth_hwy.cpp,frame_pairing.cpp}` (`bit_depth_hwy.cpp` holds the Highway kernels of step 2).
**Interface:** §9.2.4 steps 1, 4, 8; `AlignmentReport` fields `ref_frames,dist_frames,paired_frames,skipped_*`.
**Steps:** 1. Crop via pointer offsets honouring `FrameInfo.crop` and user rects; the luma rectangle is exact. For subsampled chroma, the chroma window starts at `floor(x0 / sub_x)`, `floor(y0 / sub_y)` (the chroma sample nearest the luma origin; ties to the lower index) and is `ceil(w / sub_x)` × `ceil(h / sub_y)` samples, so equal luma windows always give equal chroma planes (#1125 as amended by #1375, Reviewer D comment 7995152554: the former end `ceil((x0 + w) / sub)` gave crops at x0 = 0 and x0 = 1 of the same width different chroma widths; the new window matches zimg's `set_geometry` and never reads past the plane, and container crops, whose origins are chroma-aligned, are unchanged). 2. `promote_lower`/`fixed` bit-depth kernels (scalar + Highway). 3. Frame pairing by display index with `offset_frames`; `match_timestamps`, `refuse`, `resample_to_reference` policies. 4. Record `applied.{ref,dist}` descriptions.
**Acceptance tests:** 1. Given 8-bit and 10-bit synthetic frames with identical content, When promoted, Then every sample of the 8-bit frame ×4 equals the 10-bit sample. 2. Given a 29.97 fps dist and 30 fps ref, When `policy=match_timestamps`, Then exactly 1 of every 1000 reference frames is skipped and `skipped_ref_frames` says so. 3. Given the same pair and `policy=refuse`, When the job runs, Then `OVT_E_UNSUPPORTED` with code `VQ-FPS-0001`.
**Size:** M.
**Notes / pitfalls:** never pair by PTS except as the `match_timestamps` tie-breaker; frame rate from the median pts delta, not from the container's nominal rate. #1125: the 0.1 % rate threshold is inclusive (AT2's 29.97 vs 30 triggers it), the pairing tolerance is half the shorter frame duration (with `epsilon_seconds` only a lower bound), and odd chroma crop origins follow step 1.

### WI-3.302 — Integrate zimg for scaling, chroma upsampling, range and colour conversion
**Goal:** complete steps 2, 3, 5, 6 of the pipeline with zimg.
**Depends on:** WI-3.301; vcpkg `zimg`.
**Produces:** `core/src/metrics/normalize/zimg_convert.{h,cpp}`, `resample_area.cpp`.
**Interface:** §9.2.4 zimg usage.
**Steps:** 1. Map `ovt_ColorDescription` → `zimg_image_format`. 2. Graph cache keyed by (src fmt, dst fmt, params); one graph per stream at the output depth, step-4 shift before the graph when promoting, after it when `fixed` lowers the depth; chroma filter = `chroma_upsample.kernel` when the subsampling changes, else `scale.chroma_kernel` (#1216). 3. `area` box filter kernel for downscale. 4. Record kernel and dither in `applied.scale` / `applied.colour` (keys in §9.2.4); the per-stream `applied` objects describe the stream after the plan. 5. Unit test: 8-bit full-range dist against a 10-bit limited ref gives the zimg 10→10 conversion of the shifted input, and not every sample is a multiple of 4 (#1216).
**Acceptance tests:** 1. Given a 1280×720 BT.709 limited dist and 1920×1080 ref, When normalised with `bicubic`, Then output geometry equals the ref and `normalization.scale.kernel == "bicubic"`. 2. Given a full-range dist and limited ref of the same content, When normalised, Then PSNR_Y ≥ 50 dB (vs ≈ 10 dB lower without range conversion). 3. Given an exact 2:1 downscale with `area`, When normalised, Then each output sample equals the mean of its 2×2 block (exact for integer inputs ×4).
**Size:** M.
**Notes / pitfalls:** zimg wants `active_region` for sub-pixel crops; set `dither_type = NONE` when the destination is float; call `zimg_filter_graph_get_tmp_size` once per graph and align the buffer to 64 bytes. #1216 (Reviewer C, 2026-12-22) settled the depth order, one graph per stream, `chroma_upsample.enabled = auto` before WI-3.303 and the `applied` keys; AT1–AT3 (same depth) unchanged.

### WI-3.303 — Implement working-domain conversions (linear_light, pu21, ictcp) and display-model presets (part a, §16.2.6)
**Goal:** float kernels for §9.2.5 (a)–(f) with presets table. **Split** (§16.2.6, coordinator 2026-12-23): part a (this block) = the domain kernels (PQ, HLG, BT.1886, sRGB, PU21, ICtCp, matrices) and the display-model resolution of §9.2.5 (#1314), acceptance tests 1–5; WI-3.303b = `NormalizationPipeline` step 7 (the `domain` stage: 4:4:4 RGB under `chroma_upsample.enabled = auto`, zimg float R′G′B′ for matrices outside 0/1/9, §9.2.4) and the pipeline tests. WI-3.303 is Done only when a and b are.
**Depends on:** WI-3.302.
**Produces:** `core/src/metrics/normalize/{transfer.cpp,matrices.cpp,pu21.cpp,ictcp.cpp,display_model.cpp}`, `tests/oracles/domain_ref.py` (the step-7 wiring in `pipeline.cpp` is WI-3.303b).
**Interface:** §9.2.5, display-model presets table and Resolution paragraph (#1314), PU21 constants and peak (#1313).
**Steps:** 1. PQ EOTF/inverse, HLG inverse OETF + OOTF, BT.1886. 2. YCbCr→RGB (709/2020), primaries matrices. 3. PU21 `banding_glare`. 4. ICtCp. 5. Preset resolution (`auto`, overrides, `VQ-HDR-0003`). 6. Highway versions for PQ/PU21 (use `hwy::Exp`/`Log` from `contrib/math`). 7. (WI-3.303b) pipeline step 7.
**Acceptance tests:** 1. Given E' = 0.5081 (PQ), When the PQ EOTF is applied, Then L ∈ [100 − 0.1, 100 + 0.1] cd/m². 2. Given HLG E' = 0.75 and Lw = 1000, When the HLG inverse OETF + OOTF is applied, Then L_Y = 203 cd/m² within 1 %. 3. Given the PU21 anchor luminances of §9.2.5 (e), When encoded by `pu21.cpp`, Then every assert of §9.2.5 (e) holds. 4. Given 10 000 random linear RGB triples, When converted to ICtCp by OVT and by `domain_ref.py`, Then max |Δ| ≤ 1e-4. 5. Given a stream with transfer 16 and MDCV max 4000 nits, When the display model resolves with `preset = auto`, Then `preset == "pq_4000"`.
**Size:** M.
**Notes / pitfalls:** PQ `L/10000` normalisation; HLG OOTF applies `Ys^(γ−1)` to all three channels using *scene* luminance; clamp only in RGB-like domains.

### WI-3.303b — `NormalizationPipeline` step 7: the `domain` stage (part b of WI-3.303, §16.2.6)
**Goal:** Wire the part-a kernels into step 7 of the §9.2.4 pipeline: `code_value` → `linear_light`/`pu21`/`ictcp`/`model_rgb` per frame; 4:4:4 RGB is produced under `chroma_upsample.enabled = auto` when a domain needs it (the `auto` sentence of step 3 then stops saying "up-samples nothing"); matrices outside 0/1/9 go through zimg directly to float R′G′B′ with the signalled transfer and primaries, transfers outside OVT's set to transfer 1, `ictcp`/`pu21` ask for primaries 9 (§9.2.4, #1314); `MetricsResult.normalization` echoes the resolved display model.
**Depends on:** WI-3.303, WI-3.302.
**Produces:** the step-7 stage in `core/src/metrics/normalize/pipeline.cpp`, `core/tests/metrics/test_pipeline_domain.cpp`.
**Interface:** §9.2.4 steps 3 and 7, `NormalizationConfig.display_model`, `MetricsResult.normalization`; §9.2.5.
**Steps:** 1. Domain stage over the plan (one float plane set per stream). 2. 4:4:4 under `auto` when the domain needs RGB. 3. zimg float R′G′B′ path for matrices outside 0/1/9. 4. Resolved display model into `normalization`. 5. Tests.
**Acceptance tests:** 1. Given a 4:2:0 BT.709 pair and `linear_light`, When normalised with `chroma_upsample.enabled = auto`, Then both streams reach step 7 as 4:4:4 float RGB and the record `applied.chroma_upsample = {applied, ref_from, dist_from, to}` says so (#1389: the resolved `normalization.chroma_upsample` object is `additionalProperties: false`, and §9.2.4 puts what was actually done under `applied`; not a schema change). 2. Given a matrix-10 (constant-luminance BT.2020) reference and `pu21`, When normalised, Then zimg delivers float R′G′B′ with the signalled transfer and the PU21 planes match `domain_ref.py` within 1e-4. 3. Given `hlg_1000` with `peak_nits: 2000`, When the pipeline runs, Then `MetricsResult.normalization.display_model.hlg_system_gamma ≈ 1.326` (the pipeline's resolved model is tested here; the half that reaches `MetricsResult` through a job is WI-3.321 AT4, #1389).
**Size:** M.
**Notes / pitfalls:** the reference is converted in step 7 (§9.2.4 rule); keep the float planes per stream and never re-quantise.

### WI-3.303c — Implement the `model_rgb` working domain (§9.2.5 g) (part c of WI-3.303, §16.2.6, #1340)
**Goal:** the `model_rgb` domain of §9.2.5 (g) for SDR and HDR sources.
**Depends on:** WI-3.303b.
**Produces:** `core/src/metrics/normalize/{model_rgb.cpp,eetf.cpp}`, `tests/oracles/domain_ref.py` (`model_rgb` subcommand), a `render/tests` oracle case.
**Interface:** §9.2.5 (g); `OVT_METRIC_DOMAIN_MODEL_RGB` (exists).
**Steps:** 1. SDR passthrough and SDR gamut path. 2. BT.2390 EETF kernel. 3. HDR path: PQ/HLG → EETF → 709 → BT.1886 encode. 4. 8-bit rounding. 5. `convert_to_domain` stops returning `OVT_E_UNSUPPORTED` for `model_rgb`.
**Acceptance tests:** 1. Given a tagged BT.709 limited-range 8-bit 4:4:4 fixture, When converted to `model_rgb`, Then every sample is within ±1 of `ffmpeg -vf scale=in_color_matrix=bt709:in_range=tv:flags=accurate_rnd,format=rgb24` (FFmpeg pinned per chapter 13 §13.1). 2. Given 1000 PQ values and source peaks 1000 and 4000 cd/m², When the EETF maps them to 100 cd/m², Then max |Δ| ≤ 1e-4 in PQ units against `pl_tone_map_sample(&pl_tone_map_bt2390)` with `knee_offset = 0.5` and source and target black 0 (libplacebo's `ks = (1 + offset)·maxLum − offset` equals BT.2390's `KS = 1.5·maxLum − 0.5` only at offset 0.5, and its black-point adaptation is the identity only at minLum 0; #1340, Reviewer D). 3. Given 10 000 random 10-bit PQ and HLG Y′CbCr triples, When converted by OVT and by `domain_ref.py model_rgb`, Then the pre-rounding values agree within 1e-3 and the rounded codes are identical except at exact .5 ties. 4. Given SDR BT.709 R′G′B′, Then the path is the identity before rounding.
**Size:** M.
**Notes / pitfalls:** do not link `tp::placebo` into `ovt_core` (ADR-003). Clip after the gamut conversion, never before the EETF.

### WI-3.320 — Normalisation notes into `MetricsResult.diagnostics`, the CLI envelope and the Diagnostics panel
**Goal:** `NormalizationPipeline::notes()` (`VQ-NORM-0001` assumed colour description, `VQ-NORM-0002` area kernel on upscale; §9.11.4) is produced by the pipeline but no work item carries it anywhere: the metrics host copies each note once per run into `MetricsResult.diagnostics` (chapter 06 §6.5) with the registry severity and the stream it concerns, `ovt metrics`/`ovt compare` pass them through the envelope `diagnostics[]` (chapter 12 §12.1.4; a Warning does not change the exit code), and the GUI results model publishes them to `DiagnosticsModel` under the publisher `<file>/metrics` (chapter 11 §11.3.16, the WI-1.453b pattern) so the Diagnostics panel shows them. Proposed by the spec thread at the coordinator's request (2026-12-23); the owner may refine it through a `spec-question`.
**Depends on:** WI-3.303b, WI-3.312, WI-3.316, WI-3.450, WI-3.321.
**Produces:** the note → `Diagnostic` copy in the metrics host (`core/src/metrics/host/`), the envelope pass-through in `cli/src/cmd/metrics.cpp`, the publisher in `app/src/models/metrics_model.cpp`, tests.
**Interface:** §9.11.4 rows `VQ-NORM-0001`/`VQ-NORM-0002`; `MetricsResult.diagnostics`; chapter 12 §12.1.4 `diagnostics[]`; chapter 11 §11.3.16.
**Steps:** 1. Host copy, once per run per note. 2. CLI envelope. 3. GUI publisher. 4. Tests.
**Acceptance tests:** 1. Given a reference whose colour description is unspecified (transfer 2) and `colour.assume_unknown_as` at its defaults, When `ovt metrics -m psnr -f json` runs, Then the envelope `diagnostics[]` and `result.diagnostics` each carry one `VQ-NORM-0001` naming the reference, and the exit code is 0. 2. Given the same run in the GUI, When the job finishes, Then `DiagnosticsModel` shows the row under `<file>/metrics` and clears it when the file closes.
**Size:** S.
**Notes / pitfalls:** no metric math in `app/`; the GUI only forwards what `MetricsResult.diagnostics` holds.

### WI-3.321 — `MetricJob` run states: open, align, score, pool (part a, §16.2.6, #1389, PR #1431)
**Goal:** §9.2.3 Probing (stream open), Aligning, Scoring and Pooling. **Split (§16.2.6, implementer plan on #1389, PR #1431, coordinator 2026-12-24):** part a (this block, L) = steps 1, 2 for the fixed offset and the automatic temporal alignment of §9.3.1 (crop auto-detect, drift, per-GOP realign and the spatial search are refused with `OVT_E_UNSUPPORTED … (WI-3.321b)`, never ignored), 3, 4 without the map rekeying, 6 for the six fixed `pooled_*` statistics, 7, and of step 9 `frames_total`, `engine`, assumed-rate pairing and the `psnr_finish()` sentinel; pictures come from a decoder-backed `FrameSource` (`coded_frame_source.{h,cpp}`) scoring pairs in order on one thread; AT1, AT3, AT4. WI-3.321b (M) = the rest of Aligning (crop auto-detect, drift, per-GOP realign, §9.3.2 spatial search) plus the raw YUV / Y4M `FrameSource` routing of WI-3.322 and its diagnostics (step 8), and the scenes and groups of §9.8.2/§9.8.3. WI-3.321c (M) = chunking and overlap (step 5), the §9.4.7 map rekeying of step 4, the host-combined sequence scores and `VQ-JOB-0004` of step 9; AT2 and the cancel test re-run with several chunks. WI-3.321e (S) = per-job map and diagnostic sinks instead of the process-wide ones, `VQ-DIFF-0001` once per job, the libvmaf ids in the threads identity test (#1457). WI-3.321d (S) = the structured `MetricsResult.normalization_config` filled from the job's `NormalizationConfig` (the chapter 06 MUST that it and the `normalization` JSON describe the same configuration, V-030). WI-3.321 is Done when all five parts are Done. On main `MetricJob::run()` still fails every job that has metrics with `OVT_E_UNSUPPORTED`: the merged kernels, aligners and pooling are reachable only from tests, because no work item owned the loop after the plugin checks of Probing (Reviewer D on #1389).
**Depends on:** WI-2.171, WI-3.303b, WI-3.304, WI-3.305, WI-3.306, WI-3.311.
**Produces:** `core/src/metrics/host/metric_job.cpp`, `core/src/metrics/host/score_loop.{h,cpp}` and tests.
**Interface:** §9.2.3 states and Parallelism paragraph; §9.3.1, §9.3.2; §9.2.4 `NormalizationPipeline` (`applied()`, `echo_display_model()`); §9.8 pooling; `MetricsResult.normalization`. `MetricJob` is internal and `ovt/metrics.h` is unchanged.
**Steps:** 1. Open the decoders (`ovt_decoder_open`, `prefer_hw = 0`) and read the colour description, dimensions and frame count in Probing. 2. Call §9.3.1/§9.3.2 in Aligning, honouring the skip rule. 3. Build one `NormalizationPipeline` per chunk with `domains = MetricJob::domains()`. 4. Normalise each pair once per required domain, dispatch to the metrics of that domain, and rekey each returned `map_blob_id` and its `MapSink`/`MapStore` blob from the kernel's local `id`-based key to the §9.4.7 pair key (reference display index; distorted display index for NoReference). 5. Chunking and overlap per the §9.2.3 Parallelism paragraph, cancellation at least every 50 ms. 6. Call §9.8 pooling. 7. Fill `MetricsResult.normalization` with `applied()` and `echo_display_model()`. 8. Surface WI-3.322's `rate_assumed` (as `CNT-Y4M-0001` for a Y4M input, `CNT-RAW-0004` for a headerless raw input; the input kind is added to `FrameSourceInfo` here) and a nonzero `clamped_samples` (as `CNT-RAW-0003`, one warning per input per run) in `MetricsResult.diagnostics` (PR #1393 review). 9. Fill the `MetricsResult` fields of the §9.2.3 "Fields the job fills" paragraph (`frames_total` after range, pairing and `subsample`; `engine`; assumed-rate pairing), combine sequence scores across chunks per the Parallelism paragraph (`VQ-JOB-0004` for a dropped plugin score) and change `psnr_finish()` to leave `frame` absent (#1394).
**Acceptance tests:** 1. Given a corpus pair, When PSNR runs through `MetricJob`, Then the values equal the WI-3.306 kernel and oracle values. 2. Given `threads=1` and `threads=8`, When the same job runs, Then the per-frame vectors are identical. 3. Given a cancel during Scoring, When it is requested, Then the job ends Cancelled within 50 ms of a frame. 4. Given a `linear_light` metric, When its job finishes, Then `MetricsResult` echoes `display_model` and `applied.chroma_upsample` (closes the deferred half of WI-3.303b AT3).
**Size:** L.
**Notes / pitfalls:** if it goes over the §16.2 cap, split a/b along the steps (1, 3, 4 and 7 first; then 2, 5 and 6). WI-3.316, WI-3.320, WI-3.530, WI-3.310 and WI-3.591 depend on it; it is on the critical path for M3.1/M3.2. Reviewer D asked for M3.1; it is scheduled M3.2 because it depends on the pooling of WI-3.311 (M3.2) and §16.2.5 forbids a dependency on a later milestone (spec thread, pass 91). PR #1382 keeps its `SPEC-ASSUMPTION(#1389)` markers until this amendment merges. Raw YUV and Y4M pairs reach the loop through the `FrameSource` seam of WI-3.322; the real-pair test on the Netflix `.yuv` pair belongs here and runs once WI-3.322 has landed (whichever of the two lands second wires the seam). #1394 (Reviewer D): part a may go up on its interim behaviour behind `SPEC-ASSUMPTION(#1394)` markers on `MetricJob::sequence_scores()` (a side accessor that moves into `MetricsResult.sequence` when WI-3.323's schema field lands), on display-order scoring and on the `frames_total` definition, which part a adopts now; this item owns the `psnr_finish()` sentinel fix (it is the consumer). In-tree sequence scores are kept as `finish()` returns them until part c combines them across chunks.

### WI-3.321b — `MetricJob` part b: crop, drift, realign and spatial alignment; raw and Y4M inputs (part b of WI-3.321, §16.2.6, #1389)
**Goal:** The Aligning options part a (PR #1431) refuses: crop auto-detect and the §9.3.2 spatial search (WI-3.305), drift and per-GOP realign, honouring the skip rule; the raw YUV / Y4M `FrameSource` routing of WI-3.322 with its `CNT-Y4M-0001` / `CNT-RAW-0003` / `CNT-RAW-0004` diagnostics; scene segmentation (§9.8.2) and frame-type / temporal-layer groups (§9.8.3) in Pooling.
**Depends on:** WI-3.321, WI-3.305, WI-3.311, WI-3.322.
**Produces:** the alignment and raw paths of `core/src/metrics/host/metric_job.cpp` (`open_frame_source` raw branch) and tests (alignment options, raw-input diagnostics, scenes and groups through the job).
**Interface:** §9.3.2; §9.8.2, §9.8.3; "Fields the job fills" for the diagnostics; WI-3.322's `FrameSource` seam. `MetricJob` is internal and `ovt/metrics.h` is unchanged.
**Steps:** 1. Crop auto-detect, spatial search, drift and realign in Aligning. 2. Raw `FrameSource` routing and the WI-3.322 diagnostics (step 8 of part a's block). 3. Scenes in Pooling (`scenes[]`, §9.8.2); the `MetricsReport.groups` rows are populated by WI-3.312 part a from `group_by` (#1621), not here. 4. Tests.
**Acceptance tests:** 1. Given the WI-3.305 shifted pair, When the job runs with the spatial search on, Then `alignment` echoes the shift and the PSNR equals the kernel on the shifted crop. 2. Given a Y4M input with a zero `F` term and a raw input declared at a shallower depth than its samples, When the job runs, Then `MetricsResult.diagnostics` carries `CNT-Y4M-0001` and `CNT-RAW-0003` once per input. 3. Given a two-scene pair, When the job finishes, Then `scenes` and the per-type groups of §9.8.2/§9.8.3 are filled.
**Size:** M.
**Notes / pitfalls:** no public header, plugin ABI or schema change.

### WI-3.321c — `MetricJob` part c: chunking, sequence scores across chunks, map keys (part c of WI-3.321, §16.2.6, #1389, #1394)
**Goal:** Chunking and overlap per the §9.2.3 Parallelism paragraph on `jobs::Pool`, the §9.4.7 map rekeying, the host-combined in-tree sequence scores and `VQ-JOB-0004` for a dropped plugin score (the #1394 rulings).
**Depends on:** WI-3.321.
**Produces:** the chunk planner and pool wiring in `core/src/metrics/host/metric_job.cpp` and `score_loop.{h,cpp}`, the map rekeying, and tests (`threads` identity, several-chunk cancel, dropped plugin sequence score).
**Interface:** §9.2.3 Parallelism paragraph and "Fields the job fills"; §9.4.7; `VQ-JOB-0004`. `MetricJob` is internal and `ovt/metrics.h` is unchanged.
**Steps:** 1. `chunks = ceil(frames / 240)`, per-chunk decoder pair, normaliser and plugin instances, overlap by the declared `lookbehind`/`lookahead`, overlapped frames scored and discarded; cancellation at least every 50 ms. 2. Map rekeying to the §9.4.7 pair key. 3. Combine in-tree sequence scores across chunks in a fixed order; `VQ-JOB-0004` for a dropped plugin score. 4. `VQ-ALIGN-0005` once per job during Aligning when at least one detected crop was applied and the scoring windows differ in size (§9.3.2, §9.11.4, #1444), with its `diag_codes.inc` row and coverage-ledger entry. 5. Tests.
**Acceptance tests:** 1. (= WI-3.321 AT2) Given `threads=1` and `threads=8`, When the same job runs, Then the per-frame vectors and the combined sequence scores are identical. 2. Given the WI-3.321 AT3 cancel with several chunks running, When it is requested, Then the job ends Cancelled within 50 ms of a frame. 3. Given a test plugin that returns a sequence-level `FrameScore` and a job of more than one chunk, When it finishes, Then `VQ-JOB-0004` is emitted once and the score is absent. 4. Given the lb fixture of PR #1443 with `crop.auto_detect` and `crop.auto_apply` true, When the job finishes, Then `VQ-ALIGN-0005` is emitted exactly once naming 160x64 and 158x64, and the scores equal a run with the same two rectangles given as `crop.ref`/`crop.dist`, which emits nothing; same-size detected crops, and detection without `auto_apply`, emit nothing.
**Size:** M.
**Notes / pitfalls:** no public header, plugin ABI or schema change. `VQ-ALIGN-0005` carries `SPEC-ASSUMPTION(#1444)` until this pass merges; if part c is over its cap it moves to a follow-up with its row. The overlap arithmetic (`temporal_unit_frames` against `lookbehind`/`lookahead`), the option key names and the summation order are settled in prose only (§9.2.3, §9.5.2); state the reading taken in a `SPEC-ASSUMPTION(#1394)` comment so the next pass can pin it after this part's review. The process-wide `MapSink`/`DiagSink` and a `VQ-DIFF-0001` per chunk are accepted here behind `SPEC-ASSUMPTION(#385)` and fixed by WI-3.321e; `normalization_config` is WI-3.321d.

### WI-3.321e — `MetricJob` part e: per-job map and diagnostic sinks (part e of WI-3.321, §16.2.6, #1457)
**Goal:** Two `MetricJob`s scoring at once in one process (two `ovt_metrics_job_run` calls on two threads; the GUI's `JobsModel` can do this) must not mix their per-block maps or their diagnostics. On main the kernels write maps through one process-wide `std::atomic<MapSink*>` that `JobMaps` installs for the length of a job (#385), and the `DiagSink` is process-wide too; `VQ-DIFF-0001` can be found once per chunk (Reviewer D on PR #1454, #1457).
**Depends on:** WI-3.321c.
**Produces:** a `thread_local` sink slot set by each chunk worker in `core/src/metrics/host/chunked_scoring.cpp`, `map_sink()` and the `DiagSink` lookup reading that slot, `VQ-DIFF-0001` deduplicated to the first mismatch in display order once per job before the sink is wired, the libvmaf ids in the threads identity test, and tests.
**Interface:** §9.4.6 `VQ-DIFF-0001`; §9.4.7 map keys; §9.2.3 Parallelism paragraph. No public header, plugin ABI or schema change (`ovt/metrics.h` unchanged).
**Steps:** 1. Thread-local `MapSink` slot installed by each chunk worker; `map_sink()` reads it. 2. The same for the `DiagSink`. 3. `VQ-DIFF-0001` once per job: the earliest display index over all chunks. 4. Tests.
**Acceptance tests:** 1. Given two jobs with maps run on two threads at once, When both finish, Then each job's maps equal a run of that job on its own, blob for blob. 2. Given an `identity` job over several chunks with mismatches in more than one chunk, When it finishes, Then exactly one `VQ-DIFF-0001` names the first differing sample in display order. 3. Given the libvmaf ids (`vmaf`, `vmaf_neg`, lookbehind/lookahead 1/1) and `threads=1` and `threads=8`, When the same job runs (built only when the vmaf target exists), Then the per-frame vectors and sequence scores are identical.
**Size:** S.
**Notes / pitfalls:** no metric math changes; a nested job (one job run inside another on the same thread) keeps working because the slot is saved and restored around each chunk.

### WI-3.321d — `MetricJob` part d: the structured `normalization_config` (part d of WI-3.321, §16.2.6, #1389)
**Goal:** Fill `MetricsResult.normalization_config` (chapter 06 §6.5 `NormalizationConfig` table) from the job's resolved `NormalizationConfig`, so that it and the `normalization` JSON string describe the same configuration (the chapter 06 MUST; validator rule V-030 derives the JSON from the structured form with sorted keys and no whitespace).
**Depends on:** WI-3.321e.
**Produces:** the `normalization_config` builder in `core/src/metrics/host/metric_job.cpp` and its test.
**Interface:** §9.2.3 "Fields the job fills"; chapter 06 §6.5 `NormalizationConfig`; V-030.
**Steps:** 1. Schema PR (1/2, Fable review and the owner's approval at merge): trailing `Area = 5` in `ScaleFilter` and `Fixed = 4` in `BitDepthPolicy` in `core/schema/ovt_metrics.fbs`, the `AutoPsnrSearch` comment amended to "automatic content-similarity search (OVT: §9.3.3 luma-signature correlation; the name is historical)", the unknown-value reader rule next to the enums, the chapter 06 §6.5 mirror block, regenerated `docs/spec/schemas/MetricsResult.schema.json`, value checks in `core/tests/schema/test_metrics_schema.cpp` and an old→new read in the evolution test over the frozen `ovt_metrics_pre1394.fbs` (#1435). 2. (2/2) Build the table from the resolved config per the §9.2.4 mapping with the found offset written back (§9.3.1 step 6); if 2/2 lands before 1/2, leave the table unset for `area` applied and `fixed` at 8/10/12 behind `SPEC-ASSUMPTION(#1435)`. 3. Test the mapping against `MetricsResult.normalization` per V-030.
**Acceptance tests:** 1. Given a job with a non-default `NormalizationConfig` and an automatic temporal offset, When it finishes, Then `normalization_config` and `MetricsResult.normalization` describe the same configuration under the §9.2.4 mapping (V-030: `scale_filter` against `applied.scale.kernel`, `bit_depth_policy`/`bit_depth_out` against `bit_depth.*`, `alignment`/`alignment_offset_frames` against `temporal.*`, `frame_range_*`/`frame_step` against the range and `subsample`, `domain`). 2. Given an old reader and a buffer carrying `Area` or `Fixed`, When it reads, Then it treats the value as "other" and reads the setting from `normalization` without rejecting the buffer.
**Size:** S.
**Notes / pitfalls:** the schema half is a public-schema change (two additive enum values; Fable reviewer, owner approval, check-in item); until this part lands a stored `MetricsResult` has an empty `normalization_config`, which the parts before it must not describe as filled.

### WI-3.321g — `MetricJob` part g: fill `MetricsResult.sequence` and `FrameScore.ref_frame` (part g of WI-3.321, §16.2.6, #1394)
**Goal:** The consumer half of the #1394 ruling now that WI-3.323 (PR #1397, rc120) has added the schema fields: the job writes the sequence-level score a kernel returns from `finish` without `frame` into `MetricsResult.sequence` (absent when the metric has none) and the reference picture's id of every scored pair into `FrameScore.ref_frame` (absent for a NoReference job, where the distorted index is the key), so that every reader of the `MetricsReport` (WI-3.312 exporters, WI-3.316 `ovt_metrics_job_results()`, WI-3.530, WI-3.450) sees them without a side accessor.
**Depends on:** WI-3.321, WI-3.323.
**Produces:** the two fields written in `core/src/metrics/host/metric_job.cpp`; the interim `MetricJob::sequence_scores()` accessor of part a removed with its `SPEC-ASSUMPTION(#1394)` markers; map blob ids and `ovt_metrics_job_planes()` keyed on `ref_frame.display_index` per §9.4.7; tests in `core/tests/metrics/test_metric_job.cpp`.
**Interface:** §9.2.2 rules 2–3, §9.2.3 "Fields the job fills", §9.4.7 blob ids, §9.9.2; chapter 06 §6.5 `MetricsResult.sequence`, `FrameScore.ref_frame` (as merged in PR #1397). No schema, header or CLI change.
**Steps:** 1. `ref_frame` on every pair from the host's pair order. 2. `sequence` from the `finish` result without `frame`; the accessor removed. 3. Blob-id and planes keys on the reference display index. 4. Tests.
**Acceptance tests:** 1. Given the Netflix pair and `psnr`, When the job finishes, Then every `frames[]` entry carries `ref_frame` equal to the reference picture of its pair, in increasing `ref_frame.display_index`, and `MetricsResult.sequence` is the APSNR score with `frame` absent; Given a NoReference job, Then `ref_frame` is absent. 2. Given `resample_to_reference` duplicating a distorted frame, When the job finishes, Then the two pairs have distinct `ref_frame` ids and distinct map blob ids (§9.4.7) while `frame` repeats. 3. Given a kernel whose `finish` returns nothing, Then `sequence` is absent and the JSON export has no `sequence` key.
**Size:** S.
**Notes / pitfalls:** parts e and d (#1457, #1389) are independent of this part; the §9.4.7 blob-id key already says reference display index, so only the writer changes. Whichever of part c (chunking) and this part lands second combines the chunk sequence scores into the one `sequence` field.

### WI-3.322 — Raw YUV and Y4M picture source for metrics (#1389)
**Goal:** No work item delivers pictures from raw YUV or Y4M input to metrics: `Demuxer::open(…, "raw")` returns `OVT_E_UNSUPPORTED`, WI-1.228/WI-1.229 produce only the container side (`RawVideoFormat`, `SampleTable`, frame offsets, `ovt_container_open_format`), `ovt_stream_open` refuses both, yet §9.5.7 step 4, `metrics_norm_kernel_recorded` (§9.2.4) and the Netflix corpus rows all read `.yuv`/`.y4m`. This item adds the internal raw picture source, the `FrameSource` seam in the metrics host and the two `JobSpec` raw-format fields (Reviewer D on #1389, comment 7995985191).
**Depends on:** WI-1.228, WI-1.229, WI-3.301.
**Produces:** `core/src/container/raw_frames.{h,cpp}` (from an opened y4m or raw container, its `RawVideoFormat` and `SampleTable`, a planar `PictureView` per display index: reads `frame_bytes` at the sample offset skipping Y4M `FRAME` headers and the sidecar `header_bytes`; planar gray and YUV 4:0:0 to 4:4:4 at 8–16 bits LE; NV12, NV21, P010 and P016 split into planes; packed formats such as YUYV and RGB return `OVT_E_UNSUPPORTED` with a diagnostic; colour from Y4M `C`/`XCOLORRANGE` where present, otherwise the §E.3.1 inference recorded as `VQ-NORM-0001`; frame rate from `F` or the raw format's `num/den`, with `rate_assumed` set when `F` is absent or has a zero term and 25:1 is used; planar and gray samples at 9–15 bits clamped to `2^bd − 1` after the endian swap with the count carried as `clamped_samples`, so a P010 file declared `yuv420p10le` is reported rather than scored silently, `CNT-RAW-0003`; a raw format without `fps` sets `rate_assumed` too, `CNT-RAW-0004`); the `FrameSource` seam in `core/src/metrics/host/` so that Probing, Aligning and Scoring (WI-3.321) take either the coded path (`ovt_decoder_open`, `prefer_hw = 0`) or `raw_frames`; the optional `JobSpec` strings `ref_raw_format` and `dist_raw_format` (§8.6.6 grammar; with a raw file and neither field the §8.6.6 sidecar and heuristics apply) parsed in the existing `core/src/metrics/jobspec_json.cpp`; the corrected comment in `core/src/demux/demuxer.cpp`; `fuzz_raw_frames`.
**Interface:** §9.2.3 `JobSpec`; chapter 08 §8.6.6; §9.2.4 `PictureView`. No new `decode.h` function and `ovt/metrics.h` is unchanged (`spec_json` gets two optional keys): no public header, ABI, schema or CLI-grammar change, so no Fable review. A later item that wants raw frames through the public decode API (for example `ovt frames` or Picture-panel playback of `.yuv`) adds the public entry point on top of `raw_frames` and goes to Fable then.
**Steps:** 1. `raw_frames` reader. 2. `FrameSource` seam in the host. 3. `JobSpec` fields and parser. 4. `demuxer.cpp` comment. 5. Fuzz target and tests.
**Acceptance tests:** 1. Given a synthetic 64×36 `C420p10` Y4M written by the test from known plane bytes (`[fast]`; a rawvideo dump of a Y4M file is its frame payloads concatenated, so this tests the same thing as an FFmpeg `-f rawvideo` MD5 of the corpus `src_1080p_10bit.y4m`; Reviewer D on PR #1393), When read through `raw_frames`, Then every `PictureView` matches the bytes it was generated from, byte for byte. 2. Given `--raw-format 1280x720:nv12:30000/1001` and frame 3, When read, Then the Y, U and V planes match a deinterleave of the bytes at `3·1382400`. 3. Given a `yuyv422` raw file, When opened, Then `OVT_E_UNSUPPORTED` plus its diagnostic. 4. Given a `JobSpec` with `dist_raw_format`, When parsed, Then it parses, and a malformed one gives a `VQ-JOB-0001` field diagnostic. 5. Given `fuzz_raw_frames` on a truncated last frame, When it runs 60 s in CI, Then no finding. 6. The real-pair run of the Netflix `.yuv` pair through `MetricJob` is WI-3.321's test, not this item's.
**Size:** M.
**Notes / pitfalls:** can run in parallel with WI-3.321: the seam is one interface and whichever lands second wires it. WI-1.516b (headerless YUV for the CLI, FR-CLI-012) owns only the CLI wiring over `ovt_container_open_format(…, "raw", fmt, …)` and `raw_frames`, depends on this item and must not grow a second raw reader; the metrics CLI flags `--reference-raw`/`--distorted-raw` (§12.2.9) stay in WI-3.530 and map straight onto the new `JobSpec` fields. WI-3.312 is unchanged (its ATs use a synthetic `MetricsReport` and the `JobSpec` parser; this item adds the two keys to that parser).

### WI-3.323 — `MetricsResult.sequence`, `FrameScore.ref_frame` and display-order scoring in the plugin contract (#1394)
**Goal:** The public half of the #1394 ruling (Reviewer D): the sequence-level score needs a schema field, because every downstream reader (WI-3.316's `ovt_metrics_job_results()` `OVTR` buffer, WI-3.312's reflection-based JSON and `report_fb` CSV, WI-3.530 through them, WI-3.450 through the C API) reads the FlatBuffers `MetricsReport`, not the job; pairs need a reference id, because under `resample_to_reference` the distorted id repeats and cannot key maps or GUI navigation; and §9.2.2 rule 2 must say display order, as the host scores pairs.
**Depends on:** WI-3.300.
**Produces:** `core/schema/ovt_metrics.fbs`: `sequence:FrameScore` appended to `table MetricsResult` (absent when the metric has none) and `ref_frame:FrameId` appended to `table FrameScore` (the host fills it, plugins leave it unset; absent for a NoReference job, where the distorted index is the key); `docs/spec/schemas/MetricsResult.schema.json`; the `core/include/ovt/abi/metric_v1.h` rule 2 comment, "in increasing reference display index (the host's pair order); for a NoReference job, the distorted display index"; the chapter 06 §6.5 mirror block and the `frames_total` schema comment (pairs planned after range, pairing and `subsample`); §9.2.2 rule 2 and §9.9.2 text in this chapter.
**Interface:** `core/schema/ovt_metrics.fbs` (public schema), `core/include/ovt/abi/metric_v1.h` (plugin ABI): Fable reviewer. `frames[]` holds one entry per scored pair in increasing `ref_frame.display_index`; map blob ids and `ovt_metrics_job_planes()` key on the reference display index; `FrameScore.frame` stays the distorted picture's id for §9.8.3 frame-type grouping.
**Steps:** 1. Schema fields and `MetricsResult.schema.json`. 2. `metric_v1.h` rule 2 comment and the §9.2.2 text. 3. Chapter 06 mirror and comments. 4. Tests.
**Acceptance tests:** 1. Given an `OVTR` buffer written before this change, When verified and read, Then it verifies and both new fields read as absent (additive FlatBuffers change). 2. Given a `MetricsReport` with a sequence score and `ref_frame` on every pair, When exported through `ovt_metrics_export_json`, Then `"sequence"` and the pair ids appear as §9.9.2 shows and `MetricsResult.schema.json` validates it. 3. Given `tools/check_schema_in_spec.py` and `check_c_api.py --spec`, When run, Then the chapter 06 block and the header comment match.
**Size:** S.
**Notes / pitfalls:** no third-party plugin exists yet, so the rule 2 change is cheap, but it is ABI text and goes through Fable; under the freshness rule the schema change is a strict global (coordinator ruling 2026-12-17). It is a dependency of WI-3.312, WI-3.316, WI-3.530 and WI-3.450, not of WI-3.321 part a, whose interim `sequence_scores()` accessor moves into `MetricsResult.sequence` when this lands. The exporters of WI-3.312 take the CSV last column and the JSON `sequence` from `MetricsResult.sequence`; WI-3.316's `job_results`, `.ovtm` and `job_planes` key on `ref_frame`; WI-3.450 uses `ref_frame` for A/B navigation and `frame` for frame-type colouring.

### WI-3.304 — Implement temporal alignment
**Goal:** §9.3.1 steps 1–8.
**Depends on:** WI-3.301.
**Produces:** `core/src/metrics/align/temporal.{h,cpp}`, `signature.cpp`.
**Interface:** `AlignmentReport`; config `temporal.*`; CLI `--align auto|N|none` (chapter 12 §12.2.9; mapped by WI-3.530).
**Steps:** 1. 32×18 area signatures with mean removal. 2. NCC score over offsets. 3. Confidence and status. 4. Drift search. 5. Per-GOP re-alignment. 6. Write back `offset_frames`.
**Acceptance tests:** 1. Given `syn_align_drop7` and its reference (test `metrics_align_leading_drop`, §9.3.1; realises FR-VQ-003), When alignment runs with `--align auto`, Then `offset_frames == +7`. 2. Given a dist with 3 duplicated frames inserted at frame 40 and `realign_per_gop`, When alignment runs, Then `segments` contains the entry `(next_rap, previous − 3)` at the next RAP (dist frame `i` now corresponds to ref frame `i − 3`; #1210). 3. Given two flat grey streams, When alignment runs, Then `status == "undetermined"` and offset 0. 4. Given `--align 5`, When the job runs, Then `status == "fixed"` and `offset_frames == 5` without decoding probes. 5. Given `syn_align_drop7` with reference and distorted swapped, When alignment runs, Then `offset_frames == −7` (D9 sign convention; chapter 04 FR-VQ-003's fixture is `syn_align_drop7`, there is no `dist_delay3`).
**Size:** M.
**Notes / pitfalls:** NCC norms can be 0; skip those terms. The signature downscale must be the exact area filter, not zimg bicubic, so results are deterministic across platforms. #1210 (Reviewer D, 2026-12-22) settled the single-candidate confidence, the `segments` content and the per-GOP window (§9.3.1 steps 5 and 7). AT1 and AT5 stay pending until the `syn_align_drop7` fixture run of WI-3.592 AT2 (coordinator ruling, 2026-12-22; WI-3.592 AT2 also covers the swapped direction, Reviewer D on PR #1211), so WI-3.304 is code complete but not Done when PR #1211 merges; AT2–AT4 run on synthetic input.

### WI-3.305 — Implement spatial alignment and crop detection
**Goal:** §9.3.2.
**Depends on:** WI-3.304.
**Produces:** `core/src/metrics/align/spatial.cpp`, `crop_detect.cpp`.
**Interface:** config `spatial.*`, `crop.auto_detect`, `crop.auto_apply` (via `--normalize`).
**Steps:** 1. 25-candidate MSE shift search on 8 frames. 2. Apply shift via crop step. 3. Letterbox detection by row/column statistics. 4. Diagnostics `VQ-ALIGN-0002`.
**Acceptance tests:** 1. Given a dist shifted right by 1 sample, When spatial alignment runs, Then `shift_x == 1, shift_y == 0`. 2. Given a ref with 140-row black bars top and bottom, When crop detection runs, Then `ref_crop_detected == {0,140,W,H−280}`.
**Size:** S.
**Notes / pitfalls:** exclude a 2-sample border from the MSE; the dark threshold scales with bit depth. SSE and line statistics in exact integers; `select_best_pairs` (the 8 best-correlated pairs from the alignment scores) is provided here and the caller passes the §9.3.1 scores (#1341).

### WI-3.306 — Implement the PSNR kernel with combinations, APSNR and maps
**Goal:** §9.4.2 + §9.4.7 for PSNR.
**Depends on:** WI-3.300; vcpkg `highway`.
**Produces:** `core/src/metrics/kernels/{psnr_scalar.cpp,psnr_hwy.cpp,psnr_metric.cpp}`, `tests/oracles/run_ffmpeg_psnr.py` (the map store `core/src/metrics/host/map_store.{h,cpp}` is WI-3.316; this WI writes maps through the interim `MapSink` of §9.4.7, `core/src/metrics/kernels/map_sink.h`).
**Interface:** `ovt_metric_v1` for id `psnr`; `ovt_MapBlobHeader`.
**Steps:** 1. SSE per row band (uint64) scalar. 2. Highway version with `hwy::HWY_NAMESPACE::ReduceSum` on widened lanes. 3. Combinations + `psnr_max` rule. 4. APSNR in `finish`. 5. Block maps for B ∈ {8,16,32,64}. 6. Golden tests against libvmaf `psnr_y/cb/cr` (from the parity run) and FFmpeg stats.
**Acceptance tests:** 1. Given the Netflix pair, When `psnr` runs, Then `values[0..2]` equal libvmaf's `psnr_y/cb/cr` within 1e-6 dB on every frame. 2. Given identical inputs at 10-bit, When `psnr` runs, Then `values == 72.0` and the map is all 72.0. 3. Given 100 random frames, When the scalar and the Highway kernels run, Then their SSE values are bit-identical. 4. Given `syn_metrics_1080p_pair` on `m1-air-8gb`, When `bench_metrics_psnr_1080p` runs, Then it meets its chapter 14 §14.9.3 budget.
**Size:** M.
**Notes / pitfalls:** `ffmpeg_avg` is MSE-weighted, not a mean of dBs; FFmpeg prints `inf` for identical frames.

### WI-3.307 — Implement the Gaussian SSIM kernel
**Goal:** §9.4.3 with libvmaf-matching border policy.
**Depends on:** WI-3.306.
**Produces:** `core/src/metrics/kernels/{ssim_scalar.cpp,ssim_hwy.cpp,ssim_metric.cpp}`, `docs/metrics_differences.md`.
**Interface:** id `ssim`, options `planes`, `border`.
**Steps:** 1. Implement the two border policies of §9.4.3 (`"libvmaf"` = down-scale by `f` + valid convolution with libvmaf's window table; `"valid"` = full resolution) and document them in `docs/metrics_differences.md`. 2. Separable 11-tap float convolutions for the five moments (band-tiled). 3. Window formula + double reduction. 4. Map by block mean of window values. 5. Golden test vs `float_ssim`.
**Acceptance tests:** 1. Given the Netflix pair, When `ssim` runs, Then per-frame `ssim/y` equals libvmaf `float_ssim` within 1e-4. 2. Given an 8-bit pair and the same pair promoted to 10-bit (×4), When `ssim` runs on both with a constant offset of +1 (8-bit) / +4 (10-bit) on the distorted samples, Then the two SSIM values are equal within 1e-6 (C1/C2 scale with 1023²). 3. Given `syn_metrics_1080p_pair` on `m1-air-8gb`, When `bench_metrics_psnr_ssim_1080p` runs, Then it meets its chapter 14 §14.9.3 budget.
**Size:** M.
**Notes / pitfalls:** compute σ² as `E[x²] − μ²` in float32 only after the convolution of x² — do not square after filtering; clamp tiny negative variances to 0.

### WI-3.308 — Implement the x264 4×4 SSIM, identity and the kernel plugin registration
**Goal:** §9.4.4 and §9.4.6.
**Depends on:** WI-3.306.
**Produces:** `core/src/metrics/kernels/{ssim_x264.cpp,identity.cpp}`, `tests/oracles/x264_ssim/{pixel_ssim.c,main.c,CMakeLists.txt}` (vendored x264 kernel, GPL-2.0-or-later, oracle only), `tests/oracles/run_x264_ssim.py`.
**Interface:** ids `ssim_x264`, `identity`; `VQ-DIFF-0001`.
**Steps:** 1. 4×4 sums (Highway `SumsOf4`-style), 8×8 window combination stepping 4, integer constants, 2-sample offset, `(W'/4 − 1)·(H'/4 − 1)` window count. 2. `ssim_db`. 3. Identity fractions, `sha256_match` by sample comparison (no digest, §9.4.6) and first-mismatch position (`VQ-DIFF-0001` through the `DiagSink` hook) (#419). 4. Vendor the x264 kernel as the oracle executable; golden tests.
**Acceptance tests:** 1. Given the Netflix pair (8-bit) and the synthetic 10-bit pairs of `tests/oracles/run_x264_ssim.py synth` (oracle output recorded in `core/tests/metrics/golden/ssim_x264_synth.json`; the corpus has no 10-bit re-encode of `syn_metrics_10bit_8bit_pair`, #419), When `ssim_x264` runs, Then Y/U/V equal the x264 kernel oracle within 1e-6 at 8-bit and at 10-bit (float path, §9.4.4) and `ssim_db_y == 100` for an identical pair. 2. Given the x264 reconstruction of the Netflix reference (`x264 --qp 20 --ssim --bframes 0 --dump-yuv`; issue #306), When OVT compares source and reconstruction, Then OVT's `ssim_x264/y` mean equals the log's `SSIM Mean Y` within 1e-4. 3. Given ref == dist, When `identity` runs, Then `identity.all == 1.0` and `sha256_match == 1.0`; given `syn_metrics_1080p_bitflip_f37` against its reference, When `identity` runs, Then `all < 1.0`, `sha256_match == 0.0` and `VQ-DIFF-0001` names the sample recorded in `tests/corpora/compare_expected.json`.
**Size:** S.
**Notes / pitfalls:** the `+2+2*stride` offset and `(W−2)×(H−2)` size are part of the definition; `ssim_c2` uses `64·63`, not `64²`; libvpx `tiny_ssim` is a different kernel (no offset, `64²` constants) — do not use it as an oracle (D10).

### WI-3.309 — Build libvmaf via ExternalProject and expose the libvmaf host plugins
**Goal:** §9.5.1–9.5.5 for `vmaf`, `vmaf_neg`, `vmaf_4k`, `vmaf_b`, generated ids for further bundled models, and the feature ids.
**Depends on:** WI-3.300, WI-0.015 (`third_party/libvmaf.cmake`), WI-0.011 (Meson wrapper and Android cross files).
**Produces:** `core/src/metrics/vmaf/{vmaf_host.h,.cpp,vmaf_models.inc}`, `tools/gen_vmaf_ids.py` (the ExternalProject script and the Meson cross files are WI-0.015/WI-0.011 deliverables, see Overlap).
**Interface:** table §9.5.3; `VmafPicture` filling §9.5.4.
**Steps:** 1. Consume the static libvmaf install of WI-0.015 (verify the Meson option set of §9.5.1 from `meson introspect --buildoptions`). 2. Model id generation at build time. 3. Context per chunk, picture copy, index table. 4. Score and feature read-back into `FrameScore.values` with `outputs` names. 5. Bootstrapped collection path. 6. Lookbehind-1/lookahead-1 chunk overlap with both overlap scores discarded, last-frame score from `finish` (§9.5.2, §9.2.2 rule 3) and the chunking-identity test.
**Acceptance tests:** 1. Given the Netflix pair, When `vmaf` runs with `threads=1` and `threads=8`, Then the per-frame vectors are identical (`metrics_vmaf_chunking_identity`). 2. Given `vmaf_b` on the Netflix pair, When it runs, Then `values` has 4 entries and `ci_p95_lo ≤ bagging ≤ ci_p95_hi` for every frame. 3. Given an arm64 host, When the build runs, Then `vif_neon.c` appears in the Meson introspection (build fails otherwise). 4. Given `syn_metrics_1080p_pair` on `m1-air-8gb`, When `bench_metrics_vmaf_1080p` runs with 4 threads, Then it meets its chapter 14 §14.9.3 budget. 5. Given metric id `vif`, When the job runs, Then the host calls `vmaf_use_feature` with `vif` (libvmaf's integer VIF extractor, #460) and `values` holds the four `integer_vif_scale*` scores.
**Size:** L.
**Notes / pitfalls:** libvmaf frees the pictures you pass; indices must start at 0 per context; the `motion` feature of the first frame of a chunk is wrong without the overlap frame — discard overlap scores, never shift them. **Overlap:** this WI delivers only the libvmaf host plugins; WI-0.015 owns `third_party/libvmaf.cmake` and WI-0.011 the Meson cross files. See chapter 16 §16.3.

### WI-3.310 — Bit-exact parity test against the `vmaf` CLI and libvmaf-schema JSON export
**Goal:** §9.5.7 and §9.5.8. **Split (§16.2.6, #2107):** WI-3.310a = the exporter `ovt_metrics_export_vmaf_json` (declaration, implementation, unit tests), which depends on WI-3.312 and WI-3.321 only, so that WI-3.530 can consume it; this block keeps the parity acceptance tests and `make_10bit.py` and still depends on WI-3.530. WI-3.310 is Done only when both are.
**Depends on:** WI-3.309, WI-3.306, WI-3.307, WI-3.530 (`ovt metrics` CLI), WI-3.321.
**Produces:** `core/tests/metrics/vmaf_parity_test.cpp`, `tests/oracles/make_10bit.py` (the exporter `core/src/metrics/export/libvmaf_json.cpp` moved to WI-3.310a, #2107).
**Interface:** `ovt metrics --format vmaf-json` (chapter 12 §12.2.9) → `ovt_metrics_export_vmaf_json` (§9.10, WI-3.310a).
**Steps:** 1. Install the CLI from the ExternalProject. 2. Writer reproducing the libvmaf JSON layout. 3. Comparison harness with `%.6f` formatting. 4. Subsample and 10-bit variants.
**Acceptance tests:** 1. Given the Netflix pair, When CLI and OVT (`--format vmaf-json`) run per §9.5.7 steps 3–4, Then every common key is equal at `%.6f` for all 48 frames and pooled values. 2. Given the same pair and `--subsample 3` on both tools, When they run, Then every common key is equal at `%.6f`. 3. Given the 10-bit pair of §9.5.7, When both tools run, Then every common key is equal at `%.6f`.
**Size:** M.
**Notes / pitfalls:** the CLI counts `frameNum` from 0 across the whole sequence even with subsampling; `pooled_metrics` for subsampled runs include only scored frames. **Overlap:** this WI delivers only the parity acceptance tests above and `tests/oracles/make_10bit.py`; the exporter `core/src/metrics/export/libvmaf_json.cpp` (`ovt_metrics_export_vmaf_json`) is WI-3.310a (#2107) and the golden parity suite is WI-3.591. See chapter 16 §16.3.

### WI-3.310a — libvmaf-schema JSON exporter `ovt_metrics_export_vmaf_json` (part a of WI-3.310, §16.2.6, #2107)
**Goal:** Implement the §9.5.8 exporter and its contract (Fable reviewer's ruling on `spec-question` #2107) without depending on WI-3.530, which breaks the WI-3.310 ↔ WI-3.530 dependency cycle.
**Depends on:** WI-3.312, WI-3.321.
**Produces:** `core/src/metrics/export/libvmaf_json.cpp`; the `ovt_metrics_export_vmaf_json` declaration in `core/include/ovt/metrics.h` next to `ovt_metrics_export_json` (§9.10 signature, unchanged); the `core/ovt_core.map` and `core/ovt_core.exports` lines (additive); `core/tests/metrics/test_export_vmaf_json.cpp` (`[fast]`); one more case in the existing `fuzz_metrics_export` target of `core/tests/fuzz/CMakeLists.txt` (chapter 14 §14.1.2 item 3).
**Interface:** §9.5.8 (layout and exporter contract), §9.10 and chapter 12 §12.3.13 (signature).
**Steps:** 1. Declaration, map and exports lines. 2. Result selection (`engine` starts with `"libvmaf "`) and the `frames[]`/`pooled_metrics` writer with `%.6f` and `null`. 3. Error paths shared with the other exporters (`verify_report()`), `OVT_E_UNSUPPORTED` without a libvmaf result. 4. Unit tests and the fuzz case.
**Acceptance tests:** 1. Given a synthetic `MetricsReport` holding a `libvmaf` model result, a `libvmaf` feature result and an `ovt-kernels` result, When `ovt_metrics_export_vmaf_json` runs, Then only the first two appear, under their descriptor output names, numbers at `%.6f` and non-finite values as `null`. 2. Given a report scored with `--subsample 3`, When the exporter runs, Then `frames[].frameNum` is 0, 3, 6, … (the display indices) and `pooled_metrics` covers the scored frames only. 3. Given a report with no libvmaf result, When the exporter runs, Then `OVT_E_UNSUPPORTED`; and Given a damaged buffer, Then `OVT_E_CORRUPT` with `API-0003`. 4. Given the same report twice, When the exporter runs, Then the two outputs are byte-identical. 5. Given the extended `fuzz_metrics_export` target, When it runs for 60 s in the fuzz lane, Then there is no finding.
**Size:** S.
**Notes / pitfalls:** public header addition, so the PR is reviewed by the Fable reviewer; the PR carries `// SPEC-ASSUMPTION(#2107)` at the engine filter until this pass merges. WI-3.530 refuses `-f vmaf-json`/`--vmaf-json` without a libvmaf metric before anything runs (`CLI-0006`), so the exporter's `OVT_E_UNSUPPORTED` is not reached from the CLI.

### WI-3.311 — Implement pooling, scene detection and frame-type grouping
**Goal:** §9.8.1–9.8.3.
**Depends on:** WI-3.300, WI-3.306, WI-1.121 (`StreamIndex`).
**Produces:** `core/src/metrics/pool/{pooling.cpp,scene_cut.cpp,grouping.cpp}`, `tests/oracles/run_ffmpeg_scdet.py`.
**Interface:** `MetricsResult.pooled_*`, `pooling[]` (`PoolingResult`), `scenes[]` (`SceneSegment`), `groups[]` (export-level, chapter 06 §6.5).
**Steps:** 1. Mean/harmonic/min/p1/p5/std with NaN handling. 2. scdet-equivalent detector. 3. Groups by scene/type/tid. 4. Harmonic-mean parity with `vmaf_score_pooled`.
**Acceptance tests:** 1. Given the Netflix pair VMAF series, When pooled, Then `pooled_harmonic[0]` equals `vmaf_score_pooled(HARMONIC_MEAN)` within 1e-9. 2. Given `syn_scenes_5cuts` and 9 further corpus clips (4:2:0 8-bit and 10-bit), When scene detection runs, Then the cut list equals FFmpeg `scdet=threshold=10` exactly and every per-frame `mafd` is within 1e-3 of `lavfi.scd.mafd` (plane rule of §9.8.2, #850; under FFmpeg n7.1.1 `syn_scenes_5cuts` yields 7 cuts, the 5 designed ones plus frames 82 and 101 where the generated content itself crosses the threshold, and the golden records 7). 3. Given values `[1,2,3,4,5]`, When pooled, Then `p5 == 1.2` (linear interpolation).
**Size:** M.
**Notes / pitfalls:** libvmaf's harmonic mean adds 1 before inverting; population std, not sample std.

### WI-3.312 — Implement the metrics exporters and the `JobSpec` JSON parser (core side of `ovt metrics`)
**Goal:** The core-side pieces that `ovt metrics` (WI-3.530, chapter 12 §12.2.9) calls: CSV/JSON/FlatBuffers exporters per §9.9 and the `JobSpec` JSON parser.
**Overlap:** reduced per chapter 16 §16.3.8 — no `cli/src/cmd/metrics.cpp`, no grammar here; the command-line grammar, flags and exit codes are those of chapter 12 §12.2.9 and §12.1.3 (`-m/--metric`, `--format json|csv|fb|vmaf-json -o`, `--json` = alias of `--format json`, exit 8 for `--fail-below`, 9 for partial multi-input runs).
**Depends on:** WI-3.301, WI-3.302, WI-3.303, WI-3.304, WI-3.305, WI-3.306, WI-3.307, WI-3.308, WI-3.309, WI-3.311, WI-3.323.
**Produces:** `core/src/metrics/export/{csv.cpp,json.cpp,fb.cpp}`, `core/src/metrics/jobspec_json.cpp`, the three `ovt_metrics_export_*` declarations in `core/include/ovt/metrics.h` (#1621: no header of their own), `core/schema/metrics_report.schema.json`; tests `core/tests/metrics/test_metrics_export.cpp`. Split (§16.2.6): this item (part a) = the parser, `group_by`/`spec_json` in the job, CSV and FlatBuffers exporters; **WI-3.312b** = the JSON exporter, `metrics_report.schema.json` and acceptance test 2; **WI-3.312c** = the `FrameScore.frame_type`/`temporal_id`/`pts_seconds` fields of #1621 addendum 5 and the CSV columns they feed (before it, those three columns held the "not available" values of §9.9.1 and acceptance test 1 did not assert them).
**Interface:** `ovt_metrics_export_csv(report, size, base_path)` (writes `<base>_frames.csv` and `<base>_summary.csv`, §9.9.1), `ovt_metrics_export_json(report, size, pretty, out)` (§9.9.2), `ovt_metrics_export_fb(report, size, zstd_level, out)` (§9.9.3, size-prefixed `"OVTR"`) — signatures in §9.10; `ovt::metrics::parse_job_spec(std::string_view json, std::vector<JobSpecDiagnostic>&, std::span<const std::string> available_ids)` (#1621: the diagnostics vector carries `VQ-JOB-0001`/`VQ-JOB-0002`) accepting the `NormalizationConfig`/`--opt` JSON objects of chapter 12 §12.2.9 and the `group_by` array. Consumed by WI-3.530 (`cli/src/cmd/metrics.cpp`), which maps the chapter 12 flags onto `JobSpec`.
**Steps:** 1. `JobSpec` JSON parser with per-field validation diagnostics (`VQ-JOB-0001…`). 2. CSV exporter (§9.9.1 header, RFC 4180 quoting, `groups[]` rows from `--group-by`). 3. JSON exporter (§9.9.2 schema, reflection-based via WI-0.088). 4. FlatBuffers exporter; the job populates `MetricsReport.groups` and `spec_json` when it builds the report (#1621). 5. Atomic writes (temp file + rename) and tests.
**Acceptance tests:** 1. Given a `MetricsReport` with two metrics and 10 frames, When `ovt_metrics_export_csv(.., "out")` runs, Then `out_frames.csv` has the exact header of §9.9.1 and `python -c "import csv"` parses it with 10 columns per row. 2. Given the same report, When exported to JSON, Then the JSON validates against `core/schema/metrics_report.schema.json`; every `results[]` entry, with each `null` read as the string `"nan"`, also validates against the generated `docs/spec/schemas/MetricsResult.schema.json` (#1726: the only `null`s in a reflected entry are the §9.9.2 non-finite numbers, so the mapping may replace every `null`; a shape check, not a value check) (§9.9.2). 3. Given `{"metrics":["nosuch"]}`, When parsed, Then a `VQ-JOB-0002` diagnostic names the available ids and `ovt metrics -m nosuch` (WI-3.530) exits 2. 4. Given an export interrupted by `SIGKILL` during write, When the output directory is listed, Then no partially written `out_frames.csv` exists (only the temp file).
**Size:** M.
**Notes / pitfalls:** write exports atomically (temp file + rename); `--opt uvq.fps=2` is JSON-parsed (`2`), strings need quotes. One job scores one distorted stream; more than one `distorted` entry is `OVT_E_UNSUPPORTED` and WI-3.530 loops (#1621). See chapter 16 §16.3.8 for the WI-3.310 ↔ WI-3.312 cycle removal.

### WI-3.312b — Implement the metrics exporters and the `JobSpec` JSON parser: JSON exporter, `metrics_report.schema.json`, acceptance test 2 (follow-up to WI-3.312, §16.2.6)
**Goal:** The part of WI-3.312 its part a left out: `ovt_metrics_export_json` (§9.9.2 wrapper over the reflection-based JSON of WI-0.088, `#1621` 3b: `spec` from `MetricsReport.spec_json`, `engine_versions`, `normalization`, top-level `groups`, `scenes`; NaN and the infinities as `null`) and the hand-written `core/schema/metrics_report.schema.json` it validates against, which types every float that can be non-finite (`values[]`, the six `pooled_*` vectors, `pts_seconds`, `score`, group and scene vectors) as `["number", "null"]` so the primary validation runs on the document as written (#1726).
**Depends on:** WI-3.312 (part a).
**Produces:** `core/src/metrics/export/json.cpp`, `core/schema/metrics_report.schema.json`, the `ovt_metrics_export_json` declaration in `core/include/ovt/metrics.h`; JSON cases in `core/tests/metrics/test_metrics_export.cpp`.
**Interface:** `ovt_metrics_export_json(report, size, pretty, out)` (§9.9.2, signature in §9.10); the `VerifiedReport` of part a's `core/src/metrics/export/export.h`.
**Steps:** 1. Wrapper over `ovt::model::to_json` (WI-3.312 step 3). 2. The schema file. 3. Fuzz target extension (part a's `fuzz_metrics_export`). 4. §9.9.2 key-by-key rules in the spec.
**Acceptance tests:** acceptance test 2 of WI-3.312 (the JSON validates against `core/schema/metrics_report.schema.json`; every `results[]` entry, with each `null` read as the string `"nan"`, also validates against the generated `docs/spec/schemas/MetricsResult.schema.json` (#1726: the only `null`s in a reflected entry are the §9.9.2 non-finite numbers, so the mapping may replace every `null`; a shape check, not a value check)).
**Size:** S.
**Notes / pitfalls:** a size-prefixed report must be re-packed, not sliced, before `to_json` (8-byte scalars are aligned to the buffer end); replace the bare `nan`/`inf` tokens of the non-strict reflection text outside string literals, so a string field that spells "nan" stays a string.

### WI-3.312c — Implement the metrics exporters and the `JobSpec` JSON parser: `FrameScore.frame_type`, `temporal_id`, `pts_seconds` (follow-up to WI-3.312, §16.2.6, #1621 addendum 5)
**Goal:** The §9.9.1 columns `frame_type`, `temporal_id` and `pts_seconds` carry real values: append `frame_type:FrameType; temporal_id:ubyte; pts_seconds:double = nan;` to `table FrameScore` (chapter 06 §6.5, additive), the job sets them from the distorted `StreamIndex` where it sets `ref_frame` (§9.2.2 rule 4; plugins never fill them; a raw, Y4M or push source leaves the defaults), the CSV exporter writes them (`Unknown`/`0`/empty when absent or NaN) and the JSON export reflects them.
**Depends on:** WI-3.312 (part a).
**Produces:** the three fields in `core/schema/ovt_metrics.fbs` and the regenerated `docs/spec/schemas/*.json`; `core/src/metrics/host/score_loop.cpp` and `core/src/metrics/export/csv.cpp` changes; CSV cases in `core/tests/metrics/test_metrics_export.cpp`.
**Interface:** `FrameScore` (§9.2.2, chapter 06 §6.5); `_frames.csv` columns 3–5 of §9.9.1. Lands before WI-3.530 emits CSV.
**Steps:** 1. Schema fields and the chapter 06 mirror. 2. The job fills them from the distorted `FrameInfo` (type, temporal id, pts). 3. CSV columns and tests. 4. Drop the `SPEC-ASSUMPTION(#1621)` note in `csv.cpp`.
**Acceptance tests:** 1. Given the coded H.264 reference/distorted pair of WI-3.312's tests (the `core/tests/data/metrics_job/` MP4 pair, not a corpus item), When exported to CSV, Then every `_frames.csv` row carries the distorted picture's type (`I`/`P`/`B`), its temporal id and its pts in seconds, matching the `StreamIndex`. 2. Given a raw pair, When exported, Then the three columns read `Unknown`, `0` and empty.
**Size:** S.
**Notes / pitfalls:** NaN is the "absent" pts and prints as an empty CSV field and as `null` in JSON (WI-3.312b rule); frame indices in the row stay the distorted picture's.

### WI-3.313 — Implement BD-rate / BD-metric with three interpolators and `ovt bdrate`
**Goal:** §9.8.4 and the CLI hook.
**Depends on:** WI-3.312.
**Produces:** `core/src/metrics/bd/{bjontegaard.{h,cpp},pchip.cpp,akima.cpp,cubic.cpp}`, `tests/oracles/run_bjontegaard.py` (`cli/src/cmd/bdrate.cpp` is WI-3.531, see Overlap).
**Interface:** `RdPoint`, `BdRateResult` (chapter 06 §6.5); the C++ entry points `compute_bd`, `compute_bd_json` (the JSON shape of chapter 12 §12.3.13), `bitrate_kbps` and `pooled_quality` in `core/src/metrics/bd/` (algorithm §9.8.4; the public `ovt_metrics_bd(curves_json, options_json, out)` of §9.10 is declared and exported by WI-3.531, #2030); the CLI grammar is chapter 12 §12.2.10 (`ovt bdrate --anchor … --test … [--metric id[/component]] [--interpolator pchip|cubic|akima] [--range overlap|anchor] [--rd "kbps:score,…"] [--pool mean|harmonic] [--min-points N] --format json|csv -o F`).
**Steps:** 1. Cubic LS fit + analytic integral. 2. PCHIP with the Excel-macro derivative rule (port from FAU `bjontegaard/bd_rate.py` semantics, re-implemented in C++). 3. Akima. 4. Range policies and `VQ-BD-*` diagnostics. 5. Library entry point reading OVT JSON/`.ovtm` results, extracting `rate_kbps` from the container (`size_bytes·8/duration`) and pooled means (the CLI wrapper is WI-3.531).
**Acceptance tests:** 1. Given `golden/bd/*.json`, When each method runs, Then `|Δ| ≤ 1e-6` vs the FAU package for BD-rate and BD-metric. 2. Given non-overlapping curves, When BD-rate runs, Then `VQ-BD-0001`. 3. Given 3 points with `cubic`, When BD-rate runs, Then `OVT_E_INVALID_ARG` with `VQ-BD-0002`; given exactly 4 points with `cubic`, When BD-rate runs, Then the fit interpolates all four points exactly (the FAU-LMS package's cubic mode requires exactly 4 points per curve; the oracle run uses 4-point sets for `cubic`).
**Size:** M.
**Notes / pitfalls:** integrate in `log10(rate)`; the PCHIP end-point derivative formula is the thing that breaks parity — copy it exactly; sort by rate first. **Overlap:** this WI delivers the BD-rate maths (`core/src/metrics/bd/`) and `tests/oracles/run_bjontegaard.py`; WI-3.531 owns `cli/src/cmd/bdrate.cpp` and `ovt_bdrate`. See chapter 16 §16.3.

### WI-3.314 — UVQ model export tool and preprocessing document
**Goal:** §9.6.2 deliverables.
**Depends on:** none (Python only).
**Produces:** `tools/uvq_export/{export_uvq.py,check_doc.py,weights.sha256,requirements.txt,report.json}`, `docs/dev/uvq_preprocessing.md`, `core/share/models/uvq/manifest.json`, `core/share/models/uvq/labels_yt8m.txt` (installed to `<prefix>/share/ovt/models/uvq/`).
**Interface:** manifest schema §9.6.3; preprocessing table §9.6.4.
**Steps:** 1. Pin `UVQ_COMMIT` (`c204ecc0`), venv with `torch == 2.8.0` CPU, weights fetch + hash. 2. Read the source and fill the preprocessing table (geometry, F, normalisation, resize kernel and letterbox rule per version). 3. Export fp32 opset 17 with `torch.onnx.export`, fixed shapes, for 1.5 (three nets) and 1.0 (four nets). 4. fp16 variants. 5. Validation run on ≥ 20 YouTube-UGC clips. 6. Manifest with SHA-256.
**Acceptance tests:** 1. Given `ytugc_clip01` … `ytugc_clip20`, When ORT CPU fp32 runs the exported graphs with the Python preprocessing copied from the reference, Then `|Δ MOS| ≤ 0.01` per clip. 2. Given each exported `.onnx` file, When `onnx.checker.check_model` runs, Then no error is raised. 3. Given `docs/dev/uvq_preprocessing.md`, When `tools/uvq_export/check_doc.py` parses it, Then every table row carries a `source file:line` reference.
**Size:** L.
**Notes / pitfalls:** do not guess the input geometry; use opset 17 and the TorchScript exporter; freeze batch size 1 and the frame count in the example input; wrap the reference's file-based entry points in a thin module that takes the image tensor before exporting; the release-asset upload is the owner's publishing step.

### WI-3.315 — UVQ host plugin on ONNX Runtime (part a, §16.2.6, #2132)
**Goal:** §9.6.4–9.6.6 in C++. **Split (§16.2.6, accepted `spec-question` #2132):** part a (this block) = ONNX Runtime as a prebuilt dependency in the CI presets (`third_party/onnxruntime.cmake`, `OVT_ENABLE_UVQ`); WI-3.315b = model fetch (acceptance test 2); WI-3.315e = the ONNX Runtime loader and session (#2138); WI-3.315c = preprocessing and UVQ 1.5 (acceptance test 1 for 1.5); WI-3.315d = UVQ 1.0, maps, labels, the bench row, and the acceptance test 1 20-clip and acceptance test 3 records. WI-3.315 is Done only when all parts are.
**Depends on:** WI-3.314, WI-3.303c (model_rgb, #1340), WI-0.017 (`third_party/onnxruntime.cmake`), WI-1.217 (track rotation from the `tkhd` matrix in `TrackInfo`).
**Produces:** part a: the prebuilt ONNX Runtime wiring for the CI presets in `third_party/onnxruntime.cmake` (the file itself is WI-0.017; the chapter 13 §13.3 pin rows move in their own PR) and the `OVT_ENABLE_UVQ`/`OVT_HAVE_UVQ` options in `cmake/OvtOptions.cmake`. The umbrella's files per part: `core/src/metrics/uvq/model_fetch.cpp` (WI-3.315b), the loader and session code in `core/src/metrics/uvq/uvq_metric.cpp` (WI-3.315e), `core/src/metrics/uvq/uvq_preprocess.cpp` (WI-3.315c), the 1.5 inference path in `uvq_metric.cpp` and the host hook (WI-3.315c), UVQ 1.0, maps and labels (WI-3.315d).
**Interface:** descriptor §9.6.5; options JSON (incl. `download`, §9.6.3); the C API (`ovt_metrics_job_create/run/results`); the model manager's C++ entry point in `model_fetch.cpp` that WI-3.530e's `ovt models fetch uvq` calls (the CLI verbs are WI-3.530e's, #2132); the internal stream-timing hook of §9.6.4 step 1.
**Steps:** part a: 1. ONNX Runtime as a prebuilt dependency in the CI presets behind `OVT_ENABLE_UVQ`. 2. A configure-time check that every preset with `OVT_ENABLE_UVQ` on finds it. The umbrella's steps per part: ORT session creation with EP selection and `OVT_UVQ_FORCE_CPU` (WI-3.315e); model download/verify/cache behind `download`, §9.6.3 (WI-3.315b); frame sampling by timestamp through the host hook, rotation, one libswscale pass from `CodeValue` Y′CbCr to `rgb24` at the model geometry (`SWS_BICUBIC`; bilinear only for the UVQ 1.0 ContentNet pass; #2149), normalisation, chunking exactly per `docs/dev/uvq_preprocessing.md` (WI-3.315c); inference, seven outputs, maps, labels and the caveat text (WI-3.315c for 1.5, WI-3.315d for 1.0, maps and labels).
**Acceptance tests:** 1. Given `ytugc_clip01` … `ytugc_clip20`, When a `uvq` job runs through the C API (`ovt_metrics_job_create/run/results`, as WI-4.305 did, #1655) with CPU EP, Then sequence MOS within 0.01 of the reference CLI (`metrics_uvq_parity`; WI-3.530d re-runs it through `ovt metrics -d clip.mp4 -m uvq` within 1e-6, #2132). 2. Given a tampered model file in `<cache_root>/models/uvq/`, When `uvq` runs, Then `VQ-UVQ-0002` is reported and no inference happens. 3. Given `ytugc_clip01` on `m1-air-8gb`, When `bench_metrics_uvq_chunk` runs, Then it meets its chapter 14 §14.9.3 budget.
**Size:** L.
**Notes / pitfalls:** ORT CoreML EP may silently fall back to CPU for some ops — log the assigned EP per node count; XNNPACK is the Android default (NNAPI is deprecated from API 35 and rejects dynamic shapes, hence fixed shapes either way). `OVT_ENABLE_UVQ` is OFF on Android and there is no Android ONNX Runtime pin, so the XNNPACK/NNAPI EP selection of §9.6.1 is written but neither built nor tested until WI-3.317 (#2132). The sampled frame set must not depend on `threads` (§9.6.4 step 1); a test runs two thread counts and compares sampled indices and scores.

### WI-3.315b — UVQ model fetch (part b of WI-3.315, §16.2.6, #2132; split with WI-3.315e per #2138)
**Goal:** the model manager of §9.6.3 (`download` consent, manifest, SHA-256 verify, temporary file and rename, `VQ-UVQ-0001`/`VQ-UVQ-0002`). The ONNX Runtime loader and session are WI-3.315e (Reviewer C on `spec-question` #2138: the runtime half and the model half are separate parts).
**Depends on:** WI-3.315.
**Produces:** `core/src/metrics/uvq/model_fetch.cpp`, tests under `core/tests/metrics/` with a local manifest and a served file (no network in the fast lane).
**Interface:** §9.6.3; §9.6.5 option `download`; the C++ entry point WI-3.530e calls.
**Steps:** 1. Manifest reader. 2. Fetch behind `download` with the §9.6.3 request rules. 3. Verify on load. 4. Tests.
**Acceptance tests:** 1. Given a missing model and `download` `false`, When a `uvq` job is created, Then `VQ-UVQ-0001` and the job's other metrics still run. 2. Given a tampered model file in `<cache_root>/models/uvq/`, When `uvq` runs, Then `VQ-UVQ-0002` is reported and no inference happens (moved from WI-3.315 acceptance test 2). 3. Given `download` `true` and a locally served manifest, When the fetch runs, Then the file appears only after its SHA-256 matched, and a wrong hash leaves no cache entry.
**Size:** S.
**Notes / pitfalls:** no default, environment variable or config file may turn `download` on.

### WI-3.315e — UVQ ONNX Runtime loader and session (part e of WI-3.315, §16.2.6, #2138)
**Goal:** the ONNX Runtime loader of §9.6.3 (loaded on first use of `uvq` from the directory of `libovt_core` or the app bundle's `Frameworks`, never by a bare name; one attempt per process with the outcome kept; `VQ-UVQ-0004` with its three reasons) and the ONNX Runtime session with EP selection and `OVT_UVQ_FORCE_CPU`.
**Depends on:** WI-3.315.
**Produces:** the loader and session code in `uvq_metric.cpp`, tests under `core/tests/metrics/` for the three `VQ-UVQ-0004` reasons (a missing library path, an unloadable file, an API version mismatch) and for the once-per-process outcome.
**Interface:** §9.6.3 runtime loading; §9.6.5 options `ep`, `precision`; §9.11.4 `VQ-UVQ-0004`.
**Steps:** 1. Loader (absolute path, `dlerror()` passthrough, API version check). 2. ORT session and EP selection. 3. Tests.
**Acceptance tests:** 1. Given no ONNX Runtime library next to `libovt_core`, When a `uvq` job is created, Then `VQ-UVQ-0004` with `not found at {path}` is reported once, the status is `OVT_E_UNSUPPORTED` and the job's other metrics still run. 2. Given a library whose API version is not the one OVT was built against, When a `uvq` job is created, Then `VQ-UVQ-0004` with `API version {n} not supported by {found_version}` is reported. 3. Given a failed load, When a second `uvq` instance is created in the same process, Then the load is not retried and the same diagnostic is reported.
**Size:** S.
**Notes / pitfalls:** ONNX Runtime is not a link-time dependency of `libovt_core`; the pinned macOS dylibs need macOS 13.3 while the deployment target is 13.0, so a load refused by the system is the `could not be loaded` reason, not a crash.

### WI-3.315c — UVQ preprocessing (part c of WI-3.315, §16.2.6, #2132; split with WI-3.315f)
**Goal:** §9.6.4 preprocessing: frame sampling by presentation time counted from the first displayed picture, rotation, and one libswscale pass from `CodeValue` Y′CbCr to `rgb24` at the model geometry with the bicubic resize (#2149), normalisation and chunking per `docs/dev/uvq_preprocessing.md`. **Split (§16.2.6, implementer, the combined part c was 1 571 lines):** part c (this block) = the preprocessing; WI-3.315f = the built-in `uvq` metric (UVQ 1.5 nets) and its host hooks.
**Depends on:** WI-3.315b, WI-3.315e.
**Produces:** `core/src/metrics/uvq/uvq_preprocess.{h,cpp}`, `docs/dev/uvq_preprocessing.md`, tests under `core/tests/metrics/` for the sampled frame set and the preprocessed bytes.
**Interface:** §9.6.4 steps 1 to 5.
**Steps:** 1. Sampling by presentation time. 2. Rotation. 3. The libswscale pass (one context per stream geometry, per chunk) and normalisation per `docs/dev/uvq_preprocessing.md`. 4. Tests.
**Acceptance tests:** 1. Given `ytugc_clip01` … `ytugc_clip03`, When the preprocessing runs on the sampled frames, Then the `rgb24` bytes are identical to the reference's (#2149). 2. Given one clip and two thread counts, When the preprocessing runs, Then the sampled frame indices and bytes are identical.
**Size:** S.
**Notes / pitfalls:** a kernel or order change forced by parity amends §9.6.4 and `uvq_preprocessing.md` in the same PR with the measured deltas; the libswscale link is built only under `OVT_HAVE_UVQ` (#2149).

### WI-3.315f — UVQ 1.5 metric and host hooks (part f of WI-3.315, §16.2.6, #2132, #2149)
**Goal:** the built-in `uvq` metric for UVQ 1.5 (inference, MOS) and its host hooks: the internal stream-facts hook of §9.6.4 step 1 in `score_loop`/`metric_job`/`coded_frame_source`, `uvq` never chunked, a `create` failure dropping `uvq` out of the job with its `VQ-UVQ` code while the other metrics run, `MetricsResult.engine` with the `swscale` term, `VQ-UVQ-0005` on PQ or HLG input.
**Depends on:** WI-3.315c.
**Produces:** the 1.5 inference path in `uvq_metric.cpp`, the internal stream-timing hook under `core/src/metrics/host/`, the `score_loop`/`metric_job`/`coded_frame_source` changes, tests under `core/tests/metrics/`.
**Interface:** §9.6.4 step 6, §9.6.5, §9.6.7, §9.11.4 `VQ-UVQ-0005`; the internal hook of §9.6.4 step 1.
**Steps:** 1. Host hook and stream facts. 2. 1.5 inference and MOS. 3. Engine string, `VQ-UVQ-0005`, create-failure handling. 4. Parity and thread-independence tests.
**Acceptance tests:** 1. Given `ytugc_clip01` … `ytugc_clip20`, When a UVQ 1.5 job runs through the C API with CPU EP, Then sequence MOS within 0.01 of the reference CLI (`metrics_uvq_parity`, the WI-3.315 acceptance test 1 for 1.5). 2. Given one clip and two thread counts, When the job runs, Then the sampled frame indices and scores are identical. 3. Given a PQ distorted stream, When a `uvq` job runs, Then `VQ-UVQ-0005` is reported once and the job completes.
**Size:** M.
**Notes / pitfalls:** `uvq` runs unchunked (`temporal_unit` = the whole stream, §9.6.4 step 1).

### WI-3.315d — UVQ 1.0, maps, labels and records (part d of WI-3.315, §16.2.6, #2132)
**Goal:** UVQ 1.0 (`version` `"1.0"`, the 496×496 bilinear ContentNet pass, seven outputs), maps and labels (§9.6.6), the `bench_metrics_uvq_chunk` row, and the WI-3.315 acceptance test 1 20-clip and acceptance test 3 records.
**Depends on:** WI-3.315f.
**Produces:** the 1.0 path, maps and labels in `uvq_metric.cpp`, `tests/perf/` bench row, `docs/acceptance/wi/WI-3.315.md`.
**Interface:** §9.6.5 descriptor outputs for 1.0; §9.6.6; chapter 14 §14.9.3 `bench_metrics_uvq_chunk`.
**Steps:** 1. 1.0 nets and outputs. 2. Maps and labels. 3. Bench. 4. Records.
**Acceptance tests:** 1. Given `ytugc_clip01` … `ytugc_clip20` and `version` `"1.0"`, When the job runs through the C API, Then MOS within 0.01 and per-chunk labels identical in argmax to the reference. 2. Given `ytugc_clip01` on `m1-air-8gb`, When `bench_metrics_uvq_chunk` runs, Then it meets its chapter 14 §14.9.3 budget (moved from WI-3.315 acceptance test 3).
**Size:** M.
**Notes / pitfalls:** fp16 tolerance is 0.02 MOS (§9.6.2 step 4).

### WI-3.316 — Map store, FlatBuffers export and C API for GUI
**Goal:** §9.4.7 storage, §9.9.3, §9.10 items 2 and 4 (part a, §16.2.6, #2032: the `MapStore`, `MetricsResult.maps` descriptors, `ovt_metrics_map` and the public `ovt_MapBlobHeader`; item 5, the `.ovtm` reader and `ovt_metrics_job_planes` are WI-3.316b).
**Depends on:** WI-3.306, WI-3.312, WI-3.321, WI-3.323.
**Produces:** `core/src/metrics/host/{map_store.h,map_store.cpp,c_api.cpp}`, `ovt_MapBlobHeader` (§9.4.7 layout) and the `ovt_MapView` comment in `core/include/ovt/metrics.h`, `ovt_metrics_map` in `core/ovt_core.map` / `.exports`.
**Interface:** `ovt_metrics_job_create/run/results/map`, `ovt_MapView`, `ovt_MapBlobHeader`; `ovt_PlanePair` is untouched by this part.
**Steps:** 1. LRU map store with disk spill (`MapStore`, ≤ 256 MB, spilling to `map_dir`, §9.9.4). 2. `.ovtm` reader with zstd (the writer is `ovt_metrics_export_fb`, WI-3.312; the reader and its fuzz target land in WI-3.316b). 3. One-frame renormalisation for A/B/diff (WI-3.316b). 4. Progress callback marshalling.
**Acceptance tests:** 1. Given a job with `map_block=16` at 1080p, When `ovt_metrics_map` is called, Then it returns `blocks_w == 120, blocks_h == 68`. 2. and 3. moved to WI-3.316b (#2032). 5. Given a map stored, spilled to `map_dir` and read back through `ovt_metrics_map`, When header and values are compared, Then they are byte-identical (`.ovtmap` round trip). 4. Given a sidecar metric's map at B = 16 (the WI-4.305 cvvdp heatmap), When `ovt_metrics_map` is called, Then it returns `blocks_w == ceil(W/16)`, `blocks_h == ceil(H/16)` and the sidecar's values (moved from WI-4.305 acceptance test 2, #1655).
**Size:** M.
**Notes / pitfalls:** map ids must be stable strings (the §9.4.7 key, never the §6.6.2 form); the planes call must not touch the job's decoders (use its own).

### WI-3.316b — Map store, FlatBuffers export and C API for GUI: normalised planes, `.ovtm` reader and `ovt_PlanePair` (part b of WI-3.316)
**Goal:** §9.10 item 5 and the `.ovtm` reader (#2032): `ovt_metrics_job_planes` returns the normalised planes of one frame pair in an `ovt_PlanePair` of the shape in §9.10 (`planes` 3, or 1 only for 4:0:0 input in the code-value domain since the normaliser hands every RGB-like float domain to the kernels as three planes, #2065; one `ovt_PlaneView` per plane and side), and the `.ovtm` reader (zstd + FlatBuffers verify) has a fuzz target.
**Depends on:** WI-3.316.
**Produces:** `core/src/metrics/host/planes_for_frame.cpp`, the `.ovtm` reader, its fuzz target in `core/tests/fuzz/CMakeLists.txt`, `ovt_metrics_job_planes` and the reshaped `ovt_PlanePair` in `core/include/ovt/metrics.h` (exported only then, `core/ovt_core.map` / `.exports`), chapter 12 §12.3.13 mirror.
**Interface:** §9.10 item 5 and `ovt_PlanePair`; chapter 12 §12.3.13 `ovt_metrics_job_planes`; the `.ovtm` form of §9.9.3 (writer `ovt_metrics_export_fb`, WI-3.312); FR-VQ-022.
**Steps:** 1. `.ovtm` reader with zstd and FlatBuffers verification, fuzz target (chapter 14 §14.1.2 rule 3). 2. One-frame renormalisation for A/B/diff on the job's own decoders. 3. `ovt_PlanePair` reshape and the §12.3.13 mirror; export `ovt_metrics_job_planes`.
**Acceptance tests:** 2. Given `.ovtm` written and read back, When the bytes are compared, Then the FlatBuffers are identical (determinism). 3. Given `ovt_metrics_job_planes` for frame 10 of a 4:2:0 job, When called, Then `planes == 3` and each returned dist plane equals what the kernels received (hash comparison); for a 4:0:0 input in the code-value domain `planes == 1` and `ref[1..2]`/`dist[1..2]` have NULL `data`. 6. Given the reader's fuzz target, When it runs 60 s in CI, Then no finding.
**Size:** S.
**Notes / pitfalls:** acceptance tests 2 and 3 keep WI-3.316's numbers; the planes call must not touch the job's decoders (use its own); `struct_size` of `ovt_PlanePair` is set by the library (output struct, chapter 12 §12.3.1 rule 7).

### WI-3.317 — Performance test suite and Android build of the metrics module
**Goal:** §9.11.3 benchmarks; metrics compile and run on Android (arm64-v8a, x86_64) without sidecars.
**Depends on:** WI-3.306–3.315, WI-0.560 (perf harness).
**Produces:** `tests/perf/metrics/bench_metrics_*.cpp` (Google Benchmark, chapter 14 §14.9.1), budget rows in `tests/perf/budgets.json`, Android instrumentation test `android/app/src/androidTest/java/org/openvideotools/studio/MetricsParityTest.kt` running `psnr`+`ssim`+`vmaf` on a bundled 720p clip.
**Interface:** chapter 14 §14.9.3 budget table; `OVT_UVQ_FORCE_CPU`.
**Steps:** 1. Benchmarks with warm-up and median of 3 on the shared harness. 2. Budget rows per §9.11.3. 3. Android: ORT XNNPACK, libvmaf cross build (WI-0.011 cross files), test APK.
**Acceptance tests:** 1. Given the `m1-air-8gb` and `pixel-tablet` runners, When `bench_metrics_*` run, Then every row of chapter 14 §14.9.3 for that device passes. 2. Given the Android reference device of chapter 14 §14.9.2 (`pixel-tablet`, SDR panel — HDR is irrelevant for metrics), When the instrumentation test runs, Then `psnr`, `ssim_x264` and `identity` equal the desktop run bit for bit, `ssim` (float) is within 1e-4 relative, and `vmaf` (fixed-point) is bit-identical (if the pinned libvmaf's NEON and AVX2 paths disagree, the delta is recorded in `docs/metrics_differences.md` and the test asserts ≤ 1e-6).
**Size:** M.
**Notes / pitfalls:** libvmaf's fixed-point paths are designed to be bit-exact across SIMD flavours; if they are not on a given tag, open an upstream issue and note the delta in `docs/metrics_differences.md`.

### WI-3.318 — Example third-party metric plugin and plugin developer guide
**Goal:** prove FR-VQ-002.
**Depends on:** WI-3.300, WI-3.312.
**Produces:** `plugins/ovt-metric-example/` (CMake project, MIT, implements `msad` mean SAD), `docs/dev/metric_plugins.md`.
**Interface:** `ovt_metric_v1` (§9.2.2); `ovt plugins --metrics` (chapter 12 §12.2.14).
**Steps:** 1. Minimal plugin with descriptor and score. 2. Build/install instructions. 3. Guide covering domains, maps, options, determinism.
**Acceptance tests:** 1. Given the template built as `libovt_metric_msad.so` (`.dylib` on macOS; the `<id>` of `libovt_metric_<id>` must equal `descriptor.id`, §9.2.2 and chapter 12 §12.3.11, and `libovt_metric_example` is the WI-3.300 test fixture; accepted `spec-question` #2063), When placed in `OVT_PLUGIN_DIR` (`${CMAKE_INSTALL_LIBDIR}/ovt/plugins/`, chapter 13 §13.2.6; there is no `share/ovt/metrics/`), Then `ovt plugins --metrics` lists id `msad` without rebuilding `libovt-core` (FR-VQ-001 discovery rule). 2. Given the Netflix pair, When `msad` runs, Then it equals FFmpeg `msad` within 1e-4.
**Size:** S.
**Notes / pitfalls:** the example must compile as C11 against `metric_v1.h` alone (no C++ headers) to prove the ABI is usable from C.

### WI-3.319 — Documentation of metric differences and About-dialog notices
**Goal:** `docs/metrics_differences.md` (FFmpeg ssim vs Wang vs x264; bicubic kernels; harmonic mean; APSNR vs mean PSNR) and licence/patent notices for libvmaf, Highway, zimg, ORT, UVQ.
**Depends on:** WI-3.307, WI-3.309, WI-3.315.
**Produces:** `docs/metrics_differences.md`; entries in the `THIRD_PARTY_NOTICES.md` generator.
**Interface:** `MetricDescriptor.license` strings (§9.2.2); chapter 11 §11.2.3 About dialog.
**Steps:** 1. Collect the documented differences from WI-3.307/3.308/3.309 (border policy, x264 float vs double, bicubic kernels, harmonic mean, APSNR). 2. Licence/patent notices for libvmaf, Highway, zimg, ORT, UVQ, xpsnr. 3. Wire into the notices generator.
**Acceptance tests:** 1. Given the repository, When the licence gate (chapter 14 §14.3.4) runs, Then it passes. 2. Given the About dialog (Chapter 11), When opened, Then it lists every engine with its licence string from `descriptor.license`.
**Size:** S.
**Notes / pitfalls:** the xpsnr patent caveat text must be identical in `descriptor.license`, the About dialog and this document.

### Phase 4 work items

### WI-4.300 — Port XPSNR as a separately built plugin
**Goal:** §9.4.8.
**Depends on:** WI-3.306, WI-3.318.
**Produces:** `plugins/ovt-metric-xpsnr/` (LGPL-2.1+, option `OVT_BUILD_METRIC_XPSNR`), `tests/oracles/run_ffmpeg_xpsnr.py`.
**Interface:** id `xpsnr`, `values=[y,u,v]`, `finish` → sequence `[y,u,v]`; `descriptor.license` includes the patent caveat text.
**Steps:** 1. Transcribe block size, high-pass kernel, activity floor, temporal switch and `a_pic` from FFmpeg 7.1 `vf_xpsnr.c` into `xpsnr_core.cpp` with the source line numbers in comments. 2. Scalar then Highway version. 3. Golden test vs FFmpeg stats file for 8- and 10-bit.
**Acceptance tests:** 1. Given the Netflix pair (30 fps) and `syn_metrics_fps_mismatch_pair`'s 60 fps reference against itself shifted by one frame, When `xpsnr` runs, Then per-frame and sequence XPSNR Y/U/V are within 1e-3 dB of FFmpeg 7.1 (both temporal-term branches). 2. Given `OVT_BUILD_METRIC_XPSNR=OFF`, When the build is installed, Then `ovt plugins --metrics` does not show `xpsnr` and the licence gate output omits it.
**Size:** M.
**Notes / pitfalls:** the temporal term uses the *reference* previous frame(s); first frame has no temporal activity; frame rate ≥ 32 switches to second-order differences; chroma reuses the luma block weights.

### WI-4.301 — HDR domain metrics: PU21-PSNR/SSIM with maps (part a, §16.2.6, #1542)
**Goal:** §9.4.10 `pu21_psnr`, `pu21_ssim` (part a); `de_itp` is WI-4.301b.
**Depends on:** WI-3.303, WI-3.306, WI-3.307.
**Produces:** `core/src/metrics/kernels/pu21_metrics.cpp`, `tests/oracles/run_pu21.m` and its committed run on the synthetic 96×64 pair, `docs/acceptance/wi/WI-4.301.md`.
**Interface:** ids, options (`channels`, `psnr_max_db`) and `values` per §9.4.10; descriptor domain `LinearLight`; `display_model` required (job fails with `VQ-HDR-0001` when the stream transfer is unknown and no preset is given).
**Steps:** 1. PU21 encoding of Y, R, G, B in the metric with `peak = P_pu = 256` recorded in `MetricDescriptor.version`. 2. `pu21_ssim` per MATLAB's documented ssim on the WI-3.307 float blocks. 3. Octave oracle run and the manual record.
**Acceptance tests:** 1. Given the synthetic 96×64 linear-light pair and the committed `run_pu21.m` run, When `pu21_psnr` and `pu21_ssim` run (fast test), Then `pu21_psnr/y` is within 1e-3 dB and `pu21_ssim` within 1e-4; and Given `syn_metrics_pq_1080p_pair` on 8 frames (manual record, OVT's linear-light planes fed to Octave; repeated on the pinned bytes when available), the same bounds hold.
**Size:** M.
**Notes / pitfalls:** HLG content must go through the display-model OOTF before PU21; only primaries 1 and 9, matching on both inputs; `run_pu21.m`'s ssim is an independent reimplementation of MATLAB's documented algorithm (Octave has none), stated in the record.

### WI-4.301b — HDR domain metrics: ΔE-ITP with maps (part b of WI-4.301, §16.2.6, #1542)
**Goal:** §9.4.10 `de_itp`.
**Depends on:** WI-3.303, WI-3.306, WI-3.307, WI-4.301.
**Produces:** `core/src/metrics/kernels/de_itp.cpp`, `tests/oracles/de_itp_ref.py`; the part-b rows of `docs/acceptance/wi/WI-4.301.md` (measured mean, p95 and max).
**Interface:** ids and `values = [mean, p95, max]` per §9.4.10; map blob `de_itp/itp/<frame>/<B>`, component 3, `value_kind` 1, `range_max` 1080.
**Steps:** 1. ΔE-ITP per pixel from the `ICtCp` domain, block maps, p95 by linear interpolation. 2. NumPy oracle. 3. ICtCp cross-check through `domain_ref.py` (§9.4.10, #1542 point 8).
**Acceptance tests:** 1. Given ref == dist, When `de_itp` runs, Then `de_itp.mean == 0`. 2. Given a BT.2020 PQ pair with a +1 code-value luma offset, When `de_itp` runs, Then `de_itp.mean` is within 1e-3 of `de_itp_ref.py` and `de_itp.max` within 2e-2 (the max bound is an addition, #1542 point 9).
**Size:** S.
**Notes / pitfalls:** ΔE-ITP uses PQ-encoded LMS even for HLG sources (display-model OOTF first); the float32 PQ curves bound the precision (§9.4.10).

### WI-4.302 — JVET HDR CTC metrics: wPSNR, PSNR-L100, DE100
**Goal:** §9.4.10 `wpsnr`, `psnr_l100`, `de100`.
**Depends on:** WI-4.301.
**Produces:** `core/src/metrics/kernels/{wpsnr.cpp,linear_metrics.cpp,ciede2000.cpp}`, oracle scripts for VTM and HDRTools.
**Interface:** ids per §9.4.10.
**Steps:** 1. Verify and port the VTM luma weight table. 2. Linear-light clip/normalise at 100 nits, PSNR-L100. 3. CIEDE2000 scalar + Sharma 34-pair test; DE100 and PSNR_DE100. 4. Oracle runs.
**Acceptance tests:** 1. Given the 34 Sharma pairs, When `ciede2000` runs, Then ΔE00 equals the published values within 1e-4. 2. Given a PQ corpus clip encoded by the VTM encoder with `--PrintWPSNR=1` and `--ReconFile`, When OVT compares source and reconstruction, Then `wpsnr/y` is within 1e-3 dB of the encoder log's per-frame wPSNR. 3. Given the same clip, When OVT and HDRTools run, Then `psnr_l100` and `de100` agree within 1e-3.
**Size:** M.
**Notes / pitfalls:** VTM weights are indexed by *10-bit reference* luma; chroma samples take the co-located luma weight.

### WI-4.303 — SI/TI (P.910 2008 and 2023) (part a, §16.2.6, PR #1384)
**Goal:** §9.4.9. **Split (§16.2.6, to stay under the 1 500-line cap):** part a (this block) = the kernels, oracles, goldens and `docs/si_ti.md`, AT1 and AT2, merged as PR #1384; WI-4.303b = `tools/check_doc_refs.py` and its test, AT3 (PR #1430). WI-4.303 is Done when both parts are Done.
**Depends on:** WI-3.303.
**Produces:** `core/src/metrics/kernels/si_ti.cpp`, `docs/si_ti.md`, `tests/oracles/run_ffmpeg_siti.py`, `tests/oracles/run_siti_tools.py` (`tools/check_doc_refs.py` is WI-4.303b).
**Interface:** id `si_ti`, options `definition`, `domain`; `values = [si, ti]`.
**Steps:** 1. Sobel/std kernels (2008, with FFmpeg's limited-to-full expansion). 2. EOTF → PQ/PU21 re-encode path as siti-tools 0.6.0 (2023; only `pq_inverse_eotf` is shared with WI-3.303, not the §9.2.5 PU21 or BT.1886 code). 3. Oracle scripts and goldens. 4. `docs/si_ti.md` (its reference check is WI-4.303b).
**Acceptance tests:** 1. Given 5 clips, at least one of them full range (`color.full_range == 1`) and one deeper than 8 bits (FFmpeg fed the same picture shifted to 8 bits), When the 2008 definition runs, Then SI/TI are within 1e-3 of FFmpeg `siti`. 2. Given the same clips plus one PQ clip, When the 2023 definition runs, Then SI/TI are within 1e-3 of `siti-tools` (pq and pu21 domains). 3. (WI-4.303b) Given `docs/si_ti.md`, When reviewed by `tools/check_doc_refs.py`, Then every scaling constant carries a `siti-tools` file:line reference.
**Size:** S.
**Notes / pitfalls:** interior pixels only for Sobel; population std; first frame TI is NaN, not 0. #1378 (Reviewer C): 2008 expands limited range as FFmpeg `convert_full_range` after the 8-bit shift; 2023 implements siti-tools 0.6.0 exactly (its PU21 default raises "Invalid mode specified for PU21" unless `pu21_mode="banding"` is passed as a string).

### WI-4.303b — `tools/check_doc_refs.py`: doc-table reference checker for `docs/si_ti.md` (part b of WI-4.303, §16.2.6, PR #1430)
**Goal:** WI-4.303 AT3: a stand-alone checker that every constant row of a doc table carries a `file:line` reference, run on `docs/si_ti.md`, with its own test.
**Depends on:** WI-4.303.
**Produces:** `tools/check_doc_refs.py` (exit codes: 0 all constant rows referenced, 1 a row without a reference, 2 usage; `--source-root <dir>` additionally checks that each cited line exists in a `siti-tools` checkout), `tools/tests/test_check_doc_refs.py`.
**Interface:** `python3 -I tools/check_doc_refs.py docs/si_ti.md [--source-root <dir>]`; the constant-table rule of `docs/si_ti.md`.
**Steps:** 1. Table parsing and the constant-row rule. 2. `--source-root` line check. 3. pytest, also on the real doc.
**Acceptance tests:** 1. (= WI-4.303 AT3) Given `docs/si_ti.md`, When reviewed by `tools/check_doc_refs.py`, Then every scaling constant carries a `siti-tools` file:line reference (`tools/tests/test_check_doc_refs.py`; the real doc reports 31 constant rows, all referenced).
**Size:** S.
**Notes / pitfalls:** Python only, no core code; the checker is not in the `lint` job (it runs through its pytest).

### WI-4.304 — Sidecar protocol host: manifests, messages, shared memory (part a, §16.2.6, #1349)
**Goal:** §9.7.1–9.7.4 without the process: manifest parsing and discovery, the restricted environment filter, the JSON Lines reader and message parser, the POSIX shared-memory frame objects with the `ovt_ShmFrameHeader` layout and the stale-object sweep. **Split** (§16.2.6, #1349: the one item was about 1 970 changed lines): this part a (PR #1352) = steps 1, 3, 4 (the objects), 5 (the sweep) and the environment filter of step 2, unit tests only; WI-4.304b = the `SidecarHost` process class and acceptance tests 1–3.
**Depends on:** WI-3.300, WI-3.303.
**Produces:** `core/src/metrics/sidecar/{sidecar_host.{h,cpp},shm_posix.cpp,jsonl.cpp}`, the `sidecar_messages` fuzz target.
**Interface:** manifest schema, messages, `ovt_ShmFrameHeader`.
**Steps:** 1. Manifest discovery. 2. Restricted environment filter. 3. JSONL reader with 1 MiB line cap. 4. shm frame objects. 5. Stale-object sweep. 6. Fuzz target.
**Acceptance tests:** none of its own (unit tests and the fuzz target); the three acceptance tests of the item are WI-4.304b's.
**Size:** M.
**Notes / pitfalls:** §9.7.3 names are at most 30 characters; the host refuses a name over 31 (`PSHMNAMLEN`) with `OVT_E_INVALID_ARG` (#1351).

### WI-4.304b — Sidecar protocol host: the `SidecarHost` process (part b of WI-4.304, §16.2.6, #1349)
**Goal:** The `SidecarHost` process class of §9.7.1–9.7.4: `posix_spawn` with its own process group, handshake, configure, double-buffered frame delivery over the part-a shm objects, and the §9.7.4 timeout/kill/unlink rules.
**Depends on:** WI-4.304.
**Produces:** the process class in `core/src/metrics/sidecar/sidecar_host.cpp`, `core/tests/metrics/sidecar_fake.py`.
**Interface:** §9.7.1–9.7.4; manifest schema, messages, `ovt_ShmFrameHeader` of part a.
**Steps:** 1. Spawn with restricted env and process group. 2. Handshake and configure. 3. shm double-buffering. 4. Timeouts/kill/unlink. 5. Acceptance tests.
**Acceptance tests:** 1. Given `sidecar_fake.py` (echoes MSE), When a job runs it on the Netflix pair, Then values equal OVT `psnr.mse_y`. 2. Given a sidecar that never answers, When a job runs it, Then the metric fails with `VQ-SIDE-0002` after `frame_timeout_s`, the process is gone, and no `/ovt-*` shm object remains. 3. Given a sidecar printing non-JSON, When a job runs it, Then `VQ-SIDE-0003` is reported.
**Size:** M.
**Notes / pitfalls:** already written and parked; opens on the same branch once part a merges (#1349).

### WI-4.304c — Sidecar metrics in the metric job (part c of WI-4.304, §16.2.6, #1513)
**Goal:** Put `SidecarHost` behind metric ids: nothing on main or in any WI's steps registers discovered sidecars as metric ids, drives `SidecarHost` from `MetricJob` or lists them in `ovt_metrics_list_descriptors()`, so `ovt metrics -m cvvdp` (WI-4.305 AT1) has no path (Reviewer C on #1513).
**Depends on:** WI-4.304, WI-3.300.
**Produces:** registration of every discovered manifest as a metric id, the `SidecarHost` drive in `core/src/metrics/host/` (configure from the resolved display model and geometry, `submit`, `finish`; the optional `engine` key of the `configure` reply stored into `MetricsResult.engine` through `MetricJob::engine_of`, with `base.py` `configure(cfg) -> str | None` and `__main__` putting a returned string under `engine`, #1514), the returned maps stored as `MapBlob` with `block_size = 16`, the sidecars' descriptors in `ovt_metrics_list_descriptors()` (§9.10), tests with `sidecar_fake.py`, and the manual end-to-end record `docs/acceptance/wi/WI-4.305.md` for WI-4.305 AT1/AT2 once this part has merged.
**Interface:** §9.7.1 discovery order, 64-slot cap, registration by id, descriptor cache and placeholder (#1585, #1586); §9.7.2–§9.7.4; §9.10 descriptor list (already names sidecars); `-m <id>` already takes any id. No public header, schema or CLI-grammar change (`ovt_MetricApi` is unchanged: a fixed pool of 64 per-slot tables).
**Steps:** 1. Manifest → metric id registration in the §9.7.1 order with the cap and the three slot-free rejections; descriptors from the cache or the placeholder, never from a handshake. 2. `MetricJob` drive of `SidecarHost` (fresh handshake per job; the cache written atomically on success). 3. Maps as `MapBlob`. 4. Tests.
**Acceptance tests:** (all through the public C API of §9.10, because `ovt metrics` does not exist until WI-3.530, which carries the CLI checks; coordinator ruling 2026-12-25) 1. Given `sidecar_fake.py` installed as a manifest with id `fake_mse`, When a job created with `ovt_metrics_job_create` for metric `fake_mse` runs on a corpus pair in CI, Then the `MetricsReport` per-frame values equal the fake's (OVT `psnr.mse_y`), the sequence value is its `finish` reply, and its map is stored at `block_size == 16` and returned by `ovt_metrics_map`. 2. Given sidecars discovered, When `ovt_metrics_list_descriptors()` runs, Then their descriptors (or §9.7.1 placeholders) appear in it. 3. Given a toy adapter whose `configure` reply carries `engine` (`python/ovt_sidecar/tests/test_protocol.py`), When the job finishes, Then `MetricsResult.engine` equals it byte for byte; given an adapter without it, Then `engine` is `<id> <descriptor.version>`. 4. Given 66 valid manifests in two search directories created in reverse name order (so `readdir` order differs from sorted order), plus one duplicate `id` and one invalid manifest, When the registry scans, Then exactly two cap rejections occur naming the last two manifests in the §9.7.1 order, the duplicate and the invalid manifest carry their own `VQ-PLUG-0001` reasons and use no slot; and When the scan runs again in the same process with a rescan, Then the result is the same (#1586). 5. Given a manifest whose sidecar has never run and `XDG_CACHE_HOME` pointing at a fresh temporary directory, When `ovt_metrics_list_descriptors()` runs, Then no process is started and the entry is the §9.7.1 placeholder with `outputs: []`; and after one job has run it, Then the entry is the handshaken descriptor, and an entry whose `manifest_sha256` no longer matches is ignored (#1585).
**Size:** S.
**Notes / pitfalls:** the code carries `SPEC-ASSUMPTION(#1585)` and `SPEC-ASSUMPTION(#1586)` until this text lands. The `engine` reply key is additive (protocol version unchanged, no schema, header or JSON-schema change; #1514, Fable reviewer); until it lands the cvvdp adapter's stderr line stands under `SPEC-ASSUMPTION(#1514)`. WI-4.305 may merge before this part with its ATs proved at the adapter level; it is Done only after the end-to-end record that this part makes possible (#1513).

### WI-4.305 — `ovt-sidecar` Python package with ColorVideoVDP adapter
**Goal:** §9.7.5 cvvdp adapter.
**Depends on:** WI-4.304b.
**Produces:** `python/ovt_sidecar/` package (adapter module `ovt_sidecar.cvvdp`, #1514), `python/ovt_sidecar/manifests/cvvdp.ovt-sidecar.json` (installed to `<prefix>/share/ovt/sidecars/`), `docs/dev/metrics_sidecars.md`.
**Interface:** §9.7.5 package layout; protocol §9.7.2–§9.7.4 as amended by #1351 (`geometry.bit_depth`/`chroma_format`, header `chroma_format`, `score.map`, heartbeats).
**Steps:** 1. Protocol helpers and `SidecarMetric` base class. 2. cvvdp adapter with the §9.7.5 display-model mapping (#1514). 3. Fake-host round-trip test (`python/ovt_sidecar/tests/test_protocol.py`). 4. Manifest and docs.
**Acceptance tests:** 1. Given ColorVideoVDP installed (MPS on macOS, CPU on Linux CI), When a metric job for `cvvdp` with display model `pq_1000` runs on a 10-frame PQ clip through the public C API (`ovt_metrics_job_*`, the calls `ovt metrics` makes; #1655), Then the sequence JOD equals `cvvdp --ref --test --display <file>.json` within 1e-3, where the display file (a test fixture) carries `pq_1000`'s peak, black and linear EOTF plus `standard_hdr_pq`'s ambient light and geometry, so both runs use the same photometry (#1514; the PR also records one clip with content above 1 000 cd/m²). 2. Given the same run, When the sidecar returns its heatmap, Then it is stored as a `MapBlob` with `block_size == 16` and every frame carries the map id `cvvdp/all/<decode:06>/16` (reading it back through `ovt_metrics_map` is WI-3.316 acceptance test 4; #1655). Both tests are proved at the adapter level against the fake host for the merge (`test_protocol.py`); the end-to-end cvvdp record in `docs/acceptance/wi/WI-4.305.md` follows WI-4.304c (ColorVideoVDP and PyTorch are not in CI, so the record is a manual run; #1513), and WI-4.305 is Done once that record merges (#1653); the CLI wording is checked by WI-3.530 acceptance test 6 (coordinator ruling 2026-12-25; Reviewer C ruling #1655).
**Size:** M.
**Notes / pitfalls:** feed photometric (absolute cd/m²) frames and set cvvdp's display to photometric mode; do not let cvvdp re-apply an EOTF. Above 1 000 cd/m² `pq_1000` and `standard_hdr_pq` (1 500 cd/m², contrast 1e6) differ by up to about 0.017 JOD, which is why the photometry comes from OVT's display model and the report carries the numbers (#1514).

### WI-4.306 — HDR-VDP-3 adapter (Octave)
**Goal:** `hdrvdp3` sidecar via `oct2py`, GPLv2 kept out of the core.
**Depends on:** WI-4.305.
**Produces:** `python/ovt_sidecar/hdrvdp3/`, `python/ovt_sidecar/manifests/hdrvdp3.ovt-sidecar.json`.
**Interface:** §9.7.5; `oct2py` extra `[hdrvdp3]`.
**Steps:** 1. Octave session management via `oct2py`. 2. Frame hand-over as double arrays in cd/m². 3. Heartbeats during model load. 4. Tests.
**Acceptance tests:** 1. Given the HDR-VDP-3 example images, When scored, Then `Q` equals the MATLAB/Octave reference within 1e-3. 2. Given a sidecar whose model load takes 90 s, When it starts, Then the handshake survives through `{"status":"loading"}` heartbeats.
**Size:** M.
**Notes / pitfalls:** HDR-VDP-3 is GPLv2 — it is a runtime dependency of the separately licensed sidecar wheel only, never of `libovt-core`.

### WI-4.307 — CAMBI heatmap and PQ EOTF option
**Goal:** expose libvmaf CAMBI heatmaps as OVT maps and `eotf=pq` for HDR.
**Depends on:** WI-3.309, WI-3.316.
**Produces:** `core/src/metrics/vmaf/cambi_maps.cpp`.
**Steps:** 1. In a job, give each libvmaf instance a private directory `<heatmaps_path>/ovt-cambi-<random>` (the system temp directory when the value is empty); read libvmaf's per-scale heatmap files at `finish`; convert them to `MapBlob`s keyed `cambi/heat<s>/<pair_index:06>/<2^s>` (§9.9.4) and delete the raw files. 2. `eotf` passthrough only (already validated by the host); the `display_model` → `enc_bitdepth` etc. defaulting is WI-4.311 (scope change, accepted `spec-question` #2111).
**Interface:** `cambi` options table §9.5.3; `MapBlob` naming §9.9.4.
**Acceptance tests:** 1. Given a banding-heavy synthetic clip, When `cambi` runs with `heatmaps_path`, Then maps are produced for every scored frame. 2. Given the same clip, When the `vmaf` CLI runs with the same `cambi` options, Then per-frame `cambi` is bit-exact.
**Size:** S.
**Notes / pitfalls:** heatmaps are written by libvmaf at flush time, so maps are only available after the chunk finishes. Failure rule (#2111): a directory that cannot be made, a path libvmaf cannot open, or a short raw file (full disk) fails the maps of that instance, never its scores; a frame whose map was not delivered reports an empty `map_blob_id` and `map_block_size` 0 (§9.9.1) and never names a key that has no map.

### WI-4.308 — Convex hull and encoding-ladder table
**Goal:** §9.8.5.
**Depends on:** WI-3.313.
**Produces:** `core/src/metrics/bd/convex_hull.cpp`; the `--hull`/`--targets` options of `ovt bdrate` (chapter 12 §12.2.10) are wired by WI-3.531.
**Interface:** `ovt_metrics_bd` options `{"hull":true,"hull.space":"log_rate"|"linear_rate","targets":[kbps…]}` (§9.8.5).
**Steps:** 1. Monotone-chain upper hull in `(log10 rate, metric)`. 2. `linear_rate` mode. 3. Ladder table. 4. Golden test against libaom `convexhull_framework`.
**Acceptance tests:** 1. Given the libaom convexhull_framework sample data, When the hull is computed in `linear_rate` mode, Then hull points equal `CalcBDRate.py`'s hull. 2. Given targets `500,1000,2000`, When the ladder is built, Then the ladder picks the max-metric hull point with rate ≤ each target.
**Size:** S.
**Notes / pitfalls:** keep hull points tagged with their source curve name; ties at equal rate keep the higher metric. Acceptance test 1 stays as written and stays owed (accepted `spec-question` #2106): the pinned libaom tarball has no `tools/convexhull_framework`, so until a Mini run records the `CalcBDRate.py` comparison in `docs/acceptance/wi/WI-4.308.md` a brute-force hull oracle (no code shared with the chain, both planes, fast lane) stands in, and WI-4.308 is not Done before that record exists; a difference other than the falling tail of §9.8.5 is a bug against WI-4.308, not a change to the reference, and if the script keeps the falling tail the record notes it as the expected difference and compares the rising part.

### WI-4.309 — Per-GOP alignment UI hook and manual override API
**Goal:** expose `AlignmentReport.segments` and `ovt_metrics_job_set_alignment(job, offset, shift_x, shift_y)` for the GUI's override flow (§9.10 item 2).
**Depends on:** WI-3.304, WI-3.316.
**Produces:** `core/src/metrics/host/c_api.cpp` (additions), `core/tests/metrics/test_alignment_override.cpp`.
**Interface:** `ovt_metrics_job_set_alignment`, `ovt_metrics_job_alignment` (§9.10).
**Steps:** 1. Expose `segments` in the alignment JSON. 2. Override entry point: records the fixed alignment and re-arms a job whose `run()` has returned, so the caller's cancel → set → run sequence re-runs with `temporal.mode = fixed`. 3. Test.
**Acceptance tests:** 1. Given a job cancelled during Scoring through its `ovt_Job`, When `ovt_metrics_job_set_alignment` is called and `ovt_metrics_job_run` is called again, Then the job re-runs from `Probing` with `temporal.mode = fixed`, `normalization_config.alignment == FixedOffset` and the export's `normalization.alignment.status == "fixed"`. 2. Given `realign_per_gop` and the WI-3.304 AT2 fixture, When `ovt_metrics_job_alignment` is read, Then `segments` is the JSON array above with the `(next_rap, previous − 3)` entry.
**Size:** S.
**Notes / pitfalls:** `set_alignment` is never called while `run()` is in flight (rule 4); the cancelled run joins its Scoring chunks before returning, and the job keeps its `jobs::Pool` across runs (accepted `spec-question` #2141).

### WI-4.310 — Python bindings for metrics
**Goal:** `ovt.metrics.run(spec: dict) -> MetricsResultSet`, `ovt.metrics.bd_rate(...)`, NumPy views of maps.
**Overlap:** superseded by WI-4.542 (Python metrics and BD-rate bindings); its acceptance test moves to WI-4.542. See chapter 16 §16.3.
**Depends on:** WI-3.316, WI-4.540 (superseded by WI-4.542).
**Produces:** none here (WI-4.542 owns `python/ovt/metrics.py`).
**Interface:** chapter 12 §12.4 Python API.
**Steps:** none (superseded).
**Acceptance tests:** 1. Given the Netflix pair, When `ovt.metrics.run(...)` executes, Then `['vmaf'].frames[0].values[0]` equals the CLI JSON and maps come back as `np.ndarray` float32 of shape `(blocks_h, blocks_w)` (executed under WI-4.542).
**Size:** M.
**Notes / pitfalls:** kept only so that references to WI-4.310 resolve; do not implement separately.

### WI-4.311 — CAMBI `eotf` default from the display model
**Goal:** When the `cambi` options give no `eotf`, the host sets it from the job's resolved `display_model` preset (`pq_*` → `pq`, `bt1886_100` → `bt1886`; `auto`, `hlg_1000` and `custom` none: only a named preset defaults `eotf`, because the stream transfer is not known when the options are built; with `auto` the default waits for WI-4.313, and a PQ or HLG reference scored without `eotf` gets `VQ-HDR-0005`, accepted `spec-question` #2145) before the options enter the canonical options JSON (§9.9.4 `run_id`), so `run_id` and `engine_options_json` hold the applied value; `enc_*` and `src_*` stay 1:1 libvmaf options with libvmaf's defaults (accepted spec-question #2143). This is the part of WI-4.307 step 2 that accepted `spec-question` #2111 moved here.
**Depends on:** WI-4.307.
**Produces:** `core/src/metrics/vmaf/cambi_maps.cpp` (extended), tests under `core/tests/metrics/`.
**Interface:** `cambi` options table §9.5.3; canonical options JSON of §6.7.1; `MetricsResult.normalization_config.engine_options_json`.
**Steps:** 1. The `eotf` default in `MetricJob` where it builds the `cambi` options (only for the id `cambi`, only when the caller left `eotf` out; an explicit `eotf` always wins; the plugin never sees the display model). 2. The defaulted key written into the metric's options before they enter the canonical options JSON and `engine_options_json`. 3. Tests and the cambi goldens. 4. `VQ-HDR-0005` (#2145), if the reference transfer is reachable after the pipeline's own first decode (no extra decode); if it is not, the warning goes to WI-4.313 and the PR body says so under Deviations.
**Acceptance tests:** 1. Given a job whose resolved preset is `pq_1000` and whose `cambi` options give no `eotf`, When it runs, Then libvmaf receives `eotf=pq`, and `engine_options_json` and the canonical options JSON contain it. 2. Given an explicit `eotf=bt1886` under a PQ preset, When the job runs, Then `bt1886` is used and the `run_id` equals that of the same job before WI-4.311. 3. Given a job without a `display_model` (or with an `hlg_1000` or `custom` preset), When it runs, Then its canonical options JSON and `run_id` are unchanged from WI-4.307. 4. Given `display_model.preset = auto`, a PQ reference and `cambi` options without `eotf`, When the job runs, Then libvmaf's `bt1886` is used, the options and `run_id` are unchanged, and `VQ-HDR-0005` is reported once with `smpte2084` (or the test is WI-4.313's when the transfer is not reachable here).
**Size:** S.
**Notes / pitfalls:** PQ jobs without `eotf` score with `pq` from this WI on; the PR states it and runs the cambi goldens, and a changed committed golden must be shown to come from the `eotf` default and nothing else. No key other than `eotf` is added to the caller's options. `run_id` holds no engine or kernel version until WI-4.312 (accepted `spec-question` #2144).

### WI-4.312 — `run_id` keyed by engine versions (#2144)
**Goal:** compute `run_id` per chapter 06 §6.7.1 (the canonical `{dist, engines, ref, spec}` document, SHA-256, 16 lowercase hex digits) and use it for `metrics/<run_id>.fm.zst` and the default `map_dir`, so a score-changing engine change gives a new key (accepted `spec-question` #2144, Fable reviewer).
**Depends on:** WI-3.321, WI-3.312.
**Produces:** `core/src/metrics/host/run_id.{h,cpp}` (`std::string run_id(const JobSpec&, ref_hash, dist_hashes, engines)`), the engine collection in `MetricJob`, `core/tests/metrics/test_run_id.cpp`.
**Interface:** chapter 06 §6.7.1 `metrics/` entry (the definition); §9.9.4 (the default `map_dir`); §9.4.1 (the engine strings). No public header or schema change.
**Steps:** 1. Canonical document and hash. 2. Engine strings before Probing. 3. Wire the default `map_dir` and the `.fm.zst` name. 4. Tests.
**Acceptance tests:** 1. Given the same spec and streams, When `run_id` is computed twice, and with the files copied to another directory and `threads` 1 vs 8, Then the ids are equal. 2. Given one engine string changed (e.g. `libvmaf 3.0.0` → `3.0.1`), When `run_id` is computed, Then the id differs; Given `ref_raw_format` changed, Then the id differs. 3. Given the engines in another order, When `run_id` is computed, Then the id is equal (sorted). 4. Given a fixed document, When `run_id` is computed, Then it equals a committed 16-hex value (cross-platform determinism, chapter 00 §0.7.5).
**Size:** S.
**Notes / pitfalls:** no merged code computes `run_id` or writes `metrics/<run_id>.fm.zst` or the default `map_dir` today, so nothing is migrated; `reports/metrics.fb.zst` through `ovt_cache_put_report` is keyed by the cache entry and unaffected.

### WI-4.313 — CAMBI `eotf` default under `display_model.preset = auto` (#2145)
**Goal:** resolve the `auto` display preset from the reference's first decoded picture before the `cambi` options are built, so the §9.5.3 `eotf` default also applies under `auto` (PQ → `pq`; HLG, SDR and unknown none), at the cost of an extra decode; this changes `run_id` and the scores of every PQ `cambi` job without `eotf` under `auto` (accepted `spec-questions` #2143 and #2145, Reviewer C).
**Depends on:** WI-4.311, WI-4.312.
**Produces:** the first-picture transfer probe in `MetricJob` ahead of the options build, `VQ-HDR-0005` when WI-4.311 could not reach the transfer, tests under `core/tests/metrics/`.
**Interface:** §9.5.3 `cambi` row; §9.9.4 `run_id`; §9.11.4 `VQ-HDR-0005`.
**Steps:** 1. Decode the reference's first picture ahead of the options build and resolve `auto`. 2. Apply the WI-4.311 default from the resolved preset. 3. `VQ-HDR-0005` if WI-4.311 left it here. 4. Tests and the cambi goldens.
**Acceptance tests:** 1. Given `display_model.preset = auto`, a PQ reference and `cambi` options without `eotf`, When the job runs, Then libvmaf receives `eotf=pq`, `engine_options_json` and the canonical options JSON contain it, and `run_id` differs from WI-4.311's for the same job. 2. Given `auto` and an SDR (BT.709) reference, When the job runs, Then no `eotf` is added and `run_id` is unchanged from WI-4.311. 3. Given an explicit `eotf` under `auto`, When the job runs, Then it is passed as given and no `VQ-HDR-0005` is reported.
**Size:** S.
**Notes / pitfalls:** the PR states the behaviour change and runs the cambi goldens; an explicit `eotf` always wins and the plugin never sees the display model.

---

## 9.13 Glossary additions

### Glossary additions (chapter 9)

Every term this chapter uses is defined in chapter 2 (Glossary). The entries below add chapter-specific detail that chapter 2 does not carry; entries that merely repeated chapter 2 were removed.

* **Alignment (temporal / spatial)** — determining the frame offset (and optional pixel shift) between the distorted and reference streams before pairing frames; reported with a confidence.
* **APSNR** — "average PSNR" computed from the *mean MSE over all frames* (`10·log10(peak²/mean MSE)`), as used in the AOM CTC; differs from the mean of per-frame PSNR.
* **BD-rate / BD-PSNR (Bjøntegaard delta)** — percentage bitrate difference (or metric difference) between two RD curves over their overlapping quality (or rate) range, computed by integrating interpolated curves (VCEG-M33 cubic; JCT-VC/JVET PCHIP; Akima).
* **Block map / MapBlob** — a per-frame grid of metric values, one per B×B block of luma samples (`U8`/`U16`/`F32` in memory per chapter 06 `MapBlob.sample_type`; exported as float32 with the 32-byte `OVTMAP01` header).
* **CAMBI** — Contrast-Aware Multiscale Banding Index (Netflix, in libvmaf), a banding detector with optional heatmaps.
* **Code value (domain)** — the integer sample values as stored in the stream (Y'CbCr, 8–16 bit); the default metric domain (what encoders optimise).
* **Confidence (alignment)** — margin between the best and second-best NCC alignment scores; below `min_confidence` the result is flagged.
* **Display model** — the assumed display (EOTF, peak and black luminance, HLG system gamma) needed to convert code values into absolute light; presets `pq_1000`, `pq_4000`, `pq_10000`, `hlg_1000`, `bt1886_100`.
* **ΔE-ITP** — colour-difference metric of ITU-R BT.2124 in the ICtCp space (T = 0.5·Ct), scaled by 720.
* **Full-reference / no-reference metric** — a metric comparing distorted to reference frames (PSNR, SSIM, VMAF) vs one scoring the distorted video alone (UVQ, CAMBI in NR mode, SI/TI).
* **Harmonic mean (libvmaf)** — `n / Σ 1/(v_i+1) − 1`; penalises low frames.
* **Highway** — Google's portable SIMD library (Apache-2.0) used for OVT's kernels with runtime dispatch (SSE4/AVX2/AVX-512/NEON).
* **ICtCp** — BT.2100 colour representation (intensity, tritan, protan axes) built from PQ-encoded LMS.
* **Identity (metric)** — fraction of identical samples; the lossless check.
* **JVET-weighted PSNR** — `(6·PSNR_Y + PSNR_U + PSNR_V)/8`.
* **libvmaf** — Netflix's VMAF library (BSD-2-Clause-Patent) hosting VMAF models and the PSNR/PSNR-HVS/SSIM/MS-SSIM/CIEDE2000/CAMBI features.
* **Linear light (domain)** — display-referred absolute luminance per channel (cd/m²) after the display model's EOTF/OOTF.
* **MetricJob** — the object that runs one comparison through probing, alignment, normalisation, scoring and pooling.
* **MOS** — mean opinion score (1–5); UVQ predicts it.
* **MS-SSIM** — multi-scale SSIM (5 scales, Wang 2003 weights).
* **NCC** — normalised cross-correlation of two mean-removed signatures; the alignment score.
* **Normalisation stage** — the fixed pipeline `crop → scale → chroma_upsample → bit_depth → range → colour → domain → temporal` with a declarative, recorded `NormalizationConfig`.
* **ONNX Runtime (ORT)** — Microsoft's inference engine (MIT) used to run exported UVQ models with CoreML/XNNPACK/CPU execution providers (NNAPI only on request, API < 35).
* **Pooling** — reducing per-frame scores to mean, harmonic mean, min, p1, p5, std, and per-scene/per-frame-type groups.
* **PU21** — perceptually uniform encoding of absolute luminance (Mantiuk & Azimi 2021; `banding_glare` variant) enabling PU-PSNR/PU-SSIM on HDR content.
* **PSNR-HVS(-M)** — DCT-domain PSNR with contrast-sensitivity weighting (and masking), from Daala tools, available in libvmaf.
* **RdPoint / RD curve** — a (`bitrate_kbps`, `quality`, `label`) triple and a sorted `[RdPoint]` vector of them for one encoder configuration (chapter 06 §6.5).
* **Scene cut (scdet)** — frame where `min(mafd, |Δmafd|) ≥ 10`, with `mafd` = mean absolute frame difference of the luma plane (all planes for planar RGB) as a percentage of full scale (`sad·100/N/2^b`, `N` = sample count of the summed planes), exactly as FFmpeg `vf_scdet.c` computes it (§9.8.2, #850).
* **Sidecar (metric)** — an out-of-process metric implementation speaking the JSON Lines + shared-memory protocol of §9.7 (Python research metrics).
* **Signature (alignment)** — 32×18 area-downscaled, mean-removed luma thumbnail of a frame.
* **SI / TI** — ITU-T P.910 spatial (Sobel std) and temporal (frame-difference std) information; 2008 and 2023 definitions.
* **SSIM (Gaussian) / SSIM x264** — Wang et al. 11×11 σ=1.5 SSIM vs the fast variant printed by x264/x265 (4×4 integer sums combined into 8×8 windows stepping by 4; §9.4.4). libvpx's `tiny_ssim` and libaom's `--psnr` SSIM are related but not identical kernels.
* **UVQ** — Google's Universal Video Quality no-reference model for UGC (ContentNet, CompressionNet, DistortionNet, AggregationNet), Apache-2.0.
* **VMAF / VMAF-NEG / bootstrapped VMAF** — Netflix's fused quality model (VIF, ADM, motion); NEG clamps enhancement gain; bootstrapped (`vmaf_b`) gives confidence intervals.
* **Working domain** — the representation a metric plugin requests (`code_value`, `linear_light`, `pu21`, `ictcp`, `model_rgb`); the normaliser delivers each pair once per domain.
* **wPSNR** — luma-level-weighted PSNR of the JVET HDR CTC (weights `2^(clamp(0.015·Y10 − 7.5, −3, 6)/3)`).
* **XPSNR** — extended PSNR (Fraunhofer HHI) weighting block SSE by spatial/temporal activity; LGPL source, no patent grant.
* **zimg** — the z.lib image scaling/colour library used for resizing, chroma siting, range and matrix/transfer/primaries conversion.
