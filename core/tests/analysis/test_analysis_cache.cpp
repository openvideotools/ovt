// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.152 acceptance tests: the FrameCache adapter of chapter 7 §7.5.5 over a temporary disk cache, and the
// Session served from it. AT1: a frame analysed once is answered again without a `push` and byte-identical. AT2: a
// plugin version change decodes again. AT3: 70 frames analysed keep at most 64 FrameAnalysis buffers resident.

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "analysis/analysis_cache.hpp"
#include "analysis/analysis_frame.hpp"
#include "analysis/session.hpp"
#include "cache/test_helpers.hpp"
#include "ovt/abi/analysis_decoder_v1.h"
#include "ovt/cxx/analysis/decoder_plugin_registry.hpp"
#include "ovt/cxx/analysis/frame_cache.hpp"
#include "ovt/cxx/cache/cache.hpp"
#include "ovt/cxx/io/random_access_file.hpp"
#include "ovt/cxx/model/canonical.hpp"
#include "ovt/cxx/model/picture_store.hpp"
#include "ovt/cxx/model/plane.hpp"
#include "ovt/cxx/model/units.hpp"
#include "ovt_model_generated.h"

using ovt::analysis::CacheKey;
using ovt::analysis::FrameCache;
using ovt::analysis::LoadedPlugin;
using ovt::analysis::PluginRegistry;
using ovt::analysis::Session;
using ovt::analysis::SessionFrameCache;
using ovt::cache::test::TempRoot;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kRecon = 1U << static_cast<unsigned>(ovt::fb::PlaneStage::Reconstruction);
constexpr uint32_t kPred = 1U << static_cast<unsigned>(ovt::fb::PlaneStage::Prediction);

// ---- FrameCache over fixtures ----------------------------------------------------------------------------------

CacheKey key_of(uint32_t decode_index, const char* version = "1.0.0") {
  CacheKey k;
  k.source_hash = ovt::cache::test::hash_of(7);
  k.plugin_id = "ovt-plugin-mock";
  k.plugin_version = version;
  k.decode_index = decode_index;
  k.codec = ovt::fb::Codec::H265;
  return k;
}

std::vector<uint8_t> frame_of(uint32_t decode_index, bool with_plane = false, const char* version = "1.0.0") {
  ovt::cache::test::FrameSpec spec;
  spec.decode_index = static_cast<int32_t>(decode_index);
  spec.plugin_version = version;
  spec.with_recon_y_ref = with_plane;
  return ovt::cache::test::make_frame(spec);
}

// A 64 x 32 8-bit Y plane (the geometry of FrameSpec::with_recon_y_ref) with stride padding.
struct TestPlane {
  explicit TestPlane(uint32_t decode_index) : bytes(static_cast<size_t>(64) * 32 + static_cast<size_t>(32) * 16) {
    for (uint32_t y = 0; y < 32; ++y) {
      for (uint32_t x = 0; x < 64; ++x) {
        bytes[static_cast<size_t>(y) * 80 + x] = static_cast<uint8_t>(x + 3 * y + decode_index);
      }
    }
    view.data = bytes.data();
    view.width = 64;
    view.height = 32;
    view.stride_bytes = 80;
    view.stage = static_cast<uint8_t>(ovt::fb::PlaneStage::Reconstruction);
    view.plane = 0;
  }
  std::vector<uint8_t> bytes;
  ovt::model::PlaneView view;
};

std::vector<uint8_t> rows_of(const ovt::model::PlaneView& v) {
  std::vector<uint8_t> out;
  for (uint32_t y = 0; y < v.height; ++y) {
    const uint8_t* row = v.data + static_cast<size_t>(y) * v.stride_bytes;  // NOLINT(*-pointer-arithmetic)
    out.insert(out.end(), row, row + static_cast<size_t>(v.width) * v.sample_bytes);
  }
  return out;
}

}  // namespace

TEST_CASE("FrameCache: nullptr disables caching", "[analysis][cache][fast]") {
  FrameCache cache(nullptr);
  CHECK_FALSE(cache.enabled());
  const auto fa = frame_of(3);
  cache.store(key_of(3), fa, kRecon);
  CHECK_FALSE(cache.lookup(key_of(3)).has_value());
  CHECK_FALSE(cache.lookup_plane(key_of(3), 0, 0).has_value());
  CHECK(cache.stats().resident_grids == 0);
  CHECK_THROWS_AS(FrameCache(nullptr, FrameCache::Limits{0, 4}), std::invalid_argument);
}

