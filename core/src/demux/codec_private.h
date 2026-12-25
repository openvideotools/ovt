// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// codec_private for the plugin's create() (chapter 08 §8.7.6, WI-1.233): which bytes the plugin host passes as
// `codec_private` (avcC / hvcC / av1C, or none for Annex B and elementary streams), and the parameter sets of an
// Annex B stream that are pushed as units before the first slice. Internal header (not installed).

#ifndef OVT_DEMUX_CODEC_PRIVATE_H
#define OVT_DEMUX_CODEC_PRIVATE_H

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "demux/demuxer.h"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::demux {

struct CodecPrivateBytes {
  std::string fourcc = "none";  // "avcC", "hvcC", "av1C", "vpcC", "annexb" or "none" (§8.7.6)
  std::vector<uint8_t> bytes;   // empty for "annexb" and "none": pass nullptr, 0 to create()
  // Annex B only: the VPS/SPS/PPS NAL units (no start code) the extradata carries, ordered VPS, SPS, PPS (§8.7.6).
  std::vector<std::vector<uint8_t>> parameter_sets;
};

// §8.7.6 rule: with a Role A `track` (TrackInfo of the matched track) the avcC / hvcC / av1C / vpcC record that fits
// `stream.codec` is preferred over the libavformat copy; without one (or without a fitting record) the stream's
// extradata decides. `track` may be null.
[[nodiscard]] CodecPrivateBytes resolve_codec_private(const StreamInfo& stream, const ovt::fb::TrackInfoT* track);

// Splits start-coded `extradata` (§8.7.4) and returns the parameter-set NAL units of `codec` (H264: SPS 7, PPS 8;
// H265: VPS 32, SPS 33, PPS 34), VPS before SPS before PPS, each kind in stream order. Other codecs: empty.
[[nodiscard]] std::vector<std::vector<uint8_t>> annexb_parameter_sets(std::span<const uint8_t> extradata,
                                                                      ovt::fb::Codec codec);

}  // namespace ovt::demux

#endif  // OVT_DEMUX_CODEC_PRIVATE_H
