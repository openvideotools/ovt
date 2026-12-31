// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-4.304c (#1513): sidecars as metric ids. The registry lists a sidecar without starting it and handshakes it when
// a job asks (#1585), MetricJob scores it like a loaded plugin (maps at B = 16, MetricsResult.engine from the
// configure reply, #1520), and the public C API runs it end to end with sidecar_fake.py on $OVT_SIDECAR_PATH.

#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "metrics/host/map_store.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/sidecar/sidecar_metric.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt/metrics.h"
#include "ovt_metrics_generated.h"

namespace fs = std::filesystem;
using ovt::metrics::JobSpec;
using ovt::metrics::MetricJob;
using ovt::metrics::PluginRegistry;
using json = nlohmann::json;

namespace {

// A private directory for one test: manifests, inputs and the descriptor cache ($XDG_CACHE_HOME, #1585).
class Scratch {
 public:
  Scratch() {
    root_ = fs::temp_directory_path() / ("ovt-sidecar-job-" + std::to_string(::getpid()) + "-" + std::to_string(n_++));
    fs::remove_all(root_);
    fs::create_directories(root_ / "manifests");
    fs::create_directories(root_ / "cache");
    ::setenv("XDG_CACHE_HOME", (root_ / "cache").c_str(), 1);  // NOLINT(concurrency-mt-unsafe): test set-up
  }
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  [[nodiscard]] fs::path dir() const { return root_ / "manifests"; }
  [[nodiscard]] fs::path marker() const { return root_ / "started"; }
  [[nodiscard]] const fs::path& root() const { return root_; }

  // A manifest for sidecar_fake.py in `mode` that appends a line to marker() whenever the child starts. `id` other
  // than fake_mse registers the fake under that id (the C API's registry is the process's and keeps the first
  // manifest of an id).
  void manifest(const std::string& mode, const std::string& id = "fake_mse") const {
    const std::string line = "echo x >> '" + marker().string() + R"('; exec "$0" -I "$1" "$2")";
    const json m = {{"schema", 1},
                    {"id", id},
                    {"env", {{"OVT_FAKE_ID", id}}},
                    {"exec", {"/bin/sh", "-c", line, OVT_SIDECAR_PYTHON, OVT_SIDECAR_FAKE, mode}},
                    {"handshake_timeout_s", 30},
                    {"frame_timeout_s", 30}};
    std::ofstream(dir() / "fake.ovt-sidecar.json") << m.dump();
  }
  [[nodiscard]] size_t starts() const {
    std::ifstream in(marker());
    size_t n = 0;
    for (std::string l; std::getline(in, l);) {
      ++n;
    }
    return n;
  }

  // An 8-bit 4:2:0 Y4M clip of `frames` 64×32 pictures: luma `y` (+ the frame number), chroma 128.
  [[nodiscard]] fs::path y4m(const std::string& name, int frames, uint8_t y) const {
    const fs::path p = root_ / name;
    std::ofstream out(p, std::ios::binary);
    out << "YUV4MPEG2 W64 H32 F25:1 Ip A1:1 C420jpeg\n";
    for (int f = 0; f < frames; ++f) {
      out << "FRAME\n";
      out << std::string(size_t{64} * 32, static_cast<char>(y + f))
          << std::string(size_t{2} * 32 * 16, static_cast<char>(128));
    }
    return p;
  }

 private:
  fs::path root_;
  static inline int n_ = 0;
};

const ovt::metrics::MetricPlugin* listed(PluginRegistry& r) {
  for (const auto* p : r.plugins()) {
    if (p->id == "fake_mse") {
      return p;
    }
  }
  return nullptr;
}

std::unique_ptr<PluginRegistry> sidecar_registry(const Scratch& s) {
  auto r = std::make_unique<PluginRegistry>(
      PluginRegistry::Options{std::string(), std::string(), std::vector<std::string>{}});
  r->set_sidecar_dirs(s.dir().string(), std::string());
  return r;
}

JobSpec spec_for(const Scratch& s, int frames) {
  JobSpec spec;
  spec.ref_path = s.y4m("ref.y4m", frames, 100).string();
  spec.dist_path = s.y4m("dist.y4m", frames, 103).string();  // luma differs by 3: MSE 9
  spec.metrics.push_back({"fake_mse", "{}"});
  return spec;
}

}  // namespace

