// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// See fb_rewrite.hpp. Repeats the layout of core/src/model/canonical.cpp (Canonicalizer::copy_table) with an
// override hook and without its verifier, budget and nested-buffer rebuild: the Session's input is a verified
// plugin buffer or a record it wrote itself.

#include "fb_rewrite.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include "ovt/cxx/model/schema_id.hpp"

namespace ovt::analysis::detail {
namespace {

using reflection::BaseType;

bool is_scalar(BaseType type) {
  return type >= BaseType::UType && type <= BaseType::Double;
}

const reflection::Object& object_of(const reflection::Schema& schema, const reflection::Field& field) {
  return *schema.objects()->Get(static_cast<flatbuffers::uoffset_t>(field.type()->index()));
}

bool is_struct_field(const reflection::Schema& schema, const reflection::Field& field) {
  return field.type()->base_type() == BaseType::Obj && object_of(schema, field).is_struct();
}

// Size class in the Pack add order: scalars by width, offsets and structs 4.
std::size_t add_size(const reflection::Field& field) {
  const BaseType type = field.type()->base_type();
  return is_scalar(type) ? flatbuffers::GetTypeSize(type) : sizeof(flatbuffers::uoffset_t);
}

// What the walker needs of one field, resolved once: the .bfbs stores fields sorted by name and every answer below
// costs reflection reads, and the walker visits block-level tables thousands of times per frame.
struct FieldPlan {
  const reflection::Field* field;
  std::size_t add_size;  // size class in the Pack add order
  bool scalar;
  bool is_struct;
  bool deprecated;
};

// The fields of every object of the model schema in field-id order.
const std::vector<FieldPlan>& fields_by_id(const reflection::Object& object) {
  static const std::unordered_map<const reflection::Object*, std::vector<FieldPlan>> kPlans = [] {
    const auto& schema = model_schema();
    std::unordered_map<const reflection::Object*, std::vector<FieldPlan>> plans;
    for (const auto* o : *schema.objects()) {
      auto& plan = plans[o];
      for (const auto* field : *o->fields()) {
        plan.push_back({field, add_size(*field), is_scalar(field->type()->base_type()), is_struct_field(schema, *field),
                        field->deprecated()});
      }
      std::ranges::sort(plan, {}, [](const FieldPlan& f) { return f.field->id(); });
    }
    return plans;
  }();
  return kPlans.at(&object);  // every caller resolves its Object from model_schema(): another instance throws
}

// Marks the bytes of `st` that hold a field (0xFF) in `mask`; the rest is padding.
// NOLINTNEXTLINE(misc-no-recursion): bounded by the schema's struct nesting
void mark_struct_fields(const reflection::Schema& schema, const reflection::Object& st, std::span<uint8_t> mask) {
  for (const auto* field : *st.fields()) {
    const auto& type = *field->type();
    const std::size_t offset = field->offset();
    if (type.base_type() == BaseType::Obj) {
      const auto& sub = object_of(schema, *field);
      mark_struct_fields(schema, sub, mask.subspan(offset, static_cast<std::size_t>(sub.bytesize())));
      continue;
    }
    std::size_t size = flatbuffers::GetTypeSize(type.base_type());
    if (type.base_type() == BaseType::Array) {
      // A fixed array counts as one field, as canonical.cpp copy_struct copies it (the padding inside an array of
      // structs would stay); the OVT schemas have no fixed arrays.
      const std::size_t elem = type.element() == BaseType::Obj
                                   ? static_cast<std::size_t>(object_of(schema, *field).bytesize())
                                   : flatbuffers::GetTypeSize(type.element());
      size = elem * static_cast<std::size_t>(type.fixed_length());
    }
    std::ranges::fill(mask.subspan(offset, size), uint8_t{0xFF});
  }
}

// The byte mask of struct `st`: 0xFF where a field lives, 0 at padding; nullptr when the struct has no padding.
// Canonical padding bytes are zero (SPEC-ASSUMPTION(#271), core/src/model/canonical.cpp copy_struct), while a
// plugin that fills a struct by hand may leave anything there.
const std::vector<uint8_t>* padding_mask(const reflection::Schema& schema, const reflection::Object& st) {
  static const auto kMasks = [&schema] {
    std::unordered_map<const reflection::Object*, std::vector<uint8_t>> masks;
    for (const auto* o : *schema.objects()) {
      if (!o->is_struct()) {
        continue;
      }
      std::vector<uint8_t> mask(static_cast<std::size_t>(o->bytesize()), 0);
      mark_struct_fields(schema, *o, mask);
      if (std::ranges::find(mask, uint8_t{0}) != mask.end()) {
        masks.emplace(o, std::move(mask));
      }
    }
    return masks;
  }();
  const auto it = kMasks.find(&st);
  return it == kMasks.end() ? nullptr : &it->second;
}

// Zeroes the padding of `count` structs of `st` laid out back to back at `dst`.
void zero_padding(const reflection::Schema& schema, const reflection::Object& st, uint8_t* dst, std::size_t count) {
  const auto* mask = padding_mask(schema, st);
  if (mask == nullptr) {
    return;
  }
  const std::span<uint8_t> bytes(dst, count * mask->size());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] &= (*mask)[i % mask->size()];
  }
}

