// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The playback decoders of ovt-plugin-ffmpeg (chapter 07 §7.6.3 "Playback decoders", WI-2.171): the
// ovt_playback_decoder_v1 table of ovt/abi/playback_decoder_v1.h over libavcodec. One ovt_PlaybackDecoder drives one
// AVCodecContext: a hardware path of playback_hw.hpp when the host prefers hardware and the platform has one for the
// codec (VideoToolbox, MediaCodec, VA-API; hwaccel_*.cpp, WI-2.171d), else the software decoder (`libdav1d` for AV1,
// the native decoders otherwise) with libavcodec's frame threading (FF_THREAD_FRAME: pixels are deterministic, only
// the side data of the analysis decoder is not, #302). Packets go in
// as libavformat delivers them (extradata set from the stream's codec_private, so length-prefixed and Annex B inputs
// both work), frames come out in output order with the packet's pts and the host's opaque ordinal
// (AV_CODEC_FLAG_COPY_OPAQUE), as an AVFrame reference the host releases independently of the decoder.
//
// Compiled twice (chapter 7 §7.6.3 "Where the decoders live", 1.0-rc84): into libovt_plugin_ffmpeg against the static
// plugin flavour, exporting ovt_playback_decoder_v1(), and with OVT_PLAYBACK_BUILTIN into libovt-core against the core
// flavour as the hidden ovt_playback_decoder_v1_builtin(), the table the host uses for every codec the core flavour
// decodes.

#include "color_description.hpp"
#include "ovt/abi/playback_decoder_v1.h"
#include "playback_hw.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
}

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace {

constexpr uint32_t kOpenV1Size = offsetof(ovt_PlaybackOpen, log_user) + sizeof(ovt_PlaybackOpen::log_user);
// open_flags was appended after v1 (WI-1.507d, #1207): read only from a host whose struct_size covers it.
constexpr uint32_t kOpenFlagsEnd = offsetof(ovt_PlaybackOpen, open_flags) + sizeof(ovt_PlaybackOpen::open_flags);
constexpr uint32_t kFrameV1Size = offsetof(ovt_PlaybackFrame, ref) + sizeof(ovt_PlaybackFrame::ref);
constexpr int kLogInfo = 2;  // chapter 0 §0.6.1 levels: 0 trace, 1 debug, 2 info, 3 warn, 4 error, 5 fatal
constexpr int kLogDebug = 1;
// The largest picture libavcodec may allocate, as the analysis decoder's (H264Analysis::kMaxPictureSamples, §7.6.3):
// H.264 Level 6.2 MaxFS (= H.265 Level 6.2 MaxLumaPs) plus stride-alignment slack; fuzzing builds use Level 3.1.
constexpr int64_t kMaxPictureSamples = (int64_t{139264} * 256) + (int64_t{64} * 16888);
// Frames queued for next() before push() refuses more input: libavcodec's own reordering delay is at most 16 frames
// plus the frame threads; a host that never calls next() must not make the decoder hoard the whole stream.
constexpr size_t kMaxQueuedFrames = 64;
// Consecutive receive errors next() tolerates while draining before it declares the stream ended.
constexpr int kMaxDroppedWhileDraining = 64;

struct AVFrameDeleter {
  void operator()(AVFrame* f) const noexcept { av_frame_free(&f); }
};
using FramePtr = std::unique_ptr<AVFrame, AVFrameDeleter>;

AVCodecID codec_id_of(uint8_t codec) noexcept {
  switch (codec) {  // ovt.fb.Codec
    case 1:
      return AV_CODEC_ID_H264;
    case 2:
      return AV_CODEC_ID_HEVC;
    case 3:
      return AV_CODEC_ID_AV1;
    case 4:
      return AV_CODEC_ID_VP9;
    case 5:
      return AV_CODEC_ID_VVC;
    case 6:
      return AV_CODEC_ID_MPEG2VIDEO;
    default:
      return AV_CODEC_ID_NONE;
  }
}

const char* codec_short_name(AVCodecID id) noexcept {
  const char* n = avcodec_get_name(id);
  return n != nullptr ? n : "unknown";
}

// The software decoder of a codec: AV1 plays through dav1d (§7.6.5; FFmpeg's own `av1` decoder only drives hwaccels,
// so it is never the software fallback), the other codecs through the native decoders.
const AVCodec* software_decoder(AVCodecID id) noexcept {
  if (id == AV_CODEC_ID_AV1) {
    if (const AVCodec* dav1d = avcodec_find_decoder_by_name("libdav1d"); dav1d != nullptr) {
      return dav1d;
    }
    if (const AVCodec* aom = avcodec_find_decoder_by_name("libaom-av1"); aom != nullptr) {
      return aom;
    }
    return nullptr;
  }
  const AVCodec* c = avcodec_find_decoder(id);
  // A decoder that exists only as a hardware wrapper (*_mediacodec, *_cuvid) is not a software fallback.
  if (c != nullptr && (c->capabilities & AV_CODEC_CAP_HARDWARE) != 0) {
    return nullptr;
  }
  return c;
}

// True when `codec` leaves AV1 film grain unapplied under AV_CODEC_EXPORT_DATA_FILM_GRAIN (WI-1.507d, #1207): libdav1d
// (apply_grain follows the flag) and FFmpeg's native av1 decoder do; the libaom-av1 wrapper has no such switch and
// always applies grain, so a build whose only AV1 decoder is libaom reports no OVT_PLAYBACK_CAP_NO_FILM_GRAIN.
bool honours_no_film_grain(const AVCodec* codec) noexcept {
  if (codec == nullptr || codec->name == nullptr) {
    return false;
  }
  const std::string_view name(codec->name);
  return name == "libdav1d" || name == "av1";
}

uint32_t table_caps() noexcept {
  return honours_no_film_grain(software_decoder(AV_CODEC_ID_AV1)) ? OVT_PLAYBACK_CAP_NO_FILM_GRAIN : 0U;
}

ovt_status status_of_averror(int err) noexcept {
  if (err == AVERROR(ENOMEM)) {
    return OVT_E_NOMEM;
  }
  if (err == AVERROR(EINVAL)) {
    return OVT_E_INVALID_ARG;
  }
  if (err == AVERROR_PATCHWELCOME || err == AVERROR(ENOSYS)) {
    return OVT_E_UNSUPPORTED;
  }
  return OVT_E_CORRUPT;
}

std::string av_error_text(int err) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(err, buf.data(), buf.size());
  return {buf.data()};
}

}  // namespace

