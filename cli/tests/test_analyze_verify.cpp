// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-2.521d: `ovt analyze --verify-with <id>` (chapter 12 §12.2.8, #1289) run in-process through ovt::cli::run() over
// two plane-emitting H.264 mock plugins of core/tests/analysis/mock_plugin ("mockplanes" as the primary, "mockplanes2"
// as the oracle; identical planes, grids and trees unless $OVT_MOCK_FLIP names one) and the B-pyramid seed of the
// index_builder fuzz target (display 0 1 2 3 4 5 = decode 0 3 2 4 1 6). The hm plugin and a conformance stream are
// not available in hosted CI, so AT5 and AT6 run over the mocks here; the de265-vs-hm record is the Mini's
// (docs/acceptance/wi/WI-4.106.md). The cache is off: a flipped sample must come from the plugin.

#include <unistd.h>

#include <flatbuffers/flatbuffers.h>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "app.h"
#include "completions.h"
#include "ovt_model_generated.h"

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

std::string read_all(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string slurp(std::FILE* f) {
  std::string s;
  std::rewind(f);
  for (int c = std::fgetc(f); c != EOF; c = std::fgetc(f)) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}

struct Stream {
  fs::path dir;
  std::string file;
  Stream() {
    static int n = 0;
    dir = fs::temp_directory_path() / ("ovt_analyze_verify_" + std::to_string(::getpid()) + "_" + std::to_string(n++));
    fs::create_directories(dir);
    file = (dir / "bpyramid.h264").string();
    const std::string b = read_all(fs::path(OVT_CLI_TEST_SEEDS_DIR) / "seed_s_h264_high_bpyramid.bin");
    REQUIRE(b.size() > 1);
    std::ofstream f(file, std::ios::binary);
    f.write(std::next(b.data()), static_cast<std::streamsize>(b.size() - 1));
  }
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&&) = delete;
  Stream& operator=(Stream&&) = delete;
  ~Stream() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// The mock's flip hook ("<id>:<decode_index>:<plane>:<x>:<y>"), cleared by the destructor.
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

// Sets an environment variable for one scope and unsets it again, also when a REQUIRE throws.
struct EnvGuard {
  EnvGuard(const char* name, const std::string& value) : name_(name) {
    REQUIRE(::setenv(name_, value.c_str(), 1) == 0);  // NOLINT(concurrency-mt-unsafe)
  }
  ~EnvGuard() { ::unsetenv(name_); }  // NOLINT(concurrency-mt-unsafe)
  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;
  EnvGuard(EnvGuard&&) = delete;
  EnvGuard& operator=(EnvGuard&&) = delete;

 private:
  const char* name_;
};

struct Result {
  int code = -1;
  std::string out;
  std::string err;
};

// Runs `ovt <globals> --plugin-dir <planes> --plugin-dir <planes2> --plugin-dir <hevc_planes> analyze <file> <args>`.
Result analyze_with(const Stream& s, const std::vector<std::string>& globals, const std::vector<std::string>& args) {
  std::FILE* out = std::tmpfile();
  std::FILE* err = std::tmpfile();
  REQUIRE((out != nullptr && err != nullptr));
  ovt::cli::Context ctx;
  ctx.out = out;
  ctx.err = err;
  ctx.completions = ovt::cli::embedded_completions();
  ctx.getenv = [](const std::string&) -> std::optional<std::string> { return std::nullopt; };
  const std::string root(OVT_MOCK_PLUGIN_ROOT);
  std::vector<std::string> argv = globals;
  const std::vector<std::string> rest = {"--plugin-dir", root + "/planes",      "--plugin-dir", root + "/planes2",
                                         "--plugin-dir", root + "/hevc_planes", "analyze",      s.file,
                                         "--plugin",     "mockplanes"};
  argv.insert(argv.end(), rest.begin(), rest.end());
  argv.insert(argv.end(), args.begin(), args.end());
  Result r;
  r.code = ovt::cli::run(argv, ctx);
  r.out = slurp(out);
  r.err = slurp(err);
  static_cast<void>(std::fclose(out));
  static_cast<void>(std::fclose(err));
  return r;
}

// The same with `--no-cache`: a flipped sample must come from the plugin, never from a cached record.
Result analyze(const Stream& s, const std::vector<std::string>& args) {
  return analyze_with(s, {"--no-cache"}, args);
}

json records_of(const Result& r, int expected_code, std::string_view status) {
  INFO(r.err);
  REQUIRE(r.code == expected_code);
  const json doc = json::parse(r.out);
  CHECK(doc["command"] == "analyze");
  CHECK(doc["status"] == status);
  return doc["result"];
}

// The codes of a record's diagnostics[].
std::vector<std::string> codes_of(const json& fa) {
  std::vector<std::string> codes;
  for (const json& d : fa.value("diagnostics", json::array())) {
    codes.push_back(d["code"].get<std::string>());
  }
  return codes;
}

}  // namespace

