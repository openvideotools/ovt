// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, the rows of chapter 08 §8.3.1-§8.3.10 marked phase 4 (WI-4.214): the audio codec configurations
// `dfLa`, `dac3`, `dec3` and `chnl`; the spatial-media boxes `st3d`, `svhd`, `prhd`, `equi` and `cbmp`; and the rare
// ISO boxes `ccst`, `padb`, `stdp`, `stsh`, `ipro`, `xml `, `bxml` and the entity groups of `grpl` (WI-4.214a; the 3GPP
// asset boxes, the QuickTime leftovers and the Sony/Canon boxes follow in WI-4.214b). `trgr`, `elng`, `hmhd`, `pdin`
// and `leva` were decoded in phase 1 (movie.cpp, fragment_boxes.cpp); the walker now also descends into `trgr`, `grpl`
// and `ipro`.
//
// SPEC-ASSUMPTION(#945): AT3 needs a box-coverage report no WI provides; see docs/acceptance/wi/WI-4.214.md.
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

// ---- ccst (23008-12 §6.5.x) -----------------------------------------------------------------------------------

uint64_t decode_ccst(BoxContext& /*ctx*/, BitReader& /*br*/, FieldBuilder& fb) {
  const SpecRefScope scope(fb, "ISO/IEC 23008-12:2022 §6.5.x");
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
  const uint32_t declared = static_cast<uint32_t>((uint64_t{sample_count} + 1U) / 2U);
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

}  // namespace ovt::container::isobmff