struct ovt_PlaybackDecoder {
  AVCodecContext* ctx = nullptr;
  std::string codec_name;
  std::string info;  // "h264 / videotoolbox"
  AVPacket* pkt = nullptr;
  std::deque<FramePtr> ready;  // decoded frames in output order, not yet handed out
  bool draining = false;       // flush() was called: receive until EOF
  bool ended = false;          // libavcodec returned EOF after the drain
  ovt_playback_log_fn log = nullptr;
  void* log_user = nullptr;
  AVBufferRef* hw_device = nullptr;
  AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;  // the format get_format() picks on a hardware path
  bool hw_active = false;                      // a hardware path is open (info() names it)
  bool hw_fell_back = false;                   // get_format() had to fall back to a software format mid-stream
  bool range_noted = false;                    // the "colour range unspecified" Info line was logged (§7.6.3)
  bool no_film_grain = false;                  // OVT_PLAYBACK_OPEN_NO_FILM_GRAIN: AV1 output without grain synthesis

  ~ovt_PlaybackDecoder() {
    ready.clear();
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    av_buffer_unref(&hw_device);
  }

  void say(int level, const std::string& msg) const noexcept {
    if (log != nullptr) {
      try {
        log(level, msg.c_str(), log_user);
      } catch (...) {  // the host's logger must not throw through the ABI; nothing to do if it does
      }
    }
  }
};

namespace {

// The AV_PIX_FMT_NONE-terminated list libavcodec offers get_format, as a span.
std::span<const AVPixelFormat> offered_formats(const AVPixelFormat* fmts) noexcept {
  size_t n = 0;
  while (fmts[n] != AV_PIX_FMT_NONE) {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): C list
    ++n;
  }
  return {fmts, n};
}

// AVCodecContext.get_format: the hardware pixel format when libavcodec offers it, else the first software format
// (libavcodec then decodes in software with the same context: the "falls back once" of §7.6.3).
AVPixelFormat choose_format(AVCodecContext* ctx, const AVPixelFormat* fmts) {
  auto* dec = static_cast<ovt_PlaybackDecoder*>(ctx->opaque);
  const std::span<const AVPixelFormat> offered = offered_formats(fmts);
  if (dec->hw_pix_fmt != AV_PIX_FMT_NONE) {
    if (std::ranges::find(offered, dec->hw_pix_fmt) != offered.end()) {
      return dec->hw_pix_fmt;
    }
    if (!dec->hw_fell_back) {
      dec->hw_fell_back = true;
      dec->hw_active = false;
      dec->info = dec->codec_name + " / software (" + std::string(av_get_pix_fmt_name(dec->hw_pix_fmt)) +
                  " rejected the stream)";
      dec->say(kLogInfo, "playback: " + dec->info);
    }
  }
  for (const AVPixelFormat fmt : offered) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmt);
    if (d != nullptr && (d->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) {
      return fmt;
    }
  }
  return offered.empty() ? AV_PIX_FMT_NONE : offered.front();
}

