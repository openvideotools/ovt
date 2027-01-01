// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MPEG-TS front end of the §8.4.6 sync-sample probe, see hdr_probe_ts.hpp.

#include "container/mpegts/hdr_probe_ts.hpp"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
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
constexpr uint8_t kStreamTypePrivatePes = 0x06;
constexpr uint8_t kTagRegistration = 0x05;

// The PMT ES loop descriptors of `pid`, over every program that names it.
std::vector<const Descriptor*> es_descriptors(const File& f, uint16_t pid) {
  std::vector<const Descriptor*> out;
  for (const Program& p : f.psi.programs) {
    for (const EsInfo& es : p.streams) {
      if (es.pid == pid) {
        for (const Descriptor& d : es.descriptors) {
          out.push_back(&d);
        }
      }
    }
  }
  return out;
}

// AV1 in a transport stream: private PES data whose registration_descriptor has format_identifier "AV01" (AV1
// carriage in MPEG-2 TS, AOM). SPEC-ASSUMPTION(#2162): §8.4.6 does not say how AV1 is recognised.
bool is_av1(const std::vector<const Descriptor*>& descriptors) {
  return std::ranges::any_of(descriptors, [](const Descriptor* d) {
    return d->tag == kTagRegistration && d->body.size() >= 4 && std::memcmp(d->body.data(), "AV01", 4) == 0;
  });
}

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

// [begin, end) of the escaped bytes after each 0x000001 start code of `payload`.
std::vector<std::pair<size_t, size_t>> ts_unit_ranges(std::span<const uint8_t> payload) {
  std::vector<std::pair<size_t, size_t>> units;
  size_t begin = 0;
  bool open = false;
  for (size_t i = 0; i + 2 < payload.size(); ++i) {
    if (payload[i] != 0 || payload[i + 1] != 0 || payload[i + 2] != 1) {
      continue;
    }
    if (open) {
      units.emplace_back(begin, i);
    }
    begin = i + 3;
    open = true;
    i += 2;
  }
  if (open) {
    units.emplace_back(begin, payload.size());
  }
  return units;
}

// Removes the emulation_prevention_three_bytes: 03 after 00 00 when the next byte is 00..03 or the unit ends.
void unescape(std::span<const uint8_t> escaped, std::vector<uint8_t>& unit) {
  unit.clear();
  int zeros = 0;
  for (size_t i = 0; i < escaped.size(); ++i) {
    const uint8_t byte = escaped[i];
    if (zeros >= 2 && byte == 3 && (i + 1 == escaped.size() || escaped[i + 1] <= 3)) {
      zeros = 0;
      continue;
    }
    unit.push_back(byte);
    zeros = byte == 0 ? zeros + 1 : 0;
  }
}

// Appends the OBU `unit` to `out` with an obu_size field (a unit that has one is copied, the splitter bounds it).
void append_section5(std::vector<uint8_t>& unit, std::vector<uint8_t>& out) {
  if (unit.empty()) {
    return;
  }
  const bool has_ext = (unit[0] & 0x04U) != 0;
  const size_t header = has_ext ? 2 : 1;
  if (unit.size() < header) {
    return;
  }
  if ((unit[0] & 0x02U) != 0) {
    // Exactly header + leb128 + obu_size bytes: a trailing zero must not read as a sizeless OBU to the splitter. A size
    // that runs past the unit (or a leb128 that does) keeps what is there.
    uint64_t size = 0;
    size_t at = header;
    bool complete = false;
    for (unsigned shift = 0; at < unit.size() && shift < 56; shift += 7) {
      const uint8_t b = unit[at++];
      size |= static_cast<uint64_t>(b & 0x7FU) << shift;
      if ((b & 0x80U) == 0) {
        complete = true;
        break;
      }
    }
    const size_t total = complete ? std::min<uint64_t>(unit.size(), at + size) : unit.size();
    out.insert(out.end(), unit.begin(), unit.begin() + static_cast<std::ptrdiff_t>(total));
    return;
  }
  while (unit.size() > header && unit.back() == 0) {
    unit.pop_back();  // trailing_zero_8bits before the next start code
  }
  out.push_back(static_cast<uint8_t>(unit[0] | 0x02U));
  if (has_ext) {
    out.push_back(unit[1]);
  }
  uint64_t size = unit.size() - header;
  do {
    const auto low = static_cast<uint8_t>(size & 0x7FU);
    size >>= 7U;
    out.push_back(static_cast<uint8_t>(low | (size != 0 ? 0x80U : 0U)));
  } while (size != 0);
  out.insert(out.end(), unit.begin() + static_cast<std::ptrdiff_t>(header), unit.end());
}

