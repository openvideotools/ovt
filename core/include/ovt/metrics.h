// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
/**
 * @file ovt/metrics.h
 * @brief Video quality metrics: descriptor listing and the metrics job (chapter 9 §9.10, chapter 12 §12.3.13).
 *
 * WI-3.300 skeleton: the declarations below are final. Their definitions land with the split parts of the
 * work item (§16.2.6): ovt_metrics_list_descriptors with WI-3.300b (the plugin registry) and the
 * ovt_metrics_job_* functions with WI-3.300c (the job state machine). The job runs its state machine
 * (§9.2.3) and validates its inputs, but no metric is scored before the normalisation (WI-3.301) and
 * kernel (WI-3.306) work items land. WI-1.511 adds the public-layout structs ovt_MapView, ovt_PlanePair and
 * ovt_BdResult. The remaining §9.10 entry points are declared, and added to core/ovt_core.map, by the work items
 * that implement them, so that no header declares a symbol the library does not export: ovt_metrics_push /
 * ovt_metrics_finish (WI-3.533); ovt_metrics_bd and ovt_bdrate (WI-3.313, WI-3.531). WI-4.309 added
 * ovt_metrics_job_set_alignment. WI-3.312 added ovt_metrics_export_csv and ovt_metrics_export_fb, WI-3.312b
 * ovt_metrics_export_json
 * (#1621 ruling 1: in this header, not a header of their own) and WI-3.310a ovt_metrics_export_vmaf_json (#2107).
 * WI-3.316 added ovt_metrics_map and the layout of ovt_MapBlobHeader; WI-3.316b added ovt_metrics_job_planes and gave
 * ovt_PlanePair its three-plane shape (#2032 ruling 5).
 *
 * Threading (§12.3.1 rule 4): an ovt_MetricsJob handle is not thread-safe; ovt_metrics_job_run blocks and is
 * called from a worker thread; the event callback runs on that thread.
 */
#ifndef OVT_METRICS_H
#define OVT_METRICS_H

#include <stddef.h> /* NOLINT(modernize-deprecated-headers): a C11 header */
#include <stdint.h> /* NOLINT(modernize-deprecated-headers): a C11 header */

