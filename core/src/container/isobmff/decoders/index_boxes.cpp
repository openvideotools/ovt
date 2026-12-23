// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group E part 2: random access and segment index boxes (chapter 08 §8.3.5, WI-1.212): `tfra`,
// `mfro`, `sidx`, `ssix`, `prft` and `emsg`. `mfra` is a container and `styp` shares the `ftyp` decoder of movie.cpp.
// The cross-box checks (CNT-4010, CNT-4011, CNT-4030...CNT-4034) belong to the FragmentTimeline builder (§8.4.3).
//
// Contract as in movie.cpp: the walker has read FullBox version/flags, `br` starts at the first field. The registry
// rows of `sidx`, `ssix` and `emsg` come from tools/registry_inputs/ovt_extra_boxes.json because the upstream data
// lists them without FullBox information (#869).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

namespace {

constexpr uint64_t kMaxDecodedPayload = 1U << 20;  // the walker's window (box_walk.cpp)
constexpr uint64_t kNtpToUnixSeconds = 2208988800ULL;
constexpr uint32_t kUnknownDuration = 0xFFFFFFFFU;
constexpr size_t kMaxPreviewItems = 64;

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

bool window_cut(FieldBuilder& fb) {
  return fb.node().file_span && fb.node().file_span->length() > kMaxDecodedPayload;
}

struct FlagName {
  uint32_t bit;
  std::string_view name;
};

template <size_t N>
void name_flags(FieldBuilder& fb, const std::array<FlagName, N>& names) {
  const uint32_t flags = flags_of(fb);
  std::string text;
  for (const FlagName& n : names) {
    if ((flags & n.bit) != 0) {
      text += (text.empty() ? "" : "|") + std::string(n.name);
    }
  }
  for (auto& f : fb.node().fields) {
    if (f && f->name == "flags") {
      f->svalue = text;
      return;
    }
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

std::string seconds_text(uint64_t v, uint32_t timescale) {
  if (timescale == 0) {
    return "timescale unknown";
  }
  uint64_t whole = v / timescale;
  uint64_t ms = ((v % timescale) * 1000U + timescale / 2U) / timescale;
  if (ms == 1000) {
    ++whole;
    ms = 0;
  }
  std::string frac = std::to_string(ms);
  frac.insert(0, 3U - frac.size(), '0');
  return std::to_string(whole) + "." + frac + " s";
}

// The timescale `trex` or `mdhd` recorded for `track_id` (0 = unknown), as `tfdt` does.
uint32_t track_timescale(const BoxContext& ctx, uint32_t track_id) {
  if (ctx.trex_for_track) {
    if (const auto it = ctx.trex_for_track->find(track_id); it != ctx.trex_for_track->end()) {
      return it->second.timescale;
    }
  }
  return 0;
}

bool add_checked(uint64_t a, uint64_t b, uint64_t& out) {
  if (b > UINT64_MAX - a) {
    return false;
  }
  out = a + b;
  return true;
}

// `nbits` (<= 64) unsigned: a Field when `shown`, else the same bytes without recording them (§8.2.5).
uint64_t read_bits(FieldBuilder& fb, bool shown, std::string_view name, unsigned nbits) {
  return shown ? fb.u(name, nbits) : fb.reader().u(nbits);
}

// ---- tfra (§8.8.10) ------------------------------------------------------------------------------------------

uint64_t decode_tfra(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.8.10");
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = version_of(fb) == 1;
  const uint32_t track_id = fb.u32("track_ID");
  fb.reserved(26);
  // The stored value is the width in bytes minus one; "traf_number" and friends are 1-based.
  const unsigned traf_bits = (static_cast<unsigned>(fb.u("length_size_of_traf_num", 2)) + 1U) * 8U;
  const unsigned trun_bits = (static_cast<unsigned>(fb.u("length_size_of_trun_num", 2)) + 1U) * 8U;
  const unsigned sample_bits = (static_cast<unsigned>(fb.u("length_size_of_sample_num", 2)) + 1U) * 8U;
  const uint32_t declared = fb.u32("number_of_entry");
  const uint32_t timescale = track_timescale(ctx, track_id);
  const unsigned time_bits = wide ? 64U : 32U;
  const uint64_t entry_bytes = (2U * time_bits + traf_bits + trun_bits + sample_bits) / 8U;
  const uint64_t room = br.bits_left() / 8U / entry_bytes;
  uint32_t count = declared;
  if (declared > room) {
    count = static_cast<uint32_t>(room);
    if (!window_cut(fb)) {
      fb.diag(Severity::Error, "CNT-1014",
              "tfra declares " + std::to_string(declared) + " entries but holds " + std::to_string(room));
    }
  }
  fb.array("entries", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool shown = FieldBuilder::materialise(i, count);
    if (shown) {
      fb.array_element("entry", i);
    }
    const uint64_t time = read_bits(fb, shown, "time", time_bits);
    if (shown) {
      fb.derived(seconds_text(time, timescale));
    }
    read_bits(fb, shown, "moof_offset", time_bits);
    read_bits(fb, shown, "traf_number", traf_bits);
    read_bits(fb, shown, "trun_number", trun_bits);
    read_bits(fb, shown, "sample_number", sample_bits);
    if (shown) {
      fb.end();
    }
  }
  fb.end();
  if (!window_cut(fb)) {
    check_fixed_size_end(fb);
  }
  return 0;
}

// ---- mfro (§8.8.11) ------------------------------------------------------------------------------------------

uint64_t decode_mfro(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.8.11");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u32("size");  // the §8.4.3 builder compares it with the size of the `mfra` (CNT-4011)
  check_fixed_size_end(fb);
  return 0;
}

// ---- sidx (§8.16.3) ------------------------------------------------------------------------------------------

std::string_view sap_name(uint64_t type) {
  switch (type) {
    case 0:
      return "unspecified";
    case 1:
      return "SAP 1 (closed GOP, no reordering)";
    case 2:
      return "SAP 2 (closed GOP, reordering)";
    case 3:
      return "SAP 3 (open GOP)";
    case 4:
      return "SAP 4 (gradual decoding refresh)";
    case 5:
      return "SAP 5";
    case 6:
      return "SAP 6";
    default:
      return "reserved";
  }
}

// The running position of the references: the next absolute byte and the next presentation time (ticks).
struct SidxCursor {
  uint64_t offset = 0;
  uint64_t time = 0;
  bool offset_ok = true;
  bool time_ok = true;
};

// One reference; returns its reference_type. Advances `cur` and, when `shown`, adds the derived range fields.
uint64_t read_sidx_reference(FieldBuilder& fb, bool shown, uint32_t index, uint32_t timescale, SidxCursor& cur) {
  fb::FieldT* element = nullptr;
  if (shown) {
    fb.array_element("reference", index);
    element = fb.last_field();
  }
  const uint64_t type = read_bits(fb, shown, "reference_type", 1);
  if (shown) {
    fb.enum_name(type == 0 ? "media" : "sidx");
  }
  const uint64_t size = read_bits(fb, shown, "referenced_size", 31);
  const uint64_t duration = read_bits(fb, shown, "subsegment_duration", 32);
  read_bits(fb, shown, "starts_with_SAP", 1);
  const uint64_t sap = read_bits(fb, shown, "SAP_type", 3);
  if (shown) {
    fb.enum_name(sap_name(sap));
  }
  read_bits(fb, shown, "SAP_delta_time", 28);
  uint64_t end = 0;
  uint64_t time_end = 0;
  const bool offset_ok = cur.offset_ok && add_checked(cur.offset, size, end);
  const bool time_ok = cur.time_ok && add_checked(cur.time, duration, time_end);
  if (element != nullptr) {
    if (offset_ok) {
      derived_child(*element, "absolute_offset", cur.offset, "");
      derived_child(*element, "absolute_end", end, "");
    }
    if (cur.time_ok) {
      derived_child(*element, "start_time", cur.time, seconds_text(cur.time, timescale));
    }
    if (time_ok) {
      derived_child(*element, "end_time", time_end, seconds_text(time_end, timescale));
    }
  }
  cur.offset_ok = offset_ok;
  cur.time_ok = time_ok;
  cur.offset = end;
  cur.time = time_end;
  if (shown) {
    fb.end();
  }
  return type;
}

uint64_t decode_sidx(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.16.3");
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = version_of(fb) == 1;
  fb.u32("reference_ID");
  const uint32_t timescale = fb.u32("timescale");
  SidxCursor cur;
  cur.time = fb.u32or64("earliest_presentation_time", wide);
  fb.derived(seconds_text(cur.time, timescale));
  const uint64_t first_offset = fb.u32or64("first_offset", wide);
  fb.reserved(16);
  const uint32_t declared = fb.u16("reference_count");
  constexpr uint64_t kReferenceBytes = 12;
  const uint64_t room = br.bits_left() / 8U / kReferenceBytes;
  uint32_t count = declared;
  if (declared > room) {
    count = static_cast<uint32_t>(room);
    if (!window_cut(fb)) {
      fb.diag(Severity::Error, "CNT-1014",
              "sidx declares " + std::to_string(declared) + " references but holds " + std::to_string(room));
    }
  }
  // The anchor of first_offset is the first byte after the sidx box.
  uint64_t box_end = 0;
  if (fb.node().file_span) {
    cur.offset_ok = add_checked(fb.node().file_span->offset(), fb.node().file_span->length(), box_end);
  }
  cur.offset_ok = cur.offset_ok && add_checked(box_end, first_offset, cur.offset);
  const uint64_t first_abs = cur.offset;
  const uint64_t first_time = cur.time;
  uint64_t media_refs = 0;
  uint64_t index_refs = 0;
  fb.array("references", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool shown = FieldBuilder::materialise(i, count);
    (read_sidx_reference(fb, shown, i, timescale, cur) == 0 ? media_refs : index_refs) += 1;
  }
  fb.end();
  std::string text = std::to_string(count) + " references (" + std::to_string(media_refs) + " media, " +
                     std::to_string(index_refs) + " sidx)";
  if (count > 0 && cur.offset_ok) {
    text += ", bytes " + std::to_string(first_abs) + ".." + std::to_string(cur.offset);
  }
  if (count > 0 && cur.time_ok) {
    text += ", time " + seconds_text(first_time, timescale) + ".." + seconds_text(cur.time, timescale);
  }
  derived_sibling(fb, "summary", text);
  if (!window_cut(fb)) {
    check_fixed_size_end(fb);
  }
  return 0;
}

// ---- ssix (§8.16.4) ------------------------------------------------------------------------------------------

// One subsegment; adds the bytes of each of its ranges to `per_level`.
void read_ssix_subsegment(FieldBuilder& fb, bool shown, uint32_t index, std::map<uint8_t, uint64_t>& per_level) {
  if (shown) {
    fb.array_element("subsegment", index);
  }
  const uint64_t range_count = read_bits(fb, shown, "range_count", 32);
  const uint64_t range_room = fb.reader().bits_left() / 8U / 4U;
  uint64_t ranges = range_count;
  if (range_count > range_room) {
    ranges = range_room;
    if (!window_cut(fb)) {
      fb.diag(Severity::Error, "CNT-1014",
              "ssix subsegment " + std::to_string(index) + " declares " + std::to_string(range_count) +
                  " ranges but holds " + std::to_string(range_room));
    }
  }
  const auto clamp32 = [](uint64_t v) { return static_cast<uint32_t>(std::min<uint64_t>(v, UINT32_MAX)); };
  uint64_t at = 0;  // offset inside the subsegment: the ranges follow each other
  if (shown) {
    fb.array("ranges", ranges);
  }
  for (uint64_t k = 0; k < ranges; ++k) {
    const bool range_shown = shown && FieldBuilder::materialise(clamp32(k), clamp32(ranges));
    fb::FieldT* element = nullptr;
    if (range_shown) {
      fb.array_element("range", clamp32(k));
      element = fb.last_field();
    }
    const auto level = static_cast<uint8_t>(read_bits(fb, range_shown, "level", 8));
    const uint64_t size = read_bits(fb, range_shown, "range_size", 24);
    if (element != nullptr) {
      derived_child(*element, "offset_in_subsegment", at, "");
      fb.end();
    }
    at += size;
    per_level[level] += size;
  }
  if (shown) {
    fb.end();  // ranges
    fb.end();  // subsegment
  }
}

uint64_t decode_ssix(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.16.4");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t declared = fb.u32("subsegment_count");
  const uint64_t room = br.bits_left() / 8U / 4U;  // every subsegment holds at least its range_count
  uint32_t count = declared;
  if (declared > room) {
    count = static_cast<uint32_t>(room);
    if (!window_cut(fb)) {
      fb.diag(Severity::Error, "CNT-1014",
              "ssix declares " + std::to_string(declared) + " subsegments but holds " + std::to_string(room));
    }
  }
  std::map<uint8_t, uint64_t> per_level;  // level -> bytes over all subsegments
  fb.array("subsegments", count);
  for (uint32_t i = 0; i < count; ++i) {
    read_ssix_subsegment(fb, FieldBuilder::materialise(i, count), i, per_level);
  }
  fb.end();
  std::string text;
  for (const auto& [level, bytes] : per_level) {
    text += (text.empty() ? "" : "; ") + std::string("level ") + std::to_string(level) + ": " + std::to_string(bytes) +
            " bytes";
  }
  if (!text.empty()) {
    derived_sibling(fb, "summary", text);
  }
  if (!window_cut(fb)) {
    check_fixed_size_end(fb);
  }
  return 0;
}

// ---- prft (§8.16.5) ------------------------------------------------------------------------------------------

std::string two_digits(uint64_t v) {
  return (v < 10 ? "0" : "") + std::to_string(v);
}

// An NTP timestamp (seconds since 1900-01-01 in the upper 32 bits, 32-bit fraction) as ISO 8601 UTC with
// microseconds. Howard Hinnant's civil_from_days.
std::string ntp_to_iso8601(uint64_t ntp) {
  const uint64_t secs = ntp >> 32U;
  const uint64_t frac = ntp & 0xFFFFFFFFU;
  const uint64_t micros = (frac * 1000000U) >> 32U;
  constexpr uint64_t kDaysFrom1900To1970 = kNtpToUnixSeconds / 86400U;  // 25567
  const uint64_t days1900 = secs / 86400U;
  const uint64_t sod = secs % 86400U;
  const int64_t z = static_cast<int64_t>(days1900) - static_cast<int64_t>(kDaysFrom1900To1970) + 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<uint64_t>(z - era * 146097);
  const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint64_t mp = (5 * doy + 2) / 153;
  const uint64_t day = doy - (153 * mp + 2) / 5 + 1;
  const uint64_t month = mp < 10 ? mp + 3 : mp - 9;
  const int64_t year = static_cast<int64_t>(yoe) + era * 400 + (month <= 2 ? 1 : 0);
  std::string y = std::to_string(year);
  y.insert(0, 4U - std::min<size_t>(4, y.size()), '0');
  std::string us = std::to_string(micros);
  us.insert(0, 6U - us.size(), '0');
  return y + "-" + two_digits(month) + "-" + two_digits(day) + "T" + two_digits(sod / 3600) + ":" +
         two_digits(sod % 3600 / 60) + ":" + two_digits(sod % 60) + "." + us + "Z";
}

uint64_t decode_prft(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.16.5");
  if (!known_version(fb, 1)) {
    return 0;
  }
  // Names of the 2022 edition; bits above 0x1F are reserved (their finding is WI-1.224e's).
  static constexpr auto kNames = std::to_array<FlagName>({{0x1, "media-time-first-sample-of-next-moof"},
                                                          {0x2, "media-time-inside-following-segment"},
                                                          {0x4, "ntp-is-production-time"},
                                                          {0x8, "encoder-reference-position"},
                                                          {0x10, "producer-reference-position"}});
  name_flags(fb, kNames);
  const uint32_t track_id = fb.u32("reference_track_ID");
  fb.u64("ntp_timestamp");
  fb.derived(ntp_to_iso8601(fb.last_field()->uvalue));
  const uint64_t media_time = fb.u32or64("media_time", version_of(fb) == 1);
  fb.derived(seconds_text(media_time, track_timescale(ctx, track_id)));
  check_fixed_size_end(fb);
  return 0;
}

// ---- emsg (23009-1 §5.10.3.3) ---------------------------------------------------------------------------------

constexpr std::string_view kSchemeDashEvent = "urn:mpeg:dash:event:2012";
constexpr std::string_view kSchemeScte35 = "urn:scte:scte35:2013:bin";
constexpr std::string_view kSchemeId3 = "https://aomedia.org/emsg/ID3";
constexpr std::string_view kSchemeId3Apple = "https://developer.apple.com/streaming/emsg-id3";

uint32_t syncsafe(std::span<const uint8_t> p) {
  return (uint32_t{p[0] & 0x7FU} << 21U) | (uint32_t{p[1] & 0x7FU} << 14U) | (uint32_t{p[2] & 0x7FU} << 7U) |
         uint32_t{p[3] & 0x7FU};
}

uint32_t be32_of(std::span<const uint8_t> p) {
  return (uint32_t{p[0]} << 24U) | (uint32_t{p[1]} << 16U) | (uint32_t{p[2]} << 8U) | uint32_t{p[3]};
}

bool id3_frame_id_char(uint8_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// The frame ids of an ID3v2.2/2.3/2.4 tag, e.g. "ID3v2.4.0 frames: TXXX, PRIV".
std::string id3_preview(std::span<const uint8_t> d) {
  constexpr size_t kTagHeader = 10;
  if (d.size() < kTagHeader || d[0] != 'I' || d[1] != 'D' || d[2] != '3') {
    return "not an ID3v2 tag";
  }
  const unsigned major = d[3];
  const std::string version = "ID3v2." + std::to_string(major) + "." + std::to_string(d[4]);
  if (major < 2 || major > 4) {
    return version + " (unsupported version)";
  }
  const bool long_ids = major != 2;
  const size_t id_len = long_ids ? 4 : 3;
  const size_t header = long_ids ? 10 : 6;
  const uint64_t end = std::min<uint64_t>(d.size(), kTagHeader + uint64_t{syncsafe(d.subspan(6, 4))});
  uint64_t pos = kTagHeader;
  if (major >= 3 && (d[5] & 0x40U) != 0 && d.size() >= kTagHeader + 4) {  // extended header
    const uint32_t ext = major == 4 ? syncsafe(d.subspan(kTagHeader, 4)) : be32_of(d.subspan(kTagHeader, 4)) + 4U;
    pos += ext;
  }
  std::string ids;
  size_t n = 0;
  while (pos + header <= end && n < kMaxPreviewItems) {
    const auto frame = d.subspan(pos, header);
    if (!std::ranges::all_of(frame.first(id_len), id3_frame_id_char)) {  // padding or garbage ends the frames
      break;
    }
    ids += (ids.empty() ? "" : ", ") + std::string(frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(id_len));
    ++n;
    uint64_t size = 0;
    if (major == 2) {
      size = (uint64_t{frame[3]} << 16U) | (uint64_t{frame[4]} << 8U) | frame[5];
    } else {
      size = major == 4 ? syncsafe(frame.subspan(4, 4)) : be32_of(frame.subspan(4, 4));
    }
    pos += header + size;
  }
  return version + " frames: " + (ids.empty() ? "none" : ids);
}

std::string_view splice_command_name(uint8_t type) {
  switch (type) {
    case 0x00:
      return "splice_null";
    case 0x04:
      return "splice_schedule";
    case 0x05:
      return "splice_insert";
    case 0x06:
      return "time_signal";
    case 0x07:
      return "bandwidth_reservation";
    case 0xFF:
      return "private_command";
    default:
      return "reserved";
  }
}

// SCTE 35 splice_info_section: table_id 0xFC, ..., then splice_command_length (12 bits) and splice_command_type (8)
// at byte 13.
std::string scte35_preview(std::span<const uint8_t> d) {
  constexpr size_t kCommandTypeAt = 13;
  if (d.size() <= kCommandTypeAt || d[0] != 0xFC) {
    return "not a SCTE 35 splice_info_section";
  }
  const uint8_t type = d[kCommandTypeAt];
  return "splice_command_type=" + std::to_string(type) + " (" + std::string(splice_command_name(type)) + ")";
}

std::string message_preview(std::string_view scheme, std::string_view value, std::span<const uint8_t> data) {
  if (scheme == kSchemeId3 || scheme == kSchemeId3Apple) {
    return id3_preview(data);
  }
  if (scheme == kSchemeScte35) {
    return scte35_preview(data);
  }
  if (scheme == kSchemeDashEvent && value == "1") {
    return "MPD validity expiration";
  }
  return "";
}

uint64_t decode_emsg(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23009-1 §5.10.3.3");
  if (!known_version(fb, 1)) {
    return 0;
  }
  const auto strings_budget = [&] { return br.bits_left() / 8U; };
  std::string scheme;
  std::string value;
  uint32_t timescale = 0;
  const auto timing = [&](bool v1) {
    timescale = fb.u32("timescale");
    if (v1) {
      const uint64_t t = fb.u64("presentation_time");
      fb.derived(seconds_text(t, timescale));
    } else {
      const uint32_t delta = fb.u32("presentation_time_delta");
      fb.derived(seconds_text(delta, timescale));
    }
    const uint32_t duration = fb.u32("event_duration");
    fb.derived(duration == kUnknownDuration ? "unknown" : seconds_text(duration, timescale));
    fb.u32("id");
  };
  if (version_of(fb) == 0) {
    scheme = fb.str_nul("scheme_id_uri", strings_budget());
    value = fb.str_nul("value", strings_budget());
    timing(false);
  } else {
    timing(true);
    scheme = fb.str_nul("scheme_id_uri", strings_budget());
    value = fb.str_nul("value", strings_budget());
  }
  const std::span<const uint8_t> data = fb.bytes("message_data", br.bits_left() / 8U);
  if (const std::string text = message_preview(scheme, value, data); !text.empty()) {
    derived_sibling(fb, "message_preview", text);
  }
  return 0;
}

}  // namespace

// One registration per §8.3.5 row with fields; `mfra` is a container and `styp` is registered by movie.cpp.
OVT_BOX_DECODER("tfra", "*", &decode_tfra)
OVT_BOX_DECODER("mfro", "*", &decode_mfro)
OVT_BOX_DECODER("sidx", "*", &decode_sidx)
OVT_BOX_DECODER("ssix", "*", &decode_ssix)
OVT_BOX_DECODER("prft", "*", &decode_prft)
OVT_BOX_DECODER("emsg", "*", &decode_emsg)

}  // namespace ovt::container::isobmff
