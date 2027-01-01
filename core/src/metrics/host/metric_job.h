// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::metrics::MetricJob: one comparison and its state machine (chapter 9 §9.2.3; WI-3.300 step 4).
// Internal header of the metrics module (not installed). The declarations follow §9.2.3; AlignmentReport is
// §9.3.1's. Additions, recorded in the WI-3.300 PR: state(), status() and the `message` of a terminal event.
//
// run() walks Created → Probing → Aligning → Scoring → Pooling → Done, emitting a JobEvent per transition (and one
// per scored pair in Scoring) and checking cancellation before every state and every pair (WI-3.300, WI-3.321):
//  - Probing validates the request (NormalizationConfig resolved, every metric id registered, full-reference metrics
//    given a reference) and opens both inputs through a FrameSource (coded_frame_source.h: the software decoder, or
//    the raw / Y4M reader);
//  - Aligning runs crop detection, the §9.3.1 offset search (with drift and per-GOP re-alignment) and the §9.3.2
//    spatial search as configured (align_inputs.h), then pairs the frames (§9.3.3, §9.3.4) and applies JobSpec.frames
//    and subsample;
//  - Scoring splits the pairs into ceil(pairs / 240) chunks scored in parallel (chunked_scoring.h, pass 92), each
//    with score_loop.h; the host combines the sequence scores of psnr, identity and si_ti (sequence_combine.h) and
//    keeps every map in the job's MapStore under its pair key (job_maps.h, map_store.h; WI-3.316). Pooling fills the
//    fixed §9.8.1 statistics and the MetricsResult fields, MetricsResult.maps included.
// A job without metrics opens nothing and ends in Done with no results.
// set_alignment() (WI-4.309, §9.10 item 2, #2141) is the manual override: it records a fixed alignment and, when the
// job has ended, puts it back into Created, so that the next run() runs from Probing with temporal.mode = fixed. The
// GUI's cancel-and-re-run is the caller's sequence: ovt_job_cancel → run() returns Cancelled → set_alignment → run().

#ifndef OVT_SRC_METRICS_HOST_METRIC_JOB_H
#define OVT_SRC_METRICS_HOST_METRIC_JOB_H

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <flatbuffers/flatbuffers.h>
#include <nlohmann/json_fwd.hpp>

#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

struct ClampCounts;
class MapStore;
class FrameSource;
class PluginRegistry;
struct MetricPlugin;
struct NormalizeConfig;
struct FramePlanes;
struct PairingPlan;
struct ScoredMetric;
class NormalizationPipeline;
struct NormalizationTableInput;

enum class JobState : uint8_t { Created, Probing, Aligning, Scoring, Pooling, Done, Failed, Cancelled };

// "Created", "Probing", ... as the JobEvent JSON spells them.
[[nodiscard]] std::string_view job_state_name(JobState s) noexcept;

struct MetricRequest {
  std::string id;
  std::string options_json = "{}";
};

struct JobSpec {
  std::optional<std::string> ref_path;  // required for FullReference ids
  std::string dist_path;
  // §9.2.3 (WI-3.322, Spec rc123 (#1389)): `WxH:pix_fmt[:fps]` of a headerless raw input; unset = the Y4M header,
  // the §8.6.6 sidecar or the heuristics decide.
  std::optional<std::string> ref_raw_format;
  std::optional<std::string> dist_raw_format;
  int ref_track = 0;
  int dist_track = 0;
  std::vector<MetricRequest> metrics;
  std::string normalization_json = "{}";  // NormalizationConfig (§9.2.4); "{}" = defaults
  int threads = 0;                        // 0 = hardware_concurrency()
  int subsample = 1;                      // score every Nth frame pair (1 = all)
  std::optional<int> frame_begin;         // display indices [begin, end) on the reference
  std::optional<int> frame_end;
  // Where the MapStore spills maps over its budget (§9.9.4 layout below it); empty = the §9.9.4 default
  // `<cache>/metrics/<run_id>/maps/`, or in-memory only when no cache root resolves (WI-3.316).
  std::string map_dir;
  // §9.8.3 `--group-by` selection: pool::kGroupByType | kGroupByTid | kGroupByScene bits (grouping.h); 0 = no
  // MetricsReport.groups rows (WI-3.312, Spec rc130 (#1621) 3a).
  uint32_t group_by = 0;
};

struct JobEvent {
  JobState state = JobState::Created;
  uint32_t frames_done = 0;
  uint32_t frames_total = 0;
  double eta_seconds = -1.0;  // -1 = unknown
  std::string message;        // empty, the failure reason for Failed, or a note on the state (Scoring)
};

// The JobEvent as the C API's event_json (ovt/metrics.h): keys sorted, no whitespace.
[[nodiscard]] std::string job_event_json(const JobEvent& e);

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
};

