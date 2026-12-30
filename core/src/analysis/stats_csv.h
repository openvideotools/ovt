// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Block statistics over FrameAnalysis records and their CSV (chapter 12 §12.2.20, chapter 11 §11.3.12; WI-2.524).
//
// StatsAggregator folds the FrameAnalysis grids (and `mvs[]`, `qp_hist[]`) of a set of frames into one table per
// chart: class, count, area (4x4 cells) and bits. Percentages "by area" are per-cell counts over the total; "count" is
// the number of leaf blocks, counted once at the first cell (raster order) of each block. The Statistics panel
// (WI-2.485) and `ovt stats` both aggregate with it and write the CSV with write_stats_csv(), so the two files are
// byte-identical. Internal to the core sources: ovt-studio and ovt compile it in, as they do core/src/model.

#ifndef OVT_CORE_ANALYSIS_STATS_CSV_H
#define OVT_CORE_ANALYSIS_STATS_CSV_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "ovt_model_generated.h"

namespace ovt::analysis {

// The charts of §11.3.12 that are tables (the MV scatter is scatter()). "Bits per class" is the Pred kind table shown
// with the bits normalisation.
enum class StatsChart : std::uint8_t {
  BlockSize,
  PredKind,
  IntraModeY,
  IntraModeC,
  QpHistogram,
  TxSize,
  TxType,
  RefIndex,
  PartitionType,
  MvMagnitude
};
inline constexpr int kStatsChartCount = 10;

enum class StatsNorm : std::uint8_t { Count, Area, Bits };

// A cell rectangle (4x4 luma cells, half-open) restricting the aggregation to a Selection rectangle.
struct CellRect {
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
};
// The cells touched by a luma-sample rectangle.
[[nodiscard]] CellRect cell_rect_from_samples(int x, int y, int w, int h);

struct StatsRow {
  std::int32_t key = 0;  // class value: PredKind, mode number, QP, packed width/height, ...
  std::string label;
  std::uint64_t count = 0;       // leaf blocks
  std::uint64_t area_cells = 0;  // 4x4 cells
  std::uint64_t bits_x8 = 0;     // estimated entropy cost x 8
};

struct StatsTable {
  StatsChart chart = StatsChart::PredKind;
  bool available = false;      // false: no analysed frame carries the fields of this chart ("n/a")
  std::vector<StatsRow> rows;  // ascending key
  std::uint64_t total_count = 0;
  std::uint64_t total_area_cells = 0;
  std::uint64_t total_bits_x8 = 0;

  // 100 * the row's share under `norm`; 0 when the total is 0.
  [[nodiscard]] double percent(const StatsRow& row, StatsNorm norm) const;
};

// One bin of the MV scatter: the vector in whole luma samples (floor of mv / 16), clamped to +-kScatterRange.
struct ScatterBin {
  int x = 0;
  int y = 0;
  std::uint32_t count = 0;
};
inline constexpr int kScatterRange = 64;
inline constexpr int kMvMagnitudeMax = 64;  // the last MV magnitude bin holds every vector of >= 64 samples

// A frame the decoder does not output (#1839, §7.5.3 A5): its placeholder record carries ANA-0011 and no block data.
// The aggregators skip it, so it adds no frame and no area (#1915).
[[nodiscard]] bool not_output(const fb::FrameAnalysis& frame);

class StatsAggregator {
 public:
  // Adds one frame. With `region` only the cells inside it (and the vectors whose prediction block centre is inside
  // it) count.
  void add(const fb::FrameAnalysis& frame, const std::optional<CellRect>& region = std::nullopt);
  // Adds everything `other` holds.
  void merge(const StatsAggregator& other);

  [[nodiscard]] StatsTable table(StatsChart chart) const;
  [[nodiscard]] std::vector<ScatterBin> scatter() const;
  [[nodiscard]] int frames() const noexcept { return frames_; }

 private:
  struct Acc {
    std::uint64_t count = 0;
    std::uint64_t area = 0;
    std::uint64_t bits = 0;
    std::string label;
  };
  using ClassMap = std::map<std::int32_t, Acc>;

