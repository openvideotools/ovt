// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.304: frame signatures and temporal alignment (chapter 9 §9.3.1). The streams are synthetic: every "content"
// id is a seeded noise frame, so two different ids correlate near 0 and equal ids correlate at 1. The
// `syn_align_drop7` corpus fixture is reproduced as the same index arithmetic (reference ids 0..N, distorted ids
// 7..N); decoding it is the job of WI-3.530's host wiring.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "metrics/align/signature.h"
#include "metrics/align/temporal.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/normalize/normalization_config.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_metrics_generated.h"
#include "test_support/corpus.h"

namespace {

using namespace ovt::metrics;         // NOLINT(google-build-using-namespace)
using namespace ovt::metrics::align;  // NOLINT(google-build-using-namespace)

constexpr uint32_t kW = 96;
constexpr uint32_t kH = 54;

std::vector<uint8_t> noise_plane(uint32_t id) {
  std::vector<uint8_t> p(static_cast<size_t>(kW) * kH);
  uint32_t s = 0x9E3779B9U * (id + 1U);
  for (uint8_t& v : p) {
    s = s * 1664525U + 1013904223U;
    v = static_cast<uint8_t>(s >> 24);
  }
  return p;
}

Signature sig_of(uint32_t id) {
  const auto p = noise_plane(id);
  auto s = compute_signature(p.data(), kW, kW, kH, 1);
  REQUIRE(s.has_value());
  return s.value();
}

SignatureSource source_of(std::vector<uint32_t> ids, int* calls = nullptr) {
  SignatureSource src;
  src.count = static_cast<uint32_t>(ids.size());
  src.get = [ids = std::move(ids), calls](uint32_t i) {
    if (calls != nullptr) {
      ++*calls;
    }
    return ovt::Result<Signature>::ok(sig_of(ids[i]));
  };
  return src;
}

std::vector<uint32_t> range(uint32_t lo, uint32_t hi) {
  std::vector<uint32_t> v;
  for (uint32_t i = lo; i < hi; ++i) {
    v.push_back(i);
  }
  return v;
}

}  // namespace

TEST_CASE("signature: exact area means, mean removal, flat planes", "[metrics][align][fast]") {
  // 64x36 plane: each output cell is a 2x2 block; cell (cx, cy) holds the constant cx + 32*cy mod 251.
  std::vector<uint8_t> plane(size_t{64} * 36);
  for (uint32_t y = 0; y < 36; ++y) {
    for (uint32_t x = 0; x < 64; ++x) {
      plane[y * 64 + x] = static_cast<uint8_t>(((x / 2) + 32 * (y / 2)) % 251);
    }
  }
  const auto s = compute_signature(plane.data(), 64, 64, 36, 1);
  REQUIRE(s.has_value());
  double mean = 0.0;
  for (uint32_t k = 0; k < 576; ++k) {
    mean += static_cast<double>(k % 251);
  }
  mean /= 576.0;
  for (uint32_t k = 0; k < 576; ++k) {
    CHECK_THAT(static_cast<double>(s.value()[k]),
               Catch::Matchers::WithinAbs(static_cast<double>(k % 251) - mean, 1e-3));
  }
  // Flat plane: all zeros exactly.  16-bit samples: the same result as 8-bit at the same values.
  const std::vector<uint8_t> flat(size_t{64} * 36, 77);
  const auto z = compute_signature(flat.data(), 64, 64, 36, 1);
  REQUIRE(z.has_value());
  for (const float v : z.value()) {
    CHECK(v == 0.0F);
  }
  std::vector<uint16_t> wide(plane.begin(), plane.end());
  const auto w = compute_signature(reinterpret_cast<const uint8_t*>(wide.data()), 128, 64, 36, 2);
  REQUIRE(w.has_value());
  CHECK(w.value() == s.value());
  // A plane narrower than the signature still yields one value per cell.
  const std::vector<uint8_t> tiny(size_t{8} * 4, 5);
  CHECK(compute_signature(tiny.data(), 8, 8, 4, 1).has_value());
  CHECK_FALSE(compute_signature(nullptr, 8, 8, 4, 1).has_value());
}

