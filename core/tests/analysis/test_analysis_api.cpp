// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.151b: the ovt/analysis.h entry points (chapter 12 §12.3.10) over a real H.264 Annex B stream (a committed
// index_builder fuzz seed) and the plane-emitting mock plugin, found through $OVT_PLUGIN_PATH as a product build
// would find it (chapter 7 §7.5.1). The GOP-local algorithm itself is covered by test_analysis_session.cpp.

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/analysis.h"
#include "ovt/container.h"
#include "ovt/index.h"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;

// The process registry scans $OVT_PLUGIN_PATH on first use: point it at the plane-emitting mock before any test runs.
// WI-2.152: ovt_analysis_open attaches the default disk cache, so it is pointed at a directory of this process's
// own, removed at exit (CTest runs the test cases as parallel processes, so a shared directory would race).
struct CacheDir {
  std::string path = std::string(OVT_TEST_BINARY_DIR) + "/api_cache/" + std::to_string(::getpid());
  ~CacheDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  CacheDir() = default;
  CacheDir(const CacheDir&) = delete;
  CacheDir& operator=(const CacheDir&) = delete;
  CacheDir(CacheDir&&) = delete;
  CacheDir& operator=(CacheDir&&) = delete;
};
const CacheDir g_cache_dir;
const bool g_plugin_path_set = [] {
  const std::string dir = std::string(OVT_MOCK_PLUGIN_ROOT) + "/planes";
  return ::setenv("OVT_PLUGIN_PATH", dir.c_str(), 1) == 0 &&           // NOLINT(concurrency-mt-unsafe): before main()
         ::setenv("OVT_CACHE_DIR", g_cache_dir.path.c_str(), 1) == 0;  // NOLINT(concurrency-mt-unsafe)
}();

