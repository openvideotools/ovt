// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the si_ti metric (chapter 9 §9.4.9; WI-4.303): the 2008 definition against FFmpeg's `siti` filter
// (acceptance test 1) and the 2023 definition against siti-tools (acceptance test 2), both on the synthetic clips
// of tests/oracles/siti_clips.py; the kernel against an independent straightforward reference; the first-frame TI,
// the border exclusion, strides, 16-bit samples, the options and the rejected inputs.

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/kernels/si_ti.h"
#include "ovt_metrics_generated.h"

#ifndef OVT_METRICS_GOLDEN_DIR
#error "OVT_METRICS_GOLDEN_DIR must be defined by the build"
#endif

namespace {

using ovt::metrics::si_ti_metric_api;

constexpr uint32_t kW = 64;
constexpr uint32_t kH = 48;
constexpr uint32_t kFrames = 8;

// ---- the clips of tests/oracles/siti_clips.py ------------------------------------------------------------------

uint32_t clip_hash(uint32_t a, uint32_t b, uint32_t x, uint32_t y) {
  uint32_t h = (a * 0x9E3779B1U) ^ (b * 0x85EBCA6BU) ^ (x * 0xC2B2AE35U) ^ (y * 0x27D4EB2FU);
  h ^= h >> 15U;
  h *= 0x2C1B3C6DU;
  h ^= h >> 12U;
  h *= 0x297A2D39U;
  h ^= h >> 15U;
  return h;
}

int64_t luma8(const std::string& clip, uint32_t t, uint32_t x, uint32_t y) {
  const auto xi = static_cast<int64_t>(x);
  const auto yi = static_cast<int64_t>(y);
  const auto ti = static_cast<int64_t>(t);
  if (clip == "ramp") {
    return 16 + (((xi * 3) + (yi * 2) + (ti * 5)) % 219);
  }
  if (clip == "noise") {
    return 16 + (clip_hash(1, t, x, y) % 219U);
  }
  if (clip == "static_noise") {
    return 16 + (clip_hash(2, 0, x, y) % 219U);
  }
  if (clip == "box") {
    const bool inside = xi >= (4 * ti) + 8 && xi < (4 * ti) + 28 && yi >= 10 && yi < 34;
    return 60 + (xi >> 1) + (inside ? 100 : 0);
  }
  // flicker
  return 16 + (((xi * yi) + (7 * ti * (xi ^ yi))) % 219);
}

uint32_t luma(const std::string& clip, uint32_t bits, uint32_t t, uint32_t x, uint32_t y) {
  if (clip == "pq") {
    return static_cast<uint32_t>(64 + (((static_cast<int64_t>(x) * 13) + (static_cast<int64_t>(y) * 7) +
                                        (static_cast<int64_t>(t) * 29) + (clip_hash(4, t, x, y) & 15U)) %
                                       877));
  }
  const int64_t v8 = luma8(clip, t, x, y);
  if (bits == 8) {
    return static_cast<uint32_t>(v8);
  }
  return static_cast<uint32_t>((v8 << 2) | (clip_hash(3, t, x, y) & 3U));
}

// ---- pictures --------------------------------------------------------------------------------------------------

// A 4:2:0 picture whose chroma is constant; the metric must not look at it. `pad` extra bytes end every luma row.
struct Pic {
  std::array<std::vector<uint8_t>, 3> buf;
  ovt_MetricPlanes planes{};
  Pic(uint32_t w, uint32_t h, uint32_t bits, uint8_t transfer, bool full_range, uint32_t pad = 0) {
    planes.struct_size = sizeof(ovt_MetricPlanes);
    planes.planes = 3;
    planes.bit_depth = static_cast<uint8_t>(bits);
    planes.sample_bytes = bits > 8 ? 2 : 1;
    planes.sample_format = OVT_METRIC_SAMPLE_UINT;
    planes.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
    planes.color.struct_size = sizeof(ovt_ColorDescription);
    planes.color.transfer = transfer;
    planes.color.full_range = full_range ? 1 : 0;
    planes.color.bit_depth = static_cast<uint8_t>(bits);
    for (size_t p = 0; p < 3; ++p) {
      const uint32_t pw = p == 0 ? w : (w + 1) / 2;
      const uint32_t ph = p == 0 ? h : (h + 1) / 2;
      const uint32_t stride = (pw * planes.sample_bytes) + (p == 0 ? pad : 0);
      buf[p].assign(static_cast<size_t>(stride) * ph, p == 0 ? 0xA5 : 0x40);
      planes.data[p] = buf[p].data();
      planes.stride_bytes[p] = static_cast<int32_t>(stride);
      planes.width[p] = pw;
      planes.height[p] = ph;
    }
  }
  Pic(const Pic&) = delete;
  Pic& operator=(const Pic&) = delete;
  void set(uint32_t x, uint32_t y, uint32_t v) {
    const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(planes.stride_bytes[0])) +
                       (static_cast<size_t>(x) * planes.sample_bytes);
    buf[0][off] = static_cast<uint8_t>(v & 0xFFU);
    if (planes.sample_bytes == 2) {
      buf[0][off + 1] = static_cast<uint8_t>(v >> 8U);
    }
  }
};

