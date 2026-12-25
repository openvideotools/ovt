// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the whole ISOBMFF reader (chapter 14 §14.6 row fuzz_container_isobmff, WI-1.571c). The input is the
// file, read through an in-memory RandomAccessFile. Where fuzz_isobmff_tree drives the reader through the C API,
// this target drives ovt::container::isobmff::IsobmffReader itself: open, full tree expansion (every deferred `moof`
// until none is left), the validation driver, and every derived view of every track (TrackInfo, SampleTable whole and
// sliced, FragmentTimeline, EncryptionInfo whole and sliced, HdrMetadata, the EditList over the reader's own nodes)
// plus the HEIF item index. The serialised tree is built once per input, after validation. Its seed corpus is the
// OVT-generated `isobmff-broken` fixtures, shrunk by tools/mp4_shrink.py (§14.7.2).
//
// Invariants, each an abort when violated: no exception escapes; open fails only with OVT_E_CORRUPT; every buffer
// verifies; every box span lies inside the file; expand of a top-level offset returns OVT_OK and of a non-box offset
// OVT_E_INVALID_ARG; once every top-level box is expanded nothing is left deferred, and a second expand of any box
// is a no-op (same tree revision); a second validation run adds nothing; an unknown track yields empty views.
//
// Bounds (WI-1.571c notes): the reader's own limits do the main work. A fuzz build (OVT_ENABLE_FUZZ) lowers
// kMaxSamples to 1 M (§8.4.1 step 1), and the walk stops at kMaxBoxDepth and kMaxBoxNodes (§8.2.3). On top of
// those, this target expands at most kMaxExpansions top-level boxes and serves the views of at most kMaxTracks
// tracks, so that the run time measures the reader and not the allocator.

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include "container/isobmff/box_walk.h"
#include "container/isobmff/edit_list.h"
#include "container/isobmff/lazy.h"
#include "container/isobmff/sample_table.h"
#include "container/isobmff/validate.h"
#include "io/memory_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace {

namespace iso = ovt::container::isobmff;

constexpr size_t kMaxExpansions = 4096;  // top-level boxes expanded per input (each may be a deferred `moof`)
constexpr int kMaxTracks = 64;           // tracks whose views are served per input

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

template <typename T>
void require_verifies(const std::vector<uint8_t>& buf) {
  require(!buf.empty());
  flatbuffers::Verifier v(buf.data(), buf.size());
  require(v.VerifyBuffer<T>(nullptr));
}

using Nodes = flatbuffers::Vector<flatbuffers::Offset<ovt::fb::BoxNode>>;

// Every span inside the file, and the offsets of every box (parents first), bounded. Depth is bounded by kMaxBoxDepth.
// NOLINTNEXTLINE(misc-no-recursion)
void collect(const Nodes* nodes, uint64_t file_size, std::vector<uint64_t>& out) {
  if (nodes == nullptr) {
    return;
  }
  for (const auto* n : *nodes) {
    require(n->file_span() != nullptr);
    const uint64_t off = n->file_span()->offset();
    require(off <= file_size && n->file_span()->length() <= file_size - off);
    if (out.size() < kMaxExpansions) {
      out.push_back(off);
    }
    collect(n->children(), file_size, out);
  }
}

const ovt::fb::ContainerTree* tree_of(const std::vector<uint8_t>& buf) {
  require_verifies<ovt::fb::ContainerTree>(buf);
  return flatbuffers::GetRoot<ovt::fb::ContainerTree>(buf.data());
}

void track_views(const iso::IsobmffReader& reader, int track) {
  ovt::jobs::Cancel& never = ovt::jobs::Cancel::never();
  require_verifies<ovt::fb::TrackInfo>(reader.track_info(track));
  require_verifies<ovt::fb::SampleTable>(reader.sample_table(track, 0, 0));
  require_verifies<ovt::fb::SampleTable>(reader.sample_table(track, 3, 5));
  require_verifies<ovt::fb::FragmentTimeline>(reader.fragments(track, never));
  require_verifies<ovt::fb::EncryptionInfo>(reader.encryption(track, 0, 0, never));
  require_verifies<ovt::fb::EncryptionInfo>(reader.encryption(track, 3, 5, never));
  require_verifies<ovt::fb::HdrMetadata>(reader.hdr_metadata(track, never));
}

