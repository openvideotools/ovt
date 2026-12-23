// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group G: user data, iTunes `ilst` and QuickTime `keys` (chapter 08 §8.3.7, WI-1.215): `cprt`, `kind`,
// the Nero `chpl` chapter list, the QuickTime `©xyz` location (ISO 6709) and the other international text list atoms
// (`©nam`...), `name`, the iTunes `ilst` items with their `data`, `mean` and `name` atoms, and the QuickTime `keys`
// table that names the numeric `ilst` items of an `mdta` `meta`.
//
// Contract as in movie.cpp: the walker has read FullBox version/flags, `br` starts at the first field. The `ilst/*`
// decoder reads nothing: the walker walks the `data` children of every `ilst` item (box_walk.cpp), and the decoder
// only names the item. The 3GPP asset boxes (`titl`, `dscp`, `loci`...) are phase 4 and not decoded here.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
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

constexpr uint32_t kMaxTextEntries = 1024;  // international text list entries decoded per box
constexpr uint64_t kChplTicksPerSecond = 10'000'000;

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

bool known_version(FieldBuilder& fb, uint8_t max_version) {
  const uint8_t v = version_of(fb);
  if (v <= max_version) {
    return true;
  }
  fb.diag(Severity::Warning, "CNT-1003",
          "unknown " + fb.node().fourcc + " version " + std::to_string(v) + "; fields not decoded");
  return false;
}

void check_fixed_size_end(FieldBuilder& fb) {
  if (const uint64_t extra = fb.reader().bits_left() / 8U; extra > 0) {
    fb.diag(Severity::Warning, "CNT-1015",
            fb.node().fourcc + " is " + std::to_string(extra) + " bytes larger than its fields");
  }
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

// ---- text helpers ---------------------------------------------------------------------------------------------

void append_utf8(std::string& out, uint32_t cp) {
  if (cp < 0x80U) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800U) {
    out += static_cast<char>(0xC0U | (cp >> 6U));
    out += static_cast<char>(0x80U | (cp & 0x3FU));
  } else if (cp < 0x10000U) {
    out += static_cast<char>(0xE0U | (cp >> 12U));
    out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
    out += static_cast<char>(0x80U | (cp & 0x3FU));
  } else {
    out += static_cast<char>(0xF0U | (cp >> 18U));
    out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU));
    out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
    out += static_cast<char>(0x80U | (cp & 0x3FU));
  }
}

// UTF-16 (any BOM already removed) to UTF-8; an unpaired surrogate becomes U+FFFD. Stops at the first NUL.
std::string utf16_to_utf8(std::span<const uint8_t> in, bool big_endian) {
  std::string out;
  const size_t units = in.size() / 2U;
  const auto unit_at = [&](size_t i) -> uint32_t {
    const uint32_t a = in[2U * i];
    const uint32_t b = in[2U * i + 1U];
    return big_endian ? (a << 8U) | b : (b << 8U) | a;
  };
  for (size_t i = 0; i < units; ++i) {
    uint32_t u = unit_at(i);
    if (u == 0) {
      break;
    }
    if (u >= 0xD800U && u < 0xDC00U && i + 1 < units && unit_at(i + 1) >= 0xDC00U && unit_at(i + 1) < 0xE000U) {
      u = 0x10000U + ((u - 0xD800U) << 10U) + (unit_at(i + 1) - 0xDC00U);
      ++i;
    } else if (u >= 0xD800U && u < 0xE000U) {
      u = 0xFFFDU;
    }
    append_utf8(out, u);
  }
  return out;
}

// Reads `n` bytes as one String field named `name`: UTF-16 when they start with a byte order mark, else UTF-8 up to
// the first NUL (the §8.10.2 `cprt` notice and the iTunes UTF-16 `data` value).
void text_field(FieldBuilder& fb, std::string_view name, uint64_t n, bool utf16_default_be = false) {
  if (n > fb.reader().bits_left() / 8U) {
    fb.str_fixed(name, static_cast<uint32_t>(std::min<uint64_t>(n, UINT32_MAX)));  // throws BR-0001
    return;
  }
  const std::span<const uint8_t> rest = fb.reader().remaining_bytes();
  const bool bom_be = n >= 2 && rest[0] == 0xFE && rest[1] == 0xFF;
  const bool bom_le = n >= 2 && rest[0] == 0xFF && rest[1] == 0xFE;
  if (!bom_be && !bom_le && !utf16_default_be) {
    fb.str_fixed(name, static_cast<uint32_t>(n));
    return;
  }
  const std::span<const uint8_t> view = fb.bytes(name, n);
  const size_t skip = (bom_be || bom_le) ? 2U : 0U;
  fb::FieldT* f = fb.last_field();
  if (f != nullptr) {
    f->kind = fb::SyntaxValueKind::String;
    f->svalue = utf16_to_utf8(view.subspan(skip), !bom_le);
    f->bytes.clear();
  }
}

