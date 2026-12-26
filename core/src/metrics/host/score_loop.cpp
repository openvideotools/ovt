// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Scoring state (chapter 9 §9.2.3; WI-3.321). See score_loop.h.

#include "metrics/host/score_loop.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/job_maps.h"
#include "metrics/host/scene_feed.h"
#include "metrics/pool/grouping.h"
#if !defined(__ANDROID__)
#define OVT_METRICS_SIDECARS 1
#include "metrics/sidecar/sidecar_metric.h"
#endif
#include "ovt/abi/metric_v1.h"
#include "ovt/status.h"

namespace ovt::metrics {

namespace {

// One plugin instance for the whole job (§9.2.2 rule 1: used by this thread only), destroyed with the object.
class Instance {
 public:
  Instance(const ovt_MetricApi* api, ovt_Metric* m) noexcept : api_(api), m_(m) {}
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;
  Instance(Instance&& o) noexcept : api_(o.api_), m_(std::exchange(o.m_, nullptr)) {}
  Instance& operator=(Instance&&) = delete;
  ~Instance() {
    if (m_ != nullptr) {
      api_->destroy(m_);
    }
  }
  [[nodiscard]] ovt_Metric* get() const noexcept { return m_; }

 private:
  const ovt_MetricApi* api_;
  ovt_Metric* m_;
};

struct Dispatch {
  ScoredMetric* metric = nullptr;
  Instance instance;
  uint8_t domain = OVT_METRIC_DOMAIN_CODE_VALUE;
  bool full_reference = true;
  uint32_t cursor = 0;  // the first pair position no FrameScore of this metric has claimed yet
};

// §9.4.7 pair_index: the reference display index of the pair, the distorted one without a reference.
int64_t map_pair_index(const ScoreInput& in, uint32_t at) {
  return in.ref != nullptr ? in.pairs[at].first : in.pairs[at].second;
}

// The pair a FrameScore belongs to. Scores arrive in pair order, a late one (§9.2.2 rule 3) after its pair: the
// first unclaimed position up to `at` whose distorted display index is the score's frame; `at` when none matches.
uint32_t claim_pair(const ScoreInput& in, Dispatch& x, uint32_t at, const ovt::fb::FrameId& frame) {
  for (uint32_t q = x.cursor; q <= at && q < in.pairs.size(); ++q) {
    if (static_cast<int32_t>(in.pairs[q].second) == frame.display_index()) {
      x.cursor = q + 1;
      return q;
    }
  }
  x.cursor = std::max(x.cursor, at + 1);
  return at;
}

void store_score(const ScoreInput& in, Dispatch& x, uint32_t at, std::unique_ptr<ovt::fb::FrameScoreT> fs) {
  const uint32_t q = claim_pair(in, x, at, *fs->frame);
  if (in.map_keys && !fs->map_blob_id.empty()) {
    fs->map_blob_id = pair_map_key(fs->map_blob_id, map_pair_index(in, q));
  }
  x.metric->frames.push_back(std::move(fs));
  x.metric->pair_of.push_back(q);
}

// FrameScore.ref_frame is the host's, never a plugin's (#1394, §9.3.3): the reference picture of the pair each score
// was claimed for. A job without a reference leaves it absent, and so does the sequence score. The same pass fills
// the distorted picture's frame_type, temporal_id and pts_seconds (#1621 addendum 5, WI-3.312c) from the distorted
// StreamIndex (FrameSource::frame_tags); a source without an index keeps the defaults Unknown, 0 and NaN.
class RefFrames {
 public:
  RefFrames(const ScoreInput& in, const std::vector<ScoredMetric>& metrics)
      : ids_(in.ref != nullptr ? in.pairs.size() : 0),
        tags_(in.dist != nullptr ? in.dist->frame_tags() : std::vector<pool::FrameTag>{}),
        dist_(tags_.empty() ? 0 : in.pairs.size()) {
    first_new_.reserve(metrics.size());
    for (const ScoredMetric& m : metrics) {
      first_new_.push_back(m.frames.size());  // the metric's frames from this call start here
    }
  }

  void note(uint32_t at, const SourcePicture& ref, const SourcePicture& dist) {
    if (at < ids_.size()) {
      ids_[at] = ref.id;
    }
    if (at < dist_.size()) {
      dist_[at] = {dist.id.display_index, dist.pts_seconds};
    }
  }

  void apply(std::vector<ScoredMetric>& metrics) const {
    for (size_t m = 0; m < metrics.size(); ++m) {
      ScoredMetric& sm = metrics[m];
      for (size_t f = first_new_[m]; f < sm.frames.size(); ++f) {
        const uint32_t q = sm.pair_of[f];
        sm.frames[f]->ref_frame =
            q < ids_.size() ? std::make_unique<ovt::fb::FrameId>(ids_[q].decode_index, ids_[q].display_index) : nullptr;
        if (q < dist_.size()) {
          tag_frame(*sm.frames[f], dist_[q]);
        }
      }
      if (sm.sequence) {
        sm.sequence->frame.reset();
        sm.sequence->ref_frame.reset();
      }
    }
  }

