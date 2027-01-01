// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.321a: the MetricJob run states (chapter 9 §9.2.3) on real coded files. The pair is
// core/tests/data/metrics_job/{ref,dist}_h264.mp4 (two H.264 encodes of one 160x96, 30-frame source with B-frames,
// made by make_metrics_job_fixtures.sh there) and its FFmpeg `psnr` oracle
// core/tests/metrics/golden/metrics_job_h264_pair.ffpsnr.json. Both are committed, so every test here runs in the
// fast lane on every platform with no corpus.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <nlohmann/json.hpp>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "index/source_hash.h"
#include "metrics/host/align_inputs.h"
#include "metrics/host/chunked_scoring.h"
#include "metrics/host/coded_frame_source.h"
#include "metrics/host/map_store.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/planes_for_frame.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/host/score_loop.h"
#include "metrics/host/sequence_combine.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/normalize/normalization_config.h"
#include "metrics/normalize/pipeline.h"
#include "metrics/vmaf/vmaf_host.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/jobs.hpp"
#include "ovt/jobs.h"
#include "ovt_metrics_generated.h"

namespace {

using ovt::metrics::JobEvent;
using ovt::metrics::JobSpec;
using ovt::metrics::JobState;
using ovt::metrics::MetricJob;
using ovt::metrics::PictureView;
using ovt::metrics::PluginRegistry;

constexpr uint32_t kFrames = 30;

std::string fixture(const char* name) {
  return (std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/metrics_job" / name).string();
}

PluginRegistry::Options no_files() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string();
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

// The in-tree kernels only: no plugin directory is scanned.
struct Fixture {
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_files()};
  std::vector<JobEvent> events;
  Fixture() { ovt::metrics::register_builtin_kernels(registry); }
  std::unique_ptr<MetricJob> make(const JobSpec& spec) {
    return MetricJob::create(spec, pool, [this](const JobEvent& e) { events.push_back(e); }, registry);
  }
};

JobSpec pair_spec(const char* metric) {
  JobSpec spec;
  spec.ref_path = fixture("ref_h264.mp4");
  spec.dist_path = fixture("dist_h264.mp4");
  spec.metrics.push_back({metric, "{}"});
  return spec;
}

// The cropped CodeValue planes of a decoded picture, as a metric reads them when no conversion is needed.
ovt_MetricPlanes planes_of(const PictureView& v) {
  ovt_MetricPlanes p{};
  p.struct_size = sizeof(p);
  p.planes = v.planes();
  for (uint8_t i = 0; i < p.planes; ++i) {
    p.data[i] = v.data.at(i);
    p.stride_bytes[i] = static_cast<int32_t>(v.stride.at(i));
    p.width[i] = v.plane_w.at(i);
    p.height[i] = v.plane_h.at(i);
  }
  p.bit_depth = v.bit_depth;
  p.sample_bytes = v.sample_bytes;
  p.sample_format = OVT_METRIC_SAMPLE_UINT;
  p.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
  p.color = v.color;
  return p;
}

double golden_value(const nlohmann::json& v) {
  return v.is_string() ? std::numeric_limits<double>::infinity() : v.get<double>();
}

double round2(double v) {
  return std::round(v * 100.0) / 100.0;
}

}  // namespace

// WI-3.321 acceptance test 1 (Spec rc123 (#1389): the ruling's corpus pair is this committed coded pair, so that
// the test runs in every CI lane).
TEST_CASE("WI-3.321 AT1: PSNR of a coded pair through MetricJob equals the kernel and the FFmpeg oracle",
          "[metrics][job][run][fast]") {
  Fixture f;
  auto job = f.make(pair_spec("psnr"));
  REQUIRE(job->run(nullptr) == OVT_OK);
  REQUIRE(job->state() == JobState::Done);
  REQUIRE(job->results().size() == 1);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == kFrames);
  CHECK(r.frames_total == kFrames);
  CHECK(r.frames_scored == kFrames);
  CHECK(r.engine == "ovt-kernels 1.0");
  CHECK(r.schema_version == 1);
  REQUIRE(r.descriptor);
  CHECK(r.descriptor->id == "psnr");
  // The two source hashes are the §6.2.8 source_hash of each file (the StreamIndex and cache key value).
  const auto hash_of = [](const std::string& path) {
    const std::array<uint8_t, 32> h = ovt::index::source_hash(*ovt::io::RandomAccessFile::open(path));
    return std::vector<uint8_t>(h.begin(), h.end());
  };
  CHECK(r.reference_source_hash == hash_of(fixture("ref_h264.mp4")));
  CHECK(r.distorted_source_hash == hash_of(fixture("dist_h264.mp4")));
  CHECK(r.reference_source_hash != r.distorted_source_hash);
  // MetricsResult.normalization_config: the structured form of `normalization` (#1435).
  REQUIRE(r.normalization_config);
  const ovt::fb::NormalizationConfigT& nc = *r.normalization_config;
  const nlohmann::json applied = nlohmann::json::parse(r.normalization).at("applied");
  CHECK(nc.domain == ovt::fb::WorkingDomain::CodeValue);
  CHECK(nc.scale_filter == ovt::fb::ScaleFilter::Bicubic);
  CHECK(nc.scale_which == 0);
  CHECK(nc.target_width == 0);
  CHECK(nc.bit_depth_policy == ovt::fb::BitDepthPolicy::PromoteToReference);
  CHECK(nc.bit_depth_out == 8);
  CHECK(nc.chroma_format_out == 1);
  REQUIRE(nc.crop_reference);
  CHECK(nc.crop_reference->x() == applied.at("ref").at("crop").at("x").get<int>());
  CHECK(nc.crop_reference->w() == applied.at("ref").at("crop").at("w").get<int>());
  CHECK(nc.crop_reference->h() == applied.at("ref").at("crop").at("h").get<int>());
  REQUIRE(nc.crop_distorted);
  CHECK(nc.primaries_out == applied.at("ref").at("primaries").get<int>());
  CHECK(nc.transfer_out == applied.at("ref").at("transfer").get<int>());
  CHECK(nc.matrix_out == applied.at("ref").at("matrix").get<int>());
  CHECK(nc.alignment == ovt::fb::AlignmentMode::AutoPsnrSearch);
  CHECK(nc.alignment_search_range == 30);
  CHECK(nc.frame_range_start == 0);
  CHECK(nc.frame_range_end == -1);
  CHECK(nc.frame_step == 1);
  CHECK_FALSE(nc.dither);
  CHECK(nc.peak_luminance_nits == 10000.0F);  // the schema default: no absolute-light domain
  CHECK_FALSE(nc.zimg_version.empty());
  CHECK(nc.engine_options_json == "{}");
  REQUIRE(nc.reference_color.size() == 44);
  REQUIRE(nc.distorted_color.size() == 44);
  CHECK(nc.reference_color[0] == 44);  // struct_size, little-endian

  // The same pictures scored by the WI-3.306 kernel directly: bit-identical values.
  auto ref = ovt::metrics::open_coded_frame_source(fixture("ref_h264.mp4"), -1, nullptr);
  auto dist = ovt::metrics::open_coded_frame_source(fixture("dist_h264.mp4"), -1, nullptr);
  REQUIRE(ref);
  REQUIRE(dist);
  const ovt_MetricApi* api = ovt::metrics::psnr_metric_api();
  ovt_Metric* m = nullptr;
  REQUIRE(api->create("{}", &m) == OVT_OK);

  std::ifstream golden_file(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "metrics_job_h264_pair.ffpsnr.json");
  const auto golden = nlohmann::json::parse(golden_file);
  REQUIRE(golden.at("frames").size() == kFrames);
  bool decode_order_differs = false;
  for (uint32_t i = 0; i < kFrames; ++i) {
    INFO("frame " << i);
    const ovt::fb::FrameScoreT& s = *r.frames.at(i);
    REQUIRE(s.frame);
    CHECK(s.frame->display_index() == static_cast<int32_t>(i));
    decode_order_differs = decode_order_differs || s.frame->decode_index() != static_cast<int32_t>(i);
    auto rp = ref.value()->picture(i);
    auto dp = dist.value()->picture(i);
    REQUIRE(rp);
    REQUIRE(dp);
    auto rc = ovt::metrics::crop_picture(rp.value().view, true, std::nullopt);
    auto dc = ovt::metrics::crop_picture(dp.value().view, true, std::nullopt);
    REQUIRE(rc);
    REQUIRE(dc);
    const ovt_MetricPlanes rpl = planes_of(rc.value());
    const ovt_MetricPlanes dpl = planes_of(dc.value());
    ovt_Buffer out{nullptr, 0};
    REQUIRE(api->score(m, &rpl, &dpl, dp.value().id, &out) == OVT_OK);
    auto direct = ovt::metrics::copy_frame_score(out);
    REQUIRE(direct);
    REQUIRE(direct.value());
    CHECK(s.values == direct.value()->values);

    // FFmpeg prints two decimals (tests/oracles/run_ffmpeg_psnr.py); psnr = [y, u, v, jvet, ffmpeg_avg, mse_y..v].
    const auto& g = golden.at("frames").at(i).at("ffmpeg");
    REQUIRE(s.values.size() == 8);
    CHECK(round2(s.values[0]) == golden_value(g.at("psnr_y")));
    CHECK(round2(s.values[1]) == golden_value(g.at("psnr_u")));
    CHECK(round2(s.values[2]) == golden_value(g.at("psnr_v")));
    CHECK(round2(s.values[4]) == golden_value(g.at("psnr_avg")));
    CHECK(round2(s.values[5]) == golden_value(g.at("mse_y")));
    CHECK(round2(s.values[6]) == golden_value(g.at("mse_u")));
    CHECK(round2(s.values[7]) == golden_value(g.at("mse_v")));
  }
  api->destroy(m);
  CHECK(decode_order_differs);  // the fixture has B-frames: frames are scored in display order

  // Pooling (§9.8.1) over the per-frame values, and the sequence-level APSNR of finish() (§9.2.2 rule 3).
  REQUIRE(r.pooled_mean.size() == 8);
  double sum = 0.0;
  for (const auto& s : r.frames) {
    sum += s->values[0];
  }
  CHECK(std::fabs(r.pooled_mean[0] - sum / kFrames) <= 1e-12);
  REQUIRE(r.sequence);
  CHECK(r.sequence->values.size() == 4);

  // The normalisation echo: the default (auto) alignment ran and found the offset 0. testsrc2 moves slowly, so
  // neighbouring offsets score almost as well and §9.3.1 step 6 may call the match low-confidence (VQ-ALIGN-0001).
  const auto norm = nlohmann::json::parse(r.normalization);
  const std::string status = norm.at("alignment").at("status").get<std::string>();
  CHECK((status == "ok" || status == "low_confidence"));
  CHECK(norm.at("alignment").at("offset_frames") == 0);
  CHECK(norm.at("temporal").at("offset_frames") == 0);
  CHECK(norm.contains("applied"));
  CHECK(r.alignment_offset_frames == 0);
  CHECK(r.alignment_confidence == job->alignment().confidence);
  CHECK(job->alignment().paired_frames == kFrames);
  const bool warned =
      std::any_of(r.diagnostics.begin(), r.diagnostics.end(), [](const auto& d) { return d->code == "VQ-ALIGN-0001"; });
  CHECK(warned == (status == "low_confidence"));

  // Every state was visited once, Scoring reported progress for every pair.
  std::vector<JobState> states;
  uint32_t last_done = 0;
  for (const JobEvent& e : f.events) {
    if (states.empty() || states.back() != e.state) {
      states.push_back(e.state);
    }
    if (e.state == JobState::Scoring && e.frames_total > 0) {
      CHECK(e.frames_total == kFrames);
      CHECK(e.frames_done == last_done + 1);
      last_done = e.frames_done;
    }
  }
  CHECK(states == std::vector<JobState>{JobState::Probing, JobState::Aligning, JobState::Scoring, JobState::Pooling,
                                        JobState::Done});
  CHECK(last_done == kFrames);
}

