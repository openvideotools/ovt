// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// HEIF/AVIF item index (chapter 08 §8.3.6, WI-4.213). See heif_items.h.

#include "container/isobmff/heif_items.h"

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ovt::container::isobmff {

namespace {

constexpr size_t kMaxBoxRead = size_t{8} << 20;  // payload bytes read from any one `meta` child
constexpr size_t kMaxItems = size_t{1} << 17;    // items indexed per file
constexpr size_t kMaxDerivedPayload = 4096;      // bytes of a `grid`/`iovl` payload read

// Big-endian reader over a byte span. A read past the end fails the cursor and returns 0.
class Cursor {
 public:
  explicit Cursor(std::span<const uint8_t> d) : d_(d) {}
  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] size_t left() const noexcept { return d_.size() - at_; }
  [[nodiscard]] size_t at() const noexcept { return at_; }

  uint64_t u(unsigned bytes) {
    if (bytes > 8 || left() < bytes) {
      ok_ = false;
      at_ = d_.size();
      return 0;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < bytes; ++i) {
      v = (v << 8U) | d_[at_++];
    }
    return v;
  }
  std::string fourcc() {
    std::string s;
    for (unsigned i = 0; i < 4; ++i) {
      s.push_back(static_cast<char>(u(1)));
    }
    return ok_ ? s : std::string{};
  }
  // A NUL-terminated string; ends at the end of the data when there is no terminator.
  std::string cstr() {
    std::string s;
    while (left() > 0) {
      const uint8_t c = d_[at_++];
      if (c == 0) {
        break;
      }
      s.push_back(static_cast<char>(c));
    }
    return s;
  }

 private:
  std::span<const uint8_t> d_;
  size_t at_ = 0;
  bool ok_ = true;
};

std::vector<uint8_t> read_payload(const io::RandomAccessFile& file, const fb::BoxNodeT& n, size_t cap = kMaxBoxRead) {
  if (!n.file_span) {
    return {};
  }
  const uint64_t begin = n.file_span->offset() + n.header_length;
  const uint64_t end = n.file_span->offset() + n.file_span->length();
  if (end < begin) {
    return {};
  }
  std::vector<uint8_t> v(static_cast<size_t>(std::min<uint64_t>(end - begin, cap)));
  v.resize(file.read(begin, v.size(), v.data()));
  return v;
}

const fb::BoxNodeT* find_child(const fb::BoxNodeT& n, std::string_view fourcc) {
  const auto it = std::ranges::find_if(n.children, [&](const auto& c) { return c && c->fourcc == fourcc; });
  return it == n.children.end() ? nullptr : it->get();
}

// Calls `fn(type, payload)` for each box inside `data` (a 32-bit size, a largesize, or size 0 = to the end). Stops at
// the first box that does not fit.
template <class Fn>
void for_each_box(std::span<const uint8_t> data, Fn&& fn) {
  size_t at = 0;
  while (data.size() - at >= 8) {
    Cursor c(data.subspan(at));
    uint64_t size = c.u(4);
    const std::string type = c.fourcc();
    size_t header = 8;
    if (size == 1) {
      size = c.u(8);
      header = 16;
    } else if (size == 0) {
      size = data.size() - at;
    }
    if (!c.ok() || size < header || size > data.size() - at) {
      return;
    }
    fn(type, data.subspan(at + header, static_cast<size_t>(size) - header));
    at += static_cast<size_t>(size);
  }
}

uint64_t add_sat(uint64_t a, uint64_t b) {
  return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

struct IlocExtent {
  uint64_t offset = 0;
  uint64_t length = 0;  // 0: to the end of the resource (14496-12 §8.11.3.3)
};

struct IlocItem {
  uint32_t method = 0;
  uint32_t data_reference = 0;
  uint64_t base = 0;
  std::vector<IlocExtent> extents;
};

struct IlocParse {
  std::map<uint32_t, IlocItem> items;
};

struct IlocSizes {
  unsigned offset = 0;  // bytes
  unsigned length = 0;
  unsigned base = 0;
  unsigned index = 0;
  uint8_t version = 0;
};

// One item of an `iloc`: its fields and extents. False when the data ran out.
bool read_iloc_item(Cursor& c, const IlocSizes& z, uint32_t& id, IlocItem& item) {
  id = static_cast<uint32_t>(c.u(z.version < 2 ? 2 : 4));
  if (z.version >= 1) {
    item.method = static_cast<uint32_t>(c.u(2) & 15U);
  }
  item.data_reference = static_cast<uint32_t>(c.u(2));
  item.base = z.base > 0 ? c.u(z.base) : 0;
  const uint64_t extent_count = c.u(2);
  const size_t extent_bytes = static_cast<size_t>(z.index) + z.offset + z.length;
  for (uint64_t j = 0; j < extent_count && c.ok() && c.left() >= extent_bytes; ++j) {
    if (z.index > 0) {
      c.u(z.index);
    }
    IlocExtent e;
    e.offset = z.offset > 0 ? c.u(z.offset) : 0;
    e.length = z.length > 0 ? c.u(z.length) : 0;
    item.extents.push_back(e);
  }
  return c.ok();
}

IlocParse parse_iloc(std::span<const uint8_t> p) {
  IlocParse out;
  Cursor c(p);
  IlocSizes z;
  z.version = static_cast<uint8_t>(c.u(1));
  c.u(3);
  const auto sizes = static_cast<unsigned>(c.u(1));
  const auto sizes2 = static_cast<unsigned>(c.u(1));
  z.offset = sizes >> 4U;
  z.length = sizes & 15U;
  z.base = sizes2 >> 4U;
  z.index = z.version >= 1 ? sizes2 & 15U : 0U;
  const auto ok_size = [](unsigned v) { return v == 0 || v == 4 || v == 8; };
  if (z.version > 2 || !ok_size(z.offset) || !ok_size(z.length) || !ok_size(z.base) || !ok_size(z.index)) {
    return out;  // CNT-8002 / CNT-1003 report it
  }
  const uint64_t declared = z.version < 2 ? c.u(2) : c.u(4);
  const size_t min_item = (z.version < 2 ? 2U : 4U) + (z.version >= 1 ? 2U : 0U) + 2U + z.base + 2U;
  for (uint64_t i = 0; i < declared && c.ok() && c.left() >= min_item && out.items.size() < kMaxItems; ++i) {
    uint32_t id = 0;
    IlocItem item;
    if (read_iloc_item(c, z, id, item)) {
      out.items.try_emplace(id, std::move(item));  // a repeated item_ID keeps the first
    }
  }
  return out;
}

struct Infe {
  uint32_t id = 0;
  std::string type;
  std::string name;
  bool hidden = false;
};

std::optional<Infe> parse_infe(std::span<const uint8_t> p) {
  Cursor c(p);
  const auto version = static_cast<uint8_t>(c.u(1));
  const auto flags = static_cast<uint32_t>(c.u(3));
  Infe infe;
  infe.hidden = (flags & 1U) != 0;
  infe.id = static_cast<uint32_t>(c.u(version == 3 ? 4 : 2));
  c.u(2);  // item_protection_index
  if (version >= 2) {
    infe.type = c.fourcc();
  }
  infe.name = c.cstr();
  if (!c.ok()) {
    return std::nullopt;
  }
  return infe;
}

struct Ref {
  std::string type;
  uint32_t from = 0;
  std::vector<uint32_t> to;
};

std::vector<Ref> parse_iref(std::span<const uint8_t> p) {
  std::vector<Ref> out;
  if (p.size() < 4) {
    return out;
  }
  const bool wide = p[0] == 1;
  for_each_box(p.subspan(4), [&](const std::string& type, std::span<const uint8_t> body) {
    Cursor c(body);
    Ref r;
    r.type = type;
    r.from = static_cast<uint32_t>(c.u(wide ? 4 : 2));
    const uint64_t count = c.u(2);
    for (uint64_t i = 0; i < count && c.ok() && c.left() >= (wide ? 4U : 2U); ++i) {
      r.to.push_back(static_cast<uint32_t>(c.u(wide ? 4 : 2)));
    }
    if (c.ok()) {
      out.push_back(std::move(r));
    }
  });
  return out;
}

// The `ipma` associations of every item: the 1-based property indices in association order.
using Associations = std::map<uint32_t, std::vector<uint32_t>>;

void parse_ipma(std::span<const uint8_t> p, Associations& out) {
  Cursor c(p);
  const auto version = static_cast<uint8_t>(c.u(1));
  const auto flags = static_cast<uint32_t>(c.u(3));
  const bool wide_index = (flags & 1U) != 0;
  const uint64_t count = c.u(4);
  for (uint64_t i = 0; i < count && c.ok(); ++i) {
    const auto id = static_cast<uint32_t>(c.u(version == 1 ? 4 : 2));
    const uint64_t n = c.u(1);
    std::vector<uint32_t>& list = out[id];
    for (uint64_t j = 0; j < n && c.ok(); ++j) {
      const uint64_t v = c.u(wide_index ? 2 : 1);
      list.push_back(static_cast<uint32_t>(v & (wide_index ? 0x7FFFU : 0x7FU)));
    }
  }
}

struct Property {
  std::string type;
  uint32_t width = 0;  // `ispe`
  uint32_t height = 0;
};

std::vector<Property> parse_ipco(std::span<const uint8_t> p) {
  std::vector<Property> out;
  for_each_box(p, [&](const std::string& type, std::span<const uint8_t> body) {
    Property prop;
    prop.type = type;
    if (type == "ispe" && body.size() >= 12) {
      Cursor c(body);
      c.u(4);
      prop.width = static_cast<uint32_t>(c.u(4));
      prop.height = static_cast<uint32_t>(c.u(4));
    }
    out.push_back(std::move(prop));
  });
  return out;
}

bool is_derived_type(std::string_view type) {
  return type == "grid" || type == "iovl" || type == "iden";
}

// The resolved extents of one item as absolute file spans.
std::vector<fb::ByteSpan> resolve_extents(const IlocItem& item, uint64_t file_size, uint64_t idat_begin,
                                          uint64_t idat_size, bool has_idat) {
  std::vector<fb::ByteSpan> out;
  if (item.data_reference != 0 || item.method > 1 || (item.method == 1 && !has_idat)) {
    return out;
  }
  const uint64_t resource_size = item.method == 0 ? file_size : idat_size;
  const uint64_t origin = item.method == 0 ? 0 : idat_begin;
  for (const IlocExtent& e : item.extents) {
    const uint64_t start = add_sat(item.base, e.offset);
    const uint64_t length = e.length != 0 ? e.length : (start < resource_size ? resource_size - start : 0);
    const uint64_t end = add_sat(start, length);
    if (end > resource_size || start == UINT64_MAX) {
      // An extent outside the resource (CNT-8003). It stays in the list as a span that starts at the end of the file,
      // so that ovt_container_item_bytes answers OVT_E_CORRUPT (#930 item 5, ruled) instead of reading other boxes.
      out.emplace_back(file_size, std::max<uint64_t>(length, 1));
      continue;
    }
    out.emplace_back(origin + start, length);
  }
  return out;
}

// Up to `cap` bytes of the item payload (its extents in order).
std::vector<uint8_t> read_extents(const io::RandomAccessFile& file, const std::vector<fb::ByteSpan>& extents,
                                  size_t cap) {
  std::vector<uint8_t> out;
  for (const fb::ByteSpan& e : extents) {
    if (out.size() >= cap) {
      break;
    }
    const auto want = static_cast<size_t>(std::min<uint64_t>(e.length(), cap - out.size()));
    const size_t at = out.size();
    out.resize(at + want);
    const std::span<uint8_t> room = std::span<uint8_t>(out).subspan(at);
    out.resize(at + file.read(e.offset(), want, room.data()));
  }
  return out;
}

}  // namespace

std::optional<GridPayload> decode_grid(std::span<const uint8_t> payload) {
  Cursor c(payload);
  const uint64_t version = c.u(1);
  const uint64_t flags = c.u(1);
  GridPayload g;
  g.rows = static_cast<uint16_t>(c.u(1) + 1U);
  g.columns = static_cast<uint16_t>(c.u(1) + 1U);
  const unsigned width_bytes = (flags & 1U) != 0 ? 4U : 2U;
  g.output_width = static_cast<uint32_t>(c.u(width_bytes));
  g.output_height = static_cast<uint32_t>(c.u(width_bytes));
  if (!c.ok() || version != 0) {
    return std::nullopt;
  }
  return g;
}

std::optional<OverlayPayload> decode_overlay(std::span<const uint8_t> payload, size_t inputs) {
  Cursor c(payload);
  const uint64_t version = c.u(1);
  const uint64_t flags = c.u(1);
  OverlayPayload o;
  for (uint16_t& v : o.canvas_fill_value) {
    v = static_cast<uint16_t>(c.u(2));
  }
  const unsigned field_bytes = (flags & 1U) != 0 ? 4U : 2U;
  o.output_width = static_cast<uint32_t>(c.u(field_bytes));
  o.output_height = static_cast<uint32_t>(c.u(field_bytes));
  const auto signed_of = [&](uint64_t v) {
    return field_bytes == 4 ? static_cast<int32_t>(static_cast<uint32_t>(v))
                            : static_cast<int32_t>(static_cast<int16_t>(v));
  };
  for (size_t i = 0; i < inputs && c.ok(); ++i) {
    const int32_t h = signed_of(c.u(field_bytes));
    const int32_t v = signed_of(c.u(field_bytes));
    o.offsets.emplace_back(h, v);
  }
  if (!c.ok() || version != 0) {
    return std::nullopt;
  }
  return o;
}

namespace {

// What the boxes of one `meta` say, before the items are assembled.
struct MetaData {
  uint32_t primary = 0;
  std::vector<Infe> infes;
  IlocParse iloc;
  std::vector<Ref> refs;
  Associations associations;
  std::vector<Property> properties;
  uint64_t idat_begin = 0;
  uint64_t idat_size = 0;
  bool has_idat = false;
};

MetaData read_meta(const io::RandomAccessFile& file, const fb::BoxNodeT& meta) {
  const auto payload_of = [&](std::string_view fourcc) {
    const fb::BoxNodeT* b = find_child(meta, fourcc);
    return b == nullptr ? std::vector<uint8_t>{} : read_payload(file, *b);
  };
  MetaData m;
  if (const std::vector<uint8_t> p = payload_of("pitm"); p.size() >= 6) {
    Cursor c(p);
    const uint64_t version = c.u(1);
    c.u(3);
    m.primary = static_cast<uint32_t>(c.u(version == 1 ? 4 : 2));
  }
  if (const std::vector<uint8_t> p = payload_of("iinf"); p.size() >= 6) {
    const size_t header = p[0] == 1 ? 8 : 6;  // FullBox + entry_count
    for_each_box(std::span<const uint8_t>(p).subspan(std::min(header, p.size())),
                 [&](const std::string& type, auto body) {
                   if (auto infe = type == "infe" && m.infes.size() < kMaxItems ? parse_infe(body) : std::nullopt) {
                     m.infes.push_back(std::move(*infe));
                   }
                 });
  }
  m.iloc = parse_iloc(payload_of("iloc"));
  m.refs = parse_iref(payload_of("iref"));
  for_each_box(payload_of("iprp"), [&](const std::string& type, auto body) {
    if (type == "ipco") {
      m.properties = parse_ipco(body);
    } else if (type == "ipma") {
      parse_ipma(body, m.associations);
    }
  });
  if (const fb::BoxNodeT* idat = find_child(meta, "idat"); idat != nullptr && idat->file_span) {
    m.has_idat = idat->file_span->length() >= idat->header_length;
    m.idat_begin = idat->file_span->offset() + idat->header_length;
    m.idat_size = m.has_idat ? idat->file_span->length() - idat->header_length : 0;
  }
  return m;
}

// The properties of `item` in association order; `ispe` gives its size.
void add_properties(const MetaData& m, fb::ItemInfoT& item) {
  const auto a = m.associations.find(item.item_id);
  if (a == m.associations.end()) {
    return;
  }
  for (const uint32_t index : a->second) {
    if (index == 0 || index > m.properties.size()) {
      continue;  // 0 = none; beyond ipco is CNT-8004
    }
    const Property& prop = m.properties[index - 1];
    item.properties.push_back(prop.type);
    if (prop.type == "ispe" && item.width == 0 && item.height == 0) {
      item.width = prop.width;
      item.height = prop.height;
    }
  }
}

void add_references(const std::vector<const Ref*>& group, fb::ItemInfoT& item) {
  for (const Ref* r : group) {
    for (const uint32_t to : r->to) {
      auto ref = std::make_unique<fb::ItemReferenceT>();
      ref->type = r->type;
      ref->to_item_id = to;
      item.references.push_back(std::move(ref));
      if (r->type == "dimg" && is_derived_type(item.type)) {
        item.derived_of.push_back(to);
      }
    }
  }
}

// A derived image without `ispe` takes the size its payload declares (SPEC-ASSUMPTION(#930): the schema says "0
// otherwise", but a `grid`/`iovl` item names its output size in its own payload).
void size_from_payload(const io::RandomAccessFile& file, fb::ItemInfoT& item) {
  if (item.width != 0 || item.height != 0 || (item.type != "grid" && item.type != "iovl")) {
    return;
  }
  const std::vector<uint8_t> payload = read_extents(file, item.extents, kMaxDerivedPayload);
  if (item.type == "grid") {
    if (const auto g = decode_grid(payload)) {
      item.width = g->output_width;
      item.height = g->output_height;
    }
  } else if (const auto o = decode_overlay(payload, item.derived_of.size())) {
    item.width = o->output_width;
    item.height = o->output_height;
  }
}

const fb::BoxNodeT* find_meta(const BoxNodes& top_level) {
  const auto it = std::ranges::find_if(
      top_level, [](const auto& n) { return n && n->fourcc == "meta" && find_child(*n, "iinf") != nullptr; });
  return it == top_level.end() ? nullptr : it->get();
}

}  // namespace

ItemList build_item_index(const io::RandomAccessFile& file, const BoxNodes& top_level) {
  ItemList out;
  const fb::BoxNodeT* meta = find_meta(top_level);
  if (meta == nullptr) {
    return out;
  }
  const MetaData m = read_meta(file, *meta);
  // The `iref` entries by `from_item_ID`, so the item loop is linear in items + references (a crafted file holds up to
  // ~700 000 entries and 131 072 items).
  std::map<uint32_t, std::vector<const Ref*>> refs_by_item;
  for (const Ref& r : m.refs) {
    refs_by_item[r.from].push_back(&r);
  }
  std::set<uint32_t> seen;
  for (const Infe& infe : m.infes) {
    if (!seen.insert(infe.id).second) {
      continue;
    }
    auto item = std::make_unique<fb::ItemInfoT>();
    item->item_id = infe.id;
    item->type = infe.type;
    item->name = infe.name;
    item->is_primary = infe.id == m.primary;
    item->is_hidden = infe.hidden;
    add_properties(m, *item);
    if (const auto group = refs_by_item.find(infe.id); group != refs_by_item.end()) {
      add_references(group->second, *item);
    }
    if (const auto l = m.iloc.items.find(infe.id); l != m.iloc.items.end()) {
      item->extents = resolve_extents(l->second, file.size(), m.idat_begin, m.idat_size, m.has_idat);
    }
    out.push_back(std::move(item));
  }
  for (auto& item : out) {
    size_from_payload(file, *item);
  }
  return out;
}

std::vector<uint8_t> serialise_items(const ItemList& items) {
  fb::ContainerRootT root;
  for (const auto& i : items) {
    root.items.push_back(std::make_unique<fb::ItemInfoT>(*i));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(fb::ContainerRoot::Pack(fbb, &root), fb::ContainerRootIdentifier());
  const std::span<const uint8_t> bytes(fbb.GetBufferPointer(), fbb.GetSize());
  return {bytes.begin(), bytes.end()};
}

}  // namespace ovt::container::isobmff
