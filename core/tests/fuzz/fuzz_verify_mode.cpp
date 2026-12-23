// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the verify-mode comparator (chapter 7 §7.6.4, WI-4.106; chapter 14 §14.7.1): the two
// FrameAnalysis buffers it walks come from plugins and cache files. The input is a 2-byte little-endian length
// `n` followed by the primary buffer (n bytes) and the oracle buffer (the rest); a zero-length side reuses the
// other. Planes are synthetic: every blob id resolves to a small deterministic 8-bit plane of the PlaneRef's
// declared size (capped), so the sample comparator, the heat map and the D.3.19 hashes run too. Invariants, each an
// abort when violated: the only exception is std::invalid_argument (a buffer the verifier rejects); the result is
// deterministic; the report builder accepts every result and its buffer verifies.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "analysis/verify_mode.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt_model_generated.h"

namespace {

void require(bool ok) {
  if (!ok) {
    std::abort();
  }
}

constexpr std::uint32_t kMaxDim = 64;

// A deterministic plane store: the PlaneRef geometry decides the size (capped to kMaxDim per side).
struct Planes {
  std::vector<std::vector<std::uint8_t>> memory;
  std::vector<ovt::model::PlaneView> views;
  std::vector<std::string> ids;

  void add(const ovt::fb::PlaneRef* ref, std::uint8_t salt) {
    if (ref == nullptr) {
      return;
    }
    const flatbuffers::String* blob_id = ref->blob_id();
    if (blob_id == nullptr) {
      return;
    }
    const std::uint32_t w = ref->width() == 0 ? 1 : std::min(ref->width(), kMaxDim);
    const std::uint32_t h = ref->height() == 0 ? 1 : std::min(ref->height(), kMaxDim);
    const bool wide = ref->bit_depth() > 8;
    const std::uint32_t stride = w * (wide ? 2U : 1U) + 5;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(stride) * h);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<std::uint8_t>((i * 31U + salt) & 0xFFU);
    }
    ovt::model::PlaneView v;
    v.width = w;
    v.height = h;
    v.stride_bytes = stride;
    v.bit_depth = wide ? 10 : 8;
    v.sample_bytes = wide ? 2 : 1;
    v.format = wide ? ovt::model::SampleFormat::U16LE : ovt::model::SampleFormat::U8;
    memory.push_back(std::move(bytes));
    v.data = memory.back().data();
    views.push_back(v);
    ids.emplace_back(blob_id->string_view());
  }

  [[nodiscard]] ovt::analysis::verify::PlaneLookup lookup() const {
    return [this](std::string_view id) -> std::optional<ovt::model::PlaneView> {
      for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == id) {
          return views[i];
        }
      }
      return std::nullopt;
    };
  }
};

// The PlaneRefs of a buffer that passes the verifier; empty otherwise (the comparator rejects it itself).
void collect_planes(std::span<const std::uint8_t> buf, std::uint8_t salt, Planes& out) {
  flatbuffers::Verifier verifier(buf.data(), buf.size());
  if (buf.empty() || !ovt::fb::VerifyFrameAnalysisBuffer(verifier)) {
    return;
  }
  const auto* fa = ovt::fb::GetFrameAnalysis(buf.data());
  if (fa->planes() == nullptr) {
    return;
  }
  for (const ovt::fb::PlaneRef* ref : *fa->planes()) {
    out.add(ref, salt);
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  namespace verify = ovt::analysis::verify;
  if (size < 2) {
    return 0;
  }
  const std::span<const std::uint8_t> input(data, size);
  const std::size_t n =
      std::min<std::size_t>(static_cast<std::size_t>(input[0]) | (static_cast<std::size_t>(input[1]) << 8U), size - 2);
  // Each side in its own vector: a FlatBuffer is read in place and must start 8-byte aligned (as a plugin's
  // ovt_Buffer and a cache record do); the comparator rejects a misaligned span.
  const std::span<const std::uint8_t> side_a = input.subspan(2, n);
  const std::span<const std::uint8_t> side_b = input.subspan(2 + n);
  std::vector<std::uint8_t> primary_bytes(side_a.begin(), side_a.end());
  std::vector<std::uint8_t> oracle_bytes(side_b.begin(), side_b.end());
  if (primary_bytes.empty()) {
    primary_bytes = oracle_bytes;
  }
  if (oracle_bytes.empty()) {
    oracle_bytes = primary_bytes;
  }
  const std::span<const std::uint8_t> primary(primary_bytes);
  const std::span<const std::uint8_t> oracle(oracle_bytes);
  Planes pa;
  Planes pb;
  collect_planes(primary, 1, pa);
  collect_planes(oracle, 2, pb);
  const verify::FrameInput a{primary, pa.lookup(), "a"};
  const verify::FrameInput b{oracle, pb.lookup(), "b"};
  verify::Options options;
  options.tolerance = input[0] & 3U;
  options.max_positions = 16;
  verify::FrameResult first;
  try {
    first = verify::compare_frame(a, b, options);
  } catch (const std::invalid_argument&) {
    return 0;
  }
  const verify::FrameResult again = verify::compare_frame(a, b, options);
  require(again.ok == first.ok);
  require(again.diagnostics.size() == first.diagnostics.size());
  require(again.mismatch_map == first.mismatch_map);
  require(first.positions.size() <= options.max_positions);
  require(first.ok == first.diagnostics.empty());

  ovt::syntax::h265::DecodedPictureHash sei;
  sei.hash_type = input[1] % 4;  // 3 = reserved
  sei.num_components = 1 + (input[1] >> 2U) % 3;
  verify::check_picture_hash(a, sei, first);  // the synthetic hash never matches: Fail or Skipped
  require(first.hash != verify::CheckStatus::Pass);

  verify::ReportBuilder rb("against", "a", "b", options.tolerance);
  rb.add_frame(first, first.mismatch_map.empty() ? "" : "map");
  const std::vector<std::uint8_t> report = rb.finish();
  flatbuffers::Verifier verifier(report.data(), report.size());
  require(verifier.VerifyBuffer<ovt::fb::VerifyReport>(nullptr));
  require(rb.finish() == report);
  return 0;
}