// #1537: an Annex B H.264 stream without VUI timing gets the index's 1/1 frame-count base (§6.2.6, SYN-GEN-0104).
// That base is not a rate: the source must say its rate is assumed rather than report 1 fps.
TEST_CASE("Coded source: an Annex B stream in the index's frame-count time base has an assumed 25 fps (#1537)",
          "[metrics][job][fast]") {
  auto annexb = ovt::metrics::open_coded_frame_source(fixture("dist_h264_notiming.264"), -1, nullptr);
  REQUIRE(annexb);
  const ovt::metrics::FrameSourceInfo& info = annexb.value()->info();
  CHECK(info.rate_assumed);
  CHECK(info.frame_count == kFrames);
  CHECK(static_cast<double>(info.fps_num) / info.fps_den == Catch::Approx(25.0));
  auto t = annexb.value()->timing();
  REQUIRE(t);
  REQUIRE(t.value().pts_seconds.size() == kFrames);
  for (size_t k = 0; k < kFrames; ++k) {
    CAPTURE(k);
    CHECK(t.value().pts_seconds[k] == Catch::Approx(static_cast<double>(k) / 25.0));
  }
  // The same frames in MP4 carry container timing, which is real.
  auto mp4 = ovt::metrics::open_coded_frame_source(fixture("dist_h264.mp4"), -1, nullptr);
  REQUIRE(mp4);
  CHECK_FALSE(mp4.value()->info().rate_assumed);
}

TEST_CASE("MetricJob pairs an MP4 reference with the same frames as Annex B by index (#1537)",
          "[metrics][job][run][fast]") {
  Fixture f;
  auto mp4 = f.make(pair_spec("psnr"));
  REQUIRE(mp4->run(nullptr) == OVT_OK);
  JobSpec spec = pair_spec("psnr");
  spec.dist_path = fixture("dist_h264_notiming.264");
  Fixture g;
  auto annexb = g.make(spec);
  REQUIRE(annexb->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& a = mp4->results().front();
  const ovt::fb::MetricsResultT& b = annexb->results().front();
  REQUIRE(b.frames.size() == kFrames);  // timed at 1 fps against 25 fps, timestamp matching paired only 2 frames
  CHECK(b.frames_total == kFrames);
  for (size_t k = 0; k < kFrames; ++k) {
    CAPTURE(k);
    CHECK(b.frames[k]->frame->display_index() == static_cast<int32_t>(k));
    CHECK(b.frames[k]->values == a.frames[k]->values);
  }
}

TEST_CASE("MetricJob honours frames, subsample and a fixed offset", "[metrics][job][run][fast]") {
  Fixture f;
  JobSpec spec = pair_spec("psnr");
  spec.frame_begin = 4;
  spec.frame_end = 20;
  spec.subsample = 3;
  spec.normalization_json = R"({"temporal":{"mode":"fixed","offset_frames":2}})";
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  // dist i <-> ref i + 2 (D9); reference frames 4..19 in range, every third pair kept: ref 4, 7, 10, 13, 16, 19.
  REQUIRE(r.frames.size() == 6);
  for (size_t k = 0; k < r.frames.size(); ++k) {
    CHECK(r.frames[k]->frame->display_index() == static_cast<int32_t>(2 + 3 * k));
  }
  CHECK(r.frames_total == 6);  // pairs planned after range and subsample (#1394 point 5b)
  CHECK(nlohmann::json::parse(r.normalization).at("applied").at("subsample") == 3);
  CHECK(r.alignment_offset_frames == 2);
  CHECK(job->alignment().status == "fixed");
  // The structured form says the same (#1435 points 3 and 4): [4, 20) is 4..19 inclusive, every third pair.
  REQUIRE(r.normalization_config);
  CHECK(r.normalization_config->alignment == ovt::fb::AlignmentMode::FixedOffset);
  CHECK(r.normalization_config->alignment_offset_frames == 2);
  CHECK(r.normalization_config->alignment_search_range == 0);
  CHECK(r.normalization_config->frame_range_start == 4);
  CHECK(r.normalization_config->frame_range_end == 19);
  CHECK(r.normalization_config->frame_step == 3);
  // ref 30 frames, dist 30 + offset 2: two reference frames have no partner (VQ-ALIGN-0003).
  REQUIRE(r.diagnostics.size() == 1);
  CHECK(r.diagnostics.front()->code == "VQ-ALIGN-0003");
}

JobSpec long_spec(const char* dist, const char* normalization) {
  JobSpec spec;
  spec.ref_path = fixture("long_ref_h264.mp4");
  spec.dist_path = fixture(dist);
  spec.metrics.push_back({"psnr", "{}"});
  spec.normalization_json = normalization;
  return spec;
}

bool has_code(const ovt::fb::MetricsResultT& r, const std::string& code) {
  return std::any_of(r.diagnostics.begin(), r.diagnostics.end(), [&](const auto& d) { return d->code == code; });
}

double mean_y(const ovt::fb::MetricsResultT& r) {
  double sum = 0.0;
  for (const auto& fs : r.frames) {
    sum += fs->values.front();
  }
  return r.frames.empty() ? 0.0 : sum / static_cast<double>(r.frames.size());
}

TEST_CASE("WI-3.321b: auto temporal alignment finds a 7-frame lead drop and pairs by it", "[metrics][job][run][fast]") {
  Fixture f;
  auto job = f.make(long_spec("long_drop7_h264.mp4", "{}"));
  REQUIRE(job->run(nullptr) == OVT_OK);
  CHECK(job->alignment().offset_frames == 7);  // D9: dist frame i <-> ref frame i + 7
  CHECK(job->alignment().status == "ok");
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == 89);  // every distorted frame has a partner; ref 0..6 are skipped
  CHECK(r.frames.front()->frame->display_index() == 0);
  CHECK(r.alignment_offset_frames == 7);
  CHECK(has_code(r, "VQ-ALIGN-0004"));
  CHECK(nlohmann::json::parse(r.normalization).at("temporal").at("offset_frames") == 7);
  CHECK(mean_y(r) > 30.0);  // aligned pairs of one source at QP 20 / 30
}

TEST_CASE("WI-3.321b: realign_per_gop follows three inserted frames from the next reference RAP",
          "[metrics][job][run][fast]") {
  Fixture f;
  auto job = f.make(long_spec("long_dup3_h264.mp4", R"({"temporal":{"realign_per_gop":true}})"));
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::metrics::AlignmentReport& a = job->alignment();
  CHECK(a.offset_frames == 0);
  REQUIRE(a.segments.size() >= 2);
  CHECK(a.segments.front() == std::pair<int, int>{0, 0});
  CHECK(std::find(a.segments.begin(), a.segments.end(), std::pair<int, int>{48, -3}) != a.segments.end());
  const ovt::fb::MetricsResultT& r = job->results().front();
  // ref 0..47 <-> dist 0..47 (offset 0), ref 48..92 <-> dist 51..95 (offset -3); dist 48..50 have no partner.
  // (Dist 46 and 47 repeat source frames 43 and 44: the GOP before the RAP keeps offset 0, by design of step 7.)
  REQUIRE(r.frames.size() == 93);
  CHECK(r.frames[47]->frame->display_index() == 47);
  CHECK(r.frames[48]->frame->display_index() == 51);
  CHECK(mean_y(r) > 30.0);
}

