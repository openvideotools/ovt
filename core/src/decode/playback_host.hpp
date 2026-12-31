// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The playback host behind ovt/decode.h (chapter 07 §7.6.3, WI-2.171c): drives one ovt_PlaybackDecoderApi table
// (libovt-core's builtin copy of the ffmpeg plugin's decoders, else the registered `ffmpeg` plugin's) over one indexed
// ovt_Stream, and owns what the table never sees: the StreamIndex, seeking, FrameId resolution and the ovt_Picture
// hand-out with its reference count. Internal header (not installed); core/src/api/decode_api.cpp wraps it.
//
// Spec §7.6.3 as ruled in #1055 (pass 61, 1.0-rc86): fed from the StreamIndex, one push() per FrameInfo in decode order
// with pts = dts = opaque = decode_index after the §7.5.3 A3 parameter sets, so FrameId is exact; unit bytes from
// Unit.file_span, or the Role B UnitSource packet walk (UnitCursor) where packets are not contiguous. No second
// demuxer.

#ifndef OVT_DECODE_PLAYBACK_HOST_HPP
#define OVT_DECODE_PLAYBACK_HOST_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "index/unit_source.h"
#include "ovt/abi/playback_decoder_v1.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/decode.h"
#include "ovt_model_generated.h"

struct ovt_Stream;

namespace ovt::decode {

// A diagnostic the host raised in the last call, for ovt_last_error (chapter 12 §12.3.3).
struct HostError {
  std::string code;  // "DEC-PLUGIN-0001", "DEC-PLAY-0002", ...
  std::string message;
};

struct HostOptions {
  uint8_t prefer_hw = OVT_PLAYBACK_SOFTWARE;  // OVT_PLAYBACK_SOFTWARE / PREFER_HW / REQUIRE_HW
  uint32_t hw_mask = OVT_PLAYBACK_HW_ALL;     // the paths a named decoder id allows
  bool want_dav1d = false;                    // ovt_decoder_open_with("dav1d"): AV1 only
  bool skip_film_grain = false;               // OVT_FILM_GRAIN_SKIP (WI-1.507d, #1207): AV1 only, a no-op elsewhere
  int threads = 0;                            // 0 = libavcodec's choice
  // Tests: decode through this table instead of the builtin or the plugin's (never set by ovt_decoder_open*).
  const ovt_PlaybackDecoderApi* table = nullptr;
};

// True when `table` declares OVT_PLAYBACK_CAP_NO_FILM_GRAIN: its struct_size covers `caps` (a v1 table's does not) and
// the bit is set (chapter 7 §7.6.3, WI-1.507d, #1207).
[[nodiscard]] bool table_can_skip_film_grain(const ovt_PlaybackDecoderApi& table) noexcept;

// Parses an ovt_decoder_open_with() id ("ffmpeg", "ffmpeg:hevc_videotoolbox", "dav1d") for a stream of `codec`
// (ovt.fb.Codec). False when the id is unknown or names another codec.
[[nodiscard]] bool parse_decoder_id(const char* id, uint8_t codec, HostOptions* out);  // callers are guarded

class PlaybackHost {
 public:
  // Opens the decoder of `stream` (whose index is built; the stream outlives the host). On failure `*err` names the
  // diagnostic (DEC-PLUGIN-0001 when no table decodes the codec) and the status is returned.
  static ovt_status open(ovt_Stream& stream, const HostOptions& options, std::unique_ptr<PlaybackHost>* out,
                         HostError* err);
  ~PlaybackHost();
  PlaybackHost(const PlaybackHost&) = delete;
  PlaybackHost& operator=(const PlaybackHost&) = delete;
  PlaybackHost(PlaybackHost&&) = delete;
  PlaybackHost& operator=(PlaybackHost&&) = delete;

  // "ffmpeg:h264", "ffmpeg:hevc_videotoolbox", "dav1d" (ovt_decoder_id). A hardware path that libavcodec rejected after
  // open (VideoToolbox refusing the stream: the table falls back to software by itself) is named for what decodes, so
  // the id changes from "ffmpeg:h264_videotoolbox" to "ffmpeg:h264" at the first picture (#1550). Both strings live as
  // long as the host, so a pointer ovt_decoder_id returned earlier stays valid.
  [[nodiscard]] const std::string& id() const noexcept { return fell_back_.load() ? soft_id_ : id_; }
  // §7.6.3 Seeking: the next next() returns display_index. OVT_E_INVALID_ARG outside the stream, OVT_E_UNSUPPORTED
  // (DEC-PLAY-0002) without a random access point before it.
  ovt_status seek(int display_index, HostError* err);
  // The next picture in display order, one reference for the caller; *out == nullptr at the end of the stream.
  ovt_status next(ovt_Picture** out, HostError* err);

 private:
  PlaybackHost() = default;

