// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.300: the strict MetricsJobSpec parser behind ovt_metrics_job_create (chapter 12 §12.3.13, FR-API-010).

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <string>

#include "metrics/jobspec_json.h"

using ovt::metrics::parse_job_spec;

TEST_CASE("JobSpec: the full form parses", "[metrics][jobspec][fast]") {
  const auto r = parse_job_spec(
      R"({"reference":"ref.y4m","distorted":["dist.mp4"],"metrics":[{"id":"vmaf","options":{"model":"version=vmaf_v0.6.1"}},"psnr"],)"
      R"("normalize":{"scale":{"kernel":"lanczos"}},"align":"auto","maps":true,"subsample":2,"max_frames":0,"frames":"0-299","threads":4})");
  REQUIRE(r.has_value());
  const auto& s = r.value();
  REQUIRE(s.ref_path.has_value());
  CHECK(*s.ref_path == "ref.y4m");
  CHECK(s.dist_path == "dist.mp4");
  REQUIRE(s.metrics.size() == 2);
  CHECK(s.metrics[0].id == "vmaf");
  CHECK(nlohmann::json::parse(s.metrics[0].options_json).at("model") == "version=vmaf_v0.6.1");
  CHECK(s.metrics[1].id == "psnr");
  CHECK(s.metrics[1].options_json == "{}");
  CHECK(nlohmann::json::parse(s.normalization_json).at("scale").at("kernel") == "lanczos");
  CHECK(s.subsample == 2);
  CHECK(s.threads == 4);
  CHECK(s.frame_begin == 0);
  CHECK(s.frame_end == 300);  // "0-299" inclusive → [0, 300)
}

TEST_CASE("JobSpec: align writes the fixed offset into the normalisation (§9.3.1 step 8)", "[metrics][jobspec][fast]") {
  SECTION("integer") {
    const auto r = parse_job_spec(R"({"distorted":"d.mp4","align":-3})");
    REQUIRE(r.has_value());
    const auto n = nlohmann::json::parse(r.value().normalization_json);
    CHECK(n.at("temporal").at("mode") == "fixed");
    CHECK(n.at("temporal").at("offset_frames") == -3);
  }
  SECTION("none") {
    const auto r = parse_job_spec(R"({"distorted":"d.mp4","align":"none","normalize":{"range":"full"}})");
    REQUIRE(r.has_value());
    const auto n = nlohmann::json::parse(r.value().normalization_json);
    CHECK(n.at("temporal").at("mode") == "fixed");
    CHECK(n.at("temporal").at("offset_frames") == 0);
    CHECK(n.at("range") == "full");
  }
  SECTION("auto leaves the config alone") {
    const auto r = parse_job_spec(R"({"distorted":"d.mp4","align":"auto"})");
    REQUIRE(r.has_value());
    CHECK(r.value().normalization_json == "{}");
  }
}

