// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// BlockGridModel (chapter 11 §11.3.10 Block Samples; WI-2.483): the numeric grid of the selected block for one
// pipeline stage and plane, read straight from the plane blob of the FrameAnalysis (stride arithmetic, no copy into
// the picture path). The values are the raw stored integers (residuals and coefficients are signed; mid-grey is 0
// only in the Picture, FR-GUI-101). One instance shows one grid: A (the selected frame), B (the compared frame) or
// the difference A - B; the panel creates up to three over the same selection.
//
// The panel sets the store's plane_stage_mask while it is open (§11.3.10 "Plane requests", WI-2.483b); the model reads
// whatever planes the FrameAnalysis carries, and re-analyses a frame once when the core no longer holds a listed
// plane (evicted from its plane LRU).
//
// The planes come from FrameAnalysisStore::readPlane(), which never blocks the GUI thread: while an analysis job
// holds the analyzer the state is "loading" and the model fills in when the store reports progress.

#ifndef OVT_APP_MODELS_BLOCK_GRID_MODEL_H
#define OVT_APP_MODELS_BLOCK_GRID_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractTableModel>
#include <QPointer>
#include <QString>
#include <QVariantList>

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "models/frame_analysis_store.h"
#include "models/selection_model.h"

namespace ovt::app {

class BlockGridModel : public QAbstractTableModel {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(ovt::app::FrameAnalysisStore* store READ store WRITE setStore NOTIFY storeChanged)
  Q_PROPERTY(ovt::app::SelectionModel* selection READ selection WRITE setSelection NOTIFY selectionChanged)
  // The store and decode index of the compared frame (B side); the B and Diff sources read from them.
  Q_PROPERTY(ovt::app::FrameAnalysisStore* bStore READ bStore WRITE setBStore NOTIFY configChanged)
  Q_PROPERTY(int bDecodeIndex READ bDecodeIndex WRITE setBDecodeIndex NOTIFY configChanged)
  Q_PROPERTY(int source READ source WRITE setSource NOTIFY configChanged)
  // An ovt.fb.PlaneStage value (0 Reconstruction, 1 Prediction, 2 Residual, 3 PreDeblock, 4 PreSaoOrCdef,
  // 5 PreLoopRestoration, 6 Coefficients) and the plane (0 Y, 1 U, 2 V).
  Q_PROPERTY(int stage READ stage WRITE setStage NOTIFY configChanged)
  Q_PROPERTY(int plane READ plane WRITE setPlane NOTIFY configChanged)
  Q_PROPERTY(bool hex READ hex WRITE setHex NOTIFY configChanged)
  // "none" (no block selected), "pending" (frame not analysed), "unavailable" (stage/plane not exported),
  // "loading" (the analyzer is busy), "noB" (B or Diff without a B frame with planes), "ready".
  Q_PROPERTY(QString state READ state NOTIFY gridChanged)
  Q_PROPERTY(bool isSigned READ isSigned NOTIFY gridChanged)
  Q_PROPERTY(int gridWidth READ gridWidth NOTIFY gridChanged)
  Q_PROPERTY(int gridHeight READ gridHeight NOTIFY gridChanged)
  Q_PROPERTY(double mean READ mean NOTIFY gridChanged)
  Q_PROPERTY(qlonglong minimum READ minimum NOTIFY gridChanged)
  Q_PROPERTY(qlonglong maximum READ maximum NOTIFY gridChanged)
  Q_PROPERTY(double energy READ energy NOTIFY gridChanged)
  Q_PROPERTY(QString statsText READ statsText NOTIFY gridChanged)
  // Per stage of the selected frame: {stage, name, available, tooltip}.
  Q_PROPERTY(QVariantList stages READ stages NOTIFY gridChanged)
  // True when the selected frame has a B partner with planes (enables "Compare with B").
  Q_PROPERTY(bool hasB READ hasB NOTIFY gridChanged)

 public:
  enum Source : int { SourceA = 0, SourceB = 1, SourceDiff = 2 };
  Q_ENUM(Source)
  enum Role : int { ValueRole = Qt::UserRole + 1, RampRole };
  Q_ENUM(Role)

  static const QString kOrigin;  // "block_samples"
  static constexpr int kStageCount = 7;

