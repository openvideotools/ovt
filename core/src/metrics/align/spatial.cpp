// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Spatial alignment (chapter 9 §9.3.2; WI-3.305).

#include "metrics/align/spatial.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

namespace ovt::metrics::align {
namespace {

// SPEC-ASSUMPTION(#1341): one window for all candidates, border = max_shift_px + 2; shift sign; see the issue.
constexpr int kBorder = 2;  // samples excluded from the MSE window on every side, beyond the shift range

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): strided luma rows; the caller owns the geometry.
uint32_t sample_at(const LumaPlane& p, uint32_t x, uint32_t y) noexcept {
  const uint8_t* row = p.data + static_cast<ptrdiff_t>(y) * p.stride_bytes;
  if (p.sample_bytes == 1) {
    return row[x];
  }
  uint16_t v = 0;
  std::memcpy(&v, row + static_cast<size_t>(x) * 2U, sizeof v);
  return v;
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

// Sum of squared differences between ref(x, y) and dist(x + dx, y + dy) over [b, w - b) x [b, h - b).
uint64_t sse_of(const FramePair& f, int dx, int dy, uint32_t b) noexcept {
  uint64_t sse = 0;
  for (uint32_t y = b; y < f.ref.height - b; ++y) {
    const auto yd = static_cast<uint32_t>(static_cast<int64_t>(y) + dy);
    for (uint32_t x = b; x < f.ref.width - b; ++x) {
      const auto xd = static_cast<uint32_t>(static_cast<int64_t>(x) + dx);
      const int64_t d = static_cast<int64_t>(sample_at(f.ref, x, y)) - static_cast<int64_t>(sample_at(f.dist, xd, yd));
      sse += static_cast<uint64_t>(d * d);
    }
  }
  return sse;
}

// SPEC-ASSUMPTION(#1375): the catalogue text gains the chroma clause when the shift is not a multiple of the chroma
// subsampling (Reviewer D on #1342: the user must learn that chroma values are approximate, #1341 rules out a
// resample).
std::string shift_message(int dx, int dy, uint8_t chroma_format) {
  std::string m =
      "distorted stream is shifted by (" + std::to_string(dx) + "," + std::to_string(dy) + ") samples; crop adjusted";
  const int sub_w = chroma_format == 1 || chroma_format == 2 ? 2 : 1;
  const int sub_h = chroma_format == 1 ? 2 : 1;
  if (dx % sub_w != 0 || dy % sub_h != 0) {
    m += "; chroma is compared at the nearest whole chroma sample, so chroma metric values are approximate (up to half "
         "a chroma sample off)";
  }
  return m;
}

}  // namespace

LumaPlane luma_of(const PictureView& picture) noexcept {
  return {picture.data[0], picture.stride[0], picture.plane_w[0], picture.plane_h[0], picture.sample_bytes};
}

Result<SpatialConfig> spatial_config_from_json(const nlohmann::json& resolved) {
  try {
    const auto& s = resolved.at("spatial");
    SpatialConfig c;
    c.search = s.at("mode").get<std::string>() == "search";
    c.max_shift_px = s.at("max_shift_px").get<int>();
    return Result<SpatialConfig>::ok(c);
  } catch (const nlohmann::json::exception& e) {
    return Result<SpatialConfig>::error(OVT_E_INVALID_ARG, std::string("spatial config: ") + e.what());
  }
}

std::vector<uint32_t> select_best_pairs(std::span<const double> scores, size_t count) {
  std::vector<uint32_t> idx(scores.size());
  std::iota(idx.begin(), idx.end(), 0U);
  std::stable_sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) { return scores[a] > scores[b]; });
  idx.resize(std::min(count, idx.size()));
  return idx;
}

Result<void> align_spatial(const SpatialConfig& config, std::span<const FramePair> pairs, AlignmentReport& report,
                           std::vector<AlignDiagnostic>& diagnostics, uint8_t chroma_format) {
  if (!config.search) {
    return Result<void>::ok();
  }
  if (config.max_shift_px < 0 || config.max_shift_px > 8) {
    return Result<void>::error(OVT_E_INVALID_ARG, "spatial alignment: max_shift_px outside 0..8");
  }
  const auto b = static_cast<uint32_t>(config.max_shift_px + kBorder);
  for (const FramePair& f : pairs) {
    if (f.ref.data == nullptr || f.dist.data == nullptr || f.ref.width != f.dist.width ||
        f.ref.height != f.dist.height || f.ref.sample_bytes != f.dist.sample_bytes ||
        (f.ref.sample_bytes != 1 && f.ref.sample_bytes != 2) ||
        (f.dist.sample_bytes != 1 && f.dist.sample_bytes != 2) || f.ref.width <= 2 * b || f.ref.height <= 2 * b) {
      return Result<void>::error(OVT_E_INVALID_ARG, "spatial alignment: invalid frame pair");
    }
  }
  // Candidates by growing |dx| + |dy| (then dy, dx), so a strict "<" keeps the smaller shift on a tie.
  std::vector<std::pair<int, int>> cand;
  for (int dy = -config.max_shift_px; dy <= config.max_shift_px; ++dy) {
    for (int dx = -config.max_shift_px; dx <= config.max_shift_px; ++dx) {
      cand.emplace_back(dx, dy);
    }
  }
  std::stable_sort(cand.begin(), cand.end(), [](const auto& l, const auto& r) {
    return std::abs(l.first) + std::abs(l.second) < std::abs(r.first) + std::abs(r.second);
  });
  std::pair<int, int> best{0, 0};
  if (!pairs.empty()) {
    uint64_t best_sse = 0;
    bool first = true;
    for (const auto& [dx, dy] : cand) {
      uint64_t sse = 0;
      for (const FramePair& f : pairs) {
        sse += sse_of(f, dx, dy, b);
      }
      if (first || sse < best_sse) {
        best_sse = sse;
        best = {dx, dy};
        first = false;
      }
    }
  }
  report.shift_x = best.first;
  report.shift_y = best.second;
  if (best.first != 0 || best.second != 0) {
    diagnostics.push_back({"VQ-ALIGN-0002", 1, shift_message(best.first, best.second, chroma_format)});
  }
  return Result<void>::ok();
}

void write_back_shift(nlohmann::json& resolved, const AlignmentReport& report) {
  resolved["spatial"]["shift_x"] = report.shift_x;
  resolved["spatial"]["shift_y"] = report.shift_y;
}

ShiftWindows shift_windows(uint32_t width, uint32_t height, int shift_x, int shift_y) noexcept {
  const int w = static_cast<int>(width) - std::abs(shift_x);
  const int h = static_cast<int>(height) - std::abs(shift_y);
  return {{std::max(0, -shift_x), std::max(0, -shift_y), w, h}, {std::max(0, shift_x), std::max(0, shift_y), w, h}};
}

}  // namespace ovt::metrics::align