TEST_CASE("WI-3.321b: spatial search finds a 2-sample shift and crop detection reports the letterbox",
          "[metrics][job][run][fast]") {
  const auto run = [](const char* cfg) {
    Fixture f;
    JobSpec spec;
    spec.ref_path = fixture("lb_ref_h264.mp4");
    spec.dist_path = fixture("lb_shift2_h264.mp4");
    spec.metrics.push_back({"psnr", "{}"});
    spec.normalization_json = cfg;
    auto job = f.make(spec);
    REQUIRE(job->run(nullptr) == OVT_OK);
    return std::make_pair(job->alignment(), job->results().front());
  };
  const auto [plain, plain_r] = run(R"({"temporal":{"mode":"fixed"}})");
  const auto [found, found_r] =
      run(R"({"temporal":{"mode":"fixed"},"spatial":{"mode":"search"},"crop":{"auto_detect":true}})");
  CHECK(found.shift_x == 2);  // dist(x + 2, y) matches ref(x, y)
  CHECK(found.shift_y == 0);
  CHECK(has_code(found_r, "VQ-ALIGN-0002"));
  CHECK(mean_y(found_r) > mean_y(plain_r) + 5.0);
  // Letterbox rows 0..15 and 80..95 on both; the distorted picture also has two black columns on the left.
  CHECK(found.ref_crop_detected.x == 0);
  CHECK(found.ref_crop_detected.y == 16);
  CHECK(found.ref_crop_detected.w == 160);
  CHECK(found.ref_crop_detected.h == 64);
  CHECK(found.dist_crop_detected.x == 2);
  CHECK(found.dist_crop_detected.w == 158);
  // Reported only: without auto_apply the configuration keeps no crop rectangle.
  CHECK_FALSE(nlohmann::json::parse(found_r.normalization).at("crop").at("ref").is_object());

  const auto [applied, applied_r] =
      run(R"({"temporal":{"mode":"fixed"},"crop":{"auto_detect":true,"auto_apply":true}})");
  const nlohmann::json crop = nlohmann::json::parse(applied_r.normalization).at("crop");
  CHECK(crop.at("ref") == nlohmann::json{{"h", 64}, {"w", 160}, {"x", 0}, {"y", 16}});
  CHECK(crop.at("dist") == nlohmann::json{{"h", 64}, {"w", 158}, {"x", 2}, {"y", 16}});
  // Spec rc126 (#1444): the two windows now differ, so Scoring rescales the distorted picture, and the job says so.
  const auto it = std::find_if(applied_r.diagnostics.begin(), applied_r.diagnostics.end(),
                               [](const auto& d) { return d->code == "VQ-ALIGN-0005"; });
  REQUIRE(it != applied_r.diagnostics.end());
  const ovt::fb::DiagnosticT* rescaled = it->get();
  CHECK(rescaled->severity == ovt::fb::Severity::Warning);
  CHECK(rescaled->message ==
        "auto-applied crops differ in size: reference 160x64, distorted 158x64; the distorted picture is rescaled to "
        "the reference");
  CHECK_FALSE(has_code(found_r, "VQ-ALIGN-0005"));  // detected but not applied: nothing is rescaled
}

TEST_CASE("WI-3.321c: auto-applied crops of the same size raise no rescale warning", "[metrics][job][run][fast]") {
  Fixture f;
  JobSpec spec;
  spec.ref_path = fixture("lb_ref_h264.mp4");
  spec.dist_path = fixture("lb_ref_h264.mp4");
  spec.metrics.push_back({"psnr", "{}"});
  spec.normalization_json = R"({"temporal":{"mode":"fixed"},"crop":{"auto_detect":true,"auto_apply":true}})";
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  const nlohmann::json crop = nlohmann::json::parse(r.normalization).at("crop");
  CHECK(crop.at("ref") == crop.at("dist"));
  CHECK_FALSE(has_code(r, "VQ-ALIGN-0005"));
}

TEST_CASE("pair_by_segments applies per-segment offsets and a drift one-to-one", "[metrics][job][fast]") {
  ovt::metrics::AlignmentReport rep;
  rep.offset_frames = 0;
  rep.segments = {{0, 0}, {10, -3}};
  const auto seg = ovt::metrics::pair_by_segments(20, 20, rep);
  // ref 0..9 <-> dist 0..9, then ref 10..16 <-> dist 13..19.
  REQUIRE(seg.size() == 17);
  CHECK(seg[9] == std::pair<uint32_t, uint32_t>{9, 9});
  CHECK(seg[10] == std::pair<uint32_t, uint32_t>{10, 13});
  CHECK(rep.paired_frames == 17);
  CHECK(rep.skipped_ref_frames == 3);
  CHECK(rep.skipped_dist_frames == 3);

  ovt::metrics::AlignmentReport drift;
  drift.offset_frames = 2;
  drift.drift_per_1000 = 1.0;
  const auto d = ovt::metrics::pair_by_segments(3000, 3000, drift);
  // ref r <-> dist round((r - 2) / 1.001): one-to-one, ascending.
  CHECK(d.front() == std::pair<uint32_t, uint32_t>{2, 0});
  CHECK(d.back() == std::pair<uint32_t, uint32_t>{2999, 2994});  // round(2997 / 1.001) = round(2994.006)
  for (size_t k = 1; k < d.size(); ++k) {
    CHECK(d[k].first > d[k - 1].first);
    CHECK(d[k].second > d[k - 1].second);
  }
}

TEST_CASE("MetricJob fails in Probing when an input cannot be opened", "[metrics][job][run][fast]") {
  Fixture f;
  JobSpec spec = pair_spec("psnr");
  spec.ref_path = fixture("missing.mp4");
  auto job = f.make(spec);
  CHECK(job->run(nullptr) != OVT_OK);
  CHECK(job->state() == JobState::Failed);
  CHECK(f.events.back().message.find("reference input") != std::string::npos);
  CHECK(f.events.back().message.find("missing.mp4") != std::string::npos);
}

// A temporary raw / Y4M input, removed at scope end; the name is unique per process and call (#1175).
class TempInput {
 public:
  TempInput(const std::string& ext, const std::vector<uint8_t>& bytes) {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("ovt_metric_job_" + std::to_string(std::random_device{}()) + "_" + std::to_string(++counter) + ext);
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  TempInput(const TempInput&) = delete;
  TempInput& operator=(const TempInput&) = delete;
  TempInput(TempInput&&) = delete;
  TempInput& operator=(TempInput&&) = delete;
  ~TempInput() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

// `frames` 16x16 4:2:0 frames; frame k holds `base + k` in every luma sample and 128 in chroma; with `wide`, 2-byte
// little-endian samples (yuv420p10le) and `luma` overriding the luma value.
std::vector<uint8_t> yuv420(uint32_t frames, uint32_t base, bool wide = false, int luma = -1) {
  std::vector<uint8_t> out;
  const auto put = [&](uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    if (wide) {
      out.push_back(static_cast<uint8_t>(v >> 8U));
    }
  };
  for (uint32_t k = 0; k < frames; ++k) {
    for (int i = 0; i < 256; ++i) {
      put(luma >= 0 ? static_cast<uint32_t>(luma) : base + k + static_cast<uint32_t>(i % 3));
    }
    for (int i = 0; i < 128; ++i) {
      put(wide ? 512U : 128U);
    }
  }
  return out;
}

const ovt::fb::DiagnosticT* find_code(const ovt::fb::MetricsResultT& r, const std::string& code) {
  for (const auto& d : r.diagnostics) {
    if (d->code == code) {
      return d.get();
    }
  }
  return nullptr;
}

TEST_CASE("WI-3.321b: raw and Y4M inputs are scored and say when their frame rate is assumed",
          "[metrics][job][run][fast]") {
  const TempInput ref(".yuv", yuv420(4, 60));
  std::vector<uint8_t> y4m_bytes;
  const std::string header = "YUV4MPEG2 W16 H16 C420jpeg\n";  // no F tag
  y4m_bytes.insert(y4m_bytes.end(), header.begin(), header.end());
  const std::vector<uint8_t> frames = yuv420(4, 62);
  for (std::ptrdiff_t k = 0; k < 4; ++k) {
    const std::string tag = "FRAME\n";
    y4m_bytes.insert(y4m_bytes.end(), tag.begin(), tag.end());
    y4m_bytes.insert(y4m_bytes.end(), frames.begin() + (k * 384), frames.begin() + ((k + 1) * 384));
  }
  const TempInput dist(".y4m", y4m_bytes);
  Fixture f;
  JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = "16x16:yuv420p";
  spec.dist_path = dist.path();
  spec.metrics.push_back({"psnr", "{}"});
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == 4);
  // Luma differs by 2 everywhere: MSE 4, PSNR = 10·log10(255² / 4).
  CHECK(r.frames.front()->values.front() == Catch::Approx(10.0 * std::log10(255.0 * 255.0 / 4.0)).epsilon(1e-12));
  const ovt::fb::DiagnosticT* raw = find_code(r, "CNT-RAW-0004");
  REQUIRE(raw != nullptr);
  CHECK(raw->severity == ovt::fb::Severity::Info);
  CHECK(raw->message.find("reference input") != std::string::npos);
  const ovt::fb::DiagnosticT* y4m = find_code(r, "CNT-Y4M-0001");
  REQUIRE(y4m != nullptr);
  CHECK(y4m->message.find("distorted input") != std::string::npos);
  CHECK(find_code(r, "CNT-RAW-0003") == nullptr);
}

TEST_CASE("WI-3.321b: clamped raw samples are reported once per input", "[metrics][job][run][fast]") {
  const TempInput ref(".yuv", yuv420(3, 400, true));
  const TempInput dist(".yuv", yuv420(3, 0, true, 0xFFFF));  // every luma sample above 1023
  Fixture f;
  JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = "16x16:yuv420p10le:25";
  spec.dist_path = dist.path();
  spec.dist_raw_format = "16x16:yuv420p10le:25";
  spec.metrics.push_back({"psnr", "{}"});
  spec.threads = 1;
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  CHECK(std::count_if(r.diagnostics.begin(), r.diagnostics.end(),
                      [](const auto& d) { return d->code == "CNT-RAW-0003"; }) == 1);
  const ovt::fb::DiagnosticT* clamp = find_code(r, "CNT-RAW-0003");
  REQUIRE(clamp != nullptr);
  CHECK(clamp->severity == ovt::fb::Severity::Warning);
  CHECK(clamp->message.find("distorted input: 768 samples above 2^10-1") != std::string::npos);  // 3 x 256
  CHECK(find_code(r, "CNT-RAW-0004") == nullptr);  // the format string gives the rate
  // threads = 1 asks for nothing the single pass does not do: the Scoring event carries no note.
  for (const JobEvent& e : f.events) {
    if (e.state == JobState::Scoring && e.frames_done == 0) {
      CHECK(e.message.empty());
    }
  }
}

TEST_CASE("WI-3.321b: scenes are detected once on the reference, also across subsampled frames",
          "[metrics][job][run][fast]") {
  // Frames 0..4 around luma 60, frames 5..9 around luma 200: scdet cuts at 5 (§9.8.2).
  std::vector<uint8_t> bytes = yuv420(5, 60);
  const std::vector<uint8_t> second = yuv420(5, 200);
  bytes.insert(bytes.end(), second.begin(), second.end());
  const TempInput ref(".yuv", bytes);
  const TempInput dist(".yuv", bytes);
  for (const int subsample : {1, 4}) {
    INFO("subsample " << subsample);
    Fixture f;
    JobSpec spec;
    spec.ref_path = ref.path();
    spec.ref_raw_format = "16x16:yuv420p:25";
    spec.dist_path = dist.path();
    spec.dist_raw_format = "16x16:yuv420p:25";
    spec.metrics.push_back({"psnr", "{}"});
    spec.subsample = subsample;  // 4: pairs 0, 4, 8; the detector still sees frames 0..8
    auto job = f.make(spec);
    REQUIRE(job->run(nullptr) == OVT_OK);
    const ovt::fb::MetricsResultT& r = job->results().front();
    REQUIRE(r.scenes.size() == 2);
    CHECK(r.scenes[0]->first_display_index == 0);
    CHECK(r.scenes[0]->last_display_index == 4);
    CHECK(r.scenes[1]->first_display_index == 5);
    CHECK(r.scenes[1]->last_display_index == (subsample == 1 ? 9 : 8));
    CHECK(r.scenes[1]->boundary_score >= 10.0F);
    CHECK(r.scenes[1]->method == "ffmpeg-scdet");
  }
}

// `frames` 32x32 4:2:0 8-bit frames of deterministic noise (a 32-bit LCG seeded with `seed`), with a level change
// every 97 frames so that scdet finds cuts, also across the 240-pair chunk boundaries.
std::vector<uint8_t> noise420(uint32_t frames, uint32_t seed, uint32_t amplitude, size_t frame_bytes = 1536) {
  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(frames) * frame_bytes);
  uint32_t x = seed;
  for (uint32_t k = 0; k < frames; ++k) {
    const uint32_t level = 40 + ((k / 97) % 3) * 70;
    for (size_t i = 0; i < frame_bytes; ++i) {
      x = (x * 1664525U) + 1013904223U;
      out.push_back(static_cast<uint8_t>(level + ((x >> 24U) % amplitude)));
    }
  }
  return out;
}

