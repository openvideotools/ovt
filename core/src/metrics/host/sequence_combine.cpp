// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Chunk overlap and host-made sequence scores (see sequence_combine.h).

#include "metrics/host/sequence_combine.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/vmaf/vmaf_host.h"

namespace ovt::metrics {
namespace {

std::unique_ptr<ovt::fb::FrameScoreT> sequence_of(std::vector<double> values) {
  auto fs = std::make_unique<ovt::fb::FrameScoreT>();
  fs->values = std::move(values);  // no `frame`: a sequence-level score (§9.2.2 rule 3)
  return fs;
}

// psnr_finish(): [apsnr_y, apsnr_u, apsnr_v, apsnr_jvet] from the per-frame MSE (psnr_metric.h).
std::unique_ptr<ovt::fb::FrameScoreT> psnr_combined(const ScoredMetric& m) {
  std::vector<const std::vector<double>*> values;
  values.reserve(m.frames.size());
  for (const auto& fs : m.frames) {
    values.push_back(&fs->values);
  }
  std::optional<std::vector<double>> seq = psnr_sequence(m.options_json, m.bit_depth, m.planes, values);
  return seq ? sequence_of(std::move(*seq)) : nullptr;
}

// identity_finish(): [frames_identical, frames_total, sha256_match]; a frame is identical when its `all` fraction is
// exactly 1 (every sample equal, the kernel's equal == total).
std::unique_ptr<ovt::fb::FrameScoreT> identity_combined(const ScoredMetric& m) {
  uint64_t identical = 0;
  for (const auto& fs : m.frames) {
    if (fs->values.size() >= 4 && fs->values[3] == 1.0) {
      ++identical;
    }
  }
  const auto frames = static_cast<double>(m.frames.size());
  return sequence_of({static_cast<double>(identical), frames, identical == m.frames.size() ? 1.0 : 0.0});
}

// si_ti_finish(): [si_max, ti_max, si_mean, ti_mean] with the kernel's accumulation: the first frame of the range has
// no TI (NaN), every later frame's TI counts, maxima by std::max from the first value, sums left to right.
std::unique_ptr<ovt::fb::FrameScoreT> si_ti_combined(const ScoredMetric& m) {
  constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
  double si_max = kNaN;
  double ti_max = kNaN;
  double si_sum = 0.0;
  double ti_sum = 0.0;
  uint64_t ti_frames = 0;
  for (size_t k = 0; k < m.frames.size(); ++k) {
    const std::vector<double>& v = m.frames[k]->values;
    if (v.size() < 2) {
      return nullptr;
    }
    si_max = k == 0 ? v[0] : std::max(si_max, v[0]);
    si_sum += v[0];
    if (k != 0) {
      ti_max = ti_frames == 0 ? v[1] : std::max(ti_max, v[1]);
      ti_sum += v[1];
      ++ti_frames;
    }
  }
  const double ti_mean = ti_frames == 0 ? kNaN : ti_sum / static_cast<double>(ti_frames);
  return sequence_of({si_max, ti_max, si_sum / static_cast<double>(m.frames.size()), ti_mean});
}

}  // namespace

std::optional<ChunkOverlap> chunk_overlap(const MetricPlugin& plugin) {
  // SPEC-ASSUMPTION(#1394) rulings (d) and (e): a host table for the in-tree ids. si_ti's TI reads the previous frame
  // (lookbehind 1); the libvmaf model ids need one frame on each side (vmaf_host.h); every other in-tree kernel
  // scores a frame on its own. A loaded plugin cannot declare its overlap (MetricDescriptor has no field for it),
  // so it is never chunked.
  if (vmaf::metric_api(plugin.id) == plugin.api) {
    const vmaf::Overlap o = vmaf::overlap(plugin.id);
    return ChunkOverlap{o.lookbehind, o.lookahead};
  }
  if (!plugin.path.empty()) {
    return std::nullopt;
  }
  if (plugin.id == "si_ti") {
    return ChunkOverlap{1, 0};
  }
  return ChunkOverlap{0, 0};
}

bool host_combines(const MetricPlugin& plugin) {
  return plugin.path.empty() && (plugin.id == "psnr" || plugin.id == "identity" || plugin.id == "si_ti");
}

std::unique_ptr<ovt::fb::FrameScoreT> combine_sequence(const ScoredMetric& m) {
  if (m.plugin == nullptr || m.frames.empty() || !host_combines(*m.plugin)) {
    return nullptr;
  }
  if (m.plugin->id == "psnr") {
    return psnr_combined(m);
  }
  if (m.plugin->id == "identity") {
    return identity_combined(m);
  }
  return si_ti_combined(m);
}

}  // namespace ovt::metrics
