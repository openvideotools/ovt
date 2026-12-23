// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.151b: the ovt/analysis.h entry points (chapter 12 §12.3.10) over a real H.264 Annex B stream (a committed
// index_builder fuzz seed) and the plane-emitting mock plugin, found through $OVT_PLUGIN_PATH as a product build
// would find it (chapter 7 §7.5.1). The GOP-local algorithm itself is covered by test_analysis_session.cpp.
// WI-2.523: ovt_analysis_range() and the ANA-LRU-0001 eviction diagnostic over a synthetic 60-frame single-GOP
// H.264 stream (SPS, PPS, one IDR and 59 P slices with header-only payloads: the mock plugin decodes nothing).

#include <flatbuffers/flatbuffers.h>
#include <sys/resource.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "api/analysis_internal.hpp"
#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/analysis.h"
#include "ovt/cache.h"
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

// A minimal H.264 RBSP writer (Exp-Golomb and fixed-width fields, emulation prevention on output) for the synthetic
// range stream; the slice-header tests under core/tests/syntax/h264 carry the same shape.
class BitWriter {
 public:
  void u(unsigned n, uint64_t v) {
    for (unsigned i = n; i-- > 0;) {
      bits_.push_back(((v >> i) & 1U) != 0);
    }
  }
  void flag(bool v) { u(1, v ? 1 : 0); }
  void ue(uint32_t v) {
    const uint64_t code = uint64_t{v} + 1;
    unsigned len = 0;
    while ((code >> len) > 1) {
      ++len;
    }
    u(len, 0);
    u(len + 1, code);
  }
  void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * int64_t{v})); }
  void nal(unsigned ref_idc, unsigned type) {
    u(1, 0);
    u(2, ref_idc);
    u(5, type);
  }
  void trailing() {
    u(1, 1);
    while (bits_.size() % 8 != 0) {
      u(1, 0);
    }
  }
  // Appends the NAL unit with a 4-byte start code and emulation prevention to `out`.
  void emit(Bytes& out) const {
    out.insert(out.end(), {0, 0, 0, 1});
    unsigned zeros = 0;
    for (std::size_t i = 0; i < bits_.size(); i += 8) {
      uint8_t byte = 0;
      for (std::size_t b = 0; b < 8 && i + b < bits_.size(); ++b) {
        byte = static_cast<uint8_t>((static_cast<unsigned>(byte) << 1U) | (bits_[i + b] ? 1U : 0U));
      }
      if (zeros >= 2 && byte <= 3) {
        out.push_back(3);
        zeros = 0;
      }
      out.push_back(byte);
      zeros = byte == 0 ? zeros + 1 : 0;
    }
  }

 private:
  std::vector<bool> bits_;
};

