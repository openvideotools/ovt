// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Statistics panel (chapter 11 §11.3.12; WI-2.485).
//
// StatsAggregator (core/src/analysis/stats_csv.h) folds the scoped frames into one table per chart.
//
// StatisticsModel is the QML side: scope (Frame, Selection rectangle, Range), incremental analysis of the frames the
// FrameAnalysisStore does not hold yet (one job at a time, the table refreshes after each arrival), the table rows
// and the CSV export, which is the core's statistics CSV writer (WI-2.524, the same file as `ovt stats --format csv`):
// the GUI formats nothing itself.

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

#include "analysis/stats_csv.h"
#include "models/frame_analysis_store.h"
#include "models/stream_index_adapter.h"
#include "ovt_model_generated.h"

namespace ovt::app {

// The aggregation is the core's (core/src/analysis/stats_csv.h, WI-2.524), shared with `ovt stats`.
using analysis::cell_rect_from_samples;
using analysis::CellRect;
using analysis::kMvMagnitudeMax;
using analysis::kScatterRange;
using analysis::kStatsChartCount;
using analysis::ScatterBin;
using analysis::StatsAggregator;
using analysis::StatsChart;
using analysis::StatsNorm;
using analysis::StatsRow;
using analysis::StatsTable;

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

  // The active file's StreamIndex; the file-open chain sets it with the store. The CSV export no longer reads it
  // (it wrote YUView CSV before #1288), and it stays for the panel's file binding.
  void setIndex(std::shared_ptr<const StreamIndexHandle> index) { index_ = std::move(index); }
  [[nodiscard]] const StatsAggregator& aggregate() const { return aggregate_; }

  // Follows the active file of StreamSessions (QML passes the singleton).
  Q_INVOKABLE void bindSessions(QObject* sessions);
  // Analyses the missing frames of the Frame / Selection scope (Range does it by itself).
  Q_INVOKABLE void analyseScope();
  Q_INVOKABLE void refresh();
  // Writes the table's rows (every chart, the panel's scope and Selection rectangle) as the `ovt stats` CSV; false
  // when nothing in the scope is analysed or the file cannot be written.
  Q_INVOKABLE bool exportCsv(const QString& path);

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
