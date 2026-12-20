// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Pooled statistics and frame-type grouping (chapter 9 §9.8.1, §9.8.3; WI-3.311 acceptance tests 1 and 3).

#include <flatbuffers/flatbuffers.h>
#include <libvmaf/libvmaf.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "metrics/pool/grouping.h"
#include "metrics/pool/pooling.h"
#include "metrics/pool/scene_cut.h"
#include "metrics_golden_suite.hpp"
#include "ovt_metrics_generated.h"
#include "ovt_model_generated.h"
#include "test_support/corpus.h"

namespace {

namespace pool = ovt::metrics::pool;
namespace suite = ovt::test::metrics_suite;
using ovt::fb::PoolingMethod;

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::unique_ptr<ovt::fb::FrameScoreT> frame_score(int32_t display_index, std::vector<double> values) {
  auto f = std::make_unique<ovt::fb::FrameScoreT>();
  f->frame = std::make_unique<ovt::fb::FrameId>(display_index, display_index);
  f->values = std::move(values);
  return f;
}

ovt::fb::MetricsResultT result_of(const std::vector<std::vector<double>>& per_frame) {
  ovt::fb::MetricsResultT r;
  for (size_t i = 0; i < per_frame.size(); ++i) {
    r.frames.push_back(frame_score(static_cast<int32_t>(i), per_frame[i]));
  }
  return r;
}

// The per-frame `vmaf` series of the vmaf CLI golden of the Netflix pair (WI-0.565), as printed (%.6f).
std::vector<double> netflix_vmaf_series() {
  const auto golden = suite::read_golden_gz("netflix_src01_576x324.vmaf_v0.6.1.vmaf.json.gz");
  std::vector<double> v;
  for (const auto& f : golden.at("frames")) {
    v.push_back(f.at("vmaf").get<double>());
  }
  return v;
}

// libvmaf's own pooling of `series`, imported as the scores of feature `name` (vmaf_score_pooled() pools a model's
// scores with this same vmaf_feature_score_pooled() after predicting them).
double libvmaf_pooled(const std::vector<double>& series, VmafPoolingMethod method) {
  VmafConfiguration cfg{};
  cfg.log_level = VMAF_LOG_LEVEL_NONE;
  VmafContext* ctx = nullptr;
  REQUIRE(vmaf_init(&ctx, cfg) == 0);
  const std::unique_ptr<VmafContext, int (*)(VmafContext*)> guard(ctx, vmaf_close);
  for (size_t i = 0; i < series.size(); ++i) {
    REQUIRE(vmaf_import_feature_score(ctx, "ovt_series", series[i], static_cast<unsigned>(i)) == 0);
  }
  double score = 0.0;
  REQUIRE(vmaf_feature_score_pooled(ctx, "ovt_series", method, &score, 0, static_cast<unsigned>(series.size() - 1)) ==
          0);
  return score;
}

}  // namespace

TEST_CASE("pooling: p5 of [1,2,3,4,5] is 1.2 (linear interpolation)", "[metrics][pool][fast]") {
  // Acceptance test 3.
  const auto r = result_of({{1.0}, {2.0}, {3.0}, {4.0}, {5.0}});
  const pool::PooledStats s = pool::pool_fixed(r.frames);
  REQUIRE(s.p5.size() == 1);
  CHECK(s.p5[0] == 1.2);
  CHECK(std::abs(s.p1[0] - 1.04) < 1e-15);
  CHECK(s.mean[0] == 3.0);
  CHECK(s.min[0] == 1.0);
  CHECK(s.std[0] == std::sqrt(2.0));  // population: Σ(v − 3)² / 5 = 2
  CHECK(std::abs(s.harmonic[0] - ((5.0 / (1.0 / 2 + 1.0 / 3 + 1.0 / 4 + 1.0 / 5 + 1.0 / 6)) - 1.0)) < 1e-15);
  CHECK(s.frames_used == 5);
  CHECK(s.frames_excluded == 0);

  // NumPy's linear method in general.
  const std::vector<double> x = {10.0, 20.0, 40.0, 80.0};
  CHECK(pool::quantile_sorted(x, 0.0) == 10.0);
  CHECK(pool::quantile_sorted(x, 1.0) == 80.0);
  CHECK(pool::quantile_sorted(x, 0.5) == 30.0);                    // h = 1.5
  CHECK(std::abs(pool::quantile_sorted(x, 0.25) - 17.5) < 1e-12);  // h = 0.75
  CHECK(std::abs(pool::quantile_sorted(x, 0.95) - 74.0) < 1e-12);  // h = 2.85
  CHECK(pool::quantile_sorted(std::vector<double>{7.0}, 0.05) == 7.0);
  CHECK(std::isnan(pool::quantile_sorted(std::vector<double>{}, 0.5)));
}