struct AlignmentReport {         // §9.3.1; serialised into normalization.alignment
  std::string status = "fixed";  // "ok" | "low_confidence" | "undetermined" | "fixed"
  int offset_frames = 0;
  double drift_per_1000 = 0.0;
  double confidence = 0.0;
  double best_score = 0.0;
  double second_score = 0.0;
  int shift_x = 0, shift_y = 0;  // spatial (§9.3.2)
  Rect ref_crop_detected, dist_crop_detected;
  std::vector<std::pair<int, int>> segments;  // (ref_rap_display_index, offset) when realign_per_gop
  uint32_t ref_frames = 0, dist_frames = 0, paired_frames = 0, skipped_ref_frames = 0, skipped_dist_frames = 0;
};

// The ovt_metrics_job_alignment() document: {"confidence":..,"offset_frames":..,"segments":[{"offset_frames":..,
// "ref_frame":..},..],"shift_x":..,"shift_y":..,"status":".."} with sorted keys. `segments` reflects
// AlignmentReport::segments in order (empty when realign_per_gop is off or the mode is fixed; WI-4.309, #2141).
[[nodiscard]] std::string alignment_json(const AlignmentReport& r);

// The manual alignment override (§9.3.1 step 8 through the API; WI-4.309): temporal.mode = fixed with this offset,
// spatial.mode = none with this shift.
struct AlignmentOverride {
  int offset_frames = 0;
  int shift_x = 0;
  int shift_y = 0;
};

// `normalization_json` with `override` written in (temporal.mode/offset_frames, spatial.mode/shift_x/shift_y).
// Text that is not a JSON object is returned unchanged, so that the resolver reports it.
[[nodiscard]] std::string apply_alignment_override(const std::string& normalization_json,
                                                   const AlignmentOverride& override);

class MetricJob {
 public:
  using EventFn = std::function<void(const JobEvent&)>;

  // `registry` is the metric registry Probing validates against (PluginRegistry::instance() for the C API).
  // Never fails: an invalid spec is reported by run(). `on_event` may be empty.
  static std::unique_ptr<MetricJob> create(const JobSpec& spec, jobs::Pool& pool, EventFn on_event,
                                           PluginRegistry& registry);

  ~MetricJob();
  MetricJob(const MetricJob&) = delete;
  MetricJob& operator=(const MetricJob&) = delete;
  MetricJob(MetricJob&&) = delete;
  MetricJob& operator=(MetricJob&&) = delete;

  // Blocking; call from a job thread. `cancel` (nullable) ends the job with OVT_E_CANCELLED. A job runs once per
  // arming: a second call returns OVT_E_INVALID_ARG without changing the state, until set_alignment() re-arms the job
  // after it ended.
  ovt_status run(ovt_Job* cancel);

  // The manual override of §9.10 item 2 (WI-4.309; ruling on #2141): records temporal.mode = fixed / offset_frames and
  // spatial.mode = none / shift_x, shift_y, which Probing writes into the normalisation, and reports them as the
  // alignment() until then. Valid in Created and once run() has returned (Done, Failed, Cancelled): then the run state
  // is cleared and the job is back in Created, so that one more run() is accepted; results() is empty again until that
  // run is Done. Never while run() is in flight (§12.3.1 rule 4: the caller cancels through the ovt_Job, waits for
  // run() to return, then calls this). A later call replaces an earlier override. Never fails.
  void set_alignment(int offset_frames, int shift_x, int shift_y) noexcept;

  // One MetricsResult per MetricRequest (FlatBuffers object API; the C API packs them into the MetricsReport
  // without unpacking, which the clang analyzer cannot follow through the generated UnPack); filled when
  // state() == Done.
  [[nodiscard]] const std::vector<ovt::fb::MetricsResultT>& results() const noexcept;
  [[nodiscard]] const AlignmentReport& alignment() const noexcept;
  // The MetricsReport.groups rows of JobSpec.group_by (§9.8.3, grouping.h; WI-3.312, Spec rc130 (#1621) 3a):
  // type and tid rows need the distorted input's StreamIndex, scene rows the §9.8.2 segments. Empty when
  // group_by is 0 or nothing matched; filled when state() == Done.
  [[nodiscard]] const std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>>& groups() const noexcept;

  // The map blobs (.ovtmap images, §9.4.7) the kernels wrote in Scoring, keyed by their pair key
  // "<metric_id>/<component>/<pair_index:06>/<B>" (WI-3.321c), in the job's MapStore (WI-3.316): resident up to the
  // store's budget, spilled below spill_dir() beyond it, read back by get(). Empty before Scoring.
  [[nodiscard]] const MapStore& maps() const noexcept;
  // The §6.7.1 run_id (16 lowercase hex digits; WI-4.312), set when Scoring starts; empty before.
  [[nodiscard]] const std::string& run_id() const noexcept { return run_id_; }
  [[nodiscard]] JobState state() const noexcept;
  // The status run() returned (OVT_OK before run()).
  [[nodiscard]] ovt_status status() const noexcept;
  [[nodiscard]] const JobSpec& spec() const noexcept;
  // The resolved NormalizationConfig in canonical form; empty before Probing.
  [[nodiscard]] const std::string& normalization() const noexcept;
  // The working domains the job's metrics declare (bit 1 << OVT_METRIC_DOMAIN_* per descriptor.domain), set in
  // Probing: the scoring loop passes it as NormalizeConfig::domains (§9.2.4 step 7, WI-3.303b). 0 before Probing.
  [[nodiscard]] uint32_t domains() const noexcept { return domains_; }

