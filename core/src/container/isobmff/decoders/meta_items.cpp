// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group F: metadata and HEIF/AVIF item boxes (chapter 08 §8.3.6, WI-1.214): `pitm`, `iinf` + `infe`
// (v0 to v3, `fdel`), `iloc` (v0 to v2), `ipma`, the `iref` children and the `ipco` properties `ispe`, `pixi`, `irot`,
// `imir`, `auxC`, `rloc`, `lsel`, `a1op` and `a1lx`. `meta` itself is a container the walker prefixes (§8.2.6 rule 4,
// QuickTime `meta` detection included), `idat` is an opaque box, and `colr`, `clap`, `pasp`, `hvcC` and `av1C` are the
// shared decoders of colour_hdr.cpp and codec_config.cpp, which also serve `ipco`.
//
// Contract as in movie.cpp: the walker has read FullBox version/flags, `br` starts at the first field. The cross-box
// checks (CNT-8001, CNT-8003 for `idat`, CNT-8004, CNT-8005) run in check_item_boxes() once the children are walked.

#include "container/isobmff/decoders/meta_items.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

namespace {

constexpr uint64_t kMaxDecodedPayload = 1U << 20;  // the walker's window (box_walk.cpp)

// Stamps `spec_ref` on every top-level field a decoder adds, also when the decoder throws (CNT-1002).
class SpecRefScope {
 public:
  SpecRefScope(FieldBuilder& fb, std::string_view ref) : fb_(fb), first_(fb.node().fields.size()), ref_(ref) {}
  SpecRefScope(const SpecRefScope&) = delete;
  SpecRefScope& operator=(const SpecRefScope&) = delete;
  SpecRefScope(SpecRefScope&&) = delete;
  SpecRefScope& operator=(SpecRefScope&&) = delete;
  // The string assignment can only fail with bad_alloc, which terminates the process anyway.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~SpecRefScope() {
    auto& fields = fb_.node().fields;
    for (size_t i = first_; i < fields.size(); ++i) {
      if (fields[i] && fields[i]->spec_ref.empty()) {
        fields[i]->spec_ref = ref_;
      }
    }
  }

 private:
  FieldBuilder& fb_;
  size_t first_;
  std::string_view ref_;
};

uint8_t version_of(FieldBuilder& fb) {
  const int v = fb.node().version;
  return v < 0 ? 0 : static_cast<uint8_t>(v);
}

uint32_t flags_of(FieldBuilder& fb) {
  const int32_t f = fb.node().flags;
  return f < 0 ? 0U : static_cast<uint32_t>(f);
}

// CNT-1003 for a version above `max_version`; the box is then decoded as `max_version` (§8.2.6 rule 2). Returns the
// version to decode with.
uint8_t effective_version(FieldBuilder& fb, uint8_t max_version) {
  const uint8_t v = version_of(fb);
  if (v <= max_version) {
    return v;
  }
  fb.diag(Severity::Warning, "CNT-1003",
          "unknown " + fb.node().fourcc + " version " + std::to_string(v) + "; decoding as version " +
              std::to_string(max_version));
  return max_version;
}

void check_trailing(FieldBuilder& fb) {
  if (const uint64_t extra = fb.reader().bits_left() / 8U; extra > 0) {
    fb.diag(Severity::Info, "CNT-1005", std::to_string(extra) + " unparsed trailing bytes in " + fb.node().fourcc);
  }
}

bool window_cut(FieldBuilder& fb) {
  return fb.node().file_span && fb.node().file_span->length() > kMaxDecodedPayload;
}

// A String sibling with an empty span at the end of the last field (§8.3 notation of #567).
void derived_sibling(FieldBuilder& fb, std::string_view name, std::string_view text) {
  auto& fields = fb.node().fields;
  uint64_t at = 0;
  if (!fields.empty() && fields.back() && fields.back()->span) {
    at = fields.back()->span->bit_offset() + fields.back()->span->bit_length();
  }
  auto f = std::make_unique<fb::FieldT>();
  f->name = std::string(name);
  f->kind = fb::SyntaxValueKind::String;
  f->svalue = std::string(text);
  f->span = std::make_unique<fb::BitSpan>(at, 0);
  fields.push_back(std::move(f));
}

