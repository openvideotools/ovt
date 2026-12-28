// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Copy-with-overrides of FlatBuffers tables through the embedded model schema (reflection), used by the analysis
// Session to patch a plugin's FrameAnalysis (chapter 7 §7.5.3 A0/A6) without the object API: every field the
// schema knows, including fields appended later (additive schema rule), is copied unless it is overridden.
// The copy is laid out as the canonical form of chapter 6 §6.9 rule V-032 (what the flatc object API `Pack` writes,
// see core/src/model/canonical.cpp): children are created in field-id order, depth first, an empty non-required
// string or vector is left out, and the table adds its fields in passes of 8, 4, 2 and 1 bytes, each in reverse
// field-id order, skipping scalars equal to their default. So a copy of a canonical buffer is byte-identical to it,
// a copy of a copy is byte-identical to the copy, and the Session's delivered bytes are what canonicalize()
// returns for them (#1796). Struct padding is zeroed. Nested buffers (`[ubyte]` fields with a `_type` sibling, and
// the fixed palette tables) are copied as they are: SPEC-ASSUMPTION(#1803), their canonical form is the plugin's
// duty, checked by the conformance suite, and V-032 names the nested buffer when one is not canonical.
// Internal to libovt-core.

#ifndef OVT_SRC_ANALYSIS_FB_REWRITE_HPP
#define OVT_SRC_ANALYSIS_FB_REWRITE_HPP

#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/reflection.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace ovt::analysis::detail {

struct FieldOverrides {
  // A string, vector or sub-table replacing the named field: built into the builder when the field's turn comes in
  // the canonical child order (#1796), so it must not be built beforehand. 0 leaves the field out.
  using Child = std::function<flatbuffers::uoffset_t(flatbuffers::FlatBufferBuilder&)>;
  std::map<std::string, Child, std::less<>> offsets;
  std::map<std::string, int64_t, std::less<>> scalars;               // integer and bool fields
  std::map<std::string, std::vector<uint8_t>, std::less<>> structs;  // inline structs, wire layout

  template <class S>
  void set_struct(const std::string& name, const S& value) {
    std::vector<uint8_t> bytes(sizeof(S));
    std::memcpy(bytes.data(), &value, sizeof(S));
    structs[name] = std::move(bytes);
  }
};

// The model schema (ovt_model.fbs) from the embedded .bfbs. Throws std::runtime_error when it is missing.
[[nodiscard]] const reflection::Schema& model_schema();
// The object `qualified` ("ovt.fb.FrameInfo") of the model schema. Throws std::runtime_error when unknown.
[[nodiscard]] const reflection::Object& model_object(std::string_view qualified);

// Writes a copy of `table` (of type `object`; null = an empty table) into `fbb`, with `overrides` replacing the
// named fields, and returns its offset. Must not be called while another table is being built in `fbb`.
// Throws std::runtime_error for a union field (none exist in the model schema).
[[nodiscard]] flatbuffers::uoffset_t copy_table_with(flatbuffers::FlatBufferBuilder& fbb,
                                                     const reflection::Object& object, const flatbuffers::Table* table,
                                                     const FieldOverrides& overrides);

}  // namespace ovt::analysis::detail

#endif  // OVT_SRC_ANALYSIS_FB_REWRITE_HPP