TEST_CASE("WI-2.521d AT5: two plugins that agree exit 0 with no VER-* diagnostic in any record",
          "[cli][analyze][verify][fast]") {
  const Stream s;
  const json result = records_of(analyze(s, {"--range", "0-5", "--verify-with", "mockplanes2", "-f", "json"}), 0, "OK");
  REQUIRE(result.size() == 6);
  std::vector<int> order;
  for (const json& fa : result) {
    order.push_back(fa["frame"]["id"]["decode_index"].get<int>());
    for (const std::string& code : codes_of(fa)) {
      CHECK_FALSE(code.starts_with("VER-"));
    }
  }
  CHECK(order == std::vector<int>{0, 3, 2, 4, 1, 6});  // --order display holds, frames driven in decode order
  // The verified records equal the unverified ones (a verified frame is a grid-cache hit, nothing else changes).
  // Neither carries an empty planes[]: the delivered record is in canonical form (#1796), which omits an empty
  // vector, so the JSON has no "planes" key.
  const json plain = records_of(analyze(s, {"--range", "0-5", "-f", "json"}), 0, "OK");
  for (const json& fa : plain) {
    CHECK_FALSE(fa.contains("planes"));
  }
  for (const json& fa : result) {
    CHECK_FALSE(fa.contains("planes"));
  }
  CHECK(plain == result);
}

TEST_CASE("WI-2.521d AT6: one flipped sample exits 8 and that record carries VER-0001 naming the coordinate",
          "[cli][analyze][verify][fast]") {
  const Stream s;
  const Flip flip("mockplanes2:2:0:1:1");  // decode index 2 = display index 2; the oracle's luma (1,1)
  const Result r = analyze(s, {"--range", "0-5", "--verify-with", "mockplanes2", "-f", "json"});
  const json result = records_of(r, 8, "MISMATCH");
  REQUIRE(result.size() == 6);
  int flagged = 0;
  for (const json& fa : result) {
    const int d = fa["frame"]["id"]["decode_index"].get<int>();
    const std::vector<std::string> codes = codes_of(fa);
    if (d == 2) {
      ++flagged;
      REQUIRE(codes == std::vector<std::string>{"VER-0001"});
      const std::string message = fa["diagnostics"][0]["message"].get<std::string>();
      CHECK(message.starts_with("reconstruction mismatch at (1,1) plane 0:"));
      CHECK(fa["diagnostics"][0]["severity"] == "Error");
    } else {
      for (const std::string& code : codes) {
        CHECK_FALSE(code.starts_with("VER-"));
      }
    }
  }
  CHECK(flagged == 1);
  // Every output format carries the diagnostics channel and the exit code: text shows one diagnostic on that row.
  const Result text = analyze(s, {"--frame", "2", "--verify-with", "mockplanes2", "-f", "text"});
  CHECK(text.code == 8);
  CHECK(text.out.find("diagnostics") != std::string::npos);  // the header
  {
    // The one data row (right-aligned columns) ends in the diagnostics count: the VER-0001 record.
    std::vector<std::string> rows;
    for (std::size_t pos = 0; pos < text.out.size();) {
      const std::size_t nl = text.out.find('\n', pos);
      std::string line = text.out.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
      line.erase(0, line.find_first_not_of(' '));  // right-aligned numbers
      if (!line.empty() && line.find("diagnostics") == std::string::npos && line.find_first_of("0123456789") == 0) {
        rows.push_back(line);
      }
      pos = nl == std::string::npos ? text.out.size() : nl + 1;
    }
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].ends_with("1"));
    CHECK(rows[0].find(" 2 ") != std::string::npos);  // decode index 2
  }
  const Result fb =
      analyze(s, {"--frame", "2", "--verify-with", "mockplanes2", "-f", "fb", "-o", (s.dir / "v.fb").string()});
  CHECK(fb.code == 8);
  const std::string bytes = read_all(s.dir / "v.fb");
  REQUIRE(bytes.size() > 12);
  // The second size-prefixed record is the frame; its diagnostics[] holds the VER-0001.
  std::uint32_t len = 0;
  std::memcpy(&len, &bytes[8], 4);
  const std::size_t second = 12 + static_cast<std::size_t>(len);
  const auto* p = reinterpret_cast<const std::uint8_t*>(bytes.data()) + second;  // NOLINT(*-pointer-arithmetic)
  flatbuffers::Verifier v(p, bytes.size() - second);
  REQUIRE(ovt::fb::VerifySizePrefixedFrameAnalysisBuffer(v));
  const auto* fa = ovt::fb::GetSizePrefixedFrameAnalysis(p);
  REQUIRE(fa->diagnostics() != nullptr);
  REQUIRE(fa->diagnostics()->size() == 1);
  CHECK(fa->diagnostics()->Get(0)->code()->string_view() == "VER-0001");
  // A frame that matches exits 0 even while the hook is set for another frame.
  CHECK(analyze(s, {"--frame", "0", "--verify-with", "mockplanes2", "-f", "json"}).code == 0);
}

