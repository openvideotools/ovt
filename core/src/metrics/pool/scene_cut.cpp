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
#include <optional>
#include <span>
#include <string>

namespace ovt::metrics::pool {

namespace {

// One plane of a frame: its bytes from the first row to the end of the last (stride·(h − 1) + row bytes).
struct PlaneView {
  std::span<const uint8_t> bytes;
  size_t stride = 0;
  size_t row_bytes = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  [[nodiscard]] std::span<const uint8_t> row(uint32_t y) const { return bytes.subspan(y * stride, row_bytes); }
};

// std::nullopt unless plane `p` has data, a non-zero size and a stride covering a row.
std::optional<PlaneView> plane_view(const ovt_MetricPlanes& f, size_t p) {
  PlaneView v;
  const uint8_t* data = std::to_array(f.data).at(p);
  const int32_t stride = std::to_array(f.stride_bytes).at(p);
  v.width = std::to_array(f.width).at(p);
  v.height = std::to_array(f.height).at(p);
  v.row_bytes = static_cast<size_t>(v.width) * f.sample_bytes;
  if (data == nullptr || v.width == 0 || v.height == 0 || stride < 0 || static_cast<size_t>(stride) < v.row_bytes) {
    return std::nullopt;
  }
  v.stride = static_cast<size_t>(stride);
  v.bytes = std::span<const uint8_t>(data, (v.stride * (v.height - 1)) + v.row_bytes);
  return v;
}

// The frame-level checks; plane_view() checks each plane.
bool frame_ok(const ovt_MetricPlanes& f) noexcept {
  return f.struct_size >= sizeof(ovt_MetricPlanes) && (f.planes == 1 || f.planes == 3) &&
         f.sample_format == OVT_METRIC_SAMPLE_UINT && f.bit_depth >= 8 && f.bit_depth <= 16 &&
         f.sample_bytes == (f.bit_depth > 8 ? 2 : 1);
}

// Σ |a − b| over one row (equal sizes, 1-byte samples or 2-byte little-endian samples).
uint64_t row_sad(std::span<const uint8_t> a, std::span<const uint8_t> b, uint32_t sample_bytes) noexcept {
  uint64_t sad = 0;
  if (sample_bytes == 1) {
    for (size_t x = 0; x < a.size(); ++x) {
      sad += static_cast<uint64_t>(std::abs(static_cast<int>(a[x]) - static_cast<int>(b[x])));
    }
    return sad;
  }
  for (size_t x = 0; x + 1 < a.size(); x += 2) {
    uint16_t va = 0;
    uint16_t vb = 0;
    std::memcpy(&va, a.subspan(x, 2).data(), sizeof va);
    std::memcpy(&vb, b.subspan(x, 2).data(), sizeof vb);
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
  std::array<PlaneView, 3> views{};
  for (size_t p = 0; p < frame.planes; ++p) {
    const std::optional<PlaneView> v = plane_view(frame, p);
    if (!v) {
      return OVT_E_INVALID_ARG;
    }
    views.at(p) = *v;
  }
  bool same_shape = have_prev_ && frame.planes == planes_ && frame.bit_depth == bit_depth_;
  for (size_t p = 0; same_shape && p < frame.planes; ++p) {
    same_shape = views.at(p).width == prev_.at(p).width && views.at(p).height == prev_.at(p).height;
  }

  double score = 0.0;
  if (same_shape) {
    uint64_t sad = 0;
    uint64_t count = 0;
    for (size_t p = 0; p < sad_planes(frame); ++p) {
      const Plane& prev = prev_.at(p);
      const PlaneView& cur = views.at(p);
      const std::span<const uint8_t> prev_bytes(prev.samples);
      for (uint32_t y = 0; y < prev.height; ++y) {
        sad += row_sad(prev_bytes.subspan(y * cur.row_bytes, cur.row_bytes), cur.row(y), sample_bytes_);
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
    const PlaneView& src = views.at(p);
    dst.width = src.width;
    dst.height = src.height;
    dst.samples.resize(src.row_bytes * src.height);
    const std::span<uint8_t> dst_bytes(dst.samples);
    for (uint32_t y = 0; y < dst.height; ++y) {
      const std::span<const uint8_t> row = src.row(y);
      std::copy(row.begin(), row.end(), dst_bytes.subspan(y * src.row_bytes, src.row_bytes).begin());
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
