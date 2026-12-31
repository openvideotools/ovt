// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// CAMBI heat maps and the PQ EOTF option (chapter 9 §9.5.3, §9.9.4; WI-4.307):
//  - acceptance test 1: a banding-heavy synthetic clip scored by `cambi` with `heatmaps_path` in a job (a MapSink is
//    installed) gives one map per scored frame and scale, whose values are libvmaf's raw 16-bit heat maps;
//  - acceptance test 2: the per-frame `cambi` is bit-exact with libvmaf's own API called with the same options (the
//    code path of `vmaf --feature cambi`), with and without maps, in one instance and in several chunks, for both
//    EOTFs;
//  - the failure rules: no usable directory means no maps and unchanged scores; no directory is left behind.

#include <unistd.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>

extern "C" {
#include <libvmaf/feature.h>
#include <libvmaf/libvmaf.h>
#include <libvmaf/picture.h>
}

#include "metrics/host/job_maps.h"
#include "metrics/host/map_store.h"
#include "metrics/kernels/map_sink.h"
#include "metrics/vmaf/cambi_maps.h"
#include "metrics/vmaf/vmaf_host.h"
#include "ovt_metrics_generated.h"

namespace {

namespace fs = std::filesystem;
namespace vm = ovt::metrics::vmaf;

constexpr uint32_t kW = 352;
constexpr uint32_t kH = 288;
constexpr int kFrames = 4;

// One 4:2:0 8-bit frame with horizontal luma steps (a coarse gradient: the classic banding case); `shift` moves the
// steps so that frames differ.
struct Frame {
  std::vector<uint8_t> luma;
  std::vector<uint8_t> chroma;
  ovt_MetricPlanes planes{};
  explicit Frame(int shift) : luma(size_t{kW} * kH), chroma(size_t{kW / 2} * (kH / 2) * 2, 128) {
    for (uint32_t y = 0; y < kH; ++y) {
      for (uint32_t x = 0; x < kW; ++x) {
        luma[(size_t{y} * kW) + x] =
            static_cast<uint8_t>(90 + ((x + static_cast<uint32_t>(shift) * 7U) / 24U) + (y / 96U));
      }
    }
    planes.struct_size = sizeof(planes);
    planes.planes = 3;
    planes.bit_depth = 8;
    planes.sample_bytes = 1;
    planes.sample_format = OVT_METRIC_SAMPLE_UINT;
    planes.domain = OVT_METRIC_DOMAIN_CODE_VALUE;
    for (size_t k = 0; k < 3; ++k) {
      // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
      planes.data[k] = k == 0 ? luma.data() : chroma.data() + ((k - 1) * size_t{kW / 2} * (kH / 2));
      planes.width[k] = k == 0 ? kW : kW / 2;
      planes.height[k] = k == 0 ? kH : kH / 2;
      planes.stride_bytes[k] = static_cast<int32_t>(planes.width[k]);
      // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic)
    }
  }
};

std::vector<Frame> clip() {
  std::vector<Frame> frames;
  frames.reserve(kFrames);
  for (int i = 0; i < kFrames; ++i) {
    frames.emplace_back(i);
  }
  return frames;
}

// A MapSink that keeps what it is given.
class CollectSink final : public ovt::metrics::MapSink {
 public:
  void put(const std::string& blob_id, std::vector<uint8_t> ovtmap) override {
    const std::scoped_lock lock(mu_);
    maps[blob_id] = std::move(ovtmap);
  }
  std::map<std::string, std::vector<uint8_t>> maps;