// A derived number inside the open group `parent` (value in `uvalue`, readable form in `svalue`), empty span at the
// start of the group.
void derived_child(fb::FieldT& parent, std::string_view name, uint64_t value, std::string_view text) {
  auto f = std::make_unique<fb::FieldT>();
  f->name = std::string(name);
  f->kind = fb::SyntaxValueKind::UInt;
  f->uvalue = value;
  f->svalue = std::string(text);
  f->span = std::make_unique<fb::BitSpan>(parent.span ? parent.span->bit_offset() : 0, 0);
  parent.children.push_back(std::move(f));
}

bool add_checked(uint64_t a, uint64_t b, uint64_t& out) {
  if (b > UINT64_MAX - a) {
    return false;
  }
  out = a + b;
  return true;
}

// `nbits` (<= 64) unsigned: a Field when `shown`, else the same bits without recording them (§8.2.5).
uint64_t read_bits(FieldBuilder& fb, bool shown, std::string_view name, unsigned nbits) {
  return shown ? fb.u(name, nbits) : fb.reader().u(nbits);
}

// An item_ID / from_item_ID of 16 or 32 bits.
uint32_t item_id(FieldBuilder& fb, bool wide, std::string_view name = "item_ID") {
  return wide ? fb.u32(name) : fb.u16(name);
}

struct Name {
  std::string_view code;
  std::string_view text;
};

template <size_t N>
std::string_view name_of(const std::array<Name, N>& table, std::string_view code) {
  const auto it = std::ranges::find(table, code, &Name::code);
  return it == table.end() ? std::string_view{} : it->text;
}

// The MP4RA item types the spec lists (`kItemTypes`, §8.3.6); the registry's descriptions are empty until #574 is
// ruled.
constexpr auto kItemTypeNames = std::to_array<Name>({
    {"hvc1", "HEVC coded image"},
    {"av01", "AV1 coded image"},
    {"avc1", "AVC coded image"},
    {"jpeg", "JPEG image"},
    {"grid", "image grid derived image"},
    {"iden", "identity derived image"},
    {"Exif", "Exif metadata"},
    {"iovl", "image overlay derived image"},
    {"tmap", "tone map derived image"},
    {"uri ", "URI-typed item"},
    {"mime", "MIME-typed item (XMP or other)"},
});

constexpr auto kReferenceNames = std::to_array<Name>({
    {"dimg", "derived image"},
    {"thmb", "thumbnail"},
    {"cdsc", "content description"},
    {"auxl", "auxiliary image"},
    {"prem", "pre-multiplied alpha"},
    {"base", "pre-derived coded image"},
    {"iovl", "image overlay input"},
});

std::string_view item_type_text(std::string_view code) {
  const std::string_view d = item_type_description(code);
  return d.empty() ? name_of(kItemTypeNames, code) : d;
}

std::string_view construction_method_name(uint64_t m) {
  constexpr std::array<std::string_view, 3> kNames = {"file offset", "idat offset", "item offset"};
  return m < kNames.size() ? kNames.at(m) : "reserved";
}

uint64_t decode_pitm(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.4");
  item_id(fb, effective_version(fb, 1) == 1);
  check_trailing(fb);
  return 0;
}

uint64_t decode_iinf(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.6");
  if (effective_version(fb, 1) == 1) {
    fb.u32("entry_count");
  } else {
    fb.u16("entry_count");
  }
  return fb.bytes_consumed();  // ContainerWithPrefix: the entries are `infe` child boxes
}

// The version 1 `ItemInfoExtension` of type `fdel` (file delivery, ISO/IEC 14496-12 §8.13.3).
void decode_fdel(FieldBuilder& fb, BitReader& br) {
  fb.group("fdel");
  fb.str_nul("content_location", br.bits_left() / 8U);
  fb.str_nul("content_MD5", br.bits_left() / 8U);
  fb.u64("content_length");
  fb.u64("transfer_length");
  const uint8_t groups = fb.u8("entry_count");
  fb.array("group_ids", groups);
  for (uint8_t i = 0; i < groups; ++i) {
    fb.u32("group_id[" + std::to_string(i) + "]");
  }
  fb.end();
  fb.end();
}

