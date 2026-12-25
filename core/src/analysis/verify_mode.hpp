// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Verify mode (chapter 7 §7.6.4, WI-4.106): the plugin-vs-plugin and decoded-picture-hash comparator behind
// `ovt analyze --verify-with <id>` (chapter 12 §12.2.9), `ovt verify --against` (§12.2.12, WI-4.543) and the GUI
// "Verify" action. It compares two FrameAnalysis buffers of the same frame (the primary plugin's and the oracle's):
//  (1) the Reconstruction planes sample by sample          -> VER-0001 (up to `max_positions` positions) and a
//      mismatch heat map, one byte per 4x4 luma cell, bit p set when plane p differs in that cell;
//  (2) every CellGrid vector both plugins fill             -> VER-0002 "<field> differs in N cells";
//  (3) the block trees (same leaf rectangles and kinds)    -> VER-0003 "block tree differs (N leaves only in <id>)";
//  (4) the decoded_picture_hash SEI against a plugin's reconstruction (H.265 D.3.19) -> VER-0004.
// and builds the VerifyReport FlatBuffer (chapter 6 §6.3) plus its JSON (§6.8.1 rules).
//
// Internal to libovt-core. The caller owns the decoding: it drives two Sessions (or two ovt_Analysis handles), hands
// over the two buffers and a lookup that resolves FrameAnalysis.planes[].blob_id to the plane memory, and stores the
// mismatch map (a PictureStore map blob) under the key it passes to ReportBuilder::add_frame. HevcRps lists are not
// compared (§7.6.4: BLA pictures carry empty lists in the hm plugin, #553).
//
// #606 (accepted, spec pass 17): VerifyFrame carries `diagnostics`, `mismatch_map_blob` and `mismatch_cells_w/h`,
// and VerifyReport carries `diagnostics` (fields appended in this WI); the plane geometry mismatch and grid
// dimension mismatch messages are the ones documented below.

#ifndef OVT_SRC_ANALYSIS_VERIFY_MODE_HPP
#define OVT_SRC_ANALYSIS_VERIFY_MODE_HPP

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/syntax/h265/sei.hpp"
#include "ovt_model_generated.h"

namespace ovt::analysis::verify {

/// Resolves a FrameAnalysis.planes[].blob_id to the plane's memory (ovt_AnalysisDecoderApi::plane or a
/// PictureStore lookup). std::nullopt = the plane is not available; it is then left out of the comparison.
using PlaneLookup = std::function<std::optional<ovt::model::PlaneView>(std::string_view blob_id)>;

/// One plugin's output for the frame under test.
struct FrameInput {
  std::span<const uint8_t> frame_analysis;  ///< FrameAnalysis FlatBuffer, not size-prefixed.
  PlaneLookup plane;                        ///< May be empty: then no plane is compared / hashed.
  std::string plugin_id;                    ///< For the messages; empty = FrameAnalysis.plugin_id.
};

struct Options {
  uint32_t tolerance = 0;        ///< Maximum |a - b| accepted per sample (`--tolerance`; 0 = bit-exact).
  uint32_t max_positions = 100;  ///< VER-0001 diagnostics kept per frame (§7.6.4: up to 100 positions).
  bool compare_planes = true;
  bool compare_grids = true;
  bool compare_trees = true;
  bool mismatch_map = true;  ///< Build the heat map (one byte per 4x4 luma cell) when a plane differs.
};

/// A Diagnostic to be written into the report (the ovt.fb.Diagnostic fields without a span).
struct Diag {
  ovt::fb::Severity severity = ovt::fb::Severity::Error;
  std::string code;
  std::string message;
  std::string spec_ref;
};

/// One differing sample, in the coordinates of its plane.
struct MismatchPosition {
  uint8_t plane = 0;
  uint32_t x = 0;
  uint32_t y = 0;
  int64_t a = 0;  ///< primary sample
  int64_t b = 0;  ///< oracle sample
};

enum class CheckStatus : uint8_t { Pass, Fail, Skipped };

/// What the comparator found for one frame. ok == no Error diagnostic.
struct FrameResult {
  ovt::fb::FrameId frame{-1, -1};
  bool ok = true;
  uint8_t planes_compared_mask = 0;  ///< bit p: plane p was available from both plugins (not serialised).
  uint8_t plane_mismatch_mask = 0;   ///< bit p: plane p differs beyond the tolerance.
  uint32_t max_abs_diff = 0;
  int32_t first_mismatch_x = -1;            ///< First differing sample in scan order (Y, then Cb, then Cr; raster), in
  int32_t first_mismatch_y = -1;            ///< that plane's coordinates; -1 when nothing differs.
  std::vector<MismatchPosition> positions;  ///< At most Options::max_positions.
  std::vector<uint8_t> mismatch_map;        ///< cells_w * cells_h bytes, row-major; empty without a mismatch.
  uint32_t mismatch_cells_w = 0;
  uint32_t mismatch_cells_h = 0;
  CheckStatus against = CheckStatus::Skipped;  ///< Pass/Fail once compare_frame ran on this result.
  CheckStatus hash = CheckStatus::Skipped;     ///< Pass/Fail once check_picture_hash ran on this result.
  std::string declared_hash;                   ///< decode::to_string of the SEI hash; empty without a hash check.
  std::string computed_hash;                   ///< decode::to_string of the plugin's hash.
  std::vector<Diag> diagnostics;               ///< VER-0001..VER-0004 of this frame, in order.
};

/// Compares the oracle's output with the primary plugin's. Throws std::invalid_argument when a buffer is not a
/// valid FrameAnalysis. The result's `frame` is the primary's FrameInfo.id.
///
/// Planes: every (stage Reconstruction, plane p) PlaneRef present in both buffers and resolved by both lookups.
/// Two planes of different width, height or bit depth cannot be compared sample by sample: the plane is marked
/// mismatched with max_abs_diff = 2^bit_depth - 1 and one VER-0001 at (0, 0) whose message ends in
/// "geometry WxHxB != WxHxB" (#606). The heat map uses FrameInfo.coded_size (ceil(w/4) x
/// ceil(h/4)); chroma positions are scaled to luma coordinates with the plane / coded size ratio. coded_size is
/// untrusted input: the map geometry is bounded by the luma plane actually compared and by 16 896 samples per
/// side (H.265 level 6.2), so an inconsistent coded_size cannot drive the allocation.
///
/// Grids: the fields of §7.6.4 (qp, pred, intra_mode_y, intra_mode_c, mv0_x, mv0_y, mv1_x, mv1_y, ref0, ref1,
/// tx_log2_w, tx_log2_h, cbf, filter_idx) that both grids fill with cells_w * cells_h entries; ref0/ref1 are
/// compared through refs[idx].frame (decode_index). Grids of different dimensions raise one VER-0002
/// "cells_w/cells_h differs in N cells" with N = max(cellsA, cellsB) and no per-field comparison.
///
/// Trees: the leaves (Blocks without children) as (kind, rect) multisets; a leaf present in one tree only is
/// counted for its side; one VER-0003 per side with a non-zero count.
[[nodiscard]] FrameResult compare_frame(const FrameInput& primary, const FrameInput& oracle, const Options& options);

/// Checks the plugin's Reconstruction planes against a decoded_picture_hash SEI (D.3.19) and records the outcome in
/// @p result: `hash` Pass or Fail, declared_hash / computed_hash, and a VER-0004 Error on a mismatch. `hash` stays
/// Skipped (and nothing else changes) when the SEI has a reserved hash_type, when the plugin exports no Reconstruction
/// plane 0, or when a needed plane cannot be resolved. `num_components` of the SEI decides how many planes are hashed
/// (1 for 4:0:0). Throws std::invalid_argument for an invalid FrameAnalysis buffer.
void check_picture_hash(const FrameInput& input, const ovt::syntax::h265::DecodedPictureHash& sei, FrameResult& result);

/// Builds the VerifyReport (chapter 6 §6.3; §12.2.12).
class ReportBuilder {
 public:
  /// `mode` is "against" or "hash_sei" (§6.3); `oracle` is empty for a hash-only run.
  ReportBuilder(std::string mode, std::string plugin, std::string oracle, uint32_t tolerance);

