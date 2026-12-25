// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See framemd5.h.

#include "output/framemd5.h"

#include <fmt/format.h>

#include <array>

namespace ovt::cli {

namespace {

std::string hex(const std::array<std::uint8_t, 16>& digest) {
  std::string s;
  s.reserve(32);
  for (const std::uint8_t b : digest) {
    s += fmt::format("{:02x}", b);
  }
  return s;
}

}  // namespace

std::string FrameMd5::frame(std::span<const std::uint8_t> bytes) {
  ovt::decode::Md5 md5;
  md5.update(bytes);
  sequence_.update(bytes);
  return hex(md5.finish());
}

std::string FrameMd5::sequence() {
  return hex(sequence_.finish());
}

std::string md5_line(std::int32_t display_index, std::int32_t decode_index, const std::string& md5) {
  return fmt::format("{},{},{}\n", display_index, decode_index, md5);
}

std::string md5_sequence_line(const std::string& md5) {
  return fmt::format("sequence,{}\n", md5);
}

}  // namespace ovt::cli