  explicit BlockGridModel(QObject* parent = nullptr);
  ~BlockGridModel() override;
  BlockGridModel(const BlockGridModel&) = delete;
  BlockGridModel& operator=(const BlockGridModel&) = delete;
  BlockGridModel(BlockGridModel&&) = delete;
  BlockGridModel& operator=(BlockGridModel&&) = delete;

  [[nodiscard]] FrameAnalysisStore* store() const { return store_; }
  void setStore(FrameAnalysisStore* store);
  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void setSelection(SelectionModel* selection);
  [[nodiscard]] FrameAnalysisStore* bStore() const { return b_store_; }
  void setBStore(FrameAnalysisStore* store);
  [[nodiscard]] int bDecodeIndex() const { return b_decode_index_; }
  void setBDecodeIndex(int decode_index);
  [[nodiscard]] int source() const { return source_; }
  void setSource(int source);
  [[nodiscard]] int stage() const { return stage_; }
  void setStage(int stage);
  [[nodiscard]] int plane() const { return plane_; }
  void setPlane(int plane);
  [[nodiscard]] bool hex() const { return hex_; }
  void setHex(bool hex);

  [[nodiscard]] QString state() const { return state_; }
  [[nodiscard]] bool isSigned() const { return signed_; }
  [[nodiscard]] int gridWidth() const { return width_; }
  [[nodiscard]] int gridHeight() const { return height_; }
  [[nodiscard]] double mean() const { return mean_; }
  [[nodiscard]] qlonglong minimum() const { return min_; }
  [[nodiscard]] qlonglong maximum() const { return max_; }
  [[nodiscard]] double energy() const { return energy_; }
  [[nodiscard]] QString statsText() const;
  [[nodiscard]] QVariantList stages() const { return stages_; }
  [[nodiscard]] bool hasB() const { return has_b_; }

  // The raw value of cell (row, column); 0 outside the grid.
  [[nodiscard]] std::int64_t value(int row, int column) const;
  // The formatted value: decimal, or `0x…` (`-0x…` for a negative signed value) with the hex toggle.
  [[nodiscard]] QString format(std::int64_t v) const;

  // QAbstractTableModel
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  // Hover / click on a cell: moves / pins the Picture probe to that sample (luma coordinates, §11.3.10).
  Q_INVOKABLE void probeCell(int row, int column);
  // The grid as tab-separated text with a header row of sample x and a header column of sample y (Copy TSV), or as
  // CSV written to `path` (Export CSV). Values are as displayed.
  Q_INVOKABLE [[nodiscard]] QString tsv() const;
  Q_INVOKABLE [[nodiscard]] bool exportCsv(const QString& path) const;
  Q_INVOKABLE void refresh();

 Q_SIGNALS:
  void storeChanged();
  void selectionChanged();
  void configChanged();
  void gridChanged();

 private:
  [[nodiscard]] QString grid_text(QChar separator) const;
  void clear_grid();
  Q_SLOT void flush_reanalysis();
  void build_stages(const fb::FrameAnalysis& a);
  // Loads the grid of the selected source and returns the state it ends in.
  [[nodiscard]] QString load_grid(const fb::Rect& rect, FrameId b_frame);
  void compute_stats();

  QPointer<FrameAnalysisStore> store_;
  QPointer<SelectionModel> selection_;
  QPointer<FrameAnalysisStore> b_store_;
  int b_decode_index_ = -1;
  int source_ = SourceA;
  int stage_ = 0;
  int plane_ = 0;
  bool hex_ = false;

  QString state_ = QStringLiteral("none");
  bool signed_ = false;
  bool has_b_ = false;
  int width_ = 0;
  int height_ = 0;
  int origin_x_ = 0;  // plane samples
  int origin_y_ = 0;
  int scale_x_ = 1;  // luma samples per plane sample
  int scale_y_ = 1;
  int bit_depth_ = 8;
  std::vector<std::int64_t> values_;
  double mean_ = 0.0;
  std::int64_t min_ = 0;
  std::int64_t max_ = 0;
  double energy_ = 0.0;
  std::int64_t ramp_span_ = 1;
  QVariantList stages_;
  std::set<int> retried_a_;  // frames re-analysed after a plane was evicted, until a load succeeds
  std::set<int> retried_b_;
  std::vector<std::pair<QPointer<FrameAnalysisStore>, FrameId>> reanalyse_queue_;  // run after refresh() returns
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_BLOCK_GRID_MODEL_H