const FieldOverrides& no_overrides() {
  static const FieldOverrides kNone;
  return kNone;
}

// One vector of scalars or structs, copied byte for byte. FlatBuffers 23 added the alignment argument and
// deprecated the old overload; the local system package can still be 2.x.
flatbuffers::uoffset_t copy_raw_vector(flatbuffers::FlatBufferBuilder& fbb, const flatbuffers::VectorOfAny& v,
                                       std::size_t elem_size, std::size_t align, uint8_t** data = nullptr) {
  uint8_t* dst = nullptr;
#if FLATBUFFERS_VERSION_MAJOR >= 23
  const auto off = fbb.CreateUninitializedVector(v.size(), elem_size, align, &dst);
#else
  fbb.ForceVectorAlignment(v.size(), elem_size, align);
  const auto off = fbb.CreateUninitializedVector(v.size(), elem_size, &dst);
#endif
  std::memcpy(dst, v.Data(), v.size() * elem_size);
  if (data != nullptr) {
    *data = dst;
  }
  return off;
}

// NOLINTNEXTLINE(misc-no-recursion): bounded by the schema and the verified input's depth
flatbuffers::uoffset_t copy_vector(flatbuffers::FlatBufferBuilder& fbb, const reflection::Schema& schema,
                                   const reflection::Field& field, const flatbuffers::Table& table) {
  const auto* any = flatbuffers::GetFieldAnyV(table, field);
  if ((any == nullptr || any->size() == 0) && !field.required()) {
    return 0;  // Pack writes no vector for an empty one
  }
  const auto elem = field.type()->element();
  if (elem == BaseType::String) {
    const auto* v = flatbuffers::GetFieldV<flatbuffers::Offset<flatbuffers::String>>(table, field);
    std::vector<flatbuffers::Offset<flatbuffers::String>> out;
    out.reserve(v->size());
    for (const auto* s : *v) {
      out.push_back(fbb.CreateString(s));
    }
    return fbb.CreateVector(out).o;
  }
  if (elem == BaseType::Obj) {
    const auto& sub = object_of(schema, field);
    if (!sub.is_struct()) {
      const auto* v = flatbuffers::GetFieldV<flatbuffers::Offset<flatbuffers::Table>>(table, field);
      std::vector<flatbuffers::Offset<flatbuffers::Table>> out;
      out.reserve(v->size());
      for (const auto* t : *v) {
        out.emplace_back(copy_table_with(fbb, sub, t, no_overrides()));
      }
      return fbb.CreateVector(out).o;
    }
    uint8_t* data = nullptr;
    const auto off = copy_raw_vector(fbb, *any, static_cast<std::size_t>(sub.bytesize()),
                                     static_cast<std::size_t>(sub.minalign()), &data);
    zero_padding(schema, sub, data, any->size());
    return off;
  }
  if (!is_scalar(elem)) {
    throw std::runtime_error("FrameAnalysis rewrite: vectors of unions or vectors are not supported");
  }
  // A `[ubyte]` field may hold a nested buffer (Block.ext, FrameInfo.ref_state, FrameAnalysis.filter_params); it is
  // copied as it is. SPEC-ASSUMPTION(#1803): its canonical form is the plugin's duty (the conformance suite checks
  // it), because rebuilding every ext per frame costs more than the whole rewrite (measured in #1796).
  const std::size_t size = flatbuffers::GetTypeSize(elem);
  return copy_raw_vector(fbb, *any, size, size);
}