TEST_CASE("pooling: NaN values are left out per component and counted", "[metrics][pool][fast]") {
  const auto r = result_of({{1.0, 10.0}, {kNaN, 20.0}, {3.0, kNaN}, {5.0, 40.0}});
  const pool::PooledStats s = pool::pool_fixed(r.frames);
  REQUIRE(s.mean.size() == 2);
  CHECK(s.mean[0] == 3.0);  // 1, 3, 5
  CHECK(s.min[0] == 1.0);
  CHECK(s.mean[1] == (10.0 + 20.0 + 40.0) / 3.0);
  CHECK(s.frames_used == 2);
  CHECK(s.frames_excluded == 2);

  const auto all_nan = result_of({{kNaN}, {kNaN}});
  const pool::PooledStats n = pool::pool_fixed(all_nan.frames);
  REQUIRE(n.mean.size() == 1);
  CHECK(std::isnan(n.mean[0]));
  CHECK(std::isnan(n.harmonic[0]));
  CHECK(std::isnan(n.min[0]));
  CHECK(std::isnan(n.p1[0]));
  CHECK(std::isnan(n.p5[0]));
  CHECK(std::isnan(n.std[0]));
  CHECK(n.frames_used == 0);

  const auto empty = result_of({});
  CHECK(pool::pool_fixed(empty.frames).mean.empty());
}

TEST_CASE("pooling: the optional methods of ovt.fb.PoolingMethod", "[metrics][pool][fast]") {
  const std::vector<double> v = {30.0, 40.0, 50.0, 20.0};
  CHECK(pool::pool_one(v, PoolingMethod::Mean, 0) == 35.0);
  CHECK(pool::pool_one(v, PoolingMethod::Min, 0) == 20.0);
  CHECK(pool::pool_one(v, PoolingMethod::Max, 0) == 50.0);
  CHECK(pool::pool_one(v, PoolingMethod::Median, 0) == 35.0);
  CHECK(std::abs(pool::pool_one(v, PoolingMethod::Percentile, 95.0F) - 48.5) < 1e-12);  // h = 2.85 of 20,30,40,50
  CHECK(std::abs(pool::pool_one(v, PoolingMethod::GeometricMean, 0) - std::pow(30.0 * 40 * 50 * 20, 0.25)) < 1e-9);
  CHECK(std::isnan(pool::pool_one(std::vector<double>{1.0, 0.0}, PoolingMethod::GeometricMean, 0)));
  // LogMean: 10·log10(mean 10^(x/10)) -- two frames at 30 dB and 40 dB: 10·log10((1000 + 10000) / 2).
  CHECK(std::abs(pool::pool_one(std::vector<double>{30.0, 40.0}, PoolingMethod::LogMean, 0) -
                 (10.0 * std::log10(5500.0))) < 1e-12);
  CHECK(std::abs(pool::pool_one(std::vector<double>{1.0, 3.0}, PoolingMethod::MinkowskiP4, 0) -
                 std::pow((1.0 + 81.0) / 2.0, 0.25)) < 1e-12);
  CHECK(std::isnan(pool::pool_one(v, PoolingMethod::PerScene, 0)));
  CHECK(std::isnan(pool::pool_one(std::vector<double>{}, PoolingMethod::Mean, 0)));
}

