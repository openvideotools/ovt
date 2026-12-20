// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, the rows of chapter 08 §8.3.1-§8.3.10 marked phase 4 (WI-4.214): the audio codec configurations
// `dfLa`, `dac3`, `dec3` and `chnl`; the spatial-media boxes `st3d`, `svhd`, `prhd`, `equi` and `cbmp`; the 3GPP asset
// boxes; the rare ISO boxes `ccst`, `padb`, `stdp`, `stsh`, `ipro`, `xml `, `bxml` and the entity groups of `grpl`;
// the QuickTime leftovers (`text` sample entry, `tcmi`, `load`, `crgn`, `kmat`, `glbl`); and the Sony/Canon `MTDT`
// metadata table. `trgr`, `elng`, `hmhd`, `pdin` and `leva` were decoded in phase 1 (movie.cpp, fragment_boxes.cpp);
// the walker now also descends into `trgr`, `grpl`, `ipro`, `clip` and `matt`. The Samsung `SEFT` trailer is not a box
// and has no decoder.
//
// Contract as in movie.cpp: the walker has read FullBox version/flags and `br` starts at the first field.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"
#include "container/isobmff/decoders/sample_entries.h"
#include "container/isobmff/field_builder.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

namespace {

// Stamps `spec_ref` on every top-level field the decoder adds, also when it throws (CNT-1002).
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

bool known_version(FieldBuilder& fb, uint8_t max_version) {
  const int v = fb.node().version;
  if (v <= static_cast<int>(max_version)) {
    return true;
  }
  fb.diag(Severity::Warning, "CNT-1003",
          "unknown " + fb.node().fourcc + " version " + std::to_string(v) + "; fields not decoded");
  return false;
}

void check_trailing(FieldBuilder& fb) {
  if (const uint64_t extra = fb.reader().bits_left() / 8U; extra > 0) {
    fb.diag(Severity::Info, "CNT-1005", std::to_string(extra) + " unparsed trailing bytes in " + fb.node().fourcc);
  }
}

// The entries of `entry_bytes` bytes that fit in the rest of the box; CNT-1014 when the declared `count` is larger.
uint32_t fitting_entries(FieldBuilder& fb, uint64_t count, uint32_t entry_bytes) {
  const uint64_t fit = fb.reader().bits_left() / 8U / entry_bytes;
  if (fit >= count) {
    return static_cast<uint32_t>(count);
  }
  fb.diag(Severity::Error, "CNT-1014",
          fb.node().fourcc + " declares " + std::to_string(count) + " entries of " + std::to_string(entry_bytes) +
              " bytes; " + std::to_string(fit) + " fit in the box");
  return static_cast<uint32_t>(fit);
}

template <typename T, size_t N>
std::string_view name_at(const std::array<T, N>& names, uint64_t index) {
  return index < N ? std::string_view(names[index]) : std::string_view{};
}

std::string text_of(uint64_t v, std::string_view unit) {
  return std::to_string(v) + " " + std::string(unit);
}

// A String sibling `<name>.derived` right after the previous field (§8.3 notation, SPEC-ASSUMPTION(#567)).
void derived_sibling(FieldBuilder& fb, std::string_view name, std::string_view text) {
  auto& fields = fb.node().fields;
  uint64_t at = static_cast<uint64_t>(fb.node().header_length) * 8U;
  if (!fields.empty() && fields.back() && fields.back()->span) {
    at = fields.back()->span->bit_offset() + fields.back()->span->bit_length();
  }
  auto f = std::make_unique<fb::FieldT>();
  f->name = std::string(name) + ".derived";
  f->kind = fb::SyntaxValueKind::String;
  f->svalue = std::string(text);
  f->span = std::make_unique<fb::BitSpan>(at, 0);
  fields.push_back(std::move(f));
}

// ---- dfLa (FLAC-ISOBMFF §3.3.2) --------------------------------------------------------------------------------

constexpr auto kFlacBlockTypes = std::to_array<std::string_view>(
    {"STREAMINFO", "PADDING", "APPLICATION", "SEEKTABLE", "VORBIS_COMMENT", "CUESHEET", "PICTURE"});
constexpr unsigned kMaxFlacBlocks = 64;
constexpr uint32_t kStreamInfoBytes = 34;

void decode_streaminfo(FieldBuilder& fb) {
  fb.u16("min_block_size");
  fb.u16("max_block_size");
  fb.u24("min_frame_size");
  fb.u24("max_frame_size");
  fb.derived(text_of(fb.u("sample_rate", 20), "Hz"));
  const uint64_t channels = fb.u("channels_minus1", 3) + 1U;
  fb.derived(text_of(channels, channels == 1 ? "channel" : "channels"));
  fb.derived(text_of(fb.u("bps_minus1", 5) + 1U, "bits per sample"));
  fb.u("total_samples", 36);
  fb.bytes("md5", 16);
}

uint64_t decode_dfla(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "FLAC-ISOBMFF §3.3.2");
  if (!known_version(fb, 0)) {
    return 0;
  }
  unsigned blocks = 0;
  while (fb.reader().bits_left() >= 32) {
    if (blocks == kMaxFlacBlocks) {
      fb.diag(Severity::Info, "CNT-1005", "metadata blocks after the 64th are not decoded");
      return 0;
    }
    fb.group("metadata_block[" + std::to_string(blocks++) + "]");
    const bool last = fb.u("last_metadata_block_flag", 1) != 0;
    const uint64_t type = fb.u("block_type", 7);
    if (const std::string_view name = name_at(kFlacBlockTypes, type); !name.empty()) {
      fb.enum_name(name);
    }
    const uint32_t length = fb.u24("length");
    if (length > fb.reader().bits_left() / 8U) {
      fb.diag(Severity::Error, "CNT-1014", "metadata block of " + std::to_string(length) + " bytes runs past the box");
      fb.end();
      break;
    }
    if (type == 0 && length == kStreamInfoBytes) {
      decode_streaminfo(fb);
    } else if (length > 0) {
      fb.bytes("data", length);
    }
    fb.end();
    if (last) {
      break;
    }
  }
  check_trailing(fb);
  return 0;
}

