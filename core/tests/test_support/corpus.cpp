// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "test_support/corpus.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <system_error>
#include <vector>

#include "sha256.hpp"
#include "test_support/env.h"

#ifndef OVT_TEST_DEFAULT_CORPORA_DIR
#define OVT_TEST_DEFAULT_CORPORA_DIR "build/corpora"
#endif

namespace ovt::test {

std::filesystem::path corpora_dir() {
  if (auto env = env_value("OVT_CORPORA_DIR"); env && !env->empty()) {
    return std::filesystem::path(*env);
  }
  return std::filesystem::path(OVT_TEST_DEFAULT_CORPORA_DIR);
}

std::optional<std::filesystem::path> corpus_path(std::string_view id) {
  if (id.empty() || id.find('/') != std::string_view::npos || id.find('\\') != std::string_view::npos || id == "." ||
      id == "..") {
    return std::nullopt;
  }
  const std::filesystem::path dir = corpora_dir() / std::filesystem::path(std::string(id));
  std::error_code ec;
  if (!std::filesystem::is_regular_file(dir / ".ok", ec)) {
    return std::nullopt;
  }
  // The fetcher writes the .ok record as JSON with the "primary" file name, because an entry can hold more than
  // one file (an MD5 member, a post-processing result). A bare marker (empty or not JSON) falls back to the
  // single-file rule.
  std::ifstream ok(dir / ".ok");
  const auto record = nlohmann::json::parse(ok, nullptr, false);
  if (record.is_object() && record.contains("primary") && record["primary"].is_string()) {
    const std::filesystem::path primary(record["primary"].get<std::string>());
    if (primary.empty() || primary.has_parent_path() || primary.filename() != primary || primary == ".ok") {
      return std::nullopt;
    }
    if (!std::filesystem::is_regular_file(dir / primary, ec)) {
      return std::nullopt;
    }
    return dir / primary;
  }
  std::optional<std::filesystem::path> found;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec) || entry.path().filename() == ".ok") {
      continue;
    }
    if (found) {
      return std::nullopt;  // ambiguous: without a "primary" record the layout holds exactly one file
    }
    found = entry.path();
  }
  return found;
}

std::string corpus_input_report(std::string_view id) {
  std::string out = "corpus input " + std::string(id) + ": ";
  const auto path = corpus_path(id);
  if (!path) {
    return out + "entry absent or unverified (no .ok record naming an existing primary file)";
  }
  std::error_code ec;
  const auto size = std::filesystem::file_size(*path, ec);
  const auto mtime = std::filesystem::last_write_time(*path, ec);
  const auto mtime_s = std::chrono::duration_cast<std::chrono::seconds>(mtime.time_since_epoch()).count();
  std::ifstream in(*path, std::ios::binary);
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const std::string actual = ovt::golden::sha256_hex(bytes);
  out += path->string() + ", " + std::to_string(size) + " bytes, mtime " + std::to_string(mtime_s) +
         " s (file clock), sha256 " + actual;
  // fetch_corpora.py records the manifest hash of the downloaded file as "sha256" and every file of the entry under
  // "files" by name (a post-processed primary has its own hash there); the entry by name wins.
  std::ifstream ok(path->parent_path() / ".ok");
  const auto record = nlohmann::json::parse(ok, nullptr, false);
  std::string expected;
  if (record.is_object()) {
    const auto name = path->filename().string();
    if (record.contains("files") && record["files"].is_object() && record["files"].contains(name) &&
        record["files"][name].is_string()) {
      expected = record["files"][name].get<std::string>();
    } else if (record.contains("sha256") && record["sha256"].is_string()) {
      expected = record["sha256"].get<std::string>();
    }
  }
  if (expected.empty()) {
    return out + "; the .ok record carries no hash for it";
  }
  return out + (actual == expected ? "; equals the .ok record" : "; DIFFERS from the .ok record " + expected);
}

bool require_corpora() {
  return env_flag("OVT_REQUIRE_CORPORA");
}

std::filesystem::path corpus_or_skip(std::string_view id) {
  if (auto path = corpus_path(id)) {
    return *path;
  }
  const std::string message = "corpus file missing: " + std::string(id);
  if (require_corpora()) {
    FAIL(message);
  }
  SKIP(message);
  return {};  // not reached: SKIP and FAIL throw
}

}  // namespace ovt::test
