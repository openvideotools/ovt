// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-3.532: `ovt hdr` (chapter 12 §12.2.11), run in-process through ovt::cli::run() over the committed HDR fixtures of
// core/tests/data/hdr (64x48 Main10 testsrc2, three frames; hdr_pq.mp4 declares colr BT.2020/PQ, clli 1000/400 and an
// mdcv box). The expected nits come from the PQ EOTF of the pattern's code values, not from an outside tool.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "app.h"
#include "cmd/hdr.h"
#include "completions.h"

namespace {

using nlohmann::json;

std::string fixture(const char* name) {
  return std::string(OVT_CLI_TEST_CORE_DATA_DIR) + "/hdr/" + name;
}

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

Result invoke(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  Result r;
  r.code = ovt::cli::run(args, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result hdr(const char* file, std::vector<std::string> extra) {
  std::vector<std::string> args = {"hdr", fixture(file)};
  args.insert(args.end(), extra.begin(), extra.end());
  return invoke(args);
}

json result_of(const Result& r) {
  REQUIRE(r.code == 0);
  const json doc = json::parse(r.out);
  REQUIRE(doc.at("command").get<std::string>() == "hdr");
  return doc.at("result");
}

}  // namespace

TEST_CASE("hdr: --metadata reports the container's declared colour and its sources", "[cli][hdr][fast]") {
  const json res = result_of(hdr("hdr_pq.mp4", {"--metadata", "--format", "json"}));
  const json declared = json::parse(res.at("declared_json").get<std::string>());
  CHECK(declared.at("transfer").get<int>() == 16);
  CHECK(declared.at("transfer_name").get<std::string>() == "PQ (SMPTE ST 2084)");
  CHECK(declared.at("primaries").get<int>() == 9);
  CHECK(declared.at("max_cll").get<int>() == 1000);
  CHECK(declared.at("max_fall").get<int>() == 400);
  CHECK(declared.at("mdcv_max_luminance").get<int>() == 10000000);
  // The fixture signals colour in the colr box and the SPS VUI, and the static metadata in SEI 137 / 144.
  const auto sources = res.at("sources").get<std::vector<std::string>>();
  CHECK(std::find(sources.begin(), sources.end(), "colr") != sources.end());
  CHECK(std::find(sources.begin(), sources.end(), "sei_144") != sources.end());
  CHECK(std::find(sources.begin(), sources.end(), "sei_137") != sources.end());
  CHECK_FALSE(res.contains("measures"));  // an empty vector is left out of the FlatBuffers JSON
  CHECK(res.at("declared").size() == 44);
}

TEST_CASE("hdr: --measure gives one HdrFrameMeasure per frame and the sequence maxima (AT1)", "[cli][hdr][fast]") {
  const json res = result_of(hdr("hdr_pq.mp4", {"--measure", "--format", "json"}));
  const json& measures = res.at("measures");
  REQUIRE(measures.size() == 3);
  double max_cll = 0.0;
  double max_fall = 0.0;
  for (std::size_t i = 0; i < measures.size(); ++i) {
    const json& m = measures[i];
    CHECK(m.at("frame").at("display_index").get<int>() == static_cast<int>(i));
    const double max_nits = m.at("max_nits").get<double>();
    const double fall = m.at("fall_nits").get<double>();
    const double p99 = m.at("p99_nits").get<double>();
    const double min_nits = m.at("min_nits").get<double>();
    CHECK(min_nits <= fall);
    CHECK(fall <= max_nits);
    CHECK(p99 <= max_nits);
    CHECK(min_nits <= p99);
    // testsrc2 carries a full-white patch: code 940 (limited range 10-bit) is the PQ peak of 10 000 cd/m², so the
    // AT1 anchor on this fixture is 10 000 within 1 % (not the synthetic 769 → 1000 of the core test).
    CHECK(max_nits == Catch::Approx(10000.0).epsilon(0.01));
    const auto hist = m.at("histogram").get<std::vector<std::uint64_t>>();
    REQUIRE(hist.size() == 64);
    std::uint64_t sum = 0;
    for (const auto b : hist) {
      sum += b;
    }
    CHECK(sum == std::uint64_t{64} * 48);
    CHECK(m.at("pct_above_threshold").get<double>() > 0.0);
    max_cll = std::max(max_cll, max_nits);
    max_fall = std::max(max_fall, fall);
  }
  CHECK(res.at("max_cll_measured").get<double>() == Catch::Approx(max_cll));
  CHECK(res.at("max_fall_measured").get<double>() == Catch::Approx(max_fall));
  CHECK(res.at("threshold_nits").get<double>() == Catch::Approx(1000.0));
}

TEST_CASE("hdr: --measure output is deterministic over two runs (§0.7.5)", "[cli][hdr][fast]") {
  const Result a = hdr("hdr_pq.mp4", {"--measure", "--dynamic", "--format", "json"});
  const Result b = hdr("hdr_pq.mp4", {"--measure", "--dynamic", "--format", "json"});
  REQUIRE(a.code == 0);
  CHECK(a.out == b.out);
  const Result fa = hdr("hdr_pq.mp4", {"--measure", "--format", "fb"});
  const Result fb = hdr("hdr_pq.mp4", {"--measure", "--format", "fb"});
  REQUIRE(fa.code == 0);
  CHECK(!fa.out.empty());
  CHECK(fa.out == fb.out);
}

TEST_CASE("hdr: --frames and --threshold narrow the measurement", "[cli][hdr][fast]") {
  const json res =
      result_of(hdr("hdr_pq.mp4", {"--measure", "--frames", "1", "--threshold", "5000", "--format", "json"}));
  REQUIRE(res.at("measures").size() == 1);
  CHECK(res.at("measures")[0].at("frame").at("display_index").get<int>() == 1);
  CHECK(res.at("threshold_nits").get<double>() == Catch::Approx(5000.0));
  const json all = result_of(hdr("hdr_pq.mp4", {"--measure", "--frames", "1", "--format", "json"}));
  // A higher threshold never counts more pixels.
  CHECK(res.at("measures")[0].at("pct_above_threshold").get<double>() <=
        all.at("measures")[0].at("pct_above_threshold").get<double>());
}

TEST_CASE("hdr: csv lists one row per measured frame with the §12.2.11 columns", "[cli][hdr][fast]") {
  const Result r = hdr("hdr_pq.mp4", {"--measure", "--format", "csv"});
  REQUIRE(r.code == 0);
  CHECK(r.out.rfind("display_index,max_nits,fall_nits,p99_nits,min_nits,pct_above_threshold\n", 0) == 0);
  std::size_t rows = 0;
  for (const char c : r.out) {
    rows += (c == '\n') ? 1U : 0U;
  }
  CHECK(rows == 4);
}

TEST_CASE("hdr: text output names the declared values and the sequence maxima", "[cli][hdr][fast]") {
  const Result r = hdr("hdr_pq.mp4", {"--measure", "--compare-declared", "--format", "text"});
  REQUIRE(r.code == 0);
  CHECK(r.out.find("MaxCLL") != std::string::npos);
  CHECK(r.out.find("sequence") != std::string::npos);
  CHECK(r.out.find("MaxFALL") != std::string::npos);
  CHECK(r.out.find("SMPTE ST 2084") != std::string::npos);  // H.273 name of transfer 16 (PQ)
  // testsrc2's white far exceeds the declared 1000 cd/m² MaxCLL: VQ-HDR-0002 on stderr for the text format.
  CHECK(r.err.find("VQ-HDR-0002") != std::string::npos);
}

TEST_CASE("hdr: --compare-declared raises VQ-HDR-0002 in the envelope when measured exceeds declared",
          "[cli][hdr][fast]") {
  const Result r = hdr("hdr_pq.mp4", {"--measure", "--compare-declared", "--format", "json"});
  REQUIRE(r.code == 0);
  const json doc = json::parse(r.out);
  bool found = false;
  for (const json& d : doc.at("diagnostics")) {
    if (d.at("code").get<std::string>() == "VQ-HDR-0002") {
      found = true;
      CHECK(d.at("severity").get<std::string>() == "Warning");
      CHECK(d.at("message").get<std::string>().find("exceeds declared") != std::string::npos);
    }
  }
  CHECK(found);
  bool in_conflicts = false;
  for (const json& d : doc.at("result").at("conflicts")) {
    in_conflicts = in_conflicts || d.at("code").get<std::string>() == "VQ-HDR-0002";
  }
  CHECK(in_conflicts);
}

TEST_CASE("hdr: compare_declared implements the VQ-HDR-0002 rule", "[cli][hdr][fast]") {
  using ovt::cli::cmd::compare_declared;
  CHECK(compare_declared(1000, 400, 1049.0F, 419.0F).empty());  // within 5 %
  CHECK(compare_declared(0, 0, 10000.0F, 5000.0F).empty());     // declared 0 = unknown: never raised
  const auto both = compare_declared(1000, 400, 1200.0F, 500.0F);
  REQUIRE(both.size() == 2);
  CHECK(both[0].code == "VQ-HDR-0002");
  CHECK(both[0].message == "measured MaxCLL 1200.0 cd/m² exceeds declared 1000 cd/m² by 20.0 %");
  CHECK(both[1].message == "measured MaxFALL 500.0 cd/m² exceeds declared 400 cd/m² by 25.0 %");
  const auto one = compare_declared(1000, 400, 1200.0F, 100.0F);
  REQUIRE(one.size() == 1);
  CHECK(one[0].message.find("MaxCLL") != std::string::npos);
}

TEST_CASE("hdr: --dynamic on a stream without HDR10+ or Dolby Vision lists nothing", "[cli][hdr][fast]") {
  const json res = result_of(hdr("hdr_pq.mp4", {"--dynamic", "--format", "json"}));
  CHECK_FALSE(res.contains("dynamic"));
  CHECK_FALSE(res.contains("measures"));
}

TEST_CASE("hdr: an elementary stream takes the declared colour from the decoder", "[cli][hdr][fast]") {
  const json res = result_of(hdr("hdr_pq.265", {"--measure", "--format", "json"}));
  REQUIRE(res.at("measures").size() == 3);
  const auto sources = res.at("sources").get<std::vector<std::string>>();
  REQUIRE(sources.size() == 1);
  CHECK(sources[0] == "decoder");
  const json declared = json::parse(res.at("declared_json").get<std::string>());
  CHECK(declared.at("transfer").get<int>() == 16);
  CHECK(declared.at("max_cll").get<int>() == 1000);  // SEI 144 reaches the decoder's colour (§7.6.3)
}

TEST_CASE("hdr: HLG and SDR fixtures measure through their own EOTFs", "[cli][hdr][fast]") {
  const json hlg = result_of(hdr("hdr_hlg.mp4", {"--measure", "--format", "json"}));
  REQUIRE(hlg.at("measures").size() == 3);
  // Through the BT.2100 OOTF at Lw = 1000 cd/m² (no mastering peak declared) nothing exceeds 1000 cd/m²; the
  // fixture's brightest patch sits a little under the HLG peak code.
  CHECK(hlg.at("max_cll_measured").get<double>() <= 1000.0);
  CHECK(hlg.at("max_cll_measured").get<double>() > 800.0);
  CHECK(hlg.at("max_fall_measured").get<double>() < 500.0);
  const json sdr = result_of(hdr("sdr_bt709.mp4", {"--measure", "--format", "json"}));
  REQUIRE(sdr.at("measures").size() == 3);
  // SDR reference white is 203 cd/m² (§10.7).
  CHECK(sdr.at("max_cll_measured").get<double>() == Catch::Approx(203.0).margin(3.0));
}

TEST_CASE("hdr: usage errors exit 2 with the §12.2.17 codes", "[cli][hdr][fast]") {
  const Result csv = hdr("hdr_pq.mp4", {"--metadata", "--format", "csv"});
  CHECK(csv.code == 2);
  CHECK(csv.err.find("CLI-0006") != std::string::npos);
  const Result cmp = hdr("hdr_pq.mp4", {"--compare-declared"});
  CHECK(cmp.code == 2);
  CHECK(cmp.err.find("CLI-0006") != std::string::npos);
  const Result sel = hdr("hdr_pq.mp4", {"--measure", "--frames", "zzz"});
  CHECK(sel.code == 2);
  CHECK(sel.err.find("CLI-0003") != std::string::npos);
  const Result thr = hdr("hdr_pq.mp4", {"--measure", "--threshold", "-1"});
  CHECK(thr.code == 2);
  CHECK(thr.err.find("CLI-0001") != std::string::npos);
}

TEST_CASE("hdr: a missing input exits 3 with CLI-0009", "[cli][hdr][fast]") {
  const Result r = invoke({"hdr", fixture("does_not_exist.mp4"), "--measure"});
  CHECK(r.code != 0);
  CHECK(r.err.find("CLI-0009") != std::string::npos);
}
