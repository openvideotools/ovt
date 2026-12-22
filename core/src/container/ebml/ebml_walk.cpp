// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The EBML reader core (chapter 08 §8.6.7, WI-4.201). Source of truth: RFC 8794 (EBML: variable-size integers §4,
// element ids §5, data sizes §6, unknown sizes §6.2, element types §7, CRC-32 §11.3.1) and RFC 9559 (Matroska: the
// Segment and Cluster may have an unknown size).
//
#include "container/ebml/ebml_walk.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#include "container/diagnostics.h"
#include "container/ebml/ebml_schema.h"

namespace ovt::container::ebml {

namespace {

constexpr size_t kHeaderProbe = kMaxIdLength + kMaxSizeLength;  // bytes read to decode one element header
constexpr size_t kCrcChunk = 1U << 16;
constexpr uint64_t kMaxFieldSpanBytes = 1ULL << 27;  // BitSpan.bit_length is 32 bits

std::unique_ptr<fb::DiagnosticT> make_diag(DiagCode code, std::string message, uint64_t rel_byte_offset) {
  const DiagInfo& info = diag(code);
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(info.severity);
  d->code = std::string(info.code);
  d->message = std::move(message);
  d->span = std::make_unique<fb::BitSpan>(rel_byte_offset * 8U, 0U);
  d->spec_ref = std::string(info.spec_ref);
  return d;
}

std::string at(uint64_t pos) {
  return " at offset " + std::to_string(pos);
}

// The path of the parent of `path` ("\Segment\Cluster" for "\Segment\Cluster\SimpleBlock").
std::string_view parent_path(std::string_view path) {
  const size_t cut = path.rfind('\\');
  return cut == std::string_view::npos ? std::string_view() : path.substr(0, cut);
}

bool is_global(const EbmlElementDef& d) {
  return std::string_view(d.path).starts_with("\\(");  // "\(1-\)CRC-32", "\(-\)Void"
}

// May `child` appear directly inside `parent` (the rule that ends an unknown-size element: RFC 8794 §6.2)?
bool is_child_of(const EbmlElementDef& parent, const EbmlElementDef& child) {
  return is_global(child) || parent_path(child.path) == std::string_view(parent.path);
}

const char* spec_ref_of(const EbmlElementDef* def) {
  if (def != nullptr && (is_global(*def) || std::string_view(def->path).starts_with("\\EBML"))) {
    return "RFC 8794";
  }
  return "RFC 9559";
}

uint64_t be_uint(std::span<const uint8_t> b) {
  uint64_t v = 0;
  for (const uint8_t byte : b) {
    v = (v << 8U) | byte;
  }
  return v;
}

int64_t be_int(std::span<const uint8_t> b) {
  if (b.empty()) {
    return 0;
  }
  uint64_t v = be_uint(b);
  const unsigned bits = static_cast<unsigned>(b.size()) * 8U;
  if (bits < 64 && (v & (1ULL << (bits - 1U))) != 0) {
    v |= ~0ULL << bits;
  }
  return static_cast<int64_t>(v);
}

// Length of the well-formed UTF-8 sequence at the start of `s` (0 when ill-formed): lead byte and continuation
// bytes only, overlong forms and surrogates are rejected.
size_t utf8_sequence(std::string_view s) {
  const auto b0 = static_cast<uint8_t>(s[0]);
  const size_t n = b0 < 0x80                 ? 1
                   : b0 >= 0xC2 && b0 < 0xE0 ? 2
                   : b0 >= 0xE0 && b0 < 0xF0 ? 3
                   : b0 >= 0xF0 && b0 < 0xF5 ? 4
                                             : 0;
  if (n == 0 || s.size() < n) {
    return 0;
  }
  for (size_t i = 1; i < n; ++i) {
    if ((static_cast<uint8_t>(s[i]) & 0xC0U) != 0x80U) {
      return 0;
    }
  }
  const auto b1 = n > 1 ? static_cast<uint8_t>(s[1]) : 0U;
  const bool bad = (b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0) || (b0 == 0xF0 && b1 < 0x90) ||
                   (b0 == 0xF4 && b1 >= 0x90);
  return bad ? 0 : n;
}

// The text of a String or UTF-8 element: trailing NUL padding dropped, at most kMaxStringBytes kept, control
// characters and ill-formed sequences replaced so that the Field is always valid text.
std::string clean_text(std::span<const uint8_t> raw, bool utf8) {
  size_t n = raw.size();
  while (n > 0 && raw[n - 1] == 0) {
    --n;
  }
  const std::string_view in(reinterpret_cast<const char*>(raw.data()), std::min(n, kMaxStringBytes));
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size();) {
    const auto b = static_cast<uint8_t>(in[i]);
    const bool white = b == '\t' || b == '\n' || b == '\r';
    const bool replace = (b < 0x20 && !(utf8 && white)) || b == 0x7F || (b >= 0x80 && !utf8);
    if (replace) {
      out.push_back('?');
      ++i;
    } else if (b < 0x80) {
      out.push_back(static_cast<char>(b));
      ++i;
    } else if (const size_t len = utf8_sequence(in.substr(i)); len > 0) {
      out.append(in.substr(i, len));
      i += len;
    } else {
      out += "\xEF\xBF\xBD";  // U+FFFD
      ++i;
    }
  }
  return out;
}

// Shortest decimal that round-trips at the precision of T (same classic-locale stream pattern as
// model/canonical.cpp: floating-point std::to_chars needs macOS 13.3, the floor is 13.0, and snprintf/strtod would
// follow LC_NUMERIC). Plain notation for decimal exponents -5..14, scientific otherwise.
template <class T>
std::string float_text(T v) {
  if (std::isnan(v)) {
    return "nan";
  }
  if (std::isinf(v)) {
    return v < 0 ? "-inf" : "inf";
  }
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::scientific;
  int digits = 1;
  for (; digits <= std::numeric_limits<T>::max_digits10; ++digits) {
    out.str({});
    out << std::setprecision(digits - 1) << v;
    std::istringstream in(out.str());
    in.imbue(std::locale::classic());
    T back{};
    in >> back;
    if (back == v) {
      break;
    }
  }
  std::string sci = out.str();
  const size_t epos = sci.find('e');
  int exponent = 0;
  if (epos != std::string::npos) {
    const std::string_view num = std::string_view(sci).substr(epos + 1);
    (void)std::from_chars(num.data() + (num.starts_with('+') ? 1 : 0), num.data() + num.size(), exponent);
  }
  if (v != 0 && (exponent < -5 || exponent > 14)) {
    return sci;
  }
  std::ostringstream plain;
  plain.imbue(std::locale::classic());
  plain << std::fixed << std::setprecision(std::max(0, digits - 1 - exponent)) << v;
  return plain.str();
}

std::unique_ptr<fb::FieldT> make_field(const EbmlElementDef& def, fb::SyntaxValueKind kind, uint64_t byte_offset,
                                       uint64_t byte_len) {
  auto f = std::make_unique<fb::FieldT>();
  f->name = def.name;
  f->kind = kind;
  f->span = std::make_unique<fb::BitSpan>(byte_offset * 8U, static_cast<uint32_t>(byte_len * 8U));
  f->spec_ref = spec_ref_of(&def);
  return f;
}

// The schema default of an element as a number (0 when it has none), for a zero-length value.
template <typename T>
T default_number(const EbmlElementDef& def) {
  T v{};
  if (def.default_value != nullptr) {
    const std::string_view s(def.default_value);
    (void)std::from_chars(s.data(), s.data() + s.size(), v);
  }
  return v;
}

// How many payload bytes decode_leaf() looks at for an element of this type.
uint64_t bytes_to_keep(const EbmlElementDef* def) {
  if (def == nullptr || def->id == kIdVoid || def->id == kIdCrc32) {
    return 0;
  }
  switch (def->type) {
    case EbmlType::String:
    case EbmlType::Utf8:
      return kMaxStringBytes;
    case EbmlType::Binary:
      return kMaxFieldBytes;
    default:
      return 8;
  }
}

// Does a value of `size` bytes fit the element's type (RFC 8794 §7)? A value that does not stays opaque.
bool value_fits(const EbmlElementDef& def, uint64_t size) {
  switch (def.type) {
    case EbmlType::UInteger:
    case EbmlType::Integer:
      return size <= 8;
    case EbmlType::Float:
      return size == 0 || size == 4 || size == 8;
    case EbmlType::Date:
      return size == 0 || size == 8;
    case EbmlType::Binary:
      return size <= kMaxFieldBytes;
    default:
      return true;
  }
}

// Decodes the value of a leaf element of `size` payload bytes (already read into `payload`, whose length is
// min(size, the bytes kept)). Sets either a Field or the payload span of `node`.
void decode_leaf(fb::BoxNodeT& node, const EbmlElementDef* def, uint64_t data_begin, uint64_t size,
                 std::span<const uint8_t> payload) {
  const uint64_t hlen = node.header_length;
  const auto opaque = [&] { node.payload_span = std::make_unique<fb::ByteSpan>(data_begin, size); };
  if (def == nullptr || def->id == kIdVoid || def->id == kIdCrc32 || size > kMaxFieldSpanBytes ||
      !value_fits(*def, size)) {
    opaque();
    return;
  }
  switch (def->type) {
    case EbmlType::UInteger:
    case EbmlType::Integer: {
      const bool is_signed = def->type == EbmlType::Integer;
      auto f = make_field(*def, is_signed ? fb::SyntaxValueKind::Int : fb::SyntaxValueKind::UInt, hlen, size);
      if (is_signed) {
        f->ivalue = size == 0 ? default_number<int64_t>(*def) : be_int(payload);
      } else {
        f->uvalue = size == 0 ? default_number<uint64_t>(*def) : be_uint(payload);
      }
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Float: {
      auto f = make_field(*def, fb::SyntaxValueKind::Bytes, hlen, size);
      std::string text;
      if (size == 4) {
        text = float_text(std::bit_cast<float>(static_cast<uint32_t>(be_uint(payload))));
      } else if (size == 8) {
        text = float_text(std::bit_cast<double>(be_uint(payload)));
      } else {
        text = float_text(0.0);
      }
      f->bytes.assign(payload.begin(), payload.end());
      f->svalue = std::move(text);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Date: {
      auto f = make_field(*def, fb::SyntaxValueKind::Int, hlen, size);
      f->ivalue = be_int(payload);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::String:
    case EbmlType::Utf8: {
      auto f = make_field(*def, fb::SyntaxValueKind::String, hlen, size);
      f->svalue = clean_text(payload, def->type == EbmlType::Utf8);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Binary: {
      auto f = make_field(*def, fb::SyntaxValueKind::Bytes, hlen, size);
      f->bytes.assign(payload.begin(), payload.end());
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Master:
      return;
  }
}

constexpr std::array<uint32_t, 256> make_crc_table() {
  std::array<uint32_t, 256> t{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) {
      c = (c & 1U) != 0 ? 0xEDB88320U ^ (c >> 1U) : c >> 1U;
    }
    t[i] = c;
  }
  return t;
}
constexpr std::array<uint32_t, 256> kCrcTable = make_crc_table();

// Walk state shared by one walk() or expand_node() call.
struct Ctx {
  const io::RandomAccessFile& file;
  uint64_t nodes = 0;
  bool bound_hit = false;
};

// Checks the CRC-32 child of a master whose payload is [begin, end): the first element must be `BF 84 <4 bytes>`
// and covers every byte after it up to the end of the master. Returns false on a mismatch.
bool crc_ok(const Ctx& ctx, uint64_t begin, uint64_t end) {
  if (end < begin + 6 || end - begin - 6 > kMaxCrcBytes) {
    return true;
  }
  std::array<uint8_t, 6> head{};
  if (ctx.file.read(begin, head.size(), head.data()) != head.size() || head[0] != kIdCrc32 || head[1] != 0x84) {
    return true;
  }
  const uint32_t stored = static_cast<uint32_t>(head[2]) | (static_cast<uint32_t>(head[3]) << 8U) |
                          (static_cast<uint32_t>(head[4]) << 16U) | (static_cast<uint32_t>(head[5]) << 24U);
  uint32_t crc = 0xFFFFFFFFU;
  std::vector<uint8_t> buf(kCrcChunk);
  for (uint64_t pos = begin + 6; pos < end;) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), end - pos));
    const size_t got = ctx.file.read(pos, want, buf.data());
    if (got == 0) {
      return true;  // the file shrank under us: nothing to compare
    }
    for (size_t i = 0; i < got; ++i) {
      crc = kCrcTable[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8U);
    }
    pos += got;
  }
  return (crc ^ 0xFFFFFFFFU) == stored;
}

enum class HeaderStatus : uint8_t { Ok, BadId, BadSize, Truncated };

struct Header {
  HeaderStatus status = HeaderStatus::Truncated;
  uint32_t id = 0;
  unsigned length = 0;  // id + size bytes
  uint64_t size = 0;
  bool unknown_size = false;
};

// The element header at `pos`; only bytes before `limit` count.
Header read_header(const Ctx& ctx, uint64_t pos, uint64_t limit) {
  Header h;
  std::array<uint8_t, kHeaderProbe> buf{};
  const size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), limit - pos));
  const size_t got = ctx.file.read(pos, want, buf.data());
  const std::span<const uint8_t> bytes(buf.data(), got);
  const Vint id = read_element_id(bytes);
  if (id.status == VintStatus::Invalid) {
    h.status = HeaderStatus::BadId;
    return h;
  }
  if (id.status == VintStatus::Truncated) {
    h.status = HeaderStatus::Truncated;
    return h;
  }
  const Vint size = read_element_size(bytes.subspan(id.length));
  if (size.status == VintStatus::Invalid) {
    h.status = HeaderStatus::BadSize;
    return h;
  }
  if (size.status == VintStatus::Truncated) {
    h.status = HeaderStatus::Truncated;
    return h;
  }
  h.status = HeaderStatus::Ok;
  h.id = static_cast<uint32_t>(id.with_marker);
  h.length = id.length + size.length;
  h.size = size.value;
  h.unknown_size = size.all_ones;
  return h;
}

