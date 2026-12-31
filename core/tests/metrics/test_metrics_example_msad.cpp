// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.318: the example third-party metric plugin plugins/ovt-metric-example (libovt_metric_msad), built out of tree by
// the custom target ovt_metric_example_out_of_tree into OVT_METRIC_EXAMPLE_DIR. The registry loads it like any user
// plugin (acceptance test 1 at the registry level; the `ovt plugins --metrics` form is in
// cli/tests/test_plugins_cmd.cpp), every buffer it returns goes through the real FlatBuffers verifier, and acceptance
// test 2 compares it with the FFmpeg `msad` filter on the Netflix pair (golden
// core/tests/metrics/golden/msad_netflix_src01_576x324.json, made by tests/oracles/run_ffmpeg_msad.py). The plugin is
// written from the definition in its header comment, not ported.

#include <flatbuffers/flatbuffers.h>

#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "metrics/host/plugin_registry.h"
#include "metrics_golden_suite.hpp"
#include "ovt/abi/metric_v1.h"
#include "ovt_metrics_generated.h"

namespace {

using ovt::metrics::MetricPlugin;
using ovt::metrics::PluginRegistry;
using ovt::test::metrics_suite::Picture;

#if defined(__APPLE__)
const std::string kExt = ".dylib";
#else
const std::string kExt = ".so";
#endif

// A registry that searches only the directory the example was built into.
PluginRegistry::Options only_example() {
  PluginRegistry::Options o;
  o.ovt_metric_path = std::string(OVT_METRIC_EXAMPLE_DIR);
  o.ovt_plugin_path = std::string();
  o.defaults = std::vector<std::string>{};
  return o;
}

// The loaded example; the registry keeps the library mapped for the rest of the process.
const MetricPlugin& example() {
  static PluginRegistry reg(only_example());
  const std::vector<const MetricPlugin*> plugins = reg.plugins();
  REQUIRE(plugins.size() == 1);
  REQUIRE(reg.rejections().empty());
  return *plugins.front();
}

// A FrameScore the plugin returned, checked with the FlatBuffers verifier (alignment, bounds) before it is read.
const ovt::fb::FrameScore* verified_score(const ovt_Buffer& b) {
  REQUIRE(b.data != nullptr);
  flatbuffers::Verifier v(b.data, b.size);
  const auto* fs = flatbuffers::GetRoot<ovt::fb::FrameScore>(b.data);
  REQUIRE(fs->Verify(v));
  if (fs->values() != nullptr) {  // the verifier does not insist on it, UBSan does: doubles sit on 8-byte addresses
    CHECK(std::bit_cast<std::uintptr_t>(fs->values()->data()) % alignof(double) == 0);
  }
  return fs;
}

struct Instance {
  const ovt_MetricApi* api;
  ovt_Metric* m = nullptr;
  explicit Instance(const ovt_MetricApi* a, const char* options = "{}") : api(a) {
    REQUIRE(api->create(options, &m) == OVT_OK);
  }
  Instance(const Instance&) = delete;
  Instance& operator=(const Instance&) = delete;
  Instance(Instance&&) = delete;
  Instance& operator=(Instance&&) = delete;
  ~Instance() { api->destroy(m); }
};

void fill(Picture& p, uint32_t value) {
  for (auto& plane : p.buf) {
    for (uint8_t& b : plane) {
      b = static_cast<uint8_t>(value);
    }
  }
}

}  // namespace