  std::array<ClassMap, kStatsChartCount> classes_;
  std::array<bool, kStatsChartCount> available_{};
  std::map<std::int32_t, std::uint32_t> scatter_;  // (y + range) * width + (x + range) -> count
  int frames_ = 0;
};

// The §12.2.20 histogram name of a chart (`block_size`, `pred_kind`, ...).
[[nodiscard]] std::string_view histogram_name(StatsChart chart);
// The CSV `bin` of a class key: `16x8`, `Intra`, `32`, `>=64`, ...
[[nodiscard]] std::string bin_text(StatsChart chart, std::int32_t key);
// The §12.1.4 number form of a percentage: at most 6 fractional digits, trailing zeros dropped, '.' whatever the
// locale.
[[nodiscard]] std::string percent_text(double value);
// The `ovt stats --format csv` file: the header `histogram,bin,count,area_pct`, then one row per class of every chart
// some frame carries, charts in StatsChart order. Classes come in key order, except block and transform sizes, which
// come by area, then width (4x4, 4x8, 8x4, 8x8, ...); `>=64` is last. `area_pct` is empty for a chart without area
// (a QP histogram from `qp_hist` only).
void write_stats_csv(std::ostream& out, const StatsAggregator& stats);
// The rows of `table` in the CSV's bin order (also the order of the `ovt stats` JSON bins).
[[nodiscard]] std::vector<StatsRow> ordered_rows(const StatsTable& table);
[[nodiscard]] std::string stats_csv(const StatsAggregator& stats);

// The coding tools of `ovt stats --toolset` (#1288 point 7), in output order.
// SPEC-ASSUMPTION(#1300): which codecs have each tool, the field it is read from, and "reported" = the codec has the
// tool and some analysed frame carries that field.
enum class Tool : std::uint8_t {
  IntraBC,
  Pcm,
  Palette,
  TransformSkip,
  WarpedMotion,
  Obmc,
  Sao,
  Cdef,
  LoopRestoration,
  Superres
};
inline constexpr int kToolCount = 10;

// `intrabc`, `pcm`, `palette`, `transform_skip`, `warped_motion`, `obmc`, `sao`, `cdef`, `loop_restoration`,
// `superres`.
[[nodiscard]] std::string_view tool_name(Tool tool);

struct ToolUsage {
  bool reported = false;         // the codec has the tool and a frame carried the field it is read from
  std::uint64_t blocks = 0;      // blocks using it (every leaf block of an enabling frame for frame-level tools)
  std::uint32_t frames = 0;      // frames with at least one such block
  std::uint64_t area_cells = 0;  // 4x4 cells of those blocks
};

class ToolsetAggregator {
 public:
  explicit ToolsetAggregator(fb::Codec codec) : codec_(codec) {}
  // Adds one frame.
  void add(const fb::FrameAnalysis& frame);
  // Adds everything `other` holds (same codec).
  void merge(const ToolsetAggregator& other);

  [[nodiscard]] const ToolUsage& usage(Tool tool) const { return usage_.at(static_cast<std::size_t>(tool)); }
  // The analysed area: every cell of every frame's grid.
  [[nodiscard]] std::uint64_t total_area_cells() const noexcept { return total_area_; }
  // 100 * the tool's share of the analysed area; 0 when nothing was analysed.
  [[nodiscard]] double area_pct(Tool tool) const;

 private:
  fb::Codec codec_;
  std::array<ToolUsage, kToolCount> usage_{};
  std::uint64_t total_area_ = 0;
};

// The `--toolset` rows of the CSV, after the histograms: `toolset,<tool>,<blocks>,<area_pct>` for every reported
// tool in Tool order (#1288 point 7; `frames` is in JSON only). No header.
void write_toolset_csv(std::ostream& out, const ToolsetAggregator& tools);

}  // namespace ovt::analysis

#endif  // OVT_CORE_ANALYSIS_STATS_CSV_H
