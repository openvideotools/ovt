// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The EBML reader core (chapter 08 §8.6.7, WI-4.201): variable-size integers (RFC 8794 §4), the element walk into
// BoxNodes with exact byte spans, schema-typed value decoding (RFC 8794 §7), unknown-size elements (RFC 8794 §6.2)
// and lazy Clusters. The Matroska model (tracks, sample tables, HDR) is WI-4.202; this layer knows only the schema of
// ebml_schema.h.
//
// Node conventions: BoxNode.fourcc is the element id as hex with the length marker ("0x1A45DFA3"), `description` the
// schema name ("EBML"; "Unknown" for an id the schema does not define), `file_span` the whole element (header and
// payload) and `header_length` the id plus size bytes. A leaf element carries one Field named like the element whose
// span (bits, relative to file_span.offset) is the value bytes; Void, CRC-32 and binary elements that are not small
// carry `payload_span` instead (hex display). A Cluster node has no children until expand_node() is called; every
// other master is walked eagerly.
//
// SPEC-ASSUMPTION(#1213): the representation of float and date fields, the rule for sizes that do not fit the element
// type, the walk bounds and the absence of a "mandatory element missing" check are the answers proposed in that issue.

#ifndef OVT_CONTAINER_EBML_EBML_WALK_HPP
#define OVT_CONTAINER_EBML_EBML_WALK_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt_container_generated.h"

namespace ovt::container::ebml {

inline constexpr unsigned kMaxIdLength = 4;            // EBMLMaxIDLength default (RFC 8794 §17.2)
inline constexpr unsigned kMaxSizeLength = 8;          // EBMLMaxSizeLength default (RFC 8794 §17.3)
inline constexpr unsigned kMaxDepth = 32;              // nesting deeper than this stays opaque
inline constexpr uint64_t kMaxNodes = 1'000'000;       // BoxNodes created by one walk or expand
inline constexpr size_t kMaxFieldBytes = 64;           // bytes of a binary value copied into a Field
inline constexpr size_t kMaxStringBytes = 4096;        // bytes of a string value kept in a Field
inline constexpr uint64_t kMaxCrcBytes = 16ULL << 20;  // CRC-32 is verified for masters up to this payload size
inline constexpr uint32_t kIdEbml = 0x1A45DFA3;
inline constexpr uint32_t kIdSegment = 0x18538067;
inline constexpr uint32_t kIdCluster = 0x1F43B675;
inline constexpr uint32_t kIdCrc32 = 0xBF;
inline constexpr uint32_t kIdVoid = 0xEC;

enum class VintStatus : uint8_t {
  Ok,
  Invalid,    // the length marker is beyond `max_length` bytes (or the first byte is 0)
  Truncated,  // the marker announces more bytes than `bytes` holds
};

// One variable-size integer (RFC 8794 §4).
struct Vint {
  VintStatus status = VintStatus::Invalid;
  unsigned length = 0;       // bytes used, 1..max_length (set for Ok and Truncated)
  uint64_t value = 0;        // the value bits without the length marker
  uint64_t with_marker = 0;  // the integer as written, marker included (what an element id is)
  bool all_ones = false;     // every value bit set: the reserved id, or the unknown size
};

// Reads a vint at the start of `bytes`, at most `max_length` (1..8) bytes long. Never reads past `bytes`.
[[nodiscard]] Vint read_vint(std::span<const uint8_t> bytes, unsigned max_length = kMaxSizeLength) noexcept;

// An element id (marker kept) is 1..4 bytes and not all ones (RFC 8794 §5).
[[nodiscard]] inline Vint read_element_id(std::span<const uint8_t> bytes) noexcept {
  Vint v = read_vint(bytes, kMaxIdLength);
  if (v.status == VintStatus::Ok && v.all_ones) {
    v.status = VintStatus::Invalid;
  }
  return v;
}

// An element data size (RFC 8794 §6.2): all ones = unknown size (`all_ones`).
[[nodiscard]] inline Vint read_element_size(std::span<const uint8_t> bytes) noexcept {
  return read_vint(bytes, kMaxSizeLength);
}

// "0x1A45DFA3": the fourcc of a node.
[[nodiscard]] std::string id_string(uint32_t id);

using BoxNodes = std::vector<std::unique_ptr<fb::BoxNodeT>>;
using DiagList = std::vector<std::unique_ptr<fb::DiagnosticT>>;

struct WalkResult {
  BoxNodes top_level;      // file order: the EBML header(s) and the Segment(s)
  DiagList diagnostics;    // tree-level findings (the top level); spans are file-relative bits
  bool bound_hit = false;  // a depth or node bound stopped part of the walk (no registry code, see the assumption)
};

// Walks the file from offset 0 to its end. Never throws except for an I/O failure of the file (io::IoError).
[[nodiscard]] WalkResult walk(const io::RandomAccessFile& file);

// True for a Cluster node whose children have not been read yet, or that has none.
[[nodiscard]] bool is_cluster(const fb::BoxNodeT& node) noexcept;

// Reads the children of a Cluster node (replacing any it has), verifies its CRC-32 and appends the findings to the
// node's diagnostics. A no-op for any other node. Idempotent. Never throws except for io::IoError.
void expand_node(const io::RandomAccessFile& file, fb::BoxNodeT& node);

// Finds the node whose file_span starts at `offset` (depth-first); nullptr when there is none.
[[nodiscard]] fb::BoxNodeT* find_node(BoxNodes& nodes, uint64_t offset) noexcept;

}  // namespace ovt::container::ebml

#endif  // OVT_CONTAINER_EBML_EBML_WALK_HPP
