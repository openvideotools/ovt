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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app.h"
#include "completions.h"
#include "output/fb_json.h"
#include "output/json_writer.h"
#include "ovt/cache.h"
#include "ovt/cxx/cache/meta.hpp"
#include "ovt/io.h"
#include "ovt_model_generated.h"
#include "test_env.hpp"
#include "test_support/corpus.h"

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
  ctx.getenv = ovt::cli::testing::isolated_getenv;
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
  // AV1: its parse costs more per index byte than the tiny H.265/H.264 seeds, whose full header trees make a cache
  // hit spend most of its time verifying a large index (best-of-5 release ratio here: AV1 6.6x, H.265 5.4x, H.264
  // 4.7x; a hosted runner measured 4.99x for H.265 with best-of-3).
  const Scratch s(kAv1, "obu", 60);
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

  // Best of five on each side, interleaved: --rebuild indexes from the file, the plain run reads the cache.
  constexpr int kRuns = 5;
  double build = 1e300;
  double cached = 1e300;
  for (int i = 0; i < kRuns; ++i) {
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
  // §12.2.4 (#1174): an explicit track is never cached.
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

// #1539 test (e), §6.7.3 I4b (SPEC-ASSUMPTION(#1539)): a cached index written before the builder revision existed
// (meta.json without index_revision) is rebuilt; its FrameAnalysis files, which carry the old timing, are deleted with
// it, and the rebuilt index is stamped with the running revision and served from then on.
TEST_CASE("index #1539: a cached index without index_revision is rebuilt, the frame files go with it",
          "[cli][index][fast]") {
  const Scratch s(kAvc, "h264");
  REQUIRE(index(s, {"-f", "json"}).code == 0);
  const auto dirs = entries(s.cache);
  REQUIRE(dirs.size() == 1);
  const fs::path meta_path = dirs[0] / "meta.json";
  const auto read_meta = [&] {
    std::ifstream in(meta_path);
    return json::parse(in);
  };
  json meta = read_meta();
  CHECK(meta.at("index_revision") == ovt::cache::kIndexRevision);
  meta.erase("index_revision");
  {
    std::ofstream out(meta_path, std::ios::trunc);
    out << meta.dump(2) << "\n";
  }
  const fs::path frame = dirs[0] / "frames" / "00000000.fa.zst";
  fs::create_directories(frame.parent_path());
  {
    std::ofstream out(frame, std::ios::binary);
    out << "a FrameAnalysis record";
  }

  CHECK(index_json(s, {"--time"}).at("timing").at("cache_hit") == false);
  CHECK(read_meta().at("index_revision") == ovt::cache::kIndexRevision);
  CHECK_FALSE(fs::exists(frame));
  CHECK(index_json(s, {"--time"}).at("timing").at("cache_hit") == true);
}

// #1539 test (b) for `ovt index`: a stream without timing reports the assumed rate in JSON and text; a timed one
// does not.
TEST_CASE("index #1539: a stream without timing is summarised at the assumed 25 fps", "[cli][index][fast]") {
  const Scratch untimed(kAv1, "obu");
  const json summary = index_json(untimed, {"--summary"}, false).at("result").at("summary");
  CHECK(summary.at("frame_rate_assumed") == true);
  CHECK(summary.contains("bitrate_bps"));
  const Result text = index(untimed, {"-f", "text", "--no-cache"}, false);
  REQUIRE(text.code == 0);
  CHECK(text.out.find("\nframe rate 25 fps (assumed)  bit rate ") != std::string::npos);
  CHECK(text.out.ends_with(" (at the assumed rate)\n"));

  const Scratch timed(kHevc, "h265");
  CHECK_FALSE(index_json(timed, {"--summary"}, false).at("result").at("summary").contains("frame_rate_assumed"));
  CHECK(index(timed, {"-f", "text"}, false).out.find("assumed") == std::string::npos);
}

TEST_CASE("index --validate checks the cached index too (exit 5 on an Error finding)", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265");
  const json clean = index_json(s, {"--validate"});
  CHECK(clean.at("diagnostics").empty());

  // Replace the cached index with one whose display order is broken (rule V-031), under the same source hash.
  const auto dirs = entries(s.cache);
  REQUIRE(dirs.size() == 1);
  ovt_Cache* cache = nullptr;
  REQUIRE(ovt_cache_open(s.cache.string().c_str(), nullptr, &cache) == OVT_OK);
  ovt_CacheEntry* entry = nullptr;
  const std::string hex = dirs[0].filename().string();
  std::array<std::uint8_t, 32> hash{};
  for (std::size_t i = 0; i < hash.size(); ++i) {
    hash.at(i) = static_cast<std::uint8_t>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
  }
  REQUIRE(ovt_cache_entry(cache, hash.data(), &entry) == OVT_OK);
  ovt_Buffer b{nullptr, 0};
  REQUIRE(ovt_cache_get_index(entry, &b) == OVT_OK);
  std::unique_ptr<ovt::fb::StreamIndexT> t(flatbuffers::GetRoot<ovt::fb::StreamIndex>(b.data)->UnPack());
  ovt_buffer_free(&b);
  REQUIRE(t->display_order.size() > 1);
  t->display_order[1] = t->display_order[0];
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::StreamIndex::Pack(fbb, t.get()), "OVTI");
  REQUIRE(ovt_cache_put_index(entry, fbb.GetBufferPointer(), fbb.GetSize()) == OVT_OK);
  ovt_cache_entry_release(entry);
  ovt_cache_close(cache);

  const Result r = index(s, {"--validate", "-f", "json", "--time"});
  INFO(r.err);
  CHECK(r.code == 5);
  const json env = json::parse(r.out);
  CHECK(env.at("timing").at("cache_hit") == true);
  CHECK(env.at("status") == "CORRUPT");
  bool v031 = false;
  for (const json& d : env.at("diagnostics")) {
    v031 = v031 || (d.at("code") == "MDL-VAL-0031" && d.at("severity") == "Error");
  }
  CHECK(v031);
  CHECK(env.at("result").contains("frames"));  // the index is still written

  const Result text = index(s, {"--validate", "-f", "text"});
  CHECK(text.code == 5);
  CHECK(text.out.find("MDL-VAL-0031 Error V-031") != std::string::npos);
}