struct Run {
  std::vector<std::array<double, 2>> frames;  // [si, ti] per frame
  std::vector<double> sequence;               // [si_max, ti_max, si_mean, ti_mean]
};

std::vector<double> values_of(const ovt_Buffer& b) {
  const auto* fs = flatbuffers::GetRoot<ovt::fb::FrameScore>(b.data);
  REQUIRE(fs != nullptr);
  const auto* values = fs->values();
  REQUIRE(values != nullptr);
  return {values->begin(), values->end()};
}

Run run_pictures(const std::string& options, const std::vector<const Pic*>& pics) {
  const ovt_MetricApi* api = si_ti_metric_api();
  ovt_Metric* m = nullptr;
  REQUIRE(api->create(options.c_str(), &m) == OVT_OK);
  Run run;
  int32_t index = 0;
  for (const Pic* pic : pics) {
    ovt_Buffer out{nullptr, 0};
    REQUIRE(api->score(m, nullptr, &pic->planes, ovt_FrameId{index, index}, &out) == OVT_OK);
    REQUIRE(out.data != nullptr);
    const auto v = values_of(out);
    REQUIRE(v.size() == 2);
    run.frames.push_back({v[0], v[1]});
    ++index;
  }
  ovt_Buffer fin{nullptr, 0};
  REQUIRE(api->finish(m, &fin) == OVT_OK);
  if (fin.data != nullptr) {
    run.sequence = values_of(fin);
  }
  api->destroy(m);
  return run;
}

struct Case {
  std::string clip;
  uint32_t bits;
  uint8_t transfer;
  bool full_range;
  std::string definition;
  std::string domain;
};

// The CASES table of siti_clips.py.
const std::map<std::string, Case>& cases() {
  static const std::map<std::string, Case> table = [] {
    std::map<std::string, Case> t;
    for (const std::string clip : {"ramp", "noise", "static_noise", "box", "flicker"}) {
      t[clip + "_8_2008"] = {clip, 8, 1, false, "2008", "pq"};
      t[clip + "_sdr8_pq"] = {clip, 8, 1, false, "2023", "pq"};
      t[clip + "_sdr8_pu21"] = {clip, 8, 1, false, "2023", "pu21"};
    }
    t["noise_10_2008"] = {"noise", 10, 1, false, "2008", "pq"};
    t["box_8full_2008"] = {"box", 8, 1, true, "2008", "pq"};
    t["flicker_sdr10_pq"] = {"flicker", 10, 1, false, "2023", "pq"};
    t["box_sdr8full_pu21"] = {"box", 8, 1, true, "2023", "pu21"};
    t["pq_hdr10_pq"] = {"pq", 10, 16, false, "2023", "pq"};
    t["pq_hdr10_pu21"] = {"pq", 10, 16, false, "2023", "pu21"};
    t["ramp_hlg10_pq"] = {"ramp", 10, 18, false, "2023", "pq"};
    t["ramp_hlg10_pu21"] = {"ramp", 10, 18, false, "2023", "pu21"};
    return t;
  }();
  return table;
}

