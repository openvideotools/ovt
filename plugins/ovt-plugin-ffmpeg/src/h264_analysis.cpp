// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// libavcodec h264 decoder driving of the FFmpeg analysis plugin (chapter 07 §7.6.3, WI-2.169); the same driving of
// the hevc decoder for the ffmpeg_hevc plugin (WI-4.107).

#include "h264_analysis.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <utility>
#include <vector>

// AV_CODEC_FLAG_COPY_OPAQUE arrived in FFmpeg 6.0 (libavcodec 60), the floor of §7.6.3; the pin is n7.1.1.
#if LIBAVCODEC_VERSION_MAJOR < 60
#error "ovt-plugin-ffmpeg needs FFmpeg >= 6.0 (AV_CODEC_FLAG_COPY_OPAQUE, chapter 07 §7.6.3)"
#endif

namespace ovt::ffmpeg {

namespace {

constexpr uint8_t kSeverityWarning = 1;  // ovt.fb.Severity
constexpr uint8_t kSeverityError = 2;
constexpr std::array<uint8_t, 4> kStartCode = {0, 0, 0, 1};

std::string av_error_text(int err) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(err, buf.data(), buf.size());
  return {buf.data()};
}

void append_annexb(std::vector<uint8_t>* out, std::span<const uint8_t> nal) {
  out->insert(out->end(), kStartCode.begin(), kStartCode.end());
  out->insert(out->end(), nal.begin(), nal.end());
}

// The SPS and PPS of an AVCDecoderConfigurationRecord (ISO/IEC 14496-15 5.3.3.1) as Annex B units. The trailing
// chroma/bit-depth fields of High profiles are not needed. False when the record is truncated or malformed.
bool avcc_parameter_sets(std::span<const uint8_t> avcc, std::vector<uint8_t>* out) {
  if (avcc.size() < 7 || avcc[0] != 1) {
    return false;
  }
  size_t pos = 5;
  for (int array = 0; array < 2; ++array) {
    if (pos >= avcc.size()) {
      return false;
    }
    const unsigned count = array == 0 ? (avcc[pos] & 0x1FU) : avcc[pos];
    ++pos;
    for (unsigned i = 0; i < count; ++i) {
      if (pos + 2 > avcc.size()) {
        return false;
      }
      const size_t len = (size_t{avcc[pos]} << 8) | avcc[pos + 1];
      pos += 2;
      if (len == 0 || pos + len > avcc.size()) {
        return false;
      }
      append_annexb(out, avcc.subspan(pos, len));
      pos += len;
    }
  }
  return true;
}

// The parameter set arrays of an HEVCDecoderConfigurationRecord (ISO/IEC 14496-15 8.3.3.1) as Annex B units, in record
// order. False when the record is truncated or malformed.
bool hvcc_parameter_sets(std::span<const uint8_t> hvcc, std::vector<uint8_t>* out) {
  constexpr size_t kHeader = 22;  // configurationVersion .. lengthSizeMinusOne
  if (hvcc.size() < kHeader + 1 || hvcc[0] != 1) {
    return false;
  }
  size_t pos = kHeader;
  const unsigned arrays = hvcc[pos++];
  for (unsigned a = 0; a < arrays; ++a) {
    if (pos + 3 > hvcc.size()) {
      return false;
    }
    const unsigned count = (unsigned{hvcc[pos + 1]} << 8) | hvcc[pos + 2];
    pos += 3;
    for (unsigned i = 0; i < count; ++i) {
      if (pos + 2 > hvcc.size()) {
        return false;
      }
      const size_t len = (size_t{hvcc[pos]} << 8) | hvcc[pos + 1];
      pos += 2;
      if (len == 0 || pos + len > hvcc.size()) {
        return false;
      }
      append_annexb(out, hvcc.subspan(pos, len));
      pos += len;
    }
  }
  return true;
}

uint8_t frame_type(AVPictureType t) {
  switch (t) {
    case AV_PICTURE_TYPE_I:
    case AV_PICTURE_TYPE_SI:
      return 0;
    case AV_PICTURE_TYPE_P:
    case AV_PICTURE_TYPE_SP:
      return 1;
    case AV_PICTURE_TYPE_B:
      return 2;
    default:
      return 7;
  }
}

bool is_key_frame(const AVFrame* f) {
#ifdef AV_FRAME_FLAG_KEY
  return (f->flags & AV_FRAME_FLAG_KEY) != 0;
#else
  return f->key_frame != 0;  // FFmpeg 6.0
#endif
}

// packet->opaque carries decode_index + 1, so that a null pointer can only mean "no packet" (decode index 0 is a
// legal hint). Frames libavcodec produced without a packet read as decode index -1.
void* encode_opaque(int32_t decode_index) {
  return reinterpret_cast<void*>(static_cast<intptr_t>(decode_index) + 1);  // NOLINT(performance-no-int-to-ptr)
}

int32_t decode_opaque(const void* opaque) {
  return static_cast<int32_t>(reinterpret_cast<intptr_t>(opaque) - 1);
}

// FrameInfo fields of an output frame. With apply_cropping = 0 the frame keeps the coded size and states the
// conformance window in crop_*.
Frame describe(const AVFrame* f) {
  Frame out;
  out.decode_index = decode_opaque(f->opaque);
  out.frame_type = frame_type(f->pict_type);
  out.is_rap = is_key_frame(f);
  out.coded_w = f->width;
  out.coded_h = f->height;
  out.crop_x = static_cast<int32_t>(f->crop_left);
  out.crop_y = static_cast<int32_t>(f->crop_top);
  out.crop_w = f->width - static_cast<int32_t>(f->crop_left + f->crop_right);
  out.crop_h = f->height - static_cast<int32_t>(f->crop_top + f->crop_bottom);
  if (const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format)); d != nullptr) {
    out.bit_depth_luma = static_cast<uint8_t>(d->comp[0].depth);
    if (d->nb_components < 3) {
      out.chroma_format = 0;
      out.bit_depth_chroma = out.bit_depth_luma;
    } else {
      out.bit_depth_chroma = static_cast<uint8_t>(d->comp[1].depth);
      out.chroma_format = d->log2_chroma_w == 0 ? 3 : (d->log2_chroma_h == 1 ? 1 : 2);
    }
  }
  return out;
}