// ---- dac3 and dec3 (ETSI TS 102 366 Annex F.4, F.6) ------------------------------------------------------------

constexpr std::string_view kAc3Ref = "ETSI TS 102 366 Annex F";
constexpr auto kSampleRates = std::to_array<std::string_view>({"48000 Hz", "44100 Hz", "32000 Hz"});
constexpr auto kAcmodNames =
    std::to_array<std::string_view>({"1+1 (Ch1, Ch2)", "1/0 (C)", "2/0 (L, R)", "3/0 (L, C, R)", "2/1 (L, R, S)",
                                     "3/1 (L, C, R, S)", "2/2 (L, R, SL, SR)", "3/2 (L, C, R, SL, SR)"});
constexpr auto kBsmodNames = std::to_array<std::string_view>(
    {"complete main (CM)", "music and effects (ME)", "visually impaired (VI)", "hearing impaired (HI)", "dialogue (D)",
     "commentary (C)", "emergency (E)", "voice over (VO) or karaoke"});
constexpr auto kAc3BitRates =
    std::to_array<uint16_t>({32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640});

void name_fscod(FieldBuilder& fb, uint64_t fscod) {
  fb.derived(fscod < kSampleRates.size() ? std::string(kSampleRates[fscod]) : std::string("reserved"));
}

// bsmod, acmod and lfeon, which dac3 and each dec3 substream share.
void mode_fields(FieldBuilder& fb) {
  fb.derived(std::string(name_at(kBsmodNames, fb.u("bsmod", 3))));
  fb.derived(std::string(name_at(kAcmodNames, fb.u("acmod", 3))));
  fb.derived(fb.u("lfeon", 1) != 0 ? "LFE present" : "no LFE");
}

uint64_t decode_dac3(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kAc3Ref);
  name_fscod(fb, fb.u("fscod", 2));
  fb.u("bsid", 5);
  mode_fields(fb);
  const uint64_t code = fb.u("bit_rate_code", 5);
  if (code < kAc3BitRates.size()) {
    fb.derived(text_of(kAc3BitRates[code], "kbit/s"));
  }
  fb.reserved(5);
  check_trailing(fb);
  return 0;
}

constexpr unsigned kMaxDec3Substreams = 8;