Run run_case(const Case& c) {
  std::vector<std::unique_ptr<Pic>> pics;
  std::vector<const Pic*> ptrs;
  for (uint32_t t = 0; t < kFrames; ++t) {
    auto pic = std::make_unique<Pic>(kW, kH, c.bits, c.transfer, c.full_range);
    for (uint32_t y = 0; y < kH; ++y) {
      for (uint32_t x = 0; x < kW; ++x) {
        pic->set(x, y, luma(c.clip, c.bits, t, x, y));
      }
    }
    ptrs.push_back(pic.get());
    pics.push_back(std::move(pic));
  }
  const std::string options = R"({"definition":")" + c.definition + R"(","domain":")" + c.domain + R"("})";
  return run_pictures(options, ptrs);
}

nlohmann::json load_golden(const char* name) {
  std::ifstream in(std::string(OVT_METRICS_GOLDEN_DIR) + "/" + name);
  REQUIRE(in.good());
  return nlohmann::json::parse(in);
}

void check_case_params(const nlohmann::json& g, const Case& c) {
  CHECK(g.at("clip").get<std::string>() == c.clip);
  CHECK(g.at("bits").get<uint32_t>() == c.bits);
  CHECK(g.at("definition").get<std::string>() == c.definition);
  if (g.contains("full_range")) {
    CHECK(g.at("full_range").get<bool>() == c.full_range);
  }
}

}  // namespace

TEST_CASE("si_ti descriptor, registration and options", "[metrics][si_ti][fast]") {
  const auto* api = si_ti_metric_api();
  std::string id;
  std::string err;
  const auto bytes = ovt::metrics::validate_metric_api(api, &id, err);
  REQUIRE(bytes.has_value());
  const auto* d = flatbuffers::GetRoot<ovt::fb::MetricDescriptor>(bytes->data());
  REQUIRE(d->id() != nullptr);
  CHECK(d->id()->str() == "si_ti");
  CHECK(d->kind() == ovt::fb::MetricKind::NoReference);
  CHECK(d->domain() == ovt::fb::WorkingDomain::CodeValue);
  REQUIRE(d->outputs() != nullptr);
  REQUIRE(d->outputs()->size() == 2);
  CHECK(d->outputs()->Get(0)->str() == "si");
  CHECK(d->outputs()->Get(1)->str() == "ti");
  CHECK_FALSE(d->per_plane());
  CHECK(d->temporal_unit_frames() == 1);

  ovt::metrics::PluginRegistry reg(ovt::metrics::PluginRegistry::Options{
      .ovt_metric_path = "", .ovt_plugin_path = "", .defaults = std::vector<std::string>{}});
  ovt::metrics::register_builtin_kernels(reg);
  CHECK(reg.find("si_ti") != nullptr);

  ovt_Metric* m = nullptr;
  for (const char* ok : {"{}", R"({"definition":"2008"})", R"({"definition":"2023","domain":"pu21"})"}) {
    REQUIRE(api->create(ok, &m) == OVT_OK);
    api->destroy(m);
  }
  m = nullptr;
  for (const char* bad : {R"({"definition":"2010"})", R"({"domain":"srgb"})", R"({"definition":2008})",
                          R"({"bogus":"x"})", "[]", "not json"}) {
    CHECK(api->create(bad, &m) == OVT_E_INVALID_ARG);
    CHECK(m == nullptr);
  }
}

// WI-4.303 acceptance test 1: five clips, the 2008 definition, within 1e-3 of FFmpeg `siti`.
TEST_CASE("si_ti 2008 matches FFmpeg siti on five clips", "[metrics][si_ti][fast]") {
  const auto golden = load_golden("si_ti_ffmpeg.json");
  REQUIRE(golden.at("frames").get<uint32_t>() == kFrames);
  size_t checked = 0;
  for (const auto& [name, c] : cases()) {
    if (c.definition != "2008") {
      continue;
    }
    {
      INFO("case " << name);
      const auto& g = golden.at("cases").at(name);
      check_case_params(g, c);
      const Run run = run_case(c);
      REQUIRE(run.frames.size() == kFrames);
      // FFmpeg prints the per-frame values with 2 decimals; frame 0's TI is 0 there and NaN here (§9.4.9).
      CHECK(std::isnan(run.frames[0][1]));
      for (uint32_t t = 0; t < kFrames; ++t) {
        CHECK(run.frames[t][0] == Catch::Approx(g.at("frames")[t].at("si").get<double>()).margin(0.0051).epsilon(0));
        if (t > 0) {
          CHECK(run.frames[t][1] == Catch::Approx(g.at("frames")[t].at("ti").get<double>()).margin(0.0051).epsilon(0));
        }
      }
      // The sequence values: the summary FFmpeg prints with 6 decimals. Its TI average counts frame 0 as 0.
      const auto& s = g.at("summary");
      REQUIRE(run.sequence.size() == 4);
      CHECK(run.sequence[0] == Catch::Approx(s.at("si_max").get<double>()).margin(1e-3).epsilon(0));
      CHECK(run.sequence[1] == Catch::Approx(s.at("ti_max").get<double>()).margin(1e-3).epsilon(0));
      CHECK(run.sequence[2] == Catch::Approx(s.at("si_avg").get<double>()).margin(1e-3).epsilon(0));
      const double ti_avg_without_first = s.at("ti_avg").get<double>() * kFrames / (kFrames - 1);
      CHECK(run.sequence[3] == Catch::Approx(ti_avg_without_first).margin(1e-3).epsilon(0));
      ++checked;
    }
  }
  CHECK(checked == 7);
}

