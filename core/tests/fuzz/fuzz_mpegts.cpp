// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the MPEG-TS packet layer (chapter 8 §8.6.7 and §8.9.4, WI-4.204). The whole input is the file.
// Invariants, each an abort when violated: no exception escapes; the walk is deterministic; every counted packet
// lies inside the file on the stride grid of its run; the per-PID packet counts add up to the packet count; the
// diagnostics list stays capped; the tree can be built and expanding the root until nothing changes terminates;
// decode_packet never reads past the span it is given. PES (WI-4.206a): decode_pes_header never reads past its span;
// every PES lies inside the packet range and its reread payload is never longer than its size; the sample tables
// can be built and agree with the PES list. Timing (WI-4.206b): every packet has its PID recorded, the PCR points
// lie inside the packet range in order, and the TsTiming table can be built and lists one point per PES.

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "container/mpegts/hdr_probe_ts.hpp"
#include "container/mpegts/ts_packets.hpp"
#include "io/memory_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace {

namespace ts = ovt::container::mpegts;

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

// PES packets and sample tables (WI-4.206a).
void check_pes(const ovt::io::MemoryFile& file, const ts::File& a, const ts::File& b,
               const ovt::container::Reader& reader, size_t size) {
  require(a.pes.size() == b.pes.size());
  require(reader.track_count() == static_cast<int>(a.pes.size()));
  for (size_t i = 0; i < a.pes.size(); ++i) {
    const ts::PesStream& s = a.pes[i];
    require(!s.packets.empty() && s.packets.size() == b.pes[i].packets.size());
    for (size_t j = 0; j < s.packets.size(); ++j) {
      const ts::PesPacket& p = s.packets[j];
      require(p.first_packet <= p.last_packet && p.last_packet < a.packet_count && p.offset <= size);
      require(p.pts < static_cast<int64_t>(ts::kTimestampWrap) && p.dts < static_cast<int64_t>(ts::kTimestampWrap));
      if (j < 64) {
        require(ts::read_pes_payload(file, a, s.pid, p).size() <= p.size);
      }
    }
    const auto table = reader.sample_table(static_cast<int>(i), 0, 0);
    require(flatbuffers::GetRoot<ovt::fb::SampleTable>(table.data())->count() == s.packets.size());
    // The §8.4.6 sync-sample probe over the PES payloads (WI-4.217): bounded, and a valid HdrMetadata or nothing.
    ovt::jobs::Cancel cancel;
    const auto hdr = ts::build_hdr_metadata(file, a, i, cancel);
    if (!hdr.empty()) {
      flatbuffers::Verifier verifier(hdr.data(), hdr.size());
      require(verifier.VerifyBuffer<ovt::fb::HdrMetadata>(nullptr));
    }
    // read_sample (WI-4.215b): the PES payload comes back whole or flagged truncated, never longer than its size.
    std::vector<uint8_t> bytes;
    for (const size_t j : {size_t{0}, s.packets.size() - 1}) {
      const auto r = reader.read_sample(static_cast<int>(i), j, bytes);
      require(r.has_value() && !r->contiguous && r->prefix_length == 0 && r->file_offset == s.packets[j].offset);
      require(bytes.size() <= s.packets[j].size && r->truncated == (bytes.size() < s.packets[j].size));
    }
    require(!reader.read_sample(static_cast<int>(i), s.packets.size(), bytes).has_value());
    const auto seek = reader.seek_sample(static_cast<int>(i), s.packets.size() - 1);
    require(!seek.has_value() || *seek < s.packets.size());
  }
}

// The timing table (WI-4.206b).
void check_timing(const ts::File& a, const ovt::container::Reader& reader) {
  require(a.timing.packet_pid.size() == a.packet_count);
  for (const ts::PcrStream& s : a.timing.pcr) {
    for (size_t j = 0; j < s.points.size(); ++j) {
      require(s.points[j].packet_index < a.packet_count && s.points[j].pcr < ts::kPcrWrap);
      require(j == 0 || s.points[j].packet_index > s.points[j - 1].packet_index);
    }
  }
  size_t pes_total = 0;
  for (const ts::PesStream& s : a.pes) {
    pes_total += s.packets.size();
  }
  const auto timing = reader.ts_timing();
  const auto* tt = flatbuffers::GetRoot<ovt::fb::TsTiming>(timing.data());
  require(tt->pts_dts()->size() == pes_total && tt->packet_size() == a.geometry.stride);
  require(tt->bitrate_per_pid()->size() <= a.pids.size() * ts::kBitrateWindowsMs.size());
}