void decode_infe_v01(FieldBuilder& fb, BitReader& br, uint8_t version) {
  item_id(fb, false);
  fb.u16("item_protection_index");
  fb.str_nul("item_name", br.bits_left() / 8U);
  fb.str_nul("content_type", br.bits_left() / 8U);
  if (br.bits_left() >= 8) {
    fb.str_nul("content_encoding", br.bits_left() / 8U);
  }
  if (version == 1 && br.bits_left() >= 32) {
    const FourCC type = fb.fourcc("extension_type");
    if (std::string_view(type.data(), 4) == "fdel") {
      decode_fdel(fb, br);
    }
  }
}

void decode_infe_v23(FieldBuilder& fb, BitReader& br, bool wide) {
  item_id(fb, wide);
  fb.u16("item_protection_index");
  const FourCC type = fb.fourcc("item_type");
  const std::string_view type_sv(type.data(), 4);
  if (const std::string_view d = item_type_text(type_sv); !d.empty()) {
    derived_sibling(fb, "item_type.derived", d);
  }
  fb.str_nul("item_name", br.bits_left() / 8U);
  if (type_sv == "mime") {
    fb.str_nul("content_type", br.bits_left() / 8U);
    if (br.bits_left() >= 8) {
      fb.str_nul("content_encoding", br.bits_left() / 8U);
    }
  } else if (type_sv == "uri ") {
    fb.str_nul("item_uri_type", br.bits_left() / 8U);
  }
}

uint64_t decode_infe(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.6");
  const uint8_t version = effective_version(fb, 3);
  for (auto& f : fb.node().fields) {
    if (f && f->name == "flags") {
      f->svalue = (flags_of(fb) & 1U) != 0 ? "hidden" : "";
      break;
    }
  }
  if (version < 2) {
    decode_infe_v01(fb, br, version);
  } else {
    decode_infe_v23(fb, br, version == 3);
  }
  check_trailing(fb);
  return 0;
}

struct IlocSizes {
  unsigned offset = 0;  // bytes
  unsigned length = 0;
  unsigned base_offset = 0;
  unsigned index = 0;
};

// CNT-8002 when a size field is not 0, 4 or 8. The sizes are bytes; any other width is not decoded.
bool sizes_valid(FieldBuilder& fb, const IlocSizes& s) {
  const auto ok = [](unsigned v) { return v == 0 || v == 4 || v == 8; };
  if (ok(s.offset) && ok(s.length) && ok(s.base_offset) && ok(s.index)) {
    return true;
  }
  fb.diag(Severity::Error, "CNT-8002",
          "iloc size fields offset_size " + std::to_string(s.offset) + ", length_size " + std::to_string(s.length) +
              ", base_offset_size " + std::to_string(s.base_offset) + ", index_size " + std::to_string(s.index) +
              " are not 0, 4 or 8");
  return false;
}

// What the extents of one `iloc` told: the first extent that lies outside the file (construction method 0).
struct IlocBounds {
  uint64_t file_size = 0;
  uint64_t outside = 0;
  uint32_t first_item = 0;
};

// What one `iloc` item read needs besides the builder.
struct IlocItem {
  IlocSizes sizes;
  bool has_index = false;  // version >= 1
  uint32_t id = 0;
  uint64_t method = 0;
  uint64_t base = 0;
  bool shown = false;
};

// Bounds a declared count by what the payload can still hold, with CNT-1014 (silent when the payload is a window).
uint64_t bounded_count(FieldBuilder& fb, uint64_t declared, uint64_t entry_bytes, const std::string& what) {
  if (entry_bytes == 0) {
    return 0;  // nothing to read per entry; do not loop 65535 times for every item
  }
  const uint64_t room = fb.reader().bits_left() / 8U / entry_bytes;
  if (declared <= room) {
    return declared;
  }
  if (!window_cut(fb)) {
    fb.diag(Severity::Error, "CNT-1014",
            what + " declares " + std::to_string(declared) + " entries but holds " + std::to_string(room));
  }
  return room;
}

