// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reflection decode of Block.ext tables (chapter 11 §11.3.9; WI-2.482). See fb_reflection.h.

#include "fb_reflection.h"

#include <flatbuffers/reflection_generated.h>

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <type_traits>

#include "ovt/cxx/model/schema_id.hpp"

namespace ovt::app::fbr {

namespace {

constexpr int kMaxDepth = 3;
constexpr std::uint32_t kMaxScalarElements = 16;  // a scalar vector shows this many entries, then "… (n)"
constexpr std::uint32_t kMaxTableElements = 8;    // a vector of tables expands this many entries

// A bounds-checked view of the buffer.
class Buf {
 public:
  explicit Buf(std::span<const std::uint8_t> bytes) : b_(bytes) {}

  [[nodiscard]] bool has(std::uint64_t pos, std::uint64_t n) const { return pos <= b_.size() && n <= b_.size() - pos; }

  template <typename T>
  [[nodiscard]] bool read(std::uint64_t pos, T& out) const {
    if (!has(pos, sizeof(T))) {
      return false;
    }
    std::memcpy(&out, b_.data() + pos, sizeof(T));  // FlatBuffers is little-endian; the supported hosts are too
    return true;
  }

  [[nodiscard]] const std::uint8_t* at(std::uint64_t pos) const { return b_.data() + pos; }