TEST_CASE("FrameCache: store and lookup round trip in memory and from disk, planes included",
          "[analysis][cache][fast]") {
  const TempRoot root("analysis_cache_roundtrip");
  const auto disk = ovt::cache::Cache::open(root.path());
  const auto fa = frame_of(5, true);
  const TestPlane plane(5);
  {
    FrameCache cache(disk.get());
    REQUIRE(cache.enabled());
    cache.store(key_of(5), fa, kRecon, std::array{plane.view});
    const auto hit = cache.lookup(key_of(5));
    REQUIRE(hit.has_value());
    CHECK(hit->frame_analysis == fa);
    CHECK(hit->stage_mask == kRecon);
    CHECK(cache.stats().memory_hits == 1);
    CHECK(cache.stats().store_failures == 0);
    const auto view = cache.lookup_plane(key_of(5), 0, 0);
    REQUIRE(view.has_value());
    CHECK(view->width == 64);
    CHECK(view->stride_bytes == 64);  // §6.7.1: planes are stored tight
    CHECK(rows_of(*view) == rows_of(plane.view));
    CHECK(cache.stats().resident_plane_frames == 1);
  }
  // A new FrameCache (a new process): the record and its plane come back from disk, byte-identical.
  FrameCache fresh(disk.get());
  const auto hit = fresh.lookup(key_of(5));
  REQUIRE(hit.has_value());
  CHECK(hit->frame_analysis == fa);
  CHECK(hit->stage_mask == kRecon);  // reconstructed: every PlaneRef of the stage has its file
  CHECK(fresh.stats().disk_hits == 1);
  CHECK(fresh.stats().resident_grids == 1);
  const auto view = fresh.lookup_plane(key_of(5), 0, 0);
  REQUIRE(view.has_value());
  CHECK(rows_of(*view) == rows_of(plane.view));
  CHECK_FALSE(fresh.lookup_plane(key_of(5), 0, 1).has_value());  // no U plane was stored
  CHECK_FALSE(fresh.lookup(key_of(6)).has_value());
  // AT2 at the adapter level: another plugin version is a miss (chapter 6 §6.7.3 I5).
  CHECK_FALSE(fresh.lookup(key_of(5, "2.0.0")).has_value());
  CHECK(fresh.stats().misses == 2);
}

TEST_CASE("FrameCache: intermediate frames store no planes; a foreign buffer is refused", "[analysis][cache][fast]") {
  const TempRoot root("analysis_cache_intermediate");
  const auto disk = ovt::cache::Cache::open(root.path());
  FrameCache cache(disk.get());
  const TestPlane plane(2);
  cache.store(key_of(2), frame_of(2, true), 0, std::array{plane.view});  // A4: stage_mask 0
  const auto entry = disk->entry(key_of(2).source_hash);
  CHECK(entry->get_frame(2).has_value());
  CHECK_FALSE(entry->has_plane(2, ovt::fb::PlaneStage::Reconstruction, 0));
  REQUIRE(cache.lookup(key_of(2)).has_value());
  CHECK(cache.lookup(key_of(2))->stage_mask == 0);
  FrameCache fresh(disk.get());
  REQUIRE(fresh.lookup(key_of(2)).has_value());
  CHECK(fresh.lookup(key_of(2))->stage_mask == 0);
  // A plane of a stage outside the mask is not written either.
  TestPlane pred(3);
  pred.view.stage = static_cast<uint8_t>(ovt::fb::PlaneStage::Prediction);
  cache.store(key_of(3), frame_of(3, true), kRecon, std::array{pred.view});
  CHECK_FALSE(entry->has_plane(3, ovt::fb::PlaneStage::Prediction, 0));
  // The buffer must be the key's FrameAnalysis.
  cache.store(key_of(9), frame_of(8), kRecon);
  CHECK(cache.stats().store_failures == 1);
  CHECK_FALSE(cache.lookup(key_of(9)).has_value());
  CHECK_FALSE(entry->get_frame(9).has_value());
}

