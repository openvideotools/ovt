// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tolerant comparison of canonical JSON against goldens (chapter 14 §14.4.0 step 3, WI-0.556).
//
// Semantics: the golden is the ORACLE and a lower bound of what OVT must report. Every field of the golden
// must exist in OVT's output and be equal; fields only OVT reports are ignored. Arrays must have the same
// length and are compared element by element. Numbers are compared as numbers, never as text: 1, 1.0 and 1e0 are
// equal, and two numbers of which at least one is a double are equal when they print the same with "%.6f" (the
// precision of the Python normalisers) or, with a tolerance entry, when they differ by at most the tolerance.
// SPEC-ASSUMPTION(#111): acceptance test 1 of WI-0.556 is read this way; see the issue.

#pragma once

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "test_support/fb_normalize.h"

namespace ovt::test {

struct CompareOptions {
  /// Absolute tolerance per path pattern. A pattern is a path without the leading "$." in which array indices
  /// are written "[]": "frames[].psnr_y" covers $.frames[0].psnr_y, $.frames[1].psnr_y, ... No entry means 0.
  /// A tolerance applies only when at least one of the two numbers is a double. Two integers are always compared
  /// exactly, so a tolerance entry for an integer field has no effect. Without a tolerance, doubles are equal when they
  /// print the same with "%.6f", which also makes values below 5e-7 equal to each other (1e-7 == 4e-7): a family with
  /// tiny values (MSE near 0) needs a scaled field, not this comparer.
  std::map<std::string, double> tolerances;
  /// Used for numbers without a tolerances entry. 0 = equal at "%.6f" precision.
  double default_tolerance = 0.0;
};

struct Difference {
  std::string path;     ///< "$.frames[3].psnr_y"
  std::string message;  ///< what differs, golden value first
};

/// Differences of @p actual against @p golden, in document order (empty = pass). Missing fields are reported
/// with the path of the field.
std::vector<Difference> compare_canonical(const nlohmann::json& golden, const nlohmann::json& actual,
                                          const CompareOptions& options = {});

/// Reads a tolerance map: a JSON object {"<pattern>": <tolerance>, ...}; the key "default" sets default_tolerance.
/// Throws std::invalid_argument on a malformed file.
CompareOptions load_compare_options(const std::filesystem::path& file);

/// Checks the top-level shape of a canonical document of @p family (§14.4.0: box-tree is an array of
/// {path,offset,size,fields}, block-grid has w4/h4/fields, ...). Returns the problem, or std::nullopt when the shape
/// is right. Run on both the golden and the OVT output so a malformed golden cannot pass silently.
/// For a box-tree golden (@p side == kGolden) only path and size are required: MP4Box -diso and mp4ff-info print
/// no offsets and the MediaInfo trace no fields (WI-1.571). OVT's own output (kActual) keeps the full row shape.
enum class ShapeSide { kActual, kGolden };
std::optional<std::string> check_family_shape(Family family, const nlohmann::json& document,
                                              ShapeSide side = ShapeSide::kActual);

/// The text of a golden file; a ".gz" golden is decompressed. False when the file is missing, empty or unreadable.
bool read_golden_text(const std::filesystem::path& path, std::string& out);

/// Unified diff (3 lines of context) of two texts, "" when they are equal.
std::string unified_diff(std::string_view expected, std::string_view actual, std::string_view expected_label = "golden",
                         std::string_view actual_label = "actual");

struct JsonGoldenResult {
  bool ok = false;
  bool updated = false;  ///< update mode: the golden file was rewritten
  std::string message;   ///< empty on a plain match; otherwise differences and a unified diff
};

/// Compares the canonical JSON @p actual with the golden file @p golden. The golden file stores the
/// normalize_json() text of the canonical JSON. In update mode (OVT_UPDATE_GOLDEN=1) the file is rewritten with that
/// text and the result is ok. Does not touch Catch2.
JsonGoldenResult compare_json_golden(const std::filesystem::path& golden, const nlohmann::json& actual,
                                     const CompareOptions& options = {});

/// compare_json_golden() as a Catch2 check; records a failed check with the message. Returns ok.
bool compare_json_or_update(const std::filesystem::path& golden, const nlohmann::json& actual,
                            const CompareOptions& options = {});

}  // namespace ovt::test