TEST_CASE("the example plugin loads as msad with a verified descriptor",
          "[metrics][plugin][msad][fast]") {  // WI-3.318 acceptance test 1, registry level
  const MetricPlugin& p = example();
  CHECK(p.id == "msad");
  CHECK(p.path.find("libovt_metric_msad" + kExt) != std::string::npos);
  REQUIRE(p.api != nullptr);
  CHECK(p.api->abi_version == OVT_METRIC_ABI_VERSION);
  const ovt_Buffer d = p.api->descriptor();
  flatbuffers::Verifier v(d.data, d.size);
  const auto* desc = flatbuffers::GetRoot<ovt::fb::MetricDescriptor>(d.data);
  REQUIRE(desc->Verify(v));
  CHECK(desc->id()->str() == "msad");
  CHECK(desc->kind() == ovt::fb::MetricKind::FullReference);
  CHECK(desc->domain() == ovt::fb::WorkingDomain::CodeValue);
  CHECK(desc->per_plane());
  CHECK_FALSE(desc->higher_is_better());
  CHECK(desc->range_min() == 0.0);
  CHECK(desc->range_max() == 1.0);
  CHECK(desc->temporal_unit_frames() == 1);
  REQUIRE(desc->outputs() != nullptr);
  REQUIRE(desc->outputs()->size() == 1);
  CHECK(desc->outputs()->Get(0)->str() == "score");
  CHECK(desc->license()->str() == "MIT");
  CHECK(desc->version()->str() == "1.0.0");
  CHECK(p.api->descriptor().data == d.data);  // static, stable bytes (ABI: valid until the library is unloaded)
}

TEST_CASE("msad scores known differences exactly and rejects bad input", "[metrics][plugin][msad][fast]") {
  const ovt_MetricApi* api = example().api;
  Picture ref(8, 4, 8);
  Picture dist(8, 4, 8);
  fill(ref, 100);
  fill(dist, 110);

  SECTION("8-bit 4:2:0, per frame and sequence") {
    const Instance inst(api);
    ovt_Buffer out{};
    REQUIRE(api->score(inst.m, &ref.planes, &dist.planes, ovt_FrameId{3, 1}, &out) == OVT_OK);
    const ovt::fb::FrameScore* fs = verified_score(out);
    REQUIRE(fs->values()->size() == 3);
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(fs->values()->Get(i) == 10.0 / 255.0);
    }
    REQUIRE(fs->frame() != nullptr);
    CHECK(fs->frame()->decode_index() == 3);
    CHECK(fs->frame()->display_index() == 1);
    CHECK(fs->ref_frame() == nullptr);  // the host fills ref_frame, never the plugin
    fill(dist, 100);
    REQUIRE(api->score(inst.m, &ref.planes, &dist.planes, ovt_FrameId{4, 2}, &out) == OVT_OK);
    CHECK(verified_score(out)->values()->Get(0) == 0.0);
    REQUIRE(api->finish(inst.m, &out) == OVT_OK);
    const ovt::fb::FrameScore* seq = verified_score(out);
    CHECK(seq->frame() == nullptr);  // the sequence-level score has no frame (rule 3)
    REQUIRE(seq->values()->size() == 3);
    CHECK(seq->values()->Get(1) == (10.0 / 255.0) / 2.0);
  }

  SECTION("10-bit samples are two bytes little-endian and normalised by 1023") {
    Picture r10(8, 4, 10);
    Picture d10(8, 4, 10);
    for (size_t p = 0; p < 3; ++p) {
      for (size_t i = 0; i + 1 < r10.buf.at(p).size(); i += 2) {
        r10.buf.at(p)[i] = 0x00;  // 0x0300 = 768
        r10.buf.at(p)[i + 1] = 0x03;
        d10.buf.at(p)[i] = 0xff;  // 0x03ff = 1023
        d10.buf.at(p)[i + 1] = 0x03;
      }
    }
    const Instance inst(api);
    ovt_Buffer out{};
    REQUIRE(api->score(inst.m, &r10.planes, &d10.planes, ovt_FrameId{0, 0}, &out) == OVT_OK);
    CHECK(verified_score(out)->values()->Get(2) == 255.0 / 1023.0);
  }

  SECTION("a 4:0:0 picture gives one value") {
    ovt_MetricPlanes r = ref.planes;
    ovt_MetricPlanes d = dist.planes;
    r.planes = 1;
    d.planes = 1;
    const Instance inst(api);
    ovt_Buffer out{};
    REQUIRE(api->score(inst.m, &r, &d, ovt_FrameId{0, 0}, &out) == OVT_OK);
    CHECK(verified_score(out)->values()->size() == 1);
  }

  SECTION("the same input gives the same bytes (determinism)") {
    std::vector<uint8_t> first;
    for (int run = 0; run < 2; ++run) {
      const Instance inst(api);
      ovt_Buffer out{};
      REQUIRE(api->score(inst.m, &ref.planes, &dist.planes, ovt_FrameId{0, 0}, &out) == OVT_OK);
      std::vector<uint8_t> bytes(out.data, out.data + out.size);
      if (run == 0) {
        first = std::move(bytes);
      } else {
        CHECK(bytes == first);
      }
    }
  }

  SECTION("finish before any frame returns no sequence score") {
    const Instance inst(api);
    ovt_Buffer out{};
    CHECK(api->finish(inst.m, &out) == OVT_OK);
    CHECK(out.data == nullptr);
  }

  SECTION("unknown option keys, a missing reference and mismatched pictures are OVT_E_INVALID_ARG") {
    ovt_Metric* m = nullptr;
    CHECK(api->create("{\"unknown\":1}", &m) == OVT_E_INVALID_ARG);  // ABI rule 6
    CHECK(api->create("[]", &m) == OVT_E_INVALID_ARG);
    CHECK(api->create(" { } ", &m) == OVT_OK);
    api->destroy(m);
    const Instance inst(api);
    ovt_Buffer out{};
    CHECK(api->score(inst.m, nullptr, &dist.planes, ovt_FrameId{0, 0}, &out) == OVT_E_INVALID_ARG);
    Picture other(16, 4, 8);
    CHECK(api->score(inst.m, &ref.planes, &other.planes, ovt_FrameId{0, 0}, &out) == OVT_E_INVALID_ARG);
    ovt_MetricPlanes linear = dist.planes;
    linear.domain = OVT_METRIC_DOMAIN_LINEAR_LIGHT;
    CHECK(api->score(inst.m, &ref.planes, &linear, ovt_FrameId{0, 0}, &out) == OVT_E_INVALID_ARG);
  }
}

