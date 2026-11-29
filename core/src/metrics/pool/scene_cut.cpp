// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// FFmpeg scdet re-implementation (chapter 9 §9.8.2; WI-3.311), written from §9.8.2 and FFmpeg 7.1's vf_scdet.c
// config_input()/get_scene_score()/activate(). See scene_cut.h.

#include "metrics/pool/scene_cut.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>

namespace ovt::metrics::pool {

namespace {

bool frame_ok(const ovt_MetricPlanes& f) noexcept {
  if (f.struct_size < sizeof(ovt_MetricPlanes) || (f.planes != 1 && f.planes != 3) ||
      f.sample_format != OVT_METRIC_SAMPLE_UINT || f.bit_depth < 8 || f.bit_depth > 16 ||
      f.sample_bytes != (f.bit_depth > 8 ? 2 : 1)) {
    return false;
  }
  for (size_t p = 0; p < f.planes; ++p) {
    // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index)
    const auto row_bytes = static_cast<int64_t>(f.width[p]) * f.sample_bytes;
    if (f.data[p] == nullptr || f.width[p] == 0 || f.height[p] == 0 || f.stride_bytes[p] < row_bytes) {
      return false;
    }
    // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
  }
  return true;
}

// Σ |a − b| over one row of `n` samples.
uint64_t row_sad(const uint8_t* a, const uint8_t* b, size_t n, uint32_t sample_bytes) noexcept {
  uint64_t sad = 0;
  if (sample_bytes == 1) {
    for (size_t x = 0; x < n; ++x) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      sad += static_cast<uint64_t>(std::abs(static_cast<int>(a[x]) - static_cast<int>(b[x])));
    }
    return sad;
  }
  for (size_t x = 0; x < n; ++x) {
    uint16_t va = 0;
    uint16_t vb = 0;
    std::memcpy(&va, a + (2 * x), sizeof va);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    std::memcpy(&vb, b + (2 * x), sizeof vb);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    sad += static_cast<uint64_t>(std::abs(static_cast<int>(va) - static_cast<int>(vb)));
  }
  return sad;
}

// SPEC-ASSUMPTION(#850): the planes scdet sums. vf_scdet.c config_input() sets nb_planes = 1 for a planar
// non-RGB format with >= 3 components (YUV: luma only) and av_pix_fmt_count_planes() otherwise (gray: 1, planar
// RGB: all three). §9.8.2 and D31 say "all planes", which FFmpeg 6.1 and 7.1.1 do not do, and acceptance test 2
// compares with FFmpeg. Three planes count as RGB when the colour description is set and says MatrixCoefficients 0.
size_t sad_planes(const ovt_MetricPlanes& f) noexcept {
  const bool rgb = f.color.struct_size != 0 && f.color.matrix == 0;
  return f.planes == 3 && rgb ? 3 : 1;
}

}  // namespace

SceneCutDetector::SceneCutDetector(double threshold) noexcept : threshold_(threshold) {}

void SceneCutDetector::reset() noexcept {
  have_prev_ = false;
  prev_mafd_ = 0.0;
}

ovt_status SceneCutDetector::push(const ovt_MetricPlanes& frame, SceneFrame& out) {
  if (!frame_ok(frame)) {
    return OVT_E_INVALID_ARG;
  }
  bool same_shape = have_prev_ && frame.planes == planes_ && frame.bit_depth == bit_depth_;
  for (size_t p = 0; same_shape && p < frame.planes; ++p) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index)
    same_shape = frame.width[p] == prev_.at(p).width && frame.height[p] == prev_.at(p).height;
  }

  double score = 0.0;
  if (same_shape) {
    uint64_t sad = 0;
    uint64_t count = 0;
    for (size_t p = 0; p < sad_planes(frame); ++p) {
      const Plane& prev = prev_.at(p);
      const size_t row_bytes = static_cast<size_t>(prev.width) * sample_bytes_;
      for (uint32_t y = 0; y < prev.height; ++y) {
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
        const uint8_t* cur = frame.data[p] + (static_cast<ptrdiff_t>(y) * frame.stride_bytes[p]);
        sad += row_sad(prev.samples.data() + (y * row_bytes), cur, prev.width, sample_bytes_);
        // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
      }
      count += static_cast<uint64_t>(prev.width) * prev.height;
    }
    // vf_scdet.c: mafd = (double)sad * 100.0 / count / (1ULL << bitdepth); diff = fabs(mafd - prev_mafd);
    // ret = av_clipf(FFMIN(mafd, diff), 0, 100.) -- av_clipf takes and returns float.
    const double mafd =
        static_cast<double>(sad) * 100.0 / static_cast<double>(count) / static_cast<double>(uint64_t{1} << bit_depth_);
    const double diff = std::fabs(mafd - prev_mafd_);
    score = static_cast<double>(std::clamp(static_cast<float>(std::min(mafd, diff)), 0.0F, 100.0F));
    prev_mafd_ = mafd;
  }

  // The current frame becomes the predecessor.
  planes_ = frame.planes;
  bit_depth_ = frame.bit_depth;
  sample_bytes_ = frame.sample_bytes;
  for (size_t p = 0; p < frame.planes; ++p) {
    Plane& dst = prev_.at(p);
    dst.width = frame.width[p];    // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    dst.height = frame.height[p];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    const size_t row_bytes = static_cast<size_t>(dst.width) * sample_bytes_;
    dst.samples.resize(row_bytes * dst.height);
    for (uint32_t y = 0; y < dst.height; ++y) {
      // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
      std::memcpy(dst.samples.data() + (y * row_bytes),
                  frame.data[p] + (static_cast<ptrdiff_t>(y) * frame.stride_bytes[p]), row_bytes);
      // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
  for (size_t p = frame.planes; p < prev_.size(); ++p) {
    prev_.at(p) = Plane{};
  }
  have_prev_ = true;

  out.mafd = prev_mafd_;
  out.score = score;
  out.cut = score >= threshold_;
  return OVT_OK;
}

std::vector<uint32_t> cuts_from_motion(std::span<const double> motion2, double threshold) {
  std::vector<uint32_t> cuts;
  for (size_t t = 1; t < motion2.size(); ++t) {
    if (motion2[t] >= threshold) {
      cuts.push_back(static_cast<uint32_t>(t));
    }
  }
  return cuts;
}

std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> scene_segments(std::span<const int32_t> cuts,
                                                                    std::span<const double> scores,
                                                                    int32_t first_display_index,
                                                                    int32_t last_display_index,
                                                                    std::string_view method) {
  std::vector<std::unique_ptr<ovt::fb::SceneSegmentT>> out;
  if (last_display_index < first_display_index) {
    return out;
  }
  auto open = [&](int32_t first, double boundary) {
    auto s = std::make_unique<ovt::fb::SceneSegmentT>();
    s->index = static_cast<uint32_t>(out.size());
    s->first_display_index = first;
    s->last_display_index = last_display_index;
    s->boundary_score = static_cast<float>(boundary);
    s->method = std::string(method);
    out.push_back(std::move(s));
  };
  open(first_display_index, 0.0);
  for (size_t i = 0; i < cuts.size(); ++i) {
    const int32_t c = cuts[i];
    if (c <= out.back()->first_display_index || c > last_display_index) {
      continue;
    }
    out.back()->last_display_index = c - 1;
    open(c, i < scores.size() ? scores[i] : 0.0);
  }
  return out;
}

}  // namespace ovt::metrics::pool