TEST_CASE("FrameCache: a PlaneRef stage outside the enum counts for no stage and never shifts",
          "[analysis][cache][fast]") {
  using ovt::fb::PlaneStage;
  CHECK(ovt::model::stage_bit(PlaneStage::Reconstruction) == 1U);
  CHECK(ovt::model::stage_bit(PlaneStage::Coefficients) == 64U);
  CHECK(ovt::model::stage_bit(static_cast<PlaneStage>(7)) == 0U);
  CHECK(ovt::model::stage_bit(static_cast<PlaneStage>(40)) == 0U);   // would shift by >= 32
  CHECK(ovt::model::stage_bit(static_cast<PlaneStage>(200)) == 0U);  // a corrupt or future record

  const TempRoot root("analysis_cache_badstage");
  const auto disk = ovt::cache::Cache::open(root.path());
  FrameCache cache(disk.get());
  // A FrameAnalysis whose PlaneRef names stage 200: the FlatBuffers verifier accepts it, the enum does not.
  ovt::cache::test::FrameSpec spec;
  spec.decode_index = 7;
  spec.with_recon_y_ref = true;
  spec.recon_stage = static_cast<PlaneStage>(200);
  const auto fa = ovt::cache::test::make_frame(spec);
  TestPlane plane(7);
  plane.view.stage = 200;
  cache.store(key_of(7), fa, kRecon | (1U << 31U), std::array{plane.view});
  const auto entry = disk->entry(key_of(7).source_hash);
  CHECK(entry->get_frame(7).has_value());
  CHECK(cache.stats().store_failures == 0);
  CHECK_FALSE(cache.lookup_plane(key_of(7), 200, 0).has_value());
  CHECK_FALSE(cache.lookup_plane(key_of(7), 40, 0).has_value());
  // Read back from disk, the record's stage mask ignores the unknown stage instead of shifting by 200.
  FrameCache fresh(disk.get());
  const auto hit = fresh.lookup(key_of(7));
  REQUIRE(hit.has_value());
  CHECK(hit->stage_mask == 0);
  CHECK(hit->frame_analysis == fa);
}

TEST_CASE("AT3: 70 frames analysed keep at most 64 grids and 4 plane frames resident", "[analysis][cache][fast]") {
  const TempRoot root("analysis_cache_at3");
  const auto disk = ovt::cache::Cache::open(root.path());
  FrameCache cache(disk.get());
  for (uint32_t d = 0; d < 70; ++d) {
    const TestPlane plane(d);
    cache.store(key_of(d), frame_of(d, true), kRecon, std::array{plane.view});
  }
  CHECK(cache.stats().resident_grids == 64);
  // The six least recently used left memory but not the disk; reading one back makes it resident again.
  const auto hit = cache.lookup(key_of(0));
  REQUIRE(hit.has_value());
  CHECK(hit->frame_analysis == frame_of(0, true));
  CHECK(cache.stats().disk_hits == 1);
  CHECK(cache.stats().resident_grids == 64);
  CHECK(cache.lookup(key_of(69))->frame_analysis == frame_of(69, true));
  CHECK(cache.stats().memory_hits == 1);
  for (uint32_t d = 0; d < 6; ++d) {
    REQUIRE(cache.lookup_plane(key_of(d), 0, 0).has_value());
  }
  CHECK(cache.stats().resident_plane_frames == 4);
  const auto view = cache.lookup_plane(key_of(0), 0, 0);  // evicted from memory, read again
  REQUIRE(view.has_value());
  CHECK(rows_of(*view) == rows_of(TestPlane(0).view));
  // Android budgets through Limits.
  FrameCache small(disk.get(), FrameCache::Limits{16, 2});
  for (uint32_t d = 0; d < 20; ++d) {
    REQUIRE(small.lookup(key_of(d)).has_value());
  }
  CHECK(small.stats().resident_grids == 16);
}

// ---- Session over the FrameCache --------------------------------------------------------------------------------

namespace {

// A function table that forwards to the plane-emitting mock plugin and counts its push() calls.
struct PushSpy {
  const ovt_AnalysisDecoderApi* real = nullptr;
  int pushes = 0;
};
PushSpy g_spy;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): C function table needs global state

ovt_status spy_push(ovt_AnalysisDecoder* dec, const uint8_t* unit, size_t len, int32_t hint, int64_t pts) noexcept {
  ++g_spy.pushes;
  return g_spy.real->push(dec, unit, len, hint, pts);
}

LoadedPlugin plane_plugin() {
  static PluginRegistry::Options o = [] {
    PluginRegistry::Options opts;
    opts.ovt_plugin_path = std::string(OVT_MOCK_PLUGIN_ROOT) + "/planes";
    opts.defaults = std::vector<std::string>{};
    return opts;
  }();
  static PluginRegistry registry(o);
  const LoadedPlugin* real = registry.find("mockplanes");
  REQUIRE(real != nullptr);
  static ovt_AnalysisDecoderApi api{};
  api = *real->api;
  api.push = spy_push;
  g_spy = PushSpy{real->api, 0};
  LoadedPlugin p = *real;
  p.api = &api;
  return p;
}