// The end of an unknown-size Cluster whose children start at `pos`: the first header that is not a child of the
// Cluster (or cannot be decoded: the caller reports it, it lies outside the Cluster), or `end`. Children are hopped
// by their sizes; a child that runs past `end` is clamped, expand_node() reports it.
uint64_t scan_unknown_end(const Ctx& ctx, const EbmlElementDef& cluster, uint64_t pos, uint64_t end) {
  while (pos < end) {
    const Header h = read_header(ctx, pos, end);
    if (h.status != HeaderStatus::Ok) {
      return pos;
    }
    const EbmlElementDef* def = lookup(h.id);
    if (def != nullptr && !is_child_of(cluster, *def)) {
      return pos;
    }
    if (h.unknown_size || h.size > end - pos - h.length) {
      return end;
    }
    pos += h.length + h.size;
  }
  return end;
}

// Does `b` start with one of the four-byte `ids` followed by a size that decodes and fits in `room` bytes?
bool level1_at(std::span<const uint8_t> b, const std::vector<uint32_t>& ids, uint64_t room) {
  if (b.size() < 4 || (b[0] & 0xF0U) != 0x10U) {  // every four-byte id starts with 0001xxxx
    return false;
  }
  const uint32_t id = (static_cast<uint32_t>(b[0]) << 24U) | (static_cast<uint32_t>(b[1]) << 16U) |
                      (static_cast<uint32_t>(b[2]) << 8U) | b[3];
  if (std::ranges::find(ids, id) == ids.end()) {
    return false;
  }
  const Vint size = read_element_size(b.subspan(4));
  return size.status == VintStatus::Ok &&
         (size.all_ones || (room >= 4 + size.length && size.value <= room - 4 - size.length));
}

