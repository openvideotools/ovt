// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MPEG-TS front end of the §8.4.6 sync-sample probe, see hdr_probe_ts.hpp.

#include "container/mpegts/hdr_probe_ts.hpp"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <utility>

#include "color/hdr_kind.hpp"
#include "container/diagnostics.h"
#include "container/hdr_probe.h"
#include "ovt/color.h"
#include "ovt_container_generated.h"

namespace ovt::container::mpegts {

namespace {

namespace bitstream = color::bitstream;

constexpr uint8_t kStreamTypeAvc = 0x1B;
constexpr uint8_t kStreamTypeHevc = 0x24;

void add_diag(fb::HdrMetadataT& out, DiagCode code, std::string message) {
  const DiagInfo& info = diag(code);
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(info.severity);
  d->code = std::string(info.code);
  d->message = std::move(message);
  d->span = std::make_unique<fb::BitSpan>(0U, 0U);
  d->spec_ref = std::string(info.spec_ref);
  out.diagnostics.push_back(std::move(d));
}

void fill_statics(const FindingsSink& found, ovt_ColorDescription& c) {
  if (const auto& m = found.sei_mdcv(); m) {
    for (size_t i = 0; i < 3; ++i) {
      c.mdcv_primaries[i][0] = m->x.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
      c.mdcv_primaries[i][1] = m->y.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    }
    c.mdcv_white_point[0] = m->wx;
    c.mdcv_white_point[1] = m->wy;
    c.mdcv_max_luminance = m->max;
    c.mdcv_min_luminance = m->min;
  }
  if (const auto& l = found.sei_cll(); l) {
    c.max_cll = l->max_cll;
    c.max_fall = l->max_fall;
  }
}

}  // namespace

std::vector<uint8_t> build_hdr_metadata(const io::RandomAccessFile& file, const File& f, size_t track_index,
                                        const jobs::Cancel& cancel) {
  if (track_index >= f.pes.size()) {
    return {};
  }
  const PesStream& stream = f.pes[track_index];
  if (stream.stream_type != kStreamTypeAvc && stream.stream_type != kStreamTypeHevc) {
    return {};
  }
  // The SampleTable the probe loop takes: one entry per PES. A stream that never sets random_access_indicator has no
  // sync samples to find, so its first PES packets stand in for them.
  // SPEC-ASSUMPTION(#2113): no random_access_indicator on the PID means its first PES packets are probed; no DOVI
  // descriptor is read, so an in-band RPU raises neither CNT-5010 nor CNT-5011.
  fb::SampleTableT table;
  const bool flagged = std::ranges::any_of(stream.packets, [](const PesPacket& p) { return p.random_access; });
  for (const PesPacket& p : stream.packets) {
    table.offset.push_back(p.offset);
    table.size.push_back(p.size);
    table.is_sync.push_back(flagged ? p.random_access : true);
  }
  table.count = stream.packets.size();

  ProbeStream probe;
  probe.codec = stream.stream_type == kStreamTypeHevc ? bitstream::Codec::H265 : bitstream::Codec::H264;
  probe.framing = demux::Framing::AnnexB;
  const HdrProbeOptions options;
  const SampleReader read = [&](uint64_t i, uint64_t /*size*/, std::vector<uint8_t>& bytes) {
    bytes = read_pes_payload(file, f, stream.pid, stream.packets[static_cast<size_t>(i)]);
  };
  FindingsSink found;
  fb::HdrMetadataT out;
  out.track_id = stream.pid;
  out.probed_samples = probe_sync_samples(table, probe, options, cancel, read, found);
  found.add_signals_to(out);

  // No container-level colour exists, so the bitstream's own description is the colour (§8.4.6 rule 1 has no box to
  // win over it).
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
  color::HdrSignals signals;
  if (const auto& s = found.stream_colour(); s) {
    c.chroma_siting = s->chroma_siting;
    c.chroma_format = s->chroma_format;
    c.bit_depth = s->bit_depth;
    c.full_range = s->triple.full_range ? 1 : 0;
    if (s->description_present) {
      c.primaries = s->triple.primaries;
      c.transfer = s->triple.transfer;
      c.matrix = s->triple.matrix;
    }
  }
  fill_statics(found, c);
  signals.primaries = c.primaries;
  signals.transfer = c.transfer;
  signals.mastering = found.sei_mdcv().has_value();
  signals.hdr10plus = found.has_hdr10plus();
  signals.dolby_vision = found.has_rpu();
  c.has_hdr10plus = found.has_hdr10plus() ? 1 : 0;
  out.kind = static_cast<fb::HdrKind>(color::classify_hdr(signals));
  out.dv_rpu_present = found.has_rpu();
  out.dv_el_present = found.has_el();
  if (out.kind == fb::HdrKind::DolbyVision) {
    c.has_dolby_vision = 1;
  } else if (out.kind == fb::HdrKind::PQ_NoStatic) {
    add_diag(out, DiagCode::CNT_5012, "PQ without static metadata");
  }
  out.color.resize(sizeof c);
  std::memcpy(out.color.data(), &c, sizeof c);  // little-endian hosts only (§0.5.6)

  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::HdrMetadata::Pack(fbb, &out));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

}  // namespace ovt::container::mpegts