// #1823: the mock that emits one Slice partition per VCL unit, unit and bytes unset, in the same spy harness.
LoadedPlugin partitions_plugin() {
  static PluginRegistry::Options o = [] {
    PluginRegistry::Options opts;
    opts.ovt_plugin_path = std::string(OVT_MOCK_PLUGIN_ROOT) + "/partitions";
    opts.defaults = std::vector<std::string>{};
    return opts;
  }();
  static PluginRegistry registry(o);
  const LoadedPlugin* real = registry.find("mockparts");
  REQUIRE(real != nullptr);
  static ovt_AnalysisDecoderApi api{};
  api = *real->api;
  api.push = spy_push;
  g_spy = PushSpy{real->api, 0};
  LoadedPlugin p = *real;
  p.api = &api;
  return p;
}

// An H.264 "scripted" stream (as the WI-2.151 session tests build it): SPS and PPS, then `count` frames of one
// three-byte unit each, RAPs every `gop`, under the source hash 0x5A x 32.
struct Script {
  fs::path path;
  std::vector<uint8_t> index;
  std::unique_ptr<ovt::io::RandomAccessFile> file;
  ~Script() {
    file.reset();
    std::error_code ec;
    fs::remove(path, ec);
  }
};

std::unique_ptr<Script> h264_script(int count, int gop) {
  auto s = std::make_unique<Script>();
  s->path = fs::path(OVT_TEST_BINARY_DIR) / ("ovt_cache_script_" + std::to_string(::getpid()) + ".bin");
  std::vector<uint8_t> bytes;
  ovt::fb::StreamIndexT idx;
  idx.codec = ovt::fb::Codec::H264;
  idx.schema_version = 1;
  idx.source_hash.assign(32, 0x5A);
  auto add_unit = [&](uint8_t type, const std::vector<uint8_t>& payload, int frame) {
    auto u = std::make_unique<ovt::fb::UnitT>();
    u->index = static_cast<uint32_t>(idx.units.size());
    u->file_span = std::make_unique<ovt::fb::ByteSpan>(bytes.size(), payload.size());
    u->type = type;
    u->frame = std::make_unique<ovt::fb::FrameId>(frame, -1);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    idx.units.push_back(std::move(u));
    return idx.units.back()->index;
  };
  for (const auto& [type, payload] :
       std::vector<std::pair<uint8_t, std::vector<uint8_t>>>{{7, {0x67, 0x42}}, {8, {0x68, 0xCE}}}) {
    add_unit(type, payload, -1);
    auto ps = std::make_unique<ovt::fb::UnitT>();
    ps->index = idx.units.back()->index;
    ps->file_span = std::make_unique<ovt::fb::ByteSpan>(*idx.units.back()->file_span);
    ps->type = type;
    ps->frame = std::make_unique<ovt::fb::FrameId>(-1, -1);
    idx.parameter_sets.push_back(std::move(ps));
  }
  for (int d = 0; d < count; ++d) {
    const bool rap = d % gop == 0;
    const uint32_t u = add_unit(rap ? 5 : 1, {0x01, static_cast<uint8_t>(d), 0xAB}, d);
    auto f = std::make_unique<ovt::fb::FrameInfoT>();
    f->id = std::make_unique<ovt::fb::FrameId>(d, d);
    f->type = rap ? ovt::fb::FrameType::I : ovt::fb::FrameType::P;
    f->is_rap = rap;
    f->shown = true;
    f->show_existing_of = -1;
    f->pts = static_cast<int64_t>(d) * 1000;
    f->size_bytes = 3;
    f->units = {u};
    f->dpb_after = {0, 0, 0, 0, 0, 0, 0, d};
    f->timebase_num = 1;  // V-002, for ovt::test::analysis_frame
    f->timebase_den = 1000;
    idx.frames.push_back(std::move(f));
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, &idx));
  s->index.assign(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  {
    std::ofstream out(s->path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
              static_cast<std::streamsize>(bytes.size()));
  }
  s->file = ovt::io::RandomAccessFile::open(s->path.string());
  return s;
}

CacheKey session_key(const char* version) {
  CacheKey k;
  k.source_hash.fill(0x5A);
  k.plugin_id = "mockplanes";
  k.plugin_version = version;
  k.codec = ovt::fb::Codec::H264;
  return k;
}

const ovt::fb::FrameAnalysis* as_fa(const std::vector<uint8_t>& buf) {
  flatbuffers::Verifier v(buf.data(), buf.size());
  REQUIRE(ovt::fb::VerifyFrameAnalysisBuffer(v));
  return ovt::fb::GetFrameAnalysis(buf.data());
}