TEST_CASE("metrics_align_leading_drop: +7 with confidence >= 0.5", "[metrics][align][fast]") {
  TemporalInputs in{source_of(range(0, 90)), source_of(range(7, 90)), {}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(TemporalConfig{}, in, r, diag).has_value());
  CHECK(r.offset_frames == 7);
  CHECK(r.status == "ok");
  CHECK(r.confidence >= 0.5);
  CHECK(r.best_score > 0.99);
  CHECK(r.ref_frames == 90);
  CHECK(r.dist_frames == 83);
  CHECK(r.segments.empty());
  REQUIRE(diag.size() == 1);  // a non-zero offset was applied
  CHECK(diag[0].code == "VQ-ALIGN-0004");
  CHECK(diag[0].severity == 1);
  CHECK(diag[0].message == "distorted stream is offset by 7 frames (dist frame i ↔ ref frame i + 7)");
  // Deterministic: a second run gives the identical report.
  AlignmentReport r2;
  std::vector<AlignDiagnostic> diag2;
  REQUIRE(align_temporal(TemporalConfig{}, in, r2, diag2).has_value());
  CHECK(r2.offset_frames == r.offset_frames);
  CHECK(r2.confidence == r.confidence);
  // The offset is written back into the resolved configuration.
  nlohmann::json resolved = {{"temporal", {{"offset_frames", 0}}}};
  write_back_offset(resolved, r);
  CHECK(resolved["temporal"]["offset_frames"] == 7);
}

TEST_CASE("swapped reference and distorted give -7 (D9)", "[metrics][align][fast]") {
  TemporalInputs in{source_of(range(7, 90)), source_of(range(0, 90)), {}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(TemporalConfig{}, in, r, diag).has_value());
  CHECK(r.offset_frames == -7);
  CHECK(r.status == "ok");
}

TEST_CASE("per-GOP re-alignment finds duplicated frames at the next RAP", "[metrics][align][fast]") {
  std::vector<uint32_t> dist = range(0, 40);
  dist.insert(dist.end(), {39, 39, 39});  // three duplicates inserted at frame 40
  for (uint32_t i = 40; i < 147; ++i) {
    dist.push_back(i);
  }
  TemporalConfig cfg;
  cfg.realign_per_gop = true;
  TemporalInputs in{source_of(range(0, 150)), source_of(dist), {0, 48, 96}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(cfg, in, r, diag).has_value());
  CHECK(r.offset_frames == 0);
  const std::vector<std::pair<int, int>> expected{{0, 0}, {48, -3}};
  CHECK(r.segments == expected);
  REQUIRE(diag.size() == 1);  // one change, at the RAP
  CHECK(diag[0].code == "VQ-ALIGN-0004");
  CHECK(diag[0].message == "distorted stream is offset by -3 frames (dist frame i ↔ ref frame i + -3)");
}

TEST_CASE("flat streams are undetermined with offset 0", "[metrics][align][fast]") {
  const std::vector<uint8_t> grey(static_cast<size_t>(kW) * kH, 128);
  SignatureSource flat;
  flat.count = 70;
  flat.get = [&](uint32_t) { return compute_signature(grey.data(), kW, kW, kH, 1); };
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  r.offset_frames = 4;
  REQUIRE(align_temporal(TemporalConfig{}, TemporalInputs{flat, flat, {}}, r, diag).has_value());
  CHECK(diag.empty());
  CHECK(r.status == "undetermined");
  CHECK(r.offset_frames == 0);
  CHECK(r.confidence == 0.0);
}