// One extent; notes the first one that lies outside the file (construction method 0) in `bounds`.
void read_extent(FieldBuilder& fb, const IlocItem& item, bool show, IlocBounds& bounds) {
  fb::FieldT* extent = show ? fb.last_field() : nullptr;
  if (item.has_index && item.sizes.index > 0) {
    read_bits(fb, show, "extent_index", item.sizes.index * 8U);
  }
  const uint64_t offset = item.sizes.offset > 0 ? read_bits(fb, show, "extent_offset", item.sizes.offset * 8U) : 0;
  const uint64_t length = item.sizes.length > 0 ? read_bits(fb, show, "extent_length", item.sizes.length * 8U) : 0;
  uint64_t start = 0;
  uint64_t end = 0;
  const bool fits = add_checked(item.base, offset, start) && add_checked(start, length, end);
  if (item.method == 0 && bounds.file_size > 0 && (!fits || end > bounds.file_size) && bounds.outside++ == 0) {
    bounds.first_item = item.id;
  }
  if (extent != nullptr && fits) {
    derived_child(*extent, item.method == 0 ? "file_offset" : "data_offset", start,
                  construction_method_name(item.method));
    derived_child(*extent, item.method == 0 ? "file_end" : "data_end", end, "");
  }
}

// The extents of one item (inside the open item element when `item.shown`).
void read_extents(FieldBuilder& fb, const IlocItem& item, IlocBounds& bounds) {
  const uint64_t extent_bytes =
      static_cast<uint64_t>(item.has_index ? item.sizes.index : 0U) + item.sizes.offset + item.sizes.length;
  const uint64_t declared = read_bits(fb, item.shown, "extent_count", 16);
  const uint64_t count = bounded_count(fb, declared, extent_bytes, "iloc item " + std::to_string(item.id));
  if (item.shown) {
    fb.array("extents", count);
  }
  for (uint64_t j = 0; j < count; ++j) {
    const auto idx = static_cast<uint32_t>(std::min<uint64_t>(j, UINT32_MAX));
    const bool show = item.shown && FieldBuilder::materialise(idx, static_cast<uint32_t>(count));
    if (show) {
      fb.array_element("extent", idx);
    }
    read_extent(fb, item, show, bounds);
    if (show) {
      fb.end();
    }
  }
  if (item.shown) {
    fb.end();
  }
}

void read_iloc_item(FieldBuilder& fb, IlocItem& item, uint8_t version, IlocBounds& bounds) {
  item.id = static_cast<uint32_t>(read_bits(fb, item.shown, "item_ID", version < 2 ? 16U : 32U));
  item.method = 0;
  if (version >= 1) {
    if (item.shown) {
      fb.reserved(12);
    } else {
      fb.reader().skip_bits(12);
    }
    item.method = read_bits(fb, item.shown, "construction_method", 4);
    if (item.shown) {
      fb.enum_name(construction_method_name(item.method));
    }
  }
  read_bits(fb, item.shown, "data_reference_index", 16);
  item.base = item.sizes.base_offset > 0 ? read_bits(fb, item.shown, "base_offset", item.sizes.base_offset * 8U) : 0;
  read_extents(fb, item, bounds);
}