struct ChunkedPair {
  TempInput ref{".yuv", noise420(500, 1, 40)};
  TempInput dist{".yuv", noise420(500, 1, 52)};
};

JobSpec chunked_spec(const ChunkedPair& p, int threads) {
  JobSpec spec;
  spec.ref_path = p.ref.path();
  spec.ref_raw_format = "32x32:yuv420p:25";
  spec.dist_path = p.dist.path();
  spec.dist_raw_format = "32x32:yuv420p:25";
  spec.metrics.push_back({"psnr", R"({"map_block":16})"});
  spec.metrics.push_back({"ssim", "{}"});
  spec.metrics.push_back({"identity", "{}"});
  spec.metrics.push_back({"si_ti", "{}"});
  spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
  spec.threads = threads;
  return spec;
}

void check_same(const std::vector<double>& a, const std::vector<double>& b) {
  REQUIRE(a.size() == b.size());
  for (size_t v = 0; v < a.size(); ++v) {
    CAPTURE(v);
    if (std::isnan(a[v])) {
      CHECK(std::isnan(b[v]));
    } else {
      CHECK(a[v] == b[v]);  // bit-identical (§0.7.5)
    }
  }
}

void check_same(const ovt::fb::FrameScoreT& a, const ovt::fb::FrameScoreT& b, bool map_ids = true) {
  check_same(a.values, b.values);
  REQUIRE((a.ref_frame == nullptr) == (b.ref_frame == nullptr));
  if (a.ref_frame) {
    CHECK(a.ref_frame->decode_index() == b.ref_frame->decode_index());
    CHECK(a.ref_frame->display_index() == b.ref_frame->display_index());
  }
  if (map_ids) {
    CHECK(a.map_blob_id == b.map_blob_id);
  }
}

TEST_CASE("plan_chunks cuts ceil(pairs / 240) chunks and widens each by the metric overlap", "[metrics][job][fast]") {
  using ovt::metrics::ChunkRange;
  using ovt::metrics::plan_chunks;
  CHECK(plan_chunks(0, {}, false).empty());
  CHECK(plan_chunks(240, {}, false) == std::vector<ChunkRange>{{0, 240, 0, 240}});
  CHECK(plan_chunks(500, {1, 0}, false) ==
        std::vector<ChunkRange>{{0, 240, 0, 240}, {240, 480, 239, 480}, {480, 500, 479, 500}});
  CHECK(plan_chunks(500, {1, 1}, false) ==
        std::vector<ChunkRange>{{0, 240, 0, 241}, {240, 480, 239, 481}, {480, 500, 479, 500}});
  CHECK(plan_chunks(500, {}, true) == std::vector<ChunkRange>{{0, 500, 0, 500}});  // a loaded plugin: one chunk
}

TEST_CASE("WI-3.321 AT2: threads=1 and threads=8 give identical results over three chunks",
          "[metrics][job][run][fast]") {
  const ChunkedPair pair;
  Fixture f1;
  auto one = f1.make(chunked_spec(pair, 1));
  REQUIRE(one->run(nullptr) == OVT_OK);
  Fixture f8;
  auto eight = f8.make(chunked_spec(pair, 8));
  REQUIRE(eight->run(nullptr) == OVT_OK);
  REQUIRE(one->results().size() == 4);
  for (size_t m = 0; m < 4; ++m) {
    const ovt::fb::MetricsResultT& a = one->results()[m];
    const ovt::fb::MetricsResultT& b = eight->results()[m];
    INFO(a.descriptor->id);
    REQUIRE(a.frames.size() == 500);  // ceil(500 / 240) = 3 chunks, every kept frame once
    REQUIRE(b.frames.size() == 500);
    for (size_t k = 0; k < a.frames.size(); ++k) {
      CAPTURE(k);
      CHECK(a.frames[k]->frame->display_index() == static_cast<int32_t>(k));
      CHECK(b.frames[k]->frame->display_index() == static_cast<int32_t>(k));
      check_same(*a.frames[k], *b.frames[k]);
    }
    check_same(a.pooled_mean, b.pooled_mean);
    REQUIRE(a.scenes.size() == b.scenes.size());
    for (size_t s = 0; s < a.scenes.size(); ++s) {
      CHECK(a.scenes[s]->first_display_index == b.scenes[s]->first_display_index);
    }
    const auto& sa = a.sequence;
    const auto& sb = b.sequence;
    REQUIRE((sa == nullptr) == (sb == nullptr));
    if (sa) {
      check_same(*sa, *sb);
    }
  }
  // Level changes at 97, 194, 291, 388 and 485 (three of them in chunks after the first): six scenes either way.
  CHECK(one->results().front().scenes.size() == 6);
  CHECK(one->maps().size() == size_t{500} * 3);  // psnr y/u/v maps of every pair
  CHECK(one->maps().all() == eight->maps().all());
}

// The unchunked reference run: every pair in one score_pairs() call on fresh sources, as a one-chunk job would.
std::vector<ovt::metrics::ScoredMetric> unchunked(const JobSpec& spec, PluginRegistry& registry) {
  auto ref = ovt::metrics::open_frame_source(*spec.ref_path, 0, *spec.ref_raw_format, nullptr);
  auto dist = ovt::metrics::open_frame_source(spec.dist_path, 0, *spec.dist_raw_format, nullptr);
  REQUIRE(ref);
  REQUIRE(dist);
  ovt::metrics::ScoreInput in;
  in.ref = ref.value().get();
  in.dist = dist.value().get();
  auto cfg = ovt::metrics::normalize_config_from_json(
      nlohmann::json::parse(ovt::metrics::resolve_normalization_config_json(spec.normalization_json).value()));
  REQUIRE(cfg);
  in.config = cfg.value();
  in.config.domains = 1U;
  for (uint32_t i = 0; i < 500; ++i) {
    in.pairs.emplace_back(i, i);
  }
  std::vector<ovt::metrics::ScoredMetric> metrics;
  for (const auto& req : spec.metrics) {
    ovt::metrics::ScoredMetric m;
    m.plugin = registry.find(req.id);
    m.options_json = req.options_json;
    metrics.push_back(std::move(m));
  }
  REQUIRE(ovt::metrics::score_pairs(in, metrics, {}));
  return metrics;
}

