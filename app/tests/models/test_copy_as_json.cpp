// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copy as JSON (chapter 11 §11.3 common rule (f), WI-2.488c): the helper that wraps a panel's record and projection,
// and the records the models hand it (the StreamIndex `Unit` and `FrameInfo` tables through their type tables). The
// per-panel part of acceptance test 1 (every panel's Ctrl+Shift+C reaches the clipboard as JSON) is
// app/tests/qml/tst_copy_as_json.qml; the clipboard needs a GUI application, which these model tests do not have.

#include <catch2/catch_test_macros.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardItemModel>
#include <QString>

#include <flatbuffers/reflection_generated.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "copy_as_json.h"
#include "fb_reflection.h"
#include "models/stream_index_adapter.h"
#include "models/stream_index_model.h"
#include "models/unit_list_model.h"
#include "ovt_model_generated.h"
#include "qt_test_app.h"

namespace {

using namespace ovt::app;  // NOLINT(google-build-using-namespace): test file

std::vector<std::uint8_t> build_index() {
  ovt::fb::StreamIndexT index;
  index.codec = ovt::fb::Codec::H264;
  index.schema_version = 1;
  index.display_order = {0, 1};
  for (int f = 0; f < 2; ++f) {
    auto fi = std::make_unique<ovt::fb::FrameInfoT>();
    fi->id = std::make_unique<ovt::fb::FrameId>(f, f);
    fi->is_rap = f == 0;
    fi->shown = true;
    index.frames.push_back(std::move(fi));
  }
  std::uint64_t offset = 0;
  for (std::uint32_t i = 0; i < 3; ++i) {
    auto u = std::make_unique<ovt::fb::UnitT>();
    u->index = i;
    u->prefix_span = std::make_unique<ovt::fb::ByteSpan>(offset, 4);
    u->file_span = std::make_unique<ovt::fb::ByteSpan>(offset + 4, 20);
    offset += 24;
    u->type = i == 0 ? 7 : 5;
    u->type_name = i == 0 ? "SPS" : "SLICE_IDR";
    if (i > 0) {
      u->frame = std::make_unique<ovt::fb::FrameId>(static_cast<int>(i) - 1, static_cast<int>(i) - 1);
    }
    index.units.push_back(std::move(u));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, &index));
  const auto bytes = fbb.GetBufferSpan();
  return {bytes.begin(), bytes.end()};
}

QJsonObject parse_object(const QString& text) {
  QJsonParseError error;
  const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &error);
  INFO(text.toStdString());
  REQUIRE(error.error == QJsonParseError::NoError);
  REQUIRE(doc.isObject());
  return doc.object();
}

// Every key of `record` is a field of the schema table `table` (the record round-trips through its schema: nothing
// the model prints is missing from the .bfbs, nothing is invented).
void check_keys_in_schema(const QJsonObject& record, const char* table) {
  const reflection::Schema* schema = ovt::app::fbr::model_schema();
  REQUIRE(schema != nullptr);
  const reflection::Object* object = schema->objects()->LookupByKey(table);
  REQUIRE(object != nullptr);
  for (auto it = record.begin(); it != record.end(); ++it) {
    INFO(table << "." << it.key().toStdString());
    CHECK(object->fields()->LookupByKey(it.key().toUtf8().constData()) != nullptr);
  }
}

}  // namespace

TEST_CASE("a unit and a frame of the StreamIndex copy as JSON of their schema tables", "[app][copyjson][fast]") {
  ovt::app::testing::qt_app();
  StreamIndexModel model;
  model.setIndex(StreamIndexHandle::adopt(build_index()));
  REQUIRE(model.frame_count() == 2);

  const QJsonObject unit = parse_object(model.unitJson(1));
  CHECK(unit.value(QStringLiteral("type_name")).toString() == QStringLiteral("SLICE_IDR"));
  CHECK(unit.value(QStringLiteral("index")).toInt() == 1);
  check_keys_in_schema(unit, "ovt.fb.Unit");

  const QJsonObject frame = parse_object(model.frameJson(0));
  CHECK(frame.value(QStringLiteral("is_rap")).toBool());
  check_keys_in_schema(frame, "ovt.fb.FrameInfo");

  CHECK(model.unitJson(3).isEmpty());
  CHECK(model.unitJson(-1).isEmpty());
  CHECK(model.frameJson(2).isEmpty());
}