TEST_CASE("sidecar job: listing never starts a sidecar; a job handshakes it once and caches the descriptor (#1585)",
          "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  const Scratch s;
  s.manifest("mse");
  {
    auto reg = sidecar_registry(s);
    const auto* p = listed(*reg);
    REQUIRE(p != nullptr);
    CHECK(p->descriptor()->outputs()->empty());  // the placeholder: not handshaken yet
    const json list = json::parse(reg->descriptors_json());
    REQUIRE(list.size() == 1);
    CHECK(list[0]["id"] == "fake_mse");
    CHECK(list[0]["outputs"] == json::array());
    CHECK(list[0].size() == 12);  // the MetricDescriptor fields only: no extra key (#1585)
    CHECK(s.starts() == 0);
    CHECK_FALSE(fs::exists(ovt::metrics::sidecar::descriptor_cache_path("fake_mse")));

    const auto* live = reg->find("fake_mse");
    REQUIRE(live != nullptr);
    CHECK(live->descriptor()->outputs()->size() == 1);
    CHECK(live->descriptor()->display_name()->str() == "Fake MSE");
    CHECK(s.starts() == 1);
    CHECK(reg->find("fake_mse") == live);  // once per process
    CHECK(s.starts() == 1);
    CHECK(fs::exists(ovt::metrics::sidecar::descriptor_cache_path("fake_mse")));
  }
  {
    auto reg = sidecar_registry(s);  // a later process: the cached descriptor, still not started
    CHECK(listed(*reg)->descriptor()->display_name()->str() == "Fake MSE");
    CHECK(s.starts() == 1);
  }
  s.manifest("map");  // an edited manifest: its hash no longer matches the cache entry
  {
    auto reg = sidecar_registry(s);
    CHECK(listed(*reg)->descriptor()->outputs()->empty());
  }
}

TEST_CASE("sidecar job: a handshake descriptor without outputs is rejected (#1585)", "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  const Scratch s;
  s.manifest("nooutputs");
  auto reg = sidecar_registry(s);
  CHECK(reg->find("fake_mse") == nullptr);
  const auto rejected = reg->rejections();
  REQUIRE_FALSE(rejected.empty());
  CHECK(rejected.back().code == "VQ-PLUG-0001");
  CHECK(rejected.back().message.find("outputs must be a non-empty array") != std::string::npos);
  CHECK_FALSE(fs::exists(ovt::metrics::sidecar::descriptor_cache_path("fake_mse")));
}

TEST_CASE("sidecar job: MetricJob scores a sidecar, stores its maps at B = 16 and its engine (#1513, #1520)",
          "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  for (const char* mode : {"mse", "map", "engine"}) {
    CAPTURE(mode);
    const Scratch s;
    s.manifest(mode);
    auto reg = sidecar_registry(s);
    ovt::jobs::Pool pool{1};
    std::string last;
    auto job = MetricJob::create(spec_for(s, 3), pool, [&last](const auto& e) { last = e.message; }, *reg);
    const ovt_status st = job->run(nullptr);
    INFO(last);
    CHECK(reg->rejections().empty());
    REQUIRE(st == OVT_OK);
    REQUIRE(job->results().size() == 1);
    const ovt::fb::MetricsResultT& r = job->results().front();
    CHECK(r.descriptor->id == "fake_mse");
    REQUIRE(r.frames.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
      CHECK(r.frames[i]->frame->decode_index() == static_cast<int32_t>(i));
      REQUIRE(r.frames[i]->ref_frame);  // the host's, as for any plugin (#1394)
      CHECK(r.frames[i]->ref_frame->display_index() == static_cast<int32_t>(i));
      REQUIRE(r.frames[i]->values.size() == 1);
      CHECK(r.frames[i]->values[0] == (std::string_view(mode) == "map" ? 0.0 : 9.0));
    }
    if (std::string_view(mode) == "map") {
      CHECK(r.frames[1]->map_block_size == 16);
      CHECK(r.frames[1]->map_blob_id == "fake_mse/all/000001/16");
      REQUIRE(job->maps().size() == 3);
      REQUIRE(r.maps.size() == 3);  // one MapBlob per stored map (WI-3.316, #2032)
      CHECK(r.maps[1]->blob_id == "fake_mse/all/000001/16");
      CHECK(r.maps[1]->plane == 255);
      const std::vector<uint8_t> blob = job->maps().all().begin()->second;
      REQUIRE(blob.size() == 32 + (4 * 2 * 4));  // (64 / 16) × (32 / 16) blocks after the header
      CHECK(blob[16] == 16);                     // block_size
      float v = 0.0F;
      std::memcpy(&v, &blob[32], sizeof v);
      CHECK(v == 1.5F);
    } else {
      CHECK(r.frames[1]->map_blob_id.empty());
      CHECK(job->maps().empty());
      CHECK(r.maps.empty());
    }
    CHECK(r.engine == (std::string_view(mode) == "engine" ? "fake engine 2.0 (display None)" : "fake_mse"));
    if (std::string_view(mode) == "engine") {  // the finish() values become MetricsResult.sequence (#1394)
      REQUIRE(r.sequence);
      CHECK(r.sequence->values == std::vector<double>{42.0});
      CHECK_FALSE(r.sequence->frame);
      CHECK_FALSE(r.sequence->ref_frame);
    } else {
      CHECK_FALSE(r.sequence);
    }
    CHECK(s.starts() == 2);  // the registry's handshake, then the job's instance
  }
}