TEST_CASE("fixed mode decodes nothing", "[metrics][align][fast]") {
  int calls = 0;
  TemporalConfig cfg;
  cfg.fixed = true;
  cfg.offset_frames = 5;
  TemporalInputs in{source_of(range(0, 90), &calls), source_of(range(0, 90), &calls), {}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(cfg, in, r, diag).has_value());
  CHECK(r.status == "fixed");
  CHECK(r.offset_frames == 5);
  CHECK(calls == 0);
  CHECK(diag.empty());  // the user chose the offset

  // The same through the job: `--align 5` is temporal.mode fixed; Probing publishes it and nothing is decoded.
  ovt::jobs::Pool pool{1};
  PluginRegistry::Options options;
  options.ovt_metric_path = std::string();
  options.ovt_plugin_path = std::string();
  options.defaults = std::vector<std::string>{};
  PluginRegistry registry{options};
  JobSpec spec;
  spec.dist_path = "dist.mp4";
  spec.normalization_json = R"({"temporal":{"mode":"fixed","offset_frames":5}})";
  auto job = MetricJob::create(spec, pool, {}, registry);
  REQUIRE(job->run(nullptr) == OVT_OK);
  CHECK(job->alignment().status == "fixed");
  CHECK(job->alignment().offset_frames == 5);
}

TEST_CASE("config keys, probe window and failing sources", "[metrics][align][fast]") {
  const auto resolved = resolve_normalization_config("{}").value();
  const auto cfg = temporal_config_from_json(resolved);
  REQUIRE(cfg.has_value());
  CHECK(cfg.value().search_frames == 30);
  CHECK(cfg.value().probe_frames == 60);
  CHECK(cfg.value().min_confidence == 0.05);
  CHECK_FALSE(temporal_config_from_json(nlohmann::json::object()).has_value());

  SignatureSource bad;
  bad.count = 20;
  bad.get = [](uint32_t) { return ovt::Result<Signature>::error(OVT_E_IO, "decode failed"); };
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  r.offset_frames = 9;
  const auto st = align_temporal(TemporalConfig{}, TemporalInputs{bad, bad, {}}, r, diag);
  CHECK(st.status() == OVT_E_IO);
  CHECK(r.offset_frames == 9);  // unchanged
}

TEST_CASE("drift search recovers +2 per 1000 frames", "[metrics][align][fast]") {
  std::vector<uint32_t> dist;
  dist.reserve(560);
  for (uint32_t i = 0; i < 560; ++i) {
    dist.push_back(static_cast<uint32_t>(std::llround(i * 1.002)));
  }
  TemporalConfig cfg;
  cfg.drift_search = true;
  cfg.search_frames = 2;
  cfg.probe_frames = 560;
  TemporalInputs in{source_of(range(0, 700)), source_of(dist), {}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(cfg, in, r, diag).has_value());
  CHECK(r.offset_frames == 0);
  CHECK(r.drift_per_1000 == 2.0);
}

TEST_CASE("VQ-ALIGN-0001: low confidence is flagged and the job continues with o*", "[metrics][align][fast]") {
  // Unrelated content: every S(o) is near 0, so the margin is below min_confidence.
  TemporalInputs unrelated{source_of(range(0, 80)), source_of(range(500, 580)), {}};
  AlignmentReport r;
  std::vector<AlignDiagnostic> diag;
  REQUIRE(align_temporal(TemporalConfig{}, unrelated, r, diag).has_value());
  CHECK(r.status == "low_confidence");
  CHECK(r.confidence < 0.05);
  REQUIRE_FALSE(diag.empty());
  CHECK(diag[0].code == "VQ-ALIGN-0001");
  CHECK(diag[0].severity == 1);
  CHECK(diag[0].message.find("below 0.05") != std::string::npos);

  // A lone candidate (search_frames 0) has no o2: confidence 0, low_confidence (ruling on #1210),
  // and no VQ-ALIGN-0004 for offset 0.
  TemporalConfig k0;
  k0.search_frames = 0;
  AlignmentReport r0;
  std::vector<AlignDiagnostic> diag0;
  REQUIRE(
      align_temporal(k0, TemporalInputs{source_of(range(0, 80)), source_of(range(0, 80)), {}}, r0, diag0).has_value());
  CHECK(r0.status == "low_confidence");
  CHECK(r0.confidence == 0.0);
  CHECK(r0.second_score == 0.0);
  REQUIRE(diag0.size() == 1);
  CHECK(diag0[0].code == "VQ-ALIGN-0001");

  // ... unless min_confidence <= 0.
  k0.min_confidence = 0.0;
  AlignmentReport r1;
  std::vector<AlignDiagnostic> diag1;
  REQUIRE(
      align_temporal(k0, TemporalInputs{source_of(range(0, 80)), source_of(range(0, 80)), {}}, r1, diag1).has_value());
  CHECK(r1.status == "ok");
  CHECK(diag1.empty());
}

