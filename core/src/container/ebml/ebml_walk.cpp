// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The EBML reader core (chapter 08 §8.6.7, WI-4.201). Source of truth: RFC 8794 (EBML: variable-size integers §4,
// element ids §5, data sizes §6, unknown sizes §6.2, element types §7, CRC-32 §11.3.1) and RFC 9559 (Matroska: the
// Segment and Cluster may have an unknown size).
//
// SPEC-ASSUMPTION(#1213): see ebml_walk.hpp for the list of answers proposed in that issue.

#include "container/ebml/ebml_walk.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

#include "container/diagnostics.h"
#include "container/ebml/ebml_schema.h"

namespace ovt::container::ebml {

namespace {

constexpr size_t kHeaderProbe = kMaxIdLength + kMaxSizeLength;  // bytes read to decode one element header
constexpr size_t kCrcChunk = 1U << 16;
constexpr uint64_t kMaxFieldSpanBytes = 1ULL << 27;  // BitSpan.bit_length is 32 bits

uint64_t to_bits(uint64_t bytes) {
  return bytes * 8U;
}

std::unique_ptr<fb::DiagnosticT> make_diag(DiagCode code, std::string message, uint64_t rel_byte_offset) {
  const DiagInfo& info = diag(code);
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(info.severity);
  d->code = std::string(info.code);
  d->message = std::move(message);
  d->span = std::make_unique<fb::BitSpan>(to_bits(rel_byte_offset), 0U);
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

// ---- values ----------------------------------------------------------------------------------------------------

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

// Length of the well-formed UTF-8 sequence at the start of `s` (0 when ill-formed).
size_t utf8_sequence(std::string_view s) {
  const auto b0 = static_cast<uint8_t>(s[0]);
  size_t n = 0;
  uint32_t min = 0;
  uint32_t cp = 0;
  if (b0 < 0x80) {
    return 1;
  }
  if ((b0 & 0xE0U) == 0xC0U) {
    n = 2;
    min = 0x80;
    cp = b0 & 0x1FU;
  } else if ((b0 & 0xF0U) == 0xE0U) {
    n = 3;
    min = 0x800;
    cp = b0 & 0x0FU;
  } else if ((b0 & 0xF8U) == 0xF0U) {
    n = 4;
    min = 0x10000;
    cp = b0 & 0x07U;
  } else {
    return 0;
  }
  if (s.size() < n) {
    return 0;
  }
  for (size_t i = 1; i < n; ++i) {
    const auto b = static_cast<uint8_t>(s[i]);
    if ((b & 0xC0U) != 0x80U) {
      return 0;
    }
    cp = (cp << 6U) | (b & 0x3FU);
  }
  if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    return 0;
  }
  return n;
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

// "2010-08-21 07:23:03 UTC" for a Date element (nanoseconds since 2001-01-01T00:00:00 UTC).
std::string date_text(int64_t ns) {
  constexpr int64_t kUnixAt2001 = 978307200;
  int64_t sec = ns / 1'000'000'000;
  if (ns % 1'000'000'000 < 0) {
    --sec;
  }
  const int64_t unix_s = kUnixAt2001 + sec;
  int64_t days = unix_s / 86400;
  int64_t rem = unix_s % 86400;
  if (rem < 0) {
    rem += 86400;
    --days;
  }
  // civil_from_days (H. Hinnant)
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const auto doe = static_cast<uint64_t>(days - era * 146097);
  const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t y = static_cast<int64_t>(yoe) + era * 400;
  const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint64_t mp = (5 * doy + 2) / 153;
  const uint64_t d = doy - (153 * mp + 2) / 5 + 1;
  const uint64_t m = mp < 10 ? mp + 3 : mp - 9;
  std::array<char, 64> buf{};
  const int64_t year = y + (m <= 2 ? 1 : 0);
  const int n =
      std::snprintf(buf.data(), buf.size(), "%04lld-%02u-%02u %02u:%02u:%02u UTC", static_cast<long long>(year),
                    static_cast<unsigned>(m), static_cast<unsigned>(d), static_cast<unsigned>(rem / 3600),
                    static_cast<unsigned>(rem % 3600 / 60), static_cast<unsigned>(rem % 60));
  return {buf.data(), n > 0 ? static_cast<size_t>(n) : 0U};
}

std::string float_text(double v) {
  std::array<char, 64> buf{};
  const auto r = std::to_chars(buf.data(), buf.data() + buf.size(), v);
  return {buf.data(), r.ec == std::errc() ? r.ptr : buf.data()};
}

std::unique_ptr<fb::FieldT> make_field(const EbmlElementDef& def, fb::SyntaxValueKind kind, uint64_t byte_offset,
                                       uint64_t byte_len) {
  auto f = std::make_unique<fb::FieldT>();
  f->name = def.name;
  f->kind = kind;
  f->span = std::make_unique<fb::BitSpan>(to_bits(byte_offset), static_cast<uint32_t>(to_bits(byte_len)));
  f->spec_ref = spec_ref_of(&def);
  return f;
}

uint64_t default_uint(const EbmlElementDef& def) {
  uint64_t v = 0;
  if (def.default_value != nullptr) {
    const std::string_view s(def.default_value);
    (void)std::from_chars(s.data(), s.data() + s.size(), v);
  }
  return v;
}

int64_t default_int(const EbmlElementDef& def) {
  int64_t v = 0;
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

// Decodes the value of a leaf element of `size` payload bytes (already read into `payload`, whose length is
// min(size, the bytes kept)). Sets either a Field or the payload span of `node`.
void decode_leaf(fb::BoxNodeT& node, const EbmlElementDef* def, uint64_t data_begin, uint64_t size,
                 std::span<const uint8_t> payload) {
  const uint64_t hlen = node.header_length;
  const auto opaque = [&] { node.payload_span = std::make_unique<fb::ByteSpan>(data_begin, size); };
  if (def == nullptr || def->id == kIdVoid || def->id == kIdCrc32 || size > kMaxFieldSpanBytes) {
    opaque();
    return;
  }
  switch (def->type) {
    case EbmlType::UInteger: {
      if (size > 8) {
        opaque();
        return;
      }
      auto f = make_field(*def, fb::SyntaxValueKind::UInt, hlen, size);
      f->uvalue = size == 0 ? default_uint(*def) : be_uint(payload);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Integer: {
      if (size > 8) {
        opaque();
        return;
      }
      auto f = make_field(*def, fb::SyntaxValueKind::Int, hlen, size);
      f->ivalue = size == 0 ? default_int(*def) : be_int(payload);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Float: {
      if (size != 0 && size != 4 && size != 8) {
        opaque();
        return;
      }
      auto f = make_field(*def, fb::SyntaxValueKind::Bytes, hlen, size);
      double v = 0;
      if (size == 4) {
        v = std::bit_cast<float>(static_cast<uint32_t>(be_uint(payload)));
      } else if (size == 8) {
        v = std::bit_cast<double>(be_uint(payload));
      }
      f->bytes.assign(payload.begin(), payload.end());
      f->svalue = float_text(v);
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Date: {
      if (size != 0 && size != 8) {
        opaque();
        return;
      }
      auto f = make_field(*def, fb::SyntaxValueKind::Int, hlen, size);
      f->ivalue = be_int(payload);
      f->svalue = date_text(f->ivalue);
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
      if (size > kMaxFieldBytes) {
        opaque();
        return;
      }
      auto f = make_field(*def, fb::SyntaxValueKind::Bytes, hlen, size);
      f->bytes.assign(payload.begin(), payload.end());
      node.fields.push_back(std::move(f));
      return;
    }
    case EbmlType::Master:
      return;
  }
}

// ---- CRC-32 (RFC 8794 §11.3.1) ------------------------------------------------------------------------------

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

// ---- the walk ----------------------------------------------------------------------------------------------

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

// After an undecodable header inside `parent`: the first offset in (from, end) where one of the parent's four-byte
// child ids (the level-1 ids of a Segment) is followed by a decodable size, or nullopt. This is how mkvinfo resyncs
// to the next level-1 element; ids of one to three bytes are too short to be told from junk.
std::optional<uint64_t> resync(const Ctx& ctx, const EbmlElementDef& parent, uint64_t from, uint64_t end) {
  std::vector<uint32_t> ids;
  for (const EbmlElementDef& d : ebml_elements()) {
    if (d.id >= 0x01000000U && parent_path(d.path) == std::string_view(parent.path)) {
      ids.push_back(d.id);
    }
  }
  if (ids.empty()) {
    return std::nullopt;
  }
  constexpr size_t kChunk = 1U << 16;
  constexpr size_t kLook = 4 + kMaxSizeLength;
  std::vector<uint8_t> buf(kChunk + kLook);
  for (uint64_t base = from; base < end;) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(buf.size(), end - base));
    const size_t got = ctx.file.read(base, want, buf.data());
    if (got < 4) {
      return std::nullopt;
    }
    const size_t last = std::min(got - 4, kChunk - 1);
    for (size_t i = 0; i <= last; ++i) {
      if ((buf[i] & 0xF0U) == 0x10U) {  // every four-byte id starts with 0001xxxx
        const uint32_t id = (static_cast<uint32_t>(buf[i]) << 24U) | (static_cast<uint32_t>(buf[i + 1]) << 16U) |
                            (static_cast<uint32_t>(buf[i + 2]) << 8U) | buf[i + 3];
        if (std::ranges::find(ids, id) != ids.end() &&
            read_element_size(std::span<const uint8_t>(buf).subspan(i + 4, got - i - 4)).status == VintStatus::Ok) {
          return base + i;
        }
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
    ctx.bound_hit = true;  // nesting deeper than kMaxDepth: the payload stays opaque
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

// Walks the elements in [pos, end). `parent_unknown`: the enclosing element has an unknown size, so the level ends
// at the first element that cannot be its child (the offset of that element is returned, it is not consumed).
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

const EbmlElementDef* cluster_def() {
  return lookup(kIdCluster);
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
  (void)walk_level(ctx, begin, end, cluster_def(), false, 2, inner);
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

// NOLINTNEXTLINE(misc-no-recursion)
fb::BoxNodeT* find_node(BoxNodes& nodes, uint64_t offset) noexcept {
  for (auto& n : nodes) {
    if (n->file_span && n->file_span->offset() == offset) {
      return n.get();
    }
    if (n->file_span && offset > n->file_span->offset() && offset < n->file_span->offset() + n->file_span->length()) {
      if (fb::BoxNodeT* hit = find_node(n->children, offset)) {
        return hit;
      }
    }
  }
  return nullptr;
}

}  // namespace ovt::container::ebml
