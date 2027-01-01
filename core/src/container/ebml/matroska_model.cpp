// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The Matroska/WebM model (chapter 08 §8.6.7, WI-4.202). Source of truth: RFC 9559 (Tracks §5.1.4, Video/Colour
// §5.1.4.1.28, BlockAdditionMapping §5.1.4.1.17, Block and lacing §10, Cues §5.1.5), RFC 8794 §11.1 (mandatory
// elements) and the Dolby Vision configuration record (`dvcC` / `dvvC`, DV-ISOBMFF / DV-Matroska).
//
// Decisions of §8.6.7 / WI-4.202 (spec questions #1265, #1266):
//   1. TrackInfo for Matroska: `handler` from TrackType (1 Video, 2 Audio, 0x11 Subtitle, 0x20 Metadata, 0x10
//      Auxiliary, else Unknown) with `handler_fourcc` "vide"/"soun"/"subt"/"meta"/""; `sample_entry_fourcc`,
//      `original_format` and `codec_string` stay empty (a Matroska track has no sample entry); `sample_count` is 0
//      (it is known only after build_sample_table(); the model does not scan the Clusters for it);
//      `codec_private[0]` is CodecPrivate (fourcc avcC / hvcC / av1C by CodecID), the `dvcC` / `dvvC`
//      BlockAddIDExtraData of a Dolby Vision BlockAdditionMapping is its own entry.
//   2. `timescale = round(1e9 / TimestampScale)`; every time stays in TimestampScale ticks (exact for the default).
//   3. BlockAdditions: BlockAddID 4 is ITU-T T.35 unless the track's BlockAdditionMapping says otherwise, and only
//      the T.35 header (first bytes of BlockAdditional) is read: Dolby gives the DV RPU signal, HDR10+ sets
//      `has_hdr10plus`. Profile 5/8 RPUs are in-band NAL units: the §8.4.6 sync-sample probe of WI-4.217 (hdr_probe.h)
//      reads the first sync frames of a video track (CodecPrivate parameter sets, SEI, NAL 62, AV1 metadata OBUs),
//      adds its findings to the signals above and raises CNT-5011 when a dvcC / dvvC mapping finds no RPU. A track
//      with ContentEncodings is not probed (§8.4.6 rule 2).
//   4. `dts` is ClusterTimestamp + the block's relative timestamp (a presentation time, not monotonic for B-frame
//      video); `cts_offset` is 0. A lace whose sizes do not fit its Block gives no frames for that Block and
//      CNT-EBML-0003 at the Block.
//   5. The mandatory-element check (CNT-EBML-0008) skips elements that have a schema default, masters carrying a
//      truncation or resync finding, every master when the walk hit a bound, and Clusters that are not expanded
//      (the Cluster checks run while a SampleTable is built).
#include "container/ebml/matroska_model.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "color/hdr_kind.hpp"
#include "container/diagnostics.h"
#include "container/ebml/codec_private.hpp"
#include "container/ebml/ebml_schema.h"
#include "container/hdr_probe.h"
#include "demux/unit_split.h"
#include "ovt/color.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::ebml {