// After an undecodable header inside `parent`: the first offset in (from, end) where one of the parent's four-byte
// child ids (the level-1 ids of a Segment) is followed by a size that decodes and fits, or nullopt. This is how mkvinfo
// resyncs to the next level-1 element; ids of one to three bytes are too short to be told from junk.
std::optional<uint64_t> resync(const Ctx& ctx, const EbmlElementDef& parent, uint64_t from, uint64_t end) {
  std::vector<uint32_t> ids;
  for (const EbmlElementDef& d : ebml_elements()) {
    if (d.id >= 0x01000000U && parent_path(d.path) == std::string_view(parent.path)) {
      ids.push_back(d.id);
    }
  }
  constexpr size_t kChunk = 1U << 16;
  std::vector<uint8_t> buf(kChunk + 4 + kMaxSizeLength);
  for (uint64_t base = from; base < end;) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), end - base));
    const size_t got = ctx.file.read(base, want, buf.data());
    if (got < 4) {
      return std::nullopt;
    }
    const size_t last = std::min(got - 4, kChunk - 1);
    for (size_t i = 0; i <= last; ++i) {
      if (level1_at(std::span<const uint8_t>(buf).first(got).subspan(i), ids, end - (base + i))) {
        return base + i;
      }
    }
    if (got < buf.size()) {
      return std::nullopt;
    }
    base += kChunk;
  }
  return std::nullopt;
}