// Allocates and opens the AVCodecContext of `codec` for `open`; `hw` is the prepared hardware path or nullptr.
ovt_status open_context(ovt_PlaybackDecoder& dec, const AVCodec* codec, const ovt_PlaybackOpen& open,
                        ovt::playback::HwOpenResult* hw, std::string* why) {
  dec.ctx = avcodec_alloc_context3(codec);
  if (dec.ctx == nullptr) {
    return OVT_E_NOMEM;
  }
  AVCodecContext* ctx = dec.ctx;
  ctx->opaque = &dec;
  ctx->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
  // After reset() at an open-GOP I picture (H.264 recovery point SEI), libavcodec marks the pictures it decodes before
  // that I picture leaves its reorder queue as "not recovered" and would drop them, though they only reference the I
  // picture; the host chooses the random access point and skips the leading pictures itself (§7.6.3 Seeking).
  ctx->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;
  if (codec->id == AV_CODEC_ID_H264) {
    // #1521: without a VUI bitstream_restriction, libavcodec starts H.264 at a reorder depth of 0 and raises it only
    // after a picture arrives out of order, dropping the pictures that were output too early (the first B pictures of
    // a stream). Strict compliance takes the depth from the level's DPB size (H.264 A.3.1, C.4.5.3) from the start.
    ctx->strict_std_compliance = FF_COMPLIANCE_STRICT;
  }
  ctx->apply_cropping = 0;  // the host crops: ovt_Picture carries the coded planes and the crop rectangle
  if (dec.no_film_grain) {
    // libdav1d and the native av1 decoder then output the pre-grain picture and export the parameters as frame side
    // data (AV_FRAME_DATA_FILM_GRAIN_PARAMS), which the host ignores (§7.6.3, WI-1.507d).
    ctx->export_side_data |= AV_CODEC_EXPORT_DATA_FILM_GRAIN;
  }
  ctx->pkt_timebase = open.timebase_den > 0 ? AVRational{open.timebase_num, open.timebase_den} : AVRational{0, 1};
  ctx->thread_count = open.threads > 0 ? open.threads : 0;
  ctx->thread_type = FF_THREAD_FRAME;  // §7.6.3: slice threading brings nothing to playback
  ctx->get_format = choose_format;
#if defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION)
  constexpr int64_t kFuzzMaxPictureSamples = int64_t{3600} * 256;
  ctx->max_pixels = kFuzzMaxPictureSamples;
#else
  ctx->max_pixels = kMaxPictureSamples;
#endif
  if (hw != nullptr) {
    dec.hw_pix_fmt = hw->hw_pix_fmt;
    if (hw->device != nullptr) {
      ctx->hw_device_ctx = av_buffer_ref(hw->device);
      if (ctx->hw_device_ctx == nullptr) {
        return OVT_E_NOMEM;
      }
    }
  }
  if (open.coded_width > 0 && open.coded_height > 0 &&
      open.coded_width <= static_cast<uint32_t>(std::numeric_limits<int>::max()) &&
      open.coded_height <= static_cast<uint32_t>(std::numeric_limits<int>::max())) {
    ctx->coded_width = static_cast<int>(open.coded_width);
    ctx->coded_height = static_cast<int>(open.coded_height);
  }
  if (open.codec_private != nullptr && open.codec_private_size > 0) {
    if (open.codec_private_size > static_cast<size_t>(std::numeric_limits<int>::max() - AV_INPUT_BUFFER_PADDING_SIZE)) {
      return OVT_E_INVALID_ARG;
    }
    ctx->extradata = static_cast<uint8_t*>(av_mallocz(open.codec_private_size + AV_INPUT_BUFFER_PADDING_SIZE));
    if (ctx->extradata == nullptr) {
      return OVT_E_NOMEM;
    }
    std::memcpy(ctx->extradata, open.codec_private, open.codec_private_size);
    ctx->extradata_size = static_cast<int>(open.codec_private_size);
  }
  if (const int rc = avcodec_open2(ctx, codec, nullptr); rc < 0) {
    *why = "avcodec_open2(" + std::string(codec->name) + "): " + av_error_text(rc);
    return status_of_averror(rc);
  }
  return OVT_OK;
}