Bytes seed(std::string_view name) {
  std::ifstream in(std::filesystem::path(OVT_INDEX_BUILDER_SEEDS) / name, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  b.erase(b.begin());  // the fuzz target's selector byte
  return b;
}

// The module objects are linked without ovt_buffer_free(): a caller-owned buffer is a new[] array (api/buffer.cpp).
Bytes take(ovt_Buffer& buf) {
  const std::unique_ptr<const uint8_t[]> owner(buf.data);  // NOLINT(*-avoid-c-arrays)
  Bytes out;
  if (buf.data != nullptr) {
    out.assign(buf.data, buf.data + buf.size);
  }
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

struct Opened {
  explicit Opened(bool build = true) {
    REQUIRE(g_plugin_path_set);
    file.file = std::make_unique<ovt::io::MemoryFile>(seed("seed_s_h264_baseline.bin"), "baseline.264");
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    if (build) {
      ovt_Buffer index{nullptr, 0};
      REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
      take(index);
    }
  }
  ~Opened() {
    ovt_analysis_close(analysis);
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  [[nodiscard]] const ovt::fb::StreamIndex& index() const {
    const ovt_Buffer buf = ovt_stream_index(stream);
    REQUIRE(buf.data != nullptr);
    return *flatbuffers::GetRoot<ovt::fb::StreamIndex>(buf.data);
  }

  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Analysis* analysis = nullptr;
};

const ovt::fb::FrameAnalysis* as_fa(const Bytes& buf) {
  flatbuffers::Verifier v(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyFrameAnalysisBuffer(v));
  return ovt::fb::GetFrameAnalysis(buf.data());
}

std::string hex_of(const flatbuffers::Vector<uint8_t>& bytes) {
  static constexpr char kDigits[] = "0123456789abcdef";  // NOLINT(*-avoid-c-arrays)
  std::string out;
  for (const uint8_t b : bytes) {
    out.push_back(kDigits[b >> 4U]);
    out.push_back(kDigits[b & 0xFU]);
  }
  return out;
}

uint8_t mock_sample(int d, unsigned stage, unsigned plane, uint32_t x, uint32_t y) {
  return static_cast<uint8_t>((x + 2 * y + static_cast<uint32_t>(d) + 7 * stage + 13 * plane) & 0xFFU);
}

}  // namespace

TEST_CASE("ovt_analysis_open: a built index, the codec's default plugin or a named one", "[analysis][api][fast]") {
  SECTION("the index must be built first") {
    Opened o(false);
    CHECK(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_E_INVALID_ARG);
    CHECK(o.analysis == nullptr);
  }
  SECTION("default plugin for H.264 is the only registered one") {
    Opened o;
    REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
    REQUIRE(o.analysis != nullptr);
    CHECK(std::string_view(ovt_analysis_plugin_id(o.analysis)) == "mockplanes");
    REQUIRE(ovt_analysis_caps(o.analysis) != nullptr);
    CHECK(ovt_analysis_caps(o.analysis)->codec == static_cast<uint8_t>(ovt::fb::Codec::H264));
    CHECK(ovt_analysis_caps(o.analysis)->plane_stages == 0x3U);
  }
  SECTION("by id; an unknown id is OVT_E_INVALID_ARG") {
    Opened o;
    CHECK(ovt_analysis_open(o.stream, "nosuchplugin", &o.analysis) == OVT_E_INVALID_ARG);
    CHECK(o.analysis == nullptr);
    REQUIRE(ovt_analysis_open(o.stream, "mockplanes", &o.analysis) == OVT_OK);
  }
  SECTION("NULL arguments") {
    Opened o;
    CHECK(ovt_analysis_open(nullptr, nullptr, &o.analysis) == OVT_E_INVALID_ARG);
    CHECK(ovt_analysis_open(o.stream, nullptr, nullptr) == OVT_E_INVALID_ARG);
    CHECK(ovt_analysis_plugin_id(nullptr) == nullptr);
    CHECK(ovt_analysis_caps(nullptr) == nullptr);
    ovt_analysis_close(nullptr);
  }
}

TEST_CASE("ovt_analysis_frame: a caller-owned FrameAnalysis whose planes resolve through ovt_analysis_plane",
          "[analysis][api][fast]") {
  Opened o;
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  const auto& index = o.index();
  REQUIRE(index.frames()->size() >= 2);
  const int t = 1;
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_analysis_frame(o.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
  const Bytes first = take(buf);
  const auto* fa = as_fa(first);
  CHECK(fa->frame()->id()->decode_index() == t);
  CHECK(fa->frame()->pts() == index.frames()->Get(t)->pts());  // A6: filled from the index
  REQUIRE(fa->planes() != nullptr);
  REQUIRE(fa->planes()->size() == 6);
  const std::string prefix = hex_of(*index.source_hash()) + "/" + std::to_string(t) + "/";
  CHECK(fa->planes()->Get(0)->blob_id()->str() == prefix + "recon/y");
  CHECK(fa->planes()->Get(5)->blob_id()->str() == prefix + "pred/v");

  for (const auto* p : *fa->planes()) {
    ovt_PlaneView view{};
    REQUIRE(ovt_analysis_plane(o.analysis, p->blob_id()->c_str(), &view) == OVT_OK);
    CHECK(view.struct_size == sizeof(ovt_PlaneView));
    CHECK((view.width == p->width() && view.height == p->height() && view.stage == static_cast<uint8_t>(p->stage())));
    CHECK((view.plane == p->plane() && view.bit_depth == 8 && view.sample_bytes == 1 && view.is_signed == 0));
    CHECK(view.stride_bytes % 64 == 0);
    REQUIRE(view.data != nullptr);
    for (uint32_t y = 0; y < view.height; ++y) {
      for (uint32_t x = 0; x < view.width; ++x) {
        const uint8_t sample = view.data[y * view.stride_bytes + x];  // NOLINT(*-pro-bounds-pointer-arithmetic)
        REQUIRE(sample == mock_sample(t, view.stage, view.plane, x, y));
      }
    }
    // The copy is tightly packed, row by row.
    ovt_Buffer packed{nullptr, 0};
    REQUIRE(ovt_analysis_plane_copy(o.analysis, p->blob_id()->c_str(), &packed) == OVT_OK);
    const Bytes rows = take(packed);
    REQUIRE(rows.size() == static_cast<size_t>(view.width) * view.height);
    for (uint32_t y = 0; y < view.height; ++y) {
      for (uint32_t x = 0; x < view.width; ++x) {
        REQUIRE(rows[static_cast<size_t>(y) * view.width + x] == mock_sample(t, view.stage, view.plane, x, y));
      }
    }
  }
  // Unknown ids, the plugin-local form and NULLs.
  ovt_PlaneView view{};
  CHECK(ovt_analysis_plane(o.analysis, (prefix + "coeff/y").c_str(), &view) == OVT_E_INVALID_ARG);
  CHECK(view.data == nullptr);
  CHECK(ovt_analysis_plane(o.analysis, "1/recon/y", &view) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_plane(o.analysis, nullptr, &view) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_plane(nullptr, "x", &view) == OVT_E_INVALID_ARG);
  ovt_Buffer packed{nullptr, 0};
  CHECK(ovt_analysis_plane_copy(o.analysis, "not-a-blob", &packed) == OVT_E_INVALID_ARG);
  CHECK(packed.data == nullptr);

  // Determinism (§0.7.5): the same request again, through a fresh GOP decode, is byte-identical.
  REQUIRE(ovt_analysis_frame(o.analysis, 0, 0x3U, nullptr, &buf) == OVT_OK);
  take(buf);
  REQUIRE(ovt_analysis_frame(o.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
  CHECK(take(buf) == first);

  // WI-2.152: the frame and its planes went to the default disk cache ($OVT_CACHE_DIR here), and a second handle on
  // the stream is answered from it with the planes resolving (chapter 7 §7.5.5).
  const std::filesystem::path entry = std::filesystem::path(g_cache_dir.path) / hex_of(*index.source_hash());
  CHECK(std::filesystem::is_regular_file(entry / "frames" / "00000001.fa.zst"));
  CHECK(std::filesystem::is_regular_file(entry / "planes" / "00000001" / "recon-y.pl.zst"));
  ovt_Analysis* again = nullptr;
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &again) == OVT_OK);
  REQUIRE(ovt_analysis_frame(again, t, 0x3U, nullptr, &buf) == OVT_OK);
  CHECK(take(buf) == first);
  ovt_PlaneView restored{};
  REQUIRE(ovt_analysis_plane(again, (prefix + "pred/u").c_str(), &restored) == OVT_OK);
  REQUIRE(restored.data != nullptr);
  REQUIRE(restored.width > 0);
  for (uint32_t y = 0; y < restored.height; ++y) {
    for (uint32_t x = 0; x < restored.width; ++x) {
      const uint8_t sample = restored.data[y * restored.stride_bytes + x];  // NOLINT(*-pro-bounds-pointer-arithmetic)
      REQUIRE(sample == mock_sample(t, 1, 1, x, y));
    }
  }
  ovt_analysis_close(again);
}

TEST_CASE("ovt_analysis_frame: argument errors, cancellation through the job, the WI-2.523 stub",
          "[analysis][api][fast]") {
  Opened o;
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  ovt_Buffer buf{nullptr, 0};
  CHECK(ovt_analysis_frame(o.analysis, -1, 0, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_frame(o.analysis, 1 << 20, 0, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_frame(o.analysis, 0, 0, nullptr, nullptr) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_frame(nullptr, 0, 0, nullptr, &buf) == OVT_E_INVALID_ARG);
  CHECK(buf.data == nullptr);

  ovt_Job* job = nullptr;
  REQUIRE(ovt_job_create(&job) == OVT_OK);
  ovt_job_cancel(job);
  CHECK(ovt_analysis_frame(o.analysis, 0, 0, job, &buf) == OVT_E_CANCELLED);
  CHECK(buf.data == nullptr);
  ovt_job_free(job);

  REQUIRE(ovt_job_create(&job) == OVT_OK);
  REQUIRE(ovt_analysis_frame(o.analysis, 0, 0, job, &buf) == OVT_OK);
  CHECK(as_fa(take(buf))->frame()->id()->decode_index() == 0);
  ovt_job_free(job);

  const auto cb = [](const ovt_Buffer*, void*) -> int { return 0; };
  CHECK(ovt_analysis_range(o.analysis, 0, 1, 0, nullptr, cb, nullptr) == OVT_E_UNSUPPORTED);
  CHECK(ovt_analysis_range(o.analysis, 0, 1, 0, nullptr, nullptr, nullptr) == OVT_E_INVALID_ARG);
}