TEST_CASE("the unit list copies the row's Unit record, in the row order of the view", "[app][copyjson][fast]") {
  ovt::app::testing::qt_app();
  UnitListModel units;
  units.setHandle(StreamIndexHandle::adopt(build_index()));
  REQUIRE(units.rowCount() == 3);
  units.toggleSort(UnitListModel::ColNumber);  // descending: row 0 shows unit 2
  const QJsonObject row0 = parse_object(units.rowJson(0));
  CHECK(row0.value(QStringLiteral("index")).toInt() == 2);
  check_keys_in_schema(row0, "ovt.fb.Unit");
  CHECK(units.rowJson(3).isEmpty());
}

TEST_CASE("wrap_record keeps a whole record as it is and adds the projection beside it", "[app][copyjson][fast]") {
  const QString record = QStringLiteral("{\"index\": 4}");

  // A whole record: verbatim.
  CHECK(wrap_record(QStringLiteral("units"), record, {}) == record);

  // Statistics bins, timeline points: the nearest whole record plus the projection fields.
  const QJsonObject wrapped =
      parse_object(wrap_record(QStringLiteral("statistics"), record,
                               {{QStringLiteral("scope"), 1}, {QStringLiteral("rows"), QVariantList{7, 8}}}));
  CHECK(wrapped.value(QStringLiteral("panel")).toString() == QStringLiteral("statistics"));
  CHECK(wrapped.value(QStringLiteral("record")).toObject().value(QStringLiteral("index")).toInt() == 4);
  CHECK(wrapped.value(QStringLiteral("projection")).toObject().value(QStringLiteral("scope")).toInt() == 1);
  CHECK(wrapped.value(QStringLiteral("projection")).toObject().value(QStringLiteral("rows")).toArray().size() == 2);

  // A panel without a record of its own: the projection only.
  const QJsonObject only = parse_object(wrap_record(QStringLiteral("legend"), {}, {{QStringLiteral("mode"), 3}}));
  CHECK_FALSE(only.contains(QStringLiteral("record")));
  CHECK(only.value(QStringLiteral("projection")).toObject().value(QStringLiteral("mode")).toInt() == 3);

  // Nothing at all: nothing to copy.
  CHECK(wrap_record(QStringLiteral("legend"), {}, {}).isEmpty());
}

TEST_CASE("only JSON objects and arrays are accepted for the clipboard", "[app][copyjson][fast]") {
  CHECK(is_json_record(QStringLiteral("{\"a\": 1}")));
  CHECK(is_json_record(QStringLiteral("[1, 2]")));
  CHECK_FALSE(is_json_record(QString()));
  CHECK_FALSE(is_json_record(QStringLiteral("not json")));
  CHECK_FALSE(is_json_record(QStringLiteral("42")));
  CHECK_FALSE(is_json_record(QStringLiteral("{\"a\": ")));
}

TEST_CASE("row_json turns a model row into an object of its roles and columns", "[app][copyjson][fast]") {
  ovt::app::testing::qt_app();
  QStandardItemModel model(2, 2);
  model.setItemRoleNames({{Qt::DisplayRole, "display"}, {Qt::UserRole, "code"}});
  for (int r = 0; r < 2; ++r) {
    for (int c = 0; c < 2; ++c) {
      auto* item = new QStandardItem(QStringLiteral("r%1c%2").arg(r).arg(c));
      item->setData(QStringLiteral("CODE-%1").arg(r), Qt::UserRole);
      model.setItem(r, c, item);
    }
  }
  const QJsonObject row = parse_object(row_json(&model, 1));
  CHECK(row.value(QStringLiteral("display")).toString() == QStringLiteral("r1c0"));
  CHECK(row.value(QStringLiteral("code")).toString() == QStringLiteral("CODE-1"));
  CHECK(row.value(QStringLiteral("columns")).toArray().size() == 2);
  CHECK(row_json(&model, 2).isEmpty());
  CHECK(row_json(&model, -1).isEmpty());
  CHECK(row_json(nullptr, 0).isEmpty());
}
