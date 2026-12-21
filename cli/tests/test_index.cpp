// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.505: `ovt index` (chapter 12 §12.2.4), run in-process through ovt::cli::run() over the committed encoder-made
// seeds of the index_builder fuzz target (no corpus media is committed). A seed is the stream with one selector byte
// in front. Every run names its own --cache-dir (or --no-cache), so no test touches the user's cache.

#include <flatbuffers/flatbuffers.h>
#include <unistd.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "completions.h"
#include "ovt_model_generated.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using nlohmann::json;

constexpr const char* kHevc = "seed_s_h265_main_bframes.bin";
constexpr const char* kAvc = "seed_s_h264_baseline.bin";
constexpr const char* kAv1 = "seed_s_av1_aom_420.bin";

// WI-1.505 AT1 asks for >= 5x on the reference stream in an optimised build (cli/tests/perf/index_1h_1080p.sh records
// it). A debug or sanitizer build spends most of a cache hit verifying the index and hashing the first MiB, so there
// the in-process check only asks for a clear win.
#if defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__) && !defined(OVT_TEST_SANITIZED)
constexpr double kMinSpeedup = 5.0;
#else
constexpr double kMinSpeedup = 1.5;
#endif

Bytes seed_bytes(const char* seed) {
  std::ifstream in(fs::path(OVT_CLI_TEST_SEEDS_DIR) / seed, std::ios::binary);
  REQUIRE(in.good());
  Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(b.size() > 1);
  return {b.begin() + 1, b.end()};
}

// A scratch directory with the stream (the seed, `repeat` times back to back) and a cache root.
struct Scratch {
  fs::path dir;
  fs::path file;
  fs::path cache;
  Scratch(const char* seed, const char* ext, int repeat = 1) {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_index_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    file = dir / (std::string("s.") + ext);
    cache = dir / "cache";
    const Bytes b = seed_bytes(seed);
    std::ofstream f(file, std::ios::binary);
    for (int i = 0; i < repeat; ++i) {
      f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    }
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  Scratch(Scratch&&) = delete;
  Scratch& operator=(Scratch&&) = delete;
  ~Scratch() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Result {
  int code = -1;
  std::string out;
  std::string err;
  double ms = 0;
};

Result invoke(const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  Result r;
  const auto t0 = std::chrono::steady_clock::now();
  r.code = ovt::cli::run(args, ctx);
  r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

Result index(const Scratch& s, std::vector<std::string> extra, bool cache = true) {
  std::vector<std::string> args = {"index", s.file.string()};
  if (cache) {
    args.insert(args.end(), {"--cache-dir", s.cache.string()});
  }
  args.insert(args.end(), extra.begin(), extra.end());
  return invoke(args);
}

json index_json(const Scratch& s, std::vector<std::string> extra, bool cache = true) {
  extra.insert(extra.end(), {"-f", "json"});
  const Result r = index(s, extra, cache);
  INFO(r.err);
  REQUIRE(r.code == 0);
  return json::parse(r.out);
}

std::vector<fs::path> entries(const fs::path& cache) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(cache, ec)) {
    if (e.is_directory()) {
      out.push_back(e.path());
    }
  }
  return out;
}

json without_timing(json env) {
  env.erase("timing");
  return env;
}

}  // namespace

TEST_CASE("index AT1: a second run reads the cache (log line `cache hit`) and is faster", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265", 60);
  const Result first = index(s, {"--summary", "-f", "json", "--time", "--log-level", "info"});
  INFO(first.err);
  REQUIRE(first.code == 0);
  CHECK(first.err.find("cache hit") == std::string::npos);
  const json cold = json::parse(first.out);
  CHECK(cold.at("timing").at("cache_hit") == false);
  // The entry is named by StreamIndex.source_hash: the CLI's own hash of the file found it on the second run.
  const auto dirs = entries(s.cache);
  REQUIRE(dirs.size() == 1);
  CHECK(dirs[0].filename() == cold.at("result").at("source_hash").get<std::string>());
  CHECK(fs::exists(dirs[0] / "index.fb"));

  const Result second = index(s, {"--summary", "-f", "json", "--time", "--log-level", "info"});
  INFO(second.err);
  REQUIRE(second.code == 0);
  CHECK(second.err.find("\"msg\":\"cache hit\"") != std::string::npos);
  const json warm = json::parse(second.out);
  CHECK(warm.at("timing").at("cache_hit") == true);
  CHECK(without_timing(warm) == without_timing(cold));

  // Best of three on each side: --rebuild indexes from the file, the plain run reads the cache.
  double build = 1e300;
  double cached = 1e300;
  for (int i = 0; i < 3; ++i) {
    const Result b = index(s, {"--summary", "-f", "text", "--rebuild"});
    const Result c = index(s, {"--summary", "-f", "text"});
    REQUIRE((b.code == 0 && c.code == 0));
    build = std::min(build, b.ms);
    cached = std::min(cached, c.ms);
  }
  INFO("build " << build << " ms, cached " << cached << " ms");
  CHECK(build >= kMinSpeedup * cached);
}