TEST_CASE("WI-3.321c: chunked si_ti, psnr and identity equal one unchunked run, per frame and in sequence",
          "[metrics][job][run][fast]") {
  const ChunkedPair pair;
  Fixture f;
  JobSpec spec = chunked_spec(pair, 3);
  spec.metrics.erase(spec.metrics.begin() + 1);  // psnr, identity, si_ti
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const std::vector<ovt::metrics::ScoredMetric> ref = unchunked(spec, f.registry);
  for (size_t m = 0; m < ref.size(); ++m) {
    INFO(spec.metrics[m].id);
    const ovt::fb::MetricsResultT& r = job->results()[m];
    REQUIRE(r.frames.size() == ref[m].frames.size());
    for (size_t k = 0; k < r.frames.size(); ++k) {
      CAPTURE(k);
      check_same(*r.frames[k], *ref[m].frames[k], false);  // TI of frames 240 and 480 included: si_ti has lookbehind 1
    }
    // The host's sequence score equals the kernel's own finish() over the whole range (pass 92: within 1e-12).
    REQUIRE(ref[m].sequence);
    REQUIRE(job->results()[m].sequence);
    const auto& host = job->results()[m].sequence->values;
    const auto& kernel = ref[m].sequence->values;
    REQUIRE(host.size() == kernel.size());
    for (size_t v = 0; v < host.size(); ++v) {
      CAPTURE(v);
      CHECK(host[v] == Catch::Approx(kernel[v]).epsilon(1e-12));
    }
  }
}

TEST_CASE("WI-3.321c: two pairs that repeat a distorted frame keep two maps, also across parallel chunks",
          "[metrics][job][run][fast]") {
  // A 25 fps reference against a 25/3 fps distorted stream, resample_to_reference: each distorted frame serves three
  // reference frames, and distorted frame 80 serves reference frames 239, 240 and 241, on both sides of the first
  // chunk boundary (240 pairs), so two chunks score it at the same time.
  const TempInput ref(".yuv", noise420(500, 7, 40));
  const TempInput dist(".yuv", noise420(167, 7, 52));
  Fixture f;
  JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = "32x32:yuv420p:25";
  spec.dist_path = dist.path();
  spec.dist_raw_format = "32x32:yuv420p:25/3";
  spec.metrics.push_back({"psnr", R"({"map_block":16,"planes":["y"]})"});
  spec.normalization_json = R"({"temporal":{"mode":"fixed"},"frame_rate":{"policy":"resample_to_reference"}})";
  spec.threads = 4;
  auto job = f.make(spec);
  const ovt_status st = job->run(nullptr);
  INFO(f.events.back().message);
  REQUIRE(st == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == 500);
  CHECK(r.frames[239]->frame->display_index() == 80);
  CHECK(r.frames[240]->frame->display_index() == 80);
  CHECK(r.frames[241]->frame->display_index() == 80);
  // FrameScore.ref_frame (#1394): frames[] follows the reference, one entry per reference frame, while `frame` repeats.
  for (size_t k = 0; k < r.frames.size(); ++k) {
    CAPTURE(k);
    REQUIRE(r.frames[k]->ref_frame);
    CHECK(r.frames[k]->ref_frame->display_index() == static_cast<int32_t>(k));
  }
  // One map per reference frame, keyed by the reference display index.
  const std::array<std::string, 3> keys = {"psnr/y/000239/16", "psnr/y/000240/16", "psnr/y/000241/16"};
  for (size_t k = 0; k < keys.size(); ++k) {
    CAPTURE(k);
    CHECK(r.frames[239 + k]->map_blob_id == keys[k]);
    CHECK(job->maps().contains(keys[k]));
  }
  CHECK(job->maps().size() == 500);
}

// Frames [0, equal) of the distorted stream are the reference's; from `equal` on they are other noise.
std::vector<uint8_t> diverging420(const std::vector<uint8_t>& ref, uint32_t equal) {
  std::vector<uint8_t> out = noise420(static_cast<uint32_t>(ref.size() / 1536), 1, 52);
  std::copy_n(ref.begin(), static_cast<size_t>(equal) * 1536, out.begin());
  return out;
}

TEST_CASE("WI-3.321e: VQ-DIFF-0001 is raised once per job, at the first differing frame, however the job is chunked",
          "[metrics][job][run][fast]") {
  // 500 pairs = three chunks; the streams agree up to frame 300, so chunks 2 and 3 each find a first difference.
  const std::vector<uint8_t> ref_bytes = noise420(500, 1, 40);
  const TempInput ref(".yuv", ref_bytes);
  const TempInput dist(".yuv", diverging420(ref_bytes, 300));
  std::vector<std::string> messages;
  for (const int threads : {1, 8}) {
    CAPTURE(threads);
    Fixture f;
    JobSpec spec;
    spec.ref_path = ref.path();
    spec.ref_raw_format = "32x32:yuv420p:25";
    spec.dist_path = dist.path();
    spec.dist_raw_format = "32x32:yuv420p:25";
    spec.metrics.push_back({"identity", "{}"});
    spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
    spec.threads = threads;
    auto job = f.make(spec);
    REQUIRE(job->run(nullptr) == OVT_OK);
    const auto& r = job->results().front();
    std::vector<std::string> found;
    for (const auto& d : r.diagnostics) {
      if (d->code == "VQ-DIFF-0001") {
        CHECK(d->severity == ovt::fb::Severity::Info);
        found.push_back(d->message);
      }
    }
    REQUIRE(found.size() == 1);
    CHECK(found.front().starts_with("first differing sample: frame 300, plane 0, "));
    messages.push_back(found.front());
  }
  CHECK(messages[0] == messages[1]);
}

TEST_CASE("WI-3.321e: two jobs that score at the same time keep their own maps (#1457)", "[metrics][job][run][fast]") {
  const ChunkedPair a;
  const TempInput b_ref(".yuv", noise420(500, 9, 40));
  const TempInput b_dist(".yuv", noise420(500, 9, 60));
  auto spec_b = [&b_ref, &b_dist](int threads) {
    JobSpec spec;
    spec.ref_path = b_ref.path();
    spec.ref_raw_format = "32x32:yuv420p:25";
    spec.dist_path = b_dist.path();
    spec.dist_raw_format = "32x32:yuv420p:25";
    spec.metrics.push_back({"psnr", R"({"map_block":16})"});
    spec.metrics.push_back({"identity", R"({"map_block":8})"});
    spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
    spec.threads = threads;
    return spec;
  };
  // Each job on its own first.
  Fixture fa;
  auto alone_a = fa.make(chunked_spec(a, 2));
  REQUIRE(alone_a->run(nullptr) == OVT_OK);
  Fixture fb;
  auto alone_b = fb.make(spec_b(2));
  REQUIRE(alone_b->run(nullptr) == OVT_OK);
  REQUIRE(alone_a->maps().size() == size_t{500} * 3);
  REQUIRE(alone_b->maps().size() == size_t{500} * 6);
  // Then both at once, each on its own thread with its own chunk workers.
  Fixture ga;
  Fixture gb;
  auto job_a = ga.make(chunked_spec(a, 2));
  auto job_b = gb.make(spec_b(2));
  ovt_status sa = OVT_E_INTERNAL;
  ovt_status sb = OVT_E_INTERNAL;
  std::thread ta([&] { sa = job_a->run(nullptr); });
  std::thread tb([&] { sb = job_b->run(nullptr); });
  ta.join();
  tb.join();
  REQUIRE(sa == OVT_OK);
  REQUIRE(sb == OVT_OK);
  CHECK(job_a->maps().all() == alone_a->maps().all());
  CHECK(job_b->maps().all() == alone_b->maps().all());
}

TEST_CASE("WI-3.321e: vmaf runs chunked, and threads=1 and threads=8 give identical scores",
          "[metrics][job][run][fast]") {
  // libvmaf's adm wants more than 32 samples per side: 64x64.
  const TempInput ref(".yuv", noise420(500, 1, 40, 6144));
  const TempInput dist(".yuv", noise420(500, 1, 52, 6144));
  std::vector<std::unique_ptr<MetricJob>> jobs;
  std::vector<std::unique_ptr<Fixture>> fixtures;
  for (const int threads : {1, 8}) {
    auto& f = fixtures.emplace_back(std::make_unique<Fixture>());
    REQUIRE(ovt::metrics::vmaf::register_builtin_vmaf(f->registry) > 0);
    JobSpec spec;
    spec.ref_path = ref.path();
    spec.ref_raw_format = "64x64:yuv420p:25";
    spec.dist_path = dist.path();
    spec.dist_raw_format = "64x64:yuv420p:25";
    spec.metrics.push_back({"vmaf", "{}"});
    spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
    spec.threads = threads;
    auto& job = jobs.emplace_back(f->make(spec));
    REQUIRE(job->run(nullptr) == OVT_OK);
  }
  // vmaf is an in-tree id with a known overlap (one frame each side), so 500 pairs run as three chunks: a single-chunk
  // job would say so in its Scoring event.
  const auto* const plugin = fixtures.front()->registry.find("vmaf");
  REQUIRE(plugin != nullptr);
  const auto overlap = ovt::metrics::chunk_overlap(*plugin);
  REQUIRE(overlap.has_value());
  CHECK(overlap->lookbehind == 1);
  CHECK(overlap->lookahead == 1);
  const ovt::fb::MetricsResultT& a = jobs[0]->results().front();
  const ovt::fb::MetricsResultT& b = jobs[1]->results().front();
  REQUIRE(a.frames.size() == 500);
  REQUIRE(b.frames.size() == 500);
  for (size_t k = 0; k < a.frames.size(); ++k) {
    CAPTURE(k);
    CHECK(a.frames[k]->frame->display_index() == static_cast<int32_t>(k));
    check_same(*a.frames[k], *b.frames[k]);
  }
  check_same(a.pooled_mean, b.pooled_mean);
  check_same(a.pooled_harmonic, b.pooled_harmonic);
}

