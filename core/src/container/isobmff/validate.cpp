// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "container/isobmff/validate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "container/diagnostics.h"
#include "container/isobmff/box_context.h"
#include "container/isobmff/box_registry.h"

namespace ovt::container::isobmff {
namespace {

using fb::BoxNodeT;

struct Required {
  std::string_view parent;
  std::string_view child;  // "stsz|stz2": any one of the alternatives satisfies the rule
};

// §8.5 CNT-1011 list. `mfhd` in `moof` and `tfhd` in `traf` are raised by the walk (fragment_boxes.cpp).
constexpr std::array kRequired = {
    Required{"moov", "mvhd"},      Required{"trak", "tkhd"}, Required{"trak", "mdia"}, Required{"mdia", "mdhd"},
    Required{"mdia", "hdlr"},      Required{"mdia", "minf"}, Required{"minf", "stbl"}, Required{"minf", "dinf"},
    Required{"stbl", "stsd"},      Required{"stbl", "stts"}, Required{"stbl", "stsc"}, Required{"stbl", "stsz|stz2"},
    Required{"stbl", "stco|co64"},
};

// §8.5 CNT-1012 list: boxes of which a parent holds at most one. `stco` and `co64` are separate here: both present is
// CNT-2008 from the sample-table decoder.
constexpr std::array<std::string_view, 12> kSingle = {"mvhd", "tkhd", "mdhd", "hdlr", "stsd", "stts",
                                                      "stsz", "stco", "co64", "tfhd", "tfdt", "mehd"};

constexpr std::array<std::string_view, 7> kWalkErrors = {"CNT-0102", "CNT-0103", "CNT-0106", "CNT-0107",
                                                         "CNT-0108", "CNT-0110", "CNT-0111"};

bool has_walk_error(const BoxNodeT& n) {
  return std::ranges::any_of(n.diagnostics, [](const auto& d) {
    return std::ranges::find(kWalkErrors, std::string_view(d->code)) != kWalkErrors.end();
  });
}

bool has_diag(const BoxNodeT& n, std::string_view code, std::string_view message) {
  return std::ranges::any_of(n.diagnostics, [&](const auto& d) { return d->code == code && d->message == message; });
}

bool has_child(const BoxNodeT& n, std::string_view alternatives) {
  while (!alternatives.empty()) {
    const size_t bar = alternatives.find('|');
    const std::string_view one = alternatives.substr(0, bar);
    if (std::ranges::any_of(n.children, [&](const auto& c) { return c && c->fourcc == one; })) {
      return true;
    }
    alternatives = bar == std::string_view::npos ? std::string_view{} : alternatives.substr(bar + 1);
  }
  return false;
}

// The registry's `allowed_parents` of every row of a fourcc (§8.2.10); a fourcc with a row that allows any parent
// (empty list) or no row at all is never reported.
const std::map<std::string, std::vector<std::string_view>, std::less<>>& parent_table() {
  static const auto table = [] {
    std::map<std::string, std::vector<std::string_view>, std::less<>> t;
    for (const RegistryEntry& e : generated_entries()) {
      t[e.fourcc].emplace_back(e.allowed_parents);
    }
    return t;
  }();
  return table;
}

bool list_has(std::string_view list, std::string_view item) {
  while (!list.empty()) {
    const size_t comma = list.find(',');
    if (list.substr(0, comma) == item) {
      return true;
    }
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
  }
  return false;
}

bool parent_allowed(std::string_view fourcc, std::string_view parent) {
  const auto it = parent_table().find(fourcc);
  if (it == parent_table().end()) {
    return true;
  }
  return std::ranges::any_of(it->second, [&](std::string_view list) { return list.empty() || list_has(list, parent); });
}

// CNT-1012 and CNT-1013 for the children of a box named `parent`; returns the findings added.
size_t check_children(BoxNodes& children, std::string_view parent) {
  size_t added = 0;
  std::map<std::string_view, unsigned> seen;
  for (auto& c : children) {
    if (!c) {
      continue;
    }
    if (c->fourcc != "uuid" && !parent_allowed(c->fourcc, parent)) {
      added += add_finding(*c, DiagCode::CNT_1013, c->fourcc + " is not allowed in " + std::string(parent)) ? 1U : 0U;
    }
    const bool single = std::ranges::find(kSingle, std::string_view(c->fourcc)) != kSingle.end() ||
                        (parent == "file" && c->fourcc == "ftyp");
    if (single && ++seen[c->fourcc] == 2) {
      added += add_finding(*c, DiagCode::CNT_1012, "duplicate " + c->fourcc + " in " + std::string(parent)) ? 1U : 0U;
    }
  }
  return added;
}

// CNT-1011 for the box `self` named `parent`; returns the findings added.
size_t check_required(BoxNodeT& self, std::string_view parent) {
  size_t added = 0;
  for (const Required& r : kRequired) {
    if (r.parent == parent && !has_child(self, r.child)) {
      const std::string message = "required box " + std::string(r.child) + " missing in " + std::string(parent);
      added += add_finding(self, DiagCode::CNT_1011, message) ? 1U : 0U;
    }
  }
  return added;
}

// Checks the children of `self` (named `parent`; "file" and a null `self` for the top level) and recurses. Returns the
// number of findings added at and below this level; `damaged` is set when the subtree has a walk error.
// NOLINTNEXTLINE(misc-no-recursion): bounded by kMaxBoxDepth, which the walk enforces.
size_t visit(BoxNodeT* self, BoxNodes& children, std::string_view parent, bool& damaged) {
  size_t added = check_children(children, parent);
  damaged = self != nullptr && has_walk_error(*self);
  for (auto& c : children) {
    if (!c) {
      continue;
    }
    bool child_damaged = false;
    added += visit(c.get(), c->children, c->fourcc, child_damaged);
    damaged = damaged || child_damaged || has_walk_error(*c);
  }
  if (self != nullptr && !damaged) {
    added += check_required(*self, parent);
  }
  return added;
}

// ---- per-track header rules (§8.5 CNT-1033, CNT-1034, CNT-1035; Standard level) ----------------------------

const BoxNodeT* child_of(const BoxNodeT* n, std::string_view type) {
  if (n == nullptr) {
    return nullptr;
  }
  const auto it = std::ranges::find_if(n->children, [&](const auto& c) { return c && c->fourcc == type; });
  return it == n->children.end() ? nullptr : it->get();
}

const BoxNodeT* path_of(const BoxNodeT* n, std::initializer_list<std::string_view> names) {
  for (const std::string_view name : names) {
    n = child_of(n, name);
  }
  return n;
}

const fb::FieldT* field_of(const BoxNodeT* n, std::string_view name) {
  if (n == nullptr) {
    return nullptr;
  }
  const auto it = std::ranges::find_if(n->fields, [&](const auto& f) { return f && f->name == name; });
  return it == n->fields.end() ? nullptr : it->get();
}

uint64_t uval(const BoxNodeT* n, std::string_view name) {
  const fb::FieldT* f = field_of(n, name);
  return f != nullptr ? f->uvalue : 0;
}

// The largest `sample_delta` of the materialised `stts` entries (a summarised array keeps its first and last ones).
uint64_t max_sample_delta(const BoxNodeT* stts) {
  uint64_t out = 0;
  if (const fb::FieldT* entries = field_of(stts, "entries")) {
    for (const auto& e : entries->children) {
      for (const auto& f : e->children) {
        if (f && f->name == "sample_delta") {
          out = std::max(out, f->uvalue);
        }
      }
    }
  }
  return out;
}

constexpr uint32_t kAnyFlags = 0xFFFFFFU;  // a registry flag mask that means "do not check"

std::string hex6(uint32_t v) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out(6, '0');
  for (size_t i = 0; i < out.size(); ++i) {
    out[out.size() - 1 - i] = kDigits[(v >> (4U * i)) & 0xFU];
  }
  return out;
}

bool all_ones(uint64_t v, const BoxNodeT& box) {
  return v == (box.version == 1 ? UINT64_MAX : UINT32_MAX);
}

// CNT-1033: tkhd.duration (movie timescale) against mdhd.duration (media timescale), allowed to differ by one sample
// duration. An `elst` maps the media onto the movie timeline (it may explain any difference); a fragmented track's
// moov durations do not cover its fragments; all ones means "unknown".
size_t check_durations(BoxNodeT& tkhd, const BoxNodeT& trak, uint64_t movie_timescale, bool fragmented) {
  const BoxNodeT* mdhd = path_of(&trak, {"mdia", "mdhd"});
  const uint64_t media_timescale = uval(mdhd, "timescale");
  if (mdhd == nullptr || fragmented || child_of(&trak, "edts") != nullptr || movie_timescale == 0 ||
      media_timescale == 0) {
    return 0;
  }
  const uint64_t tkhd_duration = uval(&tkhd, "duration");
  const uint64_t mdhd_duration = uval(mdhd, "duration");
  if (all_ones(tkhd_duration, tkhd) || all_ones(mdhd_duration, *mdhd)) {
    return 0;
  }
  const double movie_s = static_cast<double>(tkhd_duration) / static_cast<double>(movie_timescale);
  const double media_s = static_cast<double>(mdhd_duration) / static_cast<double>(media_timescale);
  const uint64_t delta = std::max<uint64_t>(1, max_sample_delta(path_of(&trak, {"mdia", "minf", "stbl", "stts"})));
  const double allowed = static_cast<double>(delta) / static_cast<double>(media_timescale);
  if (std::abs(movie_s - media_s) <= allowed) {
    return 0;
  }
  return add_finding(tkhd, DiagCode::CNT_1033,
                     "tkhd.duration " + std::to_string(tkhd_duration) + " (" + std::to_string(movie_s) +
                         " s) differs from mdhd.duration " + std::to_string(mdhd_duration) + " (" +
                         std::to_string(media_s) + " s) by more than one sample duration, and no elst explains it")
             ? 1
             : 0;
}

// CNT-1034: tkhd.width/height (16.16) against the first visual sample entry's size after `clap` (the clean aperture)
// and `pasp` (the pixel aspect ratio, applied to the width), to the nearest pixel.
size_t check_presentation_size(BoxNodeT& tkhd, const BoxNodeT& trak) {
  const BoxNodeT* stsd = path_of(&trak, {"mdia", "minf", "stbl", "stsd"});
  const BoxNodeT* entry = stsd != nullptr && !stsd->children.empty() ? stsd->children.front().get() : nullptr;
  const fb::FieldT* tw = field_of(&tkhd, "width");
  const fb::FieldT* th = field_of(&tkhd, "height");
  if (entry == nullptr || uval(entry, "width") == 0 || uval(entry, "height") == 0 || tw == nullptr || th == nullptr ||
      (tw->ivalue == 0 && th->ivalue == 0)) {
    return 0;
  }
  auto w = static_cast<double>(uval(entry, "width"));
  auto h = static_cast<double>(uval(entry, "height"));
  if (const BoxNodeT* clap = child_of(entry, "clap")) {
    const uint64_t wd = uval(clap, "cleanApertureWidthD");
    const uint64_t hd = uval(clap, "cleanApertureHeightD");
    if (wd != 0 && hd != 0) {
      w = static_cast<double>(uval(clap, "cleanApertureWidthN")) / static_cast<double>(wd);
      h = static_cast<double>(uval(clap, "cleanApertureHeightN")) / static_cast<double>(hd);
    }
  }
  if (const BoxNodeT* pasp = child_of(entry, "pasp")) {
    const uint64_t hs = uval(pasp, "hSpacing");
    const uint64_t vs = uval(pasp, "vSpacing");
    if (hs != 0 && vs != 0) {
      w = w * static_cast<double>(hs) / static_cast<double>(vs);
    }
  }
  const double tkhd_w = static_cast<double>(tw->ivalue) / 65536.0;
  const double tkhd_h = static_cast<double>(th->ivalue) / 65536.0;
  if (std::abs(tkhd_w - w) < 1.0 && std::abs(tkhd_h - h) < 1.0) {
    return 0;
  }
  return add_finding(tkhd, DiagCode::CNT_1034,
                     "tkhd.width/height " + std::to_string(std::lround(tkhd_w)) + "x" +
                         std::to_string(std::lround(tkhd_h)) + " differ from the sample entry's " +
                         std::to_string(std::lround(w)) + "x" + std::to_string(std::lround(h)) +
                         " after pasp/clap (anamorphic or scaled presentation)")
             ? 1
             : 0;
}

// CNT-1004 (§8.2.6 step 3; SPEC-ASSUMPTION(#1470)): a FullBox whose flags set a bit its registry row does not define.
// Only rows with a real mask are checked: a row that lists no flags has 0xFFFFFF, "do not check" (§8.2.10 step 4).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the walk's kMaxBoxDepth
size_t check_flags(BoxNodes& children, BoxContext& ctx) {
  size_t added = 0;
  for (auto& n : children) {
    if (!n || n->fourcc.size() != 4) {
      continue;
    }
    const RegistryEntry* row = nullptr;
    if (n->fourcc == "uuid" && n->uuid.size() == 16) {
      std::array<uint8_t, 16> usertype{};
      std::ranges::copy(n->uuid, usertype.begin());
      row = global_registry().lookup_uuid(usertype);
    } else if (n->fourcc != "uuid") {
      row = global_registry().lookup(n->fourcc, ctx);
    }
    if (row != nullptr && row->is_fullbox && n->flags >= 0 && row->known_flag_mask != kAnyFlags) {
      const uint32_t stray = static_cast<uint32_t>(n->flags) & ~row->known_flag_mask & kAnyFlags;
      if (stray != 0 &&
          add_finding(*n, DiagCode::CNT_1004,
                      n->fourcc + ".flags 0x" + hex6(static_cast<uint32_t>(n->flags)) + " set reserved bits 0x" +
                          hex6(stray) + " (defined: 0x" + hex6(row->known_flag_mask) + ")")) {
        ++added;
      }
    }
    if (!n->children.empty()) {
      FourCC type{};
      std::ranges::copy(n->fourcc, type.begin());
      ctx.ancestors.push_back(type);
      added += check_flags(n->children, ctx);
      ctx.ancestors.pop_back();
    }
  }
  return added;
}

size_t check_tracks(BoxNodes& top_level) {
  const auto moov = std::ranges::find_if(top_level, [](const auto& n) { return n && n->fourcc == "moov"; });
  if (moov == top_level.end()) {
    return 0;
  }
  const uint64_t movie_timescale = uval(child_of(moov->get(), "mvhd"), "timescale");
  const bool fragmented = child_of(moov->get(), "mvex") != nullptr;
  size_t added = 0;
  for (auto& trak : (*moov)->children) {
    if (!trak || trak->fourcc != "trak" || has_walk_error(*trak)) {
      continue;
    }
    const auto tkhd_it = std::ranges::find_if(trak->children, [](const auto& c) { return c && c->fourcc == "tkhd"; });
    if (tkhd_it == trak->children.end() || (*tkhd_it)->flags < 0) {
      continue;
    }
    BoxNodeT& tkhd = **tkhd_it;
    const fb::FieldT* handler = field_of(path_of(trak.get(), {"mdia", "hdlr"}), "handler_type");
    const std::string_view type = handler != nullptr ? std::string_view(handler->svalue) : std::string_view{};
    // CNT-1035: a video or audio track the movie does not use (14496-12 §8.3.2 track_in_movie, flag 0x2).
    if ((type == "vide" || type == "soun") && (static_cast<uint32_t>(tkhd.flags) & 0x2U) == 0 &&
        add_finding(tkhd, DiagCode::CNT_1035,
                    "tkhd.flags 0x" + hex6(static_cast<uint32_t>(tkhd.flags)) + " lack track_in_movie (0x2) for a '" +
                        std::string(type) + "' track")) {
      ++added;
    }
    added += check_durations(tkhd, *trak, movie_timescale, fragmented);
    if (type == "vide") {
      added += check_presentation_size(tkhd, *trak);
    }
  }
  return added;
}

}  // namespace

bool add_finding(fb::BoxNodeT& n, DiagCode code, std::string message) {
  const DiagInfo& info = diag(code);
  if (has_diag(n, info.code, message)) {
    return false;
  }
  auto d = std::make_unique<fb::DiagnosticT>();
  d->severity = static_cast<fb::Severity>(info.severity);
  d->code = std::string(info.code);
  d->message = std::move(message);
  d->span = std::make_unique<fb::BitSpan>(0U, static_cast<uint32_t>(n.header_length) * 8U);
  d->spec_ref = std::string(info.spec_ref);
  n.diagnostics.push_back(std::move(d));
  return true;
}

size_t validate(BoxNodes& top_level, ValidationLevel level) {
  bool damaged = false;
  size_t added = visit(nullptr, top_level, "file", damaged);
  if (level != ValidationLevel::Quick) {  // the sample rules are check_sample_layout()
    added += check_tracks(top_level);
    BoxContext ctx;
    added += check_flags(top_level, ctx);
  }
  return added;
}

}  // namespace ovt::container::isobmff