// Copies the colour planes of a planar frame into tightly packed plugin buffers; @p parity 0 / 1 copies only the lines
// of that field (half the height), -1 the whole frame.
void copy_planes(const AVFrame* f, Frame* out, int parity) {
  const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format));
  if (d == nullptr || (d->flags & AV_PIX_FMT_FLAG_HWACCEL) != 0) {
    return;
  }
  const int planes = std::min(av_pix_fmt_count_planes(static_cast<AVPixelFormat>(f->format)), 3);
  for (int c = 0; c < planes; ++c) {
    Plane& p = out->planes[static_cast<size_t>(c)];
    const int depth = d->comp[c].depth;
    p.bit_depth = static_cast<uint8_t>(depth);
    p.sample_bytes = depth > 8 ? 2 : 1;
    const int shift_w = c == 0 ? 0 : d->log2_chroma_w;
    const int shift_h = c == 0 ? 0 : d->log2_chroma_h;
    p.width = static_cast<uint32_t>(AV_CEIL_RSHIFT(f->width, shift_w));
    p.height = static_cast<uint32_t>(AV_CEIL_RSHIFT(f->height, shift_h));
    const int step = parity < 0 ? 1 : 2;  // a field is every second line
    if (parity >= 0) {
      p.height /= 2;
    }
    const int row = static_cast<int>(p.width * p.sample_bytes);
    p.data.resize(static_cast<size_t>(row) * p.height);
    const uint8_t* src = f->data[c] + (parity > 0 ? f->linesize[c] : 0);  // NOLINT(*-pro-bounds-pointer-arithmetic)
    av_image_copy_plane(p.data.data(), row, src, f->linesize[c] * step, row, static_cast<int>(p.height));
  }
}

}  // namespace

void AVFrameDeleter::operator()(AVFrame* f) const noexcept {
  av_frame_free(&f);
}