// The descriptor's signal row, its fields in `out` and CNT-5010 / CNT-5011 (§8.4.6 rule 1, SPEC-ASSUMPTION(#2162)).
void add_dovi_findings(fb::HdrMetadataT& out, const std::optional<DoviDescriptor>& dovi, bool rpu_found,
                       ovt_ColorDescription& c) {
  if (dovi) {
    out.dv_profile = dovi->profile;
    out.dv_level = dovi->level;
    out.dv_bl_compat_id = dovi->bl_signal_compatibility_id;
    out.dv_bl_present = dovi->bl_present;
    auto row = std::make_unique<fb::HdrSignalT>();
    row->source = "dovi_descriptor";
    row->box_offset = -1;
    row->sample_index = -1;
    row->unit_index = -1;
    row->present = true;
    row->summary = fmt::format("profile {} level {}, rpu {} el {} bl {}, bl_signal_compatibility_id {}", dovi->profile,
                               dovi->level, dovi->rpu_present ? 1 : 0, dovi->el_present ? 1 : 0,
                               dovi->bl_present ? 1 : 0, dovi->bl_signal_compatibility_id);
    out.signals.insert(out.signals.begin(), std::move(row));
    c.dv_profile = dovi->profile;
    c.dv_level = dovi->level;
  }
  if (rpu_found && !dovi) {
    add_diag(out, DiagCode::CNT_5010, "Dolby Vision RPU in bitstream but no DV configuration descriptor");
  }
  if (dovi && !rpu_found && out.probed_samples > 0) {
    add_diag(
        out, DiagCode::CNT_5011,
        fmt::format("DOVI_video_stream_descriptor present but no RPU found in {} sync samples", out.probed_samples));
  }
}

// The bitstream's own colour (no container-level colour exists, so §8.4.6 rule 1 has no box to win over it).
ovt_ColorDescription stream_colour_image(const FindingsSink& found) {
  ovt_ColorDescription c{};
  c.struct_size = sizeof(ovt_ColorDescription);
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
  return c;
}

}  // namespace

// Dolby, "Dolby Vision Streams Within the MPEG-2 Transport Stream Format" v1.2, DOVI_video_stream_descriptor,
// descriptor_tag 0xB0 (version as cited by FFmpeg's libavformat/mpegts.c; the layout was confirmed from that reader
// and not read from Dolby's document, #2162): dv_version_major u(8), dv_version_minor u(8), dv_profile u(7),
// dv_level u(6), rpu_present_flag u(1), el_present_flag u(1), bl_present_flag u(1); when bl_present_flag is 0 a
// 16-bit field (dependency_pid u(13), reserved u(3)); then, if a byte remains, dv_bl_signal_compatibility_id u(4)
// and 4 further bits (dv_md_compression, reserved) that are ignored.
std::optional<DoviDescriptor> decode_dovi_descriptor(std::span<const uint8_t> body) noexcept {
  if (body.size() < 4) {
    return std::nullopt;
  }
  DoviDescriptor d;
  d.version_major = body[0];
  d.version_minor = body[1];
  d.profile = static_cast<uint8_t>(body[2] >> 1U);
  d.level = static_cast<uint8_t>(((body[2] & 1U) << 5U) | (body[3] >> 3U));
  d.rpu_present = (body[3] & 0x04U) != 0;
  d.el_present = (body[3] & 0x02U) != 0;
  d.bl_present = (body[3] & 0x01U) != 0;
  size_t at = 4;
  if (!d.bl_present && body.size() >= at + 2) {
    d.dependency_pid = static_cast<uint16_t>(((body[at] & 0x1FU) << 8U) | body[at + 1]);
    d.has_dependency_pid = true;
    at += 2;
  }
  if (body.size() > at) {
    d.bl_signal_compatibility_id = static_cast<uint8_t>(body[at] >> 4U);
  }
  return d;
}