JobSpec raw_spec(const TempInput& ref, const char* ref_fmt, const TempInput& dist, const char* dist_fmt,
                 const char* normalization) {
  JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = ref_fmt;
  spec.dist_path = dist.path();
  spec.dist_raw_format = dist_fmt;
  spec.metrics.push_back({"psnr", R"({ "planes" : ["y"] })"});
  spec.normalization_json = normalization;
  return spec;
}

TEST_CASE("WI-3.321d: normalization_config records the applied kernel and the bit depth rule",
          "[metrics][job][run][fast]") {
  const TempInput small(".yuv", yuv420(4, 60));
  const TempInput big(".yuv", noise420(4, 3, 40));
  const TempInput deep(".yuv", yuv420(4, 240, true));
  const auto run = [](const JobSpec& spec) {
    Fixture f;
    auto job = f.make(spec);
    const ovt_status st = job->run(nullptr);
    INFO(f.events.back().message);
    REQUIRE(st == OVT_OK);
    return ovt::fb::MetricsResultT(job->results().front());
  };
  constexpr const char* kFixed = R"({"temporal":{"mode":"fixed"}})";
  SECTION("area applied on a 2:1 downscale") {
    const auto r = run(raw_spec(small, "16x16:yuv420p:25", big, "32x32:yuv420p:25",
                                R"({"temporal":{"mode":"fixed"},"scale":{"kernel":"area"}})"));
    CHECK(nlohmann::json::parse(r.normalization).at("applied").at("scale").at("kernel") == "area");
    REQUIRE(r.normalization_config);
    CHECK(r.normalization_config->scale_filter == ovt::fb::ScaleFilter::Area);
  }
  SECTION("area requested on an upscale falls back to bicubic, which the table records") {
    const auto r = run(raw_spec(big, "32x32:yuv420p:25", small, "16x16:yuv420p:25",
                                R"({"temporal":{"mode":"fixed"},"scale":{"kernel":"area"}})"));
    REQUIRE(r.normalization_config);
    CHECK(r.normalization_config->scale_filter == ovt::fb::ScaleFilter::Bicubic);
  }
  SECTION("lanczos") {
    const auto r = run(raw_spec(small, "16x16:yuv420p:25", big, "32x32:yuv420p:25",
                                R"({"temporal":{"mode":"fixed"},"scale":{"kernel":"lanczos"}})"));
    REQUIRE(r.normalization_config);
    CHECK(r.normalization_config->scale_filter == ovt::fb::ScaleFilter::Lanczos);
    CHECK(r.normalization_config->engine_options_json == R"({"planes":["y"]})");  // canonical
  }
  SECTION("bit_depth fixed at 10 and at 16: always Fixed, bit_depth_out the depth") {
    for (const int depth : {10, 16}) {
      CAPTURE(depth);
      const std::string norm =
          R"({"temporal":{"mode":"fixed"},"bit_depth":{"rule":"fixed","fixed_depth":)" + std::to_string(depth) + "}}";
      const auto r = run(raw_spec(small, "16x16:yuv420p:25", small, "16x16:yuv420p:25", norm.c_str()));
      REQUIRE(r.normalization_config);
      CHECK(r.normalization_config->bit_depth_policy == ovt::fb::BitDepthPolicy::Fixed);
      CHECK(r.normalization_config->bit_depth_out == depth);
    }
  }
  SECTION("promote_lower towards a deeper distorted stream") {
    const auto r = run(raw_spec(small, "16x16:yuv420p:25", deep, "16x16:yuv420p10le:25", kFixed));
    REQUIRE(r.normalization_config);
    CHECK(r.normalization_config->bit_depth_policy == ovt::fb::BitDepthPolicy::PromoteToDistorted);
    CHECK(r.normalization_config->bit_depth_out == 10);
  }
}

TEST_CASE("WI-3.321d: a no-reference job's normalization_config has no alignment", "[metrics][job][run][fast]") {
  const TempInput dist(".yuv", yuv420(4, 60));
  Fixture f;
  JobSpec spec;
  spec.dist_path = dist.path();
  spec.dist_raw_format = "16x16:yuv420p:25";
  spec.metrics.push_back({"si_ti", "{}"});
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.normalization_config);
  CHECK(r.normalization_config->alignment == ovt::fb::AlignmentMode::NoAlignment);
  CHECK(r.reference_source_hash.empty());
  CHECK(r.distorted_source_hash.size() == 32);
}

TEST_CASE("WI-3.321g: frames carry their reference picture and the result carries the sequence score",
          "[metrics][job][run][fast]") {
  Fixture f;
  auto job = f.make(pair_spec("psnr"));
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == kFrames);
  // The reference's own ids, in display order: the fixture has B-frames, so decode and display order differ.
  auto ref = ovt::metrics::open_coded_frame_source(fixture("ref_h264.mp4"), -1, nullptr);
  REQUIRE(ref);
  bool decode_differs = false;
  for (uint32_t k = 0; k < kFrames; ++k) {
    CAPTURE(k);
    auto pic = ref.value()->picture(k);
    REQUIRE(pic);
    const auto& fs = *r.frames[k];
    REQUIRE(fs.ref_frame);
    CHECK(fs.ref_frame->display_index() == static_cast<int32_t>(k));  // ordered by the reference display index
    CHECK(fs.ref_frame->decode_index() == pic.value().id.decode_index);
    decode_differs = decode_differs || fs.ref_frame->decode_index() != fs.ref_frame->display_index();
  }
  CHECK(decode_differs);
  // MetricsResult.sequence is the finish() score (APSNR here), without `frame` or `ref_frame`.
  REQUIRE(r.sequence);
  CHECK(r.sequence->values.size() == 4);
  CHECK_FALSE(r.sequence->frame);
  CHECK_FALSE(r.sequence->ref_frame);
}

TEST_CASE("WI-3.321g: a no-reference job leaves ref_frame absent", "[metrics][job][run][fast]") {
  const TempInput dist(".yuv", yuv420(4, 60));
  Fixture f;
  JobSpec spec;
  spec.dist_path = dist.path();
  spec.dist_raw_format = "16x16:yuv420p:25";
  spec.metrics.push_back({"si_ti", "{}"});
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const ovt::fb::MetricsResultT& r = job->results().front();
  REQUIRE(r.frames.size() == 4);
  for (size_t k = 0; k < r.frames.size(); ++k) {
    CAPTURE(k);
    CHECK(r.frames[k]->frame->display_index() == static_cast<int32_t>(k));
    CHECK_FALSE(r.frames[k]->ref_frame);
  }
  REQUIRE(r.sequence);  // si_ti's sequence score, combined by the host
  CHECK_FALSE(r.sequence->frame);
}

TEST_CASE("WI-3.321 AT3: a cancel during Scoring ends Cancelled within 50 ms of a frame", "[metrics][job][run][fast]") {
  Fixture f;
  ovt_Job* cancel = nullptr;
  REQUIRE(ovt_job_create(&cancel) == OVT_OK);
  std::chrono::steady_clock::time_point cancelled_at;
  uint32_t max_done = 0;
  auto job = MetricJob::create(
      pair_spec("ssim"), f.pool,
      [&](const JobEvent& e) {
        f.events.push_back(e);
        if (e.state == JobState::Scoring) {
          max_done = std::max(max_done, e.frames_done);
          if (e.frames_done == 3) {
            cancelled_at = std::chrono::steady_clock::now();
            ovt_job_cancel(cancel);
          }
        }
      },
      f.registry);
  CHECK(job->run(cancel) == OVT_E_CANCELLED);
  const auto elapsed = std::chrono::steady_clock::now() - cancelled_at;
  CHECK(job->state() == JobState::Cancelled);
  CHECK(f.events.back().state == JobState::Cancelled);
  CHECK(max_done == 3);  // checked before the next pair: no frame is scored after the cancel
  CHECK(elapsed < std::chrono::milliseconds(50));
  CHECK(job->results().empty());
  ovt_job_free(cancel);
}

TEST_CASE("WI-3.321c: a cancel during Aligning ends Cancelled before Scoring", "[metrics][job][run][fast]") {
  // The auto temporal search decodes both streams; every picture read checks the cancel (align_inputs.cpp).
  Fixture f;
  ovt_Job* cancel = nullptr;
  REQUIRE(ovt_job_create(&cancel) == OVT_OK);
  std::chrono::steady_clock::time_point cancelled_at;
  auto job = MetricJob::create(
      long_spec("long_drop7_h264.mp4", "{}"), f.pool,
      [&](const JobEvent& e) {
        f.events.push_back(e);
        if (e.state == JobState::Aligning) {
          cancelled_at = std::chrono::steady_clock::now();
          ovt_job_cancel(cancel);
        }
      },
      f.registry);
  CHECK(job->run(cancel) == OVT_E_CANCELLED);
  const auto elapsed = std::chrono::steady_clock::now() - cancelled_at;
  CHECK(job->state() == JobState::Cancelled);
  CHECK(f.events.back().state == JobState::Cancelled);
  CHECK(std::none_of(f.events.begin(), f.events.end(), [](const JobEvent& e) { return e.state == JobState::Scoring; }));
  CHECK(elapsed < std::chrono::milliseconds(50));
  CHECK(job->results().empty());
  ovt_job_free(cancel);
}