ovt_status H264Analysis::create(Codec codec_id, const uint8_t* codec_private, size_t len, int threads,
                                std::unique_ptr<H264Analysis>* out) {
  auto dec = std::make_unique<H264Analysis>();
  dec->codec_ = codec_id;
  const bool hevc = codec_id == Codec::H265;
  if (codec_private != nullptr && len > 0) {
    const std::span<const uint8_t> record(codec_private, len);
    if (!(hevc ? hvcc_parameter_sets(record, &dec->parameter_sets_)
               : avcc_parameter_sets(record, &dec->parameter_sets_))) {
      return OVT_E_CORRUPT;
    }
    if (hevc) {
      dec->layout_.feed_annexb(dec->parameter_sets_, -1);  // #1810: the hvcC SPS / PPS give the CTB layout too
    }
  }
  const AVCodec* codec = avcodec_find_decoder(hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
  if (codec == nullptr) {
    return OVT_E_UNSUPPORTED;  // an FFmpeg build without the decoder (pooled-codec-free variant, ADR-015)
  }
  dec->ctx_ = avcodec_alloc_context3(codec);
  dec->pkt_ = av_packet_alloc();
  dec->frame_ = av_frame_alloc();
  if (dec->ctx_ == nullptr || dec->pkt_ == nullptr || dec->frame_ == nullptr) {
    return OVT_E_NOMEM;
  }
  AVCodecContext* ctx = dec->ctx_;
  ctx->export_side_data = AV_CODEC_EXPORT_DATA_MVS | AV_CODEC_EXPORT_DATA_VIDEO_ENC_PARAMS;
#ifdef AV_CODEC_EXPORT_DATA_VIDEO_BLOCK_PARAMS
  if (!hevc) {
    ctx->export_side_data |= AV_CODEC_EXPORT_DATA_VIDEO_BLOCK_PARAMS;  // the OVT FFmpeg patch 0001 (WI-4.102)
  }
#endif
  ctx->thread_count = std::max(threads, 1);
  // SPEC-ASSUMPTION(#302): slice threads only. With FF_THREAD_FRAME the exported motion vectors and QPs differ from a
  // single-threaded decode and from run to run (libavcodec 6.1.1), so §7.6.3's "frame threading is fine" does not hold.
  ctx->thread_type = FF_THREAD_SLICE;
  ctx->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
  ctx->flags2 |= AV_CODEC_FLAG2_SHOW_ALL;
  // #1521: without a VUI bitstream_restriction libavcodec starts at a reorder depth of 0 and drops the picture that
  // shows it was too low; strict compliance takes the depth from the level's DPB size from the start, as playback does.
  ctx->strict_std_compliance = FF_COMPLIANCE_STRICT;
  ctx->apply_cropping = 0;  // planes in coded-picture coordinates, like the grid; the crop rect goes to FrameInfo
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
  ctx->max_pixels = kFuzzMaxPictureSamples;
#else
  ctx->max_pixels = kMaxPictureSamples;
#endif
  // No extradata and no hwaccel, ever (§7.6.3).
  const int err = avcodec_open2(ctx, codec, nullptr);
  if (err == AVERROR(ENOMEM)) {
    return OVT_E_NOMEM;
  }
  if (err < 0) {
    return OVT_E_PLUGIN;
  }
  *out = std::move(dec);
  return OVT_OK;
}

H264Analysis::~H264Analysis() {
  av_frame_free(&frame_);
  av_packet_free(&pkt_);
  avcodec_free_context(&ctx_);
}

std::vector<CtuGroup> H264Analysis::hevc_ctus(int32_t decode_index, int32_t coded_w, int32_t coded_h, SideData* side) {
  if (side->mbs.empty()) {
    return {};
  }
  CtbLayout layout = layout_.layout(decode_index);
  if (layout.known && std::cmp_equal(layout.pic_w, coded_w) && std::cmp_equal(layout.pic_h, coded_h)) {
    if (std::vector<CtuGroup> ctus = group_ctus(layout, side); !ctus.empty()) {
      return ctus;
    }
  }
  // #1810: no SPS / PPS seen for this picture, or one that does not fit it. Every CU lies inside one 64x64-aligned
  // square, so CTUs of the largest CTB size in raster order still form a valid tree; a warning says so.
  add_diag(kSeverityWarning, "",
           "the CTB size and tile layout of this picture are unknown; CTUs are 64x64 in raster order");
  layout = CtbLayout{};
  layout.known = true;
  layout.log2_ctb = 6;
  layout.pic_w = static_cast<uint32_t>(coded_w);
  layout.pic_h = static_cast<uint32_t>(coded_h);
  layout.col_w = {layout.ctbs_w()};
  layout.row_h = {layout.ctbs_h()};
  std::vector<CtuGroup> ctus = group_ctus(layout, side);
  if (ctus.empty()) {
    // Coding units that fit no 64x64 CTU (side data the decoder should never export): their ids name no block of the
    // tree, so the frame carries no grid, blocks or vectors rather than ones that fail V-010 / V-015.
    add_diag(kSeverityWarning, "", "the coding units of this picture fit no CTU; no blocks or motion vectors");
    *side = SideData{};  // valid = false: build() writes the empty grid of the coded size and no blocks
  }
  return ctus;
}

void H264Analysis::add_diag(uint8_t severity, std::string code, std::string message) {
  if (pending_diags_.size() >= kMaxPendingDiags) {
    return;  // a stream of undecodable access units must not grow the list without limit
  }
  pending_diags_.push_back(Diag{severity, std::move(code), std::move(message)});
}

ovt_status H264Analysis::push(const uint8_t* unit, size_t len, int32_t decode_index_hint, int64_t pts) {
  if (unit == nullptr || len == 0 || flushed_) {
    return OVT_E_INVALID_ARG;
  }
  ovt_status st = OVT_OK;
  if (has_au_ && decode_index_hint != au_hint_) {
    st = send_access_unit();
  }
  if (!has_au_) {
    au_.clear();
    if (!parameter_sets_.empty()) {
      au_ = std::move(parameter_sets_);
      parameter_sets_.clear();
    }
    has_au_ = true;
    au_hint_ = decode_index_hint;
    pts_[decode_index_hint] = pts;
    pts_order_.push_back(decode_index_hint);
    while (pts_order_.size() > kMaxPendingPts) {
      pts_.erase(pts_order_.front());  // access units libavcodec dropped never produce a frame to claim their entry
      pts_order_.pop_front();
    }
  }
  if (codec_ == Codec::H264) {
    structure_.feed(std::span<const uint8_t>(unit, len), decode_index_hint);
  } else {
    layout_.feed(std::span<const uint8_t>(unit, len), decode_index_hint);
  }
  append_annexb(&au_, std::span<const uint8_t>(unit, len));
  return st;
}

ovt_status H264Analysis::flush() {
  if (flushed_) {
    return OVT_OK;
  }
  ovt_status st = OVT_OK;
  if (has_au_) {
    st = send_access_unit();
  }
  flushed_ = true;
  const ovt_status drained = send(nullptr);  // enter draining mode: delayed frames come out until AVERROR_EOF
  pts_.clear();
  pts_order_.clear();  // every frame is out: what is left belongs to access units that produced none
  return st != OVT_OK ? st : drained;
}

ovt_status H264Analysis::send_access_unit() {
  has_au_ = false;
  av_packet_unref(pkt_);
  if (av_new_packet(pkt_, static_cast<int>(au_.size())) < 0) {
    throw std::bad_alloc();
  }
  std::memcpy(pkt_->data, au_.data(), au_.size());
  pkt_->pts = au_hint_;
  // The decode index travels in opaque (AV_CODEC_FLAG_COPY_OPAQUE); libavcodec copies it to the frame that this
  // packet starts, also across frame threads.
  pkt_->opaque = encode_opaque(au_hint_);
  const ovt_status st = send(pkt_);
  av_packet_unref(pkt_);
  return st;
}

ovt_status H264Analysis::send(const AVPacket* pkt) {
  ovt_status st = OVT_OK;  // the first error wins
  int err = 0;
  for (int attempt = 0; attempt < kMaxSendAttempts; ++attempt) {
    err = avcodec_send_packet(ctx_, pkt);
    if (err != AVERROR(EAGAIN)) {
      break;
    }
    // The decoder wants its output read first; receive_all() empties it, so the next attempt should succeed.
    const ovt_status received = receive_all();
    st = st != OVT_OK ? st : received;
  }
  if (err == AVERROR(ENOMEM)) {
    throw std::bad_alloc();
  }
  if (err < 0 && err != AVERROR_EOF) {
    // SPEC-ASSUMPTION(#261): no chapter 07 §7.9.5 code exists for a libavcodec decode error; the message names it.
    add_diag(
        kSeverityError, "",
        (err == AVERROR(EAGAIN) ? "libavcodec kept refusing input after its output was read, access unit of decode "
                                  "index "
                                : "libavcodec rejected the access unit of decode index ") +
            std::to_string(au_hint_) + ": " + av_error_text(err));
    st = st != OVT_OK ? st : (err == AVERROR(EAGAIN) ? OVT_E_PLUGIN : OVT_E_CORRUPT);
  }
  const ovt_status received = receive_all();
  return st != OVT_OK ? st : received;
}

ovt_status H264Analysis::receive_all() {  // NOLINT(readability-function-cognitive-complexity)
  for (;;) {
    const int err = avcodec_receive_frame(ctx_, frame_);
    if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
      return OVT_OK;
    }
    if (err == AVERROR(ENOMEM)) {
      throw std::bad_alloc();
    }
    if (err < 0) {
      add_diag(kSeverityError, "", "libavcodec decode error: " + av_error_text(err));
      return OVT_E_CORRUPT;
    }
    Pending p;
    p.info = describe(frame_);
    if (p.info.decode_index < 0) {
      // No packet started this frame (libavcodec made it up): without a decode index it cannot be reported.
      add_diag(kSeverityWarning, "", "libavcodec output a frame that no access unit started; it was dropped");
      av_frame_unref(frame_);
      continue;
    }
    if (const auto it = pts_.find(p.info.decode_index); it != pts_.end()) {
      p.info.pts = it->second;
      pts_.erase(it);
    }
    if (frame_->decode_error_flags != 0) {
      add_diag(kSeverityWarning, "",
               "libavcodec concealed errors in this frame (decode_error_flags " +
                   std::to_string(frame_->decode_error_flags) + ")");
    }
    SideData side = codec_ == Codec::H265 ? map_hevc_sidedata(frame_, &pending_diags_)
                                          : map_h264_sidedata(frame_, p.info.bit_depth_luma, &pending_diags_);
    if (codec_ == Codec::H265 && side.valid) {
      p.info.ctus = hevc_ctus(p.info.decode_index, p.info.coded_w, p.info.coded_h, &side);
    }
    PictureInfo pic;
    if (codec_ == Codec::H264) {
      pic = structure_.info(p.info.decode_index);
    }
    const bool field = pic.known && is_field(pic.structure);
    BlockParams blocks;
    if (codec_ == Codec::H264) {
      blocks = map_h264_blockparams(frame_, p.info.bit_depth_chroma, &side, &pending_diags_, field);
    }
    p.info.diagnostics = std::move(pending_diags_);
    pending_diags_.clear();
    p.frame.reset(av_frame_alloc(), AVFrameDeleter{});
    if (p.frame == nullptr) {
      throw std::bad_alloc();
    }
    av_frame_move_ref(p.frame.get(), frame_);
    if (!field || !emit_fields(pic, side, blocks, p)) {
      if (pic.known && !field) {
        apply_frame_structure(pic.structure, &side, &blocks);
        p.info.structure = static_cast<uint8_t>(pic.structure);
      }
      p.info.side = std::move(side);
      p.info.blocks = std::move(blocks);
      frames_.push_back(std::move(p));
    }
  }
}

