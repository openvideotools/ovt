// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The zimg wrapper of the normalisation stage (chapter 9 §9.2.4 "zimg usage"; WI-3.302).

#include "metrics/normalize/zimg_convert.h"

#include <zimg.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace ovt::metrics {

namespace {

constexpr size_t kAlign = 64;
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();

zimg_resample_filter_e to_zimg(ResizeFilter f) noexcept {
  switch (f) {
    case ResizeFilter::Point:
      return ZIMG_RESIZE_POINT;
    case ResizeFilter::Bilinear:
      return ZIMG_RESIZE_BILINEAR;
    case ResizeFilter::Lanczos:
      return ZIMG_RESIZE_LANCZOS;
    case ResizeFilter::Spline36:
      return ZIMG_RESIZE_SPLINE36;
    case ResizeFilter::Bicubic:
      break;
  }
  return ZIMG_RESIZE_BICUBIC;
}

zimg_dither_type_e to_zimg(DitherKind d) noexcept {
  switch (d) {
    case DitherKind::None:
      return ZIMG_DITHER_NONE;
    case DitherKind::Ordered:
      return ZIMG_DITHER_ORDERED;
    case DitherKind::Random:
      return ZIMG_DITHER_RANDOM;
    case DitherKind::ErrorDiffusion:
      break;
  }
  return ZIMG_DITHER_ERROR_DIFFUSION;
}

// §9.2.4: 1 -> LEFT, 2 -> CENTER, 3 -> TOP_LEFT; unknown (0) is treated as left (H.264/HEVC 4:2:0 convention).
zimg_chroma_location_e map_siting(uint8_t siting) noexcept {
  switch (siting) {
    case 2:
      return ZIMG_CHROMA_CENTER;
    case 3:
      return ZIMG_CHROMA_TOP_LEFT;
    default:
      return ZIMG_CHROMA_LEFT;
  }
}

unsigned log2_subsample(uint8_t chroma_format, bool horizontal) noexcept {
  if (chroma_format == 1) {
    return 1U;
  }
  if (chroma_format == 2) {
    return horizontal ? 1U : 0U;
  }
  return 0U;
}

zimg_image_format to_zimg(const ZimgFormat& f) {
  zimg_image_format z{};
  zimg_image_format_default(&z, ZIMG_API_VERSION);
  z.width = f.width;
  z.height = f.height;
  z.pixel_type = f.float32 ? ZIMG_PIXEL_FLOAT : f.bit_depth <= 8 ? ZIMG_PIXEL_BYTE : ZIMG_PIXEL_WORD;
  z.depth = f.float32 ? 32U : f.bit_depth;
  z.subsample_w = log2_subsample(f.chroma_format, true);
  z.subsample_h = log2_subsample(f.chroma_format, false);
  if (f.chroma_format == 0) {
    z.color_family = ZIMG_COLOR_GREY;
  } else if (f.matrix == 0 && f.chroma_format == 3) {
    z.color_family = ZIMG_COLOR_RGB;  // H.273 matrix 0 = identity (GBR)
  } else {
    z.color_family = ZIMG_COLOR_YUV;
  }
  z.matrix_coefficients = static_cast<zimg_matrix_coefficients_e>(f.matrix);
  z.transfer_characteristics = static_cast<zimg_transfer_characteristics_e>(f.transfer);
  z.color_primaries = static_cast<zimg_color_primaries_e>(f.primaries);
  z.pixel_range = f.full_range ? ZIMG_RANGE_FULL : ZIMG_RANGE_LIMITED;
  z.chroma_location = map_siting(f.chroma_siting);
  return z;
}

std::string last_error() {
  std::array<char, 256> buf{};
  const zimg_error_code_e code = zimg_get_last_error(buf.data(), buf.size());
  return std::string(buf.data()) + " (zimg error " + std::to_string(static_cast<int>(code)) + ")";
}

}  // namespace

size_t zimg_stride(size_t row_bytes) noexcept {
  return (row_bytes + kZimgAlign - 1) / kZimgAlign * kZimgAlign;
}

bool zimg_aligned(const void* data, ptrdiff_t stride) noexcept {
  const auto s = static_cast<size_t>(stride < 0 ? -stride : stride);
  return reinterpret_cast<uintptr_t>(data) % kZimgAlign == 0 && s % kZimgAlign == 0;
}

