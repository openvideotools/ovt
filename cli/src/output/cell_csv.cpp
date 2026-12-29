// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "output/cell_csv.h"

#include <flatbuffers/flatbuffers.h>
#include <fmt/format.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

#include "output/csv_writer.h"
#include "ovt_model_generated.h"

namespace ovt::cli {

namespace {

// §12.2.8 "Output", csv: the per-cell columns.
constexpr std::array<std::string_view, 24> kCellColumns = {
    "decode_index", "display_index", "cx",      "cy",    "block_id", "partition_id", "pred",         "qp",
    "intra_mode_y", "intra_mode_c",  "mv0_x",   "mv0_y", "mv1_x",    "mv1_y",        "ref0",         "ref1",
    "tx_log2_w",    "tx_log2_h",     "tx_type", "cbf",   "bits_x8",  "deblock_bs_v", "deblock_bs_h", "filter_idx"};

// §12.2.8 `--csv-rows mv`: one row per MotionVector.
constexpr std::array<std::string_view, 14> kMvColumns = {
    "decode_index", "display_index", "x",    "y",     "w",     "h",         "list",
    "ref",          "mv_x",          "mv_y", "mvd_x", "mvd_y", "predictor", "flags"};

// ",<v[i]>" or "," when the vector is absent or shorter than the grid (§12.2.8 "missing vectors → empty cells").
template <typename T>
void cell(std::string& line, const flatbuffers::Vector<T>* v, std::size_t i) {
  line.push_back(',');
  if (v != nullptr && i < v->size()) {
    fmt::format_to(std::back_inserter(line), "{}",
                   static_cast<std::int64_t>(v->Get(static_cast<flatbuffers::uoffset_t>(i))));
  }
}

}  // namespace

std::span<const std::string_view> analysis_csv_columns(CsvRows rows) noexcept {
  if (rows == CsvRows::Mv) {
    return kMvColumns;
  }
  return kCellColumns;
}

void AnalysisCsvWriter::put(std::string_view s) {
  if (!s.empty() && std::fwrite(s.data(), 1, s.size(), out_) != s.size()) {
    failed_ = true;
  }
}

void AnalysisCsvWriter::begin() {
  std::string line;
  for (const std::string_view c : analysis_csv_columns(rows_)) {
    line += line.empty() ? "" : ",";
    line += c;
  }
  line.push_back('\n');
  put(line);
}

void AnalysisCsvWriter::frame(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index) {
  if (rows_ == CsvRows::Mv) {
    mvs(fa, decode_index, display_index);
  } else {
    cells(fa, decode_index, display_index);
  }
}

namespace {

// Whether any CellGrid field other than cells_w and cells_h (fields 0 and 1) is present: a vector, whatever its kind.
bool grid_has_values(const fb::CellGrid& g) {
  const auto& table =
      reinterpret_cast<const flatbuffers::Table&>(g);  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  const uint8_t* vtable = table.GetVTable();
  const auto vtable_bytes = flatbuffers::ReadScalar<flatbuffers::voffset_t>(vtable);
  for (flatbuffers::voffset_t field = 2; 4U + (2U * field) < vtable_bytes; ++field) {
    if (table.GetOptionalFieldOffset(static_cast<flatbuffers::voffset_t>(4U + (2U * field))) != 0) {
      return true;
    }
  }
  return false;
}

}  // namespace

void AnalysisCsvWriter::cells(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index) {
  const fb::CellGrid* g = fa.grid();
  if (g == nullptr) {
    return;
  }
  // #1903, §7.5.3 A5 (#1901): a frame the decoder does not output (ANA-0011) is recognised by shown = false with the
  // virtual root as its only block; its grid has the coded size but no values, so it gets no rows. An AV1 hidden
  // frame (also shown = false) has its block tree and keeps its rows, and so does a record whose plugin left shown
  // unset but filled grid values.
  if (fa.frame() != nullptr && !fa.frame()->shown() && (fa.blocks() == nullptr || fa.blocks()->size() <= 1) &&
      !grid_has_values(*g)) {
    return;
  }
  const std::uint32_t w = g->cells_w();
  const std::uint32_t h = g->cells_h();
  std::string line;
  for (std::uint32_t cy = 0; cy < h; ++cy) {
    line.clear();
    for (std::uint32_t cx = 0; cx < w; ++cx) {
      const std::size_t i = (static_cast<std::size_t>(cy) * w) + cx;
      fmt::format_to(std::back_inserter(line), "{},{},{},{}", decode_index, display_index, cx, cy);
      cell(line, g->block_id(), i);
      cell(line, g->partition_id(), i);
      line.push_back(',');
      if (g->pred() != nullptr && i < g->pred()->size()) {
        line += fb::EnumNamePredKind(static_cast<fb::PredKind>(g->pred()->Get(static_cast<flatbuffers::uoffset_t>(i))));
      }
      cell(line, g->qp(), i);
      cell(line, g->intra_mode_y(), i);
      cell(line, g->intra_mode_c(), i);
      cell(line, g->mv0_x(), i);
      cell(line, g->mv0_y(), i);
      cell(line, g->mv1_x(), i);
      cell(line, g->mv1_y(), i);
      cell(line, g->ref0(), i);
      cell(line, g->ref1(), i);
      cell(line, g->tx_log2_w(), i);
      cell(line, g->tx_log2_h(), i);
      cell(line, g->tx_type(), i);
      cell(line, g->cbf(), i);
      cell(line, g->bits_x8(), i);
      cell(line, g->deblock_bs_v(), i);
      cell(line, g->deblock_bs_h(), i);
      cell(line, g->filter_idx(), i);
      line.push_back('\n');
    }
    put(line);  // one write per grid row
  }
}

void AnalysisCsvWriter::mvs(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index) {
  if (fa.mvs() == nullptr) {
    return;
  }
  std::string line;
  for (const fb::MotionVector* mv : *fa.mvs()) {
    const fb::Rect* r = mv->rect();
    line.clear();
    fmt::format_to(std::back_inserter(line), "{},{},{},{},{},{},{},{},{},{},{},{},", decode_index, display_index,
                   r == nullptr ? 0 : r->x(), r == nullptr ? 0 : r->y(), r == nullptr ? 0 : r->w(),
                   r == nullptr ? 0 : r->h(), static_cast<unsigned>(mv->list()), static_cast<int>(mv->ref()),
                   mv->mv_x(), mv->mv_y(), mv->mvd_x(), mv->mvd_y());
    line += CsvWriter::field(mv->predictor() == nullptr ? std::string_view() : mv->predictor()->string_view());
    fmt::format_to(std::back_inserter(line), ",{}\n", mv->flags());
    put(line);
  }
}

bool AnalysisCsvWriter::finish() {
  return std::fflush(out_) == 0 && !failed_;
}

}  // namespace ovt::cli