struct Level {
  BoxNodes& nodes;
  DiagList& diags;  // findings that belong to the enclosing element (or the tree)
  uint64_t base;    // file offset the diagnostics' spans count from
};

uint64_t walk_level(Ctx& ctx, uint64_t pos, uint64_t end, const EbmlElementDef* parent, bool parent_unknown,
                    unsigned depth, Level& out);

// Builds the node of the element whose header `h` is at `pos` and returns the offset after it.
// NOLINTNEXTLINE(misc-no-recursion)
uint64_t build_node(Ctx& ctx, const Header& h, uint64_t pos, uint64_t end, unsigned depth, Level& out) {
  const EbmlElementDef* def = lookup(h.id);
  auto node = std::make_unique<fb::BoxNodeT>();
  node->fourcc = id_string(h.id);
  node->header_length = static_cast<uint8_t>(h.length);
  node->description = def != nullptr ? def->name : "Unknown";
  node->spec_ref = spec_ref_of(def);
  const uint64_t data_begin = pos + h.length;
  const std::string idtxt = node->fourcc;
  if (def == nullptr) {
    node->diagnostics.push_back(
        make_diag(DiagCode::CNT_EBML_0005, "element id " + idtxt + " is not in the Matroska schema" + at(pos), 0));
  }

  const bool master = def != nullptr && def->type == EbmlType::Master;
  const bool unknown_ok = h.unknown_size && def != nullptr && def->unknown_size_allowed && master;
  uint64_t data_end = end;
  if (h.unknown_size) {
    if (!unknown_ok) {
      node->diagnostics.push_back(make_diag(DiagCode::CNT_EBML_0002,
                                            "unknown-size element " + idtxt + " outside Segment/Cluster" + at(pos), 0));
    }
  } else if (h.size > end - data_begin) {
    node->diagnostics.push_back(make_diag(
        DiagCode::CNT_EBML_0003, "element " + idtxt + " extends past its parent or the end of the file" + at(pos), 0));
  } else {
    data_end = data_begin + h.size;
  }

  const bool lazy = master && h.id == kIdCluster;
  if (master && !lazy && depth < kMaxDepth) {
    Level inner{node->children, node->diagnostics, pos};
    const uint64_t stop = walk_level(ctx, data_begin, data_end, def, unknown_ok, depth + 1, inner);
    if (unknown_ok) {
      data_end = stop;
    }
  } else if (lazy) {
    if (unknown_ok) {
      data_end = scan_unknown_end(ctx, *def, data_begin, data_end);
    }
  } else if (master) {
    ctx.bound_hit = true;  // too deep stays opaque; CNT-EBML-0007 is emitted from WI-4.202
    node->payload_span = std::make_unique<fb::ByteSpan>(data_begin, data_end - data_begin);
  } else {
    const uint64_t size = data_end - data_begin;
    const size_t keep = static_cast<size_t>(std::min<uint64_t>(size, bytes_to_keep(def)));
    std::array<uint8_t, kMaxFieldBytes> small{};
    std::vector<uint8_t> big;
    uint8_t* dst = small.data();
    if (keep > small.size()) {
      big.resize(keep);
      dst = big.data();
    }
    const size_t got = keep > 0 ? ctx.file.read(data_begin, keep, dst) : 0;
    decode_leaf(*node, def, data_begin, size, std::span<const uint8_t>(dst, got));
  }

  node->file_span = std::make_unique<fb::ByteSpan>(pos, data_end - pos);
  if (master && !lazy && !h.unknown_size && !crc_ok(ctx, data_begin, data_end)) {
    node->diagnostics.push_back(make_diag(DiagCode::CNT_EBML_0004, "CRC-32 mismatch in master " + idtxt + at(pos), 0));
  }
  out.nodes.push_back(std::move(node));
  return data_end;
}

