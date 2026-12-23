// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Matroska/WebM model (chapter 08 §8.6.7, WI-4.202). Source of truth: RFC 9559 (Tracks §5.1.4, Video/Colour
// §5.1.4.1.28, BlockAdditionMapping §5.1.4.1.17), RFC 8794 §11.1 (mandatory elements) and the Dolby Vision
// configuration record (`dvcC` / `dvvC`, DV-ISOBMFF / DV-Matroska).
//
// SPEC-ASSUMPTION(#1265): the points §8.6.7 leaves open, decided here (issue #1265 proposes them for the spec):
//   1. TrackInfo for Matroska: `handler` from TrackType (1 Video, 2 Audio, 0x11 Subtitle, 0x20 Metadata, 0x10
//      Auxiliary, else Unknown) with `handler_fourcc` "vide"/"soun"/"subt"/"meta"/""; `sample_entry_fourcc`,
//      `original_format` and `codec_string` stay empty (a Matroska track has no sample entry); `sample_count` is 0
//      (known only once the SampleTable of part b is built; the model does not scan the Clusters);
//      `codec_private` holds CodecPrivate (fourcc avcC / hvcC / av1C by CodecID, else empty) and then the `dvcC` /
//      `dvvC` BlockAddIDExtraData of a Dolby Vision BlockAdditionMapping.
//   2. The group C decoders are not run over CodecPrivate nodes (BoxContext ancestors ["mkv","CodecPrivate"]): the
//      bytes are handed over verbatim, which is what ovt_AnalysisDecoderApi.create() receives (§8.1.3).
//   3. `timescale = round(1e9 / TimestampScale)`; every time stays in TimestampScale ticks (exact for the default).
//   4. CNT-EBML-0007 fills {depth|node} and the limit from WalkResult.bound_kind.
//   5. HDR10+ and the in-band SEI are not probed: Matroska HdrMetadata is box-level (Colour, MasteringMetadata,
//      BlockAdditionMapping), so `has_hdr10plus` stays 0 and CNT-5011 is never raised. The BlockAdditions RPU probe
//      is WI-4.202b (#1266).
//   6. The mandatory-element check (CNT-EBML-0008) skips elements that have a schema default, masters carrying a
//      truncation or resync finding, every master when the walk hit a bound, and Clusters that are not expanded
//      (their checks belong to the SampleTable of WI-4.202b).
#include "container/ebml/matroska_model.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "container/diagnostics.h"
#include "container/ebml/ebml_schema.h"
#include "ovt/color.h"

namespace ovt::container::ebml {

namespace {

using Node = fb::BoxNodeT;
using Bytes = std::vector<uint8_t>;

static_assert(sizeof(ovt_ColorDescription) == 44, "HdrMetadata.color is the 44-byte ovt_ColorDescription image");

constexpr uint64_t kDefaultTimestampScale = 1'000'000;
constexpr size_t kMaxExtraBytes = 1U << 20;  // CodecPrivate / BlockAddIDExtraData bytes copied into a model

// ---- node access ----------------------------------------------------------------------------------------------

const Node* child(const Node& n, std::string_view name) {
  for (const auto& c : n.children) {
    if (c->description == name) {
      return c.get();
    }
  }
  return nullptr;
}

const Node* first_segment(const WalkResult& walk) {
  for (const auto& n : walk.top_level) {
    if (n->description == "Segment") {
      return n.get();
    }
  }
  return nullptr;
}

const fb::FieldT* value_field(const Node& n) {
  return n.fields.empty() ? nullptr : n.fields.front().get();
}

std::optional<uint64_t> uint_of(const Node& parent, std::string_view name) {
  const Node* c = child(parent, name);
  const fb::FieldT* f = c != nullptr ? value_field(*c) : nullptr;
  return f != nullptr ? std::optional<uint64_t>(f->uvalue) : std::nullopt;
}

uint64_t uint_or(const Node& parent, std::string_view name, uint64_t dflt) {
  return uint_of(parent, name).value_or(dflt);
}

std::optional<double> float_of(const Node& parent, std::string_view name) {
  const Node* c = child(parent, name);
  const fb::FieldT* f = c != nullptr ? value_field(*c) : nullptr;
  if (f == nullptr) {
    return std::nullopt;
  }
  uint64_t v = 0;
  for (const uint8_t b : f->bytes) {
    v = (v << 8U) | b;
  }
  if (f->bytes.size() == 4) {
    return static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(v)));
  }
  return f->bytes.size() == 8 ? std::bit_cast<double>(v) : 0.0;
}

