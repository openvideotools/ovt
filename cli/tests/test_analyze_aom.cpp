// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521b acceptance test 1: `ovt analyze --frame 0 --format aom-inspect` with ovt-plugin-aom on AV1 corpus streams,
// in-process through ovt::cli::run(). Every per-MI layer equals libaom `inspect`'s (#1406 ruling: blockSize and all
// the others the oracle has): the oracle is the committed golden tests/golden/av1/<id>.aom-inspect.json.gz (WI-0.566,
// the `block-grid` normalisation of `inspect -A -a`), whose `fields` are those layers flattened row-major under the
// names and scales of tests/oracles/normalize/aom_inspect_names.json, applied here to our output the same way. The
// corpus files come from tools/fetch_corpora.py (`fast` set); a missing one skips the stream (OVT_REQUIRE_CORPORA=1
// fails instead).

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"
#include "test_env.hpp"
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

json names_map() {
  std::ifstream in(OVT_AOM_INSPECT_NAMES);
  REQUIRE(in.good());
  return json::parse(in);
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

Result run_ovt(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = ovt::cli::testing::isolated_getenv;
  std::vector<std::string> argv = {"--plugin-dir", OVT_AOM_PLUGIN_DIR, "--no-cache"};
  argv.insert(argv.end(), args.begin(), args.end());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result analyze_frame0(const std::filesystem::path& file) {
  return run_ovt({"analyze", file.string(), "--frame", "0", "--plugin", "aom", "-f", "aom-inspect"});
}

// One per-MI layer of our output flattened row-major, one field per element of a cell, times `scale`: the block-grid
// normalisation of tests/oracles/normalize/aom_inspect.py.
std::vector<std::vector<int>> flatten(const json& grid, std::size_t width, std::size_t n, int scale) {
  std::vector<std::vector<int>> fields(n);
  for (const json& row : grid) {
    REQUIRE(row.size() == width);
    for (const json& cell : row) {
      const json values = cell.is_array() ? cell : json::array({cell});
      REQUIRE(values.size() == n);
      for (std::size_t k = 0; k < n; ++k) {
        fields[k].push_back(values[k].get<int>() * scale);
      }
    }
  }
  return fields;
}

}  // namespace

TEST_CASE("WI-2.521b AT1: --frame 0 --format aom-inspect layers equal libaom inspect",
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
    const json oracle = golden(id).at("frames").at(0);
    CHECK(oracle.at("frame") == 0);
    const json names = names_map();
    for (const auto& [layer, outs] : names.at("layers").items()) {
      INFO(layer);
      const json& grid = out[0].at(layer);
      REQUIRE(grid.size() == oracle.at("h4").get<std::size_t>());
      const auto fields =
          flatten(grid, oracle.at("w4").get<std::size_t>(), outs.size(), names.at("scale").value(layer, 1));
      for (std::size_t k = 0; k < outs.size(); ++k) {
        const auto field = outs[k].get<std::string>();
        INFO(field);
        CHECK(fields[k] == oracle.at("fields").at(field).get<std::vector<int>>());
      }
    }
    ++streams;
  }
  if (streams == 0) {
    SKIP("no AV1 corpus file of this test fetched (tools/fetch_corpora.py)");
  }
}