namespace {

namespace bitstream = color::bitstream;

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

// ---- blocks and Clusters ---------------------------------------------------------------------------------------

struct Frame {
  uint64_t offset = 0;
  uint32_t size = 0;
};

// One BlockMore: its BlockAddID and the first bytes of BlockAdditional (the ITU-T T.35 header is read from them).
struct Addition {
  uint64_t id = 1;
  std::array<uint8_t, 8> head{};
  size_t head_size = 0;
};

struct Block {
  uint64_t track = 0;
  int64_t ts = 0;  // Cluster timestamp + the block's relative timestamp
  uint64_t element_offset = 0;
  uint64_t payload_pos = 0;         // first byte of the SimpleBlock / Block payload: libavformat's `pkt->pos` (#1559)
  uint64_t duration = 0;            // BlockDuration, 0 = none
  bool keyframe = false;            // SimpleBlock flag, or a BlockGroup without ReferenceBlock
  std::vector<Addition> additions;  // BlockMore elements of a BlockGroup's BlockAdditions
  bool lace_error = false;
  std::vector<Frame> frames;
};

// Xiph lacing (RFC 9559 §10.3): each size but the last is a run of 255s ended by a smaller byte.
bool xiph_sizes(const Bytes& head, size_t& pos, size_t count, std::vector<uint64_t>& sizes) {
  for (size_t i = 0; i + 1 < count; ++i) {
    uint64_t sz = 0;
    uint8_t b = 0;
    do {
      if (pos >= head.size()) {
        return false;
      }
      b = head[pos++];
      sz += b;
    } while (b == 255);
    sizes.push_back(sz);
  }
  return true;
}

// EBML lacing (RFC 9559 §10.5): the first size as a vint, then signed differences (the vint minus its bias).
bool ebml_sizes(const Bytes& head, size_t& pos, size_t count, std::vector<uint64_t>& sizes) {
  int64_t prev = 0;
  for (size_t i = 0; i + 1 < count; ++i) {
    const Vint v = read_vint(std::span<const uint8_t>(head).subspan(std::min(pos, head.size())), kMaxSizeLength);
    if (v.status != VintStatus::Ok) {
      return false;
    }
    pos += v.length;
    const int64_t bias = (int64_t{1} << (7U * v.length - 1U)) - 1;
    const int64_t sz = i == 0 ? static_cast<int64_t>(v.value) : prev + static_cast<int64_t>(v.value) - bias;
    if (sz < 0) {
      return false;
    }
    sizes.push_back(static_cast<uint64_t>(sz));
    prev = sz;
  }
  return true;
}

// Frame sizes of a lace (RFC 9559 §10.3 to §10.5): `lacing` 1 Xiph, 2 fixed, 3 EBML; `pos` is the lace count byte.
bool expand_lace(const Bytes& head, size_t pos, uint64_t data_len, unsigned lacing, std::vector<uint64_t>& sizes,
                 uint64_t& header_end) {
  if (pos >= head.size()) {
    return false;
  }
  const size_t count = size_t{head[pos++]} + 1;
  if (lacing == 2) {
    const uint64_t rest = data_len - pos;
    if (rest % count != 0) {
      return false;
    }
    sizes.assign(count, rest / count);
    header_end = pos;
    return true;
  }
  if (!(lacing == 1 ? xiph_sizes(head, pos, count, sizes) : ebml_sizes(head, pos, count, sizes))) {
    return false;
  }
  uint64_t total = 0;
  for (const uint64_t sz : sizes) {
    total += sz;
    if (total > data_len - std::min<uint64_t>(pos, data_len)) {
      return false;
    }
  }
  sizes.push_back(data_len - pos - total);
  header_end = pos;
  return true;
}

// Decodes a SimpleBlock or Block payload (track vint, int16 timestamp, flags, lace) into frames. False when the
// header does not decode; `out.lace_error` is set when only the lace is malformed.
bool parse_block(const io::RandomAccessFile& file, uint64_t data_begin, uint64_t data_len, Block& out) {
  Bytes head(static_cast<size_t>(std::min<uint64_t>(data_len, kMaxBlockHeaderBytes)));
  head.resize(file.read(data_begin, head.size(), head.data()));
  const Vint track = read_vint(head, kMaxSizeLength);
  if (track.status != VintStatus::Ok || head.size() < track.length + 3U) {
    return false;
  }
  size_t pos = track.length;
  const auto rel = static_cast<int16_t>((uint16_t{head[pos]} << 8U) | head[pos + 1]);
  const uint8_t flags = head[pos + 2];
  pos += 3;
  out.track = track.value;
  out.ts += rel;
  out.keyframe = out.keyframe || (flags & 0x80U) != 0;
  const unsigned lacing = (flags >> 1U) & 3U;
  std::vector<uint64_t> sizes;
  uint64_t header_end = pos;
  if (lacing == 0) {
    sizes.push_back(data_len - pos);
  } else if (!expand_lace(head, pos, data_len, lacing, sizes, header_end)) {
    out.lace_error = true;
    return true;
  }
  uint64_t at = data_begin + header_end;
  for (const uint64_t s : sizes) {
    if (s > std::numeric_limits<uint32_t>::max()) {
      out.lace_error = true;
      out.frames.clear();
      return true;
    }
    out.frames.push_back({at, static_cast<uint32_t>(s)});
    at += s;
  }
  return true;
}

// The Blocks of one Cluster in file order. The Cluster is expanded into a temporary copy: the walked tree stays lazy.
struct ClusterBlocks {
  uint64_t offset = 0;         // file offset of the Cluster element
  uint64_t payload_start = 0;  // first byte of the Cluster payload (Cues positions count from here)
  std::vector<Block> blocks;
  DiagList diagnostics;
};

void add_blocks(const io::RandomAccessFile& file, const Node& n, int64_t cluster_ts, std::vector<Block>& out,
                DiagList& diags) {
  Block b;
  b.ts = cluster_ts;
  b.element_offset = abs_offset(n);
  const Node* data = &n;
  if (n.description == "BlockGroup") {
    data = child(n, "Block");
    b.keyframe = child(n, "ReferenceBlock") == nullptr;
    b.duration = uint_or(n, "BlockDuration", 0);
    if (data == nullptr) {
      diags.push_back(
          make_diag(DiagCode::CNT_EBML_0008, "mandatory element Block missing in BlockGroup", abs_offset(n)));
      return;
    }
    if (const Node* adds = child(n, "BlockAdditions"); adds != nullptr) {
      for (const auto& more : adds->children) {
        const Node* body = more->description == "BlockMore" ? child(*more, "BlockAdditional") : nullptr;
        if (body != nullptr) {
          Addition a;
          a.id = uint_or(*more, "BlockAddID", 1);
          a.head_size =
              file.read(payload_begin(*body), std::min<uint64_t>(payload_size(*body), a.head.size()), a.head.data());
          b.additions.push_back(a);
        }
      }
    }
  }
  b.payload_pos = payload_begin(*data);
  if (!parse_block(file, payload_begin(*data), payload_size(*data), b)) {
    return;
  }
  if (b.lace_error) {
    diags.push_back(
        make_diag(DiagCode::CNT_EBML_0003, "lace frame sizes of block exceed the block", abs_offset(*data)));
  }
  out.push_back(std::move(b));
}

ClusterBlocks read_cluster(const io::RandomAccessFile& file, const Node& cluster) {
  ClusterBlocks r;
  r.offset = abs_offset(cluster);
  r.payload_start = payload_begin(cluster);
  Node tmp;
  tmp.fourcc = cluster.fourcc;
  tmp.header_length = cluster.header_length;
  tmp.file_span = std::make_unique<fb::ByteSpan>(*cluster.file_span);
  expand_node(file, tmp);
  const std::optional<uint64_t> ts = uint_of(tmp, "Timestamp");
  if (!ts) {
    r.diagnostics.push_back(
        make_diag(DiagCode::CNT_EBML_0008, "mandatory element Timestamp missing in Cluster", r.offset));
  }
  for (const auto& c : tmp.children) {
    if (c->description == "SimpleBlock" || c->description == "BlockGroup") {
      add_blocks(file, *c, static_cast<int64_t>(ts.value_or(0)), r.blocks, r.diagnostics);
    }
  }
  return r;
}

std::vector<const Node*> clusters_of(const Node* segment) {
  std::vector<const Node*> out;
  if (segment != nullptr) {
    for (const auto& c : segment->children) {
      if (is_cluster(*c) && c->file_span) {
        out.push_back(c.get());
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

// The walk reported the element as extending past its parent or the end of the file (CNT-EBML-0003): its payload is
// cut, so a configuration record read from it would be partial.
bool is_truncated(const Node& n) {
  return std::ranges::any_of(n.diagnostics, [](const auto& d) { return d->code == "CNT-EBML-0003"; });
}

struct DolbyConfig {
  std::string fourcc;
  uint64_t mapping_offset = 0;
  uint64_t record_begin = 0;  // file offset of the first byte of the record (BlockAddIDExtraData payload)
  bool truncated = false;     // the BlockAddIDExtraData element extends past its parent or the file (CNT-EBML-0003)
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
    c.record_begin = payload_begin(*extra);
    c.truncated = is_truncated(*extra);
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

// What the BlockAdditions of the first kMaxProbeBlocks blocks of a track carry (§8.6.7, WI-4.202b): ITU-T T.35 messages
// in BlockAddID 4, told apart by their header only (no payload is decoded).
struct T35Probe {
  uint32_t probed = 0;
  int64_t dolby_sample = -1;  // frame index of the first block with a Dolby T.35 header (the DV RPU)
  uint64_t dolby_offset = 0;  // file offset of that block
  int64_t hdr10plus_sample = -1;
};

// BlockAddIDType of a BlockAdditionMapping whose BlockAddIDValue is `id`, if the track has one.
std::optional<uint64_t> mapped_type(const Node& entry, uint64_t id) {
  for (const auto& m : entry.children) {
    if (m->description == "BlockAdditionMapping" && uint_or(*m, "BlockAddIDValue", 0) == id) {
      return uint_or(*m, "BlockAddIDType", 0);
    }
  }
  return std::nullopt;
}

constexpr uint64_t kBlockAddIdT35 =
    4;  // BlockAddID and BlockAddIDType of ITU-T T.35 metadata (block-additions registry)

enum class T35Kind : uint8_t { Other, Dolby, Hdr10Plus };

// country 0xB5, provider 0x003B, oriented code 0x00000800 (Dolby) / provider 0x003C, 0x0001, application_identifier 4
// (HDR10+, §8.4.6 step 2).
T35Kind t35_kind(const Addition& a) {
  static constexpr std::array<uint8_t, 7> kDolby{0xB5, 0x00, 0x3B, 0x00, 0x00, 0x08, 0x00};
  static constexpr std::array<uint8_t, 6> kHdr10Plus{0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04};
  if (a.head_size >= kDolby.size() && std::equal(kDolby.begin(), kDolby.end(), a.head.begin())) {
    return T35Kind::Dolby;
  }
  if (a.head_size >= kHdr10Plus.size() && std::equal(kHdr10Plus.begin(), kHdr10Plus.end(), a.head.begin())) {
    return T35Kind::Hdr10Plus;
  }
  return T35Kind::Other;
}

// Folds the BlockAdditions of one block (at frame index `frame`) into `p`. The mapping decides what an ID is; with
// none, ID 4 is T.35 (never assumed to be a DV RPU).
void note_additions(const Node& entry, const Block& b, int64_t frame, T35Probe& p) {
  for (const Addition& a : b.additions) {
    const std::optional<uint64_t> type = mapped_type(entry, a.id);
    if (type ? *type != kBlockAddIdT35 : a.id != kBlockAddIdT35) {
      continue;
    }
    const T35Kind kind = t35_kind(a);
    if (kind == T35Kind::Dolby && p.dolby_sample < 0) {
      p.dolby_sample = frame;
      p.dolby_offset = b.element_offset;
    } else if (kind == T35Kind::Hdr10Plus && p.hdr10plus_sample < 0) {
      p.hdr10plus_sample = frame;
    }
  }
}

T35Probe probe_t35(const io::RandomAccessFile& file, const Node* segment, const Node& entry, uint64_t track,
                   const jobs::Cancel& cancel) {
  T35Probe p;
  int64_t frames = 0;
  for (const Node* c : clusters_of(segment)) {
    cancel.throw_if_requested();
    for (const Block& b : read_cluster(file, *c).blocks) {
      if (b.track != track) {
        continue;
      }
      note_additions(entry, b, frames, p);
      frames += static_cast<int64_t>(b.frames.size());
      if (++p.probed >= kMaxProbeBlocks) {
        return p;
      }
    }
  }
  return p;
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

// §8.4.6 step 3 for what Matroska can see (HDR10+ is not probed, see assumption 6), by the shared rule (WI-1.240d).
fb::HdrKind classify(const ColourInfo& colour, bool dolby, bool hdr10plus) {
  if (!dolby && !colour.present) {
    return fb::HdrKind::Unknown;
  }
  color::HdrSignals s;
  s.primaries = colour.c.primaries;
  s.transfer = colour.c.transfer;
  s.mastering = colour.statics;
  s.hdr10plus = hdr10plus;
  s.dolby_vision = dolby;
  return static_cast<fb::HdrKind>(color::classify_hdr(s));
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

// ---- the in-band bitstream probe (§8.4.6 step 2, WI-4.217) ---------------------------------------------------------

// Blocks of one track read looking for sync frames: the scan is bounded in blocks as well as in sync frames and bytes,
// so a file with no keyframe (or a hostile one) costs a fixed amount.
constexpr uint32_t kMaxScanBlocks = 4096;

struct InbandProbe {
  FindingsSink findings;
  uint32_t probed = 0;  // sync frames handed to the probe
  bool ran = false;     // the codec has a probe and the frames are readable
};

std::optional<bitstream::Codec> probe_codec(std::string_view codec_id) {
  if (codec_id == "V_MPEG4/ISO/AVC") {
    return bitstream::Codec::H264;
  }
  if (codec_id == "V_MPEGH/ISO/HEVC") {
    return bitstream::Codec::H265;
  }
  if (codec_id == "V_AV1") {
    return bitstream::Codec::AV1;
  }
  return std::nullopt;
}

// The frames of `track` from the start of the file up to the max_sync_samples-th sync frame (or a bound), as the
// SampleTable the probe loop takes: `offset` / `size` address the frame bytes, `is_sync` is the block's keyframe flag,
// and the index of a frame is its position among the frames of the track (the index build_sample_table() gives it).
fb::SampleTableT scan_sync_frames(const io::RandomAccessFile& file, const Node* segment, uint64_t track,
                                  const HdrProbeOptions& options, const jobs::Cancel& cancel) {
  fb::SampleTableT t;
  uint32_t scanned = 0;
  uint32_t syncs = 0;
  uint64_t sync_bytes = 0;
  for (const Node* c : clusters_of(segment)) {
    cancel.throw_if_requested();
    for (const Block& b : read_cluster(file, *c).blocks) {
      if (b.track != track) {
        continue;
      }
      for (const Frame& f : b.frames) {
        t.offset.push_back(f.offset);
        t.size.push_back(f.size);
        t.is_sync.push_back(b.keyframe);
        ++t.count;
        if (b.keyframe) {
          ++syncs;
          sync_bytes += f.size;
        }
      }
      if (syncs >= options.max_sync_samples || (!options.allow_slow_scan && sync_bytes > options.max_bytes) ||
          ++scanned >= kMaxScanBlocks) {
        return t;
      }
    }
  }
  return t;
}

// §8.4.6 (#2113): a track with ContentEncodings (header stripping, compression, encryption) is not probed.
void probe_inband(const io::RandomAccessFile& file, const Node* segment, const Node& entry, uint64_t track,
                  const jobs::Cancel& cancel, InbandProbe& r) {
  const std::optional<bitstream::Codec> codec = probe_codec(string_of(entry, "CodecID"));
  if (!codec || child(entry, "ContentEncodings") != nullptr) {
    return;
  }
  ProbeStream stream;
  stream.codec = *codec;
  stream.framing = *codec == bitstream::Codec::AV1 ? demux::Framing::Av1Obu : demux::Framing::LengthPrefixed;
  const HdrProbeOptions options;
  // The configuration record first: its parameter sets give the colour and bit depth, sample -1 as in ISOBMFF.
  if (const Node* priv = child(entry, "CodecPrivate"); priv != nullptr) {
    const Bytes record = payload_bytes(file, *priv);
    const ConfigUnits cfg = config_units(*codec, record);
    stream.nal_length_size = cfg.nal_length_size;
    for (const auto& unit : cfg.units) {
      try {
        bitstream::probe_unit(*codec, unit, {-1, -1}, r.findings);
      } catch (const ParseError&) {
        // a malformed parameter set: the stream's own copies are still probed
      }
    }
  }
  const fb::SampleTableT frames = scan_sync_frames(file, segment, track, options, cancel);
  const SampleReader read = [&file, &frames](uint64_t i, uint64_t size, std::vector<uint8_t>& bytes) {
    bytes.resize(static_cast<size_t>(size));
    bytes.resize(file.read(frames.offset[i], bytes.size(), bytes.data()));
  };
  r.probed = probe_sync_samples(frames, stream, options, cancel, read, r.findings);
  r.ran = true;
}

// What the bitstream adds to the Colour element's description: SEI statics where the element has none, the format
// fields it lacks, and the code points when there is no Colour element at all.
void apply_inband(const FindingsSink& f, ColourInfo& colour) {
  ovt_ColorDescription& c = colour.c;
  if (const auto& mdcv = f.sei_mdcv(); !colour.statics && mdcv) {
    const bitstream::Mdcv& m = *mdcv;
    for (size_t i = 0; i < 3; ++i) {
      c.mdcv_primaries[i][0] = m.x.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
      c.mdcv_primaries[i][1] = m.y.at(i);  // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index)
    }
    c.mdcv_white_point[0] = m.wx;
    c.mdcv_white_point[1] = m.wy;
    c.mdcv_max_luminance = m.max;
    c.mdcv_min_luminance = m.min;
    colour.statics = true;
  }
  if (const auto& cll = f.sei_cll(); c.max_cll == 0 && c.max_fall == 0 && cll) {
    c.max_cll = cll->max_cll;
    c.max_fall = cll->max_fall;
  }
  if (const auto& s = f.stream_colour(); s) {
    if (c.bit_depth == 0) {
      c.bit_depth = s->bit_depth;
    }
    if (c.chroma_format == 0) {
      c.chroma_format = s->chroma_format;
    }
    if (!colour.present && s->description_present) {
      c.primaries = s->triple.primaries;
      c.transfer = s->triple.transfer;
      c.matrix = s->triple.matrix;
      c.full_range = s->triple.full_range ? 1 : 0;
      colour.present = true;
    }
  }
}

std::unique_ptr<fb::HdrMetadataT> build_hdr(const io::RandomAccessFile& file, const Node* segment, const Node& entry,
                                            uint64_t track_number, const jobs::Cancel& cancel) {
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
  const T35Probe probe = probe_t35(file, segment, entry, track_number, cancel);
  const bool rpu = probe.dolby_sample >= 0;
  h->probed_samples = probe.probed;
  h->signals.push_back(signal("mkv_blockadd_dv", -1, probe.dolby_sample, rpu,
                              rpu ? "Dolby T.35 header in BlockAdditions (BlockAddID 4)"
                                  : "no Dolby T.35 in the BlockAdditions of the probed blocks"));
  h->signals.push_back(signal("sei_t35_hdr10plus", -1, probe.hdr10plus_sample, probe.hdr10plus_sample >= 0,
                              probe.hdr10plus_sample >= 0
                                  ? "HDR10+ T.35 header in BlockAdditions (BlockAddID 4)"
                                  : "no HDR10+ T.35 in the BlockAdditions of the probed blocks"));
  // The in-band probe (WI-4.217): the sync frames' SEI, OBUs and NAL 62 add to what the Colour element and the
  // BlockAdditions say; the Colour element wins for the code points (§8.4.6 rule 1).
  InbandProbe inband;
  probe_inband(file, segment, entry, track_number, cancel, inband);
  const FindingsSink& found = inband.findings;
  inband.findings.add_signals_to(*h);
  // §8.4.6: probed_samples is the larger of the BlockAdditions block count and the sync frames probed.
  h->probed_samples = std::max(h->probed_samples, inband.probed);
  apply_inband(found, colour);
  const bool hdr10plus = probe.hdr10plus_sample >= 0 || found.has_hdr10plus();
  const bool any_rpu = rpu || found.has_rpu();
  colour.c.has_hdr10plus = hdr10plus ? 1 : 0;
  h->dv_rpu_present = h->dv_rpu_present || found.has_rpu();
  h->dv_el_present = h->dv_el_present || found.has_el();
  if (!dv && any_rpu) {
    h->diagnostics.push_back(make_diag(DiagCode::CNT_5010,
                                       rpu ? "Dolby Vision RPU in BlockAdditions but no dvcC/dvvC mapping"
                                           : "Dolby Vision RPU in the bitstream but no dvcC/dvvC mapping",
                                       probe.dolby_offset));
  }
  if (dv && !any_rpu && inband.ran && inband.probed > 0) {
    h->diagnostics.push_back(make_diag(DiagCode::CNT_5011,
                                       dv->fourcc + " present but no RPU found in " + std::to_string(inband.probed) +
                                           " sync samples or the BlockAdditions of the probed blocks",
                                       dv->mapping_offset));
  }
  h->kind = classify(colour, dv.has_value() || any_rpu, hdr10plus);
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

// The configuration records of one TrackEntry through the group C decoders: CodecPrivate (avcC / hvcC / av1C by
// CodecID) and the Dolby Vision BlockAddIDExtraData (§8.6.7, WI-4.202c).
void decode_records(const io::RandomAccessFile& file, const Node& entry, const fb::TrackInfoT& track,
                    std::vector<CodecPrivateTree>& out) {
  // A record from a truncated element is not decoded: the walk already reported CNT-EBML-0003 on the element, and
  // partial fields must not look like a complete record.
  const auto add = [&](std::string_view fourcc, const Bytes& bytes, uint64_t begin) {
    if (auto node = decode_codec_private(fourcc, bytes, begin); node != nullptr) {
      out.push_back({track.track_id, std::string(fourcc), std::move(node)});
    }
  };
  if (const Node* cp = child(entry, "CodecPrivate"); cp != nullptr) {
    const std::string fourcc = config_fourcc(track.codec);
    if (!fourcc.empty() && !is_truncated(*cp)) {
      add(fourcc, payload_bytes(file, *cp), payload_begin(*cp));
    }
  }
  if (const std::optional<DolbyConfig> dv = dolby_config(file, entry); dv && !dv->truncated) {
    add(dv->fourcc, dv->record, dv->record_begin);
  }
}

ContentCompression build_compression(const io::RandomAccessFile& file, const Node& entry) {
  ContentCompression c;
  const Node* encodings = child(entry, "ContentEncodings");
  const Node* encoding = encodings != nullptr ? child(*encodings, "ContentEncoding") : nullptr;
  const Node* comp = encoding != nullptr ? child(*encoding, "ContentCompression") : nullptr;
  // ContentEncodingScope (default 1): the compression applies to the frames only with bit 0x1; a scope of CodecPrivate
  // only (2) or of the next encoding (4) leaves them as stored, as libavformat reads it (#2115).
  if (comp == nullptr || (uint_or(*encoding, "ContentEncodingScope", 1) & 1U) == 0) {
    return c;
  }
  c.present = true;
  c.algo = uint_or(*comp, "ContentCompAlgo", 0);
  if (const Node* s = child(*comp, "ContentCompSettings"); s != nullptr) {
    c.settings = payload_bytes(file, *s);
  }
  return c;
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

using CueKey = std::tuple<uint64_t, uint64_t, uint64_t>;  // track, Cluster file offset, position in its payload

// Cues: the blocks they point at. CueClusterPosition counts from the Segment payload, CueRelativePosition from the
// first byte of the Cluster payload (RFC 9559 §5.1.5.1).
std::set<CueKey> cued_blocks(const Node& segment) {
  std::set<CueKey> cued;
  for (const auto& cues : segment.children) {
    if (cues->description != "Cues") {
      continue;
    }
    for (const auto& point : cues->children) {
      for (const auto& pos : point->children) {
        if (pos->description == "CueTrackPositions") {
          cued.emplace(uint_or(*pos, "CueTrack", 0), payload_begin(segment) + uint_or(*pos, "CueClusterPosition", 0),
                       uint_or(*pos, "CueRelativePosition", 0));
        }
      }
    }
  }
  return cued;
}

// Appends the frames of `b` to `t`; false once the table is full.
bool append_frames(fb::SampleTableT& t, const Block& b, bool sync, uint64_t default_ticks,
                   std::vector<uint64_t>* block_pos) {
  const uint64_t per_frame = b.duration != 0 ? b.duration / b.frames.size() : default_ticks;
  for (size_t i = 0; i < b.frames.size(); ++i) {
    if (t.count >= kMaxSamples) {
      t.diagnostics.push_back(make_diag(DiagCode::CNT_2031,
                                        "sample count exceeds " + std::to_string(kMaxSamples) + ", table truncated",
                                        b.element_offset));
      return false;
    }
    t.dts.push_back(b.ts + static_cast<int64_t>(i * per_frame));
    t.cts_offset.push_back(0);
    t.duration.push_back(static_cast<uint32_t>(std::min<uint64_t>(per_frame, std::numeric_limits<uint32_t>::max())));
    t.offset.push_back(b.frames[i].offset);
    if (block_pos != nullptr) {
      block_pos->push_back(b.payload_pos);
    }
    t.size.push_back(b.frames[i].size);
    t.is_sync.push_back(sync);
    t.sample_description_index.push_back(1);
    t.chunk_index.push_back(0);
    t.fragment_index.push_back(-1);
    ++t.count;
  }
  return true;
}

}  // namespace

MatroskaModel build_matroska_model(const io::RandomAccessFile& file, const WalkResult& walk,
                                   const jobs::Cancel& cancel) {
  MatroskaModel m;
  const Node* segment = first_segment(walk);
  const uint64_t scale = timestamp_scale(segment);
  std::optional<double> duration;
  if (const Node* info = segment != nullptr ? child(*segment, "Info") : nullptr; info != nullptr) {
    duration = float_of(*info, "Duration");
  }
  uint32_t index = 0;
  for (const Node* entry : track_entries(segment)) {
    cancel.throw_if_requested();
    m.tracks.push_back(build_track(file, *entry, index++, scale, duration));
    decode_records(file, *entry, *m.tracks.back(), m.codec_private);
    if (uint_or(*entry, "TrackType", 0) == 1) {
      m.hdr.push_back(build_hdr(file, segment, *entry, uint_or(*entry, "TrackNumber", 0), cancel));
    }
    m.compression.push_back(build_compression(file, *entry));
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

std::unique_ptr<fb::SampleTableT> build_sample_table(const io::RandomAccessFile& file, const WalkResult& walk,
                                                     uint64_t track_number, const jobs::Cancel& cancel,
                                                     std::vector<uint64_t>* block_pos) {
  if (block_pos != nullptr) {
    block_pos->clear();
  }
  auto t = std::make_unique<fb::SampleTableT>();
  const Node* segment = first_segment(walk);
  const uint64_t scale = timestamp_scale(segment);
  t->track_id = static_cast<uint32_t>(track_number);
  t->timescale = timescale_of(scale);
  uint64_t default_ticks = 0;
  for (const Node* e : track_entries(segment)) {
    if (uint_or(*e, "TrackNumber", 0) == track_number) {
      default_ticks = (uint_or(*e, "DefaultDuration", 0) + scale / 2) / scale;
    }
  }
  const std::set<CueKey> cued = segment != nullptr ? cued_blocks(*segment) : std::set<CueKey>();
  for (const Node* cluster : clusters_of(segment)) {
    cancel.throw_if_requested();
    ClusterBlocks cb = read_cluster(file, *cluster);
    for (auto& d : cb.diagnostics) {
      t->diagnostics.push_back(std::move(d));
    }
    for (const Block& b : cb.blocks) {
      if (b.track != track_number || b.frames.empty()) {
        continue;
      }
      const bool sync = b.keyframe || cued.contains({track_number, cb.offset, b.element_offset - cb.payload_start});
      if (!append_frames(*t, b, sync, default_ticks, block_pos)) {
        return t;
      }
    }
  }
  return t;
}

namespace {

// Every CodecPrivate and BlockAddIDExtraData node below `root`, keyed by (is Dolby, payload offset), found in one pass
// (iterative, so a deep tree cannot exhaust the stack): O(N) in the nodes of the Segment, whatever the number of
// records. `visited` counts the nodes looked at.
using HolderMap = std::map<std::pair<bool, uint64_t>, Node*>;
HolderMap index_holders(Node& root, size_t* visited) {
  HolderMap out;
  std::vector<Node*> stack{&root};
  while (!stack.empty()) {
    Node* n = stack.back();
    stack.pop_back();
    if (visited != nullptr) {
      ++*visited;
    }
    const bool dolby = n->description == "BlockAddIDExtraData";
    if ((dolby || n->description == "CodecPrivate") && n->file_span) {
      out.try_emplace({dolby, n->file_span->offset() + n->header_length}, n);
    }
    for (auto& c : n->children) {
      stack.push_back(c.get());
    }
  }
  return out;
}

// The decoded node stands for a box with an 8-byte header that is not in the file. Under its element the node is the
// record itself: it starts at the first byte of the record with no header (header_length 0), so it lies inside its
// parent, and the spans of its own fields and diagnostics (relative to its start) lose the 64 header bits.
void rebase_to_record(fb::BoxNodeT& node) {
  constexpr uint64_t kHeaderBits = 64;
  if (!node.file_span || node.file_span->length() < 8) {
    return;
  }
  node.file_span = std::make_unique<fb::ByteSpan>(node.file_span->offset() + 8, node.file_span->length() - 8);
  node.header_length = 0;
  // A span that starts inside the synthetic header describes the header, not the record: it is clamped to the start
  // of the record (offset 0) and keeps only the part that lies in the record.
  const auto move_span = [](const std::unique_ptr<fb::BitSpan>& span) {
    const uint64_t begin = span->bit_offset();
    const uint64_t end = begin + span->bit_length();
    const uint64_t new_end = end > kHeaderBits ? end - kHeaderBits : 0;
    const uint64_t new_begin = begin >= kHeaderBits ? begin - kHeaderBits : 0;
    return std::make_unique<fb::BitSpan>(static_cast<uint32_t>(new_begin), static_cast<uint32_t>(new_end - new_begin));
  };
  const auto move_field = [&](auto& self, fb::FieldT& f) -> void {  // NOLINT(misc-no-recursion)
    if (f.span) {
      f.span = move_span(f.span);
    }
    for (auto& c : f.children) {
      self(self, *c);
    }
  };
  for (auto& f : node.fields) {
    move_field(move_field, *f);
  }
  for (auto& d : node.diagnostics) {
    if (d->span) {
      d->span = move_span(d->span);
    }
  }
}

}  // namespace

void attach_codec_private(WalkResult& walk, MatroskaModel& model, size_t* visited) {
  Node* segment = nullptr;
  for (auto& n : walk.top_level) {
    if (n->description == "Segment") {
      segment = n.get();
      break;
    }
  }
  if (segment == nullptr) {
    return;
  }
  HolderMap holders = index_holders(*segment, visited);
  for (CodecPrivateTree& t : model.codec_private) {
    if (!t.node || !t.node->file_span) {
      continue;
    }
    // The decoded node starts 8 bytes (the synthetic box header) before the record.
    const uint64_t record_at = t.node->file_span->offset() + 8;
    const bool dolby = t.fourcc == "dvcC" || t.fourcc == "dvvC" || t.fourcc == "dvwC";
    const auto it = holders.find({dolby, record_at});
    if (it != holders.end()) {
      rebase_to_record(*t.node);
      it->second->children.push_back(std::move(t.node));
    }
  }
}

}  // namespace ovt::container::ebml
