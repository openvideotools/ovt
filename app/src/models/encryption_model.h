// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Encryption tab of the Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460d): the track-level summary of
// one track's EncryptionInfo (ovt_container_encryption): scheme, default KID / IV / pattern, then one group per pssh
// box (system, version, KIDs, data size) and the core's findings. The model only displays what the core decoded; a row
// with a box offset makes that box current when clicked.

#ifndef OVT_APP_MODELS_ENCRYPTION_MODEL_H
#define OVT_APP_MODELS_ENCRYPTION_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractListModel>
#include <QString>

#include <cstdint>
#include <vector>

#include "ovt_container_generated.h"

namespace ovt::app {

class EncryptionModel : public QAbstractListModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")
  // The track shown (-1 none); "loading" while the job runs; "encrypted" when the track has a protection scheme.
  Q_PROPERTY(int track READ track NOTIFY loaded)
  Q_PROPERTY(bool loading READ loading NOTIFY loaded)
  Q_PROPERTY(bool encrypted READ encrypted NOTIFY loaded)

 public:
  enum Role : int { ItemRole = Qt::UserRole + 1, ValueRole, GroupRole, BoxOffsetRole, WarningRole };
  Q_ENUM(Role)

  struct Row {
    QString group;  // "Scheme", "pssh 1 (moov)", "Findings"
    QString item;
    QString value;
    qlonglong box_offset = -1;
    bool warning = false;
  };

  explicit EncryptionModel(QObject* parent = nullptr) : QAbstractListModel(parent) {}
  void setLoading(int track);
  // The EncryptionInfo FlatBuffer of `track` (empty or unverifiable bytes clear the rows).
  void setInfo(int track, const std::vector<std::uint8_t>& bytes);

  [[nodiscard]] int track() const noexcept { return track_; }
  [[nodiscard]] bool loading() const noexcept { return loading_; }
  [[nodiscard]] bool encrypted() const noexcept { return encrypted_; }
  // The value of the first row named `item` in `group` ("" when there is none); for the tests.
  [[nodiscard]] Q_INVOKABLE QString value(const QString& group, const QString& item) const;
  [[nodiscard]] const std::vector<Row>& rows() const noexcept { return rows_; }

  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

 Q_SIGNALS:
  void loaded();

 private:
  void add_scheme(const fb::EncryptionInfo& info);
  void add_pssh(const fb::PsshInfo& p, int number);
  std::vector<Row> rows_;
  int track_ = -1;
  bool loading_ = false;
  bool encrypted_ = false;
};

// 16 bytes as a UUID ("edef8ba9-79d6-4ace-a3c8-27dcd51d21ed"); other lengths as plain lower-case hex.
[[nodiscard]] QString uuid_text(const std::uint8_t* data, std::size_t size);

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_ENCRYPTION_MODEL_H