uint64_t decode_dec3(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kAc3Ref);
  fb.derived(text_of(fb.u("data_rate", 13), "kbit/s"));
  // `num_ind_sub` is the number of independent substreams minus one (F.6.2.1).
  const uint64_t num_ind_sub = fb.u("num_ind_sub", 3);
  fb.array("substreams", std::min<uint64_t>(num_ind_sub + 1U, kMaxDec3Substreams));
  for (uint64_t i = 0; i <= num_ind_sub && i < kMaxDec3Substreams; ++i) {
    fb.array_element("substream", static_cast<uint32_t>(i));
    name_fscod(fb, fb.u("fscod", 2));
    fb.u("bsid", 5);
    fb.reserved(1);
    fb.u("asvc", 1);
    mode_fields(fb);
    fb.reserved(3);
    const uint64_t num_dep_sub = fb.u("num_dep_sub", 4);
    if (num_dep_sub > 0) {
      fb.u("chan_loc", 9);
    } else {
      fb.reserved(1);
    }
    fb.end();
  }
  fb.end();
  if (fb.reader().bits_left() >= 16) {  // the extension of F.6.2.2: Dolby Atmos (joint object coding)
    fb.reserved(7);
    const uint64_t atmos = fb.u("flag_ec3_extension_type_a", 1);
    fb.derived(atmos != 0 ? "Dolby Atmos (JOC)" : "no extension");
    fb.u("complexity_index_type_a", 8);
  }
  check_trailing(fb);
  return 0;
}

// ---- chnl (14496-12 §12.2.4) -----------------------------------------------------------------------------------

constexpr uint8_t kChannelStructured = 1;
constexpr uint8_t kObjectStructured = 2;
constexpr uint8_t kExplicitPosition = 126;
constexpr auto kSpeakerNames = std::to_array<std::string_view>({"L", "R", "C", "LFE", "Ls", "Rs", "Lc", "Rc", "Cs"});

std::string_view defined_layout_name(uint64_t layout) {
  switch (layout) {
    case 1:
      return "C";
    case 2:
      return "L R";
    case 3:
      return "C L R";
    case 4:
      return "C L R Cs";
    case 5:
      return "C L R Ls Rs";
    case 6:
      return "C L R Ls Rs LFE";
    case 7:
      return "C Lc Rc L R Ls Rs LFE";
    case 9:
      return "L R Cs";
    case 10:
      return "L R Ls Rs";
    case 11:
      return "C L R Ls Rs Cs LFE";
    case 12:
      return "C L R Ls Rs Lsr Rsr LFE";
    case 14:
      return "C L R Ls Rs LFE Vhl Vhr";
    default:
      return "";
  }
}

// `channelcount` of the enclosing audio sample entry, or 0 when the box is not under one.
uint64_t entry_channel_count(const BoxContext& ctx) {
  if (ctx.parent == nullptr) {
    return 0;
  }
  for (const auto& f : ctx.parent->fields) {
    if (f && (f->name == "channelcount" || f->name == "channels")) {
      return f->uvalue;
    }
  }
  return 0;
}

uint64_t decode_chnl(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §12.2.4");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint64_t structure = fb.u("stream_structure", 8);
  if ((structure & kChannelStructured) != 0) {
    const uint64_t layout = fb.u("definedLayout", 8);
    if (layout != 0) {
      if (const std::string_view name = defined_layout_name(layout); !name.empty()) {
        fb.derived(name);
      }
      fb.u("omittedChannelsMap", 64);
    } else if (const uint64_t channels = entry_channel_count(ctx); channels == 0) {
      fb.diag(Severity::Info, "CNT-1005", "channel count of the sample entry unknown; speaker positions not decoded");
      return 0;
    } else {
      fb.array("speakers", channels);
      for (uint64_t i = 0; i < channels; ++i) {
        fb.array_element("speaker", static_cast<uint32_t>(i));
        const uint64_t pos = fb.u("speaker_position", 8);
        if (pos == kExplicitPosition) {
          fb.derived("explicit position");
          fb.s("azimuth", 16);
          fb.s("elevation", 8);
        } else if (const std::string_view name = name_at(kSpeakerNames, pos); !name.empty()) {
          fb.derived(name);
        }
        fb.end();
      }
      fb.end();
    }
  }
  if ((structure & kObjectStructured) != 0) {
    fb.u("object_count", 8);
  }
  check_trailing(fb);
  return 0;
}

// ---- ccst (23008-12 §7.2.3 Coding Constraints box) -------------------------------------------------------------

uint64_t decode_ccst(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §7.2.3");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u("all_ref_pics_intra", 1);
  fb.u("intra_pred_used", 1);
  fb.u("max_ref_per_pic", 4);
  fb.reserved(26);
  check_trailing(fb);
  return 0;
}

// ---- spatial media (Google Spherical Video V2 and Stereoscopic 3D) --------------------------------------------

