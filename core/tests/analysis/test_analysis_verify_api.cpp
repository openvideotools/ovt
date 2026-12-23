// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.521d: the ovt_verify_* handle of ovt/analysis.h (chapter 12 §12.3.10, chapter 7 §7.6.4) over two plane-emitting
// mock plugins ("mockplanes" and "mockplanes2", same planes, grids and tree unless $OVT_MOCK_FLIP names one) on the
// H.264 B-pyramid seed of the index_builder fuzz target. Own executable: the process plugin registry scans
// $OVT_PLUGIN_PATH once, and this one needs both variants. The disk cache is off (a flipped sample must come from the
// plugin, not from a record cached by an earlier case).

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
#include <utility>
#include <vector>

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

struct CacheDir {
  std::string path = std::string(OVT_TEST_BINARY_DIR) + "/verify_api_cache/" + std::to_string(::getpid());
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
const bool g_env_set = [] {
  const std::string dirs =
      std::string(OVT_MOCK_PLUGIN_ROOT) + "/planes:" + std::string(OVT_MOCK_PLUGIN_ROOT) + "/planes2";
  return ::setenv("OVT_PLUGIN_PATH", dirs.c_str(), 1) == 0 &&            // NOLINT(concurrency-mt-unsafe): before main()
         ::setenv("OVT_CACHE_DIR", g_cache_dir.path.c_str(), 1) == 0 &&  // NOLINT(concurrency-mt-unsafe)
         ::unsetenv("OVT_MOCK_FLIP") == 0 &&                             // NOLINT(concurrency-mt-unsafe)
         ovt_cache_set_enabled(0) == OVT_OK;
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
    out.assign(buf.data, buf.data + buf.size);  // NOLINT(*-pro-bounds-pointer-arithmetic)
  }
  buf = ovt_Buffer{nullptr, 0};
  return out;
}

std::string last_error() {
  return ovt_last_error_json();
}

// The flip hook of the mock: "<id>:<decode_index>:<plane>:<x>:<y>"; cleared by the destructor.
struct Flip {
  explicit Flip(const std::string& spec) {
    REQUIRE(::setenv("OVT_MOCK_FLIP", spec.c_str(), 1) == 0);  // NOLINT(concurrency-mt-unsafe)
  }
  ~Flip() { ::unsetenv("OVT_MOCK_FLIP"); }  // NOLINT(concurrency-mt-unsafe)
  Flip(const Flip&) = delete;
  Flip& operator=(const Flip&) = delete;
  Flip(Flip&&) = delete;
  Flip& operator=(Flip&&) = delete;
};

