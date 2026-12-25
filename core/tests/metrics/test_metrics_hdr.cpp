// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// Tests of the HDR domain metrics pu21_psnr and pu21_ssim (chapter 9 §9.4.10; WI-4.301a, acceptance test 1): the
// Octave run of gfxdisp/pu21 (tests/oracles/run_pu21.m) on a synthetic linear-light pair, the maps, the options and
// the job's VQ-HDR-0001. de_itp (acceptance tests 2 and 3) is WI-4.301b. The hidden "[pu21-dump]" case writes the
// linear-light planes of a Y4M pair for the Octave run of the acceptance-test-1 record
// (docs/acceptance/wi/WI-4.301.md).

#include <flatbuffers/flatbuffers.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/kernels/psnr_metric.h"
#include "metrics/kernels/pu21_metrics.h"
#include "ovt/abi/metric_v1.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_metrics_generated.h"

namespace {

using namespace ovt::metrics;
using Json = nlohmann::json;

Json read_json(const std::string& name) {
  std::ifstream in(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / name);
  REQUIRE(in.good());
  return Json::parse(in);
}

// Three float32 planes of w x h samples in one domain.
struct FloatPic {
  uint32_t w = 0, h = 0;
  std::array<std::vector<float>, 3> p;
  [[nodiscard]] ovt_MetricPlanes planes(uint8_t domain, uint8_t primaries = 9) const {
    ovt_MetricPlanes m{};
    m.struct_size = sizeof(m);
    m.planes = 3;
    for (size_t i = 0; i < 3; ++i) {
      m.data[i] = reinterpret_cast<const uint8_t*>(p.at(i).data());
      m.stride_bytes[i] = static_cast<int32_t>(w * 4);
      m.width[i] = w;
      m.height[i] = h;
    }
    m.bit_depth = 32;
    m.sample_bytes = 4;
    m.sample_format = OVT_METRIC_SAMPLE_FLOAT32;
    m.domain = domain;
    m.color.struct_size = sizeof(ovt_ColorDescription);
    m.color.primaries = primaries;
    m.color.transfer = 16;
    m.color.matrix = 9;
    m.display_peak_nits = 1000.0;
    return m;
  }
};

FloatPic sized(uint32_t w, uint32_t h) {
  FloatPic f;
  f.w = w;
  f.h = h;
  for (auto& q : f.p) {
    q.assign(static_cast<size_t>(w) * h, 0.0F);
  }
  return f;
}

// The linear-light pattern pair of tests/oracles/run_pu21.m ("pattern").
std::array<FloatPic, 2> pu21_pattern() {
  constexpr uint32_t w = 96;
  constexpr uint32_t h = 64;
  std::array<FloatPic, 2> out = {sized(w, h), sized(w, h)};
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        const double r = std::pow(10.0, -1.0 + (4.0 * x / (w - 1))) * (1.0 + (0.3 * std::sin((0.7 * y) + c)));
        const auto rf = static_cast<float>(r);
        const size_t i = (static_cast<size_t>(y) * w) + x;
        out[0].p.at(c)[i] = rf;
        out[1].p.at(c)[i] =
            static_cast<float>(static_cast<double>(rf) * (1.0 + (0.05 * std::cos((0.9 * x) + (0.4 * y) + c))));
      }
    }
  }
  return out;
}

// One metric instance of an ABI table.
class Instance {
 public:
  Instance(const ovt_MetricApi* api, const std::string& options) : api_(api) {
    REQUIRE(api_->create(options.c_str(), &m_) == OVT_OK);
  }
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;
  Instance(Instance&&) = delete;
  Instance& operator=(Instance&&) = delete;
  ~Instance() { api_->destroy(m_); }
  ovt_status score(const ovt_MetricPlanes& r, const ovt_MetricPlanes& d, int32_t index = 0) {
    ovt_Buffer out{};
    const ovt_status st = api_->score(m_, &r, &d, ovt_FrameId{index, index}, &out);
    if (st == OVT_OK) {
      REQUIRE(out.data != nullptr);
      const auto* fs = flatbuffers::GetRoot<ovt::fb::FrameScore>(out.data);
      values.assign(fs->values()->begin(), fs->values()->end());
      map_id = fs->map_blob_id() != nullptr ? fs->map_blob_id()->str() : std::string();
    }
    return st;
  }
  std::vector<double> values;
  std::string map_id;

