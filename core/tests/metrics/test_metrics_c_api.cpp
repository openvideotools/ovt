// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-3.300: ovt/metrics.h through libovt_core, the way a consumer links it. Acceptance test 3: with the example
// plugin on $OVT_METRIC_PATH, ovt_metrics_list_descriptors() contains id `example`. The environment variable is
// set before the first API call of this process, which is when the registry singleton scans.

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ovt/jobs.h"
#include "ovt/metrics.h"
#include "ovt/status.h"
#include "ovt_metrics_generated.h"

namespace {

void point_registry_at_example_plugin() {
  static const bool done = [] {
    const std::string dir = std::string(OVT_EXAMPLE_METRIC_ROOT) + "/example";
    // NOLINTNEXTLINE(concurrency-mt-unsafe): before any thread exists
    setenv("OVT_METRIC_PATH", dir.c_str(), 1);
    // Keep the platform defaults and any $OVT_PLUGIN_PATH of the machine out of the test.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    setenv("OVT_PLUGIN_PATH", "/nonexistent/ovt/plugins", 1);
    return true;
  }();
  (void)done;
}

struct Events {
  std::vector<std::string> states;
  static void on_event(const char* event_json, void* user) {
    auto* self = static_cast<Events*>(user);
    self->states.push_back(nlohmann::json::parse(event_json).at("state").get<std::string>());
  }
};

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("ovt_metrics_list_descriptors contains the example plugin", "[metrics][c_api][fast]") {
  // Acceptance test 3.
  point_registry_at_example_plugin();
  ovt_Buffer buf{};
  REQUIRE(ovt_metrics_list_descriptors(&buf) == OVT_OK);
  REQUIRE(buf.data != nullptr);
  REQUIRE(buf.size > 0);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the documented terminator
  CHECK(buf.data[buf.size] == 0);
  const std::string text(reinterpret_cast<const char*>(buf.data), buf.size);
  const auto doc = nlohmann::json::parse(text);
  REQUIRE(doc.is_array());
  bool found = false;
  for (const auto& d : doc) {
    if (d.at("id") == "example") {
      found = true;
      CHECK(d.at("kind") == "FullReference");
      CHECK(d.at("outputs") == nlohmann::json::array({"score"}));
    }
  }
  CHECK(found);
  ovt_buffer_free(&buf);
  CHECK(buf.data == nullptr);
  CHECK(buf.size == 0);
  CHECK(ovt_metrics_list_descriptors(nullptr) == OVT_E_INVALID_ARG);
}

TEST_CASE("ovt_metrics_job_* runs the skeleton job and returns an OVTR report", "[metrics][c_api][fast]") {
  point_registry_at_example_plugin();
  Events events;
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(R"({"reference":"/tmp/ref.y4m","distorted":["/tmp/dist.mp4"],"metrics":[]})",
                                 &Events::on_event, &events, &job) == OVT_OK);
  REQUIRE(job != nullptr);
  ovt_Buffer report{};
  CHECK(ovt_metrics_job_results(job, &report) == OVT_E_INVALID_ARG);  // not Done yet
  CHECK(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  CHECK(events.states == std::vector<std::string>{"Probing", "Aligning", "Scoring", "Pooling", "Done"});
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  REQUIRE(report.data != nullptr);
  CHECK(flatbuffers::BufferHasIdentifier(report.data, ovt::fb::MetricsReportIdentifier(), /*size_prefixed=*/true));
  flatbuffers::Verifier verifier(report.data, report.size);
  CHECK(ovt::fb::VerifySizePrefixedMetricsReportBuffer(verifier));
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data);
  CHECK(r->schema_version() == 1);
  REQUIRE(r->results() != nullptr);
  CHECK(r->results()->empty());
  CHECK(r->reference_name()->str() == "ref.y4m");
  CHECK(r->distorted_name()->str() == "dist.mp4");
  CHECK(r->ovt_version()->str().rfind("ovt ", 0) == 0);
  ovt_buffer_free(&report);