uint64_t decode_iloc(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.3");
  const uint8_t version = effective_version(fb, 2);
  IlocItem item;
  item.has_index = version >= 1;
  item.sizes.offset = static_cast<unsigned>(fb.u("offset_size", 4));
  item.sizes.length = static_cast<unsigned>(fb.u("length_size", 4));
  item.sizes.base_offset = static_cast<unsigned>(fb.u("base_offset_size", 4));
  if (item.has_index) {
    item.sizes.index = static_cast<unsigned>(fb.u("index_size", 4));
  } else {
    fb.reserved(4);
  }
  const uint32_t declared = version < 2 ? fb.u16("item_count") : fb.u32("item_count");
  if (!sizes_valid(fb, item.sizes)) {
    return 0;
  }
  const uint64_t item_bytes = (version < 2 ? 2U : 4U) + (item.has_index ? 2U : 0U) + 2U + item.sizes.base_offset + 2U;
  const auto count = static_cast<uint32_t>(bounded_count(fb, declared, item_bytes, "iloc"));
  IlocBounds bounds;
  bounds.file_size = ctx.file_size;
  fb.array("items", count);
  for (uint32_t i = 0; i < count; ++i) {
    item.shown = FieldBuilder::materialise(i, count);
    if (item.shown) {
      fb.array_element("item", i);
    }
    read_iloc_item(fb, item, version, bounds);
    if (item.shown) {
      fb.end();
    }
  }
  fb.end();
  if (bounds.outside > 0) {
    fb.diag(Severity::Error, "CNT-8003",
            std::to_string(bounds.outside) + " iloc extent(s) end beyond the file size " +
                std::to_string(bounds.file_size) + ", the first of item " + std::to_string(bounds.first_item));
  }
  if (!window_cut(fb)) {
    check_trailing(fb);
  }
  return 0;
}

// The associations of one `ipma` entry; returns the largest property_index seen.
uint64_t read_ipma_associations(FieldBuilder& fb, bool shown, bool wide_index, uint32_t entry) {
  const auto declared = static_cast<uint32_t>(read_bits(fb, shown, "association_count", 8));
  const auto n =
      static_cast<uint32_t>(bounded_count(fb, declared, wide_index ? 2U : 1U, "ipma entry " + std::to_string(entry)));
  if (shown) {
    fb.array("associations", n);
  }
  uint64_t max_index = 0;
  for (uint32_t j = 0; j < n; ++j) {
    const bool show = shown && FieldBuilder::materialise(j, n);
    if (show) {
      fb.array_element("association", j);
    }
    read_bits(fb, show, "essential", 1);
    max_index = std::max(max_index, read_bits(fb, show, "property_index", wide_index ? 15U : 7U));
    if (show) {
      fb.end();
    }
  }
  if (shown) {
    fb.end();
  }
  return max_index;
}

uint64_t decode_ipma(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.14.3");
  const bool wide_ids = effective_version(fb, 1) == 1;
  const bool wide_index = (flags_of(fb) & 1U) != 0;
  const uint32_t declared = fb.u32("entry_count");
  const auto count = static_cast<uint32_t>(bounded_count(fb, declared, (wide_ids ? 4U : 2U) + 1U, "ipma"));
  uint64_t max_index = 0;
  fb.array("entries", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool shown = FieldBuilder::materialise(i, count);
    if (shown) {
      fb.array_element("entry", i);
    }
    read_bits(fb, shown, "item_ID", wide_ids ? 32U : 16U);
    max_index = std::max(max_index, read_ipma_associations(fb, shown, wide_index, i));
    if (shown) {
      fb.end();
    }
  }
  fb.end();
  // The check that needs the `ipco` sibling sees every association through this summary (check_item_boxes).
  derived_sibling(fb, "max_property_index", "");
  fb.node().fields.back()->kind = fb::SyntaxValueKind::UInt;
  fb.node().fields.back()->uvalue = max_index;
  if (!window_cut(fb)) {
    check_trailing(fb);
  }
  return 0;
}

uint64_t decode_iref_child(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.12");
  const bool wide = ctx.parent != nullptr && ctx.parent->version == 1;
  item_id(fb, wide, "from_item_ID");
  const uint32_t declared = fb.u16("reference_count");
  const uint64_t id_bytes = wide ? 4U : 2U;
  const uint32_t room = static_cast<uint32_t>(std::min<uint64_t>(br.bits_left() / 8U / id_bytes, UINT32_MAX));
  const uint32_t count = std::min(declared, room);
  if (count < declared && !window_cut(fb)) {
    fb.diag(
        Severity::Error, "CNT-1014",
        fb.node().fourcc + " declares " + std::to_string(declared) + " references but holds " + std::to_string(count));
  }
  fb.array("to_item_IDs", count);
  for (uint32_t i = 0; i < count; ++i) {
    if (FieldBuilder::materialise(i, count)) {
      item_id(fb, wide, "to_item_ID[" + std::to_string(i) + "]");
    } else {
      br.skip_bytes(id_bytes);
    }
  }
  fb.end();
  if (const std::string_view d = name_of(kReferenceNames, fb.node().fourcc); !d.empty()) {
    derived_sibling(fb, "reference_type", fb.node().fourcc + ": " + std::string(d));
  }
  check_trailing(fb);
  return 0;
}