TEST_CASE("pooling: pool_result fills pooled_* and the requested PoolingResults", "[metrics][pool][fast]") {
  auto r = result_of({{10.0, 1.0}, {20.0, 2.0}, {30.0, 3.0}, {40.0, 4.0}, {50.0, 5.0}, {60.0, 6.0}});
  const std::vector<int32_t> cuts = {2, 5};
  const std::vector<double> scores = {12.5, 33.0};
  r.scenes = pool::scene_segments(cuts, scores, 0, 5);
  const std::vector<pool::PoolRequest> req = {
      {PoolingMethod::Max, 0.0F}, {PoolingMethod::Percentile, 50.0F}, {PoolingMethod::PerScene, 0.0F}};
  pool::pool_result(r, req);
  REQUIRE(r.pooled_mean == std::vector<double>{35.0, 3.5});
  REQUIRE(r.pooled_min == std::vector<double>{10.0, 1.0});
  REQUIRE((r.pooled_harmonic.size() == 2 && r.pooled_p1.size() == 2 && r.pooled_p5.size() == 2));
  REQUIRE(r.pooled_std.size() == 2);
  REQUIRE(r.pooling.size() == 2 + 3);  // Max, Percentile, then one PerScene row per scene
  CHECK(r.pooling[0]->method == PoolingMethod::Max);
  CHECK(r.pooling[0]->values == std::vector<double>{60.0, 6.0});
  CHECK(r.pooling[0]->scene_index == -1);
  CHECK(r.pooling[0]->frames_used == 6);
  CHECK(r.pooling[1]->percentile == 50.0F);
  CHECK(r.pooling[1]->values == std::vector<double>{35.0, 3.5});
  CHECK(r.pooling[2]->method == PoolingMethod::PerScene);
  CHECK(r.pooling[2]->scene_index == 0);
  CHECK(r.pooling[2]->values == std::vector<double>{15.0, 1.5});  // frames 0-1
  CHECK(r.pooling[2]->frames_used == 2);
  CHECK(r.pooling[3]->scene_index == 1);
  CHECK(r.pooling[3]->values == std::vector<double>{40.0, 4.0});  // frames 2-4
  CHECK(r.pooling[4]->values == std::vector<double>{60.0, 6.0});  // frame 5

  // The filled MetricsResult serialises (V-030: pooled_* have the length of frames[0].values).
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::MetricsResult::Pack(fbb, &r));
  flatbuffers::Verifier verifier(fbb.GetBufferPointer(), fbb.GetSize());
  CHECK(verifier.VerifyBuffer<ovt::fb::MetricsResult>(nullptr));
}

TEST_CASE("pooling: harmonic mean equals libvmaf's on the Netflix pair VMAF series", "[metrics][pool][fast]") {
  // Acceptance test 1 on the recorded series: the vmaf CLI golden of the Netflix pair pooled by OVT and by libvmaf's
  // vmaf_feature_score_pooled(), the function vmaf_score_pooled() returns through. Same accumulation order, so the
  // results are identical, well inside the 1e-9 of the acceptance test.
  const std::vector<double> series = netflix_vmaf_series();
  REQUIRE(series.size() == 48);
  ovt::fb::MetricsResultT r;
  r.frames.reserve(series.size());
  for (size_t i = 0; i < series.size(); ++i) {
    r.frames.push_back(frame_score(static_cast<int32_t>(i), {series[i]}));
  }
  const pool::PooledStats s = pool::pool_fixed(r.frames);
  CHECK(std::abs(s.harmonic[0] - libvmaf_pooled(series, VMAF_POOL_METHOD_HARMONIC_MEAN)) <= 1e-9);
  CHECK(s.harmonic[0] == libvmaf_pooled(series, VMAF_POOL_METHOD_HARMONIC_MEAN));
  CHECK(s.mean[0] == libvmaf_pooled(series, VMAF_POOL_METHOD_MEAN));
  CHECK(s.min[0] == libvmaf_pooled(series, VMAF_POOL_METHOD_MIN));
}