std::string string_of(const Node& parent, std::string_view name, std::string_view dflt = {}) {
  const Node* c = child(parent, name);
  const fb::FieldT* f = c != nullptr ? value_field(*c) : nullptr;
  return f != nullptr ? f->svalue : std::string(dflt);
}

uint64_t abs_offset(const Node& n) {
  return n.file_span ? n.file_span->offset() : 0;
}

uint64_t payload_begin(const Node& n) {
  return abs_offset(n) + n.header_length;
}

uint64_t payload_size(const Node& n) {
  return n.file_span && n.file_span->length() > n.header_length ? n.file_span->length() - n.header_length : 0;
}

Bytes payload_bytes(const io::RandomAccessFile& file, const Node& n) {
  Bytes b(static_cast<size_t>(std::min<uint64_t>(payload_size(n), kMaxExtraBytes)));
  b.resize(file.read(payload_begin(n), b.size(), b.data()));
  return b;
}

const EbmlElementDef* def_of(const Node& n) {
  uint32_t id = 0;
  const std::string_view hex = std::string_view(n.fourcc).substr(std::min<size_t>(2, n.fourcc.size()));
  const auto r = std::from_chars(hex.data(), hex.data() + hex.size(), id, 16);
  return r.ec == std::errc() ? lookup(id) : nullptr;
}

std::unique_ptr<fb::DiagnosticT> make_diag(DiagCode code, std::string message, uint64_t byte_offset) {
  const DiagInfo& info = diag(code);
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(info.severity);
  d->code = std::string(info.code);
  d->message = std::move(message);
  d->span = std::make_unique<fb::BitSpan>(byte_offset * 8U, 0U);
  d->spec_ref = std::string(info.spec_ref);
  return d;
}

