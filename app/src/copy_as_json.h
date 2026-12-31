// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copy as JSON in every panel (chapter 11 §11.3 common rule (f), WI-2.488c): Ctrl+Shift+C / Edit ▸ Copy as JSON puts
// the focused record of the focused panel on the clipboard as JSON. The record's text comes from the panel's model (a
// FlatBuffers table through its type table, the same visitor as `syntax_subtree_json`, or the model's own JSON); this
// file only wraps it and checks that what reaches the clipboard parses.
//
//   record only        the record's JSON as it is (a syntax subtree, a box, a unit, a frame, a stream summary).
//   record + projection (§11.3 WI-2.488c pitfall) a panel whose rows are projections of a record (Statistics bins,
//                      timeline points, histogram bins) copies {"panel", "projection": {…}, "record": {…}}: the
//                      nearest whole record plus the projection fields.
//   projection only    a panel without a record of its own (Legend, Display capabilities): {"panel", "projection"}.
//
// CopyAsJson is the QML singleton `CopyAsJson`; the free functions are what the tests call.

#ifndef OVT_APP_COPY_AS_JSON_H
#define OVT_APP_COPY_AS_JSON_H

#include <QtQml/qqmlregistration.h>
#include <QAbstractItemModel>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <flatbuffers/flatbuffers.h>

namespace flatbuffers {
struct TypeTable;
}  // namespace flatbuffers

namespace ovt::app {

// The JSON text of a FlatBuffers table through its type table (pretty, quoted names, as `syntax_subtree_json`); empty
// for a null table.
[[nodiscard]] QString fb_table_json(const void* table, const flatbuffers::TypeTable* type);

// The same for a table built through the object API (a record a model assembles, e.g. a Diagnostic from a row).
template <class Table>
[[nodiscard]] QString fb_native_json(const typename Table::NativeTableType& native,
                                     const flatbuffers::TypeTable* type) {
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(Table::Pack(fbb, &native));
  return fb_table_json(flatbuffers::GetRoot<Table>(fbb.GetBufferPointer()), type);
}

// True when `text` is one JSON object or array.
[[nodiscard]] bool is_json_record(const QString& text);

// The record of row `row` of `model` as a JSON object: every role name → the row's data for that role, the display
// text under "display" and, for a table, one entry per column under "columns". Empty for a row out of range.
[[nodiscard]] QString row_json(const QAbstractItemModel* model, int row);

// Wraps `record_json` (may be empty) and `projection` (may be empty) as described above; empty when both are empty.
[[nodiscard]] QString wrap_record(const QString& panel, const QString& record_json, const QVariantMap& projection);

// Puts `json` on the clipboard when it is_json_record(); false (the clipboard is untouched) otherwise.
bool copy_json_to_clipboard(const QString& json);

class CopyAsJson : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_SINGLETON
  // The last text copied and the panel it came from (tests and the status line read them).
  Q_PROPERTY(QString lastJson READ last_json NOTIFY copied)
  Q_PROPERTY(QString lastPanel READ last_panel NOTIFY copied)
  // Why the last copy put nothing on the clipboard ("" after a copy that worked or clearError()).
  Q_PROPERTY(QString lastError READ last_error NOTIFY errorChanged)

 public:
  explicit CopyAsJson(QObject* parent = nullptr);

  // Copies a record (and a projection) of `panel`; false when there is nothing to copy (nothing reaches the clipboard).
  Q_INVOKABLE bool copyRecord(const QString& panel, const QString& recordJson, const QVariantMap& projection = {});
  // Copies row `row` of `model` as the record.
  Q_INVOKABLE bool copyRow(const QString& panel, QObject* model, int row, const QVariantMap& projection = {});
  // Copies only a projection.
  Q_INVOKABLE bool copyProjection(const QString& panel, const QVariantMap& projection);
  // The text of the row, for QML that wants to wrap it itself.
  [[nodiscard]] Q_INVOKABLE static QString rowJson(QObject* model, int row);

  [[nodiscard]] QString last_json() const { return last_json_; }
  [[nodiscard]] QString last_panel() const { return last_panel_; }
  [[nodiscard]] QString last_error() const { return last_error_; }
  Q_INVOKABLE void clearError();

 Q_SIGNALS:
  void copied(const QString& panel, const QString& json);
  void errorChanged();

 private:
  bool publish(const QString& panel, const QString& json);

  QString last_json_;
  QString last_panel_;
  QString last_error_;
};

}  // namespace ovt::app

#endif  // OVT_APP_COPY_AS_JSON_H
