// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Edit list tab of the Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460g): one row per segment of one
// track's resolved presentation timeline, over the verified EditList FlatBuffer of ovt_container_edit_list (chapter 08
// §8.4.2), with the derived "skips N samples" of each normal segment. The skip counts need every sample's composition
// time, so edit_list_skips() runs in the loading job beside the core call, never on the GUI thread.

#ifndef OVT_APP_MODELS_EDIT_LIST_MODEL_H
#define OVT_APP_MODELS_EDIT_LIST_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractTableModel>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <vector>

#include "ovt_container_generated.h"

namespace ovt::app {

// The samples a normal segment leaves out of the presentation (§11.3.7 "derived 'skips N samples'"): `before` counts
// the samples whose composition time lies between the end of the previous normal or dwell segment (the start of the
// media for the first) and the segment's first sample, `after` (last normal segment only) the samples composed after
// its last sample. Both are 0 for the other kinds. A dwell after the last normal segment is not subtracted from
// `after`. SPEC-ASSUMPTION(#1590): §11.3.7 names "skips N samples" without defining it; this is the reading proposed
// there.
struct SegmentSkips {
  std::uint64_t before = 0;
  std::uint64_t after = 0;
};
// One entry per segment of the EditList buffer `edit_list`, counted over the composition times of the SampleTable
// buffer `samples`; empty when either does not verify.
[[nodiscard]] std::vector<SegmentSkips> edit_list_skips(const std::vector<std::uint8_t>& edit_list,
                                                        const std::vector<std::uint8_t>& samples);

class EditListModel : public QAbstractTableModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")
  // The track whose edit list is shown (-1 none); "loading" while the job runs.
  Q_PROPERTY(int track READ track NOTIFY loaded)
  Q_PROPERTY(bool loading READ loading NOTIFY loaded)
  // False when the track has no elst: the one row is the implicit edit of §8.4.2 step 1.
  Q_PROPERTY(bool present READ present NOTIFY loaded)
  // The lines above the table: total presentation duration, the implied start offset, the CTS compensation.
  Q_PROPERTY(QString summary READ summary NOTIFY loaded)
  // The EditList's own findings (CNT-30xx), "code: message" each.
  Q_PROPERTY(QStringList findings READ findings NOTIFY loaded)

 public:
  enum Column : int {
    ColSegment = 0,
    ColKind,
    ColMediaTime,
    ColDuration,
    ColRate,
    ColPresentation,
    ColSamples,
    ColSkips,
    ColumnCount
  };
  Q_ENUM(Column)
  enum Role : int { FirstSampleRole = Qt::UserRole + 1, LastSampleRole };
  Q_ENUM(Role)

  explicit EditListModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}
  void setLoading(int track);
  // The EditList of `track` with its skip counts (one per segment, or empty); unverifiable bytes clear the rows.
  void setList(int track, std::vector<std::uint8_t> bytes, std::vector<SegmentSkips> skips = {}, bool present = true);

  [[nodiscard]] int track() const noexcept { return track_; }
  [[nodiscard]] bool loading() const noexcept { return loading_; }
  [[nodiscard]] bool present() const noexcept { return present_; }
  [[nodiscard]] QString summary() const;
  [[nodiscard]] QStringList findings() const;

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void loaded();

 private:
  [[nodiscard]] QString skips_text(int row) const;

  std::vector<std::uint8_t> bytes_;
  const fb::EditList* list_ = nullptr;
  std::vector<SegmentSkips> skips_;
  int rows_ = 0;
  int track_ = -1;
  bool loading_ = false;
  bool present_ = true;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_EDIT_LIST_MODEL_H