// ---- WI-3.592 acceptance test 2: the `syn_align_drop7` corpus fixture (chapter 14 §14.3.3 recipe 24) ----------------
//
// The entry holds the distorted stream syn_align_drop7.264 (the reference with its first 7 of 60 frames removed,
// then encoded) and its reference syn_align_drop7_ref.y4m. They are generated by the oracle image, so the tests are
// [needs-corpus] (they skip where the entry is absent and fail under OVT_REQUIRE_CORPORA=1).

namespace {

struct DropFixture {
  std::string stream;  // syn_align_drop7.264
  std::string y4m;     // syn_align_drop7_ref.y4m
};

DropFixture drop7_fixture() {
  const std::filesystem::path any = ovt::test::corpus_or_skip("syn_align_drop7");
  const std::filesystem::path dir = any.parent_path();
  DropFixture f{(dir / "syn_align_drop7.264").string(), (dir / "syn_align_drop7_ref.y4m").string()};
  REQUIRE(std::filesystem::exists(f.stream));
  REQUIRE(std::filesystem::exists(f.y4m));
  return f;
}

std::unique_ptr<MetricJob> run_job(ovt::jobs::Pool& pool, PluginRegistry& registry, const std::string& ref,
                                   const std::string& dist, const std::string& normalization) {
  JobSpec spec;
  spec.ref_path = ref;
  spec.dist_path = dist;
  spec.metrics.push_back({"psnr", "{}"});
  spec.normalization_json = normalization;
  auto job = MetricJob::create(spec, pool, {}, registry);
  REQUIRE(job != nullptr);
  REQUIRE(job->run(nullptr) == OVT_OK);
  return job;
}

bool has_diag(const ovt::fb::MetricsResultT& r, const std::string& code) {
  return std::any_of(r.diagnostics.begin(), r.diagnostics.end(), [&](const auto& d) { return d->code == code; });
}

PluginRegistry::Options no_plugin_files() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string();
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

// A Y4M of the frames `picks` (0-based indices) of an 8-bit 4:2:0 Y4M, in that order: lossless distorted content
// made from the reference, with repeated indices as duplicated frames.
void write_picked_y4m(const std::string& in_path, const std::vector<uint32_t>& picks, const std::string& out_path) {
  std::ifstream in(in_path, std::ios::binary);
  REQUIRE(in.good());
  std::string header;
  std::getline(in, header);
  uint32_t w = 0;
  uint32_t h = 0;
  for (size_t at = header.find(' '); at != std::string::npos; at = header.find(' ', at + 1)) {
    if (header.at(at + 1) == 'W') {
      w = static_cast<uint32_t>(std::stoul(header.substr(at + 2)));
    } else if (header.at(at + 1) == 'H') {
      h = static_cast<uint32_t>(std::stoul(header.substr(at + 2)));
    }
  }
  REQUIRE(w > 0);
  REQUIRE(h > 0);
  const size_t frame_bytes = static_cast<size_t>(w) * h * 3 / 2;
  const size_t marker = std::string("FRAME\n").size();
  const auto first = static_cast<std::streamoff>(header.size()) + 1;
  std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
  REQUIRE(out.good());
  out << header << '\n';
  std::vector<char> frame(frame_bytes);
  for (const uint32_t i : picks) {
    in.seekg(first + (static_cast<std::streamoff>(i) * static_cast<std::streamoff>(marker + frame_bytes)) +
             static_cast<std::streamoff>(marker));
    in.read(frame.data(), static_cast<std::streamsize>(frame_bytes));
    REQUIRE(in.good());
    out << "FRAME\n";
    out.write(frame.data(), static_cast<std::streamsize>(frame_bytes));
  }
  REQUIRE(out.good());
}

}  // namespace

