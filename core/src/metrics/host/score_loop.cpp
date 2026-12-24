// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Scoring state (chapter 9 §9.2.3; WI-3.321). See score_loop.h.

#include "metrics/host/score_loop.h"

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/scene_feed.h"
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
};

template <typename T>
Result<T> plugin_error(ovt_status st, const ScoredMetric& m, const std::string& what) {
  return Result<T>::error(st == OVT_OK ? OVT_E_PLUGIN : st,
                          "metric " + m.plugin->id + ": " + what + " failed: " + ovt_status_string(st));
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
Result<void> score_one(Dispatch& x, const ovt_MetricPlanes* ref, const ovt_MetricPlanes& dist, ovt_FrameId id) {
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
    x.metric->frames.push_back(std::move(fs));
  }
  return Result<void>::ok();
}

// §9.2.2 rule 3: a finish() score with `frame` is a late per-frame score, one without is the sequence score. A
// `frame` with both indices negative counts as absent (SPEC-ASSUMPTION(#1394) point 2).
Result<void> finish_one(Dispatch& x) {
  ovt_Buffer out{nullptr, 0};
  if (const ovt_status st = x.metric->plugin->api->finish(x.instance.get(), &out); st != OVT_OK) {
    return plugin_error<void>(st, *x.metric, "finish");
  }
  Result<std::unique_ptr<ovt::fb::FrameScoreT>> copied = copy_frame_score(out);
  if (!copied) {
    return Result<void>::error(copied.status(), "metric " + x.metric->plugin->id + ": " + copied.message());
  }
  if (std::unique_ptr<ovt::fb::FrameScoreT>& fs = copied.value(); fs) {
    const bool has_frame = fs->frame && (fs->frame->decode_index() >= 0 || fs->frame->display_index() >= 0);
    if (has_frame) {
      x.metric->frames.push_back(std::move(fs));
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
Result<void> observe_pair(const ScoreInput& in, const ScoreCallbacks& callbacks,
                          const std::pair<SourcePicture, SourcePicture>& pics, uint32_t r, uint32_t d,
                          std::pair<int64_t, int64_t>& last_counted) {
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
                        const PictureView& dist_view, ovt_FrameId id, std::vector<Dispatch>& dispatch,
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
      if (Result<void> sc = score_one(x, ref_planes, dist_out.planes(), id); !sc) {
        return sc;
      }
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
  Result<std::vector<Dispatch>> dispatch = create_instances(metrics);
  if (!dispatch) {
    return R::error(dispatch.status(), dispatch.message());
  }
  std::optional<NormalizationPipeline> pipeline;
  NormalizedFrame ref_out;  // reused across pairs: the pipeline keeps its intermediate buffers in them
  NormalizedFrame dist_out;
  std::pair<int64_t, int64_t> last_counted{-1, -1};  // the last ref / dist index whose clamp count was added
  const auto total = static_cast<uint32_t>(in.pairs.size());
  uint32_t done = 0;
  for (const auto& [r, d] : in.pairs) {
    if (callbacks.cancelled && callbacks.cancelled()) {
      return R::error(OVT_E_CANCELLED, "cancelled");
    }
    Result<std::pair<SourcePicture, SourcePicture>> pics = read_pair(in, r, d);
    if (!pics) {
      return R::error(pics.status(), pics.message());
    }
    const PictureView& ref_view = pics.value().first.view;
    const PictureView& dist_view = pics.value().second.view;
    if (const Result<void> ob = observe_pair(in, callbacks, pics.value(), r, d, last_counted); !ob) {
      return R::error(ob.status(), ob.message());
    }
    if (!pipeline) {
      Result<NormalizationPipeline> created = NormalizationPipeline::create(in.config, ref_view, dist_view);
      if (!created) {
        return R::error(created.status(), created.message());
      }
      pipeline.emplace(std::move(created.value()));
    }
    // SPEC-ASSUMPTION(#1394) point 4: pairs are scored in reference display order; score() gets the distorted id.
    const ovt_FrameId id = pics.value().second.id;
    if (const Result<void> sc = score_pair(in, *pipeline, ref_view, dist_view, id, dispatch.value(), ref_out, dist_out);
        !sc) {
      return R::error(sc.status(), "frame " + std::to_string(r) + ": " + sc.message());
    }
    ++done;
    if (callbacks.progress) {
      callbacks.progress(done, total);
    }
  }
  for (Dispatch& x : dispatch.value()) {
    if (const Result<void> f = finish_one(x); !f) {
      return R::error(f.status(), f.message());
    }
  }
  return R::ok(std::move(pipeline));
}

}  // namespace ovt::metrics