constexpr std::string_view kSpatialRef = "Google Spatial Media (Spherical Video V2)";
constexpr auto kStereoModes =
    std::to_array<std::string_view>({"monoscopic", "top-bottom", "left-right", "custom", "right-left"});

uint64_t decode_st3d(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "Google Spatial Media (Stereoscopic 3D)");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint8_t mode = fb.u8("stereo_mode");
  if (const std::string_view name = name_at(kStereoModes, mode); !name.empty()) {
    fb.derived(name);
  }
  check_trailing(fb);
  return 0;
}

uint64_t decode_svhd(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kSpatialRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.str_nul("metadata_source", fb.reader().bits_left() / 8U);
  check_trailing(fb);
  return 0;
}

uint64_t decode_prhd(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kSpatialRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.fixed16_16("pose_yaw_degrees");
  fb.fixed16_16("pose_pitch_degrees");
  fb.fixed16_16("pose_roll_degrees");
  check_trailing(fb);
  return 0;
}

// A 0.32 fixed-point fraction of the full range, as a decimal text.
std::string fraction_text(uint32_t raw) {
  std::string s = std::to_string(static_cast<double>(raw) / 4294967296.0);
  while (s.size() > 3 && s.back() == '0') {
    s.pop_back();
  }
  return s;
}

uint64_t decode_equi(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kSpatialRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  for (const char* name :
       {"projection_bounds_top", "projection_bounds_bottom", "projection_bounds_left", "projection_bounds_right"}) {
    fb.derived(fraction_text(fb.u32(name)));
  }
  check_trailing(fb);
  return 0;
}

uint64_t decode_cbmp(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kSpatialRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u32("layout");
  fb.u32("padding");
  check_trailing(fb);
  return 0;
}

// ---- padb, stdp, stsh (sample table extras) ---------------------------------------------------------------------

