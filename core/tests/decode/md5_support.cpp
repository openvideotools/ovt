// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.574: see md5_support.hpp.

#include "md5_support.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/md5.h>
#include <libavutil/pixdesc.h>
}

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>

namespace ovt::test::decode {

namespace {

// Copies `h` rows of `w` samples from `base` (pitch `stride` bytes, starting at sample column `x0`, row `y0`).
Plane copy_plane(const uint8_t* base, size_t stride, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h,
                 uint32_t sample_bytes) {
  Plane p{.width = w, .height = h, .sample_bytes = sample_bytes, .samples = {}};
  const size_t row_bytes = static_cast<size_t>(w) * sample_bytes;
  p.samples.resize(row_bytes * h);
  for (uint32_t y = 0; y < h; ++y) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): plane rows by pitch
    const uint8_t* row = base + (static_cast<size_t>(y0 + y) * stride) + (static_cast<size_t>(x0) * sample_bytes);
    std::memcpy(p.samples.data() + (row_bytes * y), row, row_bytes);
  }
  return p;
}

uint32_t sample_at(const Plane& p, size_t i) {
  if (p.sample_bytes == 1) {
    return p.samples[i];
  }
  return static_cast<uint32_t>(p.samples[2 * i]) | (static_cast<uint32_t>(p.samples[(2 * i) + 1]) << 8U);
}

}  // namespace

Planes picture_planes(const ovt_Picture& pic) {
  if (pic.struct_size != sizeof(ovt_Picture) || pic.crop_w <= 0 || pic.crop_h <= 0 || pic.crop_x < 0 ||
      pic.crop_y < 0) {
    throw std::runtime_error("picture_planes: malformed ovt_Picture");
  }
  const uint32_t sub_x = (pic.chroma_format == 1 || pic.chroma_format == 2) ? 2U : 1U;
  const uint32_t sub_y = pic.chroma_format == 1 ? 2U : 1U;
  Planes out;
  for (int i = 0; i < (pic.chroma_format == 0 ? 1 : 3); ++i) {
    const ovt_PlaneView& v = pic.planes[i];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    const uint32_t sx = i == 0 ? 1U : sub_x;
    const uint32_t sy = i == 0 ? 1U : sub_y;
    const uint32_t x0 = static_cast<uint32_t>(pic.crop_x) / sx;
    const uint32_t y0 = static_cast<uint32_t>(pic.crop_y) / sy;
    const uint32_t w = (static_cast<uint32_t>(pic.crop_w) + sx - 1) / sx;
    const uint32_t h = (static_cast<uint32_t>(pic.crop_h) + sy - 1) / sy;
    if (v.data == nullptr || x0 + w > v.width || y0 + h > v.height || (v.sample_bytes != 1 && v.sample_bytes != 2)) {
      throw std::runtime_error(fmt::format("picture_planes: plane {} does not hold the crop window", i));
    }
    out.push_back(copy_plane(v.data, v.stride_bytes, x0, y0, w, h, v.sample_bytes));
  }
  return out;
}

Planes frame_planes(const AVFrame& f) {
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f.format));
  if (desc == nullptr) {
    throw std::runtime_error("frame_planes: unknown pixel format");
  }
  const int planes = (desc->flags & AV_PIX_FMT_FLAG_RGB) != 0 ? 3 : (desc->nb_components == 1 ? 1 : 3);
  const uint32_t bytes = desc->comp[0].depth > 8 ? 2U : 1U;
  Planes out;
  for (int p = 0; p < planes; ++p) {
    const int w = p == 0 ? f.width : AV_CEIL_RSHIFT(f.width, static_cast<int>(desc->log2_chroma_w));
    const int h = p == 0 ? f.height : AV_CEIL_RSHIFT(f.height, static_cast<int>(desc->log2_chroma_h));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index): p < 3
    out.push_back(copy_plane(f.data[p], static_cast<size_t>(f.linesize[p]), 0, 0, static_cast<uint32_t>(w),
                             static_cast<uint32_t>(h), bytes));
  }
  return out;
}

std::string planes_md5(const Planes& planes) {
  SequenceMd5 md5;
  md5.add(planes);
  return md5.finish();
}

SequenceMd5::SequenceMd5() : md5_(av_md5_alloc()) {
  if (md5_ == nullptr) {
    throw std::bad_alloc();
  }
  av_md5_init(md5_);
}

SequenceMd5::~SequenceMd5() {
  av_free(md5_);
}

void SequenceMd5::add(const Planes& planes) {
  for (const Plane& p : planes) {
    av_md5_update(md5_, p.samples.data(), p.samples.size());
  }
}

std::string SequenceMd5::finish() {
  std::array<uint8_t, 16> digest{};
  av_md5_final(md5_, digest.data());
  return fmt::format("{:02x}", fmt::join(digest, ""));
}

