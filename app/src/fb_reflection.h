// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reflection decode of the `Block.ext` tables (chapter 11 §11.3.9; WI-2.482). `Block.ext` is a nested FlatBuffer of
// the codec extension table named by `Block.ext_type` ("HevcCu", "Av1Block", ...). The table is read through the
// binary schema `ovt_model.bfbs` (WI-0.083), so a field added to the schema appears in the panel without a GUI change.
//
// The reader checks every offset against the buffer before it reads (the bytes come from a plugin through the core
// and the nested buffer is not part of the verifier pass over FrameAnalysis), and never throws: a damaged buffer
// yields the rows read so far and `ok == false`.
//
// SPEC-ASSUMPTION(#1032): the schema carries no per-field `spec_ref` attribute yet, so a row has a spec reference
// only when its field has a `spec_ref: "..."` attribute in the .bfbs; until the schema adds them, Explain stays
// disabled.

#ifndef OVT_APP_FB_REFLECTION_H
#define OVT_APP_FB_REFLECTION_H

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace reflection {
struct Schema;
struct Object;
}  // namespace reflection

namespace ovt::app::fbr {

struct Row {
  std::string name;       // schema field name, nested fields as "palette.field", vector entries as "name[i]"
  std::string value;      // decimal text; enum values "0 (PART_2Nx2N)"; "—" when the field is not signalled
  std::string value_hex;  // as `value` with integers in 0x form (same text for non-integers)
  std::string spec_ref;   // the field's `spec_ref` attribute; empty when none
  std::string doc;        // the schema doc comment (`///`), empty when none
  bool present = false;   // stored in the buffer (false: the schema default is shown)
};

struct Decoded {
  std::string table;  // "HevcCu"
  std::vector<Row> rows;
  bool ok = false;  // false: unknown table, damaged buffer or no schema (rows may still hold a prefix)
};

// The reflection schema of ovt_model.bfbs; nullptr when the build has none.
[[nodiscard]] const reflection::Schema* model_schema();

// Decodes the nested buffer `bytes` as the table `table_name` ("HevcCu" or "ovt.fb.HevcCu") of `schema`.
[[nodiscard]] Decoded decode_table(const reflection::Schema& schema, std::string_view table_name,
                                   std::span<const std::uint8_t> bytes);
// As above with the embedded model schema.
[[nodiscard]] Decoded decode_ext(std::string_view ext_type, std::span<const std::uint8_t> bytes);

}  // namespace ovt::app::fbr

#endif  // OVT_APP_FB_REFLECTION_H
