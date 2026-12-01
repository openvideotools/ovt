// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The unit-source policy of the analysis path (chapter 08 §8.1.1 rule 4): which reader turns a container's samples
// into coded units for an ovt_Stream. Formats with an own reader in this phase read their sample bytes through
// RandomAccessFile (Role A); the others go through libavformat packets (Role B, §8.7). The stream reports the choice
// as CNT-0001 (Info) in StreamIndex.diagnostics. Internal header (not installed).

#ifndef OVT_CONTAINER_UNIT_SOURCE_H
#define OVT_CONTAINER_UNIT_SOURCE_H

#include <cstdint>
#include <string_view>

#include "container/format.hpp"

namespace ovt::container {

enum class UnitSourcePolicy : uint8_t {
  OwnReader,    // Role A: isobmff (SampleTable), ivf, annexb, obu
  Libavformat,  // Role B: Matroska, MPEG-TS, MXF until their own readers feed the analysis path (WI-4.215)
  None,         // no coded units: Y4M and raw YUV, manifests, unknown
};

// SPEC-ASSUMPTION(#953): WI-1.131 delivers this function at WI-1.233's path; WI-1.233 reuses it.
[[nodiscard]] UnitSourcePolicy unit_source_policy(Format format) noexcept;

// "own reader" / "libavformat" / "none": the words CNT-0001 uses.
[[nodiscard]] std::string_view policy_name(UnitSourcePolicy policy) noexcept;

}  // namespace ovt::container

#endif  // OVT_CONTAINER_UNIT_SOURCE_H