TEST_CASE("pooling: pooled_harmonic equals vmaf_score_pooled(HARMONIC_MEAN) on the Netflix pair",
          "[metrics][pool][golden][needs-corpus]") {
  // Acceptance test 1: libvmaf scores the Netflix pair with vmaf_v0.6.1; the per-frame scores (vmaf_score_at_index)
  // pooled by OVT equal vmaf_score_pooled(..., VMAF_POOL_METHOD_HARMONIC_MEAN, ...) within 1e-9.
  suite::Y4mReader ref(ovt::test::corpus_or_skip("netflix_src01_hrc00_576x324"));
  suite::Y4mReader dist(ovt::test::corpus_or_skip("netflix_src01_hrc01_576x324"));
  const uint32_t w = ref.width();
  const uint32_t h = ref.height();

  VmafConfiguration cfg{};
  cfg.log_level = VMAF_LOG_LEVEL_NONE;
  VmafContext* ctx = nullptr;
  REQUIRE(vmaf_init(&ctx, cfg) == 0);
  const std::unique_ptr<VmafContext, int (*)(VmafContext*)> ctx_guard(ctx, vmaf_close);
  VmafModelConfig model_cfg{};
  model_cfg.name = "vmaf";
  VmafModel* model = nullptr;
  REQUIRE(vmaf_model_load(&model, &model_cfg, "vmaf_v0.6.1") == 0);
  const std::unique_ptr<VmafModel, void (*)(VmafModel*)> model_guard(model, vmaf_model_destroy);
  REQUIRE(vmaf_use_features_from_model(ctx, model) == 0);

  suite::Picture rp(w, h, 8);
  suite::Picture dp(w, h, 8);
  auto to_vmaf = [&](const suite::Picture& p, VmafPicture& out) {
    REQUIRE(vmaf_picture_alloc(&out, VMAF_PIX_FMT_YUV420P, 8, w, h) == 0);
    for (size_t k = 0; k < 3; ++k) {
      const size_t pw = k == 0 ? w : (w + 1) / 2;
      const size_t ph = k == 0 ? h : (h + 1) / 2;
      for (size_t y = 0; y < ph; ++y) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
        std::memcpy(static_cast<uint8_t*>(out.data[k]) + (y * static_cast<size_t>(out.stride[k])),
                    p.buf.at(k).data() + (y * pw), pw);
      }
    }
  };
  unsigned n = 0;
  while (ref.next(rp)) {
    REQUIRE(dist.next(dp));
    VmafPicture vr{};
    VmafPicture vd{};
    to_vmaf(rp, vr);
    to_vmaf(dp, vd);
    REQUIRE(vmaf_read_pictures(ctx, &vr, &vd, n) == 0);
    ++n;
  }
  REQUIRE(n == 48);
  REQUIRE(vmaf_read_pictures(ctx, nullptr, nullptr, 0) == 0);

  ovt::fb::MetricsResultT r;
  for (unsigned i = 0; i < n; ++i) {
    double s = 0.0;
    REQUIRE(vmaf_score_at_index(ctx, model, &s, i) == 0);
    r.frames.push_back(frame_score(static_cast<int32_t>(i), {s}));
  }
  double want = 0.0;
  REQUIRE(vmaf_score_pooled(ctx, model, VMAF_POOL_METHOD_HARMONIC_MEAN, &want, 0, n - 1) == 0);
  pool::pool_result(r);
  REQUIRE(r.pooled_harmonic.size() == 1);
  CHECK(std::abs(r.pooled_harmonic[0] - want) <= 1e-9);
}