struct Opened {
  Opened() {
    REQUIRE(g_env_set);
    file.file = std::make_unique<ovt::io::MemoryFile>(seed("seed_s_h264_high_bpyramid.bin"), "bpyramid.264");
    REQUIRE(ovt_container_open(&file, &container) == OVT_OK);
    REQUIRE(ovt_stream_open(container, 0, &stream) == OVT_OK);
    ovt_Buffer index{nullptr, 0};
    REQUIRE(ovt_stream_build_index(stream, nullptr, &index) == OVT_OK);
    take(index);
    REQUIRE(ovt_analysis_open(stream, "mockplanes", &primary) == OVT_OK);
    REQUIRE(ovt_analysis_open(stream, "mockplanes2", &oracle) == OVT_OK);
  }
  ~Opened() {
    ovt_verify_close(verify);
    ovt_analysis_close(oracle);
    ovt_analysis_close(primary);
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Opened(const Opened&) = delete;
  Opened& operator=(const Opened&) = delete;
  Opened(Opened&&) = delete;
  Opened& operator=(Opened&&) = delete;

  void open_verify(const ovt_VerifyOptions* options = nullptr) {
    REQUIRE(ovt_verify_open(primary, oracle, options, &verify) == OVT_OK);
    REQUIRE(verify != nullptr);
  }
  // The stream's frame count from its index (ovt_stream_frame_count() is a WI-1.125 stub still).
  [[nodiscard]] int frame_count() const {
    const ovt_Buffer buf = ovt_stream_index(stream);
    REQUIRE(buf.data != nullptr);
    return static_cast<int>(flatbuffers::GetRoot<ovt::fb::StreamIndex>(buf.data)->frames()->size());
  }

  ovt_File file;
  ovt_Container* container = nullptr;
  ovt_Stream* stream = nullptr;
  ovt_Analysis* primary = nullptr;
  ovt_Analysis* oracle = nullptr;
  ovt_Verify* verify = nullptr;
};

const ovt::fb::VerifyReport* as_report(const Bytes& buf) {
  flatbuffers::Verifier v(buf.data(), buf.size());
  REQUIRE(v.VerifyBuffer<ovt::fb::VerifyReport>(nullptr));
  return flatbuffers::GetRoot<ovt::fb::VerifyReport>(buf.data());
}

// Verifies frame `t` and returns the one-frame report.
Bytes verify_frame(const Opened& o, int t, ovt_Job* job = nullptr) {
  ovt_Buffer out{nullptr, 0};
  const ovt_status st = ovt_verify_frame(o.verify, t, job, &out);
  INFO(last_error());
  REQUIRE(st == OVT_OK);
  REQUIRE(out.data != nullptr);
  return take(out);
}

std::vector<std::string> codes_of(const ovt::fb::VerifyFrame& frame) {
  std::vector<std::string> codes;
  if (frame.diagnostics() != nullptr) {
    for (const ovt::fb::Diagnostic* d : *frame.diagnostics()) {
      codes.push_back(d->code()->str());
    }
  }
  return codes;
}

std::string check_status(const ovt::fb::VerifyReport& r, std::string_view name) {
  REQUIRE(r.checks() != nullptr);
  for (const ovt::fb::VerifyCheck* c : *r.checks()) {
    if (c->name()->string_view() == name) {
      return c->status()->str();
    }
  }
  FAIL("no check " << name);
  return {};
}

}  // namespace

TEST_CASE("ovt_verify_open: argument checks, struct_size and the checks bits", "[analysis][api][verify][fast]") {
  Opened o;
  ovt_Verify* v = nullptr;
  CHECK(ovt_verify_open(nullptr, o.oracle, nullptr, &v) == OVT_E_INVALID_ARG);
  CHECK(ovt_verify_open(o.primary, nullptr, nullptr, &v) == OVT_E_INVALID_ARG);
  CHECK(ovt_verify_open(o.primary, o.oracle, nullptr, nullptr) == OVT_E_INVALID_ARG);
  CHECK(v == nullptr);
  // The short-struct conformance rule (§12.3.1 rule 7, #1207 pattern): smaller than v1 is refused, larger accepted.
  ovt_VerifyOptions options{};
  options.struct_size = sizeof(ovt_VerifyOptions) - 4;
  CHECK(ovt_verify_open(o.primary, o.oracle, &options, &v) == OVT_E_INVALID_ARG);
  CHECK(v == nullptr);
  options.struct_size = sizeof(ovt_VerifyOptions);
  options.checks = 0x10U;  // an unknown bit
  CHECK(ovt_verify_open(o.primary, o.oracle, &options, &v) == OVT_E_INVALID_ARG);
  options.checks = OVT_VERIFY_ALL;
  options.struct_size = sizeof(ovt_VerifyOptions) + 64;
  REQUIRE(ovt_verify_open(o.primary, o.oracle, &options, &v) == OVT_OK);
  REQUIRE(v != nullptr);
  ovt_verify_close(v);
  ovt_verify_close(nullptr);

  SECTION("the two handles must be bound to the same stream") {
    Opened other;
    CHECK(ovt_verify_open(o.primary, other.oracle, nullptr, &v) == OVT_E_INVALID_ARG);
    CHECK(v == nullptr);
  }
  SECTION("NULL handles on the other entry points") {
    ovt_Buffer buf{nullptr, 0};
    ovt_PlaneView view{};
    CHECK(ovt_verify_frame(nullptr, 0, nullptr, &buf) == OVT_E_INVALID_ARG);
    CHECK(ovt_verify_report(nullptr, &buf) == OVT_E_INVALID_ARG);
    CHECK(ovt_verify_map(nullptr, "verify/0", &view) == OVT_E_INVALID_ARG);
    CHECK(view.struct_size == sizeof(ovt_PlaneView));
    o.open_verify();
    CHECK(ovt_verify_report(o.verify, nullptr) == OVT_E_INVALID_ARG);
    CHECK(ovt_verify_map(o.verify, nullptr, &view) == OVT_E_INVALID_ARG);
    CHECK(ovt_verify_frame(o.verify, -1, nullptr, &buf) == OVT_E_INVALID_ARG);
    CHECK(ovt_verify_frame(o.verify, o.frame_count(), nullptr, &buf) == OVT_E_INVALID_ARG);
    CHECK(buf.data == nullptr);
  }
}

