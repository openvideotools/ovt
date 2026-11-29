// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group K: `uuid` boxes with known user types (chapter 08 §8.3.9, WI-1.216): the PIFF 1.x boxes
// (`TrackEncryptionBox`, `SampleEncryptionBox`, `ProtectionSystemSpecificHeaderBox`) and the Smooth Streaming `tfxd` /
// `tfrf`, the Adobe XMP packet with Google / Samsung Motion Photo and spherical-video detection, and the heuristics
// for an unknown usertype. A decoder registers under `uuid:<usertype>`; the walker finds it through lookup_uuid().
//
// Contract as in movie.cpp: the walker has read FullBox version/flags (the generated rows mark the PIFF boxes as
// FullBoxes) and `br` starts at the first field after the 16-byte usertype.
//
// SPEC-ASSUMPTION(#898): the derived video offset of a Motion Photo is `MicroVideoOffset` bytes counted back from the
// end of the file, shown as the absolute file offset `file_size - MicroVideoOffset` when the file size is known
// (Google's "Motion Photo format" documents the offset from the end of the file); the spec's "mdat-relative" is read
// as that absolute offset. `tfxd` / `tfrf` times are in `track_timescale` when the context knows it, else 10 MHz (the
// Smooth Streaming default). An unknown usertype gets description "unknown uuid" and no CNT-1001.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"
#include "container/isobmff/decoders/encryption.h"
#include "container/isobmff/decoders/pssh_systems.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