// Pass 1: the string, vector or sub-table of `field` (0 when none is written), as the canonical form creates it.
// NOLINTNEXTLINE(misc-no-recursion): bounded by the schema and the verified input's depth
flatbuffers::uoffset_t copy_child(flatbuffers::FlatBufferBuilder& fbb, const reflection::Schema& schema,
                                  const reflection::Field& field, const flatbuffers::Table& table) {
  switch (field.type()->base_type()) {
    case BaseType::String: {
      const auto* s = flatbuffers::GetFieldS(table, field);
      return (s == nullptr || s->empty()) && !field.required() ? 0 : fbb.CreateString(s).o;
    }
    case BaseType::Vector:
      return copy_vector(fbb, schema, field, table);
    case BaseType::Obj: {
      const auto* child = flatbuffers::GetFieldT(table, field);
      return child == nullptr ? 0 : copy_table_with(fbb, object_of(schema, field), child, no_overrides());
    }
    default:
      throw std::runtime_error("FrameAnalysis rewrite: union fields are not supported");
  }
}

template <class T>
void add_scalar(flatbuffers::FlatBufferBuilder& fbb, const reflection::Field& field, const flatbuffers::Table* table,
                const FieldOverrides& ov) {
  T def{};
  if constexpr (std::is_floating_point_v<T>) {
    def = static_cast<T>(field.default_real());
  } else {
    def = static_cast<T>(field.default_integer());
  }
  const auto offset = field.offset();
  if (auto it = ov.scalars.find(field.name()->string_view()); it != ov.scalars.end()) {
    fbb.AddElement<T>(offset, static_cast<T>(it->second), def);  // ForceDefaults off: a default is left out
    return;
  }
  if (table == nullptr) {
    return;
  }
  if (field.optional()) {
    if (table->CheckField(offset)) {
      fbb.AddElement<T>(offset, table->GetField<T>(offset, def));
    }
    return;
  }
  fbb.AddElement<T>(offset, table->GetField<T>(offset, def), def);
}

void add_struct(flatbuffers::FlatBufferBuilder& fbb, const reflection::Schema& schema, const reflection::Object& sub,
                const reflection::Field& field, const flatbuffers::Table* table, const FieldOverrides& ov) {
  const auto size = static_cast<std::size_t>(sub.bytesize());
  const uint8_t* bytes = nullptr;
  if (auto it = ov.structs.find(field.name()->string_view()); it != ov.structs.end() && it->second.size() == size) {
    bytes = it->second.data();
  } else if (table != nullptr) {
    bytes = table->GetStruct<const uint8_t*>(field.offset());
  }
  if (bytes == nullptr) {
    return;
  }
  fbb.Align(static_cast<std::size_t>(sub.minalign()));
  fbb.PushBytes(bytes, size);
  zero_padding(schema, sub, fbb.GetCurrentBufferPointer(), 1);
  fbb.AddStructOffset(field.offset(), fbb.GetSize());
}