// The EditList view (§8.4.2) of every track, built over the reader's own expanded tree (no second walk); presenting the
// first, middle and one-past-last sample never throws.
void edit_lists(const ovt::io::MemoryFile& file, const iso::BoxNodes& top_level) {
  for (size_t t = 0; t < static_cast<size_t>(kMaxTracks) && iso::find_trak(top_level, t) != nullptr; ++t) {
    const auto table = iso::expand_sample_table(file, *iso::find_trak(top_level, t), ovt::jobs::Cancel::never());
    const iso::EditListBuild built = iso::build_edit_list(file, top_level, t, *table, ovt::jobs::Cancel::never());
    const flatbuffers::DetachedBuffer buf = iso::serialise(*built.list);
    flatbuffers::Verifier v(buf.data(), buf.size());
    require(v.VerifyBuffer<ovt::fb::EditList>(nullptr));
    int64_t pts = 0;
    for (const uint64_t i : {uint64_t{0}, table->count / 2, table->count}) {
      static_cast<void>(iso::sample_presentation_time(*built.list, *table, i, built.movie_timescale, &pts));
    }
  }
}

void run(const uint8_t* data, size_t size) {
  const ovt::io::MemoryFile file{std::span<const uint8_t>(data, size)};
  ovt_status why = OVT_OK;
  std::unique_ptr<ovt::container::Reader> base = iso::make_reader(file, &why);
  if (base == nullptr) {
    require(why == OVT_E_CORRUPT);
    return;
  }
  auto& reader = static_cast<iso::IsobmffReader&>(*base);

  // Full tree expansion: every top-level box (a deferred `moof` is one), then nothing is left deferred. The offsets
  // come from the reader's nodes; the serialised tree is built once, after validation, below.
  std::vector<uint64_t> top;
  for (const auto& n : reader.top_level()) {
    require(n->file_span != nullptr);
    top.push_back(n->file_span->offset());
  }
  for (size_t i = 0; i < top.size() && i < kMaxExpansions; ++i) {
    require(reader.expand(top[i]) == OVT_OK);
  }
  if (top.size() <= kMaxExpansions) {
    require(reader.unexpanded() == 0);
  }
  require(reader.expand(uint64_t{size} + 1) == OVT_E_INVALID_ARG);

  // The validation driver over the expanded tree is idempotent.
  reader.validate(iso::ValidationLevel::Standard);
  reader.validate(iso::ValidationLevel::Deep);
  require(reader.validate(iso::ValidationLevel::Deep) == 0);

  // The expanded, validated tree verifies and stays inside the file; expanding any of its boxes again changes nothing.
  const std::vector<uint8_t> validated = reader.tree();
  const auto* final_tree = tree_of(validated);
  std::vector<uint64_t> offsets;
  collect(final_tree->root(), size, offsets);
  const auto revision = reader.tree_revision();
  for (const uint64_t off : offsets) {
    require(reader.expand(off) == OVT_OK);
  }
  require(reader.tree_revision() == revision);
  const auto* tracks = final_tree->tracks();
  const int count = reader.track_count();
  require(count == (tracks == nullptr ? 0 : static_cast<int>(tracks->size())));

  for (int t = 0; t < count && t < kMaxTracks; ++t) {
    track_views(reader, t);
  }
  require(reader.track_info(count).empty());
  require(reader.sample_table(count, 0, 0).empty());
  require_verifies<ovt::fb::ContainerRoot>(reader.items());
  edit_lists(file, reader.top_level());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    run(data, size);
  } catch (...) {
    std::abort();
  }
  return 0;
}
