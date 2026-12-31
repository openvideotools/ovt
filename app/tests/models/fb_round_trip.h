// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Round-trips through the record's schema" (WI-2.488c, AT1): the JSON a panel copies is parsed back with a
// flatbuffers::Parser loaded with the embedded .bfbs (root type = the table), and the table it builds is the one that
// was copied (the object API's operator==).

#ifndef OVT_APP_TESTS_MODELS_FB_ROUND_TRIP_H
#define OVT_APP_TESTS_MODELS_FB_ROUND_TRIP_H

#include <catch2/catch_test_macros.hpp>

#include <QString>

#include <flatbuffers/idl.h>

#include <memory>

#include "ovt/cxx/model/schema_id.hpp"

namespace ovt::app::testing {

// The table of `json` as the schema `id` reads it; the test fails when the JSON does not parse as `root`.
template <class Table>
std::unique_ptr<typename Table::NativeTableType> parse_back(const QString& json, ovt::model::SchemaId id,
                                                            const char* root) {
  flatbuffers::Parser parser;
  const auto schema = ovt::model::bfbs(id);
  REQUIRE(schema.size() > 8);
  REQUIRE(parser.Deserialize(schema.data(), schema.size()));
  REQUIRE(parser.SetRootType(root));
  INFO(json.toStdString());
  REQUIRE(parser.ParseJson(json.toStdString().c_str()));
  return std::unique_ptr<typename Table::NativeTableType>(
      flatbuffers::GetRoot<Table>(parser.builder_.GetBufferPointer())->UnPack());
}

}  // namespace ovt::app::testing

#endif  // OVT_APP_TESTS_MODELS_FB_ROUND_TRIP_H
