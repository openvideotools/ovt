// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The FlatBuffers verifier limits of chapter 06 WI-0.094 for OVT's model buffers (StreamIndex, FrameAnalysis, cache
// records), shared by core, app/ and cli/. Header-only C++ (D22: semi-public, no ABI promise).
//
// FlatBuffers' default Verifier stops at 1 000 000 tables. A StreamIndex keeps the parsed header of every unit as a
// SyntaxNode tree, about 100 tables per 1080p HEVC picture, so a 10-minute 1080p file has about 1.8 million (#1605).
// The limit therefore grows with the buffer: a table takes at least 4 bytes, so a valid buffer never holds more than
// size / 4 of them, while a hostile buffer that points at the same tables again and again is still cut off after work
// in proportion to its size.
//
// Two cautions for callers:
// - Pass the real byte count of the buffer being verified, never a size that the buffer or its sender declares: the
//   bound is only as safe as the size it is computed from.
// - Never raise max_tables to unlimited (or to FLATBUFFERS_MAX_BUFFER_SIZE regardless of size) to make a buffer pass:
//   the table limit is what keeps a buffer of shared, repeated references from costing unbounded work.

#ifndef OVT_CXX_MODEL_VERIFIER_OPTIONS_HPP
#define OVT_CXX_MODEL_VERIFIER_OPTIONS_HPP

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ovt::model {

/// Nesting depth of the model schemas, with room to spare (WI-0.094).
inline constexpr flatbuffers::uoffset_t kVerifierMaxDepth = 64;
/// The table limit of a small buffer (WI-0.094: a 4K HEVC block tree exceeds the FlatBuffers default).
inline constexpr flatbuffers::uoffset_t kVerifierMinTables = 10'000'000;

// SPEC-ASSUMPTION(#1605): chapter 06 WI-0.094 gives a fixed max_tables of 10 000 000; the limit grows with the size
// above that, because a 1-hour 1080p HEVC StreamIndex holds about 10 million tables.
/// The limits for a buffer of @p size bytes: depth kVerifierMaxDepth, tables max(kVerifierMinTables, size / 4).
[[nodiscard]] inline flatbuffers::Verifier::Options verifier_options(std::size_t size) noexcept {
  flatbuffers::Verifier::Options opts;
  opts.max_depth = kVerifierMaxDepth;
  const std::uint64_t by_size = static_cast<std::uint64_t>(size) / 4U;
  opts.max_tables = static_cast<flatbuffers::uoffset_t>(
      std::min<std::uint64_t>(std::max<std::uint64_t>(kVerifierMinTables, by_size), FLATBUFFERS_MAX_BUFFER_SIZE));
  return opts;
}

/// True when @p size bytes at @p data verify as a T root (no file identifier check when @p identifier is null).
template <class T>
[[nodiscard]] bool verifies(const std::uint8_t* data, std::size_t size, const char* identifier = nullptr) {
  if (data == nullptr || size == 0) {
    return false;
  }
  flatbuffers::Verifier verifier(data, size, verifier_options(size));
  return verifier.VerifyBuffer<T>(identifier);
}

}  // namespace ovt::model

#endif  // OVT_CXX_MODEL_VERIFIER_OPTIONS_HPP
