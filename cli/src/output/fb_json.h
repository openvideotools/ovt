// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A streaming, reflection-based JSON printer for tables of ovt_container.fbs and ovt_model.fbs (chapter 12 §12.1.4,
// chapter 06 §6.8.1), used by `ovt probe -f json` (WI-1.503) and `ovt index -f json` (WI-1.505). It writes through
// JsonWriter, so `--expand all` on a file with hundreds of thousands of boxes, or `--with-units` on a 1-hour stream,
// never builds a DOM or one big string.
// SPEC-ASSUMPTION(#100): stands in for ovt_fb_to_json (§12.3.8), which no C entry point exports yet; the rules are
// those of ovt::model::to_json (every scalar written, enums as names, hash-like [ubyte] fields as hex, integers
// beyond ±2^53 as strings, a nested-buffer [ubyte] field whose sibling string `X_type` names a table of the schema
// replaced in place by that table's object).

#ifndef OVT_CLI_OUTPUT_FB_JSON_H
#define OVT_CLI_OUTPUT_FB_JSON_H

#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection.h>

#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>

#include "output/json_writer.h"

namespace ovt::fb {
struct BoxNode;
}  // namespace ovt::fb

namespace ovt::cli {

// What of a BoxNode is written: its `fields`, and its `children`. `depth` is 1 for a top-level box.
struct BoxShow {
  bool fields = true;
  bool children = true;
};
using BoxFilter = std::function<BoxShow(const fb::BoxNode& box, int depth)>;
// Whether field `field` of a table of type `type` (full name, e.g. "ovt.fb.Unit") is written. Empty = all fields.
using FieldFilter = std::function<bool(std::string_view type, std::string_view field)>;

// The embedded binary schema a printer walks.
enum class FbSchema : std::uint8_t { Container, Model };

class FbJson {
 public:
  // `boxes` applies to ovt.fb.BoxNode tables; either filter may be empty (everything is written).
  explicit FbJson(FbSchema schema, BoxFilter boxes = {}, FieldFilter fields = {});

  // Writes the table at `table` (a root or nested table of type `type`, e.g. "ovt.fb.TrackInfo") as one JSON object.
  // `box_depth` is the depth of `table` when it is a BoxNode. Throws std::invalid_argument for an unknown type.
  void write(JsonWriter& w, const void* table, std::string_view type, int box_depth = 1,
             const std::function<void(JsonWriter&)>& tail = {}) const;

  // Convenience for a finished buffer whose root is `type`. `tail`, when set, writes extra keys before the root object
  // closes (the CLI-only `bitrate` of `ovt probe`).
  void write_root(JsonWriter& w, const std::uint8_t* buf, std::string_view type,
                  const std::function<void(JsonWriter&)>& tail = {}) const;

 private:
  void write_field(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f, int box_depth) const;
  void write_vector(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f, int box_depth) const;
  // A nested FlatBuffer in [ubyte] field `f`, written as its table; false when it is not one (written as numbers).
  bool write_nested(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f) const;
  void scalar(JsonWriter& w, reflection::BaseType t, int index, std::int64_t i, double d) const;
  void write_struct(JsonWriter& w, const reflection::Object& so, const flatbuffers::Struct& st) const;

  const reflection::Schema* schema_;
  BoxFilter filter_;
  FieldFilter fields_;
};

// The ovt_container.fbs printer of `ovt probe`.
class ContainerJson : public FbJson {
 public:
  explicit ContainerJson(BoxFilter filter = {}) : FbJson(FbSchema::Container, std::move(filter)) {}
};

}  // namespace ovt::cli

#endif  // OVT_CLI_OUTPUT_FB_JSON_H
