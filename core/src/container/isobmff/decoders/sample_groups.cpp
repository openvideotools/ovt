// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Hand decoders, group D part 2: sample groups, subsamples and auxiliary information (chapter 08 §8.3.4, WI-1.210):
// `sgpd`, `sbgp`, `subs`, `saiz`, `saio`, `padb`, `stdp` and `stsh`. The contract is that of sample_tables.cpp
// (§8.2.9): the walker has read version/flags; the fixed-size tables are read window by window from the PagedSpan of
// the payload; the variable-size entries of `sgpd` and `subs` are read from the decoder's own reader (the first 1 MiB
// of the payload; an entry that crosses the end of it ends the decode with CNT-1002).
//
// The checks between boxes (CNT-2021 for `sbgp` against `sgpd`, CNT-2022 for the `sbgp` total against the sample count)
// are finish_sample_groups(), called by the walk once the children of an `stbl` or `traf` are known.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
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
#include "container/isobmff/paged_span.h"
#include "container/isobmff/sample_groups.h"
#include "container/isobmff/sample_tables.h"
#include "ovt/cxx/bitreader.hpp"

namespace ovt::container::isobmff {

using fb::SyntaxValueKind;

namespace {

constexpr std::string_view kRefSgpd = "ISO/IEC 14496-12:2022 §8.9.3";
constexpr std::string_view kRefSbgp = "ISO/IEC 14496-12:2022 §8.9.2";
constexpr std::string_view kRefSubs = "ISO/IEC 14496-12:2022 §8.7.7";
constexpr std::string_view kRefSaiz = "ISO/IEC 14496-12:2022 §8.7.8";
constexpr std::string_view kRefSaio = "ISO/IEC 14496-12:2022 §8.7.9";
constexpr std::string_view kRefPadb = "ISO/IEC 14496-12:2022 §8.7.6";
constexpr std::string_view kRefStdp = "ISO/IEC 14496-12:2022 §8.5.3";
constexpr std::string_view kRefStsh = "ISO/IEC 14496-12:2022 §8.6.3";
constexpr uint32_t kLocalIndexBase = 0x10000;  // 14496-12 §8.9.2: sbgp indices above it name the traf-local sgpd

// Stamps `spec_ref` on every top-level field a decoder adds, also when the decoder throws (CNT-1002).
class SpecRefScope {
 public:
  SpecRefScope(FieldBuilder& fb, std::string_view ref) : fb_(fb), first_(fb.node().fields.size()), ref_(ref) {}
  SpecRefScope(const SpecRefScope&) = delete;
  SpecRefScope& operator=(const SpecRefScope&) = delete;
  SpecRefScope(SpecRefScope&&) = delete;
  SpecRefScope& operator=(SpecRefScope&&) = delete;
  ~SpecRefScope() {
    auto& fields = fb_.node().fields;
    for (size_t i = first_; i < fields.size(); ++i) {
      if (fields[i] && fields[i]->spec_ref.empty()) {
        fields[i]->spec_ref = std::string(ref_);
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

std::string hex_of(std::span<const uint8_t> b) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string s;
  s.reserve(b.size() * 2U);
  for (const uint8_t v : b) {
    s.push_back(kDigits[v >> 4U]);
    s.push_back(kDigits[v & 15U]);
  }
  return s;
}

std::string fourcc_text(const std::array<char, 4>& cc) {
  std::string s(cc.data(), cc.size());
  for (char& c : s) {
    if (c < 0x20 || c > 0x7E) {
      c = '?';
    }
  }
  return s;
}

// A String sibling summary with an empty span at the end of the last field (#567).
void derived_sibling(FieldBuilder& fb, std::string_view name, std::string_view text) {
  auto& fields = fb.node().fields;
  uint64_t at = 0;
  if (!fields.empty() && fields.back() && fields.back()->span) {
    at = fields.back()->span->bit_offset() + fields.back()->span->bit_length();
  }
  auto f = std::make_unique<fb::FieldT>();
  f->name = std::string(name);
  f->kind = SyntaxValueKind::String;
  f->svalue = std::string(text);
  f->span = std::make_unique<fb::BitSpan>(at, 0);
  fields.push_back(std::move(f));
}

// One table entry being read: straight off the reader when it is not materialised, through FieldBuilder when it is.
struct Rd {
  FieldBuilder& fb;
  BitReader& r;
  bool mat;

  // NOLINTBEGIN(modernize-use-nodiscard)
  uint64_t u(std::string_view name, unsigned nbits) const { return mat ? fb.u(name, nbits) : r.u(nbits); }
  uint32_t u8(std::string_view name) const { return static_cast<uint32_t>(u(name, 8)); }
  uint32_t u16(std::string_view name) const { return static_cast<uint32_t>(u(name, 16)); }
  uint32_t u32(std::string_view name) const { return static_cast<uint32_t>(u(name, 32)); }
  int64_t i16(std::string_view name) const { return mat ? fb.i16(name) : r.i(16); }
  // NOLINTEND(modernize-use-nodiscard)
  void reserved(unsigned nbits) const {
    if (mat) {
      fb.reserved(nbits);
    } else {
      r.skip_bits(nbits);
    }
  }
  // n bytes; an empty span when the entry is not materialised.
  std::span<const uint8_t> bytes(std::string_view name, uint64_t n) const {  // NOLINT(modernize-use-nodiscard)
    if (mat) {
      return fb.bytes(name, n);
    }
    r.skip_bytes(n);
    return {};
  }
  void derived(const std::string& text) const {
    if (mat) {
      fb.derived(text);
    }
  }
};

// CNT-1014 when fewer than `declared` entries of `min_bytes` fit in `avail` bytes; returns how many do.
uint32_t fit_entries(FieldBuilder& fb, uint64_t declared, uint64_t min_bytes, uint64_t avail) {
  const uint64_t fit = min_bytes == 0 ? declared : avail / min_bytes;
  if (fit >= declared) {
    return static_cast<uint32_t>(declared);
  }
  fb.diag(Severity::Error, "CNT-1014",
          fb.node().fourcc + " declares " + std::to_string(declared) + " entries of at least " +
              std::to_string(min_bytes) + " bytes; " + std::to_string(fit) + " fit in the box");
  return static_cast<uint32_t>(fit);
}

uint64_t bytes_left(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const uint64_t total = ctx.payload_pages != nullptr ? ctx.payload_pages->size() : br.size_bits() / 8U;
  return total - std::min(total, fb.bytes_consumed());
}

void check_trailing(FieldBuilder& fb, uint64_t extra) {
  if (extra > 0) {
    fb.diag(Severity::Info, "CNT-1005", std::to_string(extra) + " unparsed trailing bytes in " + fb.node().fourcc);
  }
}

// Reads `count` entries of `entry_bytes` bytes in windows of at most 1 MiB as the array `array` (materialised entries
// are the groups `<elem>[i]`); `read(Rd, index)` reads one whole entry.
template <typename ReadEntry>
void walk_fixed(BoxContext& ctx, BitReader& br, FieldBuilder& fb, uint32_t count, unsigned entry_bytes,
                std::string_view array, std::string_view elem, ReadEntry&& read) {
  PagedSpan local(br.bytes(0, br.size_bits() / 8U));
  PagedSpan& pages = ctx.payload_pages != nullptr ? *ctx.payload_pages : local;
  const uint64_t start = fb.bytes_consumed();
  fb.array(array, count);
  const uint64_t per_window = PagedSpan::kMaxWindow / entry_bytes;
  for (uint64_t first = 0; first < count; first += per_window) {
    const uint64_t n = std::min<uint64_t>(per_window, count - first);
    const uint64_t at = start + first * entry_bytes;
    const size_t need = n * entry_bytes;
    const std::span<const uint8_t> w = pages.window(at, need);
    if (w.size() < need) {
      fb.rebind(br, at);
      throw ParseError("BR-0001", "table window shorter than the box payload", br.bit_pos());
    }
    BitReader wr(w);
    fb.rebind(wr, at);
    try {
      for (uint64_t i = first; i < first + n; ++i) {
        const bool mat = FieldBuilder::materialise(static_cast<uint32_t>(i), count);
        if (mat) {
          fb.array_element(elem, static_cast<uint32_t>(i));
        }
        read(Rd{fb, wr, mat}, i);
        if (mat) {
          fb.end();
        }
      }
    } catch (...) {
      fb.rebind(br, at);
      throw;
    }
  }
  fb.rebind(br, start + static_cast<uint64_t>(count) * entry_bytes);
  fb.end();
}

// ---- sgpd (14496-12 §8.9.3) -------------------------------------------------------------------------------------

std::string pre_roll_text(int64_t d) {
  if (d < 0) {
    return "pre-roll " + std::to_string(-d) + " samples";
  }
  return d == 0 ? std::string("no roll") : "post-roll " + std::to_string(d) + " samples";
}

// Decodes one entry of a grouping type whose syntax is known; false when the type is not known (nothing is read).
bool decode_group_entry(const Rd& e, std::string_view type) {
  if (type == "roll" || type == "prol") {
    e.derived(pre_roll_text(e.i16("roll_distance")));
  } else if (type == "rap ") {
    e.u("num_leading_samples_known", 1);
    e.u("num_leading_samples", 7);
  } else if (type == "tele") {
    e.u("level_independently_decodable", 1);
    e.reserved(7);
  } else if (type == "sync") {
    e.reserved(2);
    e.u("NAL_unit_type", 6);
  } else if (type == "seig") {
    e.reserved(8);
    e.u("crypt_byte_block", 4);
    e.u("skip_byte_block", 4);
    const uint32_t is_protected = e.u8("isProtected");
    const uint32_t iv_size = e.u8("Per_Sample_IV_Size");
    const auto kid = e.bytes("KID", 16);
    if (e.mat) {
      e.fb.derived(hex_of(kid));
    }
    if (is_protected == 1 && iv_size == 0) {
      const uint32_t n = e.u8("constant_IV_size");
      static_cast<void>(e.bytes("constant_IV", n));
    }
  } else if (type == "tscl") {
    e.u8("temporalLayerId");
    e.u("tlprofile_space", 2);
    e.u("tltier_flag", 1);
    e.u("tlprofile_idc", 5);
    e.u32("tlprofile_compatibility_flags");
    e.u("tlconstraint_indicator_flags", 48);
    e.u8("tllevel_idc");
    e.u16("tlMaxBitRate");
    e.u16("tlAvgBitRate");
    e.u8("tlConstantFrameRate");
    e.u16("tlAvgFrameRate");
  } else if (type == "alst") {
    const uint32_t roll_count = e.u16("roll_count");
    e.u16("first_output_sample");
    for (uint32_t i = 0; i < roll_count; ++i) {
      e.u32("sample_offset");
    }
    for (uint32_t i = 0; i < roll_count; ++i) {
      e.u16("num_output_samples");
      e.u16("num_total_samples");
    }
  } else if (type == "av1f") {
    e.u8("fwd_distance");
  } else if (type != "tsas" && type != "stsa" && type != "av1m" && type != "av1s" && type != "av1M") {
    return false;  // tsas, stsa, av1m, av1s and av1M have no fields
  }
  return true;
}

struct BoundedEntry {
  const std::string& type;
  uint32_t index;
  uint64_t length;
  uint64_t begin;
  bool mat;
};

// A version 1 entry with a description_length: read from a reader of exactly that many bytes, so a wrong length
// cannot shift the entries after it (14496-12 §8.9.3).
void decode_bounded_entry(FieldBuilder& fb, BitReader& br, const BoundedEntry& be) {
  BitReader sub(br.bytes(br.bit_pos() / 8U, be.length));
  fb.rebind(sub, be.begin);
  const Rd s{fb, sub, be.mat};
  bool known_type = true;
  bool overrun = false;
  try {
    known_type = decode_group_entry(s, be.type);
  } catch (const ParseError&) {
    overrun = true;
    fb.diag(Severity::Error, "CNT-1014",
            "sgpd '" + be.type + "' entry " + std::to_string(be.index) + " needs more than its description_length of " +
                std::to_string(be.length) + " bytes");
  }
  if (!known_type) {
    static_cast<void>(s.bytes("description", be.length));
  } else if (!overrun && sub.bits_left() >= 8U) {
    static_cast<void>(s.bytes("padding", sub.bits_left() / 8U));
  }
  br.skip_bytes(be.length);
  fb.rebind(br, be.begin + be.length);
}

struct SgpdParams {
  const std::string& type;
  uint8_t version;
  uint32_t default_length;
  bool length_each;
};

struct EntryPos {
  uint32_t index;
  bool mat;
};

// One sgpd entry, inside the open "entry" node when materialised; false when decoding must stop (CNT-2020).
bool decode_sgpd_entry(FieldBuilder& fb, BitReader& br, const SgpdParams& sp, const EntryPos& pos) {
  const Rd e{fb, br, pos.mat};
  uint64_t length = sp.default_length;  // 0 = not given (version 1 with a per-entry length, or version != 1)
  if (sp.length_each) {
    length = e.u32("description_length");
  }
  const uint64_t begin = fb.bytes_consumed();
  if (sp.version == 1 && length > br.bits_left() / 8U) {
    throw ParseError("BR-0001", "sgpd description_length beyond the box", br.bit_pos());
  }
  bool keep_going = true;
  if (sp.version == 1 && length > 0) {
    decode_bounded_entry(fb, br, {sp.type, pos.index, length, begin, pos.mat});
  } else if (!decode_group_entry(e, sp.type)) {
    if (sp.version == 1) {
      static_cast<void>(e.bytes("description", 0));  // description_length 0: nothing to keep
    } else {
      fb.diag(Severity::Error, "CNT-2020",
              "sgpd version " + std::to_string(sp.version) + " with unknown grouping type '" + sp.type +
                  "': the entry length is not known");
      keep_going = false;
    }
  }
  if (pos.mat) {
    fb.end();
  }
  return keep_going;
}

uint64_t decode_sgpd(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefSgpd);
  if (!known_version(fb, 2)) {
    return 0;
  }
  const uint8_t version = version_of(fb);
  const std::string type = fourcc_text(fb.fourcc("grouping_type"));
  uint32_t default_length = 0;
  if (version == 1) {
    default_length = fb.u32("default_length");
  } else if (version >= 2) {
    fb.u32("default_sample_description_index");
  }
  const uint32_t declared = fb.u32("entry_count");
  // Each entry is at least 4 bytes when it carries a description_length, else the type decides (0 for tsas / stsa).
  const bool length_each = version == 1 && default_length == 0;
  const uint32_t count =
      fit_entries(fb, declared, length_each ? 4 : (version == 1 ? default_length : 0), bytes_left(ctx, br, fb));
  // Entries of an empty type take no bytes, so the payload does not bound their number: only the entries that are
  // materialised (§8.2.5) are visited.
  const bool empty_entries = !length_each && version != 1 &&
                             (type == "tsas" || type == "stsa" || type == "av1m" || type == "av1s" || type == "av1M");
  const SgpdParams sp{type, version, default_length, length_each};
  ctx.groups.sgpd.push_back({type, count});
  fb.array("entries", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool mat = FieldBuilder::materialise(i, count);
    if (mat) {
      fb.array_element("entry", i);
    }
    if (!decode_sgpd_entry(fb, br, sp, {i, mat})) {
      break;
    }
    if (empty_entries && i == 63 && count > 1024) {
      i = count - 17;  // the next entry is the first of the last 16
    }
  }
  fb.end();
  check_trailing(fb, br.bits_left() / 8U);
  return 0;
}

// ---- sbgp (14496-12 §8.9.2) -------------------------------------------------------------------------------------

uint64_t decode_sbgp(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefSbgp);
  // The slot is reserved before anything can fail, so finish_sample_groups() pairs the states with the nodes by order.
  ctx.groups.sbgp.emplace_back();
  const size_t slot = ctx.groups.sbgp.size() - 1U;
  if (!known_version(fb, 1)) {
    return 0;
  }
  const std::string type = fourcc_text(fb.fourcc("grouping_type"));
  if (version_of(fb) == 1) {
    fb.u32("grouping_type_parameter");
  }
  const uint32_t declared = fb.u32("entry_count");
  const uint32_t count = fit_entries(fb, declared, 8, bytes_left(ctx, br, fb));
  const bool in_traf = ctx.parent_is("traf");
  SampleGroupState::Sbgp seen{type, 0, 0, 0, true};
  walk_fixed(ctx, br, fb, count, 8, "entries", "entry", [&](const Rd& e, uint64_t /*i*/) {
    seen.total_samples += e.u32("sample_count");
    const uint32_t index = e.u32("group_description_index");
    if (index >= kLocalIndexBase + 1 && in_traf) {
      seen.max_local = std::max(seen.max_local, index - kLocalIndexBase);
      e.derived("traf-local description " + std::to_string(index - kLocalIndexBase));
    } else {
      seen.max_index = std::max(seen.max_index, index);
      e.derived(index == 0 ? std::string("no group") : "description " + std::to_string(index));
    }
  });
  derived_sibling(fb, "entries.derived",
                  std::to_string(seen.total_samples) + " samples in " + std::to_string(count) + " runs");
  ctx.groups.sbgp[slot] = seen;
  if (declared == count) {
    check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count} * 8U));
  }
  return 0;
}

