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
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ovt/abi/metric_v1.h"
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

// WI-4.309: the override through the C API, before run() and after Done (the module test covers the cancel → set →
// run sequence of §9.10 item 2).
TEST_CASE("ovt_metrics_job_set_alignment fixes the alignment of a job and the alignment JSON lists segments",
          "[metrics][c_api][fast]") {
  point_registry_at_example_plugin();
  CHECK(ovt_metrics_job_set_alignment(nullptr, 1, 0, 0) == OVT_E_INVALID_ARG);
  Events events;
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(R"({"reference":"/tmp/ref.y4m","distorted":["/tmp/dist.mp4"],"metrics":[],)"
                                 R"("normalize":{"temporal":{"search_frames":12}}})",
                                 &Events::on_event, &events, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_set_alignment(job, 5, 1, -1) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  CHECK(events.states == std::vector<std::string>{"Probing", "Aligning", "Scoring", "Pooling", "Done"});
  ovt_Buffer alignment{};
  REQUIRE(ovt_metrics_job_alignment(job, &alignment) == OVT_OK);
  const std::string text(reinterpret_cast<const char*>(alignment.data), alignment.size);
  CHECK(text == R"({"confidence":0.0,"offset_frames":5,"segments":[],"shift_x":1,"shift_y":-1,"status":"fixed"})");
  ovt_buffer_free(&alignment);
  // After Done the override re-arms the job for one more run (ruling on #2141, item 3); results are gone meanwhile.
  CHECK(ovt_metrics_job_run(job, nullptr) == OVT_E_INVALID_ARG);
  REQUIRE(ovt_metrics_job_set_alignment(job, 2, 0, 0) == OVT_OK);
  ovt_Buffer report{};
  CHECK(ovt_metrics_job_results(job, &report) == OVT_E_INVALID_ARG);  // back in Created
  CHECK(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  ovt_buffer_free(&report);
  REQUIRE(ovt_metrics_job_alignment(job, &alignment) == OVT_OK);
  CHECK(nlohmann::json::parse(reinterpret_cast<const char*>(alignment.data)).at("offset_frames") == 2);
  ovt_buffer_free(&alignment);
  ovt_metrics_job_release(job);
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
  // 8-bit 4:2:0 frames, or 4:0:0 (one plane) with `gray`.
  RawInput(uint32_t w, uint32_t h, uint32_t frames, uint32_t seed, uint32_t amplitude, bool gray = false) {
    path_ = std::filesystem::temp_directory_path() /
            ("ovt_metrics_c_api_" + std::to_string(std::random_device{}()) + ".yuv");
    std::vector<uint8_t> bytes(gray ? static_cast<size_t>(w) * h * frames
                                    : static_cast<size_t>(w) * h * 3 / 2 * frames);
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
  CHECK(view.header->value_kind == 0);  // PSNR: higher is better
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the values follow the 32-byte header
  CHECK(view.values == reinterpret_cast<const float*>(storage.data + 32));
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

namespace {

std::vector<uint8_t> read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> view_bytes(const ovt_PlaneView& v) {
  std::vector<uint8_t> out;
  const size_t row = size_t{v.width} * v.sample_bytes;
  for (uint32_t y = 0; y < v.height; ++y) {
    const uint8_t* begin =
        v.data + (static_cast<size_t>(y) * v.stride_bytes);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    out.insert(out.end(), begin, begin + row);               // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  }
  return out;
}

}  // namespace

// WI-3.316b acceptance test 3 at the C boundary: ovt_metrics_job_planes for frame 10 gives the planes the kernels
// scored (8-bit 4:2:0 raw in, CodeValue out: the tenth frame of the distorted file, byte for byte), in one buffer.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("ovt_metrics_job_planes returns the normalised planes of frame 10 in one buffer (WI-3.316b AT3)",
          "[metrics][c_api][planes][fast]") {
  point_registry_at_example_plugin();
  constexpr uint32_t kW = 64;
  constexpr uint32_t kH = 32;
  constexpr size_t kFrameBytes = size_t{kW} * kH * 3 / 2;
  const RawInput ref(kW, kH, 12, 7, 40);
  const RawInput dist(kW, kH, 12, 7, 52);
  const nlohmann::json spec = {
      {"reference", ref.path()},
      {"distorted", dist.path()},
      {"ref_raw_format", "64x32:yuv420p:25"},
      {"dist_raw_format", "64x32:yuv420p:25"},
      {"metrics", {"psnr"}},
      {"normalize", {{"temporal", {{"mode", "fixed"}}}, {"display_model", {{"preset", "bt1886_100"}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  ovt_PlanePair pair{};
  ovt_Buffer storage{};
  // Before the run: refused, nothing allocated.
  CHECK(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_CODE_VALUE, &pair, &storage) == OVT_E_INVALID_ARG);
  CHECK(storage.data == nullptr);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);

  SECTION("CodeValue planes of frame 10") {
    REQUIRE(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_CODE_VALUE, &pair, &storage) == OVT_OK);
    CHECK(pair.struct_size == sizeof(ovt_PlanePair));
    CHECK(pair.planes == 3);
    CHECK(storage.size == 2 * kFrameBytes);
    const std::vector<uint8_t> dist_file = read_file(dist.path());
    REQUIRE(dist_file.size() == 12 * kFrameBytes);
    std::vector<uint8_t> got;
    for (const ovt_PlaneView& v : pair.dist) {
      CHECK(v.struct_size == sizeof(ovt_PlaneView));
      CHECK(v.bit_depth == 8);
      CHECK(v.sample_bytes == 1);
      CHECK(v.is_signed == 0);
      CHECK(v.stage == 0);
      CHECK(v.stride_bytes == v.width);
      REQUIRE(v.data != nullptr);
      CHECK(v.data >= storage.data);
      CHECK(v.data + (size_t{v.stride_bytes} * v.height) <=
            storage.data + storage.size);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
      const std::vector<uint8_t> plane = view_bytes(v);
      got.insert(got.end(), plane.begin(), plane.end());
    }
    CHECK(pair.dist[0].width == kW);
    CHECK(pair.dist[0].height == kH);
    CHECK(pair.dist[1].width == kW / 2);
    CHECK(pair.dist[2].height == kH / 2);
    CHECK(pair.dist[0].plane == 0);
    CHECK(pair.dist[2].plane == 2);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the tenth frame of the raw file
    const std::vector<uint8_t> frame10(dist_file.data() + (10 * kFrameBytes), dist_file.data() + (11 * kFrameBytes));
    CHECK(got == frame10);
    // The reference planes are the first half of the storage, the distorted ones follow.
    CHECK(pair.ref[0].data == storage.data);
    CHECK(pair.dist[0].data == storage.data + kFrameBytes);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    CHECK(view_bytes(pair.ref[0]) != view_bytes(pair.dist[0]));
    const std::vector<uint8_t> first(
        storage.data, storage.data + storage.size);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    ovt_buffer_free(&storage);
    // Twice: the same bytes (§0.7.5).
    ovt_PlanePair again{};
    ovt_Buffer again_storage{};
    REQUIRE(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_CODE_VALUE, &again, &again_storage) == OVT_OK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the whole buffer
    CHECK(std::vector<uint8_t>(again_storage.data, again_storage.data + again_storage.size) == first);
    ovt_buffer_free(&again_storage);
  }
  SECTION("LinearLight: float32 4:4:4 planes, is_signed set") {
    REQUIRE(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_LINEAR_LIGHT, &pair, &storage) == OVT_OK);
    CHECK(pair.planes == 3);
    CHECK(storage.size == size_t{2} * 3 * kW * kH * 4);
    for (const ovt_PlaneView& v : pair.dist) {
      CHECK(v.width == kW);
      CHECK(v.height == kH);
      CHECK(v.bit_depth == 32);
      CHECK(v.sample_bytes == 4);
      CHECK(v.is_signed == 1);
      CHECK(v.stride_bytes == kW * 4);
      CHECK(reinterpret_cast<uintptr_t>(v.data) % 4 == 0);
    }
    ovt_buffer_free(&storage);
  }
  SECTION("bad arguments") {
    CHECK(ovt_metrics_job_planes(nullptr, 10, 0, &pair, &storage) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_job_planes(job, 10, 0, nullptr, &storage) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_job_planes(job, 10, 0, &pair, nullptr) == OVT_E_INVALID_ARG);
    CHECK(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_MODEL_RGB + 1, &pair, &storage) == OVT_E_INVALID_ARG);
    CHECK(storage.data == nullptr);
    CHECK(ovt_metrics_job_planes(job, 12, 0, &pair, &storage) == OVT_E_INVALID_ARG);
    CHECK(storage.data == nullptr);
    const ovt_Buffer err = ovt_last_error();
    REQUIRE(err.data != nullptr);
    CHECK(std::string_view(reinterpret_cast<const char*>(err.data), err.size).find("not a scored pair") !=
          std::string_view::npos);
  }
  ovt_metrics_job_release(job);
}

// WI-3.316b: a 4:0:0 input has one plane a side; the other two views are NULL (ovt_PlanePair.planes == 1).
TEST_CASE("ovt_metrics_job_planes of a 4:0:0 input reports one plane a side (WI-3.316b)",
          "[metrics][c_api][planes][fast]") {
  point_registry_at_example_plugin();
  constexpr uint32_t kW = 48;
  constexpr uint32_t kH = 16;
  const RawInput ref(kW, kH, 12, 11, 40, /*gray=*/true);
  const RawInput dist(kW, kH, 12, 11, 52, /*gray=*/true);
  const nlohmann::json spec = {
      {"reference", ref.path()},
      {"distorted", dist.path()},
      {"ref_raw_format", "48x16:gray:25"},
      {"dist_raw_format", "48x16:gray:25"},
      {"metrics", {"psnr"}},
      {"normalize", {{"temporal", {{"mode", "fixed"}}}, {"display_model", {{"preset", "bt1886_100"}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_PlanePair pair{};
  ovt_Buffer storage{};
  SECTION("CodeValue: one 8-bit plane a side") {
    REQUIRE(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_CODE_VALUE, &pair, &storage) == OVT_OK);
    CHECK(pair.planes == 1);
    CHECK(storage.size == size_t{2} * kW * kH);
    CHECK(pair.ref[0].data == storage.data);
    CHECK(pair.dist[0].data ==
          storage.data + (size_t{kW} * kH));  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    CHECK(pair.dist[0].width == kW);
    CHECK(pair.dist[0].height == kH);
    CHECK(pair.dist[0].sample_bytes == 1);
    const std::vector<uint8_t> dist_file = read_file(dist.path());
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic): the tenth frame of the raw file
    const std::vector<uint8_t> frame10(dist_file.data() + (10 * size_t{kW} * kH),
                                       dist_file.data() + (11 * size_t{kW} * kH));
    CHECK(view_bytes(pair.dist[0]) == frame10);
    // The absent planes: NULL data, numbered, zero-sized, struct_size set.
    for (const uint8_t i : {uint8_t{1}, uint8_t{2}}) {
      CHECK(pair.ref[i].data == nullptr);
      CHECK(pair.dist[i].data == nullptr);
      CHECK(pair.ref[i].struct_size == sizeof(ovt_PlaneView));
      CHECK(pair.dist[i].plane == i);
      CHECK(pair.dist[i].width == 0);
      CHECK(pair.dist[i].height == 0);
    }
    ovt_buffer_free(&storage);
  }
  SECTION("LinearLight: the RGB-like domains are three float32 planes even from 4:0:0 (ovt_MetricPlanes)") {
    REQUIRE(ovt_metrics_job_planes(job, 10, OVT_METRIC_DOMAIN_LINEAR_LIGHT, &pair, &storage) == OVT_OK);
    CHECK(pair.planes == 3);
    CHECK(storage.size == size_t{2} * 3 * kW * kH * 4);
    CHECK(pair.dist[2].sample_bytes == 4);
    CHECK(pair.dist[2].is_signed == 1);
    CHECK(pair.dist[2].data != nullptr);
    ovt_buffer_free(&storage);
  }
  ovt_metrics_job_release(job);
}

// WI-4.307 acceptance test 1 at the C boundary: a NoReference `cambi` job on a banding-heavy raw clip with
// `heatmaps_path`, scored on two threads, has a map for every scored frame and scale; FrameScore.map_blob_id names the
// first scale's, ovt_metrics_map reads every one back, and no private directory is left behind.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("ovt_metrics_map returns the cambi heat maps of every scored frame (WI-4.307 AT1)",
          "[metrics][c_api][maps][cambi][fast]") {
  point_registry_at_example_plugin();
  constexpr uint32_t kW = 352;
  constexpr uint32_t kH = 288;
  constexpr uint32_t kFrames = 4;
  const auto root =
      std::filesystem::temp_directory_path() / ("ovt_cambi_job_" + std::to_string(std::random_device{}()));
  std::filesystem::create_directories(root);
  const auto clip = root / "bands.yuv";
  {
    std::vector<uint8_t> bytes(size_t{kW} * kH * 3 / 2 * kFrames, 128);
    for (uint32_t f = 0; f < kFrames; ++f) {
      uint8_t* luma = bytes.data() + (size_t{kW} * kH * 3 / 2 * f);
      for (uint32_t y = 0; y < kH; ++y) {
        for (uint32_t x = 0; x < kW; ++x) {
          luma[(size_t{y} * kW) + x] = static_cast<uint8_t>(90 + ((x + (f * 7U)) / 24U) + (y / 96U));
        }
      }
    }
    std::ofstream(clip, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  const auto heat_dir = root / "heat";
  const nlohmann::json spec = {
      {"distorted", clip.string()},
      {"dist_raw_format", "352x288:yuv420p:25"},
      {"threads", 2},
      {"metrics", {{{"id", "cambi"}, {"options", {{"heatmaps_path", heat_dir.generic_string()}}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  flatbuffers::Verifier verifier(report.data, report.size);
  REQUIRE(ovt::fb::VerifySizePrefixedMetricsReportBuffer(verifier));
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
  REQUIRE(r->frames()->size() == kFrames);
  REQUIRE(r->maps() != nullptr);
  CHECK(r->maps()->size() == size_t{kFrames} * 5);
  for (uint32_t f = 0; f < kFrames; ++f) {
    const auto* fs = r->frames()->Get(f);
    REQUIRE(fs->map_blob_id() != nullptr);
    CHECK(fs->map_blob_id()->str() == "cambi/heat0/00000" + std::to_string(f) + "/1");
    uint32_t w = kW;
    uint32_t h = kH;
    for (uint32_t s = 0; s < 5; ++s) {
      const std::string key =
          "cambi/heat" + std::to_string(s) + "/00000" + std::to_string(f) + "/" + std::to_string(1U << s);
      ovt_MapView view{};
      ovt_Buffer storage{};
      INFO(key);
      REQUIRE(ovt_metrics_map(job, key.c_str(), &view, &storage) == OVT_OK);
      CHECK(view.header->blocks_w == w);
      CHECK(view.header->blocks_h == h);
      CHECK(view.header->block_size == (1U << s));
      CHECK(view.header->value_kind == 1);
      ovt_buffer_free(&storage);
      w = (w + 1U) / 2U;
      h = (h + 1U) / 2U;
    }
  }
  size_t left = 0;
  for (const auto& e : std::filesystem::directory_iterator(heat_dir)) {
    (void)e;
    ++left;
  }
  CHECK(left == 0);  // every private directory removed
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

// WI-4.307 (Reviewer C, #2117): a map that never reached the store leaves no id behind. A `heatmaps_path` that is a
// regular file makes the private directory impossible: the scores are delivered and every map_blob_id is empty.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("a cambi job whose heat maps cannot be made keeps its scores and clears the map ids (WI-4.307)",
          "[metrics][c_api][maps][cambi][fast]") {
  point_registry_at_example_plugin();
  const RawInput clip(352, 288, 2, 3, 40);
  const auto blocker =
      std::filesystem::temp_directory_path() / ("ovt_cambi_blocker_" + std::to_string(std::random_device{}()));
  std::ofstream(blocker) << "x";
  const nlohmann::json spec = {
      {"distorted", clip.path()},
      {"dist_raw_format", "352x288:yuv420p:25"},
      {"metrics", {{{"id", "cambi"}, {"options", {{"heatmaps_path", (blocker / "sub").generic_string()}}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
  REQUIRE(r->frames()->size() == 2);
  for (const auto* f : *r->frames()) {
    REQUIRE(f->values()->size() == 1);
    CHECK(std::isfinite(f->values()->Get(0)));
    CHECK((f->map_blob_id() == nullptr || f->map_blob_id()->str().empty()));
    CHECK(f->map_block_size() == 0);
  }
  CHECK((r->maps() == nullptr || r->maps()->empty()));
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
  std::error_code ec;
  std::filesystem::remove(blocker, ec);
}

// WI-4.311 (accepted spec-question #2143) at the C boundary: a named PQ preset gives a `cambi` job without `eotf` the
// options of an explicit `eotf=pq` job (same options record, same scores), an explicit `eotf` wins over the preset,
// and a job without a display model keeps its options record `{}`.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("cambi eotf defaults from the display model preset (WI-4.311 AT1-AT3)", "[metrics][c_api][cambi][fast]") {
  point_registry_at_example_plugin();
  const RawInput clip(352, 288, 2, 3, 40);
  struct Run {
    std::string engine_options;
    std::vector<double> values;
  };
  const auto run = [&clip](const nlohmann::json& options, const nlohmann::json& normalize) {
    nlohmann::json spec = {{"distorted", clip.path()},
                           {"dist_raw_format", "352x288:yuv420p:25"},
                           {"metrics", {{{"id", "cambi"}, {"options", options}}}}};
    if (!normalize.is_null()) {
      spec["normalize"] = normalize;
    }
    Run out;
    ovt_MetricsJob* job = nullptr;
    REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
    REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
    ovt_Buffer report{};
    REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
    const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
    REQUIRE(r->normalization_config() != nullptr);
    out.engine_options = r->normalization_config()->engine_options_json()->str();
    for (const auto* f : *r->frames()) {
      out.values.push_back(f->values()->Get(0));
    }
    ovt_buffer_free(&report);
    ovt_metrics_job_release(job);
    return out;
  };
  const nlohmann::json pq_model = {{"display_model", {{"preset", "pq_1000"}}}};
  const Run plain = run(nlohmann::json::object(), nullptr);
  const Run by_hand = run({{"eotf", "pq"}}, nullptr);
  const Run defaulted = run(nlohmann::json::object(), pq_model);
  const Run explicit_bt = run({{"eotf", "bt1886"}}, pq_model);

  CHECK(plain.engine_options == "{}");                    // AT3: no display model, unchanged
  CHECK(defaulted.engine_options == R"({"eotf":"pq"})");  // AT1: libvmaf got eotf=pq and the record says so
  CHECK(defaulted.values == by_hand.values);
  CHECK(explicit_bt.engine_options == R"({"eotf":"bt1886"})");  // AT2: explicit wins
  CHECK(explicit_bt.values == plain.values);
}

// WI-4.311 (accepted spec-question #2145): VQ-HDR-0005 is raised once per job for a `cambi` request without `eotf` on
// a reference that `auto` gives no default (HLG here; since WI-4.313 a PQ one gets `eotf=pq` instead), not when `eotf`
// is given or the stream is SDR, and not twice when set_alignment() re-runs the job; the warning changes neither the
// options record nor the scores. libvmaf's cambi refuses pictures below 320 in both dimensions (cambi.c init,
// CAMBI_MIN_WIDTH_HEIGHT), so the in-tree 64x48 hdr_pq.265 cannot be scored: the HLG stream is a raw clip that
// colour.assume_unknown_as tags as HLG, which is the transfer the reference is decoded with.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("cambi without eotf on an HLG stream raises VQ-HDR-0005 once per job (WI-4.311)",
          "[metrics][c_api][cambi][fast]") {
  point_registry_at_example_plugin();
  const RawInput clip(352, 288, 2, 3, 40);
  struct Seen {
    size_t warnings = 0;
    std::string message;
    std::string engine_options;
  };
  // Reads the first result of the job's report.
  const auto read = [](ovt_MetricsJob* job) {
    Seen seen;
    ovt_Buffer report{};
    REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
    const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
    if (r->diagnostics() != nullptr) {
      for (const auto* d : *r->diagnostics()) {
        if (d->code() != nullptr && d->code()->str() == "VQ-HDR-0005") {
          ++seen.warnings;
          seen.message = d->message()->str();
        }
      }
    }
    REQUIRE(r->normalization_config() != nullptr);
    seen.engine_options = r->normalization_config()->engine_options_json()->str();
    ovt_buffer_free(&report);
    return seen;
  };
  const auto create = [&clip](const nlohmann::json& options, bool hlg) {
    nlohmann::json spec = {{"distorted", clip.path()},
                           {"dist_raw_format", "352x288:yuv420p:25"},
                           {"metrics", {{{"id", "cambi"}, {"options", options}}}}};
    if (hlg) {
      spec["normalize"] = {{"colour", {{"assume_unknown_as", {{"transfer", 18}}}}}};
    }
    ovt_MetricsJob* job = nullptr;
    REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
    return job;
  };

  ovt_MetricsJob* job = create(nlohmann::json::object(), true);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  const Seen first = read(job);
  CHECK(first.warnings == 1);
  CHECK(first.message.find("arib-std-b67") != std::string::npos);
  CHECK(first.engine_options == "{}");  // the warning does not touch the options
  // set_alignment re-arms the job (WI-4.309): the second run reports the warning once, with the same options.
  REQUIRE(ovt_metrics_job_set_alignment(job, 0, 0, 0) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  const Seen again = read(job);
  CHECK(again.warnings == 1);
  CHECK(again.engine_options == "{}");
  ovt_metrics_job_release(job);

  job = create({{"eotf", "pq"}}, true);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  CHECK(read(job).warnings == 0);
  ovt_metrics_job_release(job);

  job = create(nlohmann::json::object(), false);  // SDR: the default assumed transfer is BT.709
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  CHECK(read(job).warnings == 0);
  ovt_metrics_job_release(job);
}

// WI-4.313 (accepted spec-questions #2143 and #2145) at the C boundary: under the default `auto` display preset a PQ
// reference gives a `cambi` job without `eotf` the options and scores of an explicit `eotf=pq` job, and no
// VQ-HDR-0005; an SDR reference keeps the record `{}`; an explicit `eotf` wins. The options record is what enters the
// job hash (§9.9.4), so a changed record is a changed run_id. The PQ stream is a raw clip that
// colour.assume_unknown_as tags as PQ (see the VQ-HDR-0005 test above for why not hdr_pq.265).
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("cambi eotf defaults under the auto display preset from the reference transfer (WI-4.313 AT1-AT3)",
          "[metrics][c_api][cambi][fast]") {
  point_registry_at_example_plugin();
  const RawInput clip(352, 288, 2, 3, 40);
  struct Run {
    std::string engine_options;
    std::vector<double> values;
    size_t warnings = 0;
  };
  // transfer 0: the clip's own (BT.709 by default); otherwise colour.assume_unknown_as.transfer.
  const auto run = [&clip](const nlohmann::json& options, int transfer) {
    nlohmann::json spec = {{"distorted", clip.path()},
                           {"dist_raw_format", "352x288:yuv420p:25"},
                           {"metrics", {{{"id", "cambi"}, {"options", options}}}}};
    if (transfer != 0) {
      spec["normalize"] = {{"colour", {{"assume_unknown_as", {{"transfer", transfer}}}}}};
    }
    Run out;
    ovt_MetricsJob* job = nullptr;
    REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
    REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
    ovt_Buffer report{};
    REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
    const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
    REQUIRE(r->normalization_config() != nullptr);
    out.engine_options = r->normalization_config()->engine_options_json()->str();
    for (const auto* f : *r->frames()) {
      out.values.push_back(f->values()->Get(0));
    }
    if (r->diagnostics() != nullptr) {
      for (const auto* d : *r->diagnostics()) {
        if (d->code() != nullptr && d->code()->str() == "VQ-HDR-0005") {
          ++out.warnings;
        }
      }
    }
    ovt_buffer_free(&report);
    ovt_metrics_job_release(job);
    return out;
  };
  const Run sdr = run(nlohmann::json::object(), 0);
  const Run by_hand = run({{"eotf", "pq"}}, 16);
  const Run pq = run(nlohmann::json::object(), 16);
  const Run explicit_bt = run({{"eotf", "bt1886"}}, 16);

  CHECK(pq.engine_options == R"({"eotf":"pq"})");  // AT1: libvmaf got eotf=pq and the record says so
  CHECK(pq.values == by_hand.values);
  CHECK(pq.warnings == 0);            // the default is applied, so VQ-HDR-0005 stops
  CHECK(sdr.engine_options == "{}");  // AT2: SDR adds nothing
  CHECK(sdr.warnings == 0);
  CHECK(explicit_bt.engine_options == R"({"eotf":"bt1886"})");  // AT3: explicit wins, no warning
  CHECK(explicit_bt.warnings == 0);

  // A preset that gives no default (`custom`) on a PQ reference: no `eotf` is added and VQ-HDR-0005 still reports.
  nlohmann::json spec = {
      {"distorted", clip.path()},
      {"dist_raw_format", "352x288:yuv420p:25"},
      {"metrics", {{{"id", "cambi"}, {"options", nlohmann::json::object()}}}},
      {"normalize",
       {{"colour", {{"assume_unknown_as", {{"transfer", 16}}}}}, {"display_model", {{"preset", "custom"}}}}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
  CHECK(r->normalization_config()->engine_options_json()->str() == "{}");
  size_t warnings = 0;
  if (r->diagnostics() != nullptr) {
    for (const auto* d : *r->diagnostics()) {
      if (d->code() != nullptr && d->code()->str() == "VQ-HDR-0005" &&
          d->message()->str().find("smpte2084") != std::string::npos) {
        ++warnings;
      }
    }
  }
  CHECK(warnings == 1);
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
}
