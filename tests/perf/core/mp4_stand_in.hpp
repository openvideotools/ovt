// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Byte builders shared by the container benchmarks that fall back to a generated stand-in when the corpus file is
// not fetched (WI-1.239): big-endian writers, boxes and the corpus lookup with the cache layout of
// tools/fetch_corpora.py (<dir>/<id>/.ok names the primary file). Header only.

#ifndef OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP
#define OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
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

// ---- corpus lookup (the layout of tools/fetch_corpora.py and generate.py, as core/tests/test_support/corpus.cpp) ----

inline bool require_corpora() {
  const char* v = std::getenv("OVT_REQUIRE_CORPORA");  // NOLINT(concurrency-mt-unsafe): read before any thread
  return v != nullptr && std::string_view(v) == "1";
}

// The verified primary file of corpus entry `id`: <corpora dir>/<id>/.ok names it ("primary"); a bare marker falls back
// to the single regular file of the entry. $OVT_CORPORA_DIR, default build/corpora. nullopt when not fetched.
inline std::optional<std::string> corpus_path(std::string_view id) {
  namespace fs = std::filesystem;
  if (id.empty() || id.find('/') != std::string_view::npos || id.find('\\') != std::string_view::npos) {
    return std::nullopt;
  }
  const char* env = std::getenv("OVT_CORPORA_DIR");  // NOLINT(concurrency-mt-unsafe): read before any thread
  const fs::path dir = fs::path(env != nullptr && *env != '\0' ? env : "build/corpora") / std::string(id);
  std::error_code ec;
  if (!fs::is_regular_file(dir / ".ok", ec)) {
    return std::nullopt;
  }
  std::ifstream ok(dir / ".ok");
  const std::string text((std::istreambuf_iterator<char>(ok)), std::istreambuf_iterator<char>());
  const size_t key = text.find("\"primary\"");
  if (key != std::string::npos) {  // {"primary": "<file>", ...} written by the fetcher / generator
    const size_t open = text.find('"', text.find(':', key) + 1);
    const size_t close = open == std::string::npos ? open : text.find('"', open + 1);
    if (close == std::string::npos) {
      return std::nullopt;
    }
    const fs::path primary(text.substr(open + 1, close - open - 1));
    if (primary.empty() || primary.has_parent_path() || primary == ".ok" || !fs::is_regular_file(dir / primary, ec)) {
      return std::nullopt;
    }
    return (dir / primary).string();
  }
  std::optional<std::string> found;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec) || entry.path().filename() == ".ok") {
      continue;
    }
    if (found) {
      return std::nullopt;
    }
    found = entry.path().string();
  }
  return found;
}

// The input of one benchmark: the corpus file when fetched, else (unless OVT_REQUIRE_CORPORA=1) a generated stand-in
// that is removed at exit. `error` is set when there is no input.
struct Input {
  std::string path;
  bool corpus = false;
  bool owned = false;  // a stand-in this process created
  std::string error;

  Input() = default;
  Input(const Input&) = delete;
  Input& operator=(const Input&) = delete;
  Input(Input&& other) noexcept
      : path(std::move(other.path)), corpus(other.corpus), owned(other.owned), error(std::move(other.error)) {
    other.owned = false;
  }
  Input& operator=(Input&&) = delete;
  ~Input() {
    if (owned) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  }
};

// `make_stand_in` returns the path of a new stand-in file, or an empty string when it cannot create one.
inline Input make_input(std::string_view corpus_id, std::string (*make_stand_in)()) {
  Input in;
  if (auto p = corpus_path(corpus_id)) {
    in.path = *p;
    in.corpus = true;
    return in;
  }
  if (require_corpora()) {
    in.error = "corpus entry " + std::string(corpus_id) + " not fetched and OVT_REQUIRE_CORPORA=1";
    return in;
  }
  in.path = make_stand_in();
  in.owned = !in.path.empty();
  if (in.path.empty()) {
    in.error = "cannot create the stand-in file";
  }
  return in;
}

}  // namespace ovt::perf::mp4

#endif  // OVT_TESTS_PERF_CORE_MP4_STAND_IN_HPP