// The two fields of a field pair (or the one field of an unpaired field) as pictures of their own, half the height
// (chapter 06 §6.2.4): the first with the decode index of @p p, the second with that of the access unit that completes
// the pair. False, nothing queued, when the layout cannot be split (then the caller keeps the frame whole).
bool H264Analysis::emit_fields(const PictureInfo& pic, const SideData& side, const BlockParams& blocks, Pending& p) {
  const int first_parity = pic.structure == PicStructure::BottomField ? 1 : 0;
  // The second field is the access unit pushed right after the first, when it pairs with it.
  const int32_t second = structure_.second_field_of(p.info.decode_index);
  std::array<Pending, 2> out;
  const size_t count = second >= 0 ? 2 : 1;
  for (size_t k = 0; k < count; ++k) {
    Pending& f = out.at(k);
    const int parity = k == 0 ? first_parity : 1 - first_parity;
    f.info = p.info;  // planes are not copied yet: pop() does that
    f.info.decode_index = k == 0 ? p.info.decode_index : second;
    f.info.structure = static_cast<uint8_t>(parity == 0 ? PicStructure::TopField : PicStructure::BottomField);
    f.info.coded_h /= 2;
    f.info.crop_y /= 2;
    f.info.crop_h /= 2;
    f.info.diagnostics.clear();
    if (!extract_field(side, blocks, parity, &f.info.side, &f.info.blocks)) {
      return false;
    }
    f.frame = p.frame;
    f.parity = parity;
  }
  out[0].info.diagnostics = std::move(p.info.diagnostics);
  if (count == 1) {
    out[0].info.diagnostics.push_back(unpaired_field_diag(first_parity));
  }
  if (count == 2) {
    if (const auto it = pts_.find(second); it != pts_.end()) {
      out[1].info.pts = it->second;
      pts_.erase(it);
    }
  }
  for (size_t k = 0; k < count; ++k) {
    frames_.push_back(std::move(out.at(k)));
  }
  return true;
}

bool H264Analysis::pop(Frame* out, bool want_planes) {
  if (frames_.empty()) {
    return false;
  }
  Pending p = std::move(frames_.front());
  frames_.pop_front();
  if (want_planes) {
    copy_planes(p.frame.get(), &p.info, p.parity);
  }
  *out = std::move(p.info);
  return true;
}

}  // namespace ovt::ffmpeg