// #1794: `served` (a cache hit) answers as the fresh decode `fresh` did, byte for byte (§0.7 rule 5; both are in
// canonical form, #1796). The structural diff names the first differing field when they do not.
void check_same_answer(const std::vector<uint8_t>& served, const std::vector<uint8_t>& fresh) {
  CHECK(ovt::model::structural_diff(served, fresh, ovt::model::SchemaId::Model, "ovt.fb.FrameAnalysis").empty());
  CHECK(served == fresh);
}

// True when the record lists no PlaneRef (the canonical form leaves an empty vector out, so the field is absent).
bool no_planes(const std::vector<uint8_t>& fa) {
  return as_fa(fa)->planes() == nullptr || as_fa(fa)->planes()->empty();
}

// The rows of every plane the FrameAnalysis names, from the Session's store.
std::map<std::string, std::vector<uint8_t>> planes_of(const Session& s, const std::vector<uint8_t>& fa) {
  std::map<std::string, std::vector<uint8_t>> out;
  for (const auto* p : *as_fa(fa)->planes()) {
    const auto blob = s.plane(p->blob_id()->string_view());
    REQUIRE(blob != nullptr);
    out[p->blob_id()->str()] = rows_of(blob->view());
  }
  return out;
}

struct Served {
  ovt::model::PictureStore store{ovt::model::PictureStore::Limits{}};
  std::unique_ptr<Session> session;
  std::vector<uint8_t> out;
  Served(const Script& s, const LoadedPlugin& plugin, ovt::analysis::SessionCache* cache) {
    ovt::analysis::SessionOptions options;
    options.cache = cache;
    options.store = &store;
    session = std::make_unique<Session>(*s.file, s.index, plugin, std::move(options));
  }
};

}  // namespace

TEST_CASE("AT1/AT2: a frame analysed once is answered from the cache without push; a plugin version change decodes",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_session");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  FrameCache cache(disk.get());
  SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/true);

  // First analysis: decoded from the RAP (SPS, PPS, frames 0..5 pushed), planes in the store, everything cached.
  Served a(*script, plugin, &seam);
  a.out = ovt::test::analysis_frame(*a.session, 5, kRecon);
  CHECK(g_spy.pushes == 2 + 6);
  REQUIRE(as_fa(a.out)->planes() != nullptr);
  REQUIRE(as_fa(a.out)->planes()->size() == 3);
  const auto planes_a = planes_of(*a.session, a.out);
  const auto entry = disk->entry(session_key("1.0.0").source_hash);
  for (uint32_t d = 0; d <= 5; ++d) {
    CHECK(entry->get_frame(d).has_value());  // A4: intermediate frames too
  }
  CHECK(entry->has_plane(5, ovt::fb::PlaneStage::Reconstruction, 2));
  CHECK_FALSE(entry->has_plane(4, ovt::fb::PlaneStage::Reconstruction, 0));

  // AT1, same process: a new Session over the same FrameCache gets the memory record, byte-identical, no push, and
  // its planes are restored into its own store.
  g_spy.pushes = 0;
  Served b(*script, plugin, &seam);
  b.out = ovt::test::analysis_frame(*b.session, 5, kRecon);
  CHECK(g_spy.pushes == 0);
  CHECK_FALSE(b.session->has_decoder());
  CHECK(b.out == a.out);
  CHECK(planes_of(*b.session, b.out) == planes_a);

  // AT1, "next process": a new FrameCache reads the record and the planes from disk.
  FrameCache cache2(disk.get());
  SessionFrameCache seam2(cache2, session_key("1.0.0"), true);
  Served c(*script, plugin, &seam2);
  c.out = ovt::test::analysis_frame(*c.session, 5, kRecon);
  CHECK(g_spy.pushes == 0);
  CHECK(c.out == a.out);
  CHECK(planes_of(*c.session, c.out) == planes_a);
  CHECK(cache2.stats().disk_hits == 1);

  // A stage that was not cached (Prediction) misses and decodes; an intermediate frame (stage mask 0) requested
  // without planes is a hit.
  c.out = ovt::test::analysis_frame(*c.session, 5, kRecon | kPred);
  CHECK(g_spy.pushes == 2 + 6);
  g_spy.pushes = 0;
  c.out = ovt::test::analysis_frame(*c.session, 3, 0);
  CHECK(g_spy.pushes == 0);
  CHECK(as_fa(c.out)->frame()->id()->decode_index() == 3);

  // AT2: the plugin reports another version: its records are not reused.
  g_spy.pushes = 0;
  SessionFrameCache seam3(cache2, session_key("2.0.0"), true);
  Served d(*script, plugin, &seam3);
  d.out = ovt::test::analysis_frame(*d.session, 5, kRecon);
  CHECK(g_spy.pushes == 2 + 6);
}