TEST_CASE("ovt_verify_frame: two plugins that agree give passing frames and a passing report",
          "[analysis][api][verify][fast]") {
  Opened o;
  o.open_verify();
  REQUIRE(o.frame_count() >= 4);
  for (int t = 0; t < 4; ++t) {
    const Bytes one = verify_frame(o, t);
    const ovt::fb::VerifyReport* r = as_report(one);
    REQUIRE(r->frames() != nullptr);
    REQUIRE(r->frames()->size() == 1);
    const ovt::fb::VerifyFrame* f = r->frames()->Get(0);
    CHECK(f->frame()->decode_index() == t);
    CHECK(f->ok());
    CHECK(f->plane_mismatch_mask() == 0);
    CHECK((f->diagnostics() == nullptr || f->diagnostics()->empty()));
    CHECK((f->mismatch_map_blob() == nullptr || f->mismatch_map_blob()->empty()));
    CHECK(r->frames_ok() == 1);
    CHECK(r->frames_failed() == 0);
  }
  // A frame verified is a grid-cache hit for the caller's own ovt_analysis_frame (§12.2.8 --verify-with).
  ovt_Buffer fa{nullptr, 0};
  REQUIRE(ovt_analysis_frame(o.primary, 2, 0U, nullptr, &fa) == OVT_OK);
  CHECK(!take(fa).empty());
  // The run's report: mode "against", both ids, every frame ok, the "against" check passed, "hash" skipped (H.264
  // has no decoded_picture_hash SEI) and "levels" skipped (WI-4.543); nullable out on ovt_verify_frame.
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_verify_frame(o.verify, 4, nullptr, nullptr) == OVT_OK);
  REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
  const Bytes report = take(buf);
  const ovt::fb::VerifyReport* r = as_report(report);
  CHECK(r->mode()->string_view() == "against");
  CHECK(r->plugin()->string_view() == "mockplanes");
  CHECK(r->oracle()->string_view() == "mockplanes2");
  CHECK(r->tolerance() == 0);
  CHECK(r->frames()->size() == 5);
  CHECK(r->frames_ok() == 5);
  CHECK(r->frames_failed() == 0);
  CHECK(check_status(*r, "against") == "pass");
  CHECK(check_status(*r, "hash") == "skipped");
  CHECK(check_status(*r, "levels") == "skipped");
  // Determinism (§0.7.5): the report finishes to the same bytes twice.
  REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
  CHECK(take(buf) == report);
  // No frame mismatched, so no map was ever delivered: a plain OVT_E_INVALID_ARG without a last error.
  ovt_PlaneView view{};
  CHECK(ovt_verify_map(o.verify, "verify/0", &view) == OVT_E_INVALID_ARG);
  CHECK(last_error() == "null");
  CHECK(ovt_verify_map(o.verify, "not-a-map", &view) == OVT_E_INVALID_ARG);
}

