// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The plane stages of `ovt analyze --planes` and `ovt dump --stage` (chapter 12 §12.2.6, §12.2.8, WI-2.521c, #1289):
// the stage names, and the planes directory: for each emitted frame and requested stage one tightly packed
// little-endian
// `{decode_index:06}_{stage}_{plane}.raw` at the coded size plus a JSON sidecar
// `{decode_index:06}_{stage}_{plane}.json`. The blob ids of the emitted record's planes[] become those raw file names
// (never a path, so output is deterministic).

#ifndef OVT_CLI_OUTPUT_PLANES_DIR_H
#define OVT_CLI_OUTPUT_PLANES_DIR_H

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ovt/analysis.h"
#include "ovt/status.h"

namespace ovt::cli {

inline constexpr std::size_t kPlaneStageCount = 7;  // ovt.fb.PlaneStage values 0..6

// The requested stages as a bit mask over ovt.fb.PlaneStage values, each with the spelling the user gave (`presao` and
// `precdef` both name PreSaoOrCdef; the first spelling given names its files).
struct PlaneStages {
  std::uint32_t mask = 0;
  std::array<std::string_view, kPlaneStageCount> names{};

  [[nodiscard]] bool empty() const noexcept { return mask == 0; }
  [[nodiscard]] bool has(std::uint8_t stage) const noexcept {
    return stage < kPlaneStageCount && ((mask >> stage) & 1U) != 0U;
  }
};

// The ovt.fb.PlaneStage value of a `--stage`/`--planes` name (recon, pred, residual, predeblock, presao, precdef,
// prelr, coeffs); nullopt for any other string.
[[nodiscard]] std::optional<std::uint8_t> plane_stage_value(std::string_view name);
// The canonical name of a stage value (`presao` for PreSaoOrCdef).
[[nodiscard]] std::string_view plane_stage_name(std::uint8_t stage);
// Adds `name` to `stages`; false for an unknown name.
[[nodiscard]] bool add_plane_stage(PlaneStages& stages, std::string_view name);

// "<decode_index:06>_<stage>_<y|u|v>" (no extension).
[[nodiscard]] std::string plane_file_stem(std::int32_t decode_index, std::string_view stage, std::uint8_t plane);

class PlanesDir {
 public:
  PlanesDir(std::filesystem::path dir, PlaneStages stages) : dir_(std::move(dir)), stages_(stages) {}

  [[nodiscard]] const PlaneStages& stages() const noexcept { return stages_; }
  // The library status of the plane read that made export_frame() fail; OVT_OK when it failed writing a file.
  [[nodiscard]] ovt_status read_status() const noexcept { return read_status_; }

  // Writes the requested stages' planes of `record` (a FrameAnalysis, not size-prefixed, from ovt_analysis_frame() on
  // `an`) and returns the record with planes[] reduced to those stages and every blob_id replaced by its raw file name.
  // On failure returns nullopt with `error` = "cannot write '<path>': <reason>" (CLI-0004) or the library's reason.
  [[nodiscard]] std::optional<std::vector<std::uint8_t>> export_frame(ovt_Analysis* an,
                                                                      std::span<const std::uint8_t> record,
                                                                      std::int32_t decode_index,
                                                                      std::int32_t display_index, std::string& error);

 private:
  std::filesystem::path dir_;
  PlaneStages stages_;
  bool created_ = false;
  ovt_status read_status_ = OVT_OK;
};

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_PLANES_DIR_H