// WI-4.303 acceptance test 2: the 2023 definition within 1e-3 of siti-tools, on the SDR clips (pq and pu21 domains)
// and on a PQ clip. The kernel agrees to double precision, so the check is 1e-6.
TEST_CASE("si_ti 2023 matches siti-tools in the pq and pu21 domains", "[metrics][si_ti][fast]") {
  const auto golden = load_golden("si_ti_siti_tools.json");
  REQUIRE(golden.at("frames").get<uint32_t>() == kFrames);
  size_t checked = 0;
  for (const auto& [name, c] : cases()) {
    if (c.definition != "2023") {
      continue;
    }
    {
      INFO("case " << name);
      const auto& g = golden.at("cases").at(name);
      check_case_params(g, c);
      CHECK(g.at("transfer").get<int>() == c.transfer);
      CHECK(g.at("full_range").get<bool>() == c.full_range);
      CHECK(g.at("domain").get<std::string>() == c.domain);
      const Run run = run_case(c);
      REQUIRE(run.frames.size() == kFrames);
      CHECK(std::isnan(run.frames[0][1]));
      CHECK(g.at("ti")[0].is_null());
      double si_sum = 0;
      double ti_sum = 0;
      double si_max = 0;
      double ti_max = 0;
      for (uint32_t t = 0; t < kFrames; ++t) {
        const double si = g.at("si")[t].get<double>();
        CHECK(run.frames[t][0] == Catch::Approx(si).margin(1e-6).epsilon(0));
        si_sum += si;
        si_max = std::max(si_max, si);
        if (t > 0) {
          const double ti = g.at("ti")[t].get<double>();
          CHECK(run.frames[t][1] == Catch::Approx(ti).margin(1e-6).epsilon(0));
          ti_sum += ti;
          ti_max = std::max(ti_max, ti);
        }
      }
      REQUIRE(run.sequence.size() == 4);
      CHECK(run.sequence[0] == Catch::Approx(si_max).margin(1e-6).epsilon(0));
      CHECK(run.sequence[1] == Catch::Approx(ti_max).margin(1e-6).epsilon(0));
      CHECK(run.sequence[2] == Catch::Approx(si_sum / kFrames).margin(1e-6).epsilon(0));
      CHECK(run.sequence[3] == Catch::Approx(ti_sum / (kFrames - 1)).margin(1e-6).epsilon(0));
      ++checked;
    }
  }
  CHECK(checked == 16);
}