TEST_CASE("Session: cache planes off keeps planes out of the disk cache; a hit without them decodes again",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_noplanes");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  FrameCache cache(disk.get());
  SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/false);
  Served a(*script, plugin, &seam);
  a.out = ovt::test::analysis_frame(*a.session, 5, kRecon);
  const auto entry = disk->entry(session_key("1.0.0").source_hash);
  CHECK(entry->get_frame(5).has_value());
  CHECK_FALSE(entry->has_plane(5, ovt::fb::PlaneStage::Reconstruction, 0));
  // The memory record agrees with the disk: it was stored with stage mask 0 and claims no planes.
  CacheKey k5 = session_key("1.0.0");
  k5.decode_index = 5;
  REQUIRE(cache.lookup(k5).has_value());
  CHECK(cache.lookup(k5)->stage_mask == 0);
  // Same process, the planes are still resident in the first store but not in a new Session's: the record covers no
  // plane stage, so the Session decodes.
  g_spy.pushes = 0;
  Served b(*script, plugin, &seam);
  b.out = ovt::test::analysis_frame(*b.session, 5, kRecon);
  CHECK(g_spy.pushes == 2 + 6);
  CHECK(b.out == a.out);
  // A request without planes is served from the cache, as a fresh decode without planes would answer it (#1794):
  // the record's PlaneRefs are not handed on.
  g_spy.pushes = 0;
  Served c(*script, plugin, &seam);
  c.out = ovt::test::analysis_frame(*c.session, 5, 0);
  CHECK(g_spy.pushes == 0);
  CHECK(no_planes(c.out));
  Served fresh(*script, plugin, nullptr);
  fresh.out = ovt::test::analysis_frame(*fresh.session, 5, 0);
  check_same_answer(c.out, fresh.out);
}

TEST_CASE("#1794: a cache hit serves only the plane stages the call asked for", "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_1794");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  FrameCache cache(disk.get());
  SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/true);
  // A run that asked for the reconstruction stores frame 5 with its three PlaneRefs and plane files.
  Served a(*script, plugin, &seam);
  a.out = ovt::test::analysis_frame(*a.session, 5, kRecon);
  REQUIRE(as_fa(a.out)->planes()->size() == 3);
  // What a fresh decode of the same frame without a plane stage answers.
  Served fresh(*script, plugin, nullptr);
  fresh.out = ovt::test::analysis_frame(*fresh.session, 5, 0);
  REQUIRE(no_planes(fresh.out));
  // Memory path: the same frame without a plane stage is a hit (no push) that answers as the fresh decode did, in
  // particular with no PlaneRef, and nothing is put into this Session's store.
  g_spy.pushes = 0;
  Served b(*script, plugin, &seam);
  b.out = ovt::test::analysis_frame(*b.session, 5, 0);
  CHECK(g_spy.pushes == 0);
  CHECK(no_planes(b.out));
  CHECK(b.session->plane(as_fa(a.out)->planes()->Get(0)->blob_id()->string_view()) == nullptr);
  check_same_answer(b.out, fresh.out);
  // Disk path ("next process"): the hit read from disk drops them too; a request for the stage still gets all three,
  // byte for byte as stored.
  FrameCache cache2(disk.get());
  SessionFrameCache seam2(cache2, session_key("1.0.0"), true);
  Served c(*script, plugin, &seam2);
  c.out = ovt::test::analysis_frame(*c.session, 5, 0);
  CHECK(g_spy.pushes == 0);
  CHECK(cache2.stats().disk_hits == 1);
  CHECK(no_planes(c.out));
  check_same_answer(c.out, fresh.out);
  c.out = ovt::test::analysis_frame(*c.session, 5, kRecon);
  CHECK(g_spy.pushes == 0);
  CHECK(c.out == a.out);
}

