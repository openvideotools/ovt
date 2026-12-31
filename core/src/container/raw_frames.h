// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Raw YUV and Y4M frames as planar pictures (WI-3.322, chapter 09 §9.12; Spec rc123 (#1389)). Builds on the
// two container readers (WI-1.228 Y4M, WI-1.229 raw): the format comes from the Y4M stream header, or from the
// §8.6.6 priority list (sidecar, explicit string, heuristics), and each frame is read at its sample offset and
// split into planes. Consumers: the metrics host (metrics/host/frame_source.h) and the decoder's raw path
// (decode/raw_decoder.h, WI-1.132, chapter 07 §7.6.3 step 0), which serves these pictures through ovt_decoder_*.
// Internal header (not installed).

#ifndef OVT_CONTAINER_RAW_FRAMES_H
#define OVT_CONTAINER_RAW_FRAMES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "container/rawyuv.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/result.hpp"

namespace ovt::container::raw {

// One decoded-free picture: contiguous planar storage, 1 or 2 bytes per sample (little-endian), no row padding
// (stride = plane_w x sample_bytes). Move-only is not required; the plane pointers are computed from `storage`.
struct RawPicture {
  std::vector<uint8_t> storage;
  std::array<size_t, 3> offset{};
  std::array<uint32_t, 3> plane_w{};
  std::array<uint32_t, 3> plane_h{};
  uint32_t width = 0;
  uint32_t height = 0;
  uint8_t chroma_format = 1;  // 0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4
  uint8_t bit_depth = 8;
  uint8_t sample_bytes = 1;
  uint64_t clamped_samples = 0;  // samples above 2^bit_depth - 1 that were clamped (0 for well-formed input)

  [[nodiscard]] uint8_t planes() const noexcept { return chroma_format == 0 ? 1 : 3; }
  [[nodiscard]] const uint8_t* plane(int i) const noexcept {
    return std::span<const uint8_t>(storage).subspan(offset[static_cast<size_t>(i)]).data();
  }
  [[nodiscard]] ptrdiff_t stride(int i) const noexcept {
    return static_cast<ptrdiff_t>(plane_w[static_cast<size_t>(i)]) * sample_bytes;
  }
};

struct RawFramesInfo {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t fps_num = 25;
  uint32_t fps_den = 1;
  uint64_t frame_count = 0;
  bool rate_assumed = false;  // the file states no (usable) frame rate: 25/1 is the §8.6.5 / §12.1.5 default
  uint8_t chroma_format = 1;
  uint8_t bit_depth = 8;
  uint8_t sample_bytes = 1;
  bool y4m = false;
  std::string pix_fmt;
  // Colour as the file states it. `known` is false when it says nothing (raw file without a sidecar `color`):
  // the metrics pipeline then applies VQ-NORM-0001. Y4M states only the range (XCOLORRANGE) and the siting.
  bool colour_known = false;
  uint8_t primaries = 2;
  uint8_t transfer = 2;
  uint8_t matrix = 2;
  bool full_range = false;
  uint8_t chroma_siting = 0;
};

// The pix_fmt token of `WxH:pix_fmt[:fps]` when it names a packed YUV layout that the §8.6.6 grammar does not accept
// yet (yuyv422, uyvy422, v210, ...); empty otherwise. The JobSpec parser accepts such a string so that the reader
// answers OVT_E_UNSUPPORTED instead of the parser answering OVT_E_INVALID_ARG.
[[nodiscard]] std::string_view packed_yuv_name(std::string_view format);

class RawFrames {
 public:
  // `file` must outlive the result. `explicit_format` is the `WxH:pix_fmt[:fps]` string (empty: sidecar, then
  // heuristics); a Y4M file ignores it. Errors: OVT_E_INVALID_ARG (format undetermined, with the candidates in the
  // message), OVT_E_UNSUPPORTED (packed or planar-RGB pix_fmt, 4:1:1, unknown Y4M `C`), OVT_E_CORRUPT (not a
  // usable Y4M stream), OVT_E_IO.
  [[nodiscard]] static Result<std::unique_ptr<RawFrames>> open(const io::RandomAccessFile& file,
                                                               std::string_view explicit_format = {},
                                                               const Overrides& overrides = {});

  // The frames of a headerless raw file whose format is already resolved (the RawReader's, ovt_container_open_format):
  // the decoder's raw path (WI-1.132, chapter 07 §7.6.3 step 0). Errors as open() after the format step.
  [[nodiscard]] static Result<std::unique_ptr<RawFrames>> open(const io::RandomAccessFile& file,
                                                               const RawFormat& format);

  ~RawFrames();
  RawFrames(const RawFrames&) = delete;
  RawFrames& operator=(const RawFrames&) = delete;
  RawFrames(RawFrames&&) = delete;
  RawFrames& operator=(RawFrames&&) = delete;

  [[nodiscard]] const RawFramesInfo& info() const noexcept { return info_; }

  // Frame `index` (display order = file order). OVT_E_INVALID_ARG past the end; OVT_E_CORRUPT when the file
  // changed under us (short read). Thread-safe.
  [[nodiscard]] Result<RawPicture> picture(uint64_t index) const;

 private:
  RawFrames() = default;

  // The steps of open(): read the Y4M header or resolve the raw format, then check the plane layout.
  Result<void> load_y4m(const io::RandomAccessFile& file);
  Result<void> load_raw(const io::RandomAccessFile& file, std::string_view explicit_format, const Overrides& overrides);
  Result<void> load_format(const io::RandomAccessFile& file, const RawFormat& f);
  Result<void> check_layout();

  const io::RandomAccessFile* file_ = nullptr;
  RawFramesInfo info_;
  PixFmt pix_;
  std::vector<uint64_t> y4m_offsets_;  // data offset of each frame (Y4M only)
  uint64_t raw_base_ = 0;              // raw: header_bytes
  uint64_t frame_bytes_ = 0;
};

}  // namespace ovt::container::raw

#endif  // OVT_CONTAINER_RAW_FRAMES_H