  ovt_Buffer alignment{};
  REQUIRE(ovt_metrics_job_alignment(job, &alignment) == OVT_OK);
  const auto a = nlohmann::json::parse(reinterpret_cast<const char*>(alignment.data));
  CHECK(a.at("offset_frames") == 0);
  CHECK(a.at("status") == "fixed");
  ovt_buffer_free(&alignment);
  CHECK(ovt_metrics_job_run(job, nullptr) == OVT_E_INVALID_ARG);  // runs once
  ovt_metrics_job_release(job);
  ovt_metrics_job_release(nullptr);
}

TEST_CASE("ovt_metrics_job_create rejects bad specs and run reports probing failures", "[metrics][c_api][fast]") {
  point_registry_at_example_plugin();
  ovt_MetricsJob* job = nullptr;
  CHECK(ovt_metrics_job_create(nullptr, nullptr, nullptr, &job) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_job_create("{}", nullptr, nullptr, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_job_create(R"({"distorted":"d.mp4","nope":1})", nullptr, nullptr, &job) == OVT_E_INVALID_ARG);
  CHECK(job == nullptr);
  CHECK(ovt_metrics_job_create(R"({"distorted":["a","b"]})", nullptr, nullptr, &job) == OVT_E_UNSUPPORTED);

  SECTION("a metric job whose inputs do not exist fails in Probing (WI-3.321 opens them there)") {
    REQUIRE(ovt_metrics_job_create(R"({"reference":"r","distorted":"d","metrics":["example"]})", nullptr, nullptr,
                                   &job) == OVT_OK);
    CHECK(ovt_metrics_job_run(job, nullptr) == OVT_E_IO);
    ovt_metrics_job_release(job);
  }
  SECTION("an unknown metric id fails in Probing") {
    REQUIRE(ovt_metrics_job_create(R"({"distorted":"d","metrics":["nosuch"]})", nullptr, nullptr, &job) == OVT_OK);
    CHECK(ovt_metrics_job_run(job, nullptr) == OVT_E_INVALID_ARG);
    ovt_metrics_job_release(job);
  }
  SECTION("a bad NormalizationConfig fails in Probing") {
    REQUIRE(ovt_metrics_job_create(R"({"distorted":"d","normalize":{"scale":{"kernel":"nearest"}}})", nullptr, nullptr,
                                   &job) == OVT_OK);
    Events events;
    CHECK(ovt_metrics_job_run(job, nullptr) == OVT_E_INVALID_ARG);
    ovt_metrics_job_release(job);
  }
  SECTION("a cancelled job") {
    ovt_Job* cancel = nullptr;
    REQUIRE(ovt_job_create(&cancel) == OVT_OK);
    ovt_job_cancel(cancel);
    REQUIRE(ovt_metrics_job_create(R"({"distorted":"d"})", nullptr, nullptr, &job) == OVT_OK);
    CHECK(ovt_metrics_job_run(job, cancel) == OVT_E_CANCELLED);
    ovt_metrics_job_release(job);
    ovt_job_free(cancel);
  }
}

namespace {

// A raw yuv420p file of `frames` W×H pictures of pseudo-random samples (seed `seed`, spread `amplitude`).
class RawInput {
 public:
  RawInput(uint32_t w, uint32_t h, uint32_t frames, uint32_t seed, uint32_t amplitude) {
    path_ = std::filesystem::temp_directory_path() /
            ("ovt_metrics_c_api_" + std::to_string(std::random_device{}()) + ".yuv");
    std::vector<uint8_t> bytes(static_cast<size_t>(w) * h * 3 / 2 * frames);
    uint32_t x = seed;
    for (uint8_t& b : bytes) {
      x = (x * 1664525U) + 1013904223U;
      b = static_cast<uint8_t>(60 + ((x >> 24U) % amplitude));
    }
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  RawInput(const RawInput&) = delete;
  RawInput& operator=(const RawInput&) = delete;
  RawInput(RawInput&&) = delete;
  RawInput& operator=(RawInput&&) = delete;
  ~RawInput() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

}  // namespace

static_assert(sizeof(ovt_MapBlobHeader) == 32, "the §9.4.7 header layout");
static_assert(offsetof(ovt_MapBlobHeader, blocks_w) == 8);
static_assert(offsetof(ovt_MapBlobHeader, block_size) == 16);
static_assert(offsetof(ovt_MapBlobHeader, value_min) == 20);
static_assert(offsetof(ovt_MapBlobHeader, reserved) == 28);

// WI-3.316 acceptance test 1: a 1080p pair scored with map_block = 16 gives a 120 × 68 map through ovt_metrics_map.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("ovt_metrics_map returns the 120 x 68 psnr map of a 1080p frame at map_block 16 (WI-3.316 AT1)",
          "[metrics][c_api][maps][fast]") {
  point_registry_at_example_plugin();
  const RawInput ref(1920, 1080, 1, 1, 40);
  const RawInput dist(1920, 1080, 1, 1, 52);
  const nlohmann::json spec = {{"reference", ref.path()},
                               {"distorted", dist.path()},
                               {"ref_raw_format", "1920x1080:yuv420p:25"},
                               {"dist_raw_format", "1920x1080:yuv420p:25"},
                               {"metrics", {{{"id", "psnr"}, {"options", {{"map_block", 16}}}}}},
                               {"normalize", {{"temporal", {{"mode", "fixed"}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  flatbuffers::Verifier verifier(report.data, report.size);
  REQUIRE(ovt::fb::VerifySizePrefixedMetricsReportBuffer(verifier));
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
  REQUIRE(r->frames()->size() == 1);
  const auto* f = r->frames()->Get(0);
  REQUIRE(f->map_blob_id() != nullptr);
  CHECK(f->map_blob_id()->str() == "psnr/y/000000/16");
  CHECK(f->map_block_size() == 16);
  REQUIRE(r->maps() != nullptr);
  CHECK(r->maps()->size() == 3);  // y, u, v

  ovt_MapView view{};
  ovt_Buffer storage{};
  REQUIRE(ovt_metrics_map(job, f->map_blob_id()->c_str(), &view, &storage) == OVT_OK);
  CHECK(view.struct_size == sizeof(ovt_MapView));
  REQUIRE(view.header != nullptr);
  CHECK(std::string_view(static_cast<const char*>(view.header->magic), 8) == "OVTMAP01");
  CHECK(view.header->blocks_w == 120);
  CHECK(view.header->blocks_h == 68);
  CHECK(view.header->block_size == 16);
  CHECK(view.header->component == 0);
  CHECK(view.header->value_kind == 0);                                      // PSNR: higher is better
  CHECK(view.values == reinterpret_cast<const float*>(storage.data + 32));  // NOLINT(*-pointer-arithmetic)
  constexpr size_t kBlocks = size_t{120} * 68;
  CHECK(storage.size == 32 + (kBlocks * sizeof(float)));
  // Every block of a full-picture pair holds a finite PSNR (no edge block is outside the picture at 1920 × 1080 / 16
  // = 120 × 67.5: the last row covers 8 lines, still inside).
  size_t finite = 0;
  for (size_t b = 0; b < kBlocks; ++b) {
    if (std::isfinite(view.values[b])) {  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): a C view
      ++finite;
    }
  }
  CHECK(finite == kBlocks);
  // The chroma map of the same frame is under the same key with another component.
  ovt_MapView u{};
  ovt_Buffer u_storage{};
  REQUIRE(ovt_metrics_map(job, "psnr/u/000000/16", &u, &u_storage) == OVT_OK);
  CHECK(u.header->blocks_w == 120);
  CHECK(u.header->blocks_h == 68);
  CHECK(u.header->component == 1);
  ovt_buffer_free(&u_storage);
  ovt_buffer_free(&storage);
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
}