TEST_CASE("#1794: a hit for part of the stored stages keeps those PlaneRefs and drops the rest",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_1794_partial");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  FrameCache cache(disk.get());
  SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/true);
  // Stored with reconstruction and prediction: six PlaneRefs.
  Served a(*script, plugin, &seam);
  a.out = ovt::test::analysis_frame(*a.session, 5, kRecon | kPred);
  REQUIRE(as_fa(a.out)->planes()->size() == 6);
  // What a fresh decode with the reconstruction alone answers.
  Served fresh(*script, plugin, nullptr);
  fresh.out = ovt::test::analysis_frame(*fresh.session, 5, kRecon);
  REQUIRE(as_fa(fresh.out)->planes()->size() == 3);
  // The hit for the reconstruction alone: its three PlaneRefs kept, in order, with their blobs restored; the
  // prediction's dropped and not restored.
  g_spy.pushes = 0;
  Served b(*script, plugin, &seam);
  b.out = ovt::test::analysis_frame(*b.session, 5, kRecon);
  CHECK(g_spy.pushes == 0);
  REQUIRE(as_fa(b.out)->planes()->size() == 3);
  for (const auto* p : *as_fa(b.out)->planes()) {
    CHECK(p->stage() == ovt::fb::PlaneStage::Reconstruction);
    CHECK(b.session->plane(p->blob_id()->string_view()) != nullptr);
  }
  for (const auto* p : *as_fa(a.out)->planes()) {
    if (p->stage() == ovt::fb::PlaneStage::Prediction) {
      CHECK(b.session->plane(p->blob_id()->string_view()) == nullptr);
    }
  }
  CHECK(planes_of(*b.session, b.out) == planes_of(*fresh.session, fresh.out));
  check_same_answer(b.out, fresh.out);
}

TEST_CASE("#1298: an intermediate frame is cached as A6 delivers it and never replaces a target's record",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_1298");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  FrameCache cache(disk.get());
  SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/true);
  CacheKey k3 = session_key("1.0.0");
  k3.decode_index = 3;
  CacheKey k6 = session_key("1.0.0");
  k6.decode_index = 6;

  // Frame 3 as a target, with its planes.
  Served a(*script, plugin, &seam);
  a.out = ovt::test::analysis_frame(*a.session, 3, kRecon);
  REQUIRE(cache.lookup(k3).has_value());
  CHECK(cache.lookup(k3)->stage_mask == kRecon);

  // Frame 8 on a new Session decodes 0..7 again: frame 3's record (and its stage mask) stays, frame 6 is cached.
  Served b(*script, plugin, &seam);
  b.out = ovt::test::analysis_frame(*b.session, 8, kRecon);
  REQUIRE(cache.lookup(k3).has_value());
  CHECK(cache.lookup(k3)->stage_mask == kRecon);
  CHECK(cache.lookup(k3)->frame_analysis == a.out);
  REQUIRE(cache.lookup(k6).has_value());
  CHECK(cache.lookup(k6)->stage_mask == 0);

  // Frame 6's record is byte-identical to frame 6 analysed as a target without a cache.
  Served c(*script, plugin, nullptr);
  c.out = ovt::test::analysis_frame(*c.session, 6, 0);
  CHECK(cache.lookup(k6)->frame_analysis == c.out);
  const auto* fa = as_fa(c.out);
  CHECK(fa->frame()->id()->display_index() == 6);
  REQUIRE(fa->qp_hist() != nullptr);
  CHECK(fa->qp_hist()->size() == 256);
}

// #1539 (rc126): a record analysed against an index whose frame fields have changed since (a raw
// stream re-indexed by a newer builder) is a miss: the frame is analysed again with the index's values and the stored
// record is replaced. An unchanged record still hits.
TEST_CASE("#1539: a cached record whose frame differs from the index is analysed again and replaced",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_retimed");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = plane_plugin();
  const auto script = h264_script(30, 30);
  {
    FrameCache cache(disk.get());
    SessionFrameCache seam(cache, session_key("1.0.0"), /*cache_planes=*/true);
    Served a(*script, plugin, &seam);
    a.out = ovt::test::analysis_frame(*a.session, 5, kRecon);
    CHECK(as_fa(a.out)->frame()->pts() == 5000);
  }
  const auto stored_pts = [&] {
    const auto rec = disk->entry(session_key("1.0.0").source_hash)->get_frame(5);
    REQUIRE(rec.has_value());
    return as_fa(*rec)->frame()->pts();
  };
  REQUIRE(stored_pts() == 5000);

  // The same frames, re-indexed: a real clock (two ticks a frame in 1/50), or one other index-derived field.
  const std::string change = GENERATE("timing", "size_bytes", "dts");
  std::unique_ptr<ovt::fb::StreamIndexT> edited(
      flatbuffers::GetRoot<ovt::fb::StreamIndex>(script->index.data())->UnPack());
  for (const auto& f : edited->frames) {
    f->pts = static_cast<int64_t>(f->id->display_index()) * (change == "timing" ? 2 : 1000);
    if (change == "timing") {
      f->timebase_num = 1;
      f->timebase_den = 50;
    } else if (change == "size_bytes") {
      f->size_bytes += 1;
    } else {
      f->dts = static_cast<int64_t>(f->id->decode_index()) * 7;
    }
  }
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, edited.get()));
  script->index.assign(fbb.GetBufferPointer(), fbb.GetBufferPointer() + fbb.GetSize());
  INFO(change);

  g_spy.pushes = 0;
  {
    FrameCache cache(disk.get());
    SessionFrameCache seam(cache, session_key("1.0.0"), true);
    Served b(*script, plugin, &seam);
    b.out = ovt::test::analysis_frame(*b.session, 5, kRecon);
    CHECK(g_spy.pushes > 0);  // analysed again
    const auto* fi = as_fa(b.out)->frame();
    const auto* want = flatbuffers::GetRoot<ovt::fb::StreamIndex>(script->index.data())->frames()->Get(5);
    CHECK(fi->pts() == want->pts());
    CHECK(fi->timebase_den() == want->timebase_den());
    CHECK(fi->size_bytes() == want->size_bytes());
    CHECK(fi->dts() == want->dts());
  }
  CHECK(stored_pts() == (change == "timing" ? 10 : 5000));  // the disk record was replaced

  // The replaced record now matches the index: a new process hits without decoding.
  g_spy.pushes = 0;
  FrameCache cache2(disk.get());
  SessionFrameCache seam2(cache2, session_key("1.0.0"), true);
  Served c(*script, plugin, &seam2);
  c.out = ovt::test::analysis_frame(*c.session, 5, kRecon);
  CHECK(g_spy.pushes == 0);
  CHECK(cache2.stats().disk_hits == 1);
}

