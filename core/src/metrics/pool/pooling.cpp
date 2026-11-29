// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Pooled statistics (chapter 9 §9.8.1; WI-3.311). See pooling.h.

#include "metrics/pool/pooling.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace ovt::metrics::pool {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// The non-NaN values of component `k` over `frames`, in frame order.
std::vector<double> component(std::span<const ovt::fb::FrameScoreT* const> frames, size_t k) {
  std::vector<double> out;
  out.reserve(frames.size());
  for (const ovt::fb::FrameScoreT* f : frames) {
    if (f != nullptr && k < f->values.size() && !std::isnan(f->values[k])) {
      out.push_back(f->values[k]);
    }
  }
  return out;
}

size_t component_count(std::span<const ovt::fb::FrameScoreT* const> frames) noexcept {
  size_t n = 0;
  for (const ovt::fb::FrameScoreT* f : frames) {
    if (f != nullptr) {
      n = std::max(n, f->values.size());
    }
  }
  return n;
}

std::vector<const ovt::fb::FrameScoreT*> pointers(const std::vector<std::unique_ptr<ovt::fb::FrameScoreT>>& frames) {
  std::vector<const ovt::fb::FrameScoreT*> out;
  out.reserve(frames.size());
  for (const auto& f : frames) {
    out.push_back(f.get());
  }
  return out;
}

std::unique_ptr<ovt::fb::PoolingResultT> make_result(std::span<const ovt::fb::FrameScoreT* const> frames,
                                                     const PoolRequest& req, ovt::fb::PoolingMethod method,
                                                     int32_t scene_index) {
  auto r = std::make_unique<ovt::fb::PoolingResultT>();
  r->method = req.method;
  r->percentile = req.method == ovt::fb::PoolingMethod::Percentile ? req.percentile : 0.0F;
  r->scene_index = scene_index;
  const size_t n = component_count(frames);
  r->values.reserve(n);
  for (size_t k = 0; k < n; ++k) {
    r->values.push_back(pool_one(component(frames, k), method, req.percentile));
  }
  r->frames_used = pool_fixed(frames).frames_used;
  return r;
}

// (Σ f(v_i)) / n, summed in input order; NaN when empty.
template <typename F>
double mean_of(std::span<const double> v, F f) noexcept {
  double sum = 0.0;
  for (const double x : v) {
    sum += f(x);
  }
  return v.empty() ? kNaN : sum / static_cast<double>(v.size());
}

}  // namespace

double mean(std::span<const double> v) noexcept {
  return mean_of(v, [](double x) { return x; });
}

double harmonic_mean(std::span<const double> v) noexcept {
  if (v.empty()) {
    return kNaN;
  }
  // libvmaf 3.0.0 src/libvmaf.c vmaf_feature_score_pooled(): `i_sum += 1. / (s + 1.)` per picture, then
  // `pic_cnt / i_sum - 1.0` with an unsigned pic_cnt.
  double i_sum = 0.0;
  for (const double s : v) {
    i_sum += 1. / (s + 1.);
  }
  return static_cast<double>(static_cast<unsigned>(v.size())) / i_sum - 1.0;
}

double quantile_sorted(std::span<const double> sorted, double p) noexcept {
  if (sorted.empty() || std::isnan(p)) {
    return kNaN;
  }
  const double h = static_cast<double>(sorted.size() - 1) * std::clamp(p, 0.0, 1.0);
  const double lo_f = std::floor(h);
  const auto lo = static_cast<size_t>(lo_f);
  const size_t hi = std::min(lo + 1, sorted.size() - 1);
  const double frac = h - lo_f;
  return sorted[lo] + (frac * (sorted[hi] - sorted[lo]));
}

double population_std(std::span<const double> v) noexcept {
  const double m = mean(v);
  return std::sqrt(mean_of(v, [m](double x) { return (x - m) * (x - m); }));
}