// Moves every frame libavcodec has ready into dec.ready. Returns the receive error that stopped it: AVERROR(EAGAIN)
// (needs input), AVERROR_EOF (drained) or a decode error (the frame is lost, the decoder goes on).
int receive_all(ovt_PlaybackDecoder& dec) {
  for (;;) {
    FramePtr frame(av_frame_alloc());
    if (!frame) {
      return AVERROR(ENOMEM);
    }
    const int rc = avcodec_receive_frame(dec.ctx, frame.get());
    if (rc < 0) {
      return rc;
    }
    dec.ready.push_back(std::move(frame));
  }
}

// The pixel-format class of a decoded CPU frame. Returns false for a layout the ABI cannot carry (packed, big-endian,
// float, bitstream, more than 16 bits); such a frame is dropped with a log line rather than mis-described.
struct Layout {
  uint8_t chroma_format = 1;
  uint8_t bit_depth = 8;
  uint8_t sample_bytes = 1;
  bool semi_planar = false;
  int planes = 3;
};
// The chroma half of describe_layout(): plane arrangement and OVT chroma format of a three-component descriptor.
bool describe_chroma(const AVPixFmtDescriptor& d, int step, Layout* out) noexcept {
  out->semi_planar = d.comp[1].plane == d.comp[2].plane;
  if (out->semi_planar) {
    if (d.comp[1].step != 2 * step || d.comp[2].step != 2 * step) {
      return false;
    }
  } else if (d.comp[1].step != step || d.comp[2].step != step || d.comp[0].plane != 0 || d.comp[1].plane != 1 ||
             d.comp[2].plane != 2) {
    return false;
  }
  // Planar RGB is G, B, R in FFmpeg's plane order and carries the identity matrix: it travels as 4:4:4 (§7.6.3).
  const bool full = (d.flags & AV_PIX_FMT_FLAG_RGB) != 0 || (d.log2_chroma_w == 0 && d.log2_chroma_h == 0);
  if (full) {
    out->chroma_format = 3;
  } else if (d.log2_chroma_w == 1 && d.log2_chroma_h == 1) {
    out->chroma_format = 1;
  } else if (d.log2_chroma_w == 1 && d.log2_chroma_h == 0) {
    out->chroma_format = 2;
  } else {
    return false;  // 4:1:1, 4:1:0 and friends: not an OVT chroma format
  }
  return true;
}

bool describe_layout(AVPixelFormat fmt, Layout* out) noexcept {
  const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(fmt);
  if (d == nullptr || (d->flags & (AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_HWACCEL |
                                   AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_FLOAT | AV_PIX_FMT_FLAG_ALPHA)) != 0) {
    return false;
  }
  if (d->nb_components != 1 && d->nb_components != 3) {
    return false;
  }
  const int depth = d->comp[0].depth;
  if (depth < 8 || depth > 16) {
    return false;
  }
  const int step = d->comp[0].step;
  if ((depth == 8 && step != 1) || (depth > 8 && step != 2)) {
    return false;  // packed samples
  }
  for (int i = 1; i < d->nb_components; ++i) {
    if (d->comp[i].depth != depth) {
      return false;
    }
  }
  out->bit_depth = static_cast<uint8_t>(depth);
  out->sample_bytes = static_cast<uint8_t>(step);
  if (d->nb_components == 1) {
    out->chroma_format = 0;
    out->semi_planar = false;
    out->planes = 1;
    return true;
  }
  out->planes = 3;
  return describe_chroma(*d, step, out);
}

// The opaque and dts that push() attached to the frame's own packet (AV_CODEC_FLAG_COPY_OPAQUE). AVFrame.pkt_dts is
// the dts of the packet that returned the frame, a later one once libavcodec holds pictures for reordering (#1521).
void read_tags(const AVFrame& frame, ovt_PlaybackFrame* out) noexcept {
  out->opaque = std::numeric_limits<int64_t>::min();
  if (frame.opaque_ref == nullptr) {
    return;
  }
  std::array<int64_t, 2> tags{std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::min()};
  std::memcpy(tags.data(), frame.opaque_ref->data, std::min(frame.opaque_ref->size, sizeof(tags)));
  out->opaque = tags[0];
  if (frame.opaque_ref->size >= sizeof(tags)) {
    out->pkt_dts = tags[1];
  }
}