// ---- subs (14496-12 §8.7.7) -------------------------------------------------------------------------------------

uint64_t decode_subs(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefSubs);
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = version_of(fb) == 1;
  const uint32_t declared = fb.u32("entry_count");
  const uint32_t count = fit_entries(fb, declared, 6, bytes_left(ctx, br, fb));
  uint64_t subsamples = 0;
  fb.array("entries", count);
  for (uint32_t i = 0; i < count; ++i) {
    const bool mat = FieldBuilder::materialise(i, count);
    if (mat) {
      fb.array_element("entry", i);
    }
    const Rd e{fb, br, mat};
    e.u32("sample_delta");
    const uint32_t n = e.u16("subsample_count");
    subsamples += n;
    if (mat) {
      fb.array("subsamples", n);
    }
    for (uint32_t k = 0; k < n; ++k) {
      const bool mat_sub = mat && FieldBuilder::materialise(k, n);
      if (mat_sub) {
        fb.array_element("subsample", k);
      }
      const Rd s{fb, br, mat_sub};
      static_cast<void>(s.u("subsample_size", wide ? 32 : 16));
      s.u8("subsample_priority");
      s.u8("discardable");
      // SPEC-ASSUMPTION(#876): the 14496-15 bit layout of codec_specific_parameters is not in public text this
      // decoder may use, so the value is shown as is; `flags` says what a subsample is (0 = NAL unit / OBU).
      s.u32("codec_specific_parameters");
      if (mat_sub) {
        fb.end();
      }
    }
    if (mat) {
      fb.end();
      fb.end();
    }
  }
  fb.end();
  derived_sibling(fb, "entries.derived",
                  std::to_string(subsamples) + " subsamples in " + std::to_string(count) + " entries");
  const auto flags = static_cast<uint32_t>(fb.node().flags < 0 ? 0 : fb.node().flags);
  derived_sibling(
      fb, "flags.derived",
      flags == 0 ? "subsamples are NAL units (AVC, HEVC, VVC) or OBUs (AV1)" : "codec-specific subsample type");
  check_trailing(fb, br.bits_left() / 8U);
  return 0;
}