  /// Appends one frame. `mismatch_map_blob` is the PictureStore key under which the caller stored
  /// result.mismatch_map (empty when it stored none or the frame matches).
  void add_frame(const FrameResult& result, std::string mismatch_map_blob = {});

  /// A diagnostic of the run that belongs to no frame (VerifyReport.diagnostics).
  void add_diagnostic(Diag diag);

  /// Overrides the status of one check ("hash", "levels", "against"); without an override the status of "against"
  /// and "hash" is derived from the frames (Fail if any frame failed that check, Pass if any frame passed it and
  /// none failed, Skipped otherwise) and "levels" is Skipped (WI-4.543 fills it).
  void set_check(std::string_view name, CheckStatus status, std::string detail = {});

  [[nodiscard]] uint32_t frames_ok() const noexcept { return frames_ok_; }
  [[nodiscard]] uint32_t frames_failed() const noexcept { return frames_failed_; }
  /// True when no check is Fail (the CLI's exit 0 condition).
  [[nodiscard]] bool all_passed() const;

  /// The finished VerifyReport buffer (not size-prefixed), with the checks in the order hash, levels, against.
  [[nodiscard]] std::vector<uint8_t> finish() const;

 private:
  struct Frame {
    FrameResult result;
    std::string blob;
  };
  struct Check {
    CheckStatus status = CheckStatus::Skipped;
    std::string detail;
  };
  [[nodiscard]] Check check_of(std::string_view name) const;

  std::string mode_;
  std::string plugin_;
  std::string oracle_;
  uint32_t tolerance_ = 0;
  std::vector<Frame> frames_;
  std::vector<Diag> diagnostics_;
  std::optional<Check> hash_;
  std::optional<Check> levels_;
  std::optional<Check> against_;
  uint32_t frames_ok_ = 0;
  uint32_t frames_failed_ = 0;
};

/// The §6.8.1 JSON of a VerifyReport buffer (ovt::model::to_json with root table VerifyReport). @p compact and
/// @p strict_numbers are JsonOptions; the CLI passes strict_numbers = true.
[[nodiscard]] std::string report_json(std::span<const uint8_t> report, bool compact = false,
                                      bool strict_numbers = true);

/// "pass" | "fail" | "skipped" (VerifyCheck.status).
[[nodiscard]] std::string_view to_string(CheckStatus status) noexcept;

}  // namespace ovt::analysis::verify

#endif  // OVT_SRC_ANALYSIS_VERIFY_MODE_HPP
