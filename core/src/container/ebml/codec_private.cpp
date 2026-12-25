// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See codec_private.hpp. Chapter 08 §8.6.7 (CodecPrivate reuse), §8.3 group C (BoxContext.ancestors).
#include "container/ebml/codec_private.hpp"

#include <array>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "container/isobmff/box_context.h"
#include "container/isobmff/box_walk.h"
#include "io/memory_file.hpp"

namespace ovt::container::ebml {

namespace {

constexpr uint64_t kBoxHeaderBytes = 8;

void put_u32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v >> 24U));
  out.push_back(static_cast<uint8_t>(v >> 16U));
  out.push_back(static_cast<uint8_t>(v >> 8U));
  out.push_back(static_cast<uint8_t>(v));
}

// Moves the spans of `node` and its children (only the byte spans: field and diagnostic spans are relative).
void shift(fb::BoxNodeT& node, uint64_t delta) {  // NOLINT(misc-no-recursion): bounded by the box walk's depth limit
  if (node.file_span) {
    node.file_span = std::make_unique<fb::ByteSpan>(node.file_span->offset() + delta, node.file_span->length());
  }
  if (node.payload_span) {
    node.payload_span =
        std::make_unique<fb::ByteSpan>(node.payload_span->offset() + delta, node.payload_span->length());
  }
  for (auto& c : node.children) {
    shift(*c, delta);
  }
}

}  // namespace

std::unique_ptr<fb::BoxNodeT> decode_codec_private(std::string_view fourcc, std::span<const uint8_t> record,
                                                   uint64_t record_begin) {
  if (fourcc.size() != 4 || record.empty() || record_begin < kBoxHeaderBytes) {
    return nullptr;
  }
  // The record behind a synthetic box header, in memory: the box walk then runs the registered decoder unchanged.
  std::vector<uint8_t> bytes;
  bytes.reserve(kBoxHeaderBytes + record.size());
  put_u32(bytes, static_cast<uint32_t>(kBoxHeaderBytes + record.size()));
  bytes.insert(bytes.end(), fourcc.begin(), fourcc.end());
  bytes.insert(bytes.end(), record.begin(), record.end());
  if (bytes.size() > std::numeric_limits<uint32_t>::max()) {
    return nullptr;
  }
  const io::MemoryFile file(bytes);

  // BoxContext ancestors are four-character codes: "mkv " and "CPrv" stand for the spec's ["mkv","CodecPrivate"].
  isobmff::BoxContext ctx;
  ctx.ancestors = {isobmff::FourCC{'m', 'k', 'v', ' '}, isobmff::FourCC{'C', 'P', 'r', 'v'}};
  ctx.file_size = bytes.size();
  isobmff::WalkState st;
  st.file = &file;
  isobmff::DiagList parent_diags;
  isobmff::BoxNodes nodes = isobmff::walk_children(st, 0, 0, bytes.size(), 0, ctx, parent_diags);
  if (nodes.size() != 1) {
    return nullptr;
  }
  std::unique_ptr<fb::BoxNodeT> node = std::move(nodes.front());
  // Findings about the level itself (walk_children's `parent_diags`, e.g. a bound hit) belong to the synthetic box
  // here: their spans are relative to the box start (parent_offset 0), like the node's own diagnostics.
  for (auto& d : parent_diags) {
    node->diagnostics.push_back(std::move(d));
  }
  shift(*node, record_begin - kBoxHeaderBytes);
  return node;
}

}  // namespace ovt::container::ebml