// Pass 2: one field of the table being built.
void add_field(flatbuffers::FlatBufferBuilder& fbb, const reflection::Schema& schema, const reflection::Field& field,
               const flatbuffers::Table* table, const FieldOverrides& ov, flatbuffers::uoffset_t child) {
  switch (field.type()->base_type()) {
    case BaseType::Bool:
    case BaseType::UType:
    case BaseType::UByte:
      return add_scalar<uint8_t>(fbb, field, table, ov);
    case BaseType::Byte:
      return add_scalar<int8_t>(fbb, field, table, ov);
    case BaseType::Short:
      return add_scalar<int16_t>(fbb, field, table, ov);
    case BaseType::UShort:
      return add_scalar<uint16_t>(fbb, field, table, ov);
    case BaseType::Int:
      return add_scalar<int32_t>(fbb, field, table, ov);
    case BaseType::UInt:
      return add_scalar<uint32_t>(fbb, field, table, ov);
    case BaseType::Long:
      return add_scalar<int64_t>(fbb, field, table, ov);
    case BaseType::ULong:
      return add_scalar<uint64_t>(fbb, field, table, ov);
    case BaseType::Float:
      return add_scalar<float>(fbb, field, table, ov);
    case BaseType::Double:
      return add_scalar<double>(fbb, field, table, ov);
    default:
      break;
  }
  if (is_struct_field(schema, field)) {
    add_struct(fbb, schema, object_of(schema, field), field, table, ov);
  } else if (child != 0) {
    fbb.AddOffset(field.offset(), flatbuffers::Offset<void>(child));
  }
}

}  // namespace

const reflection::Schema& model_schema() {
  const auto bytes = ovt::model::bfbs(ovt::model::SchemaId::Model);
  const reflection::Schema* schema = bytes.empty() ? nullptr : reflection::GetSchema(bytes.data());
  if (schema == nullptr || schema->objects() == nullptr) {
    throw std::runtime_error("embedded model schema missing");
  }
  return *schema;
}

const reflection::Object& model_object(std::string_view qualified) {
  const std::string key(qualified);
  const auto* object = model_schema().objects()->LookupByKey(key.c_str());
  if (object == nullptr) {
    throw std::runtime_error("model schema has no " + key);
  }
  return *object;
}

// NOLINTNEXTLINE(misc-no-recursion): bounded by the schema and the verified input's depth
flatbuffers::uoffset_t copy_table_with(flatbuffers::FlatBufferBuilder& fbb, const reflection::Object& object,
                                       const flatbuffers::Table* table, const FieldOverrides& overrides) {
  const auto& schema = model_schema();
  const auto& fields = fields_by_id(object);
  const bool any_override = !overrides.offsets.empty() || !overrides.scalars.empty() || !overrides.structs.empty();
  // 1. children in field-id order: nested objects cannot be built while this table is open.
  std::vector<flatbuffers::uoffset_t> children(fields.size(), 0);
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto& f = fields[i];
    if (f.deprecated || f.scalar || f.is_struct) {
      continue;
    }
    const auto it = any_override ? overrides.offsets.find(f.field->name()->string_view()) : overrides.offsets.end();
    if (it != overrides.offsets.end()) {
      children[i] = it->second(fbb);
    } else if (table != nullptr && table->GetPointer<const uint8_t*>(f.field->offset()) != nullptr) {
      children[i] = copy_child(fbb, schema, *f.field, *table);
    }
  }
  // 2. the table: passes of 8, 4, 2, 1 bytes, each in reverse field-id order.
  const auto start = fbb.StartTable();
  for (std::size_t size = sizeof(uint64_t); size != 0; size /= 2) {
    for (std::size_t i = fields.size(); i-- != 0;) {
      const auto& f = fields[i];
      if (!f.deprecated && f.add_size == size) {
        add_field(fbb, schema, *f.field, table, any_override ? overrides : no_overrides(), children[i]);
      }
    }
  }
  return fbb.EndTable(start);
}

}  // namespace ovt::analysis::detail
