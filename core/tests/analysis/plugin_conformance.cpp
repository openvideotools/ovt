// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// WI-2.153: the plugin conformance harness (chapter 7 §7.8). It drives one analysis plugin through the host, as a
// product build does (ovt_analysis_open() → ovt_analysis_frame(), §7.5), over a list of streams and checks the ABI
// rules of §0.6.2 and the cross-plugin consistency of chapter 14 §14.6.2 that need no oracle:
//   1. determinism (§0.7.5): frame N analysed twice, on one handle and on a fresh one, gives identical bytes;
//   2. decode_index and FrameInfo equality with the StreamIndex (test_xplugin_index_consistency);
//   3. every FrameAnalysis passes the validator (V-001…V-032, so grid vector lengths = cells_w × cells_h) and every
//      Block carries an ext_type of the codec's allowed set;
//   4. corrupted variants of the streams (tools/corrupt_stream.py) never crash and fail only with OVT_E_CORRUPT or
//      OVT_E_UNSUPPORTED, each analysed output is still valid, and no stream takes more than the per-stream limit.
// Ownership of the other §14.6.2 rows (HM, libaom inspect, JM, FFmpeg decode, YUView): chapter 14 §14.6.2 "Ownership
// (#927)". Each is registered on this driver by the WI that brings its oracle; this file holds the index-consistency
// row.
//
// Parameters (environment, because the plugin registry scans $OVT_PLUGIN_PATH once per process):
//   OVT_CONFORMANCE_PLUGIN_DIR   directory of plugin libraries, becomes $OVT_PLUGIN_PATH (required)
//   OVT_CONFORMANCE_PLUGIN       plugin id; empty = the codec's default plugin
//   OVT_CONFORMANCE_STREAMS      ';'-separated entries "path|skip_bytes|format|codec" (the last three optional;
//                                format/codec as ovt_container_open_format(), empty = sniff)
//   OVT_CONFORMANCE_CORRUPT_DIRS ';'-separated entries "dir|skip_bytes|format|codec" of corrupted variants
//   OVT_CONFORMANCE_STRICT_FRAMEINFO 1 = also compare type, poc, shown, show_existing_of, declared_refs with the index
//   OVT_CONFORMANCE_CORRUPT_COUNT the number of variants every corrupted directory must hold (default: at least 1)
//   OVT_CONFORMANCE_FRAME        the frame of the determinism check (default 10, clamped to the last frame)
//   OVT_CONFORMANCE_TIMEOUT_S    per-stream limit in seconds (default 60)

#include <flatbuffers/flatbuffers.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "io/memory_file.hpp"
#include "io/ovt_file.hpp"
#include "ovt/analysis.h"
#include "ovt/cache.h"
#include "ovt/container.h"
#include "ovt/cxx/model/validator.hpp"
#include "ovt/index.h"
#include "ovt/jobs.h"
#include "ovt/status.h"
#include "ovt_model_generated.h"

namespace {

using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;

std::string env(const char* name, const char* fallback = "") {
  const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read-only, single-threaded setup
  return v != nullptr ? v : fallback;
}

// The process registry scans $OVT_PLUGIN_PATH on first use.
const bool g_plugin_path_set = [] {
  const std::string dir = env("OVT_CONFORMANCE_PLUGIN_DIR");
  return !dir.empty() && ::setenv("OVT_PLUGIN_PATH", dir.c_str(), 1) == 0;  // NOLINT(concurrency-mt-unsafe)
}();

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    const std::size_t end = std::min(s.find(sep, start), s.size());
    out.push_back(s.substr(start, end - start));
    start = end + 1;
  }
  return out;
}

// One "path|skip|format|codec" entry.
struct StreamSpec {
  fs::path path;
  std::size_t skip = 0;
  std::string format;
  std::string codec;
};

StreamSpec parse_spec(const std::string& entry) {
  const auto f = split(entry, '|');
  StreamSpec s;
  s.path = f[0];
  if (f.size() > 1 && !f[1].empty()) {
    s.skip = std::stoul(f[1]);
  }
  s.format = f.size() > 2 ? f[2] : "";
  s.codec = f.size() > 3 ? f[3] : "";
  return s;
}

