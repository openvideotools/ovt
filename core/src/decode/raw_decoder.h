// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The host's raw path behind ovt/decode.h (chapter 07 §7.6.3 step 0, WI-1.132, spec-question #1774): pictures of a
// stream whose container is y4m or raw YUV, read by raw_frames (WI-3.322) without a playback table or plugin.
// Decoder id "raw", never hardware. Every frame is a random access point and decode order is display order, so the
// container's SampleTable is the index and no StreamIndex is built. Pictures own copies of their planes (§6.6.1 rule 1)
// and carry the same reference count as the playback host's (picture_ref / picture_release).
// Internal header (not installed); core/src/api/decode_api.cpp wraps it.

#ifndef OVT_DECODE_RAW_DECODER_H
#define OVT_DECODE_RAW_DECODER_H

#include <cstdint>
#include <memory>
#include <string>

#include "container/raw_frames.h"
#include "decode/playback_host.hpp"
#include "ovt/decode.h"

struct ovt_Stream;

namespace ovt::decode {

// The ovt_decoder_id() of the raw path.
inline constexpr const char* kRawDecoderId = "raw";

// True when `stream` is a y4m or raw YUV stream, which only the raw path decodes (§7.6.3 step 0).
[[nodiscard]] bool is_raw_stream(const ovt_Stream& stream) noexcept;

class RawDecoder {
 public:
  // Opens the raw path over `stream` (is_raw_stream; the stream outlives the decoder). prefer_hw =
  // OVT_PLAYBACK_REQUIRE_HW is OVT_E_UNSUPPORTED with DEC-PLAY-0003; OVT_PLAYBACK_PREFER_HW opens and logs the
  // fallback once at level 2. A format raw_frames refuses (packed, RGB) keeps its status and message.
  static ovt_status open(ovt_Stream& stream, uint8_t prefer_hw, std::unique_ptr<RawDecoder>* out, HostError* err);
  ~RawDecoder();
  RawDecoder(const RawDecoder&) = delete;
  RawDecoder& operator=(const RawDecoder&) = delete;
  RawDecoder(RawDecoder&&) = delete;
  RawDecoder& operator=(RawDecoder&&) = delete;

  [[nodiscard]] const std::string& id() const noexcept { return id_; }
  // Direct lookup: the next next() returns `display_index`. OVT_E_INVALID_ARG outside 0 .. frame_count - 1.
  ovt_status seek(int display_index, HostError* err);
  // The next picture, one reference for the caller; *out == nullptr after the last frame.
  ovt_status next(ovt_Picture** out, HostError* err);

 private:
  RawDecoder() = default;

  std::unique_ptr<container::raw::RawFrames> frames_;
  std::string id_ = kRawDecoderId;
  uint64_t next_ = 0;
};

}  // namespace ovt::decode

#endif  // OVT_DECODE_RAW_DECODER_H
