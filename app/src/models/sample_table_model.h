// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Samples tab of the Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460e): one row per sample of one
// track, over the verified SampleTable FlatBuffer of ovt_container_sample_table (the moov samples, then every
// fragment's in file order). The table is a structure of arrays, so a row is a handful of vector reads and the
// TableView stays virtualised however many samples the track has. A row click selects the sample (Hex, Unit list).
// SampleTotals is the same table summed for the Tracks tab (#1466).

#ifndef OVT_APP_MODELS_SAMPLE_TABLE_MODEL_H
#define OVT_APP_MODELS_SAMPLE_TABLE_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractTableModel>
#include <QString>

#include <cstdint>
#include <vector>

#include "ovt_container_generated.h"

namespace ovt::app {

// The sums over every sample of a track (#1466): sample count, duration and bytes, plus the longest single sample
// duration, which is the tolerance for comparing with mehd. All durations are in the track's timescale.
struct SampleTotals {
  std::uint64_t samples = 0;
  std::uint64_t duration = 0;
  std::uint64_t bytes = 0;
  std::uint32_t longest_sample = 0;
};
// The totals of a SampleTable buffer; false when the bytes do not verify.
[[nodiscard]] bool sum_samples(const std::vector<std::uint8_t>& bytes, SampleTotals& out);

class SampleTableModel : public QAbstractTableModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")
  // The track whose samples are shown (-1 none); "loading" while the job runs.
  Q_PROPERTY(int track READ track NOTIFY loaded)
  Q_PROPERTY(bool loading READ loading NOTIFY loaded)

 public:
  enum Column : int {
    ColIndex = 0,
    ColOffset,
    ColSize,
    ColDts,
    ColCts,
    ColDuration,
    ColSync,
    ColChunk,
    ColDescription,
    ColumnCount
  };
  Q_ENUM(Column)
  enum Role : int { SampleIndexRole = Qt::UserRole + 1, OffsetRole, SizeRole };
  Q_ENUM(Role)

  explicit SampleTableModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}
  void setLoading(int track);
  // The SampleTable of `track` (empty or unverifiable bytes clear the rows).
  void setTable(int track, std::vector<std::uint8_t> bytes);

  [[nodiscard]] int track() const noexcept { return track_; }
  [[nodiscard]] bool loading() const noexcept { return loading_; }

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void loaded();

 private:
  std::vector<std::uint8_t> bytes_;
  const fb::SampleTable* table_ = nullptr;
  int rows_ = 0;  // the shortest of the per-sample vectors the columns read, so a short vector never reads past its end
  int track_ = -1;
  bool loading_ = false;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SAMPLE_TABLE_MODEL_H