// An Annex B H.264 Baseline stream of `frames` frames in one GOP: SPS (16×16, poc_type 2, 8-bit frame_num), PPS,
// an IDR and P slices whose headers the index builder parses; the slice data is a few filler bytes.
Bytes synthetic_h264(int frames) {
  Bytes out;
  BitWriter sps;
  sps.nal(3, 7);
  sps.u(8, 66);  // Baseline
  sps.u(8, 0);   // constraint flags
  sps.u(8, 30);  // level 3.0
  sps.ue(0);     // seq_parameter_set_id
  sps.ue(4);     // log2_max_frame_num_minus4: 8-bit frame_num
  sps.ue(2);     // pic_order_cnt_type 2: output order = decode order
  sps.ue(1);     // max_num_ref_frames
  sps.flag(false);
  sps.ue(0);        // pic_width_in_mbs_minus1
  sps.ue(0);        // pic_height_in_map_units_minus1
  sps.flag(true);   // frame_mbs_only_flag
  sps.flag(false);  // direct_8x8_inference_flag
  sps.flag(false);  // frame_cropping_flag
  sps.flag(false);  // vui_parameters_present_flag
  sps.trailing();
  sps.emit(out);
  BitWriter pps;
  pps.nal(3, 8);
  pps.ue(0);        // pic_parameter_set_id
  pps.ue(0);        // seq_parameter_set_id
  pps.flag(false);  // entropy_coding_mode_flag (CAVLC)
  pps.flag(false);  // bottom_field_pic_order_in_frame_present_flag
  pps.ue(0);        // num_slice_groups_minus1
  pps.ue(0);        // num_ref_idx_l0_default_active_minus1
  pps.ue(0);        // num_ref_idx_l1_default_active_minus1
  pps.flag(false);  // weighted_pred_flag
  pps.u(2, 0);      // weighted_bipred_idc
  pps.se(0);        // pic_init_qp_minus26
  pps.se(0);        // pic_init_qs_minus26
  pps.se(0);        // chroma_qp_index_offset
  pps.flag(false);  // deblocking_filter_control_present_flag
  pps.flag(false);  // constrained_intra_pred_flag
  pps.flag(false);  // redundant_pic_cnt_present_flag
  pps.trailing();
  pps.emit(out);
  for (int n = 0; n < frames; ++n) {
    const bool idr = n == 0;
    BitWriter slice;
    slice.nal(idr ? 3 : 2, idr ? 5 : 1);
    slice.ue(0);                                 // first_mb_in_slice
    slice.ue(idr ? 7 : 5);                       // slice_type: I / P (all slices of the picture)
    slice.ue(0);                                 // pic_parameter_set_id
    slice.u(8, static_cast<uint64_t>(n % 256));  // frame_num
    if (idr) {
      slice.ue(0);  // idr_pic_id
    } else {
      slice.flag(false);  // num_ref_idx_active_override_flag
      slice.flag(false);  // ref_pic_list_modification_flag_l0
    }
    if (idr) {
      slice.flag(false);  // no_output_of_prior_pics_flag
      slice.flag(false);  // long_term_reference_flag
    } else {
      slice.flag(false);  // adaptive_ref_pic_marking_mode_flag
    }
    slice.se(0);  // slice_qp_delta
    // Filler "slice data" of a frame-dependent length (the mock derives its grid width from the byte count).
    for (int i = 0; i < 4 + n % 7; ++i) {
      slice.u(8, 0xA5U);
    }
    slice.trailing();
    slice.emit(out);
  }
  return out;
}