 private:
  std::mutex mu_;
};

struct Delivered {
  int32_t frame = -1;
  double cambi = 0.0;
  std::string map_blob_id;
};

// Scores frames [begin, end) of the clip with one `cambi` instance made with `options`. Frame i has decode index i.
std::vector<Delivered> run_instance(const std::vector<Frame>& frames, int begin, int end, const char* options) {
  const ovt_MetricApi* api = vm::metric_api("cambi");
  REQUIRE(api != nullptr);
  ovt_Metric* m = nullptr;
  REQUIRE(api->create(options, &m) == OVT_OK);
  std::vector<Delivered> out;
  for (int i = begin; i < end; ++i) {
    ovt_Buffer b{};
    const ovt_FrameId id{i, i};
    REQUIRE(api->score(m, nullptr, &frames.at(static_cast<size_t>(i)).planes, id, &b) == OVT_OK);
    REQUIRE(b.data != nullptr);
    const auto* fs = flatbuffers::GetRoot<ovt::fb::FrameScore>(b.data);
    REQUIRE(fs->values() != nullptr);
    REQUIRE(fs->values()->size() == 1);
    out.push_back({fs->frame()->decode_index(), fs->values()->Get(0),
                   fs->map_blob_id() != nullptr ? fs->map_blob_id()->str() : std::string()});
  }
  ovt_Buffer b{};
  REQUIRE(api->finish(m, &b) == OVT_OK);
  api->destroy(m);
  return out;
}

// libvmaf's own cambi scores of the clip, through its public API with the same options (what the vmaf CLI does).
std::vector<double> libvmaf_cambi(const std::vector<Frame>& frames,
                                  const std::vector<std::pair<const char*, const char*>>& opts) {
  VmafContext* ctx = nullptr;
  VmafConfiguration cfg{};
  cfg.log_level = VMAF_LOG_LEVEL_NONE;
  REQUIRE(vmaf_init(&ctx, cfg) == 0);
  VmafFeatureDictionary* dict = nullptr;
  for (const auto& [k, v] : opts) {
    REQUIRE(vmaf_feature_dictionary_set(&dict, k, v) == 0);
  }
  REQUIRE(vmaf_use_feature(ctx, "cambi", dict) == 0);
  const auto copy = [](const Frame& f, VmafPicture& pic) {
    REQUIRE(vmaf_picture_alloc(&pic, VMAF_PIX_FMT_YUV420P, 8, kW, kH) == 0);
    for (size_t k = 0; k < 3; ++k) {
      for (uint32_t y = 0; y < f.planes.height[k]; ++y) {
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-type-reinterpret-cast)
        std::memcpy(static_cast<uint8_t*>(pic.data[k]) + (static_cast<size_t>(y) * static_cast<size_t>(pic.stride[k])),
                    f.planes.data[k] + (static_cast<size_t>(y) * static_cast<size_t>(f.planes.stride_bytes[k])),
                    f.planes.width[k]);
        // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index,cppcoreguidelines-pro-bounds-pointer-arithmetic,cppcoreguidelines-pro-type-reinterpret-cast)
      }
    }
  };
  for (size_t i = 0; i < frames.size(); ++i) {
    VmafPicture ref{};
    VmafPicture dist{};
    copy(frames[i], ref);
    copy(frames[i], dist);
    REQUIRE(vmaf_read_pictures(ctx, &ref, &dist, static_cast<unsigned>(i)) == 0);
  }
  REQUIRE(vmaf_read_pictures(ctx, nullptr, nullptr, 0) == 0);
  std::vector<double> scores;
  for (size_t i = 0; i < frames.size(); ++i) {
    double v = 0.0;
    REQUIRE(vmaf_feature_score_at_index(ctx, "cambi", &v, static_cast<unsigned>(i)) == 0);
    scores.push_back(v);
  }
  vmaf_close(ctx);
  return scores;
}

// A scratch directory removed at the end.
struct Scratch {
  fs::path dir;
  explicit Scratch(const char* tag)
      : dir(fs::temp_directory_path() /
            (std::string("ovt_test_cambi_maps_") + tag + "_" + std::to_string(::getpid()))) {
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  [[nodiscard]] size_t entries() const {
    size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
      (void)e;
      ++n;
    }
    return n;
  }
  [[nodiscard]] std::string options(const char* extra = "") const {
    return R"({"heatmaps_path":")" + dir.generic_string() + "\"" + extra + "}";
  }
};

// Installs `sink` as this thread's MapSink for the scope.
struct WithSink {
  ovt::metrics::ScopedMapSink scope;
  explicit WithSink(ovt::metrics::MapSink* sink) : scope(sink) {}
};

ovt::metrics::OvtMapHeader header_of(const std::vector<uint8_t>& image) {
  const auto h = ovt::metrics::parse_ovtmap(image);
  REQUIRE(h.has_value());
  return *h;
}

float value_at(const std::vector<uint8_t>& image, size_t i) {
  float f = 0.0F;
  std::memcpy(&f, image.data() + ovt::metrics::kOvtMapHeaderSize + (i * sizeof(float)), sizeof f);
  return f;
}

}  // namespace

