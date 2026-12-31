// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The container-independent part of the chapter 08 §8.4.6 sync-sample probe (WI-4.217, #1312): the bounded loop over
// the sync samples of a track, the units of a codec configuration record and a collector for what color/bitstream_probe
// finds. The ISOBMFF, Matroska and MPEG-TS front ends supply the sample bytes and what they know about the codec;
// the SPS VUI, SEI and OBU parsers are those of color/bitstream_probe. Internal to libovt-core.

#ifndef OVT_CONTAINER_HDR_PROBE_H
#define OVT_CONTAINER_HDR_PROBE_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "color/bitstream_probe.hpp"
#include "demux/unit_split.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace ovt::container {

// §8.4.6. `max_bytes` bounds the sample bytes the bitstream probe reads: the probe stops before the sync sample that
// would take the total over it. `allow_slow_scan` lifts that bound (`max_sync_samples` still applies).
// SPEC-ASSUMPTION(#790): §8.4.6 declares allow_slow_scan without saying what it does.
struct HdrProbeOptions {
  uint32_t max_sync_samples = 8;
  uint32_t max_bytes = 16U << 20U;
  bool allow_slow_scan = false;
};

// What a front end knows about the stream it hands to probe_sync_samples().
struct ProbeStream {
  color::bitstream::Codec codec = color::bitstream::Codec::H265;
  demux::Framing framing = demux::Framing::LengthPrefixed;
  uint8_t nal_length_size = 4;  // LengthPrefixed only
  bool nal28_is_rpu = false;    // H.264 NAL 28 is the Dolby Vision RPU (dvav / dva1 sample entries)
};

// Fills `out` with the bytes of sample `index` (the front end reads them from wherever its container keeps them).
// `size` is the size the sample table gives; the reader may return fewer bytes (a truncated file).
using SampleReader = std::function<void(uint64_t index, uint64_t size, std::vector<uint8_t>& out)>;

// Probes the sync samples of `samples` (decode order; only count, size and is_sync are used, an empty is_sync means
// every sample is sync): up to options.max_sync_samples of them, stopping before the one that would take the bytes
// read over options.max_bytes. Each unit goes to color::bitstream::probe_unit() with the sample index as its position.
// A malformed unit ends its own probe. Throws ovt::Cancelled when `cancel` is requested between samples and whatever
// `read` throws. Returns the number of samples probed.
uint32_t probe_sync_samples(const fb::SampleTableT& samples, const ProbeStream& stream, const HdrProbeOptions& options,
                            const jobs::Cancel& cancel, const SampleReader& read, color::bitstream::Sink& sink);

}  // namespace ovt::container

#endif  // OVT_CONTAINER_HDR_PROBE_H