uint64_t decode_padb(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.7.6");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t sample_count = fb.u32("sample_count");
  const auto declared = static_cast<uint32_t>((uint64_t{sample_count} + 1U) / 2U);
  const uint32_t entries = fitting_entries(fb, declared, 1);
  fb.array("entries", entries);
  for (uint32_t i = 0; i < entries; ++i) {
    if (!FieldBuilder::materialise(i, entries)) {
      br.skip_bytes(1);
      continue;
    }
    fb.array_element("entry", i);
    fb.reserved(1);
    fb.u("pad1", 3);
    fb.reserved(1);
    fb.u("pad2", 3);
    fb.end();
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

uint64_t decode_stdp(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.5.3");
  if (!known_version(fb, 0)) {
    return 0;
  }
  // sample_count comes from `stsz`; the priorities run to the end of the box.
  const auto count = static_cast<uint32_t>(std::min<uint64_t>(br.bits_left() / 16U, UINT32_MAX));
  fb.array("priorities", count);
  for (uint32_t i = 0; i < count; ++i) {
    if (FieldBuilder::materialise(i, count)) {
      fb.u16("priority[" + std::to_string(i) + "]");
    } else {
      br.skip_bytes(2);
    }
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

uint64_t decode_stsh(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.6.3");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t declared = fb.u32("entry_count");
  fb.diag(Severity::Info, "CNT-1030", "stsh is a legacy shadow sync table, rarely used");
  const uint32_t entries = fitting_entries(fb, declared, 8);
  fb.array("entries", entries);
  for (uint32_t i = 0; i < entries; ++i) {
    if (!FieldBuilder::materialise(i, entries)) {
      br.skip_bytes(8);
      continue;
    }
    fb.array_element("entry", i);
    fb.u32("shadowed_sample_number");
    fb.u32("sync_sample_number");
    fb.end();
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

// ---- grpl children, ipro, xml, bxml -----------------------------------------------------------------------------

uint64_t decode_entity_group(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.18.3");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u32("group_id");
  const uint32_t declared = fb.u32("num_entities_in_group");
  const uint32_t count = fitting_entries(fb, declared, 4);
  fb.array("entity_ids", count);
  for (uint32_t i = 0; i < count; ++i) {
    if (FieldBuilder::materialise(i, count)) {
      fb.u32("entity_id[" + std::to_string(i) + "]");
    } else {
      br.skip_bytes(4);
    }
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

// The `sinf` children follow the count.
uint64_t decode_ipro(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.5");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u16("protection_count");
  return fb.bytes_consumed();
}

constexpr size_t kXmlPreviewChars = 256;

uint64_t decode_xml(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.2");
  if (!known_version(fb, 0)) {
    return 0;
  }
  const std::string text = fb.str_fixed("xml", static_cast<uint32_t>(fb.reader().bits_left() / 8U));
  if (text.size() > kXmlPreviewChars) {
    derived_sibling(fb, "xml", text.substr(0, kXmlPreviewChars) + "...");
  }
  return 0;
}

uint64_t decode_bxml(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 14496-12:2022 §8.11.2");
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.bytes("data", fb.reader().bits_left() / 8U);
  return 0;
}

// ---- 3GPP asset boxes (TS 26.244 §8) -----------------------------------------------------------------------------

constexpr std::string_view k3gppRef = "3GPP TS 26.244 §8";

// UTF-16 text with a byte order mark (the 3GPP strings are UTF-8 or UTF-16) as UTF-8; stops at a NUL unit.
std::string utf16_to_utf8(std::span<const uint8_t> bytes) {
  const bool big = bytes.size() >= 2 && bytes[0] == 0xFE;
  std::string out;
  const auto unit = [&](size_t i) {
    return static_cast<uint32_t>(big ? (bytes[i] << 8U) | bytes[i + 1] : (bytes[i + 1] << 8U) | bytes[i]);
  };
  for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
    uint32_t cp = unit(i);
    if (cp == 0) {
      break;
    }
    if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < bytes.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000) {
      cp = 0x10000U + ((cp - 0xD800U) << 10U) + (unit(i + 2) - 0xDC00U);
      i += 2;
    } else if (cp >= 0xD800 && cp < 0xE000) {
      cp = 0xFFFD;  // an unpaired surrogate is not a scalar value
    }
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0U | (cp >> 6U));
      out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000) {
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
  return out;
}

bool has_utf16_bom(std::span<const uint8_t> b) {
  return b.size() >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE));
}

// One NUL-terminated string field; a UTF-16 string (byte order mark FE FF or FF FE, NUL unit) is a Bytes field whose
// derived text is the UTF-8 conversion.
void string_field(FieldBuilder& fb, std::string_view name) {
  const std::span<const uint8_t> rest = fb.reader().remaining_bytes();
  if (has_utf16_bom(rest)) {
    size_t n = 2;
    while (n + 1 < rest.size() && (rest[n] != 0 || rest[n + 1] != 0)) {
      n += 2;
    }
    n = std::min(rest.size(), n + 2);
    const std::span<const uint8_t> raw = rest.first(n);
    const std::string text = utf16_to_utf8(raw);
    fb.bytes(name, n);
    fb.derived(text);
    return;
  }
  fb.str_nul(name, rest.size());
}

uint64_t decode_3gpp_text(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, k3gppRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  const std::string& cc = fb.node().fourcc;
  fb.lang_packed("language");
  if (cc == "titl") {
    string_field(fb, "title");
  } else if (cc == "dscp") {
    string_field(fb, "description");
  } else if (cc == "perf") {
    string_field(fb, "performer");
  } else if (cc == "auth") {
    string_field(fb, "author");
  } else if (cc == "gnre") {
    string_field(fb, "genre");
  } else {  // albm
    string_field(fb, "album_title");
    if (fb.reader().bits_left() >= 8) {
      fb.u8("track_number");
    }
  }
  check_trailing(fb);
  return 0;
}

uint64_t decode_yrrc(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, k3gppRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u16("recording_year");
  check_trailing(fb);
  return 0;
}

uint64_t decode_kywd(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, k3gppRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.lang_packed("language");
  const uint8_t count = fb.u8("keyword_count");
  fb.array("keywords", count);
  for (uint32_t i = 0; i < count; ++i) {
    fb.array_element("keyword", i);
    const uint8_t size = fb.u8("keyword_size");
    if (const std::span<const uint8_t> rest = fb.reader().remaining_bytes();
        has_utf16_bom(rest) && rest.size() >= size) {
      const std::string text = utf16_to_utf8(rest.first(size));  // a UTF-16 keyword: Bytes plus the UTF-8 text
      fb.bytes("keyword_info", size);
      fb.derived(text);
    } else {
      fb.str_fixed("keyword_info", size);
    }
    fb.end();
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

// `rtng` (entity, criteria) and `clsf` (entity, table) differ only in the two leading fields.
uint64_t decode_rtng_clsf(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, k3gppRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  const bool rating = fb.node().fourcc == "rtng";
  fb.fourcc(rating ? "rating_entity" : "classification_entity");
  if (rating) {
    fb.fourcc("rating_criteria");
  } else {
    fb.u16("classification_table");
  }
  fb.lang_packed("language");
  string_field(fb, rating ? "rating_info" : "classification_info");
  check_trailing(fb);
  return 0;
}

uint64_t decode_loci(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, k3gppRef);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.lang_packed("language");
  string_field(fb, "name");
  const uint8_t role = fb.u8("role");
  constexpr auto kRoles = std::to_array<std::string_view>({"shooting location", "real location", "fictional location"});
  if (const std::string_view name = name_at(kRoles, role); !name.empty()) {
    fb.derived(name);
  }
  fb.fixed16_16("longitude");
  fb.fixed16_16("latitude");
  fb.fixed16_16("altitude");
  string_field(fb, "astronomical_body");
  string_field(fb, "additional_notes");
  check_trailing(fb);
  return 0;
}

// ---- QuickTime leftovers -------------------------------------------------------------------------------------------

constexpr std::string_view kQtff = "QTFF";

uint64_t decode_text_entry(BoxContext& ctx, BitReader& /*br*/, FieldBuilder& fb) {
  read_sample_entry_prefix(ctx, fb);
  const SpecRefScope scope(fb, "QTFF Text Sample Description");
  fb.u32("display_flags");
  const int32_t justification = fb.i32("text_justification");
  fb.derived(justification == 0 ? "left" : justification == 1 ? "center" : justification == -1 ? "right" : "");
  fb.array("background_color", 3);
  for (int i = 0; i < 3; ++i) {
    fb.u16("background_color[" + std::to_string(i) + "]");
  }
  fb.end();
  fb.group("default_text_box");
  fb.i16("top");
  fb.i16("left");
  fb.i16("bottom");
  fb.i16("right");
  fb.end();
  fb.reserved(64);
  fb.u16("font_number");
  fb.u16("font_face");
  fb.reserved(8);
  fb.reserved(16);
  fb.array("foreground_color", 3);
  for (int i = 0; i < 3; ++i) {
    fb.u16("foreground_color[" + std::to_string(i) + "]");
  }
  fb.end();
  if (fb.reader().bits_left() >= 8) {
    fb.str_fixed("text_name", fb.u8("text_name_length"));
  }
  return fb.bytes_consumed();
}

uint64_t decode_tcmi(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kQtff);
  if (!known_version(fb, 0)) {
    return 0;
  }
  fb.u16("text_font");
  fb.u16("text_face");
  fb.u16("text_size");
  for (const char* group : {"text_color", "background_color"}) {
    fb.array(group, 3);
    for (int i = 0; i < 3; ++i) {
      fb.u16(std::string(group) + "[" + std::to_string(i) + "]");
    }
    fb.end();
  }
  fb.str_fixed("font_name", fb.u8("font_name_length"));
  check_trailing(fb);
  return 0;
}

uint64_t decode_load(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kQtff);
  fb.i32("preload_start_time");
  fb.i32("preload_duration");
  const uint32_t flags = fb.u32("preload_flags");
  if ((flags & 3U) != 0) {
    fb.derived((flags & 1U) != 0 ? "preload always" : "preload only if the track is enabled");
  }
  fb.u32("default_hints");
  check_trailing(fb);
  return 0;
}

uint64_t decode_crgn(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kQtff);
  const uint16_t size = fb.u16("region_size");
  fb.group("region_boundary_box");
  fb.i16("top");
  fb.i16("left");
  fb.i16("bottom");
  fb.i16("right");
  fb.end();
  // region_size counts itself and the box: the clip region data is the rest of the region.
  constexpr uint32_t kRegionHeader = 10;
  const uint64_t available = fb.reader().bits_left() / 8U;
  const uint64_t declared = size > kRegionHeader ? size - kRegionHeader : 0;
  if (declared > available) {
    fb.diag(Severity::Error, "CNT-1014",
            "region_size " + std::to_string(size) + " is larger than the box (" + std::to_string(available) +
                " bytes of region data present)");
  }
  if (const uint64_t n = std::min(declared, available); n > 0) {
    fb.bytes("clip_region_data", n);
  }
  check_trailing(fb);
  return 0;
}

uint64_t decode_kmat(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kQtff);
  if (!known_version(fb, 0)) {
    return 0;
  }
  if (const uint64_t n = fb.reader().bits_left() / 8U; n > 0) {
    fb.bytes("matte_data", n);  // a matte image description followed by the compressed matte
  }
  return 0;
}

uint64_t decode_glbl(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "FFmpeg / QTFF global codec header");
  if (const uint64_t n = fb.reader().bits_left() / 8U; n > 0) {
    fb.bytes("global_header", n);
  }
  return 0;
}