TEST_CASE("WI-3.592 AT2: syn_align_drop7 aligns to +7, and to -7 with the streams swapped",
          "[metrics][align][golden][needs-corpus]") {
  const DropFixture f = drop7_fixture();
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_plugin_files()};
  ovt::metrics::register_builtin_kernels(registry);
  SECTION("distorted = the 7-frame-short stream") {
    auto job = run_job(pool, registry, f.y4m, f.stream, "{}");
    const ovt::metrics::AlignmentReport& a = job->alignment();
    CHECK(a.offset_frames == 7);  // chapter 9 §9.3.1: dist frame i <-> ref frame i + 7
    CHECK(a.confidence >= 0.5);
    CHECK(a.status == "ok");
    const ovt::fb::MetricsResultT& r = job->results().front();
    CHECK(r.alignment_offset_frames == 7);
    CHECK(has_diag(r, "VQ-ALIGN-0004"));
    CHECK_FALSE(has_diag(r, "VQ-ALIGN-0001"));
    CHECK(a.ref_frames == 60);
    CHECK(a.dist_frames == 53);
    // FR-VQ-003 pairing: 53 scored pairs. ref_frames == dist_frames + offset (60 == 53 + 7), so VQ-ALIGN-0003 (counts
    // differ after alignment, §9.3.3) is correctly absent. The coded source times this Annex B stream by its VUI clock
    // (30 fps; x264 writes fixed_frame_rate_flag 0, so SYN-H264-0108) since #1539; before that, an assumed 25 fps.
    CHECK(r.frames_scored == 53);
    CHECK_FALSE(has_diag(r, "VQ-ALIGN-0003"));
  }
  SECTION("swapped: reference = the short stream, distorted = the full one") {
    auto job = run_job(pool, registry, f.stream, f.y4m, "{}");
    const ovt::metrics::AlignmentReport& a = job->alignment();
    CHECK(a.offset_frames == -7);
    CHECK(a.confidence >= 0.5);
    CHECK(a.status == "ok");
    CHECK(job->results().front().frames_scored == 53);
  }
}

TEST_CASE("FR-VQ-003: a distorted stream that ends early raises VQ-ALIGN-0003 beside VQ-ALIGN-0004 (#1556)",
          "[metrics][align][golden][needs-corpus]") {
  const DropFixture f = drop7_fixture();
  // Reference = the 60-frame Y4M. Distorted = its frames 7..56 written losslessly: 50 frames that start 7 frames in and
  // stop 3 frames early. Offset +7, and ref_frames (60) != dist_frames (50) + offset (7), so VQ-ALIGN-0003 fires
  // (§9.3.3). syn_align_drop7 itself cannot show it: its distorted stream runs to the end (60 == 53 + 7).
  std::vector<uint32_t> picks;
  for (uint32_t j = 0; j < 50; ++j) {
    picks.push_back(7 + j);
  }
  const std::string dist = (std::filesystem::temp_directory_path() / "ovt_fr_vq_003_early_end.y4m").string();
  write_picked_y4m(f.y4m, picks, dist);
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_plugin_files()};
  ovt::metrics::register_builtin_kernels(registry);
  auto job = run_job(pool, registry, f.y4m, dist, "{}");
  const ovt::metrics::AlignmentReport& a = job->alignment();
  CHECK(a.offset_frames == 7);
  CHECK(a.confidence >= 0.5);
  CHECK(a.ref_frames == 60);
  CHECK(a.dist_frames == 50);
  const ovt::fb::MetricsResultT& r = job->results().front();
  CHECK(r.frames_scored == 50);
  CHECK(has_diag(r, "VQ-ALIGN-0004"));
  CHECK(has_diag(r, "VQ-ALIGN-0003"));
  CHECK_FALSE(has_diag(r, "VQ-ALIGN-0001"));
  std::filesystem::remove(dist);
}