namespace {

// A LinearLight full-reference test metric: the mean of the reference's first float plane.
struct LinearMetric {
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;
};

const std::vector<uint8_t>& linear_descriptor_bytes() {
  static const std::vector<uint8_t> bytes = [] {
    flatbuffers::FlatBufferBuilder fbb;
    const auto id = fbb.CreateString("test_linear");
    const auto outputs = fbb.CreateVectorOfStrings(std::vector<std::string>{"mean_r"});
    ovt::fb::MetricDescriptorBuilder d(fbb);
    d.add_id(id);
    d.add_kind(ovt::fb::MetricKind::FullReference);
    d.add_domain(ovt::fb::WorkingDomain::LinearLight);
    d.add_temporal_unit_frames(1);
    d.add_outputs(outputs);
    fbb.Finish(d.Finish());
    return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  }();
  return bytes;
}

// The ABI entry point is noexcept: a failure to build the descriptor (out of memory) gives an empty buffer.
ovt_Buffer linear_descriptor() noexcept {
  try {
    const std::vector<uint8_t>& bytes = linear_descriptor_bytes();
    return ovt_Buffer{bytes.data(), bytes.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

ovt_status linear_create(const char* /*options*/, ovt_Metric** out) noexcept {
  *out =
      reinterpret_cast<ovt_Metric*>(new (std::nothrow) LinearMetric());  // NOLINT(*-reinterpret-cast,*-owning-memory)
  if (*out == nullptr) {
    return OVT_E_NOMEM;
  }
  return OVT_OK;
}

void linear_destroy(ovt_Metric* m) noexcept {
  delete reinterpret_cast<LinearMetric*>(m);  // NOLINT(*-reinterpret-cast,*-owning-memory)
}

ovt_status linear_score(ovt_Metric* m, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                        ovt_Buffer* out) noexcept {
  if (ref == nullptr || ref->domain != OVT_METRIC_DOMAIN_LINEAR_LIGHT ||
      ref->sample_format != OVT_METRIC_SAMPLE_FLOAT32 || ref->planes != 3 || dist->width[1] != dist->width[0]) {
    return OVT_E_INVALID_ARG;  // LinearLight is three float32 4:4:4 planes (§9.2.2 sample layout)
  }
  double sum = 0.0;
  for (uint32_t y = 0; y < ref->height[0]; ++y) {
    const auto* row = reinterpret_cast<const float*>(ref->data[0] + static_cast<ptrdiff_t>(y) * ref->stride_bytes[0]);
    for (uint32_t x = 0; x < ref->width[0]; ++x) {
      sum += static_cast<double>(row[x]);  // NOLINT(*-pointer-arithmetic)
    }
  }
  auto* self = reinterpret_cast<LinearMetric*>(m);  // NOLINT(*-reinterpret-cast)
  self->last = std::make_unique<flatbuffers::FlatBufferBuilder>();
  const ovt::fb::FrameId fid(id.decode_index, id.display_index);
  const auto values = self->last->CreateVector(std::vector<double>{sum / (ref->width[0] * ref->height[0])});
  ovt::fb::FrameScoreBuilder b(*self->last);
  b.add_frame(&fid);
  b.add_values(values);
  self->last->Finish(b.Finish());
  *out = ovt_Buffer{self->last->GetBufferPointer(), self->last->GetSize()};
  return OVT_OK;
}

ovt_status linear_finish(ovt_Metric* /*m*/, ovt_Buffer* out) noexcept {
  *out = ovt_Buffer{nullptr, 0};
  return OVT_OK;
}

constexpr ovt_MetricApi kLinearApi = {sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, linear_descriptor, linear_create,
                                      linear_destroy,        linear_score,           linear_finish};

}  // namespace

// WI-3.321 acceptance test 4 (closes the deferred half of WI-3.303b AT3).
TEST_CASE("WI-3.321 AT4: a linear_light metric's job echoes display_model and applied.chroma_upsample",
          "[metrics][job][run][fast]") {
  Fixture f;
  REQUIRE(f.registry.register_builtin(&kLinearApi, "(test)") == OVT_OK);
  JobSpec spec = pair_spec("test_linear");
  spec.metrics.push_back({"psnr", "{}"});  // a CodeValue metric in the same job: one pipeline, two domains
  auto job = f.make(spec);
  const ovt_status st = job->run(nullptr);
  INFO(f.events.back().message);
  REQUIRE(st == OVT_OK);
  INFO(f.events.back().message);
  REQUIRE(job->results().size() == 2);
  CHECK(job->domains() == ((1U << OVT_METRIC_DOMAIN_LINEAR_LIGHT) | (1U << OVT_METRIC_DOMAIN_CODE_VALUE)));
  for (const auto& r : job->results()) {
    INFO(r.descriptor->id);
    CHECK(r.frames.size() == kFrames);
    const auto norm = nlohmann::json::parse(r.normalization);
    REQUIRE(norm.contains("display_model"));
    CHECK(norm.at("display_model").contains("peak_nits"));
    REQUIRE(norm.at("applied").contains("chroma_upsample"));
    const auto& cu = norm.at("applied").at("chroma_upsample");
    CHECK(cu.at("applied") == true);
    CHECK(cu.at("ref_from") == 1);  // chroma_format codes: 1 = 4:2:0, 3 = 4:4:4
    CHECK(cu.at("to") == 3);
  }
  // SDR BT.709 code values through the bt1886_100 default: a mean luminance inside (0, 100] cd/m².
  const double mean_r = job->results().front().frames.front()->values.at(0);
  CHECK(mean_r > 0.0);
  CHECK(mean_r <= 100.0);
}

namespace {

// A CodeValue test metric that names a map for every frame (as cambi does, before it can read libvmaf's files) but
// delivers the map of the even decode indices only: the value is the decode index.
struct GhostMetric {
  std::unique_ptr<flatbuffers::FlatBufferBuilder> last;
};

ovt_Buffer ghost_descriptor() noexcept {
  try {
    static const std::vector<uint8_t> bytes = [] {
      flatbuffers::FlatBufferBuilder fbb;
      const auto id = fbb.CreateString("test_ghostmap");
      const auto outputs = fbb.CreateVectorOfStrings(std::vector<std::string>{"index"});
      ovt::fb::MetricDescriptorBuilder d(fbb);
      d.add_id(id);
      d.add_kind(ovt::fb::MetricKind::FullReference);
      d.add_domain(ovt::fb::WorkingDomain::CodeValue);
      d.add_temporal_unit_frames(1);
      d.add_outputs(outputs);
      fbb.Finish(d.Finish());
      return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
    }();
    return ovt_Buffer{bytes.data(), bytes.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}

ovt_status ghost_create(const char* /*options*/, ovt_Metric** out) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-owning-memory)
  *out = reinterpret_cast<ovt_Metric*>(new (std::nothrow) GhostMetric());
  return *out == nullptr ? OVT_E_NOMEM : OVT_OK;
}

void ghost_destroy(ovt_Metric* m) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-owning-memory)
  delete reinterpret_cast<GhostMetric*>(m);
}

ovt_status ghost_score(ovt_Metric* m, const ovt_MetricPlanes* /*ref*/, const ovt_MetricPlanes* /*dist*/, ovt_FrameId id,
                       ovt_Buffer* out) noexcept {
  try {
    std::array<char, 48> digits{};
    (void)std::snprintf(digits.data(), digits.size(), "test_ghostmap/all/%06d/16", id.decode_index);
    const std::string key = digits.data();
    if (id.decode_index % 2 == 0) {
      ovt::metrics::MapSink* sink = ovt::metrics::map_sink();
      if (sink != nullptr) {
        sink->put(key, ovt::metrics::encode_ovtmap(1, 1, 16, 3, 0, 0.0F, 1.0F, std::vector<float>{0.5F}));
      }
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    auto* self = reinterpret_cast<GhostMetric*>(m);
    self->last = std::make_unique<flatbuffers::FlatBufferBuilder>();
    const ovt::fb::FrameId fid(id.decode_index, id.display_index);
    const auto values = self->last->CreateVector(std::vector<double>{static_cast<double>(id.decode_index)});
    const auto blob = self->last->CreateString(key);
    self->last->Finish(ovt::fb::CreateFrameScore(*self->last, &fid, values, blob, 16));
    *out = ovt_Buffer{self->last->GetBufferPointer(), self->last->GetSize()};
    return OVT_OK;
  } catch (...) {
    return OVT_E_PLUGIN;
  }
}

ovt_status ghost_finish(ovt_Metric* /*m*/, ovt_Buffer* out) noexcept {
  *out = ovt_Buffer{nullptr, 0};
  return OVT_OK;
}

constexpr ovt_MetricApi kGhostApi = {sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, ghost_descriptor,
                                     ghost_create,          ghost_destroy,          ghost_score,
                                     ghost_finish};

}  // namespace

// WI-4.307 (Reviewer C, #2117): a score that names a map the store never received gets an empty map_blob_id and a
// map_block_size of 0, with its values unchanged; a frame whose map was stored keeps both.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("WI-4.307: a map_blob_id whose map never reached the store is cleared, valid ones are kept",
          "[metrics][job][run][maps][fast]") {
  Fixture f;
  REQUIRE(f.registry.register_builtin(&kGhostApi, "(test)") == OVT_OK);
  auto job = f.make(pair_spec("test_ghostmap"));
  REQUIRE(job->run(nullptr) == OVT_OK);
  REQUIRE(job->results().size() == 1);
  const auto& r = job->results().front();
  REQUIRE(r.frames.size() == kFrames);
  size_t kept = 0;
  size_t cleared = 0;
  for (const auto& fs : r.frames) {
    const int32_t index = fs->frame->decode_index();
    INFO("decode index " << index);
    CHECK(fs->values.at(0) == static_cast<double>(index));  // the score is untouched
    if (index % 2 == 0) {
      REQUIRE_FALSE(fs->map_blob_id.empty());
      CHECK(job->maps().contains(fs->map_blob_id));
      CHECK(fs->map_block_size == 16);
      ++kept;
    } else {
      CHECK(fs->map_blob_id.empty());
      CHECK(fs->map_block_size == 0);
      ++cleared;
    }
  }
  CHECK(kept > 0);
  CHECK(cleared > 0);
  CHECK(r.maps.size() == kept);  // MetricsResult.maps lists only what the store holds
}

namespace {

std::array<uint8_t, 32> sha256_of(std::span<const uint8_t> bytes) {
  ovt::index::Sha256 h;
  h.update(bytes);
  return h.finish();
}

// The planes of one normalised side, tightly packed in plane order, as ovt_metrics_job_planes copies them.
std::vector<uint8_t> packed(const ovt_MetricPlanes& p) {
  std::vector<uint8_t> out;
  for (uint8_t i = 0; i < p.planes; ++i) {
    const size_t row = size_t{p.width[i]} * p.sample_bytes;
    for (uint32_t y = 0; y < p.height[i]; ++y) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      const uint8_t* begin = p.data[i] + (static_cast<ptrdiff_t>(y) * p.stride_bytes[i]);
      out.insert(out.end(), begin, begin + row);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
  return out;
}

const ovt::fb::FrameScoreT* frame_at(const ovt::fb::MetricsResultT& r, uint32_t display_index) {
  for (const auto& f : r.frames) {
    if (f->frame != nullptr && f->frame->display_index() == static_cast<int32_t>(display_index)) {
      return f.get();
    }
  }
  return nullptr;
}

}  // namespace

// WI-3.316b acceptance test 3: the planes of frame 10 through planes_for_frame equal what the kernels received.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("WI-3.316b AT3: planes_for_frame(10) returns the normalised planes the kernels scored",
          "[metrics][job][planes][fast]") {
  constexpr uint32_t kN = 12;
  constexpr size_t kFrameBytes = 1536;  // 32x32 4:2:0, 8-bit
  const std::vector<uint8_t> ref_bytes = noise420(kN, 1, 40);
  const std::vector<uint8_t> dist_bytes = noise420(kN, 1, 52);
  const TempInput ref(".yuv", ref_bytes);
  const TempInput dist(".yuv", dist_bytes);
  JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = "32x32:yuv420p:25";
  spec.dist_path = dist.path();
  spec.dist_raw_format = "32x32:yuv420p:25";
  spec.metrics.push_back({"psnr", "{}"});
  // The display model lets the LinearLight section convert a raw input whose transfer is unknown (VQ-HDR-0001);
  // the CodeValue planes do not depend on it.
  spec.normalization_json = R"({"temporal":{"mode":"fixed"},"display_model":{"preset":"bt1886_100"}})";
  Fixture fx;
  const auto job = fx.make(spec);

  SECTION("before the run the call is refused") {
    const auto early = job->planes_for_frame(10, OVT_METRIC_DOMAIN_CODE_VALUE);
    CHECK_FALSE(early.has_value());
    CHECK(early.status() == OVT_E_INVALID_ARG);
  }
  REQUIRE(job->run(nullptr) == OVT_OK);
  REQUIRE(job->results().size() == 1);
  const ovt::fb::FrameScoreT* f10 = frame_at(job->results()[0], 10);
  REQUIRE(f10 != nullptr);

  SECTION("CodeValue: the distorted plane bytes of frame 10 hash to what the raw input holds and the kernel saw") {
    auto planes = job->planes_for_frame(10, OVT_METRIC_DOMAIN_CODE_VALUE);
    REQUIRE(planes.has_value());
    const ovt::metrics::FramePlanes& fp = planes.value();
    CHECK(fp.has_ref);
    CHECK(fp.ref_display_index == 10);
    CHECK(fp.dist_display_index == 10);
    const ovt_MetricPlanes& d = fp.dist.planes();
    CHECK(d.planes == 3);
    CHECK(d.bit_depth == 8);
    CHECK(d.sample_bytes == 1);
    CHECK(d.sample_format == OVT_METRIC_SAMPLE_UINT);
    CHECK(d.domain == OVT_METRIC_DOMAIN_CODE_VALUE);
    CHECK(d.width[0] == 32);
    CHECK(d.height[0] == 32);
    CHECK(d.width[1] == 16);
    CHECK(d.height[2] == 16);
    // 8-bit 4:2:0 in, CodeValue out: the normaliser passes the samples through, so the distorted plane equals the
    // tenth frame of the raw file (Y, then U, then V), which is exactly what the psnr kernel was fed.
    const std::span<const uint8_t> raw10(dist_bytes.data() + (10 * kFrameBytes), kFrameBytes);
    CHECK(sha256_of(packed(d)) == sha256_of(raw10));
    const std::span<const uint8_t> ref10(ref_bytes.data() + (10 * kFrameBytes), kFrameBytes);
    CHECK(sha256_of(packed(fp.ref.planes())) == sha256_of(ref10));
    // And the kernel's own record: mse_y (values[5], psnr_metric.cpp) recomputed from the returned planes.
    double sse = 0.0;
    for (size_t i = 0; i < 1024; ++i) {
      const double e = static_cast<double>(ref10[i]) - static_cast<double>(raw10[i]);
      sse += e * e;
    }
    REQUIRE(f10->values.size() > 5);
    CHECK(f10->values[5] == Catch::Approx(sse / 1024.0).epsilon(1e-12));
    // Twice: the same bytes (§0.7.5).
    const auto again = job->planes_for_frame(10, OVT_METRIC_DOMAIN_CODE_VALUE);
    REQUIRE(again.has_value());
    CHECK(packed(again.value().dist.planes()) == packed(d));
  }
  SECTION("LinearLight: a domain no metric used gives float32 4:4:4 planes (with the job's display model)") {
    const auto planes = job->planes_for_frame(10, OVT_METRIC_DOMAIN_LINEAR_LIGHT);
    INFO(planes.message());
    REQUIRE(planes.has_value());
    const ovt_MetricPlanes& d = planes.value().dist.planes();
    CHECK(d.planes == 3);
    CHECK(d.bit_depth == 32);
    CHECK(d.sample_bytes == 4);
    CHECK(d.sample_format == OVT_METRIC_SAMPLE_FLOAT32);
    CHECK(d.domain == OVT_METRIC_DOMAIN_LINEAR_LIGHT);
    CHECK(d.width[1] == 32);
    CHECK(d.height[2] == 32);
    CHECK(d.display_peak_nits > 0.0);
  }
  SECTION("an index that is not a scored pair, and an unknown domain, are OVT_E_INVALID_ARG") {
    auto r = job->planes_for_frame(kN, OVT_METRIC_DOMAIN_CODE_VALUE);
    CHECK_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_INVALID_ARG);
    CHECK(r.message().find("not a scored pair") != std::string::npos);
    r = job->planes_for_frame(10, OVT_METRIC_DOMAIN_MODEL_RGB + 1);
    CHECK_FALSE(r.has_value());
    CHECK(r.status() == OVT_E_INVALID_ARG);
  }
}