 private:
  const ovt_MetricApi* api_;
  ovt_Metric* m_ = nullptr;
};

class CaptureSink final : public MapSink {
 public:
  CaptureSink() { set_map_sink(this); }
  CaptureSink(const CaptureSink&) = delete;
  CaptureSink& operator=(const CaptureSink&) = delete;
  CaptureSink(CaptureSink&&) = delete;
  CaptureSink& operator=(CaptureSink&&) = delete;
  ~CaptureSink() override { set_map_sink(nullptr); }
  void put(const std::string& blob_id, std::vector<uint8_t> ovtmap) override {
    const std::scoped_lock lock(mu_);
    blobs[blob_id] = std::move(ovtmap);
  }
  std::map<std::string, std::vector<uint8_t>> blobs;

 private:
  std::mutex mu_;
};

double map_value(const std::vector<uint8_t>& blob, size_t i) {
  float v = 0.0F;
  std::memcpy(&v, blob.data() + kOvtMapHeaderSize + (i * 4), sizeof v);
  return static_cast<double>(v);
}

uint32_t map_u32(const std::vector<uint8_t>& blob, size_t at) {
  uint32_t v = 0;
  std::memcpy(&v, blob.data() + at, sizeof v);
  return v;
}

}  // namespace

TEST_CASE("WI-4.301 AT1: pu21_psnr and pu21_ssim equal the Octave run of gfxdisp/pu21",
          "[metrics][hdr][fast][golden]") {
  // run_pu21.m pattern: 96 x 64 BT.2020 linear light; the corpus pair's run is the WI-4.301 acceptance record.
  const Json g = read_json("pu21_pattern_octave.json").at("frames").at(0);
  const auto pair = pu21_pattern();
  const ovt_MetricPlanes r = pair[0].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  const ovt_MetricPlanes d = pair[1].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  Instance psnr(pu21_psnr_metric_api(), R"({"channels":["y","r","g","b"]})");
  REQUIRE(psnr.score(r, d) == OVT_OK);
  REQUIRE(psnr.values.size() == 4);
  const std::array<const char*, 4> names = {"y", "r", "g", "b"};
  for (size_t c = 0; c < 4; ++c) {
    INFO(names.at(c));
    CHECK(std::abs(psnr.values.at(c) - g.at(names.at(c)).get<double>()) <= 1e-3);
  }
  Instance ssim(pu21_ssim_metric_api(), "{}");
  REQUIRE(ssim.score(r, d) == OVT_OK);
  CHECK(std::abs(ssim.values.at(0) - g.at("ssim_y").get<double>()) <= 1e-4);
  CHECK(std::isnan(ssim.values.at(1)));  // r, g, b are not selected by default
}