// Fixed-point text of `v` with `max_decimals` places, trailing zeros trimmed down to `min_decimals` (std::to_chars
// for floating point is not available before macOS 13.3). Values are bounded (degrees, metres, float32/64 items);
// anything that does not fit 18 digits is shown as "out of range".
std::string two_or_more_decimals(double v, int max_decimals, size_t min_decimals) {
  uint64_t scale = 1;
  for (int i = 0; i < max_decimals; ++i) {
    scale *= 10U;
  }
  const double scaled = std::abs(v) * static_cast<double>(scale);
  if (!(scaled < 1e18)) {
    return "out of range";
  }
  const auto r = static_cast<uint64_t>(std::llround(scaled));
  std::string frac = std::to_string(r % scale);
  frac.insert(0, static_cast<size_t>(max_decimals) - frac.size(), '0');
  while (frac.size() > min_decimals && frac.back() == '0') {
    frac.pop_back();
  }
  return std::string(v < 0 && r != 0 ? "-" : "") + std::to_string(r / scale) + "." + frac;
}

// ---- cprt (§8.10.2) and kind (§8.10.4) -----------------------------------------------------------------------

uint64_t decode_cprt(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.10.2");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.lang_packed("language");
  text_field(fb, "notice", fb.reader().bits_left() / 8U);
  return 0;
}

// DASH role scheme values (ISO/IEC 23009-1 §5.8.5.5).
std::string_view dash_role_name(std::string_view value) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kRoles{{
      {"main", "main"},
      {"alternate", "alternate"},
      {"supplementary", "supplementary"},
      {"commentary", "commentary"},
      {"dub", "dubbed"},
      {"emergency", "emergency"},
      {"caption", "caption"},
      {"subtitle", "subtitle"},
      {"sign", "sign language"},
      {"description", "audio description"},
      {"enhanced-audio-intelligibility", "enhanced audio intelligibility"},
      {"forced-subtitle", "forced subtitle"},
  }};
  const auto* const it = std::ranges::find_if(kRoles, [&](const auto& r) { return r.first == value; });
  return it == kRoles.end() ? std::string_view{} : it->second;
}

uint64_t decode_kind(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.10.4");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const std::string scheme = fb.str_nul("schemeURI", fb.reader().bits_left() / 8U);
  const std::string value = fb.str_nul("value", fb.reader().bits_left() / 8U);
  if (scheme == "urn:mpeg:dash:role:2011") {
    const std::string_view role = dash_role_name(value);
    derived_sibling(fb, "value.derived",
                    role.empty() ? "DASH role (unregistered value)" : "DASH role: " + std::string(role));
  }
  check_fixed_size_end(fb);
  return 0;
}

// ---- chpl (Nero chapters) ------------------------------------------------------------------------------------

// 100 ns ticks as seconds with at least three and at most seven decimals ("12.345 s").
std::string ticks_to_seconds(uint64_t ticks) {
  std::string frac = std::to_string(ticks % kChplTicksPerSecond);
  frac.insert(0, 7U - frac.size(), '0');
  while (frac.size() > 3 && frac.back() == '0') {
    frac.pop_back();
  }
  return std::to_string(ticks / kChplTicksPerSecond) + "." + frac + " s";
}

uint64_t decode_chpl(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "Nero Digital (de facto); FFmpeg mov.c mov_read_chpl");
  if (!known_version(fb, 1)) {
    return 0;
  }
  if (version_of(fb) == 1) {
    fb.reserved(32);
  }
  const uint8_t declared = fb.u8("chapter_count");
  fb.array("chapters", declared);
  for (uint32_t i = 0; i < declared; ++i) {
    fb.array_element("chapter", i);
    const uint64_t start = fb.u64("start_time");
    fb.derived(ticks_to_seconds(start));
    const uint8_t len = fb.u8("title_len");
    fb.str_fixed("title", len);
    fb.end();
  }
  fb.end();
  check_fixed_size_end(fb);
  return 0;
}

