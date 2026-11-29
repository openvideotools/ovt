// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Byte builders shared by the container benchmarks that fall back to a generated stand-in when the corpus file is
// not in $OVT_CORPORA_DIR (WI-1.239): big-endian writers, boxes and the corpus lookup. Header only.

#ifndef OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP
#define OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ovt::perf::mp4 {

using Bytes = std::vector<uint8_t>;

inline void put32(Bytes& b, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) {
    b.push_back(static_cast<uint8_t>(v >> static_cast<unsigned>(s)));
  }
}
inline void put(Bytes& b, std::string_view s) {
  b.insert(b.end(), s.begin(), s.end());
}
inline void append(Bytes& b, const Bytes& more) {
  b.insert(b.end(), more.begin(), more.end());
}
inline Bytes box(std::string_view type, const Bytes& payload) {
  Bytes b;
  put32(b, static_cast<uint32_t>(8 + payload.size()));
  put(b, type);
  append(b, payload);
  return b;
}
inline Bytes cat(const std::vector<Bytes>& parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    append(b, p);
  }
  return b;
}
// A FullBox (version 0, the given flags) over big-endian 32-bit `words`.
inline Bytes table(std::string_view type, const std::vector<uint32_t>& words, uint32_t flags = 0) {
  Bytes p;
  put32(p, flags);
  for (const uint32_t w : words) {
    put32(p, w);
  }
  return box(type, p);
}

// $OVT_CORPORA_DIR/<name> when that file exists, else an empty string.
inline std::string corpus_file(const char* name) {
  const char* dir = std::getenv("OVT_CORPORA_DIR");  // NOLINT(concurrency-mt-unsafe): read once, before any thread
  if (dir == nullptr) {
    return {};
  }
  const std::filesystem::path p = std::filesystem::path(dir) / name;
  return std::filesystem::exists(p) ? p.string() : std::string{};
}

}  // namespace ovt::perf::mp4

#endif  // OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP
