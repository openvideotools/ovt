// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "copy_as_json.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QVariant>

#include <flatbuffers/minireflect.h>

namespace ovt::app {

QString fb_table_json(const void* table, const flatbuffers::TypeTable* type) {
  if (table == nullptr || type == nullptr) {
    return {};
  }
  flatbuffers::ToStringVisitor visitor("\n", true, "  ");
  flatbuffers::IterateObject(static_cast<const std::uint8_t*>(table), type, &visitor);
  return QString::fromStdString(visitor.s);
}

bool is_json_record(const QString& text) {
  QJsonParseError error;
  const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &error);
  return error.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray());
}

QString row_json(const QAbstractItemModel* model, int row) {
  if (model == nullptr || row < 0 || row >= model->rowCount()) {
    return {};
  }
  const QModelIndex first = model->index(row, 0);
  if (!first.isValid()) {
    return {};
  }
  QJsonObject record;
  const auto names = model->roleNames();
  for (auto it = names.constBegin(); it != names.constEnd(); ++it) {
    const QVariant value = first.data(it.key());
    if (value.isValid()) {
      record.insert(QString::fromUtf8(it.value()), QJsonValue::fromVariant(value));
    }
  }
  if (model->columnCount() > 1) {
    QJsonArray columns;
    for (int c = 0; c < model->columnCount(); ++c) {
      columns.push_back(QJsonValue::fromVariant(model->index(row, c).data(Qt::DisplayRole)));
    }
    record.insert(QStringLiteral("columns"), columns);
  }
  return QString::fromUtf8(QJsonDocument(record).toJson(QJsonDocument::Indented));
}

QString wrap_record(const QString& panel, const QString& record_json, const QVariantMap& projection) {
  if (projection.isEmpty()) {
    return record_json;
  }
  QJsonObject out;
  out.insert(QStringLiteral("panel"), panel);
  out.insert(QStringLiteral("projection"), QJsonObject::fromVariantMap(projection));
  if (!record_json.isEmpty()) {
    const QJsonDocument record = QJsonDocument::fromJson(record_json.toUtf8());
    out.insert(QStringLiteral("record"), record.isArray() ? QJsonValue(record.array()) : QJsonValue(record.object()));
  }
  return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Indented));
}

bool copy_json_to_clipboard(const QString& json) {
  if (!is_json_record(json)) {
    return false;
  }
  QClipboard* clipboard = QGuiApplication::clipboard();
  if (clipboard == nullptr) {
    return false;
  }
  clipboard->setText(json);
  return true;
}

CopyAsJson::CopyAsJson(QObject* parent) : QObject(parent) {}

void CopyAsJson::clearError() {
  if (!last_error_.isEmpty()) {
    last_error_.clear();
    Q_EMIT errorChanged();
  }
}

bool CopyAsJson::publish(const QString& panel, const QString& json) {
  if (!copy_json_to_clipboard(json)) {
    last_error_ = json.isEmpty() ? tr("There is nothing to copy as JSON here.")
                                 : tr("The record is not valid JSON (a NaN or infinite number?); nothing was copied.");
    Q_EMIT errorChanged();
    return false;
  }
  clearError();
  last_json_ = json;
  last_panel_ = panel;
  Q_EMIT copied(panel, json);
  return true;
}

bool CopyAsJson::copyRecord(const QString& panel, const QString& recordJson, const QVariantMap& projection) {
  return publish(panel, wrap_record(panel, recordJson, projection));
}

bool CopyAsJson::copyRow(const QString& panel, QObject* model, int row, const QVariantMap& projection) {
  return publish(panel, wrap_record(panel, rowJson(model, row), projection));
}

bool CopyAsJson::copyProjection(const QString& panel, const QVariantMap& projection) {
  return publish(panel, wrap_record(panel, {}, projection));
}

QString CopyAsJson::rowJson(QObject* model, int row) const {
  return row_json(qobject_cast<const QAbstractItemModel*>(model), row);
}

}  // namespace ovt::app
