// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt::test::analysis_frame(...) of chapter 14 §14.6.1: the FrameAnalysis of one decode index, from an analysis
// Session or an ovt_Analysis handle, validated against every §6.9 rule; the test fails on any Error-severity
// violation. Every test that produces a FrameAnalysis and expects a valid one goes through it, so the validator
// (V-032 included) runs on what the Session delivers. Header-only; a test binary includes it from this directory.

#ifndef OVT_TESTS_ANALYSIS_ANALYSIS_FRAME_HPP
#define OVT_TESTS_ANALYSIS_ANALYSIS_FRAME_HPP

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ovt/analysis.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace ovt::test {

/// Fails the test on an Error-severity §6.9 violation of @p buffer; the hash of V-023 is not checked here.
/// @p codec replaces the codec the validator infers from the block tree (a synthetic record may have no
/// codec-specific blocks; the Session knows the codec from its index).
inline void require_valid_frame_analysis(std::span<const uint8_t> buffer,
                                         std::optional<ovt::fb::Codec> codec = std::nullopt) {
  const auto violations = ovt::model::validate_frame_analysis(buffer, codec);
  std::string errors;
  for (const auto& v : violations) {
    if (v.severity == ovt::fb::Severity::Error || v.severity == ovt::fb::Severity::Fatal) {
      errors += v.rule + " " + v.path + ": " + v.message + "\n";
    }
  }
  INFO("validator: " << errors);
  REQUIRE(errors.empty());
}

/// The FrameAnalysis of decode index @p decode_index from @p session (an ovt::analysis::Session, or anything with
/// its frame() signature), required to succeed and to validate. @p codec: see require_valid_frame_analysis().
template <class Session>
std::vector<uint8_t> analysis_frame(Session& session, int decode_index, uint32_t plane_stage_mask = 0,
                                    const ovt::jobs::Cancel* cancel = nullptr,
                                    std::optional<ovt::fb::Codec> codec = std::nullopt) {
  std::vector<uint8_t> out;
  REQUIRE(session.frame(decode_index, plane_stage_mask, cancel, out) == OVT_OK);
  require_valid_frame_analysis(out, codec);
  return out;
}

/// The same through the C API (chapter 12 §12.3): the caller-owned buffer is taken over and freed.
inline std::vector<uint8_t> analysis_frame(ovt_Analysis* analysis, int decode_index, uint32_t plane_stage_mask = 0,
                                           ovt_Job* job = nullptr) {
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_analysis_frame(analysis, decode_index, plane_stage_mask, job, &buf) == OVT_OK);
  // Test binaries link the module objects without ovt_buffer_free(): a caller-owned buffer is a new[] array.
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  std::vector<uint8_t> out(buf.data, buf.data + buf.size);
  require_valid_frame_analysis(out);
  return out;
}

}  // namespace ovt::test

#endif  // OVT_TESTS_ANALYSIS_ANALYSIS_FRAME_HPP