TEST_CASE("index --gop and --refgraph", "[cli][index][fast]") {
  const Scratch s(kHevc, "h265", 3);
  const json r = index_json(s, {"--gop", "--refgraph", "--no-cache"}, false).at("result");
  const json& gops = r.at("gops");
  REQUIRE(gops.size() == 3);  // one IDR per copy of the seed
  for (std::size_t i = 0; i < gops.size(); ++i) {
    CHECK(gops[i].at("start_decode_index") == 12 * i);
    CHECK(gops[i].at("length") == 12);
    CHECK(gops[i].at("types") == json({{"I", 1}, {"P", 3}, {"B", 8}}));
  }
  const json& graph = r.at("refgraph");
  REQUIRE(graph.size() == r.at("frames").size());
  for (std::size_t i = 0; i < graph.size(); ++i) {
    CHECK(graph[i].at("decode_index") == i);
    CHECK(graph[i].at("refs") == r.at("frames")[i].value("declared_refs", json::array()));
  }

  const Result text = index(s, {"--refgraph", "--gop", "-f", "text", "--no-cache"}, false);
  REQUIRE(text.code == 0);
  CHECK(text.out.find("\ndigraph refs {\n  0;\n  1;\n  1 -> 0;\n") != std::string::npos);
  CHECK(text.out.find("start  length   bytes  types\n") != std::string::npos);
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
                                                                {"--gop", "-f", "fb", "-o", out.string()},
                                                                {"--refgraph", "-f", "fb", "-o", out.string()},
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

// WI-1.224f (FR-CNT-008, #1471): an encrypted selected track exits 4 with an Error diagnostic CNT-0040 and builds
// nothing; a clear track of the same file indexes (the build itself is covered by the other tests, so here only the
// refusal and that no cache entry appears).
namespace enc {
Bytes be(std::uint64_t v, unsigned n) {
  Bytes b;
  for (unsigned i = n; i > 0; --i) {
    b.push_back(static_cast<std::uint8_t>(v >> (8U * (i - 1U))));
  }
  return b;
}
Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (const Bytes& p : parts) {
    b.insert(b.end(), p.begin(), p.end());
  }
  return b;
}
Bytes str(std::string_view t) {
  return {t.begin(), t.end()};
}
Bytes box(std::string_view type, const Bytes& payload = {}) {
  return cat({be(8 + payload.size(), 4), str(type), payload});
}
Bytes full(std::uint8_t version, std::uint32_t flags, const Bytes& body) {
  return cat({be(version, 1), be(flags, 3), body});
}
Bytes trak(std::uint32_t id, const Bytes& entry) {
  const Bytes tkhd = box("tkhd", full(0, 3,
                                      cat({be(0, 4), be(0, 4), be(id, 4), be(0, 4), be(0, 4), Bytes(8, 0), be(0, 4),
                                           be(0, 4), Bytes(36, 0), be(0, 4), be(0, 4)})));
  const Bytes mdhd = box("mdhd", full(0, 0, cat({be(0, 8), be(1000, 4), be(0, 8)})));
  const Bytes hdlr = box("hdlr", full(0, 0, cat({be(0, 4), str("vide"), Bytes(12, 0), Bytes{0}})));
  const Bytes stsd = box("stsd", full(0, 0, cat({be(1, 4), entry})));
  const Bytes tables = cat({box("stts", full(0, 0, be(0, 4))), box("stsc", full(0, 0, be(0, 4))),
                            box("stsz", full(0, 0, cat({be(0, 4), be(0, 4)}))), box("stco", full(0, 0, be(0, 4)))});
  return box("trak", cat({tkhd, box("mdia", cat({mdhd, hdlr, box("minf", box("stbl", cat({stsd, tables})))}))}));
}
Bytes file() {
  const Bytes avcc = box("avcC", Bytes{1, 100, 0, 30, 0xFF, 0xE0, 0});
  const Bytes tenc = box("tenc", full(0, 0, cat({be(0, 1), be(0, 1), be(1, 1), be(8, 1), Bytes(16, 0xA5)})));
  const Bytes sinf = box("sinf", cat({box("frma", str("avc1")),
                                      box("schm", full(0, 0, cat({str("cenc"), be(0x10000, 4)}))), box("schi", tenc)}));
  const Bytes encrypted = box("encv", cat({Bytes(78, 0), avcc, sinf}));
  const Bytes clear = box("avc1", cat({Bytes(78, 0), avcc}));
  return cat(
      {box("ftyp", cat({str("isom"), be(0, 4), str("isom")})), box("moov", cat({trak(1, encrypted), trak(2, clear)}))});
}
}  // namespace enc