TEST_CASE("pu21 metrics: identical pictures, defaults, options and inputs", "[metrics][hdr][fast]") {
  const auto pair = pu21_pattern();
  const ovt_MetricPlanes r = pair[0].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  SECTION("identical pictures give psnr_max_db and SSIM 1") {
    Instance psnr(pu21_psnr_metric_api(), R"({"psnr_max_db":80})");
    REQUIRE(psnr.score(r, r) == OVT_OK);
    CHECK(psnr.values.at(0) == 80.0);
    CHECK(std::isnan(psnr.values.at(3)));
    Instance ssim(pu21_ssim_metric_api(), R"({"channels":["g"]})");
    REQUIRE(ssim.score(r, r) == OVT_OK);
    CHECK(std::isnan(ssim.values.at(0)));
    CHECK(std::abs(ssim.values.at(2) - 1.0) <= 1e-6);
  }
  SECTION("the descriptor records the peak and asks for linear light") {
    const ovt_Buffer b = pu21_psnr_metric_api()->descriptor();
    const auto* d = flatbuffers::GetRoot<ovt::fb::MetricDescriptor>(b.data);
    CHECK(d->id()->str() == "pu21_psnr");
    CHECK(d->domain() == ovt::fb::WorkingDomain::LinearLight);
    CHECK(d->version()->str().find("peak=256") != std::string::npos);
  }
  SECTION("bad options are rejected") {
    ovt_Metric* m = nullptr;
    for (const char* o :
         {R"({"channels":[]})", R"({"channels":["u"]})", R"({"map_block":12})", R"({"x":1})", R"({"psnr_max_db":0})"}) {
      INFO(o);
      CHECK(pu21_psnr_metric_api()->create(o, &m) == OVT_E_INVALID_ARG);
    }
    CHECK(pu21_ssim_metric_api()->create(R"({"psnr_max_db":60})", &m) == OVT_E_INVALID_ARG);
  }
  SECTION("primaries without luminance weights and other domains are refused") {
    Instance psnr(pu21_psnr_metric_api(), "{}");
    const ovt_MetricPlanes p3 = pair[0].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT, 12);
    CHECK(psnr.score(p3, p3) == OVT_E_UNSUPPORTED);
    const ovt_MetricPlanes pu = pair[0].planes(OVT_METRIC_DOMAIN_PU21);
    CHECK(psnr.score(pu, pu) == OVT_E_INVALID_ARG);
  }
  SECTION("BT.709 primaries use the BT.709 luminance weights") {
    Instance a(pu21_psnr_metric_api(), "{}");
    Instance b(pu21_psnr_metric_api(), "{}");
    const ovt_MetricPlanes d = pair[1].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
    REQUIRE(a.score(r, d) == OVT_OK);
    REQUIRE(b.score(pair[0].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT, 1),
                    pair[1].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT, 1)) == OVT_OK);
    CHECK(a.values.at(0) != b.values.at(0));
  }
}

TEST_CASE("pu21 metrics: per-block maps of the y channel", "[metrics][hdr][fast]") {
  const auto pair = pu21_pattern();
  const ovt_MetricPlanes r = pair[0].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  const ovt_MetricPlanes d = pair[1].planes(OVT_METRIC_DOMAIN_LINEAR_LIGHT);
  const CaptureSink sink;
  Instance psnr(pu21_psnr_metric_api(), R"({"map_block":32})");
  REQUIRE(psnr.score(r, d, 7) == OVT_OK);
  CHECK(psnr.map_id == "pu21_psnr/y/000007/32");
  Instance ssim(pu21_ssim_metric_api(), R"({"map_block":64})");
  REQUIRE(ssim.score(r, d, 7) == OVT_OK);
  CHECK(ssim.map_id == "pu21_ssim/y/000007/64");
  REQUIRE(sink.blobs.size() == 2);
  const auto& pm = sink.blobs.at("pu21_psnr/y/000007/32");
  CHECK(map_u32(pm, 8) == 3);   // ceil(96 / 32)
  CHECK(map_u32(pm, 12) == 2);  // ceil(64 / 32)
  for (size_t i = 0; i < 6; ++i) {
    CHECK(map_value(pm, i) > 20.0);
  }
  const auto& sm = sink.blobs.at("pu21_ssim/y/000007/64");
  REQUIRE(map_u32(sm, 8) == 2);
  // The mean of the window values in each block, weighted by the block's sample count, is the frame's SSIM.
  const double weighted = ((map_value(sm, 0) * 64.0 * 64.0) + (map_value(sm, 1) * 32.0 * 64.0)) / (96.0 * 64.0);
  CHECK(std::abs(weighted - ssim.values.at(0)) <= 1e-5);
  Instance rgb_only(pu21_psnr_metric_api(), R"({"channels":["r"],"map_block":16})");
  REQUIRE(rgb_only.score(r, d) == OVT_OK);
  CHECK(rgb_only.map_id.empty());  // maps cover the y channel only
}