// Fills `out` from a CPU frame and hands the frame over as out->ref. False when the layout is unsupported.
bool publish(ovt_PlaybackDecoder& dec, FramePtr frame, bool hw_decoded, ovt_PlaybackFrame* out) {
  if (!ovt::playback::lsb_justify(frame.get())) {  // P010 / P012 surfaces: samples to the low bits (§6.6.1 rule 2)
    dec.say(kLogInfo, "playback: dropped a high-bit-justified frame that could not be made writable");
    return false;
  }
  Layout layout;
  const auto fmt = static_cast<AVPixelFormat>(frame->format);
  if (!describe_layout(fmt, &layout)) {
    const char* name = av_get_pix_fmt_name(fmt);
    dec.say(kLogInfo,
            std::string("playback: dropped a frame in the unsupported pixel format ") + (name != nullptr ? name : "?"));
    return false;
  }
  if (frame->width <= 0 || frame->height <= 0) {
    return false;
  }
  const int filled = layout.semi_planar ? 2 : layout.planes;  // NV12 / P010: Y and the CbCr plane, data[2] empty
  for (int i = 0; i < filled; ++i) {
    out->data[i] = frame->data[i];  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    out->stride[i] = frame->linesize[i] > 0 ? static_cast<uint32_t>(frame->linesize[i]) : 0;
    if (out->data[i] == nullptr || out->stride[i] == 0) {
      dec.say(kLogInfo, "playback: dropped a frame with an empty plane " + std::to_string(i));
      return false;
    }
  }
  out->width = static_cast<uint32_t>(frame->width);
  out->height = static_cast<uint32_t>(frame->height);
  out->chroma_format = layout.chroma_format;
  out->bit_depth = layout.bit_depth;
  out->sample_bytes = layout.sample_bytes;
  out->semi_planar = layout.semi_planar ? 1 : 0;
  out->hw_decoded = hw_decoded ? 1 : 0;
  out->key_frame = (frame->flags & AV_FRAME_FLAG_KEY) != 0 ? 1 : 0;
  const auto crop = [](size_t v) {
    return v <= std::numeric_limits<uint32_t>::max() ? static_cast<uint32_t>(v) : std::numeric_limits<uint32_t>::max();
  };
  out->crop_left = crop(frame->crop_left);
  out->crop_top = crop(frame->crop_top);
  out->crop_right = crop(frame->crop_right);
  out->crop_bottom = crop(frame->crop_bottom);
  out->pts = frame->pts != AV_NOPTS_VALUE ? frame->pts : std::numeric_limits<int64_t>::min();
  out->pkt_dts = frame->pkt_dts != AV_NOPTS_VALUE ? frame->pkt_dts : std::numeric_limits<int64_t>::min();
  read_tags(*frame, out);
  const unsigned notes =
      ovt::playback::fill_color_description(*dec.ctx, *frame, layout.chroma_format, layout.bit_depth, &out->color);
  if ((notes & ovt::playback::kColorRangeUnspecified) != 0 && !dec.range_noted) {
    dec.range_noted = true;  // §7.6.3: UNSPECIFIED → 0 plus an Info line, once per decoder
    dec.say(kLogInfo, "playback: colour range unspecified, limited range assumed");
  }
  out->ref = frame.release();
  return true;
}

// ---- the table ------------------------------------------------------------------------------------------------

const char* api_describe() noexcept {
  static const std::string text =
      std::string("ffmpeg ") + av_version_info() + " (libavcodec " + std::to_string(LIBAVCODEC_VERSION_MAJOR) + "." +
      std::to_string(LIBAVCODEC_VERSION_MINOR) + "." + std::to_string(LIBAVCODEC_VERSION_MICRO) + ")";
  return text.c_str();
}

// A hardware frame copied to CPU memory (av_hwframe_transfer_data), properties kept; nullptr when the copy fails.
FramePtr transfer_to_cpu(ovt_PlaybackDecoder& dec, const AVFrame& hw) {
  FramePtr sw(av_frame_alloc());
  if (!sw) {
    return nullptr;
  }
  if (const int rc = av_hwframe_transfer_data(sw.get(), &hw, 0); rc < 0) {
    dec.say(kLogInfo, "playback: av_hwframe_transfer_data failed: " + av_error_text(rc));
    return nullptr;
  }
  if (av_frame_copy_props(sw.get(), &hw) < 0) {
    return nullptr;
  }
  return sw;
}