namespace {

// An independent reference of the 2008 definition: the textbook 3x3 Sobel on the interior, two-pass population std.
double pop_std(const std::vector<double>& v) {
  double mean = 0;
  for (const double e : v) {
    mean += e;
  }
  mean /= static_cast<double>(v.size());
  double acc = 0;
  for (const double e : v) {
    acc += (e - mean) * (e - mean);
  }
  return std::sqrt(acc / static_cast<double>(v.size()));
}

double reference_si(const std::vector<double>& pix, uint32_t w, uint32_t h) {
  const auto at = [&](uint32_t x, uint32_t y) { return pix[(static_cast<size_t>(y) * w) + x]; };
  std::vector<double> mags;
  for (uint32_t y = 1; y + 1 < h; ++y) {
    for (uint32_t x = 1; x + 1 < w; ++x) {
      const double gx = -at(x - 1, y - 1) + at(x + 1, y - 1) - (2 * at(x - 1, y)) + (2 * at(x + 1, y)) -
                        at(x - 1, y + 1) + at(x + 1, y + 1);
      const double gy = -at(x - 1, y - 1) - (2 * at(x, y - 1)) - at(x + 1, y - 1) + at(x - 1, y + 1) +
                        (2 * at(x, y + 1)) + at(x + 1, y + 1);
      mags.push_back(std::sqrt((gx * gx) + (gy * gy)));
    }
  }
  return pop_std(mags);
}

double reference_ti(const std::vector<double>& cur, const std::vector<double>& prev) {
  std::vector<double> diff(cur.size());
  for (size_t i = 0; i < diff.size(); ++i) {
    diff[i] = cur[i] - prev[i];  // the whole frame, border included
  }
  return pop_std(diff);
}

struct Shape {
  uint32_t w, h, bits, pad;
};

// Fills `pic` with random code values; returns the 8-bit luma the reference works on, expanded to full range for
// limited-range input as FFmpeg's siti does.
std::vector<double> fill_random(Pic& pic, const Shape& s, bool full, std::mt19937& rng) {
  std::vector<double> v8(static_cast<size_t>(s.w) * s.h);
  for (uint32_t y = 0; y < s.h; ++y) {
    for (uint32_t x = 0; x < s.w; ++x) {
      const uint32_t code = static_cast<uint32_t>(rng()) & ((1U << s.bits) - 1U);
      pic.set(x, y, code);
      const int y8 = static_cast<int>(code >> (s.bits - 8U));
      v8[(static_cast<size_t>(y) * s.w) + x] = full ? y8 : (255 * std::clamp(y8 - 16, 0, 219)) / 219;
    }
  }
  return v8;
}

}  // namespace

TEST_CASE("si_ti 2008 agrees with a direct reference on random pictures, strides and 16-bit samples",
          "[metrics][si_ti][fast]") {
  std::mt19937 rng(20261223);  // NOLINT(cert-msc32-c,cert-msc51-cpp): a fixed seed makes the case reproducible
  for (const Shape s :
       {Shape{17, 9, 8, 0}, Shape{31, 12, 8, 13}, Shape{20, 11, 10, 6}, Shape{3, 3, 8, 0}, Shape{9, 7, 16, 2}}) {
    for (const bool full : {true, false}) {
      INFO(s.w << "x" << s.h << " " << s.bits << " bit, row padding " << s.pad << ", full range " << full);
      std::vector<std::unique_ptr<Pic>> pics;
      std::vector<const Pic*> ptrs;
      std::vector<std::vector<double>> v8;
      for (int f = 0; f < 3; ++f) {
        pics.push_back(std::make_unique<Pic>(s.w, s.h, s.bits, 1, full, s.pad));
        v8.push_back(fill_random(*pics.back(), s, full, rng));
        ptrs.push_back(pics.back().get());
      }
      const Run run = run_pictures(R"({"definition":"2008"})", ptrs);
      CHECK(std::isnan(run.frames[0][1]));
      for (size_t f = 0; f < 3; ++f) {
        CHECK(run.frames[f][0] == Catch::Approx(reference_si(v8[f], s.w, s.h)).margin(1e-9).epsilon(0));
        if (f > 0) {
          CHECK(run.frames[f][1] == Catch::Approx(reference_ti(v8[f], v8[f - 1])).margin(1e-9).epsilon(0));
        }
      }
    }
  }
}

