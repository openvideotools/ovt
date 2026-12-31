// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The container-independent sync-sample probe of chapter 08 §8.4.6 (WI-4.217), see hdr_probe.h.

#include "container/hdr_probe.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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

namespace {

// Reads `n` bytes at `at` of `r`, or an empty span when they are not all inside it.
std::span<const uint8_t> take(std::span<const uint8_t> r, size_t at, size_t n) {
  return at <= r.size() && n <= r.size() - at ? r.subspan(at, n) : std::span<const uint8_t>{};
}

// `count` length-prefixed (u16) units from `at`; returns the position after them, or npos when one is cut.
size_t read_units16(std::span<const uint8_t> r, size_t at, size_t count, std::vector<std::vector<uint8_t>>& out) {
  for (size_t i = 0; i < count; ++i) {
    const std::span<const uint8_t> head = take(r, at, 2);
    if (head.empty()) {
      return std::string::npos;
    }
    const size_t len = (size_t{head[0]} << 8U) | head[1];
    const std::span<const uint8_t> unit = take(r, at + 2, len);
    if (unit.size() != len) {
      return std::string::npos;
    }
    if (len > 0) {
      out.emplace_back(unit.begin(), unit.end());
    }
    at += 2 + len;
  }
  return at;
}

}  // namespace

ConfigUnits config_units(bitstream::Codec codec, std::span<const uint8_t> record) {
  ConfigUnits out;
  switch (codec) {
    case bitstream::Codec::H264: {
      if (record.size() < 6) {
        break;
      }
      out.nal_length_size = static_cast<uint8_t>((record[4] & 3U) + 1U);
      const size_t sps = record[5] & 0x1FU;
      const size_t at = read_units16(record, 6, sps, out.units);
      (void)at;  // the picture parameter sets carry no colour
      break;
    }
    case bitstream::Codec::H265: {
      constexpr size_t kArrays = 22;
      if (record.size() <= kArrays) {
        break;
      }
      out.nal_length_size = static_cast<uint8_t>((record[21] & 3U) + 1U);
      size_t at = kArrays + 1;
      for (size_t a = 0; a < record[kArrays]; ++a) {
        const std::span<const uint8_t> head = take(record, at, 3);
        if (head.empty()) {
          break;
        }
        at = read_units16(record, at + 3, (size_t{head[1]} << 8U) | head[2], out.units);
        if (at == std::string::npos) {
          break;
        }
      }
      break;
    }
    case bitstream::Codec::AV1: {
      if (record.size() <= 4) {
        break;
      }
      const std::span<const uint8_t> obus = record.subspan(4);
      std::vector<uint8_t> scratch;
      const demux::SplitResult split = demux::split_units(obus, demux::Framing::Av1Obu, 0, scratch);
      for (size_t i = 0; i < split.units.size(); ++i) {
        const std::span<const uint8_t> obu = demux::unit_bytes(obus, split, scratch, i);
        out.units.emplace_back(obu.begin(), obu.end());
      }
      break;
    }
  }
  return out;
}

bool FindingsSink::first(std::string_view source, bitstream::UnitPos at, std::string summary) {
  if (std::ranges::any_of(signals_, [&](const Signal& s) { return s.source == source; })) {
    return false;
  }
  signals_.push_back({std::string(source), at, std::move(summary)});
  return true;
}

void FindingsSink::colour(bitstream::StreamColour s, bitstream::UnitPos at) {
  if (colour_) {
    return;
  }
  std::string summary = s.description_present
                            ? bitstream::text(s.triple) + (s.triple.full_range ? " full range" : " limited range")
                            : std::string("no colour description");
  summary += fmt::format(", {}-bit, chroma_format {}", s.bit_depth, s.chroma_format);
  (void)first(s.source, at, std::move(summary));
  colour_ = std::move(s);
}

void FindingsSink::mdcv(std::string_view source, bitstream::UnitPos at, const bitstream::Mdcv& m) {
  if (first(source, at, bitstream::text(m)) && !mdcv_) {
    mdcv_ = m;
  }
}

void FindingsSink::cll(std::string_view source, bitstream::UnitPos at, const bitstream::Cll& c) {
  if (first(source, at, bitstream::text(c)) && !cll_) {
    cll_ = c;
  }
}

void FindingsSink::hdr10plus(std::string_view source, bitstream::UnitPos at, uint8_t application_version,
                             uint8_t num_windows, std::string summary) {
  if (first(source, at, std::move(summary)) && !hdr10plus_) {
    hdr10plus_version_ = application_version;
    hdr10plus_windows_ = num_windows;
  }
  hdr10plus_ = true;
}

void FindingsSink::dolby_rpu(std::string_view source, bitstream::UnitPos at, std::string summary) {
  rpu_ = true;
  (void)first(source, at, std::move(summary));
}

void FindingsSink::dolby_el(std::string_view source, bitstream::UnitPos at, std::string summary) {
  el_ = true;
  (void)first(source, at, std::move(summary));
}

void FindingsSink::note(std::string_view source, bitstream::UnitPos at, std::string summary) {
  (void)first(source, at, std::move(summary));
}

void FindingsSink::add_signals_to(fb::HdrMetadataT& out) const {
  for (const Signal& s : signals_) {
    auto it =
        std::ranges::find_if(out.signals, [&](const auto& o) { return o && o->source == s.source && !o->present; });
    if (it == out.signals.end()) {
      out.signals.push_back(std::make_unique<fb::HdrSignalT>());
      it = std::prev(out.signals.end());
    }
    fb::HdrSignalT& row = **it;
    row.source = s.source;
    row.box_offset = -1;
    row.sample_index = s.at.sample;
    row.unit_index = s.at.unit;
    row.present = true;
    row.summary = s.summary;
  }
  if (hdr10plus_) {
    out.hdr10plus_application_version = hdr10plus_version_;
    out.hdr10plus_num_windows = hdr10plus_windows_;
  }
}

}  // namespace ovt::container