TEST_CASE("cambi maps: one map per scored frame and scale, equal to libvmaf's raw heat maps",
          "[metrics][vmaf][cambi][fast]") {
  const auto frames = clip();
  Scratch parent("maps");
  Scratch raw_dir("raw");
  CollectSink sink;
  std::vector<Delivered> scored;
  {
    const WithSink with(&sink);
    scored = run_instance(frames, 0, kFrames, parent.options().c_str());
  }
  CHECK(parent.entries() == 0);  // the private directory is gone with the instance
  REQUIRE(scored.size() == kFrames);
  // Acceptance test 1: a map for every frame and every scale.
  REQUIRE(sink.maps.size() == size_t{kFrames} * vm::kCambiScales);
  // The raw files of the same run without a sink: libvmaf's own behaviour, files kept (a bare plugin).
  (void)run_instance(frames, 0, kFrames, raw_dir.options().c_str());
  // Defaults: window 65 at 352x288 -> window (65 * 640 / 375) >> 4 = 6; max weight of 4 differences = 4;
  // 4 * 6 * 6 / 4 = 36.
  constexpr double kMax = 36.0;
  uint32_t w = kW;
  uint32_t h = kH;
  for (uint32_t s = 0; s < vm::kCambiScales; ++s) {
    std::ifstream raw(raw_dir.dir / vm::cambi_heatmap_file(s, w, h), std::ios::binary);
    REQUIRE(raw);
    for (int f = 0; f < kFrames; ++f) {
      INFO("scale " << s << " frame " << f);
      const std::string key = vm::cambi_map_key(s, f);
      REQUIRE(sink.maps.contains(key));
      CHECK(key == "cambi/heat" + std::to_string(s) + "/00000" + std::to_string(f) + "/" + std::to_string(1U << s));
      const auto& image = sink.maps.at(key);
      const auto head = header_of(image);
      CHECK(head.blocks_w == w);
      CHECK(head.blocks_h == h);
      CHECK(head.block_size == (1U << s));
      CHECK(head.component == 0);
      CHECK(head.value_kind == 1);
      CHECK(head.value_min == 0.0F);
      CHECK(head.value_max == static_cast<float>(kMax));
      std::vector<uint16_t> row(size_t{w} * h);
      raw.read(reinterpret_cast<char*>(row.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
               static_cast<std::streamsize>(row.size() * sizeof(uint16_t)));
      REQUIRE(raw);
      size_t mismatches = 0;
      size_t nonzero = 0;
      for (size_t i = 0; i < row.size(); ++i) {
        const float v = value_at(image, i);
        // libvmaf stored (uint16)(65535 / 36 * c); the map holds raw / (65535 / 36).
        mismatches += std::lround(static_cast<double>(v) * (65535.0 / kMax)) == row[i] ? 0U : 1U;
        nonzero += row[i] != 0 ? 1U : 0U;
      }
      CHECK(mismatches == 0);
      if (s == 0) {
        CHECK(nonzero > 0);  // the clip bands
      }
    }
    w = (w + 1U) / 2U;
    h = (h + 1U) / 2U;
  }
  // The FrameScore names the first scale's map under the kernel's local key (decode index).
  for (const auto& d : scored) {
    CHECK(d.map_blob_id == vm::cambi_map_key(0, d.frame));
  }
}

TEST_CASE("cambi maps are keyed by the pair the frame was scored for", "[metrics][vmaf][cambi][fast]") {
  const auto frames = clip();
  Scratch parent("pair");
  CollectSink sink;
  {
    const WithSink with(&sink);
    const ovt::metrics::CurrentMapPair pair(40);
    (void)run_instance(frames, 0, 1, parent.options().c_str());
  }
  // The pair index replaces the decode index in every key, though finish() runs outside any pair.
  CHECK(sink.maps.contains("cambi/heat0/000040/1"));
  CHECK(sink.maps.contains("cambi/heat4/000040/16"));
  CHECK(sink.maps.size() == vm::kCambiScales);
}

TEST_CASE("cambi per-frame scores equal libvmaf's, with and without maps, in chunks, for both EOTFs",
          "[metrics][vmaf][cambi][fast]") {
  const auto frames = clip();
  for (const std::string eotf : {"bt1886", "pq"}) {
    INFO(eotf);
    const auto expected = libvmaf_cambi(frames, {{"eotf", eotf.c_str()}});
    const std::string base = R"("eotf":")" + eotf + "\"";
    const auto expect_equal = [&](const std::vector<Delivered>& got, int first) {
      for (size_t i = 0; i < got.size(); ++i) {
        // Acceptance test 2: bit-exact.
        CHECK(got[i].cambi == expected.at(static_cast<size_t>(first) + i));
      }
    };
    expect_equal(run_instance(frames, 0, kFrames, ("{" + base + "}").c_str()), 0);  // no maps
    Scratch parent("eotf");
    {
      CollectSink sink;
      const WithSink with(&sink);
      expect_equal(run_instance(frames, 0, kFrames, parent.options(("," + base).c_str()).c_str()), 0);
      CHECK(sink.maps.size() == size_t{kFrames} * vm::kCambiScales);
    }
    {
      CollectSink sink;  // one instance per chunk, as a chunked job runs them: the frame indices restart per instance
      const WithSink with(&sink);
      expect_equal(run_instance(frames, 0, 2, parent.options(("," + base).c_str()).c_str()), 0);
      expect_equal(run_instance(frames, 2, kFrames, parent.options(("," + base).c_str()).c_str()), 2);
      CHECK(sink.maps.size() == size_t{kFrames} * vm::kCambiScales);
      for (int f = 0; f < kFrames; ++f) {
        CHECK(sink.maps.contains(vm::cambi_map_key(4, f)));
      }
    }
    CHECK(parent.entries() == 0);
  }
  // The option has an effect: the visibility thresholds differ, so the scores do.
  CHECK(libvmaf_cambi(frames, {{"eotf", "pq"}}) != libvmaf_cambi(frames, {{"eotf", "bt1886"}}));
}

