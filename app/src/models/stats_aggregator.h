// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Statistics panel (chapter 11 §11.3.12; WI-2.485).
//
// StatsAggregator folds the FrameAnalysis grids (and `mvs[]`, `qp_hist[]`) of the scoped frames into one table per
// chart: class, count, area (4x4 cells) and bits. No Qt types. Percentages "by area" are per-cell counts over the
// total; "count" is the number of leaf blocks, counted once at the first cell (raster order) of each block.
//
// StatisticsModel is the QML side: scope (Frame, Selection rectangle, Range), incremental analysis of the frames the
// FrameAnalysisStore does not hold yet (one job at a time, the table refreshes after each arrival), the table rows
// and the CSV export, which is the core's YUView statistics exporter (WI-0.089): the GUI formats nothing itself.

#ifndef OVT_APP_MODELS_STATS_AGGREGATOR_H
#define OVT_APP_MODELS_STATS_AGGREGATOR_H

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QVariantList>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "models/frame_analysis_store.h"
#include "models/stream_index_adapter.h"
#include "ovt_model_generated.h"

namespace ovt::app {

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

class StatisticsModel : public QObject {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store WRITE setStore NOTIFY storeChanged)
  Q_PROPERTY(int scope READ scope WRITE setScope NOTIFY scopeChanged)
  Q_PROPERTY(int frame READ frame WRITE setFrame NOTIFY scopeChanged)
  Q_PROPERTY(int rangeFirst READ rangeFirst WRITE setRangeFirst NOTIFY scopeChanged)
  Q_PROPERTY(int rangeLast READ rangeLast WRITE setRangeLast NOTIFY scopeChanged)
  Q_PROPERTY(QRect selectionRect READ selectionRect WRITE setSelectionRect NOTIFY scopeChanged)
  Q_PROPERTY(int chart READ chart WRITE setChart NOTIFY resultChanged)
  Q_PROPERTY(int normalisation READ normalisation WRITE setNormalisation NOTIFY resultChanged)
  // Rows {key, label, count, countPercent, areaCells, areaPercent, bitsPercent, percent (by `normalisation`)}.
  Q_PROPERTY(QVariantList rows READ rows NOTIFY resultChanged)
  Q_PROPERTY(QVariantList scatterBins READ scatterBins NOTIFY resultChanged)
  Q_PROPERTY(bool available READ available NOTIFY resultChanged)
  Q_PROPERTY(int framesInScope READ framesInScope NOTIFY resultChanged)
  Q_PROPERTY(int framesAnalysed READ framesAnalysed NOTIFY resultChanged)
  Q_PROPERTY(bool analysing READ analysing NOTIFY resultChanged)
  // Qt Graphs 2D is linked (Qt >= 6.8); without it the panel shows the table only.
  Q_PROPERTY(bool graphsAvailable READ graphsAvailable CONSTANT)

 public:
  enum Scope { Frame = 0, Selection = 1, Range = 2 };
  Q_ENUM(Scope)
  enum Chart {
    BlockSize,
    PredKind,
    IntraModeY,
    IntraModeC,
    QpHistogram,
    TxSize,
    TxType,
    RefIndex,
    PartitionType,
    MvMagnitude,
    MvScatter
  };
  Q_ENUM(Chart)
  enum Normalisation { Count, Area, Bits };
  Q_ENUM(Normalisation)

  static constexpr int kMaxRangeFrames = 100000;

  explicit StatisticsModel(QObject* parent = nullptr);

  [[nodiscard]] FrameAnalysisStore* store() const { return store_; }
  void setStore(FrameAnalysisStore* store);
  [[nodiscard]] int scope() const { return scope_; }
  void setScope(int scope);
  [[nodiscard]] int frame() const { return frame_; }
  void setFrame(int decode_index);
  [[nodiscard]] int rangeFirst() const { return range_first_; }
  void setRangeFirst(int decode_index);
  [[nodiscard]] int rangeLast() const { return range_last_; }
  void setRangeLast(int decode_index);
  [[nodiscard]] QRect selectionRect() const { return selection_; }
  void setSelectionRect(const QRect& rect);
  [[nodiscard]] int chart() const { return chart_; }
  void setChart(int chart);
  [[nodiscard]] int normalisation() const { return norm_; }
  void setNormalisation(int norm);

  [[nodiscard]] QVariantList rows() const { return rows_; }
  [[nodiscard]] QVariantList scatterBins() const { return scatter_bins_; }
  [[nodiscard]] bool available() const { return available_; }
  [[nodiscard]] int framesInScope() const { return in_scope_; }
  [[nodiscard]] int framesAnalysed() const { return analysed_; }
  [[nodiscard]] bool analysing() const { return !requested_.empty(); }
  [[nodiscard]] static bool graphsAvailable();

  // The StreamIndex the CSV export needs; the file-open chain sets it with the store.
  void setIndex(std::shared_ptr<const StreamIndexHandle> index) { index_ = std::move(index); }
  [[nodiscard]] const StatsAggregator& aggregate() const { return aggregate_; }

  // Follows the active file of StreamSessions: its StreamIndex feeds the CSV export (QML passes the singleton).
  Q_INVOKABLE void bindSessions(QObject* sessions);
  // Analyses the missing frames of the Frame / Selection scope (Range does it by itself).
  Q_INVOKABLE void analyseScope();
  Q_INVOKABLE void refresh();
  // Writes the analysed frames of the scope in display order; false without index or frames, or on a write error.
  Q_INVOKABLE bool exportCsv(const QString& path, const QString& basename = QString(), double fps = 0.0);

 Q_SIGNALS:
  void storeChanged();
  void scopeChanged();
  void resultChanged();

 private:
  [[nodiscard]] std::vector<int> scope_frames() const;
  void scope_changed();
  void on_arrived(FrameId frame);
  void on_failed(FrameId frame);
  void recompute();
  void request_next(const std::vector<int>& missing);
  void rebuild_rows();

  QPointer<FrameAnalysisStore> store_;
  std::shared_ptr<const StreamIndexHandle> index_;
  int scope_ = Frame;
  int frame_ = -1;
  int range_first_ = 0;
  int range_last_ = -1;
  QRect selection_;
  int chart_ = PredKind;
  int norm_ = Area;

  StatsAggregator aggregate_;
  std::map<int, StatsAggregator> frame_cache_;  // whole-frame aggregates by decode index, kept after eviction
  std::set<int> requested_;                     // asked of the store, not arrived yet
  std::set<int> failed_;
  QVariantList rows_;
  QVariantList scatter_bins_;
  bool available_ = false;
  int in_scope_ = 0;
  int analysed_ = 0;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_STATS_AGGREGATOR_H