// An undecodable header at `pos`: reports it on `out`. Returns the offset the level continues at, or nullopt when the
// level ends (the second member of the pair is then the offset it ends at).
std::pair<bool, uint64_t> bad_header(const Ctx& ctx, const Header& h, uint64_t pos, uint64_t end,
                                     const EbmlElementDef* parent, Level& out) {
  if (h.status == HeaderStatus::Truncated) {
    out.diags.push_back(make_diag(DiagCode::CNT_EBML_0003,
                                  "element header" + at(pos) + " extends past its parent or the end of the file",
                                  pos - out.base));
    return {false, end};
  }
  std::string what =
      std::string(h.status == HeaderStatus::BadId ? "invalid element id" : "invalid element size") + at(pos);
  const auto next = parent != nullptr ? resync(ctx, *parent, pos + 1, end) : std::nullopt;
  if (next) {
    what += "; resynchronised at offset " + std::to_string(*next);
  }
  out.diags.push_back(make_diag(DiagCode::CNT_EBML_0001, std::move(what), pos - out.base));
  // Without a resync target nothing after the header can be trusted: the bytes stay outside every node.
  return next ? std::pair<bool, uint64_t>{true, *next} : std::pair<bool, uint64_t>{false, pos};
}

// Walks the elements in [pos, end). `parent_unknown`: the enclosing element has an unknown size, so the level ends
// at the first element that cannot be its child (the offset of that element is returned, it is not consumed).
// NOLINTNEXTLINE(misc-no-recursion)
uint64_t walk_level(Ctx& ctx, uint64_t pos, uint64_t end, const EbmlElementDef* parent, bool parent_unknown,
                    unsigned depth, Level& out) {
  while (pos < end) {
    if (ctx.nodes >= kMaxNodes) {
      ctx.bound_hit = true;
      return end;
    }
    const Header h = read_header(ctx, pos, end);
    if (h.status != HeaderStatus::Ok) {
      const auto [resumed, next] = bad_header(ctx, h, pos, end, parent, out);
      if (!resumed) {
        return next;
      }
      pos = next;
      continue;
    }
    if (parent_unknown && parent != nullptr) {
      const EbmlElementDef* def = lookup(h.id);
      if (def != nullptr && !is_child_of(*parent, *def)) {
        return pos;
      }
    }
    ++ctx.nodes;
    pos = build_node(ctx, h, pos, end, depth, out);
  }
  return end;
}

