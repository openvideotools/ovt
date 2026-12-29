// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The HDR class of chapter 08 §8.4.6 step 3, in one place (WI-1.240d, #1577): the ISOBMFF HdrMetadata summary, the
// Matroska track model and ovt_color_hdr_kind() (raw streams, Studio's bitstream table) all classify through it, so
// that the same signalling gets the same class whatever carries it. Internal to libovt-core.
#ifndef OVT_COLOR_HDR_KIND_HPP
#define OVT_COLOR_HDR_KIND_HPP

#include <cstdint>

#include "ovt/color.h"

namespace ovt::color {

/// What step 3 looks at. A container fills it from its boxes / elements and the bitstream probe; ovt_color_hdr_kind()
/// from an ovt_ColorDescription.
struct HdrSignals {
  uint8_t primaries = 2;      // H.273 ColourPrimaries (2 = unspecified)
  uint8_t transfer = 2;       // H.273 TransferCharacteristics (2 = unspecified)
  bool mastering = false;     // ST 2086 mastering display metadata (mdcv box, MDCV SEI, Matroska MasteringMetadata)
  bool hdr10plus = false;     // ST 2094-40 dynamic metadata
  bool dolby_vision = false;  // a Dolby Vision configuration or RPU
};

/// §8.4.6 step 3: Dolby Vision first; then PQ (16) gives HDR10+ with dynamic metadata, HDR10 with mastering display
/// metadata, PQ_NoStatic otherwise; HLG (18); SDR for an SDR transfer (1, 6, 13, 14, 15) or BT.709 / BT.601
/// primaries (1, 5, 6); Unknown otherwise. MaxCLL / MaxFALL alone do not make HDR10.
[[nodiscard]] ovt_HdrKind classify_hdr(const HdrSignals& s) noexcept;

/// The signals of a colour description: a non-zero ST 2086 field counts as mastering display metadata.
[[nodiscard]] HdrSignals hdr_signals_of(const ovt_ColorDescription& c) noexcept;

}  // namespace ovt::color

#endif  // OVT_COLOR_HDR_KIND_HPP
