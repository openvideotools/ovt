// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Raw YUV and Y4M frames as planar pictures (WI-3.322, Spec rc123 (#1389)); see raw_frames.h.

#include "container/raw_frames.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>
#include <span>
#include <utility>

#include "container/y4m.hpp"

namespace ovt::container::raw {

namespace {

constexpr std::string_view kY4mSignature = "YUV4MPEG2";

uint32_t ceil_div(uint32_t a, uint32_t b) noexcept {
  return b == 0 ? 0 : static_cast<uint32_t>((uint64_t{a} + b - 1) / b);
}

bool is_y4m(const io::RandomAccessFile& file) {
  std::array<uint8_t, kY4mSignature.size()> head{};
  const size_t n = file.read(0, head.size(), head.data());
  return n == head.size() && std::memcmp(head.data(), kY4mSignature.data(), head.size()) == 0;
}

// Fills the plane geometry of `pic` for the given format; false when the chroma format has no planar mapping.
size_t layout_bytes(RawPicture& pic, uint32_t w, uint32_t h, uint8_t sub_x, uint8_t sub_y) {
  pic.width = w;
  pic.height = h;
  pic.plane_w = {w, ceil_div(w, sub_x), ceil_div(w, sub_x)};
  pic.plane_h = {h, ceil_div(h, sub_y), ceil_div(h, sub_y)};
  size_t total = 0;
  for (size_t i = 0; i < 3; ++i) {
    if (i > 0 && pic.chroma_format == 0) {
      pic.plane_w[i] = 0;
      pic.plane_h[i] = 0;
      continue;
    }
    pic.offset[i] = total;
    total += static_cast<size_t>(pic.plane_w[i]) * pic.plane_h[i] * pic.sample_bytes;
  }
  return total;
}

void layout(RawPicture& pic, uint32_t w, uint32_t h, uint8_t sub_x, uint8_t sub_y) {
  pic.storage.assign(layout_bytes(pic, w, h, sub_x, sub_y), 0);
}

// "WxH" with both in 1..kMaxDimension, digits only.
bool parse_dimensions(std::string_view text) {
  const size_t x = text.find('x');
  if (x == std::string_view::npos) {
    return false;
  }
  const auto number = [](std::string_view t) {
    if (t.empty() || t.size() > 7) {
      return false;
    }
    uint64_t v = 0;
    for (const char c : t) {
      if (c < '0' || c > '9') {
        return false;
      }
      v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    return v >= 1 && v <= kMaxDimension;
  };
  return number(text.substr(0, x)) && number(text.substr(x + 1));
}

}  // namespace

// The pix_fmt token of `WxH:pix_fmt[:fps]` when it names a packed YUV layout that the §8.6.6 grammar does not
// accept yet (FR-CNT-014: "added by a later WI"); empty otherwise.
std::string_view packed_yuv_name(std::string_view format) {
  static constexpr std::array<std::string_view, 8> kPacked = {"yuyv422", "yuyv", "uyvy422", "uyvy",
                                                              "yvyu422", "v210", "y210le",  "v410"};
  const size_t a = format.find(':');
  if (a == std::string_view::npos || !parse_dimensions(format.substr(0, a))) {
    return {};
  }
  const std::string_view rest = format.substr(a + 1);
  const std::string_view token = rest.substr(0, rest.find(':'));
  return std::find(kPacked.begin(), kPacked.end(), token) != kPacked.end() ? token : std::string_view{};
}

RawFrames::~RawFrames() = default;

namespace {

// Deinterleaves nv12 / nv21 / p010 / ...: one plane of U,V pairs (V,U for nv21) into the U and V planes.
void split_uv(RawPicture& pic, std::span<const uint8_t> in, bool v_first) {
  const size_t sb = pic.sample_bytes;
  const size_t n = static_cast<size_t>(pic.plane_w[1]) * pic.plane_h[1];
  const std::span<uint8_t> out(pic.storage);
  const std::span<uint8_t> u = out.subspan(pic.offset[1]);
  const std::span<uint8_t> v = out.subspan(pic.offset[2]);
  for (size_t i = 0; i < n; ++i) {
    const std::span<const uint8_t> pair = in.subspan(i * 2 * sb, 2 * sb);
    std::memcpy(u.subspan(i * sb, sb).data(), pair.subspan(v_first ? sb : 0, sb).data(), sb);
    std::memcpy(v.subspan(i * sb, sb).data(), pair.subspan(v_first ? 0 : sb, sb).data(), sb);
  }
}

// Copies the frame bytes into the laid-out planes of `pic`.
void copy_planes(RawPicture& pic, std::span<const uint8_t> in, const PixFmt& pix) {
  const size_t sb = pic.sample_bytes;
  const std::span<uint8_t> out(pic.storage);
  size_t src = 0;
  const int nplanes = pic.planes();
  if (pix.interleaved_uv && nplanes == 3) {
    const size_t luma = static_cast<size_t>(pic.plane_w[0]) * pic.plane_h[0] * sb;
    std::memcpy(out.data(), in.data(), luma);
    split_uv(pic, in.subspan(luma), pix.name == "nv21");
    return;
  }
  for (int p = 0; p < nplanes; ++p) {
    const auto i = static_cast<size_t>(p);
    const size_t n = static_cast<size_t>(pic.plane_w[i]) * pic.plane_h[i] * sb;
    std::memcpy(out.subspan(pic.offset[i], n).data(), in.subspan(src, n).data(), n);
    src += n;
  }
}

void swap_bytes(RawPicture& pic) {
  for (size_t i = 0; i + 1 < pic.storage.size(); i += 2) {
    std::swap(pic.storage[i], pic.storage[i + 1]);
  }
}

// Samples above the coded depth (garbage in the unused high bits) would break the kernels' range assumptions:
// clamp to 2^bit_depth - 1 and count them.
void clamp_to_depth(RawPicture& pic) {
  const unsigned peak = (1U << pic.bit_depth) - 1U;
  for (size_t i = 0; i + 1 < pic.storage.size(); i += 2) {
    const unsigned v = pic.storage[i] | (static_cast<unsigned>(pic.storage[i + 1]) << 8U);
    if (v > peak) {
      ++pic.clamped_samples;
      pic.storage[i] = static_cast<uint8_t>(peak & 0xFFU);
      pic.storage[i + 1] = static_cast<uint8_t>(peak >> 8U);
    }
  }
}

// pXXX keeps the samples in the high bits (MSB-aligned); metrics want them right-aligned.
void right_align(RawPicture& pic) {
  const unsigned shift = 16U - pic.bit_depth;
  for (size_t i = 0; i + 1 < pic.storage.size(); i += 2) {
    const auto v = static_cast<uint16_t>((pic.storage[i] | (pic.storage[i + 1] << 8U)) >> shift);
    pic.storage[i] = static_cast<uint8_t>(v & 0xFFU);
    pic.storage[i + 1] = static_cast<uint8_t>(v >> 8U);
  }
}

// True when the Y4M header states no usable rate: no `F` tag (CNT-Y4M-0001) or a zero term.
bool y4m_rate_assumed(const y4m::File& parsed) {
  if (parsed.fps_num == 0 || parsed.fps_den == 0) {
    return true;
  }
  return std::any_of(parsed.diagnostics.begin(), parsed.diagnostics.end(),
                     [](const auto& d) { return d.code == DiagCode::CNT_Y4M_0001; });
}

}  // namespace

Result<void> RawFrames::load_y4m(const io::RandomAccessFile& file) {
  using R = Result<void>;
  auto parsed = y4m::parse(file);
  if (!parsed) {
    return R::error(OVT_E_CORRUPT, "not a usable Y4M stream header");
  }
  if (parsed->unsupported_colour) {
    return R::error(OVT_E_UNSUPPORTED, "Y4M colour space `" + parsed->c_value + "` is not supported");
  }
  const y4m::ColourSpace& cs = parsed->colour;
  if (cs.chroma_format > 3) {
    return R::error(OVT_E_UNSUPPORTED, "Y4M 4:1:1 has no planar picture mapping");
  }
  auto pix = parse_pix_fmt(cs.pix_fmt);
  if (!pix) {
    return R::error(OVT_E_UNSUPPORTED, "Y4M pix_fmt `" + cs.pix_fmt + "` is not supported");
  }
  pix_ = *pix;
  frame_bytes_ = parsed->frame_bytes;
  y4m_offsets_.reserve(parsed->frames.size());
  for (const auto& fr : parsed->frames) {
    y4m_offsets_.push_back(fr.data_offset);
  }
  info_.y4m = true;
  info_.width = parsed->width;
  info_.height = parsed->height;
  // F0:1 or F1:0 would give a NaN / infinite pts: use the 25:1 default of §8.6.5 instead, as for a missing F.
  info_.rate_assumed = y4m_rate_assumed(*parsed);
  const bool rate_ok = parsed->fps_num != 0 && parsed->fps_den != 0;
  info_.fps_num = rate_ok ? parsed->fps_num : 25;
  info_.fps_den = rate_ok ? parsed->fps_den : 1;
  info_.frame_count = parsed->frames.size();
  info_.full_range = parsed->full_range;
  info_.chroma_siting = cs.siting;
  info_.colour_known = false;  // Y4M carries no primaries / transfer / matrix
  return R::ok();
}

Result<void> RawFrames::load_raw(const io::RandomAccessFile& file, std::string_view explicit_format,
                                 const Overrides& overrides) {
  using R = Result<void>;
  Resolution res = resolve(file, explicit_format, overrides);
  if (!res.format) {
    if (const std::string_view packed = packed_yuv_name(explicit_format); !packed.empty()) {
      return R::error(OVT_E_UNSUPPORTED, "packed pix_fmt `" + std::string(packed) +
                                             "` is not supported by the metrics raw reader (planar and "
                                             "semi-planar YUV, gray only)");
    }
    std::string msg = "raw format undetermined";
    if (!res.diagnostics.empty()) {
      msg += ": " + res.diagnostics.front().message;
    }
    return R::error(res.status == OVT_OK ? OVT_E_INVALID_ARG : res.status, std::move(msg));
  }
  return load_format(file, *res.format);
}

Result<void> RawFrames::load_format(const io::RandomAccessFile& file, const RawFormat& f) {
  using R = Result<void>;
  pix_ = f.pix;
  raw_base_ = f.header_bytes;
  frame_bytes_ = f.frame_bytes;
  info_.width = f.width;
  info_.height = f.height;
  info_.fps_num = f.fps_num;
  info_.fps_den = f.fps_den;
  info_.rate_assumed = !f.fps_given;
  info_.frame_count = frame_count_of(f, file.size());
  if (f.color.present) {
    info_.colour_known = true;
    info_.primaries = f.color.primaries;
    info_.transfer = f.color.transfer;
    info_.matrix = f.color.matrix;
    info_.full_range = f.color.full_range;
  }
  return R::ok();
}

Result<void> RawFrames::check_layout() {
  using R = Result<void>;
  if (pix_.layout == PixLayout::PackedRgb || pix_.layout == PixLayout::PlanarRgb) {
    return R::error(OVT_E_UNSUPPORTED, "pix_fmt `" + pix_.name + "` is RGB; metrics read planar YUV or gray");
  }
  if (pix_.chroma_format > 3) {
    return R::error(OVT_E_UNSUPPORTED, "pix_fmt `" + pix_.name + "` has no planar picture mapping");
  }
  if (frame_bytes_ == 0) {
    return R::error(OVT_E_INVALID_ARG, "frame size is zero");
  }
  // The planes laid out by picture() must not need more bytes than a frame holds (untrusted geometry).
  RawPicture probe;
  probe.chroma_format = pix_.chroma_format;
  probe.sample_bytes = pix_.bytes_per_sample;
  const size_t need = layout_bytes(probe, info_.width, info_.height, pix_.sub_x == 0 ? 1 : pix_.sub_x,
                                   pix_.sub_y == 0 ? 1 : pix_.sub_y);
  if (need > frame_bytes_) {
    return R::error(OVT_E_CORRUPT, "picture planes need more bytes than a frame holds");
  }
  info_.chroma_format = pix_.chroma_format;
  info_.bit_depth = pix_.bit_depth;
  info_.sample_bytes = pix_.bytes_per_sample;
  info_.pix_fmt = pix_.name;
  return R::ok();
}

Result<std::unique_ptr<RawFrames>> RawFrames::open(const io::RandomAccessFile& file, std::string_view explicit_format,
                                                   const Overrides& overrides) {
  using R = Result<std::unique_ptr<RawFrames>>;
  try {
    auto out = std::unique_ptr<RawFrames>(new RawFrames());
    out->file_ = &file;
    Result<void> st = is_y4m(file) ? out->load_y4m(file) : out->load_raw(file, explicit_format, overrides);
    if (st) {
      st = out->check_layout();
    }
    if (!st) {
      return R::error(st.status(), st.message());
    }
    return R::ok(std::move(out));
  } catch (const io::IoError& e) {
    return R::error(OVT_E_IO, e.what());
  } catch (const std::bad_alloc&) {
    return R::error(OVT_E_NOMEM, "out of memory");
  }
}

Result<std::unique_ptr<RawFrames>> RawFrames::open(const io::RandomAccessFile& file, const RawFormat& format) {
  using R = Result<std::unique_ptr<RawFrames>>;
  try {
    auto out = std::unique_ptr<RawFrames>(new RawFrames());
    out->file_ = &file;
    RawFormat f = format;
    if (f.frame_bytes == 0) {
      f.frame_bytes = frame_bytes(f.pix, f.width, f.height);
    }
    Result<void> st = out->load_format(file, f);
    if (st) {
      st = out->check_layout();
    }
    if (!st) {
      return R::error(st.status(), st.message());
    }
    return R::ok(std::move(out));
  } catch (const io::IoError& e) {
    return R::error(OVT_E_IO, e.what());
  } catch (const std::bad_alloc&) {
    return R::error(OVT_E_NOMEM, "out of memory");
  }
}

Result<RawPicture> RawFrames::picture(uint64_t index) const {
  using R = Result<RawPicture>;
  if (index >= info_.frame_count) {
    return R::error(OVT_E_INVALID_ARG, "frame index " + std::to_string(index) + " is past the last frame");
  }
  try {
    const uint64_t at = y4m_offsets_.empty() ? raw_base_ + index * frame_bytes_ : y4m_offsets_[index];
    std::vector<uint8_t> bytes(static_cast<size_t>(frame_bytes_));
    if (file_->read(at, bytes.size(), bytes.data()) != bytes.size()) {
      return R::error(OVT_E_CORRUPT, "frame " + std::to_string(index) + " is cut short");
    }
    RawPicture pic;
    pic.chroma_format = pix_.chroma_format;
    pic.bit_depth = pix_.bit_depth;
    pic.sample_bytes = pix_.bytes_per_sample;
    layout(pic, info_.width, info_.height, pix_.sub_x == 0 ? 1 : pix_.sub_x, pix_.sub_y == 0 ? 1 : pix_.sub_y);
    if (pic.storage.size() > bytes.size()) {
      return R::error(OVT_E_CORRUPT, "picture planes need more bytes than a frame holds");
    }
    copy_planes(pic, bytes, pix_);
    const bool wide = pic.sample_bytes == 2 && pic.bit_depth < 16;
    if (pic.sample_bytes == 2 && !pix_.little_endian) {
      swap_bytes(pic);
    }
    if (wide && pix_.layout != PixLayout::SemiPlanar) {
      clamp_to_depth(pic);
    }
    if (wide && pix_.layout == PixLayout::SemiPlanar) {
      right_align(pic);
    }
    return R::ok(std::move(pic));
  } catch (const io::IoError& e) {
    return R::error(OVT_E_IO, e.what());
  } catch (const std::bad_alloc&) {
    return R::error(OVT_E_NOMEM, "out of memory");
  }
}

}  // namespace ovt::container::raw