namespace {

// A temporary file, removed at scope end.
class TempFile {
 public:
  explicit TempFile(const std::vector<uint8_t>& bytes) {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("ovt_hdr_" + std::to_string(std::random_device{}()) + "_" + std::to_string(++counter) + ".yuv");
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(TempFile&&) = delete;
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

// Two 16 x 16 yuv420p10le frames, luma `luma` + (i mod 5), chroma 512.
std::vector<uint8_t> raw10(uint32_t luma) {
  std::vector<uint8_t> out;
  for (int f = 0; f < 2; ++f) {
    for (int i = 0; i < 384; ++i) {
      const uint32_t v = i < 256 ? luma + static_cast<uint32_t>(i % 5) : 512U;
      out.push_back(static_cast<uint8_t>(v & 0xFFU));
      out.push_back(static_cast<uint8_t>(v >> 8U));
    }
  }
  return out;
}

PluginRegistry::Options no_files() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string();
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

}  // namespace

TEST_CASE("WI-4.301: a job without a display model for an untagged transfer fails with VQ-HDR-0001",
          "[metrics][hdr][job][fast]") {
  const TempFile ref(raw10(400));
  const TempFile dist(raw10(402));
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_files()};
  register_builtin_kernels(registry);
  for (const char* id : {"pu21_psnr", "pu21_ssim"}) {
    INFO(id);
    JobSpec spec;
    spec.ref_path = ref.path();
    spec.ref_raw_format = "16x16:yuv420p10le:25";
    spec.dist_path = dist.path();
    spec.dist_raw_format = "16x16:yuv420p10le:25";
    spec.metrics.push_back({id, "{}"});
    spec.threads = 1;
    std::vector<JobEvent> events;
    auto job = MetricJob::create(spec, pool, [&events](const JobEvent& e) { events.push_back(e); }, registry);
    CHECK(job->run(nullptr) != OVT_OK);
    REQUIRE(!events.empty());
    CHECK(events.back().message.find("VQ-HDR-0001") != std::string::npos);

    spec.normalization_json = R"({"display_model":{"preset":"pq_1000"}})";
    events.clear();
    auto ok = MetricJob::create(spec, pool, [&events](const JobEvent& e) { events.push_back(e); }, registry);
    const ovt_status st = ok->run(nullptr);
    INFO((events.empty() ? std::string() : events.back().message));
    REQUIRE(st == OVT_OK);
    REQUIRE(ok->results().size() == 1);
    CHECK(ok->results().front().frames.size() == 2);
  }
}

namespace {

// The hidden dump metric: writes the linear-light planes it receives as <dir>/{ref,dist}_<k>.f32.
std::string g_dump_dir;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): set by the hidden test only

std::vector<uint8_t> make_dump_descriptor() {
  flatbuffers::FlatBufferBuilder fbb(256);
  const auto id = fbb.CreateString("test_dump_linear");
  ovt::fb::MetricDescriptorBuilder d(fbb);
  d.add_id(id);
  d.add_kind(ovt::fb::MetricKind::FullReference);
  d.add_domain(ovt::fb::WorkingDomain::LinearLight);
  fbb.Finish(d.Finish());
  return std::vector<uint8_t>(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
}

ovt_Buffer dump_descriptor() noexcept {
  try {
    static const std::vector<uint8_t> bytes = make_dump_descriptor();
    return ovt_Buffer{bytes.data(), bytes.size()};
  } catch (...) {
    return ovt_Buffer{nullptr, 0};
  }
}
ovt_status dump_create(const char* /*options*/, ovt_Metric** out) noexcept {
  *out = reinterpret_cast<ovt_Metric*>(&g_dump_dir);
  return OVT_OK;
}
void dump_destroy(ovt_Metric* /*m*/) noexcept {}
void dump_planes(const ovt_MetricPlanes& m, const std::string& path) {
  std::ofstream out(path, std::ios::binary);
  for (size_t p = 0; p < 3; ++p) {
    for (uint32_t y = 0; y < m.height[p]; ++y) {
      out.write(reinterpret_cast<const char*>(m.data[p] + (static_cast<ptrdiff_t>(y) * m.stride_bytes[p])),
                static_cast<std::streamsize>(m.width[p]) * 4);
    }
  }
}
ovt_status dump_score(ovt_Metric* /*m*/, const ovt_MetricPlanes* ref, const ovt_MetricPlanes* dist, ovt_FrameId id,
                      ovt_Buffer* out) noexcept {
  dump_planes(*ref, g_dump_dir + "/ref_" + std::to_string(id.display_index) + ".f32");
  dump_planes(*dist, g_dump_dir + "/dist_" + std::to_string(id.display_index) + ".f32");
  *out = ovt_Buffer{nullptr, 0};
  return OVT_OK;
}
ovt_status dump_finish(ovt_Metric* /*m*/, ovt_Buffer* out) noexcept {
  *out = ovt_Buffer{nullptr, 0};
  return OVT_OK;
}
constexpr ovt_MetricApi kDumpApi = {
    sizeof(ovt_MetricApi), OVT_METRIC_ABI_VERSION, dump_descriptor, dump_create, dump_destroy, dump_score, dump_finish};

}  // namespace

// Acceptance-test-1 record helper (not run by ctest): OVT_PU21_REF / OVT_PU21_DIST name a Y4M pair, OVT_PU21_DUMP_DIR
// an empty directory, OVT_PU21_NORM optionally the NormalizationConfig. Scores the first 8 frames with pu21_psnr (all
// channels) and pu21_ssim and writes ovt.json, the linear-light planes and meta.json for `run_pu21.m <pu21> files <dir>
// <out.json>`; docs/acceptance/wi/WI-4.301.md.
TEST_CASE("pu21 dump: linear-light planes and OVT scores of a Y4M pair for the Octave record",
          "[.][manual][metrics][pu21-dump]") {
  const char* ref = std::getenv("OVT_PU21_REF");       // NOLINT(concurrency-mt-unsafe)
  const char* dist = std::getenv("OVT_PU21_DIST");     // NOLINT(concurrency-mt-unsafe)
  const char* dir = std::getenv("OVT_PU21_DUMP_DIR");  // NOLINT(concurrency-mt-unsafe)
  REQUIRE(ref != nullptr);
  REQUIRE(dist != nullptr);
  REQUIRE(dir != nullptr);
  g_dump_dir = dir;
  ovt::jobs::Pool pool{1};
  PluginRegistry registry{no_files()};
  register_builtin_kernels(registry);
  REQUIRE(registry.register_builtin(&kDumpApi, "(test)") == OVT_OK);
  JobSpec spec;
  spec.ref_path = ref;
  spec.dist_path = dist;
  spec.frame_begin = 0;
  spec.frame_end = 8;
  spec.threads = 1;
  // Y4M carries no colour description: the pair is BT.2020 PQ (recipe 58), shown on a pq_1000 display.
  const char* norm_env = std::getenv("OVT_PU21_NORM");  // NOLINT(concurrency-mt-unsafe)
  spec.normalization_json = norm_env != nullptr
                                ? norm_env
                                : R"({"colour":{"assume_unknown_as":{"primaries":9,"transfer":16,"matrix":9}},)"
                                  R"("display_model":{"preset":"pq_1000"}})";
  spec.metrics.push_back({"pu21_psnr", R"({"channels":["y","r","g","b"]})"});
  spec.metrics.push_back({"pu21_ssim", "{}"});
  spec.metrics.push_back({"test_dump_linear", "{}"});
  std::vector<JobEvent> events;
  auto job = MetricJob::create(spec, pool, [&events](const JobEvent& e) { events.push_back(e); }, registry);
  const ovt_status st = job->run(nullptr);
  INFO((events.empty() ? std::string() : events.back().message));
  REQUIRE(st == OVT_OK);
  Json doc = Json::object();
  for (const auto& r : job->results()) {
    Json frames = Json::array();
    for (const auto& f : r.frames) {
      frames.push_back(f->values);
    }
    doc[r.descriptor->id] = frames;
  }
  const auto& first = job->results().front();
  std::ifstream probe(std::string(dir) + "/ref_0.f32", std::ios::binary | std::ios::ate);
  const auto bytes = static_cast<uint64_t>(probe.tellg());
  const Json norm = Json::parse(first.normalization);
  doc["normalization"] = norm;
  std::ofstream(std::string(dir) + "/ovt.json") << doc.dump(1) << "\n";
  const uint64_t samples = bytes / 12;
  // The width is in the Y4M header; meta.json takes it from the caller (OVT_PU21_WIDTH, default 1920).
  const char* wenv = std::getenv("OVT_PU21_WIDTH");  // NOLINT(concurrency-mt-unsafe)
  const uint64_t width = wenv != nullptr ? std::strtoull(wenv, nullptr, 10) : 1920U;
  std::ofstream(std::string(dir) + "/meta.json")
      << Json{{"width", width}, {"height", samples / width}, {"frames", first.frames.size()}, {"primaries", 9}}.dump()
      << "\n";
}