TEST_CASE("WI-4.106 AT3 through the handle: one flipped sample is a VER-0001 naming the coordinate, with its map",
          "[analysis][api][verify][fast]") {
  Opened o;
  o.open_verify();
  REQUIRE(o.frame_count() >= 7);
  const Flip flip("mockplanes2:2:0:1:1");  // the oracle's luma sample (1,1) of decode index 2
  const Bytes ok_frame = verify_frame(o, 1);
  CHECK(as_report(ok_frame)->frames()->Get(0)->ok());
  const Bytes bad_frame = verify_frame(o, 2);
  const ovt::fb::VerifyFrame* f = as_report(bad_frame)->frames()->Get(0);
  CHECK_FALSE(f->ok());
  CHECK(f->plane_mismatch_mask() == 1);
  CHECK(f->max_abs_diff() == 16);
  CHECK(f->first_mismatch_x() == 1);
  CHECK(f->first_mismatch_y() == 1);
  REQUIRE(f->diagnostics() != nullptr);
  REQUIRE(f->diagnostics()->size() == 1);
  CHECK(f->diagnostics()->Get(0)->code()->string_view() == "VER-0001");
  CHECK(f->diagnostics()->Get(0)->message()->string_view().starts_with("reconstruction mismatch at (1,1) plane 0:"));
  REQUIRE(f->mismatch_map_blob() != nullptr);
  CHECK(f->mismatch_map_blob()->string_view() == "verify/2");
  REQUIRE(f->mismatch_cells_w() >= 1);
  REQUIRE(f->mismatch_cells_h() >= 1);

  ovt_PlaneView view{};
  REQUIRE(ovt_verify_map(o.verify, "verify/2", &view) == OVT_OK);
  CHECK(view.struct_size == sizeof(ovt_PlaneView));
  CHECK(view.width == f->mismatch_cells_w());
  CHECK(view.height == f->mismatch_cells_h());
  CHECK(view.stride_bytes == f->mismatch_cells_w());
  CHECK((view.bit_depth == 8 && view.sample_bytes == 1 && view.is_signed == 0 && view.plane == 0));
  CHECK(view.stage == 0xFE);
  REQUIRE(view.data != nullptr);
  // Luma (1,1) lies in the 4x4 cell (0,0); bit 0 is plane 0; every other cell is clear.
  for (uint32_t y = 0; y < view.height; ++y) {
    for (uint32_t x = 0; x < view.width; ++x) {
      const uint8_t cell = view.data[y * view.stride_bytes + x];  // NOLINT(*-pro-bounds-pointer-arithmetic)
      CHECK(cell == ((x == 0 && y == 0) ? 1 : 0));
    }
  }
  // The run so far: one ok, one failed, "against" failed.
  ovt_Buffer buf{nullptr, 0};
  REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
  const Bytes report = take(buf);
  const ovt::fb::VerifyReport* r = as_report(report);
  CHECK(r->frames_ok() == 1);
  CHECK(r->frames_failed() == 1);
  CHECK(check_status(*r, "against") == "fail");
  CHECK(codes_of(*r->frames()->Get(1)) == std::vector<std::string>{"VER-0001"});

  SECTION("the maps of the last 4 verified frames stay resident; an older one is ANA-LRU-0001") {
    const Flip every("mockplanes2:*:1:0:0");  // every later frame differs in chroma (0,0)
    for (int t = 3; t <= 6; ++t) {
      const Bytes one = verify_frame(o, t);
      const ovt::fb::VerifyFrame* vf = as_report(one)->frames()->Get(0);
      CHECK_FALSE(vf->ok());
      CHECK(vf->plane_mismatch_mask() == 2);
      CHECK(vf->mismatch_map_blob()->string_view() == "verify/" + std::to_string(t));
    }
    for (int t = 3; t <= 6; ++t) {
      CHECK(ovt_verify_map(o.verify, ("verify/" + std::to_string(t)).c_str(), &view) == OVT_OK);
      CHECK(view.data[0] == 2);  // NOLINT(*-pro-bounds-pointer-arithmetic): bit 1 = plane 1 in cell (0,0)
    }
    CHECK(ovt_verify_map(o.verify, "verify/2", &view) == OVT_E_INVALID_ARG);
    CHECK(view.data == nullptr);
    CHECK(last_error().find("\"ANA-LRU-0001\"") != std::string::npos);
    CHECK(last_error().find("'verify/2' is no longer resident (evicted from the 4-frame plane LRU)") !=
          std::string::npos);
    // A frame this handle verified without a mismatch never had a map: no last error.
    CHECK(ovt_verify_map(o.verify, "verify/1", &view) == OVT_E_INVALID_ARG);
    CHECK(last_error() == "null");
  }
}

