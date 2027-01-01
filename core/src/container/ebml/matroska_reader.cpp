// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See matroska_reader.hpp. Chapter 08 §8.6.7, WI-4.202e.
//
// Spec rc122 (#1358): the points §8.6.7 leaves open for the reader, decided here:
//   1. A file whose first top-level element is not the EBML header is not Matroska (OVT_E_CORRUPT); the empty-tree stub
//      of #953 is gone; the analysis path reads units through read_sample() (WI-4.215b).
//   2. track_info() reports `sample_count` of the track's SampleTable once sample_table() has built it, else 0 (the
//      model's value): building it needs a pass over every Cluster, which track_info() must not start, per track and
//      uncancellable (Reviewer C, #1359).
//   3. hdr_metadata() returns the HdrMetadata built at open (box level and the BlockAdditions probe of the first 64
//      blocks); `cancel` is not consulted. encryption() ignores `first`/`count`: Matroska keeps no per-sample records.
//   4. An unexpanded Cluster carries CNT-0007 in the tree (§8.2.4); expand(offset) drops it. expand(offset) reads a
//   Cluster once; any other element is a no-op OK, an offset that starts no element is
//      OVT_E_INVALID_ARG. The tree carries the walk's findings and the model's CNT-EBML-0006..0008.
#include "container/ebml/matroska_reader.hpp"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <span>
#include <string>
#include <utility>

#include "container/diagnostics.h"
#include "container/isobmff/sample_table.h"
#include "ovt_container_generated.h"

