// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "output/fb_json.h"

#include <flatbuffers/reflection.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "ovt_container_generated.h"
#include "ovt_schemas_bfbs.inc"  // k_ovt_container_bfbs, k_ovt_model_bfbs (build time, tools/embed_bfbs.py)

#ifndef OVT_BFBS_HAVE_OVT_CONTAINER
#error "ovt_container.bfbs is not embedded"
#endif
#ifndef OVT_BFBS_HAVE_OVT_MODEL
#error "ovt_model.bfbs is not embedded"
#endif

namespace ovt::cli {

namespace {

using reflection::BaseType;

// Chapter 06 §6.8.1: [ubyte] fields printed as lowercase hex.
constexpr std::array<std::string_view, 11> kHexFields = {"source_hash",
                                                         "reference_source_hash",
                                                         "distorted_source_hash",
                                                         "default_kid",
                                                         "system_id",
                                                         "uuid",
                                                         "iv",
                                                         "kid",
                                                         "kids",
                                                         "default_constant_iv",
                                                         "bytes"};

// Nested buffers are verified before they are walked, and at most this many tables deep (FlatBuffers default).
constexpr flatbuffers::uoffset_t kNestedMaxDepth = 64;
constexpr flatbuffers::uoffset_t kNestedMaxTables = 1'000'000;

const reflection::Schema* schema_of(FbSchema s) {
  static const reflection::Schema* container = reflection::GetSchema(static_cast<const void*>(k_ovt_container_bfbs));
  static const reflection::Schema* model = reflection::GetSchema(static_cast<const void*>(k_ovt_model_bfbs));
  return s == FbSchema::Model ? model : container;
}

// The fields of an object in schema (id) order; the reflection vector is sorted by name.
const std::vector<const reflection::Field*>& ordered_fields(const reflection::Object& obj) {
  // Built once per object type; the schema is immutable and the map only grows on first use of a type.
  static std::map<const reflection::Object*, std::vector<const reflection::Field*>> cache;
  auto [it, inserted] = cache.try_emplace(&obj);
  if (inserted) {
    it->second.assign(obj.fields()->begin(), obj.fields()->end());
    std::ranges::sort(it->second, {}, [](const reflection::Field* f) { return f->id(); });
  }
  return it->second;
}

bool is_integer(BaseType t) {
  return t >= BaseType::UType && t <= BaseType::ULong;
}

const reflection::Object& object(const reflection::Schema& schema, int index) {
  return *schema.objects()->Get(static_cast<flatbuffers::uoffset_t>(index));
}

}  // namespace

FbJson::FbJson(FbSchema schema, BoxFilter boxes, FieldFilter fields)
    : schema_(schema_of(schema)), filter_(std::move(boxes)), fields_(std::move(fields)) {}

// One scalar value: enum name when the type is an enum and the value is named, else the number.
void FbJson::scalar(JsonWriter& w, BaseType t, int index, std::int64_t i, double d) const {
  if (t == BaseType::Float || t == BaseType::Double) {
    w.number(d);
    return;
  }
  if (t == BaseType::Bool) {
    if (i == 0 || i == 1) {
      w.boolean(i == 1);
    } else {
      w.integer(i);
    }
    return;
  }
  if (index >= 0 && is_integer(t)) {
    const reflection::Enum* e = schema_->enums()->Get(static_cast<flatbuffers::uoffset_t>(index));
    if (const reflection::EnumVal* v = e->values()->LookupByKey(i); v != nullptr) {
      w.string(v->name()->string_view());
      return;
    }
  }
  if (t == BaseType::ULong) {
    w.unsigned_integer(static_cast<std::uint64_t>(i));
  } else {
    w.integer(i);
  }
}

// A struct field or struct vector element: its fields are read from the inline bytes.
void FbJson::write_struct(JsonWriter& w, const reflection::Object& so, const flatbuffers::Struct& st) const {
  w.begin_object();
  for (const reflection::Field* f : ordered_fields(so)) {
    w.key(f->name()->string_view());
    scalar(w, f->type()->base_type(), f->type()->index(), flatbuffers::GetAnyFieldI(st, *f),
           flatbuffers::GetAnyFieldF(st, *f));
  }
  w.end_object();
}

void FbJson::write_root(JsonWriter& w, const std::uint8_t* buf, std::string_view type,
                        const std::function<void(JsonWriter&)>& tail) const {
  write(w, flatbuffers::GetRoot<flatbuffers::Table>(buf), type, 1, tail);
}

// Nesting is bounded by the box tree depth (kMaxBoxDepth in the reader) and the Field children depth.
// NOLINTNEXTLINE(misc-no-recursion)
void FbJson::write(JsonWriter& w, const void* table, std::string_view type, int box_depth,
                   const std::function<void(JsonWriter&)>& tail) const {
  const reflection::Object* obj = schema_->objects()->LookupByKey(std::string(type).c_str());
  if (obj == nullptr) {
    throw std::invalid_argument("unknown table " + std::string(type));
  }
  const auto& t = *static_cast<const flatbuffers::Table*>(table);
  const bool box = filter_ && type == "ovt.fb.BoxNode";
  const BoxShow show = box ? filter_(*static_cast<const fb::BoxNode*>(table), box_depth) : BoxShow{};
  w.begin_object();
  for (const reflection::Field* f : ordered_fields(*obj)) {
    const std::string_view name = f->name()->string_view();
    if (box && ((name == "fields" && !show.fields) || (name == "children" && !show.children))) {
      continue;
    }
    if (fields_ && !fields_(type, name)) {
      continue;
    }
    const BaseType bt = f->type()->base_type();
    if (flatbuffers::IsScalar(bt)) {
      w.key(name);
      scalar(w, bt, f->type()->index(), flatbuffers::GetAnyFieldI(t, *f), flatbuffers::GetAnyFieldF(t, *f));
    } else if (t.CheckField(f->offset())) {  // an absent string, vector, struct or table is left out
      w.key(name);
      write_field(w, t, *f, box && name == "children" ? box_depth + 1 : box_depth);
    }
  }
  if (tail) {
    tail(w);
  }
  w.end_object();
}

// A present non-scalar field. Unions do not occur in ovt_container.fbs or ovt_model.fbs.
// NOLINTNEXTLINE(misc-no-recursion)
void FbJson::write_field(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f, int box_depth) const {
  const reflection::Type& ty = *f.type();
  if (ty.base_type() == BaseType::String) {
    w.string(flatbuffers::GetFieldS(t, f)->string_view());
  } else if (ty.base_type() == BaseType::Obj) {
    const reflection::Object& sub = object(*schema_, ty.index());
    if (sub.is_struct()) {
      write_struct(w, sub, *flatbuffers::GetFieldStruct(t, f));
    } else {
      write(w, flatbuffers::GetFieldT(t, f), sub.name()->string_view(), box_depth);
    }
  } else if (ty.base_type() == BaseType::Vector) {
    write_vector(w, t, f, box_depth);
  }
}

// NOLINTNEXTLINE(misc-no-recursion)
void FbJson::write_vector(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f, int box_depth) const {
  const reflection::Type& ty = *f.type();
  const BaseType et = ty.element();
  if (et == BaseType::UByte && std::ranges::find(kHexFields, f.name()->string_view()) != kHexFields.end()) {
    const auto* v = flatbuffers::GetFieldV<std::uint8_t>(t, f);
    w.string(to_hex(std::vector<std::uint8_t>(v->begin(), v->end())));
    return;
  }
  if (et == BaseType::UByte && write_nested(w, t, f)) {
    return;
  }
  const auto* any = flatbuffers::GetFieldAnyV(t, f);
  w.begin_array();
  for (flatbuffers::uoffset_t i = 0; i < any->size(); ++i) {
    if (et == BaseType::String) {
      w.string(flatbuffers::GetAnyVectorElemPointer<const flatbuffers::String>(any, i)->string_view());
    } else if (et != BaseType::Obj) {
      scalar(w, et, ty.index(), flatbuffers::GetAnyVectorElemI(any, et, i), flatbuffers::GetAnyVectorElemF(any, et, i));
    } else if (const reflection::Object& sub = object(*schema_, ty.index()); sub.is_struct()) {
      const auto* const elem = flatbuffers::GetAnyVectorElemAddressOf<const flatbuffers::Struct>(
          any, i, static_cast<std::size_t>(sub.bytesize()));
      write_struct(w, sub, *elem);
    } else {
      write(w, flatbuffers::GetAnyVectorElemPointer<const flatbuffers::Table>(any, i), sub.name()->string_view(),
            box_depth);
    }
  }
  w.end_array();
}

// Chapter 06 §6.8.1: a [ubyte] field `X` with a sibling string field `X_type` naming a table (FrameInfo.ref_state)
// is replaced in place by the decoded table; `X_type` itself is written as usual. A type that names no table of the
// schema, or bytes that do not verify as it, stay an array of numbers (#493 rule of ovt::model::to_json).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the verifier depth of the nested buffer
bool FbJson::write_nested(JsonWriter& w, const flatbuffers::Table& t, const reflection::Field& f) const {
  // The `X_type` sibling of each [ubyte] field, looked up once per field (the schema is immutable).
  static std::map<const reflection::Field*, const reflection::Field*> siblings;
  auto [it, inserted] = siblings.try_emplace(&f, nullptr);
  if (inserted) {
    const std::string type_name = f.name()->str() + "_type";
    for (const reflection::Object* o : *schema_->objects()) {
      if (!o->is_struct() && o->fields()->LookupByKey(f.name()->c_str()) == &f) {
        const reflection::Field* tf = o->fields()->LookupByKey(type_name.c_str());
        it->second = tf != nullptr && tf->type()->base_type() == BaseType::String ? tf : nullptr;
        break;
      }
    }
  }
  const reflection::Field* tf = it->second;
  if (tf == nullptr) {
    return false;
  }
  const flatbuffers::String* tn = flatbuffers::GetFieldS(t, *tf);
  if (tn == nullptr || tn->empty()) {
    return false;
  }
  const std::string full = "ovt.fb." + tn->str();
  const reflection::Object* nested = schema_->objects()->LookupByKey(full.c_str());
  const auto* bytes = flatbuffers::GetFieldV<std::uint8_t>(t, f);
  if (nested == nullptr || nested->is_struct() || bytes->size() < sizeof(flatbuffers::uoffset_t)) {
    return false;
  }
  // 8-byte aligned copy: the vector inside the outer buffer may be less aligned than the verifier wants.
  std::vector<std::uint64_t> storage((bytes->size() + 7) / 8);
  auto* aligned =
      reinterpret_cast<std::uint8_t*>(storage.data());  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  std::copy(bytes->begin(), bytes->end(), aligned);
  if (!flatbuffers::Verify(*schema_, *nested, aligned, bytes->size(), kNestedMaxDepth, kNestedMaxTables)) {
    return false;
  }
  write(w, flatbuffers::GetRoot<flatbuffers::Table>(aligned), nested->name()->string_view());
  return true;
}

}  // namespace ovt::cli