void add_unique(fb::BoxNodeT& node, std::unique_ptr<fb::DiagnosticT> d) {
  for (const auto& e : node.diagnostics) {
    if (e->code == d->code && e->message == d->message) {
      return;
    }
  }
  node.diagnostics.push_back(std::move(d));
}

}  // namespace

Vint read_vint(std::span<const uint8_t> bytes, unsigned max_length) noexcept {
  Vint v;
  max_length = std::clamp(max_length, 1U, 8U);
  if (bytes.empty()) {
    v.status = VintStatus::Truncated;
    v.length = 1;
    return v;
  }
  const uint8_t first = bytes[0];
  if (first == 0) {
    v.status = VintStatus::Invalid;
    v.length = 9;  // the marker is beyond the eighth byte
    return v;
  }
  const unsigned len = static_cast<unsigned>(std::countl_zero(first)) + 1U;
  v.length = len;
  if (len > max_length) {
    v.status = VintStatus::Invalid;
    return v;
  }
  if (bytes.size() < len) {
    v.status = VintStatus::Truncated;
    return v;
  }
  uint64_t value = first & (0xFFU >> len);
  for (unsigned i = 1; i < len; ++i) {
    value = (value << 8U) | bytes[i];
  }
  const uint64_t marker = 1ULL << (7U * len);
  v.status = VintStatus::Ok;
  v.value = value;
  v.with_marker = value | marker;
  v.all_ones = value == marker - 1U;
  return v;
}