bool ffmpeg_decode(const std::filesystem::path& path, const std::function<void(const AVFrame&)>& on_frame,
                   std::string* why, int export_side_data) {
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, path.string().c_str(), nullptr, nullptr) < 0) {
    *why = "libavformat cannot open the file";
    return false;
  }
  const std::unique_ptr<AVFormatContext*, void (*)(AVFormatContext**)> fmt_guard(&fmt, avformat_close_input);
  const int video = avformat_find_stream_info(fmt, nullptr) >= 0
                        ? av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)
                        : -1;
  if (video < 0) {
    *why = "libavformat finds no video stream";
    return false;
  }
  const AVCodecParameters* par = fmt->streams[video]->codecpar;  // NOLINT(*-pointer-arithmetic)
  const AVCodec* codec = avcodec_find_decoder(par->codec_id);
  if (codec == nullptr) {
    *why = fmt::format("this libavcodec has no {} decoder", avcodec_get_name(par->codec_id));
    return false;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  const std::unique_ptr<AVCodecContext*, void (*)(AVCodecContext**)> ctx_guard(&ctx, avcodec_free_context);
  AVPacket* pkt = av_packet_alloc();
  const std::unique_ptr<AVPacket*, void (*)(AVPacket**)> pkt_guard(&pkt, av_packet_free);
  AVFrame* frame = av_frame_alloc();
  const std::unique_ptr<AVFrame*, void (*)(AVFrame**)> frame_guard(&frame, av_frame_free);
  if (ctx == nullptr || pkt == nullptr || frame == nullptr || avcodec_parameters_to_context(ctx, par) < 0) {
    *why = "out of memory";
    return false;
  }
  ctx->thread_count = 1;
  ctx->flags |= AV_CODEC_FLAG_UNALIGNED;  // crop exactly, as `ffmpeg -f framemd5` does (fftools 7.1+)
  if (par->codec_id == AV_CODEC_ID_H264) {
    // #1521: without a VUI bitstream_restriction the reorder depth that avformat_find_stream_info measured can be too
    // low, and libavcodec then drops a picture. Strict compliance takes the depth from the level's DPB size, as the
    // playback decoder does; conformance decoders output every picture (H.264 C.4.5.3).
    ctx->strict_std_compliance = FF_COMPLIANCE_STRICT;
  }
  ctx->export_side_data |= export_side_data;
  if (avcodec_open2(ctx, codec, nullptr) < 0) {
    *why = fmt::format("avcodec_open2 failed for {}", codec->name);
    return false;
  }
  const auto drain = [&] {
    while (avcodec_receive_frame(ctx, frame) == 0) {
      on_frame(*frame);
      av_frame_unref(frame);
    }
  };
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == video) {
      static_cast<void>(avcodec_send_packet(ctx, pkt));  // a rejected packet is the decoder's business, as in ffmpeg
      drain();
    }
    av_packet_unref(pkt);
  }
  static_cast<void>(avcodec_send_packet(ctx, nullptr));
  drain();
  return true;
}

FirstDiff first_difference(const Planes& a, const Planes& b) {
  FirstDiff d;
  if (a.size() != b.size()) {
    d.found = true;
    d.why = fmt::format("{} planes vs {}", a.size(), b.size());
    return d;
  }
  for (size_t p = 0; p < a.size(); ++p) {
    const Plane& pa = a[p];
    const Plane& pb = b[p];
    if (pa.width != pb.width || pa.height != pb.height || pa.sample_bytes != pb.sample_bytes) {
      d.found = true;
      d.plane = static_cast<int>(p);
      d.why = fmt::format("plane {}: {}x{} ({} B/sample) vs {}x{} ({} B/sample)", p, pa.width, pa.height,
                          pa.sample_bytes, pb.width, pb.height, pb.sample_bytes);
      return d;
    }
    const size_t n = static_cast<size_t>(pa.width) * pa.height;
    for (size_t i = 0; i < n; ++i) {
      const uint32_t va = sample_at(pa, i);
      const uint32_t vb = sample_at(pb, i);
      if (va != vb) {
        d = FirstDiff{.found = true,
                      .plane = static_cast<int>(p),
                      .x = static_cast<uint32_t>(i % pa.width),
                      .y = static_cast<uint32_t>(i / pa.width),
                      .a = va,
                      .b = vb,
                      .why = {}};
        return d;
      }
    }
  }
  return d;
}

double luma_psnr(const Planes& ref, const Planes& test, int bit_depth) {
  if (ref.empty() || test.empty() || ref[0].width != test[0].width || ref[0].height != test[0].height ||
      ref[0].sample_bytes != test[0].sample_bytes) {
    return 0.0;
  }
  const size_t n = static_cast<size_t>(ref[0].width) * ref[0].height;
  double sse = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const double e = static_cast<double>(sample_at(ref[0], i)) - static_cast<double>(sample_at(test[0], i));
    sse += e * e;
  }
  if (sse == 0.0) {
    return std::numeric_limits<double>::infinity();
  }
  const auto peak = static_cast<double>((1U << static_cast<unsigned>(bit_depth)) - 1U);
  return 10.0 * std::log10(peak * peak * static_cast<double>(n) / sse);
}

}  // namespace ovt::test::decode