TEST_CASE("ovt_VerifyOptions: checks select the comparisons, tolerance hides small differences",
          "[analysis][api][verify][fast]") {
  Opened o;
  const Flip flip("mockplanes2:1:0:1:1");
  SECTION("grids and trees only: the flipped plane is not compared") {
    ovt_VerifyOptions options{sizeof(ovt_VerifyOptions), 0U, 0U, OVT_VERIFY_GRIDS | OVT_VERIFY_TREES};
    o.open_verify(&options);
    const Bytes one = verify_frame(o, 1);  // owns the bytes `f` points into
    const ovt::fb::VerifyFrame* f = as_report(one)->frames()->Get(0);
    CHECK(f->ok());
    CHECK(f->plane_mismatch_mask() == 0);
    CHECK((f->mismatch_map_blob() == nullptr || f->mismatch_map_blob()->empty()));
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
    CHECK(check_status(*as_report(take(buf)), "against") == "pass");
  }
  SECTION("the hash SEI check alone compares nothing on an H.264 stream: every check skipped, the frame ok") {
    ovt_VerifyOptions options{sizeof(ovt_VerifyOptions), 0U, 0U, OVT_VERIFY_HASH_SEI};
    o.open_verify(&options);
    const Bytes one = verify_frame(o, 1);
    const ovt::fb::VerifyFrame* f = as_report(one)->frames()->Get(0);
    CHECK(f->ok());
    CHECK(f->frame()->decode_index() == 1);
    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
    const Bytes report = take(buf);
    CHECK(check_status(*as_report(report), "against") == "skipped");
    CHECK(check_status(*as_report(report), "hash") == "skipped");
    CHECK(as_report(report)->frames_ok() == 1);
  }
  SECTION("a tolerance of 16 accepts the xor-0x10 flip; max_positions caps the VER-0001 list") {
    ovt_VerifyOptions options{sizeof(ovt_VerifyOptions), 16U, 1U, 0U};
    o.open_verify(&options);
    const Bytes one = verify_frame(o, 1);
    CHECK(as_report(one)->frames()->Get(0)->ok());
    CHECK(as_report(one)->tolerance() == 16);
  }
}

TEST_CASE("ovt_verify_frame: a cancelled job is OVT_E_CANCELLED and leaves the run unchanged",
          "[analysis][api][verify][fast]") {
  Opened o;
  o.open_verify();
  ovt_Job* job = nullptr;
  REQUIRE(ovt_job_create(&job) == OVT_OK);
  ovt_job_cancel(job);
  ovt_Buffer buf{nullptr, 0};
  CHECK(ovt_verify_frame(o.verify, 0, job, &buf) == OVT_E_CANCELLED);
  CHECK(buf.data == nullptr);
  ovt_job_free(job);
  REQUIRE(ovt_verify_report(o.verify, &buf) == OVT_OK);
  const Bytes report = take(buf);  // owns the bytes `r` points into
  const ovt::fb::VerifyReport* r = as_report(report);
  CHECK((r->frames() == nullptr || r->frames()->empty()));
  CHECK(r->frames_ok() == 0);
}
