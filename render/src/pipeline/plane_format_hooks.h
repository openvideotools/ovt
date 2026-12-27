// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The exported, libplacebo-free part of plane_format.h (WI-A.411, #1736), for the render tests and the Android shell's
// debug-only test hooks (android/app/src/main/cpp/hdr_surface.cpp), which have no libplacebo headers. Internal to
// libovt-render: not a public header.

#ifndef OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_HOOKS_H
#define OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_HOOKS_H

#include <cstdint>

#include "ovt/render/render_api.h"

namespace ovt::render::detail {

// IEEE 754 binary16 (round to nearest, ties to even) of code / 65535.
OVT_RENDER_API std::uint16_t unorm16_to_half(std::uint16_t code);

// Test-only switch (WI-A.411 tests, the device upload-time record): while true, 2-byte planes take the R16F path even
// where R16 exists. Off by default. OVT_RENDER_FORCE_NO_R16=1 in the environment does the same for the whole process.
OVT_RENDER_API void force_half_planes_for_test(bool force);

// The switch for one test scope: the flag is process-wide, so it is reset when the scope ends, also when a failed
// REQUIRE unwinds it (Reviewer D, WI-A.411). Every test that sets the flag uses this.
class ScopedHalfPlanesForTest {
 public:
  explicit ScopedHalfPlanesForTest(bool force) { set(force); }
  ~ScopedHalfPlanesForTest() { force_half_planes_for_test(false); }
  ScopedHalfPlanesForTest(const ScopedHalfPlanesForTest&) = delete;
  ScopedHalfPlanesForTest& operator=(const ScopedHalfPlanesForTest&) = delete;
  ScopedHalfPlanesForTest(ScopedHalfPlanesForTest&&) = delete;
  ScopedHalfPlanesForTest& operator=(ScopedHalfPlanesForTest&&) = delete;
  static void set(bool force) { force_half_planes_for_test(force); }
};

}  // namespace ovt::render::detail

#endif  // OVT_RENDER_SRC_PIPELINE_PLANE_FORMAT_HOOKS_H