// WI-3.318 acceptance test 2: msad equals FFmpeg's msad filter within 1e-4 on the Netflix pair, per frame and plane.
TEST_CASE("msad equals FFmpeg msad on the Netflix pair", "[metrics][plugin][msad][golden][needs-corpus]") {
  const ovt_MetricApi* api = example().api;
  std::ifstream gf(std::filesystem::path(OVT_METRICS_GOLDEN_DIR) / "msad_netflix_src01_576x324.json");
  REQUIRE(gf);
  const auto golden = nlohmann::json::parse(gf);
  const Instance inst(api);
  const uint32_t n = ovt::test::metrics_suite::for_each_frame(
      ovt::test::metrics_suite::kPairs.at(0), [&](uint32_t i, const Picture& r, const Picture& d) {
        ovt_Buffer out{};
        REQUIRE(api->score(inst.m, &r.planes, &d.planes, ovt_FrameId{static_cast<int32_t>(i), static_cast<int32_t>(i)},
                           &out) == OVT_OK);
        const ovt::fb::FrameScore* fs = verified_score(out);
        const auto& g = golden.at("frames").at(i);
        REQUIRE(fs->values()->size() == 3);
        CHECK(std::fabs(fs->values()->Get(0) - g.at("y").get<double>()) <= 1e-4);
        CHECK(std::fabs(fs->values()->Get(1) - g.at("u").get<double>()) <= 1e-4);
        CHECK(std::fabs(fs->values()->Get(2) - g.at("v").get<double>()) <= 1e-4);
      });
  CHECK(n == 48);
  CHECK(n == golden.at("frames").size());
}