uint64_t decode_ispe(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.3");
  effective_version(fb, 0);
  fb.u32("image_width");
  fb.u32("image_height");
  check_trailing(fb);
  return 0;
}

uint64_t decode_pixi(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.6");
  effective_version(fb, 0);
  const auto count = static_cast<uint32_t>(std::min<uint64_t>(fb.u8("num_channels"), br.bits_left() / 8U));
  fb.array("bits_per_channel", count);
  for (uint32_t i = 0; i < count; ++i) {
    fb.u8("bits_per_channel[" + std::to_string(i) + "]");
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

uint64_t decode_irot(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.10");
  fb.reserved(6);
  const uint64_t angle = fb.u("angle", 2);
  fb.derived(std::to_string(angle * 90U) + "° anti-clockwise");
  check_trailing(fb);
  return 0;
}

uint64_t decode_imir(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.12");
  fb.reserved(7);
  const uint64_t axis = fb.u("axis", 1);
  fb.derived(axis == 0 ? "mirror about the vertical axis" : "mirror about the horizontal axis");
  check_trailing(fb);
  return 0;
}

std::string_view aux_type_name(std::string_view urn) {
  if (urn == "urn:mpeg:mpegB:cicp:systems:auxiliary:alpha" || urn == "urn:mpeg:hevc:2015:auxid:1") {
    return "alpha plane";
  }
  if (urn == "urn:mpeg:mpegB:cicp:systems:auxiliary:depth" || urn == "urn:mpeg:hevc:2015:auxid:2") {
    return "depth map";
  }
  return {};
}

uint64_t decode_auxc(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.8");
  effective_version(fb, 0);
  const std::string urn = fb.str_nul("aux_type", br.bits_left() / 8U);
  if (const std::string_view d = aux_type_name(urn); !d.empty()) {
    derived_sibling(fb, "aux_type.derived", d);
  }
  if (br.bits_left() >= 8) {
    fb.bytes("aux_subtype", br.bits_left() / 8U);
  }
  return 0;
}

uint64_t decode_rloc(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.9");
  effective_version(fb, 0);
  fb.u32("horizontal_offset");
  fb.u32("vertical_offset");
  check_trailing(fb);
  return 0;
}

uint64_t decode_lsel(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.11");
  fb.u16("layer_id");
  check_trailing(fb);
  return 0;
}

uint64_t decode_a1op(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "AV1-AVIF §2.3.2.1.1");
  fb.u8("op_index");
  check_trailing(fb);
  return 0;
}

uint64_t decode_a1lx(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "AV1-AVIF §2.3.2.1.2");
  fb.reserved(7);
  const bool large = fb.u("large_size", 1) != 0;
  for (unsigned i = 0; i < 3; ++i) {
    if (large) {
      fb.u32("layer_size[" + std::to_string(i) + "]");
    } else {
      fb.u16("layer_size[" + std::to_string(i) + "]");
    }
  }
  check_trailing(fb);
  return 0;
}

using FieldList = std::vector<std::unique_ptr<fb::FieldT>>;

const fb::FieldT* find_field(const FieldList& fields, std::string_view name) {
  const auto it = std::ranges::find_if(fields, [&](const auto& f) { return f && f->name == name; });
  return it == fields.end() ? nullptr : it->get();
}

uint64_t value_of(const FieldList& fields, std::string_view name, uint64_t fallback = 0) {
  const fb::FieldT* f = find_field(fields, name);
  return f != nullptr ? f->uvalue : fallback;
}

fb::BoxNodeT* find_child(fb::BoxNodeT& node, std::string_view fourcc) {
  const auto it = std::ranges::find_if(node.children, [&](const auto& c) { return c && c->fourcc == fourcc; });
  return it == node.children.end() ? nullptr : it->get();
}

