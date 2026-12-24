// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The zimg wrapper of the normalisation stage (chapter 9 §9.2.4 steps 2, 3, 5 and 6, "zimg usage"; WI-3.302):
// resize, chroma up-sampling, range and colour conversion of one picture through a cached zimg_filter_graph.
// zimg.h stays out of this header. Internal header of the metrics module (not installed).

#ifndef OVT_SRC_METRICS_NORMALIZE_ZIMG_CONVERT_H
#define OVT_SRC_METRICS_NORMALIZE_ZIMG_CONVERT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/result.hpp"

namespace ovt::metrics {

enum class ResizeFilter : uint8_t { Point, Bilinear, Bicubic, Lanczos, Spline36 };
enum class DitherKind : uint8_t { None, Ordered, Random, ErrorDiffusion };

// Parses the schema spellings; an unknown spelling returns the default of its schema property.
[[nodiscard]] ResizeFilter resize_filter_from_string(const std::string& s) noexcept;
[[nodiscard]] DitherKind dither_from_string(const std::string& s) noexcept;
[[nodiscard]] const char* to_string(ResizeFilter f) noexcept;
[[nodiscard]] const char* to_string(DitherKind d) noexcept;

// One side of a conversion. Colour codes are H.273 and are handed to zimg unchanged, so "unspecified" (2) must have
// been resolved by the caller (assume_unknown_as). `chroma_siting` is the ovt_ColorDescription code (0 unknown is
// treated as left, 1 left, 2 center, 3 top-left). Integer samples: bit_depth <= 8 is one byte, else two bytes;
// `float32` selects 4-byte floats.
struct ZimgFormat {
  uint32_t width = 0, height = 0;
  uint8_t chroma_format = 1;  // 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4
  uint8_t bit_depth = 8;
  uint8_t matrix = 1, primaries = 1, transfer = 1;
  bool full_range = false;
  uint8_t chroma_siting = 0;
  bool float32 = false;  // float32 samples (bit_depth ignored), only as a 4:4:4 R'G'B' destination (WI-3.303)

  [[nodiscard]] bool operator==(const ZimgFormat& o) const noexcept = default;
};

// Resampling and dither parameters of a graph. NaN parameters select zimg's library defaults.
struct ZimgParams {
  ResizeFilter filter = ResizeFilter::Bicubic;
  double filter_a = 0.0, filter_b = 0.0;  // bicubic b, c / lanczos taps in `filter_a`
  bool has_filter_params = false;         // false: NaN (library default)
  ResizeFilter filter_uv = ResizeFilter::Bicubic;
  double filter_a_uv = 0.0, filter_b_uv = 0.0;
  bool has_filter_params_uv = false;
  DitherKind dither = DitherKind::ErrorDiffusion;

  [[nodiscard]] bool operator==(const ZimgParams& o) const noexcept = default;
};

// Planar sample buffers of one picture, in plane order Y, Cb, Cr (one plane for 4:0:0).
struct ConstPlanes {
  std::array<const uint8_t*, 3> data{};
  std::array<ptrdiff_t, 3> stride{};
};
struct MutPlanes {
  std::array<uint8_t*, 3> data{};
  std::array<ptrdiff_t, 3> stride{};
};

// ZIMG_CPU_AUTO_64B: every plane address and stride handed to zimg must be a multiple of this.
constexpr size_t kZimgAlign = 64;
// Row stride in bytes that keeps every row of a plane aligned.
[[nodiscard]] size_t zimg_stride(size_t row_bytes) noexcept;
[[nodiscard]] bool zimg_aligned(const void* data, ptrdiff_t stride) noexcept;
// Sizes buf for `bytes` of zeroed storage and returns its first 64-byte aligned address (valid while buf is untouched).
[[nodiscard]] uint8_t* zimg_alloc(std::vector<uint8_t>& buf, size_t bytes);

// The temporary buffer of zimg_filter_graph_process(): grown on demand and 64-byte aligned. One scratch per
// concurrently processing thread; a graph itself is shared.
class ZimgScratch {
 public:
  [[nodiscard]] uint8_t* reserve(size_t bytes);

 private:
  std::vector<uint8_t> buf_;
};

// A built zimg_filter_graph. Immutable once built; process() is safe to call from several threads when each uses its
// own ZimgScratch.
class ZimgGraph {
 public:
  ZimgGraph(const ZimgGraph&) = delete;
  ZimgGraph& operator=(const ZimgGraph&) = delete;
  ~ZimgGraph();

  // OVT_E_UNSUPPORTED when zimg cannot build the conversion; the message carries zimg's own text.
  [[nodiscard]] static Result<std::shared_ptr<const ZimgGraph>> build(const ZimgFormat& src, const ZimgFormat& dst,
                                                                      const ZimgParams& params);

  // Every plane address and stride must be a multiple of 64 bytes (ZIMG_CPU_AUTO_64B): OVT_E_INVALID_ARG otherwise.
  // OVT_E_INTERNAL on a zimg failure (zimg_get_last_error text in the message).
  [[nodiscard]] Result<void> process(const ConstPlanes& src, const MutPlanes& dst, ZimgScratch& scratch) const;

  [[nodiscard]] const ZimgFormat& src_format() const noexcept { return src_; }
  [[nodiscard]] const ZimgFormat& dst_format() const noexcept { return dst_; }
  [[nodiscard]] size_t tmp_size() const noexcept { return tmp_size_; }

 private:
  struct Impl;
  ZimgGraph() = default;
  ZimgFormat src_, dst_;
  size_t tmp_size_ = 0;
  std::unique_ptr<Impl> impl_;
};

// Graphs keyed by (source format, destination format, parameters); a graph is built once and reused for every frame
// of a chunk (§9.2.4). Thread-safe.
class ZimgGraphCache {
 public:
  [[nodiscard]] Result<std::shared_ptr<const ZimgGraph>> get(const ZimgFormat& src, const ZimgFormat& dst,
                                                             const ZimgParams& params);
  [[nodiscard]] size_t size() const;
  // How many graphs were built (a hit does not count).
  [[nodiscard]] size_t builds() const;

 private:
  mutable std::mutex mu_;
  std::map<std::string, std::shared_ptr<const ZimgGraph>> graphs_;
  size_t builds_ = 0;
};

// "major.minor.micro" of the zimg library in use (recorded in MetricsResult.zimg_version, chapter 06).
[[nodiscard]] std::string zimg_version_string();

}  // namespace ovt::metrics

#endif  // OVT_SRC_METRICS_NORMALIZE_ZIMG_CONVERT_H