 private:
  std::span<const std::uint8_t> b_;
};

struct Ctx {
  const reflection::Schema& schema;
  const Buf& buf;
  Decoded& out;
  bool ok = true;
};

[[nodiscard]] std::string str(const flatbuffers::String* s) {
  return s != nullptr ? s->str() : std::string();
}

[[nodiscard]] std::string fmt_u(std::uint64_t v) {
  return std::to_string(v);
}
[[nodiscard]] std::string fmt_i(std::int64_t v) {
  return std::to_string(v);
}
[[nodiscard]] std::string hex_u(std::uint64_t v) {
  std::ostringstream os;
  os << "0x" << std::uppercase << std::hex << v;
  return os.str();
}
[[nodiscard]] std::string fmt_f(double v) {
  std::ostringstream os;
  os << std::setprecision(9) << v;
  return os.str();
}

[[nodiscard]] bool is_integer(reflection::BaseType t) {
  switch (t) {
    case reflection::Bool:
    case reflection::Byte:
    case reflection::UByte:
    case reflection::Short:
    case reflection::UShort:
    case reflection::Int:
    case reflection::UInt:
    case reflection::Long:
    case reflection::ULong:
      return true;
    default:
      return false;
  }
}

[[nodiscard]] bool is_signed(reflection::BaseType t) {
  return t == reflection::Byte || t == reflection::Short || t == reflection::Int || t == reflection::Long;
}

[[nodiscard]] std::uint32_t scalar_size(reflection::BaseType t) {
  switch (t) {
    case reflection::Bool:
    case reflection::Byte:
    case reflection::UByte:
      return 1;
    case reflection::Short:
    case reflection::UShort:
      return 2;
    case reflection::Int:
    case reflection::UInt:
    case reflection::Float:
      return 4;
    case reflection::Long:
    case reflection::ULong:
    case reflection::Double:
      return 8;
    default:
      return 0;
  }
}

// Reads a scalar at `pos` into a signed/unsigned pair (integers) or a double (floats).
struct Scalar {
  std::int64_t i = 0;
  std::uint64_t u = 0;
  double f = 0;
};

template <typename T>
[[nodiscard]] bool read_int(const Buf& buf, std::uint64_t pos, Scalar& s) {
  T v{};
  if (!buf.read(pos, v)) {
    return false;
  }
  if constexpr (std::is_signed_v<T>) {
    s.i = std::int64_t{v};
    s.u = static_cast<std::uint64_t>(s.i);
  } else {
    s.u = static_cast<std::uint64_t>(v);
    s.i = static_cast<std::int64_t>(s.u);
  }
  return true;
}

[[nodiscard]] bool read_scalar(const Buf& buf, std::uint64_t pos, reflection::BaseType t, Scalar& s) {
  switch (t) {
    case reflection::Bool:
    case reflection::UByte:
      return read_int<std::uint8_t>(buf, pos, s);
    case reflection::Byte:
      return read_int<std::int8_t>(buf, pos, s);
    case reflection::Short:
      return read_int<std::int16_t>(buf, pos, s);
    case reflection::UShort:
      return read_int<std::uint16_t>(buf, pos, s);
    case reflection::Int:
      return read_int<std::int32_t>(buf, pos, s);
    case reflection::UInt:
      return read_int<std::uint32_t>(buf, pos, s);
    case reflection::Long:
      return read_int<std::int64_t>(buf, pos, s);
    case reflection::ULong:
      return read_int<std::uint64_t>(buf, pos, s);
    case reflection::Float: {
      float v = 0;
      if (!buf.read(pos, v)) {
        return false;
      }
      s.f = static_cast<double>(v);
      return true;
    }
    case reflection::Double:
      return buf.read(pos, s.f);
    default:
      return false;
  }
}

[[nodiscard]] const reflection::Enum* enum_of(const reflection::Schema& schema, const reflection::Type& type) {
  if (type.index() < 0 || schema.enums() == nullptr) {
    return nullptr;
  }
  if (static_cast<flatbuffers::uoffset_t>(type.index()) >= schema.enums()->size()) {
    return nullptr;
  }
  return schema.enums()->Get(static_cast<flatbuffers::uoffset_t>(type.index()));
}

[[nodiscard]] std::string enum_name(const reflection::Enum* e, std::int64_t v) {
  if (e == nullptr || e->values() == nullptr) {
    return {};
  }
  for (const auto* val : *e->values()) {
    if (val->value() == v) {
      return str(val->name());
    }
  }
  return {};
}

[[nodiscard]] std::string attribute(const reflection::Field& f, std::string_view key) {
  if (f.attributes() == nullptr) {
    return {};
  }
  for (const auto* kv : *f.attributes()) {
    if (kv->key() != nullptr && kv->key()->string_view() == key) {
      return str(kv->value());
    }
  }
  return {};
}

[[nodiscard]] std::string doc_of(const reflection::Field& f) {
  std::string out;
  if (f.documentation() != nullptr) {
    for (const auto* line : *f.documentation()) {
      if (!out.empty()) {
        out += ' ';
      }
      out += str(line);
      while (!out.empty() && out.back() == ' ') {
        out.pop_back();
      }
    }
  }
  return out;
}

// The sentinel convention of the schema: an unsigned byte field defaulting to 255 means "not signalled".
[[nodiscard]] bool is_not_signalled(const reflection::Field& f, const Scalar& s) {
  return f.type()->base_type() == reflection::UByte && f.default_integer() == 255 && s.u == 255;
}

struct Text {
  std::string dec;
  std::string hex;
};

[[nodiscard]] Text scalar_text(const reflection::Schema& schema, const reflection::Field& f, reflection::BaseType t,
                               const Scalar& s) {
  if (t == reflection::Float || t == reflection::Double) {
    const std::string v = fmt_f(s.f);
    return {v, v};
  }
  if (t == reflection::Bool) {
    const std::string v = s.u != 0 ? "true" : "false";
    return {v, v};
  }
  Text out;
  out.dec = is_signed(t) ? fmt_i(s.i) : fmt_u(s.u);
  const std::uint64_t bits = static_cast<std::uint64_t>(scalar_size(t)) * 8U;
  const std::uint64_t mask = bits >= 64 ? ~0ULL : ((1ULL << bits) - 1U);
  out.hex = hex_u(s.u & mask);
  if (const auto* e = enum_of(schema, *f.type()); e != nullptr) {
    const std::string name = enum_name(e, s.i);
    if (!name.empty()) {
      out.dec += " (" + name + ")";
      out.hex += " (" + name + ")";
    }
  }
  return out;
}

// NOLINTNEXTLINE(misc-no-recursion)
void decode_object(Ctx& ctx, const reflection::Object& obj, std::uint64_t table_pos, const std::string& prefix,
                   int depth);

// A struct inline at `pos`: "(a, b, c)".
[[nodiscard]] Text struct_text(Ctx& ctx, const reflection::Object& obj, std::uint64_t pos) {
  std::string dec = "(";
  std::string hex = "(";
  bool first = true;
  if (obj.fields() != nullptr) {
    std::vector<const reflection::Field*> fields(obj.fields()->begin(), obj.fields()->end());
    std::sort(fields.begin(), fields.end(), [](const auto* a, const auto* b) { return a->offset() < b->offset(); });
    for (const auto* f : fields) {
      Scalar s;
      const auto t = f->type()->base_type();
      if (!read_scalar(ctx.buf, pos + f->offset(), t, s)) {
        ctx.ok = false;
        break;
      }
      const Text part = scalar_text(ctx.schema, *f, t, s);
      dec += (first ? "" : ", ") + part.dec;
      hex += (first ? "" : ", ") + part.hex;
      first = false;
    }
  }
  return {dec + ")", hex + ")"};
}

void add_row(Ctx& ctx, std::string name, Text text, const reflection::Field& f, bool present) {
  Row row;
  row.name = std::move(name);
  row.value = std::move(text.dec);
  row.value_hex = std::move(text.hex);
  row.spec_ref = attribute(f, "spec_ref");
  row.doc = doc_of(f);
  row.present = present;
  ctx.out.rows.push_back(std::move(row));
}

[[nodiscard]] bool has_sibling(const reflection::Object& obj, const reflection::Field& f) {
  if (obj.fields() == nullptr || f.name() == nullptr) {
    return false;
  }
  const std::string want = f.name()->str() + "_type";
  return std::any_of(obj.fields()->begin(), obj.fields()->end(),
                     [&](const reflection::Field* o) { return o->name() != nullptr && o->name()->str() == want; });
}

[[nodiscard]] const reflection::Object* sub_object(const Ctx& ctx, const reflection::Field& f) {
  const auto* objects = ctx.schema.objects();
  if (objects == nullptr || f.type()->index() < 0 ||
      static_cast<flatbuffers::uoffset_t>(f.type()->index()) >= objects->size()) {
    return nullptr;
  }
  return objects->Get(static_cast<flatbuffers::uoffset_t>(f.type()->index()));
}

// A vector of scalars (shown as a short list), or of bytes of a nested buffer (shown as its size).
void decode_scalar_vector(Ctx& ctx, const reflection::Field& f, const std::string& name, std::uint64_t data,
                          std::uint32_t count, bool has_type_sibling) {
  const auto elem = f.type()->element();
  const std::uint32_t size = scalar_size(elem);
  if (size == 0 || !ctx.buf.has(data, static_cast<std::uint64_t>(count) * size)) {
    ctx.ok = false;
    return;
  }
  // A [ubyte] that holds a nested FlatBuffer (attribute nested_flatbuffer, or an `X_type` sibling) shows its size
  // only.
  if ((elem == reflection::UByte || elem == reflection::Byte) &&
      (!attribute(f, "nested_flatbuffer").empty() || has_type_sibling)) {
    const std::string v = "[" + fmt_u(count) + " bytes]";
    add_row(ctx, name, {v, v}, f, true);
    return;
  }
  std::string dec = "[";
  std::string hex = "[";
  const std::uint32_t shown = std::min(count, kMaxScalarElements);
  for (std::uint32_t i = 0; i < shown; ++i) {
    Scalar s;
    (void)read_scalar(ctx.buf, data + static_cast<std::uint64_t>(i) * size, elem, s);
    const Text part = scalar_text(ctx.schema, f, elem, s);
    dec += (i != 0 ? ", " : "") + part.dec;
    hex += (i != 0 ? ", " : "") + part.hex;
  }
  const std::string tail = count > shown ? " … (" + fmt_u(count) + ")]" : "]";
  add_row(ctx, name, {dec + tail, hex + tail}, f, true);
}

// A vector of tables: the count, then the first entries expanded as "name[i].field".
// NOLINTNEXTLINE(misc-no-recursion)
void decode_table_vector(Ctx& ctx, const reflection::Field& f, const std::string& name, std::uint64_t data,
                         std::uint32_t count, int depth) {
  const std::string v = "[" + fmt_u(count) + " entries]";
  add_row(ctx, name, {v, v}, f, true);
  const auto* sub = sub_object(ctx, f);
  if (depth + 1 >= kMaxDepth || sub == nullptr || sub->is_struct() ||
      !ctx.buf.has(data, static_cast<std::uint64_t>(count) * 4U)) {
    return;
  }
  for (std::uint32_t i = 0; i < std::min(count, kMaxTableElements); ++i) {
    const std::uint64_t at = data + static_cast<std::uint64_t>(i) * 4U;
    std::uint32_t off = 0;
    (void)ctx.buf.read(at, off);
    decode_object(ctx, *sub, at + off, name + "[" + fmt_u(i) + "].", depth + 1);
  }
}

// NOLINTNEXTLINE(misc-no-recursion)
void decode_vector(Ctx& ctx, const reflection::Field& f, std::uint64_t slot_pos, const std::string& name, int depth,
                   bool has_type_sibling) {
  std::uint32_t rel = 0;
  if (!ctx.buf.read(slot_pos, rel) || !ctx.buf.has(slot_pos + rel, 4)) {
    ctx.ok = false;
    return;
  }
  const std::uint64_t vec = slot_pos + rel;
  std::uint32_t count = 0;
  (void)ctx.buf.read(vec, count);
  const auto elem = f.type()->element();
  const std::uint64_t data = vec + 4;
  if (is_integer(elem) || elem == reflection::Float || elem == reflection::Double) {
    decode_scalar_vector(ctx, f, name, data, count, has_type_sibling);
  } else if (elem == reflection::Obj) {
    decode_table_vector(ctx, f, name, data, count, depth);
  } else {
    const std::string v = "[" + fmt_u(count) + (elem == reflection::String ? " strings]" : " entries]");
    add_row(ctx, name, {v, v}, f, true);
  }
}

// A scalar field: the stored value, or the schema default when the slot is absent.
void decode_scalar_field(Ctx& ctx, const reflection::Field& f, const std::string& name, std::uint64_t slot,
                         std::uint64_t pos) {
  const auto t = f.type()->base_type();
  Scalar s;
  if (slot != 0) {
    if (!read_scalar(ctx.buf, pos, t, s)) {
      ctx.ok = false;
      return;
    }
  } else if (t == reflection::Float || t == reflection::Double) {
    s.f = f.default_real();
  } else {
    s.i = f.default_integer();
    s.u = static_cast<std::uint64_t>(s.i);
  }
  if (is_not_signalled(f, s)) {
    add_row(ctx, name, {"—", "—"}, f, slot != 0);
  } else {
    add_row(ctx, name, scalar_text(ctx.schema, f, t, s), f, slot != 0);
  }
}

void decode_string_field(Ctx& ctx, const reflection::Field& f, const std::string& name, std::uint64_t slot,
                         std::uint64_t pos) {
  std::string v = "—";
  if (slot != 0) {
    std::uint32_t rel = 0;
    std::uint32_t len = 0;
    if (!ctx.buf.read(pos, rel) || !ctx.buf.read(pos + rel, len) || !ctx.buf.has(pos + rel + 4U, len)) {
      ctx.ok = false;
      return;
    }
    v = std::string(reinterpret_cast<const char*>(ctx.buf.at(pos + rel + 4U)), len);
  }
  add_row(ctx, name, {v, v}, f, slot != 0);
}

// A struct (inline, shown as a tuple) or a nested table (expanded as "name.field").
// NOLINTNEXTLINE(misc-no-recursion)
void decode_obj_field(Ctx& ctx, const reflection::Field& f, const std::string& name, std::uint64_t slot,
                      std::uint64_t pos, int depth) {
  const auto* sub = sub_object(ctx, f);
  if (sub == nullptr) {
    return;
  }
  if (slot == 0) {
    add_row(ctx, name, {"—", "—"}, f, false);
  } else if (sub->is_struct()) {
    add_row(ctx, name, struct_text(ctx, *sub, pos), f, true);
  } else if (depth + 1 < kMaxDepth) {
    std::uint32_t rel = 0;
    if (!ctx.buf.read(pos, rel)) {
      ctx.ok = false;
      return;
    }
    decode_object(ctx, *sub, pos + rel, name + ".", depth + 1);
  } else {
    add_row(ctx, name, {"{…}", "{…}"}, f, true);
  }
}

// The start of the vtable of the table at `table_pos`, or 0 (and ok = false) when it does not lie in the buffer.
[[nodiscard]] std::uint64_t vtable_of(Ctx& ctx, std::uint64_t table_pos, std::uint16_t& vt_size) {
  std::int32_t soff = 0;
  if (!ctx.buf.read(table_pos, soff) || static_cast<std::int64_t>(table_pos) - soff < 0) {
    ctx.ok = false;
    return 0;
  }
  const auto vt = static_cast<std::uint64_t>(static_cast<std::int64_t>(table_pos) - soff);
  if (!ctx.buf.read(vt, vt_size) || vt_size < 4 || !ctx.buf.has(vt, vt_size)) {
    ctx.ok = false;
    return 0;
  }
  return vt;
}

// NOLINTNEXTLINE(misc-no-recursion)
void decode_object(Ctx& ctx, const reflection::Object& obj, std::uint64_t table_pos, const std::string& prefix,
                   int depth) {
  std::uint16_t vt_size = 0;
  const std::uint64_t vt = vtable_of(ctx, table_pos, vt_size);
  if (vt == 0 || obj.fields() == nullptr) {
    return;
  }
  std::vector<const reflection::Field*> fields(obj.fields()->begin(), obj.fields()->end());
  std::sort(fields.begin(), fields.end(), [](const auto* a, const auto* b) { return a->id() < b->id(); });
  for (const auto* f : fields) {
    if (f->deprecated() || !ctx.ok) {
      continue;
    }
    const std::string name = prefix + str(f->name());
    const auto t = f->type()->base_type();
    std::uint16_t slot = 0;
    if (f->offset() + 2U <= vt_size) {
      (void)ctx.buf.read(vt + f->offset(), slot);
    }
    const std::uint64_t pos = table_pos + slot;
    if (slot != 0 && !ctx.buf.has(pos, 1)) {
      ctx.ok = false;
      return;
    }
    if (is_integer(t) || t == reflection::Float || t == reflection::Double) {
      decode_scalar_field(ctx, *f, name, slot, pos);
    } else if (t == reflection::String) {
      decode_string_field(ctx, *f, name, slot, pos);
    } else if (t == reflection::Vector) {
      if (slot == 0) {
        add_row(ctx, name, {"[]", "[]"}, *f, false);
      } else {
        decode_vector(ctx, *f, pos, name, depth, has_sibling(obj, *f));
      }
    } else if (t == reflection::Obj) {
      decode_obj_field(ctx, *f, name, slot, pos, depth);
    }
  }
}

}  // namespace

const reflection::Schema* model_schema() {
  const auto bytes = ovt::model::bfbs(ovt::model::SchemaId::Model);
  if (bytes.size() < 8) {
    return nullptr;
  }
  return reflection::GetSchema(bytes.data());
}

Decoded decode_table(const reflection::Schema& schema, std::string_view table_name,
                     std::span<const std::uint8_t> bytes) {
  Decoded out;
  out.table = std::string(table_name);
  if (const auto dot = out.table.rfind('.'); dot != std::string::npos) {
    out.table.erase(0, dot + 1);
  }
  const reflection::Object* object = nullptr;
  if (schema.objects() != nullptr) {
    for (const auto* o : *schema.objects()) {
      if (o->name() == nullptr) {
        continue;
      }
      const std::string_view full = o->name()->string_view();
      if (full == table_name || (full.size() > out.table.size() && full.ends_with(out.table) &&
                                 full[full.size() - out.table.size() - 1] == '.')) {
        object = o;
        break;
      }
    }
  }
  const Buf buf(bytes);
  std::uint32_t root = 0;
  if (object == nullptr || object->is_struct() || !buf.read(0, root)) {
    return out;
  }
  Ctx ctx{schema, buf, out};
  decode_object(ctx, *object, root, std::string(), 0);
  out.ok = ctx.ok;
  return out;
}

Decoded decode_ext(std::string_view ext_type, std::span<const std::uint8_t> bytes) {
  const auto* schema = model_schema();
  if (schema == nullptr) {
    Decoded out;
    out.table = std::string(ext_type);
    return out;
  }
  return decode_table(*schema, ext_type, bytes);
}

}  // namespace ovt::app::fbr