// ---- Sony / Canon MTDT (inside the USMT uuid box) ------------------------------------------------------------------

uint64_t decode_mtdt(BoxContext& /*ctx*/, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "Sony/Canon USMT metadata");
  const uint16_t declared = fb.u16("entry_count");
  fb.array("entries", declared);
  constexpr uint32_t kEntryHeader = 8;
  for (uint32_t i = 0; i < declared; ++i) {
    if (br.bits_left() < uint64_t{kEntryHeader} * 8U) {
      fb.diag(Severity::Error, "CNT-1014",
              "MTDT declares " + std::to_string(declared) + " entries; " + std::to_string(i) + " fit in the box");
      break;
    }
    const bool shown = FieldBuilder::materialise(i, declared);
    if (shown) {
      fb.array_element("entry", i);
    }
    const uint16_t size = shown ? fb.u16("size") : static_cast<uint16_t>(br.u(16));
    if (size < kEntryHeader || uint64_t{size} - 2U > br.bits_left() / 8U) {
      if (shown) {
        fb.diag(Severity::Error, "CNT-1014", "MTDT entry size " + std::to_string(size) + " does not fit the box");
        fb.end();
      }
      break;
    }
    if (!shown) {
      br.skip_bytes(size - 2U);
      continue;
    }
    fb.u16("language");
    fb.u16("encoding");
    fb.u16("type");
    fb.bytes("value", size - kEntryHeader);
    fb.end();
  }
  fb.end();
  check_trailing(fb);
  return 0;
}

}  // namespace

