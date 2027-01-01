// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// MetricJob state machine (chapter 9 §9.2.3; WI-3.300 step 4). See metric_job.h for what this skeleton does.

#include "metrics/host/metric_job.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "index/source_hash.h"
#include "metrics/align/temporal.h"
#include "metrics/host/align_inputs.h"
#include "metrics/host/chunked_scoring.h"
#include "metrics/host/coded_frame_source.h"
#include "metrics/host/display_defaults.h"
#include "metrics/host/frame_source.h"
#include "metrics/host/job_maps.h"
#include "metrics/host/map_store.h"
#include "metrics/host/normalization_table.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/host/score_loop.h"
#include "metrics/host/sequence_combine.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"
#include "metrics/pool/grouping.h"
#include "metrics/pool/pooling.h"
#include "metrics/pool/scene_cut.h"
#include "metrics/vmaf/vmaf_host.h"
#include "ovt/cxx/cache/cache.hpp"
#include "ovt/cxx/cache/error.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/log.hpp"
#include "ovt/cxx/model/frame_rate.hpp"
#include "ovt_metrics_generated.h"

namespace ovt::metrics {

namespace {

// MetricsResult.*_source_hash (§9.2.3 "Fields the job fills"): the §6.2.8 source_hash of the input file. Probing has
// just opened the file, so a failure here leaves the hash empty instead of failing a job that can score.
std::vector<uint8_t> file_source_hash(const std::string& path) {
  try {
    const std::unique_ptr<ovt::io::RandomAccessFile> file = ovt::io::RandomAccessFile::open(path);
    const std::array<uint8_t, 32> h = ovt::index::source_hash(*file);
    return {h.begin(), h.end()};
  } catch (const ovt::io::IoError&) {
    return {};
  }
}
constexpr std::string_view kModule = "metrics";
// WI-4.313: true when a request is a `cambi` whose options a PQ preset would change, i.e. it has no `eotf`.
bool wants_cambi_eotf_default(const std::vector<MetricRequest>& requests) {
  DisplayModelConfig pq;
  pq.preset = "pq_1000";
  return std::any_of(requests.begin(), requests.end(), [&pq](const MetricRequest& r) {
    return with_display_model_defaults(r.id, r.options_json, pq) != r.options_json;
  });
}

// WI-4.313: the reference's transfer as the pipeline will read it (its first picture's, `colour.assume_unknown_as`
// for 2), read from a source pair of its own so the scoring sources start where they always did. nullopt when no
// picture can be read: the scoring run reports the real error.
std::optional<uint8_t> first_reference_transfer(FrameSource& source, uint32_t index, const AssumedColour& assumed) {
  const Result<SourcePicture> pic = source.picture(index);
  if (!pic) {
    return std::nullopt;
  }
  const uint8_t transfer = pic.value().view.color.transfer;
  return transfer == 2 ? assumed.transfer : transfer;
}

// WI-4.313: the display model the cambi `eotf` default reads. Under `auto` (and only when a cambi request has no
// `eotf`) only the reference stream is opened, the distorted one when the job has no reference (as the pipeline reads
// it), for its first picture's transfer.
DisplayModelConfig display_model_for_cambi(const JobSpec& spec, const std::vector<std::pair<uint32_t, uint32_t>>& pairs,
                                           const NormalizeConfig& cfg, ovt_Job* cancel) {
  if (cfg.display_model.preset != "auto" || pairs.empty() || !wants_cambi_eotf_default(spec.metrics)) {
    return cfg.display_model;
  }
  const bool has_ref = spec.ref_path.has_value();
  const auto source =
      has_ref ? open_frame_source(*spec.ref_path, spec.ref_track, spec.ref_raw_format.value_or(""), cancel)
              : open_frame_source(spec.dist_path, spec.dist_track, spec.dist_raw_format.value_or(""), cancel);
  if (!source) {
    return cfg.display_model;
  }
  const auto transfer = first_reference_transfer(*source.value(), has_ref ? pairs.front().first : pairs.front().second,
                                                 cfg.assume_unknown);
  return transfer ? display_model_for_defaults(cfg.display_model, *transfer) : cfg.display_model;
}

}  // namespace

std::string_view job_state_name(JobState s) noexcept {
  switch (s) {
    case JobState::Created:
      return "Created";
    case JobState::Probing:
      return "Probing";
    case JobState::Aligning:
      return "Aligning";
    case JobState::Scoring:
      return "Scoring";
    case JobState::Pooling:
      return "Pooling";
    case JobState::Done:
      return "Done";
    case JobState::Failed:
      return "Failed";
    case JobState::Cancelled:
      return "Cancelled";
  }
  return "Unknown";
}

std::string job_event_json(const JobEvent& e) {
  nlohmann::json j;  // std::map storage: keys come out sorted
  j["state"] = std::string(job_state_name(e.state));
  j["frames_done"] = e.frames_done;
  j["frames_total"] = e.frames_total;
  j["eta_seconds"] = e.eta_seconds;
  j["message"] = e.message;
  return j.dump();
}

std::string alignment_json(const AlignmentReport& r) {
  nlohmann::json j;
  j["status"] = r.status;
  j["offset_frames"] = r.offset_frames;
  j["confidence"] = r.confidence;
  j["shift_x"] = r.shift_x;
  j["shift_y"] = r.shift_y;
  // AlignmentReport.segments as objects, in order, always present (WI-4.309 step 1; ruling on #2141).
  j["segments"] = nlohmann::json::array();
  for (const auto& [ref_frame, offset] : r.segments) {
    j["segments"].push_back({{"offset_frames", offset}, {"ref_frame", ref_frame}});
  }
  return j.dump();
}

std::string apply_alignment_override(const std::string& normalization_json, const AlignmentOverride& override) {
  nlohmann::json cfg = nlohmann::json::parse(normalization_json, nullptr, false);
  if (cfg.is_discarded() || !cfg.is_object()) {
    return normalization_json;  // the resolver names the fault
  }
  // §9.3.1 step 8 (`--align N`) and §9.3.2 as the API sets them: nothing is searched, the given values are the answer.
  if (!cfg.contains("temporal") || !cfg["temporal"].is_object()) {
    cfg["temporal"] = nlohmann::json::object();
  }
  if (!cfg.contains("spatial") || !cfg["spatial"].is_object()) {
    cfg["spatial"] = nlohmann::json::object();
  }
  cfg["temporal"]["mode"] = "fixed";
  cfg["temporal"]["offset_frames"] = override.offset_frames;
  cfg["spatial"]["mode"] = "none";
  cfg["spatial"]["shift_x"] = override.shift_x;
  cfg["spatial"]["shift_y"] = override.shift_y;
  return cfg.dump();
}

std::unique_ptr<MetricJob> MetricJob::create(const JobSpec& spec, jobs::Pool& pool, EventFn on_event,
                                             PluginRegistry& registry) {
  return std::unique_ptr<MetricJob>(new MetricJob(spec, pool, std::move(on_event), registry));
}

MetricJob::MetricJob(JobSpec spec, jobs::Pool& pool, EventFn on_event, PluginRegistry& registry)
    : spec_(std::move(spec)),
      pool_(pool),
      on_event_(std::move(on_event)),
      registry_(registry),
      maps_(std::make_unique<MapStore>()) {}

MetricJob::~MetricJob() = default;

void MetricJob::transition(JobState to, std::string message) {
  state_ = to;
  if (on_event_) {
    JobEvent e;
    e.state = to;
    e.message = std::move(message);
    on_event_(e);  // the C API wraps the user callback in a noexcept shim (§12.3.1 rule 8)
  }
}

ovt_status MetricJob::fail(ovt_status st, std::string message) {
  status_ = st;
  OVT_LOG(ovt::log::Level::Warn, kModule, "metrics job failed: {}", message);
  transition(JobState::Failed, std::move(message));
  return st;
}

bool MetricJob::cancelled(const ovt_Job* cancel) noexcept {
  return cancel != nullptr && ovt_job_is_cancelled(cancel) != 0;
}

void MetricJob::set_alignment(int offset_frames, int shift_x, int shift_y) noexcept {
  switch (state_) {
    case JobState::Done:
    case JobState::Failed:
    case JobState::Cancelled:
      reset_run_state();  // back to Created: one more run() (ruling on #2141, item 3)
      break;
    case JobState::Created:
      break;
    case JobState::Probing:
    case JobState::Aligning:
    case JobState::Scoring:
    case JobState::Pooling:
      return;  // concurrent use the caller must not make (§12.3.1 rule 4); nothing to do safely
  }
  override_ = AlignmentOverride{offset_frames, shift_x, shift_y};
  // Reported as the alignment until Probing writes it into the configuration (§9.3.1 step 8).
  alignment_ = AlignmentReport{};
  alignment_.offset_frames = offset_frames;
  alignment_.shift_x = shift_x;
  alignment_.shift_y = shift_y;
}

ovt_status MetricJob::probe() {
  // 1. NormalizationConfig (§9.2.4): resolved once; the canonical string goes into every MetricsResult. A manual
  // override (set_alignment, WI-4.309) is written into the text first, so the resolved form is the fixed alignment.
  Result<std::string> norm = resolve_normalization_config_json(
      override_ ? apply_alignment_override(spec_.normalization_json, *override_) : spec_.normalization_json);
  if (!norm) {
    return fail(norm.status(), norm.message());
  }
  normalization_ = std::move(norm.value());
  if (spec_.subsample < 1) {
    return fail(OVT_E_INVALID_ARG, "JobSpec field subsample: must be >= 1");
  }
  if (spec_.frame_begin && spec_.frame_end && *spec_.frame_end < *spec_.frame_begin) {
    return fail(OVT_E_INVALID_ARG, "JobSpec field frames: end before begin");
  }
  // 2. Every metric id is registered (VQ-JOB-0002) and full-reference ids have a reference (VQ-JOB-0003).
  for (const MetricRequest& req : spec_.metrics) {
    const MetricPlugin* plugin = registry_.find(req.id);
    if (plugin == nullptr) {
      std::string ids;
      for (const MetricPlugin* p : registry_.plugins()) {
        ids += ids.empty() ? p->id : ", " + p->id;
      }
      return fail(OVT_E_INVALID_ARG, "VQ-JOB-0002 unknown metric id " + req.id + "; available: " + ids);
    }
    if (plugin->descriptor()->kind() == ovt::fb::MetricKind::FullReference && !spec_.ref_path) {
      return fail(OVT_E_INVALID_ARG, "VQ-JOB-0003 metric " + req.id + " is full-reference but no reference was given");
    }
    domains_ |= 1U << static_cast<unsigned>(plugin->descriptor()->domain());
    // Option objects are validated by the plugin's create() (rule 6); here only the JSON shape is checked.
    const auto parsed = nlohmann::json::parse(req.options_json, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
      return fail(OVT_E_INVALID_ARG, "metric " + req.id + ": options must be a JSON object");
    }
  }
  // The fixed temporal offset of the configuration is the alignment until the Aligning state runs (§9.3.1 step 8).
  const auto resolved = nlohmann::json::parse(normalization_);
  alignment_.status = "fixed";
  alignment_.offset_frames = resolved.at("temporal").at("offset_frames").get<int>();
  alignment_.shift_x = resolved.at("spatial").at("shift_x").get<int>();
  alignment_.shift_y = resolved.at("spatial").at("shift_y").get<int>();
  return OVT_OK;
}

ovt_status MetricJob::open_inputs(ovt_Job* cancel) {
  // §9.2.3 Probing: open both streams with the software decoder (coded_frame_source.h) and read their geometry.
  Result<std::unique_ptr<FrameSource>> dist =
      open_frame_source(spec_.dist_path, spec_.dist_track, spec_.dist_raw_format.value_or(""), cancel);
  if (!dist) {
    return fail(dist.status(), "distorted input: " + dist.message());
  }
  dist_ = std::move(dist.value());
  dist_hash_ = file_source_hash(spec_.dist_path);
  if (spec_.ref_path) {
    Result<std::unique_ptr<FrameSource>> ref =
        open_frame_source(*spec_.ref_path, spec_.ref_track, spec_.ref_raw_format.value_or(""), cancel);
    if (!ref) {
      return fail(ref.status(), "reference input: " + ref.message());
    }
    ref_ = std::move(ref.value());
    ref_hash_ = file_source_hash(*spec_.ref_path);
    report_assumed_rate("reference", *ref_);
  }
  report_assumed_rate("distorted", *dist_);
  return OVT_OK;
}

void MetricJob::report_assumed_rate(const char* side, const FrameSource& src) {
  // §9.2.3 "Fields the job fills" (pass 92): an input with no frame rate is timed at 25/1 and says so. A coded
  // stream without a timebase has no code of its own; it pairs by index like the others (#1394 point 5d).
  const FrameSourceInfo& info = src.info();
  if (!info.rate_assumed) {
    return;
  }
  if (info.kind == InputKind::Y4m) {
    add_diagnostic(ovt::fb::Severity::Info, "CNT-Y4M-0001",
                   std::string(side) + " input: Y4M header without F tag; 25:1 assumed");
  } else if (info.kind == InputKind::Raw) {
    add_diagnostic(ovt::fb::Severity::Info, "CNT-RAW-0004",
                   std::string(side) + " input: raw YUV states no frame rate; 25:1 assumed");
  }
}

void MetricJob::report_clamped(const ClampCounts& counts) {
  // One CNT-RAW-0003 per input per run (pass 92): samples above 2^bd - 1 of a raw input, clamped by the reader.
  const auto report = [this](const char* side, uint64_t n, const FrameSource* src) {
    if (n == 0 || src == nullptr) {
      return;
    }
    add_diagnostic(ovt::fb::Severity::Warning, "CNT-RAW-0003",
                   std::string(side) + " input: " + std::to_string(n) + " samples above 2^" +
                       std::to_string(src->info().bit_depth) +
                       "-1 clamped to the declared bit depth; check the pix_fmt (P010 vs yuv420p10le?)");
  };
  report("reference", counts.ref, ref_.get());
  report("distorted", counts.dist, dist_.get());
}

ovt_status MetricJob::align(ovt_Job* cancel, nlohmann::json& resolved) {
  // §9.2.3: Aligning is skipped for a fixed offset without a spatial search or crop detection; a job without a
  // reference has nothing to align.
  const bool fixed = resolved.at("temporal").at("mode").get<std::string>() == "fixed";
  const bool spatial = resolved.at("spatial").at("mode").get<std::string>() != "none";
  const bool detect = resolved.at("crop").at("auto_detect").get<bool>();
  if (!ref_ || (fixed && !spatial && !detect)) {
    alignment_.status = "fixed";
    return OVT_OK;
  }
  std::vector<align::AlignDiagnostic> diags;
  const std::function<bool()> stop = [cancel] { return cancelled(cancel); };
  if (const Result<void> r = align_inputs(*ref_, *dist_, resolved, alignment_, diags, stop); !r) {
    return r.status() == OVT_E_CANCELLED ? OVT_E_CANCELLED : fail(r.status(), r.message());
  }
  for (align::AlignDiagnostic& d : diags) {
    add_diagnostic(static_cast<ovt::fb::Severity>(d.severity), std::move(d.code), std::move(d.message));
  }
  return OVT_OK;
}

ovt_status MetricJob::pair_with_reference(const NormalizeConfig& cfg) {
  Result<StreamTiming> rt = ref_->timing();
  Result<StreamTiming> dt = dist_->timing();
  if (!rt || !dt) {
    return fail(!rt ? rt.status() : dt.status(), !rt ? rt.message() : dt.message());
  }
  // Spec rc120 (#1394) point 5d: the frame-rate policy never runs on an assumed rate. When either input's rate
  // is assumed, both are timed by index at one rate, so the pairing is by display index plus the offset.
  if (ref_->info().rate_assumed || dist_->info().rate_assumed) {
    for (StreamTiming* t : {&rt.value(), &dt.value()}) {
      for (size_t i = 0; i < t->pts_seconds.size(); ++i) {
        t->pts_seconds[i] = static_cast<double>(i) / ovt::model::kAssumedFrameRate.fps();
      }
    }
  }
  PairingConfig pc = cfg.pairing;
  pc.offset_frames = alignment_.offset_frames;
  Result<PairingPlan> plan = plan_frame_pairs(rt.value(), dt.value(), pc);
  if (!plan) {
    return fail(plan.status(), plan.message());
  }
  const PairingPlan& p = plan.value();
  fill_alignment_counts(p, alignment_);
  if (p.frame_count_mismatch) {
    add_diagnostic(ovt::fb::Severity::Warning, "VQ-ALIGN-0003",
                   "frame counts differ after alignment: ref " + std::to_string(p.ref_frames) + ", dist " +
                       std::to_string(p.dist_frames) + ", offset " + std::to_string(alignment_.offset_frames) + "; " +
                       std::to_string(p.skipped_ref_frames) + "+" + std::to_string(p.skipped_dist_frames) +
                       " frames skipped");
  }
  pairs_ = std::move(plan.value().pairs);
  // A drift or per-GOP segments (§9.3.1 steps 4 and 7) change the offset along the stream, which plan_frame_pairs
  // does not model: the pairs then come from the alignment by display index (§9.3.3 "plus per-segment offsets").
  // Spec rc123 (#1389): this index pairing replaces the frame-rate policy, as drift forces match_timestamps
  // semantics and both inputs have one rate per segment.
  if (alignment_.drift_per_1000 != 0.0 || alignment_.segments.size() > 1) {
    pairs_ = pair_by_segments(static_cast<uint32_t>(rt.value().pts_seconds.size()),
                              static_cast<uint32_t>(dt.value().pts_seconds.size()), alignment_);
  }
  plan_ = std::make_unique<PairingPlan>(std::move(plan.value()));
  return OVT_OK;
}

ovt_status MetricJob::plan_pairs(const NormalizeConfig& cfg) {
  if (ref_) {
    if (const ovt_status st = pair_with_reference(cfg); st != OVT_OK) {
      return st;
    }
  } else {
    // No reference: every distorted frame is scored on its own.
    for (uint32_t i = 0; i < dist_->info().frame_count; ++i) {
      pairs_.emplace_back(i, i);
    }
    alignment_.ref_frames = 0;
    alignment_.dist_frames = static_cast<uint32_t>(dist_->info().frame_count);
    alignment_.paired_frames = alignment_.dist_frames;
  }
  // JobSpec.frames ([begin, end) display indices on the reference, or the distorted stream without one) and
  // subsample (every Nth pair of that range).
  std::vector<std::pair<uint32_t, uint32_t>> kept;
  uint32_t in_range = 0;
  for (const auto& pr : pairs_) {
    const auto key = static_cast<int64_t>(pr.first);
    const bool inside =
        (!spec_.frame_begin || key >= *spec_.frame_begin) && (!spec_.frame_end || key < *spec_.frame_end);
    if (inside && in_range++ % static_cast<uint32_t>(spec_.subsample) == 0) {
      kept.push_back(pr);
    }
  }
  pairs_ = std::move(kept);
  return OVT_OK;
}

void MetricJob::add_diagnostic(ovt::fb::Severity severity, std::string code, std::string message) {
  auto d = std::make_unique<ovt::fb::DiagnosticT>();
  d->severity = severity;
  d->code = std::move(code);
  d->message = std::move(message);
  diagnostics_.push_back(std::move(d));
}

std::string MetricJob::engine_of(const MetricPlugin& plugin) {
  if (vmaf::metric_api(plugin.id) == plugin.api) {
    return vmaf::engine();
  }
  if (plugin.path.empty()) {
    return "ovt-kernels 1.0";  // §0.5.7 MetricsResult.engine of the in-tree kernels
  }
  const auto* version = plugin.descriptor()->version();
  return plugin.id + " " + (version != nullptr ? version->str() : std::string());
}

NormalizationTableInput MetricJob::table_input(const nlohmann::json& resolved,
                                               const std::optional<NormalizationPipeline>& pipeline,
                                               const ScoredMetric& m) const {
  NormalizationTableInput in;
  in.resolved = &resolved;
  in.pipeline = pipeline.has_value() ? &*pipeline : nullptr;
  in.domain = m.plugin->descriptor()->domain();
  in.options_json = m.options_json;
  in.has_reference = spec_.ref_path.has_value();
  in.frame_begin = spec_.frame_begin.value_or(0);
  in.frame_end = spec_.frame_end.value_or(-1);
  in.subsample = spec_.subsample;
  return in;
}

void MetricJob::build_results(std::vector<ScoredMetric>& scored, std::optional<NormalizationPipeline>& pipeline,
                              nlohmann::json& resolved) {
  // MetricsResult.normalization (§9.2.4): the resolved configuration with the alignment written back, what the
  // pipeline actually did (`applied`), the resolved display model and the AlignmentReport.
  // Spec rc120 (#1394) point 5a: `applied` and `alignment` are keys of the canonical string, as the export-level
  // object of §9.9.2 has them.
  if (pipeline.has_value()) {
    if (plan_) {
      pipeline->record_frame_rates(*plan_);
    }
    resolved["applied"] = pipeline->applied();
    resolved["applied"]["subsample"] = spec_.subsample;
    pipeline->echo_display_model(resolved);
  }
  resolved["alignment"] = nlohmann::json::parse(alignment_json(alignment_));
  const std::string normalization = resolved.dump();
  results_.clear();
  groups_.clear();
  const std::vector<pool::FrameTag> tags =
      spec_.group_by != 0 && dist_ ? dist_->frame_tags() : std::vector<pool::FrameTag>{};
  for (ScoredMetric& m : scored) {
    ovt::fb::MetricsResultT r;
    r.descriptor.reset(m.plugin->descriptor()->UnPack());
    r.normalization = normalization;
    r.frames = std::move(m.frames);
    r.alignment_offset_frames = alignment_.offset_frames;
    r.alignment_confidence = alignment_.confidence;
    r.engine = m.engine.empty() ? engine_of(*m.plugin) : m.engine;  // a sidecar's own (#1520)
    r.schema_version = 1;
    // Spec rc120 (#1394) point 5b: frames_total counts the pairs planned after range, pairing and subsample, so
    // frames_scored < frames_total only when frames were lost.
    r.frames_total = static_cast<uint32_t>(pairs_.size());
    r.frames_scored = static_cast<uint32_t>(r.frames.size());
    r.distorted_source_hash = dist_hash_;
    r.reference_source_hash = ref_hash_;  // empty without a reference
    r.normalization_config = normalization_table(table_input(resolved, pipeline, m));
    for (const auto& d : diagnostics_) {
      r.diagnostics.emplace_back(std::make_unique<ovt::fb::DiagnosticT>(*d));
    }
    // The segments are in reference display indices (§9.8.2), like FrameScore.ref_frame; FrameScore.frame is the
    // distorted picture.
    for (const auto& s : scenes_) {
      r.scenes.emplace_back(std::make_unique<ovt::fb::SceneSegmentT>(*s));
    }
    pool::pool_result(r);  // §9.8.1 fixed statistics
    if (spec_.group_by != 0) {
      auto rows = pool::pooling_groups(r, static_cast<uint32_t>(results_.size()), tags, r.scenes, spec_.group_by);
      std::move(rows.begin(), rows.end(), std::back_inserter(groups_));
    }
    // MetricsResult.sequence (#1394): the finish() score, or the host's combination for psnr, identity and si_ti.
    r.sequence = std::move(m.sequence);
    describe_maps(r);  // MetricsResult.maps (§6.5; WI-3.316)
    results_.push_back(std::move(r));
  }
}

ovt_status MetricJob::walk_without_metrics(ovt_Job* cancel) {
  for (const JobState next : {JobState::Aligning, JobState::Scoring, JobState::Pooling}) {
    if (cancelled(cancel)) {
      return cancel_now();
    }
    transition(next);
  }
  results_.clear();  // no MetricRequest, no MetricsResult
  status_ = OVT_OK;
  transition(JobState::Done);
  return status_;
}

ovt_status MetricJob::cancel_now() {
  status_ = OVT_E_CANCELLED;
  transition(JobState::Cancelled);
  return status_;
}

void MetricJob::reset_run_state() {
  state_ = JobState::Created;
  started_ = false;
  status_ = OVT_OK;
  normalization_.clear();
  alignment_ = AlignmentReport{};
  domains_ = 0;
  results_.clear();
  groups_.clear();
  ref_.reset();
  dist_.reset();
  plan_.reset();
  pairs_.clear();
  scenes_.clear();
  ref_hash_.clear();
  dist_hash_.clear();
  maps_ = std::make_unique<MapStore>();
  cfg_.reset();
  diagnostics_.clear();
}

ovt_status MetricJob::run(ovt_Job* cancel) {
  if (started_) {
    return OVT_E_INVALID_ARG;  // once per arming: set_alignment() after a terminal state re-arms (WI-4.309)
  }
  started_ = true;
  (void)pool_;  // the chunked Scoring of WI-3.321b submits its chunks here
  const auto stop = [this]() { return cancel_now(); };
  if (cancelled(cancel)) {
    return stop();
  }
  transition(JobState::Probing);
  if (const ovt_status st = probe(); st != OVT_OK) {
    return st;
  }
  if (spec_.metrics.empty()) {
    return walk_without_metrics(cancel);
  }
  if (const ovt_status st = open_inputs(cancel); st != OVT_OK) {
    return cancelled(cancel) ? stop() : st;
  }
  nlohmann::json resolved = nlohmann::json::parse(normalization_);

  if (cancelled(cancel)) {
    return stop();
  }
  transition(JobState::Aligning);
  if (const ovt_status st = align(cancel, resolved); st != OVT_OK) {
    return st == OVT_E_CANCELLED ? stop() : st;
  }
  // The pipeline configuration is read after Aligning, which writes the offset, the spatial shift and an applied
  // crop back into `resolved` (§9.3.1 step 6, §9.3.2).
  Result<NormalizeConfig> cfg = normalize_config_from_json(resolved);
  if (!cfg) {
    return fail(cfg.status(), cfg.message());
  }
  cfg.value().domains = domains_;
  cfg_ = std::make_unique<NormalizeConfig>(cfg.value());  // planes_for_frame() re-runs the normaliser from it
  if (const ovt_status st = plan_pairs(cfg.value()); st != OVT_OK) {
    return st;
  }

  if (cancelled(cancel)) {
    return stop();
  }
  std::vector<ScoredMetric> scored;
  std::optional<NormalizationPipeline> pipeline;
  if (const ovt_status st = score(cancel, cfg.value(), scored, pipeline); st != OVT_OK) {
    return st == OVT_E_CANCELLED ? stop() : st;
  }

  if (cancelled(cancel)) {
    return stop();
  }
  transition(JobState::Pooling);
  build_results(scored, pipeline, resolved);
  status_ = OVT_OK;
  transition(JobState::Done);
  return status_;
}

ovt_status MetricJob::score(ovt_Job* cancel, const NormalizeConfig& cfg, std::vector<ScoredMetric>& scored,
                            std::optional<NormalizationPipeline>& pipeline) {
  // §9.2.3 Parallelism: ceil(pairs / 240) chunks whatever `threads` is. Spec rc120 (#1394) ruling (e): a metric
  // whose overlap the host does not know (a loaded plugin) cannot be chunked, so the job then runs as one chunk and
  // the Scoring event says why; threads = 1 and threads = 8 still give the same result.
  ChunkOverlap overlap;
  std::string unchunked;
  // WI-4.313 (#2145): under `auto` the cambi `eotf` default waits for the reference's transfer, read from its
  // first picture ahead of the options (an extra decode, only when a cambi request has no `eotf`).
  const DisplayModelConfig defaults_model = display_model_for_cambi(spec_, pairs_, cfg, cancel);
  for (const MetricRequest& req : spec_.metrics) {
    ScoredMetric m;
    m.plugin = registry_.find(req.id);
    // WI-4.311: the options the kernel receives, host-applied defaults included, are the ones that are hashed (§9.9.4)
    // and recorded (`engine_options_json`).
    m.options_json = with_display_model_defaults(req.id, req.options_json, defaults_model);
    if (const std::optional<ChunkOverlap> o = chunk_overlap(*m.plugin); o) {
      overlap.lookbehind = std::max(overlap.lookbehind, o->lookbehind);
      overlap.lookahead = std::max(overlap.lookahead, o->lookahead);
    } else if (unchunked.empty()) {
      unchunked = req.id;
    }
    scored.push_back(std::move(m));
  }
  const auto n = static_cast<uint32_t>(pairs_.size());
  const std::vector<ChunkRange> chunks = plan_chunks(n, overlap, !unchunked.empty());
  if (!unchunked.empty() && n > kChunkPairs) {
    transition(JobState::Scoring, "scoring runs as one chunk: metric " + unchunked +
                                      " is a loaded plugin, whose chunk overlap the host cannot know");
  } else {
    transition(JobState::Scoring);
  }
  ChunkedInput in;
  in.base.ref = ref_.get();
  in.base.dist = dist_.get();
  in.base.config = cfg;
  in.base.pairs = pairs_;
  in.base.map_keys = true;
  in.threads = spec_.threads;
  in.scene_threshold = pool::kSceneThreshold;
  in.open_sources = [this, cancel]() { return open_chunk_sources(cancel); };
  ScoreCallbacks cb;
  cb.cancelled = [cancel]() { return cancelled(cancel); };
  cb.progress = [this](uint32_t done, uint32_t total) {
    if (on_event_) {
      JobEvent e;
      e.state = JobState::Scoring;
      e.frames_done = done;
      e.frames_total = total;
      on_event_(e);
    }
  };
  maps_ = std::make_unique<MapStore>(resolve_map_dir(scored));
  JobDiags diags;
  Result<ChunkedOutput> out = [&] {
    const ScopedMapSink map_scope(maps_.get());
    const ScopedDiagSink diag_scope(&diags);
    return score_chunked(in, chunks, scored, cb);
  }();
  if (!out) {
    return out.status() == OVT_E_CANCELLED ? OVT_E_CANCELLED : fail(out.status(), out.message());
  }
  for (JobDiags::Entry& d : diags.take()) {
    add_diagnostic(static_cast<ovt::fb::Severity>(d.severity), std::move(d.code), std::move(d.message));
  }
  report_clamped(out.value().clamped);
  scenes_ = std::move(out.value().scenes);
  pipeline = std::move(out.value().pipeline);
  scored = std::move(out.value().metrics);
  if (pipeline.has_value()) {
    for (const ScoredMetric& m : scored) {  // WI-4.311 VQ-HDR-0005: once per job, no extra decode
      if (auto warning = cambi_missing_eotf_warning(m.plugin->id, m.options_json, pipeline->reference_transfer())) {
        add_diagnostic(ovt::fb::Severity::Warning, "VQ-HDR-0005", std::move(*warning));
        break;
      }
    }
  }
  for (ScoredMetric& m : scored) {
    // The in-tree sequence scores are always the host's, from the kept per-frame values (pass 92, #1394); a loaded
    // plugin's own is kept (it always runs as one chunk).
    if (host_combines(*m.plugin)) {
      m.sequence = combine_sequence(m);
    }
  }
  return OVT_OK;
}

Result<std::pair<std::unique_ptr<FrameSource>, std::unique_ptr<FrameSource>>> MetricJob::open_chunk_sources(
    ovt_Job* cancel) const {
  using R = Result<std::pair<std::unique_ptr<FrameSource>, std::unique_ptr<FrameSource>>>;
  Result<std::unique_ptr<FrameSource>> dist =
      open_frame_source(spec_.dist_path, spec_.dist_track, spec_.dist_raw_format.value_or(""), cancel);
  if (!dist) {
    return R::error(dist.status(), "distorted input: " + dist.message());
  }
  std::unique_ptr<FrameSource> ref;
  if (spec_.ref_path) {
    Result<std::unique_ptr<FrameSource>> r =
        open_frame_source(*spec_.ref_path, spec_.ref_track, spec_.ref_raw_format.value_or(""), cancel);
    if (!r) {
      return R::error(r.status(), "reference input: " + r.message());
    }
    ref = std::move(r.value());
  }
  return R::ok({std::move(ref), std::move(dist.value())});
}

const MapStore& MetricJob::maps() const noexcept {
  return *maps_;
}

std::string MetricJob::resolve_map_dir(const std::vector<ScoredMetric>& scored) const {
  if (!spec_.map_dir.empty()) {
    return spec_.map_dir;
  }
  // §9.9.4: `<cache>/metrics/<job_hash>/maps/`, beside `metrics/<job_hash>.fm.zst`, with job_hash the §6.7.1 run_id:
  // the first 16 hex digits of SHA-256(reference source_hash ∥ distorted source_hash ∥ canonical options JSON), the
  // options being the scoring-relevant subset of the JobSpec (tracks, metric ids and options, the resolved
  // normalisation, subsample, frame range) with sorted keys and no whitespace, without the file paths (the hashes
  // identify the inputs, so a moved file keeps its maps; #2032, spec pass 113). In-memory only when no cache root
  // resolves.
  std::filesystem::path root;
  try {
    root = cache::default_root();
  } catch (const cache::CacheError&) {
    return {};
  }
  nlohmann::json options;
  options["tracks"] = {spec_.ref_track, spec_.dist_track};
  options["metrics"] = nlohmann::json::array();
  for (size_t i = 0; i < spec_.metrics.size(); ++i) {  // `scored` is in spec order (§9.9.4: the options the kernel got)
    options["metrics"].push_back({{"id", spec_.metrics[i].id}, {"options", scored[i].options_json}});
  }
  options["normalize"] = normalization_.empty() ? spec_.normalization_json : normalization_;
  options["subsample"] = spec_.subsample;
  options["frames"] = {spec_.frame_begin.value_or(0), spec_.frame_end.value_or(-1)};
  const std::string text = options.dump();  // nlohmann::json keeps keys sorted; dump() adds no whitespace
  ovt::index::Sha256 sha;
  sha.update(ref_hash_);
  sha.update(dist_hash_);
  sha.update(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
  const std::array<uint8_t, 32> digest = sha.finish();
  std::string hex;
  for (size_t i = 0; i < 8; ++i) {  // 16 hex digits
    std::array<char, 3> h{};
    (void)std::snprintf(h.data(), h.size(), "%02x", digest.at(i));
    hex += h.data();
  }
  return (root / "metrics" / hex / "maps").string();
}

void MetricJob::describe_maps(ovt::fb::MetricsResultT& r) const {
  // §9.9.1: map_blob_id is empty when there is no map. A score names its map before the map exists for a metric that
  // delivers maps late (cambi, WI-4.307: libvmaf's files are readable only after the flush), so an id whose map never
  // reached the store (a conversion that failed, a full disk) is cleared here, with its block size, for every metric.
  for (auto& f : r.frames) {
    if (f && !f->map_blob_id.empty() && !maps_->contains(f->map_blob_id)) {
      f->map_blob_id.clear();
      f->map_block_size = 0;
    }
  }
  // FrameScore.map_blob_id names the first selected component's map; the other components' ids differ only in the
  // component field (§9.4.7), so the store, not frames[], lists the maps. The frame of a map is the distorted picture
  // of its pair: FrameScore.frame of the score whose pair index (ref_frame.display_index, or frame.display_index in a
  // no-reference job) is the key's.
  std::map<int64_t, ovt::fb::FrameId> frame_of_pair;
  for (const auto& f : r.frames) {
    if (!f->frame) {
      continue;
    }
    const int32_t pair = f->ref_frame ? f->ref_frame->display_index() : f->frame->display_index();
    frame_of_pair.emplace(pair, *f->frame);
  }
  // MapBlob.blob_id is the §9.4.7 key (= FrameScore.map_blob_id, as V-030 requires; #2032, spec pass 113);
  // plane 255 = the combined component 3 of the .ovtmap header.
  for (const std::string& key : maps_->keys()) {
    const std::optional<MapKey> k = parse_map_key(key);
    const std::optional<OvtMapHeader> h = maps_->header(key);
    if (!k || !h || k->metric_id != r.descriptor->id) {
      continue;
    }
    auto blob = std::make_unique<ovt::fb::MapBlobT>();
    blob->blob_id = key;
    if (const auto it = frame_of_pair.find(k->pair_index); it != frame_of_pair.end()) {
      blob->frame = std::make_unique<ovt::fb::FrameId>(it->second);
    }
    blob->metric_id = k->metric_id;
    blob->plane = h->component == 3 ? uint8_t{255} : h->component;
    blob->width = h->blocks_w;
    blob->height = h->blocks_h;
    blob->block_size = h->block_size;
    blob->sample_type = ovt::fb::MapSampleType::F32;
    blob->stride_bytes = h->blocks_w * static_cast<uint32_t>(sizeof(float));
    blob->value_min = static_cast<double>(h->value_min);
    blob->value_max = static_cast<double>(h->value_max);
    blob->nominal_range_min = r.descriptor->range_min;
    blob->nominal_range_max = r.descriptor->range_max;
    r.maps.push_back(std::move(blob));
  }
}

const std::vector<std::unique_ptr<ovt::fb::PoolingGroupT>>& MetricJob::groups() const noexcept {
  return groups_;
}

const std::vector<ovt::fb::MetricsResultT>& MetricJob::results() const noexcept {
  return results_;
}

const AlignmentReport& MetricJob::alignment() const noexcept {
  return alignment_;
}

JobState MetricJob::state() const noexcept {
  return state_;
}

ovt_status MetricJob::status() const noexcept {
  return status_;
}

const JobSpec& MetricJob::spec() const noexcept {
  return spec_;
}

const std::string& MetricJob::normalization() const noexcept {
  return normalization_;
}

}  // namespace ovt::metrics
