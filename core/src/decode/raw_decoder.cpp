// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The raw path of chapter 07 §7.6.3 step 0 (WI-1.132, #1774): see raw_decoder.h.

#include "decode/raw_decoder.h"

#include <array>
#include <cstddef>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "api/stream_internal.hpp"
#include "container/container.hpp"
#include "container/rawyuv.hpp"
#include "io/ovt_file.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/cxx/log.hpp"
#include "ovt_model_generated.h"

namespace ovt::decode {

namespace {

constexpr const char* kModule = "decode";

void set_error(HostError* err, std::string code, std::string message) {
  if (err != nullptr) {
    err->code = std::move(code);
    err->message = std::move(message);
  }
}

// The picture's colour from what the file states: Y4M the range and siting, raw the sidecar's `color`, H.273
// "unspecified" (2) where absent (§7.6.3 step 0).
ovt_ColorDescription color_of(const container::raw::RawFramesInfo& info) noexcept {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  c.primaries = info.colour_known ? info.primaries : 2;
  c.transfer = info.colour_known ? info.transfer : 2;
  c.matrix = info.colour_known ? info.matrix : 2;
  c.full_range = info.full_range ? 1 : 0;
  c.chroma_siting = info.chroma_siting;
  c.chroma_format = info.chroma_format;
  c.bit_depth = info.bit_depth;
  return c;
}

}  // namespace

bool is_raw_stream(const ovt_Stream& stream) noexcept {
  return stream.framing == ovt::api::Framing::Raw;
}

RawDecoder::~RawDecoder() = default;

ovt_status RawDecoder::open(ovt_Stream& stream, uint8_t prefer_hw, std::unique_ptr<RawDecoder>* out, HostError* err) {
  *out = nullptr;
  if (!is_raw_stream(stream) || stream.container == nullptr || stream.container->file == nullptr ||
      stream.container->file->file == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (prefer_hw == OVT_PLAYBACK_REQUIRE_HW) {
    set_error(err, "DEC-PLAY-0003", "raw pictures have no hardware path");
    return OVT_E_UNSUPPORTED;
  }
  const io::RandomAccessFile& file = *stream.container->file->file;
  Result<std::unique_ptr<container::raw::RawFrames>> frames =
      Result<std::unique_ptr<container::raw::RawFrames>>::error(OVT_E_INTERNAL, "no raw reader");
  if (stream.container->format == container::Format::Y4m) {
    frames = container::raw::RawFrames::open(file);
  } else if (const container::raw::RawFormat* fmt =
                 stream.container->reader != nullptr ? container::raw::format_of(*stream.container->reader) : nullptr;
             fmt != nullptr) {
    frames = container::raw::RawFrames::open(file, *fmt);  // the format the container was opened with (§8.6.6)
  }
  if (!frames) {
    set_error(err, "", frames.message());  // raw_frames' own message, e.g. a packed or RGB pix_fmt
    return frames.status();
  }
  std::unique_ptr<RawDecoder> dec(new RawDecoder());
  dec->frames_ = std::move(frames).value();
  const container::raw::RawFramesInfo& info = dec->frames_->info();
  if (prefer_hw == OVT_PLAYBACK_PREFER_HW) {
    ovt::log::write(ovt::log::Level::Info, kModule, "",
                    "playback: raw pictures have no hardware path; decoding as raw (software)");
  }
  if (info.rate_assumed) {  // §6.2.6: timed at the assumed 25 fps, reported as assumed
    ovt::log::write(ovt::log::Level::Info, kModule, info.y4m ? "CNT-Y4M-0001" : "CNT-RAW-0004",
                    info.y4m ? "Y4M header states no usable frame rate; 25:1 assumed"
                             : "raw YUV states no frame rate; 25:1 assumed");
  }
  *out = std::move(dec);
  return OVT_OK;
}

ovt_status RawDecoder::seek(int display_index, HostError* err) {
  if (display_index < 0 || static_cast<uint64_t>(display_index) >= frames_->info().frame_count) {
    set_error(err, "",
              "display index " + std::to_string(display_index) + " is outside the stream's " +
                  std::to_string(frames_->info().frame_count) + " frames");
    return OVT_E_INVALID_ARG;
  }
  next_ = static_cast<uint64_t>(display_index);
  return OVT_OK;
}

ovt_status RawDecoder::next(ovt_Picture** out, HostError* err) {
  *out = nullptr;
  const container::raw::RawFramesInfo& info = frames_->info();
  if (next_ >= info.frame_count) {
    return OVT_OK;  // end of stream
  }
  auto read = frames_->picture(next_);
  if (!read) {
    set_error(err, "", read.message());
    return read.status();
  }
  container::raw::RawPicture raw = std::move(read).value();
  const auto index = static_cast<int32_t>(next_);
  const std::array<size_t, 3> offset = raw.offset;
  const uint8_t* base = nullptr;
  ovt_Picture* pic = new_owned_picture(std::move(raw.storage), &base);
  pic->chroma_format = raw.chroma_format;
  pic->color = color_of(info);
  pic->id = ovt_FrameId{index, index};
  // The container's clock (§8.6.5, §8.6.6): timescale F.num, one frame = F.den ticks.
  pic->pts = static_cast<int64_t>(next_) * static_cast<int64_t>(info.fps_den);
  pic->timebase_num = 1;
  pic->timebase_den = static_cast<int32_t>(info.fps_num);
  pic->crop_x = 0;
  pic->crop_y = 0;
  pic->crop_w = static_cast<int32_t>(raw.width);
  pic->crop_h = static_cast<int32_t>(raw.height);
  pic->hw_decoded = 0;
  for (uint8_t p = 0; p < raw.planes(); ++p) {
    ovt_PlaneView& v = pic->planes[p];
    v.struct_size = sizeof(ovt_PlaneView);
    v.data = base + offset[p];  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): into the picture's storage
    v.width = raw.plane_w[p];
    v.height = raw.plane_h[p];
    v.stride_bytes = static_cast<uint32_t>(raw.stride(p));
    v.bit_depth = raw.bit_depth;
    v.sample_bytes = raw.sample_bytes;
    v.is_signed = 0;
    v.plane = p;
    v.stage = static_cast<uint8_t>(ovt::fb::PlaneStage::Reconstruction);
  }
  ++next_;
  *out = pic;
  return OVT_OK;
}

}  // namespace ovt::decode