uint8_t* zimg_alloc(std::vector<uint8_t>& buf, size_t bytes) {
  buf.assign(bytes + kZimgAlign, 0);
  const size_t pad = (kZimgAlign - (reinterpret_cast<uintptr_t>(buf.data()) % kZimgAlign)) % kZimgAlign;
  return buf.data() + pad;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): pad < 64 <= size
}

namespace {

unsigned plane_count(const ZimgFormat& f) noexcept {
  return f.chroma_format == 0 ? 1U : 3U;
}

std::string key_of(const ZimgFormat& f) {
  return std::to_string(f.width) + "x" + std::to_string(f.height) + "/c" + std::to_string(f.chroma_format) + "/d" +
         std::to_string(f.bit_depth) + "/m" + std::to_string(f.matrix) + "p" + std::to_string(f.primaries) + "t" +
         std::to_string(f.transfer) + (f.full_range ? "/full/s" : "/lim/s") + std::to_string(f.chroma_siting) +
         (f.float32 ? "/f32" : "");
}

std::string key_of(const ZimgParams& p) {
  auto num = [](double v) { return std::isnan(v) ? std::string("nan") : std::to_string(v); };
  return std::string(to_string(p.filter)) + ":" +
         (p.has_filter_params ? num(p.filter_a) + "," + num(p.filter_b) : "-") + "/" + to_string(p.filter_uv) + ":" +
         (p.has_filter_params_uv ? num(p.filter_a_uv) + "," + num(p.filter_b_uv) : "-") + "/" + to_string(p.dither);
}

}  // namespace

ResizeFilter resize_filter_from_string(const std::string& s) noexcept {
  if (s == "lanczos") {
    return ResizeFilter::Lanczos;
  }
  if (s == "bilinear") {
    return ResizeFilter::Bilinear;
  }
  if (s == "point") {
    return ResizeFilter::Point;
  }
  if (s == "spline36") {
    return ResizeFilter::Spline36;
  }
  return ResizeFilter::Bicubic;
}

DitherKind dither_from_string(const std::string& s) noexcept {
  if (s == "none") {
    return DitherKind::None;
  }
  if (s == "ordered") {
    return DitherKind::Ordered;
  }
  if (s == "random") {
    return DitherKind::Random;
  }
  return DitherKind::ErrorDiffusion;
}

const char* to_string(ResizeFilter f) noexcept {
  switch (f) {
    case ResizeFilter::Point:
      return "point";
    case ResizeFilter::Bilinear:
      return "bilinear";
    case ResizeFilter::Lanczos:
      return "lanczos";
    case ResizeFilter::Spline36:
      return "spline36";
    case ResizeFilter::Bicubic:
      break;
  }
  return "bicubic";
}

const char* to_string(DitherKind d) noexcept {
  switch (d) {
    case DitherKind::None:
      return "none";
    case DitherKind::Ordered:
      return "ordered";
    case DitherKind::Random:
      return "random";
    case DitherKind::ErrorDiffusion:
      break;
  }
  return "error_diffusion";
}

uint8_t* ZimgScratch::reserve(size_t bytes) {
  if (buf_.size() < bytes + kAlign) {
    buf_.assign(bytes + kAlign, 0);
  }
  const auto addr = reinterpret_cast<uintptr_t>(buf_.data());
  const size_t pad = (kAlign - (addr % kAlign)) % kAlign;
  return buf_.data() + pad;  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
}

struct ZimgGraph::Impl {
  zimg_filter_graph* graph = nullptr;
};

ZimgGraph::~ZimgGraph() {
  if (impl_ != nullptr && impl_->graph != nullptr) {
    zimg_filter_graph_free(impl_->graph);
  }
}