TEST_CASE("index AT2: --summary -f json has no result.frames and summary.frames counts the frames",
          "[cli][index][fast]") {
  for (const auto& [seed, ext] : {std::pair{kHevc, "h265"}, std::pair{kAvc, "h264"}, std::pair{kAv1, "obu"}}) {
    CAPTURE(seed);
    const Scratch s(seed, ext);
    const json full = index_json(s, {"--no-cache"}, false).at("result");
    const json sum = index_json(s, {"--summary", "--no-cache"}, false).at("result");
    CHECK_FALSE(sum.contains("frames"));
    CHECK_FALSE(sum.contains("units"));
    const json& summary = sum.at("summary");
    CHECK(summary.at("frames") == full.at("frames").size());
    std::size_t shown = 0;
    std::size_t raps = 0;
    std::uint64_t bytes = 0;
    for (const json& f : full.at("frames")) {
      shown += f.at("shown").get<bool>() ? 1U : 0U;
      raps += f.at("is_rap").get<bool>() ? 1U : 0U;
      bytes += f.at("size_bytes").get<std::uint64_t>();
    }
    // `ovt frames f -f csv` (display order, WI-1.506) lists the shown frames: equal to frames for H.26x (#1174).
    CHECK(summary.at("shown") == shown);
    CHECK(summary.at("raps") == raps);
    CHECK(summary.at("bytes") == bytes);
    std::uint64_t typed = 0;
    for (const json& t : summary.at("types")) {
      typed += t.at("count").get<std::uint64_t>();
    }
    CHECK(typed == full.at("frames").size());
  }
  const Scratch s(kHevc, "h265");
  const json summary = index_json(s, {"--summary", "--no-cache"}, false).at("result").at("summary");
  CHECK(summary.at("codec") == "H265");
  CHECK(summary.at("width") == 96);
  CHECK(summary.at("height") == 64);
  CHECK(summary.at("profile") == 1);  // Main
  CHECK(summary.at("gop_length").at("max") == 12);
}

TEST_CASE("index text: the three summary lines of §12.2.4", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265");
  const Result r = index(s, {"-f", "text"});
  REQUIRE(r.code == 0);
  CHECK(r.out ==
        "codec H265  frames 12 (I 1 / P 3 / B 8)  shown 12  RAPs 1  GOP 12/12/12\n"
        "bytes  I 3.5 kB (64%)  P 1.0 kB (19%)  B 947 B (17%)  total 5.5 kB  avg 455.7 B/frame\n"
        "temporal layers 1  max temporal_id 0  fields no  diagnostics 0\n");
}

TEST_CASE("index cache control: --no-cache, --rebuild and --track", "[cli][index][fast]") {
  const Scratch s(kAvc, "h264");
  REQUIRE(index(s, {"-f", "json", "--no-cache"}).code == 0);
  CHECK(entries(s.cache).empty());
  // SPEC-ASSUMPTION(#1174): an explicit track is never cached.
  REQUIRE(index(s, {"-f", "json", "--track", "0"}).code == 0);
  CHECK(entries(s.cache).empty());

  REQUIRE(index(s, {"-f", "json"}).code == 0);
  REQUIRE(entries(s.cache).size() == 1);
  const json rebuilt = index_json(s, {"--rebuild", "--time"});
  CHECK(rebuilt.at("timing").at("cache_hit") == false);
  CHECK(index_json(s, {"--time"}).at("timing").at("cache_hit") == true);
  // A cached index is read for the default track only.
  CHECK(index_json(s, {"--time", "--track", "0"}).at("timing").at("cache_hit") == false);
}