  [[nodiscard]] const ovt::fb::StreamIndex& index() const noexcept;
  [[nodiscard]] uint32_t frame_count() const noexcept;
  ovt_status open_table(const HostOptions& options, HostError* err);
  ovt_status restart_at(int rap, HostError* err);
  [[nodiscard]] bool leads_rap(uint32_t d, int rap) const noexcept;
  [[nodiscard]] bool h264_idr(const ovt::fb::FrameInfo& f) const noexcept;
  ovt_status feed_next(HostError* err);
  ovt_status push_frame(uint32_t decode_index, HostError* err);
  ovt_status push_units(std::span<const uint32_t> units, uint32_t decode_index, HostError* err);
  ovt_status unit_bytes(uint32_t unit, std::vector<uint8_t>* out, HostError* err);
  ovt_status pull_ready(HostError* err);
  ovt_status end_of_stream(HostError* err) const;
  [[nodiscard]] int resolve_decode_index(const ovt_PlaybackFrame& frame) const noexcept;
  [[nodiscard]] bool wrap(const ovt_PlaybackFrame& frame, int decode_index, ovt_Picture** out);
  void drop_ready() noexcept;
  void load_stream_color() noexcept;
  void note_fallback() noexcept;

  ovt_Stream* stream_ = nullptr;
  const ovt::io::RandomAccessFile* file_ = nullptr;
  const ovt_PlaybackDecoderApi* api_ = nullptr;
  ovt_PlaybackDecoder* dec_ = nullptr;
  std::string id_;                      // what open() chose
  std::string soft_id_;                 // the software decoder of the same codec: id() after a hardware fallback
  bool hw_ = false;                     // the table reported a hardware path at open
  std::atomic<bool> fell_back_{false};  // the table dropped to software after open (#1550)
  std::string codec_name_;
  std::vector<uint8_t> packet_;         // the access unit being assembled
  std::vector<uint32_t> prefix_units_;  // parameter sets to send ahead of the current RAP's units
  // Role B packets not stored contiguously (#1055): units come from the source's walk, in unit order.
  std::unique_ptr<ovt::index::UnitCursor> cursor_;
  uint32_t cursor_next_ = 0;                               // the unit index cursor_->next() yields next
  std::map<uint32_t, std::vector<uint8_t>> prefix_bytes_;  // parameter-set units passed by the walk, kept for the RAP
  std::deque<ovt_Picture*> ready_;                         // decoded, not yet handed out (one reference each)
  int current_rap_ = -1;
  int next_decode_ = 0;      // the next frame to push
  int last_shown_ = -1;      // decode index of the last FrameInfo matched to an output frame
  int target_display_ = -1;  // pictures before it are dropped (seek), -1 when none
  bool flushed_ = false;     // flush() sent; the delayed frames are coming out
  bool ended_ = false;
  uint32_t pushed_since_rap_ = 0;
  uint32_t rejected_since_rap_ = 0;
  uint32_t emitted_since_rap_ = 0;
  // §7.6.3 end of stream (#1190): access units pushed since the table last output a frame (dropped ones included),
  // the rejected ones among them, and the decode index of the first.
  uint32_t pushed_since_output_ = 0;
  uint32_t rejected_since_output_ = 0;
  int first_since_output_ = -1;
  // §7.6.3 colour merge (WI-2.172): the stream's container and VUI colour, absent when unknown.
  std::optional<ovt_ColorDescription> container_color_;
  std::optional<ovt_ColorDescription> vui_color_;
  bool color_conflict_logged_ = false;  // DEC-HDR-0001 is logged once per decoder
};

// §6.6.1 rule 1: the interleaved Cb,Cr rows of a semi-planar (NV12 / P010) chroma plane, `rows` rows of `width`
// pairs of `sample_bytes` each at `stride` bytes, split into the Cb plane followed by the Cr plane in `out`
// (tightly packed, width * sample_bytes per row). Exposed for the tests (WI-2.171d).
void deinterleave_semi_planar(const uint8_t* interleaved, size_t stride, uint32_t width, uint32_t rows,
                              uint32_t sample_bytes, std::vector<uint8_t>* out);

// A picture with one reference that owns `storage` and has no decoder frame behind it: the raw path's (WI-1.132,
// raw_decoder.h). struct_size and opaque are set and *base is the first byte of the kept storage, for the plane
// pointers; the caller fills every other field. Released by picture_release like a table picture.
ovt_Picture* new_owned_picture(std::vector<uint8_t> storage, const uint8_t** base);

// The reference count of an ovt_Picture handed out by a host (ovt_picture_ref / ovt_picture_release).
void picture_ref(ovt_Picture* picture) noexcept;
void picture_release(ovt_Picture* picture) noexcept;

}  // namespace ovt::decode

#endif  // OVT_DECODE_PLAYBACK_HOST_HPP