struct Opened {
  explicit Opened(bool build = true) : Opened(seed("seed_s_h264_baseline.bin"), build) {}
  explicit Opened(Bytes bytes, bool build = true) {
    REQUIRE(g_plugin_path_set);
    file.file = std::make_unique<ovt::io::MemoryFile>(std::move(bytes), "baseline.264");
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

TEST_CASE("ovt_analysis_frame: argument errors, cancellation through the job", "[analysis][api][fast]") {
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
}

// ---- WI-2.523: ovt_analysis_range and the plane LRU ------------------------------------------------------------

namespace {

constexpr int kGopFrames = 60;

// What the range callback collects: the decode indices in callback order and the delivered buffers.
struct Collected {
  std::vector<int> order;
  std::vector<Bytes> frames;
  std::vector<std::string> blob_ids;  // every FrameAnalysis.planes[].blob_id, in order
  int stop_after = 0;                 // > 0: return 1 from that call on
  ovt_Job* cancel_job = nullptr;      // cancel this job from the callback of the `cancel_at`-th frame
  int cancel_at = 0;
};

int collect(const ovt_Buffer* fa, void* user) {
  auto& c = *static_cast<Collected*>(user);
  const Bytes copy(fa->data, fa->data + fa->size);  // NOLINT(*-pro-bounds-pointer-arithmetic): a C buffer
  const auto* root = as_fa(copy);
  c.order.push_back(root->frame()->id()->decode_index());
  if (root->planes() != nullptr) {
    for (const auto* p : *root->planes()) {
      c.blob_ids.emplace_back(p->blob_id()->str());
    }
  }
  c.frames.push_back(copy);
  const auto n = static_cast<int>(c.order.size());
  if (c.cancel_job != nullptr && n == c.cancel_at) {
    ovt_job_cancel(c.cancel_job);
  }
  return c.stop_after > 0 && n >= c.stop_after ? 1 : 0;
}

std::string last_error() {
  return ovt_last_error_json();
}

// Peak resident set size of this process so far, in bytes.
uint64_t peak_rss_bytes() {
  rusage usage{};
  REQUIRE(getrusage(RUSAGE_SELF, &usage) == 0);
#ifdef __APPLE__
  return static_cast<uint64_t>(usage.ru_maxrss);
#else
  return static_cast<uint64_t>(usage.ru_maxrss) * 1024U;
#endif
}

// Sets $OVT_MOCK_PLANE_SIZE for the lifetime of the object (the planes mock reads it at every pull).
struct MockPlaneSize {
  explicit MockPlaneSize(const char* size) {
    REQUIRE(::setenv("OVT_MOCK_PLANE_SIZE", size, 1) == 0);  // NOLINT(concurrency-mt-unsafe): single-threaded here
  }
  ~MockPlaneSize() { ::unsetenv("OVT_MOCK_PLANE_SIZE"); }  // NOLINT(concurrency-mt-unsafe)
  MockPlaneSize(const MockPlaneSize&) = delete;
  MockPlaneSize& operator=(const MockPlaneSize&) = delete;
  MockPlaneSize(MockPlaneSize&&) = delete;
  MockPlaneSize& operator=(MockPlaneSize&&) = delete;
};

}  // namespace

TEST_CASE("the synthetic 60-frame GOP indexes as one RAP and 59 P frames", "[analysis][api][fast]") {
  Opened o(synthetic_h264(kGopFrames));
  const auto& index = o.index();
  REQUIRE(index.frames() != nullptr);
  REQUIRE(index.frames()->size() == kGopFrames);
  CHECK(index.frames()->Get(0)->is_rap());
  for (flatbuffers::uoffset_t d = 1; d < kGopFrames; ++d) {
    CHECK_FALSE(index.frames()->Get(d)->is_rap());
  }
}

TEST_CASE(
    "WI-2.523 AT1: ovt_analysis_range(0, 59) invokes the callback 60 times in decode order and the planes of"
    " a 4K GOP stay under 1 GB",
    "[analysis][api][fast]") {
  // The disk cache would otherwise compress 60 frames of 4K planes (chapter 7 §7.5.5); this test is about the
  // in-memory plane LRU.
  REQUIRE(ovt_cache_set_enabled(0) == OVT_OK);
  Opened o(synthetic_h264(kGopFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  const uint64_t before = peak_rss_bytes();
  Collected c;
  {
    const MockPlaneSize four_k("3840x2160");
    REQUIRE(ovt_analysis_range(o.analysis, 0, kGopFrames - 1, 0x3U, nullptr, collect, &c) == OVT_OK);
  }
  REQUIRE(c.order.size() == kGopFrames);
  for (int d = 0; d < kGopFrames; ++d) {
    CHECK(c.order[static_cast<size_t>(d)] == d);
  }
  CHECK(c.blob_ids.size() == static_cast<size_t>(kGopFrames) * 6);
  // 60 frames × 2 stages of 4K 4:2:0 8-bit planes are ~1.5 GB; the 4-frame LRU keeps the last four frames (24
  // blobs, ~100 MB) resident and evicted the other 56 (§0.7 rule 3, D5). The store's own statistics are the
  // deterministic check of that budget.
  const auto stats = ovt::api::analysis_store_stats(*o.analysis);
  CHECK(stats.plane_frames == 4);
  CHECK(stats.plane_blobs == 24);
  CHECK(stats.evictions == kGopFrames - 4);
  CHECK(stats.plane_bytes > 80ULL * 1024 * 1024);
  CHECK(stats.plane_bytes < 120ULL * 1024 * 1024);
  // The spec's AT1 line: total RSS stays under 1 GB. The peak RSS the range adds is far above the ~100 MB resident
  // because the allocator keeps freed 8-25 MB plane buffers for reuse, and it is noisy: measured 296 MiB (Linux x64
  // debug), 295-305 MiB (Linux x64 release), 379 and 638 MiB (macOS arm64 debug, two runs), 734 MiB (macOS arm64
  // release, under CI load). The delta bound is therefore 900 MiB for every build: still below the ~1.5 GB an
  // unbounded store would add, while the store statistics above carry the precise check.
  const uint64_t after = peak_rss_bytes();
  CHECK(after < 1024ULL * 1024 * 1024);
  CHECK(after - before < 900ULL * 1024 * 1024);
  // The last frame's planes are resident at the 4K size.
  ovt_PlaneView view{};
  REQUIRE(ovt_analysis_plane(o.analysis, c.blob_ids.back().c_str(), &view) == OVT_OK);
  CHECK((view.width == 1920 && view.height == 1080 && view.stage == 1 && view.plane == 2));
  REQUIRE(ovt_analysis_plane(o.analysis, c.blob_ids[c.blob_ids.size() - 6].c_str(), &view) == OVT_OK);
  CHECK((view.width == 3840 && view.height == 2160 && view.stage == 0 && view.plane == 0));
  REQUIRE(view.data != nullptr);
  CHECK(view.data[0] == mock_sample(kGopFrames - 1, 0, 0, 0, 0));
  const uint8_t* row7 = view.data + static_cast<size_t>(view.stride_bytes) * 7;  // NOLINT(*-pointer-arithmetic)
  CHECK(row7[5] == mock_sample(kGopFrames - 1, 0, 0, 5, 7));                     // NOLINT(*-pointer-arithmetic)
  REQUIRE(ovt_cache_set_enabled(1) == OVT_OK);
}

TEST_CASE("WI-2.523 AT2: a blob of a frame evicted from the 4-frame plane LRU is OVT_E_INVALID_ARG with ANA-LRU-0001",
          "[analysis][api][fast]") {
  Opened o(synthetic_h264(kGopFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  Collected c;
  REQUIRE(ovt_analysis_range(o.analysis, 0, kGopFrames - 1, 0x3U, nullptr, collect, &c) == OVT_OK);
  REQUIRE(c.blob_ids.size() == static_cast<size_t>(kGopFrames) * 6);
  const auto ids_of = [&](int d) {
    return std::vector<std::string>(c.blob_ids.begin() + static_cast<long>(d) * 6,
                                    c.blob_ids.begin() + static_cast<long>(d + 1) * 6);
  };
  ovt_PlaneView view{};
  ovt_Buffer packed{nullptr, 0};
  // Evicted by frame (§12.3.10 notes): every blob of frame 0, and of frame 55, raises the diagnostic …
  for (const int d : {0, 1, 30, kGopFrames - 5}) {
    for (const std::string& id : ids_of(d)) {
      CHECK(ovt_analysis_plane(o.analysis, id.c_str(), &view) == OVT_E_INVALID_ARG);
      CHECK(view.data == nullptr);
      const std::string err = last_error();
      CHECK(err.find("\"ANA-LRU-0001\"") != std::string::npos);
      CHECK(err.find("plane blob '" + id + "' is no longer resident (evicted from the 4-frame plane LRU)") !=
            std::string::npos);
      CHECK(ovt_analysis_plane_copy(o.analysis, id.c_str(), &packed) == OVT_E_INVALID_ARG);
      CHECK(packed.data == nullptr);
      CHECK(last_error().find("ANA-LRU-0001") != std::string::npos);
    }
  }
  // … while the last four frames are all resident, with the samples of their frame.
  for (int d = kGopFrames - 4; d < kGopFrames; ++d) {
    for (const std::string& id : ids_of(d)) {
      REQUIRE(ovt_analysis_plane(o.analysis, id.c_str(), &view) == OVT_OK);
      REQUIRE(view.data != nullptr);
      CHECK(view.data[0] == mock_sample(d, view.stage, view.plane, 0, 0));
      CHECK(last_error() == "null");
    }
  }
  // A blob this handle never delivered is OVT_E_INVALID_ARG without the diagnostic: a stage the mock does not
  // emit, a frame outside the range, the plugin-local form, and a well-formed id of another stream.
  const std::string prefix = hex_of(*o.index().source_hash()) + "/";
  const std::vector<std::string> foreign = {prefix + "3/coeff/y", prefix + "0/recon/a", "5/recon/y",
                                            std::string(64, 'a') + "/0/recon/y", "not-a-blob"};
  for (const std::string& id : foreign) {
    CHECK(ovt_analysis_plane(o.analysis, id.c_str(), &view) == OVT_E_INVALID_ARG);
    CHECK(last_error() == "null");
  }
  // A frame decoded again is resident again, and the earlier resident frames move out in LRU order.
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_analysis_frame(o.analysis, 0, 0x3U, nullptr, &buf) == OVT_OK);
  take(buf);
  CHECK(ovt_analysis_plane(o.analysis, ids_of(0)[0].c_str(), &view) == OVT_OK);
  CHECK(ovt_analysis_plane(o.analysis, ids_of(kGopFrames - 4)[0].c_str(), &view) == OVT_E_INVALID_ARG);
  CHECK(last_error().find("ANA-LRU-0001") != std::string::npos);
  CHECK(ovt_analysis_plane(o.analysis, ids_of(kGopFrames - 3)[0].c_str(), &view) == OVT_OK);
}

TEST_CASE("ovt_analysis_range: a non-zero callback return and a cancelled job stop with OVT_E_CANCELLED",
          "[analysis][api][fast]") {
  Opened o(synthetic_h264(kGopFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  SECTION("the callback stops the range") {
    Collected c;
    c.stop_after = 10;
    CHECK(ovt_analysis_range(o.analysis, 0, kGopFrames - 1, 0x3U, nullptr, collect, &c) == OVT_E_CANCELLED);
    CHECK(c.order.size() == 10);
    CHECK(c.order.back() == 9);
    // The decoder is kept: the range continues from the warm state.
    Collected rest;
    CHECK(ovt_analysis_range(o.analysis, 10, 12, 0x3U, nullptr, collect, &rest) == OVT_OK);
    CHECK(rest.order == std::vector<int>{10, 11, 12});
  }
  SECTION("a job cancelled from the callback stops before the next frame") {
    ovt_Job* job = nullptr;
    REQUIRE(ovt_job_create(&job) == OVT_OK);
    Collected c;
    c.cancel_job = job;
    c.cancel_at = 5;
    CHECK(ovt_analysis_range(o.analysis, 0, kGopFrames - 1, 0x3U, job, collect, &c) == OVT_E_CANCELLED);
    CHECK(c.order == std::vector<int>{0, 1, 2, 3, 4});
    ovt_job_free(job);
  }
  SECTION("an already cancelled job makes no callback") {
    ovt_Job* job = nullptr;
    REQUIRE(ovt_job_create(&job) == OVT_OK);
    ovt_job_cancel(job);
    Collected c;
    CHECK(ovt_analysis_range(o.analysis, 0, 3, 0x3U, job, collect, &c) == OVT_E_CANCELLED);
    CHECK(c.order.empty());
    ovt_job_free(job);
  }
  SECTION("a job reports progress in frames of the range (FR-API-004)") {
    ovt_Job* job = nullptr;
    REQUIRE(ovt_job_create(&job) == OVT_OK);
    Collected c;
    CHECK(ovt_analysis_range(o.analysis, 20, 29, 0x1U, job, collect, &c) == OVT_OK);
    CHECK(c.order.size() == 10);
    ovt_JobProgress progress{};
    progress.struct_size = sizeof(ovt_JobProgress);
    ovt_job_progress(job, &progress);
    CHECK((progress.done == 10 && progress.total == 10));
    CHECK(std::string_view(progress.stage) == "analysis");
    ovt_job_free(job);
  }
}

TEST_CASE("ovt_analysis_range: argument errors, an empty plane mask, determinism", "[analysis][api][fast]") {
  Opened o(synthetic_h264(kGopFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  Collected c;
  CHECK(ovt_analysis_range(nullptr, 0, 1, 0, nullptr, collect, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_range(o.analysis, 0, 1, 0, nullptr, nullptr, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_range(o.analysis, -1, 1, 0, nullptr, collect, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_range(o.analysis, 5, 4, 0, nullptr, collect, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_range(o.analysis, 0, kGopFrames, 0, nullptr, collect, &c) == OVT_E_INVALID_ARG);
  CHECK(ovt_analysis_range(o.analysis, kGopFrames, kGopFrames, 0, nullptr, collect, &c) == OVT_E_INVALID_ARG);
  CHECK(c.order.empty());

  // Mask 0 over a single-frame range is one callback (the planes listed depend on what the disk cache holds from
  // earlier test cases of this process, chapter 7 §7.5.5, so they are not checked here).
  CHECK(ovt_analysis_range(o.analysis, 7, 7, 0, nullptr, collect, &c) == OVT_OK);
  REQUIRE(c.order == std::vector<int>{7});

  // §0.7.5: the same range through a fresh GOP decode is byte-identical.
  Collected first;
  REQUIRE(ovt_analysis_range(o.analysis, 0, 11, 0x3U, nullptr, collect, &first) == OVT_OK);
  Collected second;
  REQUIRE(ovt_analysis_range(o.analysis, 0, 11, 0x3U, nullptr, collect, &second) == OVT_OK);
  CHECK(first.frames == second.frames);
  // … and equals ovt_analysis_frame() frame by frame.
  for (int d = 0; d < 12; ++d) {
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_analysis_frame(o.analysis, d, 0x3U, nullptr, &buf) == OVT_OK);
    CHECK(take(buf) == first.frames[static_cast<size_t>(d)]);
  }
}

// ---- #1298: frames cached on the way to a target are cached in their delivered (A6) form ------------------------

namespace {

// Points the default cache at an empty directory of its own for the lifetime of the object (cold cache), or disables
// it; restores the process default ($OVT_CACHE_DIR, enabled) afterwards.
struct ScopedCache {
  explicit ScopedCache(const std::string& name) : path(g_cache_dir.path + "/" + name) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    REQUIRE(ovt_cache_set_dir(path.c_str()) == OVT_OK);
  }
  ScopedCache() { REQUIRE(ovt_cache_set_enabled(0) == OVT_OK); }
  ~ScopedCache() {
    ovt_cache_set_dir(nullptr);
    ovt_cache_set_enabled(1);
  }
  ScopedCache(const ScopedCache&) = delete;
  ScopedCache& operator=(const ScopedCache&) = delete;
  ScopedCache(ScopedCache&&) = delete;
  ScopedCache& operator=(ScopedCache&&) = delete;
  std::string path;
};

constexpr int kRangeFrames = 16;

// The decode indices whose records differ between `a` and `b` (also every index past the shorter of the two), so a
// failure names frames instead of printing kilobytes of FlatBuffer.
std::vector<int> differing(const std::vector<Bytes>& a, const std::vector<Bytes>& b, int first = 0) {
  std::vector<int> out;
  for (size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
    if (i >= a.size() || i >= b.size() || a[i] != b[i]) {
      out.push_back(first + static_cast<int>(i));
    }
  }
  return out;
}

// ovt_analysis_frame(d, mask 0) for every frame on a handle with no cache, each decoded as the target from the RAP
// (in reverse order, so the decoder never continues): the delivered form of each record.
std::vector<Bytes> uncached_frames() {
  const ScopedCache off;
  Opened o(synthetic_h264(kRangeFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  std::vector<Bytes> out(kRangeFrames);
  for (int d = kRangeFrames - 1; d >= 0; --d) {
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_analysis_frame(o.analysis, d, 0, nullptr, &buf) == OVT_OK);
    out[static_cast<size_t>(d)] = take(buf);
  }
  return out;
}

// Every record of ovt_analysis_range(first, last, mask 0) on a new handle (over the current default cache).
std::vector<Bytes> range_frames(int first, int last) {
  Opened o(synthetic_h264(kRangeFrames));
  REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
  Collected c;
  REQUIRE(ovt_analysis_range(o.analysis, first, last, 0, nullptr, collect, &c) == OVT_OK);
  return c.frames;
}

// ovt_analysis_frame(d, mask 0) on a new handle (over the current default cache) for every frame.
std::vector<Bytes> fresh_handle_frames() {
  std::vector<Bytes> out;
  for (int d = 0; d < kRangeFrames; ++d) {
    Opened o(synthetic_h264(kRangeFrames));
    REQUIRE(ovt_analysis_open(o.stream, nullptr, &o.analysis) == OVT_OK);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_analysis_frame(o.analysis, d, 0, nullptr, &buf) == OVT_OK);
    out.push_back(take(buf));
  }
  return out;
}

}  // namespace

TEST_CASE("#1298: the delivered form of a frame carries the index identity and qp_hist", "[analysis][api][fast]") {
  const auto reference = uncached_frames();
  Opened o(synthetic_h264(kRangeFrames));
  for (int d = 0; d < kRangeFrames; ++d) {
    const auto* fa = as_fa(reference[static_cast<size_t>(d)]);
    const auto* f = o.index().frames()->Get(static_cast<uint32_t>(d));
    CHECK(fa->frame()->id()->decode_index() == d);
    CHECK(fa->frame()->id()->display_index() == f->id()->display_index());
    CHECK(fa->frame()->is_rap() == f->is_rap());
    REQUIRE(fa->qp_hist() != nullptr);
    CHECK(fa->qp_hist()->size() == 256);
  }
}

TEST_CASE("#1298: range records equal ovt_analysis_frame() records on a cold cache", "[analysis][api][fast]") {
  const auto reference = uncached_frames();
  const ScopedCache cold("issue1298_cold");
  // Every frame of the range is a target here, and is cached in the delivered form.
  CHECK(differing(range_frames(0, kRangeFrames - 1), reference).empty());
  // Served from the cache on new handles.
  CHECK(differing(fresh_handle_frames(), reference).empty());
}

TEST_CASE("#1298: frames cached on the way to a later target are served in their delivered form",
          "[analysis][api][fast]") {
  const auto reference = uncached_frames();
  const ScopedCache warm("issue1298_warm");
  // A range that starts at a later target caches frames 0..7 on the way (§7.5.3 A4).
  constexpr int kLater = kRangeFrames / 2;
  const auto tail = range_frames(kLater, kRangeFrames - 1);
  REQUIRE(tail.size() == static_cast<size_t>(kRangeFrames - kLater));
  CHECK(differing(tail, std::vector<Bytes>(reference.begin() + kLater, reference.end()), kLater).empty());
  // Every record now comes back as the uncached frame() record, whether it was a target or an intermediate frame.
  CHECK(differing(range_frames(0, kRangeFrames - 1), reference).empty());
  CHECK(differing(fresh_handle_frames(), reference).empty());
  // Every other frame as targets (the `ovt analyze --range every:2` pattern of #1296) on a new cache.
  const ScopedCache every2("issue1298_every2");
  {
    Opened a(synthetic_h264(kRangeFrames));
    REQUIRE(ovt_analysis_open(a.stream, nullptr, &a.analysis) == OVT_OK);
    for (int d = 0; d < kRangeFrames; d += 2) {
      ovt_Buffer buf{nullptr, 0};
      REQUIRE(ovt_analysis_frame(a.analysis, d, 0, nullptr, &buf) == OVT_OK);
      const bool same = take(buf) == reference[static_cast<size_t>(d)];
      CAPTURE(d);
      CHECK(same);
    }
  }
  CHECK(differing(fresh_handle_frames(), reference).empty());
}