// The TR 101 290 report (WI-4.207): a verifiable table of 14 checks whose first occurrences lie inside the file.
void check_report(const ts::File& a, const ovt::container::Reader& reader, size_t size) {
  const auto bytes = reader.ts_report();
  flatbuffers::Verifier verifier(bytes.data(), bytes.size());
  require(verifier.VerifyBuffer<ovt::fb::TsReport>(nullptr));
  const auto* r = flatbuffers::GetRoot<ovt::fb::TsReport>(bytes.data());
  require(r->packets() == a.packet_count && r->checks()->size() == 14);
  for (const auto* c : *r->checks()) {
    require(c->count() > 0 || (c->first_offset() == 0 && c->first_packet_index() == 0));
    require(c->first_packet_index() < a.packet_count && c->first_offset() <= size);
  }
  require(r->diagnostics()->size() <= ts::kMaxDiagnostics);
  require(bytes == reader.ts_report());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    // decode_packet on every prefix length of the head of the input (the sanitizers check the bounds).
    for (size_t n = 0; n <= 200 && n <= size; ++n) {
      (void)ts::decode_packet(std::span<const uint8_t>(data, n));
    }

    ts::PesHeader pes_header;
    for (size_t n = 0; n <= ts::kMaxPesHeader + 8 && n <= size; ++n) {
      (void)ts::decode_pes_header(std::span<const uint8_t>(data, n), pes_header);
    }

    // WI-4.217b: the DOVI descriptor decoder on every prefix of the head, and the AV1 start-code reader on the input.
    for (size_t n = 0; n <= 16 && n <= size; ++n) {
      (void)ts::decode_dovi_descriptor(std::span<const uint8_t>(data, n));
    }
    require(ts::av1_obus_from_ts(std::span<const uint8_t>(data, size)).size() <= size + size / 2 + 16);

    const ovt::io::MemoryFile file(std::span<const uint8_t>(data, size));
    const auto a = ts::parse(file);
    const auto b = ts::parse(file);
    require(a.has_value() == b.has_value());
    if (!a) {
      return 0;
    }
    require(a->packet_count == b->packet_count && a->diagnostics.size() == b->diagnostics.size());
    require(a->diagnostics.size() <= ts::kMaxDiagnostics);
    require(a->packet_count > 0 && !a->runs.empty());

    uint64_t next_index = 0;
    uint64_t last_sync = 0;
    for (const auto& r : a->runs) {
      require(r.first_packet == next_index && r.count > 0);
      require(r.sync_offset >= a->geometry.prefix);
      require(r.sync_offset + (r.count - 1) * a->geometry.stride + ts::kPacketBytes <= size);
      require(next_index == 0 || r.sync_offset > last_sync);
      next_index += r.count;
      last_sync = r.sync_offset + (r.count - 1) * a->geometry.stride;
    }
    require(next_index == a->packet_count);
    require(data[a->sync_offset(0)] == ts::kSyncByte && data[a->sync_offset(a->packet_count - 1)] == ts::kSyncByte);
    require(a->packet_offset(0) + a->geometry.prefix == a->sync_offset(0));

    uint64_t total = 0;
    for (const auto& p : a->pids) {
      require(p.packets > 0 && p.pid < ts::kPidCount);
      require(p.payload_packets <= p.packets && p.scrambled_packets <= p.packets && p.transport_errors <= p.packets);
      total += p.packets;
    }
    require(total == a->packet_count);

    auto reader = ts::make_reader(file);
    require(reader != nullptr);
    for (size_t i = 0; i <= a->packet_count / ts::kChildWindow + 1; ++i) {
      require(reader->expand(0) == OVT_OK);
    }
    const auto tree = reader->tree();
    require(!tree.empty());
    const auto* t = flatbuffers::GetRoot<ovt::fb::ContainerTree>(tree.data());
    // Root 0 is the packet tree; a second root `PSIT` carries the PSI/SI sections (WI-4.205).
    require(t->root()->size() == (a->psi.section_count > 0 ? 2U : 1U));
    require(t->root()->Get(0)->children()->size() == a->packet_count);
    require(a->psi.sections.size() <= ts::kMaxSections && a->psi.programs.size() <= 1024);
    require(a->psi.section_count == b->psi.section_count && a->psi.crc_errors == b->psi.crc_errors);
    require(reader->expand(a->packet_offset(0)) == OVT_OK);

    check_pes(file, *a, *b, *reader, size);
    check_timing(*a, *reader);
    check_report(*a, *reader, size);
  } catch (...) {
    std::abort();
  }
  return 0;
}