namespace ovt::container::ebml {

namespace {

template <typename T>
std::vector<uint8_t> pack(const T& object) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(T::TableType::Pack(fbb, &object));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

}  // namespace

bool MatroskaReader::open() {
  walk_ = walk(file_);
  // A Matroska file starts with an EBML header element (0x1A45DFA3); anything else is not this format.
  if (walk_.top_level.empty() || walk_.top_level.front()->description != "EBML") {
    return false;
  }
  const jobs::Cancel never;
  model_ = build_matroska_model(file_, walk_, never);
  attach_codec_private(walk_, model_);  // WI-4.202d (#1347): the decoded records sit under their elements in the tree
  index(walk_.top_level);
  return true;
}

// NOLINTNEXTLINE(misc-no-recursion): the walk bounds the depth (kMaxDepth)
void MatroskaReader::index(const BoxNodes& nodes) {
  for (const auto& n : nodes) {
    if (n->file_span) {
      offsets_.insert(n->file_span->offset());
    }
    index(n->children);
  }
}

// Thread safety: tree() and expand() rely on the caller's tree mutex (ovt_Container::bytes.tree_mutex(), taken by
// refresh_tree/expand_box in container.cpp); both touch walk_, offsets_, expanded_ and revision_. table() reads only
// the Segment-level children (Tracks, Cues) and the immutable file spans, and read_cluster() expands a copy of a
// Cluster, never the children that expand() replaces: keep it that way. model_ is immutable after open(). tables_ has
// its own mutex.
std::vector<uint8_t> MatroskaReader::tree() const {
  fb::ContainerTreeT t;
  t.format = "ebml";
  t.root.reserve(walk_.top_level.size());
  for (const auto& n : walk_.top_level) {
    t.root.push_back(std::make_unique<fb::BoxNodeT>(*n));
  }
  for (auto& top : t.root) {
    for (auto& c : top->children) {
      if (is_cluster(*c) && c->file_span && !expanded_.contains(c->file_span->offset())) {
        const DiagInfo& info = diag(DiagCode::CNT_0007);
        auto d = std::make_unique<fb::DiagnosticT>();
        d->severity = static_cast<fb::Severity>(info.severity);
        d->code = std::string(info.code);
        d->message = "Cluster at offset " + std::to_string(c->file_span->offset()) + " is not expanded yet";
        d->span = std::make_unique<fb::BitSpan>(0U, 0U);
        d->spec_ref = std::string(info.spec_ref);
        c->diagnostics.push_back(std::move(d));
      }
    }
  }
  for (const auto& d : walk_.diagnostics) {
    t.diagnostics.push_back(std::make_unique<fb::DiagnosticT>(*d));
  }
  for (const auto& d : model_.diagnostics) {
    t.diagnostics.push_back(std::make_unique<fb::DiagnosticT>(*d));
  }
  for (const auto& tr : model_.tracks) {
    t.tracks.push_back(std::make_unique<fb::TrackInfoT>(*tr));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::ContainerTree::Pack(fbb, &t));
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

std::shared_ptr<const fb::SampleTableT> MatroskaReader::table(size_t ordinal, jobs::Cancel& cancel) const {
  if (ordinal >= model_.tracks.size()) {
    return nullptr;
  }
  const std::lock_guard lock(tables_mutex_);  // held over the build: a second caller waits instead of repeating it
  auto it = tables_.find(ordinal);
  if (it == tables_.end()) {
    std::vector<uint64_t> block_pos;
    std::unique_ptr<fb::SampleTableT> built =
        build_sample_table(file_, walk_, model_.tracks[ordinal]->track_id, cancel, &block_pos);
    positions_[ordinal] = std::move(block_pos);
    it = tables_.emplace(ordinal, std::move(built)).first;
  }
  return it->second;
}

std::vector<uint8_t> MatroskaReader::track_info(int track_index) const {
  if (track_index < 0 || static_cast<size_t>(track_index) >= model_.tracks.size()) {
    return {};
  }
  const auto ordinal = static_cast<size_t>(track_index);
  fb::TrackInfoT info(*model_.tracks[ordinal]);
  {
    const std::lock_guard lock(tables_mutex_);
    if (const auto it = tables_.find(ordinal); it != tables_.end() && it->second) {
      info.sample_count = it->second->count;  // known once sample_table() has built it
    }
  }
  return pack(info);
}

std::vector<uint64_t> MatroskaReader::sample_positions(int track_index) const {
  if (track_index < 0 || table(static_cast<size_t>(track_index), jobs::Cancel::never()) == nullptr) {
    return {};
  }
  const std::lock_guard lock(tables_mutex_);
  const auto it = positions_.find(static_cast<size_t>(track_index));
  return it != positions_.end() ? it->second : std::vector<uint64_t>{};
}

std::optional<SampleRead> MatroskaReader::read_sample(int track_index, uint64_t sample_index,
                                                      std::vector<uint8_t>& bytes) const {
  if (track_index < 0 || static_cast<size_t>(track_index) >= model_.tracks.size()) {
    return std::nullopt;
  }
  const auto ordinal = static_cast<size_t>(track_index);
  const ContentCompression* comp = ordinal < model_.compression.size() ? &model_.compression[ordinal] : nullptr;
  if (comp != nullptr && comp->present && comp->algo != 3) {
    return std::nullopt;  // SPEC-ASSUMPTION(#2115): zlib, bzlib and lzo frames are not reproduced
  }
  const std::shared_ptr<const fb::SampleTableT> t = table(ordinal, jobs::Cancel::never());
  if (!t || sample_index >= t->count || sample_index >= t->offset.size() || sample_index >= t->size.size()) {
    return std::nullopt;
  }
  const uint64_t offset = t->offset[static_cast<size_t>(sample_index)];
  const uint64_t size = t->size[static_cast<size_t>(sample_index)];
  const uint64_t file_size = file_.size();
  SampleRead r;
  r.file_offset = offset;
  const size_t prefix = comp != nullptr && comp->present ? comp->settings.size() : 0;
  r.prefix_length = static_cast<uint32_t>(prefix);
  // Both numbers come from the file: clamp to what it holds before allocating.
  const uint64_t available = offset >= file_size ? 0 : std::min<uint64_t>(size, file_size - offset);
  r.truncated = available < size;
  bytes.clear();
  bytes.resize(prefix + static_cast<size_t>(available));
  if (prefix != 0) {
    std::copy(comp->settings.begin(), comp->settings.end(), bytes.begin());
  }
  if (available != 0) {
    const size_t got =
        file_.read(offset, static_cast<size_t>(available), std::span<uint8_t>(bytes).subspan(prefix).data());
    bytes.resize(prefix + got);
    r.truncated = r.truncated || got < available;
  }
  return r;
}

std::optional<uint64_t> MatroskaReader::sample_count(int track_index) const {
  if (track_index < 0) {
    return std::nullopt;
  }
  const std::shared_ptr<const fb::SampleTableT> t = table(static_cast<size_t>(track_index), jobs::Cancel::never());
  return t ? std::optional<uint64_t>(t->count) : std::nullopt;
}

std::vector<uint8_t> MatroskaReader::sample_table(int track_index, uint32_t first, uint32_t count) const {
  if (track_index < 0) {
    return {};
  }
  const std::shared_ptr<const fb::SampleTableT> t = table(static_cast<size_t>(track_index), jobs::Cancel::never());
  if (!t) {
    return {};
  }
  const flatbuffers::DetachedBuffer buf = isobmff::serialise(*isobmff::slice_sample_table(*t, first, count));
  const std::span<const uint8_t> bytes(buf.data(), buf.size());
  return {bytes.begin(), bytes.end()};
}

std::vector<uint8_t> MatroskaReader::hdr_metadata(int track_index, jobs::Cancel& cancel) const {
  (void)cancel;  // the probe ran when the reader was opened
  if (track_index < 0 || static_cast<size_t>(track_index) >= model_.tracks.size()) {
    return {};
  }
  const uint32_t id = model_.tracks[static_cast<size_t>(track_index)]->track_id;
  const auto it = std::ranges::find_if(model_.hdr, [&](const auto& h) { return h->track_id == id; });
  return it != model_.hdr.end() ? pack(**it) : std::vector<uint8_t>{};
}

std::vector<uint8_t> MatroskaReader::encryption(int track_index, uint64_t first, uint64_t count,
                                                jobs::Cancel& cancel) const {
  (void)first;
  (void)count;
  (void)cancel;
  if (track_index < 0 || static_cast<size_t>(track_index) >= model_.tracks.size()) {
    return {};
  }
  const uint32_t id = model_.tracks[static_cast<size_t>(track_index)]->track_id;
  const auto it = std::ranges::find_if(model_.encryption, [&](const auto& e) { return e->track_id == id; });
  return it != model_.encryption.end() ? pack(**it) : std::vector<uint8_t>{};
}

ovt_status MatroskaReader::expand(uint64_t box_offset) {
  if (!offsets_.contains(box_offset)) {
    return OVT_E_INVALID_ARG;
  }
  if (expanded_.contains(box_offset)) {
    return OVT_OK;
  }
  // The Cluster that starts at `box_offset`: a child of a Segment (Clusters are never nested elsewhere).
  for (auto& top : walk_.top_level) {
    for (auto& c : top->children) {
      if (is_cluster(*c) && c->file_span && c->file_span->offset() == box_offset) {
        expand_node(file_, *c);
        index(c->children);
        expanded_.insert(box_offset);
        ++revision_;
        return OVT_OK;
      }
    }
  }
  return OVT_OK;  // not a Cluster: nothing to read
}

std::unique_ptr<Reader> make_reader(const io::RandomAccessFile& file, ovt_status* why) {
  auto r = std::make_unique<MatroskaReader>(file);
  if (!r->open()) {
    if (why != nullptr) {
      *why = OVT_E_CORRUPT;
    }
    return nullptr;
  }
  return r;
}

}  // namespace ovt::container::ebml
