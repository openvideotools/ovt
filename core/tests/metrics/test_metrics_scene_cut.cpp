// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Scene segmentation (chapter 9 §9.8.2; WI-3.311 acceptance test 2): the FFmpeg scdet re-implementation of
// core/src/metrics/pool/scene_cut.cpp against hand-computed values and against the scdet goldens of
// core/tests/metrics/golden/scdet/ (tests/oracles/run_ffmpeg_scdet.py, FFmpeg n7.1.1).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include "metrics/pool/scene_cut.h"
#include "metrics_golden_suite.hpp"
#include "test_support/corpus.h"

namespace {

namespace pool = ovt::metrics::pool;
namespace suite = ovt::test::metrics_suite;

const std::filesystem::path kGoldenDir = std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "scdet";

// A flat 4:2:0 picture: luma value `y`, chroma values `u`, `v`.
struct Flat {
  suite::Picture pic;
  Flat(uint32_t w, uint32_t h, uint32_t bits, uint32_t y, uint32_t u, uint32_t v) : pic(w, h, bits) {
    const std::array<uint32_t, 3> val = {y, u, v};
    for (size_t p = 0; p < 3; ++p) {
      auto& b = pic.buf.at(p);
      for (size_t i = 0; i < b.size(); i += pic.planes.sample_bytes) {
        b[i] = static_cast<uint8_t>(val.at(p) & 0xFFU);
        if (pic.planes.sample_bytes == 2) {
          b[i + 1] = static_cast<uint8_t>(val.at(p) >> 8U);
        }
      }
    }
  }
};

pool::SceneFrame push(pool::SceneCutDetector& d, const suite::Picture& p) {
  pool::SceneFrame out;
  REQUIRE(d.push(p.planes, out) == OVT_OK);
  return out;
}

std::vector<std::filesystem::path> golden_files() {
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator(kGoldenDir)) {
    if (e.path().extension() == ".json") {
      files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());
  return files;
}

nlohmann::json read_json(const std::filesystem::path& p) {
  std::ifstream in(p);
  REQUIRE(in);
  return nlohmann::json::parse(in);
}

// The clip of a golden decoded to a temporary Y4M with the command of run_ffmpeg_scdet.py; removed on destruction.
class DecodedClip {
 public:
  explicit DecodedClip(const nlohmann::json& input) {
    const auto corpus = input.at("corpus").get<std::string>();
    const auto file = input.at("file").get<std::string>();
    const std::filesystem::path src = suite::corpus_file(corpus, file);
    path_ =
        std::filesystem::temp_directory_path() / ("ovt_scdet_" + corpus + "_" + std::to_string(::getpid()) + ".y4m");
    const std::string cmd = "ffmpeg -hide_banner -nostdin -v error -y -i '" + src.string() + "' -frames:v " +
                            std::to_string(input.at("frames").get<int>()) + " -pix_fmt " +
                            input.at("pix_fmt").get<std::string>() + " -strict -1 -f yuv4mpegpipe '" + path_.string() +
                            "'";
    const int rc = std::system(cmd.c_str());  // NOLINT(cert-env33-c,concurrency-mt-unsafe): fixed command, test only
    if (rc != 0 || !std::filesystem::exists(path_)) {
      if (ovt::test::require_corpora()) {
        FAIL("cannot decode " << src << " with the ffmpeg CLI (exit status " << rc << ")");
      }
      SKIP("cannot decode " << src << " with the ffmpeg CLI (exit status " << rc << ")");
    }
  }
  DecodedClip(const DecodedClip&) = delete;
  DecodedClip& operator=(const DecodedClip&) = delete;
  DecodedClip(DecodedClip&&) = delete;
  DecodedClip& operator=(DecodedClip&&) = delete;
  ~DecodedClip() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace

TEST_CASE("scene cut: mafd sums the planes scdet sums and normalises by 2^bit_depth", "[metrics][pool][fast]") {
  // 8x4 4:2:0 YUV: scdet sums the luma plane only (vf_scdet.c config_input(), #850). Luma +6, U +3 on every sample:
  // sad = 32·6, count = 32, mafd = 192·100 / 32 / 256 = 2.34375; the chroma step does not count.
  pool::SceneCutDetector d;
  const Flat a(8, 4, 8, 100, 128, 128);
  const Flat b(8, 4, 8, 106, 131, 128);
  const pool::SceneFrame f0 = push(d, a.pic);
  CHECK(f0.mafd == 0.0);
  CHECK(f0.score == 0.0);
  CHECK_FALSE(f0.cut);
  const pool::SceneFrame f1 = push(d, b.pic);
  CHECK(f1.mafd == 2.34375);
  CHECK(f1.score == 2.34375);  // min(mafd, |mafd − 0|)
  const pool::SceneFrame f2 = push(d, b.pic);
  CHECK(f2.mafd == 0.0);
  CHECK(f2.score == 0.0);  // min(0, 2.34375)

  // 10-bit: the same code-value step scaled by 4 gives the same mafd once divided by 1024.
  pool::SceneCutDetector d10;
  const Flat a10(8, 4, 10, 400, 512, 512);
  const Flat b10(8, 4, 10, 424, 524, 512);
  (void)push(d10, a10.pic);
  CHECK(push(d10, b10.pic).mafd == 2.34375);

  // Planar RGB (MatrixCoefficients 0 in a set colour description): all three planes, as scdet does for gbrp.
  // sad = 32·6 + 8·3 = 216 over 48 samples: mafd = 216·100 / 48 / 256 = 1.7578125.
  pool::SceneCutDetector rgb;
  Flat ra(8, 4, 8, 100, 128, 128);
  Flat rb(8, 4, 8, 106, 131, 128);
  for (Flat* f : {&ra, &rb}) {
    f->pic.planes.color.struct_size = sizeof(ovt_ColorDescription);
    f->pic.planes.color.matrix = 0;
  }
  (void)push(rgb, ra.pic);
  CHECK(push(rgb, rb.pic).mafd == 1.7578125);
  // A set colour description with a YUV matrix is luma-only again.
  pool::SceneCutDetector yuv;
  ra.pic.planes.color.matrix = 1;
  rb.pic.planes.color.matrix = 1;
  (void)push(yuv, ra.pic);
  CHECK(push(yuv, rb.pic).mafd == 2.34375);
}

TEST_CASE("scene cut: score is min(mafd, |Δmafd|) clipped as a float, cut at the threshold", "[metrics][pool][fast]") {
  // Luma-only 16x16 4:0:0 frames: mafd = |Δy| · 100 / 256 per step.
  auto gray = [](uint32_t y) {
    auto f = std::make_unique<Flat>(16, 16, 8, y, 0, 0);
    f->pic.planes.planes = 1;
    return f;
  };
  pool::SceneCutDetector d(10.0);
  (void)push(d, gray(0)->pic);
  const pool::SceneFrame a = push(d, gray(64)->pic);  // mafd 25, diff 25
  CHECK(a.mafd == 25.0);
  CHECK(a.score == 25.0);
  CHECK(a.cut);
  const pool::SceneFrame b = push(d, gray(128)->pic);  // mafd 25, diff 0
  CHECK(b.score == 0.0);
  CHECK_FALSE(b.cut);
  const pool::SceneFrame c = push(d, gray(131)->pic);  // mafd 1.171875, diff 23.828125
  CHECK(c.mafd == 1.171875);
  CHECK(c.score == 1.171875);
  const pool::SceneFrame e = push(d, gray(255)->pic);  // mafd 48.4375, diff 47.265625
  CHECK(e.score == 47.265625);
  CHECK(e.cut);

  // A value that is not a float: the score is the float rounding of min(mafd, diff) (av_clipf), the mafd is not.
  pool::SceneCutDetector g(10.0);
  auto big = std::make_unique<Flat>(3, 1, 8, 0, 0, 0);
  big->pic.planes.planes = 1;
  (void)push(g, big->pic);
  big->pic.buf[0][0] = 1;  // sad 1, count 3: mafd = 100 / 3 / 256
  const pool::SceneFrame h = push(g, big->pic);
  CHECK(h.mafd == 100.0 / 3.0 / 256.0);
  CHECK(h.score == static_cast<double>(static_cast<float>(100.0 / 3.0 / 256.0)));
  CHECK(h.score != h.mafd);

  // The threshold compares with >=.
  pool::SceneCutDetector t(25.0);
  (void)push(t, gray(0)->pic);
  CHECK(push(t, gray(64)->pic).cut);
}

TEST_CASE("scene cut: a size change scores 0 and keeps the previous mafd", "[metrics][pool][fast]") {
  pool::SceneCutDetector d;
  const Flat a(8, 4, 8, 0, 128, 128);
  const Flat b(8, 4, 8, 60, 128, 128);  // mafd = 32·60·100 / 32 / 256 = 23.4375
  const Flat other(16, 8, 8, 200, 0, 0);
  const Flat other2(16, 8, 8, 210, 0, 0);
  (void)push(d, a.pic);
  CHECK(push(d, b.pic).mafd == 23.4375);
  const pool::SceneFrame s = push(d, other.pic);
  CHECK(s.score == 0.0);
  CHECK(s.mafd == 23.4375);  // scdet prints the unchanged prev_mafd
  CHECK_FALSE(s.cut);
  // The resized frame is the predecessor now: luma +10 on 128 samples, mafd = 1280·100 / 128 / 256 = 3.90625.
  const pool::SceneFrame t = push(d, other2.pic);
  CHECK(t.mafd == 3.90625);
  CHECK(t.score == 3.90625);  // min(3.90625, |3.90625 − 23.4375|)

  d.reset();
  CHECK(push(d, a.pic).score == 0.0);
  CHECK(push(d, b.pic).mafd == 23.4375);
}

TEST_CASE("scene cut: invalid frames are rejected", "[metrics][pool][fast]") {
  pool::SceneCutDetector d;
  Flat a(8, 4, 8, 0, 0, 0);
  pool::SceneFrame out;
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index)
  const std::array<void (*)(ovt_MetricPlanes&), 6> breakers = {
      [](ovt_MetricPlanes& p) { p.planes = 2; },
      [](ovt_MetricPlanes& p) { p.sample_format = OVT_METRIC_SAMPLE_FLOAT32; },
      [](ovt_MetricPlanes& p) { p.bit_depth = 10; },  // 10-bit needs 2 bytes per sample
      [](ovt_MetricPlanes& p) { p.data[1] = nullptr; },
      [](ovt_MetricPlanes& p) { p.stride_bytes[0] = 4; },  // shorter than a row
      [](ovt_MetricPlanes& p) { p.struct_size = 8; }};
  // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
  for (auto* breaker : breakers) {
    ovt_MetricPlanes p = a.pic.planes;
    breaker(p);
    CHECK(d.push(p, out) == OVT_E_INVALID_ARG);
  }
}

TEST_CASE("scene cut: segments and the vmaf_motion source", "[metrics][pool][fast]") {
  const std::vector<int32_t> cuts = {20, 40, 40, 200};
  const std::vector<double> scores = {55.5, 60.0, 61.0, 70.0};
  const auto s = pool::scene_segments(cuts, scores, 0, 119);
  REQUIRE(s.size() == 3);  // the repeated 40 and the out-of-range 200 are ignored
  CHECK(s[0]->index == 0);
  CHECK(s[0]->first_display_index == 0);
  CHECK(s[0]->last_display_index == 19);
  CHECK(s[0]->boundary_score == 0.0F);
  CHECK(s[0]->method == "ffmpeg-scdet");
  CHECK(s[1]->first_display_index == 20);
  CHECK(s[1]->last_display_index == 39);
  CHECK(s[1]->boundary_score == 55.5F);
  CHECK(s[2]->index == 2);
  CHECK(s[2]->first_display_index == 40);
  CHECK(s[2]->last_display_index == 119);
  CHECK(s[2]->boundary_score == 60.0F);
  CHECK(pool::scene_segments(cuts, scores, 5, 4).empty());

  const std::vector<double> motion2 = {99.0, 3.0, 15.0, 14.99, 40.0};
  CHECK(pool::cuts_from_motion(motion2) == std::vector<uint32_t>{2, 4});
  CHECK(pool::cuts_from_motion(motion2, 30.0) == std::vector<uint32_t>{4});
}

TEST_CASE("scene cut: the scdet goldens cover syn_scenes_5cuts and nine 4:2:0 8/10-bit clips",
          "[metrics][pool][fast]") {
  const auto files = golden_files();
  REQUIRE(files.size() >= 10);
  bool have8 = false;
  bool have10 = false;
  bool have_syn = false;
  for (const auto& f : files) {
    INFO(f);
    const auto g = read_json(f);
    CHECK(g.at("threshold").get<double>() == 10.0);
    CHECK(g.at("oracle").get<std::string>().rfind("ffmpeg n7.1", 0) == 0);
    const auto& in = g.at("input");
    const auto fmt = in.at("pix_fmt").get<std::string>();
    CHECK((fmt == "yuv420p" || fmt == "yuv420p10le"));
    have8 = have8 || fmt == "yuv420p";
    have10 = have10 || fmt == "yuv420p10le";
    CHECK(g.at("frames").size() == in.at("frames").get<size_t>());
    if (in.at("corpus") == "syn_scenes_5cuts") {
      have_syn = true;
      // The five concatenation boundaries of chapter 14 §14.3.3 recipe 59 are cuts; scdet also fires inside the
      // `life` and `cellauto` segments (frames 82 and 101), and the golden keeps what FFmpeg reports.
      const auto cuts = g.at("cuts").get<std::vector<int>>();
      for (const int boundary : {20, 40, 60, 80, 100}) {
        CHECK(std::find(cuts.begin(), cuts.end(), boundary) != cuts.end());
      }
    }
  }
  CHECK(have8);
  CHECK(have10);
  CHECK(have_syn);
}

TEST_CASE("scene cut: cut lists equal FFmpeg scdet=threshold=10 and mafd is within 1e-3",
          "[metrics][pool][golden][needs-corpus]") {
  // Acceptance test 2. Each golden is one generated run: a missing corpus entry skips only that clip.
  const auto file = GENERATE(from_range(golden_files()));
  INFO(file.filename());
  const auto g = read_json(file);
  const DecodedClip clip(g.at("input"));
  suite::Y4mReader y4m(clip.path());
  suite::Picture pic(y4m.width(), y4m.height(), y4m.bit_depth());
  pool::SceneCutDetector det(g.at("threshold").get<double>());
  std::vector<int> cuts;
  const auto& frames = g.at("frames");
  size_t i = 0;
  while (y4m.next(pic)) {
    REQUIRE(i < frames.size());
    pool::SceneFrame f;
    REQUIRE(det.push(pic.planes, f) == OVT_OK);
    INFO("frame " << i);
    CHECK(std::abs(f.mafd - frames[i].at("mafd").get<double>()) <= 1e-3);
    CHECK(std::abs(f.score - frames[i].at("score").get<double>()) <= 1e-3);
    if (f.cut) {
      cuts.push_back(static_cast<int>(i));
    }
    ++i;
  }
  CHECK(i == frames.size());
  CHECK(nlohmann::json(cuts) == g.at("cuts"));
}
