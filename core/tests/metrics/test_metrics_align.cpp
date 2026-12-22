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

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "metrics/align/signature.h"
#include "metrics/align/temporal.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/normalize/normalization_config.h"
#include "ovt/cxx/jobs.hpp"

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