std::vector<StreamSpec> specs_of(const char* var) {
  std::vector<StreamSpec> out;
  for (const auto& e : split(env(var), ';')) {
    if (!e.empty()) {
      out.push_back(parse_spec(e));
    }
  }
  return out;
}

Bytes read_file(const fs::path& path, std::size_t skip) {
  std::ifstream in(path, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(std::min(skip, b.size())));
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

// Cancels a job when the per-stream limit passes, so that a decoder stuck on damaged data ends as OVT_E_CANCELLED.
class Watchdog {
 public:
  Watchdog(ovt_Job* job, std::chrono::seconds limit)
      : thread_([this, job, limit] {
          std::unique_lock lock(mutex_);
          if (!cv_.wait_for(lock, limit, [this] { return done_; })) {
            timed_out_ = true;
            ovt_job_cancel(job);
          }
        }) {}
  ~Watchdog() {
    {
      const std::lock_guard lock(mutex_);
      done_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }
  Watchdog(const Watchdog&) = delete;
  Watchdog& operator=(const Watchdog&) = delete;
  Watchdog(Watchdog&&) = delete;
  Watchdog& operator=(Watchdog&&) = delete;
  [[nodiscard]] bool timed_out() {
    const std::lock_guard lock(mutex_);
    return timed_out_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool done_ = false;
  bool timed_out_ = false;
  std::thread thread_;
};

// ovt_analysis_open() attaches the default disk cache (§7.5.5). On a persistent runner (the Mac Mini) the user's cache
// root holds FrameAnalysis records of earlier builds, whose FrameInfo carries the timing of the index they were made
// from (#1539 changed the time base of raw H.264), so every run of this binary gets a fresh cache root of its own.
class PrivateCacheRoot {
 public:
  PrivateCacheRoot() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    dir_ = std::filesystem::temp_directory_path() / ("ovt_conformance_cache_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    std::filesystem::create_directories(dir_, ec);
    ok_ = !ec && ovt_cache_set_dir(dir_.string().c_str()) == OVT_OK;
  }
  ~PrivateCacheRoot() {
    static_cast<void>(ovt_cache_set_dir(nullptr));
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  PrivateCacheRoot(const PrivateCacheRoot&) = delete;
  PrivateCacheRoot& operator=(const PrivateCacheRoot&) = delete;
  PrivateCacheRoot(PrivateCacheRoot&&) = delete;
  PrivateCacheRoot& operator=(PrivateCacheRoot&&) = delete;
  [[nodiscard]] bool ok() const noexcept { return ok_; }

 private:
  std::filesystem::path dir_;
  bool ok_ = false;
};

void use_private_cache_root() {
  static const PrivateCacheRoot root;
  REQUIRE(root.ok());
}

// An opened stream with a built index and (when the plugin takes it) an analysis handle.
struct Session {
  ~Session() {
    ovt_analysis_close(analysis);
    ovt_stream_close(stream);
    ovt_container_close(container);
  }
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  Session(Session&&) = delete;
  Session& operator=(Session&&) = delete;

  // Returns the first non-OK status of the open chain.
  ovt_status open(const StreamSpec& spec, Bytes bytes, ovt_Job* job) {
    use_private_cache_root();
    file.file = std::make_unique<ovt::io::MemoryFile>(std::move(bytes), spec.path.filename().string());
    const ovt_status st =
        spec.format.empty() ? ovt_container_open(&file, &container)
                            : ovt_container_open_format(&file, spec.format.c_str(), nullptr,
                                                        spec.codec.empty() ? nullptr : spec.codec.c_str(), &container);
    if (st != OVT_OK) {
      return st;
    }
    if (const ovt_status s = ovt_stream_open(container, 0, &stream); s != OVT_OK) {
      return s;
    }
    ovt_Buffer index{nullptr, 0};
    if (const ovt_status s = ovt_stream_build_index(stream, job, &index); s != OVT_OK) {
      return s;
    }
    take(index);
    const std::string plugin = env("OVT_CONFORMANCE_PLUGIN");
    return ovt_analysis_open(stream, plugin.empty() ? nullptr : plugin.c_str(), &analysis);
  }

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

std::set<std::string_view> allowed_ext_types(ovt::fb::Codec codec) {
  switch (codec) {
    case ovt::fb::Codec::H264:
      return {"", "AvcMb", "AvcSubMb"};
    case ovt::fb::Codec::H265:
      return {"", "HevcCtu", "HevcCu", "HevcPu", "HevcTu"};
    case ovt::fb::Codec::AV1:
      return {"", "Av1Block", "Av1Txb"};
    default:
      return {};
  }
}

// Steps 3 and 4 of the WI plus the validator: returns a description of every problem, empty when conformant.
// The validator's V-032 runs on the plugin's raw record here, so it also checks that every nested buffer
// (Block.ext, FrameInfo.ref_state, filter_params) is canonical on its own: the Session copies those as they are,
// and a plugin that writes one non-canonically fails conformance at `blocks[i].ext` (#1796, #1803).
std::vector<std::string> check_frame_analysis(const Bytes& buf, const ovt::fb::StreamIndex& index) {
  std::vector<std::string> problems;
  const auto violations = ovt::model::validate_frame_analysis(
      std::span<const uint8_t>(buf), std::span<const uint8_t, 32>(index.source_hash()->data(), 32));
  problems.reserve(violations.size());
  for (const auto& v : violations) {
    problems.push_back(v.rule + " " + v.path + ": " + v.message);
  }
  if (!violations.empty() && violations.front().rule == "V-001") {
    return problems;
  }
  const auto* fa = ovt::fb::GetFrameAnalysis(buf.data());
  const auto allowed = allowed_ext_types(index.codec());
  if (fa->blocks() != nullptr) {
    for (const auto* b : *fa->blocks()) {
      const std::string_view name = b->ext_type() != nullptr ? b->ext_type()->string_view() : std::string_view();
      if (!allowed.contains(name)) {
        problems.push_back("Block " + std::to_string(b->id()) + " has ext_type \"" + std::string(name) + "\"");
      }
    }
  }
  // Acceptance 3: every non-empty grid vector has cells_w * cells_h elements (V-003 says the same; stated here so a
  // validator regression cannot hide it).
  if (fa->grid() != nullptr) {
    const std::size_t cells = static_cast<std::size_t>(fa->grid()->cells_w()) * fa->grid()->cells_h();
    const auto check = [&](const char* name, std::size_t n) {
      if (n != 0 && n != cells) {
        problems.push_back(std::string("grid.") + name + " has " + std::to_string(n) + " elements, want " +
                           std::to_string(cells));
      }
    };
    const auto* g = fa->grid();
#define OVT_CONF_GRID(field) check(#field, g->field() != nullptr ? g->field()->size() : 0)
    OVT_CONF_GRID(block_id);
    OVT_CONF_GRID(partition_id);
    OVT_CONF_GRID(pred);
    OVT_CONF_GRID(qp);
    OVT_CONF_GRID(intra_mode_y);
    OVT_CONF_GRID(intra_mode_c);
    OVT_CONF_GRID(mv0_x);
    OVT_CONF_GRID(mv0_y);
    OVT_CONF_GRID(mv1_x);
    OVT_CONF_GRID(mv1_y);
    OVT_CONF_GRID(ref0);
    OVT_CONF_GRID(ref1);
    OVT_CONF_GRID(tx_log2_w);
    OVT_CONF_GRID(tx_log2_h);
    OVT_CONF_GRID(tx_type);
    OVT_CONF_GRID(cbf);
    OVT_CONF_GRID(bits_x8);
    OVT_CONF_GRID(deblock_bs_v);
    OVT_CONF_GRID(deblock_bs_h);
    OVT_CONF_GRID(filter_idx);
#undef OVT_CONF_GRID
  }
  return problems;
}

std::string describe(const std::vector<std::string>& problems) {
  std::string out;
  for (const auto& p : problems) {
    out += p + "\n";
  }
  return out;
}

int wanted_frame() {
  return std::stoi(env("OVT_CONFORMANCE_FRAME", "10"));
}

int target_frame(const ovt::fb::StreamIndex& index) {
  return std::clamp(wanted_frame(), 0, static_cast<int>(index.frames()->size()) - 1);
}

std::chrono::seconds time_limit() {
  return std::chrono::seconds(std::stoi(env("OVT_CONFORMANCE_TIMEOUT_S", "60")));
}

}  // namespace

TEST_CASE("conformance: the plugin and stream parameters are set", "[conformance][analysis][fast]") {
  REQUIRE(g_plugin_path_set);
  REQUIRE_FALSE(specs_of("OVT_CONFORMANCE_STREAMS").empty());
}

TEST_CASE("conformance: frame N analysed twice is byte-identical (§0.7.5)", "[conformance][analysis][fast]") {
  REQUIRE(g_plugin_path_set);
  for (const auto& spec : specs_of("OVT_CONFORMANCE_STREAMS")) {
    CAPTURE(spec.path.string());
    Session s;
    REQUIRE(s.open(spec, read_file(spec.path, spec.skip), nullptr) == OVT_OK);
    const int t = target_frame(s.index());
    CAPTURE(t);
    CHECK(t == wanted_frame());  // a stream shorter than the frame asked for would silently test another frame

    ovt_Buffer buf{nullptr, 0};
    REQUIRE(ovt_analysis_frame(s.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
    const Bytes first = take(buf);
    REQUIRE(ovt_analysis_frame(s.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
    CHECK(take(buf) == first);

    // Another frame in between, then the same one again: no state may leak across requests.
    REQUIRE(ovt_analysis_frame(s.analysis, 0, 0x3U, nullptr, &buf) == OVT_OK);
    take(buf);
    REQUIRE(ovt_analysis_frame(s.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
    CHECK(take(buf) == first);

    // A fresh handle on a fresh stream gives the same bytes too.
    Session fresh;
    REQUIRE(fresh.open(spec, read_file(spec.path, spec.skip), nullptr) == OVT_OK);
    REQUIRE(ovt_analysis_frame(fresh.analysis, t, 0x3U, nullptr, &buf) == OVT_OK);
    CHECK(take(buf) == first);
  }
}

TEST_CASE("conformance: decode_index and FrameInfo agree with the index; every FrameAnalysis validates",
          "[conformance][analysis][fast]") {
  REQUIRE(g_plugin_path_set);
  for (const auto& spec : specs_of("OVT_CONFORMANCE_STREAMS")) {
    CAPTURE(spec.path.string());
    Session s;
    REQUIRE(s.open(spec, read_file(spec.path, spec.skip), nullptr) == OVT_OK);
    const auto& index = s.index();
    REQUIRE_FALSE(index.frames()->empty());
    const auto frame_count = static_cast<int>(index.frames()->size());
    for (int t = 0; t < frame_count; ++t) {
      CAPTURE(t);
      ovt_Buffer buf{nullptr, 0};
      const ovt_status st = ovt_analysis_frame(s.analysis, t, 0x3U, nullptr, &buf);
      if (st == OVT_E_UNSUPPORTED) {  // a frame the host does not analyse (ANA-0005/0006/0012): nothing to compare
        continue;
      }
      REQUIRE(st == OVT_OK);
      const Bytes bytes = take(buf);
      const auto problems = check_frame_analysis(bytes, index);
      INFO(describe(problems));
      CHECK(problems.empty());
      const auto* fa = ovt::fb::GetFrameAnalysis(bytes.data());
      REQUIRE(fa->frame() != nullptr);
      const auto* want = index.frames()->Get(static_cast<flatbuffers::uoffset_t>(t));
      CHECK(fa->frame()->id()->decode_index() == t);
      CHECK(fa->frame()->pts() == want->pts());  // the host fills it (A6)
      if (env("OVT_CONFORMANCE_STRICT_FRAMEINFO") != "1") {
        continue;  // the mock plugins know nothing of picture types; real plugins run strict (§14.6.2)
      }
      CHECK(fa->frame()->type() == want->type());
      CHECK(fa->frame()->poc() == want->poc());
      CHECK(fa->frame()->shown() == want->shown());
      CHECK(fa->frame()->show_existing_of() == want->show_existing_of());
      const auto declared = [](const ovt::fb::FrameInfo* f) {
        return f->declared_refs() != nullptr
                   ? std::vector<int32_t>(f->declared_refs()->begin(), f->declared_refs()->end())
                   : std::vector<int32_t>();
      };
      CHECK(declared(fa->frame()) == declared(want));
    }
  }
}

namespace {

bool is_data_error(ovt_status st) {
  return st == OVT_OK || st == OVT_E_CORRUPT || st == OVT_E_UNSUPPORTED;
}

// The first frames and the last: every GOP-local decode path of the host over damaged data. Returns the number of
// frames analysed.
std::size_t analyse_variant_frames(Session& s, ovt_Job* job, Watchdog& dog) {
  std::size_t analysed = 0;
  const auto& index = s.index();
  const int n = static_cast<int>(index.frames()->size());
  for (const int t : {0, std::min(1, n - 1), n / 2, n - 1}) {
    if (t < 0 || t >= n) {
      continue;
    }
    CAPTURE(t);
    ovt_Buffer buf{nullptr, 0};
    const ovt_status st = ovt_analysis_frame(s.analysis, t, 0x3U, job, &buf);
    REQUIRE_FALSE(dog.timed_out());
    INFO("frame status " << ovt_status_string(st));
    CHECK(is_data_error(st));
    if (st != OVT_OK) {
      CHECK(buf.data == nullptr);
      continue;
    }
    ++analysed;
    const auto problems = check_frame_analysis(take(buf), index);
    INFO(describe(problems));
    CHECK(problems.empty());
  }
  return analysed;
}

// One damaged stream through the whole host chain under the per-stream limit; returns the frames analysed.
std::size_t analyse_variant(const StreamSpec& spec, const fs::path& file) {
  ovt_Job* job = nullptr;
  REQUIRE(ovt_job_create(&job) == OVT_OK);
  std::size_t analysed = 0;
  {
    Watchdog dog(job, time_limit());
    Session s;
    StreamSpec one = spec;
    one.path = file;
    const ovt_status opened = s.open(one, read_file(file, 0), job);
    INFO("open status " << ovt_status_string(opened));
    REQUIRE_FALSE(dog.timed_out());
    // A damaged stream may fail anywhere along the chain, but only as a data error. OVT_OK from the index build is
    // the documented answer for damage (findings are Diagnostics); the others come from the container sniffer.
    CHECK(is_data_error(opened));
    if (opened == OVT_OK) {
      analysed = analyse_variant_frames(s, job, dog);
    }
  }
  ovt_job_free(job);
  return analysed;
}

std::vector<fs::path> sorted_files(const fs::path& dir) {
  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir)) {
    if (e.is_regular_file()) {
      files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());  // directory order is unspecified; the run must be reproducible
  return files;
}

}  // namespace

TEST_CASE("conformance: damaged streams never crash and fail only as OVT_E_CORRUPT",
          "[conformance][analysis][corrupt][fast]") {
  REQUIRE(g_plugin_path_set);
  std::size_t variants = 0;
  std::size_t analysed = 0;
  for (const auto& spec : specs_of("OVT_CONFORMANCE_CORRUPT_DIRS")) {
    const auto files = sorted_files(spec.path);
    REQUIRE_FALSE(files.empty());
    if (const std::string want = env("OVT_CONFORMANCE_CORRUPT_COUNT"); !want.empty()) {
      REQUIRE(files.size() == std::stoul(want));  // a short fixture run would pass the 1 000 variants vacuously
    }
    for (const auto& file : files) {
      CAPTURE(file.string());
      ++variants;
      analysed += analyse_variant(spec, file);
    }
  }
  REQUIRE(variants > 0);
  INFO(variants << " variants, " << analysed << " frames analysed");
  CHECK(analysed > 0);  // the variants must reach the plugin, or the test checks nothing
}