TEST_CASE("cambi maps: a directory that cannot be made costs the maps, not the scores",
          "[metrics][vmaf][cambi][fast]") {
  const auto frames = clip();
  const auto expected = libvmaf_cambi(frames, {});
  Scratch scratch("blocked");
  // A regular file where the parent directory should be.
  const fs::path blocker = scratch.dir / "file";
  std::ofstream(blocker) << "x";
  CollectSink sink;
  const WithSink with(&sink);
  const std::string options = R"({"heatmaps_path":")" + (blocker / "sub").generic_string() + R"("})";
  const auto got = run_instance(frames, 0, kFrames, options.c_str());
  REQUIRE(got.size() == kFrames);
  for (size_t i = 0; i < got.size(); ++i) {
    CHECK(got[i].cambi == expected[i]);
    CHECK(got[i].map_blob_id.empty());
  }
  CHECK(sink.maps.empty());
}

TEST_CASE("cambi maps: a short raw file (full disk) delivers no maps", "[metrics][vmaf][cambi][fast]") {
  Scratch scratch("short");
  CollectSink sink;
  vm::CambiMapParams params;
  params.enc_width = kW;
  params.enc_height = kH;
  // Only two bytes of scale 0.
  std::ofstream(scratch.dir / vm::cambi_heatmap_file(0, kW, kH), std::ios::binary) << "ab";
  const std::array<int64_t, 1> keys = {0};
  CHECK_FALSE(vm::deliver_cambi_maps(scratch.dir, params, keys, sink));
  CHECK(sink.maps.empty());
}

TEST_CASE("cambi maps: stale private directories of killed processes are swept", "[metrics][vmaf][cambi][fast]") {
  Scratch scratch("sweep");
  const fs::path stale = scratch.dir / "ovt-cambi-0000000000000000";
  const fs::path bystander = scratch.dir / "ovt-cambi-keepme";  // no marker file: not ours
  fs::create_directories(stale);
  fs::create_directories(bystander);
  std::ofstream(stale / ".ovt-cambi") << "";
  fs::last_write_time(stale / ".ovt-cambi", fs::file_time_type::clock::now() - std::chrono::hours(24 * 5));
  auto dir = vm::CambiHeatmapDir::create(scratch.dir.string());
  REQUIRE(dir != nullptr);
  CHECK_FALSE(fs::exists(stale));
  CHECK(fs::exists(bystander));
  CHECK(fs::exists(dir->path()));
  const fs::path kept = dir->path();
  dir.reset();
  CHECK_FALSE(fs::exists(kept));
}