  // The normalised planes of the scored pair whose reference display index (the distorted one without a reference,
  // §9.4.7) is `display_index`, in working domain `domain` (OVT_METRIC_DOMAIN_*), as the kernels saw them (§9.10
  // item 5; WI-3.316b, planes_for_frame.cpp): the normaliser of the run is re-created from the job's resolved
  // configuration and run for that one pair. Valid once state() == Done; OVT_E_INVALID_ARG before, for a domain
  // above OVT_METRIC_DOMAIN_MODEL_RGB or an index that is not a scored pair. Reads the pair again from the inputs
  // (they are reopened when the run released them), so the call takes a decode, not a lookup.
  [[nodiscard]] Result<FramePlanes> planes_for_frame(uint32_t display_index, uint8_t domain);

 private:
  MetricJob(JobSpec spec, jobs::Pool& pool, EventFn on_event, PluginRegistry& registry);
  void transition(JobState to, std::string message = {});
  [[nodiscard]] ovt_status fail(ovt_status st, std::string message);
  [[nodiscard]] static bool cancelled(const ovt_Job* cancel) noexcept;
  // Clears everything a run produced (inputs, pairs, results, maps, diagnostics, alignment) and returns the job to
  // Created (set_alignment() after a terminal state).
  void reset_run_state();
  [[nodiscard]] ovt_status probe();
  [[nodiscard]] ovt_status open_inputs(ovt_Job* cancel);
  [[nodiscard]] ovt_status align(ovt_Job* cancel, nlohmann::json& resolved);
  [[nodiscard]] ovt_status plan_pairs(const NormalizeConfig& cfg);
  [[nodiscard]] ovt_status pair_with_reference(const NormalizeConfig& cfg);
  void report_assumed_rate(const char* side, const FrameSource& src);
  void report_clamped(const ClampCounts& counts);
  [[nodiscard]] NormalizationTableInput table_input(const nlohmann::json& resolved,
                                                    const std::optional<NormalizationPipeline>& pipeline,
                                                    const ScoredMetric& m) const;
  [[nodiscard]] ovt_status score(ovt_Job* cancel, const NormalizeConfig& cfg, std::vector<ScoredMetric>& scored,
                                 std::optional<NormalizationPipeline>& pipeline);
  [[nodiscard]] Result<std::pair<std::unique_ptr<FrameSource>, std::unique_ptr<FrameSource>>> open_chunk_sources(
      ovt_Job* cancel) const;
  void add_diagnostic(ovt::fb::Severity severity, std::string code, std::string message);
  [[nodiscard]] static std::string engine_of(const MetricPlugin& plugin);
  void build_results(std::vector<ScoredMetric>& scored, std::optional<NormalizationPipeline>& pipeline,
                     nlohmann::json& resolved);
  // The MapBlob descriptors (§6.5) of every map of metric `r` in the store (WI-3.316).
  void describe_maps(ovt::fb::MetricsResultT& r) const;
  // JobSpec.map_dir, or the §9.9.4 default; empty when no cache root resolves.
  [[nodiscard]] std::string resolve_map_dir() const;
  // The §6.7.1 run_id of this job (WI-4.312), from the options the kernels receive and the engine strings.
  [[nodiscard]] std::string compute_run_id(const std::vector<ScoredMetric>& scored) const;
  [[nodiscard]] ovt_status walk_without_metrics(ovt_Job* cancel);
  [[nodiscard]] ovt_status cancel_now();

  JobSpec spec_;
  jobs::Pool& pool_;
  EventFn on_event_;
  PluginRegistry& registry_;
  JobState state_ = JobState::Created;
  ovt_status status_ = OVT_OK;
  bool started_ = false;
  std::optional<AlignmentOverride> override_;  // set_alignment(), applied by probe() (WI-4.309)
  std::string normalization_;
  AlignmentReport alignment_;
  uint32_t domains_ = 0;
  std::vector<ovt::fb::MetricsResultT> results_;
  std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>> groups_;
  // Run state (WI-3.321): the opened inputs, the frame pairs to score and the job's diagnostics.
  std::unique_ptr<FrameSource> ref_, dist_;
  std::unique_ptr<PairingPlan> plan_;
  std::vector<std::pair<uint32_t, uint32_t>> pairs_;
  std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> scenes_;  // §9.8.2, filled after Scoring
  std::vector<uint8_t> ref_hash_, dist_hash_;                    // §6.2.8 source_hash of each input file
  std::string run_id_;                                           // §6.7.1, computed once in Scoring (WI-4.312)
  std::unique_ptr<MapStore> maps_;                               // §9.4.7, by pair key (WI-3.316)
  std::unique_ptr<NormalizeConfig> cfg_;                         // the run's pipeline configuration (WI-3.316b)
  std::vector<std::unique_ptr<ovt::fb::DiagnosticT>> diagnostics_;
};

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_HOST_METRIC_JOB_H