TEST_CASE("grouping: rows per frame type, temporal layer and scene", "[metrics][pool][fast]") {
  // A StreamIndex in decode order I0 P3 B1 B2 (display order I P/B...) with temporal ids 0 2 1 2 and one hidden frame.
  flatbuffers::FlatBufferBuilder fbb;
  std::vector<flatbuffers::Offset<ovt::fb::FrameInfo>> infos;
  struct In {
    int32_t decode;
    int32_t display;
    ovt::fb::FrameType type;
    uint8_t tid;
  };
  for (const In& in : {In{0, 0, ovt::fb::FrameType::I, 0}, In{1, 3, ovt::fb::FrameType::P, 0},
                       In{2, 1, ovt::fb::FrameType::B, 1}, In{3, 2, ovt::fb::FrameType::B, 2},
                       In{4, -1, ovt::fb::FrameType::P, 0}, In{5, 4, ovt::fb::FrameType::Unknown, 2}}) {
    ovt::fb::FrameInfoBuilder b(fbb);
    const ovt::fb::FrameId id(in.decode, in.display);
    b.add_id(&id);
    b.add_type(in.type);
    b.add_temporal_id(in.tid);
    infos.push_back(b.Finish());
  }
  const auto frames = fbb.CreateVector(infos);
  ovt::fb::StreamIndexBuilder sb(fbb);
  sb.add_frames(frames);
  fbb.Finish(sb.Finish());
  const auto* index = flatbuffers::GetRoot<ovt::fb::StreamIndex>(fbb.GetBufferPointer());
  const std::vector<pool::FrameTag> tags = pool::frame_tags(*index);
  REQUIRE(tags.size() == 5);  // the hidden frame has no display index
  CHECK(tags[1].display_index == 1);
  CHECK(tags[1].type == ovt::fb::FrameType::B);

  // Scores per display index 0..4; display 5 has no tag.
  auto r = result_of({{10.0}, {20.0}, {30.0}, {40.0}, {50.0}, {60.0}});
  r.frames[2]->values[0] = kNaN;
  const std::vector<int32_t> cuts = {3};
  const std::vector<double> scores = {42.0};
  const auto scenes = pool::scene_segments(cuts, scores, 0, 5);

  const auto groups =
      pool::pooling_groups(r, 7, tags, scenes, pool::kGroupByType | pool::kGroupByTid | pool::kGroupByScene);
  std::vector<std::string> keys;
  for (const auto& g : groups) {
    keys.push_back(g->key);
    CHECK(g->result_index == 7);
  }
  CHECK(keys ==
        std::vector<std::string>{"type:I", "type:P", "type:B", "tid:0", "tid:1", "tid:2", "scene:0", "scene:1"});
  CHECK(groups[0]->pooled_mean == std::vector<double>{10.0});
  CHECK(groups[1]->pooled_mean == std::vector<double>{40.0});
  CHECK(groups[2]->pooled_mean == std::vector<double>{20.0});  // display 1 and 2, the NaN of display 2 left out
  CHECK(groups[2]->frame_count == 1);
  CHECK(groups[3]->pooled_mean == std::vector<double>{25.0});  // tid 0: display 0 and 3
  CHECK(groups[5]->pooled_mean == std::vector<double>{50.0});  // tid 2: display 2 (NaN) and 4 (Unknown type)
  CHECK(groups[6]->pooled_mean == std::vector<double>{15.0});  // scene 0: display 0..2
  CHECK(groups[7]->pooled_mean == std::vector<double>{50.0});  // scene 1: display 3..5
  CHECK(groups[7]->frame_count == 3);
  CHECK(groups[7]->pooled_p5.size() == 1);

  CHECK(pool::pooling_groups(r, 0, tags, scenes, pool::kGroupByTid).size() == 3);
  CHECK(pool::pooling_groups(r, 0, {}, scenes, pool::kGroupByType).empty());
}
