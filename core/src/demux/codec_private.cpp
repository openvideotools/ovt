// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// codec_private for the plugin's create() (chapter 08 §8.7.6, WI-1.233).

#include "demux/codec_private.h"

#include <array>
#include <string_view>

#include "demux/unit_split.h"

namespace ovt::demux {

namespace {

std::string_view record_fourcc(ovt::fb::Codec codec) {
  switch (codec) {
    case ovt::fb::Codec::H264:
      return "avcC";
    case ovt::fb::Codec::H265:
      return "hvcC";
    case ovt::fb::Codec::AV1:
      return "av1C";
    case ovt::fb::Codec::VP9:
      return "vpcC";
    default:
      return {};
  }
}

// Rank of a parameter-set NAL type for `codec` (0 = VPS, 1 = SPS, 2 = PPS); -1 when it is none.
int ps_rank(ovt::fb::Codec codec, uint8_t nal_header) {
  if (codec == ovt::fb::Codec::H264) {
    const unsigned type = nal_header & 0x1FU;
    return type == 7 ? 1 : (type == 8 ? 2 : -1);
  }
  const unsigned type = (nal_header >> 1) & 0x3FU;
  return type == 32 ? 0 : (type == 33 ? 1 : (type == 34 ? 2 : -1));
}

}  // namespace

std::vector<std::vector<uint8_t>> annexb_parameter_sets(std::span<const uint8_t> extradata, ovt::fb::Codec codec) {
  std::array<std::vector<std::vector<uint8_t>>, 3> by_rank;
  if (codec == ovt::fb::Codec::H264 || codec == ovt::fb::Codec::H265) {
    std::vector<uint8_t> scratch;
    const SplitResult split = split_units(extradata, Framing::AnnexB, 0, scratch);
    for (const UnitSpan& u : split.units) {
      if (u.length == 0 || u.offset_in_packet + u.length > extradata.size()) {
        continue;
      }
      const std::span<const uint8_t> nal = extradata.subspan(u.offset_in_packet, u.length);
      const int rank = ps_rank(codec, nal[0]);
      if (rank >= 0) {
        by_rank[static_cast<size_t>(rank)].emplace_back(nal.begin(), nal.end());
      }
    }
  }
  std::vector<std::vector<uint8_t>> out;
  for (auto& group : by_rank) {
    for (auto& nal : group) {
      out.push_back(std::move(nal));
    }
  }
  return out;
}

CodecPrivateBytes resolve_codec_private(const StreamInfo& stream, const ovt::fb::TrackInfoT* track) {
  CodecPrivateBytes out;
  const std::string_view want = record_fourcc(stream.codec);
  if (track != nullptr && !want.empty()) {
    for (const auto& cp : track->codec_private) {
      if (cp && cp->fourcc == want && !cp->bytes.empty()) {
        out.fourcc = cp->fourcc;
        out.bytes = cp->bytes;
        return out;
      }
    }
  }
  out.fourcc = stream.codec_private_fourcc;
  if (out.fourcc == "avcC" || out.fourcc == "hvcC" || out.fourcc == "av1C") {
    out.bytes = stream.codec_private;
  } else if (out.fourcc == "annexb") {
    out.parameter_sets = annexb_parameter_sets(stream.annexb_extradata, stream.codec);
  } else if (out.fourcc == "vpcC") {
    // libavformat leaves extradata empty for VP9; without a Role A record there are no bytes to pass.
    out.fourcc = "none";
  }
  return out;
}

}  // namespace ovt::demux