OVT_BOX_DECODER("dfLa", "*", &decode_dfla)
OVT_BOX_DECODER("dac3", "*", &decode_dac3)
OVT_BOX_DECODER("dec3", "*", &decode_dec3)
OVT_BOX_DECODER("chnl", "*", &decode_chnl)
OVT_BOX_DECODER("ccst", "*", &decode_ccst)
OVT_BOX_DECODER("st3d", "*", &decode_st3d)
OVT_BOX_DECODER("svhd", "*/sv3d", &decode_svhd)
OVT_BOX_DECODER("prhd", "*/proj", &decode_prhd)
OVT_BOX_DECODER("equi", "*/proj", &decode_equi)
OVT_BOX_DECODER("cbmp", "*/proj", &decode_cbmp)
OVT_BOX_DECODER("padb", "*", &decode_padb)
OVT_BOX_DECODER("stdp", "*", &decode_stdp)
OVT_BOX_DECODER("stsh", "*", &decode_stsh)
OVT_BOX_DECODER("grpl/*", "*/grpl", &decode_entity_group)
OVT_BOX_DECODER("ipro", "*", &decode_ipro)
OVT_BOX_DECODER("xml ", "*", &decode_xml)
OVT_BOX_DECODER("bxml", "*", &decode_bxml)
OVT_BOX_DECODER("titl", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("dscp", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("perf", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("auth", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("gnre", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("albm", "*/udta", &decode_3gpp_text)
OVT_BOX_DECODER("yrrc", "*/udta", &decode_yrrc)
OVT_BOX_DECODER("kywd", "*/udta", &decode_kywd)
OVT_BOX_DECODER("rtng", "*/udta", &decode_rtng_clsf)
OVT_BOX_DECODER("clsf", "*/udta", &decode_rtng_clsf)
OVT_BOX_DECODER("loci", "*/udta", &decode_loci)
OVT_BOX_DECODER("text", "*/stsd", &decode_text_entry)
OVT_BOX_DECODER("tcmi", "*", &decode_tcmi)
OVT_BOX_DECODER("load", "*", &decode_load)
OVT_BOX_DECODER("crgn", "*", &decode_crgn)
OVT_BOX_DECODER("kmat", "*/matt", &decode_kmat)
OVT_BOX_DECODER("glbl", "*", &decode_glbl)
OVT_BOX_DECODER("MTDT", "*", &decode_mtdt)

}  // namespace ovt::container::isobmff