// 1e9 / TimestampScale, rounded: not an integer for most scales (3 000 000 -> 333, 20 833 -> 48 001). Times stay in
// TimestampScale ticks, so a rounded timescale only misstates the tick length by under half a unit in the last place.
uint32_t timescale_of(uint64_t scale) {
  const uint64_t ts = (1'000'000'000ULL + scale / 2) / std::max<uint64_t>(scale, 1);
  return static_cast<uint32_t>(std::clamp<uint64_t>(ts, 1, std::numeric_limits<uint32_t>::max()));
}

uint64_t timestamp_scale(const Node* segment) {
  const Node* info = segment != nullptr ? child(*segment, "Info") : nullptr;
  const uint64_t s =
      info != nullptr ? uint_or(*info, "TimestampScale", kDefaultTimestampScale) : kDefaultTimestampScale;
  return s == 0 ? kDefaultTimestampScale : s;
}

std::vector<const Node*> track_entries(const Node* segment) {
  std::vector<const Node*> out;
  if (segment == nullptr) {
    return out;
  }
  for (const auto& tracks : segment->children) {
    if (tracks->description == "Tracks") {
      for (const auto& e : tracks->children) {
        if (e->description == "TrackEntry") {
          out.push_back(e.get());
        }
      }
    }
  }
  return out;
}

// ---- Dolby Vision ----------------------------------------------------------------------------------------------

std::string fourcc_text(uint64_t v) {
  std::string s(4, '?');
  for (size_t i = 0; i < 4; ++i) {
    const auto c = static_cast<char>((v >> (8U * (3U - i))) & 0xFFU);
    s[i] = (c >= 0x20 && c < 0x7F) ? c : '?';
  }
  return s;
}

struct DolbyConfig {
  std::string fourcc;
  uint64_t mapping_offset = 0;
  uint8_t profile = 0;
  uint8_t level = 0;
  bool rpu = false;
  bool el = false;
  bool bl = false;
  uint8_t bl_compat = 0;
  Bytes record;
};

// The DOVIDecoderConfigurationRecord: version major/minor, then profile(7) level(6) rpu(1) el(1) bl(1), then the
// 4-bit bl_signal_compatibility_id.
std::optional<DolbyConfig> dolby_config(const io::RandomAccessFile& file, const Node& entry) {
  for (const auto& m : entry.children) {
    if (m->description != "BlockAdditionMapping") {
      continue;
    }
    const std::string type = fourcc_text(uint_or(*m, "BlockAddIDType", 0));
    const Node* extra = child(*m, "BlockAddIDExtraData");
    if ((type != "dvcC" && type != "dvvC" && type != "dvwC") || extra == nullptr) {
      continue;
    }
    DolbyConfig c;
    c.record = payload_bytes(file, *extra);
    if (c.record.size() < 5) {
      continue;
    }
    c.fourcc = type;
    c.mapping_offset = abs_offset(*m);
    c.profile = static_cast<uint8_t>(c.record[2] >> 1U);
    c.level = static_cast<uint8_t>(((c.record[2] & 1U) << 5U) | (c.record[3] >> 3U));
    c.rpu = ((c.record[3] >> 2U) & 1U) != 0;
    c.el = ((c.record[3] >> 1U) & 1U) != 0;
    c.bl = (c.record[3] & 1U) != 0;
    c.bl_compat = static_cast<uint8_t>(c.record[4] >> 4U);
    return c;
  }
  return std::nullopt;
}

// ---- HdrMetadata ------------------------------------------------------------------------------------------------

uint32_t scaled(std::optional<double> v, double unit, uint32_t max) {
  return v ? static_cast<uint32_t>(std::clamp(std::llround(*v * unit), 0LL, static_cast<long long>(max))) : 0;
}

std::unique_ptr<fb::HdrSignalT> signal(std::string source, int64_t box_offset, int64_t sample_index, bool present,
                                       std::string summary) {
  auto s = std::make_unique<fb::HdrSignalT>();
  s->source = std::move(source);
  s->box_offset = box_offset;
  s->sample_index = sample_index;
  s->unit_index = -1;
  s->present = present;
  s->summary = std::move(summary);
  return s;
}

bool is_sdr_transfer(uint8_t t) {
  return t == 1 || t == 6 || t == 13 || t == 14 || t == 15;
}

// MasteringMetadata -> the ovt_ColorDescription fields (R, G, B order; 0.00002 and 0.0001 cd/m2 units).
void fill_mastering(const Node& m, ovt_ColorDescription& c) {
  static constexpr std::array<std::string_view, 3> kPrimary = {"PrimaryR", "PrimaryG", "PrimaryB"};
  for (size_t i = 0; i < kPrimary.size(); ++i) {
    c.mdcv_primaries[i][0] =
        static_cast<uint16_t>(scaled(float_of(m, std::string(kPrimary.at(i)) + "ChromaticityX"), 50000.0, 65535));
    c.mdcv_primaries[i][1] =
        static_cast<uint16_t>(scaled(float_of(m, std::string(kPrimary.at(i)) + "ChromaticityY"), 50000.0, 65535));
  }
  c.mdcv_white_point[0] = static_cast<uint16_t>(scaled(float_of(m, "WhitePointChromaticityX"), 50000.0, 65535));
  c.mdcv_white_point[1] = static_cast<uint16_t>(scaled(float_of(m, "WhitePointChromaticityY"), 50000.0, 65535));
  c.mdcv_max_luminance = scaled(float_of(m, "LuminanceMax"), 10000.0, 0xFFFFFFFF);
  c.mdcv_min_luminance = scaled(float_of(m, "LuminanceMin"), 10000.0, 0xFFFFFFFF);
}

uint8_t chroma_format_of(const Node& colour) {
  const auto horz = uint_of(colour, "ChromaSubsamplingHorz");
  const auto vert = uint_of(colour, "ChromaSubsamplingVert");
  if (!horz || !vert) {
    return 0;
  }
  return *horz == 1 ? (*vert == 1 ? 1 : 2) : 3;
}

uint8_t chroma_siting_of(const Node& colour) {
  const uint64_t horz = uint_or(colour, "ChromaSitingHorz", 0);
  const uint64_t vert = uint_or(colour, "ChromaSitingVert", 0);
  if (horz == 1 && vert == 1) {
    return 3;  // top-left
  }
  if (horz == 1 && vert == 2) {
    return 1;  // left
  }
  return horz == 2 && vert == 2 ? 2 : 0;  // center
}

struct ColourInfo {
  ovt_ColorDescription c{};
  bool present = false;
  bool statics = false;  // MasteringMetadata present
  std::string summary = "no Colour element";
};

ColourInfo read_colour(const Node* colour) {
  ColourInfo r;
  r.c.struct_size = sizeof(ovt_ColorDescription);
  if (colour == nullptr) {
    return r;
  }
  r.present = true;
  ovt_ColorDescription& c = r.c;
  c.primaries = static_cast<uint8_t>(uint_or(*colour, "Primaries", 2));
  c.transfer = static_cast<uint8_t>(uint_or(*colour, "TransferCharacteristics", 2));
  c.matrix = static_cast<uint8_t>(uint_or(*colour, "MatrixCoefficients", 2));
  c.full_range = uint_or(*colour, "Range", 0) == 2 ? 1 : 0;
  c.bit_depth = static_cast<uint8_t>(uint_or(*colour, "BitsPerChannel", 0));
  c.chroma_format = chroma_format_of(*colour);
  c.chroma_siting = chroma_siting_of(*colour);
  c.max_cll = static_cast<uint16_t>(std::min<uint64_t>(uint_or(*colour, "MaxCLL", 0), 65535));
  c.max_fall = static_cast<uint16_t>(std::min<uint64_t>(uint_or(*colour, "MaxFALL", 0), 65535));
  if (const Node* m = child(*colour, "MasteringMetadata"); m != nullptr) {
    r.statics = true;
    fill_mastering(*m, c);
  }
  r.summary = "primaries " + std::to_string(c.primaries) + ", transfer " + std::to_string(c.transfer) + ", matrix " +
              std::to_string(c.matrix) + ", range " + std::to_string(uint_or(*colour, "Range", 0)) + ", MaxCLL " +
              std::to_string(c.max_cll) + ", MaxFALL " + std::to_string(c.max_fall) +
              (r.statics ? ", with MasteringMetadata" : ", no MasteringMetadata");
  return r;
}

// §8.4.6 step 3 for what Matroska can see (HDR10+ is not probed, see assumption 6).
fb::HdrKind classify(const ColourInfo& colour, bool dolby) {
  const ovt_ColorDescription& c = colour.c;
  if (dolby) {
    return fb::HdrKind::DolbyVision;
  }
  if (!colour.present) {
    return fb::HdrKind::Unknown;
  }
  if (c.transfer == 16) {
    return colour.statics ? fb::HdrKind::HDR10 : fb::HdrKind::PQ_NoStatic;
  }
  if (c.transfer == 18) {
    return fb::HdrKind::HLG;
  }
  const bool sdr_primaries = c.primaries == 1 || c.primaries == 5 || c.primaries == 6;
  return is_sdr_transfer(c.transfer) || sdr_primaries ? fb::HdrKind::SDR : fb::HdrKind::Unknown;
}

void fill_dolby(const std::optional<DolbyConfig>& dv, fb::HdrMetadataT& h) {
  h.signals.push_back(signal("mkv_blockadd_dv", dv ? static_cast<int64_t>(dv->mapping_offset) : -1, -1, dv.has_value(),
                             dv ? dv->fourcc + " profile " + std::to_string(dv->profile) + " level " +
                                      std::to_string(dv->level) + " bl_signal_compatibility_id " +
                                      std::to_string(dv->bl_compat)
                                : "no Dolby Vision BlockAdditionMapping"));
  if (dv) {
    h.dv_profile = dv->profile;
    h.dv_level = dv->level;
    h.dv_bl_compat_id = dv->bl_compat;
    h.dv_rpu_present = dv->rpu;
    h.dv_el_present = dv->el;
    h.dv_bl_present = dv->bl;
  }
}

std::unique_ptr<fb::HdrMetadataT> build_hdr(const io::RandomAccessFile& file, const Node& entry,
                                            uint64_t track_number) {
  auto h = std::make_unique<fb::HdrMetadataT>();
  h->track_id = static_cast<uint32_t>(track_number);
  const Node* video = child(entry, "Video");
  const Node* colour_node = video != nullptr ? child(*video, "Colour") : nullptr;
  ColourInfo colour = read_colour(colour_node);
  h->signals.push_back(signal("mkv_colour",
                              colour_node != nullptr ? static_cast<int64_t>(abs_offset(*colour_node)) : -1, -1,
                              colour.present, colour.summary));
  const std::optional<DolbyConfig> dv = dolby_config(file, entry);
  fill_dolby(dv, *h);
  h->kind = classify(colour, dv.has_value());
  if (h->kind == fb::HdrKind::DolbyVision) {
    colour.c.has_dolby_vision = 1;
    colour.c.dv_profile = h->dv_profile;
    colour.c.dv_level = h->dv_level;
  } else if (h->kind == fb::HdrKind::PQ_NoStatic) {
    h->diagnostics.push_back(make_diag(DiagCode::CNT_5012, "PQ without static metadata", abs_offset(*colour_node)));
  }
  h->color.resize(sizeof(colour.c));
  std::memcpy(h->color.data(), &colour.c, sizeof(colour.c));  // little-endian hosts only (§0.5.6)
  return h;
}

// ---- TrackInfo and EncryptionInfo ------------------------------------------------------------------------------

fb::Codec codec_of(std::string_view id) {
  if (id == "V_MPEG4/ISO/AVC") {
    return fb::Codec::H264;
  }
  if (id == "V_MPEGH/ISO/HEVC") {
    return fb::Codec::H265;
  }
  if (id == "V_AV1") {
    return fb::Codec::AV1;
  }
  if (id == "V_VP9") {
    return fb::Codec::VP9;
  }
  if (id == "V_MPEGI/ISO/VVC") {
    return fb::Codec::H266;
  }
  return id.starts_with("V_MPEG2") ? fb::Codec::MPEG2 : fb::Codec::Unknown;
}

std::string config_fourcc(fb::Codec codec) {
  switch (codec) {
    case fb::Codec::H264:
      return "avcC";
    case fb::Codec::H265:
      return "hvcC";
    case fb::Codec::AV1:
      return "av1C";
    default:
      return {};
  }
}

std::unique_ptr<fb::TrackInfoT> build_track(const io::RandomAccessFile& file, const Node& entry, uint32_t index,
                                            uint64_t scale, std::optional<double> duration_ticks) {
  auto t = std::make_unique<fb::TrackInfoT>();
  t->index = index;
  t->track_id = static_cast<uint32_t>(uint_or(entry, "TrackNumber", 0));
  switch (uint_or(entry, "TrackType", 0)) {
    case 1:
      t->handler = fb::HandlerType::Video;
      t->handler_fourcc = "vide";
      break;
    case 2:
      t->handler = fb::HandlerType::Audio;
      t->handler_fourcc = "soun";
      break;
    case 0x11:
      t->handler = fb::HandlerType::Subtitle;
      t->handler_fourcc = "subt";
      break;
    case 0x20:
      t->handler = fb::HandlerType::Metadata;
      t->handler_fourcc = "meta";
      break;
    case 0x10:
      t->handler = fb::HandlerType::Auxiliary;
      break;
    default:
      break;
  }
  t->codec = codec_of(string_of(entry, "CodecID"));
  t->timescale = timescale_of(scale);
  t->movie_timescale = t->timescale;
  t->duration = duration_ticks ? static_cast<uint64_t>(std::llround(std::max(*duration_ticks, 0.0)))
                               : std::numeric_limits<uint64_t>::max();
  t->tkhd_duration = t->duration;
  t->duration_seconds = duration_ticks ? *duration_ticks * static_cast<double>(scale) / 1e9 : -1.0;
  t->language = string_of(entry, "LanguageBCP47", string_of(entry, "Language", "eng"));
  t->enabled = uint_or(entry, "FlagEnabled", 1) != 0;
  t->in_movie = true;
  if (const Node* v = child(entry, "Video"); v != nullptr) {
    t->coded_width = static_cast<uint32_t>(uint_or(*v, "PixelWidth", 0));
    t->coded_height = static_cast<uint32_t>(uint_or(*v, "PixelHeight", 0));
    t->width = static_cast<double>(uint_or(*v, "DisplayWidth", t->coded_width));
    t->height = static_cast<double>(uint_or(*v, "DisplayHeight", t->coded_height));
  }
  if (const Node* a = child(entry, "Audio"); a != nullptr) {
    t->channel_count = static_cast<uint32_t>(uint_or(*a, "Channels", 1));
    t->sample_rate = float_of(*a, "SamplingFrequency").value_or(8000.0);
    t->sample_size = static_cast<uint32_t>(uint_or(*a, "BitDepth", 0));
  }
  t->is_encrypted = child(entry, "ContentEncodings") != nullptr &&
                    child(*child(entry, "ContentEncodings"), "ContentEncoding") != nullptr &&
                    child(*child(*child(entry, "ContentEncodings"), "ContentEncoding"), "ContentEncryption") != nullptr;
  if (const Node* cp = child(entry, "CodecPrivate"); cp != nullptr) {
    auto p = std::make_unique<fb::CodecPrivateT>();
    p->fourcc = config_fourcc(t->codec);
    p->bytes = payload_bytes(file, *cp);
    p->box_offset = abs_offset(*cp);
    t->codec_private.push_back(std::move(p));
  }
  if (const std::optional<DolbyConfig> dv = dolby_config(file, entry); dv) {
    auto p = std::make_unique<fb::CodecPrivateT>();
    p->fourcc = dv->fourcc;
    p->bytes = dv->record;
    p->box_offset = dv->mapping_offset;
    t->codec_private.push_back(std::move(p));
  }
  t->trak_offset = abs_offset(entry);
  return t;
}

std::unique_ptr<fb::EncryptionInfoT> build_encryption(const io::RandomAccessFile& file, const Node& entry) {
  const Node* encodings = child(entry, "ContentEncodings");
  const Node* encoding = encodings != nullptr ? child(*encodings, "ContentEncoding") : nullptr;
  const Node* enc = encoding != nullptr ? child(*encoding, "ContentEncryption") : nullptr;
  if (enc == nullptr) {
    return nullptr;
  }
  auto e = std::make_unique<fb::EncryptionInfoT>();
  e->track_id = static_cast<uint32_t>(uint_or(entry, "TrackNumber", 0));
  const uint64_t algo = uint_or(*enc, "ContentEncAlgo", 0);
  const Node* aes = child(*enc, "ContentEncAESSettings");
  const uint64_t mode = aes != nullptr ? uint_or(*aes, "AESSettingsCipherMode", 0) : 0;
  static constexpr std::array<std::string_view, 5> kNames = {"unknown", "DES", "3DES", "Twofish", "Blowfish"};
  if (algo == 5) {
    e->scheme_type = mode == 1 ? "AES-CTR" : (mode == 2 ? "AES-CBC" : "AES");
  } else {
    e->scheme_type = algo < kNames.size() ? std::string(kNames.at(algo)) : "unknown(" + std::to_string(algo) + ")";
  }
  if (const Node* kid = child(*enc, "ContentEncKeyID"); kid != nullptr) {
    e->default_kid = payload_bytes(file, *kid);
  }
  e->default_is_protected = true;
  return e;
}

// ---- diagnostics of the whole tree -----------------------------------------------------------------------------

std::string_view parent_path(std::string_view path) {
  const size_t cut = path.rfind('\\');
  return cut == std::string_view::npos ? std::string_view() : path.substr(0, cut);
}

// Parent path -> the mandatory children (min_occurs >= 1) that have no schema default.
const std::unordered_map<std::string, std::vector<const EbmlElementDef*>>& mandatory_children() {
  static const auto table = [] {
    std::unordered_map<std::string, std::vector<const EbmlElementDef*>> t;
    for (const EbmlElementDef& d : ebml_elements()) {
      const std::string_view path(d.path);
      if (d.min_occurs >= 1 && d.default_value == nullptr && !path.starts_with("\\(")) {
        t[std::string(parent_path(path))].push_back(&d);
      }
    }
    return t;
  }();
  return table;
}

bool size_valid(const EbmlElementDef& d, uint64_t size) {
  switch (d.type) {
    case EbmlType::UInteger:
    case EbmlType::Integer:
      return size <= 8;
    case EbmlType::Float:
      return size == 0 || size == 4 || size == 8;
    case EbmlType::Date:
      return size == 0 || size == 8;
    default:
      return true;
  }
}

std::string_view type_name(EbmlType t) {
  switch (t) {
    case EbmlType::UInteger:
      return "uinteger";
    case EbmlType::Integer:
      return "integer";
    case EbmlType::Float:
      return "float";
    case EbmlType::Date:
      return "date";
    default:
      return "other";
  }
}

// The tree depth is bounded by kMaxDepth (the walk stops there), so the recursion is too.
// NOLINTNEXTLINE(misc-no-recursion)
void check_nodes(const std::vector<std::unique_ptr<Node>>& nodes, bool check_mandatory, DiagList& out) {
  for (const auto& n : nodes) {
    const EbmlElementDef* def = def_of(*n);
    if (def != nullptr && def->type != EbmlType::Master && n->payload_span && n->fields.empty() &&
        !size_valid(*def, n->payload_span->length())) {
      out.push_back(make_diag(DiagCode::CNT_EBML_0006,
                              "value of element " + n->fourcc + " (" + def->name + ") has size " +
                                  std::to_string(n->payload_span->length()) + ", invalid for type " +
                                  std::string(type_name(def->type)),
                              abs_offset(*n)));
    }
    const bool damaged = std::ranges::any_of(
        n->diagnostics, [](const auto& d) { return d->code == "CNT-EBML-0003" || d->code == "CNT-EBML-0001"; });
    if (def != nullptr && def->type == EbmlType::Master && check_mandatory && !damaged && !is_cluster(*n)) {
      if (const auto it = mandatory_children().find(def->path); it != mandatory_children().end()) {
        for (const EbmlElementDef* want : it->second) {
          const bool present =
              std::ranges::any_of(n->children, [&](const auto& c) { return c->fourcc == id_string(want->id); });
          if (!present) {
            out.push_back(make_diag(DiagCode::CNT_EBML_0008,
                                    std::string("mandatory element ") + want->name + " missing in " + def->name,
                                    abs_offset(*n)));
          }
        }
      }
    }
    check_nodes(n->children, check_mandatory, out);
  }
}

}  // namespace

