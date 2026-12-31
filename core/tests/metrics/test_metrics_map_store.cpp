// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The MapStore of WI-3.316 (chapter 9 §9.4.7, §9.9.4): the .ovtmap header reader and the §9.4.7 key parser, the
// LRU budget that spills least recently used maps to `<map_dir>/<metric_id>/<component>/f<pair:06>_b<B>.ovtmap`
// and reads them back byte-identical (the round trip of the WI-3.316 part a split, #2032), the error paths of
// get(), and the MetricsResult.maps descriptors a job builds from the store (#2032 ruling 1).

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "metrics/host/job_maps.h"
#include "metrics/host/map_store.h"
#include "metrics/host/metric_job.h"
#include "metrics/host/plugin_registry.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/kernels/psnr_metric.h"
#include "ovt/cxx/jobs.hpp"
#include "ovt_metrics_generated.h"

namespace {

namespace fs = std::filesystem;
using ovt::metrics::kOvtMapHeaderSize;
using ovt::metrics::MapStore;
using ovt::metrics::parse_map_key;
using ovt::metrics::parse_ovtmap;

class TempDir {
 public:
  TempDir() {
    path_ = fs::temp_directory_path() / ("ovt_map_store_" + std::to_string(std::random_device{}()));
    fs::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

// A 3 × 2 map at B = 16 whose values are `seed`, `seed` + 1, …
std::vector<uint8_t> image(float seed, uint8_t component = 0) {
  return ovt::metrics::encode_ovtmap(3, 2, 16, component, 0, 0.0F, 60.0F,
                                     {seed, seed + 1, seed + 2, seed + 3, seed + 4, seed + 5});
}

std::vector<uint8_t> file_bytes(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST_CASE("parse_ovtmap accepts the §9.4.7 image and refuses every malformed one", "[metrics][maps][store][fast]") {
  const std::vector<uint8_t> ok = image(1.0F, 3);
  const auto h = parse_ovtmap(ok);
  REQUIRE(h);
  CHECK(h->blocks_w == 3);
  CHECK(h->blocks_h == 2);
  CHECK(h->block_size == 16);
  CHECK(h->component == 3);
  CHECK(h->value_kind == 0);
  CHECK(h->value_min == 0.0F);
  CHECK(h->value_max == 60.0F);
  CHECK(h->image_bytes() == ok.size());

  std::vector<uint8_t> bad = ok;
  bad[7] = '2';  // "OVTMAP02"
  CHECK_FALSE(parse_ovtmap(bad));
  bad = ok;
  bad.pop_back();  // one byte short
  CHECK_FALSE(parse_ovtmap(bad));
  bad = ok;
  bad.push_back(0);  // one byte long
  CHECK_FALSE(parse_ovtmap(bad));
  bad = ok;
  bad[16] = 0;  // block_size 0
  bad[17] = 0;
  CHECK_FALSE(parse_ovtmap(bad));
  bad = ok;
  bad[8] = 0;  // blocks_w 0: zero cells, a length the header cannot match
  CHECK_FALSE(parse_ovtmap(bad));
  bad = ok;
  bad[11] = 0x40;  // blocks_w 2^30: the grid is above kMaxMapCells whatever the length
  CHECK_FALSE(parse_ovtmap(bad));
  CHECK_FALSE(parse_ovtmap(std::vector<uint8_t>(kOvtMapHeaderSize - 1, 0)));
  CHECK_FALSE(parse_ovtmap({}));
}

TEST_CASE("parse_map_key splits the four §9.4.7 fields and refuses unsafe ones", "[metrics][maps][store][fast]") {
  const auto k = parse_map_key("psnr/y/000123/16");
  REQUIRE(k);
  CHECK(k->metric_id == "psnr");
  CHECK(k->component == "y");
  CHECK(k->pair_index == 123);
  CHECK(k->block == 16);
  CHECK(ovt::metrics::map_spill_path("/d", *k) == fs::path("/d/psnr/y/f000123_b16.ovtmap"));
  CHECK(parse_map_key("fake_mse/all/000001/16"));
  CHECK_FALSE(parse_map_key("psnr/y/000123"));
  CHECK_FALSE(parse_map_key("psnr/y/000123/16/x"));
  CHECK_FALSE(parse_map_key("../y/000123/16"));
  CHECK_FALSE(parse_map_key("psnr//000123/16"));
  CHECK_FALSE(parse_map_key("psnr/y/abc/16"));
  CHECK_FALSE(parse_map_key("psnr/y/000123/"));
  CHECK_FALSE(parse_map_key("psnr/y/-1/16"));
  CHECK_FALSE(parse_map_key(""));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("MapStore spills least recently used maps within its budget and reads them back byte-identical",
          "[metrics][maps][store][fast]") {
  const TempDir dir;
  const std::vector<uint8_t> a = image(1.0F);
  const std::vector<uint8_t> b = image(10.0F);
  const std::vector<uint8_t> c = image(100.0F);
  MapStore store(dir.path(), 2 * a.size());  // room for two resident images
  {
    const ovt::metrics::CurrentMapPair pair(7);  // the scoring thread's pair re-keys the kernel's local index
    store.put("psnr/y/000000/16", a);
  }
  store.put("psnr/y/000001/16", b);  // no current pair: the key passes through
  CHECK(store.size() == 2);
  CHECK(store.spilled() == 0);
  CHECK(store.resident_bytes() == 2 * a.size());
  CHECK(store.contains("psnr/y/000007/16"));
  CHECK_FALSE(store.contains("psnr/y/000000/16"));
  REQUIRE(store.get("psnr/y/000007/16"));  // touches a: b is now the least recently used
  store.put("psnr/y/000002/16", c);
  CHECK(store.size() == 3);
  CHECK(store.spilled() == 1);
  CHECK(store.resident_bytes() == 2 * a.size());
  const fs::path spilled = dir.path() / "psnr" / "y" / "f000001_b16.ovtmap";
  REQUIRE(fs::is_regular_file(spilled));
  CHECK(file_bytes(spilled) == b);  // the §9.9.4 file is the .ovtmap image itself
  CHECK(store.keys() == std::vector<std::string>{"psnr/y/000001/16", "psnr/y/000002/16", "psnr/y/000007/16"});
  REQUIRE(store.header("psnr/y/000001/16"));  // headers stay resident
  CHECK(store.header("psnr/y/000001/16")->blocks_w == 3);

  // The round trip: the read-back image equals the stored one, and reading it back evicts another.
  const auto back = store.get("psnr/y/000001/16");
  REQUIRE(back);
  CHECK(*back.value() == b);
  CHECK(store.spilled() == 1);
  CHECK(store.resident_bytes() == 2 * a.size());
  const auto all = store.all();
  REQUIRE(all.size() == 3);
  CHECK(all.at("psnr/y/000007/16") == a);
  CHECK(all.at("psnr/y/000001/16") == b);
  CHECK(all.at("psnr/y/000002/16") == c);

  // Error paths.
  const auto unknown = store.get("psnr/y/000099/16");
  REQUIRE_FALSE(unknown);
  CHECK(unknown.status() == OVT_E_INVALID_ARG);
  // Reading b back evicted the least recently used of a and c: a (used before c was put). Its spill file is the
  // only image that is on disk only; a resident image keeps its file but never reads it.
  REQUIRE(store.spilled() == 1);
  const fs::path a_file = dir.path() / "psnr" / "y" / "f000007_b16.ovtmap";
  REQUIRE(fs::is_regular_file(a_file));
  {
    std::fstream out(a_file, std::ios::in | std::ios::out | std::ios::binary);
    out.seekp(8);
    out.put('\xFF');  // blocks_w no longer matches the header the store kept
  }
  const auto corrupt = store.get("psnr/y/000007/16");
  REQUIRE_FALSE(corrupt);
  CHECK(corrupt.status() == OVT_E_CORRUPT);
  fs::remove(a_file);
  const auto io = store.get("psnr/y/000007/16");
  REQUIRE_FALSE(io);
  CHECK(io.status() == OVT_E_IO);
  CHECK(store.header("psnr/y/000007/16"));  // the descriptor survives the loss of the file

  // A malformed image is dropped and counted.
  std::vector<uint8_t> bad = a;
  bad[0] = 'X';
  store.put("psnr/y/000003/16", bad);
  CHECK(store.size() == 3);
  CHECK(store.rejected() == 1);
  // An unparsable key is dropped too (it could not be spilled under §9.9.4).
  store.put("not a key", a);
  CHECK(store.size() == 3);
  CHECK(store.rejected() == 2);
}

TEST_CASE("MapStore without a spill directory keeps every map and enforces no budget", "[metrics][maps][store][fast]") {
  MapStore store({}, 1);
  store.put("psnr/y/000000/16", image(1.0F));
  store.put("psnr/u/000000/16", image(2.0F, 1));
  CHECK(store.size() == 2);
  CHECK(store.spilled() == 0);
  CHECK(store.resident_bytes() == 2 * image(1.0F).size());
  CHECK(store.spill_dir().empty());
  REQUIRE(store.get("psnr/u/000000/16"));
  CHECK(*store.get("psnr/u/000000/16").value() == image(2.0F, 1));
}

namespace {

class TempInput {
 public:
  TempInput(const std::string& ext, const std::vector<uint8_t>& bytes) {
    path_ = fs::temp_directory_path() / ("ovt_map_store_job_" + std::to_string(std::random_device{}()) + ext);
    std::ofstream out(path_, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }
  TempInput(const TempInput&) = delete;
  TempInput& operator=(const TempInput&) = delete;
  TempInput(TempInput&&) = delete;
  TempInput& operator=(TempInput&&) = delete;
  ~TempInput() {
    std::error_code ec;
    fs::remove(path_, ec);
  }
  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  fs::path path_;
};

// `frames` 48×32 4:2:0 frames of pseudo-random samples.
std::vector<uint8_t> noise(uint32_t frames, uint32_t seed, uint32_t amplitude) {
  constexpr size_t kFrameBytes = 48 * 32 * 3 / 2;
  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(frames) * kFrameBytes);
  uint32_t x = seed;
  for (size_t i = 0; i < static_cast<size_t>(frames) * kFrameBytes; ++i) {
    x = (x * 1664525U) + 1013904223U;
    out.push_back(static_cast<uint8_t>(60 + ((x >> 24U) % amplitude)));
  }
  return out;
}

struct JobRun {
  std::map<std::string, std::vector<uint8_t>> maps;
  std::vector<std::unique_ptr<ovt::fb::MapBlobT>> blobs;
  std::vector<std::string> frame_blob_ids;
  std::string map_dir;
};

JobRun run_psnr_maps(const TempInput& ref, const TempInput& dist, const std::string& map_dir) {
  ovt::jobs::Pool pool{1};
  ovt::metrics::PluginRegistry registry{
      ovt::metrics::PluginRegistry::Options{std::string(), std::string(), std::vector<std::string>{}}};
  ovt::metrics::register_builtin_kernels(registry);
  ovt::metrics::JobSpec spec;
  spec.ref_path = ref.path();
  spec.ref_raw_format = "48x32:yuv420p:25";
  spec.dist_path = dist.path();
  spec.dist_raw_format = "48x32:yuv420p:25";
  spec.metrics.push_back({"psnr", R"({"map_block":16})"});
  spec.normalization_json = R"({"temporal":{"mode":"fixed"}})";
  spec.map_dir = map_dir;
  auto job = ovt::metrics::MetricJob::create(spec, pool, [](const ovt::metrics::JobEvent&) {}, registry);
  REQUIRE(job->run(nullptr) == OVT_OK);
  JobRun out;
  out.maps = job->maps().all();
  out.map_dir = job->maps().spill_dir().string();
  REQUIRE(job->results().size() == 1);
  for (const auto& b : job->results().front().maps) {
    out.blobs.push_back(std::make_unique<ovt::fb::MapBlobT>(*b));
  }
  for (const auto& f : job->results().front().frames) {
    out.frame_blob_ids.push_back(f->map_blob_id);
  }
  return out;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Catch2 assertions count as branches
TEST_CASE("MetricsResult.maps describes every stored map by its §9.4.7 key, and two runs store the same bytes",
          "[metrics][maps][store][job][fast]") {
  const TempInput ref(".yuv", noise(3, 1, 40));
  const TempInput dist(".yuv", noise(3, 1, 52));
  const TempDir dir;
  const JobRun first = run_psnr_maps(ref, dist, (dir.path() / "a").string());
  CHECK(first.map_dir == (dir.path() / "a").string());  // JobSpec.map_dir wins over the §9.9.4 default
  REQUIRE(first.maps.size() == 9);                      // 3 frames × (y, u, v)
  REQUIRE(first.blobs.size() == 9);
  REQUIRE(first.frame_blob_ids.size() == 3);
  std::map<std::string, const ovt::fb::MapBlobT*> by_id;
  for (const auto& b : first.blobs) {
    CHECK(by_id.emplace(b->blob_id, b.get()).second);  // no two share a blob_id (#2032 ruling 1)
    CHECK(first.maps.contains(b->blob_id));
    CHECK(b->metric_id == "psnr");
    CHECK(b->sample_type == ovt::fb::MapSampleType::F32);
    CHECK(b->block_size == 16);
    REQUIRE(b->frame);
    const auto h = parse_ovtmap(first.maps.at(b->blob_id));
    REQUIRE(h);
    CHECK(b->width == h->blocks_w);
    CHECK(b->height == h->blocks_h);
    CHECK(b->stride_bytes == h->blocks_w * 4);
    CHECK(b->plane == h->component);
    CHECK(b->value_min == static_cast<double>(h->value_min));
    CHECK(b->value_max == static_cast<double>(h->value_max));
    CHECK(b->nominal_range_min == 0.0);
  }
  for (size_t i = 0; i < 3; ++i) {
    CAPTURE(i);
    const std::string& id = first.frame_blob_ids[i];
    REQUIRE(by_id.contains(id));  // V-030: every map_blob_id names a MapBlob
    CHECK(by_id.at(id)->frame->display_index() == static_cast<int32_t>(i));
    CHECK(by_id.at(id)->plane == 0);
    CHECK(by_id.at(id)->width == 3);   // ceil(48 / 16)
    CHECK(by_id.at(id)->height == 2);  // ceil(32 / 16)
  }
  // Chroma maps cover the same picture area at the luma block size, so their grid is the luma grid.
  CHECK(by_id.at("psnr/u/000001/16")->width == 3);
  CHECK(by_id.at("psnr/v/000002/16")->height == 2);

  const JobRun second = run_psnr_maps(ref, dist, (dir.path() / "b").string());
  CHECK(second.maps == first.maps);  // §0.7.5: byte-identical
}