TEST_CASE("si_ti reports the first frame's TI as NaN and the sequence of one frame", "[metrics][si_ti][fast]") {
  Pic flat(8, 8, 8, 1, true);
  Pic bright(8, 8, 8, 1, true);
  for (uint32_t y = 0; y < 8; ++y) {
    for (uint32_t x = 0; x < 8; ++x) {
      flat.set(x, y, 90);
      bright.set(x, y, 90 + (x >= 4 ? 50 : 0));
    }
  }
  const Run one = run_pictures(R"({"definition":"2008"})", {&flat});
  REQUIRE(one.frames.size() == 1);
  CHECK(one.frames[0][0] == 0.0);  // a flat picture has no gradient
  CHECK(std::isnan(one.frames[0][1]));
  REQUIRE(one.sequence.size() == 4);
  CHECK(one.sequence[0] == 0.0);
  CHECK(std::isnan(one.sequence[1]));  // no TI maximum or mean for one frame
  CHECK(one.sequence[2] == 0.0);
  CHECK(std::isnan(one.sequence[3]));

  const Run two = run_pictures(R"({"definition":"2008"})", {&flat, &bright});
  CHECK(std::isnan(two.frames[0][1]));
  CHECK(two.frames[1][0] > 0.0);
  // The difference picture is 0 on the left half and 50 on the right: population std 25.
  CHECK(two.frames[1][1] == Catch::Approx(25.0).margin(1e-9).epsilon(0));
  CHECK(two.sequence[1] == two.frames[1][1]);
  CHECK(two.sequence[3] == two.frames[1][1]);
  CHECK(two.sequence[0] == two.frames[1][0]);
  CHECK(two.sequence[2] == Catch::Approx(two.frames[1][0] / 2.0).margin(1e-9).epsilon(0));

  // 3 x 3: one interior pixel, the std of a single magnitude is 0; the border is excluded from SI, included in TI.
  Pic tiny(3, 3, 8, 1, true);
  Pic tiny2(3, 3, 8, 1, true);
  for (uint32_t y = 0; y < 3; ++y) {
    for (uint32_t x = 0; x < 3; ++x) {
      tiny.set(x, y, 50);
      tiny2.set(x, y, 50);
    }
  }
  tiny2.set(0, 0, 80);  // a corner: the middle pixel's 3x3 window contains it
  const Run t = run_pictures(R"({"definition":"2008"})", {&tiny, &tiny2});
  CHECK(t.frames[0][0] == 0.0);
  CHECK(t.frames[1][0] == 0.0);
  CHECK(t.frames[1][1] > 0.0);
}

TEST_CASE("si_ti never calls for a reference and rejects pictures it cannot score", "[metrics][si_ti][fast]") {
  const auto* api = si_ti_metric_api();
  ovt_Metric* m = nullptr;
  REQUIRE(api->create("{}", &m) == OVT_OK);
  Pic ok(16, 16, 8, 1, false);
  Pic ref(16, 16, 8, 1, false);
  ovt_Buffer out{nullptr, 0};
  // A reference, if the host passed one, is ignored.
  CHECK(api->score(m, &ref.planes, &ok.planes, ovt_FrameId{0, 0}, &out) == OVT_OK);
  CHECK(api->score(m, nullptr, nullptr, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  CHECK(api->score(nullptr, nullptr, &ok.planes, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  CHECK(api->score(m, nullptr, &ok.planes, ovt_FrameId{1, 1}, nullptr) == OVT_E_INVALID_ARG);
  // The format must not change inside a sequence.
  Pic other_size(18, 16, 8, 1, false);
  CHECK(api->score(m, nullptr, &other_size.planes, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  Pic other_depth(16, 16, 10, 1, false);
  CHECK(api->score(m, nullptr, &other_depth.planes, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  Pic other_transfer(16, 16, 8, 16, false);
  CHECK(api->score(m, nullptr, &other_transfer.planes, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  Pic other_range(16, 16, 8, 1, true);
  CHECK(api->score(m, nullptr, &other_range.planes, ovt_FrameId{1, 1}, &out) == OVT_E_INVALID_ARG);
  // Too small for a Sobel window, and not a code-value picture.
  Pic small(2, 8, 8, 1, false);
  ovt_Metric* m2 = nullptr;
  REQUIRE(api->create("{}", &m2) == OVT_OK);
  CHECK(api->score(m2, nullptr, &small.planes, ovt_FrameId{0, 0}, &out) == OVT_E_INVALID_ARG);
  Pic floaty(16, 16, 8, 1, false);
  floaty.planes.sample_format = OVT_METRIC_SAMPLE_FLOAT32;
  CHECK(api->score(m2, nullptr, &floaty.planes, ovt_FrameId{0, 0}, &out) == OVT_E_INVALID_ARG);
  // finish() of an instance that scored nothing has no sequence score.
  CHECK(api->finish(m2, &out) == OVT_OK);
  CHECK(out.data == nullptr);
  api->destroy(m);
  api->destroy(m2);
}