namespace {

constexpr uint32_t kSmoothTimescale = 10'000'000;
constexpr size_t kMaxXmpScan = 1U << 20U;  // the walker's decode window

constexpr std::string_view kPiffRef = "PIFF 1.3";
constexpr std::string_view kSstrRef = "MS-SSTR";
constexpr std::string_view kXmpRef = "XMP Specification Part 3 §1.2.5";

void stamp_spec_ref(FieldBuilder& fb, std::string_view ref, size_t first) {
  auto& fields = fb.node().fields;
  for (size_t i = first; i < fields.size(); ++i) {
    if (fields[i]) {
      fields[i]->spec_ref = std::string(ref);
    }
  }
}

bool known_version(FieldBuilder& fb, uint8_t max_version) {
  const int v = fb.node().version;
  if (v <= static_cast<int>(max_version)) {
    return true;
  }
  fb.diag(Severity::Warning, "CNT-1003", "unknown uuid box version " + std::to_string(v) + "; fields not decoded");
  return false;
}

void check_trailing(FieldBuilder& fb) {
  if (const uint64_t extra = fb.reader().bits_left() / 8U; extra > 0) {
    fb.diag(Severity::Info, "CNT-1005", std::to_string(extra) + " unparsed trailing bytes in uuid box");
  }
}

// A String sibling `<field>.derived` with an empty span at the end of the last field (#567).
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

void piff_info(FieldBuilder& fb, std::string_view what) {
  fb.diag(Severity::Info, "CNT-6010", "PIFF (pre-CENC) encryption box: " + std::string(what));
}

std::string_view piff_algorithm(uint32_t id) {
  switch (id) {
    case 0:
      return "none";
    case 1:
      return "AES-CTR";
    case 2:
      return "AES-CBC";
    default:
      return "unknown";
  }
}

// ---- PIFF TrackEncryptionBox (PIFF 1.3 §5.3.1), as `tenc` ----------------------------------------------------

uint64_t decode_piff_tenc(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  fb.node().description = "PIFF TrackEncryptionBox";
  const size_t first = fb.node().fields.size();
  piff_info(fb, "TrackEncryptionBox");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t algorithm = fb.u24("default_AlgorithmID");
  fb.derived(piff_algorithm(algorithm));
  const uint8_t iv_size = fb.u8("default_IV_size");
  const auto kid = fb.bytes("default_KID", 16);
  fb.derived(uuid_text(kid.first<16>()));
  const bool iv_ok = iv_size == 0 || iv_size == 8 || iv_size == 16;
  if (!iv_ok) {
    fb.diag(Severity::Error, "CNT-6003", "PIFF default_IV_size " + std::to_string(iv_size) + " is not 0, 8 or 16");
  } else {
    ctx.per_sample_iv_size = iv_size;
    if (ctx.enc_for_track && ctx.track_id != 0) {
      ctx.enc_for_track->try_emplace(ctx.track_id, TrackEncryption{iv_size, algorithm != 0});
    }
  }
  check_trailing(fb);
  stamp_spec_ref(fb, std::string(kPiffRef) + " §5.3.1", first);
  return 0;
}

// ---- PIFF SampleEncryptionBox (PIFF 1.3 §5.3.2): the layout of `senc` -----------------------------------------

uint64_t decode_piff_senc(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  fb.node().description = "PIFF SampleEncryptionBox";
  const size_t first = fb.node().fields.size();
  piff_info(fb, "SampleEncryptionBox");
  const uint64_t out = decode_senc_fields(ctx, br, fb);
  stamp_spec_ref(fb, std::string(kPiffRef) + " §5.3.2", first);
  return out;
}

// ---- PIFF ProtectionSystemSpecificHeaderBox (PIFF 1.3 §5.3.3): a `pssh` ------------------------------------------

uint64_t decode_piff_pssh(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  fb.node().description = "PIFF ProtectionSystemSpecificHeaderBox";
  const size_t first = fb.node().fields.size();
  piff_info(fb, "ProtectionSystemSpecificHeaderBox");
  const uint64_t out = decode_pssh_fields(ctx, br, fb);
  stamp_spec_ref(fb, std::string(kPiffRef) + " §5.3.3", first);
  return out;
}

// ---- Smooth Streaming tfxd / tfrf (MS-SSTR §2.2.4.4 / §2.2.4.5) ---------------------------------------------

// "12.345 s" for `value` ticks of `timescale`, in integer arithmetic.
std::string seconds_text(uint64_t value, uint32_t timescale, bool assumed = false) {
  if (timescale == 0) {
    return "unknown";
  }
  const uint64_t ms = (value % timescale) * 1000U / timescale;
  std::string frac = std::to_string(ms);
  frac.insert(0, 3U - frac.size(), '0');
  return std::to_string(value / timescale) + "." + frac + " s" + (assumed ? " (assumed 10 MHz timescale)" : "");
}

uint32_t smooth_timescale(const BoxContext& ctx) {
  return ctx.track_timescale != 0 ? ctx.track_timescale : kSmoothTimescale;
}

uint64_t decode_tfxd(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  fb.node().description = "Smooth Streaming TfxdBox";
  const size_t first = fb.node().fields.size();
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = fb.node().version == 1;
  const uint32_t ts = smooth_timescale(ctx);
  const bool assumed = ctx.track_timescale == 0;
  const uint64_t time = fb.u32or64("fragment_absolute_time", wide);
  fb.derived(seconds_text(time, ts, assumed));
  const uint64_t duration = fb.u32or64("fragment_duration", wide);
  fb.derived(seconds_text(duration, ts, assumed));
  check_trailing(fb);
  stamp_spec_ref(fb, std::string(kSstrRef) + " §2.2.4.4", first);
  return 0;
}

uint64_t decode_tfrf(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  fb.node().description = "Smooth Streaming TfrfBox";
  const size_t first = fb.node().fields.size();
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = fb.node().version == 1;
  const uint32_t ts = smooth_timescale(ctx);
  const bool assumed = ctx.track_timescale == 0;
  const uint8_t count = fb.u8("fragment_count");
  fb.array("fragments", count);
  for (uint32_t i = 0; i < count; ++i) {
    fb.array_element("fragment", i);
    const uint64_t time = fb.u32or64("fragment_absolute_time", wide);
    fb.derived(seconds_text(time, ts, assumed));
    const uint64_t duration = fb.u32or64("fragment_duration", wide);
    fb.derived(seconds_text(duration, ts, assumed));
    fb.end();
  }
  fb.end();
  check_trailing(fb);
  stamp_spec_ref(fb, std::string(kSstrRef) + " §2.2.4.5", first);
  return 0;
}

// ---- XMP packet (XMP Specification Part 3 §1.2.5) with Motion Photo and spherical-video detection -----------

// The value of `attr="..."` (double or single quotes) at or after `from`, searched up to `to`; empty when absent.
std::string_view attribute_value(std::string_view xml, std::string_view attr, size_t from = 0,
                                 size_t to = std::string_view::npos) {
  to = std::min(to, xml.size());
  size_t at = from;
  while ((at = xml.find(attr, at)) != std::string_view::npos && at < to) {
    size_t p = at + attr.size();
    while (p < xml.size() && xml[p] == ' ') {
      ++p;
    }
    if (p < xml.size() && xml[p] == '=') {
      ++p;
      while (p < xml.size() && xml[p] == ' ') {
        ++p;
      }
      if (p < xml.size() && (xml[p] == '"' || xml[p] == '\'')) {
        const char quote = xml[p];
        const size_t end = xml.find(quote, p + 1);
        if (end != std::string_view::npos) {
          return xml.substr(p + 1, end - p - 1);
        }
      }
    }
    at += attr.size();
  }
  return {};
}

bool is_decimal(std::string_view s) {
  return !s.empty() && s.size() <= 19 && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

uint64_t to_u64(std::string_view s) {
  uint64_t v = 0;
  for (const char c : s) {
    v = v * 10U + static_cast<uint64_t>(c - '0');
  }
  return v;
}

// The `Item:Length` of the `Container:Item` whose `Item:Semantic` is "MotionPhoto" (the Motion Photo format 1.0
// directory).
std::string_view motion_photo_item_length(std::string_view xml) {
  const size_t sem = xml.find("Item:Semantic=\"MotionPhoto\"");
  if (sem == std::string_view::npos) {
    return {};
  }
  const size_t open = xml.rfind('<', sem);
  const size_t close = xml.find('>', sem);
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return {};
  }
  return attribute_value(xml.substr(open, close - open), "Item:Length");
}

std::string offset_text(uint64_t from_end, uint64_t file_size) {
  std::string out = "MicroVideoOffset=" + std::to_string(from_end);
  if (file_size != 0 && from_end <= file_size) {
    out += " (video starts at file offset " + std::to_string(file_size - from_end) + ")";
  }
  return out;
}

// The derived text of an XMP packet: what the Motion Photo / spherical markers say, or empty.
std::string xmp_summary(std::string_view xml, uint64_t file_size) {
  std::string out;
  const auto add = [&](const std::string& part) { out += (out.empty() ? "" : "; ") + part; };
  const std::string_view micro = attribute_value(xml, "GCamera:MicroVideoOffset");
  if (!attribute_value(xml, "GCamera:MicroVideo").empty() || !micro.empty()) {
    add("Google Motion Photo (MicroVideo)");
  }
  if (is_decimal(micro)) {
    add(offset_text(to_u64(micro), file_size));
  }
  if (const std::string_view v = attribute_value(xml, "GCamera:MicroVideoPresentationTimestampUs"); is_decimal(v)) {
    add("MicroVideoPresentationTimestampUs=" + std::string(v));
  }
  const bool container_motion = xml.find("Item:Semantic=\"MotionPhoto\"") != std::string_view::npos;
  if (const std::string_view v = attribute_value(xml, "GCamera:MotionPhoto"); v == "1" || container_motion) {
    add("Google Motion Photo (Container directory)");
  }
  if (const std::string_view len = motion_photo_item_length(xml); is_decimal(len)) {
    add("MotionPhoto Item:Length=" + std::string(len));
  }
  if (const std::string_view v = attribute_value(xml, "Camera:MotionPhoto"); !v.empty()) {
    add("Samsung Motion Photo (Camera:MotionPhoto=" + std::string(v) + ")");
  }
  if (xml.find("GSpherical:") != std::string_view::npos) {
    add("spherical video (GSpherical)");
  }
  return out;
}

void decode_xmp_text(BoxContext& ctx, FieldBuilder& fb) {
  const std::span<const uint8_t> rest = fb.reader().remaining_bytes();
  const auto n = static_cast<uint32_t>(std::min<size_t>(rest.size(), kMaxXmpScan));
  const std::string xml = fb.str_fixed("xmp", n);
  const std::string summary = xmp_summary(xml, ctx.file_size);
  if (!summary.empty()) {
    derived_sibling(fb, "xmp.derived", summary);
  }
}

uint64_t decode_xmp(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  fb.node().description = "XMP packet (Adobe uuid)";
  const size_t first = fb.node().fields.size();
  decode_xmp_text(ctx, fb);
  stamp_spec_ref(fb, kXmpRef, first);
  return 0;
}

// ---- unknown usertype ----------------------------------------------------------------------------------------

bool looks_like_xmp(std::span<const uint8_t> payload) {
  size_t i = 0;
  if (payload.size() >= 3 && payload[0] == 0xEF && payload[1] == 0xBB && payload[2] == 0xBF) {
    i = 3;  // UTF-8 BOM
  }
  while (i < payload.size() && (payload[i] == ' ' || payload[i] == '\t' || payload[i] == '\r' || payload[i] == '\n')) {
    ++i;
  }
  const std::span<const uint8_t> tail = payload.subspan(i);
  const std::string_view head(reinterpret_cast<const char*>(tail.data()), tail.size());
  return head.starts_with("<?xpacket") || head.starts_with("<x:xmpmeta");
}

uint64_t decode_unknown_uuid(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const std::span<const uint8_t> rest = fb.reader().remaining_bytes();
  if (looks_like_xmp(rest)) {
    fb.node().description = "XMP (non-standard uuid)";
    decode_xmp_text(ctx, fb);
    return 0;
  }
  fb.node().description = "unknown uuid";
  // The payload stays a hex view of the file (payload_span), as for any box without fields.
  const uint64_t begin = fb.box_file_offset() + fb.node().header_length;
  fb.node().payload_span = std::make_unique<fb::ByteSpan>(begin, rest.size());
  return 0;
}

}  // namespace

OVT_BOX_DECODER("uuid:8974dbce-7be7-4c51-84f9-7148f9882554", "*", &decode_piff_tenc)
OVT_BOX_DECODER("uuid:a2394f52-5a9b-4f14-a244-6c427c648df4", "*", &decode_piff_senc)
OVT_BOX_DECODER("uuid:6d1d9b05-42d5-44e6-80e2-141daff757b2", "*", &decode_tfxd)
OVT_BOX_DECODER("uuid:d4807ef2-ca39-4695-8e54-26cb9e46a79f", "*", &decode_tfrf)
OVT_BOX_DECODER("uuid:d08a4f18-10f3-4a82-b6c8-32d8aba183d3", "*", &decode_piff_pssh)
OVT_BOX_DECODER("uuid:be7acfcb-97a9-42e8-9c71-999491e3afac", "*", &decode_xmp)
OVT_BOX_DECODER("uuid", "*", &decode_unknown_uuid)

}  // namespace ovt::container::isobmff