// ---- saiz / saio (14496-12 §8.7.8, §8.7.9) ----------------------------------------------------------------------

std::string aux_type_name(const std::string& type) {
  if (type == "cenc" || type == "cbcs" || type == "cens" || type == "cbc1") {
    return type + " (Common Encryption sample auxiliary information, 23001-7 §7.1)";
  }
  return type;
}

// flags & 1: aux_info_type and aux_info_type_parameter; absent, the type is the scheme of the track (CENC, 23001-7).
void read_aux_type(FieldBuilder& fb, uint32_t flags) {
  if ((flags & 1U) != 0) {
    const std::string type = fourcc_text(fb.fourcc("aux_info_type"));
    derived_sibling(fb, "aux_info_type.derived", aux_type_name(type));
    fb.u32("aux_info_type_parameter");
  } else {
    derived_sibling(fb, "aux_info_type.derived", "absent: the scheme of the track (cenc, 23001-7 §7.1)");
  }
}

uint32_t flags_of(FieldBuilder& fb) {
  return static_cast<uint32_t>(std::max(fb.node().flags, 0));
}

uint64_t decode_saiz(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefSaiz);
  if (!known_version(fb, 0)) {
    return 0;
  }
  read_aux_type(fb, flags_of(fb));
  const uint8_t default_size = fb.u8("default_sample_info_size");
  const uint32_t declared = fb.u32("sample_count");
  if (default_size != 0) {
    fb.derived(std::to_string(declared) + " samples of " + std::to_string(default_size) + " bytes (total " +
               std::to_string(uint64_t{declared} * default_size) + ")");
    check_trailing(fb, br.bits_left() / 8U);
    return 0;
  }
  // default 0: one size byte per sample follows.
  const uint32_t count = fit_entries(fb, declared, 1, bytes_left(ctx, br, fb));
  uint64_t total = 0;
  walk_fixed(ctx, br, fb, count, 1, "sample_info_sizes", "sample_info_size",
             [&](const Rd& e, uint64_t /*i*/) { total += e.u8("sample_info_size"); });
  derived_sibling(fb, "sample_info_sizes.derived",
                  std::to_string(count) + " samples, total " + std::to_string(total) + " bytes");
  if (declared == count) {
    check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count}));
  }
  return 0;
}

