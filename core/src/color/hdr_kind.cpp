// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-1.240d (#1577): the shared §8.4.6 step 3 classifier and ovt_color_hdr_kind() (chapter 12 §12.3.12).
#include "color/hdr_kind.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

#include "api/last_error.hpp"
#include "ovt_container_generated.h"

namespace ovt::color {

constexpr const char* kModule = "color";  // the log module of the boundary guard

// ovt_HdrKind repeats ovt.fb.HdrKind (chapter 06, ovt_container.fbs) value for value, so containers cast between them.
static_assert(OVT_HDR_KIND_UNKNOWN == static_cast<int>(fb::HdrKind::Unknown));
static_assert(OVT_HDR_KIND_SDR == static_cast<int>(fb::HdrKind::SDR));
static_assert(OVT_HDR_KIND_HDR10 == static_cast<int>(fb::HdrKind::HDR10));
static_assert(OVT_HDR_KIND_HDR10_PLUS == static_cast<int>(fb::HdrKind::HDR10Plus));
static_assert(OVT_HDR_KIND_HLG == static_cast<int>(fb::HdrKind::HLG));
static_assert(OVT_HDR_KIND_DOLBY_VISION == static_cast<int>(fb::HdrKind::DolbyVision));
static_assert(OVT_HDR_KIND_PQ_NO_STATIC == static_cast<int>(fb::HdrKind::PQ_NoStatic));
static_assert(fb::HdrKind::MAX == fb::HdrKind::PQ_NoStatic, "a new HdrKind needs an ovt_HdrKind value");

namespace {
constexpr uint8_t kTransferPq = 16;
constexpr uint8_t kTransferHlg = 18;

constexpr bool sdr_transfer(uint8_t t) noexcept {
  return t == 1 || t == 6 || (t >= 13 && t <= 15);
}
constexpr bool sdr_primaries(uint8_t p) noexcept {
  return p == 1 || p == 5 || p == 6;
}
}  // namespace

ovt_HdrKind classify_hdr(const HdrSignals& s) noexcept {
  if (s.dolby_vision) {
    return OVT_HDR_KIND_DOLBY_VISION;
  }
  if (s.transfer == kTransferPq) {
    if (s.hdr10plus) {
      return OVT_HDR_KIND_HDR10_PLUS;
    }
    return s.mastering ? OVT_HDR_KIND_HDR10 : OVT_HDR_KIND_PQ_NO_STATIC;
  }
  if (s.transfer == kTransferHlg) {
    return OVT_HDR_KIND_HLG;
  }
  return sdr_transfer(s.transfer) || sdr_primaries(s.primaries) ? OVT_HDR_KIND_SDR : OVT_HDR_KIND_UNKNOWN;
}

HdrSignals hdr_signals_of(const ovt_ColorDescription& c) noexcept {
  const auto nonzero = [](auto v) { return v != 0; };
  const std::array<uint16_t, 8> xy{c.mdcv_primaries[0][0], c.mdcv_primaries[0][1], c.mdcv_primaries[1][0],
                                   c.mdcv_primaries[1][1], c.mdcv_primaries[2][0], c.mdcv_primaries[2][1],
                                   c.mdcv_white_point[0],  c.mdcv_white_point[1]};
  HdrSignals s;
  s.primaries = c.primaries;
  s.transfer = c.transfer;
  s.mastering = std::any_of(xy.begin(), xy.end(), nonzero) || c.mdcv_max_luminance != 0 || c.mdcv_min_luminance != 0;
  s.hdr10plus = c.has_hdr10plus != 0;
  s.dolby_vision = c.has_dolby_vision != 0;
  return s;
}

}  // namespace ovt::color

extern "C" {
OVT_API ovt_HdrKind ovt_color_hdr_kind(const ovt_ColorDescription* desc) noexcept {
  // §12.3.1 rule 8: the guard clears the last error; nothing below throws or allocates.
  return ovt::api::guarded_or(ovt::color::kModule, OVT_HDR_KIND_UNKNOWN, [&]() noexcept {
    return desc == nullptr ? OVT_HDR_KIND_UNKNOWN : ovt::color::classify_hdr(ovt::color::hdr_signals_of(*desc));
  });
}
}  // extern "C"