 private:
  struct DistPicture {
    int32_t display_index = -1;
    double pts_seconds = std::numeric_limits<double>::quiet_NaN();
  };

  void tag_frame(ovt::fb::FrameScoreT& score, const DistPicture& d) const {
    const auto it = std::lower_bound(tags_.begin(), tags_.end(), d.display_index,
                                     [](const pool::FrameTag& t, int32_t v) { return t.display_index < v; });
    if (it == tags_.end() || it->display_index != d.display_index) {
      return;  // not a shown picture of the index: keep the defaults
    }
    score.frame_type = it->type;
    score.temporal_id = it->temporal_id;
    score.pts_seconds = d.pts_seconds;
  }

  std::vector<ovt_FrameId> ids_;
  std::vector<pool::FrameTag> tags_;  // sorted by display index
  std::vector<DistPicture> dist_;     // empty without an index
  std::vector<size_t> first_new_;
};

template <typename T>
Result<T> plugin_error(ovt_status st, const ScoredMetric& m, const std::string& what) {
  std::string why;
#if defined(OVT_METRICS_SIDECARS)
  if (sidecar::slot_manifest(m.plugin->api) != nullptr) {  // ovt_MetricApi carries no message: the VQ-SIDE text
    why = sidecar::last_failure();
  }
#endif
  return Result<T>::error(
      st == OVT_OK ? OVT_E_PLUGIN : st,
      "metric " + m.plugin->id + ": " + what + " failed: " + ovt_status_string(st) + (why.empty() ? "" : ": " + why));
}

}  // namespace

Result<std::unique_ptr<ovt::fb::FrameScoreT>> copy_frame_score(const ovt_Buffer& buf) {
  using R = Result<std::unique_ptr<ovt::fb::FrameScoreT>>;
  if (buf.data == nullptr || buf.size == 0) {
    return R::ok(nullptr);
  }
  flatbuffers::Verifier verifier(buf.data, buf.size);
  if (!verifier.VerifyBuffer<ovt::fb::FrameScore>(nullptr)) {
    return R::error(OVT_E_PLUGIN, "FrameScore buffer does not verify");
  }
  return R::ok(std::unique_ptr<ovt::fb::FrameScoreT>(flatbuffers::GetRoot<ovt::fb::FrameScore>(buf.data)->UnPack()));
}

namespace {

// One plugin instance per metric (§9.2.2 rule 6: create() rejects bad options).
Result<std::vector<Dispatch>> create_instances(std::vector<ScoredMetric>& metrics) {
  std::vector<Dispatch> dispatch;
  dispatch.reserve(metrics.size());
  for (ScoredMetric& m : metrics) {
    ovt_Metric* raw = nullptr;
    if (const ovt_status st = m.plugin->api->create(m.options_json.c_str(), &raw); st != OVT_OK || raw == nullptr) {
      return plugin_error<std::vector<Dispatch>>(st, m, "create");
    }
    const auto* d = m.plugin->descriptor();
    dispatch.push_back(Dispatch{&m, Instance(m.plugin->api, raw), static_cast<uint8_t>(d->domain()),
                                d->kind() == ovt::fb::MetricKind::FullReference});
  }
  return Result<std::vector<Dispatch>>::ok(std::move(dispatch));
}

// score() of one metric on one normalised pair; the FrameScore is stored with `id` when the plugin left `frame` out.
Result<void> score_one(const ScoreInput& in, Dispatch& x, const ovt_MetricPlanes* ref, const ovt_MetricPlanes& dist,
                       ovt_FrameId id, uint32_t at) {
  if (x.metric->planes == 0) {
    x.metric->bit_depth = dist.bit_depth;
    x.metric->planes = dist.planes;
  }
  ovt_Buffer out{nullptr, 0};
  if (const ovt_status st = x.metric->plugin->api->score(x.instance.get(), ref, &dist, id, &out); st != OVT_OK) {
    return plugin_error<void>(st, *x.metric, "score of frame " + std::to_string(id.display_index));
  }
  Result<std::unique_ptr<ovt::fb::FrameScoreT>> copied = copy_frame_score(out);
  if (!copied) {
    return Result<void>::error(copied.status(), "metric " + x.metric->plugin->id + ": " + copied.message());
  }
  if (std::unique_ptr<ovt::fb::FrameScoreT>& fs = copied.value(); fs) {
    if (!fs->frame) {
      fs->frame = std::make_unique<ovt::fb::FrameId>(id.decode_index, id.display_index);
    }
    store_score(in, x, at, std::move(fs));
  }
  return Result<void>::ok();
}

// §9.2.2 rule 3: a finish() score with `frame` is a late per-frame score, one without is the sequence score. A
// `frame` with both indices negative counts as absent (SPEC-ASSUMPTION(#1394) point 2).
Result<void> finish_one(const ScoreInput& in, Dispatch& x) {
  ovt_Buffer out{nullptr, 0};
  if (const ovt_status st = x.metric->plugin->api->finish(x.instance.get(), &out); st != OVT_OK) {
    return plugin_error<void>(st, *x.metric, "finish");
  }
  Result<std::unique_ptr<ovt::fb::FrameScoreT>> copied = copy_frame_score(out);
  if (!copied) {
    return Result<void>::error(copied.status(), "metric " + x.metric->plugin->id + ": " + copied.message());
  }
#if defined(OVT_METRICS_SIDECARS)
  if (auto engine = sidecar::instance_engine(x.metric->plugin->api, x.instance.get()); engine) {
    x.metric->engine = std::move(*engine);
  }
#endif
  if (std::unique_ptr<ovt::fb::FrameScoreT>& fs = copied.value(); fs) {
    const bool has_frame = fs->frame && (fs->frame->decode_index() >= 0 || fs->frame->display_index() >= 0);
    if (has_frame) {
      store_score(in, x, static_cast<uint32_t>(in.pairs.size() - 1), std::move(fs));
    } else {
      x.metric->sequence = std::move(fs);
    }
  }
  return Result<void>::ok();
}

// The two pictures of one pair. A job without a reference normalises the distorted picture against itself.
Result<std::pair<SourcePicture, SourcePicture>> read_pair(const ScoreInput& in, uint32_t r, uint32_t d) {
  using R = Result<std::pair<SourcePicture, SourcePicture>>;
  Result<SourcePicture> dist = in.dist->picture(d);
  if (!dist) {
    return R::error(dist.status(), dist.message());
  }
  if (in.ref == nullptr) {
    SourcePicture copy = dist.value();
    return R::ok({std::move(copy), std::move(dist.value())});
  }
  Result<SourcePicture> ref = in.ref->picture(r);
  if (!ref) {
    return R::error(ref.status(), ref.message());
  }
  return R::ok({std::move(ref.value()), std::move(dist.value())});
}

void count_clamped(ClampCounts* out, bool has_ref, const std::pair<SourcePicture, SourcePicture>& pics, uint32_t r,
                   uint32_t d, std::pair<int64_t, int64_t>& last) {
  if (out == nullptr) {
    return;
  }
  if (has_ref && static_cast<int64_t>(r) > last.first) {
    out->ref += pics.first.clamped_samples;
    last.first = r;
  }
  if (static_cast<int64_t>(d) > last.second) {
    out->dist += pics.second.clamped_samples;
    last.second = d;
  }
}

// What the job reads off each pair besides the scores: the clamp counts and the scene detector's frames.
// Only kept pairs are observed: a chunk's overlap pairs belong to its neighbours (chunked_scoring.h).
Result<void> observe_pair(const ScoreInput& in, const ScoreCallbacks& callbacks, bool kept,
                          const std::pair<SourcePicture, SourcePicture>& pics, uint32_t r, uint32_t d,
                          std::pair<int64_t, int64_t>& last_counted) {
  if (!kept) {
    return Result<void>::ok();
  }
  count_clamped(callbacks.clamped, in.ref != nullptr, pics, r, d, last_counted);
  if (callbacks.scenes == nullptr) {
    return Result<void>::ok();
  }
  const bool by_ref = in.ref != nullptr;
  return callbacks.scenes->advance_to(by_ref ? r : d, by_ref ? pics.first.view : pics.second.view);
}

// §9.2.3 Scoring for one pair: the pipeline runs once per required domain, every metric of the domain reads its
// output.
Result<void> score_pair(const ScoreInput& in, const NormalizationPipeline& pipeline, const PictureView& ref_view,
                        const PictureView& dist_view, ovt_FrameId id, uint32_t at, std::vector<Dispatch>& dispatch,
                        NormalizedFrame& ref_out, NormalizedFrame& dist_out) {
  for (uint8_t domain = 0; domain <= OVT_METRIC_DOMAIN_MODEL_RGB; ++domain) {
    if ((in.config.domains & (1U << domain)) == 0) {
      continue;
    }
    if (Result<void> n = pipeline.normalize_pair(ref_view, dist_view, ref_out, dist_out, domain); !n) {
      return n;
    }
    for (Dispatch& x : dispatch) {
      if (x.domain != domain) {
        continue;
      }
      const ovt_MetricPlanes* ref_planes = x.full_reference && in.ref != nullptr ? &ref_out.planes() : nullptr;
      if (Result<void> sc = score_one(in, x, ref_planes, dist_out.planes(), id, at); !sc) {
        return sc;
      }
    }
  }
  return Result<void>::ok();
}

// The pipeline is made from the first pair's pictures (their formats decide the steps, §9.3.1).
Result<NormalizationPipeline*> ensure_pipeline(const ScoreInput& in, const PictureView& ref, const PictureView& dist,
                                               std::optional<NormalizationPipeline>& pipeline) {
  using R = Result<NormalizationPipeline*>;
  if (pipeline) {
    return R::ok(&*pipeline);
  }
  Result<NormalizationPipeline> created = NormalizationPipeline::create(in.config, ref, dist);
  if (!created) {
    return R::error(created.status(), created.message());
  }
  return R::ok(&pipeline.emplace(std::move(created.value())));
}

Result<void> finish_all(const ScoreInput& in, std::vector<Dispatch>& dispatch) {
  for (Dispatch& x : dispatch) {
    if (Result<void> f = finish_one(in, x); !f) {
      return f;
    }
  }
  return Result<void>::ok();
}

}  // namespace

Result<std::optional<NormalizationPipeline>> score_pairs(const ScoreInput& in, std::vector<ScoredMetric>& metrics,
                                                         const ScoreCallbacks& callbacks) {
  using R = Result<std::optional<NormalizationPipeline>>;
  if (in.dist == nullptr) {
    return R::error(OVT_E_INVALID_ARG, "score_pairs: no distorted input");
  }
#if defined(OVT_METRICS_SIDECARS)
  sidecar::JobContext sidecar_context;  // what a sidecar's configure needs beyond the planes (WI-4.304c)
  sidecar_context.fps = in.dist->info().fps_den != 0 ? static_cast<double>(in.dist->info().fps_num) /
                                                           static_cast<double>(in.dist->info().fps_den)
                                                     : 0.0;
  const sidecar::ScopedJobContext sidecar_scope(&sidecar_context);
#endif
  Result<std::vector<Dispatch>> dispatch = create_instances(metrics);
  if (!dispatch) {
    return R::error(dispatch.status(), dispatch.message());
  }
  std::optional<NormalizationPipeline> pipeline;
  NormalizedFrame ref_out;  // reused across pairs: the pipeline keeps its intermediate buffers in them
  NormalizedFrame dist_out;
  std::pair<int64_t, int64_t> last_counted{-1, -1};  // the last ref / dist index whose clamp count was added
  const auto n = static_cast<uint32_t>(in.pairs.size());
  const uint32_t kept_end = std::min(in.kept_end, n);
  const uint32_t total = kept_end > in.kept_begin ? kept_end - in.kept_begin : 0;
  uint32_t done = 0;
  RefFrames ref_frames(in, metrics);
  for (uint32_t at = 0; at < n; ++at) {
    const auto [r, d] = in.pairs[at];
    const bool kept = at >= in.kept_begin && at < kept_end;
    if (callbacks.cancelled && callbacks.cancelled()) {
      return R::error(OVT_E_CANCELLED, "cancelled");
    }
    Result<std::pair<SourcePicture, SourcePicture>> pics = read_pair(in, r, d);
    if (!pics) {
      return R::error(pics.status(), pics.message());
    }
    ref_frames.note(at, pics.value().first, pics.value().second);
    const PictureView& ref_view = pics.value().first.view;
    const PictureView& dist_view = pics.value().second.view;
    if (const Result<void> ob = observe_pair(in, callbacks, kept, pics.value(), r, d, last_counted); !ob) {
      return R::error(ob.status(), ob.message());
    }
    const Result<NormalizationPipeline*> pipe = ensure_pipeline(in, ref_view, dist_view, pipeline);
    if (!pipe) {
      return R::error(pipe.status(), pipe.message());
    }
#if defined(OVT_METRICS_SIDECARS)
    sidecar_context.display = &pipe.value()->display_model();
#endif
    // SPEC-ASSUMPTION(#1394) point 4: pairs are scored in reference display order; score() gets the distorted id.
    const ovt_FrameId id = pics.value().second.id;
    const CurrentMapPair current(in.map_keys ? map_pair_index(in, at) : -1);
    if (const Result<void> sc =
            score_pair(in, *pipe.value(), ref_view, dist_view, id, at, dispatch.value(), ref_out, dist_out);
        !sc) {
      return R::error(sc.status(), "frame " + std::to_string(r) + ": " + sc.message());
    }
    if (kept) {
      ++done;
      if (callbacks.progress) {
        callbacks.progress(done, total);
      }
    }
  }
  if (const Result<void> f = finish_all(in, dispatch.value()); !f) {
    return R::error(f.status(), f.message());
  }
  ref_frames.apply(metrics);
  return R::ok(std::move(pipeline));
}

}  // namespace ovt::metrics
