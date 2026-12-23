// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521b acceptance test 1: `ovt analyze --frame 0 --format aom-inspect` with ovt-plugin-aom on AV1 corpus streams,
// in-process through ovt::cli::run(). Every `blockSize` entry equals libaom `inspect`'s: the oracle is the committed
// golden tests/golden/av1/<id>.aom-inspect.json.gz (WI-0.566, the `block-grid` normalisation of `inspect -A -a`; its
// `fields.bsize` is the same per-MI layer, row-major). The corpus files come from tools/fetch_corpora.py (`fast` set);
// a missing one skips the stream (OVT_REQUIRE_CORPORA=1 fails instead).

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"
#include "test_support/corpus.h"

namespace {

using nlohmann::json;

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

json golden(const std::string& id) {
  const std::filesystem::path file = std::filesystem::path(OVT_AV1_GOLDEN_DIR) / (id + ".aom-inspect.json.gz");
  REQUIRE(std::filesystem::exists(file));
  const std::string cmd = "gzip -dc \"" + file.string() + "\"";
  std::FILE* p = popen(cmd.c_str(), "r");  // NOLINT(cert-env33-c): gzip -dc of a committed golden
  REQUIRE(p != nullptr);
  std::string text;
  std::array<char, 65536> buf{};
  for (std::size_t n = 0; (n = std::fread(buf.data(), 1, buf.size(), p)) > 0;) {
    text.append(buf.data(), n);
  }
  REQUIRE(pclose(p) == 0);
  return json::parse(text);
}

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

Result analyze_frame0(const std::filesystem::path& file) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  const std::vector<std::string> argv = {
      "--plugin-dir", OVT_AOM_PLUGIN_DIR, "--no-cache", "analyze", file.string(), "--frame", "0", "--plugin", "aom",
      "-f",           "aom-inspect"};
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

}  // namespace

TEST_CASE("WI-2.521b AT1: --frame 0 --format aom-inspect blockSize equals libaom inspect",
          "[cli][analyze][fast][golden][third_party][needs-corpus]") {
  std::size_t streams = 0;
  for (const char* id : {"aom_av1_1_b8_01_size_16x16", "aom_av1_1_b8_01_size_66x66", "aom_av1_1_b10_00_quantizer_00"}) {
    INFO(id);
    const auto path = ovt::test::corpus_path(id);
    if (!path) {
      REQUIRE_FALSE(ovt::test::require_corpora());
      continue;
    }
    const Result r = analyze_frame0(*path);
    INFO(r.err);
    REQUIRE(r.code == 0);
    const json out = json::parse(r.out);
    REQUIRE(out.is_array());
    REQUIRE(out.size() == 2);  // one frame object, then the closing `null` of inspect's format
    CHECK(out[1].is_null());
    std::vector<int> ours;
    for (const json& row : out[0].at("blockSize")) {
      for (const json& v : row) {
        ours.push_back(v.get<int>());
      }
    }
    const json all = golden(id);
    const json& oracle = all.at("frames").at(0);
    CHECK(oracle.at("frame") == 0);
    CHECK(out[0].at("blockSize").size() == oracle.at("h4").get<std::size_t>());
    CHECK(ours == oracle.at("fields").at("bsize").get<std::vector<int>>());
    ++streams;
  }
  if (streams == 0) {
    SKIP("no AV1 corpus file of this test fetched (tools/fetch_corpora.py)");
  }
}