int api_supports(uint8_t codec) noexcept {
  const AVCodecID id = codec_id_of(codec);
  if (id == AV_CODEC_ID_NONE) {
    return 0;
  }
  if (software_decoder(id) != nullptr) {
    return 1;
  }
  // A platform may decode a codec in hardware only (av1 on a VA-API host without dav1d).
  for (const ovt::playback::HwPath& path : ovt::playback::hw_paths()) {
    ovt::playback::HwOpenResult probe;
    std::string why;
    if (path.prepare(id, nullptr, &probe, &why)) {
      av_buffer_unref(&probe.device);
      return 1;
    }
  }
  return 0;
}

// Tries the hardware paths of hw_mask in order; true when one opened (dec.ctx is live, dec.info names the path).
// A path that prepares but fails to open is logged at level 2 and the next one is tried (§7.6.3 "falls back").
bool open_hardware(ovt_PlaybackDecoder& dec, AVCodecID id, const ovt_PlaybackOpen& open) {
  std::string why;
  for (const ovt::playback::HwPath& path : ovt::playback::hw_paths()) {
    if ((open.hw_mask & path.mask_bit) == 0) {
      continue;
    }
    ovt::playback::HwOpenResult hw;
    if (!path.prepare(id, open.java_vm, &hw, &why)) {
      dec.say(kLogDebug, "playback: " + std::string(path.name) + " unavailable for " + dec.codec_name + ": " + why);
      continue;
    }
    const ovt_status st = open_context(dec, hw.codec, open, &hw, &why);
    av_buffer_unref(&hw.device);
    if (st == OVT_OK) {
      dec.hw_active = true;
      dec.info = dec.codec_name + " / " + hw.name;
      return true;
    }
    dec.say(kLogInfo, "playback: " + std::string(path.name) + " failed to open for " + dec.codec_name + " (" + why +
                          "), falling back");
    avcodec_free_context(&dec.ctx);
    dec.hw_pix_fmt = AV_PIX_FMT_NONE;
  }
  return false;
}

