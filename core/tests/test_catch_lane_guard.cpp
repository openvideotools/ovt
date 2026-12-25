// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Input of check_catch_lane_guard.cmake, never registered with ctest itself: one test case without a speed tag,
// which cmake/OvtCatchAddTests.cmake must answer with a failing lane_label_missing test, and cases it must accept.
#include <catch2/catch_test_macros.hpp>

TEST_CASE("lane guard: a case without a speed tag", "[lane_guard]") {
  SUCCEED();
}

TEST_CASE("lane guard: a [fast] case", "[lane_guard][fast]") {
  SUCCEED();
}

TEST_CASE("lane guard: a [slow] corpus case", "[lane_guard][slow][needs-corpus]") {
  SUCCEED();
}

TEST_CASE("lane guard: a [golden] case", "[lane_guard][golden]") {
  SUCCEED();
}
