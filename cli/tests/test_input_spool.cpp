// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.516: the free-space reserve of the stdin spooler (the copy itself is tested through the binary, test_stdin.py).

#include <catch2/catch_test_macros.hpp>

#include <cstdint>

#include "input_spool.h"

TEST_CASE("the spool keeps min(1 GiB, 5 % of the capacity) free", "[cli][stdin][fast]") {
  constexpr std::uintmax_t kGiB = 1ULL << 30U;
  CHECK(ovt::cli::spool_reserve_bytes(0) == 0);
  CHECK(ovt::cli::spool_reserve_bytes(100 * kGiB) == kGiB);
  CHECK(ovt::cli::spool_reserve_bytes(10 * kGiB) == kGiB / 2);
  CHECK(ovt::cli::spool_reserve_bytes(20 * kGiB) == kGiB);
  CHECK(ovt::cli::spool_reserve_bytes(kGiB) == kGiB / 20);
}
