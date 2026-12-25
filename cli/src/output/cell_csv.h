// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The `csv` rows of `ovt analyze` (chapter 12 §12.2.8, WI-2.521a): one row per 4x4 cell of FrameAnalysis.grid
// (`--csv-rows cell`, the default) or one row per MotionVector (`--csv-rows mv`, alias `--format mv-csv`). The
// column sets are fixed; a vector the record lacks gives empty cells. §12.1.4 csv rules: comma, `\n`, header row
// first, enums as names. Rows are written straight to the stream as each record arrives (no per-run buffering).

#ifndef OVT_CLI_OUTPUT_CELL_CSV_H
#define OVT_CLI_OUTPUT_CELL_CSV_H

#include <cstdint>
#include <cstdio>
#include <span>
#include <string_view>

namespace ovt::fb {
struct FrameAnalysis;
}  // namespace ovt::fb

namespace ovt::cli {

enum class CsvRows : std::uint8_t { Cell, Mv };

// The header columns of the row kind, in output order.
[[nodiscard]] std::span<const std::string_view> analysis_csv_columns(CsvRows rows) noexcept;

class AnalysisCsvWriter {
 public:
  AnalysisCsvWriter(std::FILE* out, CsvRows rows) : out_(out), rows_(rows) {}
  // Writes the header row.
  void begin();
  // The rows of one record. `display_index` is the frame's display index (-1 for a hidden frame).
  void frame(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index);
  // Flushes; false when any write failed.
  bool finish();

 private:
  void put(std::string_view s);
  void cells(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index);
  void mvs(const fb::FrameAnalysis& fa, std::int64_t decode_index, std::int64_t display_index);

  std::FILE* out_;
  CsvRows rows_;
  bool failed_ = false;
};

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_CELL_CSV_H
