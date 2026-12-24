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
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include "metrics/host/align_inputs.h"
#include "metrics/host/coded_frame_source.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/host/score_loop.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/normalize/pipeline.h"
#include "ovt/abi/metric_v1.h"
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

// WI-3.321 acceptance test 1 (SPEC-ASSUMPTION(#1389): the ruling's corpus pair is this committed coded pair, so that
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
  REQUIRE(job->sequence_scores().size() == 1);
  REQUIRE(job->sequence_scores().front());
  CHECK(job->sequence_scores().front()->values.size() == 4);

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

TEST_CASE("WI-3.321b: a job asking for several threads says that it scores in one pass", "[metrics][job][run][fast]") {
  Fixture f;
  JobSpec spec = pair_spec("psnr");
  spec.threads = 8;
  spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
  auto job = f.make(spec);
  REQUIRE(job->run(nullptr) == OVT_OK);
  const auto it = std::find_if(f.events.begin(), f.events.end(), [](const JobEvent& e) {
    return e.state == JobState::Scoring && e.message.find("single pass") != std::string::npos;
  });
  CHECK(it != f.events.end());
}

// WI-3.321 acceptance test 3.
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