// ---- ©xyz: ISO 6709 location (QTFF; Apple and Android camera convention) ------------------------------------------

struct Iso6709 {
  double latitude = 0;
  double longitude = 0;
  double altitude = 0;
  bool has_altitude = false;
};

// One signed number of an ISO 6709 string: sign, digits, optional fraction. `int_digits` receives the digits before
// the decimal point. `pos` is advanced past the number.
bool parse_signed(std::string_view s, size_t& pos, double& value, size_t& int_digits) {
  if (pos >= s.size() || (s[pos] != '+' && s[pos] != '-')) {
    return false;
  }
  const bool negative = s[pos] == '-';
  ++pos;
  const size_t begin = pos;
  while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
    ++pos;
  }
  int_digits = pos - begin;
  if (int_digits == 0 || int_digits > 7) {
    return false;
  }
  double v = 0;
  for (size_t i = begin; i < pos; ++i) {
    v = v * 10.0 + static_cast<double>(s[i] - '0');
  }
  if (pos < s.size() && s[pos] == '.') {
    ++pos;
    double scale = 0.1;
    const size_t frac_begin = pos;
    while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
      v += scale * static_cast<double>(s[pos] - '0');
      scale *= 0.1;
      ++pos;
    }
    if (pos == frac_begin) {
      return false;
    }
  }
  value = negative ? -v : v;
  return true;
}

// ISO 6709 Annex D packs degrees, minutes and seconds into one number: ±DD.D, ±DDMM.M or ±DDMMSS.S for a latitude
// (`deg_digits` = 2) and ±DDD.D, ±DDDMM.M or ±DDDMMSS.S for a longitude (3). Returns decimal degrees.
double to_degrees(double packed, size_t int_digits, size_t deg_digits) {
  const double v = std::abs(packed);
  double deg = v;
  if (int_digits == deg_digits + 2U) {
    const double d = std::floor(v / 100.0);
    deg = d + (v - d * 100.0) / 60.0;
  } else if (int_digits == deg_digits + 4U) {
    const double d = std::floor(v / 10000.0);
    const double rem = v - d * 10000.0;
    const double m = std::floor(rem / 100.0);
    deg = d + m / 60.0 + (rem - m * 100.0) / 3600.0;
  }
  return packed < 0 ? -deg : deg;
}

bool parse_iso6709(std::string_view text, Iso6709& out) {
  if (const size_t crs = text.find("CRS"); crs != std::string_view::npos) {
    text = text.substr(0, crs);
  }
  while (!text.empty() && (text.back() == '/' || text.back() == '\0')) {
    text.remove_suffix(1);
  }
  size_t pos = 0;
  double lat = 0;
  double lon = 0;
  size_t lat_digits = 0;
  size_t lon_digits = 0;
  if (!parse_signed(text, pos, lat, lat_digits) || !parse_signed(text, pos, lon, lon_digits)) {
    return false;
  }
  out.latitude = to_degrees(lat, lat_digits, 2);
  out.longitude = to_degrees(lon, lon_digits, 3);
  if (pos < text.size()) {
    size_t alt_digits = 0;
    if (!parse_signed(text, pos, out.altitude, alt_digits) || pos != text.size()) {
      return false;
    }
    out.has_altitude = true;
  }
  return std::abs(out.latitude) <= 90.0 && std::abs(out.longitude) <= 180.0;
}

uint64_t decode_xyz(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "QTFF user data atoms; ISO 6709");
  const uint16_t size = fb.u16("size");
  fb.lang_packed("language");
  const std::string location = fb.str_fixed("location", size);
  Iso6709 loc;
  if (!parse_iso6709(location, loc)) {
    derived_sibling(fb, "location.derived", "not an ISO 6709 location");
    return 0;
  }
  derived_sibling(fb, "latitude", two_or_more_decimals(loc.latitude, 6, 4));
  derived_sibling(fb, "longitude", two_or_more_decimals(loc.longitude, 6, 4));
  if (loc.has_altitude) {
    derived_sibling(fb, "altitude", two_or_more_decimals(loc.altitude, 3, 1));
  }
  return 0;
}

// ---- QuickTime international text list atoms (©nam, ©ART...) -------------------------------------------------