TEST_CASE("WI-3.592 AT2: two frames duplicated mid-stream raise VQ-ALIGN-0004 and per-GOP re-alignment finds them",
          "[metrics][align][golden][needs-corpus]") {
  const DropFixture f = drop7_fixture();
  // Reference = the coded stream (display frames 0..52 are source frames 7..59, so it has RAPs). Distorted = the
  // same source frames, lossless, with frame 27 shown three times (two inserted duplicates): dist j <-> ref j up to
  // j = 27 and dist j <-> ref j - 2 from j = 30, so the next RAP (display 29 or 30) is where the offset changes.
  std::vector<uint32_t> picks;
  for (uint32_t j = 0; j < 53; ++j) {
    picks.push_back(7 + j);
    if (j == 27) {
      picks.push_back(7 + j);
      picks.push_back(7 + j);
    }
  }
  REQUIRE(picks.size() == 55);
  const std::string dup_path = (std::filesystem::temp_directory_path() / "ovt_wi3592_dup2.y4m").string();
  write_picked_y4m(f.y4m, picks, dup_path);
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_plugin_files()};
  ovt::metrics::register_builtin_kernels(registry);
  auto job = run_job(pool, registry, f.stream, dup_path, R"({"temporal":{"realign_per_gop":true}})");
  std::filesystem::remove(dup_path);
  const ovt::metrics::AlignmentReport& a = job->alignment();
  CHECK(a.offset_frames == 0);
  REQUIRE(a.segments.size() >= 2);
  CHECK(a.segments.front() == std::pair<int, int>{0, 0});
  const bool found = std::any_of(a.segments.begin(), a.segments.end(),
                                 [](const std::pair<int, int>& s) { return s.first > 27 && s.second == -2; });
  CHECK(found);
  CHECK(has_diag(job->results().front(), "VQ-ALIGN-0004"));
}

// The old fixture content (recipe 24 before #1536) changed so little between frames that the offset was found but the
// margin to the next best offset was not: the regression keeps that behaviour. A static textured background with one
// small moving square (6x6, one sample per frame), 7 leading frames dropped; written as lossless Y4M, so it runs in the
// fast lane.
TEST_CASE("WI-3.592 AT2 regression: low-motion content finds +7 but with low_confidence and VQ-ALIGN-0001",
          "[metrics][align][golden][fast]") {
  constexpr uint32_t kLowW = 160;
  constexpr uint32_t kLowH = 90;
  constexpr uint32_t kFrames = 60;
  std::vector<uint8_t> background(static_cast<size_t>(kLowW) * kLowH);
  uint32_t seed = 12345U;
  for (uint8_t& v : background) {
    seed = (seed * 1664525U) + 1013904223U;
    v = static_cast<uint8_t>(64U + (seed >> 26));  // 64..127
  }
  auto frame = [&](uint32_t n) {
    std::vector<uint8_t> y = background;
    const uint32_t x0 = 10 + n;
    for (uint32_t row = 40; row < 46; ++row) {
      for (uint32_t col = x0; col < x0 + 6; ++col) {
        y[(static_cast<size_t>(row) * kLowW) + col] = 235;
      }
    }
    return y;
  };
  auto write = [&](const std::string& path, uint32_t first) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out << "YUV4MPEG2 W" << kLowW << " H" << kLowH << " F30:1 Ip A1:1 C420jpeg\n";
    const std::vector<char> chroma(static_cast<size_t>(kLowW) * kLowH / 2, static_cast<char>(128));
    for (uint32_t n = first; n < kFrames; ++n) {
      const std::vector<uint8_t> y = frame(n);
      out << "FRAME\n";
      out.write(reinterpret_cast<const char*>(y.data()), static_cast<std::streamsize>(y.size()));
      out.write(chroma.data(), static_cast<std::streamsize>(chroma.size()));
    }
    REQUIRE(out.good());
  };
  const std::filesystem::path dir = std::filesystem::temp_directory_path();
  const std::string ref = (dir / "ovt_wi3592_lowmotion_ref.y4m").string();
  const std::string dist = (dir / "ovt_wi3592_lowmotion_dist.y4m").string();
  write(ref, 0);
  write(dist, 7);
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_plugin_files()};
  ovt::metrics::register_builtin_kernels(registry);
  auto job = run_job(pool, registry, ref, dist, "{}");
  std::filesystem::remove(ref);
  std::filesystem::remove(dist);
  const ovt::metrics::AlignmentReport& a = job->alignment();
  CHECK(a.offset_frames == 7);
  CHECK(a.status == "low_confidence");
  CHECK(a.confidence < 0.05);
  CHECK(has_diag(job->results().front(), "VQ-ALIGN-0001"));
}