// #1823: records cached before the host filled partition units (every cache-format-3 record of an earlier build)
// are filled on the hit and stored again, so later hits serve the complete record without a rewrite.
TEST_CASE("#1823: a cached record with unfilled partition units is filled on the hit and stored again",
          "[analysis][cache][session][fast]") {
  const TempRoot root("analysis_cache_partitions");
  const auto disk = ovt::cache::Cache::open(root.path());
  const LoadedPlugin plugin = partitions_plugin();
  const auto script = h264_script(30, 30);
  CacheKey key = session_key("1.0.0");
  key.plugin_id = "mockparts";  // a record of another plugin is foreign to the lookup
  std::vector<uint8_t> fresh;
  {
    FrameCache cache(disk.get());
    SessionFrameCache seam(cache, key, /*cache_planes=*/true);
    Served a(*script, plugin, &seam);
    fresh = ovt::test::analysis_frame(*a.session, 5, 0);
    REQUIRE(as_fa(fresh)->partitions() != nullptr);
    REQUIRE(as_fa(fresh)->partitions()->size() == 1);
    CHECK(as_fa(fresh)->partitions()->Get(0)->unit_index() == 7);  // SPS, PPS, then one unit per frame
    CHECK(as_fa(fresh)->partitions()->Get(0)->file_span() != nullptr);
  }
  // The same record as an earlier build stored it: unit_index 0, no file_span.
  const auto entry = disk->entry(key.source_hash);
  REQUIRE(entry != nullptr);
  {
    const auto stored = entry->get_frame(5);
    REQUIRE(stored.has_value());
    REQUIRE(*stored == fresh);
    std::unique_ptr<ovt::fb::FrameAnalysisT> old(ovt::fb::GetFrameAnalysis(stored->data())->UnPack());
    for (auto& p : old->partitions) {
      p->unit_index = 0;
      p->file_span.reset();
    }
    flatbuffers::FlatBufferBuilder fbb;
    ovt::fb::FinishFrameAnalysisBuffer(fbb, ovt::fb::FrameAnalysis::Pack(fbb, old.get()));
    entry->put_frame(5, std::span<const uint8_t>(fbb.GetBufferPointer(), fbb.GetSize()));
  }
  REQUIRE(as_fa(*entry->get_frame(5))->partitions()->Get(0)->unit_index() == 0);

  g_spy.pushes = 0;
  {
    FrameCache cache(disk.get());
    SessionFrameCache seam(cache, key, true);
    Served b(*script, plugin, &seam);
    b.out = ovt::test::analysis_frame(*b.session, 5, 0);
    CHECK(g_spy.pushes == 0);  // a hit, not a decode
    check_same_answer(b.out, fresh);
    CHECK_FALSE(std::any_of(b.session->diagnostics().begin(), b.session->diagnostics().end(),
                            [](const auto& d) { return d.code == "ANA-0014"; }));
  }
  const auto repaired = entry->get_frame(5);  // the disk record was replaced by the filled one
  REQUIRE(repaired.has_value());
  CHECK(*repaired == fresh);
}