uint64_t decode_text_list(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "QTFF user data atoms");
  uint32_t index = 0;
  while (fb.reader().bits_left() >= 32U && index < kMaxTextEntries) {
    fb.array_element("entry", index);
    const uint16_t size = fb.u16("size");
    fb.lang_packed("language");
    fb.str_fixed("text", size);
    fb.end();
    ++index;
  }
  if (const uint64_t rest = fb.reader().bits_left() / 8U; rest > 0) {
    fb.diag(Severity::Info, "CNT-1005",
            std::to_string(rest) + " unparsed bytes after the last " + fb.node().fourcc + " entry");
  }
  return 0;
}

// `name` in `udta`: the text to the end of the box (QTFF).
uint64_t decode_udta_name(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "QTFF user data atoms");
  text_field(fb, "text", fb.reader().bits_left() / 8U);
  return 0;
}

// `mean` and `name` of an iTunes free-form `----` item: FullBox (version/flags 0), the text to the end.
uint64_t decode_freeform_text(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "iTunes metadata");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.str_fixed("text", static_cast<uint32_t>(fb.reader().bits_left() / 8U));
  return 0;
}

// ---- iTunes ilst items and their data atoms ------------------------------------------------------------------

struct Named {
  std::string_view code;
  std::string_view label;
};

constexpr std::array<Named, 36> kIlstItems{{
    {"\251nam", "title"},          {"\251ART", "artist"},
    {"\251alb", "album"},          {"\251day", "release date"},
    {"\251too", "encoding tool"},  {"\251gen", "genre"},
    {"\251cmt", "comment"},        {"\251wrt", "composer"},
    {"\251grp", "grouping"},       {"\251lyr", "lyrics"},
    {"aART", "album artist"},      {"trkn", "track number"},
    {"disk", "disc number"},       {"tmpo", "tempo (BPM)"},
    {"cpil", "compilation"},       {"pgap", "gapless playback"},
    {"covr", "cover art"},         {"desc", "description"},
    {"ldes", "long description"},  {"tvsh", "TV show"},
    {"tven", "TV episode ID"},     {"tvsn", "TV season"},
    {"tves", "TV episode number"}, {"stik", "media type"},
    {"hdvd", "HD video"},          {"rtng", "content rating"},
    {"purd", "purchase date"},     {"sonm", "sort name"},
    {"soar", "sort artist"},       {"soaa", "sort album artist"},
    {"soal", "sort album"},        {"gnre", "genre (ID3v1 index)"},
    {"cprt", "copyright"},         {"----", "free-form item"},
    {"purl", "podcast URL"},       {"egid", "podcast episode GUID"},
}};

std::string_view ilst_item_label(std::string_view code) {
  const auto* const it = std::ranges::find_if(kIlstItems, [&](const Named& n) { return n.code == code; });
  return it == kIlstItems.end() ? std::string_view{} : it->label;
}

// The `ilst/*` decoder: names the item. A numeric item type (0x00000001...) is the 1-based index of an entry of the
// `keys` box that precedes the `ilst` in the same QuickTime `meta` (§8.3.7); the description becomes the key string.
// The display fourcc of a node (ISO-8859-1 to UTF-8, as the walker writes it) back to its four bytes.
std::string raw_fourcc(const std::string& display) {
  std::string out;
  for (size_t i = 0; i < display.size(); ++i) {
    const auto b = static_cast<uint8_t>(display[i]);
    if (b == 0xC2U && i + 1 < display.size() && static_cast<uint8_t>(display[i + 1]) < 0xC0U) {
      out += display[i + 1];
      ++i;
    } else if (b == 0xC3U && i + 1 < display.size()) {
      out += static_cast<char>(0xC0U | (static_cast<uint8_t>(display[i + 1]) & 0x3FU));
      ++i;
    } else {
      out += display[i];
    }
  }
  return out;
}

uint64_t decode_ilst_item(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  fb::BoxNodeT& node = fb.node();
  const std::string cc = raw_fourcc(node.fourcc);
  const bool numeric = cc.size() == 4 && cc[0] == 0 && cc[1] == 0;
  if (!numeric) {
    const std::string_view label = ilst_item_label(cc);
    node.description = label.empty() ? "iTunes metadata item" : "iTunes metadata item: " + std::string(label);
    return 0;
  }
  const uint32_t index = (static_cast<uint32_t>(static_cast<uint8_t>(cc[2])) << 8U) | static_cast<uint8_t>(cc[3]);
  const size_t count = ctx.meta_keys ? ctx.meta_keys->size() : 0;
  if (index >= 1 && index <= count) {
    const std::string& key = (*ctx.meta_keys)[index - 1U];
    node.description = key;
    derived_sibling(fb, "key_index", std::to_string(index));
    derived_sibling(fb, "key", key);
  } else {
    node.description = "QuickTime metadata item " + std::to_string(index) + " (no such key)";
  }
  return 0;
}

