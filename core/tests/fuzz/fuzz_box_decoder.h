// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Shared body of the ISOBMFF hand box decoder fuzz targets (chapter 08 §8.3 and §8.9.4, chapter 14 §14.7; WI-1.205
// onwards, WI-1.238). It calls one registered decoder directly on a fuzzed payload, the way the walker does after
// reading version/flags, so the decoders are reached without a valid box tree around them (the whole-file walk is
// fuzz_isobmff_tree, WI-1.204). Two users:
//   - fuzz_isobmff_box_decoders.cpp: byte 0 selects the row of kCases (fuzz_box_cases.inc);
//   - gen/fuzz_box_<fourcc>.cpp, written by tools/gen_fuzz_targets.py: one row, no selector byte.
// Input after the selector: byte 0 is the FullBox version, bytes 1-3 the flags, byte 4 the context bits (bit 0
// quicktime, bit 1 movie/track timescales known, bits 2-3 the track handler: 0 none, 1 vide, 2 soun, 3 text; bit 4
// stsd version 1; bit 5 track_ID 1 with an encryption table, bit 6 the table already holds an IV size of 8 for it),
// the rest is the payload. Invariants, each an abort when violated: no exception escapes run_decoder(); every
// top-level field span lies inside the box; decoding the same input twice gives byte-identical FlatBuffers.

#ifndef OVT_FUZZ_BOX_DECODER_H
#define OVT_FUZZ_BOX_DECODER_H

#include <flatbuffers/flatbuffers.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "container/isobmff/box_registry.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"
#include "ovt_container_generated.h"

namespace ovt::fuzz::box {

namespace iso = ovt::container::isobmff;

struct Case {
  std::string_view fourcc;
  std::string_view parent;  // innermost ancestor ("" = top level)
  bool fullbox;
  std::string_view outer{};  // NOLINT(readability-redundant-member-init): keeps -Wmissing-field-initializers quiet;
                             // ancestor of `parent`, "" = none (sample entry children: stsd)
};

constexpr auto kCases = std::to_array<Case>({
#include "fuzz_box_cases.inc"
});

inline constexpr size_t kPrefix = 5;  // version, flags (3), context bits

inline void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

inline iso::FourCC cc_of(std::string_view s) {
  iso::FourCC cc{};
  std::memcpy(cc.data(), s.data(), cc.size());
  return cc;
}

// "uuid:8974dbce-7be7-4c51-84f9-7148f9882554" -> the 16 usertype bytes.
inline std::array<uint8_t, 16> uuid_of(std::string_view s) {
  std::array<uint8_t, 16> out{};
  size_t n = 0;
  int hi = -1;
  for (const char ch : s.substr(5)) {
    int v = -1;
    if (ch >= '0' && ch <= '9') {
      v = ch - '0';
    } else if (ch >= 'a' && ch <= 'f') {
      v = ch - 'a' + 10;
    }
    if (v < 0) {
      continue;
    }
    if (hi < 0) {
      hi = v;
    } else if (n < out.size()) {
      out.at(n++) = static_cast<uint8_t>((hi << 4) | v);
      hi = -1;
    }
  }
  return out;
}

inline std::vector<uint8_t> decode_once(const Case& c, uint8_t version, uint32_t flags, uint8_t ctx_bits,
                                        std::span<const uint8_t> payload) {
  iso::BoxContext ctx;
  if (!c.outer.empty()) {
    ctx.ancestors.push_back(cc_of(c.outer));
  }
  if (!c.parent.empty()) {
    ctx.ancestors.push_back(cc_of(c.parent));
  }
  ctx.quicktime = (ctx_bits & 1U) != 0;
  if ((ctx_bits & 2U) != 0) {
    ctx.movie_timescale = 600;
    ctx.track_timescale = 90000;
  }
  constexpr std::array<std::string_view, 4> kHandlers = {"", "vide", "soun", "text"};
  if (const std::string_view h = kHandlers.at((ctx_bits >> 2U) & 3U); !h.empty()) {
    ctx.handler_type = cc_of(h);
  }
  ctx.stsd_version = (ctx_bits & 16U) != 0 ? 1 : 0;
  if ((ctx_bits & 32U) != 0) {
    ctx.track_id = 1;
    ctx.enc_for_track = std::make_shared<std::map<uint32_t, iso::TrackEncryption>>();
    if ((ctx_bits & 64U) != 0) {
      (*ctx.enc_for_track)[1] = iso::TrackEncryption{8, true};
    }
  }
  const iso::RegistryEntry* e = c.fourcc.starts_with("uuid:") ? iso::lookup_uuid(uuid_of(c.fourcc))
                                                               : iso::lookup(c.fourcc, ctx);
  require(e != nullptr && e->decoder != nullptr);

  ovt::fb::BoxNodeT node;
  node.fourcc = c.fourcc.starts_with("uuid") ? "uuid" : std::string(c.fourcc);
  node.header_length = 8;
  const uint64_t extra = c.fullbox ? 4U : 0U;
  node.file_span = std::make_unique<ovt::fb::ByteSpan>(0, 8 + extra + payload.size());
  if (c.fullbox) {
    node.version = version;
    node.flags = static_cast<int32_t>(flags);
  }
  ovt::BitReader br(payload);
  iso::FieldBuilder fb(node, 0, br, 64U + 8U * extra);
  try {
    (void)iso::run_decoder(*e->decoder, ctx, br, fb);
  } catch (...) {
    std::abort();  // only ParseError is expected, and run_decoder turns it into CNT-1002
  }
  const uint64_t box_bits = 8U * node.file_span->length();
  for (const auto& f : node.fields) {
    require(f->span != nullptr && f->span->bit_offset() + f->span->bit_length() <= box_bits);
  }
  flatbuffers::FlatBufferBuilder b;
  b.Finish(ovt::fb::BoxNode::Pack(b, &node));
  return {b.GetBufferPointer(), b.GetBufferPointer() + b.GetSize()};
}

// One input of `c` in the layout above (no selector byte): size < kPrefix is ignored.
inline int run_case(const Case& c, const uint8_t* data, size_t size) {
  if (size < kPrefix) {
    return 0;
  }
  const uint32_t flags = (uint32_t{data[1]} << 16U) | (uint32_t{data[2]} << 8U) | data[3];
  const std::span<const uint8_t> payload(data + kPrefix, size - kPrefix);
  const auto a = decode_once(c, data[0], flags, data[4], payload);
  const auto b = decode_once(c, data[0], flags, data[4], payload);
  require(a == b);
  return 0;
}

}  // namespace ovt::fuzz::box

#endif  // OVT_FUZZ_BOX_DECODER_H
