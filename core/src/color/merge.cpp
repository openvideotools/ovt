// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The §7.6.3 colour merge and DEC-HDR-0001 (WI-2.172); see merge.hpp.

#include "color/merge.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace ovt::color {

namespace {

// "Says nothing" for one field of the colour triple (matrix 0 is Identity, a real code).
bool unspecified(uint8_t ovt_ColorDescription::* field, uint8_t code) noexcept {
  return field == &ovt_ColorDescription::matrix ? unspecified_matrix(code) : unspecified_primaries_or_transfer(code);
}

bool has_triple(const ovt_ColorDescription& c) noexcept {
  return !unspecified_primaries_or_transfer(c.primaries) || !unspecified_primaries_or_transfer(c.transfer) ||
         !unspecified_matrix(c.matrix);
}

bool has_mdcv(const ovt_ColorDescription& c) noexcept {
  return c.mdcv_max_luminance != 0 || c.mdcv_primaries[0][0] != 0 || c.mdcv_primaries[0][1] != 0 ||
         c.mdcv_white_point[0] != 0;
}

bool has_cll(const ovt_ColorDescription& c) noexcept {
  return c.max_cll != 0 || c.max_fall != 0;
}

void copy_mdcv(const ovt_ColorDescription& from, ovt_ColorDescription* to) noexcept {
  for (int i = 0; i < 3; ++i) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    to->mdcv_primaries[i][0] = from.mdcv_primaries[i][0];
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index): i < 3
    to->mdcv_primaries[i][1] = from.mdcv_primaries[i][1];
  }
  to->mdcv_white_point[0] = from.mdcv_white_point[0];
  to->mdcv_white_point[1] = from.mdcv_white_point[1];
  to->mdcv_max_luminance = from.mdcv_max_luminance;
  to->mdcv_min_luminance = from.mdcv_min_luminance;
}

// The first source, in precedence order, whose code is specified; 2 (unspecified) when none is.
uint8_t first_code(const std::array<const ovt_ColorDescription*, 3>& order, uint8_t ovt_ColorDescription::* field) {
  for (const ovt_ColorDescription* c : order) {
    if (c != nullptr && !unspecified(field, c->*field)) {
      return c->*field;
    }
  }
  return 2;
}

using Order = std::array<const ovt_ColorDescription*, 3>;

// primaries / transfer / matrix (first specified), full_range (the source of the triple), chroma_siting.
void merge_triple(const Order& order, ovt_ColorDescription* out) {
  out->primaries = first_code(order, &ovt_ColorDescription::primaries);
  out->transfer = first_code(order, &ovt_ColorDescription::transfer);
  out->matrix = first_code(order, &ovt_ColorDescription::matrix);
  // full_range has no "unspecified": it belongs to the source that signalled the colour.
  const auto* triple =
      std::find_if(order.begin(), order.end(), [](const auto* c) { return c != nullptr && has_triple(*c); });
  if (triple != order.end()) {
    out->full_range = (*triple)->full_range;
  }
  const auto* siting =
      std::find_if(order.begin(), order.end(), [](const auto* c) { return c != nullptr && c->chroma_siting != 0; });
  if (siting != order.end()) {
    out->chroma_siting = (*siting)->chroma_siting;
  }
}

// mdcv_* and max_cll / max_fall, each group from one source; has_hdr10plus from any.
void merge_hdr(const Order& order, ovt_ColorDescription* out) {
  const auto* mdcv =
      std::find_if(order.begin(), order.end(), [](const auto* c) { return c != nullptr && has_mdcv(*c); });
  if (mdcv != order.end()) {
    copy_mdcv(**mdcv, out);
  }
  const auto* cll = std::find_if(order.begin(), order.end(), [](const auto* c) { return c != nullptr && has_cll(*c); });
  if (cll != order.end()) {
    out->max_cll = (*cll)->max_cll;
    out->max_fall = (*cll)->max_fall;
  }
  out->has_hdr10plus =
      std::any_of(order.begin(), order.end(), [](const auto* c) { return c != nullptr && c->has_hdr10plus != 0; }) ? 1
                                                                                                                   : 0;
}

// Dolby Vision: the first source (container, decoder, VUI) with a configuration record (profile != 0), else the first
// that found Dolby Vision at all (an RPU: profile 0).
void merge_dolby_vision(const Order& order, ovt_ColorDescription* out) {
  const auto* record = std::find_if(order.begin(), order.end(), [](const auto* c) {
    return c != nullptr && c->has_dolby_vision != 0 && c->dv_profile != 0;
  });
  if (record == order.end()) {
    record = std::find_if(order.begin(), order.end(),
                          [](const auto* c) { return c != nullptr && c->has_dolby_vision != 0; });
  }
  if (record != order.end()) {
    out->has_dolby_vision = 1;
    out->dv_profile = (*record)->dv_profile;
    out->dv_level = (*record)->dv_level;
  }
}

// DEC-HDR-0001: the container against the bitstream (the decoder's value, else the VUI's), field by field.
std::string conflict(const ovt_ColorDescription& decoded, const MergeSources& sources) {
  if (sources.container == nullptr) {
    return {};
  }
  const ovt_ColorDescription& box = *sources.container;
  ovt_ColorDescription bitstream = decoded;
  if (sources.vui != nullptr) {
    bitstream.primaries =
        unspecified_primaries_or_transfer(decoded.primaries) ? sources.vui->primaries : decoded.primaries;
    bitstream.transfer = unspecified_primaries_or_transfer(decoded.transfer) ? sources.vui->transfer : decoded.transfer;
    bitstream.matrix = unspecified_matrix(decoded.matrix) ? sources.vui->matrix : decoded.matrix;
  }
  const auto differs = [](uint8_t ovt_ColorDescription::* field, uint8_t a, uint8_t b) {
    return !unspecified(field, a) && !unspecified(field, b) && a != b;
  };
  if (!differs(&ovt_ColorDescription::primaries, box.primaries, bitstream.primaries) &&
      !differs(&ovt_ColorDescription::transfer, box.transfer, bitstream.transfer) &&
      !differs(&ovt_ColorDescription::matrix, box.matrix, bitstream.matrix)) {
    return {};
  }
  return fmt::format("colour signalling differs between container ({}) and bitstream ({})", triple_text(box),
                     triple_text(bitstream));
}

}  // namespace

std::string triple_text(const ovt_ColorDescription& c) {
  return fmt::format("primaries {}, transfer {}, matrix {}", c.primaries, c.transfer, c.matrix);
}

MergeResult merge_color(const ovt_ColorDescription& decoded, const MergeSources& sources) {
  MergeResult r;
  r.color = decoded;
  r.color.struct_size = sizeof(ovt_ColorDescription);
  const std::array<const ovt_ColorDescription*, 3> order{&decoded, sources.container, sources.vui};
  merge_triple(order, &r.color);
  merge_hdr(order, &r.color);
  merge_dolby_vision({sources.container, &decoded, sources.vui}, &r.color);
  r.conflict = conflict(decoded, sources);
  return r;
}

}  // namespace ovt::color