#include "ovt/decode.h"
#include "ovt/jobs.h"
#include "ovt/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One comparison: one reference (nullable for no-reference metrics) × one distorted stream × metrics × models
 *  (§12.3.13, #1621 3d, rc127: the CLI loops one job per distorted path, WI-3.530). */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_MetricsJob ovt_MetricsJob;

/**
 * Job event callback (§9.2.3 JobEvent as JSON). @p event_json is
 * `{"eta_seconds":-1.0,"frames_done":0,"frames_total":0,"message":"","state":"Probing"}` with the keys in
 * that (sorted) order; `state` is one of Created, Probing, Aligning, Scoring, Pooling, Done, Failed,
 * Cancelled. Called on the thread that runs ovt_metrics_job_run, at most 10 times per second plus once per
 * state change; the string is owned by the library and valid only during the call. MUST NOT throw and MUST
 * NOT call back into the job.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef void (*ovt_MetricsEventFn)(const char* event_json, void* user);

/**
 * Lists every registered metric (built-in, plugin; sidecars from WI-4.304) as a JSON array of
 * ovt.fb.MetricDescriptor objects (core/schema/ovt_metrics.fbs field names, schema order, enum values as
 * names), sorted by id. Plugins are loaded on the first call from the plugin search path (§12.3.11 and
 * `$OVT_METRIC_PATH`). *out_descriptors_json is caller-owned (§12.3.1 rule 3a), NUL-terminated after
 * `size` bytes, and released with ovt_buffer_free(). OVT_E_INVALID_ARG when @p out_descriptors_json is NULL.
 */
OVT_API ovt_status ovt_metrics_list_descriptors(ovt_Buffer* out_descriptors_json) OVT_NOEXCEPT;

/**
 * Creates a job from a MetricsJobSpec JSON object (§12.3.13):
 * @code
 * {"reference": "<path>", "distorted": ["<path>"], "metrics": [{"id": "psnr", "options": {...}}, "ssim"],
 *  "normalize": {NormalizationConfig, §9.2.4}, "align": "auto" | <int> | "none", "maps": false,
 *  "subsample": 1, "max_frames": 0, "frames": "0-299", "threads": 0, "group_by": ["type", "tid", "scene"]}
 * @endcode
 * `group_by` (WI-3.312, #1621 3a, rc127) selects the §9.8.3 pooled rows of MetricsReport.groups:
 * `scene` rows always, `type` and `tid` rows only when the distorted input has a StreamIndex.
 * Parsed strictly: an unknown key, a wrong type or an invalid NormalizationConfig is OVT_E_INVALID_ARG, and the
 * message naming the offending path is logged (ovt/log.h, module "metrics"). @p on_event (nullable) and
 * @p user are not owned by the
 * library and must stay valid until ovt_metrics_job_release(). On success *out_job is owned by the caller and
 * released with ovt_metrics_job_release(). OVT_E_UNSUPPORTED for more than one distorted stream (one job per
 * stream; the CLI loops, WI-3.530).
 */
OVT_API ovt_status ovt_metrics_job_create(const char* spec_json, ovt_MetricsEventFn on_event, void* user,
                                          ovt_MetricsJob** out_job) OVT_NOEXCEPT;

/**
 * Runs the job to completion: Probing, Aligning, Scoring, Pooling, Done (§9.2.3), emitting one event per
 * transition. Blocking; call from a worker thread. @p cancel (nullable) is checked at least every 50 ms and
 * ends the job with OVT_E_CANCELLED. Returns OVT_E_INVALID_ARG for an unknown metric id or a full-reference
 * metric without a reference (VQ-JOB-0002, VQ-JOB-0003), and, in this skeleton, OVT_E_UNSUPPORTED once a
 * metric would have to be scored. A job runs once per arming: a second call is OVT_E_INVALID_ARG until
 * ovt_metrics_job_set_alignment() re-arms the job after it ended (WI-4.309).
 */
OVT_API ovt_status ovt_metrics_job_run(ovt_MetricsJob* job, ovt_Job* cancel) OVT_NOEXCEPT;

/**
 * The results as a size-prefixed ovt.fb.MetricsReport FlatBuffer with file identifier "OVTR" (§9.9.3), one
 * MetricsResult per requested metric, the `group_by` rows in `groups` and the JobSpec text as given in `spec_json`
 * (WI-3.312, #1621 3a/3b, rc127). Valid once the job is Done; OVT_E_INVALID_ARG before. *out_report_fb is
 * caller-owned and released with ovt_buffer_free().
 */
OVT_API ovt_status ovt_metrics_job_results(const ovt_MetricsJob* job, ovt_Buffer* out_report_fb) OVT_NOEXCEPT;

/**
 * The alignment found so far as JSON `{"confidence":c,"offset_frames":o,"segments":[{"offset_frames":o1,
 * "ref_frame":r1},...],"shift_x":x,"shift_y":y,"status":"..."}` (§9.3.1 AlignmentReport; keys sorted). `segments`
 * reflects the per-GOP re-alignment (§9.3.1 step 7; WI-4.309): `(0, offset_frames)` first, then one entry per
 * reference RAP (display index) at which the offset changed; an empty array when `temporal.realign_per_gop` is off
 * or the mode is fixed. The same object is `normalization.alignment` of every result (§9.2.4). Meaningful once the
 * Aligning state has completed; before that it reports the configured fixed offset with status "fixed".
 * *out_alignment_json is caller-owned, NUL-terminated after `size` bytes, and released with ovt_buffer_free().
 */
OVT_API ovt_status ovt_metrics_job_alignment(const ovt_MetricsJob* job, ovt_Buffer* out_alignment_json) OVT_NOEXCEPT;

/**
 * The manual alignment override of §9.10 item 2 (WI-4.309, ruling on #2141; `--align N` of §9.3.1 step 8 through the
 * API): records `temporal.mode = "fixed"`, `temporal.offset_frames = offset_frames` (D9: distorted frame i
 * corresponds to reference frame i + offset_frames), `spatial.mode = "none"` and the given `shift_x`, `shift_y`
 * (§9.3.2 sign: dist(x + shift_x, y + shift_y) matches ref(x, y)), which the next ovt_metrics_job_run() applies from
 * Probing on, so the results' `normalization.alignment` has `status == "fixed"`, `normalization_config.alignment` is
 * `FixedOffset` and no VQ-ALIGN-0001/0002/0004 is raised. Valid in Created (before the first run) and once
 * ovt_metrics_job_run() has returned (Done, Failed or Cancelled): the job is then put back into Created and one more
 * run is accepted; ovt_metrics_job_results() is OVT_E_INVALID_ARG again until that run is Done (the report buffer a
 * caller already holds stays valid: it is caller-owned), and ovt_metrics_job_alignment() reports the override until
 * the next Aligning. Never while ovt_metrics_job_run() is in flight (rule 4): the GUI's override flow is
 * ovt_job_cancel() on the run's `cancel`, wait for the run to return Cancelled (its Scoring chunks are joined first),
 * ovt_job_reset() or a fresh ovt_Job, this call, ovt_metrics_job_run() again on a worker; the job keeps its thread
 * pool across runs. A later call replaces an earlier override. OVT_E_INVALID_ARG only for a NULL job.
 */
OVT_API ovt_status ovt_metrics_job_set_alignment(ovt_MetricsJob* job, int offset_frames, int shift_x,
                                                 int shift_y) OVT_NOEXCEPT;

/** Releases a job created by ovt_metrics_job_create(). The job MUST NOT be running. NULL is ignored. */
OVT_API void ovt_metrics_job_release(ovt_MetricsJob* job) OVT_NOEXCEPT;

/*
 * Exporters over a finished MetricsReport buffer (chapter 9 §9.9; WI-3.312). Every function takes the bytes that
 * ovt_metrics_job_results() handed out: a size-prefixed MetricsReport with file identifier "OVTR" (§9.9.3); a plain
 * (not size-prefixed) MetricsReport buffer is accepted too. The bytes are verified first; a buffer that is not a
 * MetricsReport is OVT_E_CORRUPT. The functions read only their arguments and may run concurrently.
 */

/**
 * Writes the two CSV tables of §9.9.1 (RFC 4180, UTF-8 without BOM, CRLF line ends): `<base_path>_frames.csv`,
 * one row per (frame, metric, component) under the header
 * `decode_index,display_index,frame_type,temporal_id,pts_seconds,scene,metric,component,value,map_blob_id`, and
 * `<base_path>_summary.csv`, one row per (group, metric, component) under the header
 * `group,metric,component,count,mean,harmonic_mean,min,p1,p5,std,apsnr_or_sequence_value`, where `group` is `all`
 * for the whole result, followed by the MetricsReport.groups keys (`type:I`, `tid:1`, `scene:0`). Values are
 * `%.6f`, NaN is an empty field. Each file is written atomically: the bytes go to `<file>.tmp`, which is renamed
 * over `<file>` after a flush, so an interrupted export leaves at most the `.tmp` file and never a partial table.
 * @p report_fb (@p report_size bytes) and @p base_path are borrowed for the duration of the call.
 * OVT_E_INVALID_ARG for a NULL argument, OVT_E_CORRUPT when the bytes are not a MetricsReport, OVT_E_IO when a
 * file cannot be written.
 */
OVT_API ovt_status ovt_metrics_export_csv(const void* report_fb, size_t report_size,
                                          const char* base_path) OVT_NOEXCEPT;

/**
 * The `.ovtm` bytes of §9.9.3: the MetricsReport size-prefixed with file identifier "OVTR", zstd-compressed as one
 * frame when @p zstd_level is not 0 (1..22, the `.ovtm.zst` form; 0 writes the plain size-prefixed buffer). *@p out
 * is caller-owned and released with ovt_buffer_free(). @p report_fb is borrowed for the duration of the call.
 * OVT_E_INVALID_ARG for a NULL argument or a level outside 0..22, OVT_E_CORRUPT when the bytes are not a
 * MetricsReport.
 */
OVT_API ovt_status ovt_metrics_export_fb(const void* report_fb, size_t report_size, int zstd_level,
                                         ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * The JSON document of §9.9.2 (WI-3.312b): the FlatBuffers → JSON reflection of the MetricsReport (chapter 06
 * §6.8.1, keys in schema order, `spec_json` left out) wrapped with `ovt_metrics` (1), `engine_versions` ("ovt" from
 * MetricsReport.ovt_version plus one key per distinct MetricsResult.engine), `spec` (MetricsReport.spec_json
 * re-parsed; absent when the report carries none), `normalization` (results[0].normalization parsed; absent without
 * results) and `scenes` (`cuts`, `segments` and the spec's scene `threshold`/`source`; absent without scenes). NaN
 * and the infinities are written as null. The document validates against core/schema/metrics_report.schema.json.
 * @p pretty != 0 indents by two spaces and ends the text with a newline; 0 writes one line. *@p out is caller-owned,
 * NUL-terminated after `size` bytes, and released with ovt_buffer_free(). @p report_fb is borrowed for the duration
 * of the call. OVT_E_INVALID_ARG for a NULL argument, OVT_E_CORRUPT when the bytes are not a MetricsReport.
 */
OVT_API ovt_status ovt_metrics_export_json(const void* report_fb, size_t report_size, int pretty,
                                           ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * The libvmaf-compatible JSON document of chapter 9 §9.5.8 (WI-3.310a): the layout `vmaf --json` writes for
 * libvmaf 3.x (`version`, `fps`, `frames[].frameNum`, `frames[].metrics.{vmaf, psnr_y, ...}`, `pooled_metrics`
 * with `min`/`max`/`mean`/`harmonic_mean`, `aggregate_metrics`), numbers as `%.6f`, NaN and the infinities as null,
 * on one line without a trailing newline. Only the results the libvmaf host produced appear (MetricsResult.engine
 * starting with "libvmaf "; the models and features of §9.5.3 under libvmaf's key names); OVT's own kernels never
 * do. `frameNum` is the distorted display index, `fps` the reference frame rate the report recorded (null when
 * absent). One report describes one distorted stream, so a caller exports once per distorted input. *@p out is
 * caller-owned, NUL-terminated after `size` bytes, filled only on OVT_OK and released with ovt_buffer_free().
 * @p report_fb is borrowed for the duration of the call. OVT_E_INVALID_ARG for a NULL argument, OVT_E_CORRUPT when
 * the bytes are not a MetricsReport, OVT_E_UNSUPPORTED when the report holds no libvmaf result.
 */
OVT_API ovt_status ovt_metrics_export_vmaf_json(const void* report_fb, size_t report_size,
                                                ovt_Buffer* out) OVT_NOEXCEPT;

/**
 * Header of a per-frame quality map blob: the 32-byte little-endian `.ovtmap` header of chapter 9 §9.4.7 (WI-3.316).
 * It is a file layout, not a D4 struct: it carries no struct_size and never grows; a reader checks @c magic first.
 * The values that follow it are `blocks_w * blocks_h` float32, row-major, with NaN for a block that holds no data
 * (an edge block outside the picture, an SSIM block without a window centre).
 */
/* NOLINTBEGIN(modernize-avoid-c-arrays): a C11 header */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_MapBlobHeader {
  char magic[8];       /**< "OVTMAP01" (no terminator). */
  uint32_t blocks_w;   /**< ceil(W / B) over the (cropped) reference picture. */
  uint32_t blocks_h;   /**< ceil(H / B). */
  uint16_t block_size; /**< B in luma samples. */
  uint8_t component;   /**< 0 = Y, 1 = U, 2 = V, 3 = combined. */
  uint8_t value_kind;  /**< 0 = higher is better, 1 = lower is better. */
  float value_min;     /**< Lower end of the colour-map scaling range; NaN when unknown. */
  float value_max;     /**< Upper end of the colour-map scaling range; NaN when unknown. */
  uint32_t reserved;   /**< Zero. */
} ovt_MapBlobHeader;
/* NOLINTEND(modernize-avoid-c-arrays) */
/* The layout is the §9.4.7 file header, versioned by its magic (a future layout gets "OVTMAP02"), so it carries no
 * struct_size: a §12.3.1 rule-7 exception recorded in #2032 (spec pass 113). */
#ifdef __cplusplus
static_assert(sizeof(ovt_MapBlobHeader) == 32, "ovt_MapBlobHeader is the 32-byte .ovtmap header");
#else
_Static_assert(sizeof(ovt_MapBlobHeader) == 32, "ovt_MapBlobHeader is the 32-byte .ovtmap header");
#endif

/**
 * A per-frame quality map (§12.3.13; filled by ovt_metrics_map). Rule 7: the library sets struct_size; @c header
 * and @c values point into the storage buffer the call hands out and stay valid as long as it does.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_MapView {
  uint32_t struct_size;            /**< sizeof(ovt_MapView), set by the library. */
  const ovt_MapBlobHeader* header; /**< The §9.4.7 header. */
  const float* values;             /**< Row-major map values, header->blocks_w * header->blocks_h of them. */
} ovt_MapView;

/**
 * The per-block map stored under @p map_blob_id (a `FrameScore.map_blob_id`, or the same id with another component
 * in its second field, §9.4.7; a `MapBlob.blob_id` of `MetricsResult.maps`). The job's map store keeps every map of
 * the run, resident or spilled to `<cache>/metrics/<job_hash>/maps/` (§9.9.4), for the job handle's lifetime.
 * *@p out_storage receives the `.ovtmap` image (caller-owned, released with ovt_buffer_free()); @p out is filled
 * with struct_size, @c header pointing at the image's first byte and @c values at byte 32, both valid as long as the
 * storage buffer lives. Valid once the job is Done; OVT_E_INVALID_ARG before, for a NULL argument or an id the job
 * did not store (the last error names it); OVT_E_IO when a spilled map cannot be read back, OVT_E_CORRUPT when its
 * file no longer matches. Not thread-safe with another call on the same job (rule 4).
 */
OVT_API ovt_status ovt_metrics_map(const ovt_MetricsJob* job, const char* map_blob_id, ovt_MapView* out,
                                   ovt_Buffer* out_storage) OVT_NOEXCEPT;

/**
 * The normalised reference and distorted planes of one frame pair (§12.3.13; filled by ovt_metrics_job_planes).
 * Rule 7: the library sets struct_size. The embedded ovt_PlaneView is frozen (it cannot grow; rule 7). Every plane
 * lives in the storage buffer of the call. @c planes is 1 for 4:0:0 input in the code-value domain, else 3 (the
 * float domains are always three planes); ref[1..2] and dist[1..2] have NULL @c data when @c planes is 1, and
 * every ref[] has NULL @c data for a job without a reference. The layout per plane is the working domain's, as
 * ovt_MetricPlanes (ovt/abi/metric_v1.h) documents it: integer code values are 8-bit bytes or little-endian 16-bit
 * words (@c sample_bytes 1 or 2, @c is_signed 0); the float32 domains (linear light, PU21, ICtCp, model RGB) have
 * @c sample_bytes 4, @c bit_depth 32 and @c is_signed 1. @c plane is 0, 1, 2 and @c stage 0 (a reconstructed
 * picture).
 * This shape is the #2032 ruling 5 (spec pass 113), replacing the one-plane pair first drafted in §9.10.
 */
/* NOLINTBEGIN(modernize-avoid-c-arrays): a C11 header */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_PlanePair {
  uint32_t struct_size;  /**< sizeof(ovt_PlanePair), set by the library. */
  uint8_t planes;        /**< 1 or 3: how many of ref[] and dist[] are filled. */
  uint8_t reserved[3];   /**< Zero. */
  ovt_PlaneView ref[3];  /**< Reference planes Y, U, V (or R, G, B / I, Ct, Cp); data NULL when absent. */
  ovt_PlaneView dist[3]; /**< Distorted planes, same layout. */
} ovt_PlanePair;
/* NOLINTEND(modernize-avoid-c-arrays) */

/**
 * The normalised planes of one scored frame pair, as the kernels saw them (§9.10 item 5; chapter 9 §9.2.4): the
 * normaliser is re-run for the one pair whose reference display index is @p display_index (the distorted display
 * index in a job without a reference, §9.4.7), in the working domain @p domain (an ovt.fb.WorkingDomain value,
 * OVT_METRIC_DOMAIN_* of ovt/abi/metric_v1.h; any of the five, whether or not a metric of the job used it).
 * *@p out_storage receives every plane, tightly packed (caller-owned, released with ovt_buffer_free()); @p out is
 * filled with struct_size, @c planes and one ovt_PlaneView per plane pointing into that storage, valid as long as it
 * lives. Valid once the job is Done; OVT_E_INVALID_ARG before, for a NULL argument, a domain above
 * OVT_METRIC_DOMAIN_MODEL_RGB or a display index that is not a scored pair (the last error names it); the
 * normaliser's and the decoders' own statuses when the pair cannot be read or converted again. Decodes the pair
 * again (≤ 50 ms at 1080p for raw and Y4M input; a coded input decodes from its random access point). Not
 * thread-safe with another call on the same job (rule 4).
 */
OVT_API ovt_status ovt_metrics_job_planes(ovt_MetricsJob* job, uint32_t display_index, uint32_t domain,
                                          ovt_PlanePair* out, ovt_Buffer* out_storage) OVT_NOEXCEPT;

/**
 * Plain-C mirror of BdRateResult (chapter 06 §6.5; filled by ovt_bdrate, WI-3.531). Rule 7: the caller sets
 * struct_size to sizeof(ovt_BdResult) before the call. @c range_mode is a static string owned by the library;
 * @c anchor_name and @c test_name point into the caller's input strings; @c diagnostics is a caller-owned
 * DiagnosticList (rule 3a) released with ovt_buffer_free(), also when the call did not return OVT_OK.
 */
/* NOLINTNEXTLINE(modernize-use-using): a C11 header */
typedef struct ovt_BdResult {
  uint32_t struct_size;    /**< sizeof(ovt_BdResult), set by the caller. */
  double bd_rate_percent;  /**< BD-rate of the test curve against the anchor, in percent. */
  double bd_quality;       /**< BD-quality (the metric's unit). */
  double overlap_low;      /**< Lower end of the integration range (metric value). */
  double overlap_high;     /**< Upper end of the integration range. */
  double overlap_fraction; /**< Fraction of the anchor's range covered by both curves. */
  int interpolator;        /**< ovt.fb.Interpolator value used. */
  int log_base_bitrate;    /**< 1 when integrated over log10(bitrate). */
  const char* range_mode;  /**< "overlap" or "anchor"; static string. */
  const char* anchor_name; /**< The caller's anchor name. */
  const char* test_name;   /**< The caller's test name. */
  ovt_Buffer diagnostics;  /**< DiagnosticList (VQ-BD-0002..0004); caller-owned. */
} ovt_BdResult;

#ifdef __cplusplus
}
#endif

#endif /* OVT_METRICS_H */