void add_node_diag(fb::BoxNodeT& node, std::string_view code, std::string&& message, const fb::FieldT* at) {
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(Severity::Error);
  d->code = std::string(code);
  d->message = std::move(message);
  if (at != nullptr && at->span) {
    d->span = std::make_unique<fb::BitSpan>(at->span->bit_offset(), at->span->bit_length());
  }
  if (const DiagInfo* info = container::diag(d->code); info != nullptr) {
    d->spec_ref = std::string(info->spec_ref);
  }
  node.diagnostics.push_back(std::move(d));
}

void check_iinf(fb::BoxNodeT& iinf) {
  const fb::FieldT* count = find_field(iinf.fields, "entry_count");
  if (count == nullptr) {
    return;
  }
  const auto found = static_cast<uint64_t>(
      std::ranges::count_if(iinf.children, [](const auto& c) { return c && c->fourcc == "infe"; }));
  if (found != count->uvalue) {
    add_node_diag(iinf, "CNT-8001",
                  "iinf.entry_count is " + std::to_string(count->uvalue) + " but " + std::to_string(found) +
                      " infe boxes were found",
                  count);
  }
}

void resolve_ipma_entry(fb::FieldT& entry, const fb::BoxNodeT& ipco) {
  const fb::FieldT* list = find_field(entry.children, "associations");
  if (list == nullptr) {
    return;
  }
  std::string names;
  for (const auto& a : list->children) {
    if (!a) {
      continue;
    }
    if (const uint64_t i = value_of(a->children, "property_index"); i >= 1 && i <= ipco.children.size()) {
      names += (names.empty() ? "" : ",") + ipco.children[i - 1]->fourcc;  // 1-based, 0 = none
    }
  }
  auto f = std::make_unique<fb::FieldT>();
  f->name = "properties";
  f->kind = fb::SyntaxValueKind::String;
  f->svalue = names;
  f->span = std::make_unique<fb::BitSpan>(entry.span ? entry.span->bit_offset() : 0, 0);
  entry.children.push_back(std::move(f));
}

void check_ipma(fb::BoxNodeT& ipma, const fb::BoxNodeT& ipco) {
  const uint64_t max_index = value_of(ipma.fields, "max_property_index");
  if (max_index > ipco.children.size()) {
    add_node_diag(ipma, "CNT-8004",
                  "ipma names property " + std::to_string(max_index) + " but ipco has " +
                      std::to_string(ipco.children.size()) + " properties",
                  find_field(ipma.fields, "max_property_index"));
  }
  const fb::FieldT* entries = find_field(ipma.fields, "entries");
  if (entries == nullptr) {
    return;
  }
  for (const auto& e : entries->children) {
    if (e) {
      resolve_ipma_entry(*e, ipco);
    }
  }
}

void check_iprp(fb::BoxNodeT& iprp) {
  fb::BoxNodeT* ipco = find_child(iprp, "ipco");
  if (ipco == nullptr) {
    return;
  }
  uint64_t index = 0;
  for (auto& p : ipco->children) {
    if (p) {
      p->description += (p->description.empty() ? "" : " ") + std::string("(property ") + std::to_string(++index) + ")";
    }
  }
  for (auto& c : iprp.children) {
    if (c && c->fourcc == "ipma") {
      check_ipma(*c, *ipco);
    }
  }
}

// The item_IDs the `infe` boxes of `iinf` declare.
std::set<uint64_t> declared_items(const fb::BoxNodeT& iinf) {
  std::set<uint64_t> ids;
  for (const auto& c : iinf.children) {
    if (c && c->fourcc == "infe") {
      ids.insert(value_of(c->fields, "item_ID"));
    }
  }
  return ids;
}

// CNT-8005 on `node` when the item_ID in `f` is not declared.
void flag_unknown_item(fb::BoxNodeT& node, const fb::FieldT* f, const std::set<uint64_t>& items) {
  if (f != nullptr && !items.contains(f->uvalue)) {
    add_node_diag(node, "CNT-8005", node.fourcc + " names item " + std::to_string(f->uvalue) + " that no infe declares",
                  f);
  }
}