MatroskaModel build_matroska_model(const io::RandomAccessFile& file, const WalkResult& walk) {
  MatroskaModel m;
  const Node* segment = first_segment(walk);
  const uint64_t scale = timestamp_scale(segment);
  std::optional<double> duration;
  if (const Node* info = segment != nullptr ? child(*segment, "Info") : nullptr; info != nullptr) {
    duration = float_of(*info, "Duration");
  }
  uint32_t index = 0;
  for (const Node* entry : track_entries(segment)) {
    m.tracks.push_back(build_track(file, *entry, index++, scale, duration));
    if (uint_or(*entry, "TrackType", 0) == 1) {
      m.hdr.push_back(build_hdr(file, *entry, uint_or(*entry, "TrackNumber", 0)));
    }
    if (auto e = build_encryption(file, *entry); e) {
      m.encryption.push_back(std::move(e));
    }
  }
  if (walk.bound_hit) {
    const bool depth = walk.bound_kind == BoundKind::Depth;
    m.diagnostics.push_back(make_diag(DiagCode::CNT_EBML_0007,
                                      std::string("EBML walk stopped at the ") + (depth ? "depth" : "node") +
                                          " bound (" + std::to_string(depth ? kMaxDepth : kMaxNodes) + ")",
                                      0));
  }
  check_nodes(walk.top_level, !walk.bound_hit, m.diagnostics);
  return m;
}

}  // namespace ovt::container::ebml
