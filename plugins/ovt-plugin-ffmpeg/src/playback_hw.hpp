// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The hardware paths of the playback decoder (chapter 07 §7.6.3 platform table; WI-2.171d): one HwPath per platform
// API, implemented in hwaccel_videotoolbox.cpp, hwaccel_mediacodec.cpp and hwaccel_vaapi.cpp. playback.cpp asks
// hw_paths() for the candidates in preference order and tries each one that the host's hw_mask allows; a path that
// fails to open logs at level 2 and the next one, finally the software decoder, takes over. Internal to the plugin
// (and to libovt-core's builtin copy); never installed.
#ifndef OVT_PLUGIN_FFMPEG_PLAYBACK_HW_HPP
#define OVT_PLUGIN_FFMPEG_PLAYBACK_HW_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

namespace ovt::playback {

/// What open() needs from a hardware path.
struct HwOpenResult {
  const AVCodec* codec = nullptr;              // the decoder to open (a hwaccel-capable software decoder, or a
                                               // dedicated one such as h264_mediacodec)
  AVBufferRef* device = nullptr;               // hw device context for AVCodecContext.hw_device_ctx, or nullptr
  AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;  // the format get_format() must pick; NONE when frames are CPU frames
  std::string name;                            // "videotoolbox", "mediacodec", "vaapi" for info()
};

struct HwPath {
  uint32_t mask_bit = 0;  // OVT_PLAYBACK_HW_* bit of ovt/abi/playback_decoder_v1.h
  const char* name = "";  // as HwOpenResult::name
  /// Prepares @p out for @p codec_id (the hw device, the decoder, the pixel format). Returns false, with @p why set,
  /// when this platform/API cannot decode the codec (no device, no hwaccel for the codec at this FFmpeg pin, ...).
  /// @p java_vm is the host's JavaVM* (MediaCodec) or nullptr.
  bool (*prepare)(AVCodecID codec_id, void* java_vm, HwOpenResult* out, std::string* why);
};

/// The platform's hardware paths in preference order; empty when the build has none (OVT_PLAYBACK_HAVE_HW unset).
std::span<const HwPath> hw_paths() noexcept;

/// The pixel format of the hwaccel of `codec` that takes a device context of `type` (AV_PIX_FMT_NONE when the
/// decoder has none): the format get_format() must answer for libavcodec to use that hwaccel.
inline AVPixelFormat hwaccel_format(const AVCodec* codec, AVHWDeviceType type) noexcept {
  for (int i = 0;; ++i) {
    const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
    if (config == nullptr) {
      return AV_PIX_FMT_NONE;
    }
    if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 && config->device_type == type) {
      return config->pix_fmt;
    }
  }
}

/// Shared by the hwaccel paths that go through a device context (VideoToolbox, VA-API): the native decoder of
/// `codec_id` with its `type` hwaccel, and a device of that type. False with `why` when either is missing.
inline bool prepare_device_path(AVCodecID codec_id, AVHWDeviceType type, const char* name, HwOpenResult* out,
                                std::string* why) {
  const AVCodec* codec = avcodec_find_decoder(codec_id);
  if (codec == nullptr) {
    *why = std::string("no decoder for ") + avcodec_get_name(codec_id);
    return false;
  }
  const AVPixelFormat fmt = hwaccel_format(codec, type);
  if (fmt == AV_PIX_FMT_NONE) {
    *why = std::string(codec->name) + " has no " + name + " hwaccel in this libavcodec";
    return false;
  }
  AVBufferRef* device = nullptr;
  if (const int rc = av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0); rc < 0) {
    *why = std::string("no ") + name + " device (av_hwdevice_ctx_create " + std::to_string(rc) + ")";
    return false;
  }
  out->codec = codec;
  out->device = device;
  out->hw_pix_fmt = fmt;
  out->name = name;
  return true;
}

/// Chapter 06 §6.6.1 rule 2: samples of more than 8 bits travel in the low bits. P010 / P012, the 10- and 12-bit
/// surfaces of the hardware paths, keep them in the high bits (AVComponentDescriptor.shift); this shifts them down in
/// place, after making the frame writable. Every other format is left alone. False when the frame cannot be made
/// writable (WI-1.574: found by the hardware-vs-software PSNR test).
inline bool lsb_justify(AVFrame* frame) noexcept {
  const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
  if (d == nullptr || d->comp[0].shift == 0 || d->comp[0].depth <= 8 || (d->flags & AV_PIX_FMT_FLAG_BE) != 0) {
    return true;
  }
  if (av_frame_make_writable(frame) < 0) {
    return false;
  }
  for (int c = 0; c < d->nb_components; ++c) {
    const AVComponentDescriptor& comp = d->comp[c];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    const bool luma = c == 0;
    // One pass per plane: the first component stored in it covers the whole row (semi-planar CbCr: Cb's step is 4).
    bool first_in_plane = true;
    for (int e = 0; e < c; ++e) {
      first_in_plane = first_in_plane && d->comp[e].plane != comp.plane;  // NOLINT(*-constant-array-index)
    }
    if (!first_in_plane || comp.step % 2 != 0) {
      continue;
    }
    const int w = luma ? frame->width : AV_CEIL_RSHIFT(frame->width, static_cast<int>(d->log2_chroma_w));
    const int h = luma ? frame->height : AV_CEIL_RSHIFT(frame->height, static_cast<int>(d->log2_chroma_h));
    const size_t words = static_cast<size_t>(w) * static_cast<size_t>(comp.step / 2);
    for (int y = 0; y < h; ++y) {
      // NOLINTBEGIN(cppcoreguidelines-pro-bounds-pointer-arithmetic, cppcoreguidelines-pro-bounds-constant-array-index)
      uint8_t* row = frame->data[comp.plane] + (static_cast<ptrdiff_t>(y) * frame->linesize[comp.plane]);
      // NOLINTEND(cppcoreguidelines-pro-bounds-pointer-arithmetic, cppcoreguidelines-pro-bounds-constant-array-index)
      for (size_t i = 0; i < words; ++i) {
        uint16_t v = 0;
        std::memcpy(&v, row + (2 * i), 2);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
        v = static_cast<uint16_t>(v >> static_cast<unsigned>(comp.shift));
        std::memcpy(row + (2 * i), &v, 2);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      }
    }
  }
  return true;
}

}  // namespace ovt::playback

#endif  // OVT_PLUGIN_FFMPEG_PLAYBACK_HW_HPP
