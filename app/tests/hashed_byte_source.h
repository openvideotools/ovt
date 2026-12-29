// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A ByteSource for tests of files that are too big to hold (#1547): nothing is stored.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "models/hex_model.h"

namespace ovt::app::testing {

// A file of `size` bytes that is never held: each byte is a hash of its whole 64-bit offset, so an offset truncated to
// 32 bits (or to a 2^31 pixel position) reads a different byte.
class HashedByteSource final : public ovt::app::ByteSource {
 public:
  explicit HashedByteSource(std::uint64_t size) : size_(size) {}
  [[nodiscard]] std::uint64_t size() const override { return size_; }
  [[nodiscard]] std::size_t read(std::uint64_t offset, std::uint8_t* dst, std::size_t len) const override {
    if (offset >= size_) {
      return 0;
    }
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(len, size_ - offset));
    for (std::size_t i = 0; i < n; ++i) {
      dst[i] = byte_at(offset + i);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
    return n;
  }
  static std::uint8_t byte_at(std::uint64_t offset) {
    std::uint64_t x = offset * 0x9E3779B97F4A7C15ULL;
    x ^= x >> 29U;
    x *= 0xBF58476D1CE4E5B9ULL;
    return static_cast<std::uint8_t>(x >> 56U);
  }

 private:
  std::uint64_t size_;
};

}  // namespace ovt::app::testing