TEST_CASE("JobSpec: max_frames and frames combine into [begin, end)", "[metrics][jobspec][fast]") {
  const auto r = parse_job_spec(R"({"distorted":"d.mp4","frames":"10-99","max_frames":20})");
  REQUIRE(r.has_value());
  CHECK(r.value().frame_begin == 10);
  CHECK(r.value().frame_end == 30);
  // Regression (#378 review): begin + max_frames must not overflow int; the end clamps to INT_MAX.
  const auto huge = parse_job_spec(R"({"distorted":"d","frames":"999999999-999999999","max_frames":2147483647})");
  REQUIRE(huge.has_value());
  CHECK(huge.value().frame_begin == 999999999);
  CHECK(huge.value().frame_end == 1000000000);  // min(frames end, clamped begin + max_frames)
  const auto only_max = parse_job_spec(R"({"distorted":"d.mp4","max_frames":5})");
  REQUIRE(only_max.has_value());
  CHECK(only_max.value().frame_begin == 0);
  CHECK(only_max.value().frame_end == 5);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("JobSpec: errors name the field", "[metrics][jobspec][fast]") {
  struct Case {
    const char* json;
    const char* field;
    ovt_status status;
  };
  const std::array<Case, 18> cases = {{
      {R"({"distorted":"d.mp4","bogus":1})", "bogus", OVT_E_INVALID_ARG},
      {R"({"reference":"r.y4m"})", "distorted", OVT_E_INVALID_ARG},
      {R"({"distorted":["a.mp4","b.mp4"]})", "distorted", OVT_E_UNSUPPORTED},
      {R"({"distorted":"d.mp4","metrics":"psnr"})", "metrics", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","metrics":[{"id":"psnr","opts":{}}]})", "metrics[0].opts", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","metrics":[{"options":{}}]})", "metrics[0].id", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","metrics":["psnr",3]})", "metrics[1]", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","align":"later"})", "align", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","align":1.5})", "align", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","subsample":0})", "subsample", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","frames":"5-2"})", "frames", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","frames":"a-b"})", "frames", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","threads":-1})", "threads", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","maps":"yes"})", "maps", OVT_E_INVALID_ARG},
      {R"({"distorted":"d.mp4","normalize":[]})", "normalize", OVT_E_INVALID_ARG},
      // Regression (#378 review): "align" must not write into a non-object normalize.temporal.
      {R"({"distorted":"d","normalize":{"temporal":5},"align":3})", "normalize.temporal", OVT_E_INVALID_ARG},
      {R"({"distorted":"d","normalize":{"temporal":"x"},"align":"none"})", "normalize.temporal", OVT_E_INVALID_ARG},
      {R"([])", "<root>", OVT_E_INVALID_ARG},
  }};
  for (const Case& c : cases) {
    INFO(c.json);
    const auto r = parse_job_spec(c.json);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.status() == c.status);
    CHECK(r.message().find(c.field) != std::string::npos);
  }
  const auto bad = parse_job_spec("{");
  REQUIRE_FALSE(bad.has_value());
  CHECK(bad.status() == OVT_E_INVALID_ARG);
}

// WI-3.322 AT4 (SPEC-ASSUMPTION(#1389)): the optional raw-format keys.
TEST_CASE("JobSpec: ref_raw_format and dist_raw_format", "[metrics][jobspec][raw][fast]") {
  const auto good = parse_job_spec(R"({"distorted":"d.yuv","dist_raw_format":"1280x720:nv12:30000/1001"})");
  REQUIRE(good.has_value());
  CHECK_FALSE(good.value().ref_raw_format.has_value());
  CHECK(good.value().dist_raw_format == "1280x720:nv12:30000/1001");

  const auto both = parse_job_spec(R"({"reference":"r.yuv","distorted":"d.yuv","ref_raw_format":"64x32:yuv420p"})");
  REQUIRE(both.has_value());
  CHECK(both.value().ref_raw_format == "64x32:yuv420p");
  CHECK_FALSE(both.value().dist_raw_format.has_value());

  // A packed layout parses here so that the reader can answer UNSUPPORTED (FR-CNT-014).
  const auto packed = parse_job_spec(R"({"distorted":"d.yuv","dist_raw_format":"64x32:yuyv422"})");
  REQUIRE(packed.has_value());
  CHECK(packed.value().dist_raw_format == "64x32:yuyv422");

  for (const char* bad :
       {R"({"distorted":"d","dist_raw_format":"nonsense"})", R"({"distorted":"d","dist_raw_format":5})",
        R"({"distorted":"d","ref_raw_format":"64x32:yuyv999"})",
        R"({"distorted":"d","dist_raw_format":"garbage:yuyv422"})",
        R"({"distorted":"d","dist_raw_format":"0x32:yuyv422"})"}) {
    INFO(bad);
    const auto r = parse_job_spec(bad);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_INVALID_ARG);
    CHECK(r.message().find("JobSpec field ") != std::string::npos);
    CHECK(r.message().find("raw_format") != std::string::npos);
  }
}