std::string_view well_known_type_name(uint32_t t) {
  switch (t) {
    case 0:
      return "implicit";
    case 1:
      return "UTF-8";
    case 2:
      return "UTF-16BE";
    case 3:
      return "S/JIS";
    case 13:
      return "JPEG";
    case 14:
      return "PNG";
    case 21:
      return "signed integer (big endian)";
    case 22:
      return "unsigned integer (big endian)";
    case 23:
      return "float32 (big endian)";
    case 24:
      return "float64 (big endian)";
    case 27:
      return "BMP";
    case 28:
      return "QuickTime metadata atom";
    case 65:
      return "int8";
    case 66:
      return "int16";
    case 67:
      return "int32";
    case 74:
      return "int64";
    case 75:
      return "uint8";
    case 76:
      return "uint16";
    case 77:
      return "uint32";
    case 78:
      return "uint64";
    default:
      return "unknown";
  }
}

// Size in bytes of a fixed-size integer type, or 0 when the type is not one (or `n` does not match).
unsigned int_bytes(uint32_t type, uint64_t n) {
  switch (type) {
    case 65:
    case 75:
      return n == 1 ? 1U : 0U;
    case 66:
    case 76:
      return n == 2 ? 2U : 0U;
    case 67:
    case 77:
      return n == 4 ? 4U : 0U;
    case 74:
    case 78:
      return n == 8 ? 8U : 0U;
    case 21:
    case 22:
      return (n == 1 || n == 2 || n == 3 || n == 4 || n == 8) ? static_cast<unsigned>(n) : 0U;
    default:
      return 0;
  }
}

bool is_signed_type(uint32_t type) {
  return type == 21 || type == 65 || type == 66 || type == 67 || type == 74;
}

std::string float_text(uint64_t raw, bool wide) {
  double v = 0;
  if (wide) {
    static_assert(sizeof(double) == sizeof(uint64_t));
    std::memcpy(&v, &raw, sizeof v);
  } else {
    float f = 0;
    const auto bits = static_cast<uint32_t>(raw);
    static_assert(sizeof(float) == sizeof(uint32_t));
    std::memcpy(&f, &bits, sizeof f);
    v = static_cast<double>(f);
  }
  return two_or_more_decimals(v, 6, 1);
}

// The implicit (type 0) values of the items whose layout the spec table gives.
void implicit_value(FieldBuilder& fb, std::string_view item, uint64_t n) {
  const bool counted = item == "trkn" || item == "disk";
  if (counted && n >= 6) {
    const std::span<const uint8_t> v = fb.bytes("value", n);
    const unsigned number = (static_cast<unsigned>(v[2]) << 8U) | v[3];
    const unsigned total = (static_cast<unsigned>(v[4]) << 8U) | v[5];
    fb.derived(std::to_string(number) + (total != 0 ? "/" + std::to_string(total) : std::string()));
    return;
  }
  if ((item == "tmpo" || item == "gnre" || item == "cpil" || item == "pgap" || item == "hdvd" || item == "stik" ||
       item == "rtng") &&
      (n == 1 || n == 2 || n == 4)) {
    fb.u("value", static_cast<unsigned>(8U * n));
    return;
  }
  fb.bytes("value", n);
}

uint64_t decode_ilst_data(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "QTFF metadata data atom; iTunes");
  fb.u8("type_set_identifier");  // byte 0 of the type indicator: 0 = the well-known types table
  const uint32_t type = fb.u24("well_known_type");
  fb.enum_name(well_known_type_name(type));
  fb.u16("country");
  fb.u16("language");
  const uint64_t n = fb.reader().bits_left() / 8U;
  const std::string item = ctx.ancestors.empty() ? std::string() : std::string(ctx.ancestors.back().data(), 4);
  if (type == 1) {
    fb.str_fixed("value", static_cast<uint32_t>(n));
  } else if (type == 2) {
    text_field(fb, "value", n, true);
  } else if (const unsigned width = int_bytes(type, n); width != 0) {
    if (is_signed_type(type)) {
      fb.s("value", 8U * width);
    } else {
      fb.u("value", 8U * width);
    }
  } else if ((type == 23 && n == 4) || (type == 24 && n == 8)) {
    fb.u("value", static_cast<unsigned>(8U * n));
    fb.derived(float_text(fb.last_field() != nullptr ? fb.last_field()->uvalue : 0, n == 8));
  } else if (type == 0) {
    implicit_value(fb, item, n);
  } else {
    fb.bytes("value", n);
    if (type == 13 || type == 14 || type == 27) {
      fb.derived(std::string(well_known_type_name(type)) + " image, " + std::to_string(n) + " bytes");
    }
  }
  return 0;
}

