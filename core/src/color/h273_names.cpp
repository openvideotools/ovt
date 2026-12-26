// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_color_primaries_name / ovt_color_transfer_name / ovt_color_matrix_name (chapter 12 §12.3.12; WI-1.514, #1362):
// the short labels of the H.273 (07/2024) Tables 2, 3 and 4 code points, "unspecified" for 2 and "reserved" for a
// code without a name. The long labels of the standards live in core/src/syntax/common/h273_names.cpp and stay in
// the syntax trees. Trivial bodies (chapter 12 §12.3.1 rule 8, tools/check_c_api.py --sources): a linear scan of a
// constexpr table, no call, no status, no allocation, no exception.

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

#include "ovt/color.h"

namespace {

constexpr const char* kReserved = "reserved";

// SPEC-ASSUMPTION(#1362): §12.3.12 words the names as "the H.273 short names as ovt info prints them"; `ovt info`
// prints the codes only, so the strings are the WI-1.514 acceptance test 3 set ("BT.709", "BT.2020", "PQ", "HLG",
// "BT.2020-NCL", "Chroma-derived NCL", "unspecified", "reserved") extended to the other code points in the same style.
constexpr std::array<std::pair<uint8_t, const char*>, 12> kPrimaries{{
    {1, "BT.709"},
    {2, "unspecified"},
    {4, "BT.470M"},
    {5, "BT.470BG"},
    {6, "SMPTE 170M"},
    {7, "SMPTE 240M"},
    {8, "Film"},
    {9, "BT.2020"},
    {10, "SMPTE 428"},
    {11, "P3-DCI"},
    {12, "P3-D65"},
    {22, "EBU 3213-E"},
}};

constexpr std::array<std::pair<uint8_t, const char*>, 17> kTransfer{{
    {1, "BT.709"},
    {2, "unspecified"},
    {4, "BT.470M"},
    {5, "BT.470BG"},
    {6, "SMPTE 170M"},
    {7, "SMPTE 240M"},
    {8, "Linear"},
    {9, "Log 100:1"},
    {10, "Log 316:1"},
    {11, "IEC 61966-2-4"},
    {12, "BT.1361"},
    {13, "sRGB"},
    {14, "BT.2020 10-bit"},
    {15, "BT.2020 12-bit"},
    {16, "PQ"},
    {17, "SMPTE 428"},
    {18, "HLG"},
}};

constexpr std::array<std::pair<uint8_t, const char*>, 17> kMatrix{{
    {0, "Identity"},
    {1, "BT.709"},
    {2, "unspecified"},
    {4, "FCC"},
    {5, "BT.470BG"},
    {6, "SMPTE 170M"},
    {7, "SMPTE 240M"},
    {8, "YCgCo"},
    {9, "BT.2020-NCL"},
    {10, "BT.2020-CL"},
    {11, "SMPTE 2085"},
    {12, "Chroma-derived NCL"},
    {13, "Chroma-derived CL"},
    {14, "ICtCp"},
    {15, "IPT-C2"},
    {16, "YCgCo-Re"},
    {17, "YCgCo-Ro"},
}};

}  // namespace

OVT_API const char* ovt_color_primaries_name(uint8_t code) noexcept {
  for (const auto& [c, name] : kPrimaries) {
    if (c == code) {
      return name;
    }
  }
  return kReserved;
}

OVT_API const char* ovt_color_transfer_name(uint8_t code) noexcept {
  for (const auto& [c, name] : kTransfer) {
    if (c == code) {
      return name;
    }
  }
  return kReserved;
}

OVT_API const char* ovt_color_matrix_name(uint8_t code) noexcept {
  for (const auto& [c, name] : kMatrix) {
    if (c == code) {
      return name;
    }
  }
  return kReserved;
}
