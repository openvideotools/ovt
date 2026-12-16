// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The colour merge of chapter 07 §7.6.3 (last row of "Filling ovt_ColorDescription", WI-2.172): the host combines what
// the decoder reports for a picture (frame side data > codec context, already merged by the plugin) with the
// container's signalling (colr / mdcv / clli / dvcC / dvvC; av1C or Matroska Colour) and the syntax module's VUI or
// AV1 color_config. Precedence: frame side data > codec context > container > VUI. A container colour that differs
// from the bitstream's is the Warning DEC-HDR-0001. Internal to libovt-core.
#ifndef OVT_COLOR_MERGE_HPP
#define OVT_COLOR_MERGE_HPP

#include <cstdint>
#include <string>

#include "ovt/color.h"

namespace ovt::color {

/// The other sources of a merge; nullptr when the stream has none.
struct MergeSources {
  const ovt_ColorDescription* container = nullptr;  // the container's boxes / elements
  const ovt_ColorDescription* vui = nullptr;        // SPS VUI or AV1 color_config, from the syntax module
};

/// The result of merge_color(): the merged description and, when the container disagrees with the bitstream, the
/// DEC-HDR-0001 message (§7.9.4 template "colour signalling differs between container (%s) and bitstream (%s)").
struct MergeResult {
  ovt_ColorDescription color{};
  std::string conflict;  // empty when there is none
};

/// True for a ColourPrimaries or TransferCharacteristics code that says nothing: 0 (reserved) or 2 (unspecified).
[[nodiscard]] constexpr bool unspecified_primaries_or_transfer(uint8_t code) noexcept {
  return code == 0 || code == 2;
}

/// True for a MatrixCoefficients code that says nothing: only 2. Matrix 0 is Identity (GBR / RGB: HEVC RExt 4:4:4,
/// AV1 mc_identity, FFmpeg AVCOL_SPC_RGB), a real code point.
[[nodiscard]] constexpr bool unspecified_matrix(uint8_t code) noexcept {
  return code == 2;
}

/// Merges per field (§7.6.3):
///  - primaries, transfer, matrix: the decoded value unless unspecified, else the container's, else the VUI's;
///    full_range follows the source that gave the colour triple;
///  - chroma_siting: decoded, else container, else VUI; chroma_format and bit_depth: decoded (the pixels' own);
///  - mdcv_* and max_cll / max_fall: each group from the decoded frame when present, else container, else VUI;
///  - has_hdr10plus: any source; Dolby Vision: the container's configuration record (profile and level) wins over the
///    decoder's, whose RPU-only finding carries profile 0.
/// Conflict: a primaries, transfer or matrix code the container specifies that differs from the bitstream's (decoded,
/// else VUI) specified code.
[[nodiscard]] MergeResult merge_color(const ovt_ColorDescription& decoded, const MergeSources& sources);

/// "primaries 9, transfer 16, matrix 9": the triple as DEC-HDR-0001 prints it.
[[nodiscard]] std::string triple_text(const ovt_ColorDescription& c);

}  // namespace ovt::color

#endif  // OVT_COLOR_MERGE_HPP