void check_references(fb::BoxNodeT& meta, const std::set<uint64_t>& items) {
  if (fb::BoxNodeT* pitm = find_child(meta, "pitm"); pitm != nullptr) {
    flag_unknown_item(*pitm, find_field(pitm->fields, "item_ID"), items);
  }
  const fb::BoxNodeT* iref = find_child(meta, "iref");
  if (iref == nullptr) {
    return;
  }
  for (const auto& r : iref->children) {
    if (!r) {
      continue;
    }
    flag_unknown_item(*r, find_field(r->fields, "from_item_ID"), items);
    if (const fb::FieldT* to = find_field(r->fields, "to_item_IDs"); to != nullptr) {
      for (const auto& t : to->children) {
        flag_unknown_item(*r, t.get(), items);
      }
    }
  }
}

// CNT-8003 for the materialised construction method 1 extents of `iloc` that do not fit the `idat` payload.
void check_idat_extents(fb::BoxNodeT& meta) {
  fb::BoxNodeT* iloc = find_child(meta, "iloc");
  const fb::BoxNodeT* idat = find_child(meta, "idat");
  const fb::FieldT* items = iloc != nullptr ? find_field(iloc->fields, "items") : nullptr;
  if (items == nullptr) {
    return;
  }
  uint64_t idat_size = 0;
  if (idat != nullptr && idat->file_span && idat->file_span->length() >= idat->header_length) {
    idat_size = idat->file_span->length() - idat->header_length;
  }
  for (const auto& item : items->children) {
    if (!item || value_of(item->children, "construction_method") != 1) {
      continue;
    }
    const uint64_t base = value_of(item->children, "base_offset");
    const fb::FieldT* extents = find_field(item->children, "extents");
    if (extents == nullptr) {
      continue;
    }
    for (const auto& e : extents->children) {
      uint64_t start = 0;
      uint64_t end = 0;
      if (e && (!add_checked(base, value_of(e->children, "extent_offset"), start) ||
                !add_checked(start, value_of(e->children, "extent_length"), end) || end > idat_size)) {
        add_node_diag(*iloc, "CNT-8003",
                      "iloc item " + std::to_string(value_of(item->children, "item_ID")) +
                          " has an extent beyond the " + (idat != nullptr ? "idat payload" : "missing idat box"),
                      e.get());
        return;
      }
    }
  }
}

void check_meta(fb::BoxNodeT& meta) {
  if (const fb::BoxNodeT* iinf = find_child(meta, "iinf"); iinf != nullptr) {
    check_references(meta, declared_items(*iinf));
  }
  check_idat_extents(meta);
}

}  // namespace

void check_item_boxes(fb::BoxNodeT& node) {
  if (node.fourcc == "iinf") {
    check_iinf(node);
  } else if (node.fourcc == "iprp") {
    check_iprp(node);
  } else if (node.fourcc == "meta") {
    check_meta(node);
  }
}

// One registration per §8.3.6 row with fields. The `ipco` properties use pattern "*" like the shared colour and codec
// configuration decoders.
OVT_BOX_DECODER("pitm", "*", &decode_pitm)
OVT_BOX_DECODER("iinf", "*", &decode_iinf)
OVT_BOX_DECODER("infe", "*", &decode_infe)
OVT_BOX_DECODER("iloc", "*", &decode_iloc)
OVT_BOX_DECODER("ipma", "*", &decode_ipma)
OVT_BOX_DECODER("iref/*", "*/iref", &decode_iref_child)
OVT_BOX_DECODER("ispe", "*", &decode_ispe)
OVT_BOX_DECODER("pixi", "*", &decode_pixi)
OVT_BOX_DECODER("irot", "*", &decode_irot)
OVT_BOX_DECODER("imir", "*", &decode_imir)
OVT_BOX_DECODER("auxC", "*", &decode_auxc)
OVT_BOX_DECODER("rloc", "*", &decode_rloc)
OVT_BOX_DECODER("lsel", "*", &decode_lsel)
OVT_BOX_DECODER("a1op", "*", &decode_a1op)
OVT_BOX_DECODER("a1lx", "*", &decode_a1lx)

}  // namespace ovt::container::isobmff