// AV1 in a transport stream (AOM "Carriage of AV1 in MPEG-2 TS", Working Group Draft of 25 March 2026, §3.2): each OBU
// is a ts_open_bitstream_unit, a 0x000001 start code and the low-overhead OBU with emulation prevention bytes (03
// after 00 00 when the next byte is 00..03). Returns the OBUs of `payload` in Section 5 form (obu_has_size_field 1),
// which is what demux::Framing::Av1Obu reads. SPEC-ASSUMPTION(#2162).
std::vector<uint8_t> av1_obus_from_ts(std::span<const uint8_t> payload) {
  std::vector<uint8_t> out;
  std::vector<uint8_t> unit;
  for (const auto& [from, to] : ts_unit_ranges(payload)) {
    unescape(payload.subspan(from, to - from), unit);
    append_section5(unit, out);
  }
  return out;
}

std::vector<uint8_t> build_hdr_metadata(const io::RandomAccessFile& file, const File& f, size_t track_index,
                                        const jobs::Cancel& cancel) {
  if (track_index >= f.pes.size()) {
    return {};
  }
  const PesStream& stream = f.pes[track_index];
  const std::vector<const Descriptor*> descriptors = es_descriptors(f, stream.pid);
  const bool av1 = stream.stream_type == kStreamTypePrivatePes && is_av1(descriptors);
  if (stream.stream_type != kStreamTypeAvc && stream.stream_type != kStreamTypeHevc && !av1) {
    return {};
  }
  // SPEC-ASSUMPTION(#2162): the DOVI_video_stream_descriptor is the configuration record of a TS track.
  std::optional<DoviDescriptor> dovi;
  for (const Descriptor* d : descriptors) {
    if (d->tag == kDoviDescriptorTag && !dovi) {
      dovi = decode_dovi_descriptor(d->body);
    }
  }
  // The SampleTable the probe loop takes: one entry per PES. A stream that never sets random_access_indicator has no
  // sync samples to find, so its first PES packets stand in for them (§8.4.6).
  fb::SampleTableT table;
  const bool flagged = std::ranges::any_of(stream.packets, [](const PesPacket& p) { return p.random_access; });
  for (const PesPacket& p : stream.packets) {
    table.offset.push_back(p.offset);
    table.size.push_back(p.size);
    table.is_sync.push_back(flagged ? p.random_access : true);
  }
  table.count = stream.packets.size();

  ProbeStream probe;
  probe.codec = av1 ? bitstream::Codec::AV1
                    : (stream.stream_type == kStreamTypeHevc ? bitstream::Codec::H265 : bitstream::Codec::H264);
  probe.framing = av1 ? demux::Framing::Av1Obu : demux::Framing::AnnexB;
  const HdrProbeOptions options;
  const SampleReader read = [&](uint64_t i, uint64_t /*size*/, std::vector<uint8_t>& bytes) {
    bytes = read_pes_payload(file, f, stream.pid, stream.packets[static_cast<size_t>(i)]);
    if (av1) {
      bytes = av1_obus_from_ts(bytes);
    }
  };
  FindingsSink found;
  fb::HdrMetadataT out;
  out.track_id = stream.pid;
  out.probed_samples = probe_sync_samples(table, probe, options, cancel, read, found);
  found.add_signals_to(out);

  ovt_ColorDescription c = stream_colour_image(found);
  color::HdrSignals signals;
  signals.primaries = c.primaries;
  signals.transfer = c.transfer;
  signals.mastering = found.sei_mdcv().has_value();
  signals.hdr10plus = found.has_hdr10plus();
  signals.dolby_vision = found.has_rpu() || dovi.has_value();
  c.has_hdr10plus = found.has_hdr10plus() ? 1 : 0;
  out.kind = static_cast<fb::HdrKind>(color::classify_hdr(signals));
  out.dv_rpu_present = found.has_rpu() || (dovi && dovi->rpu_present);
  out.dv_el_present = found.has_el() || (dovi && dovi->el_present);
  if (out.kind == fb::HdrKind::DolbyVision) {
    c.has_dolby_vision = 1;
    add_dovi_findings(out, dovi, found.has_rpu(), c);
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