TEST_CASE("index: an encrypted selected track exits 4 with CNT-0040 and caches nothing (WI-1.224f AT1)",
          "[cli][index][cenc][fast]") {
  const fs::path dir = fs::temp_directory_path() / ("ovt_index_enc_" + std::to_string(::getpid()));
  fs::create_directories(dir);
  const fs::path file = dir / "enc.mp4";
  {
    const Bytes b = enc::file();
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
  }
  const std::string cache = (dir / "cache").string();
  for (const std::vector<std::string>& extra : {std::vector<std::string>{}, std::vector<std::string>{"--track", "0"}}) {
    std::vector<std::string> args = {"index", file.string(), "--cache-dir", cache, "-f", "json"};
    args.insert(args.end(), extra.begin(), extra.end());
    const Result r = invoke(args);
    CAPTURE(args, r.err);
    CHECK(r.code == 4);
    CHECK(r.err.find("CNT-0040") != std::string::npos);
  }
  // AT2: the clear track is not refused (it has no samples here, so the build may report that; never CNT-0040).
  const Result clear = invoke({"index", file.string(), "--cache-dir", cache, "-f", "json", "--track", "1"});
  CHECK(clear.err.find("CNT-0040") == std::string::npos);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("index: the four CENC files of the nal-list goldens are refused with CNT-0040 (WI-1.571b AT2, WI-1.224f)",
          "[cli][index][needs-corpus][fast]") {
  for (const char* id :
       {"gpac_dolby_vision_cenc", "gpac_enc_cenc", "mpegff_video_cenc_128iv", "mpegff_video_cenc_roll_frag1s"}) {
    const fs::path path = ovt::test::corpus_or_skip(id);
    const Result r = invoke({"index", path.string(), "--no-cache", "-f", "json"});
    CAPTURE(id, r.err);
    CHECK(r.code == 4);
    CHECK(r.err.find("CNT-0040") != std::string::npos);
    CHECK(r.out.empty());
  }
}

TEST_CASE("index: syn_mp4_cenc_cbcs exits 4 with CNT-0040 and prints nothing (WI-1.224f AT1)",
          "[cli][index][needs-corpus][fast]") {
  const fs::path dir = ovt::test::corpus_or_skip("syn_mp4_edit_list_frag_cenc").parent_path();
  const fs::path path = dir / "syn_mp4_cenc_cbcs.mp4";
  if (!fs::is_regular_file(path)) {
    INFO("corpus file missing: syn_mp4_cenc_cbcs.mp4");
    CHECK_FALSE(ovt::test::require_corpora());
    SKIP("syn_mp4_cenc_cbcs.mp4 is not in the corpus cache");
  }
  const Result r = invoke({"index", path.string(), "--no-cache", "-f", "json"});
  CAPTURE(r.err);
  CHECK(r.code == 4);
  CHECK(r.err.find("CNT-0040") != std::string::npos);
  CHECK(r.out.empty());
}

// FR-GEN-009 (chapter 4 line 41), the same-machine half of `test:DeterminismCrossPlatform`: `ovt index
// --flatbuffers` run twice on the same input gives the same bytes (so the same SHA-256). The cross-platform half
// (macOS against Linux) is #1804. The second run rebuilds instead of reading the cache.
TEST_CASE("index determinism: ovt index --flatbuffers twice gives the same bytes (FR-GEN-009)", "[cli][index][fast]") {
  for (const auto& [seed, ext] : {std::pair{kHevc, "h265"}, std::pair{kAvc, "h264"}, std::pair{kAv1, "obu"}}) {
    CAPTURE(seed);
    const Scratch s(seed, ext);
    const Result a = index(s, {"--flatbuffers"});
    const Result b = index(s, {"--flatbuffers", "--rebuild"});
    REQUIRE((a.code == 0 && b.code == 0));
    CHECK(a.out.size() > 64);
    CHECK(a.out == b.out);
  }
}

TEST_CASE("index determinism: the same invocation twice gives the same bytes", "[cli][index][fast]") {
  for (const auto& [seed, ext] : {std::pair{kHevc, "h265"}, std::pair{kAv1, "obu"}}) {
    CAPTURE(seed);
    const Scratch s(seed, ext);
    for (const std::vector<std::string>& args :
         {std::vector<std::string>{"-f", "json", "--gop", "--refgraph", "--with-units"},
          std::vector<std::string>{"-f", "text", "--gop"}}) {
      const Result a = index(s, args);  // builds and stores
      const Result b = index(s, args);  // reads the cache
      REQUIRE((a.code == 0 && b.code == 0));
      CHECK(a.out == b.out);
    }
  }
}

TEST_CASE("FbJson: a nested ref_state buffer is replaced by its table (§6.8.1)", "[cli][index][fast]") {
  flatbuffers::FlatBufferBuilder nested;
  ovt::fb::HevcRpsT rps;
  rps.PicOrderCntVal = 7;
  rps.NumPicTotalCurr = 2;
  nested.Finish(ovt::fb::HevcRps::Pack(nested, &rps));
  ovt::fb::FrameInfoT fi;
  const std::span<const std::uint8_t> bytes(nested.GetBufferPointer(), nested.GetSize());
  fi.ref_state.assign(bytes.begin(), bytes.end());
  fi.ref_state_type = "HevcRps";
  flatbuffers::FlatBufferBuilder fbb;
  fbb.Finish(ovt::fb::FrameInfo::Pack(fbb, &fi));

  const auto print = [](const std::uint8_t* buf) {
    std::FILE* f = std::tmpfile();
    REQUIRE(f != nullptr);
    ovt::cli::JsonWriter w(f, false);
    ovt::cli::FbJson(ovt::cli::FbSchema::Model).write_root(w, buf, "ovt.fb.FrameInfo");
    REQUIRE(w.finish());
    const json j = json::parse(slurp(f));
    static_cast<void>(std::fclose(f));
    return j;
  };
  const json j = print(fbb.GetBufferPointer());
  CHECK(j.at("ref_state_type") == "HevcRps");
  CHECK(j.at("ref_state").at("PicOrderCntVal") == 7);
  CHECK(j.at("ref_state").at("NumPicTotalCurr") == 2);

  // A type that names no table leaves the bytes as numbers.
  fi.ref_state_type = "NoSuchTable";
  flatbuffers::FlatBufferBuilder other;
  other.Finish(ovt::fb::FrameInfo::Pack(other, &fi));
  CHECK(print(other.GetBufferPointer()).at("ref_state").is_array());
}

// #1555: CTest (the `default` test preset) gives every test a cache folder of the build tree in OVT_CACHE_DIR, and
// the in-process CLI tests pass it on, so a run without --cache-dir stores there and not under a default cache root
// that outlives the run (the self-hosted Mac Mini keeps those).
TEST_CASE("#1555: without --cache-dir the CLI tests cache in OVT_CACHE_DIR, the CTest cache folder",
          "[cli][index][fast]") {
  const fs::path root = ovt::cli::testing::isolated_getenv("OVT_CACHE_DIR").value_or("");
  if (root.empty()) {
    // In CI a test preset sets it, and the nightly steps that run `ctest --test-dir` without a preset set it in the
    // step's env (nightly.yml): a lane that lost both fails here.
    if (std::getenv("CI") != nullptr) {  // NOLINT(concurrency-mt-unsafe): read before the command runs
      FAIL("OVT_CACHE_DIR is unset under CI: the test preset (CMakePresets.json `default`) must set it");
    }
    SKIP("OVT_CACHE_DIR is unset: run the test through a CTest preset (ctest --preset pr)");
  }
  CHECK(root.filename() == "ovt_test_cache");
  const Scratch s(kHevc, "h265");
  const Result r = index(s, {"--summary", "-f", "json"}, false);
  INFO(r.err);
  REQUIRE(r.code == 0);
  const auto hash = json::parse(r.out).at("result").at("source_hash").get<std::string>();
  CHECK(fs::exists(root / hash / "index.fb"));
  CHECK_FALSE(fs::exists(s.cache));
}
