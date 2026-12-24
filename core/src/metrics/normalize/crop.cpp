// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Normalisation step 1, crop (chapter 9 §9.2.4; WI-3.301): the container crop (conformance window) and the user
// rectangle are applied as pointer offsets and size changes; no sample is copied.
//
// WI-3.301 step 1 (#1125): a luma window with an odd origin in a subsampled direction has no whole chroma origin.
// The luma window stays exact; the chroma window starts at floor(x0 / sub), the chroma sample nearest the luma origin
// (the tie goes to the lower index for left, centre and top-left siting).
// SPEC-ASSUMPTION(#1375): the chroma window is ceil(w / sub) x ceil(h / sub) samples from that origin, not
// [floor(x0 / sub), ceil((x0 + w) / sub)) as #1125 wrote it. The size then depends on the luma size alone, so two
// streams with equal luma windows always get equal chroma planes whatever the parity of their origins (with the old
// end, x0 = 0 and x0 = 1 at w = 62 on 4:2:0 gave 31 and 32 chroma samples). It never runs past the plane:
// floor(x0 / s) + ceil(w / s) <= ceil((x0 + w) / s) <= ceil(W / s) for x0 + w <= W.

#include <algorithm>
#include <cstdint>
#include <string>

#include "metrics/normalize/pipeline.h"

namespace ovt::metrics {

namespace {

struct Sub {
  uint32_t w = 1, h = 1;
};

// Subsampling factors of chroma planes for chroma_format 1..3 (0 has no chroma planes).
Sub subsampling(uint8_t chroma_format) noexcept {
  switch (chroma_format) {
    case 1:
      return {2, 2};
    case 2:
      return {2, 1};
    default:
      return {1, 1};
  }
}

uint32_t ceil_div(uint32_t a, uint32_t b) noexcept {
  return (a + b - 1) / b;
}

}  // namespace

Result<PictureView> picture_view(const ovt_PlaybackFrame& f) {
  if (f.struct_size < sizeof(ovt_PlaybackFrame) || f.data[0] == nullptr || f.width == 0 || f.height == 0 ||
      f.chroma_format > 3 || f.bit_depth < 8 || f.bit_depth > 16 || (f.sample_bytes != 1 && f.sample_bytes != 2) ||
      (f.bit_depth > 8 && f.sample_bytes != 2)) {
    return Result<PictureView>::error(OVT_E_INVALID_ARG, "picture_view: malformed ovt_PlaybackFrame");
  }
  if (f.semi_planar != 0) {
    return Result<PictureView>::error(OVT_E_UNSUPPORTED, "picture_view: semi-planar frame (de-interleave first)");
  }
  PictureView v;
  v.width = f.width;
  v.height = f.height;
  v.chroma_format = f.chroma_format;
  v.bit_depth = f.bit_depth;
  v.sample_bytes = f.sample_bytes;
  v.crop_left = f.crop_left;
  v.crop_top = f.crop_top;
  v.crop_right = f.crop_right;
  v.crop_bottom = f.crop_bottom;
  v.color = f.color;
  const Sub s = subsampling(f.chroma_format);
  for (uint8_t p = 0; p < v.planes(); ++p) {
    if (f.data[p] == nullptr) {
      return Result<PictureView>::error(OVT_E_INVALID_ARG, "picture_view: missing plane");
    }
    v.data.at(p) = f.data[p];
    v.stride.at(p) = static_cast<ptrdiff_t>(f.stride[p]);
    v.plane_w.at(p) = p == 0 ? f.width : ceil_div(f.width, s.w);
    v.plane_h.at(p) = p == 0 ? f.height : ceil_div(f.height, s.h);
  }
  return Result<PictureView>::ok(v);
}

// NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic): plane origins are offset inside the picture; the
// window is validated against the picture size first.
Result<PictureView> crop_picture(const PictureView& in, bool honour_container, const std::optional<Rect>& user) {
  // Container window, in coded luma coordinates.
  uint64_t x0 = 0;
  uint64_t y0 = 0;
  uint64_t w = in.width;
  uint64_t h = in.height;
  if (honour_container) {
    const uint64_t cl = in.crop_left;
    const uint64_t ct = in.crop_top;
    const uint64_t cr = in.crop_right;
    const uint64_t cb = in.crop_bottom;
    if (cl + cr >= in.width || ct + cb >= in.height) {
      return Result<PictureView>::error(OVT_E_INVALID_ARG, "crop: container crop leaves no picture");
    }
    x0 = cl;
    y0 = ct;
    w = in.width - cl - cr;
    h = in.height - ct - cb;
  }
  if (user.has_value()) {
    const Rect& r = *user;
    if (r.x < 0 || r.y < 0 || r.w < 1 || r.h < 1 || static_cast<uint64_t>(r.x) + static_cast<uint64_t>(r.w) > w ||
        static_cast<uint64_t>(r.y) + static_cast<uint64_t>(r.h) > h) {
      return Result<PictureView>::error(
          OVT_E_INVALID_ARG, "crop: rectangle {" + std::to_string(r.x) + "," + std::to_string(r.y) + "," +
                                 std::to_string(r.w) + "," + std::to_string(r.h) + "} leaves the " + std::to_string(w) +
                                 "x" + std::to_string(h) + " picture");
    }
    x0 += static_cast<uint64_t>(r.x);
    y0 += static_cast<uint64_t>(r.y);
    w = static_cast<uint64_t>(r.w);
    h = static_cast<uint64_t>(r.h);
  }

  PictureView out = in;
  out.width = static_cast<uint32_t>(w);
  out.height = static_cast<uint32_t>(h);
  out.crop_left = out.crop_top = out.crop_right = out.crop_bottom = 0;
  const Sub s = subsampling(in.chroma_format);
  for (uint8_t p = 0; p < in.planes(); ++p) {
    const uint32_t sw = p == 0 ? 1 : s.w;
    const uint32_t sh = p == 0 ? 1 : s.h;
    const auto cx0 = static_cast<uint32_t>(x0 / sw);
    const auto cy0 = static_cast<uint32_t>(y0 / sh);
    const uint32_t cx1 = cx0 + ceil_div(static_cast<uint32_t>(w), sw);
    const uint32_t cy1 = cy0 + ceil_div(static_cast<uint32_t>(h), sh);
    out.data.at(p) = in.data.at(p) + (static_cast<ptrdiff_t>(cy0) * in.stride.at(p)) +
                     (static_cast<ptrdiff_t>(cx0) * static_cast<ptrdiff_t>(in.sample_bytes));
    out.plane_w.at(p) = std::min(cx1, in.plane_w.at(p)) - cx0;
    out.plane_h.at(p) = std::min(cy1, in.plane_h.at(p)) - cy0;
  }
  return Result<PictureView>::ok(out);
}
// NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic)

}  // namespace ovt::metrics