// ---- keys (QTFF "Metadata Item Keys Atom") -----------------------------------------------------------------------

uint64_t decode_keys(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "QTFF metadata item keys atom");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t declared = fb.u32("entry_count");
  // An entry is at least 8 bytes (key_size, key_namespace).
  const uint64_t room = fb.reader().bits_left() / 64U;
  const auto count = static_cast<uint32_t>(std::min<uint64_t>(declared, room));
  if (declared > room) {
    fb.diag(Severity::Error, "CNT-1014",
            "keys declares " + std::to_string(declared) + " entries but holds at most " + std::to_string(room));
  }
  auto keys = std::make_shared<std::vector<std::string>>();
  keys->reserve(count);
  fb.array("entries", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool shown = FieldBuilder::materialise(i, count);
    if (shown) {
      fb.array_element("entry", i);
    }
    BitReader& rd = fb.reader();
    const uint32_t key_size = shown ? fb.u32("key_size") : static_cast<uint32_t>(rd.u(32));
    if (shown) {
      fb.fourcc("key_namespace");
    } else {
      rd.skip_bytes(4);
    }
    if (key_size < 8) {
      fb.diag(Severity::Error, "CNT-1014",
              "keys entry " + std::to_string(i) + " has key_size " + std::to_string(key_size) + " (< 8)");
      if (shown) {
        fb.end();
      }
      break;
    }
    if (shown) {
      keys->push_back(fb.str_fixed("key_value", key_size - 8U));
      fb.end();
    } else {
      const std::span<const uint8_t> rest = rd.remaining_bytes();
      const size_t len = std::min<size_t>(key_size - 8U, rest.size());
      const std::string_view raw(reinterpret_cast<const char*>(rest.data()), len);
      keys->emplace_back(raw.substr(0, raw.find('\0')));
      rd.skip_bytes(key_size - 8U);
    }
  }
  fb.end();
  ctx.meta_keys = std::move(keys);  // for the `ilst` that follows in the same `meta`
  check_fixed_size_end(fb);
  return 0;
}

}  // namespace

// Text list atoms of `udta` (QTFF): the twelve of §8.3.7 and a few more that cameras and tag editors write.
OVT_BOX_DECODER("\251nam", "*", &decode_text_list)
OVT_BOX_DECODER("\251ART", "*", &decode_text_list)
OVT_BOX_DECODER("\251alb", "*", &decode_text_list)
OVT_BOX_DECODER("\251day", "*", &decode_text_list)
OVT_BOX_DECODER("\251too", "*", &decode_text_list)
OVT_BOX_DECODER("\251cmt", "*", &decode_text_list)
OVT_BOX_DECODER("\251gen", "*", &decode_text_list)
OVT_BOX_DECODER("\251wrt", "*", &decode_text_list)
OVT_BOX_DECODER("\251des", "*", &decode_text_list)
OVT_BOX_DECODER("\251swr", "*", &decode_text_list)
OVT_BOX_DECODER("\251mak", "*", &decode_text_list)
OVT_BOX_DECODER("\251mod", "*", &decode_text_list)
OVT_BOX_DECODER("\251xyz", "*", &decode_xyz)
OVT_BOX_DECODER("cprt", "*", &decode_cprt)
OVT_BOX_DECODER("kind", "*", &decode_kind)
OVT_BOX_DECODER("chpl", "*", &decode_chpl)
OVT_BOX_DECODER("name", "*/udta", &decode_udta_name)
OVT_BOX_DECODER("name", "*/ilst/----", &decode_freeform_text)
OVT_BOX_DECODER("mean", "*/ilst/----", &decode_freeform_text)
OVT_BOX_DECODER("data", "*/ilst/*", &decode_ilst_data)
OVT_BOX_DECODER("ilst/*", "*/ilst", &decode_ilst_item)
OVT_BOX_DECODER("keys", "*/meta", &decode_keys)

}  // namespace ovt::container::isobmff