std::string id_string(uint32_t id) {
  unsigned digits = 2;
  while (digits < 8 && (id >> (4U * digits)) != 0) {
    digits += 2;
  }
  std::array<char, 16> buf{};
  const int n = std::snprintf(buf.data(), buf.size(), "0x%0*X", static_cast<int>(digits), id);
  return {buf.data(), n > 0 ? static_cast<size_t>(n) : 0U};
}

WalkResult walk(const io::RandomAccessFile& file) {
  WalkResult r;
  Ctx ctx{file};
  Level top{r.top_level, r.diagnostics, 0};
  (void)walk_level(ctx, 0, file.size(), nullptr, false, 0, top);
  r.bound_hit = ctx.bound_hit;
  return r;
}

bool is_cluster(const fb::BoxNodeT& node) noexcept {
  return node.fourcc == "0x1F43B675";
}

void expand_node(const io::RandomAccessFile& file, fb::BoxNodeT& node) {
  if (!is_cluster(node) || !node.file_span) {
    return;
  }
  const uint64_t begin = node.file_span->offset() + node.header_length;
  const uint64_t end = node.file_span->offset() + node.file_span->length();
  node.children.clear();
  Ctx ctx{file};
  DiagList found;
  Level inner{node.children, found, node.file_span->offset()};
  (void)walk_level(ctx, begin, end, lookup(kIdCluster), false, 2, inner);
  for (auto& d : found) {
    add_unique(node, std::move(d));
  }
  // The CRC-32 child is the first element of the Cluster; a Cluster without a known end of its own is checked too, as
  // the scan fixed its extent.
  if (!crc_ok(ctx, begin, end)) {
    add_unique(node, make_diag(DiagCode::CNT_EBML_0004,
                               "CRC-32 mismatch in master " + node.fourcc + at(node.file_span->offset()), 0));
  }
}

}  // namespace ovt::container::ebml
