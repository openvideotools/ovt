// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the EBML reader core (chapter 8 §8.6.7 and §8.9.4, WI-4.201). The whole input is the file.
// Invariants, each an abort when violated: no exception escapes; read_vint never reads past its span and agrees with
// its own length; the walk is deterministic; every node lies inside its parent and inside the file, siblings are in
// file order and do not overlap, children start after the header of their parent; header_length fits the span;
// field spans and payload spans lie inside the node; every Cluster expands (twice, with the same result) and its
// children obey the same rules; the tree serialises to a verifiable ContainerTree FlatBuffer; the Matroska model
// (WI-4.202) is deterministic, its model-level diagnostics are CNT-EBML-*, and every SampleTable has equal-length
// vectors with every frame inside the file.

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <vector>

#include "container/ebml/ebml_walk.hpp"
#include "container/ebml/matroska_model.hpp"
#include "container/ebml/matroska_reader.hpp"
#include "io/memory_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt_container_generated.h"

namespace {

namespace ebml = ovt::container::ebml;

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

// Number of nodes; checks the structural rules on the way.
uint64_t check_nodes(const ebml::BoxNodes& nodes, uint64_t begin, uint64_t end) {
  uint64_t count = 0;
  uint64_t cursor = begin;
  for (const auto& n : nodes) {
    ++count;
    require(n->file_span != nullptr);
    const uint64_t off = n->file_span->offset();
    const uint64_t len = n->file_span->length();
    require(off >= cursor && off <= end && len <= end - off);
    require(n->header_length >= 2 && n->header_length <= len);
    require(n->fourcc.size() >= 4 && n->fourcc.starts_with("0x"));
    require(!n->description.empty());
    for (const auto& f : n->fields) {
      require(f->span != nullptr);
      require(f->span->bit_offset() % 8 == 0 && f->span->bit_length() % 8 == 0);
      require(f->span->bit_offset() / 8 + f->span->bit_length() / 8 <= len);
    }
    if (n->payload_span) {
      require(n->payload_span->offset() >= off + n->header_length);
      require(n->payload_span->length() <= len - n->header_length);
      require(n->payload_span->offset() + n->payload_span->length() <= off + len);
    }
    require(n->fields.empty() || n->children.empty());
    for (const auto& d : n->diagnostics) {
      require(d->code.starts_with("CNT-EBML-") && d->span != nullptr);
    }
    count += check_nodes(n->children, off + n->header_length, off + len);
    cursor = off + len;
  }
  return count;
}

uint64_t expand_all(const ovt::io::RandomAccessFile& file, ebml::BoxNodes& nodes) {
  uint64_t clusters = 0;
  for (auto& n : nodes) {
    if (ebml::is_cluster(*n)) {
      ++clusters;
      ebml::expand_node(file, *n);
      const size_t children = n->children.size();
      const size_t diags = n->diagnostics.size();
      ebml::expand_node(file, *n);  // idempotent
      require(n->children.size() == children && n->diagnostics.size() == diags);
    }
    clusters += expand_all(file, n->children);
  }
  return clusters;
}

// The Matroska model and the SampleTable of the first tracks, twice.
void check_model(const ovt::io::RandomAccessFile& file, const ebml::WalkResult& walk) {
  const ovt::jobs::Cancel cancel;
  const ebml::MatroskaModel model = ebml::build_matroska_model(file, walk, cancel);
  require(ebml::build_matroska_model(file, walk, cancel).diagnostics.size() == model.diagnostics.size());
  for (const auto& d : model.diagnostics) {
    require(d->code.starts_with("CNT-EBML-") && d->span != nullptr);
  }
  size_t tables = 0;
  for (const auto& track : model.tracks) {
    if (++tables > 4) {
      break;
    }
    const auto t = ebml::build_sample_table(file, walk, track->track_id, cancel);
    const size_t n = t->count;
    require(t->dts.size() == n && t->cts_offset.size() == n && t->duration.size() == n && t->offset.size() == n &&
            t->size.size() == n && t->is_sync.size() == n);
    for (size_t i = 0; i < n; ++i) {
      require(t->offset[i] <= file.size() && t->size[i] <= file.size() - t->offset[i]);
    }
  }
}

// Attaches the decoded CodecPrivate records and checks that each one lies inside the payload of its element.
void check_attach(const ovt::io::RandomAccessFile& file, ebml::WalkResult& walk) {
  const ovt::jobs::Cancel cancel;
  ebml::MatroskaModel model = ebml::build_matroska_model(file, walk, cancel);
  ebml::attach_codec_private(walk, model);
  const auto inside = [&](const auto& self, const ovt::fb::BoxNodeT& n) -> void {  // NOLINT(misc-no-recursion)
    for (const auto& c : n.children) {
      if (n.description == "CodecPrivate" || n.description == "BlockAddIDExtraData") {
        require(n.file_span != nullptr && c->file_span != nullptr);
        require(c->file_span->offset() >= n.file_span->offset() + n.header_length);
        require(c->file_span->offset() + c->file_span->length() <= n.file_span->offset() + n.file_span->length());
      }
      self(self, *c);
    }
  };
  for (const auto& n : walk.top_level) {
    inside(inside, *n);
  }
}

// read_sample (WI-4.215b): the first and the last samples of a track come back as the table says, inside the file,
// with the header-stripping prefix in front; an index past the table is refused. Sizes and offsets are the file's.
void check_read_sample(const ovt::container::Reader& reader, int track, const std::vector<uint8_t>& table_bytes) {
  const auto* t = flatbuffers::GetRoot<ovt::fb::SampleTable>(table_bytes.data());
  const uint64_t n = t->count();
  std::vector<uint8_t> bytes;
  require(!reader.read_sample(track, n, bytes).has_value());
  require(!reader.read_sample(-1, 0, bytes).has_value());
  for (const uint64_t i : {uint64_t{0}, n == 0 ? uint64_t{0} : n - 1}) {
    if (i >= n) {
      continue;
    }
    const auto r = reader.read_sample(track, i, bytes);
    if (!r.has_value()) {
      continue;  // a compression other than header stripping
    }
    const uint64_t stored = t->size()->Get(static_cast<flatbuffers::uoffset_t>(i));
    require(r->prefix_length <= bytes.size() && bytes.size() - r->prefix_length <= stored);
    require(r->truncated == (bytes.size() - r->prefix_length < stored));
    require(r->file_offset == t->offset()->Get(static_cast<flatbuffers::uoffset_t>(i)));
    require(r->contiguous);
  }
  const auto seek = reader.seek_sample(track, n == 0 ? 0 : n - 1);
  require(n == 0 ? !seek.has_value() : (!seek.has_value() || *seek < n));
}

// The reader (WI-4.202e): the tree, every track's views and the expansion of every Cluster, twice (determinism).
void check_reader(const ovt::io::RandomAccessFile& file) {
  ovt_status why = OVT_OK;
  const auto reader = ebml::make_reader(file, &why);
  if (!reader) {
    require(why == OVT_E_CORRUPT);
    return;
  }
  ovt::jobs::Cancel cancel;
  const std::vector<uint8_t> first = reader->tree();
  require(first == reader->tree());
  const auto* tree = flatbuffers::GetRoot<ovt::fb::ContainerTree>(first.data());
  require(static_cast<int>(tree->tracks() != nullptr ? tree->tracks()->size() : 0) == reader->track_count());
  for (int i = 0; i < reader->track_count() && i < 4; ++i) {
    require(!reader->track_info(i).empty());
    const std::vector<uint8_t> st = reader->sample_table(i, 0, 0);
    require(!st.empty() && st == reader->sample_table(i, 0, 0));
    (void)reader->hdr_metadata(i, cancel);
    (void)reader->encryption(i, 0, 0, cancel);
    check_read_sample(*reader, i, st);
  }
  size_t expanded = 0;
  for (const auto* top : *tree->root()) {
    if (top->children() == nullptr) {
      continue;
    }
    for (const auto* c : *top->children()) {
      if (c->description() != nullptr && c->description()->str() == "Cluster" && ++expanded <= 64) {
        require(reader->expand(c->file_span()->offset()) == OVT_OK);
      }
    }
  }
  require(reader->expand(file.size() + 1) == OVT_E_INVALID_ARG);
  require(!reader->tree().empty());
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    // read_vint on every prefix of the head of the input (the sanitizers check the bounds).
    for (size_t n = 0; n <= 10 && n <= size; ++n) {
      const auto v = ebml::read_vint(std::span<const uint8_t>(data, n));
      require(v.status != ebml::VintStatus::Ok || (v.length >= 1 && v.length <= n && v.value <= v.with_marker));
      const auto id = ebml::read_element_id(std::span<const uint8_t>(data, n));
      require(id.status != ebml::VintStatus::Ok || id.length <= 4);
    }

    const ovt::io::MemoryFile file(std::span<const uint8_t>(data, size));
    auto a = ebml::walk(file);
    auto b = ebml::walk(file);
    const uint64_t eager = check_nodes(a.top_level, 0, size);
    require(eager == check_nodes(b.top_level, 0, size));
    require(a.diagnostics.size() == b.diagnostics.size() && a.bound_hit == b.bound_hit);
    for (const auto& d : a.diagnostics) {
      require(d->code.starts_with("CNT-EBML-"));
    }

    check_reader(file);
    check_model(file, a);  // before the Clusters are expanded: the model reads them itself, lazily

    const uint64_t clusters_a = expand_all(file, a.top_level);
    const uint64_t clusters_b = expand_all(file, b.top_level);
    require(clusters_a == clusters_b);
    const uint64_t total = check_nodes(a.top_level, 0, size);
    require(total == check_nodes(b.top_level, 0, size) && total >= eager);

    ovt::fb::ContainerTreeT tree;
    tree.format = "ebml";
    for (const auto& n : a.top_level) {
      tree.root.push_back(std::make_unique<ovt::fb::BoxNodeT>(*n));
    }
    flatbuffers::FlatBufferBuilder fbb;
    fbb.Finish(ovt::fb::ContainerTree::Pack(fbb, &tree));
    flatbuffers::Verifier verifier(fbb.GetBufferPointer(), fbb.GetSize());
    require(verifier.VerifyBuffer<ovt::fb::ContainerTree>(nullptr));

    check_attach(file, a);  // last: it adds ISOBMFF-style nodes the EBML checks above do not expect
  } catch (...) {
    std::abort();
  }
  return 0;
}