// WI-2.521c AT1, second half: `dump --order decode` writes one picture per decode index (hidden frames included),
// which the playback path cannot (`ovt_decoder_next()` returns shown pictures only). A stream with an alt-ref has fewer
// shown than decoded frames. The stock aom plugin delivers Reconstruction planes for shown frames only (spec ch.07,
// no snapshot patch), so the range stops before the first hidden frame; §12.2.6 and WI-2.159b (#1946) cover the rest.
TEST_CASE("WI-2.521c AT1: dump --order decode --stage recon --plugin aom writes one picture per decode index",
          "[cli][analyze][dump][fast][third_party]") {
  // The in-tree stream of core/tests/data/av1: 60 decoded frames, 48 shown, 12 hidden.
  const std::string file =
      (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/av1/hidden_altref_64x48.ivf").string();
  REQUIRE(std::filesystem::exists(file));
  const Result decoded = run_ovt({"analyze", file, "--all", "--order", "decode", "--plugin", "aom", "-f", "json"});
  INFO(decoded.err);
  REQUIRE(decoded.code == 0);
  const std::size_t n = json::parse(decoded.out).at("result").size();
  const Result shown = run_ovt({"analyze", file, "--all", "--plugin", "aom", "-f", "json"});
  REQUIRE(shown.code == 0);
  const std::size_t m = json::parse(shown.out).at("result").size();
  WARN("hidden_altref_64x48.ivf: " << n << " decoded frames, " << m << " shown");
  REQUIRE(n > m);  // the stream must have hidden frames, or the test proves nothing

  const std::filesystem::path out =
      std::filesystem::temp_directory_path() / ("ovt_aom_decode_order_" + std::to_string(::getpid()) + ".yuv");
  const Result dump = run_ovt({"dump", file, "--order", "decode", "--stage", "recon", "--plugin", "aom", "--container",
                               "yuv", "--frames", "0-19", "-o", out.string(), "-f", "json"});
  INFO(dump.err << dump.out);
  REQUIRE(dump.code == 0);
  const json manifest = json::parse(dump.out).at("result");
  CHECK(manifest.at("order") == "decode");
  CHECK(manifest.at("decoder_id") == "aom");
  const std::size_t kFrames = 20;
  CHECK(manifest.at("outputs").at(0).at("frames_written") == kFrames);
  const auto& o = manifest.at("outputs").at(0);
  const std::size_t frame_bytes = o.at("width").get<std::size_t>() * o.at("height").get<std::size_t>() * 3 / 2 *
                                  (o.at("bit_depth").get<int>() > 8 ? 2 : 1);
  CHECK(std::filesystem::file_size(out) == frame_bytes * kFrames);
  std::error_code ec;
  std::filesystem::remove(out, ec);
}

// WI-2.521c AT1, hidden-frame clause (deferred to WI-2.159b, #1946): the stock aom plugin has no Reconstruction planes
// for a hidden frame, so `--frames all` stops with exactly one CLI-0012 naming that frame's decode index (exit 4) and
// leaves no -o file behind.
TEST_CASE("WI-2.521c AT1: dump --order decode --stage recon --plugin aom stops cleanly at the first hidden frame",
          "[cli][analyze][dump][fast][third_party]") {
  const std::string file =
      (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/av1/hidden_altref_64x48.ivf").string();
  REQUIRE(std::filesystem::exists(file));
  const Result decoded = run_ovt({"analyze", file, "--all", "--order", "decode", "--plugin", "aom", "-f", "json"});
  REQUIRE(decoded.code == 0);
  // The default (display) listing holds the shown frames only: the first decode index missing from it is hidden.
  const Result shown = run_ovt({"analyze", file, "--all", "--plugin", "aom", "-f", "json"});
  REQUIRE(shown.code == 0);
  std::set<int> shown_ids;
  const json shown_json = json::parse(shown.out);  // held: a range-for over a parse() temporary would dangle
  for (const json& rec : shown_json.at("result")) {
    shown_ids.insert(rec.at("frame").at("id").at("decode_index").get<int>());
  }
  int first_hidden = -1;
  const json decoded_json = json::parse(decoded.out);
  for (const json& rec : decoded_json.at("result")) {
    const int d = rec.at("frame").at("id").at("decode_index").get<int>();
    if (!shown_ids.contains(d)) {
      first_hidden = d;
      break;
    }
  }
  REQUIRE(first_hidden >= 0);

  const std::filesystem::path out =
      std::filesystem::temp_directory_path() / ("ovt_aom_hidden_stop_" + std::to_string(::getpid()) + ".yuv");
  const Result dump = run_ovt({"dump", file, "--order", "decode", "--stage", "recon", "--plugin", "aom", "--container",
                               "yuv", "--frames", "all", "-o", out.string(), "-f", "json"});
  INFO(dump.err << dump.out);
  CHECK(dump.code == 4);
  const std::string text = dump.out + dump.err;  // -f json carries the diagnostics in the envelope
  std::size_t count = 0;
  for (std::size_t at = text.find("CLI-0012"); at != std::string::npos; at = text.find("CLI-0012", at + 1)) {
    ++count;
  }
  CHECK(count == 1);
  CHECK(text.find("decode index " + std::to_string(first_hidden) + ":") != std::string::npos);
  CHECK(text.find("plugin aom") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(out));
  std::error_code ec;
  std::filesystem::remove(out, ec);
}

// #1953 (reviewer C): a hidden AV1 frame's record carries shown=false and display_index=-1 (chapter 6 §6.2 FrameInfo,
// §12.2.5). hidden_altref_64x48.ivf has 12 hidden frames among its 60 decoded ones.
TEST_CASE(
    "analyze --order decode --plugin aom: the 12 hidden frames of hidden_altref_64x48 have shown=false, "
    "display_index=-1",
    "[cli][analyze][fast][third_party]") {
  const std::string file =
      (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/av1/hidden_altref_64x48.ivf").string();
  REQUIRE(std::filesystem::exists(file));
  const Result decoded = run_ovt({"analyze", file, "--all", "--order", "decode", "--plugin", "aom", "-f", "json"});
  REQUIRE(decoded.code == 0);
  const json doc = json::parse(decoded.out);  // held: a range-for over a parse() temporary would dangle
  std::size_t hidden = 0;
  for (const json& rec : doc.at("result")) {
    const json& frame = rec.at("frame");
    if (!frame.at("shown").get<bool>()) {
      ++hidden;
      CHECK(frame.at("id").at("display_index").get<int>() == -1);
    }
  }
  CHECK(doc.at("result").size() == 60);
  CHECK(hidden == 12);
}