uint64_t decode_saio(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefSaio);
  if (!known_version(fb, 1)) {
    return 0;
  }
  const bool wide = version_of(fb) == 1;
  read_aux_type(fb, flags_of(fb));
  const uint32_t declared = fb.u32("entry_count");
  const unsigned width = wide ? 8U : 4U;
  const uint32_t count = fit_entries(fb, declared, width, bytes_left(ctx, br, fb));
  // In a traf the offsets are relative to the base data offset, which is the start of the moof unless the tfhd
  // says otherwise. SPEC-ASSUMPTION(#877): the moof start stands for the base (default-base-is-moof).
  const bool in_traf = ctx.parent_is("traf");
  const uint64_t base = in_traf ? ctx.moof_offset : 0;
  walk_fixed(ctx, br, fb, count, width, "offsets", "offset", [&](const Rd& e, uint64_t /*i*/) {
    const uint64_t off = wide ? e.u("offset", 64) : e.u32("offset");
    e.derived(in_traf ? "absolute " + std::to_string(base + off) + " (base: moof start)" : std::to_string(off));
  });
  if (declared == count) {
    check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count} * width));
  }
  return 0;
}

// ---- padb, stdp, stsh (14496-12 §8.7.6, §8.5.3, §8.6.3) ----------------------------------------------------------

