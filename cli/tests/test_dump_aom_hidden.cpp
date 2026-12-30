// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.159b acceptance tests: `ovt dump --order decode --stage recon --plugin aom` on the in-tree AV1 stream with
// hidden frames (core/tests/data/av1/hidden_altref_64x48.ivf: 60 decoded frames, 48 shown, 12 hidden), in-process
// through ovt::cli::run(). Built twice (cli/CMakeLists.txt), because the plugin host is a process singleton:
// - against ovt-plugin-aom (libaom with patch 0003): acceptance test 1, one picture per decode index, and each frame's
//   bytes equal libaom's own (the reference buffer of a hidden frame, the output image of a shown one), read by the
//   oracle decoder of plugins/ovt-plugin-aom/tests/aom_recon_oracle.inc;
// - with OVT_AOM_PLUGIN_NO0003 against the plugin built without patch 0003's hidden-frame branch
//   (ovt_plugin_aom_no0003): acceptance test 2, the chapter 12 §12.2.6 stop (CLI-0012, exit 4, no -o file), which is
//   also the hidden-frame clause of WI-2.521c acceptance test 1.

#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "app.h"
#include "completions.h"
#include "test_env.hpp"

#if !defined(OVT_AOM_PLUGIN_NO0003)
// libaom, for the oracle decoder (tp::aom_inspection: public API plus the semi-public inspection headers).
#include <aom/aom.h>
#include <aom/aom_decoder.h>
#include <aom/aomdx.h>

#include "av1/decoder/decoder.h"
#include "av1/decoder/inspection.h"

#include <fstream>
#include <iterator>
#include <set>

#include "aom_recon_oracle.inc"
#endif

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

std::string stream() {
  return (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/av1/hidden_altref_64x48.ivf").string();
}

// Decode indices of `ovt analyze --all` (display order, shown frames only) or, with @p decode_order, of every frame.
std::vector<int> decode_indices(bool decode_order) {
  std::vector<std::string> args = {"analyze", stream(), "--all", "--plugin", "aom", "-f", "json"};
  if (decode_order) {
    args.insert(args.end(), {"--order", "decode"});
  }
  const Result r = run_ovt(args);
  INFO(r.err);
  REQUIRE(r.code == 0);
  const json j = json::parse(r.out);  // held: a range-for over a parse() temporary would dangle
  std::vector<int> out;
  for (const json& rec : j.at("result")) {
    out.push_back(rec.at("frame").at("id").at("decode_index").get<int>());
  }
  return out;
}

}  // namespace

#if !defined(OVT_AOM_PLUGIN_NO0003)

TEST_CASE("WI-2.159b AT1: dump --order decode --stage recon --plugin aom writes every decode index, hidden included",
          "[cli][analyze][dump][fast][third_party]") {
  REQUIRE(std::filesystem::exists(stream()));
  const std::vector<int> all = decode_indices(true);
  const std::vector<int> shown = decode_indices(false);
  REQUIRE(all.size() > shown.size());  // the stream must have hidden frames, or the test proves nothing

  const std::filesystem::path out =
      std::filesystem::temp_directory_path() / ("ovt_aom_hidden_all_" + std::to_string(::getpid()) + ".yuv");
  const Result dump = run_ovt({"dump", stream(), "--order", "decode", "--stage", "recon", "--plugin", "aom",
                               "--container", "yuv", "--frames", "all", "-o", out.string(), "-f", "json"});
  INFO(dump.err << dump.out);
  REQUIRE(dump.code == 0);
  CHECK(dump.out.find("CLI-0012") == std::string::npos);
  const json manifest = json::parse(dump.out).at("result");
  CHECK(manifest.at("order") == "decode");
  CHECK(manifest.at("decoder_id") == "aom");
  const json& o = manifest.at("outputs").at(0);
  CHECK(o.at("frames_written") == all.size());  // one picture per FrameInfo of the index, hidden frames included
  REQUIRE(o.at("width") == 64);
  REQUIRE(o.at("height") == 48);
  REQUIRE(o.at("bit_depth") == 8);
  constexpr std::size_t kFrameBytes = 64 * 48 * 3 / 2;  // 8-bit 4:2:0, planes Y, U, V back to back
  REQUIRE(std::filesystem::file_size(out) == kFrameBytes * all.size());
  std::vector<uint8_t> bytes;
  {
    std::ifstream in(out, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  std::error_code ec;
  std::filesystem::remove(out, ec);
  REQUIRE(bytes.size() == kFrameBytes * all.size());

  // libaom's own pictures. Frame k of a decode-order dump is decode index k (all[k] == k).
  for (std::size_t k = 0; k < all.size(); ++k) {
    REQUIRE(all[k] == static_cast<int>(k));
  }
  const std::set<int> shown_set(shown.begin(), shown.end());
  std::size_t hidden = 0;
  for (const auto& f : ovt::aom::test::recon_oracle(ovt::aom::test::read_ivf(stream()))) {
    INFO("decode index " << f.decode_index << (f.shown ? " (shown)" : " (hidden)"));
    REQUIRE(f.decode_index >= 0);
    REQUIRE(static_cast<std::size_t>(f.decode_index) < all.size());
    CHECK(shown_set.contains(f.decode_index) == f.shown);
    const ovt::aom::test::OraclePicture& want = f.shown ? f.output : f.reference;
    REQUIRE(want.size() == 3);
    std::vector<uint8_t> expected;
    for (const auto& pl : want) {
      expected.insert(expected.end(), pl.rows.begin(), pl.rows.end());
    }
    REQUIRE(expected.size() == kFrameBytes);
    const auto at = bytes.begin() + static_cast<std::ptrdiff_t>(kFrameBytes * static_cast<std::size_t>(f.decode_index));
    CHECK(std::vector<uint8_t>(at, at + static_cast<std::ptrdiff_t>(kFrameBytes)) == expected);
    hidden += f.shown ? 0 : 1;
  }
  CHECK(hidden == all.size() - shown.size());
}

#else

// WI-2.159b AT2 and the hidden-frame clause of WI-2.521c AT1 (#1946): a plugin without hidden-frame Reconstruction
// makes
// `--frames all` stop with exactly one CLI-0012 naming the first hidden frame's decode index (exit 4), and leaves no -o
// file behind.
TEST_CASE("WI-2.521c AT1: dump --order decode --stage recon --plugin aom stops cleanly at the first hidden frame",
          "[cli][analyze][dump][fast][third_party]") {
  REQUIRE(std::filesystem::exists(stream()));
  const std::vector<int> all = decode_indices(true);
  // The default (display) listing holds the shown frames only: the first decode index missing from it is hidden.
  const std::vector<int> shown = decode_indices(false);
  int first_hidden = -1;
  for (const int d : all) {
    if (std::find(shown.begin(), shown.end(), d) == shown.end()) {
      first_hidden = d;
      break;
    }
  }
  REQUIRE(first_hidden >= 0);

  const std::filesystem::path out =
      std::filesystem::temp_directory_path() / ("ovt_aom_hidden_stop_" + std::to_string(::getpid()) + ".yuv");
  const Result dump = run_ovt({"dump", stream(), "--order", "decode", "--stage", "recon", "--plugin", "aom",
                               "--container", "yuv", "--frames", "all", "-o", out.string(), "-f", "json"});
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

#endif
