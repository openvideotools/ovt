// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// #1605: the WI-0.094 verifier limits grow with the buffer. A long file's StreamIndex holds more tables than the
// FlatBuffers default of 1 000 000 (about 100 per 1080p HEVC picture: every unit keeps its parsed header), so it
// must verify; a small buffer that points at the same tables many times must still be rejected.

#include <flatbuffers/flatbuffers.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "ovt/cxx/model/validator.hpp"
#include "ovt/cxx/model/verifier_options.hpp"
#include "ovt_model_generated.h"

namespace {

namespace fb = ovt::fb;

// A StreamIndex of @p units units, each with a parsed header of one root and @p children child SyntaxNodes, all of
// them distinct tables (as the index builder writes them).
std::vector<std::uint8_t> index_with_headers(std::uint32_t units, std::uint32_t children) {
  flatbuffers::FlatBufferBuilder fbb(static_cast<std::size_t>(units) * children * 48U);
  const auto name = fbb.CreateSharedString("slice_segment_address");
  std::vector<flatbuffers::Offset<fb::Unit>> list;
  list.reserve(units);
  std::vector<flatbuffers::Offset<fb::SyntaxNode>> kids(children);
  for (std::uint32_t u = 0; u < units; ++u) {
    for (std::uint32_t c = 0; c < children; ++c) {
      fb::SyntaxNodeBuilder node(fbb);
      node.add_name(name);
      node.add_uvalue(c);
      kids[c] = node.Finish();
    }
    const auto kids_vec = fbb.CreateVector(kids);
    fb::SyntaxNodeBuilder root(fbb);
    root.add_name(name);
    root.add_children(kids_vec);
    const auto header = root.Finish();
    fb::UnitBuilder unit(fbb);
    unit.add_index(u);
    unit.add_header(header);
    list.push_back(unit.Finish());
  }
  const auto units_vec = fbb.CreateVector(list);
  fb::StreamIndexBuilder idx(fbb);
  idx.add_codec(fb::Codec::H265);
  idx.add_schema_version(1);
  idx.add_units(units_vec);
  fbb.Finish(idx.Finish());
  const auto bytes = fbb.GetBufferSpan();
  return {bytes.begin(), bytes.end()};
}

// A small StreamIndex whose units vector holds @p refs offsets to one Unit with @p children header children: few
// bytes, but every reference is verified again (refs × (children + 2) table visits).
std::vector<std::uint8_t> index_with_shared_unit(std::uint32_t refs, std::uint32_t children) {
  flatbuffers::FlatBufferBuilder fbb;
  const auto name = fbb.CreateString("x");
  std::vector<flatbuffers::Offset<fb::SyntaxNode>> kids;
  for (std::uint32_t c = 0; c < children; ++c) {
    fb::SyntaxNodeBuilder node(fbb);
    node.add_name(name);
    kids.push_back(node.Finish());
  }
  const auto kids_vec = fbb.CreateVector(kids);
  fb::SyntaxNodeBuilder root(fbb);
  root.add_name(name);
  root.add_children(kids_vec);
  const auto header = root.Finish();
  fb::UnitBuilder unit(fbb);
  unit.add_header(header);
  const auto shared = unit.Finish();
  const std::vector<flatbuffers::Offset<fb::Unit>> list(refs, shared);
  const auto units_vec = fbb.CreateVector(list);
  fb::StreamIndexBuilder idx(fbb);
  idx.add_codec(fb::Codec::H265);
  idx.add_schema_version(1);
  idx.add_units(units_vec);
  fbb.Finish(idx.Finish());
  const auto bytes = fbb.GetBufferSpan();
  return {bytes.begin(), bytes.end()};
}

bool default_verifier_accepts(const std::vector<std::uint8_t>& b) {
  flatbuffers::Verifier verifier(b.data(), b.size());
  return verifier.VerifyBuffer<fb::StreamIndex>(nullptr);
}

}  // namespace

TEST_CASE("verifier_options: depth 64, and max(10 000 000, size / 4) tables (#1605)", "[model][verifier][fast]") {
  CHECK(ovt::model::verifier_options(0).max_depth == 64);
  CHECK(ovt::model::verifier_options(0).max_tables == 10'000'000);
  CHECK(ovt::model::verifier_options(40'000'000).max_tables == 10'000'000);
  CHECK(ovt::model::verifier_options(400'000'000).max_tables == 100'000'000);
  CHECK(ovt::model::verifier_options(SIZE_MAX).max_tables == FLATBUFFERS_MAX_BUFFER_SIZE);
  CHECK_FALSE(ovt::model::verifies<fb::StreamIndex>(nullptr, 0));
}

TEST_CASE("#1605: a StreamIndex of more than a million tables verifies, and validates", "[model][verifier][fast]") {
  // 20 000 units × 61 tables: 1.22 million, the size of a 7-minute 1080p HEVC index.
  const std::vector<std::uint8_t> big = index_with_headers(20'000, 59);
  INFO("bytes " << big.size());
  CHECK_FALSE(default_verifier_accepts(big));  // the FlatBuffers default stops at 1 000 000 tables
  CHECK(ovt::model::verifies<fb::StreamIndex>(big.data(), big.size()));
  for (const auto& v : ovt::model::validate_stream_index(big)) {
    CHECK(v.rule != "V-001");
  }
}

TEST_CASE("#1605: a small StreamIndex that verifies its shared tables past the limit is rejected",
          "[model][verifier][fast]") {
  // 1 000 000 references × 12 tables = 12 million visits, from about 4 MB.
  const std::vector<std::uint8_t> hostile = index_with_shared_unit(1'000'000, 10);
  INFO("bytes " << hostile.size());
  REQUIRE(hostile.size() / 4 < 10'000'000);
  CHECK_FALSE(ovt::model::verifies<fb::StreamIndex>(hostile.data(), hostile.size()));
  // The same shape below the limit still verifies: the limit, not the sharing, rejects it.
  const std::vector<std::uint8_t> fine = index_with_shared_unit(100'000, 10);
  CHECK(ovt::model::verifies<fb::StreamIndex>(fine.data(), fine.size()));
}