uint64_t decode_padb(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefPadb);
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t samples = fb.u32("sample_count");
  const auto declared = static_cast<uint32_t>((uint64_t{samples} + 1U) / 2U);  // two samples per byte
  const uint32_t count = fit_entries(fb, declared, 1, bytes_left(ctx, br, fb));
  walk_fixed(ctx, br, fb, count, 1, "entries", "entry", [&](const Rd& e, uint64_t /*i*/) {
    e.reserved(1);
    e.u("pad1", 3);
    e.reserved(1);
    e.u("pad2", 3);
  });
  if (declared == count) {
    check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count}));
  }
  return 0;
}

uint64_t decode_stdp(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefStdp);
  if (!known_version(fb, 0)) {
    return 0;
  }
  // One u16 per sample; the sample count is that of stsz / stz2, so the payload length gives it here.
  const uint64_t pairs = bytes_left(ctx, br, fb) / 2U;
  const auto count = static_cast<uint32_t>(std::min<uint64_t>(pairs, std::numeric_limits<uint32_t>::max()));
  walk_fixed(ctx, br, fb, count, 2, "priorities", "priority", [&](const Rd& e, uint64_t /*i*/) { e.u16("priority"); });
  check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count} * 2U));
  return 0;
}

uint64_t decode_stsh(BoxContext& ctx, BitReader& br, FieldBuilder& fb) {
  const SpecRefScope scope(fb, kRefStsh);
  if (!known_version(fb, 0)) {
    return 0;
  }
  const uint32_t declared = fb.u32("entry_count");
  const uint32_t count = fit_entries(fb, declared, 8, bytes_left(ctx, br, fb));
  walk_fixed(ctx, br, fb, count, 8, "entries", "entry", [&](const Rd& e, uint64_t /*i*/) {
    e.u32("shadowed_sample_number");
    e.u32("sync_sample_number");
  });
  fb.diag(Severity::Info, "CNT-1030", "stsh is a rarely used shadow sync table");
  if (declared == count) {
    check_trailing(fb, bytes_left(ctx, br, fb) - std::min(bytes_left(ctx, br, fb), uint64_t{count} * 8U));
  }
  return 0;
}