double pool_one(std::span<const double> v, ovt::fb::PoolingMethod method, float percentile) noexcept {
  if (v.empty()) {
    return kNaN;
  }
  using M = ovt::fb::PoolingMethod;
  switch (method) {
    case M::Mean:
      return mean(v);
    case M::HarmonicMean:
      return harmonic_mean(v);
    case M::GeometricMean:
      return std::any_of(v.begin(), v.end(), [](double x) { return !(x > 0.0); })
                 ? kNaN
                 : std::exp(mean_of(v, [](double x) { return std::log(x); }));
    case M::Min:
      return *std::min_element(v.begin(), v.end());
    case M::Max:
      return *std::max_element(v.begin(), v.end());
    case M::Median:
    case M::Percentile: {
      std::vector<double> sorted(v.begin(), v.end());
      std::sort(sorted.begin(), sorted.end());
      return quantile_sorted(sorted, method == M::Median ? 0.5 : static_cast<double>(percentile) / 100.0);
    }
    case M::LogMean:
      return 10.0 * std::log10(mean_of(v, [](double x) { return std::pow(10.0, x / 10.0); }));
    case M::MinkowskiP4:
      return std::pow(mean_of(v, [](double x) { return x * x * x * x; }), 0.25);
    case M::PerScene:
      return kNaN;
  }
  return kNaN;
}

PooledStats pool_fixed(std::span<const ovt::fb::FrameScoreT* const> frames) {
  PooledStats s;
  const size_t n = component_count(frames);
  for (size_t k = 0; k < n; ++k) {
    std::vector<double> v = component(frames, k);
    s.mean.push_back(mean(v));
    s.harmonic.push_back(harmonic_mean(v));
    s.std.push_back(population_std(v));
    std::sort(v.begin(), v.end());
    s.min.push_back(v.empty() ? kNaN : v.front());
    s.p1.push_back(quantile_sorted(v, 0.01));
    s.p5.push_back(quantile_sorted(v, 0.05));
  }
  for (const ovt::fb::FrameScoreT* f : frames) {
    if (f == nullptr) {
      continue;
    }
    const bool complete = f->values.size() == n &&
                          std::none_of(f->values.begin(), f->values.end(), [](double x) { return std::isnan(x); });
    if (complete && n > 0) {
      ++s.frames_used;
    } else {
      ++s.frames_excluded;
    }
  }
  return s;
}

PooledStats pool_fixed(const std::vector<std::unique_ptr<ovt::fb::FrameScoreT>>& frames) {
  const auto p = pointers(frames);
  return pool_fixed(std::span<const ovt::fb::FrameScoreT* const>(p));
}

std::vector<std::unique_ptr<ovt::fb::PoolingResultT>> pooling_results(const ovt::fb::MetricsResultT& result,
                                                                      std::span<const PoolRequest> requests) {
  std::vector<std::unique_ptr<ovt::fb::PoolingResultT>> out;
  const auto all = pointers(result.frames);
  for (const PoolRequest& req : requests) {
    if (req.method != ovt::fb::PoolingMethod::PerScene) {
      out.push_back(make_result(all, req, req.method, -1));
      continue;
    }
    for (const auto& scene : result.scenes) {
      if (scene == nullptr) {
        continue;
      }
      std::vector<const ovt::fb::FrameScoreT*> in_scene;
      for (const ovt::fb::FrameScoreT* f : all) {
        if (f == nullptr || f->frame == nullptr) {
          continue;
        }
        const int32_t d = f->frame->display_index();
        if (d >= scene->first_display_index && d <= scene->last_display_index) {
          in_scene.push_back(f);
        }
      }
      out.push_back(make_result(in_scene, req, ovt::fb::PoolingMethod::Mean, static_cast<int32_t>(scene->index)));
    }
  }
  return out;
}

void pool_result(ovt::fb::MetricsResultT& result, std::span<const PoolRequest> requests) {
  store_fixed(pool_fixed(result.frames), result);
  for (auto& r : pooling_results(result, requests)) {
    result.pooling.push_back(std::move(r));
  }
}

}  // namespace ovt::metrics::pool