ovt_status api_open(const ovt_PlaybackOpen* open, ovt_PlaybackDecoder** out) noexcept {
  if (out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = nullptr;
  if (open == nullptr || open->struct_size < kOpenV1Size || open->prefer_hw > OVT_PLAYBACK_REQUIRE_HW ||
      (open->codec_private == nullptr && open->codec_private_size != 0)) {
    return OVT_E_INVALID_ARG;
  }
  const AVCodecID id = codec_id_of(open->codec);
  if (id == AV_CODEC_ID_NONE) {
    return OVT_E_UNSUPPORTED;
  }
  try {
    auto dec = std::make_unique<ovt_PlaybackDecoder>();
    dec->log = open->log;
    dec->log_user = open->log_user;
    dec->codec_name = codec_short_name(id);
    dec->pkt = av_packet_alloc();
    if (dec->pkt == nullptr) {
      return OVT_E_NOMEM;
    }
    // OVT_PLAYBACK_OPEN_NO_FILM_GRAIN (WI-1.507d, #1207): AV1 only; the hardware paths apply grain without a switch,
    // so the flag confines the decoder to a software path that honours it (never grain applied silently).
    dec->no_film_grain = id == AV_CODEC_ID_AV1 && open->struct_size >= kOpenFlagsEnd &&
                         (open->open_flags & OVT_PLAYBACK_OPEN_NO_FILM_GRAIN) != 0;
    std::string why;
    // 1. The hardware paths of this platform, in preference order (§7.6.3 table).
    if (open->prefer_hw != OVT_PLAYBACK_SOFTWARE && !dec->no_film_grain) {
      if (open_hardware(*dec, id, *open)) {
        *out = dec.release();
        return OVT_OK;
      }
      if (open->prefer_hw == OVT_PLAYBACK_REQUIRE_HW) {
        dec->say(kLogInfo, "playback: no hardware decoder for " + dec->codec_name + " on this machine");
        return OVT_E_UNSUPPORTED;
      }
    }
    // 2. The software decoder.
    const AVCodec* sw = software_decoder(id);
    if (sw == nullptr) {
      dec->say(kLogInfo, "playback: no software decoder for " + dec->codec_name + " in this libavcodec build");
      return OVT_E_UNSUPPORTED;
    }
    if (dec->no_film_grain && (open->prefer_hw == OVT_PLAYBACK_REQUIRE_HW || !honours_no_film_grain(sw))) {
      dec->say(kLogInfo, std::string("playback: ") +
                             (open->prefer_hw == OVT_PLAYBACK_REQUIRE_HW ? "a hardware" : sw->name) +
                             " av1 decoder cannot disable film grain");
      return OVT_E_UNSUPPORTED;
    }
    const ovt_status st = open_context(*dec, sw, *open, nullptr, &why);
    if (st != OVT_OK) {
      dec->say(kLogInfo, "playback: " + why);
      return st;
    }
    dec->info = dec->codec_name + " / " + (id == AV_CODEC_ID_AV1 ? std::string(sw->name) : std::string("software"));
    if (open->prefer_hw == OVT_PLAYBACK_PREFER_HW) {
      dec->say(kLogInfo, "playback: no hardware path for " + dec->codec_name + ", using " + sw->name);
    }
    *out = dec.release();
    return OVT_OK;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

void api_close(ovt_PlaybackDecoder* dec) noexcept {
  delete dec;  // NOLINT(cppcoreguidelines-owning-memory): the ABI hands raw pointers across
}

const char* api_info(const ovt_PlaybackDecoder* dec) noexcept {
  return dec != nullptr ? dec->info.c_str() : "";
}

int api_is_hardware(const ovt_PlaybackDecoder* dec) noexcept {
  return dec != nullptr && dec->hw_active ? 1 : 0;
}

ovt_status api_push(ovt_PlaybackDecoder* dec, const uint8_t* data, size_t size, int64_t pts, int64_t dts,
                    int64_t opaque, uint32_t flags) noexcept {
  if (dec == nullptr || dec->ctx == nullptr || (data == nullptr && size != 0) ||
      size > static_cast<size_t>(std::numeric_limits<int>::max() - AV_INPUT_BUFFER_PADDING_SIZE)) {
    return OVT_E_INVALID_ARG;
  }
  if (dec->draining) {
    return OVT_E_INVALID_ARG;  // flushed: reset() first
  }
  if (dec->ready.size() >= kMaxQueuedFrames) {
    return OVT_E_INVALID_ARG;  // the host must drain next() first
  }
  try {
    AVPacket* pkt = dec->pkt;
    av_packet_unref(pkt);
    if (size == 0) {
      return OVT_OK;  // nothing to decode (an empty sample)
    }
    if (const int rc = av_new_packet(pkt, static_cast<int>(size)); rc < 0) {
      return status_of_averror(rc);
    }
    std::memcpy(pkt->data, data, size);
    pkt->pts = pts != std::numeric_limits<int64_t>::min() ? pts : AV_NOPTS_VALUE;
    pkt->dts = dts != std::numeric_limits<int64_t>::min() ? dts : AV_NOPTS_VALUE;
    pkt->flags = (flags & OVT_PLAYBACK_PKT_KEY) != 0 ? AV_PKT_FLAG_KEY : 0;
    // The frame's own opaque and dts ride along with the packet (read_tags()).
    pkt->opaque_ref = av_buffer_alloc(sizeof(std::array<int64_t, 2>));
    if (pkt->opaque_ref == nullptr) {
      av_packet_unref(pkt);
      return OVT_E_NOMEM;
    }
    const std::array<int64_t, 2> tags{opaque, dts};
    std::memcpy(pkt->opaque_ref->data, tags.data(), sizeof(tags));
    int rc = avcodec_send_packet(dec->ctx, pkt);
    if (rc == AVERROR(EAGAIN)) {  // output full: take the frames out, then the packet goes in
      const int rr = receive_all(*dec);
      if (rr == AVERROR(ENOMEM)) {
        av_packet_unref(pkt);
        return OVT_E_NOMEM;
      }
      rc = avcodec_send_packet(dec->ctx, pkt);
    }
    av_packet_unref(pkt);
    ovt_status status = OVT_OK;
    if (rc < 0 && rc != AVERROR(EAGAIN)) {
      status = rc == AVERROR_EOF ? OVT_E_INVALID_ARG : status_of_averror(rc);
      if (status == OVT_E_NOMEM) {
        return status;
      }
    }
    const int rr = receive_all(*dec);
    if (rr == AVERROR(ENOMEM)) {
      return OVT_E_NOMEM;
    }
    if (rr != AVERROR(EAGAIN) && rr != AVERROR_EOF && status == OVT_OK) {
      status = status_of_averror(rr);  // a corrupt picture: libavcodec dropped it and goes on
    }
    return status;
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

ovt_status api_flush(ovt_PlaybackDecoder* dec) noexcept {
  if (dec == nullptr || dec->ctx == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  if (dec->draining) {
    return OVT_OK;
  }
  dec->draining = true;
  const int rc = avcodec_send_packet(dec->ctx, nullptr);
  if (rc < 0 && rc != AVERROR_EOF && rc != AVERROR(EAGAIN)) {
    return status_of_averror(rc);
  }
  return OVT_OK;
}

ovt_status api_reset(ovt_PlaybackDecoder* dec) noexcept {
  if (dec == nullptr || dec->ctx == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  try {
    dec->ready.clear();
    avcodec_flush_buffers(dec->ctx);
    dec->draining = false;
    dec->ended = false;
    return OVT_OK;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

// Fills dec.ready from libavcodec when it is empty. A picture libavcodec drops while draining comes back from
// avcodec_receive_frame() as an error; push() already reported the damage, so next() skips it and goes on to the
// next frame (bounded: a decoder that keeps failing ends the stream).
enum class Refill : uint8_t { kFrames, kNothing, kRetry, kNoMem };
Refill refill(ovt_PlaybackDecoder& dec, int* dropped) {
  if (dec.ended) {
    return Refill::kNothing;
  }
  const int rr = receive_all(dec);
  if (rr == AVERROR(ENOMEM)) {
    return Refill::kNoMem;
  }
  if (rr == AVERROR_EOF || (rr != AVERROR(EAGAIN) && ++*dropped > kMaxDroppedWhileDraining)) {
    dec.ended = true;
  }
  if (!dec.ready.empty()) {
    return Refill::kFrames;
  }
  if (rr == AVERROR(EAGAIN) || dec.ended || !dec.draining) {
    return Refill::kNothing;  // nothing ready (a damaged picture outside draining was reported by push())
  }
  return Refill::kRetry;  // draining: the next receive moves past the dropped picture
}

ovt_status api_next(ovt_PlaybackDecoder* dec, ovt_PlaybackFrame* out) noexcept {
  if (dec == nullptr || dec->ctx == nullptr || out == nullptr || out->struct_size < kFrameV1Size) {
    return OVT_E_INVALID_ARG;
  }
  const uint32_t size = out->struct_size;
  std::memset(out, 0, std::min<size_t>(size, sizeof(ovt_PlaybackFrame)));
  out->struct_size = size;
  out->pts = std::numeric_limits<int64_t>::min();
  out->pkt_dts = std::numeric_limits<int64_t>::min();
  out->opaque = std::numeric_limits<int64_t>::min();
  try {
    int dropped = 0;
    for (;;) {
      if (dec->ready.empty()) {
        const Refill r = refill(*dec, &dropped);
        if (r == Refill::kNoMem) {
          return OVT_E_NOMEM;
        }
        if (r == Refill::kNothing) {
          return OVT_OK;
        }
        if (r == Refill::kRetry) {
          continue;
        }
      }
      FramePtr frame = std::move(dec->ready.front());
      dec->ready.pop_front();
      const bool hw = dec->hw_pix_fmt != AV_PIX_FMT_NONE && frame->format == dec->hw_pix_fmt;
      if (hw) {
        frame = transfer_to_cpu(*dec, *frame);
        if (!frame) {
          continue;  // the copy failed: this frame is lost, the stream goes on
        }
      }
      if (publish(*dec, std::move(frame), hw, out)) {
        return OVT_OK;
      }
    }
  } catch (const std::bad_alloc&) {
    return OVT_E_NOMEM;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

void api_frame_release(void* ref) noexcept {
  auto* frame = static_cast<AVFrame*>(ref);
  av_frame_free(&frame);
}

// The table, built once: `caps` depends on the AV1 software decoder of the libavcodec in use (table_caps()).
const ovt_PlaybackDecoderApi& api_table() noexcept {
  static const ovt_PlaybackDecoderApi kApi = {
      sizeof(ovt_PlaybackDecoderApi),
      OVT_PLAYBACK_ABI_VERSION,
      api_describe,
      api_supports,
      api_open,
      api_close,
      api_info,
      api_is_hardware,
      api_push,
      api_flush,
      api_reset,
      api_next,
      api_frame_release,
      table_caps(),
  };
  return kApi;
}

}  // namespace

#if defined(OVT_PLAYBACK_BUILTIN)
// libovt-core's copy (core FFmpeg flavour): not exported, reached through this hidden function (ovt/decode.h host).
extern "C" const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1_builtin(void) {
  return &api_table();
}
#else
extern "C" OVT_PLUGIN_EXPORT const ovt_PlaybackDecoderApi* ovt_playback_decoder_v1(void) {
  return &api_table();
}
#endif

#if !defined(OVT_PLAYBACK_HAVE_HW)
// No hardware path compiled in (OVT_ENABLE_HW_DECODE=OFF or a platform without one): hwaccel_*.cpp define this.
std::span<const ovt::playback::HwPath> ovt::playback::hw_paths() noexcept {
  return {};
}
#endif