TEST_CASE("WI-3.316b: planes_for_frame of a job without a reference reports no reference planes",
          "[metrics][job][planes][fast]") {
  const TempInput dist(".yuv", noise420(12, 3, 52));
  JobSpec spec;
  spec.dist_path = dist.path();
  spec.dist_raw_format = "32x32:yuv420p:25";
  spec.metrics.push_back({"si_ti", "{}"});
  spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
  Fixture fx;
  const auto job = fx.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const auto planes = job->planes_for_frame(10, OVT_METRIC_DOMAIN_CODE_VALUE);
  REQUIRE(planes.has_value());
  CHECK_FALSE(planes.value().has_ref);
  CHECK(planes.value().dist.planes().planes == 3);
  CHECK(planes.value().dist.planes().width[0] == 32);
  // A float domain of a raw input without a display model is the normaliser's own refusal (VQ-HDR-0001), passed on.
  const auto linear = job->planes_for_frame(10, OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  CHECK_FALSE(linear.has_value());
  CHECK(linear.message().find("VQ-HDR-0001") != std::string::npos);
}

// #2153 (Reviewer C, #2146): a transfer signalled in a real stream reaches the normalisation pipeline, so what
// `applied.ref.transfer` records (and VQ-HDR-0005 reads) is the stream's own value, not the assumed one.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("the transfer a stream signals is what the job records in applied.ref.transfer (#2153)",
          "[metrics][job][run][fast]") {
  const auto hdr = [](const char* name) {
    const auto path = std::filesystem::path(OVT_TEST_SOURCE_DIR) / "core/tests/data/hdr" / name;
    REQUIRE(std::filesystem::exists(path));  // a missing fixture fails the test
    return path.string();
  };
  // hdr_pq.265: BT.2020 / PQ (16); sdr_bars.265: BT.709 (1); both 64x48, which psnr scores.
  for (const auto& [name, transfer] : {std::pair{"hdr_pq.265", 16}, std::pair{"sdr_bars.265", 1}}) {
    INFO(name);
    Fixture f;
    JobSpec spec;
    spec.ref_path = hdr(name);
    spec.dist_path = hdr(name);
    spec.metrics.push_back({"psnr", "{}"});
    auto job = f.make(spec);
    REQUIRE(job->run(nullptr) == OVT_OK);
    REQUIRE(job->results().size() == 1);
    const auto norm = nlohmann::json::parse(job->results().front().normalization);
    CHECK(norm.at("applied").at("ref").at("transfer") == transfer);
    CHECK(norm.at("applied").at("dist").at("transfer") == transfer);
  }
}
