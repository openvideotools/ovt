// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Container C entry points that cross into the demux module (chapter 08 §8.7): ovt_container_demux_check
// (WI-1.232b, §8.1.4). The entry points that need only the container readers live in container.cpp (WI-1.200).

#include <flatbuffers/flatbuffers.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "api/buffer.hpp"
#include "api/last_error.hpp"
#include "container/container.hpp"
#include "container/format.hpp"
#include "demux/demuxer.h"
#include "io/ovt_file.hpp"
#include "ovt/container.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/result.hpp"
#include "ovt_container_generated.h"
#include "ovt_model_generated.h"

namespace ovt::container {

namespace {

using Tracks = std::vector<std::unique_ptr<fb::TrackInfoT>>;

// Reads every packet of the matched streams, so that the demuxer raises CNT-0904 for packets without a container
// sample (§8.7.3). A read error ends the pass: it is a demuxer finding of its own, not a matching one.
// match_tracks() alone returns CNT-0901..0903; the CNT-0904 half of the signature needs this one sequential pass over
// the file.
void read_all_packets(demux::Demuxer& d) {
  for (;;) {
    const auto r = d.read_packet();
    if (!r.has_value() || !r.value().has_value()) {
      return;
    }
  }
}

}  // namespace

ovt::Result<std::vector<fb::DiagnosticT>> demux_check(ovt_Container& c) {
  using R = ovt::Result<std::vector<fb::DiagnosticT>>;
  if (!c.reader || c.file == nullptr || c.file->file == nullptr) {
    return R::error(OVT_E_UNSUPPORTED, "demux_check: the container has no reader");
  }
  // §8.7.2 rule 5: the demuxer is picked from ContainerTree.format. "raw" needs a RawVideoFormat the Demuxer does not
  // take (WI-1.229), and a format without a libavformat name has no demuxer either: both are OVT_E_UNSUPPORTED
  // (acceptance test 3; tested at the C API, `ovt probe` has no --raw-format path yet).
  const std::string_view hint = format_name(c.format);
  if (hint == "raw" || !demux::libavformat_name(hint)) {
    return R::error(OVT_E_UNSUPPORTED, "demux_check: no libavformat demuxer for format '" + std::string(hint) + "'");
  }
  // Role A: the TrackInfos and SampleTables the reader builds (build_tracks, WI-1.218/1.219), unpacked for
  // match_tracks(). A reader without TrackInfos (IVF, Annex B, OBU) hands the matcher an empty list; a stream the
  // demuxer finds is then CNT-0903.
  Tracks tracks;
  std::vector<std::unique_ptr<fb::SampleTableT>> tables;
  std::vector<std::vector<uint64_t>> positions;  // per table: pkt->pos of each sample (Matroska), else empty
  const int n = c.reader->track_count();
  for (int i = 0; i < n; ++i) {
    const std::vector<uint8_t> info = c.reader->track_info(i);
    if (info.empty()) {
      continue;
    }
    tracks.emplace_back(flatbuffers::GetRoot<fb::TrackInfo>(info.data())->UnPack());
    const std::vector<uint8_t> table = c.reader->sample_table(i, 0, 0);
    tables.emplace_back(table.empty() ? nullptr : flatbuffers::GetRoot<fb::SampleTable>(table.data())->UnPack());
    positions.push_back(c.reader->sample_positions(i));
  }
  // Role B over the same file (rule 4 of §12.3.1: the caller makes no other call on the handle meanwhile). The
  // Demuxer lives inside this call (WI-1.232b notes: no second Demuxer lifetime on the handle), so the file is lent
  // without ownership.
  std::shared_ptr<io::RandomAccessFile> file(c.file->file.get(), [](io::RandomAccessFile*) {});
  auto opened = demux::Demuxer::open(std::move(file), hint);
  if (!opened.has_value()) {
    return R::error(opened.status(), "demux_check: " + opened.message());
  }
  demux::Demuxer& d = *opened.value();
  std::vector<fb::DiagnosticT> diags = demux::match_tracks(tracks, d);
  bool mapped = false;
  for (size_t i = 0; i < tracks.size(); ++i) {
    if (tracks[i]->avstream_index >= 0 && tables[i]) {
      demux::SampleMap map = demux::sample_map_from(*tables[i]);
      if (positions[i].size() == map.offset.size()) {
        map.block_pos = std::move(positions[i]);
      }
      d.set_sample_map(tracks[i]->avstream_index, std::move(map));
      mapped = true;
    }
  }
  if (mapped) {
    read_all_packets(d);
  }
  for (const fb::DiagnosticT& dg : d.diagnostics()) {
    diags.push_back(dg);
  }
  return R::ok(std::move(diags));
}

std::vector<uint8_t> pack_diagnostic_list(const std::vector<fb::DiagnosticT>& diagnostics) {
  fb::DiagnosticListT list;
  list.diagnostics.reserve(diagnostics.size());
  for (const fb::DiagnosticT& d : diagnostics) {
    list.diagnostics.push_back(std::make_unique<fb::DiagnosticT>(d));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::DiagnosticList::Pack(fbb, &list), kDiagnosticListIdentifier);
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

}  // namespace ovt::container

extern "C" {

OVT_API ovt_status ovt_container_demux_check(ovt_Container* container, ovt_Buffer* out) noexcept {
  ovt::api::clear_last_error();
  if (container == nullptr || out == nullptr) {
    return OVT_E_INVALID_ARG;
  }
  *out = ovt_Buffer{nullptr, 0};
  try {
    auto r = ovt::container::demux_check(*container);
    if (!r.has_value()) {
      return r.status();
    }
    const std::vector<uint8_t> bytes = ovt::container::pack_diagnostic_list(r.value());
    return ovt::api::make_buffer(bytes.data(), bytes.size(), out);
  } catch (...) {
    return ovt::container::status_of_current_exception();
  }
}

}  // extern "C"
