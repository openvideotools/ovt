// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Tracks and Fragments tabs of the Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460c). Both are flat
// tables over verified FlatBuffers that ContainerTreeModel hands them: TrackTableModel over ContainerTree.tracks (the
// tree's own snapshot), FragmentModel over the FragmentTimeline of one track (ovt_container_fragments). A row click
// goes back to ContainerTreeModel, which makes the trak / moof box current and selects its bytes.

#ifndef OVT_APP_MODELS_FRAGMENT_MODEL_H
#define OVT_APP_MODELS_FRAGMENT_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractTableModel>
#include <QString>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "models/sample_table_model.h"
#include "ovt_container_generated.h"

namespace ovt::app {

struct ContainerTreeSnapshot;

// Tracks tab: one row per TrackInfo. For a fragmented track (#1466) Samples, Duration and Bitrate count every sample,
// moov and fragments, once ContainerTreeModel has summed the track's SampleTable (setTotals); until then they show the
// moov part as a lower bound ("≥"), or mehd's declared duration. The summed duration wins over mehd, whose
// disagreement shows in the Duration cell's tooltip.
class TrackTableModel : public QAbstractTableModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")

 public:
  enum Column : int {
    ColId = 0,
    ColHandler,
    ColCodec,
    ColSize,
    ColTimescale,
    ColDuration,
    ColSamples,
    ColBitrate,
    ColLanguage,
    ColumnCount
  };
  Q_ENUM(Column)
  enum Role : int { TrakOffsetRole = Qt::UserRole + 1, TrackIndexRole };
  Q_ENUM(Role)

  explicit TrackTableModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}
  // The tracks of this tree (nullptr clears, totals too); the snapshot is kept alive.
  void setTree(std::shared_ptr<const ContainerTreeSnapshot> snapshot);
  // The sums over every sample of track `track_index` (TrackInfo.index).
  void setTotals(int track_index, const SampleTotals& totals);

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 private:
  [[nodiscard]] const fb::TrackInfo* track(int row) const;
  [[nodiscard]] QVariant fragmented_cell(const fb::TrackInfo& t, int column, int role) const;
  // mehd.fragment_duration in the movie timescale, when the tree has decoded moov/mvex/mehd.
  [[nodiscard]] std::optional<std::uint64_t> mehd() const;
  std::shared_ptr<const ContainerTreeSnapshot> snapshot_;
  std::map<int, SampleTotals> totals_;
};

// Fragments tab: one row per moof of the chosen track.
class FragmentModel : public QAbstractTableModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")
  // The track whose fragments are shown (-1 none); "loading" while the job runs.
  Q_PROPERTY(int track READ track NOTIFY loaded)
  Q_PROPERTY(bool loading READ loading NOTIFY loaded)

 public:
  enum Column : int { ColIndex = 0, ColSequence, ColBaseDecodeTime, ColSamples, ColBytes, ColOffset, ColumnCount };
  Q_ENUM(Column)
  enum Role : int { MoofOffsetRole = Qt::UserRole + 1, BaseDecodeTimeRole };
  Q_ENUM(Role)

  explicit FragmentModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}
  void setLoading(int track);
  // The FragmentTimeline of `track` (empty or unverifiable bytes clear the rows).
  void setTimeline(int track, std::vector<std::uint8_t> bytes);

  [[nodiscard]] int track() const noexcept { return track_; }
  [[nodiscard]] bool loading() const noexcept { return loading_; }
  // The base decode time of row `row`: the track's traf tfdt, or the computed start when it has none.
  [[nodiscard]] std::uint64_t base_decode_time(int row) const;

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void loaded();

 private:
  [[nodiscard]] const fb::FragmentInfo* fragment(int row) const;
  [[nodiscard]] const fb::TrafInfo* traf(const fb::FragmentInfo& f) const;
  std::vector<std::uint8_t> bytes_;
  const fb::FragmentTimeline* timeline_ = nullptr;
  int track_ = -1;
  bool loading_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_FRAGMENT_MODEL_H