TEST_CASE("index -f fb: the envelope and an OVTI StreamIndex record, units by default", "[cli][index][fast]") {
  const Scratch s(kAvc, "h264");
  const fs::path out = s.dir / "i.fb";
  const auto read_index = [&](std::vector<std::string> extra) {
    extra.insert(extra.end(), {"-f", "fb", "-o", out.string(), "--no-cache"});
    const Result r = index(s, extra, false);
    INFO(r.err);
    REQUIRE(r.code == 0);
    std::ifstream in(out, std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    REQUIRE(bytes.size() > 16);
    CHECK(std::string(bytes.begin(), bytes.begin() + 8) == std::string("OVTFBS\x01\x00", 8));
    const auto first = flatbuffers::ReadScalar<flatbuffers::uoffset_t>(&bytes[8]);
    const std::size_t second = 8 + 4 + first;
    REQUIRE(bytes.size() > second + 8);
    CHECK(flatbuffers::BufferHasIdentifier(&bytes[second], "OVTI", true));
    flatbuffers::Verifier v(&bytes[second], bytes.size() - second);
    REQUIRE(v.VerifySizePrefixedBuffer<ovt::fb::StreamIndex>("OVTI"));
    return std::unique_ptr<ovt::fb::StreamIndexT>(
        flatbuffers::GetSizePrefixedRoot<ovt::fb::StreamIndex>(&bytes[second])->UnPack());
  };
  const auto plain = read_index({});
  REQUIRE_FALSE(plain->units.empty());
  CHECK(std::ranges::none_of(plain->units, [](const auto& u) { return u->header != nullptr; }));
  const auto headers = read_index({"--with-headers"});
  CHECK(std::ranges::any_of(headers->units, [](const auto& u) { return u->header != nullptr; }));
  CHECK(read_index({"--with-units=false"})->units.empty());
}

TEST_CASE("index json: units only with --with-units, headers only with --with-headers", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265");
  CHECK_FALSE(index_json(s, {"--no-cache"}, false).at("result").contains("units"));
  const json units = index_json(s, {"--with-units", "--no-cache"}, false).at("result").at("units");
  REQUIRE_FALSE(units.empty());
  CHECK(std::ranges::none_of(units, [](const json& u) { return u.contains("header"); }));
  const json full = index_json(s, {"--with-units", "--with-headers", "--no-cache"}, false).at("result").at("units");
  CHECK(std::ranges::any_of(full, [](const json& u) { return u.contains("header"); }));
}

TEST_CASE("index usage errors", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265");
  const fs::path out = s.dir / "x.fb";
  for (const auto& args : std::vector<std::vector<std::string>>{{"--summary", "-f", "fb", "-o", out.string()},
                                                                {"--summary", "--with-units", "-f", "json"}}) {
    const Result r = index(s, args);
    CAPTURE(args);
    CHECK(r.code == 2);
    CHECK(r.err.find("CLI-0006") != std::string::npos);
  }
  const Result csv = index(s, {"-f", "csv"});
  CHECK(csv.code == 2);
  CHECK(csv.err.find("CLI-0002") != std::string::npos);
  const Result missing = invoke({"index", (s.dir / "nope.h265").string(), "--no-cache", "-f", "json"});
  CHECK(missing.code == 3);
  CHECK(entries(s.cache).empty());
}

TEST_CASE("index determinism: the same invocation twice gives the same bytes", "[cli][index][fast]") {
  for (const auto& [seed, ext] : {std::pair{kHevc, "h265"}, std::pair{kAv1, "obu"}}) {
    CAPTURE(seed);
    const Scratch s(seed, ext);
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{"-f", "json", "--with-units"}, std::vector<std::string>{"-f", "text"}}) {
      const Result a = index(s, args);  // builds and stores
      const Result b = index(s, args);  // reads the cache
      REQUIRE((a.code == 0 && b.code == 0));
      CHECK(a.out == b.out);
    }
  }
}