// ---- the checks between boxes ---------------------------------------------------------------------------------

fb::BoxNodeT* find_child(std::vector<std::unique_ptr<fb::BoxNodeT>>& children, std::string_view fourcc,
                         size_t nth = 0) {
  for (auto& c : children) {
    if (c && c->fourcc == fourcc && nth-- == 0) {
      return c.get();
    }
  }
  return nullptr;
}

// Sum of the sample_count of every `trun` of the traf's sibling list; false when there is none.
bool trun_samples(std::vector<std::unique_ptr<fb::BoxNodeT>>& children, uint64_t& total) {
  bool any = false;
  for (auto& c : children) {
    if (c && c->fourcc == "trun") {
      for (const auto& f : c->fields) {
        if (f && f->name == "sample_count") {
          total += f->uvalue;
          any = true;
        }
      }
    }
  }
  return any;
}

}  // namespace

void finish_sample_groups(std::vector<std::unique_ptr<fb::BoxNodeT>>& children, const BoxContext& ctx) {
  const bool stbl = ctx.parent_is("stbl");
  if (!stbl && !ctx.parent_is("traf")) {
    return;
  }
  uint64_t expected = 0;
  bool have_expected = false;
  if (stbl) {
    have_expected = ctx.stbl.has_sample_count;
    expected = ctx.stbl.sample_count;
  } else {
    have_expected = trun_samples(children, expected);
  }
  size_t nth = 0;
  for (const SampleGroupState::Sbgp& g : ctx.groups.sbgp) {
    fb::BoxNodeT* node = find_child(children, "sbgp", nth++);
    if (node == nullptr) {
      continue;
    }
    if (!g.valid) {
      continue;
    }
    // 14496-12 §8.9.2: fewer samples than the track has are allowed (the rest belong to no group); more are not.
    if (have_expected && g.total_samples > expected) {
      report_box_diag(*node, "CNT-2022",
                      "sbgp '" + g.grouping_type + "' covers " + std::to_string(g.total_samples) +
                          " samples, more than the sample count of " + std::to_string(expected),
                      "entry_count");
    }
    const auto sgpd =
        std::ranges::find_if(ctx.groups.sgpd, [&](const auto& d) { return d.grouping_type == g.grouping_type; });
    if (sgpd == ctx.groups.sgpd.end()) {
      continue;  // the sgpd may be in the moov (traf) or missing: the expansion of the sample table says (CNT-2021)
    }
    const uint64_t high = stbl ? g.max_index : g.max_local;
    if (high > sgpd->entries) {
      report_box_diag(*node, "CNT-2021",
                      "sbgp '" + g.grouping_type + "' uses description " + std::to_string(high) + ", the sgpd has " +
                          std::to_string(sgpd->entries) + " entries",
                      "entry_count");
    }
  }
}

OVT_BOX_DECODER("sgpd", "*", &decode_sgpd)
OVT_BOX_DECODER("sbgp", "*", &decode_sbgp)
OVT_BOX_DECODER("subs", "*", &decode_subs)
OVT_BOX_DECODER("saiz", "*", &decode_saiz)
OVT_BOX_DECODER("saio", "*", &decode_saio)
OVT_BOX_DECODER("padb", "*", &decode_padb)
OVT_BOX_DECODER("stdp", "*", &decode_stdp)
OVT_BOX_DECODER("stsh", "*", &decode_stsh)

}  // namespace ovt::container::isobmff
