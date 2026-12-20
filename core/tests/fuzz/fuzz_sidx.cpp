// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Fuzz target of the sidx reader that feeds DASH SegmentBase resolution (chapter 08 §8.6.7, WI-4.210b): the whole
// input is the bytes at a sidx index range. Aborts when an exception escapes or a reference list is implausibly long
// for the input.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>

#include "container/virtual_file/manifest_open.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  try {
    const auto idx = ovt::container::vfile::parse_sidx(std::span<const uint8_t>(data, size));
    // Every reference takes 12 bytes of the box, so the list cannot outgrow the input.
    if (idx && idx->references.size() * 12 > size) {
      std::abort();
    }
  } catch (...) {
    std::abort();
  }
  return 0;
}
