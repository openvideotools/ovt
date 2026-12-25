// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// FieldTableModel (chapter 11 §11.3.7; WI-1.460b): the Field table beside the Boxes tree. The decoded fields of one
// box (`BoxNode.fields`) as a tree (nested structures and array entries are children) with the columns Field ·
// Value · Bits · Spec. Values are formatted from the Field kind, followed by the derived text the core puts in
// `svalue` of non-string fields (a date, "60.0 s", an enum or flag name; #415). Bits are "offset:length" relative to
// the box's first byte, as Field.span is. A click selects the field as a container field
// (Selection.setContainerField), so Hex highlights its bits at file offset BoxNode.file_span.offset + bit_offset / 8.

#ifndef OVT_APP_MODELS_FIELD_TABLE_MODEL_H
#define OVT_APP_MODELS_FIELD_TABLE_MODEL_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractItemModel>
#include <QPointer>
#include <QString>

#include <memory>
#include <vector>

#include "models/selection_model.h"
#include "ovt_container_generated.h"

namespace ovt::app {

struct ContainerTreeSnapshot;

// The value text of a field: numbers in decimal with digit grouping and the derived `svalue` in parentheses
// ("5,400,000 (60.000 s)"), fixed-point values as their `svalue`, bytes as hex (truncated after 16), strings as they
// are. Empty for a structure without a value.
[[nodiscard]] QString field_value_text(const fb::Field& field);

class FieldTableModel : public QAbstractItemModel {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("owned by ContainerTreeModel")
  Q_PROPERTY(SelectionModel* selection READ selection WRITE set_selection NOTIFY selectionChanged)
  Q_PROPERTY(int fieldCount READ field_count NOTIFY boxChanged)
  // The box path ("moov/mvhd"); "" when no box is shown.
  Q_PROPERTY(QString boxPath READ box_path NOTIFY boxChanged)
  // §11.3.7 States: the box has no decoded fields ("fields: not decoded (unknown box)" in the panel).
  Q_PROPERTY(bool undecoded READ undecoded NOTIFY boxChanged)

 public:
  enum Column : int { ColName = 0, ColValue, ColBits, ColSpec, ColumnCount };
  Q_ENUM(Column)

  enum Role : int {
    PathRole = Qt::UserRole + 1,  // full container path: box path + "/" + field names
    FileBitOffsetRole,            // bits from file start
    BitLengthRole,
    SpecRefRole,
  };
  Q_ENUM(Role)

  explicit FieldTableModel(QObject* parent = nullptr);
  ~FieldTableModel() override;
  FieldTableModel(const FieldTableModel&) = delete;
  FieldTableModel& operator=(const FieldTableModel&) = delete;
  FieldTableModel(FieldTableModel&&) = delete;
  FieldTableModel& operator=(FieldTableModel&&) = delete;

  [[nodiscard]] SelectionModel* selection() const { return selection_; }
  void set_selection(SelectionModel* selection);
  // Shows the fields of `box` (owned by `snapshot`, which the model keeps alive); nullptr clears.
  void setBox(std::shared_ptr<const ContainerTreeSnapshot> snapshot, const fb::BoxNode* box, const QString& path);

  [[nodiscard]] int field_count() const noexcept { return static_cast<int>(nodes_.size()); }
  [[nodiscard]] QString box_path() const { return box_path_; }
  [[nodiscard]] bool undecoded() const;

  [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QModelIndex parent(const QModelIndex& child) const override;
  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] bool hasChildren(const QModelIndex& parent = QModelIndex()) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  // Click: Selection.setContainerField(path, file bits). A field without a span selects nothing.
  Q_INVOKABLE void select(const QModelIndex& index, const QString& origin = QStringLiteral("container"));
  // Selects the field with this path relative to the box ("duration", "entries/entry[0]/segment_duration"); false when
  // absent.
  Q_INVOKABLE bool selectByName(const QString& relative_path, const QString& origin = QStringLiteral("container"));
  Q_INVOKABLE [[nodiscard]] QModelIndex indexOfPath(const QString& relative_path) const;

 Q_SIGNALS:
  void selectionChanged();
  void boxChanged();

 private:
  struct Node {
    const fb::Field* field = nullptr;
    int parent = -1;
    int row = 0;
    std::vector<int> children;
    QString relative;  // "entries/entry[0]/segment_duration"
  };
  void add_fields(int parent, const flatbuffers::Vector<flatbuffers::Offset<fb::Field>>* fields, const QString& prefix);
  [[nodiscard]] const std::vector<int>& children_of(int node) const;
  [[nodiscard]] static int node_of(const QModelIndex& index);

  QPointer<SelectionModel> selection_;
  std::shared_ptr<const ContainerTreeSnapshot> snapshot_;
  const fb::BoxNode* box_ = nullptr;
  QString box_path_;
  std::vector<Node> nodes_;
  std::vector<int> roots_;
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_FIELD_TABLE_MODEL_H
