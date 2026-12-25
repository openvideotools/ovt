// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Unit tests of ovt::io::MemoryFile (the in-memory RandomAccessFile of the fuzz targets and the C API, WI-1.238).

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "io/memory_file.hpp"

TEST_CASE("memory_file_zero_length_read_with_null_destination", "[io][fast]") {
  // fuzz_isobmff_sample_table found memcpy(nullptr, ..., 0): an empty std::vector's data() is a null pointer.
  const std::array<uint8_t, 4> bytes{1, 2, 3, 4};
  const ovt::io::MemoryFile file{std::span<const uint8_t>(bytes)};
  std::vector<uint8_t> empty;
  CHECK(file.read(0, 0, empty.data()) == 0);
  CHECK(file.read(3, 0, empty.data()) == 0);
  CHECK(file.read(4, 8, empty.data()) == 0);   // at the end
  CHECK(file.read(99, 8, empty.data()) == 0);  // past it
}

TEST_CASE("memory_file_short_read_at_the_tail", "[io][fast]") {
  const std::array<uint8_t, 4> bytes{1, 2, 3, 4};
  const ovt::io::MemoryFile file{std::span<const uint8_t>(bytes)};
  std::array<uint8_t, 8> out{};
  REQUIRE(file.read(2, out.size(), out.data()) == 2);
  CHECK(out[0] == 3);
  CHECK(out[1] == 4);
}