Result<std::shared_ptr<const ZimgGraph>> ZimgGraph::build(const ZimgFormat& src, const ZimgFormat& dst,
                                                          const ZimgParams& params) {
  using R = Result<std::shared_ptr<const ZimgGraph>>;
  const zimg_image_format zs = to_zimg(src);
  const zimg_image_format zd = to_zimg(dst);
  zimg_graph_builder_params p{};
  zimg_graph_builder_params_default(&p, ZIMG_API_VERSION);
  p.resample_filter = to_zimg(params.filter);
  p.filter_param_a = params.has_filter_params ? params.filter_a : kNan;
  p.filter_param_b = params.has_filter_params ? params.filter_b : kNan;
  p.resample_filter_uv = to_zimg(params.filter_uv);
  p.filter_param_a_uv = params.has_filter_params_uv ? params.filter_a_uv : kNan;
  p.filter_param_b_uv = params.has_filter_params_uv ? params.filter_b_uv : kNan;
  p.dither_type = dst.float32 ? ZIMG_DITHER_NONE : to_zimg(params.dither);  // dither only into integers
  p.cpu_type = ZIMG_CPU_AUTO_64B;
  p.allow_approximate_gamma = 0;  // exactness over speed (§9.2.4)
  std::unique_ptr<ZimgGraph> g(new ZimgGraph());
  g->impl_ = std::make_unique<Impl>();
  g->impl_->graph = zimg_filter_graph_build(&zs, &zd, &p);
  if (g->impl_->graph == nullptr) {
    return R::error(OVT_E_UNSUPPORTED,
                    "zimg cannot build the conversion " + key_of(src) + " -> " + key_of(dst) + ": " + last_error());
  }
  if (zimg_filter_graph_get_tmp_size(g->impl_->graph, &g->tmp_size_) != 0) {
    return R::error(OVT_E_INTERNAL, "zimg_filter_graph_get_tmp_size: " + last_error());
  }
  g->src_ = src;
  g->dst_ = dst;
  return R::ok(std::shared_ptr<const ZimgGraph>(std::move(g)));
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index): plane index < 3 by plane_count().
Result<void> ZimgGraph::process(const ConstPlanes& src, const MutPlanes& dst, ZimgScratch& scratch) const {
  for (unsigned i = 0; i < plane_count(src_); ++i) {
    if (!zimg_aligned(src.data.at(i), src.stride.at(i))) {
      return Result<void>::error(OVT_E_INVALID_ARG,
                                 "zimg source plane " + std::to_string(i) + " is not 64-byte aligned");
    }
  }
  for (unsigned i = 0; i < plane_count(dst_); ++i) {
    if (!zimg_aligned(dst.data.at(i), dst.stride.at(i))) {
      return Result<void>::error(OVT_E_INVALID_ARG,
                                 "zimg destination plane " + std::to_string(i) + " is not 64-byte aligned");
    }
  }
  zimg_image_buffer_const zs{};
  zimg_image_buffer zd{};
  zs.version = ZIMG_API_VERSION;
  zd.version = ZIMG_API_VERSION;
  for (unsigned i = 0; i < plane_count(src_); ++i) {
    zs.plane[i].data = src.data.at(i);
    zs.plane[i].stride = src.stride.at(i);
    zs.plane[i].mask = ZIMG_BUFFER_MAX;
  }
  for (unsigned i = 0; i < plane_count(dst_); ++i) {
    zd.plane[i].data = dst.data.at(i);
    zd.plane[i].stride = dst.stride.at(i);
    zd.plane[i].mask = ZIMG_BUFFER_MAX;
  }
  void* tmp = tmp_size_ > 0 ? scratch.reserve(tmp_size_) : nullptr;
  if (zimg_filter_graph_process(impl_->graph, &zs, &zd, tmp, nullptr, nullptr, nullptr, nullptr) != 0) {
    return Result<void>::error(OVT_E_INTERNAL, "zimg_filter_graph_process: " + last_error());
  }
  return Result<void>::ok();
}
// NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)

Result<std::shared_ptr<const ZimgGraph>> ZimgGraphCache::get(const ZimgFormat& src, const ZimgFormat& dst,
                                                             const ZimgParams& params) {
  const std::string key = key_of(src) + " > " + key_of(dst) + " | " + key_of(params);
  const std::scoped_lock lock(mu_);
  const auto it = graphs_.find(key);
  if (it != graphs_.end()) {
    return Result<std::shared_ptr<const ZimgGraph>>::ok(it->second);
  }
  auto g = ZimgGraph::build(src, dst, params);
  if (!g) {
    return g;
  }
  ++builds_;
  graphs_.emplace(key, g.value());
  return g;
}

size_t ZimgGraphCache::size() const {
  const std::scoped_lock lock(mu_);
  return graphs_.size();
}

size_t ZimgGraphCache::builds() const {
  const std::scoped_lock lock(mu_);
  return builds_;
}

std::string zimg_version_string() {
  unsigned major = 0;
  unsigned minor = 0;
  unsigned micro = 0;
  zimg_get_version_info(&major, &minor, &micro);
  return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(micro);
}

}  // namespace ovt::metrics