// #1792: `--no-cache` must keep the analysis session off the disk cache too. Before the fix, every analyze run above
// read and wrote frame records under the default cache root, so two processes whose streams hash alike (same bytes,
// size and mtime, §6.2.8) saw each other's records: AT5's plain run then listed the planes a verify run had stored.
TEST_CASE("WI-2.521d: --no-cache neither reads nor writes the analysis cache", "[cli][analyze][verify][fast]") {
  const Stream s;
  const fs::path cache_dir = s.dir / "cache";
  fs::create_directories(cache_dir);
  const EnvGuard env("OVT_CACHE_DIR", cache_dir.string());
  const json verified =
      records_of(analyze(s, {"--range", "0-5", "--verify-with", "mockplanes2", "-f", "json"}), 0, "OK");
  const json plain = records_of(analyze(s, {"--range", "0-5", "-f", "json"}), 0, "OK");
  REQUIRE(verified.size() == 6);
  REQUIRE(plain.size() == 6);
  for (const json& fa : plain) {
    CHECK_FALSE(fa.contains("planes"));  // no planes: the canonical record (#1796) omits the empty vector
  }
  // Nothing under the cache root: no entry directory, no cache.json.
  CHECK(fs::is_empty(cache_dir));
}

// #1792: `--cache-dir` reaches the analysis session, and a later run in the same process without it is back on the
// library's §6.7.1 default (here $OVT_CACHE_DIR of the real environment), not on the earlier run's directory.
TEST_CASE("WI-2.521d: --cache-dir holds for its own run only", "[cli][analyze][verify][fast]") {
  const Stream s;
  const fs::path given = s.dir / "given";
  const fs::path dflt = s.dir / "default";
  fs::create_directories(given);
  fs::create_directories(dflt);
  const EnvGuard env("OVT_CACHE_DIR", dflt.string());
  REQUIRE(
      records_of(analyze_with(s, {"--cache-dir", given.string()}, {"--range", "0-5", "-f", "json"}), 0, "OK").size() ==
      6);
  CHECK_FALSE(fs::is_empty(given));
  CHECK(fs::is_empty(dflt));
  REQUIRE(records_of(analyze_with(s, {}, {"--range", "0-5", "-f", "json"}), 0, "OK").size() == 6);
  CHECK_FALSE(fs::is_empty(dflt));
}

TEST_CASE("WI-2.521d AT6: an unavailable oracle plugin exits 6 with one Error naming it",
          "[cli][analyze][verify][fast]") {
  const Stream s;
  const Result missing = analyze(s, {"--frame", "0", "--verify-with", "nosuchplugin", "-f", "json"});
  CHECK(missing.code == 6);
  CHECK(missing.err.find("CLI-0008") != std::string::npos);
  CHECK(missing.err.find("plugin 'nosuchplugin' not found; installed:") != std::string::npos);
  CHECK(missing.err.find("mockplanes2") != std::string::npos);
  // A loaded plugin of another codec cannot analyse this stream either: the same exit, and the list names the
  // loaded plugins that do take the stream's codec (#1573 ruling 8062879203), not the other-codec plugin.
  const Result other = analyze(s, {"--frame", "0", "--verify-with", "mockhevcp", "-f", "json"});
  CHECK(other.code == 6);
  CHECK(other.err.find("CLI-0008") != std::string::npos);
  CHECK(other.err.find("plugin 'mockhevcp' not found; installed: ") != std::string::npos);
  CHECK(other.err.find("mockplanes2") != std::string::npos);
  CHECK(other.err.find("installed: mockhevcp") == std::string::npos);
  CHECK(other.err.find(", mockhevcp") == std::string::npos);
  CHECK(other.err.find("OVT_E_") == std::string::npos);
  // The flag needs a value.
  CHECK(analyze(s, {"--frame", "0", "--verify-with"}).code == 2);
}