TEST_CASE("sidecar job: a sidecar that dies fails the job with the VQ-SIDE text", "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  const Scratch s;
  s.manifest("crash");
  auto reg = sidecar_registry(s);
  ovt::jobs::Pool pool{1};
  std::vector<ovt::metrics::JobEvent> events;
  auto job = MetricJob::create(spec_for(s, 2), pool, [&events](const auto& e) { events.push_back(e); }, *reg);
  CHECK(job->run(nullptr) != OVT_OK);
  REQUIRE_FALSE(events.empty());
  CHECK(events.back().state == ovt::metrics::JobState::Failed);
  CHECK(events.back().message.find("VQ-SIDE-0004") != std::string::npos);
  CHECK(events.back().message.find("out of cheese") != std::string::npos);
}

// The WI-4.304c acceptance test: the public C API (what `ovt metrics -m fake_mse` will call, WI-3.530) lists the
// sidecar and scores it, with sidecar_fake.py found through $OVT_SIDECAR_PATH.
TEST_CASE("sidecar job: the C API lists and scores a sidecar found on OVT_SIDECAR_PATH (WI-4.304c AT)",
          "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  const Scratch s;
  s.manifest("engine");
  ::setenv("OVT_SIDECAR_PATH", s.dir().c_str(), 1);  // NOLINT(concurrency-mt-unsafe): before the first scan

  ovt_Buffer list{};
  REQUIRE(ovt_metrics_list_descriptors(&list) == OVT_OK);
  const json descriptors = json::parse(std::string(reinterpret_cast<const char*>(list.data), list.size));
  ovt_buffer_free(&list);
  bool found = false;
  for (const json& d : descriptors) {
    found = found || d["id"] == "fake_mse";
  }
  CHECK(found);
  CHECK(s.starts() == 0);

  const json spec = {{"reference", s.y4m("ref.y4m", 4, 100).string()},
                     {"distorted", s.y4m("dist.y4m", 4, 103).string()},
                     {"metrics", {"fake_mse"}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  flatbuffers::Verifier verifier(report.data, report.size);
  REQUIRE(ovt::fb::VerifySizePrefixedMetricsReportBuffer(verifier));
  const auto* rep = ovt::fb::GetSizePrefixedMetricsReport(report.data);
  REQUIRE(rep->results()->size() == 1);
  const auto* r = rep->results()->Get(0);
  CHECK(r->descriptor()->id()->str() == "fake_mse");
  CHECK(r->descriptor()->outputs()->size() == 1);
  CHECK(r->engine()->str() == "fake engine 2.0 (display None)");
  REQUIRE(r->frames()->size() == 4);
  for (const auto* f : *r->frames()) {
    CHECK(f->values()->Get(0) == 9.0);
  }
  CHECK(r->pooled_mean()->Get(0) == 9.0);
  REQUIRE(r->sequence() != nullptr);  // the sidecar's finish() score reaches the report (#1394)
  CHECK(r->sequence()->values()->Get(0) == 42.0);
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
  CHECK(s.starts() == 2);
  ::unsetenv("OVT_SIDECAR_PATH");  // NOLINT(concurrency-mt-unsafe)
}

// WI-3.316 acceptance test 4 (#1655): a sidecar's map at B = 16 reaches ovt_metrics_map with ceil(W / 16) ×
// ceil(H / 16) blocks and the sidecar's own values (sidecar_fake.py writes 1.5 everywhere), and MetricsResult.maps
// describes it (#2032 ruling 1).
// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("sidecar job: ovt_metrics_map returns a sidecar's B = 16 map through the C API (WI-3.316 AT4)",
          "[metrics][sidecar][fast]") {
  if (std::string(OVT_SIDECAR_PYTHON).empty()) {
    SKIP("no Python 3 interpreter for sidecar_fake.py");
  }
  const Scratch s;
  s.manifest("map", "fake_map");  // its own id: the process registry keeps the "engine" fake_mse of the test above
  ::setenv("OVT_SIDECAR_PATH", s.dir().c_str(), 1);  // NOLINT(concurrency-mt-unsafe): before the scan below
  REQUIRE(PluginRegistry::instance().rescan() == OVT_OK);
  const json spec = {{"reference", s.y4m("ref.y4m", 3, 100).string()},
                     {"distorted", s.y4m("dist.y4m", 3, 103).string()},
                     {"metrics", {"fake_map"}}};
  ovt_MetricsJob* job = nullptr;
  REQUIRE(ovt_metrics_job_create(spec.dump().c_str(), nullptr, nullptr, &job) == OVT_OK);
  ovt_MapView view{};
  ovt_Buffer storage{};
  CHECK(ovt_metrics_map(job, "fake_map/all/000001/16", &view, &storage) == OVT_E_INVALID_ARG);  // not Done yet
  REQUIRE(ovt_metrics_job_run(job, nullptr) == OVT_OK);
  ovt_Buffer report{};
  REQUIRE(ovt_metrics_job_results(job, &report) == OVT_OK);
  flatbuffers::Verifier verifier(report.data, report.size);
  REQUIRE(ovt::fb::VerifySizePrefixedMetricsReportBuffer(verifier));
  const auto* r = ovt::fb::GetSizePrefixedMetricsReport(report.data)->results()->Get(0);
  REQUIRE(r->frames()->size() == 3);
  REQUIRE(r->maps() != nullptr);
  REQUIRE(r->maps()->size() == 3);
  for (uint32_t i = 0; i < 3; ++i) {
    CAPTURE(i);
    const auto* f = r->frames()->Get(i);
    REQUIRE(f->map_blob_id() != nullptr);
    CHECK(f->map_block_size() == 16);
    const ovt::fb::MapBlob* blob = nullptr;
    for (const auto* m : *r->maps()) {
      if (m->blob_id()->string_view() == f->map_blob_id()->string_view()) {
        blob = m;
      }
    }
    REQUIRE(blob != nullptr);  // V-030
    CHECK(blob->metric_id()->str() == "fake_map");
    CHECK(blob->plane() == 255);  // the sidecar's "all" component
    CHECK(blob->width() == 4);
    CHECK(blob->height() == 2);
    CHECK(blob->block_size() == 16);
    CHECK(blob->sample_type() == ovt::fb::MapSampleType::F32);
    CHECK(blob->stride_bytes() == 16);
    REQUIRE(blob->frame() != nullptr);
    CHECK(blob->frame()->decode_index() == static_cast<int32_t>(i));

    REQUIRE(ovt_metrics_map(job, f->map_blob_id()->c_str(), &view, &storage) == OVT_OK);
    CHECK(view.struct_size == sizeof(ovt_MapView));
    REQUIRE(view.header != nullptr);
    REQUIRE(view.values != nullptr);
    CHECK(std::string_view(static_cast<const char*>(view.header->magic), 8) == "OVTMAP01");
    CHECK(view.header->blocks_w == 4);  // ceil(64 / 16)
    CHECK(view.header->blocks_h == 2);  // ceil(32 / 16)
    CHECK(view.header->block_size == 16);
    CHECK(view.header->component == 3);
    CHECK(storage.size == 32 + (size_t{4} * 2 * sizeof(float)));
    for (size_t b = 0; b < 8; ++b) {
      CHECK(view.values[b] == 1.5F);  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic): a C view
    }
    ovt_buffer_free(&storage);
  }
  CHECK(ovt_metrics_map(job, "fake_map/all/000009/16", &view, &storage) == OVT_E_INVALID_ARG);
  CHECK(storage.data == nullptr);
  CHECK(ovt_metrics_map(job, "fake_mse/all/000001/16", &view, &storage) == OVT_E_INVALID_ARG);  // another metric
  CHECK(ovt_metrics_map(job, nullptr, &view, &storage) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_map(job, "fake_map/all/000001/16", nullptr, &storage) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_map(job, "fake_map/all/000001/16", &view, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_metrics_map(nullptr, "fake_map/all/000001/16", &view, &storage) == OVT_E_INVALID_ARG);
  ovt_buffer_free(&report);
  ovt_metrics_job_release(job);
  ::unsetenv("OVT_SIDECAR_PATH");  // NOLINT(concurrency-mt-unsafe)
}
