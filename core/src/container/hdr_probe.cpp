// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The container-independent sync-sample probe of chapter 08 §8.4.6 (WI-4.217), see hdr_probe.h.

#include "container/hdr_probe.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "ovt/cxx/bitreader.hpp"

namespace ovt::container {

namespace bitstream = color::bitstream;

uint32_t probe_sync_samples(const fb::SampleTableT& samples, const ProbeStream& stream, const HdrProbeOptions& options,
                            const jobs::Cancel& cancel, const SampleReader& read, bitstream::Sink& sink) {
  const auto count = std::min<uint64_t>({samples.count, samples.offset.size(), samples.size.size()});
  uint64_t budget = 0;
  uint32_t probed = 0;
  std::vector<uint8_t> bytes;
  for (uint64_t i = 0; i < count && probed < options.max_sync_samples; ++i) {
    if (i < samples.is_sync.size() && !samples.is_sync[i]) {
      continue;
    }
    const uint64_t size = samples.size[i];
    // SPEC-ASSUMPTION(#790): stop before the sample that would take the bytes read over max_bytes.
    if (!options.allow_slow_scan && budget + size > options.max_bytes) {
      break;
    }
    cancel.throw_if_requested();
    read(i, size, bytes);
    budget += size;
    ++probed;
    std::vector<uint8_t> scratch;
    const demux::SplitResult split = demux::split_units(bytes, stream.framing, stream.nal_length_size, scratch);
    for (size_t u = 0; u < split.units.size(); ++u) {
      const std::span<const uint8_t> unit = demux::unit_bytes(bytes, split, scratch, u);
      try {
        bitstream::probe_unit(stream.codec, unit, {static_cast<int64_t>(i), static_cast<int64_t>(u)}, sink,
                              stream.nal28_is_rpu);
      } catch (const ParseError&) {
        // A malformed unit ends its own probe; what was found before it stays.
      }
    }
  }
  return probed;
}

}  // namespace ovt::container
