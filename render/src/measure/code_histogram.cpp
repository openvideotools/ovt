// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The code-value histogram of the visible region (FR-PLN-006, WI-1.471). See code_histogram.h.

#include "measure/code_histogram.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ovt/render/picture.h"
#include "ovt/render/video_surface.h"

namespace ovt::render::detail {

namespace {

constexpr unsigned kMaxBitDepth = 16;
constexpr unsigned kReferenceBitDepth = 8;
constexpr uint32_t kLimitedLow = 16;
constexpr uint32_t kLimitedHighLuma = 235;
constexpr uint32_t kLimitedHighChroma = 240;

uint32_t shift_code(uint32_t code8, unsigned bit_depth) {
  return bit_depth >= kReferenceBitDepth ? code8 << (bit_depth - kReferenceBitDepth)
                                         : code8 >> (kReferenceBitDepth - bit_depth);
}

// floor(v * num / den) and ceil(v * num / den) for v, num >= 0, den > 0, in 64 bits.
int64_t scale_floor(int64_t v, int64_t num, int64_t den) {
  return (v * num) / den;
}
int64_t scale_ceil(int64_t v, int64_t num, int64_t den) {
  return ((v * num) + den - 1) / den;
}

// Counts the samples of `r` (inside the plane) row by row; `bytes` are the plane's rows, stride_bytes apart.
void count_rows(const PlaneData& p, const SampleRect& r, uint32_t max_code, std::vector<uint32_t>& counts) {
  const std::span<const uint8_t> bytes(static_cast<const uint8_t*>(p.data),
                                       static_cast<size_t>(p.stride_bytes) * p.height);
  const size_t width = static_cast<size_t>(r.x1 - r.x0) * p.sample_bytes;
  for (int y = r.y0; y < r.y1; ++y) {
    const std::span<const uint8_t> row =
        bytes.subspan((static_cast<size_t>(y) * p.stride_bytes) + (static_cast<size_t>(r.x0) * p.sample_bytes), width);
    if (p.sample_bytes == 1) {
      for (const uint8_t code : row) {
        ++counts[std::min<uint32_t>(code, max_code)];
      }
    } else {
      for (size_t i = 0; i + 1 < row.size(); i += 2) {
        // little-endian, LSB-aligned (§10.2.1)
        const uint32_t code = static_cast<uint32_t>(row[i]) | (static_cast<uint32_t>(row[i + 1]) << 8U);
        ++counts[std::min(code, max_code)];
      }
    }
  }
}

}  // namespace

SampleRect picture_area(const Picture& pic, bool show_cropped) {
  const ovt::fb::Rect& crop = pic.crop;
  if (show_cropped && crop.w() > 0 && crop.h() > 0) {
    return SampleRect{crop.x(), crop.y(), crop.x() + crop.w(), crop.y() + crop.h()};
  }
  return SampleRect{0, 0, static_cast<int>(pic.coded_width), static_cast<int>(pic.coded_height)};
}

ViewState resolve_fit(const ViewState& view, int vp_w, int vp_h, const SampleRect& area) {
  if (view.zoom > 0.0) {
    return view;
  }
  ViewState v = view;
  const double pw = area.empty() ? 1.0 : static_cast<double>(area.x1 - area.x0);
  const double ph = area.empty() ? 1.0 : static_cast<double>(area.y1 - area.y0);
  v.zoom = std::min(static_cast<double>(vp_w) / pw, static_cast<double>(vp_h) / ph);
  v.pan_x = static_cast<double>(area.x0) + (pw / 2.0);
  v.pan_y = static_cast<double>(area.y0) + (ph / 2.0);
  return v;
}

SampleRect visible_samples(const ViewState& view, int vp_w, int vp_h, const SampleRect& area) {
  if (vp_w <= 0 || vp_h <= 0 || view.zoom <= 0.0 || area.empty()) {
    return {};
  }
  // §10.2.3: ix = pan_x + (px − w/2) / zoom, for the viewport's edges px = 0 and px = w.
  const double ix0 = view.pan_x - ((vp_w / 2.0) / view.zoom);
  const double ix1 = view.pan_x + ((vp_w / 2.0) / view.zoom);
  const double iy0 = view.pan_y - ((vp_h / 2.0) / view.zoom);
  const double iy1 = view.pan_y + ((vp_h / 2.0) / view.zoom);
  auto lo = [](double v, int min_v, int max_v) {
    return static_cast<int>(std::clamp(std::floor(v), static_cast<double>(min_v), static_cast<double>(max_v)));
  };
  auto hi = [](double v, int min_v, int max_v) {
    return static_cast<int>(std::clamp(std::ceil(v), static_cast<double>(min_v), static_cast<double>(max_v)));
  };
  const SampleRect r{lo(ix0, area.x0, area.x1), lo(iy0, area.y0, area.y1), hi(ix1, area.x0, area.x1),
                     hi(iy1, area.y0, area.y1)};
  return r.empty() ? SampleRect{} : r;
}

RangeMarkers range_markers(int plane, unsigned bit_depth, bool full_range) {
  if (full_range) {
    const unsigned bd = std::clamp(bit_depth, 1U, kMaxBitDepth);
    return RangeMarkers{0, (1U << bd) - 1U, true};
  }
  return RangeMarkers{shift_code(kLimitedLow, bit_depth),
                      shift_code(plane == 0 ? kLimitedHighLuma : kLimitedHighChroma, bit_depth), false};
}

CodeHistogram code_histogram(const Picture& pic, int plane, const SampleRect& luma) {
  CodeHistogram out;
  const unsigned bd = pic.color.bit_depth;
  if (plane < 0 || plane > 2 || plane >= static_cast<int>(pic.num_planes) || bd == 0 || bd > kMaxBitDepth ||
      pic.coded_width == 0 || pic.coded_height == 0) {
    return out;
  }
  const PlaneData& p = pic.planes[static_cast<size_t>(plane)];
  const unsigned want_bytes = bd <= kReferenceBitDepth ? 1U : 2U;
  if (p.data == nullptr || p.width == 0 || p.height == 0 || p.sample_bytes != want_bytes ||
      p.stride_bytes < p.width * p.sample_bytes) {
    return out;
  }
  const SampleRect clipped{std::max(luma.x0, 0), std::max(luma.y0, 0),
                           std::min(luma.x1, static_cast<int>(pic.coded_width)),
                           std::min(luma.y1, static_cast<int>(pic.coded_height))};
  if (clipped.empty()) {
    return out;
  }
  // The plane samples covering the luma region (the probe's mapping, PictureHost::codeValues).
  const SampleRect r{static_cast<int>(scale_floor(clipped.x0, p.width, pic.coded_width)),
                     static_cast<int>(scale_floor(clipped.y0, p.height, pic.coded_height)),
                     static_cast<int>(std::min<int64_t>(scale_ceil(clipped.x1, p.width, pic.coded_width), p.width)),
                     static_cast<int>(std::min<int64_t>(scale_ceil(clipped.y1, p.height, pic.coded_height), p.height))};
  if (r.empty()) {
    return out;
  }
  const uint32_t max_code = (1U << bd) - 1U;
  out.counts.assign(static_cast<size_t>(max_code) + 1U, 0);
  count_rows(p, r, max_code, out.counts);
  out.plane = plane;
  out.bit_depth = bd;
  out.region = r;
  out.samples = static_cast<uint64_t>(r.area());
  out.peak = *std::max_element(out.counts.begin(), out.counts.end());
  out.markers = range_markers(plane, bd, pic.color.full_range != 0);
  return out;
}

}  // namespace ovt::render::detail
